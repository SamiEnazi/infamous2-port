# usage: t_vmdump.py <outdir> [set...]: for every character job (program longer than "9 3 0") of the replay sets, the
# local store at the VM's first dispatch (0x56A8) -> <outdir>/<key>.A.ls (256 KB) and at op 0 (0x578C) -> <key>.Z.ls,
# key = FNV-1a 32 of the job's 160-byte kick record (the RunJob parameters), as job218.c's J218_VMSTATE debug path
# names them. Prints key, file, start r1, main's sp.
import sys, os, struct
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from run import *
def fnv(b):
    h = 0x811C9DC5
    for x in b: h = ((h ^ x) * 0x01000193) & 0xFFFFFFFF
    return h
od = sys.argv[1]; os.makedirs(od, exist_ok=True)
want = sys.argv[2:] or None
for s, fs in sets().items():
    if want and s not in want: continue
    for f in fs:
        r0 = load(f)
        if len(prog(r0)) <= 3: continue
        R = Runner(f); cpu = R.cpu; snap = {}
        def tr(c, pc, n, i):
            if pc == 0x56A8 and 'A' not in snap: snap['A'] = bytes(c.ls); snap['sp'] = W(c.r[85])[0] - 160
            elif pc == 0x578C and 'Z' not in snap: snap['Z'] = bytes(c.ls); raise Stop('z')
        cpu.trace = tr
        try: R.run()
        except Stop: pass
        ls0 = R.r.ls0; pp = struct.unpack_from('>I', ls0, 0x1350)[0] & 0x3FFFF
        key = fnv(ls0[pp:pp + 0xA0])
        for k in ('A', 'Z'):
            if k in snap: open(os.path.join(od, '%08X.%s.ls' % (key, k)), 'wb').write(snap[k])
        print('%08X %s %s r1 %X sp %X' % (key, s, os.path.basename(f), struct.unpack('<I', R.r.gpr0[1][:4])[0], snap.get('sp', 0)), flush=True)
