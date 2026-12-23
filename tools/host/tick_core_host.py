"""Host test (no game, seconds): engine/libs/game/inf2_tick_core.h, which objects the world tick updates in a frame (track W1b).
Usage: python -I tools/host/tick_core_host.py   (clang + MinGW sysroot, as on Windows)"""
import os, subprocess, tempfile
root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
tmp = tempfile.mkdtemp(prefix="tickhost")
exe = os.path.join(tmp, "tick_core.exe")
subprocess.check_call(["clang", "--target=x86_64-w64-mingw32", "--sysroot=" + os.environ.get("MINGW_SYSROOT", "C:/mingw64"), "-std=gnu17", "-O2", "-msse4.1", "-Wall", "-Wextra",
                       "-Wno-missing-field-initializers", os.path.join(root, "tools", "host", "tick_core_host.c"), "-o", exe])
raise SystemExit(subprocess.call([exe], cwd=tmp))
