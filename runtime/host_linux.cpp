// Development host: runs the translated game as a normal Linux process. Built for aarch64 and started under qemu-user on a PC
// (tools/dev.sh), so that the runtime can be developed without installing an APK for every change.
#include "rt.h"
#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>
u64 g_hostcallAddr = (u64)rt_hostcall, g_trapAddr = (u64)rt_trap;
static Recomp g_rec;
static u8* g_codeAt; static size_t g_codeLen;
extern u32 g_lastImport;

void* host_reserve(u64 a, size_t n) {
  void* p = mmap((void*)a, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | 0x100000 /* MAP_FIXED_NOREPLACE */, -1, 0);
  if (p == MAP_FAILED || (u64)p != a) fatal("cannot place memory at %llx (%zu bytes): %s", (unsigned long long)a, n, strerror(errno));
  return p;
}
void host_code(u8* p, size_t n) {
  if (mprotect(p, n, PROT_READ | PROT_EXEC)) fatal("cannot make the translated code executable: %s", strerror(errno));
  __builtin___clear_cache((char*)p, (char*)p + n);
  g_codeAt = p; g_codeLen = n;
}
void host_code_rwx(u8* p, size_t n) { if (mprotect(p, n, PROT_READ | PROT_WRITE | PROT_EXEC)) fatal("cannot make memory executable: %s", strerror(errno)); }
void host_run(Ctx* c, u64, const void* code, int) { ((void (*)(Ctx*, const void*))(c->codeBase + g_rec.enterOff))(c, code); }
void rt_exit(int c) { rlog("exit %d", c); fflush(stderr); _exit(c); }

u64 dbt_guest_of(u64 hostPc, u64* blockVa);
static u32 guestOf(u64 pc) {
  if (!g_codeAt || pc < (u64)g_codeAt || pc >= (u64)g_codeAt + g_codeLen) return 0;
  u32 off = (u32)(pc - (u64)g_codeAt), best = 0, va = 0;
  for (auto& m : g_rec.map) if (m.second <= off && m.second >= best && m.first < Recomp::THUNKS) { best = m.second; va = m.first; }
  return va;
}
static void onSignal(int s, siginfo_t* i, void* u) {
  auto& m = ((ucontext_t*)u)->uc_mcontext;
  u32 g = guestOf(m.pc);
  { u64 bv = 0; if (!g && dbt_guest_of(m.pc, &bv)) rlog("crash is in run-time translated code of the block at guest %llx (offset %llx in the block)", (unsigned long long)bv, (unsigned long long)(m.pc - 0)); }
  rlog("CRASH signal %d code %d address %p pc %llx guest code %x (called from %x)", s, i->si_code, i->si_addr, (unsigned long long)m.pc, g, guestOf(m.regs[30]));
  if (g_lastImport < g_rec.imports.size()) rlog("last import %s", g_rec.imports[g_lastImport].name.c_str());
  _exit(139);
}
// the development host has no Vulkan: DXVK gets VK_ERROR_INITIALIZATION_FAILED, which is enough to test the path up to the first call
void* host_vulkan_proc(const char*, u64) { return nullptr; }
u64 host_native_window() { return 0; }
u32 host_window_generation() { return 0; }
u64 host_wait_window() { return 0; }
static std::string opt(int c, char** v, const char* k, const char* d = "") {
  std::string p = std::string(k) + "=";
  for (int i = 1; i < c; i++) if (!strncmp(v[i], p.c_str(), p.size())) return v[i] + p.size();
  return d;
}
int main(int c, char** v) {
  cfg.gameDir = opt(c, v, "--game", ".");
  cfg.saveDir = opt(c, v, "--save", "/tmp/komodo-save");
  for (int i = 1; i < c; i++) { if (!strcmp(v[i], "--trace")) cfg.trace = true; if (!strcmp(v[i], "--verbose")) cfg.verbose = true; if (!strcmp(v[i], "--strict")) cfg.strict = true; }
  std::vector<std::string> mods;
  for (int i = 1; i < c; i++) if (!strncmp(v[i], "--module=", 9)) mods.push_back(v[i] + 9);
  if (mods.empty()) { fprintf(stderr, "usage: komodo_host --game=DIR --cache=FILE --module=exe --module=dll ... [--trace] [--verbose]\n"); return 2; }
  struct sigaction sa = {};
  sa.sa_sigaction = onSignal; sa.sa_flags = SA_SIGINFO | SA_NODEFER;
  for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE}) sigaction(s, &sa, nullptr);
  std::string err;
  { FILE* f = fopen(opt(c, v, "--dynamic").c_str(), "r"); char b[256]; while (f && fgets(b, sizeof b, f)) { std::string n = b; while (!n.empty() && (n.back() == '\n' || n.back() == '\r')) n.pop_back(); if (!n.empty() && n[0] != '#') g_rec.dyn.push_back(n); } if (f) fclose(f); }
  if (!g_rec.load(mods, err)) { fprintf(stderr, "load: %s\n", err.c_str()); return 1; }
  std::string cache = opt(c, v, "--cache");
  if (cache.empty() || !g_rec.loadCache(cache)) { fprintf(stderr, "no usable translation cache (%s)\n", g_rec.cacheWhy.c_str()); return 1; }
  if (!rt_start(g_rec, err)) { fprintf(stderr, "start: %s\n", err.c_str()); return 1; }
  return 0;
}
