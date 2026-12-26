# boltaction.json out of the finished game file: python make_json.py      (all places in cm from the middle of the handle, x to the muzzle, y his left, z up)
import json, struct, numpy as np
d = open("game/boltaction.glb", "rb").read(); n = struct.unpack_from("<I", d, 12)[0]; j = json.loads(d[20:20 + n]); B = d[28 + n:]
pr = j["meshes"][0]["primitives"]; assert len(j["meshes"]) == 1 and len(pr) == 1 and len(j["materials"]) == 1
def acc(i):
    a = j["accessors"][i]; v = j["bufferViews"][a["bufferView"]]; t = {5126: "<f4", 5123: "<u2", 5125: "<u4"}[a["componentType"]]; k = {"VEC3": 3, "VEC2": 2, "SCALAR": 1}[a["type"]]
    return np.frombuffer(B, t, a["count"] * k, v.get("byteOffset", 0) + a.get("byteOffset", 0)).reshape(-1, k)
P = acc(pr[0]["attributes"]["POSITION"]).astype(float) * 100; P = np.stack([P[:, 0], -P[:, 2], P[:, 1]], 1); T = acc(pr[0]["indices"]).reshape(-1, 3).astype(int); lo, hi = P.min(0), P.max(0); L = float(round(hi[0] - lo[0], 3))
q = json.load(open("game/boxes.json"))
r = lambda v: [round(float(x), 3) for x in v]
J = {"name": "Bolt Action", "model": "boltaction.glb", "credit": "Made for this port from zero (tools/boltaction), no other model in it.", "length_cm": L, "measured_at_cm": L,
     "grip_cm": r((-lo[0], -(lo[1] + hi[1]) / 2, -hi[2])), "front": "+x",
     "parts": {"trigger": {"boxes": q["1"], "pin": [6.2, 0, 4.5], "axis": "y", "kind": "turn"}, "ring": {"pin": [7.2, 0, 2.3]},
               "B": {"what": "the bolt: the knife switch's blade with its red handle", "boxes": q["2"], "pin": [-2.35, -2.75, 8.75], "axis": "y", "kind": "turn", "degrees": -85, "note": "after a shot its front end is pulled up and back (+x goes to +z), then pushed down again; closed as modelled, 15 degrees up; -85 is free of everything else"}},
     "fore": [33, 0, -1], "butt": [round(float(lo[0]) + .3, 2), 0, 3.75], "eye": [-11.5, 0, 16], "sight_line": {"from": [-6.85, 0, 16], "to": [23.4, 0, 16]}, "muzzle": [round(float(hi[0]), 2), 0, 9],
     "glows": [{"what": "the lightning tube in the transformer", "at": [19.1, 0, 9], "size": [10.6, 5.3, 5.3]}, {"what": "the spark gap", "at": [80.8, 0, 9], "size": [1.7, 1.5, 1.5]}, {"what": "the needle's point", "at": [89.6, 0, 9], "size": [4.8, .6, .6]},
               {"what": "charge lamps, back to front", "at": [[-2.87, -1.08, 12.46], [-1.48, -1.08, 12.75], [-0.13, -1.08, 12.82]], "size": [.8, .8, .8]}, {"what": "the scope's eye glass (faint, with its cross)", "at": [-5.2, 0, 16], "size": [.3, 2.6, 2.6]}],
     "bright": 1.15, "glow": 1.5, "occlusion": 0.8, "picture": 1024}
def out(v, d=0):
    if isinstance(v, dict) and d < 2: return "{\n" + ",\n".join(" " * (d + 1) + json.dumps(k) + ": " + out(x, d + 1) for k, x in v.items()) + "\n" + " " * d + "}"
    return json.dumps(v)
open("boltaction.json", "w", encoding="utf8", newline="\n").write(out(J) + "\n"); print(open("boltaction.json").read()); print("points", len(P), "triangles", len(T), "low", lo, "high", hi)
# the same test the game's packer makes: whole loose pieces inside a box
k = np.unique((P * 2000 / 100 * 100).round().astype(np.int64), axis=0, return_inverse=True)[1].ravel(); up = np.arange(k.max() + 1)
def top(a):
    while up[a] != a: up[a] = up[up[a]]; a = up[a]
    return a
for t in k[T]: a = top(t[0]); up[top(t[1])] = a; up[top(t[2])] = a
pc = np.unique([top(i) for i in k], return_inverse=True)[1].ravel(); m = pc.max() + 1; pl = np.full((m, 3), 1e9); ph = -pl; np.minimum.at(pl, pc, P); np.maximum.at(ph, pc, P)
for n_, b in (("trigger", q["1"]), ("B", q["2"])):
    for a, c in b: its = ((pl >= np.array(a) - .005) & (ph <= np.array(c) + .005)).all(1); print(n_, "box holds", int(its.sum()), "piece(s),", int(its[pc[T[:, 0]]].sum()), "triangles")
# nothing but handle, trigger and guard where his hand is
C = P[T].mean(1); h = (C[:, 0] > -6) & (C[:, 0] < 9.5) & (abs(C[:, 1]) < 5) & (C[:, 2] > -9) & (C[:, 2] < 4.55); w = np.unique(pc[T[h][:, 0]]); print("pieces in the hand's room:", [(r(pl[i]), r(ph[i])) for i in w])
