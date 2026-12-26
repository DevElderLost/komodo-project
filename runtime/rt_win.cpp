// The Windows functions that the game and its libraries import. Filled in as the game asks for them (see tools/dev.sh).
#include "rt.h"
#include "rt_share.h"
#include <climits>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <set>
#include <sys/random.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cerrno>
#include <random>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <dirent.h>
#include <fnmatch.h>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <thread>
#include <unistd.h>

static std::string lowerBase(const std::string& p) {
  std::string b = p.substr(p.find_last_of("/\\") + 1);
  for (auto& c : b) c = (char)tolower((unsigned char)c);
  return b;
}
static std::string narrow(const u16* w) {  // UTF-16 to UTF-8 (BMP and surrogates)
  std::string s;
  if (!w) return s;
  for (; *w; w++) {
    u32 c = *w;
    if (c >= 0xD800 && c < 0xDC00 && w[1] >= 0xDC00 && w[1] < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (w[1] - 0xDC00); w++; }
    if (c < 0x80) s += (char)c;
    else if (c < 0x800) { s += (char)(0xC0 | c >> 6); s += (char)(0x80 | (c & 63)); }
    else if (c < 0x10000) { s += (char)(0xE0 | c >> 12); s += (char)(0x80 | ((c >> 6) & 63)); s += (char)(0x80 | (c & 63)); }
    else { s += (char)(0xF0 | c >> 18); s += (char)(0x80 | ((c >> 12) & 63)); s += (char)(0x80 | ((c >> 6) & 63)); s += (char)(0x80 | (c & 63)); }
  }
  return s;
}
static std::vector<u16> widen(const char* s, size_t n) {
  std::vector<u16> w;
  for (size_t i = 0; i < n;) {
    u32 c = (u8)s[i++];
    int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (more) c &= 0x3F >> more;
    while (more-- && i < n) c = c << 6 | ((u8)s[i++] & 63);
    if (c >= 0x10000) { c -= 0x10000; w.push_back((u16)(0xD800 + (c >> 10))); w.push_back((u16)(0xDC00 + (c & 1023))); }
    else w.push_back((u16)c);
  }
  return w;
}
std::string hostPath(const char* win) {
  std::string p = win;
  for (auto& c : p) if (c == '\\') c = '/';
  // long-path prefixes (\\?\C:\... and \??\C:\...) name the same file
  if (!p.compare(0, 4, "//?/") || !p.compare(0, 4, "/??/")) p.erase(0, 4);
  if (p.size() > 2 && p[1] == ':') {
    std::string rest = p.substr(2);
    std::string low = rest;
    for (auto& c : low) c = (char)tolower((unsigned char)c);
    if (low.rfind("/durango/", 0) == 0) return cfg.gameDir + rest.substr(8);
    if (low == "/users" || low.rfind("/users/", 0) == 0) return cfg.saveDir + rest;
    return cfg.gameDir + rest;
  }
  if (!p.empty() && p[0] != '/') return cfg.gameDir + "/" + p;
  return p;
}
bool rt_audio = false;
u64 module_base(const std::string& name) {
  std::string n = lowerBase(name);
  if (n.size() < 5 || n.substr(n.size() - 4) != ".dll") if (n.find('.') == std::string::npos) n += ".dll";
  for (auto& m : rt_recomp().mods) if (lowerBase(m.path) == n) return Recomp::BASE + m.rva;
  static const char* sys[] = {"kernel32.dll", "kernelbase.dll", "ntdll.dll", "user32.dll", "advapi32.dll", "gdi32.dll", "ole32.dll", "winmm.dll", "ws2_32.dll", "msvcrt.dll", "shell32.dll", "version.dll", "oleaut32.dll", "setupapi.dll", "hid.dll", "imm32.dll", "psapi.dll", "shlwapi.dll", "opengl32.dll", "winhttp.dll", "iphlpapi.dll", "dnsapi.dll", "mfplat.dll", "mfreadwrite.dll", "api-ms-win-core-synch-l1-2-0.dll", "vulkan-1.dll"};
  for (size_t i = 0; i < sizeof sys / sizeof *sys; i++) if (n == sys[i]) return 0x7ff800000000ull + 0x10000 * i;  // fake base, only used as a cookie
  if (rt_audio && n == "xaudio2_9.dll") return 0x7ff802000000ull;  // built in, see xaudio2.cpp
  if (cfg.gles && (n == "d3d11.dll" || n == "dxgi.dll")) return 0x7ff801000000ull + (n == "dxgi.dll" ? 0x10000 : 0);  // built in, see d3d.cpp
  return 0;
}
u64 module_export(u64 base, const char* name) {
  for (auto& m : rt_recomp().mods) if (Recomp::BASE + m.rva == base) {
    auto it = rt_recomp().exports.find(lowerBase(m.path) + "!" + name);
    if (it != rt_recomp().exports.end()) return Recomp::BASE + it->second;
  }
  // system modules: a thunk that calls the runtime
  static std::unordered_map<std::string, u32> dyn;
  if (dyn.empty()) for (auto& i : rt_recomp().imports) if (i.dll == "dynamic") dyn[i.name] = i.thunkRva;
  auto it = dyn.find(name);
  return it == dyn.end() ? 0 : Recomp::BASE + it->second;
}

// ---- handles
struct Obj {
  int kind = 0;  // 1 event, 2 semaphore, 3 thread, 4 file
  std::mutex m; std::condition_variable cv;
  bool sig = false, manual = false;
  long count = 0, maxCount = 0;
  u32 exitCode = 0;
  int fd = -1;
  Thread* th = nullptr;  // kind 3, once the thread runs
  share::Key key; unsigned access = 0, mode = 0;  // kind 4, what this handle holds
  const char* path = "";  // kind 4, for the log
};
static std::mutex g_hm;
static std::map<u64, Obj*> g_handles;
static u64 g_nextHandle = 0x100;
static u64 newHandle(Obj* o) { std::lock_guard<std::mutex> l(g_hm); u64 h = g_nextHandle; g_nextHandle += 4; g_handles[h] = o; return h; }
static Obj* getObj(u64 h) { std::lock_guard<std::mutex> l(g_hm); auto it = g_handles.find(h); return it == g_handles.end() ? nullptr : it->second; }
static u32 waitOne(Obj* o, u32 ms) {
  std::unique_lock<std::mutex> l(o->m);
  auto ready = [&] { return o->kind == 2 ? o->count > 0 : o->sig; };
  if (!ready()) {
    if (ms == 0) return 0x102;
    if (ms == 0xFFFFFFFFu) o->cv.wait(l, ready);
    else if (!o->cv.wait_for(l, std::chrono::milliseconds(ms), ready)) return 0x102;
  }
  if (o->kind == 2) o->count--; else if (o->kind == 1 && !o->manual) o->sig = false;
  return 0;
}
static u32 waitMany(u32 n, u64* hs, int all, u32 ms) {
  auto t0 = std::chrono::steady_clock::now();
  for (;;) {
    u32 done = 0;
    for (u32 i = 0; i < n; i++) { Obj* o = getObj(hs[i]); if (!o) return 0xFFFFFFFFu; std::lock_guard<std::mutex> l(o->m); bool r = o->kind == 2 ? o->count > 0 : o->sig; if (r) { done++; if (!all) { if (o->kind == 2) o->count--; else if (!o->manual) o->sig = false; return i; } } }
    if (all && done == n) { for (u32 i = 0; i < n; i++) waitOne(getObj(hs[i]), 0); return 0; }
    if (ms != 0xFFFFFFFFu && std::chrono::steady_clock::now() - t0 >= std::chrono::milliseconds(ms)) return 0x102;
    usleep(500);
  }
}

// ---- critical sections and slim locks are keyed by their address
static std::mutex g_lm;
static std::map<u64, std::recursive_mutex*> g_locks;
// A mutex is never removed from the map, so each thread may remember it and skip the global lock next time.
static std::recursive_mutex* lockOf(u64 p) {
  static thread_local struct { u64 p; std::recursive_mutex* m; } cache[256];
  auto& c = cache[(p >> 3 ^ p >> 11) & 255];
  if (c.p == p && c.m) return c.m;
  std::lock_guard<std::mutex> l(g_lm);
  auto& m = g_locks[p];
  if (!m) m = new std::recursive_mutex;
  c = {p, m};
  return m;
}

// ---- condition variables: the guest's CONDITION_VARIABLE (zero when new) holds a wake counter that threads sleep on (futex).
// DXVK's threads hand work to each other through these; polling here delays every hand-off and keeps the cores busy.
static void cvWake(u64 cv, int n) {
  __atomic_fetch_add((u32*)cv, 1, __ATOMIC_SEQ_CST);
  syscall(SYS_futex, (u32*)cv, FUTEX_WAKE_PRIVATE, n, nullptr, nullptr, 0);
}
static int cvSleep(u64 cv, u64 lock, u32 ms) {
  auto* m = lockOf(lock);
  u32 seq = __atomic_load_n((u32*)cv, __ATOMIC_SEQ_CST);  // read before unlocking, so that no wake is lost
  m->unlock();
  // an endless wait still returns after 100 ms: Windows allows spurious wakeups, and it guards against a wake that bypasses cvWake
  u32 wait = ms == 0xFFFFFFFFu ? 100 : ms;
  timespec t{(time_t)(wait / 1000), (long)(wait % 1000) * 1000000};
  bool timedOut = syscall(SYS_futex, (u32*)cv, FUTEX_WAIT_PRIVATE, seq, &t, nullptr, 0) == -1 && errno == ETIMEDOUT;
  m->lock();
  if (timedOut && ms != 0xFFFFFFFFu) { self()->err = 1460; return 0; }  // ERROR_TIMEOUT
  return 1;
}

// ---- memory
static std::mutex g_vm;
static std::map<u64, size_t> g_virt;
static int protOf(u32 p) {
  switch (p & 0xff) {
    case 0x01: return PROT_NONE;
    case 0x02: return PROT_READ;
    case 0x04: case 0x08: return PROT_READ | PROT_WRITE;
    case 0x10: return PROT_READ | PROT_EXEC;
    case 0x20: return PROT_READ | PROT_EXEC;
    case 0x40: case 0x80: return PROT_READ | PROT_WRITE | PROT_EXEC;
  }
  return PROT_READ | PROT_WRITE;
}
static u64 vAlloc(u64 addr, size_t size, u32 type, u32 prot) {
  size = (size + 4095) & ~size_t(4095);
  std::lock_guard<std::mutex> l(g_vm);
  if (addr) {  // commit inside something that was reserved, or place at a given address
    for (auto& r : g_virt) if (addr >= r.first && addr + size <= r.first + r.second) {
      if (type & 0x1000) mprotect((void*)addr, size, protOf(prot)); return addr;
    }
    void* p = mmap((void*)addr, size, protOf(type & 0x1000 ? prot : 1), MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | 0x100000, -1, 0);
    if (p == MAP_FAILED) return 0;
    g_virt[(u64)p] = size; return (u64)p;
  }
  static u64 next = 0x144000000ull;  // window 0x1_4400_0000 .. 0x1_C400_0000; addresses are not reused
  size = (size + 65535) & ~size_t(65535);
  if (next + size > 0x1C4000000ull) return 0;
  void* p = mmap((void*)next, size, protOf(type & 0x1000 ? prot : 1), MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | 0x100000, -1, 0);
  if (p == MAP_FAILED) return 0;
  u8* a = (u8*)p;
  next += size;
  g_virt[(u64)a] = size;
  return (u64)a;
}

struct ThreadStart { u64 fn, arg; Obj* o; };
// What ends a thread, whether its function returns or it calls ExitThread: the handle gets signaled
static void finishThread(Thread* me, u32 code) {
  Obj* o = (Obj*)me->obj;
  park_detach(&me->park);
  { std::lock_guard<std::mutex> l(o->m); o->exitCode = code; o->sig = true; }
  o->cv.notify_all();
}
void rt_exit_thread(u32 code) {
  Thread* me = self();
  // not a thread from CreateThread (the main thread): it has no handle and must not take the app with it
  if (!me->obj) for (;;) sleep(3600);
  finishThread(me, code);
  pthread_exit(nullptr);  // the guest frames are simply abandoned
}
static void* threadMain(void* p) {
  ThreadStart* t = (ThreadStart*)p;
  { std::unique_lock<std::mutex> l(t->o->m); t->o->cv.wait(l, [&] { return t->o->maxCount == 0; }); }  // maxCount 1: created suspended
  Thread* me = self();
  {  // publish the thread; a SuspendThread that came before this point is counted in maxCount
    std::unique_lock<std::mutex> l(t->o->m);
    t->o->th = me; me->obj = t->o;
    t->o->cv.wait(l, [&] { return t->o->maxCount == 0; });
  }
  u64 fn = t->fn, arg = t->arg;
  delete t;  // now, because ExitThread does not come back here
  u32 code = (u32)guest_call(fn, {arg});
  finishThread(me, code);
  return nullptr;
}
// the thread behind a handle, or nullptr
static Thread* threadOf(u64 h) {
  if (h == ~1ull) return self();
  Obj* o = getObj(h);
  if (!o || o->kind != 3) return nullptr;
  std::lock_guard<std::mutex> l(o->m);
  return o->th;
}
static std::atomic<u32> g_tlsNext{0}, g_flsNext{0};
static thread_local u64 t_fls[4096];
// TLS slots live in the TEB, where Windows has them: Mono's JIT code reads them with gs:[...] instead of calling TlsGetValue.
// Slots 0..63 are at TEB+0x1480, slots 64..1087 in an array whose address is at TEB+0x1780.
static u64* tlsSlot(u32 i) {
  u8* teb = self()->teb;
  if (i < 64) return (u64*)(teb + 0x1480) + i;
  u64*& more = *(u64**)(teb + 0x1780);
  if (!more) { more = (u64*)galloc(1024 * 8); memset(more, 0, 1024 * 8); }
  return more + (i - 64);
}
static std::map<u32, u64> g_flsCb;

static u64 nowFiletime() {
  timespec t; clock_gettime(CLOCK_REALTIME, &t);
  return ((u64)t.tv_sec + 11644473600ull) * 10000000ull + t.tv_nsec / 100;
}
static u64 g_qpc0 = [] { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (u64)t.tv_sec * 1000000000ull + t.tv_nsec; }();
static u64 monoNs() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (u64)t.tv_sec * 1000000000ull + t.tv_nsec; }

// LoadLibrary of a file that is not one of the translated modules: map it like the Windows loader does (headers and sections at their RVAs).
// That is what Mono wants for the managed assemblies; the code of a native DLL is of course not translated.
static std::map<std::string, u64> g_images;
static u64 loadImage(const std::string& winPath) {
  std::string hp = hostPath(winPath.c_str());
  for (auto& c : hp) if (c == '\\') c = '/';
  std::string key = hp; for (auto& c : key) c = (char)tolower((unsigned char)c);
  { std::lock_guard<std::mutex> l(g_vm); auto it = g_images.find(key); if (it != g_images.end()) return it->second; }
  FILE* f = fopen(hp.c_str(), "rb");
  if (!f) { self()->err = 126; return 0; }
  fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
  std::vector<u8> d(n);
  if (fread(d.data(), 1, n, f) != (size_t)n) { fclose(f); return 0; }
  fclose(f);
  auto rd32 = [&](size_t o) -> u32 { u32 v = 0; if (o + 4 <= d.size()) memcpy(&v, &d[o], 4); return v; };
  if (d.size() < 0x200 || d[0] != 'M' || d[1] != 'Z') { self()->err = 193; return 0; }
  u32 pe = rd32(0x3c); if (rd32(pe) != 0x4550) { self()->err = 193; return 0; }
  u16 nsec = *(u16*)&d[pe + 6], optsz = *(u16*)&d[pe + 20];
  u32 size = rd32(pe + 24 + 56), hdrs = rd32(pe + 24 + 60);
  u64 base = vAlloc(0, size, 0x3000, 4);
  if (!base) return 0;
  memcpy((void*)base, d.data(), std::min<size_t>(hdrs, d.size()));
  for (u16 i = 0; i < nsec; i++) {
    size_t s = pe + 24 + optsz + 40 * (size_t)i;
    u32 va = rd32(s + 12), raw = rd32(s + 20), rawSize = rd32(s + 16), vsz = rd32(s + 8);
    if (raw + (size_t)std::min(rawSize, vsz ? vsz : rawSize) <= d.size() && va + rawSize <= size) memcpy((void*)(base + va), &d[raw], std::min(rawSize, vsz ? vsz : rawSize));
  }
  std::lock_guard<std::mutex> l(g_vm); g_images[key] = base;
  return base;
}

static void reg_win2();
extern void (*rt_on_oom)(size_t);
static void dumpReads(size_t);
void reg_win() {
  rt_on_oom = dumpReads;
  reg_win2();
  // ---- process, thread, errors
  DEF("GetCurrentProcess", []() -> u64 { return ~0ull; });
  DEF("GetCurrentProcessId", []() -> u32 { return (u32)getpid(); });
  DEF("GetCurrentThread", []() -> u64 { return ~1ull; });
  DEF("GetCurrentThreadId", []() -> u32 { return self()->id; });
  DEF("GetLastError", []() -> u32 { return (u32)self()->err; });
  DEF("SetLastError", [](u32 e) { self()->err = (int)e; });
  DEF("ExitProcess", [](u32 c) { rt_exit((int)c); });
  DEF("TerminateProcess", [](u64, u32 c) -> int { rt_exit((int)c); return 1; });
  DEF("IsDebuggerPresent", []() -> int { return 0; });
  DEF("DebugBreak", []() {});
  DEF("SwitchToThread", []() -> int { sched_yield(); return 1; });
  DEF("Sleep", [](u32 ms) { if (ms) usleep(ms * 1000u); else sched_yield(); });
  // no APCs are queued here, so an alertable sleep only sleeps
  DEF("SleepEx", [](u32 ms, int) -> u32 { if (ms == 0xFFFFFFFFu) for (;;) sleep(1000); if (ms) usleep((u64)ms * 1000); else sched_yield(); return 0; });
  DEF("IsProcessorFeaturePresent", [](u32 f) -> int { return f == 6 || f == 10 || f == 7 || f == 23; });  // SSE, SSE2, 3DNow(no), FP; nothing newer
  DEF("GetSystemInfo", [](u8* s) {
    memset(s, 0, 48);
    *(u16*)s = 9; *(u32*)(s + 4) = 4096; *(u64*)(s + 8) = 0x10000; *(u64*)(s + 16) = 0x7FFFFFFEFFFFull;
    *(u64*)(s + 24) = 0xff; *(u32*)(s + 32) = (u32)std::max(1, (int)sysconf(_SC_NPROCESSORS_ONLN)); *(u32*)(s + 36) = 8664; *(u32*)(s + 40) = 65536;
  });
  DEF("GetNativeSystemInfo", [](u8* s) { memset(s, 0, 48); *(u16*)s = 9; *(u32*)(s + 4) = 4096; *(u64*)(s + 8) = 0x10000; *(u64*)(s + 16) = 0x7FFFFFFEFFFFull; *(u64*)(s + 24) = 0xff; *(u32*)(s + 32) = (u32)std::max(1, (int)sysconf(_SC_NPROCESSORS_ONLN)); *(u32*)(s + 40) = 65536; });
  // one SYSTEM_LOGICAL_PROCESSOR_INFORMATION (32 bytes) per core, then one for the package
  DEF("GetLogicalProcessorInformation", [](u8* buf, u32* len) -> int {
    u32 n = (u32)std::min(64, std::max(1, (int)sysconf(_SC_NPROCESSORS_ONLN))), need = (n + 1) * 32;
    if (!len) { self()->err = 87; return 0; }
    if (!buf || *len < need) { *len = need; self()->err = 122; return 0; }  // ERROR_INSUFFICIENT_BUFFER
    memset(buf, 0, need);
    for (u32 i = 0; i < n; i++) *(u64*)(buf + i * 32) = 1ull << i;  // Relationship 0: processor core
    *(u64*)(buf + n * 32) = n == 64 ? ~0ull : (1ull << n) - 1;
    *(u32*)(buf + n * 32 + 8) = 3;  // processor package
    *len = need;
    return 1;
  });
  DEF("GetTickCount", []() -> u32 { return (u32)((monoNs() - g_qpc0) / 1000000); });
  DEF("GetTickCount64", []() -> u64 { return (monoNs() - g_qpc0) / 1000000; });
  DEF("timeGetTime", []() -> u32 { return (u32)((monoNs() - g_qpc0) / 1000000); });
  DEF("QueryPerformanceCounter", [](i64* p) -> int { *p = (i64)((monoNs() - g_qpc0) / 100); return 1; });
  DEF("QueryPerformanceFrequency", [](i64* p) -> int { *p = 10000000; return 1; });
  DEF("GetSystemTimeAsFileTime", [](u64* p) { *p = nowFiletime(); });
  DEF("GetSystemTimePreciseAsFileTime", [](u64* p) { *p = nowFiletime(); });

  // ---- modules
  DEF("GetModuleHandleA", [](const char* n) -> u64 { return n ? module_base(n) : Recomp::BASE + rt_recomp().mods[0].rva; });
  DEF("GetModuleHandleW", [](const u16* n) -> u64 { return n ? module_base(narrow(n)) : Recomp::BASE + rt_recomp().mods[0].rva; });
  DEF("LoadLibraryA", [](const char* n) -> u64 { u64 b = module_base(n); if (!b && (strchr(n, '\\') || strchr(n, '/'))) b = loadImage(n); if (!b) { rlog("LoadLibraryA(%s): not available", n); self()->err = 126; } return b; });
  DEF("LoadLibraryExW", [](const u16* n, u64, u32) -> u64 { std::string s = narrow(n); u64 b = module_base(s); if (!b && (s.find('\\') != std::string::npos || s.find('/') != std::string::npos)) b = loadImage(s); if (!b) { rlog("LoadLibraryExW(%s): not available", s.c_str()); self()->err = 126; } return b; });
  DEF("LoadLibraryW", [](const u16* n) -> u64 { std::string s = narrow(n); u64 b = module_base(s); if (!b && (s.find('\\') != std::string::npos || s.find('/') != std::string::npos)) b = loadImage(s); if (!b) { rlog("LoadLibraryW(%s): not available", s.c_str()); self()->err = 126; } return b; });
  DEF("FreeLibrary", [](u64) -> int { return 1; });
  DEF("GetProcAddress", [](u64 h, const char* n) -> u64 {
    if ((u64)n < 0x10000) return 0;
    u64 a = module_export(h, n);
    if (!a) {
      // say which module was asked: the same name can exist in another one
      std::string mod = "?";
      for (auto& m : rt_recomp().mods) if (Recomp::BASE + m.rva == h) mod = lowerBase(m.path);
      rlog("GetProcAddress(%s): not found in %s (handle %llx)", n, mod.c_str(), (unsigned long long)h);
    }
    return a;
  });
  DEF("GetModuleFileNameA", [](u64 h, char* b, u32 n) -> u32 {
    std::string s = "C:\\Durango\\" + lowerBase(rt_recomp().mods[0].path);
    for (auto& m : rt_recomp().mods) if (Recomp::BASE + m.rva == h) s = "C:\\Durango\\" + m.path.substr(m.path.find_last_of("/\\") + 1);
    strncpy(b, s.c_str(), n); return (u32)std::min<size_t>(s.size(), n);
  });
  DEF("GetModuleFileNameW", [](u64 h, u16* b, u32 n) -> u32 {
    std::string s = "C:\\Durango\\" + rt_recomp().mods[0].path.substr(rt_recomp().mods[0].path.find_last_of("/\\") + 1);
    for (auto& m : rt_recomp().mods) if (Recomp::BASE + m.rva == h) s = "C:\\Durango\\" + m.path.substr(m.path.find_last_of("/\\") + 1);
    auto w = widen(s.c_str(), s.size()); u32 k = (u32)std::min<size_t>(w.size(), n ? n - 1 : 0);
    memcpy(b, w.data(), k * 2); if (n) b[k] = 0; return k;
  });

  // ---- heap and virtual memory
  DEF("GetProcessHeap", []() -> u64 { return 0x1000; });
  DEF("HeapCreate", [](u32, u64, u64) -> u64 { return 0x1000; });
  DEF("HeapDestroy", [](u64) -> int { return 1; });
  DEF("HeapAlloc", [](u64, u32 f, u64 n) -> void* { void* p = galloc(n); if (p && (f & 8)) memset(p, 0, n); return p; });
  DEF("HeapReAlloc", [](u64, u32 f, void* o, u64 n) -> void* {
    void* p = galloc(n); if (!p) return nullptr;
    size_t old = o ? gsize(o) : 0; if (o) memcpy(p, o, std::min<size_t>(old, n));
    if ((f & 8) && n > old) memset((u8*)p + old, 0, n - old);
    gfree(o); return p;
  });
  DEF("HeapFree", [](u64, u32, void* p) -> int { gfree(p); return 1; });
  DEF("HeapSize", [](u64, u32, void* p) -> u64 { return p ? gsize(p) : ~0ull; });
  DEF("HeapValidate", [](u64, u32, void*) -> int { return 1; });
  DEF("HeapSetInformation", [](u64, u32, void*, u64) -> int { return 1; });
  DEF("VirtualAlloc", [](u64 a, u64 n, u32 t, u32 p) -> u64 { u64 r = vAlloc(a, n, t, p); if (!r) self()->err = 8; if (cfg.trace && (!r || n >= (1u << 20))) rlog("  VirtualAlloc(addr %llx, size %llx, type %x, prot %x) -> %llx", (unsigned long long)a, (unsigned long long)n, t, p, (unsigned long long)r); return r; });
  DEF("VirtualFree", [](u64 a, u64 n, u32 t) -> int {
    std::lock_guard<std::mutex> l(g_vm);
    if (t & 0x8000) { auto it = g_virt.find(a); if (it != g_virt.end()) { munmap((void*)a, it->second); g_virt.erase(it); } return 1; }
    mmap((void*)a, (n + 4095) & ~4095ull, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0); return 1;
  });
  DEF("VirtualProtect", [](u64 a, u64 n, u32 p, u32* old) -> int {
    if (old) *old = 4;
    u64 s = a & ~4095ull, e = (a + n + 4095) & ~4095ull;
    return mprotect((void*)s, e - s, protOf(p)) == 0;
  });
  DEF("VirtualQuery", [](u64 a, u8* mbi, u64 len) -> u64 {
    memset(mbi, 0, 48);
    *(u64*)mbi = a & ~4095ull; *(u64*)(mbi + 8) = a & ~4095ull; *(u32*)(mbi + 16) = 4; *(u64*)(mbi + 24) = 4096; *(u32*)(mbi + 32) = 0x1000; *(u32*)(mbi + 36) = 4; *(u32*)(mbi + 40) = 0x20000;
    return 48;
  });
  DEF("FlushInstructionCache", [](u64, u64 a, u64 n) -> int { __builtin___clear_cache((char*)a, (char*)(a + n)); return 1; });

  // ---- thread local storage
  DEF("TlsAlloc", []() -> u32 { u32 i = g_tlsNext++; return i < 1088 ? i : 0xFFFFFFFFu; });
  DEF("TlsFree", [](u32) -> int { return 1; });
  DEF("TlsGetValue", [](u32 i) -> u64 { self()->err = 0; return i < 1088 ? *tlsSlot(i) : 0; });
  DEF("TlsSetValue", [](u32 i, u64 v) -> int { if (i >= 1088) return 0; *tlsSlot(i) = v; return 1; });
  DEF("FlsAlloc", [](u64 cb) -> u32 { u32 i = g_flsNext++; if (i >= 4096) return 0xFFFFFFFFu; g_flsCb[i] = cb; return i; });
  DEF("FlsFree", [](u32) -> int { return 1; });
  DEF("FlsGetValue", [](u32 i) -> u64 { self()->err = 0; return i < 4096 ? t_fls[i] : 0; });
  DEF("FlsSetValue", [](u32 i, u64 v) -> int { if (i >= 4096) return 0; t_fls[i] = v; return 1; });

  // ---- locks
  DEF("InitializeCriticalSection", [](u64 p) { lockOf(p); });
  DEF("InitializeCriticalSectionAndSpinCount", [](u64 p, u32) -> int { lockOf(p); return 1; });
  DEF("InitializeCriticalSectionEx", [](u64 p, u32, u32) -> int { lockOf(p); return 1; });
  DEF("EnterCriticalSection", [](u64 p) { lockOf(p)->lock(); });
  DEF("TryEnterCriticalSection", [](u64 p) -> int { return lockOf(p)->try_lock(); });
  DEF("LeaveCriticalSection", [](u64 p) { lockOf(p)->unlock(); });
  DEF("DeleteCriticalSection", [](u64) {});
  DEF("InitializeSRWLock", [](u64 p) { lockOf(p); });
  DEF("AcquireSRWLockExclusive", [](u64 p) { lockOf(p)->lock(); });
  DEF("ReleaseSRWLockExclusive", [](u64 p) { lockOf(p)->unlock(); });
  DEF("AcquireSRWLockShared", [](u64 p) { lockOf(p)->lock(); });
  DEF("ReleaseSRWLockShared", [](u64 p) { lockOf(p)->unlock(); });

  // ---- events, semaphores, threads, waiting
  auto mkEvent = [](u64, int manual, int initial, void*) -> u64 { Obj* o = new Obj; o->kind = 1; o->manual = manual; o->sig = initial; return newHandle(o); };
  DEF("CreateEventA", +mkEvent);
  DEF("CreateEventW", +mkEvent);
  DEF("SetEvent", [](u64 h) -> int { Obj* o = getObj(h); if (!o) return 0; { std::lock_guard<std::mutex> l(o->m); o->sig = true; } o->cv.notify_all(); return 1; });
  DEF("ResetEvent", [](u64 h) -> int { Obj* o = getObj(h); if (!o) return 0; std::lock_guard<std::mutex> l(o->m); o->sig = false; return 1; });
  auto mkSem = [](u64, i64 init, i64 max, void*) -> u64 { Obj* o = new Obj; o->kind = 2; o->count = init; o->maxCount = max; return newHandle(o); };
  DEF("CreateSemaphoreA", +mkSem);
  DEF("CreateSemaphoreW", +mkSem);
  DEF("ReleaseSemaphore", [](u64 h, i64 n, i64* prev) -> int { Obj* o = getObj(h); if (!o) return 0; { std::lock_guard<std::mutex> l(o->m); if (prev) *prev = o->count; o->count += n; } o->cv.notify_all(); return 1; });
  DEF("WaitForSingleObject", [](u64 h, u32 ms) -> u32 { Obj* o = getObj(h); if (!o) { self()->err = 6; return 0xFFFFFFFFu; } return waitOne(o, ms); });
  DEF("WaitForSingleObjectEx", [](u64 h, u32 ms, int) -> u32 { Obj* o = getObj(h); if (!o) { self()->err = 6; return 0xFFFFFFFFu; } return waitOne(o, ms); });
  DEF("WaitForMultipleObjects", [](u32 n, u64* hs, int all, u32 ms) -> u32 { return waitMany(n, hs, all, ms); });
  // APCs are not delivered, so an alertable wait is a plain wait
  DEF("WaitForMultipleObjectsEx", [](u32 n, u64* hs, int all, u32 ms, int) -> u32 { return waitMany(n, hs, all, ms); });
  // Files and mappings are closed. Events, threads and the rest stay: another thread may still be waiting on them.
  DEF("CloseHandle", [](u64 h) -> int {
    Obj* o;
    {
      std::lock_guard<std::mutex> l(g_hm);
      auto it = g_handles.find(h);
      if (it == g_handles.end() || (it->second->kind != 4 && it->second->kind != 5)) return 1;
      o = it->second; g_handles.erase(it);
    }
    if (o->kind == 4) { std::lock_guard<std::mutex> l(share::g_m); share::remove(o->key, o->access, o->mode); }
    if (o->fd >= 0) close(o->fd);
    delete o;
    return 1;
  });
  DEF("CreateThread", [](u64, u64, u64 fn, u64 arg, u32 flags, u32* tid) -> u64 {
    Obj* o = new Obj; o->kind = 3; o->maxCount = (flags & 4) ? 1 : 0;
    ThreadStart* t = new ThreadStart{fn, arg, o};
    pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED); pthread_attr_setstacksize(&at, 1 << 20);
    pthread_t th;
    if (pthread_create(&th, &at, threadMain, t)) { delete t; return 0; }
    if (tid) *tid = 0;
    return newHandle(o);
  });
  DEF("ExitThread", [](u32 code) { rt_exit_thread(code); });
  DEF("FreeLibraryAndExitThread", [](u64, u32 code) { rt_exit_thread(code); });
  // A thread that ended must not be reported as running (259): Mono's garbage collector then tries to suspend it,
  // SuspendThread fails, and it asks again for ever (the game froze). That includes threads that were not made by
  // CreateThread, whose object is never signalled.
  DEF("GetExitCodeThread", [](u64 h, u32* c) -> int {
    Obj* o = getObj(h);
    if (!o) return 0;
    std::lock_guard<std::mutex> l(o->m);
    *c = o->sig ? o->exitCode : o->th && !o->th->park.alive ? 0 : 259;
    return 1;
  });
  DEF("SetThreadPriority", [](u64, int) -> int { return 1; });
  DEF("SetThreadAffinityMask", [](u64, u64) -> u64 { return 1; });
  DEF("GetThreadPriority", [](u64) -> int { return 0; });
}

// ---- second batch: exceptions, environment, strings, files, more synchronisation
static int fdOf(u64 h) { if (h == 0x10) return 0; if (h == 0x14) return 1; if (h == 0x18) return 2; Obj* o = getObj(h); return o && o->kind == 4 ? o->fd : -1; }
// A file operation that fails is silent in the game (Unity only says "failed to retrieve data"), so the log names it.
static const char* pathOf(u64 h) { Obj* o = getObj(h); return o && o->kind == 4 ? o->path : ""; }
static void fileFail(const char* op, const std::string& host) {
  int e = errno;
  static std::atomic<int> n{0};
  if (n++ < 300) rlog("file: %s failed (%s): %s", op, strerror(e), host.c_str());
  errno = e;
}
static u32 winError(int e) { return e == ENOENT ? 2 : e == EEXIST ? 183 : e == ENOTEMPTY ? 145 : e == EACCES || e == EPERM || e == EISDIR ? 5 : e == ENOSPC ? 112 : 3; }
// The last file reads. A size that is far too large usually comes out of a file, so this is printed when the heap cannot serve it.
struct ReadNote { const char* path; long long at; u32 asked; long got; unsigned char head[16]; };
static ReadNote g_reads[24];
static std::atomic<unsigned> g_readCount{0};
// the same per thread: streaming on other threads (sound banks) pushes the crashing thread's reads out of g_reads
static thread_local ReadNote t_reads[12];
static thread_local unsigned t_readCount;
static void noteRead(const char* path, long long at, u32 asked, long got, const void* b) {
  ReadNote& r = g_reads[g_readCount++ % 24];
  r = {path, at, asked, got, {0}};
  if (got > 0) memcpy(r.head, b, got < 16 ? got : 16);
  t_reads[t_readCount++ % 12] = r;
}
static void printRead(const char* tag, const ReadNote& r) {
  char hex[40] = {0};
  for (int k = 0; k < 16; k++) snprintf(hex + 2 * k, 3, "%02x", r.head[k]);
  rlog("%s: %s at %lld, asked %u, got %ld, starts %s", tag, r.path, r.at, r.asked, r.got, hex);
}
// Where did the size come from? Looks for a 32-bit value just below it, behind every pointer on the guest stack
// (a reader's cursor points right after what it has read), and prints the bytes around it.
// Only memory of the game is read (greadable): an app on Android may not open /proc/self/mem.
static void dumpSource(size_t n) {
  if (n > 0xFFFFFFFFu) return;
  Thread* t = self();
  // a thread that ran out of memory while it was being attached has no context or stack yet
  if (!t->ctx || !t->stack) { rlog("source: the thread has no guest stack yet"); return; }
  u64 top = (u64)t->stack + (2 << 20), seen[8];
  int hits = 0;
  for (u64 sp = t->ctx->gpr[4] & ~7ull; sp >= (u64)t->stack && sp < top && hits < 8; sp += 8) {
    u64 p = *(u64*)sp;
    if (p < 0x10000 || !greadable(p - 192) || !greadable(p + 63)) continue;
    unsigned char b[256];
    memcpy(b, (const void*)(p - 192), sizeof b);
    for (int i = 0; i + 4 <= (int)sizeof b && hits < 8; i++) {
      u32 v; memcpy(&v, b + i, 4);
      if (v > n || n - v > 64) continue;
      u64 at = p - 192 + i;
      bool old = false;
      for (int k = 0; k < hits; k++) old |= seen[k] == at;
      if (old) continue;
      seen[hits++] = at;
      int from = i > 64 ? i - 64 : 0, to = i + 32 < 256 ? i + 32 : 256;
      char hex[200] = {0}, txt[100] = {0};
      for (int k = from; k < to; k++) { snprintf(hex + 2 * (k - from), 3, "%02x", b[k]); txt[k - from] = b[k] >= 32 && b[k] < 127 ? b[k] : '.'; }
      rlog("source: %x at %llx (pointer at stack+%llx, value at byte %d of this dump)", v, (unsigned long long)at, (unsigned long long)(sp - t->ctx->gpr[4]), i - from);
      rlog("source hex: %s", hex);
      rlog("source txt: %s", txt);
      // A hit outside the stack is game data: keep a larger piece, to find out which asset it is.
      if (at < (u64)t->stack || at >= top) {
        u64 lo = at, hi = at;
        while (at - lo < 8192 && greadable(lo - 256)) lo -= 256;
        while (hi - at < 8192 && greadable(hi + 256)) hi += 256;
        std::string out = cfg.gameDir + "/crash_mem_" + std::to_string(hits) + ".bin";
        if (FILE* f = fopen(out.c_str(), "wb")) {
          fwrite((const void*)lo, 1, hi - lo, f); fclose(f);
          rlog("source dump: %s, value at offset %llu", out.c_str(), (unsigned long long)(at - lo));
        } else rlog("source dump: cannot write %s", out.c_str());
      }
    }
  }
  if (!hits) rlog("source: no value near %zx behind the stack pointers", n);
}
void rt_dump_thread_reads(const char* tag) {
  for (unsigned i = t_readCount > 12 ? t_readCount - 12 : 0; i < t_readCount; i++) printRead(tag, t_reads[i % 12]);
}
static void dumpReads(size_t n) {
  unsigned end = g_readCount, start = end > 24 ? end - 24 : 0;
  for (unsigned i = start; i < end; i++) printRead("read", g_reads[i % 24]);
  for (unsigned i = t_readCount > 12 ? t_readCount - 12 : 0; i < t_readCount; i++) printRead("read by crashing thread", t_reads[i % 12]);
  dumpSource(n);
}
// What Unity does inside its asset cache, in order: a bundle that does not load from there was lost on one of these steps.
static void cacheTrace(const char* op, const std::string& host, int result) {
  if (host.find("/Roaming/Unity/") == std::string::npos) return;
  size_t k = host.find("/Roaming/Unity/");
  if (cfg.trace) rlog("cache: %s %d %s", op, result, host.c_str() + k + 15);
}
static u64 openFile(const std::string& p, u32 access, u32 sharing, u32 disp) {
  // write access is also GENERIC_ALL, FILE_WRITE_DATA and FILE_APPEND_DATA, not only GENERIC_WRITE
  bool wr = access & 0x50000006, rd = access & 0x90000001;
  int fl = wr ? (rd ? O_RDWR : O_WRONLY) : O_RDONLY;
  if ((access & 0x50000006) == 0x4) fl |= O_APPEND;  // append only
  switch (disp) { case 1: fl |= O_CREAT | O_EXCL; break; case 2: fl |= O_CREAT | O_TRUNC; break; case 3: break; case 4: fl |= O_CREAT; break; case 5: fl |= O_TRUNC; break; }
  std::string hp = hostPath(p.c_str());
  if (fl & O_CREAT) { size_t k = hp.find_last_of('/'); if (k != std::string::npos) { std::string d = hp.substr(0, k); for (size_t i = 1; i < d.size(); i++) if (d[i] == '/') mkdir(d.substr(0, i).c_str(), 0755); mkdir(d.c_str(), 0755); } }
  struct stat st;
  unsigned want = share::accessOf(access);
  bool cache = hp.find("/Roaming/Unity/") != std::string::npos;  // share modes are enforced only here
  std::unique_lock<std::mutex> sl(share::g_m);
  // checked before open(), so that a refused CREATE_ALWAYS does not truncate the file first
  if (cache && disp != 1 && stat(hp.c_str(), &st) == 0 && !S_ISDIR(st.st_mode) && share::conflicts({st.st_dev, st.st_ino}, want, sharing)) {
    self()->err = 32;  // ERROR_SHARING_VIOLATION
    cacheTrace("sharing violation", hp, 0);
    return ~0ull;
  }
  int fd = open(hp.c_str(), fl, 0644);
  if (fd < 0 && errno == EISDIR && disp == 3) fd = open(hp.c_str(), O_RDONLY);  // a handle to a directory
  if (wr || disp != 3) cacheTrace("open for write", hp, fd >= 0);
  if (fd < 0 && (errno != ENOENT || wr) && !(stat(hp.c_str(), &st) == 0 && disp == 1)) fileFail("open", hp);
  // a bundle that is gone from the cache: Unity only says "Unable to open archive file"
  else if (fd < 0 && cache && hp.size() > 7 && !hp.compare(hp.size() - 7, 7, "/__data")) fileFail("open", hp);
  if (fd < 0) { self()->err = errno == ENOENT ? 2 : errno == EEXIST ? 80 : errno == EACCES ? 5 : 3; if (cfg.trace) rlog("open failed: %s", hp.c_str()); return ~0ull; }
  Obj* o = new Obj; o->kind = 4; o->fd = fd;
  static std::set<std::string> names;  // guarded by sl
  o->path = names.insert(hp).first->c_str();
  if (cache && fstat(fd, &st) == 0 && !S_ISDIR(st.st_mode)) {
    o->key = {st.st_dev, st.st_ino}; o->access = want; o->mode = sharing;
    share::add(o->key, want, sharing);
  }
  return newHandle(o);
}
static bool isRoot(const std::string& p) { return p.empty() || p == "\\" || p == "/" || (p.size() >= 2 && p.size() <= 3 && p[1] == ':' && (p.size() == 2 || p[2] == '\\' || p[2] == '/')); }
static int mkdirs(const std::string& path) {
  std::string d = path; int r = 0;
  for (size_t i = 1; i <= d.size(); i++) if (i == d.size() || d[i] == '/') { std::string t = d.substr(0, i); r = mkdir(t.c_str(), 0755); }
  return r;
}
static u32 attrsOf(const std::string& p) {
  if (isRoot(p)) return 0x10; struct stat st; if (stat(hostPath(p.c_str()).c_str(), &st)) { self()->err = 2; return 0xFFFFFFFFu; } return S_ISDIR(st.st_mode) ? 0x10 : 0x80; }
static u64 toFiletime(time_t t) { return ((u64)t + 11644473600ull) * 10000000ull; }
static u32 copyOut(const std::string& s, char* b, u32 n) { if (!b || !n) return (u32)s.size() + 1; strncpy(b, s.c_str(), n); return s.size() < n ? (u32)s.size() : (u32)s.size() + 1; }
static u32 copyOutW(const std::string& s, u16* b, u32 n) { auto w = widen(s.c_str(), s.size()); if (!b || n <= w.size()) return (u32)w.size() + 1; memcpy(b, w.data(), w.size() * 2); b[w.size()] = 0; return (u32)w.size(); }

static void reg_win2() {
  for (const char* d : {"/Users/player/AppData/Roaming", "/Users/player/AppData/Local/Temp", "/Users/player/AppData/LocalLow", "/Users/player/Documents"}) mkdirs(cfg.saveDir + d);
  DEF("GetThreadTimes", [](u64, u64* c, u64* e, u64* k, u64* u) -> int { *c = nowFiletime(); *e = 0; *k = 0; *u = (monoNs() - g_qpc0) / 100; return 1; });
  DEF("GetProcessTimes", [](u64, u64* c, u64* e, u64* k, u64* u) -> int { *c = nowFiletime(); *e = 0; *k = 0; *u = (monoNs() - g_qpc0) / 100; return 1; });
  DEF("RtlPcToFileHeader", [](u64 pc, u64* base) -> u64 {
    for (auto& m : rt_recomp().mods) { u64 b = Recomp::BASE + m.rva; if (pc >= b && pc < b + m.size) { if (base) *base = b; return b; } }
    if (base) *base = 0; return 0;
  });
  DEF("TryAcquireSRWLockExclusive", [](u64 p) -> u8 { return lockOf(p)->try_lock(); });
  DEF("TryAcquireSRWLockShared", [](u64 p) -> u8 { return lockOf(p)->try_lock(); });
  DEF("ResumeThread", [](u64 h) -> u32 {
    Thread* t = nullptr;
    if (h == ~1ull) t = self();
    else {
      Obj* o = getObj(h); if (!o || o->kind != 3) return 0xFFFFFFFFu;
      std::unique_lock<std::mutex> l(o->m);
      if (o->maxCount > 0) { u32 prev = (u32)o->maxCount--; l.unlock(); o->cv.notify_all(); return prev; }
      t = o->th;
    }
    return t ? (u32)park_resume(&t->park) : 0;
  });
  DEF("SuspendThread", [](u64 h) -> u32 {
    Thread* t = nullptr;
    if (h == ~1ull) t = self();
    else {
      Obj* o = getObj(h); if (!o || o->kind != 3) { self()->err = 6; return 0xFFFFFFFFu; }
      std::lock_guard<std::mutex> l(o->m);
      if (o->sig) { self()->err = 5; return 0xFFFFFFFFu; }
      if (!o->th || o->maxCount > 0) return (u32)o->maxCount++;  // not started yet
      t = o->th;
    }
    int prev = park_suspend(&t->park);
    if (prev < 0) self()->err = 5;
    return (u32)prev;
  });
  // x64 CONTEXT: Rax..R15 at 0x78 in the order of Ctx::gpr, Rip at 0xF8
  DEF("GetThreadContext", [](u64 h, u8* out) -> int {
    Thread* t = threadOf(h);
    if (!t || !out || (t != self() && t->park.count.load() <= 0)) { self()->err = 5; return 0; }
    memcpy(out + 0x78, t->ctx->gpr, 16 * 8);
    u64 sp = t->ctx->gpr[4], ip = 0;
    if (t->park.inHost.load() && sp >= (u64)t->stack && sp < (u64)t->stack + (2 << 20)) ip = *(u64*)sp;
    *(u64*)(out + 0xF8) = ip;
    return 1;
  });
  DEF("AreFileApisANSI", []() -> int { return 1; });
  DEF("AllocateLocallyUniqueId", [](u64* id) -> int { static std::atomic<u64> n{1000}; id[0] = n++; return 1; });
  DEF("VerSetConditionMask", [](u64 m, u32 t, u8 c) -> u64 { return m | ((u64)c << ((t & 0x1f) % 8 * 3)); });
  DEF("VerifyVersionInfoW", [](void*, u32, u64) -> int { return 1; });
  DEF("VerifyVersionInfoA", [](void*, u32, u64) -> int { return 1; });
  DEF("EventRegister", [](const void*, u64, u64, u64* h) -> u32 { if (h) *h = 1; return 0; });
  DEF("EventUnregister", [](u64) -> u32 { return 0; });
  DEF("EventSetInformation", [](u64, u32, void*, u32) -> u32 { return 0; });
  DEF("EventWrite", [](u64, const void*, u32, void*) -> u32 { return 0; });
  DEF("EventEnabled", [](u64, const void*) -> u8 { return 0; });
  // pointers are not obfuscated here
  DEF("EncodePointer", [](u64 p) -> u64 { return p; });
  DEF("DecodePointer", [](u64 p) -> u64 { return p; });
  DEF("EncodeSystemPointer", [](u64 p) -> u64 { return p; });
  DEF("DecodeSystemPointer", [](u64 p) -> u64 { return p; });
  DEF("LCMapStringEx", [](const u16*, u32 f, const u16* s, int n, u16* d, int m, void*, void*, u64) -> int {
    if (n < 0) { n = 0; while (s[n]) n++; n++; } if (!m) return n; if (n > m) return 0;
    for (int i = 0; i < n; i++) { u16 c = s[i]; if ((f & 0x100) && c < 128) c = (u16)tolower(c); if ((f & 0x200) && c < 128) c = (u16)toupper(c); d[i] = c; } return n;
  });
  DEF("CompareStringEx", [](const u16*, u32 f, const u16* a, int n, const u16* b, int m, void*, void*, u64) -> int {
    if (n < 0) { n = 0; while (a[n]) n++; } if (m < 0) { m = 0; while (b[m]) m++; }
    for (int i = 0; i < std::min(n, m); i++) { u16 x = a[i], y = b[i]; if ((f & 1) && x < 128 && y < 128) { x = (u16)tolower(x); y = (u16)tolower(y); } if (x != y) return x < y ? 1 : 3; }
    return n == m ? 2 : n < m ? 1 : 3;
  });
  DEF("GetModuleHandleExW", [](u32, const u16* n, u64* out) -> int { u64 b = 0; if (n) b = module_base(narrow(n)); else b = Recomp::BASE + rt_recomp().mods[0].rva; if (out) *out = b; return b != 0; });
  DEF("GetModuleHandleExA", [](u32, const char* n, u64* out) -> int { u64 b = n ? module_base(n) : Recomp::BASE + rt_recomp().mods[0].rva; if (out) *out = b; return b != 0; });
  DEF("SetThreadDescription", [](u64, const u16*) -> int { return 0; });
  DEF("GetCurrentProcessorNumber", []() -> u32 { return 0; });
  DEF("GetProcessAffinityMask", [](u64, u64* a, u64* b) -> int { *a = *b = 0xff; return 1; });
  DEF("SetProcessWorkingSetSize", [](u64, u64, u64) -> int { return 1; });
  DEF("FlushProcessWriteBuffers", []() {});
  DEF("IsValidLocaleName", [](const u16*) -> int { return 1; });
  DEF("GetLocaleInfoEx", [](const u16*, u32, u16* b, int n) -> int { if (n > 1 && b) { b[0] = '1'; b[1] = 0; } return 2; });
  DEF("GetCurrentPackageId", [](u32*, u8*) -> int32_t { return 15700; });
  DEF("WaitOnAddress", [](volatile void*, void*, u64, u32) -> int { usleep(200); return 1; });
  DEF("WakeByAddressSingle", [](void*) {});
  DEF("WakeByAddressAll", [](void*) {});
  DEF("SetDefaultDllDirectories", [](u32) -> int { return 1; });
  DEF("QueueUserWorkItem", [](u64 fn, u64 arg, u32) -> int { guest_call(fn, {arg}); return 1; });
  DEF("RtlInstallFunctionTableCallback", [](u64, u64, u32, u64, u64, const u16*) -> u8 { return 1; });
  DEF("RtlAddFunctionTable", [](u64, u32, u64) -> u8 { return 1; });
  DEF("RtlDeleteFunctionTable", [](u64) -> u8 { return 1; });
  DEF("GetConsoleMode", [](u64, u32*) -> int { return 0; });
  DEF("SetConsoleMode", [](u64, u32) -> int { return 1; });
  // file mappings: Mono reads its assemblies through them
  auto mkMap = [](u64 hf, u64, u32, u32 hi, u32 lo, const void*) -> u64 {
    Obj* o = new Obj; o->kind = 5; o->fd = hf == ~0ull ? -1 : dup(fdOf(hf)); o->count = (long)(((u64)hi << 32) | lo); return newHandle(o);
  };
  DEF("CreateFileMappingW", +mkMap);
  DEF("CreateFileMappingA", +mkMap);
  static auto mapView = [](u64 h, u32 access, u32 hi, u32 lo, u64 size, u64) -> u64 {
    Obj* o = getObj(h); if (!o || o->kind != 5) { self()->err = 6; if (cfg.trace) rlog("  MapViewOfFile: bad handle %llx", (unsigned long long)h); return 0; }
    u64 off = ((u64)hi << 32) | lo;
    if (o->fd < 0) return vAlloc(0, size ? size : (u64)o->count, 0x3000, 4);
    if (!size) { struct stat st; if (fstat(o->fd, &st)) return 0; size = st.st_size > (off_t)off ? st.st_size - off : 0; }
    u64 a = vAlloc(0, size, 0x3000, 4);
    if (!a) return 0;
    int prot = PROT_READ | ((access & 2 || access & 1) ? PROT_WRITE : 0) | ((access & 0x20) ? PROT_EXEC : 0);
    void* p = mmap((void*)a, (size + 4095) & ~4095ull, prot, MAP_PRIVATE | MAP_FIXED, o->fd, (off_t)off);
    if (p == MAP_FAILED) { self()->err = 8; if (cfg.trace) rlog("  MapViewOfFile failed: %s (size %llu)", strerror(errno), (unsigned long long)size); return 0; }
    if (cfg.trace) rlog("  MapViewOfFile -> %llx size %llu", (unsigned long long)a, (unsigned long long)size);
    return a;
  };
  DEF("MapViewOfFile", [](u64 h, u32 acc, u32 hi, u32 lo, u64 n) -> u64 { return mapView(h, acc, hi, lo, n, 0); });
  DEF("MapViewOfFileEx", mapView);
  DEF("UnmapViewOfFile", [](u64 a) -> int { std::lock_guard<std::mutex> l(g_vm); auto it = g_virt.find(a); if (it == g_virt.end()) return 0; munmap((void*)a, it->second); g_virt.erase(it); return 1; });
  auto fmtMsg = [](u32 flags, u64, u32 id, u32, u64 buf, u32 size, u64) -> u32 {
    std::string s = id == 126 ? "The specified module could not be found." : id == 2 ? "The system cannot find the file specified." : "Error " + std::to_string(id) + ".";
    auto v = widen(s.c_str(), s.size()); v.push_back(0);
    if (flags & 0x100) { u16* p = (u16*)galloc(v.size() * 2); memcpy(p, v.data(), v.size() * 2); *(u16**)buf = p; return (u32)v.size() - 1; }
    u32 k = std::min<u32>((u32)v.size(), size); if (k) { memcpy((void*)buf, v.data(), k * 2); ((u16*)buf)[k - 1] = 0; } return k ? k - 1 : 0;
  };
  DEF("FormatMessageW", +fmtMsg);
  DEF("FormatMessageA", [](u32 flags, u64, u32 id, u32, u64 buf, u32 size, u64) -> u32 {
    std::string s = id == 126 ? "The specified module could not be found." : "Error " + std::to_string(id) + ".";
    if (flags & 0x100) { char* p = (char*)galloc(s.size() + 1); strcpy(p, s.c_str()); *(char**)buf = p; return (u32)s.size(); }
    strncpy((char*)buf, s.c_str(), size); return (u32)std::min<size_t>(s.size(), size);
  });
  DEF("OpenProcessToken", [](u64, u32, u64* t) -> int { *t = 0x7777; return 1; });
  DEF("FileTimeToDosDateTime", [](const u64*, u16* d, u16* t) -> int { *d = 0x5A21; *t = 0; return 1; });
  // exceptions: the game installs handlers; faults are not turned into exceptions yet
  DEF("AddVectoredExceptionHandler", [](u32, u64) -> u64 { return 0x2000; });
  DEF("RemoveVectoredExceptionHandler", [](u64) -> u32 { return 1; });
  DEF("SetUnhandledExceptionFilter", [](u64) -> u64 { return 0; });
  DEF("UnhandledExceptionFilter", [](u64) -> i64 { return 1; });
  DEF("RaiseException", [](u32 code, u32, u32, u64) { rlog("RaiseException %x", code); });
  DEF("RtlCaptureContext", [](u8* c) { memset(c, 0, 1232); });
  DEF("RtlLookupFunctionEntry", [](u64, u64*, u64) -> u64 { return 0; });
  DEF("RtlVirtualUnwind", [](u32, u64, u64, u64, u64, u64, u64, u64) -> u64 { return 0; });
  DEF("RtlUnwindEx", [](u64, u64, u64, u64, u64, u64) {});
  DEF("RtlUnwind", [](u64, u64, u64, u64) {});
  DEF("SetErrorMode", [](u32) -> u32 { return 0; });
  DEF("SetThreadErrorMode", [](u32, u32*) -> int { return 1; });
  DEF("OutputDebugStringA", [](const char* s) { if (cfg.trace) rlog("debug: %s", s); });
  DEF("OutputDebugStringW", [](const u16* s) { if (cfg.trace) rlog("debug: %s", narrow(s).c_str()); });
  DEF("DuplicateHandle", [](u64, u64 h, u64, u64* out, u32, int, u32 opt) -> int { if (h == ~1ull) {
      Thread* t = self();
      if (!t->obj) { Obj* o = new Obj; o->kind = 3; o->th = t; t->obj = o; }
      h = newHandle((Obj*)t->obj);
    } else if (h == ~0ull) { Obj* o = new Obj; o->kind = 3; h = newHandle(o); }
    else if (Obj* f = getObj(h); f && !(opt & 1) && (f->kind == 4 || f->kind == 5)) {  // 1: DUPLICATE_CLOSE_SOURCE, keep the handle
      Obj* o = new Obj; o->kind = f->kind; o->count = f->count; o->fd = f->fd < 0 ? -1 : dup(f->fd);
      o->key = f->key; o->access = f->access; o->mode = f->mode; o->path = f->path;
      if (o->kind == 4) { std::lock_guard<std::mutex> l(share::g_m); share::add(o->key, o->access, o->mode); }
      h = newHandle(o);
    } if (out) *out = h; return 1; });
  // process and environment
  static const char kCmd[] = "DurangoV2.exe";
  DEF("GetCommandLineA", []() -> const char* { return gstr(kCmd); });
  DEF("GetCommandLineW", []() -> const u16* { static u16* w; if (!w) { auto v = widen(kCmd, strlen(kCmd)); w = (u16*)galloc(v.size() * 2 + 2); memcpy(w, v.data(), v.size() * 2); w[v.size()] = 0; } return w; });
  DEF("GetEnvironmentStringsW", []() -> u16* { static u16* w; if (!w) { w = (u16*)galloc(256); const char e[] = "COMPUTERNAME=KOMODO"; auto v = widen(e, strlen(e)); memcpy(w, v.data(), v.size() * 2); w[v.size()] = 0; w[v.size() + 1] = 0; } return w; });
  DEF("FreeEnvironmentStringsW", [](u16*) -> int { return 1; });
  DEF("GetEnvironmentStringsA", []() -> char* { static char* a; if (!a) { a = (char*)galloc(64); memset(a, 0, 64); strcpy(a, "COMPUTERNAME=KOMODO"); } return a; });
  DEF("FreeEnvironmentStringsA", [](char*) -> int { return 1; });
  DEF("GetEnvironmentVariableA", [](const char* n, char* b, u32 sz) -> u32 { const char* v = getenv(n); if (!v) { self()->err = 203; return 0; } return copyOut(v, b, sz); });
  DEF("GetEnvironmentVariableW", [](const u16* n, u16* b, u32 sz) -> u32 { const char* v = getenv(narrow(n).c_str()); if (!v) { self()->err = 203; return 0; } return copyOutW(v, b, sz); });
  DEF("SetEnvironmentVariableA", [](const char*, const char*) -> int { return 1; });
  DEF("SetEnvironmentVariableW", [](const u16*, const u16*) -> int { return 1; });
  DEF("ExpandEnvironmentStringsA", [](const char* s, char* b, u32 n) -> u32 { return copyOut(s, b, n) + 0; });
  DEF("ExpandEnvironmentStringsW", [](const u16* s, u16* b, u32 n) -> u32 { return copyOutW(narrow(s), b, n) + 1; });
  DEF("GetStartupInfoA", [](u32* p) { memset(p, 0, 104); p[0] = 104; });
  DEF("GetStartupInfoW", [](u32* p) { memset(p, 0, 104); p[0] = 104; });
  DEF("GetStdHandle", [](u32 n) -> u64 { return n == 0xFFFFFFF6u ? 0x10 : n == 0xFFFFFFF5u ? 0x14 : 0x18; });
  DEF("SetStdHandle", [](u32, u64) -> int { return 1; });
  DEF("GetFileType", [](u64 h) -> u32 { return h == 0x10 || h == 0x14 || h == 0x18 ? 2 : 1; });
  DEF("SetHandleCount", [](u32 n) -> u32 { return n; });
  DEF("GetACP", []() -> u32 { return 1252; });
  DEF("GetOEMCP", []() -> u32 { return 437; });
  DEF("IsValidCodePage", [](u32) -> int { return 1; });
  DEF("GetCPInfo", [](u32, u32* i) -> int { i[0] = 1; i[1] = '?'; memset(i + 2, 0, 16); return 1; });
  DEF("GetUserDefaultLCID", []() -> u32 { return 0x409; });
  DEF("GetUserDefaultUILanguage", []() -> u16 { return 0x409; });
  // Mono looks for a P/Invoke symbol in the .exe first and then in every module of this list (snappy, for one)
  auto enumModules = [](u64, u64* out, u32 cb, u32* needed) -> int {
    auto& mods = rt_recomp().mods;
    for (size_t i = 0; i < mods.size() && i < cb / 8; i++) out[i] = Recomp::BASE + mods[i].rva;
    if (needed) *needed = (u32)(mods.size() * 8);
    return 1;
  };
  DEF("EnumProcessModules", +enumModules);
  DEF("K32EnumProcessModules", +enumModules);
  // CryptoAPI, only as a source of random numbers: the provider handle means nothing
  auto acquire = [](u64* prov, void*, void*, u32, u32) -> int { if (prov) *prov = 1; return 1; };
  DEF("CryptAcquireContextA", +acquire);
  DEF("CryptAcquireContextW", +acquire);
  DEF("CryptReleaseContext", [](u64, u32) -> int { return 1; });
  DEF("CryptGenRandom", [](u64, u32 n, u8* out) -> int {
    for (u32 done = 0; done < n;) {
      ssize_t r = getrandom(out + done, n - done, 0);
      if (r < 0 && errno == EINTR) continue;
      if (r <= 0) return 0;
      done += (u32)r;
    }
    return 1;
  });
  DEF("GetSystemDefaultLCID", []() -> u32 { return 0x409; });
  DEF("GetUserDefaultLangID", []() -> u16 { return 0x409; });
  DEF("GetSystemDefaultLangID", []() -> u16 { return 0x409; });
  DEF("GetUserDefaultLocaleName", [](u16* b, int n) -> int { const char l[] = "en-US"; auto w = widen(l, 5); if (n < 6) return 0; memcpy(b, w.data(), 10); b[5] = 0; return 6; });
  DEF("GetLocaleInfoA", [](u32, u32, char* b, int n) -> int { if (n > 1 && b) { b[0] = '1'; b[1] = 0; } return 2; });
  DEF("GetLocaleInfoW", [](u32, u32, u16* b, int n) -> int { if (n > 1 && b) { b[0] = '1'; b[1] = 0; } return 2; });
  DEF("GetVersion", []() -> u32 { return 0x0A000000 | 0x4A61; });
  auto ver = [](u32* v) -> int { v[1] = 10; v[2] = 0; v[3] = 19045; v[4] = 2; return 1; };
  DEF("GetVersionExA", +ver);
  DEF("GetVersionExW", +ver);
  DEF("GetWindowsDirectoryA", [](char* b, u32 n) -> u32 { return copyOut("C:\\Windows", b, n); });
  DEF("GetWindowsDirectoryW", [](u16* b, u32 n) -> u32 { return copyOutW("C:\\Windows", b, n); });
  DEF("GetSystemDirectoryA", [](char* b, u32 n) -> u32 { return copyOut("C:\\Windows\\System32", b, n); });
  DEF("GetSystemDirectoryW", [](u16* b, u32 n) -> u32 { return copyOutW("C:\\Windows\\System32", b, n); });
  DEF("GetTempPathA", [](u32 n, char* b) -> u32 { return copyOut("C:\\Users\\player\\AppData\\Local\\Temp\\", b, n); });
  DEF("GetTempPathW", [](u32 n, u16* b) -> u32 { return copyOutW("C:\\Users\\player\\AppData\\Local\\Temp\\", b, n); });
  DEF("GetCurrentDirectoryA", [](u32 n, char* b) -> u32 { return copyOut("C:\\Durango", b, n); });
  DEF("GetCurrentDirectoryW", [](u32 n, u16* b) -> u32 { return copyOutW("C:\\Durango", b, n); });
  DEF("SetCurrentDirectoryA", [](const char*) -> int { return 1; });
  DEF("SetCurrentDirectoryW", [](const u16*) -> int { return 1; });
  DEF("GetFullPathNameA", [](const char* p, u32 n, char* b, char** f) -> u32 { std::string s = p; if (f) *f = nullptr; return copyOut(s, b, n); });
  DEF("GetFullPathNameW", [](const u16* p, u32 n, u16* b, u16** f) -> u32 { if (f) *f = nullptr; return copyOutW(narrow(p), b, n); });
  DEF("GetComputerNameA", [](char* b, u32* n) -> int { strcpy(b, "KOMODO"); *n = 6; return 1; });
  DEF("GetComputerNameW", [](u16* b, u32* n) -> int { auto w = widen("KOMODO", 6); memcpy(b, w.data(), 12); b[6] = 0; *n = 6; return 1; });
  DEF("GetTimeZoneInformation", [](u8* t) -> u32 { memset(t, 0, 172); return 0; });
  auto lt = [](u16* t) { time_t n = time(nullptr); struct tm x; gmtime_r(&n, &x); t[0] = x.tm_year + 1900; t[1] = x.tm_mon + 1; t[2] = x.tm_wday; t[3] = x.tm_mday; t[4] = x.tm_hour; t[5] = x.tm_min; t[6] = x.tm_sec; t[7] = 0; };
  DEF("GetLocalTime", +lt);
  DEF("GetSystemTime", +lt);
  DEF("FileTimeToSystemTime", [](const u64* f, u16* t) -> int { time_t n = (time_t)(*f / 10000000ull - 11644473600ull); struct tm x; gmtime_r(&n, &x); t[0] = x.tm_year + 1900; t[1] = x.tm_mon + 1; t[2] = x.tm_wday; t[3] = x.tm_mday; t[4] = x.tm_hour; t[5] = x.tm_min; t[6] = x.tm_sec; t[7] = 0; return 1; });
  DEF("FileTimeToLocalFileTime", [](const u64* f, u64* o) -> int { *o = *f; return 1; });
  DEF("GlobalMemoryStatusEx", [](u64* m) -> int { m[0] = 64 | 0; ((u32*)m)[0] = 64; ((u32*)m)[1] = 50; m[1] = 4ull << 30; m[2] = 2ull << 30; m[3] = 8ull << 30; m[4] = 4ull << 30; m[5] = 1ull << 47; m[6] = 1ull << 46; m[7] = 0; return 1; });
  // strings
  DEF("lstrlenA", [](const char* s) -> int { return s ? (int)strlen(s) : 0; });
  DEF("lstrlenW", [](const u16* s) -> int { int n = 0; while (s && s[n]) n++; return n; });
  DEF("lstrcpyA", [](char* d, const char* s) -> char* { return strcpy(d, s); });
  DEF("MultiByteToWideChar", [](u32, u32, const char* s, int n, u16* d, int m) -> int {
    if (n < 0) n = (int)strlen(s) + 1;
    auto w = widen(s, n); if (!m) return (int)w.size(); if ((int)w.size() > m) { self()->err = 122; return 0; }
    memcpy(d, w.data(), w.size() * 2); return (int)w.size();
  });
  DEF("WideCharToMultiByte", [](u32, u32, const u16* w, int n, char* d, int m, const char*, int* used) -> int {
    if (used) *used = 0;
    std::string s; if (n < 0) { s = narrow(w); s += '\0'; } else { std::vector<u16> t(w, w + n); t.push_back(0); s = narrow(t.data()); if (n && w[n - 1] == 0) s += '\0'; }
    if (!m) return (int)s.size(); if ((int)s.size() > m) { self()->err = 122; return 0; }
    memcpy(d, s.data(), s.size()); return (int)s.size();
  });
  DEF("GetStringTypeW", [](u32, const u16* s, int n, u16* t) -> int { if (n < 0) { n = 0; while (s[n]) n++; } for (int i = 0; i < n; i++) { u16 c = s[i], r = 0; if (c < 128) { if (isupper(c)) r |= 1 | 0x100; if (islower(c)) r |= 2 | 0x100; if (isdigit(c)) r |= 4; if (isspace(c)) r |= 8; if (ispunct(c)) r |= 0x10; if (iscntrl(c)) r |= 0x20; if (isxdigit(c)) r |= 0x80; } else r |= 0x100; t[i] = r; } return 1; });
  DEF("LCMapStringW", [](u32, u32 f, const u16* s, int n, u16* d, int m) -> int {
    if (n < 0) { n = 0; while (s[n]) n++; n++; } if (!m) return n; if (n > m) return 0;
    for (int i = 0; i < n; i++) { u16 c = s[i]; if ((f & 0x100) && c < 128) c = (u16)tolower(c); if ((f & 0x200) && c < 128) c = (u16)toupper(c); d[i] = c; } return n;
  });
  DEF("CompareStringW", [](u32, u32 f, const u16* a, int n, const u16* b, int m) -> int {
    if (n < 0) { n = 0; while (a[n]) n++; } if (m < 0) { m = 0; while (b[m]) m++; }
    for (int i = 0; i < std::min(n, m); i++) { u16 x = a[i], y = b[i]; if ((f & 1) && x < 128 && y < 128) { x = (u16)tolower(x); y = (u16)tolower(y); } if (x != y) return x < y ? 1 : 3; }
    return n == m ? 2 : n < m ? 1 : 3;
  });
  // files
  DEF("CreateFileA", [](const char* p, u32 a, u32 s, u64, u32 d, u32, u64) -> u64 { return openFile(p, a, s, d); });
  DEF("CreateFileW", [](const u16* p, u32 a, u32 s, u64, u32 d, u32, u64) -> u64 { return openFile(narrow(p), a, s, d); });
  // With an OVERLAPPED the transfer happens at its offset. It is done at once, so the structure is completed before returning.
  // OVERLAPPED: Internal (status), InternalHigh (bytes), Offset, OffsetHigh, hEvent
  DEF("ReadFile", [](u64 h, void* b, u32 n, u32* got, u8* ov) -> int {
    int fd = fdOf(h);
    if (fd < 0) {
      static std::atomic<int> bad{0};
      if (bad++ < 50) rlog("file: ReadFile on a handle that is not an open file: %llx (%u bytes)", (unsigned long long)h, n);
      self()->err = 6; return 0;
    }
    off_t at = ov ? (off_t)(*(u32*)(ov + 16) | (u64)*(u32*)(ov + 20) << 32) : 0;
    long long pos = ov ? (long long)at : (long long)lseek(fd, 0, SEEK_CUR);
    ssize_t r = ov ? pread(fd, b, n, at) : read(fd, b, n);
    if (r < 0 && ov && errno == ESPIPE) r = read(fd, b, n);
    noteRead(pathOf(h), pos, n, (long)r, b);
    if (r < 0) fileFail("ReadFile", pathOf(h));
    if (r < 0) { self()->err = 5; return 0; }
    if (got) *got = (u32)r;
    if (!ov) return 1;
    lseek(fd, at + r, SEEK_SET);
    bool eof = r == 0 && n != 0;
    *(u64*)ov = eof ? 0xC0000011u : 0; *(u64*)(ov + 8) = (u64)r;
    if (Obj* o = getObj(*(u64*)(ov + 24) & ~1ull)) { std::lock_guard<std::mutex> l(o->m); o->sig = true; o->cv.notify_all(); }
    if (eof) { self()->err = 38; return 0; }
    return 1;
  });
  DEF("GetOverlappedResult", [](u64, const u8* ov, u32* n, int) -> int {
    if (n) *n = (u32)*(const u64*)(ov + 8);
    if (*(const u64*)ov == 0xC0000011u) { self()->err = 38; return 0; }
    return 1;
  });
  DEF("WriteFile", [](u64 h, const void* b, u32 n, u32* put, u64) -> int { if (h == 0x14 || h == 0x18) { rt_guest_out(h == 0x18 ? 2 : 1, (const char*)b, n); if (put) *put = n; return 1; } int fd = fdOf(h); if (fd < 0) { self()->err = 6; return 0; } ssize_t r = write(fd, b, n); if (r < 0) { self()->err = 5; return 0; } if (put) *put = (u32)r; return 1; });
  DEF("FlushFileBuffers", [](u64) -> int { return 1; });
  DEF("SetFilePointerEx", [](u64 h, i64 off, i64* np, u32 how) -> int { int fd = fdOf(h); if (fd < 0) return 0; off_t r = lseek(fd, off, how == 0 ? SEEK_SET : how == 1 ? SEEK_CUR : SEEK_END); if (r < 0) return 0; if (np) *np = r; return 1; });
  DEF("SetFilePointer", [](u64 h, int32_t lo, int32_t* hi, u32 how) -> u32 { int fd = fdOf(h); if (fd < 0) return 0xFFFFFFFFu; i64 off = lo; if (hi) off |= (i64)*hi << 32; off_t r = lseek(fd, off, how == 0 ? SEEK_SET : how == 1 ? SEEK_CUR : SEEK_END); if (hi) *hi = (int32_t)(r >> 32); return (u32)r; });
  DEF("GetFileSizeEx", [](u64 h, i64* sz) -> int { struct stat st; int fd = fdOf(h); if (fd < 0 || fstat(fd, &st)) return 0; *sz = st.st_size; return 1; });
  DEF("GetFileSize", [](u64 h, u32* hi) -> u32 { struct stat st; int fd = fdOf(h); if (fd < 0 || fstat(fd, &st)) return 0xFFFFFFFFu; if (hi) *hi = (u32)((u64)st.st_size >> 32); return (u32)st.st_size; });
  DEF("SetEndOfFile", [](u64 h) -> int { int fd = fdOf(h); return fd >= 0 && ftruncate(fd, lseek(fd, 0, SEEK_CUR)) == 0; });
  DEF("GetFileAttributesA", [](const char* p) -> u32 { return attrsOf(p); });
  DEF("GetFileAttributesW", [](const u16* p) -> u32 { return attrsOf(narrow(p)); });
  DEF("GetFileAttributesExW", [](const u16* p, u32, u8* d) -> int { struct stat st; if (isRoot(narrow(p))) { memset(d, 0, 36); *(u32*)d = 0x10; return 1; } if (stat(hostPath(narrow(p).c_str()).c_str(), &st)) { self()->err = 2; if (cfg.trace) rlog("  attrs missing: %s", narrow(p).c_str()); return 0; } if (cfg.trace) rlog("  attrs ok: %s", narrow(p).c_str()); memset(d, 0, 36); *(u32*)d = S_ISDIR(st.st_mode) ? 0x10 : 0x80; *(u64*)(d + 4) = toFiletime(st.st_ctime); *(u64*)(d + 12) = toFiletime(st.st_atime); *(u64*)(d + 20) = toFiletime(st.st_mtime); *(u32*)(d + 28) = (u32)((u64)st.st_size >> 32); *(u32*)(d + 32) = (u32)st.st_size; return 1; });
  DEF("GetFileInformationByHandle", [](u64 h, u8* d) -> int { struct stat st; int fd = fdOf(h); if (fd < 0 || fstat(fd, &st)) return 0; memset(d, 0, 52); *(u32*)d = S_ISDIR(st.st_mode) ? 0x10 : 0x80; *(u64*)(d + 4) = toFiletime(st.st_ctime); *(u64*)(d + 12) = toFiletime(st.st_atime); *(u64*)(d + 20) = toFiletime(st.st_mtime); *(u32*)(d + 32) = (u32)((u64)st.st_size >> 32); *(u32*)(d + 36) = (u32)st.st_size; *(u32*)(d + 40) = 1; return 1; });
  DEF("CreateDirectoryA", [](const char* p, u64) -> int { std::string h = hostPath(p); struct stat st; if (stat(h.c_str(), &st) == 0) { self()->err = 183; return 0; } if (mkdirs(h) && errno != EEXIST) { self()->err = 3; return 0; } return 1; });
  // Unity names its temporary cache folders with a GUID. Left unimplemented it "succeeded" without writing one.
  DEF("CoCreateGuid", [](u8* g) -> u32 {
    static std::mutex m; static std::random_device rd;
    std::lock_guard<std::mutex> l(m);
    for (int i = 0; i < 16; i += 4) { u32 v = rd(); memcpy(g + i, &v, 4); }
    g[7] = (g[7] & 0x0F) | 0x40;  // version 4 (Data3, little endian)
    g[8] = (g[8] & 0x3F) | 0x80;  // variant
    return 0;
  });
  DEF("CreateDirectoryW", [](const u16* p, u64) -> int { std::string h = hostPath(narrow(p).c_str()); cacheTrace("mkdir", h, 0); struct stat st; if (stat(h.c_str(), &st) == 0) { self()->err = 183; return 0; } if (mkdirs(h) && errno != EEXIST) { self()->err = 3; return 0; } return 1; });
  // Unity's asset cache asks for the free space before it stores a bundle: a missing answer means "no room"
  static auto diskFree = [](const std::string& win, u64* avail, u64* total, u64* totalFree) -> int {
    std::string h = win.empty() ? cfg.saveDir : hostPath(win.c_str());
    struct statvfs v;
    while (statvfs(h.c_str(), &v)) {  // a directory that does not exist yet: the volume of its parent
      size_t k = h.find_last_of('/');
      if (errno != ENOENT || k == std::string::npos || k == 0) { self()->err = 3; return 0; }
      h.resize(k);
    }
    if (avail) *avail = (u64)v.f_bavail * v.f_frsize;
    if (total) *total = (u64)v.f_blocks * v.f_frsize;
    if (totalFree) *totalFree = (u64)v.f_bfree * v.f_frsize;
    static std::atomic<int> n{0};
    if (n++ < 5) rlog("disk free: %llu MB at %s", (unsigned long long)((u64)v.f_bavail * v.f_frsize >> 20), h.c_str());
    return 1;
  };
  DEF("GetDiskFreeSpaceExA", [](const char* p, u64* a, u64* t, u64* f) -> int { return diskFree(p ? p : "", a, t, f); });
  DEF("GetDiskFreeSpaceExW", [](const u16* p, u64* a, u64* t, u64* f) -> int { return diskFree(p ? narrow(p) : "", a, t, f); });
  static auto removeDir = [](const std::string& win) -> int {
    if (rmdir(hostPath(win.c_str()).c_str()) == 0) return 1;
    if (errno != ENOENT) fileFail("remove directory", hostPath(win.c_str()));
    self()->err = errno == ENOTEMPTY || errno == EEXIST ? 145 : errno == ENOENT ? 2 : 5;
    return 0;
  };
  DEF("RemoveDirectoryA", [](const char* p) -> int { return removeDir(p); });
  DEF("RemoveDirectoryW", [](const u16* p) -> int { return removeDir(narrow(p)); });
  static auto removeFile = [](const std::string& h) -> int {
    if (share::busy(h.c_str())) { cacheTrace("delete refused, in use", h, 0); self()->err = 32; return 0; }
    // An entry of Unity's asset cache is in use while its __lock is held. Unity closes __data between reads, and its cache
    // cleaner then removed it from under a mounted bundle: every later read gave 0 bytes (pink shaders).
    size_t slash = h.find_last_of('/');
    if (h.find("/Roaming/Unity/") != std::string::npos && h.find("/Roaming/Unity/Temp/") == std::string::npos &&
        slash != std::string::npos && h.compare(slash + 1, std::string::npos, "__lock") && share::busy((h.substr(0, slash) + "/__lock").c_str())) {
      cacheTrace("delete refused, entry locked", h, 0); self()->err = 32; return 0;
    }
    if (unlink(h.c_str()) == 0) { cacheTrace("delete", h, 1); return 1; }
    if (errno != ENOENT) fileFail("delete", h);
    self()->err = winError(errno);
    return 0;
  };
  DEF("DeleteFileA", [](const char* p) -> int { return removeFile(hostPath(p)); });
  DEF("DeleteFileW", [](const u16* p) -> int { return removeFile(hostPath(narrow(p).c_str())); });
  DEF("MoveFileExW", [](const u16* a, const u16* b, u32) -> int {
    if (!b) { self()->err = 2; return 0; }
    std::string from = hostPath(narrow(a).c_str()), to = hostPath(narrow(b).c_str());
    if (share::busy(from.c_str()) || share::busy(to.c_str())) { cacheTrace("rename refused, in use", from, 0); self()->err = 32; return 0; }
    if (rename(from.c_str(), to.c_str()) == 0) { cacheTrace("rename from", from, 1); cacheTrace("rename to", to, 1); return 1; }
    cacheTrace("rename failed, to", to, 0);
    if (from.empty()) rlog("cache: rename with an empty source");
    fileFail("rename", from + " -> " + to);
    self()->err = winError(errno); return 0;
  });
  DEF("ReplaceFileW", [](const u16* dst, const u16* src, const u16* backup, u32, void*, void*) -> int {
    std::string d = hostPath(narrow(dst).c_str()), s = hostPath(narrow(src).c_str());
    if (access(s.c_str(), F_OK) || access(d.c_str(), F_OK)) { self()->err = 2; return 0; }
    if (backup && rename(d.c_str(), hostPath(narrow(backup).c_str()).c_str())) { self()->err = 5; return 0; }
    if (rename(s.c_str(), d.c_str())) { self()->err = 5; return 0; }
    return 1;
  });
  DEF("SetFileAttributesW", [](const u16*, u32) -> int { return 1; });
  // directory search. WIN32_FIND_DATAW: attributes 0, times 4/12/20, size 28/32, name 44 (260 chars), 592 bytes
  static std::mutex findM; static std::map<u64, std::pair<std::vector<std::string>, size_t>> finds; static u64 findNext = 0x70000000;
  static auto fill = [](const std::string& path, u8* d) {
    struct stat st{}; stat(path.c_str(), &st);
    memset(d, 0, 592);
    *(u32*)d = S_ISDIR(st.st_mode) ? 0x10 : 0x80;
    u64 ft = toFiletime(st.st_mtime);
    for (int o : {4, 12, 20}) memcpy(d + o, &ft, 8);
    *(u32*)(d + 28) = (u32)((u64)st.st_size >> 32); *(u32*)(d + 32) = (u32)st.st_size;
    std::string n = path.substr(path.find_last_of('/') + 1);
    auto w = widen(n.c_str(), n.size());
    memcpy(d + 44, w.data(), std::min<size_t>(w.size(), 259) * 2);
  };
  static auto findFirst = [](const u16* pattern, u8* data) -> u64 {
    std::string p = hostPath(narrow(pattern).c_str());
    for (auto& c : p) if (c == '\\') c = '/';
    size_t k = p.find_last_of('/');
    std::string dir = k == std::string::npos ? "." : p.substr(0, k), mask = p.substr(k + 1);
    if (mask == "*.*") mask = "*";
    std::vector<std::string> hits;
    if (DIR* dp = opendir(dir.c_str())) {
      while (dirent* e = readdir(dp)) if (!fnmatch(mask.c_str(), e->d_name, FNM_CASEFOLD)) hits.push_back(dir + "/" + e->d_name);
      closedir(dp);
    }
    if (hits.empty()) { self()->err = 2; return ~0ull; }
    std::sort(hits.begin(), hits.end());
    fill(hits[0], data);
    std::lock_guard<std::mutex> l(findM);
    finds[++findNext] = {std::move(hits), 1};
    return findNext;
  };
  DEF("FindFirstFileW", [](const u16* p, u8* d) -> u64 { return findFirst(p, d); });
  DEF("FindFirstFileExW", [](const u16* p, int, u8* d, int, void*, u32) -> u64 { return findFirst(p, d); });
  DEF("FindNextFileW", [](u64 h, u8* d) -> int {
    std::lock_guard<std::mutex> l(findM);
    auto it = finds.find(h);
    if (it == finds.end()) { self()->err = 6; return 0; }
    if (it->second.second >= it->second.first.size()) { self()->err = 18; return 0; }  // ERROR_NO_MORE_FILES
    fill(it->second.first[it->second.second++], d);
    return 1;
  });
  DEF("FindClose", [](u64 h) -> int { std::lock_guard<std::mutex> l(findM); finds.erase(h); return 1; });
  // synchronisation, second part
  DEF("InitializeConditionVariable", [](u64 p) { *(u64*)p = 0; });
  DEF("WakeConditionVariable", [](u64 p) { cvWake(p, 1); });
  DEF("WakeAllConditionVariable", [](u64 p) { cvWake(p, INT_MAX); });
  DEF("SleepConditionVariableSRW", [](u64 cv, u64 l, u32 ms, u32) -> int { return cvSleep(cv, l, ms); });
  DEF("SleepConditionVariableCS", [](u64 cv, u64 l, u32 ms) -> int { return cvSleep(cv, l, ms); });
  DEF("InitOnceExecuteOnce", [](u64* once, u64 fn, u64 param, u64* ctx) -> int { if (*once) return 1; u64 r = guest_call(fn, {(u64)once, param, (u64)ctx}); if (r) *once = 1; return r != 0; });
  DEF("InitOnceBeginInitialize", [](u64* once, u32, int* pending, u64*) -> int { *pending = *once ? 0 : 1; return 1; });
  DEF("InitOnceComplete", [](u64* once, u32, u64) -> int { *once = 1; return 1; });
  auto mkMutex = [](u64, int owned, void*) -> u64 { Obj* o = new Obj; o->kind = 1; o->manual = false; o->sig = !owned; return newHandle(o); };
  DEF("CreateMutexA", +mkMutex);
  DEF("CreateMutexW", +mkMutex);
  DEF("ReleaseMutex", [](u64 h) -> int { Obj* o = getObj(h); if (!o) return 0; { std::lock_guard<std::mutex> l(o->m); o->sig = true; } o->cv.notify_one(); return 1; });
}
