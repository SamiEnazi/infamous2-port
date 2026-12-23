"""Builds and runs the script host's test (no game needed): python -I tests/script_host/run.py [--asan]"""
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
GAME = os.path.join(ROOT, "engine", "libs", "game")
env = dict(os.environ)
cc = shutil.which("clang") or r"C:\Program Files\LLVM\bin\clang.exe"
args = ["-std=gnu11", "-O2", "-g", "-Wall", "-DSLOW_N=60", "-D_CRT_SECURE_NO_WARNINGS", "-Wno-unused-function"]
if os.name == "nt":
    sys.path.insert(0, os.path.join(ROOT, "tools"))
    from vsenv import vs_env
    env = dict(vs_env())
else:
    args += ["-lm", "-lpthread"]
if "--asan" in sys.argv:
    args += ["-fsanitize=address,undefined" if os.name != "nt" else "-fsanitize=address"]
    args += ["-DCPU_S=5.0", "-DSLOWEST=20.0"]                # allocating is slow with it
    if os.name == "nt":                                      # the sanitizer's DLL
        rt = subprocess.run([cc, "-print-runtime-dir"], capture_output=True, text=True).stdout.strip()
        env["PATH"] = os.pathsep.join([rt, os.path.join(os.path.dirname(rt), "windows"), env.get("PATH", "")])
tmp = tempfile.mkdtemp(prefix="script_host_")
try:
    exe = os.path.join(tmp, "t.exe")
    src = [os.path.join(HERE, "test_script_host.c"), os.path.join(GAME, "inf2_script.c"), os.path.join(GAME, "inf2_script_lua.c")]
    if subprocess.run([cc, *src, *args, "-o", exe], env=env).returncode:
        sys.exit("the test does not build")
    mods = os.path.join(tmp, "mods")
    os.mkdir(mods)
    sys.exit(subprocess.run([exe, mods, os.path.join(tmp, "log.txt"), os.path.join(ROOT, "modkit", "examples", "scripts")], env=env, timeout=120).returncode)
finally:
    shutil.rmtree(tmp, ignore_errors=True)
