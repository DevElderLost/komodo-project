// Instructions the translator hands to the runtime. Registers are in Ctx (gpr[0..15] = rax, rcx, rdx, rbx, rsp, rbp, rsi, rdi, r8..r15).
#include <unistd.h>
#include <string.h>
#include "rt.h"
#include <cmath>
#include <cstring>
#include <cstdio>

static thread_local u64 t_idBit;  // the ID flag of EFLAGS: a program toggles it to find out whether cpuid exists

static void cpuid(Ctx* c) {
  u32 leaf = (u32)c->gpr[0], sub = (u32)c->gpr[1], a = 0, b = 0, cx = 0, d = 0;
  (void)sub;
  auto str = [](const char* s, u32& x) { memcpy(&x, s, 4); };
  switch (leaf) {
    case 0: a = 0xD; str("Genu", b); str("ineI", d); str("ntel", cx); break;
    case 1:  // family 6, model 58; only what the translator implements: FPU, TSC, CX8, CMOV, MMX, FXSR, SSE, SSE2
      a = 0x000306A9; b = 0x00010800; cx = 0;
      d = (1u << 0) | (1u << 4) | (1u << 8) | (1u << 15) | (1u << 23) | (1u << 24) | (1u << 25) | (1u << 26);
      break;
    case 0x80000000u: a = 0x80000008u; break;
    case 0x80000001u: d = (1u << 29) | (1u << 11); break;  // long mode, syscall
    case 0x80000002u: str("Komo", a); str("do A", b); str("RM64", cx); str(" CPU", d); break;
    case 0x80000003u: case 0x80000004u: break;
    case 0x80000008u: a = 0x3027; break;  // 48 bit virtual, 39 bit physical
    default: break;
  }
  c->gpr[0] = a; c->gpr[3] = b; c->gpr[1] = cx; c->gpr[2] = d;
}
// One x87 instruction. op = opcode << 8 | modrm (register forms) or opcode << 8 | reg << 3 (memory forms).
// The precision is double and the rounding mode is always to nearest.
extern "C" void rt_x87(Ctx* c, u32 op, u64 addr) {
  auto st = [c](int i) -> double& { return c->st[(c->fpTop + i) & 7]; };
  auto push = [&](double v) { c->fpTop = (c->fpTop - 1) & 7; st(0) = v; };
  auto pop = [c] { c->fpTop = (c->fpTop + 1) & 7; };
  auto load = [addr](auto v) { memcpy(&v, (const void*)addr, sizeof v); return v; };
  auto store = [addr](auto v) { memcpy((void*)addr, &v, sizeof v); };
  // group: 0 add, 1 mul, 4 a - b, 5 b - a, 6 a / b, 7 b / a
  auto calc = [](int g, double a, double b) { return g == 0 ? a + b : g == 1 ? a * b : g == 4 ? a - b : g == 5 ? b - a : g == 6 ? a / b : b / a; };
  auto toInt = [](double v, auto lowest) { double lim = -(double)lowest; return v >= -lim && v < lim ? (decltype(lowest))v : lowest; };
  u32 opc = op >> 8, m = op & 0xff, g = (m >> 3) & 7, i = m & 7;
  if (m < 0xC0) {
    switch (opc << 4 | g) {
      case 0xD90: push(load(0.0f)); break;
      case 0xD92: store((float)st(0)); break;
      case 0xD93: store((float)st(0)); pop(); break;
      case 0xDD0: push(load(0.0)); break;
      case 0xDD2: store(st(0)); break;
      case 0xDD3: store(st(0)); pop(); break;
      case 0xDD7: store((uint16_t)(c->fsw | c->fpTop << 11)); break;
      case 0xDB0: push(load(int32_t())); break;
      case 0xDF0: push(load(int16_t())); break;
      case 0xDF5: push((double)load(int64_t())); break;
      case 0xDB1: store(toInt(st(0), INT32_MIN)); pop(); break;
      case 0xDD1: store(toInt(st(0), INT64_MIN)); pop(); break;
      case 0xDF1: store(toInt(st(0), (int16_t)INT16_MIN)); pop(); break;
      default:
        if (opc == 0xD8 || opc == 0xDC) {
          double v = opc == 0xD8 ? load(0.0f) : load(0.0);
          if (g == 2 || g == 3) fatal("x87 compare is not supported");
          st(0) = calc(g, st(0), v);
        } else fatal("x87 instruction %x", op);
    }
    return;
  }
  if (opc == 0xD8) { st(0) = calc(g, st(0), st(i)); return; }
  if (opc == 0xDC || opc == 0xDE) {  // the destination is st(i); here /4 is b - a and /5 is a - b
    st(i) = calc(g >= 4 ? g ^ 1 : g, st(i), st(0));
    if (opc == 0xDE) pop();
    return;
  }
  if (opc == 0xDD) { if (g >= 2) st(i) = st(0); if (g == 3) pop(); return; }  // ffree, fst, fstp
  if (opc == 0xDF) { c->gpr[0] = (c->gpr[0] & ~0xffffull) | (uint16_t)(c->fsw | c->fpTop << 11); return; }  // fnstsw ax
  if (g == 0) { double v = st(i); push(v); return; }
  if (g == 1) { double v = st(0); st(0) = st(i); st(i) = v; return; }
  switch (m) {
    case 0xD0: break;
    case 0xE0: st(0) = -st(0); break;
    case 0xE1: st(0) = fabs(st(0)); break;
    case 0xE5: {  // fxam: C3, C2, C0 give the class of st(0), C1 its sign (empty registers are not tracked). Mono's fmod uses it
      double v = st(0);
      int cls = std::fpclassify(v);
      c->fsw = (std::signbit(v) ? 0x200 : 0) | (cls == FP_NAN ? 0x100 : cls == FP_INFINITE ? 0x500 : cls == FP_ZERO ? 0x4000 : cls == FP_SUBNORMAL ? 0x4400 : 0x400);
      break;
    }
    case 0xE8: push(1.0); break;
    case 0xE9: push(log2(10.0)); break;
    case 0xEA: push(log2(M_E)); break;
    case 0xEB: push(M_PI); break;
    case 0xEC: push(log10(2.0)); break;
    case 0xED: push(M_LN2); break;
    case 0xEE: push(0.0); break;
    case 0xF0: st(0) = expm1(st(0) * M_LN2); break;
    case 0xF1: st(1) = st(1) * log2(st(0)); pop(); break;
    case 0xF2: st(0) = tan(st(0)); push(1.0); c->fsw = 0; break;
    case 0xF3: st(1) = atan2(st(1), st(0)); pop(); break;
    case 0xF5: st(0) = remainder(st(0), st(1)); c->fsw = 0; break;  // C2 = 0: the reduction is complete
    case 0xF8: st(0) = fmod(st(0), st(1)); c->fsw = 0; break;
    case 0xFA: st(0) = sqrt(st(0)); break;
    case 0xFB: { double v = st(0); st(0) = sin(v); push(cos(v)); c->fsw = 0; break; }
    case 0xFC: st(0) = nearbyint(st(0)); break;
    case 0xFD: st(0) = st(0) * exp2(trunc(st(1))); break;
    case 0xFE: st(0) = sin(st(0)); c->fsw = 0; break;
    case 0xFF: st(0) = cos(st(0)); c->fsw = 0; break;
    default: fatal("x87 instruction %x", op);
  }
}
// Hook 1, on UnityPlayer's string reader right after it read the 4-byte length (eax): rsi+0x18 is the file reader
// {cursor, block start, block end, cacher, int block number, block size}. The last reads of every thread are kept; a length
// that cannot be true prints them, so the log shows where the reading position went wrong.
// The object that fills the blocks: its class (vtable as an offset in UnityPlayer.dll), its fields, and the text behind
// its pointers (two levels), where the file name is found.
static void dumpObject(const char* what, u64 p, int depth) {
  if (p < 0x10000 || (p & 7) || !greadable(p) || !greadable(p + 255)) return;
  const u64* q = (const u64*)p;
  char line[1200]; int k = 0;
  for (int i = 0; i < 16; i++) k += snprintf(line + k, sizeof line - k, " %llx", (unsigned long long)q[i]);
  char txt[257];
  for (int i = 0; i < 256; i++) { u8 b = ((const u8*)p)[i]; txt[i] = b >= 32 && b < 127 ? (char)b : '.'; }
  txt[256] = 0;
  rlog("cacher %s at %llx:%s", what, (unsigned long long)p, line);
  rlog("cacher %s text: %s", what, txt);
  if (depth <= 0) return;
  for (int i = 0; i < 16; i++) {
    char name[64]; snprintf(name, sizeof name, "%s.%x", what, i * 8);
    dumpObject(name, q[i], depth - 1);
  }
}

// A read command of UnityPlayer's AsyncReadManager: {path (string), ..., +0x28 buffer, +0x30 size, +0x38 offset, +0x40 status}
// (status 0 done, 1 pending, 2 failed). The block reader does not look at the status, so a failed read leaves old bytes
// in the buffer, which are then parsed as if they came from the file.
static void logCommand(const char* what, u64 cmd, long long got) {
  if (!greadable(cmd) || !greadable(cmd + 0x47)) return;
  const u64* q = (const u64*)cmd;
  u64 name = q[0] ? q[0] : cmd + 8;
  char path[300] = "?";
  if (greadable(name) && greadable(name + 299)) snprintf(path, sizeof path, "%s", (const char*)name);
  rlog("async read %s: %s offset %llu size %llu got %lld status %u buffer %llx error %u", what, path, (unsigned long long)q[7],
       (unsigned long long)q[6], got, *(const u32*)(cmd + 0x40), (unsigned long long)q[5], (unsigned)self()->err);
}

// The file read of UnityPlayer ends in a virtual call (probe 6, just before it: rcx the handler, r10 its class). The last
// call of every thread is kept, to name the function that returned too little.
static thread_local u64 g_lastRead[6];  // handler, class, function, rdx, r8, r9
static void logHandler() {
  const u64 base = Recomp::BASE + 0xb0000;
  if (!g_lastRead[0]) return;  // probe 6 is off (no debug.txt)
  rlog("read handler %llx class UnityPlayer+%llx function UnityPlayer+%llx args %llx %llx %llx", (unsigned long long)g_lastRead[0],
       (unsigned long long)(g_lastRead[1] - base), (unsigned long long)(g_lastRead[2] - base), (unsigned long long)g_lastRead[3],
       (unsigned long long)g_lastRead[4], (unsigned long long)g_lastRead[5]);
  // LocalFileSystem::Read (UnityPlayer+a610a0): rdx is the file {path at 0, HANDLE at +0x428}
  const u64 file = g_lastRead[3];
  if (g_lastRead[2] - base == 0xa610a0 && greadable(file) && greadable(file + 0x42f))
    rlog("read handler file: %.400s handle %llx", (const char*)file, (unsigned long long)*(const u64*)(file + 0x428));
  dumpObject("h", g_lastRead[0], 1);
}

// A block read of UnityPlayer that returns too little is not checked by its block reader, which then parses old bytes
// (crash "guest heap exhausted": the string length was "init"). Do the read again; if it still fails, clear the part
// that was not filled. Returns true when the guest has to go back and read again (Hook::skipTo).
static bool retryRead(u64 cmd, long long got, const char* what) {
  static thread_local u64 last;
  static thread_local int tries;
  if (!greadable(cmd) || !greadable(cmd + 0x47)) return false;
  const u64* q = (const u64*)cmd;
  u64 buf = q[5], want = q[6];
  if ((u64)got == want) {
    if (last == cmd) rlog("async read %s: complete after %d retries", what, tries);
    last = 0;
    return false;
  }
  if (last != cmd) {
    last = cmd;
    tries = 0;
    logCommand(what, cmd, got);
    logHandler();
    rt_dump_thread_reads("before short read");
  }
  if (tries < 3) {
    usleep(10000 * ++tries);
    return true;
  }
  last = 0;
  if (got >= 0 && (u64)got < want && want <= 0x1000000 && greadable(buf) && greadable(buf + want - 1)) {
    memset((void*)(buf + got), 0, want - got);
    rlog("async read %s: still short after 3 retries (got %lld of %llu), rest of the buffer cleared", what, got, (unsigned long long)want);
  }
  return false;
}

static void readerProbe(Ctx* c) {
  struct Read { u64 pos, cacher; u32 len; };
  static thread_local Read ring[64];
  static thread_local u32 n;
  const u64* r = (const u64*)(c->gpr[6] + 0x18);
  u64 cursor = r[0], start = r[1], cacher = r[3], size = r[5];
  u32 block = (u32)r[4], len = (u32)c->gpr[0];
  u64 pos = block * size + (cursor - start) - 4;  // where the length stands in the file
  ring[n++ % 64] = {pos, cacher, len};
  if (len < 0x1000000) return;
  rlog("reader: bad string length %x at file position %llu (block %u of %llu bytes, cacher %llx)", len, (unsigned long long)pos, block, (unsigned long long)size, (unsigned long long)cacher);
  for (u32 i = n > 64 ? n - 64 : 0; i < n; i++) {
    const Read& e = ring[i % 64];
    rlog("reader: pos %llu len %u cacher %llx", (unsigned long long)e.pos, e.len, (unsigned long long)e.cacher);
  }
  if (greadable(cacher)) rlog("cacher vtable: UnityPlayer+%llx", (unsigned long long)(*(const u64*)cacher - Recomp::BASE - 0xb0000));
  for (int i = 0; i < 2 && greadable(cacher) && greadable(cacher + 0x130); i++) {  // the two block buffers of the cacher
    rlog("cacher slot %d holds block %d", i, *(const int*)(cacher + 0x58 + i * 16));
    logCommand("slot", cacher + 0x70 + i * 0x60, -1);
  }
  u64 bytes = cursor - start;
  if (bytes > 65536 || !greadable(start) || !greadable(cursor)) return;
  std::string out = cfg.gameDir + "/crash_reader.bin";
  if (FILE* f = fopen(out.c_str(), "wb")) {
    fwrite((const void*)start, 1, bytes, f); fclose(f);
    rlog("reader: block written to %s", out.c_str());
  } else rlog("reader: cannot write %s", out.c_str());
}

void rt_emulate(Ctx* c, u32 id) {
  c->skip = 0;  // a hook sets it to go on at Hook::skipTo; the dispatcher leaves an old address in it
  switch (id) {
    case 1: readerProbe(c); break;
    case 2: logCommand("open failed (sync)", c->gpr[6], -1); break;
    case 3: c->skip = retryRead(c->gpr[6], (long long)c->gpr[0], "short (sync)"); break;
    case 4: logCommand("open failed (thread)", c->gpr[7], -1); break;
    case 5: c->skip = retryRead(c->gpr[7], (long long)c->gpr[0], "short (thread)"); break;
    case 6: {
      u64 cls = c->gpr[10], fn = greadable(cls + 0x18) ? *(const u64*)(cls + 0x18) : 0;
      u64 v[6] = {c->gpr[1], cls, fn, c->gpr[2], c->gpr[8], c->gpr[9]};
      memcpy(g_lastRead, v, sizeof v);
      break;
    }
    case 0xF001: cpuid(c); break;
    case 0xF002: c->gpr[4] -= 8; *(u64*)c->gpr[4] = 0x202 | t_idBit; break;                       // pushfq: IF and bit 1, no arithmetic flags
    case 0xF003: t_idBit = *(u64*)c->gpr[4] & 0x200000; c->gpr[4] += 8; break;                    // popfq
    default: fatal("unknown emulated instruction %x", id);
  }
}
