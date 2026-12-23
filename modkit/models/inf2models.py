#!/usr/bin/env python3
"""inFAMOUS 2 models out of your own copy of the game, and back in as a mod. Python 3.8+, no other packages.

  python inf2models.py list   <game> [words]                 the files that hold models (all words in the name)
  python inf2models.py info   <game> <file>                  the models in one file and their parts
  python inf2models.py export <game> <file> <out.glb|.obj> [--model N] [--picture out.png]
  python inf2models.py import <game> <file> <edited.glb|.obj> <mod folder> [--model N] [--name "My mod"] [--xpps out.xpps]
  python inf2models.py character <game> <own.glb> <fit.json> <mod folder> [--files ..]    your own character file on Cole's bones
  python inf2models.py replace <game> <file> <new.glb> <mod folder> --model N [--also N ..] [--turn 90] [--fit width] [--name "My mod"]
  python inf2models.py check  <game> [file ...]              decode and re-encode everything, compare the bytes

<game> is the folder that holds dev_hdd0 (the port's `game` folder). It is only read. <file> is a name such as
cole_default or crashed_chopper. An import may only MOVE vertices: same parts, same vertices, same triangles.
A replace puts a shape of your own, with its colour picture, in place of a static model (a prop, a vehicle).
The exported files and the mod's patches come from the game's content: they are for you, share only your own work.
"""
import argparse
import json
import math
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import inf2gltf as G                                         # noqa: E402
from inf2mesh import POS, UV, Layouts, Models, dec, dir24_enc, enc, rnd   # noqa: E402
import inf2skin as S                                         # noqa: E402
from inf2pack import GameFiles, Pack, f32, u16, u32          # noqa: E402


def fname(n):
    n = os.path.basename(n).lower()
    return n if n.endswith(".xpps") else n + ".xpps"


def open_file(game, name):
    """`game`: a GameFiles."""
    return Pack(game.read(fname(name)))


def layouts(game):
    return Layouts(Pack(game.read("all_shaders.xpps")))


def is_helper(ps):
    """A part of places alone (no normals, no texture): the game's boxes and hulls around a model, not a visible shape."""
    return all(p.kind == "static" and not p.nrm and not p.uv for p in ps)


def groups_of(M, m, helpers=True):
    """[(object name, material, matrix, [(part number, Part)])], the parts numbered over the model's records in order."""
    num, parts = 0, []
    for r in m.recs:
        ps = M.load(r)
        parts.append([(num + i, p) for i, p in enumerate(ps)])
        num += len(ps)
    out, seen = [], set()
    for mi, ri in m.draws or [(0, i) for i in range(len(m.recs))]:
        if ri >= len(m.recs):
            continue
        r = m.recs[ri]
        n = sum(1 for g in out if g[4] == ri)
        out.append(("mesh_%02d_%X%s" % (ri, r, "_copy%d" % n if n else ""), M.material(r), m.mats[mi] if mi < len(m.mats) else None, parts[ri], ri))
        seen.add(ri)
    out += [("mesh_%02d_%X" % (ri, r), M.material(r), None, parts[ri], ri) for ri, r in enumerate(m.recs) if ri not in seen]
    return [g[:4] for g in out if helpers or not is_helper([p for _, p in g[3]])]


def tex_lines(M, r):
    return ["%X %dx%d %s, %d mips, [data]%08X" % ((t[0],) + t[1:4] + t[4:]) if len(t) > 1 else "%X (in another file)" % t for t in M.textures(r)]


def get_model(M, n):
    if not M.models:
        raise SystemExit("this file has no models")
    if n is None:                                            # the one with the most triangles
        n = max(range(len(M.models)), key=lambda i: sum(u16(M.d, r + 4) for r in M.models[i].recs))
    if not 0 <= n < len(M.models):
        raise SystemExit("it has models 0 to %d" % (len(M.models) - 1))
    return n, M.models[n]


def shapes(gr):
    """For G.read_positions: {part: positions}, {part: [matrices]}."""
    orig, places = {}, {}
    for _, _, mtx, ps in gr:
        for k, p in ps:
            orig[k] = p.pos
            places.setdefault(k, []).append(None if p.joints else mtx)
    return orig, places


# ---- the way back ------------------------------------------------------------------------------------------------------

def rot_between(a, b):
    """The rotation that takes unit vector a to unit vector b, as a function."""
    c = sum(x * y for x, y in zip(a, b))
    x = (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])
    if c < -0.9999:
        return lambda v: tuple(-e for e in v[:3])
    k = 1 / (1 + c)

    def f(v):
        d = sum(p * q for p, q in zip(x, v)) * k
        y = (x[1] * v[2] - x[2] * v[1], x[2] * v[0] - x[0] * v[2], x[0] * v[1] - x[1] * v[0])
        return tuple(c * v[i] + y[i] + d * x[i] for i in range(3))
    return f


def smooth(parts, pos):
    """Area-weighted normals of welded places over all parts: {place key: normal}; keyed by the ORIGINAL places."""
    acc = {}
    for n, p in parts:
        q = pos[n]
        for i in range(0, len(p.idx), 3):
            t = p.idx[i:i + 3]
            a, b, c = (q[k] for k in t)
            u, v = [b[k] - a[k] for k in range(3)], [c[k] - a[k] for k in range(3)]
            x = (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])
            for k in t:
                e = acc.setdefault(p.pos[k], [0.0, 0.0, 0.0])
                for j in range(3):
                    e[j] += x[j]
    return acc


def rebase(M, p, new):
    """A vertex past what the part's 16 bits reach: a new centre and scale for the part, all its places written again."""
    d, r = M.d, p.rec
    a = p.streams[0][0]
    if sum(1 for q in M.static if u32(d, q + 0x38) == a) > 1:
        raise SystemExit("mesh %X shares its vertices with another part, so they cannot leave its box" % r)
    (o, s), v = p.q, [new.get(i, q) for i, q in enumerate(p.pos)]
    box = [[c * s + o[k] for k, c in enumerate(f32(d, r + at, 3))] for at in (0x10, 0x1C)]
    lo, hi = [min(q[k] for q in v) for k in range(3)], [max(q[k] for q in v) for k in range(3)]
    o2 = [(x + y) / 2 for x, y in zip(lo, hi)]
    s2 = max(y - x for x, y in zip(lo, hi)) / 2 * 1.0001
    struct.pack_into(">4f", d, r + 0x28, *o2, s2)
    p.q = f32(d, r + 0x28, 3), f32(d, r + 0x34)[0]
    for at, b in zip((0x10, 0x1C), box):
        struct.pack_into(">3f", d, r + at, *[(c - x) / s2 for c, x in zip(b, o2)])
    return dict(enumerate(v))


def write_part(M, p, new, turn_n):
    """Moved vertices into the data space. new: {vertex: place}; turn_n: {vertex: rotation of its normal}."""
    d = M.d
    if p.kind == "edge":
        e = p.e
        a = e["pos"][0]
        x0 = list(struct.unpack_from(">3i", d, e["ofs"]))
        q = {i: [rnd(c / p.step) for c in v] for i, v in new.items()}
        for k in range(3):                                   # 16 bits per axis from the segment's own zero point
            if any(not 0 <= v[k] - x0[k] <= 65535 for v in q.values()):
                old = [u16(d, a + 9 * i + 2 * k) + x0[k] for i in range(p.nv)]
                for i, v in q.items():
                    old[i] = v[k]
                if max(old) - min(old) > 65535:
                    raise SystemExit("a part of this model may span at most %d units on each axis" % (65535 * p.step))
                z = min(old)
                for i in range(p.nv):
                    struct.pack_into(">H", d, a + 9 * i + 2 * k, old[i] - z)
                struct.pack_into(">i", d, e["ofs"] + 4 * k, z)
                x0[k] = z
        for i, v in q.items():
            struct.pack_into(">3H", d, a + 9 * i, *[v[k] - x0[k] for k in range(3)])
        for i, f in turn_n.items():
            d[a + 9 * i + 6:a + 9 * i + 9] = dir24_enc(f(p.nrm[i]), p.nrm[i][3])
            if p.tan:
                t = e["tan"][0] + 3 * i
                d[t:t + 3] = dir24_enc(f(p.tan[i]), p.tan[i][3])
        return
    quant = u32(d, p.rec + 0x4C) & 1
    if quant and any(abs(v[k] - p.q[0][k]) > p.q[1] * 1.00001 for v in new.values() for k in range(3)):
        new = rebase(M, p, new)
    for a, st, lay in p.streams:
        dirs = sorted(x[3] for x in lay if x[1] == 6 or (x[1] == 3 and x[2] >= 3 and x[3] not in (POS, UV)))[:2]
        for o, t, c, at in lay:
            if at == POS:
                (x, y, z), s = p.q
                for i, v in new.items():
                    if quant:
                        v = ((v[0] - x) / s, (v[1] - y) / s, (v[2] - z) / s)
                    b = enc(v, t, 3)
                    d[a + i * st + o:a + i * st + o + len(b)] = b
            elif at in dirs:
                for i, f in turn_n.items():
                    v = dec(d, a + i * st + o, t, c)
                    b = enc(tuple(f(v)) + tuple(v[3:]), t, c)
                    d[a + i * st + o:a + i * st + o + len(b)] = b


def fix_bounds(M, m, moved, pos):
    """The part's and the model's boxes (what the game culls with) grow with the vertices; they never shrink."""
    d = M.d
    for r in {p.rec for _, p in moved}:
        vs = [v for n, p in moved if p.rec == r for v in pos[n]]
        lo, hi = [min(v[k] for v in vs) for k in range(3)], [max(v[k] for v in vs) for k in range(3)]
        wlo, whi = lo, hi
        if r in M.static and u32(d, r + 0x4C) & 1:
            o, s = f32(d, r + 0x28, 3), f32(d, r + 0x34)[0]
            lo, hi = [(a - b) / s for a, b in zip(lo, o)], [(a - b) / s for a, b in zip(hi, o)]
        tol = 1e-4 if r in M.static else 0.03
        for k in range(3):
            if lo[k] < f32(d, r + 0x10 + 4 * k)[0] - tol:
                struct.pack_into(">f", d, r + 0x10 + 4 * k, lo[k])
            if hi[k] > f32(d, r + 0x1C + 4 * k)[0] + tol:
                struct.pack_into(">f", d, r + 0x1C + 4 * k, hi[k])
        yield r, wlo, whi


def import_edits(M, m, got, keep_normals=False):
    """Writes the places that differ from the game's into M.d. Returns {part: moved vertices}."""
    parts = []
    for _, _, _, ps in groups_of(M, m):
        parts += [x for x in ps if all(x[0] != y[0] for y in parts)]
    pos = {n: list(p.pos) for n, p in parts}
    new = {}
    for n, p in parts:
        step = p.step if p.kind == "edge" else p.q[1] / 32767 if u32(M.d, p.rec + 0x4C) & 1 else 2e-4
        step = max(step, 1e-6 * max(max(abs(c) for c in v) for v in p.pos))      # what is left of a 32-bit number after / 100
        for i, v in got.get(n, {}).items():
            if max(abs(a - b) for a, b in zip(v, p.pos[i])) > step * 0.45:
                new.setdefault(n, {})[i] = v
                pos[n][i] = v
    if not new:
        return {}
    turn = {}
    if not keep_normals:
        old_n, new_n = smooth(parts, {n: p.pos for n, p in parts}), smooth(parts, pos)
        rot = {}
        for k in old_n:
            a, b = old_n[k], new_n[k]
            la, lb = (math.sqrt(sum(x * x for x in v)) for v in (a, b))
            if la > 1e-9 and lb > 1e-9:
                a, b = [x / la for x in a], [x / lb for x in b]
                if sum(x * y for x, y in zip(a, b)) < 0.99995:      # more than about half a degree
                    rot[k] = rot_between(a, b)
        for n, p in parts:
            if p.nrm:
                turn[n] = {i: rot[v] for i, v in enumerate(p.pos) if v in rot}
    for n, p in parts:
        if n in new or turn.get(n):
            write_part(M, p, new.get(n, {}), turn.get(n, {}))
    for _ in fix_bounds(M, m, [(n, p) for n, p in parts if n in new], pos):
        pass
    return {n: len(v) for n, v in new.items()}


def diffs(old, new, gap=48):
    """Changed byte ranges, close ones joined."""
    out, i, n = [], 0, len(old)
    while i < n:
        if old[i:i + 4096] == new[i:i + 4096]:
            i += 4096
            continue
        for j in range(i, min(i + 4096, n)):
            if old[j] != new[j]:
                if out and j - out[-1][1] <= gap:
                    out[-1][1] = j + 1
                else:
                    out.append([j, j + 1])
        i += 4096
    return out


def new_mod(folder):
    if os.path.exists(os.path.join(folder, "mod.json")):
        raise SystemExit("%s already holds a mod: give a new folder" % folder)


def write_json(folder, name, author, text):
    with open(os.path.join(folder, "mod.json"), "w", encoding="utf-8") as f:
        json.dump({"game": "inf2", "name": name, "author": author, "version": "1.0", "description": text}, f, indent=2)


def write_mod(folder, target, pack, old, name, author):
    """<folder>/mod.json and the patches of one file."""
    new_mod(folder)
    n = write_patches(folder, target, pack, old)
    write_json(folder, name, author, "Changes a model in " + target)
    return n


def write_patches(folder, target, pack, old):
    """<folder>/files/xpps_patches/<target>/file_<i>_<place in the file>_offset_<place in packed file i>.bin"""
    pd = os.path.join(folder, "files", "xpps_patches", target)
    os.makedirs(pd)
    n = 0
    for a, b in diffs(old, bytes(pack.data)):
        while a < b:
            fi = next((i for i, f in enumerate(pack.files) if f[2] <= a < f[2] + f[1]), None)
            if fi is None:
                raise SystemExit("a changed byte lies outside the packed files")
            e = min(b, pack.files[fi][2] + pack.files[fi][1])
            fn = "file_%d_%08X_offset_%08X.bin" % (fi, pack.dof + pack.files[fi][2], a - pack.files[fi][2])
            with open(os.path.join(pd, fn), "wb") as f:
                f.write(pack.data[a:e])
            n += 1
            a = e
    return n


# ---- commands -------------------------------------------------------------------------------------------------------------

def cmd_list(g, L, a):
    for n in g.names():
        if all(w.lower() in n for w in a.words):
            try:
                M = Models(Pack(g.read(n)), L)
            except ValueError as e:
                print(n, "unreadable:", e)
                continue
            if M.models:
                print("%-44s %3d models %5d static parts %5d skinned parts" % (n, len(M.models), len(M.static), len(M.edge)))


def cmd_info(g, L, a):
    M = Models(open_file(g, a.file), L)
    for i, m in enumerate(M.models):
        print("model %d at %X: %d parts, %d draws, %s" % (i, m.addr, len(m.recs), len(m.draws), "%d joints" % m.skel.n_skin if m.skel else "no skeleton"))
        for r in m.recs:
            for p in M.load(r, False):
                lo, hi = [min(v[k] for v in p.pos) for k in range(3)], [max(v[k] for v in p.pos) for k in range(3)]
                print("   %s %X.%d  %5d vertices %5d triangles  material %X  box %s" % (p.kind, r, p.seg, p.nv, len(p.idx) // 3, M.material(r),
                      " ".join("%.1f..%.1f" % x for x in zip(lo, hi))))
            for t in tex_lines(M, r):
                print("        texture " + t)


def cmd_export(g, L, a):
    M = Models(open_file(g, a.file), L)
    n, m = get_model(M, a.model)
    gr = groups_of(M, m, a.helpers) or groups_of(M, m)
    if a.out.lower().endswith(".obj"):
        G.write_obj(a.out, gr)
    else:
        G.write_glb(a.out, gr, m.skel, fname(a.file)[:-5], {"file": fname(a.file), "model": n},
                    {M.material(r): {"textures": tex_lines(M, r)} for r in m.recs})
    parts = {x[0]: x[1] for q in gr for x in q[3]}
    print("%s model %d: %d objects, %d parts, %d vertices, %d triangles%s -> %s" % (fname(a.file), n, len(gr), len(parts), sum(p.nv for p in parts.values()),
          sum(len(p.idx) // 3 for p in parts.values()), ", %d joints" % m.skel.n_skin if m.skel else "", a.out))
    if a.picture:
        bones = None
        if a.bones and m.skel:
            o = [tuple(G.inv(x)[3::4]) for x in m.skel.ibm]
            bones = [(o[i], o[p]) for i, p in enumerate(m.skel.parent[:len(o)]) if 0 <= p < len(o)]
        G.draw(a.picture, gr, a.size, a.views, bones)


def cmd_import(g, L, a):
    P = open_file(g, a.file)
    old = bytes(P.data)
    M = Models(P, L)
    n, m = get_model(M, a.model)
    gr = groups_of(M, m)
    got, notes = G.read_positions(a.edited, *shapes(gr))
    for t in sorted(set(notes))[:20]:
        print("note:", t)
    moved = import_edits(M, m, got, a.keep_normals)
    if not moved:
        print("nothing moved: the file is the game's own; no mod written")
    else:
        print("moved:", ", ".join("%d vertices of part %d" % (v, k) for k, v in moved.items()))
        if a.mod:
            c = write_mod(a.mod, fname(a.file), P, old, a.name or os.path.basename(os.path.abspath(a.mod)), a.author)
            print("%d patches -> %s  (put the folder into the port's `mods` folder)" % (c, a.mod))
    if a.xpps:
        with open(a.xpps, "wb") as f:
            f.write(P.build())
        print("the whole file ->", a.xpps)


# the shaders a new shape can use: which of the material's textures is the colour, the bumps, the shine
PLAIN = {0x5FC6: (1, 0, (2,)), 0x60E5: (1, 2, (0, 3)), 0x607C: (1, 2, (0, 3))}


def dress(M, m, body, pics, fit):
    """The fitted body over model m: shape, then pictures."""
    recs = [r for r in m.recs if r in M.edge]
    info = {r: (M.edge[r][1], u16(M.d, r + 4), f32(M.d, r + 0x18)[0]) for r in recs}
    segs = S.split(body.parts, body.joints(), fit.get("two_sided", ()))
    plain = [r for r in recs if M.shader(r) in PLAIN]
    if not plain:
        raise SystemExit("no plain material in this model")
    # drawn in the place of a part that starts low (trousers, coat): the game always shows those
    room = [r for r in recs if info[r][0] >= len(segs)]
    if not room:
        raise SystemExit("the new shape needs %d segments; no part of this model has that many" % len(segs))
    target = min(room, key=lambda r: (info[r][2] > 60, M.shader(r) not in PLAIN, -info[r][1]))
    like = target if M.shader(target) in PLAIN else min(plain, key=lambda r: (M.shader(r) != 0x5FC6, -info[r][1]))
    tex = M.textures(like)
    col, bump, shine = PLAIN[M.shader(like)]
    other = {t[0] for q in M.models if q is not m for r in q.recs for t in M.textures(r)}
    mine = {t[0]: t for r in recs for t in M.textures(r) if len(t) > 1 and t[0] not in other}
    if tex[col][0] not in mine:
        raise SystemExit("the colour texture of this model is shared with another one")
    used = {t[0] for t in tex}
    want = max([t for t in mine.values() if t[1] == t[2] and (t[0] == tex[col][0] or t[0] not in used)],
               key=lambda t: (t[1], t[3] == "DXT1", t[0] == tex[col][0], t[0]))
    S.replace(M, m, target, segs, like)
    size = want[1]
    img, _ = S.atlas(pics, size)
    for i, t in enumerate(tex):
        if t[0] in mine and i != col:
            c = (128, 128, 255, 255) if i == bump else (fit.get("shine", 2),) * 3 + (255,)
            S.put_texture(M, t[0], bytes(c) * (t[1] * t[2]), t[1], t[2])
    if want[0] != tex[col][0]:
        S.redirect(M, tex[col][0], want[0])
    S.put_texture(M, tex[col][0], img, size, size)
    return target, like, want, segs


def cmd_character(g, L, a):
    """The player's own character file on the game character's skeleton."""
    S.need_kit(a.kit)
    with open(a.fit, encoding="utf-8") as f:
        fit = json.load(f)
    new_mod(a.mod)
    names = [fname(n) for n in a.files] or [n for n in g.names() if n.startswith("cole_") and n.endswith(".xpps")]
    last, tot = None, 0
    for n in names:
        P = open_file(g, n)
        old, M = bytes(P.data), Models(P, L)
        _, m = get_model(M, a.model)
        if not m.skel:
            raise SystemExit(n + ": this model has no skeleton")
        key = (m.skel.ids, m.skel.parent, m.skel.ibm)
        if key != last:
            parts, joints, pics = S.read_model(a.edited, fit)
            body, last = S.Body(parts, joints, fit, m.skel), key
            body.weights()
            if fit.get("joints"):
                body.skin_of_file(fit["joints"])
            body.pose()
            us = sorted({p.mat for p in parts})
            pics = [pics[i] if i < len(pics) else None for i in us]
            _, place = S.atlas([None] * len(us), 512)
            for p in parts:
                x, y, w, h, du, dv = place[us.index(p.mat)]
                p.uv = [(x + w * min(max(u, du), 1 - du), y + h * min(max(v, dv), 1 - dv)) for u, v in p.uv]
        target, like, want, segs = dress(M, m, body, pics, fit)
        c = write_patches(a.mod, n, P, old)
        tot += c
        print("%s: %d vertices, %d triangles in %d segments, drawn as %X with material %X, picture %dx%d %s, %d patches" % (n, sum(len(s[0]) for s in segs),
              sum(len(s[1]) for s in segs), len(segs), M.material(target), M.material(like), want[1], want[2], want[3], c))
        if a.xpps:
            os.makedirs(a.xpps, exist_ok=True)
            with open(os.path.join(a.xpps, n), "wb") as f:
                f.write(P.build())
    write_json(a.mod, a.name or os.path.basename(os.path.abspath(a.mod)), a.author, "The player's own character file")
    print("%d patches -> %s" % (tot, a.mod))


def cmd_replace(g, L, a):
    import inf2replace as R
    P = open_file(g, a.file)
    old = bytes(P.data)
    M = Models(P, L)
    n, m = get_model(M, a.model)
    also = [get_model(M, i)[1] for i in a.also]
    print("%s model %d at %X%s" % (fname(a.file), n, m.addr, "".join(", with model %d" % i for i in a.also)))
    _, how = R.replace(M, m, also, a.edited, a, print, lambda ids: R.sharers(g, fname(a.file), ids))
    parts = R.written(M, m, *how)
    bad = [p for p in parts if max(p.idx) >= p.nv]
    print("read back: %d vertices, %d triangles%s" % (sum(p.nv for p in parts), sum(len(p.idx) // 3 for p in parts), ", WRONG INDICES" if bad else ""))
    c = write_mod(a.mod, fname(a.file), P, old, a.name or os.path.basename(os.path.abspath(a.mod)), a.author)
    print("%d patches -> %s  (put the folder into the port's `mods` folder)" % (c, a.mod))
    if a.picture:
        G.draw(a.picture, [("new", 1, None, list(enumerate(parts)))], a.size, a.views)
    if a.xpps:
        with open(a.xpps, "wb") as f:
            f.write(P.build())


def cmd_check(g, L, a):
    """Every number the import writes, decoded and encoded again: the bytes must come back."""
    tot = [0] * 8
    for n in a.files or g.names():
        raw = g.read(fname(n))
        P = Pack(raw)
        if P.build() != raw:
            print(fname(n), "is not rebuilt byte for byte")
        M = Models(P, L)
        st = check_file(M)
        tot = [x + y for x, y in zip(tot, st)]
        if a.files or st[6] or st[7]:
            print("%-40s parts %5d vertices %8d  places not byte-exact %d  directions %d of %d  box off %d  bad indices %d" % ((fname(n),) + tuple(st[:2]) + tuple(st[2:3]) + (st[3], st[4]) + tuple(st[6:8])))
    print("all: parts %d, vertices %d, places not byte-exact %d, directions not byte-exact %d of %d, parts whose box differs %d, parts with bad indices %d"
          % (tot[0], tot[1], tot[2], tot[3], tot[4], tot[6], tot[7]))


def check_file(M):
    d, s = M.d, [0] * 8
    for r in sorted(M.static) + sorted(M.edge):
        try:
            ps = M.load(r)
        except (struct.error, IndexError):
            s[7] += 1
            continue
        blo, bhi = [1e9] * 3, [-1e9] * 3
        for p in ps:
            s[0] += 1
            s[1] += p.nv
            if not p.pos:
                s[7] += 1
                continue
            s[7] += max(p.idx) >= p.nv
            for k in range(3):
                blo[k] = min(blo[k], min(v[k] for v in p.pos))
                bhi[k] = max(bhi[k], max(v[k] for v in p.pos))
            if p.kind == "edge":
                a, x0 = p.e["pos"][0], struct.unpack_from(">3i", d, p.e["ofs"])
                for i, v in enumerate(p.pos):
                    s[2] += struct.pack(">3H", *[rnd(v[k] / p.step) - x0[k] for k in range(3)]) != d[a + 9 * i:a + 9 * i + 6]
                    s[4] += 1
                    s[3] += dir24_enc(p.nrm[i], p.nrm[i][3]) != d[a + 9 * i + 6:a + 9 * i + 9]
            else:
                a, st, lay = p.streams[0]
                (x, y, z), q = p.q
                t = lay[0][1]
                if not u32(d, r + 0x4C) & 1:
                    x = y = z = 0.0
                    q = 1.0
                for i, v in enumerate(p.pos):
                    b = enc(((v[0] - x) / q, (v[1] - y) / q, (v[2] - z) / q), t, 3)
                    s[2] += b != d[a + i * st + lay[0][0]:a + i * st + lay[0][0] + len(b)]
        if blo[0] < 1e9:
            lo, hi = f32(d, r + 0x10, 3), f32(d, r + 0x1C, 3)
            if r in M.static and u32(d, r + 0x4C) & 1:
                o, q = f32(d, r + 0x28, 3), f32(d, r + 0x34)[0]
                lo, hi = [v * q + c for v, c in zip(lo, o)], [v * q + c for v, c in zip(hi, o)]
            big = max(max(abs(v) for v in lo), max(abs(v) for v in hi), 1)
            s[6] += any(abs(x - y) > max(0.6, big * 2e-3) for x, y in zip(list(lo) + list(hi), blo + bhi))
    return s


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    q = p.add_subparsers(dest="cmd", required=True)
    for name, args in (("list", ["words*"]), ("info", ["file"]), ("export", ["file", "out"]), ("import", ["file", "edited", "mod?"]), ("character", ["edited", "fit", "mod"]), ("replace", ["file", "edited", "mod"]), ("check", ["files*"])):
        s = q.add_parser(name)
        s.add_argument("game")
        for x in args:
            s.add_argument(x.rstrip("*?"), **({"nargs": x[-1]} if x[-1] in "*?" else {}))
        if name in ("export", "import", "character", "replace"):
            s.add_argument("--model", type=int, help="which model of the file (default: the one with the most triangles)")
        if name == "export":
            s.add_argument("--helpers", action="store_true", help="the game's invisible boxes and hulls too")
        if name in ("export", "replace"):
            s.add_argument("--picture", help="also draw it to this PNG, to see that it came out right")
            s.add_argument("--size", type=int, default=700)
            s.add_argument("--views", type=float, nargs="+", default=[20, 110], help="degrees around the model")
        if name == "export":
            s.add_argument("--bones", action="store_true", help="draw the skeleton over the picture")
        if name == "character":
            s.add_argument("--files", nargs="+", default=[], help="the game files to change (default: every cole_*.xpps)")
            s.add_argument("--name")
            s.add_argument("--author", default="")
            s.add_argument("--kit", help="the folder of modkit.py")
            s.add_argument("--xpps", help="also write the whole changed files into this folder")
        if name == "replace":
            num = lambda x: int(x, 16)
            s.add_argument("--also", type=int, nargs="+", default=[], help="models that go with it (wheels ..): hidden")
            s.add_argument("--all", action="store_true", help="hide the second set of parts too (what some missions hang on the model)")
            s.add_argument("--turn", type=float, default=0, help="degrees around the up axis (seen from above, against the clock)")
            s.add_argument("--fit", choices=("width", "length", "height", "inside", "none"), default="inside", help="which side of the old box the new shape takes; none = the file's metres")
            s.add_argument("--scale", type=float, help="instead of --fit: times the file's metres")
            s.add_argument("--up", type=float, default=0, help="centimetres higher than the old lowest point")
            s.add_argument("--texture", type=num, help="the texture (id, as `info` prints it) to put the picture into")
            s.add_argument("--no-texture", action="store_true")
            s.add_argument("--material", type=num, help="the material object to use (address; default: a plain opaque one of the model)")
            s.add_argument("--kit", help="the folder of modkit.py (default: the one above this)")
        if name in ("import", "replace"):
            s.add_argument("--name")
            s.add_argument("--author", default="")
            s.add_argument("--xpps", help="also write the whole changed file here")
        if name == "import":
            s.add_argument("--keep-normals", action="store_true", help="leave the lighting normals as they were")
    a = p.parse_args()
    g = GameFiles(a.game)
    globals()["cmd_" + a.cmd](g, layouts(g), a)


if __name__ == "__main__":
    main()
