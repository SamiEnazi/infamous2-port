"""Build and run test_pc_shadow_sched and test_rsx_shadow_cache on Windows (a few seconds, no GPU, no game). Exit 0 =
all held.

    python -I test_pc_shadow_sched_win.py [--out <dir>]
"""
import argparse, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_rsx_draw_delta_win as dw  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(HERE, "..", "..", "..", "..", "work", "tmp", "pc_shadow_sched_test"))
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    bad = 0
    for name in ("test_pc_shadow_sched", "test_rsx_shadow_cache"):
        exe = os.path.join(a.out, name + ".exe")
        p = subprocess.run([dw.CLANG, "/nologo", "/O2", "-MD", "-W3", "/std:c17", "/clang:-fno-fast-math", "/Fo" + a.out + os.sep, "/Fe" + exe,
                            os.path.join(HERE, name + ".c")], env=dw.ENV, capture_output=True, text=True)
        if p.returncode: sys.exit("compile failed:\n" + (p.stdout + p.stderr)[-6000:])
        if p.stderr.strip(): print(p.stderr)
        print(name, flush=True)
        bad |= subprocess.run([exe]).returncode
    sys.exit(bad)


if __name__ == "__main__":
    main()
