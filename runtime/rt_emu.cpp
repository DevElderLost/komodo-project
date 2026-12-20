// Instructions the translator hands to the runtime. Registers are in Ctx (gpr[0..15] = rax, rcx, rdx, rbx, rsp, rbp, rsi, rdi, r8..r15).
#include "rt.h"
#include <cstring>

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
void rt_emulate(Ctx* c, u32 id) {
  switch (id) {
    case 0xF001: cpuid(c); break;
    case 0xF002: c->gpr[4] -= 8; *(u64*)c->gpr[4] = 0x202 | t_idBit; break;                       // pushfq: IF and bit 1, no arithmetic flags
    case 0xF003: t_idBit = *(u64*)c->gpr[4] & 0x200000; c->gpr[4] += 8; break;                    // popfq
    default: fatal("unknown emulated instruction %x", id);
  }
}
