/*************************************************************************
 *
 *  What the VPI code and the rest of actsim use of one another:
 *
 *    - the simulator as a library (main.cc);
 *    - the control functions, by which code outside the command prompt
 *      looks up, reads and drives the variables of a simulation;
 *    - the entry points of the VPI provider (vpi_actsim.cc).
 *
 *  Users: main.cc, the VPI provider, and the plug-in for Verilog
 *  simulators (plugin/).
 *
 **************************************************************************
 */
#ifndef __ACTSIM_EXT_CTL_H__
#define __ACTSIM_EXT_CTL_H__

#include <common/list.h>

class ActSim;
class BigInt;
class SimDES;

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

/* 1 after an interrupt (^C) that no command has cleared yet */
int actsim_interrupted (void);

/* only in the plug-in for Verilog simulators: the commands of the
   prompt without a terminal, and one line of commands run as if typed */
void actsim_cli_init (void);
void actsim_cli_run (const char *cmd);


/*------------------------------------------------------------------------
 *  Control functions (main.cc)
 *
 *  A variable is known by its type (0 = Boolean, 1 = integer) and its
 *  global offset. Changes of a variable are reported through
 *  ActSimCore::extWatch (actsim.h).
 *------------------------------------------------------------------------
 */

/*
 * 1 if "s", a name relative to the top-level process, is a Boolean or
 * an integer that has simulation state; sets its type and offset.
 * Quiet on failure.
 */
int actsim_ext_lookup (const char *s, int *ptype, int *poffset);

/* the same for a channel */
int actsim_ext_lookup_chan (const char *s, int *poffset);

/* declared width of the integer "s", or -1 if it is not an integer */
int actsim_ext_int_width (const char *s);

/*
 * Set a variable as the environment (like the "set" command) and wake
 * up its fanout. val: 0, 1, or 2 for X. The width of rd must be the
 * width of the variable.
 */
void actsim_ext_set_bool (int offset, int val);
void actsim_ext_set_int (int offset, BigInt &rd);

/*
 * Bring the design back to its initial state: every variable, channel
 * and process starts over. Time, the values of the variables driven by
 * the environment, watch/trace/break points and the options set by
 * commands are kept. Not from inside an event of the design.
 */
int actsim_ext_reset (void);


/*------------------------------------------------------------------------
 *  The VPI provider (vpi_actsim.cc; not part of the plug-in)
 *------------------------------------------------------------------------
 */

/* load a VPI application: "lib" or "lib:entry-function"; 0 on failure */
int actsim_vpi_load (const char *spec);

/* the command line, for vpi_get_vlog_info */
void actsim_vpi_set_args (int argc, char **argv);

/* 1 if the events of this object are the provider's own (timers) */
int actsim_vpi_owns (SimDES *obj);

/* the commands vpi_run, vpi_reset_on, vpi_clock, vpi_chan_pins and
   vpi_chan_depth; 0 on failure */
int actsim_vpi_run (void);
int actsim_vpi_reset_on (const char *name, int level);
int actsim_vpi_clock (const char *name);
int actsim_vpi_chan_pins (const char *valid, const char *ready,
			  const char *data);
int actsim_vpi_chan_depth (int n);

#endif /* __ACTSIM_EXT_CTL_H__ */
