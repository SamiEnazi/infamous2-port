# usage: t_vmreaddiff.py <dumpdir> [n]: per character job, the 16-byte lines the VM + op 0 READ (t_vmstate.py's origins
# other than the VM's own stores) where <key>.M.ls (job218.c's phase A, J218_VMCMP_ALL=2) differs from <key>.A.ls
import sys, os, struct
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from run import *
d = sys.argv[1]; lim = int(sys.argv[2]) if len(sys.argv) > 2 else 99
keys = {}
for ln in open(os.path.join(d, '..', 'vmd.txt')):
    p = ln.split(); keys[(p[1], p[2])] = p[0]
done = 0
for s, fs in sets().items():
    for f in fs:
        k = keys.get((s, os.path.basename(f)))
        if not k or not os.path.exists(os.path.join(d, k + '.M.ls')): continue
        A = open(os.path.join(d, k + '.A.ls'), 'rb').read(); M = open(os.path.join(d, k + '.M.ls'), 'rb').read()
        r = load(f); R = Runner(f); ph = ['A']; rd = {}; last = {}
        def tr(c, pc, n, i):
            if pc == 0x56A8 and ph[0] == 'A': ph[0] = 'V'
        R.cpu.trace = tr
        lq0, sq0 = R.cpu.lq, R.cpu.sq
        def lq(a):
            b = a & 0x3FFF0
            if ph[0] == 'V' and b not in last: rd[b] = 1
            return lq0(a)
        def sq(a, v):
            if ph[0] == 'V': last[a & 0x3FFF0] = 1
            return sq0(a, v)
        R.cpu.lq = lq; R.cpu.sq = sq
        try: R.run()
        except Stop: pass
        bad = [a for a in sorted(rd) if A[a:a + 16] != M[a:a + 16]]
        out = []
        for a in bad:
            if out and out[-1][1] == a: out[-1][1] = a + 16
            else: out.append([a, a + 16])
        print(s, os.path.basename(f)[13:17], k, ' '.join('%05X-%05X' % tuple(x) for x in out[:12]))
        done += 1
        if done >= lim: sys.exit()
