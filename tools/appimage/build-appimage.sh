#!/usr/bin/env bash
# Packs a finished build of the inFAMOUS 2 PC port into one AppImage, for your own use on your own PCs.
# THE RESULT HOLDS YOUR GAME: never share it.
#   ./build-appimage.sh [--with-saves] [--runtime <file>] [<port folder> [<output.AppImage>]]
#     <port folder>  default: the one this script is in
#     --with-saves   your saves and trophies go in too (a new PC starts with them); default: a fresh start
#     --runtime      an AppImage runtime file; default: appimagetool gets it itself
# Needs: appimagetool, and the port built with its own Setup. About as much free space as the game takes.
set -euo pipefail
here="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
die() { echo "$*" >&2; exit 1; }
saves=0; rt=""; pos=()
while [ $# -gt 0 ]; do
    case "$1" in
        --with-saves) saves=1 ;;
        --runtime) [ $# -ge 2 ] || die "--runtime needs a file"; rt="$(readlink -f "$2")"; shift ;;
        -h|--help) sed -n '2,8p' "$0"; exit 0 ;;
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

D="$(mktemp -d "$root/work/AppDir.XXXXXX")"; trap 'rm -rf "$D"' EXIT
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
ARCH=x86_64 appimagetool "${opt[@]}" "$D" "$out"
echo "Done: $out"
echo "It holds your game: for your own PCs only, never share it."
