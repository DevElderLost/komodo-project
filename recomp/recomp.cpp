// PE loading, code discovery, flag analysis and whole-program emission.
#include "recomp.h"
#include "emit.h"
#include <algorithm>
#include <atomic>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <cstring>
static bool isCall(const Insn& x) { return x.i.mnemonic == ZYDIS_MNEMONIC_CALL; }
static bool isJcc(const Insn& x) { return x.i.meta.category == ZYDIS_CATEGORY_COND_BR; }
static bool isTerm(const Insn& x) {
  auto m = x.i.mnemonic;
  return m == ZYDIS_MNEMONIC_JMP || m == ZYDIS_MNEMONIC_RET || m == ZYDIS_MNEMONIC_INT3 || m == ZYDIS_MNEMONIC_INT || m == ZYDIS_MNEMONIC_UD2 || m == ZYDIS_MNEMONIC_HLT;
}
template <class T> static T rdv(const std::vector<uint8_t>& v, size_t o) { T t{}; if (o + sizeof(T) <= v.size()) memcpy(&t, &v[o], sizeof(T)); return t; }
typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;

// Runs f(part) for every part on all cores. Parts are handed out one by one, so a slow core does not hold up the fast ones.
// The results do not depend on the number of threads. RC_THREADS overrides it (testing).
template <class F> static void parallelParts(size_t parts, F f) {
  unsigned t = std::thread::hardware_concurrency();
  if (const char* e = getenv("RC_THREADS")) t = (unsigned)atoi(e);
  t = std::max(1u, std::min(t, 8u));
  std::atomic<size_t> next{0};
  auto run = [&] { for (size_t k; (k = next.fetch_add(1)) < parts;) f(k); };
  std::vector<std::thread> th;
  for (unsigned i = 1; i < t; i++) th.emplace_back(run);
  run();
  for (auto& x : th) x.join();
}

bool Recomp::single(const uint8_t* b, int n, u32 rva, u32 liveOut, std::vector<u32>& out, int& kind, int& len, u32& writes) {
  Insn x;
  if (!decode(b, n, x)) return false;
  len = x.i.length;
  u32 rd, k;
  flagsOf(x, rd, writes, k);
  if (isTerm(x) || isCall(x) || isJcc(x)) return false;
  Asm A;
  int ko = KInt;
  if (!emitOne(A, x, rva, liveOut, kind, ko)) return false;
  kind = ko;
  out = A.c;
  return true;
}

bool Recomp::load(const std::vector<std::string>& paths, std::string& err) {
  image.assign(SPAN, 0);
  u32 at = 0;
  std::map<std::string, int> impIdx;
  std::vector<std::vector<uint8_t>> files;
  fp = 1469598103934665603ull;  // FNV-1a over every module: names the translation cache
  for (auto& p : paths) {
    FILE* f = fopen(p.c_str(), "rb");
    if (!f) { err = "cannot open " + p; return false; }
    std::vector<uint8_t> d;
    fseek(f, 0, SEEK_END); d.resize(ftell(f)); fseek(f, 0, SEEK_SET);
    size_t got = fread(d.data(), 1, d.size(), f);
    fclose(f);
    if (got != d.size() || d.size() < 0x400 || d[0] != 'M' || d[1] != 'Z') { err = "not a PE file: " + p; return false; }
    for (int i = 0; i < 8; i++) fp = (fp ^ ((d.size() >> (8 * i)) & 0xff)) * 1099511628211ull;
    size_t h = 0;
    for (; h + 8 <= d.size(); h += 8) { u64 w; memcpy(&w, &d[h], 8); fp = (fp ^ w) * 1099511628211ull; fp ^= fp >> 29; }  // 8 bytes a step
    for (; h < d.size(); h++) fp = (fp ^ d[h]) * 1099511628211ull;
    u32 pe = rdv<u32>(d, 0x3c);
    if (rdv<u32>(d, pe) != 0x4550 || rdv<u16>(d, pe + 4) != 0x8664) { err = "not an x64 PE: " + p; return false; }
    u32 opt = pe + 24, ns = rdv<u16>(d, pe + 6), so = opt + rdv<u16>(d, pe + 20);
    Module m{};
    m.path = p; m.rva = at; m.size = rdv<u32>(d, opt + 56); m.entry = at + rdv<u32>(d, opt + 16);
    if ((u64)at + m.size > THUNKS) { err = "modules too large"; return false; }
    memcpy(&image[at], d.data(), std::min<size_t>(rdv<u32>(d, opt + 60), std::min<size_t>(d.size(), m.size)));
    for (u32 i = 0; i < ns; i++) {
      u32 s = so + 40 * i, vs = rdv<u32>(d, s + 8), va = rdv<u32>(d, s + 12), rs = rdv<u32>(d, s + 16), ro = rdv<u32>(d, s + 20);
      u32 n = vs ? std::min(rs, vs) : rs;
      if ((u64)va + n > m.size || (u64)ro + n > d.size()) { err = "bad section in " + p; return false; }
      if (n) memcpy(&image[at + va], &d[ro], n);
      if (!memcmp(&d[s], ".text", 6)) { m.textLo = at + va; m.textHi = at + va + vs; }
      else if (rdv<u32>(d, s + 36) & 0x20000000u) m.more.push_back({at + va, at + va + vs});  // IMAGE_SCN_MEM_EXECUTE
    }
    auto dir = [&](int i) { return rdv<u32>(d, opt + 112 + 8 * i); };
    auto dsz = [&](int i) { return rdv<u32>(d, opt + 116 + 8 * i); };
    m.pdata = at + dir(3); m.npdata = dsz(3) / 12; m.tls = dir(9) ? at + dir(9) : 0;
    int64_t delta = (int64_t)(BASE + at) - (int64_t)rdv<u64>(d, opt + 24);
    for (u32 r = dir(5), e = r + dsz(5); r && r + 8 <= e;) {
      u32 pg = rdv<u32>(image, at + r), sz = rdv<u32>(image, at + r + 4);
      if (sz < 8) break;
      for (u32 j = 8; j < sz; j += 2) {
        u16 t = rdv<u16>(image, at + r + j);
        if (t >> 12 != 10) continue;
        size_t w = at + pg + (t & 4095);
        if (w + 8 > image.size()) continue;
        u64 v = rdv<u64>(image, w) + delta;
        memcpy(&image[w], &v, 8);
        relocs.push_back((u32)w);
      }
      r += sz;
    }
    if (u32 ex = dir(0)) {
      u32 nn = rdv<u32>(image, at + ex + 24), af = rdv<u32>(image, at + ex + 28), an = rdv<u32>(image, at + ex + 32), ao = rdv<u32>(image, at + ex + 36);
      std::string base = p.substr(p.find_last_of("/\\") + 1);
      for (auto& c : base) c = (char)tolower(c);
      for (u32 i = 0; i < nn; i++) exports[base + "!" + (char*)&image[at + rdv<u32>(image, at + an + 4 * i)]] = at + rdv<u32>(image, at + af + 4 * rdv<u16>(image, at + ao + 2 * i));
    }
    mods.push_back(m);
    files.push_back(std::move(d));
    at += (m.size + 0xffff) & ~0xffffu;
  }
  // Binds one import table (normal or delay-load) to thunks, or to exports of the other loaded modules.
  auto bind = [&](const Module& m, std::string dll, u32 ilt, u32 iat) {
    for (auto& c : dll) c = (char)tolower(c);
    if (!ilt) ilt = iat;
    for (u32 i = 0;; i++) {
      u64 v = rdv<u64>(image, m.rva + ilt + 8 * i), tgt;
      if (!v) break;
      std::string nm = v >> 63 ? "#" + std::to_string(v & 0xffff) : std::string((char*)&image[m.rva + (u32)v + 2]), key = dll + "!" + nm;
      auto e = exports.find(key);
      if (e != exports.end()) tgt = BASE + e->second;
      else {
        auto it = impIdx.find(key);
        int ix;
        if (it != impIdx.end()) ix = it->second;
        else {
          ix = (int)imports.size();
          impIdx[key] = ix;
          imports.push_back({dll, nm, THUNKS + 16 * (u32)ix, nm.rfind("__glew", 0) == 0 || nm.rfind("__GLEW", 0) == 0});
        }
        tgt = BASE + imports[ix].thunkRva;
        if (imports[ix].data) { memcpy(&image[CELLS + 8 * ix], &tgt, 8); tgt = BASE + CELLS + 8 * ix; }  // GLEW exports variables holding function pointers
      }
      memcpy(&image[m.rva + iat + 8 * i], &tgt, 8);
    }
  };
  for (size_t k = 0; k < mods.size(); k++) {
    auto& m = mods[k];
    u32 opt = rdv<u32>(files[k], 0x3c) + 24;
    u32 im = rdv<u32>(files[k], opt + 120);
    for (u32 o = m.rva + im; im && rdv<u32>(image, o + 12); o += 20)
      bind(m, (char*)&image[m.rva + rdv<u32>(image, o + 12)], rdv<u32>(image, o), rdv<u32>(image, o + 16));
    // Delay-load imports: the IAT is filled directly, so the delay-load helper is never needed.
    u32 dl = rdv<u32>(files[k], opt + 112 + 8 * 13);
    for (u32 o = m.rva + dl; dl && rdv<u32>(image, o + 4); o += 32) {
      if (!(rdv<u32>(image, o) & 1)) continue;  // only the RVA form (every compiler since VS 2002)
      bind(m, (char*)&image[m.rva + rdv<u32>(image, o + 4)], rdv<u32>(image, o + 16), rdv<u32>(image, o + 12));
    }
  }
  // Functions that are only looked up at run time (GetProcAddress): thunks for every name in `dyn`, under the dll name "dynamic".
  for (auto& n : dyn) {
    for (char c : n) fp = (fp ^ (uint8_t)c) * 1099511628211ull;
    fp = (fp ^ 0xff) * 1099511628211ull;
    std::string key = "dynamic!" + n;
    if (impIdx.count(key)) continue;
    impIdx[key] = (int)imports.size();
    imports.push_back({"dynamic", n, THUNKS + 16 * (uint32_t)imports.size(), false});
  }
  return true;
}

void Recomp::translate() {
  auto inText = [&](u64 r) { for (auto& m : mods) if (r < SPAN && m.codeEnd((u32)r)) return true; return false; };
  size_t N = 0;
  for (auto& m : mods) { N = std::max<size_t>(N, m.textHi); for (auto& s : m.more) N = std::max<size_t>(N, s.second); }
  N += 16;
  struct Fn { u32 b, e; };
  struct Node { u32 rva, next, target; bool term, jcc, call; };
  std::vector<int32_t> at(N, -1);
  std::vector<uint8_t> seen(N, 0), tblData(N, 0);
  std::vector<u32> order, work;
  std::vector<Fn> fn;
  auto add = [&](u64 r) { if (inText(r) && !seen[r]) work.push_back((u32)r); };
  for (auto& m : mods) {
    add(m.entry);
    for (u32 i = 0; i < m.npdata; i++) {
      u32 b = rdv<u32>(image, m.pdata + 12 * i), e = rdv<u32>(image, m.pdata + 12 * i + 4);
      if (b) { fn.push_back({m.rva + b, m.rva + e}); add(m.rva + b); }
    }
  }
  for (auto& e : exports) add(e.second);  // GetProcAddress may ask for any of them
  std::sort(fn.begin(), fn.end(), [](const Fn& a, const Fn& b) { return a.b < b.b; });
  for (u32 r : relocs) add(rdv<u64>(image, r) - BASE);
  // MSVC switch: mov ecx,[base+idx*4+table]; add rcx,base; jmp rcx. Entries are image-relative.
  // GCC/MinGW switch (DXVK): cmp eax,N; ja default; lea rdx,[rip+table]; movsxd rax,[rdx+rax*4]; add rax,rdx; jmp rax.
  // The table sits in .rdata and its entries are relative to the table itself.
  auto scanTable = [&](u32 start, u32 jmp, const Module& m) {
    Insn y;
    u32 t = 0, gt = 0, gn = 0;
    bool gload = false;
    for (u32 p = start; p < jmp && decode(&image[p], 15, y); p += y.i.length) {
      auto& q = y.o[1];
      if ((y.i.mnemonic == ZYDIS_MNEMONIC_MOV || y.i.mnemonic == ZYDIS_MNEMONIC_MOVSXD) && q.type == ZYDIS_OPERAND_TYPE_MEMORY && q.mem.scale == 4 && q.mem.base != ZYDIS_REGISTER_NONE && q.size == 32) {
        if (inText(m.rva + (u64)q.mem.disp.value)) t = m.rva + (u32)q.mem.disp.value;
        else if (q.mem.disp.value == 0 || !q.mem.disp.has_displacement) gload = true;
      }
      if (y.i.mnemonic == ZYDIS_MNEMONIC_LEA && q.type == ZYDIS_OPERAND_TYPE_MEMORY && q.mem.base == ZYDIS_REGISTER_RIP) {
        u64 a = (u64)(int64_t)(p + y.i.length + q.mem.disp.value);
        if (a < SPAN) gt = (u32)a;
      }
      if (y.i.mnemonic == ZYDIS_MNEMONIC_CMP && q.type == ZYDIS_OPERAND_TYPE_IMMEDIATE && q.imm.value.u < 4096) gn = (u32)q.imm.value.u + 1;
    }
    auto fnRange = [&](u32& lo, u32& hi) {
      lo = jmp > 0x8000 ? jmp - 0x8000 : 0; hi = jmp + 0x8000;
      auto it = std::upper_bound(fn.begin(), fn.end(), jmp, [](u32 v, const Fn& f) { return v < f.b; });
      if (it != fn.begin() && jmp < (it - 1)->e) {  // unwind info may split one function into adjacent ranges
        size_t i = it - fn.begin() - 1, j = i;
        while (i > 0 && fn[i - 1].e == fn[i].b) i--;
        while (j + 1 < fn.size() && fn[j + 1].b == fn[j].e) j++;
        lo = fn[i].b; hi = fn[j].e;
      }
    };
    if (!t && gt && gload) {
      u32 lo, hi;
      fnRange(lo, hi);
      st.tables++;
      u32 n = gn ? gn : 1024, got = 0;
      for (u32 k = 0; k < n && gt + 4 * k + 4 <= SPAN; k++) {
        u32 e = gt + (u32)rdv<int32_t>(image, gt + 4 * k);
        if (e < lo || e >= hi || !decode(&image[e], 15, y)) { if (gn) continue; break; }  // a known size may hold unused slots
        add(e); st.tableTargets++; got++;
      }
      if (!got) { st.tables--; st.missing["(indirect jump without table)"]++; }
      return;
    }
    if (!t) { st.missing["(indirect jump without table)"]++; return; }
    st.tables++;
    u32 lo, hi;
    fnRange(lo, hi);
    for (u32 q = t, end = m.codeEnd(t); q + 4 <= end; q += 4) {
      if (q != t && seen[q]) break;
      u32 e = m.rva + rdv<u32>(image, q);
      if (e < lo || e >= hi || (e >= t && e <= q) || !decode(&image[e], 15, y)) break;
      for (int k = 0; k < 4; k++) tblData[q + k] = 1;
      add(e);
      st.tableTargets++;
    }
  };
  Insn x, tmp;
  ZydisDecoderContext ctx;
  while (!work.empty()) {
    u32 r = work.back();
    work.pop_back();
    u32 hist[16];
    int hn = 0;
    while (inText(r) && !seen[r]) {
      seen[r] = 1;
      order.push_back(r);
      if (!decodeInsn(&image[r], 15, x, ctx)) break;
      // only relative operands (branches, rip-relative lea) and the register of a jmp are looked at here
      const bool ops = (x.i.attributes & ZYDIS_ATTRIB_IS_RELATIVE) || x.i.mnemonic == ZYDIS_MNEMONIC_JMP;
      if (ops && !decodeOperands(x, ctx)) break;
      hist[hn++ & 15] = r;
      u32 nx = r + x.i.length;
      const Module* m = nullptr;
      for (auto& q : mods) if (q.codeEnd(r)) m = &q;
      for (int k = 0; ops && k < x.i.operand_count_visible; k++) {
        auto& o = x.o[k];
        if (o.type == ZYDIS_OPERAND_TYPE_MEMORY && o.mem.base == ZYDIS_REGISTER_RIP && x.i.mnemonic == ZYDIS_MNEMONIC_LEA) {
          u64 t = (u64)(int64_t)(nx + o.mem.disp.value);
          ZydisDecoderContext c2;
          if (inText(t) && decodeInsn(&image[t], 15, tmp, c2)) add(t);
        }
        if (o.type == ZYDIS_OPERAND_TYPE_IMMEDIATE && o.imm.is_relative) add((u64)(int64_t)(nx + o.imm.value.s));
      }
      if (x.i.mnemonic == ZYDIS_MNEMONIC_JMP && x.o[0].type == ZYDIS_OPERAND_TYPE_REGISTER) scanTable(hist[hn > 16 ? hn & 15 : 0], r, *m);
      if (isTerm(x)) break;
      r = nx;
    }
  }
  std::sort(order.begin(), order.end());
  const size_t n = order.size();
  st.insns = n;
  for (size_t i = 0; i < n; i++) at[order[i]] = (int)i;
  auto idx = [&](u32 r) { return r < N ? at[r] : -1; };

  std::vector<Node> nd(n);
  std::vector<uint8_t> fr(n), fw(n), fk(n), lo(n, 0), li(n, 0), bad(n, 0), isFp(n, 0);
  const size_t kStep = 16384;  // nodes per part: every node is worked on by itself
  parallelParts((n + kStep - 1) / kStep, [&](size_t part) {
  Insn x;
  ZydisDecoderContext ctx;
  for (size_t i = part * kStep; i < std::min(n, (part + 1) * kStep); i++) {
    Node& q = nd[i];
    q = {order[i], order[i] + 1, 0, true, false, false};
    if (!decodeInsn(&image[q.rva], 15, x, ctx)) { bad[i] = 1; continue; }
    // operands: the targets of branches, and the count of the shifts (flagsOf)
    auto m0 = x.i.mnemonic;
    if ((isTerm(x) || isJcc(x) || isCall(x) || m0 == ZYDIS_MNEMONIC_SHL || m0 == ZYDIS_MNEMONIC_SHR || m0 == ZYDIS_MNEMONIC_SAR || m0 == ZYDIS_MNEMONIC_ROL || m0 == ZYDIS_MNEMONIC_ROR) &&
        !decodeOperands(x, ctx)) { bad[i] = 1; continue; }
    q.next = q.rva + x.i.length;
    u32 a, b, c;
    flagsOf(x, a, b, c);
    q.term = isTerm(x); q.jcc = isJcc(x); q.call = isCall(x);
    fr[i] = (uint8_t)a; fw[i] = (uint8_t)b; fk[i] = (uint8_t)(q.call ? FALL : c);
    auto mn = x.i.mnemonic;
    isFp[i] = mn == ZYDIS_MNEMONIC_COMISS || mn == ZYDIS_MNEMONIC_UCOMISS || mn == ZYDIS_MNEMONIC_COMISD || mn == ZYDIS_MNEMONIC_UCOMISD;
    if ((q.term || q.jcc || q.call) && x.o[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && x.o[0].imm.is_relative) q.target = (u32)(q.next + x.o[0].imm.value.s);
  }
  });
  for (bool ch = true; ch;) {  // backward: which flags are needed later
    ch = false;
    for (size_t k = n; k-- > 0;) {
      Node& q = nd[k];
      u32 o = 0;
      int j;
      if (!q.term && (j = idx(q.next)) >= 0) o |= li[j];
      if (q.target && !q.call && (j = idx(q.target)) >= 0) o |= li[j];
      u32 in = fr[k] | (o & ~(u32)fk[k]);
      if (o != lo[k] || in != li[k]) { lo[k] = (uint8_t)o; li[k] = (uint8_t)in; ch = true; }
    }
  }
  if (const char* why = getenv("RC_WHY")) {  // debugging aid: who needs the parity flag after the instruction at this rva?
    u32 target = (u32)strtoul(why, 0, 16);
    int s0 = idx(target);
    if (s0 >= 0) {
      std::vector<int> stack; std::vector<char> vis(n, 0);
      { int j; if (!nd[s0].term && (j = idx(nd[s0].next)) >= 0 && (li[j] & FP)) stack.push_back(j); if (nd[s0].target && !nd[s0].call && (j = idx(nd[s0].target)) >= 0 && (li[j] & FP)) stack.push_back(j); }
      printf("why: lo=%x li=%x at %x\n", lo[s0], li[s0], target);
      while (!stack.empty()) {
        int k = stack.back(); stack.pop_back();
        if (vis[k]) continue; vis[k] = 1;
        Node& q = nd[k];
        if (fr[k] & FP) { Insn y; decode(&image[q.rva], 15, y); printf("  reads parity at %x: %s\n", q.rva, ZydisMnemonicGetString(y.i.mnemonic)); continue; }
        if (fk[k] & FP) continue;
        int j;
        if (!q.term && (j = idx(q.next)) >= 0 && (li[j] & FP)) stack.push_back(j);
        if (q.target && !q.call && (j = idx(q.target)) >= 0 && (li[j] & FP)) stack.push_back(j);
      }
    }
  }
  std::vector<int8_t> ki(n, KNone);  // forward: flag layout on entry
  for (bool ch = true; ch;) {
    ch = false;
    for (size_t i = 0; i < n; i++) {
      int out = fw[i] & lo[i] ? (isFp[i] ? KFp : KInt) : ki[i];
      if (out == KNone) continue;
      auto push = [&](u32 r) {
        int j = idx(r);
        if (j < 0 || !li[j] || ki[j] == out || ki[j] == KBad) return;
        ki[j] = ki[j] == KNone ? (int8_t)out : (int8_t)KBad;
        ch = true;
      };
      if (!nd[i].term) push(nd[i].next);
      if (nd[i].target && !nd[i].call) push(nd[i].target);
    }
  }

  // ---- emission
  Asm A;
  A.c.reserve(n * 2);
  struct Fix { size_t at; u32 rva; int kind = KNone; };  // kind: flag layout at the source of the branch
  std::vector<Fix> fix;
  std::vector<u32> off(n, 0);
  std::map<u32, size_t> alt;  // conflict nodes: position of the second version, for branches arriving with KInt flags
  auto outKind = [&](size_t i) { return fw[i] & lo[i] ? (isFp[i] ? (int)KFp : (int)KInt) : (int)ki[i]; };
  auto saveAll = [&] { for (int i = 0; i < 16; i += 2) { A.stpx(i, i + 1, CX, i * 8); A.stpq(i, i + 1, CX, 0x80 + i * 16); } };
  auto loadAll = [&] { for (int i = 0; i < 16; i += 2) { A.stpq(i, i + 1, CX, 0x80 + i * 16, 1); A.stpx(i, i + 1, CX, i * 8, 1); } };
  const u32 PUSHFP = 0xA9BF7BFDu, POPFP = 0xA8C17BFDu, RET = 0xD65F03C0u, BLR = 0xD63F0000u, BR = 0xD61F0000u;
  A.w(0xD4200000u | 0xBAD << 5);  // offset 0 is never a valid target
  // trap stub: x17 = guest address that could not be executed; the runtime may emulate and return
  size_t trapStub = A.pos();
  A.w(PUSHFP); saveAll(); A.mov(1, 1, T1); A.mov(1, 0, CX); A.lsu(3, 0, 1, T0, CX, 0x1B0); A.w(BLR | T0 << 5); loadAll(); A.w(POPFP); A.w(RET);
  // host call stub: w17 = import index; pops the guest return address like a ret
  size_t hostStub = A.pos();
  A.w(PUSHFP); saveAll(); A.mov(0, 1, T1); A.mov(1, 0, CX); A.addsubi(1, 0, 0, T0, 31, 0); A.lsu(3, 0, 0, T0, CX, 0x188);
  A.lsu(3, 0, 1, T0, CX, 0x1A8); A.w(BLR | T0 << 5); loadAll(); A.w(POPFP); A.addsubi(1, 0, 0, RSP, RSP, 8); A.w(RET);
  // hook stub: w17 = hostcall index; the hook may change guest registers; returns Ctx::skip in x17. x19 and x20 survive
  size_t hookStub = A.pos();
  hookOff = u32(A.pos() * 4);
  A.w(PUSHFP); saveAll(); A.mov(0, 1, T1); A.mov(1, 0, CX); A.lsu(3, 0, 1, T0, CX, 0x1A8); A.w(BLR | T0 << 5); loadAll(); A.lsu(3, 0, 1, T1, CX, 0x1C0); A.w(POPFP); A.w(RET);
  // dispatch stub: w17 = guest address that has no translation. The runtime translates it and returns the host address in Ctx::skip; continue there (jump, LR untouched)
  size_t dispatchStub = A.pos();
  dispatchOff = u32(A.pos() * 4);
  // The x86 flags (NZCV) go over to the target: code translated at run time is cut at every branch, so a jcc may read the flags of a cmp
  // in the block before it (Mono's IMT thunks: cmp; jae L ... L: jne). The C++ code of the dispatcher does not keep them.
  A.w(PUSHFP); saveAll(); A.w(0xD53B4200u | T0); A.w(0xA9BF7FF0u);  // mrs x16, nzcv; stp x16, xzr, [sp, #-16]!
  A.mov(1, 1, T1); A.mov(1, 0, CX); A.lsu(3, 0, 0, LR, CX, 0x1D0); A.lsu(3, 0, 1, T0, CX, 0x1C8); A.w(BLR | T0 << 5); loadAll();
  A.w(0xA8C17FF0u); A.w(0xD51B4200u | T0);  // ldp x16, xzr, [sp], #16; msr nzcv, x16
  A.lsu(3, 0, 1, T1, CX, 0x1C0); A.w(POPFP); A.w(BR | T1 << 5);
  (void)dispatchStub;
  std::map<u32, const Hook*> hookAt;
  for (auto& h : hooks) hookAt[h.rva] = &h;
  // void enter(Ctx*, const void* code)
  enterOff = u32(A.pos() * 4);
  A.w(PUSHFP);
  for (int i = 19; i < 29; i += 2) A.w(0xA9BF0000u | (i + 1) << 10 | 31 << 5 | i);
  for (int i = 8; i < 16; i += 2) A.w(0x6DBF0000u | (i + 1) << 10 | 31 << 5 | i);
  A.mov(1, CX, 0); A.mov(1, T0, 1);
  A.stpx(IB, CB, CX, 0x190, 1); A.lsu(3, 0, 1, TB, CX, 0x1A0);
  loadAll(); A.w(0xA9BF7FFEu); A.w(BLR | T0 << 5); A.w(0xF84107FEu); saveAll();  // host frame {lr, 0}: the guest return address that guest_call pushes is 0
  for (int i = 14; i >= 8; i -= 2) A.w(0x6CC10000u | (i + 1) << 10 | 31 << 5 | i);
  for (int i = 27; i >= 19; i -= 2) A.w(0xA8C10000u | (i + 1) << 10 | 31 << 5 | i);
  A.w(POPFP); A.w(RET);
  std::vector<size_t> thunk;
  for (size_t i = 0; i < imports.size(); i++) { thunk.push_back(A.pos()); A.movi(0, T1, i); size_t b = A.b(); A.patch(b, hostStub); }

  // Every instruction is emitted by itself, so parts of the program are emitted side by side and then put in a row.
  // Positions inside a part are relative to it; branches to the stubs are patched when the part has its place.
  struct Part {
    Asm A;
    std::vector<Fix> fix;
    std::map<u32, size_t> alt;
    std::vector<std::pair<size_t, size_t>> stubs;  // (branch in the part, stub in the common code)
    std::vector<u32> missRva;
    std::map<std::string, int> missing;
    size_t unhandled = 0, conflicts = 0;
  };
  std::vector<Part> parts((n + kStep - 1) / kStep);
  parallelParts(parts.size(), [&](size_t pn) {
    Part& part = parts[pn];
    Asm& A = part.A;
    auto& fix = part.fix;
    auto& alt = part.alt;
    auto& stubs = part.stubs;
    const size_t from = pn * kStep, to = std::min(n, from + kStep);
    A.c.reserve((to - from) * 3);
    Insn x;
    auto indirect = [&](bool call) {  // guest target in x17
      A.addsub(1, 1, 0, S0, T1, IB);
      static_assert(SPAN == 1u << 26, "the generated indirect jump check shifts by log2(SPAN)");
      A.lsr(1, T0, S0, 26);
      size_t b1 = A.cbz(1, 1, T0);
      A.lsr_(2, 0, 1, T0, TB, S0, 1);
      size_t b2 = A.cbz(0, 0, T0), dn = 0;
      A.addsub(1, 0, 0, T0, CB, T0);
      A.w((call ? BLR : BR) | T0 << 5);
      if (call) dn = A.b();
      A.here(b1); A.here(b2);
      size_t t = call ? A.bl() : A.b();
      stubs.push_back({t, dispatchStub});
      if (call) A.here(dn);
    };
    auto cbranch = [&](int c, u32 t, u32 r) {
      if (std::abs((int64_t)t - (int64_t)r) < 60000) fix.push_back({A.bc(c), t});
      else { size_t s = A.bc(inv(c)); fix.push_back({A.b(), t}); A.here(s); }
    };
    auto emitJcc = [&](Node& q, ZydisMnemonic M, int kind) {
      if (M == ZYDIS_MNEMONIC_JRCXZ || M == ZYDIS_MNEMONIC_JECXZ) { size_t s = A.cbz(M == ZYDIS_MNEMONIC_JRCXZ, 1, 1); fix.push_back({A.b(), q.target, kind}); A.here(s); return true; }
      int cc = Emit::ccOf(M), c = cc < 0 ? -1 : Emit::map(kind, cc);
      if (c == -1) return false;
      size_t f0 = fix.size();
      if (c >= 0) cbranch(c, q.target, q.rva);
      else if (c == -2) { cbranch(EQ, q.target, q.rva); cbranch(VS, q.target, q.rva); }
      else { size_t s1 = A.bc(EQ), s2 = A.bc(VS); fix.push_back({A.b(), q.target}); A.here(s1); A.here(s2); }
      for (; f0 < fix.size(); f0++) fix[f0].kind = kind;
      return true;
    };
    for (size_t i = from; i < to; i++) {
      Node& q = nd[i];
      off[i] = u32(A.pos());
      if (bad[i]) { A.w(0xD4200000u | 0xBAD << 5); continue; }
      decode(&image[q.rva], 15, x);
      auto M = x.i.mnemonic;
      int kind = ki[i] == KNone ? KInt : ki[i];
      auto miss = [&] {
        part.missing[ZydisMnemonicGetString(M)]++; part.unhandled++; part.missRva.push_back(q.rva);
        A.movi(1, T1, q.rva); A.addsub(1, 0, 0, T1, IB, T1);
        stubs.push_back({A.bl(), trapStub});
      };
      if (M == ZYDIS_MNEMONIC_CPUID || M == ZYDIS_MNEMONIC_PUSHFQ || M == ZYDIS_MNEMONIC_POPFQ) {  // the runtime emulates these, see rt_emu.cpp
        u32 id = M == ZYDIS_MNEMONIC_CPUID ? 0xF001 : M == ZYDIS_MNEMONIC_PUSHFQ ? 0xF002 : 0xF003;
        A.w(0xD53B4200u | S0); A.mov(1, S1, LR); A.movi(0, T1, 0x10000 + id);  // keep the flags and the return address
        stubs.push_back({A.bl(), hookStub});
        A.w(0xD51B4200u | S0); A.mov(1, LR, S1);
        continue;
      }
      bool conflict = ki[i] == KBad && fr[i];
      if (auto h = hookAt.find(q.rva); h != hookAt.end() && !conflict) {
        A.lsu(3, 0, 1, T1, CX, 0x1B8); A.lsu(2, 0, 1, T1, T1, h->second->id * 4);
        size_t off1 = A.cbz(0, 0, T1);
        A.w(0xD53B4200u | S0); A.mov(1, S1, LR); A.movi(0, T1, 0x10000 + h->second->id);  // keep the flags and the return address
        stubs.push_back({A.bl(), hookStub});
        A.w(0xD51B4200u | S0); A.mov(1, LR, S1);
        if (h->second->skipTo) { size_t go = A.cbz(1, 0, T1); fix.push_back({A.b(), h->second->skipTo, kind}); A.here(go); }
        A.here(off1);
      }
      if (conflict) {  // reached with both flag layouts: emit one version per layout
        part.conflicts++;
        // SETcc and CMOVcc only read the flags, so they can have two versions like a jcc (compilers merge a cmp path and a comiss path
        // into one "seta al"). Flags that are still needed after the instruction would reach the next one in either layout: not handled.
        if (q.term || q.call || lo[i]) { miss(); continue; }
        bool fall = i > 0 && nd[i - 1].next == q.rva && !nd[i - 1].term;
        size_t over = 0;
        if (fall && outKind(i - 1) == KInt) over = A.b();  // fallthrough carries integer flags: skip to the second version
        off[i] = u32(A.pos());
        auto version = [&](int k) { int ko; return q.jcc ? emitJcc(q, M, k) : emitOne(A, x, q.rva, lo[i], k, ko); };
        if (!version(KFp)) miss();
        fix.push_back({A.b(), q.next});
        if (over) A.here(over);
        alt[q.rva] = A.pos();
        if (!version(KInt)) miss();
      }
      else if (q.call || M == ZYDIS_MNEMONIC_JMP) {
        if (!q.target) {
          Emit e;
          e.rva = q.rva; e.x = &x;
          if (x.o[0].size != 64) { miss(); continue; }
          int r = e.rv(x.o[0], 64, T1);
          if (!e.ok) { miss(); continue; }
          if (r != T1) e.a.mov(1, T1, r);
          A.c.insert(A.c.end(), e.a.c.begin(), e.a.c.end());
        }
        if (!q.call) { if (q.target) fix.push_back({A.b(), q.target, outKind(i)}); else indirect(false); continue; }
        if (q.next < (1 << 24)) { A.addsubi(1, 0, 0, S0, IB, q.next >> 12, 1); A.addsubi(1, 0, 0, S0, S0, q.next & 4095); }
        else { A.movi(1, S0, q.next); A.addsub(1, 0, 0, S0, IB, S0); }
        A.w(0xA9BF0000u | S0 << 10 | 31u << 5 | LR);  // host frame {lr, guest return address}: translated run-time code checks its returns against it (rt_dbt.cpp)
        A.lsi(3, 0, 0, S0, RSP, -8, 3);
        if (q.target) fix.push_back({A.bl(), q.target}); else indirect(true);
        A.lsi(3, 0, 1, LR, 31, 16, 1);
      } else if (M == ZYDIS_MNEMONIC_RET) {
        u32 k = 8 + (x.i.operand_count_visible ? (u32)x.o[0].imm.value.u : 0);
        if (k < 4096) A.addsubi(1, 0, 0, RSP, RSP, k);
        A.w(RET);
      } else if (q.jcc) {
        if (!emitJcc(q, M, kind)) miss();
      } else if (q.term) miss();
      else { int ko; if (!emitOne(A, x, q.rva, lo[i], kind, ko)) miss(); }
      if (!q.term && (i + 1 >= n || nd[i + 1].rva != q.next)) fix.push_back({A.b(), q.next, outKind(i)});
    }
  });
  {
    size_t total = A.c.size();
    for (auto& p : parts) total += p.A.c.size();
    A.c.reserve(total + 4096);
  }
  {
    size_t total = fix.size();
    for (auto& p : parts) total += p.fix.size();
    fix.reserve(total);
  }
  for (size_t pn = 0; pn < parts.size(); pn++) {
    Part& p = parts[pn];
    const size_t base = A.pos();
    A.c.insert(A.c.end(), p.A.c.begin(), p.A.c.end());
    std::vector<uint32_t>().swap(p.A.c);
    for (auto& s : p.stubs) A.patch(base + s.first, s.second);
    for (auto& f : p.fix) fix.push_back({base + f.at, f.rva, f.kind});
    for (auto& a : p.alt) alt[a.first] = base + a.second;
    for (size_t i = pn * kStep; i < std::min(n, (pn + 1) * kStep); i++) off[i] += (u32)base;
    missRva.insert(missRva.end(), p.missRva.begin(), p.missRva.end());
    for (auto& m : p.missing) st.missing[m.first] += m.second;
    st.unhandled += p.unhandled; st.kindConflicts += p.conflicts;
    p = Part();
  }
  for (auto& f : fix) {
    int j = idx(f.rva);
    auto al = alt.find(f.rva);
    if (al != alt.end() && f.kind == KInt) { A.patch(f.at, al->second); continue; }
    if (j >= 0) { A.patch(f.at, off[j]); continue; }
    st.missing["(branch to undecoded)"]++;
    size_t to = trapStub;
    if ((A.c[f.at] & 0x7C000000u) == 0x14000000u) {  // B / BL: they reach a stub that names the target for the crash report
      to = A.pos();
      A.movi(1, T1, f.rva); A.addsub(1, 0, 0, T1, IB, T1);
      A.patch(A.b(), trapStub);
    }
    A.patch(f.at, to);
  }
  for (size_t i = 0; i < n; i++) if (!bad[i] && !tblData[nd[i].rva]) map.push_back({nd[i].rva, off[i] * 4});
  for (size_t i = 0; i < imports.size(); i++) map.push_back({imports[i].thunkRva, u32(thunk[i] * 4)});
  code = std::move(A.c);
}

// ---- translation cache -------------------------------------------------------------------------------------------
// The result of translate() depends only on the module bytes and on this build of the translator, so it can be stored
// and loaded on the next start (11 s and 750 MB of temporary memory on a phone become a file read).
#ifndef RC_BUILD_ID
#define RC_BUILD_ID __DATE__ " " __TIME__
#endif
static const char kBuild[] = "komodo-rc1 " RC_BUILD_ID;
// for the other cache (rt_dbt.cpp), which also holds output of this translator
const char* rc_build() { return kBuild; }
bool Recomp::saveCache(const std::string& path) {
  std::string tmp = path + ".tmp";
  FILE* f = fopen(tmp.c_str(), "wb");
  if (!f) return false;
  auto w = [&](const void* p, size_t n) { return fwrite(p, 1, n, f) == n; };
  auto w64 = [&](uint64_t v) { return w(&v, 8); };
  bool ok = w("KRC2", 4) && w64(strlen(kBuild)) && w(kBuild, strlen(kBuild)) && w64(fp) && w64(enterOff) && w64(dispatchOff) && w64(hookOff) && w64(st.insns) && w64(st.unhandled) &&
            w64(st.tables) && w64(st.tableTargets) && w64(st.kindConflicts) && w64(st.missing.size());
  for (auto& m : st.missing) ok = ok && w64(m.first.size()) && w(m.first.data(), m.first.size()) && w64((uint64_t)m.second);
  ok = ok && w64(missRva.size()) && w(missRva.data(), missRva.size() * 4) && w64(code.size()) && w(code.data(), code.size() * 4) &&
       w64(map.size()) && w(map.data(), map.size() * 8) && w("END!", 4);
  ok = (fclose(f) == 0) && ok;
  if (!ok) { remove(tmp.c_str()); return false; }
  return rename(tmp.c_str(), path.c_str()) == 0;
}
// Call after load() (which sets fp) and instead of translate(). False if the file is missing, old, or for other input.
bool Recomp::loadCache(const std::string& path) {
  cacheWhy.clear();
  FILE* f = fopen(path.c_str(), "rb");
  if (!f) { cacheWhy = "no cache file yet"; return false; }
  auto r = [&](void* p, size_t n) { return fread(p, 1, n, f) == n; };
  uint64_t v = 0;
  auto r64 = [&]() { if (!r(&v, 8)) v = ~0ull; return v; };
  char mg[4];
  bool ok = r(mg, 4) && !memcmp(mg, "KRC2", 4);
  if (!ok) cacheWhy = "not a cache file";
  uint64_t bl = ok ? r64() : 0;
  std::string b(ok && bl < 256 ? bl : 0, 0);
  ok = ok && bl < 256 && r(b.data(), b.size());
  if (ok && b != kBuild) { cacheWhy = "written by another build of the app"; ok = false; }
  if (ok && r64() != fp) { cacheWhy = "game files are not the same as when it was written"; ok = false; }
  Recomp t;  // fill a scratch copy first, so a bad file leaves this object untouched
  if (ok) { t.enterOff = (uint32_t)r64(); t.dispatchOff = (uint32_t)r64(); t.hookOff = (uint32_t)r64(); t.st.insns = r64(); t.st.unhandled = r64(); t.st.tables = r64(); t.st.tableTargets = r64(); t.st.kindConflicts = r64(); }
  uint64_t nm = ok ? r64() : 0;
  for (uint64_t i = 0; ok && i < nm && i < 4096; i++) {
    uint64_t l = r64();
    std::string k(l < 256 ? l : 0, 0);
    ok = l < 256 && r(k.data(), k.size());
    int c = ok ? (int)r64() : 0;
    t.st.missing[k] = c;
  }
  uint64_t n = ok ? r64() : 0;
  ok = ok && n < (1u << 24); if (ok) { t.missRva.resize(n); ok = r(t.missRva.data(), n * 4); }
  n = ok ? r64() : 0;
  ok = ok && n < (1u << 28); if (ok) { t.code.resize(n); ok = r(t.code.data(), n * 4); }
  n = ok ? r64() : 0;
  ok = ok && n < (1u << 27); if (ok) { t.map.resize(n); ok = r(t.map.data(), n * 8); }
  ok = ok && r(mg, 4) && !memcmp(mg, "END!", 4);
  fclose(f);
  if (!ok) { if (cacheWhy.empty()) cacheWhy = "file is cut short or damaged"; return false; }
  // the thunks of the imports are part of map, but load() decides their rva: they must agree with this file
  enterOff = t.enterOff; dispatchOff = t.dispatchOff; hookOff = t.hookOff; st = std::move(t.st); missRva = std::move(t.missRva); code = std::move(t.code); map = std::move(t.map);
  return true;
}
