#include "rtv_hle.h"
#include <stdarg.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#include <execinfo.h>
#endif

u8* g_mem;
int g_trace;

void rtv_log(const char* fmt, ...) { va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap); fflush(stderr); }
void rtv_fatal(const char* fmt, ...) { va_list ap; va_start(ap, fmt); fprintf(stderr, "FATAL: "); vfprintf(stderr, fmt, ap); va_end(ap); fprintf(stderr, "\n");
#ifndef _WIN32
  { void* bt[32]; int n = backtrace(bt, 32); backtrace_symbols_fd(bt, n, 2); }
#endif
  fflush(stderr); exit(1); }

u64 now_us(void) {
#ifdef _WIN32
  static LARGE_INTEGER f; LARGE_INTEGER n; if (!f.QuadPart) QueryPerformanceFrequency(&f); QueryPerformanceCounter(&n);
  return (u64)(n.QuadPart * 1000000ull / f.QuadPart);
#else
  struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (u64)ts.tv_sec*1000000ull + ts.tv_nsec/1000;
#endif
}

#define RAM_BASE   0x08000000u
#define RAM_SIZE   0x02000000u   // 32 MiB (PSP-1000)
#define VRAM_BASE  0x04000000u
#define VRAM_SIZE  0x00200000u
#define SCRATCH    0x00010000u
#define SCRATCH_SZ 0x00004000u

#ifdef _WIN32
static void commit(u32 a, u32 sz) { if (!VirtualAlloc(g_mem + a, sz, MEM_COMMIT, PAGE_READWRITE)) rtv_fatal("commit %08x failed", a); }
#else
static void commit(u32 a, u32 sz) { if (mprotect(g_mem + a, sz, PROT_READ|PROT_WRITE)) rtv_fatal("commit %08x failed", a); }
#endif

#ifndef _WIN32
#include <signal.h>
#include <unistd.h>
static void rtv_segv(int sg, siginfo_t* si, void* uc) {
  (void)uc; const char* m = "\nCRASH: host fault (guest memory access outside mapped range?) addr="; write(2, m, strlen(m));
  char b[32]; unsigned long long a = (unsigned long long)si->si_addr; int n = 0; char t[24]; do { t[n++] = "0123456789abcdef"[a & 15]; a >>= 4; } while (a);
  for (int i = 0; i < n; i++) b[i] = t[n - 1 - i]; b[n++] = '\n'; write(2, b, n);
  { unsigned long off = (unsigned long)si->si_addr - (unsigned long)g_mem; rtv_log("guest address of fault: %08lx (thread %s)\n", off, gs_cur_name());
    CPU* cp = gs_cpu(gs_cur()); if (cp) { for (int i = 1; i < 32; i += 4) rtv_log("r%-2d=%08x r%-2d=%08x r%-2d=%08x r%-2d=%08x\n", i, cp->r[i], i+1, cp->r[i+1], i+2, cp->r[i+2], i+3 < 32 ? i+3 : 0, i+3 < 32 ? cp->r[i+3] : 0); } }
  { CPU* cp2 = gs_cpu(gs_cur()); if (cp2) { u32 sp = cp2->r[29]; rtv_log("sysfont cache [08b0e0ac]=%08x\n", LD32(0x08b0e0ac)); rtv_log("stack @%08x:", sp); for (int i = 0; i < 16; i++) rtv_log(" %08x", LD32(sp + i * 4)); rtv_log("\n"); } }
  void* bt[40]; int k = backtrace(bt, 40); backtrace_symbols_fd(bt, k, 2); _exit(139); (void)sg;
}
static void install_segv(void) { struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_sigaction = rtv_segv; sa.sa_flags = SA_SIGINFO; sigaction(SIGSEGV, &sa, NULL); sigaction(SIGBUS, &sa, NULL); }
#else
static void install_segv(void) {}
#endif
void mem_init(void) {
  install_segv();
#ifdef _WIN32
  g_mem = VirtualAlloc(NULL, 0x40000000u, MEM_RESERVE, PAGE_NOACCESS);
#else
  g_mem = mmap(NULL, 0x40000000u, PROT_NONE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_NORESERVE, -1, 0);
  if (g_mem == MAP_FAILED) g_mem = NULL;
#endif
  if (!g_mem) rtv_fatal("cannot reserve guest address space");
  commit(RAM_BASE, RAM_SIZE); commit(VRAM_BASE, VRAM_SIZE); commit(SCRATCH, SCRATCH_SZ);
  const char* t = getenv("RTV_TRACE"); g_trace = t && *t == '1';
}

// ---- image loader: flat, already relocated to PSP_BASE ----
int load_image(const char* path) {
  FILE* f = fopen(path, "rb"); if (!f) return -1;
  fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
  if (fread(g_mem + PSP_BASE, 1, n, f) != (size_t)n) { fclose(f); return -2; }
  fclose(f); return (int)n;
}

// ---- guest heap: user partition above the image ----
typedef struct Blk { u32 addr, size; int used; char name[24]; struct Blk* next; } Blk;
static Blk* heap_head;
#define HEAP_LO 0x08BF0000u
#define HEAP_HI (RAM_BASE + RAM_SIZE)
static void heap_init(void) {
  heap_head = calloc(1, sizeof(Blk)); heap_head->addr = HEAP_LO; heap_head->size = HEAP_HI - HEAP_LO;
}
static u32 al(u32 v, u32 a) { return (v + a - 1) & ~(a - 1); }
u32 guest_alloc(u32 size, u32 align, int high, const char* name) {
  if (!heap_head) heap_init();
  if (align < 64) align = 64; size = al(size ? size : 1, 64);
  Blk* pick = NULL; u32 paddr = 0;
  for (Blk* b = heap_head; b; b = b->next) {
    if (b->used) continue;
    u32 start = al(b->addr, align), end = b->addr + b->size;
    if (high) { if (end < size) continue; start = (end - size) & ~(align - 1); if (start < b->addr) continue; }
    else if (start + size > end) continue;
    if (start + size > end) continue;
    pick = b; paddr = start; if (!high) break; // for high keep scanning for the last fit
  }
  if (!pick) return 0;
  Blk *pre = NULL, *post = NULL;
  if (paddr > pick->addr) { pre = calloc(1, sizeof(Blk)); pre->addr = pick->addr; pre->size = paddr - pick->addr; }
  u32 pend = pick->addr + pick->size;
  if (paddr + size < pend) { post = calloc(1, sizeof(Blk)); post->addr = paddr + size; post->size = pend - (paddr + size); }
  // rewrite pick as the used block
  Blk* nx = pick->next; pick->addr = paddr; pick->size = size; pick->used = 1; strncpy(pick->name, name ? name : "", 23);
  if (post) { post->next = nx; pick->next = post; }
  if (pre) { // insert pre before pick: find predecessor
    if (heap_head == pick) { pre->next = pick; heap_head = pre; }
    else { Blk* p = heap_head; while (p->next != pick) p = p->next; p->next = pre; pre->next = pick; }
  }
  memset(g_mem + GP(paddr), 0, size);
  return paddr;
}
void guest_free(u32 addr) {
  for (Blk* b = heap_head; b; b = b->next) if (b->used && b->addr == addr) { b->used = 0; break; }
  for (Blk* b = heap_head; b && b->next;) { // coalesce
    if (!b->used && !b->next->used) { Blk* d = b->next; b->size += d->size; b->next = d->next; free(d); } else b = b->next;
  }
}
u32 guest_free_bytes(void) { u32 t = 0; if (!heap_head) heap_init(); for (Blk* b = heap_head; b; b = b->next) if (!b->used) t += b->size; return t; }
u32 guest_max_free(void) { u32 m = 0; if (!heap_head) heap_init(); for (Blk* b = heap_head; b; b = b->next) if (!b->used && b->size > m) m = b->size; return m; }
