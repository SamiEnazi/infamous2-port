#!/usr/bin/env bash
# Packs a finished build of the inFAMOUS 2 PC port into one AppImage, for your own use on your own PCs.
# THE RESULT HOLDS YOUR GAME: never share it.
#   ./build-appimage.sh [--check] [--with-saves] [--runtime <file>] [<port folder> [<output.AppImage>]]
#     <port folder>  default: the one this script is in
#     --check        only look whether it can be packed (the build, appimagetool, free space); makes nothing
#     --with-saves   your saves and trophies go in too (a new PC starts with them); default: a fresh start
#     --runtime      an AppImage runtime file; default: appimagetool gets it itself
# Needs: appimagetool, and the port built with its own Setup. About as much free space as the game takes.
set -euo pipefail
here="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
die() { echo "$*" >&2; exit 1; }
saves=0; check=0; rt=""; pos=()
while [ $# -gt 0 ]; do
    case "$1" in
        --check) check=1 ;;
        --with-saves) saves=1 ;;
        --runtime) [ $# -ge 2 ] || die "--runtime needs a file"; rt="$(readlink -f "$2")"; shift ;;
        -h|--help) sed -n '2,9p' "$0"; exit 0 ;;
        -*) die "unknown option $1 (--help)" ;;
        *) pos+=("$1") ;;
    esac
    shift
done
root="$(readlink -f "${pos[0]:-$here/../..}")"
[ -f "$root/port-version.txt" ] && [ -f "$root/tools/play.sh" ] || die "not the port's folder: $root"
[ -x "$root/work/port/build/Infamous2Recomp" ] || die "the game isn't built yet: run the port's Setup first"
[ -f "$root/game/disc/PS3_GAME/PARAM.SFO" ] || die "no game in $root/game/disc"
command -v appimagetool >/dev/null || die "appimagetool is missing: https://github.com/AppImage/appimagetool"
ver="$(sed -n 's/^Release \(v[0-9.]*\).*/\1/p' "$root/port-version.txt")"
out="$(readlink -m "${pos[1]:-inFAMOUS2-${ver:-local}-x86_64.AppImage}")"
[ ! -e "$out" ] || die "already there: $out"
[ -d "$(dirname "$out")" ] && [ -w "$(dirname "$out")" ] || die "can't write to $(dirname "$out")"

# Free space, before the long work. The disc's files hardly compress, so the AppImage is at least about their size.
# The files are copied into the port's work folder first; where the file system can share the data, that takes no room.
D="$(mktemp -d "$root/work/AppDir.XXXXXX")"; made=""; trap 'rm -rf "$D"; [ -z "$made" ] || rm -f "$made"' EXIT
mb() { du -smLc "$@" 2>/dev/null | tail -n 1 | cut -f1; }
free() { df -Pm "$1" | awk 'NR == 2 { print $4 }'; }
need() { [ "$(free "$1")" -ge "$2" ] || die "not enough free space in $1: about $2 MB needed, $(free "$1") MB free"; }
pack=$(( $(mb "$root/game/disc") * 9 / 10 )); copy=0
cp --reflink=always "$(readlink -f "$root/game/disc/PS3_GAME/PARAM.SFO")" "$D/try" 2>/dev/null || copy="$(mb "$root/game/disc" "$root/game/dev_hdd0" "$root/game/dev_flash")"
rm -f "$D/try"
if [ "$(stat -c %d "$D")" = "$(stat -c %d "$(dirname "$out")")" ]; then need "$root/work" $((pack + copy))
else need "$root/work" "$copy"; need "$(dirname "$out")" "$pack"; fi
if [ $check = 1 ]; then echo "Ready to pack: $root"; exit 0; fi

P="$D/port"; mkdir -p "$P"/{work/port/build,engine/docs,tools,game,seed/game,seed/work}
c() { cp -a --reflink=auto "$@"; }
c "$here/AppRun" "$D/"; chmod +x "$D/AppRun"
c "$root"/work/port/build/{Infamous2Recomp,lib*.so*} "$P/work/port/build/"
for f in "$root"/work/port/build/*LICENSE*; do [ -e "$f" ] && c "$f" "$P/work/port/build/"; done
c "$root/work/EBOOT.elf" "$root/work/fw" "$P/work/"
c "$root/assets" "$root/LICENSE" "$root/README.md" "$root/port-version.txt" "$root/supporters.json" "$P/"
c "$root/engine/docs/input.example.toml" "$P/engine/docs/"
c "$root"/tools/{play.sh,saves_backup.sh,playlog_report.py,hitch_stacks.py,dlc_readme.txt} "$P/tools/"
c -L "$root/game/disc" "$P/game/"          # -L: setup --link-game makes it a link to the player's folder
c "$root/game/dev_hdd0" "$root/game/dev_flash" "$P/game/"
# the player's files, for the first start
for f in settings.ini mods.ini input.toml mods dlc hdtex; do [ -e "$root/$f" ] && c "$root/$f" "$P/seed/"; done
[ -d "$root/work/shader_cache" ] && c "$root/work/shader_cache" "$P/seed/work/"
echo appimage > "$P/seed/work/settings-moved-in.txt"
if [ $saves = 1 ]; then
    for f in game/gamedata spots.ini saves-backup; do [ -e "$root/$f" ] && c "$root/$f" "$P/seed/$f"; done
fi
icon="$root/game/disc/PS3_GAME/ICON0.PNG"
if ! { command -v magick >/dev/null && magick "$icon" -resize 256x256 -background none -gravity center -extent 256x256 "$D/infamous2.png"; }; then cp -L "$icon" "$D/infamous2.png"; fi
ln -s infamous2.png "$D/.DirIcon"
printf '%s\n' '[Desktop Entry]' Type=Application 'Name=inFAMOUS 2' 'Comment=inFAMOUS 2 PC port (your own copy)' Exec=AppRun Icon=infamous2 'Categories=Game;' Terminal=false > "$D/infamous2.desktop"
chmod -R u+rwX,go+rX "$D"
opt=(-n --comp zstd --mksquashfs-opt -b --mksquashfs-opt 256K --mksquashfs-opt -Xcompression-level --mksquashfs-opt 6)
[ -z "$rt" ] || opt+=(--runtime-file "$rt")
made="$out"       # stopped or failed: no half AppImage stays
ARCH=x86_64 appimagetool "${opt[@]}" "$D" "$out"
made=""
echo "Done: $out"
echo "It holds your game: for your own PCs only, never share it."
