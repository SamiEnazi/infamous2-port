"""(city) Build and run test_pc_city_vk on Windows: the Vulkan backend and the draw engine without the game, headless, on
the PC's own GPU: the city's picture against the old path's.

    python -I test_pc_city_vk_win.py [--out <dir>] [--only <run>] [--no-build] [--log]
"""
import argparse, os, shutil, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_rsx_draw_delta_win as dw  # noqa: E402

RUNS = [("one texture table", {}), ("a texture set per material", {"PS3_VK_BINDLESS": "0"}),
        ("the backend on its own thread", {"PS3RECOMP_VK_BT": "1"}), ("the CPU culls", {"PS3_PC_CITY_CULL": "1"}),
        ("back faces not drawn, depth first", {"TEST_CULLFACE": "1"}), ("depth first off", {"PS3_PC_CITY_ZFIRST": "0", "TEST_CULLFACE": "1"}),
        ("nothing is kept", {"PS3_PC_CITY_KEEP": "0"}), ("new materials are learned from their files", {"PS3_PC_CITY_KEEP": "2"}),
        ("the city's own list of pipelines, as before PS3_VK_CITY_TITLE", {"PS3_VK_CITY_TITLE": "0"}),
        ("a second session: its pipelines are made ahead", {"PS3_VK_CITY_TITLE": "0", "TEST_AGAIN": "1"}),
        ("MSAA 2x", {"PS3RECOMP_MSAA": "2", "PS3_PC_CITY_MSAA": "1"}),
        ("MSAA 4x, back faces not drawn, depth first", {"PS3RECOMP_MSAA": "4", "PS3_PC_CITY_MSAA": "1", "TEST_CULLFACE": "1"}),
        ("MSAA 2x, on its own thread", {"PS3RECOMP_MSAA": "2", "PS3_PC_CITY_MSAA": "1", "PS3RECOMP_VK_BT": "1"})]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.normpath(os.path.join(dw.TK, "..", "work", "tmp", "pc_city_vk_test")))
    ap.add_argument("--only", type=int)
    ap.add_argument("--no-build", action="store_true")
    ap.add_argument("--build-only", action="store_true", help="no GPU is used")
    ap.add_argument("--log", action="store_true", help="the backend's own lines too")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    tk = dw.TK
    deps = next(d for d in (os.path.join(r, "deps") for r in (os.path.join(tk, ".."), dw.ROOT, os.path.join(dw.ROOT, "..", "..")))
                if os.path.isdir(os.path.join(d, "glslang-install")))
    gl, sdl = os.path.join(deps, "glslang-install"), os.path.join(deps, "SDL3-3.4.22")
    exe = os.path.join(a.out, "test_pc_city_vk.exe")
    if not a.no_build:
        inc = ["-I" + os.path.join(tk, i) for i in dw.INC] + ["-imsvc" + os.path.join(gl, "include"), "-imsvc" + os.path.join(sdl, "include"),
                                                              "-imsvc" + os.path.join(deps, "Vulkan-Headers", "include")]
        base = ["/nologo", "-DPS3RECOMP_RSX_VULKAN", "/DWIN32", "/D_WINDOWS", "/D_CRT_SECURE_NO_WARNINGS", "/O2", "/DNDEBUG", "-MD", "-w", "/Z7",
                "-fno-strict-aliasing", "/clang:-ffp-contract=off", "-msse4.1", "-DPS3RECOMP_HAVE_SPIRV_TRANSLATION"]
        c = ["/std:c17", "/FI" + os.path.join(tk, r"runtime\platform\win32_posix_min.h")]
        jobs = [(os.path.join(HERE, "test_pc_city_vk.c"), c), (os.path.join(HERE, "test_pc_city_vk_stubs.c"), c),
                (os.path.join(tk, r"libs\video\pc_city_cull.c"), c + ["-DCC_LINE_S=2", "-DCC_COUNT_S=1"]),
                (os.path.join(tk, r"libs\video\rsx_shader_spirv.cpp"), ["-std:c++20", "/EHsc"])]
        jobs += [(os.path.join(tk, s), dw.lang(c, s)) for s in dw.ENGINE]
        objs = dw.compile_all(jobs, base, inc, a.out)
        libs = [os.path.join(gl, "lib", n) for n in ("glslang.lib", "MachineIndependent.lib", "GenericCodeGen.lib",
                                                     "OSDependent.lib", "SPIRV.lib", "glslang-default-resource-limits.lib")]
        dw.link(exe, objs, libs + [os.path.join(sdl, "lib", "x64", "SDL3.lib"), "kernel32.lib", "user32.lib", "synchronization.lib", "advapi32.lib",
                                   "shell32.lib", "ole32.lib", "gdi32.lib", "winmm.lib"])
        shutil.copy(os.path.join(sdl, "lib", "x64", "SDL3.dll"), a.out)
    if a.build_only:
        return
    bad = 0
    for i, (name, env) in enumerate(RUNS):
        if a.only is not None and a.only != i:
            continue
        pics = os.path.join(a.out, "run%d" % i)
        os.makedirs(pics, exist_ok=True)
        # never the player's own shader cache or settings
        e = dict(dict(os.environ, PS3_PC_CITY_KEEP="1"), PS3RECOMP_VK_SHADER_CACHE=os.path.join(a.out, "cache"), PS3RECOMP_WTRACK="0", PS3RECOMP_VK_GUEST_PROGRAMS="1",
                 TEMP=a.out, TMP=a.out, APPDATA=a.out, LOCALAPPDATA=a.out, **env)
        try:
            p = subprocess.run([exe, pics], env=e, cwd=a.out, capture_output=True, text=True, timeout=240, errors="replace")
        except subprocess.TimeoutExpired as x:
            t = "".join(o.decode("latin1") if isinstance(o, bytes) else o or "" for o in (x.stdout, x.stderr))      # (text or bytes: the system's choice)
            print("== %s: NO END in %d s\n%s" % (name, x.timeout, t[-6000:])); bad += 1; continue
        with open(os.path.join(pics, "log.txt"), "w", encoding="utf-8") as f:
            f.write(p.stdout + "\n----\n" + p.stderr)
        lines = p.stdout.splitlines()
        if not a.log:
            lines = [l for l in lines if l.startswith(("[PASS]", "[FAIL]", "bindless", "no Vulkan")) or " passed, " in l]
        print("== %s: exit %d\n%s" % (name, p.returncode, "\n".join(lines)[-9000:]))
        if p.returncode or a.log:
            print(p.stderr[-5000:])
        bad += p.returncode != 0
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
