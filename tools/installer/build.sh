#!/bin/sh
# Builds the port's window on Linux into work/installer. Needs a C++17 compiler, pkg-config and SDL3's development files.
#   build.sh             with this system's compiler and SDL3 (SDL3_CFLAGS / SDL3_LIBS instead of pkg-config, CXX)
#   build.sh port        with what the port's setup got and built: tools-cache/llvm (glibc 2.35, no C++ library needed) and
#                        its own SDL3, which is put beside the program. So it runs on other PCs too. Setup does this.
#   build.sh [port] pictures   the test build in work/installer-pictures, which can save pictures of its pages
set -e
cd "$(dirname "$0")"
imgui=../../engine/third_party/imgui
out=../../work/installer
defs=""; port=0
for a in "$@"; do case "$a" in port) port=1 ;; pictures) defs=-DINF2_PICTURES; out=../../work/installer-pictures ;; *) echo "build.sh [port] [pictures]" >&2; exit 2 ;; esac; done
mkdir -p "$out"
if [ $port = 1 ]; then
    CXX="../../tools-cache/llvm/bin/clang++"; defs="$defs -Wno-deprecated-declarations"   # (one of the C++ library's own)
    SDL3_CFLAGS="-I../../deps/sdl3-src/include"
    lib=../../tools-cache/sdl3/libSDL3.so.0
    [ -f "$lib" ] || lib=../../work/port/build/libSDL3.so.0
    if [ -f "$lib" ]; then
        SDL3_LIBS="-fuse-ld=lld $lib -Wl,-rpath,\$ORIGIN"
        cp -f "$lib" "$out/libSDL3.so.0.new"; mv -f "$out/libSDL3.so.0.new" "$out/libSDL3.so.0"
    else    # (setup could not build one: the game uses this system's, so does the window)
        lib=$(PATH="$PATH:/sbin:/usr/sbin" ldconfig -p | awk '/libSDL3\.so\.0 .*x86-64/{print $NF; exit}')
        [ -n "$lib" ] || { echo "no SDL3 to build with" >&2; exit 1; }
        SDL3_LIBS="-fuse-ld=lld $lib -Wl,--allow-shlib-undefined"
        rm -f "$out/libSDL3.so.0"
    fi
fi
cflags=${SDL3_CFLAGS-$(pkg-config --cflags sdl3)}
libs=${SDL3_LIBS-$(pkg-config --libs sdl3)}
files="main.cpp steps.cpp plan.cpp settings.cpp comic.cpp fonts.cpp render_sdl.cpp lang.cpp ../../engine/libs/video/vk_overlay_lang.cpp
    $imgui/imgui.cpp $imgui/imgui_draw.cpp $imgui/imgui_tables.cpp $imgui/imgui_widgets.cpp"
objects="$out/obj"; mkdir -p "$objects"
pids=""; o=""
for f in $files; do       # all at once: seconds instead of a minute
    t="$objects/$(basename "$f" .cpp).o"; o="$o $(basename "$f" .cpp).o"
    # shellcheck disable=SC2086
    ${CXX:-c++} -std=c++17 -O2 -Wall -Wextra -DNDEBUG -DIMGUI_DISABLE_DEMO_WINDOWS -DIMGUI_DISABLE_DEBUG_TOOLS \
        -DIMGUI_DISABLE_FILE_FUNCTIONS -DIMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS $defs -isystem "$imgui" $cflags -c "$f" -o "$t" &
    pids="$pids $!"
done
for p in $pids; do wait "$p"; done
set --
for f in $o; do set -- "$@" "$objects/$f"; done
# (a new file under another name first: the window may be running)
# shellcheck disable=SC2086
${CXX:-c++} "$@" -o "$out/inFAMOUS 2.new" $libs
mv -f "$out/inFAMOUS 2.new" "$out/inFAMOUS 2"
echo "Built $out/inFAMOUS 2"
