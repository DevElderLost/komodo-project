"""Differential test: run every distinct instruction form used by the game on an emulated x86-64 CPU
and its translation on an emulated ARM64 CPU, with random state, and compare registers, memory and flags.
usage: fuzz.py <exe> <dll> [rounds]"""
import os, sys, ctypes as C, random, struct, collections
from unicorn import *
from unicorn.x86_const import *
from unicorn.arm64_const import *
from capstone import *
from capstone.x86 import *
L = C.CDLL(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'build', 'pc', 'Release', 'recompdll.dll'))
L.rc_ptr.restype = C.c_void_p
assert L.rc_load(sys.argv[1].encode(), sys.argv[2].encode())
rounds = int(sys.argv[3]) if len(sys.argv) > 3 else 12
nmap = L.rc_info(1)
m = (C.c_uint32 * (nmap * 2)).from_address(L.rc_ptr(1))
img = C.string_at(L.rc_ptr(2), 0x1100000)
BASE, DATA, CODE, CTX = 0x140000000, 0x20000000, 0x10000000, 0x30000000
DS = 0x10000
md = Cs(CS_ARCH_X86, CS_MODE_64); md.detail = True
forms = {}
for i in range(nmap):
    r = m[2 * i]
    if r >= 0x1f00000: continue
    b = img[r:r + 15]
    x = next(md.disasm(b, BASE + r), None)
    if not x or x.group(CS_GRP_JUMP) or x.group(CS_GRP_CALL) or x.group(CS_GRP_RET) or x.mnemonic in ('int3', 'int', 'cpuid', 'xgetbv', 'ldmxcsr', 'stmxcsr', 'pushfq', 'popfq', 'cli', 'hlt', 'in', 'out', 'pause'): continue
    key = (x.mnemonic,) + tuple((o.type, o.size, (x.reg_name(o.reg) if o.type == X86_OP_REG else (o.mem.base != 0, o.mem.index != 0, o.mem.scale, o.mem.base == X86_REG_RIP, (o.mem.disp > 255) + (o.mem.disp < 0)) if o.type == X86_OP_MEM else (o.imm if o.size == 1 else o.imm < 0))) for o in x.operands)
    if key not in forms: forms[key] = (r, bytes(x.bytes), x)
print('distinct forms', len(forms))
if len(sys.argv) > 4: forms = {k: v for k, v in forms.items() if v[2].mnemonic in sys.argv[4].split(',')}
GX = [UC_X86_REG_RAX, UC_X86_REG_RCX, UC_X86_REG_RDX, UC_X86_REG_RBX, UC_X86_REG_RSP, UC_X86_REG_RBP, UC_X86_REG_RSI, UC_X86_REG_RDI] + [UC_X86_REG_R8 + i for i in range(8)]
XX = [UC_X86_REG_XMM0 + i for i in range(16)]
GA = [UC_ARM64_REG_X0 + i for i in range(16)]
VA = [UC_ARM64_REG_V0 + i for i in range(16)]
X = Uc(UC_ARCH_X86, UC_MODE_64); A = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
for u in (X, A):
    u.mem_map(DATA, DS); u.mem_map(BASE, 0x1100000); u.mem_write(BASE, img)
    u.mem_map(CODE, 0x10000)
A.mem_map(CTX, 0x1000)
A.reg_write(UC_ARM64_REG_CPACR_EL1, 3 << 20)
rnd = random.Random(1)
F32 = [0.0, -0.0, 1.0, -1.0, 0.5, 2.5, -2.5, 1e9, 3e9, -3e9, 1e20, float('inf'), float('-inf'), float('nan'), 3.14159, 1e-20, 255.0, 256.5]
def rxmm():
    k = rnd.randrange(4)
    if k == 0: return rnd.getrandbits(128)
    if k == 1: return int.from_bytes(struct.pack('<4f', *[rnd.choice(F32) for _ in range(4)]), 'little')
    if k == 2: return int.from_bytes(struct.pack('<2d', *[rnd.choice(F32) for _ in range(2)]), 'little')
    return int.from_bytes(struct.pack('<4i', *[rnd.randrange(-300, 300) for _ in range(4)]), 'little')
def rgpr():
    k = rnd.randrange(5)
    if k == 0: return rnd.getrandbits(64)
    if k == 1: return rnd.randrange(0, 70)
    if k == 2: return rnd.choice([0, 1, 0x7f, 0x80, 0xff, 0x7fff, 0x8000, 0xffff, 0x7fffffff, 0x80000000, 0xffffffff, 1 << 63, (1 << 63) - 1, (1 << 64) - 1])
    if k == 3: return rnd.getrandbits(32)
    return (-rnd.randrange(1, 70)) & (2**64 - 1)
def isnan32(v): return (v & 0x7f800000) == 0x7f800000 and v & 0x7fffff
def isnan64(v): return (v >> 52 & 0x7ff) == 0x7ff and v & ((1 << 52) - 1)
def veq(a, b):
    if a == b: return True
    ok = all((a >> s & 0xffffffff) == (b >> s & 0xffffffff) or (isnan32(a >> s & 0xffffffff) and isnan32(b >> s & 0xffffffff)) for s in (0, 32, 64, 96))
    return ok or all((a >> s & (2**64 - 1)) == (b >> s & (2**64 - 1)) or (isnan64(a >> s & (2**64 - 1)) and isnan64(b >> s & (2**64 - 1))) for s in (0, 64))
FL = [(1, 0), (2, 6), (4, 7), (8, 11), (16, 2)]
out = (C.c_uint32 * 512)()
bad = collections.OrderedDict(); unsup = collections.Counter(); ran = 0; skip = collections.Counter()
def setmem(d):
    for u in (X, A): u.mem_write(DATA, d)
for key, (rva, bs, x) in forms.items():
    for live in ((0, 31) if x.mnemonic not in () else (0,)):
        kind, ln, wr = C.c_int(0), C.c_int(), C.c_uint32()
        mask = live
        n = L.rc_single(bs, len(bs), rva, mask, out, 512, C.byref(kind), C.byref(ln), C.byref(wr))
        if n < 0 and live:
            # parity is only modelled after fp compares
            mask = 15; kind.value = 0
            n = L.rc_single(bs, len(bs), rva, mask, out, 512, C.byref(kind), C.byref(ln), C.byref(wr))
            if n < 0 and 'cl' in x.op_str: mask = 7; kind.value = 0; n = L.rc_single(bs, len(bs), rva, mask, out, 512, C.byref(kind), C.byref(ln), C.byref(wr))
        if n < 0: unsup[(x.mnemonic + ' ' + x.op_str.split(',')[0], live)] += 1; continue
        code = bytes(out)[:n * 4]
        A.mem_write(CODE, code + b'\x1f\x20\x03\xd5' * 2); A.ctl_remove_cache(CODE, CODE + 0x1000)
        for _ in range(rounds):
            g = [rgpr() for _ in range(16)]; v = [rxmm() for _ in range(16)]
            g[4] = DATA + 0x8000
            d = bytearray(rnd.randbytes(DS));
            memop = None
            for o in x.operands:
                if o.type == X86_OP_MEM: memop = o
            names = {'rax':0,'rcx':1,'rdx':2,'rbx':3,'rsp':4,'rbp':5,'rsi':6,'rdi':7, **{'r%d' % i: i for i in range(8, 16)}}
            if x.mnemonic.startswith('rep') or x.mnemonic.split()[-1] in ('stosb','stosw','stosd','stosq','movsb','movsw','movsq'):
                g[7] = DATA + 0x4000; g[6] = DATA + 0x2000; g[1] = rnd.randrange(0, 100)
            elif memop and memop.mem.base != X86_REG_RIP and memop.mem.segment == 0:
                mo = memop.mem; bn = names.get(x.reg_name(mo.base)) if mo.base else None; ix = names.get(x.reg_name(mo.index)) if mo.index else None
                if ix is not None and ix != bn: g[ix] = rnd.randrange(0, 256)
                if bn is None: skip['absolute'] += 1; continue
                off = (g[ix] * mo.scale if ix is not None and ix != bn else 0) + mo.disp
                if x.mnemonic in ('bt', 'bts', 'btr', 'btc') and x.operands[1].type == X86_OP_REG:
                    bi = names.get(x.reg_name(x.operands[1].reg).replace('e', 'r') if not x.reg_name(x.operands[1].reg).endswith('d') else x.reg_name(x.operands[1].reg)[:-1])
                    if bi is not None and bi != bn: g[bi] = rnd.randrange(0, 200)
                if ix == bn: skip['base=index'] += 1; continue
                if bn == 4 and not -0x7000 < off < 0x7000: skip['far rsp'] += 1; continue
                g[bn] = (DATA + (0x8000 if bn == 4 else 0x6000 + 16 * rnd.randrange(64)) - (0 if bn == 4 else off)) & (2**64 - 1)
                a0 = (g[bn] + off) & (2**64 - 1)
                if memop.size in (4, 8, 16) and rnd.random() < .6 and ('s' in x.mnemonic[-2:] or 'd' in x.mnemonic[-1:]): d[a0 - DATA:a0 - DATA + 16] = rxmm().to_bytes(16, 'little')
            elif memop and memop.mem.segment: skip['segment'] += 1; continue
            if x.mnemonic in ('div', 'idiv'):
                sz = x.operands[0].size
                if sz == 8 and x.mnemonic == 'div' and rnd.random() < .5: g[2] = rnd.randrange(0, 5)
                elif x.mnemonic == 'idiv': g[2] = (2**64 - 1 if g[0] >> (sz * 8 - 1) & 1 else 0) if sz != 4 else (0xffffffff if g[0] >> 31 & 1 else 0)
                else: g[2] = 0
                if sz == 1: g[0] = rnd.randrange(0, 200)
            if x.mnemonic in ('div', 'idiv'):  # inputs that raise #DE on x86 are not comparable
                o = x.operands[0]; sz = o.size; w = 8 * sz; M = (1 << w) - 1
                if o.type == X86_OP_REG:
                    rn = {UC: i for i, UC in enumerate(GX)}; nm = x.reg_name(o.reg)
                    for i, q in enumerate(g): X.reg_write(GX[i], q)
                    dv = X.reg_read(o.reg) & M if False else None
                    base = {'al':0,'cl':1,'dl':2,'bl':3,'spl':4,'bpl':5,'sil':6,'dil':7,'ax':0,'cx':1,'dx':2,'bx':3,'sp':4,'bp':5,'si':6,'di':7}
                    k = nm.rstrip('dwb') if nm[0] == 'r' and nm[1].isdigit() else nm
                    ri = names.get(k, names.get('r' + nm[1:] if nm[0] == 'e' else nm, base.get(nm)))
                    dv = g[ri] & M
                else: dv = int.from_bytes(d[a0 - DATA:a0 - DATA + sz], 'little') if memop.mem.base != X86_REG_RIP else 1
                num = (g[0] & 0xffff) if sz == 1 else (g[2] & M) << w | (g[0] & M); nb = 16 if sz == 1 else 2 * w
                if x.mnemonic == 'idiv':
                    dv -= (dv >> (w - 1)) << w; num -= (num >> (nb - 1)) << nb
                    if dv == 0 or not -(1 << (w - 1)) <= int(abs(num) // abs(dv)) * (1 if (num < 0) == (dv < 0) else -1) < (1 << (w - 1)): skip['#DE'] += 1; continue
                elif dv == 0 or num // dv > M: skip['#DE'] += 1; continue
            f = 2; nz = 0; cf, zf, sf, of = [rnd.getrandbits(1) for _ in range(4)]
            f |= cf | zf << 6 | sf << 7 | of << 11
            nz = sf << 31 | zf << 30 | (1 - cf) << 29 | of << 28
            setmem(bytes(d))
            for i in range(16):
                X.reg_write(GX[i], g[i]); A.reg_write(GA[i], g[i]); X.reg_write(XX[i], v[i]); A.reg_write(VA[i], v[i])
            X.reg_write(UC_X86_REG_EFLAGS, f); A.reg_write(UC_ARM64_REG_NZCV, nz)
            A.reg_write(UC_ARM64_REG_X25, BASE); A.reg_write(UC_ARM64_REG_X28, CTX); A.reg_write(UC_ARM64_REG_SP, CTX + 0x800)
            rip = BASE + rva
            try: X.emu_start(rip, rip + len(bs))
            except UcError as e: skip['x86 fault'] += 1; X.mem_write(BASE, img) if memop and memop.mem.base == X86_REG_RIP else None; continue
            err = None
            try: A.emu_start(CODE, CODE + len(code), count=20000)
            except UcError as e: err = 'arm fault ' + str(e)
            ran += 1
            if not err:
                undefined = ()
                for i in range(16):
                    p, q = X.reg_read(GX[i]), A.reg_read(GA[i])
                    if p != q: err = 'r%d x86=%x arm=%x in=%x' % (i, p, q, g[i]); break
                    p, q = X.reg_read(XX[i]), A.reg_read(VA[i])
                    if not veq(p, q): err = 'xmm%d x86=%032x arm=%032x in=%032x' % (i, p, q, v[i]); break
                if not err and memop and X.mem_read(DATA, DS) != A.mem_read(DATA, DS) : err = 'memory'
                if not err and memop and memop.mem.base == X86_REG_RIP:
                    t = (rip + len(bs) + memop.mem.disp) & ~15
                    if X.mem_read(t, 64) != A.mem_read(t, 64): err = 'image memory'
                    X.mem_write(t, img[t - BASE:t - BASE + 64]); A.mem_write(t, img[t - BASE:t - BASE + 64])
                if not err and live:
                    e, z = X.reg_read(UC_X86_REG_EFLAGS), A.reg_read(UC_ARM64_REG_NZCV) & 0xffffffff
                    N, Z, Cc, V = z >> 31 & 1, z >> 30 & 1, z >> 29 & 1, z >> 28 & 1
                    if kind.value == 0: got = {1: 1 - Cc, 2: Z, 4: N, 8: V}
                    else: got = {1: int(N != V), 2: int(Z or V), 16: V}
                    mn = x.mnemonic.split()[-1]; chk = mask
                    if mn in ('mul', 'imul'): chk &= 9
                    if mn in ('div', 'idiv'): chk = 0
                    if mn in ('bt', 'bts', 'btr', 'btc'): chk &= 3
                    if mn in ('bsr', 'bsf'): chk &= 2
                    if mn in ('lzcnt', 'tzcnt'): chk &= 3
                    if mn in ('shl', 'shr', 'sar', 'rol', 'ror', 'sal'):
                        if not (x.operands[1].type == X86_OP_IMM and x.operands[1].imm == 1): chk &= ~8
                    for bit, pos in FL:
                        if chk & bit and bit in got and got[bit] != (e >> pos & 1): err = 'flag bit %d x86=%d arm=%d (kind %d)' % (bit, e >> pos & 1, got[bit], kind.value); break
            if err:
                k2 = x.mnemonic + ' ' + x.op_str
                if k2 not in bad: bad[k2] = (hex(rva), live, err)
                break
print('comparisons', ran, 'failing forms', len(bad), 'unsupported', sum(unsup.values()), 'skipped', dict(skip))
by = collections.defaultdict(list)
for k, v in bad.items(): by[k.split(' ')[0] if not k.startswith(('lock', 'rep')) else ' '.join(k.split(' ')[:2])].append((k, v))
for k, v in sorted(by.items(), key=lambda t: -len(t[1])): print(k, len(v), v[:2])
print(unsup.most_common(60))
