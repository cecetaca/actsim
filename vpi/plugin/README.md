# actsim as a plug-in of a Verilog simulator

This is the actsim version of `vcsprsim`, the plug-in that ran prsim inside
VCS. The Verilog simulator owns time and runs the testbench; actsim runs
an ACT design next to it, and a few system tasks tie signals of the two
together. Use it to simulate ACT blocks together with Verilog ones, or
behind anything the Verilog simulator connects to.

(The other role, actsim hosting a VPI application such as cocotb, is one
folder up. The two share `../ext_ctl.h` and nothing else.)

`vpi_actsim_plugin.cc` follows vcsprsim's `vpi_prsim.c`: the same functions
under the same names, with `prsim` renamed to `actsim`, so the two files can
be read side by side. What `vpi_prsim.c` wrote out once per task is written
once (`pli_get_names`, `register_vec`).

## The tasks

    initial begin
      $actsim("design.act top");            // the actsim command line
      $to_actsim("TOP.a", "a");             // Verilog a drives actsim a
      $from_actsim("c", ".c");              // actsim c drives Verilog c
      $actsim_cmd("watch b");               // a command of the actsim prompt
    end

| Task | Meaning |
|---|---|
| `$actsim("[options] file.act process" [, handle])` | Load a design. The string is what follows `actsim` on a command line, options included (`-cnf=file.conf` is the one that was tried) |
| `$to_actsim("verilog-name", "actsim-name" [, handle])` | The Verilog signal drives the actsim variable |
| `$from_actsim("actsim-name", "verilog-name" [, handle])` | The actsim variable drives the Verilog signal (a `reg` in all the tests) |
| `$to_actsim_vec("verilog-name", i0, i1, "actsim-name", j0, j1 [, handle])` | The same for `name[i0]` ... `name[i1]`, one element at a time; the two ranges may run in opposite directions |
| `$from_actsim_vec("actsim-name", j0, j1, "verilog-name", i0, i1 [, handle])` | |
| `$actsim_cmd("command" [, handle])` | Run a command of the actsim prompt at the current time (`watch` and `set` are the ones that were tried) |

- A Verilog name that starts with `.` is relative to the module of the
  call; any other is a full hierarchical name.
- An actsim name is relative to the top-level process, as at the actsim
  prompt (`s.x`, `b[2]`). It must be a `bool` or an `int` that the design
  uses.
- A `bool` connects to a one-bit signal, with `x` passed in both
  directions. An `int<W>` connects to a W-bit vector; unknown bits of the
  vector are read as 0.
- Each actsim variable can be tied once.
- A wrong name stops the simulation with a message.

## Time

A change of a `$to_actsim` signal is applied in actsim at the Verilog time
it happens, and actsim then runs up to that time. A change of a
`$from_actsim` variable is written to its Verilog signal at the time
actsim made it. In between, actsim asks the Verilog simulator to be called
at the time of its next event.

The units are converted from the time precision of the Verilog simulation
and actsim's `sim.device.timescale` (10 ps by default), which must be whole
multiples of one another. When the Verilog precision is coarser than
actsim's unit, actsim's changes appear at the next Verilog time step.

actsim's time at the end of `$actsim` (its initialization can take some)
is lined up with the Verilog time of that call.

## Build and use with VCS

    ./configure && make              # actsim, at the top of the checkout
    cd vpi/plugin
    make depend && make              # libactsimvpi.a

    vcs -full64 +vpi -P vpi_actsim.tab tb.v libactsimvpi.a `make -s libs`
    ./simv

The library holds the plug-in and the simulator (the objects of the
top-level build, which therefore comes first), and is linked into `simv`.
`make libs` prints the ACT libraries that have to follow it.
`vpi_actsim.tab` names the tasks for VCS and gives them the access they
need (read, write and callbacks on the signals), so no debug option is
required. `ACT_HOME` must be set when `simv` runs, as for actsim.

This directory is not built by the top-level Makefile, and nothing in it
is installed.

`make shared` builds `libactsimvpi.so` for simulators that load a library
instead (`-loadvpi`, `-load`, `vvp -m`). It needs the ACT libraries
`libasim`, `libactscm`, `libactscmcli` and `libtracelib` built as
position-independent code, which a standard ACT installation does not
have: with one, every file compiles and the link stops there. The library
itself has not been tried.

## Tests

`test/run.sh [<output folder>]` compiles and runs these with `vcs`:

| File | What |
|---|---|
| `ring.v`, `ring.act` | vcsprsim's demo: two inverters in actsim, the ring closed in Verilog. Run once per time-unit setting (1 ps, 10 ps, 1 fs, 1 ns, and loaded after time 0), and once with a wrong expected period, which must be reported |
| `pins.v`, `pins.act` | bools, 8-bit and 70-bit integers, `x`, arrays through the `_vec` tasks, a variable set by `$actsim_cmd`, the handle |
| `cases.v` | mistakes in the calls; an option in `$actsim`; the delay of a CHP process, equal to what actsim gives by itself; a design whose initialization takes time (`init.act`) |

## What differs from vcsprsim

- **One design per simulation.** actsim keeps its design in global state,
  where prsim could hold many. The handle is always 0; the argument is
  accepted so that calls keep their shape.
- **`$actsim` takes the actsim command line** (ACT file and process) where
  `$prsim` took a production rule file. There is no `$packprsim`.
- **Integers.** prsim only had nodes.
- **actsim is never run ahead of the Verilog time.** vcsprsim ran prsim one
  time unit ahead, and warned when a change then arrived in its past.
- **Time units are converted automatically**, where vcsprsim had a scale
  set by hand.
- **Output.** actsim's own messages go to standard output, not to the log
  file of the Verilog simulator.
- A static library instead of `vpi.o`: the ACT build moves object files
  into a folder per architecture.

Not connected: channels. A CHP design is reached through its `bool` and
`int` ports. The layer that shows channel ports as valid/ready pins
(`../vpi_chan.cc`) is part of the host role and is not available here yet.
