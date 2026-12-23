"""The world clock without the game: builds worldclock_test.c (which holds engine/libs/game/inf2_worldclock.c itself) for this
machine and runs it, with the clock on and off. Seconds; no game, no lift, no guest files.

    python -I tests/worldclock/test_worldclock.py [--cc <compiler>]

Exit 0 = every tier runs at its rate at 20..500 fps, each object's steps add up to the time that went by, the load is even,
nothing starves, and the rest of the list in worldclock_test.c holds."""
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
args = ap.parse_args()
bad = 0
with tempfile.TemporaryDirectory() as tmp:
    exe = os.path.join(tmp, "worldclock_test" + (".exe" if os.name == "nt" else ""))
    subprocess.run([args.cc, "-std=gnu17", "-O2", "-msse4.1", "-Wall", "-I" + os.path.join(ENGINE, "include"), "-I" + ENGINE,
                    os.path.join(HERE, "worldclock_test.c"), os.path.join(ENGINE, "libs", "video", "pc_stats.c"), "-o", exe, "-lpthread", "-lm"], check=True)
    for on, even, cars in (("1", "1", "1"), ("1", "0", "1"), ("1", "1", "0"), ("0", "1", "1")):
        env = {k: v for k, v in os.environ.items() if not k.startswith(("PS3_PC_WORLDCLOCK", "PS3_FAR_WORK"))}
        bad |= subprocess.run([exe], env=dict(env, PS3_PC_WORLDCLOCK=on, PS3_PC_WORLDCLOCK_EVEN=even, PS3_PC_WORLDCLOCK_CARS=cars), timeout=300).returncode
sys.exit(1 if bad else 0)
