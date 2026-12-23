#!/usr/bin/env bash
# The copy of the player's saves in saves-backup/<yyyyMMdd-HHmmss>/ (tools/saves_backup.ps1's Linux counterpart):
# tools/play.sh sources this before each session, "inf2 saves backup" (tools/inf2.py) runs it when asked. Only when the
# saves changed since the last copy: files.txt in each copy says what was in it.
#   backup_saves <port folder> [<how many copies stay; 0 = all of them>]
#   bash tools/saves_backup.sh <port folder> [<n>]      the same, on its own
# Prints "Saves backed up to <folder>" when it made one; 1 = the copy failed.
backup_saves() {
    local root="$1" keep="${2:-0}" saves bk sig last dst d
    saves="$root/game/gamedata/dev_hdd0/home/00000001/savedata"; bk="$root/saves-backup"
    [ -d "$saves" ] && [ -n "$(ls -A "$saves" 2>/dev/null)" ] || return 0
    sig="$(cd "$saves" && find . -type f -printf '%p|%s|%T@\n' | sort)"
    last="$(ls -1d "$bk"/[0-9]*/ 2>/dev/null | sort | tail -1)"
    [ -n "$last" ] && [ "$sig" = "$(cat "${last}files.txt" 2>/dev/null)" ] && return 0
    dst="$bk/$(date +%Y%m%d-%H%M%S)"
    while [ -e "$dst" ]; do sleep 1; dst="$bk/$(date +%Y%m%d-%H%M%S)"; done   # never over another copy
    mkdir -p "$dst" && cp -a "$saves/." "$dst/" && printf '%s' "$sig" > "$dst/files.txt" || return 1
    echo "Saves backed up to $dst"
    [ "$keep" -gt 0 ] || return 0
    ls -1d "$bk"/[0-9]*/ | sort -r | tail -n +$((keep + 1)) | while read -r d; do rm -rf -- "$d"; done
}
if [ "${BASH_SOURCE[0]}" = "$0" ]; then backup_saves "$@"; fi
