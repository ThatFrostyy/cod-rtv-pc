// VFPU interpreter. Encodings verified against the Allegrex SLEIGH spec (see tools/vfpu_selftest.c),
// semantics follow the PSP VFPU as documented by PPSSPP's interpreter.
//
// Register file: c->v[] holds floats at flat index  mtx*16 + col*4 + row.
// A 7-bit VFPU register number n decodes to  mtx=(n>>2)&7, col=n&3, row=(n>>5)&3.
#include "rtv_hle.h"
#include <math.h>
#include <string.h>
#include <stdlib.h>

static u64 g_vstat_mtx_pfx;
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static inline u32 f2u(float f) { u32 u; memcpy(&u, &f, 4); return u; }
static inline float u2f(u32 u) { float f; memcpy(&f, &u, 4); return f; }
static inline s32 f2i(float f) { return (s32)f2u(f); }
static inline float i2f_raw(s32 i) { return u2f((u32)i); }

static inline int flat(int n) { return ((n >> 2) & 7) * 16 + (n & 3) * 4 + ((n >> 5) & 3); }

#ifdef RTV_VFPU_SELFTEST
typedef struct { int kind, n, reg, ix[16]; } VAcc;   // kind 0 = vector, 1 = matrix
VAcc g_vacc[32]; int g_nvacc;
#define VLOG(k, nn, rg, arr, cnt) do { if (g_nvacc < 32) { VAcc* a_ = &g_vacc[g_nvacc++]; a_->kind = k; a_->n = nn; a_->reg = rg; for (int q_ = 0; q_ < cnt; q_++) a_->ix[q_] = arr[q_]; } } while (0)
#else
#define VLOG(k, nn, rg, arr, cnt) ((void)0)
#endif
// ---- register decoding -------------------------------------------------------------------------
// out[i] = flat index of element i. n = 1..4.
static void vregs(int n, int reg, int out[4]) {
  int mtx = (reg >> 2) & 7, col = reg & 3, row = 0, transpose = (reg >> 5) & 1;
  switch (n) {
    case 1: transpose = 0; row = (reg >> 5) & 3; break;
    case 2: row = (reg >> 5) & 2; break;
    case 3: row = (reg >> 6) & 1; break;
    default: row = 0; break;   // quad: "C002"-style encodings behave like C000 on hardware
  }
  for (int i = 0; i < n; i++) {
    int idx = mtx * 4;
    if (transpose) idx += ((row + i) & 3) + col * 32;
    else           idx += col + ((row + i) & 3) * 32;
    out[i] = flat(idx);
  }
  VLOG(0, n, reg, out, n);
}
// out[j*4+i]: element at column j, row i of the (possibly transposed) matrix. n = 2..4.
static void mregs(int n, int reg, int out[16]) {
  int mtx = (reg >> 2) & 7, col = reg & 3, row = 0, transpose = (reg >> 5) & 1;
  switch (n) {
    case 2: row = (reg >> 5) & 2; break;
    case 3: row = (reg >> 6) & 1; break;
    default: row = 0; break;
  }
  for (int i = 0; i < n; i++) for (int j = 0; j < n; j++) {
    int idx = mtx * 4;
    if (transpose) idx += ((row + i) & 3) + ((col + j) & 3) * 32;
    else           idx += ((col + j) & 3) + ((row + i) & 3) * 32;
    out[j * 4 + i] = flat(idx);
  }
  VLOG(1, n, reg, out, 16);
}

static inline int sflat(int reg) { int ix[4]; vregs(1, reg, ix); return ix[0]; }   // single register (logged for the self test)

// ---- prefixes ----------------------------------------------------------------------------------
enum { PS = 0, PT = 1, PD = 2 };
static const float k_pfx_const[8] = {0.f, 1.f, 2.f, 0.5f, 3.f, 1.f / 3.f, 0.25f, 1.f / 6.f};

static void apply_st(CPU* c, int which, float* v, int n) {
  if (!c->vpfx_on[which]) return;
  u32 d = c->vpfx[which]; float orig[4];
  for (int i = 0; i < 4; i++) orig[i] = i < n ? v[i] : 0.f;
  for (int i = 0; i < n; i++) {
    int sel = (d >> (i * 2)) & 3, ab = (d >> (8 + i)) & 1, ng = (d >> (16 + i)) & 1, cs = (d >> (12 + i)) & 1;
    float f;
    if (!cs) { f = orig[sel]; if (ab) f = fabsf(f); }
    else f = k_pfx_const[sel + (ab << 2)];
    v[i] = ng ? -f : f;
  }
}
// returns bitmask of lanes to write
static int apply_d(CPU* c, float* v, int n, int is_float) {
  if (!c->vpfx_on[PD]) return (1 << n) - 1;
  u32 d = c->vpfx[PD]; int wm = 0;
  for (int i = 0; i < n; i++) {
    int sat = (d >> (i * 2)) & 3, mask = (d >> (8 + i)) & 1;
    if (is_float) {
      if (sat == 1) { if (v[i] > 1.f) v[i] = 1.f; else if (!(v[i] > 0.f)) v[i] = 0.f; }
      else if (sat == 3) { if (v[i] > 1.f) v[i] = 1.f; else if (v[i] < -1.f) v[i] = -1.f; else if (v[i] != v[i]) v[i] = 0.f; }
    }
    if (!mask) wm |= 1 << i;
  }
  return wm;
}
static void eat_prefixes(CPU* c) { c->vpfx_on[0] = c->vpfx_on[1] = c->vpfx_on[2] = 0; }

// ---- vector access helpers ---------------------------------------------------------------------
static void rd(CPU* c, int n, int reg, float* o, int pfx) {
  int ix[4]; vregs(n, reg, ix);
  for (int i = 0; i < n; i++) o[i] = c->v[ix[i]];
  if (pfx >= 0) apply_st(c, pfx, o, n);
}
static void rd_raw(CPU* c, int n, int reg, s32* o) {
  int ix[4]; vregs(n, reg, ix);
  for (int i = 0; i < n; i++) o[i] = f2i(c->v[ix[i]]);
}
static void wr(CPU* c, int n, int reg, float* d, int is_float) {
  int ix[4]; vregs(n, reg, ix);
  int wm = apply_d(c, d, n, is_float);
  for (int i = 0; i < n; i++) if (wm & (1 << i)) {
    if (is_float) { u32 u = f2u(d[i]); if (!(u & 0x7f800000u)) d[i] = u2f(u & 0x80000000u); }   // VFPU flushes denormals
    c->v[ix[i]] = d[i];
  }
}
static void wr_raw(CPU* c, int n, int reg, const s32* d) {
  float t[4]; for (int i = 0; i < n; i++) t[i] = i2f_raw(d[i]);
  wr(c, n, reg, t, 0);
}

// ---- numerics ----------------------------------------------------------------------------------
static float vsin_(float x) {   // sin(x * pi/2), exact at integers
  x = fmodf(x, 4.f);
  if (x < 0) x += 4.f;
  if (x == 0.f || x == 2.f) return 0.f;
  if (x == 1.f) return 1.f;
  if (x == 3.f) return -1.f;
  return (float)sin((double)x * (M_PI / 2.0));
}
static float vcos_(float x) {
  x = fmodf(x, 4.f);
  if (x < 0) x += 4.f;
  if (x == 0.f) return 1.f;
  if (x == 2.f) return -1.f;
  if (x == 1.f || x == 3.f) return 0.f;
  return (float)cos((double)x * (M_PI / 2.0));
}
static float vasin_(float x) { return (float)(asin((double)x) / (M_PI / 2.0)); }

static const float k_cst[32] = {
  0.f, 3.4028234663852886e38f, 1.4142135623730951f, 0.7071067811865476f, 1.1283791670955126f, 0.6366197723675814f,
  0.3183098861837907f, 0.7853981633974483f, 1.5707963267948966f, 3.141592653589793f, 2.718281828459045f,
  1.4426950408889634f, 0.4342944819032518f, 0.6931471805599453f, 2.302585092994046f, 6.283185307179586f,
  0.5235987755982988f, 0.3010299956639812f, 3.321928094887362f, 0.8660254037844386f };

static s32 sat_i(float z, int mode) {   // 0=round-nearest-even 1=trunc 2=ceil 3=floor
  if (z != z) return 0x7fffffff;
  float r;
  switch (mode) { case 0: r = rintf(z); break; case 1: r = truncf(z); break; case 2: r = ceilf(z); break; default: r = floorf(z); }
  if (r >= 2147483648.f) return 0x7fffffff;
  if (r <= -2147483648.f) return (s32)0x80000000;
  return (s32)r;
}
static float half2f(u16 h) {
  u32 s = (h >> 15) & 1, e = (h >> 10) & 0x1f, m = h & 0x3ff;
  if (e == 0) { if (!m) return s ? -0.f : 0.f; float f = ldexpf((float)m, -24); return s ? -f : f; }
  if (e == 31) return m ? u2f(0x7fc00000u) : (s ? -INFINITY : INFINITY);
  return u2f((s << 31) | ((e + 112) << 23) | (m << 13));
}

// ---- memory ops --------------------------------------------------------------------------------
static inline u32 mem_addr(CPU* c, u32 w) { return c->r[(w >> 21) & 31] + (u32)(s32)(s16)(w & 0xfffc); }

static const char* exec_mem(CPU* c, u32 w, int op) {
  u32 a = mem_addr(c, w);
  int vt1 = ((w >> 16) & 31) | ((w & 3) << 5);       // lv.s / sv.s
  int vtq = ((w >> 16) & 31) | ((w & 1) << 5);       // quad forms
  int ix[4];
  switch (op) {
    case 0x32: c->v[sflat(vt1)] = u2f(LD32(a)); return "lv.s";
    case 0x3a: ST32(a, f2u(c->v[sflat(vt1)])); return "sv.s";
    case 0x36: vregs(4, vtq, ix); for (int i = 0; i < 4; i++) c->v[ix[i]] = u2f(LD32(a + i * 4)); return "lv.q";
    case 0x3e: vregs(4, vtq, ix); for (int i = 0; i < 4; i++) ST32(a + i * 4, f2u(c->v[ix[i]])); return "sv.q";
    case 0x35: {   // lvl.q (bit1=0) / lvr.q (bit1=1)
      vregs(4, vtq, ix);
      if (!(w & 2)) { int t = (a >> 2) & 3; for (int k = 0; k <= t; k++) c->v[ix[3 - k]] = u2f(LD32(a - 4 * k)); return "lvl.q"; }
      int t = 3 - ((a >> 2) & 3); for (int k = 0; k <= t; k++) c->v[ix[k]] = u2f(LD32(a + 4 * k)); return "lvr.q";
    }
    case 0x3d: {   // svl.q / svr.q
      vregs(4, vtq, ix);
      if (!(w & 2)) { int t = (a >> 2) & 3; for (int k = 0; k <= t; k++) ST32(a - 4 * k, f2u(c->v[ix[3 - k]])); return "svl.q"; }
      int t = 3 - ((a >> 2) & 3); for (int k = 0; k <= t; k++) ST32(a + 4 * k, f2u(c->v[ix[k]])); return "svr.q";
    }
  }
  return NULL;
}

// ---- COP2 moves --------------------------------------------------------------------------------
static u32 ctl_read(CPU* c, int r) {
  switch (r) {
    case 0: return c->vpfx_on[0] ? c->vpfx[0] : 0xe4;
    case 1: return c->vpfx_on[1] ? c->vpfx[1] : 0xe4;
    case 2: return c->vpfx_on[2] ? c->vpfx[2] : 0;
    case 3: return c->vcc;
    case 7: return 0x20;
    default: return 0;
  }
}
static void ctl_write(CPU* c, int r, u32 v) {
  switch (r) {
    case 0: c->vpfx[0] = v & 0xfffff; c->vpfx_on[0] = 1; break;
    case 1: c->vpfx[1] = v & 0xfffff; c->vpfx_on[1] = 1; break;
    case 2: c->vpfx[2] = v & 0xfff;   c->vpfx_on[2] = 1; break;
    case 3: c->vcc = v & 0x3f; break;
    default: break;
  }
}

static const char* exec_cop2(CPU* c, u32 w) {
  int cop = (w >> 21) & 31, rt = (w >> 16) & 31;
  if (cop == 3) {
    if (!(w & 0x80)) { c->r[rt] = f2u(c->v[sflat(w & 0x7f)]); return "mfv"; }
    c->r[rt] = ctl_read(c, w & 0x7f); return "mfvc";
  }
  if (cop == 7) {
    if (!(w & 0x80)) { c->v[sflat(w & 0x7f)] = u2f(c->r[rt]); return "mtv"; }
    ctl_write(c, w & 0x7f, c->r[rt]); return "mtvc";
  }
  return NULL;
}

// ---- VFPU data ops -----------------------------------------------------------------------------
typedef float (*fn1)(float);
static float f_rcp(float x) { return 1.f / x; }
static float f_rsq(float x) { return 1.f / sqrtf(x); }
static float f_sqrt(float x) { return sqrtf(x); }
static float f_exp2(float x) { return exp2f(x); }
static float f_log2(float x) { return log2f(x); }
static float f_nrcp(float x) { return -1.f / x; }
static float f_nsin(float x) { return -vsin_(x); }
static float f_rexp2(float x) { return 1.f / exp2f(x); }
static float f_abs(float x) { return fabsf(x); }
static float f_neg(float x) { return -x; }
static float f_mov(float x) { return x; }
static float f_sat0(float x) { return x > 1.f ? 1.f : (x > 0.f ? x : 0.f); }
static float f_sat1(float x) { return x > 1.f ? 1.f : (x < -1.f ? -1.f : (x != x ? 0.f : x)); }
static float f_ocp(float x) { return 1.f - x; }

static const char* unary_float(CPU* c, u32 w, int n, fn1 f, const char* name) {
  float s[4], d[4];
  rd(c, n, (w >> 8) & 0x7f, s, PS);
  for (int i = 0; i < n; i++) d[i] = f(s[i]);
  wr(c, n, w & 0x7f, d, 1);
  return name;
}

static int cmp_one(int cond, float a, float b) {
  int nan = (a != a), inf = isinf(a);
  switch (cond) {
    case 0: return 0;
    case 1: return a == b;
    case 2: return a < b;
    case 3: return a <= b;
    case 4: return 1;
    case 5: return a != b;
    case 6: return a >= b;
    case 7: return a > b;
    case 8: return a == 0.f;
    case 9: return nan;
    case 10: return inf;
    case 11: return nan || inf;
    case 12: return a != 0.f;
    case 13: return !nan;
    case 14: return !inf;
    default: return !(nan || inf);
  }
}

static const char* exec_vfpu4(CPU* c, u32 w, int n) {    // prime 0x34
  int vd = w & 0x7f, vs = (w >> 8) & 0x7f, vt = (w >> 16) & 0x7f, vop3 = (w >> 23) & 7;
  float s[4], d[4]; s32 si[4], di[4];
  if (vop3 == 0) {
    if (vt >= 96) {   // vcst
      for (int i = 0; i < n; i++) d[i] = k_cst[vt & 31];
      wr(c, n, vd, d, 1); return "vcst";
    }
    switch (vt) {
      case 0: return unary_float(c, w, n, f_mov, "vmov");
      case 1: return unary_float(c, w, n, f_abs, "vabs");
      case 2: return unary_float(c, w, n, f_neg, "vneg");
      case 3: { int row = vd & (n - 1); for (int i = 0; i < n; i++) d[i] = i == row ? 1.f : 0.f; wr(c, n, vd, d, 1); return "vidt"; }
      case 4: return unary_float(c, w, n, f_sat0, "vsat0");
      case 5: return unary_float(c, w, n, f_sat1, "vsat1");
      case 6: for (int i = 0; i < n; i++) d[i] = 0.f; wr(c, n, vd, d, 1); return "vzero";
      case 7: for (int i = 0; i < n; i++) d[i] = 1.f; wr(c, n, vd, d, 1); return "vone";
      case 16: return unary_float(c, w, n, f_rcp, "vrcp");
      case 17: return unary_float(c, w, n, f_rsq, "vrsq");
      case 18: return unary_float(c, w, n, vsin_, "vsin");
      case 19: return unary_float(c, w, n, vcos_, "vcos");
      case 20: return unary_float(c, w, n, f_exp2, "vexp2");
      case 21: return unary_float(c, w, n, f_log2, "vlog2");
      case 22: return unary_float(c, w, n, f_sqrt, "vsqrt");
      case 23: return unary_float(c, w, n, vasin_, "vasin");
      case 24: return unary_float(c, w, n, f_nrcp, "vnrcp");
      case 26: return unary_float(c, w, n, f_nsin, "vnsin");
      case 28: return unary_float(c, w, n, f_rexp2, "vrexp2");
      case 68: return unary_float(c, w, n, f_ocp, "vocp");
      case 70: { rd(c, n, vs, s, PS); float a = 0; for (int i = 0; i < n; i++) a += s[i]; d[0] = a; wr(c, 1, vd, d, 1); return "vfad"; }
      case 71: { rd(c, n, vs, s, PS); float a = 0; for (int i = 0; i < n; i++) a += s[i]; d[0] = a / (float)n; wr(c, 1, vd, d, 1); return "vavg"; }
      case 60: case 61: {   // vi2uc / vi2c : 4 ints -> 1 word of bytes
        if (n != 4) return NULL;
        rd_raw(c, 4, vs, si); u32 o = 0;
        for (int i = 0; i < 4; i++) { u32 b = vt == 60 ? (si[i] < 0 ? 0 : (u32)si[i] >> 23) : ((u32)si[i] >> 24); o |= (b & 0xff) << (8 * i); }
        di[0] = (s32)o; wr_raw(c, 1, vd, di); return vt == 60 ? "vi2uc" : "vi2c";
      }
      case 56: case 57: {   // vuc2i / vc2i : 1 word of bytes -> 4 ints
        if (n != 1) return NULL;
        rd_raw(c, 1, vs, si); u32 x = (u32)si[0];
        for (int i = 0; i < 4; i++) { u32 b = (x >> (8 * i)) & 0xff; di[i] = (s32)(vt == 56 ? (b * 0x01010101u) >> 1 : b << 24); }
        wr_raw(c, 4, vd, di); return vt == 56 ? "vuc2i" : "vc2i";
      }
      case 58: case 59: {   // vus2i / vs2i : n words of halves -> 2n ints
        if (n > 2) return NULL;
        rd_raw(c, n, vs, si);
        for (int k = 0; k < n; k++) for (int h = 0; h < 2; h++) { u32 v16 = ((u32)si[k] >> (16 * h)) & 0xffff; di[2 * k + h] = (s32)(vt == 58 ? v16 << 15 : v16 << 16); }
        wr_raw(c, 2 * n, vd, di); return vt == 58 ? "vus2i" : "vs2i";
      }
      case 62: case 63: {   // vi2us / vi2s : n ints -> n/2 words of halves
        if (n < 2) return NULL;
        rd_raw(c, n, vs, si);
        for (int k = 0; k < n / 2; k++) {
          u32 h0 = vt == 62 ? (si[2*k] < 0 ? 0 : (u32)si[2*k] >> 15) : ((u32)si[2*k] >> 16);
          u32 h1 = vt == 62 ? (si[2*k+1] < 0 ? 0 : (u32)si[2*k+1] >> 15) : ((u32)si[2*k+1] >> 16);
          di[k] = (s32)((h0 & 0xffff) | ((h1 & 0xffff) << 16));
        }
        wr_raw(c, n / 2, vd, di); return vt == 62 ? "vi2us" : "vi2s";
      }
      case 89: {   // vt4444
        if (n < 2) return NULL;
        rd_raw(c, n, vs, si);
        for (int k = 0; k < n / 2; k++) {
          u32 o = 0;
          for (int h = 0; h < 2; h++) { u32 x = (u32)si[2*k+h];
            u32 p = ((x >> 4) & 0xf) | ((x >> 8) & 0xf0) | ((x >> 12) & 0xf00) | ((x >> 16) & 0xf000);
            o |= p << (16 * h); }
          di[k] = (s32)o;
        }
        wr_raw(c, n / 2, vd, di); return "vt4444";
      }
      default: return NULL;
    }
  }
  if (vop3 == 4) {   // vf2in/iz/iu/id
    int mode = (vt >> 5) & 3, imm = vt & 31;
    static const int mm[4] = {0, 1, 2, 3};
    rd(c, n, vs, s, PS);
    for (int i = 0; i < n; i++) di[i] = sat_i(ldexpf(s[i], imm), mm[mode]);
    wr_raw(c, n, vd, di);
    static const char* nm[4] = {"vf2in", "vf2iz", "vf2iu", "vf2id"}; return nm[mode];
  }
  if (vop3 == 5) {
    int sub = (vt >> 5) & 3;
    if (sub == 0) {   // vi2f
      rd_raw(c, n, vs, si);
      for (int i = 0; i < n; i++) d[i] = ldexpf((float)si[i], -(vt & 31));
      wr(c, n, vd, d, 1); return "vi2f";
    }
    if (sub == 1) {   // vcmovt / vcmovf  (bit19 = f)
      int imm3 = vt & 7, tf = (vt >> 3) & 1; float old[4];
      rd(c, n, vs, s, PS); rd(c, n, vd, old, PT);
      for (int i = 0; i < n; i++) {
        int bit = imm3 == 6 ? (c->vcc >> i) & 1 : (imm3 == 7 ? 0 : (c->vcc >> imm3) & 1);
        d[i] = (bit == !tf) ? s[i] : old[i];
      }
      wr(c, n, vd, d, 1); return tf ? "vcmovf" : "vcmovt";
    }
  }
  return NULL;
}

static const char* exec_vfpu(CPU* c, u32 w, int op) {
  int n = 1 + (((w >> 7) & 1) | (((w >> 15) & 1) << 1));
  int vd = w & 0x7f, vs = (w >> 8) & 0x7f, vt = (w >> 16) & 0x7f, vop3 = (w >> 23) & 7;
  float s[4], t[4], d[4];
  switch (op) {
    case 0x18:
      if (vop3 == 0 || vop3 == 1 || vop3 == 7) {
        rd(c, n, vs, s, PS); rd(c, n, vt, t, PT);
        for (int i = 0; i < n; i++) d[i] = vop3 == 0 ? s[i] + t[i] : vop3 == 1 ? s[i] - t[i] : s[i] / t[i];
        wr(c, n, vd, d, 1); return vop3 == 0 ? "vadd" : vop3 == 1 ? "vsub" : "vdiv";
      }
      return NULL;
    case 0x19:
      switch (vop3) {
        case 0: rd(c, n, vs, s, PS); rd(c, n, vt, t, PT); for (int i = 0; i < n; i++) d[i] = s[i] * t[i]; wr(c, n, vd, d, 1); return "vmul";
        case 1: { rd(c, n, vs, s, PS); rd(c, n, vt, t, PT); float a = 0; for (int i = 0; i < n; i++) a += s[i] * t[i]; d[0] = a; wr(c, 1, vd, d, 1); return "vdot"; }
        case 2: { rd(c, n, vs, s, PS); rd(c, 1, vt, t, PT); for (int i = 0; i < n; i++) d[i] = s[i] * t[0]; wr(c, n, vd, d, 1); return "vscl"; }
        case 4: { rd(c, n, vs, s, PS); rd(c, n, vt, t, PT); float a = 0; for (int i = 0; i < n - 1; i++) a += s[i] * t[i]; a += t[n - 1]; d[0] = a; wr(c, 1, vd, d, 1); return "vhdp"; }
        case 5: if (n != 3) return NULL; rd(c, 3, vs, s, PS); rd(c, 3, vt, t, PT);
                d[0] = s[1] * t[2]; d[1] = s[2] * t[0]; d[2] = s[0] * t[1]; wr(c, 3, vd, d, 1); return "vcrs";
        case 6: if (n != 2) return NULL; rd(c, 2, vs, s, PS); rd(c, 2, vt, t, PT); d[0] = s[0] * t[1] - s[1] * t[0]; wr(c, 1, vd, d, 1); return "vdet";
      }
      return NULL;
    case 0x1b:
      switch (vop3) {
        case 0: {   // vcmp
          rd(c, n, vs, s, PS); rd(c, n, vt, t, PT);
          int cond = w & 15, bits = 0;
          for (int i = 0; i < n; i++) bits |= cmp_one(cond, s[i], t[i]) << i;
          int all = (bits == (1 << n) - 1), any = bits != 0;
          u32 aff = ((1u << n) - 1) | 0x30;
          c->vcc = (c->vcc & ~aff) | (u32)bits | (any ? 0x10 : 0) | (all ? 0x20 : 0);
          return "vcmp";
        }
        case 2: case 3:
          rd(c, n, vs, s, PS); rd(c, n, vt, t, PT);
          for (int i = 0; i < n; i++) d[i] = vop3 == 2 ? (s[i] < t[i] ? s[i] : t[i]) : (s[i] > t[i] ? s[i] : t[i]);
          wr(c, n, vd, d, 1); return vop3 == 2 ? "vmin" : "vmax";
        case 5: rd(c, n, vs, s, PS); rd(c, n, vt, t, PT);
          for (int i = 0; i < n; i++) d[i] = s[i] - t[i] == 0.f ? 0.f : (s[i] - t[i] > 0 ? 1.f : -1.f);
          wr(c, n, vd, d, 1); return "vscmp";
        case 6: rd(c, n, vs, s, PS); rd(c, n, vt, t, PT); for (int i = 0; i < n; i++) d[i] = s[i] >= t[i] ? 1.f : 0.f; wr(c, n, vd, d, 1); return "vsge";
        case 7: rd(c, n, vs, s, PS); rd(c, n, vt, t, PT); for (int i = 0; i < n; i++) d[i] = s[i] < t[i] ? 1.f : 0.f; wr(c, n, vd, d, 1); return "vslt";
      }
      return NULL;
    case 0x34: return exec_vfpu4(c, w, n);
    case 0x37: {
      int vop2 = (w >> 24) & 3;
      if (vop2 <= 2) { c->vpfx[vop2] = w & (vop2 == 2 ? 0xfff : 0xfffff); c->vpfx_on[vop2] = 1; return vop2 == 0 ? "vpfxs" : vop2 == 1 ? "vpfxt" : "vpfxd"; }
      int reg = (w >> 16) & 0x7f;
      if (vop3 == 6) { d[0] = (float)(s16)(w & 0xffff); wr(c, 1, reg, d, 1); return "viim"; }
      d[0] = half2f(w & 0xffff); wr(c, 1, reg, d, 1); return "vfim";
    }
    case 0x3c: {
      int sidx = n - 1;
      if (vop3 == 0) {   // vmmul : D = S^T * T
        int m = n, ds[16], ss[16], ts[16]; float S[16], T[16], D[16];
        mregs(m, vd, ds); mregs(m, vs, ss); mregs(m, vt, ts);
        if (c->vpfx_on[PS] || c->vpfx_on[PT] || c->vpfx_on[PD]) g_vstat_mtx_pfx++;
        for (int j = 0; j < m; j++) for (int i = 0; i < m; i++) { S[j*4+i] = c->v[ss[j*4+i]]; T[j*4+i] = c->v[ts[j*4+i]]; }
        for (int a = 0; a < m; a++) for (int b = 0; b < m; b++) { float acc = 0; for (int k = 0; k < m; k++) acc += S[b*4+k] * T[a*4+k]; D[a*4+b] = acc; }
        for (int a = 0; a < m; a++) for (int b = 0; b < m; b++) c->v[ds[a*4+b]] = D[a*4+b];
        return "vmmul";
      }
      if (vop3 >= 1 && vop3 <= 3) {   // vtfm / vhtfm
        int dim = vop3 + 1, homog = (sidx == dim - 2);
        if (!homog && sidx != dim - 1) return NULL;
        int ss[16], vl = homog ? dim - 1 : dim; float S[16];
        mregs(dim, vs, ss);
        for (int j = 0; j < dim; j++) for (int i = 0; i < dim; i++) S[j*4+i] = c->v[ss[j*4+i]];
        rd(c, dim, vt, t, PT);   // decoded at full dimension (quad row rules for vhtfm4), last lane unused when homogeneous
        if (c->vpfx_on[PS] || c->vpfx_on[PT]) g_vstat_mtx_pfx++;
        for (int i = 0; i < dim; i++) {
          float acc = 0; for (int k = 0; k < vl; k++) acc += S[i*4+k] * t[k];
          if (homog) acc += S[i*4+vl];
          d[i] = acc;
        }
        wr(c, dim, vd, d, 1);
        static const char* nm[2][4] = {{0,"vtfm2","vtfm3","vtfm4"},{0,"vhtfm2","vhtfm3","vhtfm4"}};
        return nm[homog][vop3];
      }
      if (vop3 == 4) {   // vmscl
        int ds[16], ss[16]; float k;
        mregs(n, vd, ds); mregs(n, vs, ss); rd(c, 1, vt, t, PT); k = t[0];
        for (int i = 0; i < n * n; i++) { int j = (i / n) * 4 + (i % n); c->v[ds[j]] = c->v[ss[j]] * k; }
        return "vmscl";
      }
      if (vop3 == 5) {
        rd(c, n, vs, s, PS); rd(c, n, vt, t, PT);
        if (n == 3) { d[0] = s[1]*t[2] - s[2]*t[1]; d[1] = s[2]*t[0] - s[0]*t[2]; d[2] = s[0]*t[1] - s[1]*t[0]; wr(c, 3, vd, d, 1); return "vcrsp"; }
        if (n == 4) {
          d[0] = s[0]*t[3] + s[3]*t[0] + s[1]*t[2] - s[2]*t[1];
          d[1] = s[1]*t[3] + s[3]*t[1] + s[2]*t[0] - s[0]*t[2];
          d[2] = s[2]*t[3] + s[3]*t[2] + s[0]*t[1] - s[1]*t[0];
          d[3] = s[3]*t[3] - s[0]*t[0] - s[1]*t[1] - s[2]*t[2];
          wr(c, 4, vd, d, 1); return "vqmul";
        }
        return NULL;
      }
      if (vop3 == 7) {
        int vtop2 = (w >> 21) & 3, vtop4 = (w >> 16) & 15;
        if (vtop2 == 1) {   // vrot
          int imm = (w >> 16) & 31, sl = imm & 3, cl = (imm >> 2) & 3;
          float ang; rd(c, 1, vs, t, PS); ang = t[0];
          float sn = vsin_(ang), cs = vcos_(ang); if (imm & 16) sn = -sn;
          for (int i = 0; i < n; i++) d[i] = (sl == cl) ? sn : 0.f;
          if (sl < n) d[sl] = sn;
          if (cl < n && cl != sl) d[cl] = cs;
          wr(c, n, vd, d, 1); return "vrot";
        }
        if (vtop2 == 0) {
          int ds[16], ss[16]; mregs(n, vd, ds);
          if (vtop4 == 0) { mregs(n, vs, ss); float tmp[16];
            for (int j = 0; j < n; j++) for (int i = 0; i < n; i++) tmp[j*4+i] = c->v[ss[j*4+i]];
            for (int j = 0; j < n; j++) for (int i = 0; i < n; i++) c->v[ds[j*4+i]] = tmp[j*4+i];
            return "vmmov"; }
          if (vtop4 == 3) { for (int j = 0; j < n; j++) for (int i = 0; i < n; i++) c->v[ds[j*4+i]] = i == j ? 1.f : 0.f; return "vmidt"; }
          if (vtop4 == 6) { for (int j = 0; j < n; j++) for (int i = 0; i < n; i++) c->v[ds[j*4+i]] = 0.f; return "vmzero"; }
          if (vtop4 == 7) { for (int j = 0; j < n; j++) for (int i = 0; i < n; i++) c->v[ds[j*4+i]] = 1.f; return "vmone"; }
        }
      }
      return NULL;
    }
    case 0x3f: return "vflush";
  }
  return NULL;
}

#define VSTAT_MAX 96
static struct { const char* n; u64 cnt, pfx; } g_vstat[VSTAT_MAX]; static int g_nvstat; static u64 g_vtotal; static int g_vstat_on = -1;
static void vstat_dump(void) {
  rtv_log("VFPU: %llu instructions executed, %llu matrix ops with S/T/D prefixes\n", (unsigned long long)g_vtotal, (unsigned long long)g_vstat_mtx_pfx);
  for (int i = 0; i < g_nvstat; i++) rtv_log("  %-8s %10llu  (with prefix: %llu)\n", g_vstat[i].n, (unsigned long long)g_vstat[i].cnt, (unsigned long long)g_vstat[i].pfx);
}
#ifndef _WIN32
#include <signal.h>
#include <unistd.h>
static void vstat_sig(int sg) { (void)sg; vstat_dump(); _exit(0); }
#endif
static void vstat_note(const char* n, int pfx) {
  g_vtotal++;
  for (int i = 0; i < g_nvstat; i++) if (g_vstat[i].n == n || !strcmp(g_vstat[i].n, n)) { g_vstat[i].cnt++; g_vstat[i].pfx += pfx; return; }
  if (g_nvstat < VSTAT_MAX) { g_vstat[g_nvstat].n = n; g_vstat[g_nvstat].cnt = 1; g_vstat[g_nvstat].pfx = pfx; g_nvstat++; }
}
static int g_warned[64]; static u32 g_warn_words[64]; static int g_nwarn;

// Returns the mnemonic stem on success (used by the self test), NULL if unimplemented.
const char* vfpu_exec_name(CPU* c, u32 w) {
  int op = w >> 26; const char* r;
  switch (op) {
    case 0x12: return exec_cop2(c, w);
    case 0x32: case 0x35: case 0x36: case 0x3a: case 0x3d: case 0x3e: return exec_mem(c, w, op);
    case 0x37: r = exec_vfpu(c, w, op); if (r && strncmp(r, "vpfx", 4) == 0) return r; if (r) eat_prefixes(c); return r;   // prefix instructions keep prefixes
    case 0x3f: return "vflush";
    default: r = exec_vfpu(c, w, op); if (r) eat_prefixes(c); return r;
  }
}

void vfpu_exec(CPU* c, u32 w) {
  if (g_vstat_on < 0) { g_vstat_on = getenv("RTV_VSTATS") != NULL; if (g_vstat_on) { atexit(vstat_dump);
#ifndef _WIN32
    signal(SIGTERM, vstat_sig);
#endif
  } }
  int pf = c->vpfx_on[0] | c->vpfx_on[1] | c->vpfx_on[2];
  const char* nm = vfpu_exec_name(c, w);
  if (g_vstat_on && nm) vstat_note(nm, pf);
  if (!nm) {
    for (int i = 0; i < g_nwarn; i++) if (g_warn_words[i] == w) return;
    if (g_nwarn < 64) { g_warn_words[g_nwarn++] = w; rtv_log("VFPU op not implemented: %08x\n", w); }
  }
  (void)g_warned;
}

int vfpu_branch_cond(CPU* c, u32 w) {
  int idx = (w >> 18) & 7, bit = (c->vcc >> idx) & 1, tf = (w >> 16) & 1;
  if (idx >= 6) bit = 0;
  return tf ? bit : !bit;
}
