"""Build and run test_pc_jpeg on Windows, with AddressSanitizer (seconds; no game, no GPU).

    python -I test_pc_jpeg_win.py [--out <dir>] [--no-asan]
"""
import argparse, glob, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_rsx_draw_delta_win as dw  # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument("--out", default=os.path.normpath(os.path.join(HERE, *[".."] * 4, "work", "tmp", "pc_jpeg_test")))
ap.add_argument("--no-asan", action="store_true")
a = ap.parse_args()
os.makedirs(a.out, exist_ok=True)
exe = os.path.join(a.out, "test_pc_jpeg.exe")
p = subprocess.run([dw.CLANG, "/nologo", "/DWIN32", "/D_CRT_SECURE_NO_WARNINGS", "/O2", "/std:c17", "/Z7", "/W4"] +
                   ([] if a.no_asan else ["-fsanitize=address", "-MD"]) +
                   ["-I" + os.path.join(dw.TK, "libs", i) for i in ("codec", "video")] +
                   ["/Fe" + exe, "/Fo" + a.out + os.sep, "-fuse-ld=lld", "--", os.path.join(HERE, "test_pc_jpeg.c")],
                   env=dw.ENV, capture_output=True, text=True)
out = [l for l in (p.stdout + p.stderr).splitlines()]
if p.returncode or any("pc_jpeg" in l and "warning" in l for l in out):
    print("\n".join(out)[-5000:])
if p.returncode:
    sys.exit("build failed")
env = dict(dw.ENV)
for d in glob.glob(os.path.join(os.path.dirname(os.path.dirname(dw.CLANG)), "lib", "clang", "*", "lib", "windows")):
    env["PATH"] = d + os.pathsep + env.get("PATH", "")      # AddressSanitizer's DLL
sys.exit(subprocess.run([exe], env=env).returncode)
