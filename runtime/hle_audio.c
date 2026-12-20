// sceAudio channels (mixed and played by audio_out.c) + sceSasCore (ADPCM voice mixer with PSX-style ADSR envelopes)
#include "rtv_hle.h"
#include <math.h>
#define H(n) static void h_##n(CPU* c)
#define R(n) {#n, h_##n}

int audio_src_open(void); void audio_src_close(int); u32 audio_src_level(int); void audio_src_push(int, const s16*, u32);

// ================= sceAudio =================
#define NCH 8
typedef struct { int used, src; u32 samples, fmt, volL, volR; } AChan;
static AChan g_ch[NCH];

static void out_buffer(AChan* a, u32 volL, u32 volR, u32 addr, int block) {
  s16 st[8192 * 2]; u32 n = a->samples > 8192 ? 8192 : a->samples; int mono = a->fmt == 0x10;
  // A missing stream buffer must not dereference a hole in the guest map.
  // Queue silence for this period so blocking channels still pace the game.
  if ((addr & 1) || !guest_mapped(addr,n*(mono ? 2u : 4u))) {
    static unsigned warnings;
    if (warnings++ < 8) rtv_log("Audio: missing PCM at %08x (%u frames), substituting silence\n",addr,n);
    memset(st,0,n*2*sizeof *st);
  } else {
    const s16* pcm=gptr(addr);
    for (u32 i = 0; i < n; i++) {
      int l = mono ? pcm[i] : pcm[i * 2], r = mono ? pcm[i] : pcm[i * 2 + 1];
      st[i * 2] = (s16)((l * (int)volL) >> 15); st[i * 2 + 1] = (s16)((r * (int)volR) >> 15);
    }
  }
  if (block) { u32 lvl = audio_src_level(a->src); if (lvl > n) gs_delay((u64)(lvl - n) * 1000000ull / 44100ull); }   // hardware pacing: at most one buffer queued ahead
  audio_src_push(a->src, st, n);
}
H(sceAudioChReserve) {
  int ch = (int)A0; if (ch < 0) { for (int i = 0; i < NCH; i++) if (!g_ch[i].used) { ch = i; break; } }
  if (ch < 0 || ch >= NCH) { RET(0x80260003); return; }
  if (g_ch[ch].used) audio_src_close(g_ch[ch].src);
  g_ch[ch] = (AChan){ 1, audio_src_open(), A1, A2, 0x8000, 0x8000 }; RET(ch);
}
H(sceAudioChRelease) { if (A0 < NCH && g_ch[A0].used) { audio_src_close(g_ch[A0].src); g_ch[A0].used = 0; } RET(0); }
H(sceAudioSetChannelDataLen) { if (A0 < NCH) g_ch[A0].samples = A1; RET(0); }
H(sceAudioChangeChannelConfig) { if (A0 < NCH) g_ch[A0].fmt = A1; RET(0); }
H(sceAudioChangeChannelVolume) { if (A0 < NCH) { g_ch[A0].volL = A1; g_ch[A0].volR = A2; } RET(0); }
H(sceAudioGetChannelRestLength) { RET(A0 < NCH && g_ch[A0].used ? audio_src_level(g_ch[A0].src) : 0); }
H(sceAudioOutputBlocking) { if (A0 >= NCH || !g_ch[A0].used) { RET(0x80260002); return; } out_buffer(&g_ch[A0], A1, A1, A2, 1); RET(0); }
H(sceAudioOutputPannedBlocking) { if (A0 >= NCH || !g_ch[A0].used) { RET(0x80260002); return; } out_buffer(&g_ch[A0], A1, A2, A3, 1); RET(0); }
H(sceAudioOutputPanned) { if (A0 >= NCH || !g_ch[A0].used) { RET(0x80260002); return; } out_buffer(&g_ch[A0], A1, A2, A3, 0); RET(0); }

// ================= SAS =================
#define NVOICE 32
enum { ENV_OFF, ENV_ATTACK, ENV_DECAY, ENV_SUSTAIN, ENV_RELEASE };
typedef struct {
  int on, paused, loop, state;
  u32 vag, size;                       // guest address / byte size of the ADPCM data
  u32 blk;                             // current 16-byte block index
  int h1, h2;                          // ADPCM history
  s16 pcm[28 + 1]; int npcm;           // decoded block (+1 slot of history for interpolation)
  u32 loop_blk; int loop_h1, loop_h2, have_loop;
  u32 phase;                           // 20.12 fixed position inside pcm[] (in samples)
  int pitch; int volL, volR;           // pitch 0x1000 = 44100 Hz, volumes 0x1000 = 1.0
  int adsr1, adsr2; int level; int cnt;  // PSX-format ADSR registers, envelope level 0..0x7fff and tick counter
  int ended, last;
} Voice;
static Voice g_v[NVOICE]; static u32 g_grain = 256, g_nvoices = NVOICE;

static const int FILT[5][2] = { { 0, 0 }, { 60, 0 }, { 115, -52 }, { 98, -55 }, { 122, -60 } };
// decode block `v->blk`; returns 0 and stops the voice when the data is exhausted
static int decode_block(Voice* v) {
  if (v->blk >= v->size / 16) return 0;
  const u8* p = gptr(v->vag + v->blk * 16); int shift = p[0] & 15, filt = (p[0] >> 4) & 7, flags = p[1]; if (filt > 4) filt = 4; if (shift > 12) shift = 9;
  if (flags & 4) { v->loop_blk = v->blk; v->loop_h1 = v->h1; v->loop_h2 = v->h2; v->have_loop = 1; }
  for (int i = 0; i < 28; i++) {
    int nib = (i & 1) ? p[2 + i / 2] >> 4 : p[2 + i / 2] & 15; int s = (int)(s16)(nib << 12) >> shift;
    s += (v->h1 * FILT[filt][0] + v->h2 * FILT[filt][1] + 32) >> 6; if (s > 32767) s = 32767; if (s < -32768) s = -32768;
    v->h2 = v->h1; v->h1 = s; v->pcm[i] = (s16)s; }
  v->npcm = 28;
  if (flags & 1) { if ((flags & 2) && v->loop) { v->blk = v->have_loop ? v->loop_blk : 0; v->h1 = v->have_loop ? v->loop_h1 : 0; v->h2 = v->have_loop ? v->loop_h2 : 0; return 2; } return 3; }   // 3: play this block then end
  v->blk++; return 1;
}
// advance one PSX envelope step; rate: 0..127 style value, exp: exponential mode, dec: decreasing
static int env_step(int level, int* cnt, int rate, int exp, int dec) {
  int shift = rate >> 2, step = dec ? -8 + (rate & 3) : 7 - (rate & 3); int wait = 1 << (shift > 11 ? shift - 11 : 0); step <<= (shift < 11 ? 11 - shift : 0);
  if (exp && dec) step = (step * level) >> 15; else if (exp && !dec && level > 0x6000) wait *= 4;
  if (++*cnt < wait) return level; *cnt = 0; level += step; return level < 0 ? 0 : level > 0x7fff ? 0x7fff : level;
}
static void env_tick(Voice* v) {
  int a1 = v->adsr1, a2 = v->adsr2;
  switch (v->state) {
    case ENV_ATTACK: v->level = env_step(v->level, &v->cnt, (a1 >> 8) & 0x7f, (a1 >> 15) & 1, 0); if (v->level >= 0x7fff) { v->state = ENV_DECAY; v->cnt = 0; } break;
    case ENV_DECAY: v->level = env_step(v->level, &v->cnt, ((a1 >> 4) & 15) << 2, 1, 1); if (v->level <= (((a1 & 15) + 1) << 11)) { v->state = ENV_SUSTAIN; v->cnt = 0; } break;
    case ENV_SUSTAIN: v->level = env_step(v->level, &v->cnt, (a2 >> 6) & 0x7f, (a2 >> 15) & 1, (a2 >> 14) & 1); break;
    case ENV_RELEASE: v->level = env_step(v->level, &v->cnt, ((a2 & 31) << 2), (a2 >> 5) & 1, 1); if (v->level <= 0) { v->on = 0; v->ended = 1; } break;
  }
}
static void voice_start(Voice* v) { v->blk = 0; v->h1 = v->h2 = 0; v->have_loop = 0; v->phase = 0; v->npcm = 0; v->level = 0; v->cnt = 0; v->state = ENV_ATTACK; v->on = 1; v->ended = 0; v->last = 0; v->pcm[0] = 0; }
// next output sample of a voice (linear interpolation at the voice pitch)
static int voice_sample(Voice* v) {
  if (!v->npcm) { int r = decode_block(v); if (!r) { v->on = 0; v->ended = 1; return 0; } if (r == 3) v->last = 1; v->phase = 0; }
  u32 i = v->phase >> 12; int fr = (int)(v->phase & 4095); int s0 = v->pcm[i], s1 = i + 1 < (u32)v->npcm ? v->pcm[i + 1] : s0;
  int out = s0 + (((s1 - s0) * fr) >> 12);
  v->phase += (u32)v->pitch;
  if ((v->phase >> 12) >= (u32)v->npcm) { v->phase -= (u32)v->npcm << 12; v->npcm = 0; if (v->last) { v->on = 0; v->ended = 1; } }
  return out;
}
static void sas_mix(s16* out, int add, int volL, int volR) {
  for (u32 n = 0; n < g_grain; n++) {
    int accL = 0, accR = 0;
    for (u32 i = 0; i < g_nvoices; i++) { Voice* v = &g_v[i]; if (!v->on || v->paused) continue;
      int s = voice_sample(v); env_tick(v); s = (s * v->level) >> 15;
      accL += (s * v->volL) >> 12; accR += (s * v->volR) >> 12; }
    if (add) { accL += out[n * 2]; accR += out[n * 2 + 1]; }
    accL = (accL * volL) >> 12; accR = (accR * volR) >> 12;
    out[n * 2] = (s16)(accL > 32767 ? 32767 : accL < -32768 ? -32768 : accL); out[n * 2 + 1] = (s16)(accR > 32767 ? 32767 : accR < -32768 ? -32768 : accR); }
}
H(__sceSasInit) { g_grain = A1 ? A1 : 256; g_nvoices = A2 && A2 <= NVOICE ? A2 : NVOICE; memset(g_v, 0, sizeof g_v); for (int i = 0; i < NVOICE; i++) { g_v[i].pitch = 0x1000; g_v[i].ended = 1; } RET(0); }
H(__sceSasCore) { if (!(A1 & 1) && guest_mapped(A1,(u64)g_grain*4)) sas_mix((s16*)gptr(A1), 0, 0x1000, 0x1000); RET(0); }
H(__sceSasCoreWithMix) { if (!(A1 & 1) && guest_mapped(A1,(u64)g_grain*4)) sas_mix((s16*)gptr(A1), 1, (int)A2, (int)A3); RET(0); }
#define VOICE(v) if (A1 >= g_nvoices) { RET(0x80420010); return; } Voice* v = &g_v[A1]
H(__sceSasSetVoice) { VOICE(v); v->vag = A2; v->size = guest_mapped(A2,A3) ? A3 : 0; v->loop = A4 != 0; v->npcm = 0; RET(0); }
H(__sceSasSetPitch) { VOICE(v); v->pitch = (int)A2; RET(0); }
H(__sceSasSetVolume) { VOICE(v); v->volL = (s16)A2; v->volR = (s16)A3; RET(0); }
H(__sceSasSetKeyOn) { VOICE(v); voice_start(v); RET(0); }
H(__sceSasSetKeyOff) { VOICE(v); if (v->on) { v->state = ENV_RELEASE; v->cnt = 0; } RET(0); }
H(__sceSasSetSimpleADSR) { VOICE(v); v->adsr1 = (int)(A2 & 0xffff); v->adsr2 = (int)(A3 & 0xffff); RET(0); }
H(__sceSasSetPause) { VOICE(v); v->paused = (int)(A2 != 0); RET(0); }
#define SAS0(n) H(n) { RET(0); }
SAS0(__sceSasSetADSR) SAS0(__sceSasSetADSRmode) SAS0(__sceSasSetSL) SAS0(__sceSasSetNoise)
SAS0(__sceSasRevType) SAS0(__sceSasRevParam) SAS0(__sceSasRevEVOL) SAS0(__sceSasRevVON)
H(__sceSasGetPauseFlag) { u32 m = 0; for (u32 i = 0; i < g_nvoices; i++) if (g_v[i].paused) m |= 1u << i; RET(m); }
H(__sceSasGetEndFlag) { u32 m = 0; for (u32 i = 0; i < g_nvoices; i++) if (!g_v[i].on) m |= 1u << i; RET(m); }
H(__sceSasGetEnvelopeHeight) { VOICE(v); RET((u32)v->level << 15); }

static const HleReg regs[] = {
  R(sceAudioChReserve),R(sceAudioChRelease),R(sceAudioSetChannelDataLen),R(sceAudioChangeChannelConfig),R(sceAudioChangeChannelVolume),
  R(sceAudioGetChannelRestLength),R(sceAudioOutputBlocking),R(sceAudioOutputPannedBlocking),R(sceAudioOutputPanned),
  R(__sceSasInit),R(__sceSasCore),R(__sceSasCoreWithMix),R(__sceSasSetVoice),R(__sceSasSetPitch),R(__sceSasSetVolume),R(__sceSasSetKeyOn),
  R(__sceSasSetKeyOff),R(__sceSasSetADSR),R(__sceSasSetADSRmode),R(__sceSasSetSimpleADSR),R(__sceSasSetSL),R(__sceSasSetNoise),R(__sceSasSetPause),
  R(__sceSasRevType),R(__sceSasRevParam),R(__sceSasRevEVOL),R(__sceSasRevVON),R(__sceSasGetPauseFlag),R(__sceSasGetEndFlag),R(__sceSasGetEnvelopeHeight),
};
void hle_audio_register(void) { hle_add(regs, sizeof regs / sizeof *regs); }
