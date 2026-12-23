"""The aim's live part (job218_aim_live.h) on a moving Cole, without the game.

    python tests/amp_aim/motion_test.py --game <game folder> --modkit <feat/mod-character>/modkit/models [--pose <file>]

Cole stands 1 s, runs (600 units a second) 2 s while turning 90 degrees, stops and stands 1.5 s, at 60 frames a second.
Checks: every frame finite; the stance goes to 1 while running and back to 0; the fist never jumps more than the
lag's caps allow between frames; standing still again, the fist comes back to where it stood at the start (settled).
Prints the right fist's place (character space) along the way. Exit 0 = PASS.
"""
import argparse
import ctypes
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import amp_aim_preview as PV   # noqa: E402  (build, load)

FIST = 99


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--game", default=os.path.join(ROOT, "game"))
    ap.add_argument("--modkit", default=os.path.join(ROOT, "modkit", "models"))
    ap.add_argument("--pose")
    ap.add_argument("--out", default=os.path.join(ROOT, "work", "amp_aim_motion"))
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    if a.pose:
        os.environ["PS3_AMP_AIM_POSE"] = os.path.abspath(a.pose)
    sys.path.insert(0, a.modkit)
    import inf2models as T
    from inf2pack import GameFiles
    data = bytes(T.open_file(GameFiles(a.game), "cole_gold_amp").data)
    rig = data.find(b"ES03") - 0x30
    L = ctypes.CDLL(PV.build(a.out))
    L.aim_preview.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_uint32, ctypes.c_float, ctypes.c_int, ctypes.c_char_p]
    L.aim_set_motion.argtypes = [ctypes.c_int32, ctypes.c_float, ctypes.c_float, ctypes.c_float]
    L.aim_live_stance.restype = ctypes.c_float
    out = os.path.join(a.out, "frame.txt").encode()
    x = y = yaw = 0.0
    fail = []
    fists, stances = [], []
    n = int(4.5 * 60)
    for k in range(n):
        t = k / 60.0
        if 1.0 <= t < 3.0:
            yaw += 90.0 / 120
            x += 10.0 * math.cos(math.radians(yaw))
            y += 10.0 * math.sin(math.radians(yaw))
        L.aim_set_motion(k * 24, x, y, yaw)
        r = L.aim_preview(data, len(data), rig, 1.0, 0, out)
        if r != 1:
            fail.append("frame %d: not finite or no rig (%d)" % (k, r))
            break
        J = PV.load(out.decode())
        fists.append(J[FIST][1])
        stances.append(L.aim_live_stance())
        if k % 15 == 0:
            print("  t %.2f  stance %.2f  fist (%.1f %.1f %.1f)" % (t, stances[-1], *fists[-1]))
    if not fail:
        if max(stances[100:170]) < 0.99:
            fail.append("the stance never reached 1 while running (most %.2f)" % max(stances[100:170]))
        if stances[0] > 0.01 or stances[-1] > 0.01:
            fail.append("the stance is not 0 standing (%.2f at the start, %.2f at the end)" % (stances[0], stances[-1]))
        jump = max(PV.dist(fists[i], fists[i - 1]) for i in range(1, len(fists)))
        print("  biggest move of the fist between two frames: %.2f" % jump)
        if jump > 8.0:
            fail.append("the fist jumped %.1f units in one frame" % jump)
        back = PV.dist(fists[-1], fists[59])
        print("  standing again, the fist is %.2f from where it stood before running" % back)
        if back > 0.5:
            fail.append("not settled: %.2f away after 1.5 s standing" % back)
    for f in fail:
        print("  FAIL:", f)
    print("PASS" if not fail else "FAIL")
    return 1 if fail else 0


if __name__ == "__main__":
    sys.exit(main())
