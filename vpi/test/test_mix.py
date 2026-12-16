"""A design that has its own clock Boolean next to channel ports (mix.act),
with an active-low reset that the design does not have.

Run with `--dut mix --clock clk --reset rst_n=0 --prelude 'set clk 0'`.
"""

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import FallingEdge, RisingEdge


@cocotb.test()
async def test_own_clock_and_active_low_reset(dut):
    dut.s.valid.value = 0
    dut.m.ready.value = 0
    dut.rst_n.value = 1
    cocotb.start_soon(Clock(dut.clk, 10, unit="ns").start())
    for _ in range(3):
        await RisingEdge(dut.clk)
    dut.rst_n.value = 0
    for _ in range(3):
        await RisingEdge(dut.clk)
        assert dut.s.ready.value == 0, "a port is ready while the reset is held"
    dut.rst_n.value = 1
    await RisingEdge(dut.clk)

    # the design's own counter sees the clock the testbench drives
    await FallingEdge(dut.clk)
    n0 = int(dut.n.value)
    for _ in range(5):
        await RisingEdge(dut.clk)
    await FallingEdge(dut.clk)
    assert int(dut.n.value) == n0 + 5, f"n went from {n0} to {int(dut.n.value)}"

    # and the channel ports are clocked by it
    words = list(range(20, 40))
    pending = list(words)
    got = []
    cur = None
    for _ in range(200):
        await RisingEdge(dut.clk)
        if cur is not None and dut.s.valid.value == 1 and dut.s.ready.value == 1:
            cur = None
        if dut.m.valid.value == 1 and dut.m.ready.value == 1:
            got.append(int(dut.m.data.value))
        if cur is None and pending:
            cur = pending.pop(0)
            dut.s.data.value = cur
            dut.s.valid.value = 1
        elif cur is None:
            dut.s.valid.value = 0
        dut.m.ready.value = 1
        if len(got) == len(words):
            break
    assert got == [w + 1 for w in words]

    # the reset restarts the design: its counter starts over (it restarts
    # with clk high, which it counts, and five more edges follow)
    await FallingEdge(dut.clk)
    before = int(dut.n.value)
    assert before >= 25, f"n = {before} before the reset"
    await RisingEdge(dut.clk)
    dut.rst_n.value = 0
    await RisingEdge(dut.clk)
    await RisingEdge(dut.clk)
    dut.rst_n.value = 1
    for _ in range(3):
        await RisingEdge(dut.clk)
    await FallingEdge(dut.clk)
    assert int(dut.n.value) == 6, f"n = {int(dut.n.value)} after the reset"
