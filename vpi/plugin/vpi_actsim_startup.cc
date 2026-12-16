/*************************************************************************
 *
 *  The table a Verilog simulator reads when it loads the plug-in as a
 *  shared library. It is not part of the static library: a simulator
 *  that links the plug-in in (VCS) has a table of its own, and finds
 *  the tasks through vpi_actsim.tab. (vcsprsim had NO_VPI_OBJ for this.)
 *
 **************************************************************************
 */
#include <stddef.h>

extern "C" {

void register_actsim (void);

void (*vlog_startup_routines[]) () =
{
  register_actsim,
  NULL
};

}
