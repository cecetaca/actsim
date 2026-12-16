# VPI for actsim

actsim can host a VPI application: `actsim -l <lib>` loads a shared library
with the standard `vlog_startup_routines`, and the command `vpi_run` hands
the simulation to it. The functions provided are the ones
[cocotb](https://www.cocotb.org) uses, so cocotb's stock VPI library loads
unchanged and a cocotb testbench can drive an ACT design.

| Path | What |
|---|---|
| `vpi_actsim.cc` | The provider, compiled into actsim by the Makefile one level up. The comment at its top describes what a VPI application sees and the scheduling within a time step |
| `vpi_user.h` | The standard VPI header (IEEE 1800) |
| `cocotb/` | The cocotb side: Makefile, launcher, examples. Its [README](cocotb/README.md) is the documentation, written from the point of view of a testbench |
| `test/` | Tests of the provider: `run.sh` |
| `plugin/` | The opposite role: actsim as a plug-in of a Verilog simulator (VCS), the actsim version of `vcsprsim`. See its [README](plugin/README.md) |

The rest of the change is small and outside this folder: the `-l` option and
the commands below in `main.cc`, and a hook in `core.cc`/`actsim.h` that
reports value changes (one untaken branch when nothing listens). `main.cc`
also has its start-up code in a function of its own (`actsim_setup`), which
the plug-in calls.

## Commands

| Command | Meaning |
|---|---|
| `actsim -l <lib>[:<entry>]` | Load a VPI application |
| `vpi_run` | Run the simulation under the loaded applications, until one of them finishes it or no event is left |
| `vpi_clock <name>` | Show each channel port of the top-level process to the application as valid/ready/data pins, clocked by the rising edges of `<name>` |
| `vpi_chan_pins <valid> <ready> <data>` | Names of those pins (before `vpi_clock`; default `valid ready data`) |
| `vpi_chan_depth <n>` | Words a port takes from its pins ahead of the design before `ready` drops (default 2) |
| `vpi_reset_on <name> [0\|1]` | Re-initialize the design when the application drives `<name>` to that level (default 1) |

The other commands (`random`, `vcd_start`, `set`, ...) can be given before
`vpi_run`, in a script or at the prompt.

## The two roles

`vpi_actsim.cc` makes actsim the host: it owns time, and a VPI application
(cocotb) is loaded into it. `plugin/` is the opposite: a Verilog simulator
owns time and actsim is loaded into it, as prsim was by `vcsprsim`. A
Verilog simulator cannot be hosted the way cocotb is, so mixing ACT and
Verilog blocks in one simulation goes through the plug-in.
