"""Put another shape in place of a static model (props, vehicles) of the game. Standard library only.

The file keeps its size: the new vertices and triangles go into the room of the vertex and index streams that only the
replaced model uses, cut into as many parts as that room asks for. Nothing in the file moves, so the mod is a set of
small patches like an edited model's. When the room is too small, it says how much there is; growing the file is not
built. See "Another shape in its place" in docs/MODELS.md.
"""
import math
import os
import struct
import sys

import inf2gltf as G
from inf2mesh import NONE, NRM, UV, dec, enc
from inf2pack import Pack, f32, u16, u32

TEX, MATERIAL = 0x1E02, 0x1E06                               # kinds of object in the file
CODES = {"DXT1": (0x86, 3), "DXT5": (0x88, 5)}


def modkit(folder=None):
    """The kit's own program, for its PNG reader and DXT encoder."""
    here = os.path.dirname(os.path.abspath(__file__))
    for d in (folder, os.path.dirname(here)):
        if d and os.path.isfile(os.path.join(d, "modkit.py")):
            sys.path.insert(0, d)
            import modkit as k
            return k
    raise SystemExit("the picture needs modkit.py (the kit's folder): name it with --kit, or use --no-texture")


# ---- what belongs to the model alone --------------------------------------------------------------------------------------

class Room:
    """Free byte ranges; take() hands out 16-byte aligned pieces."""

    def __init__(self, spans):
        self.s = []
        for a, b in sorted(spans):
            if self.s and a <= self.s[-1][1] + 15:           # only the padding between them
                self.s[-1][1] = max(self.s[-1][1], b)
            else:
                self.s.append([a, b])

    def sizes(self):
        return sorted(((b - a, i) for i, (a, b) in enumerate(self.s)), reverse=True)

    def take(self, i, n):
        a, b = self.s[i]
        assert a % 16 == 0 and a + n <= b
        self.s[i][0] = min(b, a + (n + 15 & ~15))
        return a


def users(M):
    """How many pointers name each record, and each stream."""
    rec, gpu = {}, {}
    for a, k in M.ptr.items():
        v = u32(M.d, a)
        if k == 0:
            rec[v] = rec.get(v, 0) + 1
        elif k == 2:
            gpu[v] = gpu.get(v, 0) + 1
    return rec, gpu


def spans_of(M, r, gpu):
    """The byte ranges of a record's streams that no other record uses."""
    st, nv = M.static_streams(r)
    out = [(a, a + nv * s) for a, s, _ in st if gpu.get(a) == 1]
    a = u32(M.d, r + 0x44)
    if gpu.get(a) == 1:
        out.append((a, a + 6 * u16(M.d, r + 4)))
    # a range never reaches into what another pointer names
    return [(a, min(b, a + M.span(a))) for a, b in out if a % 16 == 0]


def slots(M, mo):
    """A material object's texture list: [(address of the id, id)]."""
    d = M.d
    if u32(d, mo) != MATERIAL or not M.isp(mo + 0x24):
        return []
    l, n = u32(d, mo + 0x24), u32(d, mo + 0x28)
    return [(l + 28 * i, u32(d, l + 28 * i)) for i in range(n)] if n <= 32 else []


def material_objects(p):
    """Every material object of a file: address -> texture ids. Works without knowing the meshes."""
    d, out = p.data, {}
    for k, v in p.ilnk:
        if k == 0:
            for a in v:
                o = u32(d, a)
                if a >= 8 and o + 0x30 < len(d) and u32(d, o) == MATERIAL:
                    out.setdefault(o, set()).add(u32(d, a - 8))
    return out


def tex_objects(M):
    return {u32(M.d, a - 0x20 + 0x4C): a - 0x20 for a, k in M.ptr.items() if k == 1 and a >= 0x20 and u32(M.d, a - 0x10) == TEX}


def tex_info(M, t):
    d = M.d
    return u16(d, t + 0x38), u16(d, t + 0x3A), {3: "DXT1", 4: "DXT3", 5: "DXT5"}.get(d[t + 0x51]), d[t + 0x50], u32(d, t + 0x20)


# ---- the shape --------------------------------------------------------------------------------------------------------------

def fit(pos, nrm, lo, hi, turn, how, scale, up):
    """Turned, scaled and set down in the middle of the old box, on its lowest point."""
    a = math.radians(turn)
    c, s = round(math.cos(a), 12), round(math.sin(a), 12)
    rot = lambda v: (c * v[0] - s * v[1], s * v[0] + c * v[1], v[2])
    pos, nrm = [rot(v) for v in pos], [rot(v) for v in nrm]
    l, h = [min(v[k] for v in pos) for k in range(3)], [max(v[k] for v in pos) for k in range(3)]
    new, old = [b - a for a, b in zip(l, h)], [b - a for a, b in zip(lo, hi)]
    if scale is None:
        long = 0 if old[0] >= old[1] else 1
        k = {"width": 1 - long, "length": long, "height": 2}.get(how)
        scale = 1.0 if how == "none" else min(o / n for o, n in zip(old, new) if n > 0) if how == "inside" else old[k] / new[k]
    at = [(lo[0] + hi[0]) / 2 - (l[0] + h[0]) / 2 * scale, (lo[1] + hi[1]) / 2 - (l[1] + h[1]) / 2 * scale, lo[2] - l[2] * scale + up]
    return [tuple(v[k] * scale + at[k] for k in range(3)) for v in pos], nrm, scale


def cut(idx, room, stride, most):
    """Splits the triangles over the free room: [(vertex numbers, local indices, position, stream, index address)]."""
    out, at, n = [], 0, len(idx) // 3
    while at < n:
        if len(out) == most:
            return out, at
        sz = room.sizes()
        if len(sz) < 3:
            return out, at
        # the three largest ranges: the widest data gets the largest
        (s0, i0), (s1, i1), (s2, i2) = sz[:3]
        best = None
        for order in ((i0, i1, i2), (i0, i2, i1)):
            size = {i0: s0, i1: s1, i2: s2}
            big, pos, ind = (size[i] for i in order)
            nv, nt = min(big // stride, pos // 6, 65535), min(ind // 6, 65535)
            seen, loc, q = {}, [], at
            while q < n and q - at < nt:
                t = idx[3 * q:3 * q + 3]
                fresh = len({x for x in t if x not in seen})
                if len(seen) + fresh > nv:
                    break
                for x in t:
                    loc.append(seen.setdefault(x, len(seen)))
                q += 1
            if best is None or q > best[0]:
                best = (q, seen, loc, order)
        q, seen, loc, order = best
        if q == at:
            return out, at
        a, b, c = order
        pa, sa = room.take(b, 6 * len(seen)), room.take(a, stride * len(seen))
        out.append((list(seen), loc, pa, sa, room.take(c, 2 * len(loc))))
        at = q
    return out, at


def kinds(M):
    """Per place in every model's list of parts: how the game reads the part standing there: (shader, variant, textures,
    the part's flags, bytes a vertex besides its place). The game files each place under a drawing pass, and the job that
    draws a pass reads every material and vertex in it by that pass's layout, whatever the part itself says."""
    d, per, out = M.d, {}, {}
    for r in M.static:
        st = M.static_streams(r)[0]
        if len(st) > 1:
            per.setdefault(u32(d, r + 8), st[1][1])

    def look():
        for n, x in enumerate(M.models):
            for i in range(len(x.recs)):
                r = u32(d, u32(d, x.addr + 0xB0) + 4 * i)
                if r in M.static:
                    o = u32(d, r + 8)
                    out[n, i] = u32(d, o + 0x14), u32(d, o + 0x1C), u32(d, o + 0x28), u16(d, r + 6), per.get(o)
        return dict(out)
    return look


def refuse_mixed(before, after):
    """Stops when a place in a model's list now holds a part the game would read wrongly."""
    bad = [(k, v, after.get(k)) for k, v in sorted(before.items()) if after.get(k) != v]
    if bad:
        say = lambda v: "nothing" if v is None else "shader %X, variant %X, %d textures, flags %X, %s bytes a vertex" % v
        raise SystemExit("refused, nothing is written: %d part(s) would get a material of another kind than the game draws them with "
                         "(wrong pictures, or the game stops):\n" % len(bad)
                         + "\n".join("  model %d, part %d: the game expects %s; it would find %s" % (k + (say(a), say(b))) for k, a, b in bad[:8]))


def replace(M, m, also, path, opt, log, others):
    """Writes the new shape into M.d. others(ids): {texture: the other files that use it}. Returns (the colour texture used or None, what written() needs)."""
    d = M.d
    if any(r in M.edge for r in m.recs):
        raise SystemExit("this model is skinned (a character or weapon): only static models can be replaced")
    look = kinds(M)
    before = look()
    rec_users, gpu = users(M)
    flags = [u16(d, u32(d, m.addr + 0xA0) + 8 * i) for i in range(len(m.draws))]
    mine = lambda r: rec_users.get(r) == 1
    box = lambda r: not M.static_streams(r)[0][1:]            # places alone: the game's own boxes round a model
    drawn = {}
    for (mi, ri), f in zip(m.draws, flags):
        drawn.setdefault(ri, []).append((mi, f))
    shape = [i for i, r in enumerate(m.recs) if u32(d, r + 0x4C) & 1 and not box(r)]

    # the old shape's box: the model as it is drawn without its second set (flag 0x8000), and the models that go with it
    lo, hi = [1e30] * 3, [-1e30] * 3

    def grow(model, i, mtx, place=(0, 0, 0)):
        r = model.recs[i]
        o, s = f32(d, r + 0x28, 3), f32(d, r + 0x34)[0]
        b = [x * s + o[k % 3] for k, x in enumerate(f32(d, r + 0x10, 6))]
        for c in range(8):
            v = [b[k + 3 * (c >> k & 1)] for k in range(3)]
            v = [x + y for x, y in zip(G.apply(mtx, v) if mtx else v, place)]
            for k in range(3):
                lo[k], hi[k] = min(lo[k], v[k]), max(hi[k], v[k])
    mats = {}
    for i in shape:
        for mi, f in drawn.get(i, ()):
            if not f & 0x8000:
                grow(m, i, m.mats[mi] if mi < len(m.mats) else None)
                if f == 0 and len(drawn[i]) == 1 and mine(m.recs[i]) and u16(d, m.recs[i] + 6) == 3:      # 3 = plain opaque
                    mats.setdefault(mi, []).append(i)
    if not mats:
        raise SystemExit("no opaque part of this model is its own: nothing can carry the new shape")
    side = [lo[:], hi[:]]
    for x in also:                                            # wheels and the like only say where the ground is
        for mi, ri in x.draws:
            if ri < len(x.recs) and x.recs[ri] in M.static and u32(d, x.recs[ri] + 0x4C) & 1 and not box(x.recs[ri]):
                grow(x, ri, x.mats[mi] if mi < len(x.mats) else None, f32(d, x.addr + 0x60, 3))
    lo, hi = side[0][:2] + [lo[2]], side[1]
    mi = max(mats, key=lambda k: len(mats[k]))
    carriers, mtx = mats[mi], m.mats[mi] if mi < len(m.mats) else G.ONE

    # a material: opaque, with normals and texture coordinates, and a colour texture that nothing else in the file uses
    inside = {u32(d, r + 8) for x in [m] + also for r in x.recs}
    named, tex = {}, tex_objects(M)
    for o, t in material_objects(M.p).items():
        for i in t:
            named.setdefault(i, set()).add(o)
    own = sorted(((w * h * (2 if t[2] == "DXT5" else 1), i) for i, o in named.items() if o <= inside and i in tex
                  for t in [tex_info(M, tex[i])] for w, h in [t[:2]] if t[2] and w * h > 1024), reverse=True)
    away = {} if opt.no_texture else others({i for _, i in own} | ({opt.texture} if opt.texture is not None else set()))
    own.sort(key=lambda x: -x[0] / (1 + len(away.get(x[1], ()))))      # large, and shown by few other files
    log("textures only this model uses in this file: " + (", ".join("%X %dx%d %s" % ((i,) + tex_info(M, tex[i])[:3]) for _, i in own) or "none"))
    homes = []
    for i in shape:
        r = m.recs[i]
        mo, sl = u32(d, r + 8), slots(M, u32(d, r + 8))
        st = M.static_streams(r)[0]
        at = {x[3]: x for x in st[1][2]}
        if u16(d, r + 6) == 3 and len(st) == 2 and sl and NRM in at and UV in at and at[NRM][1] == 6 and u32(d, r + 8) in inside:
            homes.append((any(sl[0][1] == i for _, i in own), -len(sl), -st[1][1], sl[0][1] in tex and tex_info(M, tex[sl[0][1]])[0], r, mo, st[1]))
    if opt.material is not None:
        homes = [h for h in homes if h[5] == opt.material]
    if not homes:
        raise SystemExit("no plain opaque material found in this model")
    _, _, _, _, home, mo, (ha, stride, lay) = max(homes, key=lambda h: h[:4])
    first = bytes(d[ha:ha + stride])                          # what the new vertices carry besides: the old first vertex's
    head = d[home + 6:home + 8], d[home + 8:home + 0x10]
    log("material object %X, shader %X, %d bytes a vertex besides its place" % (mo, M.shader(home), stride))
    # only parts the game already draws with such a material can carry the shape (see kinds()), the ones with this very one first
    at = {r: before[k] for k, r in ((k, M.models[k[0]].recs[k[1]]) for k in before)}
    carriers = sorted((i for i in carriers if at[m.recs[i]] == at[home]), key=lambda i: u32(d, m.recs[i] + 8) != mo)
    if not carriers:
        raise SystemExit("no part of this model that is its own has a material of this kind: choose another with --material")

    # the shape itself
    pos, nrm, uv, idx, pics = G.read_mesh(path)
    log("%s: %d vertices, %d triangles, %d material(s)" % (os.path.basename(path), len(pos), len(idx) // 3, len(pics)))
    if len(pics) > 1:
        log("note: only one material is carried over: the picture of the one with the most triangles")
    pos, nrm, scale = fit(pos, nrm, lo, hi, opt.turn, opt.fit, opt.scale, opt.up)
    back = G.inv(mtx)
    pos = [G.apply(back, v) for v in pos]
    nrm = [G.norm(G.apply(back[:3] + (0.0,) + back[4:7] + (0.0,) + back[8:11] + (0.0,), v)) for v in nrm]
    l, h = [min(v[k] for v in pos) for k in range(3)], [max(v[k] for v in pos) for k in range(3)]
    log("scale %.4g; old box %s; new box %s" % (scale, *(" ".join("%.0f..%.0f" % x for x in zip(*b)) for b in ((lo, hi), (l, h)))))

    # room: every stream that only this model's parts (and the parts of the models that go with it) use
    # (of the second set, flag 0x8000, what is drawn once is part of the shell; pieces drawn in several places stay, or go with --all)
    gone = [m.recs[i] for i in shape if mine(m.recs[i]) and (opt.all or any(not f & 0x8000 for _, f in drawn.get(i, ())) or len(drawn.get(i, ())) == 1)]
    gone += [r for x in also for r in x.recs if mine(r) and r in M.static]
    room = Room([s for r in gone for s in spans_of(M, r, gpu)])
    if not room.s:
        raise SystemExit("this model shares all its vertices with others: no room")
    z = min((s, i) for s, i in room.sizes() if s >= 16)[1]
    nil = room.take(z, 16)                                    # one triangle of nothing, for the hidden parts
    total = sum(s for s, _ in room.sizes())
    cuts, got = cut(idx, room, stride, len(carriers))
    if got < len(idx) // 3:
        raise SystemExit("not enough room: %d of %d triangles fit into the %d bytes of this model's own streams and its %d parts. "
                         "Use a model with fewer vertices (about %d)" % (got, len(idx) // 3, total, len(carriers), len(pos) * got * 3 // len(idx)))
    d[nil:nil + 16] = bytes(16)
    # the parts that are not used any more draw one triangle without a size
    for r in gone:
        struct.pack_into(">H", d, r + 4, 1)
        struct.pack_into(">I", d, r + 0x44, nil)
    # (a hidden part of the same kind stands in, see kinds())
    stand, kept = {}, []
    for r in gone:
        if r not in [m.recs[i] for i in carriers[:len(cuts)]]:
            stand.setdefault(at[r], r)
    for x in [m] + also:                                      # parts shared with other models: their place in the list goes to a hidden one
        lst = u32(d, x.addr + 0xB0)
        for i, r in enumerate(x.recs):
            if r in gone or not (u32(d, r + 0x4C) & 1) or box(r):
                continue
            if x is m and not opt.all and all(f & 0x8000 for _, f in drawn.get(i, ())):
                continue
            if at[r] in stand:
                struct.pack_into(">I", d, lst + 4 * i, stand[at[r]])
            else:                                             # none: shrink it where it stands, if nothing visible stands there too
                q = {mi for mi, ri in x.draws if ri == i and mi < len(x.mats)}
                ml = u32(d, x.addr + 0xA8)
                if q and not any(mi in q and x.recs[ri] not in gone and at.get(x.recs[ri]) not in stand and ri != i for mi, ri in x.draws) \
                        and sum(u32(d, y.addr + 0xA8) == ml for y in M.models) == 1:
                    for mi in q:
                        for c in (0, 1, 2, 4, 5, 6, 8, 9, 10):
                            struct.pack_into(">f", d, ml + 48 * mi + 4 * c, x.mats[mi][c] * 0.001)
                else:
                    kept.append(r)
    if kept:
        log("WARNING: shared with other models and no hidden part of the same kind, so still visible: " + ", ".join("%X" % r for r in kept))
    for i, (vs, loc, pa, sa, ia) in zip(carriers, cuts):
        r = m.recs[i]
        v = [pos[x] for x in vs]
        l, h = [min(q[k] for q in v) for k in range(3)], [max(q[k] for q in v) for k in range(3)]
        o, s = f32(d, r + 0x28, 3), f32(d, r + 0x34)[0]
        if any(abs(q[k] - o[k]) > s for q in (l, h) for k in range(3)):
            o = [(a + b) / 2 for a, b in zip(l, h)]
            s = max(b - a for a, b in zip(l, h)) / 2 * 1.0001
            struct.pack_into(">4f", d, r + 0x28, *o, s)
            o, s = f32(d, r + 0x28, 3), f32(d, r + 0x34)[0]
        struct.pack_into(">6f", d, r + 0x10, *[(q[k] - o[k]) / s for q in (l, h) for k in range(3)])
        struct.pack_into(">H", d, r + 4, len(loc) // 3)
        d[r + 6:r + 8], d[r + 8:r + 0x10] = head
        struct.pack_into(">6I", d, r + 0x38, pa, sa, NONE, ia, len(vs), 1)
        for n, x in enumerate(vs):
            d[pa + 6 * n:pa + 6 * n + 6] = enc([(pos[x][k] - o[k]) / s for k in range(3)], 1, 3)
            b = bytearray(first)
            for of, t, c, a in lay:
                if a == NRM:
                    b[of:of + 4] = enc(nrm[x], t, c)
                elif a == UV:
                    b[of:of + 4] = enc(uv[x], t, 2)
            d[sa + stride * n:sa + stride * n + stride] = b
        struct.pack_into(">%dH" % len(loc), d, ia, *loc)
    log("%d parts carry it: %s" % (len(cuts), ", ".join("%X (%d vertices, %d triangles)" % (m.recs[i], len(c[0]), len(c[1]) // 3) for i, c in zip(carriers, cuts))))

    refuse_mixed(before, look())

    # the texture
    pic = max(pics, key=lambda x: x[2])[1]
    if opt.no_texture or not pic:
        log("no picture put in: the new shape shows the old texture")
        return None, (carriers[:len(cuts)], stride, lay)
    want = opt.texture if opt.texture is not None else own[0][1] if own else None
    if want is None or want not in tex:
        raise SystemExit("no texture of this file belongs to this model alone: name one with --texture, or use --no-texture")
    if want not in [i for _, i in own]:
        log("WARNING: %X is used by other models of this file too: they will show the new picture" % want)
    o = away.get(want, [])
    log("the picture goes into texture %X; %s" % (want, "other files whose models show it too: " + ", ".join(o) if o else "no other file's models use it"))
    put_texture(M, tex[want], pic, modkit(opt.kit), log)
    struct.pack_into(">I", d, slots(M, mo)[0][0], want)
    return want, (carriers[:len(cuts)], stride, lay)


def put_texture(M, t, pic, K, log):
    """The picture, opaque, over a texture's bytes. A DXT5 one becomes DXT1 of twice the pixels: the same room."""
    d = M.d
    w, h, fmt, mips, a = tex_info(M, t)
    size = K.dxt_size(w, h, fmt, mips)
    rgba, pw, ph = K.png_read(pic, "the model's colour picture")
    rgba = bytearray(rgba)
    rgba[3::4] = b"\xff" * (pw * ph)
    rgba = bytes(rgba)
    if fmt == "DXT5":
        nw, nh = (w, h * 2) if h <= w else (w * 2, h)
        if K.dxt_size(nw, nh, "DXT1", mips) <= size:
            log("texture: %dx%d DXT5 becomes %dx%d DXT1" % (w, h, nw, nh))
            w, h, fmt = nw, nh, "DXT1"
            d[t + 0x26], d[t + 0x51] = CODES[fmt]
            struct.pack_into(">2H", d, t + 0x38, w, h)
    while pw > w or ph > h:                                   # halve a direction at a time until it fits
        if pw >= 2 * w and ph >= 2 * h:
            rgba, pw, ph = K.halve(rgba, pw, ph)
        else:
            break
    if (pw, ph) != (w, h):
        rgba, pw, ph = resize(rgba, pw, ph, w, h), w, h
    for _ in range(mips):
        b = K.encode(rgba, pw, ph, fmt)
        d[a:a + len(b)] = b
        a += len(b)
        rgba, pw, ph = K.halve(rgba, pw, ph)


def resize(p, w, h, nw, nh):
    """Each new pixel the mean of the old ones under it (or the nearest one when there are fewer)."""
    out = bytearray(4 * nw * nh)
    xs = [(x * w // nw, max(x * w // nw + 1, (x + 1) * w // nw)) for x in range(nw)]
    for y in range(nh):
        y0, y1 = y * h // nh, max(y * h // nh + 1, (y + 1) * h // nh)
        for x, (x0, x1) in enumerate(xs):
            n = (x1 - x0) * (y1 - y0)
            for c in range(4):
                out[4 * (y * nw + x) + c] = sum(p[4 * (j * w + i) + c] for j in range(y0, y1) for i in range(x0, x1)) // n
    return bytes(out)


def sharers(game, name, ids):
    """{texture: the other files whose materials name it}."""
    out = {}
    for n in game.names():
        if n != name and not n.startswith("imposter"):
            try:
                for i in ids & set().union(*material_objects(Pack(game.read(n))).values()):
                    out.setdefault(i, []).append(n)
            except ValueError:
                pass
    return out


def written(M, m, carriers, stride, lay):
    """The new parts read back from the bytes, for the check and the picture."""
    out, d, at = [], M.d, {x[3]: x[0] for x in lay}
    for i in carriers:
        r = m.recs[i]
        p = type("P", (), {})()
        o, s, n = f32(d, r + 0x28, 3), f32(d, r + 0x34)[0], u32(d, r + 0x48)
        p.joints, p.col, p.tan, p.kind, p.rec, p.seg, p.nv = None, None, None, "static", r, 0, n
        a = u32(d, r + 0x38)
        p.pos = [tuple(x / 32767 * s + o[k] for k, x in enumerate(struct.unpack_from(">3h", d, a + 6 * j))) for j in range(n)]
        a = u32(d, r + 0x3C)
        p.uv = [struct.unpack_from(">2e", d, a + stride * j + at[UV]) for j in range(n)]
        p.nrm = [dec(d, a + stride * j + at[NRM], 6, 3) for j in range(n)]
        p.idx = list(struct.unpack_from(">%dH" % (3 * u16(d, r + 4)), d, u32(d, r + 0x44)))
        out.append(p)
    return out
