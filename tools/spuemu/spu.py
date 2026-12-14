# Minimal SPU interpreter for tracing job recordings (exact-ish RZ float semantics).
import struct, sys
M32 = 0xFFFFFFFF
M128 = (1 << 128) - 1
OPC = [('stop',11,0x0),('lnop',11,0x1),('sync',11,0x2),('dsync',11,0x3),('mfspr',11,0xC),('rdch',11,0xD),('rchcnt',11,0xF),
('sf',11,0x40),('or',11,0x41),('bg',11,0x42),('sfh',11,0x48),('nor',11,0x49),('absdb',11,0x53),('rot',11,0x58),('rotm',11,0x59),
('rotma',11,0x5A),('shl',11,0x5B),('roth',11,0x5C),('rothm',11,0x5D),('rotmah',11,0x5E),('shlh',11,0x5F),('roti',11,0x78),
('rotmi',11,0x79),('rotmai',11,0x7A),('shli',11,0x7B),('rothi',11,0x7C),('rothmi',11,0x7D),('rotmahi',11,0x7E),('shlhi',11,0x7F),
('a',11,0xC0),('and',11,0xC1),('cg',11,0xC2),('ah',11,0xC8),('nand',11,0xC9),('avgb',11,0xD3),('mtspr',11,0x10C),('wrch',11,0x10D),
('biz',11,0x128),('binz',11,0x129),('bihz',11,0x12A),('bihnz',11,0x12B),('stopd',11,0x140),('stqx',11,0x144),('bi',11,0x1A8),
('bisl',11,0x1A9),('iret',11,0x1AA),('bisled',11,0x1AB),('hbr',11,0x1AC),('gb',11,0x1B0),('gbh',11,0x1B1),('gbb',11,0x1B2),
('fsm',11,0x1B4),('fsmh',11,0x1B5),('fsmb',11,0x1B6),('frest',11,0x1B8),('frsqest',11,0x1B9),('lqx',11,0x1C4),('rotqbybi',11,0x1CC),
('rotqmbybi',11,0x1CD),('shlqbybi',11,0x1CF),('cbx',11,0x1D4),('chx',11,0x1D5),('cwx',11,0x1D6),('cdx',11,0x1D7),('rotqbi',11,0x1D8),
('rotqmbi',11,0x1D9),('shlqbi',11,0x1DB),('rotqby',11,0x1DC),('rotqmby',11,0x1DD),('shlqby',11,0x1DF),('orx',11,0x1F0),('cbd',11,0x1F4),
('chd',11,0x1F5),('cwd',11,0x1F6),('cdd',11,0x1F7),('rotqbii',11,0x1F8),('rotqmbii',11,0x1F9),('shlqbii',11,0x1FB),('rotqbyi',11,0x1FC),
('rotqmbyi',11,0x1FD),('shlqbyi',11,0x1FF),('nop',11,0x201),('cgt',11,0x240),('xor',11,0x241),('cgth',11,0x248),('eqv',11,0x249),
('cgtb',11,0x250),('sumb',11,0x253),('hgt',11,0x258),('clz',11,0x2A5),('xswd',11,0x2A6),('xshw',11,0x2AE),('cntb',11,0x2B4),
('xsbh',11,0x2B6),('clgt',11,0x2C0),('andc',11,0x2C1),('fcgt',11,0x2C2),('dfcgt',11,0x2C3),('fa',11,0x2C4),('fs',11,0x2C5),
('fm',11,0x2C6),('clgth',11,0x2C8),('orc',11,0x2C9),('fcmgt',11,0x2CA),('dfcmgt',11,0x2CB),('dfa',11,0x2CC),('dfs',11,0x2CD),
('dfm',11,0x2CE),('clgtb',11,0x2D0),('hlgt',11,0x2D8),('dfma',11,0x35C),('dfms',11,0x35D),('dfnms',11,0x35E),('dfnma',11,0x35F),
('ceq',11,0x3C0),('mpyhhu',11,0x3CE),('addx',11,0x340),('sfx',11,0x341),('cgx',11,0x342),('bgx',11,0x343),('mpyhha',11,0x346),
('mpyhhau',11,0x34E),('fscrrd',11,0x398),('fesd',11,0x3B8),('frds',11,0x3B9),('fscrwr',11,0x3BA),('dftsv',11,0x3BF),('fceq',11,0x3C2),
('dfceq',11,0x3C3),('mpy',11,0x3C4),('mpyh',11,0x3C5),('mpyhh',11,0x3C6),('mpys',11,0x3C7),('ceqh',11,0x3C8),('fcmeq',11,0x3CA),
('dfcmeq',11,0x3CB),('mpyu',11,0x3CC),('ceqb',11,0x3D0),('fi',11,0x3D4),('heq',11,0x3D8),('cflts',10,0x1D8),('cfltu',10,0x1D9),
('csflt',10,0x1DA),('cuflt',10,0x1DB),('brz',9,0x40),('stqa',9,0x41),('brnz',9,0x42),('brhz',9,0x44),('brhnz',9,0x46),('stqr',9,0x47),
('bra',9,0x60),('lqa',9,0x61),('brasl',9,0x62),('br',9,0x64),('fsmbi',9,0x65),('brsl',9,0x66),('lqr',9,0x67),('il',9,0x81),
('ilhu',9,0x82),('ilh',9,0x83),('iohl',9,0xC1),('ori',8,0x4),('orhi',8,0x5),('orbi',8,0x6),('sfi',8,0xC),('sfhi',8,0xD),('andi',8,0x14),
('andhi',8,0x15),('andbi',8,0x16),('ai',8,0x1C),('ahi',8,0x1D),('stqd',8,0x24),('lqd',8,0x34),('xori',8,0x44),('xorhi',8,0x45),
('xorbi',8,0x46),('cgti',8,0x4C),('cgthi',8,0x4D),('cgtbi',8,0x4E),('hgti',8,0x4F),('clgti',8,0x5C),('clgthi',8,0x5D),('clgtbi',8,0x5E),
('hlgti',8,0x5F),('mpyi',8,0x74),('mpyui',8,0x75),('ceqi',8,0x7C),('ceqhi',8,0x7D),('ceqbi',8,0x7E),('heqi',8,0x7F),('hbra',7,0x8),
('hbrr',7,0x9),('ila',7,0x21),('selb',4,0x8),('shufb',4,0xB),('mpya',4,0xC),('fnms',4,0xD),('fma',4,0xE),('fms',4,0xF)]
TAB = {}
for n, w, v in OPC: TAB[(w, v)] = (n, w)
WIDTHS = (11, 10, 9, 8, 7, 4)
_dcache = {}
def decode(i):
    for w in WIDTHS:
        k = (w, i >> (32 - w))
        if k in TAB: return TAB[k]
    return (None, 0)

def sx(v, b): v &= (1 << b) - 1; return v - (1 << b) if v >> (b - 1) else v
def W(v): return [(v >> 96) & M32, (v >> 64) & M32, (v >> 32) & M32, v & M32]
def FW(w): return ((w[0] & M32) << 96) | ((w[1] & M32) << 64) | ((w[2] & M32) << 32) | (w[3] & M32)
def H(v): return [(v >> (112 - 16 * i)) & 0xFFFF for i in range(8)]
def FH(h): r = 0; [r := (r << 16) | (x & 0xFFFF) for x in h]; return r
def B(v): return list(v.to_bytes(16, 'big'))
def FB(b): return int.from_bytes(bytes(x & 0xFF for x in b), 'big')
def splat(x): x &= M32; return FW([x, x, x, x])

# ---- exact SPU single precision ----
def f_in(b):
    e = (b >> 23) & 255
    if e == 0: return (0, 0)
    n = (b & 0x7FFFFF) | 0x800000
    return (-n if b >> 31 else n, e - 150)
def f_out(n, e, negzero=False):
    if n == 0: return 0x80000000 if negzero else 0
    s = 0x80000000 if n < 0 else 0; n = abs(n)
    L = n.bit_length(); sh = L - 24
    if sh > 0: n >>= sh
    else: n <<= -sh
    e += sh; be = e + 150
    if be < 1: return 0
    if be > 255: return s | 0x7FFFFFFF
    return s | (be << 23) | (n & 0x7FFFFF)
def f_add(x, y):
    (a, ea), (b, eb) = x, y
    if a == 0: return (b, eb)
    if b == 0: return (a, ea)
    m = min(ea, eb); return ((a << (ea - m)) + (b << (eb - m)), m)
def f_mul(x, y): return (x[0] * y[0], x[1] + y[1])
def fneg(x): return (-x[0], x[1])
def fop(kind, a, b, c=None):
    A, Bv = f_in(a), f_in(b)
    if kind == 'fa': n, e = f_add(A, Bv)
    elif kind == 'fs': n, e = f_add(A, fneg(Bv))
    elif kind == 'fm': n, e = f_mul(A, Bv)
    else:
        C = f_in(c); p = f_mul(A, Bv)
        if kind == 'fma': n, e = f_add(p, C)
        elif kind == 'fms': n, e = f_add(p, fneg(C))
        else: n, e = f_add(fneg(p), C)   # fnms: c - a*b
    return f_out(n, e)
def fval(b):  # for compares: exact rational ordering via (n,e)
    n, e = f_in(b); return n * (2.0 ** e) if abs(e) < 900 else 0.0
def fcmp_key(b):
    n, e = f_in(b)
    if n == 0: return (0, 0)
    return (n, e)
def fgt(a, b):
    x, y = f_in(a), f_in(b)
    n, e = f_add(x, fneg(y)); return n > 0
def fmag(b): return b & 0x7FFFFFFF
FREST = [0x7FFBE0,0x7F87A6,0x70EF72,0x708B40,0x638B12,0x633AEA,0x5792C4,0x574AA0,0x4CCA7E,0x4C9262,0x430A44,0x42D62A,0x3A2E12,0x39FDFA,0x3215E4,0x31F1D2,
0x2AA9BE,0x2A85AC,0x23D59A,0x23BD8E,0x1D8576,0x1D8576,0x17AD5A,0x17AD5A,0x124543,0x124543,0x0D392D,0x0D392D,0x08851A,0x08851A,0x041D07,0x041D07]
FRSQ = [0x350160,0x34E954,0x2F993D,0x2F993D,0x2AA523,0x2AA523,0x26190D,0x26190D,0x21E4F9,0x21E4F9,0x1E00E9,0x1E00E9,0x1A5CD9,0x1A5CD9,0x16F8CB,0x16F8CB,
0x13CCC0,0x13CCC0,0x10CCB3,0x10CCB3,0x0E00AA,0x0E00AA,0x0B58A1,0x0B58A1,0x08D498,0x08D498,0x067491,0x067491,0x043089,0x043089,0x020C83,0x020C83,
0x7FFDF4,0x7FD1DE,0x7859C8,0x783DBA,0x71559C,0x71559C,0x6AE57C,0x6AE57C,0x64F561,0x64F561,0x5F7149,0x5F7149,0x5A4D33,0x5A4D33,0x55811F,0x55811F,
0x51050F,0x51050F,0x4CC8FE,0x4CC8FE,0x48D0F0,0x48D0F0,0x4510E4,0x4510E4,0x4180D7,0x4180D7,0x3E24CC,0x3E24CC,0x3AF4C3,0x3AF4C3,0x37E8BA,0x37E8BA]
def frest(b):
    s = b & 0x80000000; e = (b >> 23) & 255; i = (b >> 18) & 31
    re = 255 if e == 0 else (0 if e >= 253 else 253 - e)
    return s | (re << 23) | (FREST[i] & 0x7FFFFF)
def frsqest(b):
    e = (b >> 23) & 255; i = (b >> 18) & 63
    re = 0xFF if e == 0 else (190 - (e + 1) // 2)
    return (re << 23) | (FRSQ[i] & 0x7FFFFF)
def fi(a, est):
    s = est & 0x80000000; e = (est >> 23) & 255; base = (est >> 10) & 0x1FFF; step = est & 0x3FF; y = a & 0x7FFFF
    if e == 0: return 0
    m = (((1 << 13) | base) << 19) - step * y
    if m < (1 << 32):
        m <<= 1; e -= 1
        if e == 0: return 0
    return s | (e << 23) | ((m >> 9) & 0x7FFFFF)
def cflts(b, sc):  # float -> s32 with scale 2^(173-i8)... handled by caller
    n, e = f_in(b); e += sc
    if n == 0: return 0
    v = (abs(n) << e) if e >= 0 else (abs(n) >> -e)
    v = -v if n < 0 else v
    return max(-0x80000000, min(0x7FFFFFFF, v)) & M32
def cfltu(b, sc):
    n, e = f_in(b); e += sc
    if n <= 0: return 0
    v = (n << e) if e >= 0 else (n >> -e)
    return min(M32, v)
def csflt(x, sc):
    x = sx(x, 32); return f_out(x, -sc)
def cuflt(x, sc): return f_out(x & M32, -sc)

class Stop(Exception): pass

class SPU:
    def __init__(s, ls, gpr, pc):
        s.ls = bytearray(ls); s.r = [FW(list(struct.unpack('<4I', g))) for g in gpr]; s.pc = pc
        s.on_chan = None; s.on_call = None; s.trace = None; s.steps = 0
    def lq(s, a): a &= 0x3FFF0; return int.from_bytes(s.ls[a:a + 16], 'big')
    def sq(s, a, v): a &= 0x3FFF0; s.ls[a:a + 16] = (v & M128).to_bytes(16, 'big')
    def pref(s, r): return (s.r[r] >> 96) & M32
    def run(s, stop_pc, maxsteps=50_000_000):
        while s.steps < maxsteps:
            if s.pc == stop_pc: return
            s.step()
        raise Stop('maxsteps')
    def step(s):
        pc = s.pc; i = struct.unpack_from('>I', s.ls, pc)[0]
        d = _dcache.get(i)
        if d is None: d = decode(i); _dcache[i] = d
        n, w = d
        if n is None: raise Stop('bad insn %08X at %X' % (i, pc))
        if s.trace: s.trace(s, pc, n, i)
        s.steps += 1; s.pc = (pc + 4) & 0x3FFFC
        r = s.r
        if w == 4:
            rt, rb, ra, rc = (i >> 21) & 127, (i >> 14) & 127, (i >> 7) & 127, i & 127
            A, Bq, C = r[ra], r[rb], r[rc]
            if n == 'selb': r[rt] = (Bq & C) | (A & ~C & M128)
            elif n == 'shufb':
                ab = A.to_bytes(16, 'big') + Bq.to_bytes(16, 'big'); cb = C.to_bytes(16, 'big'); o = bytearray(16)
                for k in range(16):
                    x = cb[k]
                    if x & 0x80: o[k] = 0 if (x & 0xE0) == 0x80 else (0xFF if (x & 0xE0) == 0xC0 else 0x80)
                    else: o[k] = ab[x & 31]
                r[rt] = int.from_bytes(o, 'big')
            elif n == 'mpya':
                a_, b_, c_ = W(A), W(Bq), W(C)
                r[rt] = FW([sx(a_[k], 16) * sx(b_[k], 16) + c_[k] for k in range(4)])
            else:
                a_, b_, c_ = W(A), W(Bq), W(C)
                r[rt] = FW([fop(n, a_[k], b_[k], c_[k]) for k in range(4)])
            return
        rt, ra, rb = i & 127, (i >> 7) & 127, (i >> 14) & 127
        if w == 11:
            getattr(s, 'op_' + n, s.op_unk)(n, rt, ra, rb, i)
        elif w == 10:
            i8 = (i >> 14) & 0xFF; a_ = W(r[ra])
            if n == 'cflts': r[rt] = FW([cflts(x, 173 - i8) for x in a_])
            elif n == 'cfltu': r[rt] = FW([cfltu(x, 173 - i8) for x in a_])
            elif n == 'csflt': r[rt] = FW([csflt(x, 155 - i8) for x in a_])
            elif n == 'cuflt': r[rt] = FW([cuflt(x, 155 - i8) for x in a_])
        elif w == 9:
            i16 = (i >> 7) & 0xFFFF; rt = i & 127
            if n == 'il': r[rt] = splat(sx(i16, 16))
            elif n == 'ilhu': r[rt] = splat(i16 << 16)
            elif n == 'ilh': r[rt] = FH([i16] * 8)
            elif n == 'iohl': r[rt] = FW([x | i16 for x in W(r[rt])])
            elif n == 'fsmbi': r[rt] = FB([0xFF if (i16 >> (15 - k)) & 1 else 0 for k in range(16)])
            elif n == 'lqr': r[rt] = s.lq(pc + (sx(i16, 16) << 2))
            elif n == 'stqr': s.sq(pc + (sx(i16, 16) << 2), r[rt])
            elif n == 'lqa': r[rt] = s.lq(sx(i16, 16) << 2)
            elif n == 'stqa': s.sq(sx(i16, 16) << 2, r[rt])
            else:
                tgt = (pc + (sx(i16, 16) << 2)) & 0x3FFFC
                if n in ('bra', 'brasl'): tgt = (sx(i16, 16) << 2) & 0x3FFFC
                p = s.pref(rt)
                if n in ('br', 'bra'): s.pc = tgt
                elif n in ('brsl', 'brasl'):
                    r[rt] = FW([(pc + 4) & 0x3FFFC, 0, 0, 0]); s.pc = tgt
                    if s.on_call: s.on_call(s, pc, tgt)
                elif n == 'brz': s.pc = tgt if p == 0 else s.pc
                elif n == 'brnz': s.pc = tgt if p != 0 else s.pc
                elif n == 'brhz': s.pc = tgt if (p & 0xFFFF) == 0 else s.pc
                elif n == 'brhnz': s.pc = tgt if (p & 0xFFFF) != 0 else s.pc
                else: raise Stop(n)
        elif w == 8:
            i10 = sx((i >> 14) & 0x3FF, 10); a_ = r[ra]
            if n in ('lqd', 'stqd'):
                ad = (s.pref(ra) + (i10 << 4)) & 0x3FFF0
                if n == 'lqd': r[rt] = s.lq(ad)
                else: s.sq(ad, r[rt])
                return
            aw = W(a_); im = i10 & M32
            if n == 'ai': r[rt] = FW([x + im for x in aw])
            elif n == 'ahi': r[rt] = FH([x + i10 for x in H(a_)])
            elif n == 'sfi': r[rt] = FW([im - x for x in aw])
            elif n == 'sfhi': r[rt] = FH([i10 - x for x in H(a_)])
            elif n == 'andi': r[rt] = FW([x & im for x in aw])
            elif n == 'andhi': r[rt] = FH([x & i10 for x in H(a_)])
            elif n == 'andbi': r[rt] = FB([x & i10 for x in B(a_)])
            elif n == 'ori': r[rt] = FW([x | im for x in aw])
            elif n == 'orhi': r[rt] = FH([x | (i10 & 0xFFFF) for x in H(a_)])
            elif n == 'orbi': r[rt] = FB([x | (i10 & 0xFF) for x in B(a_)])
            elif n == 'xori': r[rt] = FW([x ^ im for x in aw])
            elif n == 'xorhi': r[rt] = FH([x ^ (i10 & 0xFFFF) for x in H(a_)])
            elif n == 'xorbi': r[rt] = FB([x ^ (i10 & 0xFF) for x in B(a_)])
            elif n == 'ceqi': r[rt] = FW([M32 if x == im else 0 for x in aw])
            elif n == 'ceqhi': r[rt] = FH([0xFFFF if x == (i10 & 0xFFFF) else 0 for x in H(a_)])
            elif n == 'ceqbi': r[rt] = FB([0xFF if x == (i10 & 0xFF) else 0 for x in B(a_)])
            elif n == 'cgti': r[rt] = FW([M32 if sx(x, 32) > i10 else 0 for x in aw])
            elif n == 'cgthi': r[rt] = FH([0xFFFF if sx(x, 16) > i10 else 0 for x in H(a_)])
            elif n == 'cgtbi': r[rt] = FB([0xFF if sx(x, 8) > sx(i10, 8) else 0 for x in B(a_)])
            elif n == 'clgti': r[rt] = FW([M32 if x > im else 0 for x in aw])
            elif n == 'clgthi': r[rt] = FH([0xFFFF if x > (i10 & 0xFFFF) else 0 for x in H(a_)])
            elif n == 'clgtbi': r[rt] = FB([0xFF if x > (i10 & 0xFF) else 0 for x in B(a_)])
            elif n == 'mpyi': r[rt] = FW([sx(x, 16) * i10 for x in aw])
            elif n == 'mpyui': r[rt] = FW([(x & 0xFFFF) * (i10 & 0xFFFF) for x in aw])
            elif n in ('hgti', 'hlgti', 'heqi'): pass
            else: raise Stop('w8 ' + n)
        elif w == 7:
            i18 = (i >> 7) & 0x3FFFF; rt = i & 127
            if n == 'ila': r[rt] = splat(i18)
            # hbra/hbrr: hints, ignore
    def op_unk(s, n, rt, ra, rb, i): raise Stop('unimpl ' + n)
    def _w2(s, rt, ra, rb, f): s.r[rt] = FW([f(x, y) for x, y in zip(W(s.r[ra]), W(s.r[rb]))])
    def _h2(s, rt, ra, rb, f): s.r[rt] = FH([f(x, y) for x, y in zip(H(s.r[ra]), H(s.r[rb]))])
    def _b2(s, rt, ra, rb, f): s.r[rt] = FB([f(x, y) for x, y in zip(B(s.r[ra]), B(s.r[rb]))])
    # hints/no-ops
    def op_lnop(s, *a): pass
    op_nop = op_hbr = op_sync = op_dsync = op_lnop
    def op_stop(s, n, rt, ra, rb, i): raise Stop('stop %X at %X' % (i & 0x3FFF, s.pc - 4))
    op_stopd = op_stop
    def op_a(s, n, rt, ra, rb, i): s._w2(rt, ra, rb, lambda x, y: x + y)
    def op_sf(s, n, rt, ra, rb, i): s._w2(rt, ra, rb, lambda x, y: y - x)
    def op_ah(s, n, rt, ra, rb, i): s._h2(rt, ra, rb, lambda x, y: x + y)
    def op_sfh(s, n, rt, ra, rb, i): s._h2(rt, ra, rb, lambda x, y: y - x)
    def op_cg(s, n, rt, ra, rb, i): s._w2(rt, ra, rb, lambda x, y: (x + y) >> 32)
    def op_bg(s, n, rt, ra, rb, i): s._w2(rt, ra, rb, lambda x, y: 1 if y >= x else 0)
    def op_addx(s, n, rt, ra, rb, i): s.r[rt] = FW([x + y + (t & 1) for x, y, t in zip(W(s.r[ra]), W(s.r[rb]), W(s.r[rt]))])
    def op_sfx(s, n, rt, ra, rb, i): s.r[rt] = FW([y - x - (0 if t & 1 else 1) for x, y, t in zip(W(s.r[ra]), W(s.r[rb]), W(s.r[rt]))])
    def op_and(s, n, rt, ra, rb, i): s.r[rt] = s.r[ra] & s.r[rb]
    def op_or(s, n, rt, ra, rb, i): s.r[rt] = s.r[ra] | s.r[rb]
    def op_xor(s, n, rt, ra, rb, i): s.r[rt] = s.r[ra] ^ s.r[rb]
    def op_andc(s, n, rt, ra, rb, i): s.r[rt] = s.r[ra] & ~s.r[rb] & M128
    def op_orc(s, n, rt, ra, rb, i): s.r[rt] = (s.r[ra] | (~s.r[rb] & M128))
    def op_nand(s, n, rt, ra, rb, i): s.r[rt] = ~(s.r[ra] & s.r[rb]) & M128
    def op_nor(s, n, rt, ra, rb, i): s.r[rt] = ~(s.r[ra] | s.r[rb]) & M128
    def op_eqv(s, n, rt, ra, rb, i): s.r[rt] = ~(s.r[ra] ^ s.r[rb]) & M128
    def op_ceq(s, n, rt, ra, rb, i): s._w2(rt, ra, rb, lambda x, y: M32 if x == y else 0)
    def op_ceqh(s, n, rt, ra, rb, i): s._h2(rt, ra, rb, lambda x, y: 0xFFFF if x == y else 0)
    def op_ceqb(s, n, rt, ra, rb, i): s._b2(rt, ra, rb, lambda x, y: 0xFF if x == y else 0)
    def op_cgt(s, n, rt, ra, rb, i): s._w2(rt, ra, rb, lambda x, y: M32 if sx(x, 32) > sx(y, 32) else 0)
    def op_cgth(s, n, rt, ra, rb, i): s._h2(rt, ra, rb, lambda x, y: 0xFFFF if sx(x, 16) > sx(y, 16) else 0)
    def op_cgtb(s, n, rt, ra, rb, i): s._b2(rt, ra, rb, lambda x, y: 0xFF if sx(x, 8) > sx(y, 8) else 0)
    def op_clgt(s, n, rt, ra, rb, i): s._w2(rt, ra, rb, lambda x, y: M32 if x > y else 0)
    def op_clgth(s, n, rt, ra, rb, i): s._h2(rt, ra, rb, lambda x, y: 0xFFFF if x > y else 0)
    def op_clgtb(s, n, rt, ra, rb, i): s._b2(rt, ra, rb, lambda x, y: 0xFF if x > y else 0)
    def op_absdb(s, n, rt, ra, rb, i): s._b2(rt, ra, rb, lambda x, y: abs(x - y))
    def op_avgb(s, n, rt, ra, rb, i): s._b2(rt, ra, rb, lambda x, y: (x + y + 1) >> 1)
    def op_sumb(s, n, rt, ra, rb, i):
        a_, b_ = B(s.r[ra]), B(s.r[rb]); o = []
        for k in range(4): o.append((sum(b_[4 * k:4 * k + 4]) << 16) | sum(a_[4 * k:4 * k + 4]))
        s.r[rt] = FW(o)
    def op_mpy(s, n, rt, ra, rb, i): s._w2(rt, ra, rb, lambda x, y: sx(x, 16) * sx(y, 16))
    def op_mpyu(s, n, rt, ra, rb, i): s._w2(rt, ra, rb, lambda x, y: (x & 0xFFFF) * (y & 0xFFFF))
    def op_mpyh(s, n, rt, ra, rb, i): s._w2(rt, ra, rb, lambda x, y: ((x >> 16) * (y & 0xFFFF)) << 16)
    def op_mpyhh(s, n, rt, ra, rb, i): s._w2(rt, ra, rb, lambda x, y: sx(x >> 16, 16) * sx(y >> 16, 16))
    def op_mpyhhu(s, n, rt, ra, rb, i): s._w2(rt, ra, rb, lambda x, y: (x >> 16) * (y >> 16))
    def op_mpys(s, n, rt, ra, rb, i): s._w2(rt, ra, rb, lambda x, y: sx((sx(x, 16) * sx(y, 16)) >> 16, 16))
    def op_mpyhha(s, n, rt, ra, rb, i): s.r[rt] = FW([sx(x >> 16, 16) * sx(y >> 16, 16) + t for x, y, t in zip(W(s.r[ra]), W(s.r[rb]), W(s.r[rt]))])
    def op_mpyhhau(s, n, rt, ra, rb, i): s.r[rt] = FW([(x >> 16) * (y >> 16) + t for x, y, t in zip(W(s.r[ra]), W(s.r[rb]), W(s.r[rt]))])
    # shifts / rotates (word)
    def op_shl(s, n, rt, ra, rb, i): s._w2(rt, ra, rb, lambda x, y: (x << (y & 63)) if (y & 63) < 32 else 0)
    def op_shli(s, n, rt, ra, rb, i): k = rb & 63; s.r[rt] = FW([(x << k) if k < 32 else 0 for x in W(s.r[ra])])
    def op_rot(s, n, rt, ra, rb, i): s._w2(rt, ra, rb, lambda x, y: ((x << (y & 31)) | (x >> (32 - (y & 31)))) & M32)
    def op_roti(s, n, rt, ra, rb, i): k = rb & 31; s.r[rt] = FW([((x << k) | (x >> (32 - k))) & M32 for x in W(s.r[ra])])
    def op_rotm(s, n, rt, ra, rb, i): s._w2(rt, ra, rb, lambda x, y: x >> ((-y) & 63) if ((-y) & 63) < 32 else 0)
    def op_rotmi(s, n, rt, ra, rb, i): k = (-sx(rb, 7)) & 63; s.r[rt] = FW([x >> k if k < 32 else 0 for x in W(s.r[ra])])
    def op_rotma(s, n, rt, ra, rb, i): s._w2(rt, ra, rb, lambda x, y: sx(x, 32) >> min(31, (-y) & 63))
    def op_rotmai(s, n, rt, ra, rb, i): k = min(31, (-sx(rb, 7)) & 63); s.r[rt] = FW([sx(x, 32) >> k for x in W(s.r[ra])])
    def op_shlh(s, n, rt, ra, rb, i): s._h2(rt, ra, rb, lambda x, y: (x << (y & 31)) if (y & 31) < 16 else 0)
    def op_shlhi(s, n, rt, ra, rb, i): k = rb & 31; s.r[rt] = FH([(x << k) if k < 16 else 0 for x in H(s.r[ra])])
    def op_roth(s, n, rt, ra, rb, i): s._h2(rt, ra, rb, lambda x, y: ((x << (y & 15)) | (x >> (16 - (y & 15)))))
    def op_rothi(s, n, rt, ra, rb, i): k = rb & 15; s.r[rt] = FH([((x << k) | (x >> (16 - k))) for x in H(s.r[ra])])
    def op_rothm(s, n, rt, ra, rb, i): s._h2(rt, ra, rb, lambda x, y: x >> ((-y) & 31) if ((-y) & 31) < 16 else 0)
    def op_rothmi(s, n, rt, ra, rb, i): k = (-sx(rb, 7)) & 31; s.r[rt] = FH([x >> k if k < 16 else 0 for x in H(s.r[ra])])
    def op_rotmah(s, n, rt, ra, rb, i): s._h2(rt, ra, rb, lambda x, y: sx(x, 16) >> min(15, (-y) & 31))
    def op_rotmahi(s, n, rt, ra, rb, i): k = min(15, (-sx(rb, 7)) & 31); s.r[rt] = FH([sx(x, 16) >> k for x in H(s.r[ra])])
    # quadword shifts
    def _qby(s, v, k, kind):
        if kind == 'rot': k &= 15; return ((v << (8 * k)) | (v >> (128 - 8 * k))) & M128
        if kind == 'shl': k &= 31; return (v << (8 * k)) & M128 if k < 16 else 0
        k = (-k) & 31; return v >> (8 * k) if k < 16 else 0
    def _qbi(s, v, k, kind):
        if kind == 'rot': k &= 7; return ((v << k) | (v >> (128 - k))) & M128
        if kind == 'shl': k &= 7; return (v << k) & M128
        k = (-k) & 7; return v >> k
    def op_rotqby(s, n, rt, ra, rb, i): s.r[rt] = s._qby(s.r[ra], s.pref(rb), 'rot')
    def op_rotqbyi(s, n, rt, ra, rb, i): s.r[rt] = s._qby(s.r[ra], rb, 'rot')
    def op_rotqbybi(s, n, rt, ra, rb, i): s.r[rt] = s._qby(s.r[ra], (s.pref(rb) >> 3) & 15, 'rot')
    def op_shlqby(s, n, rt, ra, rb, i): s.r[rt] = s._qby(s.r[ra], s.pref(rb), 'shl')
    def op_shlqbyi(s, n, rt, ra, rb, i): s.r[rt] = s._qby(s.r[ra], rb, 'shl')
    def op_shlqbybi(s, n, rt, ra, rb, i): s.r[rt] = s._qby(s.r[ra], (s.pref(rb) >> 3) & 31, 'shl')
    def op_rotqmby(s, n, rt, ra, rb, i): s.r[rt] = s._qby(s.r[ra], s.pref(rb), 'm')
    def op_rotqmbyi(s, n, rt, ra, rb, i): s.r[rt] = s._qby(s.r[ra], sx(rb, 7), 'm')
    def op_rotqmbybi(s, n, rt, ra, rb, i):
        t = s.pref(rb); k = (-((t >> 3) & 31)) & 31; s.r[rt] = s.r[ra] >> (8 * k) if k < 16 else 0
    def op_rotqbi(s, n, rt, ra, rb, i): s.r[rt] = s._qbi(s.r[ra], s.pref(rb), 'rot')
    def op_rotqbii(s, n, rt, ra, rb, i): s.r[rt] = s._qbi(s.r[ra], rb, 'rot')
    def op_shlqbi(s, n, rt, ra, rb, i): s.r[rt] = s._qbi(s.r[ra], s.pref(rb), 'shl')
    def op_shlqbii(s, n, rt, ra, rb, i): s.r[rt] = s._qbi(s.r[ra], rb, 'shl')
    def op_rotqmbi(s, n, rt, ra, rb, i): s.r[rt] = s._qbi(s.r[ra], s.pref(rb), 'm')
    def op_rotqmbii(s, n, rt, ra, rb, i): s.r[rt] = s._qbi(s.r[ra], sx(rb, 7), 'm')
    # generate controls
    def _gen(s, rt, addr, size):
        o = bytearray(range(0x10, 0x20)); off = addr & (16 - size) & 15
        if size == 1: o[off] = 3
        elif size == 2: o[off:off + 2] = b'\x02\x03'
        elif size == 4: o[off:off + 4] = b'\x00\x01\x02\x03'
        else: o[off:off + 8] = bytes(range(8))
        s.r[rt] = int.from_bytes(o, 'big')
    def op_cbd(s, n, rt, ra, rb, i): s._gen(rt, s.pref(ra) + sx(rb, 7), 1)
    def op_chd(s, n, rt, ra, rb, i): s._gen(rt, s.pref(ra) + sx(rb, 7), 2)
    def op_cwd(s, n, rt, ra, rb, i): s._gen(rt, s.pref(ra) + sx(rb, 7), 4)
    def op_cdd(s, n, rt, ra, rb, i): s._gen(rt, s.pref(ra) + sx(rb, 7), 8)
    def op_cbx(s, n, rt, ra, rb, i): s._gen(rt, s.pref(ra) + s.pref(rb), 1)
    def op_chx(s, n, rt, ra, rb, i): s._gen(rt, s.pref(ra) + s.pref(rb), 2)
    def op_cwx(s, n, rt, ra, rb, i): s._gen(rt, s.pref(ra) + s.pref(rb), 4)
    def op_cdx(s, n, rt, ra, rb, i): s._gen(rt, s.pref(ra) + s.pref(rb), 8)
    def op_lqx(s, n, rt, ra, rb, i): s.r[rt] = s.lq(s.pref(ra) + s.pref(rb))
    def op_stqx(s, n, rt, ra, rb, i): s.sq(s.pref(ra) + s.pref(rb), s.r[rt])
    # select/form masks
    def op_fsm(s, n, rt, ra, rb, i): m = s.pref(ra) & 15; s.r[rt] = FW([M32 if (m >> (3 - k)) & 1 else 0 for k in range(4)])
    def op_fsmh(s, n, rt, ra, rb, i): m = s.pref(ra) & 255; s.r[rt] = FH([0xFFFF if (m >> (7 - k)) & 1 else 0 for k in range(8)])
    def op_fsmb(s, n, rt, ra, rb, i): m = s.pref(ra) & 0xFFFF; s.r[rt] = FB([0xFF if (m >> (15 - k)) & 1 else 0 for k in range(16)])
    def op_gb(s, n, rt, ra, rb, i):
        v = 0
        for x in W(s.r[ra]): v = (v << 1) | (x & 1)
        s.r[rt] = FW([v, 0, 0, 0])
    def op_gbh(s, n, rt, ra, rb, i):
        v = 0
        for x in H(s.r[ra]): v = (v << 1) | (x & 1)
        s.r[rt] = FW([v, 0, 0, 0])
    def op_gbb(s, n, rt, ra, rb, i):
        v = 0
        for x in B(s.r[ra]): v = (v << 1) | (x & 1)
        s.r[rt] = FW([v, 0, 0, 0])
    def op_orx(s, n, rt, ra, rb, i): w = W(s.r[ra]); s.r[rt] = FW([w[0] | w[1] | w[2] | w[3], 0, 0, 0])
    def op_clz(s, n, rt, ra, rb, i): s.r[rt] = FW([32 - x.bit_length() for x in W(s.r[ra])])
    def op_cntb(s, n, rt, ra, rb, i): s.r[rt] = FB([bin(x).count('1') for x in B(s.r[ra])])
    def op_xsbh(s, n, rt, ra, rb, i): s.r[rt] = FH([sx(x & 0xFF, 8) for x in H(s.r[ra])])
    def op_xshw(s, n, rt, ra, rb, i): s.r[rt] = FW([sx(x & 0xFFFF, 16) for x in W(s.r[ra])])
    def op_xswd(s, n, rt, ra, rb, i):
        w = W(s.r[ra]); a0 = sx(w[1], 32) & ((1 << 64) - 1); a1 = sx(w[3], 32) & ((1 << 64) - 1)
        s.r[rt] = (a0 << 64) | a1
    # float
    def op_fa(s, n, rt, ra, rb, i): s._w2(rt, ra, rb, lambda x, y: fop('fa', x, y))
    def op_fs(s, n, rt, ra, rb, i): s._w2(rt, ra, rb, lambda x, y: fop('fs', x, y))
    def op_fm(s, n, rt, ra, rb, i): s._w2(rt, ra, rb, lambda x, y: fop('fm', x, y))
    def op_fcgt(s, n, rt, ra, rb, i): s._w2(rt, ra, rb, lambda x, y: M32 if fgt(x, y) else 0)
    def op_fcmgt(s, n, rt, ra, rb, i): s._w2(rt, ra, rb, lambda x, y: M32 if fgt(x & 0x7FFFFFFF, y & 0x7FFFFFFF) else 0)
    def op_fceq(s, n, rt, ra, rb, i): s._w2(rt, ra, rb, lambda x, y: M32 if f_in(x) == f_in(y) else 0)
    def op_fcmeq(s, n, rt, ra, rb, i): s._w2(rt, ra, rb, lambda x, y: M32 if f_in(x & 0x7FFFFFFF) == f_in(y & 0x7FFFFFFF) else 0)
    def op_frest(s, n, rt, ra, rb, i): s.r[rt] = FW([frest(x) for x in W(s.r[ra])])
    def op_frsqest(s, n, rt, ra, rb, i): s.r[rt] = FW([frsqest(x) for x in W(s.r[ra])])
    def op_fi(s, n, rt, ra, rb, i): s._w2(rt, ra, rb, fi)
    def op_fscrrd(s, n, rt, ra, rb, i): s.r[rt] = 0
    def op_fscrwr(s, n, rt, ra, rb, i): pass
    # branches (indirect)
    def _bi(s, tgt, link_rt=None, from_pc=0):
        tgt &= 0x3FFFC
        if link_rt is not None:
            s.r[link_rt] = FW([(from_pc + 4) & 0x3FFFC, 0, 0, 0])
            if s.on_call: s.on_call(s, from_pc, tgt)
        s.pc = tgt
    def op_bi(s, n, rt, ra, rb, i): s._bi(s.pref(ra))
    def op_bisl(s, n, rt, ra, rb, i): s._bi(s.pref(ra), rt, s.pc - 4)
    def op_biz(s, n, rt, ra, rb, i):
        if s.pref(rt) == 0: s._bi(s.pref(ra))
    def op_binz(s, n, rt, ra, rb, i):
        if s.pref(rt) != 0: s._bi(s.pref(ra))
    def op_bihz(s, n, rt, ra, rb, i):
        if (s.pref(rt) & 0xFFFF) == 0: s._bi(s.pref(ra))
    def op_bihnz(s, n, rt, ra, rb, i):
        if (s.pref(rt) & 0xFFFF) != 0: s._bi(s.pref(ra))
    def op_iret(s, n, rt, ra, rb, i): raise Stop('iret')
    # channels
    def op_rdch(s, n, rt, ra, rb, i): s.r[rt] = FW([s.on_chan(s, 'rdch', ra, 0), 0, 0, 0])
    def op_rchcnt(s, n, rt, ra, rb, i): s.r[rt] = FW([s.on_chan(s, 'rchcnt', ra, 0), 0, 0, 0])
    def op_wrch(s, n, rt, ra, rb, i): s.on_chan(s, 'wrch', ra, s.pref(rt))
    def op_mfspr(s, n, rt, ra, rb, i): s.r[rt] = 0
    def op_mtspr(s, n, rt, ra, rb, i): pass
