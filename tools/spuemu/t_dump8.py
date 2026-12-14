# usage: t_dump8.py <outdir> [max] [handler hex] [return hex]: for character jobs, the LS + r3/r4 at each call of
# a handler (default op 8 0x11330, returning to 0x5B64) and the LS when it returns; files <outdir>/<n>_in.bin, _out.bin, .txt
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from run import *
out = sys.argv[1]; mx = int(sys.argv[2]) if len(sys.argv) > 2 else 8
H = int(sys.argv[3], 16) if len(sys.argv) > 3 else 0x11330
RET = int(sys.argv[4], 16) if len(sys.argv) > 4 else 0x5B64
os.makedirs(out, exist_ok=True)
n = 0
for s, fs in sets().items():
    for f in fs:
        if n >= mx: break
        R = Runner(f); st = {'in': None}
        def tr(cpu, pc, k, i):
            global n
            if pc == H and st['in'] is None:
                st["in"] = (bytes(cpu.ls), W(cpu.r[3])[0], W(cpu.r[4])[0], W(cpu.r[1])[0], W(cpu.r[5])[0])
            elif pc == RET and st['in'] is not None:
                ls, r3, r4, r1, r5 = st["in"]
                tag = '%s/%d' % (out, n)
                open(tag + '_in.bin', 'wb').write(ls); open(tag + '_out.bin', 'wb').write(bytes(cpu.ls))
                open(tag + '.txt', 'w').write('%X %X %X %X %s %X' % (r3, r4, r1, W(cpu.r[3])[0], os.path.basename(f), r5) + chr(10))
                n += 1; st['in'] = None
                if not os.environ.get('ALLCALLS'): raise Stop('done')
        R.cpu.trace = tr
        try: R.run()
        except Stop: pass
print(n, 'dumps')
