"""Reset on a design whose initialization takes simulated time (rinit.act).

Run with `--reset rst`. With RINIT_EXPECT_NO_RESET=1 the test expects the
opposite (the counter survives the reset pulse): the negative control, run
without `--reset`.
"""

import os

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import FallingEdge, RisingEdge, Timer
from cocotb.utils import get_sim_time

NO_RESET = os.environ.get("RINIT_EXPECT_NO_RESET") == "1"


async def count(dut, n):
    for _ in range(n):
        await RisingEdge(dut.clk)
    await FallingEdge(dut.clk)


@cocotb.test()
async def test_reset_with_init_block(dut):
    dut.rst.value = 0
    cocotb.start_soon(Clock(dut.clk, 10, unit="ns").start())
    await count(dut, 6)
    before = int(dut.q.value)
    assert before >= 5, f"counter did not run: q={before}"
    assert dut.ok.value == 0, "Initialize block did not run at start-up"

    # drive rst just before a clock edge, so the clock's timer expires
    # while the design initializes
    await RisingEdge(dut.clk)
    await Timer(4500, unit="ps")
    t0 = get_sim_time("ps")
    dut.rst.value = 1
    await RisingEdge(dut.clk)
    t1 = get_sim_time("ps")
    dut._log.info("first clock edge after reset at %d ps (reset at %d ps)", t1, t0)
    # the reset keeps the time and the testbench's timers
    assert t0 < t1 <= t0 + 50000, f"clock edge at {t1} ps after a reset at {t0} ps"
    await count(dut, 2)
    held = int(dut.q.value)
    dut.rst.value = 0
    await count(dut, 4)
    after = int(dut.q.value)
    assert dut.ok.value == 0, "Initialize block did not finish after reset"

    if NO_RESET:
        assert held == before + 1, f"q={held}, want {before + 1} (no reset)"
        assert after == held + 4, f"q={after}, want {held + 4}"
    else:
        assert held == 0, f"q={held} after reset, want 0"
        assert after == 4, f"q={after} four cycles after reset, want 4"


@cocotb.test()
async def test_second_test_starts_clean(dut):
    """The clock of the previous test is gone; a reset pulse clears the count."""
    dut.rst.value = 0
    cocotb.start_soon(Clock(dut.clk, 10, unit="ns").start())
    await RisingEdge(dut.clk)
    dut.rst.value = 1
    await count(dut, 2)
    dut.rst.value = 0
    await count(dut, 3)
    q = int(dut.q.value)
    if NO_RESET:
        assert q > 3, f"q={q}"
    else:
        assert q == 3, f"q={q} three cycles after reset, want 3"
