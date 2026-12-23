"""Host test (no game, seconds): the world's spatial service on the game's side (natives/main/space_world.cpp, ground_mesh.h,
ground_query.cpp; track C1b) against the game's own translated functions, on made-up worlds: 0x27C6D8 (the ground at a point),
0x28859C (where a character stands), 0x1DC330 / 0x1DC884 (near his goal) and 0x1DD7F0 (places around a target, with 0x1DC6B4).
Meshes are added, taken away and moved between the questions, as streaming does. And the AI's points of interest in the grid
of moving things (ai_target_grid_host.cpp) against asking each one. The second run of each build also asks where to stand, for the
way there and what is in sight (natives/main/space_contact.cpp, space_sight.cpp; space_queries_host.h); the first has those off and
answers them itself.
Builds the lifted functions out of a port's recompiled folder (nothing of it is committed) and loads the EBOOT's memory for
their constants. Usage:
    python -I tools/host/space_world_host.py [work folder with port/recompiled and EBOOT.elf]   (clang + MinGW sysroot)"""
import atexit, glob, os, re, shutil, struct, subprocess, sys, tempfile
root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
work = sys.argv[1] if len(sys.argv) > 1 else os.path.join(root, "work")
rec = os.path.join(work, "port", "recompiled")
want = """0027C6D8 00277C94 00287B5C 002881C4 00287D20 004D8F60 006ECE10 004E50DC 004E84D4 002836D8 001DC330 001DC884 001DC6B4 001DD7F0
0067D178 0067CE6C 0035A59C 004ECA60 004F3B5C 004F004C 006222A0 00624120 00623E1C 004AAF28 004AED48 004AB55C 0028859C 00285E10
00269774 00280F18 002807E0 001DBA0C 00266898 00278800 00285CC4 004F02C0 004F41C8 004F4190 00622830 0062418C 00624DB8 00624EA4 00624EE0 00625970 006251F0 00285B88 000D193C 000D1900 000D1984 000D26F4
00283850 00283998 006227B0 0062400C 00284B78 002860F8 00286140 002881F4 00288C0C 00288BD4 00288B40 0028826C 002870D8 004F1A4C 0027E4B4 004D9024 004D9070 00690CF4 002837B8 00283BBC 0034AD60 0038A970
0038B3A4 004D8BAC 004D8DDC 004D8EDC 004D8FDC 006ED854 006909D4 00285374 0068F858 004ED1D4 00626900 00629138 00628B4C 00628458 006285E4 00628728 006288F8 00628A50 00626EC4
00283780 00266E08 00266E10 00629DC0 00629BE8 00634A20 00269690 00278150 002780F4 0064AC58 006889AC 000C42EC 0066EAB8 00682BC8 0006BF5C 00682C00 00682C0C 00682C54 00682C9C""".split()
answered = "00280F18 00278800 001DBA0C 00269774 006ED854".split()    # the host file answers these in the first run (0x6ED854: see there); the game's is func_X_game
stubs = "001DABF0 0027EA44 002803F4".split()                      # what the host file answers itself
tmp = tempfile.mkdtemp(prefix="worldhost")
atexit.register(shutil.rmtree, tmp, True)
bodies, preamble = {}, None
for path in sorted(glob.glob(os.path.join(rec, "ppu_recomp_*.cpp"))):
    text = open(path, encoding="utf-8", errors="replace").read()
    for m in re.finditer(r"^void func_([0-9A-F]{8})(_lifted)?\(ppu_context\* ctx\) \{$", text, re.M):
        a, lifted = m.group(1), m.group(2)
        if a not in want or (a in bodies and not lifted):
            continue
        if preamble is None:
            lines = text[:text.index("\nvoid func_")].split("\n")
            preamble = [l for l in lines if not l.startswith("static ppu_hook_fn")]
        body = text[m.start():text.index("\n}", m.start()) + 2]
        bodies[a] = body.replace("func_%s_lifted(" % a, "func_%s(" % a, 1)
missing = [a for a in want if a not in bodies]
if missing:
    sys.exit("not in %s: %s" % (rec, missing))
called = set(re.findall(r"func_([0-9A-F]{8})", "\n".join(bodies.values())))
src = preamble + ["void func_%s(ppu_context* ctx);" % a for a in sorted(called | set(want))]
src += ["void func_%s_game(ppu_context* ctx);" % a for a in answered]
src += [bodies[a].replace("func_%s(" % a, "func_%s_game(" % a, 1) if a in answered else bodies[a] for a in want]
src += ["static const struct { unsigned a; void (*f)(ppu_context*); } kLifted[] = {%s};" % ", ".join("{0x%s, func_%s}" % (a, a) for a in want)]
src += ["void func_%s(ppu_context* ctx) { unexpected(0x%s, ctx); }" % (a, a) for a in sorted(called - set(want) - set(stubs))]
open(os.path.join(tmp, "lifted.inc"), "w", encoding="utf-8").write("extern void unexpected(unsigned, struct ppu_context*);\n" + "\n".join(src))
d = open(os.path.join(work, "EBOOT.elf"), "rb").read(); img = bytearray(0xB00000)
phoff = struct.unpack(">Q", d[32:40])[0]; sz, n = struct.unpack(">HH", d[54:58])
for i in range(n):
    t, fl, off, va, pa, fs, ms, al = struct.unpack(">IIQQQQQQ", d[phoff + i * sz:phoff + i * sz + 56])
    if t == 1 and fs and va + fs <= len(img): img[va:va + fs] = d[off:off + fs]
open(os.path.join(tmp, "image.bin"), "wb").write(img)
inc = [rec, os.path.join(root, "engine/include"), os.path.join(root, "engine/runtime/ppu"), os.path.join(root, "engine/runtime/memory"),
       os.path.join(root, "natives/main")]
files = [os.path.join(root, "tools", "host", f) for f in ("space_world_host.cpp", "ai_target_grid_host.cpp")] + [os.path.join(root, "natives", "main", f) for f in ("space_world.cpp", "space_contact.cpp", "space_sight.cpp", "ground_query.cpp", "scene_nodes.cpp", "math_leaves.cpp")]
for isa, flags in (("v3", ["-mavx2", "-mfma"]), ("v2", ["-msse4.1"])):
    objs = []
    common = ["clang++", "--target=x86_64-w64-mingw32", "--sysroot=" + os.environ.get("MINGW_SYSROOT", "C:/mingw64"), "-std=gnu++20", "-O2",
              "-ffp-contract=off", "-w", "-DPS3_MODULE_HAS_WORLDCLOCK", "-I" + tmp] + flags + ["-I" + p for p in inc]
    for f in files:
        o = os.path.join(tmp, isa + os.path.basename(f) + ".o"); objs.append(o)
        subprocess.check_call(common + ["-c", f, "-o", o])
    exe = os.path.join(tmp, isa + ".exe")
    subprocess.check_call(["clang++", "--target=x86_64-w64-mingw32", "--sysroot=" + os.environ.get("MINGW_SYSROOT", "C:/mingw64")] + objs + ["-o", exe, "-static", "-lpthread"])
    for on in "01":
        print("== %s, %s" % (isa, "the PC's own look into the world" if on == "1" else "its answers made up"), flush=True)
        subprocess.check_call([exe], cwd=tmp, env=dict(os.environ, PS3_PC_SPACE_CONTACT=on, PS3_PC_SPACE_SIGHT=on))
