"""(city) Build and run test_pc_city_cull on Windows (no game, no window): the draw lists and the CPU culler on the
host, then the shaders on the PC's own GPU against the whole city drawn without culling.

    python -I test_pc_city_cull_win.py [--out <dir>] [--no-gpu | --gpu-only]
"""
import argparse, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_rsx_draw_delta_win as dw  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.normpath(os.path.join(dw.TK, "..", "work", "tmp", "pc_city_cull_test")))
    ap.add_argument("--no-gpu", action="store_true")
    ap.add_argument("--gpu-only", action="store_true", help="only the run where the GPU culls")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    tk = dw.TK
    deps = next(d for d in (os.path.join(r, "deps") for r in (os.path.join(tk, ".."), dw.ROOT, os.path.join(dw.ROOT, "..", "..")))
                if os.path.isdir(os.path.join(d, "glslang-install")))
    gl = os.path.join(deps, "glslang-install")
    vk = os.path.join(deps, "Vulkan-Headers", "include")
    inc = ["-I" + os.path.join(tk, i) for i in dw.INC] + ["-imsvc" + os.path.join(gl, "include"), "-imsvc" + vk]
    base = ["/nologo", "/DWIN32", "/D_WINDOWS", "/D_CRT_SECURE_NO_WARNINGS", "/O2", "/DNDEBUG", "-MD", "/Z7", "-DPS3RECOMP_RSX_VULKAN"]
    jobs = [(os.path.join(HERE, "test_pc_city_cull.c"), ["/std:c17", "-w"]),
            (os.path.join(tk, r"libs\video\pc_city_cull.c"), ["/std:c17", "/W4", "-Wno-unused-function"]),
            (os.path.join(tk, r"libs\video\rsx_shader_spirv.cpp"), ["-std:c++20", "/EHsc", "-w", "-DPS3RECOMP_HAVE_SPIRV_TRANSLATION"])]
    objs = []
    for src, extra in jobs:
        o = os.path.join(a.out, os.path.basename(src) + ".obj")
        p = subprocess.run([dw.CLANG] + base + extra + inc + ["/Fo" + o, "-c", "--", src], env=dw.ENV, capture_output=True, text=True)
        if p.returncode:
            sys.exit("compile failed: %s\n%s" % (src, (p.stdout + p.stderr)[-4000:]))
        if (p.stdout + p.stderr).strip():
            print((p.stdout + p.stderr)[-4000:])
        objs.append(o)
    libs = [os.path.join(gl, "lib", n) for n in ("glslang.lib", "MachineIndependent.lib", "GenericCodeGen.lib",
                                                 "OSDependent.lib", "SPIRV.lib", "glslang-default-resource-limits.lib")]
    exe = os.path.join(a.out, "test_pc_city_cull.exe")
    p = subprocess.run([dw.LLD, "/nologo", "/DEBUG", "/OUT:" + exe] + objs + libs + ["kernel32.lib"], env=dw.ENV, capture_output=True, text=True)
    if p.returncode:
        sys.exit("link failed:\n" + (p.stdout + p.stderr)[-3000:])
    runs = [("host", {"TEST_NO_GPU": "1"}), ("host, the lists from what moved", {"TEST_NO_GPU": "1", "PS3_PC_CITY_LISTS": "2"}), ("the GPU culls, count from the GPU", {}), ("no draw_indirect_count", {"TEST_NO_COUNT": "1"}),
            ("the CPU culls, multi-draw", {"PS3_PC_CITY_CULL": "1"}), ("the CPU culls, one call per object", {"TEST_NO_MDI": "1"})]
    if a.gpu_only:
        runs = runs[2:3]
    if a.no_gpu:
        runs = runs[:2]
    bad = 0
    for name, env in runs:
        p = subprocess.run([exe], env=dict(os.environ, **env), capture_output=True, text=True, timeout=300)
        print("== %s: exit %d\n%s" % (name, p.returncode, p.stdout[-4000:] + p.stderr[-2500:]))
        bad += p.returncode != 0
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
