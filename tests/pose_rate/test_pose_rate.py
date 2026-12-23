"""The poses in their own turns without the game: builds pose_rate_test.c (which holds engine/libs/game/inf2_pose_rate.c itself)
and steps_test.cpp (natives/main/steps_passed.h: every footstep once at any rate) for this machine and runs them. Seconds; no game, no lift, no guest files.

    python -I tests/pose_rate/test_pose_rate.py [--cc <compiler>]"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ENGINE = os.path.join(os.path.dirname(os.path.dirname(HERE)), "engine")
ap = argparse.ArgumentParser()
ap.add_argument("--cc", default=shutil.which("gcc") or shutil.which("clang") or "cc")
ap.add_argument("--cxx", default=shutil.which("g++") or shutil.which("clang++") or "c++")
args = ap.parse_args()
WORK = os.path.join(os.path.dirname(ENGINE), "work", "tmp")          # (this tree's own: several trees run their tests at once)
os.makedirs(WORK, exist_ok=True)
with tempfile.TemporaryDirectory(dir=WORK) as tmp:
    os.environ["TMP"] = os.environ["TEMP"] = os.environ["TMPDIR"] = tmp          # (the compiler's own files too)
    exe = os.path.join(tmp, "pose_rate_test" + (".exe" if os.name == "nt" else ""))
    subprocess.run([args.cc, "-std=gnu17", "-O2", "-msse4.1", "-Wall", "-I" + os.path.join(ENGINE, "include"), "-I" + ENGINE,
                    os.path.join(HERE, "pose_rate_test.c"), os.path.join(ENGINE, "libs", "video", "pc_stats.c"), "-o", exe] + ([] if os.name == "nt" else ["-lm"]), check=True)
    env = {k: v for k, v in os.environ.items() if not k.startswith("PS3_")}
    bad = subprocess.run([exe], env=env, timeout=120).returncode
    exe = os.path.join(tmp, "steps_test" + (".exe" if os.name == "nt" else ""))
    subprocess.run([args.cxx, "-std=c++20", "-O2", "-Wall", os.path.join(HERE, "steps_test.cpp"), "-o", exe], check=True)
    sys.exit(bad | subprocess.run([exe], env=env, timeout=120).returncode)
