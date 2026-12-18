// Win32 platform backend (also what runs under Wine): GDI window presenting the 480x272 frame, keyboard + XInput pad input.
// FPS-style controls: WASD = move (left stick), mouse = look (click the window to capture it, F1 releases), left mouse = fire (R),
// right mouse = aim down sights (L), R = reload, E = interact / switch weapon, G = grenade, C / Ctrl = stance, Tab = objectives (Select),
// Esc = pause (Start), Enter = accept (Cross), Backspace = back (Circle), arrow keys = D-pad. XInput pads work too (right stick looks).
#ifdef _WIN32
#include "ge.h"
#include <windows.h>
#include <stdlib.h>
#include <string.h>

#define SCALE 2
static HWND g_hwnd; static u8 g_frame[480 * 272 * 4]; static CRITICAL_SECTION g_cs; static volatile LONG g_ready;
static volatile LONG g_cap, capture_click; static POINT g_center;   // mouse capture: cursor hidden, clipped to the window and re-centred every poll
static void cap_enter(HWND h) {
  RECT cr; GetClientRect(h, &cr); POINT c = { cr.right / 2, cr.bottom / 2 }; ClientToScreen(h, &c); g_center = c;
  MapWindowPoints(h, NULL, (POINT*)&cr, 2); ClipCursor(&cr); SetCursorPos(c.x, c.y); InterlockedExchange(&g_cap, 1); }
static void cap_leave(void) { InterlockedExchange(&g_cap, 0); ClipCursor(NULL); }

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
  switch (m) {
    case WM_PAINT: {
      PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps); BITMAPINFO bi; memset(&bi, 0, sizeof bi);
      bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = 480; bi.bmiHeader.biHeight = -272; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
      RECT rc; GetClientRect(h, &rc); static u32 bgra[480 * 272];
      EnterCriticalSection(&g_cs); for (int i = 0; i < 480 * 272; i++) { const u8* p = g_frame + i * 4; bgra[i] = (u32)p[2] | ((u32)p[1] << 8) | ((u32)p[0] << 16); } LeaveCriticalSection(&g_cs);
      SetStretchBltMode(dc, COLORONCOLOR); StretchDIBits(dc, 0, 0, rc.right, rc.bottom, 0, 0, 480, 272, bgra, &bi, DIB_RGB_COLORS, SRCCOPY); EndPaint(h, &ps); return 0; }
    case WM_ERASEBKGND: return 1;
    case WM_LBUTTONDOWN: if (!g_cap) { InterlockedExchange(&capture_click,1); cap_enter(h); return 0; } break;
    case WM_LBUTTONUP: InterlockedExchange(&capture_click,0); break;
    case WM_KEYDOWN: if (w == VK_F1) { cap_leave(); return 0; } break;
    case WM_KILLFOCUS: case WM_ACTIVATEAPP: if (m == WM_KILLFOCUS || !w) cap_leave(); break;
    case WM_SIZE: case WM_MOVE: if (g_cap) cap_enter(h); break;
    case WM_SETCURSOR: if (g_cap && LOWORD(l) == HTCLIENT) { SetCursor(NULL); return TRUE; } break;
    case WM_CLOSE: case WM_DESTROY: ExitProcess(0); return 0;
  }
  return DefWindowProcA(h, m, w, l);
}
static DWORD WINAPI win_thread(LPVOID p) {
  (void)p; WNDCLASSA wc; memset(&wc, 0, sizeof wc); wc.lpfnWndProc = wndproc; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "RTVWindow"; wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
  wc.hIcon = LoadIconA(wc.hInstance, MAKEINTRESOURCEA(101));
  RegisterClassA(&wc);
  RECT r = { 0, 0, 480 * SCALE, 272 * SCALE }; AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
  g_hwnd = CreateWindowA("RTVWindow", "Call of Duty: Roads to Victory  -  click to capture the mouse, F1 releases", WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
  InterlockedExchange(&g_ready, 1); MSG m; while (GetMessageA(&m, NULL, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageA(&m); } return 0;
}
void plat_present(const u8* rgba, int w, int h) {
  (void)w; (void)h; static int started; if (!started) { started = 1; InitializeCriticalSection(&g_cs); CreateThread(NULL, 0, win_thread, NULL, 0, NULL); }
  EnterCriticalSection(&g_cs); memcpy(g_frame, rgba, sizeof g_frame); LeaveCriticalSection(&g_cs);
  if (g_ready && g_hwnd) InvalidateRect(g_hwnd, NULL, FALSE);
}
typedef struct { WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; } XPad;
typedef struct { DWORD packet; XPad pad; } XState;
static DWORD (WINAPI *p_XInputGetState)(DWORD, XState*); static int xi_init;
static int key(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }
unsigned rtv_script_buttons(void);
void rtv_script_mouse(int* dx, int* dy);
static int g_pad_rx, g_pad_ry;   // right stick, -32768..32767, refreshed by plat_buttons
unsigned plat_buttons(u8* lx, u8* ly) {
  unsigned m = rtv_script_buttons(); int sx = 128, sy = 128;
  int focus = !g_hwnd || GetForegroundWindow() == g_hwnd;
  if (focus) {
    static const struct { int vk; unsigned bit; } kmap[] = {
      { VK_UP, 0x10 }, { VK_RIGHT, 0x20 }, { VK_DOWN, 0x40 }, { VK_LEFT, 0x80 },
      { 'G', 0x10 }, { 'E', 0x20 }, { 'C', 0x40 }, { VK_CONTROL, 0x40 }, { 'R', 0x80 },
      { 'T', 0x1000 }, { 'Q', 0x8000 }, { VK_TAB, 0x1 }, { VK_ESCAPE, 0x8 }, { VK_RETURN, 0x4000 }, { VK_BACK, 0x2000 } };
    for (unsigned i = 0; i < sizeof kmap / sizeof *kmap; i++) if (key(kmap[i].vk)) m |= kmap[i].bit;
    if (g_cap) { if (!capture_click && key(VK_LBUTTON)) m |= 0x200; if (key(VK_RBUTTON)) m |= 0x100; }
    if (key('A')) sx -= 127; if (key('D')) sx += 127; if (key('W')) sy -= 127; if (key('S')) sy += 127;
  }
  g_pad_rx = g_pad_ry = 0;
  if (!xi_init) { xi_init = 1; HMODULE x = LoadLibraryA("xinput1_4.dll"); if (!x) x = LoadLibraryA("xinput9_1_0.dll"); if (x) p_XInputGetState = (void*)GetProcAddress(x, "XInputGetState"); }
  XState st; if (p_XInputGetState && p_XInputGetState(0, &st) == 0) {
    WORD b = st.pad.buttons;
    if (b & 0x0001) m |= 0x10; if (b & 0x0008) m |= 0x20; if (b & 0x0002) m |= 0x40; if (b & 0x0004) m |= 0x80;
    if (b & 0x0010) m |= 0x8; if (b & 0x0020) m |= 0x1; if (b & 0x0100) m |= 0x100; if (b & 0x0200) m |= 0x200;
    if (b & 0x1000) m |= 0x4000; if (b & 0x2000) m |= 0x2000; if (b & 0x4000) m |= 0x8000; if (b & 0x8000) m |= 0x1000;
    int ax = st.pad.lx / 256 + 128, ay = 127 - st.pad.ly / 256; if (abs(st.pad.lx) > 7000) sx = ax; if (abs(st.pad.ly) > 7000) sy = ay;
    if (abs(st.pad.rx) > 7000) g_pad_rx = st.pad.rx; if (abs(st.pad.ry) > 7000) g_pad_ry = st.pad.ry;
  }
  *lx = (u8)(sx < 0 ? 0 : sx > 255 ? 255 : sx); *ly = (u8)(sy < 0 ? 0 : sy > 255 ? 255 : sy); return m;
}
// Look input accumulated since the previous call, in mouse counts (right stick adds a rate-based amount per call).
void plat_look(int* dx, int* dy) {
  int x = 0, y = 0; rtv_script_mouse(&x, &y);
  if (g_cap && GetForegroundWindow() == g_hwnd) { POINT p; if (GetCursorPos(&p)) { x += p.x - g_center.x; y += p.y - g_center.y; SetCursorPos(g_center.x, g_center.y); } }
  static u64 last;
  u64 now = now_us();
  float frames = last ? fminf(4.f,(now-last)*0.000060f) : 1.f;
  last = now;
  x += (int)lrintf(g_pad_rx * frames / 2048.f);
  y -= (int)lrintf(g_pad_ry * frames / 2048.f);
  *dx = x; *dy = y;
}
#endif

#ifdef _WIN32
HWND rtv_game_window(void) { return g_hwnd; }
#endif
