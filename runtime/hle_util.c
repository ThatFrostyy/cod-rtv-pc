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

#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#define make_dir(path) _mkdir(path)
#else
#define make_dir(path) mkdir(path, 0755)
#endif

// The game's list dialogs have no native UI here. Pick the first offered
// slot for a new profile and the first existing slot on subsequent loads.
static int component(char *dst, const char *src, size_t max) {
  size_t i = 0;
  for (; i < max && src[i]; i++) {
    unsigned char c = src[i];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '-' || c == '_' || (i && c == '.'))) return 0;
    dst[i] = c;
  }
  dst[i] = 0;
  return 1;
}

static void size_text(u32 addr, u32 kb) {
  if (kb < 10000) snprintf(gptr(addr),8,"%u KB",kb);
  else snprintf(gptr(addr),8,"%u MB",(kb+1023)/1024);
}

static u32 savedata(u32 p) {
  extern const char *g_ms_root;
  const char *root = getenv("RTV_SAVE_DIR");
  if (!root || !*root) root = g_ms_root;
  u32 mode = LD32(p+48), list = LD32(p+96), buf = LD32(p+116);
  u32 cap = LD32(p+120), len = LD32(p+124);
  char game[14], slot[21], file[14], path[512], tmp[520];
  u32 ms = mode == 8 ? LD32(p+0x5d4) : 0;
  if (!component(game,gstr(p+60),13) || !game[0] ||
      !component(file,gstr(p+100),13) || !file[0]) return 0x80110301;
  u32 name = ms && LD8(ms+16) ? ms+16 : p+76;
  if (list && (mode == 4 || mode == 5) && !LD8(name)) name = list;
  struct stat st;
  int exists = 0;
  for (int i = 0; i < 32; i++) {
    if (!component(slot,gstr(name),20)) return 0x80110301;
    if (!slot[0] && !strcmp(game,"ULUS10218")) strcpy(slot,"COD0000");
    if (snprintf(path,sizeof path,"%s/%s%s_%s",root,game,slot,file) >= sizeof path) return 0x80110301;
    exists = stat(path,&st) == 0;
    if (exists || mode != 4 || !list || name != list+i*20 || !LD8(name+20)) break;
    name += 20;
  }
  if (getenv("RTV_SAVE_DEBUG")) rtv_log("savedata mode=%u %s exists=%d size=%u/%u\n",mode,path,exists,len,cap);
  if (mode == 8) {
    // PSP reports free space in clusters and KB. The guest also requests
    // the current profile's size and space needed for a new save.
    u32 space = LD32(p+0x5d0), need = LD32(p+0x5d8);
    if (space) {
      ST32(space,32768); ST32(space+4,32768); ST32(space+8,1048576);
      memcpy(gptr(space+12),"1 GB\0",5);
    }
    if (need) memset(gptr(need),0,28);
    if (ms && exists) {
      u32 kb = st.st_size > 1073741824 ? 1048576 : (st.st_size + 1023) / 1024;
      ST32(ms+36,(kb+31)/32); ST32(ms+40,kb);
      size_text(ms+44,kb);
      ST32(ms+52,(kb+31)&~31u);
      size_text(ms+56,(kb+31)&~31u);
    }
    return ms && !exists ? 0x801103c7u : 0;
  }
  if (mode == 4 || mode == 5) memcpy(gptr(p+76),slot,strlen(slot) < 20 ? strlen(slot)+1 : 20);
  if (mode == 0 || mode == 2 || mode == 4) {
    if (!exists) return 0x80110306u;
    if (!buf || st.st_size <= 0 || st.st_size > cap) return 0x80110307u;
    FILE *fp = fopen(path,"rb");
    if (!fp) return 0x80110307u;
    size_t n = fread(gptr(buf),1,st.st_size,fp);
    fclose(fp);
    if (n != st.st_size) return 0x80110307u;
    ST32(p+124,n);
    return 0;
  }
  if (mode == 1 || mode == 3 || mode == 5) {
    if (!buf || !len || len > cap) return 0x80110381u;
    make_dir(root);
    snprintf(tmp,sizeof tmp,"%s.tmp",path);
    FILE *fp = fopen(tmp,"wb");
    if (!fp) return 0x80110385u;
    int ok = fwrite(gptr(buf),1,len,fp) == len;
    if (fclose(fp)) ok = 0;
#ifdef _WIN32
    if (ok && MoveFileExA(tmp,path,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) return 0;
#else
    if (ok && !rename(tmp,path)) return 0;
#endif
    remove(tmp);
    return 0x80110385u;
  }
  return 0x80110301u;
}
H(sceUtilitySavedataInitStart) {
  u32 result = savedata(A0);
  g_state[D_SAVE] = 2;
  ST32(A0 + 0x1c, result);
  RET(0);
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
