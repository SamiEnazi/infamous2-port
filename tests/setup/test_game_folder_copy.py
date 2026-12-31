"""What Setup copies out of the folder a player picks (tools/game_source.py), with a made-up game of a few bytes.
   python -I tests/setup/test_game_folder_copy.py [another game_source.py]
Checks: only the disc's own part is taken, other things beside PS3_GAME are not; a port that stands inside the game's folder is not
copied into itself (issue 229); what an older version copied by mistake is removed from the port's folder and never from the player's."""
import json, os, shutil, struct, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TOOL = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.join(ROOT, "tools", "game_source.py")
bad = n = 0


def check(ok, what):
    global bad, n
    n += 1
    if not ok:
        bad += 1
        print("FAIL:", what)


def sfo(values):
    keys, data, idx = b"", b"", b""
    for k, v in sorted(values.items()):
        v = v.encode() + b"\0"
        idx += struct.pack("<HHIII", len(keys), 0x0204, len(v), (len(v) + 3) & ~3, len(data))
        keys += k.encode() + b"\0"
        data += v + b"\0" * (-len(v) % 4)
    keys += b"\0" * (-len(keys) % 4)
    k = 20 + len(idx)
    return b"\0PSF" + struct.pack("<IIII", 0x101, k, k + len(keys), len(values)) + idx + keys + data


def put(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)


def game(top):
    put(top + "/PS3_DISC.SFB", b".SFB" + b"\0" * 60)
    put(top + "/PS3_GAME/PARAM.SFO", sfo({"TITLE_ID": "BCES01143", "TITLE": "test", "CATEGORY": "DG", "APP_VER": "01.00", "VERSION": "01.00"}))
    put(top + "/PS3_GAME/USRDIR/EBOOT.BIN", b"SCE\0" + b"e" * 5000)
    put(top + "/PS3_GAME/USRDIR/cache/load_menu_catalog.log", b"list")
    put(top + "/PS3_GAME/USRDIR/cache/psarc/core.psarc", b"PSAR" + b"c" * 200000)


def files(top):
    return sorted(os.path.relpath(os.path.join(d, f), top).replace("\\", "/") for d, _s, fs in os.walk(top) for f in fs if not f.startswith("."))


def run(source, port):
    r = subprocess.run([sys.executable, "-I", TOOL, "import", source, "--game", port + "/game"], capture_output=True, text=True, errors="replace",
                       stdin=subprocess.DEVNULL, timeout=20)
    return r.returncode, r.stdout + r.stderr


top = tempfile.mkdtemp(prefix="inf2-copy-")
try:
    want = ["PS3_DISC.SFB", "PS3_GAME/PARAM.SFO", "PS3_GAME/USRDIR/EBOOT.BIN", "PS3_GAME/USRDIR/cache/load_menu_catalog.log",
            "PS3_GAME/USRDIR/cache/psarc/core.psarc"]
    # 1. the disc's folder by itself
    a = top + "/a/inFAMOUS 2"
    game(a)
    code, out = run(a, top + "/a/port")
    got = [f for f in files(top + "/a/port/game/disc") if "source" not in f]
    check(code == 0 and got == want, "a plain disc folder: %s %s %s" % (code, got, out[-300:]))
    # 2. other things and the port itself beside PS3_GAME
    b = top + "/b"
    game(b)
    put(b + "/Another Game/huge.bin", b"x" * 300000)
    put(b + "/notes.txt", b"mine")
    put(b + "/port/tools/thing.txt", b"the port")
    info = json.loads(subprocess.run([sys.executable, "-I", TOOL, "info", b, "--json"], capture_output=True, text=True).stdout)
    check(info["bytes"] < 220000, "the size named is the game's only: %d" % info["bytes"])
    code, out = run(b, b + "/port")
    got = [f for f in files(b + "/port/game/disc") if "source" not in f]
    check(code == 0 and got == want, "only the game is copied: %s, %d files, e.g. %s" % (code, len(got), [f[:90] for f in got if f not in want][:3]))
    # 3. the mess of an older version is taken away, the player's own files stay
    c = top + "/c"
    game(c)
    put(c + "/Another Game/huge.bin", b"x" * 300000)
    d = c + "/port/game/disc"
    put(d + "/Another Game/huge.bin", b"x" * 300000)
    put(d + "/kept.txt", b"stands in the port's folder only")
    mark = [f for f in os.listdir(b + "/port/game/disc") if not f.upper().startswith("PS3_")][0]
    put(d + "/" + mark, json.dumps({"complete": False, "bytes": 900000, "title": "BCES01143"}).encode())
    code, out = run(c, c + "/port")
    check(code == 0, "after an older version's stop: %s %s" % (code, out[-300:]))
    check(not os.path.exists(d + "/Another Game"), "the second copy of a stranger is gone")
    check(os.path.isfile(c + "/Another Game/huge.bin"), "the player's own stays")
    check(os.path.isfile(d + "/kept.txt"), "what has no twin in the picked folder stays")
finally:
    shutil.rmtree(top, ignore_errors=True)
print("%d checks, %d wrong" % (n, bad))
sys.exit(1 if bad else 0)
