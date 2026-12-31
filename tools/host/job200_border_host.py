"""Builds and runs tools/host/job200_border_host.c for the v3 and the v2 instruction set (no game, seconds).
    python -I tools/host/job200_border_host.py [another job200.c]   (clang + a MinGW sysroot, MINGW_SYSROOT or C:/mingw64)"""
import atexit, os, shutil, subprocess, sys, tempfile
root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
tmp = tempfile.mkdtemp(prefix="borderhost")
atexit.register(shutil.rmtree, tmp, True)
job = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.join(root, "engine/libs/spurs/native_jobs/job200.c")
knows = "uint32_t flags, ea;" in open(job, encoding="utf-8").read()
for isa, flags in (("v3", ["-mavx2", "-mfma"]), ("v2", ["-msse4.1"])):
    exe = os.path.join(tmp, isa + ".exe")
    subprocess.check_call(["clang", "--target=x86_64-w64-mingw32", "--sysroot=" + os.environ.get("MINGW_SYSROOT", "C:/mingw64"), "-std=gnu11", "-O2", "-ffp-contract=off", "-w", '-DJOB200="%s"' % job.replace("\\", "/"),
                           "-DPLACE_EA(m)=" + ("(m).ea = HIM" if knows else "(void)0")] + flags +
                          ["-I" + os.path.join(root, p) for p in ("engine/libs/spurs/native_jobs", "engine/libs/spurs", "engine/include", "engine/runtime/spu")] +
                          [os.path.join(root, "tools/host/job200_border_host.c"), "-o", exe, "-static"])
    print("== " + isa, flush=True)
    if subprocess.call([exe]): sys.exit(1)
