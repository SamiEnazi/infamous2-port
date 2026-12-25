"""Build and run test_pc_backing on Windows: which flat walls are drawn a little farther away (GitHub issue 210).

    python -I test_pc_backing_win.py
"""
import os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_rsx_draw_delta_win as dw  # noqa: E402

out = os.path.normpath(os.path.join(dw.TK, "..", "work", "tmp", "pc_backing_test"))
os.makedirs(out, exist_ok=True)
exe = os.path.join(out, "test_pc_backing.exe")
p = subprocess.run([dw.CLANG, "/nologo", "/std:c17", "/O2", "/W4", "-Wno-unused-function", "/D_CRT_SECURE_NO_WARNINGS", "/Fo" + os.path.join(out, "t.obj"),
                    "/Fe" + exe, "--", os.path.join(HERE, "test_pc_backing.c")], env=dw.ENV, capture_output=True, text=True)
print((p.stdout + p.stderr)[-3000:].strip())
sys.exit(p.returncode or subprocess.run([exe]).returncode)
