# the numbers of coleray.json from the game's glb, as tools/gun_pack.py reads it:  python measure.py game/coleray.glb coleray.json
import json, struct, sys, numpy as np
d = open(sys.argv[1], "rb").read(); n = struct.unpack_from("<I", d, 12)[0]; j, b = json.loads(d[20:20 + n]), d[28 + n:]
def acc(i):
    a = j["accessors"][i]; v = j["bufferViews"][a["bufferView"]]; t = {5123: "<u2", 5125: "<u4", 5126: "<f4"}[a["componentType"]]; c = {"SCALAR": 1, "VEC2": 2, "VEC3": 3}[a["type"]]
    return np.frombuffer(b, t, a["count"] * c, v.get("byteOffset", 0) + a.get("byteOffset", 0)).reshape(-1, c)
assert len(j["meshes"]) == 1 and len(j["meshes"][0]["primitives"]) == 1 and len(j["materials"]) == 1
p = j["meshes"][0]["primitives"][0]; q = acc(p["attributes"]["POSITION"]).astype(float) * 100; P = np.stack([q[:, 0], -q[:, 2], q[:, 1]], 1); T = acc(p["indices"]).reshape(-1, 3).astype(int); lo, hi = P.min(0), P.max(0)
print("nodes", [{k: x[k] for k in x if k != "name"} for x in j["nodes"]], "doubleSided", j["materials"][0].get("doubleSided", False)); print("vertices", len(P), "triangles", len(T), "box", lo.round(3), hi.round(3))
up = {}; key = np.unique((P * 2000).round().astype(int), axis=0, return_inverse=True)[1].ravel(); top = list(range(key.max() + 1))
def f(a):
    while top[a] != a: top[a] = top[top[a]]; a = top[a]
    return a
for t in key[T]: a = f(t[0]); top[f(t[1])] = a; top[f(t[2])] = a
piece = np.unique([f(k) for k in key], return_inverse=True)[1].ravel(); m = piece.max() + 1; L = np.array([P[piece == i].min(0) for i in range(m)]); H = np.array([P[piece == i].max(0) for i in range(m)])
length = round(float(hi[0] - lo[0]), 3); grip = [round(float(-lo[0]), 3), round(float(-(lo[1] + hi[1]) / 2), 3), round(float(-hi[2]), 3)]
w = json.load(open(sys.argv[2])) if len(sys.argv) > 2 else None
if w:
    w["length_cm"] = w["measured_at_cm"] = length; w["grip_cm"] = grip
    for k, v in w["parts"].items():
        for a, c in v.get("boxes", []):
            a, c = np.array(a), np.array(c); its = ((L >= a - .005) & (H <= c + .005)).all(1); inside = its[piece]; cen = P[T].mean(1); other = ((P[T] > a).all(2) & (P[T] < c).all(2)).any(1) & ~inside[T[:, 0]]
            print(k, "pieces", int(its.sum()), "triangles", int(inside[T[:, 0]].sum()), "others with a corner in its box", int(other.sum()), "holds", P[inside].min(0).round(2) if its.any() else None, P[inside].max(0).round(2) if its.any() else None)
    x = P[P[:, 0] > hi[0] - 1]; print("muzzle", hi[0].round(3), ((x[:, 2].min() + x[:, 2].max()) / 2).round(3))
    s = json.dumps(w, indent=1); import re; s = re.sub(r"\[\s+([-\d.,\s]+?)\s+\]", lambda k: "[" + re.sub(r"\s+", " ", k.group(1)) + "]", s); open(sys.argv[2], "w", newline="\n").write(s + "\n")
hand = P[T].mean(1); bad = ((P > [-6, -5, -9]) & (P < [9.5, 5, 4.6])).all(1); print("vertices in the hand's space", int(bad.sum()), "pieces there:", [(L[i].round(2).tolist(), H[i].round(2).tolist()) for i in sorted(set(piece[bad]))])
