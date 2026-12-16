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
 *  Object model
 *    process instance          vpiModule (vpiGenScope for an element
 *                              of an instance array, named "x[i]")
 *    bool                      vpiNet, 1 bit
 *    bool x[N] (1-D)           vpiNet vector [N-1:0], bit k = k-th element
 *    int<W>                    vpiReg vector [W-1:0]
 *    channel port of the top   vpiModule holding valid/ready/data nets
 *    process (vpi_clock)       (see "Channel ports" below)
 *  Other channels, structures and parameters are not visible.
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
 *  Channel ports (vpi_clock <clk>)
 *    A clocked testbench talks to a channel through valid/ready pins.
 *    Each channel port c of the top-level process is shown as a scope c
 *    with the nets c.<valid>, c.<ready> and one net per data field
 *    (c.<data> for a channel of int or bool; the field names for a
 *    channel of a structure); the same nets also answer to the flat
 *    names c_<valid>, c_<ready>, ... The clock, and the reset signal of
 *    vpi_reset_on, are created as nets of the top level when the design
 *    has no Boolean of that name.
 *
 *    The transfer rule is the usual one: a word moves at a rising clock
 *    edge at which valid and ready are both 1. The layer reads the pins
 *    at the edge, after all the writes of the same batch, and changes
 *    the pins it drives (ready of a port the design receives on; valid
 *    and data of a port it sends on) after the value-change callbacks
 *    of the clock have run, as a register clocked by that edge would.
 *    Towards the design it is an ordinary sender or receiver: a word
 *    taken from the testbench is sent on the channel, and blocks there
 *    until the design receives it; a word the design sends is received
 *    when the pins are free.
 *
 **************************************************************************
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>
#include <dlfcn.h>
#include <ctype.h>
#include <string>
#include <vector>
#include <deque>
#include <map>
#include "actsim.h"
#include <lisp.h>
#include <lispCli.h>
#include "vpi_user.h"
#include "ext_ctl.h"

/* from sv_vpi_user.h (IEEE 1800) */
#ifndef vpiPacked
#define vpiPacked 630
#endif

#define ACTSIM_VPI_PRODUCT "actsim"
#define ACTSIM_VPI_VERSION "1.0"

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

static VpiState vpi;

static s_vpi_error_info _err;
static char _errmsg[1024];
static bool _have_err = false;

static void _set_err (const char *fmt, ...)
{
  va_list ap;
  va_start (ap, fmt);
  vsnprintf (_errmsg, sizeof (_errmsg), fmt, ap);
  va_end (ap);
  _have_err = true;
}

static void _warn_once (bool *flag, const char *msg)
{
  if (!*flag) {
    *flag = true;
    fprintf (stderr, "actsim-vpi: %s\n", msg);
  }
}

static inline unsigned long _now (void) { return SimDES::CurTimeLo (); }

static void _fill_time (p_vpi_time t)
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
 *  Names: walk the ACT scopes
 *------------------------------------------------------------------------
 */
static void _split_component (const std::string &c, std::string &base,
			      std::string &idx)
{
  size_t p = c.find ('[');
  if (p == std::string::npos) {
    base = c;
    idx = "";
  }
  else {
    base = c.substr (0, p);
    idx = c.substr (p);
  }
}

/* names of the elements of an array, in index order: "[0]", "[1]", ... */
static void _array_elems (Array *a, std::vector<std::string> &out)
{
  Arraystep *as = new Arraystep (a);
  while (!as->isend ()) {
    char *s = as->string ();
    out.push_back (s);
    FREE (s);
    as->step ();
  }
  delete as;
}

static bool _is_plain_bool (InstType *it)
{
  return TypeFactory::isBoolType (it) && !TypeFactory::isParamType (it)
    && !TypeFactory::isChanType (it);
}

static bool _is_plain_int (InstType *it)
{
  return TypeFactory::isIntType (it) && !TypeFactory::isParamType (it)
    && !TypeFactory::isChanType (it);
}

static VSig *_make_sig (const std::string &path, const std::string &name,
			InstType *it, bool whole_array)
{
  VSig *s = new VSig ();
  int type, off;

  s->path = path;
  s->name = name;
  if (whole_array) {
    std::vector<std::string> el;
    _array_elems (it->arrayInfo (), el);
    s->is_array = true;
    s->width = (int) el.size ();
    for (size_t i = 0; i < el.size (); i++) {
      std::string p = path + el[i];
      if (!actsim_ext_lookup (p.c_str (), &type, &off) || type != 0) {
	delete s;
	return NULL;
      }
      s->offs.push_back (off);
      s->elems.push_back (p);
    }
    if (s->width == 0) {
      delete s;
      return NULL;
    }
  }
  else {
    if (!actsim_ext_lookup (path.c_str (), &type, &off)) {
      delete s;
      return NULL;
    }
    s->offs.push_back (off);
    if (type == 1) {
      /* the width comes from the type: the state holds a 1-bit value
	 until the variable is first assigned */
      s->is_int = true;
      s->width = TypeFactory::bitWidth (it);
      if (s->width <= 0) {
	delete s;
	return NULL;
      }
    }
    else {
      s->width = 1;
    }
  }
  s->left = new VConst (s->width - 1);
  s->right = new VConst (0);
  return s;
}

/*
 * Find the object "name" within scope sc. Returns NULL if it does not
 * exist, is not a visible kind of object, or has no simulation state.
 */
static VObj *_find_in_scope (VScope *sc, const std::string &comp)
{
  std::string path = sc->path.empty () ? comp : sc->path + "." + comp;
  std::map<std::string, VObj *>::iterator mi = vpi.objs.find (path);
  if (mi != vpi.objs.end ()) {
    return mi->second;
  }

  std::string base, idx;
  _split_component (comp, base, idx);
  if (base.empty () || !sc->proc) return NULL;

  Scope *s = sc->proc->CurScope ();
  ValueIdx *vx = s->LookupVal (base.c_str ());
  if (!vx || !vx->t) return NULL;

  InstType *it = vx->t;
  Array *a = it->arrayInfo ();
  VObj *ret = NULL;

  if (a) {
    /* the index, when given, has to name one element */
    if (!idx.empty ()) {
      std::vector<std::string> el;
      bool found = false;
      _array_elems (a, el);
      for (size_t i = 0; i < el.size () && !found; i++) {
	if (el[i] == idx) found = true;
      }
      if (!found) return NULL;
    }
  }
  else if (!idx.empty ()) {
    return NULL;
  }

  if (TypeFactory::isProcessType (it)) {
    if (a && idx.empty ()) {
      /* an instance array is not an object; its elements are */
      return NULL;
    }
    Process *p = dynamic_cast<Process *> (it->BaseType ());
    if (!p || !p->isExpanded ()) return NULL;
    VScope *ns = new VScope ();
    ns->path = path;
    ns->name = comp;
    ns->proc = p;
    ns->is_elem = (a != NULL);
    ret = ns;
  }
  else if (_is_plain_bool (it) || _is_plain_int (it)) {
    if (a && idx.empty ()) {
      if (!_is_plain_bool (it) || a->nDims () != 1) return NULL;
      ret = _make_sig (path, comp, it, true);
    }
    else {
      ret = _make_sig (path, comp, it, false);
    }
  }
  if (ret) {
    vpi.objs[path] = ret;
  }
  return ret;
}

/* split "a.b[0].c" into components */
static void _split_path (const std::string &p, std::vector<std::string> &out)
{
  size_t start = 0;
  int depth = 0;
  for (size_t i = 0; i < p.size (); i++) {
    if (p[i] == '[') depth++;
    else if (p[i] == ']') depth--;
    else if (p[i] == '.' && depth == 0) {
      out.push_back (p.substr (start, i - start));
      start = i + 1;
    }
  }
  out.push_back (p.substr (start));
}

static VObj *_find_rel (VScope *sc, const std::string &rel)
{
  std::vector<std::string> comps;
  VObj *cur = sc;
  _split_path (rel, comps);
  for (size_t i = 0; i < comps.size (); i++) {
    if (!cur || cur->kind != H_SCOPE) return NULL;
    cur = _find_in_scope ((VScope *) cur, comps[i]);
  }
  return cur;
}

static void _mk_top (void)
{
  if (vpi.top) return;
  Process *p = actsim_top ();
  const char *nm = p->getName ();
  const char *lt = strchr (nm, '<');
  if (lt) {
    vpi.top_name = std::string (nm, lt - nm);
  }
  else {
    vpi.top_name = nm;
  }
  /* a process in a namespace goes by its own name */
  size_t ns = vpi.top_name.rfind ("::");
  if (ns != std::string::npos) {
    vpi.top_name = vpi.top_name.substr (ns + 2);
  }
  vpi.top = new VScope ();
  vpi.top->path = "";
  vpi.top->name = vpi.top_name;
  vpi.top->proc = p;
}

/*------------------------------------------------------------------------
 *  Values
 *------------------------------------------------------------------------
 */
static void _sig_binstr (VSig *s, std::string &out)
{
  if (s->virt) {
    out = s->vval;
    return;
  }
  out.resize (s->width);
  if (s->is_int) {
    BigInt *v = glob_sim->getInt (s->offs[0]);
    int len = v->getLen ();
    int vw = v->getWidth ();
    for (int i = 0; i < s->width; i++) {
      unsigned long w = (i / 64 < len && i < vw) ? v->getVal (i / 64) : 0;
      out[s->width - 1 - i] = ((w >> (i % 64)) & 1) ? '1' : '0';
    }
  }
  else {
    for (int i = 0; i < s->width; i++) {
      int b = glob_sim->getBool (s->offs[i]);
      out[s->width - 1 - i] = (b == 0 ? '0' : (b == 1 ? '1' : 'x'));
    }
  }
}

static bool _warned_x = false;

/* set a virtual net; its value-change callbacks run at the next dispatch */
static void _virt_set (VSig *s, const std::string &bits)
{
  int n = (int) bits.size ();
  std::string nv (s->width, '0');
  for (int i = 0; i < s->width; i++) {
    char c = (i < n) ? bits[n - 1 - i] : '0';
    nv[s->width - 1 - i] = (c == '0' || c == '1') ? c : 'x';
  }
  if (nv == s->vval) return;
  s->vval.swap (nv);
  if (!s->cbs.empty () && !s->vqueued) {
    s->vqueued = true;
    vpi.vpending.push_back (s);
  }
}

/*
 * The application changed the 1-bit signal s to v ('0', '1' or 'x'). If
 * s is the clock or the reset, note the rising edge or the reset: the
 * run loop acts on them between events (_dispatch_changes).
 */
static void _clock_or_reset (VSig *s, char v)
{
  if (s == vpi.clk_sig && v == '1') {
    vpi.edge_req = true;
  }
  if (s == vpi.reset_sig && v == (vpi.reset_level ? '1' : '0')
      && vpi.running && !vpi.in_reset) {
    vpi.reset_req = true;
  }
}

/* apply a value given as a string of 0/1/x/z, MSB first, now */
static void _sig_apply (VSig *s, const std::string &bits)
{
  int n = (int) bits.size ();
  if (s->virt) {
    char ov = s->vval[s->width - 1];
    _virt_set (s, bits);
    char nv = s->vval[s->width - 1];
    if (ov != nv) {
      _clock_or_reset (s, nv);
    }
    return;
  }
  if (s->is_int) {
    BigInt nv;
    nv.setWidth (s->width);
    int len = nv.getLen ();
    for (int u = 0; u < len; u++) {
      unsigned long w = 0;
      for (int i = 0; i < 64; i++) {
	int bit = u * 64 + i;
	if (bit >= s->width) break;
	char c = (bit < n) ? bits[n - 1 - bit] : '0';
	if (c == '1') {
	  w |= (1UL << i);
	}
	else if (c != '0') {
	  _warn_once (&_warned_x, "X/Z written to an integer is taken as 0");
	}
      }
      nv.setVal (u, w);
    }
    actsim_ext_set_int (s->offs[0], nv);
  }
  else {
    for (int i = 0; i < s->width; i++) {
      char c = (i < n) ? bits[n - 1 - i] : '0';
      int v = (c == '0' ? 0 : (c == '1' ? 1 : 2));
      if (glob_sim->getBool (s->offs[i]) != v) {
	actsim_ext_set_bool (s->offs[i], v);
	_clock_or_reset (s, c);
      }
    }
  }
}

/* convert a vpi value into a bit string for signal s; false on error */
static bool _value_to_bits (VSig *s, p_vpi_value v, std::string &bits)
{
  switch (v->format) {
  case vpiBinStrVal:
    bits = v->value.str ? v->value.str : "";
    for (size_t i = 0; i < bits.size (); i++) {
      char c = bits[i];
      if (c == 'X' || c == 'Z' || c == 'z') bits[i] = 'x';
      else if (c != '0' && c != '1' && c != 'x') return false;
    }
    return true;

  case vpiIntVal:
    {
      unsigned int x = (unsigned int) v->value.integer;
      int sgn = (v->value.integer < 0);
      bits.resize (s->width);
      for (int i = 0; i < s->width; i++) {
	int b = (i < 32) ? ((x >> i) & 1) : sgn;
	bits[s->width - 1 - i] = b ? '1' : '0';
      }
    }
    return true;

  case vpiScalarVal:
    bits.assign (s->width, '0');
    bits[s->width - 1] = (v->value.scalar == vpi0 ? '0' :
			  (v->value.scalar == vpi1 ? '1' : 'x'));
    return true;

  case vpiHexStrVal:
    {
      const char *h = v->value.str ? v->value.str : "";
      bits = "";
      for (; *h; h++) {
	int d;
	if (*h >= '0' && *h <= '9') d = *h - '0';
	else if (*h >= 'a' && *h <= 'f') d = *h - 'a' + 10;
	else if (*h >= 'A' && *h <= 'F') d = *h - 'A' + 10;
	else if (*h == 'x' || *h == 'X' || *h == 'z' || *h == 'Z') {
	  bits += "xxxx";
	  continue;
	}
	else return false;
	for (int i = 3; i >= 0; i--) {
	  bits += ((d >> i) & 1) ? '1' : '0';
	}
      }
    }
    return true;

  default:
    return false;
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

static void _subscribe (VSig *s)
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
static void _reap_sig (VSig *s)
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
static void _chan_edge (void);
static void _chan_reset (void);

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

/*------------------------------------------------------------------------
 *  Channel ports as valid/ready pins
 *------------------------------------------------------------------------
 */
struct ChanField {
  std::string name;
  int width;
  bool is_bool;
  int pos;			// index of the value in an expr_multires
  VSig *sig;
};

typedef std::vector<std::string> chan_word;	// one bit string per field

/*
 * The other end of one channel port of the top-level process. Towards
 * the design it does what a CHP process does (see ChpSim::varSend and
 * varRecv): a send or receive completes at once when the design is
 * already waiting, and otherwise is left posted on the channel, where
 * probes of the design see it, until the design completes it and wakes
 * this object up.
 */
class VpiChan : public ActSimDES {
public:
  VpiChan () {
    to_dut = false; off = -1; dtype = NULL; valid = NULL; ready = NULL;
    dead = false; posted = false; v = false; have_hold = false;
    reported = false;
  }
  ~VpiChan () { }
  int Step (Event *ev);
  void computeFanout () { }
  void sPrintCause (char *buf, int sz) {
    snprintf (buf, sz, "-vpi:%s-", path.c_str ());
  }

  std::string path;
  bool to_dut;			// the design receives on this port
  int off;			// global offset of the channel
  Data *dtype;			// structure carried, or NULL
  std::vector<ChanField> f;
  VSig *valid, *ready;

  void clear ();
  void edge (void);

private:
  bool dead;			// cannot be driven
  bool reported;		// said so
  bool posted;			// a send/receive is waiting on the channel
  /* to_dut: words taken from the pins that the design has not received;
     the first one is the posted one */
  std::deque<chan_word> q;
  /* otherwise: v = a word is on the pins; hold = a word received since
     the last edge, for the pins */
  bool v;
  bool have_hold;
  chan_word hold;

  void post (void);
  bool usable (act_channel_state *c);
  void encode (const chan_word &w, expr_multires &m);
  void decode (expr_multires &m, chan_word &w);
};

static inline char _bit0 (VSig *s)
{
  return s->vval[s->width - 1];
}

static void _nba_set (VSig *s, const std::string &bits)
{
  sig_put p;
  p.sig = s;
  p.bits = bits;
  vpi.nba.push_back (p);
}

void VpiChan::clear ()
{
  dead = false;
  posted = false;
  q.clear ();
  v = false;
  have_hold = false;
}

bool VpiChan::usable (act_channel_state *c)
{
  const char *why = NULL;
  if (c->fragmented) {
    why = "it is implemented at the circuit level in the design";
  }
  else if (c->use_flavors) {
    why = "the design uses split (!+/!-) communications on it";
  }
  if (!why) return true;
  if (!reported) {
    fprintf (stderr, "actsim-vpi: channel `%s' cannot be driven through "
	     "valid/ready pins: %s\n", path.c_str (), why);
    reported = true;
  }
  dead = true;
  return false;
}

void VpiChan::encode (const chan_word &w, expr_multires &m)
{
  if (f.empty ()) {
    if (!dtype) m.setSingle (0UL);
    return;
  }
  for (size_t i = 0; i < f.size (); i++) {
    const std::string &bits = w[i];
    int n = (int) bits.size ();
    BigInt b;
    b.setWidth (f[i].width);
    for (int u = 0; u < b.getLen (); u++) {
      unsigned long x = 0;
      for (int k = 0; k < 64; k++) {
	int bit = u * 64 + k;
	if (bit >= n) break;
	if (bits[n - 1 - bit] == '1') {
	  x |= (1UL << k);
	}
      }
      b.setVal (u, x);
    }
    if (dtype) {
      if (f[i].pos < m.nvals) {
	m.v[f[i].pos] = b;
      }
    }
    else {
      m.setSingle (b);
    }
  }
}

void VpiChan::decode (expr_multires &m, chan_word &w)
{
  w.resize (f.size ());
  for (size_t i = 0; i < f.size (); i++) {
    w[i].assign (f[i].width, '0');
    if (f[i].pos >= m.nvals) continue;
    BigInt &b = m.v[f[i].pos];
    int len = b.getLen ();
    int vw = b.getWidth ();
    for (int k = 0; k < f[i].width; k++) {
      unsigned long x = (k / 64 < len && k < vw) ? b.getVal (k / 64) : 0;
      if ((x >> (k % 64)) & 1) {
	w[i][f[i].width - 1 - k] = '1';
      }
    }
  }
}

/* start the next send (to_dut) or a receive, unless one is posted */
void VpiChan::post (void)
{
  if (dead || posted) return;
  act_channel_state *c = glob_sim->getChan (off);
  if (!usable (c)) return;

  if (to_dut) {
    while (!q.empty ()) {
      expr_multires m (dtype);
      encode (q.front (), m);
      if (WAITING_RECEIVER (c)) {
	c->data = m;
	c->w->Notify (c->recv_here - 1, this);
	c->recv_here = 0;
	c->count++;
	q.pop_front ();
	continue;
      }
      if (WAITING_RECV_PROBE (c)) {
	c->probe->Notify (c->recv_here - 1, this);
	c->recv_here = 0;
	c->receiver_probe = 0;
      }
      if (c->send_here != 0) {
	fprintf (stderr, "actsim-vpi: channel `%s' has a sender in the "
		 "design; it cannot also be driven from its pins\n",
		 path.c_str ());
	dead = true;
	return;
      }
      c->data2 = m;
      c->send_here = 1;
      if (!c->w->isWaiting (this)) {
	c->w->AddObject (this);
      }
      posted = true;
      return;
    }
  }
  else {
    if (WAITING_SENDER (c)) {
      decode (c->data2, hold);
      have_hold = true;
      c->w->Notify (c->send_here - 1, this);
      c->send_here = 0;
      return;
    }
    if (WAITING_SEND_PROBE (c)) {
      c->probe->Notify (c->send_here - 1, this);
      c->send_here = 0;
      c->sender_probe = 0;
    }
    if (c->recv_here != 0) {
      fprintf (stderr, "actsim-vpi: channel `%s' has a receiver in the "
	       "design; it cannot also be read from its pins\n",
	       path.c_str ());
      dead = true;
      return;
    }
    c->recv_here = 1;
    if (!c->w->isWaiting (this)) {
      c->w->AddObject (this);
    }
    posted = true;
  }
}

/* the design completed the posted send or receive */
int VpiChan::Step (Event *ev)
{
  if (!posted) return 1;
  act_channel_state *c = glob_sim->getChan (off);
  posted = false;
  if (to_dut) {
    c->count++;
    q.pop_front ();
    post ();
  }
  else {
    decode (c->data, hold);
    have_hold = true;
  }
  return 1;
}

/* a rising clock edge, out of reset; the pins hold their values from
   before the edge */
void VpiChan::edge (void)
{
  if (dead) return;
  if (to_dut) {
    if (_bit0 (valid) == '1' && _bit0 (ready) == '1') {
      chan_word w (f.size ());
      for (size_t i = 0; i < f.size (); i++) {
	w[i] = f[i].sig->vval;
      }
      q.push_back (w);
    }
    post ();
    _nba_set (ready, (int) q.size () < vpi.chan_depth ? "1" : "0");
  }
  else {
    if (v && _bit0 (ready) == '1') {
      v = false;
    }
    if (!v) {
      if (!have_hold && !posted) {
	post ();
      }
      if (have_hold) {
	for (size_t i = 0; i < f.size (); i++) {
	  _nba_set (f[i].sig, hold[i]);
	}
	have_hold = false;
	v = true;
      }
    }
    _nba_set (valid, v ? "1" : "0");
  }
}

static bool _in_reset_level (void)
{
  std::string b;
  if (!vpi.reset_sig) return false;
  _sig_binstr (vpi.reset_sig, b);
  return b[b.size () - 1] == (vpi.reset_level ? '1' : '0');
}

static void _chan_edge (void)
{
  /* while the reset is held the ports stay idle */
  if (_in_reset_level ()) return;
  for (size_t i = 0; i < vpi.chans.size (); i++) {
    vpi.chans[i]->edge ();
  }
}

/* the design was re-initialized: its channels are empty again */
static void _chan_reset (void)
{
  vpi.nba.clear ();
  for (size_t i = 0; i < vpi.chans.size (); i++) {
    VpiChan *ch = vpi.chans[i];
    ch->clear ();
    _virt_set (ch->to_dut ? ch->ready : ch->valid, "0");
  }
}

static VSig *_mk_virt (const std::string &path, const std::string &name,
		       int width, bool vec)
{
  VSig *s = new VSig ();
  s->path = path;
  s->name = name;
  s->virt = true;
  s->vec = vec;
  s->width = width;
  s->vval.assign (width, '0');
  s->left = new VConst (width - 1);
  s->right = new VConst (0);
  vpi.objs[path] = s;
  return s;
}

/* the leaves of a structure, in the order of an expr_multires */
static bool _chan_fields (Data *d, const std::string &prefix, int *pos,
			  std::vector<ChanField> &out)
{
  for (int i = 0; i < d->getNumPorts (); i++) {
    InstType *it = d->getPortType (i);
    std::string nm = prefix + d->getPortName (i);
    if (it->arrayInfo ()) return false;
    if (TypeFactory::isStructure (it)) {
      Data *sub = dynamic_cast<Data *> (it->BaseType ());
      if (!sub || !_chan_fields (sub, nm + "_", pos, out)) return false;
      continue;
    }
    ChanField cf;
    cf.name = nm;
    cf.pos = *pos;
    cf.sig = NULL;
    cf.is_bool = false;
    if (TypeFactory::isBoolType (it)) {
      cf.width = 1;
      cf.is_bool = true;
    }
    else if (TypeFactory::isIntType (it) || TypeFactory::isEnum (it)) {
      cf.width = TypeFactory::bitWidth (it);
    }
    else {
      return false;
    }
    *pos = *pos + 1;
    if (cf.width > 0) {
      /* a field of no bits has no pin */
      out.push_back (cf);
    }
  }
  return true;
}

static void _chan_skip (const std::string &path, const char *why)
{
  printf ("actsim-vpi: channel port `%s' is not shown as pins: %s\n",
	  path.c_str (), why);
}

static bool _chan_add (const std::string &path, InstType *it, bool is_elem)
{
  Type::direction dir = it->getDir ();
  InstType *dt = TypeFactory::getChanDataType (it);
  int off;

  if (dir != Type::IN && dir != Type::OUT) {
    _chan_skip (path, "the port has no direction (? or !)");
    return false;
  }
  if (TypeFactory::getChanAckType (it)) {
    _chan_skip (path, "it is a two-way (exchange) channel");
    return false;
  }
  if (vpi.objs.find (path) != vpi.objs.end ()) {
    _chan_skip (path, "the name is taken");
    return false;
  }

  VpiChan *ch = new VpiChan ();
  ch->path = path;
  ch->to_dut = (dir == Type::IN);
  if (dt && TypeFactory::isStructure (dt)) {
    int pos = 0;
    ch->dtype = dynamic_cast<Data *> (dt->BaseType ());
    if (!ch->dtype || !_chan_fields (ch->dtype, "", &pos, ch->f)) {
      _chan_skip (path, "its structure holds an array or a type other "
		  "than bool, int and enum");
      delete ch;
      return false;
    }
  }
  else if (dt) {
    ChanField cf;
    cf.name = vpi.pin_data;
    cf.pos = 0;
    cf.sig = NULL;
    cf.is_bool = false;
    if (TypeFactory::isBoolType (dt)) {
      cf.width = 1;
      cf.is_bool = true;
    }
    else if (TypeFactory::isIntType (dt) || TypeFactory::isEnum (dt)) {
      cf.width = TypeFactory::bitWidth (dt);
    }
    else {
      _chan_skip (path, "its data type is not bool, int, enum or a structure");
      delete ch;
      return false;
    }
    if (cf.width > 0) {
      ch->f.push_back (cf);
    }
  }
  for (size_t i = 0; i < ch->f.size (); i++) {
    if (ch->f[i].name == vpi.pin_valid || ch->f[i].name == vpi.pin_ready) {
      _chan_skip (path, "a field has the name of the valid or ready pin "
		  "(see vpi_chan_pins)");
      delete ch;
      return false;
    }
  }
  if (!actsim_ext_lookup_chan (path.c_str (), &off)) {
    _chan_skip (path, "nothing in the design uses it");
    delete ch;
    return false;
  }
  ch->off = off;

  VScope *sc = new VScope ();
  sc->path = path;
  sc->name = path;
  sc->is_elem = is_elem;
  sc->chan = ch;
  vpi.objs[path] = sc;

  std::vector<std::string> names;
  for (size_t i = 0; i < ch->f.size (); i++) {
    /* a bool is a scalar; an int is a vector, also when 1 bit wide */
    ch->f[i].sig = _mk_virt (path + "." + ch->f[i].name, ch->f[i].name,
			     ch->f[i].width, !ch->f[i].is_bool);
    names.push_back (ch->f[i].name);
    sc->pins.push_back (ch->f[i].sig);
  }
  ch->valid = _mk_virt (path + "." + vpi.pin_valid, vpi.pin_valid, 1, false);
  ch->ready = _mk_virt (path + "." + vpi.pin_ready, vpi.pin_ready, 1, false);
  names.push_back (vpi.pin_valid);
  names.push_back (vpi.pin_ready);
  sc->pins.push_back (ch->valid);
  sc->pins.push_back (ch->ready);
  if (!is_elem) {
    /* flat names: c_valid, c_ready, ... */
    for (size_t i = 0; i < names.size (); i++) {
      std::string flat = path + "_" + names[i];
      if (vpi.objs.find (flat) == vpi.objs.end ()) {
	vpi.objs[flat] = sc->pins[i];
      }
    }
  }
  vpi.chans.push_back (ch);
  vpi.chan_scopes.push_back (sc);
  return true;
}

static void _chan_setup (void)
{
  Process *p = vpi.top->proc;
  int n = 0;
  for (int i = 0; i < p->getNumPorts (); i++) {
    InstType *it = p->getPortType (i);
    if (!it || !TypeFactory::isChanType (it)) continue;
    std::string base = p->getPortName (i);
    if (it->arrayInfo ()) {
      std::vector<std::string> el;
      _array_elems (it->arrayInfo (), el);
      for (size_t j = 0; j < el.size (); j++) {
	if (_chan_add (base + el[j], it, true)) n++;
      }
    }
    else {
      if (_chan_add (base, it, false)) n++;
    }
  }
  printf ("actsim-vpi: %d channel port%s of `%s' shown as %s/%s pins, "
	  "clock `%s'\n", n, n == 1 ? "" : "s", vpi.top_name.c_str (),
	  vpi.pin_valid.c_str (), vpi.pin_ready.c_str (), vpi.clk_sig->path.c_str ());
  fflush (stdout);
}

/*
 * The 1-bit signal "name" of the top level. With create, a net is made
 * when the design has no such Boolean.
 */
static VSig *_top_bool (const char *name, bool create, const char *cmd)
{
  VObj *o = _find_rel (vpi.top, name);
  if (o) {
    if (o->kind != H_SIG || ((VSig *) o)->is_int || ((VSig *) o)->width != 1) {
      fprintf (stderr, "%s: `%s' is not a Boolean\n", cmd, name);
      return NULL;
    }
    return (VSig *) o;
  }
  if (!create) {
    fprintf (stderr, "%s: `%s' is not a Boolean of the design "
	     "(a signal that nothing reads has no state)\n", cmd, name);
    return NULL;
  }
  for (const char *c = name; *c; c++) {
    if (!(isalnum ((unsigned char) *c) || *c == '_')) {
      fprintf (stderr, "%s: `%s' is not in the design and is not a name "
	       "for a new top-level signal\n", cmd, name);
      return NULL;
    }
  }
  VSig *s = _mk_virt (name, name, 1, false);
  vpi.virt_top.push_back (s);
  printf ("actsim-vpi: the design has no Boolean `%s': created as a "
	  "top-level signal for the VPI application\n", name);
  return s;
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

static void _apply_deferred (void)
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

/*------------------------------------------------------------------------
 *  The VPI functions
 *------------------------------------------------------------------------
 */
extern "C" {

vpiHandle vpi_register_cb (p_cb_data cb_data_p)
{
  VCb *cb;
  if (!cb_data_p || !cb_data_p->cb_rtn) {
    _set_err ("vpi_register_cb: no callback routine");
    return NULL;
  }
  cb = new VCb ();
  cb->d = *cb_data_p;
  if (cb_data_p->time) {
    cb->tm = *cb_data_p->time;
    cb->want_time = (cb->tm.type != vpiSuppressTime);
  }
  else {
    cb->tm.type = vpiSimTime;
    cb->tm.high = 0;
    cb->tm.low = 0;
    cb->tm.real = 0;
  }
  if (cb_data_p->value) {
    cb->val = *cb_data_p->value;
    cb->want_value = (cb->val.format == vpiBinStrVal ||
		      cb->val.format == vpiIntVal ||
		      cb->val.format == vpiScalarVal);
  }
  else {
    cb->val.format = vpiSuppressVal;
  }
  cb->d.time = &cb->tm;
  cb->d.value = &cb->val;

  switch (cb_data_p->reason) {
  case cbStartOfSimulation:
    vpi.cb_start.push_back (cb);
    break;

  case cbEndOfSimulation:
    vpi.cb_end.push_back (cb);
    break;

  case cbReadWriteSynch:
    vpi.cb_rw.push_back (cb);
    break;

  case cbReadOnlySynch:
    vpi.cb_ro.push_back (cb);
    break;

  case cbNextSimTime:
    vpi.cb_next.push_back (cb);
    break;

  case cbAfterDelay:
    {
      unsigned long d;
      if (cb_data_p->time && cb_data_p->time->type == vpiScaledRealTime) {
	d = (unsigned long) (cb_data_p->time->real / glob_sim->getTimescale () + 0.5);
      }
      else if (cb_data_p->time) {
	d = (((unsigned long) cb_data_p->time->high) << 32) | cb_data_p->time->low;
      }
      else {
	d = 0;
      }
      cb->remain = d;
      cb->want_time = true;
      cb->tm.type = vpiSimTime;
      _timer->arm (cb);
    }
    break;

  case cbValueChange:
    {
      VObj *o = O (cb_data_p->obj);
      if (!o || o->kind != H_SIG) {
	_set_err ("vpi_register_cb: cbValueChange needs a net or reg");
	delete cb;
	return NULL;
      }
      VSig *s = (VSig *) o;
      cb->sig = s;
      if (s->cbs.empty ()) {
	_subscribe (s);
	_sig_binstr (s, s->last);
      }
      s->cbs.push_back (cb);
    }
    break;

  default:
    _set_err ("vpi_register_cb: reason %d is not supported", cb_data_p->reason);
    delete cb;
    return NULL;
  }
  return H (cb);
}

PLI_INT32 vpi_remove_cb (vpiHandle cb_obj)
{
  VObj *o = O (cb_obj);
  if (!o || o->kind != H_CB) {
    _set_err ("vpi_remove_cb: not a callback");
    return 0;
  }
  VCb *cb = (VCb *) o;
  cb->state = CB_REMOVED;
  if (cb->sig && !cb->in_call) {
    /* not being dispatched: drop it now */
    VSig *s = cb->sig;
    bool busy = false;
    for (size_t i = 0; i < s->cbs.size (); i++) {
      if (s->cbs[i]->in_call) busy = true;
    }
    if (!busy) {
      _reap_sig (s);
    }
  }
  /* the others are freed when their list or event comes up */
  return 1;
}

void vpi_get_value (vpiHandle expr, p_vpi_value value_p)
{
  static std::string buf;
  VObj *o = O (expr);
  if (!o || !value_p) return;
  if (o->kind == H_CONST) {
    if (value_p->format == vpiObjTypeVal) value_p->format = vpiIntVal;
    if (value_p->format == vpiIntVal) {
      value_p->value.integer = ((VConst *) o)->val;
    }
    else {
      _set_err ("vpi_get_value: format %d on a constant", value_p->format);
    }
    return;
  }
  if (o->kind != H_SIG) {
    _set_err ("vpi_get_value: object has no value");
    return;
  }
  VSig *s = (VSig *) o;
  _sig_binstr (s, buf);
  if (value_p->format == vpiObjTypeVal) {
    value_p->format = vpiBinStrVal;
  }
  switch (value_p->format) {
  case vpiBinStrVal:
    value_p->value.str = (PLI_BYTE8 *) buf.c_str ();
    break;

  case vpiIntVal:
    {
      unsigned int x = 0;
      for (int i = 0; i < s->width && i < 32; i++) {
	if (buf[s->width - 1 - i] == '1') {
	  x |= (1U << i);
	}
      }
      value_p->value.integer = (PLI_INT32) x;
    }
    break;

  case vpiScalarVal:
    {
      char c = buf[s->width - 1];
      value_p->value.scalar = (c == '0' ? vpi0 : (c == '1' ? vpi1 : vpiX));
    }
    break;

  case vpiHexStrVal:
    {
      static std::string hex;
      hex = "";
      int nd = (s->width + 3) / 4;
      for (int d = nd - 1; d >= 0; d--) {
	int v = 0;
	bool x = false;
	for (int i = 3; i >= 0; i--) {
	  int bit = d * 4 + i;
	  char c = (bit < s->width) ? buf[s->width - 1 - bit] : '0';
	  if (c == 'x') x = true;
	  v = (v << 1) | (c == '1' ? 1 : 0);
	}
	hex += x ? 'x' : "0123456789abcdef"[v];
      }
      value_p->value.str = (PLI_BYTE8 *) hex.c_str ();
    }
    break;

  default:
    _set_err ("vpi_get_value: format %d is not supported", value_p->format);
    break;
  }
}

vpiHandle vpi_put_value (vpiHandle object, p_vpi_value value_p,
			 p_vpi_time time_p, PLI_INT32 flags)
{
  VObj *o = O (object);
  std::string bits;
  if (!o || o->kind != H_SIG || !value_p) {
    _set_err ("vpi_put_value: not a net or reg");
    return NULL;
  }
  VSig *s = (VSig *) o;
  if (vpi.in_ro) {
    _set_err ("vpi_put_value: `%s' written in the read-only phase", s->path.c_str ());
    fprintf (stderr, "actsim-vpi: %s\n", _errmsg);
    return NULL;
  }
  int mode = flags & ~vpiReturnEvent;
  if (mode == vpiForceFlag || mode == vpiReleaseFlag) {
    _set_err ("vpi_put_value: force/release is not supported (`%s')", s->path.c_str ());
    fprintf (stderr, "actsim-vpi: %s\n", _errmsg);
    return NULL;
  }
  if (!_value_to_bits (s, value_p, bits)) {
    _set_err ("vpi_put_value: format %d is not supported or the value is malformed",
	      value_p->format);
    fprintf (stderr, "actsim-vpi: %s\n", _errmsg);
    return NULL;
  }
  if (mode == vpiNoDelay) {
    _sig_apply (s, bits);
    return NULL;
  }
  /* every delayed mode is taken as inertial */
  unsigned long d = 0;
  if (time_p) {
    if (time_p->type == vpiScaledRealTime) {
      d = (unsigned long) (time_p->real / glob_sim->getTimescale () + 0.5);
    }
    else {
      d = (((unsigned long) time_p->high) << 32) | time_p->low;
    }
  }
  if (d != 0) {
    static bool warned = false;
    _warn_once (&warned, "a put with a non-zero delay is applied at the end of the current time step");
  }
  sig_put p;
  p.sig = s;
  p.bits = bits;
  vpi.deferred.push_back (p);
  if (!vpi.running) {
    /* nobody will reach the end of a time step: apply now */
    _apply_deferred ();
  }
  return NULL;
}

void vpi_get_time (vpiHandle object, p_vpi_time time_p)
{
  _fill_time (time_p);
}

PLI_INT32 vpi_get (PLI_INT32 property, vpiHandle object)
{
  VObj *o = O (object);
  if (property == vpiTimePrecision || property == vpiTimeUnit) {
    return (PLI_INT32) round (log10 (glob_sim->getTimescale ()));
  }
  if (!o) return vpiUndefined;
  switch (o->kind) {
  case H_SCOPE:
    if (property == vpiType) {
      return ((VScope *) o)->is_elem ? vpiGenScope : vpiModule;
    }
    if (property == vpiTopModule) {
      return (o == vpi.top) ? 1 : 0;
    }
    return vpiUndefined;

  case H_SIG:
    {
      VSig *s = (VSig *) o;
      switch (property) {
      case vpiType:
	return s->is_int ? vpiReg : vpiNet;
      case vpiSize:
	return s->width;
      case vpiVector:
	if (s->virt) return (s->vec || s->width > 1) ? 1 : 0;
	return (s->is_array || (s->is_int && s->width > 1)) ? 1 : 0;
      case vpiScalar:
	if (s->virt) return (s->vec || s->width > 1) ? 0 : 1;
	return (s->is_array || (s->is_int && s->width > 1)) ? 0 : 1;
      case vpiSigned:
	return 0;
      case vpiPacked:
	return 0;
      default:
	return vpiUndefined;
      }
    }

  case H_CONST:
    if (property == vpiType) return vpiConstant;
    if (property == vpiConstType) return vpiDecConst;
    if (property == vpiSize) return 32;
    return vpiUndefined;

  case H_ITER:
    if (property == vpiType) return vpiIterator;
    return vpiUndefined;

  case H_CB:
    if (property == vpiType) return vpiCallback;
    return vpiUndefined;
  }
  return vpiUndefined;
}

/*
 * The standard only keeps the returned string valid until the next
 * call, but applications (cocotb's log calls, for one) pass the result
 * of two calls to one printf. Type names are literals; the others come
 * from a small ring of buffers.
 */
#define VPI_STR_RING 16

PLI_BYTE8 *vpi_get_str (PLI_INT32 property, vpiHandle object)
{
  static std::string ring[VPI_STR_RING];
  static int ring_pos = 0;
  VObj *o = O (object);
  if (!o) return NULL;
  if (property == vpiType) {
    switch (vpi_get (vpiType, object)) {
    case vpiModule: return (PLI_BYTE8 *) "vpiModule";
    case vpiGenScope: return (PLI_BYTE8 *) "vpiGenScope";
    case vpiNet: return (PLI_BYTE8 *) "vpiNet";
    case vpiReg: return (PLI_BYTE8 *) "vpiReg";
    case vpiConstant: return (PLI_BYTE8 *) "vpiConstant";
    case vpiIterator: return (PLI_BYTE8 *) "vpiIterator";
    case vpiCallback: return (PLI_BYTE8 *) "vpiCallback";
    default: return (PLI_BYTE8 *) "vpiUnknown";
    }
  }
  const std::string *path, *name;
  std::string res;
  if (o->kind == H_SCOPE) {
    path = &((VScope *) o)->path;
    name = &((VScope *) o)->name;
  }
  else if (o->kind == H_SIG) {
    path = &((VSig *) o)->path;
    name = &((VSig *) o)->name;
  }
  else {
    return NULL;
  }
  if (property == vpiDefName && o->kind == H_SCOPE) {
    Process *p = ((VScope *) o)->proc;
    const char *nm = p ? p->getName () : "chan";
    const char *lt = strchr (nm, '<');
    res = lt ? std::string (nm, lt - nm) : std::string (nm);
  }
  else if (property == vpiName) {
    res = *name;
  }
  else if (property == vpiFullName) {
    res = path->empty () ? vpi.top_name : vpi.top_name + "." + *path;
  }
  else {
    return NULL;
  }
  ring_pos = (ring_pos + 1) % VPI_STR_RING;
  ring[ring_pos].swap (res);
  return (PLI_BYTE8 *) ring[ring_pos].c_str ();
}

vpiHandle vpi_handle_by_name (PLI_BYTE8 *name, vpiHandle scope)
{
  VObj *sc = O (scope);
  std::string n = name ? name : "";
  if (n.empty () || !vpi.top) return NULL;
  if (!sc) {
    if (n == vpi.top_name) {
      return H (vpi.top);
    }
    if (n.compare (0, vpi.top_name.size () + 1, vpi.top_name + ".") != 0) {
      return NULL;
    }
    n = n.substr (vpi.top_name.size () + 1);
    sc = vpi.top;
  }
  if (sc->kind != H_SCOPE) return NULL;
  VObj *r = _find_rel ((VScope *) sc, n);
  if (r && r->kind == H_SIG) {
    ((VSig *) r)->used = true;
  }
  return H (r);
}

vpiHandle vpi_handle_by_index (vpiHandle object, PLI_INT32 indx)
{
  VObj *o = O (object);
  if (!o || o->kind != H_SIG) return NULL;
  VSig *s = (VSig *) o;
  if (!s->is_array || indx < 0 || indx >= s->width) return NULL;
  /* bit k of a bool vector is its k-th element */
  return H (_find_rel (vpi.top, s->elems[indx]));
}

vpiHandle vpi_handle (PLI_INT32 type, vpiHandle refHandle)
{
  VObj *o = O (refHandle);
  if (!o) return NULL;
  if (o->kind == H_SIG) {
    if (type == vpiLeftRange) return H (((VSig *) o)->left);
    if (type == vpiRightRange) return H (((VSig *) o)->right);
  }
  return NULL;
}

vpiHandle vpi_iterate (PLI_INT32 type, vpiHandle refHandle)
{
  VObj *o = O (refHandle);
  VIter *it;
  if (!vpi.top) return NULL;
  if (!o) {
    if (type != vpiModule) return NULL;
    it = new VIter ();
    it->items.push_back (H (vpi.top));
    return H (it);
  }
  if (o->kind != H_SCOPE) return NULL;
  if (type != vpiInternalScope && type != vpiNet && type != vpiReg) {
    return NULL;
  }
  VScope *sc = (VScope *) o;
  if (sc->chan) {
    /* a channel port: its pins */
    if (type != vpiNet) return NULL;
    it = new VIter ();
    for (size_t i = 0; i < sc->pins.size (); i++) {
      it->items.push_back (H (sc->pins[i]));
    }
    return H (it);
  }
  if (!sc->proc) return NULL;
  it = new VIter ();
  if (sc == vpi.top) {
    if (type == vpiInternalScope) {
      for (size_t i = 0; i < vpi.chan_scopes.size (); i++) {
	it->items.push_back (H (vpi.chan_scopes[i]));
      }
    }
    else if (type == vpiNet) {
      for (size_t i = 0; i < vpi.virt_top.size (); i++) {
	it->items.push_back (H (vpi.virt_top[i]));
      }
    }
  }

  ActInstiter ii (sc->proc->CurScope ());
  for (ii = ii.begin (); ii != ii.end (); ii++) {
    ValueIdx *vx = (*ii);
    InstType *t = vx->t;
    std::vector<std::string> names;
    if (!t) continue;
    Array *a = t->arrayInfo ();
    if (type == vpiInternalScope) {
      if (!TypeFactory::isProcessType (t)) continue;
      if (a) {
	std::vector<std::string> el;
	_array_elems (a, el);
	for (size_t i = 0; i < el.size (); i++) {
	  names.push_back (std::string (vx->getName ()) + el[i]);
	}
      }
      else {
	names.push_back (vx->getName ());
      }
    }
    else if (type == vpiNet) {
      if (!_is_plain_bool (t)) continue;
      if (a && a->nDims () != 1) continue;
      names.push_back (vx->getName ());
    }
    else {
      if (!_is_plain_int (t) || a) continue;
      names.push_back (vx->getName ());
    }
    for (size_t i = 0; i < names.size (); i++) {
      VObj *c = _find_in_scope (sc, names[i]);
      if (c) {
	it->items.push_back (H (c));
      }
    }
  }
  if (it->items.empty ()) {
    delete it;
    return NULL;
  }
  return H (it);
}

vpiHandle vpi_scan (vpiHandle iterator)
{
  VObj *o = O (iterator);
  if (!o || o->kind != H_ITER) return NULL;
  VIter *it = (VIter *) o;
  if (it->pos < it->items.size ()) {
    return it->items[it->pos++];
  }
  /* the iterator is freed when it is exhausted */
  delete it;
  return NULL;
}

PLI_INT32 vpi_free_object (vpiHandle object)
{
  VObj *o = O (object);
  if (o && o->kind == H_ITER) {
    delete o;
  }
  /* scopes, signals and constants live as long as the simulation */
  return 1;
}

PLI_INT32 vpi_release_handle (vpiHandle object)
{
  return vpi_free_object (object);
}

PLI_INT32 vpi_control (PLI_INT32 operation, ...)
{
  if (operation == vpiFinish || operation == vpiStop) {
    vpi.finish = true;
    return 1;
  }
  return 0;
}

PLI_INT32 vpi_get_vlog_info (p_vpi_vlog_info vlog_info_p)
{
  if (!vlog_info_p) return 0;
  int argc;
  char **argv;
  actsim_ext_get_args (&argc, &argv);
  vlog_info_p->argc = argc;
  vlog_info_p->argv = argv;
  vlog_info_p->product = (PLI_BYTE8 *) ACTSIM_VPI_PRODUCT;
  vlog_info_p->version = (PLI_BYTE8 *) ACTSIM_VPI_VERSION;
  return 1;
}

PLI_INT32 vpi_chk_error (p_vpi_error_info error_info_p)
{
  if (!_have_err) return 0;
  _have_err = false;
  if (error_info_p) {
    _err.state = vpiRun;
    _err.level = vpiError;
    _err.message = _errmsg;
    _err.product = (PLI_BYTE8 *) ACTSIM_VPI_PRODUCT;
    _err.code = (PLI_BYTE8 *) "";
    _err.file = (PLI_BYTE8 *) "";
    _err.line = 0;
    *error_info_p = _err;
  }
  return vpiError;
}

PLI_INT32 vpi_printf (const PLI_BYTE8 *format, ...)
{
  va_list ap;
  int r;
  va_start (ap, format);
  r = vprintf (format, ap);
  va_end (ap);
  return r;
}

PLI_INT32 vpi_flush (void)
{
  fflush (stdout);
  return 0;
}

}
