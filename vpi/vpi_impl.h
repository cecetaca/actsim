/*************************************************************************
 *
 *  VPI provider for actsim.
 *
 *  actsim implements the subset of the IEEE 1364/1800 VPI that a
 *  testbench framework such as cocotb needs, so that a VPI application
 *  (a shared library with vlog_startup_routines) can observe and drive
 *  an ACT simulation: look up Booleans and integers by hierarchical
 *  name, read and write them, and be called back on value changes, at
 *  times, and at the synchronization points of a time step.
 *
 *  The provider is in four files, which share this header:
 *    vpi_objects.cc   the design as VPI objects, and their values
 *    vpi_run.cc       callbacks, the run loop, the vpi_* commands
 *    vpi_chan.cc      channel ports shown as valid/ready pins
 *    vpi_api.cc       the VPI functions themselves
 *  What the rest of actsim sees of it is in ext_ctl.h.
 *
 **************************************************************************
 */
#ifndef __ACTSIM_VPI_IMPL_H__
#define __ACTSIM_VPI_IMPL_H__

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <string>
#include <vector>
#include <map>
#include "actsim.h"
#include "vpi_user.h"
#include "ext_ctl.h"

/* from sv_vpi_user.h (IEEE 1800) */
#ifndef vpiPacked
#define vpiPacked 630
#endif

#define ACTSIM_VPI_PRODUCT "actsim"
#define ACTSIM_VPI_VERSION "1.0"

namespace actvpi {

/*------------------------------------------------------------------------
 *  Handles
 *------------------------------------------------------------------------
 */
enum {
  H_SCOPE = 1,
  H_SIG   = 2,
  H_ITER  = 3,
  H_CB    = 4,
  H_CONST = 5
};

struct VObj {
  int kind;
  VObj (int k) { kind = k; }
  virtual ~VObj () { }
};

struct VCb;
struct VSig;
class VpiChan;

struct VScope : public VObj {
  std::string path;		// relative to the top level; "" for the top
  std::string name;		// last component
  Process *proc;		// NULL for a channel port
  bool is_elem;			// element of an instance array
  VpiChan *chan;		// channel port shown as pins
  std::vector<VSig *> pins;	// its nets
  VScope () : VObj (H_SCOPE) { proc = NULL; is_elem = false; chan = NULL; }
};

struct VConst : public VObj {
  int val;
  VConst (int v) : VObj (H_CONST) { val = v; }
};

/* one per watched simulation variable */
struct NodeSub {
  int type;
  int off;
  bool queued;
  std::vector<VSig *> sigs;
  VpiChan *wire_of;		// channel port that this wire belongs to
  NodeSub (int t, int o) { type = t; off = o; queued = false; wire_of = NULL; }
};

struct VSig : public VObj {
  std::string path;		// relative to the top level
  std::string name;
  bool is_int;			// int<W>; otherwise bool or bool vector
  bool is_array;		// bool vector
  int width;
  std::vector<int> offs;	// int: one offset; bool: one per bit, LSB first
  std::vector<std::string> elems; // bool vector: path of each element
  VConst *left, *right;
  std::vector<VCb *> cbs;	// value change callbacks
  std::string last;		// value seen at the last dispatch
  bool queued;
  bool subscribed;
  /* a net that exists only here: the pins of a channel port, and a
     clock or reset that the design does not have */
  bool virt;
  bool vec;			// virt: a vector even when 1 bit wide
  bool vqueued;
  bool used;			// virt: looked up by the application
  std::string vval;		// virt: the value, MSB first
  VSig () : VObj (H_SIG) {
    is_int = false; is_array = false; width = 1;
    left = NULL; right = NULL; queued = false; subscribed = false;
    virt = false; vec = false; vqueued = false; used = false;
  }
};

struct VIter : public VObj {
  std::vector<vpiHandle> items;
  size_t pos;
  VIter () : VObj (H_ITER) { pos = 0; }
};

enum { CB_ACTIVE = 0, CB_REMOVED = 1 };

struct VCb : public VObj {
  s_cb_data d;
  s_vpi_time tm;
  s_vpi_value val;
  int state;
  bool want_time;
  bool want_value;
  bool in_call;
  VSig *sig;
  unsigned long remain;		// delay left for a long cbAfterDelay
  VCb () : VObj (H_CB) {
    state = CB_ACTIVE; sig = NULL; remain = 0;
    want_time = false; want_value = false; in_call = false;
  }
};

static inline vpiHandle H (VObj *o) { return (vpiHandle) o; }
static inline VObj *O (vpiHandle h) { return (VObj *) h; }

/*------------------------------------------------------------------------
 *  State
 *------------------------------------------------------------------------
 */

/* a value waiting to be written to a signal */
struct sig_put {
  VSig *sig;
  std::string bits;
};

struct VpiState {
  /* the design as objects */
  VScope *top = NULL;
  std::string top_name;
  std::map<std::string, VObj *> objs;	// by path relative to the top

  /* value changes whose callbacks have not run yet */
  std::map<unsigned long, NodeSub *> subs;
  std::vector<NodeSub *> pending;
  std::vector<VSig *> vpending;		// changed virtual nets

  /* callbacks other than value changes */
  std::vector<VCb *> cb_start, cb_end, cb_rw, cb_ro, cb_next;
  std::vector<VCb *> late;		// timers that expired during a reset

  /* puts made with a delay: applied at the end of the time step */
  std::vector<sig_put> deferred;

  /* the run (vpi_run) */
  bool loaded = false;			// an application is loaded
  bool running = false;
  bool finish = false;			// the application asked to stop
  bool in_ro = false;			// in the read-only phase

  /* reset (vpi_reset_on): when the application drives reset_sig to
     reset_level, the design is re-initialized */
  VSig *reset_sig = NULL;
  int reset_level = 1;
  bool reset_failed = false;		// the last vpi_reset_on was refused
  bool reset_req = false;		// asked for; done between events
  bool in_reset = false;

  /* channel ports as valid/ready pins (vpi_clock) */
  VSig *clk_sig = NULL;
  bool clock_failed = false;		// the last vpi_clock was refused
  bool edge_req = false;		// a rising edge to process
  std::vector<VpiChan *> chans;
  std::vector<VScope *> chan_scopes;
  std::vector<VSig *> virt_top;		// created clock/reset nets
  std::vector<sig_put> nba;		// pin updates of the current edge
  std::string pin_valid = "valid";
  std::string pin_ready = "ready";
  std::string pin_data = "data";
  int chan_depth = 2;
};

extern VpiState vpi;


/*------------------------------------------------------------------------
 *  Functions that more than one file uses
 *------------------------------------------------------------------------
 */
inline unsigned long _now (void) { return SimDES::CurTimeLo (); }


/* vpi_objects.cc */
void _mk_top (void);
VObj *_find_in_scope (VScope *sc, const std::string &comp);
VObj *_find_rel (VScope *sc, const std::string &rel);
VSig *_mk_virt (const std::string &path, const std::string &name,
		int width, bool vec);
VSig *_top_bool (const char *name, bool create, const char *cmd);
void _array_elems (Array *a, std::vector<std::string> &out);
bool _is_plain_bool (InstType *it);
bool _is_plain_int (InstType *it);
void _sig_binstr (VSig *s, std::string &out);
void _sig_apply (VSig *s, const std::string &bits);
void _virt_set (VSig *s, const std::string &bits);
bool _value_to_bits (VSig *s, p_vpi_value v, std::string &bits);

/* vpi_run.cc */
void _warn_once (bool *flag, const char *msg);
void _fill_time (p_vpi_time t);
NodeSub *_node_sub (int type, int off);
void _subscribe (VSig *s);
void _reap_sig (VSig *s);
void _timer_arm (VCb *cb);
void _apply_deferred (void);

/* vpi_chan.cc */
void _chan_setup (void);
void _chan_edge (void);
void _chan_reset (void);
void _chan_wire_changed (VpiChan *ch);

} /* namespace actvpi */

#endif /* __ACTSIM_VPI_IMPL_H__ */
