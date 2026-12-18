// sceUtility dialogs (state machines) and sceLibFont. Dialogs complete immediately: PSP states are
// 0 none, 1 init, 2 running (visible), 3 finished, 4 shutdown.
#include "rtv_hle.h"
#define H(n) static void h_##n(CPU* c)
#define R(n) {#n, h_##n}

enum { D_SAVE, D_MSG, D_OSK, D_NETCONF, D_SHARE, D_N };
static int g_state[D_N];

static void dlg_start(CPU* c, int d, int result_off) {
  g_state[d] = 2;
  if (A0 && result_off >= 0) ST32(A0 + result_off, 0);
  RET(0);
}
static void dlg_update(CPU* c, int d) { if (g_state[d] == 2) g_state[d] = 3; RET(0); }
static void dlg_shutdown(CPU* c, int d) { g_state[d] = 0; RET(0); }
static void dlg_status(CPU* c, int d) { RET(g_state[d]); }

// SceUtilitySavedataParam: base{size,lang,buttonSwap,gfx,access,font,sound,result@0x1c,...}, mode@0x30.
// No save data exists on this host yet, so loads report "no data" and saves succeed.
H(sceUtilitySavedataInitStart) {
  u32 mode = LD32(A0 + 0x30), res = 0;
  if (mode == 0 || mode == 2 || mode == 4 || mode == 8 || mode == 10) res = 0x80110306u;   // load-type: no data
  g_state[D_SAVE] = 2; ST32(A0 + 0x1c, res); RET(0);
}
H(sceUtilitySavedataUpdate) { dlg_update(c, D_SAVE); }
H(sceUtilitySavedataGetStatus) { dlg_status(c, D_SAVE); }
H(sceUtilitySavedataShutdownStart) { dlg_shutdown(c, D_SAVE); }

H(sceUtilityMsgDialogInitStart) {
  rtv_log("MsgDialog: mode=%u error=%08x options=%08x text=\"%.200s\"\n", LD32(A0 + 0x30), LD32(A0 + 0x34), LD32(A0 + 0x238), (const char*)gptr(A0 + 0x38));
  dlg_start(c, D_MSG, 0x1c);
}
H(sceUtilityMsgDialogUpdate) { dlg_update(c, D_MSG); }
H(sceUtilityMsgDialogGetStatus) { dlg_status(c, D_MSG); }
H(sceUtilityMsgDialogShutdownStart) { dlg_shutdown(c, D_MSG); }
H(sceUtilityMsgDialogAbort) { g_state[D_MSG] = 3; RET(0); }

H(sceUtilityOskInitStart) { dlg_start(c, D_OSK, -1); }
H(sceUtilityOskUpdate) { dlg_update(c, D_OSK); }
H(sceUtilityOskGetStatus) { dlg_status(c, D_OSK); }
H(sceUtilityOskShutdownStart) { dlg_shutdown(c, D_OSK); }

H(sceUtilityNetconfInitStart) { dlg_start(c, D_NETCONF, 0x1c); }
H(sceUtilityNetconfUpdate) { dlg_update(c, D_NETCONF); }
H(sceUtilityNetconfGetStatus) { dlg_status(c, D_NETCONF); }
H(sceUtilityNetconfShutdownStart) { dlg_shutdown(c, D_NETCONF); }

H(sceUtilityGameSharingInitStart) { dlg_start(c, D_SHARE, -1); }
H(sceUtilityGameSharingUpdate) { dlg_update(c, D_SHARE); }
H(sceUtilityGameSharingGetStatus) { dlg_status(c, D_SHARE); }
H(sceUtilityGameSharingShutdownStart) { dlg_shutdown(c, D_SHARE); }

static const HleReg regs[] = {
  R(sceUtilitySavedataInitStart),R(sceUtilitySavedataUpdate),R(sceUtilitySavedataGetStatus),R(sceUtilitySavedataShutdownStart),
  R(sceUtilityMsgDialogInitStart),R(sceUtilityMsgDialogUpdate),R(sceUtilityMsgDialogGetStatus),R(sceUtilityMsgDialogShutdownStart),R(sceUtilityMsgDialogAbort),
  R(sceUtilityOskInitStart),R(sceUtilityOskUpdate),R(sceUtilityOskGetStatus),R(sceUtilityOskShutdownStart),
  R(sceUtilityNetconfInitStart),R(sceUtilityNetconfUpdate),R(sceUtilityNetconfGetStatus),R(sceUtilityNetconfShutdownStart),
  R(sceUtilityGameSharingInitStart),R(sceUtilityGameSharingUpdate),R(sceUtilityGameSharingGetStatus),R(sceUtilityGameSharingShutdownStart),
};
void hle_util_register(void) { hle_add(regs, sizeof regs / sizeof *regs); }
