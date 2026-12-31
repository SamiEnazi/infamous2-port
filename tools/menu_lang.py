#!/usr/bin/env python3
"""The F2 menu in another language: its texts out of the source, and its translation into the port.

  python tools/menu_lang.py collect <out.jsonl> [--launcher <out2.jsonl>]
      every text the F2 menu can show, one JSON line each: {"key": English, "where": page/row, "kind": ...}
      kind: label | choice | help | status | dialog | format. A "format" has places for numbers and names
      (%d, %.1f, %s ...): the translation has each of them once, in the same order (or numbered: %2$s).
      --launcher: the same for the installer / launcher (tools/installer), text only.
  python tools/menu_lang.py launcher <translations.jsonl>... [--lang ar|zh|pt] [--out assets/lang/<lang>/launcher.txt]
      the launcher's own file: its texts, and the lines the scripts write into its log. What menu.txt says already is left out.
  python tools/menu_lang.py build <translations.jsonl>... [--lang ar|zh|pt] [--out assets/lang/<lang>/menu.txt]
      {"key", "ar"} (or "zh", "pt") lines -> the file the menu reads. Stops on a wrong translation (see check).
  python tools/menu_lang.py check [--lang ar|zh|pt] [menu.txt] [--missing]
      both files of every language (or of one) against the source: unknown keys, lost %-places, lines, words and letters that are
      not used, how much is missing.

The texts are found by where they stand in the code (a row's label, its help line, a button, a notice ...).
Sentences the code puts together from pieces ("Turn " + name + " off") are in JOINED below, written as one
format; collect stops when a piece in the source is in none of them, so a new one cannot be forgotten.
The menu finds a finished sentence by its format (engine/libs/video/vk_overlay_words.h), so nothing in the
source has to change for a translation. Python's standard library only.
"""
import json, os, re, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
V = "engine/libs/video/"

# ---- C++ -> string literals with where they stand ---------------------------------------------------------
def tokens(src):
    i, n, line, out = 0, len(src), 1, []
    while i < n:
        c = src[i]
        if c == "\n":
            line += 1; i += 1; continue
        if c in " \t\r":
            i += 1; continue
        if src.startswith("//", i):
            j = src.find("\n", i); i = n if j < 0 else j; continue
        if src.startswith("/*", i):
            j = src.find("*/", i); j = n if j < 0 else j + 2
            line += src.count("\n", i, j); i = j; continue
        if c == "#" and src[src.rfind("\n", 0, i) + 1:i].strip() == "":
            j = i
            while True:
                k = src.find("\n", j)
                if k < 0:
                    k = n; break
                if src[k - 1] == "\\":
                    j = k + 1; line += 1; continue
                break
            i = k; continue
        if c in "\"'":
            j = i + 1
            while src[j] != c:
                j += 2 if src[j] == "\\" else 1
            out.append(("s" if c == '"' else "c", src[i + 1:j], line)); i = j + 1; continue
        m = re.match(r"[A-Za-z_]\w*|\d[\w.]*", src[i:i + 200])
        if m:
            out.append(("i" if not c.isdigit() else "n", m.group(0), line)); i += len(m.group(0)); continue
        for op in ("::", "->", "<<", ">>", "==", "!=", "<=", ">=", "&&", "||", "+=", "-="):
            if src.startswith(op, i):
                out.append(("p", op, line)); i += 2; break
        else:
            out.append(("p", c, line)); i += 1
    return out

def unescape(s):
    b, i = bytearray(), 0
    while i < len(s):
        if s[i] == "\\":
            c = s[i + 1]
            if c == "x":
                m = re.match(r"[0-9a-fA-F]+", s[i + 2:]); b.append(int(m.group(0), 16) & 255); i += 2 + len(m.group(0)); continue
            if c == "u":
                b += chr(int(s[i + 2:i + 6], 16)).encode("utf-8"); i += 6; continue
            b += {"n": b"\n", "t": b"\t", "r": b"\r", "0": b"\0"}.get(c, c.encode()); i += 2; continue
        b += s[i].encode("utf-8"); i += 1
    return b.decode("utf-8", "replace")

def literals(path):
    """(line, function, [(call, argument number) ... innermost last], previous token, next token, text, row id)"""
    t = tokens(open(os.path.join(ROOT, path), encoding="utf-8").read())
    stack, fn, i, out, row = [], "", 0, [], ""
    while i < len(t):
        k, v, line = t[i]
        if k == "s":
            text, j = unescape(v), i + 1
            while j < len(t) and t[j][0] == "s":
                text += unescape(t[j][1]); j += 1
            calls = [(x[0], x[1]) for x in stack if x[0]]
            if calls and re.fullmatch(r"mrow_(choice|toggle|slider|action|info|head)|lang_opts", calls[-1][0]) and re.fullmatch(r"[#\w]+", text) \
               and calls[-1][1] == (4 if calls[-1][0] == "lang_opts" else 1):
                row = text
            out.append(dict(file=path, line=line, fn=fn, calls=calls, prev=t[i - 1][1] if i else "", nxt=t[j][1] if j < len(t) else "",
                            nxt2=t[j + 1][1] if j + 1 < len(t) else "", prev2=t[i - 2][1] if i > 1 else "", text=text, row=row, name=next((t[a][1] for a in range(i - 1, max(i - 6, -1), -1) if t[a][0] == "i"), ""), inner=stack[-1][1] if stack else 0))
            i = j; continue
        if k == "p" and v in "([{":
            name = ""
            if v == "(" and i and t[i - 1][0] == "i":
                name = t[i - 1][1]
            elif v == "{":
                a = i - 1; seg = []
                while a >= 0 and t[a][1] not in (";", "}", "{") and i - a < 60:
                    seg.append(t[a][1]); a -= 1
                seg.reverse()
                if seg and seg[-1] == "=":                                   # a table: its name
                    names = [x for x in re.sub(r"\[[^\]]*\]", " ", " ".join(seg[:-1])).split() if re.match(r"[A-Za-z_]\w*$", x)]
                    name = ("cheat:" if "ps3_cheat" in names[:-1] else "table:") + (names[-1] if names else "")
                elif "(" in seg and "=" not in seg[:seg.index("(")] and not [x for x in stack if x[2] == "(" ]:
                    f = seg[seg.index("(") - 1]
                    if re.match(r"[A-Za-z_]\w*$", f) and f not in ("if", "for", "while", "switch", "catch", "lock_guard", "C"):
                        fn = f; row = ""
            stack.append([name, 0, v])
        elif k == "p" and v in ")]}":
            if stack:
                stack.pop()
        elif v == "," and stack:
            stack[-1][1] += 1
        i += 1
    return out

# ---- which literals are texts ------------------------------------------------------------------------------
# call -> {argument: kind}; None = any argument. The innermost call that is named here decides.
CALLS = {
    "mrow_choice": {2: "label"}, "mrow_toggle": {2: "label"}, "mrow_slider": {2: "label", 7: "choice"},
    "mrow_action": {2: "label", 3: "choice"}, "mrow_info": {2: "label", 3: "status"}, "mrow_head": {2: "label"},
    "lang_opts": {5: "label", 6: "help"},
    "vs": {None: "choice"}, "d": {0: "help"}, "st": {0: "status"}, "nt": {0: "status"},
    "sfmt": {0: "status"}, "snprintf": {2: "status"}, "spot_status": {1: "status"},
    "Text": {0: "dialog"}, "TextColored": {1: "dialog"}, "TextDisabled": {0: "dialog"}, "TextUnformatted": {0: "dialog"},
    "Button": {0: "dialog"}, "BeginPopupModal": {0: "dialog"}, "Checkbox": {0: "dialog"}, "hint": {0: "dialog"},
    "vk_ov_choice": {0: "dialog"}, "vk_ov_begin": {0: "dialog"}, "hint_button": {2: "dialog", 3: "dialog"}, "SetTooltip": {0: "help"},
    "vk_overlay_notice": {0: "status"}, "notice_for": {0: "status"}, "vk_overlay_notice_for": {0: "status"},
    "txt": {5: "label"}, "txt_fit": {5: "label"}, "txt_spaced": {5: "label"}, "label": {0: "label"}, "keycap": {0: "label"},
    "bench_say": {0: "status"}, "pc_bench_stop": {0: "status"}, "remap_commit": {1: "status"}, "line": {0: "label"}, "head": {0: "label"},
    "push_back": {0: "choice"}, "change": {3: "label"}, "ps3_cheats_set_note": {0: "help"},
}
# calls whose strings are never shown
HIDDEN = set("""fprintf getenv strcmp strncmp strcasecmp SDL_strcasecmp SDL_strncasecmp _wcsnicmp apply_setting extra_set set_value fx_set
 ps3_setting_apply ps3_setting_applier ps3_setting_setenv ps3_setting_register env_on fopen ImFileOpen font_file_ok add_menu_font strftime ex put pct
 OpenPopup BeginChild BeginPopup InvisibleButton nav_scripted spu_patch_find log_change row_step strstr memcmp memcpy strrchr strchr
 lang_label lang_has lang_id_label ps3_host_quit ps3_host_restart vk_overlay_restart_game ps3_host_update_now fputs SDL_LoadFile SDL_SaveFile
 SDL_GlobDirectory SDL_GetPathInfo execlp ShellExecuteA GetProcAddress GetModuleHandleW _putenv_s PlotLines VK_LOG pick keyval field
 mrow lane trophy_badge vk_overlay_notice_update parse strtok pc_bench_info pc_bench_fail printf fputc sscanf put_str j_str""".split())
FORMAT = re.compile(r"%(?:%|(?:\d+\$)?[-+#0]*\d*(?:\.\d+)?(?:hh|h|ll|l|z|j)?[diouxXeEfgGcs])")

# (file, functions whose other literals are texts too: words picked by ?:, assigned to the card, returned)
PAGES = {
    V + "vk_overlay.cpp": """env_mark restart_mark live_mark restart_confirm mods_conflict_open conflict_dialog quit_confirm lang_id_label
        arabic_fault_text""",
    V + "vk_overlay_aa.inc": "", V + "vk_overlay_shadow.inc": "", V + "vk_overlay_light.inc": "",
    V + "vk_overlay_lowend.inc": "lowend_attach", V + "vk_overlay_remap.inc": "remap_event remap_capture_popup remap_swap_popup remap_reset_popup",
    V + "vk_overlay_menu.inc": """page_display page_graphics page_audio page_controls page_hud page_lighting page_effects page_mods page_zip page_update
        page_cheats page_about page_trophies up_fps_note row_preset row_hdtex lang_opts add draw_chip draw_card draw_split draw_row remap_page notes_page draw_menu""",
    V + "vk_overlay_trophies.inc": "trophy_grade_name draw_trophy_popup", V + "vk_overlay_update.inc": "upd_watch update_confirm",
    V + "vk_overlay_bench.inc": "bench_rows bench_table draw_bench bench_port bench_files bench_start", V + "vk_overlay_about.inc": "", V + "vk_overlay_guns.inc": "fp_poll",
    V + "vk_overlay_cheats.cpp": "", V + "vk_overlay_saves.cpp": "row_name draw_row draw_confirm draw_list draw_msg draw_osk", 
    V + "vk_overlay_savelist.inc": "kind_word draw_row draw_details karma_word draw_confirm draw_more type_open draw_list fmt_played", V + "vk_overlay_quick.inc": "quick_say quick_poll quick_key", "engine/libs/game/inf2_savestate.c": "",
    V + "rsx_hdtex.c": "", "engine/libs/game/pc_bench.c": "pc_bench_refusal interrupted pc_bench_tick pc_bench_clock station_wrong pc_bench_tour_parse", "cheats/cheats.cpp": "sc_place spots_texts_locked thr_tier_text refresh l_texts pw_texts ionic_text",
    "engine/libs/input/pad_remap.h": "prm_capture_key prm_mouse_name prm_pad_name", V + "vk_upscale_live.inc": "",
}
ONLY = {  # files of which only these functions show anything
    V + "rsx_hdtex.c": {"rsx_hdtex_verdict"}, V + "vk_upscale_live.inc": {"*notice"},
}
TABLES = {  # tables of texts: the kind, and the columns (None = all of a flat table)
    "kAaChoiceName": ("choice", None), "kShadowQualityName": ("choice", None), "kShadowDistName": ("choice", None), "kCapShort": ("choice", None), "kQualityName": ("choice", None),
    "kQualitySays": ("status", None), "kTone": ("label", (2, 3)), "kCol": ("label", None), "kGroups": ("label", (0,)), "kLang": ("choice", (3,)),
    "prm_rows": ("label", (1, 2)), "prm_key_names": ("choice", (0,)), "names@prm_pad_name": ("choice", None),
    "kName@auto_apply_at_start": ("choice", None),
    "kKarmaSide": ("choice", None), "kJump": ("choice", None), "kSpeed": ("choice", None), "kGlide": ("choice", None), "kRankChoices": ("choice", None),
    "kRankName": ("choice", None), "kFlyChoices": ("choice", None), "kFastChoices": ("choice", None), "kArcColChoices": ("choice", None),
    "kArcOutChoices": ("choice", None), "kWork": ("label", (1,)), "kLimit": ("choice", None), "s_tour": ("label", (0, 1)), "k@bench_describe": ("label", None),
    "kSeeds": ("choice", (0,)), "kBy": ("choice", None), "k_stat": ("label", (1,)), "kGood": ("choice", None), "kEvil": ("choice", None),
}
WHERE = {"page_display": "Display", "page_graphics": "Quality", "row_preset": "Quality", "row_hdtex": "Quality", "up_fps_note": "Quality/upmode",
         "page_audio": "Audio and language", "lang_opts": "Audio and language", "page_controls": "Controls", "page_hud": "Interface/Performance HUD",
         "page_lighting": "Lighting and effects", "page_effects": "Lighting and effects", "page_mods": "Mods", "page_zip": "Mods > Install from a zip",
         "page_update": "Updates and About", "page_about": "Updates and About", "page_trophies": "Trophies", "add": "Trophies", "page_cheats": "Cheats",
         "remap_page": "Controls > Buttons and keys", "notes_page": "Updates and About > What's new", "draw_chip": "the card: when a change applies",
         "draw_card": "the card", "draw_split": "the compare line", "draw_menu": "the frame of the menu", "bench_rows": "Benchmark", "bench_table": "Benchmark",
         "draw_bench": "Benchmark, while it runs", "restart_confirm": "question: restart", "conflict_dialog": "question: combine mods",
         "quit_confirm": "question: quit", "update_confirm": "question: update", "draw_trophy_popup": "a trophy was unlocked"}
FILES = {V + "vk_overlay_saves.cpp": "the save list", V + "vk_overlay_savelist.inc": "the save list", V + "vk_overlay_quick.inc": "Interface > Saves", "engine/libs/game/inf2_savestate.c": "the save list", V + "vk_overlay_remap.inc": "Controls > Buttons and keys", "engine/libs/input/pad_remap.h": "Controls > Buttons and keys",
         "cheats/cheats.cpp": "Cheats", V + "vk_overlay_cheats.cpp": "Cheats", "engine/libs/game/pc_bench.c": "Benchmark", V + "vk_overlay_bench.inc": "Benchmark",
         V + "rsx_hdtex.c": "Quality/hdtex", V + "vk_overlay_light.inc": "Lighting and effects", V + "vk_overlay_aa.inc": "Quality/aa",
         V + "vk_overlay_shadow.inc": "Lighting and effects/shadowres", V + "vk_overlay_trophies.inc": "Trophies"}

# Sentences the code puts together ("Turn " + name + " off"): each whole, as one format. %s = a name or another text.
# The pieces are checked against the source, so a sentence that was changed there is noticed.
JOINED = """
Quality | status
  This PC: %s.
  %s, %.1f GB (shared)
  %s, %.1f GB (shared) · %.1f of %.1f GB in use
  %s, %.1f GB · %.1f of %.1f GB in use
  %s (custom)
Quality/amdigpu | status
  For AMD integrated and Intel graphics: this PC has %s.
  For AMD integrated and Intel graphics: this PC has another card.
  Small chip: 720p, the lightest effects.
  Medium chip: 720p enlarged with FSR 1, SMAA, the PS3's shadows and AO.
  Fast chip: 720p enlarged with FSR 1, SMAA, High soft shadows, Full AO.
  Strong chip: full 1080p, SMAA, High soft shadows, Full AO.
Quality/uptech | status
  Instant.
  Now: %s at 100% (native anti-aliasing).
  Now: FSR 1, which has nothing to do at 100% (the same picture as Off): pick %s or DLSS to smooth edges.
  Auto picked %s at 100% (native anti-aliasing) (no DLSS on this graphics card).
  Auto picked %s (no DLSS on this graphics card).
  DLSS is not in this build.
  DLSS needs an NVIDIA RTX graphics card and a recent driver.
Quality/preset | status
  Quality: %s (some changes apply at the next start)
  Low-end PC settings on
  Low-end PC settings on (the internal resolution changes at the next start)
  Standard settings on
  Standard settings on (the internal resolution changes at the next start)
  Integrated graphics: lighter settings, 720p picture (F2 > Quality to change)
  Integrated graphics: lighter settings (F2 > Quality to change)
  %.1f GB graphics card: lighter settings, 720p picture (F2 > Quality to change)
  %.1f GB graphics card: lighter settings (F2 > Quality to change)
Quality/hdtex | status
  Not recommended: shared graphics, %.1f GB of video memory (HD textures take about 4x more).
Controls | status
  Controllers: %s
  %s (taken from %s)
  %s: %s (taken from %s, which gets %s)
  %s and %s
  %s (%s)
Interface/Performance HUD | status
  Now: Measuring...
  Now: %.0f fps · %.1f ms · max %.1f ms
  Now: %.0f fps · %.1f ms · 1% low %.0f · max %.1f ms
Audio and language | choice
  Auto (%s)
  As game (%s)
Mods | status
  v%s by %s
  v%s
  By %s
  %s: %s
  %d file(s), %d texture patch(es), %d xpps patch(es)
  %d file(s), %d texture patch(es), %d xpps patch(es), in use now
  Off
  Not used: %s
  Not used: mods are off
  Not used: live mods work only on Windows for now
  Not used: its mod.json does not name the game ("game": "inf2")
  Made for %s, not inFAMOUS 2
  Off: putting the game's own back
  Off. A live mod: it changes the game at once, no restart
  Off. A script mod: on and off at once, no restart
  Off from the next start (in use now: changes %s)
  On: getting ready (a few seconds after the game starts)
  On: waiting for the game to load what it changes
  On (karma level: %s): waiting for the game to load what it changes
  On (karma level not known yet): waiting for the game to load what it changes
  On now: %d place(s) in memory changed
  On now (karma level: %s): %d place(s) in memory changed
  On now: %d script
  On now: %d scripts
  In use: changes %s
  In use: changes %s. The changes apply from the next start
  In use now; not used from the next start: mods are off
  In use now; left out from the next start: %s
  Used from the next start: changes %s
  Left out from the next start: %s
Mods > Install from a zip | status
  %s, %s, %.1f MB
  %s, %s, %.1f MB (the mod there stays until the new one is in)
  Something went wrong (%s)
  %s was not installed: %s
  mods/%s is there already: use Replace to put this one in its place
  Installed %s (mods/%s, %d file(s)).
  Replaced %s (mods/%s, %d file(s)).
  Left out %d file(s) that are not mod files: %s.
  The mods folder does not list it (see the session log).
  The file window is not available here.
question: combine mods | dialog
  %s is combined with %s (they change different places in the same files).
  Where both change the same bytes, use %s's
  Turn %s off
  Combined: %s and %s are used together.
  Restart the game to use it.
  In use now.
  %s is left out until it is combined (F2 > Mods > Combine).
Updates and About | status
  This copy %s.
  This copy %s, asked %s.
  This copy %s, new %s.
  This copy %s, new %s, asked %s.
  This copy %s, new %s since %s.
  This copy %s, new %s since %s, asked %s.
  No release on GitHub yet.
  GitHub has not been asked yet.
  Could not compare this copy with %s yet.
  The release %s is not among GitHub's tags yet.
  GitHub could not be reached (%s)
  GitHub is limiting questions from this network right now
  GitHub answered %s
  Automatic checks are off (Check now asks GitHub).
Trophies | status
  %s  ·  Unlocked
  %s  ·  Unlocked %s
  %s  ·  Locked
Cheats | status
  Last: %s
  Now: %s (karma %.0f).
  Now: %s (karma %.0f); changes to %s (karma %.0f) when you close the menu.
  Kept in %s.
  x %.0f  y %.0f  z %.0f, facing as saved, camera as saved.
  x %.0f  y %.0f  z %.0f, facing as Cole is, camera as it is.
  x %.0f  y %.0f  z %.0f, facing as saved, camera as it is.
  x %.0f  y %.0f  z %.0f, facing as Cole is, camera as saved.
  Saved %s: x %.0f y %.0f z %.0f
  Saved %s: x %.0f y %.0f z %.0f (without the camera: the free camera was not running -- aiming or paused?)
  Saved %s: x %.0f y %.0f z %.0f -- the file could not be written, kept for this session
Benchmark | status
  %s: %s -> %s
  %s: %s -> (not set)
  Limited by: %s -> %s
  The tour itself changed: do not compare the two.
  One of the two could not hold the game's clock: the frames differ.
a notice at the start | status
  Preparing shaders
  First start: preparing shaders
  New graphics driver: preparing shaders
  New settings: preparing shaders
  New version: preparing shaders
  %s, %u of %u
  Preparing shaders: %u of %u
  Preparing shaders: translating %u of %u
  Preparing shaders: done
  Preparing shaders: done (%u in %.0f s)
  Your AMD driver is older than 26.6.1, which has a known shader bug on Radeon RX 7000/9000 cards.
  Update your driver if you see black spots on faces.
the save list | status
  %d saved game
  %d saved games
  %s    %d saved game
  %s    %d saved games
"""
# files whose texts are only in JOINED: their literals count as "in the source"
ALSO = [V + "vk_title_work.inc", V + "vk_pipe_async.inc", V + "rsx_vulkan_backend.c", "engine/runtime/ppu/ppu_fs_mods.h", "tools/update_check.ps1"]
# never shown, or Portuguese words for the game's own trophy popup
SKIP = set("""on|off|english|normal|unknown|open|low|same|auto|v|it|s|C|GPU|(present)|Platina|Ouro|Prata|Secreto|TROFÉU DESBLOQUEADO|wide|version
a build from source|id%u|pressed (%s)|The menu was opened.|cheat:|bench-|AMD|The pictures are taken.|Menu: some settings have no row (see the log)
tid %lu|This copy %s|, new %s%s%s|, asked %s|%s, %.1f GB%s|%.0f GB|%s, %d cores, %d threads|%.2f M|%.1f k|%s.tmp|#%d|Trophy #%d|, which gets
env|live|on restart|restart needed|AMD FSR 3.1|FSR 2.2|, in use now|(shared)|facing as saved, camera as saved|by|By|shared graphics,|since|· 1%% low %.0f
%s, %d cores|%s settings on%s|· %.1f of %.1f GB in use|%.0f fps · %.1f ms|· max %.1f ms|Quality: %s%s|· Unlocked|· Locked|A restart is needed
at 100% (native anti-aliasing)|at 100% (native anti-aliasing).|%d file(s), %d texture patch(es), %d xpps patch(es)%s|%s, %s, %.1f MB%s
%s%s%d saved game%s|%d saved game%s|%s: %s (taken from %s%s%s)|%s: %s (taken from 0x%X)|%.1f GB graphics card: %s (F2 > Quality to change)|(the mod there stays until the new one is in)|%.0f KB|%.1f MB|%.1f GB
Not recommended: %s%.1f GB of video memory (HD textures take about 4x more).|Saved %s: x %.0f y %.0f z %.0f%s%s|(without the camera: the free camera was not running -- aiming or paused?)
-- the file could not be written, kept for this session|changes to %s (karma %.0f) when you close the menu|(some changes apply at the next start)
(the internal resolution changes at the next start)|Integrated graphics: %s (F2 > Quality to change)|lighter settings, 720p picture|Last:|Now: %s (karma %.0f)%s%s.|Standard|Low-end PC|x %.0f  y %.0f  z %.0f, %s, %s.""".replace("\n", "|").split("|"))
PLAIN = {"GPU cost", "SAVE", "Reset", "Resume", "Quit game"}
SKIP_RE = re.compile(r"^·|^(facing|camera) as|Fonts|^(zip|opt|grp|tro|sup|con):|^\[|^ *%s=| %s=|^ +(view|C|%06X|%s %06X)|^%s/|%s\\\\|fpslab|PS3_FPSLAB|^\W*(%\w\W*)*$|0x%X\)")

def wordy(s):
    return re.search(r"[A-Za-z]{2}|[A-Za-z]$", FORMAT.sub(" ", s)) is not None

def classify(x):
    """'' = not a text, '?' = a text of no known kind, else the kind"""
    s, calls, fn = x["text"], x["calls"], x["fn"]
    if not wordy(s) or fn in ("stats_lines", "fov_probe_flush", "mouse_tally", "arc_probe" if s.startswith(("%s/", "id")) else "-") or re.fullmatch(r"[A-Z]", s) or s.startswith("##") or s.startswith("#") or re.fullmatch(r"[A-Z0-9_]*_[A-Z0-9_]*=?", s) or re.fullmatch(r"\S*\.(ini|txt|json|png|tsv|ttf|dll)", s):
        return ""
    for name, arg in reversed(calls):
        if name.startswith("cheat:"):
            return {1: "label", 2: "help", 3: "label", 9: "format", 12: "choice"}.get(arg, "")
        if name.startswith("table:"):
            t = TABLES.get(name[6:] + "@" + fn) or TABLES.get(name[6:])
            return "" if not t else t[0] if t[1] is None or (t[1] and calls and x["inner"] in t[1]) else ""
        if name in HIDDEN:
            return ""
        if name in CALLS:
            m = CALLS[name]
            if None in m:
                return m[None]
            if arg in m:
                return m[arg]
            if name in ("snprintf", "sfmt", "Text", "TextColored", "vk_overlay_notice_for", "txt", "txt_fit", "spot_status", "mrow_choice", "mrow_action"):
                return "?" if name in ("snprintf", "sfmt", "Text", "TextColored", "spot_status") else ""
            return ""
    if x["prev"] == "=" and x["prev2"] == "]" and not calls and re.search("Hint", x["name"]):     # static const char kXyzHint[] = "..."
        return "help"
    if fn in PAGES.get(x["file"], "").split():
        return "?"
    return ""


def joined():
    out, where, kind = [], "", ""
    for l in JOINED.strip().split("\n"):
        if not l.startswith("  "):
            where, kind = l.split(" | ")
        else:
            out.append((where, kind, l[2:]))
    return out

def as_keys(text):
    """the keys the menu looks a text up by: the whole when a sentence runs over its line ends, else each line,
    without the spaces around it; a format's last %s that begins a new sentence is that sentence's own key"""
    text = text.split("###")[0]
    lines = text.split("\n")
    if len(lines) > 1 and any(l and l.rstrip()[-1:] not in ".:!?)\"" and not l.rstrip().endswith("%s") for l in lines[:-1]):
        lines = [text]
    out = []
    for l in lines:
        l = l.strip()
        if len(specs(l)) and l.endswith("%s") and l[:-2].rstrip()[-1:] in tuple(".!"):
            l = l[:-2].rstrip()
        if l:
            out.append(l)
    return out

def specs(s):
    return [m for m in FORMAT.findall(s) if m != "%%"]                       # (keys have a plain % where printf wants %%)

def collect():
    """[{"key", "where", "kind"}]: every text once"""
    out, have, frags, loose = [], {}, set(), []
    def add(key, where, kind):
        if key in SKIP or key.strip() in SKIP or SKIP_RE.search(key) or not wordy(key):
            return
        key = key.replace("%%", "%")
        if key in have:
            e = have[key]
            if where not in e["where"].split("; ") and len(e["where"].split("; ")) < 3:
                e["where"] += "; " + where
            return
        have[key] = {"key": key, "where": where, "kind": "format" if specs(key) else kind}
        out.append(have[key])
    order = list(PAGES)
    whole = " ".join(k for _, _, k in joined())
    for path in order:
        for x in literals(path):
            frags.add(x["text"])
            if path in ONLY and x["fn"] not in ONLY[path] and "*notice" not in ONLY[path]:
                continue
            kind = classify(x)
            if not kind:
                continue
            page = WHERE.get(x["fn"], FILES.get(path, "notices and status"))
            if x["calls"] and x["calls"][0][0] == "table:kGroups":
                page = "the list of groups"
            row = "" if x["row"].startswith("#") else x["row"]
            where = page if "/" in page or not row else page + "/" + row
            if x["file"].endswith("cheats.cpp") and x["calls"] and x["calls"][0][0].startswith("cheat:"):
                where = "Cheats/" + x["calls"][0][0][6:].replace("s_", "", 1)
            for key in as_keys(x["text"]):
                if x["prev"] in ("+", "+=") or x["nxt"] == "+" or (x["nxt"] == ")" and x["nxt2"] == "+") or (x["prev"] == "(" and x["prev2"] == "+"):
                    if key not in whole.replace("%%", "%") and key not in SKIP and not re.search(r"[.!]$", key):
                        if key in PLAIN:                                 # (its width is added to something)
                            add(key, where, "label"); continue
                        loose.append("%s:%d: %r" % (path, x["line"], x["text"]))
                    if not re.match(r"[A-Z].*[.!]$", key) or key in whole:
                        continue
                add(key, where, "status" if kind == "?" else kind)
    for where, kind, key in joined():
        add(key, where, kind)
    # words of the kHeadings "#Advanced" of kGroups
    for x in literals(V + "vk_overlay.cpp"):
        if x["calls"] and x["calls"][0][0] == "table:kGroups":
            for w in re.findall(r"#([A-Z][^,]*)", x["text"]):
                add(w, "a heading in a page", "label")
    for f in sorted(x for x in os.listdir(os.path.join(ROOT, "assets", "guns")) if x.endswith(".txt")):
        for l in open(os.path.join(ROOT, "assets", "guns", f), encoding="utf-8"):
            m = re.match(r"#: (name|line|locked)\s*= (.*\S)", l)
            if m:
                add(m.group(2), "Weapons", "label" if m.group(1) == "name" else "help")
    for t in re.findall(r'snprintf\(w\.locked, sizeof w\.locked, "([^"%]+)"\)', open(os.path.join(ROOT, "engine", "libs", "game", "pc_guns_own.c"), encoding="utf-8").read()):
        add(t, "Weapons", "help")
    # every piece of a joined sentence is still in the source
    for path in ALSO:
        if path.endswith(".ps1"):
            frags.add(open(os.path.join(ROOT, path), encoding="utf-8").read())
        else:
            frags.update(x["text"] for x in literals(path))
    for a in ("saved", "Cole is"):
        frags.update("facing as %s, camera as %s" % (a, b) for b in ("saved", "it is"))
    for w in ("Low-end PC", "Standard"):
        frags.add(w + " settings on")
    text = "\n".join(frags).replace("%%", "%") + "saved games"
    text = re.sub(r"\$\w+|\$\([^)]*\)", "%s", text)
    lost = []
    for _, _, key in joined():
        for part in FORMAT.split(key):
            for p in re.split(r"(?<=[.:;)]) | \(| · |, (?=new|asked|which|in use)| (?=since|by|off|at 100)", part):
                p = p.strip(" .,():'")
                if len(p) > 3 and p not in text:
                    lost.append("%r of %r" % (p, key))
    return out, loose, lost

LAUNCHER = {  # tools/installer: sentences it puts together
"main.cpp": """
the pages | status
  This is %s, not inFAMOUS 2.
  Step %d of %d  (%d%)
  %s  (%d%)
  It takes %s. You can use your PC meanwhile. If you close this, it goes on from there the next time.
  At the same time: copy your game in (%s)
  Prepare the shaders for your graphics card (%s)
  It was at step %d of %d:
  The digital (PSN) version is unlocked with your own license for it. Choose your .rap file, the one your PS3 or RPCS3 uses for this game.
""", "plan.cpp": """
what will happen | status
  on this PC (%d core)
  on this PC (%d cores)
  2 to %d minutes%s: only what changed is made again.
  About %d to %d minutes%s, once; a few more from a hard disk or with a slow internet connection.
  About %d GB while it works, and %d GB are free here.
  About %d GB while it works.
  Free some space first, or move this folder to another drive.
  %d MB from Sony (the game's update, the PS3's system files)
  One small script from GitHub
  %s, one small script from GitHub
  The port's tools from GitHub (%d MB)
  %s, the port's tools from GitHub (%d MB)
  %s.
""", "steps.cpp": """
why it stopped | status
  Windows PowerShell could not be started (error %d).
""", "settings.cpp": """
the settings page | help
  Now:
  High sets:
  Only while the game runs: press F2 there.
  In game (F2)
"""}

def collect_launcher():
    out, have = [], set()
    def add(key, where, kind):
        key = key.strip()
        if key and key not in have:
            have.add(key); out.append({"key": key, "where": where, "kind": kind})
    kinds = {"Heading": "label", "Tag": "label", "Button": "choice", "Link": "choice", "CheckBox": "label", "Text": "help", "TextOutlined": "label",
             "Trouble": "dialog", "Ask": "dialog", "GoHome": "status", "row": "label", "MessageBoxW": "dialog"}
    drop = re.compile(r"^(\W*\w+\W*|.*\.(exe|dll|ps1|txt|ini|ttf|json|png|PNG|sprx|py)|/.*|file:.*|https?:.*|--.*|PS3\w+|io\.github.*|D:\\Games.*|iso;pkg|dkey;ird;rap)$")
    one = set("CLOSE PLAY! UPDATE! INSTALL! Update Stop Back Time Space Downloads Updating OPTIONS".split())
    for name in ("main.cpp", "plan.cpp", "steps.cpp", "settings.cpp"):
        pieces = LAUNCHER.get(name, "")
        for x in literals("tools/installer/" + name) if name != "settings.cpp" else []:
            t = x["text"].strip()
            if x["fn"] in ("PicturePage", "PictureInput", "Main") and "Trouble" not in [c[0] for c in x["calls"]]:
                continue
            if t.startswith(("-", '"', "inFAMOUS 2,", "disc-key")) or t in pieces and t not in one or not wordy(t) or (drop.match(t) and t not in one) or any(c[0] in HIDDEN | {"IsFile", "IsDir", "Exists", "SfoText", "FONT", "Log", "L"} for c in x["calls"]):
                continue
            if name == "steps.cpp" and not re.search(r"[A-Za-z]{2,} [A-Za-z]", t):
                continue
            add(x["text"], x["fn"] or "tables", next((kinds[c[0]] for c in reversed(x["calls"]) if c[0] in kinds), "status"))
        where = kind = ""
        for l in pieces.strip().split("\n"):
            if l.startswith("  "):
                add(l, where, "format" if specs(l) else kind)
            elif l:
                where, kind = l.split(" | ")
    d = json.load(open(os.path.join(ROOT, "tools", "setup_exe", "settings_table.json"), encoding="utf-8"))
    def walk(v, where):
        if isinstance(v, dict):
            here = where
            if "name" in v and "sections" in v:
                here = "settings > " + v["name"]; add(v["name"], "settings", "label")
            for k, w in v.items():
                if isinstance(w, str) and k in ("heading", "label", "hint", "name") and re.search("[A-Za-z]", w):
                    add(w, here, {"hint": "help", "heading": "label"}.get(k, "label" if "hint" in v else "choice"))
                else:
                    walk(w, here + "/" + k if where == "settings > rows" else here)
        elif isinstance(v, list):
            for w in v:
                walk(w, where)
    walk(d, "settings")
    return out

def write_jsonl(path, rows):
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        for r in rows:
            f.write(json.dumps(r, ensure_ascii=False) + "\n")
    print("%s: %d texts" % (path, len(rows)))

# ---- the translation ----------------------------------------------------------------------------------------
# Words the Arabic never uses, whatever the English says (a rule of the project): "god mode" is "full immunity".
NEVER = [r'\b[وفبلك]*(الله|لله|اللهم)\b', r'\b[وفبلك]*(ال)?رب(ي|نا|ك|كم|ه|هم|اه)?\b', r'\b[وفبلك]*(ال)?[إا]له(ي|نا|ة|ا|ية)?\b',
         r'\b[وفبلك]*(ال)?آلهة\b', r'\b[وفبلك]*(الجبار|القهار|الخالق|القدير|الرحمن)\b',
         r'\b[وفيتنأا]*(خلق|سجد|عبد)(ت|نا|وا|ون|وه|وها|وني|ونه|وك|ه|ها|هم|ني|ك|تك|ته|تها|تني)?\b', r'\b(معبود|عبادة)\b']
SIGNS = re.compile("[\u064B-\u065F\u0670]")
PLACE = re.compile(r"%(?:(\d+)\$)?([-+#0]*\d*(?:\.\d+)?(?:hh|h|ll|l|z|j)?[diouxXeEfgGcs])")

def faults(en, ar, lang="ar"):
    """what is wrong with one translation"""
    out = []
    if not ar.strip():
        return ["it is empty"]
    want, got, plain = [m[1] for m in PLACE.findall(en)], [None] * 64, 0
    for num, spec in PLACE.findall(ar):
        i = int(num) - 1 if num else plain
        plain += not num
        if i >= len(want):
            out.append("a place too many: %" + spec)
        elif got[i]:
            out.append("place %d is there twice" % (i + 1))
        else:
            got[i] = spec
    for i, w in enumerate(want):
        if not got[i]:
            out.append("%%%s (place %d) is missing" % (w, i + 1))
        elif got[i][-1] != w[-1]:
            out.append("place %d is %%%s, not %%%s" % (i + 1, got[i], w))
    if en.count("\n") != ar.count("\n"):
        out.append("the lines are not the same number")
    if lang == "zh":
        return out + faults_zh(en, ar)
    if lang == "pt":
        return out + faults_pt(en, ar)
    bare = SIGNS.sub("", ar)
    for r in NEVER:
        m = re.search(r, bare)
        if m:
            out.append("a word that is never used: " + m.group(0))
    if re.search("[\uFB50-\uFDFF\uFE70-\uFEFC]", ar):
        out.append("joined letter forms: write plain letters, the menu joins them")
    if re.search("[\u200E\u200F\u202A-\u202E\u2066-\u2069]", ar):
        out.append("a direction mark: the menu orders the line")
    if re.search("[\u0660-\u0669]", ar):
        out.append("Arabic-Indic digits: the menu shows 0-9")
    return out

# Chinese: only letters every font with simplified Chinese has (GB 2312: no traditional ones, no boxes), and its own signs beside them.
HAN = "[\u4E00-\u9FFF]"
KEEP = re.compile(r"\b(DLSS|DLAA|FSR|XeSS|MSAA|SMAA|FXAA|TAA|HDR|Vulkan|NVIDIA|AMD|Intel|GitHub|Discord|OBS|PowerShell|Windows|Linux|Steam|Reflex|PS3|RPCS3|"
                  r"F\d+|L1|L2|L3|R1|R2|R3|Esc|Enter(?! text)|Tab|Shift|Ctrl|Alt|\.rap|\.iso|\.pkg|\.ird|\.dkey|settings\.ini|[\w-]+\.(?:log|zip|cmd|exe|dll|ps1|txt|toml))(?!\w)")
def faults_zh(en, zh):
    out = []
    for c in sorted(set(zh)):
        try:
            c.encode("gb2312")
        except UnicodeEncodeError:
            if c not in en and c not in "\n\u00b7\u2014":
                out.append("a letter that not every Chinese font has (traditional?): %s U+%04X" % (c, ord(c)))
    if re.search(HAN + r"[,;:?!](?!\S*[/\\])|" + HAN + r"\.(?:\s|$)", zh):
        out.append("a Latin sign after a Chinese letter: \uFF0C \u3002 \uFF1A \uFF1B \uFF1F \uFF01")
    if re.search(HAN + r"\s+" + HAN, zh.replace("\n", "|")) and not re.search(r"\S {2,}\S", en):
        out.append("a space between two Chinese letters")
    if re.search("[\uFF10-\uFF19\uFF21-\uFF3A\uFF41-\uFF5A]", zh):
        out.append("wide digits or Latin letters: write 0-9 and A-z")
    lost = sorted(set(m.group(0) for m in KEEP.finditer(en)) - set(m.group(0) for m in KEEP.finditer(re.sub("([\u2E80-\uFFEF])", r" \1 ", zh))))
    if lost:
        out.append("names that have to stay as they are: " + ", ".join(lost))
    return out

# Brazilian Portuguese: the letters it has (each is in the port's three fonts), and the same names that stay.
def faults_pt(en, pt):
    out = []
    odd = sorted(c for c in set(pt) if ord(c) > 126 and c not in en and c not in "áàâãéêíóôõúüçÁÀÂÃÉÊÍÓÔÕÚÜÇºª")
    if odd:
        out.append("letters Portuguese does not have: " + " ".join("%s U+%04X" % (c, ord(c)) for c in odd))
    lost = sorted(set(m.group(0) for m in KEEP.finditer(en)) - set(m.group(0) for m in KEEP.finditer(pt)))
    if lost:
        out.append("names that have to stay as they are: " + ", ".join(lost))
    if pt != pt.strip():
        out.append("a space at its start or end")
    return out

# The page is mirrored in Arabic: these English texts name a side of it, and the translation has to name the other one.
# (The performance HUD's corners are not in here: the HUD stands where the row says, in every language.)
LEFT = ("\u064A\u0633\u0627\u0631", "\u0623\u064A\u0633\u0631", "\u064A\u0633\u0631\u0649")
SIDES = {k: LEFT for k in ("Right or Cross: its settings. Circle: back to the game.", "First choose your game, on the right.",
                           "It stopped. The reason is on the right. What is done so far is kept.")}

def esc(s):
    return s.replace("\\", "\\\\").replace("\n", "\\n")

def unesc(s):
    return re.sub(r"\\(n|\\)", lambda m: "\n" if m.group(1) == "n" else "\\", s)

def read_menu(path):
    en, out = None, {}
    for l in open(path, encoding="utf-8"):
        l = l.rstrip("\n")
        if l.startswith("en: "):
            en = unesc(l[4:])
        elif re.match(r"[a-z]{2}: ", l) and en is not None:
            out[en] = unesc(l[4:]); en = None
    return out

def told(rows, have, lang="ar"):
    bad = 0
    for k, v in have.items():
        side = lang == "ar" and k in SIDES and not any(w in SIGNS.sub("", v) for w in SIDES[k])
        for f in faults(k, v, lang) + (["the page is mirrored: it is the left one here"] if side else []):
            bad += 1
            print("WRONG %r: %s\n      %s" % (k[:90], f, v[:120]))
    keys = {r["key"] for r in rows}
    old = [k for k in have if k not in keys]
    miss = [r["key"] for r in rows if r["key"] not in have]
    for k in old[:30]:
        print("no such text in the menu any more: %r" % k[:100])
    print("%d of %d texts are translated, %d missing, %d not in the menu, %d wrong" % (len(rows) - len(miss), len(rows), len(miss), len(old), bad))
    return bad, miss

SCRIPTS = "check_game add_hdtex launcher setup_build setup_common setup_copy setup_errors setup_shaders slim_tools update_port run_steps port_paths game_source sony_files rebuild_win setup_cleanup after_update".split()

def script_rows(have, mine):
    """the lines of the scripts (work/setup.log) that have a translation: the file is their list, and each piece of one has to be in the scripts"""
    text = open(os.path.join(ROOT, "tools", "installer", "main.cpp"), encoding="utf-8").read()   # (it puts some of them together)
    for n in SCRIPTS:
        f = [p for p in (os.path.join(ROOT, "tools", n + e) for e in (".ps1", ".py")) if os.path.isfile(p)][0]
        text += open(f, encoding="utf-8-sig").read() + "\n"
    text = re.sub(r'"\s*\+?\s*\n\s*(\+\s*)?f?"', "", text)          # (a text in several pieces)
    text = re.sub(r"\s+", " ", re.sub(r"\$\(if [^{]*\{ '([^']*)' \}\)", r"\1", text)).lower()
    def there(words):   # in one piece, or put together from three
        for _ in range(3):
            n = next((n for n in range(len(words), 0, -1) if " ".join(words[:n]) in text), 0)
            words = words[n:]
            if not n or not words:
                break
        return not words
    rows, lost = [], []
    for k in have:
        if k in mine:
            continue
        rows.append({"key": k, "where": "the scripts", "kind": "status"})
        for w in re.split(r"[.:?,;()%$]+|(?<=%)[ds]\b", FORMAT.sub("%", k)):
            if not there(w.lower().split()):
                lost.append("%r of %r" % (w.strip(), k[:70]))
    return rows, lost

LANGS = {"ar": "Arabic", "zh": "simplified Chinese", "pt": "Brazilian Portuguese"}

def lang_file(lang, name):
    return os.path.join(ROOT, "assets", "lang", lang, name)

def launcher_rows(have, lang="ar"):
    """what the launcher's file has to have: its own texts (not the settings' and others of menu.txt) and the scripts' lines"""
    menu = read_menu(lang_file(lang, "menu.txt")) if os.path.isfile(lang_file(lang, "menu.txt")) else {}
    mine = {r["key"]: r for r in collect_launcher()}
    if lang != "ar":                                        # the Arabic file is the list of the scripts' lines, for every language
        have = dict({k: v for k, v in read_menu(lang_file("ar", "launcher.txt")).items() if k not in menu}, **have)
    more, lost = script_rows(have, mine)
    return [r for r in list(mine.values()) + more if r["key"] in have or r["key"] not in menu], lost, menu

def build(files, out, launcher=False, lang="ar"):
    have = {}
    for f in files:
        for n, l in enumerate(open(f, encoding="utf-8-sig"), 1):
            if l.strip():
                try:
                    r = json.loads(l)
                    if r.get(lang):
                        have[r["key"]] = r[lang]
                except (ValueError, KeyError) as e:
                    sys.exit("%s, line %d: %s" % (f, n, e))
    if launcher:
        rows, lost, menu = launcher_rows(have, lang)
        have = {k: v for k, v in have.items() if menu.get(k) != v}
        rows = [r for r in rows if r["key"] in have or r["key"] not in menu]
        for l in lost:
            print("not in the scripts: " + l)
    else:
        rows, _, _ = collect()
    bad, miss = told(rows, have, lang)
    for k in miss if launcher else []:
        print("missing: %r" % k)
    if bad:
        print("nothing written")
        return 1
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    with open(out, "w", encoding="utf-8", newline="\n") as f:
        f.write("# The %s in %s. Made by tools/menu_lang.py %s; how it is read: engine/libs/video/vk_overlay_words.h\n"
                % ("launcher (tools/installer)" if launcher else "F2 menu", LANGS[lang], ("launcher" if launcher else "build") + (" --lang " + lang if lang != "ar" else "")))
        if lang == "ar":
            f.write("# Plain letters in reading order: the menu joins them, orders the line and mirrors the page itself.\n")
        page = None
        for r in rows:
            if r["key"] in have:
                p = "the launcher" if launcher and r["where"] != "the scripts" else re.split("[/;]", r["where"])[0]
                if p != page:
                    f.write("\n# ---- %s ----\n" % p); page = p
                f.write("en: %s\n%s: %s\n" % (esc(r["key"]), lang, esc(have[r["key"]])))
    print("%s: %d texts" % (out, sum(r["key"] in have for r in rows)))
    return 0

def main(a):
    sys.stdout.reconfigure(errors="backslashreplace")       # (a console that has no Chinese or Arabic letters)
    one = a[a.index("--lang") + 1] if "--lang" in a else None
    if one:
        i = a.index("--lang"); a = a[:i] + a[i + 2:]
        if one not in LANGS:
            sys.exit("--lang " + " | ".join(LANGS))
    lang = one or "ar"
    menu, own = lang_file(lang, "menu.txt"), lang_file(lang, "launcher.txt")
    if len(a) >= 2 and a[0] in ("build", "launcher"):
        out = a[a.index("--out") + 1] if "--out" in a else own if a[0] == "launcher" else menu
        return build([x for x in a[1:] if x != "--out" and x != out], out, a[0] == "launcher", lang)
    if a and a[0] == "check":
        rows, loose, lost = collect()
        for l in loose + lost:
            print("the source and JOINED do not fit: " + l)
        wrong = bool(loose or lost)
        for lang in [one] if one else LANGS:
            print("---- %s" % LANGS[lang])
            bad, miss = told(rows, read_menu(a[1] if len(a) > 1 and not a[1].startswith("-") else lang_file(lang, "menu.txt")), lang)
            for k in miss if "--missing" in a else []:
                print("missing: %r" % k)
            wrong |= bad > 0 or (lang != "ar" and len(miss) > 0)
            print("the launcher:")
            have = read_menu(lang_file(lang, "launcher.txt"))
            need, gone, _ = launcher_rows(have, lang)
            bad, miss = told(need, have, lang)
            for l in gone:
                print("not in the scripts any more: " + l)
            for k in miss:
                print("missing: %r" % k)
            wrong |= bool(bad or gone or miss)
        return 1 if wrong else 0
    if len(a) >= 2 and a[0] == "collect":
        rows, loose, lost = collect()
        for l in loose:
            print("a piece of a sentence that is not in JOINED: " + l)
        for l in lost:
            print("JOINED has words the source has no more: " + l)
        write_jsonl(a[1], rows)
        if "--launcher" in a:
            mine = {r["key"] for r in rows}
            more = collect_launcher()
            for r in more:
                if r["key"] in mine:
                    r["in_f2"] = True                 # the same words as in the F2 menu: one translation for both
            write_jsonl(a[a.index("--launcher") + 1], more)
        return 1 if loose or lost else 0
    print(__doc__)
    return 2

if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
