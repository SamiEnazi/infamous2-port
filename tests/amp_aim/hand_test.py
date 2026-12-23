#!/usr/bin/env python3
"""tests/amp_aim/hand_test.py -- "Cole with a gun" (job218_aim_hand.h) on Cole's OWN animation, without the game: clips of
empire.core (idle, walk, run, the Bolt's aim and shot, melee swings) sampled by the game's decoder (tests/gun_clip/cliptest.c)
as the pose the layer starts from (tests/amp_aim/aimtest.c), the hand step and his rig program run, then checked and drawn.

  python tests/amp_aim/hand_test.py tools/weapons/<gun>.json [--pose FILE] [--out DIR] [--no-render] [--size 300]
                                    [--clips name=0xHANDLE ...] [--game DIR] [--modkit DIR] [--models DIR]

Checks, each frame (a frame fails on any):
  finite      every joint's value finite and the fist fitted (the step did not fall back to the game's pose)
  fingers     the middle bone of the middle, ring and little finger within 1.5 cm of the handle's surface (as the step sees
              the handle: its cross-section a rounded box, 2 cm a side at least); a finger below a short handle's end is
              let be (as on a small pistol), two at least on it
  palm        the grip fingers' knuckles at the palm's distance from the handle's side, within 1.5 cm
  trigger     the index finger's middle or last bone within 2 cm of the trigger (the bone's line), and its middle joint no more than 0.5 cm past the
              trigger's middle, its last 1.3, its tip 3 (a finger through the gun)
  upright     the gun's top within 20 degrees of up (square to the barrel), when the forearm is within 30 degrees of level
  inside      no gun vertex more than 1 cm inside the fingers' or the forearm's flesh (bones as capsules of the fingers'
              thickness; the forearm 3 cm)
Writes into --out (default work/hand_test): sheet_<clip>.png (per frame: four close views of the hand -- the gun's right
side, its left, up the handle from below, its front -- and the gameplay camera's view from behind over his right shoulder), report.txt. No game data leaves the machine's work folders.
Exit code 0: every frame passes.
"""
import argparse
import ctypes
import json
import os
import subprocess
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import amp_aim_preview as AP          # noqa: E402
import amp_gun_mod as GM              # noqa: E402
import amp_gun_preview as GP          # noqa: E402
import gun_clip_preview as G          # noqa: E402

# Cole's clips in empire.core (cJ 198; found by tools of the scout: the hands' and feet's paths, then looked at)
CLIPS = [("idle", 0x7C4C50), ("walk", 0x7C5590), ("run", 0x7D2530), ("aim", 0x6F3C40), ("shot", 0x6F14F0),
         ("swing", 0x8D6FB0), ("swing_b", 0x6D6FA0)]
FINGERS = (83, 87, 91, 95, 78)          # index, middle, ring, little, thumb: MCP, +1, +2, +3 the tip
FOREARM = (72, 77)


def pose_grip(path):
    P = {"palm": 1.3, "finger_r": [1.1, 0.9, 0.75]}
    for ln in open(path, encoding="utf-8"):
        ln = ln.split("#")[0]
        if "=" not in ln:
            continue
        k, v = (s.strip() for s in ln.split("=", 1))
        try:
            nums = [float(x) for x in v.split()]
        except ValueError:
            continue
        P[k] = nums if len(nums) > 1 else nums[0]
    if "grip_size" not in P:
        raise SystemExit("%s: no grip_size (run tools/gun_handle.py --write)" % path)
    return P


def unit(v):
    return v / np.linalg.norm(v)


class Handle:
    """the handle as job218_aim_hand.h sees it, in character space"""

    def __init__(self, P, R, t):
        self.c = t + R @ np.array(P["grip_center"])
        self.u = unit(R @ np.array(P["grip_axis"]))
        n = R @ np.array(P["grip_side"])
        self.n = unit(n - self.u * (n @ self.u))
        self.f = np.cross(self.n, self.u)
        self.hl = 0.5 * P["grip_size"][0]
        self.hw = 0.5 * max(P["grip_size"][1], 2.0)
        self.hd = 0.5 * max(P["grip_size"][2], 2.0)
        self.rc = 0.45 * min(self.hw, self.hd)

    def out(self, p):
        d = np.atleast_2d(p) - self.c
        al = d @ self.u
        s = np.abs(d @ self.n) - (self.hw - self.rc)
        b = np.abs(d @ self.f) - (self.hd - self.rc)
        o = np.hypot(np.maximum(s, 0), np.maximum(b, 0)) + np.minimum(np.maximum(s, b), 0) - self.rc
        return np.maximum(o, np.abs(al) - self.hl)


def seg_dist(p, a, b):
    d = b - a
    t = np.clip(((p - a) @ d) / max(d @ d, 1e-12), 0, 1)
    return np.linalg.norm(p - (a + t[:, None] * d), axis=1)


def check(J, P, gun):
    pos = {j: J[j][1] for j in J}
    R, t = J[35]
    H = Handle(P, R, t)
    fr = P["finger_r"]
    res = {}
    gaps = []
    for f0 in FINGERS[1:4]:
        mid = 0.5 * (pos[f0 + 1] + pos[f0 + 2])
        gaps.append(None if (mid - H.c) @ H.u > H.hl else float(H.out(mid)[0] - fr[1]))
    on = [g for g in gaps if g is not None]
    res["fingers"] = (len(on) >= 2 and max(abs(g) for g in on) <= 1.5,
                      "middle bones %s cm off the handle" % " ".join("below" if g is None else "%.1f" % g for g in gaps))
    palm = [float(H.out(pos[f0])[0] - P["palm"]) for f0 in FINGERS[1:4]]
    res["palm"] = (max(abs(g) for g in palm) <= 1.5, "knuckles %s cm off the palm's place" % " ".join("%.1f" % g for g in palm))
    tg = t + R @ np.array(P["trigger"])
    i0 = FINGERS[0]
    over = max(float((pos[i0 + k] - tg) @ H.n) - (0.0, 0.8, 2.5)[k - 1] for k in range(1, 4))
    dt = min(float(seg_dist(tg[None], pos[i0 + k], pos[i0 + k + 1])[0]) for k in (1, 2))
    res["trigger"] = (dt <= 2.0 and over <= 0.5, "index %.1f cm from the trigger, %.1f cm past its middle" % (dt, max(over, 0.0)))
    d = unit(pos[FOREARM[1]] - pos[FOREARM[0]])
    barrel = unit(R @ np.array([-1.0, 0, 0]))
    top = unit(R @ np.array([0, 0, 1.0]))
    want = np.array([0, 0, 1.0]) - barrel * barrel[2]
    ang = float(np.degrees(np.arccos(np.clip(top @ unit(want), -1, 1)))) if np.linalg.norm(want) > 0.2 else 0.0
    level = abs(np.degrees(np.arcsin(np.clip(d[2], -1, 1)))) <= 30
    res["upright"] = (not level or ang <= 20, "top %.0f deg from up (forearm %s level)" % (ang, "near" if level else "not"))
    deep, where = 0.0, ""
    gl = (gun - t) @ R                                   # back in the gun's space, to say where
    for k, f0 in enumerate(FINGERS):
        for b in range(3):
            r = fr[b] if k < 4 else fr[b] * 1.15
            dd = r - seg_dist(gun, pos[f0 + b], pos[f0 + b + 1])
            i = int(dd.argmax())
            if dd[i] > deep:
                deep, where = float(dd[i]), "finger %d bone %d, gun point %s" % (k, b, np.round(gl[i], 1))
    dd = 3.0 - seg_dist(gun, pos[FOREARM[0]], pos[FOREARM[1]])
    i = int(dd.argmax())
    if dd[i] > deep:
        deep, where = float(dd[i]), "forearm, gun point %s" % np.round(gl[i], 1)
    res["inside"] = (deep <= 1.0, "gun %.1f cm into the hand at most%s" % (max(deep, 0.0), " (%s)" % where if deep > 1.0 else ""))
    return res, H


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("weapon")
    ap.add_argument("--pose")
    ap.add_argument("--out", default=os.path.join(ROOT, "work", "hand_test"))
    ap.add_argument("--no-render", action="store_true")
    ap.add_argument("--size", type=int, default=300)
    ap.add_argument("--frames", type=int, default=3)
    ap.add_argument("--clips", nargs="*")
    ap.add_argument("--blender", default=r"C:\Program Files\Blender Foundation\Blender 5.3\blender.exe")
    ap.add_argument("--game", default=os.path.join(GM.MAIN, "game"))
    ap.add_argument("--modkit", default=os.path.join(GM.MAIN, "modkit", "models"))
    ap.add_argument("--models", default=os.path.join(GM.MAIN, "work", "train-model"))
    a = ap.parse_args()
    a.out = os.path.abspath(a.out)
    os.makedirs(a.out, exist_ok=True)
    wp = json.load(open(a.weapon, encoding="utf-8"))
    pose = os.path.abspath(a.pose or os.path.join(ROOT, wp["pose"]))
    P = pose_grip(pose)
    os.environ["PS3_AMP_AIM_POSE"] = pose
    os.environ["PS3_AMP_AIM_GUN"] = "1"
    sys.path.insert(0, a.modkit)
    import inf2models as I
    import inf2skin as S
    from inf2pack import GameFiles, Pack
    gf = GameFiles(a.game)
    LC = G.build(a.out)
    cole = G.Rig(LC, I.open_file(gf, "cole_default"))
    D = bytes(Pack(gf.read("empire.core.xpps")).data)
    rest = np.ascontiguousarray(cole.rest[:cole.N])
    LA = ctypes.CDLL(AP.build(a.out))
    LA.aim_preview.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_uint32, ctypes.c_float, ctypes.c_int, ctypes.c_char_p]
    LA.aim_set_locals.argtypes = [ctypes.POINTER(ctypes.c_float), ctypes.c_int]
    # the gun as the mod writes it, Cole's mesh
    parts, _, pics = S.read_model(os.path.join(a.models, wp["model"]), {"up": wp.get("up", "y"), "front": wp.get("front", "x")})
    gp, gu, gt = [], [], []
    for p in parts:
        b = len(gp)
        gp += p.pos
        gu += p.uv
        gt += [[b + p.idx[i], b + p.idx[i + 1], b + p.idx[i + 2]] for i in range(0, len(p.idx), 3)]
    gp = np.array(gp)
    gp = (gp - np.array(wp["grip"], float)) * (wp["length_cm"] / (gp[:, 0].max() - gp[:, 0].min()))
    if pics and pics[0]:
        open(os.path.join(a.out, "gun_basecolor.png"), "wb").write(pics[0])
    cg = os.path.join(a.models, "gunfit", "cole_default.glb")
    CP, CJ, CW, CT, ibm = GP.cole_mesh(cg)
    clips = CLIPS if not a.clips else [(c.split("=")[0], int(c.split("=")[1], 16)) for c in a.clips]
    jp = os.path.join(a.out, "joints.txt")
    report, bad = [], 0
    for name, h in clips:
        c = G.Clip(D, h)
        frames = []
        for k in range(a.frames):
            tt = c.last * k / max(1, a.frames - 1) if a.frames > 1 else 0.0
            nl = np.zeros((cole.N + 1, 12), np.float32)
            if LC.clip_sample(D, len(D), h, ctypes.c_float(tt), cole.N, G.fptr(rest), G.fptr(nl)) != 1:
                raise SystemExit("clip 0x%X: not sampled" % h)
            loc = np.ascontiguousarray(nl[:cole.N])
            LA.aim_set_locals(G.fptr(loc), cole.N)
            r = LA.aim_preview(cole.d, len(cole.d), cole.h, 1.0, 0, jp.encode())
            J = {}
            for ln in open(jp):
                v = ln.split()
                J[int(v[0])] = (GP.qmat([float(x) for x in v[5:9]]), np.array([float(x) for x in v[2:5]]))
            R, t = J[35]
            gun = gp @ R.T + t
            res, H = check(J, P, gun)
            fitted = r == 1 and np.linalg.norm(J[35][1] - J[99][1]) < 25
            cu = (ctypes.c_float * 6)()
            fitted = fitted and LA.aim_hand_debug(cu) == 1
            res = dict({"finite": (fitted, "ok" if fitted else "aim_preview %d (or no fist fitted)" % r)}, **res)
            res["curl"] = (True, " ".join("%.0f" % x for x in cu[:5]) + ", wrist turned %.0f deg" % cu[5])
            ok = all(v[0] for v in res.values())
            bad += not ok
            report.append("%-8s 0x%X t %5.1f  %s  %s" % (name, h, tt, "PASS" if ok else "FAIL",
                                                          "; ".join("%s %s" % (k_, v[1]) for k_, v in res.items() if k_ != "finite" or not v[0])))
            print(report[-1])
            frames.append((GP.skin(CP, CJ, CW, ibm, J) / 100, gun / 100, cameras(J, H), "%s t %.0f %s" % (name, tt, "PASS" if ok else "FAIL")))
        if not a.no_render:
            render(a, name, frames, CT, np.array(gu), np.array(gt))
    open(os.path.join(a.out, "report.txt"), "w").write("\n".join(report) + "\n")
    print("%d of %d frames pass -> %s" % (len(report) - bad, len(report), a.out))
    return 1 if bad else 0


VIEWS = ("right", "left", "under", "front", "behind")
VIEW_DIST = (0.3, 0.3, 0.3, 0.3, 2.1)
VIEW_LENS = (50, 50, 50, 50, 40)


def cameras(J, H):
    """per view: the point looked at and the way to the camera (metres). Close views by the gun's own axes: its right side
    (the back of the hand), its left (thumb, fingertips), its front from below (the fingers round the handle); the
    gameplay camera behind him, over his right shoulder, by his body's facing (the clip turns him)"""
    R = J[35][0]
    left = unit(J[40][1] - J[71][1])
    up = J[104][1] - J[12][1]
    up = unit(up - left * (up @ left))
    fwd = np.cross(left, up)
    at = [H.c] * 4 + [0.5 * (J[38][1] + J[12][1]) + fwd * 30 - left * 20]
    dirs = [R @ np.array([0.15, 1, 0.25]), R @ np.array([0.2, -1, 0.3]), H.u + H.f * 0.15, R @ np.array([-1, 0.25, -0.6]),
            -fwd - left * 0.35 + up * 0.3]
    gup = R @ np.array([0, 0, 1.0])
    ups = [gup, gup, R @ np.array([-1.0, 0, 0]), gup, up]          # the gun upright in the close views (muzzle up from below)
    return np.array(at) / 100, np.array([unit(d) for d in dirs]), np.array(ups)


def render(a, name, frames, CT, gu, gt):
    for f in os.listdir(a.out):
        if f.startswith("cell_"):
            os.remove(os.path.join(a.out, f))
    np.savez(os.path.join(a.out, "scene.npz"), cole=np.array([f[0] for f in frames], np.float32), cole_tri=CT,
             gun=np.array([f[1] for f in frames], np.float32), gun_uv=gu, gun_tri=gt, size=np.array(a.size), views=np.array(VIEWS),
             cam_at=np.array([f[2][0] for f in frames]), cam_dir=np.array([f[2][1] for f in frames]), cam_up=np.array([f[2][2] for f in frames]), cam_dist=np.array(VIEW_DIST),
             cam_lens=np.array(VIEW_LENS))
    r = subprocess.run([a.blender, "-b", "--factory-startup", "--python", os.path.join(ROOT, "tools", "blender", "hand_render.py"), "--", a.out],
                       capture_output=True, text=True)
    if "[hand_render]" not in r.stdout:
        print(r.stdout[-2000:] + r.stderr[-2000:])
        return
    from PIL import Image, ImageDraw
    w, views = a.size, VIEWS
    img = Image.new("RGB", (w * len(views), (w + 16) * len(frames)), (30, 30, 34))
    dr = ImageDraw.Draw(img)
    for i, fr in enumerate(frames):
        for v, vn in enumerate(views):
            p = os.path.join(a.out, "cell_%d_%s.png" % (i, vn))
            if os.path.exists(p):
                img.paste(Image.open(p).convert("RGB"), (v * w, i * (w + 16) + 16))
        dr.text((4, i * (w + 16) + 2), fr[3] + "   (the gun's right side, its left, up the handle from below, its front; the gameplay camera)", fill="yellow")
    img.save(os.path.join(a.out, "sheet_%s.png" % name))


if __name__ == "__main__":
    sys.exit(main())
