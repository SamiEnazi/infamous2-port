#!/usr/bin/env python3
"""python test_models.py <game> <scratch folder> [file ...]: the way out and back, proved on your own game files.

For each file: the exported .glb and .obj imported unchanged give the game's bytes back; an edit (the top of the model
grown by a quarter) with its vertices shuffled and split as a 3D program would do lands where it should; the mod's
patches laid over the original, as the port lays them, are the same file as the edited one. Then `replace`: a ball in place
of a vehicle of i2.core.xpps, and its refusal to give a part a material the game would read wrongly. Writes <scratch>/*.
"""
import json
import math
import os
import random
import re
import shutil
import struct
import sys
import types

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import inf2gltf as G              # noqa: E402
import inf2models as T            # noqa: E402
import inf2replace as R           # noqa: E402
from inf2mesh import Models       # noqa: E402
from inf2pack import GameFiles, Pack, u32   # noqa: E402


def edit_glb(src, dst, change, seed=1):
    """Plays the 3D program: moves places, writes every triangle corner group in another order, doubles some vertices."""
    rnd = random.Random(seed)
    j, bufs = G._glb(src)
    g = G.Glb()
    g.j = dict(j, accessors=[], bufferViews=[])
    fmt = {5126: "f", 5123: "H", 5125: "I", 5121: "B"}
    if "skins" in j:
        s = j["skins"][0]
        s["inverseBindMatrices"] = g.acc(G._read(j, bufs, s["inverseBindMatrices"]), "f", "MAT4", None)
    for m in j["meshes"]:
        for pr in m["primitives"]:
            at = {k: G._read(j, bufs, v) for k, v in pr["attributes"].items()}
            idx = G._read(j, bufs, pr["indices"])
            n = len(at["POSITION"])
            order = list(range(n)) + [rnd.randrange(n) for _ in range(n // 10)]     # some twice, as at a seam
            rnd.shuffle(order)
            at["POSITION"] = [change(v) for v in at["POSITION"]]
            where = {}
            for new, old in enumerate(order):
                where.setdefault(old, []).append(new)
            pr["indices"] = g.acc([rnd.choice(where[i]) for i in idx], "H", "SCALAR", 34963)
            for k, v in at.items():
                a = j["accessors"][pr["attributes"][k]]
                pr["attributes"][k] = g.acc([v[o] for o in order], fmt[a["componentType"]], a["type"], mm=k == "POSITION")
    g.save(dst)


def lay_patches(raw, folder):
    """What the port's mod loader does with xpps_patches (runtime/ppu/ppu_fs_mods.h), for _offset_ patches."""
    P = Pack(raw)
    d = bytearray(raw)
    for f in os.listdir(folder):
        i, at, off = (int(x, b) for x, b in zip(re.fullmatch(r"file_(\d+)_([0-9A-F]{8})_offset_([0-9A-F]{8})\.bin", f).groups(), (10, 16, 16)))
        b = open(os.path.join(folder, f), "rb").read()
        assert at == P.dof + P.files[i][2] and off + len(b) <= P.files[i][1]
        d[at + off:at + off + len(b)] = b
    return bytes(d)


def imported(g, L, name, path, sh):
    P = T.open_file(g, name)
    M = Models(P, L)
    n, m = T.get_model(M, None)
    got, notes = G.read_positions(path, *sh)
    return P, M, m, T.import_edits(M, m, got), got, notes


def ball(path, n=24):
    """A .glb of a ball, without a picture."""
    g = G.Glb()
    pos = [(math.sin(a) * math.cos(b), math.cos(a), math.sin(a) * math.sin(b)) for a in (math.pi * i / n for i in range(n + 1))
           for b in (2 * math.pi * j / n for j in range(n + 1))]
    q = [(i * (n + 1) + j, i * (n + 1) + j + 1, (i + 1) * (n + 1) + j, (i + 1) * (n + 1) + j + 1) for i in range(n) for j in range(n)]
    at = {"POSITION": g.acc(pos, "f", "VEC3", mm=True), "NORMAL": g.acc(pos, "f", "VEC3"),
          "TEXCOORD_0": g.acc([(j / n, i / n) for i in range(n + 1) for j in range(n + 1)], "f", "VEC2")}
    g.j["meshes"] = [{"primitives": [{"attributes": at, "indices": g.acc([x for a, b, c, e in q for x in (a, b, c, b, e, c)], "H", "SCALAR", 34963)}]}]
    g.j["nodes"], g.j["scenes"] = [{"mesh": 0}], [{"nodes": [0]}]
    g.save(path)
    return 2 * n * n


def refused(f, *a):
    try:
        f(*a)
    except SystemExit as e:
        return str(e)
    return ""


def test_replace(g, L, out, say, name="i2.core", model=99, also=(100, 101, 103)):
    print("%s model %d: replace" % (name, model))
    tri = ball(os.path.join(out, "ball.glb"))
    raw = g.read(T.fname(name))
    M = Models(Pack(raw), L)
    m, quiet = M.models[model], lambda *a: None
    opt = types.SimpleNamespace(no_texture=True, texture=None, material=None, turn=0, fit="inside", scale=None, up=0, all=False, kit=None)
    look = R.kinds(M)
    before = look()
    _, how = R.replace(M, m, [M.models[i] for i in also], os.path.join(out, "ball.glb"), opt, quiet, lambda ids: {})
    ps = R.written(M, m, *how)
    say(sum(len(p.idx) // 3 for p in ps) == tri and all(max(p.idx) < p.nv for p in ps), "a ball of %d triangles is in, %d part(s)" % (tri, len(ps)))
    say(look() == before, "every one of the %d places in the models' lists has the kind of material it had" % len(before))
    say(not refused(R.refuse_mixed, before, look()), "so it is not refused")
    # the two mistakes that gave wrong pictures in the game (and, likely, a stopped job)
    d, lst = M.d, u32(M.d, m.addr + 0xB0)
    i, j = next((i, j) for i in range(len(m.recs)) for j in range(len(m.recs)) if (model, i) in before and (model, j) in before
                and before[model, i][:2] != before[model, j][:2])
    keep = bytes(d[lst + 4 * i:lst + 4 * i + 4])
    struct.pack_into(">I", d, lst + 4 * i, u32(d, lst + 4 * j))
    e = refused(R.refuse_mixed, before, look())
    say("model %d, part %d:" % (model, i) in e and "1 part(s)" in e, "a hidden part of another kind as a stand-in is refused, with the part's number")
    d[lst + 4 * i:lst + 4 * i + 4] = keep
    i, j = next((i, j) for i in range(len(m.recs)) for j in range(len(m.recs)) if (model, i) in before and (model, j) in before
                and before[model, i][0] == before[model, j][0] and before[model, i][4] != before[model, j][4])
    a, b = u32(d, lst + 4 * i), u32(d, lst + 4 * j)
    d[a + 8:a + 12] = d[b + 8:b + 12]
    say("bytes a vertex" in refused(R.refuse_mixed, before, look()), "a material of the same shader with another vertex layout is refused")


def main():
    g = GameFiles(sys.argv[1])
    out = sys.argv[2]
    os.makedirs(out, exist_ok=True)
    L = T.layouts(g)
    bad = 0

    def say(ok, what):
        nonlocal bad
        bad += not ok
        print("  %s %s" % ("ok  " if ok else "FAIL", what))
    for name in sys.argv[3:] or ["crashed_chopper", "cole_default"]:
        print(name)
        raw = g.read(T.fname(name))
        M = Models(Pack(raw), L)
        n, m = T.get_model(M, None)
        gr = T.groups_of(M, m, False)
        parts = {k: p for q in gr for k, p in q[3]}
        sh = T.shapes(gr)
        base = os.path.join(out, name)
        G.write_glb(base + "_out.glb", gr, m.skel, name)
        G.write_obj(base + "_out.obj", gr)
        for e in (".glb", ".obj"):
            P, _, _, moved, got, notes = imported(g, L, name, base + "_out" + e, sh)
            say(not moved and P.build() == raw and len(got) == len(parts), "unchanged %s back: %d parts read, the file is the game's, byte for byte" % (e, len(got)))
        ys = [v[2] * G.S for p in parts.values() for v in p.pos]
        y0, y1 = min(ys), max(ys)
        cut = y0 + 0.85 * (y1 - y0)

        def grow(v):
            k = 1 + 0.25 * min(1.0, max(0.0, (v[1] - cut) / (0.05 * (y1 - y0))))
            return (v[0] * k, cut + (v[1] - cut) * k, v[2] * k) if v[1] > cut else v
        edit_glb(base + "_out.glb", base + "_edit.glb", grow)
        P, M2, m2, moved, got, notes = imported(g, L, name, base + "_edit.glb", sh)
        worst = cnt = 0
        for k, p in parts.items():
            q = M2.load(p.rec)[p.seg]
            step = q.step if q.kind == "edge" else q.q[1] / 32767.0
            assert q.idx == p.idx and q.uv == p.uv and q.joints == p.joints
            for a, b in zip(p.pos, q.pos):
                w = G.from_file(grow(G.to_file(a)))
                worst = max(worst, max(abs(x - y) for x, y in zip(w, b)) / step)
                cnt += a != b
        say(cnt > 0 and worst < 0.6, "edited, shuffled .glb back: %d vertices moved, the worst one %.2f steps of the game's grid from where it was put" % (cnt, worst))
        mod = base + "_mod"
        shutil.rmtree(mod, ignore_errors=True)
        k = T.write_mod(mod, T.fname(name), P, bytes(Pack(raw).data), "Model test", "")
        size = sum(os.path.getsize(os.path.join(a, f)) for a, _, fs in os.walk(mod) for f in fs)
        say(lay_patches(raw, os.path.join(mod, "files", "xpps_patches", T.fname(name))) == P.build(),
            "the mod: %d patches, %d bytes; laid over the game's file they give the edited file" % (k, size))
        say(len(P.build()) == len(raw), "the size of the file is unchanged")
        G.draw(base + "_edit.png", T.groups_of(M2, m2, False), 700, (20, 110))
        json.load(open(os.path.join(mod, "mod.json")))
    if not sys.argv[3:]:
        test_replace(g, L, out, say)
    print("FAILED: %d" % bad if bad else "all passed")
    return bad


if __name__ == "__main__":
    sys.exit(main())
