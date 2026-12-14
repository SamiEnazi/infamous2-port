# Trace compiler: runs sym.py's shadow over one recorded call of an SPU function and writes a plain-C function that
# repeats that call's path with host floats. Every LS load / store outside the SPU stack is a real big-endian access at
# its own address expression (so aliasing is whatever the new call's data makes it); stack spills are forwarded.
# Every branch the path took becomes a guard: if a new call would branch the other way the C function returns
# "declined" before its first store (the generator refuses a path whose guard comes after a store).
# usage: sym2c.py <set> <file-substr> <func hex> <ret hex> <call#> <C name> [out.h]
import os, sys, struct
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from sym import *

# the image's read-only data (tools/spuemu/t_mut.py: every recorded job writes or DMAs only 0x1E9A0.. and < 0x4000)
RO_LO, RO_HI = 0x1D000, 0x1E9A0

class Sym2(Sym):
    def __init__(s, cpu, lo, hi):
        Sym.__init__(s, cpu, lo, hi)
        s.stmts = []      # (node index, kind, payload)
        s.sldw = []       # trace addresses of data-indexed stack loads
        s.stkmode = False # a data-indexed stack store happened: from then on stack loads read the C copy
    def addr(s):
        A, B = s.cur_addr
        if s.isc(A) and s.isc(B): return None
        return s.node('a', (A, B))
    def ld(s, a):
        an = s.addr(); out = []
        for j in range(4):
            wa = a + 4 * j
            if an is None:
                if s.lo <= wa < s.hi and s.stkmode:
                    n = s.node('sld', (const(a), const(4 * j))); n.val = struct.unpack_from('>I', s.cpu.ls, wa)[0]
                    s.sldw.append(wa)
                    out.append(n); continue
                if s.lo <= wa < s.hi:
                    if wa in s.mem: out.append(s.mem[wa]); continue
                v = struct.unpack_from('>I', s.cpu.ls, wa)[0]
                if RO_LO <= wa < RO_HI: out.append(const(v)); continue   # the image's read-only data
                if not (s.lo <= wa < s.hi):   # a global (the image's data / bss, the job area): read it
                    n = s.node('ld', (const(a), const(4 * j))); n.val = v; out.append(n); continue
                n = s.node('ldk', (const(wa),)); n.val = v; out.append(n)    # an unwritten stack word: garbage
            else:
                if s.lo <= wa < s.hi:   # a stack array indexed by data: read the C function's copy of the stack
                    n = s.node('sld', (an, const(4 * j))); n.val = struct.unpack_from('>I', s.cpu.ls, wa)[0]; out.append(n)
                    s.sldw.append(wa); continue
                n = s.node('ld', (an, const(4 * j))); n.val = struct.unpack_from('>I', s.cpu.ls, wa)[0]; out.append(n)
        return out
    def st(s, a, ls, pc):
        an = s.addr()
        for j in range(4):
            wa = a + 4 * j
            if an is None:
                if s.lo <= wa < s.hi:
                    s.mem[wa] = ls[j]; s.stmts.append((len(s.nodes), 'sst', (wa, j, ls[j]))); continue
                s.stmts.append((len(s.nodes), 'st', (const(a), j, ls[j]))); continue   # a global
            if s.lo <= wa < s.hi:
                s.stkmode = True; s.mem[wa] = ls[j]
                s.stmts.append((len(s.nodes), 'ssts', (an, j, ls[j]))); s.sldw.append(wa); continue
            s.stmts.append((len(s.nodes), 'st', (an, j, ls[j])))
    def step(s, cpu, pc, n, i):
        # the parent reads some registers' concrete values; where they are symbolic, make the data dependence explicit
        rt, ra, rb = i & 127, (i >> 7) & 127, (i >> 14) & 127
        if n in ('lqr', 'lqa', 'stqr', 'stqa'):   # pc-relative / absolute: the read-only data stay constants
            i16 = sx((i >> 7) & 0xFFFF, 16)
            a = ((pc if n.endswith('r') else 0) + (i16 << 2)) & 0x3FFF0
            s.cur_addr = (const(a), const(0))
            if n[0] == 's': s.st(a, s.lanes(rt), pc); return
            if not (RO_LO <= a < RO_HI): s.set(rt, s.ld(a)); return
        if n in ('rotqby', 'shlqby', 'rotqmby'):
            sh = s.lane(rb, 0, W(cpu.r[rb])[0])
            if not s.isc(sh):
                A = s.lanes(ra)
                s.set(rt, [s.node('q_' + n, tuple(A) + (sh, const(j))) for j in range(4)]); return
        if n in ('cwd', 'cbd', 'chd', 'cdd', 'cwx', 'cbx', 'chx', 'cdx'):
            # the insertion mask depends only on the address's low 4 bits: guard them, keep the traced mask
            A = s.lane(ra, 0, W(cpu.r[ra])[0])
            if n.endswith('x'): B = s.lane(rb, 0, W(cpu.r[rb])[0]); conc = W(cpu.r[ra])[0] + W(cpu.r[rb])[0]
            else: i7 = sx((i >> 14) & 0x7F, 7); B = const(i7); conc = W(cpu.r[ra])[0] + i7
            if not s.isc(A) or not s.isc(B):
                s.conds.append((pc, 'low4', s.node('a', (A, B)), conc & 0xFFFFFFFF))
        if n in ('rotqbii', 'shlqbii', 'rotqmbii', 'rotqbi', 'shlqbi', 'rotqmbi'):
            # quadword bit shifts (0..7 bits) of a symbolic value: one node per lane over the whole quadword
            A = s.lanes(ra)
            if n.endswith('ii'): cnt = const(sx((i >> 14) & 0x7F, 7) & 0xFFFFFFFF)
            else: cnt = s.lane(rb, 0, W(cpu.r[rb])[0])
            if not all(s.isc(x) for x in A) or not s.isc(cnt):
                kind = n[:-2] if n.endswith('ii') else n[:-1]
                s.set(rt, [s.node('qb_' + kind, tuple(A) + (cnt, const(j))) for j in range(4)]); return
        if n in ('rotqbybi', 'shlqbybi', 'rotqmbybi') and not s.isc(s.lane(rb, 0, 0)):
            raise Stop('symbolic shift %s at %X' % (n, pc))
        if n in ('bi', 'bisl'):
            v = s.lane(ra, 0, W(cpu.r[ra])[0])
            if not s.isc(v): s.conds.append((pc, 'bieq', v, W(cpu.r[ra])[0]))
        Sym.step(s, cpu, pc, n, i)

OPS2 = {'fa': 'g_U(g_F(%s) + g_F(%s))', 'fs': 'g_U(g_F(%s) - g_F(%s))', 'fm': 'g_U(g_F(%s) * g_F(%s))',
        'fcgt': '(g_F(%s) > g_F(%s) ? ~0u : 0u)', 'fcmgt': '(fabsf(g_F(%s)) > fabsf(g_F(%s)) ? ~0u : 0u)',
        'fceq': '(g_F(%s) == g_F(%s) ? ~0u : 0u)', 'fcmeq': '(fabsf(g_F(%s)) == fabsf(g_F(%s)) ? ~0u : 0u)',
        'a': '(%s + %s)', 'and': '(%s & %s)', 'or': '(%s | %s)', 'xor': '(%s ^ %s)', 'andc': '(%s & ~%s)',
        'orc': '(%s | ~%s)', 'nor': '~(%s | %s)', 'nand': '~(%s & %s)', 'eqv': '~(%s ^ %s)',
        'ceq': '(%s == %s ? ~0u : 0u)', 'cgt': '((int32_t)%s > (int32_t)%s ? ~0u : 0u)', 'clgt': '(%s > %s ? ~0u : 0u)',
        'shl': 'g_shl(%s, %s)', 'rotm': 'g_rotm(%s, %s)', 'rotma': 'g_rotma(%s, %s)'}

def gen(sy, ret_node, name):
    live = set(); order = {id(n): k for k, n in enumerate(sy.nodes)}
    def mark(x):
        st_ = [x]
        while st_:
            y = st_.pop()
            if not isinstance(y, N) or id(y) in live: continue
            live.add(id(y)); st_.extend(a for a in y.a if isinstance(a, N) or (isinstance(a, tuple) and len(a) == 2 and isinstance(a[0], N)))
            if y.op == 'bytes': st_.extend(b[0] for b in y.a if b[0] != 'k')
    # the C copy of the stack: only the stores inside the window the data-indexed accesses touched on this path (a
    # margin around); a new call whose data-indexed access leaves the window declines (checked at each access)
    if sy.sldw:
        wlo = max((min(sy.sldw) & ~15) - 64, sy.lo); whi = min((max(sy.sldw) & ~15) + 80, sy.hi)
        sy.stmts = [x for x in sy.stmts if x[1] != 'sst' or wlo <= x[2][0] < whi]
    else:
        wlo = whi = 0; sy.stmts = [x for x in sy.stmts if x[1] == 'st']
    for _, k, p in sy.stmts: mark(p[0]); mark(p[2])
    guards = []
    for pc, n, v, conc in sy.conds:
        if isinstance(v, N): mark(v); guards.append((order[id(v)], pc, n, v, conc))
    if isinstance(ret_node, N): mark(ret_node)
    # a pure node can move up to just after its latest load: early = the creation index of that load (inputs: -1)
    early = {}
    def deps(y):
        if y.op == 'bytes': return [b[0] for b in y.a if isinstance(b[0], N)]
        return [z for z in y.a if isinstance(z, N)]
    for k, y in enumerate(sy.nodes):
        if id(y) not in live: continue
        early[id(y)] = k if y.op in ('ld', 'ldk', 'sld') else max([early[id(z)] for z in deps(y)], default=-1)
    first_st = min([k for k, kind, _ in sy.stmts if kind == 'st'], default=1 << 30)
    # a guard after the first store: the stores before it are undone on a decline (their old words kept in locals)
    undo = any(early[id(v)] >= first_st for gi, pc, n, v, conc in guards) or bool(sy.sldw)
    ev = [((early[id(y)], k), 1, y) for k, y in enumerate(sy.nodes) if id(y) in live] +          [((k - 0.5, -1), 0, (kind, p)) for k, kind, p in sy.stmts]
    ev.sort(key=lambda e: e[0])
    nm = {}
    def t(x):
        if isinstance(x, tuple): return '0x%Xu' % x[1]
        if id(x) not in nm: raise Stop("undefined %s %s live=%s early=%s order=%s" % (x.op, x.a[:2], id(x) in live, early.get(id(x)), order.get(id(x))))
        return nm[id(x)]
    out = ['static uint32_t %s(uint8_t* L, const uint32_t in[9][4])' % name, '{']
    if sy.sldw or sy.stkmode: out.append('    _Alignas(16) uint8_t stk[G_STK];')
    gat = {}
    for gi, pc, n, v, conc in guards: gat.setdefault(gi, []).append((pc, n, v, conc))
    sti = {}
    for k, kind, p in sy.stmts: sti.setdefault(k, []).append(p)
    nst = [0]
    def decl(why, pc=0):
        ret = 'return G_DECLINE | 0x%X;' % pc
        if nst[0]: ret = '{ ' + ' '.join('g_wwu(L, ua%d, uv%d);' % (q, q) for q in range(nst[0] - 1, -1, -1)) + ' ' + ret + ' }'
        return ret + '   /* %s */' % why
    def emit_st(kp):
        kind, (an, j, v) = kp
        if kind == 'st':
            if undo:
                k = nst[0]; nst[0] += 1
                out.append('    const uint32_t ua%d = (%s & 0x3FFF0u) + %d, uv%d = g_rw(L, %s, %d);' % (k, t(an), 4 * j, k, t(an), 4 * j))
            out.append('    g_ww(L, %s, %d, %s);' % (t(an), 4 * j, t(v)))
        elif kind == 'ssts':
            out.append('    if ((uint32_t)((%s & 0x3FFF0u) - 0x%Xu) >= 0x%Xu) %s' % (t(an), wlo, whi - wlo, decl('stack window')))
            out.append('    g_sws(stk, %s - 0x%Xu, %d, %s);' % (t(an), sy.lo, 4 * j, t(v)))
        else: out.append('    g_sw(stk, 0x%Xu, %s);' % (an - sy.lo, t(v)))
    for key, isnode, x in ev:
        if not isnode: emit_st(x); continue
        k = key[1]
        o, a = x.op, x.a; A = [t(y) if not (isinstance(y, tuple) and y and y[0] == 'k') else None for y in a] if o not in ('bytes', 'in') else None
        if o == 'in': e = 'in[%d][%d]' % (int(a[0][1:a[0].index('.')]) - 3, int(a[0][a[0].index('.') + 1:]))
        elif o == 'ld': e = 'g_rw(L, %s, %s)' % (A[0], A[1])
        elif o == 'sld': e = 'g_sr(stk, %s - 0x%Xu, %s)' % (A[0], sy.lo, A[1])
        elif o == 'ldk': e = '0u /* stack garbage */'
        elif o == 'a': e = '(%s + %s)' % (A[0], A[1])
        elif o in OPS2: e = OPS2[o] % (A[0], A[1])
        elif o == 'sf': e = '(%s - %s)' % (A[1], A[0])
        elif o == 'fma': e = 'g_fma(%s, %s, %s)' % tuple(A)
        elif o == 'fms': e = 'g_fms(%s, %s, %s)' % tuple(A)
        elif o == 'fnms': e = 'g_fnms(%s, %s, %s)' % tuple(A)
        elif o == 'sel': e = '((%s & %s) | (%s & ~%s))' % (A[1], A[0], A[2], A[0])
        elif o == 'selb': e = '((%s & %s) | (%s & ~%s))' % (A[1], A[2], A[0], A[2])
        elif o == 'recip': e = 'g_recip(%s)' % A[0]
        elif o == 'rsq': e = 'g_rsq(%s)' % A[0]
        elif o == 'fsm': e = '((%s >> %d) & 1u ? ~0u : 0u)' % (A[0], 3 - a[1][1])
        elif o == 'gb': e = '(' + ' | '.join('((%s & 1u) << %d)' % (A[j], 3 - j) for j in range(4)) + ')'
        elif o.startswith('qb_'): e = 'g_%s(%s, %s, %s, %s, %s, %d)' % (o, A[0], A[1], A[2], A[3], A[4], a[5][1])
        elif o.startswith('q_'): e = 'g_%s(%s, %s, %s, %s, %s, %d)' % (o, A[0], A[1], A[2], A[3], A[4], a[5][1])
        elif o == 'xsbh': e = 'g_xsbh(%s)' % A[0]
        elif o == 'xshw': e = '(uint32_t)(int32_t)(int16_t)%s' % A[0]
        elif o == 'clz': e = '(%s ? (uint32_t)__builtin_clz(%s) : 32u)' % (A[0], A[0])
        elif o == 'cntb': e = 'g_cntb(%s)' % A[0]
        elif o == 'bytes':
            parts = []
            for q, b in enumerate(a):
                sh = 24 - 8 * q
                if b[0] == 'k': parts.append('0x%Xu' % (b[1] << sh)) if b[1] else None
                else: parts.append('(((%s >> %d) & 0xFFu) << %d)' % (t(b[0]), 24 - 8 * b[1], sh))
            e = '(' + ' | '.join(parts) + ')'
        elif o in ('ai', 'sfi', 'andi', 'ori', 'xori', 'ceqi', 'cgti', 'clgti', 'mpyi', 'mpyui'):
            i = a[1][1]
            e = {'ai': '(%s + 0x%Xu)', 'sfi': '(0x%2$Xu - %1$s)', 'andi': '(%s & 0x%Xu)', 'ori': '(%s | 0x%Xu)',
                 'xori': '(%s ^ 0x%Xu)', 'ceqi': '(%s == 0x%Xu ? ~0u : 0u)', 'cgti': '((int32_t)%s > (int32_t)0x%Xu ? ~0u : 0u)',
                 'clgti': '(%s > 0x%Xu ? ~0u : 0u)', 'mpyi': '(uint32_t)((int32_t)(int16_t)%s * (int32_t)(int16_t)0x%X)',
                 'mpyui': '(uint32_t)((uint16_t)%s * (uint32_t)(uint16_t)0x%X)'}[o]
            e = ('(0x%Xu - %s)' % (i, A[0])) if o == 'sfi' else e % (A[0], i)
        elif o in ('andbi', 'ceqbi', 'clgtbi', 'cgtbi', 'orbi', 'xorbi'):
            e = 'g_b_%s(%s, 0x%Xu)' % (o, A[0], a[1][1] & 0xFF)
        elif o in ('ahi', 'andhi', 'ceqhi', 'cgthi', 'clgthi', 'orhi', 'xorhi', 'sfhi'):
            e = 'g_h_%s(%s, 0x%Xu)' % (o, A[0], a[1][1] & 0xFFFF)
        elif o in ('shli', 'rotmi', 'rotmai', 'roti'):
            i = a[1][1]; i7 = i - (1 << 32) if i >> 31 else i
            if o == 'shli': c = i7 & 0x3F; e = '(%s << %d)' % (A[0], c) if c < 32 else '0u'
            elif o == 'roti': c = i7 & 31; e = ('((%s << %d) | (%s >> %d))' % (A[0], c, A[0], 32 - c)) if c else A[0]
            elif o == 'rotmi': c = (-i7) & 0x3F; e = '(%s >> %d)' % (A[0], c) if c < 32 else '0u'
            else: c = (-i7) & 0x3F; e = '(uint32_t)((int32_t)%s >> %d)' % (A[0], min(c, 31))
        elif o in ('cflts', 'cfltu', 'csflt', 'cuflt'):
            i8 = a[1][1]
            sc = (173 - i8) if o in ('cflts', 'cfltu') else (155 - i8)
            m = 2.0 ** (sc if o in ('cflts', 'cfltu') else -sc)   # the scale as a float constant: no ldexpf call
            e = 'g_%s(%s, %sf)' % (o, A[0], repr(float(m)) if m != int(m) or abs(m) < 1e15 else '%.17g' % m)
        else: raise Stop('sym2c: no C for %s' % o)
        v = x.val
        vs = (' /* %s */' % ctxt(v)) if v is not None and os.environ.get('SYM2C_VALUES') else ''
        nm[id(x)] = 'n%d' % k
        out.append('    const uint32_t n%d = %s;%s' % (k, e, vs))
        if o == 'sld' and not isinstance(a[0], tuple):
            out.append('    if ((uint32_t)((%s & 0x3FFF0u) - 0x%Xu) >= 0x%Xu) %s' % (A[0], wlo, whi - wlo, decl('stack window')))
        for pc, n, v_, conc in gat.get(order[id(x)], []):
            ret = 'return G_DECLINE | 0x%X;' % pc
            if nst[0]: ret = '{ ' + ' '.join('g_wwu(L, ua%d, uv%d);' % (q, q) for q in range(nst[0] - 1, -1, -1)) + ' ' + ret + ' }'
            if n == 'low4':
                out.append('    if ((%s & 15u) != %du) %s   /* insertion mask */' % (nm[id(v_)], conc & 15, ret)); continue
            if n == 'bieq':
                out.append('    if ((%s & 0x3FFFCu) != 0x%Xu) %s   /* bi */' % (nm[id(v_)], conc & 0x3FFFC, ret)); continue
            if n in ('brz', 'brnz', 'biz', 'binz'): c = '(%s != 0)' % nm[id(v_)]; cv = conc != 0
            else: c = '((%s & 0xFFFFu) != 0)' % nm[id(v_)]; cv = (conc & 0xFFFF) != 0
            out.append('    if (%s%s) %s   /* %s */' % ('' if not cv else '!', c, ret, n))
    out.append('    return %s;' % t(ret_node) if ret_node is not None else '    return 0;')
    out.append('}')
    return out

if __name__ == '__main__':
    st, sub, fa, ra, nth, cname = sys.argv[1], sys.argv[2], int(sys.argv[3], 16), int(sys.argv[4], 16), int(sys.argv[5]), sys.argv[6]
    f = [x for x in sets()[st] if sub in x][0]
    R = Runner(f); box = {'sy': None, 'k': 0, 'done': False}
    def tr(cpu, pc, n, i):
        sy = box['sy']
        if sy is None:
            if pc == fa:
                if box['k'] == nth:
                    sp = W(cpu.r[1])[0]; box['sy'] = Sym2(cpu, sp - 0x4000, sp + 32); box['ret'] = W(cpu.r[0])[0]; box['sp'] = sp
                    box['k'] += 1
                    box['sy'].step(cpu, pc, n, i)   # the entry instruction itself
                    return
                box['k'] += 1
            return
        if box['done']: return
        if pc == box['ret'] and W(cpu.r[1])[0] == box['sp']:
            box['done'] = True; sy.post(); raise Stop('ret')
        sy.post()
        sy.minsp = min(getattr(sy, 'minsp', 1 << 20), W(cpu.r[1])[0])
        sy.step(cpu, pc, n, i)
    R.cpu.trace = tr
    try: R.run()
    except Stop as e:
        if str(e) != 'ret': print('STOP', e); sys.exit(1)
    sy = box['sy']
    # every access taken as the stack must lie in the frames this call made (its deepest sp, less the spill area)
    deep = sy.minsp - 0x400
    bad = [a for a in sy.sldw if a < deep] + [a for a in sy.mem if a < deep]
    if bad: print('STOP stack access below the deepest frame: %X (sp %X)' % (min(bad), sy.minsp)); sys.exit(1)
    print('deepest sp %X = entry sp - 0x%X' % (sy.minsp, box['sp'] - sy.minsp), file=sys.stderr)
    r3 = sy.reg.get(3); rn = r3[0] if r3 and r3[0] is not None else const(W(R.cpu.r[3])[0])
    lines = gen(sy, rn, cname)
    o = open(sys.argv[7], 'w') if len(sys.argv) > 7 else sys.stdout
    o.write('/* generated by tools/spuemu/sym2c.py %s %s %s %s %s: one path of the SPU function, guards decline */\n'
            % (st, sub, sys.argv[3], sys.argv[4], nth))
    o.write('\n'.join(lines) + '\n')
    print('%s: %d lines, %d stores, %d guards' % (cname, len(lines), len(sy.stmts), len(sy.conds)), file=sys.stderr)
