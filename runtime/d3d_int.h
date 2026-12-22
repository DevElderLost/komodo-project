// Shared inside the Direct3D layer: command stream, per-frame memory and the objects the game creates.
#pragma once
#include "rt.h"
#include "d3d_gl.h"
#include "dxbc.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <thread>

// ---- command stream: the game's calls are written down, one GL thread carries them out
struct Cmd { void (*run)(Cmd*); u32 size; };
const u32 CHUNK = 131072;
struct Chunk { std::unique_ptr<u8[]> m{new u8[CHUNK]}; u32 n = 0; };
extern std::recursive_mutex g_qm;
extern Chunk* g_cur;
void q_send();  // g_qm held
void q_flush();
void q_sync();  // waits until everything written so far has run
template <class F> void post(F&& f) {
  typedef std::decay_t<F> T;
  struct C : Cmd { T f; C(T&& g) : f(std::move(g)) {} };
  static_assert(sizeof(C) < CHUNK / 2);
  u32 z = (u32)((sizeof(C) + 15) & ~15);
  std::lock_guard<std::recursive_mutex> l(g_qm);
  if (!g_cur) g_cur = new Chunk;
  if (g_cur->n + z > CHUNK) q_send();
  C* c = new (g_cur->m.get() + g_cur->n) C(T(std::forward<F>(f)));
  c->size = z;
  c->run = [](Cmd* p) { C* q = (C*)p; q->f(); q->~C(); };
  g_cur->n += z;
  if (g_cur->n > CHUNK / 4) q_send();
}

// ---- memory for data that changes every frame: mapped once, handed out in pieces, reused when the GPU is done with the frame
struct Page { GLuint buf = 0; u8* p = nullptr; u32 size = 0, at = 0; int live = 0; };
struct Alloc { Page* pg = nullptr; u32 off = 0, size = 0; u8* ptr() const { return pg->p + off; } };
Alloc mem_alloc(u32 n);
void mem_retire(const Alloc& a);
extern std::atomic<u64> g_frame, g_gpuFrame;

// ---- objects
enum { K_DEV, K_CTX, K_BUF, K_TEX, K_SRV, K_RTV, K_DSV, K_UAV, K_LAY, K_VS, K_PS, K_CS, K_OSH, K_BLEND, K_DSS, K_RAST, K_SAMP, K_QUERY, K_FACTORY, K_ADAPTER, K_OUTPUT, K_SWAP, K_DXDEV, K_N };
extern u64* g_vt[K_N];
struct Base;
struct Face { u64* vt; Base* o; };  // what the game holds: its vtable pointer, then our object
struct Base {
  std::atomic<int> ref{1}; int kind; Face face;
  Base(int k) : kind(k), face{g_vt[k], this} {}
  virtual ~Base() {}
  u64 g() { return (u64)&face; }
};
template <class T> T* O(u64 f) { return f ? static_cast<T*>(((Face*)f)->o) : nullptr; }

struct Fmt { GLenum in = 0, fmt = 0, ty = 0; u8 bpp = 0, block = 0; bool depth = false, sten = false, swapRB = false, integer = false, alpha = false; };
Fmt fmtOf(u32 dxgi);
struct Buf : Base {
  u32 size = 0, usage = 0, bind = 0, cpu = 0, misc = 0, stride = 0;
  Alloc cur;            // game side: newest contents, for buffers that change
  std::vector<u8> mem;  // staging buffers
  GLuint own = 0; Alloc gcur;  // GL thread
  Buf() : Base(K_BUF) {}
  GLuint gl(u32& off) { if (gcur.pg) { off += gcur.off; return gcur.pg->buf; } return own; }
};
struct Tex : Base {
  u32 dim = 2, w = 1, h = 1, d = 1, mips = 1, layers = 1, fmt = 0, samples = 1, usage = 0, bind = 0, cpu = 0, misc = 0;
  Fmt f; std::vector<u8> mem; std::vector<u32> sub; bool cube = false;
  GLuint id = 0; GLenum target = GL_TEXTURE_2D; bool ms = false;  // GL thread
  Tex() : Base(K_TEX) {}
  static u32 lv(u32 v, u32 m) { return std::max(1u, v >> m); }
  u32 rowOf(u32 m) const { u32 x = lv(w, m); return f.block ? (x + 3) / 4 * f.bpp : x * f.bpp; }
  u32 rows(u32 m) const { u32 y = lv(h, m); return f.block ? (y + 3) / 4 : y; }
  u32 sliceOf(u32 m) const { return rowOf(m) * rows(m); }
};
struct View : Base {
  Base* res = nullptr; Tex* t = nullptr; u32 fmt = 0, vd = 0, mip = 0, nm = 1, first = 0, n = 1, raw[7]{}; Fmt f;
  GLuint view = 0; GLenum viewTarget = 0; bool made = false;  // GL thread
  View(int k) : Base(k) {}
};
struct Elem { int loc; u32 fmt, slot, off, cls, step; };
struct Lay : Base { std::vector<Elem> e; GLuint vao = 0, vb[16]{}; u32 vo[16]{}, vs[16]{}; Lay() : Base(K_LAY) {} };
struct Shd : Base { DxShader s; GLuint id = 0, prog = 0; GLint off[16]; u32 serial = 0; Shd(int k) : Base(k) {} };
struct Blend : Base { struct { u32 en, s, d, o, sa, da, oa; u8 mask, pad[3]; } rt[8]; u32 a2c = 0, indep = 0; Blend() : Base(K_BLEND) {} };
struct Dss : Base { struct D { u32 en, wr, fn, sten; u8 rm, wm, pad[2]; u32 f[4], b[4]; } d; Dss() : Base(K_DSS) {} };
struct Rast : Base { struct D { u32 fill, cull, ccw; int bias; float clamp, slope; u32 clip, sci, ms, aa; } d; Rast() : Base(K_RAST) {} };
struct Samp : Base { u32 d[13]; GLuint id = 0, nearest = 0; Samp() : Base(K_SAMP) {} };
struct Query : Base { u32 type = 0, misc = 0; std::atomic<bool> done{false}; Query() : Base(K_QUERY) {} };

// ---- GL thread only (d3d_draw.cpp)
enum { D_FB = 1, D_BLEND = 2, D_DEPTH = 4, D_RAST = 8, D_VP = 16, D_CB = 32, D_TEX = 64, D_PROG = 128 };
struct GState {
  Shd *vs = nullptr, *ps = nullptr, *cs = nullptr; Buf* cb[3][16]{}; View* srv[3][32]{}; View* uav[16]{}; Samp* smp[3][16]{};  // [0] pixel, [1] vertex, [2] compute
  Lay* lay = nullptr; Buf* vb[16]{}; u32 vstr[16]{}, voff[16]{}; Buf* ib = nullptr; u32 ibf = 0, ibo = 0, topo = 4;
  View* rt[8]{}; View* ds = nullptr; Blend* bl = nullptr; float bf[4]{1, 1, 1, 1}; Dss* dss = nullptr; u32 sref = 0; Rast* ra = nullptr;
  float vp[6]{0, 0, 1, 1, 0, 1}; int sc[4]{}; u32 dirty = ~0u;
};
extern GState G;
extern Tex* g_back;        // what is shown
extern int g_ubAlign;
void gl_init(void* window);
void gl_check(const char* where);
void makeBuf(Buf* b);
void makeTex(Tex* t);
void upload(Tex* t, u32 m, u32 layer, u32 x, u32 y, u32 z, u32 w, u32 h, u32 d, const u8* p, u32 rp, u32 sp);
void copyTex(Tex* d, u32 dm, u32 dl, u32 dx, u32 dy, u32 dz, Tex* s, u32 sm, u32 sl, u32 x, u32 y, u32 z, u32 w, u32 h, u32 n);
void resolveTex(Tex* d, u32 ds, Tex* s, u32 ss);
void clearView(View* v, const float* c);
void clearDepth(View* v, u32 fl, float d, u32 s);
void genMips(View* v);
void draw(u32 n, u32 first, int base, u32 inst, u32 startInst, bool idx);
void dispatch(u32 x, u32 y, u32 z);
void present(u64 frame);
void destroy(Base* b);
