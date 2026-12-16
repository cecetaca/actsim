"""Channel ports that the design implements in wires (wire.act): a
two-stage buffer in production rules, driven through the methods of its
channel type.

Run with `--dut wfifo --clock clk --reset rst` on wire_reset.act. On
wire.act itself the circuits are never reset and every test must fail;
the timeouts are there for that run.
"""

import random

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import RisingEdge

from test_chan import DEPTH, data, pulse_reset, recv, send

LIMIT = dict(timeout_time=30, timeout_unit="us")


async def start(dut):
    dut.s.valid.value = 0
    dut.m.ready.value = 0
    dut.rst.value = 0
    cocotb.start_soon(Clock(dut.clk, 10, unit="ns").start())
    await pulse_reset(dut)


@cocotb.test(**LIMIT)
async def test_names(dut):
    await start(dut)
    assert len(dut.s.data) == 2 and len(dut.m.data) == 2
    assert {h._name for h in dut.s} == {"data", "valid", "ready"}
    # an input whose type has no send methods cannot be driven
    assert not hasattr(getattr(dut, "x", None), "valid")


@cocotb.test(**LIMIT)
async def test_order(dut):
    """Every word comes out once, in order, at full speed and with random
    idle cycles and stalls."""
    await start(dut)
    rng = random.Random(7)
    for idle, stall in ((0.0, 0.0), (0.3, 0.4), (0.0, 0.7), (0.6, 0.0)):
        words = [rng.randrange(4) for _ in range(120)]
        cocotb.start_soon(send(dut, dut.s, data(words), idle=idle, rng=rng))
        got = [g["data"] for g in await recv(dut, dut.m, len(words), stall=stall, rng=rng)]
        assert got == words, f"idle {idle}, stall {stall}"


@cocotb.test(**LIMIT)
async def test_capacity(dut):
    """With the output stalled, ready drops and nothing is lost: the pins
    hold one word, the two half buffers one, the input port DEPTH."""
    await start(dut)
    words = [(3 * i + 1) % 4 for i in range(40)]
    sender = cocotb.start_soon(send(dut, dut.s, data(words)))
    for _ in range(30):
        await RisingEdge(dut.clk)
    assert dut.s.ready.value == 0, "ready still high with the output stalled"
    assert dut.m.valid.value == 1 and int(dut.m.data.value) == words[0]
    sender.cancel()
    dut.s.valid.value = 0
    await RisingEdge(dut.clk)
    await RisingEdge(dut.clk)

    got = []
    for _ in range(40):
        await RisingEdge(dut.clk)
        if dut.m.valid.value == 1 and dut.m.ready.value == 1:
            got.append(int(dut.m.data.value))
        dut.m.ready.value = 1
    want = DEPTH + 2
    assert got == words[:want], f"accepted {got}, want {want} words"


@cocotb.test(**LIMIT)
async def test_throughput(dut):
    """The circuit is fast next to the clock: one word per cycle."""
    await start(dut)
    n = 100
    words = [i % 4 for i in range(n)]
    cocotb.start_soon(send(dut, dut.s, data(words)))
    edges = 0
    got = []
    dut.m.ready.value = 1
    while len(got) < n:
        await RisingEdge(dut.clk)
        edges += 1
        if dut.m.valid.value == 1 and dut.m.ready.value == 1:
            got.append(int(dut.m.data.value))
    assert got == words
    if DEPTH >= 2:
        assert edges <= n + 4, f"{n} words took {edges} cycles"


@cocotb.test(**LIMIT)
async def test_reset(dut):
    """A reset empties the ports and the circuits, also in the middle of
    a handshake."""
    await start(dut)
    sender = cocotb.start_soon(send(dut, dut.s, data([1, 2, 3, 0, 1, 2, 3, 0])))
    for _ in range(12):
        await RisingEdge(dut.clk)
    assert dut.m.valid.value == 1
    sender.cancel()
    dut.s.valid.value = 0

    await pulse_reset(dut)
    assert dut.m.valid.value == 0, "a word survived the reset"
    for _ in range(10):
        await RisingEdge(dut.clk)
        assert dut.m.valid.value == 0, "a word from before the reset came out"

    words = [2, 0, 3, 1, 1]
    cocotb.start_soon(send(dut, dut.s, data(words)))
    got = [g["data"] for g in await recv(dut, dut.m, len(words))]
    assert got == words
