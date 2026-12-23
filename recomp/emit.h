// Per-instruction x86-64 -> ARM64 lowering.
// Guest GPRs live in x0-x15, XMMs in v0-v15. x16/x17/x19-x24 scratch, x25 image base,
// x26 code base, x27 target table, x28 Ctx. Flags live in NZCV with C = !CF (KInt),
// or exactly as FCMP leaves them (KFp) after (u)comis*.
#pragma once
#include "a64.h"
#include <Zydis/Zydis.h>
enum { FC = 1, FZ = 2, FS = 4, FO = 8, FP = 16, FALL = 31 };
enum Kind { KNone = -1, KInt = 0, KFp = 1, KBad = 2 };
enum { T0 = 16, T1 = 17, S0 = 19, S1 = 20, S2 = 21, S3 = 22, S4 = 23, SF = 24, IB = 25, CB = 26, TB = 27, CX = 28, LR = 30, ZR = 31, RSP = 4 };
struct Insn { ZydisDecodedInstruction i; ZydisDecodedOperand o[ZYDIS_MAX_OPERAND_COUNT]; };
typedef ZydisDecodedOperand Op;
bool decode(const uint8_t* p, size_t n, Insn& x);
// Two halves of decode() for the passes that mostly need no operands (decoding those is about a quarter of a translation).
// Without decodeOperands() x.o holds whatever was there before.
bool decodeInsn(const uint8_t* p, size_t n, Insn& x, ZydisDecoderContext& ctx);
bool decodeOperands(Insn& x, const ZydisDecoderContext& ctx);
void flagsOf(const Insn& x, uint32_t& rd, uint32_t& wr, uint32_t& kill);

struct Emit {
  Asm a;
  uint32_t rva = 0;
  const Insn* x = nullptr;
  uint32_t live = 0;   // flags this instruction writes that are needed later
  uint32_t pass = 0;   // flags it does not write that are needed later
  int kind = KInt, outKind = KNone;
  bool ok = true;
  bool self = false;   // handler kept the untouched flags itself
  void fail() { ok = false; }

  struct Rg { int id; bool hi; };
  static Rg gpr(ZydisRegister r) {
    int id = ZydisRegisterGetId(r);
    if (ZydisRegisterGetClass(r) == ZYDIS_REGCLASS_GPR8) {
      if (r >= ZYDIS_REGISTER_AH && r <= ZYDIS_REGISTER_BH) return {r - ZYDIS_REGISTER_AH, true};
      if (r <= ZYDIS_REGISTER_BL) return {r - ZYDIS_REGISTER_AL, false};
      return {r - ZYDIS_REGISTER_SPL + 4, false};
    }
    return {id, false};
  }
  static bool isv(const Op& o) { return o.type == ZYDIS_OPERAND_TYPE_REGISTER && ZydisRegisterGetClass(o.reg.value) == ZYDIS_REGCLASS_XMM; }
  static bool ismem(const Op& o) { return o.type == ZYDIS_OPERAND_TYPE_MEMORY; }
  static bool isreg(const Op& o) { return o.type == ZYDIS_OPERAND_TYPE_REGISTER; }
  static bool isimm(const Op& o) { return o.type == ZYDIS_OPERAND_TYPE_IMMEDIATE; }
  static int vec(const Op& o) { return ZydisRegisterGetId(o.reg.value); }
  static int lg(int bits) { return bits == 8 ? 0 : bits == 16 ? 1 : bits == 32 ? 2 : bits == 64 ? 3 : 4; }
  static bool sameReg(const Op& p, const Op& q) { return isreg(p) && isreg(q) && p.reg.value == q.reg.value; }

  // addresses
  struct EA { int base; int64_t off; int idx; int sh; };
  void addc(int d, int n, int64_t v);
  uint64_t ripTarget(const Op& o) { return (uint64_t)(int64_t)(rva + x->i.length + o.mem.disp.value); }
  EA ea(const Op& o, int sz, bool plain = false);
  EA norm(int b, int64_t d, int sz, bool plain);
  void ls(int sz, int fp, int opc, int t, const EA& e);
  void ld(int sz, int t, const Op& o, int opc = 1) { ls(sz, 0, opc, t, ea(o, sz)); }
  void str(int sz, int t, const Op& o) { ls(sz, 0, 0, t, ea(o, sz)); }

  // integer operands
  uint64_t immv(const Op& o, int bits) { uint64_t v = o.imm.value.u; return bits == 64 ? v : v & ((1ull << bits) - 1); }
  int rv(const Op& o, int bits, int tmp);  // upper bits undefined for 8/16-bit registers
  int rz(const Op& o, int bits, int tmp);  // zero extended
  int rs(const Op& o, int bits, int tmp);  // sign extended to 64
  int dr(const Op& o, int bits, int tmp) { return isreg(o) && bits >= 32 ? gpr(o.reg.value).id : tmp; }
  void wr(const Op& o, int bits, int r);
  bool rmwAddr(const Op& o);
  int rmwLoad(const Op& o, int bits, int tmp);
  void rmwStore(const Op& o, int bits, int r) { if (ismem(o)) a.lsu(lg(bits), 0, 0, r, S3, 0); else wr(o, bits, r); }

  // flags
  void setNZ(int r, int bits);
  void flipC();
  void patchCO(int cf, int of);
  static int ccOf(ZydisMnemonic m);
  static int map(int kind, int cc);  // ARM cond, -1 unsupported, -2 "equal or unordered", -3 its inverse
  int cond(int cc) { int c = map(kind, cc); if (c == -1) fail(); return c; }
  void csetx(int d, int cc);

  // integer instructions
  void arith(int op);
  void logical(int op);
  void adcsbb(int sub);
  void incdec(int sub);
  void shift(int op);
  void bitop(int op);
  void muldiv();
  void imul23();
  void atomic();
  void cmpxchg16b();
  void strop();
  void strcmp_();
  void x87();

  // vector
  int vs(const Op& o, int sz, int tmp) { if (isv(o)) return vec(o); ls(sz, 1, 1, tmp, ea(o, sz)); return tmp; }
  void vstore(const Op& o, int sz, int r) { ls(sz, 1, 0, r, ea(o, sz)); }
  void fscalar(uint32_t op, int dbl);
  void fminmax(int dbl, int mx);
  void vop(uint32_t op) { int d = vec(x->o[0]), s = vs(x->o[1], 4, 17); a.v3(op, d, d, s); }
  void vopr(uint32_t op) { int d = vec(x->o[0]), s = vs(x->o[1], 4, 17); a.v3(op, d, s, d); }
  void pminmax(int dbl, int mx);
  void fcmpx(int dbl, bool scalar);
  void cvtfi(int dbl, bool trunc);
  void shufps();
  void pshuf(int d, int s, int k);
  void psh(int esz, int op);
  void vecinsn();
  bool go();
};
// Emits one non-control instruction, saving flags around it when it clobbers flags that must survive.
bool emitOne(Asm& A, const Insn& x, uint32_t rva, uint32_t liveOut, int kindIn, int& kindOut);
