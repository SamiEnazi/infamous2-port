"""python -I natives/spu/gen/gen_j218_ops.py [ops]  (needs the lift: work/port/spu/...; with ops = a dry run)
Generate natives/spu/job218_ops_gen.inc: the op handlers of image 218 through inline_lift.py, callees inlined where
the tool takes them (a refused callee is dropped from the inline set and stays a call).
Its output is made from the game's own code: work on it in work/, never commit it (AGENTS.md)."""
import os, subprocess, sys, re
WT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..')) + '/'
LIFT = WT + 'work/port/spu/jobmod_ab654d30fd90_efe70/spu_recomp.c'
MOD = 'jobmod_ab654d30fd90_efe70'
# handler: callees seen executed (t_opcov.py); kernels with their own natives are never inlined
OPS = [
    (15, 0xA420, '4CA8,4E80,66F8,8578,8608,9838,9900,9A08,11A68,11BE8,120D0,12D90,13000,13640'),
    (16, 0xA828, '4CA8,4E80,66F8,8608,11A68,120D0,12D90,13000,13640'),
    (17, 0xBE58, '4E80,66F8,6778,8578,9838,B6E0,B728,11BE8,13640'),
    (8, 0x11330, '4BF8,11190,13218,13640,13958'),
    (4, 0x4160, ''),
    (6, 0xF328, '13218,13958'),
    (7, 0xF758, '4E80'),
    (10, 0x7220, '66F8'),
    (13, 0xB258, '66F8'),
    (9, 0x6CE0, '66F8,6778,13640,13958'),
    (12, 0x6810, '66F8'),
    (11, 0xB2D0, '66F8'),
]
only = set(int(x) for x in sys.argv[1].split(',')) if len(sys.argv) > 1 else None
out = []
cmds = []
for op, addr, inl in OPS:
    if only and op not in only: continue
    cur = [x for x in inl.split(',') if x]
    while True:
        cmd = [sys.executable, '-I', WT + 'natives/spu/gen/inline_lift.py', LIFT, MOD, '%X' % addr, 'j218op%d' % op, ','.join(cur)]
        r = subprocess.run(cmd, capture_output=True, text=True, encoding='utf-8', errors='replace')
        if r.returncode == 0: break
        m = re.search(r'0x([0-9A-F]+): not straight code', r.stderr + r.stdout)
        if m and m.group(1) in cur:
            cur.remove(m.group(1)); continue
        print('op', op, 'FAILED:', (r.stderr + r.stdout).strip()[-300:]); cur = None; break
    if cur is None: continue
    n = r.stdout.count('\n')
    print('op %d 0x%X: %d lines, inlined %s' % (op, addr, n, ','.join(cur) or '-'))
    out.append(r.stdout)
    cmds.append(' *   python -I natives/spu/gen/inline_lift.py <lift> %s %X j218op%d %s' % (MOD, addr, op, ','.join(cur)))
if not only:
    hdr = ('/* inFAMOUS 2: image 218\'s (%s) graph-op handlers for job218_ops_native.c (included there; one TU).\n'
           ' * Game-derived. GENERATED (2026-12-10) from the lift by:\n%s */\n' % (MOD, '\n'.join(cmds)))
    open(WT + 'natives/spu/job218_ops_gen.inc', 'w', encoding='utf-8', newline='\n').write(hdr + ''.join(out))
    print('written')
