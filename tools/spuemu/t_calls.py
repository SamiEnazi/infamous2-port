from run import *
import sys
tg = {int(x, 16) for x in sys.argv[2].split(',')}
R = Runner(sys.argv[1]); out = []
def oc(cpu, frm, to):
    if to in tg: out.append('%X<-%X(%s)' % (to, frm, ','.join('%X' % W(cpu.r[k])[0] for k in range(3, 13))))
R.cpu.on_call = oc
R.run()
for o in out[:int(sys.argv[3]) if len(sys.argv) > 3 else 99]: print(o)
