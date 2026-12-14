# t213.py -- job 213 (physics body narrowphase) recordings on the Python SPU emulator (2026-12-10, inf2-perf).
# The c213only recordings were made with the native job runner (wws_native.c), whose LoadNextJob 0x1760 is a host
# function: run.py's Runner alone stops with "chan mismatch" there. Runner213 runs 0x1760 as wws_native.c does.
# usage:
#   t213.py prof <jrec|dir>...                 per-function self / inclusive SPU instructions and call counts
#   t213.py tree <jrec> <depth> [hide,..]      call tree (r3..r8 at each call, step count), hiding the subtrees of the
#                                              hex addresses given (e.g. 103B8,FE00 for the walk)
#   t213.py pairs <jrec|dir>...                per job: steps, where stage 1 ends (signature 0x59A8), the PUTs and the
#                                              pair routines the contact phase calls (B798 edges, A9D0 / 93F0 by kind)
#   t213.py dump <jrec> <func> <regs> <bytes> [n]  LS at the registers' addresses at the n-th call of func
import sys, os, glob, struct, collections
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from run import Runner
from spu import W, FW

def Runner213(path):
    R = Runner(path); cpu = R.cpu; orig = cpu.step
    def L32(a): return struct.unpack_from('>I', cpu.ls, a)[0]
    def step():
        if cpu.pc == 0x1760:                          # wws_native.c api_load_next_job
            for k in range(4): struct.pack_into('>I', cpu.ls, 0x12B0 + 4 * k, 2)
            struct.pack_into('>H', cpu.ls, 0x1440 + L32(0x12E0) * 32 + 4, L32(0x13B0) & 0xFFFF)
            cpu.r[3] = FW([L32(0x12A0 + 4 * k) for k in range(4)])
            cpu.pc = W(cpu.r[0])[0] & 0x3FFFC; cpu.steps += 1; return
        orig()
    cpu.step = step
    return R

def files(args):
    out = []
    for a in args: out += sorted(glob.glob(os.path.join(a, '*.jrec'))) if os.path.isdir(a) else [a]
    return out

def prof(args):
    S, I, C = collections.Counter(), collections.Counter(), collections.Counter(); tot = 0
    for f in files(args):
        R = Runner213(f); cpu = R.cpu; stk = [(None, R.r.entry, 0)]
        def oc(c, frm, to): stk.append(((frm + 4) & 0x3FFFC, to, c.steps)); C[to] += 1
        def tr(c, pc, n, i):
            while len(stk) > 1 and pc == stk[-1][0]:
                _, to, s0 = stk.pop(); I[to] += c.steps - s0
            S[stk[-1][1]] += 1
        cpu.on_call = oc; cpu.trace = tr; R.run(); tot += cpu.steps
    print('jobs', len(files(args)), 'instructions', tot)
    for a, v in sorted(S.items(), key=lambda x: -x[1])[:45]:
        print('%05X self %5.1f%%  incl %5.1f%%  calls %d' % (a, 100 * v / tot, 100 * I[a] / tot, C[a]))

def tree(f, md, hide):
    R = Runner213(f); cpu = R.cpu; stk = []
    def hidden(): return any(t in hide for _, t in stk)
    def oc(c, frm, to):
        if len(stk) < md and not hidden():
            print('  ' * len(stk) + '%05X -> %05X (%s) @%d' % (frm, to, ' '.join('%X' % W(c.r[k])[0] for k in range(3, 9)), c.steps))
        stk.append(((frm + 4) & 0x3FFFC, to))
    def tr(c, pc, n, i):
        while stk and pc == stk[-1][0]:
            _, to = stk.pop()
            if len(stk) < md and not hidden(): print('  ' * len(stk) + '  <- %05X r3=%X' % (to, W(c.r[3])[0]))
    cpu.on_call = oc; cpu.trace = tr; R.run(); print('steps', cpu.steps)

KEY = {0x59A8, 0xB798, 0xA9D0, 0x93F0, 0x80D8, 0x89C0, 0xB150, 0x75B0, 0x10C88, 0xD088}
def pairs(args):
    agg = collections.Counter()
    for f in files(args):
        R = Runner213(f); cpu = R.cpu; seq = []; st1 = [0]
        def oc(c, frm, to):
            if to == 0x59A8: st1[0] = c.steps
            elif to in KEY: seq.append('%X<%X>' % (to, frm))
        cpu.on_call = oc; R.run()
        cnt = collections.Counter(seq); key = ' '.join('%s x%d' % kv for kv in sorted(cnt.items()))
        agg[key] += 1
        print(os.path.basename(f), 'steps', cpu.steps, 'stage1', st1[0], 'PUTs', [(hex(b), c) for a, b, c, d in R.puts], key)
    for k, v in agg.most_common(): print('%3d  %s' % (v, k))

class Done(Exception): pass
def dump(f, func, regs, n, which):
    R = Runner213(f); cpu = R.cpu; hit = [0]
    def oc(c, frm, to):
        if to != func: return
        hit[0] += 1
        if hit[0] - 1 != which: return
        print('call %X from %X' % (to, frm), ' '.join('r%d=%X' % (k, W(c.r[k])[0]) for k in range(3, 10)))
        for rg in regs:
            a = W(c.r[int(rg)])[0] & 0x3FFF0
            print('-- r%s -> %05X' % (rg, a))
            for o in range(0, n, 16):
                ws = struct.unpack_from('>4I', c.ls, a + o); fs = struct.unpack_from('>4f', c.ls, a + o)
                print('  +%03X %08X %08X %08X %08X   %s' % ((o,) + ws + (' '.join('%.5g' % x for x in fs),)))
        raise Done()
    cpu.on_call = oc
    try: R.run()
    except Done: pass

if __name__ == '__main__':
    a = sys.argv[1:]
    if a[0] == 'prof': prof(a[1:])
    elif a[0] == 'tree': tree(a[1], int(a[2]), {int(x, 16) for x in a[3].split(',')} if len(a) > 3 else set())
    elif a[0] == 'pairs': pairs(a[1:])
    elif a[0] == 'dump': dump(a[1], int(a[2], 16), a[3].split(','), int(a[4], 16), int(a[5]) if len(a) > 5 else 0)
