// Headless platform backend (Linux debugging build): frames are only dumped when RTV_DUMP_FRAMES is set.
// Input can be scripted for automated runs through RTV_PRESS (see input_script.c). PSP button masks:
// (SELECT 1, START 8, UP 0x10, RIGHT 0x20, DOWN 0x40, LEFT 0x80, L 0x100, R 0x200, TRI 0x1000, CIRCLE 0x2000, CROSS 0x4000, SQUARE 0x8000).
#include "ge.h"
#include <stdio.h>
#include <stdlib.h>
#ifndef _WIN32
u8* plat_frame_buffer(void) { static u8 pixels[FRAME_BYTES]; return pixels; }
void plat_present(int w,int h) { (void)w; (void)h; }
unsigned rtv_script_buttons(void);
// Extra bits above the PSP button mask hold forward and strafe left in campaign tests.
unsigned plat_buttons(u8* lx, u8* ly) {
  unsigned keys = rtv_script_buttons();
  *lx = (keys & 0x20000) ? 1 : 128;
  *ly = (keys & 0x10000) ? 1 : 128;
  return keys & ~0x30000u;
}
void rtv_script_mouse(int* dx, int* dy);
void plat_look(int* dx, int* dy) { *dx = *dy = 0; rtv_script_mouse(dx, dy); }
void plat_menu(int open) { (void)open; }
int rtv_script_pointer(float* x, float* y);
int plat_pointer(float* x, float* y) { *x = *y = 0; return rtv_script_pointer(x, y); }
#endif
