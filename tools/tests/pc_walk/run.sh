#!/bin/sh
# Builds and runs the scene walk's unit tests (a second or two). Arguments: .blk files of jobrec_extract.py, the ones of
# job 210 and of job 208 in any order (their names tell them apart).
here=$(cd "$(dirname "$0")" && pwd)
cc=${CC:-clang}; command -v "$cc" >/dev/null 2>&1 || cc="/c/Program Files/LLVM/bin/clang.exe"
# clang on a PC without Visual Studio's headers: MinGW's
case "$(uname -s)" in MINGW*|MSYS*) [ -d /c/mingw64 ] && set_target="--target=x86_64-w64-mingw32 --sysroot=C:/mingw64 -static";; esac
out=${OUT:-$here/../../../work/tmp}; mkdir -p "$out"      # (this worktree's own: /tmp is shared)
warn="-Wall -Wextra -Wno-unused-function -Wno-unused-parameter -Wno-unused-const-variable -Wno-deprecated-declarations -Wno-unknown-attributes -Wno-missing-field-initializers"
for t in pc_walk_test pc_walk_flat_test pc_walk_views_test; do
    "$cc" $set_target -O2 -msse4.1 -ffp-contract=off $warn ${SAN:+-fsanitize=$SAN} "$here/$t.c" -o "$out/$t.exe" -I "$here/../../../engine/include" -lm -lpthread || exit 1
done
tree=; flat=
for f in "$@"; do case "$(basename "$f")" in ovl208*) flat="$flat $f";; *) tree="$tree $f";; esac; done
"$out/pc_walk_views_test.exe" && "$out/pc_walk_test.exe" $tree && "$out/pc_walk_flat_test.exe" $flat
