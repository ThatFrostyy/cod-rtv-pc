// sceLibFont HLE. The PSP firmware fonts (flash0:/font/*.pgf) are not part of the game, so the glyph source is a TrueType
// font shipped next to the image (data/font.ttf) rasterized by the small outline renderer below.
#include "rtv_hle.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#define H(n) static void h_##n(CPU* c)
#define R(n) {#n, h_##n}
const char* g_image_path;

// ---------------- TrueType ----------------
static u8* ttf; static long ttf_n;
static u32 t_head, t_maxp, t_hhea, t_hmtx, t_cmap, t_loca, t_glyf; static int upm = 2048, locfmt, nglyphs, nhm;
static int ascent, descent, bx0, by0, bx1, by1;
static u32 cm4, cm12;
static u16 r16b(u32 o) { return (u16)(ttf[o] << 8 | ttf[o + 1]); }
static s16 s16b(u32 o) { return (s16)r16b(o); }
static u32 r32b(u32 o) { return (u32)ttf[o] << 24 | ttf[o + 1] << 16 | ttf[o + 2] << 8 | ttf[o + 3]; }
static u32 tbl(const char* tag) { int n = r16b(4); for (int i = 0; i < n; i++) { u32 e = 12 + i * 16; if (!memcmp(ttf + e, tag, 4)) return r32b(e + 8); } return 0; }
static int ttf_load(void) {
  static int tried; if (tried) return ttf != NULL; tried = 1;
  char path[1024]; const char* e = getenv("RTV_FONT"); FILE* f = NULL;
  if (e) f = fopen(e, "rb");
  if (!f) f = fopen("data/font.ttf", "rb");
  if (!f && g_image_path) { strncpy(path, g_image_path, 900); path[900] = 0; char* s = strrchr(path, '/'); if (!s) s = strrchr(path, '\\'); if (s) { strcpy(s + 1, "font.ttf"); f = fopen(path, "rb"); } }
  if (!f) { rtv_log("sceLibFont: no TrueType font found (data/font.ttf); text will be blank\n"); return 0; }
  fseek(f, 0, SEEK_END); ttf_n = ftell(f); fseek(f, 0, SEEK_SET); ttf = malloc(ttf_n); if (fread(ttf, 1, ttf_n, f) != (size_t)ttf_n) { free(ttf); ttf = NULL; fclose(f); return 0; } fclose(f);
  t_head = tbl("head"); t_maxp = tbl("maxp"); t_hhea = tbl("hhea"); t_hmtx = tbl("hmtx"); t_cmap = tbl("cmap"); t_loca = tbl("loca"); t_glyf = tbl("glyf");
  if (!t_head || !t_maxp || !t_hhea || !t_hmtx || !t_cmap || !t_loca || !t_glyf) { free(ttf); ttf = NULL; rtv_log("sceLibFont: unsupported font file\n"); return 0; }
  upm = r16b(t_head + 18); locfmt = s16b(t_head + 50); bx0 = s16b(t_head + 36); by0 = s16b(t_head + 38); bx1 = s16b(t_head + 40); by1 = s16b(t_head + 42);
  nglyphs = r16b(t_maxp + 4); nhm = r16b(t_hhea + 34); ascent = s16b(t_hhea + 4); descent = s16b(t_hhea + 6);
  int nt = r16b(t_cmap + 2);
  for (int i = 0; i < nt; i++) { u32 rec = t_cmap + 4 + i * 8, pid = r16b(rec), eid = r16b(rec + 2), off = t_cmap + r32b(rec + 4), fmt = r16b(off);
    if (fmt == 4 && ((pid == 3 && eid == 1) || pid == 0)) cm4 = off;
    if (fmt == 12 && ((pid == 3 && eid == 10) || pid == 0)) cm12 = off; }
  return 1;
}
static int glyph_index(u32 cp) {
  if (cm12) { u32 n = r32b(cm12 + 12); for (u32 i = 0; i < n; i++) { u32 g = cm12 + 16 + i * 12, s = r32b(g), e = r32b(g + 4); if (cp >= s && cp <= e) return (int)(r32b(g + 8) + cp - s); } }
  if (cm4 && cp < 0x10000) { int segx2 = r16b(cm4 + 6), n = segx2 / 2; u32 ends = cm4 + 14, starts = ends + segx2 + 2, deltas = starts + segx2, ranges = deltas + segx2;
    for (int i = 0; i < n; i++) if (cp <= r16b(ends + i * 2)) { u32 st = r16b(starts + i * 2); if (cp < st) return 0; u32 ro = r16b(ranges + i * 2);
      if (!ro) return (int)((cp + r16b(deltas + i * 2)) & 0xffff);
      u32 gi = r16b(ranges + i * 2 + ro + (cp - st) * 2); return gi ? (int)((gi + r16b(deltas + i * 2)) & 0xffff) : 0; } }
  return 0;
}
static int adv_units(int g) { int i = g < nhm ? g : nhm - 1; return r16b(t_hmtx + i * 4); }
typedef struct { float x, y; int on; } Pt;
// Outline of a glyph in font units; returns number of points, contour ends in ends[].
static int outline(int g, Pt* pts, int* ends, int* nc, float ox, float oy, float sx, float sy, int depth) {
  if (g < 0 || g >= nglyphs || depth > 4) return 0;
  u32 a = locfmt ? r32b(t_loca + g * 4) : (u32)r16b(t_loca + g * 2) * 2, b = locfmt ? r32b(t_loca + g * 4 + 4) : (u32)r16b(t_loca + g * 2 + 2) * 2;
  if (a == b) return 0;
  u32 p = t_glyf + a; int n = s16b(p); p += 10; int total = 0;
  if (n >= 0) {
    int cends[256]; if (n > 255) return 0; for (int i = 0; i < n; i++) cends[i] = r16b(p + i * 2); p += n * 2;
    int np = n ? cends[n - 1] + 1 : 0; if (np > 1500) return 0; int il = r16b(p); p += 2 + il;
    u8 fl[1500]; for (int i = 0; i < np;) { u8 f = ttf[p++]; fl[i++] = f; if (f & 8) { int r = ttf[p++]; while (r-- && i < np) fl[i++] = f; } }
    int xs[1500], ys[1500], v = 0;
    for (int i = 0; i < np; i++) { u8 f = fl[i]; if (f & 2) { int d = ttf[p++]; v += (f & 16) ? d : -d; } else if (!(f & 16)) { v += s16b(p); p += 2; } xs[i] = v; } v = 0;
    for (int i = 0; i < np; i++) { u8 f = fl[i]; if (f & 4) { int d = ttf[p++]; v += (f & 32) ? d : -d; } else if (!(f & 32)) { v += s16b(p); p += 2; } ys[i] = v; }
    for (int i = 0; i < np; i++) { pts[i].x = ox + xs[i] * sx; pts[i].y = oy + ys[i] * sy; pts[i].on = fl[i] & 1; }
    for (int i = 0; i < n; i++) ends[i] = cends[i]; *nc = n; return np;
  }
  // composite
  int more = 1; int tn = 0, tc = 0;
  while (more) {
    u16 fl = r16b(p), gi = r16b(p + 2); p += 4; int dx, dy;
    if (fl & 1) { dx = s16b(p); dy = s16b(p + 2); p += 4; } else { dx = (signed char)ttf[p]; dy = (signed char)ttf[p + 1]; p += 2; }
    float m00 = 1, m01 = 0, m10 = 0, m11 = 1;
    if (fl & 8) { m00 = m11 = s16b(p) / 16384.f; p += 2; } else if (fl & 0x40) { m00 = s16b(p) / 16384.f; m11 = s16b(p + 2) / 16384.f; p += 4; }
    else if (fl & 0x80) { m00 = s16b(p) / 16384.f; m01 = s16b(p + 2) / 16384.f; m10 = s16b(p + 4) / 16384.f; m11 = s16b(p + 6) / 16384.f; p += 8; }
    int sub_e[256], sub_c = 0; Pt sp[1500]; int snp = outline(gi, sp, sub_e, &sub_c, 0, 0, 1, 1, depth + 1);
    for (int i = 0; i < snp; i++) { float x = sp[i].x * m00 + sp[i].y * m10 + ((fl & 2) ? dx : 0), y = sp[i].x * m01 + sp[i].y * m11 + ((fl & 2) ? dy : 0); pts[tn + i] = (Pt){ ox + x * sx, oy + y * sy, sp[i].on }; }
    for (int i = 0; i < sub_c; i++) ends[tc + i] = tn + sub_e[i]; tn += snp; tc += sub_c; more = fl & 0x20;
  }
  *nc = tc; return tn;
}

// ---------------- rasterizer (signed-area coverage accumulation) ----------------
typedef struct { float* a; int w, h; } Cov;
static void cov_line(Cov* C, float x0, float y0, float x1, float y1) {
  if (y0 == y1) return; float dir = y0 < y1 ? 1.f : -1.f; if (y0 > y1) { float t; t = x0; x0 = x1; x1 = t; t = y0; y0 = y1; y1 = t; }
  float dxdy = (x1 - x0) / (y1 - y0), x = x0; if (y0 < 0) x -= y0 * dxdy;
  int ys = y0 < 0 ? 0 : (int)y0, ye = y1 > C->h ? C->h : (int)ceilf(y1);
  for (int y = ys; y < ye; y++) {
    float* row = C->a + (size_t)y * (C->w + 2); float dy = fminf((float)(y + 1), y1) - fmaxf((float)y, y0), xn = x + dxdy * dy, d = dy * dir;
    float xa = x < xn ? x : xn, xb = x < xn ? xn : x; if (xa < 0) xa = 0; if (xb > C->w) xb = (float)C->w; if (xb < xa) xb = xa;
    float xf = floorf(xa); int xi = (int)xf; float xc = ceilf(xb); int xci = (int)xc;
    if (xci <= xi + 1) { float xm = 0.5f * (xa + xb) - xf; row[xi] += d - d * xm; row[xi + 1] += d * xm; }
    else { float sx = 1.f / (xb - xa), x0f = xa - xf, a0 = 0.5f * sx * (1 - x0f) * (1 - x0f), x1f = xb - xc + 1, am = 0.5f * sx * x1f * x1f;
      row[xi] += d * a0;
      if (xci == xi + 2) row[xi + 1] += d * (1 - a0 - am);
      else { float a1 = sx * (1.5f - x0f); row[xi + 1] += d * (a1 - a0); for (int k = xi + 2; k < xci - 1; k++) row[k] += d * sx; float a2 = a1 + (xci - xi - 3) * sx; row[xci - 1] += d * (1 - a2 - am); }
      row[xci] += d * am; }
    x = xn;
  }
}
static void flatten_contour(Cov* C, Pt* p, int n) {   // p[0..n) closed contour with TrueType on/off semantics
  if (n < 2) return; Pt st; int s0 = 0;
  if (p[0].on) st = p[0]; else if (p[n - 1].on) { st = p[n - 1]; n--; } else { st = (Pt){ (p[0].x + p[n - 1].x) / 2, (p[0].y + p[n - 1].y) / 2, 1 }; s0 = -1; }
  Pt cur = st; Pt ctrl = st; int have = 0;
  for (int i = s0 < 0 ? 0 : 1; i <= n; i++) {
    Pt q = (i == n) ? st : p[i % n]; if (i == n && s0 >= 0) { q = st; }
    if (i == n && s0 < 0) q = st;
    if (q.on || i == n) {
      if (have) { for (int k = 1; k <= 8; k++) { float t = k / 8.f, u = 1 - t, x = u * u * cur.x + 2 * u * t * ctrl.x + t * t * q.x, y = u * u * cur.y + 2 * u * t * ctrl.y + t * t * q.y; static float px, py; if (k == 1) { px = cur.x; py = cur.y; } cov_line(C, px, py, x, y); px = x; py = y; } have = 0; }
      else cov_line(C, cur.x, cur.y, q.x, q.y);
      cur = q;
    } else {
      if (have) { Pt mid = { (ctrl.x + q.x) / 2, (ctrl.y + q.y) / 2, 1 };
        float px = cur.x, py = cur.y; for (int k = 1; k <= 8; k++) { float t = k / 8.f, u = 1 - t, x = u * u * cur.x + 2 * u * t * ctrl.x + t * t * mid.x, y = u * u * cur.y + 2 * u * t * ctrl.y + t * t * mid.y; cov_line(C, px, py, x, y); px = x; py = y; }
        cur = mid; }
      ctrl = q; have = 1;
    }
  }
}
typedef struct { int w, h, left, top; float adv; u8* cov; } Glyph;   // cov: w*h bytes 0..255, top row first
static int render_glyph(u32 cp, float em, Glyph* g) {
  memset(g, 0, sizeof *g); if (!ttf_load()) return 0;
  int gi = glyph_index(cp); float sc = em / upm; g->adv = adv_units(gi) * sc;
  static Pt pts[3000]; int ends[256], nc = 0; int np = outline(gi, pts, ends, &nc, 0, 0, sc, -sc, 0);   // y down, baseline at y=0
  if (!np) return 1;
  float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f; for (int i = 0; i < np; i++) { if (pts[i].x < x0) x0 = pts[i].x; if (pts[i].x > x1) x1 = pts[i].x; if (pts[i].y < y0) y0 = pts[i].y; if (pts[i].y > y1) y1 = pts[i].y; }
  int ix0 = (int)floorf(x0), iy0 = (int)floorf(y0), ix1 = (int)ceilf(x1), iy1 = (int)ceilf(y1); int w = ix1 - ix0, h = iy1 - iy0; if (w <= 0 || h <= 0 || w > 512 || h > 512) return 1;
  Cov C = { calloc((size_t)(w + 2) * h, sizeof(float)), w, h }; int st = 0;
  for (int c = 0; c < nc; c++) { int e = ends[c]; int n = e - st + 1; Pt tmp[1500]; for (int i = 0; i < n; i++) { tmp[i] = pts[st + i]; tmp[i].x -= ix0; tmp[i].y -= iy0; } flatten_contour(&C, tmp, n); st = e + 1; }
  g->cov = malloc((size_t)w * h); g->w = w; g->h = h; g->left = ix0; g->top = -iy0;
  for (int y = 0; y < h; y++) { float acc = 0; for (int x = 0; x < w; x++) { acc += C.a[(size_t)y * (w + 2) + x]; float v = fabsf(acc); if (v > 1) v = 1; g->cov[y * w + x] = (u8)(v * 255.f + 0.5f); } }
  free(C.a); return 1;
}

// ---------------- libfont API ----------------
#define NSIZES 86
#define NSTYLES 4
#define NNAMES 2
static const char* k_names[NNAMES] = { "FTT-NewRodin Pro Latin", "FTT-NewRodin Pro DB" };
static const u16 k_styles[NSTYLES] = { 1, 2, 5, 6 };
#define NENTRIES (NNAMES * NSTYLES * NSIZES)
static float entry_size(int i) { return 6.0f + 0.5f * (i % NSIZES); }
static void entry_style(u32 dst, int i) {
  int sz = i % NSIZES, st = (i / NSIZES) % NSTYLES, nm = i / (NSIZES * NSTYLES); float v = 6.0f + 0.5f * sz;
  memset(gptr(dst), 0, 0xa8); float* f = (float*)gptr(dst); f[0] = v; f[1] = v; f[2] = 128.f; f[3] = 128.f; f[4] = 400.f;
  u16* h = (u16*)gptr(dst + 0x14); h[0] = 1; h[1] = k_styles[st]; h[2] = 0; h[3] = nm ? 1 : 2; h[4] = nm ? 1 : 2; h[5] = 0;   // family sans, language JP/Latin
  strcpy((char*)gptr(dst + 0x20), k_names[nm]); strcpy((char*)gptr(dst + 0x60), nm ? "jpn0.pgf" : "ltn0.pgf");
}
#define MAXFONTS 4096
static struct { u32 handle, lib; float size; } g_fonts[MAXFONTS];
static u32 font_index(u32 h) {
  if ((h & 3) || !guest_mapped(h,4)) return 0;
  u32 i=LD32(h);
  return i && i<=MAXFONTS && g_fonts[i-1].handle==h ? i : 0;
}
static void close_font(unsigned slot) {
  guest_free(g_fonts[slot].handle);
  g_fonts[slot].handle=0;
}
static void font_selftest(void) {   // RTV_FONTTEST=<char>: print a rasterized glyph as ASCII
  const char* e = getenv("RTV_FONTTEST"); if (!e) return; Glyph g; render_glyph((u32)e[0], 24.f, &g);
  rtv_log("glyph '%c' %dx%d left=%d top=%d adv=%.1f\n", e[0], g.w, g.h, g.left, g.top, g.adv);
  for (int y = 0; y < g.h; y++) { char ln[600]; for (int x = 0; x < g.w; x++) ln[x] = " .:-=+*#%@"[g.cov[y * g.w + x] * 9 / 255]; ln[g.w] = 0; rtv_log("%s\n", ln); }
}
typedef struct FontLib { u32 handle; struct FontLib* next; } FontLib;
static FontLib* libraries;

H(sceFontNewLib) {
  font_selftest();
  FontLib* lib=malloc(sizeof *lib);
  u32 h=lib ? guest_alloc(0x40,16,0,"fontlib") : 0;
  if (h) {
    lib->handle=h;
    lib->next=libraries;
    libraries=lib;
  } else free(lib);
  if (A1) ST32(A1,h ? 0 : 0x80460001u);
  RET(h);
}
H(sceFontDoneLib) {
  FontLib** link=&libraries;
  while (*link && (*link)->handle!=A0) link=&(*link)->next;
  if (!*link) { RET(0x80460002u); return; }
  FontLib* lib=*link;
  *link=lib->next;
  for (int i=0; i<MAXFONTS; i++)
    if (g_fonts[i].handle && g_fonts[i].lib==A0) close_font(i);
  guest_free(lib->handle);
  free(lib);
  RET(0);
}
H(sceFontGetNumFontList) { if (A1) ST32(A1, 0); RET(NENTRIES); }
H(sceFontGetFontList) { u32 n = A2 < NENTRIES ? A2 : NENTRIES; for (u32 i = 0; i < n; i++) entry_style(A1 + i * 0xa8, (int)i); RET(0); }
H(sceFontOpen) {   // (lib, index, mode, int* error)
  if (A3) ST32(A3, 0); if (A1 >= NENTRIES) { if (A3) ST32(A3, 0x80460002u); RET(0); return; }
  for (int i=0; i<MAXFONTS; i++) if (!g_fonts[i].handle) {
    u32 h=guest_alloc(0x10,16,0,"font");
    if (!h) break;
    g_fonts[i].handle=h;
    g_fonts[i].lib=A0;
    g_fonts[i].size=entry_size((int)A1);
    ST32(h,(u32)i+1);
    RET(h);
    return;
  }
  if (A3) ST32(A3, 0x80460001u);
  RET(0);
}
H(sceFontClose) {
  u32 i=font_index(A0);
  if (i) close_font(i-1);
  RET(0);
}
static float font_em(u32 h) {
  u32 i=font_index(h);
  return i ? g_fonts[i-1].size * 128.f / 72.f : 0;
}
H(sceFontGetFontInfo) {   // (font, SceFontInfo*)
  float em = font_em(A0); if (em == 0) { RET(0x80460002u); return; }
  float sc = em / upm; ttf_load(); u8* p = gptr(A1); memset(p, 0, 0x108);
  int mw = (int)((bx1 - bx0) * sc + 1), mh = (int)((by1 - by0) * sc + 1), asc = (int)(ascent * sc * 64), desc = (int)(-descent * sc * 64);
  s32 I[10] = { mw * 64, mh * 64, asc, desc, (int)(bx0 * sc * 64), asc, 0, asc, (int)(em * 64), (int)(em * 64) };
  for (int i = 0; i < 10; i++) { memcpy(p + i * 4, &I[i], 4); float f = I[i] / 64.f; memcpy(p + 40 + i * 4, &f, 4); }
  s16 sw = (s16)mw, sh = (s16)mh; memcpy(p + 80, &sw, 2); memcpy(p + 82, &sh, 2); u32 cm = 0x10000, sm = 0; memcpy(p + 84, &cm, 4); memcpy(p + 88, &sm, 4);
  p[0x108 - 4] = 4; RET(0);
}
H(sceFontGetCharInfo) {   // (font, charCode, SceFontCharInfo*)
  float em = font_em(A0); if (em == 0) { RET(0x80460002u); return; }
  Glyph g; render_glyph(A1, em, &g); u8* p = gptr(A2); memset(p, 0, 0x3c);
  u32 W = (u32)g.w, Hh = (u32)g.h, L = (u32)g.left, T = (u32)g.top; memcpy(p, &W, 4); memcpy(p + 4, &Hh, 4); memcpy(p + 8, &L, 4); memcpy(p + 12, &T, 4);
  s32 m[10] = { g.w * 64, g.h * 64, g.top * 64, (g.h - g.top) * 64, g.left * 64, g.top * 64, 0, 0, (int)(g.adv * 64), 0 }; memcpy(p + 16, m, 40);
  free(g.cov); RET(0);
}
H(sceFontGetCharGlyphImage) {   // (font, charCode, SceFontGlyphImage*)
  float em = font_em(A0); if (em == 0) { RET(0x80460002u); return; }
  u32 img = A2, fmt = LD32(img), px = (u32)((s32)LD32(img + 4) >> 6), py = (u32)((s32)LD32(img + 8) >> 6);
  u32 bw = LD16(img + 12), bh = LD16(img + 14), bpl = LD16(img + 16), buf = LD32(img + 20); Glyph g; render_glyph(A1, em, &g);
  for (int y = 0; y < g.h; y++) for (int x = 0; x < g.w; x++) {
    u32 X = px + (u32)x, Y = py + (u32)y; if (X >= bw || Y >= bh) continue; u8 v = g.cov[y * g.w + x];
    if (fmt <= 1) { u8* b = (u8*)gptr(buf + Y * bpl + X / 2); u8 n = v >> 4; int lo = ((X & 1) == 0) ^ (fmt == 1); *b = lo ? (u8)((*b & 0xf0) | n) : (u8)((*b & 0x0f) | (n << 4)); }
    else if (fmt == 2) *(u8*)gptr(buf + Y * bpl + X) = v;
    else if (fmt == 3) { u8* b = (u8*)gptr(buf + Y * bpl + X * 3); b[0] = b[1] = b[2] = v; }
    else { u8* b = (u8*)gptr(buf + Y * bpl + X * 4); b[0] = b[1] = b[2] = 255; b[3] = v; }
  }
  free(g.cov); RET(0);
}
static const HleReg regs[] = { R(sceFontNewLib),R(sceFontDoneLib),R(sceFontGetNumFontList),R(sceFontGetFontList),R(sceFontOpen),R(sceFontClose),R(sceFontGetFontInfo),R(sceFontGetCharInfo),R(sceFontGetCharGlyphImage) };
void hle_font_register(void) { hle_add(regs, sizeof regs / sizeof *regs); }

// The multiplayer scoreboard passes a null font to both draw and measure.
// Use the same default font lookup as the draw routine (088eb1fc).
void f_089df758(CPU *c);
void __real_f_0898d764(CPU *c);
void __wrap_f_0898d764(CPU *c) {
  if (!A0) {
    CPU saved = *c;
    f_089df758(c);
    u32 font = c->r[2];
    *c = saved;
    if (!font) { c->f[0] = 0; return; }
    A0 = font;
  }
  __real_f_0898d764(c);
}
