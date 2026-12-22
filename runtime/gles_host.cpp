// Android side of the OpenGL ES renderer (the DXVK-free path): EGL window, and guest-callable addresses for the COM methods.
// The EGL part comes from aziib/runefactory3special-androidport (GPLv3), android/host_android.cpp.
#include <atomic>
#include "rt.h"
#include "d3d_gl.h"
#include <EGL/egl.h>
#include <android/native_window.h>

u64 host_native_window();
void reg_d3d();

// komodo makes thunks only for names known before the game is loaded, so a pool of "d3d#N" names is reserved for the vtables
static const int SLOTS = 2048;  // every slot() call in d3d.cpp takes one, also when it replaces a default
static Shim g_slot[SLOTS];
static u64 g_addr[SLOTS];
static int g_used;
void gles_names(std::vector<std::string>& dyn) {
  for (const char* n : {"D3D11CreateDevice", "CreateDXGIFactory", "CreateDXGIFactory1", "CreateDXGIFactory2"}) dyn.push_back(n);
  for (int i = 0; i < SLOTS; i++) dyn.push_back("d3d#" + std::to_string(i));
}
u64 thunk_new(const std::string&, Shim s) {
  if (g_used >= SLOTS) fatal("out of d3d thunks");
  g_slot[g_used] = std::move(s);
  return g_addr[g_used++];
}
void reg_gles() {
  for (int i = 0; i < SLOTS; i++) raw(("d3d#" + std::to_string(i)).c_str(), [i](Ctx* c) { g_slot[i](c); });
  for (auto& m : rt_recomp().imports)
    if (m.dll == "dynamic" && m.name.rfind("d3d#", 0) == 0) g_addr[std::stoi(m.name.substr(4))] = Recomp::BASE + m.thunkRva;
  reg_d3d();
  rlog("renderer: OpenGL ES (DXVK and Vulkan are not used)");
}

// ---- screen
static EGLDisplay g_dpy; static EGLSurface g_surf;
void* glh_proc(const char* n) { return (void*)eglGetProcAddress(n); }
bool glh_open(void*) {
  ANativeWindow* w = (ANativeWindow*)host_native_window();
  if (!w) return false;
  g_dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if (!eglInitialize(g_dpy, nullptr, nullptr)) { rlog("eglInitialize: %x", eglGetError()); return false; }
  eglBindAPI(EGL_OPENGL_ES_API);
  const EGLint want[] = {EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_NONE};
  EGLConfig cf; EGLint n = 0;
  if (!eglChooseConfig(g_dpy, want, &cf, 1, &n) || !n) { rlog("no EGL format"); return false; }
  const EGLint ver[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 2, EGL_NONE};
  EGLContext ctx = eglCreateContext(g_dpy, cf, EGL_NO_CONTEXT, ver);
  if (ctx == EGL_NO_CONTEXT) { rlog("no OpenGL ES 3.2: %x", eglGetError()); return false; }
  EGLint f; eglGetConfigAttrib(g_dpy, cf, EGL_NATIVE_VISUAL_ID, &f);
  ANativeWindow_setBuffersGeometry(w, 0, 0, f);
  g_surf = eglCreateWindowSurface(g_dpy, cf, w, nullptr);
  if (g_surf == EGL_NO_SURFACE || !eglMakeCurrent(g_dpy, g_surf, g_surf, ctx)) { rlog("window cannot be used: %x", eglGetError()); return false; }
  eglSwapInterval(g_dpy, 1);
  return true;
}
void glh_size(int& w, int& h) {
  EGLint x = 0, y = 0;
  eglQuerySurface(g_dpy, g_surf, EGL_WIDTH, &x); eglQuerySurface(g_dpy, g_surf, EGL_HEIGHT, &y);
  w = x; h = y;
}
std::atomic<int> g_frames{0};  // shown by the watchdog
void glh_swap() {
  if (!eglSwapBuffers(g_dpy, g_surf)) { static int k; if (k++ < 5) rlog("swap failed: %x", eglGetError()); }
  else if (++g_frames == 1) rlog("first frame");
}
