// Display + GE list scheduling. Lists run synchronously through the interpreter in ge.c at enqueue/continue time;
// signal/finish callbacks are queued and delivered at the next sync point or HLE boundary (as the PSP raises them from an interrupt).
#include "rtv_hle.h"
#include "ge.h"
#define H(n) static void h_##n(CPU* c)
#define R(n) {#n, h_##n}
static u64 g_t0;
u64 vblank_count(void) { if (!g_t0) g_t0 = now_us(); return (now_us() - g_t0) / 16667ull; }
u64 vblank_time_us(u64 count) { return g_t0 + count * 16667ull; }
u32 g_disp_fb, g_disp_fbw, g_disp_fbfmt;
H(sceDisplaySetMode) { RET(0); }
H(sceDisplaySetFrameBuf) { g_disp_fb = A0 ? ((A0 >= 0x08000000u || (A0 & 0xff000000u) == 0x04000000u) ? A0 : (0x04000000u | (A0 & 0x1fffffu))) : 0; g_disp_fbw = A1; g_disp_fbfmt = A2; RET(0); }
// If rendering already consumed a refresh interval, waiting for yet
// another boundary turns a 17 ms frame into a 33 ms frame.
static void present(int cb) {
  static u64 previous;
  if (previous && now_us()-previous>=16667) gs_yield();
  else wait_vblank(cb);
  previous=now_us();
  ge_present_frame();
}
H(sceDisplayWaitVblankStart) { present(0); RET(0); }
H(sceDisplayWaitVblankStartCB) { present(1); RET(0); }
H(sceDisplayGetFramePerSec) { c->f[0] = fb(59.940060f); RET(0); }

#define MAXCB 16
static struct { u32 sig_fn, sig_arg, fin_fn, fin_arg; int used; } g_cb[MAXCB];
#define MAXQ 64
typedef struct { u32 list, stall, cbid, arg, id; int sync_pending; int state; /*0 free 1 queued/paused 2 done*/ GeState st; } GeList;
static GeList g_lists[MAXQ]; static u32 g_next_id = 1;
typedef struct { u32 fn, a0, a1; } Pend;
static Pend g_pend[64]; static int g_pend_n;
static void push_cb(u32 fn, u32 a0, u32 a1) { if (g_trace) rtv_log("GE cb push fn=%08x flag=%u\n", fn, LD8(0x08b0f0fc)); if (fn && g_pend_n < 64) g_pend[g_pend_n++] = (Pend){fn, a0, a1}; }
void ge_deliver(CPU* c) {
  while (g_pend_n) { Pend p = g_pend[0]; memmove(g_pend, g_pend + 1, (size_t)--g_pend_n * sizeof(Pend));
    if (g_trace) rtv_log("GE cb deliver fn=%08x a0=%x flag=%u\n", p.fn, p.a0, LD8(0x08b0f0fc));
    CPU save = *c; c->r[29] -= 1024; guest_call(c, p.fn, p.a0, p.a1, 0, 0); *c = save; }
}

GeState g_ge;
static void ge_exec_list(GeList* l);
H(sceGeSetCallback) {
  if (g_trace) rtv_log("GeSetCallback sig=%08x/%08x fin=%08x/%08x\n", LD32(A0), LD32(A0+4), LD32(A0+8), LD32(A0+12));
  for (int i = 0; i < MAXCB; i++) if (!g_cb[i].used) { g_cb[i].used = 1; g_cb[i].sig_fn = LD32(A0); g_cb[i].sig_arg = LD32(A0 + 4); g_cb[i].fin_fn = LD32(A0 + 8); g_cb[i].fin_arg = LD32(A0 + 12); RET(i + 1); return; }
  RET(0x80000022u);
}
H(sceGeListEnQueue) {
  for (int i = 0; i < MAXQ; i++) if (g_lists[i].state == 0 || g_lists[i].state == 2) {
    GeList* l = &g_lists[i]; memset(l, 0, sizeof *l);
    l->list = A0; l->stall = A1; l->cbid = A2; l->arg = A3; l->state = 1; l->st.pc = A0;
    u32 id = g_next_id++; if (id > 0x7fffff) id = g_next_id = 1; l->id = id;
    ge_exec_list(l); RET(id); return; }
  RET(0x80000022u);
}
H(sceGeContinue) { for (int i = 0; i < MAXQ; i++) if (g_lists[i].state == 1) ge_exec_list(&g_lists[i]); RET(0); }
H(sceGeDrawSync) { ge_deliver(c); RET(0); }
H(sceGeEdramGetAddr) { RET(0x04000000u); } H(sceGeEdramSetAddrTranslation) { RET(0x200000u); }

// ---- interpreter ----
static u32 reladdr(GeState* s, u32 arg) { return ((s->reg[0x10] & 0xff0000u) << 8 | (arg & 0xfffffcu)); }
static void ge_exec_inner(GeList* l, GeState* s);
static void ge_exec_list(GeList* l) {   // registers are global GE state; pc/call stack/signal flags are per list
  GeState* g = &g_ge; GeState* ls = &l->st;
  g->pc = ls->pc; g->call_sp = ls->call_sp; memcpy(g->call_stack, ls->call_stack, sizeof g->call_stack); g->has_sig = ls->has_sig; g->has_fin = ls->has_fin;
  ge_begin_list();
  ge_exec_inner(l, g);
  ge_finish_render();
  ls->pc = g->pc; ls->call_sp = g->call_sp; memcpy(ls->call_stack, g->call_stack, sizeof g->call_stack); ls->has_sig = g->has_sig; ls->has_fin = g->has_fin;
}
static void ge_exec_inner(GeList* l, GeState* s) {
  u32 listid = l->id, budget = 4u << 20;
  int cbi = (int)l->cbid - 1; if (cbi < 0 || cbi >= MAXCB || !g_cb[cbi].used) cbi = -1;
  while (budget--) {
    if (l->stall && (s->pc & 0x3fffffff) >= (l->stall & 0x3fffffff) && (l->stall & 0x3fffffff)) return;   // paused at stall
    u32 w = LD32(s->pc); s->pc += 4; u32 cmd = w >> 24, arg = w & 0xffffff;
    { static int lg = -1; if (lg < 0) lg = getenv("RTV_LISTDUMP") ? atoi(getenv("RTV_LISTDUMP")) : 0; if (lg && g_present_count >= (unsigned)lg && g_present_count < (unsigned)lg + 8 && (cmd == 4 || cmd == 0x0c || cmd == 0x9c)) rtv_log("LD p=%u %08x %08x\n", g_present_count, s->pc - 4, w); }
    switch (cmd) {
      case 0x08: s->pc = reladdr(s, arg); continue;                                  // JUMP
      case 0x0a: if (s->call_sp < 2) s->call_stack[s->call_sp++] = s->pc; s->pc = reladdr(s, arg); continue;   // CALL
      case 0x0b: if (s->call_sp) s->pc = s->call_stack[--s->call_sp]; continue;      // RET
      case 0x0e: s->reg[0x0e] = arg; s->has_sig = 1; continue;                                       // SIGNAL (acted on at END)
      case 0x0f: s->reg[0x0f] = arg; s->has_fin = 1; continue;                                       // FINISH (acted on at END)
      case 0x0c: {                                                                   // END
        u32 sg = s->reg[0x0e], hassig = s->has_sig, fin = s->has_fin, beh = (sg >> 16) & 0xff, val = sg & 0xffff;
        // SIGNAL SYNC consumes the next FINISH/END as a barrier, even across a stall.
        if (fin && l->sync_pending) {
          l->sync_pending = 0;
          s->has_fin = s->has_sig = 0;
          continue;
        }
        if (fin) { s->has_fin = 0; s->has_sig = 0; l->state = 2; if (cbi >= 0) push_cb(g_cb[cbi].fin_fn, listid, g_cb[cbi].fin_arg); return; }
        if (hassig) { s->has_sig = 0;
          if (beh == 0x08) l->sync_pending = 1;
          else if (cbi >= 0 && beh <= 3) push_cb(g_cb[cbi].sig_fn, val, g_cb[cbi].sig_arg);
          else if (beh == 0x10) s->pc = (((val << 16) | (arg & 0xffff)) & ~3u);
          else if (beh == 0x11) { if (s->call_sp < 2) s->call_stack[s->call_sp++] = s->pc; s->pc = (((val << 16) | (arg & 0xffff)) & ~3u); }
          else if (beh == 0x12) { if (s->call_sp) s->pc = s->call_stack[--s->call_sp]; }
          continue; }
        l->state = 2; return; }
      case 0x04: s->reg[0x04] = arg; ge_prim(s, arg); continue;                          // PRIM
      case 0x05: case 0x06: ge_bezier_spline(s, cmd, arg); continue;                    // BEZIER / SPLINE
      case 0xea: s->reg[0xea] = arg; ge_transfer(s); continue;                                              // TRXKICK
      case 0x10: s->reg[0x10] = arg; continue;                                       // BASE
      default: { static unsigned h[256]; static int dumped; if (g_present_count > 3500) { h[cmd]++; if (!dumped && g_present_count > 3600 && getenv("RTV_GEHIST")) { dumped = 1; for (int i = 0; i < 256; i++) if (h[i]) rtv_log("GEHIST %02x %u\n", i, h[i]); } } }
        s->reg[cmd] = arg; ge_cmd(s, cmd, arg); continue;
    }
  }
  l->state = 2;   // runaway list guard
}

static const HleReg regs[] = { R(sceDisplaySetMode),R(sceDisplaySetFrameBuf),R(sceDisplayWaitVblankStart),R(sceDisplayWaitVblankStartCB),
  R(sceDisplayGetFramePerSec),R(sceGeListEnQueue),R(sceGeDrawSync),R(sceGeContinue),R(sceGeSetCallback),R(sceGeEdramGetAddr),R(sceGeEdramSetAddrTranslation) };
void hle_gfx_register(void) { hle_add(regs, sizeof regs / sizeof *regs); }
