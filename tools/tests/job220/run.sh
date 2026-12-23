#!/bin/sh
# Builds and runs job 220's test (a second). No game.
here=$(cd "$(dirname "$0")" && pwd)
cc=${CC:-clang}; command -v "$cc" >/dev/null 2>&1 || cc="/c/Program Files/LLVM/bin/clang.exe"
case "$(uname -s)" in MINGW*|MSYS*) [ -d /c/mingw64 ] && set_target="--target=x86_64-w64-mingw32 --sysroot=C:/mingw64 -static";; esac
out=${OUT:-$here/../../../work/tmp}; mkdir -p "$out"      # (this worktree's own: /tmp is shared)
"$cc" $set_target -std=gnu17 -O2 -msse4.1 -ffp-contract=off -Wall -Wno-unused-function -Wno-unknown-attributes -Wno-macro-redefined "$here/job220_endless_test.c" -o "$out/job220_endless_test.exe" \
    -I "$here/../../../engine/include" -lm || exit 1
"$out/job220_endless_test.exe" "$@"
