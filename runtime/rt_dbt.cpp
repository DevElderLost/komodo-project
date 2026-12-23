// Run-time translation of code that did not exist when the game was translated (Mono's JIT output).
// One basic block at a time: every way out of the block goes through the dispatch stub, which asks rt_dispatch for the next block.
// A block is checked against the bytes it was made from every time it is entered, so code that Mono patches later is translated again.
#include "rt.h"
#include "../recomp/emit.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <unordered_map>

struct Block { u8* code; size_t bytes; std::vector<u8> src; u64 va; };
// A Block is never changed or freed once it is in the table (its code is never reused either), so a thread may keep a
// pointer to it without the lock. A retranslation puts a new Block in the table and leaves the old one alone.
static std::unordered_map<u64, const Block*> g_blocks;
// The blocks this thread used last. Mono's code leaves a block at every branch and call, millions of times a second,
// and the lock and the table lookup are too slow for that.
struct Cached { u64 va; const Block* b; };
enum { kCacheBits = 14 };  // 4096 entries were too few for Mono's code: every miss takes the lock
static thread_local Cached t_cache[1 << kCacheBits];
static Cached& cacheSlot(u64 va) { return t_cache[(va ^ (va >> kCacheBits)) & ((1 << kCacheBits) - 1)]; }
static bool unchanged(const Block& b) { return !memcmp(b.src.data(), (const void*)b.va, b.src.size()); }
static std::mutex g_dm;
static u8 *g_stubs, *g_dyn;
static size_t g_dynUsed, g_dynCap;
static u32 g_dispatchOff, g_hookOff;
static u64 g_nBlocks, g_nRetranslated;
static std::atomic<u64> g_jitBlocks{0}, g_jitNs{0};  // for the stall report (rt_vulkan.cpp)
void dbt_stats(u64& blocks, u64& ns) { blocks = g_jitBlocks.load(); ns = g_jitNs.load(); }
ptrdiff_t g_dynDelta = 0;  // where the code is written, relative to where it runs (non zero when the phone refuses memory that is writable and executable)

void dbt_init(u8* code, u8* dyn, size_t cap, const Recomp& r) {
  g_stubs = code; g_dyn = dyn; g_dynCap = cap; g_dynUsed = 0; g_dispatchOff = r.dispatchOff; g_hookOff = r.hookOff;
  g_blocks.reserve(1 << 19);  // no rehash while every thread waits for the lock
}

static bool isJccX(const Insn& x) { return x.i.meta.category == ZYDIS_CATEGORY_COND_BR; }
static bool endsBlock(const Insn& x) {
  auto m = x.i.mnemonic;
  return isJccX(x) || m == ZYDIS_MNEMONIC_CALL || m == ZYDIS_MNEMONIC_JMP || m == ZYDIS_MNEMONIC_RET || m == ZYDIS_MNEMONIC_INT3 || m == ZYDIS_MNEMONIC_INT || m == ZYDIS_MNEMONIC_UD2 || m == ZYDIS_MNEMONIC_HLT;
}
static std::string bytesAt(u64 pc) { char b[64]; snprintf(b, sizeof b, "%02x %02x %02x %02x %02x %02x %02x %02x", *(u8*)pc, ((u8*)pc)[1], ((u8*)pc)[2], ((u8*)pc)[3], ((u8*)pc)[4], ((u8*)pc)[5], ((u8*)pc)[6], ((u8*)pc)[7]); return b; }

static void dump(u64 from, int n) {
  std::string s; char b[8];
  for (int i = 0; i < n; i++) { snprintf(b, sizeof b, "%02x ", ((u8*)from)[i]); s += b; if (i % 16 == 15) s += "\n"; }
  rlog("bytes at %llx:\n%s", (unsigned long long)from, s.c_str());
}
// NZCV means something else after (u)comis* (KFp) than after integer instructions (KInt). A jmp or jcc can leave a block
// with FCMP flags that the next block reads (ucomisd; jnz; jp), so such an exit marks the address it asks the dispatcher
// for, and the block found under the marked address is translated for those flags.
static constexpr u64 kFpFlags = 1ull << 63;

static Block build(u64 key) {
  const u64 va = key & ~kFpFlags;
  // only called with g_dm held: the buffers are kept, an Insn is large and Mono makes many thousands of blocks
  static std::vector<Insn> xs;
  static std::vector<u64> pcs;
  xs.clear(); pcs.clear(); xs.reserve(48); pcs.reserve(48);
  u64 pc = va;
  while (xs.size() < 48) {
    Insn x;
    if (!decode((const u8*)pc, 15, x)) fatal("run-time translation: cannot decode at %llx (%s)", (unsigned long long)pc, bytesAt(pc).c_str());
    xs.push_back(x); pcs.push_back(pc); pc += x.i.length;
    if (endsBlock(x)) break;
  }
  size_t n = xs.size();
  std::vector<uint32_t> live(n);
  uint32_t lv = 0;
  for (size_t i = n; i-- > 0;) { live[i] = lv; uint32_t rd, w, k; flagsOf(xs[i], rd, w, k); lv = (lv & ~k) | rd; }
  Asm A;
  struct Fix { size_t at; u64 target; };
  std::vector<Fix> fixes;
  u64 dispatch = (u64)g_stubs + g_dispatchOff, hook = (u64)g_stubs + g_hookOff;
  auto toStub = [&](u64 stub, bool call) { fixes.push_back({A.pos(), stub}); A.w(call ? 0x94000000u : 0x14000000u); };
  auto jumpTo = [&](u64 target, bool call) { A.movi(1, T1, target); toStub(dispatch, call); };
  int kind = key & kFpFlags ? KFp : KInt;
  // for jmp, jcc and falling through; not for calls and returns, after which the flags mean nothing
  auto branchTo = [&](u64 target) { jumpTo(kind == KFp ? target | kFpFlags : target, false); };
  bool ended = false;
  for (size_t i = 0; i < n && !ended; i++) {
    Insn& x = xs[i]; u64 p = pcs[i], next = p + x.i.length; auto M = x.i.mnemonic;
    u32 rva = (u32)(p - Recomp::BASE);
    if (M == ZYDIS_MNEMONIC_CPUID || M == ZYDIS_MNEMONIC_PUSHFQ || M == ZYDIS_MNEMONIC_POPFQ) {
      u32 id = M == ZYDIS_MNEMONIC_CPUID ? 0xF001 : M == ZYDIS_MNEMONIC_PUSHFQ ? 0xF002 : 0xF003;
      A.w(0xD53B4200u | S0); A.mov(1, S1, LR); A.movi(0, T1, 0x10000 + id); toStub(hook, true); A.w(0xD51B4200u | S0); A.mov(1, LR, S1);
      continue;
    }
    auto operandToT1 = [&]() {
      Emit e; e.rva = rva; e.x = &x;
      if (x.o[0].size != 64) fatal("run-time translation: %s with a %d bit operand at %llx", ZydisMnemonicGetString(M), (int)x.o[0].size, (unsigned long long)p);
      int r = e.rv(x.o[0], 64, T1);
      if (!e.ok) fatal("run-time translation: cannot read the target of %s at %llx (%s)", ZydisMnemonicGetString(M), (unsigned long long)p, bytesAt(p).c_str());
      if (r != T1) e.a.mov(1, T1, r);
      A.c.insert(A.c.end(), e.a.c.begin(), e.a.c.end());
    };
    bool direct = x.o[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && x.o[0].imm.is_relative;
    if (M == ZYDIS_MNEMONIC_JMP) {
      if (direct) branchTo(next + x.o[0].imm.value.s); else { operandToT1(); toStub(dispatch, false); }
      ended = true;
    } else if (M == ZYDIS_MNEMONIC_CALL) {
      if (!direct) operandToT1();
      A.movi(1, S0, next);
      A.w(0xA9BF0000u | S0 << 10 | 31u << 5 | LR);  // host frame {lr, guest return address}, as in the static code
      A.lsi(3, 0, 0, S0, RSP, -8, 3);
      if (direct) A.movi(1, T1, next + x.o[0].imm.value.s);
      toStub(dispatch, true);
      A.lsi(3, 0, 1, LR, 31, 16, 1);
      jumpTo(next, false);  // the block ends here: Mono puts data behind some calls, which must not be decoded as code unless the call comes back
      ended = true;
    } else if (M == ZYDIS_MNEMONIC_RET) {
      u32 k = 8 + (x.i.operand_count_visible ? (u32)x.o[0].imm.value.u : 0);
      if (k >= 4096) fatal("run-time translation: ret %u", k);
      // Every call leaves a host frame {lr, guest return address}. A normal return finds its own address in the top frame and returns with lr.
      // Mono's trampolines and its exception handling (restore_context) leave frames behind: then the frames of the skipped calls are
      // dropped down to the one whose address is being returned to, lr comes from that frame, and the address is dispatched like a jump.
      // The search has no depth limit (an exception can skip any number of frames). It ends at the frame {lr, 0} that enter() pushes.
      // Giving up early would leave stale frames and a stale lr, and the next ret of translated-in-advance code would use them.
      A.lsi(3, 0, 1, T1, RSP, 0, 0);
      A.addsubi(1, 0, 0, RSP, RSP, k);
      A.lsu(3, 0, 1, S0, 31, 8);
      A.addsub(1, 1, 1, 31, T1, S0);
      size_t ne = A.bc(NE);
      A.w(0xD65F03C0u);
      A.here(ne);
      A.addsubi(1, 0, 0, T0, 31, 0);       // walk the frames
      size_t loop = A.pos();
      A.lsu(3, 0, 1, S0, T0, 8);
      A.addsub(1, 1, 1, 31, T1, S0);
      size_t found = A.bc(EQ);
      size_t bottom = A.cbz(1, 0, S0);
      A.addsubi(1, 0, 0, T0, T0, 16);
      A.patch(A.b(), loop);
      A.here(bottom);
      toStub(dispatch, false);              // not found: a plain jump
      A.here(found);
      A.lsu(3, 0, 1, LR, T0, 0);
      A.addsubi(1, 0, 0, 31, T0, 16);
      toStub(dispatch, false);
      ended = true;
    } else if (isJccX(x)) {
      u64 target = next + x.o[0].imm.value.s;
      if (M == ZYDIS_MNEMONIC_JRCXZ || M == ZYDIS_MNEMONIC_JECXZ) {
        size_t s = A.cbz(M == ZYDIS_MNEMONIC_JRCXZ, 1, 1); branchTo(next); A.here(s); branchTo(target);
      } else {
        int cc = Emit::ccOf(M), c = cc < 0 ? -1 : Emit::map(kind, cc);
        if (c == -1) fatal("run-time translation: condition of %s at %llx", ZydisMnemonicGetString(M), (unsigned long long)p);
        if (c >= 0) {
          size_t s = A.bc(c); branchTo(next); A.here(s); branchTo(target);
        } else {
          // jz / jnz on the flags of FCMP: x86 sets ZF for "equal or unordered", which takes two ARM conditions
          // (-2: jump if either holds, -3: jump if neither holds)
          size_t eq = A.bc(EQ), un = A.bc(VS);
          branchTo(c == -2 ? next : target); A.here(eq); A.here(un); branchTo(c == -2 ? target : next);
        }
      }
      ended = true;
    } else if (M == ZYDIS_MNEMONIC_INT3 || M == ZYDIS_MNEMONIC_INT || M == ZYDIS_MNEMONIC_UD2 || M == ZYDIS_MNEMONIC_HLT) {
      A.w(0xD4200000u | 0xBAD << 5); ended = true;
    } else {
      int ko;
      if (!emitOne(A, x, rva, live[i], kind, ko)) { rlog("block started at %llx", (unsigned long long)va); dump(va, 96); fatal("run-time translation: no translation for %s at %llx (%s)", ZydisMnemonicGetString(M), (unsigned long long)p, bytesAt(p).c_str()); }
      kind = ko;
    }
  }
  if (!ended) branchTo(pc);
  size_t bytes = A.c.size() * 4;
  size_t at = (g_dynUsed + 15) & ~size_t(15);
  if (at + bytes > g_dynCap) fatal("run-time translation: out of code space (%zu blocks)", (size_t)g_nBlocks);
  u8* dst = g_dyn + at;
  g_dynUsed = at + bytes;
  for (auto& f : fixes) {
    int64_t off = ((int64_t)f.target - (int64_t)(dst + f.at * 4)) / 4;
    if (off >= (1 << 25) || off < -(1 << 25)) fatal("run-time translation: stub out of range");
    A.c[f.at] |= (uint32_t)off & 0x3FFFFFF;
  }
  memcpy(dst + g_dynDelta, A.c.data(), bytes);
  __builtin___clear_cache((char*)(dst + g_dynDelta), (char*)(dst + g_dynDelta) + bytes);
  __builtin___clear_cache((char*)dst, (char*)dst + bytes);
  if (cfg.trace && va >= 0x1444e0000ull && g_nBlocks < 40) { std::string h; char t[4]; for (u64 q = va; q < pc; q++) { snprintf(t, sizeof t, "%02x", *(u8*)q); h += t; } rlog("new block %llx: %s", (unsigned long long)va, h.c_str()); }
  Block b; b.code = dst; b.bytes = bytes; b.va = va; b.src.assign((u8*)va, (u8*)pc);
  return b;
}

// the last blocks asked for, for crash reports: shows where the code came from and where a register went bad
struct Seen { u64 va, rax, rcx, rdx, rbx, rsp, rsi, rdi, r8, r9, r13, r14, r15; u32 tid; };
enum { kSeen = 96 };
static Seen g_seen[kSeen];
static std::atomic<u32> g_seenPos{0};
// Progress for the watchdog, added up in steps: one shared counter written on every dispatch makes the cores fight over it.
static std::atomic<u32> g_dispatches{0};
static thread_local u32 t_dispatches;
void dbt_history() {
  typedef unsigned long long U;
  u32 end = g_seenPos.load(), begin = end > kSeen ? end - kSeen : 0;
  for (u32 i = begin; i < end; i++) {
    const Seen& s = g_seen[i % kSeen];
    rlog("dispatch: t%u %llx ax=%llx cx=%llx dx=%llx bx=%llx sp=%llx si=%llx di=%llx r8=%llx r9=%llx r13=%llx r14=%llx r15=%llx",
         s.tid, (U)s.va, (U)s.rax, (U)s.rcx, (U)s.rdx, (U)s.rbx, (U)s.rsp, (U)s.rsi, (U)s.rdi, (U)s.r8, (U)s.r9, (U)s.r13, (U)s.r14, (U)s.r15);
  }
  // The x86 bytes of those blocks, from the copies kept here (Mono's code memory is outside what greadable() knows)
  for (u32 i = begin; i < end; i++) {
    u64 va = g_seen[i % kSeen].va;
    bool done = false;
    for (u32 k = begin; k < i; k++) if (g_seen[k % kSeen].va == va) done = true;
    auto it = done ? g_blocks.end() : g_blocks.find(va);
    if (!done && it == g_blocks.end()) it = g_blocks.find(va | kFpFlags);
    if (it == g_blocks.end()) continue;
    std::string h; char t[4];
    for (u8 c : it->second->src) { snprintf(t, sizeof t, "%02x", c); h += t; }
    rlog("x86 %llx: %s", (U)va, h.c_str());
  }
}

u64 rt_static_target(u64 va);
// for the watchdog: unlike the crash handler it runs beside the game, so the block table needs the lock
u32 dbt_report() {
  std::lock_guard<std::mutex> l(g_dm);
  dbt_history();
  return g_dispatches.load();
}
// the same count without the dump, for the later reports of the watchdog
u32 dbt_count() { return g_dispatches.load(); }

// Asks Mono itself which C# method an address of JIT code belongs to. Runs guest code from the crash handler,
// so it comes last: everything else is already in the log if this fails.
void dbt_names(u64 guestSp, u64 obj) {
  typedef unsigned long long U;
  u64 mono = module_base("mono.dll");
  u64 pmip = mono ? module_export(mono, "mono_pmip") : 0;
  if (!pmip) { rlog("method names: mono_pmip not found"); return; }
  std::vector<u64> at;
  auto add = [&](u64 va) {
    for (u64 v : at) if (v == va) return;
    if (at.size() < 80) at.push_back(va);
  };
  u32 end = g_seenPos.load(), begin = end > kSeen ? end - kSeen : 0;
  for (u32 i = end; i > begin; i--) { u64 va = g_seen[(i - 1) % kSeen].va; if (g_blocks.count(va) || g_blocks.count(va | kFpFlags)) add(va); }
  // return addresses into JIT code that are still on the guest stack
  std::vector<u64> rets;
  if (greadable(guestSp) && greadable(guestSp + 1023))
    for (int i = 0; i < 128; i++) {
      u64 v = ((const u64*)guestSp)[i];
      for (u64 b : at) if (v > b - 0x2000 && v < b + 0x2000) { rets.push_back(v); break; }
    }
  for (u64 v : rets) add(v);
  // the code in front of each return address shows the call that was made
  for (u64 v : rets) {
    std::string h; char t[4];
    for (int k = -48; k < 0; k++) { snprintf(t, sizeof t, "%02x", ((const u8*)v)[k]); h += t; }
    rlog("call before %llx: %s", (U)v, h.c_str());
  }
  if (!rt_static_target(pmip)) { rlog("method names: mono_pmip was not translated"); return; }
  self()->ctx->gpr[4] = guestSp;  // the nested call takes its stack below the one that crashed
  for (u64 va : at) {
    const char* s = (const char*)guest_call(pmip, {va});
    rlog("name %llx: %s", (U)va, s ? s : "(unknown)");
  }
  // Interface calls (mov r10, MonoMethod; nops; call [rax - n]) of the methods on the stack: which method each site
  // wants, and what its IMT slot in the object's vtable holds now. Two methods on one slot need an IMT thunk there.
  u64 fullName = module_export(mono, "mono_method_full_name");
  if (!fullName || !rt_static_target(fullName) || obj < 0x10000) { rlog("interface calls: cannot list"); return; }
  u64 vtable = *(const u64*)obj;
  rlog("object %llx vtable %llx", (U)obj, (U)vtable);
  std::vector<u64> done;
  for (u64 ret : rets) {
    const char* s = (const char*)guest_call(pmip, {ret});
    const char* r = s ? strstr(s, "(000000") : nullptr;
    unsigned long long lo = 0, hi = 0;
    if (!r || sscanf(r, "(%llx %llx)", &lo, &hi) != 2 || hi <= lo || hi - lo > 4096) continue;
    bool seen = false;
    for (u64 d : done) if (d == lo) seen = true;
    if (seen) continue;
    done.push_back(lo);
    for (u64 p = lo; p < hi; p += 64) {
      std::string h; char t[4];
      for (u64 q = p; q < p + 64 && q < hi; q++) { snprintf(t, sizeof t, "%02x", *(const u8*)q); h += t; }
      rlog("method %llx+%llx: %s", lo, (U)(p - lo), h.c_str());
    }
    for (u64 p = lo; p + 16 < hi; p++) {
      const u8* c = (const u8*)p;
      if (c[0] != 0x49 || c[1] != 0xBA) continue;
      u64 method; memcpy(&method, c + 2, 8);
      int k = 10;
      while (k < 14 && c[k] == 0x90) k++;
      if (c[k] != 0xFF || (c[k + 1] != 0x50 && c[k + 1] != 0x90)) continue;
      int32_t disp = (int8_t)c[k + 2];
      if (c[k + 1] == 0x90) memcpy(&disp, c + k + 2, 4);
      u64 slot = vtable + (int64_t)disp;
      u64 target = *(const u64*)slot;
      const char* want = (const char*)guest_call(fullName, {method, 1});
      rlog("site %llx: wants %llx %s, slot %d", (U)p, (U)method, want ? want : "(unknown)", disp);
      const char* got = target ? (const char*)guest_call(pmip, {target}) : nullptr;
      rlog("  slot holds %llx %s", (U)target, got ? got : "(unknown)");
      if (target > 0x10000) {
        std::string h; char t[4];
        for (int i = 0; i < 64; i++) { snprintf(t, sizeof t, "%02x", ((const u8*)target)[i]); h += t; }
        if (!got || !*got) rlog("  code there: %s", h.c_str());
      }
    }
  }
}

extern "C" void rt_dispatch(Ctx* c, u64 key) {
  const u64 va = key & ~kFpFlags;
  HostScope host(&self()->park);  // declared before the lock: a suspended thread never waits while holding it
  const auto* r = c->gpr;
  if (!(++t_dispatches & 0xFFF)) g_dispatches.fetch_add(0x1000, std::memory_order_relaxed);
  if (cfg.verbose || cfg.trace)  // the history for crash reports costs time on every dispatch: debug.txt switches it on
    g_seen[g_seenPos.fetch_add(1) % kSeen] = {va, r[0], r[1], r[2], r[3], r[4], r[6], r[7], r[8], r[9], r[13], r[14], r[15], self()->id};
  static int logged = 0;
  if (cfg.trace && logged < 60 && va >= 0x1444e0000ull) { logged++; rlog("dispatch %llx rsp=%llx rbp=%llx rax=%llx lr=%llx", (unsigned long long)va, (unsigned long long)c->gpr[4], (unsigned long long)c->gpr[5], (unsigned long long)c->gpr[0], (unsigned long long)(c->lr)); }
  if (u64 t = rt_static_target(va)) { c->skip = t; return; }  // code that was translated in advance, and the import thunks
  Cached& slot = cacheSlot(key);
  if (slot.va == key && slot.b && unchanged(*slot.b)) { c->skip = (u64)slot.b->code; return; }
  std::lock_guard<std::mutex> l(g_dm);
  auto it = g_blocks.find(key);
  if (it != g_blocks.end() && unchanged(*it->second)) { slot = {key, it->second}; c->skip = (u64)it->second->code; return; }
  if (it != g_blocks.end()) g_nRetranslated++;
  if (va < Recomp::BASE) {
    u64* sp = (u64*)c->gpr[4];
    rlog("guest stack at %p: %llx %llx %llx %llx %llx %llx %llx %llx", sp, (unsigned long long)sp[-2], (unsigned long long)sp[-1], (unsigned long long)sp[0], (unsigned long long)sp[1], (unsigned long long)sp[2], (unsigned long long)sp[3], (unsigned long long)sp[4], (unsigned long long)sp[5]);
    rlog("rbp=%llx", (unsigned long long)c->gpr[5]);
    fatal("jump to bad address %llx", (unsigned long long)va);
  }
  auto t0 = std::chrono::steady_clock::now();
  const Block* b = new Block(build(key));
  g_nBlocks++;
  g_jitBlocks.fetch_add(1, std::memory_order_relaxed);
  g_jitNs.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count(), std::memory_order_relaxed);
  if (cfg.trace && (g_nBlocks % 2000) == 0) rlog("run-time translation: %llu blocks, %llu translated again", (unsigned long long)g_nBlocks, (unsigned long long)g_nRetranslated);
  c->skip = (u64)b->code;
  g_blocks[key] = b;
  slot = {key, b};
}

// for crash reports: the guest address of the block that contains a host address
u64 dbt_guest_of(u64 hostPc, u64* blockVa) {
  for (auto& kv : g_blocks) if (hostPc >= (u64)kv.second->code && hostPc < (u64)kv.second->code + kv.second->bytes) { if (blockVa) *blockVa = kv.first & ~kFpFlags; std::string s; char b[8]; for (u8 c : kv.second->src) { snprintf(b, sizeof b, "%02x", c); s += b; } rlog("block bytes: %s", s.c_str()); return kv.first & ~kFpFlags; }
  return 0;
}
