# usage: t_sdump.py <jrec>...: job 218's state S (sp+160 of main, 400 B) and the stream state R (sp+32) at the VM's first
# dispatch (0x56A8), as words, with the job's buffer LSAs and kick words (to read each field's formula off the data)
import sys, os, struct
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from run import *
for f in sys.argv[1:]:
    R = Runner(f); cpu = R.cpu; snap = {}
    def tr(c, pc, n, i):
        if pc == 0x56A8 and not snap: snap['ls'] = bytes(c.ls); snap['sp'] = W(c.r[85])[0] - 160; raise Stop('vm')
    cpu.trace = tr
    try: R.run()
    except Stop: pass
    if not snap: print(os.path.basename(f), 'no VM'); continue
    ls = snap['ls']; sp = snap['sp']; S = sp + 160
    w = lambda a: struct.unpack_from('>I', ls, a)[0]
    print(os.path.basename(f), 'sp %X S %X bufs %s' % (sp, S, ' '.join('%d:%X+%X' % (k, v['lsa'], v['size']) for k, v in R.r.B.items())))
    print('  S ', ' '.join('%03X:%08X' % (o, w(S + o)) for o in range(0, 400, 4)))
    print('  R ', ' '.join('%02X:%08X' % (o, w(sp + 32 + o)) for o in range(0, 32, 4)))
    print('  sp', ' '.join('%03X:%08X' % (o, w(sp + o)) for o in range(0x40, 0xA0, 4)), '|', ' '.join('%03X:%08X' % (o, w(sp + o)) for o in range(0x1C0, 0x230, 4)))
