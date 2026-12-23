"""Host test (no game, seconds): natives/main/space_grid.h, the shared spatial service (track C1b), against walks over everything.
Usage: python -I tools/host/space_grid_host.py   (clang + MinGW sysroot, as on Windows)
Builds it for AVX2 + FMA and for SSE4.1 (the v2 module) and runs both."""
import os, subprocess, tempfile
root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
tmp = tempfile.mkdtemp(prefix="spacehost")
for name, isa in (("v3", ["-mavx2", "-mfma"]), ("v2", ["-msse4.1"])):
    exe = os.path.join(tmp, name + ".exe")
    subprocess.check_call(["clang++", "--target=x86_64-w64-mingw32", "--sysroot=" + os.environ.get("MINGW_SYSROOT", "C:/mingw64"), "-std=gnu++20", "-O2",
                           "-ffp-contract=off", "-Wall"] + isa + ["-I" + os.path.join(root, "natives", "main"),
                           os.path.join(root, "tools", "host", "space_grid_host.cpp"), "-o", exe, "-static", "-lpthread"])
    print(name, flush=True)
    subprocess.check_call([exe], cwd=tmp)
