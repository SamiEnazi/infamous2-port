# usage: gen_variants.py <func hex> <name> <dumpdir> <outdir> [max variants]: trace-compiles paths of an SPU function
# until every dumped call (t_dumpf.py) runs one: compile the variants chained, run the harness, take the first call
# they all decline, add its path. Writes <outdir>/<name>.h (variants + the chain function <name>).
import os, sys, subprocess, glob
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from run import sets
fa, name, dd, od = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4]
mx = int(sys.argv[5]) if len(sys.argv) > 5 else 8
here = os.path.dirname(os.path.abspath(__file__))
S = sets(); where = {}
for st, fs in S.items():
    for f in fs: where[os.path.basename(f)] = st
calls = []; cnt = {}
n = 0
while os.path.exists('%s/%d.txt' % (dd, n)):
    w = open('%s/%d.txt' % (dd, n)).read().split(); fn = (w[3], w[2])
    calls.append((fn, cnt.get(fn, 0))); cnt[fn] = cnt.get(fn, 0) + 1; n += 1
vs = []
def write():
    body = []
    for v, _ in vs: body.append(open('%s/%s.h' % (od, v)).read())
    body.append('static uint32_t %s(uint8_t* L, const uint32_t in[9][4])\n{\n    uint32_t e = G_DECLINE;' % name)
    for v, _ in vs: body.append('    e = %s(L, in); if (!G_DECLINED(e)) return e;' % v)
    body.append('    return e;\n}\n')
    open('%s/%s.h' % (od, name), 'w').write('\n'.join(body))
k = 0
while True:
    if vs:
        write()
        root = os.path.abspath(os.path.join(here, '..', '..'))   # the worktree: helpers from natives/spu, harness here
        subprocess.run(['gcc', '-O1', '-msse4.1', '-mfma', '-ffp-contract=off', '-I' + od, '-I' + os.path.join(root, 'natives', 'spu'),
                        '-I' + os.path.join(root, 'engine', 'runtime', 'spu'), '-I' + os.path.join(root, 'engine', 'runtime'),
                        '-DGEN_H="%s.h"' % name, '-DGEN_FN=%s' % name, '-o', os.path.join(od, 'tg.exe'),
                        os.path.join(here, 'tg.c')], cwd=od, check=True)
        r = subprocess.run([os.path.join(od, 'tg.exe'), dd, 'x'], cwd=od, capture_output=True, text=True).stdout
        print(r.strip().splitlines()[-1], flush=True)
        dec = [l.split() for l in r.splitlines() if l.startswith('decline at')]
        if not dec or len(vs) >= mx:
            for l in r.splitlines():
                if not l.startswith('decline'): pass
            break
        c = int(dec[0][4].rstrip(')'))
    else: c = 0
    fn, i = calls[c]
    v = '%s_%c' % (name, 97 + len(vs))
    p = subprocess.run([sys.executable, '-I', os.path.join(here, 'sym2c.py'), fn[0], fn[1].replace('.jrec', ''), fa, '0', str(i), v,
                        '%s/%s.h' % (od, v)], capture_output=True, text=True)
    print(v, 'from call', c, fn, i, p.stderr.strip().splitlines()[-1] if p.stderr.strip() else '', p.stdout.strip()[:200], flush=True)
    if p.returncode: break
    vs.append((v, c))
