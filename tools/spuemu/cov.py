# coverage of module code for given jobs, excluding native kernels' subtrees; prints executed instrs in address order
from run import *
import collections, re
EXCL = {0x18EC0, 0x179C0, 0x17780, 0x18B80, 0x16320, 0x13FC0, 0x1D8E8, 0x1DAC0}
dis = {}
for l in open(os.environ["J218_DIS"]):
    m = re.match(r'([0-9A-F]{8}):\s+[0-9A-F]{8}\s+(\S+)\s*(.*)', l)
    if m: dis[int(m.group(1), 16)] = (m.group(2), re.sub(r'\s+', ' ', m.group(3)))
cnt = collections.Counter()
for f in sys.argv[1:]:
    R = Runner(f); mute = [None]
    def oc(cpu, frm, to):
        if mute[0] is None and (to in EXCL or to < 0x4000): mute[0] = (frm + 4) & 0x3FFFC
    def tr(cpu, pc, n, i):
        if mute[0] is not None:
            if pc == mute[0]: mute[0] = None
            else: return
        cnt[pc] += 1
    R.cpu.on_call = oc; R.cpu.trace = tr
    try: R.run()
    except Stop as e: print('STOP', e)
prev = None
for pc in sorted(cnt):
    if prev is not None and pc != prev + 4: print('   ...')
    op, arg = dis.get(pc, ('?', ''))
    if op not in ('nop', 'lnop', 'hbr', 'hbrr', 'hbra', 'hbrp'): print('%05X %4d %s %s' % (pc, cnt[pc], op, arg))
    prev = pc
print('unique', len(cnt))
