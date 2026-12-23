"""Host test (no game): the game's translated float_to_half (0x4F2D34) and move_toward_point (0x4EFEAC, with the
travel 0x4F3D08 and quadratic roots 0x4F3C68 it calls) against natives/main's PC versions: float_to_half on every one of
the 2^32 float words, move_toward_point on edge cases (NaN, infinity, all-ones words in each lane) and random inputs.
Builds the lifted functions out of a port's recompiled folder (nothing of it is committed), loads the EBOOT's memory
for their constants. Usage:
    python -I tools/host/nan_leaves_host.py [work folder with port/recompiled and EBOOT.elf]   (clang + MinGW sysroot)
(2026-12-22, native/nanfix: the NaN check's 'known' hits in groups 0, 2 and 6)"""
import glob, os, re, struct, subprocess, sys, tempfile
root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
work = sys.argv[1] if len(sys.argv) > 1 else os.path.join(root, "work")
rec = os.path.join(work, "port", "recompiled")
want = ["004F2D34", "004EFEAC", "004F3D08", "004F3C68"]
tmp = tempfile.mkdtemp(prefix="nanhost")
bodies, preamble = {}, None
for path in sorted(glob.glob(os.path.join(rec, "ppu_recomp_*.cpp"))):
    text = open(path, encoding="utf-8", errors="replace").read()
    if not any("void func_%s_lifted(" % a in text for a in want):
        continue
    lines = text.split("\n")
    if preamble is None:
        first = next(i for i, l in enumerate(lines) if l.startswith("void func_"))
        preamble = [l for l in lines[:first] if not l.startswith("static ppu_hook_fn")]
    for a in want:
        if a in bodies:
            continue
        try:
            s = next(i for i, l in enumerate(lines) if l.startswith("void func_%s_lifted(" % a))
        except StopIteration:
            continue
        e = next(i for i in range(s, len(lines)) if lines[i] == "}")
        bodies[a] = lines[s:e + 1]
missing = [a for a in want if a not in bodies]
if missing:
    sys.exit("not in %s: %s" % (rec, missing))
src = preamble + ["void func_%s_lifted(ppu_context* ctx);" % a for a in want]
for a in want:
    src += bodies[a]
src += ["void func_%s(ppu_context* ctx) { func_%s_lifted(ctx); }" % (a, a) for a in want]
open(os.path.join(tmp, "lifted.inc"), "w", encoding="utf-8").write("\n".join(src))
d = open(os.path.join(work, "EBOOT.elf"), "rb").read(); img = bytearray(0xB00000)
phoff = struct.unpack(">Q", d[32:40])[0]; sz, n = struct.unpack(">HH", d[54:58])
for i in range(n):
    t, fl, off, va, pa, fs, ms, al = struct.unpack(">IIQQQQQQ", d[phoff + i * sz:phoff + i * sz + 56])
    if t == 1 and fs and va + fs <= len(img): img[va:va + fs] = d[off:off + fs]
open(os.path.join(tmp, "image.bin"), "wb").write(img)
inc = [rec, os.path.join(root, "engine/include"), os.path.join(root, "engine/runtime/ppu"), os.path.join(root, "engine/runtime/memory"),
       os.path.join(root, "natives/main")]
for isa, flags in (("v3", ["-mavx2", "-mfma"]), ("v2", ["-msse4.2"])):
    exe = os.path.join(tmp, "h_%s.exe" % isa)
    cmd = ["clang++", "--target=x86_64-w64-mingw32", "--sysroot=" + os.environ.get("MINGW_SYSROOT", "C:/mingw64"), "-x", "c++", "-std=gnu++20", "-O2",
           "-ffp-contract=off", "-w", "-I" + tmp] + flags + ["-I" + p for p in inc] + [os.path.join(root, "tools", "host", "nan_leaves_host.cpp"), "-o", exe]
    subprocess.check_call(cmd)
    print("== " + isa, flush=True)
    subprocess.check_call([exe], cwd=tmp)
