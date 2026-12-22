#include "rt_suspend.h"
#include <cerrno>
#include <csignal>
#include <ctime>
#include <mutex>
#include <ucontext.h>
namespace {
enum { PARKED = 1, IN_HOST = 2, RETRY = 3 };
uint64_t g_lo, g_hi;
int g_sig;
std::mutex g_m;
thread_local Park* t_park;
void nap(long us) { timespec t{0, us * 1000}; nanosleep(&t, nullptr); }
void onSuspend(int, siginfo_t*, void* u) {
  Park* p = t_park;
  if (!p || p->count.load() <= 0) return;
  int saved = errno;
  auto& m = ((ucontext_t*)u)->uc_mcontext;
#if defined(__aarch64__)
  uint64_t pc = m.pc;
#else  // x86-64: only for the test on a PC (tools/suspend_test.cpp)
  uint64_t pc = (uint64_t)m.gregs[REG_RIP];
#endif
  if (p->inHost.load()) p->ack = IN_HOST;
  else if (pc >= g_lo && pc < g_hi) {
#if defined(__aarch64__)
    for (int i = 0; i < 16; i++) p->gpr[i] = m.regs[i];  // guest registers live in x0..x15
#else
    static const int r[16] = {REG_RAX, REG_RCX, REG_RDX, REG_RBX, REG_RSP, REG_RBP, REG_RSI, REG_RDI, REG_R8, REG_R9, REG_R10, REG_R11, REG_R12, REG_R13, REG_R14, REG_R15};
    for (int i = 0; i < 16; i++) p->gpr[i] = (uint64_t)m.gregs[r[i]];
#endif
    do { p->ack = PARKED; nap(100); } while (p->count.load() > 0);
  } else p->ack = RETRY;  // on the way between the two: ask again
  errno = saved;
}
}  // namespace

void park_init(uint64_t lo, uint64_t hi) {
  g_lo = lo; g_hi = hi;
  g_sig = SIGRTMIN + 6;
  struct sigaction sa = {};
  sa.sa_sigaction = onSuspend; sa.sa_flags = SA_SIGINFO | SA_RESTART;
  sigaction(g_sig, &sa, nullptr);
}
void park_attach(Park* p, uint64_t* gpr) { p->gpr = gpr; p->th = pthread_self(); t_park = p; p->alive = true; }
void park_detach(Park* p) { std::lock_guard<std::mutex> l(g_m); p->alive = false; t_park = nullptr; }
void park_leave_host(Park* p) {
  for (;;) {
    p->inHost = 0;
    if (p->count.load() <= 0) return;
    p->inHost = 1;
    while (p->count.load() > 0) nap(100);
  }
}
int park_suspend(Park* p) {
  std::lock_guard<std::mutex> l(g_m);
  if (!p->alive) return -1;
  int prev = p->count.fetch_add(1);
  if (pthread_equal(p->th, pthread_self())) return prev;  // stops when the call returns
  for (int attempt = 0; attempt < 2000; attempt++) {
    if (p->inHost.load()) return prev;
    p->ack = 0;
    if (pthread_kill(p->th, g_sig)) break;
    int a = 0;
    for (int i = 0; i < 100 && !(a = p->ack.load()); i++) nap(20);
    if (a == PARKED || a == IN_HOST) return prev;
    nap(50);
  }
  p->count.fetch_sub(1);
  return -1;
}
int park_resume(Park* p) {
  std::lock_guard<std::mutex> l(g_m);
  int prev = p->count.load();
  if (prev > 0) p->count.fetch_sub(1);
  return prev;
}
