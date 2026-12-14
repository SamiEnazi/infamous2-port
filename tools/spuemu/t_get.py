from run import *
import sys
f = sys.argv[1]
R = Runner(f); r = R.r
print('B', {k: {a: (hex(b) if isinstance(b, int) else b) for a, b in v.items()} for k, v in r.B.items()})
gets = []
orig = R.chan
def chan(cpu, kind, ch, v):
    k0 = R.k
    x = orig(cpu, kind, ch, v)
    if kind == 'wrch' and ch == 21:
        d = R.evs[R.k - 1]
        gets.append('%s pc=%X cmd=%X lsa=%X ea=%X sz=%X' % ('MFC' if d[0] == 4 else 'AT', cpu.pc - 4, d[2], d[3], d[4], d[5]))
    return x
R.cpu.on_chan = chan
R.run()
for g in gets: print(g)
