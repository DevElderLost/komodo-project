#include "rt.h"
#include <thread>
#include <sys/mman.h>
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <vector>
#ifdef __ANDROID__
#include <android/log.h>
#endif
Config cfg;
extern "C" void rt_x87(Ctx* c, u32 op, u64 addr);  // rt_emu.cpp
static std::recursive_mutex g_logm;
// what the game writes to its standard output and error ends up in the log (the phone has no console)
void rt_guest_out(int fd, const char* p, size_t n) {
  static std::mutex m; static std::string buf[3];
  std::lock_guard<std::mutex> l(m);
  std::string& b = buf[fd < 3 ? fd : 2];
  b.append(p, n);
  size_t at;
  while ((at = b.find('\n')) != std::string::npos) {
    std::string line = b.substr(0, at);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    b.erase(0, at + 1);
    if (!line.empty()) rlog("[%s] %s", fd == 1 ? "out" : "err", line.c_str());
  }
  if (b.size() > 4000) { rlog("[%s] %s", fd == 1 ? "out" : "err", b.c_str()); b.clear(); }
}
void (*rt_log_sink)(const char*) = nullptr;  // the host can keep a copy of the log (a file on the phone)
void rlog(const char* f, ...) {
  std::lock_guard<std::recursive_mutex> l(g_logm);
  va_list a;
  char b[2048];
  va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a);
  // The same line over and over (a library that keeps being looked for) costs seconds of loading: the file is flushed each time.
  static std::unordered_map<std::string, u32> seen;
  if (seen.size() > 20000) seen.clear();
  u32 times = ++seen[b];
  if (times > 5 && !cfg.trace) return;  // full log: every line
  if (times == 5 && !cfg.trace) strncat(b, " (repeats are not logged)", sizeof b - strlen(b) - 1);
#ifdef __ANDROID__
  __android_log_print(ANDROID_LOG_INFO, "komodo", "%s", b);
#endif
  fputs(b, stderr); fputc('\n', stderr); fflush(stderr);
  if (rt_log_sink) rt_log_sink(b);
}
static Recomp* R;
static u32 g_noHooks[64] = {0, 1, 1, 1, 1, 1, 1};  // 1 reader probe, 2..5 failed reads (only if host_android adds them)
const Recomp& rt_recomp() { return *R; }
static const u8* g_code;
static u32* g_table;
static std::vector<const Shim*> g_shim;

// ---- guest heap: size classes, four steps per doubling
static const u64 ARENA = 0x200000000ull;
static const size_t ARENA_SIZE = 8ull << 30;  // address space only (MAP_NORESERVE)
static const size_t BIG = 256 << 10;          // freed blocks from this size on give their pages back
static u8* g_cur; static u8* g_end;
static std::mutex g_heap;
static std::vector<void*> g_free[200];
struct Hdr { u64 size; u32 cls; u32 magic; };
static size_t capOf(int c) { return c <= 4 ? c * 16 : (((size_t)64 << ((c - 5) / 4)) / 4) * (4 + (c - 4) - 4 * ((c - 5) / 4)); }
void (*rt_on_oom)(size_t) = nullptr;  // says what led to an impossible request (set by rt_win.cpp)
static int clsOf(size_t n, size_t& sz) {
  if (n <= 64) { int c = (int)((n + 15) / 16); sz = c * 16; return c; }
  int b = 6; while ((size_t(2) << b) < n) b++;   // 2^b < n <= 2^(b+1)
  size_t step = size_t(1) << (b - 2), k = (n - (size_t(1) << b) + step - 1) / step;
  sz = (size_t(1) << b) + k * step;
  return 4 + (b - 6) * 4 + (int)k;
}
void* galloc(size_t n, size_t align) {
  if (align > 16) {  // over-allocate; the header in front of the aligned block points back
    u8* p = (u8*)galloc(n + align + 32);
    u8* q = (u8*)(((u64)p + 32 + align - 1) & ~(u64)(align - 1));
    Hdr* h = (Hdr*)(q - 16);
    h->size = (u64)p; h->cls = (u32)n; h->magic = 0xA11A11A1;
    return q;
  }
  size_t sz;
  int c = clsOf(n ? n : 1, sz);
  std::lock_guard<std::mutex> l(g_heap);
  if (!g_cur) { g_cur = (u8*)host_reserve(ARENA, ARENA_SIZE); g_end = g_cur + ARENA_SIZE; }
  if (!g_free[c].empty()) { void* p = g_free[c].back(); g_free[c].pop_back(); ((Hdr*)p)[-1].size = n; return p; }
  if (g_cur + sz + 16 > g_end) {  // no new room: a freed block of a larger class is big enough too
    for (int k = c + 1; k < 200; k++)
      if (!g_free[k].empty()) { void* p = g_free[k].back(); g_free[k].pop_back(); ((Hdr*)p)[-1].size = n; return p; }
    size_t idle = 0;
    for (int k = 1; k < 200; k++) if (!g_free[k].empty()) idle += g_free[k].size() * capOf(k);
    rlog("guest heap exhausted: %zu bytes requested, %zu MB handed out, %zu MB of that freed but in smaller blocks", n, (size_t)(g_cur - (u8*)ARENA) >> 20, idle >> 20);
    if (rt_on_oom) rt_on_oom(n);
    fatal("guest heap exhausted (%zu bytes requested)", n);
  }
  Hdr* h = (Hdr*)g_cur;
  h->size = n; h->cls = c; h->magic = 0x6EA9;
  g_cur += sz + 16;
  // one line for every further GB, so a log shows how fast the heap fills up
  if (static size_t told = 1; (size_t)(g_cur - (u8*)ARENA) >> 30 > told) { told = (size_t)(g_cur - (u8*)ARENA) >> 30; rlog("guest heap: %zu GB of %zu handed out", told, ARENA_SIZE >> 30); }
  return h + 1;
}
size_t gsize(void* p) { Hdr* h = (Hdr*)p - 1; return h->magic == 0xA11A11A1 ? h->cls : (size_t)h->size; }
void gfree(void* p) {
  if (!p) return;
  Hdr* h = (Hdr*)p - 1;
  if (h->magic == 0xA11A11A1) { h->magic = 0; gfree((void*)h->size); return; }
  if (h->magic != 0x6EA9) { rlog("free of unknown block %p", p); return; }
#ifndef __ANDROID__
  static const bool fill = getenv("RT_FILL");  // test: whatever still uses this block fails at once
  if (fill) memset(p, 0xDD, capOf(h->cls));
#endif
  if (capOf(h->cls) >= BIG) {  // keep the address, return the RAM; the pages read as zero when used again
    u64 from = ((u64)p + 4095) & ~4095ull, to = ((u64)p + capOf(h->cls)) & ~4095ull;
    if (to > from) madvise((void*)from, to - from, MADV_DONTNEED);
  }
  std::lock_guard<std::mutex> l(g_heap);
  g_free[h->cls].push_back(p);
}
bool greadable(u64 p) { return (p >= ARENA && p < ARENA + ARENA_SIZE - 65536) || (R && p >= Recomp::BASE && p < Recomp::BASE + R->image.size() - 65536); }
const char* gstr(const char* s) {
  static std::mutex m; static std::unordered_map<std::string, char*> t;
  if (!s) return nullptr;
  std::lock_guard<std::mutex> l(m);
  auto& p = t[s];
  if (!p) { p = (char*)galloc(strlen(s) + 1); strcpy(p, s); }
  return p;
}

// ---- threads
static thread_local Thread* t_self;
static std::atomic<u32> g_tid{1000};
static u32 tlsCallbacks(u32 reason) {
  for (auto& m : R->mods) {
    if (!m.tls) continue;
    u64* d = (u64*)(Recomp::BASE + m.tls);
    if (d[3]) for (u64* cb = (u64*)d[3]; *cb; cb++) guest_call(*cb, {Recomp::BASE + m.rva, reason, 0});
  }
  return 0;
}
// The guest memory of a thread (context, 2 MB stack, TEB, TLS). The heap never gives address space back, so what a
// thread that ended leaves behind goes to the next new thread: without this the 8 GB were used up after about 3000
// threads and the game ended with "guest heap exhausted (2101280 bytes requested)" while playing.
namespace {
struct ThreadMem { Ctx* ctx; u8* stack; u8* teb; u64* slots; u64* moreSlots; std::vector<u8*> tls; };
std::mutex g_spareM;
std::vector<ThreadMem> g_spare;
std::atomic<u32> g_threadsEver{0}, g_threadsFresh{0};
struct ThreadExit {  // runs when the host thread ends, however it ends
  Thread* t = nullptr;
  ThreadMem mem{};
  ~ThreadExit() {
    if (!t) return;
    if (t->park.alive) park_detach(&t->park);
    mem.moreSlots = *(u64**)(mem.teb + 0x1780);  // made on first use (rt_win.cpp)
    std::lock_guard<std::mutex> l(g_spareM);
    g_spare.push_back(mem);
  }
};
thread_local ThreadExit t_exit;
}  // namespace

Thread* self() {
  if (t_self) return t_self;
  Thread* t = new Thread{};
  t_self = t;
  t->id = g_tid++;
  const size_t SS = 2 << 20;
  ThreadMem mem{};
  {
    std::lock_guard<std::mutex> l(g_spareM);
    if (!g_spare.empty()) { mem = std::move(g_spare.back()); g_spare.pop_back(); }
  }
  if (!mem.ctx) {
    mem.ctx = (Ctx*)galloc(4096, 4096);
    mem.stack = (u8*)galloc(SS, 4096);
    mem.teb = (u8*)galloc(0x2000, 4096);
    mem.slots = (u64*)galloc(64 * 8);
    g_threadsFresh++;
  }
  if (const u32 ever = ++g_threadsEver; ever % 200 == 0) rlog("threads: %u started, %u stacks in use", ever, g_threadsFresh.load());
  t->ctx = mem.ctx;
  memset(t->ctx, 0, 4096);
  t->stack = mem.stack;
  t->teb = mem.teb;
  memset(t->teb, 0, 0x2000);
  *(u64*)(t->teb + 0x08) = (u64)t->stack + SS;
  *(u64*)(t->teb + 0x10) = (u64)t->stack;
  *(u64*)(t->teb + 0x30) = (u64)t->teb;
  *(u64*)(t->teb + 0x48) = t->id;
  u64* slots = mem.slots;
  memset(slots, 0, 64 * 8);
  *(u64*)(t->teb + 0x58) = (u64)slots;
  if (mem.moreSlots) { memset(mem.moreSlots, 0, 1024 * 8); *(u64**)(t->teb + 0x1780) = mem.moreSlots; }
  int ix = 0;
  size_t nth = 0;
  for (auto& m : R->mods) {
    if (!m.tls) continue;
    u64* d = (u64*)(Recomp::BASE + m.tls);
    size_t n = d[1] - d[0], z = (u32)d[4];
    if (nth == mem.tls.size()) mem.tls.push_back((u8*)galloc(n + z + 16));
    u8* b = mem.tls[nth++];
    memcpy(b, (void*)d[0], n); memset(b + n, 0, z);
    slots[ix] = (u64)b;
    *(u32*)d[2] = ix++;
  }
  t_exit.t = t;
  t_exit.mem = std::move(mem);
  Ctx* c = t->ctx;
  park_attach(&t->park, c->gpr);
  c->teb = (u64)t->teb;
  c->imageBase = Recomp::BASE; c->codeBase = (u64)g_code; c->table = (u64)g_table;
  c->hostcall = g_hostcallAddr; c->trap = g_trapAddr; c->dispatch = (u64)rt_dispatch; c->x87 = (u64)rt_x87; c->hookOn = (u64)g_noHooks; c->skip = 0;
  c->gpr[4] = (u64)t->stack + SS - 0x100;
  static std::atomic<bool> first{true};
  tlsCallbacks(first.exchange(false) ? 1 : 2);
  return t;
}
u64 rva(u64 va) { return va - Recomp::BASE; }
u64 guest_call(u64 va, std::initializer_list<u64> args) {
  Thread* t = self();
  Ctx* c = t->ctx;
  u64 off = rva(va);
  if (off >= Recomp::SPAN || !g_table[off]) fatal("call to address that is not translated code: %llx", (unsigned long long)va);
  u64 save[16]; u8 sx[16][16];
  memcpy(save, c->gpr, sizeof save); memcpy(sx, c->xmm, sizeof sx);
  static const int r[4] = {1, 2, 8, 9};
  u64 sp = ((c->gpr[4] - 0x80) & ~15ull) - 0x20 - 8 * ((args.size() + 1) & ~1ull);
  int i = 0;
  for (u64 a : args) { if (i < 4) c->gpr[r[i]] = a; else *(u64*)(sp + 8 * i) = a; i++; }
  sp -= 8;
  *(u64*)sp = 0;
  c->gpr[4] = sp;
  t->depth++;
  int wasHost = t->park.inHost.load();
  park_leave_host(&t->park);
  host_run(c, va, g_code + g_table[off], t->depth);
  t->park.inHost = wasHost;
  t->depth--;
  u64 ret = c->gpr[0];
  memcpy(c->gpr, save, sizeof save); memcpy(c->xmm, sx, sizeof sx);
  return ret;
}

// ---- calls out of translated code
// The bytes around every register that points into the game's memory: shows what the bad size was read from.
static void dumpRegs(Ctx* c, const char* const* n) {
  for (int i = 0; i < 16; i++) {
    u64 p = c->gpr[i];
    if (i == 4 || p < 64 || !greadable(p - 64) || !greadable(p + 64)) continue;
    const u8* m = (const u8*)(p - 32);
    char hex[129], txt[65];
    for (int k = 0; k < 64; k++) { snprintf(hex + 2 * k, 3, "%02x", m[k]); txt[k] = m[k] >= 32 && m[k] < 127 ? (char)m[k] : '.'; }
    txt[64] = 0;
    rlog("mem %s-32: %s |%s|", n[i], hex, txt);
  }
}
static void dumpState(Ctx* c) {
  static const char* n[16] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"};
  char b[1024]; int k = 0;
  for (int i = 0; i < 16; i++) k += snprintf(b + k, sizeof b - k, "%s=%llx ", n[i], (unsigned long long)c->gpr[i]);
  rlog("%s", b);
  dumpRegs(c, n);
  for (auto& m : R->mods) rlog("module %x-%x %s", m.rva, m.rva + m.size, m.path.substr(m.path.find_last_of("/\\") + 1).c_str());
  u64 top = (u64)self()->stack + (2 << 20);
  k = snprintf(b, sizeof b, "possible callers:");
  int cnt = 0;
  for (u64 p = c->gpr[4] & ~7ull; p >= (u64)self()->stack && p < top && cnt < 24; p += 8) {
    u64 v = *(u64*)p - Recomp::BASE;
    if (v < Recomp::THUNKS && v > 5 && g_table[v] && (((u8*)Recomp::BASE)[v - 5] == 0xE8 || ((u8*)Recomp::BASE)[v - 6] == 0xFF || ((u8*)Recomp::BASE)[v - 2] == 0xFF || ((u8*)Recomp::BASE)[v - 3] == 0xFF)) { k += snprintf(b + k, sizeof b - k, " %llx", (unsigned long long)v); cnt++; }
  }
  rlog("%s", b);
}
void fatal(const char* f, ...) {
  va_list a; va_start(a, f); char b[2048]; vsnprintf(b, sizeof b, f, a); va_end(a);
  rlog("FATAL: %s", b);
  if (t_self && t_self->ctx) dumpState(t_self->ctx);
  fflush(stderr);
  std::_Exit(3);
}
void (*rt_extra_reg)() = nullptr;
std::unordered_map<std::string, Shim>& shims() { static std::unordered_map<std::string, Shim> s; return s; }
static std::vector<std::atomic<u32>>* g_count;
u32 g_lastImport;
// Which system function each thread is in (top bit: still inside it) and who called it; printed when the picture stops
struct Where { std::atomic<u32> imp{0}, from{0}, n{0}; };
static Where g_where[256];
void rt_where() {
  for (int i = 0; i < 256; i++) if (u32 n = g_where[i].n) { u32 m = g_where[i].imp; rlog("thread %d: %s %s from %x, %u calls", i, m >> 31 ? "inside" : "after", R->imports[m & 0x7fffffff].name.c_str(), g_where[i].from.load(), n); }
}
extern "C" void rt_hostcall(Ctx* c, u32 i) {
  HostScope host(&self()->park);
  if (i >= 0x10000) { rt_emulate(c, i - 0x10000); return; }
  g_lastImport = i;
  if (i >= g_shim.size()) fatal("bad import index %u", i);
  const Import& m = R->imports[i];
  if (cfg.trace && (*g_count)[i]++ < 3) rlog("[%u] %s (from %llx)", self()->id, m.name.c_str(), (unsigned long long)(*(u64*)c->gpr[4] - Recomp::BASE));
  if (!g_shim[i]) {
    if (cfg.strict) fatal("missing function %s!%s", m.dll.c_str(), m.name.c_str());
    static std::mutex mm; static std::vector<bool> seen;
    { std::lock_guard<std::mutex> l(mm); if (seen.size() <= i) seen.resize(R->imports.size()); if (!seen[i]) { seen[i] = true; rlog("UNIMPLEMENTED %s!%s (from %llx)", m.dll.c_str(), m.name.c_str(), (unsigned long long)(*(u64*)c->gpr[4] - Recomp::BASE)); } }
    c->gpr[0] = 0;
    return;
  }
  Where& w = g_where[self()->id & 255]; w.n++; w.from = (u32)(*(u64*)c->gpr[4] - Recomp::BASE); w.imp = i | 1u << 31;
  (*g_shim[i])(c);
  w.imp = i;
}
// host address of statically translated code (including the import thunks) for a guest address, or 0
u64 rt_static_target(u64 va) { u64 o = va - Recomp::BASE; return o < Recomp::SPAN && g_table && g_table[o] ? (u64)g_code + g_table[o] : 0; }
extern "C" void rt_trap(Ctx* c, u64 va) {
  u64 o = rva(va);
  if (o < Recomp::THUNKS) { u8* p = (u8*)va; fatal("translated code stopped at %llx (bytes %02x %02x %02x %02x)", (unsigned long long)o, p[0], p[1], p[2], p[3]); }
  // Who jumped there: for a call the guest return address is on top of the stack, and the bytes before it show the instruction.
  if (greadable(c->gpr[4])) {
    const u64* sp = (const u64*)c->gpr[4];
    u64 ret = sp[0] - Recomp::BASE;
    if (ret > 16 && ret < Recomp::THUNKS) {
      const u8* p = (const u8*)sp[0] - 16;
      char h[64]; for (int i = 0; i < 16; i++) snprintf(h + 3 * i, 4, "%02x ", p[i]);
      rlog("return address %llx, bytes before it: %s", (unsigned long long)ret, h);
      if (p[10] == 0xFF && p[11] == 0x15) { int32_t d; memcpy(&d, p + 12, 4); rlog("it called through the pointer at %llx", (unsigned long long)(ret + d)); }
    }
    for (int i = 0; i < 32 && greadable((u64)(sp + i)); i += 4) rlog("stack+%02x: %llx %llx %llx %llx", i * 8, (unsigned long long)sp[i], (unsigned long long)sp[i + 1], (unsigned long long)sp[i + 2], (unsigned long long)sp[i + 3]);
  }
  fatal("jump to bad address %llx", (unsigned long long)va);
}

bool rt_start(Recomp& r, std::string& err) {
  R = &r;
  u8* img = (u8*)host_reserve(Recomp::BASE, Recomp::SPAN);
  if ((u64)img != Recomp::BASE) { err = "cannot place the game image"; return false; }
  // Most of the image area holds nothing: copy only the pages with content, the others stay untouched (no memory used).
  static const u8 zero[4096] = {};
  for (size_t o = 0; o < r.image.size(); o += sizeof zero) {
    size_t len = std::min(sizeof zero, r.image.size() - o);
    if (memcmp(r.image.data() + o, zero, len)) memcpy(img + o, r.image.data() + o, len);
  }
  g_table = (u32*)galloc((size_t)Recomp::SPAN * 4, 4096);
  for (auto& m : r.map) g_table[m.first] = m.second;
  size_t codeLen = (r.code.size() * 4 + 65535) & ~size_t(65535);  // whole pages: the Android host makes them read and execute only
  const size_t dynLen = 96u << 20;  // room for code that is translated while the game runs, right behind the other code (branches reach 128 MB)
  u8* code = (u8*)galloc(codeLen + dynLen, 65536);
  memcpy(code, r.code.data(), r.code.size() * 4);
  host_code(code, codeLen);
  host_code_rwx(code + codeLen, dynLen);
  dbt_init(code, code + codeLen, dynLen, r);
  {  // the stubs end with the return of enter(); everything behind it may be interrupted
    size_t k = r.enterOff / 4;
    while (k < r.code.size() && r.code[k] != 0xD65F03C0u) k++;
    park_init((u64)code + (k + 1) * 4, (u64)code + codeLen + dynLen);
  }
  g_code = code;
  // Both are in their final place now; the copies the translator made would stay in memory for the whole game.
  std::vector<u8>().swap(r.image);
  std::vector<uint32_t>().swap(r.code);
  reg_win(); reg_crt(); reg_shell(); reg_user(); reg_vulkan(); reg_net();
  if (rt_extra_reg) rt_extra_reg();
  g_count = new std::vector<std::atomic<u32>>(r.imports.size());
  int missing = 0;
  for (auto& m : r.imports) {
    auto it = shims().find(m.name);
    if (it == shims().end()) { if (cfg.verbose) rlog("no implementation yet: %s!%s", m.dll.c_str(), m.name.c_str()); missing++; }
    g_shim.push_back(it == shims().end() ? nullptr : &it->second);
  }
  rlog("imports %zu, not implemented %d", r.imports.size(), missing);
  self();
  for (size_t k = r.mods.size(); k-- > 1;) {
    u64 ok = guest_call(Recomp::BASE + r.mods[k].entry, {Recomp::BASE + r.mods[k].rva, 1, 0});
    if (!(u32)ok) { err = "library start failed: " + r.mods[k].path; return false; }
    rlog("started %s", r.mods[k].path.c_str());
  }
  rt_prejit_start(cfg.gameDir);  // does nothing without prejit.txt
  if (getenv("THREADTEST")) {
    u64 fn = module_export(module_base("mono.dll"), "mono_get_root_domain");
    for (int i = 1; i <= atoi(getenv("THREADTEST")); i++) {
      std::thread([fn] { guest_call(fn); }).join();
      if (i % 1000 == 0) { u8* p = (u8*)galloc(16); rlog("test: %d threads, heap handed out %zu MB", i, (size_t)(p - (u8*)ARENA) >> 20); }
    }
    rt_exit(0);
  }
  u64 code0 = guest_call(Recomp::BASE + r.mods[0].entry);
  rlog("game returned %llu", (unsigned long long)code0);
  return true;
}
