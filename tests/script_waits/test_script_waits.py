"""Host test (seconds): script waits held to 30 a second never miss a button press. See test_script_waits.cpp.
Usage: python -I tests/script_waits/test_script_waits.py <a port's recompiled/ dir (ppu_recomp.h)>"""
import os, subprocess, sys, tempfile
here = os.path.dirname(os.path.abspath(__file__)); root = os.path.dirname(os.path.dirname(here))
lift = os.path.abspath(sys.argv[1])
with tempfile.TemporaryDirectory(prefix="scriptwaits") as tmp:
    exe = os.path.join(tmp, "test_script_waits.exe" if os.name == "nt" else "test_script_waits")
    cmd = ["clang++"]
    if os.name == "nt": cmd += ["--target=x86_64-w64-mingw32", "--sysroot=" + os.environ.get("MINGW_SYSROOT", "C:/mingw64"), "-static"]
    cmd += ["-std=c++20", "-O1", "-march=x86-64-v2", "-DPS3_GAME_MODULE=0", "-w", "-I" + lift, "-I" + os.path.join(root, "engine", "include")]
    cmd += ["-I" + os.path.join(root, "engine", "runtime", d) for d in ("ppu", "memory", "platform")]
    cmd += [os.path.join(here, "test_script_waits.cpp"), os.path.join(root, "natives", "main", "frame_house.cpp"),
            os.path.join(root, "natives", "main", "pc_house.cpp"), "-o", exe, "-lpthread"]
    subprocess.check_call(cmd)
    bad = 0
    for on in ("1", "0"):
        print("PS3_PC_SCRIPTPRESS=" + on, flush=True)
        bad |= subprocess.call([exe], env=dict(os.environ, PS3_PC_SCRIPTPRESS=on))
raise SystemExit(bad)
