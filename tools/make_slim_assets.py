"""The slim Setup's release-asset candidates (slim split, stage 4): what a player downloads from us
instead of 1.4 GB of build tools. No game code or data: the engine exe has no lifted code (that is the
game module, built on the player's PC), the toolchain and Python are upstream files. The one game-related
file is --module-profile (2026-12-07): the release's module PGO counts (names, control-flow hashes and
execution counts only; tools/module_profile.py export checks it), so players' Setup never trains.

    python -I tools/make_slim_assets.py --engine-dir <engine build dir> --module <a built game module>
        [--llvm "C:\\Program Files\\LLVM"] --python-zip <python-X.Y.Z-embed-amd64.zip> --out <dir>
        [--llvm-license <llvm/LICENSE.TXT of the tag>] [--seven-zip "C:\\Program Files\\7-Zip\\7z.exe"]
        [--wheel <pycryptodome-X-cp39-abi3-win_amd64.whl>] [--release v0.6.0]

Writes into --out:
  Infamous2-engine-win-x64.zip     Infamous2Recomp.exe + SDL3.dll + nvngx_dlss.dll (the prebuilt engine; DLSS)
                                   + Infamous2Game.proftext (--module-profile: Setup compiles the module with it)
  Infamous2Game-module-profile.proftext.gz   (--module-profile) the same profile for Linux, an asset of its own
                                   (tools/setup.sh; the manifest's "module_profile" key, not in "assets")
  llvm-<ver>-slim-win-x64.tar.xz   official LLVM: bin/clang.exe, bin/lld.exe, bin/llvm-profdata.exe,
                                   lib/clang/<maj>/include (the x86 headers), lib/clang/<maj>/lib/
                                   windows/clang_rt.profile-x86_64.lib (PGO), LICENSE.TXT. Unpacked by the
                                   embeddable Python below (its tarfile + lzma), so no tar.exe or 7-Zip is
                                   needed on the player's PC (Windows 10's tar.exe can't read LZMA).
  python-<ver>-embed-amd64.zip     python.org's embeddable Python, unchanged (its SHA-256 can be checked
                                   against python.org's)
  pycryptodome-<ver>-...whl        (--wheel) PyPI's pycryptodome wheel, unchanged: tools/ps3tool.py unpacks Sony's
                                   files in seconds with it instead of minutes (unpacked into the Python's
                                   Lib/site-packages)
  slim-manifest.json               names, sizes, SHA-256, how to unpack, the module interface version, the
                                   GitHub release the assets are attached to (--release). Setup reads the
                                   same file from the port's own tools/slim_assets.json (commit it there).
--module: a game module built from the same engine source (its interface words go into the manifest;
the module itself is never an asset).
"""
import argparse
import ctypes
import gzip
import hashlib
import json
import lzma
import os
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import time
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ENGINE_FILES = ("Infamous2Recomp.exe", "SDL3.dll")   # (SDL2.dll until 2026-12-05)
# NVIDIA's DLSS: NGX loads it from the exe's folder; without it DLSS and DLAA fall back to FSR 1. An engine built with
# the DLSS SDK (deps/dlss) has it beside the exe; rebuild_win.py copies whatever of these the engine zip holds.
ENGINE_OPTIONAL = ("nvngx_dlss.dll", "amd_fidelityfx_loader_vk.dll", "amd_fidelityfx_upscaler_vk.dll")   # DLSS; AMD FSR 3.1 / 4
# clang's own headers a Windows x86-64 module build reads; the rest (other CPUs, GPUs, sanitizers,
# module maps) is left out
HDR_SKIP = ("__clang_cuda", "__clang_hip", "__clang_spirv", "altivec", "amdgpu", "andes", "arm",
            "hexagon", "htm", "hvx", "larch", "lasx", "lsx", "module.modulemap", "msa", "nvptx", "opencl",
            "ptrauth", "riscv", "s390", "sifive", "spirv", "vecintrin", "velintrin", "wasm")


MODULE_PROFILE = "Infamous2Game.proftext"   # (tools/module_profile.py; setup_build.ps1 looks for it beside the engine)
LAUNCHER = "launcher/inFAMOUS 2.exe"   # (tools/launcher.ps1 puts it into the port's folder; its SDL3.dll is the engine's)
MODULE_PROFILE_LINUX = "Infamous2Game-module-profile.proftext.gz"   # the same, an asset of its own for tools/setup.sh


def sha256(p):
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest().upper()


def module_interface(dll):
    """abi, layout words and build string of a built game module: its one export, called without
    binding (ps3_game_module() only fills its own info)"""
    class Info(ctypes.Structure):
        _fields_ = [("abi", ctypes.c_uint32), ("size", ctypes.c_uint32), ("layout", ctypes.c_uint32 * 8),
                    ("kit", ctypes.c_char_p), ("build", ctypes.c_char_p)]
    h = ctypes.WinDLL(os.path.abspath(dll))
    f = h.ps3_game_module
    f.restype = ctypes.POINTER(Info)
    i = f().contents
    return {"abi": i.abi, "layout": [int(x) for x in i.layout], "build": (i.build or b"").decode()}


def pe_imports(path):
    """The DLL names a 64-bit PE file imports (its import table; delay-loaded ones are not in it)."""
    with open(path, "rb") as f:
        d = f.read()
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    nsec, optsz = struct.unpack_from("<H", d, pe + 6)[0], struct.unpack_from("<H", d, pe + 20)[0]
    opt = pe + 24
    if struct.unpack_from("<H", d, opt)[0] != 0x20B:
        sys.exit("%s: not a 64-bit PE file" % path)
    imp_rva = struct.unpack_from("<I", d, opt + 112 + 8)[0]   # data directory 1: the import table
    secs = [struct.unpack_from("<IIII", d, opt + optsz + 40 * i + 8) for i in range(nsec)]   # vsize, rva, rawsize, raw

    def off(rva):
        for vsize, va, rawsize, raw in secs:
            if va <= rva < va + max(vsize, rawsize):
                return rva - va + raw
        sys.exit("%s: bad import table" % path)
    names = []
    o = off(imp_rva) if imp_rva else None
    while o is not None:
        name_rva = struct.unpack_from("<I", d, o + 12)[0]
        if not name_rva:
            break
        n = off(name_rva)
        names.append(d[n:d.index(bytes(1), n)].decode("ascii", "replace"))
        o += 20
    return names


def check_engine_imports(engine_dir):
    """The engine starts on a plain Windows 10/11: every DLL it imports is Windows' own or in the zip. The Visual
    C++ runtime DLLs are neither (an engine built against them did not start on a PC without the runtime)."""
    have = {n.lower() for n in ENGINE_FILES}
    sysdir = os.path.join(os.environ.get("SystemRoot", "C:/Windows"), "System32")
    bad = []
    for n in pe_imports(os.path.join(engine_dir, "Infamous2Recomp.exe")):
        low = n.lower()
        if low in have or low.startswith(("api-ms-win-", "ext-ms-")):
            continue
        if low.startswith(("msvcp", "vcruntime", "concrt", "vcomp", "ucrtbased")) or not os.path.isfile(os.path.join(sysdir, n)):
            bad.append(n)
    if bad:
        sys.exit("the engine imports %s: not part of Windows and not in the zip. Build it with the static C runtime "
                 "(tools/build_deps.py makes deps/glslang-install-mt, then tools/rebuild_win.py --only engine)."
                 % ", ".join(bad))


def engine_kit():
    try:
        r = subprocess.run(["git", "-C", os.path.join(ROOT, "engine"), "rev-parse", "--short=12", "HEAD"],
                           capture_output=True, text=True, timeout=20)
        d = subprocess.run(["git", "-C", ROOT, "status", "--porcelain", "--", "engine", "port_src", "patches", "cheats"],
                           capture_output=True, text=True, timeout=60).stdout.strip()
        return r.stdout.strip() + ("+" if d else "")
    except OSError:
        return "unknown"


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--engine-dir", required=True)
    ap.add_argument("--module", required=True)
    ap.add_argument("--llvm", default=r"C:\Program Files\LLVM")
    ap.add_argument("--llvm-license", help="llvm/LICENSE.TXT of the release tag (the installer has none)")
    ap.add_argument("--python-zip", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--seven-zip", default=r"C:\Program Files\7-Zip\7z.exe")
    ap.add_argument("--wheel", help="pycryptodome's cp39-abi3 win_amd64 wheel from PyPI (optional)")
    ap.add_argument("--release", help="the GitHub release tag the assets are attached to, e.g. v0.6.0")
    ap.add_argument("--module-profile", help="the release's module profile in text form (tools/module_profile.py export; "
                    "tools/pgo_release.ps1 writes <Out>-mod.proftext): into the engine zip as Infamous2Game.proftext")
    ap.add_argument("--no-launcher", action="store_true", help="a test without it")
    ap.add_argument("--launcher", help="inFAMOUS 2.exe (tools/installer/build.cmd): into the engine zip as launcher/inFAMOUS 2.exe, "
                    "for installs that were not made from the full zip (tools/launcher.ps1)")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    assets = []

    # ---- the engine
    check_engine_imports(a.engine_dir)
    eng = os.path.join(a.out, "Infamous2-engine-win-x64.zip")
    files = list(ENGINE_FILES) + [n for n in ENGINE_OPTIONAL if os.path.isfile(os.path.join(a.engine_dir, n))]
    if "nvngx_dlss.dll" not in files:
        print("make_slim_assets: WARNING: no nvngx_dlss.dll beside the engine: players get no DLSS / DLAA (FSR 1 instead)")
    else:   # NVIDIA's DLSS SDK license 2c: the DLL goes out under terms at least as protective as NVIDIA's own
        lic = os.path.join(ROOT, "deps", "dlss", "LICENSE.txt")
        if not os.path.isfile(lic):
            raise SystemExit("make_slim_assets: nvngx_dlss.dll without deps/dlss/LICENSE.txt: its license must ship with it")
        shutil.copy2(lic, os.path.join(a.engine_dir, "nvngx_dlss_LICENSE.txt"))
        files.append("nvngx_dlss_LICENSE.txt")
    if "amd_fidelityfx_upscaler_vk.dll" in files:   # AMD's FidelityFX license: its notice goes with the binaries
        lic = os.path.join(ROOT, "deps", "fidelityfx-sdk-2.4.0", "docs", "license.md")
        if not os.path.isfile(lic):
            raise SystemExit("make_slim_assets: AMD's FSR DLLs without deps/fidelityfx-sdk-2.4.0/docs/license.md: its license must ship with them")
        shutil.copy2(lic, os.path.join(a.engine_dir, "amd_fidelityfx_LICENSE.md"))
        files.append("amd_fidelityfx_LICENSE.md")
    else:
        print("make_slim_assets: WARNING: no AMD FSR 3.1 DLLs beside the engine: FSR is the built-in FSR 2.2")
    paths = {n: os.path.join(a.engine_dir, n) for n in files}
    if a.module_profile:   # (2026-12-07) the release's module PGO counts: Setup's module compile uses them
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        from module_profile import validate
        nf, _ = validate(a.module_profile)
        paths[MODULE_PROFILE] = a.module_profile
        files.append(MODULE_PROFILE)
        print(f"make_slim_assets: module profile {a.module_profile}: {nf} functions")
    else:
        print("make_slim_assets: WARNING: no --module-profile: players' Setup compiles the game module without PGO")
    if a.launcher:
        paths[LAUNCHER] = a.launcher
        files.append(LAUNCHER)
    elif not a.no_launcher:
        sys.exit("make_slim_assets: --launcher <inFAMOUS 2.exe> is missing: installs made by an older Setup.exe would not get it (--no-launcher: a test)")
    with zipfile.ZipFile(eng, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for n in files:
            z.write(paths[n], n)
    assets.append({"role": "engine", "name": os.path.basename(eng), "unpack": "zip", "into": "tools-cache\\slim\\engine",
                   "contents": files,
                   "files_sha256": {n: sha256(paths[n]) for n in files}})

    # ---- the toolchain
    clang = os.path.join(a.llvm, "bin", "clang.exe")
    ver = re.search(r"clang version (\S+)", subprocess.run([clang, "--version"], capture_output=True, text=True).stdout).group(1)
    major = ver.split(".")[0]
    stage = tempfile.mkdtemp(prefix="slimtc-")
    try:
        os.makedirs(os.path.join(stage, "bin"))
        for n in ("clang.exe", "lld.exe", "llvm-profdata.exe"):
            shutil.copy2(os.path.join(a.llvm, "bin", n), os.path.join(stage, "bin", n))
        src_inc = os.path.join(a.llvm, "lib", "clang", major, "include")
        dst_inc = os.path.join(stage, "lib", "clang", major, "include")
        os.makedirs(dst_inc)
        hdrs = sorted(f for f in os.listdir(src_inc)
                      if os.path.isfile(os.path.join(src_inc, f)) and not f.startswith(HDR_SKIP))
        for f in hdrs:
            shutil.copy2(os.path.join(src_inc, f), os.path.join(dst_inc, f))
        rt = os.path.join("lib", "clang", major, "lib", "windows", "clang_rt.profile-x86_64.lib")
        os.makedirs(os.path.dirname(os.path.join(stage, rt)))
        shutil.copy2(os.path.join(a.llvm, rt), os.path.join(stage, rt))
        lic = a.llvm_license or os.path.join(a.llvm, "LICENSE.TXT")
        if not os.path.isfile(lic):
            sys.exit("no LLVM license text: --llvm-license <llvm/LICENSE.TXT of the release tag>")
        shutil.copy2(lic, os.path.join(stage, "LICENSE.TXT"))
        # .tar.xz, unpacked on the player's PC by the port's own Python (tarfile + lzma of its standard library).
        # Not .7z: Windows 10's tar.exe can't read LZMA ("LZMA codec is unsupported", GitHub #62, #70), only
        # Windows 11's can, and nothing else on a plain Windows unpacks one.
        tc = os.path.join(a.out, "llvm-%s-slim-win-x64.tar.xz" % ver)
        if os.path.exists(tc):
            os.remove(tc)
        # (the x86 filter before LZMA2 and a 128 MiB dictionary, as 7-Zip's -mx=9 does for programs: 29 MB instead
        # of 47 MB with the plain preset; any xz reader takes it, Python's lzma included)
        filters = [{"id": lzma.FILTER_X86}, {"id": lzma.FILTER_LZMA2, "preset": 9 | lzma.PRESET_EXTREME, "dict_size": 128 << 20}]
        with lzma.LZMAFile(tc, "wb", format=lzma.FORMAT_XZ, check=lzma.CHECK_CRC64, filters=filters) as xz,                 tarfile.open(fileobj=xz, mode="w", format=tarfile.PAX_FORMAT) as t:
            for d, ds, fs in os.walk(stage):
                ds.sort()
                for f in sorted(fs):
                    full = os.path.join(d, f)
                    ti = t.gettarinfo(full, os.path.relpath(full, stage).replace("\\", "/"))
                    ti.uid = ti.gid = 0
                    ti.uname = ti.gname = ""
                    ti.mode = 0o755 if f.lower().endswith(".exe") else 0o644
                    with open(full, "rb") as fh:
                        t.addfile(ti, fh)
        raw = sum(os.path.getsize(os.path.join(d, f)) for d, _, fs in os.walk(stage) for f in fs)
    finally:
        shutil.rmtree(stage, ignore_errors=True)
    assets.append({"role": "toolchain", "name": os.path.basename(tc), "unpack": "tar.xz (the port's own Python: tarfile; tools/slim_tools.ps1)",
                   "into": "tools-cache\\slim\\llvm", "version": ver, "unpacked_bytes": raw,
                   "contents": ["bin/clang.exe", "bin/lld.exe", "bin/llvm-profdata.exe",
                                "lib/clang/%s/include/ (%d x86 headers)" % (major, len(hdrs)), rt.replace("\\", "/"), "LICENSE.TXT"],
                   "use": "PORT_LLVM=<that folder> (tools/build_module.py: clang.exe --driver-mode=cl, lld.exe -flavor link)"})

    # ---- Python
    py = os.path.join(a.out, os.path.basename(a.python_zip))
    if os.path.abspath(py) != os.path.abspath(a.python_zip):
        shutil.copy2(a.python_zip, py)
    pv = re.search(r"python-([\d.]+)-embed", os.path.basename(py))
    assets.append({"role": "python", "name": os.path.basename(py), "unpack": "zip", "into": "tools-cache\\slim\\python",
                   "version": pv.group(1) if pv else "?",
                   "after_unpack": "delete python3XX._pth (with it the lifter scripts cannot import their sibling "
                                   "modules: no script folder on sys.path); then run tools with -E -s or -I",
                   "upstream": "https://www.python.org/ftp/python/%s/%s" % (pv.group(1) if pv else "?", os.path.basename(py))})

    if a.wheel:
        whl = os.path.join(a.out, os.path.basename(a.wheel))
        if os.path.abspath(whl) != os.path.abspath(a.wheel):
            shutil.copy2(a.wheel, whl)
        wv = re.search(r"pycryptodome-([\d.]+)-", os.path.basename(whl))
        assets.append({"role": "pycrypto", "name": os.path.basename(whl), "unpack": "zip", "into": "tools-cache\\slim\\python\\Lib\\site-packages",
                       "version": wv.group(1) if wv else "?", "optional": True,
                       "use": "tools/ps3tool.py is fast with it (Sony's packages in seconds, not minutes)",
                       "upstream": "https://pypi.org/project/pycryptodome/%s/" % (wv.group(1) if wv else "")})

    for x in assets:
        if a.release:
            x["release"] = a.release
        f = os.path.join(a.out, x["name"])
        x["size"] = os.path.getsize(f)
        x["sha256"] = sha256(f)

    # ---- the module profile for Linux (2026-12-07): the same text, gzipped, a release asset of its own (Linux compiles
    # its own engine, so it never downloads the engine zip). tools/setup.sh downloads it (SHA-256 checked) and
    # tools/module_profile.py prepare --abi itanium gives it Linux's function names. A key of its own, not in
    # "assets": Windows' Setup takes the copy inside the engine zip.
    mprof = None
    if a.module_profile:
        gz = os.path.join(a.out, MODULE_PROFILE_LINUX)
        with open(a.module_profile, "rb") as src, open(gz, "wb") as raw, \
                gzip.GzipFile(filename="", mode="wb", fileobj=raw, compresslevel=9, mtime=0) as z:
            shutil.copyfileobj(src, z)
        mprof = {"name": MODULE_PROFILE_LINUX, "size": os.path.getsize(gz), "sha256": sha256(gz),
                 "use": "tools/setup.sh: tools/module_profile.py prepare --abi itanium, then the module's -fprofile-use"}
        if a.release:
            mprof["release"] = a.release

    mi = module_interface(a.module)
    man = {
        "format": 1,
        "made": time.strftime("%Y-%m-%d %H:%M:%S"),
        "release": a.release or "",
        "engine_kit": engine_kit(),
        "module": {"abi": mi["abi"], "layout": mi["layout"],
                   "file": {"windows": "Infamous2Game.dll", "linux": "libInfamous2Game.so"},
                   "entry": "ps3_game_module", "env_override": "PS3_GAME_MODULE",
                   "next_to": "Infamous2Recomp.exe (the engine finds the module beside itself)",
                   "built_by": "tools/rebuild_win.py with PORT_ENGINE_EXE=<engine exe> PORT_LLVM=<toolchain> "
                               "(steps inputs..compile; compile = tools/build_module.py)",
                   "sample_build": mi["build"]},
        "total_download_bytes": sum(x["size"] for x in assets),
        "assets": assets,
    }
    if mprof:
        man["module_profile"] = mprof
    with open(os.path.join(a.out, "slim-manifest.json"), "w", encoding="utf-8") as f:
        json.dump(man, f, indent=1)
    for x in assets + ([mprof] if mprof else []):
        print("%-36s %10d  %s" % (x["name"], x["size"], x["sha256"]))
    print("total %.1f MB; module abi %d layout %s; engine kit %s" % (man["total_download_bytes"] / 1048576, mi["abi"],
                                                                  mi["layout"], man["engine_kit"]))


if __name__ == "__main__":
    main()
