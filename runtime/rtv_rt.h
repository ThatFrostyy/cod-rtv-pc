// Runtime ABI shared by lifted code and the host runtime.
#pragma once
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <stddef.h>

typedef uint8_t u8;   typedef int8_t s8;
typedef uint16_t u16; typedef int16_t s16;
typedef uint32_t u32; typedef int32_t s32;
typedef uint64_t u64; typedef int64_t s64;

// Guest CPU state (Allegrex). Floating point regs are stored as raw bit patterns.
typedef struct CPU {
  u32 r[32];
  u32 hi, lo, fcsr;
  u32 f[32];
  // VFPU
  float v[128];          // 8 matrices x 16 (column-major as PSP numbers them: m*16 + col*4 + row)
  u32 vpfx[3];           // S, T, D prefix words
  u8  vpfx_on[3];        // prefix valid for next vector op
  u32 vcc;               // VFPU condition bits (CC[0..5])
  u32 vmask_unused;
} CPU;

typedef struct { u32 addr; void (*fn)(CPU*); } FuncEntry;
extern const FuncEntry g_func_table[];
extern const unsigned  g_func_table_n;

// Guest memory: one reserved 1 GiB window, guest addr & 0x3fffffff (PSP mirrors).
extern u8* g_mem;
#define GP(a) ((a) & 0x3fffffffu)
#define LD8(a)   (*(u8 *)(g_mem + GP((u32)(a))))
#define LD16(a)  (*(u16*)(g_mem + GP((u32)(a))))
#ifdef RTV_FTRACE
extern u32 g_rwatch; void rwatch_hit(u32 a);
#define LD32(a)  ({ u32 _la = (u32)(a); if (g_rwatch && (_la & ~3u) == g_rwatch) rwatch_hit(_la); *(u32*)(g_mem + GP(_la)); })
#else
#define LD32(a)  (*(u32*)(g_mem + GP((u32)(a))))
#endif
#define LD64(a)  (*(u64*)(g_mem + GP((u32)(a))))
#ifdef RTV_FTRACE
extern u32 g_wwatch, g_wwatch_hi; void wwatch_hit(u32 a, u32 v, int sz);
#define WCHK(a,v,sz) do { u32 _a=(u32)(a); if (g_wwatch && ((g_wwatch_hi && _a >= g_wwatch && _a < g_wwatch_hi) || (!g_wwatch_hi && (_a & ~3u) <= g_wwatch && g_wwatch < (_a + (sz))))) wwatch_hit(_a,(u32)(v),sz); } while(0)
#else
#define WCHK(a,v,sz) ((void)0)
#endif
#define ST8(a,v)  do { WCHK(a,v,1); *(u8 *)(g_mem + GP((u32)(a))) = (u8)(v); } while(0)
#define ST16(a,v) do { WCHK(a,v,2); *(u16*)(g_mem + GP((u32)(a))) = (u16)(v); } while(0)
#define ST32(a,v) do { WCHK(a,v,4); *(u32*)(g_mem + GP((u32)(a))) = (u32)(v); } while(0)
#define ST64(a,v) do { WCHK(a,v,8); *(u64*)(g_mem + GP((u32)(a))) = (u64)(v); } while(0)

// shifts with P-code semantics (>= width gives 0 / sign fill)
#define DEF_SH(N,UT,ST_) \
  static inline UT SHL##N(UT a, u64 s){ return s>=N ? (UT)0 : (UT)(a << s); } \
  static inline UT SHR##N(UT a, u64 s){ return s>=N ? (UT)0 : (UT)(a >> s); } \
  static inline UT SRA##N(UT a, u64 s){ return (UT)((ST_)a >> (s>=N ? N-1 : s)); }
DEF_SH(8,u8,s8) DEF_SH(16,u16,s16) DEF_SH(32,u32,s32) DEF_SH(64,u64,s64)

// division (div-by-zero / overflow safe; MIPS leaves results unpredictable there)
static inline u32 UDIV32(u32 a,u32 b){ return b? a/b : 0xffffffffu; }
static inline u32 UREM32(u32 a,u32 b){ return b? a%b : a; }
static inline u32 SDIV32(u32 a,u32 b){ s32 x=(s32)a,y=(s32)b; if(!y) return x<0?1u:0xffffffffu; if(x==INT32_MIN&&y==-1) return (u32)INT32_MIN; return (u32)(x/y); }
static inline u32 SREM32(u32 a,u32 b){ s32 x=(s32)a,y=(s32)b; if(!y) return a; if(x==INT32_MIN&&y==-1) return 0; return (u32)(x%y); }
static inline u64 UDIV64(u64 a,u64 b){ return b? a/b : ~0ull; }
static inline u64 UREM64(u64 a,u64 b){ return b? a%b : a; }
static inline u64 SDIV64(u64 a,u64 b){ s64 x=(s64)a,y=(s64)b; if(!y) return x<0?1u:~0ull; if(x==INT64_MIN&&y==-1) return (u64)INT64_MIN; return (u64)(x/y); }
static inline u64 SREM64(u64 a,u64 b){ s64 x=(s64)a,y=(s64)b; if(!y) return a; if(x==INT64_MIN&&y==-1) return 0; return (u64)(x%y); }

static inline float bf(u32 x){ float f; memcpy(&f,&x,4); return f; }
static inline u32  fb(float f){ u32 x; memcpy(&x,&f,4); return x; }
// PSP float->int saturates to 0x7fffffff on +overflow/NaN, 0x80000000 on -overflow
static inline u32 F2I_TRUNC(float f){
  if (f != f) return 0x7fffffffu;
  if (f >= 2147483648.0f) return 0x7fffffffu;
  if (f <= -2147483648.0f) return 0x80000000u;
  return (u32)(s32)f;
}
static inline u32 CLZ32(u32 x){ return x? (u32)__builtin_clz(x) : 32u; }

// host-implemented hooks
void call_ind(CPU* c, u32 addr);            // indirect guest call (function pointer / vtable)
void hle_stub(CPU* c, u32 stub_addr);       // imported PSP syscall stub
void guest_bad_call(CPU* c, u32 addr);
void guest_trap(CPU* c, u32 pc);
void vfpu_exec(CPU* c, u32 insn);           // interpret one VFPU instruction word
int  vfpu_branch_cond(CPU* c, u32 insn);    // evaluate bvf/bvt(l) condition

// Guest setjmp/longjmp: Lua reports script errors with them. The three functions that call the guest's setjmp get a
// host frame to unwind to, and the guest's longjmp unwinds to it. Addresses are constants, so other functions pay nothing.
int  guest_protect(CPU* c, u32 addr);       // 1: the function already ran inside a new frame
_Noreturn void guest_longjmp(CPU* c);
void guest_script_error(CPU* c);
static inline int guest_unwinding(CPU* c, u32 addr) {
  switch (addr) {
    case 0x08a19908u: case 0x08a1aa48u: case 0x08a1ae8cu: return guest_protect(c, addr);
    case 0x08a50e70u: guest_longjmp(c);
    case 0x08a19894u: guest_script_error(c); return 0;
    default: return 0;
  }
}

// optional guest function-entry ring buffer (build with -DRTV_FTRACE)
#ifdef RTV_FTRACE
void ftrace_enter(CPU* c, u32 addr);
#define FN_TRACE(a) ftrace_enter(c, a)
#else
#define FN_TRACE(a) ((void)0)
#endif
#define FN_ENTER(a) FN_TRACE(a); if (guest_unwinding(c, a)) return
