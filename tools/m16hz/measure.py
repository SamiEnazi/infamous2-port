# measures the game's gun and writes its file:  python measure.py      (game/m16hz.glb -> m16hz.json, and checks what moves)
import json, os, struct, numpy as np
H = os.path.dirname(os.path.abspath(__file__)); d = open(os.path.join(H, "game", "m16hz.glb"), "rb").read(); n = struct.unpack_from("<I", d, 12)[0]; j, b = json.loads(d[20:20 + n]), d[28 + n:]
def acc(i):
    a = j["accessors"][i]; v = j["bufferViews"][a["bufferView"]]; t = {5123: "<u2", 5125: "<u4", 5126: "<f4"}[a["componentType"]]; c = {"SCALAR": 1, "VEC2": 2, "VEC3": 3}[a["type"]]
    assert "byteStride" not in v or v["byteStride"] == np.dtype(t).itemsize * c; return np.frombuffer(b, t, a["count"] * c, v.get("byteOffset", 0) + a.get("byteOffset", 0)).reshape(-1, c)
assert len(j["meshes"]) == 1 and len(j["meshes"][0]["primitives"]) == 1 and len(j["materials"]) == 1
q = j["meshes"][0]["primitives"][0]; p = acc(q["attributes"]["POSITION"]).astype(float) @ np.array([[1, 0, 0], [0, 0, -1], [0, 1, 0]], float).T * 100; T = acc(q["indices"]).reshape(-1, 3).astype(int)
assert not any(k in j["nodes"][0] for k in ("matrix", "rotation", "translation", "scale")), "the gun's place is not plain"
lo, hi = p.min(0), p.max(0); L = float(hi[0] - lo[0]); r = lambda v, k=3: [round(float(x), k) for x in v]
print("points %d, triangles %d, box %s .. %s, length %.3f" % (len(p), len(T), r(lo), r(hi), L))
# loose pieces, as gun_pack.py finds them
k = np.unique((p * 2000).round().astype(np.int64), axis=0, return_inverse=True)[1].ravel(); up = np.arange(k.max() + 1)
def top(a):
    while up[a] != a: up[a] = up[up[a]]; a = up[a]
    return a
for t in k[T]: a = top(t[0]); up[top(t[1])] = a; up[top(t[2])] = a
piece = np.unique([top(i) for i in k], return_inverse=True)[1].ravel(); P = [(p[piece == i].min(0), p[piece == i].max(0), int((piece == i).sum())) for i in range(piece.max() + 1)]
def within(box): return [i for i, (a, c, m) in enumerate(P) if (a >= np.array(box[0])).all() and (c <= np.array(box[1])).all()]
# the reeds' line: the rear meter's face
A0, B0 = np.array([-7.0, 0, 11.45]), np.array([-5.45, 0, 14.05]); U = (B0 - A0) / np.linalg.norm(B0 - A0); N = np.cross([0, -1, 0], U); C = (A0 + B0) / 2 + [-.02, 0, .01] + N * .16 - U * .28
parts = {
 "A": {"boxes": [[[-10.1, -0.8, 9.25], [-3.3, 0.8, 10.85]]], "pin": [-6.7, 0, 10.05], "axis": "x", "kind": "slide", "far_cm": -3.0, "note": "the solenoid's plunger with the red mushroom button: jumps 3 cm back (to -x) with each shot, returns at once"},
 "B": {"boxes": [[r(C - [.42, 1.12, .62], 2), r(C + [.42, 1.12, .56], 2)]], "pin": r(C - N * 6.0, 2), "axis": "y", "kind": "turn", "far_deg": 2.5, "note": "the five glowing reeds of the rear meter: tremble +-2.5 degrees with each shot (0.26 cm up and down in their window), all the time while the trigger is held; the pin lies 6 cm inside so that they stay in front of the dial"},
 "trigger": {"boxes": [[[5.35, -0.31, 1.4], [6.9, 0.31, 4.8]]], "pin": [6.2, 0, 4.5], "axis": "y", "kind": "turn"},
 "ring": {"pin": [7.2, 0, 2.3]}}
want = {"A": 1, "B": 5, "trigger": 1}
for n_, w in want.items():
    g = [i for bx in parts[n_]["boxes"] for i in within(bx)]; print(n_, "pieces", len(g), [(r(P[i][0], 2), r(P[i][1], 2), P[i][2]) for i in g]); assert len(g) == w, n_
mid = lambda f: p[f(p)]
butt = p[(p[:, 0] < -24) & (abs(p[:, 2] - 7.5) < 1.2) & (abs(p[:, 1]) < 1.0)][:, 0].min()
jar = lambda x: [round(x + .235 * 4.9, 2), 0, 4.9]
out = {"name": "M16Hz", "model": "m16hz.glb", "credit": "Made for this port from zero (tools/m16hz), no other model in it.", "length_cm": round(L, 3), "measured_at_cm": round(L, 3),
 "grip_cm": r([-lo[0], -(lo[1] + hi[1]) / 2, -hi[2]]), "front": "+x", "parts": parts, "fore": [29.0, 0, -1.5], "butt": [round(float(butt), 2), 0, 7.5], "eye": [-19.0, 0, 14.6], "sight": [27.77, 0, 14.6], "muzzle": [round(float(hi[0]), 2), 0, 9.0],
 "glows": [{"what": "valve 1", "at": jar(12.75), "size": [3.7, 3.7, 9.6]}, {"what": "valve 2", "at": jar(17.05), "size": [3.7, 3.7, 9.6]}, {"what": "valve 3", "at": jar(21.35), "size": [3.7, 3.7, 9.6]},
           {"what": "rod in the rings", "at": [36.4, 0, 9.0], "size": [14.6, 1.1, 1.1]}, {"what": "arc tip", "at": [47.4, 0, 9.0], "size": [2.6, .7, .7]}, {"what": "rear meter", "at": r(C, 2), "size": [.8, 2.1, 1.1]}, {"what": "side meter", "at": [-1.0, 1.9, 8.6], "size": [2.4, .1, 1.1]}],
 "bright": 1.15, "glow": 1.5, "occlusion": 0.8, "picture": 1024}
s = json.dumps(out, indent=1); import re
s = re.sub(r"\[\s+(-?[\d.]+),\s+(-?[\d.]+),\s+(-?[\d.]+)\s+\]", r"[\1, \2, \3]", s); s = re.sub(r"\[\s+(\[[^\[\]]+\]),\s+(\[[^\[\]]+\])\s+\]", r"[\1, \2]", s)
assert json.loads(s) == out; open(os.path.join(H, "m16hz.json"), "w").write(s + "\n"); print(s)
# the free places: nothing of the gun's own where the hands go
own = lambda a, c: [i for i, (x, y, m) in enumerate(P) if (y > np.array(a)).all() and (x < np.array(c)).all()]
c = p[T].mean(1); f = lambda a, b_: c[((c > np.array(a)) & (c < np.array(b_))).all(1)]
z = f([-6, -5, -9], [9.5, 5, 4.55]); print("in the first hand's room, x of what lies behind -4 or above the guard:", r(z.min(0), 2), r(z.max(0), 2), "forward of the trigger:", r(f([7, -5, 0], [9.5, 5, 4.55]).min(0), 2) if len(f([7, -5, 0], [9.5, 5, 4.55])) else None)
z = f([23.5, -6, -9], [35, 6, 2.6]); print("in the second hand's room:", r(z.min(0), 2), r(z.max(0), 2), "(the handle itself: x", 29 - 1.4 - 2.4, "..", 29 + .8 + 2.4, ")")
