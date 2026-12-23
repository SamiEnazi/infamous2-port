#!/usr/bin/env python3
"""The frame-rate lab's files next to each other (PS3_FPSLAB, engine/include/ps3emu/pc_fpslab.h): is the game the same at every frame rate?

    python tools/fpslab_compare.py                         every fpslab-*.tsv in work/benchmarks
    python tools/fpslab_compare.py fpslab-60.tsv fpslab-60-b.tsv fpslab-30.tsv fpslab-120.tsv
                                                           these; the rate is read from the file. fpslab-60-b.tsv is the noise file: a second
                                                           run of a rate (PS3_FPSLAB_TAG=b). Without it in the list the noise is not known
    ... --ref 60      what the others are compared with (default 60)        ... --limit 3     percent (default 3)
    ... --scene jump  one scene (can be given again)                        ... --marked      only the rows that are marked
    ... --json        for a script                                          ... --strict      end with 2 when something is marked

Two files of the same rate (PS3_FPSLAB_TAG=b) show how much a number changes by itself: the noise. A difference is marked
  !  it is more than the limit, more than the noise, and more than the measuring itself can make of it
  ~  it is more than the limit, but no more than the noise or than the measuring can tell (a time is known to one frame, or to 1/30 s
     when it is read from the rows; the place where something flying explodes to the way it flies in a frame; the slide after a run to
     the way he runs in a frame, for the game hears of the stick a frame after it was let go): measure again
Without two files of a rate the noise is not known, and the first line of the table says so.

SCENE NOT VALID instead of numbers: Cole did not do the thing in that file (he did not jump, the blast hit nothing), or his own time did
not go with the lab's clock, or the scene took more than 5 % longer or shorter than it says (a PC that cannot draw that many frames; not
for files of PS3_FPSLAB_FAST=1). It says why, and what the script pressed and the game saw of it. --strict ends with 2 for that too.
A delay after a press counts from the frame in which the game read the press; "the game reads it after" is the way there.
"""
import argparse
import glob
import json
import math
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TIME, EXACT, LENGTH, OTHER = "s", "ms", "cm", ""      # EXACT: a time that is worked out of the places, not known to a frame only
ROWS = 1 / 30 + 0.002                                   # from one row of the file to the next; at 1000 fps a row is up to 1 ms late
RUN_LET_GO, TAPS_END, PRESS_JUMP, PRESS_RUNJUMP, PRESS_SHOT = 2.0, 3.1, 0.2, 1.2, 20 / 30     # the script in pc_fpslab.c
PUSHED = 0.2                                            # when the lab pushes the falling person (pc_fpslab.c PUSH_AT)


class Run:
    """one file"""

    def __init__(self, path, text):
        self.path, self.fps, self.columns = path, 0, []
        self.rows, self.events, self.about, self.switches = {}, {}, [], {}
        self.stopped, self.complete, self.frames, self.pads, self.unready = None, False, {}, {}, {}
        self.pace = ""                                  # "real" or "fast"; the first files do not say it (see below)
        for line in text.splitlines():
            part = line.split("\t")
            if line.startswith("#"):
                word = line[1:].split()
                if len(word) >= 2 and word[0] == "fps":
                    self.fps = int(word[1])
                elif len(word) >= 2 and word[0] == "pace":
                    self.pace = word[1]
                elif word[:1] == ["complete"]:
                    self.complete = True
                elif word[:1] == ["stopped"]:
                    self.stopped = " ".join(word[1:])
                elif word[:1] == ["switch"]:
                    k, _, v = " ".join(word[1:]).partition("=")
                    self.switches[k] = v
                elif word[:1] == ["frames"] and len(word) >= 9:
                    self.frames[word[1]] = {"frames": int(word[2]), "wrong": int(word[4]), "scaled": int(word[6]), "real": float(word[8]),
                                            "own": int(word[10]) if len(word) >= 13 else None, "least": float(word[12]) if len(word) >= 13 else None,
                                            "by": int(word[14]) if len(word) >= 17 else -1, "longest": float(word[16]) if len(word) >= 17 else 0.0,
                                            "falling": int(word[18]) if len(word) >= 19 else 0}      # (then "scaled" is without them)
                elif word[:1] == ["pad"] and len(word) >= 24:    # what the script pressed, what the game saw of it
                    self.pads[word[1]] = [{"bits": w[1], "from": float(w[3]), "for": float(w[5]), "stick": math.hypot(float(w[7]), float(w[8])), "stick_from": float(w[10])}
                                          for w in (word[2:13], word[13:24])]
                elif word and word[0] in ("missing", "unready", "events", "cheats", "picked", "cut"):
                    self.about.append(" ".join(word))
                    if word[0] == "unready" and len(word) >= 11:
                        self.unready[word[1]] = abs(math.remainder(float(word[7]) - float(word[10]), 2 * math.pi))
            elif line.startswith("!") and len(part) >= 8:
                try:
                    self.events.setdefault(part[0][1:], []).append(
                        {"t": float(part[1]), "what": part[2], "value": float(part[3]), "at": [float(x) for x in part[4:7]], "key": part[7]})
                except ValueError:
                    continue
            elif part[0] == "scene":
                self.columns = part
            elif self.columns and len(part) >= 21:
                r = self.row(part)
                if r:
                    self.rows.setdefault(part[0], []).append(r)
        if not self.fps or not self.rows:
            raise ValueError("not a file of the frame-rate lab")
        if not self.pace and self.frames and all(abs(f["real"] * self.fps / max(1, f["frames"]) - 1.0) <= 0.05 for f in self.frames.values()):
            self.pace = "real"                          # (made with a frame limit)

    def row(self, part):
        fixed = self.columns.index("id1") if "id1" in self.columns else len(self.columns)
        r, things = {}, []
        try:
            for name, v in zip(self.columns[1:fixed], part[1:fixed]):
                r[name] = int(v, 16) if name in ("buttons", "pad_held") else float(v)
            for i in range(fixed, len(part) - 6, 7):
                x = part[i:i + 7]
                things.append({"id": x[0], "class": int(x[1]), "body": int(x[2]), "at": [float(v) for v in x[3:6]], "speed": float(x[6])})
        except ValueError:
            return None                                 # a line cut short (the game was killed while it was written)
        if not all(math.isfinite(v) for v in r.values()):
            return None
        r["things"] = things
        return r

    def of(self, scene, what):
        return [e for e in self.events.get(scene, []) if e["what"] == what]

    def read(self, scene, press):
        """when the game had read what was pressed at that time (the first files do not say it: the press itself)"""
        return next((e["t"] for e in self.of(scene, "read") if press - 0.0011 <= e["t"] < press + 1.0), press)

    def cole(self, scene):
        s = self.of(scene, "start")
        return s[0]["key"] if s else ""


def dist(a, b, n=3):
    return math.sqrt(sum((a[i] - b[i]) ** 2 for i in range(n)))


def place(r):
    return [r["x"], r["y"], r["z"]]


def at_time(rows, t, get):
    """the value at a time, a straight line between two rows"""
    before = None
    for r in rows:
        if r["t"] >= t - 1e-6:
            if before is None or r["t"] - before["t"] < 1e-9:
                return get(r)
            k = min(1.0, max(0.0, (t - before["t"]) / (r["t"] - before["t"])))
            return get(before) + (get(r) - get(before)) * k
        before = r
    return get(rows[-1])


def where(rows, t):
    return [at_time(rows, t, lambda r, k=k: r[k]) for k in "xyz"]


def slope(rows, t0, t1, get):
    """how fast a value changes: the straight line that fits best"""
    p = [(r["t"], get(r)) for r in rows if t0 - 1e-6 <= r["t"] <= t1 + 1e-6]
    if len(p) < 3:
        return None
    mt, mv = sum(x for x, _ in p) / len(p), sum(y for _, y in p) / len(p)
    d = sum((x - mt) ** 2 for x, _ in p)
    return sum((x - mt) * (y - mv) for x, y in p) / d if d > 0 else None


def speed_over(rows, span=0.2):
    """[(time, speed on the ground plan)] over a span: a thing that moves in steps of 30 or 15 a second reads right"""
    out, j = [], 0
    for r in rows:
        while j < len(rows) and r["t"] - rows[j]["t"] > span + 1e-6:
            j += 1
        a = rows[max(0, j)]
        if r["t"] - a["t"] >= span * 0.9:
            out.append((r["t"], math.hypot(r["x"] - a["x"], r["y"] - a["y"]) / (r["t"] - a["t"])))
    return out


def air(run, scene):
    """the longest time in the air: (from, to or None, top height above the start, ground distance)"""
    best, off, top = None, None, None
    for e in run.events.get(scene, []):
        if e["what"] == "off_ground":
            off, top = e, None
        elif e["what"] == "top":
            top = e
        elif e["what"] == "on_ground" and off:
            t = e["t"] - off["t"]
            if best is None or t > best[1]["t"] - best[0]["t"]:
                best = (off, e, top)
            off = None
    return best


def left(run, scene, off):
    """(height of the ground he left, by how much the lab saw it late). The lab sees it by his own speed, and the game writes that down a
    frame after he moved: the place of "off_ground" is then one step up already (21 cm at 30 fps, 2 cm at 300), which made a jump look
    lower the fewer frames there are. The landing is seen two frames late."""
    stood = [r for r in run.rows.get(scene, []) if r["t"] < off["t"] - 1e-4]
    if stood and off["at"][2] - stood[-1]["z"] > 300.0 / run.fps:
        return stood[-1]["z"], 1.0 / run.fps
    return off["at"][2], 0.0


def path(run, scene):
    """(height, ms in the air, way over the ground) of the curve he flies: the parabola through the rows in the air, wherever between two frames he left and landed"""
    rows = run.rows.get(scene, [])
    ground = rows[0]["z"]
    p = [(r["t"], r["z"] - ground) for r in rows if r["z"] - ground > 20.0]
    if len(p) < 8 or p[-1][0] - p[0][0] > len(p) / 30.0 + 0.01:     # (twice in the air: no one curve)
        return None
    mid = (p[0][0] + p[-1][0]) / 2
    n = [[0.0] * 4 for _ in range(3)]
    for t, z in p:
        x = (1.0, t - mid, (t - mid) ** 2, z)
        for i in range(3):
            for k in range(4):
                n[i][k] += x[i] * x[k]
    for i in range(3):                                  # three equations, three unknowns
        if abs(n[i][i]) < 1e-12:
            return None
        n[i] = [v / n[i][i] for v in n[i]]
        for k in range(3):
            if k != i:
                n[k] = [a - n[k][i] * b for a, b in zip(n[k], n[i])]
    c, b, a = (n[i][3] for i in range(3))
    if a > -100.0 or max(abs(a * (t - mid) ** 2 + b * (t - mid) + c - z) for t, z in p) > 5.0:
        return None
    top = c - b * b / (4 * a)
    long = 2.0 * math.sqrt(top / -a)
    return top, 1000.0 * long, dist(where(rows, p[0][0]), where(rows, p[-1][0]), 2) / (p[-1][0] - p[0][0]) * long      # (his speed in the air: the take-off is no part of it)


def jump_numbers(run, scene, press):
    a = air(run, scene)
    if not a or not a[2] or a[2]["at"][2] - a[0]["at"][2] < 20.0:
        return None
    off, on, top = a
    ground, late = left(run, scene, off)
    return [("height", LENGTH, top["at"][2] - ground), ("time in the air", TIME, on["t"] - off["t"] - late), ("time to the top", TIME, top["t"] - off["t"] + late),
            ("distance", LENGTH, dist(off["at"], on["at"], 2)), ("press to leaving the ground", TIME, off["t"] - late - run.read(scene, press)),
            ("the game reads it after", TIME, run.read(scene, press) - press)] + \
        [x for c in [path(run, scene)] if c for x in (("his curve: height", LENGTH, c[0]), ("his curve: in the air", EXACT, c[1]), ("his curve: distance", LENGTH, c[2]))]


def do_jump(run, rows):
    return jump_numbers(run, "jump", PRESS_JUMP)


def do_shortjump(run, rows):
    return jump_numbers(run, "shortjump", PRESS_JUMP)


def do_longjump(run, rows):
    return jump_numbers(run, "longjump", PRESS_JUMP)


def do_runjump(run, rows):
    m = jump_numbers(run, "runjump", PRESS_RUNJUMP)
    return m and m + [("speed before it", "cm/s", dist(where(rows, 1.1), where(rows, 0.8), 2) / 0.3)]


def do_run(run, rows):
    v = speed_over(rows)
    top = max((s for _, s in v), default=0.0)
    if top < 50.0:
        return None
    fast = next(t for t, s in v if s >= 0.9 * top)
    go = where(rows, RUN_LET_GO)
    end = place(rows[-1])
    stop = next((r["t"] for r in rows if r["t"] >= RUN_LET_GO and dist(place(r), end, 2) < 1.0), rows[-1]["t"])
    return [("top speed", "cm/s", top), ("time to 90% of it", TIME, fast, ROWS), ("ran in 2 s", LENGTH, dist(place(rows[0]), go, 2)),
            ("slides after letting go", LENGTH, dist(go, end, 2), top / run.fps), ("time to stand", TIME, stop - RUN_LET_GO, ROWS)]


def do_fall(run, rows):
    on = run.of("fall", "on_ground")
    if not on or on[0]["t"] < 0.3:
        return None
    t = on[0]["t"]
    return [("time of the fall", TIME, t), ("height", LENGTH, rows[0]["z"] - on[0]["at"][2])] + \
           [("fallen after %g s" % s, LENGTH, rows[0]["z"] - where(rows, s)[2]) for s in (1.0, 1.5) if s < t] + [("speed after 1 s", "cm/s", -(slope(rows, 0.8, 1.2, lambda r: r["z"]) or 0.0)),
            ("fastest", "cm/s", max(-r["vz"] for r in rows if r["t"] <= t + 0.05)),
            ("forward while falling", LENGTH, dist(place(rows[0]), on[0]["at"], 2))]


def do_climb(run, rows):
    on = run.of("climb", "climb_on")
    if not on:
        return None
    t0, off = on[0]["t"], [e["t"] for e in run.of("climb", "climb_off") if e["t"] > on[0]["t"]]
    t1 = min(off + [rows[-1]["t"]])
    m = [("takes hold after", TIME, t0), ("highest", LENGTH, max(r["z"] for r in rows) - rows[0]["z"])]
    v = slope(rows, t0 + 0.4, min(t1, t0 + 2.4), lambda r: r["z"])
    return m + ([("climbing speed", "cm/s", v)] if v is not None else [])


def turned(rows):
    out, was, all_ = [], None, 0.0
    for r in rows:
        if was is not None:
            all_ += (r["cam_yaw"] - was + math.pi) % (2 * math.pi) - math.pi
        was = r["cam_yaw"]
        out.append(dict(t=r["t"], a=all_))
    return out


def do_camera(run, rows):
    y = turned(rows)
    a = at_time(y, 1.35, lambda r: r["a"])
    b = at_time(y, 2.5, lambda r: r["a"])
    if abs(a) < 0.05:
        return None
    deg = math.degrees
    lag = 1.0 / run.fps                                 # the camera in a row is the last frame's
    return [("turn, full stick for 1 s", "deg", abs(deg(a))), ("speed, full stick", "deg/s", abs(deg(slope(y, 0.4 + lag, 0.95 + lag, lambda r: r["a"]) or 0.0))),
            ("turn, half stick for 1 s", "deg", abs(deg(b - a))), ("up and down meanwhile", "deg", abs(deg(rows[-1]["cam_pitch"] - rows[0]["cam_pitch"])))]


def do_bolts(run, rows):
    me = run.cole("bolts")
    shot = [e["t"] for e in run.of("bolts", "power") if 0 <= e["value"] <= 9 and e["key"] in (me, "00000000")]
    used = sum(max(0.0, a["energy"] - b["energy"]) for a, b in zip(rows, rows[1:]))
    if not shot and used <= 0:
        return None
    m = [("energy used", OTHER, used)]
    taps = [e for e in run.of("bolts", "read") if 0.4 < e["t"] < TAPS_END]
    if taps:
        m.append((TAPS, "taps", sum(e["key"] == taps[0]["key"] for e in taps)))
    if shot:
        held = [t for t in shot if t >= TAPS_END]
        m = [("shots, tapped", "shots", len(shot) - len(held)), ("shots, held", "shots", len(held)), ("first shot after", TIME, shot[0] - run.read("bolts", 0.5)),
             ("the game reads it after", TIME, run.read("bolts", 0.5) - 0.5)] + m + \
            [("energy a shot", OTHER, used / len(shot))]
        if len(held) > 2:
            m.append(("time between two, held", TIME + "/shot", (held[-1] - held[0]) / (len(held) - 1)))
    return m


def do_grenade(run, rows):
    thrown = run.of("grenade", "thrown")
    if not thrown:
        return None
    a = thrown[0]
    gone = [e for e in run.of("grenade", "gone") if e["key"] == a["key"] and e["t"] > a["t"]]
    path = [(r["t"], q) for r in rows for q in r["things"] if q["id"] == a["key"]]
    read = run.read("grenade", PRESS_SHOT)
    m = [("press to the throw", TIME, a["t"] - read), ("the game reads it after", TIME, read - PRESS_SHOT)]
    if gone:
        frame = 2 * dist(path[-1][1]["at"], path[-3][1]["at"]) / (path[-1][0] - path[-3][0]) / run.fps if len(path) > 2 else 0.0    # a frame at each end
        m += [("time to the explosion", TIME, gone[0]["t"] - a["t"]), ("where it explodes, distance", LENGTH, dist(a["at"], gone[0]["at"], 2), frame),
              ("where it explodes, height", LENGTH, gone[0]["at"][2] - rows[0]["z"], frame)]
    if path:
        m.append(("highest", LENGTH, max(q["at"][2] for _, q in path) - rows[0]["z"]))
        if len(path) > 2:       # the first whole 1/30 s of it alone: a wall can be next
            m.append(("speed at first", "cm/s", dist(path[0][1]["at"], path[1][1]["at"]) / (path[1][0] - path[0][0])))
    return m


def path_of(rows, key):
    return [(r["t"], q["at"]) for r in rows for q in r["things"] if q["id"] == key]


def rest(path, t0, still=2.0):
    """(how far it went, when it lay still for good, its fastest over 0.1 s)"""
    end = path[-1][1]
    t = next((t for t, p in path if t >= t0 and all(dist(p2, end) < still for t2, p2 in path if t2 >= t)), path[-1][0])
    fast = max((dist(path[i + 3][1], path[i][1]) / (path[i + 3][0] - path[i][0]) for i in range(len(path) - 3) if path[i + 3][0] > path[i][0]), default=0.0)
    return dist(path[0][1], end), t - t0, fast


def do_blast(run, rows):
    if not rows[0]["things"]:
        return None
    car = rows[0]["things"][0]["id"]
    m = []
    p = path_of(rows, car)
    if len(p) > 10:
        far, t, fast = rest(p, PRESS_SHOT)
        m += [("the car ends up", LENGTH, far), ("the car's fastest", "cm/s", fast)] + ([("the car rests after", TIME, t, ROWS)] if far > 5.0 or fast > 20.0 else [])
    if not any(x[0] > 10.0 or x[2] > 50.0 for x in [rest(q, PRESS_SHOT) for q in (path_of(rows, x["id"]) for x in rows[0]["things"]) if len(q) > 10]):
        return None
    loose = [rest(q, PRESS_SHOT) for q in (path_of(rows, x["id"]) for x in rows[0]["things"][1:]) if len(q) > 10]
    moved = [x for x in loose if x[0] > 10.0 or x[2] > 50.0]
    if loose:
        m.append(("loose things moved", "things", len(moved)))
    if moved:
        n = len(moved)
        m += [("they end up, on average", LENGTH, sum(x[0] for x in moved) / n), ("their fastest, on average", "cm/s", sum(x[2] for x in moved) / n),
              ("they rest after, on average", TIME, sum(x[1] for x in moved) / n, ROWS)]
    return m or None


def do_ragdoll(run, rows):
    if not rows[0]["things"]:
        return None
    p = path_of(rows, rows[0]["things"][0]["id"])
    if len(p) < 10 or p[0][1][2] - min(q[2] for _, q in p) < 50.0:
        return None
    low = min(q[2] for _, q in p)
    far, t, fast = rest(p, 0.0)
    down = next(t for t, q in p if q[2] < low + 0.1 * (p[0][1][2] - low))
    m = [("time to the ground", TIME, down, ROWS), ("fastest", "cm/s", fast), ("lies still after", TIME, t, ROWS)]
    fly = [q for t, q in p if PUSHED + 0.05 <= t <= down - 0.05]        # from the lab's push on: before it the person's own walk went on
    if len(fly) > 3:
        m.append(("flies sideways at", "cm/s", dist(fly[0], fly[-1], 2) * run_rows(fly)))
    return m + [("slides on after landing", LENGTH, dist(at_down(p, down), p[-1][1], 2)), ("ends up", LENGTH, dist(at_down(p, PUSHED), p[-1][1], 2))]


def run_rows(q):
    return 30.0 / (len(q) - 1)


def at_down(p, t0):
    return next(q for t, q in p if t >= t0 - 1e-6)


def back(rows, name):
    """health or energy coming back: (when it begins, how fast, how much in the scene)"""
    v0, top = rows[0][name], max(r[name] for r in rows)
    if top - v0 < 0.5:
        return []
    begin = next(r["t"] for r in rows if r[name] > v0 + 0.02 * (top - v0))
    full = next(r["t"] for r in rows if r[name] >= v0 + 0.9 * (top - v0))
    return [("%s: begins after" % name, TIME, begin, ROWS), ("%s: 90%% back after" % name, TIME, full, ROWS), ("%s: comes back" % name, OTHER, top - v0)]


def pulls(rows):
    """the time each car that stood takes from 0.5 to 5 m/s, when it is not held up on the way"""
    out = []
    for key in {q["id"] for r in rows for q in r["things"]}:
        p = path_of(rows, key)
        # over 4 rows: a car far away is moved 15 times a second, at every frame rate
        v = [(p[i + 2][0], dist(p[i + 4][1], p[i][1], 2) / (p[i + 4][0] - p[i][0])) for i in range(len(p) - 4) if p[i + 4][0] - p[i][0] < 0.15]
        i = 0
        while i < len(v):
            if v[i][1] < 5.0:
                on = next((k for k in range(i, len(v)) if v[k][1] >= 50.0), None)
                if on is None:
                    break
                top = next((k for k in range(on, len(v)) if v[k][1] >= 500.0 or v[k][1] < 40.0), None)
                if top is None:
                    break
                if v[top][1] >= 500.0:
                    out.append(v[top][0] - v[on][0])
                i = top
            i += 1
    return out


def do_street(run, rows):
    m = back(rows, "health") + back(rows, "energy")
    v = []
    for key in {q["id"] for r in rows for q in r["things"]}:
        p = path_of(rows, key)
        v += [dist(p[i + 8][1], p[i][1], 2) / (p[i + 8][0] - p[i][0]) for i in range(0, len(p) - 8, 8) if p[i + 8][0] - p[i][0] < 0.35]
    away = pulls(rows)
    drive = [x for x in v if x > 50.0]
    if v:
        m.append(("cars: time spent driving", "%", 100.0 * len(drive) / len(v)))
    if drive:
        m += [("cars: speed while driving", "cm/s", sum(drive) / len(drive)), ("cars: fastest", "cm/s", max(drive))]
    if away:
        m.append(("cars: from standing to 5 m/s", TIME, sorted(away)[len(away) // 2], ROWS))
    for name, label, unit in (("world_ticks", "the world's clock", "ticks/s"), ("day", "the day's clock", "/s")):
        e = run.of("street", name)
        if len(e) >= 2 and e[-1]["t"] > e[0]["t"] and e[-1]["value"] != e[0]["value"]:
            m.append((label, unit, (e[-1]["value"] - e[0]["value"]) / (e[-1]["t"] - e[0]["t"])))
    return m


def glides(run, rows, scene, press, spans, ahead=None):
    """from the row before the thrusters are lit: how far down and how far on. ahead: the way he looks at the start, for a glide that turns"""
    on = [r for r in rows if r["fall"] == 2]
    known = bool(on)
    if not known and all(r["fall"] < 0 for r in rows):  # the first files do not know the skill's state: he falls 350 cm/s faster every second, not 1500
        a = slope(rows, 0.5, 2.0, lambda r: r["vz"])
        on = [r for r in rows if 0.2 <= r["t"] <= rows[-1]["t"] - 0.2] if a is not None and -700.0 < a < -100.0 else []
    if len(on) < 30:
        return None
    t0, t1 = max(on[0]["t"] + 1.0, 1.5), on[-1]["t"]
    a, b = where(rows, t0), where(rows, t1)
    lit = max((r["t"] for r in rows if r["t"] < on[0]["t"] - 1e-6), default=0.0)
    s, more = where(rows, lit), []
    for x in spans if known else ():
        if lit + x > t1 + 0.4:
            continue
        e = where(rows, lit + x)
        d = (e[0] - s[0], e[1] - s[1])
        more.append(("height lost in %g s" % x, LENGTH, s[2] - e[2]))
        if ahead is None:
            more.append(("distance in %g s" % x, LENGTH, math.hypot(*d)))
        else:
            more += [("ahead in %g s" % x, LENGTH, d[0] * math.cos(ahead) + d[1] * math.sin(ahead)), ("to the right in %g s" % x, LENGTH, d[0] * math.sin(ahead) - d[1] * math.cos(ahead))]
    return ([("opens after", TIME, on[0]["t"] - run.read(scene, press), ROWS)] if known else []) + more + [("falls faster by, every second", "cm/s", -(slope(rows, 0.5, 2.0, lambda r: r["vz"]) or 0.0)), ("sinks", "cm/s", (a[2] - b[2]) / (t1 - t0)), ("forward speed", "cm/s", dist(a, b, 2) / (t1 - t0)),
            ("height lost in all", LENGTH, rows[0]["z"] - b[2]), ("distance in all", LENGTH, dist(place(rows[0]), b, 2))]


def do_glide(run, rows):
    return glides(run, rows, "glide", 0.2, (1.0, 2.0, 4.0))


def do_lateglide(run, rows):
    return glides(run, rows, "lateglide", 1.2, (1.0, 2.0))


def do_steer(run, rows):
    return glides(run, rows, "steer", 0.2, (1.0, 2.0, 3.0), math.pi)


SCENES = [("jump", "A jump from standing", do_jump, "he did not leave the ground"), ("runjump", "A jump while running", do_runjump, "he did not leave the ground"),
          ("run", "Run and stop", do_run, "he did not run"), ("fall", "A fall of 20 m", do_fall, "he did not land"),
          ("climb", "Up a pole", do_climb, "he never took hold (another place: fpslab.ini)"), ("camera", "The right stick", do_camera, "the camera did not turn"),
          ("bolts", "Bolts for 5 s", do_bolts, "no shot"), ("grenade", "One grenade", do_grenade, "no grenade was seen"),
          ("blast", "A blast into a parked car", do_blast, "no car was near, or the blast moved nothing"), ("ragdoll", "A person falls", do_ragdoll, "nobody fell"),
          ("street", "Coming back, traffic, clocks", do_street, ""), ("glide", "Static Thrusters", do_glide, "he did not glide"),
          ("lateglide", "Static Thrusters, late in a fall", do_lateglide, "he did not glide"), ("steer", "Static Thrusters, steering", do_steer, "he did not glide"),
          ("shortjump", "A jump, the button tapped", do_shortjump, "he did not leave the ground"), ("longjump", "A jump, the button held", do_longjump, "he did not leave the ground")]
AIMED = ("runjump", "run", "climb", "bolts", "grenade", "blast", "glide", "lateglide", "steer")      # where he goes or shoots is where the camera looks
TAPS = "taps the game read (of 8)"
NEW = (TAPS, "opens after") + tuple("%s in %g s" % (n, x) for n in ("height lost", "distance", "ahead", "to the right") for x in (1, 2, 3, 4))        # the first files cannot say these: no mark when one side has none
LEAST = {TIME: 0.004, EXACT: 4.0, LENGTH: 2.0, "cm/s": 5.0, "deg": 0.5, "deg/s": 1.0, "shots": 0.5, "taps": 0.5, "things": 0.5, "%": 3.0, OTHER: 0.05}     # below this nobody sees it


def pace(run):
    """how far Cole gets of what his own speed says; 1 when his own time goes with the lab's clock; None: he hardly moved"""
    v = sorted(math.sqrt(r["vx"] ** 2 + r["vy"] ** 2 + r["vz"] ** 2) / r["own_speed"] for s in ("jump", "runjump", "shortjump", "longjump", "run", "fall") for r in run.rows.get(s, []) if r["own_speed"] > 50.0)
    return v[len(v) // 2] if len(v) >= 20 else None


def pad_text(run, scene):
    p = run.pads.get(scene)
    if not p:
        return ""
    out = []
    for who, w in zip(("the script pressed", "the game saw"), p):
        out.append("%s %s%s" % (who, "%s from %.3f s for %.3f s" % (w["bits"], w["from"], w["for"]) if w["from"] >= 0 else "no button",
                                ", the stick at %.2f from %.3f s" % (w["stick"], w["stick_from"]) if w["stick_from"] >= 0 else ""))
    return "; ".join(out)


def why_not(run, scene):
    """why the scene says nothing about the game in this file, "" = it does"""
    f, p = run.frames.get(scene), pace(run)
    if len(run.rows.get(scene, [])) < 30:
        return "it was not played to its end"
    if f and f["wrong"] > 0.02 * f["frames"]:
        return "%d of %d frames did not have the lab's length" % (f["wrong"], f["frames"])
    if f and f["own"] is not None and f["own"] > 0.02 * f["frames"]:
        return "in %d of %d frames Cole's own time was not the frame's (the world clock)" % (f["own"], f["frames"])
    if f and run.pace == "real" and abs(f["real"] * run.fps / f["frames"] - 1.0) > 0.05:
        return "%.2f s of the game took %.2f s of real time: the PC did not keep %d frames a second (a screen sync? then measure a lower rate)" % (f["frames"] / run.fps, f["real"], run.fps)
    if p is not None and not 0.8 < p < 1.25:
        return "Cole gets %.2f of the way his own speed says: his own time does not go with the lab's clock" % p
    if scene in AIMED and run.unready.get(scene, 0.0) > 0.1:
        return "the camera looked %.0f degrees away from where it should" % math.degrees(run.unready[scene])
    if numbers(run, scene) is None:
        pad = pad_text(run, scene)
        return next(s[3] for s in SCENES if s[0] == scene) + (" (%s)" % pad if pad else "")
    return ""


def numbers(run, scene):
    """[(name, unit, value, how well it is known)], or None: it did not happen"""
    do = next(s[2] for s in SCENES if s[0] == scene)
    rows = run.rows.get(scene, [])
    if len(rows) < 30:
        return None
    m = do(run, rows)
    if not m:
        return None
    out = []
    for x in m:
        known = x[3] if len(x) > 3 else 0.0
        if x[2] is not None and math.isfinite(x[2]):
            out.append((x[0], x[1], float(x[2]), max(known, 1.0 / run.fps) if x[1] == TIME else known))
    return out


def judge(ref, new, unit, limit, noise, known):
    """(percent or None, mark)"""
    d, least = new - ref, LEAST.get(unit, 1e-6)
    pct = 100.0 * d / abs(ref) if abs(ref) > least else None
    if abs(d) <= least or (pct is not None and abs(pct) <= limit):
        return pct, ""
    return pct, "~" if abs(d) <= max(noise or 0.0, known * 1.01) else "!"


def compare(runs, ref_fps, limit, only):
    by = {}
    for r in runs:
        by.setdefault(r.fps, []).append(r)
    rates = sorted(by)
    out = []
    for scene, title, _, _ in SCENES:
        if only and scene not in only:
            continue
        if not any(scene in r.rows for r in runs):
            continue
        why = {f: [(r, why_not(r, scene)) for r in by[f] if scene in r.rows] for f in rates}
        bad = {f: ["%s%s" % (os.path.basename(r.path) + ": " if len(by[f]) > 1 else "", w) for r, w in why[f] if w] for f in rates}
        ok = {f: any(not w for _, w in why[f]) for f in rates}
        got = {f: [numbers(r, scene) for r, w in why[f] if not w] for f in rates}
        names = []
        for f in [ref_fps] + rates:
            for m in got[f]:
                names += [x[:2] for x in m or [] if x[:2] not in names]
        warn = ["%d fps: %s did not come back" % (f, x) for x in ("health", "energy") if scene == "street" for f in rates if ok[f] and not any(n[0].startswith(x) for m in got[f] for n in m)]
        starts = {f: place(r.rows[scene][0]) for f in rates for r in by[f][:1] if scene in r.rows and ok[f]}
        if ref_fps in starts:
            warn += ["%d fps begins %.0f cm from where %d begins" % (f, dist(p, starts[ref_fps]), ref_fps) for f, p in starts.items() if dist(p, starts[ref_fps]) > 30.0]
        if scene in ("blast", "ragdoll"):
            first = {f: by[f][0].rows[scene][0]["things"] for f in rates if scene in by[f][0].rows and ok[f]}
            if first.get(ref_fps):
                warn += ["%d fps has another %s than %d (%.0f cm away)" % (f, "car" if scene == "blast" else "person", ref_fps, dist(q[0]["at"], first[ref_fps][0]["at"]))
                         for f, q in first.items() if q and dist(q[0]["at"], first[ref_fps][0]["at"]) > 100.0]
        table = []
        for name, unit in names:
            value, spread, known = {}, {}, {}
            for f in rates:
                x = [x for m in got[f] for x in m or [] if x[:2] == (name, unit)]
                v = [a[2] for a in x]
                if v:
                    value[f], known[f] = sum(v) / len(v), max(a[3] for a in x)
                if len(v) > 1:
                    spread[f] = max(v) - min(v)
            row = {"name": name, "unit": unit, "values": value, "noise": max(spread.values()) if spread else None, "change": {}, "marks": {}}
            for f in rates:
                if f != ref_fps and f in value and ref_fps in value:
                    row["change"][f], row["marks"][f] = judge(value[ref_fps], value[f], unit, limit, row["noise"], max(known[f], known[ref_fps]))
                elif f != ref_fps and (f in value) != (ref_fps in value) and ok[f] and ok[ref_fps] and name not in NEW:
                    row["marks"][f] = "!"
            table.append(row)
        out.append({"scene": scene, "title": title, "valid": ok[ref_fps], "not_valid": {f: w for f, w in bad.items() if w}, "warnings": warn, "rows": table if ok[ref_fps] else []})
    return rates, out


def warnings(runs):
    w = []
    for r in runs:
        name = os.path.basename(r.path)
        if not r.complete:
            w.append("%s is not complete%s." % (name, ": " + r.stopped if r.stopped else ""))
        bad = {s: f for s, f in r.frames.items() if f["wrong"] or f["scaled"]}
        for s, f in bad.items():
            if f["wrong"]:
                w.append("%s, %s: %d of %d frames did not have the lab's length." % (name, s, f["wrong"], f["frames"]))
            if f["scaled"]:
                w.append("%s, %s: the world ran slower or faster than its clock in %d frames (%s%s)." %
                         (name, s, f["scaled"], "slow motion" if f["by"] < 0 else "slow motion by factor %d of the clock" % f["by"], ", down to %.2f" % f["least"] if f["least"] is not None and f["least"] < 1 else ""))
        for s, f in r.frames.items():
            if r.pace == "real" and f["longest"] > max(100.0, 3000.0 / r.fps):
                w.append("%s, %s: one frame took %.0f ms of real time." % (name, s, f["longest"]))
        w += ["%s: %s" % (name, a) for a in r.about if not a.startswith("picked")]
    fast = [os.path.basename(r.path) for r in runs if r.pace != "real"]
    if fast and len(fast) < len(runs):
        w.append("Not in real time, the others are: %s. What waits in real time differs there without being wrong." % ", ".join(fast))
    elif fast:
        w.append("None of these ran in real time: what waits in real time looks wrong here.")
    for k in sorted({k for r in runs for k in r.switches} - {"PS3_FPSLAB", "PS3_FPSLAB_TAG", "PS3_FPSLAB_FAST", "PS3_BENCH", "PS3RECOMP_FPS_CAP"}):
        v = sorted({r.switches.get(k, "(not set)") for r in runs})
        if len(v) > 1:
            w.append("The runs do not have the same %s: %s." % (k, ", ".join(v)))
    return w


def notes(runs):
    """what is so in the game itself: said, never marked"""
    n = []
    slow = ["%s %d (%s)" % (s, f["falling"], os.path.basename(r.path)) for r in runs for s, f in r.frames.items() if f["falling"]]
    if slow:
        n.append("The game slows the world down while Cole falls fast (0x19BAB8: from 700 cm/s on, to 0.7 at 2000), at every rate; frames: %s." % ", ".join(slow))
    return n


def num(v):
    return "-" if v is None else "%.0f" % v if abs(v) >= 1000 else "%.1f" % v if abs(v) >= 100 else "%.2f" % v if abs(v) >= 10 else "%.3f" % v


def not_given(files):
    """second runs of a rate that lie beside the files given and were not given"""
    have = {os.path.abspath(f) for f in files}
    near = [x for f in files if f.endswith(".tsv") for x in glob.glob(glob.escape(f[:-4]) + "-*.tsv") if os.path.abspath(x) not in have]
    return sorted(set(near))


def main(argv=None):
    p = argparse.ArgumentParser(description="The frame-rate lab's files next to each other.", epilog="With a noise file: fpslab_compare.py fpslab-60.tsv fpslab-60-b.tsv "
                                "fpslab-30.tsv fpslab-120.tsv (fpslab-60-b.tsv is a second run of 60 fps, made with PS3_FPSLAB_TAG=b)")
    p.add_argument("files", nargs="*", metavar="fpslab-<fps>[-<tag>].tsv", help="two of one rate, as fpslab-60.tsv and fpslab-60-b.tsv, tell the noise; none = all in work/benchmarks")
    p.add_argument("--ref", type=int, default=60)
    p.add_argument("--limit", type=float, default=3.0, metavar="PERCENT")
    p.add_argument("--scene", action="append", choices=[s[0] for s in SCENES])
    p.add_argument("--marked", action="store_true")
    p.add_argument("--json", action="store_true")
    p.add_argument("--strict", action="store_true")
    o = p.parse_args(argv)
    runs = []
    for f in o.files or sorted(glob.glob(os.path.join(ROOT, "work", "benchmarks", "fpslab-*.tsv"))):
        try:
            with open(f, encoding="utf-8", errors="replace") as h:
                runs.append(Run(f, h.read()))
        except (OSError, ValueError) as e:
            sys.exit("%s: %s" % (os.path.basename(f), e))
    if not any(r.fps == o.ref for r in runs):
        sys.exit("there is no file of %d fps to compare with (%s)" % (o.ref, ", ".join("%d" % r.fps for r in runs) or "no files at all"))
    rates, scenes = compare(runs, o.ref, o.limit, o.scene)
    warn, said = warnings(runs), notes(runs)
    marked = sum(m == "!" for s in scenes for r in s["rows"] for m in r["marks"].values())
    invalid = sum(len(s["not_valid"]) for s in scenes)
    if o.json:
        print(json.dumps({"rates": rates, "reference": o.ref, "limit": o.limit, "warnings": warn, "notes": said, "scenes": scenes, "marked": marked, "not_valid": invalid}, indent=1))
        return 2 if o.strict and (marked or invalid) else 0
    near = not_given(o.files)
    twice = [f for f in rates if sum(r.fps == f for r in runs) > 1]
    print("Compared with %d fps. ! = more than %g%% off   ~ = more than that, but not more than the noise or than can be measured" % (o.ref, o.limit))
    print("The noise is known from %s." % ", ".join("%d runs at %d fps" % (sum(r.fps == f for r in runs), f) for f in twice) if twice
          else "THE NOISE IS NOT KNOWN: no rate has two files (%s)." % ("give this one too: " + ", ".join(near) if near else "PS3_FPSLAB_TAG=b makes a second one"))
    for w in warn:
        print("  ! " + w)
    for w in said:
        print("  " + w)
    others = [f for f in rates if f != o.ref]
    for s in scenes:
        rows = [r for r in s["rows"] if not o.marked or any(r["marks"].values())]
        if o.marked and not rows and not s["warnings"] and not s["not_valid"]:
            continue
        print("\n%-34s%10s%9s" % (s["title"], "%d fps" % o.ref, "noise") + "".join("%19s" % ("%d fps" % f) for f in others))
        for f, w in s["not_valid"].items():
            for x in w:
                print("  SCENE NOT VALID at %d fps: %s" % (f, x))
        if not s["valid"]:
            print("  no numbers: nothing to compare with at %d fps" % o.ref)
        for w in s["warnings"]:
            print("  ! " + w)
        for r in rows:
            line = "  %-32s%10s%9s" % (("%s, %s" % (r["name"], r["unit"]) if r["unit"] else r["name"])[:32], num(r["values"].get(o.ref)), num(r["noise"]))
            for f in others:
                c = r["change"].get(f)
                line += "%10s%7s %1s" % (num(r["values"].get(f)), "" if c is None else "%+.1f%%" % c if abs(c) < 1000 else "more", r["marks"].get(f, ""))
            print(line.rstrip())
    print("\n%d number%s marked%s." % (marked, "" if marked == 1 else "s", ", %d scene%s not valid" % (invalid, "" if invalid == 1 else "s") if invalid else ""))
    return 2 if o.strict and (marked or invalid) else 0


if __name__ == "__main__":
    sys.exit(main())
