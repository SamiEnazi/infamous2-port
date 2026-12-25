#!/usr/bin/env bash
# Updates the port with its own updater (inf2.sh, v0.7.0 or newer) and packs a new AppImage in the current folder.
# Your saves and settings (~/.local/share/infamous2) are not touched.
#   ./update.sh [--rebuild] [<port folder>]     --rebuild: compile this version again, even when it is the newest
#     <port folder>  default: the one this script is in
set -euo pipefail
usage() { sed -n '2,5p' "$0"; }
main() {     # a function: bash has read all of it before the update replaces this file
    local here root="" rebuild=0 before ver out
    here="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
    while [ $# -gt 0 ]; do
        case "$1" in
            --rebuild) rebuild=1 ;;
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
    if [ $rebuild = 1 ]; then PORT_SETUP_NO_BOX=1 "$root/setup.sh" --setup --no-desktop
    else
        "$root/inf2.sh" update
        [ "$before" != "$(cat "$root/port-version.txt")" ] || { echo "Nothing to do: this is the newest version."; exit 0; }
    fi
    ver="$(sed -n 's/^Release \(v[0-9.]*\).*/\1/p' "$root/port-version.txt")"
    out="$PWD/inFAMOUS2-${ver:-local}-x86_64.AppImage"
    rm -f "$out.new"; "$here/build-appimage.sh" "$root" "$out.new"; mv -f "$out.new" "$out"
    echo "Ready: $out"
}
main "$@"; exit
