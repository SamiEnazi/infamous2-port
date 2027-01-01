#!/usr/bin/env bash
# What does this Linux still need? It looks, says what is missing and how this distribution calls it. It installs
# nothing, downloads nothing and changes nothing.
#
#   tools/linux_deps.sh                 to build and play the game (./setup.sh gets everything else by itself)
#   tools/linux_deps.sh launcher        to build the launcher's window too (tools/installer/build.sh)
#   tools/linux_deps.sh tests           to run the command line's test too (tests/cli/test_cli.py)
#   tools/linux_deps.sh all             all three
#   tools/linux_deps.sh list [family]   the packages of every family (or one): arch debian fedora suse void gentoo
#
# Exit code: 0 nothing is missing, 1 something is, 2 a wrong word or not Linux. The names: tools/linux_deps.txt; the
# same for people: docs/LINUX.md. tests/setup/test_linux_deps.sh runs it against made-up systems (LD_ROOT: its root folder).
set -u
here="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")" && pwd)"
root="${LD_ROOT:-}"
. "$here/libc_headers.sh"   # lh_glibc
. "$here/buildenv.sh"       # BE_GLIBC_MIN

usage() { sed -n '5,9s/^# *//p' "$here/linux_deps.sh"; }
names() {   # names <family> <what>
    local l
    while IFS= read -r l; do case "$l" in "$1 : $2 : "*) printf '%s' "${l#"$1 : $2 : "}"; return ;; esac; done < "$here/linux_deps.txt"
}

want="${1:-game}"
case "$want" in
    game|launcher|tests|all) ;;
    list)
        awk -F ' : ' -v f="${2:-}" '!/^#/ && NF == 3 && (f == "" || $1 == f) { printf "%-8s %-8s %s\n", $1, $2, $3; n++ }
            END { if (!n) { print "no such family: " f; exit 2 } }' "$here/linux_deps.txt"
        exit ;;
    -h|--help|help) usage; exit 0 ;;
    *) echo "linux_deps.sh does not know \"$want\"."; usage; exit 2 ;;
esac
[ "$(uname -s)" = Linux ] || [ -n "$root" ] || { echo "This is not Linux."; exit 2; }
wants() { [ "$want" = "$1" ] || [ "$want" = all ]; }

# ---- which distribution
osr() { sed -n "s/^$1=//p" "$root/etc/os-release" 2>/dev/null | head -n 1 | tr -d "\"'"; }
id="$(osr ID)"; like="$(osr ID_LIKE)"; pretty="$(osr PRETTY_NAME)"; family=""
for i in $id $like; do   # its own name first, then what it is made from
    case "$i" in
        arch|steamos) family=arch ;;
        debian|ubuntu) family=debian ;;
        fedora|rhel|centos) family=fedora ;;
        suse|opensuse*) family=suse ;;
        void) family=void ;;
        gentoo) family=gentoo ;;
        nixos) family=nixos ;;
    esac
    [ -n "$family" ] && break
done
# a system whose own folders are read-only: packages go into a container there
fixed=0; { [ "$id" = steamos ] || [ -e "$root/run/ostree-booted" ]; } && fixed=1

# ---- what is there
missing=0; packages=""
line() { printf '  %-5s %s: %s\n' "$1" "$2" "$3"; }
need() {   # need <MISS|note> <what it is> <what it is for> <what in linux_deps.txt>
    local p; p="$(names "$family" "$4")"
    line "$1" "$2" "$3${p:+ (package: $p)}"
    [ "$1" = MISS ] || return 0
    missing=1
    [ -n "$p" ] || return 0
    case " $packages " in *" $p "*) ;; *) packages="$packages $p" ;; esac
}
have() { command -v "$1" >/dev/null 2>&1; }
lib() {   # lib <name>: a 64-bit library of this system
    local d
    for d in /usr/lib/x86_64-linux-gnu /lib/x86_64-linux-gnu /usr/lib64 /lib64 /usr/lib /lib /run/opengl-driver/lib; do
        [ -e "$root$d/$1" ] && return 0
    done
    [ -z "$root" ] && { ldconfig -p 2>/dev/null || /sbin/ldconfig -p 2>/dev/null; } | grep -qF "$1 (libc6,x86-64"
}
icd() {   # icd <start of a file name>...: a Vulkan driver's manifest
    local d n f
    for d in /usr/share /usr/local/share /etc /run/opengl-driver/share; do
        for n in "$@"; do for f in "$root$d/vulkan/icd.d/$n"*.json; do [ -e "$f" ] && return 0; done; done
    done
    return 1
}

echo "${pretty:-This Linux}${family:+ (packages as on: $family)}"
echo "To build and play the game:"
arch="${LD_ARCH:-$(uname -m)}"
if [ "$arch" = x86_64 ]; then line ok "64-bit x86 processor" "$arch"
else line MISS "64-bit x86 processor" "$arch: the port is built for x86-64"; missing=1; fi
gv="$(lh_glibc)"
if [ -z "$gv" ]; then line MISS "C library" "not glibc (Alpine and other musl systems cannot run the game)"; missing=1
elif printf '%s\n%s\n' "$BE_GLIBC_MIN" "$gv" | sort -V -C; then line ok "C library" "glibc $gv"
else line MISS "C library" "glibc $gv is too old, $BE_GLIBC_MIN is the oldest: a newer release of this distribution has it"; missing=1; fi
for t in curl tar gzip; do
    if have $t; then line ok $t found; else need MISS $t "setup downloads and unpacks its tools with it" $t; fi
done
if lib libvulkan.so.1; then line ok "Vulkan loader" found
else need MISS "Vulkan loader" "the game draws with Vulkan" loader; fi
# the driver of each graphics card (PCI vendor numbers); a software driver alone is not enough for the game
cards=""; driver=0; lacks=""
for f in "$root"/sys/class/drm/card*/device/vendor; do
    [ -e "$f" ] || continue
    case "$(cat "$f")" in 0x1002) c=amd ;; 0x8086) c=intel ;; 0x10de) c=nvidia ;; *) continue ;; esac
    case " $cards " in *" $c "*) ;; *) cards="$cards $c" ;; esac
done
for c in $cards; do
    case $c in
        amd) icd radeon_icd amd_icd ;;
        intel) icd intel_icd intel_hasvk ;;
        nvidia) icd nvidia_icd nouveau_icd ;;
    esac && { driver=1; line ok "Vulkan driver" "$c"; } || lacks="$lacks $c"
done
level=MISS; [ $driver = 1 ] && level=note   # another card of this PC can draw the game
for c in $lacks; do
    if [ $c = nvidia ]; then
        line $level "Vulkan driver" "nvidia: install NVIDIA's own driver the way your distribution describes"
        [ $level = MISS ] && missing=1
    else need $level "Vulkan driver" "for the $c graphics" $c; fi
done
if [ -z "$cards" ]; then
    if icd ""; then line note "Vulkan driver" "there is one, but no AMD, Intel or NVIDIA card was found to compare it with"
    else line MISS "Vulkan driver" "none found: it comes with the graphics driver"; missing=1; fi
fi
# (setup builds its own SDL3 and uses the system's when that fails)
if lib libSDL3.so.0; then line ok "SDL3" found
else need note "SDL3" "setup builds its own; only if that fails, the game needs the system's" sdlrun; fi
if have zenity || have kdialog; then line ok "Installer's windows" found
else need note "Installer's windows" "without zenity or kdialog the installer asks in a terminal" dialog; fi

if wants launcher; then
    echo "To build the launcher (tools/installer/build.sh):"
    if have "${CXX:-c++}"; then line ok "C++ compiler" found; else need MISS "C++ compiler" "C++17" cxx; fi
    if have pkg-config; then
        line ok pkg-config found
        if pkg-config --exists sdl3 2>/dev/null; then line ok "SDL3's development files" "$(pkg-config --modversion sdl3)"
        else need MISS "SDL3's development files" "3.2 or newer" sdl3; fi
    else
        need MISS pkg-config "it finds SDL3" pkgconf
        need MISS "SDL3's development files" "could not be looked for without pkg-config" sdl3
    fi
fi
if wants tests; then
    echo "To run the command line's test (tests/cli/test_cli.py):"
    if have python3; then
        line ok python3 found
        if python3 -c 'import jsonschema' 2>/dev/null; then line ok jsonschema found
        else need MISS jsonschema "the test checks every answer with it" schema; fi
    else
        need MISS python3 "the test is a Python program" python
        need MISS jsonschema "the test checks every answer with it" schema
    fi
fi

# ---- what to do
echo
if [ $missing = 0 ]; then echo "Nothing is missing."; exit 0; fi
packages="${packages# }"
if [ "$family" = nixos ]; then echo "On NixOS, build and play inside tools/nixos/fhs-env.nix: it has these. Its first lines say how."; exit 1; fi
if [ -z "$packages" ]; then echo "Something is missing that no package name is known for here: see the MISS lines."; exit 1; fi
case "$family" in
    arch) cmd="sudo pacman -S --needed" ;;
    debian) cmd="sudo apt install" ;;
    fedora) cmd="sudo dnf install" ;;
    suse) cmd="sudo zypper install" ;;
    void) cmd="sudo xbps-install" ;;
    gentoo) cmd="sudo emerge --ask --noreplace" ;;
esac
if [ $fixed = 1 ]; then
    echo "This system's own folders are read-only. Install these inside a container (Distrobox) and build there:"
    echo "  $packages"
else
    echo "To get what is missing (this script installs nothing itself):"
    echo "  $cmd $packages"
fi
exit 1
