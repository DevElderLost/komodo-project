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
#include <thread>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>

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
ptrdiff_t g_dynDelta = 0;  // where the code is written, relative to where it runs (non zero when the phone refuses memory that is writable and executable)

static void cacheOpen(u64 fp);  // the disk cache, below

void dbt_init(u8* code, u8* dyn, size_t cap, const Recomp& r) {
  g_stubs = code; g_dyn = dyn; g_dynCap = cap; g_dynUsed = 0; g_dispatchOff = r.dispatchOff; g_hookOff = r.hookOff;
  g_blocks.reserve(1 << 19);  // no rehash while every thread waits for the lock
  cacheOpen(r.fp);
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

// A translated block before it is placed in memory. It does not depend on where it will run (the branches into the stubs
// are filled in by place()), so it can be kept on disk and used again in a later run.
struct Fixup { u32 at; u8 stub; };  // stub: 0 = dispatch, 1 = hook
struct Rec { std::vector<u8> src; std::vector<u32> words; std::vector<Fixup> fixes; };

// ---- the disk cache (files/mono_<mode>.jit)
// Header: "KJT1", translator build, fingerprint of the game modules. Then one record per block:
// u32 size, u32 checksum, {u64 key, u32 source bytes, u32 words, u32 fixups, source, words, fixups}. Only ever appended to.
const char* rc_build();  // recomp.cpp
static std::string g_cachePath;
static std::unordered_multimap<u64, Rec> g_disk;  // guarded by g_dm
static std::mutex g_pendingM;
static std::vector<u8> g_pending;  // new records, written by their own thread so that the game never waits for the disk
static std::atomic<u64> g_diskHits{0};
static size_t g_cacheBytes;
enum : size_t { kCacheMax = 256u << 20, kKeepFree = 28u << 20 };  // kKeepFree: room dbt_prepare leaves for the running game
void dbt_set_cache(const std::string& path) { g_cachePath = path; }

void dbt_stats(u64& blocks, u64& ns, u64& hits) { blocks = g_jitBlocks.load(); ns = g_jitNs.load(); hits = g_diskHits.load(); }
static u32 checksum(const u8* p, size_t n) { u32 h = 2166136261u; while (n--) h = (h ^ *p++) * 16777619u; return h; }
static void put(std::vector<u8>& o, const void* p, size_t n) { o.insert(o.end(), (const u8*)p, (const u8*)p + n); }

static std::vector<u8> cacheHeader(u64 fp) {
  std::vector<u8> h;
  const char* b = rc_build();
  u32 n = (u32)strlen(b);
  put(h, "KJT1", 4); put(h, &n, 4); put(h, b, n); put(h, &fp, 8);
  return h;
}

static bool parseRec(const u8* p, size_t n, u64& key, Rec& r) {
  u32 ns, nw, nf;
  if (n < 20) return false;
  memcpy(&key, p, 8); memcpy(&ns, p + 8, 4); memcpy(&nw, p + 12, 4); memcpy(&nf, p + 16, 4);
  if (!ns || ns > 48 * 15 || !nw || nw > 65536 || nf > nw || n != 20 + ns + 4ull * nw + 5ull * nf) return false;
  p += 20;
  r.src.assign(p, p + ns); p += ns;
  r.words.resize(nw); memcpy(r.words.data(), p, 4ull * nw); p += 4ull * nw;
  r.fixes.resize(nf);
  for (auto& f : r.fixes) { memcpy(&f.at, p, 4); f.stub = p[4]; p += 5; if (f.at >= nw || f.stub > 1) return false; }
  return true;
}

static void cacheOpen(u64 fp) {
  if (g_cachePath.empty()) return;
  std::vector<u8> head = cacheHeader(fp), d;
  if (FILE* f = fopen(g_cachePath.c_str(), "rb")) {
    u8 buf[65536]; size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) put(d, buf, n);
    fclose(f);
  }
  size_t good = 0;
  if (d.size() >= head.size() && !memcmp(d.data(), head.data(), head.size())) {
    good = head.size();
    while (good + 8 <= d.size()) {
      u32 n, sum; u64 key; Rec r;
      memcpy(&n, &d[good], 4); memcpy(&sum, &d[good + 4], 4);
      if (n > d.size() - good - 8 || checksum(&d[good + 8], n) != sum || !parseRec(&d[good + 8], n, key, r)) break;
      g_disk.emplace(key, std::move(r));
      good += 8 + n;
    }
  } else if (!d.empty()) rlog("mono cache: made by another build or for other game files, starting a new one");
  if (good) {  // cut off a record that was only half written when the game was closed
    if (good < d.size() && truncate(g_cachePath.c_str(), (off_t)good)) { rlog("mono cache: cannot repair, not saving"); return; }
  } else {
    FILE* f = fopen(g_cachePath.c_str(), "wb");
    if (!f || fwrite(head.data(), 1, head.size(), f) != head.size()) { rlog("mono cache: cannot create %s", g_cachePath.c_str()); if (f) fclose(f); return; }
    fclose(f);
    good = head.size();
  }
  g_cacheBytes = good;
  rlog("mono cache: %zu blocks loaded from disk (%zu KB)", g_disk.size(), good >> 10);
  FILE* out = fopen(g_cachePath.c_str(), "ab");
  if (!out) { rlog("mono cache: cannot open for writing"); return; }
  std::thread([out] {
    for (;;) {
      std::this_thread::sleep_for(std::chrono::milliseconds(500));
      std::vector<u8> w;
      { std::lock_guard<std::mutex> l(g_pendingM); w.swap(g_pending); }
      if (w.empty()) continue;
      if (fwrite(w.data(), 1, w.size(), out) != w.size() || fflush(out)) { rlog("mono cache: write failed (storage full?), not saving any more"); fclose(out); return; }
    }
  }).detach();
}

static void cacheAdd(u64 key, const Rec& r) {
  if (!g_cacheBytes || g_cacheBytes >= kCacheMax) return;
  std::vector<u8> p;
  u32 ns = (u32)r.src.size(), nw = (u32)r.words.size(), nf = (u32)r.fixes.size();
  put(p, &key, 8); put(p, &ns, 4); put(p, &nw, 4); put(p, &nf, 4);
  put(p, r.src.data(), ns); put(p, r.words.data(), 4ull * nw);
  for (auto& f : r.fixes) { put(p, &f.at, 4); p.push_back(f.stub); }
  u32 n = (u32)p.size(), sum = checksum(p.data(), p.size());
  std::lock_guard<std::mutex> l(g_pendingM);
  put(g_pending, &n, 4); put(g_pending, &sum, 4); put(g_pending, p.data(), p.size());
  g_cacheBytes += 8 + p.size();
}

// The record made from the bytes that are at key's address now, or null. Byte by byte with an early exit: the memory
// behind a different, shorter block need not exist.
static const Rec* cacheFind(u64 key) {
  auto range = g_disk.equal_range(key);
  for (auto it = range.first; it != range.second; ++it) {
    const volatile u8* m = (const u8*)(key & ~kFpFlags);
    size_t i = 0, n = it->second.src.size();
    while (i < n && m[i] == it->second.src[i]) i++;
    if (i == n) return &it->second;
  }
  return nullptr;
}

static Block place(u64 va, const Rec& r) {
  size_t bytes = r.words.size() * 4;
  size_t at = (g_dynUsed + 15) & ~size_t(15);
  if (at + bytes > g_dynCap) fatal("run-time translation: out of code space (%zu blocks)", (size_t)g_nBlocks);
  u8* dst = g_dyn + at;
  g_dynUsed = at + bytes;
  std::vector<u32> w = r.words;
  for (auto& f : r.fixes) {
    u64 target = (u64)g_stubs + (f.stub ? g_hookOff : g_dispatchOff);
    int64_t off = ((int64_t)target - (int64_t)(dst + f.at * 4)) / 4;
    if (off >= (1 << 25) || off < -(1 << 25)) fatal("run-time translation: stub out of range");
    w[f.at] |= (uint32_t)off & 0x3FFFFFF;
  }
  memcpy(dst + g_dynDelta, w.data(), bytes);
  __builtin___clear_cache((char*)(dst + g_dynDelta), (char*)(dst + g_dynDelta) + bytes);
  __builtin___clear_cache((char*)dst, (char*)dst + bytes);
  Block b; b.code = dst; b.bytes = bytes; b.va = va; b.src = r.src;
  return b;
}

// dbt_prepare looks ahead into bytes that may turn out to be data: there a block that cannot be translated is dropped
// instead of ending the game.
static bool g_soft;  // guarded by g_dm
struct Unsupported {};
#define BAD(...) do { if (g_soft) throw Unsupported(); fatal(__VA_ARGS__); } while (0)

static Rec build(u64 key) {
  const u64 va = key & ~kFpFlags;
  // only called with g_dm held: the buffers are kept, an Insn is large and Mono makes many thousands of blocks
  static std::vector<Insn> xs;
  static std::vector<u64> pcs;
  xs.clear(); pcs.clear(); xs.reserve(48); pcs.reserve(48);
  u64 pc = va;
  while (xs.size() < 48) {
    Insn x;
    if (!decode((const u8*)pc, 15, x)) BAD("run-time translation: cannot decode at %llx (%s)", (unsigned long long)pc, bytesAt(pc).c_str());
    xs.push_back(x); pcs.push_back(pc); pc += x.i.length;
    if (endsBlock(x)) break;
  }
  size_t n = xs.size();
  std::vector<uint32_t> live(n);
  uint32_t lv = 0;
  for (size_t i = n; i-- > 0;) { live[i] = lv; uint32_t rd, w, k; flagsOf(xs[i], rd, w, k); lv = (lv & ~k) | rd; }
  Asm A;
  std::vector<Fixup> fixes;
  const u8 dispatch = 0, hook = 1;
  auto toStub = [&](u8 stub, bool call) { fixes.push_back({(u32)A.pos(), stub}); A.w(call ? 0x94000000u : 0x14000000u); };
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
      if (x.o[0].size != 64) BAD("run-time translation: %s with a %d bit operand at %llx", ZydisMnemonicGetString(M), (int)x.o[0].size, (unsigned long long)p);
      int r = e.rv(x.o[0], 64, T1);
      if (!e.ok) BAD("run-time translation: cannot read the target of %s at %llx (%s)", ZydisMnemonicGetString(M), (unsigned long long)p, bytesAt(p).c_str());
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
      if (k >= 4096) BAD("run-time translation: ret %u", k);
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
        if (c == -1) BAD("run-time translation: condition of %s at %llx", ZydisMnemonicGetString(M), (unsigned long long)p);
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
      if (!emitOne(A, x, rva, live[i], kind, ko)) { if (g_soft) throw Unsupported(); rlog("block started at %llx", (unsigned long long)va); dump(va, 96); BAD("run-time translation: no translation for %s at %llx (%s)", ZydisMnemonicGetString(M), (unsigned long long)p, bytesAt(p).c_str()); }
      kind = ko;
    }
  }
  if (!ended) branchTo(pc);
  if (cfg.trace && va >= 0x1444e0000ull && g_nBlocks < 40) { std::string h; char t[4]; for (u64 q = va; q < pc; q++) { snprintf(t, sizeof t, "%02x", *(u8*)q); h += t; } rlog("new block %llx: %s", (unsigned long long)va, h.c_str()); }
  Rec r; r.src.assign((u8*)va, (u8*)pc); r.words.assign(A.c.begin(), A.c.end()); r.fixes = std::move(fixes);
  return r;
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

size_t dbt_code_bytes() { std::lock_guard<std::mutex> l(g_dm); return g_dynUsed; }

// Translates ahead of time the code of one JIT-compiled method [lo, hi): every block that can be reached from its start
// through jumps, branches and the return points of calls. False when the room for translated code is nearly full.
bool dbt_prepare(u64 lo, u64 hi) {
  if (hi <= lo || hi - lo > (1u << 20)) return true;
  std::vector<u64> work{lo};
  std::unordered_set<u64> seen;
  while (!work.empty()) {
    const u64 va = work.back(); work.pop_back();
    if (va < lo || va >= hi || !seen.insert(va).second) continue;
    size_t len = 0;
    {
      HostScope host(&self()->park);  // as in rt_dispatch
      std::lock_guard<std::mutex> l(g_dm);
      if (g_dynUsed + kKeepFree > g_dynCap) return false;
      auto it = g_blocks.find(va);
      if (it != g_blocks.end() && unchanged(*it->second)) len = it->second->src.size();
      else {
        const Block* b = nullptr;
        if (const Rec* saved = cacheFind(va)) { b = new Block(place(va, *saved)); g_diskHits.fetch_add(1, std::memory_order_relaxed); }
        else {
          g_soft = true;
          try {
            Rec r = build(va);
            b = new Block(place(va, r));
            cacheAdd(va, r);  // no copy in g_disk: the block is in g_blocks, and memory is short
            g_jitBlocks.fetch_add(1, std::memory_order_relaxed);
          } catch (const Unsupported&) {}
          g_soft = false;
        }
        if (!b) continue;
        g_nBlocks++;
        g_blocks[va] = b;
        len = b->src.size();
      }
    }
    // where the block can go on: find its last instruction
    u64 pc = va, last = va;
    Insn x;
    while (pc < va + len && decode((const u8*)pc, 15, x)) { last = pc; pc += x.i.length; }
    if (pc != va + len || !decode((const u8*)last, 15, x)) continue;
    const auto M = x.i.mnemonic;
    if (x.o[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && x.o[0].imm.is_relative && (isJccX(x) || M == ZYDIS_MNEMONIC_JMP)) work.push_back(pc + x.o[0].imm.value.s);
    if (M != ZYDIS_MNEMONIC_JMP && M != ZYDIS_MNEMONIC_RET && M != ZYDIS_MNEMONIC_INT3 && M != ZYDIS_MNEMONIC_INT && M != ZYDIS_MNEMONIC_UD2 && M != ZYDIS_MNEMONIC_HLT) work.push_back(pc);
  }
  return true;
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
  const Block* b;
  if (const Rec* saved = cacheFind(key)) {  // translated in an earlier run (or before Mono patched it back)
    b = new Block(place(va, *saved));
    g_diskHits.fetch_add(1, std::memory_order_relaxed);
  } else {
    auto t0 = std::chrono::steady_clock::now();
    Rec r = build(key);
    b = new Block(place(va, r));
    g_jitNs.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count(), std::memory_order_relaxed);
    g_jitBlocks.fetch_add(1, std::memory_order_relaxed);
    cacheAdd(key, r);
    if (g_cacheBytes) g_disk.emplace(key, std::move(r));
  }
  g_nBlocks++;
  c->skip = (u64)b->code;
  g_blocks[key] = b;
  slot = {key, b};
}

// for crash reports: the guest address of the block that contains a host address
u64 dbt_guest_of(u64 hostPc, u64* blockVa) {
  for (auto& kv : g_blocks) if (hostPc >= (u64)kv.second->code && hostPc < (u64)kv.second->code + kv.second->bytes) { if (blockVa) *blockVa = kv.first & ~kFpFlags; std::string s; char b[8]; for (u8 c : kv.second->src) { snprintf(b, sizeof b, "%02x", c); s += b; } rlog("block bytes: %s", s.c_str()); return kv.first & ~kFpFlags; }
  return 0;
}
