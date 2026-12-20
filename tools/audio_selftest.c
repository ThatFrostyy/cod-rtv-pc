// gcc -O2 -Iruntime tools/audio_selftest.c runtime/mem.c -pthread -o /tmp/rtv-audio-test
#include <assert.h>
#include "hle_audio.c"

static s16 result[4];
static unsigned pushes;
void audio_src_push(int id,const s16* stereo,u32 frames) {
  assert(frames==2);
  memcpy(result,stereo,sizeof result);
  pushes++;
}
int audio_src_open(void) { return 0; }
void audio_src_close(int id) {}
u32 audio_src_level(int id) { return 0; }
void gs_delay(u64 us) {}
void hle_add(const HleReg* r,unsigned n) {}

int main(void) {
  mem_init();
  assert(!guest_mapped(0,4));
  assert(!guest_mapped(GUEST_RAM_END-4,8));
  assert(!guest_mapped(GUEST_RAM_BASE,UINT64_MAX));
  assert(guest_mapped(0x04000000,0x200000));
  assert(!guest_mapped(0x041ffff0,17));
  assert(guest_mapped(0x10000,0x4000));
  CPU regs_cpu={0}, *c=&regs_cpu;
  A0=0; A1=2; A2=0;
  h_sceAudioChReserve(c);
  const s16 expected[]={-42,123,567,-891}, silence[4]={0};
  A1=A2=0x8000;
  A3=(GUEST_RAM_END-8)|0x40000000;
  memcpy(gptr(A3),expected,sizeof expected);
  h_sceAudioOutputPannedBlocking(c);
  assert(!memcmp(result,expected,sizeof result));
  A3+=2;
  h_sceAudioOutputPannedBlocking(c);
  assert(!memcmp(result,silence,sizeof result));
  A3=0;
  h_sceAudioOutputPanned(c);
  assert(!memcmp(result,silence,sizeof result));
  A2=GUEST_RAM_END-4;
  g_ch[0].fmt=0x10;
  h_sceAudioOutputBlocking(c);
  assert(result[0]==567 && result[1]==567 && result[2]==-891 && result[3]==-891);
  assert(pushes==4);
  puts("Audio buffer tests passed");
}
