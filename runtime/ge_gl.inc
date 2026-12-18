// Optional desktop GL acceleration for textured, transformed triangles.
// CPU vertex processing and guest VRAM are shared with the software path.
#if (defined(__linux__) || defined(_WIN64)) && !defined(RTV_FTRACE)
#include "ge_gl_api.inc"
enum {
  TEX2D=0x0de1, FBO=0x8d40, RGBA=0x1908, DEPTH=0x1902, UBYTE=0x1401,
  GL_U16=0x1403, FLOAT32=0x1406, MIN_FILTER=0x2801, MAG_FILTER=0x2800,
  NEAREST=0x2600, LINEAR=0x2601, COLOR_ATTACHMENT=0x8ce0, DEPTH_ATTACHMENT=0x8d00,
  DEPTH_TEST=0xb71, CULL_FACE=0xb44, BLEND=0xbe2, PACK_ROW=0xd02, UNPACK_ROW=0xcf2
};
static struct {
  int status, active, alpha_ref;
  pthread_t owner;
  unsigned attachments[2];
  int replace;
  Surf target;
} gpu;

static unsigned compile_shader(unsigned kind, const char* source) {
  unsigned shader = glCreateShader(kind);
  glShaderSource(shader, 1, &source, NULL);
  glCompileShader(shader);
  int ok = 0;
  glGetShaderiv(shader, 0x8b81, &ok);
  if (!ok) {
    char msg[512] = {0};
    glGetShaderInfoLog(shader, sizeof msg, NULL, msg);
    rtv_log("GE shader failed: %s\n", msg);
    return 0;
  }
  return shader;
}

static void bind_image(unsigned name, int filter) {
  glBindTexture(TEX2D, name);
  glTexParameteri(TEX2D, MIN_FILTER, filter);
  glTexParameteri(TEX2D, MAG_FILTER, filter);
}

static int init_gpu(void) {
  if (getenv("RTV_SOFTWARE") || getenv("RTV_GEDBG") || !open_gl_context()) return 0;
  const char* renderer = glGetString(0x1f01);
  if (!renderer || strstr(renderer,"llvmpipe") || strstr(renderer,"softpipe")) return 0;
  unsigned vs = compile_shader(0x8b31,
    "#version 330 compatibility\n"
    "layout(location=0) in vec4 p;layout(location=1) in vec2 uv;layout(location=2) in vec4 c;"
    "out vec2 st;out vec4 color;"
    "void main(){gl_Position=vec4(p.x,-p.y,p.z,p.w);st=uv;color=c;}");
  unsigned fs = compile_shader(0x8b30,
    "#version 330 compatibility\n"
    "in vec2 st;in vec4 color;uniform sampler2D image;uniform int ref,replaceTex;out vec4 pixel;"
    "void main(){vec4 t=texture(image,st);"
    "t=floor(t*255.0+0.5)/255.0;"
    "pixel=replaceTex!=0?t:clamp(t*color*vec4(2,2,2,1),0.0,1.0);"
    "if(int(pixel.a*255.0+0.5)<=ref)discard;}");
  if (!vs || !fs) return 0;
  unsigned program = glCreateProgram();
  glAttachShader(program,vs); glAttachShader(program,fs); glLinkProgram(program);
  int ok = 0;
  glGetProgramiv(program,0x8b82,&ok);
  if (!ok) return 0;
  glUseProgram(program);
  gpu.replace = glGetUniformLocation(program,"replaceTex");
  gpu.alpha_ref = glGetUniformLocation(program,"ref");
  unsigned fb;
  glGenFramebuffers(1,&fb); glBindFramebuffer(FBO,fb);
  glGenTextures(2,gpu.attachments);
  for (int i=0; i<2; ++i) {
    bind_image(gpu.attachments[i],NEAREST);
    glTexImage2D(TEX2D,0,i ? 0x81a5 : 0x8058,480,272,0,i ? DEPTH : RGBA,i ? GL_U16 : UBYTE,NULL);
    glFramebufferTexture2D(FBO,i ? DEPTH_ATTACHMENT : COLOR_ATTACHMENT,TEX2D,gpu.attachments[i],0);
  }
  if (glCheckFramebufferStatus(FBO)!=0x8cd5) return 0;
  glViewport(0,0,480,272);
  glDepthFunc(0x0206); // GEQUAL
  glDisable(0xbd0); // dither
  for (unsigned i=0;i<3;i++) glEnableVertexAttribArray(i);
  if (glGetError()) return 0;
  gpu.owner = pthread_self();
  rtv_log("GE accelerated triangles: %s\n",renderer);
  return 1;
}

static void gpu_sync(void) {
  if (!gpu.active) return;
  const Surf* f = &gpu.target;
  glPixelStorei(PACK_ROW,f->fbstride);
  glReadPixels(0,0,480,272,RGBA,UBYTE,gptr(f->fb));
  glPixelStorei(PACK_ROW,f->depthstride);
  glReadPixels(0,0,480,272,DEPTH,GL_U16,gptr(f->depth));
  gpu.active = 0;
}

static void gpu_begin(const Surf* f) {
  if (gpu.active && (gpu.target.fb!=f->fb || gpu.target.depth!=f->depth ||
      gpu.target.fbstride!=f->fbstride || gpu.target.depthstride!=f->depthstride)) gpu_sync();
  if (gpu.active) return;
  gpu.target = *f;
  glPixelStorei(UNPACK_ROW,f->fbstride);
  glBindTexture(TEX2D,gpu.attachments[0]);
  glTexSubImage2D(TEX2D,0,0,0,480,272,RGBA,UBYTE,gptr(f->fb));
  glPixelStorei(UNPACK_ROW,f->depthstride);
  glBindTexture(TEX2D,gpu.attachments[1]);
  glTexSubImage2D(TEX2D,0,0,0,480,272,DEPTH,GL_U16,gptr(f->depth));
  glPixelStorei(UNPACK_ROW,0);
  gpu.active = 1;
}

// A transfer or guest read of a pending target must see the latest pixels.
static int touches_target(const Surf* f, u32 addr, u32 size) {
  u32 start = GP(addr), end = start + size;
  return (start < GP(f->fb) + 272 * f->fbstride * 4 && end > GP(f->fb)) ||
         (start < GP(f->depth) + 272 * f->depthstride * 2 && end > GP(f->depth));
}

static void gpu_access(u32 addr, u32 bytes) {
  if (gpu.active && touches_target(&gpu.target, addr, bytes)) gpu_sync();
}

static unsigned texture_bytes(const Tex* t) {
  if (t->stride < t->w || t->stride > 512) return 0;
  if (t->fmt >= 8 && t->fmt <= 10) {
    if (t->swz || (t->stride & 3) || (t->h & 3)) return 0;
    return t->stride * t->h / (t->fmt == 8 ? 2 : 1);
  }
  unsigned row;
  switch (t->fmt) {
    case 1: row = t->stride * 2; break;
    case 3: row = t->stride * 4; break;
    case 4: row = t->stride / 2; break;
    case 5: row = t->stride; break;
    default: return 0;
  }
  if (t->swz && ((t->h & 7) || (row & 15))) return 0;
  return row * t->h;
}

// Keep a copy of the encoded texture and palette. PSP memory addresses
// get reused, so address equality alone isn't sufficient for cache hits.
static void bind_guest_texture(const Tex* t, int filter, unsigned wrap, unsigned bytes) {
  typedef struct {
    Tex tex;
    u32 palette[256];
    u8 *pixels;
    unsigned name;
  } Entry;
  static Entry cache[64][4];
  static unsigned next[64];
  static u32 converted[512*512];
  unsigned palette_bytes = t->fmt == 4 ? 64 : t->fmt == 5 ? 1024 : 0;
  unsigned bucket = (t->addr * 2654435761u) >> 26;
  Entry* e = NULL;
  for (int i=0; i<4; i++) {
    Entry* candidate = &cache[bucket][i];
    if (candidate->pixels && !memcmp(&candidate->tex,t,sizeof *t) &&
        !memcmp(candidate->palette,g_clut,palette_bytes) &&
        !memcmp(candidate->pixels,gptr(t->addr),bytes)) {
      e = candidate;
      break;
    }
  }
  int upload = !e;
  if (!e) e = &cache[bucket][next[bucket]++ % 4];
  if (!e->name) glGenTextures(1,&e->name);
  bind_image(e->name,filter);
  glTexParameteri(TEX2D,0x2802,(wrap & 1) ? 0x812f : 0x2901);
  glTexParameteri(TEX2D,0x2803,(wrap & 256) ? 0x812f : 0x2901);
  if (!upload) return;
  for (unsigned y=0; y<t->h; y++)
    for (unsigned x=0; x<t->w; x++)
      converted[y*t->w+x] = tex_texel(t,x,y);
  glTexImage2D(TEX2D,0,0x8058,t->w,t->h,0,RGBA,UBYTE,converted);
  free(e->pixels);
  e->pixels = malloc(bytes);
  if (e->pixels) {
    memcpy(e->pixels,gptr(t->addr),bytes);
    memcpy(e->palette,g_clut,palette_bytes);
    e->tex = *t;
  }
}

static void toggle(unsigned state, int enabled) {
  if (enabled) glEnable(state); else glDisable(state);
}

static int gpu_draw(GeState* s, const Surf* f, const Vtx* v, int type, int count) {
  unsigned bytes = texture_bytes(&g_tex);
  unsigned alpha_op = R(0xdb)&7;
  unsigned blend = (R(0x21)&1) ? R(0xdf) : 0;
  // Only draw directly when GL can reproduce the guest pipeline. Other
  // viewports, framebuffer feedback and unsupported state use the CPU.
  if (type < 3 || type > 5 || f->fmt!=3 || f->sx1 || f->sy1 || f->sx2!=479 || f->sy2!=271 ||
      f->fbstride<480 || f->depthstride<480 || !(R(0x50)&1) || !(R(0x1e)&1) ||
      GP(f->fb)<0x04000000 || GP(f->fb)+272*f->fbstride*4>0x04200000 ||
      GP(f->depth)<0x04000000 || GP(f->depth)+272*f->depthstride*2>0x04200000 ||
      (GP(f->depth)<GP(f->fb)+272*f->fbstride*4 && GP(f->fb)<GP(f->depth)+272*f->depthstride*2) ||
      !bytes || touches_target(f,g_tex.addr,bytes) ||
      (R(0xc9)!=0x10100 && R(0xc9)!=0x103) ||
      ((g_tex.fmt==4 || g_tex.fmt==5) && R(0xc5)!=0xff03) ||
      R(0xe8) || R(0xe9) || ((R(0x23)&1) && (R(0xde)&7)!=7) ||
      ((R(0x22)&1) && ((R(0xdb)>>16)!=255 || alpha_op<6)) ||
      ((R(0x21)&1) && blend!=0x32 &&
       !(blend==0xaa && R(0xe0)==0xffffff && !R(0xe1)) &&
       !(blend==0xa2 && R(0xe1)==0xffffff)) ||
      fbits(R(0x42))!=240 || fbits(R(0x43))!=-136 ||
      fbits(R(0x45))-(R(0x4c)&65535)/16.f!=240 || fbits(R(0x46))-(R(0x4d)&65535)/16.f!=136) return 0;
  if (!gpu.status) gpu.status = init_gpu() ? 1 : -1;
  if (gpu.status<0 || !pthread_equal(gpu.owner,pthread_self())) return 0;
  gpu_begin(f);
  bind_guest_texture(&g_tex, (R(0xc6)&256) ? LINEAR : NEAREST, R(0xc7), bytes);
  glUniform1i(gpu.replace,R(0xc9)==0x103);
  glUniform1i(gpu.alpha_ref,(R(0x22)&1) ? (int)((R(0xdb)>>8)&255) - (alpha_op==7) : -1);
  toggle(DEPTH_TEST,R(0x23)&1);
  glDepthRange((fbits(R(0x47))-fbits(R(0x44)))/65535.,(fbits(R(0x47))+fbits(R(0x44)))/65535.);
  glDepthMask(!(R(0xe7)&1));
  toggle(CULL_FACE,(R(0x1d)&1) && !getenv("RTV_NOCULL"));
  glFrontFace((R(0x9b)&1) ? 0x901 : 0x900);
  toggle(BLEND,blend==0x32 || blend==0xa2);
  glBlendFuncSeparate(0x0302,blend==0xa2 ? 1 : 0x0303,1,0);
  glVertexAttribPointer(0,4,FLOAT32,0,sizeof *v,&v->x);
  glVertexAttribPointer(1,2,FLOAT32,0,sizeof *v,&v->u);
  glVertexAttribPointer(2,4,FLOAT32,0,sizeof *v,&v->r);
  glDrawArrays(type+1,0,count);
  return 1;
}
#else
static void gpu_sync(void) {}
static void gpu_access(u32 addr, u32 bytes) {}
static int gpu_draw(GeState* s, const Surf* f, const Vtx* v, int type, int count) { return 0; }
#endif
void ge_finish_render(void) { gpu_sync(); }
