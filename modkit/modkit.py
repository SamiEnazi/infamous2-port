#!/usr/bin/env python3
"""The mod kit: make, check and pack texture mods for the inFAMOUS 2 PC port.

Needs Python 3.8 or newer and nothing else. Run it without arguments for help,
and see README.md beside it for a first mod in five steps.

The checks are the game's own rules (engine/runtime/ppu/ppu_fs_mods.h, _zip.h,
_script.h), written again here; modkit/tests compares the two.
Game textures it exports come from your own copy of the game, stay in the mod's
"source" folder on your PC, and are never packed.
"""
import argparse
import json
import os
import re
import shutil
import struct
import sys
import time
import zipfile
import zlib

KIT = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(KIT)
TEMPLATE = os.path.join(KIT, "template")


class Problem(Exception):
    """Something the modder must do something about; str() says what."""


def say(*a):
    print(*a, flush=True)


# ---- files -------------------------------------------------------------------

def read_file(path):
    with open(path, "rb") as f:
        return f.read()


def write_file(path, data):
    """Whole or not at all: the running game never sees half a file."""
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    tmp = path + ".tmp"
    with open(tmp, "wb") as f:
        f.write(data)
    for k in range(20):
        try:
            os.replace(tmp, path)
            return
        except PermissionError:      # the game or a virus scanner has the old one open for a moment
            time.sleep(0.1)
    os.remove(tmp)
    raise Problem("cannot write %s: is it open in another program?" % path)


def is_link(path):
    if os.path.islink(path):
        return True
    try:
        return bool(getattr(os.lstat(path), "st_file_attributes", 0) & 0x400)   # a Windows junction
    except OSError:
        return False


def walk(top):
    """Every file below top as (path, path inside top with '/'); links are skipped, as the game skips them."""
    out = []
    for d, dirs, files in os.walk(top):
        dirs[:] = sorted((x for x in dirs if not is_link(os.path.join(d, x))), key=str.upper)
        for n in sorted(files, key=str.upper):
            p = os.path.join(d, n)
            if not is_link(p):
                out.append((p, os.path.relpath(p, top).replace(os.sep, "/")))
    return out


# ---- the game's own files (read only) ------------------------------------------

def u32(b, at):
    return struct.unpack_from(">I", b, at)[0]


class Psarc:
    """One of the game's archives."""

    def __init__(self, path):
        self.path = path
        with open(path, "rb") as f:
            h = f.read(32)
            if len(h) < 32 or h[:4] != b"PSAR" or h[8:12] != b"zlib":
                raise Problem("%s is not an archive this tool can read" % path)
            toc, self.esz, self.n, self.bsz = struct.unpack(">IIII", h[12:28])
            if self.esz != 30 or not self.bsz or toc < 32 + self.n * 30:
                raise Problem("%s is not an archive this tool can read" % path)
            self.toc = f.read(toc - 32)
        self.nb = 2 if self.bsz <= 0x10000 else 3 if self.bsz <= 0x1000000 else 4
        names = self.entry(0).decode("latin-1").split("\n")
        self.names = {}
        for i, n in enumerate(names):
            n = n.strip("\r").lstrip("/").lower()
            if n and i + 1 < self.n:
                self.names.setdefault(n, i + 1)

    def entry(self, i):
        r = i * 30
        blk = u32(self.toc, r + 16)
        size = int.from_bytes(self.toc[r + 20:r + 25], "big")
        off = int.from_bytes(self.toc[r + 25:r + 30], "big")
        tab = self.n * 30
        out, have = [], 0
        with open(self.path, "rb") as f:
            f.seek(off)
            while have < size:
                at = tab + blk * self.nb
                c = int.from_bytes(self.toc[at:at + self.nb], "big")
                blk += 1
                b = f.read(c or self.bsz)
                if not b:
                    raise Problem("%s is damaged" % self.path)
                if c and b[:1] == b"\x78":
                    try:
                        b = zlib.decompress(b)
                    except zlib.error:
                        pass
                b = b[:size - have]
                out.append(b)
                have += len(b)
        return b"".join(out)


class Game:
    """The player's own copy: the port's "game" folder (disc and dev_hdd0 in it)."""

    def __init__(self, folder):
        self.folder = folder
        self._arcs = None
        self._tex = {}

    def archives(self):
        """The archives, the one the game prefers first (patch4, patch3, patch1, infamous2, infamous1)."""
        if self._arcs is not None:
            return self._arcs
        hdd = os.path.join(self.folder, "dev_hdd0", "game")
        found, title = [], os.environ.get("PS3_TITLE_ID", "")
        titles = sorted(os.listdir(hdd)) if os.path.isdir(hdd) else []
        per = {t: [p for p, r in walk(os.path.join(hdd, t, "USRDIR")) if p.lower().endswith(".psarc_s")] for t in titles}
        for t in titles:
            if not title and any(os.path.basename(p).lower() == "infamous2.psarc_s" for p in per[t]):
                title = t[:9]
        for t in titles:
            if not title or t.lower().startswith(title.lower()):
                found += per[t]
        found += [p for p, r in walk(os.path.join(self.folder, "disc", "PS3_GAME", "USRDIR")) if p.lower().endswith(".psarc_s")]

        def prio(p):
            n = os.path.basename(p).lower()
            m = re.match(r"patch(\d*)", n)
            return 100 + int(m.group(1) or 0) if m else {"infamous2.psarc_s": 2, "infamous1.psarc_s": 1}.get(n, 0)
        self._arcs = []
        for p in sorted(found, key=prio, reverse=True):
            try:
                self._arcs.append(Psarc(p))
            except (Problem, OSError) as e:
                say("note: cannot read %s (%s)" % (p, e))
        self.title = title
        return self._arcs

    def loose(self, name):
        roots = [os.path.join(self.folder, "disc", "PS3_GAME", "USRDIR")]
        hdd = os.path.join(self.folder, "dev_hdd0", "game")
        if os.path.isdir(hdd) and self.title:
            roots += [os.path.join(hdd, t, "USRDIR") for t in sorted(os.listdir(hdd)) if t.lower().startswith(self.title.lower())]
        for r in roots:
            if os.path.isfile(os.path.join(r, name)):
                return os.path.join(r, name)
        return None

    def has(self, name):
        return any(name.lower() in a.names for a in self.archives()) or self.loose(name) is not None

    def read(self, name):
        for a in self.archives():
            i = a.names.get(name.lower())
            if i is not None:
                return a.entry(i)
        p = self.loose(name)
        if p:
            return read_file(p)
        raise Problem("the game has no file named %s (\"modkit.py files %s\" looks for names like it)" % (name, name.split(".")[0]))

    def names(self):
        out = set()
        for a in self.archives():
            out.update(n for n in a.names if n.endswith(".xpps"))
        return sorted(out)

    def textures(self, name):
        name = name.lower()
        if name not in self._tex:
            self._tex[name] = textures_of(self.read(name))
        return self._tex[name]


def find_game(arg, needed=True):
    tried = [arg] if arg else [os.environ.get("INF2_GAME", ""), os.path.join(ROOT, "game"), os.path.join(os.getcwd(), "game")]
    for p in tried:
        if p and (os.path.isdir(os.path.join(p, "disc")) or os.path.isdir(os.path.join(p, "dev_hdd0"))):
            g = Game(os.path.abspath(p))
            if g.archives() or os.path.isdir(os.path.join(p, "disc", "PS3_GAME", "USRDIR")):
                return g
    if arg or needed:
        raise Problem("the game's files were not found in %s.\nName the port's \"game\" folder (the one with \"disc\" and \"dev_hdd0\" in it):\n"
                      "  python modkit.py --game \"C:\\inFAMOUS 2\\game\" ..." % " or ".join(p for p in tried if p))
    return None


# ---- textures --------------------------------------------------------------------

SIZES = (16, 32, 64, 128, 256, 512, 1024)


def dxt_size(w, h, fmt, mips):
    total, bs = 0, 8 if fmt == "DXT1" else 16
    for _ in range(mips):
        total += max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * bs
        w, h = max(1, w // 2), max(1, h // 2)
    return total


class Tex:
    """One texture of a game file: where it is, its size, format and mip count."""

    def __init__(self, off, w, h, fmt, mips):
        self.off, self.w, self.h, self.fmt, self.mips = off, w, h, fmt, mips

    key = property(lambda s: (s.off, s.w, s.h, s.fmt, s.mips))
    stem = property(lambda s: "%08x_%dx%d_%s_m%d" % s.key)


def textures_of(d):
    """The textures of an .xpps file, found the way the game's mod check finds them (xp_textures)."""
    if len(d) < 48 or d[:4] != b"PACK":
        return []
    tab, start = u32(d, 24), u32(d, 40)
    if tab + 24 > len(d):
        return []
    nc, nf = u32(d, tab + 4), u32(d, tab + 12)
    f0 = tab + 24 + nc * 28
    if f0 + nf * 16 > len(d):
        return []
    files = [(i, u32(d, f0 + i * 16 + 8), u32(d, f0 + i * 16 + 4)) for i in range(nf)]
    banks = sorted((f for f in files if f[2] >= 65536), key=lambda f: -f[2])
    cands = []      # per file: its one or two possible texture descriptions
    for i, off, size in files:
        b = start + off
        if size < 82 or size > 65536 or b + size > len(d):
            continue
        c = [(u32(d, b + 32),) + struct.unpack_from(">HH", d, b + 56) + (d[b + 80], d[b + 81])]
        if size >= 100:
            c.append((u32(d, b + 64),) + struct.unpack_from(">IIII", d, b + 36))
        good = []
        for k, (doff, w, h, m, fc) in enumerate(c):
            fmt = {3: "DXT1", 4: "DXT3", 5: "DXT5"}.get(fc)
            if fmt and w in SIZES and h in SIZES and 0 < m <= max(w, h).bit_length():
                good.append((doff, w, h, fmt, m))
        if good:
            cands.append((i, good))
    seen, out = set(), {}
    for bi, boff, bsize in banks:
        for i, good in cands:
            if i == bi:
                continue
            for doff, w, h, fmt, m in good:
                if doff < boff or doff - boff >= bsize:
                    continue
                if (doff, w, h, fmt, m) in seen:
                    break
                seen.add((doff, w, h, fmt, m))
                owner = next((f for f in files if f[1] <= doff < f[1] + f[2]), None)
                avail = owner[2] - (doff - boff) if owner else len(d) - (start + doff)
                mm = m
                while mm > 1 and dxt_size(w, h, fmt, mm) > avail:
                    mm -= 1
                out[(doff, w, h, fmt, mm)] = 1
                break
    return [Tex(*k) for k in sorted(out)]


NAME_HELP = "like 000cd740_512x512_DXT5_m10.dds (\"modkit.py export\" gives the right names)"


def parse_tex_name(name):
    """The game's reading of a texture patch's file name; None if it is not one."""
    s = name.lower()
    m = re.search(r"x(\d+)_(dxt[135])_m(\d+)\.dds$", s)
    if not m:
        return None
    x_at = m.start()
    d = re.search(r"\d+$", s[:x_at])
    if not d:
        return None
    for q in re.finditer(r"(?:^|_)(?=(?:data)?([0-9a-f]{8})_)", s):
        region = q.end(1) + 1
        if region >= x_at:
            continue
        w = s[max(region, d.start()):x_at]
        if w.isdigit():
            return Tex(int(q.group(1), 16), int(w), int(m.group(1)), m.group(2).upper(), int(m.group(3)))
    return None


# the picture in a block-compressed texture and back

def _565(c):
    r, g, b = c >> 11, (c >> 5) & 63, c & 31
    return (r << 3 | r >> 2, g << 2 | g >> 4, b << 3 | b >> 2)


def flip_rows(data, w, h, fmt, mips):
    """Texture patches are stored the other way up from the game's memory: every mip's rows reversed (its own inverse)."""
    bs, at, out = 8 if fmt == "DXT1" else 16, 0, []

    def colour(b):
        return b[:4] + b[7:3:-1]

    def dxt5a(b):
        bits = int.from_bytes(b[2:8], "little")
        rows = [(bits >> (12 * r)) & 0xFFF for r in range(4)]
        return b[:2] + sum(rows[3 - r] << (12 * r) for r in range(4)).to_bytes(6, "little")
    memo = {}
    for _ in range(mips):
        bw, bh = max(1, (w + 3) // 4), max(1, (h + 3) // 4)
        for y in range(bh - 1, -1, -1):
            for x in range(bw):
                p = at + (y * bw + x) * bs
                b = data[p:p + bs]
                f = memo.get(b)
                if f is None:
                    if fmt == "DXT1":
                        f = colour(b)
                    elif fmt == "DXT3":
                        f = b[6:8] + b[4:6] + b[2:4] + b[0:2] + colour(b[8:])
                    else:
                        f = dxt5a(b[:8]) + colour(b[8:])
                    memo[b] = f
                out.append(f)
        at += bw * bh * bs
        w, h = max(1, w // 2), max(1, h // 2)
    return b"".join(out)


def decode(data, w, h, fmt):
    """The top mip as RGBA bytes, rows from the top."""
    bs, bw, bh = 8 if fmt == "DXT1" else 16, (w + 3) // 4, (h + 3) // 4
    rows = [bytearray(bw * 16) for _ in range(bh * 4)]
    memo = {}
    for by in range(bh):
        for bx in range(bw):
            p = (by * bw + bx) * bs
            b = data[p:p + bs]
            px = memo.get(b)
            if px is None:
                c = b[bs - 8:]
                c0, c1, idx = struct.unpack("<HHI", c)
                a, e = _565(c0), _565(c1)
                if c0 > c1 or fmt != "DXT1":
                    pal = [a, e, tuple((2 * x + y) // 3 for x, y in zip(a, e)), tuple((x + 2 * y) // 3 for x, y in zip(a, e))]
                    pal = [bytes(q) + b"\xff" for q in pal]
                else:
                    pal = [bytes(a) + b"\xff", bytes(e) + b"\xff", bytes((x + y) // 2 for x, y in zip(a, e)) + b"\xff", b"\0\0\0\0"]
                px = bytearray(b"".join(pal[(idx >> (2 * k)) & 3] for k in range(16)))
                if fmt == "DXT3":
                    bits = int.from_bytes(b[:8], "little")
                    for k in range(16):
                        px[k * 4 + 3] = ((bits >> (4 * k)) & 15) * 17
                elif fmt == "DXT5":
                    a0, a1, bits = b[0], b[1], int.from_bytes(b[2:8], "little")
                    if a0 > a1:
                        ap = [a0, a1] + [((7 - k) * a0 + k * a1) // 7 for k in range(1, 7)]
                    else:
                        ap = [a0, a1] + [((5 - k) * a0 + k * a1) // 5 for k in range(1, 5)] + [0, 255]
                    for k in range(16):
                        px[k * 4 + 3] = ap[(bits >> (3 * k)) & 7]
                px = memo[b] = bytes(px)
            for r in range(4):
                rows[by * 4 + r][bx * 16:bx * 16 + 16] = px[r * 16:r * 16 + 16]
    return b"".join(bytes(r[:w * 4]) for r in rows[:h])


def _quant(c):
    r, g, b = (0 if v < 0 else 255 if v > 255 else v for v in c)
    return int(r * 31 / 255 + .5) << 11 | int(g * 63 / 255 + .5) << 5 | int(b * 31 / 255 + .5)


def _steps(px, c0, c1):
    """Each pixel's nearest of the 4 colours from c0 to c1 (0 = c0 ... 3 = c1)."""
    a, b = _565(c0), _565(c1)
    dr, dg, db = b[0] - a[0], b[1] - a[1], b[2] - a[2]
    dd = dr * dr + dg * dg + db * db
    if not dd:
        return [0] * len(px)
    k, o = 3.0 / dd, a[0] * dr + a[1] * dg + a[2] * db
    out = []
    for r, g, bl in px:
        t = int((r * dr + g * dg + bl * db - o) * k + .5)
        out.append(0 if t < 0 else 3 if t > 3 else t)
    return out


def _colour_block(px, holes):
    """8 bytes for 16 RGB pixels. holes: the see-through ones (DXT1 only), or None."""
    solid = [p for p, q in zip(px, holes) if not q] if holes else px
    if not solid:
        return b"\0\0\0\0\xff\xff\xff\xff"
    if min(solid) == max(solid):
        c = _quant(solid[0])
        idx = sum((3 if q else 0) << (2 * k) for k, q in enumerate(holes)) if holes else 0
        return struct.pack("<HHI", c, c, idx)
    n = len(solid)
    m = [sum(p[i] for p in solid) / n for i in range(3)]
    cov = [0.0] * 6
    for r, g, b in solid:
        r -= m[0]; g -= m[1]; b -= m[2]
        cov[0] += r * r; cov[1] += r * g; cov[2] += r * b; cov[3] += g * g; cov[4] += g * b; cov[5] += b * b
    v = (cov[0], cov[1], cov[2]) if cov[0] >= cov[3] and cov[0] >= cov[5] else (cov[1], cov[3], cov[4]) if cov[3] >= cov[5] else (cov[2], cov[4], cov[5])
    for _ in range(3):      # the direction the colours spread in
        v = (cov[0] * v[0] + cov[1] * v[1] + cov[2] * v[2], cov[1] * v[0] + cov[3] * v[1] + cov[4] * v[2], cov[2] * v[0] + cov[4] * v[1] + cov[5] * v[2])
        s = max(abs(v[0]), abs(v[1]), abs(v[2])) or 1.0
        v = (v[0] / s, v[1] / s, v[2] / s)
    d = [p[0] * v[0] + p[1] * v[1] + p[2] * v[2] for p in solid]
    hi, lo = solid[d.index(max(d))], solid[d.index(min(d))]
    if holes:
        c0, c1 = sorted((_quant(hi), _quant(lo)))       # c0 <= c1: 3 colours and the see-through one
        a, b = _565(c0), _565(c1)
        pal = (a, b, tuple((x + y) // 2 for x, y in zip(a, b)))
        idx = 0
        for k, (p, q) in enumerate(zip(px, holes)):
            idx |= (3 if q else min(range(3), key=lambda j: sum((p[i] - pal[j][i]) ** 2 for i in range(3)))) << (2 * k)
        return struct.pack("<HHI", c0, c1, idx)
    c0, c1 = _quant(hi), _quant(lo)
    t = _steps(px, c0, c1)
    # the two end colours that fit these 16 choices best (least squares), once
    aa = bb = ab = 0.0
    ax = [0.0, 0.0, 0.0]; bx = [0.0, 0.0, 0.0]
    for p, s in zip(px, t):
        w1 = s / 3.0; w0 = 1.0 - w1
        aa += w0 * w0; bb += w1 * w1; ab += w0 * w1
        for i in range(3):
            ax[i] += w0 * p[i]; bx[i] += w1 * p[i]
    det = aa * bb - ab * ab
    if det > 1e-6:
        e0 = _quant([(ax[i] * bb - bx[i] * ab) / det for i in range(3)])
        e1 = _quant([(bx[i] * aa - ax[i] * ab) / det for i in range(3)])
        if e0 != e1:
            c0, c1 = e0, e1
            t = _steps(px, c0, c1)
    if c0 == c1:
        return struct.pack("<HHI", c0, c1, 0)
    if c0 < c1:             # c0 must be the larger: else the card reads 3 colours
        c0, c1, t = c1, c0, [3 - s for s in t]
    idx = 0
    for k, s in enumerate(t):
        idx |= (0, 2, 3, 1)[s] << (2 * k)
    return struct.pack("<HHI", c0, c1, idx)


def _alpha_block(al):
    a0, a1 = max(al), min(al)
    if a0 == a1:
        return bytes((a0, a1)) + b"\0" * 6
    bits, k = 0, 7.0 / (a0 - a1)
    for i, a in enumerate(al):
        s = int((a0 - a) * k + .5)
        bits |= (0 if s == 0 else 1 if s == 7 else s + 1) << (3 * i)
    return bytes((a0, a1)) + bits.to_bytes(6, "little")


def encode(rgba, w, h, fmt):
    """One mip: RGBA bytes (rows from the top) to DXT blocks."""
    out, memo = [], {}
    for by in range(0, h, 4):
        ys = [min(by + k, h - 1) * w * 4 for k in range(4)]
        for bx in range(0, w, 4):
            if bx + 4 <= w:
                b = b"".join([rgba[y + bx * 4:y + bx * 4 + 16] for y in ys])
            else:
                b = b"".join([rgba[y + x * 4:y + x * 4 + 4] for y in ys for x in (min(bx + k, w - 1) for k in range(4))])
            e = memo.get(b)
            if e is None:
                al = b[3::4]
                px = list(zip(b[0::4], b[1::4], b[2::4]))
                if fmt == "DXT1":
                    e = _colour_block(px, [a < 128 for a in al] if min(al) < 128 else None)
                elif fmt == "DXT3":
                    e = sum(((a + 8) // 17) << (4 * k) for k, a in enumerate(al)).to_bytes(8, "little") + _colour_block(px, None)
                else:
                    e = _alpha_block(al) + _colour_block(px, None)
                memo[b] = e
            out.append(e)
    return b"".join(out)


def halve(rgba, w, h):
    """The next smaller mip: each pixel the mean of four."""
    nw, nh = max(1, w // 2), max(1, h // 2)
    out = bytearray(nw * nh * 4)
    for y in range(nh):
        a = rgba[min(2 * y, h - 1) * w * 4:][:w * 4]
        b = rgba[min(2 * y + 1, h - 1) * w * 4:][:w * 4]
        for c in range(4):
            p, q = a[c::4], b[c::4]
            if w > 1:
                r = bytes([(i + j + k + l + 2) >> 2 for i, j, k, l in zip(p[0::2], p[1::2], q[0::2], q[1::2])])
            else:
                r = bytes([(p[0] + q[0] + 1) >> 1])
            out[y * nw * 4 + c:(y + 1) * nw * 4:4] = r
    return bytes(out), nw, nh


def dds_file(rgba, t):
    """A .dds of picture rgba (t.w x t.h) in t's format with t's mip count."""
    h = bytearray(128)
    struct.pack_into("<4s7I", h, 0, b"DDS ", 124, 0x1 | 0x2 | 0x4 | 0x1000 | 0x20000 | 0x80000, t.h, t.w, dxt_size(t.w, t.h, t.fmt, 1), 0, t.mips)
    struct.pack_into("<2I4s", h, 76, 32, 4, t.fmt.encode())
    struct.pack_into("<I", h, 108, 0x1000 | (0x400008 if t.mips > 1 else 0))
    out, w, hh = [bytes(h)], t.w, t.h
    for k in range(t.mips):
        out.append(encode(rgba, w, hh, t.fmt))
        if k + 1 < t.mips:
            rgba, w, hh = halve(rgba, w, hh)
    return b"".join(out)


# ---- PNG (standard library only) ---------------------------------------------------

def png_write(rgba, w, h):
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    if min(rgba[3::4]) == 255:      # no see-through part: plain RGB, which every paint program shows as it is
        n, ct = 3, 2
        px = bytearray(w * h * 3)
        for c in range(3):
            px[c::3] = rgba[c::4]
    else:
        n, ct, px = 4, 6, rgba
    raw = b"".join(b"\0" + bytes(px[y * w * n:(y + 1) * w * n]) for y in range(h))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, ct, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b"")


def png_read(d, name="the picture"):
    """RGBA bytes, width, height."""
    if d[:8] != b"\x89PNG\r\n\x1a\n":
        raise Problem("%s is not a PNG file: save it as PNG" % name)
    at, idat, pal, trns, head = 8, [], None, None, None
    while at + 8 <= len(d):
        n, t = struct.unpack_from(">I4s", d, at)
        b = d[at + 8:at + 8 + n]
        if t == b"IHDR":
            head = struct.unpack(">IIBBBBB", b)
        elif t == b"PLTE":
            pal = b
        elif t == b"tRNS":
            trns = b
        elif t == b"IDAT":
            idat.append(b)
        elif t == b"IEND":
            break
        at += 12 + n
    if not head:
        raise Problem("%s is damaged: save it again" % name)
    w, h, depth, ct, _, _, lace = head
    if lace:
        raise Problem("%s is an interlaced PNG: save it without interlacing" % name)
    if w > 8192 or h > 8192:
        raise Problem("%s is %dx%d: too big" % (name, w, h))
    n = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}.get(ct)
    try:
        raw = zlib.decompress(b"".join(idat))
    except zlib.error:
        raise Problem("%s is damaged or still being saved: save it again" % name)
    bpp, stride = max(1, n * depth // 8), (w * n * depth + 7) // 8
    if len(raw) < h * (stride + 1):
        raise Problem("%s is cut short: save it again" % name)
    prev, rows = bytearray(stride), []
    for y in range(h):
        f = raw[y * (stride + 1)]
        r = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        if f == 1:
            for i in range(bpp, stride):
                r[i] = (r[i] + r[i - bpp]) & 255
        elif f == 2:
            r = bytearray([(a + b) & 255 for a, b in zip(r, prev)])
        elif f == 3:
            for i in range(stride):
                r[i] = (r[i] + (((r[i - bpp] if i >= bpp else 0) + prev[i]) >> 1)) & 255
        elif f == 4:
            for i in range(stride):
                a = r[i - bpp] if i >= bpp else 0
                b = prev[i]
                c = prev[i - bpp] if i >= bpp else 0
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                r[i] = (r[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(r)
        prev = r
    if depth == 16:
        rows = [r[0::2] for r in rows]
    elif depth < 8:
        m, k = (1 << depth) - 1, 8 // depth
        rows = [bytearray([(b >> (8 - depth * (j + 1))) & m for b in r for j in range(k)][:w]) for r in rows]
        if ct == 0:
            rows = [bytearray([v * 255 // m for v in r]) for r in rows]
    px = b"".join(bytes(r) for r in rows)
    out = bytearray(b"\xff" * (w * h * 4))
    if ct == 3:
        if not pal:
            raise Problem("%s is damaged: save it again" % name)
        p = pal + b"\0" * (768 - len(pal))
        for c in range(3):
            out[c::4] = px.translate(p[c::3][:256])
        if trns:
            out[3::4] = px.translate(trns + b"\xff" * (256 - len(trns)))
    elif ct in (0, 4):
        for c in range(3):
            out[c::4] = px[0::n]
        if ct == 4:
            out[3::4] = px[1::2]
    else:
        for c in range(n):
            out[c::4] = px[c::n]
    return bytes(out), w, h


def picture_dds(png, t, name):
    """The .dds of a PNG for texture t; a picture 2, 4, ... times as large is made smaller."""
    rgba, w, h = png_read(png, name)
    while w > t.w and h > t.h and w % 2 == 0 and h % 2 == 0:
        rgba, w, h = halve(rgba, w, h)
    if (w, h) != (t.w, t.h):
        raise Problem("%s must be %dx%d (or 2 or 4 times that)" % (name, t.w, t.h))
    return dds_file(rgba, t)


def test_pattern(w, h):
    """A picture no game has: coloured squares, white lines, a red top edge and a green left edge."""
    n = max(4, min(w, h) // 8)
    edge = max(2, n // 8)
    colours = [(230, 60, 60), (60, 160, 230), (250, 200, 50), (90, 200, 110), (170, 90, 210), (240, 140, 50)]
    out = bytearray()
    for y in range(h):
        row = bytearray()
        for x in range(w):
            if y < 2 * edge:
                c = (255, 0, 0)
            elif x < 2 * edge:
                c = (0, 255, 0)
            elif x % n < edge or y % n < edge:
                c = (255, 255, 255)
            else:
                c = colours[(x // n + 2 * (y // n)) % 6]
            row += bytes(c) + b"\xff"
        out += row
    return bytes(out)


# ---- the rules ------------------------------------------------------------------------

MOD_EXT = {"json", "xpps", "xpp", "dds", "bin", "png", "jpg", "jpeg", "txt", "md", "lua"}
PROGRAM = set("""exe dll bat cmd ps1 psm1 psd1 ps1xml vbs vbe vb js jse wsf wsh ws msi msp mst scr com pif cpl hta lnk url scf inf reg
chm msc py pyw pyc pyo pyd pyz jar class sys drv ocx efi xll gadget application appx appxbundle msix msixbundle sh so dylib elf apk app""".split())
KNOWN_KEYS = {"game", "name", "author", "version", "description", "image", "live", "dev", "scripts", "karma_levels", "dark_bolts", "patch_for"}
MAX_FILE, MAX_TOTAL, MAX_ENTRIES, MAX_JSON, MAX_SCRIPT = 512 << 20, 2 << 30, 20000, 1 << 20, 1 << 20
KARMA = ("infamous", "outlaw", "thug", "neutral", "guardian", "champion", "hero")


def ext_of(rel):
    b = rel.rsplit("/", 1)[-1]
    return b.rsplit(".", 1)[1].lower() if "." in b[1:] else ""


def path_problem(rel):
    """Why a path inside a mod cannot be used ("" = it can): the game's safe_rel."""
    if not rel:
        return "an empty name"
    if len(rel) > 240:
        return "a path longer than 240 characters"
    s = rel.replace("\\", "/")
    if s[0] == "/":
        return "an absolute path"
    if s[1:2] == ":":
        return "a drive letter"
    for p in s.split("/"):
        if not p:
            return "an empty folder name"
        if p in (".", ".."):
            return "a \"..\" or \".\" part"
        if len(p) > 160:
            return "a name longer than 160 characters"
        if any(ord(c) < 32 or ord(c) > 126 for c in p):
            return "a letter other than plain English letters, digits and signs"
        if any(c in ":<>\"|?*" for c in p):
            return "a character Windows does not allow in names"
        if p[-1] in ". ":
            return "a name that ends in a dot or a space"
        b = p.split(".")[0].rstrip(" ").upper()
        if b in ("CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$", "CLOCK$") or re.match(r"(COM|LPT)[0-9]$", b):
            return "a name Windows keeps for itself (CON, NUL, COM1, ...)"
    return ""


def read_json(data, name):
    """The object in a mod.json or modular.json; comments and a comma too many are allowed, as in the game."""
    if len(data) > MAX_JSON:
        raise Problem("%s is bigger than 1 MB" % name)
    text = data.decode("utf-8-sig", "replace")
    out, i, in_str = [], 0, False
    while i < len(text):                        # comments become blanks, so line numbers stay right
        c = text[i]
        if in_str:
            if c == "\\":
                out.append(text[i:i + 2]); i += 2; continue
            if c == "\"":
                in_str = False
        elif c == "\"":
            in_str = True
        elif text.startswith("//", i):
            e = text.find("\n", i)
            i = len(text) if e < 0 else e
            continue
        elif text.startswith("/*", i):
            e = text.find("*/", i + 2)
            e = len(text) if e < 0 else e + 2
            out.append("\n" * text.count("\n", i, e)); i = e; continue
        elif c == ",":
            rest = re.match(r"(\s|//[^\n]*|/\*.*?\*/)*[}\]]", text[i + 1:], re.S)
            if rest:
                i += 1; continue
        out.append(c)
        i += 1
    try:
        v = json.loads("".join(out), strict=False)
    except ValueError as e:
        raise Problem("%s is not valid JSON: look near line %d for a missing comma, quote or bracket" % (name, getattr(e, "lineno", 1)))
    if not isinstance(v, dict):
        raise Problem("%s must be one { ... } object" % name)
    return v


def text_of(j, key, fallback=""):
    v = j.get(key)
    return str(v).strip() if isinstance(v, (str, int, float)) and not isinstance(v, bool) else fallback


def yes(j, key):
    v = j.get(key)
    return v is True or (isinstance(v, (int, float)) and not isinstance(v, bool) and v != 0)


def game_problem(j):
    g = text_of(j, "game").lower()
    if not g:
        return "mod.json does not name the game: add the line  \"game\": \"inf2\","
    if g not in ("inf2", "infamous2", "i2"):
        return "mod.json says the mod is for \"%s\": for inFAMOUS 2 it must be  \"game\": \"inf2\"" % g
    return ""


def script_names(j):
    s = j.get("scripts")
    if s is None:
        return []
    if not isinstance(s, list):
        raise Problem("\"scripts\" in mod.json must be a list, like  \"scripts\": [\"scripts/main.lua\"]")
    if len(s) > 64:
        raise Problem("mod.json names more than 64 scripts")
    out = []
    for x in s:
        if not isinstance(x, str):
            raise Problem("\"scripts\" in mod.json must hold file names in quotes, like \"scripts/main.lua\"")
        w = path_problem(x)
        if w:
            raise Problem("mod.json names the script \"%s\": %s. Use a path inside the mod, like scripts/main.lua" % (x, w))
        if not x.lower().endswith(".lua"):
            raise Problem("mod.json names the script %s, which is not a .lua file" % x)
        out.append(x.replace("\\", "/"))
    return out


def script_problem(data):
    if len(data) > MAX_SCRIPT:
        return "is bigger than 1 MB: split it into smaller scripts"
    if data[:1] == b"\x1b":
        return "is compiled Lua, which the game never runs: use the script's own .lua text instead"
    if b"\0" in data:
        return "is not plain text: save it again as UTF-8 text"
    return ""


def dds_problem(name, head, size):
    """Why the game refuses a texture patch ("" = it does not); head: its first 128 bytes."""
    t = parse_tex_name(name)
    if not t:
        return "is not named like an exported texture: keep the name the export gave it, " + NAME_HELP
    if not (1 <= t.w <= 16384 and 1 <= t.h <= 16384 and 1 <= t.mips <= 16):
        return "names a size or mip count no texture has: keep the name the export gave it"
    if len(head) < 128 or head[:4] != b"DDS ":
        return "is not a DDS file: save it as DDS (changing its name is not enough)"
    hh, ww, _, _, mm = struct.unpack_from("<5I", head, 12)
    four = head[84:88].decode("latin-1")
    if (ww, hh, mm, four.upper()) != (t.w, t.h, t.mips, t.fmt):
        shown = "".join(c for c in four if " " < c < "\x7f") or "uncompressed"
        return "holds a %dx%d %s picture with %d mipmaps. Save it as its name says: %dx%d %s with %d mipmaps" % (ww, hh, shown, mm, t.w, t.h, t.fmt, t.mips)
    want = dxt_size(t.w, t.h, t.fmt, t.mips)
    if size - 128 != want:
        return ("is cut short" if size - 128 < want else "has bytes left over") + ": save it again as %s with %d mipmaps" % (t.fmt, t.mips)
    return ""


XP_NAME = re.compile(r"file_(\d+)_([0-9a-f]{8})(?:_offset_([0-9a-f]{8}))?\.bin$", re.I)


class Report:
    def __init__(self):
        self.bad, self.warn, self.good = [], [], []

    def problem(self, s):
        if s not in self.bad:
            self.bad.append(s)

    def note(self, s):
        if s not in self.warn:
            self.warn.append(s)

    def show(self):
        for s in self.bad:
            say("PROBLEM  " + s)
        for s in self.warn:
            say("note     " + s)
        for s in self.good:
            say("ok       " + s)


def check_files(files, read, game, r, folder="the mod"):
    """The rules over a mod's files. files: {path inside the mod: size}; read(path, n=None): its (first n) bytes."""
    low = {p.lower(): p for p in files}
    if "mod.json" not in low:
        r.problem("%s has no mod.json: every mod needs one (\"modkit.py new\" makes it)" % folder)
        return None
    try:
        j = read_json(read(low["mod.json"]), "mod.json")
    except Problem as e:
        r.problem(str(e))
        return None
    w = game_problem(j)
    if w:
        r.problem(w)
        return j
    live, dev = yes(j, "live"), yes(j, "dev")
    for k in j:
        if k not in KNOWN_KEYS:
            r.note("mod.json has \"%s\", which the game does not know (it is ignored)" % k)
    for k in ("name", "author", "version"):
        if not text_of(j, k):
            r.note("mod.json has no \"%s\": the Mods page shows it" % k)
    if dev and not live and not j.get("scripts"):
        r.note("\"dev\": true needs \"live\": true as well: without it, edits show only after a restart")
    if "image" in j:
        im = text_of(j, "image").replace("\\", "/")
        if path_problem(im) or im.lower() not in low:
            r.note("the preview picture \"%s\" is not in the mod: it will not be shown" % im)
        elif ext_of(im) not in ("png", "jpg", "jpeg"):
            r.note("the preview picture must be a .png or .jpg")
        elif files[low[im.lower()]] > 8 << 20:
            r.note("the preview picture is bigger than 8 MB: it will not be shown")

    # scripts
    scripts = []
    try:
        scripts = script_names(j)
    except Problem as e:
        r.problem(str(e))
    for s in scripts:
        if s.lower() not in low:
            r.problem("mod.json names the script %s, but the mod has no such file: add it, or correct the name" % s)
    for p in files:
        if ext_of(p) == "lua":
            w = script_problem(read(p) if files[p] <= MAX_SCRIPT else b" " * (MAX_SCRIPT + 1))
            if w:
                r.problem("%s %s" % (p, w))
            elif p.lower() not in [s.lower() for s in scripts]:
                r.note("%s is not in mod.json's \"scripts\": the game does not start it by itself" % p)

    # options (modular.json): the folders that are used, all options taken together
    options = None
    if "modular.json" in low:
        try:
            m = read_json(read(low["modular.json"]), "modular.json")
            opts = [x for x in m.get("modules") or [] if isinstance(x, dict)]
            for grp in m.get("groups") or []:
                opts += [x for x in (grp.get("options") if isinstance(grp, dict) else None) or [] if isinstance(x, dict)]
            for o in opts:
                options = options or []
                for q in o.get("paths") or []:
                    q = str(q).replace("\\", "/").strip("/").lower()
                    options.append(q)
                    if not any(p == q or p.startswith(q + "/") for p in low):
                        r.problem("modular.json's option \"%s\" names the folder %s, which the mod does not have" % (o.get("name") or o.get("id"), q))
        except Problem as e:
            r.problem(str(e) + " (the game then shows no options)")
    # where the game looks: files/ (else the mod's own folder), and every option's folder
    root = "files/" if any(p.startswith("files/") for p in low) else ""
    levels = []
    k = j.get("karma_levels")
    if isinstance(k, dict):
        for name, d in k.items():
            if name.lower() not in KARMA:
                r.problem("\"karma_levels\" names \"%s\": the levels are %s" % (name, ", ".join(x.capitalize() for x in KARMA)))
                continue
            d = str(d).replace("\\", "/").strip("/").lower()
            levels.append(d + "/files/" if any(p.startswith(d + "/files/") for p in low) else d + "/")
            if not any(p.startswith(levels[-1]) for p in low):
                r.problem("the karma level %s names the folder %s, which the mod does not have" % (name, d))

    tex = whole = chunks = 0
    misfit = {}     # textures this copy of the game does not have: (folder, game file) -> names
    for l, p in sorted(low.items()):
        e, parts = ext_of(p), l.split("/")
        if parts[0] in ("source", "backups") or any(x.startswith(".") for x in parts):
            continue
        inside = None
        for top in [root] + levels + ([q + "/" for q in options] if options else []):
            if l.startswith(top):
                inside = l[len(top):]
        if e not in ("dds", "bin", "xpps"):
            continue
        rest = (inside or "").split("/")
        patch = rest[0] if rest[0] in ("texture_patches", "xpps_patches") else None
        if inside is None:
            r.note("%s is not used: game files go into the mod's files folder" % p)
            continue
        if options is not None and patch is None and e == "xpps" and not any(inside.startswith(q + "/") or l.startswith(q + "/") for q in options):
            r.note("%s is in no option's folder: the game does not use it" % p)
            continue
        target = next((x for x in rest[1:-1] if x.endswith((".xpps", ".xpp"))), None)
        if e == "xpps":
            if patch:
                r.note("%s is inside %s: the game does not use it there" % (p, patch))
                continue
            whole += 1
            if read(p, 4) != b"PACK":
                r.problem("%s is not a game .xpps file" % p)
            if live:
                r.problem("%s: a live mod can only hold texture patches and _offset_ patches, not whole files. Take \"live\" out of mod.json" % p)
            target = rest[-1]
        elif e == "dds":
            if patch != "texture_patches":
                r.note("%s is not used: textures go into files/texture_patches/<game file>.xpps/" % p)
                continue
            if not target:
                r.problem("%s must be in a folder named after the game file it changes, like files/texture_patches/cole_default.xpps/" % p)
                continue
            tex += 1
            w = dds_problem(p.rsplit("/", 1)[-1], read(p, 128), files[p])
            if w:
                r.problem("%s %s" % (p, w))
                continue
            if game:
                t = parse_tex_name(parts[-1])
                try:
                    known = game.textures(target)
                except Problem as x:
                    r.problem("%s: %s" % (p, x))
                    continue
                if t.key not in [q.key for q in known]:
                    misfit.setdefault((p.rsplit("/", 1)[0], target), []).append(parts[-1])
            continue
        else:
            if patch != "xpps_patches":
                r.note("%s is not used: packed-file patches go into files/xpps_patches/<game file>.xpps/" % p)
                continue
            if not target:
                r.problem("%s must be in a folder named after the game file it changes, like files/xpps_patches/zeke.xpps/" % p)
                continue
            chunks += 1
            m = XP_NAME.match(parts[-1])
            if not m:
                r.problem("%s is not named like a packed-file patch (file_12_000a1b00.bin or file_12_000a1b00_offset_00000040.bin)" % p)
            elif live and not m.group(3):
                r.problem("%s: a live mod cannot replace a packed file whole. Use _offset_ patches, or take \"live\" out of mod.json" % p)
        if game and not game.has(target):
            r.problem("%s: the game has no file named %s" % (p, target))
    for (where, target), names in misfit.items():
        r.problem("%s: your copy of %s has no such texture as %s%s. The name is from another version of the game: export the texture again from your own copy"
                  % (where, target, names[0], " (and %d more)" % (len(names) - 1) if len(names) > 1 else ""))
    if not tex + whole + chunks and not scripts and not r.bad:
        r.problem("the mod changes nothing yet: it has no textures, .xpps files or scripts")
    r.good.append("%d texture(s), %d packed-file patch(es), %d whole file(s), %d script(s)" % (tex, chunks, whole, len(scripts)))
    return j


def check_folder(path, game, r):
    if is_link(path):
        r.problem("%s is a link: the game needs the mod's real folder" % path)
        return None
    files = {rel: os.path.getsize(p) for p, rel in walk(path)}

    def read(rel, n=None):
        with open(os.path.join(path, rel), "rb") as f:
            return f.read() if n is None else f.read(n)
    for rel, size in files.items():
        if rel.split("/")[0].lower() == "source" or rel.startswith("."):
            continue
        w = path_problem(rel)
        if w:
            r.problem("%s: its name has %s. Rename it" % (rel.encode("ascii", "replace").decode(), w))
        if ext_of(rel) in PROGRAM:
            r.problem("%s is a program: the game refuses a mod zip with a program in it. Take it out" % rel)
        if size > MAX_FILE:
            r.problem("%s is bigger than 512 MB, the most the game takes" % rel)
    j = check_files(files, read, game, r, "the folder")
    for png, rel, t, dds in sources(path):
        if not os.path.isfile(dds) or os.path.getmtime(dds) < os.path.getmtime(png):
            r.note("source/%s was changed after its texture was made: run  python modkit\\modkit.py build" % rel)
    return j


def check_zip(path, game, r):
    """The in-game installer's rules (zip_check)."""
    try:
        z = zipfile.ZipFile(path)
    except (zipfile.BadZipFile, OSError):
        r.problem("%s is not a zip file" % path)
        return None
    with z:
        infos = z.infolist()
        if len(infos) > MAX_ENTRIES:
            r.problem("it has more than 20,000 entries")
        files, total = {}, 0
        raw = read_file(path) if os.path.getsize(path) < 64 << 20 else b""
        if b"PK\x06\x07" in raw[-65600:]:
            r.problem("it is a ZIP64 archive: zip it again as a normal .zip")
        for i in infos:
            n = getattr(i, "orig_filename", i.filename)
            is_dir = n.endswith(("/", "\\"))
            w = path_problem(n[:-1] if is_dir else n)
            if w:
                r.problem("the entry \"%s\" has %s" % (n.encode("ascii", "replace").decode(), w))
                continue
            if is_dir:
                continue
            rel = n.replace("\\", "/")
            if rel.lower() in (x.lower() for x in files) if len(files) < 2000 else False:
                r.problem("it has two files named %s" % rel)
            files[rel] = i
            total += i.file_size
            if ext_of(rel) in PROGRAM:
                r.problem("it contains a program, not a mod (%s): take it out" % rel)
            if i.flag_bits & 0x41:
                r.problem("it is password-protected: zip it again without a password")
            if i.compress_type not in (0, 8):
                r.problem("%s uses a compression the game does not know: zip it again as a normal .zip (Deflate)" % rel)
            if i.file_size > MAX_FILE:
                r.problem("%s is bigger than 512 MB" % rel)
        dirs = {"/".join(p.lower().split("/")[:k]) for p in files for k in range(1, len(p.split("/")))}
        for p in files:
            if p.lower() in dirs:
                r.problem("it has a file and a folder both named %s" % p)
        if total > MAX_TOTAL:
            r.problem("it unpacks to more than 2 GB")
        if r.bad:
            return None
        mj = [p for p in files if p.rsplit("/", 1)[-1].lower() == "mod.json" and p.count("/") <= 1]
        if not mj:
            r.problem("it has no mod.json at the top or one folder down")
            return None
        if len(mj) > 1:
            r.problem("it holds more than one mod (%s): zip each on its own" % ", ".join(mj))
            return None
        prefix = mj[0][:-len("mod.json")]
        if prefix.startswith("."):
            r.problem("its folder %s starts with a dot: rename it" % prefix[:-1])
        out, left = {}, set()
        for p, i in files.items():
            if not p.lower().startswith(prefix.lower()):
                left.add(p)
            elif ext_of(p) not in MOD_EXT:
                left.add(p)
            else:
                out[p[len(prefix):]] = i
        if left:
            r.note("%d file(s) are not mod files and are left out when it is installed: %s" % (len(left), ", ".join(sorted(left)[:4])))

        def read(rel, n=None):
            try:
                with z.open(out[rel]) as f:
                    return f.read() if n is None else f.read(n)
            except (zipfile.BadZipFile, zlib.error, RuntimeError, NotImplementedError, EOFError):
                r.problem("%s is damaged in the zip: make the zip again" % rel)
                return b""
        return check_files({p: i.file_size for p, i in out.items()}, read, game, r, "the zip")


# ---- a mod being worked on ------------------------------------------------------------

def mods_dir(args):
    return os.path.abspath(args.mods or os.environ.get("PS3_GAME_MODS_DIR") or os.path.join(ROOT, "mods"))


def mod_path(args):
    for p in (args.mod, os.path.join(mods_dir(args), args.mod)):
        if os.path.isdir(p) or (os.path.isfile(p) and p.lower().endswith(".zip")):
            return os.path.abspath(p)
    raise Problem("there is no mod \"%s\" here or in %s" % (args.mod, mods_dir(args)))


def sources(mod):
    """The modder's pictures: (png, its path inside source/, its texture, the .dds it becomes)."""
    out, top = [], os.path.join(mod, "source")
    for p, rel in walk(top):
        parts = rel.split("/")
        if len(parts) != 2 or not parts[0].lower().endswith(".xpps") or not rel.lower().endswith(".png"):
            continue
        t = parse_tex_name(parts[1][:-4] + ".dds")
        if t:
            out.append((p, rel, t, os.path.join(mod, "files", "texture_patches", parts[0], parts[1][:-4] + ".dds")))
        else:
            say("note: source/%s is not named like an exported texture, so it is not used: keep the export's name" % rel)
    return out


def build(mod, done=None, quiet=False):
    """Every changed picture in source/ becomes its .dds. done: {png: time} of a watch, else the .dds's age decides."""
    made = 0
    for png, rel, t, dds in sources(mod):
        when = os.stat(png).st_mtime_ns
        if done is not None and done.get(png) == when:
            continue
        if done is None and os.path.isfile(dds) and os.stat(dds).st_mtime_ns >= when:
            continue
        original = os.path.join(mod, "source", "original", rel)
        data = read_file(png)
        if os.path.isfile(original) and read_file(original) == data:
            say("source/%s is still the game's own picture: change it first" % rel)
            if done is not None:
                done[png] = when
            continue
        t0 = time.time()
        write_file(dds, picture_dds(data, t, "source/" + rel))
        if done is not None:
            done[png] = when
        made += 1
        say("made %s  (%.1f s)" % (os.path.relpath(dds, mod).replace(os.sep, "/"), time.time() - t0))
    return made


def export(mod, game, target, wanted=None):
    """Pictures of a game file's textures into <mod>/source/original/<target>/."""
    d, out = game.read(target), []
    start = u32(d, 40)
    for t in textures_of(d):
        if wanted and not wanted(t):
            continue
        data = d[start + t.off:start + t.off + dxt_size(t.w, t.h, t.fmt, 1)]
        rgba = decode(flip_rows(data, t.w, t.h, t.fmt, 1), t.w, t.h, t.fmt)
        p = os.path.join(mod, "source", "original", target, t.stem + ".png")
        write_file(p, png_write(rgba, t.w, t.h))
        out.append(p)
    return out


# ---- the commands -----------------------------------------------------------------------

def cmd_new(args):
    w = path_problem(args.name)
    if w or "/" in args.name or "\\" in args.name or args.name.startswith("."):
        raise Problem("\"%s\" cannot be a folder name (%s): use plain letters, digits and spaces" % (args.name, w or "no slashes, no dot first"))
    mod = os.path.join(mods_dir(args), args.name)
    if os.path.exists(mod):
        raise Problem("%s is there already: choose another name" % mod)
    game = find_game(args.game, needed=False)
    target, t = None, None
    for p, rel in walk(os.path.join(TEMPLATE, "files")):
        target, t = rel.split("/")[-2], parse_tex_name(rel.split("/")[-1])
    if game:
        known = game.textures(target)
        if t.key not in [q.key for q in known]:      # another version of the game: the same texture sits a little further on
            same = [q for q in known if (q.w, q.h, q.fmt) == (t.w, t.h, t.fmt)]
            if not same:
                raise Problem("your copy of %s has no texture like the template's" % target)
            t = min(same, key=lambda q: abs(q.off - t.off))
    j = read_json(read_file(os.path.join(TEMPLATE, "mod.json")), "the template's mod.json")
    j["name"] = args.name
    if args.author:
        j["author"] = args.author
    pattern = test_pattern(t.w, t.h)
    write_file(os.path.join(mod, "files", "texture_patches", target, t.stem + ".dds"), dds_file(pattern, t))
    png = os.path.join(mod, "source", target, t.stem + ".png")
    write_file(png, png_write(pattern, t.w, t.h))
    dds = os.path.join(mod, "files", "texture_patches", target, t.stem + ".dds")
    os.utime(dds)
    if game:
        export(mod, game, target, lambda q: q.key == t.key)
    write_file(os.path.join(mod, "mod.json"), (json.dumps(j, indent=2) + "\n").encode())     # last: the mod is whole now
    say("Made %s" % mod)
    say("  your picture:        source\\%s\\%s.png  (a test pattern: paint over it)" % (target, t.stem))
    if game:
        say("  the game's picture:  source\\original\\%s\\%s.png" % (target, t.stem))
    else:
        say("  (the game's files were not found, so its own picture is not there: --game names its folder)")
    say("Next: start the game (the pattern is on Cole's arms), then run")
    say("  python modkit\\modkit.py watch \"%s\"" % args.name)
    say("and every time you save the picture, the running game shows it.")


def cmd_files(args):
    names = [n for n in find_game(args.game).names() if (args.part or "").lower() in n]
    for n in names:
        say(n)
    say("%d file(s)" % len(names))


def cmd_textures(args):
    ts = find_game(args.game).textures(args.file)
    for i, t in enumerate(ts, 1):
        say("%4d  %s" % (i, t.stem))
    say("%d texture(s) in %s" % (len(ts), args.file))


def cmd_export(args):
    mod = mod_path(args)
    game = find_game(args.game)
    target = args.file.lower()
    ts = game.textures(target)
    if not ts:
        raise Problem("%s has no textures this tool can read" % target)
    pick = set()
    for x in args.textures:
        if re.match(r"\d+x\d+$", x):
            pick |= {t.key for t in ts if "%dx%d" % (t.w, t.h) == x}
        elif x.isdigit() and 1 <= int(x) <= len(ts):
            pick.add(ts[int(x) - 1].key)
        else:
            hit = {t.key for t in ts if t.stem.startswith(x.lower())}
            if not hit:
                raise Problem("%s has no texture \"%s\": give a number or name from \"modkit.py textures %s\", or a size like 512x512" % (target, x, target))
            pick |= hit
    out = export(mod, game, target, (lambda t: t.key in pick) if pick else None)
    say("%d picture(s) in %s" % (len(out), os.path.join(mod, "source", "original", target)))
    say("To change one, copy it to %s (keep its name), paint on it and save." % os.path.join(mod, "source", target))


def cmd_build(args):
    n = build(mod_path(args))
    say("%d texture(s) made" % n if n else "Nothing to do: every texture is newer than its picture")


def cmd_watch(args):
    mod = mod_path(args)
    build(mod)
    done = {png: os.stat(png).st_mtime_ns for png, _, _, _ in sources(mod)}
    j = read_json(read_file(os.path.join(mod, "mod.json")), "mod.json")
    if not (yes(j, "live") and yes(j, "dev")):
        say("note: mod.json needs \"live\": true and \"dev\": true, else the running game does not show your edits")
    say("Watching %s: save a picture and look at the game. Ctrl+C ends it." % os.path.join(mod, "source"))
    end = time.time() + args.seconds if args.seconds else None
    told = ""
    while end is None or time.time() < end:
        try:
            build(mod, done)
            told = ""
        except (Problem, OSError) as e:     # half saved, or a wrong size: say it once, try again
            if str(e) != told:
                say("not yet: %s" % e)
            told = str(e)
        time.sleep(0.5)


def cmd_check(args):
    p, r = mod_path(args), Report()
    game = None if args.no_game else find_game(args.game, needed=False)
    (check_zip if os.path.isfile(p) else check_folder)(p, game, r)
    r.show()
    if not game:
        say("note     the game's files were not found, so only the mod itself was checked (--game names their folder)")
    say("The game takes it." if not r.bad else "%d problem(s): the game refuses it." % len(r.bad))
    return 1 if r.bad else 0


def cmd_pack(args):
    mod = mod_path(args)
    if not os.path.isdir(mod):
        raise Problem("%s is a zip already" % mod)
    folder = os.path.basename(mod)
    build(mod)
    r = Report()
    j = check_folder(mod, find_game(args.game, needed=False), r)
    if r.bad:
        r.show()
        raise Problem("not packed: correct the problem(s) above first")
    out = os.path.abspath(args.out or os.path.join(os.path.dirname(mod), folder + ".zip"))
    j.pop("dev", None)      # only for the one who makes it: players' games need not watch the files
    left, n, tmp = [], 0, out + ".tmp"
    with zipfile.ZipFile(tmp, "w", zipfile.ZIP_DEFLATED) as z:
        for p, rel in walk(mod):
            top = rel.split("/")[0].lower()
            if top in ("source", "backups") or any(x.startswith(".") for x in rel.split("/")):
                continue
            if ext_of(rel) not in MOD_EXT:
                left.append(rel)
                continue
            if rel.lower() == "mod.json":
                z.writestr(folder + "/mod.json", json.dumps(j, indent=2) + "\n")
            else:
                z.write(p, folder + "/" + rel)
            n += 1
    r = Report()
    check_zip(tmp, None, r)
    if r.bad:
        r.show()
        os.remove(tmp)
        raise Problem("not packed")
    os.replace(tmp, out)
    say("Packed %d file(s), %.1f MB: %s" % (n, os.path.getsize(out) / 1048576.0, out))
    if left:
        say("Left out (not mod files): %s" % ", ".join(left[:6]))
    say("The \"source\" folder stays on your PC: it holds the game's own pictures.")
    say("Players install it with F2 > Mods > Install from a zip.")


def cmd_join(args):
    """Several mods that change the same thing (characters, textures) -> one mod with a drop-down of them."""
    out = os.path.abspath(args.out)
    if os.path.exists(out) and not (args.replace and os.path.isfile(os.path.join(out, "modular.json"))):
        raise Problem("%s is there already: choose another folder%s" % (out, "" if args.replace else ", or add --replace"))
    picks = []
    for x in args.options:
        label, eq, path = x.partition("=")
        if not eq or not label.strip():
            raise Problem("each choice is written  \"Name in the menu=mod folder\", not %s" % x)
        args.mod = path
        mod = mod_path(args)
        if not os.path.isdir(mod):
            raise Problem("%s is a zip: unpack it first" % mod)
        if os.path.isfile(os.path.join(mod, "modular.json")):
            raise Problem("%s has options of its own: join only mods without them" % mod)
        build(mod, quiet=True)
        r = Report()
        j = check_folder(mod, None, r)
        if r.bad:
            r.show()
            raise Problem("%s: correct the problem(s) above first" % mod)
        if script_names(j) or j.get("karma_levels"):
            raise Problem("%s has scripts or karma levels, which a choice cannot switch" % mod)
        picks.append((label.strip(), mod, j))
    names = [x[0] for x in picks] + ([args.none] if args.none else [])
    if len(names) < 2 or len({x.lower() for x in names}) != len(names):
        raise Problem("a drop-down needs two or more choices with different names")
    first = min(names, key=str.lower)           # the game lists a drop-down by name; its first one is the default
    if args.none and first != args.none:
        raise Problem("the game uses the first name of the alphabet until the player chooses: \"%s\" comes before \"%s\". Rename one"
                      % (first, args.none))

    def ident(x):
        return re.sub(r"[^a-z0-9]+", "-", x.lower()).strip("-") or "choice"
    ids = [ident(x) for x in names]
    if len(set(ids)) != len(ids):
        raise Problem("two choices have nearly the same name: the game needs them apart by letters or digits")
    tmp = out + ".part"
    if os.path.exists(tmp):
        shutil.rmtree(tmp)
    opts, n = [], 0
    if args.none:
        opts.append({"id": ident(args.none), "name": args.none, "paths": []})
    for label, mod, j in picks:
        where = "modules/" + ident(label)
        top = os.path.join(mod, "files")
        top = top if os.path.isdir(top) else mod
        for p, rel in walk(top):
            if rel.split("/")[0].lower() in ("source", "backups") or any(x.startswith(".") for x in rel.split("/")) or ext_of(rel) not in ("dds", "bin", "xpps"):
                continue
            to = os.path.join(tmp, *(where + "/" + rel).split("/"))
            os.makedirs(os.path.dirname(to), exist_ok=True)
            shutil.copyfile(p, to)
            n += 1
        opts.append({"id": ident(label), "name": label, "paths": [where]})
    j = {"game": "inf2", "name": args.name or os.path.basename(out), "author": args.author or text_of(picks[0][2], "author"),
         "version": "1.0"}
    if args.text:
        j["description"] = args.text
    if args.live:
        j["live"] = True
    m = {"groups": [{"id": ident(args.group), "name": args.group, "type": "dropdown", "options": opts}]}
    write_file(os.path.join(tmp, "mod.json"), (json.dumps(j, indent=2) + "\n").encode())
    write_file(os.path.join(tmp, "modular.json"), (json.dumps(m, indent=2) + "\n").encode())
    r = Report()
    check_folder(tmp, find_game(args.game, needed=False), r)
    if r.bad:
        r.show()
        shutil.rmtree(tmp)
        raise Problem("not joined")
    if os.path.exists(out):
        shutil.rmtree(out)
    os.replace(tmp, out)
    say("Joined %d mod(s), %d file(s): %s" % (len(picks), n, out))
    say("F2 > Mods shows \"%s\" with: %s. Until the player chooses, \"%s\" is used." % (args.group, ", ".join(sorted(names, key=str.lower)), first))


def main(argv=None):
    for s in (sys.stdout, sys.stderr):
        try:
            s.reconfigure(errors="replace")
        except (AttributeError, ValueError):
            pass
    both = argparse.ArgumentParser(add_help=False)
    both.add_argument("--game", default=argparse.SUPPRESS, help="the port's \"game\" folder (default: the one beside modkit)")
    both.add_argument("--mods", default=argparse.SUPPRESS, help="the mods folder (default: the one beside modkit)")
    ap = argparse.ArgumentParser(prog="modkit.py", parents=[both], description="Make, check and pack texture mods for the inFAMOUS 2 PC port.")
    sub = ap.add_subparsers(dest="cmd", metavar="command")

    def command(name, fn, text):
        p = sub.add_parser(name, help=text, description=text, parents=[both])
        p.set_defaults(fn=fn)
        return p
    p = command("new", cmd_new, "make a new mod: a test pattern on Cole's arms, ready to paint over")
    p.add_argument("name")
    p.add_argument("--author")
    p = command("watch", cmd_watch, "turn each picture you save into a texture, until Ctrl+C")
    p.add_argument("mod")
    p.add_argument("--seconds", type=float, help=argparse.SUPPRESS)
    p = command("build", cmd_build, "turn the changed pictures into textures, once")
    p.add_argument("mod")
    p = command("check", cmd_check, "look for everything the game would refuse (a mod folder or a zip)")
    p.add_argument("mod")
    p.add_argument("--no-game", action="store_true", help="check the mod alone, without the game's files")
    p = command("pack", cmd_pack, "make the zip that players install")
    p.add_argument("mod")
    p.add_argument("--out", help="the zip to write")
    p = command("join", cmd_join, "make one mod with a drop-down out of several mods (characters, outfits)")
    p.add_argument("out", help="the folder of the new mod")
    p.add_argument("options", nargs="+", help="\"Name in the menu=mod folder\", one for each mod")
    p.add_argument("--group", default="Model", help="the drop-down's name")
    p.add_argument("--none", help="add a choice that changes nothing, like Cole: it must come first in the alphabet")
    p.add_argument("--name", help="the new mod's name")
    p.add_argument("--author")
    p.add_argument("--text", help="its description")
    p.add_argument("--live", action="store_true", help="switch at once, without a restart (only for patches that keep every size)")
    p.add_argument("--replace", action="store_true", help="make it again over the one that is there")
    p = command("files", cmd_files, "list the game's .xpps files")
    p.add_argument("part", nargs="?", help="only names with this in them, like zeke")
    p = command("textures", cmd_textures, "list the textures in one of the game's files")
    p.add_argument("file", help="like cole_default.xpps")
    p = command("export", cmd_export, "save the game's own textures as pictures, to paint on")
    p.add_argument("mod")
    p.add_argument("file", help="like cole_default.xpps")
    p.add_argument("textures", nargs="*", help="numbers or names from \"textures\", or a size like 512x512 (default: all)")
    args = ap.parse_args(argv)
    if not args.cmd:
        ap.print_help()
        return 0
    args.game, args.mods = getattr(args, "game", None), getattr(args, "mods", None)
    try:
        return args.fn(args) or 0
    except Problem as e:
        say(str(e))
        return 1
    except KeyboardInterrupt:
        return 0


if __name__ == "__main__":
    sys.exit(main())
