"""cocotb testbench for a valid/ready FIFO.

Nothing here is specific to actsim: it drives clk, rst and two valid/ready
ports by name, as it would for an RTL FIFO with the same pins.
"""

import itertools
import random

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import RisingEdge


async def reset(dut):
    dut.rst.setimmediatevalue(0)
    dut.s.valid.setimmediatevalue(0)
    dut.s.data.setimmediatevalue(0)
    dut.m.ready.setimmediatevalue(0)
    cocotb.start_soon(Clock(dut.clk, 10, unit="ns").start())
    await pulse_reset(dut)


async def pulse_reset(dut):
    await RisingEdge(dut.clk)
    dut.rst.value = 1
    await RisingEdge(dut.clk)
    await RisingEdge(dut.clk)
    dut.rst.value = 0
    await RisingEdge(dut.clk)


async def source(dut, words, idle):
    """Drive words on s; a word is taken on an edge where valid and ready were high."""
    port = dut.s
    pending = list(words)
    cur = None
    while True:
        await RisingEdge(dut.clk)
        if cur is not None and port.valid.value == 1 and port.ready.value == 1:
            cur = None
        if cur is None:
            if not pending:
                port.valid.value = 0
                return
            if next(idle):
                port.valid.value = 0
                continue
            cur = pending.pop(0)
            port.data.value = cur
            port.valid.value = 1


async def sink(dut, count, stall):
    port = dut.m
    got = []
    while len(got) < count:
        await RisingEdge(dut.clk)
        if port.valid.value == 1 and port.ready.value == 1:
            got.append(int(port.data.value))
        port.ready.value = 0 if next(stall) else 1
    port.ready.value = 0
    return got


def never():
    return itertools.repeat(0)


def three_of_four():
    return itertools.cycle([1, 1, 1, 0])


def randomly():
    rng = random.Random(7)
    return (rng.random() < 0.5 for _ in itertools.count())


@cocotb.test()
@cocotb.parametrize(
    idle=[never, three_of_four, randomly],
    stall=[never, three_of_four, randomly],
)
async def test_order(dut, idle, stall):
    """Every word comes out once, in order, under any idle/backpressure pattern."""
    await reset(dut)
    width = len(dut.s.data)
    rng = random.Random(1)
    words = [rng.getrandbits(width) for _ in range(200)]
    cocotb.start_soon(source(dut, words, idle()))
    got = await sink(dut, len(words), stall())
    assert got == words


@cocotb.test()
async def test_backpressure(dut):
    """With the output stalled, the input must stop accepting: nothing is dropped."""
    await reset(dut)
    words = list(range(1, 33))
    src = cocotb.start_soon(source(dut, words, never()))
    for _ in range(50):
        await RisingEdge(dut.clk)
    assert not src.done(), "the source finished although nothing was read"
    assert dut.s.ready.value == 0, "ready stayed high with the FIFO full"
    got = await sink(dut, len(words), never())
    assert got == words


@cocotb.test()
async def test_reset_clears(dut):
    """Reset empties the FIFO: words left inside by an abandoned transfer are gone."""
    await reset(dut)
    stale = cocotb.start_soon(source(dut, list(range(0xA0, 0xA8)), never()))
    for _ in range(20):
        await RisingEdge(dut.clk)
    assert not stale.done(), "the FIFO took 8 words with nothing read"
    stale.cancel()
    dut.s.valid.value = 0
    await pulse_reset(dut)
    assert dut.m.valid.value == 0, "output still valid right after reset"
    words = list(range(1, 17))
    cocotb.start_soon(source(dut, words, never()))
    got = await sink(dut, len(words), never())
    assert got == words


@cocotb.test()
async def test_idle_output(dut):
    """Nothing in, nothing out."""
    await reset(dut)
    dut.m.ready.value = 1
    for _ in range(20):
        await RisingEdge(dut.clk)
        assert dut.m.valid.value == 0
