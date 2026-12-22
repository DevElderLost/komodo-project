#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>
// Guest state block shared by translated code and the runtime (x28 in translated code).
struct Ctx {
  uint64_t gpr[16];      // 0x000
  uint8_t xmm[16][16];   // 0x080
  uint64_t teb;          // 0x180 gs base
  uint64_t hostSp;       // 0x188
  uint64_t imageBase;    // 0x190
  uint64_t codeBase;     // 0x198
  uint64_t table;        // 0x1A0 u32 code offset per image byte, 0 = not code
  uint64_t hostcall;     // 0x1A8 void(*)(Ctx*, uint32_t importIndex)
  uint64_t trap;         // 0x1B0 void(*)(Ctx*, uint64_t guestAddress)
  uint64_t hookOn;       // 0x1B8 u32 per hook, 0 = off
  uint64_t skip;         // 0x1C0 set by a hook: go on at Hook::skipTo; set by dispatch: the host address to continue at
  uint64_t dispatch;     // 0x1C8 void(*)(Ctx*, uint64_t guestAddress): translate code that was not known before, set skip
  uint64_t lr;           // 0x1D0 the host return address at the time of the dispatch (debugging)
  uint64_t x87;          // 0x1D8 void(*)(Ctx*, uint32_t opcode << 8 | modrm, uint64_t address)
  double st[8];          // x87 registers, kept with double precision
  uint32_t fpTop, fsw;   // x87 stack top and condition bits
};
struct Import { std::string dll, name; uint32_t thunkRva; bool data; };
struct Module { std::string path; uint32_t rva, size, entry, textLo, textHi, pdata, npdata, tls;
  std::vector<std::pair<uint32_t, uint32_t>> more;  // executable sections besides .text (mono.dll has "text" with its pow)
  uint32_t codeEnd(uint32_t r) const {  // end of the code section that holds r, 0 if r is not in one
    if (r >= textLo && r < textHi) return textHi;
    for (auto& s : more) if (r >= s.first && r < s.second) return s.second;
    return 0;
  }
};
// Asks the runtime (hostcall with index 0x10000 + id) before the instruction at rva, while its switch in Ctx::hookOn is set
struct Hook { uint32_t rva, skipTo, id; };
struct Stats { size_t insns = 0, unhandled = 0, tables = 0, tableTargets = 0, kindConflicts = 0; std::map<std::string, int> missing; };
struct Recomp {
  static constexpr uint64_t BASE = 0x140000000ull;
  static constexpr uint32_t THUNKS = 0x3e00000, CELLS = 0x3f00000, SPAN = 0x4000000;
  std::vector<uint8_t> image;
  std::vector<Module> mods;
  std::vector<Import> imports;
  std::vector<Hook> hooks;
  std::map<std::string, uint32_t> exports;  // "module.dll!Name" -> rva
  std::vector<uint32_t> code;
  std::vector<std::pair<uint32_t, uint32_t>> map; // rva -> code byte offset
  std::vector<uint32_t> relocs, missRva;
  uint32_t enterOff = 0;
  uint32_t dispatchOff = 0, hookOff = 0;  // byte offsets of two stubs in `code`, used by the run-time translator
  uint64_t fp = 0;  // fingerprint of the loaded modules (see saveCache)
  std::string cacheWhy;  // why loadCache said no
  std::vector<std::string> dyn;  // names that the game may look up with GetProcAddress: each gets a thunk (set before load)
  Stats st;
  bool load(const std::vector<std::string>& paths, std::string& err);
  void translate();
  bool saveCache(const std::string& path);
  bool loadCache(const std::string& path);
  // Test hook: translate one instruction standalone. kind in/out: 0 integer flags, 1 fp-compare flags.
  bool single(const uint8_t* b, int n, uint32_t rva, uint32_t liveOut, std::vector<uint32_t>& out, int& kind, int& len, uint32_t& writes);
};
