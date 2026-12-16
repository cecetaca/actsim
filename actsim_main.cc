/*************************************************************************
 *
 *  The actsim program: the simulator (main.cc) with a prompt, and the
 *  VPI applications named with -l.
 *
 *  main() is in a file of its own because the simulator is also built
 *  into a library for Verilog simulators (vpi/plugin), which has
 *  neither a main() nor the VPI provider.
 *
 **************************************************************************
 */
#include <stdio.h>
#include <signal.h>
#include <common/misc.h>
#include "vpi/ext_ctl.h"

int main (int argc, char **argv)
{
  list_t *vpi_libs = actsim_setup (argc, argv);

  signal (SIGINT, actsim_sigint);

  for (listitem_t *li = list_first (vpi_libs); li; li = list_next (li)) {
    if (!actsim_vpi_load ((char *) list_value (li))) {
      fatal_error ("Could not load VPI application `%s'",
		   (char *) list_value (li));
    }
  }

  actsim_cli_init (1);
  actsim_vpi_add_commands ();

  return actsim_cli_loop ();
}
