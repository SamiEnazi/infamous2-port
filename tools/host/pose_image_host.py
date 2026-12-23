"""Host test (no game): a pose request as the PC code makes it (engine/libs/game/pose/pose_image.h) against the game's own way: the
translated 0xF3668, 0x33B88, 0xF3B18 and 0xF3DE8 make the job's buffers, transfer list and descriptor from random lists, the test
loads the list as the SPU does, and the block and the parameters have to be the same bytes. Then lists that are none (counts and
names out of range, sizes and addresses that cannot be): taken or not, nothing may be read or written outside.
Builds the lifted functions out of a port's recompiled folder (nothing of it is committed). Usage:
    python -I tools/host/pose_image_host.py [work folder with port/recompiled and EBOOT.elf]   (clang + MinGW sysroot)"""
import glob, os, re, struct, subprocess, sys
root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
work = sys.argv[1] if len(sys.argv) > 1 else os.path.join(root, "work")
rec = os.path.join(work, "port", "recompiled")
want = ["000F3668", "00033B88", "000F3B18", "000F3DE8"]
stubs = ["0038ACAC", "00626900", "0054D598", "0038B644", "0038AC78"]
tmp = os.path.join(root, "work", "tmp", "pose_image")
os.makedirs(tmp, exist_ok=True)
os.environ["TMP"] = os.environ["TEMP"] = tmp                     # (the compiler's own temporary files too)
bodies, preamble = {}, None
for path in sorted(glob.glob(os.path.join(rec, "ppu_recomp_*.cpp"))):
    text = open(path, encoding="utf-8", errors="replace").read()
    if not any(re.search(r"^(?:static )?void func_%s(?:_lifted)?\(ppu_context\* ctx\) \{" % a, text, re.M) for a in want):
        continue
    lines = text.split("\n")
    if preamble is None:
        first = next(i for i, l in enumerate(lines) if l.startswith("void func_"))
        preamble = [l for l in lines[:first] if not l.startswith("static ppu_hook_fn")]
    for a in want:
        for form in ("_lifted", ""):
            s = next((i for i, l in enumerate(lines) if re.match(r"(?:static )?void func_%s%s\(ppu_context\* ctx\) \{" % (a, form), l)), None)
            if s is None or a in bodies or "_h(ctx, func_" in lines[s]: continue
            e = next(i for i in range(s, len(lines)) if lines[i] == "}")
            bodies[a] = ["void game_%s(ppu_context* ctx) {" % a] + lines[s + 1:e + 1]
missing = [a for a in want if a not in bodies]
if missing: sys.exit("not in %s: %s" % (rec, missing))
src = preamble + ["void func_%s(ppu_context* ctx);" % a for a in stubs]
for a in want: src += bodies[a]
open(os.path.join(tmp, "lifted.inc"), "w", encoding="utf-8").write("\n".join(src))
d = open(os.path.join(work, "EBOOT.elf"), "rb").read(); img = bytearray(0xB00000)
phoff = struct.unpack(">Q", d[32:40])[0]; sz, n = struct.unpack(">HH", d[54:58])
for i in range(n):
    t, fl, off, va, pa, fs, ms, al = struct.unpack(">IIQQQQQQ", d[phoff + i * sz:phoff + i * sz + 56])
    if t == 1 and fs and va + fs <= len(img): img[va:va + fs] = d[off:off + fs]
open(os.path.join(tmp, "image.bin"), "wb").write(img)
inc = [rec, os.path.join(root, "engine/include"), os.path.join(root, "engine/runtime/ppu"), os.path.join(root, "engine/runtime/memory"), os.path.join(root, "engine/libs/game")]
exe = os.path.join(tmp, "pose_image.exe")
subprocess.check_call(["clang++", "--target=x86_64-w64-mingw32", "--sysroot=" + os.environ.get("MINGW_SYSROOT", "C:/mingw64"), "-x", "c++", "-std=gnu++20", "-O1", "-ffp-contract=off", "-w", "-msse4.2", "-static", "-I" + tmp]
                      + ["-I" + p for p in inc] + [os.path.join(root, "tools", "host", "pose_image_host.cpp"), "-o", exe])
sys.exit(subprocess.run([exe], cwd=tmp).returncode)
