/*************************************************************************
 *
 *  Control functions: how code outside the command prompt (the VPI
 *  provider, the plug-in for Verilog simulators) looks up, drives and
 *  resets the variables of a simulation. See ext_ctl.h.
 *
 **************************************************************************
 */
#include <stdio.h>
#include <vector>
#include <act/act.h>
#include <common/hash.h>
#include <common/misc.h>
#include "actsim.h"
#include "ext_ctl.h"

/*------------------------------------------------------------------------
 *  Names
 *------------------------------------------------------------------------
 */
int actsim_ext_lookup (const char *s, int *ptype, int *poffset)
{
  if (!actsim_lookup_quiet (s, ptype, poffset)) {
    return 0;
  }
  return (*ptype == 0 || *ptype == 1) ? 1 : 0;
}

int actsim_ext_lookup_chan (const char *s, int *poffset)
{
  int type;
  if (!actsim_lookup_quiet (s, &type, poffset)) {
    return 0;
  }
  return (type == 2) ? 1 : 0;
}

/*
 * The state of an integer is 1 bit wide until the variable is first
 * assigned, so the width has to come from the type.
 */
int actsim_ext_int_width (const char *s)
{
  int w = -1;
  ActId *id;
  Array *aref = NULL;

  if (!glob_sim) return -1;
  id = ActId::parseId (s);
  if (!id) return -1;
  InstType *it = actsim_top()->CurScope()->FullLookup (id, &aref);
  if (it && TypeFactory::isIntType (it) && !TypeFactory::isParamType (it)
      && !TypeFactory::isChanType (it)) {
    w = TypeFactory::bitWidth (it);
  }
  delete id;
  return w;
}


/*------------------------------------------------------------------------
 *  Values
 *------------------------------------------------------------------------
 */

/*
 * Variables that the environment (the "set" command, a VPI
 * application) has driven. actsim_ext_reset keeps their values.
 */
static struct iHashtable *_ext_driven = NULL;

static void _ext_mark_driven (int type, int offset)
{
  unsigned long key = ((unsigned long)type) | (((unsigned long)offset) << 2);
  if (!_ext_driven) {
    _ext_driven = ihash_new (8);
  }
  if (!ihash_lookup (_ext_driven, key)) {
    ihash_add (_ext_driven, key);
  }
}

void actsim_ext_set_bool (int offset, int val)
{
  _ext_mark_driven (0, offset);
  const ActSim::watchpt_bucket *nm;
  if ((nm = glob_sim->chkWatchPt (0, offset))) {
    int oval = glob_sim->getBool (offset);
    if (oval != val) {
      BigInt tm = SimDES::CurTime();
      printf ("[");
      tm.decPrint (stdout, 20);
      printf ("] <[env]> ");
      printf ("%s := %c\n", nm->s, (val == 2 ? 'X' : ((char)val + '0')));

      BigInt tmpv;
      tmpv = val;

      glob_sim->recordTrace (nm, 0, ACT_CHAN_IDLE, tmpv);
    }
  }
  glob_sim->setBool (offset, val);
  actsim_wake_fanout (0, offset);
}

void actsim_ext_set_int (int offset, BigInt &rd)
{
  _ext_mark_driven (1, offset);
  BigInt *otmp = glob_sim->getInt (offset);
  const ActSim::watchpt_bucket *nm;
  if ((nm = glob_sim->chkWatchPt (1, offset))) {
    if (*otmp != rd) {
      BigInt tm = SimDES::CurTime();
      printf ("[");
      tm.decPrint (stdout, 20);
      printf ("] <[env]> ");
      printf ("%s := ", nm->s);
      rd.decPrint (stdout);
      printf (" (0x");
      rd.hexPrint (stdout);
      printf (")\n");

      glob_sim->recordTrace (nm, 1, ACT_CHAN_IDLE, rd);
    }
  }
  glob_sim->setInt (offset, rd);
  actsim_wake_fanout (1, offset);
}

void actsim_ext_int_to_bits (BigInt &v, int width, std::string &bits)
{
  int len = v.getLen ();
  int vw = v.getWidth ();

  bits.resize (width);
  for (int i = 0; i < width; i++) {
    unsigned long w = (i / 64 < len && i < vw) ? v.getVal (i / 64) : 0;
    bits[width - 1 - i] = ((w >> (i % 64)) & 1) ? '1' : '0';
  }
}

void actsim_ext_bits_to_int (const std::string &bits, int width, BigInt &v)
{
  int n = (int) bits.size ();

  v.setWidth (width);
  for (int u = 0; u < v.getLen (); u++) {
    unsigned long w = 0;
    for (int i = 0; i < 64; i++) {
      int bit = u * 64 + i;
      if (bit >= width) break;
      if (bit < n && bits[n - 1 - bit] == '1') {
	w |= (1UL << i);
      }
    }
    v.setVal (u, w);
  }
}


/*------------------------------------------------------------------------
 *  The event queue
 *------------------------------------------------------------------------
 */
static unsigned long _next_tm;

static bool _next_fn (Event *ev, unsigned long tm)
{
  /* the first entry visited is the root of the heap: the earliest event */
  _next_tm = tm;
  return true;
}

int actsim_ext_next_time (unsigned long *t)
{
  if (!SimDES::matchPendingEvent (_next_fn)) {
    return 0;
  }
  *t = _next_tm;
  return 1;
}


/*------------------------------------------------------------------------
 *  Reset
 *------------------------------------------------------------------------
 */
static std::vector<SimDES *> _ext_keep;

void actsim_ext_keep_events (SimDES *obj)
{
  _ext_keep.push_back (obj);
}

/* an object with no behaviour: an event of it only tells or moves the time */
class ExtTimeMark : public SimDES {
public:
  int Step (Event *ev) { return 1; }
};

struct ext_kept_event {
  SimDES *obj;
  int type;
  void *cause;
  unsigned long at;
};

static ExtTimeMark *_ext_mark = NULL;
static unsigned long _ext_mark_at;
static std::vector<ext_kept_event> _ext_kept;

static bool _ext_note_event (Event *e, unsigned long tm)
{
  if (e->getObj () == _ext_mark) {
    _ext_mark_at = tm;
    return false;
  }
  for (size_t i = 0; i < _ext_keep.size (); i++) {
    if (e->getObj () == _ext_keep[i]) {
      ext_kept_event k;
      k.obj = e->getObj ();
      k.type = e->getType ();
      k.cause = e->getCause ();
      k.at = tm;
      _ext_kept.push_back (k);
      break;
    }
  }
  return false;
}

/*
 * Drop the pending events, except those of the objects to keep. An
 * event that is only cancelled (Event::Remove) stays in the queue until
 * its time comes, naming an object of the simulation that is about to
 * be deleted, and what scans the queue (ActSim::runInit, for one) would
 * read that object. So the queue is emptied. That also sets the time
 * to zero: the time is put back, and then the events to keep, each at
 * its time. Returns 0 if the time cannot be put back.
 */
static int _ext_drop_events (void)
{
  const unsigned long step = 0x40000000UL;
  BigInt now = SimDES::CurTime ();
  for (int i = 1; i < now.getLen (); i++) {
    if (now.getVal (i) != 0) {
      return 0;
    }
  }
  unsigned long t = now.getVal (0);

  if (!_ext_mark) {
    _ext_mark = new ExtTimeMark ();
  }
  /* an event at the current time tells what the queue calls now */
  new Event (_ext_mark, 0, 0);
  _ext_kept.clear ();
  SimDES::matchPendingEvent (_ext_note_event);

  SimDES::Init ();
  while (t > 0) {
    unsigned long d = (t > step) ? step : t;
    new Event (_ext_mark, 0, (int) d);
    SimDES::Advance (1);
    t -= d;
  }
  for (size_t i = 0; i < _ext_kept.size (); i++) {
    new Event (_ext_kept[i].obj, _ext_kept[i].type,
	       (int) (_ext_kept[i].at - _ext_mark_at), _ext_kept[i].cause);
  }
  _ext_kept.clear ();
  return 1;
}

/*
 * The simulation is built again as at start-up. What is kept:
 *   - the current time, and the pending events of the objects named
 *     with actsim_ext_keep_events;
 *   - the values of the variables driven by the environment;
 *   - watch/trace/break points, open trace files and the options set
 *     by commands (random delays, seed, warnings, filter).
 * Pending events of the design are dropped. Returns 0, with nothing
 * done, if that cannot be.
 */
int actsim_ext_reset (void)
{
  struct driven_val {
    int type, off, bval;
    BigInt ival;
  };
  driven_val *vals = NULL;
  int nvals = 0;

  if (!_ext_drop_events ()) {
    fprintf (stderr, "actsim: the design cannot be initialized again: the "
	     "time is past 2^64 units\n");
    return 0;
  }

  if (_ext_driven && _ext_driven->n > 0) {
    ihash_iter_t it;
    ihash_bucket_t *b;
    vals = new driven_val[_ext_driven->n];
    ihash_iter_init (_ext_driven, &it);
    while ((b = ihash_iter_next (_ext_driven, &it))) {
      vals[nvals].type = b->key & 0x3;
      vals[nvals].off = b->key >> 2;
      if (vals[nvals].type == 0) {
	vals[nvals].bval = glob_sim->getBool (vals[nvals].off);
      }
      else {
	vals[nvals].ival = *(glob_sim->getInt (vals[nvals].off));
      }
      nvals++;
    }
  }

  ActSimCore::Settings keep;
  glob_sim->moveSettingsTo (&keep);
  delete glob_sim;
  /* the model substitutions were reported when the design was first built */
  int subst = Act::lang_subst;
  Act::lang_subst = 0;
  glob_sim = new ActSim (actsim_top (), actsim_read_sdf ());
  Act::lang_subst = subst;
  /*
   * The design is initialized as it is at start-up, which comes before
   * any command: with its own delays. The reset phase only waits a
   * fixed time for the circuits to settle (sim.reset_rounds), and
   * random delays can be far longer than that.
   */
  unsigned int rnd = keep.sim_rand;
  keep.sim_rand = 0;
  glob_sim->takeSettings (&keep);
  glob_sim->runInit ();
  if (rnd == 1) {
    glob_sim->setRandom (keep.sim_rand_when != 0);
  }
  else if (rnd == 2) {
    glob_sim->setRandom (keep.rand_min, keep.rand_max, keep.sim_rand_when != 0);
  }
  ActExclConstraint::_sc = glob_sim;

  for (int i=0; i < nvals; i++) {
    if (vals[i].type == 0) {
      if (vals[i].bval != 2) {
	glob_sim->setBool (vals[i].off, vals[i].bval);
	actsim_wake_fanout (0, vals[i].off);
      }
    }
    else {
      glob_sim->setInt (vals[i].off, vals[i].ival);
      actsim_wake_fanout (1, vals[i].off);
    }
  }
  if (vals) {
    delete [] vals;
  }
  return 1;
}


/*------------------------------------------------------------------------
 *  The command line
 *------------------------------------------------------------------------
 */
static int _ext_argc = 0;
static char **_ext_argv = NULL;

void actsim_ext_set_args (int argc, char **argv)
{
  _ext_argc = argc;
  MALLOC (_ext_argv, char *, argc + 1);
  for (int i = 0; i < argc; i++) {
    _ext_argv[i] = Strdup (argv[i]);
  }
  _ext_argv[argc] = NULL;
}

void actsim_ext_get_args (int *argc, char ***argv)
{
  *argc = _ext_argc;
  *argv = _ext_argv;
}
