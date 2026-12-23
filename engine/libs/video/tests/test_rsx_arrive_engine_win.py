"""(city-keep) Build and run test_rsx_arrive_engine on Windows (no game run, no GPU): the draw engine with
PS3_PC_ARRIVE_AHEAD off and on must draw the same triangles; on, a block's first picture comes from kept buffers.

    python -B -I test_rsx_arrive_engine_win.py [--out <dir>]
"""
import argparse, os, re, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_rsx_draw_delta_win as dw  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(HERE, *[".."] * 4, "work", "tmp", "rsx_arrive_engine"))
    out = os.path.abspath(ap.parse_args().out)
    os.makedirs(out, exist_ok=True)
    base = ["/nologo", "-DPS3RECOMP_RSX_VULKAN", "/DWIN32", "/D_WINDOWS", "/O2", "/DNDEBUG", "-MD", "/Z7", "-w", "-fno-strict-aliasing",
            "/clang:-ffp-contract=off", "-msse4.1", "/FI" + os.path.join(dw.TK, r"runtime\platform\win32_posix_min.h")]
    srcs = [os.path.join(HERE, "test_rsx_arrive_engine.c"), os.path.join(HERE, "delta_test_stubs.c")] + [os.path.join(dw.TK, s) for s in dw.ENGINE]
    objs = dw.compile_all([(s, ["-std:c++20", "/EHsc"] if s.endswith(".cpp") else ["/std:c17"]) for s in srcs], base,
                          ["-I" + os.path.join(dw.TK, i) for i in dw.INC], out)
    exe = dw.link(os.path.join(out, "test_rsx_arrive_engine.exe"), objs, ["kernel32.lib", "user32.lib", "synchronization.lib", "advapi32.lib"])
    logs, rc = [], 0
    for on in ("0", "1"):
        env = {k: v for k, v in os.environ.items() if not k.startswith(("PS3RECOMP_", "PS3_"))}
        env["PS3_PC_ARRIVE_AHEAD"] = on
        log = os.path.join(out, "draws%s.txt" % on)
        r = subprocess.run([exe, log], env=env, capture_output=True, text=True, timeout=300)
        if r.returncode:
            sys.exit("exit 0x%X\n%s" % (r.returncode & 0xFFFFFFFF, (r.stdout + r.stderr)[-2500:]))
        kept, of = map(int, re.search(r"(\d+) of (\d+) draws", r.stdout).groups())
        print("PS3_PC_ARRIVE_AHEAD=%s: %s" % (on, r.stdout.strip()))
        rc |= (kept != 0) if on == "0" else (kept < of * 0.8)
        logs.append([x for x in open(log).read().splitlines() if x.startswith(("draw", "round"))])
    a, b = logs
    diff = sum(x != y for x, y in zip(a, b)) + abs(len(a) - len(b))
    bad = sum(x.endswith(" BAD") for x in a + b)
    print("%d draws compared, %d differ, %d bad" % (len(a), diff, bad))
    print("FAILED" if rc or diff or bad else "ok")
    sys.exit(1 if rc or diff or bad else 0)


if __name__ == "__main__":
    main()
