"""(pc_draws) Build and run test_vk_draws on Windows: the draw lists of test_pc_draws_engine through the real engine and the
real Vulkan backend, headless (no game, no window; some seconds of GPU a run). Exit 0 = the same pixels in every mode.

    python -I test_vk_draws_win.py [--seeds 1] [--frames 200] [--out <dir>] [--msaa 4] [--only <mode>] [--log]
"""
import argparse, os, re, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_rsx_draw_delta_win as dw  # noqa: E402
from test_vk_light_cluster_win import deps  # noqa: E402

SDL = "SDL3-3.4.22"
MODES = [("every draw where it stands", {"PS3_PC_DRAWS": "0"}),
         ("collected, recorded the whole way", {"PS3_PC_DRAWS_DIRECT": "0"}),
         ("collected, as data", {}),
         ("as data, characters one by one", {"PS3_PC_DRAWS_SKIN": "0"}),
         ("as data, no instances", {"PS3_PC_DRAWS_INST": "0"}),
         ("as data, no draw merging", {"PS3_PC_DMERGE": "0"}),
         ("where it stands, a material's two pipelines apart", {"PS3_PC_DRAWS": "0", "PS3_VK_VI_ONE": "0", "PS3_VK_PIPE_CANON": "0"}),   # (shader-once)
         ("as data, a material's two pipelines apart", {"PS3_VK_VI_ONE": "0", "PS3_VK_PIPE_CANON": "0"}),
         ("where it stands, the idle texture units in the text", {"PS3_PC_DRAWS": "0", "PS3_PIPE_USED_UNITS": "0"}),
         ("as data, the idle texture units in the text", {"PS3_PIPE_USED_UNITS": "0"}),
         ("as data, no recipes: every pipeline at its draw", {"PS3RECOMP_VK_PIPE_RECIPES": "0", "PS3RECOMP_VK_PIPE_ASYNC": "0"})]


def build(out, main="test_vk_draws.c"):
    tk, dp = dw.TK, deps(); gl = os.path.join(dp, "glslang-install")
    inc = ["-I" + os.path.join(tk, i) for i in dw.INC] + ["-imsvc" + os.path.join(gl, "include"), "-imsvc" + os.path.join(dp, "Vulkan-Headers", "include"),
                                                          "-imsvc" + os.path.join(dp, SDL, "include")]
    base = ["/nologo", "-DPS3RECOMP_RSX_VULKAN", "-DPC_TEST_REAL_BACKEND", "-DRSX_POST_TEST", "/DWIN32", "/D_WINDOWS", "/O2", "/DNDEBUG", "-MD", "-w", "/Z7", "-msse4.1",
            "-fno-strict-aliasing", "/clang:-ffp-contract=off", "/FI" + os.path.join(tk, r"runtime\platform\win32_posix_min.h")]
    srcs = [os.path.join(HERE, s) for s in (main, "vk_test_stubs.c", "delta_test_stubs.c")] + [os.path.join(tk, s) for s in dw.ENGINE] + \
           [os.path.join(tk, r"libs\video", s) for s in ("pc_drs.c", "pc_light_shadow.c", "rsx_commands.c", "rsx_shader_spirv.cpp")]

    def cc(s):
        o = os.path.join(out, os.path.basename(s) + ".obj")
        ex = ["-std:c++20", "/EHsc", "-DPS3RECOMP_HAVE_SPIRV_TRANSLATION"] if s.endswith(".cpp") else ["/std:c17"]
        p = subprocess.run([dw.CLANG] + base + ex + inc + ["/Fo" + o, "-c", "--", s], env=dw.ENV, capture_output=True, text=True)
        return o, p.returncode and "compile failed: %s\n%s" % (s, (p.stdout + p.stderr)[-3000:])
    with ThreadPoolExecutor(4) as ex: r = list(ex.map(cc, srcs))
    for _, e in r:
        if e: sys.exit(e)
    libs = [os.path.join(gl, "lib", n + ".lib") for n in ("glslang", "MachineIndependent", "GenericCodeGen", "OSDependent", "SPIRV", "glslang-default-resource-limits")]
    exe = os.path.join(out, "test_vk_draws.exe")
    p = subprocess.run([dw.LLD, "/nologo", "/errorlimit:0", "/DEBUG", "/OUT:" + exe] + [o for o, _ in r] + libs + [os.path.join(dp, SDL, "lib", "x64", "SDL3.lib")] +
                       [n + ".lib" for n in ("kernel32", "user32", "synchronization", "advapi32", "gdi32", "ole32", "shell32", "winmm")], env=dw.ENV, capture_output=True, text=True)
    if p.returncode: sys.exit("link failed:\n" + "\n".join(sorted({l for l in (p.stdout + p.stderr).splitlines() if "error" in l})))
    shutil.copy2(os.path.join(dp, SDL, "lib", "x64", "SDL3.dll"), out)
    return exe


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seeds", default="1"); ap.add_argument("--frames", default="200"); ap.add_argument("--msaa", default="")
    ap.add_argument("--only", default=""); ap.add_argument("--log", action="store_true"); ap.add_argument("--no-build", action="store_true")
    ap.add_argument("--out", default=os.path.normpath(os.path.join(HERE, "..", "..", "..", "..", "work", "tmp", "vk_draws_test")))
    a = ap.parse_args(); os.makedirs(a.out, exist_ok=True)
    exe = os.path.join(a.out, "test_vk_draws.exe") if a.no_build else build(a.out)
    bad = 0
    for seed in a.seeds.split(","):
        ref = os.path.join(a.out, "ref.bin")
        # first runs that only fill the shader cache: while a pipeline is made its draws are left out, as in the game
        for i, (name, extra) in enumerate([MODES[0], MODES[2]] * (not a.no_build) + MODES, -2 * (not a.no_build)):
            if i > 0 and a.only and a.only not in name: continue
            env = {k: v for k, v in os.environ.items() if not k.startswith("PS3")}; env.update(extra)
            env["PS3RECOMP_VK_SHADER_CACHE"] = os.path.join(a.out, "cache")     # never the player's own
            env["PS3RECOMP_VK_GUEST_PROGRAMS"] = "1"
            if a.msaa: env["PS3RECOMP_MSAA"] = a.msaa
            p = subprocess.run([exe, "write" if i <= 0 else "compare", ref, seed, a.frames], env=env, capture_output=True, text=True, timeout=300)
            open(os.path.join(a.out, "log_%d.txt" % max(i, 0)), "w", encoding="utf-8").write(p.stdout + "\n---\n" + p.stderr)
            if p.returncode == 77: print("[SKIP] " + p.stdout.strip()); sys.exit(0)
            if i < 0: continue
            ok = p.returncode == 0
            m = re.search(r"draws as data (\d+) \(characters' pieces (\d+)\)", p.stdout)
            if ok and m and name in ("collected, as data", "as data, no instances") and (not int(m.group(1)) or not int(m.group(2))): ok = False; print("  nothing went as data")
            bad += not ok
            print("[%s] seed %s, %s: %s" % ("PASS" if ok else "FAIL", seed, name, p.stdout.strip().replace("\n", " | ")[-420:]))
            if p.returncode not in (0, 1): print("  exit 0x%X\n%s" % (p.returncode & 0xFFFFFFFF, p.stderr[-2500:]))
            if a.log: print("\n".join("  " + l[:300] for l in p.stderr.splitlines() if l.startswith(("[draws]", "[vk] [draws]")) or "[draws]" in l))
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
