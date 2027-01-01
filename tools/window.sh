#!/usr/bin/env bash
# The Linux side of the port's window (tools/installer, "inFAMOUS 2"): the window starts this script, and this script
# starts the port's own ones. It asks nothing; what the player decided comes with the command.
# The long ones (the window reads work/setup.log: setup.sh's own lines, and "whole: N% text"):
#   window.sh install <game or -> <key, license or -> <link|copy>   setup.sh; -: the game this folder has
#   window.sh update <appimage|->     inf2.sh update, then the player's AppImage too
#   window.sh appimage                an AppImage of the game in this folder (tools/appimage/build-appimage.sh)
# The short ones (the window reads lines like "name: value" from work/<command>-lines.txt):
#   window.sh look                    what this PC lacks, the player's AppImage, whether another folder's menu entry is there
#   window.sh online                  is there a newer version
#   window.sh check-game <game> [<key or license>]
#   window.sh packages                installs what is missing, as the installer's other windows do (pkexec)
#   window.sh appimage-is <file>      the AppImage the player showed
#   window.sh appimage-in <folder>    where the next one goes
#   window.sh trash-old               the AppImage before this one goes to the desktop's trash
#   window.sh report                  a zip of the logs, without the player's name and home folder
# And:  window.sh play                the game (tools/play.sh)
set -u
here="$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)"
cd "$here" || exit 1
title="inFAMOUS 2 Setup"; ui=window; failed=0; said=""; share=100; from=0
gb() { echo $(( ($1 + 536870912) / 1073741824 )); }
flat() { tr '\n' ' ' | sed 's/  */ /g; s/ *$//'; }
. "$here/tools/install_gui_more.sh"

# install_gui_more.sh's windows, answered here: the window has said before what is going to happen
ask() { return 0; }
menu() { [ "$failed" = 0 ] && echo make; }          # (its only list here: "Make it", once)
msg() {
    if [ "$1" = error ]; then failed=1; printf '== FAILED: %s\n' "$(printf '%s' "$2" | flat)"; else said="$(printf '%s' "$2" | flat)"; printf '%s\n' "$2" | sed 's/^/  /'; fi
}
ai_closed() { ! pgrep -x Infamous2Recomp >/dev/null 2>&1 || { msg error "The game is running. Save and close it first."; return 1; }; }
job() {   # job <log> <text> <percent's function or -> <stop or nostop> <command...>
    local out="$1" text="$2" how="$3" pid n=0 m pct line; shift 4
    mkdir -p "$(dirname "$out")"; : > "$out"
    echo "== $text"
    "$@" > "$out" 2>&1 < /dev/null &
    pid=$!
    while kill -0 "$pid" 2>/dev/null; do
        sleep 1
        if [ "$how" != - ]; then pct="$($how)"; [ "$pct" -lt 100 ] || pct=99; echo "  whole: $((from + pct * share / 100))% $text"; fi
    done
    wait "$pid"
}
pack() { ai_make || { [ $failed = 1 ] || echo "== FAILED: ${said:-The AppImage was not made.}"; exit 1; }; }

case "${1:-}" in
install)
    a=(--setup --no-pgo)
    [ "${2:--}" = - ] || a+=(--disc "$2")
    case "${3:--}" in -) ;; *.[rR][aA][pP]) a+=(--rap "$3") ;; *) a+=(--disc-key "$3") ;; esac
    case "${4:-}" in link) a+=(--link-game) ;; copy) a+=(--copy-game) ;; esac
    # (a menu entry that starts another folder's game stays as it is)
    [ ! -f "$apps/infamous2-port.desktop" ] || grep -qxF "Path=$here" "$apps/infamous2-port.desktop" || a+=(--no-desktop)
    rm -f "$here/work/skip-shaders"
    PORT_SETUP_NO_BOX=1 exec bash "$here/setup.sh" "${a[@]}" ;;
update)
    packs=0; [ "${2:-}" = appimage ] && ai_find && packs=1
    [ $packs = 0 ] || share=85
    out="$here/work/logs/update.log"; raw="$here/play/setup.log"; mark="$here/work/update-began"
    mkdir -p "$here/work/logs"; : > "$out"; : > "$mark"; rm -f "$here/work/skip-shaders"
    bash "$here/inf2.sh" update > "$out" 2>&1 < /dev/null &
    pid=$!; n=0; was=""; alive=1
    while [ $alive = 1 ]; do
        kill -0 "$pid" 2>/dev/null || alive=0       # (one more look after its end)
        [ $alive = 0 ] || sleep 1
        if [ "$raw" -nt "$mark" ]; then             # setup.sh's own lines: the steps
            m=$(wc -l < "$raw"); [ "$m" -ge $n ] || n=0
            [ "$m" = $n ] || sed -n "$((n + 1)),${m}p" "$raw"; n=$m
        fi
        line="$(grep -aE '^ *[0-9]+% ' "$out" | tail -n 1 | sed 's/^ *//')"
        if [ -n "$line" ] && [ "$line" != "$was" ]; then was="$line"; echo "  whole: $(( ${line%%%*} * share / 100 ))% ${line#*% }"; fi
    done
    wait "$pid"; rc=$?; rm -f "$mark"
    if [ $rc != 0 ]; then
        why="$(job_why "$out" 2 | flat)"
        grep -q '^== FAILED: ' "$raw" 2>/dev/null && [ $n -gt 0 ] || echo "== FAILED: ${why:-the update stopped}"
        exit $rc
    fi
    if [ $packs = 1 ]; then from=85; share=15; pack; fi ;;
appimage) pack ;;
play) exec bash "$here/tools/play.sh" ;;

look)
    sys_look
    if [ $sys_rc = 1 ]; then
        echo "result: missing"
        printf 'missing: %s\n' "$(printf '%s\n' "$sys_list" | sed -n 's/^MISSING: \([^:]*\):.*/\1/p' | paste -sd, | sed 's/,/, /g')"
        printf 'how: %s\n' "$(printf '%s\n' "$sys_say" | flat)"
        [ -n "$sys_cmd" ] && [ "${sys_cmd%% *}" != emerge ] && command -v pkexec >/dev/null 2>&1 && echo "button: yes"
    else echo "result: ok"; fi
    if ai_find; then
        echo "appimage: $ai_old"; echo "version: $ai_old_ver"
        if ai_newer; then echo "state: newer"; elif [ "$ai_old_ver" = "$(ai_ver)" ]; then echo "state: same"; else echo "state: older"; fi
    fi
    echo "next: $(ai_dir)"
    b="$(sed -n 1p "$here/work/appimage-before" 2>/dev/null)"
    [ -n "$b" ] && [ "$b" != "${ai_old:-}" ] && [ -f "$b" ] && command -v gio >/dev/null 2>&1 && { echo "before: $b"; echo "size: $(gb "$(stat -c %s "$b")") GB"; }
    command -v fusermount3 >/dev/null 2>&1 || command -v fusermount >/dev/null 2>&1 || echo "fuse: missing" ;;
online)
    upd_json="$(bash "$here/inf2.sh" status --online --json 2>/dev/null | tail -n 1)"; upd_json="${upd_json##*\"update\":}"
    echo "state: $(upd_field state)"; echo "latest: $(upd_field latest)" ;;
check-game)
    k=(); case "${3:-}" in "") ;; *.[rR][aA][pP]) k=(--rap "$3") ;; *) k=(--disc-key "$3") ;; esac
    out="$(bash "$here/inf2.sh" check --game "$2" ${k[@]+"${k[@]}"} 2>"$here/work/check-game-why.txt")"; rc=$?
    why="$(head -n 1 "$here/work/check-game-why.txt")"
    id="$(printf '%s\n' "$out" | sed -n 's/^ok  *Game: .*\[\([A-Z]*[0-9]*\)\].*/\1/p' | head -n 1)"
    echo "title: $id"
    case "$id" in BCUS*) echo "region: USA" ;; BCES*) echo "region: Europe" ;; BCJS*) echo "region: Japan" ;; BCAS*) echo "region: Asia" ;;
                  NPUA*) echo "region: USA, PSN" ;; NPEA*) echo "region: Europe, PSN" ;; esac
    case $rc in
        0) echo "result: ok" ;;
        84) echo "result: needs"; echo "needs: disc-key"; echo "problem: ${why#*: }" ;;
        85) echo "result: needs"; echo "needs: rap"; echo "problem: ${why#*: }" ;;
        71|72|73|74|75|76) echo "result: no"; echo "problem: ${why#*: }" ;;
        *) echo "result: ok"; echo "note: $why" ;;         # (about this PC, not about the game)
    esac ;;
packages) sys_look; [ $sys_rc != 1 ] || { sys_install && sys_look; }; [ $sys_rc != 1 ] || { [ $failed = 1 ] || echo "== FAILED: ${said:-Something is still missing.}"; exit 1; } ;;
appimage-is) [ -f "${2:-}" ] && ai_mine "$2" ;;
appimage-in) [ -d "${2:-}" ] && [ -w "$2" ] && printf '%s\n' "${2%/}" > "$here/work/appimage-folder" ;;
trash-old)
    b="$(sed -n 1p "$here/work/appimage-before" 2>/dev/null)"; ai_find
    case "$b" in "$ai_old"|"") exit 1 ;; /*.AppImage) ;; *) exit 1 ;; esac
    gio trash -- "$b" && rm -f "$here/work/appimage-before" ;;
report)
    f="$(bash "$here/inf2.sh" logs bundle 2>&1 | grep -oE '/.*\.zip' | tail -n 1)"
    [ -n "$f" ] && [ -f "$f" ] || exit 1
    echo "file: $f"; echo "link: https://github.com/SamiEnazi/infamous2-port/issues/new" ;;
*) sed -n '2,20p' "$0"; exit 2 ;;
esac
