# Trace-based symbolic decompiler: shadows the SPU interpreter over one recorded call of a function and prints the
# expression of every word it stores (outside the dead stack) and every branch condition it took, in SSA form.
# usage: sym.py <set> <file-substring> <func hex> <ret hex> [call#] [maxlines]
#   lanes are tracked per 32-bit word; a value read from the LS before the call is L[addr]; registers at entry r3.. are
#   inputs a3..; constants print as floats (hex); recip(x) = fi(x, frest(x)), rsq(x) = fi(x, frsqest(x)).
import os, sys, struct
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from run import *
from spu import sx, W

def f32(u):
    return struct.unpack('>f', struct.pack('>I', u & 0xFFFFFFFF))[0]

class N:   # an expression node
    __slots__ = ('op', 'a', 'name', 'uses', 'txt', 'val')
    def __init__(s, op, a): s.op = op; s.a = a; s.name = None; s.uses = 0; s.txt = None; s.val = None

def const(u):
    return ('c', u & 0xFFFFFFFF)

def ctxt(u):
    if u in (0, 0xFFFFFFFF): return '%d' % (u if u == 0 else -1)
    e = (u >> 23) & 255
    if 0 < e < 255 and (u & 0xFFF) == 0 or 100 < e < 160: return '%.9g' % f32(u)
    return '0x%X' % u

class Sym:
    def __init__(s, cpu, lo_dead, hi_dead):
        s.cpu = cpu; s.reg = {}; s.mem = {}; s.lo = lo_dead; s.hi = hi_dead
        s.nodes = []; s.stores = []; s.conds = []; s.inputs = {}; s.first_pc = {}; s.cur_pc = 0
        for k in range(3, 12): s.reg[k] = [s.node('in', ('a%d.%d' % (k, j),)) for j in range(4)]
    def node(s, op, a):
        n = N(op, a); s.nodes.append(n); return n
    def lane(s, r, j, conc):   # symbolic lane or a constant
        v = s.reg.get(r)
        if v is None or v[j] is None: return const(conc)
        return v[j]
    def lanes(s, r):
        w = W(s.cpu.r[r]); return [s.lane(r, j, w[j]) for j in range(4)]
    def isc(s, x): return isinstance(x, tuple)
    def set(s, rt, ls):
        s.reg[rt] = [None if s.isc(x) else x for x in ls]
        s.pend = rt
    def post(s):   # after the instruction ran: the concrete lane values of the nodes it made
        rt = getattr(s, 'pend', None)
        if rt is None: return
        s.pend = None
        v = s.reg.get(rt)
        if v:
            w = W(s.cpu.r[rt])
            for j in range(4):
                if v[j] is not None and v[j].val is None: v[j].val = w[j]
    def ld(s, a):     # 16-byte load at concrete aligned a -> 4 lanes
        out = []
        for j in range(4):
            wa = a + 4 * j
            if wa in s.mem: out.append(s.mem[wa])
            else:
                v = struct.unpack_from('>I', s.cpu.ls, wa)[0]
                if 0x1D000 <= wa < 0x1F000 or wa < 0x4000: out.append(const(v))   # the image's constants
                else:
                    if wa not in s.inputs:
                        s.inputs[wa] = s.node('L', ('L[0x%05X]' % wa,)); s.inputs[wa].val = v
                        s.first_pc[wa] = (s.cur_pc, s.cur_addr)
                    out.append(s.inputs[wa])
        return out
    def cw(s, ls, j): return ls[j][1]
    def st(s, a, ls, pc):
        for j in range(4):
            wa = a + 4 * j
            s.mem[wa] = ls[j] if not s.isc(ls[j]) else const(struct.unpack_from('>I', s.cpu.r[0].to_bytes(16, 'big'), 0)[0] if False else s.cw(ls, j))
            if not (s.lo <= wa < s.hi): s.stores.append((pc, wa, ls[j]))
    def op2(s, rt, ra, rb, op):
        A, B = s.lanes(ra), s.lanes(rb)
        if all(s.isc(x) for x in A + B): s.reg.pop(rt, None); return
        s.set(rt, [s.node(op, (A[j], B[j])) for j in range(4)])
    def step(s, cpu, pc, n, i):
        r = cpu.r
        def pref(k): return W(r[k])[0]
        s.cur_pc = pc
        rt, ra, rb, rc = i & 127, (i >> 7) & 127, (i >> 14) & 127, None
        if n in ('selb', 'shufb', 'fma', 'fnms', 'fms', 'mpya'):
            rt, rb, ra, rc = (i >> 21) & 127, (i >> 14) & 127, (i >> 7) & 127, i & 127
        if n in ('nop', 'lnop', 'hbr', 'hbrr', 'hbra', 'hbrp', 'sync', 'dsync', 'heqi', 'hgti', 'hlgti'): return
        if n in ('lqd', 'stqd'):
            i10 = sx((i >> 14) & 0x3FF, 10); a = (pref(ra) + (i10 << 4)) & 0x3FFF0
            s.cur_addr = (s.lane(ra, 0, pref(ra)), const(i10 << 4))
            if n == 'lqd': s.set(rt, s.ld(a))
            else: s.st(a, s.lanes(rt), pc)
            return
        if n in ('lqx', 'stqx'):
            a = (pref(ra) + pref(rb)) & 0x3FFF0
            s.cur_addr = (s.lane(ra, 0, pref(ra)), s.lane(rb, 0, pref(rb)))
            if n == 'lqx': s.set(rt, s.ld(a))
            else: s.st(a, s.lanes(rt), pc)
            return
        if n in ('lqr', 'lqa'):
            s.reg.pop(rt, None); return
        if n in ('il', 'ilhu', 'ila', 'ilh', 'fsmbi', 'iohl'):
            if n == 'iohl' and s.reg.get(rt): raise Stop('iohl sym')
            s.reg.pop(rt, None); return
        if n in ('br', 'bra', 'brsl', 'brasl', 'bi', 'bisl', 'biz', 'binz', 'bihz', 'bihnz'):
            if n in ('brsl', 'brasl', 'bisl'): s.reg.pop(rt if n != 'bisl' else rt, None)
            if n in ('biz', 'binz', 'bihz', 'bihnz'):
                v = s.lane(rt, 0, pref(rt))
                if not s.isc(v): s.conds.append((pc, n, v, pref(rt)))
            return
        if n in ('brz', 'brnz', 'brhz', 'brhnz'):
            v = s.lane(rt, 0, pref(rt))
            if not s.isc(v): s.conds.append((pc, n, v, pref(rt)))
            return
        if n in ('fa', 'fs', 'fm', 'fcgt', 'fcmgt', 'fceq', 'fcmeq', 'a', 'sf', 'and', 'or', 'xor', 'andc', 'orc', 'nor',
                 'ceq', 'cgt', 'clgt', 'shl', 'rotm', 'rotma', 'nand', 'eqv', 'mpy', 'mpyu', 'mpyh', 'mpyhhu', 'mpyhh', 'ceqh', 'cgth',
                 'clgth', 'ah', 'sfh', 'rot', 'roth', 'rothm', 'shlh', 'ceqb', 'cgtb', 'clgtb'):
            s.op2(rt, ra, rb, n); return
        if n in ('fma', 'fnms', 'fms', 'selb'):
            A, B, C = s.lanes(ra), s.lanes(rb), s.lanes(rc)
            if all(s.isc(x) for x in A + B + C): s.reg.pop(rt, None); return
            if n == 'selb':
                out = []
                for j in range(4):
                    c = C[j]
                    if s.isc(c):
                        out.append(B[j] if c[1] == 0xFFFFFFFF else A[j] if c[1] == 0 else s.node('selb', (A[j], B[j], c)))
                    else: out.append(s.node('sel', (c, B[j], A[j])))
                s.set(rt, out); return
            s.set(rt, [s.node(n, (A[j], B[j], C[j])) for j in range(4)]); return
        if n in ('frest', 'frsqest', 'fsm', 'xsbh', 'xshw', 'xswd', 'gb', 'cntb', 'clz', 'fesd', 'frds'):
            A = s.lanes(ra)
            if all(s.isc(x) for x in A): s.reg.pop(rt, None); return
            if n == 'gb':   # all lanes of a mask the same: the lane-0 mask
                s.set(rt, [s.node('gb', tuple(A)), None, None, None]); return
            if n == 'fsm':
                s.set(rt, [s.node('fsm', (A[0], const(j))) for j in range(4)]); return
            s.set(rt, [s.node(n, (A[j],)) for j in range(4)]); return
        if n == 'fi':
            A, B = s.lanes(ra), s.lanes(rb)
            if all(s.isc(x) for x in A + B): s.reg.pop(rt, None); return
            out = []
            for j in range(4):
                b = B[j]
                if not s.isc(b) and b.op in ('frest', 'frsqest') and b.a[0] is A[j]:
                    out.append(s.node('recip' if b.op == 'frest' else 'rsq', (A[j],)))
                else: out.append(s.node('fi', (A[j], b)))
            s.set(rt, out); return
        if n in ('ai', 'sfi', 'andi', 'ori', 'xori', 'ceqi', 'cgti', 'clgti', 'andbi', 'ceqbi', 'clgtbi', 'cgtbi', 'ceqhi',
                 'ahi', 'andhi', 'orbi', 'xorbi', 'mpyi', 'mpyui', 'cgthi', 'clgthi', 'xorhi', 'orhi', 'sfhi'):
            A = s.lanes(ra)
            if all(s.isc(x) for x in A): s.reg.pop(rt, None); return
            i10 = sx((i >> 14) & 0x3FF, 10)
            if n == 'ori' and i10 == 0: s.set(rt, A); return
            s.set(rt, [s.node(n, (A[j], const(i10))) for j in range(4)]); return
        if n in ('shli', 'rotmi', 'rotmai', 'roti', 'shlhi', 'rothmi', 'rotmahi'):
            A = s.lanes(ra)
            if all(s.isc(x) for x in A): s.reg.pop(rt, None); return
            i7 = sx((i >> 14) & 0x7F, 7)
            s.set(rt, [s.node(n, (A[j], const(i7))) for j in range(4)]); return
        if n in ('cflts', 'cfltu', 'csflt', 'cuflt'):
            A = s.lanes(ra)
            if all(s.isc(x) for x in A): s.reg.pop(rt, None); return
            i8 = (i >> 14) & 0xFF
            s.set(rt, [s.node(n, (A[j], const(i8))) for j in range(4)]); return
        if n in ('rotqby', 'rotqbyi', 'shlqbyi', 'shlqby', 'rotqmbyi', 'rotqmby', 'shufb', 'cwd', 'cbd', 'chd', 'cdd', 'cwx',
                 'cbx', 'chx', 'cdx', 'rotqbii', 'shlqbii', 'rotqmbii', 'rotqbi', 'shlqbi', 'rotqmbi', 'rotqbybi', 'shlqbybi',
                 'rotqmbybi'):
            if n in ('cwd', 'cbd', 'chd', 'cdd', 'cwx', 'cbx', 'chx', 'cdx'): s.reg.pop(rt, None); return
            # byte permutations: compute the source byte of each result byte, then map whole words
            if n == 'shufb':
                A, B, C = s.lanes(ra), s.lanes(rb), s.lanes(rc)
                if any(not s.isc(x) for x in C): raise Stop('shufb symbolic mask at %X: %s' % (pc, [(x.op, x.a[:1]) if not s.isc(x) else x for x in C]))
                cb = r[rc].to_bytes(16, 'big'); src = []
                for k in range(16):
                    x = cb[k]
                    src.append(('k', 0 if (x & 0xE0) == 0x80 else 0xFF if (x & 0xE0) == 0xC0 else 0x80) if x & 0x80 else
                               ('A', x & 15) if x < 16 else ('B', x & 15))
                srcl = {'A': A, 'B': B}
            else:
                A = s.lanes(ra); srcl = {'A': A}
                if n == 'rotqby': sh = pref(rb) & 15; src = [('A', (k + sh) & 15) for k in range(16)]
                elif n == 'rotqbyi': sh = (i >> 14) & 15; src = [('A', (k + sh) & 15) for k in range(16)]
                elif n in ('shlqbyi', 'shlqby'):
                    sh = ((i >> 14) & 31) if n == 'shlqbyi' else pref(rb) & 31
                    src = [('A', k + sh) if k + sh < 16 else ('k', 0) for k in range(16)]
                elif n in ('rotqmbyi', 'rotqmby'):
                    sh = (-sx((i >> 14) & 0x7F, 7) if n == 'rotqmbyi' else -pref(rb)) & 31
                    src = [('A', k - sh) if k - sh >= 0 else ('k', 0) for k in range(16)]
                else:
                    if all(s.isc(x) for x in A): s.reg.pop(rt, None); return
                    raise Stop('bit shift %s on a symbolic value at %X' % (n, pc))
            if all(s.isc(x) for x in sum(srcl.values(), [])): s.reg.pop(rt, None); return
            out = []
            for j in range(4):
                g = src[4 * j:4 * j + 4]
                if all(t[0] == 'k' for t in g): out.append(const(int.from_bytes(bytes(t[1] for t in g), 'big')))
                elif g[0][0] != 'k' and all(t[0] == g[0][0] for t in g) and g[0][1] % 4 == 0 and \
                        [t[1] for t in g] == list(range(g[0][1], g[0][1] + 4)):
                    v = srcl[g[0][0]][g[0][1] // 4]
                    out.append(v)
                else:
                    # mixed bytes: symbolic only if every byte's word is constant; else an opaque byte mix
                    ws = set((t[0], t[1] // 4) for t in g if t[0] != 'k')
                    if all(s.isc(srcl[a][b]) for a, b in ws):
                        cb_ = {'A': r[ra].to_bytes(16, 'big'), 'B': r[rb].to_bytes(16, 'big') if n == 'shufb' else b''}
                        out.append(const(int.from_bytes(bytes(t[1] if t[0] == 'k' else cb_[t[0]][t[1]] for t in g), 'big')))
                    else:
                        out.append(s.node('bytes', tuple((t[0], t[1]) if t[0] == 'k' else (srcl[t[0]][t[1] // 4], t[1] % 4) for t in g)))
            s.set(rt, out); return
        if n in ('wrch', 'rdch', 'rchcnt', 'stop'): return
        raise Stop('sym: unhandled %s at %X' % (n, pc))

def fmt(sy, root_nodes):
    # count uses, then name shared non-leaf nodes
    def walk(x, seen):
        if not isinstance(x, N): return
        x.uses += 1
        if x.uses > 1: return
        for a in x.a: walk(a, seen)
    for r in root_nodes: walk(r, None)
    lines = []; cnt = [0]
    def t(x):
        if isinstance(x, tuple):
            return ctxt(x[1]) if x[0] == 'c' else ('%X' % x[1])
        if x.txt is not None: return x.txt
        op, a = x.op, x.a
        if op in ('in', 'L'): s = a[0]
        elif op == 'bytes': s = 'bytes(' + ','.join(('%s' % ctxt(b[1]) if b[0] == 'k' else '%s.b%d' % (t(b[0]), b[1])) for b in a) + ')'
        else:
            args = [t(y) for y in a]
            inf = {'fa': '+', 'fs': '-', 'fm': '*', 'a': '+i', 'sf': '-r', 'and': '&', 'or': '|', 'xor': '^', 'fcgt': '>',
                   'fcmgt': '|>|', 'ceq': '==', 'cgt': '>s', 'clgt': '>u', 'fceq': '=='}
            if op in inf and inf[op] != '-r': s = '(%s %s %s)' % (args[0], inf[op], args[1])
            elif op == 'sf': s = '(%s - %s)' % (args[1], args[0])
            elif op == 'fma': s = '(%s*%s + %s)' % tuple(args)
            elif op == 'fms': s = '(%s*%s - %s)' % tuple(args)
            elif op == 'fnms': s = '(%s - %s*%s)' % (args[2], args[0], args[1])
            elif op == 'sel': s = '(%s ? %s : %s)' % tuple(args)
            elif op in ('ai',): s = '(%s + %s)' % (args[0], args[1])
            elif op == 'sfi': s = '(%s - %s)' % (args[1], args[0])
            else: s = '%s(%s)' % (op, ', '.join(args))
        if x.uses > 1 and x.op not in ('in', 'L'):
            cnt[0] += 1; nm = 't%d' % cnt[0]
            vs = ''
            if x.val is not None: vs = '   # %s' % ctxt(x.val) if (x.val >> 23) & 255 not in (0, 255) else '   # 0x%X' % x.val
            lines.append('%s = %s%s' % (nm, s, vs)); x.txt = nm; return nm
        x.txt = s; return s
    return t, lines, walk

if __name__ == '__main__':
    st, sub, fa, ra = sys.argv[1], sys.argv[2], int(sys.argv[3], 16), int(sys.argv[4], 16)
    nth = int(sys.argv[5]) if len(sys.argv) > 5 else 0
    f = [x for x in sets()[st] if sub in x][0]
    R = Runner(f); box = {'sy': None, 'k': 0, 'done': False}
    def tr(cpu, pc, n, i):
        sy = box['sy']
        if sy is None:
            if pc == fa:
                if box['k'] == nth:
                    sp = W(cpu.r[1])[0]; box['sy'] = Sym(cpu, sp - 0x4000, sp + 32); box['ret'] = W(cpu.r[0])[0]
                    box['sp'] = sp; box['in'] = {k: W(cpu.r[k]) for k in range(3, 12)}
                box['k'] += 1
            return
        if box['done']: return
        if pc == box['ret'] and W(cpu.r[1])[0] == box['sp']:
            box['done'] = True; raise Stop('ret')
        sy.post()
        sy.step(cpu, pc, n, i)
    R.cpu.trace = tr
    try: R.run()
    except Stop as e:
        if str(e) != 'ret': print('STOP', e)
    sy = box['sy']
    print('inputs:', ' '.join('a%d=%s' % (k, ','.join('%X' % x for x in v)) for k, v in box['in'].items()))
    roots = [v for _, _, v in sy.stores if not isinstance(v, tuple)] + [c[2] for c in sy.conds]
    t, lines, walk = fmt(sy, roots)
    walk_ = lambda x: walk(x, None)
    outs = []
    for pc, wa, v in sy.stores: outs.append('%05X: [0x%05X] = %s' % (pc, wa, t(v) if not isinstance(v, tuple) else ctxt(v[1])))
    for pc, n, v, conc in sy.conds: outs.append('%05X: %s on %s (was %X)' % (pc, n, t(v), conc))
    ld_lines = []
    seen = set()
    for a, (p, ad) in sorted(sy.first_pc.items()):
        if (a & ~15) in seen: continue
        seen.add(a & ~15)
        syms = [x for x in ad if not isinstance(x, tuple)]
        if syms:
            for x in syms: walk_(x)
            ld_lines.append((a & ~15, p, ad))
    ldt = ['load %05X @%05X addr = %s' % (a, p, ' + '.join(t(x) if not isinstance(x, tuple) else ctxt(x[1]) for x in ad))
           for a, p, ad in ld_lines]
    for l in lines: print(l)
    for l in ldt: print(l)
    for o in outs: print(o)
