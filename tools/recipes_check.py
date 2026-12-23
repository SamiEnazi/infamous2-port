"""Does every shipped pipeline recipe (pipelines.rcp, and the static city's in city.rcp) have a way to its shaders?

    python tools/recipes_check.py [assets/pipelines]        exit 0 = yes, 1 = no, 2 = a file is missing or damaged

A pipeline recipe (pipelines.rcp) names its two shaders by the hash of their text. On a new PC those shaders do not exist:
the title makes them from the shader recipes (shaders.xrc) and the player's own shader file. A pipeline recipe whose shaders
no shader recipe names is never built before play: its first draw waits for it (703 of 3625 did, 2026-12-22). This reads
the two files only: no game, no cache, one second.

Clean lists come from the engine itself: PS3_VK_RECIPES_OUT=<folder> on any start with the lists to clean, or without a game
    python engine/libs/video/tests/test_vk_title_work_win.py <all_shaders.xpps> --own <cache folder> --lists <folder>
It writes what it built, under the keys the shaders have now. tools/recipes_merge.py --ship puts several together."""
import os, struct, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from recipes_merge import CT_TAIL, F_RAW, F_SKIN, O_FLAGS, O_GFP, O_GVP, O_VALS, identity, read_city, read_rcp, read_xrc  # noqa: E402

F_DM = 32


def uncovered(recs, xr):
    """The pipeline recipes `recs` whose shaders the shader recipes `xr` (read_xrc's dict) do not name: [(record, why)]."""
    pairs = {bytes(v[0]) for v in xr.values()}
    vs = {k[:16] for k in pairs}
    fs = {k[16:] for k in pairs}
    other_half = {plain_of(r) for r in recs if not struct.unpack_from("<I", r, O_VALS + 28)[0]}
    bad = []
    for r in recs:
        flags, = struct.unpack_from("<I", r, O_FLAGS)
        neg, = struct.unpack_from("<I", r, O_VALS + 28)
        why = None
        if flags & F_DM:
            why = "a draw twin's recipe: holds this PC's table sizes, made on the player's PC"
        elif bytes(r[:16]) not in vs:
            why = "no shader recipe gives its vertex shader"
        elif neg:                                   # the second half of a signed blend: its text is made with the first half's
            if plain_of(r) not in other_half:
                why = "the second half of a signed blend without its first"
        elif bytes(r[16:32]) not in fs:
            why = "no shader recipe gives its fragment shader"
        if why:
            bad.append((r, why))
    return bad


def city_uncovered(recs, xr):
    """The city's pipelines (read_city) one of whose two plain programs no shader recipe names."""
    vs, fs = {bytes(v[0])[:16] for v in xr.values()}, {bytes(v[0])[16:] for v in xr.values()}
    return [r for r in recs if any(r[:32]) and (bytes(r[:16]) not in vs or bytes(r[16:32]) not in fs)]


def plain_of(r):
    """What the two halves of a signed blend share."""
    return bytes(r[:16]) + bytes(r[32:O_VALS + 28])


def main():
    d = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "assets", "pipelines")
    try:
        _, _, recs = read_rcp(os.path.join(d, "pipelines.rcp"))
        _, xr = read_xrc(os.path.join(d, "shaders.xrc"))
        city = read_city(os.path.join(d, "city.rcp"))
    except (OSError, ValueError) as e:
        print("[FAIL] %s: %s" % (d, e)); return 2
    bad = uncovered(recs, xr)
    pairs = {bytes(v[0]) for v in xr.values()}
    apart = sum(1 for r in recs if not struct.unpack_from("<I", r, O_VALS + 28)[0] and bytes(r[:32]) not in pairs) - \
        sum(1 for r, w in bad if not struct.unpack_from("<I", r, O_VALS + 28)[0])
    old = sum(1 for v in xr.values() if not v[2] & 0x100)
    uses = sum(1 for r in recs if struct.unpack_from("<I", r, O_FLAGS)[0] >> 16)
    print("%s: %u pipeline recipes (%u different), %u shader recipes" % (d, len(recs), len({identity(r) for r in recs}), len(xr)))
    print("  %u of them know how many runs asked for them (the title makes those first); %u for raw draws, %u for characters" %
          (uses, sum(1 for r in recs if struct.unpack_from("<I", r, O_FLAGS)[0] & F_RAW), sum(1 for r in recs if struct.unpack_from("<I", r, O_FLAGS)[0] & F_SKIN)))
    if apart > 0:
        print("  %u name a pair of shaders that only two different shader recipes give (no draw twin is made for them)" % apart)
    if old:
        print("  %u shader recipes were recorded before PS3_PIPE_USED_UNITS (their keys are found at the title)" % old)
    lost = city_uncovered(city, xr)
    print("  the city: %u pipelines, %u of them seen by some run" % (len(city), sum(1 for r in city if struct.unpack_from("<I", r, CT_TAIL + 4)[0])))
    if lost:
        print("[FAIL] %u of the city's pipelines name a program no shader recipe makes" % len(lost))
        if not bad: return 1
    if not bad:
        print("[PASS] every pipeline recipe has a shader recipe"); return 0
    by = {}
    for r, w in bad:
        by.setdefault(w, []).append(r)
    print("[FAIL] %u pipeline recipes can not be built before play on a new PC:" % len(bad))
    for w, l in sorted(by.items(), key=lambda t: -len(t[1])):
        print("  %5u  %s" % (len(l), w))
        for r in l[:3]:
            print("         vs %s fs %s, programs %016x %016x" % (struct.pack(">2Q", *struct.unpack_from("<2Q", r, 0)).hex(), struct.pack(">2Q", *struct.unpack_from("<2Q", r, 16)).hex(),
                                                                *struct.unpack_from("<2Q", r, O_GVP)))
    print("  clean lists: PS3_VK_RECIPES_OUT=<folder> (see this file's head)")
    return 1


if __name__ == "__main__":
    sys.exit(main())
