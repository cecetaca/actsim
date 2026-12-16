"""pytest plugin: with ``SIM=actsim``, ``cocotb_test.simulator.run`` simulates
the ACT design on actsim, whatever ``simulator=`` the test file asks for. The
test files are not edited; the ACT process and its source come from the
environment (ACT_TOPLEVEL, ACT_SOURCES, ACTSIM_CLOCK, ...).

    SIM=actsim pytest -p cocotb_actsim.pytest_plugin test_foo.py

(installed with pip, the plugin loads by itself and only acts when SIM=actsim)
"""

import os


def pytest_configure(config):
    if os.environ.get("SIM") != "actsim":
        return
    try:
        import cocotb_test.simulator as sim
    except ImportError:
        return
    from . import runner

    def run(simulator=None, **kwargs):
        __tracebackhide__ = True
        return runner.run(**kwargs)

    run.__doc__ = runner.run.__doc__
    sim._run_before_cocotb_actsim = sim.run
    sim.run = run


def pytest_unconfigure(config):
    try:
        import cocotb_test.simulator as sim
    except ImportError:
        return
    orig = getattr(sim, "_run_before_cocotb_actsim", None)
    if orig is not None:
        sim.run = orig
        del sim._run_before_cocotb_actsim
