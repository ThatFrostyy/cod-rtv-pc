// Linux EGL regression checks. Compare direct vertex fetch with decode_vertex
// using the same GL rasterizer, texture, and guest vertex layouts.
// gcc -O2 -Iruntime tools/ge_selftest.c runtime/mem.c runtime/platform_null.c runtime/input_script.c -pthread -ldl -lm -o /tmp/rtv-ge-test
#include <assert.h>
#include "ge_soft.c"

u32 g_disp_fb=0x04000000, g_disp_fbw=512, g_disp_fbfmt=3;
static const Surf target={0x04000000,512,0x04110000,512,3,0,0,479,271};
static u32 regfloat(float f) { return fb(f)>>8; }

static void stream_test(GeState* s,unsigned format) {
  VType vt;
  vtype_parse(format,&vt);
  Vtx decoded[3];
  static const short xy[][2]={{-23040,-21000},{23040,-21000},{0,21000}};
  for (int i=0;i<3;i++) {
    u32 a=g_vaddr+i*vt.size;
    memset(gptr(a),0,vt.size);
    if (vt.idx==1) ST8(g_iaddr+i,i);
    if (vt.idx==2) ST16(g_iaddr+2*i,i);
    if (vt.col==7) ST32(a+vt.off_col,0xfe4a7821);
    else if (vt.col) ST16(a+vt.off_col,0xc752);
    if (vt.nrm) ST8(a+vt.off_n+2,127);
    if (vt.nweights) {
      ST8(a+vt.off_w,64);
      ST8(a+vt.off_w+vt.nweights-1,64);
    }
    for (int k=0;k<2;k++) {
      if (vt.pos==2) ST16(a+vt.off_pos+2*k,xy[i][k]);
      else ST32(a+vt.off_pos+4*k,fb(xy[i][k]/32768.f));
      if (vt.tc==2) ST16(a+vt.off_tc+2*k,i==k ? 30000 : 0);
      else ST32(a+vt.off_tc+4*k,fb(i==k ? 0.9f : 0.f));
    }
    decode_vertex(s,&vt,a,&decoded[i]);
    apply_color_defaults(s,&decoded[i]);
  }
  u8 samples[2][4];
  for (int raw=0;raw<=1;raw++) {
    assert(gpu_start(&target));
    glClear(COLOR_BITS);
    assert(gpu_draw(s,&target,raw ? NULL : decoded,raw ? &vt : NULL,3,3));
    glReadPixels(240*gpu.scale,136*gpu.scale,1,1,RGBA,UBYTE,samples[raw]);
    assert(!glGetError());
  }
  assert(samples[0][0] || samples[0][1] || samples[0][2]);
  for (int i=0;i<4;i++) assert(abs(samples[0][i]-samples[1][i])<=1);
  // Alpha is the stencil buffer, so only a stencil operation may write it.
  assert(!samples[1][3]);
  R(0x24)=1; R(0xdc)=0xff7b01; R(0xdd)=0x020000;
  R(0xe8)=0xffffff;
  glClear(COLOR_BITS);
  assert(gpu_draw(s,&target,NULL,&vt,3,3));
  u8 masked[4];
  glReadPixels(240*gpu.scale,136*gpu.scale,1,1,RGBA,UBYTE,masked);
  assert(!masked[0] && !masked[1] && !masked[2] && masked[3]==0x7b);
  R(0xe8)=1;
  assert(!gpu_draw(s,&target,NULL,&vt,3,3));
  R(0xe8)=R(0x24)=0;
}

static u32 center_pixel(GeState* s,const VType* vt) {
  u32 pixel;
  ge_begin_list();
  assert(gpu_start(&target));
  glClear(COLOR_BITS);
  assert(gpu_draw(s,&target,NULL,vt,3,3));
  glReadPixels(240*gpu.scale,136*gpu.scale,1,1,RGBA,UBYTE,&pixel);
  assert(!glGetError());
  return pixel&0xffffff;
}

static void fog_test(GeState* s) {
  VType vt;
  R(0x1f)=1; R(0xcf)=0x3366cc; R(0xce)=regfloat(1);
  // Every vertex sits at view depth 0, so the fog end distance is the amount of visible surface.
  R(0xcd)=regfloat(0.5f);
  stream_test(s,0x1136);
  vtype_parse(0x1136,&vt);
  R(0xcd)=regfloat(0);
  assert(center_pixel(s,&vt)==0x3366cc);
  R(0xcd)=regfloat(1);
  u32 clear=center_pixel(s,&vt);
  R(0x1f)=0;
  assert(center_pixel(s,&vt)==clear && clear!=0x3366cc);
}

static void mip_test(GeState* s) {
  VType vt;
  Tex saved=g_tex;
  vtype_parse(0x1136,&vt);
  u32 base=g_vaddr+2048, small=base+256;
  for (int i=0;i<16;i++) ST32(base+4*i,0xff0000ff);
  for (int i=0;i<4;i++) ST32(small+4*i,0xffff0000);
  g_tex=(Tex){.addr=base,.stride=4,.w=4,.h=4,.fmt=3};
  R(0xc9)=0x103;                                   // replace, so the texel is the pixel
  R(0xa1)=small&0xffffff; R(0xa9)=(small>>8&0xff0000)|2; R(0xb9)=0x101;
  R(0xc2)=1<<16; R(0xc6)=0x107;
  R(0xc8)=0x000001; assert(center_pixel(s,&vt)==0x0000ff);
  R(0xc8)=0x100001; assert(center_pixel(s,&vt)==0xff0000);
  // Same address, new contents in the next list: the cached copy must not survive.
  for (int i=0;i<4;i++) ST32(small+4*i,0xff00ff00);
  assert(center_pixel(s,&vt)==0x00ff00);
  R(0xb9)=0x202; assert(center_pixel(s,&vt)==0x0000ff);   // broken chain falls back to the base level
  R(0xc2)=R(0xc6)=R(0xc8)=0; R(0xc9)=0x10100;
  g_tex=saved;
}

// The same rules in the CPU path, plus the alpha-only clear used before the bloom pass.
static void soft_stencil_test(GeState* s) {
  u32 pixel=target.fb;
  Vtx q[2]={{.x=0,.y=0,.w=1},{.x=64,.y=64,.w=1,.r=1,.g=1,.b=1,.a=1}};
  R(0x1e)=0;
  gpu_sync();
  R(0xd3)=0x701; q[1].a=128/255.f;
  fill_rect(s,&target,&q[0],&q[1],1,1);
  assert(LD32(pixel)==0x80ffffff);
  R(0xd3)=0; q[1].a=q[1].g=1; q[1].r=q[1].b=0;
  fill_rect(s,&target,&q[0],&q[1],1,0);
  assert(LD32(pixel)==0x8000ff00 && LD32(pixel+4*(63*512+63))==0x8000ff00);
  R(0xd3)=0x201; q[1].a=0;
  fill_rect(s,&target,&q[0],&q[1],1,1);
  assert(LD32(pixel)==0x0000ff00);
  R(0xd3)=0; R(0x24)=1; R(0xdc)=0xff0502; R(0xdd)=0x020004;   // equal to 5, else increment
  for (int i=0;i<4;i++) fill_rect(s,&target,&q[0],&q[1],1,0);
  assert(LD32(pixel)==0x0400ff00);
  R(0x24)=0; R(0x1e)=1;
}

int main(void) {
  mem_init();
  profiling=0;
  GeState state={0}, *s=&state;
  g_vaddr=0x08800000; g_iaddr=g_vaddr+512;
  g_tex=(Tex){.addr=g_vaddr+1024,.stride=2,.w=2,.h=2,.fmt=3};
  for (int i=0;i<4;i++) ST32(g_tex.addr+i*4,0xff804020+i*0x121212);
  R(0x42)=R(0x45)=regfloat(240);
  R(0x43)=regfloat(-136); R(0x46)=regfloat(136);
  R(0x48)=R(0x49)=regfloat(1);
  R(0x50)=R(0x1e)=1; R(0xc9)=0x10100;
  R(0x53)=3; R(0x55)=0x406080; R(0x56)=0x884466; R(0x58)=255;
  R(0x5c)=0x908080; R(0x5d)=255;
  R(0x18)=1; R(0x65)=regfloat(1); R(0x90)=0xa08080;
  for (int j=0;j<3;j++) {
    g_proj[5*j]=g_world[j*4]=g_view[j*4]=g_tgen[j*4]=1;
    for (int i=0;i<8;i++) g_bone[i][4*j]=1;
  }
  g_proj[15]=1;
  g_bone[7][9]=0.25f;
  const unsigned layouts[]={0x1122,0x1136,0x19322,0x1cb22,0x1d322,0x11df,0x93a,0x936,0x1132,0x136};
  for (int scale=1;scale<=4;scale++) {
    ge_set_render_scale(scale);
    for (int lit=0;lit<=1;lit++) {
      R(0x17)=lit;
      for (int mode=0;mode<3;mode++) {
        R(0xc0)=mode;
        for (unsigned i=0;i<sizeof layouts/sizeof *layouts;i++) stream_test(s,layouts[i]);
      }
    }
    R(0x17)=R(0xc0)=0;
    fog_test(s);
    mip_test(s);
    Vtx strips[4]={{.x=.5f,.y=.5f},{.x=240,.y=272,.z=375},
                   {.x=240,.y=0},{.x=480,.y=272,.z=375}};
    assert(gpu_clear_depth(&target,strips,4));
    assert(!gpu_clear_depth(&target,strips,2));
    gpu_sync();
    assert(LD16(target.depth)==375 && LD16(target.depth+2*(271*512+479))==375);
    assert(!glGetError());
  }
  soft_stencil_test(s);
  puts("GPU vertex, fog, mipmap, stencil, render scale and depth clear tests passed");
}
