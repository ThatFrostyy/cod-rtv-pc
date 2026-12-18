#include "rtv_hle.h"
void hle_init(void);
int main(int argc, char** argv) {
  const char* img = argc > 1 ? argv[1] : "data/image_08810000.bin";
  extern const char* g_image_path; g_image_path = img;
  extern const char* g_disc_root; if (argc > 2) g_disc_root = argv[2];
  mem_init();
  int n = load_image(img); if (n < 0) rtv_fatal("cannot load image '%s' (%d)", img, n);
  rtv_log("loaded %d bytes at %08x\n", n, PSP_BASE);
  gs_init(); hle_init();
  gs_run_main(PSP_BASE + 0xea3fcu, 0, 0);
  return 0;
}
