"""python -I tests/setup/test_low_memory.py: with too little memory the build gets slower, it does not stop.
build_module.py's Slots (fewer compiles at once, the same file again) and game_source.py's read_patiently (the copy)."""
import concurrent.futures
import importlib.util
import os
import threading
import time

TOOLS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "tools")
bad = 0


def load(name):
    spec = importlib.util.spec_from_file_location(name, os.path.join(TOOLS, name + ".py"))
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


def check(ok, what, *more):
    global bad
    bad += not ok
    print(("ok    " if ok else "FAILED ") + what, *(more if not ok else ()))


def build(b, jobs, room, files=24, rc=1, said="Couldn't execute program: The paging file is too small for this operation to complete.  (0x5AF)", broken=()):
    """files compiled `jobs` at once on a PC with room for `room` -> (results, the most that ran well at once, starts)"""
    lock, now, most, starts = threading.Lock(), [0], [0], [0]

    def one(i):
        with lock:
            now[0] += 1
            starts[0] += 1
            fits = now[0] <= room
            if fits:
                most[0] = max(most[0], now[0])
        time.sleep(0.01)
        with lock:
            now[0] -= 1
        if i in broken:
            return i, 0, 1, "error: use of undeclared identifier", []
        return (i, 0, 0, "", []) if fits else (i, 0, rc, said, [])
    slots = b.Slots(jobs)
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as ex:
        out = [f.result() for f in [ex.submit(slots.run, lambda i=i: one(i), f"file {i}") for i in range(files)]]
    return out, most[0], starts[0]


def main():
    b, g = load("build_module"), load("game_source")
    b.time.sleep = lambda s, real=time.sleep: real(min(s, 0.01))      # (the same module object as here)
    for jobs, room in ((11, 11), (11, 4), (11, 1), (2, 1), (1, 1)):
        out, most, starts = build(b, jobs, room)
        check(all(r and r[2] == 0 for r in out) and most <= room, f"{jobs} at once, room for {room}: every file is compiled", out)
        if jobs <= room:
            check(starts == 24, "with room enough nothing is compiled twice", starts)
    out, _, _ = build(b, 4, 2, rc=-9, said="")
    check(all(r[2] == 0 for r in out), "ended by Linux for its memory: again too")
    out, _, starts = build(b, 4, 4, broken=(3,))
    check([r[0] for r in out if r[2]] == [3] and starts == 24, "a real error is not tried again", starts)
    out, _, starts = build(b, 3, 0, files=2, said="clang: error: clang frontend command failed due to signal")
    check(all(r[2] for r in out) and starts == 2 * 3, "a compiler that always crashes: two more tries, then the error", starts)
    out, _, starts = build(b, 3, 0, files=2)
    check(all(r[2] for r in out) and starts == 2 * b.Slots.TRIES, "never any memory: it ends, with the error", starts)
    s = b.Slots(1)
    s.end()
    check(s.run(lambda: 1 / 0, "x") is None, "after the end nothing starts any more")
    left = [3]

    def read(at, n):
        if left[0]:
            left[0] -= 1
            raise MemoryError
        return b"x" * n
    check(len(g.read_patiently(read, 0, 8 << 20)) == 1 << 20, "the copy waits for memory and goes on in smaller pieces")
    check(len(g.read_patiently(read, 0, 8 << 20)) == 8 << 20, "with memory it reads whole pieces")
    print("FAILED" if bad else "all passed")
    return 1 if bad else 0


raise SystemExit(main())
