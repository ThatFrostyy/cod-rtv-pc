#pragma once
#include "rtv_hle.h"
// PSP GE command-list interpreter state. reg[] holds the last argument (low 24 bits) written per command byte.
typedef struct {
  u32 reg[256];
  u32 pc;
  u32 call_stack[2]; int call_sp; int has_sig, has_fin;
  u32 stack_base;              // BASE register snapshot used by ADDR commands
} GeState;
extern GeState g_ge;
// renderer entry points (ge_soft.c)
void ge_cmd(GeState* s, u32 cmd, u32 arg);                  // state-changing commands (not control flow / PRIM)
void ge_prim(GeState* s, u32 arg);                          // PRIM
void ge_bezier_spline(GeState* s, u32 cmd, u32 arg);        // BEZIER / SPLINE
void ge_transfer(GeState* s);                               // TRXKICK
// platform presentation (platform_*.c)
void plat_present(const u8* rgba, int w, int h);            // 480x272 RGBA8 frame
unsigned plat_buttons(u8* lx, u8* ly);                      // current PSP button mask + analog stick
void plat_look(int* dx, int* dy);                                 // mouse / right-stick look counts accumulated since the previous call
void ge_present_frame(void);                                // called at vblank: converts displayed framebuffer and presents
extern unsigned g_present_count;                           // frames presented so far
void ge_finish_render(void);
