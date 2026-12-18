#include "media.h"
static Decoder *video, *audio;
static u32 stream_bytes;
#include "rtv_hle.h"
#include <stdlib.h>
#include <string.h>
#define H(n) static void h_##n(CPU* c)
#define R(n) {#n, h_##n}

#define MPEG_NO_DATA     0x80618001u
#define MPEG_INVALID     0x806101feu
static u32 be32(u32 a) { u32 v = LD32(a); return (v >> 24) | ((v >> 8) & 0xff00) | ((v << 8) & 0xff0000) | (v << 24); }

// SceMpegRingbuffer: packets, packetsRead, packetsWritten, packetsFree, packetSize, data, callback, cbparam, dataUpperBound, sema, mpeg
H(sceMpegInit) { RET(0); }
H(sceMpegFinish) { RET(0); }
H(sceMpegQueryMemSize) { RET(0x10000); }
H(sceMpegRingbufferQueryMemSize) { RET(A0 * 0x848); }
H(sceMpegRingbufferConstruct) {
  u32 rb = A0, packets = A1, data = A2, size = A3, cb = A4, par = A5;
  ST32(rb + 0, packets); ST32(rb + 4, 0); ST32(rb + 8, 0); ST32(rb + 12, packets); ST32(rb + 16, 2048);
  ST32(rb + 20, data); ST32(rb + 24, cb); ST32(rb + 28, par); ST32(rb + 32, data + (size ? size : packets * 2048)); ST32(rb + 36, 0); ST32(rb + 40, 0);
  RET(0);
}
H(sceMpegRingbufferDestruct) { RET(0); }
H(sceMpegRingbufferAvailableSize) { RET(LD32(A0 + 12)); }
H(sceMpegRingbufferPut) {   // (rb, numPackets, available): pull data through the guest callback, as the PSP does
  u32 rb = A0, want = A1, avail = A2, cb = LD32(rb + 24), done = 0;
  if (!cb || !want || !avail) { RET(0); return; }
  if (want > avail) want = avail;
  u32 packets = LD32(rb + 0), data = LD32(rb + 20);
  if (want > LD32(rb + 12)) want = LD32(rb + 12);
  while (want) {
    // The callback blocks on file IO and other guest threads (the demuxer consuming packets) run meanwhile,
    // so the counters must be re-read after every callback instead of being cached across it.
    u32 pos = LD32(rb + 8) % packets, n = want < packets - pos ? want : packets - pos;
    u32 got = guest_call(c, cb, data + pos * 2048, n, LD32(rb + 28), 0);
    if ((s32)got <= 0) break;
    if (got > n) got = n;
    ST32(rb+4,LD32(rb+4)+got);
    ST32(rb + 8, LD32(rb + 8) + got); ST32(rb + 12, LD32(rb + 12) - got);
    done += got; want -= got;
    if (got < n) break;
  }
  RET(done);
}

H(sceMpegAvcDecodeMode) { RET(0); }
H(sceMpegQueryStreamOffset) {   // (mpeg, psmf header, int* offset)
  if (LD32(A1) != 0x464d5350u) { RET(MPEG_INVALID); return; }     // "PSMF"
  stream_bytes = be32(A1 + 12); u32 off = be32(A1 + 8); ST32(A2, off); RET((off & 0x7ff) ? MPEG_INVALID : 0);
}
H(sceMpegQueryStreamSize) {     // (psmf header, int* size)
  if (LD32(A0) != 0x464d5350u) { RET(MPEG_INVALID); return; }
  u32 sz = be32(A0 + 12); stream_bytes = sz; ST32(A1, sz); RET((sz & 0x7ff) ? MPEG_INVALID : 0);
}
// ---- MPEG-PS demux over the guest ring buffer (2048-byte sectors: pack header + one PES packet) ----
typedef struct { u8* data; u32 size, cap; u64 pts, dts; int has_pts; } Acc;
typedef struct { u8* data; u32 size; u64 pts, dts; } AuQ;
#define QMAX 256
static struct {
  u32 rb, consumed;         // ring buffer address, sectors consumed so far
  Acc vid, aud; AuQ vq[QMAX], aq[QMAX]; int vn, an; int created;
} g_mp;
static void acc_push(Acc* a, const u8* d, u32 n) { if (a->size + n > a->cap) { a->cap = (a->size + n) * 2 + 4096; a->data = realloc(a->data, a->cap); } memcpy(a->data + a->size, d, n); a->size += n; }
static void q_emit(AuQ* q, int* qn, Acc* a) {
  if (!a->size) return;
  if (*qn >= QMAX) { free(q[0].data); memmove(q, q + 1, sizeof(AuQ) * (QMAX - 1)); (*qn)--; }
  q[*qn] = (AuQ){ a->data, a->size, a->pts, a->dts }; (*qn)++; a->data = NULL; a->size = a->cap = 0; a->has_pts = 0;
}
static u64 rd_ts(const u8* p) { return ((u64)(p[0] >> 1 & 7) << 30) | ((u64)p[1] << 22) | ((u64)(p[2] >> 1) << 15) | ((u64)p[3] << 7) | (p[4] >> 1); }
static void demux_sector(const u8* s) {
  if (s[0] || s[1] || s[2] != 1 || s[3] != 0xba) return;
  u32 p = 14 + (s[13] & 7);
  while (p + 6 <= 2048 && !s[p] && !s[p + 1] && s[p + 2] == 1) {
    u8 id = s[p + 3]; u32 len = (u32)s[p + 4] << 8 | s[p + 5], end = p + 6 + len; if (end > 2048) end = 2048;
    if (id == 0xe0 || id == 0xbd) {
      u32 q = p + 6; if (q+3>end) break;
      if ((s[q] & 0xc0) != 0x80) { p = end; continue; }
      u8 fl = s[q + 1], hl = s[q + 2]; u64 pts = 0, dts = 0; int hp = (fl & 0x80) != 0;
      if (q + 3 + hl > end || (hp && hl<5) || ((fl&0x40) && hl<10)) break;
      if (hp) pts = rd_ts(s + q + 3);
      dts = (fl & 0x40) ? rd_ts(s + q + 8) : pts;
      u32 pay = q + 3 + hl; if (pay > end) pay = end;
      if (id == 0xe0) {
        // PTS occurs only on selected PES packets. AUD NALs delimit pictures.
        Acc *a = &g_mp.vid;
        u32 scan = a->size > 4 ? a->size - 4 : 0;
        acc_push(a, s + pay, end - pay);
        for (u32 i = scan; i + 4 < a->size; i++) {
          if (a->data[i] || a->data[i+1] || a->data[i+2] || a->data[i+3] != 1 || a->data[i+4] != 9) continue;
          if (i) {
            Acc frame = { .pts = a->pts, .dts = a->dts };
            acc_push(&frame, a->data, i);
            q_emit(g_mp.vq, &g_mp.vn, &frame);
            a->size -= i;
            memmove(a->data, a->data+i, a->size);
            i = 0;
          }
          a->pts = hp ? pts : a->pts + 3003;
          a->dts = hp ? dts : a->dts + 3003;
          hp = 0;
        }
      } else {
        if (pay + 4 <= end) pay += 4;      // private-stream-1 sub-header (stream id + frame info)
        // Private PES packets can begin halfway through an ATRAC frame.
        Acc *a = &g_mp.aud;
        if (!a->has_pts && hp) { a->pts = pts; a->has_pts = 1; }
        acc_push(a, s + pay, end - pay);
        while (a->size >= 8) {
          if (a->data[0] != 0x0f || a->data[1] != 0xd0) {
            a->size--; memmove(a->data, a->data + 1, a->size); continue;
          }
          u32 bytes = (((a->data[2] & 3) << 8) + a->data[3] + 1) * 8;
          if (a->size < bytes + 8) break;
          Acc frame = { .pts = a->pts, .dts = ~0ull };
          acc_push(&frame, a->data + 8, bytes);
          q_emit(g_mp.aq, &g_mp.an, &frame);
          a->pts += 4180;
          a->size -= bytes + 8;
          memmove(a->data, a->data + bytes + 8, a->size);
        }
      }
    }
    p = end;
  }
}
// Consume every sector the game has written to the ring.
static void demux_ring(int *queued) {
  u32 rb = g_mp.rb; if (!rb) return;
  u32 packets = LD32(rb), written = LD32(rb + 8), data = LD32(rb + 20);
  while (g_mp.consumed < written && !*queued) {
    demux_sector((const u8*)gptr(data + (g_mp.consumed % packets) * 2048)); g_mp.consumed++;
    ST32(rb + 12, LD32(rb + 12) + 1);   // packetsFree
  }
}
H(sceMpegCreate) {   // (mpeg*, data, size, ringbuffer, frameWidth, mode, ddrtop)
  ST32(A0, A1 ? A1 : 0x1000); if (A3) ST32(A3 + 40, A0);
  for (int i = 0; i < g_mp.vn; i++) free(g_mp.vq[i].data);
  for (int i = 0; i < g_mp.an; i++) free(g_mp.aq[i].data);
  free(g_mp.vid.data); free(g_mp.aud.data); memset(&g_mp, 0, sizeof g_mp); g_mp.rb = A3; g_mp.created = 1; RET(0);
}
static u32 g_stream_ids = 0;
H(sceMpegRegistStream) {        // (mpeg, streamType, streamNum) -> handle
  u32 h = guest_alloc(0x20, 16, 0, "mpeg-stream"); if (!h) { RET(0); return; }
  ST32(h, A1); ST32(h + 4, A2); ST32(h + 8, ++g_stream_ids); RET(h);
}
H(sceMpegUnRegistStream) { if (A1) guest_free(A1); RET(0); }
H(sceMpegMallocAvcEsBuf) { RET(guest_alloc(0x100, 16, 0, "mpeg-esbuf")); }
H(sceMpegFreeAvcEsBuf) { if (A1) guest_free(A1); RET(0); }
H(sceMpegInitAu) {              // (mpeg, esbuf, au*)
  for (int i = 0; i < 6; i++) ST32(A2 + i * 4, 0xffffffffu);
  ST32(A2 + 16, A1); ST32(A2 + 20, 0); RET(0);
}
static AuQ pending;
H(sceMpegDelete) {
  media_close(&video);
  media_close(&audio);
  free(pending.data);
  pending = (AuQ){0};
  for (int i=0; i<g_mp.vn; i++) free(g_mp.vq[i].data);
  for (int i=0; i<g_mp.an; i++) free(g_mp.aq[i].data);
  free(g_mp.vid.data);
  free(g_mp.aud.data);
  memset(&g_mp,0,sizeof g_mp);
  RET(0);
}
static void put_au(u32 au, const AuQ* q) {
  if (getenv("RTV_MPEGDBG")) rtv_log("AU %x %llu size=%u\n",au,(unsigned long long)q->pts,q->size);
  ST32(au, (u32)(q->pts >> 32)); ST32(au + 4, (u32)q->pts); ST32(au + 8, (u32)(q->dts >> 32)); ST32(au + 12, (u32)q->dts);
  ST32(au + 20, q->size);
  u32 es = LD32(au + 16); if (q == g_mp.vq) { free(pending.data); pending = *q; }
  else if (es && q->size <= 8192) memcpy(gptr(es), q->data, q->size);
}
static u32 get_au(AuQ* q, int* qn, Acc* acc, u32 au) {
  demux_ring(qn);
  { static int dbg = -1, cnt; if (dbg < 0) dbg = getenv("RTV_MPEGDBG") != NULL; if (dbg && cnt++ < 40) { u32 rb = g_mp.rb;
      rtv_log("mpeg get_au rb=%08x consumed=%u written=%u free=%u vq=%d aq=%d vacc=%u first=%02x%02x%02x%02x\n", rb, g_mp.consumed, rb ? LD32(rb + 8) : 0, rb ? LD32(rb + 12) : 0, g_mp.vn, g_mp.an, g_mp.vid.size, rb ? LD8(LD32(rb + 20)) : 0, rb ? LD8(LD32(rb + 20) + 1) : 0, rb ? LD8(LD32(rb + 20) + 2) : 0, rb ? LD8(LD32(rb + 20) + 3) : 0); } }
  if (!*qn) {
    // The final access unit has no successor PES to close it: release it once the ring is drained.
    if (acc == &g_mp.vid && acc->size && g_mp.consumed * 2048 >= stream_bytes) q_emit(q, qn, acc); else return MPEG_NO_DATA; }
  if (!*qn) return MPEG_NO_DATA;
  put_au(au, &q[0]); if (q != g_mp.vq) free(q[0].data); memmove(q, q + 1, sizeof(AuQ) * (size_t)(--*qn)); return 0;
}
H(sceMpegGetAvcAu) { RET(get_au(g_mp.vq, &g_mp.vn, &g_mp.vid, A2)); }
H(sceMpegGetAtracAu) { RET(get_au(g_mp.aq, &g_mp.an, &g_mp.aud, A2)); }
H(sceMpegQueryAtracEsSize) { if (A1) ST32(A1, 0x2000); if (A2) ST32(A2, 0x2000); RET(0); }
H(sceMpegAtracDecode) { if (A2) media_audio(&audio, gptr(LD32(A1+16)), LD32(A1+20), gptr(A2), 2, 2048); RET(0); }
H(sceMpegAvcQueryYCbCrSize) { u32 w = A2, h = A3; if (A4) ST32(A4, ((w + 15) >> 4) * ((h + 15) >> 4) * 384); RET(0); }
H(sceMpegAvcInitYCbCr) { RET(0); }
H(sceMpegAvcDecodeYCbCr) {
  int got = pending.data && media_video(&video, pending.data, pending.size, gptr(LD32(A2)));
  free(pending.data); pending = (AuQ){0};
  if (A3) ST32(A3, got);
  RET(0);
}
H(sceMpegAvcDecodeStopYCbCr) {
  int got = video && A1 && media_video(&video, NULL, 0, gptr(LD32(A1)));
  if (A2) ST32(A2, got);
  RET(0);
}
static u32 clip8(int x) { return x < 0 ? 0 : x > 255 ? 255 : x; }
H(sceMpegAvcCsc) {
  u32 x = LD32(A2), y = LD32(A2 + 4), w = LD32(A2 + 8), h = LD32(A2 + 12);
  const u8 *src = gptr(A1);
  if (x > 480 || y > 272 || w > 480-x || h > 272-y || w > A3) { RET(MPEG_INVALID); return; }
  for (u32 j = 0; j < h; j++) {
    u32 *row = gptr(A4 + j * A3 * 4);
    for (u32 i = 0; i < w; i++) {
      int l = 298 * (src[(y+j)*480+x+i] - 16) + 128;
      int k = 480*272 + ((y+j)/2)*240 + (x+i)/2;
      int u = src[k]-128, v = src[k+240*136]-128;
      row[i] = 0xff000000 | clip8((l+409*v)>>8) |
        (clip8((l-100*u-208*v)>>8)<<8) | (clip8((l+516*u)>>8)<<16);
    }
  }
  RET(0);
}

static const HleReg regs[] = {
  R(sceMpegInit),R(sceMpegFinish),R(sceMpegQueryMemSize),R(sceMpegRingbufferQueryMemSize),R(sceMpegRingbufferConstruct),R(sceMpegRingbufferDestruct),
  R(sceMpegRingbufferAvailableSize),R(sceMpegRingbufferPut),R(sceMpegCreate),R(sceMpegDelete),R(sceMpegAvcDecodeMode),R(sceMpegQueryStreamOffset),
  R(sceMpegQueryStreamSize),R(sceMpegRegistStream),R(sceMpegUnRegistStream),R(sceMpegMallocAvcEsBuf),R(sceMpegFreeAvcEsBuf),R(sceMpegInitAu),
  R(sceMpegGetAvcAu),R(sceMpegGetAtracAu),R(sceMpegQueryAtracEsSize),R(sceMpegAtracDecode),R(sceMpegAvcQueryYCbCrSize),R(sceMpegAvcInitYCbCr),
  R(sceMpegAvcDecodeYCbCr),R(sceMpegAvcDecodeStopYCbCr),R(sceMpegAvcCsc),
};
void hle_mpeg_register(void) { hle_add(regs, sizeof regs / sizeof *regs); }
