"""The 3D models inside an inFAMOUS 2 .xpps: find, decode and encode them. Standard library only.

Two kinds of mesh part ("record"):
  static (0x50 bytes): vertex and index streams the graphics card reads as they are.
  edge   (0x40 bytes): a list of 0x50-byte segments that the Edge geometry job (SPU job 223) unpacks every
                       frame: positions, normals and tangents packed, indices compressed, skin weights beside them.
Formats: docs/MODELS.md. All addresses are data-space addresses (see inf2pack.Pack).
"""
import bisect
import math
import struct

from inf2pack import f32, u16, u32

NONE = 0xFFFFFFFF
POS, NRM, COL, UV, TAN = 0, 2, 3, 8, 10      # vertex attribute numbers of the usual shaders
NAMES = {1: "s16n", 2: "f32", 3: "f16", 4: "u8n", 5: "s16", 6: "cmp", 7: "u8"}
WIDTH = {1: 2, 2: 4, 3: 2, 4: 1, 5: 2, 7: 1}


# ---- numbers ----------------------------------------------------------------------------------------------------

def rnd(x):
    return int(math.floor(x + 0.5))


def clamp(v, a, b):
    return a if v < a else b if v > b else v


def cmp_dec(w):
    x, y, z = w & 0x7FF, w >> 11 & 0x7FF, w >> 22
    x -= (x & 0x400) << 1
    y -= (y & 0x400) << 1
    z -= (z & 0x200) << 1
    return (x / 1023.0, y / 1023.0, z / 511.0)


def cmp_enc(v):
    x, y = (clamp(rnd(c * 1023), -1023, 1023) & 0x7FF for c in v[:2])
    return (clamp(rnd(v[2] * 511), -511, 511) & 0x3FF) << 22 | y << 11 | x


K1, K2 = struct.unpack(">2f", bytes.fromhex("46352E7CC6353150"))
# the last four bits: which axis is rebuilt from the other two, its sign, and the handedness
DIR_AXIS = (0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2)


def dir24_dec(b):
    """3 bytes -> (x, y, z, w): two 10-bit components, the largest one rebuilt, w = +-1."""
    q = b[0] << 16 | b[1] << 8 | b[2]
    sel = q & 15
    m = [(1.0 + c / 8388608.0) * K1 + K2 for c in (q >> 14, q >> 4 & 0x3FF)]
    h = math.sqrt(max(0.0, 1.0 - m[0] * m[0] - m[1] * m[1]))
    if sel >= 12:
        return (0.0, 0.0, 1.0, 1.0)
    if not sel & 1:
        h = -h
    ax = DIR_AXIS[sel]
    v = (h, m[0], m[1]) if ax == 0 else (m[0], h, m[1]) if ax == 1 else (m[0], m[1], h)
    return v + ((1.0 if sel & 2 else -1.0),)


def dir24_enc(v, w):
    ax = max(range(3), key=lambda i: abs(v[i]))
    rest = [v[i] for i in range(3) if i != ax]
    q = [clamp(rnd(((c - K2) / K1 - 1.0) * 8388608.0), 0, 1023) for c in rest]
    r = q[0] << 14 | q[1] << 4 | ax << 2 | (2 if w > 0 else 0) | (1 if v[ax] >= 0 else 0)
    return bytes((r >> 16, r >> 8 & 255, r & 255))


def dec(d, a, t, n):
    if t == 6:
        return cmp_dec(u32(d, a))
    if t == 2:
        return struct.unpack_from(">%df" % n, d, a)
    if t == 3:
        return struct.unpack_from(">%de" % n, d, a)
    if t == 1:
        return tuple(x / 32767.0 for x in struct.unpack_from(">%dh" % n, d, a))
    if t == 5:
        return tuple(float(x) for x in struct.unpack_from(">%dh" % n, d, a))
    if t == 4:
        return tuple(x / 255.0 for x in d[a:a + n])
    return tuple(float(x) for x in d[a:a + n])


def enc(v, t, n):
    if t == 6:
        return struct.pack(">I", cmp_enc(v))
    if t == 2:
        return struct.pack(">%df" % n, *v[:n])
    if t == 3:
        return struct.pack(">%de" % n, *[clamp(x, -65504.0, 65504.0) for x in v[:n]])
    if t == 1:
        return struct.pack(">%dh" % n, *[clamp(rnd(x * 32767), -32768, 32767) for x in v[:n]])
    if t == 4:
        return bytes(clamp(rnd(x * 255), 0, 255) for x in v[:n])
    raise ValueError("format %d" % t)


def index_dec(b, count):
    """The Edge job's compressed triangle list -> count u16 indices (count = 3 x triangles)."""
    t = count // 3
    n0, bias, nl, c = u16(b, 0), u16(b, 2), u16(b, 4), b[6]
    cb = (2 * t + 7) >> 3
    flags, codes = 8, 8 + nl
    nbytes = (n0 * c + 7) // 8
    bits = int.from_bytes(b[codes + cb:codes + cb + nbytes].ljust(nbytes, b"\0"), "big")
    val = [0] * n0
    for i in range(n0):
        r = bits >> (8 * nbytes - (i + 1) * c) & ((1 << c) - 1) if c else 0
        val[i] = (r - bias + (val[i - 8] if i >= 8 else 0)) & 0xFFFF
    lst, k, ctr = [], 0, 0
    for i in range(8 * nl):
        if b[flags + (i >> 3)] >> (7 - (i & 7)) & 1:
            lst.append(val[k] if k < n0 else 0)
            k += 1
        else:
            lst.append(ctr)
            ctr += 1
    out, p, e = [], (0, 0, 0), 0
    for i in range(t):
        q = b[codes + (i >> 2)] >> (6 - 2 * (i & 3)) & 3
        if q == 3:
            p = (lst[e], lst[e + 1], lst[e + 2])
            e += 3
        else:
            n = lst[e]
            e += 1
            p = (p[0], p[2], n) if q == 0 else (p[2], p[1], n) if q == 1 else (p[1], p[0], n)
        out.extend(p)
    return out


# ---- vertex layouts, from the player's own all_shaders.xpps ---------------------------------------------------------

class Layouts:
    """shader id -> stride -> [ [(offset, type, size, attribute)], ... ]"""

    def __init__(self, pack):
        self.by_shader, self.any = {}, {}
        d = pack.data
        for f in pack.files:
            o, n = f[2], f[1]
            if f[0] != 0x0E100000 or n < 0x30:
                continue
            sid = u32(d, u32(d, o) + 16)
            m = self.by_shader.setdefault(sid, {})
            for a in range(o, o + n - 16, 4):
                c, s = d[a], d[a + 1]
                if d[a + 2] != c or not 1 <= c <= 8 or not 4 <= s <= 64 or any(d[a + 3:a + 8]) or a + 8 + 8 * c > o + n:
                    continue
                e = []
                for j in range(c):
                    q = d[a + 8 + 8 * j:a + 16 + 8 * j]
                    if not 1 <= q[1] <= 7 or not 1 <= q[2] <= 4 or q[5] > 15 or q[0] >= s:
                        break
                    e.append((q[0], q[1], q[2], q[5]))
                else:
                    e.sort()
                    for t in (m, self.any):
                        x = t.setdefault(s, [])
                        if e not in x:
                            x.append(e)

    def strides(self, sid, has_pos):
        """{stride: layouts} a shader has for a position stream / for a stream without positions."""
        for m in (self.by_shader.get(sid, {}), self.any):
            r = {}
            for s, v in m.items():
                w = [e for e in v if any(x[3] == POS for x in e) == has_pos]
                if w:
                    r[s] = w
            if r:
                return r
        return {}

    @staticmethod
    def pick(lays, stride, d, a, n, score_only=False):
        """The fullest layout whose numbers look right on the stream at a (or how right they look)."""
        best = None
        for e in lays:
            good = tot = 0
            for i in range(0, n, max(1, n // 64)):
                for o, t, c, at in e:
                    if t == 3 or t == 2:
                        for v in dec(d, a + i * stride + o, t, c):
                            tot += 1
                            good += v == v and (v == 0 or 1e-5 < abs(v) < (100 if t == 3 else 1e6))
                    if at in (NRM, TAN) and t != 3:
                        v = dec(d, a + i * stride + o, t, c)
                        tot += 1
                        good += abs(math.sqrt(sum(x * x for x in v[:3])) - 1) < 0.05
            used = sum(4 if x[1] == 6 else WIDTH[x[1]] * x[2] for x in e)
            score = (good / tot if tot else 1) + 0.15 * used / stride
            if best is None or score > best[0]:
                best = (score, e)
        if score_only:
            return best[0] if best else 0.0
        return best[1] if best else []


# ---- the mesh records -----------------------------------------------------------------------------------------------

class Part:
    """One mesh part as drawn: kind, rec (address of its record), seg (Edge segment number),
    pos, nrm, tan (with w), uv, col, joints (per vertex [(joint, weight), ..]), idx, streams."""
    nrm = tan = uv = col = joints = None
    streams = ()


class Model:
    def __init__(self):
        self.addr = 0
        self.recs, self.draws, self.mats, self.skel = [], [], [], None


class Skeleton:
    """ids: the name ids; parent; ibm: inverse bind matrices (3 rows of 4); n_skin joints have matrices."""


class Models:
    def __init__(self, pack, layouts):
        self.p, self.d, self.layouts = pack, pack.data, layouts
        self.ptr = {}
        for k, v in pack.ilnk:
            for a in v:
                self.ptr.setdefault(a, k)
        self._tex = None
        self.gpu = sorted(a for a, k in self.ptr.items() if k == 2)
        ends = {c[2] + c[1] for c in pack.chunks if c[0] == 0xFF01}
        self.targets = sorted(ends | {u32(self.d, a) for a, k in self.ptr.items() if k in (1, 2)})
        self.static, self.edge = set(), {}
        self._find()
        self.models = self._models()
        # the skinned parts' grid: a power of two kept in the model's header (10 = 1/64 of a unit, 13 = 1/8)
        self.step = {r: 2.0 ** (self.d[m.addr + 0x108] - 16) for m in self.models for r in m.recs if r in self.edge and 4 <= self.d[m.addr + 0x108] <= 20}

    def isp(self, a, kind=0):
        return self.ptr.get(a, -1) == kind

    def _find(self):
        d, n = self.d, len(self.d)
        segs = set()
        for a in self.gpu:
            r = a - 0x38
            if r >= 0 and a + 0x18 <= n and self.isp(r + 0x44, 2) and u16(d, r + 4) and 0 < u32(d, r + 0x48) < 65536 and u32(d, r + 0x4C) < 8:
                self.static.add(r)
            s = a - 0x1C
            if s >= 0 and self.isp(s + 0x10) and self.isp(s + 0x14) and self.isp(s + 0x3C) and u16(d, s + 8):
                segs.add(s)
        for a, k in self.ptr.items():
            if k == 0 and a >= 0x38 and u32(d, a) in segs:
                c = u32(d, a + 4)
                if 0 < c <= 4096 and all(u32(d, a) + 0x50 * i in segs for i in range(c)):
                    self.edge[a - 0x38] = (u32(d, a), c)

    def _models(self):
        """A model: draws (8-byte entries: flags, matrix number, record number), matrices (3x4), records."""
        out, d = [], self.d
        recs = self.static | self.edge.keys()
        for a, k in sorted(self.ptr.items()):
            if k or u32(d, a) & 3 or not self.isp(a - 0x10):
                continue
            l, n = u32(d, a), u32(d, a + 4)
            if not 0 < n < 16384 or not all(self.isp(l + 4 * i) and u32(d, l + 4 * i) in recs for i in range(n)):
                continue
            m = Model()
            m.addr = a - 0xB0
            m.recs = [u32(d, l + 4 * i) for i in range(n)]
            dl, dn, ml, mn = u32(d, a - 0x10), u32(d, a - 0xC), u32(d, a - 8), u32(d, a - 4)
            if dn >= 65536 or dl + 8 * dn > len(d):
                continue
            m.draws = [(u16(d, dl + 8 * i + 2), u16(d, dl + 8 * i + 4) & 0x3FFF) for i in range(dn)]
            if self.isp(a - 8) and mn < 65536:
                m.mats = [f32(d, ml + 48 * i, 12) for i in range(mn)]
            out.append(m)
        sk = self._skeletons()
        for m in out:
            if sk and any(r in self.edge for r in m.recs):
                after = [s for s in sk if s.addr > m.addr]
                m.skel = min(after, key=lambda s: s.addr) if after else sk[0]
        return out

    def _skeletons(self):
        """'ES03' blocks (Edge animation); the game's own header sits 0x30 before them."""
        out, d, i = [], self.d, -1
        while True:
            i = d.find(b"ES03", i + 1)
            if i < 0:
                return out
            h = i - 0x30
            nsk = u16(d, i + 0x10)
            if i & 3 or h < 0 or not self.isp(h + 0x24) or u16(d, h + 2) != nsk:
                continue
            s = Skeleton()
            s.addr, s.n, s.n_skin = h, u16(d, h), nsk
            s.ibm = [f32(d, u32(d, h + 0x24) + 48 * j, 12) for j in range(nsk)]
            s.ids, s.parent = [0] * s.n, [-1] * s.n
            for r in [a for a, k in self.ptr.items() if k == 0 and u32(d, a) == h]:
                if self.isp(r + 4) and u32(d, r + 8) == s.n and self.isp(r + 12):
                    t = u32(d, r + 12)
                    s.ids = [u32(d, t + 4 * j) for j in range(s.n)]
                    break
            seen, at = {0}, i + 0x28 + u32(d, i + 0x28)      # (joint, parent) pairs, 4 at a time, top down
            while len(seen) < s.n and at + 4 <= len(d):
                c, q = u16(d, at) & 0x7FFF, u16(d, at + 2) & 0x7FFF
                at += 4
                if c >= s.n or (q >= s.n and q != 0x7FFF):
                    break
                if q < s.n and c != q and c not in seen:
                    s.parent[c] = q
                    seen.add(c)
            s.linked = len(seen)
            out.append(s)

    # ---- one record ----

    def span(self, a):
        i = bisect.bisect_right(self.targets, a)
        return (self.targets[i] if i < len(self.targets) else len(self.d)) - a

    def shader(self, rec):
        d, m = self.d, u32(self.d, rec + 8)
        return u32(d, m + 0x14) if self.isp(rec + 8) and m + 0x18 <= len(d) else 0

    def material(self, rec):
        return u32(self.d, rec)

    def textures(self, rec):
        """The textures the part's material names: [(id, width, height, format, mips, data-space address) or (id,)].
        The address is the [data]OFFSET of the texture tools' file names. Not in this file: the id alone."""
        d = self.d
        if self._tex is None:
            self._tex = {}
            for a, k in self.ptr.items():
                t = a - 0x20
                if k == 1 and t >= 0 and u32(d, t + 0x10) == 0x1E02:
                    self._tex[u32(d, t + 0x4C)] = (u16(d, t + 0x38), u16(d, t + 0x3A), {3: "DXT1", 4: "DXT3", 5: "DXT5"}.get(d[t + 0x51], "format %d" % d[t + 0x51]),
                                                   d[t + 0x50], u32(d, a))
        m = u32(d, rec + 8)
        if not self.isp(rec + 8) or u32(d, m) != 0x1E06 or not self.isp(m + 0x24):
            return []
        l, n = u32(d, m + 0x24), u32(d, m + 0x28)
        ids = [u32(d, l + 28 * i) for i in range(n)] if n <= 32 and l + 28 * n <= len(d) else []
        return [(i,) + self._tex.get(i, ()) for i in ids]

    def static_streams(self, r):
        """[(address, stride, layout)] of a static record. The streams are padded to 16 bytes, so the stride is the
        shader's one that fills the room up to the next stream."""
        d = self.d
        nv, vf, sid = u32(d, r + 0x48), u32(d, r + 0x4C), self.shader(r)
        out = []
        for i in range(3):
            a = u32(d, r + 0x38 + 4 * i)
            if a == NONE:
                continue
            if i == 0 and vf & 1:
                out.append((a, 6, [(0, vf, 3, POS)]))
                continue
            room = self.span(a)
            ks = self.layouts.strides(sid, i == 0)
            fit = [s for s in ks if s * nv <= room]
            if not fit:
                continue
            st = max(fit)
            if i == 0:                                       # the one whose places fill the record's box
                box = f32(d, r + 0x10, 6)

                def off(s):
                    e = ks[s][0][0]
                    v = [dec(d, a + j * s + e[0], e[1], 3) for j in range(nv)]
                    return max(max(abs(min(q[k] for q in v) - box[k]), abs(max(q[k] for q in v) - box[3 + k])) for k in range(3))
                st = min(sorted(fit, reverse=True), key=off)
            elif room - st * nv >= 16 + (room - st * nv) % 16 and len(fit) > 1:      # a gap behind it: let the numbers decide
                st = max(sorted(fit, reverse=True), key=lambda s: self.layouts.pick(ks[s], s, d, a, nv, True))
            out.append((a, st, self.layouts.pick(ks[st], st, d, a, nv)))
        return out, nv

    def load_static(self, r):
        d, p = self.d, Part()
        p.kind, p.rec, p.seg = "static", r, 0
        p.streams, p.nv = self.static_streams(r)
        p.q = f32(d, r + 0x28, 3), f32(d, r + 0x34)[0]
        quant = u32(d, r + 0x4C) & 1
        for a, st, lay in p.streams:
            for o, t, c, at in lay:
                v = [dec(d, a + i * st + o, t, c) for i in range(p.nv)]
                if at == POS:
                    (x, y, z), s = p.q
                    p.pos = [(q[0] * s + x, q[1] * s + y, q[2] * s + z) for q in v] if quant else [q[:3] for q in v]
                elif at == NRM or (at in (9, 10) and t == 6 and p.nrm is None):
                    p.nrm = [q[:3] for q in v]
                elif at == UV:
                    p.uv = [q[:2] for q in v]
                elif at == COL and t == 4:
                    p.col = v
        p.idx = list(struct.unpack_from(">%dH" % (3 * u16(d, r + 4)), d, u32(d, r + 0x44)))
        return p

    def edge_seg(self, s):
        """The addresses and sizes of one Edge segment."""
        d = self.d
        z = struct.unpack_from(">12H", d, s + 0x24)
        return {"at": s, "nv": u16(d, s + 8), "ni": u16(d, s + 10), "idx": (u32(d, s + 0x10), z[0]), "pos": (u32(d, s + 0x14), z[1]),
                "tan": (u32(d, s + 0x18), z[2]), "gpu": (u32(d, s + 0x1C), u32(d, s + 0x2C)), "skin": (u32(d, s + 0x20), z[6]),
                "mats": ((z[7], z[9]), (z[8], z[10])), "ofs": u32(d, s + 0x3C), "iflav": d[s + 6] >> 4, "sflav": d[s + 6] & 15}

    def load_edge(self, r, i, weights=True):
        d, p = self.d, Part()
        p.kind, p.rec, p.seg = "edge", r, i
        s = p.e = self.edge_seg(self.edge[r][0] + 0x50 * i)
        nv = p.nv = s["nv"]
        x0 = struct.unpack_from(">3i", d, s["ofs"])
        a, p.step = s["pos"][0], self.step.get(r, 1 / 64.0)
        p.pos, p.nrm = [], []
        for j in range(nv):
            q = struct.unpack_from(">3H", d, a + 9 * j)
            p.pos.append(tuple((q[k] + x0[k]) * p.step for k in range(3)))
            p.nrm.append(dir24_dec(d[a + 9 * j + 6:a + 9 * j + 9]))
        if s["tan"][1] >= 3 * nv and s["tan"][0]:
            p.tan = [dir24_dec(d[s["tan"][0] + 3 * j:s["tan"][0] + 3 * j + 3]) for j in range(nv)]
        if s["gpu"][1] >= nv:
            g, st = s["gpu"][0], s["gpu"][1] // nv
            lay = self.layouts.pick(self.layouts.strides(self.shader(r), False).get(st) or self.layouts.any.get(st, []), st, d, g, nv)
            p.streams = [(g, st, lay)]
            for o, t, c, at in lay:
                if at == UV:
                    p.uv = [dec(d, g + j * st + o, t, c)[:2] for j in range(nv)]
                elif at == COL and t == 4:
                    p.col = [dec(d, g + j * st + o, t, c) for j in range(nv)]
        b = bytes(d[s["idx"][0]:s["idx"][0] + s["idx"][1]])
        p.idx = index_dec(b, s["ni"]) if s["iflav"] in (2, 3) else list(struct.unpack_from(">%dH" % s["ni"], b))
        if weights and s["skin"][1]:
            (o0, n0), (o1, n1) = s["mats"]
            pal = [o0 // 48 + k for k in range(n0 // 48)] + [o1 // 48 + k for k in range(n1 // 48)]
            w, a = s["skin"][1] // nv, s["skin"][0]
            p.joints = []
            if w >= 8:
                for j in range(nv):
                    q = d[a + 8 * j:a + 8 * j + 8]
                    p.joints.append([(pal[q[2 * k + 1]], q[2 * k] / 255.0) for k in range(4) if q[2 * k]])
            else:
                p.joints = [[(pal[d[a + j]], 1.0)] for j in range(nv)]
        return p

    def load(self, r, weights=True):
        if r in self.edge:
            return [self.load_edge(r, i, weights) for i in range(self.edge[r][1])]
        return [self.load_static(r)]
