#!/usr/bin/env bash
# Updates the port with its own updater (inf2.sh, v0.7.0 or newer) and packs a new AppImage in the current folder.
# Your saves and settings (~/.local/share/infamous2) are not touched. If it was stopped or failed, run it again: it goes on.
#   ./update.sh [--rebuild] [<port folder>]     --rebuild: compile this version again, even when it is the newest
#     <port folder>  default: the one this script is in
#   ./update.sh --from <your AppImage> [<port folder>]
#     The old port folder is gone: unpack the newest Linux zip of the port into a new folder and run this there. It takes
#     your game out of your AppImage, builds the new version and packs it. The old AppImage stays as it is.
set -euo pipefail
usage() { sed -n '2,8p' "$0"; }
# from_appimage <AppImage> <port folder>: the game (and the first settings and mods) out of an AppImage of build-appimage.sh
from_appimage() {
    local app="$1" root="$2" size free
    command -v appimagetool >/dev/null || { echo "appimagetool is missing: https://github.com/AppImage/appimagetool" >&2; exit 1; }
    size=$(( $(stat -c %s "$app") / 1048576 )); free="$(df -Pm "$root" | awk 'NR == 2 { print $4 }')"
    [ "$free" -ge $((size * 5 / 2)) ] || { echo "not enough free space in $root: about $((size * 5 / 2)) MB needed, $free MB free" >&2; exit 1; }
    mkdir -p "$root/work"; tmp="$(mktemp -d "$root/work/from.XXXXXX")"; trap 'rm -rf "$tmp"' EXIT
    echo "Taking your game out of $app"
    (cd "$tmp" && for what in port/game port/seed; do "$app" --appimage-extract "$what" >/dev/null || exit 1; done) \
        || { echo "could not read $app" >&2; exit 1; }
    local in="$tmp/squashfs-root/port" d
    [ -f "$in/game/disc/PS3_GAME/PARAM.SFO" ] || { echo "no inFAMOUS 2 made by build-appimage.sh in $app" >&2; exit 1; }
    [ ! -d "$in/seed" ] || cp -an "$in/seed/." "$root/"
    mkdir -p "$root/game"
    for d in dev_hdd0 dev_flash disc; do      # the disc last: with it the game is complete
        [ ! -e "$in/game/$d" ] || { rm -rf "${root:?}/game/$d"; mv "$in/game/$d" "$root/game/$d"; }
    done
    rm -rf "$tmp"; trap - EXIT
}
main() {     # a function: bash has read all of it before the update replaces this file
    local here root="" from="" rebuild=0 before ver out todo
    here="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
    while [ $# -gt 0 ]; do
        case "$1" in
            --rebuild) rebuild=1 ;;
            --from) [ $# -ge 2 ] || { usage >&2; exit 2; }; from="$(readlink -f "$2")"; shift ;;
            -h|--help) usage; exit 0 ;;
            -*) usage >&2; exit 2 ;;
            *) [ -z "$root" ] || { usage >&2; exit 2; }; root="$1" ;;
        esac
        shift
    done
    root="$(readlink -f "${root:-$here/../..}")"
    [ -f "$root/inf2.sh" ] && [ -f "$root/port-version.txt" ] || { echo "not the port's folder, or not installed yet: $root" >&2; exit 2; }
    if pgrep -x Infamous2Recomp >/dev/null; then echo "Close the game first." >&2; exit 1; fi
    before="$(cat "$root/port-version.txt")"
    todo="$root/work/appimage-to-pack"     # the version from before, until the new AppImage is finished
    if [ -n "$from" ]; then
        [ -f "$from" ] && [ -x "$from" ] || { echo "not an AppImage that can be started: $from" >&2; exit 2; }
        [ ! -e "$root/game/disc" ] && [ ! -L "$root/game/disc" ] || { echo "This port folder has a game already: run update.sh without --from." >&2; exit 2; }
        from_appimage "$from" "$root"
        rebuild=0; echo "from an AppImage" > "$todo"
    fi
    if [ $rebuild = 0 ] && [ -e "$todo" ] && [ "$before" != "$(cat "$todo")" ]; then
        echo "Finishing the build, then packing."
        "$root/inf2.sh" install            # finishes the build; nothing to do when it was finished
    else
        # what would stop the packing is said now, not after the long build
        "$here/build-appimage.sh" --check "$root" "$PWD/.inFAMOUS2-check.AppImage" >/dev/null
        if [ $rebuild = 1 ]; then echo rebuild > "$todo"; PORT_SETUP_NO_BOX=1 "$root/setup.sh" --setup --no-desktop
        else
            echo "$before" > "$todo"
            "$root/inf2.sh" update
            [ "$before" != "$(cat "$root/port-version.txt")" ] || { rm -f "$todo"; echo "Nothing to do: this is the newest version."; exit 0; }
        fi
    fi
    ver="$(sed -n 's/^Release \(v[0-9.]*\).*/\1/p' "$root/port-version.txt")"
    out="$PWD/inFAMOUS2-${ver:-local}-x86_64.AppImage"
    rm -f "$out.new"; "$here/build-appimage.sh" "$root" "$out.new"; mv -f "$out.new" "$out"; rm -f "$todo"
    echo "Ready: $out"
}
main "$@"; exit
