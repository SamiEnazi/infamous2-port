# The Linux build environment, the same on every x86-64 distribution (SteamOS, Bazzite, Ubuntu, Fedora, Arch, ...):
# everything the build needs is downloaded into tools-cache/ (pinned: an exact version, its address and SHA-256), and
# nothing comes from the system's packages: no root, no package manager. Sourced by tools/setup.sh (after
# tools/libc_headers.sh: lh_get) and by tools/install_gui.sh (be_python only); not a program of its own.
#
#   be_python <tools-cache> <download folder>   Python for every setup run (work/venv, the build's tools): a portable
#                                                CPython (python-build-standalone) -> tools-cache/python; sets PORT_PY
#   be_sysroot <tools-cache> <download folder>  the C/C++ headers and libraries the compiler builds against: a sysroot
#                                                of Ubuntu 22.04's own packages (glibc 2.35, Linux 5.15 headers, GCC 12's
#                                                libstdc++ and libgcc) -> tools-cache/sysroot; clang reads it through
#                                                --sysroot in tools-cache/llvm/bin/clang*.cfg, so nothing comes from
#                                                /usr/include. libstdc++ and libgcc are linked statically (the .cfg's
#                                                -static-libstdc++ -static-libgcc), so the game needs no C++ library
#                                                from the system: only a glibc of 2.35 or newer and the Vulkan driver.
#   be_sdl3 <tools-cache> <SDL3 source folder>  the SDL3 library the game runs with, built here from SDL's official
#                                                source (tools/setup.sh downloads it): it loads X11 / Wayland,
#                                                PulseAudio / PipeWire / ALSA and udev by itself when they are there
#                                                (dlopen) -> tools-cache/sdl3; the build links against it and puts it
#                                                beside the game program (RUNPATH $ORIGIN); sets PORT_SDL3_RUNTIME and
#                                                BE_SDL3_HAS (the video and sound drivers it got). SDL2 until 2026-12-05
#                                                (Valve's Steam Runtime build; sdl2-compat over SDL3 on SteamOS,
#                                                Bazzite, Fedora, Arch: GitHub #120, #122)
# The game's binaries are built for glibc 2.35 (Ubuntu 22.04, Debian 12, Fedora 36 and every later release; SteamOS 3.5+).

BE_GLIBC_MIN=2.35
BE_UBUNTU="https://archive.ubuntu.com/ubuntu/pool"
BE_LAUNCHPAD="https://launchpad.net/ubuntu/+archive/primary/+files"   # Launchpad keeps every package ever published

# Python: python-build-standalone (astral-sh), CPython 3.14 (3.14 reads the zstd packages Ubuntu makes), the
# install_only build without debug symbols (37 MB; 109 MB unpacked). Runs on glibc 2.17 and newer.
BE_PY_TAG=20261026
BE_PY_FILE="cpython-3.14.10+20261026-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz"
BE_PY_SHA=4d3c16c59ed0802a3d1d34d8bce504b15ceeaff39d62dadecc6a9fa803412aed

# The sysroot: Ubuntu 22.04 (jammy) packages, amd64. One row a package:
#   name | version | SHA-256 (= the archive's Packages index) | its pool folder
# glibc and the kernel headers are the release's own versions (they never leave the archive); GCC 12 is 12.3.0, the
# jammy-updates build (Ubuntu's own libstdc++6 on 22.04 is this one). 11.6 MB of packages, 40 MB unpacked.
be_sysroot_table() {
    cat <<'EOF'
libc6 2.35-0ubuntu3 ea9a27e0ebdd0cfc9c750d94f8074f3a35d1f97dcc77ae04c370fb498a6b6db2 main/g/glibc
libc6-dev 2.35-0ubuntu3 cc37cab5c60bcfe4bbf289a8002f369949a41ed46e8b51a0503a001099370c56 main/g/glibc
linux-libc-dev 5.15.0-25.25 1b2a93020593c9e94a25f750ce442da5a6e8ff48a20f52cec92dfc3fa35336d8 main/l/linux
libgcc-12-dev 12.3.0-1ubuntu1~22.04.3 a9933d9949219f3a0598bf48390091f45c03c036fe736de38f33b7c60eddca0e main/g/gcc-12
libstdc++-12-dev 12.3.0-1ubuntu1~22.04.3 250f538cb3a5dfbbb767e16cb3d840a2b113de1582bec155ea97600740a6ed1e universe/g/gcc-12
libgcc-s1 12.3.0-1ubuntu1~22.04.3 d383e642d83263147f7b4b69fb92cf1036e5246c6be3accf10b77f986684589a main/g/gcc-12
EOF
}
BE_GCC_VER=12

# SDL3: the official source release (tools/setup.sh: the download and its SHA-256), built by be_sdl3.
BE_SDL3_VER=3.4.22

# The development files SDL3's drivers are built from, so a PC without -dev / -devel packages still gets SDL3 with
# sound (PulseAudio, PipeWire, ALSA), X11 and its extensions, Wayland (+ xkbcommon, EGL, libdecor), D-Bus and udev:
# Ubuntu 22.04 (jammy) -dev packages, amd64 (or all), same row format as the sysroot's (+ "all" for an
# architecture-independent package). Only their headers and .pc files are used (tools/buildenv.py devroot), and
# libwayland-bin's wayland-scanner when it runs here: SDL loads every one of these libraries at run time, the
# system's own. libpulse-dev's libglib2.0-dev and libx11-dev's Xau / Xdmcp / xtrans packages are not needed by the
# headers SDL includes (libxcb1-dev is: Vulkan's header includes <xcb/xcb.h> in SDL's X11 + Vulkan code). These are
# the ONLY development files SDL3 is built from with the sysroot toolchain (no /usr/include, no pkg-config of this
# system): SteamOS ships its libraries' .pc files without their headers
# (GitHub #169: its pkg-config said Wayland was there, SDL3 then stopped on "wayland-cursor.h file not found"), and a
# newer distribution's headers mixed into jammy's glibc are a gamble. 3.0 MB of packages.
be_sdl3_dev_table() {
    cat <<'EOF'
libpulse-dev 1:15.99.1+dfsg1-1ubuntu1 768af0abf0b65cb79b6663898a5b9a590b00959376d180737ab0371af0954cda main/p/pulseaudio
libasound2-dev 1.2.6.1-1ubuntu1 c302d0f11457c4b95943b029520505613079ca6c34e2ae18ba1b4b53bf0de7df main/a/alsa-lib
libpipewire-0.3-dev 0.3.48-1ubuntu1 8f9595329971029484bb27ec4cd8c18f18b02facaa9d2211edd51a7024f4ec3b main/p/pipewire
libspa-0.2-dev 0.3.48-1ubuntu1 2f1bf81e91709ced5be704ff30e249b9871456a685ac415f15ea426b48f4dc2b main/p/pipewire
libudev-dev 249.11-0ubuntu3 1423f4c78806cab848c7dfc6cafbdb86f25c82ea8c66e08b69129544ca1a891d main/s/systemd
libdbus-1-dev 1.12.20-2ubuntu4 af7f5da3f63ff0126244015c6d8fcbdd345a55896d4d3168cea5413c8f6ab6f8 main/d/dbus
libx11-dev 2:1.7.5-1 4b06bfd5ad9409ade5dd873ddd732d1c1f90aa1581e545c432a60303b08e980e main/libx/libx11
x11proto-dev 2021.5-1 7cb2471a23ea50e197cec019d0596840b6ddd714e8deb75e427472e820e83548 main/x/xorgproto all
libxext-dev 2:1.3.4-1build1 3ecc871072ee30cdf166409b8e264c631b917f93bc340d54c0a47dec9cca2147 main/libx/libxext
libxrender-dev 1:0.9.10-1build4 aee8c60c7f381ec72ae559f43bc21533b7402fc28bbab3270a1c2583da5ef333 main/libx/libxrender
libxfixes-dev 1:6.0.0-1 2504131bb60678e238dc6dc9af244793263ee245d420b0e43e8f0243b26de024 main/libx/libxfixes
libxi-dev 2:1.8-1build1 0de737897ef7238346e7d6bcd40286c1f414b455f74470e8da4bf95dd8c8553d main/libx/libxi
libxcursor-dev 1:1.2.0-2build4 7f45bdccf60c15056a08aaac5ce46a88f415ccb20a1b78d933fbc7138463a4a9 main/libx/libxcursor
libxrandr-dev 2:1.5.2-1build1 c1a8e74cb5eac5c6d641fc3d366316143834a6bfdc486268546b0dc7faa17822 main/libx/libxrandr
libxss-dev 1:1.2.3-1build2 272d5c1d600630b4f047e9b6981fbd5b8dceb267deb007e442ca5e9f961d6c0c main/libx/libxss
libxtst-dev 2:1.2.3-1build4 4408b4d99d4afd6dfbdf26d2201c3a0ffaaa50bcc28a3d521b48d7102aa635a3 main/libx/libxtst
libxcb1-dev 1.14-3ubuntu3 ca0c2bb04bd1e21a9087f03b28ff9f3aa8f77eb7294dc5be867bc9336c8bc9cc main/libx/libxcb
libwayland-dev 1.20.0-1 43bd3587601d8ab0cd05325905244d847394246d8446fce6dc15c1b45c3ae3b8 main/w/wayland
libwayland-bin 1.20.0-1 247f2e05f272fe39c3142bef178ebc3020acfeb629f3aedb7cd58704d4e734f3 main/w/wayland
libxkbcommon-dev 1.4.0-1 91e5558fabc92f671146e5022256dd4334e095c910589d579c5cd33fe61a42ac main/libx/libxkbcommon
libegl-dev 1.4.0-1 2a1f5391086b08e84eafdc60243e49795e6182c3fe170b28c8abc4cd7026a2b1 main/libg/libglvnd
libgl-dev 1.4.0-1 6cda0891ca38204ab3a9a2a9279ecb99989ab100d6e48101306efce28f0759a2 main/libg/libglvnd
libdecor-0-dev 0.1.0-3build1 cb343b184e06f54e2fee380a54efc801b38f95866c2b30395505ffe951083755 main/libd/libdecor-0
EOF
}

be_urlenc() { local s="${1//+/%2B}"; printf '%s' "${s//\~/%7E}"; }

# Each be_* prints its progress; on failure it returns 1 with the reason in BE_WHY.
BE_WHY=""

# be_python <tools-cache> <download folder>: PORT_PY = tools-cache/python/bin/python3
be_python() {
    local cache="$1" dl="$2" py="$1/python/bin/python3" tmp="$1/python.tmp"
    if [ "$(cat "$cache/python/.ready" 2>/dev/null)" = "$BE_PY_FILE" ] && "$py" -I -c "import venv" 2>/dev/null; then
        PORT_PY="$py"; export PORT_PY; return 0
    fi
    mkdir -p "$dl"
    lh_get "Python 3.14.10 (37 MB)" "$BE_PY_SHA" "$dl/$BE_PY_FILE" \
        "https://github.com/astral-sh/python-build-standalone/releases/download/$BE_PY_TAG/$(be_urlenc "$BE_PY_FILE")" \
        || { BE_WHY="Python could not be downloaded (GitHub)"; return 1; }
    rm -rf "$tmp" && mkdir -p "$tmp" && tar -xzf "$dl/$BE_PY_FILE" -C "$tmp" \
        || { rm -rf "$tmp"; BE_WHY="unpacking Python failed"; return 1; }
    if ! "$tmp/python/bin/python3" -I -c "import venv, ensurepip, ssl, lzma, zlib" 2>/dev/null; then
        rm -rf "$tmp"; BE_WHY="the downloaded Python does not start on this system"; return 1
    fi
    rm -rf "$cache/python" && mv "$tmp/python" "$cache/python" && rmdir "$tmp"
    echo "$BE_PY_FILE" > "$cache/python/.ready"
    PORT_PY="$py"; export PORT_PY
    echo "  Python: tools-cache/python ($("$py" -V 2>&1), a portable build)"
    return 0
}

# be_sysroot <tools-cache> <download folder>: tools-cache/sysroot. Needs PORT_PY.
be_sysroot() {
    local cache="$1" dl="$2" sr="$1/sysroot" tmp="$1/sysroot.tmp" id name ver sha pool f debs=() h
    id="$(be_sysroot_table | cksum | cut -d' ' -f1)"
    if [ "$(cat "$sr/.ready" 2>/dev/null)" = "$id" ] && [ -f "$sr/usr/include/features.h" ]; then
        echo "  C/C++ headers and libraries: tools-cache/sysroot (Ubuntu 22.04's glibc $BE_GLIBC_MIN and GCC $BE_GCC_VER, already there)"
        return 0
    fi
    mkdir -p "$dl"
    while read -r name ver sha pool; do
        f="${name}_${ver}_amd64.deb"
        lh_get "$name $ver" "$sha" "$dl/$f" "$BE_UBUNTU/$pool/$(be_urlenc "$f")" "$BE_LAUNCHPAD/$(be_urlenc "$f")" \
            || { BE_WHY="downloading $f failed (Ubuntu's archive and Launchpad)"; return 1; }
        debs+=("$dl/$f")
    done < <(be_sysroot_table)
    rm -rf "$tmp"
    "$PORT_PY" -I "$BE_HERE/buildenv.py" deb "$tmp" "${debs[@]}" > "$cache/sysroot-unpack.log" 2>&1 \
        || { rm -rf "$tmp"; BE_WHY="unpacking the packages failed ($(tail -n 1 "$cache/sysroot-unpack.log"))"; return 1; }
    for h in usr/include/features.h usr/include/linux/limits.h "usr/include/c++/$BE_GCC_VER/vector" \
             "usr/lib/gcc/x86_64-linux-gnu/$BE_GCC_VER/crtbeginS.o" "usr/lib/gcc/x86_64-linux-gnu/$BE_GCC_VER/libstdc++.a" \
             usr/lib/x86_64-linux-gnu/Scrt1.o usr/lib/x86_64-linux-gnu/libc_nonshared.a lib/x86_64-linux-gnu/libc.so.6; do
        [ -e "$tmp/$h" ] || { rm -rf "$tmp"; BE_WHY="the unpacked packages have no $h"; return 1; }
    done
    rm -rf "$sr" && mv "$tmp" "$sr" && echo "$id" > "$sr/.ready"
    echo "  C/C++ headers and libraries: tools-cache/sysroot (Ubuntu 22.04's glibc $BE_GLIBC_MIN, Linux 5.15 headers, GCC $BE_GCC_VER's libstdc++; $(du -sm "$sr" | cut -f1) MB)"
    return 0
}

# be_cfg <tools-cache>: clang's .cfg files for the sysroot (<CFGDIR> = the .cfg's folder: the port's folder can be moved,
# and its name may hold spaces)
be_cfg() {
    printf '%s\n' '--sysroot=<CFGDIR>/../../sysroot' -static-libgcc > "$1/llvm/bin/clang.cfg"
    printf '%s\n' '--sysroot=<CFGDIR>/../../sysroot' -static-libgcc -static-libstdc++ > "$1/llvm/bin/clang++.cfg"
}

# be_sdl3_drivers <libSDL3.so>: the video and sound drivers a built SDL3 can load (SDL keeps the library names it
# dlopens as strings: "x11 wayland pulseaudio pipewire alsa", those it has)
be_sdl3_drivers() {
    local f="$1" out=""
    grep -aq 'libX11\.so\.6' "$f" && out="$out x11"
    grep -aq 'libwayland-client\.so\.0' "$f" && out="$out wayland"
    grep -aq 'libpulse\.so\.0' "$f" && out="$out pulseaudio"
    grep -aq 'libpipewire-0\.3\.so\.0' "$f" && out="$out pipewire"
    grep -aq 'libasound\.so\.2' "$f" && out="$out alsa"
    printf '%s' "${out# }"
}

# be_sdl3_headers: which of the headers SDL3's drivers are built from this system has (they come with its -dev / -devel
# packages; with this system's compiler SDL builds the drivers it finds headers for). A change (a -dev package
# installed since) builds SDL again.
be_sdl3_headers() {
    local h out=""
    for h in X11/Xlib.h X11/extensions/Xext.h X11/extensions/XInput2.h X11/extensions/Xrandr.h X11/Xcursor/Xcursor.h \
             wayland-client.h xkbcommon/xkbcommon.h pulse/pulseaudio.h pipewire-0.3/pipewire/pipewire.h alsa/asoundlib.h \
             libudev.h dbus-1.0/dbus/dbus.h libdecor-0/libdecor.h; do
        [ -f "/usr/include/$h" ] && out="$out $h"
    done
    printf '%s' "${out# }"
}

# be_sdl3_libs: which of the libraries SDL3's drivers load this system has (tools/buildenv.py devroot keeps the
# development files of those only, so with the sysroot toolchain they decide what SDL gets; one installed since, or
# gone, builds SDL again)
be_sdl3_libs() {
    local l d out=""
    for l in libX11.so.6 libXext.so.6 libXcursor.so.1 libXi.so.6 libXrandr.so.2 libXfixes.so.3 libXrender.so.1 \
             libXss.so.1 libXtst.so.6 libwayland-client.so.0 libwayland-cursor.so.0 libwayland-egl.so.1 libxkbcommon.so.0 \
             libEGL.so.1 libdecor-0.so.0 libpulse.so.0 libpipewire-0.3.so.0 libasound.so.2 libudev.so.1 libdbus-1.so.3; do
        for d in /usr/lib/x86_64-linux-gnu /lib/x86_64-linux-gnu /usr/lib64 /lib64 /usr/lib /lib; do
            [ -e "$d/$l" ] && { out="$out $l"; break; }
        done
    done
    printf '%s' "${out# }"
}

# be_sdl3_scanner <sdl3-dev folder>: the wayland-scanner SDL3's Wayland driver is generated with: jammy's (libwayland-bin,
# the same version as the headers) when it runs here (it needs libxml2.so.2 and libexpat.so.1), else this system's own;
# nothing when neither (SDL3 then has no Wayland driver: X11 only, which Wayland desktops run through Xwayland)
be_sdl3_scanner() {
    if [ -x "$1/usr/bin/wayland-scanner" ] && "$1/usr/bin/wayland-scanner" --version >/dev/null 2>&1; then
        printf '%s' "$1/usr/bin/wayland-scanner"
    else
        command -v wayland-scanner 2>/dev/null || true
    fi
}

# be_sdl3_dev <tools-cache>: tools-cache/sdl3-dev = the -dev packages above, unpacked for this system (made again each
# time SDL3 is built: which libraries the system has decides what is kept), and tools-cache/sdl3-dev/pkg-config (a
# pkg-config over those .pc files only: tools/buildenv.py pkgconfig, so the build needs no pkg-config here). Needs
# PORT_PY. Fails (BE_WHY) when a package could not be downloaded; SDL3 is then built from this system's headers.
be_sdl3_dev() {
    local cache="$1" dl="$1/dl" dev="$1/sdl3-dev" name ver sha pool arch f debs=()
    mkdir -p "$dl"
    while read -r name ver sha pool arch; do
        f="${name}_${ver#*:}_${arch:-amd64}.deb"
        lh_get "$name $ver" "$sha" "$dl/$f" "$BE_UBUNTU/$pool/$(be_urlenc "$f")" "$BE_LAUNCHPAD/$(be_urlenc "$f")" \
            || { BE_WHY="downloading $f failed (Ubuntu's archive and Launchpad)"; return 1; }
        debs+=("$dl/$f")
    done < <(be_sdl3_dev_table)
    rm -rf "$dev"
    "$PORT_PY" -I "$BE_HERE/buildenv.py" devroot "$dev" "${debs[@]}" > "$cache/sdl3-dev.log" 2>&1 \
        || { rm -rf "$dev"; BE_WHY="unpacking the -dev packages failed ($(tail -n 1 "$cache/sdl3-dev.log"))"; return 1; }
    printf '#!/bin/sh\nPORT_PKG_ROOT=%q exec %q -I %q pkgconfig "$@"\n' "$dev" "$PORT_PY" "$BE_HERE/buildenv.py" > "$dev/pkg-config"
    chmod +x "$dev/pkg-config"
    return 0
}

# be_sdl3_id <sdl3-dev folder>: what a built SDL3 depends on here (tools-cache/sdl3/.ready)
be_sdl3_id() {
    local have
    if [ "${PORT_TOOLCHAIN:-}" = sysroot ]; then have="libs:$(be_sdl3_libs | cksum | cut -d' ' -f1) scanner:$(be_sdl3_scanner "$1")"
    else have="$(be_sdl3_headers)"; fi
    printf '%s' "$BE_SDL3_VER $PORT_TOOLCHAIN $have dev:$(be_sdl3_dev_table | cksum | cut -d' ' -f1)"
}

# be_sdl3 <tools-cache> <SDL3 source folder>: PORT_SDL3_RUNTIME = tools-cache/sdl3/libSDL3.so.0 (built here). Needs
# PORT_CMAKE, PORT_NINJA, PORT_LLVM and PORT_TOOLCHAIN (tools/setup.sh step 2). With the sysroot toolchain SDL is
# compiled against the sysroot's glibc 2.35 (so it links into the game like the rest) and the -dev packages of
# be_sdl3_dev only (their headers and .pc files: nothing of /usr/include or of this system's pkg-config, GitHub #169),
# so it is built the same way on every distribution; with the system's toolchain, with the system's compiler and
# headers, then those -dev packages (a header this PC has wins). Every driver is a "shared" one: SDL loads its library
# at run time when the PC has it, so the library needs only glibc to start. Fails (BE_WHY) when it could not be built
# or has no video driver at all (no X11 or Wayland headers here); BE_SDL3_HAS names the drivers it has.
# SDL3's CMake stops on Linux when an optional X11 extension (Xcursor, Xrandr, XTest, ...) has no headers or no
# development library (it names the -D<option>=OFF to skip it); each one it names is turned off and it is configured
# again, so a PC with only part of the X11 development files still gets an X11 driver (without that extension).
# io_uring is off: SDL3's CMake looks for liburing.h in this system's /usr/include and, when it is there (Arch, CachyOS,
# or a liburing -dev package), compiles a file that needs it, which the sysroot toolchain does not see: the build failed.
# be_sdl3 builds through a link with a plain name when the port's folder name has a character the shell reads, like
# the ( ) of a second download "inFAMOUS2-port-v0.6.4-Linux-x64 (1)" (GitHub #179): SDL3's CMake writes its Wayland
# protocol rules without VERBATIM, so Ninja escapes only spaces and /bin/sh stops on the "(". The link goes away after.
be_sdl3() {
    local root="${1%/*}" link rc
    case "$root" in
        *[!A-Za-z0-9/._+-]*) ;;
        *) be_sdl3_build "$@"; return ;;
    esac
    link="${XDG_CACHE_HOME:-$HOME/.cache}/inf2-port-build/$(printf '%s' "$root" | cksum | cut -d' ' -f1)"
    case "$link" in *[!A-Za-z0-9/._+-]*) link="/tmp/inf2-port-build-$(id -u)-$(printf '%s' "$root" | cksum | cut -d' ' -f1)" ;; esac
    if ! { mkdir -p "${link%/*}" && ln -sfn "$root" "$link"; }; then be_sdl3_build "$@"; return; fi
    case "$2" in "$root"/*) set -- "$link/${1#"$root"/}" "$link/${2#"$root"/}" ;; *) set -- "$link/${1#"$root"/}" "$2" ;; esac
    be_sdl3_build "$@"; rc=$?
    case "${PORT_SDL3_RUNTIME:-}" in "$link"/*) PORT_SDL3_RUNTIME="$root/${PORT_SDL3_RUNTIME#"$link"/}"; export PORT_SDL3_RUNTIME ;; esac
    rm -f "$link"
    return $rc
}

be_sdl3_build() {
    local cache="$1" src="$2" d="$1/sdl3" b="$1/sdl3.build" log="$1/sdl3-build.log" id so cc cflags ldflags off="" opt n=0
    local dev="$1/sdl3-dev" devargs=() devinc="" scan
    id="$(be_sdl3_id "$dev")"
    if [ "$(cat "$d/.ready" 2>/dev/null)" = "$id" ] && [ -f "$d/libSDL3.so.0" ]; then
        BE_SDL3_HAS="$(be_sdl3_drivers "$d/libSDL3.so.0")"
        PORT_SDL3_RUNTIME="$d/libSDL3.so.0"; export PORT_SDL3_RUNTIME; return 0
    fi
    [ -f "$src/CMakeLists.txt" ] || { BE_WHY="no SDL3 source in $src"; return 1; }
    if be_sdl3_dev "$cache"; then
        devinc=" -idirafter \"$dev/usr/include\""
        devargs=(-DPKG_CONFIG_EXECUTABLE="$dev/pkg-config" -DCMAKE_INCLUDE_PATH="$dev/usr/include"
                 -DCMAKE_LIBRARY_PATH="$dev/usr/lib/x86_64-linux-gnu")
        scan="$(be_sdl3_scanner "$dev")"
        [ -z "$scan" ] || devargs+=(-DWAYLAND_SCANNER="$scan")
    else
        echo "  note: $BE_WHY; SDL3 is built from this PC's own development files"
    fi
    if [ "${PORT_TOOLCHAIN:-}" = sysroot ]; then
        cc="$PORT_LLVM/bin/clang"; cflags="${devinc# }"; ldflags="-fuse-ld=lld"
        [ -n "$cflags" ] || cflags="-idirafter /usr/include"   # (no -dev packages: this system's headers, as before)
    else
        cc="$(command -v cc || command -v gcc || command -v clang || true)"; cflags="${devinc# }"; ldflags=""
        [ -n "$cc" ] || { cc="$PORT_LLVM/bin/clang"; ldflags="-fuse-ld=lld"; }
    fi
    rm -rf "$b" "$d.tmp"
    while ! "$PORT_CMAKE" -S "$src" -B "$b" -G Ninja -DCMAKE_MAKE_PROGRAM="$PORT_NINJA" -DCMAKE_C_COMPILER="$cc" \
               -DCMAKE_C_FLAGS="$cflags" -DCMAKE_SHARED_LINKER_FLAGS="$ldflags" -DCMAKE_BUILD_TYPE=Release \
               -DCMAKE_INSTALL_PREFIX="$d.tmp" -DCMAKE_INSTALL_LIBDIR=lib \
               -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TEST_LIBRARY=OFF -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF \
               -DSDL_DEPS_SHARED=ON -DSDL_RPATH=OFF -DSDL_LIBURING=OFF -DSDL_VENDOR_INFO="inFAMOUS 2 port setup" "${devargs[@]}" $off > "$log" 2>&1; do
        opt="$(sed -n '/CMake Error/,$p' "$log" | grep -o -- '-DSDL_[A-Z0-9_]*=OFF' | head -n 1)"
        n=$((n + 1))
        case " $off " in *" $opt "*) opt="" ;; esac
        if [ -z "$opt" ] || [ $n -gt 20 ]; then
            rm -rf "$b" "$d.tmp"; BE_WHY="building SDL3 failed (tools-cache/sdl3-build.log: $(tail -n 1 "$log"))"; return 1
        fi
        off="$off $opt"; rm -rf "$b"
    done
    [ -z "$off" ] || echo "(turned off, no development files on this PC:$off)" >> "$log"
    if ! { "$PORT_CMAKE" --build "$b" && "$PORT_CMAKE" --install "$b"; } >> "$log" 2>&1; then
        rm -rf "$b" "$d.tmp"; BE_WHY="building SDL3 failed (tools-cache/sdl3-build.log: $(tail -n 1 "$log"))"; return 1
    fi
    so="$(readlink -f "$d.tmp/lib/libSDL3.so.0" 2>/dev/null)"
    [ -n "$so" ] && [ -f "$so" ] || { rm -rf "$b" "$d.tmp"; BE_WHY="the SDL3 build made no libSDL3.so.0"; return 1; }
    BE_SDL3_HAS="$(be_sdl3_drivers "$so")"
    case " $BE_SDL3_HAS " in
        *" x11 "*|*" wayland "*) ;;
        *) rm -rf "$b" "$d.tmp"; BE_WHY="SDL3 was built without a video driver (this PC has no X11 or Wayland headers)"; return 1 ;;
    esac
    rm -rf "$d" && mkdir -p "$d" && cp -f "$so" "$d/libSDL3.so.0" && rm -rf "$b" "$d.tmp"
    be_sdl3_id "$dev" > "$d/.ready"   # (after be_sdl3_dev: its wayland-scanner is there now)
    PORT_SDL3_RUNTIME="$d/libSDL3.so.0"; export PORT_SDL3_RUNTIME
    echo "  SDL3: tools-cache/sdl3 ($BE_SDL3_VER, built here; drivers: $BE_SDL3_HAS)"
    [ -z "$off" ] || echo "        without (no development files here):$(printf '%s' "$off" | sed 's/-DSDL_//g; s/=OFF//g')"
    return 0
}

# be_vulkan: 0 = a Vulkan driver is installed (the loader libvulkan.so.1 and a driver's ICD file)
be_vulkan() {
    local d ok=0 dirs="${XDG_DATA_DIRS:-/usr/local/share:/usr/share}:/usr/share:/usr/local/share:/etc:/run/opengl-driver/share"
    while IFS= read -r d; do
        [ -n "$d" ] && ls "$d"/vulkan/icd.d/*.json >/dev/null 2>&1 && { ok=1; break; }
    done < <(printf '%s\n' "${dirs//:/$'\n'}")
    [ $ok = 1 ] || return 1
    { ldconfig -p 2>/dev/null || /sbin/ldconfig -p 2>/dev/null; } | grep -q 'libvulkan\.so\.1 ' && return 0
    for d in /usr/lib/x86_64-linux-gnu /usr/lib64 /usr/lib /lib/x86_64-linux-gnu /run/opengl-driver/lib; do
        [ -e "$d/libvulkan.so.1" ] && return 0
    done
    return 1
}

BE_HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
