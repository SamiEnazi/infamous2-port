"""Build and run test_pc_blend.c (drawn places between two updates, ../pc_blend.c) on this PC: no game, some seconds.

    python -I test_pc_blend_run.py [--out <dir>] [--asan] [--test test_pc_skin_held.c]
"""
import argparse, os, shutil, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ENGINE = os.path.normpath(os.path.join(HERE, "..", "..", ".."))
sys.path.insert(0, os.path.join(ENGINE, "..", "tools"))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", help="keep the program there")
    ap.add_argument("--asan", action="store_true", help="with the address sanitizer")
    ap.add_argument("--test", default="test_pc_blend.c", help="test_pc_skin_held.c: a character's body and what it holds")
    a = ap.parse_args()
    env, cc = None, os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc")
    if os.name == "nt":
        from vsenv import vs_env
        env = vs_env()
        cc = shutil.which("clang", path=env.get("PATH") or env.get("Path"))
    if not cc:
        sys.exit("test_pc_blend: no clang or gcc")
    out = a.out or tempfile.mkdtemp(prefix="pc_blend_")
    os.makedirs(out, exist_ok=True)
    exe = os.path.join(out, os.path.splitext(os.path.basename(a.test))[0] + (".exe" if os.name == "nt" else ""))
    cmd = [cc, "-std=gnu11", "-O2", "-g", "-msse4.1", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-sign-compare", "-Wno-unused-function",
           "-D_CRT_SECURE_NO_WARNINGS", "-I" + os.path.join(ENGINE, "include"), os.path.join(HERE, os.path.basename(a.test)),
           os.path.join(ENGINE, "libs", "video", "pc_stats.c"), "-o", exe]
    if a.asan:
        cmd += ["-fsanitize=address"]
        if os.name == "nt":                         # its DLL is beside the compiler's libraries
            rt = subprocess.run([cc, "-print-runtime-dir"], env=env, capture_output=True, text=True).stdout.strip()
            top = os.path.join(os.path.dirname(os.path.dirname(rt)), "lib", "windows")
            key = "PATH" if "PATH" in env else "Path"
            env[key] = os.pathsep.join([rt, top, env[key]])
    if os.name != "nt":
        cmd += ["-lm"]
    try:
        p = subprocess.run(cmd, env=env, capture_output=True, text=True)
        if (p.stdout + p.stderr).strip():
            print((p.stdout + p.stderr)[-6000:])
        if p.returncode:
            sys.exit("test_pc_blend: it does not compile")
        return subprocess.run([exe], env=env).returncode
    finally:
        if not a.out:
            shutil.rmtree(out, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
