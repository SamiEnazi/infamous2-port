from run import *
import sys
f = sys.argv[1]; lo = int(sys.argv[2], 16); hi = int(sys.argv[3], 16)
R = Runner(f); r = R.r
print('ls0 :', bytes(r.ls0[lo:hi]).hex())
prev = [bytes(R.cpu.ls[lo:hi])]
def tr(cpu, pc, n, i):
    cur = bytes(cpu.ls[lo:hi])
    if cur != prev[0]:
        print('changed before pc %X: %s' % (pc, cur.hex())); prev[0] = cur
R.cpu.trace = tr
R.run()
