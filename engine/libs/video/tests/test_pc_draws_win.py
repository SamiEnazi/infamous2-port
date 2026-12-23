"""(pc_draws) Build and run test_pc_draws on Windows (no game, no GPU, seconds).

    python -I test_pc_draws_win.py [--out <dir>]
"""
import argparse, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_rsx_draw_delta_win as dw  # noqa: E402  (its environment and compiler)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(HERE, "..", "..", "..", "..", "work", "tmp", "pc_draws_test"))
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    flags = ["/nologo"] + ["-I" + os.path.join(dw.TK, i) for i in dw.INC] + [
        "/DWIN32", "/D_WINDOWS", "/O2", "/std:c17", "-MD", "/Z7", "/W3", "-msse4.1", "-Wno-deprecated-declarations",
        "/FI" + os.path.join(dw.TK, r"runtime\platform\win32_posix_min.h")]
    objs = []
    for s in (os.path.join(HERE, "test_pc_draws.c"), os.path.join(HERE, "..", "pc_draws.c")):
        o = os.path.join(a.out, os.path.basename(s) + ".obj")
        p = subprocess.run([dw.CLANG] + flags + ["/Fo" + o, "-c", "--", s], env=dw.ENV, capture_output=True, text=True)
        if p.returncode:
            sys.exit("compile failed: %s\n%s" % (s, (p.stdout + p.stderr)[-3000:]))
        objs.append(o)
    exe = os.path.join(a.out, "test_pc_draws.exe")
    p = subprocess.run([dw.LLD, "/nologo", "/DEBUG", "/OUT:" + exe] + objs + ["kernel32.lib"], env=dw.ENV,
                       capture_output=True, text=True)
    if p.returncode:
        sys.exit("link failed:\n" + (p.stdout + p.stderr)[-3000:])
    p = subprocess.run([exe], capture_output=True, text=True, timeout=300)
    print((p.stdout + p.stderr)[-8000:])
    sys.exit(p.returncode)


if __name__ == "__main__":
    main()
