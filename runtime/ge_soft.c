// Software renderer for the PSP Graphics Engine. Renders into the guest's VRAM exactly like the hardware does
// (framebuffer / depth buffer / textures all live in guest memory), so the game's own read-backs and copies work.
#include "ge.h"
#include <math.h>
#include <pthread.h>
#ifdef __SSE2__
#include <emmintrin.h>
static inline __m128 rgba_float(u32 c) {
  __m128i bytes = _mm_cvtsi32_si128((int)c), zero = _mm_setzero_si128();
  return _mm_cvtepi32_ps(_mm_unpacklo_epi16(_mm_unpacklo_epi8(bytes, zero), zero));
}
#endif
#include <stdlib.h>
#include <string.h>

// ---- state ----
static float g_world[12], g_view[12], g_proj[16], g_tgen[12], g_bone[8][12];
static int g_world_i, g_view_i, g_proj_i, g_tgen_i, g_bone_i;
static u32 g_clut[1024];   // CLUT entries as read (raw words / halfwords expanded into 32-bit slots)
static u32 g_vaddr, g_iaddr;
static unsigned long g_stat_prims, g_stat_tris;
#define R(c) (s->reg[c])
// Looked up once: getenv walks the whole environment, and some of these are tested per triangle.
static struct { int ready; const char *nocull, *gedbg, *step, *ltdbg; } debug_env;
static void debug_env_init(void) {
  debug_env.ready = 1;
  debug_env.nocull = getenv("RTV_NOCULL"); debug_env.gedbg = getenv("RTV_GEDBG");
  debug_env.step = getenv("RTV_STEP"); debug_env.ltdbg = getenv("RTV_LTDBG");
}
static float fbits(u32 a) { u32 v = a << 8; float f; memcpy(&f, &v, 4); return f; }
static u32 vram_fix(u32 a) { return (a >= 0x08000000u || (a & 0xff000000u) == 0x04000000u) ? a : 0x04000000u | (a & 0x1fffffu); }   // GE addresses without a RAM/VRAM region byte are VRAM offsets
static u32 base_addr(GeState* s, u32 arg) { return ((R(0x10) & 0xff0000u) << 8) | (arg & 0xffffffu); }

static void gpu_access(u32 addr, u32 bytes);
void ge_cmd(GeState* s, u32 cmd, u32 arg) {
  switch (cmd) {
    case 0x01: g_vaddr = base_addr(s, arg); break;
    case 0x02: g_iaddr = base_addr(s, arg); break;
    case 0x2a: g_bone_i = arg & 0x7f; break;
    case 0x2b: if (g_bone_i < 96) ((float*)g_bone)[g_bone_i++] = fbits(arg); break;
    case 0x3a: g_world_i = arg & 15; break;
    case 0x3b: if (g_world_i < 12) g_world[g_world_i++] = fbits(arg); break;
    case 0x3c: g_view_i = arg & 15; break;
    case 0x3d: if (g_view_i < 12) g_view[g_view_i++] = fbits(arg); break;
    case 0x3e: g_proj_i = arg & 31; break;
    case 0x3f: if (g_proj_i < 16) g_proj[g_proj_i++] = fbits(arg); break;
    case 0x40: g_tgen_i = arg & 15; break;
    case 0x41: if (g_tgen_i < 12) g_tgen[g_tgen_i++] = fbits(arg); break;
    case 0xc4: {   // LOADCLUT: arg = number of 32-byte blocks
      u32 addr = vram_fix(((R(0xb1) & 0xff0000u) << 8) | (R(0xb0) & 0xffffffu)), fmt = R(0xc5) & 3, n = (arg & 0x3f) * 8;   // entries (32 bytes = 8 words / 16 halfwords)
      if (n > 1024) n = 1024;
      gpu_access(addr, n * 4);
      if (fmt == 3) for (u32 i = 0; i < n; i++) g_clut[i] = LD32(addr + i * 4);
      else { n *= 2; if (n > 1024) n = 1024; for (u32 i = 0; i < n; i++) g_clut[i] = LD16(addr + i * 2); }
      break; }
    default: break;
  }
}

// ---- pixel formats ----
static u32 c565(u32 v) { u32 r = v & 31, g = (v >> 5) & 63, b = (v >> 11) & 31; return 0xff000000u | ((b << 3 | b >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (r << 3 | r >> 2); }   // ABGR8888 (r in low byte)
static u32 c5551(u32 v) { u32 r = v & 31, g = (v >> 5) & 31, b = (v >> 10) & 31, a = (v >> 15) & 1; return (a ? 0xff000000u : 0) | ((b << 3 | b >> 2) << 16) | ((g << 3 | g >> 2) << 8) | (r << 3 | r >> 2); }
static u32 c4444(u32 v) { u32 r = v & 15, g = (v >> 4) & 15, b = (v >> 8) & 15, a = (v >> 12) & 15; return ((a * 17) << 24) | ((b * 17) << 16) | ((g * 17) << 8) | (r * 17); }
static u32 conv(u32 v, int fmt) { switch (fmt) { case 0: return c565(v); case 1: return c5551(v); case 2: return c4444(v); default: return v; } }
static u32 pack(u32 c, int fmt) {   // c is ABGR8888 with R in the low byte
  u32 r = c & 255, g = (c >> 8) & 255, b = (c >> 16) & 255, a = c >> 24;
  switch (fmt) { case 0: return (r >> 3) | ((g >> 2) << 5) | ((b >> 3) << 11); case 1: return (r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10) | ((a >> 7) << 15);
    case 2: return (r >> 4) | ((g >> 4) << 4) | ((b >> 4) << 8) | ((a >> 4) << 12); default: return c; }
}

// ---- textures ----
typedef struct { u32 addr, stride, w, h; int fmt, swz; u32 clutfmt, clutshift, clutmask, clutstart; } Tex;
static Tex g_tex; static int g_tex_valid;
static u32 tex_texel(const Tex* t, int x, int y);
static void tex_setup(GeState* s) {
  Tex* t = &g_tex; t->addr = vram_fix(((R(0xa8) & 0xff0000u) << 8) | (R(0xa0) & 0xffffffu)); t->stride = R(0xa8) & 0x7ff;
  t->w = 1u << (R(0xb8) & 15); t->h = 1u << ((R(0xb8) >> 8) & 15); t->swz = R(0xc2) & 1; t->fmt = R(0xc3) & 15;
  t->clutfmt = R(0xc5) & 3; t->clutshift = (R(0xc5) >> 2) & 31; t->clutmask = (R(0xc5) >> 8) & 0xff; t->clutstart = ((R(0xc5) >> 16) & 31) * 16;
  if (t->w > 512) t->w = 512; if (t->h > 512) t->h = 512; g_tex_valid = t->addr != 0;
  { static u32 want = 1; static int done; if (want == 1) { const char* e = getenv("RTV_TEXDUMP"); want = e ? (u32)strtoul(e, NULL, 16) : 0; }
    if (want && !done && t->addr == want && g_present_count > 3000) { done = 1; FILE* fp = fopen("/tmp/long/tex.bin", "wb"); if (fp) { fwrite(gptr(t->addr), 1, 128 * 128, fp); fwrite(g_clut, 4, 256, fp); fclose(fp); rtv_log("TEXDUMP fmt=%d clutfmt=%u shift=%u mask=%02x start=%u swz=%d stride=%u\n", t->fmt, t->clutfmt, t->clutshift, t->clutmask, t->clutstart, t->swz, t->stride); } } }
}
static u32 dxt_texel(const Tex* t, int x, int y) {
  // PSP DXT blocks store selectors before RGB565 endpoints, then alpha.
  u32 bw = ((t->stride ? t->stride : t->w) + 3) / 4;
  u32 blk = t->addr + ((u32)(y >> 2) * bw + (u32)(x >> 2)) * (t->fmt == 8 ? 8 : 16);
  int pixel = (y & 3) * 4 + (x & 3);
  u32 c0 = LD16(blk + 4), c1 = LD16(blk + 6);
  int idx = (LD32(blk) >> (pixel * 2)) & 3;
  u32 p0 = c565(c0), p1 = c565(c1), out; u32 r0 = p0 & 255, g0 = (p0 >> 8) & 255, b0 = (p0 >> 16) & 255, r1 = p1 & 255, g1 = (p1 >> 8) & 255, b1 = (p1 >> 16) & 255; u32 a = 255;
  if (idx == 0) out = p0; else if (idx == 1) out = p1;
  else if (t->fmt == 8 && c0 <= c1) { if (idx == 2) out = 0xff000000u | (((b0 + b1) / 2) << 16) | (((g0 + g1) / 2) << 8) | ((r0 + r1) / 2); else { out = 0; a = 0; } }
  else if (idx == 2) out = 0xff000000u | (((2 * b0 + b1) / 3) << 16) | (((2 * g0 + g1) / 3) << 8) | ((2 * r0 + r1) / 3);
  else out = 0xff000000u | (((b0 + 2 * b1) / 3) << 16) | (((g0 + 2 * g1) / 3) << 8) | ((r0 + 2 * r1) / 3);
  if (t->fmt == 9) {
    a = ((LD16(blk + 8 + (y & 3) * 2) >> (4 * (x & 3))) & 15) * 17;
  } else if (t->fmt == 10) {
    u32 a0 = LD8(blk + 14), a1 = LD8(blk + 15);
    u64 selectors = LD32(blk + 8) | ((u64)LD16(blk + 12) << 32);
    u32 ai = (selectors >> (pixel * 3)) & 7;
    if (ai == 0) a = a0; else if (ai == 1) a = a1; else if (a0 > a1) a = ((8 - ai) * a0 + (ai - 1) * a1) / 7; else if (ai == 6) a = 0; else if (ai == 7) a = 255; else a = ((6 - ai) * a0 + (ai - 1) * a1) / 5; }
  return ((out & 255) << 16) | (out & 0xff00) | ((out >> 16) & 255) | (a << 24);
}
static u32 tex_fetch_raw(const Tex* t, int x, int y, int bpp_bits) {   // returns raw texel value at (x,y) for given depth, handles swizzle
  u32 stride_b = (t->stride * (u32)bpp_bits) / 8, off;
  if (!t->swz) off = (u32)y * stride_b + ((u32)x * (u32)bpp_bits) / 8;
  else { u32 bx = ((u32)x * (u32)bpp_bits / 8) / 16, byx = ((u32)x * (u32)bpp_bits / 8) % 16, by = (u32)y / 8, byy = (u32)y % 8, bpr = stride_b / 16; off = (by * bpr + bx) * 128 + byy * 16 + byx; }
  u32 a = t->addr + off;
  switch (bpp_bits) { case 4: { u32 v = LD8(a); return (x & 1) ? v >> 4 : v & 15; } case 8: return LD8(a); case 16: return LD16(a); default: return LD32(a); }
}
static u32 clut_lookup(const Tex* t, u32 idx) {
  u32 i = (((idx >> t->clutshift) & t->clutmask) + t->clutstart) & 1023; u32 v = g_clut[i]; return conv(v, (int)t->clutfmt);
}
static u32 tex_texel(const Tex* t, int x, int y) {
  switch (t->fmt) {
    case 0: return c565(tex_fetch_raw(t, x, y, 16)); case 1: return c5551(tex_fetch_raw(t, x, y, 16)); case 2: return c4444(tex_fetch_raw(t, x, y, 16)); case 3: return tex_fetch_raw(t, x, y, 32);
    case 4: return clut_lookup(t, tex_fetch_raw(t, x, y, 4)); case 5: return clut_lookup(t, tex_fetch_raw(t, x, y, 8));
    case 6: return clut_lookup(t, tex_fetch_raw(t, x, y, 16)); case 7: return clut_lookup(t, tex_fetch_raw(t, x, y, 32));
    case 8: case 9: case 10: return dxt_texel(t, x, y); default: return 0xffff00ffu; }
}
static u32 wrapc(GeState* s, int v, int size, int vbit) { int clamp = (R(0xc7) >> (vbit ? 8 : 0)) & 1; if (clamp) return (u32)(v < 0 ? 0 : v >= size ? size - 1 : v); return (u32)(v & (size - 1)); }
static u32 tex_sample(GeState* s, float u, float v) {
  const Tex* t = &g_tex; float fu = u * (float)t->w, fv = v * (float)t->h; int linear = (R(0xc6) >> 8) & 1;
  if (!linear) return tex_texel(t, (int)wrapc(s, (int)floorf(fu), (int)t->w, 0), (int)wrapc(s, (int)floorf(fv), (int)t->h, 1));
  fu -= 0.5f; fv -= 0.5f; int x0 = (int)floorf(fu), y0 = (int)floorf(fv); float ax = fu - (float)x0, ay = fv - (float)y0;
  int x1 = wrapc(s, x0 + 1, t->w, 0), y1 = wrapc(s, y0 + 1, t->h, 1);
  x0 = wrapc(s, x0, t->w, 0);
  y0 = wrapc(s, y0, t->h, 1);
  u32 c00, c10, c01, c11;
  // Four bilinear samples share the same two tiled row and column offsets.
  if (t->swz && (t->fmt == 4 || t->fmt == 5) && R(0xc5) == 0xff03) {
    unsigned shift = t->fmt == 4;
    unsigned row_bytes = (t->stride >> shift) & ~15u;
    const u8 *base = g_mem + GP(t->addr);
    const u8 *r0 = base + (y0 & ~7) * row_bytes + (y0 & 7) * 16;
    const u8 *r1 = base + (y1 & ~7) * row_bytes + (y1 & 7) * 16;
    unsigned a = x0 >> shift, b = x1 >> shift;
    a = (a & ~15u) * 8 + (a & 15);
    b = (b & ~15u) * 8 + (b & 15);
    if (shift) {
      int sa = (x0 & 1) * 4, sb = (x1 & 1) * 4;
      c00 = g_clut[(r0[a] >> sa) & 15]; c10 = g_clut[(r0[b] >> sb) & 15];
      c01 = g_clut[(r1[a] >> sa) & 15]; c11 = g_clut[(r1[b] >> sb) & 15];
    } else {
      c00 = g_clut[r0[a]]; c10 = g_clut[r0[b]];
      c01 = g_clut[r1[a]]; c11 = g_clut[r1[b]];
    }
  } else {
    c00 = tex_texel(t, x0, y0); c10 = tex_texel(t, x1, y0);
    c01 = tex_texel(t, x0, y1); c11 = tex_texel(t, x1, y1);
  }
#ifdef __SSE2__
  // Interpolate all four channels together with the scalar path's rounding.
  __m128 left = _mm_set1_ps(1 - ax), right = _mm_set1_ps(ax);
  __m128 top = _mm_add_ps(_mm_mul_ps(rgba_float(c00), left), _mm_mul_ps(rgba_float(c10), right));
  __m128 bottom = _mm_add_ps(_mm_mul_ps(rgba_float(c01), left), _mm_mul_ps(rgba_float(c11), right));
  __m128 color = _mm_add_ps(_mm_mul_ps(top, _mm_set1_ps(1 - ay)), _mm_mul_ps(bottom, _mm_set1_ps(ay)));
  __m128i rounded = _mm_cvttps_epi32(_mm_add_ps(color, _mm_set1_ps(0.5f)));
  __m128i words = _mm_packs_epi32(rounded, rounded);
  return (u32)_mm_cvtsi128_si32(_mm_packus_epi16(words, words));
#else
  u32 out = 0; for (int sh = 0; sh < 32; sh += 8) { float a = (float)((c00 >> sh) & 255) * (1 - ax) + (float)((c10 >> sh) & 255) * ax, b = (float)((c01 >> sh) & 255) * (1 - ax) + (float)((c11 >> sh) & 255) * ax; out |= (u32)(a * (1 - ay) + b * ay + 0.5f) << sh; }
  return out;
#endif
}

// ---- vertices ----
typedef struct { float x, y, z, w; float u, v; float r, g, b, a; float nx, ny, nz; float fog; int has_color; } Vtx;   // screen-space x,y,z after transform; w = clip w (or 1)
static int tsize(int fmt) { return fmt == 1 ? 1 : fmt == 2 ? 2 : fmt == 3 ? 4 : 0; }
static int align_up(int v, int a) { return a > 1 ? (v + a - 1) & ~(a - 1) : v; }
typedef struct { int tc, col, nrm, pos, wgt, idx, nweights, morph, through; int size; int off_w, off_tc, off_col, off_n, off_pos; } VType;
static void vtype_parse(u32 vt, VType* o) {
  o->tc = vt & 3; o->col = (vt >> 2) & 7; o->nrm = (vt >> 5) & 3; o->pos = (vt >> 7) & 3; o->wgt = (vt >> 9) & 3; o->idx = (vt >> 11) & 3;
  o->nweights = (int)((vt >> 14) & 7) + 1; o->morph = (int)((vt >> 18) & 7) + 1; o->through = (vt >> 23) & 1; if (!o->wgt) o->nweights = 0;
  int off = 0, maxa = 1; o->off_w = o->off_tc = o->off_col = o->off_n = o->off_pos = -1;
  if (o->wgt) { int a = tsize(o->wgt); off = align_up(off, a); o->off_w = off; off += a * o->nweights; if (a > maxa) maxa = a; }
  if (o->tc) { int a = tsize(o->tc); off = align_up(off, a); o->off_tc = off; off += a * 2; if (a > maxa) maxa = a; }
  if (o->col) { int a = o->col == 7 ? 4 : 2; off = align_up(off, a); o->off_col = off; off += a; if (a > maxa) maxa = a; }
  if (o->nrm) { int a = tsize(o->nrm); off = align_up(off, a); o->off_n = off; off += a * 3; if (a > maxa) maxa = a; }
  if (o->pos) { int a = tsize(o->pos); off = align_up(off, a); o->off_pos = off; off += a * 3; if (a > maxa) maxa = a; }
  o->size = align_up(off, maxa);
}

static float rd_pos(u32 a, int fmt, int through) {
  switch (fmt) { case 1: return through ? (float)(s8)LD8(a) : (float)(s8)LD8(a) / 128.f; case 2: return through ? (float)(s16)LD16(a) : (float)(s16)LD16(a) / 32768.f;
    case 3: { u32 v = LD32(a); float f; memcpy(&f, &v, 4); return f; } default: return 0; }
}
static float rd_tc(u32 a, int fmt, int through) {
  switch (fmt) { case 1: return through ? (float)LD8(a) : (float)LD8(a) / 128.f; case 2: return through ? (float)LD16(a) : (float)LD16(a) / 32768.f;
    case 3: { u32 v = LD32(a); float f; memcpy(&f, &v, 4); return f; } default: return 0; }
}
static float rd_nrm(u32 a, int fmt) { switch (fmt) { case 1: return (float)(s8)LD8(a) / 127.f; case 2: return (float)(s16)LD16(a) / 32767.f; case 3: { u32 v = LD32(a); float f; memcpy(&f, &v, 4); return f; } default: return 0; } }
static float rd_wgt(u32 a, int fmt) { switch (fmt) { case 1: return (float)LD8(a) / 128.f; case 2: return (float)LD16(a) / 32768.f; case 3: { u32 v = LD32(a); float f; memcpy(&f, &v, 4); return f; } default: return 0; } }
static void mul34(const float* m, float x, float y, float z, float* o) { o[0] = m[0] * x + m[3] * y + m[6] * z + m[9]; o[1] = m[1] * x + m[4] * y + m[7] * z + m[10]; o[2] = m[2] * x + m[5] * y + m[8] * z + m[11]; }

// PSP fixed-function lighting (vertex stage): colour = emissive + ambient light * material ambient + sum over enabled lights of
// (light ambient * material ambient + light diffuse * material diffuse * max(N.L, 0) * attenuation * spot). Specular is not modelled.
static void rgb24(u32 c, float* o) { o[0] = (float)(c & 255) / 255.f; o[1] = (float)((c >> 8) & 255) / 255.f; o[2] = (float)((c >> 16) & 255) / 255.f; }
static void light_vertex(GeState* s, Vtx* v, const float* wpos, float lnx, float lny, float lnz) {
  u32 cmat = R(0x53) & 7; int vc = v->has_color; float vcol[4] = { v->r, v->g, v->b, v->a };
  float amb[3], dif[3], emi[3], lamb[3]; rgb24(R(0x55), amb); rgb24(R(0x56), dif); rgb24(R(0x54), emi); rgb24(R(0x5c), lamb);
  float amba = (float)(R(0x58) & 255) / 255.f, ala = (float)(R(0x5d) & 255) / 255.f;
  if (vc && (cmat & 1)) { amb[0] = vcol[0]; amb[1] = vcol[1]; amb[2] = vcol[2]; amba = vcol[3]; }
  if (vc && (cmat & 2)) { dif[0] = vcol[0]; dif[1] = vcol[1]; dif[2] = vcol[2]; }
  float nx = g_world[0] * lnx + g_world[3] * lny + g_world[6] * lnz, ny = g_world[1] * lnx + g_world[4] * lny + g_world[7] * lnz, nz = g_world[2] * lnx + g_world[5] * lny + g_world[8] * lnz;
  float nl = sqrtf(nx * nx + ny * ny + nz * nz); if (nl > 1e-12f) { nx /= nl; ny /= nl; nz /= nl; }
  float out[3]; for (int i = 0; i < 3; i++) out[i] = emi[i] + lamb[i] * amb[i];
  for (int l = 0; l < 4; l++) { if (!(R(0x18 + (u32)l) & 1)) continue;
    u32 kind = (R(0x5f + (u32)l) >> 8) & 3; float lp[3] = { fbits(R(0x63 + 3 * (u32)l)), fbits(R(0x64 + 3 * (u32)l)), fbits(R(0x65 + 3 * (u32)l)) };
    float tl[3], att = 1.f;
    if (kind == 0) { tl[0] = lp[0]; tl[1] = lp[1]; tl[2] = lp[2]; }                      // directional: the position register is the direction towards the light
    else { tl[0] = lp[0] - wpos[0]; tl[1] = lp[1] - wpos[1]; tl[2] = lp[2] - wpos[2];
      float d = sqrtf(tl[0] * tl[0] + tl[1] * tl[1] + tl[2] * tl[2]);
      float k0 = fbits(R(0x7b + 3 * (u32)l)), k1 = fbits(R(0x7c + 3 * (u32)l)), k2 = fbits(R(0x7d + 3 * (u32)l)); float den = k0 + k1 * d + k2 * d * d; att = den > 1e-6f ? 1.f / den : 1.f; if (att > 1.f) att = 1.f; }
    float ll = sqrtf(tl[0] * tl[0] + tl[1] * tl[1] + tl[2] * tl[2]); if (ll > 1e-12f) { tl[0] /= ll; tl[1] /= ll; tl[2] /= ll; }
    if (kind == 2) { float sd[3] = { fbits(R(0x6f + 3 * (u32)l)), fbits(R(0x70 + 3 * (u32)l)), fbits(R(0x71 + 3 * (u32)l)) }; float sl = sqrtf(sd[0] * sd[0] + sd[1] * sd[1] + sd[2] * sd[2]); if (sl > 1e-12f) { sd[0] /= sl; sd[1] /= sl; sd[2] /= sl; }
      float cs = -(tl[0] * sd[0] + tl[1] * sd[1] + tl[2] * sd[2]), cut = fbits(R(0x8b + (u32)l)), ex = fbits(R(0x87 + (u32)l)); att *= cs >= cut && cs > 0 ? (ex > 0 ? powf(cs, ex) : 1.f) : 0.f; }
    float dn = nx * tl[0] + ny * tl[1] + nz * tl[2]; if (dn < 0) dn = 0;
    float la[3], ld[3]; rgb24(R(0x8f + 3 * (u32)l), la); rgb24(R(0x90 + 3 * (u32)l), ld);
    for (int i = 0; i < 3; i++) out[i] += la[i] * amb[i] + ld[i] * dif[i] * dn * att; }
  v->r = out[0] > 1.f ? 1.f : out[0]; v->g = out[1] > 1.f ? 1.f : out[1]; v->b = out[2] > 1.f ? 1.f : out[2];
  float a = ala * amba; v->a = a > 1.f ? 1.f : a; v->has_color = 1;
}

static void decode_vertex(GeState* s, const VType* vt, u32 a, Vtx* v) {
  memset(v, 0, sizeof *v); v->a = v->r = v->g = v->b = v->fog = 1.f; float px = 0, py = 0, pz = 0; float wnx = 0, wny = 0, wnz = 0;
  if (vt->off_pos >= 0) { u32 o = a + (u32)vt->off_pos, st = (u32)tsize(vt->pos); px = rd_pos(o, vt->pos, vt->through); py = rd_pos(o + st, vt->pos, vt->through); pz = rd_pos(o + 2 * st, vt->pos, vt->through);
    if (vt->through && vt->pos == 2) { px = (float)(s16)LD16(o); py = (float)(s16)LD16(o + st); pz = (float)LD16(o + 2 * st); } }
  if (vt->off_n >= 0) { u32 o = a + (u32)vt->off_n, st = (u32)tsize(vt->nrm); wnx = rd_nrm(o, vt->nrm); wny = rd_nrm(o + st, vt->nrm); wnz = rd_nrm(o + 2 * st, vt->nrm); }
  if (vt->off_tc >= 0) { u32 o = a + (u32)vt->off_tc, st = (u32)tsize(vt->tc); v->u = rd_tc(o, vt->tc, vt->through); v->v = rd_tc(o + st, vt->tc, vt->through); }
  if (vt->off_col >= 0) { u32 o = a + (u32)vt->off_col; v->has_color = 1;
    switch (vt->col) { case 4: { u32 c = c565(LD16(o)); v->r = (c & 255) / 255.f; v->g = ((c >> 8) & 255) / 255.f; v->b = ((c >> 16) & 255) / 255.f; v->a = 1; break; }
      case 5: { u32 c = c5551(LD16(o)); v->r = (c & 255) / 255.f; v->g = ((c >> 8) & 255) / 255.f; v->b = ((c >> 16) & 255) / 255.f; v->a = (c >> 24) / 255.f; break; }
      case 6: { u32 c = c4444(LD16(o)); v->r = (c & 255) / 255.f; v->g = ((c >> 8) & 255) / 255.f; v->b = ((c >> 16) & 255) / 255.f; v->a = (c >> 24) / 255.f; break; }
      default: { u32 c = LD32(o); v->r = (c & 255) / 255.f; v->g = ((c >> 8) & 255) / 255.f; v->b = ((c >> 16) & 255) / 255.f; v->a = (c >> 24) / 255.f; break; } } }
  if (vt->through) { v->x = px; v->y = py; v->z = pz; v->w = 1.f; return; }
  // skinning
  float lx = px, ly = py, lz = pz, lnx = wnx, lny = wny, lnz = wnz;
  if (vt->off_w >= 0) { float sx = 0, sy = 0, sz = 0, nx = 0, ny = 0, nz = 0; u32 o = a + (u32)vt->off_w, st = (u32)tsize(vt->wgt);
    for (int i = 0; i < vt->nweights && i < 8; i++) { float w = rd_wgt(o + (u32)i * st, vt->wgt); if (w == 0) continue; float t[3]; mul34(g_bone[i], px, py, pz, t); sx += w * t[0]; sy += w * t[1]; sz += w * t[2];
      const float* m = g_bone[i]; nx += w * (m[0] * wnx + m[3] * wny + m[6] * wnz); ny += w * (m[1] * wnx + m[4] * wny + m[7] * wnz); nz += w * (m[2] * wnx + m[5] * wny + m[8] * wnz); }
    lx = sx; ly = sy; lz = sz; lnx = nx; lny = ny; lnz = nz; }
  float wp[3], vp[3]; mul34(g_world, lx, ly, lz, wp); mul34(g_view, wp[0], wp[1], wp[2], vp);
  const float* P = g_proj; float cx = P[0] * vp[0] + P[4] * vp[1] + P[8] * vp[2] + P[12], cy = P[1] * vp[0] + P[5] * vp[1] + P[9] * vp[2] + P[13],
    cz = P[2] * vp[0] + P[6] * vp[1] + P[10] * vp[2] + P[14], cw = P[3] * vp[0] + P[7] * vp[1] + P[11] * vp[2] + P[15];
  if (R(0x1f) & 1) v->fog = (vp[2] + fbits(R(0xcd))) * fbits(R(0xce));   // 1 = clear, 0 = fully fogged
  v->x = cx; v->y = cy; v->z = cz; v->w = cw; v->nx = lnx; v->ny = lny; v->nz = lnz;
  if (R(0x17) & 1) light_vertex(s, v, wp, lnx, lny, lnz);
  { u32 tmode = R(0xc0) & 3; float su = fbits(R(0x48)), sv = fbits(R(0x49)), ou = fbits(R(0x4a)), ov = fbits(R(0x4b));
    if (tmode == 0) { v->u = v->u * su + ou; v->v = v->v * sv + ov; }
    else if (tmode == 1) {
      // TMAPMODE selects which vertex attribute feeds the texture matrix.
      float t[3];
      switch ((R(0xc0) >> 8) & 3) {
        case 0: mul34(g_tgen, lx, ly, lz, t); break;
        case 1: mul34(g_tgen, v->u, v->v, 0.f, t); break;
        case 2: {
          float n = sqrtf(lnx * lnx + lny * lny + lnz * lnz);
          if (n > 0) { lnx /= n; lny /= n; lnz /= n; }
          mul34(g_tgen, lnx, lny, lnz, t);
          break;
        }
        default: mul34(g_tgen, lnx, lny, lnz, t); break;
      }
      v->u = t[0]; v->v = t[1];
    }
    else if (tmode == 2) { float nl = sqrtf(lnx * lnx + lny * lny + lnz * lnz); if (nl > 0) { lnx /= nl; lny /= nl; } v->u = lnx * 0.5f + 0.5f; v->v = lny * 0.5f + 0.5f; } }
}

// ---- rasterization ----
typedef struct { u32 fb, fbstride, depth, depthstride; int fmt; int sx1, sy1, sx2, sy2; } Surf;
#define DIRTY_TILE 16
#define DIRTY_COLS 30
#define DIRTY_ROWS 17
#define DIRTY_COUNT (DIRTY_COLS*DIRTY_ROWS)
typedef struct { u32 fb,depth; int used,all; u8 tiles[DIRTY_COUNT]; } DirtySurface;
static DirtySurface dirty_surfaces[4];
static unsigned dirty_next;
static int g_requested_render_scale=1;
void ge_set_render_scale(int scale) {
  if (scale<1) scale=1; if (scale>4) scale=4;
  __atomic_store_n(&g_requested_render_scale,scale,__ATOMIC_RELEASE);
}
int ge_get_render_scale(void) { return __atomic_load_n(&g_requested_render_scale,__ATOMIC_ACQUIRE); }
static DirtySurface* dirty_surface(u32 fb,u32 depth,int create) {
  for (unsigned i=0;i<sizeof dirty_surfaces/sizeof *dirty_surfaces;i++)
    if (dirty_surfaces[i].used && dirty_surfaces[i].fb==fb && dirty_surfaces[i].depth==depth) return &dirty_surfaces[i];
  if (!create) return NULL;
  DirtySurface* d=&dirty_surfaces[dirty_next++%(sizeof dirty_surfaces/sizeof *dirty_surfaces)];
  memset(d,0,sizeof *d); d->fb=fb; d->depth=depth; d->used=1; return d;
}
void ge_mark_dirty_all(u32 fb,u32 depth) { DirtySurface* d=dirty_surface(fb,depth,1); d->all=1; }
void ge_mark_dirty_rect(u32 fb,u32 depth,int x0,int y0,int x1,int y1) {
  if (x1<0 || y1<0 || x0>=480 || y0>=272) return;
  if (x0<0) x0=0; if (y0<0) y0=0; if (x1>479) x1=479; if (y1>271) y1=271;
  if (x0>x1 || y0>y1) return;
  DirtySurface* d=dirty_surface(fb,depth,1);
  for (int y=y0/DIRTY_TILE;y<=y1/DIRTY_TILE;y++) for (int x=x0/DIRTY_TILE;x<=x1/DIRTY_TILE;x++) d->tiles[y*DIRTY_COLS+x]=1;
}
void ge_take_dirty_tiles(u32 fb,u32 depth,u8* tiles) {
  DirtySurface* d=dirty_surface(fb,depth,0); memset(tiles,0,DIRTY_COUNT);
  if (!d) return;
  if (d->all) memset(tiles,1,DIRTY_COUNT); else memcpy(tiles,d->tiles,DIRTY_COUNT);
  d->all=0; memset(d->tiles,0,sizeof d->tiles);
}
static Surf surf_get(GeState* s) {
  Surf f; f.fb = vram_fix(((R(0x9d) & 0xff0000u) << 8) | (R(0x9c) & 0xffffffu)); f.fbstride = R(0x9d) & 0x7ff; f.fmt = (int)(R(0xd2) & 3);
  f.depth = vram_fix(((R(0x9f) & 0xff0000u) << 8) | (R(0x9e) & 0xffffffu)); f.depthstride = R(0x9f) & 0x7ff;
  f.sx1 = (int)(R(0xd4) & 0x3ff); f.sy1 = (int)((R(0xd4) >> 10) & 0x3ff); f.sx2 = (int)(R(0xd5) & 0x3ff); f.sy2 = (int)((R(0xd5) >> 10) & 0x3ff); return f;
}
static int test_func(int fn, u32 a, u32 b) { switch (fn) { case 0: return 0; case 1: return 1; case 2: return a == b; case 3: return a != b; case 4: return a < b; case 5: return a <= b; case 6: return a > b; default: return a >= b; } }
static float blend_factor_f(int f, float sa, float da, float fixc, int is_src, float sc, float dc) {   // returns factor for one channel
  switch (f) { case 0: return is_src ? dc : sc; case 1: return 1.f - (is_src ? dc : sc); case 2: return sa; case 3: return 1.f - sa; case 4: return da; case 5: return 1.f - da;
    case 6: return 2 * sa > 1 ? 1 : 2 * sa; case 7: return 1 - (2 * sa > 1 ? 1 : 2 * sa); case 8: return 2 * da > 1 ? 1 : 2 * da; case 9: return 1 - (2 * da > 1 ? 1 : 2 * da); default: return fixc; }
}
// The alpha channel of the framebuffer is the stencil buffer. Drawing only changes it through stencil operations.
static u32 stencil_op(int op, u32 ref, u32 old, int fmt) {
  u32 step = fmt == 2 ? 17 : fmt == 1 ? 255 : 1;
  switch (op) { case 1: return 0; case 2: return ref; case 3: return ~old & 255; case 4: return old + step > 255 ? 255 : old + step; case 5: return old < step ? 0 : old - step; default: return old; }
}
static void store_pixel(GeState* s, const Surf* f, u32 caddr, u32 dst, u32 color) {
  u32 mask = (R(0xe8) & 0xffffff) | ((R(0xe9) & 255) << 24);
  color = (color & ~mask) | (dst & mask);
  if (f->fmt == 3) ST32(caddr, color); else ST16(caddr, pack(color, f->fmt));
}
static _Thread_local unsigned long g_px_try, g_px_ok, g_rej_scis, g_rej_at, g_rej_z;
static void put_pixel(GeState* s, const Surf* f, int x, int y, float z, float r, float g, float b, float a, float fu, float fv, float fog) {
  g_px_try++;
  if (x < f->sx1 || x > f->sx2 || y < f->sy1 || y > f->sy2) { g_rej_scis++; return; }
  u32 daddr = f->depth + ((u32)y * f->depthstride + (u32)x) * 2; int zi = (int)(z + 0.5f); if (zi < 0) zi = 0; if (zi > 65535) zi = 65535;
  // A failed depth test has no side effects unless it feeds a stencil operation.
  int stencil = R(0x24) & 1, sops = R(0xdd), late_depth = stencil && ((sops >> 8) & 7);
  if ((R(0x23) & 1) && !late_depth) { u32 dz = LD16(daddr); if (!test_func((int)(R(0xde) & 7), (u32)zi, dz)) { g_rej_z++; return; } }
  // texture + color
  if ((R(0x1e) & 1) && g_tex_valid) {
    u32 t = tex_sample(s, fu, fv); float tr = (t & 255) / 255.f, tg = ((t >> 8) & 255) / 255.f, tb = ((t >> 16) & 255) / 255.f, ta = (t >> 24) / 255.f;
    u32 fn = R(0xc9) & 7, ua = (R(0xc9) >> 8) & 1, dbl = (R(0xc9) >> 16) & 1; u32 env = R(0xca); float er = (env & 255) / 255.f, eg = ((env >> 8) & 255) / 255.f, eb = ((env >> 16) & 255) / 255.f;
    switch (fn) { case 0: r *= tr; g *= tg; b *= tb; if (ua) a *= ta; break;
      case 1: if (ua) { r = tr * ta + r * (1 - ta); g = tg * ta + g * (1 - ta); b = tb * ta + b * (1 - ta); } else { r = tr; g = tg; b = tb; } break;
      case 2: r = r * (1 - tr) + er * tr; g = g * (1 - tg) + eg * tg; b = b * (1 - tb) + eb * tb; if (ua) a *= ta; break;
      case 3: r = tr; g = tg; b = tb; if (ua) a = ta; break;
      default: r += tr; g += tg; b += tb; if (ua) a *= ta; break; }
    if (dbl) { r *= 2; g *= 2; b *= 2; } }
  if (r > 1) r = 1; if (g > 1) g = 1; if (b > 1) b = 1; if (a > 1) a = 1; if (r < 0) r = 0; if (g < 0) g = 0; if (b < 0) b = 0; if (a < 0) a = 0;
  if (R(0x22) & 1) { u32 at = R(0xdb), ref = (at >> 8) & 255, mask = (at >> 16) & 255; u32 av = (u32)(a * 255.f + 0.5f); if (!test_func((int)(at & 7), av & mask, ref & mask)) { g_rej_at++; return; } }
  if ((R(0x1f) & 1) && fog < 1.f) { float k = fog > 0 ? fog : 0, fc[3]; rgb24(R(0xcf), fc); r = fc[0] + (r - fc[0]) * k; g = fc[1] + (g - fc[1]) * k; b = fc[2] + (b - fc[2]) * k; }
  u32 caddr = f->fb + ((u32)y * f->fbstride + (u32)x) * (f->fmt == 3 ? 4u : 2u);
  u32 dst = f->fmt == 3 ? LD32(caddr) : conv(LD16(caddr), f->fmt);
  u32 salpha = dst >> 24;
  if (stencil) {
    u32 sref = (R(0xdc) >> 8) & 255, smask = (R(0xdc) >> 16) & 255; int fail = -1;
    if (!test_func((int)(R(0xdc) & 7), sref & smask, salpha & smask)) fail = sops & 7;
    else if (late_depth && (R(0x23) & 1) && !test_func((int)(R(0xde) & 7), (u32)zi, LD16(daddr))) fail = (sops >> 8) & 7;
    if (fail >= 0) { store_pixel(s, f, caddr, dst, (dst & 0xffffff) | (stencil_op(fail, sref, salpha, f->fmt) << 24)); return; }
    salpha = stencil_op((sops >> 16) & 7, sref, salpha, f->fmt);
  }
  float dr = (dst & 255) / 255.f, dg = ((dst >> 8) & 255) / 255.f, db = ((dst >> 16) & 255) / 255.f, da = (dst >> 24) / 255.f;
  if (R(0x21) & 1) { u32 bm = R(0xdf); int sf = (int)(bm & 15), df = (int)((bm >> 4) & 15), eq = (int)((bm >> 8) & 7); u32 fa = R(0xe0), fb = R(0xe1);
    float fxs[3] = { (fa & 255) / 255.f, ((fa >> 8) & 255) / 255.f, ((fa >> 16) & 255) / 255.f }, fxd[3] = { (fb & 255) / 255.f, ((fb >> 8) & 255) / 255.f, ((fb >> 16) & 255) / 255.f };
    float sc[3] = { r, g, b }, dc[3] = { dr, dg, db }, o[3];
    for (int i = 0; i < 3; i++) { float sfac = blend_factor_f(sf, a, da, fxs[i], 1, sc[i], dc[i]), dfac = blend_factor_f(df, a, da, fxd[i], 0, sc[i], dc[i]); float S = sc[i] * sfac, D = dc[i] * dfac;
      switch (eq) { case 0: o[i] = S + D; break; case 1: o[i] = S - D; break; case 2: o[i] = D - S; break; case 3: o[i] = S < D ? S : D; break; case 4: o[i] = S > D ? S : D; break; default: o[i] = fabsf(S - D); break; }
      if (o[i] > 1) o[i] = 1; if (o[i] < 0) o[i] = 0; }
    r = o[0]; g = o[1]; b = o[2]; }
  u32 out = (u32)(r * 255.f + 0.5f) | ((u32)(g * 255.f + 0.5f) << 8) | ((u32)(b * 255.f + 0.5f) << 16) | (salpha << 24);
  g_px_ok++;
  store_pixel(s, f, caddr, dst, out);
  if (!(R(0xe7) & 1) && (R(0x23) & 1)) ST16(daddr, (u16)zi);
}
// A batch contains triangles from one PRIM. The GE thread owns the command
// state and waits for all rows before advancing the list or changing textures.
enum { LANES = 4, MAX_TRIANGLES = 512 };
typedef struct {
  Vtx a, b, c;
  int x0, x1, y0, y1, through;
  float area;
} Triangle;
static Triangle batch[MAX_TRIANGLES];
static int triangle_count;
static unsigned pixel_bounds;

static void draw_rows(GeState* s, const Surf* f, int lane, int step) {
  for (int i = 0; i < triangle_count; i++) {
    const Triangle* t = &batch[i];
    const Vtx *a = &t->a, *b = &t->b, *c = &t->c;
    int x0 = t->x0, x1 = t->x1, y1 = t->y1, through = t->through;
    int y0 = t->y0 + ((lane - t->y0) & (step - 1));
    float area = t->area;
    float inv = 1.f / area; int flat = !(R(0x50) & 1);
    float ia = through ? 1.f : 1.f / a->w, ib = through ? 1.f : 1.f / b->w, ic = through ? 1.f : 1.f / c->w;
    for (int y = y0; y <= y1; y += step) for (int x = x0; x <= x1; x++) {
      float px = (float)x + 0.5f, py = (float)y + 0.5f;
      float w0 = ((b->x - px) * (c->y - py) - (b->y - py) * (c->x - px)) * inv, w1 = ((c->x - px) * (a->y - py) - (c->y - py) * (a->x - px)) * inv, w2 = 1.f - w0 - w1;
      if (w0 < -1e-6f || w1 < -1e-6f || w2 < -1e-6f) continue;
      float pw0 = w0 * ia, pw1 = w1 * ib, pw2 = w2 * ic, ps = pw0 + pw1 + pw2; if (ps == 0) continue; pw0 /= ps; pw1 /= ps; pw2 /= ps;
      const Vtx* cv = flat ? c : NULL;   // flat shading takes the last (provoking) vertex colour
      float r = cv ? cv->r : pw0 * a->r + pw1 * b->r + pw2 * c->r, g = cv ? cv->g : pw0 * a->g + pw1 * b->g + pw2 * c->g, bl = cv ? cv->b : pw0 * a->b + pw1 * b->b + pw2 * c->b, al = cv ? cv->a : pw0 * a->a + pw1 * b->a + pw2 * c->a;
      float u = pw0 * a->u + pw1 * b->u + pw2 * c->u, v = pw0 * a->v + pw1 * b->v + pw2 * c->v, z = w0 * a->z + w1 * b->z + w2 * c->z;
      if (through) { u /= (float)g_tex.w; v /= (float)g_tex.h; }
      put_pixel(s, f, x, y, z, r, g, bl, al, u, v, pw0 * a->fog + pw1 * b->fog + pw2 * c->fog);
    }
  }
}

typedef struct { Vtx a, b; int x0, x1, y0, y1, through; float du, dv; } Rect;
static Rect rect;
static void draw_rect_rows(GeState* s, const Surf* f, int lane, int step) {
  const Rect* q = &rect; const Vtx *a = &q->a, *b = &q->b;
  for (int y = q->y0 + ((lane - q->y0) & (step - 1)); y <= q->y1; y += step) for (int x = q->x0; x <= q->x1; x++) {
    float u = a->u + ((float)x + 0.5f - a->x) * q->du, v = a->v + ((float)y + 0.5f - a->y) * q->dv; if (q->through) { u /= (float)g_tex.w; v /= (float)g_tex.h; }
    put_pixel(s, f, x, y, b->z, b->r, b->g, b->b, b->a, u, v, b->fog); }
}

typedef void RowJob(GeState* s, const Surf* f, int lane, int step);
#ifndef RTV_FTRACE
static RowJob* row_job;
static pthread_mutex_t row_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t row_start = PTHREAD_COND_INITIALIZER;
static pthread_cond_t row_done = PTHREAD_COND_INITIALIZER;
static unsigned generation;
static int workers, pending;
static GeState* row_state;
static const Surf* row_surface;

static void* row_worker(void* arg) {
  int lane = (int)(intptr_t)arg;
  unsigned seen = 0;
  pthread_mutex_lock(&row_lock);
  for (;;) {
    while (seen == generation) pthread_cond_wait(&row_start, &row_lock);
    seen = generation;
    pthread_mutex_unlock(&row_lock);
    row_job(row_state, row_surface, lane, LANES);
    pthread_mutex_lock(&row_lock);
    if (--pending == 0) pthread_cond_signal(&row_done);
  }
  return NULL;
}

static int independent_rows(GeState* s, const Surf* f) {
  // Keep framebuffer feedback, overlapping targets and unusual strides serial.
  u32 tex = GP(g_tex.addr), tex_end = tex + (g_tex.stride > g_tex.w ? g_tex.stride : g_tex.w) * g_tex.h * 4;
  int vram_tex = (R(0x1e) & 1) && tex < 0x08000000u;
  u32 width = f->sx2 + 1, height = f->sy2 + 1;
  u32 fb = GP(f->fb), depth = GP(f->depth);
  u32 fb_end = fb + height * f->fbstride * (f->fmt == 3 ? 4 : 2);
  if (width > f->fbstride || fb < 0x04000000 || fb_end > 0x04200000) return 0;
  if (vram_tex && tex < fb_end && tex_end > fb) return 0;
  if (!(R(0x23) & 1)) return 1;
  u32 depth_end = depth + height * f->depthstride * 2;
  if (vram_tex && tex < depth_end && tex_end > depth) return 0;
  return width <= f->depthstride && (depth_end <= fb || depth >= fb_end);
}

static int parallel_rows(GeState* s, const Surf* f, RowJob* job) {
  static int started;
  if (pixel_bounds < 4096 || !independent_rows(s, f) || debug_env.gedbg) return 0;
  if (!started) {
    started = 1;
    for (int lane = 1; lane < LANES; lane++) {
      pthread_t th;
      if (pthread_create(&th, NULL, row_worker, (void*)(intptr_t)lane)) break;
      pthread_detach(th);
      workers++;
    }
  }
  if (workers != LANES - 1) return 0;
  pthread_mutex_lock(&row_lock);
  row_job = job;
  row_state = s;
  row_surface = f;
  pending = workers;
  generation++;
  pthread_cond_broadcast(&row_start);
  pthread_mutex_unlock(&row_lock);
  job(s, f, 0, LANES);
  pthread_mutex_lock(&row_lock);
  while (pending) pthread_cond_wait(&row_done, &row_lock);
  pthread_mutex_unlock(&row_lock);
  return 1;
}
#endif

static void flush_triangles(GeState* s, const Surf* f) {
  if (!triangle_count) return;
#ifdef RTV_FTRACE
  draw_rows(s, f, 0, 1);
#else
  if (!parallel_rows(s, f, draw_rows)) draw_rows(s, f, 0, 1);
#endif
  triangle_count = 0;
  pixel_bounds = 0;
}

static void raster_tri(GeState* s, const Surf* f, const Vtx* a, const Vtx* b, const Vtx* c, int through) {
  float minx = fminf(a->x, fminf(b->x, c->x)), maxx = fmaxf(a->x, fmaxf(b->x, c->x)), miny = fminf(a->y, fminf(b->y, c->y)), maxy = fmaxf(a->y, fmaxf(b->y, c->y));
  int x0 = (int)floorf(minx), x1 = (int)ceilf(maxx), y0 = (int)floorf(miny), y1 = (int)ceilf(maxy);
  if (x0 < f->sx1) x0 = f->sx1; if (y0 < f->sy1) y0 = f->sy1; if (x1 > f->sx2) x1 = f->sx2; if (y1 > f->sy2) y1 = f->sy2; if (x0 > x1 || y0 > y1) return;
  float area = (b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x); if (area == 0) return;
  if (!through && (R(0x1d) & 1) && !debug_env.nocull) { int cw = area < 0; int cullmode = (int)(R(0x9b) & 1); if (cullmode == 0 ? !cw : cw) return; }   // cullmode 0 = cull counter-clockwise? see tuning note
  ge_mark_dirty_rect(f->fb,f->depth,x0,y0,x1,y1);
  batch[triangle_count++] = (Triangle){*a, *b, *c, x0, x1, y0, y1, through, area};
  pixel_bounds += (x1 - x0 + 1) * (y1 - y0 + 1);
  if (triangle_count == MAX_TRIANGLES) flush_triangles(s, f);
  g_stat_tris++;
}
static void to_screen(GeState* s, Vtx* v, int through) {
  if (through) return;
  float xs = fbits(R(0x42)), ys = fbits(R(0x43)), zs = fbits(R(0x44)), xc = fbits(R(0x45)), yc = fbits(R(0x46)), zc = fbits(R(0x47)); float ox = (float)(R(0x4c) & 0xffff) / 16.f, oy = (float)(R(0x4d) & 0xffff) / 16.f;
  float iw = 1.f / v->w; v->x = v->x * iw * xs + xc - ox; v->y = v->y * iw * ys + yc - oy; v->z = v->z * iw * zs + zc; }
// clip a triangle (clip space) against the near plane, emit 0..2 triangles through callback
static void draw_clipped_tri(GeState* s, const Surf* f, Vtx* a, Vtx* b, Vtx* c, int through) {
  if (through) { raster_tri(s, f, a, b, c, 1); return; }
  Vtx in[3] = { *a, *b, *c }, out[4]; int n = 0;
  for (int i = 0; i < 3; i++) { Vtx* p = &in[i]; Vtx* q = &in[(i + 1) % 3]; float dp = p->z + p->w, dq = q->z + q->w;
    if (dp >= 0) out[n++] = *p;
    if ((dp >= 0) != (dq >= 0)) { float t = dp / (dp - dq); Vtx m; m.x = p->x + (q->x - p->x) * t; m.y = p->y + (q->y - p->y) * t; m.z = p->z + (q->z - p->z) * t; m.w = p->w + (q->w - p->w) * t;
      m.u = p->u + (q->u - p->u) * t; m.v = p->v + (q->v - p->v) * t; m.r = p->r + (q->r - p->r) * t; m.g = p->g + (q->g - p->g) * t; m.b = p->b + (q->b - p->b) * t; m.a = p->a + (q->a - p->a) * t; m.fog = p->fog + (q->fog - p->fog) * t; m.has_color = p->has_color; m.nx = p->nx; m.ny = p->ny; m.nz = p->nz; out[n++] = m; } }
  if (n < 3) return;
  for (int i = 0; i < n; i++) if (out[i].w <= 1e-9f) return;
  for (int i = 0; i < n; i++) to_screen(s, &out[i], 0);
  raster_tri(s, f, &out[0], &out[1], &out[2], 0); if (n == 4) raster_tri(s, f, &out[0], &out[2], &out[3], 0);
}
static void fill_rect(GeState* s, const Surf* f, const Vtx* a, const Vtx* b, int through, int clear) {
  float x0 = fminf(a->x, b->x), x1 = fmaxf(a->x, b->x), y0 = fminf(a->y, b->y), y1 = fmaxf(a->y, b->y);
  // Include pixel centers on the top/left edges and exclude the bottom/right.
  int ix0 = (int)ceilf(x0 - 0.5f), ix1 = (int)ceilf(x1 - 0.5f) - 1, iy0 = (int)ceilf(y0 - 0.5f), iy1 = (int)ceilf(y1 - 0.5f) - 1;
  ge_mark_dirty_rect(f->fb,f->depth,ix0,iy0,ix1,iy1);
  if (clear) {
    u32 cm = R(0xd3); u32 col = (u32)(b->r * 255.f + 0.5f) | ((u32)(b->g * 255.f + 0.5f) << 8) | ((u32)(b->b * 255.f + 0.5f) << 16) | ((u32)(b->a * 255.f + 0.5f) << 24); int zi = (int)(b->z + 0.5f); if (zi < 0) zi = 0; if (zi > 65535) zi = 65535;
    u32 keep = ((cm & 0x100) ? 0 : 0xffffffu) | ((cm & 0x200) ? 0 : 0xff000000u);
    for (int y = iy0; y <= iy1; y++) for (int x = ix0; x <= ix1; x++) { if (x < f->sx1 || x > f->sx2 || y < f->sy1 || y > f->sy2) continue;
      if (keep != 0xffffffffu) { u32 ca = f->fb + ((u32)y * f->fbstride + (u32)x) * (f->fmt == 3 ? 4u : 2u); if (f->fmt == 3) ST32(ca, (col & ~keep) | (LD32(ca) & keep)); else ST16(ca, pack(keep ? (col & ~keep) | (conv(LD16(ca), f->fmt) & keep) : col, f->fmt)); }
      if (cm & 0x400) ST16(f->depth + ((u32)y * f->depthstride + (u32)x) * 2, (u16)zi); }
    return; }
  float du = (b->u - a->u) / (x1 - x0 > 0 ? (b->x - a->x) : 1.f), dv = (b->v - a->v) / (y1 - y0 > 0 ? (b->y - a->y) : 1.f);
  if (ix0 < f->sx1) ix0 = f->sx1; if (iy0 < f->sy1) iy0 = f->sy1;
  if (ix1 > f->sx2) ix1 = f->sx2; if (iy1 > f->sy2) iy1 = f->sy2;
  if (ix0 > ix1 || iy0 > iy1) return;
  rect = (Rect){*a, *b, ix0, ix1, iy0, iy1, through, du, dv};
  pixel_bounds = (unsigned)(ix1 - ix0 + 1) * (unsigned)(iy1 - iy0 + 1);
#ifndef RTV_FTRACE
  if (!parallel_rows(s, f, draw_rect_rows))
#endif
    draw_rect_rows(s, f, 0, 1);
  pixel_bounds = 0;
}
static void draw_line(GeState* s, const Surf* f, const Vtx* a, const Vtx* b) {
  int n = (int)fmaxf(fabsf(b->x - a->x), fabsf(b->y - a->y)) + 1; for (int i = 0; i <= n; i++) { float t = n ? (float)i / (float)n : 0; put_pixel(s, f, (int)(a->x + (b->x - a->x) * t), (int)(a->y + (b->y - a->y) * t), a->z + (b->z - a->z) * t, a->r + (b->r - a->r) * t, a->g + (b->g - a->g) * t, a->b + (b->b - a->b) * t, a->a + (b->a - a->a) * t, 0, 0, a->fog + (b->fog - a->fog) * t); } }

static void apply_color_defaults(GeState* s, Vtx* v) {
  if (!v->has_color) { u32 amb = R(0x5c), al = R(0x5d); v->r = (amb & 255) / 255.f; v->g = ((amb >> 8) & 255) / 255.f; v->b = ((amb >> 16) & 255) / 255.f; v->a = (al & 255) / 255.f; }
}
static int profiling=-1;
// Bumped whenever guest memory may have changed under cached textures.
static unsigned texture_epoch=1;
void ge_begin_list(void) { texture_epoch++; if (!debug_env.ready) debug_env_init(); }
// Host time in each render stage, aggregated over 60 display intervals.
static struct {
  u64 cpu_us,gl_us,sync_us,present_us,decode_us;
  unsigned cpu,gl,sync;
} perf;
#include "ge_gl.inc"
// RTV_GE_AUDIT=1: log the first draw that uses each GE feature the renderer does not implement.
static void audit(GeState* s, const VType* vt, int clear) {
  static unsigned seen; unsigned now = 0;
  if (clear) return;
  if ((R(0x21) & 1) && (R(0x20) & 1)) now |= 1;
  if (R(0x27) & 1) now |= 4;
  if (R(0x28) & 1) now |= 8;
  if (vt->morph > 1) now |= 16;
  if ((R(0x1e) & 1) && ((R(0xc2) >> 16) & 7) && (R(0xc6) & 4) && (R(0xc8) & 3) == 2) now |= 32;
  if (!vt->through && (R(0x17) & 1)) for (u32 l = 0; l < 4; l++) if ((R(0x18 + l) & 1) && (R(0x5f + l) & 3)) now |= 64;
  if ((R(0x1e) & 1) && (1u << (R(0xb8) & 15)) > 512) now |= 128;
  static const char* const name[] = {"dither", "?", "colour-test", "logic-op", "morph", "mip-slope", "specular", "texture>512"};
  for (unsigned i = 0; i < 8; i++) if ((now & ~seen) >> i & 1)
    rtv_log("GEAUDIT %s frame=%u fog=%g/%g/%06x stencil=%06x/%06x ctest=%x/%06x/%06x logic=%x mip=%x/%x/%06x vt=%06x\n", name[i], g_present_count,
            fbits(R(0xcd)), fbits(R(0xce)), R(0xcf), R(0xdc), R(0xdd), R(0xd8), R(0xd9), R(0xda), R(0xe6), R(0xc2), R(0xc6), R(0xc8), R(0x12));
  seen |= now;
}
void ge_prim(GeState* s, u32 arg) {
  u32 type = (arg >> 16) & 7, count = arg & 0xffff; if (!count) return; VType vt; vtype_parse(R(0x12), &vt); if (vt.off_pos < 0) return;
  { static int pc = -1; if (pc < 0) pc = getenv("RTV_PRIMCNT") != NULL; if (pc) { extern unsigned g_present_count; static unsigned lastp, nd, no; Surf sf = surf_get(s); if (g_present_count != lastp) { if ((lastp >= 2290 && lastp <= 2330) || lastp % 20 == 0) rtv_log("PRIMCNT present=%u disp=%u off=%u\n", lastp, nd, no); lastp = g_present_count; nd = no = 0; } if (sf.fb == 0x04000000u || sf.fb == 0x04088000u) nd++; else no++; } }
  g_stat_prims++; if (debug_env.gedbg && g_stat_prims % 500 == 0) rtv_log("GESTAT prims=%lu tris=%lu try=%lu ok=%lu scis=%lu at=%lu z=%lu sc=%d,%d-%d,%d\n", g_stat_prims, g_stat_tris, g_px_try, g_px_ok, g_rej_scis, g_rej_at, g_rej_z, surf_get(s).sx1, surf_get(s).sy1, surf_get(s).sx2, surf_get(s).sy2);
  tex_setup(s); Surf f = surf_get(s); int through = vt.through, clear = R(0xd3) & 1;
  if (clear) { through = 1; }
  static int auditing = -1; if (auditing < 0) auditing = getenv("RTV_GE_AUDIT") != NULL; if (auditing) audit(s, &vt, clear);
  static Vtx vtx[70000]; if (count > 65535) count = 65535;
  if (debug_env.gedbg && g_present_count > (unsigned)atoi(debug_env.gedbg)) { static char seen[512][64]; static int ns; char key[64]; snprintf(key, sizeof key, "t%u v%06x tex%u f%d %ux%u s%u z%d cf%u", type, R(0x12), R(0x1e) & 1, g_tex.fmt, g_tex.w, g_tex.h, g_tex.stride, g_tex.swz, g_tex.clutfmt); int f = 0; for (int i = 0; i < ns; i++) if (!strcmp(seen[i], key)) f = 1; if (!f && ns < 512) { strcpy(seen[ns++], key); rtv_log("PRIMKIND %s addr=%08x fn=%x blend=%u/%08x at=%u/%08x count=%u first-vtx(raw)=%08x %08x %08x %08x\n", key, g_tex.addr, R(0xc9), R(0x21) & 1, R(0xdf), R(0x22) & 1, R(0xdb), arg & 0xffff, LD32(g_vaddr), LD32(g_vaddr + 4), LD32(g_vaddr + 8), LD32(g_vaddr + 12)); } }
  if (0) rtv_log("PRIM type=%u count=%u vtype=%06x base=%06x vaddr=%06x iaddr=%06x fb=%06x/%u fmt=%u thr=%d clear=%u tex=%u\n", type, count, R(0x12), R(0x10), R(0x01), R(0x02), R(0x9c), R(0x9d) & 0x7ff, R(0xd2) & 3, through, R(0xd3) & 1, R(0x1e) & 1);
  if (profiling<0) profiling=getenv("RTV_GE_PROFILE")!=NULL;
  u64 start=profiling ? now_us() : 0;
  static int direct=-1;
  if (direct<0) direct=!(getenv("RTV_CPU_VERTEX") || debug_env.step || debug_env.ltdbg);
  if (!through && direct && gpu_draw(s,&f,NULL,&vt,type,count)) {
    if (profiling) { perf.gl++; perf.gl_us+=now_us()-start; }
    return;
  }
  u32 vbase = g_vaddr, ibase = g_iaddr;
  if (vt.idx) gpu_access(ibase, count * tsize(vt.idx));
  else gpu_access(vbase, count * vt.size);
  for (u32 i = 0; i < count; i++) {
    u32 idx = i; if (vt.idx == 1) idx = LD8(ibase + i); else if (vt.idx == 2) idx = LD16(ibase + i * 2); else if (vt.idx == 3) idx = LD32(ibase + i * 4);
    u32 addr = vbase + idx * (u32)vt.size;
    if (vt.idx) gpu_access(addr, vt.size);
    decode_vertex(s, &vt, addr, &vtx[i]); apply_color_defaults(s, &vtx[i]); }
  if (clear && !vt.through) { /* clear rects are always issued in through mode, but tolerate transformed ones */ for (u32 i = 0; i < count; i++) to_screen(s, &vtx[i], 0); }
  if (!through) for (u32 i = 0; i < count; i++) { /* keep clip-space for clipping; screen conversion happens per clipped polygon */ }
  if (debug_env.step && g_present_count >= (unsigned)atoi(debug_env.step) && g_present_count < (unsigned)atoi(debug_env.step) + 3) { rtv_log("PRIM type=%u n=%u clear=%x tex=%u blend=%u/%08x at=%u/%08x zt=%u/%x zw=%u fn=%x fb=%08x cmask=%x/%x v0=%g,%g..%g,%g c=%g,%g,%g,%g\n", type, count, R(0xd3), R(0x1e) & 1, R(0x21) & 1, R(0xdf), R(0x22) & 1, R(0xdb), R(0x23) & 1, R(0xde), R(0xe7), R(0xc9), f.fb, R(0xe8), R(0xe9), vtx[0].x, vtx[0].y, vtx[count-1].x, vtx[count-1].y, vtx[count-1].r, vtx[count-1].g, vtx[count-1].b, vtx[count-1].a); if (type == 4) { rtv_log("STEPVP xs=%g ys=%g zs=%g xc=%g yc=%g zc=%g off=%u,%u\n", fbits(R(0x42)), fbits(R(0x43)), fbits(R(0x44)), fbits(R(0x45)), fbits(R(0x46)), fbits(R(0x47)), R(0x4c), R(0x4d)); for (int k = 0; k < 4; k++) rtv_log("  proj[%d]=%g %g %g %g\n", k, g_proj[k*4], g_proj[k*4+1], g_proj[k*4+2], g_proj[k*4+3]); for (u32 i = 0; i < 6; i++) rtv_log("  v%u clip=%g,%g,%g,%g\n", i, vtx[i].x, vtx[i].y, vtx[i].z, vtx[i].w); } if (0) for (u32 i = 0; i < count && i < 6; i++) rtv_log("STEP prim type=%u n=%u v%u xyz=%g,%g,%g uv=%g,%g rgba=%g,%g,%g,%g clear=%u fbaddr=%08x tex=%u\n", type, count, i, vtx[i].x, vtx[i].y, vtx[i].z, vtx[i].u, vtx[i].v, vtx[i].r, vtx[i].g, vtx[i].b, vtx[i].a, R(0xd3) & 1, f.fb, R(0x1e) & 1); }
  if (debug_env.ltdbg && g_present_count >= (unsigned)atoi(debug_env.ltdbg) && g_present_count < (unsigned)atoi(debug_env.ltdbg) + 2) { static unsigned lp; rtv_log("LT lte=%u l=%u%u%u%u cmat=%x emc=%06x amc=%06x dmc=%06x smc=%06x ama=%02x alc=%06x ala=%02x lmode=%u type=%x,%x,%x,%x vt=%06x n=%u shade=%u\n", R(0x17)&1, R(0x18)&1,R(0x19)&1,R(0x1a)&1,R(0x1b)&1, R(0x53)&7, R(0x54)&0xffffff, R(0x55)&0xffffff, R(0x56)&0xffffff, R(0x57)&0xffffff, R(0x58)&0xff, R(0x5c)&0xffffff, R(0x5d)&0xff, R(0x5e)&1, R(0x5f)&0xffff, R(0x60)&0xffff, R(0x61)&0xffff, R(0x62)&0xffff, R(0x12), count, R(0x50)&1); (void)lp;
    if (R(0x17)&1) for (int l = 0; l < 4; l++) if (R(0x18+l)&1) rtv_log("  L%d pos=%g,%g,%g dir=%g,%g,%g amb=%06x dif=%06x spc=%06x att=%g,%g,%g\n", l, fbits(R(0x63+3*l)), fbits(R(0x64+3*l)), fbits(R(0x65+3*l)), fbits(R(0x6f+3*l)), fbits(R(0x70+3*l)), fbits(R(0x71+3*l)), R(0x8f+3*l)&0xffffff, R(0x90+3*l)&0xffffff, R(0x91+3*l)&0xffffff, fbits(R(0x7b+3*l)), fbits(R(0x7c+3*l)), fbits(R(0x7d+3*l))); }
  if (debug_env.gedbg) { static int nd; if (nd++ < 12) for (u32 i = 0; i < count && i < 4; i++) rtv_log("  v%u xyzw=%g,%g,%g,%g uv=%g,%g rgba=%g,%g,%g,%g texfmt=%d %ux%u addr=%08x blend=%u/%08x atest=%u/%08x ztest=%u/%08x texfn=%08x\n", i, vtx[i].x, vtx[i].y, vtx[i].z, vtx[i].w, vtx[i].u, vtx[i].v, vtx[i].r, vtx[i].g, vtx[i].b, vtx[i].a, g_tex.fmt, g_tex.w, g_tex.h, g_tex.addr, R(0x21) & 1, R(0xdf), R(0x22) & 1, R(0xdb), R(0x23) & 1, R(0xde), R(0xc9)); }
  if (profiling) { u64 t=now_us(); perf.decode_us+=t-start; start=t; }
  if ((type==6 && R(0xd3)==0x401 && gpu_clear_depth(&f,vtx,count)) ||
      (!through && gpu_draw(s, &f, vtx, NULL, type, count))) {
    if (profiling) { perf.gl++; perf.gl_us+=now_us()-start; }
    return;
  }
  gpu_sync();
  if (profiling) start=now_us();
  switch (type) {
    case 0: for (u32 i = 0; i < count; i++) { Vtx v = vtx[i]; if (!through) { if (v.w <= 0) continue; to_screen(s, &v, 0); } ge_mark_dirty_rect(f.fb,f.depth,(int)v.x,(int)v.y,(int)v.x,(int)v.y); put_pixel(s, &f, (int)v.x, (int)v.y, v.z, v.r, v.g, v.b, v.a, 0, 0, v.fog); } break;
    case 1: case 2: { u32 step = type == 1 ? 2 : 1; for (u32 i = 0; i + 1 < count; i += step) { Vtx a = vtx[i], b = vtx[i + 1]; if (!through) { if (a.w <= 0 || b.w <= 0) continue; to_screen(s, &a, 0); to_screen(s, &b, 0); } ge_mark_dirty_rect(f.fb,f.depth,(int)fminf(a.x,b.x),(int)fminf(a.y,b.y),(int)fmaxf(a.x,b.x),(int)fmaxf(a.y,b.y)); draw_line(s, &f, &a, &b); } break; }
    case 3: for (u32 i = 0; i + 2 < count; i += 3) { Vtx a = vtx[i], b = vtx[i + 1], c = vtx[i + 2]; draw_clipped_tri(s, &f, &a, &b, &c, through); } break;
    case 4: for (u32 i = 0; i + 2 < count; i++) { Vtx a = vtx[i], b = vtx[i + 1], c = vtx[i + 2]; if (i & 1) { Vtx t = a; a = b; b = t; } draw_clipped_tri(s, &f, &a, &b, &c, through); } break;
    case 5: for (u32 i = 1; i + 1 < count; i++) { Vtx a = vtx[0], b = vtx[i], c = vtx[i + 1]; draw_clipped_tri(s, &f, &a, &b, &c, through); } break;
    case 6: for (u32 i = 0; i + 1 < count; i += 2) { Vtx a = vtx[i], b = vtx[i + 1]; if (!through) { if (a.w <= 0 || b.w <= 0) continue; to_screen(s, &a, 0); to_screen(s, &b, 0); } fill_rect(s, &f, &a, &b, through, clear); } break;
    default: break;
  }
  flush_triangles(s, &f);
  if (profiling) {
    u64 cost=now_us()-start;
    perf.cpu++; perf.cpu_us+=cost;
    if (g_present_count%300==0)
      rtv_log("GE fallback frame=%u us=%u type=%u n=%u through=%d clear=%x tex=%d %08x %ux%u fn=%x blend=%x/%06x/%06x "
              "mask=%x/%x atest=%x/%x z=%x/%x fb=%x %08x/%u scissor=%d,%d-%d,%d shade=%x mip=%x\n",
              g_present_count,(unsigned)cost,type,count,through,R(0xd3),g_tex.fmt,g_tex.addr,g_tex.w,g_tex.h,R(0xc9),
              (R(0x21)&1) ? R(0xdf) : 0xfff,R(0xe0),R(0xe1),R(0xe8),R(0xe9),R(0x22)&1,R(0xdb),R(0x23)&1,R(0xde),
              f.fmt,f.fb,f.fbstride,f.sx1,f.sy1,f.sx2,f.sy2,R(0x50),R(0xc2));
  }
}
void ge_bezier_spline(GeState* s, u32 cmd, u32 arg) {
  static int warned; (void)s;
  if (!warned++) rtv_log("GE: curved surface command %02x (%06x) is not implemented\n", cmd, arg);
}
void ge_transfer(GeState* s) {   // TRXKICK: block copy between guest buffers
  u32 src = vram_fix(((R(0xb3) & 0xff0000u) << 8) | (R(0xb2) & 0xffffffu)), sw = R(0xb3) & 0x7ff, dst = vram_fix(((R(0xb5) & 0xff0000u) << 8) | (R(0xb4) & 0xffffffu)), dw = R(0xb5) & 0x7ff;
  u32 sx = R(0xeb) & 0x3ff, sy = (R(0xeb) >> 10) & 0x3ff, dx = R(0xec) & 0x3ff, dy = (R(0xec) >> 10) & 0x3ff, w = (R(0xee) & 0x3ff) + 1, h = ((R(0xee) >> 10) & 0x3ff) + 1, bpp = (R(0xea) & 1) ? 4u : 2u;
  if (debug_env.gedbg && g_present_count > 4000 && g_present_count < 4004) rtv_log("TRX src=%08x w=%u pos=%u,%u dst=%08x w=%u pos=%u,%u size=%ux%u bpp=%u\n", src, sw, sx, sy, dst, dw, dx, dy, w, h, bpp);
  gpu_access(src + (sy * sw + sx) * bpp, ((h - 1) * sw + w) * bpp);
  gpu_access(dst + (dy * dw + dx) * bpp, ((h - 1) * dw + w) * bpp);
  for (u32 y = 0; y < h; y++) memmove(gptr(dst + ((dy + y) * dw + dx) * bpp), gptr(src + ((sy + y) * sw + sx) * bpp), w * bpp);
  texture_epoch++;
  Surf f=surf_get(s); u32 d0=GP(dst), d1=GP(dst)+((h-1)*dw+w)*bpp;
  u32 f0=GP(f.fb), f1=f0+272*f.fbstride*(f.fmt==3?4u:2u);
  if (d0<f1 && d1>f0) ge_mark_dirty_all(f.fb,f.depth);
}
// ---- display ----
extern u32 g_disp_fb, g_disp_fbw, g_disp_fbfmt;
unsigned g_present_count;
void ge_present_frame(void) {
  g_present_count++;
  if (profiling>0 && g_present_count%60==0) {
    rtv_log("GE60 frame=%u draws=%u sw=%u sync=%u decode_us=%llu draw_us=%llu "
            "sw_us=%llu sync_us=%llu present_us=%llu\n",
            g_present_count,perf.gl,perf.cpu,perf.sync,
            (unsigned long long)perf.decode_us,(unsigned long long)perf.gl_us,
            (unsigned long long)perf.cpu_us,(unsigned long long)perf.sync_us,
            (unsigned long long)perf.present_us);
    memset(&perf,0,sizeof perf);
  }
  if (g_present_count % 300 == 0) guest_heap_report(g_present_count);
  { const char* pk = getenv("RTV_PEEK"); if (pk && g_present_count % 500 == 2) { unsigned a = 0, n = 16; sscanf(pk, "%x:%u", &a, &n); char b[4000]; int k = 0; for (unsigned i = 0; i < n && k < 3900; i++) k += snprintf(b + k, 4000 - (size_t)k, "%02x ", LD8(a + i)); rtv_log("PEEK@%u %08x: %s\n", g_present_count, a, b); } }
  { const char* sn = getenv("RTV_MEMSNAP"); if (sn) { char* e; unsigned long v; const char* q = sn; while ((v = strtoul(q, &e, 10)), e != q) { if (v == g_present_count) { char path[64]; snprintf(path, sizeof path, "/tmp/snap_%lu.bin", v); FILE* fp = fopen(path, "wb"); if (fp) { fwrite(gptr(0x08800000u), 1, 0x01800000u, fp); fclose(fp); } } q = *e ? e + 1 : e; if (!*q) break; } } }   // debug: raw guest RAM snapshots at the given present numbers
  if (getenv("RTV_FPS") && g_present_count % 60 == 0) { static u64 t0; u64 t = now_us(); if (t0) rtv_log("FPS: %.1f (present %u)\n", 60e6 / (double)(t - t0), g_present_count); t0 = t; }
  if (getenv("RTV_CODEDUMP") && g_present_count == 2300) { FILE* fp = fopen(getenv("RTV_CODEDUMP"), "wb"); if (fp) { for (u32 a = 0x08be9000u; a < 0x08be9a00u; a += 4) { u32 v = LD32(a); fwrite(&v, 4, 1, fp); } fclose(fp); } }
  if (getenv("RTV_FBDBG") && g_present_count % 100 == 0) rtv_log("FBDBG present=%u disp=%08x w=%u fmt=%u\n", g_present_count, g_disp_fb, g_disp_fbw, g_disp_fbfmt);
  if (!g_disp_fb) return;
  u8* rgba=plat_frame_buffer();
  int out_w=480,out_h=272;
  const char* dir=getenv("RTV_DUMP_FRAMES");
  int dumping=dir || getenv("RTV_DUMP_BOTH");
  if (!dumping && ge_copy_highres_frame(rgba,FRAME_BYTES,&out_w,&out_h)) {
    plat_present(out_w,out_h);
    return;
  }
  u32 stride = g_disp_fbw ? g_disp_fbw : 512; int fmt = (int)g_disp_fbfmt & 3;
  for (int y = 0; y < 272; y++) for (int x = 0; x < 480; x++) { u32 a = g_disp_fb + ((u32)y * stride + (u32)x) * (fmt == 3 ? 4u : 2u); u32 c = fmt == 3 ? LD32(a) : conv(LD16(a), fmt); u8* o = rgba + (y * 480 + x) * 4; o[0] = (u8)c; o[1] = (u8)(c >> 8); o[2] = (u8)(c >> 16); o[3] = 255; }
  static int n; static int every = 0; if (!every) { const char* e = getenv("RTV_DUMP_EVERY"); every = e ? atoi(e) : 60; if (every < 1) every = 1; }
  if (dir && (n++ % every) == 0) { char path[512]; snprintf(path, sizeof path, "%s/frame_%05d.ppm", dir, n / every); FILE* fp = fopen(path, "wb"); if (fp) { fprintf(fp, "P6\n480 272\n255\n"); for (int i = 0; i < 480 * 272; i++) fwrite(rgba + i * 4, 1, 3, fp); fclose(fp); } }
  if (getenv("RTV_DUMP_BOTH")) { static int k; if (++k % 200 == 0) for (int b = 0; b < 2; b++) { char path[512]; snprintf(path, sizeof path, "%s/both_%d_%d.ppm", getenv("RTV_DUMP_BOTH"), k, b); FILE* fp = fopen(path, "wb"); if (!fp) continue; fprintf(fp, "P6\n480 272\n255\n");
      for (int y = 0; y < 272; y++) for (int x = 0; x < 480; x++) { u32 c = LD32(0x04000000u + (b ? 0x88000u : 0u) + ((u32)y * 512 + (u32)x) * 4); fputc(c & 255, fp); fputc((c >> 8) & 255, fp); fputc((c >> 16) & 255, fp); } fclose(fp); } }
  if (dumping) ge_copy_highres_frame(rgba,FRAME_BYTES,&out_w,&out_h);
  plat_present(out_w,out_h);
}
