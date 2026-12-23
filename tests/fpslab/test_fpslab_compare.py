"""tools/fpslab_compare.py on made-up files of the frame-rate lab: the same world at every rate has no mark, a world that is wrong
at one rate is marked there and nowhere else, noise and one frame are not taken for a fault. No game files, no compiler.

    python -I tests/fpslab/test_fpslab_compare.py        exit code = failed checks
"""
import contextlib
import importlib.util
import io
import json
import math
import os
import shutil
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(os.path.dirname(os.path.dirname(HERE)), "tools", "fpslab_compare.py")
spec = importlib.util.spec_from_file_location("fpslab_compare", TOOL)
fc = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fc)
fails = checks = 0
COLUMNS = "scene t x y z vx vy vz own_speed cam_yaw cam_pitch energy health ground jump fall state climb day world_ticks buttons own_step pad_held pad_lx pad_ly pad_rx pad_ry".split() + \
    ["%s%d" % (n, i) for i in range(1, 9) for n in ("id", "class", "body", "x", "y", "z", "speed")]
LENGTH = dict(jump=66, runjump=90, run=105, fall=84, climb=120, camera=75, bolts=150, grenade=105, blast=135, ragdoll=105, street=300, glide=132, lateglide=105, steer=105, shortjump=66, longjump=66)
JUMPS, GLIDES = {"jump": 0.2, "runjump": 1.2, "shortjump": 0.2, "longjump": 0.2}, {"glide": (0.21, 4.21), "lateglide": (1.21, 3.21), "steer": (0.21, 3.21)}


def check(ok, what):
    global fails, checks
    checks += 1
    if not ok:
        fails += 1
        print("FAIL:", what)


def make(fps, scenes=LENGTH, **odd):
    """a file as the lab writes it; `odd` changes the world: jump, run, regen, turn, shots, fuse, car, sink, noise (a factor each),
    own (Cole's own time goes at this part of the clock), no_jump, no_climb, no_car, camera (degrees off), old=True (the first files),
    late (seconds from a press to the game's reading it), pace, real (real seconds for each of the game's), longest, slow (frames, by the 15th factor), falling (by the 17th), flat (the thrusters do not open), state (False: the
    jump skill's state is not in the file), v0 (the jump's speed), seen_late (the lab sees him leave the ground a frame late and land two frames late, as in the game),
    euler (his flight is v += a*dt; x += v*dt)"""
    o = lambda k: odd.get(k, 1.0)
    out = ["# fpslab 1", "# fps %d" % fps, "\t".join(c for c in COLUMNS if not odd.get("old") or not (c == "own_step" or c.startswith("pad_")))]
    if not odd.get("old"):
        out.insert(2, "# pace %s" % odd.get("pace", "real"))
    late = odd.get("late", 0.0)
    ev = lambda s, t, what, v=0.0, at=(0, 0, 0), key="00000000": out.append("!%s\t%.5f\t%s\t%.6g\t%.2f\t%.2f\t%.2f\t%s" % (s, t, what, v, *at, key))
    up = lambda t: math.ceil(t * fps - 1e-6) / fps              # the end of the frame in which it happens
    for s in scenes:
        n = LENGTH[s]
        v0 = odd.get("v0", 700.0) * o("jump") * o("noise")
        ve = v0 - (750.0 / fps if odd.get("euler") else 0.0)   # such a flight is the exact one with this speed at the start
        seen = 1.0 / fps if odd.get("seen_late") else 0.0
        press = JUMPS.get(s, 99.0)
        read = {**JUMPS, "bolts": 0.5, "grenade": 20 / 30}.get(s)
        if read is not None and not odd.get("old") and not (odd.get("no_jump") and s in JUMPS):
            ev(s, 0.0, "read", 0, key="00000004")              # something held from the start on, then the press
            for k in range(odd.get("taps", 8) if s == "bolts" else 1):
                ev(s, up(read + late + k * 8 / 30), "read", 0, key="00000020")
        press += late if press < 99.0 else 0.0
        land = press + 2 * ve / 1500.0
        ev(s, 0.0, "start", 1.309, key="40000000"); ev(s, 0.0, "world_ticks", 1000); ev(s, 0.0, "day", 10.0)
        if odd.get("no_jump"):
            press = 99.0
        if press < 99.0:
            ev(s, up(press) + seen, "off_ground", 0, (600 * press if s == "runjump" else 0, 0, ve * seen - 750.0 * seen * seen))
            ev(s, up(press + ve / 1500.0), "top", 0, (600 * press, 0, ve * ve / 3000.0))
            ev(s, up(land) + 2 * seen, "on_ground", 0, (600 * land if s == "runjump" else 0, 0, 0))
        if s == "fall":
            ev(s, up(1.633), "on_ground", 0, (0, 0, 0))
        if s == "climb" and not odd.get("no_climb"):
            ev(s, up(0.5), "climb_on")
        if s == "bolts":
            for k in range(int(round(20 * o("shots")))):
                ev(s, up(0.5 + 0.22 * k / o("shots")), "power", 0, key="40000000")
            ev(s, 1.0, "power", 3, key="41111111")              # somebody else's
        fuse = 1.5 * o("fuse")
        if s == "grenade":
            ev(s, up(0.7), "thrown", 55, (0, 0, 150), "00000200"); ev(s, up(0.7 + fuse), "gone", 0, (1500.0, 0, 0), "00000200")
        for i in range(n + 1):
            t = math.ceil(i * fps / 30.0) / fps
            x = y = z = 0.0
            energy = health = 100.0
            yaw, fall, climb, things = 3.0, 0, 0, []
            if s in ("run", "runjump"):
                go = min(t, 2.0) if s == "run" else t
                x = 600.0 * o("run") * go
            if press < t < land:
                z = ve * (t - press) - 750.0 * (t - press) ** 2
            if s == "fall":
                z = max(0.0, 2000.0 - 750.0 * t * t)
            if s == "climb" and t > 0.5 and not odd.get("no_climb"):
                z, climb = 200.0 * (t - 0.5), 1
            if s == "camera":
                turned = 2.5 * o("turn") * (max(0.0, min(t - 1.0 / fps, 1.0)) + 0.5 * max(0.0, min(t - 1.0 / fps, 2.4) - 1.4))
                yaw = (3.0 + turned + math.pi) % (2 * math.pi) - math.pi
            if s == "bolts":
                energy = 100.0 - 1.5 * sum(1 for k in range(int(round(20 * o("shots")))) if up(0.5 + 0.22 * k / o("shots")) <= t)
            if s == "grenade" and up(0.7) <= t < up(0.7 + fuse):
                d = min(1.0, (t - 0.7) / 1.0)
                things.append(("00000200", 55, 5, 1500.0 * d, 0, 150 * (1 - d), 0))
            if s == "blast" and not odd.get("no_car"):
                k = 1 - math.exp(-3.0 * max(0.0, t - 0.75))
                things += [("00000300", 68, 7, 1000 + 200.0 * o("car") * o("noise") * k, 0, 0, 0), ("00000400", 71, 7, 900 + 500.0 * k, 100, 0, 0), ("00000500", 61, 6, 800, 0, 0, 0)]
            if s == "ragdoll":
                things.append(("00000600", 9, 5, 400 + 50 * min(t, 1.0), 0, max(0.0, 400 - 750.0 * t * t), 0))
            if s == "street":
                health = min(100.0, 40.0 + max(0.0, t - 2.0) * 20.0 * o("regen")); energy = min(100.0, 10.0 + 5.0 * t)
                k = math.floor(t * 7.5) / 7.5                   # a far car moves in steps of 7.5 a second
                things += [("00000700", 68, 5, 900.0 * t, 0, 0, 0), ("00000800", 68, 5, 900.0 * k, 500, 0, 0)]
            if s in GLIDES:
                fall = (2 if GLIDES[s][0] < t < GLIDES[s][1] else 0) if odd.get("state", True) else -1
                z = -300.0 * o("sink") * t; x = 1000.0 * t
                if s == "steer":                                # west, then north: his right hand
                    x, y = -1000.0 * min(t, 1.0), 500.0 * max(0.0, t - 1.0)
                vz = -(1500.0 if odd.get("flat") else 350.0) * t
            row = [s, "%.5f" % t] + ["%.2f" % v for v in (x, y, z, 600.0 * o("own"), 0, vz if s in GLIDES else 0, 600.0)] + ["%.5f" % yaw, "0.2", "%.4f" % energy, "%.4f" % health, "1", "0", "%d" % fall, "0", "%d" % climb, "10.0", "%d" % (1000 + 1440 * t), "0000"] + \
                ([] if odd.get("old") else ["%.5f" % (o("own") / fps), "00000000", "0.00", "0.00", "0.00", "0.00"])
            for q in things:
                row += [q[0], str(q[1]), str(q[2])] + ["%.2f" % v for v in q[3:]]
            out.append("\t".join(row))
        ev(s, n / 30.0, "world_ticks", 1000 + 1440 * n / 30.0); ev(s, n / 30.0, "day", 10.0); ev(s, n / 30.0, "end")
        frames = n * fps // 30
        out.append("# frames %s %d wrong %d scaled %d real %.2f" % (s, frames, odd.get("wrong", 0), odd.get("slow", 0), n / 30.0 * odd.get("real", 1.0 if not odd.get("old") else 0.2)) +
                   ("" if odd.get("old") else " own %d least %s longest %.1f falling %d" % (frames if "own" in odd else 0, "0.700 by 15" if odd.get("slow") else "1.000 by -1", odd.get("longest", 20.0), odd.get("falling", 0))))
        if not odd.get("old"):
            out.append("# pad %s script 4000 from 0.200 for 0.333 stick 0.00 0.00 from -1.000 game %s stick 0.00 0.00 from -1.000" % (s, "0 from -1.000 for 0.000" if odd.get("no_jump") else "20 from 0.200 for 0.333"))
        if "camera" in odd:
            out.append("# unready %s streaming 0 ground 1 camera %.3f instead of 1.309" % (s, 1.309 + math.radians(odd["camera"])))
    out.append("# complete" if not odd.get("stopped") else "# stopped Cole went down.")
    out.append("# switch PS3_FPSLAB=%d" % fps)
    out += ["# switch %s" % odd["switch"]] if "switch" in odd else []
    return "\n".join(out) + "\n"


def run(files, *more):
    """(exit code, the json) of the tool on these texts"""
    d = tempfile.mkdtemp()
    try:
        names = []
        for i, t in enumerate(files):
            names.append(os.path.join(d, "fpslab-%d.tsv" % i))
            with open(names[-1], "w", encoding="utf-8", newline="\n") as f:
                f.write(t)
        text, code = io.StringIO(), 0
        with contextlib.redirect_stdout(text):
            try:
                code = fc.main(names + list(more))
            except SystemExit as e:
                code = e.code
        return code, text.getvalue()
    finally:
        shutil.rmtree(d, ignore_errors=True)


def look(files, *more):
    code, text = run(files, "--json", *more)
    return code, json.loads(text)


def marks(r, sign="!"):
    return {(s["scene"], q["name"], int(f)) for s in r["scenes"] for q in s["rows"] for f, m in q["marks"].items() if m == sign}


def value(r, scene, name, fps=60):
    return next(q["values"][str(fps)] for s in r["scenes"] if s["scene"] == scene for q in s["rows"] if q["name"] == name)


# the same world at every rate
rates = [30, 60, 120, 300, 1000]
code, r = look([make(f) for f in rates], "--strict")
check(code == 0 and not marks(r), "the same world is marked: %s" % sorted(marks(r)))
check(len(r["scenes"]) == 16 and all(s["rows"] and not s["warnings"] for s in r["scenes"]), "a scene is empty or warns: %s" % [(s["scene"], s["warnings"]) for s in r["scenes"]])
check(not r["warnings"], "warnings: %s" % r["warnings"])
for scene, name, want, off in (("jump", "height", 163.3, 0.5), ("jump", "time in the air", 0.933, 0.02), ("run", "top speed", 600, 1), ("run", "ran in 2 s", 1200, 1), ("run", "time to stand", 0, 0.04),
                               ("fall", "time of the fall", 1.633, 0.02), ("fall", "speed after 1 s", 1500, 2), ("climb", "climbing speed", 200, 1), ("camera", "turn, full stick for 1 s", 143.2, 0.5),
                               ("camera", "turn, half stick for 1 s", 71.6, 0.5), ("camera", "speed, full stick", 143.2, 1), ("bolts", "energy a shot", 1.5, 0.01), ("grenade", "time to the explosion", 1.5, 0.02),
                               ("blast", "the car ends up", 200, 1), ("blast", "loose things moved", 1, 0), ("ragdoll", "fastest", 1025, 80), ("ragdoll", "time to the ground", 0.69, 0.04),
                               ("street", "health: begins after", 2.05, 0.05), ("street", "cars: speed while driving", 900, 15), ("street", "the world's clock", 1440, 0.1), ("glide", "sinks", 300, 1), ("glide", "forward speed", 1000, 1),
                               ("glide", "height lost in 1 s", 300, 0.1), ("glide", "distance in 4 s", 4000, 1), ("lateglide", "distance in 2 s", 2000, 1), ("steer", "ahead in 3 s", 800, 1), ("steer", "to the right in 3 s", 1100, 1),
                               ("jump", "his curve: height", 163.3, 0.1), ("shortjump", "his curve: in the air", 933.3, 0.2), ("longjump", "his curve: in the air", 933.3, 0.2), ("runjump", "his curve: distance", 560, 0.3), ("fall", "fallen after 1.5 s", 1687.5, 0.1)):
    v = value(r, scene, name)
    check(abs(v - want) <= off, "%s, %s: %g, not %g" % (scene, name, v, want))
b = [q for s in r["scenes"] if s["scene"] == "bolts" for q in s["rows"]]
check(sum(q["values"]["60"] for q in b if q["name"].startswith("shots")) == 20, "20 shots, and not the other man's")

# one thing wrong at one rate: marked there, and nothing of another scene
for what, factor, scene in (("jump", 1.05, set(JUMPS)), ("run", 0.9, {"run", "runjump"}), ("regen", 2.0, {"street"}), ("turn", 1.1, {"camera"}), ("shots", 1.5, {"bolts"}), ("fuse", 1.2, {"grenade"}), ("car", 1.4, {"blast"}), ("sink", 0.8, set(GLIDES))):
    code, r = look([make(60), make(300, **{what: factor})] + [make(30)], "--strict")
    m = marks(r)
    check(code == 2 and m and {s for s, _, _ in m} <= scene and {f for _, _, f in m} == {300}, "%s x %g: %s" % (what, factor, sorted(m)))
code, r = look([make(60), make(300, jump=1.01)])
check(not marks(r), "2%% of height is within 3%%: %s" % sorted(marks(r)))
code, r = look([make(60), make(300, jump=1.01)], "--limit", "1")
check(("jump", "height", 300) in marks(r), "--limit 1")

# the jump as the game does it (v0 670.8 cm/s: 150 cm) and as the lab sees it, a frame late: the same height at every rate, not 128 / 139 / 144 / 148.
# A ledge the jump reaches is reached at every rate, a higher one at none; a flight that does depend on the frames is still marked
code, r = look([make(f, list(JUMPS), v0=670.82, seen_late=True) for f in rates], "--strict")
high = [value(r, s, "height", f) for s in JUMPS for f in rates]
check(code == 0 and not marks(r) and not any(n == "height" for _, n, _ in marks(r, "~")), "a jump seen a frame late is marked: %s" % sorted(marks(r)))
check(all(abs(h - 150.0) < 1.5 for h in high), "150 cm within 1 %% at every rate: %s" % high)
check(all(h > 148.0 for h in high) and not any(h > 152.0 for h in high), "a ledge at 148 cm is reached at every rate, one at 152 at none: %s" % high)
for name, want in (("time to the top", 0.4472), ("time in the air", 0.8944), ("press to leaving the ground", 0.0)):
    check(all(-0.002 <= value(r, "jump", name, f) - want <= 1.0 / f + 0.002 for f in rates), "%s: %s" % (name, [value(r, "jump", name, f) for f in rates]))
code, r = look([make(f, list(JUMPS), v0=670.82, seen_late=True, euler=True) for f in (30, 60, 300)], "--strict")
check(("jump", "height", 30) in marks(r) and abs(value(r, "jump", "height", 30) - 139.0) < 0.5 and abs(value(r, "jump", "height", 300) - 148.9) < 0.5, "an Euler flight is a fault: %s" % sorted(marks(r)))

# noise: two files of a rate that differ as much are not a fault; a bigger one still is
code, r = look([make(60), make(60, noise=1.08), make(300, noise=1.07)])
check(not marks(r) and marks(r, "~"), "within the noise: %s" % sorted(marks(r)))
code, r = look([make(60), make(60, noise=1.02), make(300, jump=1.3)])
check(("jump", "height", 300) in marks(r), "bigger than the noise")
_, text = run([make(60), make(300)])
check("THE NOISE IS NOT KNOWN" in text, "it says that the noise is not known")
_, text = run([make(60), make(60), make(300)])
check("2 runs at 60 fps" in text and "0 numbers are marked" not in text and "0 numbers marked" in text, "it says from where the noise is known")

# what did not happen, what was not held, what is not the same
code, r = look([make(60), make(300, no_climb=True, no_car=True, wrong=7, stopped=True, switch="PS3_X=1")])
climb = next(s for s in r["scenes"] if s["scene"] == "climb")
check("never took hold" in climb["not_valid"]["300"][0] and climb["valid"] and not any(s == "climb" for s, _, _ in marks(r)) and
      all("300" not in q["values"] and "60" in q["values"] for q in climb["rows"]), "no climb at 300: no numbers there, and it says why: %s" % climb["not_valid"])
blast = next(s for s in r["scenes"] if s["scene"] == "blast")
check(list(blast["not_valid"]) == ["300"] and r["not_valid"] == 2 and not marks(r), "7 wrong frames of a thousand are only said: %d %s" % (r["not_valid"], sorted(marks(r))))
all_ = " ".join(r["warnings"])
check("7 of" in all_ and "Cole went down" in all_ and "PS3_X" in all_ and "PS3_FPSLAB:" not in all_, "warnings: %s" % all_)
moved = make(300).replace("jump\t0.00000\t0.00", "jump\t0.00000\t500.00")
code, r = look([make(60), moved])
check(any("begins 500 cm" in w for s in r["scenes"] for w in s["warnings"]), "another place at the start is said")

# scene not valid instead of numbers
code, r = look([make(60), make(300, no_jump=True)], "--strict")
jump = next(s for s in r["scenes"] if s["scene"] == "jump")
check(code == 2 and r["not_valid"] == 4 and not marks(r) and "did not leave the ground (the script pressed 4000 from 0.200 s for 0.333 s; the game saw no button)" in jump["not_valid"]["300"][0], "he did not jump: %s" % jump["not_valid"])
code, text = run([make(60), make(300, no_jump=True)], "--marked")
check(text.count("SCENE NOT VALID at 300 fps") == 4 and "0 numbers marked, 4 scenes not valid." in text, "it is in the text, also with --marked")
code, r = look([make(60, no_jump=True), make(300)], "--strict")
jump = next(s for s in r["scenes"] if s["scene"] == "jump")
check(code == 2 and not jump["valid"] and not jump["rows"] and list(jump["not_valid"]) == ["60"], "nothing to compare with")
check("nothing to compare with at 60 fps" in run([make(60, no_jump=True), make(300)])[1], "and the text says so")
code, r = look([make(60), make(60, no_jump=True), make(300)])
jump = next(s for s in r["scenes"] if s["scene"] == "jump")
check(jump["valid"] and jump["rows"][0]["noise"] is None and "fpslab-1.tsv" in jump["not_valid"]["60"][0] and not marks(r), "one of two files of a rate: the other one counts")
for old in (False, True):
    code, r = look([make(60, old=old), make(300, own=0.2444, old=old)])
    check(r["not_valid"] == 16 and not marks(r) and all(("own time" in s["not_valid"]["300"][0]) for s in r["scenes"]), "Cole's own time stood still, %s file: %s" % ("an old" if old else "a new", r["not_valid"]))
code, r = look([make(60, old=True), make(300)], "--strict")
check(code == 0 and not marks(r), "a file without the new columns next to one with them")
code, r = look([make(60), make(300, camera=180)])
check({s["scene"] for s in r["scenes"] if s["not_valid"]} == set(fc.AIMED) and "180 degrees" in r["scenes"][1]["not_valid"]["300"][0], "the camera looked the other way: only where it matters")
code, r = look([make(60), make(300, car=0.0)])
check(not next(s for s in r["scenes"] if s["scene"] == "blast")["not_valid"], "the car stood but loose things flew: a number, not a scene that failed")
still = make(300, ["street"], regen=0.0)
code, r = look([make(60, ["street"]), still])
check(any("300 fps: health did not come back" in w for w in r["scenes"][0]["warnings"]) and any(n.startswith("health") for _, n, _ in marks(r)), "health that does not come back is said and marked")

# real time: a scene that took longer or shorter is not valid, except in files that were made without the beat
code, r = look([make(60), make(300, real=1.2)], "--strict")
check(code == 2 and r["not_valid"] == 16 and "300 frames a second" in r["scenes"][0]["not_valid"]["300"][0] and "2.20 s of the game took 2.64 s" in r["scenes"][0]["not_valid"]["300"][0], "a PC too slow for 300: %s" % r["scenes"][0]["not_valid"])
check(look([make(60), make(300, real=1.04)])[1]["not_valid"] == 0 and look([make(60), make(300, real=0.9)])[1]["not_valid"] == 16, "4% is in order, 10% too fast is not")
code, r = look([make(60), make(300, real=0.2, pace="fast")])
check(r["not_valid"] == 0 and any("Not in real time" in w and "fpslab-1.tsv" in w for w in r["warnings"]), "the fast way is said, not refused: %s" % r["warnings"])
check(not any("real time" in w for w in look([make(60), make(300, old=True, real=1.0)])[1]["warnings"]), "a first file made with a frame limit was in real time")
check(any("None of these" in w for w in look([make(60, pace="fast"), make(300, old=True)])[1]["warnings"]), "all of them fast")
code, r = look([make(60), make(300, longest=240.0)])
check(sum("one frame took 240 ms" in w for w in r["warnings"]) == 16, "a freeze is said")
code, r = look([make(60), make(300, slow=30)])
check(sum("factor 15" in w and "down to 0.70" in w for w in r["warnings"]) == 16 and r["not_valid"] == 0 and not r["notes"], "whose slow motion it is: %s" % r["warnings"][:1])
code, r = look([make(60, falling=40), make(300, falling=200)], "--strict")
check(code == 0 and not r["warnings"] and len(r["notes"]) == 1 and "glide 200 (fpslab-1.tsv)" in r["notes"][0], "the game's own slow motion of a fall is a note, not a fault: %s" % r["warnings"][:1])

# the tapping and the thrusters
code, r = look([make(60), make(300, taps=5)])
check(("bolts", fc.TAPS, 300) in marks(r) and value(r, "bolts", fc.TAPS) == 8 and value(r, "bolts", fc.TAPS, 300) == 5, "taps that were not read are marked")
first = [s for s in LENGTH if s not in ("lateglide", "steer")]
code, r = look([make(60, first), make(300, first, state=False)])
glide = next(s for s in r["scenes"] if s["scene"] == "glide")
check(not glide["not_valid"] and not marks(r) and abs(value(r, "glide", "falls faster by, every second", 300) - 350) < 0.01, "a file that does not know the skill's state: the way he falls says it: %s" % glide["not_valid"])
code, r = look([make(60), make(300, state=False, flat=True)])
check("he did not glide" in next(s for s in r["scenes"] if s["scene"] == "glide")["not_valid"]["300"][0], "a plain fall is no glide")

# delays count from when the game read the press; the way there is a row of its own
code, r = look([make(60), make(300, late=0.1)])
check({(s, n) for s, n, _ in marks(r) if s in JUMPS} == {(s, "the game reads it after") for s in JUMPS}, "read 0.1 s late: %s" % sorted(marks(r)))
check(abs(value(r, "jump", "the game reads it after", 300) - 0.1) < 0.004 and abs(value(r, "jump", "press to leaving the ground", 300)) < 0.004, "0.1 s to the reading, none after it")
check(value(look([make(60, old=True)])[1], "jump", "the game reads it after") == 0.0, "the first files do not say it")

# the noise file: named when it lies there and is not given
d = tempfile.mkdtemp()
try:
    for n, t in (("fpslab-60.tsv", make(60)), ("fpslab-60-b.tsv", make(60)), ("fpslab-30.tsv", make(30))):
        with open(os.path.join(d, n), "w", encoding="utf-8", newline="\n") as f:
            f.write(t)
    text = io.StringIO()
    with contextlib.redirect_stdout(text):
        fc.main([os.path.join(d, "fpslab-60.tsv"), os.path.join(d, "fpslab-30.tsv")])
    check("give this one too: " in text.getvalue() and "fpslab-60-b.tsv" in text.getvalue(), "the noise file beside it is named")
    text = io.StringIO()
    with contextlib.redirect_stdout(text):
        fc.main([os.path.join(d, n) for n in ("fpslab-60.tsv", "fpslab-60-b.tsv", "fpslab-30.tsv")])
    check("2 runs at 60 fps" in text.getvalue(), "and used when given")
finally:
    shutil.rmtree(d, ignore_errors=True)

# parts, other references, broken files
code, r = look([make(60, ["jump", "run"]), make(300, ["jump"])], "--scene", "jump")
check(code == 0 and [s["scene"] for s in r["scenes"]] == ["jump"], "--scene")
code, r = look([make(30), make(120)], "--ref", "30")
check(code == 0 and r["reference"] == 30 and not marks(r), "--ref")
check(isinstance(run([make(30), make(120)])[0], str), "no 60: it says so and ends with an error")
check(isinstance(run([make(60), "nothing\n"])[0], str) and isinstance(run([make(60), ""])[0], str), "a file that is none")
whole = make(300)
for cut in (len(whole) // 3, len(whole) // 2, len(whole) - 400):
    code, text = run([make(60), whole[:cut]])
    check(code == 0 and "is not complete" in text, "a file cut short at %d" % cut)
code, text = run([make(60), whole.replace("163.33", "nan")])
check(code == 0, "a NaN in a file")
print("%d checks, %d failed" % (checks, fails))
sys.exit(fails)
