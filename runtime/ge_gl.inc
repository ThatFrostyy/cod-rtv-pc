// Optional desktop GL acceleration for textured, transformed triangles.
// Guest VRAM stays authoritative at display-list boundaries.
#if (defined(__linux__) || defined(_WIN64)) && !defined(RTV_FTRACE)
#include "ge_gl_api.inc"
#include "ge_vertex.inc"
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
typedef struct {
  int valid;
  unsigned fbo,stage_fbo,tex[4];
  Surf surface;
  // Mirror the native staging textures after sync. Guest writes can bypass
  // dirty tracking, but checking RAM needn't stall GL for two more reads.
  u32 color[272][480];
  u16 depth[272][480];
} GpuSurface;
static struct {
  int status, active, alpha_ref;
  pthread_t owner;
  GpuSurface surfaces[GPU_SURFACES];
  unsigned next_surface;
  int active_surface, scale;
  unsigned program, depth_program;
  int replace, depth_image;
  int fog_range, fog_color, stencil;
  int raw, scales, uv, settings, projection, world, view, texgen, bone, ambient, diffuse, emission, global_light, light;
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
  unsigned vs = compile_shader(0x8b31,vertex_shader);
  unsigned fs = compile_shader(0x8b30,
    "#version 330 compatibility\n"
    "in vec2 st;in vec4 color;in float fog;uniform sampler2D image;uniform int ref,replaceTex,stencil;uniform vec4 fogColor;"
    // Framebuffer alpha holds the guest stencil value, so the blend alpha goes out as a second source.
    "layout(location=0,index=0) out vec4 pixel;layout(location=0,index=1) out vec4 blend;"
    "void main(){vec4 t=texture(image,st);"
    "t=floor(t*255.0+0.5)/255.0;"
    "pixel=replaceTex!=0?t:clamp(t*color*vec4(2,2,2,1),0.0,1.0);"
    "if(int(pixel.a*255.0+0.5)<=ref)discard;"
    "if(fogColor.a!=0.0)pixel.rgb=mix(fogColor.rgb,pixel.rgb,clamp(fog,0.0,1.0));"
    "blend=vec4(pixel.a);pixel.a=float(stencil)/255.0;}");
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
  gpu.raw=glGetUniformLocation(program,"rawVertex");
  gpu.scales=glGetUniformLocation(program,"scale");
  gpu.uv=glGetUniformLocation(program,"uvTransform");
  gpu.settings=glGetUniformLocation(program,"settings");
  gpu.projection=glGetUniformLocation(program,"projection");
  gpu.world=glGetUniformLocation(program,"world");
  gpu.view=glGetUniformLocation(program,"view");
  gpu.texgen=glGetUniformLocation(program,"texgen");
  gpu.bone=glGetUniformLocation(program,"bone[0]");
  gpu.ambient=glGetUniformLocation(program,"ambient");
  gpu.diffuse=glGetUniformLocation(program,"diffuse");
  gpu.emission=glGetUniformLocation(program,"emission");
  gpu.global_light=glGetUniformLocation(program,"globalLight");
  gpu.light=glGetUniformLocation(program,"light[0]");
  gpu.fog_range=glGetUniformLocation(program,"fogRange");
  gpu.fog_color=glGetUniformLocation(program,"fogColor");
  gpu.stencil=glGetUniformLocation(program,"stencil");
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
  for (unsigned i=1;i<6;i++) glDisableVertexAttribArray(i);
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

static void snapshot_stage(GpuSurface* t) {
  const Surf* f=&t->surface;
  for (int y=0;y<272;y++) {
    memcpy(t->color[y],gptr(f->fb+y*f->fbstride*4),sizeof t->color[y]);
    memcpy(t->depth[y],gptr(f->depth+y*f->depthstride*2),sizeof t->depth[y]);
  }
}

static void gpu_sync(void) {
  if (!gpu.active) return;
  u64 started=profiling ? now_us() : 0;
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
  if (gpu.scale>1) snapshot_stage(t);
  gpu.active = 0;
  if (profiling) { perf.sync++; perf.sync_us+=now_us()-started; }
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
    else gpu_copy_depth(t,t->tex[3],t->fbo,w,h);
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
  // One upload and one blit for transfers covering the complete surface.
  upload_dirty(t,f,dirty,full || !memchr(dirty,0,sizeof dirty));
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
    if (t->stride & 3) return 0;
    return t->stride * ((t->h + 3) & ~3u) / (t->fmt == 8 ? 2 : 1);
  }
  unsigned row;
  switch (t->fmt) {
    case 1: row = t->stride * 2; break;
    case 3: row = t->stride * 4; break;
    case 4: row = t->stride / 2; break;
    case 5: row = t->stride; break;
    default: return 0;
  }
  if (t->swz && (row & 15)) return 0;
  return row * (t->swz ? (t->h + 7) & ~7u : t->h);
}

// Collect the mip chain below the base level. GL needs exact halving, so stop at the first level that breaks it.
static int mip_chain(GeState* s, const Surf* f, Tex* level, unsigned* bytes) {
  int count = 1, last = (R(0xc6) & 4) ? (R(0xc2) >> 16) & 7 : 0;
  for (; count <= last; count++) {
    Tex* m = &level[count];
    *m = level[0];
    m->addr = vram_fix(((R(0xa8+count) & 0xff0000u) << 8) | (R(0xa0+count) & 0xffffffu));
    m->stride = R(0xa8+count) & 0x7ff;
    m->w = 1u << (R(0xb8+count) & 15);
    m->h = 1u << ((R(0xb8+count) >> 8) & 15);
    unsigned w = level[0].w >> count, h = level[0].h >> count;
    if ((!w && !h) || m->w != (w ? w : 1) || m->h != (h ? h : 1)) break;
    bytes[count] = texture_bytes(m);
    if (!bytes[count] || !guest_mapped(m->addr,bytes[count]) || touches_target(f,m->addr,bytes[count])) break;
  }
  return count;
}

// Keep a copy of the encoded texture and palette. PSP memory addresses
// get reused, so address equality alone isn't sufficient for cache hits.
static void bind_guest_texture(GeState* s, const Surf* f, const Tex* t, unsigned base_bytes) {
  typedef struct {
    Tex level[8];
    int levels;
    u32 palette[256];
    u8 *pixels;
    unsigned name, checked;
    u32 sampler[3];
  } Entry;
  static Entry cache[128][4];
  static unsigned next[128];
  static u32 converted[512*512];
  Tex level[8] = {*t};
  unsigned bytes[8] = {base_bytes}, total = 0;
  int levels = mip_chain(s,f,level,bytes), in_vram = 0;
  for (int i=0; i<levels; i++) { total += bytes[i]; in_vram |= GP(level[i].addr) < 0x08000000u; }
  unsigned palette_bytes = t->fmt == 4 ? 64 : t->fmt == 5 ? 1024 : 0;
  unsigned bucket = (t->addr * 2654435761u) >> 25;
  Entry* e = NULL;
  for (int i=0; i<4 && !e; i++) {
    Entry* candidate = &cache[bucket][i];
    if (!candidate->pixels || candidate->levels!=levels || memcmp(candidate->level,level,levels*sizeof *level) ||
        memcmp(candidate->palette,g_clut,palette_bytes)) continue;
    // The guest is stopped while a list runs, so main memory only needs one check per list.
    if (candidate->checked != texture_epoch || in_vram) {
      const u8* copy = candidate->pixels;
      int l = 0;
      for (; l<levels && !memcmp(copy,gptr(level[l].addr),bytes[l]); l++) copy += bytes[l];
      if (l<levels) continue;
      candidate->checked = texture_epoch;
    }
    e = candidate;
  }
  int upload = !e;
  if (!e) e = &cache[bucket][next[bucket]++ % 4];
  if (!e->name) glGenTextures(1,&e->name);
  glBindTexture(TEX2D,e->name);
  u32 sampler[3] = {R(0xc6)&0x107,R(0xc7)&0x101,R(0xc8)&0xff0003};
  if (upload || memcmp(sampler,e->sampler,sizeof sampler)) {
    memcpy(e->sampler,sampler,sizeof sampler);
    unsigned min = sampler[0]&7;
    glTexParameteri(TEX2D,MIN_FILTER,levels>1 ? 0x2700+(min&3) : NEAREST+(min&1));
    glTexParameteri(TEX2D,MAG_FILTER,(sampler[0]&256) ? LINEAR : NEAREST);
    glTexParameteri(TEX2D,0x2802,(sampler[1]&1) ? 0x812f : 0x2901);
    glTexParameteri(TEX2D,0x2803,(sampler[1]&256) ? 0x812f : 0x2901);
    // TEXLEVEL holds a signed 4.4 offset: a bias in automatic mode, the level itself in constant mode.
    float offset = (s8)(sampler[2]>>16)/16.f;
    int constant = (sampler[2]&3)==1;
    glTexParameteri(TEX2D,0x813d,levels-1);
    glTexParameterf(TEX2D,0x813a,constant ? offset : -1000.f);
    glTexParameterf(TEX2D,0x813b,constant ? offset : 1000.f);
    glTexParameterf(TEX2D,0x8501,constant ? 0.f : offset);
  }
  if (!upload) return;
  for (int l=0; l<levels; l++) {
    const Tex* m = &level[l];
    for (unsigned y=0; y<m->h; y++)
      for (unsigned x=0; x<m->w; x++)
        converted[y*m->w+x] = tex_texel(m,x,y);
    glTexImage2D(TEX2D,l,0x8058,m->w,m->h,0,RGBA,UBYTE,converted);
  }
  free(e->pixels);
  u8* copy = e->pixels = malloc(total);
  if (!copy) return;
  for (int l=0; l<levels; copy+=bytes[l++]) memcpy(copy,gptr(level[l].addr),bytes[l]);
  memcpy(e->palette,g_clut,palette_bytes);
  memcpy(e->level,level,sizeof level);
  e->levels = levels;
  e->checked = texture_epoch;
}

static void toggle(unsigned state, int enabled) {
  if (enabled) glEnable(state); else glDisable(state);
}

static int gpu_target(const Surf* f) {
  u32 color=GP(f->fb),depth=GP(f->depth);
  u32 color_end=color+272*f->fbstride*4,depth_end=depth+272*f->depthstride*2;
  return f->fmt==3 && !f->sx1 && !f->sy1 && f->sx2==479 && f->sy2==271 &&
         f->fbstride>=480 && f->depthstride>=480 &&
         color>=0x04000000 && color_end<=0x04200000 &&
         depth>=0x04000000 && depth_end<=0x04200000 &&
         (depth>=color_end || color>=depth_end);
}

static int gpu_start(const Surf* f) {
  if (!gpu.status) gpu.status = init_gpu() ? 1 : -1;
  if (gpu.status<0 || !pthread_equal(gpu.owner,pthread_self())) return 0;
  if (!gpu_ensure_scale()) return 0;
  int surface=gpu_select_surface(f);
  gpu_begin(f,surface);
  return 1;
}

// The game clears depth in adjacent vertical strips between the world and
// weapon passes. Keep color at full resolution throughout both passes.
static int gpu_clear_depth(const Surf* f,const Vtx* v,unsigned count) {
  if (!gpu_target(f) || (count&1) || !count) return 0;
  float z=v[1].z;
  int right=0;
  for (unsigned i=0;i<count;i+=2) {
    const Vtx *a=v+i,*b=a+1;
    if (b->z!=z || !(a->y<=0.5f && b->y>271.5f) ||
        !(a->x<=right+0.5f && b->x>right+0.5f && b->x<=1024.f)) return 0;
    right=(int)ceilf(b->x-0.5f);
  }
  if (right<480 || !isfinite(z) || !gpu_start(f)) return 0;
  glDepthMask(1);
  glClearDepth(floorf(z+0.5f)/65535.0);
  glClear(DEPTH_BITS);
  return 1;
}

// Bind the guest's interleaved vertex stream directly. OpenGL compatibility
// client arrays are consumed by the draw call, before guest memory can change.
static void vertex_array(unsigned slot,int count,unsigned type,int normalize,
                         const VType* vt,int offset) {
  if (count) {
    glEnableVertexAttribArray(slot);
    glVertexAttribPointer(slot,count,type,normalize,vt->size,gptr(g_vaddr+offset));
  } else {
    glDisableVertexAttribArray(slot);
    glVertexAttrib4f(slot,0,0,0,1);
  }
}

static int vertex_stream_valid(const VType* vt,unsigned count) {
  if (vt->idx==3 || vt->morph!=1 || (vt->col && vt->col<4)) return 0;
  unsigned vertices=count;
  if (vt->idx) {
    unsigned bytes=count*tsize(vt->idx);
    if (!guest_mapped(g_iaddr,bytes)) return 0;
    gpu_access(g_iaddr,bytes);
    unsigned last=0;
    for (unsigned i=0;i<count;i++) {
      unsigned index=vt->idx==1 ? LD8(g_iaddr+i) : LD16(g_iaddr+2*i);
      if (index>last) last=index;
    }
    vertices=last+1;
  }
  unsigned bytes=vertices*vt->size;
  if (!guest_mapped(g_vaddr,bytes)) return 0;
  gpu_access(g_vaddr,bytes);
  return 1;
}

static void set_lighting(GeState* s,const VType* vt) {
  float global[4];
  rgb24(R(0x5c),global);
  global[3]=(R(0x5d)&255)/255.f;
  glUniform4fv(gpu.global_light,1,global);
  if (!(R(0x17)&1)) return;

  float ambient[4],diffuse[4],emission[4]={0};
  rgb24(R(0x55),ambient);
  rgb24(R(0x56),diffuse);
  rgb24(R(0x54),emission);
  // Negative alpha selects the per-vertex material color.
  ambient[3]=vt->col && (R(0x53)&1) ? -1.f : (R(0x58)&255)/255.f;
  diffuse[3]=vt->col && (R(0x53)&2) ? -1.f : 0.f;
  glUniform4fv(gpu.ambient,1,ambient);
  glUniform4fv(gpu.diffuse,1,diffuse);
  glUniform4fv(gpu.emission,1,emission);
  float lights[20][4]={{0}};
  for (int l=0;l<4;l++) {
    float (*data)[4]=lights+5*l;
    if (!(R(0x18+l)&1)) { data[0][3]=-1.f; continue; }
    unsigned kind=(R(0x5f+l)>>8)&3;
    data[0][3]=(float)kind;
    for (int k=0;k<3;k++) {
      data[0][k]=fbits(R(0x63+3*l+k));
      if (kind) data[3][k]=fbits(R(0x7b+3*l+k));
      if (kind==2) data[4][k]=fbits(R(0x6f+3*l+k));
    }
    rgb24(R(0x8f+3*l),data[1]);
    rgb24(R(0x90+3*l),data[2]);
    data[3][3]=fbits(R(0x8b+l));
    data[4][3]=fbits(R(0x87+l));
  }
  glUniform4fv(gpu.light,20,lights[0]);
}

static void draw_stream(GeState* s,const VType* vt,int type,int count) {
  static const unsigned signed_type[]={0,0x1400,0x1402,FLOAT32};
  static const unsigned unsigned_type[]={0,UBYTE,GL_U16,FLOAT32};
  static const float factor[]={1,1.f/128,1.f/32768,1};
  static const float normal_factor[]={1,1.f/127,1.f/32767,1};
  float scales[]={factor[vt->pos],factor[vt->tc],normal_factor[vt->nrm],factor[vt->wgt]};
  float settings[]={vt->nweights,R(0x17)&1,R(0xc0)&3,(R(0xc0)>>8)&3};
  float uv[]={fbits(R(0x48)),fbits(R(0x49)),fbits(R(0x4a)),fbits(R(0x4b))};
  glUniform1i(gpu.raw,1+vt->col);
  glUniform4fv(gpu.scales,1,scales);
  glUniform4fv(gpu.settings,1,settings);
  glUniform4fv(gpu.uv,1,uv);
  glUniformMatrix4fv(gpu.projection,1,0,g_proj);
  glUniformMatrix4x3fv(gpu.world,1,0,g_world);
  glUniformMatrix4x3fv(gpu.view,1,0,g_view);
  if ((R(0xc0)&3)==1) glUniformMatrix4x3fv(gpu.texgen,1,0,g_tgen);
  if (vt->nweights) glUniformMatrix4x3fv(gpu.bone,vt->nweights,0,g_bone[0]);
  set_lighting(s,vt);

  vertex_array(0,3,signed_type[vt->pos],0,vt,vt->off_pos);
  vertex_array(1,vt->tc ? 2 : 0,unsigned_type[vt->tc],0,vt,vt->off_tc);
  if (vt->col==7) vertex_array(2,4,UBYTE,1,vt,vt->off_col);
  else vertex_array(2,vt->col ? 1 : 0,GL_U16,0,vt,vt->off_col);
  vertex_array(3,vt->nrm ? 3 : 0,signed_type[vt->nrm],0,vt,vt->off_n);
  int n=vt->nweights;
  vertex_array(4,n>4 ? 4 : n,unsigned_type[vt->wgt],0,vt,vt->off_w);
  vertex_array(5,n>4 ? n-4 : 0,unsigned_type[vt->wgt],0,vt,vt->off_w+4*tsize(vt->wgt));
  if (vt->idx) glDrawElements(type+1,count,unsigned_type[vt->idx],gptr(g_iaddr));
  else glDrawArrays(type+1,0,count);
}

static int gpu_draw(GeState* s, const Surf* f, const Vtx* v, const VType* vt, int type, int count) {
  unsigned bytes = texture_bytes(&g_tex);
  unsigned alpha_op = R(0xdb)&7;
  // A set PSP mask bit preserves destination data. OpenGL can mask whole
  // channels, including the alpha-only pass used during firefights.
  // Alpha is the stencil buffer: it stays untouched unless a stencil operation sets it.
  int stencil_pass = (R(0x24)&1) ? (R(0xdd)>>16)&7 : 0;
  if ((R(0x24)&1) && ((R(0xdc)&7)!=1 || ((R(0xdd)>>8)&7) || stencil_pass>2)) return 0;
  u32 mask=(R(0xe8)&0xffffff) | (stencil_pass ? (R(0xe9)&255)<<24 : 0xff000000u);
  if (mask) for (unsigned i=0;i<32;i+=8) {
    unsigned channel=(mask>>i)&255;
    if (channel && channel!=255) return 0;
  }
  unsigned blend = (R(0x21)&1) ? R(0xdf) : 0;
  // Only draw directly when GL can reproduce the guest pipeline. Other
  // viewports, framebuffer feedback and unsupported state use the CPU.
  if (type < 3 || type > 5 || !gpu_target(f) || !(R(0x50)&1) || !(R(0x1e)&1) ||
      !bytes || touches_target(f,g_tex.addr,bytes) ||
      (R(0xc9)!=0x10100 && R(0xc9)!=0x103) ||
      ((g_tex.fmt==4 || g_tex.fmt==5) && R(0xc5)!=0xff03) ||
      ((R(0x23)&1) && (R(0xde)&7)!=7) ||
      ((R(0x22)&1) && alpha_op!=1 && ((R(0xdb)>>16)!=255 || alpha_op<6)) ||
      ((R(0x21)&1) && blend!=0x32 &&
       !(blend==0xaa && R(0xe0)==0xffffff && !R(0xe1)) &&
       !(blend==0xa2 && R(0xe1)==0xffffff) &&
       !(blend==0x2a0 && R(0xe1)==0xffffff)) ||
      fbits(R(0x42))!=240 || fbits(R(0x43))!=-136 ||
      fbits(R(0x45))-(R(0x4c)&65535)/16.f!=240 || fbits(R(0x46))-(R(0x4d)&65535)/16.f!=136) return 0;
  if (vt && !vertex_stream_valid(vt,count)) return 0;
  if (!gpu_start(f)) return 0;
  bind_guest_texture(s,f,&g_tex,bytes);
  float fog_color[4], fog_range[4] = {fbits(R(0xcd)),fbits(R(0xce))};
  rgb24(R(0xcf),fog_color);
  fog_color[3] = R(0x1f)&1;
  glUniform4fv(gpu.fog_color,1,fog_color);
  glUniform4fv(gpu.fog_range,1,fog_range);
  glUniform1i(gpu.replace,R(0xc9)==0x103);
  glUniform1i(gpu.alpha_ref,(R(0x22)&1) && alpha_op!=1 ? (int)((R(0xdb)>>8)&255) - (alpha_op==7) : -1);
  glUniform1i(gpu.stencil,stencil_pass==2 ? (R(0xdc)>>8)&255 : 0);
  toggle(DEPTH_TEST,R(0x23)&1);
  glDepthRange((fbits(R(0x47))-fbits(R(0x44)))/65535.,(fbits(R(0x47))+fbits(R(0x44)))/65535.);
  glDepthMask(!(R(0xe7)&1));
  toggle(CULL_FACE,(R(0x1d)&1) && !debug_env.nocull);
  glFrontFace((R(0x9b)&1) ? 0x901 : 0x900);
  toggle(BLEND,blend==0x32 || blend==0xa2 || blend==0x2a0);
  // Projected shadows: dst - src * dst = dst * (1 - src).
  if (blend==0x2a0) glBlendFuncSeparate(0,0x0301,1,0);
  else glBlendFuncSeparate(0x8589,blend==0xa2 ? 1 : 0x88fb,1,0);   // (one minus) second source alpha
  if (mask) glColorMask(!(mask&0xff),!(mask&0xff00),!(mask&0xff0000),!(mask>>24));
  if (vt) {
    draw_stream(s,vt,type,count);
  } else {
    glUniform1i(gpu.raw,0);
    glEnableVertexAttribArray(1);
    glEnableVertexAttribArray(2);
    glEnableVertexAttribArray(3);
    for (unsigned i=4;i<6;i++) glDisableVertexAttribArray(i);
    glVertexAttribPointer(3,1,FLOAT32,0,sizeof *v,&v->fog);
    glVertexAttribPointer(0,4,FLOAT32,0,sizeof *v,&v->x);
    glVertexAttribPointer(1,2,FLOAT32,0,sizeof *v,&v->u);
    glVertexAttribPointer(2,4,FLOAT32,0,sizeof *v,&v->r);
    glDrawArrays(type+1,0,count);
  }
  if (mask) glColorMask(1,1,1,1);
  return 1;
}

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

  u64 started=profiling ? now_us() : 0;
  // Reconcile software-rendered text/effects and direct guest writes with the
  // retained high-resolution surface before presenting it.
  u8 dirty[DIRTY_COUNT]; ge_take_dirty_tiles(f->fb,f->depth,dirty);
  int changed=0;
  for (int y=0;y<272;y++) {
    const u8* color=gptr(f->fb+y*f->fbstride*4);
    const u8* depth=gptr(f->depth+y*f->depthstride*2);
    for (int x=0;x<480;x+=DIRTY_TILE) {
      u8* tile=&dirty[(y/DIRTY_TILE)*DIRTY_COLS+x/DIRTY_TILE];
      if (*tile || memcmp(&t->color[y][x],color+x*4,DIRTY_TILE*4) ||
                   memcmp(&t->depth[y][x],depth+x*2,DIRTY_TILE*2)) {
        *tile=1;
        changed=1;
      }
    }
  }
  if (changed) {
    upload_dirty(t,f,dirty,0);
    snapshot_stage(t);
  }
  glBindFramebuffer(READ_FBO,t->fbo);
#ifdef _WIN64
  extern int plat_copy_gpu_frame(int,int);
  if (!plat_copy_gpu_frame(out_w,out_h))
#endif
  {
    glPixelStorei(PACK_ROW,out_w);
    glReadPixels(0,0,out_w,out_h,RGBA,UBYTE,rgba);
    glPixelStorei(PACK_ROW,0);
  }
  if (profiling) perf.present_us+=now_us()-started;
  *width=out_w; *height=out_h;
  return 1;
}
#else
static int gpu_clear_depth(const Surf* f,const Vtx* v,unsigned count) { return 0; }
static void gpu_sync(void) {}
static void gpu_access(u32 addr, u32 bytes) {}
static int gpu_draw(GeState* s, const Surf* f, const Vtx* v, const VType* vt, int type, int count) { return 0; }
int ge_copy_highres_frame(u8* rgba,size_t capacity,int* width,int* height) { return 0; }
#endif
void ge_finish_render(void) { gpu_sync(); }
