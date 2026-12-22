// Cooperative, priority-based scheduler. Each guest thread is a host thread; exactly one runs
// at a time (GIL = g_big held by the running thread), mirroring the PSP's priority scheduling.
#include "rtv_hle.h"
#include <pthread.h>
#include <setjmp.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

enum { TS_DORMANT, TS_READY, TS_RUNNING, TS_WAIT };
enum { W_NONE, W_DELAY, W_SEMA, W_EVF, W_VBLANK, W_END, W_SLEEP };

#define ERR_TIMEOUT 0x800201A8u
#define ERR_UNKNOWN_THID 0x80020197u
#define ERR_UNKNOWN_SEMID 0x80020199u
#define ERR_UNKNOWN_EVFID 0x8002019Au
#define ERR_NOT_DORMANT 0x800201A2u
#define ERR_SEMA_ZERO 0x800201AAu
#define ERR_ILLEGAL_COUNT 0x800201BDu

struct GThread {
  int uid, used; char name[32]; u32 entry; int prio; u32 stack_base, stack_size, attr;
  int state, wait, timed_out; u64 wake_us; u64 seq; int wait_obj, wait_n; u32 wait_bits, wait_mode, wait_out;
  CPU cpu; pthread_t th; pthread_cond_t cv; int host_started, remove; jmp_buf exit_jb; int exit_status;
  u32 arg_size, arg_ptr;
};
#define MAXT 64
static GThread g_threads[MAXT];
static GThread g_host;               // the process' original thread; idles forever
GThread* g_cur;
static pthread_mutex_t g_big = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t stopped = PTHREAD_COND_INITIALIZER;
static int g_uid = 0x1000; static u64 g_seq;
static u64 g_last_vbl;

CPU* gs_cpu(GThread* t) { return &t->cpu; }
GThread* gs_cur(void) { return g_cur; }
const char* gs_cur_name(void) { return g_cur ? g_cur->name : "?"; }
static GThread* by_uid(int uid) { for (int i = 0; i < MAXT; i++) if (g_threads[i].used && g_threads[i].uid == uid) return &g_threads[i]; return NULL; }

// Describe the faulting guest access and the registers. Runs inside the crash handlers, so it only formats.
static int thread_state(char* text, size_t size, uintptr_t fault) {
  if (!g_cur) return 0;
  uintptr_t base = (uintptr_t)g_mem; int n = snprintf(text, size, "Guest thread %s", g_cur->name);
  if (fault >= base && fault - base < 0x40000000u) n += snprintf(text + n, size - n, ", access %08x", (u32)(fault - base));
  for (int i = 0; i < 32; i++) n += snprintf(text + n, size - n, "%sr%d=%08x", i % 8 ? " " : "\r\n  ", i, g_cur->cpu.r[i]);
  return n + snprintf(text + n, size - n, "\r\n");
}

void gs_init(void) {
  guest_state = thread_state;
  pthread_mutex_lock(&g_big);
  pthread_cond_init(&g_host.cv, NULL); g_host.used = 0; g_host.state = TS_RUNNING; g_host.prio = 0; strcpy(g_host.name, "host");
  g_cur = &g_host; g_last_vbl = vblank_count();
}

static void wake(GThread* t, int timed_out) { t->state = TS_READY; t->wait = W_NONE; t->wake_us = 0; t->timed_out = timed_out; }

static void check_timers(void) {
  u64 n = now_us(); u64 vb = vblank_count();
  for (int i = 0; i < MAXT; i++) {
    GThread* t = &g_threads[i]; if (!t->used || t->state != TS_WAIT) continue;
    if (t->wake_us && n >= t->wake_us) wake(t, t->wait != W_DELAY);
    else if (t->wait == W_VBLANK && vb != g_last_vbl) wake(t, 0);
  }
  g_last_vbl = vb;
}

static GThread* pick_next(GThread* me, int include_me) {
  GThread* best = NULL; int start = me && me->used ? (int)(me - g_threads) : -1;
  for (int k = 1; k <= MAXT; k++) {
    int i = (start + k + MAXT) % MAXT; if (start < 0) i = k - 1;
    GThread* t = &g_threads[i]; if (!t->used) continue;
    // The blocked caller may have become ready while the scheduler was idle.
    if (t == me) { if (!include_me || (t->state != TS_RUNNING && t->state != TS_READY)) continue; }
    else if (t->state != TS_READY) continue;
    if (!best || t->prio < best->prio) best = t;
  }
  return best;
}

static void* thread_main(void* p);
static void start_host(GThread* t) {
  t->host_started = 1; pthread_cond_init(&t->cv, NULL);
  pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setstacksize(&at, 64u << 20); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
  int err = pthread_create(&t->th, &at, thread_main, t);
  pthread_attr_destroy(&at);
  if (err) rtv_fatal("pthread_create failed");
}

// give the CPU to the best runnable thread. `me` already has its new state set.
static void switch_from(GThread* me) {
  GThread* next;
  for (;;) {
  check_timers();
    next = pick_next(me, 1);
    if (next) break;
    // idle: sleep until the earliest timed wake or next vblank (if anyone waits for it)
    u64 n = now_us(), soon = 0; int vbl = 0;
    for (int i = 0; i < MAXT; i++) { GThread* t = &g_threads[i]; if (!t->used || t->state != TS_WAIT) continue;
      if (t->wake_us && (!soon || t->wake_us < soon)) soon = t->wake_us; if (t->wait == W_VBLANK) vbl = 1; }
    if (vbl) { u64 nv = vblank_time_us(g_last_vbl + 1); if (!soon || nv < soon) soon = nv; }
    if (!soon) { rtv_log("DEADLOCK: no runnable thread and nothing to wait for. Threads:\n");
      for (int i = 0; i < MAXT; i++) { GThread* t = &g_threads[i]; if (t->used) rtv_log("  %-16s uid=%x state=%d wait=%d obj=%x\n", t->name, t->uid, t->state, t->wait, t->wait_obj); }
      fflush(stderr); exit(2); }
    if (soon > n) { u64 d = soon - n;
#ifdef _WIN32
      Sleep((DWORD)((d + 999) / 1000));
#else
      struct timespec ts = { (time_t)(d / 1000000), (long)(d % 1000000) * 1000 }; nanosleep(&ts, NULL);
#endif
    }
  }
  if (next == me) { me->state = TS_RUNNING; g_cur = me; return; }
  next->state = TS_RUNNING; g_cur = next;
  if (!next->host_started) start_host(next); else pthread_cond_signal(&next->cv);
  if (me->state == TS_DORMANT) return;              // exiting thread: just leave
  while (g_cur != me && !me->remove) pthread_cond_wait(&me->cv, &g_big);
  if (me->remove) longjmp(me->exit_jb, 1);
}

static void block(int why, int obj, u64 timeout_us) {
  GThread* me = g_cur; me->state = TS_WAIT; me->wait = why; me->wait_obj = obj; me->timed_out = 0; me->seq = ++g_seq;
  me->wake_us = timeout_us ? now_us() + timeout_us : 0;
  switch_from(me);
}

void gs_yield(void) { GThread* me = g_cur; me->state = TS_READY; switch_from(me); }
void gs_delay(u64 us) { if (us == 0) { gs_yield(); return; } block(W_DELAY, 0, us); }
void wait_vblank(int cb) { (void)cb; block(W_VBLANK, 0, 0); }

// RTV_DUMP_THREADS_AT=<vblank number>: dump every guest thread's scheduler state once (debugging stalls)
static void dump_threads(void) {
  static const char* st[] = {"dormant", "ready", "running", "wait"}; static const char* wt[] = {"-", "delay", "sema", "evf", "vblank", "thread-end", "sleep"};
  { const char* e = getenv("RTV_DUMP2"); if (e) { char spec[256]; strncpy(spec, e, 255); spec[255] = 0;
      for (char* tok = strtok(spec, ","); tok; tok = strtok(NULL, ",")) { unsigned a = 0, n = 16; sscanf(tok, "%x:%u", &a, &n);
        rtv_log("dump %08x:", a); for (unsigned i = 0; i < n; i++) { if (i % 8 == 0) rtv_log("\n  %08x:", a + i * 4); rtv_log(" %08x", LD32(a + i * 4)); } rtv_log("\n"); } } }
  rtv_log("--- guest threads ---\n");
  for (int i = 0; i < MAXT; i++) { GThread* t = &g_threads[i]; if (!t->used) continue;
    rtv_log("uid=%04x %-16s entry=%08x prio=%3d %-8s wait=%s obj=%04x bits=%08x mode=%x ra=%08x\n", t->uid, t->name, t->entry, t->prio, st[t->state], wt[t->wait], t->wait_obj, t->wait_bits, t->wait_mode, t->cpu.r[31]); }
}
#ifndef _WIN32
// RTV_WATCHDOG=<sec>: if no HLE call happens for that long, make the running guest thread dump its host backtrace (spin-loop finder)
#include <execinfo.h>
#include <signal.h>
#include <unistd.h>
static volatile u64 g_last_hle_us;
static void wd_sig(int sg) { (void)sg; void* bt[48]; int k = backtrace(bt, 48); const char m[] = "\nWATCHDOG backtrace of running guest thread:\n"; write(2, m, sizeof m - 1); backtrace_symbols_fd(bt, k, 2); CPU* cp = gs_cpu(gs_cur());
  if (cp) { char b[64]; for (int i = 1; i < 32; i++) { int n = snprintf(b, sizeof b, "r%d=%08x%c", i, cp->r[i], i % 8 == 7 ? '\n' : ' '); write(2, b, n); } write(2, "\n", 1); } _exit(3); }
static void* wd_main(void* a) { int secs = (int)(long)a; for (;;) { usleep(500000); if (now_us() - g_last_hle_us > (u64)secs * 1000000ull) { pthread_kill(gs_cur()->th, SIGUSR1); sleep(5); _exit(4); } } return NULL; }
// RTV_PROF=<seconds>: sample the running guest thread every 4 ms; after that many seconds print the hottest lifted functions and exit.
#define PROF_MAX 20000
static void* g_prof_bt[PROF_MAX][6]; static volatile int g_prof_n;
static void prof_sig(int sg) { (void)sg; if (g_prof_n < PROF_MAX) { void* bt[8]; int k = backtrace(bt, 8); for (int i = 0; i < 6; i++) g_prof_bt[g_prof_n][i] = i + 2 < k ? bt[i + 2] : NULL; g_prof_n++; } }
static int cmp_str(const void* a, const void* b) { return strcmp(*(char* const*)a, *(char* const*)b); }
static void* prof_main(void* a) {
  int secs = (int)(long)a; for (int i = 0; i < secs * 250; i++) { usleep(4000); GThread* t = gs_cur(); if (t) pthread_kill(t->th, SIGUSR2); }
  int n = g_prof_n; static char* names[PROF_MAX]; for (int i = 0; i < n; i++) { char** sy = backtrace_symbols(g_prof_bt[i], 6); names[i] = strdup("?");
    for (int k = 0; k < 6 && sy; k++) { char* p = strstr(sy[k], "(f_"); if (!p) p = strstr(sy[k], "(vfpu"); if (!p) p = strstr(sy[k], "(ge_"); if (!p) p = strstr(sy[k], "(rtv_"); if (p) { char* q = strchr(p, '+'); if (!q) q = strchr(p, ')'); free(names[i]); names[i] = strndup(p + 1, (size_t)(q - p - 1)); break; } } free(sy); }
  qsort(names, (size_t)n, sizeof *names, cmp_str);
  fprintf(stderr, "PROF %d samples\n", n); typedef struct { char* nm; int c; } E; static E es[PROF_MAX]; int ne = 0;
  for (int i = 0; i < n; i++) { if (ne && !strcmp(es[ne - 1].nm, names[i])) es[ne - 1].c++; else { es[ne].nm = names[i]; es[ne].c = 1; ne++; } }
  for (int pass = 0; pass < 25 && pass < ne; pass++) { int bi = pass; for (int j = pass; j < ne; j++) if (es[j].c > es[bi].c) bi = j; E t = es[pass]; es[pass] = es[bi]; es[bi] = t; fprintf(stderr, "  %5d %s\n", es[pass].c, es[pass].nm); }
  fflush(stderr); _exit(0); return NULL; }
static void wd_init(void) { { const char* pe = getenv("RTV_PROF"); if (pe) { signal(SIGUSR2, prof_sig); pthread_t t; pthread_create(&t, NULL, prof_main, (void*)(long)atoi(pe)); pthread_detach(t); } }
  const char* e = getenv("RTV_WATCHDOG"); if (!e) return; signal(SIGUSR1, wd_sig); pthread_t t; pthread_create(&t, NULL, wd_main, (void*)(long)atoi(e)); pthread_detach(t); }
#else
static volatile u64 g_last_hle_us; static void wd_init(void) {}
#endif
void gs_after_hle(CPU* c) {
  { static int inited; if (!inited) { inited = 1; wd_init(); } g_last_hle_us = now_us(); }
  { static int at = -2; static int done; if (at == -2) { const char* e = getenv("RTV_DUMP_THREADS_AT"); at = e ? atoi(e) : -1; }
    if (at >= 0 && !done && (int)vblank_count() >= at) { done = 1; dump_threads(); } }
  { extern void ge_deliver(CPU*); ge_deliver(c); }
  { extern void net_poll(CPU*); net_poll(c); }
  check_timers();
  run_vblank_handlers(c);
  GThread* me = g_cur; if (!me || me->state != TS_RUNNING) return;
  GThread* b = pick_next(me, 0);
  if (b && b->prio < me->prio) { me->state = TS_READY; switch_from(me); }
}

static void thread_end_wake(GThread* t) {
  for (int i = 0; i < MAXT; i++) { GThread* w = &g_threads[i]; if (w->used && w->state == TS_WAIT && w->wait == W_END && w->wait_obj == t->uid) { wake(w, 0); } }
}

static void* thread_main(void* p) {
  GThread* t = p;
  pthread_mutex_lock(&g_big);
  while (g_cur != t) pthread_cond_wait(&t->cv, &g_big);
  if (setjmp(t->exit_jb) == 0) {
    CPU* c = &t->cpu; memset(c, 0, sizeof *c);
    u32 top = t->stack_base + t->stack_size;
    u32 argp = 0;
    if (t->arg_size) { top -= (t->arg_size + 15) & ~15u; argp = top; if (t->arg_ptr) memcpy(g_mem + GP(argp), g_mem + GP(t->arg_ptr), t->arg_size); }
    c->r[29] = top - 64; c->r[4] = t->arg_size; c->r[5] = argp; c->r[26] = t->stack_base;
    call_ind(c, t->entry);
    t->exit_status = (int)c->r[2];
  }
  t->state = TS_DORMANT; t->host_started = 0;
  pthread_cond_destroy(&t->cv);
  if (g_cur != t) {
    // A different thread is deleting this parked worker. It owns cleanup.
    pthread_cond_signal(&stopped);
  } else {
    thread_end_wake(t);
    if (t->remove) { guest_free(t->stack_base); t->used = 0; }
    switch_from(t);
  }
  pthread_mutex_unlock(&g_big);
  return NULL;
}

int gs_create_thread(const char* name, u32 entry, int prio, u32 stack_size, u32 attr) {
  GThread* t = NULL; for (int i = 0; i < MAXT; i++) if (!g_threads[i].used) { t = &g_threads[i]; break; }
  if (!t) return 0x80020190;
  if (stack_size < 0x1000) stack_size = 0x1000;
  u32 stk = guest_alloc(stack_size, 256, 1, "stack"); if (!stk) return 0x80020190;
  memset(t, 0, sizeof *t); t->used = 1; t->uid = g_uid++; strncpy(t->name, name, 31); t->entry = entry; t->prio = prio;
  t->stack_base = stk; t->stack_size = stack_size; t->attr = attr; t->state = TS_DORMANT;
  return t->uid;
}
int gs_start_thread(int uid, u32 argsize, u32 argp) {
  GThread* t = by_uid(uid); if (!t) return ERR_UNKNOWN_THID; if (t->state != TS_DORMANT) return ERR_NOT_DORMANT;
  t->arg_size = argsize; t->arg_ptr = argp; t->state = TS_READY; return 0;
}
void gs_exit_current(int status, int remove) {
  GThread* t = g_cur;
  t->exit_status = status;
  t->remove = remove;
  longjmp(t->exit_jb, 1);
}
int gs_delete_thread(int uid, int terminate) {
  GThread* t = by_uid(uid);
  if (!t) return ERR_UNKNOWN_THID;
  if (t->state != TS_DORMANT) {
    if (!terminate) return 0x800201A4;
    if (t == g_cur) gs_exit_current(0, 1);
    // Wait for the parked worker to leave its condition variable before
    // reusing the slot, stack or saved CPU state.
    if (t->host_started) {
      t->remove = 1;
      pthread_cond_signal(&t->cv);
      while (t->host_started) pthread_cond_wait(&stopped, &g_big);
    }
    thread_end_wake(t);
  }
  guest_free(t->stack_base);
  t->used = 0;
  return 0;
}
int gs_wait_thread_end(int uid, u32 timeout_ptr) {
  GThread* t = by_uid(uid); if (!t) return ERR_UNKNOWN_THID; if (t->state == TS_DORMANT) return t->exit_status;
  block(W_END, uid, timeout_ptr ? *(u32*)gptr(timeout_ptr) : 0);
  if (g_cur->timed_out) return ERR_TIMEOUT; return 0;
}
int gs_change_prio(int uid, int prio) { GThread* t = uid == 0 ? g_cur : by_uid(uid); if (!t) return ERR_UNKNOWN_THID; t->prio = prio; return 0; }
int gs_cur_prio(void) { return g_cur->prio; }

void gs_run_main(u32 entry, u32 argc, u32 argv) {
  (void)argc; (void)argv;
  int uid = gs_create_thread("user_main", entry, 0x20, 0x40000, 0);
  if (uid < 0) rtv_fatal("cannot create main thread");
  u32 args = guest_alloc(64, 16, 0, "args"); strcpy((char*)gptr(args), "disc0:/PSP_GAME/SYSDIR/EBOOT.BIN");
  gs_start_thread(uid, 40, args);
  g_host.state = TS_WAIT; g_host.wait = W_SLEEP;
  for (;;) { // host parks; switch_from never returns to us unless everyone idles (it exits on deadlock)
    GThread* next = pick_next(NULL, 0);
    if (!next) rtv_fatal("no thread to run");
    next->state = TS_RUNNING; g_cur = next; start_host(next);
    while (1) pthread_cond_wait(&g_host.cv, &g_big);
  }
}

// ---------------- semaphores ----------------
typedef struct { int uid, used; char name[32]; u32 attr; int count, max; } Sema;
static Sema g_sema[128];
int sema_create(const char* name, u32 attr, int init, int max) {
  for (int i = 0; i < 128; i++) if (!g_sema[i].used) { Sema* s = &g_sema[i]; s->used = 1; s->uid = g_uid++; strncpy(s->name, name, 31); s->attr = attr; s->count = init; s->max = max; return s->uid; }
  return 0x80020190;
}
static Sema* sema_by(int uid) { for (int i = 0; i < 128; i++) if (g_sema[i].used && g_sema[i].uid == uid) return &g_sema[i]; return NULL; }
static void sema_wake(Sema* s) {
  for (;;) { GThread* best = NULL;
    for (int i = 0; i < MAXT; i++) { GThread* t = &g_threads[i]; if (!t->used || t->state != TS_WAIT || t->wait != W_SEMA || t->wait_obj != s->uid) continue;
      if (!best || ((s->attr & 0x100) ? t->prio < best->prio : t->seq < best->seq)) best = t; }
    if (!best || s->count < best->wait_n) return;
    s->count -= best->wait_n; wake(best, 0); }
}
int sema_delete(int uid) { Sema* s = sema_by(uid); if (!s) return ERR_UNKNOWN_SEMID; s->used = 0;
  for (int i = 0; i < MAXT; i++) { GThread* t = &g_threads[i]; if (t->used && t->state == TS_WAIT && t->wait == W_SEMA && t->wait_obj == uid) wake(t, 0); } return 0; }
int sema_signal(int uid, int n) { Sema* s = sema_by(uid); if (!s) return ERR_UNKNOWN_SEMID; if (s->count + n > s->max) return 0x800201BB; s->count += n; sema_wake(s); return 0; }
int sema_wait(int uid, int n, u32 timeout_ptr, int cb) {
  (void)cb; Sema* s = sema_by(uid); if (!s) return ERR_UNKNOWN_SEMID; if (n <= 0) return ERR_ILLEGAL_COUNT;
  if (s->count >= n) { s->count -= n; return 0; }
  g_cur->wait_n = n;
  block(W_SEMA, uid, timeout_ptr ? *(u32*)gptr(timeout_ptr) : 0);
  if (g_cur->timed_out) return ERR_TIMEOUT; return 0;
}

// ---------------- event flags ----------------
typedef struct { int uid, used; char name[32]; u32 attr, pattern; } Evf;
static Evf g_evf[128];
int evf_create(const char* name, u32 attr, u32 init) {
  for (int i = 0; i < 128; i++) if (!g_evf[i].used) { Evf* e = &g_evf[i]; e->used = 1; e->uid = g_uid++; strncpy(e->name, name, 31); e->attr = attr; e->pattern = init; return e->uid; }
  return 0x80020190;
}
static Evf* evf_by(int uid) { for (int i = 0; i < 128; i++) if (g_evf[i].used && g_evf[i].uid == uid) return &g_evf[i]; return NULL; }
static int evf_match(Evf* e, u32 bits, u32 mode) { return (mode & 1) ? ((e->pattern & bits) != 0) : ((e->pattern & bits) == bits); }
static void evf_apply(Evf* e, u32 bits, u32 mode, u32 out) {
  if (out) *(u32*)gptr(out) = e->pattern;
  if (mode & 0x10) e->pattern = 0; if (mode & 0x20) e->pattern &= ~bits;
}
static void evf_wake(Evf* e) {
  for (int again = 1; again;) { again = 0;
    for (int i = 0; i < MAXT; i++) { GThread* t = &g_threads[i]; if (!t->used || t->state != TS_WAIT || t->wait != W_EVF || t->wait_obj != e->uid) continue;
      if (evf_match(e, t->wait_bits, t->wait_mode)) { evf_apply(e, t->wait_bits, t->wait_mode, t->wait_out); wake(t, 0); again = 1; } } }
}
int evf_delete(int uid) { Evf* e = evf_by(uid); if (!e) return ERR_UNKNOWN_EVFID; e->used = 0;
  for (int i = 0; i < MAXT; i++) { GThread* t = &g_threads[i]; if (t->used && t->state == TS_WAIT && t->wait == W_EVF && t->wait_obj == uid) wake(t, 0); } return 0; }
int evf_set(int uid, u32 bits) { Evf* e = evf_by(uid); if (!e) return ERR_UNKNOWN_EVFID; e->pattern |= bits; evf_wake(e); return 0; }
int evf_clear(int uid, u32 bits) { Evf* e = evf_by(uid); if (!e) return ERR_UNKNOWN_EVFID; e->pattern &= bits; return 0; }
int evf_wait(int uid, u32 bits, u32 mode, u32 out_ptr, u32 timeout_ptr, int cb) {
  (void)cb; Evf* e = evf_by(uid); if (!e) return ERR_UNKNOWN_EVFID;
  if (evf_match(e, bits, mode)) { evf_apply(e, bits, mode, out_ptr); return 0; }
  g_cur->wait_bits = bits; g_cur->wait_mode = mode; g_cur->wait_out = out_ptr;
  block(W_EVF, uid, timeout_ptr ? *(u32*)gptr(timeout_ptr) : 0);
  if (g_cur->timed_out) { if (out_ptr) *(u32*)gptr(out_ptr) = e->used ? e->pattern : 0; return ERR_TIMEOUT; } return 0;
}
int evf_refer(int uid, u32 info_ptr) { Evf* e = evf_by(uid); if (!e) return ERR_UNKNOWN_EVFID;
  u32* p = (u32*)gptr(info_ptr); memset(p, 0, 52); p[0] = 52; strncpy((char*)(p + 1), e->name, 31); p[9] = e->attr; p[10] = 0; p[11] = e->pattern; return 0; }

void sleep_current(void) { block(W_SLEEP, 0, 0); }
