"""(shader-once) Build and run test_vk_title_work on Windows: everything the title does for the shaders, without a game, from an
empty cache (the driver may still know the pipelines: its own cache is not touched, so the seconds are not a player's).

    python test_vk_title_work_win.py <all_shaders.xpps of your own copy> [--shipped <pipelines.rcp>] [--own <a cache folder: its lists>]
                                     [--lists <folder for the lists to ship>] [--keep] [--log] [--set NAME=VALUE ...] [--no-build]
"""
import argparse, os, shutil, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_vk_draws_win as vd  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("shaders")
    ap.add_argument("--shipped", default=os.path.normpath(os.path.join(HERE, "..", "..", "..", "..", "assets", "pipelines", "pipelines.rcp")))
    ap.add_argument("--own", default=""); ap.add_argument("--lists", default=""); ap.add_argument("--keep", action="store_true")
    ap.add_argument("--set", action="append", default=[]); ap.add_argument("--log", action="store_true"); ap.add_argument("--no-build", action="store_true")
    ap.add_argument("--load", type=float, default=-1.0, help="instead: a title of so many seconds in a hidden window, then the world (PS3_VK_LOAD_WAIT_S)")
    ap.add_argument("--out", default=os.path.normpath(os.path.join(HERE, "..", "..", "..", "..", "work", "tmp", "vk_title_work")))
    a = ap.parse_args(); os.makedirs(a.out, exist_ok=True)
    exe = os.path.join(a.out, "test_vk_draws.exe") if a.no_build else vd.build(a.out, "test_vk_title_work.c")
    cache = os.path.join(a.out, "cache")
    if not a.keep: shutil.rmtree(cache, ignore_errors=True)
    os.makedirs(cache, exist_ok=True)
    if a.own:
        for n in ("pipelines.rcp", "shaders.xrc", "city.rcp"):
            if n != "city.rcp" or os.path.isfile(os.path.join(a.own, n)): shutil.copy2(os.path.join(a.own, n), cache)
    env = {k: v for k, v in os.environ.items() if not k.startswith("PS3")}
    env.update({"PS3RECOMP_VK_SHADER_CACHE": cache, "PS3RECOMP_VK_GUEST_PROGRAMS": "1", "PS3RECOMP_VK_PIPE_SHIPPED": a.shipped})
    if a.load < 0: env["TEST_CITY"] = "1"
    if a.lists: os.makedirs(a.lists, exist_ok=True); env["PS3_VK_RECIPES_OUT"] = os.path.abspath(a.lists)
    env.update(s.split("=", 1) for s in a.set)
    if a.load >= 0: env.update({"PS3RECOMP_VK_WINDOW": "1", "PS3RECOMP_VK_WINDOW_SIZE": "640x360"})
    p = subprocess.run([exe] + (["load", os.path.abspath(a.shaders), str(a.load)] if a.load >= 0 else ["prepare", os.path.abspath(a.shaders)]), env=env, capture_output=True, text=True, timeout=900)
    open(os.path.join(a.out, "log.txt"), "w", encoding="utf-8").write(p.stdout + "\n---\n" + p.stderr)
    lines = p.stdout.splitlines()
    print("\n".join([l for l in lines if l.startswith("SHADERS")][-2:] + [l for l in lines if not l.startswith("SHADERS")]))
    if a.log: print("\n".join("  " + l[:600] for l in p.stderr.splitlines() if any(w in l for w in ("[title]", "pipelines:", "harvest", "shader cache", "translat", "recipes"))))
    if p.returncode not in (0, 1, 77): print("exit 0x%X\n%s" % (p.returncode & 0xFFFFFFFF, p.stderr[-2500:]))
    sys.exit(p.returncode)


if __name__ == "__main__":
    main()
