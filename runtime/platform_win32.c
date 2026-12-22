// Win32 platform backend (also what runs under Wine): OpenGL window presenting the 480x272 frame, keyboard + XInput pad input.
// FPS-style controls use the game's action scheme: WASD = move, mouse = look (click to capture), LMB = fire, RMB = aim,
// R = reload, E = interact, 1 = previous and 2/3 = next weapon, G = grenade, C/Ctrl = stance; F1 releases mouse and F3 opens settings.
// Esc = pause (Start), Enter = accept (Cross), Backspace = back (Circle), arrow keys = D-pad. XInput pads work too (right stick looks).
#ifdef _WIN32
#include "ge.h"
#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define SCALE 2
static HWND g_hwnd;
static CRITICAL_SECTION g_cs;
static volatile LONG g_ready;
// The render thread owns back, WM_PAINT owns front. Only swap pointers
// under the lock so a slow repaint can safely skip intermediate frames.
typedef struct {
  int w,h,shared;
  unsigned serial;
  GLuint texture;
  int tex_w,tex_h;
  void* fence;
  u8 pixels[FRAME_BYTES];
} Frame;
static Frame frames[3];
static Frame *front=&frames[0], *pending=&frames[1], *back=&frames[2];
static int have_pending;
u8* plat_frame_buffer(void) { back->shared=0; return back->pixels; }
static volatile LONG g_cap, capture_click, capture_aim, g_wheel; static POINT g_center;   // capture: cursor is polled and re-centred in plat_look
static void cap_enter(HWND h) {
  RECT cr; GetClientRect(h, &cr); POINT c = { cr.right / 2, cr.bottom / 2 }; ClientToScreen(h, &c); g_center = c;
  MapWindowPoints(h, NULL, (POINT*)&cr, 2); ClipCursor(&cr);
  SetCursorPos(c.x,c.y); InterlockedExchange(&g_cap,1); }
static void cap_leave(void) {
  InterlockedExchange(&g_cap,0); ClipCursor(NULL);
}
// Menus free the cursor and the game takes it back afterwards, unless the player released it.
enum { WM_MENU=WM_APP };
static volatile LONG menu_open, pointer_events, pointer_pos, pointer_down; static int mouse_wanted;
static void mouse_release(void) { mouse_wanted=0; cap_leave(); }
static void pointer_event(LPARAM pos,LONG event) {
  if (InterlockedExchange(&pointer_pos,(LONG)pos)==(LONG)pos && event==POINTER_MOVED) return;   // Windows repeats moves
  InterlockedOr(&pointer_events,event);
}

enum { MODE_WINDOW_960, MODE_WINDOW_1280, MODE_FULL_HD, MODE_FULLSCREEN };
enum {
  ID_MODE_PREV=100, ID_MODE_NEXT, ID_RENDER_PREV, ID_RENDER_NEXT,
  ID_FILTER_PREV, ID_FILTER_NEXT, ID_RELEASE_PREV, ID_RELEASE_NEXT,
  ID_FILTER_KEY_PREV, ID_FILTER_KEY_NEXT, ID_STATUS, ID_CLOSE
};
static int smooth=1, display_gl, display_mode=MODE_WINDOW_960, render_scale=1;
static int release_key=VK_F1, filter_key=VK_F2;
static HWND settings_hwnd, mode_value, render_value, filter_value, release_value, filter_key_value, status_text;
static wchar_t config_path[MAX_PATH];
static GLuint display_tex; static int display_tex_w,display_tex_h;

static const struct { int vk; const wchar_t* name; } hotkeys[] = {
  {VK_F1,L"F1"},{VK_F2,L"F2"},{VK_F4,L"F4"},{VK_F5,L"F5"},{VK_F6,L"F6"},
  {VK_F7,L"F7"},{VK_F8,L"F8"},{VK_F9,L"F9"},{VK_F10,L"F10"},{VK_F11,L"F11"},
  {VK_F12,L"F12"},{VK_INSERT,L"Insert"},{VK_HOME,L"Home"},{VK_END,L"End"},
  {VK_PRIOR,L"Page Up"},{VK_NEXT,L"Page Down"},{VK_PAUSE,L"Pause"}
};

static void init_config_path(void) {
  DWORD n=GetModuleFileNameW(NULL,config_path,MAX_PATH);
  if (!n || n>=MAX_PATH) { wcscpy(config_path,L"rtv.ini"); return; }
  wchar_t* slash=wcsrchr(config_path,L'\\');
  if (slash) slash[1]=0; else config_path[0]=0;
  if (wcslen(config_path)+8<MAX_PATH) wcscat(config_path,L"rtv.ini");
  else wcscpy(config_path,L"rtv.ini");
}

static void load_settings(void) {
  if (!config_path[0]) init_config_path();
  display_mode=GetPrivateProfileIntW(L"Display",L"Mode",MODE_WINDOW_960,config_path);
  if (display_mode<MODE_WINDOW_960 || display_mode>MODE_FULLSCREEN) display_mode=MODE_WINDOW_960;
  render_scale=GetPrivateProfileIntW(L"Display",L"RenderScale",1,config_path);
  if (render_scale<1 || render_scale>4) render_scale=1;
  ge_set_render_scale(render_scale);
  smooth=GetPrivateProfileIntW(L"Display",L"Smooth",1,config_path)!=0;
  release_key=GetPrivateProfileIntW(L"Hotkeys",L"ReleaseMouse",VK_F1,config_path);
  filter_key=GetPrivateProfileIntW(L"Hotkeys",L"ScalingFilter",VK_F2,config_path);
  int release_valid=0, filter_valid=0;
  for (unsigned i=0;i<sizeof hotkeys/sizeof *hotkeys;i++) {
    if (hotkeys[i].vk==release_key) release_valid=1;
    if (hotkeys[i].vk==filter_key) filter_valid=1;
  }
  if (!release_valid) release_key=VK_F1;
  if (!filter_valid || filter_key==release_key) filter_key=release_key==VK_F2?VK_F4:VK_F2;
}

static void save_setting(const wchar_t* section,const wchar_t* name,int value) {
  wchar_t number[24];
  swprintf(number,sizeof number/sizeof *number,L"%d",value);
  WritePrivateProfileStringW(section,name,number,config_path);
}

static void fit_image(int width,int height,int source_w,int source_h,int* x,int* y,int* w,int* h) {
  double sx=(double)width/(double)source_w, sy=(double)height/(double)source_h;
  double scale=sx<sy?sx:sy;
  *w=(int)((double)source_w*scale+0.5); *h=(int)((double)source_h*scale+0.5);
  *x=(width-*w)/2; *y=(height-*h)/2;
}

static void apply_display_mode(int mode) {
  if (mode<MODE_WINDOW_960 || mode>MODE_FULLSCREEN) return;
  display_mode=mode;
  HWND h=g_hwnd; if (!h) return;
  mouse_release();
  if (mode>=MODE_FULL_HD) {
    SetWindowLongPtrW(h,GWL_STYLE,WS_POPUP|WS_VISIBLE);
    MONITORINFO mi={sizeof mi};
    HMONITOR mon=MonitorFromWindow(h,MONITOR_DEFAULTTONEAREST);
    GetMonitorInfoW(mon,&mi);
    RECT r=mi.rcMonitor;
    if (mode==MODE_FULL_HD) {
      int mw=r.right-r.left, mh=r.bottom-r.top;
      int w=mw<1920?mw:1920, hgt=mh<1080?mh:1080;
      r.left+=(mw-w)/2; r.top+=(mh-hgt)/2; r.right=r.left+w; r.bottom=r.top+hgt;
    }
    SetWindowPos(h,HWND_TOP,r.left,r.top,r.right-r.left,r.bottom-r.top,SWP_FRAMECHANGED|SWP_SHOWWINDOW);
  } else {
    SetWindowLongPtrW(h,GWL_STYLE,WS_OVERLAPPEDWINDOW|WS_VISIBLE);
    int cw=mode==MODE_WINDOW_1280?1280:960, ch=mode==MODE_WINDOW_1280?720:544;
    RECT r={0,0,cw,ch}; AdjustWindowRect(&r,WS_OVERLAPPEDWINDOW,FALSE);
    MONITORINFO mi={sizeof mi}; HMONITOR mon=MonitorFromWindow(h,MONITOR_DEFAULTTONEAREST); GetMonitorInfoW(mon,&mi);
    int ow=r.right-r.left, oh=r.bottom-r.top;
    int x=mi.rcWork.left+(mi.rcWork.right-mi.rcWork.left-ow)/2;
    int y=mi.rcWork.top+(mi.rcWork.bottom-mi.rcWork.top-oh)/2;
    SetWindowPos(h,HWND_NOTOPMOST,x,y,ow,oh,SWP_FRAMECHANGED|SWP_SHOWWINDOW);
  }
  InvalidateRect(h,NULL,FALSE);
}

// Either context can start first. Join their object namespaces before the
// second creates any textures. A failed share leaves the CPU handoff intact.
static SRWLOCK context_lock=SRWLOCK_INIT;
static HGLRC first_context;
static volatile LONG shared_ready;
static void* (APIENTRY *make_fence)(GLenum,GLbitfield);
static void (APIENTRY *wait_fence)(void*,GLbitfield,u64);
static void (APIENTRY *delete_fence)(void*);

static PROC sync_proc(const char* name) {
  PROC p=wglGetProcAddress(name);
  return (uintptr_t)p<=3 || (intptr_t)p==-1 ? NULL : p;
}

int plat_make_current(HDC dc,HGLRC context) {
  AcquireSRWLockExclusive(&context_lock);
  int shared=first_context && !getenv("RTV_GL_READBACK") && wglShareLists(first_context,context);
  int ok=wglMakeCurrent(dc,context);
  if (ok && !first_context) first_context=context;
  if (ok && shared) {
    make_fence=(void*)sync_proc("glFenceSync");
    wait_fence=(void*)sync_proc("glWaitSync");
    delete_fence=(void*)sync_proc("glDeleteSync");
    if (make_fence && wait_fence && delete_fence) InterlockedExchange(&shared_ready,1);
  }
  ReleaseSRWLockExclusive(&context_lock);
  return ok;
}

// A CPU pointer swap alone cannot order commands on two GL queues. Each
// owner fences its last use, including repeated paints of the same frame.
static void frame_wait(Frame* frame) {
  if (!frame->fence) return;
  wait_fence(frame->fence,0,UINT64_MAX);
  delete_fence(frame->fence);
  frame->fence=NULL;
}
static void frame_signal(Frame* frame) {
  frame->fence=make_fence(0x9117,0); // GL_SYNC_GPU_COMMANDS_COMPLETE
  if (frame->fence) glFlush();
  else glFinish();
}

int plat_copy_gpu_frame(int w,int h) {
  static int failed,logged;
  if (failed || !InterlockedCompareExchange(&g_ready,0,0) || !display_gl ||
      !InterlockedCompareExchange(&shared_ready,0,0)) return 0;
  frame_wait(back);
  if (!back->texture) glGenTextures(1,&back->texture);
  glBindTexture(GL_TEXTURE_2D,back->texture);
  if (back->tex_w!=w || back->tex_h!=h) {
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,0x812f);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,0x812f);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,w,h,0,GL_RGBA,GL_UNSIGNED_BYTE,NULL);
    back->tex_w=w;
    back->tex_h=h;
  }
  glCopyTexSubImage2D(GL_TEXTURE_2D,0,0,0,0,0,w,h);
  GLenum error=glGetError();
  if (error || !back->texture) {
    rtv_log("GL presentation copy failed (%x), using readback\n",error);
    failed=1;
    return 0;
  }
  frame_signal(back);
  back->shared=1;
  if (!logged) { rtv_log("Display: shared GPU frames enabled\n"); logged=1; }
  return 1;
}

static int init_display(HDC dc) {
  PIXELFORMATDESCRIPTOR fmt={0};
  fmt.nSize=sizeof fmt;
  fmt.nVersion=1;
  fmt.dwFlags=PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
  fmt.iPixelType=PFD_TYPE_RGBA;
  fmt.cColorBits=32;
  int index=ChoosePixelFormat(dc,&fmt);
  if (!index || !SetPixelFormat(dc,index,&fmt)) return 0;
  HGLRC context=wglCreateContext(dc);
  if (!context || !plat_make_current(dc,context)) {
    if (context) wglDeleteContext(context);
    return 0;
  }
  glGenTextures(1,&display_tex);
  glBindTexture(GL_TEXTURE_2D,display_tex);
  glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,0x812f); // CLAMP_TO_EDGE
  glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,0x812f);
  glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,480,272,0,GL_RGBA,GL_UNSIGNED_BYTE,NULL);
  if (glGetError()!=GL_NO_ERROR) {
    AcquireSRWLockExclusive(&context_lock);
    if (first_context==context) first_context=NULL;
    ReleaseSRWLockExclusive(&context_lock);
    wglMakeCurrent(NULL,NULL);
    wglDeleteContext(context);
    return 0;
  }
  display_tex_w=480; display_tex_h=272;
  glEnable(GL_TEXTURE_2D);
  rtv_log("Display: OpenGL scaling enabled (F3 opens settings; F2 toggles filtering by default)\n");
  return 1;
}

static void paint_frame(HDC dc,int width,int height) {
  if (!width || !height) return;
  EnterCriticalSection(&g_cs);
  int fresh=have_pending;
  if (fresh) {
    Frame* old=front; front=pending; pending=old;
    have_pending=0;
  }
  LeaveCriticalSection(&g_cs);
  if (!front->w) return;
  int frame_w=front->w,frame_h=front->h;
  u8* display_frame=front->pixels;
  int x,y,dw,dh; fit_image(width,height,frame_w,frame_h,&x,&y,&dw,&dh);
  if (display_gl) {
    glViewport(0,0,width,height);
    glClearColor(0,0,0,1); glClear(GL_COLOR_BUFFER_BIT);
    glViewport(x,height-y-dh,dw,dh);
    if (front->shared) frame_wait(front);
    glBindTexture(GL_TEXTURE_2D,front->shared ? front->texture : display_tex);
    int filter=smooth ? GL_LINEAR : GL_NEAREST;
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,filter);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,filter);
    if (!front->shared && (frame_w!=display_tex_w || frame_h!=display_tex_h)) {
      glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,frame_w,frame_h,0,GL_RGBA,GL_UNSIGNED_BYTE,display_frame);
      display_tex_w=frame_w; display_tex_h=frame_h;
    } else if (!front->shared && fresh) glTexSubImage2D(GL_TEXTURE_2D,0,0,0,frame_w,frame_h,GL_RGBA,GL_UNSIGNED_BYTE,display_frame);
    glBegin(GL_QUADS);
    glTexCoord2f(0,0); glVertex2f(-1,1);
    glTexCoord2f(1,0); glVertex2f(1,1);
    glTexCoord2f(1,1); glVertex2f(1,-1);
    glTexCoord2f(0,1); glVertex2f(-1,-1);
    glEnd();
    // Read the final window only on request, including filtering and bars.
    static int capture=-1;
    if (capture<0) capture=getenv("RTV_DUMP_DISPLAY")!=NULL;
    if (capture && fresh && front->serial%100==1) {
      char path[512];
      snprintf(path,sizeof path,"%s/window_%05u.ppm",getenv("RTV_DUMP_DISPLAY"),front->serial/100);
      FILE* file=fopen(path,"wb");
      if (file) {
        u8* data=malloc((size_t)width*height*3);
        if (data) {
          glPixelStorei(GL_PACK_ALIGNMENT,1);
          glReadPixels(0,0,width,height,GL_RGB,GL_UNSIGNED_BYTE,data);
          glPixelStorei(GL_PACK_ALIGNMENT,4);
          fprintf(file,"P6\n%d %d\n255\n",width,height);
          for (int y=height-1;y>=0;y--) fwrite(data+(size_t)y*width*3,3,width,file);
          free(data);
        }
        fclose(file);
      }
    }
    if (front->shared) frame_signal(front);
    SwapBuffers(dc);
    return;
  }
  BITMAPINFO bi={0};
  bi.bmiHeader.biSize=sizeof bi.bmiHeader;
  bi.bmiHeader.biWidth=frame_w;
  bi.bmiHeader.biHeight=-frame_h;
  bi.bmiHeader.biPlanes=1;
  bi.bmiHeader.biBitCount=32;
  if (fresh) for (int i=0;i<frame_w*frame_h*4;i+=4) {
    u8 r=display_frame[i];
    display_frame[i]=display_frame[i+2];
    display_frame[i+2]=r;
  }
  RECT bounds={0,0,width,height}; FillRect(dc,&bounds,(HBRUSH)GetStockObject(BLACK_BRUSH));
  SetStretchBltMode(dc,smooth ? HALFTONE : COLORONCOLOR);
  if (smooth) SetBrushOrgEx(dc,0,0,NULL);
  StretchDIBits(dc,x,y,dw,dh,0,0,frame_w,frame_h,display_frame,&bi,DIB_RGB_COLORS,SRCCOPY);
}

static HWND add_control(HWND parent,const wchar_t* type,const wchar_t* text,DWORD style,int x,int y,int w,int h,int id) {
  HWND c=CreateWindowExW(0,type,text,WS_CHILD|WS_VISIBLE|style,x,y,w,h,parent,(HMENU)(INT_PTR)id,GetModuleHandleW(NULL),NULL);
  if (c) SendMessageW(c,WM_SETFONT,(WPARAM)GetStockObject(DEFAULT_GUI_FONT),TRUE);
  return c;
}

static void set_settings_status(const wchar_t* text) {
  if (status_text) SetWindowTextW(status_text,text);
}

static int hotkey_index(int vk) {
  for (unsigned i=0;i<sizeof hotkeys/sizeof *hotkeys;i++) if (hotkeys[i].vk==vk) return (int)i;
  return 0;
}

static int cycle_hotkey(int current,int other,int direction) {
  int i=hotkey_index(current), count=(int)(sizeof hotkeys/sizeof *hotkeys);
  for (int n=0;n<count;n++) {
    i=(i+direction+count)%count;
    if (hotkeys[i].vk!=other) return hotkeys[i].vk;
  }
  return current;
}

static void create_selector(HWND parent,const wchar_t* label,int y,HWND* value,int id_prev,int id_next) {
  add_control(parent,L"STATIC",label,0,20,y,155,24,0);
  add_control(parent,L"BUTTON",L"<",BS_PUSHBUTTON,180,y-3,34,28,id_prev);
  *value=add_control(parent,L"STATIC",L"",SS_CENTER|SS_CENTERIMAGE|WS_BORDER,218,y-3,154,28,0);
  add_control(parent,L"BUTTON",L">",BS_PUSHBUTTON,376,y-3,34,28,id_next);
}

static LRESULT CALLBACK settings_proc(HWND h,UINT m,WPARAM w,LPARAM l) {
  switch (m) {
    case WM_CREATE: {
      settings_hwnd=h;
      create_selector(h,L"Display mode",32,&mode_value,ID_MODE_PREV,ID_MODE_NEXT);
      create_selector(h,L"Internal render resolution",82,&render_value,ID_RENDER_PREV,ID_RENDER_NEXT);
      create_selector(h,L"Scaling filter",132,&filter_value,ID_FILTER_PREV,ID_FILTER_NEXT);
      add_control(h,L"STATIC",L"Hotkeys",0,20,174,390,22,0);
      create_selector(h,L"Release mouse",207,&release_value,ID_RELEASE_PREV,ID_RELEASE_NEXT);
      create_selector(h,L"Toggle scaling filter",249,&filter_key_value,ID_FILTER_KEY_PREV,ID_FILTER_KEY_NEXT);
      static const wchar_t* modes[]={L"Window 960 x 544",L"Window 1280 x 720",L"Full HD 1920 x 1080",L"Fullscreen (desktop)"};
      static const wchar_t* renders[]={L"Native - 480 x 272",L"2x - 960 x 544",L"3x - 1440 x 816",L"4x - 1920 x 1088"};
      SetWindowTextW(mode_value,modes[display_mode]);
      SetWindowTextW(render_value,renders[render_scale-1]);
      SetWindowTextW(filter_value,smooth?L"Smooth":L"Nearest pixels");
      SetWindowTextW(release_value,hotkeys[hotkey_index(release_key)].name);
      SetWindowTextW(filter_key_value,hotkeys[hotkey_index(filter_key)].name);
      status_text=add_control(h,L"STATIC",L"Use the arrows to change a setting. Higher internal resolutions render the 3D scene at more pixels and can cost FPS; GL acceleration is required.\r\nSmooth/nearest scaling still works at Native. Settings save to rtv.ini.",0,20,292,390,66,ID_STATUS);
      add_control(h,L"BUTTON",L"Close",BS_DEFPUSHBUTTON,315,374,95,30,ID_CLOSE);
      return 0;
    }
    case WM_COMMAND:
      switch (LOWORD(w)) {
        case ID_MODE_PREV: case ID_MODE_NEXT: {
          int step=LOWORD(w)==ID_MODE_PREV?-1:1;
          display_mode=(display_mode+step+4)%4; apply_display_mode(display_mode);
          static const wchar_t* modes[]={L"Window 960 x 544",L"Window 1280 x 720",L"Full HD 1920 x 1080",L"Fullscreen (desktop)"};
          SetWindowTextW(mode_value,modes[display_mode]); save_setting(L"Display",L"Mode",display_mode);
          set_settings_status(L"Display mode applied and saved to rtv.ini.");
          return 0;
        }
        case ID_RENDER_PREV: case ID_RENDER_NEXT: {
          int step=LOWORD(w)==ID_RENDER_PREV?-1:1;
          render_scale=(render_scale-1+step+4)%4+1; ge_set_render_scale(render_scale);
          static const wchar_t* renders[]={L"Native - 480 x 272",L"2x - 960 x 544",L"3x - 1440 x 816",L"4x - 1920 x 1088"};
          SetWindowTextW(render_value,renders[render_scale-1]); save_setting(L"Display",L"RenderScale",render_scale);
          set_settings_status(L"Internal render resolution applied and saved.");
          return 0;
        }
        case ID_FILTER_PREV: case ID_FILTER_NEXT:
          smooth=!smooth; SetWindowTextW(filter_value,smooth?L"Smooth":L"Nearest pixels");
          save_setting(L"Display",L"Smooth",smooth); InvalidateRect(g_hwnd,NULL,FALSE);
          set_settings_status(L"Scaling filter applied and saved to rtv.ini.");
          return 0;
        case ID_RELEASE_PREV: case ID_RELEASE_NEXT: {
          int step=LOWORD(w)==ID_RELEASE_PREV?-1:1;
          release_key=cycle_hotkey(release_key,filter_key,step);
          SetWindowTextW(release_value,hotkeys[hotkey_index(release_key)].name);
          save_setting(L"Hotkeys",L"ReleaseMouse",release_key);
          set_settings_status(L"Hotkey saved to rtv.ini beside the executable.");
          return 0;
        }
        case ID_FILTER_KEY_PREV: case ID_FILTER_KEY_NEXT: {
          int step=LOWORD(w)==ID_FILTER_KEY_PREV?-1:1;
          filter_key=cycle_hotkey(filter_key,release_key,step);
          SetWindowTextW(filter_key_value,hotkeys[hotkey_index(filter_key)].name);
          save_setting(L"Hotkeys",L"ScalingFilter",filter_key);
          set_settings_status(L"Hotkey saved to rtv.ini beside the executable.");
          return 0;
        }
        case ID_CLOSE: DestroyWindow(h); return 0;
      }
      break;
    case WM_KEYDOWN: if (w==VK_F3) { DestroyWindow(h); return 0; } break;
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_NCDESTROY:
      if (settings_hwnd==h) {
        settings_hwnd=NULL; mode_value=NULL; render_value=NULL; filter_value=NULL;
        release_value=NULL; filter_key_value=NULL; status_text=NULL;
      }
      break;
  }
  return DefWindowProcW(h,m,w,l);
}

static void show_settings(void) {
  if (settings_hwnd) { SetForegroundWindow(settings_hwnd); return; }
  RECT r={0,0,440,430}; AdjustWindowRect(&r,WS_CAPTION|WS_SYSMENU|WS_POPUP,FALSE);
  RECT owner={0}; if (g_hwnd) GetWindowRect(g_hwnd,&owner);
  int x=owner.left+(owner.right-owner.left-(r.right-r.left))/2;
  int y=owner.top+(owner.bottom-owner.top-(r.bottom-r.top))/2;
  settings_hwnd=CreateWindowExW(WS_EX_TOOLWINDOW,L"RTVSettingsWindow",L"RTV Settings",WS_CAPTION|WS_SYSMENU|WS_POPUP,
    x,y,r.right-r.left,r.bottom-r.top,g_hwnd,NULL,GetModuleHandleW(NULL),NULL);
  if (settings_hwnd) { ShowWindow(settings_hwnd,SW_SHOW); UpdateWindow(settings_hwnd); SetForegroundWindow(settings_hwnd); }
}

static void register_settings_class(void) {
  WNDCLASSW wc; memset(&wc,0,sizeof wc); wc.lpfnWndProc=settings_proc; wc.hInstance=GetModuleHandleW(NULL);
  wc.lpszClassName=L"RTVSettingsWindow"; wc.hCursor=LoadCursorW(NULL,MAKEINTRESOURCEW(32512)); wc.hbrBackground=(HBRUSH)(COLOR_BTNFACE+1);
  RegisterClassW(&wc);
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
  switch (m) {
    case WM_PAINT: {
      PAINTSTRUCT ps;
      HDC dc=BeginPaint(h,&ps);
      RECT rc;
      GetClientRect(h,&rc);
      paint_frame(dc,rc.right,rc.bottom);
      EndPaint(h,&ps);
      return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_MENU:
      if (w) cap_leave();
      else if (mouse_wanted && GetForegroundWindow()==h) { InterlockedExchange(&capture_click,pointer_down); InterlockedExchange(&capture_aim,GetKeyState(VK_RBUTTON)<0); cap_enter(h); }
      return 0;
    case WM_MOUSEMOVE: if (menu_open) pointer_event(l,POINTER_MOVED); break;
    case WM_RBUTTONDOWN: if (menu_open) { pointer_event(l,POINTER_BACK); return 0; } break;
    case WM_RBUTTONUP: InterlockedExchange(&capture_aim,0); break;
    case WM_LBUTTONDOWN:
      mouse_wanted=1; InterlockedExchange(&pointer_down,1);
      if (menu_open) { pointer_event(l,POINTER_CLICK); return 0; }
      if (!g_cap) { InterlockedExchange(&capture_click,1); cap_enter(h); return 0; } break;
    case WM_LBUTTONUP: InterlockedExchange(&capture_click,0); InterlockedExchange(&pointer_down,0); break;
    case WM_MOUSEWHEEL: InterlockedExchange(&g_wheel,GET_WHEEL_DELTA_WPARAM(w)>0 ? 6 : -6); return 0;   // weapons or menu items (pulse in plat_buttons)
    case WM_KEYDOWN:
      if (w==VK_F3 && !(l & (1L<<30))) {
        mouse_release(); show_settings(); return 0;
      }
      if (w==(WPARAM)filter_key && !(l & (1L<<30))) {
        smooth=!smooth;
        save_setting(L"Display",L"Smooth",smooth);
        InvalidateRect(h,NULL,FALSE);
        return 0;
      }
      if (w==(WPARAM)release_key) { mouse_release(); return 0; } break;
    case WM_KILLFOCUS: case WM_ACTIVATEAPP: if (m == WM_KILLFOCUS || !w) { mouse_release(); InterlockedExchange(&pointer_down,0); InterlockedExchange(&capture_aim,0); } break;
    case WM_SIZE: case WM_MOVE: if (g_cap) cap_enter(h); break;
    case WM_SETCURSOR: if (g_cap && LOWORD(l) == HTCLIENT) { SetCursor(NULL); return TRUE; } break;
    case WM_CLOSE: case WM_DESTROY: ExitProcess(0); return 0;
  }
  return DefWindowProcA(h, m, w, l);
}
static DWORD WINAPI win_thread(LPVOID p) {
  (void)p; init_config_path(); load_settings(); register_settings_class();
  WNDCLASSA wc; memset(&wc, 0, sizeof wc); wc.style=CS_OWNDC; wc.lpfnWndProc = wndproc; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "RTVWindow"; wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
  wc.hIcon = LoadIconA(wc.hInstance, MAKEINTRESOURCEA(101));
  RegisterClassA(&wc);
  RECT r = { 0, 0, 480 * SCALE, 272 * SCALE }; AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
  g_hwnd = CreateWindowA("RTVWindow", "Call of Duty: Roads to Victory  -  click to capture, F3 settings", WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
  if (g_hwnd) {
    HDC dc=GetDC(g_hwnd);
    display_gl=init_display(dc);
    ReleaseDC(g_hwnd,dc);
    if (display_mode!=MODE_WINDOW_960) apply_display_mode(display_mode);
  }
  InterlockedExchange(&g_ready, 1); MSG m; while (GetMessageA(&m, NULL, 0, 0) > 0) {
    if (settings_hwnd && m.message==WM_KEYDOWN && m.wParam==VK_F3 && !(m.lParam & (1L<<30))) { DestroyWindow(settings_hwnd); continue; }
    TranslateMessage(&m); DispatchMessageA(&m);
  } return 0;
}
void plat_present(int w,int h) {
  if (w<1 || h<1 || w>MAX_FRAME_W || h>MAX_FRAME_H) return;
  static int started; if (!started) { started = 1; InitializeCriticalSection(&g_cs); CreateThread(NULL, 0, win_thread, NULL, 0, NULL); }
  back->w=w; back->h=h; back->serial=g_present_count;
  EnterCriticalSection(&g_cs);
  Frame* old=pending; pending=back; back=old;
  have_pending=1;
  LeaveCriticalSection(&g_cs);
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
  unsigned m = rtv_script_buttons();
  int sx=(m & 0x20000) ? 1 : 128, sy=(m & 0x10000) ? 1 : 128; // scripted left and forward
  m &= ~0x30000u;
  int focus = !g_hwnd || GetForegroundWindow() == g_hwnd;
  if (focus) {
    static const struct { int vk; unsigned bit; } kmap[] = {
      { VK_UP, 0x10 }, { VK_RIGHT, 0x20 }, { VK_DOWN, 0x40 }, { VK_LEFT, 0x80 },
      { 'G', 0x10 }, { 'E', PAD_USE }, { '1', PAD_SWITCH }, { '2', PAD_SWITCH }, { '3', PAD_SWITCH }, { 'C', 0x40 }, { VK_CONTROL, 0x40 }, { 'R', 0x80 },
      { VK_TAB, 0x1 }, { VK_ESCAPE, 0x8 }, { VK_RETURN, 0x4000 }, { VK_BACK, 0x2000 } };
    for (unsigned i = 0; i < sizeof kmap / sizeof *kmap; i++) if (key(kmap[i].vk)) m |= kmap[i].bit;
    if (menu_open && key('T')) m |= 0x1000;   // mission stats, shown as [T] by pc_menu.c
    if (g_cap) { if (!capture_click && key(VK_LBUTTON)) m |= 0x200; if (!capture_aim && key(VK_RBUTTON)) m |= 0x100; }
    if (key('A')) sx -= 127; if (key('D')) sx += 127;
    if (key('W')) sy -= 127; if (key('S')) sy += 127;
    { LONG w = g_wheel; if (abs(w) > 3) m |= !menu_open ? PAD_SWITCH : w > 0 ? 0x10 : 0x40; if (w) InterlockedExchangeAdd(&g_wheel, w > 0 ? -1 : 1); }
  }
  g_pad_rx = g_pad_ry = 0;
  if (!xi_init) { xi_init = 1; HMODULE x = LoadLibraryA("xinput1_4.dll"); if (!x) x = LoadLibraryA("xinput9_1_0.dll"); if (x) p_XInputGetState = (void*)GetProcAddress(x, "XInputGetState"); }
  // Querying an empty slot makes Windows enumerate devices, which can stall a frame. Only look for a new pad every two seconds.
  static u64 pad_retry; u64 now = now_us();
  XState st; int pad = p_XInputGetState && now >= pad_retry && p_XInputGetState(0, &st) == 0;
  if (!pad && now >= pad_retry) pad_retry = now + 2000000;
  if (pad) {
    WORD b = st.pad.buttons;
    if (b & 0x0001) m |= 0x10; if (b & 0x0008) m |= 0x20; if (b & 0x0002) m |= 0x40; if (b & 0x0004) m |= 0x80;
    if (b & 0x0010) m |= 0x8; if (b & 0x0020) m |= 0x1; if (b & 0x0100) m |= 0x100; if (b & 0x0200) m |= 0x200;
    if (b & 0x1000) m |= 0x4000; if (b & 0x2000) m |= 0x2000; if (b & 0x4000) m |= 0x8000; if (b & 0x8000) m |= 0x1000;
    if (st.pad.lt>30) m|=0x100; if (st.pad.rt>30) m|=0x200;
    int ax = st.pad.lx / 256 + 128, ay = 127 - st.pad.ly / 256; if (abs(st.pad.lx) > 7000) sx = ax; if (abs(st.pad.ly) > 7000) sy = ay;
    if (abs(st.pad.rx) > 7000) g_pad_rx = st.pad.rx; if (abs(st.pad.ry) > 7000) g_pad_ry = st.pad.ry;
  }
  *lx = (u8)(sx < 0 ? 0 : sx > 255 ? 255 : sx); *ly = (u8)(sy < 0 ? 0 : sy > 255 ? 255 : sy); return m;
}
// Look input accumulated since the previous call, in mouse counts (right stick adds a rate-based amount per call).
void plat_look(int* dx, int* dy) {
  int x = 0, y = 0; rtv_script_mouse(&x, &y);
  static u64 last;
  u64 now = now_us();
  if (g_cap && GetForegroundWindow() == g_hwnd) {
    POINT p;
    if (GetCursorPos(&p)) {
      // Movement from before a pause in polling (loading, title cards) would turn the player on the first frame.
      if (now-last < 250000) { x += p.x - g_center.x; y += p.y - g_center.y; }
      SetCursorPos(g_center.x, g_center.y);
    }
  }
  float frames = last ? fminf(4.f,(now-last)*0.000060f) : 1.f;
  last = now;
  x += (int)lrintf(g_pad_rx * frames / 2048.f);
  y -= (int)lrintf(g_pad_ry * frames / 2048.f);
  *dx = x; *dy = y;
}
void plat_menu(int open) {
  if (InterlockedExchange(&menu_open,open)==open) return;
  InterlockedExchange(&pointer_events,0);   // a late click must not reach the next menu
  if (g_hwnd) PostMessageA(g_hwnd,WM_MENU,(WPARAM)open,0);
}
int rtv_script_pointer(float* x, float* y);
int plat_pointer(float* px, float* py) {
  *px=*py=0;
  int events=rtv_script_pointer(px,py);
  RECT client;
  if (events || !menu_open || !g_hwnd || !GetClientRect(g_hwnd,&client) || client.right<1 || client.bottom<1) return events;
  events=(int)InterlockedExchange(&pointer_events,0) | (pointer_down ? POINTER_DOWN : 0);
  LONG pos=pointer_pos;
  int x,y,w,h; fit_image(client.right,client.bottom,480,272,&x,&y,&w,&h);
  *px=((short)LOWORD(pos)-x)*2.f/w-1; *py=1-((short)HIWORD(pos)-y)*2.f/h;
  return events;
}
#endif
