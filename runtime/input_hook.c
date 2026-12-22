#include "ge.h"

// Only the local player's input decoder should consume host movement.
// Give the stock ramp a direction so it sets the normal sign and state,
// then replace its magnitude before f_088355e4 applies the turn.
static u32 axes;
static int dx, dy;
static float stick_x, stick_y;
void __real_f_08836d44(CPU *c);
void __wrap_f_08836d44(CPU *c) {
  u32 out = A1;
  __real_f_08836d44(c);
  axes = out;
  stick_y = bf(LD32(out)); stick_x = bf(LD32(out+8));
  plat_look(&dx,&dy);
  if (dx) ST32(out+4,fb(dx > 0 ? 1.f : -1.f));
  if (dy) ST32(out+12,fb(dy > 0 ? -1.f : 1.f));
}

// The game only reads which way the stick points, builds speed up over the
// Turn/Look Speed time (1.15 s by default), starts over on every change of
// direction and stops dead on release. Move the speed towards the stick
// position instead: short, the same for any direction, and no faster diagonally.
static void smooth_walk(u32 self) {
  static float x, y;
  static u32 owner; static unsigned last;
  if (owner!=self || g_present_count-last>10) x=y=0;
  owner=self; last=g_present_count;
  float want_x=stick_x, want_y=stick_y, len=hypotf(want_x,want_y);
  if (len>0.9f) { want_x/=len; want_y/=len; }
  float step=bf(LD32(self+0x54))/0.15f;
  float gap_x=want_x-x, gap_y=want_y-y, gap=hypotf(gap_x,gap_y);
  if (gap<=step) { x=want_x; y=want_y; }
  else { x+=gap_x/gap*step; y+=gap_y/gap*step; }
  // f_0883296c takes the square root of both speeds unless the sights are up.
  int linear=LD8(self+0x6b)!=0;
  ST32(axes,fb(linear ? y : y*fabsf(y)));
  ST32(axes+8,fb(linear ? x : x*fabsf(x)));
  // The direction flags select between moving and stopping further on.
  ST32(self+0x84,(u32)((y>0)-(y<0)));
  ST32(self+0x8c,(u32)((x>0)-(x<0)));
}

// Supply unit input immediately after the digital acceleration ramp.
// The remainder of the game update applies inversion, aim slowdown,
// weapon modifiers and input locks. Preserve those factors on both axes.
void __real_f_08835b04(CPU *c);
void __wrap_f_08835b04(CPU *c) {
  u32 self=A0;
  __real_f_08835b04(c);
  if (axes!=self+0x114) return;
  smooth_walk(self);
  if (dx) ST32(axes+4,fb(dx>0 ? 1.f : -1.f));
  if (dy) ST32(axes+12,fb(dy>0 ? -1.f : 1.f));
}

static int aiming;
void __real_f_0883296c(CPU *c);
void __wrap_f_0883296c(CPU *c) {
  u32 self = A0;
  axes = 0;
  aiming = LD8(self+0x6b);
  __real_f_0883296c(c);
  if (axes != self + 0x114 || (!dx && !dy)) return;
  static float sensitivity;
  if (!sensitivity) {
    const char *env = getenv("RTV_SENSITIVITY");
    float s = env ? strtof(env,NULL) : 1.f;
    sensitivity = (s > 0 && s <= 20 ? s : 1.f) / 16.f;
  }
  // f_08830d80 maps Turn Assist to degrees/sec (+10c), consumed
  // downstream in f_088355e4. Turn/Look Speed sets seconds to reach
  // full stick speed (+110). Use its reciprocal for relative input,
  // normalized to the default slider position (1.15 s).
  float ramp = bf(LD32(self+0x110));
  float dt = bf(LD32(self+0x54));
  float speed = ramp>0.f ? 1.15f/ramp : 1.f;
  float scale = sensitivity * speed / fmaxf(0.25f, dt*60.f);
  if (dx) ST32(axes+4,fb(bf(LD32(axes+4))*fabsf((float)dx)*scale));
  if (dy) ST32(axes+12,fb(bf(LD32(axes+12))*fabsf((float)dy)*scale));
  if (getenv("RTV_LOOKDBG"))
    rtv_log("look %u delta %d %d axes %g %g dt %g assist %g ramp %g invert %d toggle %d target %d crosshair %d\n",
            g_present_count,dx,dy,bf(LD32(axes+4)),bf(LD32(axes+12)),dt,
            bf(LD32(self+0x10c)),ramp,LD8(self+0x6a),LD8(self+0x6c),LD8(self+0x50),LD8(self+0x51));
}

// Raising the sights turns the player to the nearest enemy without checking
// Auto Target. The other caller of this search does check it (08b033a8).
void __real_f_08827574(CPU *c);
void __wrap_f_08827574(CPU *c) {
  if (LD8(0x08b033a8)) __real_f_08827574(c);
  else c->r[2]=0;
}

// Interact and next weapon are both D-pad right. The host keys press it for
// one of them, the D-pad itself still does both.
static u32 right_use=PAD_USE|PAD_SWITCH;
static int menu_open, pulse_time;
static u32 pulse;
static unsigned menu_frame, read_frame;
void input_pulse(u32 buttons) { if (!pulse_time) { pulse=buttons; pulse_time=7; } }
void input_menu(int open) { menu_frame=g_present_count; menu_open=open; plat_menu(open); }
u32 input_buttons(u32 host) {
  // The menu code stands still during movies and loading. A click skips a
  // movie then, but one made while nothing read the pad is dropped.
  if (g_present_count-menu_frame>10) {
    float x, y;
    menu_open=1; plat_menu(1);
    if ((plat_pointer(&x,&y) & POINTER_CLICK) && g_present_count-read_frame<10) input_pulse(0x4000);
  }
  read_frame=g_present_count;
  u32 buttons=host & 0xffff, use=menu_open ? 0 : host & (PAD_USE|PAD_SWITCH);
  if (buttons & 0x20) right_use=PAD_USE|PAD_SWITCH;
  else if (use) { right_use=use; buttons|=0x20; }
  if (pulse_time>0 && --pulse_time>=3) buttons|=pulse;   // then three released reads
  return buttons;
}

void __real_f_088368e0(CPU *c);
void __wrap_f_088368e0(CPU *c) {
  __real_f_088368e0(c);
  if (!(right_use & PAD_USE)) c->r[2]=0;
}
// The game skips the weapon change with the sights up because it sees the
// interact press, so keep that for the separate key.
void __real_f_08836a00(CPU *c);
void __wrap_f_08836a00(CPU *c) {
  __real_f_08836a00(c);
  if (!(right_use & PAD_SWITCH) || aiming) c->r[2]=0;
}
