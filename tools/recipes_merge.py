"""Merge the pipeline recipes (pipelines.rcp) of every shader cache on this PC into one cache directory.

    python -I tools/recipes_merge.py --out <cache dir> [inputs ...] [--dry-run] [--no-keep]

<cache dir> is what PS3RECOMP_VK_SHADER_CACHE points at (the game's default is
%LOCALAPPDATA%\\ps3recomp\\shader_cache\\inFAMOUS_2). Inputs are pipelines.rcp files or the directories that hold
them; without any, the tool takes every %LOCALAPPDATA%\\ps3recomp\\shader_cache\\*\\pipelines.rcp and every
<repo>\\work\\shader_cache and <repo>\\wt-proj\\*\\work\\shader_cache it finds.

What it writes: <out>\\pipelines.rcp in the engine's newest recipe format (v3, rsx_vulkan_backend.c /
vk_pipe_async.inc), one record per distinct pipeline -- identity = the engine's vk_pw_hash fields: both shader
keys, the render state without the alpha-test fields and the FP16 flag, the eight layout values and the context.
A pipeline seen in several inputs keeps its newest last-use day; the merged records get the KEEP flag (never aged
out by PS3RECOMP_VK_PIPE_KEEP_DAYS) unless --no-keep. The .spv files a record names are copied from its own cache
into <out> when <out> lacks them; a record whose .spv files exist nowhere is left out (the prewarm could not build
it: "without their shaders").

The shader recipes (shaders.xrc beside each pipelines.rcp: what each pipeline's shader text was made from besides
the game's two programs, for the title-screen shader harvest, vk_pipe_async.inc) are merged the same way into
<out>\\shaders.xrc: one record per distinct set of inputs, the newest last-use day kept; files of another build's
record size than the newest file's are left out.

This only moves files between caches on this PC. Recipes are our render state plus hashes; the .spv files are
translations of the game's shaders made on this PC and are never meant to leave it.
"""
import argparse, glob, os, shutil, struct, sys, time

MAGIC = b"PS3RVKRC"
HEADER = 48
STATE = 136                       # sizeof(rsx_be_render_state): 34 u32 (depth_bounds, 2026-12; 33 before)
# the record (vk_pw_rec) for this state size: vs, fs, state, 8 layout u32, last_run, (pad to 8), ctx, then v2 last_day,
# flags, v3 gvp, gfp. With 133 u32 of state these were 164/196/200/208/212/216/224 and 208/216/232 bytes.
O_VALS = 32 + STATE
O_RUN = O_VALS + 32
O_CTX = (O_RUN + 4 + 7) // 8 * 8
O_DAY, O_FLAGS, O_GVP, O_GFP = O_CTX + 8, O_CTX + 12, O_CTX + 16, O_CTX + 24
REC_V1, REC_V2, REC_V3 = O_DAY, O_GVP, O_GFP + 8
F_KEEP = 1
F_SKIN = 2                        # a GPU-skinning twin's recipe (vk_pipe_async.inc VK_PW_F_SKIN): kept by --ship
F_RAW = 4                         # a draw_raw twin's recipe (VK_PW_F_RAW): kept by --ship, part of the identity
SEED_A = 14695981039346656037
M64 = (1 << 64) - 1


def blob_hash(b):
    """vk_sc_blob_hash (rsx_vulkan_backend.c): eight bytes a step, then the tail byte by byte."""
    n = len(b)
    h = (SEED_A ^ n) & M64
    i = 0
    full = n - n % 8
    for (v,) in struct.iter_unpack("<Q", b[:full]):
        h = ((h ^ v) * 1099511628211) & M64
        h ^= h >> 29
    for c in b[full:]:
        h = ((h ^ c) * 1099511628211) & M64
    h ^= h >> 32
    h = (h * 0xD6E8FEB86659FD93) & M64
    h ^= h >> 32
    return h


def identity(r):
    """The bytes vk_pw_hash reads: vs, fs, the render state with fields 0-3 (alpha test) and 20 (rt_fp16)
    zeroed, nslots..neg, ctx."""
    rs = bytearray(r[32:32 + STATE])
    for f in (0, 1, 2, 3, 20):
        rs[4 * f:4 * f + 4] = b"\0\0\0\0"
    raw = b"RAW" if struct.unpack_from("<I", r, O_FLAGS)[0] & F_RAW else b""   # vk_pw_hash mixes the raw flag in
    return bytes(r[0:32]) + bytes(rs) + bytes(r[O_VALS:O_RUN]) + bytes(r[O_CTX:O_DAY]) + raw


def spv_name(key16):
    a, b = struct.unpack_from("<QQ", key16)
    return "%016x%016x.spv" % (a, b)


def read_rcp(path):
    b = open(path, "rb").read()
    if len(b) < HEADER or b[:8] != MAGIC:
        raise ValueError("not a recipe file")
    ver, rsz, ssz, n, run = struct.unpack_from("<5I", b, 8)
    (h,) = struct.unpack_from("<Q", b, 32)
    if not (1 <= ver <= 3) or rsz not in (REC_V1, REC_V2, REC_V3) or ssz != STATE:
        raise ValueError("version %u / record %u / state %u not known" % (ver, rsz, ssz))
    body = b[HEADER:]
    if len(body) != n * rsz or blob_hash(body) != h:
        raise ValueError("damaged")
    today = int(time.time() // 86400)
    out = []
    for i in range(n):
        r = bytearray(REC_V3)
        r[:rsz] = body[i * rsz:(i + 1) * rsz]
        last_day = struct.unpack_from("<I", r, O_DAY)[0]
        if not last_day:
            struct.pack_into("<I", r, O_DAY, today)
        out.append(r)
    return ver, run, out


XR_MAGIC, XR_HEADER = b"PS3RVKXR", 40


def read_xrc(path):
    """(blob size, {blob: [vs+fs keys, last_day, key_ok]}) of a shaders.xrc (vk_xr_load)."""
    b = open(path, "rb").read()
    if len(b) < XR_HEADER or b[:8] != XR_MAGIC:
        raise ValueError("not a shader recipe file")
    ver, bsz, n = struct.unpack_from("<3I", b, 8)
    (h,) = struct.unpack_from("<Q", b, 24)
    rsz = 40 + bsz
    body = b[XR_HEADER:]
    if ver != 1 or not bsz or bsz > 4096:
        raise ValueError("version %u / blob %u not known" % (ver, bsz))
    if len(body) != n * rsz or blob_hash(body) != h:
        raise ValueError("damaged")
    out = {}
    for i in range(n):
        r = body[i * rsz:(i + 1) * rsz]
        day, ok = struct.unpack_from("<II", r, 32)
        out[r[40:]] = [r[:32], day, ok]
    return bsz, out


def merge_xrc(dirs, out_dir, ship, dry_run):
    files = [os.path.join(d, "shaders.xrc") for d in dirs]
    files = [f for f in dict.fromkeys(files) if os.path.isfile(f)]
    if not files:
        print("shader recipes: no shaders.xrc beside the inputs"); return
    read = []
    for f in files:
        try:
            read.append((os.path.getmtime(f), f) + read_xrc(f))
        except (OSError, ValueError) as e:
            print("  skip %s: %s" % (f, e))
    if not read:
        return
    bsz = max(read)[2]                        # the newest file's build
    merged = {}
    for _, f, b, recs in read:
        if b != bsz:
            print("  skip %s: records of another build (%u bytes, not %u)" % (f, b, bsz)); continue
        new = 0
        for blob, v in recs.items():
            o = merged.get(blob)
            if o is None:
                merged[blob] = list(v); new += 1
            elif v[1] > o[1]:
                merged[blob] = list(v)
        print("  %s: %u shader recipes, %u new" % (f, len(recs), new))
    body = b"".join(v[0] + struct.pack("<II", 0 if ship else v[1], v[2]) + blob for blob, v in merged.items())
    print("merged: %u shader recipes (%u bytes each)" % (len(merged), bsz))
    if dry_run:
        return
    head = bytearray(XR_HEADER)
    head[:8] = XR_MAGIC
    struct.pack_into("<3I", head, 8, 1, bsz, len(merged))
    struct.pack_into("<Q", head, 24, blob_hash(body))
    os.makedirs(out_dir, exist_ok=True)
    out = os.path.join(out_dir, "shaders.xrc")
    with open(out + ".tmp", "wb") as f:
        f.write(head); f.write(body)
    os.replace(out + ".tmp", out)
    print("wrote", out)


def default_inputs(repo):
    found = glob.glob(os.path.join(os.environ.get("LOCALAPPDATA", ""), "ps3recomp", "shader_cache", "*",
                                   "pipelines.rcp"))
    found += glob.glob(os.path.join(repo, "work", "shader_cache", "pipelines.rcp"))
    found += glob.glob(os.path.join(repo, "wt-proj", "*", "work", "shader_cache", "pipelines.rcp"))
    return found


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True, help="the cache directory to write into")
    ap.add_argument("inputs", nargs="*")
    ap.add_argument("--dry-run", action="store_true")
    ap.add_argument("--no-keep", action="store_true", help="merged recipes age like any other")
    ap.add_argument("--ship", action="store_true",
                    help="the list shipped with the port (assets/pipelines): no .spv copied (a record still needs its "
                         ".spv in some cache here), no KEEP flag, context / run / day zeroed (the engine moves each "
                         "record to the player's device context), one record per pipeline")
    ap.add_argument("--ship-add", action="store_true",
                    help="with --ship: keep every record the shipped list (--out) already holds (its .spv are not "
                         "looked for) and add the inputs' new ones, the shader recipes likewise")
    a = ap.parse_args()
    repo = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    parts = repo.split(os.sep)
    if "wt-proj" in parts:                    # run from a worktree: the main checkout holds wt-proj
        repo = os.sep.join(parts[:parts.index("wt-proj")])
    paths = []
    for p in (a.inputs or default_inputs(repo)):
        p = os.path.join(p, "pipelines.rcp") if os.path.isdir(p) else p
        if os.path.isfile(p):
            paths.append(os.path.abspath(p))
    out_dir = os.path.abspath(a.out)
    out_rcp = os.path.join(out_dir, "pipelines.rcp")
    if os.path.isfile(out_rcp) and out_rcp not in paths and (not a.ship or a.ship_add):
        paths.insert(0, out_rcp)              # what the target already holds is kept
    if not paths:
        print("no recipe files found"); return 1
    merged = {}                               # identity -> [record, source dir]
    run_max = 0
    for p in paths:
        try:
            ver, run, recs = read_rcp(p)
        except (OSError, ValueError) as e:
            print("  skip %s: %s" % (p, e)); continue
        run_max = max(run_max, run)
        new = 0
        for r in recs:
            k = identity(r)
            o = merged.get(k)
            if o is None:
                merged[k] = [r, os.path.dirname(p)]; new += 1; continue
            od, nd = struct.unpack_from("<I", o[0], O_DAY)[0], struct.unpack_from("<I", r, O_DAY)[0]
            if nd > od:
                struct.pack_into("<I", o[0], O_DAY, nd)
            if not struct.unpack_from("<Q", o[0], O_GVP)[0] and struct.unpack_from("<Q", r, O_GVP)[0]:
                o[0][O_GVP:O_GFP + 8] = r[O_GVP:O_GFP + 8]   # the guest program hashes, from a v3 record
        print("  %s: v%u, %u recipes, %u new" % (p, ver, len(recs), new))
    kept, dropped, copied = [], 0, 0
    for r, src in merged.values():
        names = [spv_name(r[0:16]), spv_name(r[16:32])]
        ok = True
        for nm in names:
            if os.path.isfile(os.path.join(out_dir, nm)):
                continue
            if a.ship_add and os.path.abspath(src) == out_dir:
                continue                      # already shipped: kept as it is
            s = os.path.join(src, nm)
            if not os.path.isfile(s):
                ok = False; break
            if a.ship:
                continue
            if not a.dry_run:
                os.makedirs(out_dir, exist_ok=True)
                shutil.copyfile(s, os.path.join(out_dir, nm))
            copied += 1
        if not ok:
            dropped += 1; continue
        if a.ship:
            r = bytearray(r)
            r[O_CTX:O_DAY] = bytes(8)                     # ctx
            struct.pack_into("<I", r, O_RUN, 0)            # last_run
            fl = struct.unpack_from("<I", r, O_FLAGS)[0] & (F_SKIN | F_RAW)
            struct.pack_into("<II", r, O_DAY, 0, fl)       # last_day, flags (a skinning twin's flag stays)
        elif not a.no_keep:
            struct.pack_into("<I", r, O_FLAGS, struct.unpack_from("<I", r, O_FLAGS)[0] | F_KEEP)
        kept.append(bytes(r))
    if a.ship:
        seen, uniq = set(), []
        for r in kept:
            k = identity(r)
            if k not in seen:
                seen.add(k); uniq.append(r)
        kept = uniq
    ctxs = {}
    for r in kept:
        ctxs[r[O_CTX:O_DAY]] = ctxs.get(r[O_CTX:O_DAY], 0) + 1
    with_prog = sum(1 for r in kept if struct.unpack_from("<Q", r, O_GFP)[0])
    print("merged: %u recipes (%u contexts: %s), %u with guest program hashes; %u left out (no .spv anywhere); "
          ".spv copied %u" % (len(kept), len(ctxs), ", ".join(str(v) for v in sorted(ctxs.values(), reverse=True)),
                               with_prog, dropped, copied))
    xdirs = [os.path.dirname(p) for p in paths]
    if (not a.ship or a.ship_add) and out_dir not in xdirs:
        xdirs.insert(0, out_dir)              # what the target already holds is kept
    if a.dry_run:
        merge_xrc(xdirs, out_dir, a.ship, True)
        print("dry run: nothing written"); return 0
    body = b"".join(kept)
    head = bytearray(HEADER)
    head[:8] = MAGIC
    struct.pack_into("<5I", head, 8, 3, REC_V3, STATE, len(kept), run_max)
    struct.pack_into("<Q", head, 32, blob_hash(body))
    os.makedirs(out_dir, exist_ok=True)
    tmp = out_rcp + ".tmp"
    with open(tmp, "wb") as f:
        f.write(head); f.write(body)
    os.replace(tmp, out_rcp)
    print("wrote", out_rcp)
    merge_xrc(xdirs, out_dir, a.ship, False)
    return 0


if __name__ == "__main__":
    sys.exit(main())
