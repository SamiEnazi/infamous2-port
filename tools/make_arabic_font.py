#!/usr/bin/env python3
"""The F2 menu's Arabic faces (assets/fonts/NotoSansArabic), made from the variable Noto Sans Arabic.

  python tools/make_arabic_font.py <NotoSansArabic-VariableFont_wdth,wght.woff2 | .ttf> [--out assets/fonts/NotoSansArabic] [--check]

Static Regular (400), SemiBold (600) and Bold (700) at normal width, cut down to what a menu needs: the Arabic
letters, their joined forms (U+FB50.., U+FE70..: engine/libs/video/vk_overlay_ar.h picks them, so no shaping
library is needed), the vowel marks and the Arabic punctuation. Latin letters and digits come from Noto Sans.
The ascent and descent become Noto Sans's own: the menu sizes a face by them, and with the Arabic ones (made
for text full of vowel marks) the letters would come out a third smaller than the Latin next to them.
The same input gives the same files. --check: only say whether the files there are the ones this makes.
Needs fontTools, and brotli for a .woff2. The font is under the SIL Open Font License 1.1 (OFL.txt beside it).
"""
import io, os, sys
from fontTools import subset
from fontTools.ttLib import TTFont
from fontTools.varLib import instancer

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FACES = (("Regular", 400), ("SemiBold", 600), ("Bold", 700))
EXTRA = "پچژڤگکی"                                      # letters of other languages that Arabic uses for names
KEEP = (set(range(0x0600, 0x0660)) | set(range(0x066A, 0x066E)) | {0x0670, 0x0671} | {ord(c) for c in EXTRA}
        | set(range(0xFE70, 0xFEFD))
        | set(range(0xFB50, 0xFB52)) | set(range(0xFB56, 0xFB5A)) | set(range(0xFB6A, 0xFB6E)) | set(range(0xFB7A, 0xFB7E))
        | set(range(0xFB8A, 0xFB96)) | set(range(0xFBFC, 0xFC00)))


def face(data, name, weight):
    f = TTFont(io.BytesIO(data), recalcTimestamp=False)
    f = instancer.instantiateVariableFont(f, {"wght": weight, "wdth": 100}, inplace=False)
    o = subset.Options()
    o.layout_features = []
    o.drop_tables += ["GSUB", "GPOS", "GDEF", "STAT", "MVAR", "HVAR", "avar"]
    o.hinting = False
    o.name_IDs = [0, 1, 2, 3, 4, 5, 6, 13, 14]
    o.recalc_timestamp = False
    o.notdef_outline = True
    s = subset.Subsetter(o)
    s.populate(unicodes=KEEP)
    s.subset(f)
    latin = TTFont(os.path.join(ROOT, "assets", "fonts", "NotoSans", "NotoSans-%s.ttf" % name))
    scale = f["head"].unitsPerEm / latin["head"].unitsPerEm
    up, down = round(latin["hhea"].ascent * scale), round(latin["hhea"].descent * scale)
    f["hhea"].ascent, f["hhea"].descent, f["hhea"].lineGap = up, down, 0
    f["OS/2"].sTypoAscender, f["OS/2"].sTypoDescender, f["OS/2"].sTypoLineGap = up, down, 0
    f["OS/2"].usWinAscent, f["OS/2"].usWinDescent, f["OS/2"].usWeightClass = up, -down, weight
    for i, t in ((1, "Noto Sans Arabic Menu"), (2, name), (4, "Noto Sans Arabic Menu " + name), (6, "NotoSansArabicMenu-" + name),
                 (3, "NotoSansArabicMenu-" + name)):
        f["name"].setName(t, i, 3, 1, 0x409)
        f["name"].removeNames(nameID=i, platformID=1)
    lost = [c for c in KEEP if c not in f.getBestCmap() and c >= 0xFE70 and c != 0xFE75]
    if lost:
        sys.exit("the font has no glyph for " + " ".join("U+%04X" % c for c in lost))
    b = io.BytesIO()
    f.save(b, reorderTables=True)
    return b.getvalue()


def main(a):
    if not a or a[0].startswith("-"):
        print(__doc__)
        return 2
    out = a[a.index("--out") + 1] if "--out" in a else os.path.join(ROOT, "assets", "fonts", "NotoSansArabic")
    data = open(a[0], "rb").read()
    if data[:4] == b"wOF2":
        f, b = TTFont(io.BytesIO(data), recalcTimestamp=False), io.BytesIO()
        f.flavor = None
        f.save(b)
        data = b.getvalue()
    bad = 0
    os.makedirs(out, exist_ok=True)
    for name, weight in FACES:
        p = os.path.join(out, "NotoSansArabic-%s.ttf" % name)
        d = face(data, name, weight)
        if "--check" in a:
            same = os.path.exists(p) and open(p, "rb").read() == d
            bad += not same
            print("%s: %s" % (os.path.basename(p), "the same" if same else "NOT the same"))
        else:
            open(p, "wb").write(d)
            print("%s: %d bytes" % (os.path.basename(p), len(d)))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
