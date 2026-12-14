# usage: t_callcnt.py <hex addr>...: per character job, how often each address is called (on_call targets) and
# whether pcs in the list are executed (trace)
import sys, os, collections
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from run import *
A = [int(x, 16) for x in sys.argv[1:]]; tot = collections.Counter()
for s, fs in sets().items():
    for f in fs:
        if len(prog(load(f))) <= 3: continue
        R = Runner(f); c = collections.Counter()
        def tr(cpu, pc, n, i):
            if pc in A: c[pc] += 1
            if pc == 0x56A8: raise Stop('vm')
        R.cpu.trace = tr
        try: R.run()
        except Stop: pass
        tot.update(c)
        print(s, os.path.basename(f)[13:17], ' '.join('%X:%d' % (a, c[a]) for a in A), flush=True)
print('total', ' '.join('%X:%d' % (a, tot[a]) for a in A))
