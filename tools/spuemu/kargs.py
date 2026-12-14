from run import *
K = {0x18EC0:'clip', 0x179C0:'fk', 0x17780:'mat', 0x18B80:'skin', 0x16320:'blend', 0x13FC0:'copyq', 0x1D8E8:'memmove', 0x1DAC0:'memset', 0x4F60:'to44', 0x5814:'root'}
for s, fs in sets().items():
    for f in fs:
        R = Runner(f); p = prog(R.r)
        if len(p) > 3: continue
        out = []
        def oc(cpu, frm, to):
            if to in K: out.append('%s(%s)' % (K[to], ','.join('%X' % W(cpu.r[k])[0] for k in range(3, 10))))
        R.cpu.on_call = oc
        R.run()
        ls = R.r.ls0; B = R.r.B; rig = B[1]['lsa']; cl = B[2]['lsa']
        print(s[-3:], os.path.basename(f)[14:18], ''.join(map(str, p)), 'nb', u16(ls, rig + 2), 'cl', ls[cl:cl + B[2]['size']].hex())
        print('     ', ' '.join(out))
