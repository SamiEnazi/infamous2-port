"""Static PGO: compiler guidance for the game module read from the game's own code. No training run, no game run.

    python -I tools/static_pgo.py apply [--port work/port] [--elf work/EBOOT.elf]
    python -I tools/static_pgo.py score --profdata work/pgo/<trained>-mod.profdata [--port work/port] [--top 600]

`apply` (the lift runs it after ppu_lifter.py, tools/rebuild_win.py step_ppu, only with PORT_STATIC_PGO=1: measured equal to no PGO) does two things,
both decided from the game's code alone, the same on every PC:

1. Branch hints. The PS3 compiler wrote its "this branch is likely / unlikely" guesses into the EBOOT's conditional
   branches (the PowerPC `at` bits of a bc's BO field; Sony's toolchain sets them from the developers' expect hints
   and for its lock and retry loops). Each lifted `if (...) goto loc_X;` is matched to its bc (the k-th branch to X at
   or after the function's start), its condition is checked against the bc's BO/BI, and a hinted one becomes
   `if (__builtin_expect(!!(...), 1|0)) goto loc_X;`. About 2% of the EBOOT's conditional branches carry a hint.
2. Loop-hot call sites. recompiled/static_pgo.json names compile flags that tools/build_module.py adds to the lifted
   code (not with a trained profile): a call inside the game's loops (by the compiler's own static block frequencies,
   from the lifted loop structure and the hints above) is inlined with clang's -O3 budget
   (-locally-hot-callsite-threshold=525) while the rest of the -O2 build stays as it is.

What it does NOT do, and why (work/maps/static-pgo/DESIGN.md): name hot or cold functions. Nothing in the binary says
which functions the game runs most: the best static guess found (loops x vector/float work x fan-in) shares 12% of
its top 500 functions with a trained profile's top 500 (random: 2%). A profile built on that would mislead the
compiler more than it helps.

`score` (a developer check, never part of a build) compares the static guidance with a trained profile: how often a
hinted branch goes the hinted way, how much of the trained branch weight the hints cover, and how well a static
function ranking matches the trained hot functions. It compiles the trained profile's hottest lifted functions with
the profile (clang -print-after=pgo-instr-use) to read each branch's trained probability.
"""
import argparse
import bisect
import collections
import glob
import json
import os
import re
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CODE_END = 0x742E18          # the EBOOT's code end (rebuild_win.py passes the same to ppu_lifter.py)
VERSION = 1
# clang's -O3 rule for a call the static block frequencies call hot (>= 60x its function's entry); -O2 has it off
INLINE_FLAGS = ["-mllvm", "-locally-hot-callsite-threshold=525"]

FN = re.compile(r"^void (func_[0-9A-F]{8})(?:_lifted)?\(ppu_context\* ctx\) \{(.*)$")
IFGOTO = re.compile(r"^(\s*)if \((.*)\) goto (loc_[0-9A-F]{8});(.*)$")
CRBIT = re.compile(r"^\(*(!?)\(*cr([0-7]) >> ([0-3])\) & 1\)+$")


# ---- the EBOOT ----------------------------------------------------------------------------------------------------
def elf_segments(path):
    elf = open(path, "rb").read()
    if elf[:4] != b"\x7fELF" or elf[4] != 2:
        raise SystemExit(f"static_pgo: {path} is not a 64-bit ELF")
    phoff = struct.unpack_from(">Q", elf, 0x20)[0]
    phnum = struct.unpack_from(">H", elf, 0x38)[0]
    segs = []
    for i in range(phnum):
        t, fl, off, va, pa, fs, ms, al = struct.unpack_from(">IIQQQQQQ", elf, phoff + i * 56)
        if t == 1 and fs:
            segs.append((va, off, fs))
    return elf, segs


def conditional_branches(elf, segs):
    """{target: [(address, BO, BI), ...] ascending} for every relative bc (no AA, no LK) in the code"""
    va, off, fs = min(segs)
    out = collections.defaultdict(list)
    end = min(CODE_END, va + fs)
    for a in range(va, end, 4):
        w = struct.unpack_from(">I", elf, off + a - va)[0]
        if w >> 26 == 16 and not w & 3:
            bd = w & 0xFFFC
            if bd & 0x8000:
                bd -= 0x10000
            out[a + bd].append((a, (w >> 21) & 31, (w >> 16) & 31))
    return out


def hint_of(bo):
    """1 = the compiler marked the branch likely taken, 0 = unlikely, None = no hint"""
    if bo & 0x14 == 0x04:            # CR test only: BO = 001at / 011at
        at = bo & 3
    elif bo & 0x14 == 0x10:          # CTR only: BO = 1a00t / 1a01t
        at = ((bo >> 3) & 1) << 1 | (bo & 1)
    else:
        return None
    return {3: 1, 2: 0}.get(at)


def condition_fits(cond, bo, bi):
    """the lifted condition is the one this bc tests (else the match is wrong and the hint is not used)"""
    c = cond.strip()
    ctr = "--ctr" in c
    if ctr != (not bo & 0x04):
        return False
    if bo & 0x10:                    # no CR test
        return "cr" not in c.replace("--ctr", "").replace("ctr", "")
    if ctr:                          # combined forms (bdnzt etc.): leave them alone
        return False
    m = CRBIT.match(c)
    if not m:
        return False
    neg, field, shift = m.group(1) == "!", int(m.group(2)), int(m.group(3))
    return bi == 4 * field + (3 - shift) and neg == (not bo & 0x08)


# ---- apply --------------------------------------------------------------------------------------------------------
def apply(port, elf_path, quiet=False):
    rec = os.path.join(port, "recompiled")
    chunks = sorted(glob.glob(os.path.join(rec, "ppu_recomp_*.cpp")))
    if not chunks:
        raise SystemExit(f"static_pgo: no lifted code in {rec}")
    elf, segs = elf_segments(elf_path)
    bcs = conditional_branches(elf, segs)
    st = collections.Counter()
    for path in chunks:
        with open(path, encoding="utf-8", errors="surrogateescape", newline="") as f:
            lines = f.read().split("\n")
        start, seen, changed = None, None, False
        for i, line in enumerate(lines):
            c0 = line[:1]
            if c0 == "v" and line.startswith("void func_"):
                m = FN.match(line)
                if m and not m.group(2).rstrip().endswith("}"):     # (a one-line hook wrapper is not a body)
                    start, seen = int(m.group(1)[5:], 16), collections.Counter()
                continue
            if c0 == "}":
                start = None
                continue
            if start is None or "goto loc_" not in line or not line.lstrip().startswith("if"):
                continue
            m = IFGOTO.match(line)
            if not m:
                continue
            tgt = int(m.group(3)[4:], 16)
            if tgt >= CODE_END:           # a leaf lifted inline at its call site (its own labels)
                continue
            k = seen[tgt]
            seen[tgt] += 1
            cond = m.group(2)
            if "__builtin_expect" in cond:
                st["already"] += 1
                continue
            lst = bcs.get(tgt)
            if not lst:
                st["no_bc"] += 1
                continue
            j = bisect.bisect_left(lst, (start, -1, -1)) + k
            if j >= len(lst):
                st["no_bc"] += 1
                continue
            addr, bo, bi = lst[j]
            st["branches"] += 1
            h = hint_of(bo)
            if h is None:
                continue
            if not condition_fits(cond, bo, bi):
                st["hint_unmatched"] += 1
                continue
            lines[i] = f"{m.group(1)}if (__builtin_expect(!!({cond}), {h})) goto {m.group(3)};{m.group(4)}"
            st["likely" if h else "unlikely"] += 1
            changed = True
        if changed:   # (whole files: a stopped run leaves each chunk either plain or annotated)
            with open(path + ".tmp", "w", encoding="utf-8", errors="surrogateescape", newline="") as f:
                f.write("\n".join(lines))
            os.replace(path + ".tmp", path)
    info = {"version": VERSION, "elf": os.path.basename(elf_path), "conditional_gotos": st["branches"],
            "hinted_likely": st["likely"], "hinted_unlikely": st["unlikely"],
            "hint_condition_mismatch": st["hint_unmatched"], "unmatched_gotos": st["no_bc"],
            "already_annotated": st["already"], "compile_flags": INLINE_FLAGS}
    with open(os.path.join(rec, "static_pgo.json"), "w", encoding="utf-8") as f:
        json.dump(info, f, indent=1)
    if not quiet:
        print(f"  static PGO: {st['likely'] + st['unlikely']} of {st['branches']} lifted conditional branches carry the "
              f"PS3 compiler's hint ({st['likely']} likely, {st['unlikely']} unlikely); "
              f"{st['hint_unmatched']} hinted ones left out (condition did not match), "
              f"{st['no_bc']} gotos without their branch; loop-hot call sites: {' '.join(INLINE_FLAGS)}", flush=True)
    return info


def compile_flags(port):
    """the flags a lift with static guidance asks for (tools/build_module.py); [] when the lift has none"""
    p = os.path.join(port, "recompiled", "static_pgo.json")
    try:
        with open(p, encoding="utf-8") as f:
            info = json.load(f)
    except (OSError, ValueError):
        return []
    fl = info.get("compile_flags") or []
    return [x for x in fl if isinstance(x, str)]


# ---- score (developer check) --------------------------------------------------------------------------------------
def read_proftext(path):
    out = {}
    with open(path, encoding="utf-8", errors="replace") as f:
        lines = f.read().split("\n")
    i = 0
    while i < len(lines):
        if lines[i] and lines[i][0] not in "#:" and i + 1 < len(lines) and lines[i + 1].startswith("# Func Hash"):
            n = int(lines[i + 4])
            out[lines[i]] = [int(x) for x in lines[i + 6:i + 6 + n]]
            i += 6 + n
        else:
            i += 1
    return out


def parse_lift(rec):
    """{func: {file, line, end, labels, br[(line, target, cond)], calls[(line, callee)], icalls, n}}"""
    callre = re.compile(r"\b(func_[0-9A-F]{8})\(ctx\)|PPU_TAIL\((func_[0-9A-F]{8})\)")
    lblre = re.compile(r"^(loc_[0-9A-F]{8}):")
    funcs = {}
    for p in sorted(glob.glob(os.path.join(rec, "ppu_recomp_*.cpp"))):
        cur = None
        with open(p, encoding="utf-8", errors="replace") as f:
            for ln, line in enumerate(f, 1):
                c0 = line[:1]
                if c0 == "v" and line.startswith("void func_"):
                    m = FN.match(line)
                    if m and not m.group(2).rstrip().endswith("}"):
                        cur = {"file": os.path.basename(p), "line": ln, "labels": {}, "br": [], "calls": [], "icalls": 0, "n": 0}
                        funcs[m.group(1)] = cur
                    continue
                if cur is None:
                    continue
                if c0 == "}":
                    cur["end"] = ln
                    cur = None
                    continue
                if c0 == "l":
                    m = lblre.match(line)
                    if m:
                        cur["labels"][m.group(1)] = ln
                    continue
                cur["n"] += 1
                if "goto loc_" in line:
                    for m in re.finditer(r"goto (loc_[0-9A-F]{8});", line):
                        cur["br"].append((ln, m.group(1), line.lstrip().startswith("if")))
                if "func_" in line:
                    for m in callre.finditer(line):
                        cur["calls"].append((ln, m.group(1) or m.group(2)))
                if "ppu_icall_inl(" in line or "ps3_indirect_call" in line:
                    cur["icalls"] += 1
    return funcs


def trained_branches(port, profdata, funcs, sel, work, llvm_bin):
    """{(file, line, target): (p_taken, weight)}: the trained profile's branch weights of the selected functions"""
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import build_module as bm

    class A:
        lift_opt, spu_arch, no_direct, msvc_env, xdata, kit = "/clang:-O2;/arch:AVX2;/GS-", "", False, False, None, "x"
        pgo = "use:" + profdata
    flags = bm.win_flags("ppu", port, os.path.join(ROOT, "engine"), A)
    flags += ["/clang:-gline-tables-only", "/clang:-fno-discard-value-names", "-mllvm", "-print-after=pgo-instr-use",
              "-mllvm", "-print-module-scope"]
    rec = os.path.join(port, "recompiled")
    byfile = collections.defaultdict(set)
    for n in sel:
        byfile[funcs[n]["file"]].add(n)
    os.makedirs(work, exist_ok=True)
    br = re.compile(r'^\s*br i1 [^,]+, label %("[^"]+"|[\w.$?@]+), label %("[^"]+"|[\w.$?@]+), !dbg !(\d+)(?:, !prof !(\d+))?')
    loc = re.compile(r'^!(\d+) = (?:distinct )?!DILocation\(line: (\d+),[^)]*?(inlinedAt: !\d+)?\)')
    bw = re.compile(r'^!(\d+) = !\{!"branch_weights"(?:, !"expected")?, i32 (\d+), i32 (\d+)\}')
    blk = re.compile(r'^("[^"]+"|[\w.$?@]+):')
    key = {}
    for fn, names in sorted(byfile.items()):
        lines = open(os.path.join(rec, fn), encoding="utf-8", errors="replace").read().split("\n")
        keep = [True] * len(lines)
        for n, f in funcs.items():      # only the selected bodies (same line numbers): a fast compile
            if f["file"] == fn and n not in names and "end" in f:
                for i in range(f["line"] - 1, f["end"]):
                    keep[i] = False
        for i, l in enumerate(lines):
            if l.startswith("void func_") and l.rstrip().endswith("}") and l[5:18] not in names:
                keep[i] = False
        src = os.path.join(work, fn)
        with open(src, "w", encoding="utf-8") as f:
            f.write("\n".join(l if k else "" for l, k in zip(lines, keep)))
        p = subprocess.run([os.path.join(llvm_bin, "clang-cl.exe")] + flags + ["/c", "/Fo" + src + ".obj", src],
                           capture_output=True, text=True, errors="replace")
        print(f"  {fn}: {len(names)} function(s), clang exit {p.returncode}", flush=True)
        locs, bws, brs, ub, cur = {}, {}, [], {}, None
        for line in p.stderr.split("\n"):
            if line.startswith("!"):
                m = loc.match(line)
                if m:
                    locs[m.group(1)] = (int(m.group(2)), bool(m.group(3)))
                    continue
                m = bw.match(line)
                if m:
                    bws[m.group(1)] = (int(m.group(2)), int(m.group(3)))
                continue
            if not line.startswith(" "):
                m = blk.match(line)
                if m:
                    cur = m.group(1).strip('"')
                continue
            if line.startswith("  br label %"):
                ub[cur] = line.split("%", 1)[1].split(",")[0].strip().strip('"')
            if "br i1" in line:
                m = br.match(line)
                if m:
                    brs.append(m.groups())

        def res(x):
            x = x.strip('"')
            for _ in range(4):
                if x.startswith("loc_") or x not in ub:
                    break
                x = ub[x]
            return x
        for t, f_, dbg, prof in brs:
            if dbg not in locs or locs[dbg][1] or not prof or prof not in bws:
                continue
            ln = locs[dbg][0]
            a, b = bws[prof]
            s = lines[ln - 1] if ln - 1 < len(lines) else ""
            m = re.search(r"goto (loc_[0-9A-F]{8});", s)
            if not (a + b) or not m or not s.lstrip().startswith("if"):
                continue
            t, f_ = res(t), res(f_)
            if t.startswith(m.group(1)):
                pt = a / (a + b)
            elif f_.startswith(m.group(1)):
                pt = b / (a + b)
            else:
                continue
            key[(fn, ln, m.group(1))] = (pt, a + b)
    return key


def score(port, profdata, elf_path, top, work):
    llvm_bin = os.path.join(os.environ.get("PORT_LLVM") or r"C:\Program Files\LLVM", "bin")
    text = os.path.join(work, os.path.basename(profdata) + ".proftext")
    os.makedirs(work, exist_ok=True)
    subprocess.run([os.path.join(llvm_bin, "llvm-profdata.exe"), "merge", "--text", "-o", text, profdata], check=True)
    prof = read_proftext(text)
    rec = os.path.join(port, "recompiled")
    funcs = parse_lift(rec)
    hot = {k[1:14]: max(v) if v else 0 for k, v in prof.items() if k.startswith("?func_")}
    names = [n for n in funcs if n in hot]
    out = []
    say = lambda s="": (print(s), out.append(s))
    # 1. functions: the best static ranking found vs the trained one
    elf, segs = elf_segments(elf_path)
    va, off, _ = min(segs)
    starts = sorted(int(n[5:13], 16) for n in funcs)
    effort = {}
    for i, s in enumerate(starts):
        e = min(starts[i + 1] if i + 1 < len(starts) else CODE_END, s + 0x4000)
        c = 0
        for a in range(s, e, 4):
            op = struct.unpack_from(">I", elf, off + a - va)[0] >> 26
            c += op == 4 or op in (48, 50, 52, 54, 59, 63)
        effort["func_%08X" % s] = c
    callers = collections.Counter(t for f in funcs.values() for _, t in f["calls"])
    loops = {n: sum(1 for ln, t, c in f["br"] if f["labels"].get(t, 1 << 60) < ln) for n, f in funcs.items()}
    est = {n: (effort.get(n, 0) + 1) * (1 + loops[n]) * (1 + min(callers[n], 20)) for n in funcs}
    T = sum(hot[n] for n in names) or 1
    ks = sorted(names, key=lambda n: -hot[n])
    es = sorted(names, key=lambda n: -est[n])
    say(f"functions: {len(names)} lifted, {sum(1 for n in names if hot[n])} ran in the trained profile")
    for N in (100, 500, 2000, 5000):
        kset, eset = set(ks[:N]), set(es[:N])
        say(f"  top {N}: static ranking shares {100 * len(kset & eset) / N:.0f}% of the trained top {N} "
            f"(random {100 * N / len(names):.0f}%); its top {N} hold {100 * sum(hot[n] for n in eset) / T:.0f}% of the "
            f"trained weight (the trained top {N}: {100 * sum(hot[n] for n in kset) / T:.0f}%)")
    # 2. branches: the PS3 compiler's hints and the fall-through rule vs the trained directions
    sel = ks[:top]
    key = trained_branches(port, profdata, funcs, sel, os.path.join(work, "ir"), llvm_bin)
    bcs = conditional_branches(elf, segs)
    rows = []
    for n in sel:
        f = funcs[n]
        S, seen = int(n[5:13], 16), collections.Counter()
        for ln, t, cond in f["br"]:
            T_ = int(t[4:], 16)
            if not cond or T_ >= CODE_END:
                continue
            k = seen[T_]
            seen[T_] += 1
            lst = bcs.get(T_) or []
            j = bisect.bisect_left(lst, (S, -1, -1)) + k
            if j >= len(lst) or (f["file"], ln, t) not in key:
                continue
            addr, bo, bi = lst[j]
            pt, w = key[(f["file"], ln, t)]
            kind = "loop counter" if not bo & 4 else ("backward" if T_ <= addr else "forward")
            rows.append((kind, hint_of(bo), pt, w))
    W = sum(r[3] for r in rows) or 1
    say(f"branches: {len(rows)} conditional branches of the trained top {top} functions read back from the profile")
    for kind in ("forward", "backward", "loop counter"):
        for h in (1, 0, None):
            g = [r for r in rows if r[0] == kind and r[1] == h]
            if not g:
                continue
            gw = sum(r[3] for r in g) or 1
            hit = sum(r[3] for r in g if (r[2] > 0.5) == (h == 1)) / gw if h is not None else None
            say(f"  {kind:12s} {({1: 'hint likely', 0: 'hint unlikely', None: 'no hint'})[h]:13s} n={len(g):5d}  "
                f"{100 * gw / W:5.1f}% of the weight, taken {100 * sum(r[2] * r[3] for r in g) / gw:3.0f}% of the time"
                + (f", hint right {100 * hit:.0f}%" if hit is not None else ""))
    hinted = [r for r in rows if r[1] is not None]
    hw = sum(r[3] for r in hinted) or 1
    say(f"  hints: {len(hinted)} branches, {100 * hw / W:.1f}% of the branch weight, direction right on "
        f"{100 * sum(r[3] for r in hinted if (r[2] > 0.5) == (r[1] == 1)) / hw:.1f}% of it")
    rule = lambda r: r[1] if r[1] is not None else (r[0] != "forward")
    say(f"  fall-through rule (forward not taken, backward / loop taken, hints first): direction right on "
        f"{100 * sum(r[3] for r in rows if (r[2] > 0.5) == bool(rule(r))) / W:.1f}% of the branch weight")
    with open(os.path.join(work, "score.txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(out) + "\n")
    print(f"  -> {os.path.join(work, 'score.txt')}")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("cmd", choices=("apply", "score", "flags"))
    ap.add_argument("--port", default=os.path.join(ROOT, "work", "port"))
    ap.add_argument("--elf", default=os.path.join(ROOT, "work", "EBOOT.elf"))
    ap.add_argument("--profdata", help="score: a trained module profile (the answer key)")
    ap.add_argument("--top", type=int, default=600, help="score: the trained hottest functions whose branches are read")
    ap.add_argument("--work", default=os.path.join(ROOT, "work", "static-pgo"))
    a = ap.parse_args()
    if a.cmd == "apply":
        apply(os.path.abspath(a.port), os.path.abspath(a.elf))
    elif a.cmd == "flags":
        print(" ".join(compile_flags(os.path.abspath(a.port))))
    else:
        if not a.profdata:
            ap.error("score needs --profdata")
        score(os.path.abspath(a.port), os.path.abspath(a.profdata), os.path.abspath(a.elf), a.top, os.path.abspath(a.work))


if __name__ == "__main__":
    main()
