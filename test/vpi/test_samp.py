"""cocotb smoke tests on actsim: a clocked sampler with plain bool/int ports."""

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import (
    ClockCycles,
    Combine,
    FallingEdge,
    First,
    NextTimeStep,
    ReadOnly,
    ReadWrite,
    RisingEdge,
    Timer,
)
from cocotb.utils import get_sim_time


async def start(dut):
    dut.d.value = 0
    dut.din.value = 0
    cocotb.start_soon(Clock(dut.clk, 10, unit="ns").start())
    await RisingEdge(dut.clk)
    await RisingEdge(dut.clk)


@cocotb.test()
async def test_registered(dut):
    """q/qd follow d/din one clock later, exactly like a flop in an RTL simulator."""
    await start(dut)
    seq = [(1, 0x12), (0, 0x34), (1, 0xFF), (1, 0x00), (0, 0xA5)]
    prev = None
    for d, din in seq:
        dut.d.value = d
        dut.din.value = din
        await RisingEdge(dut.clk)
        # right after the edge the flop has not updated yet (same as Verilog NBA)
        if prev is not None:
            assert int(dut.q.value) == prev[0], f"q={dut.q.value} want {prev[0]}"
            assert int(dut.qd.value) == prev[1], f"qd={dut.qd.value} want {prev[1]}"
        await ReadOnly()
        # at the end of the time step it has
        assert int(dut.q.value) == d
        assert int(dut.qd.value) == din
        prev = (d, din)
        await RisingEdge(dut.clk)
    assert len(dut.din) == 8
    assert len(dut.qd) == 8


@cocotb.test()
async def test_time_and_triggers(dut):
    await start(dut)
    t0 = get_sim_time("ns")
    await Timer(25, unit="ns")
    assert get_sim_time("ns") - t0 == 25
    await RisingEdge(dut.clk)
    t1 = get_sim_time("ns")
    await ClockCycles(dut.clk, 3)
    assert get_sim_time("ns") - t1 == 30
    await FallingEdge(dut.clk)
    assert get_sim_time("ns") - t1 == 35
    assert str(dut.clk.value) == "0"
    # First / Combine
    r = await First(Timer(1, unit="ns"), RisingEdge(dut.clk))
    assert isinstance(r, Timer)
    await Combine(Timer(2, unit="ns"), RisingEdge(dut.clk))
    assert str(dut.clk.value) == "1"
    # ReadWrite then ReadOnly in one time step
    t2 = get_sim_time("step")
    await ReadWrite()
    await ReadOnly()
    assert get_sim_time("step") == t2
    await NextTimeStep()
    assert get_sim_time("step") > t2


@cocotb.test()
async def test_write_in_readonly_is_refused(dut):
    await start(dut)
    await ReadOnly()
    try:
        dut.d.value = 1
    except Exception as e:
        cocotb.log.info("refused as expected: %s", type(e).__name__)
    else:
        raise AssertionError("write in ReadOnly was accepted")
    await RisingEdge(dut.clk)


@cocotb.test()
async def test_discovery(dut):
    await start(dut)
    names = sorted(h._name for h in dut)
    cocotb.log.info("children: %s", names)
    assert names == ["clk", "d", "din", "q", "qd"], names
    assert not hasattr(dut, "nosuch")
    assert type(dut.clk).__name__ == "LogicObject"
    assert type(dut.din).__name__ == "LogicArrayObject"


@cocotb.test()
async def test_wide_values(dut):
    await start(dut)
    for v in (0, 1, 0x80, 0xFF, 0x5A):
        dut.din.value = v
        await RisingEdge(dut.clk)
        await ReadOnly()
        assert int(dut.qd.value) == v
        assert str(dut.qd.value) == format(v, "08b")
        await RisingEdge(dut.clk)


@cocotb.test(expect_fail=True)
async def test_negative_control(dut):
    """Must fail: claims q follows d in the same cycle before the edge."""
    await start(dut)
    dut.d.value = 1
    await FallingEdge(dut.clk)
    dut.d.value = 0
    await RisingEdge(dut.clk)
    await ReadOnly()
    assert int(dut.q.value) == 1
