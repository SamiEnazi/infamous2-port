from run import *
import collections
H = {0x578C:0, 0x4200:3, 0x4160:4, 0xF0E0:5, 0xF328:6, 0xF758:7, 0x11330:8, 0x6CE0:9, 0x7220:10, 0xB2D0:11, 0x6810:12, 0xB258:13, 0xEFD0:14, 0xA420:15, 0xA828:16, 0xBE58:17}
EXCL = {0x18EC0, 0x179C0, 0x17780, 0x18B80, 0x16320, 0x13FC0, 0x1D8E8, 0x1DAC0, 0x17280}
uniq = collections.defaultdict(set); dyn = collections.Counter(); calls = collections.defaultdict(set); gets = collections.Counter()
fs = sets(); pick = [f for s in fs for f in fs[s] if len(prog(load(f))) > 3][::6]
for f in pick:
    R = Runner(f); cur = ['A']; mute = [None]
    def oc(cpu, frm, to):
        if mute[0] is None:
            calls[cur[0]].add(to)
            if to in EXCL or to < 0x4000: mute[0] = (frm + 4) & 0x3FFFC
    def tr(cpu, pc, n, i):
        if pc == 0x56A8: cur[0] = 'disp'
        elif pc in H and cur[0] == 'disp': cur[0] = H[pc]
        if mute[0] is not None:
            if pc == mute[0]: mute[0] = None
            else: return
        uniq[cur[0]].add(pc); dyn[cur[0]] += 1
        if n == 'wrch' and (i >> 7) & 0x7F == 21: gets[cur[0]] += 1
    R.cpu.on_call = oc; R.cpu.trace = tr
    try: R.run()
    except Stop as e: print('STOP', os.path.basename(f), e)
print('jobs', len(pick))
for k in sorted(uniq, key=str): print('op', k, 'unique', len(uniq[k]), 'dyn/job', dyn[k] // len(pick), 'dma', gets[k], 'calls', ' '.join('%X' % c for c in sorted(calls[k])))
