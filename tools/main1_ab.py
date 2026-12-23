"""python tools/main1_ab.py <stderr.log> <the PS3_PC_MAIN1_AB list> [skip first s]: what each change of the main thread is worth

Reads the [main1-ab] lines (one per block of time: block, which changes were on, frames, mean frame in clock ticks) and
solves for every change's share, against a slow drift of the scene. Negative = the change makes the frame shorter."""
import sys, re, math
import numpy as np
log, names = sys.argv[1], [x for x in re.split("[/,]", sys.argv[2])]
skip = float(sys.argv[3]) if len(sys.argv) > 3 else 30
bits = [(n, {"tick": 28, "gfx": 30, "rec": 31}.get(n, i)) for i, n in enumerate(names)]
rows = []
for f in log.split("+"):                                    # several runs: log+log
    one = []
    for line in open(f, encoding="utf-8", errors="replace"):
        m = re.search(r"\[main1-ab\] (\d+) ([0-9A-F]{8}) (\d+) (\d+)", line)
        if m: one.append((int(m[1]), int(m[2], 16), int(m[3]), float(m[4])))
    rows += [r for r in one if (r[0] - one[0][0]) * (1 << 27) / 3.5e9 > skip]
HZ = float(sys.argv[4]) * 1e9 if len(sys.argv) > 4 else 3.5e9
mask = np.array([r[1] for r in rows]); w = np.array([r[2] for r in rows], float); y = np.array([r[3] for r in rows]) / HZ * 1e6
for _ in range(3):                                          # the local mean (+-12 blocks) taken out; outliers dropped
    base = np.array([np.average(y[max(0, i - 12):i + 13], weights=w[max(0, i - 12):i + 13]) for i in range(len(y))])
    ok = np.abs(y / base - 1) < 0.12
    mask, w, y, base = mask[ok], w[ok], y[ok], base[ok]
X = np.array([[1.0] + [1.0 if m >> b & 1 else 0.0 for _, b in bits] for m in mask])
d = y - base; W = np.sqrt(w)
beta, *_ = np.linalg.lstsq(X * W[:, None], d * W, rcond=None)
res = (d - X @ beta) * W
cov = np.linalg.inv((X * W[:, None]).T @ (X * W[:, None])) * (res @ res) / (len(d) - X.shape[1])
print("%d blocks, %d frames, mean frame %.0f us" % (len(d), w.sum(), np.average(y, weights=w)))
for (n, _), b, s in zip(bits, beta[1:], np.sqrt(np.diag(cov))[1:]): print("%-8s %+7.1f us  +- %.1f" % (n, b, s))
print("%-8s %+7.1f us  +- %.1f" % ("all", beta[1:].sum(), math.sqrt(cov[1:, 1:].sum())))
