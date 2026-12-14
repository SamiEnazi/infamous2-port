# usage: sym_range.py <set> <file-substring> <from pc hex> <to pc hex> [nth] : sym.py's symbolic shadow over a stretch of
# straight code (callees included) from the nth time pc == from to the next time pc == to; prints the expressions of
# every word stored at or above the stretch's sp (main's frame, the job state S, ...) and the branch conditions.
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from sym import *
st, sub, fa, ta = sys.argv[1], sys.argv[2], int(sys.argv[3], 16), int(sys.argv[4], 16)
nth = int(sys.argv[5]) if len(sys.argv) > 5 else 0
f = [x for x in sets()[st] if sub in x][0]
R = Runner(f); box = {'sy': None, 'k': 0, 'done': False}
def tr(cpu, pc, n, i):
    sy = box['sy']
    if sy is None:
        if pc == fa:
            if box['k'] == nth:
                sp = W(cpu.r[1])[0]; box['sy'] = Sym(cpu, sp - 0x4000, sp); box['sp'] = sp
                box['in'] = {k: W(cpu.r[k]) for k in range(0, 128)}
            box['k'] += 1
        return
    if box['done']: return
    if pc == ta: box['done'] = True; raise Stop('ret')
    sy.post()
    sy.step(cpu, pc, n, i)
R.cpu.trace = tr
try: R.run()
except Stop as e:
    if str(e) != 'ret': print('STOP', e)
sy = box['sy']
roots = [v for _, _, v in sy.stores if not isinstance(v, tuple)] + [c[2] for c in sy.conds]
t, lines, walk = fmt(sy, roots)
outs = []
for pc, wa, v in sy.stores: outs.append('%05X: [0x%05X] = %s' % (pc, wa, t(v) if not isinstance(v, tuple) else ctxt(v[1])))
for pc, n, v, conc in sy.conds: outs.append('%05X: %s on %s (was %X)' % (pc, n, t(v), conc))
for l in lines: print(l)
for o in outs: print(o)
