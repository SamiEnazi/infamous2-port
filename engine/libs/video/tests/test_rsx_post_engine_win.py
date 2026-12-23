"""Build and run test_rsx_post_engine on Windows (no game, no GPU).

    python -I test_rsx_post_engine_win.py [--out <dir>] [--seeds N]

Builds the test with clang-cl against this toolkit's draw engine (as test_rsx_draw_delta_win.py does, with
RSX_POST_TEST) and runs it per seed with PS3_PC_POST on and off, with and without the engine's draw reuse.
Exit 0 = every run passed.
"""
import argparse, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_rsx_draw_delta_win as dw  # noqa: E402  (its environment, compiler and engine source list)


def build(tk, out_dir, name):
    obj = os.path.join(out_dir, name + "_obj")
    os.makedirs(obj, exist_ok=True)
    flags = ["/nologo", "-DPS3RECOMP_RSX_VULKAN", "-DRSX_POST_TEST"] + ["-I" + os.path.join(tk, i) for i in dw.INC] + [
        "/DWIN32", "/D_WINDOWS", "/O2", "/DNDEBUG", "/std:c17", "-MD", "/Z7", "-w", "-fno-strict-aliasing",
        "/clang:-ffp-contract=off", "-msse4.1", "/FI" + os.path.join(tk, r"runtime\platform\win32_posix_min.h")]
    srcs = [os.path.join(HERE, "test_rsx_post_engine.c"), os.path.join(HERE, "delta_test_stubs.c")] + \
           [os.path.join(tk, s) for s in dw.ENGINE]
    objs = []
    for s in srcs:
        o = os.path.join(obj, os.path.basename(s) + ".obj")
        p = subprocess.run([dw.CLANG] + flags + ["/Fo" + o, "-c", "--", s], env=dw.ENV, capture_output=True, text=True)
        if p.returncode:
            sys.exit("compile failed: %s\n%s" % (s, (p.stdout + p.stderr)[-3000:]))
        objs.append(o)
    exe = os.path.join(out_dir, name + ".exe")
    p = subprocess.run([dw.LLD, "/nologo", "/DEBUG", "/OUT:" + exe] + objs +
                       ["kernel32.lib", "user32.lib", "synchronization.lib", "advapi32.lib"],
                       env=dw.ENV, capture_output=True, text=True)
    if p.returncode:
        sys.exit("link failed:\n" + (p.stdout + p.stderr)[-3000:])
    return exe


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(os.path.dirname(dw.TK), "work", "tmp", "post_engine"))
    ap.add_argument("--seeds", type=int, default=4)
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    exe = build(dw.TK, a.out, "test_rsx_post_engine")
    bad = 0
    for extra in ({}, {"PS3RECOMP_ENG_DELTA": "0"}, {"PS3_PC_POST": "0"}):
        for seed in range(1, a.seeds + 1):
            env = {k: v for k, v in os.environ.items() if not k.startswith(("PS3_PC_", "PS3_POST_", "PS3_FX_", "PS3RECOMP_"))}
            env.update({"PS3RECOMP_FX_RES": "full", "PS3_PC_FX": "high", "PS3RECOMP_WTRACK": "0", "PS3_TEX_RESIDENT": "0"})
            env.update(extra)
            p = subprocess.run([exe, str(seed)], env=env, capture_output=True, text=True, timeout=600)
            out = p.stdout + p.stderr
            lines = [l for l in out.splitlines() if l.startswith(("[FAIL]", "seed run"))]
            print("%-32s seed %d  exit %d" % (extra or "as shipped", seed, p.returncode))
            for l in lines[:14]:
                print("   ", l)
            bad |= p.returncode != 0
    print("ALL PASSED" if not bad else "FAILED")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
