"""Build and run test_pc_occluder_need on Windows (seconds, no GPU, no game). Exit 0 = no skip was wrong.

    python -I test_pc_occluder_need_win.py [folder with ovl212_*.jrec ...]
"""
import glob, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_rsx_draw_delta_win as dw  # noqa: E402

out = os.path.normpath(os.path.join(HERE, "..", "..", "..", "..", "work", "tmp", "pc_occluder_need_test"))
os.makedirs(out, exist_ok=True)
exe = os.path.join(out, "test_pc_occluder_need.exe")
p = subprocess.run([dw.CLANG, "/nologo", "/O2", "-MD", "-W3", "/std:c17", "-D_CRT_SECURE_NO_WARNINGS", "-I" + os.path.join(dw.TK, "include"), "-I" + os.path.join(dw.TK, "libs", "spurs"),
                    "/Fo" + out + os.sep, "/Fe" + exe, os.path.join(HERE, "test_pc_occluder_need.c")], env=dw.ENV, capture_output=True, text=True)
if p.returncode: sys.exit("compile failed:\n" + (p.stdout + p.stderr)[-6000:])
if p.stderr.strip(): print(p.stderr[-2000:])
recs = [f for d in sys.argv[1:] for f in sorted(glob.glob(os.path.join(d, "ovl212_*.jrec")))]
sys.exit(subprocess.run([exe] + recs).returncode)
