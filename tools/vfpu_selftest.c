// Checks the VFPU decoder against Ghidra's disassembly of every distinct VFPU word in the game.
// usage: vfpu_selftest vdump.txt   (lines: "<hexword> <ghidra mnemonic.size operands>")
#include "../runtime/rtv_hle.h"
#include <stdio.h>
#include <string.h>
const char* vfpu_exec_name(CPU* c, u32 w);
#include <ctype.h>
typedef struct { int kind, n, reg, ix[16]; } VAcc;
extern VAcc g_vacc[32]; extern int g_nvacc;
typedef struct { char cls; int m, x, y; } Tok;
static int parse_tok(const char* t, Tok* o) {
  if (!strchr("SCRME", t[0]) || strlen(t) < 4 || !isdigit(t[1]) || !isdigit(t[2]) || !isdigit(t[3])) return 0;
  if (t[4] && t[4] != ',' && t[4] != ' ' && t[4] != '\n' && t[4] != '\r') return 0;
  o->cls = t[0]; o->m = t[1] - '0'; o->x = t[2] - '0'; o->y = t[3] - '0'; return 1;
}
static int tok_matches(const Tok* t, const VAcc* a) {
  if (a->kind == 0) {
    for (int i = 0; i < a->n; i++) {
      int e;
      if (t->cls == 'S') { if (i) return 0; e = t->m * 16 + t->x * 4 + t->y; }
      else if (t->cls == 'C') e = t->m * 16 + t->x * 4 + ((t->y + i) & 3);
      else if (t->cls == 'R') e = t->m * 16 + ((t->x + i) & 3) * 4 + t->y;
      else return 0;
      if (a->ix[i] != e) return 0;
    }
    return 1;
  }
  for (int j = 0; j < a->n; j++) for (int i = 0; i < a->n; i++) {
    int e;
    if (t->cls == 'M') e = t->m * 16 + ((t->x + j) & 3) * 4 + ((t->y + i) & 3);
    else if (t->cls == 'E') e = t->m * 16 + ((t->x + i) & 3) * 4 + ((t->y + j) & 3);
    else return 0;
    if (a->ix[j * 4 + i] != e) return 0;
  }
  return 1;
}
int main(int argc, char** argv) {
  mem_init();
  static CPU c; FILE* f = fopen(argv[1], "r"); char line[256]; int ok = 0, bad = 0, opbad = 0;
  while (fgets(line, sizeof line, f)) {
    u32 w; char mn[64]; if (sscanf(line, "%x %63s", &w, mn) != 2) continue;
    char* m = mn[0] == '_' ? mn + 1 : mn; char* dot = strchr(m, '.'); char suf = 0;
    if (dot && (m[0]!='l' && m[0]!='s' || !strncmp(m,"scl",3))) { suf = dot[1]; *dot = 0; }
    memset(&c, 0, sizeof c); for (int i = 0; i < 32; i++) c.r[i] = 0x08900000;
    g_nvacc = 0; const char* got = vfpu_exec_name(&c, w);
    int n = 1 + (((w >> 7) & 1) | (((w >> 15) & 1) << 1)); char gs = "sptq"[n - 1];
    int chk_suf = suf && strncmp(m, "vtfm", 4) && strncmp(m, "vhtfm", 5) && strncmp(m, "vrot", 4) && strncmp(m, "vfim", 4) && strncmp(m, "viim", 4) && strncmp(m, "lv", 2) && strncmp(m, "sv", 2) && strncmp(m, "svl", 3) && strncmp(m, "svr", 3);
    // operand check: every register access must correspond to a register token Ghidra printed, and vice versa
    { Tok tk[8]; int nt = 0, used[8] = {0}, okop = 1; const char* ops = strchr(line, ' '); ops = ops ? strchr(ops + 1, ' ') : NULL;
      for (const char* q = ops ? ops + 1 : ""; *q && nt < 8; ) { Tok t; if (parse_tok(q, &t)) tk[nt++] = t; const char* cm = strchr(q, ','); if (!cm) break; q = cm + 1; }
      // vmmul computes S^T*T on the literal encoding; Ghidra prints vs with the transpose class flipped (vs_e) so the listing reads D = S*T
      if (!strcmp(m, "vmmul") && nt >= 2) tk[1].cls = tk[1].cls == 'M' ? 'E' : tk[1].cls == 'E' ? 'M' : tk[1].cls;
      for (int a = 0; a < g_nvacc && okop; a++) { int hit = -1;
        for (int k = 0; k < nt; k++) if (tok_matches(&tk[k], &g_vacc[a])) { hit = k; if (!used[k]) break; }
        if (hit < 0) okop = 0; else used[hit] = 1; }
      for (int k = 0; k < nt; k++) if (!used[k]) okop = 0;
      if (!okop) { opbad++; if (opbad < 25) { printf("OPERAND MISMATCH %08x %s", w, line); for (int a = 0; a < g_nvacc; a++) { printf("   access %s n=%d reg=%02x ->", g_vacc[a].kind ? "mtx" : "vec", g_vacc[a].n, g_vacc[a].reg); for (int q = 0; q < (g_vacc[a].kind ? 16 : g_vacc[a].n); q++) printf(" %d", g_vacc[a].ix[q]); printf("\n"); } } } }
    if (!got || strcmp(got, m) || (chk_suf && gs != suf)) { bad++; if (bad < 40) printf("MISMATCH %08x ghidra=%s.%c ours=%s(%c)\n", w, m, suf ? suf : ' ', got ? got : "(null)", gs); }
    else ok++;
  }
  // --- numeric checks ---
  int nbad = 0;
  #define CHECK(cond, msg) do { if (!(cond)) { printf("NUMERIC FAIL: %s\n", msg); nbad++; } } while (0)
  memset(&c, 0, sizeof c);
  // vdot.q S000, C010, C020  ->  v[0] = (1,2,3,4).(1,1,1,1) = 10
  for (int i = 0; i < 4; i++) { c.v[4 + i] = i + 1; c.v[8 + i] = 1; }
  vfpu_exec_name(&c, 0x64000000u | (1u << 23) | (1u << 15) | (1u << 7) | (2u << 16) | (1u << 8) | 0);
  CHECK(c.v[0] == 10.f, "vdot.q");
  // vmidt.q M100 then vtfm4.q (reg 8) = M100 * (reg 12) must copy the vector
  vfpu_exec_name(&c, 0xF3838084u);
  CHECK(c.v[16] == 1.f && c.v[17] == 0.f && c.v[21] == 1.f && c.v[31] == 1.f && c.v[19] == 0.f, "vmidt.q layout");
  for (int i = 0; i < 4; i++) c.v[48 + i] = 5 + i;   // reg 12 = mtx3 col0
  vfpu_exec_name(&c, 0xF0000000u | (3u << 23) | (1u << 15) | (1u << 7) | (12u << 16) | (4u << 8) | 8);
  CHECK(c.v[32] == 5.f && c.v[33] == 6.f && c.v[34] == 7.f && c.v[35] == 8.f, "vtfm4.q identity");   // reg 8 = mtx2 col0
  // vcmp.s LT: 1 < 2 -> CC bit0, any(4), all(5)
  c.v[4] = 1.f; c.v[8] = 2.f; c.vcc = 0;
  vfpu_exec_name(&c, 0x6c000000u | (2u << 16) | (1u << 8) | 2);   // vcmp.s LT, S010-ish regs
  CHECK((c.vcc & 0x31) == 0x31, "vcmp.s LT sets bit0/any/all");
  CHECK(vfpu_branch_cond(&c, 0x49010000u) == 1, "bvt cc0 taken");
  CHECK(vfpu_branch_cond(&c, 0x49000000u) == 0, "bvf cc0 not taken");
  // vmul.q with swizzle prefix: S prefix = broadcast x (sel 0 for all lanes)
  for (int i = 0; i < 4; i++) { c.v[4 + i] = i + 1; c.v[8 + i] = 2; }
  vfpu_exec_name(&c, 0xDC000000u | 0x00);                          // vpfxs [x,x,x,x]
  vfpu_exec_name(&c, 0x64000000u | (1u << 15) | (1u << 7) | (2u << 16) | (1u << 8) | 3);   // vmul.q C030, C010, C020
  CHECK(c.v[12] == 2.f && c.v[13] == 2.f && c.v[14] == 2.f && c.v[15] == 2.f, "vpfxs broadcast then vmul.q");
  vfpu_exec_name(&c, 0x64000000u | (1u << 15) | (1u << 7) | (2u << 16) | (1u << 8) | 3);   // prefix must be consumed
  CHECK(c.v[13] == 4.f && c.v[15] == 8.f, "prefix consumed after one op");
  // non-symmetric orientation checks, expected values from the reference semantics (see port/tools/README.md):
  //   vtfm4: d[i] = dot(matrix column i, t)   (matrix column = 4 consecutive flats of one reg-col)
  memset(&c, 0, sizeof c);
  for (int col = 0; col < 4; col++) for (int row = 0; row < 4; row++) c.v[16 + col * 4 + row] = (float)(col * 10 + row + 1);   // M100
  for (int i = 0; i < 4; i++) c.v[48 + i] = (float)(i + 1);                                                                  // vt = reg 12
  vfpu_exec_name(&c, 0xF0000000u | (3u << 23) | (1u << 15) | (1u << 7) | (12u << 16) | (4u << 8) | 8);                         // vtfm4.q reg8, M100, reg12
  for (int i = 0; i < 4; i++) { float e = 0; for (int k = 0; k < 4; k++) e += (float)(i * 10 + k + 1) * (float)(k + 1); CHECK(c.v[32 + i] == e, "vtfm4.q non-symmetric"); }
  //   vmmul: D[col a][row b] = dot(S col b, T col a)
  memset(&c, 0, sizeof c);
  for (int col = 0; col < 4; col++) for (int row = 0; row < 4; row++) { c.v[16 + col * 4 + row] = (float)(col * 4 + row + 1); c.v[32 + col * 4 + row] = (float)((col + 2) * (row + 1)); }
  vfpu_exec_name(&c, 0xF0000000u | (1u << 15) | (1u << 7) | (8u << 16) | (4u << 8) | 0);                                       // vmmul.q M000, M100, M200
  for (int a = 0; a < 4; a++) for (int b = 0; b < 4; b++) { float e = 0; for (int k = 0; k < 4; k++) e += c.v[16 + b * 4 + k] * c.v[32 + a * 4 + k]; CHECK(c.v[a * 4 + b] == e, "vmmul.q non-symmetric"); }
  // vhtfm4.q: last matrix column multiplies the implicit 1 (vector read at quad size)
  memset(&c, 0, sizeof c);
  for (int col = 0; col < 4; col++) for (int row = 0; row < 4; row++) c.v[16 + col * 4 + row] = (float)(col * 4 + row + 1);
  for (int i = 0; i < 4; i++) c.v[48 + i] = (float)(i + 2);
  vfpu_exec_name(&c, 0xF0000000u | (3u << 23) | (1u << 15) | (12u << 16) | (4u << 8) | 8);                                      // vhtfm4.q
  for (int i = 0; i < 4; i++) { float e = 0; for (int k = 0; k < 3; k++) e += c.v[16 + i * 4 + k] * (float)(k + 2); e += c.v[16 + i * 4 + 3]; CHECK(c.v[32 + i] == e, "vhtfm4.q"); }
  printf("ok=%d bad=%d operand_bad=%d numeric_bad=%d\n", ok, bad, opbad, nbad); return bad != 0 || nbad != 0 || opbad != 0;
}
