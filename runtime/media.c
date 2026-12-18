#include "media.h"
#ifdef RTV_MEDIA
#include <libavcodec/avcodec.h>

struct Decoder {
  AVCodecContext *ctx;
  AVFrame *frame;
  AVPacket *pkt;
};
void media_close(Decoder **slot) {
  Decoder *d = *slot;
  if (!d) return;
  avcodec_free_context(&d->ctx);
  av_packet_free(&d->pkt);
  av_frame_free(&d->frame);
  free(d);
  *slot = NULL;
}

static AVFrame *decode(Decoder **slot, const u8 *src, int bytes, int channels) {
  Decoder *d = *slot;
  if (!d) {
    const AVCodec *codec = avcodec_find_decoder(channels ? AV_CODEC_ID_ATRAC3P : AV_CODEC_ID_H264);
    if (!codec || !(*slot = d = calloc(1, sizeof *d))) return NULL;
    if (!(d->ctx = avcodec_alloc_context3(codec)) || !(d->pkt = av_packet_alloc()) ||
        !(d->frame = av_frame_alloc())) goto fail;
    d->ctx->thread_count = 1;
    if (channels) {
      av_channel_layout_default(&d->ctx->ch_layout, channels);
      d->ctx->sample_rate = 44100;
      d->ctx->block_align = bytes;
    }
    if (avcodec_open2(d->ctx, codec, NULL) < 0) goto fail;
  }
  if (bytes) {
    if (av_new_packet(d->pkt, bytes) < 0) return NULL;
    memcpy(d->pkt->data, src, bytes);
  }
  int rc = avcodec_send_packet(d->ctx, bytes ? d->pkt : NULL);
  av_packet_unref(d->pkt);
  if (rc < 0 && rc != AVERROR_EOF) return NULL;
  if (avcodec_receive_frame(d->ctx, d->frame) < 0) return NULL;
  if (getenv("RTV_MEDIA_DEBUG"))
    rtv_log("decoded %s %d bytes -> %dx%d %d samples\n", d->ctx->codec->name, bytes,
            d->frame->width, d->frame->height, d->frame->nb_samples);
  return d->frame;
fail:
  media_close(slot);
  return NULL;
}
#else
void media_close(Decoder **slot) {}
#endif
void media_audio(Decoder **d, const u8 *src, int bytes, s16 *pcm, int channels, int samples) {
  memset(pcm, 0, samples * channels * sizeof *pcm);
#ifdef RTV_MEDIA
  AVFrame *f = decode(d, src, bytes, channels);
  if (!f || f->format != AV_SAMPLE_FMT_FLTP) return;
  for (int i = 0; i < samples && i < f->nb_samples; i++)
    for (int j = 0; j < channels; j++) {
      float v = ((float *)f->data[j % f->ch_layout.nb_channels])[i] * 32768.f;
      pcm[i * channels + j] = v < -32768 ? -32768 : v > 32767 ? 32767 : (s16)lrintf(v);
    }
#endif
}
int media_video(Decoder **d, const u8 *src, int bytes, u8 *yuv) {
#ifdef RTV_MEDIA
  AVFrame *f = decode(d, src, bytes, 0);
  if (!f || (f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P) || f->width != 480 || f->height != 272) return 0;
  // The PSP movies use full-range JPEG YUV as well as limited-range YUV.
  // Normalize here so queued surfaces all use the same CSC convention.
  int full = f->format == AV_PIX_FMT_YUVJ420P || f->color_range == AVCOL_RANGE_JPEG;
  for (int k = 0; k < 3; k++) {
    int w = k ? 240 : 480, h = k ? 136 : 272;
    for (int j = 0; j < h; j++, yuv += w) {
      const u8 *row = f->data[k] + j*f->linesize[k];
      if (!full) memcpy(yuv,row,w);
      else for (int i=0; i<w; i++) yuv[i] = 16 + (row[i]*(k ? 224 : 219) + 127)/255;
    }
  }
#else
  memset(yuv, 128, 480*272*3/2);
#endif
  return 1;
}
