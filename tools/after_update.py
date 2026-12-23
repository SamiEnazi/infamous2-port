"""After an update: what an older version of the port left in this folder, cleaned or adjusted, so the folder
behaves like a fresh install of this version. The player's own things stay: saves, settings they chose, the game copy,
the HD pack, mods, input.toml. (2026-12-07: until then every install test was a FRESH folder, and nothing made sure
that what an older version left could not change how the new one builds or plays.)

Every way an install is updated ends here:
  - Setup.exe on an existing folder ("the newest port over <folder>"), the in-game updater (F2 > Updates and About,
    which runs Setup.exe --update) and RecompLauncher (tools/recomplauncher.ps1) all run tools/setup_build.ps1, which runs
    this script right after the port's tools (the embeddable Python) are ready;
  - Linux: tools/setup.sh (./setup.sh, "Install inFAMOUS 2") runs it after its checks, also after a new zip was
    unpacked over the old folder.
    python -I tools/after_update.py [--root <port folder>] [--dry-run]
It never makes Setup fail (exit code 0 unless the arguments are wrong); every change is one line on stdout (Setup's
log, play\\setup.log) and in work/logs/after-update.log.

What it does:
 1. Port files an earlier version had and this one has not (.port-files: every file of the trees the build reads
    whole). Setup.exe's update swaps engine/ and base/ whole but copies everything else over the old folder without
    deleting, and a zip unpacked over an old folder deletes nothing either. A stale file there is not harmless: the
    module build compiles every natives/spu/*.c (a native SPU job that a newer version dropped would still replace
    the lifted job), applies every patches/port/*.patch, copies every port_src/ file into work/port, and on Linux the
    engine's CMake globs engine/libs and engine/runtime. Not in a git checkout (git handles its own files), never
    through a link, never a top folder .port-files names no file of (an older .port-files that lists only engine/
    and base/ never empties natives/), never with a list shorter than 100 files.
 2. Build left-overs this version would not make: the old "Optimise for this PC" training (work/pgo-setup/setup-*
    and engine-* profiles, work/port/build-train) once the release ships its own module profile (tools/
    module_profile.py is here: Setup no longer trains, and a profile of an older lift names changed functions).
    Engine files beside the game module that the current engine no longer has (SDL2.dll from before SDL3) are
    removed by tools/rebuild_win.py step_module, which copies the engine there.
 2b. A CMake build folder (Linux: work/port/build, deps/glslang-build-linux) made in another folder: the port's
    folder was moved or copied, and CMake refuses to configure there; its cache goes, CMake sets it up again.
 3. settings.ini lines that we asked players to add as a test or a workaround, for problems a later version fixed,
    and that now only cost speed or bring a fixed bug back (RULES below). Each rule runs once per folder (its level
    is kept in work/after-update.txt): a line the player adds again later is theirs and stays. A changed file is
    backed up first (settings.ini.bak, or settings.ini.<time>.bak when that name is taken) and the line is kept in the
    file as a comment that says why, so the player can see it and put it back. Lines the in-game menu (F2) writes
    are the player's choices and are never touched; the menu writes only the settings the player changed.
 4. (GitHub #58) inFAMOUS 1's trophies in RPCS3: inFAMOUS 2's "Continue your story" bonuses come from them. When an
    RPCS3 folder (--rpcs3, the one Setup found; else RPCS3's default data folders) has a user with
    trophy/NPWR00660_00/TROPUSR.DAT, settings.ini gets PS3_TROPHY_RPCS3_READ=<that home/<user> folder>, which the game
    only reads (engine/libs/network/sceNpTrophy.c). Never when settings.ini already names PS3_TROPHY_RPCS3_READ or
    PS3_TROPHY_RPCS3_DIR (a line of the player's, or one commented out). At every Setup run (a few file checks), and
    once at a start for installs whose settings level is below 2.
 5. work/after-update.txt: the level of the settings rules done here and the port version last seen. tools/play.ps1
    and play.sh run the settings rules (--settings-only) at a start when that level is below this script's: a
    settings.ini that came in after Setup (RecompLauncher copies the player's files into each new install; an older
    version's %APPDATA% or ~/.config one is copied in at the first start).

Checked and left alone (2026-12-07): the shader cache (its SPIR-V files are keyed by the translator's fingerprint
and VK_SC_VERSION, pipelines.bin by the GPU, driver and cache UUID, the prewarm recipes by their own version: a new
engine cannot load a wrong entry), the lifted code (work/port/.lift/*.fp: every lift input is in the fingerprint),
the module's objects (tools/build_module.py keys each on the compiler, its flags and every header it read), the
SDL3 build on Linux (tools-cache/sdl3/.ready: version, toolchain, headers), the HD pack (.hd3 files checked by
magic and size), the game's HDD install, saves, mods.ini, spots.ini and input.toml (formats unchanged; the engine
reads an older input.toml itself).
"""
import argparse
import datetime
import os
import re
import shutil
import sys

LEVEL = 2                         # the newest settings rule's level (bump with each new rule set; 2: the trophy step)
STAMP = os.path.join("work", "after-update.txt")
LOG = os.path.join("work", "logs", "after-update.log")
# the trees the build reads whole (see 1. above); only those .port-files names files of are cleaned
CLEAN_TOPS = ("engine", "base", "natives", "patches", "port_src")

# (level, key, values (None = any value), why). Values compare as text, or as numbers when both parse (0x2C = 44).
RULES = (
    (1, "PS3_PC_RENDER", ("12",),
     "a test line (GitHub #151 #157 #162 #15): the AMD black screen, the Intel lighting and the GTX 10xx character "
     "problems it worked around are fixed (v0.6.4 refreshes 3, 7, 10); it turned off the GPU vertex conversion, "
     "which cost speed"),
    (1, "PS3_PC_RENDER", ("36",), "it turned off the native draw executor (much slower); no problem needs it"),
    (1, "PS3_PC_RENDER", ("44",), "the default anyway"),
    (1, "PS3_PC_GPUSKIN", ("0",),
     "a workaround for missing hair, glasses and beards (GitHub #178), fixed in v0.6.4 refresh 10; it cost speed"),
    (1, "PS3_PC_RAW_INTEL", None,
     "a test for GitHub #162: since v0.6.4 refresh 7 the port picks this for Intel graphics by itself (=1 brought "
     "the missing sun light back)"),
    (1, "PS3_PC_RAW_FORMATS", None, "a test for GitHub #162 (see PS3_PC_RAW_INTEL)"),
    (1, "PS3RECOMP_VK_LOOP_COPY", None,
     "an AMD test switch, off by default since v0.6.4 refresh 2: it cost about 4 ms a frame and did not fix the "
     "spots it was tried for (GitHub #27)"),
    (1, "PS3_PAD_SLOW_LOG", None, "a log-only test line, asked for one session (GitHub #159)"),
    (1, "PS3RECOMP_WIDE_LOG", None, "a log-only test line, asked for one session (GitHub #105)"),
)
# Kept on purpose (2026-12-07): PS3_PAD_RAW_KEYS=1 (#171; the default from refresh 11 on, the same either way),
# PS3_FSCACHE (an opt-in file cache, a gain on hard disks), PS3RECOMP_VK_LIGHT_CULL=0 and PS3RECOMP_VK_SCALAR_LAYOUT=1
# (#157: may still be what that Intel GPU needs), SDL_AUDIODRIVER / SDL_VIDEODRIVER (the player's system), and every
# line the in-game menu or Setup writes.

_out = []


def say(msg):
    line = "  after-update: " + msg
    print(line, flush=True)
    _out.append(line)


def is_link(path):
    """a symlink or (Windows) a junction or any other reparse point"""
    if os.path.islink(path):
        return True
    try:
        st = os.lstat(path)
    except OSError:
        return False
    return bool(getattr(st, "st_file_attributes", 0) & 0x400)   # FILE_ATTRIBUTE_REPARSE_POINT


def stale_port_files(root, dry):
    if os.path.exists(os.path.join(root, ".git")):
        return   # a git clone: git pull keeps its own files right; untracked files are the developer's
    lst = os.path.join(root, ".port-files")
    if not os.path.isfile(lst):
        return
    want = set()
    with open(lst, encoding="utf-8", errors="replace") as f:
        for ln in f:
            ln = ln.strip().replace("\\", "/")
            if ln:
                want.add(ln.lower())
    if len(want) < 100:
        say(".port-files lists only %d files: no stale port file deleted" % len(want))
        return
    tops = [t for t in CLEAN_TOPS if any(w.startswith(t + "/") for w in want)]
    gone, dirs = [], 0
    for top in tops:
        base = os.path.join(root, top)
        if not os.path.isdir(base) or is_link(base):
            continue
        for dp, dn, fn in os.walk(base, topdown=True):
            dn[:] = [d for d in dn if d != "__pycache__" and not is_link(os.path.join(dp, d))]
            for n in fn:
                p = os.path.join(dp, n)
                rel = os.path.relpath(p, root).replace("\\", "/")
                if rel.lower() in want or is_link(p):
                    continue
                gone.append(rel)
                if not dry:
                    try:
                        os.chmod(p, 0o666)
                    except OSError:
                        pass
                    try:
                        os.remove(p)
                    except OSError as e:
                        say("could not delete %s (%s)" % (rel, e))
        if not dry:   # folders that held only stale files (never through a link: os.walk did not enter one)
            for dp, dn, fn in os.walk(base, topdown=False):
                if dp != base and not os.listdir(dp) and not is_link(dp):
                    try:
                        os.rmdir(dp)
                        dirs += 1
                    except OSError:
                        pass
    if gone:
        say("%d file(s) of an earlier version that this version has not, %s (%s): %s%s" % (
            len(gone), "would be deleted" if dry else "deleted", "/".join(tops),
            ", ".join(gone[:12]), ", ..." if len(gone) > 12 else ""))


def pgo_leftovers(root, dry):
    if not os.path.isfile(os.path.join(root, "tools", "module_profile.py")):
        return   # this version still trains on the player's PC (its -Pgo keeps and reuses that profile)
    if os.environ.get("PORT_TRAIN_PGO") == "1":
        return   # a developer's training run wants them
    pdir = os.path.join(root, "work", "pgo-setup")
    old = []
    if os.path.isdir(pdir):
        old = [n for n in sorted(os.listdir(pdir)) if n.endswith(".profdata") and n.startswith(("setup-", "engine-"))]
    train = os.path.join(root, "work", "port", "build-train")
    had_train = os.path.isdir(train) and not is_link(train)
    if not old and not had_train:
        return
    if not dry:
        for n in old:
            try:
                os.remove(os.path.join(pdir, n))
            except OSError as e:
                say("could not delete work/pgo-setup/%s (%s)" % (n, e))
        if had_train:
            shutil.rmtree(train, ignore_errors=True)
    what = ", ".join(["work/pgo-setup/" + n for n in old] + (["work/port/build-train"] if had_train else []))
    say("the old \"Optimise for this PC\" training on this PC (this version is compiled with the release's own "
        "profile): %s %s" % ("would delete" if dry else "deleted", what))


def moved_build_caches(root, dry):
    """A CMake build folder made in another folder (the port's folder moved or copied: the README says it may be)
    refuses to configure ("CMakeCache.txt directory ... is different"), so the update's build failed on Linux
    (2026-12-07, a copy of the refresh 10 install). Its cache and Ninja's files go (as tools/rebuild_win.py
    toolset_check does when the compiler changes): CMake configures it again here and everything compiles once."""
    for top in (os.path.join(root, "work", "port"), os.path.join(root, "deps")):
        if not os.path.isdir(top):
            continue
        for n in sorted(os.listdir(top)):
            b = os.path.join(top, n)
            cache = os.path.join(b, "CMakeCache.txt")
            if is_link(b) or not os.path.isfile(cache):
                continue
            made = None
            with open(cache, encoding="utf-8", errors="replace") as f:
                for ln in f:
                    if ln.startswith("CMAKE_CACHEFILE_DIR:"):
                        made = ln.split("=", 1)[1].strip()
                        break
            if not made or os.path.normcase(os.path.realpath(made)) == os.path.normcase(os.path.realpath(b)):
                continue
            if not dry:
                for x in ("CMakeCache.txt", "build.ninja", ".ninja_log", ".ninja_deps"):
                    try:
                        os.remove(os.path.join(b, x))
                    except OSError:
                        pass
                shutil.rmtree(os.path.join(b, "CMakeFiles"), ignore_errors=True)
            say("%s was set up in %s (the folder was moved or copied): %s, it is set up again here" % (
                os.path.relpath(b, root).replace("\\", "/"), made, "would be reset" if dry else "reset"))


def _num(v):
    try:
        return int(v, 0)
    except ValueError:
        return None


def _matches(values, v):
    if values is None:
        return True
    for w in values:
        if v == w:
            return True
        a, b = _num(v), _num(w)
        if a is not None and a == b:
            return True
    return False


def read_stamp(root):
    st = {}
    p = os.path.join(root, STAMP)
    if os.path.isfile(p):
        with open(p, encoding="utf-8", errors="replace") as f:
            for ln in f:
                if "=" in ln:
                    k, v = ln.split("=", 1)
                    st[k.strip()] = v.strip()
    return st


def migrate_settings(root, done, dry):
    """the RULES of a level above `done`, on settings.ini; returns the number of lines changed"""
    ini = os.path.join(root, "settings.ini")
    rules = [r for r in RULES if r[0] > done]
    if not rules or not os.path.isfile(ini) or is_link(ini):
        return 0
    with open(ini, "rb") as f:
        raw = f.read()
    text = raw.decode("utf-8", errors="replace")
    nl = "\r\n" if "\r\n" in text else "\n"
    lines = text.splitlines(True)
    today = datetime.date.today().isoformat()
    changed = []
    for i, ln in enumerate(lines):
        s = ln.strip()
        if not s or s[0] in "#;[" or "=" not in s:
            continue
        k, v = s.split("=", 1)
        k = k.strip()
        v = v.strip().strip('"').strip()   # (as the engine reads it: vk_overlay.cpp trim)
        for lvl, key, values, why in rules:
            if k == key and _matches(values, v):
                lines[i] = "# %s=%s   <- taken out by the update on %s: %s%s" % (k, v, today, why, nl)
                changed.append("%s=%s (%s)" % (k, v, why))
                break
    if not changed:
        return 0
    for c in changed:
        say("settings.ini: %s %s" % ("would take out" if dry else "took out", c))
    if dry:
        return len(changed)
    bak = os.path.join(root, "settings.ini.bak")
    if os.path.exists(bak):
        bak = os.path.join(root, "settings.ini.%s.bak" % datetime.datetime.now().strftime("%Y%m%d-%H%M%S"))
    shutil.copy2(ini, bak)
    tmp = ini + ".tmp"
    with open(tmp, "wb") as f:
        f.write("".join(lines).encode("utf-8"))
    os.replace(tmp, ini)
    say("settings.ini: the file as it was is in %s" % os.path.basename(bak))
    return len(changed)


IF1_SET = "NPWR00660_00"          # inFAMOUS 1's trophy set (GitHub #58)
TROPHY_KEYS = ("PS3_TROPHY_RPCS3_READ", "PS3_TROPHY_RPCS3_DIR")
VFS_HDD0 = re.compile(r"""^\s*["']?/?dev_hdd0/?["']?\s*:\s*(.*?)\s*$""")


def rpcs3_data_dirs(given):
    """RPCS3's data folders: the given ones (Windows: rpcs3.exe's folder, RPCS3 is portable), then its defaults"""
    cands = [g for g in given if g]
    if os.name == "nt":
        cands += [os.path.join(os.environ[v], "rpcs3") for v in ("APPDATA", "LOCALAPPDATA") if os.environ.get(v)]
    else:
        home = os.path.expanduser("~")
        cands += [os.path.join(os.environ.get("XDG_CONFIG_HOME") or os.path.join(home, ".config"), "rpcs3"),
                  os.path.join(home, ".var", "app", "net.rpcs3.RPCS3", "config", "rpcs3"),
                  os.path.join(home, ".local", "share", "rpcs3")]
    out, seen = [], set()
    for d in cands:
        k = os.path.normcase(os.path.abspath(d))
        if k not in seen and os.path.isdir(d):
            seen.add(k)
            out.append(d)
    return out


def rpcs3_hdd0s(d):
    """its dev_hdd0: where config/vfs.yml puts it ("/dev_hdd0/: D:/PS3/dev_hdd0/"), then beside it (and portable/)"""
    hdds = []
    for base in (d, os.path.join(d, "portable")):
        yml = os.path.join(base, "config", "vfs.yml")
        if os.path.isfile(yml):
            with open(yml, encoding="utf-8", errors="replace") as f:
                for ln in f:
                    m = VFS_HDD0.match(ln)
                    if not m:
                        continue
                    v = m.group(1).strip().strip("\"'").strip()
                    if v:
                        if v.startswith("$(EmulatorDir)"):
                            v = os.path.join(base, v[len("$(EmulatorDir)"):].lstrip("/\\"))
                        elif not os.path.isabs(v):
                            v = os.path.join(base, v)
                        hdds.append(os.path.normpath(v))
                    break
        hdds.append(os.path.join(base, "dev_hdd0"))
    return hdds


def rpcs3_active_user(d):
    p = os.path.join(d, "GuiConfigs", "persistent_settings.dat")
    if os.path.isfile(p):
        users = False
        with open(p, encoding="utf-8", errors="replace") as f:
            for ln in f:
                s = ln.strip()
                if s.startswith("["):
                    users = s.startswith("[Users]")
                elif users and s.startswith("active_user") and "=" in s:
                    v = s.split("=", 1)[1].strip()
                    if len(v) == 8 and v.isdigit():
                        return v
    return "00000001"


def find_if1_trophies(given):
    """the RPCS3 home/<user> folder holding inFAMOUS 1's trophies (its active user first), or None"""
    for d in rpcs3_data_dirs(given):
        act = rpcs3_active_user(d)
        for hdd in rpcs3_hdd0s(d):
            home = os.path.join(hdd, "home")
            if not os.path.isdir(home):
                continue
            users = sorted(u for u in os.listdir(home) if len(u) == 8 and u.isdigit())
            users.sort(key=lambda u: u != act)
            for u in users:
                if os.path.isfile(os.path.join(home, u, "trophy", IF1_SET, "TROPUSR.DAT")):
                    return os.path.normpath(os.path.abspath(os.path.join(home, u)))
    return None


def if1_trophies(root, rpcs3, dry):
    """settings.ini's PS3_TROPHY_RPCS3_READ (see 4. above)"""
    ini = os.path.join(root, "settings.ini")
    if is_link(ini):
        return
    raw = b""
    if os.path.isfile(ini):
        with open(ini, "rb") as f:
            raw = f.read()
    text = raw.decode("utf-8", errors="replace")
    for ln in text.splitlines():
        if ln.strip().lstrip("#;").strip().split("=", 1)[0].strip() in TROPHY_KEYS:
            return   # the player's (or one Setup wrote before, or one the player commented out): kept as it is
    found = find_if1_trophies(rpcs3)
    if not found:
        return
    say("settings.ini: %s %s=%s (RPCS3 has your inFAMOUS 1 trophies there: inFAMOUS 2's \"Continue your story\" "
        "gives their bonuses; the game only reads them)" % ("would add" if dry else "added", TROPHY_KEYS[0], found))
    if dry:
        return
    nl = "\r\n" if "\r\n" in text else "\n"
    add = ("" if not text or text.endswith(("\n", "\r")) else nl) + \
        "# Setup found inFAMOUS 1's trophies in RPCS3 here (read only, for \"Continue your story\"; =0: never look)" + nl + \
        "%s=%s%s" % (TROPHY_KEYS[0], found, nl)
    with open(ini, "ab") as f:
        f.write(add.encode("utf-8"))


def port_version(root):
    p = os.path.join(root, "port-version.txt")
    if not os.path.isfile(p):
        return ""
    with open(p, encoding="utf-8", errors="replace") as f:
        return " | ".join(ln.strip() for ln in f if ln.strip())


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--root", default=os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    ap.add_argument("--dry-run", action="store_true", help="say what would change, change nothing")
    ap.add_argument("--rpcs3", action="append", default=[],
                    help="RPCS3's folder Setup found (rpcs3.exe's on Windows, its data folder on Linux); repeatable")
    ap.add_argument("--settings-only", action="store_true",
                    help="only the settings rules, and only when work/after-update.txt says they did not run yet "
                         "(tools/play.ps1 and play.sh at a start)")
    a = ap.parse_args()
    root = os.path.abspath(a.root)
    if os.path.isfile(os.path.join(root, "PLAN.md")):
        print("  after-update: the development checkout: nothing to do", flush=True)
        return 0
    st = read_stamp(root)
    try:
        done = int(st.get("settings_level", "0"))
    except ValueError:
        done = 0
    steps = (("port files", lambda: stale_port_files(root, a.dry_run)),
             ("build left-overs", lambda: pgo_leftovers(root, a.dry_run)),
             ("moved folder", lambda: moved_build_caches(root, a.dry_run)),
             ("settings", lambda: migrate_settings(root, done, a.dry_run)),
             ("inFAMOUS 1 trophies", lambda: if1_trophies(root, a.rpcs3, a.dry_run)))
    if a.settings_only:
        if done >= LEVEL:
            return 0
        steps = steps[3:]
    ok = True   # the settings rules ran: their level is done
    for what, fn in steps:
        try:
            fn()
        except Exception as e:   # never a reason to stop Setup
            ok = ok and what != "settings"
            say("note: the %s check did not finish (%s: %s)" % (what, type(e).__name__, e))
    if not _out and not a.settings_only:
        print("  after-update: nothing left over from an earlier version", flush=True)
    if a.dry_run:
        return 0
    try:
        os.makedirs(os.path.join(root, "work", "logs"), exist_ok=True)
        when = datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S")
        with open(os.path.join(root, STAMP), "w", encoding="utf-8") as f:
            f.write("# tools/after_update.py: what the last update's clean-up found done (do not edit)\n")
            f.write("settings_level=%d\n" % (LEVEL if ok else done))
            f.write("port=%s\n" % port_version(root))
            f.write("when=%s\n" % when)
        with open(os.path.join(root, LOG), "a", encoding="utf-8") as f:
            f.write("== %s  %s (settings rules: level %d -> %d)\n" % (when, port_version(root), done, LEVEL if ok else done))
            for ln in _out:
                f.write(ln + "\n")
    except OSError as e:
        print("  after-update: note: could not write %s (%s)" % (STAMP, e), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
