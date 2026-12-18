#pragma once
#include "rtv_hle.h"
typedef struct Decoder Decoder;
void media_close(Decoder **d);
void media_audio(Decoder **d, const u8 *src, int bytes, s16 *pcm, int channels, int samples);
int media_video(Decoder **d, const u8 *src, int bytes, u8 *yuv);
