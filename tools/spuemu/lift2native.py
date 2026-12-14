# lift2native.py -- a lifted SPU function's speculative float runs as a native body (natives/spu).
#
# usage: lift2native.py <spu_recomp.c> <func hex> <C name> <out .inc> <pattern>...
#   <pattern> = <operand text>=<32 hex digits (SPU byte order)>: a shufb pattern operand that is a constant in this
#   function (an ila / cwd result or a constant-table load), e.g. "L28_24=0405060708090a0b0c0d0e0f10111213".
#
# For a straight-line function whose float work sits in the lifter's speculative runs (SPU_LIFT_SPEC_FLOAT): the
# function's statements outside the runs plus each run's fast pass, in order, with
#   - every shufb whose pattern operand is listed made a word shuffle / blend (no generic 32-byte shufb),
#   - the registers as locals (r<N>), written back to ctx->gpr at the end (so a caller sees the lifted registers),
#   - local-store writes deferred to the end (they are done only once every run's fast pass held),
#   - a failed fast pass (SPU_SPEC_OK false) = return 0: nothing written, the caller runs the lifted function.
# The listed patterns are the caller's to check at run time (the .inc names them in its header comment).
# Measured (native/spu2, 2026-12-10): job 201's noise 0x9D98 (228 shufb, all word patterns) made this way ran, and was
# exact, but took the same host time as the lift (11.8% vs 11.6% of replay samples): the shuffles were not its cost
# (clang already folds the ila patterns; the time is the float runs + the 16 serial permutation lookups). Like the
# 218 ops "lift code with locals" result: a speed gain needs a semantic rewrite, not the lift's own statements.
import re, sys

def conv(h): return (h & ~3) | (3 - (h & 3))   # host byte <-> SPU byte inside a quad

def word_plan(pat):
    """pat: 16 SPU-order bytes. -> list of 4 (src, word) with src 'a'/'b', or None if not word-granular."""
    out = []
    for w in range(4):
        p = pat[4 * w:4 * w + 4]
        if any(x >= 0x80 for x in p): return None
        k = p[0] & 31
        if k & 3 or any((p[i] & 31) != k + i for i in range(4)): return None
        out.append(('a' if k < 16 else 'b', (k & 15) // 4))
    return out

def shuf_expr(A, B, plan):
    if A == B: plan = [('a', w) for _, w in plan]
    srcs = {s for s, _ in plan}
    def pshufd(x, ws): return '_mm_shuffle_epi32(%s, %d)' % (x, ws[0] | ws[1] << 2 | ws[2] << 4 | ws[3] << 6)
    if len(srcs) == 1:
        x = 'X(%s)' % (A if 'a' in srcs else B)
        ws = [w for _, w in plan]
        e = x if ws == [0, 1, 2, 3] else pshufd(x, ws)
        return 'U(%s)' % e
    wa = [w if s == 'a' else 0 for s, w in plan]; wb = [w if s == 'b' else 0 for s, w in plan]
    ea = 'X(%s)' % A if wa == [0, 1, 2, 3] else pshufd('X(%s)' % A, wa)
    eb = 'X(%s)' % B if wb == [0, 1, 2, 3] else pshufd('X(%s)' % B, wb)
    m = 0
    for i, (s, _) in enumerate(plan):
        if s == 'b': m |= 3 << (2 * i)
    return 'U(_mm_blend_epi16(%s, %s, %d))' % (ea, eb, m)

def main():
    src, fa, cname, outp = sys.argv[1], int(sys.argv[2], 16), sys.argv[3], sys.argv[4]
    pats = {}
    for a in sys.argv[5:]:
        k, v = a.split('='); pats[k] = word_plan(bytes.fromhex(v))
        if pats[k] is None: sys.exit('pattern %s is not word-granular' % k)
    lines = open(src).read().split('\n')
    hdr = re.compile(r'^void \w+_spu_func_%08X\(spu_context\* ctx\) \{' % fa)
    i0 = next(i for i, l in enumerate(lines) if hdr.match(l))
    i1 = next(i for i in range(i0 + 1, len(lines)) if lines[i].startswith('void ') or lines[i] == '}')
    body = lines[i0 + 1:i1]
    decl = body[0].strip(); assert decl.startswith('u128 ')
    out, regs, defer, mode = [], set(), [], 'top'
    for l in body[1:]:
        s = l.strip()
        if not s: continue
        if s.startswith('{ spu_spec_acc _sa'): mode = 'pre'; out.append('{ spu_spec_acc _sa = SPU_SPEC_INIT();'); continue
        if mode == 'pre':
            assert s.startswith('if (__builtin_expect(spu_spec_fail'), s; mode = 'spec'; continue
        if mode == 'spec':
            if s.startswith('u128 _n') or s.startswith('spu_spec_sv'): out.append(s); continue
            m = re.match(r'if \(__builtin_expect\(SPU_SPEC_OK\(_sa\), 1\)\) \{?\s*(.*?)\s*goto spu_spec_done_\d+;\s*\}?$', s)
            if m:
                tail = m.group(1)
                out.append('if (!SPU_SPEC_OK(_sa)) return 0;')
                if tail: out.append(tail)
                out.append('}'); mode = 'skip'; continue
        if mode == 'skip':
            if re.match(r'spu_spec_done_\d+:;\s*\}', s): mode = 'top'
            continue
        if s.startswith('SPU_RET(ctx)'): continue
        if s.startswith('spu_ls_write128('): defer.append(s); continue
        out.append(s)
    # rewrite statements
    res = []
    for s in out:
        s = re.sub(r'SPU_SPEC_SAVE\(ctx, (\d+)\)', r'X(r\1)', s)
        def shuf(m):
            A, B, P = m.group(1), m.group(2), m.group(3)
            return shuf_expr(A, B, pats[P]) if P in pats else m.group(0)
        s = re.sub(r'spu_shufb\(([^,()]+), ([^,()]+), ([^,()]+)\)', shuf, s)
        for n in re.findall(r'ctx->gpr\[(\d+)\] =', s): regs.add(int(n))
        res.append(s)
    used = set()
    for s in res + defer: used |= {int(n) for n in re.findall(r'ctx->gpr\[(\d+)\]', s)}
    fix = lambda s: re.sub(r'ctx->gpr\[(\d+)\]', r'r\1', s)
    o = open(outp, 'w', newline='\n')
    o.write('/* generated by tools/spuemu/lift2native.py from %s, function 0x%X: do not edit.\n' % (src.replace('\\', '/').split('/work/')[-1], fa))
    o.write(' * constant shufb patterns assumed (the caller checks them): %s */\n' % ' '.join(sorted(pats)))
    o.write('static inline __attribute__((always_inline)) int %s(spu_context* ctx)\n{\n' % cname)
    o.write('    %s\n' % decl)
    o.write('    u128 %s;\n' % ', '.join('r%d = ctx->gpr[%d]' % (n, n) for n in sorted(used)))
    for s in res: o.write('    %s\n' % fix(s))
    o.write('    /* every fast pass held: the deferred stores, then the registers */\n')
    for s in defer: o.write('    %s\n' % fix(s))
    for n in sorted(regs): o.write('    ctx->gpr[%d] = r%d;\n' % (n, n))
    o.write('    return 1;\n}\n')
    o.close()
    print('%s: %d statements, %d registers written, %d stores deferred, %d constant shuffles' %
          (cname, len(res), len(regs), len(defer), sum(s.count('_mm_shuffle_epi32') + s.count('_mm_blend_epi16') + s.count('U(X(') for s in res)))

if __name__ == '__main__':
    main()
