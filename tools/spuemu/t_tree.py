# usage: t_tree.py <jrec> [maxdepth] [stop_pc]: the call tree of a recorded job (calls into the image >= 0x4000 and the
# job manager's < 0x4000), with r3..r8 word 0 at each call and r3 at its return; GETs / PUTs as they happen.
import sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from run import *
f = sys.argv[1]; md = int(sys.argv[2]) if len(sys.argv) > 2 else 99; stop = int(sys.argv[3], 16) if len(sys.argv) > 3 else -1
R = Runner(f); cpu = R.cpu; stk = []
def oc(c, frm, to):
    if len(stk) < md: print('  ' * len(stk) + '%05X -> %05X (%s)' % (frm, to, ' '.join('%X' % W(c.r[k])[0] for k in range(3, 9))))
    stk.append(((frm + 4) & 0x3FFFC, to))
cpu.on_call = oc
chan0 = R.chan
def chan(c, kind, ch, v):
    r = chan0(c, kind, ch, v)
    if kind == 'wrch' and ch == 21 and len(stk) < md + 1:
        print('  ' * len(stk) + 'DMA cmd %X at %05X' % (v, c.pc - 4))
    return r
cpu.on_chan = chan
def tr(c, pc, n, i):
    while stk and pc == stk[-1][0]:
        ret, to = stk.pop()
        if len(stk) < md: print('  ' * len(stk) + '  <- %05X r3=%X' % (to, W(c.r[3])[0]))
    if pc == stop: raise Stop('stop pc')
cpu.trace = tr
try: R.run()
except Stop as e: print('STOP', e)
