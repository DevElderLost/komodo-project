#include "emit.h"
#define I(n) case ZYDIS_MNEMONIC_##n
void Emit::fscalar(uint32_t op, int dbl) {
  int d = vec(x->o[0]), s = vs(x->o[1], dbl ? 3 : 2, 17);
  a.v3(op | dbl << 22, 16, d, s);
  a.ins(dbl ? 3 : 2, d, 0, 16, 0);
}
void Emit::fminmax(int dbl, int mx) {  // x86 returns the second operand for NaN and equal
  int d = vec(x->o[0]), s = vs(x->o[1], dbl ? 3 : 2, 17);
  a.fcmp(dbl, d, s);
  a.fcsel(dbl, 16, d, s, mx ? GT : MI);
  a.ins(dbl ? 3 : 2, d, 0, 16, 0);
}
void Emit::pminmax(int dbl, int mx) {
  int d = vec(x->o[0]), s = vs(x->o[1], 4, 17);
  a.v3(0x6EA0E400u | dbl << 22, 16, mx ? d : s, mx ? s : d);
  a.v3(0x6E601C00u, 16, d, s);
  a.vmov(d, 16);
}
void Emit::fcmpx(int dbl, bool scalar) {
  int d = vec(x->o[0]), p = int(x->o[2].imm.value.u & 7), s = vs(x->o[1], scalar ? (dbl ? 3 : 2) : 4, 17);
  uint32_t q = dbl << 22;
  switch (p & 3) {
    case 0: a.v3(0x4E20E400u | q, 16, d, s); break;
    case 1: a.v3(0x6EA0E400u | q, 16, s, d); break;
    case 2: a.v3(0x6E20E400u | q, 16, s, d); break;
    case 3: a.v3(0x4E20E400u | q, 16, d, d); a.v3(0x4E20E400u | q, 18, s, s); a.v3(0x4E201C00u, 16, 16, 18); break;
  }
  if ((p & 3) == 3 ? p == 3 : p >= 4) a.v3(0x6E205800u, 16, 16);
  if (scalar) a.ins(dbl ? 3 : 2, d, 0, 16, 0); else a.vmov(d, 16);
}
void Emit::cvtfi(int dbl, bool trunc) {  // out of range and NaN give the x86 "integer indefinite" value
  auto& d = x->o[0];
  int sf = d.size == 64, s = vs(x->o[1], dbl ? 3 : 2, 17), g = gpr(d.reg.value).id;
  a.v3((trunc ? 0x9E380000u : 0x9E200000u) | dbl << 22, S0, s);
  a.movi(1, S1, sf ? 1ull << 63 : 0x80000000ull);
  a.clob = true;
  if (!sf) { a.w(0xEB20C000u | Asm::R(S0, S0, ZR)); a.csel(0, S0, S0, S1, EQ); }  // cmp x, w sxtw
  else { a.movi(1, S2, 0x7fffffffffffffffull); a.addsub(1, 1, 1, ZR, S0, S2); a.csel(1, S0, S0, S1, NE); }
  a.fcmp(dbl, s, s);
  a.csel(sf, g, S0, S1, VC);
}
void Emit::pshuf(int d, int s, int k) {
  if (k == 0xE4) { a.vmov(d, s); return; }
  if (k == 0x4E) { a.v3(0x6E000000u | 8u << 11, d, s, s); return; }
  int f = k & 3;
  a.dupe(2, 16, s, f);
  for (int i = 1; i < 4; i++) { int e = k >> (2 * i) & 3; if (e != f) a.ins(2, 16, i, s, e); }
  a.vmov(d, 16);
}
void Emit::shufps() {
  int d = vec(x->o[0]), s = vs(x->o[1], 4, 17), k = int(x->o[2].imm.value.u);
  if (s == d) { pshuf(d, d, k); return; }
  int q[4] = {k & 3, k >> 2 & 3, k >> 4 & 3, k >> 6 & 3};
  a.dupe(2, 16, d, q[0]);
  if (q[1] != q[0]) a.ins(2, 16, 1, d, q[1]);
  a.ins(2, 16, 2, s, q[2]);
  a.ins(2, 16, 3, s, q[3]);
  a.vmov(d, 16);
}
void Emit::psh(int esz, int op) {  // op 0 left, 1 logical right, 2 arithmetic right
  int d = vec(x->o[0]), b = 8 << esz;
  if (isimm(x->o[1])) {
    uint32_t n = (uint32_t)x->o[1].imm.value.u & 0xff;
    if (n >= (uint32_t)b) { if (op == 2) n = b - 1; else { a.vzero(d); return; } }
    if (!n) return;
    uint32_t im = op == 0 ? b + n : 2 * b - n;
    a.v3((op == 0 ? 0x4F005400u : op == 1 ? 0x6F000400u : 0x4F000400u) | im << 16, d, d);
    return;
  }
  int s = vs(x->o[1], 4, 17);
  a.umov(3, S0, s, 0);
  a.movi(1, S1, b);
  a.addsub(1, 1, 1, ZR, S0, S1);
  a.csel(1, S0, S0, S1, CC);
  if (op) a.addsub(1, 1, 0, S0, ZR, S0);
  a.v3(0x4E000C00u | (1u << esz) << 16, 16, S0);
  a.v3((op == 2 ? 0x4E204400u : 0x6E204400u) | esz << 22, d, d, 16);
}

void Emit::vecinsn() {
  auto& o = x->o;
  auto M = x->i.mnemonic;
  switch (M) {
    I(MOVSS): I(MOVSD): {
      int z = M == ZYDIS_MNEMONIC_MOVSS ? 2 : 3;
      if (!isv(o[0])) vstore(o[0], z, vec(o[1]));
      else if (isv(o[1])) a.ins(z, vec(o[0]), 0, vec(o[1]), 0);
      else ls(z, 1, 1, vec(o[0]), ea(o[1], z));
      break;
    }
    I(MOVAPS): I(MOVUPS): I(MOVAPD): I(MOVUPD): I(MOVDQA): I(MOVDQU): I(LDDQU): I(MOVNTPS): I(MOVNTDQ): I(MOVNTPD):
      if (!isv(o[0])) vstore(o[0], 4, vec(o[1]));
      else if (isv(o[1])) a.vmov(vec(o[0]), vec(o[1]));
      else ls(4, 1, 1, vec(o[0]), ea(o[1], 4));
      break;
    I(MOVD): I(MOVQ): {
      int z = M == ZYDIS_MNEMONIC_MOVD ? 2 : 3;
      if (isv(o[0])) {
        if (isv(o[1])) a.v3(0x1E604000u, vec(o[0]), vec(o[1]));
        else if (ismem(o[1])) ls(z, 1, 1, vec(o[0]), ea(o[1], z));
        else a.v3(z == 2 ? 0x1E270000u : 0x9E670000u, vec(o[0]), gpr(o[1].reg.value).id);
      } else if (ismem(o[0])) vstore(o[0], z, vec(o[1]));
      else a.v3(z == 2 ? 0x1E260000u : 0x9E660000u, gpr(o[0].reg.value).id, vec(o[1]));
      break;
    }
    I(MOVLPS): I(MOVLPD): if (isv(o[0])) { ls(3, 1, 1, 17, ea(o[1], 3)); a.ins(3, vec(o[0]), 0, 17, 0); } else vstore(o[0], 3, vec(o[1])); break;
    I(MOVHPS): I(MOVHPD): if (isv(o[0])) { ls(3, 1, 1, 17, ea(o[1], 3)); a.ins(3, vec(o[0]), 1, 17, 0); } else { a.dupe(3, 16, vec(o[1]), 1); vstore(o[0], 3, 16); } break;
    I(MOVHLPS): a.ins(3, vec(o[0]), 0, vec(o[1]), 1); break;
    I(MOVLHPS): a.ins(3, vec(o[0]), 1, vec(o[1]), 0); break;
    I(MOVDDUP): { int s = vs(o[1], 3, 17); a.dupe(3, vec(o[0]), s, 0); break; }
    I(ADDSS): fscalar(0x1E202800u, 0); break; I(ADDSD): fscalar(0x1E202800u, 1); break;
    I(SUBSS): fscalar(0x1E203800u, 0); break; I(SUBSD): fscalar(0x1E203800u, 1); break;
    I(MULSS): fscalar(0x1E200800u, 0); break; I(MULSD): fscalar(0x1E200800u, 1); break;
    I(DIVSS): fscalar(0x1E201800u, 0); break; I(DIVSD): fscalar(0x1E201800u, 1); break;
    I(SQRTSS): I(SQRTSD): { int db = M == ZYDIS_MNEMONIC_SQRTSD, s = vs(o[1], db ? 3 : 2, 17); a.v3(0x1E21C000u | db << 22, 16, s); a.ins(db ? 3 : 2, vec(o[0]), 0, 16, 0); break; }
    I(MINSS): fminmax(0, 0); break; I(MAXSS): fminmax(0, 1); break; I(MINSD): fminmax(1, 0); break; I(MAXSD): fminmax(1, 1); break;
    I(MINPS): pminmax(0, 0); break; I(MAXPS): pminmax(0, 1); break; I(MINPD): pminmax(1, 0); break; I(MAXPD): pminmax(1, 1); break;
    I(COMISS): I(UCOMISS): I(COMISD): I(UCOMISD): {
      int db = M == ZYDIS_MNEMONIC_COMISD || M == ZYDIS_MNEMONIC_UCOMISD, s = vs(o[1], db ? 3 : 2, 17);
      if (live) { a.fcmp(db, vec(o[0]), s); outKind = KFp; }
      break;
    }
    I(ADDPS): vop(0x4E20D400u); break; I(ADDPD): vop(0x4E60D400u); break; I(SUBPS): vop(0x4EA0D400u); break; I(SUBPD): vop(0x4EE0D400u); break;
    I(MULPS): vop(0x6E20DC00u); break; I(MULPD): vop(0x6E60DC00u); break; I(DIVPS): vop(0x6E20FC00u); break; I(DIVPD): vop(0x6E60FC00u); break;
    I(SQRTPS): I(SQRTPD): { int s = vs(o[1], 4, 17); a.v3(M == ZYDIS_MNEMONIC_SQRTPS ? 0x6EA1F800u : 0x6EE1F800u, vec(o[0]), s); break; }
    I(XORPS): I(XORPD): I(PXOR): if (sameReg(o[0], o[1])) a.vzero(vec(o[0])); else vop(0x6E201C00u); break;
    I(ANDPS): I(ANDPD): I(PAND): vop(0x4E201C00u); break;
    I(ORPS): I(ORPD): I(POR): vop(0x4EA01C00u); break;
    I(ANDNPS): I(ANDNPD): I(PANDN): vopr(0x4E601C00u); break;
    I(PADDB): vop(0x4E208400u); break; I(PADDW): vop(0x4E608400u); break; I(PADDD): vop(0x4EA08400u); break; I(PADDQ): vop(0x4EE08400u); break;
    I(PSUBB): vop(0x6E208400u); break; I(PSUBW): vop(0x6E608400u); break; I(PSUBD): vop(0x6EA08400u); break; I(PSUBQ): vop(0x6EE08400u); break;
    I(PADDUSB): vop(0x6E200C00u); break; I(PADDUSW): vop(0x6E600C00u); break; I(PADDSB): vop(0x4E200C00u); break; I(PADDSW): vop(0x4E600C00u); break;
    I(PSUBUSB): vop(0x6E202C00u); break; I(PSUBUSW): vop(0x6E602C00u); break; I(PSUBSB): vop(0x4E202C00u); break; I(PSUBSW): vop(0x4E602C00u); break;
    I(PMULLW): vop(0x4E609C00u); break; I(PMULLD): vop(0x4EA09C00u); break; I(PAVGB): vop(0x6E201400u); break; I(PAVGW): vop(0x6E601400u); break;
    I(PMINSD): vop(0x4EA06C00u); break; I(PMAXSD): vop(0x4EA06400u); break; I(PMINUD): vop(0x6EA06C00u); break; I(PMAXUD): vop(0x6EA06400u); break;
    I(PMINSW): vop(0x4E606C00u); break; I(PMAXSW): vop(0x4E606400u); break; I(PMINUW): vop(0x6E606C00u); break; I(PMAXUW): vop(0x6E606400u); break;
    I(PMINUB): vop(0x6E206C00u); break; I(PMAXUB): vop(0x6E206400u); break;
    I(PCMPEQB): vop(0x6E208C00u); break; I(PCMPEQW): vop(0x6E608C00u); break; I(PCMPEQD): vop(0x6EA08C00u); break;
    I(PCMPGTB): vop(0x4E203400u); break; I(PCMPGTW): vop(0x4E603400u); break; I(PCMPGTD): vop(0x4EA03400u); break;
    I(PUNPCKLBW): vop(0x4E003800u); break; I(PUNPCKLWD): vop(0x4E403800u); break;
    I(PUNPCKLDQ): I(UNPCKLPS): vop(0x4E803800u); break; I(PUNPCKLQDQ): I(UNPCKLPD): vop(0x4EC03800u); break;
    I(PUNPCKHBW): vop(0x4E007800u); break; I(PUNPCKHWD): vop(0x4E407800u); break;
    I(PUNPCKHDQ): I(UNPCKHPS): vop(0x4E807800u); break; I(PUNPCKHQDQ): I(UNPCKHPD): vop(0x4EC07800u); break;
    I(PMULUDQ): I(PMULDQ): {
      int d = vec(o[0]), s = vs(o[1], 4, 17);
      a.v3(0x4E801800u, 16, d, d); a.v3(0x4E801800u, 18, s, s);
      a.v3(M == ZYDIS_MNEMONIC_PMULUDQ ? 0x2EA0C000u : 0x0EA0C000u, d, 16, 18);
      break;
    }
    I(PMULHW): I(PMULHUW): I(PMADDWD): {
      int d = vec(o[0]), s = vs(o[1], 4, 17);
      uint32_t u = M == ZYDIS_MNEMONIC_PMULHUW ? 0x20000000u : 0;
      a.v3(0x0E60C000u | u, 16, d, s); a.v3(0x4E60C000u | u, 18, d, s);
      a.v3(M == ZYDIS_MNEMONIC_PMADDWD ? 0x4EA0BC00u : 0x4E405800u, d, 16, 18);
      break;
    }
    I(PACKUSWB): I(PACKSSWB): I(PACKSSDW): I(PACKUSDW): {
      int d = vec(o[0]), s = vs(o[1], 4, 17);
      uint32_t q = (M == ZYDIS_MNEMONIC_PACKUSWB || M == ZYDIS_MNEMONIC_PACKUSDW) ? 0x2E212800u : 0x0E214800u;
      if (M == ZYDIS_MNEMONIC_PACKSSDW || M == ZYDIS_MNEMONIC_PACKUSDW) q |= 1u << 22;
      a.v3(q, 16, d); a.v3(q | 1u << 30, 16, s); a.vmov(d, 16);
      break;
    }
    I(PMOVZXBD): { int s = vs(o[1], 2, 17); a.v3(0x2F08A400u, 16, s); a.v3(0x2F10A400u, vec(o[0]), 16); break; }
    I(PMOVZXWD): { int s = vs(o[1], 3, 17); a.v3(0x2F10A400u, vec(o[0]), s); break; }
    I(PMOVSXWD): { int s = vs(o[1], 3, 17); a.v3(0x0F10A400u, vec(o[0]), s); break; }
    I(PMOVZXBW): { int s = vs(o[1], 3, 17); a.v3(0x2F08A400u, vec(o[0]), s); break; }
    I(PMOVSXDQ): { int s = vs(o[1], 3, 17); a.v3(0x0F20A400u, vec(o[0]), s); break; }
    I(PALIGNR): {
      int d = vec(o[0]), s = vs(o[1], 4, 17);
      uint32_t k = (uint32_t)o[2].imm.value.u & 0xff;
      if (k < 16) a.v3(0x6E000000u | k << 11, d, s, d);
      else if (k < 32) { a.vzero(16); a.v3(0x6E000000u | (k - 16) << 11, d, d, 16); }
      else a.vzero(d);
      break;
    }
    I(PSRLDQ): { int d = vec(o[0]); uint32_t k = (uint32_t)o[1].imm.value.u & 0xff; if (k > 15) a.vzero(d); else { a.vzero(16); a.v3(0x6E000000u | k << 11, d, d, 16); } break; }
    I(PSLLDQ): { int d = vec(o[0]); uint32_t k = (uint32_t)o[1].imm.value.u & 0xff; if (!k) break; if (k > 15) a.vzero(d); else { a.vzero(16); a.v3(0x6E000000u | (16 - k) << 11, d, 16, d); } break; }
    I(PSLLW): psh(1, 0); break; I(PSLLD): psh(2, 0); break; I(PSLLQ): psh(3, 0); break;
    I(PSRLW): psh(1, 1); break; I(PSRLD): psh(2, 1); break; I(PSRLQ): psh(3, 1); break;
    I(PSRAW): psh(1, 2); break; I(PSRAD): psh(2, 2); break;
    I(SHUFPS): shufps(); break;
    I(SHUFPD): { int d = vec(o[0]), s = vs(o[1], 4, 17), k = (int)o[2].imm.value.u; a.dupe(3, 16, d, k & 1); a.ins(3, 16, 1, s, k >> 1 & 1); a.vmov(d, 16); break; }
    // SSSE3 pshufb: index byte with bit 7 set gives 0, else the low 4 bits pick a byte. ARM tbl gives 0 for out of range indexes, so keep bit 7 and bits 0-3.
    I(PSHUFB): {
      if (ZydisRegisterGetClass(o[0].reg.value) != ZYDIS_REGCLASS_XMM) { fail(); break; }  // MMX forms are not modelled
      int d = vec(o[0]), s = vs(o[1], 4, 17);
      a.w(0x4F04E5F0u);               // movi v16.16b, #0x8f
      a.v3(0x4E201C00u, 16, 16, s);   // and v16.16b, v16.16b, mask
      a.v3(0x4E000000u, d, d, 16);    // tbl d.16b, {d.16b}, v16.16b
      break;
    }
    // psadbw: per 64-bit half, the sum of |a-b| over 8 bytes, zero extended.
    I(PSADBW): {
      if (ZydisRegisterGetClass(o[0].reg.value) != ZYDIS_REGCLASS_XMM) { fail(); break; }  // MMX forms are not modelled
      int d = vec(o[0]), s = vs(o[1], 4, 17);
      a.v3(0x6E207400u, 16, d, s);    // uabd v16.16b, d, s
      a.v3(0x6E202800u, 16, 16);      // uaddlp v16.8h, v16.16b
      a.v3(0x6E602800u, 16, 16);      // uaddlp v16.4s, v16.8h
      a.v3(0x6EA02800u, d, 16);       // uaddlp d.2d, v16.4s
      break;
    }
    // rcpps / rsqrtps: x86 gives ~12 bits, ARM's estimate ~8 bits. Not bit exact (it is not between Intel and AMD either).
    I(RCPPS): { int s = vs(o[1], 4, 17); a.v3(0x4EA1D800u, vec(o[0]), s); break; }
    I(RSQRTPS): { int s = vs(o[1], 4, 17); a.v3(0x6EA1D800u, vec(o[0]), s); break; }
    I(PSHUFD): { int s = vs(o[1], 4, 17); pshuf(vec(o[0]), s, (int)o[2].imm.value.u & 0xff); break; }
    I(PSHUFLW): I(PSHUFHW): {
      int s = vs(o[1], 4, 17), k = (int)o[2].imm.value.u, b = M == ZYDIS_MNEMONIC_PSHUFHW ? 4 : 0;
      a.vmov(16, s);
      for (int i = 0; i < 4; i++) a.ins(1, 16, b + i, s, b + (k >> (2 * i) & 3));
      a.vmov(vec(o[0]), 16);
      break;
    }
    I(CMPPS): fcmpx(0, false); break; I(CMPPD): fcmpx(1, false); break; I(CMPSS): fcmpx(0, true); break; I(CMPSD): fcmpx(1, true); break;
    I(CVTDQ2PS): { int s = vs(o[1], 4, 17); a.v3(0x4E21D800u, vec(o[0]), s); break; }
    I(CVTDQ2PD): { int s = vs(o[1], 3, 17); a.v3(0x0F20A400u, 16, s); a.v3(0x4E61D800u, vec(o[0]), 16); break; }
    I(CVTPS2PD): { int s = vs(o[1], 3, 17); a.v3(0x0E617800u, vec(o[0]), s); break; }
    I(CVTPD2PS): { int s = vs(o[1], 4, 17); a.v3(0x0E616800u, vec(o[0]), s); break; }
    I(CVTSS2SD): { int s = vs(o[1], 2, 17); a.v3(0x1E22C000u, 16, s); a.ins(3, vec(o[0]), 0, 16, 0); break; }
    I(CVTSD2SS): { int s = vs(o[1], 3, 17); a.v3(0x1E624000u, 16, s); a.ins(2, vec(o[0]), 0, 16, 0); break; }
    I(CVTSI2SS): I(CVTSI2SD): {
      int db = M == ZYDIS_MNEMONIC_CVTSI2SD, bits = o[1].size, r = rv(o[1], bits, S0);
      a.v3(0x1E220000u | uint32_t(bits == 64) << 31 | db << 22, 16, r);
      a.ins(db ? 3 : 2, vec(o[0]), 0, 16, 0);
      break;
    }
    I(CVTTSS2SI): cvtfi(0, true); break; I(CVTTSD2SI): cvtfi(1, true); break; I(CVTSS2SI): cvtfi(0, false); break; I(CVTSD2SI): cvtfi(1, false); break;
    I(CVTTPS2DQ): I(CVTPS2DQ): {
      int s = vs(o[1], 4, 17);
      a.v3(M == ZYDIS_MNEMONIC_CVTTPS2DQ ? 0x4EA1B800u : 0x4E21A800u, 16, s);
      a.movi(0, S0, 0x4f000000u); a.v3(0x4E040C00u, 18, S0);
      a.v3(0x6EA0E400u, 18, 18, s);  // 2^31 > s, false for NaN
      a.movi(0, S0, 0x80000000u); a.v3(0x4E040C00u, 19, S0);
      a.v3(0x6E601C00u, 18, 16, 19);
      a.vmov(vec(o[0]), 18);
      break;
    }
    I(CVTPD2DQ): I(CVTTPD2DQ): {
      int s = vs(o[1], 4, 17);
      if (M == ZYDIS_MNEMONIC_CVTPD2DQ) { a.v3(0x4E618800u, 17, s); s = 17; }  // frintn v17.2d: round to nearest even, then as below
      a.movi(1, S0, 0x41E0000000000000ull); a.v3(0x4E080C00u, 18, S0);
      a.v3(0x6EE0E400u, 18, 18, s);
      a.v3(0x4EE1B800u, 16, s);
      a.movi(1, S0, 0xffffffff80000000ull); a.v3(0x4E080C00u, 19, S0);
      a.v3(0x6E601C00u, 18, 16, 19);
      a.v3(0x0EA14800u, vec(o[0]), 18);
      break;
    }
    I(MOVMSKPS): {
      int s = vec(o[1]), d = gpr(o[0].reg.value).id;
      a.v3(0x6F210400u, 16, s);
      a.umov(3, S0, 16, 0); a.umov(3, S1, 16, 1);
      a.logic(1, 1, S0, S0, S0, 1, 31); a.logic(1, 1, S1, S1, S1, 1, 31);
      a.ubfx(0, d, S0, 0, 2); a.bfi(0, d, S1, 2, 2);
      break;
    }
    I(MOVMSKPD): { int s = vec(o[1]), d = gpr(o[0].reg.value).id; a.umov(3, S0, s, 0); a.umov(3, S1, s, 1); a.lsr(1, d, S0, 63); a.lsr(1, S1, S1, 63); a.bfi(0, d, S1, 1, 1); break; }
    I(PMOVMSKB): {
      int s = vec(o[1]), d = gpr(o[0].reg.value).id;
      a.v3(0x6F090400u, 16, s);
      a.umov(3, S0, 16, 0); a.umov(3, S1, 16, 1);
      a.movi(1, S2, 0x0102040810204080ull);
      a.madd(1, 0, S0, S0, S2, ZR); a.madd(1, 0, S1, S1, S2, ZR);
      a.lsr(1, S0, S0, 56); a.lsr(1, S1, S1, 56);
      a.logic(0, 1, d, S0, S1, 0, 8);
      break;
    }
    I(PEXTRW): { int k = (int)o[2].imm.value.u & 7; if (ismem(o[0])) { a.umov(1, S0, vec(o[1]), k); str(1, S0, o[0]); } else a.umov(1, gpr(o[0].reg.value).id, vec(o[1]), k); break; }
    I(PINSRW): { int k = (int)o[2].imm.value.u & 7, r = S0; if (ismem(o[1])) ld(1, S0, o[1]); else r = gpr(o[1].reg.value).id; a.insg(1, vec(o[0]), k, r); break; }
    I(LDMXCSR): break;
    I(STMXCSR): a.movi(0, S0, 0x1f80); str(2, S0, o[0]); break;
    default: fail();
  }
}
