/*************************************************************************
 *
 *  VPI provider: the VPI functions (the subset of IEEE 1364/1800 that
 *  a testbench framework such as cocotb uses).
 *
 **************************************************************************
 */
#include <math.h>
#include "vpi_impl.h"

using namespace actvpi;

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
      _timer_arm (cb);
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
