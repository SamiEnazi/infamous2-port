"""Checks for KINDS of faults that reached a player once, so that the next one of the kind is seen here and not in a player's log.
Each check says what it could not look at: nothing measured is never "ok". Exit code 1 = a fault, 2 = something was not measured.

  python tools/fault_checks.py source                      our compute steps' text (no game, a second)
  python tools/fault_checks.py log <stderr_live.tsv> ...   a run made with PS3_VK_PIPESTATS=1 PS3_PC_FXGPU_WATCH=1
  python tools/fault_checks.py pics <run A> <run B> [--out picture.png]
        two runs that stood still at the same places (pictures shot_<letter><place><nn>.png): what stands in one and not in the other.
        A = our new systems, B = the game's own (their switches at 0): a thing that only B shows is a fault of ours
  python tools/fault_checks.py film <film A> <film B>      the same still thing filmed in both, faster than the game's frames
  python tools/fault_checks.py pan <film A> <film B>       the same far things filmed in both while the camera turns slowly
  python tools/fault_checks.py copies <program> <EBOOT.elf> <disc folder>+<dev_hdd0 folder> ...
        Setup's shader step with an empty cache on every shape of game copy a player can have (give a packed AND an unpacked one)

The kinds, and what each looked like to the player:
  private-memory   v0.7.0, Discord: the graphics card was lost seconds after the city appeared. NVIDIA's Windows driver on RTX 40 cards does
                   that when a compute step keeps an array of its own (a thread's private memory). Our compute steps keep none
  one-at-a-time    v0.7.0, a player's video: a mission's sign blinked, or was not there from far away. Its effect shows one particle at a
                   time, and the next one was made after the last had gone
  new-against-own  the general form: anything the game's own code shows that ours does not
  flicker          v0.7.0 and the first fix of it: the same sign was there in every frame, but flashed ten times a second, because its two
                   effects changed places in the drawing order. Pictures taken now and then do not show it, a film does
  depth-steps      up to v0.7.1, issue 210: the walls of far freight cars flickered while the camera moved. Two ways of drawing (our city and
                   the game's own path) rounded a place differently, so that a panel right behind a wall came out in front of it. Only a
                   moving camera shows it. Without a game: engine/libs/video/tests/test_pc_city_vk_win.py, "the same depths, to the last bit"
  copy-shape       v0.7.1, Discord: the update stopped at its last step and went back. A mod tool had unpacked the player's game (no
                   infamous1.psarc_s, its files loose under USRDIR); the game played, but our new step looked in the archives only.
                   A new step that reads the game's files must work with every copy the game itself plays from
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

def pan(a, b):
    """pictures of a turning camera in which a spot agrees with neither the picture before nor the one after, both laid onto it"""
    import numpy as np, subprocess, shutil
    ff = shutil.which("ffmpeg") or "C:/ffmpeg/bin/ffmpeg.exe"; fp = os.path.join(os.path.dirname(ff), "ffprobe" + os.path.splitext(ff)[1]); got = []
    def soft(p): p = np.pad(p, 2, mode="edge").cumsum(0).cumsum(1); p = np.pad(p, ((1, 0), (1, 0))); return (p[5:, 5:] - p[:-5, 5:] - p[5:, :-5] + p[:-5, :-5]) / 25
    for f in (a, b):
        try:
            W, H = [int(x) for x in subprocess.run([fp, "-v", "error", "-select_streams", "v", "-show_entries", "stream=width,height", "-of", "csv=p=0", f],
                                                   capture_output=True, text=True).stdout.strip().split(",")[:2]]
            v = np.frombuffer(subprocess.run([ff, "-v", "fatal", "-i", f, "-f", "rawvideo", "-pix_fmt", "gray", "-"], capture_output=True).stdout, np.uint8).reshape(-1, H, W)
        except (OSError, ValueError): not_seen("depth-steps", "%s: no film" % f); return
        keep = [0]                                                                               # (the same picture filmed twice: once)
        for i in range(1, len(v)):
            if np.abs(v[i, ::4, ::4].astype(np.int16) - v[keep[-1], ::4, ::4]).mean() > 0.02: keep.append(i)
        v = v[keep].astype(np.float32); win = np.outer(np.hanning(H), np.hanning(W)); s = [soft(p) for p in v]; n = hit = 0
        F = [np.fft.rfft2((p - p.mean()) * win) for p in v]
        def shift(i, k):                                                                         # by how many pixels the picture k lies off
            R = F[i] * np.conj(F[k]); R /= np.abs(R) + 1e-3; r = np.fft.irfft2(R, (H, W)); y, x = divmod(int(r.argmax()), W)
            return y - H * (y > H // 2), x - W * (x > W // 2), float(r.max())
        for i in range(1, len(v) - 1):
            p, q = shift(i, i - 1), shift(i, i + 1)
            if max(abs(p[0]), abs(p[1]), abs(q[0]), abs(q[1])) > 30 or min(p[2], q[2]) < 0.02: continue
            c, e = np.roll(s[i - 1], p[:2], (0, 1)), np.roll(s[i + 1], q[:2], (0, 1))
            d = np.minimum(np.abs(s[i] - c), np.abs(s[i] - e)); d[np.abs(c - e) > 4] = 0; d = d[32:-32, 32:-32]
            h, w = d.shape[0] // 16 * 16, d.shape[1] // 16 * 16; n += 1; hit += d[:h, :w].reshape(h // 16, 16, w // 16, 16).mean((1, 3)).max() > 8
        if n < 200: not_seen("depth-steps", "%s: too few pictures of a turning camera (%d)" % (f, n)); return
        got.append((hit, n))
    (x, n), (y, m) = got
    say("depth-steps", x / n - y / m < 0.01, "a spot flashed in %d of %d pictures, the game's own in %d of %d" % (x, n, y, m))

def copies(program, elf, places):
    """the shader step on each copy: it has to end with 0, with the game's shaders found"""
    import subprocess, tempfile
    shapes = set()
    for place in places:
        disc, hdd = place.split("+"); disc, hdd = os.path.abspath(disc), os.path.abspath(hdd)
        packed = bool(glob.glob(hdd + "/game/*/USRDIR/cache/psarc/install1/infamous1.psarc*") + glob.glob(disc + "/PS3_GAME/USRDIR/cache/psarc/install1/infamous1.psarc*"))
        shape = "packed" if packed else "unpacked"; shapes.add(shape)
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as t:
            env = {k: v for k, v in os.environ.items() if not re.match(r"(PS3|RSX|PORT)", k)}
            env.update(PS3_VFS_ROOT=disc, PS3_HDD0_ROOT=hdd, PS3RECOMP_VK_SHADER_CACHE=t + "/cache", PS3_OVERLAY_INI=t + "/settings.ini", PS3_NO_MSGBOX="1",
                       PS3RECOMP_VK_PIPE_SHIPPED=HERE + "/assets/pipelines/pipelines.rcp")
            try: r = subprocess.run([os.path.abspath(program), "--prepare-shaders", os.path.abspath(elf)], cwd=t, env=env, capture_output=True, timeout=300)
            except (OSError, subprocess.TimeoutExpired) as e: say("copy-shape", False, "%s copy %s: %s" % (shape, disc, type(e).__name__)); continue
            lost = b"not found in its archives" in r.stderr or b"were not found" in r.stdout + r.stderr
            say("copy-shape", r.returncode == 0 and not lost, "%s copy: the shader step ended with %d%s" % (shape, r.returncode, ", the game's shaders were not found" if lost else ""))
    for x in {"packed", "unpacked"} - shapes: not_seen("copy-shape", "no %s copy given" % x)

if __name__ == "__main__":
    v = sys.argv[1:]
    if v[:1] == ["source"]: source()
    elif v[:1] == ["log"] and len(v) > 1: log(v[1:])
    elif v[:1] == ["pics"] and len(v) > 2: pics(v[1], v[2], v[v.index("--out") + 1] if "--out" in v else None)
    elif v[:1] == ["film"] and len(v) > 2: film(v[1], v[2])
    elif v[:1] == ["pan"] and len(v) > 2: pan(v[1], v[2])
    elif v[:1] == ["copies"] and len(v) > 3: copies(v[1], v[2], v[3:])
    else: sys.exit(__doc__)
    print("fault checks: %s" % ("FAULT: " + ", ".join(sorted(set(bad))) if bad else "no fault seen" + (", not measured: " + ", ".join(sorted(set(unknown))) if unknown else "")))
    sys.exit(1 if bad else 2 if unknown else 0)
