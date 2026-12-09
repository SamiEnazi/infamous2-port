#!/usr/bin/env bash
# inFAMOUS 2 native port -- Linux: one script for everything (launchers such as Quiver run this).
#   ./setup.sh                    first time: find your game, build it (15-60 min), then play;
#                                 after that: just play
#   ./setup.sh --setup            build (or rebuild after an update) without playing
#   ./setup.sh --play [...]       play only (tools/play.sh and its options)
#   ./setup.sh --disc <your game> [tools/setup.sh options]   say where your game is: the disc's folder (the one holding
#                                 PS3_GAME), the PSN version's NPUA80638 / NPEA00318 folder, its .pkg, or an .iso;
#                                 the PSN version also needs its license: --rap <file>.rap (or the .rap next to the game)
#   ./setup.sh --link-game        use your game folder where it is (no copy, 15 GB less; it has to be there to play)
#   ./setup.sh --copy-game        copy it into the port's folder (the default); the choice is remembered
#   ./setup.sh --pgo              (2026-12-07: ignored; every build is optimised with the release's profile and nothing
#                                 plays by itself. PORT_TRAIN_PGO=1 ./setup.sh --pgo = the old training on this PC)
#   ./setup.sh --find-disc        print the game setup would use (an earlier setup's, RPCS3's game list, or the PSN
#                                 version installed in RPCS3: dev_hdd0/game/NPUA80638 or NPEA00318)
#   ./setup.sh --check-game <path>   print the game a picked folder or file is (as --disc takes it); exit 1 if none
#   ./setup.sh --prepare --disc <folder> [--dry-run]   for launchers (recomplauncher.json, as Setup.exe --prepare):
#                                 build only, no message boxes, no desktop entry, Setup.exe's exit codes
#                                 (71 no PS3_GAME, 79 the build failed: play/setup.log); --game = --disc; --pgo trains
# PORT_SETUP_NO_BOX=1: no message boxes (the caller shows its own: tools/install_gui.sh, the double-click installer).
# The game is built from YOUR copy, here, once: nothing of the game is in this download. RPCS3 is not needed: the
# game's update and the PS3 firmware files come from Sony's own servers (or from RPCS3, when it has them).
# Your game folder is found in RPCS3's game list (games.yml) when you added it there, the PSN version in RPCS3's
# dev_hdd0/game; otherwise you are asked.
set -u -o pipefail
here="$(cd "$(dirname "$(readlink -f "$0")")" && pwd)"
cd "$here" || exit 1
exe="$here/work/port/build/Infamous2Recomp"
stamp="$here/work/setup-built-from"
withf="$here/work/launcher-built-with.txt"   # --prepare: what the build was made from (recomplauncher.json prepare.done)
current="$(cat "$here/port-version.txt" 2>/dev/null | tail -n 1)"

prepare=0; dry=0   # --prepare: a launcher's setup step (see the top)

say() { printf '%s\n' "$*"; }
gui_msg() {   # a message box when there is no terminal (a launcher started us), else the terminal
    if [ -t 1 ] || [ $prepare = 1 ] || [ -n "${PORT_SETUP_NO_BOX:-}" ]; then say "$1"; return; fi   # --prepare: the launcher shows the exit code's message
    # (zenity's text is Pango markup: a "&" or "<" in a folder name would hide the whole message)
    local m; m="$(printf '%s' "$1" | sed -e 's/&/\&amp;/g' -e 's/</\&lt;/g' -e 's/>/\&gt;/g')"
    if command -v zenity >/dev/null 2>&1; then zenity --info --title="inFAMOUS 2" --width=520 --text="$m" 2>/dev/null
    elif command -v kdialog >/dev/null 2>&1; then kdialog --title "inFAMOUS 2" --msgbox "$1" 2>/dev/null
    else say "$1"; fi
}

# The game folder: RPCS3's games.yml (AppImage/EmuDeck and Flatpak), the disc versions this port knows; else the
# digital (PSN) version installed in RPCS3 (dev_hdd0/game/<ID>, GitHub #124: its license is found by setup there too)
psn_folder() {   # psn_folder <folder>: the PSN version's title folder (PARAM.SFO of NPUA80638 / NPEA00318 + its EBOOT)
    [ -f "$1/PARAM.SFO" ] && [ -f "$1/USRDIR/EBOOT.BIN" ] && grep -qaE "NPUA80638|NPEA00318" "$1/PARAM.SFO" 2>/dev/null
}
find_disc() {
    local y line id path h
    for y in "$HOME/.config/rpcs3/games.yml" "$HOME/.var/app/net.rpcs3.RPCS3/config/rpcs3/games.yml"; do
        [ -f "$y" ] || continue
        while IFS= read -r line; do
            case "$line" in
                BCES01143:*|BCES01144:*|BCES01229:*|BCUS98125:*|BCAS20181:*)
                    path="${line#*:}"; path="${path#"${path%%[![:space:]]*}"}"
                    path="${path%\"}"; path="${path#\"}"; path="${path%\'}"; path="${path#\'}"; path="${path%/}"
                    if [ -f "$path/PS3_GAME/PARAM.SFO" ]; then printf '%s\n' "$path"; return 0; fi ;;
            esac
        done < "$y"
    done
    for h in "$HOME/.config/rpcs3/dev_hdd0" "$HOME/.var/app/net.rpcs3.RPCS3/config/rpcs3/dev_hdd0"; do
        for id in NPUA80638 NPEA00318; do psn_folder "$h/game/$id" && { printf '%s\n' "$h/game/$id"; return 0; }; done
    done
    return 1
}
# game_pick <path>: the game a picked folder or file is, as tools/setup.sh --disc takes it (it checks which game it is):
# the disc's folder (holding PS3_GAME; PS3_GAME itself picked: the folder above), the PSN version's title folder (also
# RPCS3's own folder: its dev_hdd0/game/<ID>), a .pkg or .iso file, the one game folder inside the picked one, else the
# one .pkg or .iso in it (a folder picker can't pick a file). Nothing and 1 when there is none.
game_pick() {
    local d="$1" c n=0 one="" f
    [ "$d" = "/" ] || d="${d%/}"
    [ -n "$d" ] || return 1
    if [ -f "$d" ]; then
        case "$d" in *.iso|*.ISO) printf '%s\n' "$d"; return 0 ;; esac
        [ "$(head -c 4 "$d" 2>/dev/null | od -An -tx1 | tr -d ' \n')" = 7f504b47 ] && { printf '%s\n' "$d"; return 0; }   # \x7fPKG
        return 1
    fi
    [ -f "$d/PS3_GAME/PARAM.SFO" ] && { printf '%s\n' "$d"; return 0; }
    [ "$(basename "$d")" = PS3_GAME ] && [ -f "$d/PARAM.SFO" ] && { dirname "$d"; return 0; }
    psn_folder "$d" && { printf '%s\n' "$d"; return 0; }
    for c in "$d/dev_hdd0/game/NPUA80638" "$d/dev_hdd0/game/NPEA00318" "$d/NPUA80638" "$d/NPEA00318"; do
        psn_folder "$c" && { printf '%s\n' "$c"; return 0; }
    done
    for c in "$d"/*/; do c="${c%/}"; { [ -f "$c/PS3_GAME/PARAM.SFO" ] || psn_folder "$c"; } && { n=$((n + 1)); one="$c"; }; done
    [ $n = 1 ] && { printf '%s\n' "$one"; return 0; }
    [ $n = 0 ] || return 1
    for f in "$d"/*.pkg "$d"/*.PKG "$d"/*.iso "$d"/*.ISO; do [ -f "$f" ] && { n=$((n + 1)); one="$f"; }; done
    [ $n = 1 ] && { printf '%s\n' "$one"; return 0; }
    return 1
}
# Prints the chosen folder, and nothing else, on stdout: the caller reads it with $(ask_disc). The question and
# every message go to stderr (GitHub #54: the question was printed on stdout, so it became the "folder").
ask_disc() {
    local d=""
    local text="Choose your inFAMOUS 2 game: the folder that holds PS3_GAME (your Europe or US disc's files), the PSN version's NPUA80638 / NPEA00318 folder, or the folder with its .pkg."
    if [ -t 0 ]; then
        say "$text" >&2; read -r -p "Game folder (or .pkg / .iso file): " d
        # typed or dragged into the terminal: quotes around it, a trailing space, ~ for the home folder
        d="${d#"${d%%[![:space:]]*}"}"; d="${d%"${d##*[![:space:]]}"}"
        case "$d" in \'*\') d="${d#\'}"; d="${d%\'}" ;; \"*\") d="${d#\"}"; d="${d%\"}" ;; esac
        case "$d" in "~") d="$HOME" ;; "~/"*) d="$HOME/${d#"~/"}" ;; esac
    elif command -v zenity >/dev/null 2>&1; then
        d="$(zenity --file-selection --directory --title="$text" 2>/dev/null | tail -n 1)"
    elif command -v kdialog >/dev/null 2>&1; then
        d="$(kdialog --getexistingdirectory "$HOME" --title "$text" 2>/dev/null | tail -n 1)"
    fi
    [ "$d" = "/" ] || d="${d%/}"
    [ -z "$d" ] && return 1
    game_pick "$d" && return 0
    [ -f "$(dirname "$d")/PS3_GAME/PARAM.SFO" ] && { dirname "$d"; return 0; }   # PS3_GAME itself was picked
    say "There is no game in: $d (no PS3_GAME folder, no PSN NPUA80638 / NPEA00318 folder, no .pkg or .iso)" >&2
    return 1
}

build() {
    local args=("$@") have_disc=0 have_pgo=0 a
    for a in "${args[@]}"; do
        [ "$a" = "--disc" ] && have_disc=1
        case "$a" in --pgo|--no-pgo) have_pgo=1 ;; esac
    done
    # "optimised for this PC" chosen before (work/setup-pgo): an update is built that way again
    [ $have_pgo = 0 ] && [ $prepare = 0 ] && [ -f "$here/work/setup-pgo" ] && args+=(--pgo)
    if [ $have_disc = 0 ]; then
        local disc=""
        # the folder an earlier setup linked (game/disc) is used again
        if [ -f "$here/game/disc/PS3_GAME/PARAM.SFO" ]; then disc="$(readlink -f "$here/game/disc")"
        elif [ -L "$here/game/disc" ]; then
            say "Your game folder is not there: $(readlink "$here/game/disc") (the game is used from it, not copied: is it on an SD card or drive that is not in?). Put it in and run setup again, or give the folder." >&2
        fi
        [ -z "$disc" ] && disc="$(find_disc)"
        [ -z "$disc" ] && disc="$(ask_disc)"
        if [ -z "$disc" ]; then
            gui_msg "Setup needs your inFAMOUS 2 game: the folder holding PS3_GAME, the PSN version's NPUA80638 / NPEA00318 folder or its .pkg. Run: ./setup.sh --disc <your game>"
            exit 2
        fi
        say "Your game folder: $disc"
        args=(--disc "$disc" "${args[@]}")
    fi
    mkdir -p "$here/work/logs" "$here/play"
    local failcode=1; [ $prepare = 1 ] && { failcode=79; args+=(--no-desktop); }
    rm -f "$stamp" "$withf"   # a build cut short never looks finished (--prepare's "Already built")
    say "Building inFAMOUS 2 from your copy (once; 15-60 minutes). The log: work/logs/setup.log"
    if ! bash "$here/tools/setup.sh" "${args[@]}" 2>&1 | tee "$here/work/logs/setup.log"; then
        cp -f "$here/work/logs/setup.log" "$here/play/setup.log" 2>/dev/null   # a launcher's Logs button opens play/
        gui_msg "Setup stopped. The reason is at the end of $here/work/logs/setup.log"
        exit $failcode
    fi
    cp -f "$here/work/logs/setup.log" "$here/play/setup.log" 2>/dev/null
    [ -x "$exe" ] || { gui_msg "Setup finished without the game program. See $here/work/logs/setup.log"; exit $failcode; }
    printf '%s\n' "$current" > "$stamp"
    [ -n "${built_with:-}" ] && printf '%s\n' "$built_with" > "$withf"
}

# Launchers start us the way they start Setup.exe on Windows (GitHub #44: "unknown option --prepare"):
# --prepare anywhere on the line, --game for --disc (also --game=<folder>, one argument: RecompLauncher's form for a copy
# it may leave out), --dry-run, --pgo (as Setup.exe --prepare --pgo: the training opens the game's window, so only when
# asked). --rap=/--disc-key= (Setup.exe's PSN license and disc key; GitHub #124) are handed to tools/setup.sh too.
# No game given: the one this folder keeps (game/disc). Built already from this version, this copy and these options:
# "progress 1 Already built" (a launcher runs this step again after every update and when an option changes).
for a in "$@"; do [ "$a" = "--prepare" ] && prepare=1; done
if [ $prepare = 1 ]; then
    rest=(); pgo=0
    while [ $# -gt 0 ]; do
        case "$1" in
            --prepare) ;;
            --dry-run) dry=1 ;;
            --game) rest+=(--disc) ;;
            --game=*|--disc=*) rest+=(--disc "${1#*=}") ;;
            --rap=*|--disc-key=*) rest+=("${1%%=*}" "${1#*=}") ;;
            --pgo) pgo=1; rest+=("$1") ;;
            *) rest+=("$1") ;;
        esac
        shift
    done
    set -- ${rest[@]+"${rest[@]}"}
    disc=""; prev=""; own=0
    for a in "$@"; do [ "$prev" = "--disc" ] && disc="${a%/}"; prev="$a"; done
    if [ -z "$disc" ] && [ -f "$here/game/disc/PS3_GAME/PARAM.SFO" ]; then disc="$(readlink -f "$here/game/disc")"; own=1; set -- --disc "$disc" "$@"; fi
    if [ -n "$disc" ] && [ $own = 0 ] && g="$(game_pick "$disc")"; then
        # (the picked folder made into the game, as tools/setup.sh --disc takes it)
        rest=(); prev=""; for a in "$@"; do if [ "$prev" = "--disc" ]; then rest+=("$g"); else rest+=("$a"); fi; prev="$a"; done
        set -- "${rest[@]}"; disc="$g"
    fi
    if [ -z "$disc" ] || ! game_pick "$disc" >/dev/null; then
        why="No game in: ${disc:-(none given)}. Pick the folder that holds PS3_GAME, the PSN version's NPUA80638 / NPEA00318 folder, or its .pkg."
        say "wrong-input game $why"   # RecompLauncher's Easy Setup goes back to the game's row
        say "$why"
        exit 71
    fi
    if [ $dry = 1 ]; then say "Dry run: the game folder is $disc. Nothing was built."; exit 0; fi
    src="$(readlink -f "$disc")"; [ $own = 1 ] && src=""
    built_with="pgo=$pgo source=$src"
    if [ -x "$exe" ] && [ "$(cat "$stamp" 2>/dev/null)" = "$current" ] && [ -f "$withf" ]; then
        had="$(cat "$withf")"
        if [ "${had%% source=*}" = "pgo=$pgo" ] && { [ -z "$src" ] || [ "$had" = "$built_with" ]; }; then
            say "progress 1 Already built"
            exit 0
        fi
    fi
    build "$@"
    say "Done."
    exit 0
fi

mode="auto"
case "${1:-}" in
    --setup) mode="setup"; shift ;;
    --play) mode="play"; shift ;;
    --find-disc)
        if [ -f "$here/game/disc/PS3_GAME/PARAM.SFO" ]; then readlink -f "$here/game/disc"; exit 0; fi
        find_disc; exit ;;
    --check-game) game_pick "${2:-}"; exit ;;
    -h|--help) sed -n '2,25p' "$0"; exit 0 ;;
    "") ;;
    *) mode="setup-then-play" ;;   # tools/setup.sh options, e.g. --disc <folder>
esac

case "$mode" in
    play)
        [ -x "$exe" ] || { say "The game isn't built yet: run ./setup.sh first."; exit 80; }   # Setup.exe --play's code
        exec bash "$here/tools/play.sh" "$@" ;;
    setup) build "$@"; say "Done. Play with ./setup.sh (or ./setup.sh --play)."; exit 0 ;;
    setup-then-play) build "$@"; exec bash "$here/tools/play.sh" ;;
    auto)
        # built, and from this version of the port: play; else build first (a new download, or an update)
        if [ -x "$exe" ] && [ "$(cat "$stamp" 2>/dev/null)" = "$current" ]; then exec bash "$here/tools/play.sh"; fi
        build; exec bash "$here/tools/play.sh" ;;
esac
