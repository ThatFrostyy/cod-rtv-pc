#include "ge.h"

// Only the local player's input decoder should consume host movement.
// Give the stock ramp a direction so it sets the normal sign and state,
// then replace its magnitude before f_088355e4 applies the turn.
static u32 axes;
static int dx, dy;
static int game_auto_target=1;
void __real_f_08836d44(CPU *c);
void __wrap_f_08836d44(CPU *c) {
  u32 out = A1;
  __real_f_08836d44(c);
  axes = out;
  plat_look(&dx,&dy);
  // With Auto Target off, don't leave any game-generated aim correction in
  // the look axes. Mouse/right-stick deltas are the only camera input then.
  if (!game_auto_target || dx) ST32(out+4,fb(dx ? (dx > 0 ? 1.f : -1.f) : 0.f));
  if (!game_auto_target || dy) ST32(out+12,fb(dy ? (dy > 0 ? -1.f : 1.f) : 0.f));
}

// Supply unit input immediately after the digital acceleration ramp.
// The remainder of the game update applies inversion, aim slowdown,
// weapon modifiers and input locks. Preserve those factors on both axes.
void __real_f_08835b04(CPU *c);
void __wrap_f_08835b04(CPU *c) {
  u32 self=A0;
  __real_f_08835b04(c);
  if (axes!=self+0x114) return;
  if (dx) ST32(axes+4,fb(dx>0 ? 1.f : -1.f));
  if (dy) ST32(axes+12,fb(dy>0 ? -1.f : 1.f));
}

void __real_f_0883296c(CPU *c);
void __wrap_f_0883296c(CPU *c) {
  u32 self = A0;
  axes = 0;
  game_auto_target=LD8(self+0x50)!=0;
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
