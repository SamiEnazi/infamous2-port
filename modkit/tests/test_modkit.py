"""Tests of modkit.py: python -I modkit/tests/test_modkit.py [<test_game_mods.exe> [<game folder>]]

With the game's own test program (engine/runtime/ppu/tests/test_game_mods.cpp) every mod and zip
here is also given to the game's code ("--check"), and both must say the same: taken or refused.
With the player's game folder, "new", "export", "build" and the version check run on real files (read only).
"""
import io
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
import modkit as mk  # noqa: E402

EXE = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else None
GAME = os.path.abspath(sys.argv[2]) if len(sys.argv) > 2 else None
W = tempfile.mkdtemp(prefix="modkit-test-")
npass = nfail = 0


def check(ok, what):
    global npass, nfail
    if ok:
        npass += 1
    else:
        nfail += 1
        print("FAIL", what)


def run(*a):
    """A command's exit code and text."""
    old, sys.stdout = sys.stdout, io.StringIO()
    try:
        code = mk.main(list(a))
        return code, sys.stdout.getvalue()
    finally:
        sys.stdout = old


def game_says(path):
    if not EXE:
        return None
    out = subprocess.run([EXE, "--check", path], capture_output=True).stdout.decode("latin-1").strip().splitlines()
    return out[-1] if out else "<nothing>"


def same(name, path, ok, word):
    """The kit and the game agree on path; a refusal names `word`."""
    code, text = run("check", path, "--no-game")
    check((code == 0) == ok, "%s: the kit says %s" % (name, text.strip()))
    if not ok:
        check(word.lower() in text.lower(), "%s: no \"%s\" in: %s" % (name, word, text.strip()))
    g = game_says(path)
    if g is not None:
        check((g == "ok") == ok, "%s: the game says: %s" % (name, g))


def dds(w=4, h=4, fmt="DXT1", mips=1, cut=0, four=None):
    t = mk.Tex(0, w, h, fmt, mips)
    d = bytearray(mk.dds_file(mk.test_pattern(w, h), t))
    if four:
        d[84:88] = four
    return bytes(d[:len(d) - cut])


MJ = b'{"game": "inf2", "name": "T", "author": "a", "version": "1"}'
LIVE = b'{"game": "inf2", "name": "T", "author": "a", "version": "1", "live": true}'
TP = "files/texture_patches/cole_default.xpps/"
GOOD = {"mod.json": MJ, TP + "00000000_4x4_DXT1_m1.dds": dds()}


def lua(names, **files):
    return dict({"mod.json": json.dumps({"game": "inf2", "scripts": names}).encode()}, **{k.replace("__", "/") + ".lua": v for k, v in files.items()})


# name, files, taken?, a word of the refusal
MODS = [
    ("good", GOOD, True, ""),
    ("no files folder", {"mod.json": MJ, "texture_patches/a.xpps/data00000000_shirt_4x4_DXT1_m1.dds": dds()}, True, ""),
    ("comments, a comma too many", dict(GOOD, **{"mod.json": b'{ // c\n "game": "inf2", /* x */ "name": "a // b",\n }'}), True, ""),
    ("broken json", dict(GOOD, **{"mod.json": b'{\n"game": "inf2"\n"name": "T"}'}), False, "near line 3"),
    ("no game", dict(GOOD, **{"mod.json": b'{"name": "T"}'}), False, "does not name the game"),
    ("the first game", dict(GOOD, **{"mod.json": b'{"game": "inf1"}'}), False, "inf1"),
    ("nothing in it", {"mod.json": MJ}, False, "changes nothing"),
    ("wrong name", {"mod.json": MJ, TP + "shirt.dds": dds()}, False, "keep the name the export gave it"),
    ("not a dds", {"mod.json": MJ, TP + "00000000_4x4_DXT1_m1.dds": b"\x89PNG"}, False, "save it as DDS"),
    ("other format", {"mod.json": MJ, TP + "00000000_8x8_DXT5_m4.dds": dds(8, 8)}, False, "8x8 DXT5 with 4 mipmaps"),
    ("uncompressed", {"mod.json": MJ, TP + "00000000_4x4_DXT1_m1.dds": dds(four=b"\0\0\0\0")}, False, "uncompressed"),
    ("no mipmaps", {"mod.json": MJ, TP + "00000000_8x8_DXT1_m4.dds": dds(8, 8)}, False, "with 4 mipmaps"),
    ("cut short", {"mod.json": MJ, TP + "00000000_4x4_DXT1_m1.dds": dds(cut=3)}, False, "cut short"),
    ("too long", {"mod.json": MJ, TP + "00000000_4x4_DXT1_m1.dds": dds() + b"xx"}, False, "left over"),
    ("no such size", {"mod.json": MJ, TP + "00000000_0x4_DXT1_m1.dds": dds()}, False, "no texture has"),
    ("packed patch", {"mod.json": MJ, "files/xpps_patches/a.xpps/file_3_000a1b00_offset_00000040.bin": b"abcd"}, True, ""),
    ("packed patch, wrong name", {"mod.json": MJ, "files/xpps_patches/a.xpps/patch.bin": b"abcd"}, False, "packed-file patch"),
    ("live", {"mod.json": LIVE, TP + "00000000_4x4_DXT1_m1.dds": dds()}, True, ""),
    ("live, whole file", {"mod.json": LIVE, "files/zeke.xpps": b"PACKxxxx"}, False, "live"),
    ("live, whole packed file", {"mod.json": LIVE, "files/xpps_patches/a.xpps/file_3_000a1b00.bin": b"abcd"}, False, "live"),
    ("script", lua(["scripts/main.lua"], scripts__main=b"print(1)\n"), True, ""),
    ("script missing", lua(["scripts/main.lua"]), False, "no such file"),
    ("script compiled", lua(["scripts/main.lua"], scripts__main=b"\x1bLua"), False, "compiled Lua"),
    ("script UTF-16", lua(["scripts/main.lua"], scripts__main="x".encode("utf-16")), False, "UTF-8"),
    ("script too big", lua(["scripts/main.lua"], scripts__main=b" " * (1048576 + 1)), False, "1 MB"),
    ("script outside", lua(["../main.lua"]), False, "\"..\""),
    ("script, not lua", lua(["main.txt"]), False, "not a .lua file"),
    ("scripts, no list", {"mod.json": b'{"game": "inf2", "scripts": "main.lua"}', "main.lua": b""}, False, "must be a list"),
]

# zips: name, entries, taken?, word
ZIPS = [
    ("good", {"M/" + k: v for k, v in GOOD.items()}, True, ""),
    ("at the top", GOOD, True, ""),
    ("other files left out", dict({"M/" + k: v for k, v in GOOD.items()}, **{"M/notes.psd": b"x"}), True, ""),
    ("no mod.json", {"M/a.txt": b"x"}, False, "no mod.json"),
    ("two mods", {"A/mod.json": MJ, "B/mod.json": MJ}, False, "more than one mod"),
    ("too deep", {"A/B/mod.json": MJ}, False, "no mod.json"),
    ("program", dict({"M/" + k: v for k, v in GOOD.items()}, **{"M/run.exe": b"MZ"}), False, "program"),
    ("leaves the folder", {"M/mod.json": MJ, "M/../../x.txt": b"x"}, False, "\"..\""),
    ("device name", {"M/mod.json": MJ, "M/NUL.txt": b"x"}, False, "keeps for itself"),
    ("not English letters", {"M/mod.json": MJ, "M/café.txt": b"x"}, False, "English"),
    ("twice", {"M/mod.json": MJ, "M/a.txt": b"x", "M/A.txt": b"y"}, False, "two files"),
    ("dot folder", {".M/mod.json": MJ}, False, "dot"),
    ("compiled script, not named", {"M/mod.json": MJ, "M/x.lua": b"\x1bLua"}, False, "compiled Lua"),
    ("script not in it", {"M/" + k: v for k, v in lua(["a.lua"]).items()}, False, "no such file"),
    ("script", {"M/" + k: v for k, v in lua(["a.lua"], a=b"x=1").items()}, True, ""),
]


def test_rules():
    for i, (name, files, ok, word) in enumerate(MODS):
        d = os.path.join(W, "mods%d" % i, "M")
        for rel, data in files.items():
            mk.write_file(os.path.join(d, rel), data)
        same("folder: " + name, d, ok, word)
    for i, (name, files, ok, word) in enumerate(ZIPS):
        p = os.path.join(W, "z%d.zip" % i)
        with zipfile.ZipFile(p, "w", zipfile.ZIP_DEFLATED) as z:
            for rel, data in files.items():
                z.writestr(rel, data)
        same("zip: " + name, p, ok, word) if name not in ("dot folder",) else same("zip: " + name, p, ok, word)
    p = os.path.join(W, "lzma.zip")
    with zipfile.ZipFile(p, "w", zipfile.ZIP_LZMA) as z:
        z.writestr("M/mod.json", MJ)
    same("zip: LZMA", p, False, "Deflate")
    p = os.path.join(W, "text.zip")
    mk.write_file(p, b"hello")
    same("zip: not a zip", p, False, "not a zip")


def test_names():
    for n, want in [("00322fc0_512x512_DXT1_m10.dds", (0x322fc0, 512, 512, "DXT1", 10)),
                    ("data00322FC0_arms_512x256_dxt5_M9.DDS", (0x322fc0, 512, 256, "DXT5", 9)),
                    ("cole_00322fc0_a_16x16_DXT3_m1.dds", (0x322fc0, 16, 16, "DXT3", 1)),
                    ("00322fc0_512x512_DXT2_m10.dds", None), ("00322fc0512x512_DXT1_m10.dds", None), ("512x512_DXT1_m10.dds", None)]:
        t = mk.parse_tex_name(n)
        check((t.key if t else None) == want, "name %s: %s" % (n, t and t.key))


def test_pictures():
    w, h = 32, 16
    px = bytearray(mk.test_pattern(w, h))
    for i in range(0, len(px), 4):
        px[i + 3] = (i // 4 * 7) & 255
    for a in (bytes(px), mk.test_pattern(w, h)):
        check(mk.png_read(mk.png_write(a, w, h)) == (a, w, h), "PNG there and back")

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", mk.zlib.crc32(t + d))

    def png(w, h, depth, ct, rows, extra=b"", lace=0):
        return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, depth, ct, 0, 0, lace)) + extra +
                chunk(b"IDAT", mk.zlib.compress(rows)) + chunk(b"IEND", b""))
    # each row filter on the same two RGB rows: 10 20 30 | 40 50 60, then each + 1
    r0, r1 = bytes([10, 20, 30, 40, 50, 60]), bytes([11, 21, 31, 41, 51, 61])
    want = bytes([10, 20, 30, 255, 40, 50, 60, 255, 11, 21, 31, 255, 41, 51, 61, 255])
    sub = bytes([11, 21, 31, 30, 30, 30])
    up = bytes([1] * 6)
    avg = bytes([(r1[i] - ((r1[i - 3] if i >= 3 else 0) + r0[i]) // 2) & 255 for i in range(6)])

    def paeth(a, b, c):
        p = a + b - c
        return min((abs(p - a), 0, a), (abs(p - b), 1, b), (abs(p - c), 2, c))[2]
    pae = bytes([(r1[i] - paeth(r1[i - 3] if i >= 3 else 0, r0[i], r0[i - 3] if i >= 3 else 0)) & 255 for i in range(6)])
    for f, row in ((0, r1), (1, sub), (2, up), (3, avg), (4, pae)):
        check(mk.png_read(png(2, 2, 8, 2, b"\0" + r0 + bytes([f]) + row))[0] == want, "PNG filter %d" % f)
    check(mk.png_read(png(4, 1, 2, 3, b"\0\x1b", chunk(b"PLTE", bytes(range(12))) + chunk(b"tRNS", b"\x05")))[0] ==
          bytes([0, 1, 2, 5, 3, 4, 5, 255, 6, 7, 8, 255, 9, 10, 11, 255]), "PNG with a palette")
    check(mk.png_read(png(2, 1, 16, 0, b"\0\x12\x34\xff\xff"))[0] == bytes([0x12] * 3 + [255] * 5), "16-bit grey PNG")
    for bad, word in ((png(2, 2, 8, 2, b"", lace=1), "interlac"), (b"GIF89a", "not a PNG"), (mk.png_write(bytes(px), w, h)[:80], "save")):
        try:
            mk.png_read(bad)
            check(False, "a bad PNG was read")
        except mk.Problem as e:
            check(word in str(e), str(e))

    # textures: the format keeps a flat colour, its size and its see-through parts
    for fmt in ("DXT1", "DXT3", "DXT5"):
        for mips in (1, 6):
            t = mk.Tex(0, 32, 16, fmt, mips)
            for rgba in (bytes((255, 0, 255, 255)) * 512, mk.test_pattern(32, 16), bytes(px)):
                d = mk.dds_file(rgba, t)
                check(not mk.dds_problem(t.stem + ".dds", d[:128], len(d)), "DDS %s" % t.stem)
                body = d[128:]
                check(mk.flip_rows(mk.flip_rows(body, 32, 16, fmt, mips), 32, 16, fmt, mips) == body, "flipped twice")
                back = mk.decode(body, 32, 16, fmt)
                # the turned-over rows decode to the turned-over picture
                f = mk.decode(mk.flip_rows(body, 32, 16, fmt, mips), 32, 16, fmt)
                check(f == b"".join(back[y * 128:y * 128 + 128] for y in range(15, -1, -1)), "flip %s" % fmt)
                if rgba[:4] == bytes((255, 0, 255, 255)):
                    check(back == rgba, "a flat colour in %s" % fmt)
                if fmt != "DXT1" and rgba is not None:
                    worst = max(abs(a - b) for a, b in zip(rgba[3::4], back[3::4]))
                    check(worst <= (9 if fmt == "DXT3" else 19), "alpha in %s is off by %d" % (fmt, worst))
    a = bytes((200, 10, 10, 255)) * 8 + bytes((0, 0, 0, 0)) * 8
    check(mk.decode(mk.encode(a, 4, 4, "DXT1"), 4, 4, "DXT1")[3::4] == b"\xff" * 8 + b"\0" * 8, "see-through pixels in DXT1")
    big = mk.png_write(mk.test_pattern(64, 32), 64, 32)
    check(len(mk.picture_dds(big, mk.Tex(0, 32, 16, "DXT1", 6), "x")) == 128 + mk.dxt_size(32, 16, "DXT1", 6), "a picture twice the size")
    try:
        mk.picture_dds(big, mk.Tex(0, 32, 32, "DXT1", 6), "x")
        check(False, "a picture of another shape was taken")
    except mk.Problem as e:
        check("32x32" in str(e), str(e))


def test_work():
    """new, build, check, pack, and the zip back through both checks. Needs no game."""
    mods = os.path.join(W, "work")
    code, text = run("new", "My First Mod", "--mods", mods, "--author", "me", *(["--game", GAME] if GAME else []))
    check(code == 0, text)
    mod = os.path.join(mods, "My First Mod")
    same("a new mod", mod, True, "")
    check(run("new", "My First Mod", "--mods", mods)[0] == 1, "the same name twice")
    for bad in ("CON", "a/b", "..", "café", "x."):
        check(run("new", bad, "--mods", mods)[0] == 1, "the name " + bad)
    png, rel, t, dds_path = mk.sources(mod)[0]
    was = mk.read_file(dds_path)
    mk.write_file(png, mk.png_write(bytes((1, 2, 3, 255)) * (t.w * t.h), t.w, t.h))
    os.utime(png, (os.path.getmtime(dds_path) + 5,) * 2)
    check("changed after" in run("check", mod, "--no-game")[1], "an old texture is noted")
    check(run("build", mod)[0] == 0 and mk.read_file(dds_path) != was, "build")
    check(not any(f.endswith(".tmp") for _, f in mk.walk(mod)), "no half files stay")
    code, text = run("pack", mod)
    check(code == 0, text)
    z = os.path.join(mods, "My First Mod.zip")
    same("the packed mod", z, True, "")
    with zipfile.ZipFile(z) as f:
        check(sorted(f.namelist()) == ["My First Mod/files/texture_patches/cole_default.xpps/" + os.path.basename(dds_path), "My First Mod/mod.json"],
              "the zip holds %s" % f.namelist())
        j = json.loads(f.read("My First Mod/mod.json"))
        check("dev" not in j and j["live"] is True and j["author"] == "me", "the packed mod.json")
    mk.write_file(dds_path, b"broken")
    os.utime(dds_path, (os.path.getmtime(png) + 5,) * 2)
    check(run("pack", mod, "--out", os.path.join(W, "no.zip"))[0] == 1 and not os.path.exists(os.path.join(W, "no.zip")), "a broken mod is not packed")


def test_join():
    """Two mods that change the same file become one drop-down."""
    for n in ("One", "Two"):
        d = os.path.join(W, "join", n)
        mk.write_file(os.path.join(d, "mod.json"), MJ)
        mk.write_file(os.path.join(d, "files/xpps_patches/cole_default.xpps/file_1_00000100_offset_00000010.bin"), n.encode() * 8)
    one, two, out = (os.path.join(W, "join", x) for x in ("One", "Two", "Hero"))
    code, text = run("join", out, "Own 1=" + one, "Own 2=" + two, "--none", "Cole", "--group", "Character", "--live")
    check(code == 0 and "\"Cole\" is used" in text, text)
    same("the joined mod", out, True, "")
    j = mk.read_json(mk.read_file(os.path.join(out, "modular.json")), "modular.json")["groups"][0]
    check([(o["name"], o["paths"]) for o in j["options"]] == [("Cole", []), ("Own 1", ["modules/own-1"]), ("Own 2", ["modules/own-2"])], str(j))
    check(mk.read_file(os.path.join(out, "modules/own-2/xpps_patches/cole_default.xpps/file_1_00000100_offset_00000010.bin")) == b"Two" * 8, "its files")
    check(run("join", out, "Own 1=" + one, "Own 2=" + two)[0] == 1, "a folder that is there is not overwritten")
    check(run("join", out, "Own 1=" + one, "Own 2=" + two, "--replace")[0] == 0, "unless asked to")
    check(run("join", out + "2", "Own 1=" + one, "--none", "Zeke")[0] == 1, "the choice without changes must be the first by name")
    check(run("join", out + "2", "Own=" + one, "own=" + two)[0] == 1, "two choices with one name")
    check(run("join", out + "2", "A=" + out, "B=" + two)[0] == 1, "a mod with options of its own")


def test_examples():
    """The mods in modkit/examples: taken by the kit and the game, and their pictures are the ones make_pictures.py makes."""
    top = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "examples")
    mods = [os.path.join(top, a, b) for a in ("scripts", "textures", "options") for b in sorted(os.listdir(os.path.join(top, a)))]
    check(len(mods) >= 4, "examples found: %d" % len(mods))
    for m in mods:
        same("example " + os.path.basename(m), m, True, "")
    r = subprocess.run([sys.executable, "-I", "-B", os.path.join(top, "make_pictures.py"), "--check"], capture_output=True, text=True)
    check(r.returncode == 0, r.stdout + r.stderr)


def test_game():
    """With the player's own files."""
    mods = os.path.join(W, "real")
    check(run("new", "R", "--mods", mods, "--game", GAME)[0] == 0, "new")
    r = os.path.join(mods, "R")
    check(run("check", r, "--game", GAME)[0] == 0, "a new mod fits this copy")
    n = mk.sources(r)[0]
    orig = os.path.join(r, "source", "original", n[1])
    check(os.path.isfile(orig), "the game's own picture is there")
    shutil.copy(orig, n[0])
    os.utime(n[0])
    check("still the game's own" in run("build", r)[1], "an unchanged picture is not used")
    tp = os.path.dirname(n[3])
    mk.write_file(os.path.join(tp, "00000010_4x4_DXT1_m1.dds"), dds())
    code, text = run("check", r, "--game", GAME)
    check(code == 1 and "another version" in text, text)
    if EXE:
        out = subprocess.run([EXE, "--check", r, GAME], capture_output=True).stdout.decode()
        check("another version" in out, out)
    # every texture of the file: the game's check must know each one by the kit's name
    g = mk.Game(GAME)
    for f in ("cole_default.xpps", "zeke.xpps"):
        d = os.path.join(W, "all", "A")
        shutil.rmtree(d, ignore_errors=True)
        mk.write_file(os.path.join(d, "mod.json"), MJ)
        ts = g.textures(f)
        check(len(ts) > 5, "%s has %d textures" % (f, len(ts)))
        for t in ts:
            h = bytearray(dds(16, 16)[:128])
            struct.pack_into("<2I", h, 12, t.h, t.w)
            struct.pack_into("<I", h, 28, t.mips)
            h[84:88] = t.fmt.encode()
            mk.write_file(os.path.join(d, "files/texture_patches", f, t.stem + ".dds"), bytes(h) + bytes(mk.dxt_size(t.w, t.h, t.fmt, t.mips)))
        if EXE:
            out = subprocess.run([EXE, "--check", d, GAME], capture_output=True).stdout.decode().strip().splitlines()[-1]
            check(out == "ok", "%s: the game says %s" % (f, out))


try:
    test_names()
    test_pictures()
    test_rules()
    test_work()
    test_join()
    test_examples()
    if GAME:
        test_game()
finally:
    shutil.rmtree(W, ignore_errors=True)
print("test_modkit: %d checks passed, %d failed%s%s" % (npass, nfail, "" if EXE else "; the game's own check was not run", "" if GAME else "; no game folder"))
sys.exit(1 if nfail else 0)
