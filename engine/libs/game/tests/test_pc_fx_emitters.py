"""Build and run test_pc_fx_emitters (no game, no GPU; some seconds). Exit 0 = every check passed.
    python -I test_pc_fx_emitters.py [--out <dir>]"""
import argparse, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
E = os.path.normpath(os.path.join(HERE, "..", "..", ".."))
ap = argparse.ArgumentParser()
ap.add_argument("--out", default=os.path.join(E, "..", "work", "tmp", "fx_emitters"))   # this worktree's own: %TEMP% is shared
a = ap.parse_args()
os.makedirs(a.out, exist_ok=True)
exe = os.path.join(a.out, "test_pc_fx_emitters.exe")
src = [os.path.join(HERE, "test_pc_fx_emitters.c")] + [os.path.join(E, *p.split("/")) for p in
       ("libs/video/pc_fx.c", "libs/video/pc_stats.c", "libs/spurs/native_jobs/job201_fx.c", "libs/spurs/native_jobs/job203.c")]
cc = ["clang", "--target=x86_64-w64-mingw32", "--sysroot=C:/mingw64", "-std=gnu17", "-O1", "-g", "-static", "-msse4.1", "-fno-strict-aliasing", "-ffp-contract=off",
      "-D_GNU_SOURCE", "-w", "-I", os.path.join(E, "include"), "-I", os.path.join(E, "libs", "spurs")]
r = subprocess.run(cc + src + ["-o", exe, "-lpthread", "-lm"], capture_output=True, text=True)
if r.returncode: sys.exit("build failed:\n" + (r.stdout + r.stderr)[-6000:])
r = subprocess.run([exe], capture_output=True, text=True, timeout=170)
print((r.stdout + r.stderr)[-9000:])
sys.exit(r.returncode)
