"""A new shape on a game character's own skeleton. Standard library only.

The player's own .glb (with or without a skeleton) is fitted to the character's rest pose with a small text file of
body points (fit.json), every vertex gets the character's bones, and the result goes into the buffers of the parts it
replaces: the file does not grow, so the mod is a set of small patches like a moved-vertices mod.

  read_model    the .glb as plain parts, in the game's axes and scale
  Body          the body points and bones; weights() and pose()
  index_enc     the Edge job's compressed triangle list
  replace       writes the mesh over a model's parts, empties the others
Formats and limits: docs/MODELS.md.
"""
import math
import os
import struct
import sys

import inf2gltf as G
from inf2gltf import apply, inv, mul, norm
from inf2mesh import COL, TAN, UV, dir24_enc, enc, rnd
from inf2pack import u16, u32

HEAD = "pelvis", "spine", "chest", "neck", "head", "top"
LIMB = "shoulder", "elbow", "wrist", "hand", "hip", "knee", "ankle", "toe"
# bone: (from point, to point, the game's joint by name id, radius of the body around it in cm)
BONES = {"pelvis": ("pelvis", "spine", 0x1F1, 13), "spine": ("spine", "chest", 0x7CF9, 13), "chest": ("chest", "neck", 0x1F2, 13),
         "neck": ("neck", "head", 0x7CA4, 6), "head": ("head", "top", 0x7CA5, 9)}
for _s, _a in (("_l", (0x1F3, 0x1F4, 0x1F5, 0x207, 0x203, 0x204, 0x205, 0x7B50)), ("_r", (0x1F6, 0x1F7, 0x1F8, 0x1F9, 0x1FC, 0x1FD, 0x1FE, 0x7B4F))):
    BONES.update({"clav" + _s: ("chest", "shoulder" + _s, _a[0], 8), "arm" + _s: ("shoulder" + _s, "elbow" + _s, _a[1], 6), "fore" + _s: ("elbow" + _s, "wrist" + _s, _a[2], 5),
                  "hand" + _s: ("wrist" + _s, "hand" + _s, _a[3], 5), "thigh" + _s: ("hip" + _s, "knee" + _s, _a[4], 9), "shin" + _s: ("knee" + _s, "ankle" + _s, _a[5], 7),
                  "foot" + _s: ("ankle" + _s, "toe" + _s, _a[6], 6), "toe" + _s: ("toe" + _s, None, _a[7], 5)})
CHAINS = {"torso": ("pelvis", "spine", "chest", "neck", "head")}
for _s in ("_l", "_r"):
    CHAINS["arm" + _s] = ("arm" + _s, "fore" + _s, "hand" + _s)
    CHAINS["leg" + _s] = ("thigh" + _s, "shin" + _s, "foot" + _s, "toe" + _s)
CHAIN_OF = {b: c for c, v in CHAINS.items() for b in v}
CHAIN_OF["clav_l"] = CHAIN_OF["clav_r"] = "torso"


def sub(a, b):
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def length(a):
    return math.sqrt(dot(a, a))


def lerp(a, b, t):
    return tuple(x + (y - x) * t for x, y in zip(a, b))


def smooth01(t):
    t = 0.0 if t < 0 else 1.0 if t > 1 else t
    return t * t * (3 - 2 * t)


def to_segment(p, a, b):
    """Distance from p to the line a-b, and where on it (0..1)."""
    d = sub(b, a)
    t = max(0.0, min(1.0, dot(sub(p, a), d) / max(dot(d, d), 1e-9)))
    return length(sub(p, lerp(a, b, t))), t


# ---- the player's file ---------------------------------------------------------------------------------------------------

AXES = {"x": (1.0, 0.0, 0.0), "y": (0.0, 1.0, 0.0), "z": (0.0, 0.0, 1.0), "-x": (-1.0, 0.0, 0.0), "-y": (0.0, -1.0, 0.0), "-z": (0.0, 0.0, -1.0)}


class Part:
    """name, pos, nrm, uv, idx (flat list), mat; bones: {file's joint: weight} per vertex, or None."""


def read_model(path, fit):
    """(parts, {joint name: place}, [PNG bytes or None per material]) in the game's axes (x forward, y left, z up), in the
    file's own units. Node and skin transforms are applied first, so parts kept in different local spaces meet."""
    j, bufs = G._glb(path)
    up, front = AXES[fit.get("up", "y")], AXES[fit.get("front", "z")]
    left = cross(up, front)
    ax = lambda v: (dot(front, v), dot(left, v), dot(up, v))
    nodes, world = j["nodes"], {}

    def walk(i, m):
        world[i] = mul(m, G._local(nodes[i]))
        for c in nodes[i].get("children", ()):
            walk(c, world[i])
    kids = {c for n in nodes for c in n.get("children", ())}
    for i in range(len(nodes)):
        if i not in kids:
            walk(i, G.ONE)
    place = lambda m: ax((m[3], m[7], m[11]))
    joints = {nodes[k].get("name", "node_%d" % k): place(world[k]) for s in j.get("skins", ()) for k in s["joints"]}
    parts = []
    for i, n in enumerate(nodes):
        if "mesh" not in n:
            continue
        for pr in j["meshes"][n["mesh"]]["primitives"]:
            if pr.get("mode", 4) != 4:
                raise SystemExit("mesh '%s' is not made of triangles" % n.get("name", i))
            at, p = pr["attributes"], Part()
            pos = G._read(j, bufs, at["POSITION"])
            nrm = G._read(j, bufs, at["NORMAL"]) if "NORMAL" in at else None
            p.name, p.mat = n.get("name", "node_%d" % i), pr.get("material", 0)
            p.idx = list(G._read(j, bufs, pr["indices"])) if "indices" in pr else list(range(len(pos)))
            uv = G._read(j, bufs, at["TEXCOORD_0"]) if "TEXCOORD_0" in at else [(0.0, 0.0)] * len(pos)
            p.uv = [(u - du, v - dv) for (u, v), (du, dv) in zip(uv, uv_shift(uv, p.idx))]
            p.bones, ms = None, None
            if "skin" in n and "JOINTS_0" in at:
                sk = j["skins"][n["skin"]]
                ib = [(m[0], m[4], m[8], m[12], m[1], m[5], m[9], m[13], m[2], m[6], m[10], m[14]) for m in G._read(j, bufs, sk["inverseBindMatrices"])]
                jm = [mul(world[k], b) for k, b in zip(sk["joints"], ib)]
                nm = [nodes[k].get("name", "node_%d" % k) for k in sk["joints"]]
                f = {5121: 255.0, 5123: 65535.0}.get(j["accessors"][at["WEIGHTS_0"]]["componentType"], 1.0)
                p.bones, ms = [], []
                for js, ws in zip(G._read(j, bufs, at["JOINTS_0"]), G._read(j, bufs, at["WEIGHTS_0"])):
                    q = [(a, w / f) for a, w in zip(js, ws) if w > 0] or [(js[0], 1.0)]
                    t = sum(w for _, w in q)
                    ms.append(tuple(sum(w / t * jm[a][k] for a, w in q) for k in range(12)))
                    p.bones.append({nm[a]: w / t for a, w in q})
            else:
                ms = [world[i]] * len(pos)
            p.pos = [ax(apply(m, v)) for m, v in zip(ms, pos)]
            if nrm:
                turn = lambda m, v: tuple(m[4 * k] * v[0] + m[4 * k + 1] * v[1] + m[4 * k + 2] * v[2] for k in range(3))
                p.nrm = [norm(ax(turn(m, v))) for m, v in zip(ms, nrm)]
            else:
                p.nrm = flat_normals(p.pos, p.idx)
            parts.append(p)
    pics = []
    for m in j.get("materials", [{}]):
        t = m.get("pbrMetallicRoughness", {}).get("baseColorTexture")
        if t is None:
            pics.append(None)
            continue
        im = j["images"][j["textures"][t["index"]]["source"]]
        if "bufferView" not in im:
            raise SystemExit("the pictures must be inside the .glb")
        v = j["bufferViews"][im["bufferView"]]
        o = v.get("byteOffset", 0)
        pics.append(bytes(bufs[v["buffer"]][o:o + v["byteLength"]]))
    return parts, joints, pics


def uv_shift(uv, idx):
    """Whole numbers to take off each vertex so the picture is used inside 0..1 (pictures repeat; an atlas does not)."""
    root = list(range(len(uv)))

    def find(a):
        while root[a] != a:
            root[a] = root[root[a]]
            a = root[a]
        return a
    for i in range(0, len(idx), 3):
        a, b, c = (find(x) for x in idx[i:i + 3])
        root[b] = a
        root[find(c)] = a
    lo = {}
    for i, (u, v) in enumerate(uv):
        r = find(i)
        q = lo.get(r, (u, v))
        lo[r] = (min(u, q[0]), min(v, q[1]))
    return [tuple(math.floor(x + 1e-4) for x in lo[find(i)]) for i in range(len(uv))]


def flat_normals(pos, idx):
    acc = [(0.0, 0.0, 0.0)] * len(pos)
    for i in range(0, len(idx), 3):
        a, b, c = idx[i:i + 3]
        x = cross(sub(pos[b], pos[a]), sub(pos[c], pos[a]))
        for k in (a, b, c):
            acc[k] = tuple(p + q for p, q in zip(acc[k], x))
    return [norm(v) for v in acc]


# ---- fitting ---------------------------------------------------------------------------------------------------------------

def game_points(skel):
    """The body points of the game's character, from its rest pose."""
    by_id = {i: k for k, i in enumerate(skel.ids[:skel.n_skin])}
    pts, num = {}, {}
    for b, (a, _, jid, _) in BONES.items():
        if jid not in by_id:
            raise SystemExit("this model's skeleton has no joint %X (%s): only Cole's own skeleton is known here" % (jid, b))
        k = num[b] = by_id[jid]
        if not b.startswith("clav"):
            m = inv(skel.ibm[k])
            pts[a] = (m[3], m[7], m[11])
    for s, k in (("_l", 0x208), ("_r", 0x202)):
        m = inv(skel.ibm[by_id[k]])
        pts["hand" + s] = (m[3], m[7], m[11])
    pts["top"] = (pts["head"][0], 0.0, pts["head"][2] + 15.5)
    return pts, num


class Body:
    """One character file on one game skeleton."""

    def __init__(self, parts, joints, fit, skel):
        self.game, self.num = game_points(skel)
        self.parts, self.fit = parts, fit
        pts = {}
        for k, v in fit["points"].items():
            if isinstance(v, str):
                if v not in joints:
                    raise SystemExit("the file has no joint '%s' (it has: %s)" % (v, ", ".join(sorted(joints)) or "none"))
                v = joints[v]
            pts[k] = tuple(float(x) for x in v)
        mid = pts["pelvis"][1]
        for n in LIMB:                                       # one side given: the other is its mirror picture
            for a, b in (("_l", "_r"), ("_r", "_l")):
                if n + a in pts and n + b not in pts:
                    x, y, z = pts[n + a]
                    pts[n + b] = (x, 2 * mid - y, z)
        miss = [n for n in HEAD if n not in pts] + [n + s for n in LIMB for s in ("_l", "_r") if n + s not in pts]
        if miss:
            raise SystemExit("fit.json lacks the points: " + ", ".join(miss))
        low = min(v[2] for p in parts for v in p.pos)
        s = fit.get("scale") or (self.game["pelvis"][2]) / (pts["pelvis"][2] - low)
        o = pts["pelvis"]
        self.scale = s
        go = lambda v: ((v[0] - o[0]) * s + self.game["pelvis"][0], (v[1] - o[1]) * s, (v[2] - low) * s)
        self.go = go
        self.back = lambda v: ((v[0] - self.game["pelvis"][0]) / s + o[0], v[1] / s + o[1], v[2] / s + low)
        for p in parts:
            p.pos = [go(v) for v in p.pos]
        self.pts = {k: go(v) for k, v in pts.items()}

    # ---- which bones hold a vertex ----

    def segments(self, b):
        a, c, _, r = BONES[b]
        p = self.pts
        return (p[a], p[c] if c else tuple(x + y for x, y in zip(p[a], (8.0, 0, 0))), r)

    def weights(self):
        """Per part, per vertex {bone: weight}: the nearest body region first, cleaned and softened over the surface, then
        along the region's own bones. Left and right never mix, an arm never pulls the body."""
        key, node, nodes = {}, [], []                        # vertices at one place are one node
        for p in self.parts:
            row = []
            for v in p.pos:
                k = tuple(rnd(x * 10) for x in v)
                if k not in key:
                    key[k] = len(nodes)
                    nodes.append(v)
                row.append(key[k])
            node.append(row)
        edges = [set() for _ in nodes]
        for p, row in zip(self.parts, node):
            for i in range(0, len(p.idx), 3):
                a, b, c = (row[k] for k in p.idx[i:i + 3])
                for x, y in ((a, b), (b, c), (c, a)):
                    if x != y:
                        edges[x].add(y)
                        edges[y].add(x)
        fixed = {}                                           # whole parts bound by hand: {"part name": ["bone", ..]}
        for p, row in zip(self.parts, node):
            f = self.fit.get("parts", {}).get(p.name)
            if f:
                fixed.update((n, tuple([f] if isinstance(f, str) else f)) for n in row)
        for box in self.fit.get("boxes", ()):                # pieces bound by hand: every connected piece wholly past a limit
            for piece in pieces(edges):
                if not any(n in fixed for n in piece) and all(self._inside(nodes[n], box) for n in piece):
                    fixed.update((n, tuple(box["bones"])) for n in piece)
        for k in self.fit.get("behind", ()):                 # what hangs behind the body: every vertex behind a line down the back
            line = sorted(self.go((x, 0.0, z))[2::-2] for z, x in k["line"])
            for n, v in enumerate(nodes):
                if n not in fixed and line[0][0] <= v[2] <= line[-1][0]:
                    (z0, x0), (z1, x1) = next(q for q in zip(line, line[1:]) if v[2] <= q[1][0])
                    if v[0] < x0 + (x1 - x0) * (v[2] - z0) / max(z1 - z0, 1e-9):
                        fixed[n] = tuple(k["bones"])
        chains = {c: [self.segments(b) for b in v] for c, v in CHAINS.items()}
        chains["torso"] += [self.segments("clav_l")[:1] + (lerp(self.pts["chest"], self.pts["shoulder_l"], 0.6), 8), self.segments("clav_r")[:1] + (lerp(self.pts["chest"], self.pts["shoulder_r"], 0.6), 8)]
        if self.fit.get("arm_radius"):
            for c in ("arm_l", "arm_r"):
                chains[c] = [(a, b, self.fit["arm_radius"]) for a, b, _ in chains[c]]
        if self.fit.get("torso_radius"):
            chains["torso"] = [(a, b, self.fit["torso_radius"] if i in (0, 1, 2) else r) for i, (a, b, r) in enumerate(chains["torso"])]
        label = []
        for v in nodes:
            best = min((min(to_segment(v, a, b)[0] - r for a, b, r in segs), c) for c, segs in chains.items())
            label.append("leg" if best[1].startswith("leg") else best[1])
            if best[1] == "torso" and v[2] < self.pts["hip_l"][2]:
                label[-1] = "leg"
        for c in ("arm_l", "arm_r", "torso", "leg"):         # an island of one region inside another belongs to the other
            for piece in pieces(edges, [l == c for l in label]):
                around = [label[y] for x in piece for y in edges[x] if label[y] != c]
                if around and len(piece) < 12 and not any(n in fixed for n in piece):
                    l = max(set(around), key=around.count)
                    for x in piece:
                        label[x] = l
        arm = [(0.0, 0.0) if n in fixed else {"arm_l": (1.0, 0.0), "arm_r": (0.0, 1.0)}.get(l, (0.0, 0.0)) for n, l in enumerate(label)]
        for _ in range(int(self.fit.get("soften", 2))):
            new = []
            for n, e in enumerate(edges):
                q = [arm[y] for y in e] or [arm[n]]
                new.append(tuple(0.5 * arm[n][k] + 0.5 * sum(x[k] for x in q) / len(q) for k in (0, 1)))
            arm = new
        out = []
        for n, v in enumerate(nodes):
            w = {}
            if n in fixed:
                self._chain(w, v, fixed[n], 1.0)
            else:
                l, r = arm[n]
                l, r = (l, 0.0) if l >= r else (0.0, r)
                for s, x in (("_l", l), ("_r", r)):
                    if x > 0.02:
                        self._chain(w, v, CHAINS["arm" + s], x)
                self._body(w, v, 1.0 - sum(x for x in (l, r) if x > 0.02))
            q = sorted(w.items(), key=lambda x: -x[1])[:4]
            t = sum(x for _, x in q)
            out.append({b: x / t for b, x in q if x / t > 0.01})
        self.w = [[out[n] for n in row] for row in node]
        return self.w

    def _inside(self, v, box):
        return all(box.get(k, [-1e9, 1e9])[0] <= x <= box.get(k, [-1e9, 1e9])[1] for k, x in zip("xyz", self.back(v)))

    def _chain(self, w, v, bones, amount):
        """Shares `amount` along bones joined end to end: each joint blends over a short stretch of the limb."""
        left, width = amount, self.fit.get("bend", 5.0)
        for k, b in enumerate(bones):
            if k + 1 == len(bones):
                x = left
            else:
                a, c, _ = self.segments(b)
                e = self.segments(bones[k + 1])[1]
                d = norm(tuple(p + q for p, q in zip(norm(sub(c, a)), norm(sub(e, c)))))     # the plane that halves the bend
                x = left * (1 - smooth01(dot(sub(v, c), d) / (2 * width) + 0.5))
            if x > 0:
                w[b] = w.get(b, 0.0) + x
            left -= x

    def _body(self, w, v, amount):
        if amount <= 0:
            return
        p = self.pts
        hip, knee = p["hip_l"], p["knee_l"]
        reach = 0.22 * length(sub(hip, knee))
        leg = smooth01((hip[2] + reach * 0.4 - v[2]) / (1.6 * reach))
        mid = p["pelvis"][1]
        near = [min(to_segment(v, *self.segments(b)[:2])[0] for b in CHAINS["leg" + s][:3]) for s in ("_l", "_r")]
        side = smooth01((near[1] - near[0]) / 8.0 + 0.5) if v[2] > knee[2] + reach else float(near[0] < near[1])
        for s, x in (("_l", side), ("_r", 1 - side)):
            if leg * x > 0:
                self._chain(w, v, CHAINS["leg" + s], amount * leg * x)
        t = {}
        self._chain(t, v, CHAINS["torso"], amount * (1 - leg))
        c = t.get("chest", 0.0)                              # the tops of the shoulders go with the collar bones
        s = "_l" if v[1] > mid else "_r"
        sh = p["shoulder" + s]
        f = 0.7 * smooth01(abs(v[1] - mid) / abs(sh[1] - mid) * 1.6 - 0.6) * smooth01((v[2] - sh[2]) / 12 + 1.0)
        if c * f > 0:
            t["chest"] = c * (1 - f)
            t["clav" + s] = c * f
        for b, x in t.items():
            w[b] = w.get(b, 0.0) + x

    def skin_of_file(self, names):
        """The file's own weights, its joints renamed to our bones ({"its joint": "bone"}), where a part has them."""
        for p, row in zip(self.parts, self.w):
            for i, q in enumerate(p.bones or ()):
                d = {}
                for k, x in q.items():
                    if k in names:
                        d[names[k]] = d.get(names[k], 0.0) + x
                if sum(d.values()) > 0.99:
                    row[i] = d

    # ---- from the file's pose to the game's rest pose ----

    def pose(self):
        """Turns and moves every bone onto the game's, its length included; the thickness stays the file's."""
        g, m = self.game, {}
        for b, (a, c, _, _) in BONES.items():
            src, dst = self.pts, g
            if b.startswith("toe"):
                continue
            if b.startswith("clav"):
                m[b] = None
                continue
            p0, p1, q0, q1 = src[a], src[c], dst[a], dst[c]
            if b == "head" or b in self.fit.get("rigid", ()):
                q1 = tuple(x + y for x, y in zip(q0, sub(p1, p0)))             # the head keeps its size and direction
            d0, d1 = sub(p1, p0), sub(q1, q0)
            l0, l1 = length(d0), length(d1)
            m[b] = (p0, q0, norm(d0), norm(d1), l1 / l0)
        for s in ("_l", "_r"):
            m["clav" + s] = m["chest"]
            m["toe" + s] = m["foot" + s]

        def move(t, v):
            p0, q0, u, w, k = t
            d = sub(v, p0)
            h = dot(d, u)
            d = tuple(x + y * h * (k - 1) for x, y in zip(d, u))
            return tuple(x + y for x, y in zip(turn(u, w, d), q0))

        def turn(u, w, v):
            c = dot(u, w)
            x = cross(u, w)
            if c < -0.9999:
                return tuple(-y for y in v)
            a, b = cross(x, v), dot(x, v) / (1 + c)
            return tuple(c * v[i] + a[i] + b * x[i] for i in range(3))
        for p, row in zip(self.parts, self.w):
            pos, nrm = [], []
            for v, n, w in zip(p.pos, p.nrm, row):
                q = [(move(m[b], v), turn(m[b][2], m[b][3], n), x) for b, x in w.items()]
                pos.append(tuple(sum(a[k] * x for a, _, x in q) for k in range(3)))
                nrm.append(norm(tuple(sum(a[k] * x for _, a, x in q) for k in range(3))))
            p.pos, p.nrm = pos, nrm

    def joints(self):
        """Per part, per vertex [(the game's joint number, weight)]."""
        out = []
        for row in self.w:
            r = []
            for w in row:
                d = {}
                for b, x in w.items():
                    d[self.num[b]] = d.get(self.num[b], 0.0) + x
                r.append(sorted(d.items(), key=lambda q: -q[1])[:4])
            out.append(r)
        return out


def pieces(edges, use=None):
    """The connected pieces of a graph (of its nodes with use[n] true)."""
    seen, out = set(), []
    for s in range(len(edges)):
        if s in seen or (use and not use[s]):
            continue
        seen.add(s)
        q, p = [s], []
        while q:
            x = q.pop()
            p.append(x)
            for y in edges[x]:
                if y not in seen and (not use or use[y]):
                    seen.add(y)
                    q.append(y)
        out.append(p)
    return out


# ---- pictures --------------------------------------------------------------------------------------------------------------

def resize(rgba, w, h, nw, nh):
    """Bilinear, or the mean of four for each halving."""
    import modkit as K
    while w >= 2 * nw and h >= 2 * nh:
        rgba, w, h = K.halve(rgba, w, h)
    if (w, h) == (nw, nh):
        return rgba
    out = bytearray(nw * nh * 4)
    xs = []
    for x in range(nw):
        f = min(max((x + 0.5) * w / nw - 0.5, 0), w - 1)
        a = int(f)
        xs.append((4 * a, 4 * min(a + 1, w - 1), f - a))
    for y in range(nh):
        f = min(max((y + 0.5) * h / nh - 0.5, 0), h - 1)
        a = int(f)
        r0, r1, t = rgba[4 * w * a:4 * w * (a + 1)], rgba[4 * w * min(a + 1, h - 1):][:4 * w], f - a
        o = 4 * nw * y
        for a, b, s in xs:
            for c in range(4):
                p = r0[a + c] + (r0[b + c] - r0[a + c]) * s
                q = r1[a + c] + (r1[b + c] - r1[a + c]) * s
                out[o] = int(p + (q - p) * t + 0.5)
                o += 1
    return bytes(out)


def atlas(pics, size):
    """One size x size picture of all materials' PNGs, and each one's (u, v, width, height) in it."""
    import modkit as K
    n = len(pics)
    grid = {1: (1, 1), 2: (2, 1)}.get(n) or ((2, 2) if n <= 4 else (4, 4))
    if n > 16:
        raise SystemExit("more than 16 materials")
    tw, th = size // grid[0], size // grid[1]
    out, place = bytearray(b"\x80\x80\x80\xff" * (size * size)), []
    for i, png in enumerate(pics):
        x, y = i % grid[0] * tw, i // grid[0] * th
        if png:
            rgba, w, h = K.png_read(png)
            rgba = resize(rgba, w, h, tw, th)
            for r in range(th):
                a = 4 * ((y + r) * size + x)
                out[a:a + 4 * tw] = rgba[4 * tw * r:4 * tw * (r + 1)]
        place.append((x / size, y / size, tw / size, th / size, 0.75 / tw, 0.75 / th))
    out[3::4] = b"\xff" * (size * size)
    return bytes(out), place


# ---- the Edge job's data -----------------------------------------------------------------------------------------------------

def index_enc(tri):
    """Triangles [(a, b, c)], the vertices numbered by first use -> the compressed list (the opposite of index_dec)."""
    lst, codes, p = [], [], None
    for t in tri:
        hit = None
        if p:                                                # a side shared with the triangle before, one new corner
            for q, e in ((0, (p[0], p[2])), (1, (p[2], p[1])), (2, (p[1], p[0]))):
                for r in range(3):
                    if (t[r], t[(r + 1) % 3]) == e:
                        hit = q, e + (t[(r + 2) % 3],)
        if hit:
            codes.append(hit[0])
            lst.append(hit[1][2])
            p = hit[1]
        else:
            codes.append(3)
            lst += t
            p = tuple(t)
    flags, val, ctr = [], [], 0
    for x in lst:
        if x == ctr:
            flags.append(0)
            ctr += 1
        else:
            flags.append(1)
            val.append(x)
    dl = [v - (val[i - 8] if i >= 8 else 0) for i, v in enumerate(val)]
    bias = -min(dl + [0])
    c = max([d + bias for d in dl] + [0]).bit_length()       # no numbers: width 0, or the job's unpacker runs over its memory
    flags += [0] * (-len(flags) % 8)
    codes += [0] * (-len(codes) % 4)
    bits = 0
    for d in dl:
        bits = bits << c | (d + bias)
    nb = (len(dl) * c + 7) // 8
    bits <<= 8 * nb - len(dl) * c
    b = struct.pack(">3H2B", len(dl), bias, len(flags) // 8, c, 0)
    b += bytes(sum(flags[i + k] << (7 - k) for k in range(8)) for i in range(0, len(flags), 8))
    b += bytes(codes[i] << 6 | codes[i + 1] << 4 | codes[i + 2] << 2 | codes[i + 3] for i in range(0, len(codes), 4))
    b += bits.to_bytes(nb, "big")
    n, start = len(tri), 8 + len(flags) // 8 + (2 * len(tri) + 7) // 8      # the unpacker works in place: its steps must not meet
    if val and (((start + 15) & -16) + 2 * len(val) + 48 > ((6 * n + 15) & -16) or c > 15):
        raise ValueError("an index list the game's unpacker cannot take (%d triangles, %d explicit numbers)" % (n, len(val)))
    return b + b"\0" * (-len(b) % 16)


def tangents(v):
    """v: [(pos, nrm, uv, ..)] and triangles come from split(): unit tangents along the picture's u, with the side of v."""
    vs, tri = v
    acc = [[0.0] * 3 for _ in vs]
    bit = [[0.0] * 3 for _ in vs]
    for t in tri:
        a, b, c = (vs[k] for k in t)
        e1, e2 = sub(b[0], a[0]), sub(c[0], a[0])
        du1, dv1, du2, dv2 = b[2][0] - a[2][0], b[2][1] - a[2][1], c[2][0] - a[2][0], c[2][1] - a[2][1]
        det = du1 * dv2 - du2 * dv1
        if abs(det) < 1e-12:
            continue
        for k in t:
            for i in range(3):
                acc[k][i] += (e1[i] * dv2 - e2[i] * dv1) / det
                bit[k][i] += (e2[i] * du1 - e1[i] * du2) / det
    out = []
    for q, t, b in zip(vs, acc, bit):
        n = q[1]
        d = dot(n, t)
        t = tuple(x - d * y for x, y in zip(t, n))
        if length(t) < 1e-6:
            t = cross(n, (0.0, 0.0, 1.0) if abs(n[2]) < 0.9 else (1.0, 0.0, 0.0))
        t = norm(t)
        out.append((t, 1.0 if dot(cross(n, t), b) >= 0 else -1.0))
    return out


def split(parts, joints, two_sided=(), max_v=1024, max_t=1500):
    """Segments: [(vertices [(pos, nrm, uv, [(joint, weight)])], triangles)], the vertices numbered by first use."""
    out, vs, tri, num = [], [], [], {}
    for k, p in enumerate(parts):
        ts = [tuple(p.idx[i:i + 3]) + (1,) for i in range(0, len(p.idx), 3)]
        if p.name in two_sided:
            ts += [(a, c, b, -1) for a, b, c, _ in ts]
        for a, b, c, s in ts:
            if len({p.pos[x] for x in (a, b, c)}) < 3:
                continue
            new = sum((k, s, x) not in num for x in (a, b, c))
            if len(vs) + new > max_v or len(tri) >= max_t:
                out.append((vs, tri))
                vs, tri, num = [], [], {}
            t = []
            for x in (a, b, c):
                q = (k, s, x)
                if q not in num:
                    num[q] = len(vs)
                    vs.append((p.pos[x], tuple(s * y for y in p.nrm[x]), p.uv[x], joints[k][x]))
                t.append(num[q])
            tri.append(tuple(t))
    return out + [(vs, tri)]


def hole(ni):
    """Room for the part's draw commands (16-byte units), as in the game's own files."""
    return 16 if ni > 5600 else 15 if ni > 4560 else 14 if ni > 3300 else 13 if ni > 2560 else 12 if ni > 1440 else 11 if ni > 400 else 10


class Room:
    """Free stretches of the file, given out again in pieces."""

    def __init__(self, spans, gap=0):
        self.free = []
        for a, b in sorted(spans):
            if self.free and a <= self.free[-1][1] + gap:
                self.free[-1][1] = max(self.free[-1][1], b)
            else:
                self.free.append([a, b])

    def take(self, n, align=16):
        for f in self.free:
            a = (f[0] + align - 1) & -align
            if a + n <= f[1]:
                f[0] = a + n
                return a
        raise SystemExit("the new shape is larger than the parts it replaces (no room for %d bytes)" % n)


def replace(M, m, target, segs, like=None, keep=()):
    """Writes segments over the skinned records of model m. target: the record that draws them (its place in the draw list
    decides when the game shows it); like: the record whose material is used; keep: records left as they are.
    Every other skinned record gets a few triangles of no size."""
    d = M.d
    recs = [r for r in m.recs if r in M.edge and r not in keep]
    like = like or target
    lay = M.load_edge(like, 0, False).streams[0]
    stride, lay = lay[1], lay[2]
    third = sorted(x for i in range(M.edge[like][1]) for x in third_uv(M, like, i))
    third = third[len(third) // 2] if third else 0.0
    main, gpu, slots = [], [], []
    for r in recs:
        for i in range(M.edge[r][1]):
            s = M.edge_seg(M.edge[r][0] + 0x50 * i)
            slots.append(s["at"])
            main += [(s[k][0], s[k][0] + s[k][1]) for k in ("idx", "pos", "tan", "skin") if s[k][1]]
            gpu.append((s["gpu"][0], s["gpu"][0] + s["gpu"][1]))
    main, gpu = Room(main), Room(gpu, 15)
    first = M.edge[target][0]
    if len(segs) > M.edge[target][1]:
        raise SystemExit("the new shape needs %d segments of 1024 vertices, the part it replaces has %d" % (len(segs), M.edge[target][1]))
    step = M.step.get(target, 1 / 64.0)

    def put(at, vs, tri):
        x0 = [min(rnd(v[0][k] / step) for v in vs) for k in range(3)]
        tan = tangents((vs, tri))
        js = sorted({j for v in vs for j, _ in v[3]})
        runs = joint_runs(js)
        pal = [j for a, n in runs for j in range(a, a + n)]
        pos, tn, sk, gp = bytearray(), bytearray(), bytearray(), bytearray()
        for v, (t, w) in zip(vs, tan):
            q = [rnd(v[0][k] / step) - x0[k] for k in range(3)]
            if max(q) > 65535:
                raise SystemExit("the shape is too large for one part")
            pos += struct.pack(">3H", *q) + dir24_enc(v[1], w)
            tn += dir24_enc(t, w)
            ws = [max(1, rnd(255 * x)) for _, x in v[3]]
            ws[0] += 255 - sum(ws)
            for k in range(4):
                sk += bytes((ws[k], pal.index(v[3][k][0]))) if k < len(ws) else b"\0\0"
            one = bytearray(stride)
            for o, t2, c, a in lay:
                val = tuple(v[2]) + (third,) if a == UV else (1.0,) * 4 if a == COL else tuple(v[2]) + (0.0, 0.0) if a == TAN or t2 != 6 else (0.0, 0.0, 1.0)
                b = enc(val[:c], t2, c)
                one[o:o + len(b)] = b
            gp += one
        idx = index_enc(tri)
        pad = lambda b: bytes(b) + b"\0" * (-len(b) % 16)
        pos, tn, sk2 = pad(pos), pad(tn), pad(sk)
        at_idx, at_pos, at_tan, at_sk = main.take(len(idx), 128), main.take(len(pos)), main.take(len(tn)), main.take(len(sk2))
        at_gpu = gpu.take(len(gp))
        for a, b in ((at_idx, idx), (at_pos, pos), (at_tan, tn), (at_sk, sk2), (at_gpu, gp)):
            d[a:a + len(b)] = b
        d[at + 1] = hole(3 * len(tri))
        struct.pack_into(">2H", d, at + 8, len(vs), 3 * len(tri))
        struct.pack_into(">5I", d, at + 0x10, at_idx, at_pos, at_tan, at_gpu, at_sk)
        (a0, n0), (a1, n1) = (runs + [(0, 0)])[:2]
        struct.pack_into(">3H", d, at + 0x24, len(idx), len(pos), len(tn))
        struct.pack_into(">I", d, at + 0x2C, len(gp))
        struct.pack_into(">5H", d, at + 0x30, len(sk2), a0 * 48, a1 * 48, n0 * 48, n1 * 48)
        struct.pack_into(">3i", d, u32(d, at + 0x3C), *x0)

    for i, (vs, tri) in enumerate(segs):
        put(first + 0x50 * i, vs, tri)
    vs = [v for s in segs for v in s[0]]
    lo, hi = [min(v[0][k] for v in vs) for k in range(3)], [max(v[0][k] for v in vs) for k in range(3)]
    struct.pack_into(">6f", d, target + 0x10, *lo, *hi)
    struct.pack_into(">H", d, target + 4, sum(len(t) for _, t in segs))
    struct.pack_into(">I", d, target + 0x3C, len(segs))
    if like != target:
        d[target:target + 4] = d[like:like + 4]
        d[target + 8:target + 12] = d[like + 8:like + 12]
    root = segs[0][0][0][3][0][0]
    for r in recs:
        if r != target:
            c = tuple((a + b) / 2 for a, b in zip(lo, hi))
            none = [(0, 1 + k % 15, 1 + (k + 1) % 15) for k in range(64)]      # a fan, round and round
            put(M.edge[r][0], [(c, (0.0, 0.0, 1.0), (0.5, 0.5), [(root, 1.0)])] * 16, none)
            struct.pack_into(">H", d, r + 4, len(none))
            struct.pack_into(">I", d, r + 0x3C, 1)
    return lo, hi


def third_uv(M, r, i):
    p = M.load_edge(r, i, False)
    if not p.streams:
        return []
    from inf2mesh import dec
    g, st, lay = p.streams[0]
    for o, t, c, a in lay:
        if a == UV and c >= 3:
            return [dec(M.d, g + j * st + o, t, c)[2] for j in range(0, p.nv, 7)]
    return []


def joint_runs(js):
    """At most two runs (first joint, count) that cover the joints: the widest gap splits them."""
    gap = max(((b - a, i) for i, (a, b) in enumerate(zip(js, js[1:]))), default=(1, 0))
    if gap[0] <= 1:
        return [(js[0], js[-1] - js[0] + 1)]
    i = gap[1]
    return [(js[0], js[i] - js[0] + 1), (js[i + 1], js[-1] - js[i + 1] + 1)]


# ---- textures in place -------------------------------------------------------------------------------------------------------

def tex_object(M, tid):
    for a, k in M.ptr.items():
        t = a - 0x20
        if k == 1 and t >= 0 and u32(M.d, t + 0x10) == 0x1E02 and u32(M.d, t + 0x4C) == tid:
            return t
    raise SystemExit("texture %X is not in this file" % tid)


def redirect(M, tid, other):
    """Texture tid shows texture other's memory, with its size and format."""
    d = M.d
    a, b = tex_object(M, tid), tex_object(M, other)
    d[a + 0x20:a + 0x4C] = d[b + 0x20:b + 0x4C]
    d[a + 0x50:a + 0x54] = d[b + 0x50:b + 0x54]


def put_texture(M, tid, rgba, w, h):
    """rgba over texture tid, in its own size, format and mip count."""
    import modkit as K
    d, t = M.d, tex_object(M, tid)
    fmt = {3: "DXT1", 4: "DXT3", 5: "DXT5"}[d[t + 0x51]]
    tw, th, mips = u16(d, t + 0x38), u16(d, t + 0x3A), d[t + 0x50]
    key = (rgba, tw, th, fmt, mips)
    if key not in _done:
        _done[key] = K.dds_file(resize(rgba, w, h, tw, th), K.Tex(0, tw, th, fmt, mips))[128:]
    b, a = _done[key], u32(d, t + 0x20)
    d[a:a + len(b)] = b


_done = {}


def need_kit(path=None):
    """The kit's picture code (modkit.py): beside this folder, or where --kit / INF2_MODKIT says."""
    here = os.path.dirname(os.path.abspath(__file__))
    for p in (path, os.environ.get("INF2_MODKIT"), os.path.dirname(here)):
        if p and os.path.exists(os.path.join(p, "modkit.py")):
            sys.path.insert(0, p)
            import modkit                                    # noqa: F401
            return
    raise SystemExit("modkit.py was not found: give its folder with --kit")
