"""Build and run test_vk_live_oom on Windows: a resolution change without room for it goes back whole (no GPU, no window).

    python -I test_vk_live_oom_win.py [--out <dir>]
"""
import argparse, os, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_vk_draws_win as vd  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.normpath(os.path.join(HERE, "..", "..", "..", "..", "work", "tmp", "vk_live_oom")))
    a = ap.parse_args(); os.makedirs(a.out, exist_ok=True)
    vd.ThreadPoolExecutor = lambda n: ThreadPoolExecutor(4)
    exe = vd.build(a.out, "test_vk_live_oom.c")
    env = {k: v for k, v in os.environ.items() if not k.startswith("PS3")}
    p = subprocess.run([exe], env=env, capture_output=True, text=True, timeout=120)
    print(p.stdout.strip())
    if p.returncode not in (0, 1): print("exit 0x%X\n%s" % (p.returncode & 0xFFFFFFFF, p.stderr[-2500:]))
    sys.exit(p.returncode)


if __name__ == "__main__":
    main()
