// Direct3D 11 and DXGI as the game sees them. Calls are written down here and carried out in d3d_draw.cpp.
#include "d3d_int.h"
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <map>
enum : u32 { E_NOIF = 0x80004002, E_INVAL = 0x80070057, E_FAIL_ = 0x80004005, DXGI_NOTFOUND = 0x887A0002 };
u64* g_vt[K_N];

// ---- command stream
std::recursive_mutex g_qm; Chunk* g_cur;
static std::mutex g_wm; static std::condition_variable g_wc, g_dc; static std::deque<Chunk*> g_work, g_free;
static u64 g_sent, g_done; static std::thread::id g_glt; static void* g_wnd; static bool g_glok;
void q_send() {
  if (!g_cur || !g_cur->n) return;
  { std::lock_guard<std::mutex> l(g_wm); g_work.push_back(g_cur); g_sent++; g_cur = nullptr; if (!g_free.empty()) { g_cur = g_free.front(); g_free.pop_front(); } }
  if (!g_cur) g_cur = new Chunk;
  g_wc.notify_one();
}
void q_flush() { std::lock_guard<std::recursive_mutex> l(g_qm); q_send(); }
void q_sync() {
  if (std::this_thread::get_id() == g_glt) return;
  u64 t; { std::lock_guard<std::recursive_mutex> l(g_qm); q_send(); std::lock_guard<std::mutex> k(g_wm); t = g_sent; }
  std::unique_lock<std::mutex> l(g_wm); g_dc.wait(l, [&] { return g_done >= t; });
}
static void glLoop() {
  g_glt = std::this_thread::get_id(); gl_init(g_wnd); { std::lock_guard<std::mutex> l(g_wm); g_glok = true; } g_dc.notify_all();
  for (;;) {
    Chunk* c; { std::unique_lock<std::mutex> l(g_wm); g_wc.wait(l, [] { return !g_work.empty(); }); c = g_work.front(); g_work.pop_front(); }
    for (u32 i = 0; i < c->n;) { Cmd* k = (Cmd*)(c->m.get() + i); i += k->size; k->run(k); }
    c->n = 0; { std::lock_guard<std::mutex> l(g_wm); g_free.push_back(c); g_done++; } g_dc.notify_all();
  }
}
static void startGl(void* w) { static std::once_flag f; std::call_once(f, [&] { g_wnd = w; std::thread(glLoop).detach(); std::unique_lock<std::mutex> l(g_wm); g_dc.wait(l, [] { return g_glok; }); }); }

// ---- per-frame memory. g_rm is separate because the GL thread gives memory back while the game may be waiting for a new page.
std::atomic<u64> g_frame{1}, g_gpuFrame{0};
static std::vector<Page*> g_pages; static Page* g_page; static std::mutex g_pm, g_rm; static std::deque<std::pair<u64, Page*>> g_retired;
static const u32 PAGE = 4 << 20, SLACK = 65536;  // slack: a shader may declare a bigger constant buffer than the game fills
static Page* newPage(u32 z) {
  Page* p = new Page; p->size = z;
  post([p, z] {
    glGenBuffers(1, &p->buf); glBindBuffer(GL_COPY_WRITE_BUFFER, p->buf); GLbitfield f = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT_EXT | GL_MAP_COHERENT_BIT_EXT;
    glBufferStorageEXT(GL_COPY_WRITE_BUFFER, z, nullptr, f | GL_MAP_READ_BIT); p->p = (u8*)glMapBufferRange(GL_COPY_WRITE_BUFFER, 0, z, f | GL_MAP_READ_BIT); if (!p->p) fatal("no mapped buffer of %u bytes", z);
  });
  q_sync(); return p;
}
Alloc mem_alloc(u32 n) {
  std::lock_guard<std::mutex> l(g_pm);
  { std::lock_guard<std::mutex> k(g_rm); while (!g_retired.empty() && g_retired.front().first <= g_gpuFrame) { Page* p = g_retired.front().second; if (--p->live == 0 && p != g_page) p->at = 0; g_retired.pop_front(); } }
  u32 a = (u32)g_ubAlign, z = (n + a - 1) & ~(a - 1); Page* p = g_page;
  if (!p || p->at + z + SLACK > p->size) {
    p = nullptr; for (auto* q : g_pages) if (!q->live && q != g_page && z + SLACK <= q->size && (!p || q->size < p->size)) p = q;
    if (!p) { p = newPage(std::max(PAGE, z + SLACK)); g_pages.push_back(p); }
    p->at = 0; if (z + SLACK <= PAGE / 2) g_page = p;
  }
  Alloc r{p, p->at, n}; p->at += z; p->live++; return r;
}
void mem_retire(const Alloc& a) { if (!a.pg) return; std::lock_guard<std::mutex> l(g_rm); g_retired.push_back({g_frame.load(), a.pg}); }

// ---- objects
static Base *g_dev, *g_ctx, *g_fac, *g_ada, *g_out, *g_swap, *g_dxd; static Tex* g_backGame; static u32 g_bw = 1280, g_bh = 720;
struct Guid { u32 a; u16 b, c; u8 d[8]; };
static bool fixed(int k) { return k == K_DEV || k == K_CTX || k >= K_FACTORY; }
static void give(u64 out, Base* b) { *(u64*)out = b->g(); }
static void share(u64* out, Base* b) { b->ref++; *out = b->g(); }
static u32 addRef(u64 f) { return ++O<Base>(f)->ref; }
static u32 release(u64 f) {
  Base* b = O<Base>(f); int r = --b->ref; if (r > 0) return r;
  if (fixed(b->kind)) { b->ref = 1; return 0; }
  post([b] { destroy(b); }); return 0;
}
static u32 query(u64 f, Guid* id, u64* out) {
  Base *b = O<Base>(f), *r = nullptr; u32 a = id->a; bool dxgiDev = a == 0x54ec77fa || a == 0x77db970f;
  if (!a && id->d[0] == 0xC0) r = b;
  else switch (b->kind) {
    case K_DEV: r = a == 0xdb6f6ddb ? b : dxgiDev ? g_dxd : nullptr; break;
    case K_DXDEV: r = a == 0xdb6f6ddb ? g_dev : dxgiDev || a == 0xaec22fb8 ? b : nullptr; break;
    case K_CTX: if (a == 0xc0bfa96c) r = b; break;
    case K_FACTORY: if (a == 0x7b7166ec || a == 0x770aae78 || a == 0x50c83a1c || a == 0xaec22fb8) r = b; break;
    case K_ADAPTER: if (a == 0x2411e7e1 || a == 0x29038f61) r = b; break;
    case K_OUTPUT: if (a == 0xae02eedb) r = b; break;
    case K_SWAP: if (a == 0x310d36a0) r = b; break;
    case K_BUF: if (a == 0xdc8e63f3 || a == 0x48570b85) r = b; break;
    case K_TEX: if (a == 0xdc8e63f3 || a == (((Tex*)b)->dim == 3 ? 0x037e866eu : 0x6f15aaf2u)) r = b; break;
  }
  if (!r) { static std::mutex m; static std::map<u64, int> seen; std::lock_guard<std::mutex> l(m); if (!seen[(u64)b->kind << 32 | a]++) rlog("d3d: interface %08x of object kind %d is not offered", a, b->kind); *out = 0; return E_NOIF; }
  share(out, r); return 0;
}
struct SubData { const u8* p; u32 rp, sp; };
static bool changing(const Buf* b) { return b->bind & 4 || b->usage == 2; }  // constant and dynamic buffers get fresh memory for every change
static void useAlloc(Buf* b, const Alloc& a) { mem_retire(b->cur); b->cur = a; post([b, a] { b->gcur = a; G.dirty |= D_CB; }); }
static void bufWrite(Buf* b, u32 off, u32 n, const u8* p) {
  if (off >= b->size) return; n = std::min(n, b->size - off);
  if (changing(b)) { Alloc a = mem_alloc(b->size); if (n < b->size && b->cur.pg) memcpy(a.ptr(), b->cur.ptr(), b->size); memcpy(a.ptr() + off, p, n); useAlloc(b, a); return; }
  post([b, off, v = std::vector<u8>(p, p + n)] {
    if (b->usage == 3) { memcpy(&b->mem[off], v.data(), v.size()); return; }
    makeBuf(b); glBindBuffer(GL_COPY_WRITE_BUFFER, b->own); glBufferSubData(GL_COPY_WRITE_BUFFER, off, v.size(), v.data());
  });
}
static u32 createBuffer(u64, u32* d, SubData* s, u64 out) {
  if (!out) return 1;
  auto* b = new Buf; b->size = d[0]; b->usage = d[1]; b->bind = d[2]; b->cpu = d[3]; b->misc = d[4]; b->stride = d[5];
  if (b->usage == 3) b->mem.resize(b->size);
  if (s && s->p) bufWrite(b, 0, b->size, s->p); else if (changing(b)) { std::vector<u8> z(b->size); bufWrite(b, 0, b->size, z.data()); } else if (b->usage != 3) post([b] { makeBuf(b); });
  give(out, b); return 0;
}
static void texInit(Tex* t, SubData* s) {
  t->f = fmtOf(t->bind & 64 && t->fmt == 39 ? 40 : t->bind & 64 && t->fmt == 53 ? 55 : t->fmt);
  if (!t->mips) for (u32 m = std::max(std::max(t->w, t->h), t->dim == 3 ? t->d : 1); m; m >>= 1) t->mips++;
  t->cube = t->dim == 2 && t->misc & 4 && t->layers == 6;
  if (t->usage >= 2) { u32 o = 0; for (u32 l = 0; l < t->layers; l++) for (u32 m = 0; m < t->mips; m++) { t->sub.push_back(o); o += t->sliceOf(m) * (t->dim == 3 ? Tex::lv(t->d, m) : 1); } t->mem.resize(o); }
  if (!s) { u32 f = t->fmt; if (f != 27 && f != 90 && f != 92) post([t] { makeTex(t); }); return; }  // the open formats wait for their first use, see decide()
  for (u32 l = 0; l < t->layers; l++) for (u32 m = 0; m < t->mips; m++) {
    u32 i = l * t->mips + m; auto& q = s[i]; if (!q.p) continue;
    u32 dz = t->dim == 3 ? Tex::lv(t->d, m) : 1, rp = q.rp ? q.rp : t->rowOf(m), n = t->rows(m), sp = dz > 1 ? q.sp : 0;
    if (t->usage >= 2 && dz == 1) for (u32 r = 0; r < n; r++) memcpy(&t->mem[t->sub[i] + r * t->rowOf(m)], q.p + (size_t)r * rp, t->rowOf(m));
    if (t->usage == 3) continue;
    size_t z = (size_t)sp * (dz - 1) + (size_t)rp * (n - 1) + t->rowOf(m);
    post([t, m, l, dz, rp, sp, v = std::vector<u8>(q.p, q.p + z)] { upload(t, m, l, 0, 0, 0, Tex::lv(t->w, m), Tex::lv(t->h, m), dz, v.data(), rp, sp); });
  }
}
static Tex* newTex2(const u32* d, SubData* s) { auto* t = new Tex; t->w = d[0]; t->h = d[1]; t->mips = d[2]; t->layers = d[3]; t->fmt = d[4]; t->samples = d[5]; t->usage = d[7]; t->bind = d[8]; t->cpu = d[9]; t->misc = d[10]; texInit(t, s); return t; }
static u32 createTex2(u64, u32* d, SubData* s, u64 out) { if (!out) return 1; give(out, newTex2(d, s)); return 0; }
static u32 createTex3(u64, u32* d, SubData* s, u64 out) {
  if (!out) return 1;
  auto* t = new Tex; t->dim = 3; t->w = d[0]; t->h = d[1]; t->d = d[2]; t->mips = d[3]; t->fmt = d[4]; t->usage = d[5]; t->bind = d[6]; t->cpu = d[7]; t->misc = d[8]; texInit(t, s); give(out, t); return 0;
}
static u32 createView(int kind, u64 res, u32* d, u64 out) {
  if (!out) return 1; Base* r = O<Base>(res); if (!r) return E_INVAL;
  auto* v = new View(kind); v->res = r; r->ref++; Tex* t = v->t = r->kind == K_TEX ? (Tex*)r : nullptr;
  if (d) memcpy(v->raw, d, kind == K_SRV ? 24 : 20); v->fmt = d && d[0] ? d[0] : t ? t->fmt : 0; u32 vd = d ? d[1] : 0;
  if (t) {
    v->f = fmtOf(v->fmt); v->n = t->layers; v->nm = t->mips;
    if (kind == K_SRV) {
      if (!vd) vd = t->dim == 3 ? 8 : t->cube ? 9 : t->samples > 1 ? 6 : t->layers > 1 ? 5 : 4;
      if (d && vd != 6 && vd != 7) { v->mip = d[2]; v->nm = d[3]; if (vd == 5) { v->first = d[4]; v->n = d[5]; } }
      if (v->mip >= t->mips) v->mip = 0;
    } else if (d) {  // the numbers of the view kinds differ: depth views have flags in between
      const u32* q = kind == K_DSV ? d + 3 : d + 2; bool ms = kind == K_DSV ? vd == 5 || vd == 6 : vd == 6 || vd == 7, arr = kind == K_DSV ? vd == 4 : vd == 5 || vd == 8;
      if (!ms) { v->mip = q[0]; if (arr) v->first = q[1]; }
    }
    v->vd = vd;
  }
  give(out, v); return 0;
}
struct InEl { const char* n; u32 idx, fmt, slot, off, cls, step; };
static bool same(const std::string& a, const char* b) { if (a.size() != strlen(b)) return false; for (size_t i = 0; i < a.size(); i++) if (tolower((u8)a[i]) != tolower((u8)b[i])) return false; return true; }
static u32 createLayout(u64, InEl* e, u32 n, const u8* c, u64 len, u64 out) {
  if (!out) return 1;
  DxShader s; dxbc_translate(c, len, s); if (s.in.empty() && n) rlog("input layout without a signature");  // may be a signature alone, without code
  auto* l = new Lay; u32 at[16]{};
  for (u32 i = 0; i < n; i++) {
    auto& x = e[i]; u32 sl = x.slot & 15, o = x.off == 0xffffffffu ? (at[sl] + 3) & ~3u : x.off; at[sl] = o + fmtOf(x.fmt).bpp;
    for (auto& k : s.in) if (k.index == x.idx && same(k.name, x.n)) { l->e.push_back({(int)k.reg, x.fmt, sl, o, x.cls, x.step}); break; }
  }
  give(out, l); return 0;
}
static u32 createShader(int k, const u8* c, u64 n, u64 out) {
  if (!out) return 1;
  static std::atomic<u32> q{0}; auto* s = new Shd(k); s->serial = ++q;
  { u64 h = 14695981039346656037ull; for (u64 i = 0; i < n; i++) h = (h ^ c[i]) * 1099511628211ull; char t[20]; sprintf(t, "%016llx", (unsigned long long)h); s->s.tag = t; }
  if (const char* dir = getenv("DX_DUMP")) { std::string f = std::string(dir) + "/" + s->s.tag + ".dxbc"; if (FILE* o = fopen(f.c_str(), "wb")) { fwrite(c, 1, n, o); fclose(o); } }
  if (k != K_OSH && !dxbc_translate(c, n, s->s)) {
    rlog("shader not translated: %s", s->s.err.c_str()); static std::atomic<int> z{0};
    if (FILE* f = fopen((cfg.saveDir + "/bad" + std::to_string(z++) + ".dxbc").c_str(), "wb")) { fwrite(c, 1, n, f); fclose(f); }
  }
  give(out, s); return 0;
}
static u32 support(u32 f) {
  Fmt x = fmtOf(f); if (!x.in) return 0;
  u32 r = 0x20 | 0x100 | 0x200 | 0x1000 | 0x800000 | 0x1000000;  // 2D texture, sampling, mips
  if (x.depth) return r | 0x400 | 0x10000 | 0x200000;
  if (x.block) return r | 0x40 | 0x80;
  r |= 2 | 0x40 | 0x80 | 0x2000 | 0x4000 | 0x8000 | 0x40000 | 0x200000 | 0x400000;  // vertex buffer, 3D, cube, target, blend, multisample
  if (x.integer) r &= ~0x8200u;
  if (f == 42 || f == 57) r |= 4;
  if (f == 10 || f == 24 || f == 28 || f == 29 || f == 87 || f == 91) r |= 0x80000;
  if (f == 39 || f == 44 || f == 53 || f == 19) r |= 0x10000;
  if (f == 41 || f == 56) r |= 0x400;
  if (f == 67) r &= ~0xC002u;
  return r;
}
struct Mapped { void* p; u32 rp, dp; };
static u32 mapRes(u64, u64 res, u32 sub, u32 type, u32, Mapped* m) {
  Base* r = O<Base>(res);
  if (r->kind == K_BUF) {
    auto* b = (Buf*)r; m->rp = m->dp = b->size;
    if (b->usage == 3) { q_sync(); m->p = b->mem.data(); return 0; }
    if (!changing(b)) { rlog("map of a buffer that is not mappable"); return E_INVAL; }
    if (type == 4 || !b->cur.pg) useAlloc(b, mem_alloc(b->size));
    m->p = b->cur.ptr(); return 0;
  }
  auto* t = (Tex*)r; if (t->mem.empty()) { rlog("map of a texture that is not mappable, usage %u", t->usage); return E_INVAL; }
  if (t->usage == 3) q_sync();
  m->p = &t->mem[t->sub[sub]]; m->rp = t->rowOf(sub % t->mips); m->dp = t->sliceOf(sub % t->mips); return 0;
}
static void unmapRes(u64, u64 res, u32 sub) {
  Base* r = O<Base>(res); if (r->kind != K_TEX) return; auto* t = (Tex*)r; if (t->usage != 2) return;
  u32 m = sub % t->mips, l = sub / t->mips, dz = t->dim == 3 ? Tex::lv(t->d, m) : 1; const u8* p = &t->mem[t->sub[sub]];
  post([t, m, l, dz, v = std::vector<u8>(p, p + (size_t)t->sliceOf(m) * dz)] { upload(t, m, l, 0, 0, 0, Tex::lv(t->w, m), Tex::lv(t->h, m), dz, v.data(), t->rowOf(m), t->sliceOf(m)); });
}
static void update(u64, u64 dst, u32 sub, u32* box, const u8* p, u32 rp, u32 sp) {
  Base* r = O<Base>(dst); if (r->kind == K_BUF) { auto* b = (Buf*)r; bufWrite(b, box ? box[0] : 0, box ? box[3] - box[0] : b->size, p); return; }
  auto* t = (Tex*)r; u32 m = sub % t->mips, l = sub / t->mips, x = 0, y = 0, z = 0, w = Tex::lv(t->w, m), h = Tex::lv(t->h, m), d = t->dim == 3 ? Tex::lv(t->d, m) : 1;
  if (box) { x = box[0]; y = box[1]; z = box[2]; w = box[3] - x; h = box[4] - y; d = box[5] - z; } if (!w || !h || !d) return;
  u32 k = t->f.block ? 4 : 1, rows = (h + k - 1) / k, row = (w + k - 1) / k * t->f.bpp; size_t n = (size_t)sp * (d - 1) + (size_t)rp * (rows - 1) + row;
  post([=, v = std::vector<u8>(p, p + n)] { upload(t, m, l, x, y, z, w, h, d, v.data(), rp, sp); });
}
static void gpuBufCopy(Buf* d, u32 dx, Buf* s, u32 o, u32 n) {  // GL thread
  u32 w = dx, q = o;
  if (s->usage == 3) { if (d->usage == 3) { memcpy(&d->mem[dx], &s->mem[o], n); return; } makeBuf(d); glBindBuffer(GL_COPY_WRITE_BUFFER, d->gl(w)); glBufferSubData(GL_COPY_WRITE_BUFFER, w, n, &s->mem[o]); }
  else {
    makeBuf(s); glBindBuffer(GL_COPY_READ_BUFFER, s->gl(q));
    if (d->usage == 3) { if (void* p = glMapBufferRange(GL_COPY_READ_BUFFER, q, n, GL_MAP_READ_BIT)) { memcpy(&d->mem[dx], p, n); glUnmapBuffer(GL_COPY_READ_BUFFER); } }
    else { makeBuf(d); glBindBuffer(GL_COPY_WRITE_BUFFER, d->gl(w)); glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, q, w, n); }
  }
  gl_check("buffer copy");
}
static void copyRegion(u64, u64 dst, u32 ds, u32 dx, u32 dy, u32 dz, u64 src, u32 ss, u32* box) {
  Base *a = O<Base>(dst), *b = O<Base>(src); if (!a || !b) return;
  if (a->kind == K_BUF) {
    auto *d = (Buf*)a, *s = (Buf*)b; u32 o = box ? box[0] : 0, n = box ? box[3] - box[0] : std::min(s->size, d->size);
    if (s->cur.pg) bufWrite(d, dx, n, s->cur.ptr() + o); else post([=] { gpuBufCopy(d, dx, s, o, n); });
    return;
  }
  auto *d = (Tex*)a, *s = (Tex*)b; u32 sm = ss % s->mips, sl = ss / s->mips, dm = ds % d->mips, dl = ds / d->mips, x = 0, y = 0, z = 0, w = Tex::lv(s->w, sm), h = Tex::lv(s->h, sm), n = s->dim == 3 ? Tex::lv(s->d, sm) : 1;
  if (box) { x = box[0]; y = box[1]; z = box[2]; w = box[3] - x; h = box[4] - y; n = box[5] - z; }
  post([=] { copyTex(d, dm, dl, dx, dy, dz, s, sm, sl, x, y, z, w, h, n); });
}
static void copyRes(u64 c, u64 dst, u64 src) {
  Base* a = O<Base>(dst); if (!a) return; u32 n = a->kind == K_BUF ? 1 : ((Tex*)a)->mips * ((Tex*)a)->layers;
  for (u32 i = 0; i < n; i++) copyRegion(c, dst, i, 0, 0, 0, src, i, nullptr);
}
// ---- state
template <class T, size_t N> static void bind(T* (GState::*f)[3][N], int st, u32 s, u32 n, u64* v, u32 bit) {
  for (u32 i = 0; i < n && s + i < N; i++) { T* x = v ? O<T>(v[i]) : nullptr; post([=] { (G.*f)[st][s + i] = x; G.dirty |= bit; }); }
}
static void setRts(u32 n, u64* r, u64 d) {
  struct { View* v[8]; } k{}; for (u32 i = 0; i < n && i < 8; i++) k.v[i] = r ? O<View>(r[i]) : nullptr;
  View* z = O<View>(d); post([=] { memcpy(G.rt, k.v, sizeof k.v); G.ds = z; G.dirty |= D_FB; });
}
static u32 getData(u64, u64 q, void* p, u32 n, u32 fl) {
  auto* x = O<Query>(q); if (!x->done && !(fl & 1)) q_flush(); if (!x->done) return 1;
  if (p) {
    memset(p, 0, n);
    if (x->type == 0 && n >= 4) *(u32*)p = 1;
    if (x->type == 1 && n >= 8) *(u64*)p = 1;
    if (x->type == 2 && n >= 8) *(u64*)p = (u64)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (x->type == 3 && n >= 12) *(u64*)p = 1000000000;
  }
  return 0;
}
static int g_queued;  // frames handed over and not shown yet, under g_wm
static u32 doPresent(u64, u32, u32) {
  u64 f = g_frame++; { std::lock_guard<std::mutex> l(g_wm); g_queued++; }
  post([f] { present(f); { std::lock_guard<std::mutex> l(g_wm); g_queued--; } g_dc.notify_all(); }); q_flush();
  std::unique_lock<std::mutex> l(g_wm); g_dc.wait(l, [] { return g_queued < 2; }); return 0;
}
static void backBuffer(u32 w, u32 h, u32 fmt) {
  if (w) g_bw = w; if (h) g_bh = h; u32 d[11] = {g_bw, g_bh, 1, 1, fmt ? fmt : 28, 1, 0, 0, 40, 0, 0};
  Tex *t = newTex2(d, nullptr), *old = g_backGame; g_backGame = t; post([t] { g_back = t; }); if (old) release(old->g()); rlog("back buffer %ux%u format %u", g_bw, g_bh, d[4]);
}
static u32 makeSwap(u32 w, u32 h, u32 fmt, u64 wnd, u64* out) { startGl((void*)wnd); backBuffer(w, h, fmt); share(out, g_swap); return 0; }
static void adapterDesc(u8* d, bool one) {
  memset(d, 0, one ? 312 : 304); const char* n = "OpenGL ES"; for (int i = 0; n[i]; i++) ((u16*)d)[i] = n[i];
  u32* q = (u32*)(d + 256); q[0] = 0x5143; q[1] = 1; u64* m = (u64*)(d + 272); m[0] = 2048ull << 20; m[2] = 4096ull << 20; *(u32*)(d + 296) = 1;
}
static void slot(int k, int i, Shim f) { g_vt[k][i] = thunk_new("d3d " + std::to_string(k) + ":" + std::to_string(i), std::move(f)); }
#define M(k, i, ...) slot(k, i, mk(+__VA_ARGS__))
static void buildDevice() {
  M(K_DEV, 3, createBuffer); M(K_DEV, 5, createTex2); M(K_DEV, 6, createTex3); M(K_DEV, 11, createLayout);
  M(K_DEV, 4, [](u64, u32*, SubData*, u64) -> u32 { rlog("1D textures are not handled"); return E_FAIL_; });
  M(K_DEV, 7, [](u64, u64 r, u32* d, u64 o) { return createView(K_SRV, r, d, o); });
  M(K_DEV, 8, [](u64, u64 r, u32* d, u64 o) { return createView(K_UAV, r, d, o); });
  M(K_DEV, 9, [](u64, u64 r, u32* d, u64 o) { return createView(K_RTV, r, d, o); });
  M(K_DEV, 10, [](u64, u64 r, u32* d, u64 o) { return createView(K_DSV, r, d, o); });
  M(K_DEV, 12, [](u64, u8* c, u64 n, u64, u64 o) { return createShader(K_VS, c, n, o); });
  M(K_DEV, 15, [](u64, u8* c, u64 n, u64, u64 o) { return createShader(K_PS, c, n, o); });
  M(K_DEV, 18, [](u64, u8* c, u64 n, u64, u64 o) { return createShader(K_CS, c, n, o); });
  for (int i : {13, 16, 17}) M(K_DEV, i, [](u64, u8* c, u64 n, u64, u64 o) { rlog("geometry and tessellation shaders are not handled"); return createShader(K_OSH, c, n, o); });
  M(K_DEV, 20, [](u64, u32* d, u64 o) -> u32 { if (!o) return 1; auto* b = new Blend; b->a2c = d[0]; b->indep = d[1]; memcpy(b->rt, d + 2, sizeof b->rt); give(o, b); return 0; });
  M(K_DEV, 21, [](u64, u32* d, u64 o) -> u32 { if (!o) return 1; auto* b = new Dss; memcpy(&b->d, d, sizeof b->d); give(o, b); return 0; });
  M(K_DEV, 22, [](u64, u32* d, u64 o) -> u32 { if (!o) return 1; auto* b = new Rast; memcpy(&b->d, d, sizeof b->d); give(o, b); return 0; });
  M(K_DEV, 23, [](u64, u32* d, u64 o) -> u32 { if (!o) return 1; auto* b = new Samp; memcpy(b->d, d, sizeof b->d); give(o, b); return 0; });
  M(K_DEV, 24, [](u64, u32* d, u64 o) -> u32 { if (d[0] > 3) return E_INVAL; if (!o) return 1; auto* q = new Query; q->type = d[0]; q->misc = d[1]; give(o, q); return 0; });
  M(K_DEV, 27, [](u64, u32, u64* o) -> u32 { rlog("deferred context refused"); *o = 0; return E_FAIL_; });
  M(K_DEV, 29, [](u64, u32 f, u32* s) -> u32 { *s = support(f); return *s ? 0 : E_FAIL_; });
  M(K_DEV, 30, [](u64, u32 f, u32 n, u32* q) -> u32 { Fmt x = fmtOf(f); *q = (n == 1 || n == 2 || n == 4) && x.in && !x.block && !x.integer ? 1 : 0; return 0; });
  M(K_DEV, 33, [](u64, u32 f, u32* d, u32 n) -> u32 { u32 in = n >= 4 ? d[0] : 0; memset(d, 0, n); if (f == 2 && n >= 8) d[0] = in; else { static int k; if (k++ < 12) rlog("d3d feature %u asked (%u bytes)", f, n); } return f > 5 ? E_INVAL : 0; });
  M(K_DEV, 34, [](u64, u64, u32* n, void*) -> u32 { if (n) *n = 0; return DXGI_NOTFOUND; }); M(K_DEV, 35, [](u64, u64, u32, void*) -> u32 { return 0; }); M(K_DEV, 36, [](u64, u64, u64) -> u32 { return 0; });
  M(K_DEV, 37, [](u64) -> u32 { return 0xb000; }); for (int i : {38, 39, 42}) M(K_DEV, i, [](u64) -> u32 { return 0; });
  M(K_DEV, 40, [](u64, u64* o) { share(o, g_ctx); }); M(K_DEV, 41, [](u64, u32) -> u32 { return 0; });
}
static void buildObjects() {
  M(K_BUF, 7, [](u64, u32* t) { *t = 1; }); M(K_TEX, 7, [](u64 f, u32* t) { *t = O<Tex>(f)->dim + 1; });
  for (int k : {K_BUF, K_TEX}) { M(k, 8, [](u64, u32) {}); M(k, 9, [](u64) -> u32 { return 0; }); }
  M(K_BUF, 10, [](u64 f, u32* d) { auto* b = O<Buf>(f); u32 v[6] = {b->size, b->usage, b->bind, b->cpu, b->misc, b->stride}; memcpy(d, v, 24); });
  M(K_TEX, 10, [](u64 f, u32* d) {
    auto* t = O<Tex>(f);
    if (t->dim == 3) { u32 v[9] = {t->w, t->h, t->d, t->mips, t->fmt, t->usage, t->bind, t->cpu, t->misc}; memcpy(d, v, 36); }
    else { u32 v[11] = {t->w, t->h, t->mips, t->layers, t->fmt, t->samples, 0, t->usage, t->bind, t->cpu, t->misc}; memcpy(d, v, 44); }
  });
  for (int k : {K_SRV, K_RTV, K_DSV, K_UAV}) { M(k, 7, [](u64 f, u64* o) { share(o, O<View>(f)->res); }); M(k, 8, [](u64 f, u32* d) { auto* v = O<View>(f); memcpy(d, v->raw, v->kind == K_SRV ? 24 : 20); d[0] = v->fmt; d[1] = v->vd; }); }
  M(K_QUERY, 7, [](u64 f) -> u32 { static const u32 z[4] = {4, 8, 8, 16}; return z[O<Query>(f)->type & 3]; });
}
static void buildContext() {
  for (int i : {22, 23, 30, 31, 32, 37, 49, 51, 52, 55, 59, 60, 61, 62, 63, 64, 65, 66}) slot(K_CTX, i, [](Ctx* c) { c->gpr[0] = 0; });  // stages and extras the game's picture does not use
  M(K_CTX, 41, [](u64, u32 x, u32 y, u32 z) { post([=] { dispatch(x, y, z); }); }); slot(K_CTX, 42, [](Ctx*) { static int k; if (k++ < 5) rlog("indirect compute work is not carried out"); });
  M(K_CTX, 67, [](u64, u32 s, u32 n, u64* b) { bind(&GState::srv, 2, s, n, b, 0); }); M(K_CTX, 70, [](u64, u32 s, u32 n, u64* b) { bind(&GState::smp, 2, s, n, b, 0); }); M(K_CTX, 71, [](u64, u32 s, u32 n, u64* b) { bind(&GState::cb, 2, s, n, b, 0); });
  M(K_CTX, 68, [](u64, u32 s, u32 n, u64* b, u32*) { for (u32 i = 0; i < n && s + i < 16; i++) { View* x = b ? O<View>(b[i]) : nullptr; u32 k = s + i; post([=] { G.uav[k] = x; }); } });
  M(K_CTX, 69, [](u64, u64 s, u64, u32) { Shd* x = O<Shd>(s); post([=] { G.cs = x; }); });
  M(K_CTX, 7, [](u64, u32 s, u32 n, u64* b) { bind(&GState::cb, 1, s, n, b, D_CB); }); M(K_CTX, 16, [](u64, u32 s, u32 n, u64* b) { bind(&GState::cb, 0, s, n, b, D_CB); });
  M(K_CTX, 8, [](u64, u32 s, u32 n, u64* b) { bind(&GState::srv, 0, s, n, b, D_TEX); }); M(K_CTX, 25, [](u64, u32 s, u32 n, u64* b) { bind(&GState::srv, 1, s, n, b, D_TEX); });
  M(K_CTX, 10, [](u64, u32 s, u32 n, u64* b) { bind(&GState::smp, 0, s, n, b, D_TEX); }); M(K_CTX, 26, [](u64, u32 s, u32 n, u64* b) { bind(&GState::smp, 1, s, n, b, D_TEX); });
  M(K_CTX, 9, [](u64, u64 s, u64, u32) { Shd* x = O<Shd>(s); post([=] { if (G.ps != x) { G.ps = x; G.dirty |= D_PROG; } }); });
  M(K_CTX, 11, [](u64, u64 s, u64, u32) { Shd* x = O<Shd>(s); post([=] { if (G.vs != x) { G.vs = x; G.dirty |= D_PROG; } }); });
  M(K_CTX, 12, [](u64, u32 n, u32 f, int b) { post([=] { draw(n, f, b, 1, 0, true); }); });
  M(K_CTX, 13, [](u64, u32 n, u32 f) { post([=] { draw(n, f, 0, 1, 0, false); }); });
  M(K_CTX, 20, [](u64, u32 n, u32 i, u32 f, int b, u32 s) { post([=] { draw(n, f, b, i, s, true); }); });
  M(K_CTX, 21, [](u64, u32 n, u32 i, u32 f, u32 s) { post([=] { draw(n, f, 0, i, s, false); }); });
  M(K_CTX, 14, mapRes); M(K_CTX, 15, unmapRes); M(K_CTX, 46, copyRegion); M(K_CTX, 47, copyRes); M(K_CTX, 48, update);
  M(K_CTX, 17, [](u64, u64 l) { Lay* x = O<Lay>(l); post([=] { G.lay = x; }); });
  M(K_CTX, 18, [](u64, u32 s, u32 n, u64* b, u32* st, u32* of) { for (u32 i = 0; i < n && s + i < 16; i++) { Buf* x = b ? O<Buf>(b[i]) : nullptr; u32 a = st ? st[i] : 0, o = of ? of[i] : 0, k = s + i; post([=] { G.vb[k] = x; G.vstr[k] = a; G.voff[k] = o; }); } });
  M(K_CTX, 19, [](u64, u64 b, u32 f, u32 o) { Buf* x = O<Buf>(b); post([=] { G.ib = x; G.ibf = f; G.ibo = o; }); });
  M(K_CTX, 24, [](u64, u32 t) { post([=] { G.topo = t; }); });
  M(K_CTX, 27, [](u64, u64) {}); M(K_CTX, 29, getData);
  M(K_CTX, 28, [](u64, u64 q) { auto* x = O<Query>(q); x->done = false; post([=] { x->done = true; }); });
  M(K_CTX, 33, [](u64, u32 n, u64* r, u64 d) { setRts(n, r, d); }); M(K_CTX, 34, [](u64, u32 n, u64* r, u64 d, u32, u32, u64, u64) { if (n != 0xffffffffu) setRts(n, r, d); });
  M(K_CTX, 35, [](u64, u64 b, float* f, u32) { Blend* x = O<Blend>(b); struct { float v[4]; } k{{1, 1, 1, 1}}; if (f) memcpy(&k, f, 16); post([=] { G.bl = x; memcpy(G.bf, k.v, 16); G.dirty |= D_BLEND; }); });
  M(K_CTX, 36, [](u64, u64 s, u32 r) { Dss* x = O<Dss>(s); post([=] { G.dss = x; G.sref = r; G.dirty |= D_DEPTH; }); });
  M(K_CTX, 43, [](u64, u64 s) { Rast* x = O<Rast>(s); post([=] { G.ra = x; G.dirty |= D_RAST; }); });
  M(K_CTX, 44, [](u64, u32 n, float* v) { if (!n) return; struct { float f[6]; } k; memcpy(&k, v, 24); post([=] { memcpy(G.vp, k.f, 24); G.dirty |= D_VP; }); });
  M(K_CTX, 45, [](u64, u32 n, int* r) { if (!n) return; struct { int f[4]; } k; memcpy(&k, r, 16); post([=] { memcpy(G.sc, k.f, 16); G.dirty |= D_VP; }); });
  M(K_CTX, 50, [](u64, u64 v, float* c) { View* x = O<View>(v); struct { float f[4]; } k; memcpy(&k, c, 16); if (x && x->t) post([=] { clearView(x, k.f); }); });
  M(K_CTX, 53, [](u64, u64 v, u32 f, float d, u32 s) { View* x = O<View>(v); post([=] { clearDepth(x, f, d, s & 255); }); });
  M(K_CTX, 54, [](u64, u64 v) { View* x = O<View>(v); post([=] { genMips(x); }); });
  M(K_CTX, 57, [](u64, u64 d, u32 ds, u64 s, u32 ss, u32) { Tex *a = O<Tex>(d), *b = O<Tex>(s); post([=] { resolveTex(a, ds, b, ss); }); });
  M(K_CTX, 110, [](u64) { post([] { G = GState{}; }); }); M(K_CTX, 111, [](u64) { q_flush(); }); M(K_CTX, 112, [](u64) -> u32 { return 0; }); M(K_CTX, 113, [](u64) -> u32 { return 0; });
}
static void buildDxgi() {
  for (int i : {7, 12}) M(K_FACTORY, i, [](u64, u32 n, u64* o) -> u32 { if (n) { *o = 0; return DXGI_NOTFOUND; } share(o, g_ada); return 0; });
  M(K_FACTORY, 8, [](u64, u64, u32) -> u32 { return 0; }); M(K_FACTORY, 9, [](u64, u64* w) -> u32 { *w = (u64)g_wnd; return 0; }); M(K_FACTORY, 13, [](u64) -> u32 { return 1; }); M(K_FACTORY, 14, [](u64) -> u32 { return 0; });
  M(K_FACTORY, 10, [](u64, u64, u32* d, u64* o) -> u32 { return makeSwap(d[0], d[1], d[4], *(u64*)((u8*)d + 48), o); });  // DXGI_SWAP_CHAIN_DESC
  M(K_FACTORY, 15, [](u64, u64, u64 w, u32* d, u64, u64, u64* o) -> u32 { return makeSwap(d[0], d[1], d[2], w, o); });         // DXGI_SWAP_CHAIN_DESC1
  M(K_ADAPTER, 7, [](u64, u32 i, u64* o) -> u32 { if (i) { *o = 0; return DXGI_NOTFOUND; } share(o, g_out); return 0; });
  M(K_ADAPTER, 8, [](u64, u8* d) -> u32 { adapterDesc(d, false); return 0; }); M(K_ADAPTER, 10, [](u64, u8* d) -> u32 { adapterDesc(d, true); return 0; }); M(K_ADAPTER, 9, [](u64, u64, u64* v) -> u32 { if (v) *v = 1ull << 48; return 0; });
  M(K_OUTPUT, 7, [](u64, u8* d) -> u32 { memset(d, 0, 96); const char* n = "\\\\.\\DISPLAY1"; for (int i = 0; n[i]; i++) ((u16*)d)[i] = n[i]; int* r = (int*)(d + 64); r[2] = 1920; r[3] = 1080; r[4] = 1; r[5] = 1; return 0; });
  M(K_OUTPUT, 8, [](u64, u32 f, u32, u32* n, u32* d) -> u32 { static const u32 R[3][2] = {{1280, 720}, {1600, 900}, {1920, 1080}}; if (d) for (u32 i = 0; i < *n && i < 3; i++) { u32 v[7] = {R[i][0], R[i][1], 60, 1, f, 1, 0}; memcpy(d + i * 7, v, 28); } *n = 3; return 0; });
  M(K_OUTPUT, 9, [](u64, u32* a, u32* b, u64) -> u32 { memcpy(b, a, 28); if (!b[2]) { b[2] = 60; b[3] = 1; } return 0; });
  M(K_OUTPUT, 10, [](u64) -> u32 { std::this_thread::sleep_for(std::chrono::milliseconds(8)); return 0; });
  M(K_DXDEV, 7, [](u64, u64* o) -> u32 { share(o, g_ada); return 0; }); M(K_DXDEV, 10, [](u64, int) -> u32 { return 0; }); M(K_DXDEV, 12, [](u64, u32) -> u32 { return 0; }); M(K_DXDEV, 13, [](u64, u32* n) -> u32 { *n = 2; return 0; });
  M(K_SWAP, 7, [](u64, Guid*, u64* o) -> u32 { share(o, g_dev); return 0; }); M(K_SWAP, 8, doPresent); M(K_SWAP, 9, [](u64, u32, Guid*, u64* o) -> u32 { share(o, g_backGame); return 0; });
  M(K_SWAP, 10, [](u64, u32, u64) -> u32 { return 0; }); M(K_SWAP, 11, [](u64, u32* f, u64* o) -> u32 { if (f) *f = 0; if (o) *o = 0; return 0; });
  M(K_SWAP, 12, [](u64, u32* d) -> u32 { memset(d, 0, 72); d[0] = g_bw; d[1] = g_bh; d[2] = 60; d[3] = 1; d[4] = 28; d[7] = 1; d[9] = 0x20; d[10] = 2; *(u64*)((u8*)d + 48) = (u64)g_wnd; d[14] = 1; return 0; });
  M(K_SWAP, 16, [](u64, u64) -> u32 { return 0x887A000B; });  // no frame statistics
  M(K_SWAP, 13, [](u64, u32, u32 w, u32 h, u32 f, u32) -> u32 { backBuffer(w, h, f); return 0; }); M(K_SWAP, 14, [](u64, u64) -> u32 { return 0; }); M(K_SWAP, 15, [](u64, u64* o) -> u32 { share(o, g_out); return 0; }); M(K_SWAP, 17, [](u64, u32* n) -> u32 { *n = (u32)g_frame; return 0; });
}
static void build() {
  for (int k = 0; k < K_N; k++) {
    int n = k == K_CTX ? 116 : k == K_DEV ? 44 : 24; g_vt[k] = new u64[n];
    for (int i = 0; i < n; i++) slot(k, i, [k, i](Ctx* c) { fatal("d3d object kind %d has no function %d (%llx, %llx, %llx)", k, i, c->gpr[2], c->gpr[8], c->gpr[9]); });
    M(k, 0, query); M(k, 1, addRef); M(k, 2, release);
    if (k != K_DEV && k < K_FACTORY) { M(k, 3, [](u64, u64* o) { share(o, g_dev); }); M(k, 4, [](u64, u64, u32* z, void*) -> u32 { if (z) *z = 0; return DXGI_NOTFOUND; }); M(k, 5, [](u64, u64, u32, void*) -> u32 { return 0; }); M(k, 6, [](u64, u64, u64) -> u32 { return 0; }); }
    if (k >= K_FACTORY) { M(k, 3, [](u64, u64, u32, void*) -> u32 { return 0; }); M(k, 4, [](u64, u64, u64) -> u32 { return 0; }); M(k, 5, [](u64, u64, u32* z, void*) -> u32 { if (z) *z = 0; return DXGI_NOTFOUND; }); M(k, 6, [](u64 t, Guid*, u64* o) -> u32 { int q = O<Base>(t)->kind; share(o, q == K_ADAPTER || q == K_SWAP ? g_fac : g_ada); return 0; }); }
  }
  buildDevice(); buildObjects(); buildContext(); buildDxgi();
  g_dev = new Base(K_DEV); g_ctx = new Base(K_CTX); g_fac = new Base(K_FACTORY); g_ada = new Base(K_ADAPTER); g_out = new Base(K_OUTPUT); g_dxd = new Base(K_DXDEV); g_swap = new Base(K_SWAP);
}
static void once() { static std::once_flag f; std::call_once(f, build); }
void reg_d3d() {
  DEF("D3D11CreateDevice", [](u64, u32, u64, u32 fl, u32*, u32, u32, u64* dev, u32* got, u64* ctx) -> u32 { once(); rlog("D3D11CreateDevice flags %x", fl); startGl(nullptr); if (dev) share(dev, g_dev); if (got) *got = 0xb000; if (ctx) share(ctx, g_ctx); return 0; });
  for (const char* n : {"CreateDXGIFactory", "CreateDXGIFactory1"}) DEF(n, [](Guid*, u64* o) -> u32 { once(); share(o, g_fac); return 0; });
  DEF("CreateDXGIFactory2", [](u32, Guid*, u64* o) -> u32 { once(); share(o, g_fac); return 0; });
}
