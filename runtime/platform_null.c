// Headless platform backend (Linux debugging build): frames are only dumped when RTV_DUMP_FRAMES is set.
// Input can be scripted for automated runs through RTV_PRESS (see input_script.c). PSP button masks:
// (SELECT 1, START 8, UP 0x10, RIGHT 0x20, DOWN 0x40, LEFT 0x80, L 0x100, R 0x200, TRI 0x1000, CIRCLE 0x2000, CROSS 0x4000, SQUARE 0x8000).
#include "ge.h"
#include <stdio.h>
#include <stdlib.h>
#ifndef _WIN32
void plat_present(const u8* rgba, int w, int h) { (void)rgba; (void)w; (void)h; }
unsigned rtv_script_buttons(void);
// The first bit above the PSP button mask holds forward for campaign tests.
unsigned plat_buttons(u8* lx, u8* ly) {
  unsigned keys = rtv_script_buttons();
  *lx = 128;
  *ly = (keys & 0x10000) ? 1 : 128;
  return keys & 0xffff;
}
void rtv_script_mouse(int* dx, int* dy);
void plat_look(int* dx, int* dy) { *dx = *dy = 0; rtv_script_mouse(dx, dy); }
#endif
