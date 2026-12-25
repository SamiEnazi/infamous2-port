"""Setup's flow on Windows (tools/run_steps.ps1, setup_build.ps1, setup_copy.ps1, game_source.py ...), in 1 to 2 minutes.

    python tests/setup/test_setup_flow.py [<name> ...] [--keep]      exit code = failed checks; a name: only these runs

No game files, no build, no download. The port's own scripts work in made-up port folders (in TEMP) with a small made-up
game of slow files. Stand-ins: the build (rebuild_win.py), Sony's servers (sony_files.py), ps3tool.py, the port's tools,
the desktop shortcut, a full drive, the game program's "--prepare-shaders". The runs go side by side.
"""
import concurrent.futures
import ctypes
import hashlib
import importlib.util
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
PS = os.path.join(os.environ["WINDIR"], "System32", "WindowsPowerShell", "v1.0", "powershell.exe")
MB = 1 << 20

REBUILD = r'''"""stand-in: the lines of tools/rebuild_win.py, no build"""
import os, sys, time
root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
assert open(os.path.join(root, "eboot", "EBOOT_upd104.elf"), "rb").read(4) == b"\x7fELF"
n = int(float(os.environ.get("FAKE_BUILD_SECONDS", "3")) * 10)
print("[ppu]", flush=True)
for i in range(n):
    print(f"  progress: {100 * i // n}% Translating the game's code", flush=True)
    time.sleep(0.1)
if os.environ.get("FAKE_BUILD_FAIL"):
    print(os.environ["FAKE_BUILD_FAIL"]); sys.exit(1)
b = os.path.join(root, "work", "port", "build")
os.makedirs(b, exist_ok=True)
for f in ("Infamous2Recomp.exe", "Infamous2Game.dll", "SDL3.dll"):
    open(os.path.join(b, f), "w").write("stand-in")
if os.environ.get("FAKE_GAME"):
    import shutil; shutil.copyfile(os.environ["FAKE_GAME"], os.path.join(b, "Infamous2Recomp.exe"))
print("[compile]\n  progress: 100% compiled", flush=True)
'''
# stand-in: Infamous2Recomp.exe --prepare-shaders (built with the C# compiler that is part of Windows)
GAME = r'''using System; using System.IO; using System.Threading;
static class Game { static int Main(string[] a) {
    string mode = Environment.GetEnvironmentVariable("FAKE_SHADERS"), note = Environment.GetEnvironmentVariable("FAKE_NOTE");
    using (var w = new StreamWriter(note)) {
        w.WriteLine(string.Join(" ", a)); w.WriteLine(Environment.GetEnvironmentVariable("PS3_NO_MSGBOX"));
    }
    if (mode == "silent") Thread.Sleep(60000);
    if (mode.StartsWith("code")) { Console.WriteLine("SHADERS 0 900"); Console.WriteLine("A sentence for the player."); return int.Parse(mode.Substring(4)); }
    for (int i = 0; i <= 900; i += 30) { Console.WriteLine("SHADERS " + i + " 900"); Thread.Sleep(mode == "slow" ? 1500 : 40); }
    return 0;
} }
'''
SONY = r'''"""stand-in: tools/sony_files.py without Sony"""
import os, sys, time
what, root, title = sys.argv[1], sys.argv[sys.argv.index("--root") + 1], sys.argv[sys.argv.index("--title") + 1] if "--title" in sys.argv else ""
if what == "ps3tool":
    print("  ps3tool: there"); sys.exit(0)
time.sleep(1)
if os.environ.get("FAKE_SONY_FAIL"):
    print("error: the network is unreachable"); sys.exit(1)
def put(p, b):
    os.makedirs(os.path.dirname(p), exist_ok=True); open(p, "wb").write(b)
if what in ("all", "update"):
    d = os.path.join(root, "game", "dev_hdd0", "game", title)
    for f in ("USRDIR/EBOOT.BIN", "USRDIR/patch/psarc/patch1.psarc_s", "USRDIR/patch/psarc/patch3.psarc_s", "USRDIR/patch/psarc/patch4.psarc_s"):
        put(os.path.join(d, f), b"SCE\0")
    put(os.path.join(d, "PARAM.SFO"), bytes.fromhex(os.environ["FAKE_UPDATE_SFO"]))
if what in ("all", "firmware"):
    for m in ("liblv2", "libsysmodule", "libsre"):
        put(os.path.join(root, "game", "dev_flash", "sys", "external", m + ".sprx"), b"SCE\0")
print("  progress: 100% the game's update and the firmware files are ready")
'''
PS3TOOL = r'''"""stand-in: tools/ps3tool.py"""
import os, shutil, sys, time
a = sys.argv[1:]
if "--help" in a:
    print("usage: ps3tool.py {decrypt,pkg,pup,iso}" if a[0] == "--help" else {"decrypt": "--rap", "iso": "--dkey", "pkg": ""}[a[0]]); sys.exit(0)
if a[0] == "decrypt":
    assert a[-1].endswith(".new.elf")      # (never right under the name the build takes)
    open(a[-1], "wb").write(b"\x7fELF"); sys.exit(0)
if a[0] == "iso" and "--dkey" not in a:
    print("no disc key found"); sys.exit(2)
src = os.environ["FAKE_UNPACKED"]          # what the package or image holds
for dp, dn, fn in os.walk(src):
    out = os.path.join(a[-1], os.path.relpath(dp, src)); os.makedirs(out, exist_ok=True)
    for f in fn:
        shutil.copyfile(os.path.join(dp, f), os.path.join(out, f)); time.sleep(0.1)
'''
FULL = r'''"""stand-in: tools/game_source.py on a drive that gets full after FAKE_FULL_AFTER bytes"""
import errno, importlib.util, os, sys
s = importlib.util.spec_from_file_location("gs", os.path.join(os.path.dirname(os.path.abspath(__file__)), "game_source_real.py"))
gs = importlib.util.module_from_spec(s); s.loader.exec_module(gs)
left = int(os.environ["FAKE_FULL_AFTER"])
add = gs.Progress.add
def full(self, n):
    global left
    left -= n
    if left < 0:
        raise OSError(errno.ENOSPC, "No space left on device")
    add(self, n)
gs.Progress.add = full
rc = gs.main(); sys.stdout.flush(); os._exit(rc)
'''
SHORTCUT = 'function New-PortShortcut([string]$Root) { [IO.File]::WriteAllText((Join-Path $Root "work\\shortcut-made"), "x"); "stand-in shortcut" }\n'

spec = importlib.util.spec_from_file_location("game_source", os.path.join(REPO, "tools", "game_source.py"))
gs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(gs)


def put(p, b):
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "wb") as f:
        f.write(b)


def sfo(**kv):
    keys, data, idx = b"", b"", b""
    for k in sorted(kv):
        v = kv[k].encode() + b"\0"
        size = (len(v) + 3) & ~3
        idx += struct.pack("<HHIII", len(keys), 0x0204, len(v), size, len(data))
        keys += k.encode() + b"\0"
        data += v.ljust(size, b"\0")
    keys = keys.ljust((len(keys) + 3) & ~3, b"\0")
    at = 20 + len(idx)
    return b"\0PSF" + struct.pack("<IIII", 0x101, at, at + len(keys), len(kv)) + idx + keys + data


def png():
    import zlib
    w, h = 320, 176
    raw = b"".join(b"\0" + bytes((x & 255, y & 255, 90) * 1)[:3] * w for y in range(h) for x in (0,))
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b"")


def make_disc(d, title="BCES01143", scrambled=False):
    """a made-up game folder: the names Setup looks for, 40 small files more"""
    g = os.path.join(d, "PS3_GAME")
    put(os.path.join(d, "PS3_DISC.SFB"), b".SFB")
    put(os.path.join(g, "PARAM.SFO"), sfo(TITLE_ID=title, TITLE="inFAMOUS 2", APP_VER="01.00", VERSION="01.00"))
    put(os.path.join(g, "ICON0.PNG"), png())
    put(os.path.join(g, "USRDIR", "EBOOT.BIN"), b"SCE\0")
    c = os.path.join(g, "USRDIR", "cache", "psarc")
    for i, n in enumerate(("core.psarc", "music.psarc", "install1/infamous1.psarc_s", "install2/infamous2.psarc_s")):
        put(os.path.join(c, *n.split("/")), (b"????" if scrambled else b"PSAR") + os.urandom(100000 + i))
    for i in range(40):
        put(os.path.join(g, "USRDIR", "movies", f"m{i:02d}.bik"), os.urandom(50000 + i))
    return d


def make_psn(d):
    put(os.path.join(d, "PARAM.SFO"), sfo(TITLE_ID="NPEA00318", TITLE="inFAMOUS 2", APP_VER="01.03", CONTENT_ID="EP9000-NPEA00318_00-TEST000000000001"))
    put(os.path.join(d, "ICON0.PNG"), png())
    put(os.path.join(d, "USRDIR", "EBOOT.BIN"), b"SCE\0psn")
    for n in ("core.psarc", "music.psarc"):
        put(os.path.join(d, "USRDIR", "cache", "psarc", n), b"PSAR" + os.urandom(100000))
    for i in range(30):
        put(os.path.join(d, "USRDIR", "movies", f"m{i:02d}.bik"), os.urandom(50000 + i))
    return d


def tree(d):
    out = {}
    for dp, _dn, fn in os.walk(d):
        for f in fn:
            if not f.startswith(".port-source"):
                p = os.path.join(dp, f)
                with open(p, "rb") as h:
                    out[os.path.relpath(p, d).lower()] = hashlib.md5(h.read()).hexdigest()
    return out


class Run:
    """one made-up port folder and what happened in it"""

    def __init__(self, top, name):
        self.name, self.root = name, os.path.join(top, name)
        self.fails, self.checks, self.notes = 0, 0, []
        self.env = {k: v for k, v in os.environ.items() if not k.startswith(("PORT_", "PS3_"))}
        self.env.update(PORT_COPY_SLOW_MS="100", FAKE_UPDATE_SFO=sfo(TITLE_ID="BCES01143", APP_VER="01.04").hex())
        os.makedirs(self.root)
        t = os.path.join(self.root, "tools")
        shutil.copytree(os.path.join(REPO, "tools"), t, ignore=lambda d, n: [x for x in n if os.path.isdir(os.path.join(d, x)) or x == "ps3tool.py"])
        for n, b in (("rebuild_win.py", REBUILD), ("sony_files.py", SONY), ("ps3tool.py", PS3TOOL), ("shortcut.ps1", SHORTCUT),
                     ("after_update.py", "print('  after-update: stand-in')\n")):
            put(os.path.join(t, n), b.encode())
        for n in ("engine/CMakeLists.txt", "base/infamous2-lle/CMakeLists.txt"):
            put(os.path.join(self.root, *n.split("/")), b"# x\n")
        put(os.path.join(self.root, "port-version.txt"), b"Release v0.0.0 (test)\n")
        # the port's tools: a Python that is this one (venv's python.exe and its pyvenv.cfg), the rest from small zips
        py = os.path.join(self.root, "tools-cache", "slim", "python")
        base = sys._base_executable
        os.makedirs(os.path.join(py, "Lib", "site-packages", "Crypto"))
        shutil.copyfile(os.path.join(os.path.dirname(base), "Lib", "venv", "scripts", "nt", "python.exe"), os.path.join(py, "python.exe"))
        put(os.path.join(py, "pyvenv.cfg"), f"home = {os.path.dirname(base)}\n".encode())
        kit = os.path.join(self.root, "setup-files")
        os.makedirs(kit)
        assets = []
        for role, files in (("python", None), ("pycrypto", None), ("toolchain", ("bin/clang.exe",)), ("engine", ("Infamous2Recomp.exe", "SDL3.dll"))):
            if files is None:
                assets.append({"role": role, "name": role + ".zip", "size": 1, "sha256": "AA"})
                put(os.path.join(py, ".slim-" + role), b"AA")
                continue
            p = os.path.join(kit, role + ".zip")
            with zipfile.ZipFile(p, "w") as z:
                for f in files:
                    z.writestr(f, "stand-in")
            with open(p, "rb") as f:
                b = f.read()
            assets.append({"role": role, "name": role + ".zip", "size": len(b), "sha256": hashlib.sha256(b).hexdigest().upper()})
        put(os.path.join(t, "slim_assets.json"), json.dumps({"format": 1, "release": "v0.0.0", "assets": assets}).encode())

    def check(self, ok, what, more=""):
        self.checks += 1
        if not ok:
            self.fails += 1
            self.notes.append(f"FAILED {self.name}: {what} {more}")
        return ok

    def start(self, game="", key="", **env):
        """the way the installer starts it"""
        a = [PS, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", os.path.join(self.root, "tools", "run_steps.ps1"), "-Do", "install"]
        if game:
            a += ["-Game", game]
        if key:
            a += ["-Key", key]
        e = dict(self.env)
        e.update({k: str(v) for k, v in env.items()})
        try:
            os.remove(os.path.join(self.root, "work", "setup.log"))   # (until() must not read the last run's)
        except OSError:
            pass
        self.t0 = time.time()
        self.p = subprocess.Popen(a, env=e, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT, creationflags=subprocess.CREATE_NO_WINDOW)
        return self

    def log(self):
        try:
            with open(os.path.join(self.root, "work", "setup.log"), encoding="utf-8") as f:
                return f.read().splitlines()
        except OSError:
            return []

    def until(self, what, seconds=60):
        """wait for a line with this text"""
        end = time.time() + seconds
        while time.time() < end and not any(what in l for l in self.log()):
            if self.p.poll() is not None:
                break
            time.sleep(0.1)
        return any(what in l for l in self.log())

    def finish(self, want=0, seconds=90):
        try:
            rc = self.p.wait(seconds)
        except subprocess.TimeoutExpired:
            subprocess.run(["taskkill", "/T", "/F", "/PID", str(self.p.pid)], capture_output=True)
            rc = "no end"
        self.took = time.time() - self.t0
        self.lines = self.log()
        self.why = next((l[11:] for l in self.lines if l.startswith("== FAILED: ")), "")
        self.check(rc == want, f"exit code {rc}, not {want}", "\n    " + "\n    ".join(self.lines[-14:]))
        return self

    def at(self, what):
        """the number of the first line with this text"""
        return next((i for i, l in enumerate(self.lines) if what in l), -1)

    def left_running(self):
        """programs of this port folder that still run"""
        q = "Get-CimInstance Win32_Process | Where-Object { $_.CommandLine -and $_.CommandLine.Contains($env:INF2_ROOT) } | ForEach-Object { \"$($_.ProcessId) $($_.Name)\" }"
        o = subprocess.run([PS, "-NoProfile", "-Command", q], env=dict(self.env, INF2_ROOT=self.root), capture_output=True, text=True, creationflags=subprocess.CREATE_NO_WINDOW)
        return o.stdout.split("\n")[:-1]

    def built(self, game):
        self.check(tree(game) == tree(os.path.join(self.root, "game", "disc")), "the copy is not the game")
        self.check(os.path.isfile(os.path.join(self.root, "work", "port", "build", "Infamous2Game.dll")), "no game built")
        self.check(os.path.isfile(os.path.join(self.root, "work", "icon", "app.ico")), "no icon", str([l for l in self.lines if "icon" in l]))


# ---------------------------------------------------------------- the runs

def run_folder(r, top):
    """a game folder: copied beside the build; the copy is the slower one and is waited for"""
    game = make_disc(os.path.join(top, "game-folder"))
    before = tree(game)
    r.start(game, PORT_COPY_SLOW_MS=250).finish().built(game)
    r.check(-1 < r.at("  copy: 0%") < r.at("== [3/10]"), "the copy starts in step 2")
    r.check(r.at("  time: about ") > -1, "it says how long it takes")
    i, j = r.at("== [8/10]"), r.at("== [9/10]")
    r.check(any(l.strip().startswith("copy: ") for l in r.lines[i:j]), "copy lines while it is built")
    r.check(j < r.at("  copy: 100%"), "the copy is waited for in step 9")
    r.check(any(l.startswith("  progress: ") and "copying your game" in l for l in r.lines[j:]), "progress lines while it waits")
    r.check(tree(game) == before, "the player's folder changed")


def run_iso(r, top):
    """a disc image: extracted beside the build; the build is the slower one"""
    game = make_disc(os.path.join(top, "game-iso"))
    iso = os.path.join(top, "game.iso")
    subprocess.run([sys.executable, "-I", os.path.join(REPO, "tools", "make_iso.py"), game, iso], check=True, capture_output=True)
    r.start(iso, PORT_COPY_SLOW_MS=20, FAKE_BUILD_SECONDS=8).finish().built(game)
    r.check(r.at("== [8/10]") < r.at("  copy: 100%") < r.at("== [9/10]") or r.at("  copy: 100%") < r.at("== [8/10]"), "extracted before the build ends")


def run_again(r, top):
    """an update: the port's own copy, nothing to copy"""
    game = make_disc(os.path.join(top, "game-again"))
    r.start(game, PORT_COPY_SLOW_MS=0).finish()
    r.start().finish().built(game)
    r.check(r.at("  copy: 100%") < r.at("== [3/10]"), "its own copy is ready at once")


def run_psn(r, top):
    """a PSN folder: its program is read from the player's folder while the copy runs"""
    game = make_psn(os.path.join(top, "NPEA00318"))
    rap = os.path.join(top, "EP9000-NPEA00318_00-TEST000000000001.rap")
    put(rap, b"0" * 16)
    r.start(game, rap, FAKE_BUILD_SECONDS=1).finish()
    r.check(tree(game) == tree(os.path.join(r.root, "game", "disc", "PS3_GAME")), "the copy is not the game")
    r.check(tree(game).items() <= tree(os.path.join(r.root, "game", "dev_hdd0", "game", "NPEA00318")).items(), "the update folder")
    r.check(r.at("== [8/10]") < r.at("  copy: 100%"), "translated while it is copied")


def run_pkg(r, top):
    """a PSN package: its program is in it, so step 4 waits for the unpacking"""
    game = make_psn(os.path.join(top, "pkg-inside"))
    pkg = os.path.join(top, "game.pkg")
    put(pkg, (b"\x7fPKG" + bytes(0x2C) + b"EP9000-NPEA00318_00-TEST000000000001").ljust(MB, b"\0"))
    put(os.path.join(top, "game-pkg", "EP9000-NPEA00318_00-TEST000000000001.rap"), b"0" * 16)
    r.start(pkg, os.path.join(top, "game-pkg", "EP9000-NPEA00318_00-TEST000000000001.rap"), FAKE_UNPACKED=game).finish()
    r.check(tree(game) == tree(os.path.join(r.root, "game", "disc", "PS3_GAME")), "the copy is not the game")
    r.check(-1 < r.at("  copy: 100%") < r.at("== [4/10]"), "unpacked before step 4")


def run_key(r, top):
    """an encrypted disc image without its key: asked for; with it: goes on"""
    game = make_disc(os.path.join(top, "game-key"))
    iso = os.path.join(top, "locked.iso")
    locked = make_disc(os.path.join(top, "game-locked"), scrambled=True)
    subprocess.run([sys.executable, "-I", os.path.join(REPO, "tools", "make_iso.py"), locked, iso], check=True, capture_output=True)
    r.start(iso, FAKE_BUILD_SECONDS=20, FAKE_UNPACKED=game).finish(1)
    r.check(r.at("  needs: disc-key") > -1, "it asks for the key")
    r.check(r.took < 20, "it stops at once, not after the build", f"{r.took:.0f} s")
    put(os.path.join(top, "key.dkey"), b"0" * 32)
    r.start(iso, os.path.join(top, "key.dkey"), FAKE_BUILD_SECONDS=1, FAKE_UNPACKED=game).finish().built(game)


def run_full(r, top):
    """the drive gets full during the copy: the build is stopped at once, the reason is plain"""
    game = make_disc(os.path.join(top, "game-full"))
    t = os.path.join(r.root, "tools")
    os.rename(os.path.join(t, "game_source.py"), os.path.join(t, "game_source_real.py"))
    put(os.path.join(t, "game_source.py"), FULL.encode())
    r.start(game, FAKE_FULL_AFTER=1500000, FAKE_BUILD_SECONDS=40, PORT_COPY_SLOW_MS=200).finish(1)
    r.check("full" in r.why and "Errno" not in r.why, "plain words", r.why)
    r.check(r.took < 35, "it stops at once", f"{r.took:.0f} s")
    r.check(not r.left_running(), "nothing goes on running", str(r.left_running()))


def run_offline(r, top):
    """Sony's servers do not answer: the copy is stopped too, and goes on at the next try"""
    game = make_disc(os.path.join(top, "game-offline"))
    r.start(game, FAKE_SONY_FAIL=1).finish(1)
    r.check("Sony" in r.why and "internet" in r.why, "plain words", r.why)
    r.check(not r.left_running(), "the copy goes on running", str(r.left_running()))
    m = os.path.join(r.root, "game", "disc", "PS3_GAME", "USRDIR", "cache", "psarc", "core.psarc")
    if r.check(os.path.isfile(m), "what was copied stays"):
        t = os.stat(m).st_ctime_ns
        r.start(game).finish().built(game)
        r.check(os.stat(m).st_ctime_ns == t, "the next try copies it again")


def run_killed(r, top):
    """Setup dies in the middle (a crash, the task manager): the copy ends by itself, and the next start goes on"""
    game = make_disc(os.path.join(top, "game-killed"))
    r.start(game, PORT_COPY_SLOW_MS=300, FAKE_BUILD_SECONDS=30)
    r.check(r.until("== [8/10]"), "it gets to step 8", str(r.log()[-5:]))
    ctypes.windll.kernel32.Sleep(500)
    q = "Get-CimInstance Win32_Process -Filter \"Name='powershell.exe'\" | Where-Object { $_.CommandLine.Contains($env:INF2_ROOT) } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force }"
    subprocess.run([PS, "-NoProfile", "-Command", q], env=dict(r.env, INF2_ROOT=r.root), capture_output=True, creationflags=subprocess.CREATE_NO_WINDOW)
    time.sleep(2)
    left = [x for x in r.left_running() if "python" in x]
    d = os.path.join(r.root, "game", "disc")
    n = len(tree(d))
    time.sleep(2)
    r.check(len(tree(d)) == n, "the copy goes on after Setup was killed", str(left))
    r.check(0 < n < len(tree(game)), "it was in the middle", str(n))
    for x in left:   # (the made-up build has no reason to end)
        subprocess.run(["taskkill", "/F", "/T", "/PID", x.split()[0]], capture_output=True)
    was = os.path.join(r.root, "work", "setup-source.txt")
    m = os.path.join(d, "PS3_GAME", "USRDIR", "cache", "psarc", "core.psarc")
    t = os.stat(m).st_ctime_ns
    # the player's folder is not where it was: said, not half a game taken for a whole one
    os.rename(game, game + " moved")
    r.start().finish(1)
    r.check("not whole" in r.why and "Choose your game again" in r.why, "plain words", r.why)
    os.rename(game + " moved", game)
    # nothing given (the window starts so, and it gave game\\disc before): goes on with the game chosen then
    r.start(os.path.join(r.root, "game", "disc"), PORT_COPY_SLOW_MS=0).finish().built(game)
    r.check(r.at("it goes on with the game you chose") > -1, "it says so")
    r.check(os.stat(m).st_ctime_ns == t, "what was copied is copied again")
    r.check(not os.path.exists(was), "the note about the game chosen stays")


def run_other(r, top):
    """stopped in the middle, then another version of the game is chosen: nothing of the first one stays"""
    one, two = make_disc(os.path.join(top, "one")), make_disc(os.path.join(top, "two"), "BCUS98125")
    put(os.path.join(one, "PS3_GAME", "USRDIR", "only-here.bin"), b"x")
    for dp, _dn, fn in os.walk(one):   # (a mounted disc image: its files are read-only)
        for f in fn:
            os.chmod(os.path.join(dp, f), 0o444)
    r.start(one, FAKE_SONY_FAIL=1).finish(1)
    r.check(tree(os.path.join(r.root, "game", "disc")), "some of it was copied")
    r.start(two, PORT_COPY_SLOW_MS=0, FAKE_BUILD_SECONDS=0).finish().built(two)
    r.check(json.load(open(os.path.join(r.root, "game", "disc", ".port-source.json")))["title"] == "BCUS98125", "the mark")


def run_program(r, top):
    """the game's program is damaged: made again at the next try"""
    game = make_disc(os.path.join(top, "game-program"))
    r.start(game, PORT_COPY_SLOW_MS=0, FAKE_BUILD_SECONDS=0, FAKE_BUILD_FAIL="  FAILED: EBOOT_upd104.elf is not the v1.04 code (PPU-0)").finish(1)
    r.check("Try again" in r.why and "damaged" in r.why, "plain words", r.why)
    r.check(not os.path.exists(os.path.join(r.root, "eboot", "EBOOT_upd104.elf")), "it stays")
    r.start(PORT_COPY_SLOW_MS=0, FAKE_BUILD_SECONDS=0).finish().built(game)


def run_parts(r, top):
    """a large file goes on in the middle, from where it was on the disk for sure; a folder and an image; the update"""
    game = make_disc(os.path.join(top, "game-parts"))
    big = os.path.join("PS3_GAME", "USRDIR", "cache", "psarc", "core.psarc")
    put(os.path.join(game, big), b"PSAR" + os.urandom(1_000_000))
    iso = os.path.join(top, "parts.iso")
    subprocess.run([sys.executable, "-I", os.path.join(REPO, "tools", "make_iso.py"), game, iso], check=True, capture_output=True)
    with open(os.path.join(game, big), "rb") as f:
        whole = f.read()
    code = ("import importlib.util, sys; s = importlib.util.spec_from_file_location('gs', sys.argv[1]); gs = importlib.util.module_from_spec(s); s.loader.exec_module(gs); "
            "gs.SAFE = 100000; sys.argv = ['x'] + sys.argv[2:]; sys.exit(gs.main())")
    for name, src in (("folder", game), ("iso", iso)):
        d = os.path.join(top, "to-" + name)
        disc = os.path.join(d, "disc")
        # as a power cut leaves it: the right start, nothing real after the last piece that was on the disk for sure
        put(os.path.join(disc, big + ".part"), whole[:700000] + bytes(50000))
        gs.write_mark(disc, gs.info(src), False)
        o = subprocess.run([sys.executable, "-I", "-c", code, os.path.join(REPO, "tools", "game_source.py"), "import", src, "--game", d], capture_output=True, text=True)
        r.check(o.returncode == 0 and "are here already" in o.stdout, f"{name}: goes on", o.stdout + o.stderr)
        r.check(tree(disc) == tree(game), f"{name}: the copy is not the game")
        r.check(gs.read_mark(disc).get("complete") is True, f"{name}: marked whole")
    # and the mark of a copy that was begun is never taken for a whole one
    d = os.path.join(top, "to-half")
    shutil.copytree(game, os.path.join(d, "disc"))
    gs.write_mark(os.path.join(d, "disc"), gs.info(game), False)
    o = subprocess.run([sys.executable, "-I", os.path.join(REPO, "tools", "game_source.py"), "import", os.path.join(d, "disc"), "--game", d], capture_output=True, text=True)
    r.check(o.returncode == 1 and "not whole" in o.stdout, "half a copy is refused as the game", o.stdout + o.stderr)
    # Sony's update: PARAM.SFO, which says that it is there, comes last
    sp = importlib.util.spec_from_file_location("sony_files", os.path.join(REPO, "tools", "sony_files.py"))
    sf = importlib.util.module_from_spec(sp)
    sp.loader.exec_module(sf)
    up, moved = make_psn(os.path.join(top, "update")), []
    move, sf.shutil.move = sf.shutil.move, lambda a, b: (moved.append(os.path.basename(a)), move(a, b))
    try:
        sf.merge_tree(up, os.path.join(top, "update-to"))
    finally:
        sf.shutil.move = move
    r.check(len(moved) > 30 and moved[-1] == "PARAM.SFO", "the update's PARAM.SFO is last", str(moved[-2:]))


def run_shaders(r, top):
    """the shaders at the end: made, skipped, not possible, no answer, an older game program: the install is good each time"""
    game = make_disc(os.path.join(top, "game-shaders"))
    src, new, old = (os.path.join(top, n) for n in ("game.cs", "new.exe", "old.exe"))
    put(src, GAME.encode())
    csc = os.path.join(os.environ["WINDIR"], "Microsoft.NET", "Framework64", "v4.0.30319", "csc.exe")
    subprocess.run([csc, "/nologo", "/out:" + old, src], check=True, capture_output=True, creationflags=subprocess.CREATE_NO_WINDOW)
    with open(old, "rb") as f:
        put(new, f.read() + b"\0--prepare-shaders\0")   # (as a C program has its option's name in it)
    note = os.path.join(top, "told.txt")
    fast = dict(PORT_COPY_SLOW_MS=0, FAKE_BUILD_SECONDS=0, FAKE_NOTE=note)
    r.start(game, FAKE_GAME=new, FAKE_SHADERS="ok", **fast).finish().built(game)
    r.check(r.at("Infamous2Recomp.exe and its game module are there") < r.at("  shaders: 0% ") < r.at("  shaders: done") < r.at("== done in"), "made, after the rest", "\n".join(r.lines[-12:]))
    r.check(any(re.match(r"  shaders: [1-9]\d?% \d+ of 900$", l) for l in r.lines), "how far it is")
    r.check(open(note).read().split() == ["--prepare-shaders", "1"], "what the program is told", open(note).read())
    for code in (5, 7):      # (no Vulkan, some could not be made)
        r.start(FAKE_GAME=new, FAKE_SHADERS=f"code{code}", **fast).finish()
        r.check(r.at("not all of them (A sentence for the player)") > -1 and r.at("== done in") > -1, f"code {code}: said, and the install is good", "\n".join(r.lines[-5:]))
    r.start(FAKE_GAME=new, FAKE_SHADERS="code3", **fast).finish(1)      # no game module: the steps before went wrong
    r.check(any(l.startswith("== FAILED: the game was built, but it can't start: A sentence for the player.") for l in r.lines), "code 3: Setup says it", "\n".join(r.lines[-5:]))
    # the program finds no shader file in the game's archives, and the game is there: a good install (v0.7.1 undid it)
    r.start(FAKE_GAME=new, FAKE_SHADERS="code2", **fast).finish()
    r.check(r.at("not all of them (A sentence for the player)") > -1 and r.at("The install is complete") > -1 and r.at("== done in") > -1, "code 2 with the game there: the install is good", "\n".join(r.lines[-5:]))
    # a copy unpacked for mods: infamous1/2 moved away, their files loose in USRDIR; and one that is only incomplete
    ps = f". '{REPO}\\tools\\setup_common.ps1'; . '{REPO}\\tools\\setup_shaders.ps1'; "
    def ask(cmd):
        p = subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", ps + cmd], capture_output=True, text=True, creationflags=subprocess.CREATE_NO_WINDOW)
        return p.stdout.strip() + p.stderr.strip()
    port = os.path.join(top, "unpacked")
    disc = make_disc(os.path.join(port, "game", "disc"))
    usr = os.path.join(disc, "PS3_GAME", "USRDIR")
    q = f"Get-GameFileProblems '{disc}' 'BCES01143'; Test-UnpackedCopy '{port}\\game'; Test-MainArchive '{port}'"
    r.check(ask(q).split() == ["False", "True"], "a whole copy is fine", ask(q))
    for n in ("install1/infamous1.psarc_s", "install2/infamous2.psarc_s"):
        os.remove(os.path.join(usr, "cache", "psarc", *n.split("/")))
    said = ask(q)
    r.check("missing some of the game's files (install1\\infamous1.psarc_s, install2\\infamous2.psarc_s" in said, "archives gone and nothing in their place: said", said)
    put(os.path.join(usr, "all_shaders.xpps"), b"PACK")
    r.check(ask(q).split() == ["True", "True"], "unpacked: a good copy", ask(q))
    put(os.path.join(usr, "cache", "psarc", "core.psarc"), b"????")
    said = ask(q)
    r.check("can't be read" in said and said.split()[-1] == "False", "its main archive scrambled: said, and code 2 counts again", said)
    r.start(FAKE_GAME=new, FAKE_SHADERS="slow", **fast)
    r.check(r.until("less than a minute left"), "how long it still takes")
    r.check(not os.path.exists(os.path.join(r.root, "work", "setup-source.txt")), "the install counts as complete by then")
    put(os.path.join(r.root, "work", "skip-shaders"), b"")
    r.finish()
    r.check(r.at("not all of them (skipped)") > -1 and r.at("== done in") > -1 and r.took < 30, "skipped", f"{r.took:.0f} s")
    r.check(not r.left_running(), "it goes on running", str(r.left_running()))
    r.start(FAKE_GAME=new, FAKE_SHADERS="silent", PORT_SHADER_WAIT_S=2, **fast).finish()
    r.check(r.at("gave no answer") > -1 and r.took < 40, "no answer: not waited for", f"{r.took:.0f} s")
    os.remove(note)
    r.start(FAKE_GAME=old, FAKE_SHADERS="slow", **fast).finish()
    r.check(not os.path.exists(note) and r.at("makes them at its first title screen") > -1, "an older program is not started")


def run_time(r, top):
    """how long it takes: the same numbers in the scripts and in the program, a sensible range on any PC"""
    ps = open(os.path.join(REPO, "tools", "setup_common.ps1"), encoding="utf-8").read()
    cpp = open(os.path.join(REPO, "tools", "installer", "plan.cpp"), encoding="utf-8").read()
    for n in ("FixedMinutes", "TranslateCoreMinutes", "CompileCoreMinutes", "Fastest", "Slowest"):
        a, b = re.search(r"\$script:%s = ([\d.]+)" % n, ps), re.search(r"\b%s = ([\d.]+)" % n, cpp)
        r.check(a and b and a.group(1) == b.group(1), f"{n} differs")
    c = (f". '{REPO}\\tools\\setup_common.ps1'; function Get-CimInstance {{ param($ClassName, $Namespace, $ErrorAction) switch ($ClassName) {{ "
         "'Win32_Processor' { [pscustomobject]@{ NumberOfCores = $script:n } } 'Win32_OperatingSystem' { [pscustomobject]@{ FreePhysicalMemory = 20MB; TotalVisibleMemorySize = 32MB } } "
         "'MSFT_Partition' { [pscustomobject]@{ DriveLetter = 'C'; DiskNumber = 0 } } 'MSFT_PhysicalDisk' { [pscustomobject]@{ DeviceId = '0'; MediaType = $script:m } } } }; "
         "foreach ($x in @(4, 3), @(10, 4), @(14, 3), @(64, 0)) { $script:n = $x[0]; $script:m = $x[1]; Get-SetupTime 'C:\\none' 'C:\\game' }")
    o = subprocess.run([PS, "-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", c], capture_output=True, text=True, creationflags=subprocess.CREATE_NO_WINDOW)
    got = [re.fullmatch(r"about (\d+) to (\d+) minutes on this PC \((\d+) cores(, a hard disk|, an SSD|)\)", l) for l in o.stdout.split("\n")[:-1]]
    r.check(len(got) == 4 and all(got) and [m.group(4) for m in got] == [", a hard disk", ", an SSD", ", a hard disk", ""]
            and all(3 <= int(m.group(1)) < int(m.group(2)) <= 60 for m in got), "the ranges", o.stdout + o.stderr[-300:])
    r.notes += [] if all(got) else [o.stdout]


def run_download(r, top):
    """a download that was stopped goes on where it stopped; a damaged one, or a server that can't, starts again"""
    import http.server
    data, asked = os.urandom(3 * MB), []

    class H(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            asked.append(self.headers.get("Range"))
            if self.path.startswith("/go"):   # (GitHub sends its files from another address)
                self.send_response(302)
                self.send_header("Location", self.path[3:])
                self.end_headers()
                return
            at = int(self.headers["Range"][6:-1]) if self.headers.get("Range") and "norange" not in self.path else 0
            self.send_response(206 if at else 200)
            if at:
                self.send_header("Content-Range", f"bytes {at}-{len(data) - 1}/{len(data)}")
            self.send_header("Content-Length", str(len(data) - at))
            self.end_headers()
            self.wfile.write(data[at:])

        def log_message(self, *a):
            pass
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    sha = hashlib.sha256(data).hexdigest().upper()
    for name, part, url, ranges in (("goes on", data[:MB], "/go/a", [f"bytes={MB}-"] * 2), ("damaged", b"x" * MB, "/a", [f"bytes={MB}-", None]),
                                    ("no ranges", data[:MB], "/norange", [f"bytes={MB}-"]), ("new", None, "/a", [None])):
        out = os.path.join(top, "dl [1] " + name)
        if part:
            put(out + ".part", part)
        asked.clear()
        c = f". '{REPO}\\tools\\setup_common.ps1'; Save-Url 'http://127.0.0.1:{srv.server_port}{url}' '{out}' 'it' '{sha}' {len(data)}"
        o = subprocess.run([PS, "-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", c], capture_output=True, text=True, creationflags=subprocess.CREATE_NO_WINDOW)
        ok = os.path.isfile(out) and open(out, "rb").read() == data
        r.check(ok and asked == ranges, f"download: {name}", f"{asked} {o.stdout[-300:]} {o.stderr[-300:]}")
    srv.shutdown()


def run_errors(r, top):
    """what stops Setup is said in plain words: the build, an unexpected error, a script that says nothing"""
    game = make_disc(os.path.join(top, "game-errors"))
    fast = dict(PORT_COPY_SLOW_MS=0, FAKE_BUILD_SECONDS=0)
    for said, want in (("OSError: [WinError 112] There is not enough space on the disk", "drive with the port's folder is full"),
                       ("LLVM ERROR: out of memory", "ran out of memory"),
                       ("  FAILED: ppu_lifter.py exited 1", "ppu_lifter.py exited 1")):
        r.start(game, FAKE_BUILD_FAIL=said, **fast).finish(1)
        r.check(want in r.why and "Try again" in r.why and "setup.log" in r.why, f"after {said}", r.why)
    p = os.path.join(r.root, "tools", "shortcut.ps1")
    put(p, b'function New-PortShortcut([string]$Root) { [IO.File]::ReadAllText("Z:\\no\\such") }\n')
    r.start(game, **fast).finish(1)
    r.check("in step 9 of 10" in r.why and "Try again" in r.why and "setup.log" in r.why, "an unexpected error", r.why)
    r.check(r.at("  details: at ") > -1 or r.at("  details: ") > -1, "its details are in the log")
    put(p, b'function New-PortShortcut([string]$Root) { [Environment]::Exit(7) }\n')
    r.start(game, **fast).finish(7)
    r.check("Try again" in r.why and "setup.log" in r.why, "a script that ends without a word", r.why)
    put(p, SHORTCUT.encode())
    os.remove(os.path.join(r.root, "tools-cache", "slim", "llvm", "bin", "clang.exe"))   # (an antivirus program took it)
    r.start(game, **fast).finish().built(game)


def with_rpcs3(r, top, game):
    """an RPCS3 folder named in config.local.json, with the game's HDD install in it"""
    rp = os.path.join(top, "rpcs3")
    put(os.path.join(rp, "rpcs3.exe"), b"MZ")
    u = os.path.join(rp, "dev_hdd0", "game", "BCES01143")
    put(os.path.join(u, "PARAM.SFO"), sfo(TITLE_ID="BCES01143", APP_VER="01.04"))
    put(os.path.join(u, "USRDIR", "EBOOT.BIN"), b"SCE\0")
    put(os.path.join(rp, "dev_hdd0", "game", "BCES01143_INSTALL", "USRDIR", "ne.bv"), b"BVER")
    put(os.path.join(r.root, "config.local.json"), json.dumps({"rpcs3": rp}).encode())
    r.start(game, PORT_COPY_SLOW_MS=0).finish().built(game)
    return os.path.isfile(os.path.join(r.root, "game", "dev_hdd0", "game", "BCES01143_INSTALL", "USRDIR", "ne.bv"))


def run_rpcs3(r, top):
    """RPCS3's 2.4 GB HDD install: not copied, the port reads those files from its copy of the game"""
    r.check(not with_rpcs3(r, top, make_disc(os.path.join(top, "game-rpcs3"))), "the HDD install was copied")
    r.check(r.at("not needed, its files are read") > -1, "it says so", str(r.lines[-30:]))


def run_unpacked(r, top):
    """a game whose archives are unpacked: RPCS3's HDD install is still copied"""
    game = make_disc(os.path.join(top, "game-unpacked"))
    os.remove(os.path.join(game, "PS3_GAME", "USRDIR", "cache", "psarc", "install2", "infamous2.psarc_s"))
    put(os.path.join(game, "PS3_GAME", "USRDIR", "all_shaders.xpps"), b"x" * 1000)
    r.check(with_rpcs3(r, top, game), "the HDD install was not copied", str(r.lines[-30:]))


RUNS = [run_folder, run_iso, run_again, run_psn, run_pkg, run_key, run_full, run_offline, run_killed, run_errors, run_other, run_program, run_parts, run_download, run_time, run_shaders, run_rpcs3, run_unpacked]


def main():
    names = [a for a in sys.argv[1:] if not a.startswith("--")]
    runs = [f for f in RUNS if not names or f.__name__[4:] in names]
    top = tempfile.mkdtemp(prefix="inf2flow_")
    t0 = time.time()
    fails = checks = 0

    def one(f):
        r = Run(top, f.__name__[4:])
        d = os.path.join(top, "data-" + r.name)
        os.makedirs(d)
        try:
            f(r, d)
        except Exception as e:
            r.check(False, f"{type(e).__name__}: {e}")
        return r
    with concurrent.futures.ThreadPoolExecutor(5) as ex:
        for r in ex.map(one, runs):
            fails += r.fails
            checks += r.checks
            print(f"{'ok    ' if not r.fails else 'FAILED'} {r.name}: {next(f.__doc__ for f in RUNS if f.__name__[4:] == r.name)}", flush=True)
            for n in r.notes:
                print("  " + n, flush=True)
    print(f"{checks - fails} of {checks} checks passed in {time.time() - t0:.0f} s")
    if "--keep" in sys.argv:
        print(top)
    else:
        shutil.rmtree(top, ignore_errors=True)
    return fails


if __name__ == "__main__":
    sys.exit(main())
