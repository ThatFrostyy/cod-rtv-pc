// Allegrex interpreter for guest code that does not exist in the static image (the game emits blitter routines at runtime).
// Calls into lifted functions go through call_ind; VFPU instructions go through vfpu_exec.
#include <stdlib.h>
#include <stdio.h>
#include "rtv_rt.h"
#include <stdio.h>

#define RS(w) (((w) >> 21) & 31)
#define RT(w) (((w) >> 16) & 31)
#define RD(w) (((w) >> 11) & 31)
#define SA(w) (((w) >> 6) & 31)
#define IMM(w) ((s32)(s16)(w))
#define FT(w) RT(w)
#define FS(w) RD(w)
#define FD(w) SA(w)
#define FCC (1u << 23)

static inline u32 lwl(CPU* c, u32 a, u32 old) { u32 sh = (a & 3) * 8, w = LD32(a & ~3u); (void)c; return sh == 24 ? w : (old & (0x00ffffffu >> sh)) | (w << (24 - sh)); }
static inline u32 lwr(CPU* c, u32 a, u32 old) { u32 sh = (a & 3) * 8, w = LD32(a & ~3u); (void)c; return sh == 0 ? w : (old & (0xffffffffu << (32 - sh))) | (w >> sh); }
static void swl(u32 a, u32 v) { u32 sh = (a & 3) * 8, p = a & ~3u, w = LD32(p); w = sh == 24 ? v : (w & (0xffffffffu << (sh + 8))) | (v >> (24 - sh)); ST32(p, w); }
static void swr(u32 a, u32 v) { u32 sh = (a & 3) * 8, p = a & ~3u, w = LD32(p); w = sh == 0 ? v : (w & (0xffffffffu >> (32 - sh))) | (v << sh); ST32(p, w); }

static int fpu_cmp(u32 fn, float a, float b) {
  int un = (a != a) || (b != b), lt = !un && a < b, eq = !un && a == b;
  switch (fn & 7) { case 0: return 0; case 1: return un; case 2: return eq; case 3: return un || eq; case 4: return lt; case 5: return un || lt; case 6: return lt || eq; default: return un || lt || eq; }
}
static void exec_cop1(CPU* c, u32 w) {
  u32 fmt = RS(w), fn = w & 63;
  switch (fmt) {
    case 0: c->r[RT(w)] = c->f[FS(w)]; return;                          // mfc1
    case 2: c->r[RT(w)] = FS(w) == 31 ? c->fcsr : 0; return;            // cfc1
    case 4: c->f[FS(w)] = c->r[RT(w)]; return;                          // mtc1
    case 6: if (FS(w) == 31) c->fcsr = c->r[RT(w)]; return;             // ctc1
    case 20:                                                             // W
      if (fn == 32) c->f[FD(w)] = fb((float)(s32)c->f[FS(w)]);          // cvt.s.w
      return;
    case 16: {                                                           // S
      float a = bf(c->f[FS(w)]), b = bf(c->f[FT(w)]);
      switch (fn) {
        case 0: c->f[FD(w)] = fb(a + b); return;  case 1: c->f[FD(w)] = fb(a - b); return;
        case 2: c->f[FD(w)] = fb(a * b); return;  case 3: c->f[FD(w)] = fb(a / b); return;
        case 4: c->f[FD(w)] = fb(sqrtf(a)); return; case 5: c->f[FD(w)] = fb(fabsf(a)); return;
        case 6: c->f[FD(w)] = c->f[FS(w)]; return; case 7: c->f[FD(w)] = c->f[FS(w)] ^ 0x80000000u; return;
        case 12: c->f[FD(w)] = F2I_TRUNC(rintf(a)); return; case 13: c->f[FD(w)] = F2I_TRUNC(truncf(a)); return;
        case 14: c->f[FD(w)] = F2I_TRUNC(ceilf(a)); return;  case 15: c->f[FD(w)] = F2I_TRUNC(floorf(a)); return;
        case 36: c->f[FD(w)] = F2I_TRUNC(rintf(a)); return;           // cvt.w.s (round-to-nearest default mode)
        default:
          if (fn >= 48) { if (fpu_cmp(fn, a, b)) c->fcsr |= FCC; else c->fcsr &= ~FCC; return; }
          fprintf(stderr, "interp: unimplemented cop1.s fn %u\n", fn); return;
      }
    }
    default: fprintf(stderr, "interp: unimplemented cop1 fmt %u (%08x)\n", fmt, w); return;
  }
}

// One non-branching instruction.
static void exec_simple(CPU* c, u32 w, u32 pc) {
  u32 op = w >> 26, rs = RS(w), rt = RT(w), rd = RD(w), sa = SA(w), fn = w & 63; u32* r = c->r;
  switch (op) {
    case 0x00:
      switch (fn) {
        case 0x00: r[rd] = r[rt] << sa; break;
        case 0x02: r[rd] = rs == 1 ? (r[rt] >> sa) | (r[rt] << (32 - sa)) : r[rt] >> sa; break;             // srl / rotr
        case 0x03: r[rd] = (u32)((s32)r[rt] >> sa); break;
        case 0x04: r[rd] = r[rt] << (r[rs] & 31); break;
        case 0x06: { u32 s = r[rs] & 31; r[rd] = sa == 1 ? (r[rt] >> s) | (r[rt] << ((32 - s) & 31)) : r[rt] >> s; break; }   // srlv / rotrv
        case 0x07: r[rd] = (u32)((s32)r[rt] >> (r[rs] & 31)); break;
        case 0x0a: if (!r[rt]) r[rd] = r[rs]; break;
        case 0x0b: if (r[rt]) r[rd] = r[rs]; break;
        case 0x0c: case 0x0d: case 0x0f: break;                                                              // syscall / break / sync
        case 0x10: r[rd] = c->hi; break;  case 0x11: c->hi = r[rs]; break;
        case 0x12: r[rd] = c->lo; break;  case 0x13: c->lo = r[rs]; break;
        case 0x16: r[rd] = CLZ32(r[rs]); break;  case 0x17: r[rd] = CLZ32(~r[rs]); break;
        case 0x18: { s64 p = (s64)(s32)r[rs] * (s64)(s32)r[rt]; c->lo = (u32)p; c->hi = (u32)((u64)p >> 32); break; }
        case 0x19: { u64 p = (u64)r[rs] * (u64)r[rt]; c->lo = (u32)p; c->hi = (u32)(p >> 32); break; }
        case 0x1a: c->lo = SDIV32(r[rs], r[rt]); c->hi = SREM32(r[rs], r[rt]); break;
        case 0x1b: c->lo = UDIV32(r[rs], r[rt]); c->hi = UREM32(r[rs], r[rt]); break;
        case 0x1c: { s64 a = ((s64)c->hi << 32 | c->lo) + (s64)(s32)r[rs] * (s64)(s32)r[rt]; c->lo = (u32)a; c->hi = (u32)((u64)a >> 32); break; }
        case 0x1d: { u64 a = ((u64)c->hi << 32 | c->lo) + (u64)r[rs] * (u64)r[rt]; c->lo = (u32)a; c->hi = (u32)(a >> 32); break; }
        case 0x2e: { s64 a = ((s64)c->hi << 32 | c->lo) - (s64)(s32)r[rs] * (s64)(s32)r[rt]; c->lo = (u32)a; c->hi = (u32)((u64)a >> 32); break; }
        case 0x2f: { u64 a = ((u64)c->hi << 32 | c->lo) - (u64)r[rs] * (u64)r[rt]; c->lo = (u32)a; c->hi = (u32)(a >> 32); break; }
        case 0x20: case 0x21: r[rd] = r[rs] + r[rt]; break;
        case 0x22: case 0x23: r[rd] = r[rs] - r[rt]; break;
        case 0x24: r[rd] = r[rs] & r[rt]; break;  case 0x25: r[rd] = r[rs] | r[rt]; break;
        case 0x26: r[rd] = r[rs] ^ r[rt]; break;  case 0x27: r[rd] = ~(r[rs] | r[rt]); break;
        case 0x2a: r[rd] = (s32)r[rs] < (s32)r[rt]; break;  case 0x2b: r[rd] = r[rs] < r[rt]; break;
        case 0x2c: r[rd] = (s32)r[rs] > (s32)r[rt] ? r[rs] : r[rt]; break;   // max
        case 0x2d: r[rd] = (s32)r[rs] < (s32)r[rt] ? r[rs] : r[rt]; break;   // min
        default: fprintf(stderr, "interp: unimplemented special %02x at %08x\n", fn, pc); break;
      }
      break;
    case 0x08: case 0x09: r[rt] = r[rs] + (u32)IMM(w); break;
    case 0x0a: r[rt] = (s32)r[rs] < IMM(w); break;
    case 0x0b: r[rt] = r[rs] < (u32)IMM(w); break;
    case 0x0c: r[rt] = r[rs] & (w & 0xffff); break;
    case 0x0d: r[rt] = r[rs] | (w & 0xffff); break;
    case 0x0e: r[rt] = r[rs] ^ (w & 0xffff); break;
    case 0x0f: r[rt] = (w & 0xffff) << 16; break;
    case 0x11: exec_cop1(c, w); break;
    case 0x10: break;                                                                                     // cop0
    case 0x1f:                                                                                            // special3
      if (fn == 0) { u32 size = rd + 1; r[rt] = (r[rs] >> sa) & (size >= 32 ? 0xffffffffu : ((1u << size) - 1)); }          // ext
      else if (fn == 4) { u32 msb = rd, lsb = sa, size = msb - lsb + 1, m = (size >= 32 ? 0xffffffffu : ((1u << size) - 1)) << lsb; r[rt] = (r[rt] & ~m) | ((r[rs] << lsb) & m); }   // ins
      else if (fn == 0x20) {
        switch (sa) { case 0x10: r[rd] = (u32)(s32)(s8)r[rt]; break; case 0x18: r[rd] = (u32)(s32)(s16)r[rt]; break;
          case 2: r[rd] = ((r[rt] & 0x00ff00ffu) << 8) | ((r[rt] >> 8) & 0x00ff00ffu); break; case 3: r[rd] = __builtin_bswap32(r[rt]); break;
          case 0x14: { u32 v = r[rt], o = 0; for (int i = 0; i < 32; i++) o |= ((v >> i) & 1) << (31 - i); r[rd] = o; break; }
          default: fprintf(stderr, "interp: unimplemented bshfl %02x at %08x\n", sa, pc); }
      } else fprintf(stderr, "interp: unimplemented special3 %02x at %08x\n", fn, pc);
      break;
    case 0x20: r[rt] = (u32)(s32)(s8)LD8(r[rs] + (u32)IMM(w)); break;
    case 0x21: r[rt] = (u32)(s32)(s16)LD16(r[rs] + (u32)IMM(w)); break;
    case 0x22: r[rt] = lwl(c, r[rs] + (u32)IMM(w), r[rt]); break;
    case 0x23: case 0x30: r[rt] = LD32(r[rs] + (u32)IMM(w)); break;
    case 0x24: r[rt] = LD8(r[rs] + (u32)IMM(w)); break;
    case 0x25: r[rt] = LD16(r[rs] + (u32)IMM(w)); break;
    case 0x26: r[rt] = lwr(c, r[rs] + (u32)IMM(w), r[rt]); break;
    case 0x28: ST8(r[rs] + (u32)IMM(w), r[rt]); break;
    case 0x29: ST16(r[rs] + (u32)IMM(w), r[rt]); break;
    case 0x2a: swl(r[rs] + (u32)IMM(w), r[rt]); break;
    case 0x2b: ST32(r[rs] + (u32)IMM(w), r[rt]); break;
    case 0x2e: swr(r[rs] + (u32)IMM(w), r[rt]); break;
    case 0x38: ST32(r[rs] + (u32)IMM(w), r[rt]); r[rt] = 1; break;                                         // sc (single-threaded GIL)
    case 0x2f: break;                                                                                     // cache
    case 0x31: c->f[rt] = LD32(r[rs] + (u32)IMM(w)); break;
    case 0x39: ST32(r[rs] + (u32)IMM(w), c->f[rt]); break;
    default: vfpu_exec(c, w); break;
  }
}
static int is_branch(u32 w) {
  u32 op = w >> 26;
  if (op == 0) return (w & 63) == 8 || (w & 63) == 9;
  if (op == 1 || (op >= 2 && op <= 7) || (op >= 0x14 && op <= 0x17)) return 1;
  if (op == 0x11 && RS(w) == 8) return 1;
  if (op == 0x12 && RS(w) == 8) return 1;
  return 0;
}
extern int g_trace;
extern int guest_is_callable(u32 addr);
void rtv_interpret(CPU* c, u32 pc) {
  { static int h = -1; static u32 ent[64]; static unsigned cnt[64]; static int ne; static unsigned tot; if (h < 0) h = getenv("RTV_INTERPHIST") != NULL; if (h) { int k = 0; for (; k < ne; k++) if (ent[k] == pc) break; if (k == ne && ne < 64) ent[ne++] = pc; if (k < 64) cnt[k]++; if (++tot % 20000 == 0) { for (int j = 0; j < ne; j++) fprintf(stderr, "INTERP %08x x%u\n", ent[j], cnt[j]); fprintf(stderr, "INTERP --\n"); } } }
  for (;;) {
    u32 w = LD32(pc), op = w >> 26;
    if (!is_branch(w)) { exec_simple(c, w, pc); pc += 4; continue; }
    u32 rs = RS(w), rt = RT(w), fn = w & 63, slot = LD32(pc + 4), target = pc + 4 + ((u32)IMM(w) << 2); int taken = 0, likely = 0, link = 0;
    if (op == 0) {                                                                                        // jr / jalr
      u32 tgt = c->r[rs]; u32 rd = fn == 9 ? (RD(w) ? RD(w) : 31) : 0;
      if (fn == 9) c->r[rd] = pc + 8;
      exec_simple(c, slot, pc + 4);
      if (fn == 9) { call_ind(c, tgt); pc += 8; continue; }
      if (rs == 31) return;
      if (tgt < 0x08ac8000u && tgt >= 0x08810000u) { call_ind(c, tgt); return; }   // tail jump into lifted code
      pc = tgt; continue;
    }
    switch (op) {
      case 1: { s32 v = (s32)c->r[rs]; u32 k = rt & 0x1f;
        switch (k & 3) { case 0: taken = v < 0; break; case 1: taken = v >= 0; break; case 2: taken = v < 0; likely = 1; break; default: taken = v >= 0; likely = 1; }
        link = (k & 0x10) != 0; break; }
      case 2: case 3: { u32 tgt = ((pc + 4) & 0xf0000000u) | ((w & 0x03ffffffu) << 2);
        if (op == 3) c->r[31] = pc + 8; exec_simple(c, slot, pc + 4);
        if (op == 3) { call_ind(c, tgt); pc += 8; continue; }
        if (guest_is_callable(tgt)) { call_ind(c, tgt); return; }   // tail call, including import stubs
        pc = tgt; continue; }
      case 4: taken = c->r[rs] == c->r[rt]; break;   case 5: taken = c->r[rs] != c->r[rt]; break;
      case 6: taken = (s32)c->r[rs] <= 0; break;     case 7: taken = (s32)c->r[rs] > 0; break;
      case 0x14: taken = c->r[rs] == c->r[rt]; likely = 1; break; case 0x15: taken = c->r[rs] != c->r[rt]; likely = 1; break;
      case 0x16: taken = (s32)c->r[rs] <= 0; likely = 1; break;   case 0x17: taken = (s32)c->r[rs] > 0; likely = 1; break;
      case 0x11: { int t = (rt & 1); likely = (rt & 2) != 0; int cc = (c->fcsr & FCC) != 0; taken = t ? cc : !cc; break; }       // bc1f/bc1t(l)
      case 0x12: { taken = vfpu_branch_cond(c, w); likely = (rt & 2) != 0; break; }                                              // bvf/bvt(l)
    }
    if (link) c->r[31] = pc + 8;
    if (taken || !likely) exec_simple(c, slot, pc + 4);
    if (link && taken) { call_ind(c, target); pc += 8; continue; }                                        // bltzal / bgezal
    pc = taken ? target : pc + 8;
  }
}
