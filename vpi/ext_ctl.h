/*************************************************************************
 *
 *  What the VPI code and the rest of actsim use of one another:
 *
 *    - the simulator as a library (main.cc);
 *    - the control functions (ext_ctl.cc), by which code outside the
 *      command prompt looks up, drives and resets the variables of a
 *      simulation;
 *    - the entry points of the VPI provider.
 *
 *  Users: the actsim program (actsim_main.cc), the VPI provider, and
 *  the plug-in for Verilog simulators (plugin/).
 *
 **************************************************************************
 */
#ifndef __ACTSIM_EXT_CTL_H__
#define __ACTSIM_EXT_CTL_H__

#include <string>
#include <common/list.h>

class ActSim;
class BigInt;
class SimDES;
class SDF;

/*------------------------------------------------------------------------
 *  The simulator (main.cc)
 *------------------------------------------------------------------------
 */

/* the simulation; NULL before actsim_setup */
extern ActSim *glob_sim;

/*
 * Everything from the command line to a simulation that is ready to
 * run. Returns the -l options (char *).
 */
list_t *actsim_setup (int argc, char **argv);

/*
 * The command interpreter. With a terminal: the prompt of the actsim
 * program, which actsim_cli_loop serves until the end of the input.
 * Without: for a host that passes command lines to actsim_cli_run.
 */
void actsim_cli_init (int terminal);
int actsim_cli_loop (void);
void actsim_cli_run (const char *cmd);

/* handler for SIGINT, and 1 after an interrupt that no command has
   cleared yet */
void actsim_sigint (int sig);
int actsim_interrupted (void);

/*
 * The lookup of the "set" and "get" commands, without messages: 1 if
 * "s", a name relative to the top-level process, has simulation state;
 * sets its type (0 = Boolean, 1 = integer, 2 = channel) and its global
 * offset.
 */
int actsim_lookup_quiet (const char *s, int *ptype, int *poffset);

/* a variable was set from outside the design: wake up what reads it */
void actsim_wake_fanout (int type, int offset);

/* the SDF file named in the configuration, or NULL */
SDF *actsim_read_sdf (void);


/*------------------------------------------------------------------------
 *  Control functions (ext_ctl.cc)
 *
 *  A variable is known by its type (0 = Boolean, 1 = integer) and its
 *  global offset. Changes of a variable are reported through
 *  ActSimCore::extWatch (actsim.h).
 *------------------------------------------------------------------------
 */

/* actsim_lookup_quiet for a Boolean or an integer, and for a channel */
int actsim_ext_lookup (const char *s, int *ptype, int *poffset);
int actsim_ext_lookup_chan (const char *s, int *poffset);

/* declared width of the integer "s", or -1 if it is not an integer */
int actsim_ext_int_width (const char *s);

/*
 * Set a variable as the environment (the "set" command) and wake up
 * its fanout. val: 0, 1, or 2 for X. The width of rd must be the width
 * of the variable.
 */
void actsim_ext_set_bool (int offset, int val);
void actsim_ext_set_int (int offset, BigInt &rd);

/*
 * An integer as a string of '0' and '1', most significant bit first,
 * "width" characters long; and the integer of "width" bits that a
 * string stands for (any other character, such as x or z, is a 0).
 */
void actsim_ext_int_to_bits (BigInt &v, int width, std::string &bits);
void actsim_ext_bits_to_int (const std::string &bits, int width, BigInt &v);

/* 1 if an event is pending; sets the time of the earliest one */
int actsim_ext_next_time (unsigned long *t);

/*
 * Bring the design back to its initial state: every variable, channel
 * and process starts over, and the pending events are dropped, except
 * those of the objects named with actsim_ext_keep_events. Time, the
 * values of the variables driven by the environment, watch/trace/break
 * points and the options set by commands are kept. The design is
 * initialized with its own delays, also when random delays are on. Not
 * from inside an event of the design. Returns 0, with nothing done, if
 * the time is too large to be kept (2^64 units).
 */
int actsim_ext_reset (void);
void actsim_ext_keep_events (SimDES *obj);

/* the command line that actsim_setup was given (a copy) */
void actsim_ext_set_args (int argc, char **argv);
void actsim_ext_get_args (int *argc, char ***argv);


/*------------------------------------------------------------------------
 *  The VPI provider (not part of the plug-in)
 *------------------------------------------------------------------------
 */

/* load a VPI application: "lib" or "lib:entry-function"; 0 on failure */
int actsim_vpi_load (const char *spec);

/* add the commands vpi_run, vpi_reset_on, vpi_clock, vpi_chan_pins and
   vpi_chan_depth to the command interpreter */
void actsim_vpi_add_commands (void);

#endif /* __ACTSIM_EXT_CTL_H__ */
