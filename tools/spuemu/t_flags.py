# usage: t_flags.py: per character job, at each type-0 blend (0x16320): the weight pointers passed (0 = slot flag bit 0 off)
import sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from run import *
for s, fs in sets().items():
    for f in fs:
        r = load(f)
        if len(prog(r)) <= 3: continue
        R = Runner(f); out = []
        def tr(c, pc, n, i):
            if pc == 0x16320: out.append('%X/%X/%X' % (W(c.r[4])[0], W(c.r[6])[0], W(c.r[8])[0]))
            if pc == 0x56A8: raise Stop('vm')
        R.cpu.trace = tr
        try: R.run()
        except Stop: pass
        print(s, os.path.basename(f)[13:17], ' '.join(out))
