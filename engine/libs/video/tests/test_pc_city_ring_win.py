"""(city) Build and run test_pc_city_ring on Windows: the ring between the city's worker and the presenting thread, two real
threads, no game and no GPU (seconds). Each fault that was found there is put back once: the test has to fail with it.

    python -I test_pc_city_ring_win.py [--out <dir>] [--rounds <n>]
"""
import argparse, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_rsx_draw_delta_win as dw  # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument("--out", default=os.path.normpath(os.path.join(HERE, *[".."] * 4, "work", "tmp", "pc_city_ring_test")))
ap.add_argument("--rounds", default="4000")
a = ap.parse_args()
os.makedirs(a.out, exist_ok=True)
exe = os.path.join(a.out, "test_pc_city_ring.exe")
p = subprocess.run([dw.CLANG, "/nologo", "/DWIN32", "/D_CRT_SECURE_NO_WARNINGS", "/O2", "/std:c17", "-MD", "/Z7", "/W4", "-Wno-unused-parameter", "-msse4.1"] +
                   ["-I" + os.path.join(dw.TK, i) for i in dw.INC] + ["-I" + os.path.join(dw.TK, "libs", "video")] +
                   ["/Fe" + exe, "/Fo" + a.out + os.sep, "-fuse-ld=lld", "--", os.path.join(HERE, "test_pc_city_ring.c")],
                   env=dw.ENV, capture_output=True, text=True)
if (p.stdout + p.stderr).strip():
    print((p.stdout + p.stderr)[-5000:])
if p.returncode:
    sys.exit("build failed")
bad = 0
r = subprocess.run([exe, a.rounds], capture_output=True, text=True, timeout=600)
print(r.stdout + r.stderr)
bad += r.returncode != 0
for old in "write", "mark":
    r = subprocess.run([exe, "--old", old, a.rounds], capture_output=True, text=True, timeout=600)
    last = ((r.stdout + r.stderr).strip().splitlines() or [""])[-1]
    print("%s with the old %s: %s" % ("[PASS] it fails" if r.returncode else "[FAIL] it does not fail", old, last))
    bad += r.returncode == 0
sys.exit(1 if bad else 0)
