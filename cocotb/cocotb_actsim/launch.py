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
"""

import argparse
import os
import re
import shlex
import shutil
import subprocess
import sys
import xml.etree.ElementTree as ET
from pathlib import Path
from typing import Dict, Iterable, List, Mapping, Optional, Sequence, Tuple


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
        raise LaunchError(
            f"{source} does not define process `{top}' (COCOTB_TOPLEVEL); "
            "the top process must be in the first ACT source"
        )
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
#  Run
# ---------------------------------------------------------------------------

#: actsim commands run just before the test (none by default). `cycle'
#: runs the design until nothing is left to do, for a testbench that reads
#: at time 0 signals the design sets when it starts.
DEFAULT_SETTLE = ""

#: time unit in seconds used with random delays unless one is given
RANDOM_TIMESCALE = 1e-15

def build(
    top: str,
    sources: Sequence[os.PathLike],
    parameters: Optional[Mapping[str, object]] = None,
    confs: Iterable[os.PathLike] = (),
    act_path: Iterable[os.PathLike] = (),
    prelude: Iterable[str] = (),
    random_timing: bool = False,
    seed: Optional[int] = None,
    waves: Optional[os.PathLike] = None,
    actsim: Optional[str] = None,
    sim_args: Iterable[str] = (),
    env: Optional[Mapping[str, str]] = None,
    reset: Optional[str] = None,
    timescale: Optional[float] = None,
    settle: Optional[str] = DEFAULT_SETTLE,
    dut: Optional[str] = None,
    clock: Optional[str] = None,
    chan_pins: Optional[str] = None,
    chan_depth: Optional[int] = None,
) -> Tuple[List[str], str, Dict[str, str], List[str]]:
    """Return (command, stdin script, environment, unused parameter names).

    *dut* is the process to simulate when it is not *top* (it may be in a
    namespace: ``ns::proc``); cocotb then finds it under its own name.
    *clock* shows its channel ports as valid/ready pins; *chan_pins* gives
    the pin names as ``"VALID READY DATA"`` and *chan_depth* the words a
    port takes ahead of the design.
    """
    if not sources:
        raise LaunchError("no ACT source given")
    source = Path(sources[0]).resolve()
    if not source.is_file():
        raise LaunchError(f"ACT source {source} not found")

    e: Dict[str, str] = dict(os.environ if env is None else env)
    params = dict(parameters or {})
    proc = (dut or "").strip() or top
    expr, unused = top_expression(source, proc, params)
    if (chan_pins or chan_depth is not None) and not clock:
        raise LaunchError("channel pin names or depth given without a clock")

    # imports: the caller's folders, the top file's folder
    paths = [str(Path(p).resolve()) for p in act_path]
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

    cmd = [find_actsim(actsim), "-l", cocotb_vpi_lib()]
    if timescale is None and random_timing:
        # one random step can take 65535 time units: with a small unit the
        # design stays fast next to the clock of the testbench (with a
        # coarse one it only gets slower: its ports stall the testbench)
        timescale = RANDOM_TIMESCALE
    if timescale is not None:
        if not timescale > 0:
            raise LaunchError(f"time unit {timescale}: expected seconds, above 0")
        cmd += ["-t", repr(float(timescale))]
    for c in confs:
        cmd.append(f"-cnf={Path(c).resolve()}")
    cmd += list(sim_args)
    cmd += [str(source), expr]

    script: List[str] = []
    if seed is not None:
        script.append(f"random_seed {int(seed)}")
    if random_timing:
        script.append("random")
    script += [c.strip() for c in prelude if c.strip()]
    if clock:
        if chan_pins:
            names = chan_pins.replace(",", " ").split()
            if len(names) != 3:
                raise LaunchError(
                    f"channel pins `{chan_pins}': expected three names, "
                    "VALID READY DATA"
                )
            script.append("vpi_chan_pins " + " ".join(names))
        if chan_depth is not None:
            script.append(f"vpi_chan_depth {int(chan_depth)}")
        script.append(f"vpi_clock {clock.strip()}")
    if reset:
        script.append(reset_command(reset))
    if waves:
        # the dump only holds what is traced when it starts
        script += ["traceall", f"vcd_start {waves}"]
    if settle and settle.strip():
        # commands of the caller that bring the design to its starting
        # state before the test reads anything
        script += [c.strip() for c in settle.split(";") if c.strip()]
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
    no results file was written)."""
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
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--top", default=os.environ.get("COCOTB_TOPLEVEL"),
                   help="top process, without template arguments (default: COCOTB_TOPLEVEL)")
    p.add_argument("--dut", metavar="PROC",
                   help="simulate this process instead of --top (e.g. the design "
                        "itself, ns::proc, where the Verilog testbench has a wrapper)")
    p.add_argument("--clock", metavar="NAME",
                   help="show the channel ports of the process as valid/ready "
                        "pins clocked by this top-level signal")
    p.add_argument("--chan-pins", metavar="'VALID READY DATA'",
                   help="pin names of a channel port (default: valid ready data)")
    p.add_argument("--chan-depth", type=int, metavar="N",
                   help="words a channel port takes ahead of the design before "
                        "ready drops (default 2)")
    p.add_argument("--source", action="append", default=[], metavar="FILE.act",
                   help="ACT file that defines the top process")
    p.add_argument("--param", action="append", default=[], metavar="NAME=VALUE",
                   help="template parameter (overrides PARAM_NAME)")
    p.add_argument("--conf", action="append", default=[], metavar="FILE",
                   help="extra actsim configuration file")
    p.add_argument("--act-path", action="append", default=[], metavar="DIR",
                   help="extra import folder (added to ACT_PATH)")
    p.add_argument("--prelude", action="append", default=[], metavar="CMDS",
                   help="actsim commands to run before the test, separated by `;'")
    p.add_argument("--reset", metavar="NAME[=LEVEL]",
                   help="re-initialize the design when the test drives this "
                        "top-level signal to LEVEL (default 1)")
    p.add_argument("--timescale", type=float, metavar="SECONDS",
                   help="actsim time unit (default: actsim's 10 ps, or "
                        f"{RANDOM_TIMESCALE:g} s with --random)")
    p.add_argument("--settle", default=DEFAULT_SETTLE, metavar="CMDS",
                   help="actsim commands run last before the test starts, e.g. "
                        "`cycle' to let the design reach its starting state first "
                        "(default: none)")
    p.add_argument("--random", action="store_true", help="random delays (actsim `random')")
    p.add_argument("--seed", type=int, help="seed for actsim's random delays")
    p.add_argument("--waves", metavar="FILE.vcd", help="dump all signals to a VCD file")
    p.add_argument("--actsim", help="actsim executable (default: $ACTSIM, then PATH)")
    p.add_argument("--sim-arg", action="append", default=[], help="extra actsim option")
    p.add_argument("--check", action="store_true",
                   help="exit non-zero when a test failed")
    a = p.parse_args(argv)

    try:
        if not a.top and a.dut:
            a.top = a.dut
        if not a.top:
            raise LaunchError("no top process: use --top or set COCOTB_TOPLEVEL")
        params = params_from_env(os.environ)
        for kv in a.param:
            if "=" not in kv:
                raise LaunchError(f"--param {kv}: expected NAME=VALUE")
            k, v = kv.split("=", 1)
            params[k] = v
        prelude = [c for arg in a.prelude for c in arg.split(";")]
        rc = launch(
            a.top, a.source, parameters=params, confs=a.conf, act_path=a.act_path,
            prelude=prelude, random_timing=a.random, seed=a.seed, waves=a.waves,
            actsim=a.actsim, sim_args=a.sim_arg, reset=a.reset,
            timescale=a.timescale, settle=a.settle, dut=a.dut, clock=a.clock,
            chan_pins=a.chan_pins, chan_depth=a.chan_depth,
        )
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
