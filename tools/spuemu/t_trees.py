# usage: t_trees.py: job 218's blend trees over the replay sets (characters): leaves (entry +4 size, +6, +12), nodes
# {type, left, right, factor}, chain or not
import sys, os, struct
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from rec import *
for s, fs in sets().items():
    for f in fs:
        r = load(f)
        if len(prog(r)) <= 3: continue
        ls = r.ls0; pp = struct.unpack_from('>I', ls, 0x1350)[0] & 0x3FFFF; kp = ls[pp:pp + 0xA0]
        nl = struct.unpack_from('>H', kp, 0x8E)[0]; nn = struct.unpack_from('>H', kp, 0x8C)[0]
        cl = r.B[2]['lsa']
        lv = []
        for k in range(nl):
            e = ls[cl + 16 * k: cl + 16 * k + 16]
            lv.append('%X/%X/%X' % (struct.unpack_from('>H', e, 6)[0], struct.unpack_from('>I', e, 12)[0], e[4] << 8 | e[5]))
        nd = []; chain = True
        for k in range(nn):
            e = ls[cl + 16 * (nl + k): cl + 16 * (nl + k) + 16]
            t, a, b = struct.unpack_from('>HHH', e, 0); fct = struct.unpack_from('>f', e, 8)[0]
            nd.append('%d:%X,%X,%.2f' % (t, a, b, fct))
            if t or a != (0x8000 if k == 0 else 0x4000 | (k - 1)) or b != (0x8000 | (k + 1)): chain = False
        print(s, os.path.basename(f)[13:17], 'L%d N%d' % (nl, nn), 'chain' if chain else 'TREE', 'k90=%s' % kp[0x90:0xA0].hex(), ' '.join(lv), '|', ' '.join(nd))
