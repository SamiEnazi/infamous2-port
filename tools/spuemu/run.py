from rec import *
from spu import SPU, Stop, W
class Runner:
    def __init__(s, path):
        s.r = load(path); r = s.r
        s.evs = [e for e in r.ev if e[1] == 0]; s.k = 0
        s.cpu = SPU(r.ls0, r.gpr0, r.entry); s.cpu.on_chan = s.chan
        s.puts = []
    def nxt(s):
        e = s.evs[s.k]; s.k += 1; return e
    def chan(s, cpu, kind, ch, v):
        want = {'rdch': 1, 'rchcnt': 2, 'wrch': 3}[kind]
        if kind == 'rdch' and ch == 13 and not (s.evs[s.k][0] == 1 and s.evs[s.k][2] == 13): return 1
        while s.evs[s.k][0] == 1 and s.evs[s.k][2] == 13 and not (want == 1 and ch == 13): s.k += 1
        e = s.nxt(); t = e[0]
        if t != want or e[2] != ch: raise Stop('chan mismatch %s ch%d vs ev %s at pc %X' % (kind, ch, e[:4], cpu.pc - 4))
        if kind != 'wrch': return e[3]
        if v != e[3]: print('  wrch ch%d value %X rec %X at %X' % (ch, v, e[3], cpu.pc - 4))
        if ch == 21:
            d = s.nxt(); t, st, cmd, a, b, c, dd, ln, off = d
            pl = s.r.data[off:off + ln]
            if t == 4:
                if (cmd & 0xF0) == 0x40 and ln: cpu.ls[a:a + ln] = pl
                elif (cmd & 0xF0) == 0x20:
                    s.puts.append((a, b, c, bytes(cpu.ls[a:a + c])))
                    if bytes(cpu.ls[a:a + c]) != pl: print('  PUT ea %X size %X differs from rec' % (b, c))
            elif t == 5:
                if cmd == 0xD0: cpu.ls[a:a + 128] = pl[128:256]
        return 0
    def run(s): s.cpu.run(s.r.ret)
if __name__ == '__main__':
    R = Runner(sys.argv[1]); calls = []
    def oc(cpu, frm, to):
        if to >= 0x4000: calls.append((frm, to, [W(cpu.r[k])[0] for k in range(3, 9)]))
    R.cpu.on_call = oc
    R.run()
    print('steps', R.cpu.steps, 'events used', R.k, 'of', len(R.evs))
    d = [a for a in range(0, LS, 16) if R.cpu.ls[a:a + 16] != R.r.ls1[a:a + 16]]
    print('LS lines differing from recording end:', len(d), ' '.join('%X' % a for a in d[:20]))
    for f, t, a in calls: print('%05X -> %05X  %s' % (f, t, ' '.join('%X' % x for x in a)))
