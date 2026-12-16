/*************************************************************************
 *
 *  VPI provider: the design as VPI objects, and their values.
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
 **************************************************************************
 */
#include <ctype.h>
#include "vpi_impl.h"

namespace actvpi {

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
void _array_elems (Array *a, std::vector<std::string> &out)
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

bool _is_plain_bool (InstType *it)
{
  return TypeFactory::isBoolType (it) && !TypeFactory::isParamType (it)
    && !TypeFactory::isChanType (it);
}

bool _is_plain_int (InstType *it)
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
VObj *_find_in_scope (VScope *sc, const std::string &comp)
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

VObj *_find_rel (VScope *sc, const std::string &rel)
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

void _mk_top (void)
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
 *  Nets that exist only here: the pins of a channel port, and a clock
 *  or reset that the design does not have
 *------------------------------------------------------------------------
 */
VSig *_mk_virt (const std::string &path, const std::string &name,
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

/*
 * The 1-bit signal "name" of the top level. With create, a net is made
 * when the design has no such Boolean.
 */
VSig *_top_bool (const char *name, bool create, const char *cmd)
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

/*------------------------------------------------------------------------
 *  Values
 *------------------------------------------------------------------------
 */
void _sig_binstr (VSig *s, std::string &out)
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
void _virt_set (VSig *s, const std::string &bits)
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
void _sig_apply (VSig *s, const std::string &bits)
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
bool _value_to_bits (VSig *s, p_vpi_value v, std::string &bits)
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

} /* namespace actvpi */
