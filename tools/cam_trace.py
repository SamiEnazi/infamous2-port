#!/usr/bin/env python3
"""Does the camera's shake or sway stand still for some pictures and then jump? (GitHub issue 218)

    PS3_CAM_TRACE=<file> in a run with a sprint, then:  python tools/cam_trace.py <file> [<file> ...]

The recorder (engine/libs/game/inf2_debug_world.c) writes one row a drawn picture. The shake is what the picture is taken with against
the camera's own matrix. Smooth: it is another one in every picture. Exit code 1 when it was held in more than 1 of 10 while it moved,
2 when there was no shake to look at.
"""
import sys

import numpy as np

ROW = 34


def held(path):
    a = np.fromfile(path, dtype="<f4")
    a = a[: len(a) // ROW * ROW].reshape(-1, ROW).astype(float)
    w = a[:, 30:33] / np.maximum(np.linalg.norm(a[:, 30:33], axis=1, keepdims=True), 1e-9)
    s = np.concatenate([(w - a[:, 8:11]) * 1e4, a[:, 27:30] - a[:, 5:8]], axis=1)         # the way ahead (1e-4), the eye (cm)
    plays = (a[:-1, 3] > 0) & (a[1:, 3] > 0)
    size = np.abs(s[:, :3]).max(1)
    step = np.abs(np.diff(s[:, :3], axis=0)).max(1)
    # it moves here: over the 12 pictures round this one it goes a way that shows
    way = np.convolve(step, np.ones(12), "same")
    on = plays & (size[1:] > 3.0) & (size[:-1] > 3.0) & (way > 12.0)
    n = int(on.sum())
    still = int((on & (step < 0.02 * way / 12.0 + 1e-3)).sum())
    return len(a), n, still, float(step[on].max()) if n else 0.0


def main():
    worst = 0
    for f in sys.argv[1:]:
        rows, n, still, most = held(f)
        if n < 100:
            print("?      camera sway      %s: %d pictures, only %d with a moving sway: no answer" % (f, rows, n))
            worst = max(worst, 2)
            continue
        bad = still * 10 > n
        print("%s camera sway      %s: held still in %d of %d pictures while it moved, biggest step %.1f (1/10000 rad)" % ("FAULT " if bad else "ok    ", f, still, n, most))
        worst = max(worst, 1 if bad else 0)
    return worst


if __name__ == "__main__":
    sys.exit(main())
