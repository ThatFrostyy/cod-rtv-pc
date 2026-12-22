// Desktop OpenGL and EGL entry points, resolved only when present.
#ifdef _WIN64
#include <windows.h>
#else
#include <dlfcn.h>
static void* (*eglGetDisplay)(void*);
static int (*eglInitialize)(void*,int*,int*);
static int (*eglBindAPI)(unsigned);
static int (*eglChooseConfig)(void*,const int*,void**,int,int*);
static void* (*eglCreateContext)(void*,void*,void*,const int*);
static int (*eglMakeCurrent)(void*,void*,void*,void*);
static void* (*eglGetProcAddress)(const char*);
#endif
static const char* (*glGetString)(unsigned);
static unsigned (*glCreateShader)(unsigned);
static void (*glShaderSource)(unsigned,int,const char*const*,const int*);
static void (*glCompileShader)(unsigned);
static void (*glGetShaderiv)(unsigned,unsigned,int*);
static void (*glGetShaderInfoLog)(unsigned,int,int*,char*);
static unsigned (*glCreateProgram)(void);
static void (*glAttachShader)(unsigned,unsigned);
static void (*glLinkProgram)(unsigned);
static void (*glUseProgram)(unsigned);
static void (*glGetProgramiv)(unsigned,unsigned,int*);
static int (*glGetUniformLocation)(unsigned,const char*);
static void (*glUniform1i)(int,int);
static void (*glGenFramebuffers)(int,unsigned*);
static void (*glBindFramebuffer)(unsigned,unsigned);
static void (*glGenTextures)(int,unsigned*);
static void (*glBindTexture)(unsigned,unsigned);
static void (*glTexImage2D)(unsigned,int,int,int,int,int,unsigned,unsigned,const void*);
static void (*glTexSubImage2D)(unsigned,int,int,int,int,int,unsigned,unsigned,const void*);
static void (*glTexParameteri)(unsigned,unsigned,int);
static void (*glTexParameterf)(unsigned,unsigned,float);
static void (*glFramebufferTexture2D)(unsigned,unsigned,unsigned,unsigned,int);
static unsigned (*glCheckFramebufferStatus)(unsigned);
static void (*glBlitFramebuffer)(int,int,int,int,int,int,int,int,unsigned,unsigned);
static void (*glReadPixels)(int,int,int,int,unsigned,unsigned,void*);
static void (*glPixelStorei)(unsigned,int);
static void (*glViewport)(int,int,int,int);
static void (*glDisable)(unsigned);
static void (*glEnable)(unsigned);
static void (*glColorMask)(unsigned char,unsigned char,unsigned char,unsigned char);
static void (*glDepthRange)(double,double);
static void (*glDepthMask)(unsigned char);
static void (*glDepthFunc)(unsigned);
static void (*glBlendFuncSeparate)(unsigned,unsigned,unsigned,unsigned);
static void (*glFrontFace)(unsigned);
static void (*glEnableVertexAttribArray)(unsigned);
static void (*glVertexAttribPointer)(unsigned,int,unsigned,unsigned char,int,const void*);
static void (*glDrawArrays)(unsigned,int,int);
static void (*glClear)(unsigned);
static void (*glClearDepth)(double);
static void (*glVertexAttrib4f)(unsigned,float,float,float,float);
static void (*glDrawElements)(unsigned,int,unsigned,const void*);
static void (*glDisableVertexAttribArray)(unsigned);
static void (*glUniform4fv)(int,int,const float*);
static void (*glUniformMatrix4fv)(int,int,unsigned char,const float*);
static void (*glUniformMatrix4x3fv)(int,int,unsigned char,const float*);
static unsigned (*glGetError)(void);

static int open_gl_context(void) {
#ifdef _WIN64
  // The GE uses its own hidden DC, independent of the presentation thread.
  HMODULE lib = LoadLibraryW(L"opengl32.dll");
  if (!lib) return 0;
  HWND win = CreateWindowW(L"STATIC", L"", WS_POPUP, 0,0,1,1, NULL,NULL,NULL,NULL);
  if (!win) return 0;
  HDC dc = GetDC(win);
  PIXELFORMATDESCRIPTOR format = {0};
  format.nSize = sizeof format;
  format.nVersion = 1;
  format.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
  format.iPixelType = PFD_TYPE_RGBA;
  format.cColorBits = 32;
  int index = ChoosePixelFormat(dc, &format);
  if (!index || !SetPixelFormat(dc, index, &format)) return 0;
  HGLRC context = wglCreateContext(dc);
  extern int plat_make_current(HDC,HGLRC);
  if (!context || !plat_make_current(dc,context)) return 0;
#define GL_LOAD(fn) do { \
  PROC proc = wglGetProcAddress(#fn); \
  if ((uintptr_t)proc <= 3 || (intptr_t)proc == -1) proc = GetProcAddress(lib,#fn); \
  if (!proc) return 0; \
  fn = (void*)proc; \
} while (0)
#else
  void* lib = dlopen("libEGL.so.1", RTLD_NOW | RTLD_LOCAL);
  if (!lib) return 0;
#define EGL_LOAD(fn) if (!(fn = dlsym(lib, #fn))) return 0
#define GL_LOAD(fn) if (!(fn = eglGetProcAddress(#fn))) return 0
  EGL_LOAD(eglGetDisplay);
  EGL_LOAD(eglInitialize);
  EGL_LOAD(eglBindAPI);
  EGL_LOAD(eglChooseConfig);
  EGL_LOAD(eglCreateContext);
  EGL_LOAD(eglMakeCurrent);
  EGL_LOAD(eglGetProcAddress);
  void *display = eglGetDisplay(NULL), *config = NULL;
  // EGL_SURFACE_TYPE=PBUFFER, EGL_RENDERABLE_TYPE=OPENGL
  int count = 0, attrs[] = {0x3033, 1, 0x3040, 8, 0x3038};
  if (!display || !eglInitialize(display,NULL,NULL) || !eglBindAPI(0x30a2) ||
      !eglChooseConfig(display,attrs,&config,1,&count) || !count) return 0;
  void* context = eglCreateContext(display, config, NULL, NULL);
  if (!context || !eglMakeCurrent(display,NULL,NULL,context)) return 0;
#endif
  GL_LOAD(glGetString);
  GL_LOAD(glCreateShader);
  GL_LOAD(glShaderSource);
  GL_LOAD(glCompileShader);
  GL_LOAD(glGetShaderiv);
  GL_LOAD(glGetShaderInfoLog);
  GL_LOAD(glCreateProgram);
  GL_LOAD(glAttachShader);
  GL_LOAD(glLinkProgram);
  GL_LOAD(glUseProgram);
  GL_LOAD(glGetProgramiv);
  GL_LOAD(glGetUniformLocation);
  GL_LOAD(glUniform1i);
  GL_LOAD(glGenFramebuffers);
  GL_LOAD(glBindFramebuffer);
  GL_LOAD(glGenTextures);
  GL_LOAD(glBindTexture);
  GL_LOAD(glTexImage2D);
  GL_LOAD(glTexSubImage2D);
  GL_LOAD(glTexParameteri);
  GL_LOAD(glTexParameterf);
  GL_LOAD(glFramebufferTexture2D);
  GL_LOAD(glCheckFramebufferStatus);
  GL_LOAD(glBlitFramebuffer);
  GL_LOAD(glReadPixels);
  GL_LOAD(glPixelStorei);
  GL_LOAD(glViewport);
  GL_LOAD(glDisable);
  GL_LOAD(glEnable);
  GL_LOAD(glColorMask);
  GL_LOAD(glDepthRange);
  GL_LOAD(glDepthMask);
  GL_LOAD(glDepthFunc);
  GL_LOAD(glBlendFuncSeparate);
  GL_LOAD(glFrontFace);
  GL_LOAD(glEnableVertexAttribArray);
  GL_LOAD(glVertexAttribPointer);
  GL_LOAD(glDrawArrays);
  GL_LOAD(glClear);
  GL_LOAD(glClearDepth);
  GL_LOAD(glVertexAttrib4f);
  GL_LOAD(glDrawElements);
  GL_LOAD(glDisableVertexAttribArray);
  GL_LOAD(glUniform4fv);
  GL_LOAD(glUniformMatrix4fv);
  GL_LOAD(glUniformMatrix4x3fv);
  GL_LOAD(glGetError);
#undef EGL_LOAD
#undef GL_LOAD
  return 1;
}
