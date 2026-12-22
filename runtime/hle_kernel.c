#include "rtv_hle.h"
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif
extern void sleep_current(void);

#define H(n) static void h_##n(CPU* c)
#define R(n) {#n, h_##n}

static u32 a32(u32 p, int i) { return *(u32*)gptr(p + 4 * i); }

// ---- threads ----
H(sceKernelCreateThread) { RET(gs_create_thread(gstr(A0), A1, (int)A2, A3, A4)); }
H(sceKernelStartThread) { RET(gs_start_thread((int)A0, A1, A2)); }
H(sceKernelExitThread) { gs_exit_current((int)A0, 0); }
H(sceKernelExitDeleteThread) { gs_exit_current((int)A0, 1); }
H(sceKernelDeleteThread) { RET(gs_delete_thread((int)A0, 0)); }
H(sceKernelTerminateDeleteThread) { RET(gs_delete_thread((int)A0, 1)); }
H(sceKernelWaitThreadEnd) { RET(gs_wait_thread_end((int)A0, A1)); }
H(sceKernelChangeThreadPriority) { RET(gs_change_prio((int)A0, (int)A1)); }
H(sceKernelGetThreadCurrentPriority) { RET(gs_cur_prio()); }
H(sceKernelDelayThread) { gs_delay(A0); RET(0); }
H(sceKernelDelayThreadCB) { gs_delay(A0); RET(0); }
H(sceKernelSleepThreadCB) { sleep_current(); RET(0); }
H(sceKernelCheckCallback) { RET(0); }
static int g_cbid = 0x2000;
H(sceKernelCreateCallback) { RET(g_cbid++); }
H(sceKernelDeleteCallback) { RET(0); }
H(sceKernelGetSystemTimeLow) { RET((u32)now_us()); }

// ---- semaphores / event flags ----
H(sceKernelCreateSema) { RET(sema_create(gstr(A0), A1, (int)A2, (int)A3)); }
H(sceKernelDeleteSema) { RET(sema_delete((int)A0)); }
H(sceKernelSignalSema) { RET(sema_signal((int)A0, (int)A1)); }
H(sceKernelWaitSema) { RET(sema_wait((int)A0, (int)A1, A2, 0)); }
H(sceKernelWaitSemaCB) { RET(sema_wait((int)A0, (int)A1, A2, 1)); }
H(sceKernelCreateEventFlag) { RET(evf_create(gstr(A0), A1, A2)); }
H(sceKernelDeleteEventFlag) { RET(evf_delete((int)A0)); }
H(sceKernelSetEventFlag) { RET(evf_set((int)A0, A1)); }
H(sceKernelClearEventFlag) { RET(evf_clear((int)A0, A1)); }
H(sceKernelWaitEventFlag) { RET(evf_wait((int)A0, A1, A2, A3, A4, 0)); }
H(sceKernelWaitEventFlagCB) { RET(evf_wait((int)A0, A1, A2, A3, A4, 1)); }
H(sceKernelReferEventFlagStatus) { RET(evf_refer((int)A0, A1)); }

// ---- fixed pools ----
typedef struct { int uid, used; u32 base, bsize, n; u8 busy[256]; } Fpl;
static Fpl g_fpl[32]; static int g_fuid = 0x3000;
H(sceKernelCreateFpl) {
  for (int i = 0; i < 32; i++) if (!g_fpl[i].used) { Fpl* f = &g_fpl[i]; memset(f, 0, sizeof *f);
    if (!A3 || A3 > GUEST_RAM_SIZE || !A4 || A4 > 256 ||
        (u64)((A3 + 63) & ~63u) * A4 > GUEST_RAM_SIZE) { RET(0x80020190); return; }
    f->bsize = (A3 + 63) & ~63u; f->n = A4; f->base = guest_alloc(f->bsize * f->n, 256, 0, "fpl");
    if (!f->base) { RET(0x80020190); return; } f->used = 1; f->uid = g_fuid++; RET(f->uid); return; }
  RET(0x80020190);
}
H(sceKernelDeleteFpl) { for (int i = 0; i < 32; i++) if (g_fpl[i].used && g_fpl[i].uid == (int)A0) { guest_free(g_fpl[i].base); g_fpl[i].used = 0; RET(0); return; } RET(0x800200D1); }
H(sceKernelTryAllocateFpl) {
  for (int i = 0; i < 32; i++) if (g_fpl[i].used && g_fpl[i].uid == (int)A0) { Fpl* f = &g_fpl[i];
    for (u32 k = 0; k < f->n; k++) if (!f->busy[k]) { f->busy[k] = 1; *(u32*)gptr(A1) = f->base + k * f->bsize; RET(0); return; }
    RET(0x800201B2); return; }
  RET(0x800200D1);
}

// ---- memory ----
typedef struct { int uid, used; u32 addr; } MemBlk; static MemBlk g_mb[256]; static int g_mbuid = 0x4000;
H(sceKernelAllocPartitionMemory) {
  u32 type = A2, size = A3, addr = A4; u32 p = guest_alloc(size, type == 2 ? 4096 : 256, type == 1, gstr(A1)); (void)addr;
  if (!p) { RET(0x80000022); return; }
  for (int i = 0; i < 256; i++) if (!g_mb[i].used) { g_mb[i].used = 1; g_mb[i].uid = g_mbuid++; g_mb[i].addr = p; RET(g_mb[i].uid); return; }
  guest_free(p);
  rtv_log("Partition handle table full (%u bytes requested)\n",size);
  RET(0x80000022);
}
H(sceKernelFreePartitionMemory) { for (int i = 0; i < 256; i++) if (g_mb[i].used && g_mb[i].uid == (int)A0) { guest_free(g_mb[i].addr); g_mb[i].used = 0; RET(0); return; } RET(0x800200CB); }
H(sceKernelGetBlockHeadAddr) { for (int i = 0; i < 256; i++) if (g_mb[i].used && g_mb[i].uid == (int)A0) { RET(g_mb[i].addr); return; } RET(0); }
H(sceKernelMaxFreeMemSize) { RET(guest_max_free()); }
H(sceKernelSetCompiledSdkVersion) { RET(0); }
H(sceKernelSetCompilerVersion) { RET(0); }
H(sceKernelPrintf) { rtv_log("[guest printf] %s\n", gstr(A0)); RET(0); }

// ---- interrupts ----
H(sceKernelCpuSuspendIntr) { RET(1); }
H(sceKernelCpuResumeIntr) { RET(0); }
typedef struct { int used; u32 intr, no, handler, arg; int enabled; } SubIntr; static SubIntr g_si[16];
H(sceKernelRegisterSubIntrHandler) { for (int i = 0; i < 16; i++) if (!g_si[i].used) { g_si[i] = (SubIntr){1, A0, A1, A2, A3, 0}; RET(0); return; } RET(0x80020190); }
H(sceKernelReleaseSubIntrHandler) { for (int i = 0; i < 16; i++) if (g_si[i].used && g_si[i].intr == A0 && g_si[i].no == A1) g_si[i].used = 0; RET(0); }
H(sceKernelEnableSubIntr) { for (int i = 0; i < 16; i++) if (g_si[i].used && g_si[i].intr == A0 && g_si[i].no == A1) g_si[i].enabled = 1; RET(0); }
static u64 g_last_run;
void run_vblank_handlers(CPU* c) {
  u64 v = vblank_count(); if (v == g_last_run) return; g_last_run = v;
  for (int i = 0; i < 16; i++) if (g_si[i].used && g_si[i].enabled && g_si[i].intr == 30) {
    CPU save = *c; c->r[29] -= 1024; guest_call(c, g_si[i].handler, g_si[i].no, g_si[i].arg, 0, 0); *c = save; }
}

// ---- utils / time ----
H(sceKernelLibcGettimeofday) {
  struct timespec now; clock_gettime(CLOCK_REALTIME, &now);   // seconds and microseconds must come from one clock
  u64 us = (u64)now.tv_sec * 1000000ull + (u64)now.tv_nsec / 1000;
  if (A0) { u32* tv = gptr(A0); tv[0] = (u32)(us / 1000000ull); tv[1] = (u32)(us % 1000000ull); }
  if (A1) { u32* tz = gptr(A1); tz[0] = 0; tz[1] = 0; } RET(0);
}
H(sceKernelLibcClock) { RET((u32)now_us()); }
H(sceKernelLibcTime) { u32 t = (u32)time(NULL); if (A0) *(u32*)gptr(A0) = t; RET(t); }
H(sceKernelDcacheWritebackAll) { RET(0); }
H(sceKernelDcacheWritebackInvalidateRange) { RET(0); }
H(sceKernelGetGPI) { RET(0); }

// ---- power / suspend ----
H(sceKernelPowerTick) { RET(0); } H(sceKernelPowerLock) { RET(0); } H(sceKernelPowerUnlock) { RET(0); }
H(sceKernelVolatileMemTryLock) { if (A1) *(u32*)gptr(A1) = 0x08400000u; if (A2) *(u32*)gptr(A2) = 0x400000u; RET(0); }
H(sceKernelVolatileMemUnlock) { RET(0); }

// ---- exec / modules ----
H(sceKernelExitGame) { rtv_log("sceKernelExitGame\n"); fflush(NULL); exit(0); }
H(sceKernelRegisterExitCallback) { RET(0); }
H(sceKernelGetModuleId) { RET(0x5000); }
H(sceKernelGetModuleIdByAddress) { RET(0x5000); }
static int g_modid = 0x5001;
H(sceKernelLoadModule) { rtv_log("LoadModule(%s)\n", gstr(A0)); RET(g_modid++); }
H(sceKernelStartModule) { if (A3) *(u32*)gptr(A3) = 0; RET(0); }
H(sceKernelStopModule) { RET(0); } H(sceKernelUnloadModule) { RET(0); }
H(sceKernelStopUnloadSelfModuleWithStatus) { RET(0); }
H(sceKernelStdin) { RET(0); } H(sceKernelStdout) { RET(1); } H(sceKernelStderr) { RET(2); }

static const HleReg regs[] = {
  R(sceKernelCreateThread),R(sceKernelStartThread),R(sceKernelExitThread),R(sceKernelExitDeleteThread),R(sceKernelDeleteThread),
  R(sceKernelTerminateDeleteThread),R(sceKernelWaitThreadEnd),R(sceKernelChangeThreadPriority),R(sceKernelGetThreadCurrentPriority),
  R(sceKernelDelayThread),R(sceKernelDelayThreadCB),R(sceKernelSleepThreadCB),R(sceKernelCheckCallback),R(sceKernelCreateCallback),
  R(sceKernelDeleteCallback),R(sceKernelGetSystemTimeLow),R(sceKernelCreateSema),R(sceKernelDeleteSema),R(sceKernelSignalSema),
  R(sceKernelWaitSema),R(sceKernelWaitSemaCB),R(sceKernelCreateEventFlag),R(sceKernelDeleteEventFlag),R(sceKernelSetEventFlag),
  R(sceKernelClearEventFlag),R(sceKernelWaitEventFlag),R(sceKernelWaitEventFlagCB),R(sceKernelReferEventFlagStatus),
  R(sceKernelCreateFpl),R(sceKernelDeleteFpl),R(sceKernelTryAllocateFpl),
  R(sceKernelAllocPartitionMemory),R(sceKernelFreePartitionMemory),R(sceKernelGetBlockHeadAddr),R(sceKernelMaxFreeMemSize),
  R(sceKernelSetCompiledSdkVersion),R(sceKernelSetCompilerVersion),R(sceKernelPrintf),
  R(sceKernelCpuSuspendIntr),R(sceKernelCpuResumeIntr),R(sceKernelRegisterSubIntrHandler),R(sceKernelReleaseSubIntrHandler),R(sceKernelEnableSubIntr),
  R(sceKernelLibcGettimeofday),R(sceKernelLibcClock),R(sceKernelLibcTime),R(sceKernelDcacheWritebackAll),R(sceKernelDcacheWritebackInvalidateRange),R(sceKernelGetGPI),
  R(sceKernelPowerTick),R(sceKernelPowerLock),R(sceKernelPowerUnlock),R(sceKernelVolatileMemTryLock),R(sceKernelVolatileMemUnlock),
  R(sceKernelExitGame),R(sceKernelRegisterExitCallback),R(sceKernelGetModuleId),R(sceKernelGetModuleIdByAddress),R(sceKernelLoadModule),
  R(sceKernelStartModule),R(sceKernelStopModule),R(sceKernelUnloadModule),R(sceKernelStopUnloadSelfModuleWithStatus),
  R(sceKernelStdin),R(sceKernelStdout),R(sceKernelStderr),
};
void hle_kernel_register(void) { hle_add(regs, sizeof regs / sizeof *regs); }
