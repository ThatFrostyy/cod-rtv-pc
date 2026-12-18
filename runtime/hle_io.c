// File IO: maps disc0:/umd0: to the extracted game tree, ms0:/ to ./savedata
#include "rtv_hle.h"
#include <fcntl.h>
#include <errno.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <io.h>
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#define O_BIN _O_BINARY
#else
#include <unistd.h>
#define MKDIR(p) mkdir(p, 0755)
#define O_BIN 0
#endif
#ifndef _WIN32
#include <execinfo.h>
#endif
#define H(n) static void h_##n(CPU* c)
#define R(n) {#n, h_##n}

const char* g_disc_root = "extracted";     // contains PSP_GAME/
const char* g_ms_root = "savedata";

static int map_path(const char* in, char* out, size_t n) {
  const char* p = in;
  if (!strncmp(p, "disc0:/", 7)) { p += 7; snprintf(out, n, "%s/%s", g_disc_root, p); }
  else if (!strncmp(p, "umd0:/", 6)) { p += 6; snprintf(out, n, "%s/%s", g_disc_root, p); }
  else if (!strncmp(p, "host0:/", 7)) { p += 7; snprintf(out, n, "%s/%s", g_disc_root, p); }
  else if (!strncmp(p, "ms0:/", 5)) { p += 5; snprintf(out, n, "%s/%s", g_ms_root, p); }
  else if (strchr(p, ':')) return -1;
  else snprintf(out, n, "%s/PSP_GAME/USRDIR/%s", g_disc_root, p[0] == '/' ? p + 1 : p);
  return 0;
}
#define MAXFD 64
static int g_fd[MAXFD]; // guest fd -> host fd (+1), 0 = free; guest fd = idx+3
int pc_menu_patch(char *data, size_t size);
static char *menu_data;
static size_t menu_size;
static int menu_fd[MAXFD];

static void prepare_menu(int fd) {
  if (menu_data) return;
  long size = lseek(fd,0,SEEK_END);
  lseek(fd,0,SEEK_SET);
  if (size<=0 || size>4*1024*1024) return;
  char *data=malloc(size);
  if (data && read(fd,data,size)==size && pc_menu_patch(data,size)) {
    menu_data=data;
    menu_size=size;
  } else {
    free(data);
    rtv_log("Unrecognized lua.res, keeping original menus\n");
  }
  lseek(fd,0,SEEK_SET);
}
H(sceIoOpen) {
  char path[512]; if (map_path(gstr(A0), path, sizeof path)) { RET(0x80010002); return; }
  u32 fl = A1; int hf = 0;
  int acc = (fl & 3) == 3 ? O_RDWR : (fl & 2) ? O_WRONLY : O_RDONLY;
  hf = acc; if (fl & 0x100) hf |= O_APPEND; if (fl & 0x200) hf |= O_CREAT; if (fl & 0x400) hf |= O_TRUNC; if (fl & 0x800) hf |= O_EXCL;
  if (hf & (O_CREAT | O_WRONLY | O_RDWR)) { char tmp[512]; strcpy(tmp, path); for (char* q = tmp; *q; q++) if (*q == '/') { *q = 0; MKDIR(tmp); *q = '/'; } }
  int fd = open(path, hf | O_BIN, 0644);
  if (fd < 0) { if (g_trace) rtv_log(" [open fail %s: %s]", path, strerror(errno)); RET(0x80010002); return; }
  if (g_trace) rtv_log(" [open %s]", path);
  for (int i = 0; i < MAXFD; i++) if (!g_fd[i]) { g_fd[i] = fd + 1;
    const char *base=strrchr(path,'/');
    menu_fd[i]=base && !strcmp(base,"/lua.res");
    if (menu_fd[i]) prepare_menu(fd);
    RET(i + 3); return; }
  close(fd); RET(0x80010018);
}
static int hf_of(u32 g) { if (g < 3 || g - 3 >= MAXFD || !g_fd[g - 3]) return -1; return g_fd[g - 3] - 1; }
H(sceIoClose) { int f = hf_of(A0); if (f < 0) { RET(0x80010009); return; } close(f); g_fd[A0 - 3] = 0; RET(0); }
H(sceIoRead) { int f = hf_of(A0); if (f < 0) { RET(0x80010009); return; } if (menu_fd[A0-3] && menu_data) {
    size_t pos=lseek(f,0,SEEK_CUR);
    size_t n=pos<menu_size ? menu_size-pos : 0;
    if (n>A2) n=A2;
    if (n) { memcpy(gptr(A1),menu_data+pos,n); lseek(f,n,SEEK_CUR); }
    RET(n); return;
  }
  int n = (int)read(f, gptr(A1), A2); RET(n < 0 ? 0x80010005 : n); }
H(sceIoWrite) {
  if (A0 == 1 || A0 == 2) { fwrite(gptr(A1), 1, A2, stderr);
#ifndef _WIN32
    if (getenv("RTV_FT")) { extern void ftrace_dump(unsigned); fprintf(stderr, "---- last guest calls ----\n"); ftrace_dump(atoi(getenv("RTV_FT"))); }
    if (getenv("RTV_DUMP")) { char spec[256]; strncpy(spec, getenv("RTV_DUMP"), 255); spec[255] = 0;
      for (char* tok = strtok(spec, ","); tok; tok = strtok(NULL, ",")) { unsigned a = 0, n = 16; sscanf(tok, "%x:%u", &a, &n);
        fprintf(stderr, "dump %08x:", a); for (unsigned i = 0; i < n; i++) { if (i % 8 == 0) fprintf(stderr, "\n  %08x:", a + i * 4); fprintf(stderr, " %08x", *(u32*)gptr(a + i * 4)); } fprintf(stderr, "\n"); } }
    if (getenv("RTV_BT")) { void* bt[64]; int n = backtrace(bt, 64); backtrace_symbols_fd(bt, n, 2); }
#endif
    RET(A2); return; }
  int f = hf_of(A0); if (f < 0) { RET(0x80010009); return; } int n = (int)write(f, gptr(A1), A2); RET(n < 0 ? 0x80010005 : n);
}
H(sceIoLseek) {   // (fd, s64 off [a1:a2 pair -> regs a2,a3], whence a4)  PSP ABI: a0=fd, a1=pad, a2/a3=offset64, t0=whence
  int f = hf_of(A0); if (f < 0) { RET64(0xffffffff80010009ull); return; }
  s64 off = (s64)(((u64)A3 << 32) | A2); int wh = (int)A4;
  s64 r = lseek(f, off, wh == 0 ? SEEK_SET : wh == 1 ? SEEK_CUR : SEEK_END);
  RET64(r < 0 ? 0xffffffff80010005ull : (u64)r);
}
H(sceIoMkdir) { char p[512]; if (map_path(gstr(A0), p, sizeof p)) { RET(0x80010002); return; } MKDIR(p); RET(0); }
H(sceIoRename) { char a[512], b[512]; if (map_path(gstr(A0), a, sizeof a) || map_path(gstr(A1), b, sizeof b)) { RET(0x80010002); return; } RET(rename(a, b) ? 0x80010002 : 0); }
H(sceIoDevctl) { RET(0x80010016); }
H(sceIoIoctl) { RET(0x80010016); }

static const HleReg regs[] = { R(sceIoOpen),R(sceIoClose),R(sceIoRead),R(sceIoWrite),R(sceIoLseek),R(sceIoMkdir),R(sceIoRename),R(sceIoDevctl),R(sceIoIoctl) };
void hle_io_register(void) { hle_add(regs, sizeof regs / sizeof *regs); }
