#!/usr/bin/env python3
"""python test_character.py <game> [file ...]: a new shape on the game's skeleton, proved on your own game files.

The new shape is a stick figure made here: a tube round every bone of the character. Checked: the compressed triangle
lists against the game's own; the figure read back out of the changed file (places, weights, triangles); the size of
the file; what must not change (the other models of the file).
"""
import math
import sys
import os

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import inf2models as T                              # noqa: E402
import inf2skin as S                                # noqa: E402
from inf2mesh import Models, index_dec              # noqa: E402
from inf2pack import GameFiles, Pack                # noqa: E402


def tube(a, b, r, n=12, rings=6):
    u = S.norm(S.sub(b, a))
    v = S.norm(S.cross(u, (0.0, 0.0, 1.0) if abs(u[2]) < 0.9 else (1.0, 0.0, 0.0)))
    w = S.cross(u, v)
    p = S.Part()
    p.name, p.mat, p.bones, p.pos, p.nrm, p.uv, p.idx = "tube", 0, None, [], [], [], []
    for i in range(rings):
        c = S.lerp(a, b, i / (rings - 1))
        for k in range(n):
            t = 2 * math.pi * k / n
            d = tuple(math.cos(t) * x + math.sin(t) * y for x, y in zip(v, w))
            p.pos.append(tuple(x + r * y for x, y in zip(c, d)))
            p.nrm.append(d)
            p.uv.append((k / n, i / rings))
    for i in range(rings - 1):
        for k in range(n):
            q = [i * n + k, i * n + (k + 1) % n, (i + 1) * n + (k + 1) % n, (i + 1) * n + k]
            p.idx += [q[0], q[1], q[2], q[0], q[2], q[3]]
    return p


def main():
    g = GameFiles(sys.argv[1])
    L = T.layouts(g)
    bad = 0

    def say(ok, what):
        nonlocal bad
        bad += not ok
        print("  %s %s" % ("ok  " if ok else "FAIL", what))
    for name in sys.argv[2:] or ["cole_default"]:
        print(name)
        raw = g.read(T.fname(name))
        P = Pack(raw)
        M = Models(P, L)
        n, m = T.get_model(M, None)
        good = tot = 0
        for r in m.recs:
            for p in M.load(r, False) if r in M.edge else ():
                num = {}
                t = [tuple(num.setdefault(x, len(num)) for x in p.idx[i:i + 3]) for i in range(0, len(p.idx), 3)]
                e = index_dec(S.index_enc(t), len(p.idx))
                good += all(tuple(e[3 * i:3 * i + 3]) in (q, q[1:] + q[:1], q[2:] + q[:2]) for i, q in enumerate(t))
                tot += 1
        say(good == tot, "%d of %d of the game's triangle lists packed and unpacked again" % (good, tot))
        pts, _ = S.game_points(m.skel)
        parts = [tube(pts[a], pts[b], 4.0) for k, (a, b, _, _) in S.BONES.items() if b and not k.startswith("clav")]
        low = min(v[2] for p in parts for v in p.pos)
        body = S.Body(parts, {}, {"points": pts, "scale": 1.0, "torso_radius": 5, "arm_radius": 4}, m.skel)
        body.weights()
        body.pose()
        off = max(math.dist(body.pts[k], (v[0], v[1], v[2] - low)) for k, v in pts.items())
        say(off < 0.01, "the figure's points land on the game's joints")
        js = body.joints()
        say(all(abs(sum(w for _, w in q) - 1) < 0.02 and 1 <= len(q) <= 4 for row in js for q in row), "1 to 4 bones a vertex, together 1")
        names = [[max(w.items(), key=lambda x: x[1])[0] for w in row] for row in body.w]
        say(not any(a.endswith("_l") and v[1] < -1 or a.endswith("_r") and v[1] > 1 for p, row in zip(parts, names) for v, a in zip(p.pos, row)), "left stays left, right stays right")
        segs = S.split(parts, js)
        target = max((r for r in m.recs if r in M.edge and M.edge[r][1] >= len(segs)), key=lambda r: M.edge[r][1])
        others = [(r, M.load(r, False)[0].pos) for q in M.models if q is not m for r in q.recs]
        S.replace(M, m, target, segs)
        M2 = Models(Pack(P.build()), L)
        got = M2.load(target)
        worst = wrong = 0
        for s, q in zip(segs, got):
            step = q.step
            worst = max([worst] + [max(abs(a - b) for a, b in zip(v[0], w)) / step for v, w in zip(s[0], q.pos)])
            wrong += [tuple(q.idx[3 * i:3 * i + 3]) for i in range(len(s[1]))] != [t if t == tuple(q.idx[3 * i:3 * i + 3]) else None for i, t in enumerate(s[1])] and \
                any(set(q.idx[3 * i:3 * i + 3]) != set(t) for i, t in enumerate(s[1]))
            wrong += sum(abs(dict(w).get(j, 0) - x) > 0.02 for v, w in zip(s[0], q.joints) for j, x in v[3])
        say(len(got) == len(segs) and worst < 0.6 and not wrong, "read back: %d segments, %d vertices, worst place %.2f steps off, %d wrong weights or triangles" % (len(got), sum(q.nv for q in got), worst, wrong))
        say(len(P.build()) == len(raw), "the size of the file is unchanged")
        say(all(M2.load(r, False)[0].pos == v for r, v in others), "the file's other models are untouched")
    print("FAILED: %d" % bad if bad else "all passed")
    return bad


if __name__ == "__main__":
    sys.exit(main())
