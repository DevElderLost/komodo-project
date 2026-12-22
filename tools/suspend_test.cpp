// PC test (x86-64) of SuspendThread / ResumeThread / GetThreadContext the way Mono's collector uses them.
// The real runtime is linked; host_run runs native stand-ins instead of translated code.
#include "rt.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

extern "C" void guest_spin(volatile u64* counter, volatile int* stop);
extern "C" char __start_guestcode[], __stop_guestcode[];
asm(".section guestcode,\"ax\",@progbits\n.globl guest_spin\nguest_spin:\n push %r12\n movabs $0x1122334455667788,%r12\n1: lock incq (%rdi)\n cmpl $0,(%rsi)\n je 1b\n pop %r12\n ret\n.previous");

u64 g_hostcallAddr = (u64)rt_hostcall, g_trapAddr = (u64)rt_trap;
void* host_reserve(u64 a, size_t n) { void* p = mmap((void*)a, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0); if (p != (void*)a) fatal("mmap"); return p; }
void host_code(u8*, size_t) {}
void host_code_rwx(u8*, size_t) {}
void rt_exit(int c) { _exit(c); }
void* host_vulkan_proc(const char*, u64) { return nullptr; }
u64 host_native_window() { return 0; }
u32 host_window_generation() { return 0; }
u64 host_wait_window() { return 0; }

static const char* kNames[] = {"CreateThread", "SuspendThread", "ResumeThread", "GetThreadContext", "Sleep", "DuplicateHandle", "GetCurrentThread", "FindFirstFileExW", "FindNextFileW", "FindClose", "WaitForSingleObject", "GetDiskFreeSpaceExA", "RemoveDirectoryW", "CreateDirectoryW"};
enum { CREATE, SUSPEND, RESUME, CONTEXT, SLEEP, DUP, CURRENT, FINDFIRST, FINDNEXT, FINDCLOSE, WAIT, DISKFREE, RMDIR, MKDIR };
enum : u32 { MAIN = 16, SPIN = 32, SLEEPER = 48 };

static u64 api(Ctx* c, int fn, u64 a = 0, u64 b = 0, u64 d = 0, u64 e = 0, u64 f = 0, u64 g = 0) {
  u64 sp = c->gpr[4];
  static thread_local u64 frame[16];  // Win64: arguments 5, 6, ... at rsp + 0x28, 0x30, ...
  frame[0] = 0; frame[5] = f; frame[6] = g;
  c->gpr[1] = a; c->gpr[2] = b; c->gpr[8] = d; c->gpr[9] = e; c->gpr[4] = (u64)frame;
  rt_hostcall(c, fn);
  c->gpr[4] = sp;
  return c->gpr[0];
}
static volatile u64 g_spins, g_sleeps;
static volatile int g_stop;
static std::atomic<u64> g_dup{0};
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); _exit(1); } } while (0)

static bool frozen(volatile u64& n) { u64 a = n; usleep(300); return n == a; }
static void moves(volatile u64& n) { u64 a = n; for (int i = 0; i < 20000 && n == a; i++) usleep(100); CHECK(n != a); }

static void scenario(Ctx* c) {
  park_init((u64)__start_guestcode, (u64)__stop_guestcode);
  u64 spin = api(c, CREATE, 0, 0, Recomp::BASE + SPIN, 0, 4 /* suspended */, 0);
  CHECK(spin);
  usleep(2000); CHECK(g_spins == 0);
  CHECK(api(c, SUSPEND, spin) == 1); CHECK(api(c, RESUME, spin) == 2); CHECK(api(c, RESUME, spin) == 1);
  moves(g_spins);
  alignas(16) static u8 context[1232];
  for (int i = 0; i < 3000; i++) {  // stopped in "translated code"
    CHECK(api(c, SUSPEND, spin) == 0);
    if (i % 100 == 0) CHECK(frozen(g_spins));
    memset(context, 0, sizeof context);
    CHECK(api(c, CONTEXT, spin, (u64)context) == 1);
    CHECK(*(u64*)(context + 0x78 + 8 * 12) == 0x1122334455667788ull);  // R12
    CHECK(api(c, RESUME, spin) == 1);
    if (i % 100 == 0) moves(g_spins);
  }
  puts("ok  stop in translated code, 3000 cycles, registers correct");
  u64 sl = api(c, CREATE, 0, 0, Recomp::BASE + SLEEPER, 0, 0, 0);
  while (!g_dup) usleep(100);
  for (int i = 0; i < 500; i++) {  // inside the runtime, through the handle from DuplicateHandle(GetCurrentThread())
    CHECK(api(c, SUSPEND, g_dup) == 0);
    CHECK(api(c, CONTEXT, g_dup, (u64)context) == 1);
    usleep(1500); if (i % 50 == 0) CHECK(frozen(g_sleeps));
    CHECK(api(c, RESUME, g_dup) == 1);
  }
  moves(g_sleeps);
  puts("ok  stop inside a system call, 500 cycles, through a duplicated handle");
  g_stop = 1;
  CHECK(api(c, WAIT, spin, 5000) == 0); CHECK(api(c, WAIT, sl, 5000) == 0);
  CHECK(api(c, SUSPEND, spin) == 0xFFFFFFFFu);
  puts("ok  threads end, a finished thread cannot be suspended");

  close(open("/tmp/sus_a.dll", O_CREAT | O_WRONLY, 0644)); close(open("/tmp/sus_b.dll", O_CREAT | O_WRONLY, 0644));
  static const u16* pat = (const u16*)u"Z:\\sus_*.DLL";
  cfg.gameDir = "/tmp";
  static u8 fd[592];
  u64 h = api(c, FINDFIRST, (u64)pat, 0, (u64)fd, 0, 0, 0);
  CHECK(h != ~0ull); CHECK(((u16*)(fd + 44))[4] == 'a');
  CHECK(api(c, FINDNEXT, h, (u64)fd) == 1); CHECK(((u16*)(fd + 44))[4] == 'b');
  CHECK(api(c, FINDNEXT, h, (u64)fd) == 0); CHECK(api(c, FINDCLOSE, h) == 1);
  puts("ok  FindFirstFileExW / FindNextFileW");

  static u64 avail, total, unused;
  static const char* missing = "C:\\not\\made\\yet";
  CHECK(api(c, DISKFREE, (u64)missing, (u64)&avail, (u64)&total, (u64)&unused) == 1);
  CHECK(avail > 0 && avail <= total);
  static const u16* dir = (const u16*)u"Z:\\sus_dir";
  api(c, MKDIR, (u64)dir);
  CHECK(api(c, RMDIR, (u64)dir) == 1); CHECK(api(c, RMDIR, (u64)dir) == 0);
  puts("ok  GetDiskFreeSpaceExA / RemoveDirectoryW");
}

void host_run(Ctx* c, u64 va, const void*, int) {
  u32 r = (u32)(va - Recomp::BASE);
  if (r == MAIN) scenario(c);
  if (r == SPIN) guest_spin(&g_spins, &g_stop);
  if (r == SLEEPER) {
    static u64 out;
    api(c, DUP, ~0ull, api(c, CURRENT), ~0ull, (u64)&out, 0, 0);
    g_dup = out;
    while (!g_stop) { api(c, SLEEP, 1); g_sleeps = g_sleeps + 1; }
  }
  c->gpr[0] = 0;
}

int main() {
  static Recomp r;
  r.mods.push_back({"test.exe", 0, 4096, MAIN, 0, 0, 0, 0, 0});
  r.image.assign(4096, 0);
  r.code.assign(8, 0xD65F03C0u);
  for (u32 e : {MAIN, SPIN, SLEEPER}) r.map.push_back({e, 1});
  for (const char* n : kNames) r.imports.push_back({"kernel32.dll", n, 0, false});
  cfg.saveDir = "/tmp/sus-save";
  static std::string err;
  if (!rt_start(r, err)) { puts(err.c_str()); return 1; }
  return 0;
}
