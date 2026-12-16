/*************************************************************************
 *
 *  VPI provider: callbacks, the run loop, and the vpi_* commands.
 *
 *  Scheduling of one time step T
 *    1. the events at T run one at a time; after each one, the value
 *       change callbacks it caused are called;
 *    2. when no event is left at T, puts made with vpiInertialDelay
 *       are applied and the cbReadWriteSynch callbacks are called; if
 *       this created events, callbacks or puts at T, back to 1;
 *    3. the cbReadOnlySynch callbacks are called (puts are refused);
 *    4. time moves to the next event; cbNextSimTime callbacks are
 *       called there.
 *
 **************************************************************************
 */
#include <stdio.h>
#include <math.h>
#include <dlfcn.h>
#include <lisp.h>
#include <lispCli.h>
#include "vpi_impl.h"

namespace actvpi {

VpiState vpi;

void _warn_once (bool *flag, const char *msg)
{
  if (!*flag) {
    *flag = true;
    fprintf (stderr, "actsim-vpi: %s\n", msg);
  }
}

void _fill_time (p_vpi_time t)
{
  unsigned long now = _now ();
  if (!t) return;
  if (t->type == vpiScaledRealTime) {
    t->real = (double) now * glob_sim->getTimescale ();
  }
  else {
    t->high = (PLI_UINT32) (now >> 32);
    t->low = (PLI_UINT32) (now & 0xffffffffUL);
  }
}

/*------------------------------------------------------------------------
 *  Value change subscriptions
 *------------------------------------------------------------------------
 */
static void _ext_changed (void *cookie)
{
  NodeSub *n = (NodeSub *) cookie;
  if (!n->queued) {
    n->queued = true;
    vpi.pending.push_back (n);
  }
}

void _subscribe (VSig *s)
{
  if (s->subscribed || s->virt) return;
  int type = s->is_int ? 1 : 0;
  for (size_t i = 0; i < s->offs.size (); i++) {
    unsigned long key = ((unsigned long) type) | (((unsigned long) s->offs[i]) << 2);
    NodeSub *n;
    std::map<unsigned long, NodeSub *>::iterator it = vpi.subs.find (key);
    if (it == vpi.subs.end ()) {
      n = new NodeSub ();
      n->type = type;
      n->off = s->offs[i];
      n->queued = false;
      vpi.subs[key] = n;
    }
    else {
      n = it->second;
    }
    /* (re)attach: a NodeSub without signals is detached, not freed */
    glob_sim->extWatch (type, s->offs[i], n);
    n->sigs.push_back (s);
  }
  s->subscribed = true;
}

static void _unsubscribe (VSig *s)
{
  if (!s->subscribed || s->virt) return;
  int type = s->is_int ? 1 : 0;
  for (size_t i = 0; i < s->offs.size (); i++) {
    unsigned long key = ((unsigned long) type) | (((unsigned long) s->offs[i]) << 2);
    std::map<unsigned long, NodeSub *>::iterator it = vpi.subs.find (key);
    if (it == vpi.subs.end ()) continue;
    NodeSub *n = it->second;
    for (size_t j = 0; j < n->sigs.size (); j++) {
      if (n->sigs[j] == s) {
	n->sigs.erase (n->sigs.begin () + j);
	break;
      }
    }
    /* the NodeSub stays allocated: it may be sitting in vpi.pending */
    if (n->sigs.empty ()) {
      glob_sim->extUnwatch (type, s->offs[i]);
    }
  }
  s->subscribed = false;
}

static void _call (VCb *cb)
{
  if (cb->want_time) {
    _fill_time (&cb->tm);
  }
  if (cb->want_value && cb->sig) {
    vpi_get_value (H (cb->sig), &cb->val);
  }
  cb->in_call = true;
  (*cb->d.cb_rtn) (&cb->d);
  cb->in_call = false;
}

/* drop removed callbacks of a signal; unsubscribe when none is left */
void _reap_sig (VSig *s)
{
  size_t j = 0;
  for (size_t i = 0; i < s->cbs.size (); i++) {
    if (s->cbs[i]->state == CB_REMOVED) {
      delete s->cbs[i];
    }
    else {
      s->cbs[j++] = s->cbs[i];
    }
  }
  s->cbs.resize (j);
  if (s->cbs.empty ()) {
    _unsubscribe (s);
  }
}

static void _do_reset (void);
static void _fire_late (void);

static void _dispatch_changes (void)
{
  for (;;) {
    if (vpi.reset_req) {
      _do_reset ();
    }
    if (vpi.edge_req) {
      /* the pins are read here: after every write of the batch that
	 raised the clock, before the callbacks of the clock */
      vpi.edge_req = false;
      _chan_edge ();
    }
    if (vpi.pending.empty () && vpi.vpending.empty ()) {
      if (vpi.nba.empty ()) break;
      /* nothing is left to call: the pins driven from here change now */
      std::vector<sig_put> puts;
      puts.swap (vpi.nba);
      for (size_t i = 0; i < puts.size (); i++) {
	_virt_set (puts[i].sig, puts[i].bits);
      }
      continue;
    }
    std::vector<NodeSub *> nodes;
    std::vector<VSig *> sigs;
    nodes.swap (vpi.pending);
    for (size_t i = 0; i < nodes.size (); i++) {
      NodeSub *n = nodes[i];
      n->queued = false;
      for (size_t j = 0; j < n->sigs.size (); j++) {
	if (!n->sigs[j]->queued) {
	  n->sigs[j]->queued = true;
	  sigs.push_back (n->sigs[j]);
	}
      }
    }
    {
      std::vector<VSig *> vs;
      vs.swap (vpi.vpending);
      for (size_t i = 0; i < vs.size (); i++) {
	vs[i]->vqueued = false;
	if (!vs[i]->queued) {
	  vs[i]->queued = true;
	  sigs.push_back (vs[i]);
	}
      }
    }
    for (size_t i = 0; i < sigs.size (); i++) {
      VSig *s = sigs[i];
      std::string cur;
      s->queued = false;
      _sig_binstr (s, cur);
      if (cur == s->last) continue;
      s->last = cur;
      /* a callback may register or remove callbacks on this signal */
      std::vector<VCb *> cbs (s->cbs);
      for (size_t j = 0; j < cbs.size (); j++) {
	if (cbs[j]->state == CB_ACTIVE) {
	  _call (cbs[j]);
	}
      }
      _reap_sig (s);
    }
  }
}

/*------------------------------------------------------------------------
 *  Timers: events in actsim's own queue
 *------------------------------------------------------------------------
 */
#define VPI_MAX_EVENT_DELAY 0x40000000UL

class VpiTimer : public ActSimDES {
public:
  VpiTimer () { }
  ~VpiTimer () { }
  int Step (Event *ev);
  void computeFanout () { }
  void sPrintCause (char *buf, int sz) { snprintf (buf, sz, "-vpi-"); }
  void arm (VCb *cb) {
    unsigned long d = cb->remain;
    if (d > VPI_MAX_EVENT_DELAY) d = VPI_MAX_EVENT_DELAY;
    cb->remain -= d;
    new Event (this, 0, (int) d, cb);
  }
};

static VpiTimer *_timer = NULL;

void _timer_arm (VCb *cb)
{
  _timer->arm (cb);
}

int VpiTimer::Step (Event *ev)
{
  VCb *cb = (VCb *) ev->getCause ();
  if (cb->state == CB_REMOVED) {
    delete cb;
    return 1;
  }
  if (cb->remain > 0) {
    arm (cb);
    return 1;
  }
  if (vpi.in_reset) {
    /* the design's initialization is taking simulated time */
    vpi.late.push_back (cb);
    return 1;
  }
  _call (cb);
  delete cb;
  return 1;
}

/*
 * Re-initialize the design. Called between events only. Time, the
 * application's timers and the values it drives are kept; everything
 * else starts over, so every signal with a value-change callback is
 * checked afterwards.
 */
static void _do_reset (void)
{
  static bool warned = false;
  unsigned long t0 = _now ();

  vpi.reset_req = false;
  vpi.in_reset = true;
  actsim_ext_reset ();
  vpi.in_reset = false;
  _chan_reset ();

  for (std::map<unsigned long, NodeSub *>::iterator it = vpi.subs.begin ();
       it != vpi.subs.end (); ++it) {
    if (!it->second->sigs.empty ()) {
      _ext_changed (it->second);
    }
  }
  printf ("actsim-vpi: design re-initialized at time %lu (`%s' driven to %d)\n",
	  t0, vpi.reset_sig ? vpi.reset_sig->path.c_str () : "?", vpi.reset_level);
  if (_now () != t0) {
    _warn_once (&warned, "the initialization of the design takes simulated "
		"time; timers that expired meanwhile fire late");
  }
  fflush (stdout);
  if (!vpi.late.empty ()) {
    _fire_late ();
  }
}

/*------------------------------------------------------------------------
 *  The run loop
 *------------------------------------------------------------------------
 */
static unsigned long _peek_tm;
static bool _peek_fn (Event *ev, unsigned long tm)
{
  /* the first entry visited is the root of the heap: the earliest event */
  _peek_tm = tm;
  return true;
}

static bool _peek (unsigned long *t)
{
  if (!SimDES::matchPendingEvent (_peek_fn)) {
    return false;
  }
  *t = _peek_tm;
  return true;
}

/* call and discard a list of one-shot callbacks */
static void _fire_list (std::vector<VCb *> &l)
{
  std::vector<VCb *> cbs;
  cbs.swap (l);
  for (size_t i = 0; i < cbs.size (); i++) {
    if (cbs[i]->state == CB_ACTIVE) {
      _call (cbs[i]);
    }
    delete cbs[i];
  }
}

static void _fire_late (void)
{
  _fire_list (vpi.late);
}

void _apply_deferred (void)
{
  std::vector<sig_put> puts;
  puts.swap (vpi.deferred);
  for (size_t i = 0; i < puts.size (); i++) {
    _sig_apply (puts[i].sig, puts[i].bits);
  }
}

static bool _stop (void)
{
  return vpi.finish || actsim_interrupted ();
}

/* run the rest of the current time step */
static void _settle (void)
{
  for (;;) {
    unsigned long t;
    bool again = false;

    while (!_stop () && _peek (&t) && t == _now ()) {
      SimDES::Advance (1);
      _dispatch_changes ();
    }
    if (_stop ()) return;

    if (!vpi.deferred.empty ()) {
      _apply_deferred ();
      _dispatch_changes ();
      again = true;
    }
    if (!vpi.cb_rw.empty ()) {
      _fire_list (vpi.cb_rw);
      _dispatch_changes ();
      again = true;
    }
    if (!again) break;
  }
  if (!vpi.cb_ro.empty ()) {
    vpi.in_ro = true;
    _fire_list (vpi.cb_ro);
    vpi.in_ro = false;
  }
}

} /* namespace actvpi */

using namespace actvpi;

static int actsim_vpi_run (void)
{
  if (!vpi.loaded) {
    fprintf (stderr, "vpi_run: no VPI application loaded (use -l <lib>)\n");
    return 0;
  }
  if (vpi.running) {
    fprintf (stderr, "vpi_run: already running\n");
    return 0;
  }
  if (vpi.finish) {
    fprintf (stderr, "vpi_run: the VPI application has finished\n");
    return 0;
  }
  if (vpi.reset_failed) {
    /* otherwise a script with a mistyped name would run without resets */
    fprintf (stderr, "vpi_run: the last vpi_reset_on command failed; "
	     "not running\n");
    return 0;
  }
  if (vpi.clock_failed) {
    fprintf (stderr, "vpi_run: the last vpi_clock command failed; "
	     "not running\n");
    return 0;
  }
  vpi.running = true;
  vpi.edge_req = false;

  /* callbacks registered before this point saw the initial values */
  _fire_list (vpi.cb_start);
  _dispatch_changes ();
  _settle ();

  while (!_stop ()) {
    unsigned long t;
    if (!_peek (&t)) {
      printf ("actsim-vpi: no pending events at time %lu; ending the simulation\n",
	      _now ());
      break;
    }
    /* only the callbacks registered before time moves */
    std::vector<VCb *> next;
    if (t != _now ()) {
      next.swap (vpi.cb_next);
    }
    SimDES::Advance (1);
    if (!next.empty ()) {
      _fire_list (next);
    }
    _dispatch_changes ();
    _settle ();
  }

  vpi.running = false;
  if (actsim_interrupted () && !vpi.finish) {
    printf ("actsim-vpi: interrupted at time %lu\n", _now ());
    fflush (stdout);
    return 1;
  }
  vpi.finish = true;
  _fire_list (vpi.cb_end);
  for (size_t i = 0; i < vpi.virt_top.size (); i++) {
    if (!vpi.virt_top[i]->used) {
      /* most likely a mistyped name in vpi_clock or vpi_reset_on */
      fprintf (stderr, "actsim-vpi: WARNING: the VPI application never "
	       "looked up `%s', the signal created for it\n",
	       vpi.virt_top[i]->path.c_str ());
    }
  }
  fflush (stdout);
  return 1;
}

/*------------------------------------------------------------------------
 *  Loading
 *------------------------------------------------------------------------
 */
static int actsim_vpi_reset_on (const char *name, int level)
{
  vpi.reset_failed = true;
  if (!vpi.loaded) {
    fprintf (stderr, "vpi_reset_on: no VPI application loaded (use -l <lib>)\n");
    return 0;
  }
  _mk_top ();
  /* a design shown through channel pins has no reset of its own */
  VSig *s = _top_bool (name, vpi.clk_sig != NULL, "vpi_reset_on");
  if (!s) return 0;
  vpi.reset_sig = s;
  vpi.reset_level = level ? 1 : 0;
  vpi.reset_failed = false;
  return 1;
}

static int actsim_vpi_clock (const char *name)
{
  vpi.clock_failed = true;
  if (!vpi.loaded) {
    fprintf (stderr, "vpi_clock: no VPI application loaded (use -l <lib>)\n");
    return 0;
  }
  if (vpi.clk_sig) {
    fprintf (stderr, "vpi_clock: the clock is already `%s'\n",
	     vpi.clk_sig->path.c_str ());
    return 0;
  }
  if (vpi.reset_sig) {
    fprintf (stderr, "vpi_clock: give vpi_clock before vpi_reset_on\n");
    return 0;
  }
  _mk_top ();
  VSig *s = _top_bool (name, true, "vpi_clock");
  if (!s) return 0;
  vpi.clk_sig = s;
  _chan_setup ();
  vpi.clock_failed = false;
  return 1;
}

static int actsim_vpi_chan_pins (const char *valid, const char *ready, const char *data)
{
  if (vpi.clk_sig) {
    fprintf (stderr, "vpi_chan_pins: give it before vpi_clock\n");
    return 0;
  }
  vpi.pin_valid = valid;
  vpi.pin_ready = ready;
  vpi.pin_data = data;
  return 1;
}

static int actsim_vpi_chan_depth (int n)
{
  if (n < 1) {
    fprintf (stderr, "vpi_chan_depth: the depth must be at least 1\n");
    return 0;
  }
  vpi.chan_depth = n;
  return 1;
}

int actsim_vpi_load (const char *spec)
{
  std::string lib = spec;
  std::string entry;
  size_t c = lib.rfind (':');
  void *dl;

  if (c != std::string::npos && lib.find ('/', c) == std::string::npos) {
    entry = lib.substr (c + 1);
    lib = lib.substr (0, c);
  }

  double ts = glob_sim->getTimescale ();
  double p = round (log10 (ts));
  if (fabs (pow (10.0, p) - ts) > 1e-3 * ts) {
    fprintf (stderr, "actsim-vpi: the time scale (%g s) must be a power of ten\n", ts);
    return 0;
  }

  _mk_top ();
  if (!_timer) {
    _timer = new VpiTimer ();
    /* the application's timers outlive a reset of the design */
    actsim_ext_keep_events (_timer);
  }
  ActSimCore::extChanged = _ext_changed;
  vpi.loaded = true;

  dl = dlopen (lib.c_str (), RTLD_NOW | RTLD_GLOBAL);
  if (!dl) {
    fprintf (stderr, "actsim-vpi: %s\n", dlerror ());
    return 0;
  }
  if (!entry.empty ()) {
    void (*fn) (void) = (void (*) (void)) dlsym (dl, entry.c_str ());
    if (!fn) {
      fprintf (stderr, "actsim-vpi: no `%s' in %s\n", entry.c_str (), lib.c_str ());
      return 0;
    }
    (*fn) ();
    return 1;
  }
  void (**tab) (void) = (void (**) (void)) dlsym (dl, "vlog_startup_routines");
  if (!tab) {
    fprintf (stderr, "actsim-vpi: no vlog_startup_routines in %s\n", lib.c_str ());
    return 0;
  }
  for (; *tab; tab++) {
    (**tab) ();
  }
  return 1;
}

/*------------------------------------------------------------------------
 *  Commands
 *------------------------------------------------------------------------
 */
static int process_vpi_run (int argc, char **argv)
{
  if (argc != 1) {
    fprintf (stderr, "Usage: %s\n", argv[0]);
    return LISP_RET_ERROR;
  }
  if (!actsim_vpi_run ()) {
    return LISP_RET_ERROR;
  }
  return LISP_RET_TRUE;
}

static int process_vpi_reset_on (int argc, char **argv)
{
  int level = 1;
  if (argc != 2 && argc != 3) {
    fprintf (stderr, "Usage: %s <name> [0|1]\n", argv[0]);
    return LISP_RET_ERROR;
  }
  if (argc == 3) {
    if (strcmp (argv[2], "0") == 0) {
      level = 0;
    }
    else if (strcmp (argv[2], "1") != 0) {
      fprintf (stderr, "%s: the level must be 0 or 1\n", argv[0]);
      return LISP_RET_ERROR;
    }
  }
  if (!actsim_vpi_reset_on (argv[1], level)) {
    return LISP_RET_ERROR;
  }
  return LISP_RET_TRUE;
}

static int process_vpi_clock (int argc, char **argv)
{
  if (argc != 2) {
    fprintf (stderr, "Usage: %s <name>\n", argv[0]);
    return LISP_RET_ERROR;
  }
  if (!actsim_vpi_clock (argv[1])) {
    return LISP_RET_ERROR;
  }
  return LISP_RET_TRUE;
}

static int process_vpi_chan_pins (int argc, char **argv)
{
  if (argc != 4) {
    fprintf (stderr, "Usage: %s <valid> <ready> <data>\n", argv[0]);
    return LISP_RET_ERROR;
  }
  if (!actsim_vpi_chan_pins (argv[1], argv[2], argv[3])) {
    return LISP_RET_ERROR;
  }
  return LISP_RET_TRUE;
}

static int process_vpi_chan_depth (int argc, char **argv)
{
  if (argc != 2) {
    fprintf (stderr, "Usage: %s <n>\n", argv[0]);
    return LISP_RET_ERROR;
  }
  if (!actsim_vpi_chan_depth (atoi (argv[1]))) {
    return LISP_RET_ERROR;
  }
  return LISP_RET_TRUE;
}

static struct LispCliCommand vpi_cmds[] = {
  { "vpi_run", "- hand the simulation to the VPI applications loaded with -l", process_vpi_run },
  { "vpi_reset_on", "<name> [0|1] - during vpi_run, re-initialize the design when the VPI application drives <name> to the level (default 1)", process_vpi_reset_on },
  { "vpi_clock", "<name> - show the channel ports of the top-level process to the VPI application as valid/ready pins, clocked by the rising edges of <name>", process_vpi_clock },
  { "vpi_chan_pins", "<valid> <ready> <data> - names of the pins of a channel port (before vpi_clock; default: valid ready data)", process_vpi_chan_pins },
  { "vpi_chan_depth", "<n> - words a channel port takes from its pins ahead of the design before ready drops (default 2)", process_vpi_chan_depth },
};

void actsim_vpi_add_commands (void)
{
  LispCliAddCommands (NULL, vpi_cmds, sizeof (vpi_cmds)/sizeof (vpi_cmds[0]));
}
