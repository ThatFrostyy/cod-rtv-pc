// Scripted input shared by every platform backend (automated test runs).
// RTV_PRESS="<present>:<hexmask>:<frames>[,...]" holds a PSP button mask for that many presents starting at that present.
#include "ge.h"
#include <stdio.h>
#include <stdlib.h>
unsigned rtv_script_buttons(void) {
  static const char* sc; static int init; if (!init) { sc = getenv("RTV_PRESS"); init = 1; }
  unsigned m = 0;
  for (const char* p = sc; p && *p;) { unsigned f, mask, n; int k; if (sscanf(p, "%u:%x:%u%n", &f, &mask, &n, &k) != 3) break; if (g_present_count >= f && g_present_count < f + n) m |= mask; p += k; if (*p == ',') p++; }
  return m;
}
// RTV_MOUSE="<present>:<dx>:<dy>:<frames>[,...]" feeds that mouse delta (counts) every poll for that many presents (headless look tests).
void rtv_script_mouse(int* dx, int* dy) {
  static const char* sc; static int init; if (!init) { sc = getenv("RTV_MOUSE"); init = 1; }
  for (const char* p = sc; p && *p;) { unsigned f, n; int x, y, k; if (sscanf(p, "%u:%d:%d:%u%n", &f, &x, &y, &n, &k) != 4) break; if (g_present_count >= f && g_present_count < f + n) { *dx += x; *dy += y; } p += k; if (*p == ',') p++; }
}
