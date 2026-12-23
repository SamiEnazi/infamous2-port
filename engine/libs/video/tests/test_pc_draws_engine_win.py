"""(pc_draws) Build and run test_pc_draws_engine on Windows (no game, no GPU, about a minute).

    python -I test_pc_draws_engine_win.py [--seeds 1,2,3] [--frames 600] [--out <dir>]

Draw lists through the engine onto a software target: without the native executor (PS3_PC_RENDER=36, every draw through
the register-file engine: the reference), with PS3_PC_DRAWS=0 (every draw where it stands) and =1 (collected,
sorted, instanced), =1 with PS3_PC_DRAWS_SORT=0, =1 with PS3_PC_DRAWS_INST=0: the pictures must be the same.
"""
import argparse, concurrent.futures, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_rsx_draw_delta_win as dw  # noqa: E402


def build(out):
    flags = ["/nologo", "-DPS3RECOMP_RSX_VULKAN", "-DRSX_POST_TEST"] + ["-I" + os.path.join(dw.TK, i) for i in dw.INC] + [
        "/DWIN32", "/D_WINDOWS", "/O2", "/DNDEBUG", "/std:c17", "-MD", "/Z7", "-w", "-fno-strict-aliasing",
        "/clang:-ffp-contract=off", "-msse4.1", "/FI" + os.path.join(dw.TK, r"runtime\platform\win32_posix_min.h")]
    srcs = [os.path.join(HERE, "test_pc_draws_engine.c"), os.path.join(HERE, "delta_test_stubs.c")] + [os.path.join(dw.TK, s) for s in dw.ENGINE]
    base = [f for f in flags if f != "/std:c17"]
    objs = dw.compile_all([(s, dw.lang(["/std:c17"], s)) for s in srcs], base, [], out)
    return dw.link(os.path.join(out, "test_pc_draws_engine.exe"), objs, ["kernel32.lib", "user32.lib", "synchronization.lib", "advapi32.lib"])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seeds", default="1,2,3"); ap.add_argument("--frames", default="600")
    ap.add_argument("--out", default=os.path.join(HERE, "..", "..", "..", "..", "work", "tmp", "pc_draws_engine_test"))
    a = ap.parse_args(); os.makedirs(a.out, exist_ok=True)
    a.frames = str(max(int(a.frames), 650))   # the engine reports after 600: the compare modes read that
    exe = build(a.out); bad = 0
    modes = (("engine", {"PS3_PC_RENDER": "36"}), ("off", {"PS3_PC_DRAWS": "0"}), ("on", {}), ("no sort", {"PS3_PC_DRAWS_SORT": "0"}), ("no instances", {"PS3_PC_DRAWS_INST": "0"}),
             ("no skins", {"PS3_PC_DRAWS_SKIN": "0"}),
             ("no compiled lists", {"PS3_PC_DRAWS_LISTS": "0"}), ("compiled lists compared", {"PS3_PC_DRAWS_LISTS": "2"}),
             ("textures not owned", {"PS3_PC_DRAWS_MATS": "0"}), ("owned textures compared", {"PS3_PC_DRAWS_MATS": "2"}))
    def one(job):                                          # a run of its own, its own log: four at a time
        seed, name, extra = job
        env = {k: v for k, v in os.environ.items() if not k.startswith("PS3")}; env.update({"PS3RECOMP_FX_RES": "full", "PS3_PC_FX": "high"}); env.update(extra)
        log = os.path.join(a.out, "log_%s_%s.txt" % (seed, name.replace(" ", "_")))
        p = subprocess.run([exe, log, seed, a.frames], env=env, capture_output=True, text=True, timeout=600)
        data = open(log, "rb").read(); lines = [l for l in p.stderr.splitlines() if l.startswith(("[lists]", "[draws] per", "[draws] of them", "[draws] mat", "[draws] CHECK", "[pcr-native] executor", "[pcr-native] PS3_PC_DRAWRUN"))]
        return p, data, lines
    jobs = [(seed, name, extra) for seed in a.seeds.split(",") for name, extra in modes]
    with concurrent.futures.ThreadPoolExecutor(4) as ex: done = dict(zip([(j[0], j[1]) for j in jobs], ex.map(one, jobs)))
    for seed in a.seeds.split(","):
        ref = None
        for name, extra in modes:
            p, data, lines = done[seed, name]
            if ref is None: ref = data
            same = p.returncode == 0 and data == ref and data.count(b"present") >= int(a.frames)
            chk = [l for l in lines if " CHECK" in l]
            if "compared" in name and (not chk or any(not l.endswith((" 0 different", "different: 0")) for l in chk)): same = False
            bad += not same
            print("[%s] seed %s, %s: %s" % ("PASS" if same else "FAIL", seed, name, p.stdout.strip().replace("\n", " | ")[-280:]))
            if p.returncode: print("  exit %d\n%s" % (p.returncode, p.stderr[-1500:]))
            elif not same:
                x, y = ref.splitlines(), data.splitlines(); i = next((i for i, (u, v) in enumerate(zip(x, y)) if u != v), min(len(x), len(y)))
                print("  first difference at line %d of %d / %d: %s | %s" % (i, len(x), len(y), x[i:i + 1], y[i:i + 1]))
            if seed == a.seeds.split(",")[0]: print("  " + "\n  ".join(l[:420] for l in lines))
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
