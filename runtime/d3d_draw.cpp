// Direct3D 11 on OpenGL ES 3.2, the half that runs on the GL thread.
#include <cmath>
// Pictures are stored with the top row first, as in Direct3D: everything is drawn upside down and turned over when shown.
#include "d3d_int.h"
#define BCDEC_IMPLEMENTATION
#include "../third_party/bcdec/bcdec.h"
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <map>
#define X(P, n) PFNGL##P##PROC gl##n;
GLFN(X)
#undef X
PFNGLBUFFERSTORAGEEXTPROC glBufferStorageEXT;
PFNGLTEXTUREVIEWOESPROC glTextureViewOES;
GState G;
Tex* g_back;
int g_ubAlign = 256;
static bool g_bc, g_bc7, g_clamp;
static std::map<std::pair<u32, u32>, GLuint> g_progs;
static std::map<std::vector<u64>, GLuint> g_fbs;
static GLuint g_prog, g_fb, g_tmpFb[2], g_unitTex[64], g_unitSmp[64], g_vao0, g_nearest;
static GLenum g_unitTgt[64];
static u32 g_errs, g_draws;

void gl_check(const char* w) { for (GLenum e; (e = glGetError());) if (g_errs++ < 60) rlog("GL error %x in %s", e, w); }

Fmt fmtOf(u32 f) {
  auto F = [](GLenum i, GLenum fm, GLenum ty, int b) { Fmt r; r.in = i; r.fmt = fm; r.ty = ty; r.bpp = (u8)b; r.integer = fm == GL_RGBA_INTEGER || fm == GL_RG_INTEGER || fm == GL_RED_INTEGER; return r; };
  auto D = [&](GLenum i, GLenum fm, GLenum ty, int b, bool s) { Fmt r = F(i, fm, ty, b); r.depth = true; r.sten = s; return r; };
  auto B = [](GLenum i, int b) { Fmt r; r.in = i; r.bpp = (u8)b; r.block = 4; return r; };
  auto S = [&](GLenum i) { Fmt r = F(i, GL_RGBA, GL_UNSIGNED_BYTE, 4); r.swapRB = true; return r; };
  switch (f) {
    case 1: case 2: return F(GL_RGBA32F, GL_RGBA, GL_FLOAT, 16);
    case 3: return F(GL_RGBA32UI, GL_RGBA_INTEGER, GL_UNSIGNED_INT, 16);
    case 4: return F(GL_RGBA32I, GL_RGBA_INTEGER, GL_INT, 16);
    case 6: return F(GL_RGB32F, GL_RGB, GL_FLOAT, 12);
    case 9: case 10: return F(GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, 8);
    case 11: return F(GL_RGBA16_EXT, GL_RGBA, GL_UNSIGNED_SHORT, 8);
    case 12: return F(GL_RGBA16UI, GL_RGBA_INTEGER, GL_UNSIGNED_SHORT, 8);
    case 13: return F(GL_RGBA16_SNORM_EXT, GL_RGBA, GL_SHORT, 8);
    case 14: return F(GL_RGBA16I, GL_RGBA_INTEGER, GL_SHORT, 8);
    case 15: case 16: return F(GL_RG32F, GL_RG, GL_FLOAT, 8);
    case 17: return F(GL_RG32UI, GL_RG_INTEGER, GL_UNSIGNED_INT, 8);
    case 18: return F(GL_RG32I, GL_RG_INTEGER, GL_INT, 8);
    case 19: case 20: case 21: case 22: return D(GL_DEPTH32F_STENCIL8, GL_DEPTH_STENCIL, GL_FLOAT_32_UNSIGNED_INT_24_8_REV, 8, true);
    case 23: case 24: return F(GL_RGB10_A2, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, 4);
    case 25: return F(GL_RGB10_A2UI, GL_RGBA_INTEGER, GL_UNSIGNED_INT_2_10_10_10_REV, 4);
    case 26: return F(GL_R11F_G11F_B10F, GL_RGB, GL_UNSIGNED_INT_10F_11F_11F_REV, 4);
    case 27: case 28: return F(GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, 4);
    case 29: return F(GL_SRGB8_ALPHA8, GL_RGBA, GL_UNSIGNED_BYTE, 4);
    case 30: return F(GL_RGBA8UI, GL_RGBA_INTEGER, GL_UNSIGNED_BYTE, 4);
    case 31: return F(GL_RGBA8_SNORM, GL_RGBA, GL_BYTE, 4);
    case 32: return F(GL_RGBA8I, GL_RGBA_INTEGER, GL_BYTE, 4);
    case 33: case 34: return F(GL_RG16F, GL_RG, GL_HALF_FLOAT, 4);
    case 35: return F(GL_RG16_EXT, GL_RG, GL_UNSIGNED_SHORT, 4);
    case 36: return F(GL_RG16UI, GL_RG_INTEGER, GL_UNSIGNED_SHORT, 4);
    case 37: return F(GL_RG16_SNORM_EXT, GL_RG, GL_SHORT, 4);
    case 38: return F(GL_RG16I, GL_RG_INTEGER, GL_SHORT, 4);
    case 39: case 41: return F(GL_R32F, GL_RED, GL_FLOAT, 4);
    case 40: return D(GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT, 4, false);
    case 42: return F(GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, 4);
    case 43: return F(GL_R32I, GL_RED_INTEGER, GL_INT, 4);
    case 44: case 45: case 46: case 47: return D(GL_DEPTH24_STENCIL8, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, 4, true);
    case 48: case 49: return F(GL_RG8, GL_RG, GL_UNSIGNED_BYTE, 2);
    case 50: return F(GL_RG8UI, GL_RG_INTEGER, GL_UNSIGNED_BYTE, 2);
    case 51: return F(GL_RG8_SNORM, GL_RG, GL_BYTE, 2);
    case 53: case 54: return F(GL_R16F, GL_RED, GL_HALF_FLOAT, 2);
    case 55: return D(GL_DEPTH_COMPONENT16, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, 2, false);
    case 56: return F(GL_R16_EXT, GL_RED, GL_UNSIGNED_SHORT, 2);
    case 57: return F(GL_R16UI, GL_RED_INTEGER, GL_UNSIGNED_SHORT, 2);
    case 58: return F(GL_R16_SNORM_EXT, GL_RED, GL_SHORT, 2);
    case 59: return F(GL_R16I, GL_RED_INTEGER, GL_SHORT, 2);
    case 60: case 61: return F(GL_R8, GL_RED, GL_UNSIGNED_BYTE, 1);
    case 62: return F(GL_R8UI, GL_RED_INTEGER, GL_UNSIGNED_BYTE, 1);
    case 63: return F(GL_R8_SNORM, GL_RED, GL_BYTE, 1);
    case 65: { Fmt r = F(GL_R8, GL_RED, GL_UNSIGNED_BYTE, 1); r.alpha = true; return r; }
    case 67: return F(GL_RGB9_E5, GL_RGB, GL_UNSIGNED_INT_5_9_9_9_REV, 4);
    case 70: case 71: return B(GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, 8);
    case 72: return B(GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT, 8);
    case 73: case 74: return B(GL_COMPRESSED_RGBA_S3TC_DXT3_EXT, 16);
    case 75: return B(GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT3_EXT, 16);
    case 76: case 77: return B(GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 16);
    case 78: return B(GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT, 16);
    case 79: case 80: return B(0x8DBB, 8);
    case 82: case 83: return B(0x8DBD, 16);
    case 85: return F(GL_RGB565, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, 2);
    case 87: case 88: case 90: case 92: return S(GL_RGBA8);
    case 91: case 93: return S(GL_SRGB8_ALPHA8);
    case 95: return B(0x8E8F, 16);
    case 96: return B(0x8E8E, 16);
    case 97: case 98: return B(0x8E8C, 16);
    case 99: return B(0x8E8D, 16);
  }
  return {};
}
static bool s3(GLenum i) { return i == GL_COMPRESSED_RGBA_S3TC_DXT1_EXT || i == GL_COMPRESSED_RGBA_S3TC_DXT3_EXT || i == GL_COMPRESSED_RGBA_S3TC_DXT5_EXT; }
static bool s3s(GLenum i) { return i == GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT || i == GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT3_EXT || i == GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT; }
static bool hdr(GLenum i) { return i == 0x8E8E || i == 0x8E8F; }
static bool soft(const Fmt& f) { return f.block && !(s3(f.in) || s3s(f.in) ? g_bc : g_bc7); }
static GLenum store(const Fmt& f) { return !soft(f) ? f.in : s3s(f.in) || f.in == 0x8E8D ? GL_SRGB8_ALPHA8 : hdr(f.in) ? GL_RGBA16F : GL_RGBA8; }

void makeBuf(Buf* b) {
  if (b->own) return;
  glGenBuffers(1, &b->own); glBindBuffer(GL_COPY_WRITE_BUFFER, b->own);
  glBufferData(GL_COPY_WRITE_BUFFER, b->size, nullptr, b->usage == 1 ? GL_STATIC_DRAW : GL_DYNAMIC_DRAW);
}
static void work(GLenum tg, GLuint t) { glActiveTexture(GL_TEXTURE0 + 40); glBindTexture(tg, t); }
static void alphaOnly(GLenum tg) { glTexParameteri(tg, GL_TEXTURE_SWIZZLE_A, GL_RED); glTexParameteri(tg, GL_TEXTURE_SWIZZLE_R, GL_ZERO); }
void makeTex(Tex* t) {
  if (t->id || t->usage == 3) return;
  GLenum in = store(t->f); if (!in) { rlog("no texture format for %u", t->fmt); in = GL_RGBA8; }
  t->ms = t->samples > 1;
  static const int most = [] { GLint a = 4, b = 4, c = 4; glGetIntegerv(GL_MAX_SAMPLES, &a); glGetIntegerv(GL_MAX_COLOR_TEXTURE_SAMPLES, &b); glGetIntegerv(GL_MAX_DEPTH_TEXTURE_SAMPLES, &c); int m = std::min(a, std::min(b, c)); if (getenv("GL_PHONE")) m = std::min(m, 4); rlog("GL: up to %d samples (%d %d %d)", m, a, b, c); return m; }();
  static int seen; if (t->ms && !(seen >> t->samples & 1)) { seen |= 1 << (t->samples & 31); rlog("texture with %u samples, format %u", t->samples, t->fmt); }
  t->target = t->dim == 3 ? GL_TEXTURE_3D : t->cube ? GL_TEXTURE_CUBE_MAP : t->ms ? GL_TEXTURE_2D_MULTISAMPLE : t->layers > 1 ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D;
  glGenTextures(1, &t->id); work(t->target, t->id);
  if (t->ms) glTexStorage2DMultisample(t->target, std::min<int>(t->samples, most), in, t->w, t->h, GL_TRUE);
  else if (t->dim == 3) glTexStorage3D(t->target, t->mips, in, t->w, t->h, t->d);
  else if (t->target == GL_TEXTURE_2D_ARRAY) glTexStorage3D(t->target, t->mips, in, t->w, t->h, t->layers);
  else glTexStorage2D(t->target, t->mips, in, t->w, t->h);
  if (t->f.alpha) alphaOnly(t->target);
  gl_check("texture");
}
// software decompression for GPUs without the PC formats: 4x4 blocks to RGBA8, or RGBA16F for the HDR format
static void unpackBlocks(GLenum in, u32 bs, std::vector<u8>& o, const u8* d, u32 rp, u32 w, u32 h) {
  u32 bw = (w + 3) / 4, bh = (h + 3) / 4, ps = hdr(in) ? 8 : 4, q = bw * 4 * ps;
  std::vector<u8> x((size_t)q * bh * 4); std::atomic<u32> row{0};
  auto part = [&] {
    for (u32 y; (y = row++) < bh;) for (u32 c = 0; c < bw; c++) {
      const u8* s = d + (size_t)y * rp + c * bs; u8* p = &x[(size_t)y * 4 * q + c * 4 * ps];
      if (hdr(in)) { u16 t[48]; bcdec_bc6h_half(s, t, 12, in == 0x8E8E); for (int j = 0; j < 4; j++) for (int i = 0; i < 4; i++) { u16 v[4] = {t[j * 12 + i * 3], t[j * 12 + i * 3 + 1], t[j * 12 + i * 3 + 2], 0x3c00}; memcpy(p + j * q + i * 8, v, 8); } }
      else if (in == GL_COMPRESSED_RGBA_S3TC_DXT1_EXT || in == GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT) bcdec_bc1(s, p, q);
      else if (in == GL_COMPRESSED_RGBA_S3TC_DXT3_EXT || in == GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT3_EXT) bcdec_bc2(s, p, q);
      else if (s3(in) || s3s(in)) bcdec_bc3(s, p, q);
      else if (in == 0x8DBB || in == 0x8DBD) { u8 t[32]{}; int n = in == 0x8DBD ? 2 : 1; if (n == 2) bcdec_bc5(s, t, 8); else bcdec_bc4(s, t, 4); for (int j = 0; j < 4; j++) for (int i = 0; i < 4; i++) { u8 v[4] = {t[(j * 4 + i) * n], (u8)(n == 2 ? t[(j * 4 + i) * 2 + 1] : 0), 0, 255}; memcpy(p + j * q + i * 4, v, 4); } }
      else bcdec_bc7(s, p, q);
    }
  };
  std::vector<std::thread> th; if (bw * bh > 8192) for (int i = 0; i < 3; i++) th.emplace_back(part);
  part(); for (auto& k : th) k.join();
  o.resize((size_t)w * h * ps); for (u32 y = 0; y < h; y++) memcpy(&o[(size_t)y * w * ps], &x[(size_t)y * q], (size_t)w * ps);
}
void upload(Tex* t, u32 m, u32 layer, u32 x, u32 y, u32 z, u32 w, u32 h, u32 d, const u8* p, u32 rp, u32 sp) {
  makeTex(t); if (!t->id || !p) return;
  work(t->target, t->id); glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  bool d3 = t->target == GL_TEXTURE_3D || t->target == GL_TEXTURE_2D_ARRAY; GLenum tg = t->cube ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + layer : t->target;
  for (u32 k = 0; k < d; k++) {
    const u8* s = p + (size_t)k * sp; u32 zo = t->dim == 3 ? z + k : layer; std::vector<u8> tmp;
    auto plain = [&](GLenum fm, GLenum ty, const void* q) { if (d3) glTexSubImage3D(tg, m, x, y, zo, w, h, 1, fm, ty, q); else glTexSubImage2D(tg, m, x, y, w, h, fm, ty, q); };
    if (t->f.block) {
      u32 bw = (w + 3) / 4 * t->f.bpp, bh = (h + 3) / 4;
      if (soft(t->f)) { unpackBlocks(t->f.in, t->f.bpp, tmp, s, rp, w, h); plain(GL_RGBA, hdr(t->f.in) ? GL_HALF_FLOAT : GL_UNSIGNED_BYTE, tmp.data()); continue; }
      if (rp != bw) { tmp.resize((size_t)bw * bh); for (u32 r = 0; r < bh; r++) memcpy(&tmp[(size_t)r * bw], s + (size_t)r * rp, bw); s = tmp.data(); }
      if (d3) glCompressedTexSubImage3D(tg, m, x, y, zo, w, h, 1, t->f.in, bw * bh, s); else glCompressedTexSubImage2D(tg, m, x, y, w, h, t->f.in, bw * bh, s);
      continue;
    }
    u32 b = t->f.bpp, rl = b ? rp / b : w;
    if (t->f.swapRB || rl * b != rp) {
      tmp.resize((size_t)w * h * b);
      for (u32 r = 0; r < h; r++) { u8* q = &tmp[(size_t)r * w * b]; memcpy(q, s + (size_t)r * rp, (size_t)w * b); if (t->f.swapRB) for (u32 i = 0; i < w; i++) std::swap(q[i * 4], q[i * 4 + 2]); }
      s = tmp.data(); rl = w;
    }
    glPixelStorei(GL_UNPACK_ROW_LENGTH, rl); plain(t->f.fmt, t->f.ty, s); glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  }
  gl_check("upload");
}

// Formats that leave the kind of colour open get the one they are first used with: some phone GPUs lose what is drawn through a GL view
static bool open(u32 f) { return f == 27 || f == 90 || f == 92; }
static void decide(Tex* t, const Fmt& f, bool known) { if (!t->id && known && open(t->fmt) && (f.in == GL_RGBA8 || f.in == GL_SRGB8_ALPHA8) && f.swapRB == t->f.swapRB) t->f = f; }

// The texture seen through a view: the texture itself, or a GL view of it when the format or range differs
static GLuint viewId(View* v, GLenum& tg) {
  Tex* t = v->t; if (!t) return 0;
  decide(t, v->f, !open(v->fmt)); makeTex(t); tg = t->target;
  if (!v->made) {
    v->made = true; bool srv = v->kind == K_SRV; GLenum in = store(v->f), own = store(t->f);
    bool fm = in && in != own && !t->f.depth; GLenum vt = t->target; u32 m0 = 0, mn = t->mips, l0 = 0, ln = t->cube ? 6 : t->layers; bool need = fm;
    if (srv && !t->ms) {
      vt = v->vd == 5 ? GL_TEXTURE_2D_ARRAY : v->vd == 9 ? GL_TEXTURE_CUBE_MAP : v->vd == 8 ? GL_TEXTURE_3D : GL_TEXTURE_2D;
      m0 = v->mip; mn = std::min(v->nm, t->mips - v->mip); l0 = v->first; ln = vt == GL_TEXTURE_CUBE_MAP ? 6 : vt == GL_TEXTURE_2D || vt == GL_TEXTURE_3D ? 1 : std::min(v->n, t->layers - v->first);
      need = fm || vt != t->target || m0 || mn < t->mips || l0 || (vt == GL_TEXTURE_2D_ARRAY && ln < t->layers);
    }
    if (need && t->ms) { static int c; if (c++ < 5) rlog("multisampled texture %u needs a view as %u", t->fmt, v->fmt); }
    if (need && glTextureViewOES) {
      glGenTextures(1, &v->view); glTextureViewOES(v->view, vt, t->id, fm ? in : own, m0, mn, l0, ln); v->viewTarget = vt;
      if (glGetError()) { static int k; if (k++ < 20) rlog("texture view failed: format %u as %u, kind %u", t->fmt, v->fmt, v->vd); glDeleteTextures(1, &v->view); v->view = 0; }
      else if (v->f.alpha) { work(vt, v->view); alphaOnly(vt); }
    }
  }
  if (v->view) { tg = v->viewTarget; return v->view; }
  return t->id;
}
static void attach(GLenum at, View* v) {
  GLenum tg = 0; GLuint id = viewId(v, tg);
  if (tg == GL_TEXTURE_2D || tg == GL_TEXTURE_2D_MULTISAMPLE) glFramebufferTexture2D(GL_FRAMEBUFFER, at, tg, id, v->mip);
  else if (tg == GL_TEXTURE_CUBE_MAP) glFramebufferTexture2D(GL_FRAMEBUFFER, at, GL_TEXTURE_CUBE_MAP_POSITIVE_X + v->first, id, v->mip);
  else glFramebufferTextureLayer(GL_FRAMEBUFFER, at, id, v->mip, v->first);
}
static void bindFb(GLuint f) { if (g_fb != f) { glBindFramebuffer(GL_FRAMEBUFFER, f); g_fb = f; } }
static void useFb(View* const* rt, int n, View* ds) {
  while (n && !rt[n - 1]) n--;
  std::vector<u64> k; for (int i = 0; i < n; i++) k.push_back((u64)rt[i]); k.push_back(~0ull); k.push_back((u64)ds);
  auto it = g_fbs.find(k); if (it != g_fbs.end()) { bindFb(it->second); return; }
  GLuint f; glGenFramebuffers(1, &f); bindFb(f); GLenum db[8] = {GL_NONE};
  for (int i = 0; i < n; i++) { db[i] = rt[i] ? GL_COLOR_ATTACHMENT0 + i : GL_NONE; if (rt[i]) attach(GL_COLOR_ATTACHMENT0 + i, rt[i]); }
  glDrawBuffers(std::max(1, n), db);
  if (ds && ds->t) attach(ds->t->f.sten ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT, ds);
  GLenum s = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  if (s != GL_FRAMEBUFFER_COMPLETE) rlog("framebuffer %x: colors %d format %u depth %u", s, n, n && rt[0] ? rt[0]->fmt : 0, ds ? ds->fmt : 0);
  gl_check("framebuffer"); g_fbs[k] = f;
}
static void dropFbs(View* v) {
  for (auto it = g_fbs.begin(); it != g_fbs.end();) {
    if (std::find(it->first.begin(), it->first.end(), (u64)v) == it->first.end()) { ++it; continue; }
    if (g_fb == it->second) { glBindFramebuffer(GL_FRAMEBUFFER, 0); g_fb = 0; G.dirty |= D_FB; }
    glDeleteFramebuffers(1, &it->second); it = g_fbs.erase(it);
  }
}
static GLuint compile(GLenum t, const std::string& s) {
  GLuint id = glCreateShader(t); const char* p = s.c_str(); glShaderSource(id, 1, &p, nullptr); glCompileShader(id);
  GLint ok = 0; glGetShaderiv(id, GL_COMPILE_STATUS, &ok);
  if (!ok) { char b[2000]; GLsizei n = 0; glGetShaderInfoLog(id, 2000, &n, b); rlog("shader failed: %.*s", n, b); static int k; if (k++ < 3) rlog("%s", p); }
  return id;
}
static GLuint progOf(Shd* v, Shd* p) {
  auto k = std::make_pair(v->serial, p ? p->serial : 0u); auto it = g_progs.find(k); if (it != g_progs.end()) return it->second;
  static GLuint none = compile(GL_FRAGMENT_SHADER, "#version 320 es\nprecision highp float;\nvoid main() {}\n");
  if (!v->id) v->id = compile(GL_VERTEX_SHADER, v->s.glsl);
  if (p && !p->id) p->id = compile(GL_FRAGMENT_SHADER, p->s.glsl);
  GLuint g = glCreateProgram(); glAttachShader(g, v->id); glAttachShader(g, p ? p->id : none); glLinkProgram(g);
  GLint ok = 0; glGetProgramiv(g, GL_LINK_STATUS, &ok);
  if (!ok) { char b[2000]; GLsizei n = 0; glGetProgramInfoLog(g, 2000, &n, b); rlog("link failed: %.*s", n, b); glDeleteProgram(g); g = 0; }
  gl_check("program"); return g_progs[k] = g;
}
static GLenum cmpf(u32 f) { return GL_NEVER + (f ? f - 1 : 7); }
static GLuint makeSamp(Samp* s, bool nr) {
  GLuint id; glGenSamplers(1, &id); u32 f = s->d[0]; bool an = (f & 0x7f) == 0x55, mn = !nr && (an || f & 16), mg = !nr && (an || f & 4), mp = !nr && (an || f & 1);
  auto w = [](u32 m) -> GLint { return m == 2 ? GL_MIRRORED_REPEAT : m == 3 || m == 5 ? GL_CLAMP_TO_EDGE : m == 4 ? GL_CLAMP_TO_BORDER : GL_REPEAT; };
  glSamplerParameteri(id, GL_TEXTURE_MIN_FILTER, mn ? (mp ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR_MIPMAP_NEAREST) : (mp ? GL_NEAREST_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST));
  glSamplerParameteri(id, GL_TEXTURE_MAG_FILTER, mg ? GL_LINEAR : GL_NEAREST);
  glSamplerParameteri(id, GL_TEXTURE_WRAP_S, w(s->d[1])); glSamplerParameteri(id, GL_TEXTURE_WRAP_T, w(s->d[2])); glSamplerParameteri(id, GL_TEXTURE_WRAP_R, w(s->d[3]));
  if (f & 0x80 && !nr) { glSamplerParameteri(id, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE); glSamplerParameteri(id, GL_TEXTURE_COMPARE_FUNC, cmpf(s->d[6])); }
  float lo, hi; memcpy(&lo, &s->d[11], 4); memcpy(&hi, &s->d[12], 4);
  glSamplerParameterf(id, GL_TEXTURE_MIN_LOD, std::max(lo, -1000.f)); glSamplerParameterf(id, GL_TEXTURE_MAX_LOD, std::min(hi, 1000.f));
  if (an && s->d[5] > 1) glSamplerParameterf(id, 0x84FE, (float)std::min(s->d[5], 8u));
  if (s->d[1] == 4 || s->d[2] == 4) glSamplerParameterfv(id, GL_TEXTURE_BORDER_COLOR, (float*)&s->d[7]);
  gl_check("sampler"); return id;
}
static GLuint sampOf(Samp* s, bool depthNoCmp) { GLuint& r = depthNoCmp ? s->nearest : s->id; if (!r) r = makeSamp(s, depthNoCmp); return r; }  // ES cannot filter plain depth
static void vformat(const Elem& e) {
  Fmt f = fmtOf(e.fmt); int n = 4; GLenum t = f.ty;
  if (f.fmt == GL_RGB) n = 3; else if (f.fmt == GL_RG || f.fmt == GL_RG_INTEGER) n = 2; else if (f.fmt == GL_RED || f.fmt == GL_RED_INTEGER) n = 1;
  if (!f.fmt || f.swapRB || f.depth) rlog("vertex format %u is not handled", e.fmt);
  if (f.integer) glVertexAttribIFormat(e.loc, n, t, e.off); else glVertexAttribFormat(e.loc, n, t, t != GL_FLOAT && t != GL_HALF_FLOAT, e.off);
  glVertexAttribBinding(e.loc, e.slot); glEnableVertexAttribArray(e.loc);
}
static void blendState() {
  static const GLenum F[16] = {GL_ONE, GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR, GL_SRC_ALPHA_SATURATE, GL_ONE, GL_ONE, GL_CONSTANT_COLOR, GL_ONE_MINUS_CONSTANT_COLOR};
  static const GLenum E[6] = {GL_FUNC_ADD, GL_FUNC_ADD, GL_FUNC_SUBTRACT, GL_FUNC_REVERSE_SUBTRACT, GL_MIN, GL_MAX};
  for (int i = 0; i < 4; i++) {
    if (!G.bl) { glDisablei(GL_BLEND, i); glColorMaski(i, 1, 1, 1, 1); continue; }
    auto& r = G.bl->rt[G.bl->indep ? i : 0];
    if (r.en) { glEnablei(GL_BLEND, i); glBlendFuncSeparatei(i, F[r.s & 15], F[r.d & 15], F[r.sa & 15], F[r.da & 15]); glBlendEquationSeparatei(i, E[r.o % 6], E[r.oa % 6]); } else glDisablei(GL_BLEND, i);
    glColorMaski(i, r.mask & 1, r.mask >> 1 & 1, r.mask >> 2 & 1, r.mask >> 3 & 1);
  }
  glBlendColor(G.bf[0], G.bf[1], G.bf[2], G.bf[3]);
  if (G.bl && G.bl->a2c) glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE); else glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
}
static void depthState() {
  if (!G.dss) { glEnable(GL_DEPTH_TEST); glDepthMask(1); glDepthFunc(GL_LESS); glDisable(GL_STENCIL_TEST); return; }
  auto& s = G.dss->d;
  if (s.en) { glEnable(GL_DEPTH_TEST); glDepthFunc(cmpf(s.fn)); glDepthMask(s.wr != 0); } else glDisable(GL_DEPTH_TEST);
  if (!s.sten) { glDisable(GL_STENCIL_TEST); return; }
  static const GLenum T[9] = {GL_KEEP, GL_KEEP, GL_ZERO, GL_REPLACE, GL_INCR, GL_DECR, GL_INVERT, GL_INCR_WRAP, GL_DECR_WRAP};
  glEnable(GL_STENCIL_TEST); glStencilMask(s.wm);
  for (int k = 0; k < 2; k++) { const u32* o = k ? s.b : s.f; GLenum fc = k ? GL_BACK : GL_FRONT; glStencilFuncSeparate(fc, cmpf(o[3]), G.sref, s.rm); glStencilOpSeparate(fc, T[o[0] % 9], T[o[1] % 9], T[o[2] % 9]); }
}
static void rastState() {
  Rast::D d{3, 3, 0, 0, 0, 0, 1, 0, 0, 0}; if (G.ra) d = G.ra->d;
  if (d.cull == 1) glDisable(GL_CULL_FACE); else { glEnable(GL_CULL_FACE); glCullFace(d.cull == 2 ? GL_FRONT : GL_BACK); }
  glFrontFace(d.ccw ? GL_CW : GL_CCW);  // drawn upside down, so the direction turns round too
  if (d.bias || d.slope != 0) { glEnable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(d.slope, (float)d.bias); } else glDisable(GL_POLYGON_OFFSET_FILL);
  if (d.sci) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
  if (g_clamp) { if (!d.clip) glEnable(0x864F); else glDisable(0x864F); }
}
static void prepare() {
  u32 d = G.dirty; G.dirty = 0;
  if (d & D_FB) useFb(G.rt, 8, G.ds);
  if (d & D_PROG) { GLuint p = G.vs ? progOf(G.vs, G.ps) : 0; if (p != g_prog) { glUseProgram(p); g_prog = p; } d |= D_CB | D_TEX; }
#define CK(x) if (chk) gl_check(x)
  static const bool chk = getenv("GL_CHECK") != nullptr; CK("program state");
  if (d & D_BLEND) blendState(); CK("blend");
  if (d & D_DEPTH) depthState(); CK("depth state");
  if (d & D_RAST) rastState(); CK("raster");
  if (d & D_VP) { glViewport((int)G.vp[0], (int)G.vp[1], (int)G.vp[2], (int)G.vp[3]); glDepthRangef(G.vp[4], G.vp[5]); glScissor(G.sc[0], G.sc[1], std::max(0, G.sc[2] - G.sc[0]), std::max(0, G.sc[3] - G.sc[1])); }
  CK("viewport"); Shd* sh[2] = {G.ps, G.vs};
  if (d & D_CB) for (auto* s : sh) if (s) for (auto& c : s->s.cbs) {
    Buf* b = G.cb[s->s.stage][c.slot & 15]; if (!b) continue; u32 o = 0; GLuint id = b->gl(o); if (!id) continue;
    glBindBufferRange(GL_UNIFORM_BUFFER, s->s.stage * 16 + c.slot, id, o, b->gcur.pg ? std::max<u32>(b->size, c.size * 16) : b->size); if (chk) if (GLenum e = glGetError()) { static int k; if (k++ < 10) rlog("constant buffer error %x: slot %d stage %d id %u offset %u size %u shader wants %d", e, c.slot, s->s.stage, id, o, b->size, c.size * 16); }  // the shader may declare more than the buffer holds
  }
  if (d & D_TEX) for (auto* s : sh) if (s) for (auto& x : s->s.tex) {
    View* v = G.srv[s->s.stage][x.t & 31]; Samp* m = x.s >= 0 ? G.smp[s->s.stage][x.s & 15] : nullptr; int u = x.unit;
    GLenum tg = x.dim == 3 ? GL_TEXTURE_2D : x.dim == 5 ? GL_TEXTURE_3D : GL_TEXTURE_CUBE_MAP; GLuint id = v && v->t ? viewId(v, tg) : 0, si = m ? sampOf(m, !x.cmp && v && v->t && v->t->f.depth) : g_nearest;
    if (g_unitTex[u] != id || g_unitTgt[u] != tg) { glActiveTexture(GL_TEXTURE0 + u); glBindTexture(tg, id); g_unitTex[u] = id; g_unitTgt[u] = tg; }
    if (g_unitSmp[u] != si) { glBindSampler(u, si); g_unitSmp[u] = si; }
  }
}
static void layout(u32 startInst) {
  Lay* l = G.lay; if (!l) { glBindVertexArray(g_vao0); return; }
  if (!l->vao) { glGenVertexArrays(1, &l->vao); glBindVertexArray(l->vao); for (auto& e : l->e) { vformat(e); glVertexBindingDivisor(e.slot, e.cls ? std::max(1u, e.step) : 0); } } else glBindVertexArray(l->vao);
  u32 seen = 0;
  for (auto& e : l->e) {
    if (seen >> e.slot & 1) continue; seen |= 1u << e.slot;
    Buf* b = G.vb[e.slot]; u32 o = G.voff[e.slot], st = G.vstr[e.slot]; GLuint id = b ? b->gl(o) : 0; if (e.cls && startInst) o += st * startInst;
    if (l->vb[e.slot] != id || l->vo[e.slot] != o || l->vs[e.slot] != st) { glBindVertexBuffer(e.slot, id, o, st); l->vb[e.slot] = id; l->vo[e.slot] = o; l->vs[e.slot] = st; }
  }
}
// Test aid: how much of a picture is filled
static void probe(const char* w, Tex* t) {
  if (!t || !t->id || t->ms || t->f.depth || t->f.integer || t->dim == 3) return; GLuint f; glGenFramebuffers(1, &f); GLint old; glGetIntegerv(GL_FRAMEBUFFER_BINDING, &old); glBindFramebuffer(GL_FRAMEBUFFER, f); glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->id, 0);
  std::vector<u8> p((size_t)t->w * t->h * 4); glPixelStorei(GL_PACK_ALIGNMENT, 1); bool fl = t->f.ty != GL_UNSIGNED_BYTE; std::vector<float> q; if (fl) { q.resize(p.size()); glReadPixels(0, 0, t->w, t->h, GL_RGBA, GL_FLOAT, q.data()); for (size_t i = 0; i < p.size(); i++) p[i] = (u8)(std::max(0.f, std::min(1.f, q[i])) * 255); } else glReadPixels(0, 0, t->w, t->h, GL_RGBA, GL_UNSIGNED_BYTE, p.data());
  size_t a = 0, c = 0; for (size_t i = 0; i < p.size(); i += 4) { a += p[i + 3] > 8; c += p[i] + p[i + 1] + p[i + 2] > 24; } GLenum e = glGetError(); glBindFramebuffer(GL_FRAMEBUFFER, old); glDeleteFramebuffers(1, &f);
  rlog("  %s %p %ux%u f%u in %x: %zu with alpha, %zu with colour, error %x", w, (void*)t, t->w, t->h, t->fmt, t->f.in, a, c, e);
}
void gfx_list() { extern int g_listWish; g_listWish = 1; }
int g_listWish = 0;
static int g_list;  // 1: write down every draw of the coming frame, 2: doing it
static void listDraw(u32 n, u32 inst) {
  std::string s; char t[300]; auto tex = [&](View* v) { if (!v || !v->t) return; sprintf(t, " %p %ux%u f%u->%u m%u", (void*)v->t, v->t->w, v->t->h, v->t->fmt, v->fmt, v->t->mips); s += t; };
  for (auto* r : G.rt) if (r) { s += " RT"; tex(r); } if (G.ds) { s += " DS"; tex(G.ds); }
  for (auto& x : G.ps ? G.ps->s.tex : std::vector<DxShader::Tex>()) { sprintf(t, " | t%d", x.t); s += t; tex(G.srv[0][x.t & 31]); }
  auto* b = G.bl ? &G.bl->rt[0] : nullptr; sprintf(t, " | blend %u %u %u mask %x z %u %u st %u cull %u sci %u vp %g %g %g %g", b ? b->en : 0, b ? b->s : 0, b ? b->d : 0, b ? b->mask : 15, G.dss ? G.dss->d.en : 1, G.dss ? G.dss->d.fn : 2, G.dss ? G.dss->d.sten : 0, G.ra ? G.ra->d.cull : 3, G.ra ? G.ra->d.sci : 0, G.vp[0], G.vp[1], G.vp[2], G.vp[3]); s += t;
  rlog("draw %u: n %u x%u vs %s ps %s%s", g_draws, n, inst, G.vs->s.tag.c_str(), G.ps ? G.ps->s.tag.c_str() : "-", s.c_str());
}
void draw(u32 n, u32 first, int base, u32 inst, u32 startInst, bool idx) {
  static const GLenum T[6] = {GL_TRIANGLES, GL_POINTS, GL_LINES, GL_LINE_STRIP, GL_TRIANGLES, GL_TRIANGLE_STRIP};
  if (!G.vs || !n || !inst) return;
  static const bool chk = getenv("GL_CHECK") != nullptr; if (chk) gl_check("before draw");
  prepare(); if (!g_prog) return; if (chk) gl_check("prepare");
  layout(startInst); if (chk) gl_check("layout"); GLenum t = G.topo < 6 ? T[G.topo] : GL_TRIANGLES; g_draws++;
  if (g_list == 2) listDraw(n, inst);
  if (!idx) glDrawArraysInstanced(t, first, n, inst);
  else if (G.ib) {
    u32 o = G.ibo; GLuint id = G.ib->gl(o); bool w = G.ibf == 42, s = G.topo == 3 || G.topo == 5; glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, id);
    if (s) glEnable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
    glDrawElementsInstancedBaseVertex(t, n, w ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT, (void*)(u64)(o + first * (w ? 4 : 2)), inst, base);
    if (s) glDisable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
  }
  if (g_list == 2 && G.rt[0]) probe("after it", G.rt[0]->t);
  if (chk) { static int k; GLenum e = glGetError(); if (e && k++ < 12) { rlog("GL error %x: draw n %u first %u base %d inst %u start %u indexed %d topo %u", e, n, first, base, inst, startInst, idx, G.topo); listDraw(n, inst); if (G.lay) for (auto& x : G.lay->e) rlog("  attribute %d format %u slot %u off %u stride %u buffer %u size %u", x.loc, x.fmt, x.slot, x.off, G.vstr[x.slot], G.lay->vb[x.slot], G.vb[x.slot] ? G.vb[x.slot]->size : 0); } }
}
void dispatch(u32 x, u32 y, u32 z) {
  Shd* s = G.cs; if (!s || s->s.glsl.empty() || !x || !y || !z) return;
  if (!s->prog) {
    s->id = compile(GL_COMPUTE_SHADER, s->s.glsl); s->prog = glCreateProgram(); glAttachShader(s->prog, s->id); glLinkProgram(s->prog); GLint ok = 0; glGetProgramiv(s->prog, GL_LINK_STATUS, &ok); if (!ok) { char b[1000]; GLsizei n = 0; glGetProgramInfoLog(s->prog, 1000, &n, b); rlog("compute link failed: %.*s", n, b); }
    for (auto& b : s->s.bufs) s->off[b.bind & 15] = glGetUniformLocation(s->prog, ("off" + std::to_string(b.bind)).c_str());
  }
  if (g_prog != s->prog) { glUseProgram(s->prog); g_prog = s->prog; G.dirty |= D_PROG; }
  for (auto& c : s->s.cbs) { Buf* b = G.cb[2][c.slot & 15]; u32 o = 0; GLuint id = b ? b->gl(o) : 0; if (id) glBindBufferRange(GL_UNIFORM_BUFFER, 32 + c.slot, id, o, b->gcur.pg ? std::max<u32>(b->size, c.size * 16) : b->size); }
  for (auto& b : s->s.bufs) {
    View* v = b.write ? G.uav[b.slot & 15] : G.srv[2][b.slot & 31]; Buf* r = v && v->res && v->res->kind == K_BUF ? (Buf*)v->res : nullptr; if (!r) { static int k; if (k++ < 8) rlog("compute: buffer %d is not set", b.slot); return; }
    if (!r->gcur.pg) makeBuf(r); u32 o = 0; GLuint id = r->gl(o); glBindBufferRange(GL_SHADER_STORAGE_BUFFER, b.bind, id, o, r->size & ~3u); glUniform1i(s->off[b.bind & 15], (int)(v->raw[1] ? v->raw[2] * (b.stride ? b.stride / 4 : 1) : 0));
  }
  glDispatchCompute(x, y, z); glMemoryBarrier(GL_VERTEX_ATTRIB_ARRAY_BARRIER_BIT | GL_ELEMENT_ARRAY_BARRIER_BIT | GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT | GL_UNIFORM_BARRIER_BIT); gl_check("compute");
}
void clearView(View* v, const float* c) {
  if (g_list == 2 && v && v->t) rlog("clear %p f%u->%u to %g %g %g %g", (void*)v->t, v->t->fmt, v->fmt, c[0], c[1], c[2], c[3]);
  useFb(&v, 1, nullptr); glDisable(GL_SCISSOR_TEST); glColorMaski(0, 1, 1, 1, 1);
  if (v->f.integer) { GLint i[4] = {(int)c[0], (int)c[1], (int)c[2], (int)c[3]}; glClearBufferiv(GL_COLOR, 0, i); } else glClearBufferfv(GL_COLOR, 0, c);
  gl_check("clear"); G.dirty |= D_FB | D_BLEND | D_RAST;
}
void clearDepth(View* v, u32 fl, float d, u32 s) {
  if (!v || !v->t) return;
  useFb(nullptr, 0, v); glDisable(GL_SCISSOR_TEST); glDepthMask(1); glStencilMask(255); GLint si = (GLint)s; bool st = v->t->f.sten && fl & 2;
  if (fl & 1 && st) glClearBufferfi(GL_DEPTH_STENCIL, 0, d, si); else if (fl & 1) glClearBufferfv(GL_DEPTH, 0, &d); else if (st) glClearBufferiv(GL_STENCIL, 0, &si);
  gl_check("depth clear"); G.dirty |= D_FB | D_DEPTH | D_RAST;
}
void genMips(View* v) { if (!v) return; GLenum tg; GLuint id = viewId(v, tg); if (id) { work(tg, id); glGenerateMipmap(tg); gl_check("mips"); } }

static void peek(View& v, Tex* t, u32 mip, u32 layer) { v.t = t; v.mip = mip; v.first = layer; v.fmt = t->fmt; v.f = t->f; v.made = true; }
void copyTex(Tex* d, u32 dm, u32 dl, u32 dx, u32 dy, u32 dz, Tex* s, u32 sm, u32 sl, u32 x, u32 y, u32 z, u32 w, u32 h, u32 n) {
  if (s->usage == 3) {
    u32 rp = s->rowOf(sm), k = s->f.block ? 4 : 1; const u8* p = &s->mem[s->sub[sm + sl * s->mips]] + (size_t)z * s->sliceOf(sm) + (size_t)(y / k) * rp + (size_t)(x / k) * s->f.bpp;
    if (d->usage != 3) { upload(d, dm, dl, dx, dy, dz, w, h, n, p, rp, s->sliceOf(sm)); return; }
    u8* q = &d->mem[d->sub[dm + dl * d->mips]] + (size_t)(dy / k) * d->rowOf(dm) + (size_t)(dx / k) * d->f.bpp;
    for (u32 r = 0; r < (h + k - 1) / k; r++) memcpy(q + (size_t)r * d->rowOf(dm), p + (size_t)r * rp, (size_t)(w + k - 1) / k * s->f.bpp);
    return;
  }
  makeTex(s);
  if (d->usage == 3) {  // read back
    if (s->f.block || s->f.depth) { static int c; if (c++ < 5) rlog("read back of format %u is not handled", s->fmt); return; }
    View v(K_RTV); peek(v, s, sm, s->dim == 3 ? z : sl); bindFb(g_tmpFb[0]); attach(GL_COLOR_ATTACHMENT0, &v); glReadBuffer(GL_COLOR_ATTACHMENT0); glPixelStorei(GL_PACK_ALIGNMENT, 1);
    u32 rp = d->rowOf(dm), b = d->f.bpp; u8* p = &d->mem[d->sub[dm + dl * d->mips]] + (size_t)dy * rp + (size_t)dx * b;
    if (d->f.ty == GL_UNSIGNED_BYTE && !d->f.integer) {  // always allowed: RGBA bytes
      std::vector<u8> t((size_t)w * h * 4); glReadPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, t.data());
      for (u32 r = 0; r < h; r++) for (u32 i = 0; i < w; i++) { u8* c = &t[((size_t)r * w + i) * 4]; if (d->f.swapRB) std::swap(c[0], c[2]); memcpy(p + (size_t)r * rp + i * b, c, b); }
    } else { glPixelStorei(GL_PACK_ROW_LENGTH, rp / b); glReadPixels(x, y, w, h, d->f.fmt, d->f.ty, p); glPixelStorei(GL_PACK_ROW_LENGTH, 0); }
    gl_check("read back"); G.dirty |= D_FB; return;
  }
  decide(d, s->f, true); makeTex(d);
  if (soft(s->f) != soft(d->f) || (s->f.block != 0) != (d->f.block != 0)) { static int c; if (c++ < 5) rlog("copy between texture kinds %u and %u", s->fmt, d->fmt); return; }
  glCopyImageSubData(s->id, s->target, sm, x, y, s->dim == 3 ? z : sl, d->id, d->target, dm, dx, dy, d->dim == 3 ? dz : dl, w, h, n); gl_check("copy"); if (g_list == 2) { probe("copy from", s); probe("copy to", d); }
}
void resolveTex(Tex* d, u32 ds, Tex* s, u32 ss) {
  if (!s->id && open(s->fmt)) return;  // nothing was drawn into it yet: making it now would fix its format too early (Adreno draws nothing through an sRGB view of a multisampled texture)
  decide(s, d->f, d->id != 0); makeTex(s); decide(d, s->f, true); makeTex(d); View a(K_RTV), b(K_RTV); peek(a, s, ss % s->mips, ss / s->mips); peek(b, d, ds % d->mips, ds / d->mips);
  if (d->f.in != s->f.in) { static int c; if (c++ < 5) rlog("resolve from format %x to %x", s->f.in, d->f.in); }
  bindFb(g_tmpFb[1]); attach(GL_COLOR_ATTACHMENT0, &b); bindFb(g_tmpFb[0]); attach(GL_COLOR_ATTACHMENT0, &a);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_tmpFb[1]); glDisable(GL_SCISSOR_TEST); glBlitFramebuffer(0, 0, s->w, s->h, 0, 0, s->w, s->h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
  if (g_list == 2) { rlog("resolve %p ms %d fb %x -> %p fb %x", (void*)s, s->ms, glCheckFramebufferStatus(GL_READ_FRAMEBUFFER), (void*)d, glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER)); probe("resolved", d); }
  gl_check("resolve"); g_fb = ~0u; G.dirty |= D_FB | D_RAST;
}

static std::atomic<bool> g_shotReq{false}; static std::string g_shotName;
void gfx_shot(const char* path) { g_shotName = path; g_shotReq = true; if (strstr(path, "list")) g_list = 1; }  // raw file: width, height, RGBA rows
// A piece of the finished frame, in the game's 1920x1080 frame, for the second screen
static std::mutex g_grabM; static int g_grabWant[5]; static std::map<int, std::vector<u32>> g_grabs;
void gfx_grab(int x, int y, int w, int h, int id) { std::lock_guard<std::mutex> l(g_grabM); g_grabWant[0] = x; g_grabWant[1] = y; g_grabWant[2] = w; g_grabWant[3] = h; g_grabWant[4] = id; }
bool gfx_grabbed(int id, std::vector<u32>& px, int& w, int& h) { std::lock_guard<std::mutex> l(g_grabM); auto i = g_grabs.find(id); if (i == g_grabs.end()) return false; px = i->second; w = h = (int)std::sqrt((double)px.size()); return true; }
static void grab(int bw, int bh) {
  int q[5]; { std::lock_guard<std::mutex> l(g_grabM); memcpy(q, g_grabWant, sizeof q); g_grabWant[4] = 0; } if (!q[4]) return;
  float k = bw / 1920.f; int x = (int)(q[0] * k), y = (int)(q[1] * k), w = std::max(1, (int)(q[2] * k)), n = q[2];
  std::vector<u8> p((size_t)w * w * 4); glPixelStorei(GL_PACK_ALIGNMENT, 1); glReadPixels(x, y, w, w, GL_RGBA, GL_UNSIGNED_BYTE, p.data());
  std::vector<u32> o((size_t)n * n); for (int j = 0; j < n; j++) for (int i = 0; i < n; i++) { const u8* c = &p[((size_t)std::min(w - 1, j * w / n) * w + std::min(w - 1, i * w / n)) * 4]; o[(size_t)j * n + i] = 0xff000000u | c[0] << 16 | c[1] << 8 | c[2]; }
  std::lock_guard<std::mutex> l(g_grabM); g_grabs[q[4]] = std::move(o); while (g_grabs.size() > 400) g_grabs.erase(g_grabs.begin()); (void)bh;
}
static std::deque<std::pair<GLsync, u64>> g_fences;
void present(u64 frame) {
  int w = 0, h = 0; glh_size(w, h); if (g_back) makeTex(g_back);
  if (g_back && w > 0 && h > 0) {
    int bw = g_back->w, bh = g_back->h; View v(K_RTV); peek(v, g_back, 0, 0); bindFb(g_tmpFb[0]); attach(GL_COLOR_ATTACHMENT0, &v); glReadBuffer(GL_COLOR_ATTACHMENT0);
    if (g_shotReq.exchange(false)) {
      std::vector<u8> p((size_t)bw * bh * 4); glPixelStorei(GL_PACK_ALIGNMENT, 1); glReadPixels(0, 0, bw, bh, GL_RGBA, GL_UNSIGNED_BYTE, p.data());
      if (FILE* o = fopen(g_shotName.c_str(), "wb")) { u32 z[2] = {(u32)bw, (u32)bh}; fwrite(z, 4, 2, o); fwrite(p.data(), 1, p.size(), o); fclose(o); }
      rlog("picture %dx%d, %u draws in this frame", bw, bh, g_draws);
    }
    grab(bw, bh);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0); glDisable(GL_SCISSOR_TEST); glColorMaski(0, 1, 1, 1, 1);
    int dw = w, dh = (int)((i64)w * bh / bw); if (dh > h) dh = h, dw = (int)((i64)h * bw / bh);
    int x = (w - dw) / 2, y = (h - dh) / 2; if (x || y) { float k[4] = {0, 0, 0, 1}; glClearBufferfv(GL_COLOR, 0, k); }
    glBlitFramebuffer(0, 0, bw, bh, x, y + dh, x + dw, y, GL_COLOR_BUFFER_BIT, dw == bw && dh == bh ? GL_NEAREST : GL_LINEAR); gl_check("show");
  }
  if (g_listWish) { g_listWish = 0; g_list = 1; } if (g_list) g_list = g_list == 1 ? 2 : 0;
  glh_swap(); g_fb = ~0u; G.dirty |= D_FB | D_RAST | D_BLEND; g_draws = 0;
  g_fences.push_back({glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0), frame});
  while (!g_fences.empty()) {
    GLenum r = glClientWaitSync(g_fences.front().first, GL_SYNC_FLUSH_COMMANDS_BIT, g_fences.size() > 3 ? 1000000000 : 0); if (r == GL_TIMEOUT_EXPIRED) break;
    glDeleteSync(g_fences.front().first); g_gpuFrame = g_fences.front().second; g_fences.pop_front();
  }
}
// Runs after every command that could still use the object
void destroy(Base* b) {
  auto cut = [&](auto*& p) { if ((Base*)p == b) { p = nullptr; G.dirty = ~0u; } };
  auto tex = [&](GLuint& id) { if (!id) return; for (auto& u : g_unitTex) if (u == id) u = 0; glDeleteTextures(1, &id); id = 0; };
  Base* parent = nullptr;
  switch (b->kind) {
    case K_BUF: {
      auto* x = (Buf*)b; for (auto& s : G.cb) for (auto*& p : s) cut(p); for (auto*& p : G.vb) cut(p); cut(G.ib);
      if (x->own) glDeleteBuffers(1, &x->own); mem_retire(x->cur); break;
    }
    case K_TEX: tex(((Tex*)b)->id); if (g_back == b) g_back = nullptr; break;
    case K_SRV: case K_RTV: case K_DSV: case K_UAV: {
      auto* x = (View*)b; for (auto& s : G.srv) for (auto*& p : s) cut(p); for (auto*& p : G.rt) cut(p); cut(G.ds); for (auto*& p : G.uav) cut(p);
      if (b->kind != K_SRV) dropFbs(x); tex(x->view); parent = x->res; break;
    }
    case K_LAY: cut(G.lay); if (((Lay*)b)->vao) glDeleteVertexArrays(1, &((Lay*)b)->vao); break;
    case K_VS: case K_PS: case K_CS: case K_OSH: {
      auto* x = (Shd*)b; cut(G.vs); cut(G.ps); cut(G.cs); if (x->prog) { if (g_prog == x->prog) { glUseProgram(0); g_prog = 0; G.dirty |= D_PROG; } glDeleteProgram(x->prog); }
      for (auto it = g_progs.begin(); it != g_progs.end();) {
        if (it->first.first != x->serial && it->first.second != x->serial) { ++it; continue; }
        if (it->second && it->second == g_prog) { glUseProgram(0); g_prog = 0; G.dirty |= D_PROG; }
        glDeleteProgram(it->second); it = g_progs.erase(it);
      }
      if (x->id) glDeleteShader(x->id); break;
    }
    case K_SAMP: {
      auto* x = (Samp*)b; for (auto& s : G.smp) for (auto*& p : s) cut(p);
      for (GLuint id : {x->id, x->nearest}) if (id) { for (auto& u : g_unitSmp) if (u == id) u = 0; glDeleteSamplers(1, &id); } break;
    }
    case K_BLEND: cut(G.bl); break;
    case K_DSS: cut(G.dss); break;
    case K_RAST: cut(G.ra); break;
  }
  delete b;
  if (parent && --parent->ref == 0) destroy(parent);
}
void gl_init(void* window) {
  if (!glh_open(window)) fatal("OpenGL ES 3.2 is not available");
#define X(P, n) if (!(gl##n = (PFNGL##P##PROC)glh_proc("gl" #n))) fatal("missing gl" #n);
  GLFN(X)
#undef X
  if (getenv("GL_CHECK")) if (auto f = (PFNGLDEBUGMESSAGECALLBACKPROC)glh_proc("glDebugMessageCallback")) { glEnable(GL_DEBUG_OUTPUT); glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS); f([](GLenum, GLenum ty, GLuint, GLenum, GLsizei, const GLchar* m, const void*) { static int k; if (ty == GL_DEBUG_TYPE_ERROR && k++ < 40) rlog("GL says: %s", m); }, nullptr); }
  glBufferStorageEXT = (PFNGLBUFFERSTORAGEEXTPROC)glh_proc("glBufferStorageEXT");
  for (const char* n : {"glTextureViewOES", "glTextureViewEXT"}) if (!glTextureViewOES) glTextureViewOES = (PFNGLTEXTUREVIEWOESPROC)glh_proc(n);
  rlog("GL: %s / %s", (const char*)glGetString(GL_RENDERER), (const char*)glGetString(GL_VERSION));
  std::string ex = " "; GLint n = 0; glGetIntegerv(GL_NUM_EXTENSIONS, &n); for (int i = 0; i < n; i++) ex += std::string((const char*)glGetStringi(GL_EXTENSIONS, i)) + " ";
  auto has = [&](const char* e) { return ex.find(std::string(" ") + e + " ") != std::string::npos; };
  g_bc = has("GL_EXT_texture_compression_s3tc") && (has("GL_EXT_texture_compression_s3tc_srgb") || has("GL_NV_sRGB_formats"));
  g_bc7 = has("GL_EXT_texture_compression_bptc") && has("GL_EXT_texture_compression_rgtc"); g_clamp = has("GL_EXT_depth_clamp");
  if (getenv("GL_SOFTBC")) g_bc = g_bc7 = false;  // test what a phone GPU without the PC formats does
  rlog("GL: s3tc %d, bptc %d, depth clamp %d, texture view %d, buffer storage %d", g_bc, g_bc7, g_clamp, glTextureViewOES != nullptr, glBufferStorageEXT != nullptr);
  if (!glBufferStorageEXT) fatal("this graphics driver has no buffer storage");
  GLint a = 256; glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &a); g_ubAlign = std::max(64, a);
  glGenFramebuffers(2, g_tmpFb); glGenVertexArrays(1, &g_vao0); glGenSamplers(1, &g_nearest);
  glSamplerParameteri(g_nearest, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST); glSamplerParameteri(g_nearest, GL_TEXTURE_MAG_FILTER, GL_NEAREST); gl_check("start");
}
