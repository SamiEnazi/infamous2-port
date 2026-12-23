"""Build and run test_pc_arcs and test_pc_trails on Windows: the evaluators of lightning arcs, trails and streaks against the
jobs 217, 205 and 207 and the compute pass against the evaluators; test_inf2_arcs and test_inf2_trails: the game's side of both on
fake guest memory; headless (a few seconds, no game); then test_pc_arcs_draw, a record through the draw engine. Exit 0 = all
checks hold.

    python -I test_pc_arcs_win.py [--out <dir>]
"""
import argparse, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_rsx_draw_delta_win as dw  # noqa: E402


def deps():
    d = dw.TK
    for _ in range(6):
        d = os.path.dirname(d)
        if os.path.isdir(os.path.join(d, "deps", "glslang-install")): return os.path.join(d, "deps")
    sys.exit("deps/glslang-install not found")


def draw_test(out):
    """test_pc_arcs_draw: the draw engine with test_rsx_draw_engine.c's stub backend."""
    tk = dw.TK
    flags = ["/nologo", "-DPS3RECOMP_RSX_VULKAN"] + ["-I" + os.path.join(tk, i) for i in dw.INC] + [
        "/DWIN32", "/D_WINDOWS", "/O2", "/DNDEBUG", "/std:c17", "-MD", "/Z7", "-w", "-fno-strict-aliasing",
        "/clang:-ffp-contract=off", "-msse4.1", "/FI" + os.path.join(tk, r"runtime\platform\win32_posix_min.h")]

    def cc(src):
        o = os.path.join(out, "draw_" + os.path.basename(src) + ".obj")
        p = subprocess.run([dw.CLANG] + dw.lang(flags, src) + ["/Fo" + o, "-c", "--", src], env=dw.ENV, capture_output=True, text=True)
        if p.returncode: sys.exit("compile failed: %s\n%s" % (src, (p.stdout + p.stderr)[-4000:]))
        return o
    xl = os.path.join(out, "engine_test_stubs.c")
    with open(xl, "w") as f:
        f.write("volatile unsigned g_gcm_xlate_gen = 1;\n")
    objs = [cc(s) for s in [os.path.join(HERE, "test_pc_arcs_draw.c"), os.path.join(HERE, "delta_test_stubs.c"), xl] + [os.path.join(tk, s) for s in dw.ENGINE]]
    exe = dw.link(os.path.join(out, "test_pc_arcs_draw.exe"), objs, ["kernel32.lib", "user32.lib", "synchronization.lib", "advapi32.lib"])
    p = subprocess.run([exe], capture_output=True, text=True, timeout=120)
    print((p.stdout + p.stderr)[-6000:])
    return p.returncode


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), *[".."] * 4, "work", "tmp", "pc_arcs_test")))
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    tk, dp = dw.TK, deps()
    gl = os.path.join(dp, "glslang-install")
    inc = ["-I" + os.path.join(tk, i) for i in dw.INC] + ["-imsvc" + os.path.join(gl, "include"),
                                                          "-imsvc" + os.path.join(dp, "Vulkan-Headers", "include")]
    base = ["/nologo", "/DWIN32", "/D_WINDOWS", "/O2", "/DNDEBUG", "-MD", "-w", "/Z7", "-msse4.1", "/clang:-fno-fast-math"]
    def cc(src, extra):
        o = os.path.join(a.out, os.path.basename(src) + ".obj")
        p = subprocess.run([dw.CLANG] + base + extra + inc + ["/Fo" + o, "-c", "--", src], env=dw.ENV, capture_output=True, text=True)
        if p.returncode: sys.exit("compile failed: %s\n%s" % (src, (p.stdout + p.stderr)[-6000:]))
        return o
    shared = [cc(os.path.join(tk, r"libs\video\pc_arcs.cpp"), ["-std:c++20", "/EHsc"]),
              cc(os.path.join(tk, r"libs\video\rsx_shader_spirv.cpp"), ["-std:c++20", "/EHsc", "-DPS3RECOMP_HAVE_SPIRV_TRANSLATION"])]
    libs = [os.path.join(gl, "lib", n) for n in ("glslang.lib", "MachineIndependent.lib", "GenericCodeGen.lib", "OSDependent.lib",
                                                 "SPIRV.lib", "glslang-default-resource-limits.lib")]
    bad = 0
    game = os.path.join(tk, "libs", "game", "tests")
    for where, name in ((HERE, "test_pc_arcs"), (HERE, "test_pc_trails"), (game, "test_inf2_arcs"), (game, "test_inf2_trails")):
        exe = os.path.join(a.out, name + ".exe")
        p = subprocess.run([dw.LLD, "/nologo", "/DEBUG", "/OUT:" + exe, cc(os.path.join(where, name + ".c"), ["/std:c17", "-D_CRT_SECURE_NO_WARNINGS"])] + shared + libs + ["kernel32.lib"],
                           env=dw.ENV, capture_output=True, text=True)
        if p.returncode: sys.exit("link failed:\n" + (p.stdout + p.stderr)[-3000:])
        p = subprocess.run([exe], capture_output=True, text=True, timeout=300)
        print((p.stdout + p.stderr)[-20000:])
        bad |= p.returncode
    sys.exit(bad | draw_test(a.out))


if __name__ == "__main__":
    main()
