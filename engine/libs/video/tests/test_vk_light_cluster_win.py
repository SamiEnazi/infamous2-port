"""Build and run test_vk_light_cluster on Windows: the clustered light pass against the original one, headless (a few
seconds on the GPU, no game). Exit 0 = the same bytes (knobs at 0) and within the allowed steps (default knobs).

    python -I test_vk_light_cluster_win.py [--out <dir>]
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


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(HERE, "..", "..", "..", "..", "work", "tmp", "rsx_vk_light_cluster_test"))
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    tk, dp = dw.TK, deps()
    gl = os.path.join(dp, "glslang-install")
    inc = ["-I" + os.path.join(tk, i) for i in dw.INC] + ["-imsvc" + os.path.join(gl, "include"),
                                                          "-imsvc" + os.path.join(dp, "Vulkan-Headers", "include")]
    base = ["/nologo", "/DWIN32", "/D_WINDOWS", "/O2", "/DNDEBUG", "-MD", "-w", "/Z7", "-msse4.1", "/clang:-fno-fast-math"]
    jobs = [(os.path.join(HERE, "test_vk_light_cluster.c"), ["/std:c17"]),
            (os.path.join(tk, r"libs\video\pc_light_shadow.c"), ["/std:c17"]),
            (os.path.join(tk, r"libs\video\rsx_shader_spirv.cpp"), ["-std:c++20", "/EHsc", "-DPS3RECOMP_HAVE_SPIRV_TRANSLATION"])]
    objs = []
    for src, extra in jobs:
        o = os.path.join(a.out, os.path.basename(src) + ".obj")
        p = subprocess.run([dw.CLANG] + base + extra + inc + ["/Fo" + o, "-c", "--", src], env=dw.ENV, capture_output=True, text=True)
        if p.returncode: sys.exit("compile failed: %s\n%s" % (src, (p.stdout + p.stderr)[-6000:]))
        objs.append(o)
    libs = [os.path.join(gl, "lib", n) for n in ("glslang.lib", "MachineIndependent.lib", "GenericCodeGen.lib", "OSDependent.lib",
                                                 "SPIRV.lib", "glslang-default-resource-limits.lib")]
    exe = os.path.join(a.out, "test_vk_light_cluster.exe")
    p = subprocess.run([dw.LLD, "/nologo", "/DEBUG", "/OUT:" + exe] + objs + libs + ["kernel32.lib"], env=dw.ENV, capture_output=True, text=True)
    if p.returncode: sys.exit("link failed:\n" + (p.stdout + p.stderr)[-3000:])
    p = subprocess.run([exe], capture_output=True, text=True, timeout=300)
    print((p.stdout + p.stderr)[-20000:])
    sys.exit(p.returncode)


if __name__ == "__main__":
    main()
