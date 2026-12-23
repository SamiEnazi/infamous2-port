#!/usr/bin/env python3
"""Writes docs/GAME_MAP.md from game_map.json (the file to edit). --check: only says if the page is out of date."""
import json
import pathlib
import re
import sys

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parents[1]
DOC = ROOT / "docs" / "GAME_MAP.md"

HEAD = """# Game map

The part of inFAMOUS 2 that modders and developers can use: where the player, characters, damage, powers,
karma, missions, the world, the camera and the rest live in memory, and which functions do the work.

**Version: EBOOT v1.04 (BCES01143) only.** In other versions and regions the addresses differ.

The same data for programs: [`modkit/map/game_map.json`](../modkit/map/game_map.json). Edit that file, then run
`python modkit/map/make_doc.py` to write this page again.

## How to read it

- The names are ours. Nothing here is copied from the game: no code, no text.
- Numbers in the game's memory are big-endian. `f32` is a float, `s32`/`u32` whole numbers, `u8` a byte, `ptr` the
  address of something else, `vec4` four floats (x, y, z up, one spare), `id` the number of a name or a text.
- A field is an offset from the start of its object: the player's health is at `[0x00A6E9E4] + 0x7F0`.
- Arguments: `r3`, `r4`... are whole numbers or addresses, `f1`, `f2`... floats, `v2` a vector. `->` means "points to".
- **Hook** = the port can already run your code at this function (it is in `cheats/hooks.txt`). To hook another
  one, add its address there and build the game module again.
- Check a pointer for 0 before you use it, and call the game's functions only from the game's own thread.

**Where the objects come from**

| Object | How to get it |
|---|---|
| Cole | `[0x00A6E9E4]`; he is also a Character and an Object |
| GunSkill, JumpSkill | `FindSkill([Cole + 0x378], 406)` and `FindSkill([Cole + 0x378], 408)` |
| Character, NPC | the arguments of events, or r3 in a hook on `SetHealth` and the like |
| Damage | r4 in a hook on `TakeDamage`, or the argument of events 11, 12, 29, 87, 90, 91 |
| Progress | it is at `0x00A64E20` |
| Mission | `[0x00B0328C]`, or the argument of events 52 to 59 |
| Sky, SkySettings | at `0x00B33860`, and `[0x00B33860]` |
| TextBox | `[0x00B30DC0]` for hints, `[0x00B30DC8]` for the goal |
| FreeCamera, AimCamera | r3 in a hook on their frame functions; `+0x108` of both is the Camera |
| Pad | at `0x00A73130` |
| MapDisplay, power grid, brain skill | no fixed way known yet; events 83 to 85 give you a power grid |

**Proof**

- *verified* = we are sure what it is. *likely* = it fits, but a part of it is still a guess.
- *code* = we read the code that uses it. *tables* = the game's own script tables point at this address or offset for
  this purpose. *game* = the port uses it in the running game.
"""

TAIL_EVENTS = """Hook `RaiseEvent`. The arguments at r5: `+0` points to the entries, `+4` is how many there are. An entry is 8 bytes,
`u32 kind` and `u32 value`. Kinds: 0 object, 1 object held weakly, 2 string, 3 float, 4 whole number, 5 name id,
6 yes/no (a byte at +4). Addresses in them are good only during the call, so copy what you need.

The numbers, how many arguments there are and their types are *verified* (the game's own event table and the code
that raises them). Seen in the running game: 11, 12, 14, 29, 30, 35, 41, 42, 65, 66, 70, 78, 80, 81, 82, 87, 88, 90, 91 and
107, all on the game's main thread. A death (deep water) was 90, 29, 70, 66 and 30 in one frame, 88 about 2.6 s later, then a
new Cole object: read its address again. A jump is 70 with the new jump state 0. The attack number of 80 to 82 is a counter:
the same number is the same shot or swing. No mission was played while watching, so 52 to 59, 9 and 10 are read from code only.

`RaiseEvent` has users already: the port's world clock and the scripts of mods. A hook slot holds one function, so keep the one
you find there (`ppu_hook_get`) and call it from yours.
"""


def cell(s):
    return str(s).replace("|", "\\|")


def table(head, rows):
    out = ["| " + " | ".join(head) + " |", "|" + "---|" * len(head)]
    out += ["| " + " | ".join(cell(c) for c in r) + " |" for r in rows]
    return "\n".join(out) + "\n"


def proof(e):
    return e["status"] + ": " + ", ".join(e["evidence"])


def build(m):
    n = len(m["entries"])
    likely = sum(e["status"] == "likely" for e in m["entries"])
    out = [HEAD, f"{n} entries: {n - likely} verified, {likely} likely. Also {len(m['events'])} events, the powers, "
                 "the character kinds and the main classes.\n"]
    for g in m["groups"]:
        es = [e for e in m["entries"] if e["group"] == g["id"]]
        out.append(f"## {g['title']}\n")
        data = [e for e in es if e["kind"] != "function"]
        if data:
            out.append(table(("Where", "Type", "Name", "What it is", "Proof"), [
                (f"`{e['address']}`" if e["kind"] == "global" else f"{e['object']} `+{e['offset']}`", e["type"], e["name"],
                 e["what"], proof(e)) for e in data]))
        funcs = [e for e in es if e["kind"] == "function"]
        if funcs:
            out.append(table(("Function", "Name", "Arguments", "Gives back", "What it does", "Hook", "Proof"), [
                (f"`{e['address']}`", e["name"], e["args"], e["returns"], e["what"], "yes" if e["hook"] else "", proof(e))
                for e in funcs]))
        if g["id"] == "events":
            out.append(TAIL_EVENTS)
            out.append(table(("Event", "When", "Arguments"),
                             [(e["number"], e["what"], e["args"]) for e in m["events"]]))
    for key, title, text in (
            ("powers", "Power numbers", "For `PowerWord`, `SetPowerWord` and events 78 to 82. Numbers that are missing are "
                                        "empty slots. Verified: tables; the short descriptions are ours."),
            ("character_kinds", "Character kinds", "Character `+0x12B0`. Verified: tables."),
            ("classes", "Classes", "The number at +4 of an object's class record. A class also covers the classes below it: "
                                   "its record (`ClassTable` + 72 x number) says at +8 where they end. Verified: tables.")):
        out.append(f"## {title}\n\n{text}\n")
        out.append(table(("Number", "What"), [(e["number"], e["what"]) for e in m[key]]))
    return "\n".join(out)


def problems(m):
    """Doubles, and Hook marks that no longer agree with cheats/hooks.txt."""
    hooks = set(re.findall(r"^([0-9A-F]{8})\b", (ROOT / "cheats" / "hooks.txt").read_text(encoding="utf-8"), re.M))
    names, places, bad = set(), set(), []
    for e in m["entries"]:
        place = e.get("address") or (e["object"], e["offset"])
        if e["name"] in names or place in places:
            bad.append(f"twice: {e['name']} {place}")
        names.add(e["name"])
        places.add(place)
        if e["kind"] == "function" and e["hook"] != (e["address"][2:] in hooks):
            bad.append(f"hook mark differs from cheats/hooks.txt: {e['name']} {e['address']}")
    return bad


def main():
    m = json.loads((HERE / "game_map.json").read_text(encoding="utf-8"))
    bad = problems(m)
    for b in bad:
        print(b)
    text = build(m)
    if "--check" in sys.argv[1:]:
        old = DOC.read_text(encoding="utf-8") if DOC.exists() else ""
        if old != text:
            print("docs/GAME_MAP.md is out of date: run make_doc.py")
        return 1 if bad or old != text else 0
    DOC.write_text(text, encoding="utf-8", newline="\n")
    print(f"{DOC}: {len(m['entries'])} entries")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
