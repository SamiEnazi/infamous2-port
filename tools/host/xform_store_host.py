"""Host test (no game, seconds): natives/main/xform_store.h, the transform store and the tick list's plan (track C3).
Usage: python -I tools/host/xform_store_host.py [<recompiled dir with ppu_recomp.h>]   (clang + MinGW sysroot, as on Windows)
Builds it for AVX2 + FMA and for SSE4.1 (the v2 module) and runs both."""
import os, subprocess, sys, tempfile
root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
rec = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.join(root, "work", "port", "recompiled")
tmp = tempfile.mkdtemp(prefix="xfhost")
inc = [rec] + [os.path.join(root, p) for p in ("engine/include", "engine/runtime/ppu", "engine/runtime/memory", "natives/main")]
for name, isa in (("v3", ["-mavx2", "-mfma"]), ("v2", ["-msse4.1"])):
    exe = os.path.join(tmp, name + ".exe")
    subprocess.check_call(["clang++", "--target=x86_64-w64-mingw32", "--sysroot=" + os.environ.get("MINGW_SYSROOT", "C:/mingw64"), "-x", "c++", "-std=gnu++20", "-O2",
                           "-ffp-contract=off", "-w"] + isa + ["-I" + p for p in inc] + [os.path.join(root, "tools", "host", "xform_store_host.cpp"), "-o", exe, "-lpthread"])
    print(name, flush=True)
    subprocess.check_call([exe], cwd=tmp)
