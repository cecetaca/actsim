/*************************************************************************
 *
 *  VPI provider: channel ports as valid/ready pins.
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
#include <deque>
#include "vpi_impl.h"

namespace actvpi {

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

void _chan_edge (void)
{
  /* while the reset is held the ports stay idle */
  if (_in_reset_level ()) return;
  for (size_t i = 0; i < vpi.chans.size (); i++) {
    vpi.chans[i]->edge ();
  }
}

/* the design was re-initialized: its channels are empty again */
void _chan_reset (void)
{
  vpi.nba.clear ();
  for (size_t i = 0; i < vpi.chans.size (); i++) {
    VpiChan *ch = vpi.chans[i];
    ch->clear ();
    _virt_set (ch->to_dut ? ch->ready : ch->valid, "0");
  }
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

void _chan_setup (void)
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

} /* namespace actvpi */
