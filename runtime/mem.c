#include "rtv_hle.h"
#include <pthread.h>
#include <stdarg.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#include <io.h>
#else
#include <sys/mman.h>
#include <execinfo.h>
#include <limits.h>
#include <unistd.h>
#endif

u8* g_mem;
int g_trace;

static FILE* g_log_file;
#ifdef _WIN32
static HANDLE g_log_handle=INVALID_HANDLE_VALUE;
#else
static int g_log_fd=-1;
#endif
static pthread_mutex_t g_log_lock=PTHREAD_MUTEX_INITIALIZER;
void rtv_log(const char* fmt, ...) {
  va_list ap,copy; va_start(ap,fmt); va_copy(copy,ap);
  pthread_mutex_lock(&g_log_lock);
  vfprintf(stderr,fmt,ap); fflush(stderr);
  if (g_log_file) { vfprintf(g_log_file,fmt,copy); fflush(g_log_file); }
  pthread_mutex_unlock(&g_log_lock);
  va_end(copy); va_end(ap);
}

int (*guest_state)(char* text,size_t size,uintptr_t fault);

#ifdef _WIN32
static LONG WINAPI rtv_unhandled_exception(EXCEPTION_POINTERS* e) {
  DWORD code=e&&e->ExceptionRecord?e->ExceptionRecord->ExceptionCode:0;
  void* at=e&&e->ExceptionRecord?e->ExceptionRecord->ExceptionAddress:NULL;
  if (g_log_handle!=INVALID_HANDLE_VALUE) {
    uintptr_t base=(uintptr_t)GetModuleHandleW(NULL);
    uintptr_t fault=code==EXCEPTION_ACCESS_VIOLATION && e->ExceptionRecord->NumberParameters>=2
      ? e->ExceptionRecord->ExceptionInformation[1] : 0;
    char message[256]; int n=snprintf(message,sizeof message,
      "\r\nCRASH: unhandled Windows exception 0x%08lx at %p (exe base %p, access %p, guest base %p)\r\n",
      (unsigned long)code,at,(void*)base,(void*)fault,(void*)g_mem);
    DWORD written;
    if (n>0) WriteFile(g_log_handle,message,(DWORD)n,&written,NULL);
    char state[1024]; n=guest_state ? guest_state(state,sizeof state,fault) : 0;
    if (n>0) WriteFile(g_log_handle,state,(DWORD)n,&written,NULL);
    FlushFileBuffers(g_log_handle);
  }
  return EXCEPTION_EXECUTE_HANDLER;
}
#endif

void rtv_log_init(void) {
#ifdef _WIN32
  wchar_t path[MAX_PATH],previous[MAX_PATH]; DWORD n=GetModuleFileNameW(NULL,path,MAX_PATH);
  if (n && n<MAX_PATH) {
    wchar_t* slash=wcsrchr(path,L'\\'); if (slash) slash[1]=0; else path[0]=0;
    if (wcslen(path)+18<MAX_PATH) {
      wcscpy(previous,path); wcscat(previous,L"rtv.log");
      wchar_t old[MAX_PATH]; wcscpy(old,path); wcscat(old,L"rtv.previous.log");
      MoveFileExW(previous,old,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH);
      g_log_file=_wfopen(previous,L"w");
      if (g_log_file) {
        setvbuf(g_log_file,NULL,_IONBF,0);
        g_log_handle=(HANDLE)_get_osfhandle(_fileno(g_log_file));
      }
    }
  }
  SetUnhandledExceptionFilter(rtv_unhandled_exception);
#else
  char exe[PATH_MAX],path[PATH_MAX],previous[PATH_MAX]; ssize_t n=readlink("/proc/self/exe",exe,sizeof exe-1);
  if (n>0) {
    exe[n]=0; char* slash=strrchr(exe,'/'); if (slash) slash[1]=0; else exe[0]=0;
    if (snprintf(path,sizeof path,"%srtv.log",exe)<(int)sizeof path &&
        snprintf(previous,sizeof previous,"%srtv.previous.log",exe)<(int)sizeof previous) {
      rename(path,previous); g_log_file=fopen(path,"w");
      if (g_log_file) { setvbuf(g_log_file,NULL,_IONBF,0); g_log_fd=fileno(g_log_file); }
    }
  }
#endif
  if (g_log_file) rtv_log("\n--- RTV session started ---\n");
}

void rtv_fatal(const char* fmt, ...) {
  char message[4096]; va_list ap; va_start(ap,fmt); vsnprintf(message,sizeof message,fmt,ap); va_end(ap);
  rtv_log("FATAL: %s\n",message);
#ifndef _WIN32
  { void* bt[32]; int n=backtrace(bt,32); char** symbols=backtrace_symbols(bt,n); if (symbols) { for (int i=0;i<n;i++) rtv_log("  %s\n",symbols[i]); free(symbols); } }
#endif
  exit(1);
}

u64 now_us(void) {
#ifdef _WIN32
  static LARGE_INTEGER f; LARGE_INTEGER n; if (!f.QuadPart) QueryPerformanceFrequency(&f); QueryPerformanceCounter(&n);
  return (u64)(n.QuadPart * 1000000ull / f.QuadPart);
#else
  struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (u64)ts.tv_sec*1000000ull + ts.tv_nsec/1000;
#endif
}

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
static void crash_write(const char* text,size_t n) {
  write(2,text,n);
  if (g_log_fd>=0) write(g_log_fd,text,n);
}
static void rtv_segv(int sg, siginfo_t* si, void* uc) {
  (void)uc; const char* m = "\nCRASH: host fault (guest memory access outside mapped range?) addr="; crash_write(m,strlen(m));
  char b[32]; unsigned long long a = (unsigned long long)si->si_addr; int n = 0; char t[24]; do { t[n++] = "0123456789abcdef"[a & 15]; a >>= 4; } while (a);
  for (int i = 0; i < n; i++) b[i] = t[n - 1 - i]; b[n++] = '\n'; crash_write(b,n);
  char state[1024]; n = guest_state ? guest_state(state, sizeof state, (uintptr_t)si->si_addr) : 0; if (n > 0) crash_write(state, n);
#ifdef RTV_FTRACE
  extern void ftrace_dump(unsigned); ftrace_dump(400);
#endif
  void* bt[40]; int k = backtrace(bt, 40); backtrace_symbols_fd(bt, k, 2); if (g_log_fd>=0) backtrace_symbols_fd(bt,k,g_log_fd); _exit(139); (void)sg;
}
static void install_segv(void) { struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_sigaction = rtv_segv; sa.sa_flags = SA_SIGINFO; sigaction(SIGSEGV, &sa, NULL); sigaction(SIGBUS, &sa, NULL); }
#else
static void install_segv(void) {}
#endif
int guest_mapped(u32 addr,u64 bytes) {
  u32 p=GP(addr);
  return (p>=GUEST_RAM_BASE && p<GUEST_RAM_END && bytes<=GUEST_RAM_END-p) ||
         (p>=VRAM_BASE && p<VRAM_BASE+VRAM_SIZE && bytes<=VRAM_BASE+VRAM_SIZE-p) ||
         (p>=SCRATCH && p<SCRATCH+SCRATCH_SZ && bytes<=SCRATCH+SCRATCH_SZ-p);
}

void mem_init(void) {
  install_segv();
#ifdef _WIN32
  g_mem = VirtualAlloc(NULL, 0x40000000u, MEM_RESERVE, PAGE_NOACCESS);
#else
  g_mem = mmap(NULL, 0x40000000u, PROT_NONE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_NORESERVE, -1, 0);
  if (g_mem == MAP_FAILED) g_mem = NULL;
#endif
  if (!g_mem) rtv_fatal("cannot reserve guest address space");
  rtv_log("Guest RAM: %u MiB\n",GUEST_RAM_SIZE >> 20);
  commit(GUEST_RAM_BASE, GUEST_RAM_SIZE); commit(VRAM_BASE, VRAM_SIZE); commit(SCRATCH, SCRATCH_SZ);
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
static u32 heap_used, heap_peak, heap_blocks;
static int heap_trace;
#define HEAP_LO 0x08BF0000u
#define HEAP_HI GUEST_RAM_END
static void heap_init(void) {
  heap_trace = getenv("RTV_MEMSTATS") != NULL;
  heap_head = calloc(1, sizeof(Blk));
  if (!heap_head) rtv_fatal("Cannot initialize guest heap");
  heap_head->addr = HEAP_LO; heap_head->size = HEAP_HI - HEAP_LO;
}
void guest_heap_report(unsigned frame) {
  if (!heap_trace) return;
  rtv_log("Heap frame=%u used=%u peak=%u blocks=%u free=%u largest=%u\n",
          frame,heap_used,heap_peak,heap_blocks,guest_free_bytes(),guest_max_free());
}
static u32 alloc_failed(const char* name,u32 size) {
  rtv_log("Allocation failed: %.23s requested=%u free=%u largest=%u blocks=%u\n",
          name ? name : "unknown",size,guest_free_bytes(),guest_max_free(),heap_blocks);
  return 0;
}
static u32 al(u32 v, u32 a) { return (v + a - 1) & ~(a - 1); }
u32 guest_alloc(u32 size, u32 align, int high, const char* name) {
  if (!heap_head) heap_init();
  if (align < 64) align = 64;
  if (size > HEAP_HI-HEAP_LO || align > GUEST_RAM_SIZE || (align & (align-1)))
    return alloc_failed(name,size);
  size = al(size ? size : 1, 64);
  Blk* pick = NULL; u32 paddr = 0;
  for (Blk* b = heap_head; b; b = b->next) {
    if (b->used) continue;
    u32 start = al(b->addr, align), end = b->addr + b->size;
    if (high) { if (end < size) continue; start = (end - size) & ~(align - 1); if (start < b->addr) continue; }
    else if (start + size > end) continue;
    if (start + size > end) continue;
    pick = b; paddr = start; if (!high) break; // for high keep scanning for the last fit
  }
  if (!pick) return alloc_failed(name,size);
  Blk *pre = NULL, *post = NULL;
  if (paddr > pick->addr) { pre = calloc(1, sizeof(Blk)); if (!pre) return alloc_failed(name,size); pre->addr = pick->addr; pre->size = paddr - pick->addr; }
  u32 pend = pick->addr + pick->size;
  if (paddr + size < pend) { post = calloc(1, sizeof(Blk)); if (!post) { free(pre); return alloc_failed(name,size); } post->addr = paddr + size; post->size = pend - (paddr + size); }
  // rewrite pick as the used block
  Blk* nx = pick->next; pick->addr = paddr; pick->size = size; pick->used = 1; strncpy(pick->name, name ? name : "", 23);
  if (post) { post->next = nx; pick->next = post; }
  if (pre) { // insert pre before pick: find predecessor
    if (heap_head == pick) { pre->next = pick; heap_head = pre; }
    else { Blk* p = heap_head; while (p->next != pick) p = p->next; p->next = pre; pre->next = pick; }
  }
  heap_blocks++;
  heap_used += size;
  if (heap_used > heap_peak) heap_peak = heap_used;
  if (heap_trace && size >= (1u<<20)) rtv_log("Heap allocated %s %u at %08x\n",pick->name,size,paddr);
  memset(g_mem + GP(paddr), 0, size);
  return paddr;
}
void guest_free(u32 addr) {
  for (Blk* b = heap_head; b; b = b->next) if (b->used && b->addr == addr) {
    if (heap_trace && b->size >= (1u<<20)) rtv_log("Heap freed %s %u at %08x\n",b->name,b->size,addr);
    heap_blocks--;
    heap_used -= b->size;
    b->used = 0;
    break;
  }
  for (Blk* b = heap_head; b && b->next;) { // coalesce
    if (!b->used && !b->next->used) { Blk* d = b->next; b->size += d->size; b->next = d->next; free(d); } else b = b->next;
  }
}
u32 guest_free_bytes(void) { u32 t = 0; if (!heap_head) heap_init(); for (Blk* b = heap_head; b; b = b->next) if (!b->used) t += b->size; return t; }
u32 guest_max_free(void) { u32 m = 0; if (!heap_head) heap_init(); for (Blk* b = heap_head; b; b = b->next) if (!b->used && b->size > m) m = b->size; return m; }
