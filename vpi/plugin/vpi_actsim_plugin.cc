/*************************************************************************
 *
 *  VPI interface to actsim: actsim as a plug-in of a Verilog simulator.
 *
 *  This is the actsim version of vcsprsim (vpi_prsim.c, Copyright (c)
 *  2011 Rajit Manohar), which did the same for prsim, and it follows
 *  that file function by function. The Verilog simulator (VCS, or any
 *  other with VPI) owns time. A Verilog testbench loads an ACT design
 *  and ties signals of the two simulations together with system tasks:
 *
 *    $actsim("[options] file.act process" [, handle])
 *        load a design; the string is the actsim command line
 *    $to_actsim("verilog-name", "actsim-name" [, handle])
 *        the Verilog signal drives the actsim variable
 *    $from_actsim("actsim-name", "verilog-name" [, handle])
 *        the actsim variable drives the Verilog signal
 *    $to_actsim_vec("verilog-name", i0, i1, "actsim-name", j0, j1 [, handle])
 *    $from_actsim_vec("actsim-name", j0, j1, "verilog-name", i0, i1 [, handle])
 *        the same for name[i0] .. name[i1], one element at a time
 *    $actsim_cmd("command" [, handle])
 *        run a command of the actsim prompt
 *
 *  A Verilog name that starts with `.' is relative to the scope of the
 *  call; any other is a full hierarchical name. An actsim name is
 *  relative to the top-level process.
 *
 *  How the two simulations stay together (as in vcsprsim):
 *    - a value change on a $to_actsim signal calls actsim_callback,
 *      which sets the variable in actsim at the current Verilog time
 *      and runs actsim's events up to that time;
 *    - a change of a $from_actsim variable is written to its Verilog
 *      signal as soon as actsim's event has run;
 *    - whenever actsim has a pending event in the future, one cbAfterDelay
 *      callback is registered at its time (register_self_callback); it
 *      is moved when an earlier event appears.
 *
 *  What differs from vcsprsim:
 *    - one design per simulation: actsim keeps its design in global
 *      state. The handle is always 0; the argument is accepted so that
 *      calls keep the same shape.
 *    - $actsim takes the actsim command line (file and process), where
 *      $prsim took a production rule file. There is no $packprsim.
 *    - an actsim integer connects to a Verilog vector (prsim only had
 *      nodes). Unknown bits of the vector are read as 0.
 *    - actsim is never run ahead of the Verilog time (vcsprsim ran it one
 *      time unit ahead), so that no change can arrive in its past.
 *    - the time units are converted from the precision of the Verilog
 *      simulation and actsim's sim.device.timescale; there is no scale
 *      to set by hand.
 *
 **************************************************************************
 */
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <math.h>
#include <unistd.h>
#include <string>
#include <vector>
#include <map>
#include "actsim.h"
#include "vpi_user.h"

typedef unsigned long long Time_t;

/* main.cc */
extern ActSim *glob_sim;
list_t *actsim_setup (int argc, char **argv);
void actsim_cli_init (void);
void actsim_cli_run (const char *cmd);
int actsim_ext_lookup (const char *s, int *ptype, int *poffset);
int actsim_ext_int_width (const char *s);
void actsim_ext_set_bool (int offset, int val);
void actsim_ext_set_int (int offset, BigInt &rd);

/* one design: see above */
static int used_actsim = 0;

/* time: (Verilog time) * act_per_vcs / vcs_per_act + time_offset is
   actsim's time; one of the two factors is 1 */
static Time_t act_per_vcs = 1;
static Time_t vcs_per_act = 1;
static long long time_offset = 0;

static int debug_level = 0;

static int scheduled = 0;
static Time_t scheduled_time;

/* last scheduled _run_actsim_callback */
static vpiHandle last_registered_callback;

/*
 * What vcsprsim kept in the `space' field of a prsim node: the tie
 * between an actsim variable and a Verilog net.
 */
struct actsim_nodeinfo {
  int type;			/* 0 = bool, 1 = int */
  int off;			/* global offset in actsim */
  int width;			/* bits (1 for a bool) */
  char *name;			/* actsim name */
  vpiHandle net;		/* non-NULL: actsim drives this net */
  int queued;			/* in the list of changed variables */
  std::string last;		/* last value written to the net */
};

/* (type, offset) -> tie */
static std::map<unsigned long, actsim_nodeinfo *> nodes;

/* $from_actsim variables written by the events that just ran */
static std::vector<actsim_nodeinfo *> changed;

struct funcs {
  const char *name;
  PLI_INT32 (*f) (PLI_BYTE8 *);
  int ret;
};

/* C names: a simulator that links this file in statically finds the
   tasks through a table file (vpi_actsim.tab) rather than through
   vlog_startup_routines */
extern "C" {
PLI_INT32 process_to_actsim (PLI_BYTE8 *args);
PLI_INT32 process_to_actsim_vec (PLI_BYTE8 *args);
PLI_INT32 process_from_actsim (PLI_BYTE8 *args);
PLI_INT32 process_from_actsim_vec (PLI_BYTE8 *args);
PLI_INT32 process_actsim (PLI_BYTE8 *args);
PLI_INT32 process_actsim_cmd (PLI_BYTE8 *args);
void register_actsim (void);
}

static struct funcs f[] = {
  { "$to_actsim", process_to_actsim, 0 },
  { "$to_actsim_vec", process_to_actsim_vec, 0 },
  { "$from_actsim", process_from_actsim, 0 },
  { "$from_actsim_vec", process_from_actsim_vec, 0 },
  { "$actsim", process_actsim, 0 },
  { "$actsim_cmd", process_actsim_cmd, 0 }
};

static void register_self_callback (Time_t vcstime);


/*------------------------------------------------------------------------
 *  Hooks that main.cc expects from the VPI provider (vpi_actsim.cc),
 *  which is not part of this library
 *------------------------------------------------------------------------
 */

/* an object with no behaviour: its events only make actsim's time move */
class ActsimMarker : public ActSimDES {
public:
  int Step (Event *ev) { return 1; }
  void computeFanout () { }
  void sPrintCause (char *buf, int sz) { snprintf (buf, sz, "-vpi-"); }
};

static ActsimMarker *marker = NULL;

void actsim_vpi_set_args (int argc, char **argv) { }

int actsim_vpi_owns (SimDES *obj)
{
  return (marker && obj == marker) ? 1 : 0;
}


/*------------------------------------------------------------------------
 *  Time
 *------------------------------------------------------------------------
 */
static Time_t my_vcs_raw_time (void)
{
  s_vpi_time tm;

  tm.type = vpiSimTime;
  vpi_get_time (NULL, &tm);
  return (((Time_t)tm.high) << 32) | ((Time_t)tm.low);
}

/* Verilog time to actsim time */
static void vcs_to_acttime (s_vpi_time *p, Time_t *tm)
{
  *tm = (((Time_t)p->high) << 32) | ((Time_t)p->low);
  *tm = (Time_t) ((long long) ((*tm) * act_per_vcs / vcs_per_act) + time_offset);
}

/*
 * The delay from now, in Verilog time, after which actsim's time is
 * *tm (rounded up; 0 if that time has passed)
 */
static void act_to_vcstime (s_vpi_time *p, Time_t *tm)
{
  long long t = (long long) *tm - time_offset;
  Time_t ntm, now;

  if (t < 0) {
    t = 0;
  }
  ntm = ((Time_t) t * vcs_per_act + (act_per_vcs - 1)) / act_per_vcs;
  now = my_vcs_raw_time ();
  ntm = (ntm > now) ? ntm - now : 0;
  p->high = (PLI_UINT32) ((ntm >> 32) & 0xffffffffUL);
  p->low = (PLI_UINT32) (ntm & 0xffffffffUL);
}

static Time_t my_vcs_current_time (void)
{
  s_vpi_time tm;
  Time_t t;

  tm.type = vpiSimTime;
  vpi_get_time (NULL, &tm);
  vcs_to_acttime (&tm, &t);
  return t;
}

static Time_t act_time (void)
{
  return (Time_t) SimDES::CurTimeLo ();
}

/* time of the earliest pending event of actsim */
static Time_t peek_tm;
static bool peek_fn (Event *ev, unsigned long tm)
{
  /* the first entry visited is the root of the heap: the earliest event */
  peek_tm = tm;
  return true;
}

static int peek_minkey (Time_t *t)
{
  if (!SimDES::matchPendingEvent (peek_fn)) {
    return 0;
  }
  *t = peek_tm;
  return 1;
}


/*------------------------------------------------------------------------
 *  Values
 *------------------------------------------------------------------------
 */

/* current value of an actsim variable as a binary string, MSB first */
static void node_value (actsim_nodeinfo *ni, std::string &out)
{
  out.resize (ni->width);
  if (ni->type == 1) {
    BigInt *v = glob_sim->getInt (ni->off);
    int len = v->getLen ();
    int vw = v->getWidth ();
    for (int i = 0; i < ni->width; i++) {
      unsigned long w = (i / 64 < len && i < vw) ? v->getVal (i / 64) : 0;
      out[ni->width - 1 - i] = ((w >> (i % 64)) & 1) ? '1' : '0';
    }
  }
  else {
    int b = glob_sim->getBool (ni->off);
    out[0] = (b == 0 ? '0' : (b == 1 ? '1' : 'x'));
  }
}

/* set an actsim integer from a binary string (x and z bits are 0) */
static void set_node_int (actsim_nodeinfo *ni, const char *bits)
{
  BigInt nv;
  int n = strlen (bits);

  nv.setWidth (ni->width);
  int len = nv.getLen ();
  for (int u = 0; u < len; u++) {
    unsigned long w = 0;
    for (int i = 0; i < 64; i++) {
      int bit = u * 64 + i;
      if (bit >= ni->width) break;
      if (bit < n && bits[n - 1 - bit] == '1') {
	w |= (1UL << i);
      }
    }
    nv.setVal (u, w);
  }
  actsim_ext_set_int (ni->off, nv);
}

/* set an actsim variable from the value of a Verilog net */
static void set_node (actsim_nodeinfo *ni, p_vpi_value val)
{
  if (ni->type == 1) {
    set_node_int (ni, val->value.str);
    return;
  }
  switch (val->value.scalar) {
  case vpi0:
    actsim_ext_set_bool (ni->off, 0);
    break;

  case vpi1:
    actsim_ext_set_bool (ni->off, 1);
    break;

  case vpiZ:
    /* nothing */
    break;

  case vpiX:
    actsim_ext_set_bool (ni->off, 2);
    break;

  default:
    vpi_printf ("**vpi-actsim** %s: unknown scalar value (%d)\n", ni->name,
		val->value.scalar);
    break;
  }
}

/* called by actsim on every write to a $from_actsim variable */
static void node_changed (void *cookie)
{
  actsim_nodeinfo *ni = (actsim_nodeinfo *) cookie;
  if (!ni->queued) {
    ni->queued = 1;
    changed.push_back (ni);
  }
}

/*
 * Write the $from_actsim variables that changed to their Verilog nets
 * (vcsprsim did this for the node of the event it had just run)
 */
static void flush_changed (Time_t vcstime)
{
  static int warned = 0;
  s_vpi_error_info info;

  if (changed.empty ()) {
    return;
  }

  std::vector<actsim_nodeinfo *> l;
  l.swap (changed);

  for (size_t i = 0; i < l.size (); i++) {
    actsim_nodeinfo *ni = l[i];
    std::string s;
    s_vpi_value v;
    s_vpi_time tm;
    Time_t at;

    ni->queued = 0;
    node_value (ni, s);
    if (s == ni->last) {
      continue;
    }
    ni->last = s;

    at = act_time ();
    if (vcstime >= at + act_per_vcs && !warned) {
      /* more than one Verilog time unit late: cannot happen unless
	 actsim's time was moved by hand ($actsim_cmd) */
      warned = 1;
      vpi_printf ("**vpi-actsim-WARNING** change of %s at a time in the past (%llu < %llu)\n",
		  ni->name, at, vcstime);
    }
    tm.type = vpiSimTime;
    act_to_vcstime (&tm, &at);

    if (ni->type == 1) {
      v.format = vpiBinStrVal;
      v.value.str = (PLI_BYTE8 *) s.c_str ();
    }
    else {
      v.format = vpiScalarVal;
      v.value.scalar = (s[0] == '1' ? vpi1 : (s[0] == '0' ? vpi0 : vpiX));
    }
    if (debug_level > 2) {
      vpi_printf ("[tovcs] signal %s changed @ time %llu, val = %s\n",
		  ni->name, at, s.c_str ());
    }

    /* aha, schedule an event into the vcs queue */
    vpiHandle retval;
    retval = vpi_put_value (ni->net, &v, &tm, vpiPureTransportDelay);
    if (vpi_chk_error (&info)) {
      vpi_printf ("**vpi-actsim** vpi_put_value error. actsim name: %s!\n",
		  ni->name);
      vpi_printf ("**vpi-actsim** Message: %s\n", info.message);
    }
    if (retval) {
      vpi_free_object (retval);
    }
  }
}


/*------------------------------------------------------------------------
 *  Running actsim
 *------------------------------------------------------------------------
 */

/*
 * Flush all pending events in the actsim simulation until time
 * "vcstime" (including all events at time "vcstime")
 */
static void _run_actsim (Time_t vcstime)
{
  Time_t t;
  int ran_once = 0;

  while (peek_minkey (&t) && t <= vcstime) {
    SimDES::Advance (1);
    ran_once = 1;
    flush_changed (vcstime);
  }
  /* variables set from here (the set command) rather than by an event */
  flush_changed (vcstime);

  if (debug_level > 1) {
    vpi_printf ("=== _run_actsim called @ %llu, run status = %d\n",
		vcstime, ran_once);
  }
}

/*
 * Run actsim up to "vcstime" and leave its clock there, so that
 * whatever is set next happens at that time. (vcsprsim had
 * prs_set_nodetime for this; actsim's events are relative to its
 * current time.)
 */
static void _set_acttime (Time_t vcstime)
{
  _run_actsim (vcstime);
  while (act_time () < vcstime) {
    Time_t d = vcstime - act_time ();
    Time_t goal;
    if (d > 0x40000000ULL) {
      d = 0x40000000ULL;
    }
    goal = act_time () + d;
    new Event (marker, 0, (int) d);
    _run_actsim (goal);
  }
}

/*
 *  Step actsim to the current time
 */
static PLI_INT32 _run_actsim_callback (p_cb_data p)
{
  Time_t curtime;

  scheduled = 0;
  /* it has been called and is gone: only its handle is left */
  vpi_free_object (last_registered_callback);

  vcs_to_acttime (p->time, &curtime);

  if (debug_level > 1) {
    vpi_printf ("running actsim callback @ %llu (scheduled=%llu)\n",
		curtime, scheduled_time);
  }

  _run_actsim (curtime);
  register_self_callback (curtime);

  return 0;
}

static void register_self_callback (Time_t vcstime)
{
  static s_cb_data cb_data;
  static s_vpi_time tm; /* at most one callback pending, let's not malloc! */
  Time_t mytime = 0;
  int has_time;

  if (debug_level > 1) {
    vpi_printf ("register_self_callback\n");
  }

  has_time = peek_minkey (&mytime);

  if (debug_level > 1) {
    vpi_printf ("***\n");
    vpi_printf ("vcstime = %llu\n", vcstime);
    vpi_printf ("has_time = %d, mytime = %llu\n", has_time, mytime);
    vpi_printf ("scheduled = %d, scheduled_time = %llu\n", scheduled,
		scheduled_time);
    vpi_printf ("***\n");
  }

  if (!has_time) {
    if (scheduled) {
      scheduled = 0;
      if (debug_level > 1) {
	vpi_printf ("** removing callback at time %llu\n", vcstime);
      }
      vpi_remove_cb (last_registered_callback);
    }
    if (debug_level > 1) {
      vpi_printf ("no future pending events!\n");
    }
    /* I have nothing to do, go away */
    return;
  }

  if (scheduled == 1) {
    if (mytime < scheduled_time) {
      /* we have an earlier event! */
      scheduled = 0;
      vpi_remove_cb (last_registered_callback);
    }
    else {
      if (debug_level > 1) {
	vpi_printf ("***\n");
	vpi_printf ("existing callback at earlier time %llu v/s %llu\n",
		    scheduled_time, mytime);
	vpi_printf ("current time is %llu\n", vcstime);
	vpi_printf ("***\n");
      }
      return;
    }
  }

  cb_data.reason = cbAfterDelay;
  cb_data.cb_rtn = _run_actsim_callback;
  cb_data.obj = NULL;

  cb_data.time = &tm;

  if (debug_level > 1) {
    vpi_printf ("***\n");
    vpi_printf ("vcs time is %llu\n", vcstime);
    vpi_printf ("earliest actsim event time is %llu\n", mytime);
    vpi_printf ("***\n");
  }

  if (mytime > vcstime) {
    scheduled_time = mytime;
  }
  else {
    /* an event that _run_actsim should have run */
    if (debug_level > 1) {
      vpi_printf ("**vpi-actsim-WARNING** Potential negative time future event!\n");
    }
    scheduled_time = vcstime + 1;
  }

  cb_data.time->type = vpiSimTime;
  act_to_vcstime (cb_data.time, &scheduled_time);
  if (cb_data.time->high == 0 && cb_data.time->low == 0) {
    cb_data.time->low = 1;
  }

  cb_data.value = NULL;
  cb_data.user_data = NULL;
  if (debug_level > 1) {
    vpi_printf ("callback time set to: %llu\n", scheduled_time);
  }
  last_registered_callback = vpi_register_cb (&cb_data);
  scheduled = 1;
}


static PLI_INT32 actsim_callback (s_cb_data *p)
{
  actsim_nodeinfo *ni;
  Time_t vcstime;

  ni = (actsim_nodeinfo *) p->user_data;

  /* convert my time to actsim time */
  vcs_to_acttime (p->time, &vcstime);

  if (debug_level > 1) {
    if (ni->type == 1) {
      vpi_printf ("actsim_callback @ %llu. %s changed to %s\n",
		  vcstime, ni->name, p->value->value.str);
    }
    else {
      vpi_printf ("actsim_callback @ %llu. %s changed to %d\n",
		  vcstime, ni->name, p->value->value.scalar);
    }
  }

  _set_acttime (vcstime);
  set_node (ni, p->value);

  vcstime = my_vcs_current_time ();
  _run_actsim (vcstime);
  if (debug_level > 2) {
    vpi_printf ("*** DONE. Registering callback, current time = %llu\n",
		vcstime);
  }
  register_self_callback (vcstime);

  return 0;
}


static char *skip_white (char *s)
{
  while (*s && isspace (*s)) {
    s++;
  }
  return s;
}


/*------------------------------------------------------------------------
 *  Arguments of the system tasks
 *------------------------------------------------------------------------
 */

/*
  The handle should be a vpi_iterate handle
  Returns 0 on fail, 1 on success
*/
static int pli_get_intarg (vpiHandle h, int *ival)
{
  vpiHandle ih;
  s_vpi_value arg;

  if (!h) {
    return 0;
  }
  ih = vpi_scan (h);
  if (!ih) {
    return 0;
  }
  arg.format = vpiIntVal;
  vpi_get_value (ih, &arg);
  *ival = arg.value.integer;
  return 1;
}

/*
  The optional last argument: the handle that $actsim returned.
  Returns 0 if it is not a design that is loaded.
*/
static int pli_get_optactsim (vpiHandle h)
{
  vpiHandle ih;
  s_vpi_value arg;

  if (!used_actsim) {
    return 0;
  }
  ih = h ? vpi_scan (h) : NULL;
  if (!ih) {
    return 1;
  }
  arg.format = vpiIntVal;
  vpi_get_value (ih, &arg);
  vpi_free_object (h);
  return (arg.value.integer == 0) ? 1 : 0;
}

static int pli_get_strarg (vpiHandle h, char **s)
{
  vpiHandle ih;
  s_vpi_value arg;

  *s = NULL;
  if (!h) {
    return 0;
  }
  ih = vpi_scan (h);
  if (!ih) {
    return 0;
  }
  arg.format = vpiStringVal;
  vpi_get_value (ih, &arg);
  *s = strdup (arg.value.str);
  return 1;
}

static void fatal (void)
{
  vpi_printf ("**vpi-actsim** stopping the simulation\n");
  vpi_control (vpiFinish, 1);
}

/*
  Find the Verilog net and the actsim variable of a connection.
  Returns the new tie, or NULL.
*/
static actsim_nodeinfo *find_pair (const char *task, char *vcs_name,
				   vpiHandle scope, char *actsim_name,
				   vpiHandle *pnet)
{
  vpiHandle net;
  int type, off;
  actsim_nodeinfo *ni;
  unsigned long key;

  if (vcs_name[0] == '.') {
    vcs_name++;
  }
  else {
    scope = NULL;
  }

  net = vpi_handle_by_name (vcs_name, scope);
  if (!net) {
    vpi_printf ("**vpi-actsim** %s: net name `%s' not found in .v file\n",
		task, vcs_name);
    return NULL;
  }

  if (!actsim_ext_lookup (actsim_name, &type, &off)) {
    vpi_printf ("**vpi-actsim** %s: `%s' not found in the ACT design (it must be a bool or an int that the design uses)\n",
		task, actsim_name);
    return NULL;
  }
  key = ((unsigned long) type) | (((unsigned long) off) << 2);
  if (nodes.find (key) != nodes.end ()) {
    vpi_printf ("**vpi-actsim** %s: `%s' already has an association with a vcs name\n",
		task, actsim_name);
    return NULL;
  }

  ni = new actsim_nodeinfo;
  ni->type = type;
  ni->off = off;
  ni->width = 1;
  if (type == 1) {
    ni->width = actsim_ext_int_width (actsim_name);
    if (ni->width <= 0) {
      ni->width = vpi_get (vpiSize, net);
    }
  }
  ni->name = strdup (actsim_name);
  ni->net = NULL;
  ni->queued = 0;
  nodes[key] = ni;
  *pnet = net;
  return ni;
}


/*
  Register a VCS-driven node with VCS and actsim
*/
static void register_to_actsim (char *vcs_name, vpiHandle scope,
				char *actsim_name)
{
  s_cb_data cb_data;
  vpiHandle net;
  actsim_nodeinfo *ni;
  s_vpi_value val;
  Time_t vcstime;

  vcs_name = skip_white (vcs_name);
  actsim_name = skip_white (actsim_name);

  ni = find_pair ("$to_actsim", vcs_name, scope, actsim_name, &net);
  if (!ni) {
    fatal ();
    return;
  }

  cb_data.reason = cbValueChange;
  cb_data.cb_rtn = actsim_callback;
  cb_data.obj = net;

  cb_data.time = (p_vpi_time) malloc (sizeof (s_vpi_time));
  cb_data.time->type = vpiSimTime;

  cb_data.value = (p_vpi_value) malloc (sizeof (s_vpi_value));
  cb_data.value->format = (ni->type == 1) ? vpiBinStrVal : vpiScalarVal;

  vcstime = my_vcs_current_time ();
  _set_acttime (vcstime);

  /* take current vcs value and propagate it to actsim */
  val.format = cb_data.value->format;
  vpi_get_value (net, &val);
  set_node (ni, &val);

  /* actsim variable */
  cb_data.user_data = (PLI_BYTE8 *) ni;
  vpi_register_cb (&cb_data);

  _run_actsim (vcstime);
  if (debug_level > 2) {
    vpi_printf ("*** DONE. Registering callback, current time = %llu\n",
		vcstime);
  }
  register_self_callback (vcstime);
}

PLI_INT32 process_to_actsim (PLI_BYTE8 *args)
{
  vpiHandle task_call;
  vpiHandle call_scope;
  vpiHandle h;
  char *arg1, *arg2;

  task_call = vpi_handle (vpiSysTfCall, NULL);

  call_scope = vpi_handle (vpiScope, task_call);
  if (!call_scope) {
    vpi_printf ("Could not find current scope?\n");
    return 0;
  }

  h = vpi_iterate (vpiArgument, task_call);

  if (!pli_get_strarg (h, &arg1)) {
    vpi_printf ("Usage: $to_actsim(vcs-name, actsim-name, handle)\n");
    return 0;
  }

  if (!pli_get_strarg (h, &arg2)) {
    vpi_printf ("Usage: $to_actsim(vcs-name, actsim-name, handle)\n");
    return 0;
  }

  if (!pli_get_optactsim (h)) {
    vpi_printf ("$to_actsim: invalid handle (no design loaded with $actsim?)\n");
    return 0;
  }

  register_to_actsim (arg1, call_scope, arg2);

  free (arg1);
  free (arg2);
  return 1;
}

/* the steps of two index ranges that must have the same length */
static int vec_ranges (const char *task, int v1, int v2, int p1, int p2,
		       int *idx1, int *idx2)
{
  int d1, d2;

  if (v1 > v2) {
    *idx1 = -1;
    d1 = v1-v2+1;
  }
  else {
    *idx1 = 1;
    d1 = v2-v1+1;
  }
  if (p1 > p2) {
    *idx2 = -1;
    d2 = p1-p2+1;
  }
  else {
    *idx2 = 1;
    d2 = p2-p1+1;
  }
  if (d1 != d2) {
    vpi_printf ("%s: number of elements in VCS and ACTSIM vectors must match\n", task);
    return 0;
  }
  return 1;
}

static void register_to_actsim_vec (char *vcs_name, vpiHandle scope,
				    int v1, int v2,
				    char *actsim_name, int p1, int p2)
{
  int idx1, idx2;
  char *buf1, *buf2;

  if (!vec_ranges ("$to_actsim_vec", v1, v2, p1, p2, &idx1, &idx2)) {
    return;
  }

  buf1 = (char *)malloc (strlen (vcs_name) + 32);
  buf2 = (char *)malloc (strlen (actsim_name) + 32);

  if (!buf1 || !buf2) {
    vpi_printf ("Could not allocate memory!\n");
    return;
  }

  do {
    sprintf (buf1, "%s[%d]", vcs_name, v1);
    sprintf (buf2, "%s[%d]", actsim_name, p1);
    register_to_actsim (buf1, scope, buf2);
    v1 = v1 + idx1;
    p1 = p1 + idx2;
  } while (v1 != v2+idx1);

  free (buf1);
  free (buf2);
  return;
}

PLI_INT32 process_to_actsim_vec (PLI_BYTE8 *args)
{
  vpiHandle task_call;
  vpiHandle call_scope;
  vpiHandle h;
  char *arg1, *arg2;
  int v1, v2;
  int p1, p2;

#define USAGE								\
  do {									\
    vpi_printf ("Usage: $to_actsim_vec(vcs-name, idx-start, idx-end, actsim-name, idx-start, idx-end, handle)\n"); \
    return 0;								\
  } while (0)

  task_call = vpi_handle (vpiSysTfCall, NULL);

  call_scope = vpi_handle (vpiScope, task_call);
  if (!call_scope) {
    vpi_printf ("Could not find current scope?\n");
    return 0;
  }

  h = vpi_iterate (vpiArgument, task_call);

  if (!pli_get_strarg (h, &arg1)) {
    USAGE;
  }

  if (!pli_get_intarg (h, &v1)) {
    USAGE;
  }

  if (!pli_get_intarg (h, &v2)) {
    USAGE;
  }

  if (!pli_get_strarg (h, &arg2)) {
    USAGE;
  }

  if (!pli_get_intarg (h, &p1)) {
    USAGE;
  }

  if (!pli_get_intarg (h, &p2)) {
    USAGE;
  }

  if (!pli_get_optactsim (h)) {
    vpi_printf ("$to_actsim_vec: invalid handle (no design loaded with $actsim?)\n");
    return 0;
  }

  register_to_actsim_vec (arg1, call_scope, v1, v2, arg2, p1, p2);

  free (arg1);
  free (arg2);
  return 1;
#undef USAGE
}


/*
  Register an actsim-driven node with VCS and actsim
*/
static void register_from_actsim (char *vcs_name, vpiHandle scope,
				  char *actsim_name)
{
  vpiHandle net;
  actsim_nodeinfo *ni;
  s_vpi_value val;
  std::string s;

  vcs_name = skip_white (vcs_name);
  actsim_name = skip_white (actsim_name);

  ni = find_pair ("$from_actsim", vcs_name, scope, actsim_name, &net);
  if (!ni) {
    fatal ();
    return;
  }

  /* propagate actsim value to vcs */
  node_value (ni, s);
  if (ni->type == 1) {
    val.format = vpiBinStrVal;
    val.value.str = (PLI_BYTE8 *) s.c_str ();
  }
  else {
    val.format = vpiScalarVal;
    val.value.scalar = (s[0] == '1' ? vpi1 : (s[0] == '0' ? vpi0 : vpiX));
  }
  vpiHandle retval = vpi_put_value (net, &val, NULL, vpiNoDelay);
  if (retval) {
    vpi_free_object (retval);
  }

  /* set up correspondence, and have actsim report the writes
     (vcsprsim set a breakpoint) */
  ni->net = net;
  ni->last = s;
  glob_sim->extWatch (ni->type, ni->off, ni);
}

PLI_INT32 process_from_actsim (PLI_BYTE8 *args)
{
  vpiHandle task_call, call_scope;
  vpiHandle h;
  char *arg1, *arg2;

  task_call = vpi_handle (vpiSysTfCall, NULL);

  call_scope = vpi_handle (vpiScope, task_call);
  if (!call_scope) {
    vpi_printf ("Could not find current scope?\n");
    return 0;
  }

  h = vpi_iterate (vpiArgument, task_call);

  if (!pli_get_strarg (h, &arg1)) {
    vpi_printf ("Usage: $from_actsim(actsim-name,vcs-name,handle)\n");
    return 0;
  }

  if (!pli_get_strarg (h, &arg2)) {
    vpi_printf ("Usage: $from_actsim(actsim-name,vcs-name,handle)\n");
    return 0;
  }

  if (!pli_get_optactsim (h)) {
    vpi_printf ("$from_actsim: invalid handle (no design loaded with $actsim?)\n");
    return 0;
  }

  register_from_actsim (arg2, call_scope, arg1);

  free (arg1);
  free (arg2);
  return 1;
}

static void register_from_actsim_vec (char *vcs_name, vpiHandle scope,
				      int v1, int v2,
				      char *actsim_name, int p1, int p2)
{
  int idx1, idx2;
  char *buf1, *buf2;

  if (!vec_ranges ("$from_actsim_vec", v1, v2, p1, p2, &idx1, &idx2)) {
    return;
  }

  buf1 = (char *)malloc (strlen (vcs_name) + 32);
  buf2 = (char *)malloc (strlen (actsim_name) + 32);

  if (!buf1 || !buf2) {
    vpi_printf ("Could not allocate memory!\n");
    return;
  }

  do {
    sprintf (buf1, "%s[%d]", vcs_name, v1);
    sprintf (buf2, "%s[%d]", actsim_name, p1);
    register_from_actsim (buf1, scope, buf2);
    v1 = v1 + idx1;
    p1 = p1 + idx2;
  } while (v1 != v2+idx1);

  free (buf1);
  free (buf2);
  return;
}


PLI_INT32 process_from_actsim_vec (PLI_BYTE8 *args)
{
  vpiHandle task_call, call_scope;
  vpiHandle h;
  char *arg1, *arg2;
  int v1, v2;
  int p1, p2;

#define USAGE								\
  do {									\
    vpi_printf ("Usage: $from_actsim_vec(actsim-name, idx-start, idx-end, vcs-name, idx-start, idx-end, handle)\n"); \
    return 0;								\
  } while (0)

  task_call = vpi_handle (vpiSysTfCall, NULL);

  call_scope = vpi_handle (vpiScope, task_call);
  if (!call_scope) {
    vpi_printf ("Could not find current scope?\n");
    return 0;
  }

  h = vpi_iterate (vpiArgument, task_call);

  if (!pli_get_strarg (h, &arg1)) {
    USAGE;
  }

  if (!pli_get_intarg (h, &p1)) {
    USAGE;
  }

  if (!pli_get_intarg (h, &p2)) {
    USAGE;
  }

  if (!pli_get_strarg (h, &arg2)) {
    USAGE;
  }

  if (!pli_get_intarg (h, &v1)) {
    USAGE;
  }

  if (!pli_get_intarg (h, &v2)) {
    USAGE;
  }

  if (!pli_get_optactsim (h)) {
    vpi_printf ("$from_actsim_vec: invalid handle (no design loaded with $actsim?)\n");
    return 0;
  }

  register_from_actsim_vec (arg2, call_scope, v1, v2, arg1, p1, p2);

  free (arg1);
  free (arg2);
  return 1;
#undef USAGE
}


/*------------------------------------------------------------------------
 *  Loading a design
 *------------------------------------------------------------------------
 */

/* the factor between the two time units, which must be a whole number */
static int set_time_units (void)
{
  double vcs_unit = pow (10.0, (double) vpi_get (vpiTimePrecision, NULL));
  double act_unit = glob_sim->getTimescale ();
  double r;

  if (act_unit <= vcs_unit) {
    r = vcs_unit / act_unit;
    act_per_vcs = (Time_t) (r + 0.5);
    vcs_per_act = 1;
    if (fabs (r - (double) act_per_vcs) > 1e-6 * r) {
      return 0;
    }
  }
  else {
    r = act_unit / vcs_unit;
    vcs_per_act = (Time_t) (r + 0.5);
    act_per_vcs = 1;
    if (fabs (r - (double) vcs_per_act) > 1e-6 * r) {
      return 0;
    }
  }
  return 1;
}

static PLI_INT32 end_of_simulation (p_cb_data p)
{
  if (glob_sim) {
    /* closes the trace files */
    delete glob_sim;
    glob_sim = NULL;
  }
  return 0;
}

PLI_INT32 process_actsim (PLI_BYTE8 *args)
{
  vpiHandle task_call;
  vpiHandle h;
  vpiHandle fname;
  s_vpi_value arg, arg2;
  s_cb_data cb_data;
  std::vector<char *> argv;
  char *cmdline, *tok, *save;

  task_call = vpi_handle (vpiSysTfCall, NULL);
  h = vpi_iterate (vpiArgument, task_call);
  fname = h ? vpi_scan (h) : NULL;
  if (!fname) {
    vpi_printf ("Usage: $actsim(\"[options] file.act process\")\n");
    return 0;
  }
  arg.format = vpiStringVal;
  vpi_get_value (fname, &arg);
  cmdline = strdup (arg.value.str);

  if ((fname = vpi_scan (h))) {
    /* return the handle */
    arg2.format = vpiIntVal;
    arg2.value.integer = 0;
  }

  if (fname && vpi_scan (h)) {
    vpi_printf ("Usage: $actsim(\"[options] file.act process\", handle)\n");
    return 0;
  }

  if (used_actsim) {
    vpi_printf ("$actsim: a design is already loaded, and actsim simulates one design at a time\n");
    return 0;
  }

  /*
   * If there is an argument, then set it
   */
  if (fname) {
    vpi_free_object (vpi_put_value (fname, &arg2, NULL, vpiNoDelay));
  }

  if (getenv ("ACTSIM_VPI_DEBUG")) {
    debug_level = atoi (getenv ("ACTSIM_VPI_DEBUG"));
  }

  /* the string is the command line of actsim */
  argv.push_back (strdup ("actsim"));
  for (tok = strtok_r (cmdline, " \t\n", &save); tok;
       tok = strtok_r (NULL, " \t\n", &save)) {
    argv.push_back (tok);
  }
  argv.push_back (NULL);

  optind = 1;
  actsim_setup ((int) argv.size () - 1, &argv[0]);
  actsim_cli_init ();
  used_actsim = 1;

  marker = new ActsimMarker ();
  ActSimCore::extChanged = node_changed;

  if (!set_time_units ()) {
    vpi_printf ("**vpi-actsim** the time precision of the Verilog simulation (1e%d s) and actsim's time unit (%g s) must be whole multiples of one another\n",
		(int) vpi_get (vpiTimePrecision, NULL),
		glob_sim->getTimescale ());
    fatal ();
    return 0;
  }

  /* actsim's time now (its initialization may have taken some)
     corresponds to the current Verilog time */
  time_offset = 0;
  time_offset = (long long) act_time () - (long long) my_vcs_current_time ();

  cb_data.reason = cbEndOfSimulation;
  cb_data.cb_rtn = end_of_simulation;
  cb_data.obj = NULL;
  cb_data.time = NULL;
  cb_data.value = NULL;
  cb_data.user_data = NULL;
  vpi_register_cb (&cb_data);

  register_self_callback (my_vcs_current_time ());

  return 0;
}

PLI_INT32 process_actsim_cmd (PLI_BYTE8 *args)
{
  vpiHandle task_call;
  vpiHandle h;
  char *cmd;
  Time_t vcstime;

  task_call = vpi_handle (vpiSysTfCall, NULL);

  h = vpi_iterate (vpiArgument, task_call);

  if (!pli_get_strarg (h, &cmd)) {
    vpi_printf ("Usage: $actsim_cmd(command,handle)\n");
    return 0;
  }

  if (!pli_get_optactsim (h)) {
    vpi_printf ("$actsim_cmd: invalid handle (no design loaded with $actsim?)\n");
    return 0;
  }

  /* the command runs at the current time, and what it changes
     is passed on */
  vcstime = my_vcs_current_time ();
  _set_acttime (vcstime);
  actsim_cli_run (cmd);
  fflush (stdout);
  _run_actsim (vcstime);
  register_self_callback (vcstime);

  free (cmd);
  return 1;
}

/*
  Register actsim tasks
*/
void register_actsim (void)
{
  s_vpi_systf_data s;
  unsigned int i;

  /* register tasks */
  for (i=0; i < sizeof (f)/sizeof (f[0]); i++) {
    if (f[i].ret) {
      s.type = vpiSysFunc;
      s.sysfunctype = vpiIntFunc;
    }
    else {
      s.type = vpiSysTask;
      s.sysfunctype = 0;
    }
    s.tfname = (PLI_BYTE8 *) f[i].name;
    s.calltf = f[i].f;
    s.compiletf = NULL;
    s.sizetf = NULL;
    s.user_data = NULL;
    vpi_register_systf (&s);
  }
}
