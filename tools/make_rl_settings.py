"""recomplauncher.json's settings, made from the F2 menu's table, so RecompLauncher's game page, Setup.exe's launcher
and the in-game F2 menu show the same rows (work/setup_design/SETTINGS_LAYOUT.md).

    python -I tools/make_rl_settings.py            rewrite "groups" and "settings" in recomplauncher.json
    python -I tools/make_rl_settings.py --check    exit 1 when recomplauncher.json is not what the table makes
        [--root <port folder>] [--schema <recomplauncher.schema.json>]   (--schema: also validate with jsonschema)

The table is tools/setup_exe/settings_table.json (tools/check_settings_parity.py writes it from the engine's source;
Setup.exe's launcher is built from the same file). Every row that a settings file can hold becomes a launcher setting,
in the menu's order: the page is its group (a named sub-heading such as "Performance HUD" is a group of its own), and
the rows under a page's "Advanced" heading are "advanced" (hidden until Show Advanced Options). Left out, because only
the running game can do them: buttons (actions), information lines, game-only rows, the lists the game makes (mods,
cheats, trophies), the texture pack row (its choices are the folders in the player's mods folder) and the update rows
(RecompLauncher installs updates itself). The language rows list every language the game was released in: a copy
that lacks one ignores it (engine/runtime/ppu/ppu_fs_lang.h), as F2 lists only the copy's own.

What a table cannot say is kept here: the Quality preset as one choice per level writing every row it sets (the
launcher shows a choice when all of its keys match the file), the rows greyed while another is off (Setup.exe's
LauncherSettings.cs DimRules), and the launcher-only rows (EXTRA). Everything else in recomplauncher.json is written
by hand and kept as it is.
"""
import argparse
import json
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# engine/libs/video/vk_overlay.cpp kLang (as Setup.exe's LauncherSettings.cs Langs): the archive name
# (PS3_VOICE_LANG / PS3_TEXT_LANG), PS3_LANG's code, the menu's word
LANGS = [
    ("english", "en", "English"), ("british", "en-gb", "UK English"), ("french", "fr", "French"),
    ("german", "de", "German"), ("italian", "it", "Italian"), ("spanish", "es-es", "Spanish (Spain)"),
    ("latino", "es-419", "Latin-American Spanish"), ("portuguese", "pt-pt", "Portuguese (Portugal)"),
    ("brazilian", "pt-br", "Brazilian Portuguese"), ("dutch", "nl", "Dutch"), ("polish", "pl", "Polish"),
    ("russian", "ru", "Russian"), ("turkish", "tr", "Turkish"), ("finnish", "fi", "Finnish"),
    ("swedish", "sv", "Swedish"), ("danish", "da", "Danish"), ("norwegian", "no", "Norwegian"),
    ("japanese", "ja", "Japanese"), ("korean", "ko", "Korean"), ("chinese", "zh-t", "Chinese (traditional)"),
    ("chinese_s", "zh-s", "Chinese (simplified)"),
]
LANG_HELP = {
    "PS3_LANG": " Languages your copy doesn't have play in English.",
    "PS3_VOICE_LANG": " A dub your copy doesn't have is ignored.",
    "PS3_TEXT_LANG": " A language your copy doesn't have is ignored.",
}

# Greyed unless another row has this value (LauncherSettings.cs DimRules, written the launcher's way round: "when").
# uptech's rule ("greyed while Upscaler quality is Off") has no positive form, so it is not here.
WHEN = {
    "rumbleS": {"PS3_RUMBLE": "1"},
    "aim": {"PS3_MOUSE_MODE": "direct"},
    "mapmouse": {"PS3_MAP_ALT_MK": "1"},
}

# Rows the launcher has that F2 does not: (after row key, setting)
EXTRA = [
    ("mapmouse", {
        "id": "background_input", "label": "Controller in the background", "group": "Controls", "advanced": True,
        "help": "On, the game reads the controller even when its window isn't in front. Off leaves the controller "
                "to the launcher's overlay and other apps while the game is behind them.",
        "choices": [{"label": "On", "set": {"SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS": "1"}},
                    {"label": "Off", "set": {"SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS": "0"}}],
        "defaults": {"SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS": "1"},
    }),
]

SKIP_PAGES = {"Cheats", "Trophies", "Updates and About"}
SKIP_ROWS = {"pack"}


def num(x):
    """A number as JSON writes it best: 5 not 5.0, 0.05 not 0.05000000000000001."""
    x = round(x, 6)
    return int(x) if x == int(x) else x


def kv(ini, value):
    return dict(value) if isinstance(value, dict) else {ini: value}


def setting(r, group, preset):
    s = {"id": r["key"], "label": r["label"], "group": group}
    if r["advanced"]:
        s["advanced"] = True
    if r.get("hint"):
        s["help"] = r["hint"]
    ini = r["ini"][0] if isinstance(r["ini"], list) else r["ini"]
    kind = r["kind"]
    if r["key"] == "preset":
        # one choice per level, writing every row the level sets (and the level itself); Custom keeps the mix
        levels = preset["levels"]
        ch = []
        for c in r["choices"]:
            lv = c["writes"][preset["ini"]]
            w = {}
            if lv in levels:
                for row in preset["rows"].values():
                    w.update({k: v for k, v in row[lv].items() if k != "label"})
            w[preset["ini"]] = lv
            ch.append({"label": c["label"], "set": w})
        s["choices"] = ch
        # with no line in the file the rows are the port's defaults, which is High (SETTINGS_LAYOUT.md)
        s["defaults"] = dict(next(c["set"] for c in ch if c["set"][preset["ini"]] == "high"))
        return s
    if kind == "toggle":
        s["choices"] = [{"label": "On", "set": dict(r["on"])}, {"label": "Off", "set": dict(r["off"])}]
        s["defaults"] = kv(ini, r["default"])
    elif kind == "choice" and r.get("dynamic"):
        first = "auto" if ini == "PS3_LANG" else "same"
        ch = [{"label": "Automatic" if first == "auto" else "Same as the game language", "set": {ini: first}}]
        for name, code, word in LANGS:
            ch.append({"label": word, "set": {ini: code if ini == "PS3_LANG" else name}})
        s["choices"] = ch
        s["help"] = s.get("help", "") + LANG_HELP.get(ini, "")
        s["defaults"] = kv(ini, r["default"])
    elif kind == "choice":
        s["choices"] = [{"label": c["label"], "set": dict(c["writes"])} for c in r["choices"]]
        s["defaults"] = kv(ini, r["default"])
    elif kind == "slider":
        sc = r.get("scale", 1)
        s["slider"] = {"key": ini, "min": num(r["min"] * sc), "max": num(r["max"] * sc), "step": num(r["step"] * sc),
                       "format": r.get("format", "%g")}
        s["defaults"] = kv(ini, r["default"])
    else:
        raise SystemExit("make_rl_settings: row %s has kind %s, which this tool does not map" % (r["key"], kind))
    if r["key"] in WHEN:
        s["when"] = dict(WHEN[r["key"]])
        s["defaults"].update(defaults_of(WHEN[r["key"]]))
    return s


_ROWS = {}


def defaults_of(keys):
    """The defaults of the rows that write these keys (a "when" reads them from the file, or from here)."""
    out = {}
    for k in keys:
        for r in _ROWS.values():
            ini = r.get("ini")
            if ini == k and r.get("default") is not None:
                out[k] = r["default"]
    return out


def make(table):
    _ROWS.clear()
    _ROWS.update({r["key"]: r for r in table["rows"] if "kind" in r})
    settings, groups, seen = [], [], set()
    placed = {k for p in table["pages"] for sec in p["sections"] for k in sec["rows"]}
    lost = sorted(k for k in _ROWS if k not in placed)
    if lost:
        raise SystemExit("make_rl_settings: no section of settings_table.json lists %s" % ", ".join(lost))
    for page in table["pages"]:
        if page["name"] in SKIP_PAGES or page.get("game_only"):
            continue
        for sec in page["sections"]:
            group = page["name"] if sec["heading"] in (None, "Advanced") else sec["heading"]
            for key in sec["rows"]:
                r = _ROWS.get(key)
                if r is None or key in seen or key in SKIP_ROWS or r["page"] != page["name"]:
                    continue   # a placeholder ("(the mods' own rows)"), a row shown on two pages, or one left out
                if r["game_only"] or r["kind"] in ("action", "info", "list") or not r.get("ini"):
                    continue
                seen.add(key)
                settings.append(setting(r, group, table["preset"]))
                if group not in groups:
                    groups.append(group)
                for after, extra in EXTRA:
                    if after == key:
                        settings.append(json.loads(json.dumps(extra)))
    return [{"id": g} for g in groups], settings


def dump(o, ind=0, width=118):
    """JSON with small objects and lists on one line, as recomplauncher.json has always been written."""
    one = json.dumps(o, ensure_ascii=False)
    if not isinstance(o, (dict, list)) or len(one) + ind <= width:
        return one
    pad, inner = " " * ind, " " * (ind + 2)
    if isinstance(o, dict):
        items = ["%s%s: %s" % (inner, json.dumps(k, ensure_ascii=False), dump(v, ind + 2, width)) for k, v in o.items()]
        return "{\n" + ",\n".join(items) + "\n" + pad + "}"
    return "[\n" + ",\n".join(inner + dump(v, ind + 2, width) for v in o) + "\n" + pad + "]"


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--root", default=ROOT)
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--schema", default="")
    a = ap.parse_args()
    path = os.path.join(a.root, "recomplauncher.json")
    with open(os.path.join(a.root, "tools", "setup_exe", "settings_table.json"), encoding="utf-8") as f:
        table = json.load(f)
    with open(path, encoding="utf-8") as f:
        text = f.read()
    doc = json.loads(text)
    groups, settings = make(table)
    out = {}
    for k, v in doc.items():
        if k == "groups":
            continue
        if k == "settings":
            out["groups"] = groups
            v = settings
        out[k] = v
    if "settings" not in out:
        out["groups"], out["settings"] = groups, settings
    new = dump(out) + "\n"
    if a.schema:
        import jsonschema   # (python -I: the system Python's own; this tool installs nothing)
        with open(a.schema, encoding="utf-8") as f:
            errs = list(jsonschema.Draft7Validator(json.load(f)).iter_errors(out))
        for e in errs:
            print("schema: %s: %s" % ("/".join(map(str, e.path)) or "(top)", e.message[:200]))
        if errs:
            sys.exit(1)
        print("schema: recomplauncher.json fits it")
    if a.check:
        if new != text.replace("\r\n", "\n"):
            print("recomplauncher.json's settings are not the F2 table's: run python -I tools/make_rl_settings.py")
            sys.exit(1)
        print("recomplauncher.json: %d settings in %d groups, the same as the F2 table" % (len(settings), len(groups)))
        return
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(new)
    print("recomplauncher.json: %d settings in %d groups" % (len(settings), len(groups)))


if __name__ == "__main__":
    main()
