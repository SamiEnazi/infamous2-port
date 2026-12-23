"""Builds and runs tools/host/job200_crowd_host.c for the v3 and the v2 instruction set (no game, seconds).
    python -I tools/host/job200_crowd_host.py          (clang + a MinGW sysroot, MINGW_SYSROOT or C:/mingw64)"""
import atexit, os, shutil, subprocess, tempfile
root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
tmp = tempfile.mkdtemp(prefix="crowdhost")
atexit.register(shutil.rmtree, tmp, True)
for isa, flags in (("v3", ["-mavx2", "-mfma"]), ("v2", ["-msse4.1"])):
    exe = os.path.join(tmp, isa + ".exe")
    subprocess.check_call(["clang", "--target=x86_64-w64-mingw32", "--sysroot=" + os.environ.get("MINGW_SYSROOT", "C:/mingw64"), "-std=gnu11", "-O2", "-ffp-contract=off", "-w"] + flags +
                          ["-I" + os.path.join(root, p) for p in ("engine/libs/spurs/native_jobs", "engine/libs/spurs", "engine/include", "engine/runtime/spu")] +
                          [os.path.join(root, "tools/host/job200_crowd_host.c"), "-o", exe, "-static"])
    print("== " + isa, flush=True)
    subprocess.check_call([exe])
