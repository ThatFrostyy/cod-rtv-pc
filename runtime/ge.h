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
#define MAX_FRAME_W (480*4)
#define MAX_FRAME_H (272*4)
#define FRAME_BYTES (MAX_FRAME_W*MAX_FRAME_H*4)
// Single producer writes RGBA8 here and hands ownership to the window on present.
u8* plat_frame_buffer(void);
void plat_present(int w,int h);
unsigned plat_buttons(u8* lx, u8* ly);                      // current PSP button mask + analog stick
void plat_look(int* dx, int* dy);                                 // mouse / right-stick look counts accumulated since the previous call
// Host keys for actions that share a D-pad direction on the PSP. Reported above the 16-bit button mask.
enum { PAD_USE=0x40000, PAD_SWITCH=0x80000 };
u32 input_buttons(u32 host);                                      // host button mask to the PSP's
void input_menu(int open);                                        // called every frame with whether a menu has the input
void input_pulse(u32 buttons);                                    // press PSP buttons briefly
void plat_menu(int open);                                         // frees the mouse while a menu is open
enum { POINTER_MOVED=1, POINTER_CLICK=2, POINTER_BACK=4, POINTER_DOWN=8 };
int plat_pointer(float* x, float* y);                             // menu pointer, -1..1 with y up, and events since the previous call
void ge_present_frame(void);                                // called at vblank: converts displayed framebuffer and presents
extern unsigned g_present_count;                           // frames presented so far
void ge_begin_list(void);
void ge_finish_render(void);
void ge_set_render_scale(int scale);                       // 1x native through 4x internal GL rendering
int ge_get_render_scale(void);
void ge_mark_dirty_rect(u32 fb,u32 depth,int x0,int y0,int x1,int y1);
void ge_mark_dirty_all(u32 fb,u32 depth);
void ge_take_dirty_tiles(u32 fb,u32 depth,u8* tiles);
int ge_copy_highres_frame(u8* rgba,size_t capacity,int* width,int* height);
