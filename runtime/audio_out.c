// Host audio output: any number of sources (one per sceAudio channel) are mixed by a device thread and played at 44.1 kHz stereo s16.
// Linux: ALSA through dlopen (no headers/libs needed at build time); Windows: waveOut; otherwise (or if the device cannot be opened)
// a timer thread consumes the sources at real time so the guest keeps hardware pacing.
#include "rtv_hle.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#else
#include <dlfcn.h>
#endif

#define RING 16384u     // frames per source (power of two)
#define NSRC 8
#define CHUNK 512       // frames per device write
typedef struct { s16* buf; u32 rd, wr; int used; } Src;     // rd/wr are free-running frame counters
static Src g_src[NSRC];
static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static volatile int g_dev_ok;

static void sleep_us(unsigned us) { struct timespec ts = { us / 1000000u, (long)(us % 1000000u) * 1000 }; nanosleep(&ts, NULL); }

static void mix_chunk(s16* out) {
  int32_t acc[CHUNK * 2]; memset(acc, 0, sizeof acc);
  pthread_mutex_lock(&g_mx);
  for (int i = 0; i < NSRC; i++) { Src* s = &g_src[i]; if (!s->used) continue;
    u32 avail = s->wr - s->rd, n = avail < CHUNK ? avail : CHUNK;
    for (u32 k = 0; k < n; k++) { u32 p = ((s->rd + k) & (RING - 1)) * 2; acc[k * 2] += s->buf[p]; acc[k * 2 + 1] += s->buf[p + 1]; }
    s->rd += n; }
  pthread_mutex_unlock(&g_mx);
  for (u32 k = 0; k < CHUNK * 2; k++) { int32_t v = acc[k]; out[k] = (s16)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }
  static FILE* dump; static int dinit; if (!dinit) { dinit = 1; const char* e = getenv("RTV_AUDIODUMP"); if (e) dump = fopen(e, "wb"); }   // raw s16le stereo 44100 Hz, for tests
  if (dump) { fwrite(out, 4, CHUNK, dump); fflush(dump); }
}

#ifdef _WIN32
static int dev_run(void) {
  WAVEFORMATEX f = { WAVE_FORMAT_PCM, 2, 44100, 44100 * 4, 4, 16, 0 }; HWAVEOUT h;
  if (waveOutOpen(&h, WAVE_MAPPER, &f, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) return 0;
  enum { NB = 6 }; static s16 pcm[NB][CHUNK * 2]; static WAVEHDR hd[NB];
  for (int i = 0; i < NB; i++) { memset(&hd[i], 0, sizeof hd[i]); hd[i].lpData = (LPSTR)pcm[i]; hd[i].dwBufferLength = CHUNK * 4; mix_chunk(pcm[i]);
    waveOutPrepareHeader(h, &hd[i], sizeof hd[i]); waveOutWrite(h, &hd[i], sizeof hd[i]); }
  g_dev_ok = 1;
  for (;;) { int did = 0;
    for (int i = 0; i < NB; i++) if (hd[i].dwFlags & WHDR_DONE) { mix_chunk(pcm[i]); waveOutWrite(h, &hd[i], sizeof hd[i]); did = 1; }
    if (!did) Sleep(2); }
}
#else
typedef int (*p_open)(void**, const char*, int, int); typedef int (*p_params)(void*, int, int, unsigned, unsigned, int, unsigned);
typedef long (*p_writei)(void*, const void*, unsigned long); typedef int (*p_recover)(void*, int, int);
static int dev_run(void) {
  void* so = dlopen("libasound.so.2", RTLD_NOW); if (!so) return 0;
  p_open op = (p_open)dlsym(so, "snd_pcm_open"); p_params sp = (p_params)dlsym(so, "snd_pcm_set_params");
  p_writei wi = (p_writei)dlsym(so, "snd_pcm_writei"); p_recover rc = (p_recover)dlsym(so, "snd_pcm_recover");
  void* pcm = NULL; if (!op || !sp || !wi || !rc || op(&pcm, "default", 0, 0) < 0) return 0;
  if (sp(pcm, 2 /*S16_LE*/, 3 /*RW_INTERLEAVED*/, 2, 44100, 1, 80000) < 0) return 0;
  g_dev_ok = 1; rtv_log("audio: ALSA device opened\n"); static s16 buf[CHUNK * 2];
  for (;;) { mix_chunk(buf); long r = wi(pcm, buf, CHUNK); if (r < 0) rc(pcm, (int)r, 1); }
}
#endif

static void* audio_thread(void* a) {
  (void)a;
  if (!getenv("RTV_NOAUDIO") && dev_run()) return NULL;     // dev_run only returns when the device could not be opened
  static s16 buf[CHUNK * 2]; u64 next = now_us();            // fallback: consume at real time so the guest sees hardware pacing
  for (;;) { mix_chunk(buf); next += (u64)CHUNK * 1000000ull / 44100ull; u64 n = now_us(); if (next > n) sleep_us((unsigned)(next - n)); else next = n; }
  return NULL;
}
static void audio_start(void) { pthread_t t; if (pthread_create(&t, NULL, audio_thread, NULL) == 0) pthread_detach(t); }

int audio_src_open(void) {
  pthread_once(&g_once, audio_start);
  pthread_mutex_lock(&g_mx);
  for (int i = 0; i < NSRC; i++) if (!g_src[i].used) { if (!g_src[i].buf) g_src[i].buf = calloc(RING * 2, sizeof(s16)); g_src[i].rd = g_src[i].wr = 0; g_src[i].used = 1; pthread_mutex_unlock(&g_mx); return i; }
  pthread_mutex_unlock(&g_mx); return -1;
}
void audio_src_close(int id) { if (id < 0 || id >= NSRC) return; pthread_mutex_lock(&g_mx); g_src[id].used = 0; pthread_mutex_unlock(&g_mx); }
u32 audio_src_level(int id) { if (id < 0 || id >= NSRC) return 0; pthread_mutex_lock(&g_mx); u32 l = g_src[id].wr - g_src[id].rd; pthread_mutex_unlock(&g_mx); return l; }
// push interleaved stereo s16 frames; frames beyond the ring capacity are dropped
void audio_src_push(int id, const s16* stereo, u32 frames) {
  if (id < 0 || id >= NSRC) return;
  pthread_mutex_lock(&g_mx); Src* s = &g_src[id];
  for (u32 k = 0; k < frames && s->wr - s->rd < RING; k++) { u32 p = (s->wr & (RING - 1)) * 2; s->buf[p] = stereo[k * 2]; s->buf[p + 1] = stereo[k * 2 + 1]; s->wr++; }
  pthread_mutex_unlock(&g_mx);
}
