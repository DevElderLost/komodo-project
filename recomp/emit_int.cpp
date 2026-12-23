#include "emit.h"
#include <cstdio>
#include <cstdlib>
#define I(n) case ZYDIS_MNEMONIC_##n
void a64_range() { fprintf(stderr, "branch out of range\n"); abort(); }

static const ZydisDecoder* decoder() {
  static ZydisDecoder dec;
  static bool init = (ZydisDecoderInit(&dec, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64), true);
  (void)init;
  return &dec;
}
bool decode(const uint8_t* p, size_t n, Insn& x) { return ZYAN_SUCCESS(ZydisDecoderDecodeFull(decoder(), p, n, &x.i, x.o)); }
bool decodeInsn(const uint8_t* p, size_t n, Insn& x, ZydisDecoderContext& ctx) { return ZYAN_SUCCESS(ZydisDecoderDecodeInstruction(decoder(), &ctx, p, n, &x.i)); }
bool decodeOperands(Insn& x, const ZydisDecoderContext& ctx) { return ZYAN_SUCCESS(ZydisDecoderDecodeOperands(decoder(), &ctx, &x.i, x.o, x.i.operand_count)); }
static uint32_t cvtf(uint32_t f) {
  return (f & ZYDIS_CPUFLAG_CF ? FC : 0) | (f & ZYDIS_CPUFLAG_ZF ? FZ : 0) | (f & ZYDIS_CPUFLAG_SF ? FS : 0) | (f & ZYDIS_CPUFLAG_OF ? FO : 0) | (f & ZYDIS_CPUFLAG_PF ? FP : 0);
}
void flagsOf(const Insn& x, uint32_t& rd, uint32_t& wr, uint32_t& kill) {
  rd = wr = kill = 0;
  if (!x.i.cpu_flags) return;
  auto* f = x.i.cpu_flags;
  rd = cvtf(f->tested);
  wr = cvtf(f->modified | f->set_0 | f->set_1 | f->undefined);
  kill = wr;
  switch (x.i.mnemonic) {
    I(PUSHFQ): rd = 0; break;  // emulated by the runtime, which does not model individual flags
    I(SHL): I(SHR): I(SAR): I(ROL): I(ROR):
      if (x.o[1].type == ZYDIS_OPERAND_TYPE_REGISTER) kill = 0;  // count may be zero
      else if ((x.o[1].imm.value.u & (x.o[0].size == 64 ? 63 : 31)) == 0) wr = kill = 0;
      break;
    default: break;
  }
}

// ---- addresses
void Emit::addc(int d, int n, int64_t v) {
  uint64_t m = v < 0 ? 0 - (uint64_t)v : (uint64_t)v;
  int s = v < 0;
  if (m < 4096) a.addsubi(1, s, 0, d, n, (uint32_t)m);
  else if (m < (1 << 24)) {
    a.addsubi(1, s, 0, d, n, uint32_t(m >> 12), 1);
    if (m & 4095) a.addsubi(1, s, 0, d, d, uint32_t(m & 4095));
  } else {
    int t = n == T1 ? S4 : T1;
    a.movi(1, t, (uint64_t)v);
    a.addsub(1, 0, 0, d, n, t);
  }
}
Emit::EA Emit::norm(int b, int64_t d, int sz, bool plain) {
  if (!plain && ((d >= 0 && !(d & ((1 << sz) - 1)) && d < (int64_t(4096) << sz)) || (d >= -256 && d < 256))) return {b, d, -1, 0};
  if (d == 0) return {b, 0, -1, 0};
  addc(T0, b, d);
  return {T0, 0, -1, 0};
}
Emit::EA Emit::ea(const Op& o, int sz, bool plain) {
  auto& m = o.mem;
  if (m.segment == ZYDIS_REGISTER_FS) { fail(); return {T0, 0, -1, 0}; }
  int64_t d = m.disp.value;
  int s = m.scale == 8 ? 3 : m.scale == 4 ? 2 : m.scale == 2 ? 1 : 0;
  if (x->i.address_width != 64) {  // 67h prefix: base + index * scale + disp wraps at 32 bits and is zero extended
    if (x->i.address_width != 32 || m.base == ZYDIS_REGISTER_EIP) { fail(); return {T0, 0, -1, 0}; }
    int b = m.base != ZYDIS_REGISTER_NONE ? gpr(m.base).id : -1;
    if (m.index != ZYDIS_REGISTER_NONE) {
      int ix = gpr(m.index).id;
      if (b >= 0) a.addsub(0, 0, 0, T0, b, ix, 0, s); else a.lsl(0, T0, ix, s);
    } else if (b >= 0) a.mov(0, T0, b);
    else a.movi(0, T0, 0);
    if (d) { addc(T0, T0, d); a.mov(0, T0, T0); }
    if (m.segment == ZYDIS_REGISTER_GS) {  // the segment base is added after the wrap, in 64 bits
      a.lsu(3, 0, 1, T1, CX, 0x180);
      a.addsub(1, 0, 0, T0, T0, T1);
    }
    return {T0, 0, -1, 0};
  }
  if (m.segment == ZYDIS_REGISTER_GS) {
    a.lsu(3, 0, 1, T0, CX, 0x180);
    if (m.base != ZYDIS_REGISTER_NONE) a.addsub(1, 0, 0, T0, T0, gpr(m.base).id);
    if (m.index != ZYDIS_REGISTER_NONE) a.addsub(1, 0, 0, T0, T0, gpr(m.index).id, 0, s);
    return norm(T0, d, sz, plain);
  }
  if (m.base == ZYDIS_REGISTER_RIP) {
    uint64_t t = ripTarget(o);
    if (t < (1 << 24)) { a.addsubi(1, 0, 0, T0, IB, uint32_t(t >> 12), 1); return norm(T0, t & 4095, sz, plain); }
    a.movi(1, T0, t);
    a.addsub(1, 0, 0, T0, IB, T0);
    return {T0, 0, -1, 0};
  }
  int base = m.base != ZYDIS_REGISTER_NONE ? gpr(m.base).id : -1;
  if (m.index != ZYDIS_REGISTER_NONE) {
    int ix = gpr(m.index).id;
    if (base >= 0 && d == 0 && !plain && (s == 0 || s == sz)) return {base, 0, ix, s};
    if (base >= 0) a.addsub(1, 0, 0, T0, base, ix, 0, s); else a.lsl(1, T0, ix, s);
    return norm(T0, d, sz, plain);
  }
  if (base < 0) { a.movi(1, T0, (uint64_t)d); return {T0, 0, -1, 0}; }
  return norm(base, d, sz, plain);
}
void Emit::ls(int sz, int fp, int opc, int t, const EA& e) {
  if (e.idx >= 0) a.lsr_(sz, fp, opc, t, e.base, e.idx, e.sh ? 1 : 0);
  else if (e.off >= 0 && !(e.off & ((1 << sz) - 1))) a.lsu(sz, fp, opc, t, e.base, (uint32_t)e.off);
  else a.lsi(sz, fp, opc, t, e.base, (int)e.off);
}

// ---- operands
int Emit::rv(const Op& o, int bits, int tmp) {
  if (isreg(o)) {
    Rg r = gpr(o.reg.value);
    if (r.hi) { a.ubfx(0, tmp, r.id, 8, 8); return tmp; }
    return r.id;
  }
  if (isimm(o)) { a.movi(bits == 64, tmp, immv(o, bits)); return tmp; }
  ld(lg(bits), tmp, o);
  return tmp;
}
int Emit::rz(const Op& o, int bits, int tmp) {
  int r = rv(o, bits, tmp);
  if (r == tmp || bits == 64) return r;
  if (bits == 32) a.mov(0, tmp, r); else a.ubfx(0, tmp, r, 0, bits);
  return tmp;
}
int Emit::rs(const Op& o, int bits, int tmp) {
  int r = rv(o, bits, tmp);
  if (bits == 64) return r;
  a.sbfx(1, tmp, r, 0, bits);
  return tmp;
}
void Emit::wr(const Op& o, int bits, int r) {
  if (ismem(o)) { str(lg(bits), r, o); return; }
  Rg g = gpr(o.reg.value);
  if (bits >= 32) { if (g.id != r) a.mov(bits == 64, g.id, r); }
  else a.bfi(1, g.id, r, g.hi ? 8 : 0, bits);
}
bool Emit::rmwAddr(const Op& o) {
  if (!ismem(o)) return false;
  EA e = ea(o, 0, true);
  a.mov(1, S3, e.base);
  return true;
}
int Emit::rmwLoad(const Op& o, int bits, int tmp) {
  if (!rmwAddr(o)) return rv(o, bits, tmp);
  a.lsu(lg(bits), 0, 1, tmp, S3, 0);
  return tmp;
}

// ---- x87
// The work is done in C (rt_x87): save the guest registers, call, load them again (fnstsw writes ax).
void Emit::x87() {
  auto& i = x->i;
  if (i.mnemonic == ZYDIS_MNEMONIC_FWAIT) return;
  if (i.opcode < 0xD8 || i.opcode > 0xDF || i.opcode_map != ZYDIS_OPCODE_MAP_DEFAULT) { fail(); return; }
  int mod = i.raw.modrm.mod, reg = i.raw.modrm.reg, rm = i.raw.modrm.rm, k = i.opcode - 0xD8;
  bool known;
  if (mod != 3) {  // bit n: the memory form with /n is done
    static const uint8_t mem[8] = {0xF3, 0x0D, 0x00, 0x03, 0xF3, 0x8F, 0x00, 0x23};
    known = mem[k] >> reg & 1;
  } else {
    int m = 0xC0 | reg << 3 | rm;
    if (k == 0 || k == 4 || k == 6) known = reg != 2 && reg != 3;
    else if (k == 1) known = reg <= 1 || m == 0xD0 || m == 0xE0 || m == 0xE1 || m == 0xE5 || (m >= 0xE8 && m <= 0xEE) || (m >= 0xF0 && m <= 0xF3) || m == 0xF5 || m == 0xF8 || m >= 0xFA;
    else if (k == 5) known = reg == 0 || reg == 2 || reg == 3;
    else known = k == 7 && m == 0xE0;
  }
  if (!known) { fail(); return; }
  uint32_t op = uint32_t(i.opcode) << 8 | (mod == 3 ? 0xC0 | reg << 3 | rm : reg << 3);
  if (mod != 3) {
    int n = 0;
    while (n < i.operand_count && !ismem(x->o[n])) n++;
    if (n == i.operand_count) { fail(); return; }
    EA e = ea(x->o[n], 0, true);
    a.mov(1, T1, e.base);
  } else a.movi(1, T1, 0);
  a.mov(1, S0, LR);
  for (int r = 0; r < 16; r += 2) { a.stpx(r, r + 1, CX, r * 8); a.stpq(r, r + 1, CX, 0x80 + r * 16); }
  a.mov(1, 2, T1);
  a.movi(0, 1, op);
  a.mov(1, 0, CX);
  a.lsu(3, 0, 1, T0, CX, 0x1D8);
  a.w(0xD63F0000u | T0 << 5);  // blr
  for (int r = 0; r < 16; r += 2) { a.stpq(r, r + 1, CX, 0x80 + r * 16, 1); a.stpx(r, r + 1, CX, r * 8, 1); }
  a.mov(1, LR, S0);
  a.clob = true;  // the C function does not keep NZCV
}

// ---- flags
void Emit::setNZ(int r, int bits) {  // CF=0, OF=0
  outKind = KInt;
  if (bits >= 32) { a.logic(bits == 64, 1, T1, ZR, r); a.addsubi(bits == 64, 1, 1, ZR, T1, 0); }
  else { a.lsl(0, T1, r, 32 - bits); a.addsubi(0, 1, 1, ZR, T1, 0); }
}
void Emit::flipC() { a.mrs(T1); a.logici(1, 2, T1, T1, 1u << 29); a.msr(T1); }
void Emit::patchCO(int cf, int of) {
  a.mrs(T1);
  if (cf >= 0) { a.logici(0, 2, cf, cf, 1); a.bfi(1, T1, cf, 29, 1); }
  if (of >= 0) a.bfi(1, T1, of, 28, 1);
  a.msr(T1);
}
int Emit::ccOf(ZydisMnemonic m) {
  switch (m) {
#define C3(n, s) I(J##s): I(SET##s): I(CMOV##s): return n;
    C3(0, O) C3(1, NO) C3(2, B) C3(3, NB) C3(4, Z) C3(5, NZ) C3(6, BE) C3(7, NBE)
    C3(8, S) C3(9, NS) C3(10, P) C3(11, NP) C3(12, L) C3(13, NL) C3(14, LE) C3(15, NLE)
#undef C3
    default: return -1;
  }
}
int Emit::map(int kind, int cc) {
  static const int in[16] = {VS, VC, CC, CS, EQ, NE, LS, HI, MI, PL, -1, -1, LT, GE, LE, GT};
  static const int fp[16] = {-1, -1, LT, GE, -2, -3, LE, GT, -1, -1, VS, VC, -1, -1, -1, -1};
  return (kind == KFp ? fp : in)[cc];
}
void Emit::csetx(int d, int cc) {
  int c = cond(cc);
  if (c >= 0) a.cset(d, c);
  else if (c == -2) { a.cset(d, EQ); a.cset(T1, VS); a.logic(0, 1, d, d, T1); }
  else if (c == -3) { a.cset(d, NE); a.csel(0, d, d, ZR, VC); }
}

// ---- integer instructions
void Emit::arith(int op) {  // 0 add 1 sub 2 cmp
  auto& d = x->o[0]; auto& s = x->o[1];
  int bits = d.size, sf = bits == 64, sub = op != 0;
  bool fl = live != 0;
  if (op == 2 && !fl) return;
  if (fl) outKind = KInt;
  int l = op == 2 ? rv(d, bits, S0) : rmwLoad(d, bits, S0), out = op == 2 ? ZR : dr(d, bits, S1);
  bool fix = fl && !sub && (live & FC);
  if (isimm(s) && bits >= 32) {
    int64_t v = bits == 64 ? s.imm.value.s : (int64_t)(int32_t)s.imm.value.u;
    uint64_t m = v < 0 ? 0 - (uint64_t)v : (uint64_t)v;
    bool fits = m < 4096 || (!(m & 4095) && m < (1 << 24));
    if (fits && (!fl || v >= 0)) {
      bool sh = m >= 4096;
      a.addsubi(sf, sub ^ (v < 0), fl, out, l, uint32_t(sh ? m >> 12 : m), sh);
      if (fix) flipC();
      if (op != 2) rmwStore(d, bits, out);
      return;
    }
  }
  int r = rv(s, bits, S2);
  if (bits >= 32) a.addsub(sf, sub, fl, out, l, r);
  else if (fl) {
    a.lsl(0, S4, l, 32 - bits);
    a.addsub(0, sub, 1, S4, S4, r, 0, 32 - bits);
    a.lsr(0, S1, S4, 32 - bits);
  } else a.addsub(0, sub, 0, S1, l, r);
  if (fix) flipC();
  if (op != 2) rmwStore(d, bits, bits >= 32 ? out : S1);
}
void Emit::logical(int op) {  // 0 and 1 or 2 xor 3 test
  auto& d = x->o[0]; auto& s = x->o[1];
  int bits = d.size, sf = bits == 64;
  bool fl = live != 0, same = sameReg(d, s);
  if (op == 3 && !fl) return;
  if (op == 2 && same && bits >= 32) { int g = gpr(d.reg.value).id; a.movi(0, g, 0); if (fl) setNZ(g, bits); return; }
  int l = op == 3 ? rv(d, bits, S0) : rmwLoad(d, bits, S0), o2 = op == 3 ? 0 : op, out = op == 3 ? S1 : dr(d, bits, S1);
  if (same && op != 2) { if (bits == 32 && op != 3) a.mov(0, out, l); if (fl) setNZ(l, bits); return; }
  if (!(isimm(s) && a.logici(sf, o2, out, l, immv(s, bits)))) { int r = rv(s, bits, S2); a.logic(sf, o2, out, l, r); }
  if (fl) setNZ(out, bits);
  if (op != 3) rmwStore(d, bits, out);
}
void Emit::adcsbb(int sub) {
  auto& d = x->o[0]; auto& s = x->o[1];
  int bits = d.size, sf = bits == 64;
  bool fl = live != 0;
  if (kind == KFp) { csetx(S4, 2); a.addsub(0, 1, 1, ZR, ZR, S4); kind = KInt; }  // C = !CF
  int l = rmwLoad(d, bits, S0), r = rv(s, bits, S2), out = dr(d, bits, S1);
  if (fl) outKind = KInt;
  if (bits < 32) {
    if (fl && !(sub && sameReg(d, s))) { fail(); return; }
    if (sub) a.adcs(0, 1, 0, S1, l, r);
    else { a.cset(S4, CC); a.addsub(0, 0, 0, S1, l, r); a.addsub(0, 0, 0, S1, S1, S4); }
    if (fl) { a.cset(S4, CC); a.addsub(0, 1, 1, ZR, ZR, S4); }
    rmwStore(d, bits, S1);
    return;
  }
  if (sub) a.adcs(sf, 1, fl, out, l, r);
  else { flipC(); a.adcs(sf, 0, fl, out, l, r); if (fl && (live & FC)) flipC(); }
  rmwStore(d, bits, out);
}
void Emit::incdec(int sub) {
  auto& d = x->o[0];
  int bits = d.size, sf = bits == 64;
  bool fl = live != 0, keep = fl && (pass & FC);
  self = fl;
  if (keep) csetx(S4, 2);
  int l = rmwLoad(d, bits, S0), out = dr(d, bits, S1);
  if (bits >= 32) a.addsubi(sf, sub, fl, out, l, 1);
  else if (fl) {
    a.lsl(0, S2, l, 32 - bits); a.movi(0, T1, 1u << (32 - bits));
    a.addsub(0, sub, 1, S2, S2, T1); a.lsr(0, S1, S2, 32 - bits);
  } else a.addsubi(0, sub, 0, S1, l, 1);
  if (fl) { outKind = KInt; if (keep) patchCO(S4, -1); }
  rmwStore(d, bits, out);
}
void Emit::shift(int op) {  // 0 shl 1 shr 2 sar 3 rol 4 ror
  auto& d = x->o[0]; auto& s = x->o[1];
  int bits = d.size, sf = bits == 64;
  bool fl = live != 0, cl = isreg(s);
  int n = cl ? 0 : int(s.imm.value.u & (sf ? 63 : 31));
  if (!cl && n == 0) { if (bits == 32 && isreg(d)) { int g = gpr(d.reg.value).id; a.mov(0, g, g); } return; }
  if (fl && (live & FP)) { fail(); return; }
  if (op >= 3 && fl && kind == KFp) { fail(); return; }
  int l = rmwLoad(d, bits, S0), out = dr(d, bits, S1), src = l;
  if (bits < 32) { if (op == 2) a.sbfx(0, S0, l, 0, bits); else a.ubfx(0, S0, l, 0, bits); src = S0; }
  else if (fl && out == l) { a.mov(sf, S0, l); src = S0; }
  if (op >= 3 && bits < 32) {
    if (fl) { fail(); return; }
    a.logic(0, 1, S0, S0, S0, 0, bits);
    if (bits == 8) a.logic(0, 1, S0, S0, S0, 0, 16);
    if (!cl) { int k = (op == 3 ? 32 - n : n) & 31; a.extr(0, S1, S0, S0, k); }
    else if (op == 3) { a.addsub(0, 1, 0, S2, ZR, 1); a.r2(0, 0x2C00, S1, S0, S2); }
    else a.r2(0, 0x2C00, S1, S0, 1);
    rmwStore(d, bits, S1);
    return;
  }
  if (!cl) {
    if (op == 0) a.lsl(sf, out, src, n);
    else if (op == 1) a.lsr(sf, out, src, n);
    else if (op == 2) a.asr(sf, out, src, n);
    else a.extr(sf, out, src, src, op == 3 ? bits - n : n);
    if (fl) {
      self = true;
      if (op < 3) setNZ(out, bits);
      if (live & (FC | FO)) {
        int of = -1;
        if (op == 0) { if (n > bits) a.movi(0, S2, 0); else a.ubfx(1, S2, src, bits - n, 1); }
        else if (op < 3) a.ubfx(1, S2, src, n - 1 > 31 && !sf ? 31 : n - 1, 1);
        else a.ubfx(1, S2, out, op == 3 ? 0 : bits - 1, 1);
        if (live & FO) {
          of = S4;
          if (op == 0 || op == 3) { a.ubfx(1, S4, out, bits - 1, 1); a.logic(0, 2, S4, S4, S2); }
          else if (op == 1) a.ubfx(1, S4, src, bits - 1, 1);
          else if (op == 2) a.movi(0, S4, 0);
          else { a.ubfx(1, S4, out, bits - 2, 1); a.logic(0, 2, S4, S4, S2); }
        }
        patchCO(S2, of);
        outKind = KInt;
      }
    }
    rmwStore(d, bits, out);
    return;
  }
  // count in cl
  size_t skip = 0;
  int cnt = 1;
  if (fl) {
    if (op >= 3 || kind == KFp || (live & FO)) { fail(); return; }
    self = true;
    a.logici(0, 0, S2, 1, sf ? 63 : 31); cnt = S2;
    if (bits == 32 && isreg(d)) a.mov(0, out, l);
    skip = a.cbz(0, 0, S2);
  }
  static const uint32_t ops[] = {0x2000, 0x2400, 0x2800};
  if (op < 3) a.r2(sf, ops[op], out, src, cnt);
  else if (op == 4) a.r2(sf, 0x2C00, out, src, cnt);
  else { a.addsub(0, 1, 0, S2, ZR, cnt); a.r2(sf, 0x2C00, out, src, S2); }
  if (fl) {
    setNZ(out, bits);
    if (live & FC) {
      if (op == 0) {
        if (sf) { a.addsub(0, 1, 0, S2, ZR, S2); a.r2(1, 0x2400, S2, src, S2); }
        else { a.r2(1, 0x2000, S2, src, S2); a.lsr(1, S2, S2, bits); }
      } else { a.addsubi(0, 1, 0, S2, S2, 1); a.r2(sf, op == 2 ? 0x2800 : 0x2400, S2, src, S2); }
      a.logici(0, 0, S2, S2, 1);
      patchCO(S2, -1);
    }
  }
  rmwStore(d, bits, out);
  if (fl) a.here(skip);
}
void Emit::bitop(int op) {  // 0 bt 1 bts 2 btr 3 btc
  auto& d = x->o[0]; auto& s = x->o[1];
  int bits = d.size, sf = bits == 64, l;
  if (ismem(d) && isreg(s)) {  // bit string addressing
    EA e = ea(d, 0, true);
    a.mov(1, S3, e.base);
    int r = rs(s, bits, S2);
    a.asr(1, S4, r, sf ? 6 : bits == 32 ? 5 : 4);
    a.addsub(1, 0, 0, S3, S3, S4, 0, lg(bits));
    a.lsu(lg(bits), 0, 1, S0, S3, 0);
    l = S0;
  } else l = rmwLoad(d, bits, S0);
  int out = dr(d, bits, S1);
  if (isimm(s)) {
    int k = int(s.imm.value.u & (bits - 1));
    a.ubfx(1, S4, l, k, 1);
    if (op) a.movi(1, S2, 1ull << k);
  } else {
    int r = gpr(s.reg.value).id;
    if (bits < 32) { a.logici(0, 0, S2, r, 15); r = S2; }
    a.r2(sf, 0x2400, S4, l, r);
    a.logici(0, 0, S4, S4, 1);
    if (op) { a.movi(1, T1, 1); a.r2(sf, 0x2000, S2, T1, r); }
  }
  if (op == 1) a.logic(sf, 1, out, l, S2);
  else if (op == 2) a.logic(sf, 0, out, l, S2, 0, 0, 1);
  else if (op == 3) a.logic(sf, 2, out, l, S2);
  if (op) rmwStore(d, bits, out);
  if (live & FC) {
    if (pass & FZ) { if (kind == KFp) { fail(); return; } self = true; patchCO(S4, -1); }
    else a.addsub(0, 1, 1, ZR, ZR, S4);
    outKind = KInt;
  }
}
void Emit::muldiv() {
  auto m = x->i.mnemonic;
  auto& o = x->o[0];
  int bits = o.size, sf = bits == 64;
  bool sg = m == ZYDIS_MNEMONIC_IMUL || m == ZYDIS_MNEMONIC_IDIV, fl = live != 0;
  if (m == ZYDIS_MNEMONIC_MUL || m == ZYDIS_MNEMONIC_IMUL) {
    if (fl) outKind = KInt;
    int r = sg ? rs(o, bits, S0) : rz(o, bits, S0);
    if (sf) {
      a.x3(sg ? 0x9B407C00u : 0x9BC07C00u, S1, 0, r);
      a.madd(1, 0, 0, 0, r, ZR);
      a.mov(1, 2, S1);
      if (fl) { if (sg) a.addsub(1, 1, 1, ZR, S1, 0, 2, 63); else a.addsubi(1, 1, 1, ZR, S1, 0); }
    } else {
      if (sg) a.sbfx(1, S1, 0, 0, bits); else a.ubfx(1, S1, 0, 0, bits);
      a.madd(1, 0, S1, S1, r, ZR);
      if (bits == 32) { a.lsr(1, 2, S1, 32); a.mov(0, 0, S1); }
      else if (bits == 16) { a.bfi(1, 0, S1, 0, 16); a.lsr(1, S2, S1, 16); a.bfi(1, 2, S2, 0, 16); }
      else a.bfi(1, 0, S1, 0, 16);
      if (fl) { if (sg) a.sbfx(1, S2, S1, 0, bits); else a.ubfx(1, S2, S1, 0, bits); a.addsub(1, 1, 1, ZR, S1, S2); }
    }
    if (fl) { a.cset(S2, NE); a.addsub(0, 1, 1, ZR, ZR, S2); if (live & FO) { a.mrs(T1); a.bfi(1, T1, S2, 28, 1); a.msr(T1); } }
    return;
  }
  int r = sg ? rs(o, bits, S0) : rz(o, bits, S0);
  uint32_t dv = sg ? 0x0C00 : 0x0800;
  if (bits == 32) {
    a.ubfx(1, S1, 0, 0, 32); a.bfi(1, S1, 2, 32, 32);
    a.r2(1, dv, S2, S1, r); a.madd(1, 1, S1, S2, r, S1);
    a.mov(0, 0, S2); a.mov(0, 2, S1);
  } else if (sf && sg) {  // dividend is always a sign extended rax (cqo) in compiled code
    if (r == 2) { a.mov(1, S0, 2); r = S0; }
    a.r2(1, dv, S2, 0, r); a.madd(1, 1, 2, S2, r, 0); a.mov(1, 0, S2);
  } else if (sf) {
    if (r == 2) { a.mov(1, S0, 2); r = S0; }
    if (r == 0) { a.mov(1, S0, 0); r = S0; }
    size_t slow = a.cbz(1, 1, 2);
    a.r2(1, dv, S2, 0, r); a.madd(1, 1, 2, S2, r, 0); a.mov(1, 0, S2);
    size_t done = a.b();
    a.here(slow);  // 128/64 restoring division
    a.movi(0, S1, 64);
    size_t top = a.pos();
    a.lsr(1, S2, 2, 63); a.extr(1, 2, 2, 0, 63); a.lsl(1, 0, 0, 1);
    size_t big = a.cbz(1, 1, S2);
    a.addsub(1, 1, 1, ZR, 2, r);
    size_t lt = a.bc(CC);
    a.here(big);
    a.addsub(1, 1, 0, 2, 2, r); a.addsubi(1, 0, 0, 0, 0, 1);
    a.here(lt);
    a.addsubi(0, 1, 0, S1, S1, 1);
    size_t bk = a.cbz(0, 1, S1);
    a.patch(bk, top);
    a.here(done);
  } else if (bits == 16) {
    a.ubfx(0, S1, 0, 0, 16); a.bfi(0, S1, 2, 16, 16);
    a.r2(0, dv, S2, S1, r); a.madd(0, 1, S1, S2, r, S1);
    a.bfi(1, 0, S2, 0, 16); a.bfi(1, 2, S1, 0, 16);
  } else {
    if (sg) a.sbfx(0, S1, 0, 0, 16); else a.ubfx(0, S1, 0, 0, 16);
    a.r2(0, dv, S2, S1, r); a.madd(0, 1, S1, S2, r, S1);
    a.bfi(1, 0, S2, 0, 8); a.bfi(1, 0, S1, 8, 8);
  }
}
void Emit::imul23() {
  auto& d = x->o[0];
  int bits = d.size, sf = bits == 64;
  bool three = x->i.operand_count_visible == 3, fl = live != 0;
  const auto& p = three ? x->o[1] : x->o[0];
  const auto& q = three ? x->o[2] : x->o[1];
  int out = dr(d, bits, S1);
  if (!fl) { int l = rv(p, bits, S0), r = rv(q, bits, S2); a.madd(sf, 0, out, l, r, ZR); wr(d, bits, out); return; }
  outKind = KInt;
  int l = rs(p, bits, S0), r = rs(q, bits, S2);
  if (sf) { a.x3(0x9B407C00u, S1, l, r); a.madd(1, 0, S4, l, r, ZR); a.mov(1, out, S4); a.addsub(1, 1, 1, ZR, S1, S4, 2, 63); }
  else { a.madd(1, 0, S1, l, r, ZR); a.sbfx(1, S2, S1, 0, bits); a.addsub(1, 1, 1, ZR, S1, S2); wr(d, bits, S1); }
  a.cset(S2, NE);
  a.addsub(0, 1, 1, ZR, ZR, S2);
  if (live & FO) { a.mrs(T1); a.bfi(1, T1, S2, 28, 1); a.msr(T1); }
}
// lock cmpxchg16b [m]: compare rdx:rax with the 16 bytes at m; equal: store rcx:rbx and ZF=1, else load them into rdx:rax and ZF=0.
// Only ZF changes, so the other flags are put back after the compare.
void Emit::cmpxchg16b() {
  auto& d = x->o[0];
  if (!rmwAddr(d)) { fail(); return; }
  const uint32_t DMB = 0xD5033BBFu;
  a.mrs(S2);
  a.w(DMB);
  size_t top = a.pos();
  a.w(0xC87F8000u | S1 << 10 | S3 << 5 | S0);              // ldaxp x19, x20, [x22]
  a.addsub(1, 1, 1, ZR, S0, 0);                            // cmp x19, rax
  a.w(0xFA400000u | 2u << 16 | 0u << 12 | S1 << 5 | 0);    // ccmp x20, rdx, #0, eq
  size_t ne = a.bc(NE);
  a.w(0xC8208000u | S4 << 16 | 1u << 10 | S3 << 5 | 3);    // stlxp w23, rbx, rcx, [x22]
  a.patch(a.cbz(0, 1, S4), top);
  size_t dn = a.b();
  a.here(ne);
  a.w(0xD5033F5Fu);                                        // clrex
  a.mov(1, 0, S0); a.mov(1, 2, S1);
  a.here(dn);
  a.w(DMB);
  a.mrs(T1); a.lsr(1, T1, T1, 30); a.bfi(1, S2, T1, 30, 1); a.msr(S2);
  outKind = KInt; self = true;
}
void Emit::atomic() {
  auto m = x->i.mnemonic;
  auto& d = x->o[0];
  const uint32_t DMB = 0xD5033BBFu;
  int bits = d.size, sz = lg(bits), sf = bits == 64;
  if (!rmwAddr(d)) { fail(); return; }
  int src = -1;
  if (x->i.operand_count_visible > 1) src = rv(x->o[1], bits, S2);
  a.w(DMB);
  // x86 allows locked operations on addresses that are not aligned (Mono patches code that way), exclusive loads on ARM do not:
  // such an address takes a copy of the operation with plain loads and stores (not atomic towards other threads, but it does not crash).
  size_t unaligned = 0;
  if (bits > 8) { a.movi(0, T1, bits / 8 - 1); a.logic(1, 0, T0, S3, T1); unaligned = a.cbz(1, 1, T0); }
  if (m == ZYDIS_MNEMONIC_CMPXCHG) {
    std::vector<size_t> toEnd;  // every way out meets at the end, behind the copy for unaligned addresses
    for (int pass = 0; pass < (unaligned ? 2 : 1); pass++) {
      bool plain = pass == 1;
      if (plain) a.here(unaligned);
      size_t top = a.pos();
      if (plain) a.lsu(sz, 0, 1, S0, S3, 0); else a.ldxr(sz, S0, S3);
      if (bits >= 32) a.addsub(sf, 1, 1, ZR, 0, S0);
      else { a.lsl(0, S1, 0, 32 - bits); a.addsub(0, 1, 1, ZR, S1, S0, 0, 32 - bits); }
      size_t ne = a.bc(NE);
      if (plain) a.lsu(sz, 0, 0, src, S3, 0);
      else { a.stxr(sz, S1, src, S3); a.patch(a.cbz(0, 1, S1), top); }
      if (!plain || true) toEnd.push_back(a.b());
      a.here(ne);
      if (!plain) a.w(0xD5033F5Fu);  // clrex
      if (bits >= 32) a.mov(sf, 0, S0); else a.bfi(1, 0, S0, 0, bits);
      if (!plain && unaligned) toEnd.push_back(a.b());
    }
    for (size_t p : toEnd) a.here(p);
    a.w(DMB);
    outKind = KInt;
    return;
  }
  auto compute = [&]() -> bool {
    switch (m) {
      I(XCHG): return true;
      I(XADD): I(ADD): a.addsub(sf, 0, 0, S1, S0, src); return true;
      I(SUB): a.addsub(sf, 1, 0, S1, S0, src); return true;
      I(AND): a.logic(sf, 0, S1, S0, src); return true;
      I(OR): a.logic(sf, 1, S1, S0, src); return true;
      I(XOR): a.logic(sf, 2, S1, S0, src); return true;
      I(INC): a.addsubi(sf, 0, 0, S1, S0, 1); return true;
      I(DEC): a.addsubi(sf, 1, 0, S1, S0, 1); return true;
      default: return false;
    }
  };
  int res = m == ZYDIS_MNEMONIC_XCHG ? src : S1;
  size_t top = a.pos();
  a.ldxr(sz, S0, S3);
  if (!compute()) { fail(); return; }
  a.stxr(sz, S4, res, S3);
  a.patch(a.cbz(0, 1, S4), top);
  if (unaligned) {
    size_t join = a.b();
    a.here(unaligned);
    a.lsu(sz, 0, 1, S0, S3, 0);
    compute();
    a.lsu(sz, 0, 0, res, S3, 0);
    a.here(join);
  }
  a.w(DMB);
  if (live && m != ZYDIS_MNEMONIC_XCHG) {
    outKind = KInt;
    if (m == ZYDIS_MNEMONIC_AND || m == ZYDIS_MNEMONIC_OR || m == ZYDIS_MNEMONIC_XOR) setNZ(S1, bits);
    else {
      if ((m == ZYDIS_MNEMONIC_INC || m == ZYDIS_MNEMONIC_DEC)) { if (pass & FC) { fail(); return; } self = true; a.movi(0, S2, 1); src = S2; }
      bool sub = m == ZYDIS_MNEMONIC_SUB || m == ZYDIS_MNEMONIC_DEC;
      if (bits >= 32) a.addsub(sf, sub, 1, ZR, S0, src);
      else { a.lsl(0, S4, S0, 32 - bits); a.addsub(0, sub, 1, ZR, S4, src, 0, 32 - bits); }
      if (!sub && (live & FC)) flipC();
    }
  }
  if (m == ZYDIS_MNEMONIC_XCHG || m == ZYDIS_MNEMONIC_XADD) wr(x->o[1], bits, S0);
}
// repe/repne cmps and scas (direction flag clear): compare, step, count down; stop on the flag the prefix asks for.
void Emit::strcmp_() {
  auto m = x->i.mnemonic;
  bool repe = (x->i.attributes & (ZYDIS_ATTRIB_HAS_REP | ZYDIS_ATTRIB_HAS_REPE)) != 0, repne = (x->i.attributes & ZYDIS_ATTRIB_HAS_REPNE) != 0;
  bool rep = repe || repne, scas = false;
  int sz = 0;
  switch (m) {
    I(CMPSB): sz = 0; break; I(CMPSW): sz = 1; break; I(CMPSD): sz = 2; break; I(CMPSQ): sz = 3; break;
    I(SCASB): scas = true; sz = 0; break; I(SCASW): scas = true; sz = 1; break; I(SCASD): scas = true; sz = 2; break; I(SCASQ): scas = true; sz = 3; break;
    default: fail(); return;
  }
  if (live & FP) { fail(); return; }  // no parity flag
  size_t z = 0;
  if (rep) z = a.cbz(1, 0, 1);  // rcx == 0: nothing happens, the flags stay
  size_t top = a.pos();
  a.lsi(sz, 0, 1, T0, 7, 1 << sz, 1);                 // t0 = [rdi]; rdi += size
  int l = 0;                                          // left operand: al/ax/eax/rax for scas, [rsi] for cmps
  if (!scas) { a.lsi(sz, 0, 1, T1, 6, 1 << sz, 1); l = T1; }
  if (sz == 3) a.addsub(1, 1, 1, 31, l, T0);
  else if (sz == 2) a.addsub(0, 1, 1, 31, l, T0);
  else { int sh = sz == 0 ? 24 : 16; a.logic(0, 1, S0, 31, l, 0, sh); a.logic(0, 1, S1, 31, T0, 0, sh); a.addsub(0, 1, 1, 31, S0, S1); }  // flags of the narrow compare
  if (rep) { a.addsubi(1, 1, 0, 1, 1, 1); size_t s = a.bc(repne ? EQ : NE); a.patch(a.cbz(1, 1, 1), top); a.here(s); a.here(z); }
  outKind = KInt;
}

void Emit::strop() {  // direction flag is assumed clear (Windows ABI)
  auto m = x->i.mnemonic;
  bool rep = (x->i.attributes & (ZYDIS_ATTRIB_HAS_REP | ZYDIS_ATTRIB_HAS_REPE | ZYDIS_ATTRIB_HAS_REPNE)) != 0, mv = false;
  int sz = 0;
  switch (m) {
    I(MOVSB): mv = true; sz = 0; break; I(MOVSW): mv = true; sz = 1; break; I(MOVSD): mv = true; sz = 2; break; I(MOVSQ): mv = true; sz = 3; break;
    I(STOSB): sz = 0; break; I(STOSW): sz = 1; break; I(STOSD): sz = 2; break; I(STOSQ): sz = 3; break;
    default: fail(); return;
  }
  size_t z = 0, top = 0;
  if (rep && !mv) {  // 16 byte blocks first
    a.v3(0x4E000C00u | (1u << sz) << 16, 16, 0);
    a.lsr(1, S0, 1, 4 - sz);
    size_t nb = a.cbz(1, 0, S0), t = a.pos();
    a.lsi(4, 1, 0, 16, 7, 16, 1);
    a.addsubi(1, 1, 0, S0, S0, 1);
    a.patch(a.cbz(1, 1, S0), t);
    a.here(nb);
    a.logici(1, 0, 1, 1, (16u >> sz) - 1);
  }
  if (rep) { z = a.cbz(1, 0, 1); top = a.pos(); }
  if (mv) { a.lsi(sz, 0, 1, S0, 6, 1 << sz, 1); a.lsi(sz, 0, 0, S0, 7, 1 << sz, 1); }
  else a.lsi(sz, 0, 0, 0, 7, 1 << sz, 1);
  if (rep) { a.addsubi(1, 1, 0, 1, 1, 1); a.patch(a.cbz(1, 1, 1), top); a.here(z); }
}

bool Emit::go() {
  auto& o = x->o;
  auto M = x->i.mnemonic;
  int b = o[0].size, sf = b == 64;
  if (x->i.attributes & ZYDIS_ATTRIB_HAS_LOCK) { if (M == ZYDIS_MNEMONIC_CMPXCHG16B) cmpxchg16b(); else atomic(); return ok; }
  switch (M) {
    I(FNSTCW): if (!ismem(o[0])) { fail(); break; } a.movi(0, S1, 0x37F); str(1, S1, o[0]); break;  // x87 control word: always the default, rounding modes are not followed
    I(FLDCW): I(FNCLEX): I(FNINIT): break;
    I(NOP): I(ENDBR64): I(PREFETCHT0): I(PREFETCHT1): I(PREFETCHT2): I(PREFETCHNTA): I(PREFETCHW): I(CLD): I(PAUSE): I(FWAIT): break;
    I(MFENCE): I(LFENCE): I(SFENCE): a.w(0xD5033BBF); break;
    I(MOVNTI): str(lg(b), gpr(o[1].reg.value).id, o[0]); break;  // non-temporal hint only: a plain store
    I(MOV): {
      if (isreg(o[0]) && ZydisRegisterGetClass(o[0].reg.value) == ZYDIS_REGCLASS_SEGMENT) { fail(); break; }
      if (isimm(o[1])) {
        if (isreg(o[0]) && b >= 32) a.movi(sf, gpr(o[0].reg.value).id, immv(o[1], b));
        else if (ismem(o[0]) && immv(o[1], b) == 0) str(lg(b), ZR, o[0]);
        else { a.movi(sf, S1, immv(o[1], b)); wr(o[0], b, S1); }
        break;
      }
      if (ismem(o[1]) && isreg(o[0]) && b >= 32) { ld(lg(b), gpr(o[0].reg.value).id, o[1]); break; }
      int r = rv(o[1], b, S1);
      if (b == 32 && isreg(o[0])) a.mov(0, gpr(o[0].reg.value).id, r); else wr(o[0], b, r);
      break;
    }
    I(LEA): {
      int g = gpr(o[0].reg.value).id;
      auto& m = o[1].mem;
      if (b == 64 && m.base != ZYDIS_REGISTER_RIP && m.base != ZYDIS_REGISTER_NONE && m.index == ZYDIS_REGISTER_NONE && x->i.address_width == 64) { addc(g, gpr(m.base).id, m.disp.value); break; }
      if (b == 64 && m.base == ZYDIS_REGISTER_RIP) {
        uint64_t t = ripTarget(o[1]);
        if (t < (1 << 24)) { a.addsubi(1, 0, 0, g, IB, uint32_t(t >> 12), 1); if (t & 4095) a.addsubi(1, 0, 0, g, g, uint32_t(t & 4095)); break; }
      }
      EA e = ea(o[1], 0, true);
      if (b >= 32) a.mov(sf, g, e.base); else a.bfi(1, g, e.base, 0, b);
      break;
    }
    I(MOVZX): {
      int sb = o[1].size, g = gpr(o[0].reg.value).id;
      if (b < 32) { int r = rz(o[1], sb, S0); a.bfi(1, g, r, 0, b); break; }
      if (ismem(o[1])) ld(lg(sb), g, o[1]);
      else { Rg r = gpr(o[1].reg.value); a.ubfx(0, g, r.id, r.hi ? 8 : 0, sb); }
      break;
    }
    I(MOVSX): I(MOVSXD): {
      int sb = o[1].size, g = gpr(o[0].reg.value).id, t = b >= 32 ? g : S1;
      if (sb == b) { int r = rv(o[1], sb, S0); if (b == 32) a.mov(0, g, r); else wr(o[0], b, r); break; }
      if (ismem(o[1])) ld(lg(sb), t, o[1], sf ? 2 : 3);
      else { Rg r = gpr(o[1].reg.value); a.sbfx(sf, t, r.id, r.hi ? 8 : 0, sb); }
      if (b < 32) a.bfi(1, g, t, 0, b);
      break;
    }
    I(ADD): arith(0); break; I(SUB): arith(1); break; I(CMP): arith(2); break;
    I(AND): logical(0); break; I(OR): logical(1); break; I(XOR): logical(2); break; I(TEST): logical(3); break;
    I(ADC): adcsbb(0); break; I(SBB): adcsbb(1); break; I(INC): incdec(0); break; I(DEC): incdec(1); break;
    I(NEG): {
      bool fl = live != 0;
      int l = rmwLoad(o[0], b, S0), out = dr(o[0], b, S1);
      if (fl) outKind = KInt;
      if (b >= 32) a.addsub(sf, 1, fl, out, ZR, l);
      else if (fl) { a.addsub(0, 1, 1, S1, ZR, l, 0, 32 - b); a.lsr(0, S1, S1, 32 - b); }
      else a.addsub(0, 1, 0, S1, ZR, l);
      rmwStore(o[0], b, out);
      break;
    }
    I(NOT): { int l = rmwLoad(o[0], b, S0), out = dr(o[0], b, S1); a.logic(sf, 1, out, ZR, l, 0, 0, 1); rmwStore(o[0], b, out); break; }
    I(SHL): shift(0); break; I(SHR): shift(1); break; I(SAR): shift(2); break; I(ROL): shift(3); break; I(ROR): shift(4); break;
    I(RCR): I(RCL): {
      if (b < 32 || isreg(o[1]) || o[1].imm.value.u != 1 || (live & ~FC) || pass) { fail(); break; }
      csetx(S4, 2);
      int l = rmwLoad(o[0], b, S0);
      a.mov(1, S0, l);
      if (M == ZYDIS_MNEMONIC_RCR) { a.lsr(sf, S1, S0, 1); a.bfi(sf, S1, S4, b - 1, 1); a.ubfx(1, S4, S0, 0, 1); }
      else { a.lsl(sf, S1, S0, 1); a.logic(sf, 1, S1, S1, S4); a.ubfx(1, S4, S0, b - 1, 1); }
      if (live & FC) { a.addsub(0, 1, 1, ZR, ZR, S4); outKind = KInt; }
      rmwStore(o[0], b, S1);
      break;
    }
    I(SHLD): I(SHRD): {
      if (live || b < 32 || isreg(o[2])) { fail(); break; }
      int n = (int)o[2].imm.value.u & (b - 1);
      if (!n) break;
      int l = rmwLoad(o[0], b, S0), r = rv(o[1], b, S2);
      if (M == ZYDIS_MNEMONIC_SHLD) a.extr(sf, S1, l, r, b - n); else a.extr(sf, S1, r, l, n);
      rmwStore(o[0], b, S1);
      break;
    }
    I(BT): bitop(0); break; I(BTS): bitop(1); break; I(BTR): bitop(2); break; I(BTC): bitop(3); break;
    I(BSR): I(BSF): {
      int g = gpr(o[0].reg.value).id;
      if (b < 32) { fail(); break; }
      int s = rv(o[1], b, S0);
      uint32_t w = uint32_t(sf) << 31;
      if (M == ZYDIS_MNEMONIC_BSF) { a.x3(w | 0x5AC00000u, S1, s); a.x3(w | 0x5AC01000u, S1, S1); }
      else { a.x3(w | 0x5AC01000u, S1, s); a.movi(0, S2, b - 1); a.addsub(sf, 1, 0, S1, S2, S1); }
      a.logic(sf, 1, T1, ZR, s); a.addsubi(sf, 1, 1, ZR, T1, 0);
      a.csel(1, g, S1, g, NE);
      if (live) outKind = KInt;
      break;
    }
    I(LZCNT): I(TZCNT): {
      int g = gpr(o[0].reg.value).id;
      if (b < 32) { fail(); break; }
      int s = rv(o[1], b, S0);
      uint32_t w = uint32_t(sf) << 31;
      if (M == ZYDIS_MNEMONIC_TZCNT) { a.x3(w | 0x5AC00000u, S0, s); s = S0; }
      a.x3(w | 0x5AC01000u, g, s);
      if (live) { setNZ(g, b); if (live & FC) { a.ubfx(1, S2, g, sf ? 6 : 5, 1); patchCO(S2, -1); } }
      break;
    }
    I(BSWAP): { int g = gpr(o[0].reg.value).id; a.x3(sf ? 0xDAC00C00u : 0x5AC00800u, g, g); break; }
    I(CDQ): a.asr(0, 2, 0, 31); break; I(CQO): a.asr(1, 2, 0, 63); break;
    I(CWDE): a.sbfx(0, 0, 0, 0, 16); break; I(CDQE): a.sbfx(1, 0, 0, 0, 32); break;
    I(CBW): a.sbfx(0, S0, 0, 0, 8); a.bfi(1, 0, S0, 0, 16); break; I(CWD): a.sbfx(0, S0, 0, 15, 1); a.bfi(1, 2, S0, 0, 16); break;
    I(MUL): I(DIV): I(IDIV): muldiv(); break;
    I(IMUL): if (x->i.operand_count_visible == 1) muldiv(); else imul23(); break;
    I(PUSH): {
      int r;
      if (isimm(o[0])) { a.movi(1, S0, (uint64_t)o[0].imm.value.s); r = S0; } else r = rv(o[0], 64, S0);
      if (r == RSP) { a.mov(1, S0, RSP); r = S0; }
      a.lsi(3, 0, 0, r, RSP, -8, 3);
      break;
    }
    I(POP):
      if (isreg(o[0])) { int g = gpr(o[0].reg.value).id; if (g == RSP) a.lsu(3, 0, 1, RSP, RSP, 0); else a.lsi(3, 0, 1, g, RSP, 8, 1); }
      else { a.lsi(3, 0, 1, S0, RSP, 8, 1); str(3, S0, o[0]); }
      break;
    I(LEAVE): a.mov(1, RSP, 5); a.lsi(3, 0, 1, 5, RSP, 8, 1); break;
    I(XCHG):
      if (ismem(o[0])) atomic();
      else {
        int p = rv(o[0], b, S0), q = rv(o[1], b, S2);
        a.mov(1, S1, p);
        if (b == 32) { a.mov(0, gpr(o[0].reg.value).id, q); a.mov(0, gpr(o[1].reg.value).id, S1); }
        else { wr(o[0], b, q); wr(o[1], b, S1); }
      }
      break;
    I(XADD): { if (live) { fail(); break; } int l = rmwLoad(o[0], b, S0), r = rv(o[1], b, S2); a.addsub(sf, 0, 0, S1, l, r); a.mov(1, S0, l); wr(o[1], b, S0); rmwStore(o[0], b, S1); break; }
    I(CMPXCHG): atomic(); break;
    I(CMPXCHG16B): cmpxchg16b(); break;
    I(STOSB): I(STOSW): I(STOSD): I(STOSQ): I(MOVSB): I(MOVSW): I(MOVSQ): strop(); break;
    I(CMPSB): I(CMPSW): I(CMPSQ): I(SCASB): I(SCASW): I(SCASD): I(SCASQ): strcmp_(); break;
    I(CMPSD): if (isv(o[0]) || isv(o[1])) vecinsn(); else strcmp_(); break;
    I(MOVSD): if (isv(o[0]) || isv(o[1])) vecinsn(); else strop(); break;
    I(CPUID): {  // reports baseline SSE2 only so that feature-checked paths stay simple
      a.mov(0, S0, 0);
      for (int r = 0; r < 4; r++) a.movi(0, r, 0);
      size_t n0 = a.cbz(0, 1, S0);
      a.movi(0, 0, 7); a.movi(0, 3, 0x756e6547); a.movi(0, 2, 0x49656e69); a.movi(0, 1, 0x6c65746e);
      a.here(n0);
      a.addsubi(0, 1, 0, S0, S0, 1);
      size_t n1 = a.cbz(0, 1, S0);
      a.movi(0, 0, 0x000306a9); a.movi(0, 2, 0x07808111);
      a.here(n1);
      break;
    }
    I(XGETBV): a.movi(0, 0, 3); a.movi(0, 2, 0); break;
    default: {
      int cc = ccOf(M);
      if (cc >= 0 && x->i.meta.category == ZYDIS_CATEGORY_SETCC) { csetx(S1, cc); wr(o[0], 8, S1); break; }
      if (cc >= 0 && x->i.meta.category == ZYDIS_CATEGORY_CMOV) {
        int g = gpr(o[0].reg.value).id, s = rv(o[1], b, S0), c = cond(cc), out = b < 32 ? S1 : g;
        if (!ok) break;
        if (c >= 0) a.csel(sf, out, s, g, c);
        else if (c == -2) { a.csel(sf, S1, s, g, EQ); a.csel(sf, out, s, S1, VS); }
        else { a.csel(sf, S1, s, g, NE); a.csel(sf, out, g, S1, VS); }
        if (b < 32) a.bfi(1, g, S1, 0, b);
        break;
      }
      if (x->i.meta.isa_ext == ZYDIS_ISA_EXT_X87) x87();
      else vecinsn();
    }
  }
  return ok;
}

bool emitOne(Asm& A, const Insn& x, uint32_t rva, uint32_t liveOut, int kindIn, int& kindOut) {
  uint32_t rd, w, k;
  flagsOf(x, rd, w, k);
  Emit e;
  e.rva = rva; e.x = &x; e.kind = kindIn;
  e.live = liveOut & w;
  e.pass = liveOut & ~w;
  if (!e.go()) return false;
  if ((e.live & FP) && e.outKind != KFp) return false;
  bool wrap = e.a.clob && e.pass && !e.self;
  if (wrap && e.live) return false;
  if (wrap) A.mrs(SF);
  A.c.insert(A.c.end(), e.a.c.begin(), e.a.c.end());
  if (wrap) A.msr(SF);
  kindOut = e.outKind != KNone ? e.outKind : kindIn;
  return true;
}
