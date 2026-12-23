"""(hitch20) Build and run test_vk_text_ahead on Windows (no game run, no GPU): the kept shader texts over every recipe the
port ships, made from the player's own shader file.

    python -I test_vk_text_ahead_win.py <all_shaders.xpps of your own copy> [--xrc <shaders.xrc>] [--out <dir>]
"""
import argparse, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_rsx_draw_delta_win as dw  # noqa: E402

EXTRA = [r"libs\video\rsx_tc.c"]   # what dw.ENGINE does not name yet


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("shaders")
    ap.add_argument("--xrc", default=os.path.normpath(os.path.join(dw.TK, "..", "assets", "pipelines", "shaders.xrc")))
    ap.add_argument("--out", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), *[".."] * 4, "work", "tmp", "rsx_vk_text_ahead"))
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    tk = dw.TK
    gl = next(d for d in (os.path.join(r, "deps", "glslang-install") for r in (os.path.join(tk, ".."), dw.ROOT, os.path.join(dw.ROOT, "..", ".."))) if os.path.isdir(d))
    vk = os.environ.get("PORT_VKHEADERS") or next(
        d for d in (os.path.join(r, "deps", "Vulkan-Headers", "include") for r in (os.path.join(tk, ".."), dw.ROOT, os.path.join(dw.ROOT, "..", "..")))
        if os.path.isdir(d))
    inc = ["-imsvc" + vk] + ["-I" + os.path.join(tk, i) for i in dw.INC] + ["-imsvc" + os.path.join(gl, "include")]
    base = ["/nologo", "-DPS3RECOMP_RSX_VULKAN", "/DWIN32", "/D_WINDOWS", "/O2", "/DNDEBUG", "-MD", "-w", "/Z7",
            "-fno-strict-aliasing", "/clang:-ffp-contract=off", "-msse4.1"]
    c = ["/std:c17", "/FI" + os.path.join(tk, r"runtime\platform\win32_posix_min.h")]
    stub = os.path.join(a.out, "engine_test_stubs.c")
    with open(stub, "w") as f:
        f.write("volatile unsigned g_gcm_xlate_gen = 1;\n" + dw.NO_GUEST)
    jobs = [(os.path.join(HERE, "test_vk_text_ahead.c"), c), (os.path.join(HERE, "delta_test_stubs.c"), c), (stub, c)]
    jobs += [(os.path.join(tk, s), c) for s in dw.ENGINE + EXTRA]
    jobs += [(os.path.join(tk, r"libs\video\rsx_shader_spirv.cpp"), ["-std:c++20", "/EHsc", "-DPS3RECOMP_HAVE_SPIRV_TRANSLATION"])]
    objs = dw.compile_all(jobs, base, inc, a.out)
    libs = [os.path.join(gl, "lib", n) for n in ("glslang.lib", "MachineIndependent.lib", "GenericCodeGen.lib",
                                                 "OSDependent.lib", "SPIRV.lib", "glslang-default-resource-limits.lib")]
    exe = os.path.join(a.out, "test_vk_text_ahead.exe")
    dw.link(exe, objs, libs + ["kernel32.lib", "user32.lib", "synchronization.lib", "advapi32.lib"])
    p = subprocess.run([exe, a.shaders, a.xrc], capture_output=True, text=True, timeout=600)
    print((p.stdout + p.stderr)[-20000:])
    sys.exit(p.returncode)


if __name__ == "__main__":
    main()
