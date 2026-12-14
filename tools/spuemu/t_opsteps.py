# usage: t_opsteps.py <set> [n]: SPU instructions per part of the first n character jobs of a set: phase A (and
# within it the pose blend 0x16320.., the clip sampler 0x18EC0..), each VM op handler, op 0
import sys, os, collections
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from run import *
H = {0x4200: 3, 0x4160: 4, 0xF0E0: 5, 0xF328: 6, 0xF758: 7, 0x11330: 8, 0x6CE0: 9, 0x7220: 10, 0xB2D0: 11, 0x6810: 12,
     0xB258: 13, 0xEFD0: 14, 0xA420: 15, 0xA828: 16, 0xBE58: 17, 0x578C: 0}
fs = [f for f in sets()[sys.argv[1]] if len(prog(load(f))) > 3][:int(sys.argv[2]) if len(sys.argv) > 2 else 3]
for f in fs:
    R = Runner(f); cur = ['A']; c = collections.Counter()
    def tr(cpu, pc, n, i):
        if pc in H: cur[0] = 'op%d' % H[pc]
        elif pc == 0x56A8: cur[0] = 'vm'
        k = cur[0]
        if k == 'A':
            if 0x16320 <= pc < 0x17280: k = 'A.blend'
            elif 0x18EC0 <= pc < 0x1A000: k = 'A.clip'
        c[k] += 1
    R.cpu.trace = tr
    try: R.run()
    except Stop: pass
    print(os.path.basename(f)[13:17], sum(c.values()), ' '.join('%s %d' % kv for kv in sorted(c.items(), key=lambda x: -x[1])))
