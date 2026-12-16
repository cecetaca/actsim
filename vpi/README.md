# VPI for actsim

actsim meets VPI in two roles, both in this folder:

- **Host** (VPI provider). `actsim -l <lib>` loads a VPI application (a
  shared library with the standard `vlog_startup_routines`), and the command
  `vpi_run` hands the simulation to it. actsim owns time. The functions
  provided are the ones
  [cocotb](https://www.cocotb.org) uses, so cocotb's stock VPI library loads
  unchanged and a cocotb testbench can drive an ACT design: see
  [cocotb/README.md](cocotb/README.md).
- **Plug-in.** A Verilog simulator owns time and actsim is loaded into it,
  as prsim was by `vcsprsim`: see [plugin/README.md](plugin/README.md). A
  Verilog simulator cannot be hosted the way cocotb is, so mixing ACT and
  Verilog blocks in one simulation goes through the plug-in.

## Files

| Path | What |
|---|---|
| `ext_ctl.h`, `ext_ctl.cc` | What both roles use of the simulator: look up, drive and reset the variables of a simulation from outside the command prompt. The header is the whole interface between the VPI code and the rest of actsim |
| `vpi_impl.h` | The host's data structures, shared by its four files |
| `vpi_objects.cc` | The design as VPI objects (table at its top), and their values |
| `vpi_run.cc` | Callbacks, the run loop (the order within a time step is at its top), the `vpi_` commands |
| `vpi_chan.cc` | Channel ports shown as valid/ready pins: CHP channels, and ports that the design implements in wires, driven through the methods of their channel type |
| `vpi_api.cc` | The VPI functions |
| `vpi_user.h` | The standard VPI header (IEEE 1800) |
| `cocotb/` | The cocotb side: Makefile, launcher, examples |
| `test/` | Tests of the host: `run.sh` (not part of actsim's `test/run.sh`) |
| `plugin/` | The plug-in, its tests, and its own Makefile |

The top-level Makefile compiles the host into actsim. Outside this folder
the change is small: `main.cc` has the `-l` option and its start-up code in
functions of their own (`actsim_setup`, `actsim_cli_init`, ...), with
`main()` in `actsim_main.cc`; `core.cc`/`actsim.h` have a hook that reports
value changes (one untaken branch when nothing listens) and one called
while the design is initialized (`extInit`); `channel.cc` has
`sim_extChannel`, which gives code outside the design the wires that the
methods of a channel type name.

## Commands of the host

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
