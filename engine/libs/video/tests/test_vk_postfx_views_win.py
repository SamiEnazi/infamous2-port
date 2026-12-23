"""Build and run test_vk_postfx_views on Windows: no pass reads a destroyed picture after a resolution change (no GPU).

    python -I test_vk_postfx_views_win.py [--out <dir>]
"""
import argparse, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_rsx_draw_delta_win as dw  # noqa: E402
from test_vk_light_cluster_win import deps  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.normpath(os.path.join(HERE, "..", "..", "..", "..", "work", "tmp", "vk_postfx_views")))
    a = ap.parse_args(); os.makedirs(a.out, exist_ok=True)
    tk, dp = dw.TK, deps(); gl = os.path.join(dp, "glslang-install")
    inc = ["-I" + os.path.join(tk, i) for i in dw.INC] + ["-imsvc" + os.path.join(gl, "include"), "-imsvc" + os.path.join(dp, "Vulkan-Headers", "include")]
    base = ["/nologo", "-DPS3RECOMP_RSX_VULKAN", "/DWIN32", "/D_WINDOWS", "/O1", "-MD", "-w", "/Z7", "-msse4.1"]
    objs = []
    for s, ex in ((os.path.join(HERE, "test_vk_postfx_views.c"), ["/std:c17", "/FI" + os.path.join(tk, r"runtime\platform\win32_posix_min.h")]),
                  (os.path.join(tk, r"libs\video\rsx_shader_spirv.cpp"), ["-std:c++20", "/EHsc", "-DPS3RECOMP_HAVE_SPIRV_TRANSLATION"])):
        o = os.path.join(a.out, os.path.basename(s) + ".obj"); objs.append(o)
        p = subprocess.run([dw.CLANG] + base + ex + inc + ["/Fo" + o, "-c", "--", s], env=dw.ENV, capture_output=True, text=True)
        if p.returncode: sys.exit("compile failed: %s\n%s" % (s, (p.stdout + p.stderr)[-3000:]))
    stub = os.path.join(a.out, "stub.c")
    open(stub, "w").write("int vk_dlss_ready(void) { return 0; }\n")
    o = os.path.join(a.out, "stub.obj"); objs.append(o)
    subprocess.run([dw.CLANG] + base + ["/Fo" + o, "-c", "--", stub], env=dw.ENV, check=True)
    libs = [os.path.join(gl, "lib", n + ".lib") for n in ("glslang", "MachineIndependent", "GenericCodeGen", "OSDependent", "SPIRV", "glslang-default-resource-limits")]
    exe = os.path.join(a.out, "test_vk_postfx_views.exe")
    p = subprocess.run([dw.LLD, "/nologo", "/errorlimit:0", "/OUT:" + exe] + objs + libs + [n + ".lib" for n in ("kernel32", "user32", "advapi32", "synchronization", "winmm")],
                       env=dw.ENV, capture_output=True, text=True)
    if p.returncode: sys.exit("link failed:\n" + "\n".join(sorted({l for l in (p.stdout + p.stderr).splitlines() if "error" in l})))
    env = {k: v for k, v in os.environ.items() if not k.startswith("PS3")}
    new = subprocess.run([exe], env=env, capture_output=True, text=True, timeout=60)
    old = subprocess.run([exe, "old"], env=env, capture_output=True, text=True, timeout=60)
    print("now: " + new.stdout.strip()); print("without vk_postfx_views_gone: " + old.stdout.strip())
    if new.returncode not in (0, 1): print("exit 0x%X\n%s" % (new.returncode & 0xFFFFFFFF, new.stderr[-2000:]))
    live = open(os.path.join(tk, r"libs\video\vk_upscale_live.inc"), encoding="utf-8").read()
    body = live[live.index("static void vk_live_rebuild(void)"):]
    called = 0 <= body.find("vk_postfx_views_gone();") < body.find("vk_destroy_image(&s_up.lo)")
    if not called: print("vk_live_rebuild does not call it before it destroys the images")
    sys.exit(0 if new.returncode == 0 and old.returncode == 1 and called else 1)


if __name__ == "__main__":
    main()
