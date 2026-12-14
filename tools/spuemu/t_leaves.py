# usage: t_leaves.py: every character leaf's clip header (from the recorded GETs): skeleton vs clip joints / channels,
# weight bytes, header / data sizes
import sys, os, struct
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from run import *
for s, fs in sets().items():
    for f in fs:
        r = load(f)
        if len(prog(r)) <= 3: continue
        R = Runner(f); gets = {}
        orig = R.chan
        def chan(cpu, kind, ch, v):
            x = orig(cpu, kind, ch, v)
            if kind == 'wrch' and ch == 21:
                d = R.evs[R.k - 1]
                if d[0] == 4 and d[7]: gets[d[4]] = R.r.data[d[8]:d[8] + d[7]]
            return x
        R.cpu.on_chan = chan
        def tr(c, pc, n, i):
            if pc == 0x56A8: raise Stop('vm')
        R.cpu.trace = tr
        try: R.run()
        except Stop: pass
        ls = r.ls0; rig = r.B[1]['lsa']; u = lambda a: struct.unpack_from('>H', ls, a)[0]
        sk = rig + 4 + u(rig + 4); NJ = u(sk + 0x10); NU = u(sk + 0x12)
        pp = struct.unpack_from('>I', ls, 0x1350)[0] & 0x3FFFF; kp = ls[pp:pp + 0xA0]
        nl = struct.unpack_from('>H', kp, 0x8E)[0]; cl = r.B[2]['lsa']
        for k in range(nl):
            e = ls[cl + 16 * k: cl + 16 * k + 16]
            hea = struct.unpack_from('>I', e, 0)[0]; hsz = struct.unpack_from('>H', e, 4)[0]
            H = gets.get(hea)
            if H is None: print(s, os.path.basename(f)[13:17], 'no header'); continue
            cJ = struct.unpack_from('>H', H, 0xE)[0]; cU = struct.unpack_from('>I', H, 0x30)[0]; wsz = struct.unpack_from('>I', H, 0x28)[0]
            print(s, os.path.basename(f)[13:17], 'NJ', NJ, 'cJ', cJ, 'NU', NU, 'cU', cU, 'wsz %X hsz %X' % (wsz, hsz))
