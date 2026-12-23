"""What tools\\live_settings.ps1's run did: per change of a setting its picture, its rebuild and the errors after it.

    python tools/live_settings_report.py <recording> [--steps <the run's steps file>]

Writes <recording>/live_settings.png (all pictures on one sheet). Exit 0 = every picture there, no error, a clean end.
Needs PIL and numpy: run with plain `python` (not -I).
"""
import argparse, glob, json, os, re, sys
import numpy as np
from PIL import Image, ImageDraw

# lines that mean something is wrong. Left out: DLSS's own lines ("] ngx:": "failed to load" is its normal search for model
# updates), files the game looks for and does not need.
BAD = re.compile(r"VkResult -|\(-\d+\)|FAILED|[Dd]evice[ _]lost|DEVICE_LOST|GRAPHICS DRIVER STOPPED|no display image|"
                 r"video memory (?:for|is full)|no video memory|out of video memory|[a-z] failed\b|translation failed|no command buffer|"
                 r"draw skipped|pipeline skipped|could not be made|\bcrash|access violation|unhandled exception|expected <", re.A)
OK = re.compile(r"\] ngx:|open FAILED|\b0 failed|built \d+, failed 0|failed 0\b|cannot write .*\.spv|fps checks failed")
CHANGE = re.compile(r"\[live\] test: [\d.]+ s, (\S+) \((live|next start)\)|\[overlay\] quality preset: (\w+)|window swapchain (\d+x\d+)")


def lines(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        for l in f:
            ms, _, t = l.rstrip("\r\n").partition("\t")
            if ms.isdigit(): yield int(ms), t


def thumb(im):
    return np.asarray(im.convert("RGB").resize((64, 36), Image.BOX), dtype=float)


# still parts of the save's first view (of 1600x900): the green cross, the neon sign, the wall, the street lamp
STILL = ((20, 130, 700, 785), (240, 300, 785, 920), (180, 430, 110, 590), (35, 120, 1175, 1395))


def shift(a, b):
    """How far b is shifted against a, in pixels (least squares on the slopes, to a hundredth)."""
    d = np.zeros(2)
    ys, xs = np.mgrid[2:a.shape[0] - 2, 2:a.shape[1] - 2].astype(float)
    for _ in range(10):
        y = np.clip(ys + d[1], 0, a.shape[0] - 1.001); x = np.clip(xs + d[0], 0, a.shape[1] - 1.001)
        y0 = y.astype(int); x0 = x.astype(int); fy = y - y0; fx = x - x0
        bi = b[y0, x0] * (1 - fy) * (1 - fx) + b[y0, x0 + 1] * (1 - fy) * fx + b[y0 + 1, x0] * fy * (1 - fx) + b[y0 + 1, x0 + 1] * fy * fx
        gy, gx = np.gradient(bi); e = a[2:-2, 2:-2] - bi
        m = np.array([[(gx * gx).sum(), (gx * gy).sum()], [(gx * gy).sum(), (gy * gy).sum()]])
        if abs(np.linalg.det(m)) < 1e-6: return d
        d = np.clip(d + np.linalg.solve(m, [(gx * e).sum(), (gy * e).sum()]), -8, 8)
    return d


def shake(rec, name):
    """The largest jump of the still parts between two frames in a row, in pixels of a 1600 wide window; None = no frames, -1 = not
    all of one size. A step of the dynamic resolution moves them by up to 0.5 (its width is rounded: 1067 for 1066.67)."""
    f = sorted(glob.glob(os.path.join(rec, "clip_%s_*.png" % name)))
    if len(f) < 3: return None
    g = [np.asarray(Image.open(p).convert("L"), dtype=float) for p in f]; k = g[0].shape[1] / 1600.0; worst = 0.0
    if any(x.shape != g[0].shape for x in g): return -1.0
    for p, q in zip(g, g[1:]):
        v = [shift(*(x[int(t * k):int(b * k), int(l * k):int(r * k)] for x in (p, q))) for t, b, l, r in STILL]
        worst = max(worst, float(np.hypot(*np.median(v, axis=0))) / k)
    return worst


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("rec"); ap.add_argument("--steps", default="")
    a = ap.parse_args()
    log = os.path.join(a.rec, "stderr_live.tsv")
    if not os.path.exists(log): sys.exit("no %s: the game did not start" % log)
    ev, bad, rebuilt, drs, end = [], [], [], 0, 0
    for ms, t in lines(log):
        end = ms
        m = CHANGE.search(t)
        if m and m.group(4) and not ev: continue                       # the window's first one
        if m: ev.append((ms, m.group(1) or (m.group(3) and "quality=" + m.group(3)) or "window " + m.group(4), m.group(2) or "live"))
        if "[live] internal" in t: rebuilt.append((ms, t.split("[live] ", 1)[1]))
        if "[drs] internal" in t: drs += 1
        if BAD.search(t) and not OK.search(t): bad.append((ms, t))
    shots, notes, anchor = [], [], None
    drv = os.path.join(a.rec, "driver.tsv")
    if os.path.exists(drv):
        for l in open(drv, encoding="utf-8", errors="replace"):
            p = l.rstrip("\r\n").split("\t")
            if len(p) < 3 or not p[0].isdigit(): continue
            if p[1] == "shot": shots.append((int(p[0]), p[2]))
            if p[1] == "anchor": anchor = int(p[2])
            if p[1] in ("TIMEOUT", "error", "gone") or (p[1] == "stop" and not p[2].startswith("close:")) or "no clean exit" in p[2]:
                notes.append("driver: %s %s" % (p[1], p[2]))
    wrong, tiles, base, last, shaken = [], [], None, None, []
    prev = 0
    print("%-22s %-11s %6s %6s  %s" % ("picture", "size", "light", "change", "settings changed before it | rebuilds | errors"))
    for ms, name in shots:
        path = os.path.join(a.rec, "shot_%s.png" % name)
        did = [e for e in ev if prev < e[0] <= ms]
        reb = [r for r in rebuilt if prev < r[0] <= ms]
        err = [b for b in bad if prev < b[0] <= ms]
        prev = ms
        flag, size, light, diff = [], "-", 0.0, 0.0
        if os.path.exists(path):
            im = Image.open(path); size = "%dx%d" % im.size
            t = thumb(im); light = t.mean()
            if base is None: base = t
            diff = np.abs(t - base).mean()
            if light < 4 or t.std() < 3: flag.append("BLACK OR EMPTY")
            if last is not None and last.shape == t.shape and np.array_equal(last, t): flag.append("THE SAME PICTURE AS BEFORE")
            if diff > 30: flag.append("LOOKS DIFFERENT")
            last = t
            sh = shake(a.rec, name)
            if sh is not None: shaken.append((name, sh))
            if sh is not None and sh > 0.7: flag.append("SHAKES %.1f px" % sh)
            if sh == -1.0: flag.append("FRAMES OF TWO SIZES")
            s = im.convert("RGB").resize((480, 270), Image.BILINEAR)
            ImageDraw.Draw(s).text((6, 4), "%s  %s  %s" % (name, size, " ".join(flag)), fill=(255, 255, 0), stroke_width=2, stroke_fill=(0, 0, 0))
            tiles.append(s)
        else: flag.append("NO PICTURE")
        wrong += ["%s: %s" % (name, f) for f in flag]
        print("%-22s %-11s %6.1f %6.1f  %s | %d | %d %s" % (name, size, light, diff, ", ".join(e[1] + ("" if e[2] == "live" else " (NEXT START)") for e in did) or "-",
                                                      len(reb), len(err), " ".join(flag)))
    if tiles:
        w = 5; sheet = Image.new("RGB", (480 * w, 270 * ((len(tiles) + w - 1) // w)))
        for i, s in enumerate(tiles): sheet.paste(s, (480 * (i % w), 270 * (i // w)))
        sheet.save(os.path.join(a.rec, "live_settings.png")); print("\nsheet: %s" % os.path.join(a.rec, "live_settings.png").replace("/", os.sep))
    if shaken: print("\nlargest jump of the still parts between two frames in a row, pixels: " + ", ".join("%s %.2f" % s for s in shaken))
    print("\nrebuilds of the picture's targets: %d; dynamic resolution moved %d times" % (len(rebuilt), drs))
    for ms, t in rebuilt: print("  %7.1f s  %s" % (ms / 1000.0, t[:230]))
    if a.steps:
        st = [l.strip() for l in open(a.steps, encoding="utf-8")]
        want = sum(l.startswith("shot ") for l in st); asked = sum(l.startswith("wait ") and "swapchain" not in l for l in st); done = sum(not e[1].startswith("window ") for e in ev)
        if len(shots) != want: notes.append("%d of %d pictures: the run ended early" % (len(shots), want))
        if done < asked: notes.append("%d of %d changes were made" % (done, asked))
    in_play = [e[0] for e in ev if e[1].startswith("quality=")]
    if anchor and in_play and in_play[0] < anchor: notes.append("the level loaded slowly: the first changes meant for play came during the load (%.0f s, play from %.0f s)" % (in_play[0] / 1000.0, anchor / 1000.0))
    rj = os.path.join(a.rec, "run.json")
    if os.path.exists(rj):
        j = json.load(open(rj, encoding="utf-8-sig"))
        if j.get("exit_code") not in (0, None) or not j.get("exited_by_itself", True): notes.append("the game's end: exit code %s, by itself: %s" % (j.get("exit_code"), j.get("exited_by_itself")))
    else: notes.append("no run.json: the run did not come to its end")
    print("\nerror lines: %d" % len(bad))
    seen = {}
    for ms, t in bad:
        k = re.sub(r"\d+", "N", t)[:90]; seen.setdefault(k, [0, ms, t]); seen[k][0] += 1
    for n, ms, t in sorted(seen.values(), key=lambda v: v[1])[:40]:
        before = [e[1] for e in ev if e[0] <= ms]
        print("  %4dx from %7.1f s (after %s): %s" % (n, ms / 1000.0, before[-1] if before else "the start", t[:200]))
    for n in notes + wrong: print("  !! " + n)
    good = shots and not bad and not wrong and not notes
    print("\nRESULT: %s (%d changes, %d pictures, %d error lines, log to %.0f s)" % ("ok" if good else "LOOK AT IT", len(ev), len(tiles), len(bad), end / 1000.0))
    sys.exit(0 if good else 1)


if __name__ == "__main__":
    main()
