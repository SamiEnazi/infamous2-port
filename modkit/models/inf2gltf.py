"""Model files a 3D program opens: write and read .glb / .gltf and .obj, and draw a check picture. Standard library only.

The game's space is Z up, in centimetres; files are Y up, in metres (glTF's rule): (x, y, z) -> (x, z, -y) / 100.
Every vertex carries two numbers, _INF2_PART and _INF2_VTX (which part and which vertex of the game's file it is).
Blender keeps them as mesh attributes, so the way back does not depend on names or on the order of the vertices.
"""
import json
import math
import os
import struct
import zlib

S = 0.01


def to_file(v):
    return (v[0] * S, v[2] * S, -v[1] * S)


def from_file(v):
    return (v[0] / S, -v[2] / S, v[1] / S)


def turn(v):
    return (v[0], v[2], -v[1])


def norm(v):
    l = math.sqrt(sum(x * x for x in v[:3]))
    return tuple(x / l for x in v[:3]) if l > 1e-9 else (0.0, 0.0, 1.0)


# ---- 4x4 matrices as 3 rows of 4 (row . column vector) -----------------------------------------------------------------

def mul(a, b):
    r = []
    for i in range(3):
        for j in range(4):
            r.append(sum(a[4 * i + k] * b[4 * k + j] for k in range(3)) + (a[4 * i + 3] if j == 3 else 0.0))
    return tuple(r)


def inv(m):
    a, b, c, tx, d, e, f, ty, g, h, i, tz = m
    A, B, C = e * i - f * h, c * h - b * i, b * f - c * e
    det = a * A + d * B + g * C
    if abs(det) < 1e-12:
        return (1.0, 0, 0, 0, 0, 1.0, 0, 0, 0, 0, 1.0, 0)
    D, E, F = f * g - d * i, a * i - c * g, c * d - a * f
    G, H, I = d * h - e * g, b * g - a * h, a * e - b * d
    r = [x / det for x in (A, B, C, D, E, F, G, H, I)]
    t = [-(r[3 * k] * tx + r[3 * k + 1] * ty + r[3 * k + 2] * tz) for k in range(3)]
    return (r[0], r[1], r[2], t[0], r[3], r[4], r[5], t[1], r[6], r[7], r[8], t[2])


def apply(m, v):
    return tuple(m[4 * i] * v[0] + m[4 * i + 1] * v[1] + m[4 * i + 2] * v[2] + m[4 * i + 3] for i in range(3))


ONE = (1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0)
CONV = (1.0, 0, 0, 0, 0, 0, 1.0, 0, 0, -1.0, 0, 0)          # the turn alone
CONV_INV = (1.0, 0, 0, 0, 0, 0, -1.0, 0, 0, 1.0, 0, 0)


def conv(m):
    """A transform of the game's space as one of the file's."""
    r = list(mul(mul(CONV, m), CONV_INV))
    for k in (3, 7, 11):
        r[k] *= S
    return tuple(r)


def cols(m):
    """glTF stores columns."""
    return [m[0], m[4], m[8], 0.0, m[1], m[5], m[9], 0.0, m[2], m[6], m[10], 0.0, m[3], m[7], m[11], 1.0]


def quat(m):
    """A rotation's quaternion, its scale and place: (t, r, s)."""
    c = [norm((m[j], m[4 + j], m[8 + j])) for j in range(3)]
    s = [math.sqrt(m[j] ** 2 + m[4 + j] ** 2 + m[8 + j] ** 2) for j in range(3)]
    (a, d, g), (b, e, h), (cc, f, i) = c
    t = a + e + i
    if t > 0:
        k = math.sqrt(t + 1) * 2
        q = ((h - f) / k, (cc - g) / k, (d - b) / k, k / 4)
    elif a > e and a > i:
        k = math.sqrt(1 + a - e - i) * 2
        q = (k / 4, (b + d) / k, (cc + g) / k, (h - f) / k)
    elif e > i:
        k = math.sqrt(1 + e - a - i) * 2
        q = ((b + d) / k, k / 4, (f + h) / k, (cc - g) / k)
    else:
        k = math.sqrt(1 + i - a - e) * 2
        q = ((cc + g) / k, (f + h) / k, k / 4, (d - b) / k)
    l = math.sqrt(sum(x * x for x in q))
    return [m[3], m[7], m[11]], [x / l for x in q], s


def upright(m):
    """The same place and direction without scale or shear."""
    x = norm((m[0], m[4], m[8]))
    y = (m[1], m[5], m[9])
    k = sum(a * b for a, b in zip(x, y))
    y = norm([b - k * a for a, b in zip(x, y)])
    z = (x[1] * y[2] - x[2] * y[1], x[2] * y[0] - x[0] * y[2], x[0] * y[1] - x[1] * y[0])
    return (x[0], y[0], z[0], m[3], x[1], y[1], z[1], m[7], x[2], y[2], z[2], m[11])


# ---- glTF out --------------------------------------------------------------------------------------------------------

class Glb:
    def __init__(self):
        self.bin = bytearray()
        self.j = {"asset": {"version": "2.0", "generator": "inf2 modkit"}, "scene": 0, "scenes": [{"nodes": []}], "nodes": [],
                  "meshes": [], "materials": [], "accessors": [], "bufferViews": []}

    def acc(self, rows, fmt, typ, target=34962, mm=False, normalized=False):
        n = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}[typ]
        self.bin += b"\0" * (-len(self.bin) % 4)
        o = len(self.bin)
        flat = rows if n == 1 else [x for r in rows for x in r]
        self.bin += struct.pack("<%d%s" % (len(flat), fmt), *flat)
        v = {"buffer": 0, "byteOffset": o, "byteLength": len(self.bin) - o}
        if target:
            v["target"] = target
        self.j["bufferViews"].append(v)
        a = {"bufferView": len(self.j["bufferViews"]) - 1, "componentType": {"f": 5126, "H": 5123, "I": 5125, "B": 5121}[fmt], "count": len(rows), "type": typ}
        if mm:
            f32 = [struct.unpack("<f", struct.pack("<f", x))[0] for x in flat]
            a["min"] = [min(f32[i::n]) for i in range(n)]
            a["max"] = [max(f32[i::n]) for i in range(n)]
        if normalized:
            a["normalized"] = True
        self.j["accessors"].append(a)
        return len(self.j["accessors"]) - 1

    def node(self, **k):
        self.j["nodes"].append(k)
        return len(self.j["nodes"]) - 1

    def save(self, path):
        self.bin += b"\0" * (-len(self.bin) % 4)
        self.j["buffers"] = [{"byteLength": len(self.bin)}]
        js = json.dumps(self.j, separators=(",", ":")).encode()
        js += b" " * (-len(js) % 4)
        with open(path, "wb") as f:
            f.write(struct.pack("<4sII", b"glTF", 2, 12 + 8 + len(js) + 8 + len(self.bin)))
            f.write(struct.pack("<I4s", len(js), b"JSON") + js)
            f.write(struct.pack("<I4s", len(self.bin), b"BIN\0") + bytes(self.bin))


def write_glb(path, groups, skel=None, title="model", extras=None, mat_extras=None):
    """groups: [(name, material id, matrix or None, [(part number, Part), ..])]: one object each."""
    g = Glb()
    top = []
    mats = {}
    skin = None
    if skel:
        # the skinned joints' places are the inverses of the file's matrices; those also hold scales and shears
        # (body shapes), which nodes can't carry from parent to child, so joints keep place and direction only
        world = [upright(conv(inv(m))) for m in skel.ibm]
        base = len(g.j["nodes"])
        kids = [[] for _ in world]
        for i in range(len(world)):
            p = skel.parent[i]
            while p >= len(world):
                p = skel.parent[p]
            m = world[i]
            if p >= 0:
                kids[p].append(base + i)
                m = mul(inv(world[p]), m)
            else:
                top.append(base + i)
            t, r, s = quat(m)
            n = {"name": "joint_%03d_%X" % (i, skel.ids[i]), "translation": t, "rotation": r}
            if any(abs(x - 1) > 1e-4 for x in s):
                n["scale"] = s
            g.node(**n)
        for i, k in enumerate(kids):
            if k:
                g.j["nodes"][base + i]["children"] = k
        g.j["skins"] = [{"joints": [base + i for i in range(len(world))], "inverseBindMatrices": g.acc([cols(inv(m)) for m in world], "f", "MAT4", None)}]
        skin = 0
    made = {}
    for name, mat, mtx, parts in groups:
        key = tuple(n for n, _ in parts)
        if mat not in mats:
            h = mat * 2654435761 & 0xFFFFFF
            mats[mat] = len(mats)
            g.j["materials"].append({"name": "material_%X" % mat, "doubleSided": True, "pbrMetallicRoughness": {
                "baseColorFactor": [0.35 + (h >> k & 255) / 510.0 for k in (16, 8, 0)] + [1.0], "metallicFactor": 0.0, "roughnessFactor": 0.8}})
            if mat_extras and mat_extras.get(mat):
                g.j["materials"][-1]["extras"] = mat_extras[mat]
        if key not in made:
            prims = []
            for num, p in parts:
                at = {"POSITION": g.acc([to_file(v) for v in p.pos], "f", "VEC3", mm=True)}
                if p.nrm:
                    at["NORMAL"] = g.acc([norm(turn(v)) for v in p.nrm], "f", "VEC3")
                if p.uv:
                    at["TEXCOORD_0"] = g.acc([(u if u == u else 0.0, v if v == v else 0.0) for u, v in p.uv], "f", "VEC2")
                if p.joints and skel:
                    js, ws = [], []
                    for q in p.joints:
                        q = [(a, w) for a, w in q if a < len(skel.ibm)][:4] or [(0, 1.0)]
                        tot = sum(w for _, w in q)
                        q = [(a, w / tot) for a, w in q] + [(0, 0.0)] * (4 - len(q))
                        js.append([a for a, _ in q])
                        ws.append([w for _, w in q])
                    at["JOINTS_0"] = g.acc(js, "H", "VEC4")
                    at["WEIGHTS_0"] = g.acc(ws, "f", "VEC4")
                at["_INF2_PART"] = g.acc([float(num)] * p.nv, "f", "SCALAR")
                at["_INF2_VTX"] = g.acc([float(i) for i in range(p.nv)], "f", "SCALAR")
                prims.append({"attributes": at, "indices": g.acc(p.idx, "H", "SCALAR", 34963), "material": mats[mat]})
            g.j["meshes"].append({"name": name, "primitives": prims})
            made[key] = len(g.j["meshes"]) - 1
        n = {"name": name, "mesh": made[key]}
        if skin is not None and any(p.joints for _, p in parts):
            n["skin"] = skin
        elif mtx:
            m = conv(mtx)
            if any(abs(a - b) > 1e-6 for a, b in zip(m, (1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0))):
                n["matrix"] = cols(m)
        top.append(g.node(**n))
    g.j["scenes"][0] = {"name": title, "nodes": top, "extras": extras or {}}
    g.save(path)


def write_obj(path, groups):
    done, base = set(), 1
    with open(path, "w", newline="\n") as f:
        f.write("# inFAMOUS 2 modkit. Keep the number and the order of the vertices; only move them.\n")
        for name, mat, mtx, parts in groups:
            for num, p in parts:
                if num in done:
                    continue
                done.add(num)
                f.write("o part_%d\n" % num)
                f.writelines("v %.7g %.7g %.7g\n" % to_file(v) for v in p.pos)
                if p.uv:
                    f.writelines("vt %.6g %.6g\n" % (u if u == u else 0, 1 - v if v == v else 0) for u, v in p.uv)
                f.write("usemtl material_%X\n" % mat)
                k = "f %d/%d %d/%d %d/%d\n" if p.uv else "f %d %d %d\n"
                for i in range(0, len(p.idx), 3):
                    t = [base + x for x in p.idx[i:i + 3]]
                    f.write(k % (tuple(x for y in t for x in (y, y)) if p.uv else tuple(t)))
                base += p.nv
                if not p.uv:
                    continue
    return done


# ---- reading an edited file back ---------------------------------------------------------------------------------------

def _glb(path):
    b = open(path, "rb").read()
    if b[:4] == b"glTF":
        n = struct.unpack_from("<I", b, 12)[0]
        j = json.loads(b[20:20 + n])
        return j, [b[28 + n:]]
    j = json.loads(b)
    bufs = []
    for x in j.get("buffers", []):
        u = x["uri"]
        if u.startswith("data:"):
            import base64
            bufs.append(base64.b64decode(u.split(",", 1)[1]))
        else:
            if os.path.isabs(u) or ".." in u.replace("\\", "/").split("/"):
                raise SystemExit("the glTF file names a buffer outside its own folder: " + u)
            from urllib.parse import unquote
            bufs.append(open(os.path.join(os.path.dirname(path), unquote(u)), "rb").read())
    return j, bufs


def _read(j, bufs, i):
    a = j["accessors"][i]
    n = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}[a["type"]]
    f, w = {5120: ("b", 1), 5121: ("B", 1), 5122: ("h", 2), 5123: ("H", 2), 5125: ("I", 4), 5126: ("f", 4)}[a["componentType"]]
    if "bufferView" not in a or "sparse" in a:
        raise SystemExit("the glTF file uses sparse accessors; export it without compression or shape keys")
    v = j["bufferViews"][a["bufferView"]]
    o, st = v.get("byteOffset", 0) + a.get("byteOffset", 0), v.get("byteStride", n * w)
    b = bufs[v["buffer"]]
    r = [struct.unpack_from("<%d%s" % (n, f), b, o + st * k) for k in range(a["count"])]
    return [x[0] for x in r] if n == 1 else r


def _local(n):
    if "matrix" in n:
        m = n["matrix"]
        return (m[0], m[4], m[8], m[12], m[1], m[5], m[9], m[13], m[2], m[6], m[10], m[14])
    x, y, z, w = n.get("rotation", (0, 0, 0, 1))
    s, t = n.get("scale", (1, 1, 1)), n.get("translation", (0, 0, 0))
    r = (1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w), 2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w),
         2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y))
    return (r[0] * s[0], r[1] * s[1], r[2] * s[2], t[0], r[3] * s[0], r[4] * s[1], r[5] * s[2], t[1], r[6] * s[0], r[7] * s[1], r[8] * s[2], t[2])


def read_positions(path, orig, places):
    """{part number: {vertex number: position in the game's space}} and a list of notes.
    orig: {part: the game's positions}; places: {part: [the matrices it was exported with; None = in place]}."""
    out, notes = {}, []
    sizes = {p: len(v) for p, v in orig.items()}
    far = lambda a, b: max(abs(x - y) for x, y in zip(a, b))

    def put(part, vtx, v):
        d = out.setdefault(part, {})
        q = d.get(vtx)
        if q and far(q, v) > 0.002:
            notes.append("part %d has vertices with two different places in the file (a copy or a seam moved alone); the one farther from the game's is used" % part)
            if far(q, orig[part][vtx]) > far(v, orig[part][vtx]):
                return
        d[vtx] = v

    if path.lower().endswith(".obj"):
        part, n = None, 0
        for line in open(path, encoding="utf-8", errors="replace"):
            t = line.split()
            if not t:
                continue
            if t[0] == "o":
                k = t[1].split(".")[0].split("_")
                part, n = (int(k[1]) if k[0] == "part" and len(k) > 1 and k[1].isdigit() else None), 0
            elif t[0] == "v" and part is not None:
                put(part, n, from_file(tuple(float(x) for x in t[1:4])))
                n += 1
        for p, d in out.items():
            if len(d) != sizes.get(p):
                raise SystemExit("part_%d has %d vertices in the file, the game's has %s: only moving vertices is supported" % (p, len(d), sizes.get(p)))
        return out, notes
    j, bufs = _glb(path)
    world = {}

    def walk(i, m):
        world[i] = mul(m, _local(j["nodes"][i]))
        for c in j["nodes"][i].get("children", ()):
            walk(c, world[i])
    kids = {c for n in j["nodes"] for c in n.get("children", ())}
    for i in range(len(j["nodes"])):
        if i not in kids:
            walk(i, ONE)
    lost = 0
    for i, n in enumerate(j["nodes"]):
        if "mesh" not in n:
            continue
        undo = {}
        for pr in j["meshes"][n["mesh"]]["primitives"]:
            at = pr["attributes"]
            if "_INF2_PART" not in at or "_INF2_VTX" not in at:
                raise SystemExit("mesh '%s' has no _INF2_PART / _INF2_VTX attributes: in Blender's glTF export tick Data > Mesh > Attributes"
                                 % j["meshes"][n["mesh"]].get("name", "?"))
            pos, pa, vt = (_read(j, bufs, at[k]) for k in ("POSITION", "_INF2_PART", "_INF2_VTX"))
            for v, a, b in zip(pos, pa, vt):
                p, q = int(round(a)), int(round(b))
                if abs(a - p) > 0.01 or abs(b - q) > 0.01 or not 0 <= q < sizes.get(p, 0):
                    lost += 1
                    continue
                if "skin" not in n:      # an object moved as a whole: what is left after the (nearest) place it was exported at
                    if p not in undo:
                        was = min((conv(m) if m else ONE for m in places.get(p) or [None]), key=lambda m: far(m, world[i]))
                        undo[p] = None if far(was, world[i]) < 2e-5 else mul(inv(was), world[i])
                    if undo[p]:
                        v = apply(undo[p], v)
                put(p, q, from_file(v))
    if lost:
        notes.append("%d vertices are not the game's (added in the 3D program): left out; only moving vertices is supported" % lost)
    return out, notes


def read_mesh(path):
    """A model of the player's own, for `replace`: places, normals, texture coordinates and triangles in the game's space
    (Z up, the file's metres as centimetres), all its objects joined, and the colour picture's bytes of each material.
    Returns (places, normals, uvs, indices, [(material name, picture bytes or None, triangles)])."""
    j, bufs = _glb(path)
    pos, nrm, uv, idx, mats = [], [], [], [], {}

    def picture(mi):
        if mi is None:
            return "none", None
        m = j["materials"][mi]
        t = m.get("pbrMetallicRoughness", {}).get("baseColorTexture") or m.get("emissiveTexture")
        im = j["images"][j["textures"][t["index"]]["source"]] if t else {}
        b = None
        if "bufferView" in im:
            v = j["bufferViews"][im["bufferView"]]
            b = bufs[v["buffer"]][v.get("byteOffset", 0):v.get("byteOffset", 0) + v["byteLength"]]
        elif im.get("uri", "").startswith("data:"):
            import base64
            b = base64.b64decode(im["uri"].split(",", 1)[1])
        return m.get("name", "material %d" % mi), b

    def walk(i, m):
        n = j["nodes"][i]
        m = mul(m, _local(n))
        if "mesh" in n:
            # a normal turns with the inverse transposed; a mirrored object's triangles turn round
            k = inv(m)
            det = m[0] * (m[5] * m[10] - m[6] * m[9]) - m[1] * (m[4] * m[10] - m[6] * m[8]) + m[2] * (m[4] * m[9] - m[5] * m[8])
            for pr in j["meshes"][n["mesh"]]["primitives"]:
                if pr.get("mode", 4) != 4:
                    raise SystemExit("only triangle meshes: export with triangles")
                if "extensions" in pr:
                    raise SystemExit("the file is compressed (Draco): export it without compression")
                at, base = pr["attributes"], len(pos)
                v = _read(j, bufs, at["POSITION"])
                t = _read(j, bufs, pr["indices"]) if "indices" in pr else list(range(len(v)))
                pos.extend(from_file(apply(m, x)) for x in v)
                if "NORMAL" in at:
                    for x in _read(j, bufs, at["NORMAL"]):
                        y = norm(tuple(sum(k[4 * r + c] * x[r] for r in range(3)) for c in range(3)))
                        nrm.append((y[0], -y[2], y[1]))
                else:
                    acc = [[0.0] * 3 for _ in v]
                    for q in range(0, len(t), 3):
                        a, b, c = (pos[base + z] for z in t[q:q + 3])
                        e, f = [b[z] - a[z] for z in range(3)], [c[z] - a[z] for z in range(3)]
                        x = (e[1] * f[2] - e[2] * f[1], e[2] * f[0] - e[0] * f[2], e[0] * f[1] - e[1] * f[0])
                        for z in t[q:q + 3]:
                            for r in range(3):
                                acc[z][r] += x[r] if det >= 0 else -x[r]
                    nrm.extend(norm(x) for x in acc)
                u = _read(j, bufs, at["TEXCOORD_0"]) if "TEXCOORD_0" in at else [(0.0, 0.0)] * len(v)
                w = j["accessors"][at["TEXCOORD_0"]]["componentType"] if "TEXCOORD_0" in at else 5126
                d = {5121: 255.0, 5123: 65535.0}.get(w, 1.0)
                uv.extend((x[0] / d, x[1] / d) for x in u)
                for q in range(0, len(t) - 2, 3):
                    a, b, c = t[q:q + 3]
                    if a != b and b != c and a != c:
                        idx.extend((base + a, base + b, base + c) if det >= 0 else (base + a, base + c, base + b))
                mi = pr.get("material")
                name, b = picture(mi)
                old = mats.get(mi, (name, b, 0))
                mats[mi] = (name, b, old[2] + len(t) // 3)
        for c in n.get("children", ()):
            walk(c, m)
    sc = j.get("scenes")
    kids = {c for n in j["nodes"] for c in n.get("children", ())}
    for i in sc[j.get("scene", 0)]["nodes"] if sc else [i for i in range(len(j["nodes"])) if i not in kids]:
        walk(i, ONE)
    if not idx:
        raise SystemExit("the file has no triangles")
    return pos, nrm, uv, idx, list(mats.values())


# ---- a check picture: a small z-buffer renderer ----------------------------------------------------------------------------

def png(path, w, h, rgb):
    raw = b"".join(b"\0" + bytes(rgb[3 * w * y:3 * w * (y + 1)]) for y in range(h))
    c = lambda t, b: struct.pack(">I", len(b)) + t + b + struct.pack(">I", zlib.crc32(t + b))
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + c(b"IHDR", struct.pack(">2I5B", w, h, 8, 2, 0, 0, 0)) + c(b"IDAT", zlib.compress(raw, 6)) + c(b"IEND", b""))


def draw(path, groups, size=900, views=(20, 110), bones=None):
    """Views side by side: degrees around the up axis. Lit with the file's own normals, coloured by material."""
    tri = []
    for name, mat, mtx, parts in groups:
        h = mat * 2654435761 & 0xFFFFFF
        c = [0.45 + (h >> k & 255) / 460.0 for k in (16, 8, 0)]
        for _, p in parts:
            pos = [apply(mtx, v) for v in p.pos] if mtx and not p.joints else p.pos
            nr = p.nrm
            if nr and mtx and not p.joints:
                nr = [norm(tuple(mtx[4 * i] * v[0] + mtx[4 * i + 1] * v[1] + mtx[4 * i + 2] * v[2] for i in range(3))) for v in nr]
            tri.append((pos, nr, p.idx, c))
    vs = [v for t in tri for v in t[0]]
    lo, hi = [min(v[i] for v in vs) for i in range(3)], [max(v[i] for v in vs) for i in range(3)]
    mid = [(a + b) / 2 for a, b in zip(lo, hi)]
    rad = max(math.hypot(hi[0] - lo[0], hi[1] - lo[1]), hi[2] - lo[2]) / 2 * 1.04 or 1
    W = size * len(views)
    img = bytearray(b"\x20\x24\x2a" * (W * size))
    tilt = math.radians(12)
    ct, st = math.cos(tilt), math.sin(tilt)
    for k, ang in enumerate(views):
        a = math.radians(ang)
        ca, sa = math.cos(a), math.sin(a)
        z = [-1e30] * (size * size)
        sc = size / 2 / rad

        def cam(v, d=True):
            x, y, w = (v[0] - mid[0], v[1] - mid[1], v[2] - mid[2]) if d else v[:3]
            fx, r = x * ca + y * sa, -x * sa + y * ca          # towards the eye, to the right
            return r, w * ct - fx * st, fx * ct + w * st
        for pos, nr, idx, c in tri:
            q = []
            for v in pos:
                r, u, f = cam(v)
                q.append((size / 2 + r * sc, size / 2 - u * sc, f))
            li = None
            if nr:
                li = []
                for v in nr:
                    r, u, f = cam(v, False)
                    li.append(0.25 + 0.75 * max(0.0, 0.35 * -r + 0.5 * u + 0.79 * f))
            for i in range(0, len(idx), 3):
                i0, i1, i2 = idx[i:i + 3]
                (x0, y0, z0), (x1, y1, z1), (x2, y2, z2) = q[i0], q[i1], q[i2]
                ar = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0)
                if abs(ar) < 1e-9:
                    continue
                l0, l1, l2 = (li[i0], li[i1], li[i2]) if li else (0.8, 0.8, 0.8)
                for y in range(max(0, int(min(y0, y1, y2))), min(size - 1, int(max(y0, y1, y2))) + 1):
                    py = y + 0.5
                    for x in range(max(0, int(min(x0, x1, x2))), min(size - 1, int(max(x0, x1, x2))) + 1):
                        px = x + 0.5
                        b1 = ((px - x0) * (y2 - y0) - (x2 - x0) * (py - y0)) / ar
                        b2 = ((x1 - x0) * (py - y0) - (px - x0) * (y1 - y0)) / ar
                        b0 = 1 - b1 - b2
                        if b0 < 0 or b1 < 0 or b2 < 0:
                            continue
                        d = b0 * z0 + b1 * z1 + b2 * z2
                        o = y * size + x
                        if d <= z[o]:
                            continue
                        z[o] = d
                        l = 255 * (b0 * l0 + b1 * l1 + b2 * l2)
                        o = 3 * (y * W + k * size + x)
                        img[o:o + 3] = bytes(min(255, int(l * e)) for e in c)
        for p0, p1 in bones or ():
            (x0, y0, _), (x1, y1, _) = ((size / 2 + r * sc, size / 2 - u * sc, 0) for r, u, _ in (cam(p0), cam(p1)))
            n = int(max(abs(x1 - x0), abs(y1 - y0))) + 1
            for i in range(n + 1):
                x, y = int(x0 + (x1 - x0) * i / n), int(y0 + (y1 - y0) * i / n)
                if 0 <= x < size and 0 <= y < size:
                    o = 3 * (y * W + k * size + x)
                    img[o:o + 3] = b"\xff\xd0\x30"
    png(path, W, size, img)
