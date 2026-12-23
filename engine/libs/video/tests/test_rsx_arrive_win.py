"""(city-keep) Build and run test_rsx_arrive on Windows (no game run, no GPU): PS3_PC_ARRIVE_AHEAD with the real write
tracker, with its limits of protect calls in a frame.

    python -B -I test_rsx_arrive_win.py [--out <dir>]
"""
import argparse, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_rsx_draw_delta_win as dw  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(HERE, *[".."] * 4, "work", "tmp", "rsx_arrive"))
    a = ap.parse_args()
    out = os.path.abspath(a.out)
    os.makedirs(out, exist_ok=True)
    exe = os.path.join(out, "test_rsx_arrive.exe")
    inc = ["-I" + os.path.join(dw.TK, i) for i in dw.INC]
    p = subprocess.run([dw.CLANG, "/nologo", "/std:c17", "/O2", "-MD", "-w", "-msse4.1", "-fno-strict-aliasing", "/DWIN32"] + inc +
                       ["/Fo" + out + "\\", "/Fe" + exe, os.path.join(HERE, "test_rsx_arrive.c"),
                        *[os.path.join(dw.TK, "libs", "video", n) for n in ("rsx_wtrack.c", "rsx_vertex_compact.c", "rsx_dispatch.c",
                                                                                    "rsx_vp_decompiler.c")], "/link", "kernel32.lib"],
                       env=dw.ENV, capture_output=True, text=True, cwd=out)
    if p.returncode:
        sys.exit("build failed:\n" + (p.stdout + p.stderr)[-4000:])
    rc = 0
    for lim in (None, "64", "0"):
        env = {k: v for k, v in os.environ.items() if not k.startswith("PS3RECOMP_WTRACK")}
        if lim is not None:
            env["PS3RECOMP_WTRACK_ARM_MAX"] = lim
        env["PS3_PC_ARRIVE_AHEAD"] = "1"
        r = subprocess.run([exe, lim or "256"], env=env, capture_output=True, text=True, timeout=120)
        print((r.stdout + r.stderr).strip())
        if r.returncode:
            print("  returned 0x%X" % (r.returncode & 0xFFFFFFFF))
        rc |= r.returncode
    sys.exit(1 if rc else 0)


if __name__ == "__main__":
    main()
