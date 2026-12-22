// HLE dispatch: binds import stubs to handlers by name; call_ind; guest_call.
#include "rtv_hle.h"
#include <setjmp.h>
#include <stdarg.h>

#define MAXREG 1024
static HleReg g_regs[MAXREG]; static unsigned g_nregs;
void hle_add(const HleReg* r, unsigned n) { for (unsigned i = 0; i < n; i++) { if (g_nregs >= MAXREG) rtv_fatal("hle registry full"); g_regs[g_nregs++] = r[i]; } }

static HleFn g_bound[256]; static int g_unimpl_seen[256];
#define STUB_LO (PSP_BASE + 0x2b7904u)

extern void hle_kernel_register(void); extern void hle_misc_register(void); extern void hle_gfx_register(void);
extern void hle_audio_register(void); extern void hle_atrac_register(void); extern void hle_mpeg_register(void); extern void hle_util_register(void); extern void hle_font_register(void); extern void hle_net_register(void); extern void hle_io_register(void);
void hle_init(void) {
  hle_kernel_register(); hle_misc_register(); hle_io_register(); hle_gfx_register(); hle_audio_register(); hle_atrac_register(); hle_mpeg_register(); hle_util_register(); hle_font_register(); hle_net_register();
  unsigned bound = 0;
  for (unsigned i = 0; i < g_stubs_n; i++) {
    unsigned idx = (g_stubs[i].addr - STUB_LO) / 8;
    for (unsigned k = 0; k < g_nregs; k++) if (!strcmp(g_regs[k].name, g_stubs[i].name)) { g_bound[idx] = g_regs[k].fn; bound++; break; }
  }
  rtv_log("HLE: %u of %u imports implemented\n", bound, g_stubs_n);
  if (g_trace) for (unsigned i = 0; i < g_stubs_n; i++) { unsigned idx = (g_stubs[i].addr - STUB_LO) / 8; if (!g_bound[idx]) rtv_log("  missing: %s::%s\n", g_stubs[i].lib, g_stubs[i].name); }
}

#ifndef _WIN32
#include <execinfo.h>
// RTV_BTSTUB=<name>:<n>  prints a host backtrace (guest functions show up as f_xxxxxxxx) at the n-th call of that HLE function
static void bt_hook(const StubInfo* s) {
  static const char* want; static int wn = -2, cnt;
  if (wn == -2) { const char* e = getenv("RTV_BTSTUB"); wn = -1; if (e) { static char b[128]; strncpy(b, e, 127); char* col = strchr(b, ':'); if (col) { *col = 0; wn = atoi(col + 1); } want = b; } }
  if (wn >= 0 && !strcmp(s->name, want) && ++cnt == wn) { void* bt[32]; int n = backtrace(bt, 32); backtrace_symbols_fd(bt, n, 2); }
}
#else
static void bt_hook(const StubInfo* s) { (void)s; }
#endif
void hle_stub(CPU* c, u32 addr) {
  unsigned idx = (addr - STUB_LO) / 8; const StubInfo* s = &g_stubs[idx]; bt_hook(s);
  if (g_trace) rtv_log("[%s ra=%08x] %s::%s(%08x,%08x,%08x,%08x)", gs_cur_name(), c->r[31], s->lib, s->name, c->r[4], c->r[5], c->r[6], c->r[7]);
  if (g_bound[idx]) g_bound[idx](c);
  else { if (!g_unimpl_seen[idx]++) rtv_log("UNIMPLEMENTED: %s::%s(%08x,%08x,%08x,%08x) -> returning 0\n", s->lib, s->name, c->r[4], c->r[5], c->r[6], c->r[7]); c->r[2] = 0; }
  if (g_trace) rtv_log(" = %08x\n", c->r[2]);
  gs_after_hle(c);
}

static int cmp_addr(const void* k, const void* e) { u32 a = *(const u32*)k, b = ((const FuncEntry*)e)->addr; return a < b ? -1 : a > b; }
extern void rtv_interpret(CPU* c, u32 pc);
// Code the image does not contain (the game generates blitters in BSS at runtime) is interpreted instead of recompiled.
// The image's initialised data ends at 0x08b2d38c; everything above is BSS, so no lifted function can live there.
#define DYN_CODE_LO 0x08b2e000u
static const FuncEntry* find_function(u32 addr) {
  return addr >= DYN_CODE_LO ? NULL : bsearch(&addr, g_func_table, g_func_table_n, sizeof(FuncEntry), cmp_addr);
}
int guest_is_callable(u32 addr) { return (addr >= STUB_LO && addr < STUB_LO + g_stubs_n * 8) || find_function(addr); }
static int is_text(u32 addr) { return addr >= PSP_BASE && addr < STUB_LO && !(addr & 3); }
// The lifter lost a few blocks (a call in the middle of a function, a switch case). Lifted code keeps all of its state
// in CPU and guest memory, so the interpreter can pick up at any instruction and run until the function returns.
static void interpret_missing(CPU* c, u32 addr) {
  static u32 seen[32]; static unsigned n; unsigned i = 0;
  while (i < n && seen[i] != addr) i++;
  if (i == n && n < 32) { seen[n++] = addr; rtv_log("Interpreting unlifted guest code at %08x (ra=%08x)\n", addr, c->r[31]); }
  rtv_interpret(c, addr);
}
void call_ind(CPU* c, u32 addr) {
  { static u32 ciw = 1; if (ciw == 1) { const char* e = getenv("RTV_CIWATCH"); ciw = e ? (u32)strtoul(e, NULL, 16) : 0; }
    if (ciw && c->r[31] == ciw) rtv_log("CIWATCH call_ind ra=%08x -> %08x a0=%08x a1=%08x\n", ciw, addr, c->r[4], c->r[5]); }
  if (addr >= STUB_LO && addr < STUB_LO + g_stubs_n * 8) { hle_stub(c, addr & ~7u); return; }
  const FuncEntry* f = find_function(addr);
  if (!f && addr >= DYN_CODE_LO && addr < GUEST_RAM_END && !(addr & 3)) { rtv_interpret(c, addr); return; }
  if (!f && is_text(addr)) { interpret_missing(c, addr); return; }
  if (!f) rtv_fatal("indirect call/jump to non-function guest address %08x (ra=%08x sp=%08x)", addr, c->r[31], c->r[29]);
  f->fn(c);
}
void guest_bad_call(CPU* c, u32 addr) {
  if (addr == 0) { if (g_trace) rtv_log("call to NULL ignored\n"); return; }
  if (addr >= DYN_CODE_LO || is_text(addr)) { call_ind(c, addr); return; }
  rtv_fatal("call to unrecovered guest code %08x (ra=%08x)", addr, c->r[31]);
}
void guest_trap(CPU* c, u32 pc) { rtv_log("guest trap/break at %08x (ignored)\n", pc); (void)c; }

typedef struct Protected { jmp_buf host; u32 sp; struct Protected* outer; } Protected;
static _Thread_local Protected* protected_top;
static _Thread_local int protected_entry;
int guest_protect(CPU* c, u32 addr) {
  if (protected_entry) { protected_entry = 0; return 0; }     // the call below: run the lifted body
  Protected frame; frame.sp = c->r[29]; frame.outer = protected_top; protected_top = &frame;
  if (!setjmp(frame.host)) { protected_entry = 1; call_ind(c, addr); }
  else rtv_interpret(c, c->r[31]);                            // finish the function after its setjmp call
  protected_top = frame.outer;
  return 1;
}
// jmp_buf: s0-s7, sp, fp, ra, f20-f31. The caller of setjmp is the innermost frame entered above the saved sp.
void guest_longjmp(CPU* c) {
  u32 buf = c->r[4], value = c->r[5], sp = LD32(buf + 0x20);
  Protected* frame = protected_top;
  while (frame && frame->sp <= sp) frame = frame->outer;
  if (!frame) rtv_fatal("longjmp to unknown guest frame (sp=%08x ra=%08x)", sp, LD32(buf + 0x28));
  for (int i = 0; i < 8; i++) c->r[16 + i] = LD32(buf + i * 4);
  c->r[29] = sp; c->r[30] = LD32(buf + 0x24); c->r[31] = LD32(buf + 0x28);
  for (int i = 0; i < 12; i++) c->f[20 + i] = LD32(buf + 0x2c + i * 4);
  c->r[2] = value ? value : 1;
  protected_top = frame;
  longjmp(frame->host, 1);
}
// luaD_throw(L, status): the game drops script errors silently, so log the message on top of the Lua stack.
void guest_script_error(CPU* c) {
  static int logged; if (logged >= 32 || !guest_mapped(c->r[4], 12)) return;
  u32 top = LD32(c->r[4] + 8); if (!guest_mapped(top - 8, 8) || LD32(top - 8) != 4) return;
  u32 text = LD32(top - 4); if (!guest_mapped(text, 16)) return;
  u32 size = LD32(text + 12); if (size > 1024 || !guest_mapped(text + 16, size)) return;
  logged++; rtv_log("Script error %u: %.*s\n", c->r[5], (int)size, gstr(text + 16));
}

u32 guest_call(CPU* c, u32 addr, u32 a0, u32 a1, u32 a2, u32 a3) {
  c->r[4] = a0; c->r[5] = a1; c->r[6] = a2; c->r[7] = a3; call_ind(c, addr); return c->r[2];
}

#ifdef RTV_FTRACE
#include <execinfo.h>
u32 g_wwatch, g_wwatch_hi; static int g_wwatch_n; 
extern unsigned g_present_count;
u32 g_rwatch; static int g_rwatch_n;
// RTV_RWATCH=<guest addr>: print a host backtrace for each 32-bit guest load of that word between presents RTV_WWFROM and RTV_WWFROM+2 (ft builds)
void rwatch_hit(u32 a) { unsigned from = (unsigned)atoi(getenv("RTV_WWFROM") ? getenv("RTV_WWFROM") : "0"); if (g_present_count < from || g_present_count >= from + 3 || g_rwatch_n++ > 200) return; fprintf(stderr, "RWATCH read %08x present=%u\n", a, g_present_count); void* bt[7]; int n = backtrace(bt, 7); backtrace_symbols_fd(bt + 1, n - 1, 2); }
void wwatch_hit(u32 a, u32 v, int sz) { if (g_wwatch_hi && ((!getenv("RTV_WWALL") && (v >> 24) != 4) || sz != 4 || g_present_count < (unsigned)atoi(getenv("RTV_WWFROM") ? getenv("RTV_WWFROM") : "0"))) return; if (g_wwatch_n++ > 3000) return; fprintf(stderr, "WWATCH write%d %08x = %08x present=%u\n", sz, a, v, g_present_count);
  void* bt[6]; int n = backtrace(bt, 6); backtrace_symbols_fd(bt + 1, n - 1, 2); }
#define FT_N 8192
static struct { u32 addr, ra, a0, a1, a2, a3, sp; } g_ft[FT_N]; static unsigned g_ft_i;
static u32 g_watch[16]; static int g_nwatch = -1;
static void watch_init(void) { g_nwatch = 0; { const char* rw = getenv("RTV_RWATCH"); if (rw) g_rwatch = (u32)strtoul(rw, NULL, 16) & ~3u; } { const char* w = getenv("RTV_WWATCH"); if (w) { char* e2; g_wwatch = (u32)strtoul(w, &e2, 16); if (*e2 == ':') g_wwatch_hi = (u32)strtoul(e2 + 1, NULL, 16); } } const char* e = getenv("RTV_FWATCH"); if (!e) return; char b[256]; strncpy(b, e, 255); b[255]=0;
  for (char* t = strtok(b, ","); t && g_nwatch < 16; t = strtok(NULL, ",")) g_watch[g_nwatch++] = (u32)strtoul(t, NULL, 16); }
static u32 g_after_addr; static int g_after_n, g_after_left = -1;
static void dbg_reslibs(CPU* c) {
  u32 head = LD32(0x08b0dc0c), n0 = LD32(head), n = n0; fprintf(stderr, "RESLIBS head=%08x first=%08x\n", head, n0);
  for (int k = 0; k < 12 && n; k++) { u32 tab = LD32(n + 8); fprintf(stderr, "  node=%08x next=%08x +4=%08x +8=%08x +c=%08x", n, LD32(n), LD32(n + 4), tab, LD32(n + 12));
    if (tab >= 0x08000000u && tab < GUEST_RAM_END) { u32 cnt = LD32(tab); fprintf(stderr, " count=%u base4=%08x", cnt, LD32(tab + 4)); } fprintf(stderr, "\n"); n = LD32(n); if (n == n0) break; }
  { u32 h2 = LD32(0x08b0dc08), m0 = LD32(h2), m = m0; fprintf(stderr, "RESLIBS2 head=%08x first=%08x\n", h2, m0);
    for (int k = 0; k < 16 && m != h2; k++) { u32 sub = m + 8; fprintf(stderr, "  n=%08x next=%08x sub.flag10=%u sub.4=%08x sub.8=%08x\n", m, LD32(m), LD8(sub + 0x10), LD32(sub + 4), LD32(sub + 8)); 
      u32 lo = LD32(sub + 4), hi = LD32(sub + 8);
      for (u32 e = lo; e != hi && e; e += 0x110) { u32 obj = LD32(e), vt = obj ? LD32(obj) : 0; u32 st = 0, tab = 0;
        if (obj && vt) { CPU sv = *c; c->r[29] -= 512; st = guest_call(c, LD32(vt + 0x1c), obj + (s16)LD16(vt + 0x18), 0, 0, 0); *c = sv;
          if (st == 2) { u32 vt2 = LD32(obj); sv = *c; c->r[29] -= 512; tab = guest_call(c, LD32(vt2 + 0x2c), obj + (s16)LD16(vt2 + 0x28), 0, 0, 0); *c = sv; } }
        if (tab && LD32(tab) < 200 && getenv("RTV_DUMPTAB")) { for (u32 q = 0; q < LD32(tab) && q < 70; q++) { u32 en = tab + 4 + LD32(tab + 4) + q * 12; u32 nm = en + LD32(en); fprintf(stderr, "        [%u] type=%08x w2=%08x name=\"%.40s\"\n", q, LD32(en + 4), LD32(en + 8), (const char*)gptr(nm)); } }
        fprintf(stderr, "    entry=%08x obj=%08x flag109=%u uses=%u state=%u table=%08x count=%u\n", e, obj, LD8(e + 0x109), LD32(e + 0x10c), st, tab, tab ? LD32(tab) : 0); }
      m = LD32(m); } }
  (void)c;
}
extern unsigned g_present_count;
// RTV_FTHIST=<from>:<to>: count guest function entries between those presented frames and print the 40 hottest at <to>.
static u32 g_hist[0x100000]; static int g_hist_state;
static void fthist_note(u32 addr) {
  static unsigned from = 0, to = 0; if (!g_hist_state) { const char* e = getenv("RTV_FTHIST"); g_hist_state = 1; if (e) { sscanf(e, "%u:%u", &from, &to); g_hist_state = 2; } }
  if (g_hist_state != 2) return;
  if (g_present_count >= from && g_present_count < to) { u32 i = (addr - 0x08810000u) >> 2; if (i < 0x100000) g_hist[i]++; }
  else if (g_present_count >= to) { g_hist_state = 3; fprintf(stderr, "FTHIST hottest functions:\n"); for (int k = 0; k < 600; k++) { u32 bi = 0; for (u32 i = 1; i < 0x100000; i++) if (g_hist[i] > g_hist[bi]) bi = i; if (!g_hist[bi]) break; fprintf(stderr, "  %8u f_%08x\n", g_hist[bi], 0x08810000u + bi * 4); g_hist[bi] = 0; } fflush(stderr); }
}
void ftrace_enter(CPU* c, u32 addr) {
  fthist_note(addr);
  if (addr == 0x089d2a3cu && c->r[5] == 0x746e6f66u) { static int once; if (once < 4) { once++; dbg_reslibs(c); } }
  if (g_nwatch < 0) watch_init();
  if (g_after_left < 0) { const char* e = getenv("RTV_FAFTER"); g_after_left = 0; if (e) { unsigned a = 0; int n = 0; sscanf(e, "%x:%d", &a, &n); g_after_addr = a; g_after_n = n; } }
  if (g_after_left > 0) { g_after_left--; fprintf(stderr, "AFTER f_%08x ra=%08x a0=%08x a1=%08x\n", addr, c->r[31], c->r[4], c->r[5]); }
  else if (g_after_addr && addr == g_after_addr && g_after_n) { g_after_left = g_after_n; g_after_n = 0; }
  for (int i = 0; i < g_nwatch; i++) if (g_watch[i] == addr) { char sb[48] = ""; u32 pa = c->r[4]; if (pa >= 0x08000000u && pa < GUEST_RAM_END) { const u8* sp_ = g_mem + (pa & 0x3fffffff); int k = 0; for (; k < 40 && sp_[k] >= 32 && sp_[k] < 127; k++) sb[k] = (char)sp_[k]; sb[k] = 0; } fprintf(stderr, "WATCH p=%u f_%08x ra=%08x a0=%08x a1=%08x a2=%08x a3=%08x \"%s\"\n", g_present_count, addr, c->r[31], c->r[4], c->r[5], c->r[6], c->r[7], sb); } unsigned i = g_ft_i++ & (FT_N - 1); g_ft[i].addr = addr; g_ft[i].ra = c->r[31]; g_ft[i].a0 = c->r[4]; g_ft[i].a1 = c->r[5]; g_ft[i].a2 = c->r[6]; g_ft[i].a3 = c->r[7]; g_ft[i].sp = c->r[29]; }
void ftrace_dump(unsigned last) { unsigned n = g_ft_i; if (last > n) last = n; if (last > FT_N) last = FT_N;
  for (unsigned k = last; k > 0; k--) { unsigned i = (n - k) & (FT_N - 1);
    fprintf(stderr, "  f_%08x ra=%08x a0=%08x a1=%08x a2=%08x a3=%08x sp=%08x\n", g_ft[i].addr, g_ft[i].ra, g_ft[i].a0, g_ft[i].a1, g_ft[i].a2, g_ft[i].a3, g_ft[i].sp); } }
#else
void ftrace_dump(unsigned last) { (void)last; }
#endif
