from run import *
import sys
f = sys.argv[1]
R = Runner(f); r = R.r
R.run()
ls = R.cpu.ls
def hx(a, n):
    for o in range(0, n, 16): print('  %05X: %s' % (a + o, ' '.join(bytes(ls[a+o+k:a+o+k+4]).hex() for k in range(0, 16, 4))))
for spec in sys.argv[2:]:
    if spec.startswith('find:'):
        pat = bytes.fromhex(spec[5:]); o = 0
        while True:
            o = bytes(ls).find(pat, o)
            if o < 0: break
            print('found %s at %X' % (spec[5:], o)); o += 1
    else:
        a, n = spec.split(':'); print(spec); hx(int(a, 16), int(n, 16))
