#!/usr/bin/env python3
"""Makes the textures of the examples: striped-sleeves and pick-a-pattern. Every pixel is computed here, nothing is the game's.

    python modkit/examples/make_pictures.py            write them again
    python modkit/examples/make_pictures.py --check    say if a file differs from what this makes
"""
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import modkit  # noqa: E402

TARGET, NAME = "cole_default.xpps", "00322fc0_512x512_DXT1_m10"     # the skin of Cole's arms, as in modkit/template


def stripes(x, y):
    return (235, 235, 230) if y // 32 % 2 else (40, 70, 160)


def dots(x, y):
    dx, dy = (x + (32 if y // 64 % 2 else 0)) % 64 - 32, y % 64 - 32
    return (245, 190, 60) if dx * dx + dy * dy < 400 else (110, 40, 120)


def waves(x, y):
    return (30, 150, 140) if (y + 14 * math.sin(x * math.pi / 64)) // 32 % 2 else (15, 45, 70)


FILES = {"textures/striped-sleeves/files": stripes,
         "options/pick-a-pattern/modules/dots": dots,
         "options/pick-a-pattern/modules/stripes": stripes,
         "options/pick-a-pattern/modules/waves": waves}


def main():
    check, bad = "--check" in sys.argv[1:], 0
    t = modkit.parse_tex_name(NAME + ".dds")
    for folder, colour in FILES.items():
        path = os.path.join(HERE, *folder.split("/"), "texture_patches", TARGET, NAME + ".dds")
        data = modkit.dds_file(b"".join(bytes(colour(x, y)) + b"\xff" for y in range(t.h) for x in range(t.w)), t)
        if check:
            same = os.path.isfile(path) and modkit.read_file(path) == data
            bad += not same
            print("%s: %s" % (folder, "ok" if same else "DIFFERS"))
        else:
            modkit.write_file(path, data)
            print(path)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
