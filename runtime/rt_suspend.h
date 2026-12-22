// SuspendThread / ResumeThread for guest threads (Mono's garbage collector stops the world with them).
// A thread in translated code is stopped by a signal. A thread inside the runtime is not interrupted (it may hold
// host locks); its registers are already in Ctx and it waits before it goes back into translated code.
#pragma once
#include <atomic>
#include <cstdint>
#include <pthread.h>
struct Park {
  std::atomic<int> count{0}, inHost{1}, ack{0};
  std::atomic<bool> alive{false};
  pthread_t th{};
  uint64_t* gpr = nullptr;  // rax, rcx, rdx, rbx, rsp, rbp, rsi, rdi, r8..r15
};
// [codeLo, codeHi) is translated code; the transition stubs of the translator must lie below codeLo
void park_init(uint64_t codeLo, uint64_t codeHi);
void park_attach(Park* p, uint64_t* gpr);  // on the thread itself
void park_detach(Park* p);
void park_leave_host(Park* p);             // waits while suspended
int park_suspend(Park* p);                 // previous count, -1 on failure
int park_resume(Park* p);                  // previous count
struct HostScope {
  Park* p; int prev;
  explicit HostScope(Park* park) : p(park), prev(park->inHost.exchange(1)) {}
  ~HostScope() { if (!prev) park_leave_host(p); }
};
