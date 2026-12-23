#!/usr/bin/env python3
"""Two results of the benchmark (F2 > Quality > Benchmark) next to each other: how much work a frame is first, how fast second.

    python tools/bench_compare.py old.json new.json              everything together
    python tools/bench_compare.py                                the two newest in work/benchmarks
    python tools/bench_compare.py old.json new.json --station Flight      one place ("all" = every place)
    ... --all        the rows that did not change too        ... --json       for a script

The work is the same on every PC, so two PCs' files can be compared: their counts should be equal, their speeds are not.
Ends with 0; with 1 when the files cannot be compared, with 2 with --max-more N when a count grew by more than N percent.
"""
import argparse
import glob
import json
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SPEEDS = [("fps", "Average fps"), ("low1", "1% low fps"), ("freeze_ms", "Longest freeze, ms"), ("game_ms", "Game thread, ms a frame"),
          ("gpu_ms", "Graphics card, ms a frame"), ("loading", "Frames with loads waiting, %")]
SMALL = 0.03        # a change below 3% (or below half a thing a frame) is noise


def load(path):
    try:
        with open(path, encoding="utf-8") as f:
            r = json.load(f)
        if r.get("format") != 1 or not isinstance(r.get("stations"), list) or not r["stations"]:
            raise ValueError("not a result of the benchmark")
        return r
    except (OSError, ValueError, AttributeError) as e:
        sys.exit("%s: %s" % (os.path.basename(path), e))


def num(v):
    if v is None:
        return "-"
    for size, mark in ((1e6, " M"), (1e4, " k")):
        if abs(v) >= size:
            return "%.2f M" % (v / 1e6) if mark == " M" else "%.1f k" % (v / 1e3)
    return "%.0f" % v if abs(v) >= 100 else "%.1f" % v


def change(a, b):
    if a is None or b is None:
        return "only in one"
    if a == b:
        return "same"
    if a <= 0 or b > 10 * a:
        return "more"
    return "%+.0f%%" % ((b - a) / a * 100)


def moved(a, b, least=0.5):
    if a is None or b is None:
        return a is not b
    return abs(a - b) >= least and abs(a - b) >= SMALL * max(a, b)


def rows(a, b):
    """[(kind, label, old, new, moved)] of one place"""
    out = []
    wa, wb = a.get("work", {}), b.get("work", {})
    for k in list(wa) + [k for k in wb if k not in wa]:
        out.append(("work", k.replace("_", " "), wa.get(k), wb.get(k), moved(wa.get(k), wb.get(k))))
    for k, label in SPEEDS:
        x, y = (None if s.get(k, -1) < 0 else s.get(k) for s in (a, b))
        if x is not None or y is not None:
            out.append(("speed", label, x, y, moved(x, y, 0.05 if k.endswith("_ms") and k != "freeze_ms" else 0.5)))
    return out


def warnings(a, b):
    w = []
    if a.get("tour") != b.get("tour"):
        w.append("The tours are not the same (a place or a camera point was changed): the counts mean nothing next to each other.")
    for r, n in ((a, "old"), (b, "new")):
        if not r.get("fixed_step"):
            w.append("In the %s run the game's clock was not held: its frames are not the tour's." % n)
    x, y = (r.get("info", {}).get("Time of day in the game") for r in (a, b))
    if x != y:
        w.append("The time of day in the game is not the same (%s, %s): lights and shadows differ." % (x or "not known", y or "not known"))
    return w


def main(argv=None):
    p = argparse.ArgumentParser(description="Two benchmark results next to each other.")
    p.add_argument("files", nargs="*", help="old.json new.json; none = the two newest in work/benchmarks")
    p.add_argument("--station", default="All", help='a place ("Street", "Flight", ...), "all" = every place')
    p.add_argument("--all", action="store_true", help="the rows that did not change too")
    p.add_argument("--json", action="store_true", help="for a script")
    p.add_argument("--max-more", type=float, metavar="PERCENT", help="end with 2 when a count grew by more than this")
    o = p.parse_args(argv)
    files = o.files or sorted(glob.glob(os.path.join(ROOT, "work", "benchmarks", "bench-*.json")))[-2:]
    if len(files) != 2:
        sys.exit("two results are needed (there are %d)" % len(files))
    a, b = load(files[0]), load(files[1])
    names = [s.get("name", "?") for s in b["stations"]]
    if o.station == "all":
        pick = names
    else:
        pick = [n for n in names if n.lower() == o.station.lower()]
        if not pick:
            sys.exit("no place called %r; there are: %s" % (o.station, ", ".join(names)))
    old = {s.get("name"): s for s in a["stations"]}
    ia, ib = a.get("info", {}), b.get("info", {})
    settings = [(k, ia.get(k, "-"), ib.get(k, "-")) for k in list(ia) + [k for k in ib if k not in ia] if ia.get(k) != ib.get(k)]
    result = {"warnings": warnings(a, b), "settings": settings, "stations": {}}
    grew = False
    for n in pick:
        new = next(s for s in b["stations"] if s.get("name") == n)
        r = rows(old.get(n, {}), new)
        result["stations"][n] = [dict(kind=k, name=l, old=x, new=y, moved=m) for k, l, x, y, m in r]
        if o.max_more is not None:
            grew = grew or any(k == "work" and m and x is not None and y is not None and y > x * (1 + o.max_more / 100) for k, l, x, y, m in r)
    if o.json:
        print(json.dumps(result, indent=1))
        return 2 if grew else 0
    print("old: %s   %s" % (a.get("when", "?"), ia.get("Port", "")))
    print("new: %s   %s" % (b.get("when", "?"), ib.get("Port", "")))
    for w in result["warnings"]:
        print("  ! " + w)
    for n in pick:
        new = next(s for s in b["stations"] if s.get("name") == n)
        r = rows(old.get(n, {}), new)
        print("\n%s" % ("Everything together" if n == "All" else n))
        for kind, title in (("work", "Work a frame"), ("speed", "Speed")):
            show = [x for x in r if x[0] == kind and (o.all or x[4])]
            print("  %-30s%12s%12s%14s" % (title, "old", "new", "change"))
            for _, l, x, y, _ in show:
                print("    %-28s%12s%12s%14s" % (l, num(x), num(y), change(x, y)))
            if not show:
                print("    nothing changed by 3% or more")
        x, y = old.get(n, {}).get("limit"), new.get("limit")
        print("    %-28s%s" % ("limited by", x if x == y else "%s -> %s" % (x, y)))
    if settings:
        print("\nOther settings, another PC")
        for k, x, y in settings:
            print("  %-26s%s -> %s" % (k, x, y))
    return 2 if grew else 0


if __name__ == "__main__":
    sys.exit(main())
