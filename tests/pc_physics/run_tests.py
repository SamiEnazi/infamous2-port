#!/usr/bin/env python3
"""Builds and runs the host tests of the PC physics (no game, no build of the port).

    python tests/pc_physics/run_tests.py --port <a port's directory> [--out <dir>] [--src <tree>] [solver batch clock world table ...]

--port: its recompiled/ gives ppu_recomp.h (any lift). --src: the tree natives/ and engine/ are taken from (default: this one).
CLANG: the compiler's directory; MINGW_SYSROOT: C:/mingw64 when not set (Windows)."""
import argparse, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ALL = ("solver", "batch", "clock", "world", "table")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--port", required=True)
    p.add_argument("--src", default=os.path.dirname(os.path.dirname(HERE)))
    p.add_argument("--out")
    p.add_argument("tests", nargs="*", default=list(ALL))
    a = p.parse_args()
    out = a.out or os.path.join(a.src, "work", "tmp", "pc_physics_tests")
    os.makedirs(out, exist_ok=True)
    windows = os.name == "nt"
    cc, cxx = (os.path.join(os.environ.get("CLANG", ""), x) for x in ("clang", "clang++"))
    base = ["--target=x86_64-w64-mingw32", "--sysroot=" + os.environ.get("MINGW_SYSROOT", "C:/mingw64")] if windows else []
    link = (["-static"] if windows else []) + ["-lpthread", "-lm"] + (["-lsynchronization"] if windows else [])
    engine, here = os.path.join(a.src, "engine"), os.path.join(a.src, "tests", "pc_physics")
    inc = ["-I" + os.path.join(a.port, "recompiled")] + ["-I" + os.path.join(engine, *d) for d in (("include",), ("runtime", "ppu"), ("runtime", "memory"), ("runtime", "platform"))]
    cpp = ["-O2", "-std=c++20", "-march=x86-64-v2", "-DPS3_GAME_MODULE=0"]
    phys = lambda *names: [os.path.join(a.src, "natives", "main", "pc_physics_%s.cpp" % n) for n in names]

    def c_object(source, name):
        o = os.path.join(out, name + ".o")
        subprocess.run([cc] + base + ["-c", "-std=gnu17", "-O2", "-msse4.1"] + inc + [source, "-o", o], check=True)
        return o

    failed = []
    for t in a.tests:
        exe, source = os.path.join(out, t + (".exe" if windows else "")), os.path.join(here, "test_%s.cpp" % t)
        try:
            if t in ("solver", "batch", "table"):
                parts = [source]
            else:
                parts = [source, c_object(os.path.join(engine, "libs", "video", "pc_stats.c"), "pc_stats")]
                parts += phys("clock") + [c_object(os.path.join(here, "clock_world.c"), "clock_world")] if t == "clock" else phys("step", "islands", "solver", "pile", "clock")
            subprocess.run([cxx] + base + cpp + inc + parts + ["-o", exe] + link, check=True)
            with open(os.path.join(out, t + ".txt"), "w") as f:
                code = subprocess.run([exe], stdout=f, stderr=subprocess.STDOUT, timeout=900).returncode
            with open(os.path.join(out, t + ".txt"), errors="replace") as f:
                last = f.read().strip().splitlines()[-1:]
        except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as e:
            code, last = 1, [str(e)[:200]]
        print("%-8s %s  %s" % (t, "ok  " if not code else "FAIL", last[0] if last else ""), flush=True)
        if code:
            failed.append(t)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
