"""Read inFAMOUS 2's archives (.psarc_s) and PACK files (.xpps). Standard library only, never writes to the game.

Psarc        one archive: names() and read(name)
GameFiles    all archives of a game folder, in the order in which the game's patches win
Pack         one .xpps: chunks, packed files, the pointer locations; build() gives the bytes back
"""
import hashlib
import os
import struct
import zlib


def u32(d, o):
    return struct.unpack_from(">I", d, o)[0]


def u16(d, o):
    return struct.unpack_from(">H", d, o)[0]


def f32(d, o, n=1):
    return struct.unpack_from(">%df" % n, d, o)


class Psarc:
    def __init__(self, path):
        self.path = path
        with open(path, "rb") as f:
            h = f.read(32)
            if h[:4] != b"PSAR" or h[8:12] != b"zlib":
                raise ValueError(path + " is not a zlib PSARC archive")
            toc, esz, n, self.block = struct.unpack(">IIII", h[12:28])
            t = f.read(toc - 32)
        self.entries = []
        for i in range(n):
            e = t[i * esz:(i + 1) * esz]
            self.entries.append((e[:16], u32(e, 16), int.from_bytes(e[20:25], "big"), int.from_bytes(e[25:30], "big")))
        z = t[n * esz:]
        w = 2 if self.block <= 0x10000 else 3 if self.block <= 0x1000000 else 4
        self.zs = [int.from_bytes(z[i:i + w], "big") for i in range(0, len(z) - w + 1, w)]
        self.by_md5 = {e[0]: i for i, e in enumerate(self.entries)}
        self._names = None

    def _read(self, i):
        _, zi, size, off = self.entries[i]
        out = []
        got = 0
        with open(self.path, "rb") as f:
            f.seek(off)
            while got < size:
                c = self.zs[zi]
                zi += 1
                b = f.read(c or self.block)
                want = min(self.block, size - got)
                if c and (len(b) != want or b[:1] == b"\x78"):
                    try:
                        b = zlib.decompress(b)
                    except zlib.error:
                        pass
                out.append(b)
                got += len(b)
                if not b:
                    raise ValueError("the archive ends early")
        return b"".join(out)[:size]

    def names(self):
        if self._names is None:
            self._names = self._read(0).decode("latin-1").replace("\0", "\n").split("\n")
            self._names = [x for x in self._names if x]
        return self._names

    def index(self, name):
        for k in (name, name.upper(), name.lower(), "/" + name, "/" + name.upper()):
            i = self.by_md5.get(hashlib.md5(k.encode("latin-1")).digest())
            if i is not None:
                return i
        return None

    def read(self, name):
        i = self.index(name)
        return None if i is None else self._read(i)


ORDER = ["patch4.psarc_s", "patch3.psarc_s", "patch1.psarc_s", "infamous2.psarc_s", "infamous1.psarc_s"]


class GameFiles:
    """The game's files by name. `root`: the folder that holds dev_hdd0 (or any folder above the archives)."""

    def __init__(self, root):
        found = {}
        for d, sub, fs in os.walk(root):
            sub[:] = [s for s in sub if s.lower() not in ("movies", "gamedata", "savedata")]
            for f in fs:
                if f.lower() in ORDER:
                    found.setdefault(f.lower(), os.path.join(d, f))
        self.arcs = [Psarc(found[n]) for n in ORDER if n in found]
        if not self.arcs:
            raise SystemExit("no .psarc_s archives of inFAMOUS 2 below " + root)

    def names(self):
        s = set()
        for a in self.arcs:
            s.update(n.lstrip("/").lower() for n in a.names())
        return sorted(s)

    def read(self, name):
        for a in self.arcs:
            d = a.read(name)
            if d is not None:
                return d
        raise SystemExit("the game has no file " + name)


def loc_decode(toks):
    out = []
    page = last = 0
    for x in toks:
        if x >= 0xC000:
            page = x & 0x3FFF
        elif x >= 0x8000:
            r = x & 0x3FFF
            out.extend(range(last + 1, last + r + 1))
            last += r
        else:
            last = page << 15 | x
            out.append(last)
    return out


class Pack:
    """A PACK file. `data` is the flat data space (a bytearray: edit it in place); every pointer in it is a
    data-space address. `chunks`: [type, size, off, ?, ?, first file, files]; `files`: [type, size, off, 0]."""

    def __init__(self, d):
        if d[:4] != b"PACK" or len(d) < 48:
            raise ValueError("not a PACK file")
        self.tab, self.dof, n = u32(d, 24), u32(d, 40), u32(d, 44)
        t = self.tab
        nc, nf, nt = u32(d, t + 4), u32(d, t + 12), u32(d, t + 20)
        self.chunks = [list(struct.unpack_from(">7I", d, t + 24 + 28 * i)) for i in range(nc)]
        f0 = t + 24 + 28 * nc
        self.files = [list(struct.unpack_from(">4I", d, f0 + 16 * i)) for i in range(nf)]
        self.trail = [struct.unpack_from(">4I", d, f0 + 16 * nf + 16 * i) for i in range(nt)]
        self.head = bytes(d[:self.dof])
        self.data = bytearray(d[self.dof:self.dof + n])
        self.tail = bytes(d[self.dof + n:])
        self.blocks = []             # (magic, data-space address of the body, size)
        self.ilnk = []               # (kind, [data-space addresses of pointers])
        for c in self.chunks:
            if c[0] == 0xFF02:
                for fi in range(c[5], c[5] + c[6]):
                    self._links(self.files[fi])

    def _links(self, f):
        d = self.data
        p, end = f[2], f[2] + f[1]
        while p + 8 <= end:
            m, n = bytes(d[p:p + 4]), u32(d, p + 4)
            q = p + 8
            self.blocks.append((m.decode("latin-1"), q, n))
            if m == b"ILNK":
                ns = u32(d, q)
                t = q + 4 + 8 * ns
                for k in range(ns):
                    kind, nt = u32(d, q + 4 + 8 * k), u32(d, q + 8 + 8 * k)
                    self.ilnk.append((kind, [4 * x for x in loc_decode(struct.unpack_from(">%dH" % nt, d, t))]))
                    t += 2 * nt
            if m == b"END ":
                break
            p = q + n

    def build(self):
        return self.head + bytes(self.data) + self.tail
