# usage: t_dumpf.py <outdir> <func hex> [max]: every call of an SPU function in every set: the LS at entry and at
# return, and r3..r11 (4 words each), r1, return r3. files <outdir>/<n>_in.bin, _out.bin, <n>.txt
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from run import *
out = sys.argv[1]; F = int(sys.argv[2], 16); mx = int(sys.argv[3]) if len(sys.argv) > 3 else 100000
os.makedirs(out, exist_ok=True)
n = 0
for s, fs in sets().items():
    for f in fs:
        if n >= mx: break
        R = Runner(f); st = {'in': None}
        def tr(cpu, pc, k, i):
            global n
            if pc == F and st['in'] is None:
                st['in'] = (bytes(cpu.ls), [W(cpu.r[r]) for r in range(3, 12)], W(cpu.r[1])[0], W(cpu.r[0])[0])
            elif st['in'] is not None and pc == st['in'][3] and W(cpu.r[1])[0] == st['in'][2]:
                ls, rr, r1, ret = st['in']
                tag = '%s/%d' % (out, n)
                open(tag + '_in.bin', 'wb').write(ls); open(tag + '_out.bin', 'wb').write(bytes(cpu.ls))
                open(tag + '.txt', 'w').write('%X %X %s %s %s' % (r1, W(cpu.r[3])[0], os.path.basename(f), s,
                                              ' '.join('%X' % w for v in rr for w in v)) + chr(10))
                n += 1; st['in'] = None
                if n >= mx: raise Stop('done')
        R.cpu.trace = tr
        try: R.run()
        except Stop: pass
print(n, 'dumps')
