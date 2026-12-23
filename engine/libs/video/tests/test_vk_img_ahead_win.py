"""(hitch20) The render targets made ahead (vk_img_ahead.inc): sessions against a made-up driver (test_vk_img_ahead.c).

    python -I test_vk_img_ahead_win.py [--out <dir>]        (PORT_VKHEADERS=<include dir> in a worktree without deps/)
"""
import argparse, os, re, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_rsx_draw_delta_win as dw  # noqa: E402  (the compiler and its environment)


def px_header(path):
    """The rounding of the targets' sizes, cut out of the sources: the test's expectations go through the real functions."""
    v = os.path.join(HERE, "..")
    want = [("rsx_vulkan_backend.c", "vk_res_px"), ("rsx_vulkan_backend.c", "vk_res_px_x"), ("rsx_vulkan_backend.c", "vk_res_fits"),
            ("vk_drs.inc", "vk_drs_px"), ("rsx_draw_engine.c", "eng_fxres_px")]
    out = []
    for f, name in want:
        with open(os.path.join(v, f), encoding="utf-8", errors="replace") as fh:
            m = re.findall(r"^static (?:inline )?(?:u32|int) %s\([^;{]*\) *\{.*\}[ \t]*$" % name, fh.read(), re.M)
        if len(m) != 1:
            sys.exit("%s: %d one-line definitions of %s" % (f, len(m), name))
        out.append(m[0])
    with open(path, "w", encoding="utf-8") as fh:
        fh.write("\n".join(out) + "\n")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.normpath(os.path.join(dw.TK, "..", "work", "tmp", "img_ahead_test")))
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    vk = os.environ.get("PORT_VKHEADERS") or next(
        d for d in (os.path.join(r, "deps", "Vulkan-Headers", "include") for r in (os.path.join(dw.TK, ".."), dw.ROOT, os.path.join(dw.ROOT, "..", "..")))
        if os.path.isdir(d))
    px_header(os.path.join(a.out, "img_ahead_px.h"))
    exe, o = os.path.join(a.out, "img_ahead.exe"), os.path.join(a.out, "img_ahead.obj")
    p = subprocess.run([dw.CLANG, "/nologo", "/DWIN32", "/D_CRT_SECURE_NO_WARNINGS", "/O2", "-MD", "/std:c17", "-w", "-imsvc" + vk, "/I" + a.out, "/I" + os.path.join(HERE, "..", "..", "..", "include"),
                        "/Fo" + o, "-c", "--", os.path.join(HERE, "test_vk_img_ahead.c")], env=dw.ENV, capture_output=True, text=True)
    if p.returncode:
        sys.exit("compile failed:\n" + (p.stdout + p.stderr)[-4000:])
    p = subprocess.run([dw.LLD, "/nologo", "/OUT:" + exe, o, "kernel32.lib"], env=dw.ENV, capture_output=True, text=True)
    if p.returncode:
        sys.exit("link failed:\n" + (p.stdout + p.stderr)[-3000:])
    p = subprocess.run([exe], cwd=a.out, capture_output=True, text=True, timeout=300)
    print(p.stdout[-4000:] + p.stderr[-3000:])
    sys.exit(p.returncode)


if __name__ == "__main__":
    main()
