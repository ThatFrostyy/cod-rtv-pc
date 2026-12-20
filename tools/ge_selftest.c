// Linux EGL regression checks. Compare direct vertex fetch with decode_vertex
// using the same GL rasterizer, texture, and guest vertex layouts.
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
  R(0xe8)=0xffffff;
  glClear(COLOR_BITS);
  assert(gpu_draw(s,&target,NULL,&vt,3,3));
  u8 masked[4];
  glReadPixels(240*gpu.scale,136*gpu.scale,1,1,RGBA,UBYTE,masked);
  assert(!masked[0] && !masked[1] && !masked[2] && masked[3]==samples[1][3] && masked[3]);
  R(0xe8)=1;
  assert(!gpu_draw(s,&target,NULL,&vt,3,3));
  R(0xe8)=0;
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
    Vtx strips[4]={{.x=.5f,.y=.5f},{.x=240,.y=272,.z=375},
                   {.x=240,.y=0},{.x=480,.y=272,.z=375}};
    assert(gpu_clear_depth(&target,strips,4));
    assert(!gpu_clear_depth(&target,strips,2));
    gpu_sync();
    assert(LD16(target.depth)==375 && LD16(target.depth+2*(271*512+479))==375);
    assert(!glGetError());
  }
  puts("GPU vertex, render scale and depth clear tests passed");
}
