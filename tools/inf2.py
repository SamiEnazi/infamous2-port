"""inf2: the port's command line for launchers and assistants, on Linux ("inf2.sh" at the top of the folder starts it;
Windows: tools/inf2.ps1, the same commands, JSON and exit codes). docs/CLI.md describes all of it.
    ./inf2.sh <command> [options] [--json]
tools/inf2_cli.json is the list of commands, options, errors and exit codes; this script has no list of its own.
With --json: one JSON object per line on stdout (plain ASCII, other letters as \\uXXXX), "event" lines while something
runs and one "result" line at the end. Everything else goes to stderr. Without it: short text for people.
It asks nothing, opens no window but the game's, and never deletes or overwrites a save. install is setup.sh --prepare
(RecompLauncher's own step), play is setup.sh --play, check is tools/setup.sh --check-only. Linux has no update script of
its own: update does here what tools/update_port.ps1 does on Windows, then runs setup.sh --prepare.
Only Python's standard library, 3.8 or newer.
"""
import datetime
import getpass
import hashlib
import json
import os
import re
import shutil
import signal
import socket
import struct
import subprocess
import sys
import time
import urllib.error
import urllib.request
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOLS = os.path.join(ROOT, "tools")
REPO = "SamiEnazi/infamous2-port"
PLAY = os.path.join(ROOT, "play")
BUILD = os.path.join(ROOT, "work", "port", "build")
VERSION = os.path.join(ROOT, "port-version.txt")
BUILT = os.path.join(ROOT, "work", "setup-built-from")       # setup.sh's stamp: the version line the game was built from
DISC = os.path.join(ROOT, "game", "disc")
SAVES = os.path.join(ROOT, "game", "gamedata", "dev_hdd0", "home", "00000001", "savedata")
BACKUPS = os.path.join(ROOT, "saves-backup")
SETTINGS = os.path.join(ROOT, "settings.ini")
MODS, MODS_INI = os.path.join(ROOT, "mods"), os.path.join(ROOT, "mods.ini")
BASH = os.environ.get("INF2_BASH") or shutil.which("bash") or "/bin/bash"
BYTES = "latin-1"                                            # one letter per byte: a file's other bytes stay as they are

words = sys.argv[1:]
as_json = "--json" in [w.lower() for w in words]
cli, command, opt, rest, spec = None, "", {}, [], None
child = None


# ---------------------------------------------------------------- output

def out(line):
    try:
        sys.stdout.buffer.write(line.encode("utf-8", "replace") + b"\n")
        sys.stdout.buffer.flush()
    except OSError:
        pass


def err(line):
    try:
        sys.stderr.buffer.write(line.encode("utf-8", "replace") + b"\n")
        sys.stderr.buffer.flush()
    except OSError:
        pass


def dumps(o):
    return json.dumps(o, ensure_ascii=True, separators=(",", ":"))


said = -1


def event(name, **fields):
    global said
    if as_json:
        out(dumps({"schema": cli["schema"], "type": "event", "command": command, "event": name, **fields}))
    elif name == "progress" and int(100 * fields["fraction"]) != said:
        said = int(100 * fields["fraction"])
        out("%3d%% %s" % (said, fields["text"]))


far = 0.0


def progress(fraction, text):
    global far
    far = max(far, min(1.0, fraction))      # never backwards
    event("progress", fraction=round(far, 3), text=text)


def result(ok, code, problem, message, help_, data):
    out(dumps({"schema": cli["schema"] if cli else 1, "type": "result", "command": command, "ok": ok, "exit_code": code,
               "error": problem, "message": message, "help": help_, "data": data or {}}))


def done(message, data=None, lines=None):
    """Ends the command: it worked. lines: what a person sees instead of the JSON."""
    if as_json:
        result(True, 0, None, message, "", data)
    else:
        for line in lines or [message]:
            out(line)
    sys.exit(0)


def stop(problem, message, data=None):
    """Ends the command: problem is one of tools/inf2_cli.json's errors, which has its exit code and what to do."""
    row = next(r for r in cli["exit_codes"] if problem in r["errors"])
    if as_json:
        result(False, row["code"], problem, message, row["help"], data)
    else:
        err(message)
        if row["help"]:
            err(row["help"])
    sys.exit(row["code"])


def error_of(code):
    return next((r["errors"][0] for r in cli["exit_codes"] if r["code"] == code and r["errors"]), "internal-error")


# ---------------------------------------------------------------- the command line

def read_command_line():
    global command, rest, spec
    takes_value = {o["name"] for c in cli["commands"] for o in c.get("options", []) if o.get("value")}
    plain, given, i = [], [], 0
    while i < len(words):
        w, value = words[i], None
        i += 1
        if w.lower() == "--json":
            continue
        if w == "-h":
            w = "--help"
        if not w.startswith("--"):
            plain.append(w)
            continue
        if "=" in w:
            w, value = w.split("=", 1)
        w = w.lower()
        if w in takes_value and value is None:
            if i >= len(words) or words[i].startswith("--"):
                stop("usage", "%s needs a value after it." % w)
            value = words[i]
            i += 1
        given.append((w, value))
    plain = plain or ["help"]
    n, name = 1, plain[0].lower()
    group = [c["name"] for c in cli["commands"] if c["name"].startswith(name + " ")]
    if group:
        if len(plain) > 1:
            n, name = 2, name + " " + plain[1].lower()
        elif "--help" in [g[0] for g in given]:
            command, rest = "help", [name]
            return
        else:
            stop("usage", "'%s' needs one more word: %s." % (name, ", ".join(group)))
    spec = next((c for c in cli["commands"] if c["name"] == name), None)
    if not spec:
        stop("usage", "There is no command '%s'." % name)
    command, rest = name, plain[n:]
    for w, value in given:
        if w == "--help":
            command, rest = "help", [name]
            return
        if w not in [o["name"] for o in spec.get("options", [])]:
            stop("usage", "'%s' has no option %s." % (name, w))
        if w not in takes_value:
            if value is not None:
                stop("usage", "%s takes no value." % w)
            opt[w] = True
        elif value != "":                   # (an empty value counts as not given)
            opt[w] = value
    most = len(re.findall(r"[<\[]", spec["args"]))
    if name != "help" and len(rest) > most:
        stop("usage", "'%s' does not take '%s'. Put a path or a value with spaces in quotes." % (name, rest[most]))
    if name != "help" and len(rest) < spec["args"].count("<"):
        stop("usage", "Use it as: " + usage(spec))


def full(path):
    return os.path.abspath(os.path.expanduser(path)) if path else ""


def usage(c):
    return ("inf2 %s %s" % (c["name"], c["args"])).strip()


# ---------------------------------------------------------------- help, version

def cmd_help():
    of = " ".join(rest).lower()
    show = [c for c in cli["commands"] if not of or c["name"] == of or c["name"].startswith(of + " ")]
    if not show:
        stop("usage", "There is no command '%s'." % of)
    row = lambda o: "    %-22s %s" % ((o["name"] + " " + o.get("value", "")).strip(), o["text"])
    lines = [] if of else ["inf2: the inFAMOUS 2 port's command line. docs/CLI.md has every field and exit code.", ""]
    for c in show:
        lines += [usage(c), "    " + c["text"]] + [row(o) for o in c.get("options", [])]
    lines += ["", "With every command:"] + [row(o) for o in cli["options"]]
    done("%d command(s)" % len(show), {
        "commands": [{"name": c["name"], "usage": usage(c), "text": c["text"],
                      "options": [{"name": o["name"], "value": o.get("value"), "text": o["text"]} for o in c.get("options", [])]} for c in show],
        "options": cli["options"], "exit_codes": cli["exit_codes"]}, lines)


def text_of(path):
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError:
        return ""


def port_version():
    """port-version.txt: "Release v0.6.4 (<zip>)", then "SamiEnazi/infamous2-port <commit>"."""
    v = {"version": None, "commit": None, "source": None}
    lines = text_of(VERSION).splitlines()
    if lines:
        v["source"] = lines[0].strip()
        m = re.search(r"\bv(\d+(\.\d+)+)", lines[0])
        v["version"] = m and m.group(1)
        for line in lines:
            m = re.match(r"\S+/\S+ ([0-9a-f]{40})\s*$", line)
            if m:
                v["commit"] = m.group(1)
    elif os.path.exists(os.path.join(ROOT, ".git")):
        v["source"] = "git"
    return v


def cmd_version():
    v = port_version()
    done("inFAMOUS 2 port %s" % (v["version"] or "(unknown version)"),
         {"version": v["version"], "commit": v["commit"], "source": v["source"], "cli_schema": cli["schema"], "platform": "linux"})


# ---------------------------------------------------------------- what runs in this folder

def game_running():
    exe = os.path.realpath(os.path.join(BUILD, "Infamous2Recomp"))
    for pid in os.listdir("/proc") if os.path.isdir("/proc") else []:
        if pid.isdigit():
            try:
                if os.readlink("/proc/%s/exe" % pid).replace(" (deleted)", "") == exe:
                    return True
            except OSError:
                pass
    return False


def try_lock(f):
    if os.name == "nt":                     # (the tests run this file in Git Bash)
        import msvcrt
        msvcrt.locking(f.fileno(), msvcrt.LK_NBLCK, 1)
    else:
        import fcntl
        fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)


lock_file = None


def take_lock():
    """One install or update per folder. The file stays; the lock ends with this process (and the build it started)."""
    global lock_file
    os.makedirs(os.path.join(ROOT, "work"), exist_ok=True)
    f = open(os.path.join(ROOT, "work", "inf2-setup.lock"), "a")
    try:
        try_lock(f)
    except OSError:
        f.close()
        return False
    lock_file = f
    return True


def setup_running():
    global lock_file
    if not os.path.exists(os.path.join(ROOT, "work", "inf2-setup.lock")):
        return False
    if not take_lock():
        return True
    lock_file.close()
    lock_file = None
    return False


def not_running(why=""):
    if game_running():
        stop("game-running", "The game is running from this folder%s." % why)


SETUP_BUSY = "Setup or an update is already running in %s." % ROOT


# ---------------------------------------------------------------- status

def read_sfo(path):
    with open(path, "rb") as f:
        b = f.read()
    if b[:4] != b"\0PSF":
        raise ValueError("not a PARAM.SFO")
    keys, data, n = struct.unpack_from("<III", b, 8)
    o = {}
    for i in range(n):
        ko, fmt, ln, _, off = struct.unpack_from("<HHIII", b, 20 + 16 * i)
        k = b[keys + ko:b.index(b"\0", keys + ko)].decode()
        v = b[data + off:data + off + ln]
        o[k] = struct.unpack("<I", v[:4])[0] if fmt == 0x0404 else v.rstrip(b"\0").decode("utf-8", "replace")
    return o


def game_here():
    p = os.path.join(DISC, "PS3_GAME", "PARAM.SFO")
    if not os.path.isfile(p):
        return None
    try:
        s = read_sfo(p)
    except (ValueError, OSError, struct.error):
        s = {}
    i = str(s.get("TITLE_ID", ""))
    return {"title_id": i, "title": str(s.get("TITLE", "")), "kind": "psn" if i.startswith("NP") else "disc", "folder": DISC,
            "linked": os.path.islink(DISC)}


def missing_files():
    size = lambda n: os.path.getsize(os.path.join(BUILD, n)) if os.path.isfile(os.path.join(BUILD, n)) else 0
    bad = [] if size("Infamous2Recomp") else ["Infamous2Recomp"]
    if not size("libInfamous2Game.so") and not size("libInfamous2Game_v2.so"):
        bad.append("libInfamous2Game.so")
    return bad


def get_status():
    v, gone, game = port_version(), missing_files(), game_here()
    stamp = text_of(BUILT).strip()
    now = (text_of(VERSION).strip().splitlines() or [""])[-1].strip()
    current = stamp == now if stamp and now else None
    was = bool(stamp) or os.path.exists(os.path.join(ROOT, "work", "port", ".lift"))
    state = "installed" if not gone and game and not half_copy() else "damaged" if was or not gone else "not-installed"
    if setup_running():
        state = "installing"
    return {"folder": ROOT, "state": state, "installed": state == "installed", "version": v["version"], "commit": v["commit"],
            "build": {"exists": not gone, "from_version": v["version"] if current else None, "current": current, "missing": gone},
            "game": game, "running": game_running(), "setup_running": state == "installing",
            "folders": {"game": DISC, "saves": SAVES, "backups": BACKUPS, "mods": MODS, "logs": PLAY, "settings": SETTINGS},
            "update": None}


def half_copy():
    """tools/game_source.py was stopped while it copied the game in"""
    return re.search(r'"complete":\s*false', text_of(os.path.join(DISC, ".port-source.json"))) is not None


def status_text(s):
    if s["state"] == "installed":
        return "inFAMOUS 2 is installed and ready to play%s." % (
            ", built from another version of the port than the one in this folder: run install" if s["build"]["current"] is False else "")
    if s["state"] == "installing":
        return "Setup or an update is running in this folder."
    if s["state"] == "damaged":
        if s["build"]["missing"]:
            return "The game was built here, but %s is gone (a security tool?). Run install to build it again." % " and ".join(s["build"]["missing"])
        if s["game"]:
            return "Setup was stopped before the game's files were all copied (game/disc). Run install: it goes on from there."
        return "The game is built, but its game files (game/disc) are not here. Run install with --game."
    return "The game is not installed here yet. Run install with --game."


def cmd_status():
    s = get_status()
    m = status_text(s)
    lines = [m, "Port version: %s" % (s["version"] or "unknown")]
    if s["game"]:
        lines.append("Game: %s [%s]" % (s["game"]["title"], s["game"]["title_id"]))
    lines.append("Folder: " + ROOT)
    if s["running"]:
        lines.append("The game is running.")
    if opt.get("--online"):
        u = s["update"] = github()[0]
        lines.append({"available": "Update: %s is out" % u["latest"], "current": "Update: this is the newest version"}.get(
            u["state"], "Update: unknown. %s" % u["message"]))
    done(m, s, lines)


# ---------------------------------------------------------------- the scripts it runs

def kill_tree(pid):
    kids = {}
    for p in os.listdir("/proc") if os.path.isdir("/proc") else []:
        if p.isdigit():
            try:
                with open("/proc/%s/stat" % p) as f:
                    kids.setdefault(int(f.read().rsplit(")", 1)[1].split()[1]), []).append(int(p))
            except (OSError, IndexError, ValueError):
                pass
    todo, order = [pid], []
    while todo:
        p = todo.pop()
        order.append(p)
        todo += kids.get(p, [])
    for p in order:
        try:
            os.kill(p, signal.SIGTERM)
        except OSError:
            pass


def stopped(*_):
    if child:
        kill_tree(child.pid)
    os._exit(90)


def run(args, on_line, log=None):
    """One of the port's scripts; each line goes to on_line (and to the file log). Returns its exit code."""
    global child
    env = dict(os.environ, PORT_SETUP_NO_BOX="1")       # no message box: the result says it
    keep = {"pass_fds": (lock_file.fileno(),)} if lock_file and os.name != "nt" else {}
    for s in (signal.SIGTERM, signal.SIGINT) + ((signal.SIGHUP,) if hasattr(signal, "SIGHUP") else ()):
        signal.signal(s, stopped)
    child = subprocess.Popen([BASH] + args, cwd=ROOT, env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, **keep)
    f = None
    if log:
        os.makedirs(os.path.dirname(log), exist_ok=True)
        f = open(log, "w", encoding="utf-8", errors="replace")
    for b in child.stdout:
        line = b.decode("utf-8", "replace").rstrip("\r\n")
        if f:
            f.write(line + "\n")
            f.flush()
        on_line(line)
    code = child.wait()
    child = None
    if f:
        f.close()
    return code


CHECK = re.compile(r"^  (ok|note|MISS) +([^:]+): (.*)$")


def check_code(name):
    """tools/setup.sh's failed check -> the exit code (tools/recomplauncher.ps1's Get-CheckCode)"""
    if name in ("64-bit x86 Linux", "Processor", "C library", "Vulkan driver"):
        return 77
    if name == "Disc key":
        return 84
    if name == "License (.rap)":
        return 85
    if name.startswith("Game update") or name.startswith("Digital game"):
        return 75
    if name.startswith("Game"):
        return 71
    return 70 if name in ("engine", "base") else 79


INPUT = {71: "game", 72: "game", 84: "disckey", 85: "rap"}


def game_args():
    a = []
    for o in ("--rap", "--disc-key", "--rpcs3"):
        if opt.get(o):
            a += [o, full(opt[o])]
    return a + (["--no-rpcs3"] if opt.get("--no-rpcs3") or os.environ.get("PORT_SETUP_NO_RPCS3") == "1" else [])


def need_port_files():
    for f in ("setup.sh", "tools/setup.sh", "engine/CMakeLists.txt", "base/infamous2-lle/CMakeLists.txt"):
        if not os.path.isfile(os.path.join(ROOT, f)):
            stop("port-files-missing", "%s is missing from %s." % (f, ROOT))


def pick_game():
    """The game folder or file to use: --game, else the copy this folder keeps; None = neither. Stops when --game is none."""
    if not opt.get("--game"):
        return DISC if os.path.isfile(os.path.join(DISC, "PS3_GAME", "PARAM.SFO")) else None
    got = []
    if run([os.path.join(ROOT, "setup.sh"), "--check-game", full(opt["--game"])], got.append) == 0 and got:
        return full(got[-1])
    stop("not-a-game", "The game: no game in %s: no PS3_GAME folder, no NPUA80638 / NPEA00318 folder (PSN), no .pkg or .iso" % full(opt["--game"]),
         {"game": full(opt["--game"]), "input": "game", "checks": []})


def do_checks():
    """tools/setup.sh's step 1 -> the data of check; stops when a check failed"""
    need_port_files()
    game = pick_game()
    checks, why = [], []

    def line(s):
        m = CHECK.match(s)
        if s.startswith("== FAILED: "):
            why.append(s[11:])
            return
        if m and not (game is None and m.group(2) == "Game"):
            checks.append({"name": m.group(2), "result": {"ok": "ok", "note": "note", "MISS": "fail"}[m.group(1)], "detail": m.group(3)})
            if not as_json and command == "check":
                out("%-5s %s: %s" % (checks[-1]["result"], m.group(2), m.group(3)))
        elif s.strip() and not s.startswith(("== [", "  needs: ")) and not m:
            err(s)
    code = run([os.path.join(TOOLS, "setup.sh"), "--check-only"] + (["--disc", game] if game else []) + game_args(), line)
    data = {"game": game, "input": None, "checks": checks}
    bad = next((c for c in checks if c["result"] == "fail"), None)
    if bad:
        n = check_code(bad["name"])
        data["input"] = INPUT.get(n)
        stop("check-failed" if n == 79 else error_of(n), "%s: %s" % (bad["name"], bad["detail"]), data)
    if not checks or code not in (0, 1):
        stop("check-failed", why[0] if why else "The checks could not run (tools/setup.sh ended with exit code %d)." % code, data)
    return data


def cmd_check():
    d = do_checks()
    done("This PC can run the port, and this game copy can be used." if d["game"] else
         "This PC can run the port. No game copy was checked (give one with --game).", d, [
             "This PC can run the port%s" % (", and this game copy can be used." if d["game"] else ". No game copy was checked (give one with --game).")])


# How far a build is, from setup.sh's lines: the weights of its 8 steps and of step 7's parts are tools/install_gui.sh's
STEPS = (1, 7, 14, 0, 0, 1, 77, 0)
PARTS = {"inputs": (0, 0), "port": (0, 0), "firmware": (0, 2), "ppu": (2, 10), "spu": (12, 1), "jobs": (13, 8), "compile": (21, 79)}


class Build:
    def __init__(self):
        self.step, self.base, self.weight, self.part, self.text, self.detail, self.at = 0, 0, 0, None, "Getting ready", "", 0.0
        self.why, self.needs, self.miss, self.already, self.last, self.done, self.wrong = "", "", None, False, "", False, None

    def line(self, s):
        m = re.match(r"== \[(\d+)/\d+\] (.*?)(   \(.*)?$", s)
        c = CHECK.match(s)
        if m:
            self.step = int(m.group(1))
            self.base = sum(STEPS[:self.step - 1])
            self.weight = STEPS[self.step - 1] if self.step <= len(STEPS) else 0
            self.part, self.text, self.detail, self.at = None, m.group(2), "", self.base
        elif re.match(r"\[([a-z]+)\]$", s) and s[1:-1] in PARTS:
            self.part, self.detail = s[1:-1], ""
            self.at = self.base + self.weight * PARTS[self.part][0] / 100
        elif s.startswith("  progress: "):
            self.detail = s[12:]
            m = re.match(r"(\d+)%", self.detail)
            if m:
                a, n = PARTS.get(self.part, (0, 100))
                self.at = self.base + self.weight * (a + n * min(100, int(m.group(1))) / 100) / 100
        elif s.startswith("== FAILED: "):
            self.why = s[11:]
        elif s.startswith("== done"):
            self.done = True
        elif s.startswith("  needs: "):
            self.needs = s[9:]
        elif s.startswith("wrong-input "):
            self.wrong, self.why = s.split(" ", 2)[1:]
        elif s.startswith("progress 1 Already built"):
            self.already = True
        elif c and c.group(1) == "MISS" and not self.miss:
            self.miss = (c.group(2), c.group(3))
        if s.strip():
            self.last = s.strip()

    def fraction(self):
        return self.at / 100

    def say(self):
        part = ": " + self.part if self.part else ""
        return self.text + part + (": " + self.detail if self.detail else "")


def prepare(args, data, start=0.0):
    """setup.sh --prepare with these words; stops when it failed. start: how much of the bar is behind it."""
    b = Build()
    last = [None, 0.0]

    def line(s):
        b.line(s)
        if b.step and (b.say() != last[0] and time.time() - last[1] >= 1 or s.startswith("== [")):
            last[:] = [b.say(), time.time()]
            progress(start + (1 - start) * b.fraction(), b.say())
    code = run([os.path.join(ROOT, "setup.sh"), "--prepare"] + args, line)
    if "already_built" in data:             # (install's fields; update has none of them)
        data["already_built"] = b.already
    if code:
        # setup.sh knows 71 and 79; its lines say more
        n = 71 if code == 71 else check_code(b.miss[0]) if b.miss else 85 if b.needs.startswith("rap") else 84 if b.needs.startswith("disc-key") else 79
        if "input" in data:
            data["input"] = INPUT.get(n)
        stop(error_of(n), "%s: %s" % b.miss if b.miss else b.why or b.last or "Setup ended with exit code %d." % code, data)


def cmd_install():
    not_running()
    if not take_lock():
        stop("setup-running", SETUP_BUSY, {"already_built": False, "dry_run": bool(opt.get("--dry-run")), "input": None, "log": None})
    data = {"already_built": False, "dry_run": bool(opt.get("--dry-run")), "input": None, "log": os.path.join(PLAY, "setup.log")}
    need_port_files()
    progress(0, "Checking your PC and your game")
    if data["dry_run"]:
        data["log"] = None
        if not opt.get("--game") and not pick_game():
            data["input"] = "game"
            stop("not-a-game", "No game was given, and this folder keeps no copy yet.", data)
        do_checks()
        done("The checks passed. Nothing was built.", data)
    prepare((["--game", full(opt["--game"])] if opt.get("--game") else []) + game_args(), data)
    if data["already_built"]:
        done("The game is already built from this version and this copy.", data)
    if missing_files():
        stop("build-failed", "The build ended, but %s is not there." % " and ".join(missing_files()), data)
    progress(1, "Ready to play")
    done("The game is built and ready to play.", data)


# ---------------------------------------------------------------- update

def ask(path):
    api = (os.environ.get("PORT_SETUP_API") or "https://api.github.com").rstrip("/")       # (PORT_SETUP_API: tests)
    q = urllib.request.Request("%s/repos/%s/%s" % (api, REPO, path), headers={"User-Agent": "inFAMOUS2-port-updater", "Accept": "application/vnd.github+json"})
    with urllib.request.urlopen(q, timeout=15) as r:
        return json.loads(r.read().decode("utf-8"))


def number(v):
    return [int(x) for x in re.findall(r"\d+", (v or "").split("-")[0])]


def github():
    """(the answer of status --online and update, GitHub's newest release or None)"""
    v = port_version()
    a = {"state": "unknown", "installed": "v" + v["version"] if v["version"] else None, "latest": None, "title": None, "published": None,
         "url": None, "checked": None, "message": None}
    if not v["commit"]:
        a.update(state="off", message="This folder has no port-version.txt: there is no installed version to compare.")
        return a, None
    try:
        rel = ask("releases/latest")
        tag = next((t["commit"]["sha"] for t in ask("tags?per_page=100") if t["name"] == rel["tag_name"]), None)
    except (OSError, ValueError, KeyError, TypeError) as e:
        a["message"] = "GitHub could not be reached (%s)." % e
        return a, None
    a.update(latest=rel["tag_name"], title=rel.get("name"), url=rel.get("html_url"), published=(rel.get("published_at") or "")[:10] or None,
             checked=time.strftime("%Y-%m-%d %H:%M"))
    if tag == v["commit"]:
        a["state"] = "current"
    elif v["version"]:
        a["state"] = "available" if number(v["version"]) < number(rel["tag_name"]) else "current"
    else:
        a["message"] = "This copy does not say which version it is."
    return a, rel


# never touched by an update (tools/update_port.ps1's lists)
KEEP_TOP = {"game", "work", "play", "saves-backup", "tools-cache", "deps", "build", "eboot", "toolkit", "community"}
MINE = ("input.toml", "config.local.json", "settings.ini", "mods.ini", "spots.ini")


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def fetch_update(rel):
    """the release's Linux zip, size and SHA-256 checked"""
    page = "https://github.com/%s/releases" % REPO
    asset = next((x for x in rel.get("assets", []) if re.match(r"inFAMOUS2-port-v[\d.]+-Linux-x64\.zip$", x["name"])), None)
    if not asset:
        raise ValueError("the newest version (%s) has no Linux zip. See %s" % (rel["tag_name"], page))
    m = re.match(r"sha256:([0-9a-fA-F]{64})$", asset.get("digest") or "")
    if not m:
        raise ValueError("GitHub lists no SHA-256 for %s, so it can't be checked: not used. See %s" % (asset["name"], page))
    url = asset["browser_download_url"]
    if not os.environ.get("PORT_SETUP_API") and not url.startswith("https://github.com/%s/releases/download/" % REPO):
        raise ValueError("the download's address is not this project's on GitHub (%s): not used" % url)
    d = os.path.join(ROOT, "work", "update", "download")
    os.makedirs(d, exist_ok=True)
    path = os.path.join(d, asset["name"])
    if not (os.path.isfile(path) and sha256(path) == m.group(1).lower()):
        q = urllib.request.Request(url, headers={"User-Agent": "inFAMOUS2-port-updater"})
        with urllib.request.urlopen(q, timeout=60) as r, open(path + ".part", "wb") as f:
            n, t = 0, 0.0
            for b in iter(lambda: r.read(1 << 20), b""):
                f.write(b)
                n += len(b)
                if time.time() - t >= 1:
                    t = time.time()
                    progress(0.01 + 0.09 * n / max(1, asset["size"]), "Downloading the new version: %d%%" % (100 * n / max(1, asset["size"])))
        if os.path.getsize(path + ".part") != asset["size"] or sha256(path + ".part") != m.group(1).lower():
            os.remove(path + ".part")
            raise ValueError("%s has the wrong size or SHA-256: not used" % asset["name"])
        os.replace(path + ".part", path)
    return path


def copy_of_mine():
    """saves-backup/setup-<time>: the saves, the player's files and the present game"""
    d = os.path.join(BACKUPS, "setup-" + time.strftime("%Y%m%d-%H%M%S"))
    os.makedirs(os.path.join(d, "game"), exist_ok=True)
    if os.path.isdir(SAVES):
        shutil.copytree(SAVES, os.path.join(d, "savedata"))
    for f in MINE:
        if os.path.isfile(os.path.join(ROOT, f)):
            shutil.copy2(os.path.join(ROOT, f), d)
    for f in os.listdir(BUILD) if os.path.isdir(BUILD) else []:
        if f == "Infamous2Recomp" or f.startswith(("libInfamous2Game", "libSDL3")):
            shutil.copy2(os.path.join(BUILD, f), os.path.join(d, "game"), follow_symlinks=False)
    return d


def put_in_place(path):
    """the zip's files over this folder; the player's own folders and files, and anything behind a link, stay"""
    with zipfile.ZipFile(path) as z:
        names = [i for i in z.infolist() if not i.filename.endswith("/")]
        have = {i.filename for i in names}
        for need in ("port-version.txt", "setup.sh", "tools/setup.sh", "engine/CMakeLists.txt", "base/infamous2-lle/CMakeLists.txt"):
            if need not in have:
                raise ValueError("%s is not complete (%s is missing): not used" % (os.path.basename(path), need))
        if any(i.filename.startswith("/") or ".." in i.filename.split("/") or "\\" in i.filename for i in names):
            raise ValueError("a bad path in the zip: not used")
        names.sort(key=lambda i: i.filename == "port-version.txt")      # last: an update cut short starts again
        for i in names:
            top = i.filename.split("/")[0]
            to = os.path.join(ROOT, *i.filename.split("/"))
            if top in KEEP_TOP or i.filename in MINE or os.path.realpath(os.path.dirname(to)) != os.path.join(os.path.realpath(ROOT), *i.filename.split("/")[:-1]):
                continue
            data = z.read(i)
            if os.path.isfile(to) and not os.path.islink(to):
                with open(to, "rb") as f:
                    if f.read() == data:
                        continue                                        # unchanged: keeps its time, so the build skips it
            os.makedirs(os.path.dirname(to), exist_ok=True)
            with open(to + ".inf2-new", "wb") as f:
                f.write(data)
            os.chmod(to + ".inf2-new", (i.external_attr >> 16) & 0o777 or 0o644)
            os.replace(to + ".inf2-new", to)
        for d in ("engine", "base"):                                    # exactly the new version's (a link is never followed)
            for r, _, fs in os.walk(os.path.join(ROOT, d)) if not os.path.islink(os.path.join(ROOT, d)) else []:
                for f in fs:
                    if os.path.relpath(os.path.join(r, f), ROOT).replace(os.sep, "/") not in have:
                        os.remove(os.path.join(r, f))


def cmd_update():
    if os.environ.get("RECOMPLAUNCHER") == "1":
        stop("update-failed", "RecompLauncher installs the updates of this copy itself.")
    if os.path.exists(os.path.join(ROOT, ".git")) or os.path.exists(os.path.join(ROOT, "PLAN.md")):
        stop("update-failed", "This folder is a git clone: update it with git, then run install.")
    dry = bool(opt.get("--dry-run"))
    if not dry:
        not_running()
    if not take_lock():
        stop("setup-running", SETUP_BUSY)
    progress(0, "Asking GitHub for the newest version")
    a, rel = github()
    data = {"updated": False, "dry_run": dry, "update": a, "log": None}
    if a["state"] == "current":
        done("This is the newest version (%s)." % a["installed"], data)
    if a["state"] != "available":
        stop("update-failed", a["message"] or "GitHub gave no answer.", data)
    if dry:
        done("%s is out (this copy: %s). Nothing was changed." % (a["latest"], a["installed"]), data)
    tool, aside = os.path.join(TOOLS, "ps3tool.py"), os.path.join(ROOT, "work", "update", "ps3tool.py.before")
    try:
        path = fetch_update(rel)
        progress(0.12, "Keeping a copy of your saves and settings")
        kept = copy_of_mine()
        progress(0.13, "Putting the new version in place")
        put_in_place(path)
        if os.path.isfile(tool):            # in no release zip: setup gets the current one (below: the old one, when it can't)
            os.replace(tool, aside)
    except (OSError, ValueError, zipfile.BadZipFile) as e:
        stop("update-failed", str(e), data)
    data["log"] = os.path.join(PLAY, "setup.log")
    try:
        prepare([], data, 0.15)
    finally:
        if not os.path.isfile(tool) and os.path.isfile(aside):
            shutil.copy2(aside, tool)
        if missing_files():                 # not built: the game from before goes back
            for f in os.listdir(os.path.join(kept, "game")):
                os.makedirs(BUILD, exist_ok=True)
                shutil.copy2(os.path.join(kept, "game", f), os.path.join(BUILD, f), follow_symlinks=False)
    shutil.rmtree(os.path.join(kept, "game"), ignore_errors=True)
    os.remove(path)
    data["updated"] = True
    progress(1, "Ready to play")
    done("Updated to %s. The game is built and ready to play." % a["latest"], data)


# ---------------------------------------------------------------- play

def cmd_play():
    args = []
    for o in spec["options"]:
        v = opt.get(o["name"])
        if v is None or not o.get("linux"):
            continue
        args.append(o["linux"])
        if o.get("value"):
            top = 100 if o["name"] == "--volume" else 1000
            if not re.match(r"\d{1,4}$", v) or int(v) > top:
                stop("bad-value", "%s takes a whole number from 0 to %d, not '%s'." % (o["name"], top, v))
            args.append(v)
    dry = bool(opt.get("--dry-run"))
    log = os.path.join(PLAY, "launcher.log")
    data = {"dry_run": dry, "session": None, "minutes": None, "game_exit_code": None, "log": log}
    if setup_running():
        stop("setup-running", SETUP_BUSY, data)
    need_port_files()
    if missing_files():
        stop("not-built", status_text(get_status()) if os.path.exists(BUILT) else "the game is not built yet (%s)" % os.path.join(BUILD, "Infamous2Recomp"), data)
    if dry:
        done("The game is built. It was not started.", data)
    not_running(" already")
    tail = []

    def line(s):
        if not s.strip():
            return
        (err if as_json else out)(s)
        m = re.search(r"Session folder: (.+)$", s)
        if m:
            data["session"] = m.group(1).strip()
            event("started", session=data["session"])
        m = re.search(r"Exited \(code (\d+)\) after (\d+) min\. Logs: (.+)$", s)
        if m:
            data.update(game_exit_code=int(m.group(1)), minutes=int(m.group(2)), session=m.group(3).strip())
        elif data["game_exit_code"] is None:
            tail.append(s.strip())
            del tail[:-8]
    code = run([os.path.join(ROOT, "setup.sh"), "--play"] + args, line, log)
    n = data["game_exit_code"]
    if n is None:
        stop("play-failed", " ".join(tail) or "The game did not start (exit code %d)." % code, data)
    if n == 4:
        stop("cpu-too-old", "The game stopped: this processor can't run it.", data)
    if n == 5:
        stop("vulkan-failed", "The game stopped: it couldn't start Vulkan on this PC's graphics card.", data)
    if n:
        stop("game-ended-badly", "The game ended with code 0x%X after %d min." % (n, data["minutes"]), data)
    done("The game ended normally after %d min." % data["minutes"], data)


# ---------------------------------------------------------------- settings.ini and mods.ini: lines

def read_lines(path):
    """A file's lines, each with its own line end; every byte one letter"""
    if not os.path.isfile(path):
        return []
    with open(path, "rb") as f:
        return re.findall(r"[^\n]*\n|[^\n]+", f.read().decode(BYTES))


def write_lines(path, lines):
    with open(path + ".new", "wb") as f:    # beside it, then put in its place: never half a file
        f.write("".join(lines).encode(BYTES))
    os.replace(path + ".new", path)


def line_end(lines, default="\n"):
    return ("\r\n" if lines[0].endswith("\r\n") else "\n") if lines and lines[0].endswith("\n") else default


# ---------------------------------------------------------------- settings

settings = []


def load_settings():
    """recomplauncher.json's settings: the F2 menu's own table (tools/make_rl_settings.py)"""
    for f in (os.path.join(TOOLS, "recomplauncher.json"), os.path.join(ROOT, "recomplauncher.json")):
        if os.path.isfile(f):
            with open(f, encoding="utf-8") as h:
                settings[:] = json.load(h)["settings"]
            return
    stop("port-files-missing", "recomplauncher.json (the list of settings) is missing from %s." % ROOT)


def ini_key(line):
    m = re.match(r"[ \t]*([^=\s#;\[][^=]*?)[ \t]*=", line)
    return m.group(1) if m else ""


def read_ini():
    ini = {}
    for line in read_lines(SETTINGS):
        k = ini_key(line)
        if k and k not in ini:
            ini[k] = line.split("=", 1)[1].strip()
    return ini


def as_number(s):
    return float(s) if re.match(r"\s*[-+]?(\d+\.?\d*|\.\d+)\s*$", s) else None


def same(a, b):
    return a.lower() == b.lower() or (as_number(a) is not None and as_number(a) == as_number(b))


def keys_of(s):
    return [s["slider"]["key"]] if "slider" in s else list(dict.fromkeys(k for c in s["choices"] for k in c["set"]))


def preset_row(s):
    """a row the Quality preset also sets: changed by hand, the preset says Custom (as F2 writes it)"""
    p = next((x for x in settings if x["id"] == "preset"), None)
    return bool(p) and s["id"] != "preset" and all(k in p["defaults"] for k in keys_of(s))


def choice_label(s, values):
    return next((c["label"] for c in s["choices"] if all(same(values.get(k, ""), v) for k, v in c["set"].items())), None)


def plain_number(x):
    x = round(x, 4)
    return int(x) if x == int(x) else x


def view(s, ini):
    """One setting as the JSON shows it"""
    mine = keys_of(s)
    default = {k: s["defaults"].get(k, "") for k in mine}
    now = {k: ini.get(k) or default[k] for k in mine}
    v = {"name": s["id"], "label": s["label"], "group": s["group"], "advanced": bool(s.get("advanced")),
         "kind": "range" if "slider" in s else "choice", "value": None, "default": None}
    if "slider" in s:
        r = s["slider"]
        for n, x in (("value", now), ("default", default)):
            if as_number(x[r["key"]]) is not None:
                v[n] = plain_number(as_number(x[r["key"]]))
        v.update(min=r["min"], max=r["max"], step=r["step"])
    else:
        v.update(value=choice_label(s, now), default=choice_label(s, default), choices=[c["label"] for c in s["choices"]])
        if v["value"] is None and s["id"] == "preset":
            v["value"] = "Custom"
    v.update(keys=now, help=s.get("help", ""))
    return v


def find_setting(name):
    load_settings()
    for field in ("id", "label"):
        for s in settings:
            if s[field].lower() == name.lower():
                return s
    stop("unknown-setting", "There is no setting '%s'." % name, {"names": [s["id"] for s in settings]})


def setting_line(v):
    x = "(custom: %s)" % " ".join("%s=%s" % i for i in v["keys"].items()) if v["value"] is None else v["value"]
    of = "%s to %s, step %s" % (v["min"], v["max"], v["step"]) if v["kind"] == "range" else " | ".join(v["choices"])
    return "%-17s %-26s %s  [%s]" % (v["name"], v["label"], x, of)


def save_ini(put, drop=()):
    """Puts put (key -> value) into settings.ini and takes drop's lines out; the other lines stay as they are. True = changed."""
    lines = read_lines(SETTINGS)
    nl, new, seen = line_end(lines), [], set()
    for line in lines:
        k = ini_key(line)
        if k and k in put:
            new.append("%s=%s%s" % (k, put[k], re.search(r"(\r?\n)?$", line).group(0)))
            seen.add(k)
        elif not (k and k in drop):
            new.append(line)
    if not lines and put:                   # the game's own first lines
        new = [x + nl for x in ("# inFAMOUS 2 port -- settings of the in-game menu (F2, or hold L3+R3).",
                                "# Same names and values as the environment variables; a variable that is",
                                "# set when the game starts wins over its line here.")]
    for k in put:
        if k not in seen:
            if new and not new[-1].endswith("\n"):
                new[-1] += nl
            new.append("%s=%s%s" % (k, put[k], nl))
    if new == lines:
        return False
    write_lines(SETTINGS, new)
    return True


def cmd_settings_list():
    load_settings()
    ini = read_ini()
    v = [view(s, ini) for s in settings]
    lines, g = [], ""
    for x in v:
        if x["group"] != g:
            g = x["group"]
            lines += ["", g]
        lines.append(setting_line(x))
    done("%d settings" % len(v), {"file": SETTINGS, "settings": v}, lines[1:])


def cmd_settings_get():
    v = view(find_setting(rest[0]), read_ini())
    done(setting_line(v).strip(), {"file": SETTINGS, "setting": v})


def cmd_settings_set():
    s, want = find_setting(rest[0]), rest[1].strip()
    if "slider" in s:
        r = s["slider"]
        n = float(want) if re.match(r"-?\d+(\.\d+)?$", want) else None
        steps = None if n is None else (n - r["min"]) / r["step"]
        if n is None or not r["min"] <= n <= r["max"] or abs(steps - round(steps)) > 0.0001:
            stop("bad-value", "'%s' (%s) takes a number from %s to %s in steps of %s, not '%s'." % (s["id"], s["label"], r["min"], r["max"], r["step"], want),
                 {"setting": view(s, read_ini())})
        put = {r["key"]: "%d" % round(n) if r["format"] == "%d" else "%.2f" % n}
    else:
        c = next((c for c in s["choices"] if c["label"].lower() == want.lower()), None)
        # the value as the file has it, when the setting is one line
        c = c or next((c for c in s["choices"] if len(c["set"]) == 1 and same(list(c["set"].values())[0], want)), None)
        if not c:
            stop("bad-value", "'%s' (%s) takes one of: %s; not '%s'." % (s["id"], s["label"], ", ".join(c["label"] for c in s["choices"]), want),
                 {"setting": view(s, read_ini())})
        put = dict(c["set"])
    if preset_row(s):
        put["PS3_QUALITY_PRESET"] = "custom"
    not_running(": it would write its own settings over this one (change it in the game: F2)")
    before = view(s, read_ini())["value"]
    changed = save_ini(put)
    v = view(s, read_ini())
    done("%s (%s) is %s from the next start." % (v["name"], v["label"], v["value"]), {"file": SETTINGS, "changed": changed, "before": before, "setting": v})


def cmd_settings_reset():
    if bool(rest) == bool(opt.get("--all")):
        stop("usage", "Give one setting's name, or --all.")
    load_settings()
    which = list(settings) if opt.get("--all") else [find_setting(rest[0])]
    not_running(": it would write its own settings back (change them in the game: F2)")
    drop = {k for s in which for k in keys_of(s) + (["PS3_QUALITY_PRESET"] if preset_row(s) else [])}
    changed = save_ini({}, drop)
    ini = read_ini()
    done("All %d settings are at their defaults." % len(which) if opt.get("--all") else "%s (%s) is at its default." % (which[0]["id"], which[0]["label"]),
         {"file": SETTINGS, "changed": changed, "settings": [view(s, ini) for s in which]})


# ---------------------------------------------------------------- mods (the same files as F2 > Mods: engine/docs/MODS.md)

def ini_name(folder):
    """a folder name as mods.ini has it: the bytes of the name"""
    return folder.encode("utf-8", "surrogateescape").decode(BYTES)


def section(line):
    t = line.strip()
    return t[1:-1] if len(t) > 2 and t[0] == "[" and t[-1] == "]" else None


def lower(s):
    return "".join(chr(ord(c) + 32) if "A" <= c <= "Z" else c for c in s)


def get_mods():
    off, cur = {}, None
    for line in read_lines(MODS_INI):
        n = section(line)
        m = re.match(r"[ \t]*on[ \t]*=[ \t]*(.*?)\s*$", line)
        if n is not None:
            cur = lower(n)
        elif cur and m:
            off[cur] = m.group(1) == "0"
    dirs = []
    subs = lambda d: sorted((n for n in os.listdir(d) if n[0] != "." and os.path.isdir(os.path.join(d, n))), key=str.lower)
    for n in subs(MODS) if os.path.isdir(MODS) else []:
        if os.path.isfile(os.path.join(MODS, n, "mod.json")):
            dirs.append(n)
        else:
            dirs += [n + "/" + e for e in subs(os.path.join(MODS, n)) if os.path.isfile(os.path.join(MODS, n, e, "mod.json"))]
    mods = []
    for d in dirs:
        m = {"folder": d, "name": d.split("/")[-1], "version": None, "author": None, "enabled": not off.get(lower(ini_name(d))), "problem": None}
        try:
            with open(os.path.join(MODS, d, "mod.json"), encoding="utf-8-sig") as f:
                j = json.load(f)
            m.update({k: str(j[k]) for k in ("name", "version", "author") if j.get(k)})
            if str(j.get("game", "")).lower() not in ("inf2", "infamous2", "i2"):
                m["problem"] = "its mod.json doesn't say it is for inFAMOUS 2 (game: '%s'): the game doesn't use it" % j.get("game", "")
        except (OSError, ValueError, AttributeError):
            m["problem"] = "its mod.json can't be read"
        mods.append(m)
    return mods


def cmd_mods_list():
    m, use = get_mods(), read_ini().get("PS3_GAME_MODS") != "0"
    text = "%d mod(s) in the mods folder%s" % (len(m), "" if use else ". Mods are switched off as a whole (settings set mods On)")
    done(text, {"folder": MODS, "use_mods": use, "mods": m},
         [text] + ["%-4s %s  (%s %s)%s" % ("on" if x["enabled"] else "off", x["folder"], x["name"], x["version"], " -- " + x["problem"] if x["problem"] else "") for x in m])


def set_mod(on):
    mods, want = get_mods(), rest[0].replace("\\", "/").rstrip("/")
    hit = [m for m in mods if m["folder"].lower() == want.lower()] or [m for m in mods if m["name"].lower() == want.lower()]
    if len(hit) != 1:
        stop("unknown-mod", "%d mods are called '%s': give the folder's name." % (len(hit), want) if hit else "There is no mod '%s' in %s." % (want, MODS),
             {"folders": [m["folder"] for m in mods]})
    m = hit[0]
    not_running(": it would write its own choices over this one (change it in the game: F2 > Mods)")
    changed = m["enabled"] != on
    if changed:
        name, lines = ini_name(m["folder"]), read_lines(MODS_INI)
        nl, new, here, put = line_end(lines), [], False, False
        if not lines:
            new = [x + nl for x in ("# inFAMOUS 2 port: the game mods the menu turned off, the options picked and the mods",
                                    "# put first (F2 > Mods). A mod not listed here is on, with its default options, in", "# folder order.")]
        for line in lines:
            n = section(line)
            if n is not None:
                here = lower(n) == lower(name)
            if here and n is None and re.match(r"[ \t]*on[ \t]*=", line):
                continue
            new.append(line)
            if here and n is not None and not on and not put:
                new[-1] += "" if line.endswith("\n") else nl
                new.append("on = 0" + nl)
                put = True
        if on:                              # a section with nothing left in it goes, as the game writes it
            for i in range(len(new) - 1, -1, -1):
                n = section(new[i])
                if n is not None and lower(n) == lower(name) and (i + 1 == len(new) or section(new[i + 1]) is not None):
                    del new[i]
        elif not put:
            if new and not new[-1].endswith("\n"):
                new[-1] += nl
            new += ["[%s]%s" % (name, nl), "on = 0" + nl]
        write_lines(MODS_INI, new)
        m = next(x for x in get_mods() if x["folder"] == m["folder"])
    done("%s is %s from the next start." % (m["folder"], "on" if on else "off"), {"changed": changed, "mod": m})


# ---------------------------------------------------------------- saves

def file_time(t):
    return datetime.datetime.fromtimestamp(t).strftime("%Y-%m-%dT%H:%M:%S")


def save_kind(folder):
    """What a save folder is, from its name: the game's own slots, the quick saves (90000 is the newest) and the mission history."""
    m = re.search(r"_INF2_MISSION_([0-9]+)$", folder)
    if m:
        return "mission", int(m.group(1))
    m = re.search(r"_INFAMOUS2_([0-9]+)$", folder)
    n = int(m.group(1)) if m else 0
    return "save" if not m else "autosave" if n == 0 else "quick" if n >= 90000 else "save", n


def save_notes(p):
    """PC.INI: what the player and the port wrote about the save."""
    try:
        with open(os.path.join(p, "PC.INI"), encoding="utf-8", errors="replace") as f:
            o = dict(l.rstrip("\r\n").split("=", 1) for l in f if l.find("=") > 0)
    except OSError:
        o = {}
    try:
        t = float(o.get("played", "x"))
    except ValueError:
        t = -1.0
    return {"name": o.get("name", ""), "note": o.get("note", ""), "played": int(t) if 0 <= t < 1e9 else None}


def cmd_saves_list():
    slots = []
    order = ("autosave", "save", "quick", "mission")
    for d in sorted(os.listdir(SAVES), key=lambda x: (order.index(save_kind(x)[0]), save_kind(x)[1], x)) if os.path.isdir(SAVES) else []:
        p = os.path.join(SAVES, d)
        if not os.path.isdir(p):
            continue
        try:
            s = read_sfo(os.path.join(p, "PARAM.SFO"))
        except (OSError, ValueError, struct.error):
            s = {}
        st = [os.stat(os.path.join(r, f)) for r, _, fs in os.walk(p) for f in fs]
        pc = save_notes(p)
        slots.append({"folder": d, "kind": save_kind(d)[0], "name": pc["name"], "note": pc["note"], "played": pc["played"], "title": str(s.get("SUB_TITLE", "")), "detail": str(s.get("DETAIL", "")), "bytes": sum(x.st_size for x in st),
                      "modified": file_time(max(x.st_mtime for x in st)) if st else None})
    copies = sorted((d for d in os.listdir(BACKUPS) if os.path.isdir(os.path.join(BACKUPS, d))), reverse=True) if os.path.isdir(BACKUPS) else []
    done("%d save slot(s), %d copies in saves-backup" % (len(slots), len(copies)),
         {"folder": SAVES, "saves": slots, "backup_folder": BACKUPS, "backups": copies},
         ["%d save slot(s) in %s" % (len(slots), SAVES)] + ["  %s  %s  %s%s" % (s["folder"], s["modified"], " ".join(s["title"].split()), "  (%s)" % s["name"] if s["name"] else "") for s in slots] +
         ["%d copies in %s" % (len(copies), BACKUPS)] + ["  " + c for c in copies])


def cmd_saves_backup():
    files = sum(len(fs) for _, _, fs in os.walk(SAVES))
    if not files:
        stop("no-saves", "There are no saves in %s." % SAVES)
    said_ = []
    if run([os.path.join(TOOLS, "saves_backup.sh"), ROOT.replace("\\", "/"), "0"], said_.append):
        stop("internal-error", "The copy failed: %s" % " ".join(said_))
    new = any(s.startswith("Saves backed up to ") for s in said_)
    d = os.path.join(BACKUPS, max(x for x in os.listdir(BACKUPS) if re.match(r"\d{8}-\d{6}$", x)))
    done("%d files copied to %s" % (files, d) if new else "The saves have not changed since the last copy: " + d, {"changed": new, "files": files, "folder": d})


# ---------------------------------------------------------------- logs

def newest_session():
    s = [d for d in os.listdir(PLAY) if re.match(r"\d{8}-\d{6}$", d) and os.path.isdir(os.path.join(PLAY, d))] if os.path.isdir(PLAY) else []
    return max(s) if s else None


def file_row(p):
    st = os.stat(p)
    return {"path": p, "bytes": st.st_size, "modified": file_time(st.st_mtime)}


def cmd_logs_latest():
    s = newest_session()
    d = os.path.join(PLAY, s) if s else None
    files = [file_row(os.path.join(d, f)) for f in sorted(os.listdir(d), key=str.lower) if os.path.isfile(os.path.join(d, f))] if s else []
    setup, launcher = [file_row(os.path.join(PLAY, n)) if os.path.isfile(os.path.join(PLAY, n)) else None for n in ("setup.log", "launcher.log")]
    if not s and not setup and not launcher:
        stop("no-logs", "There are no logs in %s yet." % PLAY)
    head = "The newest session: " + d if s else "The game has not been played here yet; there is a setup or launcher log."
    done(head, {"session": d, "files": files, "setup_log": setup, "launcher_log": launcher},
         ([head] if s else []) + ["  %s  (%d bytes, %s)" % (f["path"], f["bytes"], f["modified"]) for f in files + [setup, launcher] if f])


def private_rules():
    """The user's name, home folder and PC name out of a text. Folder names elsewhere on the PC stay."""
    homes = [h for h in dict.fromkeys([os.environ.get("HOME"), os.path.expanduser("~"), os.path.realpath(os.path.expanduser("~"))]) if h and len(h) > 1]
    split = lambda h: [re.escape(p) for p in re.split(r"[\\/]+", h.rstrip("\\/"))]
    rules = [(r"(?i)" + r"[\\/]+".join(split(h)) + r"(?!\w)", "<home>") for h in homes]
    # (not the PS3's own dev_hdd0/home/00000001)
    rules += [(r"(?<![\w.-])(/var)?/home/(?!\d{8}\b)[^/\s\"':]+", "<home>"), (r"(?i)\b[a-z]:[\\/]+Users[\\/]+[^\\/:*?\"<>|\r\n]+", "<home>")]
    names = [os.path.basename(h.rstrip("\\/")) for h in homes] + [os.environ.get("USER"), os.environ.get("USERNAME")]
    try:
        names.append(getpass.getuser())
    except (OSError, KeyError, ImportError):
        pass
    word = r"(?i)(?<![^\W_])%s(?![^\W_])"
    rules += [(word % re.escape(n), "<user>") for n in dict.fromkeys(names) if n and n != "root"]
    if socket.gethostname():
        rules.append((word % re.escape(socket.gethostname()), "<pc>"))
    return [(re.compile(a), b) for a, b in rules]


def cmd_logs_bundle():
    s, most = newest_session(), 16 << 20
    take, left = [], []
    for f in sorted(os.listdir(os.path.join(PLAY, s)), key=str.lower) if s else []:
        p = os.path.join(PLAY, s, f)
        if os.path.isfile(p):
            take.append((s + "/" + f, p)) if os.path.splitext(f)[1] in (".log", ".tsv", ".txt", ".ini") else left.append(s + "/" + f)
    take += [(n, os.path.join(PLAY, n)) for n in ("setup.log", "launcher.log") if os.path.isfile(os.path.join(PLAY, n))]
    if not take:
        stop("no-logs", "There are no logs in %s yet." % PLAY)
    take += [(n, os.path.join(ROOT, n)) for n in ("settings.ini", "mods.ini", "port-version.txt") if os.path.isfile(os.path.join(ROOT, n))]
    path = full(opt["--out"]) if opt.get("--out") else os.path.join(PLAY, "bug-report-%s.zip" % time.strftime("%Y%m%d-%H%M%S"))
    if not path.lower().endswith(".zip"):
        stop("usage", "--out needs a file name that ends with .zip.")
    if os.path.lexists(path):
        stop("usage", "%s is there already: give another name." % path)
    if not os.path.isdir(os.path.dirname(path)):
        stop("usage", "There is no folder %s." % os.path.dirname(path))
    rules = private_rules()
    with zipfile.ZipFile(path, "x", zipfile.ZIP_DEFLATED) as z:
        for name, p in take + [("status.json", None)]:
            if p:
                with open(p, "rb") as f:
                    skip = max(0, os.path.getsize(p) - most)
                    f.seek(skip)
                    b = f.read(most)
                try:
                    text = b.decode("utf-8")
                except UnicodeDecodeError:
                    text = b.decode(BYTES)
                if skip:
                    text = "(the last %d MB of this file)\n" % (most >> 20) + text
            else:
                text = dumps(get_status())
            for a, r in rules:
                text = a.sub(r, text)
            z.writestr(name, text.encode("utf-8", "replace"))
    names = [n for n, _ in take] + ["status.json"]
    done("%s has %d files. Nothing was sent anywhere: look through it, then attach it to your bug report." % (path, len(names)),
         {"zip": path, "bytes": os.path.getsize(path), "files": names, "left_out": left})


# ----------------------------------------------------------------

def main():
    global cli
    for f in ("inf2_cli.json", "play.sh", "saves_backup.sh"):
        if not os.path.isfile(os.path.join(TOOLS, f)):
            m, h = "tools/%s is missing from %s." % (f, ROOT), "Unpack the port's release zip into this folder again."
            if as_json:
                result(False, 70, "port-files-missing", m, h, None)
            else:
                err(m + "\n" + h)
            sys.exit(70)
    with open(os.path.join(TOOLS, "inf2_cli.json"), encoding="utf-8") as f:
        cli = json.load(f)
    read_command_line()
    {"help": cmd_help, "version": cmd_version, "status": cmd_status, "check": cmd_check, "install": cmd_install, "update": cmd_update,
     "play": cmd_play, "settings list": cmd_settings_list, "settings get": cmd_settings_get, "settings set": cmd_settings_set,
     "settings reset": cmd_settings_reset, "mods list": cmd_mods_list, "mods enable": lambda: set_mod(True),
     "mods disable": lambda: set_mod(False), "saves list": cmd_saves_list, "saves backup": cmd_saves_backup,
     "logs latest": cmd_logs_latest, "logs bundle": cmd_logs_bundle}[command]()


if __name__ == "__main__":
    try:
        main()
    except Exception as e:                  # (SystemExit passes)
        import traceback
        err(traceback.format_exc())
        stop("internal-error", "%s: %s" % (type(e).__name__, e))
