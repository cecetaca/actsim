"""Channel ports shown as valid/ready pins (chan.act).

Run with `--dut chantest --clock clk --reset rst`. CHAN_DEPTH is the value
given to --chan-depth (default 2): the capacity and throughput checks
depend on it.
"""

import os
import random

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import ReadOnly, RisingEdge

DEPTH = int(os.environ.get("CHAN_DEPTH", "2"))


async def start(dut):
    for port in (dut.s, dut.bs, dut.ss, dut.pa, dut.pb, dut.ws,
                 dut.arr[0], dut.arr[1], dut.arr[2]):
        port.valid.value = 0
    for port in (dut.m, dut.bm, dut.sm, dut.pm, dut.g, dut.wm,
                 dut.arrm[0], dut.arrm[1], dut.arrm[2]):
        port.ready.value = 0
    dut.rst.value = 0
    cocotb.start_soon(Clock(dut.clk, 10, unit="ns").start())
    await pulse_reset(dut)


async def pulse_reset(dut):
    await RisingEdge(dut.clk)
    dut.rst.value = 1
    await RisingEdge(dut.clk)
    await RisingEdge(dut.clk)
    dut.rst.value = 0
    await RisingEdge(dut.clk)


async def send(dut, port, words, idle=0.0, rng=None):
    """Drive words (dicts of pin name -> value); returns the edge count at
    which each one was taken."""
    rng = rng or random.Random(1)
    pending = list(words)
    cur = None
    taken = []
    n = 0
    while True:
        await RisingEdge(dut.clk)
        n += 1
        if cur is not None and port.valid.value == 1 and port.ready.value == 1:
            taken.append(n)
            cur = None
        if cur is None:
            if not pending:
                port.valid.value = 0
                return taken
            if rng.random() < idle:
                port.valid.value = 0
                continue
            cur = pending.pop(0)
            for k, v in cur.items():
                getattr(port, k).value = v
            port.valid.value = 1


async def recv(dut, port, count, fields=("data",), stall=0.0, rng=None):
    """Take count words; checks that valid and the data hold while stalled."""
    rng = rng or random.Random(2)
    got = []
    shown = None
    while len(got) < count:
        await RisingEdge(dut.clk)
        if port.valid.value == 1:
            word = {f: int(getattr(port, f).value) for f in fields}
            if shown is not None:
                assert word == shown, f"data changed while stalled: {shown} -> {word}"
            if port.ready.value == 1:
                got.append(word)
                shown = None
            else:
                shown = word
        else:
            assert shown is None, "valid dropped before the word was taken"
        port.ready.value = 0 if rng.random() < stall else 1
    port.ready.value = 0
    return got


def data(values):
    return [{"data": v} for v in values]


@cocotb.test()
async def test_names(dut):
    await start(dut)
    names = {h._name for h in dut}
    for want in ("clk", "rst", "s", "m", "bs", "ss", "sm", "pa", "pm", "g", "ws"):
        assert want in names, f"{want} not found by iteration: {sorted(names)}"
    assert "unused" not in names and "nd" not in names
    assert not hasattr(dut, "unused"), "a port that nothing uses has pins"
    assert not hasattr(dut, "nd"), "a port without direction has pins"

    assert len(dut.s.data) == 8
    assert len(dut.pm.data) == 9
    assert len(dut.ws.data) == 600
    assert len(dut.ss.p_a) == 4 and len(dut.ss.p_wide) == 70 and len(dut.ss.k) == 3
    assert not hasattr(dut.ss, "p_none"), "a field of no bits has a pin"
    pins = {h._name for h in dut.ss}
    assert pins == {"p_a", "p_b", "p_wide", "k", "valid", "ready"}, pins

    # the flat names are the same nets
    dut.s_data.value = 0x5A
    dut.s.valid.value = 0
    await RisingEdge(dut.clk)
    await ReadOnly()
    assert int(dut.s.data.value) == 0x5A
    assert dut.s_valid.value == dut.s.valid.value
    assert dut.m_ready.value == dut.m.ready.value
    assert len(list(dut.arr)) == 3


@cocotb.test()
async def test_edge_timing(dut):
    """The pins a port drives change after the clock edge, like the outputs
    of a register: a read at the edge sees the old value, a read in the
    ReadOnly phase of the same time step the new one."""
    await start(dut)
    seen = []
    for _ in range(6):
        await RisingEdge(dut.clk)
        at_edge = (int(dut.g.valid.value), int(dut.s.ready.value))
        await ReadOnly()
        after = (int(dut.g.valid.value), int(dut.s.ready.value))
        seen.append((at_edge, after))
    # the generator's first word reaches the pins at one of these edges
    rises = [i for i, (a, b) in enumerate(seen) if a[0] == 0 and b[0] == 1]
    assert len(rises) == 1, f"valid did not rise between an edge and its ReadOnly: {seen}"
    # and every value seen at an edge is the one seen after the edge before
    for (a, _), (_, prev) in zip(seen[1:], seen[:-1]):
        assert a == prev, f"a pin changed between two edges: {seen}"
    assert seen[-1][1] == (1, 1)


@cocotb.test()
async def test_plain(dut):
    """s -> +1 -> m with random idle cycles and stalls: all words, in order."""
    await start(dut)
    words = [random.randrange(256) for _ in range(200)]
    cocotb.start_soon(send(dut, dut.s, data(words), idle=0.3))
    got = await recv(dut, dut.m, len(words), stall=0.4)
    assert [g["data"] for g in got] == [(w + 1) % 256 for w in words]


@cocotb.test()
async def test_capacity(dut):
    """With the output stalled, ready drops and nothing is lost: the pins
    hold one word, the process one, the input port DEPTH."""
    await start(dut)
    sender = cocotb.start_soon(send(dut, dut.s, data(range(40))))
    for _ in range(30):
        await RisingEdge(dut.clk)
    assert dut.s.ready.value == 0, "ready still high with the output stalled"
    assert dut.m.valid.value == 1
    await ReadOnly()
    first = int(dut.m.data.value)
    assert first == 1
    for _ in range(5):
        await RisingEdge(dut.clk)
        assert dut.m.valid.value == 1 and int(dut.m.data.value) == first
    sender.cancel()
    dut.s.valid.value = 0
    await RisingEdge(dut.clk)
    await RisingEdge(dut.clk)

    # what was accepted comes out, and nothing else
    got = []
    for _ in range(40):
        await RisingEdge(dut.clk)
        if dut.m.valid.value == 1 and dut.m.ready.value == 1:
            got.append(int(dut.m.data.value))
        dut.m.ready.value = 1
    want = DEPTH + 2
    assert got == list(range(1, want + 1)), f"accepted {got}, want {want} words"


@cocotb.test()
async def test_throughput(dut):
    """A design that keeps up moves one word per clock cycle. With a depth
    of 1 it is one word every other cycle: the one-place process is busy
    at the edge after it took a word, so the port's only place stays full
    for a cycle."""
    await start(dut)
    n = 100
    sender = cocotb.start_soon(send(dut, dut.s, data(range(n))))
    edges = 0
    got = []
    dut.m.ready.value = 1
    while len(got) < n:
        await RisingEdge(dut.clk)
        edges += 1
        if dut.m.valid.value == 1 and dut.m.ready.value == 1:
            got.append(int(dut.m.data.value))
    taken = await sender
    assert got == [(i + 1) % 256 for i in range(n)]
    if DEPTH >= 2:
        assert taken == list(range(taken[0], taken[0] + n)), "an input cycle was skipped"
        assert edges <= n + 4, f"{n} words took {edges} cycles"
    else:
        assert edges <= 2 * n + 4, f"{n} words took {edges} cycles"


@cocotb.test()
async def test_bool(dut):
    await start(dut)
    words = [random.randrange(2) for _ in range(50)]
    cocotb.start_soon(send(dut, dut.bs, data(words), idle=0.2))
    got = await recv(dut, dut.bm, len(words), stall=0.2)
    assert [g["data"] for g in got] == [1 - w for w in words]


@cocotb.test()
async def test_struct(dut):
    """Fields of a structure, one of them nested and wider than 64 bits."""
    await start(dut)
    fields = ("p_a", "p_b", "p_wide", "k")
    words = [
        {"p_a": random.randrange(16), "p_b": random.randrange(2),
         "p_wide": random.getrandbits(70), "k": random.randrange(8)}
        for _ in range(60)
    ]
    words[0]["p_wide"] = (1 << 70) - 1
    words[1]["p_wide"] = 1 << 69
    cocotb.start_soon(send(dut, dut.ss, words, idle=0.2))
    got = await recv(dut, dut.sm, len(words), fields=fields, stall=0.3)
    want = [
        {"p_a": w["p_a"], "p_b": 1 - w["p_b"], "p_wide": w["p_wide"],
         "k": (w["k"] + 1) % 8}
        for w in words
    ]
    assert got == want


@cocotb.test()
async def test_wide(dut):
    await start(dut)
    words = [random.getrandbits(600) for _ in range(20)] + [(1 << 600) - 1, 1 << 599, 0]
    cocotb.start_soon(send(dut, dut.ws, data(words)))
    got = await recv(dut, dut.wm, len(words), stall=0.2)
    assert [g["data"] for g in got] == words


@cocotb.test()
async def test_probed_inputs(dut):
    """The design waits on probes of pa and pb: a word offered on the pins
    must be visible to them."""
    await start(dut)
    a = list(range(0, 60))
    b = list(range(100, 160))
    cocotb.start_soon(send(dut, dut.pa, data(a), idle=0.3, rng=random.Random(3)))
    cocotb.start_soon(send(dut, dut.pb, data(b), idle=0.3, rng=random.Random(4)))
    got = [g["data"] for g in await recv(dut, dut.pm, len(a) + len(b), stall=0.2)]
    assert [g for g in got if g < 256] == a
    assert [g - 256 for g in got if g >= 256] == b


@cocotb.test()
async def test_probed_input_throughput(dut):
    await start(dut)
    n = 60
    cocotb.start_soon(send(dut, dut.pa, data(range(n))))
    edges = 0
    got = []
    dut.pm.ready.value = 1
    while len(got) < n:
        await RisingEdge(dut.clk)
        edges += 1
        if dut.pm.valid.value == 1 and dut.pm.ready.value == 1:
            got.append(int(dut.pm.data.value))
    assert got == list(range(n))
    limit = n + 4 if DEPTH >= 2 else 2 * n + 4
    assert edges <= limit, f"{n} words took {edges} cycles (depth {DEPTH})"


@cocotb.test()
async def test_probed_output(dut):
    """The design waits on a probe of its output before it sends."""
    await start(dut)
    got = [g["data"] for g in await recv(dut, dut.g, 30, stall=0.3)]
    assert got == list(range(30))


@cocotb.test()
async def test_array(dut):
    await start(dut)
    words = [[random.randrange(200) for _ in range(30)] for _ in range(3)]
    tasks = []
    for i in range(3):
        cocotb.start_soon(send(dut, dut.arr[i], data(words[i]), idle=0.2,
                               rng=random.Random(10 + i)))
        tasks.append(cocotb.start_soon(
            recv(dut, dut.arrm[i], 30, stall=0.2, rng=random.Random(20 + i))))
    for i in range(3):
        got = [g["data"] for g in await tasks[i]]
        assert got == [w + 10 for w in words[i]], f"port {i}"


@cocotb.test()
async def test_reset(dut):
    """A reset empties the ports and the design."""
    await start(dut)
    sender = cocotb.start_soon(send(dut, dut.s, data(range(50, 90))))
    for _ in range(20):
        await RisingEdge(dut.clk)
    assert dut.m.valid.value == 1
    # the generator has a word on its pins too
    assert dut.g.valid.value == 1 and int(dut.g.data.value) == 0
    dut.g.ready.value = 1
    for _ in range(3):
        await RisingEdge(dut.clk)
    dut.g.ready.value = 0
    sender.cancel()
    dut.s.valid.value = 0

    await pulse_reset(dut)
    assert dut.m.valid.value == 0, "a word survived the reset"
    for _ in range(10):
        await RisingEdge(dut.clk)
        assert dut.m.valid.value == 0, "a word from before the reset came out"

    cocotb.start_soon(send(dut, dut.s, data(range(5))))
    got = [g["data"] for g in await recv(dut, dut.m, 5)]
    assert got == [1, 2, 3, 4, 5]
    got = [g["data"] for g in await recv(dut, dut.g, 3)]
    assert got == [0, 1, 2], f"the generator did not start over: {got}"
