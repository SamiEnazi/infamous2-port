"""inf2 (tools/inf2.ps1 / inf2.sh), every command with and without --json, in a made-up port folder with a difficult name.

    python tests/cli/test_cli.py [windows] [linux] [--log <file>] [--keep]      exit code = failed checks
    (needs: pip install jsonschema. INF2_TEST_DIR: where to make the folder)

No game files, no build, no download: the game, the build (tools/setup_build.ps1, tools/setup.sh), the game's start
(tools/play.ps1, tools/play.sh) and GitHub (a server on 127.0.0.1) are stand-ins; the rest is the port's own code. Every
line of --json output is checked against docs/cli-output.schema.json, and the commands, options, errors and exit codes in
docs/CLI.md, the schema and both scripts against tools/inf2_cli.json. "windows" runs tools/inf2.ps1 (Windows PowerShell 5.1),
"linux" inf2.sh; without a word, the one of this system. Both together (Git Bash on Windows): their answers are compared.
"""
import hashlib
import http.server
import io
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

import jsonschema

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))


def load(*p):
    with open(os.path.join(REPO, *p), encoding="utf-8") as f:
        return json.load(f)


CLI = load("tools", "inf2_cli.json")
SCHEMA = jsonschema.Draft7Validator(load("docs", "cli-output.schema.json"))
RL = ("recomplauncher.json",) if os.path.isfile(os.path.join(REPO, "recomplauncher.json")) else ("tools", "recomplauncher.json")    # (the full zip)
TABLE = load(*RL)["settings"]
STARTERS = [n for n in ("inf2.sh",) if os.path.isfile(os.path.join(REPO, n))]
CODE = {e: r["code"] for r in CLI["exit_codes"] for e in r["errors"]}
WIN = os.name == "nt"
OLD, NEW = "1" * 40, "2" * 40
PS3_HOME = "game/dev_hdd0/home/00000001/save stays, /home/00000001 too"
fails = checks = 0
log = None


def say(s):
    print(s, flush=True)
    if log:
        log.write(s + "\n")
        log.flush()


def check(ok, what, more=""):
    global fails, checks
    checks += 1
    if not ok:
        fails += 1
    say("%s %s%s" % ("ok  " if ok else "FAIL", what, "" if ok else "  -> %s" % (more,)))
    return ok


def text(*p):
    with open(os.path.join(REPO, *p), encoding="utf-8") as f:
        return f.read()


# ---------------------------------------------------------------- the lists

def check_lists():
    doc = text("docs", "CLI.md")
    names = [c["name"] for c in CLI["commands"]]
    parts = {}
    for part in re.split(r"^### `inf2 ", doc, flags=re.M)[1:]:
        head = re.match(r"([a-z ]+?)(?: [<\[-][^`]*)?`", part)
        parts[head.group(1) if head else part[:40]] = re.split(r"^##+ ", part, flags=re.M)[0]
    check(sorted(parts) == sorted(names), "docs/CLI.md has a section for every command and no other", set(parts) ^ set(names))
    for c in CLI["commands"]:
        want = {o["name"] for o in c.get("options", [])}
        have = set(re.findall(r"^\| `(--[a-z0-9-]+)", parts.get(c["name"], ""), re.M))
        check(want == have, "docs/CLI.md: the options of %s" % c["name"], (want, have))
    rows = {int(a): set(re.findall(r"`([a-z0-9-]+)`", b)) for a, b in re.findall(r"^\| (\d+) \|([^|]*)\|", doc, re.M)}
    check(rows == {r["code"]: set(r["errors"]) for r in CLI["exit_codes"]}, "docs/CLI.md: the table of exit codes and errors", rows)
    p = SCHEMA.schema["definitions"]["result"]["properties"]
    check(p["exit_code"]["enum"] == [r["code"] for r in CLI["exit_codes"]], "the schema's exit codes")
    check(set(p["error"]["enum"]) == {None} | set(CODE), "the schema's errors", set(p["error"]["enum"]) ^ ({None} | set(CODE)))
    check(set(SCHEMA.schema["definitions"]["command"]["enum"]) == set(names) | {""}, "the schema's commands")
    for f, call in (("inf2.ps1", r'Stop-Cli "([a-z-]+)"'), ("inf2.py", r'stop\("([a-z-]+)"')):
        used = set(re.findall(call, text("tools", f)))
        check(used <= set(CODE), "tools/%s uses no other errors" % f, used - set(CODE))
    for n in STARTERS:
        t = text(n)
        got = re.findall(r'"exit_code":(\d+),"error":"([a-z-]+)"', t) + re.findall(r"\bfail (\d+) ([a-z-]+) ", t)
        check(got and all(CODE.get(e) == int(c) for c, e in got), n + ": its own errors", got)
    theirs = set(re.findall(r'"(\d\d)":', text(*RL)))
    check(theirs and theirs <= {str(r["code"]) for r in CLI["exit_codes"]}, "every exit code of recomplauncher.json is in the list", theirs)


# ---------------------------------------------------------------- the made-up folder

def sfo(**kv):
    keys = data = idx = b""
    for n, v in sorted(kv.items()):
        b = v.encode() + b"\0"
        idx += struct.pack("<HHIII", len(keys), 0x0204, len(b), (len(b) + 3) & ~3, len(data))
        keys += n.encode() + b"\0"
        data += b.ljust((len(b) + 3) & ~3, b"\0")
    keys = keys.ljust((len(keys) + 3) & ~3, b"\0")
    return b"\0PSF" + struct.pack("<IIII", 0x101, 20 + len(idx), 20 + len(idx) + len(keys), len(kv)) + idx + keys + data


def put(p, b=b"x"):
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "wb") as f:
        f.write(b if isinstance(b, bytes) else b.encode("utf-8"))


def get(p):
    with open(p, "rb") as f:
        return f.read()


BUILD_PS1 = r'''param([string]$Source, [string]$Rpcs3, [string]$DiscKey, [string]$Rap, [switch]$NoShortcut, [switch]$NoAsk, [switch]$Cleanup, [switch]$Pgo)
# stand-in (tests/cli/test_cli.py): the lines of the real one, no build
if ([Console]::IsOutputRedirected) { [Console]::OutputEncoding = [Text.Encoding]::UTF8 }
$root = Split-Path -Parent $PSScriptRoot
"== [1/10] checking your PC"; "== [2/10] tools"; "  progress: 50% of something"; Start-Sleep -Seconds ([int]$env:FAKE_BUILD_SECONDS)
"== [3/10] your game"
$d = Join-Path $root "game\disc\PS3_GAME"; [void][IO.Directory]::CreateDirectory($d)
if ($Source -and $Source -ne (Join-Path $root "game\disc")) {
    foreach ($f in [IO.Directory]::GetFiles((Join-Path $Source "PS3_GAME"), "*", "AllDirectories")) {
        $to = $d + $f.Substring((Join-Path $Source "PS3_GAME").Length)
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($to)); [IO.File]::Copy($f, $to, $true)
    }
}
"== [8/10] the game"; "[ppu]"; "  progress: 40%"; Start-Sleep -Milliseconds 1200
if ($env:FAKE_BUILD_FAIL) { "== FAILED: $env:FAKE_BUILD_FAIL"; exit 1 }
$b = Join-Path $root "work\port\build"; [void][IO.Directory]::CreateDirectory($b)
foreach ($f in "Infamous2Recomp.exe", "Infamous2Game.dll", "SDL3.dll") { [IO.File]::WriteAllText("$b\$f", "stand-in") }
"== [10/10] done"; "== done"; exit 0
'''
PLAY_PS1 = r'''# stand-in (tests/cli/test_cli.py): the lines of the real one, no game
if ([Console]::IsOutputRedirected) { [Console]::OutputEncoding = [Text.Encoding]::UTF8 }
$root = Split-Path -Parent $PSScriptRoot
if ($env:FAKE_PLAY_FAIL) { $env:FAKE_PLAY_FAIL; exit 1 }
$s = Join-Path $root ("play\" + (Get-Date -Format "yyyyMMdd-HHmmss")); [void][IO.Directory]::CreateDirectory($s)
[IO.File]::WriteAllText("$s\stderr.log", "args: $args`nhome: $env:USERPROFILE\Documents\x`nname: $env:USERNAME`n")
[IO.File]::WriteAllText("$s\crash.dmp", "not text")
"Press F9 in the game window whenever something feels slow or stutters. Session folder: $s"
"Exited (code 0x{0:X}) after 3 min. Logs: {1}" -f [int]$env:FAKE_GAME_EXIT, $s
'''
SETUP_SH = r'''#!/usr/bin/env bash
# stand-in (tests/cli/test_cli.py): the lines of the real one, no build
root="$(cd "$(dirname "$0")/.." && pwd)"; disc=""; rap=""; only=0
while [ $# -gt 0 ]; do case "$1" in --disc) shift; disc="$1" ;; --rap) shift; rap="$1" ;; --disc-key|--rpcs3) shift ;; --check-only) only=1 ;; esac; shift; done
miss=0; ok() { printf '  %-5s %s: %s\n' "$1" "$2" "$3"; [ "$1" = MISS ] && miss=1; return 0; }
echo "== [1/8] checking your system"
ok ok "64-bit x86 Linux" "Linux"; ok note RPCS3 "not used"
sfo="$disc/PS3_GAME/PARAM.SFO"; [ -f "$sfo" ] || sfo="$disc/PARAM.SFO"
if [ -z "$disc" ]; then ok MISS Game "--disc <your game>"
elif grep -qa BCES01143 "$sfo"; then
    ok ok Game "inFAMOUS 2 [BCES01143] (tested)"
    [ -d "$disc/PS3_GAME/USRDIR/cache" ] || ok MISS "Game files" "files are missing from this copy"
elif grep -qa NPUA80638 "$sfo" && grep -qa 01.00 "$sfo"; then ok MISS "Digital game" "this PSN copy is version 01.00; the port needs 01.03"
elif grep -qa NPUA80638 "$sfo"; then [ -f "$rap" ] || { ok MISS "License (.rap)" "give your .rap file with --rap <file>"; echo "  needs: rap UP9000-NPUA80638_00-TEST"; }
else ok MISS Game "[BLES00001] is not inFAMOUS 2"; fi
[ $only = 1 ] && exit $miss
[ $miss = 0 ] || { echo "== FAILED: fix the MISS items above first"; exit 1; }
echo "== [2/8] tools"; echo "  progress: 50% of something"; sleep "${FAKE_BUILD_SECONDS:-0}"
echo "== [7/8] the game"; echo "[ppu]"; echo "  progress: 40%"; sleep 1.2
[ -z "${FAKE_BUILD_FAIL:-}" ] || { echo "== FAILED: $FAKE_BUILD_FAIL"; exit 1; }
[ "$disc" -ef "$root/game/disc" ] || { mkdir -p "$root/game/disc" && cp -r "$disc/PS3_GAME" "$root/game/disc/"; }
mkdir -p "$root/work/port/build"; for f in Infamous2Recomp libInfamous2Game.so; do printf '#!/bin/sh\n' > "$root/work/port/build/$f"; chmod +x "$root/work/port/build/$f"; done
echo "== done"
'''
PLAY_SH = r'''#!/usr/bin/env bash
# stand-in (tests/cli/test_cli.py): the lines of the real one, no game
root="$(cd "$(dirname "$0")/.." && pwd)"
[ -z "${FAKE_PLAY_FAIL:-}" ] || { echo "$FAKE_PLAY_FAIL"; exit 1; }
s="$root/play/$(date +%Y%m%d-%H%M%S)"; mkdir -p "$s"
printf 'args: %s\nhome: %s/x\nname: %s\n' "$*" "$HOME" "${USER:-${USERNAME:-}}" > "$s/stderr.log"; echo "not text" > "$s/crash.dmp"
command -v cygpath >/dev/null && s="$(cygpath -m "$s")"
echo "Press F9 in the game window whenever something feels slow or stutters. Session folder: $s"
echo "Exited (code ${FAKE_GAME_EXIT:-0}) after 3 min. Logs: $s"; exit "${FAKE_GAME_EXIT:-0}"
'''


def port_files():
    """what a release zip would put there, with the stand-ins"""
    files = {}
    for n in os.listdir(os.path.join(REPO, "tools")):
        p = os.path.join(REPO, "tools", n)
        if os.path.isfile(p) and n != "ps3tool.py" and os.path.getsize(p) < 200000:
            files["tools/" + n] = get(p)
    for n in STARTERS + ["setup.sh"]:
        files[n] = get(os.path.join(REPO, n))
    files["recomplauncher.json"] = get(os.path.join(REPO, *RL))
    files.update({
        "engine/CMakeLists.txt": b"# x\n", "base/infamous2-lle/CMakeLists.txt": b"# x\n", ".port-files": b"x\n",
        "tools/setup_build.ps1": BUILD_PS1.encode(), "tools/play.ps1": PLAY_PS1.encode(),
        "tools/setup.sh": SETUP_SH.encode(), "tools/play.sh": PLAY_SH.encode(),
        "port-version.txt": ("Release v0.6.4 (test.zip)\nSamiEnazi/infamous2-port %s\n" % OLD).encode()})
    return files


def make_folder(d):
    for n, b in port_files().items():
        p = os.path.join(d, *n.split("/"))
        put(p, b)
        if n.endswith(".sh"):
            os.chmod(p, 0o755)


def make_games(g):
    disc = dict(TITLE="inFAMOUS 2", TITLE_ID="BCES01143", APP_VER="01.00")
    put(os.path.join(g, "empty folder", "readme.txt"))
    put(os.path.join(g, "other game", "PS3_GAME", "PARAM.SFO"), sfo(TITLE="Another game", TITLE_ID="BLES00001", APP_VER="01.00"))
    put(os.path.join(g, "cut short", "PS3_GAME", "PARAM.SFO"), sfo(**disc))
    put(os.path.join(g, "good (1)", "PS3_GAME", "PARAM.SFO"), sfo(**disc))
    for f in ("core.psarc", "music.psarc", "install1/infamous1.psarc_s", "install2/infamous2.psarc_s"):
        put(os.path.join(g, "good (1)", "PS3_GAME", "USRDIR", "cache", "psarc", *f.split("/")), b"PSAR made up")
    put(os.path.join(g, "psn old", "PARAM.SFO"), sfo(TITLE="inFAMOUS 2", TITLE_ID="NPUA80638", APP_VER="01.00", CONTENT_ID="UP9000-NPUA80638_00-TESTTESTTESTTEST"))
    put(os.path.join(g, "psn old", "USRDIR", "EBOOT.BIN"), b"made up")


class GitHub(http.server.BaseHTTPRequestHandler):
    tag, sha, assets, hits = "v0.6.4", OLD, {}, 0

    def do_GET(self):
        GitHub.hits += 1
        base = "http://127.0.0.1:%d" % self.server.server_port
        if self.path.endswith("/releases/latest"):
            b = json.dumps({"tag_name": self.tag, "name": "Test " + self.tag, "body": "", "html_url": base + "/r", "published_at": "2026-12-16T00:00:00Z", "assets": [
                {"name": n, "size": len(z), "digest": "sha256:" + hashlib.sha256(z).hexdigest(), "browser_download_url": base + "/dl/" + n} for n, z in self.assets.items()]}).encode()
        elif "/tags" in self.path:
            b = json.dumps([{"name": self.tag, "commit": {"sha": self.sha}}]).encode()
        elif self.path.startswith("/dl/") and self.path[4:] in self.assets:
            b = self.assets[self.path[4:]]
        else:
            self.send_response(404)
            self.end_headers()
            return
        self.send_response(200)
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)

    def log_message(self, *a):
        pass


# ---------------------------------------------------------------- running it

BASH = shutil.which("bash") or "/bin/bash"
if WIN:                                     # (System32's bash.exe is WSL's)
    up = shutil.which("git") or r"C:\Program Files\Git\cmd\git.exe"
    while up != os.path.dirname(up) and not os.path.isfile(os.path.join(up, "bin", "bash.exe")):
        up = os.path.dirname(up)
    BASH = os.path.join(up, "bin", "bash.exe")


class Port:
    def __init__(self, kind, top, api):
        self.kind, self.dir = kind, os.path.join(top, "Port \u00dcn\u00ef \u6f22\u5b57 & (x) [1] 100% !a! ^b;c,d=e's")
        self.games = os.path.join(top, "games \u0645\u0644\u0641 & (y)")
        self.env = dict(os.environ, PORT_SETUP_API=api, PORT_SETUP_NO_RPCS3="1", FAKE_BUILD_SECONDS="0", PYTHONDONTWRITEBYTECODE="1")
        for k in ("RECOMPLAUNCHER", "PS3_PORT_LAUNCHER", "FAKE_BUILD_FAIL", "FAKE_GAME_EXIT", "FAKE_PLAY_FAIL"):
            self.env.pop(k, None)
        if kind == "windows":
            self.env["PSExecutionPolicyPreference"] = "Restricted"      # as on a stock Windows
        else:
            self.env["PORT_PYTHON"] = sys.executable.replace("\\", "/")
            if WIN:                         # (Git Bash doesn't turn every /c/... path into Windows' form for Windows' Python)
                put(os.path.join(top, "python.sh"), """#!/usr/bin/env bash
a=(); for x in "$@"; do case "$x" in /*) x="$(cygpath -w "$x")" ;; esac; a+=("$x"); done
MSYS2_ARG_CONV_EXCL='*' exec "%s" "${a[@]}"
""" % self.env["PORT_PYTHON"])
                self.env["PORT_PYTHON"] = os.path.join(top, "python.sh").replace("\\", "/")
        self.answers, self.events = {}, []
        make_folder(self.dir)
        make_games(self.games)
        put(os.path.join(self.saves(), "BCES01143AUTO", "PARAM.SFO"), sfo(TITLE="inFAMOUS 2", SUB_TITLE="Slot 1\nGood", DETAIL="1:00"))
        put(os.path.join(self.saves(), "BCES01143AUTO", "DATA.BIN"), b"save one")

    def saves(self):
        return os.path.join(self.dir, "game", "gamedata", "dev_hdd0", "home", "00000001", "savedata")

    def path(self, *p):
        return os.path.join(self.dir, *p)

    def start(self, args, **env):
        if self.kind == "windows":          # as docs/CLI.md says it, every word in quotes
            line = 'powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%s" %s' % (self.path("tools", "inf2.ps1"), " ".join('"%s"' % a for a in args))
        else:
            line = [BASH, self.path("inf2.sh").replace("\\", "/")] + list(args)
        return subprocess.Popen(line, cwd=self.games, env=dict(self.env, **env), stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE)

    def run(self, *args, code=0, error=None, plain=True, **env):
        """with --json, then (plain) without; checks the lines, the exit code and the error; returns the result object"""
        p = self.start(list(args) + ["--json"], **env)
        out, errs = p.communicate(timeout=300)
        r = self.read(args, out, errs, p.returncode, code, error)
        if plain:
            p = self.start(list(args), **env)
            o2, e2 = p.communicate(timeout=300)
            t = (o2 + e2).decode("utf-8", "replace")
            check(p.returncode == code and t.strip() and '"schema"' not in t and "Traceback" not in t and (code or o2.strip()),
                  "%s: %s, plain text" % (self.kind, " ".join(args)), (p.returncode, t[-600:]))
        return r

    def read(self, args, out, errs, rc, code, error):
        what = "%s: %s --json" % (self.kind, " ".join(args))
        nothing = {"data": {}, "message": "", "error": None, "exit_code": None}
        try:
            lines = [json.loads(x) for x in out.decode("ascii").splitlines()]
        except ValueError as e:
            check(False, what + ", JSON in plain ASCII on every line", (e, out[-500:], errs[-500:]))
            return nothing
        bad = [(e.message[:300], list(e.path)) for x in lines for e in SCHEMA.iter_errors(x)]
        bad += [x["type"] for x in lines[:-1] if x["type"] != "event"] + ([] if lines and lines[-1]["type"] == "result" else ["no result"])
        r = lines[-1] if lines else nothing
        check(not bad, what + ", every line as the schema says", (bad, str(r)[:900]))
        check((rc, r["exit_code"], r["error"]) == (code, code, error) and (error is None or CODE[error] == code), what + ", exit code %d %s" % (code, error or ""),
              (rc, r["exit_code"], r["error"], r["message"], errs[-800:].decode("utf-8", "replace")))
        self.events = lines[:-1]
        f = [x["fraction"] for x in self.events if x["event"] == "progress"]
        if f:
            check(f == sorted(f), what + ", progress never goes back", f)
        self.answers[" ".join(args)] = r
        return r


def test(p):
    k = p.kind
    g = lambda x: os.path.join(p.games, x)
    # -- help, version, wrong words
    for words in ((), ("help",)):
        check(len(p.run(*words)["data"]["commands"]) == len(CLI["commands"]), k + ": help has every command")
    check([c["name"] for c in p.run("help", "settings")["data"]["commands"]] == [c["name"] for c in CLI["commands"] if c["name"].startswith("settings")], k + ": help settings")
    check(p.run("install", "--help")["data"]["commands"][0]["name"] == "install", k + ": install --help runs nothing")
    v = p.run("version")["data"]
    check((v["version"], v["commit"], v["platform"], v["cli_schema"]) == ("0.6.4", OLD, k, CLI["schema"]), k + ": version", v)
    for words in (("dance",), ("settings",), ("settings", "dance"), ("status", "--bogus"), ("status", "extra"), ("install", "--game"), ("install", "--game", "--rap"),
                  ("status", "--online=yes"), ("settings", "get"), ("settings", "reset"), ("help", "dance")):
        p.run(*words, code=2, error="usage", plain=words == ("dance",))
    # -- before an install
    s = p.run("status")["data"]
    check((s["state"], s["installed"], s["game"], s["build"]["exists"], s["folder"]) == ("not-installed", False, None, False, p.dir), k + ": status before an install", s)
    p.run("logs", "latest", code=88, error="no-logs")
    p.run("logs", "bundle", code=88, error="no-logs", plain=False)
    p.run("play", code=80, error="not-built")
    r = p.run("check")
    check(r["data"].get("game") is None and len(r["data"].get("checks", [])) > 1, k + ": check without a game: the PC only", r)
    for name, code, error, field in (("not there", 71, "not-a-game", "game"), ("empty folder", 71, "not-a-game", "game"), ("other game", 71, "not-a-game", "game"),
                                     ("cut short", 71, "not-a-game", "game"), ("psn old", 75, "game-update-missing", None)):
        for c in ("check", "install"):
            r = p.run(c, "--game", g(name), code=code, error=error, plain=name == "other game")
            check(r["data"].get("input") == field, "%s: %s with '%s': data.input" % (k, c, name), r)
    p.run("install", code=71, error="not-a-game", plain=False)
    check(p.run("status", plain=False)["data"]["build"]["exists"] is False, k + ": a refused install builds nothing")
    p.run("check", "--game", g("good (1)"))
    r = p.run("install", "--game=good (1)", "--dry-run")                # a path from the folder it was started in
    check(r["data"].get("dry_run") and not os.path.exists(p.path("work", "port", "build")), k + ": install --dry-run builds nothing", r)
    # -- a build that stops, then one that works, and a second start meanwhile
    r = p.run("install", "--game", g("good (1)"), code=79, error="build-failed", plain=False, FAKE_BUILD_FAIL="the disk is full")
    check("the disk is full" in r["message"] and os.path.isfile(r["data"].get("log") or ""), k + ": a failed install says why and where its log is", r)
    check(p.run("status", plain=False)["data"]["installed"] is False, k + ": not installed after a failed build")
    test_stopped(p, g("good (1)"))
    a = p.start(["install", "--game", g("good (1)"), "--json"], FAKE_BUILD_SECONDS="30")
    time.sleep(12 if k == "windows" else 5)
    p.run("install", "--game", g("good (1)"), code=69, error="setup-running")
    p.run("update", code=69, error="setup-running", plain=False)
    p.run("play", code=69, error="setup-running", plain=False)
    check(p.run("status", plain=False)["data"]["state"] == "installing", k + ": status during an install")
    out, errs = a.communicate(timeout=300)
    r = p.read(["install (the first one)"], out, errs, a.returncode, 0, None)
    check(r["data"].get("already_built") is False and p.events and p.events[-1]["fraction"] == 1, k + ": the first install went on and finished", r)
    r = p.run("install", "--game", g("good (1)"))
    check(r["data"].get("already_built"), k + ": a second install does nothing", r)
    check(p.run("install", plain=False)["data"].get("already_built"), k + ": install without --game uses the kept copy")
    s = p.run("status")["data"]
    check((s["state"], s["installed"], s["build"]["current"], (s["game"] or {}).get("title_id"), (s["game"] or {}).get("kind")) == ("installed", True, True, "BCES01143", "disc"),
          k + ": status after it", s)
    # -- play
    r = p.run("play", "--dry-run")
    check(r["data"].get("dry_run") and r["data"]["session"] is None, k + ": play --dry-run", r)
    r = p.run("play", "--volume", "50", "--no-hud", "--fps=90")
    d = r["data"]
    ses = d.get("session") or ""
    check(d.get("game_exit_code") == 0 and d["minutes"] == 3 and os.path.isdir(ses) and os.path.samefile(os.path.dirname(os.path.dirname(ses)), p.dir), k + ": play waits and says where the logs are", r)
    check([x["event"] for x in p.events] == ["started"], k + ": play: one started event", p.events)
    args = get(os.path.join(ses, "stderr.log")).decode("utf-8").splitlines()[0]
    check(args == ("args: -Volume 50 -Fps 90 -NoHud" if k == "windows" else "args: --volume 50 --fps 90 --no-hud"), k + ": play hands the options on", args)
    p.run("play", "--volume", "loud", code=2, error="bad-value", plain=False)
    p.run("play", "--volume", "101", code=2, error="bad-value", plain=False)
    p.run("play", code=4, error="cpu-too-old", plain=False, FAKE_GAME_EXIT="4")
    p.run("play", code=5, error="vulkan-failed", plain=False, FAKE_GAME_EXIT="5")
    p.run("play", code=86, error="game-ended-badly", plain=False, FAKE_GAME_EXIT="3")
    r = p.run("play", code=82, error="play-failed", plain=False, FAKE_PLAY_FAIL="no such drive")
    check("no such drive" in r["message"], k + ": play says why the game didn't start", r["message"])
    p.run("play", plain=False)
    test_settings(p)
    test_mods(p)
    test_saves(p)
    test_logs(p)
    test_running(p)
    test_update(p)
    # -- a file of the port gone
    for f, words in ((("engine", "CMakeLists.txt"), ("check",)), (("tools", "inf2.py"), ("status",)), (("tools", "inf2_cli.json"), ("status",))):
        if k == "windows" and f[-1] == "inf2.py":
            continue        # (nothing stands before tools/inf2.ps1 on Windows: PowerShell itself says it is missing)
        f = p.path(*f)
        os.rename(f, f + ".away")
        p.run(*words, code=70, error="port-files-missing", plain=False)
        os.rename(f + ".away", f)


def test_stopped(p, game):
    """only inf2 itself is ended during an install: the build it started ends too"""
    if WIN and p.kind == "linux":
        say("skip linux: inf2 is ended during an install (needs Linux' signals)")
        return
    a = p.start(["install", "--game", game, "--json"], FAKE_BUILD_SECONDS="90")
    time.sleep(12 if WIN else 5)
    check(p.run("status", plain=False)["data"]["setup_running"], p.kind + ": an install runs")
    a.kill() if WIN else a.terminate()
    end = time.time() + 20
    while time.time() < end and p.run("status", plain=False)["data"]["setup_running"]:
        time.sleep(1)
    check(time.time() < end, p.kind + ": inf2 was ended, and the build stopped with it")
    a.stdout.close()
    a.stderr.close()


def test_settings(p):
    k, ini = p.kind, p.path("settings.ini")
    nl = b"\r\n" if k == "windows" else b"\n"
    r = p.run("settings", "list")["data"]["settings"]
    check([s["name"] for s in r] == [s["id"] for s in TABLE] and not os.path.exists(ini), k + ": settings list has recomplauncher.json's %d settings and writes nothing" % len(TABLE))
    odd = [(s["name"], s["value"], s["default"], s["keys"]) for s in r if s["default"] is None or s["value"] != s["default"]]
    check(not odd, k + ": without a file every setting is at its default", odd)
    check("60" in p.run("settings", "get", "fps")["data"]["setting"]["choices"], k + ": settings get fps")
    r = p.run("settings", "set", "fps", "60")
    check(r["data"]["setting"]["value"] == "60", k + ": settings set fps 60", r)
    b = get(ini)
    check(b.count(nl) == b.count(b"\n") == 4 and b.startswith(b"# inFAMOUS 2 port -- settings") and b.endswith(b"PS3RECOMP_FPS_CAP=60" + nl), k + ": a new file starts as the game's own", b)
    # a file with lines inf2 doesn't know, odd bytes, either line end and no line end at the end
    label = next(s["label"] for s in TABLE if s["id"] == "fps")
    for end in (b"\r\n", b"\n"):
        was = end.join([b"# my own note \xe9\xff", b"PS3RECOMP_FPS_CAP=60", b"", b"; another", b"SOME_NEW_KEY = a=b ", b"PS3_QUALITY_PRESET=high", b"[x]", b"LAST=1"])
        put(ini, was)
        p.run("settings", "set", "fps", "Unlimited", plain=False)
        check(get(ini) == was.replace(b"CAP=60", b"CAP=0"), k + ": settings set changes its own line only (%r)" % end, get(ini))
        p.run("settings", "set", label.upper(), "60", plain=False)      # (by its label)
        check(get(ini) == was, k + ": and back: the same file, byte for byte", get(ini))
        r = p.run("settings", "set", "fps", "60", plain=False)
        check(r["data"]["changed"] is False and get(ini) == was, k + ": the same value again changes nothing")
        p.run("settings", "reset", "fps", plain=False)
        check(get(ini) == was.replace(b"PS3RECOMP_FPS_CAP=60" + end, b""), k + ": settings reset takes its line out", get(ini))
    # every setting: the first two and the last choice, or both ends of the range, set and read back
    os.remove(ini)
    bad = []
    for s in TABLE:
        vals = [c["label"] for c in s["choices"]] if "choices" in s else [s["slider"]["min"], s["slider"]["max"]]
        for v in vals[:2] + (vals[-1:] if len(vals) > 2 else []):
            out = p.start(["settings", "set", s["id"], str(v), "--json"]).communicate()[0]
            o = json.loads(out.decode().splitlines()[-1])
            if not o["ok"] or o["data"]["setting"]["value"] != v:
                bad.append((s["id"], v, o["message"], o["data"]))
    check(not bad, k + ": every setting takes its values and reads back the same", bad[:3])
    lines = get(ini).decode().replace("\r\n", "\n").split("\n")
    p.answers["the settings file"] = {"lines": lines}
    keys = {x.split("=")[0] for x in lines if "=" in x and x[0] != "#"}
    check(keys <= {x for s in TABLE for x in s["defaults"]} | {"PS3_QUALITY_PRESET"}, k + ": only the table's keys are written", keys)
    p.run("settings", "list", plain=False)
    p.run("settings", "set", "fps", "61", code=2, error="bad-value")
    p.run("settings", "set", "dance", "1", code=2, error="unknown-setting")
    s = next(s for s in TABLE if "slider" in s)
    r = p.run("settings", "set", s["id"], str(s["slider"]["max"] + s["slider"]["step"]), code=2, error="bad-value", plain=False)
    check(str(s["slider"]["max"]) in r["message"], k + ": a bad number: the message has the range", r["message"])
    put(ini, get(ini) + b"SOME_NEW_KEY=1\n")
    r = p.run("settings", "reset", "--all")
    check(all(s["value"] == s["default"] for s in r["data"]["settings"]) and b"SOME_NEW_KEY=1" in get(ini), k + ": settings reset --all keeps other lines", get(ini))


def test_mods(p):
    k, ini = p.kind, p.path("mods.ini")
    check(p.run("mods", "list")["data"]["mods"] == [], k + ": mods list, no mods folder")
    for d, game in (("Red Cole", "inf2"), ("pack/a [b]", "infamous2"), (".off", "inf2"), ("other", "inf1")):
        put(p.path("mods", *d.split("/"), "mod.json"), json.dumps({"name": d + " name", "version": "1.0", "author": "me", "game": game}))
    put(p.path("mods", "broken", "mod.json"), "{")
    r = p.run("mods", "list")["data"]["mods"]
    check([(m["folder"], m["enabled"], bool(m["problem"])) for m in r] == [("broken", True, True), ("other", True, True), ("pack/a [b]", True, False), ("Red Cole", True, False)], k + ": mods list", r)
    was = b"# mine\n[red cole]\npick.look = 2\n\n[gone mod]\non = 0\n"
    put(ini, was)
    p.run("mods", "disable", "red cole")
    check(get(ini) == was.replace(b"[red cole]\n", b"[red cole]\non = 0\n"), k + ": mods disable adds one line", get(ini))
    check([m["enabled"] for m in p.run("mods", "list", plain=False)["data"]["mods"] if m["folder"] == "Red Cole"] == [False], k + ": and it is off")
    p.run("mods", "enable", "Red Cole name")
    check(get(ini) == was, k + ": mods enable takes it out again: the same file", get(ini))
    p.run("mods", "disable", "pack/a [b]", plain=False)
    check(get(ini) == was + b"[pack/a [b]]\non = 0\n", k + ": a mod without a section gets one", get(ini))
    p.run("mods", "enable", "pack\\a [b]", plain=False)
    check(get(ini) == was, k + ": and it goes again", get(ini))
    r = p.run("mods", "enable", "nobody", code=88, error="unknown-mod")
    check("Red Cole" in r["data"]["folders"], k + ": an unknown mod: the folders are in the answer")


def test_saves(p):
    k = p.kind
    r = p.run("saves", "list")["data"]
    check([s["folder"] for s in r["saves"]] == ["BCES01143AUTO"] and "Slot 1" in r["saves"][0]["title"], k + ": saves list", r)
    more = ("BCES01143_INFAMOUS2_10", "BCES01143_INFAMOUS2_2", "BCES01143_INFAMOUS2_0", "BCES01143_INFAMOUS2_90000", "BCES01143_INF2_MISSION_3")
    for d in more:
        put(os.path.join(p.saves(), d, "STATE"), b"x")
    put(os.path.join(p.saves(), more[0], "PC.INI"), "name=Any% \u00e9\nnote=a=b\nplayed=125.9\n".encode("utf-8"))
    put(os.path.join(p.saves(), more[1], "PC.INI"), b"played=nan\nname\n")
    r = p.run("saves", "list")["data"]["saves"]
    got = {s["folder"]: s for s in r}
    check([s["folder"] for s in r] == [more[2], "BCES01143AUTO", more[1], more[0], more[3], more[4]] and [s["kind"] for s in r] == ["autosave", "save", "save", "save", "quick", "mission"],
          k + ": saves list: the order and the kinds", r)
    check((got[more[0]]["name"], got[more[0]]["note"], got[more[0]]["played"]) == ("Any% \u00e9", "a=b", 125) and got[more[1]]["played"] is None and got[more[1]]["name"] == "",
          k + ": saves list: name, note and time", r)
    for d in more:
        shutil.rmtree(os.path.join(p.saves(), d))
    a, live = os.path.join("BCES01143AUTO", "DATA.BIN"), os.path.join(p.saves(), "BCES01143AUTO", "DATA.BIN")
    r = p.run("saves", "backup", plain=False)["data"]
    check(r["changed"] and get(os.path.join(r["folder"], a)) == b"save one", k + ": saves backup", r)
    r2 = p.run("saves", "backup")["data"]
    check(not r2["changed"] and r2["folder"] == r["folder"], k + ": the same saves are not copied twice", r2)
    put(live, b"save two, longer")
    r3 = p.run("saves", "backup", plain=False)["data"]
    check(r3["changed"] and r3["folder"] != r["folder"] and get(os.path.join(r["folder"], a)) == b"save one" and get(os.path.join(r3["folder"], a)) == b"save two, longer",
          k + ": changed saves get a new copy, the old one stays", r3)
    check(get(live) == b"save two, longer", k + ": the saves themselves are untouched")
    check(len(p.run("saves", "list", plain=False)["data"]["backups"]) >= 2, k + ": saves list shows the copies")
    os.rename(p.saves(), p.saves() + ".away")
    p.run("saves", "backup", code=88, error="no-saves")
    os.rename(p.saves() + ".away", p.saves())


def test_logs(p):
    k = p.kind
    r = p.run("logs", "latest")["data"]
    check(r["session"] and "stderr.log" in [os.path.basename(f["path"]) for f in r["files"]] and r["setup_log"], k + ": logs latest", r)
    home, user = os.path.expanduser("~"), os.environ.get("USERNAME") or os.environ.get("USER") or "nobody"
    put(os.path.join(r["session"], "more.log"), "\n".join([
        home, home.replace("\\", "/"), home.replace("\\", "\\\\"), home.lower() + "\\x", "/" + home[0].lower() + home[2:].replace("\\", "/") if WIN else home + "/a b/c",
        "/home/somebody/x", "user=%s." % user, "Xx%sxX stays" % user, PS3_HOME]))
    b = p.run("logs", "bundle", plain=False)["data"]
    with zipfile.ZipFile(b["zip"]) as z:
        inside = {n: z.read(n).decode("utf-8") for n in z.namelist()}
    s = os.path.basename(r["session"])
    check(sorted(inside) == sorted(b["files"]) and {s + "/stderr.log", "setup.log", "launcher.log", "port-version.txt", "status.json"} <= set(inside) and b["left_out"] == [s + "/crash.dmp"],
          k + ": logs bundle: the files", b)
    word = re.compile(r"(?i)(?<![^\W_])%s(?![^\W_])|somebody" % re.escape(user))
    leaks = [(n, x[:300]) for n, t in inside.items() for x in t.splitlines() if word.search(x) or home.lower() in x.lower()]
    check(not leaks, k + ": logs bundle: no user name or home folder in it", leaks[:5])
    check("Xx%sxX stays" % user in inside[s + "/more.log"] and PS3_HOME in inside[s + "/more.log"], k + ": logs bundle: the rest of the text stays")
    check(json.loads(inside["status.json"])["state"] == "installed", k + ": logs bundle: status.json")
    out = os.path.join(p.games, "my \u0645\u0644\u0641 report.zip")
    p.run("logs", "bundle", "--out", out, plain=False)
    size = os.path.getsize(out)
    p.run("logs", "bundle", "--out", out, code=2, error="usage")
    check(os.path.getsize(out) == size, k + ": logs bundle never overwrites a file")


def test_running(p):
    """a program with the game's name runs from this folder: the commands that would get in its way say so"""
    if p.kind == "windows":
        exe, args, source = p.path("work", "port", "build", "Infamous2Recomp.exe"), ["-n", "200", "127.0.0.1"], os.path.join(os.environ["SystemRoot"], "System32", "PING.EXE")
    elif WIN:
        say("skip linux: the game runs (needs Linux' /proc)")
        return
    else:
        exe, args, source = p.path("work", "port", "build", "Infamous2Recomp"), ["200"], os.path.realpath(shutil.which("sleep"))
    was, answers = get(exe), dict(p.answers)
    put(exe, get(source))
    os.chmod(exe, 0o755)
    q = subprocess.Popen([exe] + args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        check(p.run("status", plain=False)["data"]["running"] is True, p.kind + ": status says that the game runs")
        for words in (("play",), ("install",), ("update",), ("settings", "set", "fps", "60"), ("settings", "reset", "--all"), ("mods", "disable", "Red Cole")):
            p.run(*words, code=87, error="game-running", plain=words == ("play",))
        for words in (("settings", "list"), ("mods", "list"), ("saves", "backup"), ("logs", "latest")):
            p.run(*words, plain=False)
    finally:
        q.kill()
        q.wait()
    p.answers = answers                     # (what compare() looks at: the answers without a running game)
    time.sleep(1)
    put(exe, was)


def test_update(p):
    k, version = p.kind, p.path("port-version.txt")
    was = get(version)
    GitHub.tag, GitHub.sha = "v0.6.4", OLD
    r = p.run("update")
    check(r["data"].get("updated") is False and r["data"]["update"]["state"] == "current", k + ": update: the newest already", r)
    files = port_files()
    files.update({"port-version.txt": ("Release v9.0.0 (test.zip)\nSamiEnazi/infamous2-port %s\n" % NEW).encode(), "tools/new file.txt": b"new",
                  "settings.ini": b"from the zip", "saves-backup/x.txt": b"from the zip"})
    b = io.BytesIO()
    with zipfile.ZipFile(b, "w") as z:
        for n, d in files.items():
            i = zipfile.ZipInfo(n)
            i.external_attr = (0o755 if n.endswith(".sh") else 0o644) << 16
            z.writestr(i, d)
    GitHub.assets = {"inFAMOUS2-port-v9.0.0-%s.zip" % ("Windows-full" if k == "windows" else "Linux-x64"): b.getvalue()}
    GitHub.tag, GitHub.sha = "v9.0.0", NEW
    hits = GitHub.hits
    check(p.run("status", plain=False)["data"]["update"] is None and GitHub.hits == hits, k + ": status asks GitHub nothing on its own")
    check(p.run("status", "--online")["data"]["update"]["state"] == "available", k + ": status --online")
    r = p.run("update", "--dry-run")
    check(r["data"].get("updated") is False and r["data"]["update"]["latest"] == "v9.0.0" and not os.path.exists(p.path("tools", "new file.txt")), k + ": update --dry-run", r)
    put(p.path("settings.ini"), b"PS3RECOMP_FPS_CAP=60\n")
    put(p.path("engine", "old file.c"), b"old")
    saves = {f: get(os.path.join(d, f)) for d, _, fs in os.walk(p.saves()) for f in fs}
    p.run("update", plain=False, RECOMPLAUNCHER="1", code=89, error="update-failed")
    r = p.run("update", plain=False, FAKE_BUILD_FAIL="no space", code=79, error="build-failed")
    check("no space" in r["message"] and p.run("status", plain=False)["data"]["build"]["exists"], k + ": an update whose build stops: says why, and the old game is still there", r)
    put(version, was)
    r = p.run("update", plain=False)
    s = p.run("status", plain=False)["data"]
    check(r["data"].get("updated") and s["version"] == "9.0.0" and s["installed"] and s["build"]["current"] and get(p.path("tools", "new file.txt")) == b"new", k + ": update", (r, s))
    check(not os.path.exists(p.path("engine", "old file.c")), k + ": update: a source file that the new version doesn't have goes")
    check(get(p.path("settings.ini")) == b"PS3RECOMP_FPS_CAP=60\n" and {f: get(os.path.join(d, f)) for d, _, fs in os.walk(p.saves()) for f in fs} == saves
          and not os.path.exists(p.path("saves-backup", "x.txt")), k + ": update: saves and settings are as they were")
    check(p.run("install", plain=False)["data"].get("already_built"), k + ": install after an update has nothing to do")
    put(version, was)
    GitHub.assets = {"other.zip": b"x"}
    p.run("update", code=89, error="update-failed", plain=False)
    put(version, files["port-version.txt"])
    shutil.rmtree(p.path("work", "update"), ignore_errors=True)
    r = p.run("status", "--online", plain=False, PORT_SETUP_API="http://127.0.0.1:9")
    check(r["data"]["update"]["state"] == "unknown", k + ": status --online without a connection", r["data"]["update"])


def compare(a, b):
    """the two scripts' answers to the same words"""
    def plain(x, port):
        if isinstance(x, dict):
            return {k: plain(v, port) for k, v in x.items()}
        if isinstance(x, list):
            return [plain(v, port) for v in x]
        return x.replace(port.dir, "<port>").replace(port.games, "<games>").replace("\\", "/") if isinstance(x, str) else x
    right = {plain(k, b): v for k, v in b.answers.items()}
    for words, x in a.answers.items():
        words = plain(words, a)
        if words not in right:
            continue
        x, y = plain(x, a), plain(right[words], b)
        if words.split(" ")[0] in ("settings", "mods", "help", "the", "dance", "") or "type" in x and x["error"] == "usage":
            check(x == y, "both scripts answer the same: " + words, (str(x)[:500], str(y)[:500]))
        else:
            check((x["exit_code"], x["error"], sorted(x["data"])) == (y["exit_code"], y["error"], sorted(y["data"])), "both scripts' answers have the same shape: " + words, (str(x)[:500], str(y)[:500]))


def main():
    global log
    args = sys.argv[1:]
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    if "--log" in args:
        i = args.index("--log")
        log = open(args[i + 1], "w", encoding="utf-8")
        del args[i:i + 2]
    kinds = [a for a in args if a in ("windows", "linux")] or ["windows" if WIN else "linux"]
    say("inf2 test, %s, Python %s%s" % (sys.platform, sys.version.split()[0], "; inf2.sh in Git Bash, not a real Linux" if WIN and "linux" in kinds else ""))
    check_lists()
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), GitHub)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    top = os.path.realpath(tempfile.mkdtemp(prefix="inf2 cli ", dir=os.environ.get("INF2_TEST_DIR")))
    ports = []
    try:
        for k in kinds:
            say("---- " + k)
            ports.append(Port(k, os.path.join(top, k), "http://127.0.0.1:%d" % srv.server_port))
            test(ports[-1])
        if len(ports) == 2:
            say("---- both")
            compare(*ports)
    finally:
        srv.shutdown()
        if "--keep" in args:
            say("kept: the test's folder")
            print(top)
        else:
            shutil.rmtree(top, ignore_errors=True)
    say("%d checks, %d failed" % (checks, fails))
    sys.exit(min(fails, 100))


if __name__ == "__main__":
    main()
