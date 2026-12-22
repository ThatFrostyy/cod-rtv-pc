#include "rtv_hle.h"
#include "ge.h"
#include <time.h>
#define H(n) static void h_##n(CPU* c)
#define R(n) {#n, h_##n}

H(sceCtrlSetSamplingCycle) { RET(0); } H(sceCtrlSetSamplingMode) { RET(0); }
H(sceCtrlReadBufferPositive) {
  u32 n = A1 ? A1 : 1; u8* p = gptr(A0);
  u8 lx, ly; u32 btn = input_buttons(plat_buttons(&lx, &ly));
  for (u32 i = 0; i < n; i++) { memset(p + i * 16, 0, 16); *(u32*)(p + i * 16) = (u32)now_us(); *(u32*)(p + i * 16 + 4) = btn; p[i * 16 + 8] = lx; p[i * 16 + 9] = ly; }
  RET(n);
}
H(scePowerRegisterCallback) { RET(0); } H(scePowerSetCpuClockFrequency) { RET(0); } H(scePowerSetBusClockFrequency) { RET(0); }
H(scePowerGetCpuClockFrequencyInt) { RET(333); }
H(sceRtcGetCurrentTick) {   // microseconds since 0001-01-01, monotonic: wall clock sampled once at start + elapsed monotonic time
  static u64 wall0, mono0; if (!wall0) { struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); wall0 = (u64)ts.tv_sec * 1000000ull + (u64)ts.tv_nsec / 1000; mono0 = now_us(); }
  u64 t = 62135596800ull * 1000000ull + wall0 + (now_us() - mono0); if (A0) *(u64*)gptr(A0) = t; RET(0);
}
H(sceUmdCheckMedium) { RET(1); } H(sceUmdGetDriveStat) { RET(0x32); } H(sceUmdActivate) { RET(0); } H(sceUmdWaitDriveStat) { RET(0); }
H(sceUtilityGetSystemParamInt) { u32 v = 0; switch (A0) { case 8: v = 1; break; /*language: English*/ case 9: v = 1; break; /*enter=cross*/ default: break; } if (A1) *(u32*)gptr(A1) = v; RET(0); }
H(sceUtilityGetSystemParamString) {
  const char *name = getenv("RTV_NAME");
  if (!name || !*name) name = getenv("RTV_PLAYER") && !strcmp(getenv("RTV_PLAYER"),"2") ? "Player 2" : "Player";
  if (A1 && A2) snprintf(gptr(A1),A2,"%.15s",A0 == 1 ? name : "");
  RET(0);
}
H(sceUtilityLoadNetModule) { RET(0); } H(sceUtilityUnloadNetModule) { RET(0); } H(sceUtilityLoadAvModule) { RET(0); } H(sceUtilityUnloadAvModule) { RET(0); }
H(sceUtilityLoadUsbModule) { RET(0); } H(sceUtilityUnloadUsbModule) { RET(0); }

static const HleReg regs[] = {
  R(sceCtrlSetSamplingCycle),R(sceCtrlSetSamplingMode),R(sceCtrlReadBufferPositive),
  R(scePowerRegisterCallback),R(scePowerSetCpuClockFrequency),R(scePowerSetBusClockFrequency),R(scePowerGetCpuClockFrequencyInt),
  R(sceRtcGetCurrentTick),R(sceUmdCheckMedium),R(sceUmdGetDriveStat),R(sceUmdActivate),R(sceUmdWaitDriveStat),
  R(sceUtilityGetSystemParamInt),R(sceUtilityGetSystemParamString),
  R(sceUtilityLoadNetModule),R(sceUtilityUnloadNetModule),R(sceUtilityLoadAvModule),R(sceUtilityUnloadAvModule),R(sceUtilityLoadUsbModule),R(sceUtilityUnloadUsbModule),
};
void hle_misc_register(void) { hle_add(regs, sizeof regs / sizeof *regs); }
