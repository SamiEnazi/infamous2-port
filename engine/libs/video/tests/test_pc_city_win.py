"""(city) Build and run test_pc_city on Windows: the registry and its source reader, no game and no GPU (seconds).

    python -I test_pc_city_win.py [--out <dir>] [--image <guest image> ...]
"""
import argparse, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_rsx_draw_delta_win as dw  # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument("--out", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), *[".."] * 4, "work", "tmp", "pc_city_test"))
ap.add_argument("--image", nargs="*", default=[])
a = ap.parse_args()
os.makedirs(a.out, exist_ok=True)
exe = os.path.join(a.out, "test_pc_city.exe")
src = [os.path.join(HERE, "test_pc_city.c")] + [os.path.join(dw.TK, "libs", "video", n) for n in ("pc_city.c", "pc_city_cull.c", "pc_city_src.c", "rsx_fp_decompiler.c")]
p = subprocess.run([dw.CLANG, "/nologo", "/DWIN32", "/D_CRT_SECURE_NO_WARNINGS", "/DCITY_TEST", "/O2", "/std:c17", "-MD", "/Z7", "/W4", "-Wno-unused-parameter",
                    "-msse4.1", "/clang:-ffp-contract=off"] + ["-I" + os.path.join(dw.TK, i) for i in dw.INC] +
                   ["/Fe" + exe, "/Fo" + a.out + os.sep, "-fuse-ld=lld", "--"] + src, env=dw.ENV, capture_output=True, text=True)
if (p.stdout + p.stderr).strip():
    print((p.stdout + p.stderr)[-5000:])
if p.returncode:
    sys.exit("build failed")
bad = 0
for keep in "0", "1", "2":       # PS3_PC_CITY_KEEP
    r = subprocess.run([exe] + (["--image"] + a.image if a.image else []), capture_output=True, text=True, timeout=300, env=dict(os.environ, PS3_PC_CITY_KEEP=keep))
    print("PS3_PC_CITY_KEEP=%s: exit %d\n%s%s" % (keep, r.returncode, r.stdout[-6000:], r.stderr[-1500:]))       # (its own words first: the city's log is long)
    bad |= r.returncode
for keep in "0", "1", "2":       # PS3_PC_CITY_LISTS: the draw lists made from what moved, against whole ones
    r = subprocess.run([exe] + (["--image"] + a.image if a.image else []), capture_output=True, text=True, timeout=300, env=dict(os.environ, PS3_PC_CITY_KEEP=keep, PS3_PC_CITY_LISTS="1"))
    print("the lists from what moved, PS3_PC_CITY_KEEP=%s: exit %d\n%s" % (keep, r.returncode, r.stdout[-4000:]))
    bad |= r.returncode
for keep in "0", "1", "2":
    r = subprocess.run([exe, "--no-memory"], capture_output=True, text=True, timeout=300, env=dict(os.environ, PS3_PC_CITY_KEEP=keep))
    print("no memory when an object leaves, PS3_PC_CITY_KEEP=%s: exit %d\n%s" % (keep, r.returncode, r.stdout[-4000:]))
    bad |= r.returncode
r = subprocess.run([exe, "--small"], capture_output=True, text=True, timeout=300, env=dict(os.environ, PS3_PC_CITY_KEEP="2"))
print("a small card\n" + r.stdout[-4000:])
bad |= r.returncode
sys.exit(bad)
