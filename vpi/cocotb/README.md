# cocotb on actsim

Run a [cocotb](https://www.cocotb.org) testbench on an ACT design, with
actsim as the simulator. The Python test file is the one used for the
(System)Verilog version of the design; the Makefile's `SIM` picks the
backend:

    make SIM=verilator      # SystemVerilog DUT (or icarus, xcelium, ...)
    make SIM=actsim         # ACT DUT

actsim loads cocotb's stock VPI library (see [../README.md](../README.md)
for that side); cocotb is not patched or rebuilt. The ACT design is
simulated as it is: it needs no clock, no reset, no pins and no wrapper.
actsim shows each channel port of the design to the testbench as clocked
valid/ready pins, and makes the clock and the reset signal the testbench
drives.

This folder is the cocotb side. Nothing in it is compiled into actsim, and
actsim's own build does not look at it.

| Path | What |
|---|---|
| `cocotb_actsim/` | Python package: the Makefile (`makefiles/Makefile.actsim`), the launcher, a cocotb-test style `run()`, a pytest plugin, a cocotb 2.x runner class |
| `examples/fifo/` | A CHP FIFO with its own cocotb test |
| `examples/taxi_axis_register/`, `examples/taxi_axis_arb_mux/` | Makefiles that run the unchanged cocotb tests of [taxi](https://github.com/fpganinja/taxi) on ACT ports of two of its modules and on the RTL |
| `build_local.sh` | Builds actsim in a folder of its own, without installing |

## Setup

Build actsim from this checkout in the usual way. To try it without
touching an ACT installation, build it apart:

    vpi/cocotb/build_local.sh <build folder>

The script copies the sources to the build folder and builds
`actsim.<arch>_<os>` there against `$ACT_HOME`. It installs nothing (which
is why it skips actsim's `simlib` sub-folder), and without
`XYCE_BUILD=<Xyce build folder>` the binary has no Xyce support.

Point `ACTSIM` at the binary; the default is the `actsim` on `PATH`. The
launcher checks that the binary has VPI support.

Python needs cocotb (2.0.1 is the version this was tried with). The package
here needs no installation: the Makefile puts it on `PYTHONPATH` by itself.

## Running a test

### From a test Makefile

cocotb's `Makefile.sim` rejects simulator names it does not know, so the
Makefile chooses the include:

    ifeq ($(SIM),actsim)
        ACT_TOPLEVEL     = taxi::axis::axis_register
        ACT_SOURCES      = <the ACT file that defines it>
        ACT_INCLUDE_DIRS = <folders for ACT imports>
        ACTSIM_CLOCK     = clk
        ACTSIM_RESET     = rst
        ACTSIM_CHAN_PINS = tvalid tready tdata
        include <actsim checkout>/vpi/cocotb/cocotb_actsim/makefiles/Makefile.actsim
    else
        include $(shell cocotb-config --makefiles)/Makefile.sim
    endif

(`python -m cocotb_actsim.config --makefile` prints that path; `pip install -e
vpi/cocotb` would add it as the command `cocotb-actsim-config`, which has not
been tried yet.) `COCOTB_TOPLEVEL`, `COCOTB_TEST_MODULES`,
`COCOTB_TEST_FILTER`, `COCOTB_RESULTS_FILE`, `SIM_ARGS` and `WAVES=1` (VCD
in `$(SIM_BUILD)`) work as usual. The variables specific to actsim:

| Variable | Meaning |
|---|---|
| `ACT_SOURCES` | The ACT file that defines the process; any further files are only dependencies of the Makefile (ACT imports them) |
| `ACT_TOPLEVEL` | The ACT process to simulate (it may be in a namespace, `ns::proc`). Without it, the process is `$(COCOTB_TOPLEVEL)`. A process that `ACT_SOURCES` imports instead of defining is taken as it is named, without template arguments |
| `ACT_INCLUDE_DIRS` | Folders added to `ACT_PATH` |
| `ACT_CONF` | Extra actsim configuration files |
| `ACTSIM` | The actsim binary |
| `ACTSIM_CLOCK` | Name of the clock the testbench drives. Turns on the valid/ready pins of the channel ports: see [Channel ports](#channel-ports) |
| `ACTSIM_CHAN_PINS` | Names of the valid, ready and data pins (default `valid ready data`; `tvalid tready tdata` for AXI-Stream) |
| `ACTSIM_CHAN_DEPTH` | Words an input port takes ahead of the design before `ready` drops (default 2) |
| `ACTSIM_RESET` | Name of the reset the testbench drives (`rst`, or `rst_n=0` for active low): see [Reset](#reset) |
| `ACTSIM_PRELUDE` | actsim commands run before the test, separated by `;` (`set en 1; set mode 0`) |
| `ACTSIM_SETTLE` | actsim commands run last before the test (default: none), e.g. `cycle` to run the design until it is at rest, for a testbench that reads at time 0 signals the design sets when it starts |
| `ACTSIM_RANDOM`, `ACTSIM_SEED` | `1`: random delays (actsim's `random`); their seed |
| `ACTSIM_TIMESCALE` | The time unit in seconds: see [Time](#time) |

Exported `PARAM_<NAME>` variables become the template arguments of the
process, matched by name against its `template<pint ...; pbool ...>`. Those
the process does not declare are reported and ignored.

The Verilog testbench usually has a wrapper module (`test_<mod>.sv`) as its
top level. On actsim the top level is the ACT design itself, and cocotb
finds it under the name of its process (the launcher sets `COCOTB_TOPLEVEL`
for that run). A test only notices if it uses the name of `dut`.

### The other ways in

All of them read the variables of the table from the environment, and take
the same settings as options, keywords or attributes. The one list of them
is the class `Settings` in `cocotb_actsim/launch.py`.

**pytest (cocotb-test).** Test files that call
`cocotb_test.simulator.run(simulator="verilator", ...)` run on actsim
without an edit. The plugin replaces that function when `SIM=actsim`:

    SIM=actsim ACTSIM=<binary> PYTHONPATH=<actsim checkout>/vpi/cocotb \
      ACT_TOPLEVEL=taxi::axis::axis_register ACT_SOURCES=<file> ACT_INCLUDE_DIRS=<folder> \
      ACTSIM_CLOCK=clk ACTSIM_RESET=rst ACTSIM_CHAN_PINS='tvalid tready tdata' \
      pytest -p cocotb_actsim.pytest_plugin test_foo.py

**The command line.** `--help` lists the options:

    COCOTB_TEST_MODULES=test_fifo python -m cocotb_actsim.launch \
        --dut fifo --source fifo.act --clock clk --reset rst --check

**The cocotb 2.x runner class:**

    runner = cocotb_actsim.runner.get_runner("actsim")
    runner.clock, runner.reset = "clk", "rst"
    runner.build(sources=["fifo.act"], hdl_toplevel="fifo", parameters={"W": 8})
    runner.test(hdl_toplevel="fifo", test_module="test_fifo")

What the launcher does is short: it finds cocotb's VPI library
(`cocotb-config --lib-name-path vpi icarus`), and starts `actsim -l <that
library> <file> <process>` with a script on its standard input that ends in
`vpi_run`. It prints both. actsim exits with status 0 whatever the tests
did; the Makefile and `run()` read the results file.

## What a test sees

| In the ACT design | What the testbench finds |
|---|---|
| the simulated process | `dut` |
| a process instance `x` | `dut.x`; instance arrays index and iterate |
| `bool` | 1-bit net, values `0`, `1`, `x` |
| `int<W>` | W-bit register |
| `bool x[N]` | N-bit vector `[N-1:0]`, with bit select |
| other channels, structures, template parameters | not visible |

A design with real pins (`bool`, `int` ports) needs no more: the testbench
drives and reads them directly, clock and valid/ready pins included.

### Channel ports

An ACT design written in CHP has channels and no clock, while the cocotb
test talks to pins: `dut.clk`, `dut.rst`, `dut.s_axis.tvalid`. With
`ACTSIM_CLOCK`, actsim's VPI layer is the other end of every channel port
of the simulated process, and shows the testbench this:

| In the ACT design | What the testbench finds |
|---|---|
| nothing | `dut.clk` and `dut.rst` (the names given), made by actsim; a design that has such a `bool` keeps its own |
| port `chan?(int<W>) c` or `chan!(int<W>) c` | `dut.c.valid`, `dut.c.ready`, `dut.c.data` (W bits) |
| a channel of `bool` | the same, `data` 1 bit |
| a channel of a structure | one pin per field, under the field's name (`dut.s_axis.tdata`, `dut.s_axis.tlast`); a nested field is `outer_inner`; a field of no bits has no pin |
| an array of channel ports `c[N]` | `dut.c[i]`, `len(dut.c)`, `for port in dut.c` |
| the same pins, flat | `dut.c_valid`, `dut.c_ready`, `dut.c_data` (not for arrays) |

So what has to match the Verilog module is the names: the ports (`s_axis`,
`m_axis`), the fields of the structure a channel carries, and the template
parameters. When they do not, an ACT process whose own ports have the
Verilog names and are connected to the design's is enough: it has no clock
and no logic.

The pins follow the usual rule: a word moves at a rising clock edge at which
valid and ready are both 1.

- **Reading.** The layer reads the pins at the rising edge, after all the
  writes the testbench made in the same batch as the clock's, as a flip-flop
  would.
- **Writing.** The pins it drives (`ready` of a port the design receives on;
  `valid` and the data of a port the design sends on) change after the
  callbacks of that clock edge have run, like the outputs of a register. A
  test that reads at `RisingEdge` sees the values from before the edge; one
  that waits for `ReadOnly` sees the new ones. This is what an RTL simulator
  shows.
- **Towards the design** the layer is an ordinary sender or receiver, as a
  CHP process would be. A word taken from the testbench is sent on the
  channel and waits there until the design receives it; a word the design
  sends is received when the pins are free. The design's probes (`#c`) see
  both.
- **A port the design sends on** holds one word, the one on the pins. The
  design's next send waits until the testbench has taken it.
- **A port the design receives on** takes up to `ACTSIM_CHAN_DEPTH` words
  that the design has not received yet, then drops `ready`. With 2, a
  design that keeps up moves one word per clock cycle. With 1 it is one
  word every other cycle whenever the design is busy at the edge.

The design never sees the clock, and its speed does not matter for
correctness: a slow design only makes `ready` and `valid` come later. No
delay settings are involved.

Not shown as pins, each with a line in the log at start-up: a channel port
without a direction (`chan(T) c`), a two-way (exchange) channel, a
structure that holds an array, and a port that nothing in the design uses.

### A design in circuits

The same test also runs on the design after synthesis, simulated at the
level of its production rules. Only the Makefile differs, here for
`examples/fifo` synthesized with `synth2 -F ring -C bd2` (`make PRS=1`
there does all of it):

    ACT_SOURCES  = fifo_prs.act       # imports the output of synthesis, see below
    ACT_TOPLEVEL = ring_fifo_38_4     # the process that synthesis wrote for fifo<8>
    SIM_ARGS     = -ref=1             # actsim: simulate the refinement, not the CHP

After synthesis a channel port is a set of wires (request, acknowledge and
data for bundled data; rails and enable for dual rail), and its type says
in its `methods` how a CHP process sends and receives on them. The layer
runs those methods on the wires of the port, as actsim does for a CHP
process that talks to a circuit, and shows the testbench the same
valid/ready/data pins as before. The log says so at start-up:

    actsim-vpi: 2 of them are implemented in circuits: driven through the
    methods of the channel type; the design is initialized again

- **The circuits need their reset.** In ACT that is a global `Initialize`
  block, which the file written by synthesis does not have. The source of
  the run is therefore a small file that imports it and adds the block (the
  top process then comes from an import, and is taken as it is named):

      import "fifo_syn.act";
      Initialize { actions { Reset+ }; actions { Reset- } }

  The block cannot be in the CHP source: actsim stops when nothing in the
  design uses `Reset`. Without it every gate stays unknown, the layer
  warns (`the wires that the design drives are X after its
  initialization`), and no word moves. `ACTSIM_RESET` works as for CHP:
  the design is built again and the block runs again.
- **The channel type must have the methods**: `send_init`, `set`,
  `send_up`, `send_rest` for a port the design receives on, `recv_init`,
  `get`, `recv_up`, `recv_rest` for one it sends on. The types of ACT's
  synthesis libraries have them. A port whose type lacks them is reported
  and not shown, and so is a circuit-level channel that carries a
  structure.
- **Random delays** (`ACTSIM_RANDOM`) are for circuits that do not depend
  on delays, such as QDI ones. A bundled-data design relies on its delay
  lines: with random gate delays it delivers wrong data, in plain actsim
  too.
- A word the design offers on its wires is on the pins at the next clock
  edge, and the acknowledge follows; a word from the testbench is sent as
  soon as the wires allow. As with CHP, a circuit that keeps up moves one
  word per clock cycle.

### Time

One actsim time unit is one simulator step; with the default
`sim.device.timescale` of 10 ps cocotb sees a precision of 10 ps, so use
clock periods that are multiples of it. `ACTSIM_TIMESCALE` (seconds, a power
of ten) changes the unit. With `ACTSIM_RANDOM=1` one statement can take up
to 65535 units, so the launcher makes the unit 1 fs for those runs: the
design then stays fast next to the clock.

Within one time step the order is that of a Verilog simulator: the events,
each followed by its value-change callbacks; then the pending
`signal.value = ...` writes and the ReadWrite callbacks, repeating while
anything new happens at that time; then the ReadOnly callbacks, where
writes are refused.

## Reset

A CHP design has no reset pin. With `ACTSIM_RESET = rst` actsim
re-initializes the whole design each time the test drives that signal from
another value to its active level: every process starts again from its
first statement, channels and variables are empty, pending events of the
design are dropped. This is what a test's reset pulse does to RTL, and it
keeps data left behind by a failed test out of the next one. Without the
variable the design is only initialized once, at time 0.

The channel ports are emptied by the same reset: words waiting in them are
gone, `valid` and `ready` drop, and they stay idle at clock edges for as
long as the reset is held.

Kept across a reset: simulated time, cocotb's timers and callbacks (the
clock keeps running), the values the test or the prelude has driven, watch
and trace points, an open VCD, random-delay mode and its seed. Each reset
prints one line:

    actsim-vpi: design re-initialized at time 1000 (`rst' driven to 1)

- With a clock given, a reset name the design does not have is created, like
  the clock. A mistyped name therefore does not stop the run: the test fails
  when it looks for its own reset signal, and actsim warns at the end about
  the signal nobody used. Without a clock the name must be a `bool` of the
  design, and the run refuses to start otherwise.
- Only a change to the active level counts. If a test is stopped while it
  holds reset active, the next test's reset pulse is not a change and does
  nothing; pulse inactive first in that case.
- A design with a global `Initialize { }` block, or with channels split
  into wires, takes simulated time to initialize (1 ns for a two-block
  `Initialize`, plus the time its gates need to settle: 33 ns for the slow
  ring of `vpi/test/rinit.act`). Timers that expire during that time
  fire right after it, so the clock edge in progress is stretched once.
- The design is built again from the elaborated netlist on every reset.
- It is initialized with its own delays also when random delays are on, as
  at start-up, where actsim initializes the design before any command. The
  random delays apply again from the end of the initialization.

## Limits

- **Not cycle-accurate.** The ACT design does what the RTL does, not when.
  Tests on data, order within a stream, and backpressure carry over; a test
  that expects an exact cycle count, an exact capacity, or the RTL's
  arbitration order may differ. taxi's `run_arb_test` is such a test: it
  expects the order in which the clocked RTL arbiter serves requests that
  arrive together. An asynchronous arbiter promises no such order, so the
  test passes with actsim's default delays and can fail with random ones.
- **Only valid/ready interfaces map onto channels.** An interface without
  backpressure, with credits, or with its own framing (a MAC's XGMII pins)
  has no channel to stand in for it.
- **Every pin the test touches must exist.** A Verilog-only pin (an enable,
  a status output) with no counterpart in the ACT design is not found, and
  the test fails there. So is a variable the design never uses: it has no
  state in actsim.
- **Structure-typed ports** (a `deftype` bundle of wires as a port) are not
  visible yet.
- **Circuit-level channels** are driven through the methods of their type
  (see [A design in circuits](#a-design-in-circuits)). Not handled: a type
  without those methods, a circuit-level channel that carries a structure,
  and a channel that circuits use at both ends or that CHP and circuits
  share at the design's end.
- **The pins made by the layer are not in the VCD** (`clk`, `rst`, valid,
  ready, data): `WAVES=1` dumps the design, where the same words appear on
  the channels themselves.
- Force/release, memories, real and string values, and `vpiParameter` are
  not implemented.
- A simulation that stops making progress while a clock runs does not end by
  itself (as on any simulator): give long tests a `timeout_time`.

## Examples

    cd examples/fifo
    make ACTSIM=<binary>
    make ACTSIM=<binary> ACTSIM_RANDOM=1 ACTSIM_SEED=3
    make ACTSIM=<binary> WAVES=1
    make ACTSIM=<binary> PRS=1       # the FIFO as circuits; needs ACT's synth2

With `PRS=1` the Makefile has `synth2` write the circuits of the FIFO (ring
synthesis, two-phase bundled data) and runs the same test on them: see
[A design in circuits](#a-design-in-circuits).

The two taxi examples need a taxi checkout that has ACT ports of the modules
under `src/cndm/act` (`TAXI=<path>`). The same Makefile and the same,
unchanged test file run on both simulators:

    cd examples/taxi_axis_register
    make TAXI=<path> SIM=verilator
    make TAXI=<path> SIM=actsim ACTSIM=<binary>

`examples/taxi_axis_register/mutant/bad_register.act` is a deliberately
broken register (three bugs, picked by `PARAM_MUT`) with which that test
must fail:

    make TAXI=<path> SIM=actsim ACTSIM=<binary> ACT_TOPLEVEL=bad_register \
         ACT_SOURCES=$PWD/mutant/bad_register.act PARAM_MUT=1

## What was checked (2026-12-16, cocotb 2.0.1, Python 3.11)

`../test/run.sh` repeats the first rows.

| Check | Result |
|---|---|
| actsim's own `test/` suite, VPI not loaded | all pass |
| C VPI application `vpi/test/vtest.c` (callback order, write phases, removal, timers, finish) | output as expected |
| cocotb smoke tests on plain signals, `test_samp.py` | 6 of 6 |
| Reset on a design with its own `clk`/`rst` and an `Initialize` block, `test_rinit.py` | 2 of 2; both fail with the reset off; without a clock given, a wrong reset name stops the run before any test |
| Channel ports of every kind, `test_chan.py` | 13 of 13; also with depth 1, and with random delays, seeds 1-5 |
| same, depth 1 while the test expects 2 | the capacity test and the two throughput tests fail, as they must |
| A design with its own clock next to channel ports, active-low reset made by actsim, `test_mix.py` | 1 of 1 |
| Channel ports in circuits, `test_wire.py`: a hand-written dual-rail (one-of-four) buffer in production rules; the same gates connected wire by wire as the refinement of a CHP process, with `-ref=1` | 5 of 5 each; also with depth 1 and with random delays, seeds 1-5 |
| same, without the `Initialize` block that resets the circuits | 4 of 5 fail (by their time limit), and the layer names the ports whose wires stayed X |
| Six deliberately broken builds of the layer (pins changing before the clock's callbacks, probes not told, `ready` never dropping, output word not held, reset not clearing the ports) | each one is caught: tests fail or the run hangs and is stopped |
| Eleven more, in the code for circuit-level ports and in the reset (wires not watched or not initialized, either kind of circuit-level port refused, a send cut short, a handshake left half done by a reset, the word held back until the acknowledge, timers or time lost at a reset, a re-initialization with random delays, an imported top process refused) | each one is caught |
| `examples/fifo` | 12 of 12; also with random delays, seeds 1-5, and through the runner class |
| same, mistyped clock or reset name, or no reset | 0 of 12: the test does not find its signal |
| `examples/fifo` as circuits, `make PRS=1` (`synth2 -F ring -C bd2`, simulated with `-ref=1`) | 12 of 12; with two data bits swapped in its datapath, 11 of 12 fail |
| same FIFO synthesized as QDI circuits (`synth2 -F sdt -C qdi`) | 12 of 12; also with random delays, seeds 1-5 |
| the bd2 circuits with random delays | 11 of 12 fail, as they must: plain actsim also delivers wrong words then |
| taxi `test_taxi_axis_register.py`, `SIM=actsim` / `SIM=verilator`, same Makefile | 9 of 9 / 9 of 9 |
| same test through pytest (9 parameter sets: DATA_W 8/16/32 x REG_TYPE) | all 9 sets pass |
| same test, random delays, seeds 1-5 | 9 of 9 each |
| taxi `test_taxi_axis_arb_mux.py`, `SIM=actsim` / `SIM=verilator`, same Makefile | 25 of 25 / 25 of 25 |
| same test, random delays, seeds 1-5 | 24 of 25 on seed 1 (only `run_arb_test`: see Limits), 25 of 25 on seeds 2-5 |
| Random delays with the 10 ps unit (`ACTSIM_TIMESCALE=1e-11`): the design is much slower than the clock | register 9 of 9; FIFO 11 of 12 (`test_backpressure` expects the FIFO to fill within 50 cycles); arb_mux 24 of 25 (`run_arb_test`) |
| Broken DUTs (`bad_register.act`: flipped data bit, dropped `tlast`, swapped beats) | 9 of 9 tests fail for each |
| `WAVES=1` on `examples/fifo` | 12 of 12; the VCD holds the design's 7 signals (channels and variables) and continues across the resets |
| Run time, `taxi_axis_arb_mux`, 25 tests | 7.7 s and 47 MB |

The cost of the VPI hooks with VPI not loaded was about 3% in an earlier
measurement (6.35 s -> 6.52 s CHP, 4.02 s -> 4.11 s PRS, 40 M steps of
`vpi/test/bench.act`).

Not tried: cocotb 1.x, `pip install`, circuit-level designs larger than
the FIFO, circuit-level channels of other families than the three above.

## Known issues in actsim found on the way (not changed here)

- `set <int variable> <value>` from the actsim prompt fails with "Value does
  not fit into variable's bitwidth" for an integer that has not been assigned
  yet (its state starts 1 bit wide). The same shows as a 1-bit width in VCD
  headers.
- `vcd_start` with nothing traced aborts in `libtrace_vcd.so`
  (`free(): invalid pointer`) when cocotb is loaded. The launcher always
  traces before it starts the dump.
- A CHP process with an `int` port that another process reads was not woken
  by its clock in a small test (`defproc tick (bool? clk; int<32> n)`, also
  without this change); the same process with a `bool` port works. Not
  looked into further.
- The warning "Boolean variable `x' is X" can name a different variable of
  the process than the one that is unknown.

## Open points

- `vpi_user.h` is the IEEE 1800 header as distributed with cocotb 2.0.1; its
  terms need a look before this goes upstream.
- Later, besides lifting the limits above: a table of name changes instead
  of a renaming wrapper; cocotb 1.7.
