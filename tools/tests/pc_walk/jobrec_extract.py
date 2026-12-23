"""The guest blocks a recorded culling job (210 / 208) read, as a flat file for pc_walk_test.c.

    python -I jobrec_extract.py <out folder> <recording.jrec>...

Out: <name>.blk = u32 count, then per block {u32 address, u32 length, bytes}; the first three are the job's own inputs
(header, plane tree, root stream or entry list). Little-endian numbers, the bytes as the game had them. The recordings
hold game data: they stay on this PC, never in the repository."""
import bisect
import os
import struct
import sys

HDR = struct.Struct("<8s4Ii4I3IQQ6IQQ8I")
EV = struct.Struct("<BBH6I")
LS = 256 * 1024


def be(b, o):
    return struct.unpack_from(">I", b, o)[0]


def blocks(path):
    b = open(path, "rb").read()
    h = HDR.unpack_from(b, 0)
    n_ev, data_len = h[10], h[11]
    ls_at = h[2] + h[3] + 128 * 16
    ls = b[ls_at:ls_at + LS]
    ev_at = ls_at + LS
    data = b[ev_at + n_ev * h[4]:ev_at + n_ev * h[4] + data_len]
    got = []
    for i in range(n_ev):
        t, _st, ch, _a, ea, _c, _d, ln, off = EV.unpack_from(b, ev_at + i * h[4])
        if t == 4 and ln and ch & 0x40:
            got.append((ea, data[off:off + ln]))
    # buffer set 1 (the job's inputs) was in the local store before the job started
    first = []
    table = be(ls, 0x12E0)
    s = be(ls, 0xDF0 + table * 64 + 4)
    if s:
        start, pages, fbi = s >> 24, (s >> 16) & 255, s & 255
        p = ls[0x11B0 + fbi]
        if p != 255:
            e0, _e1 = be(ls, 0xEB0 + (fbi + p) * 8), be(ls, 0xEB0 + (fbi + p) * 8 + 4)
            page = (start + pages * p) & 255
            size = ((e0 >> 8) & 0x3FFF) << 4
            at, dest = ((page + pages) << 10) - size, page << 10
            for o in range(0, size, 8):
                n, ea = be(ls, at + o) & 0x7FFF, be(ls, at + o + 4)
                if n:
                    tl = (dest & ~15) | (ea & 15)
                    first.append((ea, ls[tl:tl + n]))
                    dest = (dest & ~15) + ((n + 15) & ~15)
    return first, got


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    n = 0
    for p in sys.argv[2:]:
        first, got = blocks(p)
        if len(first) != 3:
            continue
        seen = []
        for ea, d in sorted(got):       # (a block read again: once)
            i = bisect.bisect_left(seen, (ea, d))
            if i >= len(seen) or seen[i] != (ea, d):
                seen.append((ea, d))
        with open(os.path.join(out, os.path.basename(p)[:-5] + ".blk"), "wb") as f:
            f.write(struct.pack("<I", 3 + len(seen)))
            for ea, d in first + seen:
                f.write(struct.pack("<II", ea, len(d)) + d)
        n += 1
    print("%d recordings" % n)


main()
