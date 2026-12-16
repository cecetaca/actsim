"""Python entry points: a ``cocotb_test.simulator.run`` look-alike and a
cocotb 2.x runner class.

Test files written for cocotb-test call ``cocotb_test.simulator.run(
simulator="verilator", verilog_sources=[...], toplevel=..., module=...,
parameters=...)``. :func:`run` takes the same arguments and simulates an
ACT design instead. Which one comes from the environment, so that the test
file needs no edit: ``ACT_TOPLEVEL`` (the process) and ``ACT_SOURCES`` (the
file that defines it), with ``ACTSIM_CLOCK`` to show its channel ports as
valid/ready pins. Without ``ACT_TOPLEVEL`` the process is *toplevel* itself,
looked for in ``<toplevel>.act`` next to the first Verilog source. The pytest
plugin :mod:`cocotb_actsim.pytest_plugin` swaps :func:`run` in when
``SIM=actsim``.
"""

import os
import sys
import tempfile
from pathlib import Path
from typing import Dict, List, Mapping, Optional, Sequence

from .launch import DEFAULT_SETTLE, LaunchError, launch, params_from_env, read_results


def _find_act_top(
    toplevel: str,
    act_sources: Optional[Sequence[os.PathLike]],
    verilog_sources: Optional[Sequence[os.PathLike]],
    python_search: Optional[Sequence[os.PathLike]],
) -> List[Path]:
    if act_sources:
        return [Path(s) for s in act_sources]
    if os.environ.get("ACT_SOURCES"):
        return [Path(s) for s in os.environ["ACT_SOURCES"].split()]
    folders: List[Path] = []
    for s in verilog_sources or []:
        if Path(s).stem == toplevel:
            folders.insert(0, Path(s).parent)
        else:
            folders.append(Path(s).parent)
    folders += [Path(p) for p in python_search or []]
    folders.append(Path.cwd())
    for extra in os.environ.get("ACTSIM_TB_PATH", "").split(os.pathsep):
        if extra:
            folders.insert(0, Path(extra))
    for f in folders:
        cand = f / f"{toplevel}.act"
        if cand.is_file():
            return [cand]
    raise LaunchError(
        f"no ACT source: set ACT_SOURCES (and ACT_TOPLEVEL), pass "
        f"act_sources=[...], or put {toplevel}.act next to the Verilog sources"
    )


def run(
    toplevel: str,
    module: str,
    python_search: Optional[Sequence[os.PathLike]] = None,
    verilog_sources: Optional[Sequence[os.PathLike]] = None,
    act_sources: Optional[Sequence[os.PathLike]] = None,
    parameters: Optional[Mapping[str, object]] = None,
    extra_env: Optional[Mapping[str, str]] = None,
    sim_build: os.PathLike = "sim_build",
    testcase: Optional[str] = None,
    seed: Optional[int] = None,
    waves: Optional[bool] = None,
    sim_args: Optional[Sequence[str]] = None,
    act_path: Sequence[os.PathLike] = (),
    confs: Sequence[os.PathLike] = (),
    prelude: Sequence[str] = (),
    random_timing: Optional[bool] = None,
    actsim_seed: Optional[int] = None,
    actsim: Optional[str] = None,
    reset: Optional[str] = None,
    timescale: Optional[float] = None,
    settle: Optional[str] = None,
    dut: Optional[str] = None,
    clock: Optional[str] = None,
    chan_pins: Optional[str] = None,
    chan_depth: Optional[int] = None,
    **ignored,
) -> str:
    """Simulate with actsim; same call as ``cocotb_test.simulator.run``.

    Arguments that only make sense for Verilog (``simulator``, ``includes``,
    ``defines``, ``compile_args``...) are accepted and ignored. Returns the
    results file; raises :class:`SystemExit` when a test fails, like
    cocotb-test.
    """
    __tracebackhide__ = True

    sim_dir = Path(sim_build).resolve()
    sim_dir.mkdir(parents=True, exist_ok=True)

    env: Dict[str, str] = dict(os.environ)
    env.update({k: str(v) for k, v in (extra_env or {}).items()})
    env["COCOTB_TOPLEVEL"] = toplevel
    env["COCOTB_TEST_MODULES"] = module
    env["MODULE"] = module  # cocotb 1.x
    env["TOPLEVEL"] = toplevel
    if testcase is not None:
        env["COCOTB_TESTCASE"] = env["TESTCASE"] = testcase
    if seed is not None:
        env["COCOTB_RANDOM_SEED"] = env["RANDOM_SEED"] = str(seed)
    search = [str(p) for p in python_search or []] + sys.path
    if env.get("PYTHONPATH"):
        search.append(env["PYTHONPATH"])
    env["PYTHONPATH"] = os.pathsep.join(p for p in search if p)

    if not os.environ.get("COCOTB_RESULTS_FILE"):
        fd, results = tempfile.mkstemp(prefix="", suffix="_results.xml", dir=sim_dir)
        os.close(fd)
    else:
        results = os.environ["COCOTB_RESULTS_FILE"]
    env["COCOTB_RESULTS_FILE"] = results

    params = params_from_env(env)
    params.update(parameters or {})

    if waves is None:
        waves = bool(int(os.environ.get("WAVES", "0")))
    if random_timing is None:
        random_timing = os.environ.get("ACTSIM_RANDOM", "0") == "1"
    if actsim_seed is None and os.environ.get("ACTSIM_SEED"):
        actsim_seed = int(os.environ["ACTSIM_SEED"])
    prelude = list(prelude) + os.environ.get("ACTSIM_PRELUDE", "").split(";")
    if reset is None:
        reset = os.environ.get("ACTSIM_RESET") or None
    if timescale is None and os.environ.get("ACTSIM_TIMESCALE"):
        timescale = float(os.environ["ACTSIM_TIMESCALE"])
    if settle is None:
        settle = os.environ.get("ACTSIM_SETTLE", DEFAULT_SETTLE)
    if dut is None:
        dut = os.environ.get("ACT_TOPLEVEL") or None
    if clock is None:
        clock = os.environ.get("ACTSIM_CLOCK") or None
    if chan_pins is None:
        chan_pins = os.environ.get("ACTSIM_CHAN_PINS") or None
    if chan_depth is None and os.environ.get("ACTSIM_CHAN_DEPTH"):
        chan_depth = int(os.environ["ACTSIM_CHAN_DEPTH"])
    act_path = [*act_path, *filter(None, os.environ.get("ACT_INCLUDE_DIRS", "").split())]

    try:
        sources = _find_act_top(toplevel, act_sources, verilog_sources, python_search)
        rc = launch(
            toplevel, sources, cwd=sim_dir, parameters=params, confs=confs,
            act_path=act_path, prelude=prelude, random_timing=random_timing,
            seed=actsim_seed, waves=str(sim_dir / f"{toplevel}.vcd") if waves else None,
            actsim=actsim, sim_args=sim_args or (), env=env, reset=reset,
            timescale=timescale, settle=settle, dut=dut, clock=clock,
            chan_pins=chan_pins, chan_depth=chan_depth,
        )
    except LaunchError as err:
        raise SystemExit(f"ERROR: {err}") from None
    if rc != 0:
        raise SystemExit("ERROR: Simulation terminated abnormally.")

    total, failed = read_results(results)
    if failed:
        for f in failed:
            print(f"Failed: {f}", file=sys.stderr)
        raise SystemExit(f"FAILED {len(failed)} tests.")
    return results


try:  # cocotb 2.x runner API
    from cocotb_tools.runner import Runner as _Runner
except ImportError:  # cocotb 1.x: only run() above
    _Runner = None

if _Runner is not None:

    class Actsim(_Runner):
        """cocotb 2.x runner::

            runner = cocotb_actsim.runner.Actsim()
            runner.clock, runner.reset = "clk", "rst"
            runner.build(sources=["fifo.act"], hdl_toplevel="fifo",
                         parameters={"W": 8})
            runner.test(hdl_toplevel="fifo", test_module="test_fifo")

        There is no compile step: :meth:`build` only records the sources.
        Extra settings: *act_path*, *confs*, *prelude*, *reset*, *random_timing*,
        *actsim_seed*, *timescale*, *settle*, *dut*, *clock*, *chan_pins*,
        *chan_depth* attributes, set before :meth:`test`. With *dut* (the ACT
        process, when it is not the top-level name of the testbench) cocotb
        finds the design under the name of that process.
        """

        supported_gpi_interfaces = {"verilog": ["vpi"]}

        def __init__(self) -> None:
            super().__init__()
            self.act_sources: List[Path] = []
            self.act_path: List[os.PathLike] = []
            self.confs: List[os.PathLike] = []
            self.prelude: List[str] = []
            self.random_timing = False
            self.actsim_seed: Optional[int] = None
            self.reset: Optional[str] = None
            self.timescale: Optional[float] = None
            self.settle: str = DEFAULT_SETTLE
            self.dut: Optional[str] = None
            self.clock: Optional[str] = None
            self.chan_pins: Optional[str] = None
            self.chan_depth: Optional[int] = None

        def _simulator_in_path(self) -> None:
            from .launch import find_actsim

            try:
                find_actsim()
            except LaunchError as err:
                raise SystemExit(f"ERROR: {err}") from None

        def _check_hdl_toplevel_lang(self, hdl_toplevel_lang):
            return "verilog"  # cocotb's VPI layer; the design is ACT

        def build(self, sources=(), parameters=None, hdl_toplevel=None,
                  build_dir="sim_build", waves=False, **ignored) -> None:
            self.act_sources = [Path(s).resolve() for s in sources]
            self.parameters = dict(parameters or {})
            self.hdl_toplevel = hdl_toplevel
            self.build_dir = Path(build_dir).resolve()
            self.build_dir.mkdir(parents=True, exist_ok=True)
            self.waves = bool(waves)

        def _build_command(self):
            return []

        def _test_command(self):
            cmd = [sys.executable, "-m", "cocotb_actsim.launch",
                   "--top", self.sim_hdl_toplevel]
            for s in self.act_sources:
                cmd += ["--source", str(s)]
            for k, v in self.parameters.items():
                cmd += ["--param", f"{k}={v}"]
            for d in self.act_path:
                cmd += ["--act-path", str(d)]
            for c in self.confs:
                cmd += ["--conf", str(c)]
            if self.prelude:
                cmd += ["--prelude", ";".join(self.prelude)]
            if self.dut:
                cmd += ["--dut", self.dut]
            if self.clock:
                cmd += ["--clock", self.clock]
            if self.chan_pins:
                cmd += ["--chan-pins", self.chan_pins]
            if self.chan_depth is not None:
                cmd += ["--chan-depth", str(int(self.chan_depth))]
            if self.reset:
                cmd += ["--reset", self.reset]
            if self.timescale is not None:
                cmd += ["--timescale", repr(float(self.timescale))]
            cmd += ["--settle", self.settle or ""]
            if self.random_timing:
                cmd.append("--random")
            if self.actsim_seed is not None:
                cmd += ["--seed", str(self.actsim_seed)]
            if self.waves:
                cmd += ["--waves", str(self.build_dir / f"{self.sim_hdl_toplevel}.vcd")]
            for a in self.test_args:
                cmd.append(f"--sim-arg={a}")
            return [cmd]

        def _get_include_options(self, includes):
            return []

        def _get_define_options(self, defines):
            return []

        def _get_parameter_options(self, parameters):
            return []


def get_runner(simulator_name: str = "actsim"):
    """Like ``cocotb_tools.runner.get_runner``, with "actsim" added."""
    if simulator_name == "actsim":
        if _Runner is None:
            raise RuntimeError("the runner class needs cocotb 2.x; use run() instead")
        return Actsim()
    from cocotb_tools.runner import get_runner as _get

    return _get(simulator_name)
