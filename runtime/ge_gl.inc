// Optional desktop GL acceleration for textured, transformed triangles.
// CPU vertex processing and guest VRAM are shared with the software path.
#if (defined(__linux__) || defined(_WIN64)) && !defined(RTV_FTRACE)
#include "ge_gl_api.inc"
extern u32 g_disp_fb;
enum {
  TEX2D=0x0de1, FBO=0x8d40, RGBA=0x1908, DEPTH=0x1902, UBYTE=0x1401,
  GL_U16=0x1403, FLOAT32=0x1406, MIN_FILTER=0x2801, MAG_FILTER=0x2800,
  NEAREST=0x2600, LINEAR=0x2601, COLOR_ATTACHMENT=0x8ce0, DEPTH_ATTACHMENT=0x8d00,
  READ_FBO=0x8ca8, DRAW_FBO=0x8ca9, COLOR_BITS=0x4000, DEPTH_BITS=0x0100,
  DEPTH_TEST=0xb71, CULL_FACE=0xb44, BLEND=0xbe2, GL_ALWAYS=0x0207,
  PACK_ROW=0xd02, UNPACK_ROW=0xcf2
};
#define GPU_SURFACES 2
typedef struct { int valid; unsigned fbo,stage_fbo,tex[4]; Surf surface; } GpuSurface;
static struct {
  int status, active, alpha_ref;
  pthread_t owner;
  GpuSurface surfaces[GPU_SURFACES];
  unsigned next_surface;
  int active_surface, scale;
  unsigned program, depth_program;
  int replace, depth_image;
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

static int allocate_surface(GpuSurface* t,int scale,int create) {
  int width=480*scale,height=272*scale;
  if (create) {
    glGenFramebuffers(1,&t->fbo); glGenFramebuffers(1,&t->stage_fbo);
    glGenTextures(4,t->tex);
  }
  glBindFramebuffer(FBO,t->stage_fbo);
  bind_image(t->tex[2],NEAREST);
  glTexImage2D(TEX2D,0,0x8058,480,272,0,RGBA,UBYTE,NULL);
  glFramebufferTexture2D(FBO,COLOR_ATTACHMENT,TEX2D,t->tex[2],0);
  bind_image(t->tex[3],NEAREST);
  glTexImage2D(TEX2D,0,0x81a5,480,272,0,DEPTH,GL_U16,NULL);
  glFramebufferTexture2D(FBO,DEPTH_ATTACHMENT,TEX2D,t->tex[3],0);
  if (glCheckFramebufferStatus(FBO)!=0x8cd5) return 0;
  glBindFramebuffer(FBO,t->fbo);
  bind_image(t->tex[0],NEAREST);
  glTexImage2D(TEX2D,0,0x8058,width,height,0,RGBA,UBYTE,NULL);
  glFramebufferTexture2D(FBO,COLOR_ATTACHMENT,TEX2D,t->tex[0],0);
  bind_image(t->tex[1],NEAREST);
  glTexImage2D(TEX2D,0,0x81a5,width,height,0,DEPTH,GL_U16,NULL);
  glFramebufferTexture2D(FBO,DEPTH_ATTACHMENT,TEX2D,t->tex[1],0);
  return glCheckFramebufferStatus(FBO)==0x8cd5;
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
  unsigned dvs = compile_shader(0x8b31,
    "#version 330 compatibility\n"
    "layout(location=0) in vec2 p;out vec2 uv;"
    "void main(){uv=p*0.5+0.5;gl_Position=vec4(p,0.0,1.0);}");
  unsigned dfs = compile_shader(0x8b30,
    "#version 330 compatibility\n"
    "in vec2 uv;uniform sampler2D depthImage;"
    "void main(){gl_FragDepth=texture(depthImage,uv).r;}");
  if (!dvs || !dfs) return 0;
  gpu.depth_program=glCreateProgram();
  glAttachShader(gpu.depth_program,dvs); glAttachShader(gpu.depth_program,dfs); glLinkProgram(gpu.depth_program);
  ok=0; glGetProgramiv(gpu.depth_program,0x8b82,&ok);
  if (!ok) return 0;
  gpu.program=program;
  glUseProgram(program);
  gpu.replace = glGetUniformLocation(program,"replaceTex");
  gpu.alpha_ref = glGetUniformLocation(program,"ref");
  gpu.depth_image=glGetUniformLocation(gpu.depth_program,"depthImage");
  gpu.scale=ge_get_render_scale(); gpu.active_surface=-1;
  for (int i=0;i<GPU_SURFACES;i++) if (!allocate_surface(&gpu.surfaces[i],gpu.scale,1)) return 0;
  glBindFramebuffer(FBO,gpu.surfaces[0].fbo);
  glViewport(0,0,480*gpu.scale,272*gpu.scale);
  glDepthFunc(0x0206); // GEQUAL
  glDisable(0xbd0); // dither
  for (unsigned i=0;i<3;i++) glEnableVertexAttribArray(i);
  if (glGetError()) return 0;
  gpu.owner = pthread_self();
  rtv_log("GE accelerated triangles: %s (internal scale %dx)\n",renderer,gpu.scale);
  return 1;
}

static void gpu_sync(void);
static void gpu_copy_depth(GpuSurface* t,unsigned source,unsigned target,int width,int height) {
  static const float quad[8]={-1.f,-1.f,1.f,-1.f,-1.f,1.f,1.f,1.f};
  glBindFramebuffer(FBO,target);
  glViewport(0,0,width,height);
  glEnable(DEPTH_TEST); glDepthFunc(GL_ALWAYS); glDisable(CULL_FACE); glDisable(BLEND);
  glDepthMask(1); glDepthRange(0.0,1.0); glColorMask(0,0,0,0);
  bind_image(source,NEAREST);
  glUseProgram(gpu.depth_program); glUniform1i(gpu.depth_image,0);
  glVertexAttribPointer(0,2,FLOAT32,0,0,quad);
  glDrawArrays(5,0,4); // triangle strip
  glColorMask(1,1,1,1);
  glDepthFunc(0x0206); // GEQUAL, the GE's normal depth test
  glUseProgram(gpu.program);
  (void)t;
}

static int gpu_resize(int scale) {
  if (gpu.active) gpu_sync();
  for (int i=0;i<GPU_SURFACES;i++) {
    if (!allocate_surface(&gpu.surfaces[i],scale,0)) return 0;
    gpu.surfaces[i].valid=0;
  }
  gpu.scale=scale;
  return 1;
}

static int gpu_ensure_scale(void) {
  int scale=ge_get_render_scale();
  if (scale<1) scale=1; if (scale>4) scale=4;
  if (!gpu.scale) return 1;
  if (scale==gpu.scale) return 1;
  if (gpu_resize(scale)) { rtv_log("GE internal render resolution: %dx%d\n",480*scale,272*scale); return 1; }
  rtv_log("GE could not allocate %dx%d render target; falling back to native resolution\n",480*scale,272*scale);
  if (gpu_resize(1)) { ge_set_render_scale(1); return 1; }
  gpu.status=-1; return 0;
}

static void gpu_sync(void) {
  if (!gpu.active) return;
  GpuSurface* t=&gpu.surfaces[gpu.active_surface]; const Surf* f=&t->surface;
  int width=480*gpu.scale,height=272*gpu.scale;
  glBindFramebuffer(READ_FBO,t->fbo); glBindFramebuffer(DRAW_FBO,t->stage_fbo);
  glBlitFramebuffer(0,0,width,height,0,0,480,272,COLOR_BITS,LINEAR);
  if (gpu.scale==1) glBlitFramebuffer(0,0,width,height,0,0,480,272,DEPTH_BITS,NEAREST);
  else gpu_copy_depth(t,t->tex[1],t->stage_fbo,480,272);
  glBindFramebuffer(READ_FBO,t->stage_fbo);
  glPixelStorei(PACK_ROW,f->fbstride);
  glReadPixels(0,0,480,272,RGBA,UBYTE,gptr(f->fb));
  glPixelStorei(PACK_ROW,f->depthstride);
  glReadPixels(0,0,480,272,DEPTH,GL_U16,gptr(f->depth));
  glPixelStorei(PACK_ROW,0);
  gpu.active = 0;
}

static void upload_dirty(GpuSurface* t,const Surf* f,const u8* dirty,int all) {
  if (all) {
    glPixelStorei(UNPACK_ROW,f->fbstride); glBindTexture(TEX2D,t->tex[2]);
    glTexSubImage2D(TEX2D,0,0,0,480,272,RGBA,UBYTE,gptr(f->fb));
    glPixelStorei(UNPACK_ROW,f->depthstride); glBindTexture(TEX2D,t->tex[3]);
    glTexSubImage2D(TEX2D,0,0,0,480,272,DEPTH,GL_U16,gptr(f->depth));
    glBindFramebuffer(READ_FBO,t->stage_fbo); glBindFramebuffer(DRAW_FBO,t->fbo);
    int w=480*gpu.scale,h=272*gpu.scale;
    glBlitFramebuffer(0,0,480,272,0,0,w,h,COLOR_BITS,LINEAR);
    if (gpu.scale==1) glBlitFramebuffer(0,0,480,272,0,0,w,h,DEPTH_BITS,NEAREST);
    glPixelStorei(UNPACK_ROW,0);
    return;
  }
  int any=0;
  for (int ty=0;ty<DIRTY_ROWS;ty++) for (int tx=0;tx<DIRTY_COLS;) {
    if (!dirty[ty*DIRTY_COLS+tx]) { tx++; continue; }
    int start=tx; while (tx<DIRTY_COLS && dirty[ty*DIRTY_COLS+tx]) tx++;
    int x0=start*DIRTY_TILE,x1=tx*DIRTY_TILE,y0=ty*DIRTY_TILE,y1=(ty+1)*DIRTY_TILE;
    if (x1>480) x1=480; if (y1>272) y1=272;
    int rw=x1-x0,rh=y1-y0; any=1;
    glPixelStorei(UNPACK_ROW,f->fbstride); glBindTexture(TEX2D,t->tex[2]);
    glTexSubImage2D(TEX2D,0,x0,y0,rw,rh,RGBA,UBYTE,gptr(f->fb+((u32)y0*f->fbstride+(u32)x0)*4));
    glPixelStorei(UNPACK_ROW,f->depthstride); glBindTexture(TEX2D,t->tex[3]);
    glTexSubImage2D(TEX2D,0,x0,y0,rw,rh,DEPTH,GL_U16,gptr(f->depth+((u32)y0*f->depthstride+(u32)x0)*2));
    glBindFramebuffer(READ_FBO,t->stage_fbo); glBindFramebuffer(DRAW_FBO,t->fbo);
    int s=gpu.scale;
    glBlitFramebuffer(x0,y0,x1,y1,x0*s,y0*s,x1*s,y1*s,COLOR_BITS,LINEAR);
    if (s==1) glBlitFramebuffer(x0,y0,x1,y1,x0,y0,x1,y1,DEPTH_BITS,NEAREST);
  }
  if (any && gpu.scale>1) gpu_copy_depth(t,t->tex[3],t->fbo,480*gpu.scale,272*gpu.scale);
  if (any) glPixelStorei(UNPACK_ROW,0);
}

static int gpu_select_surface(const Surf* f) {
  for (int i=0;i<GPU_SURFACES;i++) {
    GpuSurface* t=&gpu.surfaces[i];
    if (t->valid && t->surface.fb==f->fb && t->surface.depth==f->depth &&
        t->surface.fbstride==f->fbstride && t->surface.depthstride==f->depthstride) return i;
  }
  if (gpu.active) gpu_sync();
  int i=(int)(gpu.next_surface++%GPU_SURFACES); GpuSurface* t=&gpu.surfaces[i];
  t->valid=0; t->surface=*f; return i;
}

static void gpu_begin(const Surf* f,int surface) {
  if (gpu.active && gpu.active_surface!=surface) gpu_sync();
  if (gpu.active) return;
  GpuSurface* t=&gpu.surfaces[surface]; u8 dirty[DIRTY_COUNT];
  ge_take_dirty_tiles(f->fb,f->depth,dirty);
  int full=!t->valid || t->surface.fb!=f->fb || t->surface.depth!=f->depth ||
           t->surface.fbstride!=f->fbstride || t->surface.depthstride!=f->depthstride;
  if (full) { t->surface=*f; memset(dirty,1,sizeof dirty); }
  glBindFramebuffer(FBO,t->stage_fbo);
  upload_dirty(t,f,dirty,full);
  glBindFramebuffer(FBO,t->fbo); glViewport(0,0,480*gpu.scale,272*gpu.scale);
  t->valid=1; t->surface=*f; gpu.active_surface=surface; gpu.active=1;
}

// A transfer or guest read of a pending target must see the latest pixels.
static int touches_target(const Surf* f, u32 addr, u32 size) {
  u32 start = GP(addr), end = start + size;
  return (start < GP(f->fb) + 272 * f->fbstride * 4 && end > GP(f->fb)) ||
         (start < GP(f->depth) + 272 * f->depthstride * 2 && end > GP(f->depth));
}

static void gpu_access(u32 addr, u32 bytes) {
  if (gpu.active && touches_target(&gpu.surfaces[gpu.active_surface].surface, addr, bytes)) gpu_sync();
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
    int filter;
    unsigned wrap;
  } Entry;
  static Entry cache[128][4];
  static unsigned next[128];
  static u32 converted[512*512];
  unsigned palette_bytes = t->fmt == 4 ? 64 : t->fmt == 5 ? 1024 : 0;
  unsigned bucket = (t->addr * 2654435761u) >> 25;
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
  if (!upload && filter==e->filter && wrap==e->wrap) {
    glBindTexture(TEX2D,e->name);
    return;
  }
  e->filter=filter;
  e->wrap=wrap;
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
       !(blend==0xa2 && R(0xe1)==0xffffff) &&
       !(blend==0x2a0 && R(0xe1)==0xffffff)) ||
      fbits(R(0x42))!=240 || fbits(R(0x43))!=-136 ||
      fbits(R(0x45))-(R(0x4c)&65535)/16.f!=240 || fbits(R(0x46))-(R(0x4d)&65535)/16.f!=136) return 0;
  if (!gpu.status) gpu.status = init_gpu() ? 1 : -1;
  if (gpu.status<0 || !pthread_equal(gpu.owner,pthread_self())) return 0;
  if (!gpu_ensure_scale()) return 0;
  int surface=gpu_select_surface(f);
  gpu_begin(f,surface);
  bind_guest_texture(&g_tex, (R(0xc6)&256) ? LINEAR : NEAREST, R(0xc7), bytes);
  glUniform1i(gpu.replace,R(0xc9)==0x103);
  glUniform1i(gpu.alpha_ref,(R(0x22)&1) ? (int)((R(0xdb)>>8)&255) - (alpha_op==7) : -1);
  toggle(DEPTH_TEST,R(0x23)&1);
  glDepthRange((fbits(R(0x47))-fbits(R(0x44)))/65535.,(fbits(R(0x47))+fbits(R(0x44)))/65535.);
  glDepthMask(!(R(0xe7)&1));
  toggle(CULL_FACE,(R(0x1d)&1) && !getenv("RTV_NOCULL"));
  glFrontFace((R(0x9b)&1) ? 0x901 : 0x900);
  toggle(BLEND,blend==0x32 || blend==0xa2 || blend==0x2a0);
  // Projected shadows: dst - src * dst = dst * (1 - src).
  if (blend==0x2a0) glBlendFuncSeparate(0,0x0301,1,0);
  else glBlendFuncSeparate(0x0302,blend==0xa2 ? 1 : 0x0303,1,0);
  glVertexAttribPointer(0,4,FLOAT32,0,sizeof *v,&v->x);
  glVertexAttribPointer(1,2,FLOAT32,0,sizeof *v,&v->u);
  glVertexAttribPointer(2,4,FLOAT32,0,sizeof *v,&v->r);
  glDrawArrays(type+1,0,count);
  return 1;
}

static u8 highres_compare_color[480*272*4];
static u16 highres_compare_depth[480*272];
int ge_copy_highres_frame(u8* rgba,size_t capacity,int* width,int* height) {
  if (gpu.status!=1 || gpu.scale<=1 || !pthread_equal(gpu.owner,pthread_self())) return 0;
  if (gpu.active) gpu_sync();
  int surface=-1;
  for (int i=0;i<GPU_SURFACES;i++) {
    GpuSurface* t=&gpu.surfaces[i];
    if (t->valid && GP(t->surface.fb)==GP(g_disp_fb) && t->surface.fmt==3) { surface=i; break; }
  }
  if (surface<0 || !g_disp_fb) return 0;
  GpuSurface* t=&gpu.surfaces[surface]; Surf* f=&t->surface;
  int out_w=480*gpu.scale,out_h=272*gpu.scale;
  size_t bytes=(size_t)out_w*out_h*4;
  if (bytes>capacity) return 0;

  // Reconcile software-rendered text/effects and direct guest writes with the
  // retained high-resolution surface before presenting it.
  u8 dirty[DIRTY_COUNT]; ge_take_dirty_tiles(f->fb,f->depth,dirty);
  glBindFramebuffer(READ_FBO,t->stage_fbo);
  glPixelStorei(PACK_ROW,480);
  glReadPixels(0,0,480,272,RGBA,UBYTE,highres_compare_color);
  glReadPixels(0,0,480,272,DEPTH,GL_U16,highres_compare_depth);
  glPixelStorei(PACK_ROW,0);
  for (int y=0;y<272;y++) for (int x=0;x<480;x++) {
    u32 c=f->fb+((u32)y*f->fbstride+(u32)x)*4;
    u32 z=f->depth+((u32)y*f->depthstride+(u32)x)*2;
    if (memcmp(highres_compare_color+((y*480+x)*4),gptr(c),4) || highres_compare_depth[y*480+x]!=LD16(z))
      dirty[(y/DIRTY_TILE)*DIRTY_COLS+x/DIRTY_TILE]=1;
  }
  upload_dirty(t,f,dirty,0);
  glBindFramebuffer(READ_FBO,t->fbo);
  glPixelStorei(PACK_ROW,out_w);
  glReadPixels(0,0,out_w,out_h,RGBA,UBYTE,rgba);
  glPixelStorei(PACK_ROW,0);
  *width=out_w; *height=out_h;
  return 1;
}
#else
static void gpu_sync(void) {}
static void gpu_access(u32 addr, u32 bytes) {}
static int gpu_draw(GeState* s, const Surf* f, const Vtx* v, int type, int count) { return 0; }
int ge_copy_highres_frame(u8* rgba,size_t capacity,int* width,int* height) { return 0; }
#endif
void ge_finish_render(void) { gpu_sync(); }
