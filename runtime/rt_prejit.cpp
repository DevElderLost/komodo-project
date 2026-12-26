// Full pre-compile of the game's C# code: a second thread makes Mono compile every method of the listed assemblies and
// translates the result to ARM64 (dbt_prepare), so that nothing is left to do when a method runs for the first time.
// Off unless the game folder holds prejit.txt. Lines of that file (all optional):
//   an assembly name without ".dll" (default: Assembly-CSharp), or  pause=N  (milliseconds of rest after every 20 methods, default 5)
// A method that takes the app down is found again in prejit_state.txt at the next start and put into prejit_skip.txt.
#include "rt.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <thread>
#include <vector>

bool dbt_prepare(u64 lo, u64 hi);  // rt_dbt.cpp
size_t dbt_code_bytes();           // translated code made while running

// Mono runs static constructors while it compiles. Running them ahead of time would be in the wrong order (and fails for
// some classes), and asking it not to (run_cctors = 0) gives code that never runs them at all. So only methods listed in
// <assembly>.prejit, found by looking through the DLL (tools/prejit_list.cs) to touch none, are compiled.
static void rest(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
static u64 freeMB() {
  u64 v = ~0ull >> 10;
  if (FILE* f = fopen("/proc/meminfo", "r")) {
    char l[128];
    while (fgets(l, sizeof l, f)) if (!strncmp(l, "MemAvailable:", 13)) { v = strtoull(l + 13, nullptr, 10); break; }
    fclose(f);
  }
  return v >> 10;
}

static void prejit(std::string dir, std::vector<std::string> names, int pause) {
  rest(8000);  // the main thread attaches the process and starts Mono first
  Thread* me = self();
  HostScope host(&me->park);  // this thread waits in native code: the garbage collector may stop it there at any time
  u64 mono = 0;
  while (!(mono = module_base("mono.dll"))) rest(500);
#define MONO(f) const u64 f = module_export(mono, #f); if (!f) { rlog("prejit: %s not found", #f); return; }
  MONO(mono_get_root_domain) MONO(mono_thread_attach) MONO(mono_image_loaded) MONO(mono_image_get_table_rows) MONO(mono_get_method)
  MONO(mono_method_get_class) MONO(mono_method_get_flags) MONO(mono_class_is_generic) MONO(unity_mono_method_is_generic)
  MONO(mono_compile_method) MONO(mono_jit_info_table_find) MONO(mono_jit_info_get_code_size)
#undef MONO
  u64 domain = 0;
  while (!(domain = guest_call(mono_get_root_domain))) rest(500);
  rest(2000);
  guest_call(mono_thread_attach, {domain});

  const std::string statePath = dir + "/prejit_state.txt", skipPath = dir + "/prejit_skip.txt";
  std::set<std::string> skip;
  char line[256];
  if (FILE* f = fopen(skipPath.c_str(), "r")) { while (fgets(line, sizeof line, f)) { line[strcspn(line, "\r\n")] = 0; skip.insert(line); } fclose(f); }
  if (FILE* f = fopen(statePath.c_str(), "r")) {  // the last run ended while this method was being compiled
    if (fgets(line, sizeof line, f)) {
      line[strcspn(line, "\r\n")] = 0;
      if (*line && skip.insert(line).second)
        if (FILE* s = fopen(skipPath.c_str(), "a")) { fprintf(s, "%s\n", line); fclose(s); rlog("prejit: skipping from now on: %s", line); }
    }
    fclose(f);
  }

  u64 iflagsAt = (u64)galloc(16);
  bool translate = true;
  for (auto& name : names) {
    u64 image = 0;
    for (int i = 0; i < 600 && !(image = guest_call(mono_image_loaded, {(u64)gstr(name.c_str())})); i++) rest(500);
    if (!image) { rlog("prejit: %s was never loaded", name.c_str()); continue; }
    const u32 rows = (u32)guest_call(mono_image_get_table_rows, {image, 6});  // 6: MethodDef
    std::vector<u8> listed(rows + 1, 0);
    {
      FILE* f = fopen((dir + "/" + name + ".prejit").c_str(), "r");
      u32 forRows = 0, n = 0;
      long forSize = 0, size = 0;  // the list fits exactly one build of the DLL
      if (FILE* d = fopen((dir + "/DurangoV2_Data/Managed/" + name + ".dll").c_str(), "rb")) { fseek(d, 0, SEEK_END); size = ftell(d); fclose(d); }
      while (f && fgets(line, sizeof line, f)) {
        if (!strncmp(line, "rows ", 5)) forRows = (u32)atoi(line + 5);
        else if (!strncmp(line, "size ", 5)) forSize = atol(line + 5);
        else if (const u32 r = (u32)atoi(line); r && r <= rows) { listed[r] = 1; n++; }
      }
      if (f) fclose(f);
      if (forRows != rows || forSize != size) { rlog("prejit: %s.prejit is missing or was made for another DLL, nothing to do", name.c_str()); continue; }
      rlog("prejit: %u methods of %s can be compiled ahead", n, name.c_str());
    }
    u32 done = 0, left = 0;
    auto t0 = std::chrono::steady_clock::now();
    rlog("prejit: %s, %u methods", name.c_str(), rows);
    for (u32 i = 1; i <= rows; i++) {
      if (i % 20 == 0) { rest(pause); }
      if (i % 2000 == 0) rlog("prejit: %s %u/%u (%u compiled, %u left out, free memory %llu MB)", name.c_str(), i, rows, done, left, (unsigned long long)freeMB());
      if (i % 200 == 0 && freeMB() < 350) { rlog("prejit: stopped at %u, memory is getting low", i); remove(statePath.c_str()); return; }
      if (!listed[i]) continue;
      const std::string id = name + " " + std::to_string(i);
      if (skip.count(id)) { left++; continue; }
      if (FILE* f = fopen(statePath.c_str(), "w")) { fprintf(f, "%s\n", id.c_str()); fclose(f); }
      const u64 m = guest_call(mono_get_method, {image, 0x06000000u | i, 0});
      if (!m) { left++; continue; }
      const u64 cls = guest_call(mono_method_get_class, {m});
      // no code of their own: generic definitions, abstract, native and runtime methods
      if (!cls || (u32)guest_call(mono_class_is_generic, {cls}) || (u32)guest_call(unity_mono_method_is_generic, {m}) & 0xFF) { left++; continue; }
      const u32 flags = (u32)guest_call(mono_method_get_flags, {m, iflagsAt}), iflags = *(const u32*)iflagsAt;
      if (flags & (0x400 | 0x2000) || iflags & (3 | 0x1000)) { left++; continue; }
      const u64 code = guest_call(mono_compile_method, {m});
      const u64 ji = code ? guest_call(mono_jit_info_table_find, {domain, code}) : 0;
      if (!ji) { left++; continue; }
      done++;
      if (translate && !dbt_prepare(code, code + (u32)guest_call(mono_jit_info_get_code_size, {ji}))) {
        translate = false;
        rlog("prejit: room for translated code is full at %s %u; Mono goes on compiling, translating happens while playing", name.c_str(), i);
      }
    }
    rlog("prejit: %s finished: %u compiled, %u left out, translated code %zu MB, %lld s", name.c_str(), done, left, dbt_code_bytes() >> 20,
         (long long)std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - t0).count());
  }
  remove(statePath.c_str());
}

void rt_prejit_start(const std::string& gameDir) {
  FILE* f = fopen((gameDir + "/prejit.txt").c_str(), "r");
  if (!f) return;
  std::vector<std::string> names;
  int pause = 5;
  char line[256];
  while (fgets(line, sizeof line, f)) {
    line[strcspn(line, "\r\n")] = 0;
    if (!strncmp(line, "pause=", 6)) pause = atoi(line + 6);
    else if (*line && *line != '#') names.push_back(line);
  }
  fclose(f);
  if (names.empty()) names.push_back("Assembly-CSharp");
  rlog("prejit: on");
  // The thread stays after its work: Mono's garbage collector knows it since mono_thread_attach and suspends it with the
  // others, which needs a thread that exists. It rests in native code, where that is always possible.
  std::thread([gameDir, names, pause] {
    prejit(gameDir, names, pause);
    HostScope host(&self()->park);
    for (;;) rest(60000);
  }).detach();
}
