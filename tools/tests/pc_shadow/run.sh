#!/bin/sh
# Builds and runs the kept shadow maps' job tests (a second). Arguments: .blk files of tools/tests/pc_walk/jobrec_extract.py,
# the ones of job 210 and of job 208 in any order (their names tell them apart).
here=$(cd "$(dirname "$0")" && pwd)
cc=${CC:-clang}; command -v "$cc" >/dev/null 2>&1 || cc="/c/Program Files/LLVM/bin/clang.exe"
case "$(uname -s)" in MINGW*|MSYS*) [ -d /c/mingw64 ] && set_target="--target=x86_64-w64-mingw32 --sysroot=C:/mingw64 -static";; esac
out=${OUT:-$here/../../../work/tmp}; mkdir -p "$out"
warn="-Wall -Wextra -Wno-unused-function -Wno-unused-parameter -Wno-unused-const-variable -Wno-deprecated-declarations -Wno-unknown-attributes -Wno-missing-field-initializers"
for m in 210 208; do
    "$cc" $set_target -O2 -msse4.1 -ffp-contract=off $warn -DTEST_$m ${SAN:+-fsanitize=$SAN} "$here/pc_shadow_jobs_test.c" -o "$out/pc_shadow_jobs_$m.exe" -I "$here/../../../engine/include" -lm || exit 1
done
tree=; flat=
for f in "$@"; do case "$(basename "$f")" in ovl208*) flat="$flat $f";; *) tree="$tree $f";; esac; done
"$out/pc_shadow_jobs_210.exe" $tree && "$out/pc_shadow_jobs_208.exe" $flat
