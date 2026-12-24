"""Checks for KINDS of faults that reached a player once, so that the next one of the kind is seen here and not in a player's log.
Each check says what it could not look at: nothing measured is never "ok". Exit code 1 = a fault, 2 = something was not measured.

  python tools/fault_checks.py source                      our compute steps' text (no game, a second)
  python tools/fault_checks.py log <stderr_live.tsv> ...   a run made with PS3_VK_PIPESTATS=1 PS3_PC_FXGPU_WATCH=1
  python tools/fault_checks.py pics <run A> <run B> [--out picture.png]
        two runs that stood still at the same places (pictures shot_<letter><place><nn>.png): what stands in one and not in the other.
        A = our new systems, B = the game's own (their switches at 0): a thing that only B shows is a fault of ours
  python tools/fault_checks.py film <film A> <film B>      the same still thing filmed in both, faster than the game's frames

The kinds, and what each looked like to the player:
  private-memory   v0.7.0, Discord: the graphics card was lost seconds after the city appeared. NVIDIA's Windows driver on RTX 40 cards does
                   that when a compute step keeps an array of its own (a thread's private memory). Our compute steps keep none
  one-at-a-time    v0.7.0, a player's video: a mission's sign blinked, or was not there from far away. Its effect shows one particle at a
                   time, and the next one was made after the last had gone
  new-against-own  the general form: anything the game's own code shows that ours does not
  flicker          v0.7.0 and the first fix of it: the same sign was there in every frame, but flashed ten times a second, because its two
                   effects changed places in the drawing order. Pictures taken now and then do not show it, a film does
"""
import sys, re, os, glob
HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
bad, unknown = [], []
def say(kind, ok, text):
    print("%-5s %-16s %s" % ("ok" if ok else "FAULT", kind, text))
    if not ok: bad.append(kind)
def not_seen(kind, text):
    print("%-5s %-16s %s" % ("?", kind, text)); unknown.append(kind)

TYPE = r"(?:const\s+)?(?:float|int|uint|bool|[biu]?vec[234]|mat[234](?:x[234])?)"
ARRAY = re.compile(r"(\w+\s+)?\b" + TYPE + r"(?:\s+(?:\w+\s*,\s*)*\w+\s*\[\s*\w+\s*\](?=\s*[;,=)])|\s*\[\s*\w*\s*\]\s*\w+)")
def own_arrays(text):
    """(line, text) of every array a thread keeps for itself, in shader text as it stands in C strings"""
    hits, inside = [], False
    for no, line in enumerate(text.split("\n"), 1):
        code = "".join(re.findall(r'"((?:[^"\\]|\\.)*)"', line)).split("//")[0]
        while True:                                                       # a buffer's or a struct's member is not private memory
            if inside:
                if "}" not in code: code = ""; break
                code = code.split("}", 1)[1]; inside = False
            m = re.search(r"\b(?:buffer|uniform|struct)\b[^;{]*\{", code)
            if not m: break
            head = code[:m.start()]; rest = code[m.end():]; inside = True
            hits += [(no, x.group(0).strip()) for x in ARRAY.finditer(head) if (x.group(1) or "").strip() != "shared"]
            code = rest
        hits += [(no, x.group(0).strip()) for x in ARRAY.finditer(code) if (x.group(1) or "").strip() != "shared"]
    return hits
def source():
    bait = '"shared uint s_n[64];\\n"\n"layout(std430) buffer B { uint cmd[]; vec4 c[2]; };\\n"\n"struct Em { vec4 lm[3];\\n"\n"  uvec4 mask[4]; };\\n"\n"vec4 n = V.plane[k]; float f = t[k - 1u];\\n"\n'
    if own_arrays(bait) or len(own_arrays(bait + '"vec3 g_pos[22];\\n"\n"float g_tab[32], q;\\n"\n"float a, b[4] = c;\\n"\n"void f() { float[3] z; }"')) != 4:
        say("private-memory", False, "this check does not see its own bait: " + str(own_arrays(bait))); return
    n = 0
    for p in sorted(glob.glob(HERE + "/engine/libs/video/**/*", recursive=True)):
        if not p.endswith((".h", ".inc", ".c", ".cpp", ".comp")) or "/tests/" in p.replace("\\", "/"): continue
        text = open(p, encoding="utf-8", errors="replace").read()
        if "local_size_x" not in text: continue
        n += 1; hits = own_arrays(text); rel = os.path.relpath(p, HERE).replace("\\", "/")
        say("private-memory", not hits, rel + (": an array of a thread's own: " + "; ".join("%d: %s" % h for h in hits) if hits else ": no array of a thread's own"))
    if not n: not_seen("private-memory", "no compute step found: has the place changed?")
    print("      (not looked at: AMD's FSR and NVIDIA's DLSS, their makers' own programs, and third_party/ffx_fsr2, which keeps small arrays)")

def log(paths):
    for p in paths:
        t = open(p, encoding="utf-8", errors="replace").read(); name = os.path.basename(os.path.dirname(p)) or p
        c = re.findall(r"\[pipestats\] compute program (\d+), [^:]*: (\d+) bytes", t)
        g = re.findall(r"\[pipestats\] graphics program (\d+), [^:]*: (\d+) bytes", t)
        if not c: not_seen("private-memory", name + ": no [pipestats] lines (PS3_VK_PIPESTATS=1, a driver that tells: NVIDIA's, Mesa's)")
        else:
            w = [x for x in c if int(x[1])]
            say("private-memory", not w, "%s: %d compute steps, %s" % (name, len(c), "with private memory: " + ", ".join("no. %s %s bytes" % x for x in w) if w else "all 0 bytes"))
            if g: print("      %d graphics programs need private memory (not the known fault; worth a look)" % len(g))
        last = {}
        for m in re.finditer(r"\[fxone\] def (\w+) at (\S+ \S+ \S+), one at a time for (\S+) s: (\d+) births, (\d+) never seen, none (\S+) %, two (\S+) %", t): last[m.group(1)] = m.groups()
        if not last: not_seen("one-at-a-time", name + ": no such effect came by, or PS3_PC_FXGPU_WATCH=1 was not set (a mission's sign is one)")
        for d, at, life, n, unseen, none, two in last.values():
            n, unseen, none, two = int(n), int(unseen), float(none), float(two)
            if n < 30: not_seen("one-at-a-time", "%s: effect %s only %d births" % (name, d, n)); continue
            # (each time it comes into view it may blink once: 4 % in a run that turns the camera all the time)
            say("one-at-a-time", unseen <= n * 0.02 and none <= 6 and two <= 6, "%s: effect %s at %s (%s s each): %d of %d never seen, none %.1f %%, two %.1f %% of the time" % (name, d, at, life, unseen, n, none, two))
        lost = re.findall(r"[^\n]*(?:VK_ERROR_DEVICE_LOST|device lost|DEVICE_LOST)[^\n]*", t)
        say("device-lost", not lost, name + (": " + lost[0][:160] if lost else ": the card was never lost"))

def pics(a, b, out):
    import numpy as np
    from PIL import Image, ImageDraw
    W, H, T = 640, 360, 8
    def places(d):
        r = {}
        for f in sorted(glob.glob(d + "/shot_*.png")):
            m = re.match(r"shot_([a-z]\d)\d+\.png", os.path.basename(f))
            if m: r.setdefault(m.group(1), []).append(f)
        return r
    A, B = places(a), places(b); sheet = []
    if not A or not B: not_seen("new-against-own", "no pictures in " + (b if A else a))
    for k in sorted(set(A) | set(B)):
        if k not in A or k not in B or min(len(A[k]), len(B[k])) < 5: not_seen("new-against-own", "place %s: too few pictures" % k); continue
        S = [np.stack([np.asarray(Image.open(f).convert("RGB").resize((W, H), Image.BOX), np.float32) for f in P[k]]) for P in (A, B)]
        mid = [np.median(s, 0) for s in S]                                    # what stands there; what walks or drives by is in few pictures
        still = [np.median(np.abs(s - m), 0).max(2) for s, m in zip(S, mid)]
        d = np.abs(mid[0] - mid[1]).max(2)
        light = np.median(mid[0] - mid[1], (0, 1)); d2 = np.abs(mid[0] - mid[1] - light).max(2)      # (the whole picture a little brighter: not a thing)
        hit = (np.minimum(d, d2) > 40) & (np.maximum(*still) < 12)
        hit[152:, 272:368] = False                                             # Cole himself: he stands another way each time
        tile = hit.reshape(H // T, T, W // T, T).mean((1, 3)) > 0.35
        moved = float((np.minimum(d, d2) > 25).mean())
        ys, xs = np.nonzero(tile)
        if moved > 0.25: not_seen("new-against-own", "place %s: the camera does not stand at the same spot (%.0f %% differs)" % (k, 100 * moved))
        else: say("new-against-own", len(ys) == 0, "place %s: %s" % (k, "the same things stand there" if not len(ys) else "%d spots differ, the first at %d,%d of 640x360" % (len(ys), xs[0] * T, ys[0] * T)))
        row = Image.new("RGB", (W * 2, H))
        for q in range(2):
            im = Image.fromarray(mid[q].clip(0, 255).astype("uint8")); dr = ImageDraw.Draw(im)
            for y, x in zip(ys, xs): dr.rectangle((x * T - 2, y * T - 2, x * T + T + 1, y * T + T + 1), outline=(255, 0, 255))
            row.paste(im, (q * W, 0))
        sheet.append(row)
    if out and sheet:
        im = Image.new("RGB", (W * 2, H * len(sheet)))
        for i, r in enumerate(sheet): im.paste(r, (0, i * H))
        im.save(out); print("      the places, A left, B right, differing spots framed: " + out)

def film(a, b):
    """how often a piece of the picture gets brighter or darker from one picture to the next, in ours and in the game's own"""
    import numpy as np, subprocess, shutil
    ff = shutil.which("ffmpeg") or "C:/ffmpeg/bin/ffmpeg.exe"; jumps = []
    for f in (a, b):
        try: raw = subprocess.run([ff, "-v", "fatal", "-i", f, "-vf", "scale=120:120:flags=area", "-f", "rawvideo", "-pix_fmt", "rgb24", "-"], capture_output=True).stdout
        except OSError: raw = b""
        v = np.frombuffer(raw, np.uint8).reshape(-1, 120, 120, 3)
        if len(v) < 200: not_seen("flicker", "%s: no film, or too short" % f); return
        m = v.astype(np.float32).mean(3).reshape(-1, 6, 20, 6, 20).mean((2, 4))                  # 36 pieces
        jumps.append((np.abs(np.diff(m, axis=0)) > 4).sum(0) * 100.0 / len(v))
    worst = jumps[0] - jumps[1]; y, x = np.unravel_index(int(worst.argmax()), worst.shape)
    say("flicker", worst.max() < 4, "the piece that changes most against the game's own (%d,%d of 6x6): a jump in %.1f %% of the pictures, the game's own %.1f %%"
        % (x, y, jumps[0][y, x], jumps[1][y, x]))

if __name__ == "__main__":
    v = sys.argv[1:]
    if v[:1] == ["source"]: source()
    elif v[:1] == ["log"] and len(v) > 1: log(v[1:])
    elif v[:1] == ["pics"] and len(v) > 2: pics(v[1], v[2], v[v.index("--out") + 1] if "--out" in v else None)
    elif v[:1] == ["film"] and len(v) > 2: film(v[1], v[2])
    else: sys.exit(__doc__)
    print("fault checks: %s" % ("FAULT: " + ", ".join(sorted(set(bad))) if bad else "no fault seen" + (", not measured: " + ", ".join(sorted(set(unknown))) if unknown else "")))
    sys.exit(1 if bad else 2 if unknown else 0)
