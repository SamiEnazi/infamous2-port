"""The lightning colours (cheats/cheats.cpp) over 50 loads, no game: python -I tests/arccol/test_arccol_loads.py [cheats.cpp]
Cuts the colours' part out of cheats.cpp, builds test_arccol_loads.cpp around it and runs it (Windows)."""
import os, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__)); ROOT = os.path.dirname(os.path.dirname(HERE)); OUT = os.path.join(ROOT, "work", "t", "arccol")
os.makedirs(OUT, exist_ok=True)
text = open(sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "cheats", "cheats.cpp"), encoding="utf-8").read()
part = text[text.index("/* ---- [arccol] Lightning colours"):text.index("void hook_arc_draw(struct ppu_context* ctx")]
open(os.path.join(OUT, "arccol_part.inc"), "w", encoding="utf-8", newline="").write(part)
exe = os.path.join(OUT, "test_arccol_loads.exe")
cmd = ["clang++", "--target=x86_64-w64-mingw32", "--sysroot=C:/mingw64", "-std=gnu++20", "-O1", "-static", "-msse4.1", "-w", "-I", OUT,
       "-I", os.path.join(ROOT, "engine", "include"), "-I", os.path.join(ROOT, "engine", "runtime", "ppu"), "-include", "windows.h", "-DNOMINMAX",
       os.path.join(HERE, "test_arccol_loads.cpp"), "-o", exe, "-lpthread"]
r = subprocess.run(cmd, capture_output=True, text=True)
if r.returncode:
    sys.exit((r.stdout + r.stderr)[-6000:])
r = subprocess.run([exe], capture_output=True, text=True)
print(r.stdout, end=""); print("\n".join(r.stderr.splitlines()[-3:]))
sys.exit(r.returncode)
