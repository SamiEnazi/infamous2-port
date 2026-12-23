#!/usr/bin/env python3
"""Builds and runs the host tests of what moves in the world at 30, 60, 120 and 300 frames a second (no game, no build of the port).

    python tests/world_rates/run_tests.py --port <a port's directory> [--out <dir>]

--port: its recompiled/ gives ppu_recomp.h (any lift). CLANG: the compiler's directory; MINGW_SYSROOT: C:/mingw64 when not set (Windows)."""
import argparse, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--port", required=True)
    p.add_argument("--out", default=os.path.join(ROOT, "work", "tmp", "world_rates_tests"))
    a = p.parse_args()
    os.makedirs(a.out, exist_ok=True)
    windows = os.name == "nt"
    cc, cxx = (os.path.join(os.environ.get("CLANG", ""), x) for x in ("clang", "clang++"))
    base = (["--target=x86_64-w64-mingw32", "--sysroot=" + os.environ.get("MINGW_SYSROOT", "C:/mingw64")] if windows else []) + ["-O2", "-march=x86-64-v2"]
    link = (["-static"] if windows else []) + ["-lpthread", "-lm"] + (["-lsynchronization"] if windows else [])
    engine = os.path.join(ROOT, "engine")
    inc = ["-I" + os.path.join(a.port, "recompiled")] + ["-I" + os.path.join(engine, *d) for d in (("include",), ("runtime", "ppu"), ("runtime", "memory"), ("runtime", "platform"))]

    def c_object(source, name):
        o = os.path.join(a.out, name + ".o")
        subprocess.run([cc] + base + ["-c", "-std=gnu17", "-Wno-unused-function"] + inc + [source, "-o", o], check=True)
        return o

    failed = 0
    for t in ("springs", "throw"):
        exe = os.path.join(a.out, t + (".exe" if windows else ""))
        try:
            if t == "springs":
                parts = [c_object(os.path.join(HERE, "tail_chain.c"), "tail_chain")]
            else:
                parts = ["-DPS3_GAME_MODULE=0"] + inc + [os.path.join(ROOT, "natives", "main", "pc_physics_%s.cpp" % n) for n in ("step", "islands", "solver", "pile", "clock")]
                parts.append(c_object(os.path.join(engine, "libs", "video", "pc_stats.c"), "pc_stats"))
            subprocess.run([cxx] + base + ["-std=c++20", os.path.join(HERE, "test_%s.cpp" % t)] + parts + ["-o", exe] + link, check=True)
            failed |= subprocess.run([exe], timeout=600).returncode
        except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as e:
            print(str(e)[:300])
            failed = 1
        sys.stdout.flush()
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
