// Post-hook on the game's gameplay pad decoder (f_08a4362c): it fills a float input-state object (a0) with the stick and per-button states.
#include "rtv_hle.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern unsigned g_present_count;
void __real_f_08a4362c(CPU* c);
void __wrap_f_08a4362c(CPU* c) {
  u32 self = c->r[4];
  __real_f_08a4362c(c);
  static int init; static u32 off[8]; static float val[8]; static int n; static unsigned from, to;
  if (!init) { init = 1; const char* e = getenv("RTV_PADSET"); if (e) { char* q; from = (unsigned)strtoul(e, &q, 10); to = (unsigned)strtoul(q + 1, &q, 10); while (*q == ':' && n < 8) { off[n] = (u32)strtoul(q + 1, &q, 16); val[n] = strtof(q + 1, &q); n++; } } }
  if (n && g_present_count >= from && g_present_count < to) for (int i = 0; i < n; i++) memcpy(gptr(self + off[i]), &val[i], 4);
}

void __real_f_08836d44(CPU* c);
void __wrap_f_08836d44(CPU* c) {
  u32 a0 = c->r[4], out = c->r[5];
  __real_f_08836d44(c);
  static int init; static unsigned from, to; if (!init) { init = 1; const char* e = getenv("RTV_LOOKDBG"); if (e) sscanf(e, "%u:%u", &from, &to); }
  { static int ai; static unsigned af, at; static float ay, ap; if (!ai) { ai = 1; const char* e = getenv("RTV_AXIS"); if (e) sscanf(e, "%u:%u:%f:%f", &af, &at, &ay, &ap); }
    if (at && g_present_count >= af && g_present_count < at) { memcpy(gptr(out + 4), &ay, 4); memcpy(gptr(out + 12), &ap, 4); } }
  if (to && g_present_count >= from && g_present_count < to) { float f[6]; memcpy(f, gptr(out), 24); fprintf(stderr, "LOOKDBG p=%u a0=%08x out=%08x [%g %g %g %g %g %g]\n", g_present_count, a0, out, f[0], f[1], f[2], f[3], f[4], f[5]); }
}
