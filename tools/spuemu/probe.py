from run import *
# usage: probe.py PC regs... ; prints regs (word0 hex) at each hit of PC for prop jobs
pc0 = int(sys.argv[1], 16); regs = [int(x) for x in sys.argv[2].split(',')]; mems = sys.argv[3:] if len(sys.argv) > 3 else []
only = os.environ.get('ONLY')
for s, fs in sets().items():
    for f in fs:
        R = Runner(f); p = prog(R.r)
        if len(p) > 3: continue
        if only and only not in f: continue
        hits = []
        def tr(cpu, pc, n, i):
            if pc == pc0:
                t = ' '.join('r%d=%X' % (k, W(cpu.r[k])[0]) for k in regs)
                for m in mems:
                    rk, off, ln = m.split(':'); a = (W(cpu.r[int(rk)])[0] + int(off, 16)) & 0x3FFFF
                    t += ' [r%s+%s]=%s' % (rk, off, bytes(cpu.ls[a:a + int(ln, 16)]).hex())
                hits.append(t)
        R.cpu.trace = tr
        try: R.run()
        except Stop as e: hits.append('STOP %s' % e)
        print(s[-3:], os.path.basename(f)[14:18], len(hits), '|', ' || '.join(hits[:3]))
