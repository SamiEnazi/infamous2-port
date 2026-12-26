"""(guns) Build and run test_pc_guns_fx_vk on Windows, headless, on the PC's own GPU: picture sheets of the lightning of Cole's guns.

    python test_pc_guns_fx_vk_win.py [--steps zept] [--night 0|1|2] [--size 960x540] [--fps 60] [--times 0.4,0.42,...] [--zoom x0,y0,x1,y1]
                                        [--name sheet] [--no-build]

One sheet per step and time of day: <out>/<name>_<step>_<day|night>.png (eight pictures unless --times has more). Upper case = far away.
"""
import argparse, os, shutil, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_rsx_draw_delta_win as dw  # noqa: E402

TIMES = {"z": "0.40,0.417,0.434,0.467,0.55,0.85,1.10,1.95", "e": "0.417,0.45,0.50,0.60,1.134,1.20,1.834,1.95",
         "p": "0.417,0.45,0.50,0.60,0.75,0.95,1.10,1.30", "t": "0.317,0.40,0.80,0.90,0.95,1.20,1.65,2.40",
         "d": "0.417,0.434,0.467,0.50,0.55,1.017,1.05,1.10", "a": "0.10,0.20,0.30,0.45,0.70,1.00,1.50,2.00",
         "m": "0.317,0.90,1.35,1.417,1.434,1.484,1.55,1.67", "c": "0.45,0.70,1.05,1.40,1.80,1.917,1.967,2.15",
         "s": "0.417,0.434,0.467,0.517,0.584,0.70,1.817,1.90", "o": "0.30,0.417,0.45,0.55,0.75,1.30,1.817,2.40"}


def build(out):
    tk = dw.TK
    deps = next(d for d in (os.path.join(r, "deps") for r in (os.path.join(tk, ".."), dw.ROOT, os.path.join(dw.ROOT, "..", "..")))
                if os.path.isdir(os.path.join(d, "glslang-install")))
    gl, sdl = os.path.join(deps, "glslang-install"), os.path.join(deps, "SDL3-3.4.22")
    exe = os.path.join(out, "test_pc_guns_fx_vk.exe")
    inc = ["-I" + os.path.join(tk, i) for i in dw.INC] + ["-imsvc" + os.path.join(gl, "include"), "-imsvc" + os.path.join(sdl, "include"),
                                                          "-imsvc" + os.path.join(deps, "Vulkan-Headers", "include")]
    base = ["/nologo", "-DPS3RECOMP_RSX_VULKAN", "/DWIN32", "/D_WINDOWS", "/D_CRT_SECURE_NO_WARNINGS", "/O2", "/DNDEBUG", "-MD", "-w", "/Z7",
            "-fno-strict-aliasing", "/clang:-ffp-contract=off", "-msse4.1", "-DPS3RECOMP_HAVE_SPIRV_TRANSLATION"]
    c = ["/std:c17", "/FI" + os.path.join(tk, r"runtime\platform\win32_posix_min.h")]
    mine = [(os.path.join(HERE, "test_pc_guns_fx_vk.c"), c), (os.path.join(tk, r"libs\game\pc_guns_fx.c"), c), (os.path.join(tk, r"libs\game\pc_guns_fx_test.c"), c)]
    jobs = mine + [(os.path.join(HERE, "test_pc_city_vk_stubs.c"), c + ["-DTEST_HAS_GUNS"]), (os.path.join(tk, r"libs\video\pc_city_cull.c"), c),
                   (os.path.join(tk, r"libs\video\rsx_shader_spirv.cpp"), ["-std:c++20", "/EHsc"])]
    jobs += [(os.path.join(tk, s), dw.lang(c, s)) for s in dw.ENGINE]
    objs, procs = [], []
    for src, extra in jobs:
        o = os.path.join(out, os.path.basename(src) + ".obj")
        objs.append(o)
        if (src, extra) not in mine and os.path.exists(o) and os.path.getmtime(o) > os.path.getmtime(src) and not os.path.basename(src).startswith(("rsx_draw_engine", "rsx_vulkan_backend")):      # (what they include may be newer)
            continue
        procs.append((src, subprocess.Popen([dw.CLANG] + base + extra + inc + ["/Fo" + o, "-c", "--", src], env=dw.ENV, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)))
        if len(procs) % 6 == 0:
            procs[-6][1].wait()
    for src, p in procs:
        t = p.communicate()[0]
        if p.returncode:
            sys.exit("compile failed: %s\n%s" % (src, t[-4000:]))
    libs = [os.path.join(gl, "lib", n) for n in ("glslang.lib", "MachineIndependent.lib", "GenericCodeGen.lib", "OSDependent.lib", "SPIRV.lib", "glslang-default-resource-limits.lib")]
    dw.link(exe, objs, libs + [os.path.join(sdl, "lib", "x64", "SDL3.lib"), "kernel32.lib", "user32.lib", "synchronization.lib", "advapi32.lib", "shell32.lib",
                               "ole32.lib", "gdi32.lib", "winmm.lib"])
    shutil.copy(os.path.join(sdl, "lib", "x64", "SDL3.dll"), out)
    return exe


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.normpath(os.path.join(dw.TK, "..", "work", "tmp", "guns_fx")))
    ap.add_argument("--steps", default="zept"); ap.add_argument("--night", type=int, default=2); ap.add_argument("--size", default="960x540")
    ap.add_argument("--fps", default="60"); ap.add_argument("--times"); ap.add_argument("--zoom"); ap.add_argument("--name", default="sheet"); ap.add_argument("--cols", type=int, default=4)
    ap.add_argument("--no-build", action="store_true"); ap.add_argument("--log", action="store_true")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    exe = os.path.join(a.out, "test_pc_guns_fx_vk.exe") if a.no_build else build(a.out)
    from PIL import Image
    w, h = (int(x) for x in a.size.split("x"))
    # never the player's own shader cache or settings
    env = dict(os.environ, PS3RECOMP_VK_SHADER_CACHE=os.path.join(a.out, "cache"), PS3RECOMP_WTRACK="0", PS3RECOMP_VK_GUEST_PROGRAMS="1", TEMP=a.out, TMP=a.out, APPDATA=a.out, LOCALAPPDATA=a.out)
    bad = 0
    for s in a.steps:
        times = a.times or TIMES[s.lower()]
        for night in ((0, 1) if a.night == 2 else (a.night,)):
            p = subprocess.run([exe, a.out, s, str(night), str(w), str(h), a.fps, times], env=env, cwd=a.out, capture_output=True, text=True, timeout=240, errors="replace")
            print(s, "night" if night else "day", p.returncode, "\n".join(p.stdout.splitlines()[-1:] if not a.log else p.stdout.splitlines()))
            if p.returncode or a.log:
                print(p.stderr[-3000:])
            bad += p.returncode != 0
            pics = []
            for k in range(len(times.split(","))):
                f = os.path.join(a.out, "%s_%d_%02d.rgba" % (s, night, k))
                if os.path.exists(f):
                    im = Image.frombytes("RGBA", (w, h), open(f, "rb").read()).convert("RGB"); os.remove(f)
                    if a.zoom:
                        x0, y0, x1, y1 = (float(x) for x in a.zoom.split(",")); im = im.crop((int(x0 * w), int(y0 * h), int(x1 * w), int(y1 * h)))
                    pics.append(im)
            if pics:
                cols = min(a.cols, len(pics)); rows = (len(pics) + cols - 1) // cols; pw, ph = pics[0].size
                sheet = Image.new("RGB", (cols * pw + (cols - 1) * 4, rows * ph + (rows - 1) * 4))
                for i, im in enumerate(pics):
                    sheet.paste(im, ((i % cols) * (pw + 4), (i // cols) * (ph + 4)))
                sheet.save(os.path.join(a.out, "%s_%s%s_%s.png" % (a.name, "far_" if s.isupper() else "", s.lower(), "night" if night else "day")))
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
