# usage: t_mut.py [out]: the quadwords of the job image's data (0x1D000..0x1F000, < 0x4000) that are NOT constant:
# written by a store or a DMA during any recorded job, or different between the jobs' starting images. sym2c.py loads
# those from the LS (the rest of the range it takes as constants). Writes mutable.txt next to this file.
import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from run import *
def inr(a): return a < 0x4000 or 0x1D000 <= a < 0x1F000
mut = set(); first = None
for st, fs in sets().items():
    for f in fs:
        R = Runner(f); cpu = R.cpu
        if first is None: first = bytes(cpu.ls)
        else: mut.update(a for a in list(range(0, 0x4000, 16)) + list(range(0x1D000, 0x1F000, 16)) if cpu.ls[a:a + 16] != first[a:a + 16])
        sq0 = cpu.sq
        def sq(a, v, sq0=sq0):
            if inr(a): mut.add(a & ~15)
            return sq0(a, v)
        cpu.sq = sq
        start = bytes(cpu.ls)
        try: R.run()
        except Stop: pass
        mut.update(a for a in list(range(0, 0x4000, 16)) + list(range(0x1D000, 0x1F000, 16)) if cpu.ls[a:a + 16] != start[a:a + 16])
out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), 'mutable.txt')
open(out, 'w').write(' '.join('%X' % a for a in sorted(mut)) + chr(10))
print(len(mut), 'mutable quadwords:', ' '.join('%X' % a for a in sorted(mut))[:400])
