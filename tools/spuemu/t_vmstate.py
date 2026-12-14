# usage: t_vmstate.py <jrec> [dumpdir]
# Job 218 phases: A = start .. the VM's first dispatch (0x56A8), VM = .. op 0 (0x578C), Z = op 0 .. end.
# Prints, per phase, which local-store lines were written (stores / GETs) and, for the VM and Z phases, where every
# line they READ last came from (the start LS, phase A's stores or GETs, the VM's own) as merged ranges; the
# registers at the first dispatch. With dumpdir: writes <name>.A.ls / .vm.ls (256 KB each, the LS at the VM's first
# dispatch and at op 0) and <name>.regs (r1, r3..r6 at the first dispatch).
import sys, os, struct, collections
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from run import *

def ranges(lines):
    out = []; prev = None
    for a in sorted(lines):
        if prev is not None and a == out[-1][1]: out[-1][1] = a + 16
        else: out.append([a, a + 16])
        prev = a
    return out
def fmt(rs, lim=400): return ' '.join('%05X-%05X' % (a, b) for a, b in rs[:lim]) + (' ...(%d)' % len(rs) if len(rs) > lim else '')

f = sys.argv[1]; dd = sys.argv[2] if len(sys.argv) > 2 else None
R = Runner(f); cpu = R.cpu
ph = ['A']; owner = {}          # line -> (phase, 'st' | 'dma')
reads = collections.defaultdict(lambda: collections.defaultdict(set))   # phase -> origin -> lines
writes = collections.defaultdict(lambda: collections.defaultdict(set))
snap = {}; regs = {}
lq0, sq0 = cpu.lq, cpu.sq
def lq(a):
    a &= 0x3FFF0; o = owner.get(a, ('start', ''))
    if ph[0] != 'A': reads[ph[0]]['%s.%s' % o].add(a)
    return lq0(a)
def sq(a, v):
    a &= 0x3FFF0; owner[a] = (ph[0], 'st'); writes[ph[0]]['st'].add(a); return sq0(a, v)
cpu.lq = lq; cpu.sq = sq
chan0 = R.chan
def chan(c, kind, ch, v):
    before = bytes(c.ls)
    r = chan0(c, kind, ch, v)
    if kind == 'wrch' and ch == 21:
        after = c.ls
        for a in range(0, LS, 16):
            if before[a:a + 16] != after[a:a + 16]: owner[a] = (ph[0], 'dma'); writes[ph[0]]['dma'].add(a)
    return r
cpu.on_chan = chan
def tr(c, pc, n, i):
    if pc == 0x56A8 and ph[0] == 'A':
        ph[0] = 'VM'; snap['A'] = bytes(c.ls)
        regs['A'] = {k: W(c.r[k]) for k in (0, 1, 3, 4, 5, 6, 80, 81, 82, 83, 84, 85, 86, 87)}
    elif pc == 0x578C and ph[0] == 'VM':
        ph[0] = 'Z'; snap['VM'] = bytes(c.ls)
        regs['VM'] = {k: W(c.r[k]) for k in (0, 1, 3, 4, 5, 6, 80, 81, 82, 83, 84, 85, 86, 87)}
cpu.trace = tr
R.run()
r = R.r
print(os.path.basename(f), 'steps', cpu.steps, 'bufs', {k: '%X+%X' % (v['lsa'], v['size']) for k, v in r.B.items()})
print('r1 at start %08X' % W(cpu.r[1])[0] if False else '', 'start r1 %X' % struct.unpack('<4I', r.gpr0[1])[0])
for p in ('A', 'VM', 'Z'):
    for k in ('st', 'dma'):
        if writes[p][k]: print('%-2s writes %-3s' % (p, k), fmt(ranges(writes[p][k])))
for p in ('VM', 'Z'):
    for k in sorted(reads[p]): print('%-2s reads from %-8s' % (p, k), fmt(ranges(reads[p][k])))
for p in regs: print('regs at', p, ' '.join('r%d=%s' % (k, '/'.join('%X' % x for x in v)) for k, v in regs[p].items()))
if dd:
    os.makedirs(dd, exist_ok=True); b = os.path.join(dd, os.path.basename(f)[:-5])
    for p in snap: open(b + '.%s.ls' % p, 'wb').write(snap[p])
    open(b + '.regs', 'w').write(repr(regs))
