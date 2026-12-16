/*
 * VPI test application for actsim (no cocotb): drives samp.act and prints
 * what it sees, to check the order of callbacks within a time step.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vpi_user.h"

static vpiHandle clk, d, din, q, qd;
static int edges = 0;
static int max_edges = 4;
static int half = 500;

static unsigned long now (void)
{
  s_vpi_time t;
  t.type = vpiSimTime;
  vpi_get_time (NULL, &t);
  return (((unsigned long) t.high) << 32) | t.low;
}

/* VPI strings live in a buffer that the next call overwrites: copy them */
static const char *keep (const char *s)
{
  static char ring[16][512];
  static int pos = 0;
  pos = (pos + 1) % 16;
  snprintf (ring[pos], 512, "%s", s ? s : "(null)");
  return ring[pos];
}

static const char *bin (vpiHandle h)
{
  s_vpi_value v;
  if (!h) return "(no handle)";
  v.format = vpiBinStrVal;
  vpi_get_value (h, &v);
  return keep (v.value.str);
}

static const char *str (int prop, vpiHandle h)
{
  return keep (vpi_get_str (prop, h));
}

static int ival (vpiHandle h)
{
  s_vpi_value v;
  v.format = vpiIntVal;
  vpi_get_value (h, &v);
  return v.value.integer;
}

static void put_int (vpiHandle h, int x, int flags)
{
  s_vpi_value v;
  s_vpi_time t;
  v.format = vpiIntVal;
  v.value.integer = x;
  t.type = vpiSimTime;
  t.high = 0;
  t.low = 0;
  vpi_put_value (h, &v, flags == vpiNoDelay ? NULL : &t, flags);
}

static vpiHandle reg (int reason, PLI_INT32 (*fn)(p_cb_data), vpiHandle obj,
		      unsigned long delay, const char *ud)
{
  s_cb_data cb;
  s_vpi_time t;
  s_vpi_value v;
  memset (&cb, 0, sizeof (cb));
  t.type = (reason == cbValueChange) ? vpiSuppressTime : vpiSimTime;
  t.high = (PLI_UINT32) (delay >> 32);
  t.low = (PLI_UINT32) delay;
  v.format = vpiIntVal;
  cb.reason = reason;
  cb.cb_rtn = fn;
  cb.obj = obj;
  cb.time = &t;
  cb.value = (reason == cbValueChange) ? &v : NULL;
  cb.user_data = (PLI_BYTE8 *) ud;
  return vpi_register_cb (&cb);
}

static PLI_INT32 on_ro (p_cb_data cb)
{
  s_vpi_value v;
  vpiHandle r;
  printf ("[%lu] RO   q=%s qd=%d d=%s din=%d\n", now (), bin (q), ival (qd),
	  bin (d), ival (din));
  /* a write here must be refused */
  v.format = vpiIntVal;
  v.value.integer = 1;
  r = vpi_put_value (d, &v, NULL, vpiNoDelay);
  printf ("[%lu] RO   write refused: %s\n", now (),
	  vpi_chk_error (NULL) ? "yes" : "NO");
  (void) r;
  return 0;
}

static PLI_INT32 on_rw (p_cb_data cb)
{
  printf ("[%lu] RW   (%s) q=%s d=%s\n", now (), (char *) cb->user_data,
	  bin (q), bin (d));
  if (strcmp ((char *) cb->user_data, "first") == 0) {
    /* a ReadWrite callback registered from a ReadWrite callback must run
       in the same time step */
    reg (cbReadWriteSynch, on_rw, NULL, 0, "second");
  }
  return 0;
}

static PLI_INT32 on_q (p_cb_data cb)
{
  printf ("[%lu] q    -> %s (qd=%d)\n", now (), bin (q), ival (qd));
  return 0;
}

static vpiHandle clk_cb;
static int clk_calls = 0;

static PLI_INT32 on_clk (p_cb_data cb)
{
  const char *v = bin (clk);
  clk_calls++;
  if (strcmp (v, "1") != 0) {
    printf ("[%lu] clk  fall\n", now ());
    return 0;
  }
  /* the sampler must not have run yet: q is the value from the last edge */
  printf ("[%lu] clk  rise: q=%s qd=%d (before sampling) d=%s din=%d\n",
	  now (), bin (q), ival (qd), bin (d), ival (din));
  /* new inputs, as a testbench would write them: they land at ReadWrite */
  put_int (d, edges & 1, vpiInertialDelay);
  put_int (din, 0x10 + edges, vpiInertialDelay);
  printf ("[%lu] clk  after inertial put: d=%s din=%d\n", now (), bin (d),
	  ival (din));
  reg (cbReadWriteSynch, on_rw, NULL, 0, "first");
  reg (cbReadOnlySynch, on_ro, NULL, 0, "");
  if (edges == 3) {
    /* removing a recurring callback from inside itself must be safe */
    printf ("[%lu] clk  remove self: %d\n", now (), vpi_remove_cb (clk_cb));
  }
  return 0;
}

static PLI_INT32 on_next (p_cb_data cb)
{
  printf ("[%lu] NEXT\n", now ());
  return 0;
}

static PLI_INT32 on_cancelled (p_cb_data cb)
{
  printf ("[%lu] ERROR: cancelled timer fired\n", now ());
  return 0;
}

static PLI_INT32 on_tick (p_cb_data cb)
{
  static int level = 0;
  level = !level;
  if (level) edges++;
  if (edges > max_edges) {
    printf ("[%lu] finish (clk callbacks: %d)\n", now (), clk_calls);
    vpi_control (vpiFinish, 0);
    return 0;
  }
  put_int (clk, level, vpiNoDelay);
  reg (cbAfterDelay, on_tick, NULL, half, "");
  if (edges == 2 && level) {
    reg (cbNextSimTime, on_next, NULL, 0, "");
  }
  return 0;
}

static PLI_INT32 on_end (p_cb_data cb)
{
  printf ("[%lu] end of simulation\n", now ());
  return 0;
}

static void show (vpiHandle h, int depth)
{
  static const int rel[] = { vpiNet, vpiReg, vpiInternalScope };
  int i, j;
  for (i = 0; i < 3; i++) {
    vpiHandle it = vpi_iterate (rel[i], h);
    vpiHandle c;
    if (!it) continue;
    while ((c = vpi_scan (it))) {
      for (j = 0; j < depth; j++) printf ("  ");
      printf ("%s  %s size=%d vector=%d full=%s\n",
	      str (vpiType, c), str (vpiName, c),
	      vpi_get (vpiSize, c), vpi_get (vpiVector, c),
	      str (vpiFullName, c));
      if (rel[i] == vpiInternalScope) {
	show (c, depth + 1);
      }
    }
  }
}

static PLI_INT32 on_start (p_cb_data cb)
{
  s_vpi_vlog_info info;
  vpiHandle it, top, h;
  s_vpi_value v;
  char buf[256];
  const char *names[] = { "clk", "d", "din", "q", "qd", "nosuch", "s", "s[1].q",
			  "s[2].q", "bus", "bus[2]", "unused", NULL };
  int i;

  vpi_get_vlog_info (&info);
  printf ("product=%s precision=%d\n", info.product,
	  vpi_get (vpiTimePrecision, NULL));

  it = vpi_iterate (vpiModule, NULL);
  top = vpi_scan (it);
  printf ("top: %s (%s) more=%s\n", str (vpiFullName, top),
	  str (vpiType, top), vpi_scan (it) ? "yes" : "no");
  show (top, 1);

  for (i = 0; names[i]; i++) {
    snprintf (buf, 256, "%s.%s", vpi_get_str (vpiFullName, top), names[i]);
    h = vpi_handle_by_name (buf, NULL);
    printf ("lookup %-8s: %s\n", names[i], h ? str (vpiType, h) : "-");
  }

  if (getenv ("VTEST_HIER")) {
    /* bool vector: write through the vector, read the elements */
    snprintf (buf, 256, "%s.bus", vpi_get_str (vpiFullName, top));
    h = vpi_handle_by_name (buf, NULL);
    if (h) {
      vpiHandle l = vpi_handle (vpiLeftRange, h);
      vpiHandle r = vpi_handle (vpiRightRange, h);
      printf ("bus range [%d:%d] value %s\n", ival (l), ival (r), bin (h));
      v.format = vpiBinStrVal;
      v.value.str = (PLI_BYTE8 *) "1010";
      vpi_put_value (h, &v, NULL, vpiNoDelay);
      printf ("bus after put: %s bit1=%s bit0=%s\n", bin (h),
	      bin (vpi_handle_by_index (h, 1)), bin (vpi_handle_by_index (h, 0)));
    }
    vpi_control (vpiFinish, 0);
    return 0;
  }

  snprintf (buf, 256, "%s.clk", vpi_get_str (vpiFullName, top));
  clk = vpi_handle_by_name (buf, NULL);
  d = vpi_handle_by_name ((PLI_BYTE8 *) "d", top);
  din = vpi_handle_by_name ((PLI_BYTE8 *) "din", top);
  q = vpi_handle_by_name ((PLI_BYTE8 *) "q", top);
  qd = vpi_handle_by_name ((PLI_BYTE8 *) "qd", top);
  if (!clk || !d || !din || !q || !qd) {
    printf ("ERROR: missing handles\n");
    vpi_control (vpiFinish, 0);
    return 0;
  }
  printf ("din size=%d vector=%d value=%s\n", vpi_get (vpiSize, din),
	  vpi_get (vpiVector, din), bin (din));

  put_int (clk, 0, vpiNoDelay);
  put_int (d, 1, vpiNoDelay);
  put_int (din, 0x5a, vpiNoDelay);
  printf ("after immediate puts: clk=%s d=%s din=%s\n", bin (clk), bin (d),
	  bin (din));

  clk_cb = reg (cbValueChange, on_clk, clk, 0, "");
  reg (cbValueChange, on_q, q, 0, "");
  reg (cbAfterDelay, on_tick, NULL, half, "");
  /* a timer removed before it fires must stay silent */
  h = reg (cbAfterDelay, on_cancelled, NULL, 3 * half, "");
  printf ("cancel timer: %d\n", vpi_remove_cb (h));
  return 0;
}

static void startup (void)
{
  reg (cbStartOfSimulation, on_start, NULL, 0, "");
  reg (cbEndOfSimulation, on_end, NULL, 0, "");
}

void (*vlog_startup_routines[]) (void) = { startup, 0 };
