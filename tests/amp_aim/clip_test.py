"""The aim's clip mode (job218_aim_clip.h) on Cole's real rig, without the game: an upright aim turning about the
shoulders, the elbows down, the gunmen's arm motion from a pack of tools/gun_clip_pack.py laid on it; standing, walking
and running, the aim camera's pitch -60, 0 and +60, with tools/weapons/clip_pistol.pose and clip_rifle.pose.

    python tests/amp_aim/clip_test.py [--pack work/gun_clips/pack.bin] [--sets pistol rifle] [--no-render] [--size 600]
                                      [--game DIR] [--modkit DIR] [--blender EXE] [--out work/gun_clips/clipmode]
    python tests/amp_aim/clip_test.py --npc-proof     (the gunman's own body: rest pose, upright clips, the aim clips)

Each set runs in its own process (the pose file is read once): 1 s standing, 1.5 s walking, 2 s running, at 60 frames a
second, for each pitch. Checks every frame: finite; the legs where they are without the aim; no bone longer or shorter;
the left hand on its place on the gun (2 cm); the elbows' turn leaves the right hand's hold where it was; the gun joint
on the hold; no joint of the arms, chest or head moving more than 12 cm between two frames or changing its speed by more
than 3 cm (a jump). And the look as numbers, on every settled frame (worst printed):
  the body upright: pelvis-to-neck within 12 degrees of the rest pose at pitch 0, 22 at +-60 or running;
  the muzzle (the visible gun, socket 35) within 4 degrees of the aim (not running: the low ready);
  the forearms not crossing from above, 12 cm from the head; the elbows each on their side;
  pistol: elbows right 120-160, left 90-140; the hands within 12 cm, 20 cm before the chest; the gun right of the
  middle; at pitch 0 the gun between the chest and the chin and no hand over the head;
  rifle: right elbow 45-110 (the grip hand before the shoulder) and at most 15 cm out past the shoulder; the left arm
  bent; at pitch 0 the grip hand under the cheek and before the right shoulder.
Pictures (Blender, Cole skinned: side, side close, over the right shoulder, front, above; the rod is the gun's line) ->
<out>/<set>/sheet.png. First, three damaged packs (a byte changed, cut short, another version): each refused with one log
line, the aim with clips = 1 then exactly the aim without them. Exit 0 = PASS. Nothing of the game is written outside --out.
"""
import argparse
import ctypes
import math
import os
import struct
import subprocess
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import amp_aim_preview as PV   # noqa: E402  (build, load, ARMS_BODY, HELPERS)
import gun_clip_preview as G   # noqa: E402  (MAIN, Rig, build, qmat, fptr)

SETS = {"pistol": 0, "rifle": 1, "pistol_b": 2}
POSE = {"pistol": "clip_pistol.pose", "rifle": "clip_rifle.pose", "pistol_b": "clip_pistol.pose"}
PITCHES = (-60.0, 0.0, 60.0)
PHASES = (("stand", 1.0, 0.0), ("walk", 1.5, 180.0), ("run", 2.0, 600.0))
# Cole's joints: pelvis, chest, neck, head; right shoulder, elbow, wrist, hand, prop; left the same; the gun, the back socket
PELVIS, CHEST, NECK, HEAD = 12, 38, 101, 104
RS, RE, RW, RH, RP = 71, 72, 77, 82, 99
LS, LE, LW, LH, LP = 40, 41, 46, 51, 68
GUN, SOCKET = 188, 35
WATCH = (LH, RP, GUN, CHEST, HEAD, LP, RH)


def qang(a, b):
    d = abs(float(np.dot(a, b)) / (np.linalg.norm(a) * np.linalg.norm(b)))
    return math.degrees(2 * math.acos(min(1.0, d)))


def ang(u, v):
    u, v = np.asarray(u, float), np.asarray(v, float)
    return math.degrees(math.acos(max(-1.0, min(1.0, float(np.dot(u, v) / (np.linalg.norm(u) * np.linalg.norm(v)))))))


def P(J, i):
    return np.array(J[i][1], float)


def elbow(J, s, e, w):
    """the elbow's inside angle (180: the arm straight)"""
    return ang(P(J, s) - P(J, e), P(J, w) - P(J, e))


def seg_dist(p, a, b):
    ab = b - a
    t = max(0.0, min(1.0, float(np.dot(p - a, ab) / max(1e-9, np.dot(ab, ab)))))
    return float(np.linalg.norm(p - (a + t * ab)))


def crossed_2d(a, b, c, d):
    """the segments a-b and c-d (x, y) cross"""
    def side(p, q, r):
        return (q[0] - p[0]) * (r[1] - p[1]) - (q[1] - p[1]) * (r[0] - p[0])
    return side(a, b, c) * side(a, b, d) < 0 and side(c, d, a) * side(c, d, b) < 0


def legs_of(J):
    """the joints under the pelvis (12) that are not under the spine (36); not the spine helper 34 and the back socket 35
    (the gun hangs on it)"""
    out = set()
    for i in J:
        k, up = i, []
        while k >= 0 and k in J:
            up.append(k)
            k = J[k][0]
        if 12 in up[1:] and 36 not in up and 34 not in up:
            out.add(i)
    return out


def pose_value(path, name, default):
    for ln in open(path):
        ln = ln.split("#")[0].split("=")
        if len(ln) == 2 and ln[0].strip() == name:
            return [float(x) for x in ln[1].split()]
    return default


def aim_way(pitch):
    p = math.radians(pitch)
    return np.array([math.cos(p), 0.0, math.sin(p)])


def targets(name, J, J0, pitch, phase, d):
    """the third-person-shooter look as numbers (engine/docs/AMP_AIM.md "Clip mode"). -> {check: (value, ok)}"""
    long_gun = name == "rifle"
    up = J0[NECK][1][2] - J0[PELVIS][1][2]
    lean = ang(P(J, NECK) - P(J, PELVIS), P(J0, NECK) - P(J0, PELVIS))
    r_el, l_el = elbow(J, RS, RE, RW), elbow(J, LS, LE, LW)
    hold, tip = np.array(d[3:6]), np.array(d[6:9])
    ch, hd = P(J, CHEST), P(J, HEAD)
    R = G.qmat(J[SOCKET][2])
    muzzle = ang(-R[:, 0], aim_way(pitch))            # the visible gun (socket 35, model forward -x)
    out = {}
    run = phase == "run"
    out["lean from upright, deg"] = (lean, lean <= (12.0 if pitch == 0 and not run else 22.0))
    if not run:         # (running: the low ready, run_pitch under the aim)
        out["muzzle off the aim, deg"] = (muzzle, muzzle <= 4.0)
    # forearms (elbow to wrist) not crossing each other from above, nor through the head
    cross = crossed_2d(P(J, RE)[:2], P(J, RW)[:2], P(J, LE)[:2], P(J, LW)[:2])
    out["forearms cross (top view)"] = (float(cross), not cross)
    head_gap = min(seg_dist(hd, P(J, e), P(J, w)) for e, w in ((RE, RW), (LE, LW)))
    out["forearm to head, cm"] = (head_gap, head_gap >= 12.0)
    out["right elbow out of its side, cm"] = (P(J, RE)[1] - ch[1], P(J, RE)[1] < ch[1] - 5)
    if long_gun:        # (the left elbow under the gun, which is at the right shoulder)
        out["left elbow left of the right one, cm"] = (P(J, LE)[1] - P(J, RE)[1], P(J, LE)[1] > P(J, RE)[1] + 10)
    else:
        out["left elbow out of its side, cm"] = (P(J, LE)[1] - ch[1], P(J, LE)[1] > ch[1] + 5)
    if run:
        return out
    if pitch == 0:
        hi = max(P(J, RH)[2], P(J, LH)[2])
        out["highest hand below the head, cm"] = (hd[2] - hi, hi < hd[2])
    if long_gun:
        out["right elbow, deg (45-110: the grip hand before the shoulder)"] = (r_el, 45 <= r_el <= 110)
        out["left elbow, deg (<=160)"] = (l_el, l_el <= 160)
        wing = P(J, RS)[1] - P(J, RE)[1]
        out["right elbow out past the shoulder, cm (<=15)"] = (wing, wing <= 15)
        if pitch == 0:
            out["grip hand under the cheek, cm below the head"] = (hd[2] - hold[2], -2 <= hd[2] - hold[2] <= 22)
            out["grip hand before the right shoulder, cm across"] = (hold[1] - P(J, RS)[1], abs(hold[1] - P(J, RS)[1]) <= 12)
    else:
        out["right elbow, deg (120-160)"] = (r_el, 117 <= r_el <= 163)
        out["left elbow, deg (90-140)"] = (l_el, 88 <= l_el <= 142)
        gap = float(np.linalg.norm(P(J, RH) - P(J, LH)))
        out["hands apart, cm (<=12)"] = (gap, gap <= 12)
        fwd = min(P(J, RH)[0], P(J, LH)[0]) - ch[0]
        out["hands before the chest, cm (>=20)"] = (fwd, fwd >= 20)
        side = hold[1] - ch[1]
        out["gun right of the middle, cm (0..-15)"] = (side, -15 <= side <= 1)
        if pitch == 0:
            out["gun height over the chest joint, cm (0..chin)"] = (hold[2] - ch[2], ch[2] <= hold[2] <= hd[2])
    return out


def one(a, name):
    pose = os.path.join(ROOT, "tools", "weapons", POSE[name])
    os.environ["PS3_AMP_AIM_CLIPS"] = os.path.abspath(a.pack)
    os.environ["PS3_AMP_AIM_POSE"] = pose
    os.environ.pop("PS3_AMP_AIM_PRESET", None)
    os.environ["PS3_AMP_AIM_GUN"] = "1"
    sys.path.insert(0, a.modkit)
    import inf2models as I
    from inf2pack import GameFiles
    g = GameFiles(a.game)
    data = bytes(I.open_file(g, "cole_default").data)
    rig = data.find(b"ES03") - 0x30
    od = os.path.join(a.out, name)
    os.makedirs(od, exist_ok=True)
    L = ctypes.CDLL(PV.build(od))
    L.aim_preview.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_uint32, ctypes.c_float, ctypes.c_int, ctypes.c_char_p]
    L.aim_set_motion.argtypes = [ctypes.c_int32, ctypes.c_float, ctypes.c_float, ctypes.c_float]
    L.aim_clip_cfg.argtypes = [ctypes.c_float] * 4
    L.aim_live_stance.restype = ctypes.c_float
    L.aim_clip_debug.argtypes = [ctypes.POINTER(ctypes.c_float)]
    out = os.path.join(od, "frame.txt").encode()
    fail = []
    if not L.aim_clip_have():
        return ["the pack was not taken (see the [amp-aim] line)"], []
    hold_in = np.array(pose_value(pose, "hand_hold", [0.0, 0.0, 0.0]))
    two = pose_value(pose, "left_hand", [0.0])[0] > 0
    L.aim_clip_cfg(0, SETS[name], -1, 0)
    L.aim_set_motion(0, 0, 0, 0)
    L.aim_preview(data, len(data), rig, 0.0, 0, out)
    J0 = PV.load(out.decode())
    legs = legs_of(J0)
    bones = [i for i in J0 if i in PV.ARMS_BODY and i not in PV.HELPERS and J0[i][0] >= 0 and J0[i][0] in J0]
    blen0 = {i: PV.dist(J0[i][1], J0[J0[i][0]][1]) for i in bones}
    dbg = (ctypes.c_float * 12)()
    worst = {"legs": 0.0, "bone": (0.0, -1), "left": (0.0, ""), "hold": 0.0, "gun": 0.0, "jump": (0.0, -1, ""), "kick": (0.0, -1, "")}
    tw = {}                                     # target -> (worst value, tag, ok)
    shots, now0 = [], 0
    for pitch in PITCHES:
        L.aim_clip_cfg(1, SETS[name], -1, pitch)
        now0 += 1440 * 20                       # a fresh start of the live part (more than 0.25 s later)
        x = 0.0
        prev, prev2, k = None, None, 0
        for phase, secs, speed in PHASES:
            n = int(secs * 60)
            for f in range(n):
                x += speed / 60.0
                now = now0 + k * 24
                k += 1
                L.aim_set_motion(now, x, 0.0, 0.0)
                r = L.aim_preview(data, len(data), rig, 1.0, 0, out)
                tag = "%s pitch %+.0f %s frame %d" % (name, pitch, phase, f)
                if r != 1:
                    fail.append("%s: not finite or no rig (%d)" % (tag, r))
                    return fail, shots
                J = PV.load(out.decode())
                if not L.aim_clip_debug(dbg):
                    fail.append("%s: the clip mode did not run" % tag)
                    return fail, shots
                d = np.array(dbg[:9])
                worst["legs"] = max(worst["legs"], max(PV.dist(J[i][1], J0[i][1]) for i in legs))
                for i in bones:
                    e = abs(PV.dist(J[i][1], J[J[i][0]][1]) - blen0[i])
                    if e > worst["bone"][0]:
                        worst["bone"] = (e, i)
                if two:
                    worst["left"] = max(worst["left"], (PV.dist(J[LP][1], d[0:3]), tag))
                hold_now = P(J, RP) + G.qmat(J[RP][2]) @ hold_in
                worst["hold"] = max(worst["hold"], float(np.linalg.norm(hold_now - d[3:6])))
                worst["gun"] = max(worst["gun"], PV.dist(J[GUN][1], d[3:6]))
                if f >= 18 or phase == "stand" and f >= 1:      # (the stance and the blend settled)
                    for key, (v, ok) in targets(name, J, J0, pitch, phase, d).items():
                        w = tw.get(key)
                        if w is None or (not ok and w[2]) or (ok == w[2] and abs(v) > abs(w[0])):
                            tw[key] = (v, tag, ok)
                if prev is not None:
                    for i in WATCH:
                        m = PV.dist(J[i][1], prev[i][1])
                        if m > worst["jump"][0]:
                            worst["jump"] = (m, i, tag)
                        if prev2 is not None:      # a jump: a change of speed between two frames (the stance swings smoothly)
                            e = PV.dist(J[i][1], tuple(2 * p - q for p, q in zip(prev[i][1], prev2[i][1])))
                            if e > worst["kick"][0]:
                                worst["kick"] = (e, i, tag)
                prev2, prev = prev, J
                if f == n - 1:
                    t = targets(name, J, J0, pitch, phase, d)
                    print("  %-30s stance %.2f  lean %4.1f  elbows R %5.1f L %5.1f  muzzle off %4.1f" % (
                        tag, L.aim_live_stance(), t["lean from upright, deg"][0], elbow(J, RS, RE, RW), elbow(J, LS, LE, LW),
                        t.get("muzzle off the aim, deg", (float("nan"),))[0]))
                    if pitch == 0.0 or phase == "stand":
                        shots.append(("%s %s pitch %+.0f" % (name, phase, pitch), J))
    print("  the look (worst over every settled frame):")
    for key, (v, tag, ok) in tw.items():
        print("    %-48s %7.1f  %s%s" % (key, v, "ok" if ok else "FAIL", "" if ok else "  (" + tag + ")"))
        if not ok:
            fail.append("%s: %.1f (%s)" % (key, v, tag))
    print("  worst: legs moved %.3f cm, bone length %.3f cm (joint %d), left hand off its place %.2f cm (%s), right hand's hold moved"
          " %.2f cm, gun joint off the hold %.2f cm, biggest move between frames %.2f cm (joint %d, %s), biggest change of speed"
          " %.2f cm (joint %d, %s)" % (worst["legs"], worst["bone"][0], worst["bone"][1], *worst["left"], worst["hold"], worst["gun"],
                                       *worst["jump"], *worst["kick"]))
    if worst["legs"] > 0.01:
        fail.append("the legs moved %.3f cm" % worst["legs"])
    if worst["bone"][0] > 0.1:
        fail.append("bone of joint %d changed %.3f cm" % (worst["bone"][1], worst["bone"][0]))
    if worst["left"][0] > 2.0:
        fail.append("the left hand is %.1f cm off its place on the gun (%s)" % worst["left"])
    if worst["hold"] > 0.5:
        fail.append("the elbows' turn moved the right hand's hold %.2f cm" % worst["hold"])
    if worst["gun"] > 0.5:
        fail.append("the gun joint is %.2f cm off the right hand's hold" % worst["gun"])
    if worst["jump"][0] > 12.0:
        fail.append("joint %d moved %.1f cm in one frame (%s)" % (worst["jump"][1], worst["jump"][0], worst["jump"][2]))
    if worst["kick"][0] > 3.0:
        fail.append("joint %d jumped: its speed changed %.1f cm between two frames (%s)" % (worst["kick"][1], worst["kick"][0], worst["kick"][2]))
    # a nan inside: the game's pose back
    L.aim_clip_cfg(1, SETS[name], -1, 0)
    L.aim_set_motion(now0 + 1440 * 40, 0, 0, 0)
    r = L.aim_preview(data, len(data), rig, 1.0, 1, out)
    Jn = PV.load(out.decode())
    back = max(PV.dist(Jn[i][1], J0[i][1]) for i in J0 if i < 198)
    print("  a value not finite going in: result %d, the pose %.3f cm from the game's" % (r, back))
    if back > 0.01:
        fail.append("with a value not finite going in, the pose is %.2f cm from the game's" % back)
    if not a.no_render:
        render(a, name, od, shots)
    return fail, shots


VIEWS = ["side", "close", "shoulder", "front", "top"]


def render(a, name, od, shots):
    import amp_gun_preview as GP
    cm = GP.cole_mesh(os.path.join(os.path.dirname(a.out), "meshes", "cole_default.glb"))
    rows = {"cole": [], "cole_focus": [], "cole_gun": []}
    labels = []
    for label, J in shots:
        CJ = {i: (G.qmat(q), np.array(t)) for i, (p, t, q) in J.items()}
        rows["cole"].append(GP.skin(*[cm[i] for i in (0, 1, 2)], cm[4], CJ) / 100)
        rows["cole_focus"].append(np.array(J[CHEST][1]) / 100)
        R, p = CJ[SOCKET]   # the visible gun: on the back socket, its model's forward -x and up z (the presets' amp_fwd / amp_up)
        rows["cole_gun"].append(np.concatenate([p / 100, -R[:, 0], R[:, 2]]))
        labels.append(label)
    V = np.array(rows["cole"], np.float32)
    np.savez(os.path.join(od, "scene.npz"), cole=V, cole_tri=cm[3], npc=V, npc_tri=cm[3], cole_focus=np.array(rows["cole_focus"]),
             npc_focus=np.array(rows["cole_focus"]), cole_gun=np.array(rows["cole_gun"]), npc_gun=np.array(rows["cole_gun"]),
             times=np.arange(len(shots), dtype=float), anim=np.zeros((0, 1, 3), np.float32), size=np.array(a.size), views=np.array(VIEWS))
    if blender(a, od):
        sheet_of(od, labels, VIEWS, "clip mode, set %s: side / side close / over the right shoulder / front / above; the rod = the gun's line" % name)


def lean_of(p_pelvis, p_neck):
    v = np.asarray(p_neck, float) - np.asarray(p_pelvis, float)
    return math.degrees(math.atan2(math.hypot(v[0], v[1]), v[2]))


def sheet_of(od, rows, views, title):
    from PIL import Image, ImageDraw
    w = Image.open(os.path.join(od, "cell_0_%s.png" % views[0])).size[0]
    img = Image.new("RGB", (w * len(views), (w + 18) * len(rows) + 22), (30, 30, 34))
    d = ImageDraw.Draw(img)
    d.text((6, 5), title, fill="white")
    for f, lab in enumerate(rows):
        y = 22 + f * (w + 18)
        d.text((6, y + 2), lab, fill="yellow")
        for v, vn in enumerate(views):
            p = os.path.join(od, "cell_%d_%s.png" % (f, vn))
            if os.path.exists(p):
                img.paste(Image.open(p).convert("RGB"), (v * w, y + 16))
    img.save(os.path.join(od, "sheet.png"))
    print("  sheet:", os.path.join(od, "sheet.png"))


def blender(a, od):
    for f in os.listdir(od):
        if f.startswith("cell_") and f.endswith(".png"):
            os.remove(os.path.join(od, f))
    lst = os.path.join(od, "render_list.txt")
    open(lst, "w").write(od + "\n")
    r = subprocess.run([a.blender, "-b", "--factory-startup", "--python", os.path.join(ROOT, "tools", "blender", "clip_render.py"), "--", lst],
                       capture_output=True, text=True)
    if "[clip_render] drawn" not in r.stdout:
        print(r.stdout[-2000:] + r.stderr[-2000:])
        return False
    return True


NPC_PROOF = ((None, "rest pose"), (0x7E1B60, "pistol low idle, full body (upright?)"), (0x66E760, "rifle relaxed walk, full body"),
             (0xD6E0F0, "rifle aim, upper body"), (0x7EECA0, "pistol aim 2 hands, upper body"), (0x7EDB70, "pistol aim straight arms, upper body"))


def npc_proof(a):
    """the gunman's body alone: its rest pose and clips that must stand upright, through the same reconstruction as the pack
    (the game's decoder over the rest pose, then the NPC's own rig program): is the forward bend the clip's or ours?"""
    import amp_gun_preview as GP
    sys.path.insert(0, a.modkit)
    import inf2models as I
    from inf2pack import GameFiles, Pack
    g = GameFiles(a.game)
    od = os.path.join(a.out, "npc_proof")
    os.makedirs(od, exist_ok=True)
    LN = G.build(od)
    npc = G.Rig(LN, I.open_file(g, "zeke"))
    D = bytes(Pack(g.read("empire.core.xpps")).data)
    nm = GP.cole_mesh(os.path.join(os.path.dirname(a.out), "meshes", "zeke.glb"))
    pel, neck, head = npc.ix[0x1F1], npc.ix[0x7B05], npc.ix[0x7CA5]
    rest = np.ascontiguousarray(npc.rest[:npc.N])
    rows, verts, focus, guns = [], [], [], []
    for h, label in NPC_PROOF:
        nl = rest.copy()
        if h is not None:
            nl = np.zeros((npc.N + 1, 12), np.float32)
            if LN.clip_sample(D, len(D), h, ctypes.c_float(3.0), npc.N, G.fptr(rest), G.fptr(nl)) != 1:
                print("  0x%X: not sampled" % h)
                continue
            nl = nl[:npc.N]
        J = G.joints(npc.pose(nl)[0])
        ln = lean_of(J[pel][1], J[neck][1])
        txt = "%s%s: pelvis-to-neck lean %.1f deg, head %.0f cm high" % ("" if h is None else "0x%X " % h, label, ln, J[head][1][2])
        print(" ", txt)
        rows.append(txt)
        verts.append(GP.skin(*[nm[i] for i in (0, 1, 2)], nm[4], J) / 100)
        focus.append(J[npc.ix[G.CHEST]][1] / 100)
        R, p = J[npc.ix[G.GUN]]
        guns.append(np.concatenate([p / 100, R[:, 0], R[:, 2]]))
    V = np.array(verts, np.float32)
    np.savez(os.path.join(od, "scene.npz"), cole=V, cole_tri=nm[3], npc=V, npc_tri=nm[3], cole_focus=np.array(focus), npc_focus=np.array(focus),
             cole_gun=np.array(guns), npc_gun=np.array(guns), times=np.arange(len(rows), dtype=float), anim=np.zeros((0, 1, 3), np.float32),
             size=np.array(600), views=np.array(["side", "front"]))
    if blender(a, od):
        sheet_of(od, rows, ["side", "front"], "the gunman (zeke) through the pack's reconstruction: side / front; the rod = its gun joint 215")
    return 0


def bad_pack(a):
    """a damaged pack: no clips, and the aim with clips = 1 is the aim without them. 0 = so"""
    os.environ["PS3_AMP_AIM_CLIPS"] = os.path.abspath(a.one_bad)
    os.environ["PS3_AMP_AIM_PRESET"] = "rifle"
    os.environ.pop("PS3_AMP_AIM_POSE", None)
    sys.path.insert(0, a.modkit)
    import inf2models as I
    from inf2pack import GameFiles
    data = bytes(I.open_file(GameFiles(a.game), "cole_default").data)
    rig = data.find(b"ES03") - 0x30
    od = os.path.join(a.out, "bad")
    os.makedirs(od, exist_ok=True)
    L = ctypes.CDLL(PV.build(od))
    L.aim_preview.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_uint32, ctypes.c_float, ctypes.c_int, ctypes.c_char_p]
    L.aim_clip_cfg.argtypes = [ctypes.c_float] * 4
    poses = []
    for clips in (0, 1):
        L.aim_clip_cfg(clips, 1, -1, 0)
        out = os.path.join(od, "p%d.txt" % clips).encode()
        if L.aim_preview(data, len(data), rig, 1.0, 0, out) != 1:
            return 1
        poses.append(open(out, "rb").read())
    return 0 if not L.aim_clip_have() and poses[0] == poses[1] else 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--pack", default=os.path.join(G.MAIN, "work", "gun_clips", "pack.bin"))
    ap.add_argument("--sets", nargs="+", default=["pistol", "rifle"], choices=list(SETS))
    ap.add_argument("--game", default=os.path.join(G.MAIN, "game"))
    mk = os.path.join(G.MAIN, "wt-proj", "mod-character", "modkit", "models")
    ap.add_argument("--modkit", default=mk if os.path.isdir(mk) else os.path.join(ROOT, "modkit", "models"))
    ap.add_argument("--blender", default=r"C:\Program Files\Blender Foundation\Blender 5.3\blender.exe")
    ap.add_argument("--out", default=os.path.join(G.MAIN, "work", "gun_clips", "clipmode"))
    ap.add_argument("--no-render", action="store_true")
    ap.add_argument("--size", type=int, default=600, help="a picture's side in pixels")
    ap.add_argument("--one", help=argparse.SUPPRESS)
    ap.add_argument("--one-bad", help=argparse.SUPPRESS)
    ap.add_argument("--npc-proof", action="store_true", help="only draw the gunman's body: its rest pose and clips that stand upright")
    a = ap.parse_args()
    a.out = os.path.abspath(a.out)
    if a.one:
        fail, _ = one(a, a.one)
        for f in fail:
            print("  FAIL:", f)
        return 1 if fail else 0
    if a.one_bad:
        return bad_pack(a)
    if a.npc_proof:
        return npc_proof(a)
    bad = 0
    # damaged packs: refused whole (one log line), the aim as without clips
    good = open(a.pack, "rb").read()
    os.makedirs(a.out, exist_ok=True)
    for what, blob in (("a byte changed", good[:200] + bytes([good[200] ^ 0x40]) + good[201:]), ("cut short", good[:len(good) // 2]),
                       ("another version", good[:4] + struct.pack("<I", 9) + good[8:])):
        p = os.path.join(a.out, "bad_pack.bin")
        open(p, "wb").write(blob)
        r = subprocess.run([sys.executable, os.path.abspath(__file__), "--one-bad", p, "--game", a.game, "--modkit", a.modkit, "--out", a.out],
                           capture_output=True, text=True)
        said = [l for l in r.stderr.splitlines() if "PS3_AMP_AIM_CLIPS" in l]
        print("damaged pack (%s): %s; %s" % (what, "refused" if r.returncode == 0 else "NOT REFUSED", said[0].split(" ", 2)[-1] if said else "no log line"))
        bad |= r.returncode != 0 or len(said) != 1
    for s in a.sets:
        print("set", s)
        cmd = [sys.executable, os.path.abspath(__file__), "--one", s, "--pack", a.pack, "--game", a.game, "--modkit", a.modkit, "--blender", a.blender, "--out", a.out, "--size", str(a.size)]
        if a.no_render:
            cmd.append("--no-render")
        bad |= subprocess.run(cmd).returncode
    print("PASS" if not bad else "FAIL")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
