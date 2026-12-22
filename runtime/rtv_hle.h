#pragma once
#include "rtv_rt.h"
#include <stdio.h>
#include <stdlib.h>

// The game sizes its streaming heap from the available user partition.
// 32 MiB runs out at the MG42 checkpoint in Altavilla.
#define GUEST_RAM_BASE 0x08000000u
#define GUEST_RAM_SIZE (256u << 20)
#define GUEST_RAM_END (GUEST_RAM_BASE + GUEST_RAM_SIZE)

typedef struct { u32 addr; const char* lib; u32 nid; const char* name; } StubInfo;
extern const StubInfo g_stubs[];
extern const unsigned g_stubs_n;

typedef void (*HleFn)(CPU*);
typedef struct { const char* name; HleFn fn; } HleReg;
void hle_add(const HleReg* regs, unsigned n);

// guest ABI helpers
#define A0 (c->r[4])
#define A1 (c->r[5])
#define A2 (c->r[6])
#define A3 (c->r[7])
#define A4 (c->r[8])
#define A5 (c->r[9])
#define RET(v) (c->r[2] = (u32)(v))
#define RET64(v) do { u64 _v=(u64)(v); c->r[2]=(u32)_v; c->r[3]=(u32)(_v>>32); } while(0)

static inline const char* gstr(u32 a) { return a ? (const char*)(g_mem + GP(a)) : "(null)"; }
static inline void* gptr(u32 a) { return g_mem + GP(a); }

extern int g_trace;                       // RTV_TRACE=1
void rtv_log(const char* fmt, ...);
void rtv_log_init(void);
void rtv_fatal(const char* fmt, ...) __attribute__((noreturn));

// memory / loader (mem.c)
#define PSP_BASE   0x08810000u
void mem_init(void);
void guest_heap_report(unsigned frame);
int guest_mapped(u32 addr,u64 bytes);
extern int (*guest_state)(char* text,size_t size,uintptr_t fault);   // crash report hook, set by the scheduler
u32  guest_alloc(u32 size, u32 align, int high, const char* name);   // returns guest addr or 0
void guest_free(u32 addr);
u32  guest_free_bytes(void);
u32  guest_max_free(void);
int  load_image(const char* path);

// time
u64 now_us(void);

// scheduler (sched.c)
typedef struct GThread GThread;
extern GThread* g_cur;
CPU* gs_cpu(GThread* t);
void gs_init(void);
GThread* gs_cur(void);
const char* gs_cur_name(void);
int  gs_create_thread(const char* name, u32 entry, int prio, u32 stack_size, u32 attr);
int  gs_start_thread(int uid, u32 argsize, u32 argp);
void gs_exit_current(int status, int remove) __attribute__((noreturn));
int  gs_delete_thread(int uid, int terminate);
int  gs_wait_thread_end(int uid, u32 timeout_ptr);
int  gs_change_prio(int uid, int prio);
int  gs_cur_prio(void);

void gs_yield(void);
void gs_delay(u64 us);
void gs_after_hle(CPU* c);             // preemption / interrupt check after every HLE call
void gs_run_main(u32 entry, u32 argc, u32 argv);

// sync objects (sched.c)
int  sema_create(const char* name, u32 attr, int init, int max);
int  sema_delete(int uid);
int  sema_signal(int uid, int n);
int  sema_wait(int uid, int n, u32 timeout_ptr, int cb);
int  evf_create(const char* name, u32 attr, u32 init);
int  evf_delete(int uid);
int  evf_set(int uid, u32 bits);
int  evf_clear(int uid, u32 bits);
int  evf_wait(int uid, u32 bits, u32 mode, u32 out_ptr, u32 timeout_ptr, int cb);
int  evf_refer(int uid, u32 info_ptr);

// vblank / display (hle_display.c)
void wait_vblank(int cb);
u64  vblank_count(void);
u64  vblank_time_us(u64 count);
void run_vblank_handlers(CPU* c);

// call a guest function from host on this thread's CPU; returns v0
u32 guest_call(CPU* c, u32 addr, u32 a0, u32 a1, u32 a2, u32 a3);
