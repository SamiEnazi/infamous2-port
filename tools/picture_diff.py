"""picture_diff.py <folder> [--tour <ini>] [--base on] [--noise on2] [--jobs N]
The pictures of tools/picture_sweep.ps1 (<run>_<station><n>.png): every run against --base. What differs between --base and
--noise (the same settings twice: people, cars, clouds, sparks) is not counted. Into <folder>/diff: <run>.png (its worst places
first: that run | everything on | red = differs) and summary.txt (place x run: pixels that differ, at 640x360)."""
import argparse, os, re, sys, time
from concurrent.futures import ProcessPoolExecutor
import numpy as np
from PIL import Image, ImageDraw

S = (640, 360)
ROWS = 8                                                   # places on a sheet

def load(d, run, n):
    p = os.path.join(d, f'{run}_{n}.png')
    try: return np.asarray(Image.open(p).convert('RGB').resize(S, Image.BOX), dtype=np.int16)
    except OSError: return None                            # not taken, or cut off

def spread(a, r, f):                                       # f over a (2r+1)^2 square, one axis after the other
    for axis in (0, 1):
        b = a
        for k in range(1, r + 1): b = f(f(b, np.roll(a, k, axis)), np.roll(a, -k, axis))
        a = b
    return a

class Ref:                                                 # a picture with the range of values near each pixel
    def __init__(self, a): self.a, self.lo, self.hi = a, spread(a, 2, np.minimum), spread(a, 2, np.maximum)

def off(x, y):                                             # by how much one has what the other has nowhere near (a camera a hair off is nothing)
    return np.maximum(np.maximum(x.a - y.hi, y.lo - x.a), np.maximum(y.a - x.hi, x.lo - y.a)).max(2).clip(0)

def refs(d, base, noise, n):
    b, c = load(d, base, n), load(d, noise, n)
    if b is None: return None, None, None
    b = Ref(b)
    if c is None: return b, None, np.zeros(S[::-1], np.int16)
    c = Ref(c)
    return b, c, spread(off(b, c), 3, np.maximum)

def compare(d, run, n, b, c, nz):
    a = load(d, run, n)
    if a is None: return -1, None, None
    a = Ref(a)
    g = off(a, b)
    if c is not None: g = np.minimum(g, off(a, c))
    bad = (g > 16) & (nz <= 8)
    return int(bad.sum()), a.a, bad

def count_place(job):
    d, base, noise, n, runs = job
    b, c, nz = refs(d, base, noise, n)
    if b is None: return n, {r: -1 for r in runs}, -1
    return n, {r: compare(d, r, n, b, c, nz)[0] for r in runs}, int((nz > 8).sum()) if c is not None else -1

def sheet(job):
    d, base, noise, run, worst, names, out = job
    s = Image.new('RGB', (S[0] * 3, S[1] * len(worst)))
    for i, (n, count) in enumerate(worst):
        b, c, nz = refs(d, base, noise, n)
        _, a, bad = compare(d, run, n, b, c, nz)
        grey = (b.a.sum(2) // 9).astype('uint8')           # the picture, dim, under the red
        m = np.stack([grey, grey, grey], 2); m[bad] = (255, 0, 0)
        row = Image.new('RGB', (S[0] * 3, S[1]))
        for k, im in enumerate((a.astype('uint8'), b.a.astype('uint8'), m)): row.paste(Image.fromarray(im), (S[0] * k, 0))
        ImageDraw.Draw(row).text((6, 6), f'{n} {names.get(n, "")}: {run} | {base} | {count} pixels differ', fill=(255, 255, 0))
        s.paste(row, (0, S[1] * i))
    s.save(out, compress_level=1)

def place_names(tour, ns):
    st = []
    if tour and os.path.exists(tour):
        st = re.findall(r'^\s*\[([^\]]*)\]', open(tour, encoding='utf-8-sig', errors='replace').read(), re.M)
    return {n: f'{st[int(n) // 100]} #{int(n) % 100}' for n in ns if int(n) // 100 < len(st)}

def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('folder'); ap.add_argument('--tour'); ap.add_argument('--base', default='on'); ap.add_argument('--noise', default='on2')
    ap.add_argument('--jobs', type=int, default=min(8, os.cpu_count() or 2))
    o = ap.parse_args()
    t0 = time.time()
    d = o.folder
    found = {}
    for f in os.listdir(d):
        m = re.match(r'^(.+)_(\d{3,4})\.png$', f)
        if m: found.setdefault(m.group(1), set()).add(m.group(2))
    if o.base not in found: sys.exit(f'no pictures of "{o.base}" in {d}')
    runs = sorted(r for r in found if r not in (o.base, o.noise))
    if o.noise not in found: print(f'WARNING: no "{o.noise}" run: what changes by itself is counted as a difference')
    places = sorted(set().union(*found.values()), key=int)
    names = place_names(o.tour, places)
    out = os.path.join(d, 'diff'); os.makedirs(out, exist_ok=True)
    with ProcessPoolExecutor(max(1, o.jobs)) as ex:
        res = {n: (c, z) for n, c, z in ex.map(count_place, [(d, o.base, o.noise, n, runs) for n in places])}
        jobs = []
        for r in runs:
            worst = sorted(((n, res[n][0][r]) for n in places if res[n][0][r] > 0), key=lambda x: -x[1])[:ROWS]
            p = os.path.join(out, f'{r}.png')
            if worst: jobs.append((d, o.base, o.noise, r, worst, names, p))
            elif os.path.exists(p): os.remove(p)
        list(ex.map(sheet, jobs))
    w = max([8] + [len(r) + 1 for r in runs])
    lines = ['pixels that differ from "%s" beyond what changes by itself (640x360 = 230400); "-" = a picture is missing; noisy = what changes by itself' % o.base,
             '%-6s %-22s %8s' % ('pic', 'place', 'noisy') + ''.join('%*s' % (w, r) for r in runs)]
    cell = lambda v: '-' if v < 0 else str(v)
    for n in sorted(places, key=lambda n: -max([res[n][0][r] for r in runs] or [0])):
        lines.append('%-6s %-22s %8s' % (n, names.get(n, '')[:22], cell(res[n][1])) + ''.join('%*s' % (w, cell(res[n][0][r])) for r in runs))
    lines.append('')
    for r in runs:
        v = [res[n][0][r] for n in places]
        lines.append(f'{r}: worst {max(v)}, places over 500 pixels: {sum(x > 500 for x in v)}, missing: {sum(x < 0 for x in v)}')
    open(os.path.join(out, 'summary.txt'), 'w', encoding='utf-8').write('\n'.join(lines) + '\n')
    print('\n'.join(lines[-len(runs):] if runs else lines))
    print(f'{len(places)} places x {len(runs)} runs in {time.time() - t0:.1f} s: {out}')

if __name__ == '__main__': main()
