// Runtime that stands in for Windows underneath the translated game. Shared by the PC test host and the Android app.
#pragma once
#include "../recomp/recomp.h"
#include "rt_suspend.h"
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64; typedef int64_t i64; typedef int32_t i32;

struct Config {
  std::string gameDir, saveDir;   // host directories
  bool trace = false;             // log the first calls of every system function
  bool strict = false;            // stop at the first import without implementation (default: log it once and return 0)
  bool verbose = false;           // list every import that has no implementation yet
  bool gles = false;              // Direct3D 11 on OpenGL ES (d3d.cpp) in place of the game's d3d11.dll and dxgi.dll
};
extern Config cfg;

void rlog(const char* fmt, ...);
[[noreturn]] void fatal(const char* fmt, ...);

// guest-visible memory
void* galloc(size_t n, size_t align = 16);
void gfree(void* p);
bool greadable(u64 p);  // in the memory of the game, so reading it cannot fail
void rt_prejit_start(const std::string& gameDir);  // rt_prejit.cpp
size_t gsize(void* p);
const char* gstr(const char* s);  // interned copy in guest memory

// host specific layer
void* host_reserve(u64 wantAddr, size_t n);       // fixed-address, zeroed, readable and writable
void host_run(Ctx* c, u64 entry, const void* code, int depth);  // call the translator's enter stub
void host_code(u8* code, size_t n);                 // the translated code is in place
extern u64 g_hostcallAddr, g_trapAddr;
extern "C" void rt_hostcall(Ctx* c, u32 index);
extern "C" void rt_trap(Ctx* c, u64 guestAddr);

// guest threads and calls
struct Thread { Ctx* ctx; int depth; u32 id; u8* stack; u8* teb; int err; Park park; void* obj; };
Thread* self();  // attaches the calling host thread when needed
u64 guest_call(u64 va, std::initializer_list<u64> args = {});
u64 rva(u64 va);
bool rt_start(Recomp& r, std::string& err);  // loads the image and starts the game on this thread
[[noreturn]] void rt_exit(int code);
[[noreturn]] void rt_exit_thread(u32 code);  // ends the calling guest thread
std::string hostPath(const char* win);

typedef std::function<void(Ctx*)> Shim;
std::unordered_map<std::string, Shim>& shims();
extern bool rt_audio;                       // the host provides XAudio2 (xaudio2.cpp)
void reg_win(); void reg_crt(); void reg_shell(); void reg_user(); void reg_vulkan(); void reg_net();
void host_code_rwx(u8* p, size_t n);  // memory that is written and executed (translated at run time)
void dbt_init(u8* code, u8* dyn, size_t cap, const Recomp& r);
extern "C" void rt_dispatch(Ctx* c, u64 va);
void rt_guest_out(int fd, const char* p, size_t n);
void rt_dump_thread_reads(const char* tag);  // the last file reads of this thread, into the log
void rt_emulate(Ctx* c, u32 id);  // instructions that the translator leaves to the runtime (cpuid, pushfq, popfq)

// ---- Win64 calling convention glue: plain typed lambdas become shims
template <class T> T getArg(Ctx* c, int i) {
  T v{};
  if constexpr (std::is_floating_point_v<T>) {
    if (i < 4) memcpy(&v, c->xmm[i], sizeof v); else memcpy(&v, (void*)(c->gpr[4] + 8 + 8 * i), sizeof v);
  } else {
    static const int r[4] = {1, 2, 8, 9};
    u64 x = i < 4 ? c->gpr[r[i]] : *(u64*)(c->gpr[4] + 8 + 8 * i);
    if constexpr (std::is_pointer_v<T>) v = (T)x; else v = (T)x;
  }
  return v;
}
template <class R, class... A, size_t... K> void callShim(Ctx* c, R (*f)(A...), std::index_sequence<K...>) {
  if constexpr (std::is_void_v<R>) f(getArg<A>(c, K)...);
  else {
    R r = f(getArg<A>(c, K)...);
    if constexpr (std::is_floating_point_v<R>) { memset(c->xmm[0], 0, 16); memcpy(c->xmm[0], &r, sizeof r); }
    else if constexpr (std::is_pointer_v<R>) c->gpr[0] = (u64)r;
    else if constexpr (std::is_signed_v<R>) c->gpr[0] = sizeof(R) < 8 ? (u64)(u32)(int32_t)r : (u64)r;
    else c->gpr[0] = (u64)r;
  }
}
template <class R, class... A> void def(const char* n, R (*f)(A...)) {
  shims()[n] = [f](Ctx* c) { callShim(c, f, std::index_sequence_for<A...>{}); };
}
#define DEF(name, ...) def(name, +__VA_ARGS__)
template <class R, class... A> Shim mk(R (*f)(A...)) { return [f](Ctx* c) { callShim(c, f, std::index_sequence_for<A...>{}); }; }
u64 thunk_new(const std::string& label, Shim s);  // guest-callable address for a shim (OpenGL ES renderer only)
extern void (*rt_extra_reg)();                    // set by the host: more system functions to register
inline void raw(const char* n, Shim s) { shims()[n] = std::move(s); }
// loaded modules by name (lower case, with extension) -> image base
const Recomp& rt_recomp();
u64 module_base(const std::string& name);
u64 module_export(u64 base, const char* name);
