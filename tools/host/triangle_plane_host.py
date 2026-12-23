"""Host test (no game): the game's translated triangle_plane (0x4E50DC, lifted output) against natives/main's PC version,
on edge cases and 4M random inputs. Builds the lifted function out of work/port/recompiled (nothing of it is committed),
loads the EBOOT's memory for its constants, runs both on the same registers and compares memory and r3 bit for bit and
by float class. Usage: python -I tools/host/triangle_plane_host.py [EBOOT.elf]   (clang + MinGW sysroot, as on Windows)"""
import os, struct, subprocess, sys, tempfile
root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
elf = sys.argv[1] if len(sys.argv) > 1 else os.path.join(root, "work", "EBOOT.elf")
rec = os.path.join(root, "work", "port", "recompiled", "ppu_recomp_017.cpp")
tmp = tempfile.mkdtemp(prefix="tphost")
lines = open(rec, encoding="utf-8", errors="replace").read().split("\n")
first = next(i for i, l in enumerate(lines) if l.startswith("void func_0049D448"))
a = next(i for i, l in enumerate(lines) if l.startswith("void func_004E50DC_lifted"))
b = next(i for i, l in enumerate(lines) if l.startswith("void func_004E50DC(ppu_context"))
src = "\n".join(lines[:first] + [l.replace("func_004E50DC_lifted", "lifted_triangle_plane") for l in lines[a:b]])
open(os.path.join(tmp, "lifted.inc"), "w", encoding="utf-8").write(src)
d = open(elf, "rb").read(); img = bytearray(0xB00000)
phoff = struct.unpack(">Q", d[32:40])[0]; sz, n = struct.unpack(">HH", d[54:58])
for i in range(n):
    t, fl, off, va, pa, fs, ms, al = struct.unpack(">IIQQQQQQ", d[phoff + i * sz:phoff + i * sz + 56])
    if t == 1 and fs and va + fs <= len(img): img[va:va + fs] = d[off:off + fs]
open(os.path.join(tmp, "image.bin"), "wb").write(img)
inc = ["work/port/recompiled", "engine/include", "engine/runtime/ppu", "engine/runtime/memory", "natives/main"]
cmd = ["clang++", "--target=x86_64-w64-mingw32", "--sysroot=" + os.environ.get("MINGW_SYSROOT", "C:/mingw64"), "-x", "c++", "-std=gnu++20", "-O2",
       "-mavx2", "-mfma", "-ffp-contract=off", "-w", "-I" + tmp] + ["-I" + os.path.join(root, p) for p in inc] + \
      [os.path.join(root, "tools", "host", "triangle_plane_host.cpp"), "-o", os.path.join(tmp, "h.exe")]
subprocess.check_call(cmd); subprocess.check_call([os.path.join(tmp, "h.exe")], cwd=tmp)
