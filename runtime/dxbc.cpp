#include "dxbc.h"
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <algorithm>
typedef uint32_t u32; typedef std::string S;
static S fmt(const char* f, ...) { va_list a; va_start(a, f); char b[512]; vsnprintf(b, sizeof b, f, a); va_end(a); return b; }
enum { F, U, I };  // value types
enum { O_ADD = 0, O_AND, O_BREAK, O_BREAKC, O_CALL, O_CALLC, O_CASE, O_CONTINUE, O_CONTINUEC, O_CUT, O_DEFAULT, O_DERIV_RTX, O_DERIV_RTY, O_DISCARD, O_DIV, O_DP2, O_DP3, O_DP4, O_ELSE, O_EMIT, O_EMITCUT, O_ENDIF,
  O_ENDLOOP, O_ENDSWITCH, O_EQ, O_EXP, O_FRC, O_FTOI, O_FTOU, O_GE, O_IADD, O_IF, O_IEQ, O_IGE, O_ILT, O_IMAD, O_IMAX, O_IMIN, O_IMUL, O_INE, O_INEG, O_ISHL, O_ISHR, O_ITOF, O_LABEL, O_LD, O_LDMS, O_LOG, O_LOOP, O_LT, O_MAD,
  O_MIN, O_MAX, O_CUSTOM, O_MOV, O_MOVC, O_MUL, O_NE, O_NOP, O_NOT, O_OR, O_RESINFO, O_RET, O_RETC, O_RNE, O_RNI, O_RPI, O_RZ, O_RSQ, O_SAMPLE, O_SAMPLE_C, O_SAMPLE_C_LZ, O_SAMPLE_L, O_SAMPLE_D, O_SAMPLE_B, O_SQRT, O_SWITCH,
  O_SINCOS, O_UDIV, O_ULT, O_UGE, O_UMUL, O_UMAD, O_UMAX, O_UMIN, O_USHR, O_UTOF, O_XOR, O_DCL_RES, O_DCL_CB, O_DCL_SAMP, O_DCL_IDXRANGE, O_DCL_GSO, O_DCL_GSI, O_DCL_MAXV, O_DCL_IN, O_DCL_IN_SGV, O_DCL_IN_SIV, O_DCL_INPS,
  O_DCL_INPS_SGV, O_DCL_INPS_SIV, O_DCL_OUT, O_DCL_OUT_SGV, O_DCL_OUT_SIV, O_DCL_TEMPS, O_DCL_XTEMP, O_DCL_FLAGS, O_RCP = 129, O_DCL_GROUP = 155, O_DCL_UAV_RAW = 157, O_DCL_UAV_STR = 158, O_DCL_RES_RAW = 161, O_DCL_RES_STR = 162, O_LD_RAW = 165, O_ST_RAW, O_LD_STR, O_ST_STR };
static bool isDcl(int op) { return (op >= O_DCL_RES && op <= O_DCL_FLAGS) || (op >= 143 && op <= 162); }
enum { T_TEMP, T_INPUT, T_OUTPUT, T_XTEMP, T_IMM, T_IMM64, T_SAMPLER, T_RES, T_CB, T_ICB, T_LABEL, T_PRIM, T_DEPTH, T_NULL, T_RAST, T_COV, T_UAV = 30, T_TID = 32 };
struct Opnd { int type = T_NULL, nc = 0, sel = 0; uint8_t mask = 15, sw[4]{0, 1, 2, 3}; bool neg = false, abs = false; int dim = 0; long long idx[3]{}; u32 imm[4]{}; std::vector<Opnd> rel; int relAt[3]{-1, -1, -1}; };
struct Ins { int op; u32 tok; std::vector<Opnd> o; u32 raw[4]{}; bool sat; std::vector<u32> data; };
static const char* TY[3] = {"float", "uint", "int"}; static const char* VN[3] = {"vec", "uvec", "ivec"};
struct Tr {
  const u32* w; size_t n; DxShader& o; std::vector<Ins> L; std::set<int> uTemp, uX; S b; int ind = 1; std::map<int, int> xt; int temps = 0; std::map<int, int> resDim; std::vector<u32> icb; std::set<int> flatIn, usedIn; bool fragc = false; bool usedDepth = false;
  Tr(const u32* p, size_t c, DxShader& s) : w(p), n(c), o(s) {}
  void fail(const S& m) { if (o.err.empty()) o.err = m; }
  size_t opnd(size_t i, Opnd& q) {
    u32 t = w[i++]; q.type = t >> 12 & 255; int c = t & 3; q.nc = c == 2 ? 4 : c; q.sel = t >> 2 & 3; q.dim = t >> 20 & 3;
    if (c == 2) { if (q.sel == 0) q.mask = t >> 4 & 15; else if (q.sel == 1) for (int k = 0; k < 4; k++) q.sw[k] = t >> (4 + 2 * k) & 3; else for (int k = 0; k < 4; k++) q.sw[k] = t >> 4 & 3; } else if (c == 1) { q.mask = 1; for (auto& k : q.sw) k = 0; }
    u32 e = t; while (e >> 31) { e = w[i++]; if ((e & 63) == 1) { u32 m = e >> 6 & 255; q.neg = m & 1; q.abs = m & 2; } }
    if (q.type == T_IMM) { int k = c == 2 ? 4 : 1; for (int j = 0; j < k; j++) q.imm[j] = w[i++]; if (k == 1) q.imm[1] = q.imm[2] = q.imm[3] = q.imm[0]; }
    for (int d = 0; d < q.dim; d++) { int r = t >> (22 + 3 * d) & 7; if (r == 0 || r == 3) q.idx[d] = (int)w[i++]; else if (r == 1 || r == 4) { i += 2; fail("64 bit index"); } if (r >= 2) { Opnd z; i = opnd(i, z); q.relAt[d] = (int)q.rel.size(); q.rel.push_back(z); } }
    return i;
  }
  void parse() {
    for (size_t i = 0; i < n;) {
      Ins x; u32 t = w[i]; x.op = t & 0x7ff; x.tok = t; x.sat = t >> 13 & 1; size_t len = t >> 24 & 127, at = i + 1;
      if (x.op == O_CUSTOM) { len = w[i + 1]; if (len < 2 || i + len > n) return fail("bad custom data"); if (t >> 11 == 3) icb.assign(w + i + 2, w + i + len); i += len; continue; }
      if (!len || i + len > n) return fail("bad length");
      for (u32 e = t; e >> 31;) e = w[at++];
      size_t end = i + len; bool dcl = isDcl(x.op);
      if (x.op == O_DCL_TEMPS) temps = w[at]; else if (x.op == O_DCL_XTEMP) xt[w[at]] = w[at + 1]; else if (x.op == O_DCL_FLAGS) {} else if (x.op == O_DCL_GROUP) for (int k = 0; k < 3; k++) x.raw[k] = w[at + k];
      else if (dcl) { Opnd q; at = opnd(at, q); x.o.push_back(q); for (int k = 0; at < end && k < 4; k++) x.raw[k] = w[at++]; }
      else while (at < end) { Opnd q; at = opnd(at, q); x.o.push_back(q); }
      L.push_back(std::move(x)); i = end;
    }
  }
  // which value types an instruction reads and writes: -1 keeps bits as they are
  static void types(int op, int& d, int& s) {
    d = s = F;
    switch (op) {
      case O_AND: case O_OR: case O_XOR: case O_NOT: case O_ISHL: case O_USHR: case O_ULT: case O_UGE: case O_UMUL: case O_UMAD: case O_UMAX: case O_UMIN: case O_UDIV: case O_IEQ: case O_INE: d = s = U; break;
      case O_IADD: case O_IGE: case O_ILT: case O_IMAD: case O_IMAX: case O_IMIN: case O_IMUL: case O_INEG: case O_ISHR: d = s = I; if (op == O_IGE || op == O_ILT) d = U; break;
      case O_EQ: case O_NE: case O_LT: case O_GE: d = U; break;
      case O_FTOI: d = I; break; case O_FTOU: d = U; break; case O_ITOF: s = I; break; case O_UTOF: s = U; break;
      case O_MOV: case O_MOVC: d = s = -1; break;
      case O_IF: case O_BREAKC: case O_CONTINUEC: case O_RETC: case O_DISCARD: d = s = U; break; case O_SWITCH: d = s = I; break;
      case O_LD: s = I; break;
      case O_LD_RAW: case O_ST_RAW: case O_LD_STR: case O_ST_STR: d = s = U; break;
    }
  }
  static int ndst(int op) { if (op == O_SINCOS || op == O_UDIV || op == O_IMUL || op == O_UMUL) return 2; if (op == O_IF || op == O_BREAKC || op == O_CONTINUEC || op == O_RETC || op == O_DISCARD || op == O_SWITCH || op == O_CASE || op == O_RET || op == O_LOOP || op == O_ELSE || op == O_ENDIF || op == O_ENDLOOP || op == O_BREAK || op == O_CONTINUE || op == O_ENDSWITCH || op == O_DEFAULT || op == O_NOP) return 0; return 1; }
  void infer() {  // temps that ever hold integer bits live in uvec4, all others in vec4
    auto mark = [&](const Opnd& q, int t) { if (t > F) { if (q.type == T_TEMP) uTemp.insert((int)q.idx[0]); if (q.type == T_XTEMP) uX.insert((int)q.idx[0]); } };
    for (auto& x : L) { if (isDcl(x.op)) continue; int d, s; types(x.op, d, s); int nd = ndst(x.op); for (size_t k = 0; k < x.o.size(); k++) { int t = (int)k < nd ? d : s; if (x.op == O_MOVC && k == 1) t = U; mark(x.o[k], t); for (auto& r : x.o[k].rel) mark(r, I); } }
    for (bool ch = true; ch;) { ch = false; for (auto& x : L) if (x.op == O_MOV || x.op == O_MOVC) {  // bits moved from an integer register stay integer
      bool u = false; auto isU = [&](const Opnd& q) { return (q.type == T_TEMP && uTemp.count((int)q.idx[0])) || (q.type == T_XTEMP && uX.count((int)q.idx[0])) || (q.type == T_INPUT && inType((int)q.idx[q.dim - 1]) != F) || q.type == T_ICB || (q.type == T_IMM && denorm(q)); };
      for (size_t k = x.op == O_MOV ? 1 : 2; k < x.o.size(); k++) u |= isU(x.o[k]);
      if (u) { auto& q = x.o[0]; if (q.type == T_TEMP && uTemp.insert((int)q.idx[0]).second) ch = true; if (q.type == T_XTEMP && uX.insert((int)q.idx[0]).second) ch = true; } } }
  }
  static bool denorm(const Opnd& q) { for (u32 v : q.imm) { u32 e = v >> 23 & 255; if ((e == 0 && v & 0x7fffffff) || e == 255) return true; } return false; }
  int inType(int r) { for (auto& s : o.in) if ((int)s.reg == r) return s.type == 3 ? F : s.type == 1 ? U : I; return F; }
  int outType(int r) { for (auto& s : o.out) if ((int)s.reg == r) return s.type == 3 ? F : s.type == 1 ? U : I; return F; }
  static S conv(const S& e, int from, int to) { if (from == to) return e; if (from == F) return (to == U ? "floatBitsToUint(" : "floatBitsToInt(") + e + ")"; if (to == F) return (from == U ? "uintBitsToFloat(" : "intBitsToFloat(") + e + ")"; return ""; }
  static S cast(const S& e, int from, int to, int c) { if (from == to) return e; if (from == F || to == F) return conv(e, from, to); return (c == 1 ? S(TY[to]) : fmt("%s%d", VN[to], c)) + "(" + e + ")"; }
  S index(const Opnd& q, int d) { S s; if (q.relAt[d] >= 0) { s = src(q.rel[q.relAt[d]], I, 1, 1); if (q.idx[d]) s += fmt(" + %lld", q.idx[d]); } else s = fmt("%lld", q.idx[d]); return s; }
  // value of a source operand for the components picked by mask m
  S src(const Opnd& q, int t, int m, int cnt) {
    char sw[5]; int c = 0; for (int k = 0; k < 4; k++) if (m >> k & 1) sw[c++] = "xyzw"[q.sw[k]]; sw[c] = 0; if (cnt) c = cnt, sw[cnt] = 0;
    if (q.type == T_IMM) {
      bool same = true; int f = -1; S s; std::vector<S> v;
      for (int k = 0; k < 4 && (int)v.size() < c; k++) if (m >> k & 1) { u32 x = q.imm[q.nc == 4 ? k : 0]; if (v.empty()) f = (int)x; same &= (u32)f == x; float fl; memcpy(&fl, &x, 4); u32 e = x >> 23 & 255; v.push_back(t == F ? (e == 255 || (!e && x & 0x7fffffff) ? fmt("uintBitsToFloat(0x%xu)", x) : fnum(fl)) : t == U ? (x > 65535 ? fmt("0x%xu", x) : fmt("%uu", x)) : x == 0x80000000u ? S("int(0x80000000u)") : fmt("%d", (int)x)); }
      if (c == 1) s = v[0]; else { s = fmt("%s%d(", VN[t], c); for (size_t k = 0; k < (same ? 1 : v.size()); k++) s += (k ? ", " : "") + v[k]; s += ")"; }
      if (q.abs) s = "abs(" + s + ")"; if (q.neg) s = "(-" + s + ")"; return s;
    }
    S e; int ty = F; bool one = false;
    switch (q.type) {
      case T_TEMP: e = fmt("r%lld", q.idx[0]); ty = uTemp.count((int)q.idx[0]) ? U : F; break;
      case T_XTEMP: e = fmt("x%lld[", q.idx[0]) + index(q, 1) + "]"; ty = uX.count((int)q.idx[0]) ? U : F; break;
      case T_INPUT: e = fmt("v%lld", q.idx[q.dim - 1]); ty = inType((int)q.idx[0]); if (q.relAt[0] >= 0) fail("indexed input"); if (ty == I) { ty = U; } break;
      case T_OUTPUT: e = fmt("o%lld", q.idx[0]); ty = outType((int)q.idx[0]); if (ty == I) ty = U; break;
      case T_CB: e = fmt("cb%d_%lld[", o.stage, q.idx[0]) + index(q, 1) + "]"; break;
      case T_TID: e = "uvec4(gl_GlobalInvocationID, 0u)"; ty = U; break;
      case T_ICB: e = "icb[" + index(q, 0) + "]"; ty = U; break;
      default: fail(fmt("source type %d", q.type)); e = "vec4(0)";
    }
    if (!one) { e += S(".") + sw; } e = cast(e, ty, t, c);
    if (q.abs) e = "abs(" + e + ")"; if (q.neg) e = t == U ? "uint" + (c > 1 ? S("") : S("")) + "(0)-" + e : "(-" + e + ")";
    return e;
  }
  static S fnum(float f) { S s = fmt("%.9g", f); if (s.find_first_of(".e") == S::npos) s += ".0"; return f < 0 ? "(" + s + ")" : s; }
  static int cnt(int m) { int c = 0; for (; m; m &= m - 1) c++; return c; }
  static S sw(int m) { S s; for (int k = 0; k < 4; k++) if (m >> k & 1) s += "xyzw"[k]; return s; }
  void line(const S& s) { b += S(ind * 2, ' ') + s + "\n"; }
  void put(const Opnd& q, const S& e, int t, bool sat) {
    if (q.type == T_NULL) return; int m = q.mask, c = cnt(m); S v = sat ? "clamp(" + e + ", 0.0, 1.0)" : e, d; int ty = F;
    switch (q.type) {
      case T_TEMP: d = fmt("r%lld", q.idx[0]); ty = uTemp.count((int)q.idx[0]) ? U : F; break;
      case T_XTEMP: d = fmt("x%lld[", q.idx[0]) + index(q, 1) + "]"; ty = uX.count((int)q.idx[0]) ? U : F; break;
      case T_OUTPUT: d = fmt("o%lld", q.idx[0]); ty = outType((int)q.idx[0]); if (ty == I) ty = U; break;
      case T_DEPTH: usedDepth = true; line("gl_FragDepth = " + cast(v, t, F, 1) + ";"); return;
      default: fail(fmt("destination type %d", q.type)); return;
    }
    line(d + (m == 15 ? "" : "." + sw(m)) + " = " + cast(v, t, ty, c) + ";");
  }
  int pair(int t, int s, bool cmp) { for (auto& x : o.tex) if (x.t == t && x.s == s && x.cmp == cmp) return x.unit; int u = (int)o.tex.size() + o.stage * 16; o.tex.push_back({t, s, u, resDim[t], cmp}); return u; }
  S bvec(int c, const S& a, const char* vf, const char* op, const S& d) { return c == 1 ? "(" + a + " " + op + " " + d + " ? 0xffffffffu : 0u)" : fmt("(uvec%d(", c) + vf + "(" + a + ", " + d + ")) * 0xffffffffu)"; }
  const DxShader::Ssbo* ssbo(int slot, bool wr) { for (auto& s : o.bufs) if (s.slot == slot && s.write == wr) return &s; return nullptr; }
  void emit(const Ins& x) {
    auto& q = x.o; int d, s; types(x.op, d, s); int m = q.empty() ? 15 : q[0].mask, c = cnt(m); if (ndst(x.op) == 2) { m = q[0].type == T_NULL ? q[1].mask : q[0].mask; c = cnt(m); }
    auto A = [&](int i, int t = -2, int mk = 0) { return src(q[i], t == -2 ? s : t, mk ? mk : m, 0); };
    auto R = [&](const S& e) { put(q[0], e, d, x.sat); }; auto bin = [&](const char* o2) { R(A(1) + " " + o2 + " " + A(2)); }; auto f1 = [&](const char* f) { R(S(f) + "(" + A(1) + ")"); }; auto f2 = [&](const char* f) { R(S(f) + "(" + A(1) + ", " + A(2) + ")"); };
    auto splat = [&](const S& e) { return c == 1 ? e : fmt("vec%d(", c) + e + ")"; };
    auto test = [&]() { return src(q[0], U, 1, 1) + (x.tok >> 18 & 1 ? " != 0u" : " == 0u"); };
    switch (x.op) {
      case O_ADD: case O_IADD: bin("+"); break; case O_MUL: bin("*"); break; case O_DIV: bin("/"); break;
      case O_MAD: case O_IMAD: case O_UMAD: R(A(1) + " * " + A(2) + " + " + A(3)); break;
      case O_AND: bin("&"); break; case O_OR: bin("|"); break; case O_XOR: bin("^"); break; case O_NOT: R("~" + A(1)); break; case O_INEG: R("-" + A(1)); break;
      case O_ISHL: R(A(1) + " << (" + A(2) + " & 31u)"); break; case O_USHR: R(A(1) + " >> (" + A(2) + " & 31u)"); break; case O_ISHR: R(A(1) + " >> (" + A(2) + " & 31)"); break;
      case O_EQ: case O_IEQ: R(bvec(c, A(1), "equal", "==", A(2))); break; case O_NE: case O_INE: R(bvec(c, A(1), "notEqual", "!=", A(2))); break;
      case O_LT: case O_ILT: case O_ULT: R(bvec(c, A(1), "lessThan", "<", A(2))); break; case O_GE: case O_IGE: case O_UGE: R(bvec(c, A(1), "greaterThanEqual", ">=", A(2))); break;
      case O_DP2: R(splat("dot(" + A(1, F, 3) + ", " + A(2, F, 3) + ")")); break; case O_DP3: R(splat("dot(" + A(1, F, 7) + ", " + A(2, F, 7) + ")")); break; case O_DP4: R(splat("dot(" + A(1, F, 15) + ", " + A(2, F, 15) + ")")); break;
      case O_EXP: f1("exp2"); break; case O_LOG: f1("log2"); break; case O_FRC: f1("fract"); break; case O_SQRT: f1("sqrt"); break; case O_RSQ: f1("inversesqrt"); break; case O_RCP: R("1.0 / " + A(1)); break;
      case O_RNE: f1("roundEven"); break; case O_RNI: f1("floor"); break; case O_RPI: f1("ceil"); break; case O_RZ: f1("trunc"); break;
      case O_DERIV_RTX: f1("dFdx"); break; case O_DERIV_RTY: f1("dFdy"); break;
      case O_MIN: case O_IMIN: case O_UMIN: f2("min"); break; case O_MAX: case O_IMAX: case O_UMAX: f2("max"); break;
      case O_FTOI: f1(c == 1 ? "int" : fmt("ivec%d", c).c_str()); break; case O_FTOU: R((c == 1 ? S("uint") : fmt("uvec%d", c)) + "(max(" + A(1) + ", 0.0))"); break; case O_ITOF: case O_UTOF: f1(c == 1 ? "float" : fmt("vec%d", c).c_str()); break;
      case O_MOV: case O_MOVC: {
        auto& z = q[0]; bool u = !x.sat && ((z.type == T_TEMP && uTemp.count((int)z.idx[0])) || (z.type == T_XTEMP && uX.count((int)z.idx[0])) || (z.type == T_OUTPUT && outType((int)z.idx[0]) != F)); for (auto& k : q) if (&k != &q[0] && &k != &q[x.op == O_MOV ? 0 : 1] && (k.neg || k.abs)) u = false;
        int t = u ? U : F; if (x.op == O_MOV) put(z, A(1, t), t, x.sat); else if (c == 1) put(z, "(" + A(1, U) + " != 0u ? " + A(2, t) + " : " + A(3, t) + ")", t, x.sat); else put(z, "mix(" + A(3, t) + ", " + A(2, t) + ", notEqual(" + A(1, U) + fmt(", uvec%d(0u)))", c), t, x.sat); break; }
      case O_SINCOS: { S e = fmt("vec4 sc = vec4(0); sc.%s = ", sw(m).c_str()) + A(2, F) + ";"; line("{ " + e); ind++; if (q[0].type != T_NULL) put(q[0], "sin(sc." + sw(q[0].mask) + ")", F, x.sat); if (q[1].type != T_NULL) put(q[1], "cos(sc." + sw(q[1].mask) + ")", F, x.sat); ind--; line("}"); break; }
      case O_UDIV: { line(fmt("{ uvec%d n_ = ", c).replace(c == 1 ? 2 : 0, c == 1 ? 5 : 0, c == 1 ? "uint" : "") + A(2) + ", d_ = " + A(3) + ";"); ind++; if (q[0].type != T_NULL) put(q[0], "n_ / d_", U, false); if (q[1].type != T_NULL) put(q[1], "n_ % d_", U, false); ind--; line("}"); break; }
      case O_IMUL: case O_UMUL: if (q[0].type != T_NULL) fail("high half of a product"); put(q[1], A(2) + " * " + A(3), d, false); break;
      case O_IF: line("if (" + test() + ") {"); ind++; break; case O_ELSE: ind--; line("} else {"); ind++; break; case O_ENDIF: case O_ENDLOOP: case O_ENDSWITCH: ind--; line("}"); break;
      case O_LOOP: line("while (true) {"); ind++; break; case O_BREAK: line("break;"); break; case O_BREAKC: line("if (" + test() + ") break;"); break; case O_CONTINUE: line("continue;"); break; case O_CONTINUEC: line("if (" + test() + ") continue;"); break;
      case O_SWITCH: line("switch (" + src(q[0], I, 1, 1) + ") {"); ind++; break; case O_CASE: line("case " + src(q[0], I, 1, 1) + ":"); break; case O_DEFAULT: line("default:"); break;
      case O_DISCARD: line("if (" + test() + ") discard;"); break; case O_RET: line("{ end_(); return; }"); break; case O_RETC: line("if (" + test() + ") { end_(); return; }"); break; case O_NOP: break;
      case O_SAMPLE: case O_SAMPLE_B: case O_SAMPLE_L: case O_SAMPLE_D: case O_SAMPLE_C: case O_SAMPLE_C_LZ: {
        int t = (int)q[2].idx[0], sm = (int)q[3].idx[0], dim = resDim[t], cm = dim == 3 ? 3 : 7; bool cmp = x.op == O_SAMPLE_C || x.op == O_SAMPLE_C_LZ; int u = pair(t, sm, cmp); S n = fmt("t%d_%d", o.stage, u), cd = A(1, F, cm), e; if (dim != 3 && dim != 5 && dim != 6) fail(fmt("texture kind %d", dim));
        if (x.tok >> 31) { int e2 = 0; (void)e2; }
        if (cmp) e = (x.op == O_SAMPLE_C ? "texture(" : "textureLod(") + n + ", vec3(" + cd + ", " + A(4, F, 1) + ")" + (x.op == O_SAMPLE_C ? ")" : ", 0.0)");
        else if (x.op == O_SAMPLE) e = "texture(" + n + ", " + cd + ")"; else if (x.op == O_SAMPLE_B) e = "texture(" + n + ", " + cd + ", " + A(4, F, 1) + ")"; else if (x.op == O_SAMPLE_L) e = "textureLod(" + n + ", " + cd + ", " + A(4, F, 1) + ")"; else e = "textureGrad(" + n + ", " + cd + ", " + A(4, F, cm) + ", " + A(5, F, cm) + ")";
        if (cmp) e = splat(e); else { S z; for (int k = 0; k < 4; k++) if (m >> k & 1) z += "xyzw"[q[2].sw[k]]; e += "." + z; }
        R(e); break; }
      case O_LD: { int t = (int)q[2].idx[0], u = pair(t, -1, false); S z; for (int k = 0; k < 4; k++) if (m >> k & 1) z += "xyzw"[q[2].sw[k]]; R(fmt("texelFetch(t%d_%d, ", o.stage, u) + A(1, I, resDim[t] == 3 ? 3 : 7) + ", " + src(q[1], I, 8, 1) + ")." + z); break; }
      case O_LD_RAW: case O_LD_STR: {
        auto& r = q.back(); bool st = x.op == O_LD_STR; const DxShader::Ssbo* z = ssbo((int)r.idx[0], r.type == T_UAV); if (!z) { fail("buffer without declaration"); break; }
        line("{ int a_ = off" + fmt("%d", z->bind) + " + int(" + (st ? src(q[1], U, 1, 1) + fmt(" * %du + ((", z->stride / 4) + src(q[2], U, 1, 1) + ") >> 2)" : "(" + src(q[1], U, 1, 1) + ") >> 2") + ");"); ind++;
        S e = c == 1 ? "" : fmt("uvec%d(", c); int k2 = 0; for (int k = 0; k < 4; k++) if (m >> k & 1) e += (k2++ ? ", " : "") + fmt("s%d[a_ + %d]", z->bind, (int)r.sw[k]); R(e + (c == 1 ? "" : ")")); ind--; line("}"); break; }
      case O_ST_RAW: case O_ST_STR: {
        bool st = x.op == O_ST_STR; const DxShader::Ssbo* z = ssbo((int)q[0].idx[0], true); if (!z) { fail("buffer without declaration"); break; }
        line("{ int a_ = off" + fmt("%d", z->bind) + " + int(" + (st ? src(q[1], U, 1, 1) + fmt(" * %du + ((", z->stride / 4) + src(q[2], U, 1, 1) + ") >> 2)" : "(" + src(q[1], U, 1, 1) + ") >> 2") + ");"); ind++;
        for (int k = 0; k < 4; k++) if (m >> k & 1) line(fmt("s%d[a_ + %d] = ", z->bind, k) + src(q.back(), U, 1 << k, 0) + ";"); ind--; line("}"); break; }
      default: fail(fmt("opcode %d", x.op));
    }
  }
  void run() {
    parse(); if (!o.err.empty()) return; std::map<int, int> siv; std::set<int> ins, outs;
    for (auto& x : L) {
      if (x.op == O_DCL_RES) resDim[(int)x.o[0].idx[0]] = x.tok >> 11 & 31;
      if (x.op == O_DCL_CB) o.cbs.push_back({(int)x.o[0].idx[0], std::max(1, (int)x.o[0].idx[1])});
    }
    u32 group[3] = {1, 1, 1};
    for (auto& x : L) {
      if (x.op == O_DCL_GROUP) memcpy(group, x.raw, 12);
      bool rd = x.op == O_DCL_RES_RAW || x.op == O_DCL_RES_STR, wr = x.op == O_DCL_UAV_RAW || x.op == O_DCL_UAV_STR;
      if (rd || wr) { if (o.stage != 2) { fail("buffer outside a compute shader"); return; } o.bufs.push_back({(int)x.o[0].idx[0], x.op == O_DCL_RES_STR || x.op == O_DCL_UAV_STR ? (int)x.raw[0] : 0, wr, (int)o.bufs.size()}); }
    }
    infer(); int fw = -1, depthReg = -1; (void)depthReg; S h = "#version 320 es\nprecision highp float;\nprecision highp int;\nprecision highp sampler2D;\nprecision highp sampler3D;\nprecision highp samplerCube;\nprecision highp sampler2DShadow;\n", pre, post, dec;
    std::map<int, std::vector<DxSig>> ri, ro; for (auto& s : o.in) ri[s.reg].push_back(s); for (auto& s : o.out) if (s.reg != 0xffffffffu) ro[s.reg].push_back(s);
    for (auto& k : ri) {
      int r = k.first, t = inType(r); auto& s0 = k.second[0]; dec += fmt("%s v%d;\n", t == F ? "vec4" : "uvec4", r); S nm = s0.name; for (auto& ch : nm) ch = (char)toupper(ch);
      if (o.stage == 1) {
        if (nm == "SV_INSTANCEID" || nm == "SV_VERTEXID") { pre += fmt("  v%d = uvec4(uint(%s));\n", r, nm == "SV_INSTANCEID" ? "gl_InstanceID - base_" : "gl_VertexID"); continue; }
        h += fmt("layout(location = %d) in %s a%d;\n", r, t == F ? "vec4" : t == U ? "uvec4" : "ivec4", r); pre += t == I ? fmt("  v%d = uvec4(a%d);\n", r, r) : fmt("  v%d = a%d;\n", r, r);
      } else {
        bool all = true; for (auto& s : k.second) { S q = s.name; for (auto& ch : q) ch = (char)toupper(ch); int i = 0; while (i < 3 && !(s.mask >> i & 1)) i++;
          if (q == "SV_POSITION") { pre += fmt("  v%d = vec4(gl_FragCoord.xyz, 1.0 / gl_FragCoord.w);\n", r); all = false; } else if (q == "SV_ISFRONTFACE") { pre += fmt("  v%d.%c = gl_FrontFacing ? 0xffffffffu : 0u;\n", r, "xyzw"[i]); if (k.second.size() == 1) all = false; } }
        if (all) { h += fmt("layout(location = %d) %sin highp %s p%d;\n", r, t == F ? "" : "flat ", t == F ? "vec4" : "uvec4", r); pre = fmt("  v%d = p%d;\n", r, r) + pre; }
      }
    }
    for (auto& k : ro) {
      int r = k.first, t = outType(r); S nm = k.second[0].name; for (auto& ch : nm) ch = (char)toupper(ch); dec += fmt("%s o%d;\n", t == F ? "vec4" : "uvec4", r);
      if (o.stage == 1) { if (nm == "SV_POSITION") { post += fmt("  gl_Position = vec4(o%d.x, -o%d.y, o%d.z * 2.0 - o%d.w, o%d.w);\n", r, r, r, r, r); continue; } h += fmt("layout(location = %d) %sout highp %s p%d;\n", r, t == F ? "" : "flat ", t == F ? "vec4" : "uvec4", r); post += fmt("  p%d = o%d;\n", r, r); }
      else { h += fmt("layout(location = %d) out highp %s c%d;\n", r, t == F ? "vec4" : t == U ? "uvec4" : "ivec4", r); post += t == I ? fmt("  c%d = ivec4(o%d);\n", r, r) : fmt("  c%d = o%d;\n", r, r); }
    }
    (void)fw; for (auto& x : L) if (!isDcl(x.op)) emit(x);
    if (o.stage == 2) { h += fmt("layout(local_size_x = %u, local_size_y = %u, local_size_z = %u) in;\n", group[0], group[1], group[2]); for (auto& s : o.bufs) h += fmt("layout(std430, binding = %d) %s buffer S%d { uint s%d[]; };\nuniform int off%d;\n", s.bind, s.write ? "writeonly" : "readonly", s.bind, s.bind, s.bind); }
    if (b.find("base_") != S::npos || pre.find("base_") != S::npos) h += "uniform int base_;\n";
    for (auto& c : o.cbs) h += fmt("layout(std140, binding = %d) uniform B%d_%d { vec4 cb%d_%d[%d]; };\n", o.stage * 16 + c.slot, o.stage, c.slot, o.stage, c.slot, c.size);
    for (auto& t : o.tex) h += fmt("layout(binding = %d) uniform %s t%d_%d;\n", t.unit, t.cmp ? "sampler2DShadow" : t.dim == 3 ? "sampler2D" : t.dim == 5 ? "sampler3D" : "samplerCube", o.stage, t.unit);
    if (!icb.empty()) { h += fmt("const uvec4 icb[%d] = uvec4[](", (int)icb.size() / 4); for (size_t i = 0; i + 3 < icb.size(); i += 4) h += (i ? ", " : "") + fmt("uvec4(0x%xu, 0x%xu, 0x%xu, 0x%xu)", icb[i], icb[i + 1], icb[i + 2], icb[i + 3]); h += ");\n"; }
    S loc; for (int i = 0; i < temps; i++) loc += uTemp.count(i) ? fmt("  uvec4 r%d = uvec4(0u);\n", i) : fmt("  vec4 r%d = vec4(0);\n", i); for (auto& k : xt) loc += fmt("  %s x%d[%d];\n", uX.count(k.first) ? "uvec4" : "vec4", k.first, k.second);
    o.glsl = h + dec + "void end_() {\n" + post + "}\nvoid main() {\n" + pre + loc + b + "}\n";
  }
};
static bool sig(const uint8_t* d, u32 len, std::vector<DxSig>& v) { if (len < 8) return false; u32 n; memcpy(&n, d, 4); for (u32 i = 0; i < n && 8 + 24 * (i + 1) <= len; i++) { u32 e[6]; memcpy(e, d + 8 + 24 * i, 24); if (e[0] >= len) return false; v.push_back({S((const char*)d + e[0], strnlen((const char*)d + e[0], len - e[0])), e[1], e[2], e[3], e[4], (uint8_t)(e[5] & 255)}); } return true; }
bool dxbc_translate(const uint8_t* d, size_t n, DxShader& o) {
  if (n < 36 || memcmp(d, "DXBC", 4)) { o.err = "not DXBC"; return false; } u32 c; memcpy(&c, d + 28, 4); const uint8_t* code = nullptr; u32 cl = 0;
  for (u32 i = 0; i < c && 36 + 4 * i <= n; i++) { u32 at, l; memcpy(&at, d + 32 + 4 * i, 4); if (at + 8ull > n) { o.err = "bad chunk"; return false; } memcpy(&l, d + at + 4, 4); if (at + 8ull + l > n) { o.err = "bad chunk"; return false; } const uint8_t* p = d + at + 8;
    if (!memcmp(d + at, "ISGN", 4)) sig(p, l, o.in); else if (!memcmp(d + at, "OSGN", 4)) sig(p, l, o.out); else if (!memcmp(d + at, "SHDR", 4) || !memcmp(d + at, "SHEX", 4)) code = p, cl = l; }
  if (!code || cl < 8) { o.err = "no code"; return false; } std::vector<u32> w(cl / 4); memcpy(w.data(), code, w.size() * 4); o.stage = w[0] >> 16; if (o.stage == 5) o.stage = 2; if (o.stage > 2) { o.err = "stage"; return false; } size_t cnt = std::min<size_t>(w[1], w.size()); if (cnt < 2) { o.err = "no code"; return false; }
  Tr t(w.data() + 2, cnt - 2, o); t.run(); return o.err.empty();
}
