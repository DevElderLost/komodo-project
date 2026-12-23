// The Android host: the game runs on its own thread inside the app. Log: logcat and <game folder>/run_<mode>.log (the screen of GameActivity shows its end).
#include "rt.h"
#include "../native/modules.h"
#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <adrenotools/driver.h>
#include <dlfcn.h>
#include <errno.h>
#include <jni.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

u64 g_hostcallAddr = (u64)rt_hostcall, g_trapAddr = (u64)rt_trap;
extern void (*rt_log_sink)(const char*);
extern int g_screenW, g_screenH;
extern ptrdiff_t g_dynDelta;
extern const char* const kDynamicNames[];
u64 dbt_guest_of(u64 hostPc, u64* blockVa);
void dbt_history();
void dbt_set_cache(const std::string& path);
u32 dbt_report();
u32 dbt_count();
void rt_where();
extern std::atomic<int> g_frames;
int rt_vulkan_frames();  // rt_vulkan.cpp
void dbt_names(u64 guestSp, u64 obj);
void gles_names(std::vector<std::string>& dyn);
void reg_gles();
void audio_names(std::vector<std::string>& dyn);  // xaudio2.cpp
void reg_audio();

static Recomp g_rec;
static u8* g_codeAt; static size_t g_codeLen;
static ANativeWindow* g_window;  // guarded by g_windowMutex: Android takes the surface away and hands out a new one
static std::mutex g_windowMutex;
static std::condition_variable g_windowCv;
static u32 g_windowGen;          // goes up with every new window
static void* g_vk;
static FILE* g_logFile;
static std::string g_hookDir, g_driverDir, g_driverName;  // a custom Vulkan driver (Turnip), see GameActivity

static void sink(const char* s) { if (g_logFile) { fputs(s, g_logFile); fputc('\n', g_logFile); fflush(g_logFile); } }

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
// Code that is translated while the game runs. Some phones refuse memory that is writable and executable; then the same pages are mapped twice (memfd).
void host_code_rwx(u8* p, size_t n) {
  if (mprotect(p, n, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) { g_dynDelta = 0; rlog("dynamic code area: writable and executable"); return; }
  int fd = (int)syscall(__NR_memfd_create, "komodo-jit", 0);
  if (fd < 0 || ftruncate(fd, (off_t)n)) fatal("no executable memory for run-time translation: %s", strerror(errno));
  if (mmap(p, n, PROT_READ | PROT_EXEC, MAP_SHARED | MAP_FIXED, fd, 0) == MAP_FAILED) fatal("cannot map the code area: %s", strerror(errno));
  void* rw = mmap(nullptr, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (rw == MAP_FAILED) fatal("cannot map the code area for writing: %s", strerror(errno));
  g_dynDelta = (u8*)rw - p;
  rlog("dynamic code area: two mappings of one memfd");
}
void host_run(Ctx* c, u64, const void* code, int) { ((void (*)(Ctx*, const void*))(c->codeBase + g_rec.enterOff))(c, code); }
void rt_exit(int c) { rlog("the game ended with code %d", c); fflush(stderr); _exit(c); }

void* host_vulkan_proc(const char* name, u64 instance) {
  if (!g_vk && !g_driverName.empty()) {
    g_vk = adrenotools_open_libvulkan(RTLD_NOW, ADRENOTOOLS_DRIVER_CUSTOM, nullptr, g_hookDir.c_str(), g_driverDir.c_str(), g_driverName.c_str(), nullptr, nullptr);
    rlog("custom Vulkan driver %s%s: %s", g_driverDir.c_str(), g_driverName.c_str(), g_vk ? "loaded" : "FAILED, using the driver of the phone");
  }
  if (!g_vk) { g_vk = dlopen("libvulkan.so", RTLD_NOW); if (!g_vk) { rlog("libvulkan.so: %s", dlerror()); return nullptr; } }
  typedef void* (*Gipa)(u64, const char*);
  static Gipa gipa = (Gipa)dlsym(g_vk, "vkGetInstanceProcAddr");
  if (!gipa) return nullptr;
  void* f = gipa(instance, name);
  return f ? f : dlsym(g_vk, name);
}
u64 host_native_window() { std::lock_guard<std::mutex> l(g_windowMutex); return (u64)g_window; }
u32 host_window_generation() { std::lock_guard<std::mutex> l(g_windowMutex); return g_windowGen; }
// blocks while the app has no surface (in the background, screen off), so that rendering pauses instead of failing
u64 host_wait_window() {
  std::unique_lock<std::mutex> l(g_windowMutex);
  if (!g_window) {
    rlog("surface: none, rendering waits");
    g_windowCv.wait(l, [] { return g_window != nullptr; });
    rlog("surface: back, rendering goes on");
  }
  return (u64)g_window;
}

static u32 guestOf(u64 pc) {
  if (!g_codeAt || pc < (u64)g_codeAt || pc >= (u64)g_codeAt + g_codeLen) return 0;
  u32 off = (u32)(pc - (u64)g_codeAt), best = 0, va = 0;
  for (auto& m : g_rec.map) if (m.second <= off && m.second >= best && m.first < Recomp::THUNKS) { best = m.second; va = m.first; }
  return va;
}
const char* rt_vulkan_call();  // rt_vulkan.cpp
// In translated code the guest registers live in x0-x15 (x4 is the guest stack pointer).
static void dumpCrash(const mcontext_t& m) {
  static const char* n[16] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"};
  for (int k = 0; k < 16; k += 4)
    rlog("%s=%llx %s=%llx %s=%llx %s=%llx", n[k], (unsigned long long)m.regs[k], n[k + 1], (unsigned long long)m.regs[k + 1], n[k + 2], (unsigned long long)m.regs[k + 2], n[k + 3], (unsigned long long)m.regs[k + 3]);
  rlog("host x16=%llx x17=%llx x19=%llx lr=%llx insn=%08x", (unsigned long long)m.regs[16], (unsigned long long)m.regs[17], (unsigned long long)m.regs[19], (unsigned long long)m.regs[30], *(const u32*)m.pc);
  dbt_history();
  u64 sp = m.regs[4];
  if (greadable(sp) && greadable(sp + 127))
    for (int k = 0; k < 16; k += 4) rlog("stack+%x: %llx %llx %llx %llx", k * 8, (unsigned long long)((u64*)sp)[k], (unsigned long long)((u64*)sp)[k + 1], (unsigned long long)((u64*)sp)[k + 2], (unsigned long long)((u64*)sp)[k + 3]);
  dbt_names(sp, m.regs[1]);  // rcx: the object of the method that crashed
}
// Says where every thread is, a few times after the start, then only the progress for ten minutes: a game that stops moving does not crash and logs nothing by itself.
static void* watchdog(void*) {
  u32 last = 0, still = 0;
  for (int i = 1; i <= 30; i++) {
    sleep(20);
    rlog("---- after %d s: %d frames drawn", i * 20, g_frames.load() + rt_vulkan_frames());
    u32 n;
    if (i <= 4) { rt_where(); n = dbt_report(); }
    else if ((n = dbt_count()) != last) still = 0;
    else if (still++ % 6 == 0) rt_where();  // nothing moves: where the threads are, again every two minutes
    last = n;
    rlog("---- %u run-time dispatches so far", n);
  }
  return nullptr;
}
// Which library a host address belongs to, and where in it (for llvm-symbolizer)
static void logWhere(const char* what, u64 a) {
  Dl_info d;
  if (dladdr((void*)a, &d) && d.dli_fname) rlog("%s is in %s +0x%llx (%s)", what, d.dli_fname, (unsigned long long)(a - (u64)d.dli_fbase), d.dli_sname ? d.dli_sname : "?");
  else rlog("%s %llx is in no library", what, (unsigned long long)a);
}
static void onSignal(int s, siginfo_t* i, void* u) {
  static volatile sig_atomic_t entered = 0;
  if (entered++) _exit(139);  // a fault while reporting
  if (const char* n = rt_vulkan_call()) rlog("crash inside the Vulkan function %s", n);
  auto& m = ((ucontext_t*)u)->uc_mcontext;
  u32 g = guestOf(m.pc);
  u64 bv = 0;
  if (!g && dbt_guest_of(m.pc, &bv)) rlog("crash in run-time translated code of the block at guest %llx", (unsigned long long)bv);
  rlog("CRASH signal %d code %d address %p pc %llx guest code %x (called from %x)", s, i->si_code, i->si_addr, (unsigned long long)m.pc, g, guestOf(m.regs[30]));
  logWhere("pc", m.pc);
  logWhere("lr", m.regs[30]);
  if (bv) dumpCrash(m);  // after the line above, so that it is in the log even if this fails
  _exit(139);
}

// env.txt in the game folder: one KEY=VALUE per line, # starts a comment (like the environment settings of Winlator).
// DXVK sees them through GetEnvironmentVariable, Turnip through getenv: both run in this process.
static void loadEnvFile(const std::string& path) {
  FILE* f = fopen(path.c_str(), "r");
  if (!f) return;
  auto trim = [](std::string s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
  };
  char line[1024];
  bool first = true;
  while (fgets(line, sizeof line, f)) {
    std::string s = line;
    if (first && s.compare(0, 3, "\xef\xbb\xbf") == 0) s.erase(0, 3);  // BOM of a Windows editor
    first = false;
    s = trim(s);
    size_t eq = s.find('=');
    if (s.empty() || s[0] == '#' || eq == std::string::npos) continue;
    std::string k = trim(s.substr(0, eq)), v = trim(s.substr(eq + 1));
    if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
    if (k.empty()) continue;
    setenv(k.c_str(), v.c_str(), 1);
    rlog("env: %s=%s", k.c_str(), v.c_str());
  }
  fclose(f);
}

struct Start { std::string game, save, files; bool trace; std::string mode; };  // mode: "opengles" or "dxvk_<version>", see Mode.java
// Loads the game's modules and gets their translation from the cache, or translates and saves it.
static bool prepare(const std::string& game, const std::string& files, const std::string& mode, bool force, std::string* out) {
  auto say = [&](const std::string& m, bool ok) { if (out) *out = m; return ok; };
  std::string report;
  auto mods = findGameModules(game, report, cfg.gles);
  rlog("%s", report.c_str());
  if (mods.size() < 3) { rlog("modules are missing: DurangoV2.exe, UnityPlayer.dll and mono.dll are needed"); return say("Modul tidak lengkap: perlu DurangoV2.exe, UnityPlayer.dll, mono.dll", false); }
  for (const char* const* n = kDynamicNames; *n; n++) g_rec.dyn.push_back(*n);
  if (cfg.gles) gles_names(g_rec.dyn);
  audio_names(g_rec.dyn);
  rt_extra_reg = [] { if (cfg.gles) reg_gles(); reg_audio(); };
  std::string err;
  if (!g_rec.load(mods, err)) { rlog("load failed: %s", err.c_str()); return say("Gagal memuat: " + err, false); }
  {  // probes (rt_emu.cpp), each only if the code at its place is the expected one
    // retry: where the guest goes on when the hook asks to read again (the lookup of the file handler), 0 = none
    static const struct { u32 rva; const char* code; u32 id, retry; } probes[] = {
      {0x148706, "\x48\x83\x3b\x00", 1, 0}, {0x397055, "\x8d\x48\x02\xeb", 2, 0}, {0x39706e, "\x33\xd2\xb9\x02", 3, 0x397041},
      {0x397217, "\xc7\x47\x40\x02", 4, 0}, {0x3972ca, "\x48\x3b\x47\x30", 5, 0x3971e6},
      {0x55d562, "\x41\xff\x52\x18", 6, 0}};
    for (auto& p : probes) {
      // only 3 and 5 (the retry of short reads) are needed to play; the others run on hot paths and only write diagnostics
      if (!cfg.verbose && p.id != 3 && p.id != 5) continue;
      u32 at = g_rec.mods[1].rva + p.rva;
      if (!memcmp(&g_rec.image[at], p.code, 4)) { g_rec.hooks.push_back({at, p.retry ? g_rec.mods[1].rva + p.retry : 0, p.id}); rlog("probe %u: on", p.id); }
      else rlog("probe %u: off, other UnityPlayer.dll", p.id);
    }
  }
  std::string cache = files + (cfg.verbose ? "/game_probe5d_" : "/game_probe5_") + mode + ".cache";  // one per mode, so switching does not translate again every time
  if (!force && g_rec.loadCache(cache)) { rlog("translation: read from the cache"); return say("Kode EXE/DLL sudah tersimpan dan masih cocok.", true); }
  rlog("translation: no cache (%s), translating now (about 15 seconds)", g_rec.cacheWhy.c_str());
  g_rec.translate();
  bool saved = g_rec.saveCache(cache);
  rlog("translation: %s", saved ? "cache saved" : "cache NOT saved");
  return say(saved ? "Kode EXE/DLL sudah di-recompile dan disimpan." : "Recompile selesai tetapi GAGAL disimpan (penyimpanan penuh?).", saved || !out);
}
static void* gameMain(void* p) {
  Start* st = (Start*)p;
  // The log lives in the game folder: on Android 11 and later Android/data cannot be opened by file managers, the game folder can.
  const std::string logName = "/run_" + st->mode + ".log";
  std::string logPath = st->game + logName;
  g_logFile = fopen(logPath.c_str(), "w");
  if (!g_logFile) { logPath = st->files + logName; g_logFile = fopen(logPath.c_str(), "w"); }
  rt_log_sink = sink;
  struct sigaction sa = {};
  sa.sa_sigaction = onSignal; sa.sa_flags = SA_SIGINFO | SA_NODEFER;
  for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE}) sigaction(s, &sa, nullptr);
  cfg.gameDir = st->game; cfg.saveDir = st->save; cfg.trace = st->trace;  // trace: the "full log" switch
  if (st->trace) { setenv("DXVK_LOG_LEVEL", "debug", 1); setenv("GL_CHECK", "1", 1); }
  cfg.verbose = st->trace || access((st->game + "/debug.txt").c_str(), F_OK) == 0;  // diagnostics, slower
  rlog("Durango port (komodo), game folder %s, screen %dx%d, log file %s", st->game.c_str(), g_screenW, g_screenH, logPath.c_str());
  cfg.gles = st->mode == "opengles";
  rlog("mode: %s", st->mode.c_str());
  {  // Mesa (Turnip) keeps compiled shaders on disk, so that they are not compiled again at every start. An app has no HOME, so name the folder.
    const std::string dir = st->files + "/shader_cache";
    if (mkdir(dir.c_str(), 0700) && errno != EEXIST) rlog("shader cache: cannot create %s: %s", dir.c_str(), strerror(errno));
    setenv("MESA_SHADER_CACHE_DIR", dir.c_str(), 0);
    setenv("MESA_SHADER_CACHE_DISABLE", "false", 0);
    setenv("MESA_SHADER_CACHE_MAX_SIZE", "512M", 0);
    rlog("shader cache: %s", getenv("MESA_SHADER_CACHE_DIR"));
  }
  loadEnvFile(st->game + "/env.txt");  // before DXVK and the Vulkan driver are loaded; wins over the "full log" defaults
  if (!prepare(st->game, st->files, st->mode, false, nullptr)) return nullptr;
  dbt_set_cache(st->files + "/mono_" + st->mode + ".jit");
  // x86 instructions without a translation; the game stops when it reaches one of them
  for (auto& m : g_rec.st.missing) rlog("translation: not supported: %s (%d)", m.first.c_str(), (int)m.second);
  pthread_t dog;
  if (!pthread_create(&dog, nullptr, watchdog, nullptr)) pthread_detach(dog);
  std::string err;
  if (!rt_start(g_rec, err)) rlog("start failed: %s", err.c_str());
  return nullptr;
}

// The button "Recompile & simpan": the same translation as at the start of the game, without starting it.
extern "C" JNIEXPORT jstring JNICALL Java_com_elder_durango_Runner_precompile(JNIEnv* e, jclass, jstring game, jstring files, jstring mode, jboolean trace) {
  auto s = [&](jstring j) { const char* c = e->GetStringUTFChars(j, nullptr); std::string r = c; e->ReleaseStringUTFChars(j, c); return r; };
  static std::mutex m;
  std::lock_guard<std::mutex> l(m);
  std::string dir = s(game), priv = s(files), md = s(mode), msg;
  g_rec = Recomp();
  cfg.gles = md == "opengles";
  cfg.gameDir = dir;
  cfg.verbose = trace || access((dir + "/debug.txt").c_str(), F_OK) == 0;  // as in gameMain: it decides which cache is used
  prepare(dir, priv, md, true, &msg);
  struct stat st {};
  if (stat((priv + "/mono_" + md + ".jit").c_str(), &st) == 0) msg += "\nCache Mono: " + std::to_string(st.st_size >> 10) + " KB (bertambah sambil bermain).";
  else msg += "\nCache Mono: belum ada, direkam saat game dimainkan.";
  g_rec = Recomp();  // give the memory back
  return e->NewStringUTF(msg.c_str());
}

void rt_touch(int phase, int id, float x, float y);  // rt_user.cpp
extern "C" JNIEXPORT void JNICALL Java_com_elder_durango_Runner_touch(JNIEnv*, jclass, jint phase, jint id, jfloat x, jfloat y) { rt_touch(phase, id, x, y); }

extern "C" JNIEXPORT void JNICALL Java_com_elder_durango_Runner_surface(JNIEnv* e, jclass, jobject surface) {
  ANativeWindow* w = surface ? ANativeWindow_fromSurface(e, surface) : nullptr;
  ANativeWindow* old;
  {
    std::lock_guard<std::mutex> l(g_windowMutex);
    old = g_window; g_window = w;
    if (w) g_windowGen++;
  }
  g_windowCv.notify_all();
  if (old) ANativeWindow_release(old);  // a VkSurfaceKHR made from it keeps its own reference
  rlog("surface: %s", w ? "created" : "destroyed");
}
extern "C" JNIEXPORT void JNICALL Java_com_elder_durango_Runner_start(JNIEnv* e, jclass, jstring game, jstring save, jstring files, jobject surface, jboolean trace, jstring hookDir, jstring driverDir, jstring driverName, jstring mode) {
  auto s = [&](jstring j) { const char* c = e->GetStringUTFChars(j, nullptr); std::string r = c; e->ReleaseStringUTFChars(j, c); return r; };
  Start* st = new Start{s(game), s(save), s(files), (bool)trace, s(mode)};
  g_hookDir = s(hookDir); g_driverDir = s(driverDir); g_driverName = s(driverName);
  g_window = ANativeWindow_fromSurface(e, surface);
  if (g_window) { g_screenW = ANativeWindow_getWidth(g_window); g_screenH = ANativeWindow_getHeight(g_window); }
  pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setstacksize(&at, 64u << 20);
  pthread_t th;
  pthread_create(&th, &at, gameMain, st);
  pthread_detach(th);
}
