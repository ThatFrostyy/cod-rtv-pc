#include "rtv_hle.h"
#ifdef _WIN32
#include <windows.h>
static void restore_timer(void) { timeEndPeriod(1); }
#endif
void hle_init(void);
int main(int argc, char** argv) {
  rtv_log_init();
  const char* img = argc > 1 ? argv[1] : "data/image_08810000.bin";
#ifdef _WIN32
  if (timeBeginPeriod(1)==TIMERR_NOERROR) atexit(restore_timer);
  if (argc==1) {
    wchar_t path[MAX_PATH];
    DWORD n=GetModuleFileNameW(NULL,path,MAX_PATH);
    if (n && n<MAX_PATH) {
      wchar_t *slash=wcsrchr(path,L'\\');
      if (slash) { *slash=0; SetCurrentDirectoryW(path); }
    }
    if (GetFileAttributesA("runtime/image_08810000.bin")!=INVALID_FILE_ATTRIBUTES) {
      extern const char *g_disc_root;
      g_disc_root="runtime";
      img="runtime/image_08810000.bin";
    }
  }
#endif
  extern const char* g_image_path; g_image_path = img;
  extern const char* g_disc_root; if (argc > 2) g_disc_root = argv[2];
  mem_init();
  int n = load_image(img); if (n < 0) rtv_fatal("cannot load image '%s' (%d)", img, n);
  rtv_log("loaded %d bytes at %08x\n", n, PSP_BASE);
  gs_init(); hle_init();
  gs_run_main(PSP_BASE + 0xea3fcu, 0, 0);
  return 0;
}
