#include "media.h"
#include "rtv_hle.h"
#define H(n) static void h_##n(CPU* c)
#define R(n) {#n, h_##n}
#define NAT 6
typedef struct {
  Decoder *decoder;
  int used; u32 codec;
  u32 buf, bufsize;            // guest buffer
  u32 channels, frame_bytes, data_off, file_size, total_samples, samples_per_frame;
  u32 file_pos;                // file offset of the next byte to be supplied by the game
  u32 fill;                    // bytes of undecoded frame data currently in the buffer
  u32 wr_off;                  // write offset inside the buffer for the next AddStreamData
  u32 cur_sample;              // samples decoded so far
  int all_in_mem;
} Atrac;
static Atrac g_at[NAT];
static u32 le32(u32 a) { return LD32(a); }
static u32 le16(u32 a) { return LD16(a); }

static int parse_riff(Atrac* a, u32 buf, u32 size) {
  if (size < 12 || le32(buf) != 0x46464952u || le32(buf + 8) != 0x45564157u) return 0;      // "RIFF" .. "WAVE"
  u32 p = buf + 12, end = buf + size; int have_fmt = 0, have_data = 0;
  a->total_samples = 0; a->samples_per_frame = 2048;
  while (p + 8 <= end) {
    u32 id = le32(p), len = le32(p + 4), body = p + 8;
    if (id == 0x20746d66u && body + 16 <= end) { a->channels = le16(body + 2); a->frame_bytes = le16(body + 12); have_fmt = 1; if (le16(body) == 0x270) a->samples_per_frame = 1024; }   // "fmt ": 0x270 = ATRAC3, 0xfffe = ATRAC3+
    else if (id == 0x74636166u && body + 4 <= end) a->total_samples = le32(body);                                                   // "fact"
    else if (id == 0x61746164u) { a->data_off = body - buf; have_data = 1; a->file_size = a->data_off + len; break; }               // "data"
    p = body + ((len + 1) & ~1u);
  }
  return have_fmt && have_data && a->frame_bytes;
}
static Atrac* at_get(u32 id) { return id < NAT && g_at[id].used ? &g_at[id] : NULL; }
#define BADID 0x80630005u
H(sceAtracGetAtracID) { for (u32 i = 0; i < NAT; i++) if (!g_at[i].used) { g_at[i] = (Atrac){ .used = 1, .codec = A0 }; RET(i); return; } RET(0x80630003u); }
H(sceAtracReleaseAtracID) { Atrac* a = at_get(A0); if (!a) { RET(BADID); return; } media_close(&a->decoder); a->used = 0; RET(0); }
H(sceAtracSetData) {      // (id, buf, bufSize)
  Atrac* a = at_get(A0); if (!a) { RET(BADID); return; }
  media_close(&a->decoder);
  if (!guest_mapped(A1,A2) || !parse_riff(a, A1, A2) || !a->channels || a->channels > 2 || a->frame_bytes > A2) { RET(0x80630011u); return; }
  a->buf = A1; a->bufsize = A2; a->file_pos = A2 < a->file_size ? A2 : a->file_size; a->all_in_mem = A2 >= a->file_size;
  a->fill = (a->file_pos > a->data_off ? a->file_pos - a->data_off : 0); a->wr_off = A2 % (a->bufsize ? a->bufsize : 1); a->cur_sample = 0;
  if (a->all_in_mem) a->wr_off = 0;
  RET(0);
}
H(sceAtracGetChannel) { Atrac* a = at_get(A0); if (!a) { RET(BADID); return; } if (A1) ST32(A1, a->channels); RET(0); }
H(sceAtracGetSoundSample) {   // (id, *endSample, *loopStart, *loopEnd)
  Atrac* a = at_get(A0); if (!a) { RET(BADID); return; }
  if (A1) ST32(A1, a->total_samples ? a->total_samples - 1 : 0); if (A2) ST32(A2, 0xffffffffu); if (A3) ST32(A3, 0xffffffffu); RET(0);
}
H(sceAtracGetRemainFrame) {   // frames still available in the buffer; -1 when the whole file is in memory
  Atrac* a = at_get(A0); if (!a) { RET(BADID); return; }
  if (!a->frame_bytes) { RET(0x80630011u); return; }
  if (A1) ST32(A1, a->all_in_mem ? 0xffffffffu : a->fill / a->frame_bytes); RET(0);
}
H(sceAtracGetNextDecodePosition) {
  Atrac* a = at_get(A0); if (!a) { RET(BADID); return; }
  if (a->total_samples && a->cur_sample >= a->total_samples) { RET(0x80630024u); return; }   // all data decoded
  if (A1) ST32(A1, a->cur_sample); RET(0);
}
H(sceAtracGetStreamDataInfo) {   // (id, **writePtr, *writableBytes, *readFilePos)
  Atrac* a = at_get(A0); if (!a) { RET(BADID); return; }
  u32 room = a->bufsize - a->fill, left = a->file_size - a->file_pos, to_end = a->bufsize - a->wr_off, n = room < left ? room : left;
  if (a->all_in_mem) n = 0;
  if (n > to_end) n = to_end;
  if (A1) ST32(A1, a->buf + a->wr_off); if (A2) ST32(A2, n); if (A3) ST32(A3, a->file_pos); RET(0);
}
H(sceAtracAddStreamData) {
  Atrac* a = at_get(A0); if (!a) { RET(BADID); return; }
  if (!a->bufsize || A1 > a->bufsize - a->fill || A1 > a->file_size - a->file_pos) { RET(0x80630018u); return; }
  a->fill += A1; a->file_pos += A1; a->wr_off = (a->wr_off + A1) % a->bufsize; RET(0);
}
H(sceAtracDecodeData) {   // (id, outSamples*, *numSamples, *finish, *remainFrame)
  Atrac* a = at_get(A0); if (!a) { RET(BADID); return; }
  u32 n = a->samples_per_frame, fin = 0;
  if (!a->frame_bytes || !a->bufsize) { RET(0x80630011u); return; }
  if (a->fill < a->frame_bytes) {
    if (A2) ST32(A2, 0);
    if (A3) ST32(A3, a->file_pos == a->file_size);
    if (A4) ST32(A4, 0);
    RET(0);
    return;
  }
  if (a->file_pos == a->file_size && a->fill < 2*a->frame_bytes) fin=1;
  if (a->total_samples && a->cur_sample + n >= a->total_samples) { n = a->total_samples > a->cur_sample ? a->total_samples - a->cur_sample : 0; fin = 1; }
  if (A1 && n) {
    if (!guest_mapped(A1,(u64)a->samples_per_frame*a->channels*2)) { RET(0x80630011u); return; }
    u32 pos = (a->file_pos - a->fill) % a->bufsize;
    const u8 *src = gptr(a->buf + pos);
    u8 *wrap = NULL;
    if (a->frame_bytes > a->bufsize - pos) {
      u32 first = a->bufsize - pos;
      wrap = malloc(a->frame_bytes);
      if (!wrap) { RET(0x80630011u); return; }
      memcpy(wrap, src, first);
      memcpy(wrap + first, gptr(a->buf), a->frame_bytes - first);
      src = wrap;
    }
    media_audio(&a->decoder, src, a->frame_bytes, gptr(A1), a->channels, a->samples_per_frame);
    free(wrap);
  }
  a->cur_sample += n; if (a->fill >= a->frame_bytes) a->fill -= a->frame_bytes;
  if (A2) ST32(A2, n); if (A3) ST32(A3, fin); if (A4) ST32(A4, a->all_in_mem ? 0xffffffffu : a->fill / a->frame_bytes); RET(0);
}
H(sceAtracGetInternalErrorInfo) { if (A1) ST32(A1, 0); RET(0); }
static const HleReg regs[] = {
  R(sceAtracGetAtracID), R(sceAtracReleaseAtracID), R(sceAtracSetData), R(sceAtracGetChannel), R(sceAtracGetSoundSample), R(sceAtracGetRemainFrame),
  R(sceAtracGetNextDecodePosition), R(sceAtracGetStreamDataInfo), R(sceAtracAddStreamData), R(sceAtracDecodeData), R(sceAtracGetInternalErrorInfo),
};
void hle_atrac_register(void) { hle_add(regs, sizeof regs / sizeof *regs); }
