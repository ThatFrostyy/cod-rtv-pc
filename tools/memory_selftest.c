// gcc -O2 -Iruntime -ffunction-sections -fdata-sections -Wl,--gc-sections tools/memory_selftest.c runtime/mem.c runtime/sched.c -lm -pthread -o /tmp/rtv-memory-test
#include <assert.h>
#include "hle_font.c"

u64 vblank_count(void) { return now_us()/16667; }
u64 vblank_time_us(u64 frame) { return frame*16667; }
void hle_add(const HleReg* entries, unsigned count) {}
extern void sleep_current(void);
// These paths should never be reached by the isolated scheduler test.
void f_089df758(CPU* c) { abort(); }
void __real_f_0898d764(CPU* c) { abort(); }
void ge_deliver(CPU* c) { abort(); }
void net_poll(CPU* c) { abort(); }
void run_vblank_handlers(CPU* c) { abort(); }

static void test_fonts(CPU* c) {
  u32 free_before=guest_free_bytes();
  for (int i=0;i<5000;i++) {
    A1=0;
    h_sceFontNewLib(c);
    u32 lib=c->r[2];
    assert(lib);
    A0=lib; A1=2; A3=0;
    h_sceFontOpen(c);
    u32 first=c->r[2];
    assert(font_em(first)>0);
    h_sceFontOpen(c);
    u32 second=c->r[2];
    assert(second!=first && font_em(second)>0);
    A0=first;
    h_sceFontClose(c);
    assert(!font_em(first) && font_em(second)>0);
    A0=lib;
    h_sceFontDoneLib(c);
    assert(!font_em(second) && guest_free_bytes()==free_before);
    u32 unrelated=guest_alloc(64,64,0,"unrelated");
    h_sceFontDoneLib(c);
    assert(guest_free_bytes()==free_before-64);
    guest_free(unrelated);
  }
}

void call_ind(CPU* c,u32 entry) {
  if (entry==1) { sleep_current(); abort(); }
  if (entry==2) gs_exit_current(0,1);
  if (entry==3) return;

  u32 before=guest_free_bytes(), largest=guest_max_free();
  for (int i=0;i<100;i++) {
    for (int kind=1;kind<=3;kind++) {
      int uid=gs_create_thread("worker",kind,10,8192,0);
      assert(uid>0 && gs_start_thread(uid,0,0)==0);
      gs_yield();
      if (kind==1) assert(gs_delete_thread(uid,1)==0);
      if (kind==2) assert(gs_delete_thread(uid,0)!=0);
      if (kind==3) {
        assert(gs_start_thread(uid,0,0)==0);
        gs_yield();
        assert(gs_delete_thread(uid,0)==0);
      }
      assert(guest_free_bytes()==before && guest_max_free()==largest);
    }
  }
  puts("Memory and thread lifecycle tests passed");
  exit(0);
}

int main(void) {
  mem_init();
  assert(guest_mapped(GUEST_RAM_BASE,256u<<20));
  assert(!guest_mapped(GUEST_RAM_END,1));
  u32 initial=guest_free_bytes();
  assert(!guest_alloc(UINT32_MAX,64,0,"overflow"));
  u32 high=guest_alloc(4096,256,1,"high");
  assert(high==GUEST_RAM_END-4096);
  ST32(high,42);
  guest_free(high);
  assert(guest_alloc(4096,256,1,"reuse")==high && !LD32(high));
  guest_free(high);
  assert(guest_max_free()==initial);
  CPU cpu={0};
  test_fonts(&cpu);
  gs_init();
  gs_run_main(0,0,0);
  return 1;
}
