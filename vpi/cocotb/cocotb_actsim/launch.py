"""Start actsim with cocotb loaded through VPI.

Used by Makefile.actsim, by :func:`cocotb_actsim.runner.run` and by hand::

    python -m cocotb_actsim.launch --top samp --source samp.act
    python -m cocotb_actsim.launch --dut fifo --source fifo.act --clock clk --reset rst

The first form simulates a process that already has the pins the testbench
looks for. The second simulates a design as it is: ``--clock`` makes actsim
show each channel port of the process as valid/ready pins clocked by that
signal, which it creates (with the reset) when the design has none.

The cocotb settings (COCOTB_TEST_MODULES, COCOTB_RESULTS_FILE, PYTHONPATH...)
are read from the environment, as with every other cocotb simulator. Template
parameters of the top process come from PARAM_<NAME> variables and from
``--param NAME=VALUE``, matched to the process's ``template<...>`` by name.
Everything else a run can be told is a field of :class:`Settings`.
"""

import argparse
import os
import re
import shlex
import shutil
import subprocess
import sys
import xml.etree.ElementTree as ET
from dataclasses import dataclass, field, fields
from pathlib import Path
from typing import Dict, List, Mapping, Optional, Sequence, Tuple


class LaunchError(RuntimeError):
    pass


# ---------------------------------------------------------------------------
#  ACT source: template parameters of the top process
# ---------------------------------------------------------------------------

def _strip_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    return re.sub(r"//[^\n]*", " ", text)


def template_params(source: os.PathLike, top: str) -> Optional[List[Tuple[str, str]]]:
    """(name, type) of the template parameters of process *top* in *source*.

    Returns ``[]`` for a process without a template and ``None`` when the file
    does not define the process (it may come from an import).
    """
    text = _strip_comments(Path(source).read_text())
    # a process in a namespace is defined under its own name
    name = re.escape(top.split("::")[-1])
    m = re.search(r"template\s*<([^>]*)>\s*defproc\s+" + name + r"\b", text)
    if m is None:
        if re.search(r"\bdefproc\s+" + name + r"\b", text):
            return []
        return None
    params: List[Tuple[str, str]] = []
    for group in m.group(1).split(";"):
        group = group.strip()
        if not group:
            continue
        # "pint A, B" / "pbool C": the type is the first word of each group
        words = group.split(None, 1)
        if len(words) != 2 or words[0] not in ("pint", "pbool", "preal"):
            raise LaunchError(
                f"{source}: unsupported template parameters `{group}' of {top} "
                "(pint, pbool and preal are handled)"
            )
        for n in words[1].split(","):
            n = n.strip()
            if not re.fullmatch(r"[A-Za-z_]\w*", n):
                raise LaunchError(
                    f"{source}: unsupported template parameter `{n}' of {top}"
                )
            params.append((n, words[0]))
    return params


def _act_value(name: str, typ: str, v: object) -> str:
    s = str(v).strip()
    try:
        if typ == "pbool":
            # actsim names the expanded process: booleans are spelt t and f
            if isinstance(v, bool):
                return "t" if v else "f"
            if s.lower() in ("true", "false", "t", "f"):
                return s.lower()[0]
            # Verilog-style values: 0, 1, 1'b1
            return "t" if int(s.split("'b")[-1], 0) else "f"
        if typ == "preal":
            return repr(float(s))
        if isinstance(v, bool):
            return str(int(v))
        return str(int(s, 0))
    except ValueError:
        raise LaunchError(
            f"value `{v}' of template parameter {name} is not a {typ}"
        ) from None


def top_expression(
    source: os.PathLike, top: str, parameters: Mapping[str, object]
) -> Tuple[str, List[str]]:
    """The process expression for actsim (``top<1,2>``) and the unused parameters."""
    params = template_params(source, top)
    if params is None:
        text = _strip_comments(Path(source).read_text())
        if not re.search(r"^\s*import\b", text, flags=re.M):
            raise LaunchError(
                f"{source} does not define process `{top}' (COCOTB_TOPLEVEL "
                "or ACT_TOPLEVEL) and imports nothing"
            )
        # the process comes from an import (a file that only adds the reset
        # of a synthesized design, say): it is taken as it is named,
        # without template arguments
        return top, sorted(parameters)
    names = [n for n, _ in params]
    missing = [n for n in names if n not in parameters]
    if missing:
        raise LaunchError(
            f"no value for template parameter(s) {', '.join(missing)} of {top}; "
            "set PARAM_<NAME> or pass --param NAME=VALUE"
        )
    unused = sorted(k for k in parameters if k not in names)
    if not params:
        return top, unused
    args = ",".join(_act_value(n, t, parameters[n]) for n, t in params)
    return f"{top}<{args}>", unused


# ---------------------------------------------------------------------------
#  Tools
# ---------------------------------------------------------------------------

def find_actsim(actsim: Optional[str] = None) -> str:
    """Path of an actsim that can load VPI applications (``-l``)."""
    name = actsim or os.environ.get("ACTSIM") or "actsim"
    path = shutil.which(name)
    if path is None:
        raise LaunchError(
            f"actsim executable `{name}' not found; set ACTSIM to a VPI-enabled build"
        )
    usage = subprocess.run(
        [path], stdin=subprocess.DEVNULL, capture_output=True, text=True
    )
    if "-l <lib>" not in usage.stdout + usage.stderr:
        raise LaunchError(
            f"{path} has no VPI support (no -l option); set ACTSIM to a VPI-enabled build"
        )
    return path


def cocotb_vpi_lib() -> str:
    """cocotb's VPI library; the one built for Icarus needs nothing from Icarus."""
    try:
        from cocotb_tools import config  # cocotb 2.x
    except ImportError:
        from cocotb import config  # cocotb 1.x
    base = Path(config.lib_name_path("vpi", "icarus"))
    for cand in (base, base.with_name(base.name + ".vpl"), base.with_name(base.name + ".so")):
        if cand.is_file():
            return str(cand)
    raise LaunchError(f"cocotb VPI library not found at {base}[.vpl]")


def _libpython() -> str:
    import find_libpython

    lib = find_libpython.find_libpython()
    if not lib:
        raise LaunchError("libpython not found; set LIBPYTHON_LOC")
    return lib


# ---------------------------------------------------------------------------
#  Settings
# ---------------------------------------------------------------------------

#: actsim commands run just before the test (none by default). `cycle'
#: runs the design until nothing is left to do, for a testbench that reads
#: at time 0 signals the design sets when it starts.
DEFAULT_SETTLE = ""

#: time unit in seconds used with random delays unless one is given
RANDOM_TIMESCALE = 1e-15


def _setting(kind, flag, help, env=None, metavar=None, sep=None, default=None):
    """One field of Settings: its type, command-line option, environment
    variable and, for a list, what separates its items in that variable
    (default: white space)."""
    meta = {"kind": kind, "flag": flag, "help": help, "env": env,
            "metavar": metavar, "sep": sep}
    if kind is list:
        return field(default_factory=list, metadata=meta)
    return field(default=default, metadata=meta)


@dataclass
class Settings:
    """What a run can be told besides the top process, its source and its
    template parameters. This is the one list of them. Each field is

    - a keyword of :func:`build`, :func:`launch` and ``runner.run``;
    - an attribute of the runner class ``runner.Actsim``;
    - an option of the command line (``flag``);
    - a variable of the environment, for those that have one (``env``):
      this is how Makefile.actsim passes its variables.

    A value given in one of the first three ways wins over the environment;
    for a list, the items of both are used.
    """

    dut: Optional[str] = _setting(
        str, "--dut", env="ACT_TOPLEVEL", metavar="PROC",
        help="simulate this process instead of --top (e.g. the design itself, "
             "ns::proc, where the Verilog testbench has a wrapper)")
    clock: Optional[str] = _setting(
        str, "--clock", env="ACTSIM_CLOCK", metavar="NAME",
        help="show the channel ports of the process as valid/ready pins "
             "clocked by this top-level signal")
    chan_pins: Optional[str] = _setting(
        str, "--chan-pins", env="ACTSIM_CHAN_PINS", metavar="'VALID READY DATA'",
        help="pin names of a channel port (default: valid ready data)")
    chan_depth: Optional[int] = _setting(
        int, "--chan-depth", env="ACTSIM_CHAN_DEPTH", metavar="N",
        help="words a channel port takes ahead of the design before ready "
             "drops (default 2)")
    reset: Optional[str] = _setting(
        str, "--reset", env="ACTSIM_RESET", metavar="NAME[=LEVEL]",
        help="re-initialize the design when the test drives this top-level "
             "signal to LEVEL (default 1)")
    random_timing: Optional[bool] = _setting(
        bool, "--random", env="ACTSIM_RANDOM",
        help="random delays (actsim `random'); in the environment, 1")
    actsim_seed: Optional[int] = _setting(
        int, "--seed", env="ACTSIM_SEED", metavar="N",
        help="seed for actsim's random delays")
    timescale: Optional[float] = _setting(
        float, "--timescale", env="ACTSIM_TIMESCALE", metavar="SECONDS",
        help="actsim time unit (default: actsim's 10 ps, or "
             f"{RANDOM_TIMESCALE:g} s with random delays)")
    settle: Optional[str] = _setting(
        str, "--settle", env="ACTSIM_SETTLE", metavar="CMDS", default=DEFAULT_SETTLE,
        help="actsim commands run last before the test starts, e.g. `cycle' "
             "to let the design reach its starting state first (default: none)")
    prelude: List[str] = _setting(
        list, "--prelude", env="ACTSIM_PRELUDE", metavar="CMDS", sep=";",
        help="actsim commands to run before the test, separated by `;'")
    act_path: List[str] = _setting(
        list, "--act-path", env="ACT_INCLUDE_DIRS", metavar="DIR",
        help="extra import folder (added to ACT_PATH)")
    confs: List[str] = _setting(
        list, "--conf", env="ACT_CONF", metavar="FILE",
        help="extra actsim configuration file")
    sim_args: List[str] = _setting(
        list, "--sim-arg", metavar="ARG", help="extra actsim option")
    waves: Optional[str] = _setting(
        str, "--waves", metavar="FILE.vcd", help="dump all signals to a VCD file")
    actsim: Optional[str] = _setting(
        str, "--actsim", env="ACTSIM", metavar="EXE",
        help="actsim executable (default: actsim on PATH)")

    @classmethod
    def from_env(cls, env: Mapping[str, str]) -> "Settings":
        """The settings that *env* holds; an empty variable is not set."""
        st = cls()
        for f in fields(cls):
            kind, var = f.metadata["kind"], f.metadata["env"]
            raw = (env.get(var) or "").strip() if var else ""
            if not raw:
                continue
            if kind is list:
                value = [w.strip() for w in raw.split(f.metadata["sep"]) if w.strip()]
            elif kind is bool:
                value = raw == "1"
            else:
                try:
                    value = kind(raw)
                except ValueError:
                    raise LaunchError(
                        f"{var}={raw}: expected {kind.__name__}"
                    ) from None
            setattr(st, f.name, value)
        return st

    def update(self, **given) -> "Settings":
        """Values given explicitly; ``None`` means not given. Each replaces
        what is set, except that the items of a list go in front of those
        already there."""
        known = {f.name: f for f in fields(self)}
        for name, value in given.items():
            if name not in known:
                raise TypeError(f"{name!r} is not a setting (see launch.Settings)")
            if value is None:
                continue
            meta = known[name].metadata
            if meta["kind"] is list:
                # one item can hold several, as in --prelude 'a; b'
                items = [
                    part.strip()
                    for item in value
                    for part in (str(item).split(meta["sep"]) if meta["sep"] else [str(item)])
                ]
                value = [i for i in items if i] + getattr(self, name)
            setattr(self, name, value)
        return self

    @classmethod
    def add_arguments(cls, parser: argparse.ArgumentParser) -> None:
        """One option per setting; an option that is not given parses to
        ``None`` (to an empty list for a list)."""
        for f in fields(cls):
            meta = f.metadata
            text = meta["help"]
            if meta["env"]:
                text += f" [{meta['env']}]"
            if meta["kind"] is bool:
                parser.add_argument(meta["flag"], dest=f.name, action="store_const",
                                    const=True, help=text)
            elif meta["kind"] is list:
                parser.add_argument(meta["flag"], dest=f.name, action="append",
                                    default=[], metavar=meta["metavar"], help=text)
            else:
                parser.add_argument(meta["flag"], dest=f.name, type=meta["kind"],
                                    metavar=meta["metavar"], help=text)

    def to_args(self) -> List[str]:
        """The command-line options that give these settings."""
        args: List[str] = []
        for f in fields(self):
            flag, value = f.metadata["flag"], getattr(self, f.name)
            if value is None or value is False:
                continue
            if value is True:
                args.append(flag)
            else:
                args += [f"{flag}={v}" for v in (value if isinstance(value, list) else [value])]
        return args


# ---------------------------------------------------------------------------
#  Run
# ---------------------------------------------------------------------------

def build(
    top: str,
    sources: Sequence[os.PathLike],
    parameters: Optional[Mapping[str, object]] = None,
    env: Optional[Mapping[str, str]] = None,
    **settings,
) -> Tuple[List[str], str, Dict[str, str], List[str]]:
    """Return (command, stdin script, environment, unused parameter names).

    *settings* are fields of :class:`Settings`; those not given come from
    *env* (default: the environment of this process).
    """
    if not sources:
        raise LaunchError("no ACT source given")
    source = Path(sources[0]).resolve()
    if not source.is_file():
        raise LaunchError(f"ACT source {source} not found")

    e: Dict[str, str] = dict(os.environ if env is None else env)
    st = Settings.from_env(e).update(**settings)
    params = dict(parameters or {})
    # the process to simulate, when it is not the top-level name of the
    # testbench (it may be in a namespace: ns::proc)
    proc = (st.dut or "").strip() or top
    expr, unused = top_expression(source, proc, params)
    if (st.chan_pins or st.chan_depth is not None) and not st.clock:
        raise LaunchError("channel pin names or depth given without a clock")

    # imports: the caller's folders, the top file's folder
    paths = [str(Path(p).resolve()) for p in st.act_path]
    paths.append(str(source.parent))
    if e.get("ACT_PATH"):
        paths.append(e["ACT_PATH"])
    e["ACT_PATH"] = os.pathsep.join(paths)

    if proc != top:
        # the root that cocotb looks up is the simulated process
        e["COCOTB_TOPLEVEL"] = proc.split("::")[-1]
    else:
        e.setdefault("COCOTB_TOPLEVEL", top)
    e.setdefault("TOPLEVEL_LANG", "verilog")
    e.setdefault("COCOTB_RESULTS_FILE", "results.xml")
    e.setdefault("PYGPI_PYTHON_BIN", sys.executable)
    # actsim applies vpiInertialDelay writes itself, after the events of the
    # current time, so cocotb need not schedule them
    e.setdefault("COCOTB_TRUST_INERTIAL_WRITES", "1")
    if not e.get("LIBPYTHON_LOC"):
        e["LIBPYTHON_LOC"] = _libpython()
    if not e.get("COCOTB_TEST_MODULES") and not e.get("MODULE"):
        raise LaunchError("COCOTB_TEST_MODULES is not set")

    cmd = [find_actsim(st.actsim), "-l", cocotb_vpi_lib()]
    timescale = st.timescale
    if timescale is None and st.random_timing:
        # one random step can take 65535 time units: with a small unit the
        # design stays fast next to the clock of the testbench (with a
        # coarse one it only gets slower: its ports stall the testbench)
        timescale = RANDOM_TIMESCALE
    if timescale is not None:
        if not timescale > 0:
            raise LaunchError(f"time unit {timescale}: expected seconds, above 0")
        cmd += ["-t", repr(float(timescale))]
    for c in st.confs:
        cmd.append(f"-cnf={Path(c).resolve()}")
    cmd += st.sim_args
    cmd += [str(source), expr]

    script: List[str] = []
    if st.actsim_seed is not None:
        script.append(f"random_seed {int(st.actsim_seed)}")
    if st.random_timing:
        script.append("random")
    script += st.prelude
    if st.clock:
        if st.chan_pins:
            names = st.chan_pins.replace(",", " ").split()
            if len(names) != 3:
                raise LaunchError(
                    f"channel pins `{st.chan_pins}': expected three names, "
                    "VALID READY DATA"
                )
            script.append("vpi_chan_pins " + " ".join(names))
        if st.chan_depth is not None:
            script.append(f"vpi_chan_depth {int(st.chan_depth)}")
        script.append(f"vpi_clock {st.clock.strip()}")
    if st.reset:
        script.append(reset_command(st.reset))
    if st.waves:
        # the dump only holds what is traced when it starts
        script += ["traceall", f"vcd_start {st.waves}"]
    if st.settle and st.settle.strip():
        # commands of the caller that bring the design to its starting
        # state before the test reads anything
        script += [c.strip() for c in st.settle.split(";") if c.strip()]
    script.append("vpi_run")
    return cmd, "\n".join(script) + "\n", e, unused


def reset_command(reset: str) -> str:
    """actsim command for a reset given as ``name`` (active high) or
    ``name=0`` / ``name=1``: the design is re-initialized whenever the test
    drives that top-level signal to the level."""
    name, _, level = reset.strip().partition("=")
    name = name.strip()
    level = level.strip() or "1"
    if not name or level not in ("0", "1"):
        raise LaunchError(f"reset `{reset}': expected NAME, NAME=0 or NAME=1")
    return f"vpi_reset_on {name} {level}"


def launch(top: str, sources: Sequence[os.PathLike], *, cwd=None, verbose=True, **kw) -> int:
    """Run the simulation; returns actsim's exit status (non-zero also when
    no results file was written). *kw* is passed to :func:`build`."""
    cmd, script, env, unused = build(top, sources, **kw)
    results = Path(cwd or ".") / env["COCOTB_RESULTS_FILE"]
    try:
        results.unlink()
    except OSError:
        pass
    if verbose:
        if unused:
            print(
                "cocotb-actsim: parameters not in the template of "
                f"{top}, ignored: {', '.join(unused)}",
                flush=True,
            )
        print(
            "cocotb-actsim: " + " ".join(shlex.quote(c) for c in cmd)
            + "   # commands: " + "; ".join(script.strip().split("\n")),
            flush=True,
        )
    proc = subprocess.run(cmd, input=script.encode(), env=env, cwd=cwd)
    if proc.returncode != 0:
        print(f"cocotb-actsim: actsim exited with status {proc.returncode}",
              file=sys.stderr)
        return proc.returncode
    if not results.is_file():
        print(f"cocotb-actsim: {results} was not written by the simulation",
              file=sys.stderr)
        return 1
    return 0


def read_results(results: os.PathLike) -> Tuple[int, List[str]]:
    """(number of tests, names of the failed ones) from a cocotb results file."""
    total = 0
    failed: List[str] = []
    for tc in ET.parse(results).iter("testcase"):
        total += 1
        if tc.find("failure") is not None or tc.find("error") is not None:
            failed.append(f'{tc.get("classname")}::{tc.get("name")}')
    return total, failed


def params_from_env(env: Mapping[str, str]) -> Dict[str, str]:
    return {k[len("PARAM_"):]: v for k, v in env.items() if k.startswith("PARAM_")}


def main(argv=None) -> int:
    p = argparse.ArgumentParser(prog="python -m cocotb_actsim.launch", description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter,
                                epilog="A name in [brackets] is the environment "
                                       "variable that gives the same setting.")
    p.add_argument("--top", default=os.environ.get("COCOTB_TOPLEVEL"),
                   help="top process, without template arguments (default: COCOTB_TOPLEVEL)")
    p.add_argument("--source", action="append", default=[], metavar="FILE.act",
                   help="ACT file that defines the top process")
    p.add_argument("--param", action="append", default=[], metavar="NAME=VALUE",
                   help="template parameter (overrides PARAM_NAME)")
    p.add_argument("--check", action="store_true",
                   help="exit non-zero when a test failed")
    Settings.add_arguments(p)
    a = p.parse_args(argv)
    settings = {f.name: getattr(a, f.name) for f in fields(Settings)}

    try:
        top = a.top or a.dut
        if not top:
            raise LaunchError("no top process: use --top or set COCOTB_TOPLEVEL")
        params = params_from_env(os.environ)
        for kv in a.param:
            if "=" not in kv:
                raise LaunchError(f"--param {kv}: expected NAME=VALUE")
            k, v = kv.split("=", 1)
            params[k] = v
        rc = launch(top, a.source, parameters=params, **settings)
    except LaunchError as err:
        print(f"cocotb-actsim: ERROR: {err}", file=sys.stderr)
        return 2
    if rc == 0 and a.check:
        total, failed = read_results(os.environ.get("COCOTB_RESULTS_FILE", "results.xml"))
        if failed:
            print(f"cocotb-actsim: {len(failed)} of {total} tests failed", file=sys.stderr)
            return 1
    return rc


if __name__ == "__main__":
    sys.exit(main())
