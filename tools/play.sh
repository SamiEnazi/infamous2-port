#!/usr/bin/env bash
# Play the native Linux build of inFAMOUS 2 (tools/play.ps1's Linux counterpart).
#   tools/play.sh [--fullscreen] [--volume 0-100] [--fps N] [--spu-lighting] [--no-log] [--no-hud]
#                 [--no-kbm] [--trace] [--exe <path>] [--wayland]
# In the game: F1 FPS counter, F2 (or hold L3+R3) the PC settings menu, Alt+Enter / F11 fullscreen,
# F9 marks a slow moment in the session log. The menu saves to settings.ini in the port's folder (v0.6.0: with
# mods.ini, spots.ini and the shader cache in work/shader_cache, so the folder can be moved or copied and plays the
# same; the files of ~/.config/infamous2-port are copied in once); --fps / --volume / --fullscreen given here win
# over it for this session.
# Controls: any controller SDL knows (buttons by position, as on a PlayStation pad); keyboard + mouse
# (WASD, mouse = camera after a click in the window, right button = aim, left = R1, Space = Cross,
# Shift = Circle, F = Square, Q = Triangle, Esc = START / pause; F2 or Alt+Tab frees the mouse). Remapping: input.toml in
# the project folder (made on the first start from engine/docs/input.example.toml).
# Every session gets play/<date-time>/ (stdout.log, stderr.log, playlog.tsv, summary.txt); your
# saves (game/gamedata/dev_hdd0/home/00000001/savedata) are copied to saves-backup/<date-time>/
# before each session when they changed (the newest 20 copies are kept).
set -u
root="$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)"
exe="$root/work/port/build/Infamous2Recomp"
fullscreen=0; volume=""; fps=""; spulight=0; nolog=0; nohud=0; nokbm=0; trace=0; wayland=0
while [ $# -gt 0 ]; do
    case "$1" in
        --fullscreen) fullscreen=1 ;;
        --wayland) wayland=1 ;;   # a Wayland desktop: never start the game again through X11 (see x11_watch)
        --volume) volume="$2"; shift ;;
        --fps) fps="$2"; shift ;;
        --spu-lighting) spulight=1 ;;
        --no-log) nolog=1 ;;
        --no-hud) nohud=1 ;;
        --no-kbm) nokbm=1 ;;
        --trace) trace=1 ;;
        --exe) exe="$2"; shift ;;
        -h|--help) sed -n '2,15p' "$0"; exit 0 ;;
        *) echo "unknown option $1 (--help)"; exit 2 ;;
    esac
    shift
done
game="$root/game"

# tell <text>: said on the terminal, and in a message box when there is none (the Play launcher, the menu entry)
tell() {
    printf '%s\n' "$1"
    [ -t 1 ] && return 0
    [ -n "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ] || return 0
    if command -v zenity >/dev/null 2>&1; then
        zenity --error --title="inFAMOUS 2" --width=560 --text="$(printf '%s' "$1" | sed -e 's/&/\&amp;/g' -e 's/</\&lt;/g' -e 's/>/\&gt;/g')" 2>/dev/null
    elif command -v kdialog >/dev/null 2>&1; then kdialog --title "inFAMOUS 2" --error "$1" 2>/dev/null; fi
    return 0
}
[ -x "$exe" ] || { tell "inFAMOUS 2 isn't built yet: double-click Install inFAMOUS 2 in this folder, or run ./setup.sh.
(Missing: $exe)"; exit 1; }
# Your game folder (GitHub issue #13): game/disc is a link to it with its full path (setup --link-game, or a setup
# before v0.6.0; else game/disc is a copy). A game folder kept inside the port's folder (or beside it) keeps the OLD
# path in the link when the port's folder is renamed or moved: the game then shows its intro logos and a black screen.
# Find it at the new place and link it again; else the same game (the title the port was built for) in RPCS3's game
# list or an Emulation/roms/ps3 folder (EmuDeck: the Deck's own storage or any SD card); else say why.
if [ -L "$game/disc" ] && [ ! -f "$game/disc/PS3_GAME/PARAM.SFO" ]; then
    old="$(readlink "$game/disc")"; old="${old%/}"; found=""
    for base in "$root" "$(dirname "$root")"; do
        tail="${old#/}"
        while [ -z "$found" ] && [[ "$tail" == */* ]]; do
            tail="${tail#*/}"
            if [ "$base/$tail" != "$old" ] && [ -f "$base/$tail/PS3_GAME/PARAM.SFO" ]; then found="$base/$tail"; fi
        done
        [ -n "$found" ] && break
    done
    # the drive it is on: /run/media/<user>/<card> (SteamOS, KDE, GNOME), /media/..., /mnt/<drive>
    drive=""
    case "$old" in
        /run/media/*/*) drive="$(printf '%s' "$old" | cut -d/ -f1-5)" ;;
        /media/*/*) drive="$(printf '%s' "$old" | cut -d/ -f1-4)" ;;
        /mnt/*) drive="$(printf '%s' "$old" | cut -d/ -f1-3)" ;;
    esac
    gone_drive=0
    if [ -n "$drive" ]; then
        if command -v mountpoint >/dev/null 2>&1; then mountpoint -q "$drive" 2>/dev/null || gone_drive=1
        elif [ ! -d "$drive" ]; then gone_drive=1; fi
    fi
    if [ -z "$found" ] && [ $gone_drive = 0 ]; then
        title=""   # the game the port was built for: its update folder in game/dev_hdd0/game
        for t in "$game"/dev_hdd0/game/*/USRDIR/EBOOT.BIN; do
            t="${t%/USRDIR/EBOOT.BIN}"; t="${t##*/}"; case "$t" in *_INSTALL|"*") ;; *) title="$t" ;; esac
        done
        if [ -n "$title" ]; then
            for c in $(for y in "$HOME/.config/rpcs3/games.yml" "$HOME/.var/app/net.rpcs3.RPCS3/config/rpcs3/games.yml"; do
                           [ -f "$y" ] && sed -n "s/^$title:[[:space:]]*//p" "$y" | tr -d "\"'" | sed 's#/*$##' | tr ' ' '\001'
                       done) "$HOME"/Emulation/roms/ps3/* /run/media/*/Emulation/roms/ps3/* /run/media/*/*/Emulation/roms/ps3/*; do
                c="$(printf '%s' "$c" | tr '\001' ' ')"
                if [ -f "$c/PS3_GAME/PARAM.SFO" ] && grep -qa "$title" "$c/PS3_GAME/PARAM.SFO" 2>/dev/null; then found="$(readlink -f "$c")"; break; fi
            done
        fi
    fi
    if [ -n "$found" ]; then
        rm -f "$game/disc" && ln -s "$found" "$game/disc"      # the link only, never your game
        echo "Your game folder moved (it was $old): game/disc links to $found now."
    elif [ $gone_drive = 1 ]; then
        tell "Your game folder is on a drive that is not there now (an SD card or USB drive?):
$old

The game is used from that folder (it was not copied into the port's folder). Put the card or drive in, wait until it shows up in the file manager, then start the game again.

(To keep a copy of the game in the port's folder instead: ./setup.sh --copy-game.)"
        exit 1
    else
        tell "Your game folder is not where it was: game/disc points to $old, and that folder is gone.
Move it back there, or run Install inFAMOUS 2 again (or ./setup.sh --disc <your game folder>) and choose it."
        exit 1
    fi
fi
# The game's files (GitHub #9/#13): the main archives must be there and start with "PSAR" (a copy still
# encrypted, or one missing core/music.psarc, ended in a black screen after the intro).
psarc="$game/disc/PS3_GAME/USRDIR/cache/psarc"
if [ -d "$game/disc/PS3_GAME" ]; then
    for f in core.psarc music.psarc; do
        if [ ! -f "$psarc/$f" ]; then
            tell "Your game folder is missing some of the game's files: $f (in PS3_GAME/USRDIR/cache/psarc).
Copy the complete game folder again (the one with PS3_GAME), then start the game again."
            exit 1
        fi
    done
    for f in core.psarc music.psarc install1/infamous1.psarc_s install2/infamous2.psarc_s; do
        if [ -f "$psarc/$f" ] && [ "$(head -c 4 "$psarc/$f")" != "PSAR" ]; then
            tell "Your game's files can't be read: $f doesn't start like a game archive.
The copy is still encrypted or damaged. The port needs a decrypted copy of the game folder,
the same kind RPCS3 uses for a disc game."
            exit 1
        fi
    done
fi
out="$root/play/$(date +%Y%m%d-%H%M%S)"
mkdir -p "$out" "$game/gamedata"

# --- saves: a copy before every session in which they changed ---------------------------------
saves="$game/gamedata/dev_hdd0/home/00000001/savedata"
bk="$root/saves-backup"
if [ -d "$saves" ] && [ -n "$(ls -A "$saves" 2>/dev/null)" ]; then
    sig="$(cd "$saves" && find . -type f -printf '%p|%s|%T@\n' | sort)"
    last="$(ls -1d "$bk"/*/ 2>/dev/null | sort | tail -1)"
    if [ -z "$last" ] || [ "$sig" != "$(cat "${last}files.txt" 2>/dev/null)" ]; then
        dst="$bk/$(date +%Y%m%d-%H%M%S)"
        mkdir -p "$dst" && cp -a "$saves/." "$dst/" && printf '%s' "$sig" > "$dst/files.txt" && echo "Saves backed up to $dst"
        ls -1d "$bk"/*/ | sort -r | tail -n +21 | while read -r d; do rm -rf -- "$d"; done
    fi
fi

# --- controls file and mods folder --------------------------------------------------------------
toml="$root/input.toml"
if [ ! -f "$toml" ] && [ -f "$root/engine/docs/input.example.toml" ]; then
    cp "$root/engine/docs/input.example.toml" "$toml" && echo "Made input.toml (your controls) from the example."
fi
mods="$root/mods"
mkdir -p "$mods"
[ -f "$mods/README.txt" ] || cat > "$mods/README.txt" <<'EOF'
inFAMOUS 2 mods go here: one folder per mod, the folder with the mod's mod.json in it.

Mods made for the inFAMOUS Mod Manager work as they are: unzip the mod into this folder
(e.g. mods/Red Jacket/mod.json) and start the game. Your game files are never changed: the port
hands the game the mod's files in their place.

In the game, F2 > Mods lists them: turn each one on or off and pick its options there. Changes apply
the next time the game starts ("Restart to apply" does that at once).
EOF

# DLC (GitHub #48, #56): the "dlc" folder. The game's unlock files (*.edat) put there, in it or in subfolders, are
# copied to where the game opens them (game/dev_hdd0/game/<ID>/USRDIR/dlc/ulf, lower-case names: the game opens
# lower-case), only when missing or different. tools/setup.sh copies RPCS3's the same way. Never stops the game.
mkdir -p "$root/dlc" 2>/dev/null
[ -f "$root/dlc/README.txt" ] || cp "$root/tools/dlc_readme.txt" "$root/dlc/README.txt" 2>/dev/null
for td in "$game"/dev_hdd0/game/*/; do
    td="${td%/}"
    case "$td" in *_INSTALL) continue ;; esac
    [ -f "$td/USRDIR/EBOOT.BIN" ] || continue
    ulf="$td/USRDIR/dlc/ulf"; nnew=0
    while IFS= read -r f; do
        name="$(basename "$f")"; dst="$ulf/${name,,}"
        if ! cmp -s "$f" "$dst"; then
            mkdir -p "$ulf" && rm -f "$dst" "$dst.dec" && cp "$f" "$dst" && chmod u+rw "$dst" && nnew=$((nnew + 1))
        fi
    done < <(find "$root/dlc" -type f -iname '*.edat' 2>/dev/null | sort)
    have=0; lic=0
    while IFS= read -r f; do
        have=$((have + 1))
        # the license kind in the file's header: 3 = free; 1 or 2 = bound to a license (.rap)
        if [ "$(head -c 3 "$f" 2>/dev/null)" = NPD ]; then
            case "$(od -An -tu1 -j11 -N1 "$f" 2>/dev/null | tr -d ' ')" in 1|2) lic=$((lic + 1)) ;; esac
        fi
    done < <(find "$td/USRDIR/dlc" -type f -iname '*.edat' 2>/dev/null)
    line="DLC: none in game/dev_hdd0/game/$(basename "$td")/USRDIR/dlc (optional: put your DLC's *.edat files in the dlc folder)"
    [ $have -gt 0 ] && line="DLC: $have unlock file(s) in game/dev_hdd0/game/$(basename "$td")/USRDIR/dlc"
    [ $nnew -gt 0 ] && line="$line ($nnew new from the dlc folder)"
    [ $lic -gt 0 ] && line="$line ($lic bound to a license (.rap): they unlock as they are, no need to decrypt them)"
    echo "$line"
    # (GitHub #183) the skins' models are in the update's archives (tools/port_paths.ps1, Get-BadUpdateArchives):
    # without a readable patch1.psarc_s a picked skin is invisible
    bad=""
    for n in patch1 patch3 patch4; do
        [ "$(head -c 4 "$td/USRDIR/patch/psarc/$n.psarc_s" 2>/dev/null)" = PSAR ] || bad="${bad:+$bad, }$n.psarc_s"
    done
    if [ $have -gt 0 ] && [ -n "$bad" ]; then
        echo "DLC: game/dev_hdd0/game/$(basename "$td")/USRDIR/patch/psarc lacks a readable $bad: the game's update is incomplete." \
             "Most DLC skins (Kevin Butler, Reaper, the amps) are in patch1.psarc_s; picked without it, Cole is invisible." \
             "Install the game's last update (RPCS3: File > Install Packages) and run setup again."
    fi
done

flash="$game/dev_flash"
[ -d "$flash/sys" ] || flash="${PORT_DEV_FLASH:-${XDG_CONFIG_HOME:-$HOME/.config}/rpcs3/dev_flash}"
defaults="PS3RECOMP_FPS_CAP=60;PS3_AUDIO_VOLUME=100;PS3RECOMP_RENDER_SCALE=1.5;PS3RECOMP_SOFT_SHADOWS=2;PS3RECOMP_SSAO=2;"
defaults+="PS3RECOMP_SSAO_STRENGTH=125;PS3RECOMP_LIGHT_DITHER=1;PS3RECOMP_FX_RES=full;PS3RECOMP_SHARPEN=0.1"
# (au2, 2026-11-30) the host's audio path (the mixer and SDL's device thread) in SCHED_RR through RealtimeKit: 0 xruns in
# 3 of 3 stressed fights (vs 2 of 6 runs with xruns at nice -15), no fps cost (-0.34 %, SE 1.13, 4 rounds); a launcher
# default, so the environment and settings.ini still win (PS3_AUDIO_PRIO=1 = nice PS3_AUDIO_PRIO_NICE, 0 = neither)
defaults+=";PS3_AUDIO_PRIO=2"
# Steam Deck (confirmed by a player, #24): its 1280x800 screen and small GPU -- the PS3's 720p, fullscreen (the menu's
# settings.ini still wins over these defaults)
if [ "$(cat /sys/devices/virtual/dmi/id/board_vendor 2>/dev/null)" = Valve ]; then
    defaults="${defaults/PS3RECOMP_RENDER_SCALE=1.5/PS3RECOMP_RENDER_SCALE=1.0};PS3RECOMP_VK_FULLSCREEN=1"
fi
# everything in the port's folder (v0.6.0); an older version's files copied in once (they stay where they were)
if [ ! -f "$root/work/settings-moved-in.txt" ]; then
    oldcfg="${XDG_CONFIG_HOME:-$HOME/.config}/infamous2-port"; took=""
    for f in settings.ini mods.ini spots.ini; do
        if [ -f "$oldcfg/$f" ] && [ ! -f "$root/$f" ]; then cp -p "$oldcfg/$f" "$root/$f" && took="$took $f"; fi
    done
    oldsc="${XDG_CACHE_HOME:-$HOME/.cache}/ps3recomp/shader_cache"
    if [ ! -d "$root/work/shader_cache" ]; then
        for d in "$oldsc"/inFAMOUS*; do [ -d "$d" ] && cp -a "$d" "$root/work/shader_cache" && took="$took shader-cache" && break; done
    fi
    [ -n "$took" ] && echo "Your settings are kept in this folder now: copied in$took (those files stay where they were)."
    mkdir -p "$root/work" && echo "$(date '+%F %T')$took" > "$root/work/settings-moved-in.txt"
fi
# (update-clean) the after-update settings rules (tools/after_update.py: test lines a later version made pointless), when
# work/after-update.txt says they have not run for this settings.ini yet (one that came in after setup: a launcher's
# copy of the player's files, or the ~/.config one just above). Two small file reads otherwise.
if [ -z "${PS3_OVERLAY_INI+x}" ] && [ -f "$root/settings.ini" ] && [ -f "$root/tools/after_update.py" ]; then
    au_have=$(sed -n 's/^settings_level=\([0-9]*\).*/\1/p' "$root/work/after-update.txt" 2>/dev/null | head -n 1)
    au_want=$(sed -n 's/^LEVEL = \([0-9]*\).*/\1/p' "$root/tools/after_update.py" | head -n 1)
    au_py="$root/tools-cache/python/bin/python3"
    if [ "${au_have:-0}" -lt "${au_want:-0}" ] 2>/dev/null && [ -x "$au_py" ]; then
        "$au_py" -I "$root/tools/after_update.py" --root "$root" --settings-only || true
    fi
fi
[ -n "${PS3_OVERLAY_INI+x}" ] || export PS3_OVERLAY_INI="$root/settings.ini" PS3_CHEATS_SPOTS="$root/spots.ini" PS3_GAME_MODS_STATE="$root/mods.ini"
[ -n "${PS3RECOMP_VK_SHADER_CACHE+x}" ] || export PS3RECOMP_VK_SHADER_CACHE="$root/work/shader_cache"
if ! grep -qw sse4_2 /proc/cpuinfo 2>/dev/null; then   # (cpu-compat) no AVX2 is fine: the v2 build runs there
    tell "This PC's CPU is too old for the game: it needs SSE4.2 (Intel Core from 2009, AMD from 2011 or newer)."; exit 1
fi
export PS3_VFS_ROOT="$game/disc" PS3_HDD0_ROOT="$game/dev_hdd0" PS3_DEV_FLASH="$flash" \
       PS3_GAMEDATA_ROOT="$game/gamedata" PS3_TITLE="inFAMOUS 2" PS3_GAME_MODS_DIR="$mods" \
       PS3_LAUNCHER_RESTART=1 GCM_SEMA_ACQUIRE=1 GCM_SEMA_ACQUIRE_MS=200 GCM_PARK_GRACE_MS=1000 \
       PS3RECOMP_VK_WINDOW=1 PS3RECOMP_VK_GUEST_PROGRAMS=1 PS3_VERBOSE="${PS3_VERBOSE:-0}" \
       PS3_OVERLAY_DEFAULTS="$defaults" \
       SDL_GAMECONTROLLER_USE_BUTTON_LABELS=0 SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS=1
if [ $spulight = 0 ]; then export PS3RECOMP_ENG_GPU_LIGHT=07000B80:07384B80 PS3RECOMP_ENG_GPU_SSAO=0F800000; fi
[ -f "$toml" ] && export PS3_INPUT_MAP="$toml"
[ -f "$root/supporters.json" ] && export PS3_SUPPORTERS_FILE="$root/supporters.json"   # F2 > About: the list that came with this copy (nothing is fetched here)
[ $fullscreen = 1 ] && export PS3RECOMP_VK_FULLSCREEN=1
[ -n "$fps" ] && export PS3RECOMP_FPS_CAP="$fps"
[ -n "$volume" ] && export PS3_AUDIO_VOLUME="$volume"
[ $nohud = 1 ] && export PS3_OVERLAY_HUD=0
[ $nokbm = 1 ] && export PS3_KBM=0
[ $trace = 1 ] && export PS3_PAD_TRACE=1
[ $nolog = 0 ] && export PS3RECOMP_PLAYLOG="$out/playlog.tsv"
# The Steam Deck (board vendor Valve): the fix and the tunings below were measured there only; every other Linux
# PC keeps the engine's own defaults (each variable can still be set from outside).
deck=0; [ "$(cat /sys/devices/virtual/dmi/id/board_vendor 2>/dev/null)" = Valve ] && deck=1
# Local fix (Steam Deck, KDE Plasma 6 Wayland): the Wayland surface reports more than 64 formats, the
# engine asks for 64, gets VK_INCOMPLETE and runs without a window (sound only). XWayland works.
# (Elsewhere the no-window retry below starts it again with SDL_VIDEODRIVER=x11 when that happens.)
[ $deck = 1 ] && [ -z "${SDL_VIDEODRIVER:-}" ] && [ -n "${WAYLAND_DISPLAY:-}" ] && export SDL_VIDEODRIVER=x11
if [ $deck = 1 ]; then
# Local tuning (Steam Deck, 4 cores). Benchmarked 2026-11-16 at one city street from the same save,
# PGO build: 28.5 -> 30.9 fps. No busy-waiting in the GCM wait and the Vulkan worker (they take CPU
# time from the busy threads on 4 cores), one pipeline worker, a 0.25 ms frame clock (on Linux it
# sleeps its whole period; Windows wakes it early). Each can still be set from outside.
: "${PS3RECOMP_GCM_SPIN_US:=0}" "${PS3RECOMP_VK_TQ_SPIN_US:=0}" "${PS3RECOMP_VK_PIPE_THREADS:=1}" "${PS3_FRAMECLOCK_US:=250}"
export PS3RECOMP_GCM_SPIN_US PS3RECOMP_VK_TQ_SPIN_US PS3RECOMP_VK_PIPE_THREADS PS3_FRAMECLOCK_US
# (deck-merge) v0.6's native job runner on a Steam Deck (LCD and OLED: the board vendor Valve, as above): 4 pool threads
# (its default, physical cores - 2, is 2 there). Det bench at the plaza, 2026-11-18: 2 threads 37.8 fps (the main thread
# runs jobs in its waits: 26 ms/frame), 3 40.8, 4 41.0. Every other PC keeps the engine's own rule (physical cores - 2,
# at most 8): it is left unset there.
: "${PS3_NATIVE_JOBS_THREADS:=4}"; export PS3_NATIVE_JOBS_THREADS
# (deck-v063) v0.6.3's controller thread reads the pads every 1 ms by default: here every 4 ms. On the Deck's controller
# (SDL HIDAPI) a pass costs 40-55 us, so 1 ms = 32 ms of CPU a second (755 passes), 4 ms = 13 ms (234 passes), on the
# CPUs the main thread and the job pool share; street det bench with SDL pads on, guest 4-20 s, 4 runs each: 46.46 vs
# 47.12 fps (main 19.41 vs 19.14 ms). A pad call then copies a snapshot at most ~4 ms old (1 ms with upstream's default;
# v0.6.2 read the pads inside the call, at most every 1 ms), against a 17-20 ms frame. Windows keeps upstream's 1 ms.
: "${PS3_PAD_THREAD_US:=4000}"; export PS3_PAD_THREAD_US
# (deck-perf, step 6 / hd5, 2026-11-20) Two engine switches on by default here (both default off in the engine; each can
# still be set from outside, =0 = the old path). Measured in the combination (no-PGO modules, the store lift on, 6 rotated
# rounds of 5 configurations; PR #119's docs/STEAM_DECK_PERF.md step 6): taking either one out of it was slower, never faster.
#   PS3_NATIVE_JOBS_PRIO=1: the job runner puts a manager whose last flush came from another PPU thread and whose jobs are
#   long (mean >= 250 us: here Edge alone) behind the main thread's jobs, with an 8 ms age limit. Without it, quick street
#   -0.76 % (SE 0.48), plaza -0.56 % (SE 1.01); alone it was street +1.25 % (SE 0.88), plaza +2.06 % (SE 0.63).
#   PS3RECOMP_ENG_R8=3: descriptor sets kept across frames + the fragment program structural memo (the same picture,
#   checked byte for byte). Without it, quick street -1.69 % (SE 0.45, RSX thread +0.60 ms), plaza -1.42 % (SE 0.92).
# With both and the store lift (Linux builds: tools/rebuild_win.py) + the mg5r profiles = build hd5c, against hd4: street
# +1.65 % (SE 0.46, guest 4-20 s) / +2.63 % (SE 1.11, full route), plaza +1.70 % (SE 0.47), standing 60 fps equal.
: "${PS3_NATIVE_JOBS_PRIO:=1}" "${PS3RECOMP_ENG_R8:=3}"; export PS3_NATIVE_JOBS_PRIO PS3RECOMP_ENG_R8
# (deck-perf, hd6, 2026-11-20) The Vulkan recording worker: the RSX thread queues its vkCmd* calls and a second thread
# records them, placed on the RSX core's SMT sibling (CPU 7, kept clear by PS3_CPU_PLACE=rsxcore). It lost on 2026-11-17
# with the old RSX thread; on hd5 (agent sz2, abseq, PRIO=1 R8=3 both sides) quick street +2.12 % (SE 0.69, ACCEPT after
# 3 pairs), RSX thread 18.14 -> 16.32 ms; plaza +2.4..+3.4 %. =0 = recording on the RSX thread itself, as before.
: "${PS3RECOMP_VK_THREADED:=1}" "${PS3_CPU_PLACE_VKW:=1}"; export PS3RECOMP_VK_THREADED PS3_CPU_PLACE_VKW
# (edge-gpu, edge3, 2026-11-23) Edge geometry on the GPU (docs/EDGE_GPU.md sections 8-9): the compute pass makes the
# vertices of Edge's segments (part A), their streams and index lists come from caches the job no longer fetches
# (parts B + C, PS3RECOMP_EDGE_GPU_CACHE=0 = part A only). Bit-exact with the SPU in the check mode (=2). The engine's
# own default stays 0, and a backend or device without fp32 round-toward-zero / flush-to-zero keeps it off by itself.
# PS3RECOMP_EDGE_GPU=0 from outside = the SPU path as before.
# (mg64, 2026-12-09) NOT a default on deck-v064 for now: in the v0.6.4 merge GPU Edge draws come out wrong (characters
# missing with v0.6.4's PC renderer on, broken triangles with it off; its own check mode still finds every word equal, so
# the vertices are made right and the draw side is not). Until that is fixed, Edge's work on the GPU is v0.6.4's way (the
# GPU-skinning stand-in, PS3_PC_GPUSKIN=4 by default with the native lists). PS3RECOMP_EDGE_GPU=1 from outside = ours.
# : "${PS3RECOMP_EDGE_GPU:=1}"; export PS3RECOMP_EDGE_GPU
# (edge-gpu, sz3, 2026-11-24) The odd draws' parity (docs/EDGE_GPU.md 10.3): a mesh an odd draw read stays on the SPU
# path, so those draws see what mode 0 gives them (the job's packed words); 0 differ in the draw-time check on the street
# and in the opening. PS3RECOMP_EDGE_GPU_ODD=0 from outside = as hd8 (those draws read the ring's stale bytes).
[ -n "${PS3RECOMP_EDGE_GPU:-}" ] && [ "$PS3RECOMP_EDGE_GPU" != 0 ] && { : "${PS3RECOMP_EDGE_GPU_ODD:=1}"; export PS3RECOMP_EDGE_GPU_ODD; }   # (mg64) with GPU Edge only
# (edge-gpu, fe1, 2026-11-24) Step 2 of the 2026-11-24 plan (docs/EDGE_GPU.md section 12), each piece on by default in the
# engine / the game module and read once at start-up; =0 from outside = the behaviour before that piece, exactly:
#   PS3RECOMP_EDGE_GPU_NATIVE=1    part D: job 223's loop as native code (2 = check, 3 = native and checked mixed)
#   PS3RECOMP_EDGE_GPU_LOCKFREE=1  the stream / index caches' hits without the lock
#   PS3RECOMP_EDGE_NATIVE_FAST=1   the native loop's claim and ring update as one lock-line update, the matrices as quads
#   PS3RECOMP_EDGE_GPU_FMT2=1      the last output format (float3 + one CMP normal, stride 16) on the GPU
# (with PS3RECOMP_EDGE_GPU_CACHE=1 above: the native loop needs the caches; CACHE=0 = part A, as before)
# (edge-gpu, an1, 2026-11-25) Step 3 of the 2026-11-24 plan, job 218 (character animation) natively (docs/JOB218_NATIVE.md),
# each piece on by default in the game module and read once at start-up; =0 from outside = the behaviour before it:
#   PS3_NATIVE_ANIM_ZSKIP=1        the blend 0x16320: blocks whose every bone has a zero weight on one side copied whole
#   J218_FKRAW=1                   the hierarchy 0x179C0's first pass in raw float ops (the magnitudes gathered)
#   PS3_NATIVE_ANIM_CHAN=1         the float-channel blend 0x17280 natively
#   J218_ROOTRAW=1                 the root loop 0x5814 two matrices at a time in raw float ops (the magnitudes gathered)
#   J218_SLOT=1                    the pose-slot lookup 0x14450 (with its tag wait) natively
#   PS3_NATIVE_ANIM_4F60=1         the world matrices' 3x4 -> 4x4 expansion 0x4F60 natively
#   J218_BLENDNODE=1               the blend node 0x145C8 (its three slot lookups, the bone / channel blends) natively
#   J218_NODE9=1                   node type 9 (the pose overrides, 0x6CE0) natively
#   J218_EVAL=1                    the blend-tree evaluator's loop 0x14E58 as one native chunk (generated from the lift)
#   J218_EVALN=1                   ... and that loop by hand for the node kinds the game uses (0 = the generated chunk only)
#   J218_CLIPLS=1                  the clip sampler native's local-store accesses as whole words / quads (0 = byte at a time)
#   PS3_NATIVE_ANIM_QCOPY=1        the quad copy 0x13FC0 as one memcpy when its ranges are apart (0 = per quad)
#   PS3_NATIVE_STATS_BATCH=1       native_218.c's counters per thread, added every 256 calls (0 = shared atomics a call)
#   PS3_SPU_NATIVE_HASH=1          (engine) the native rewrites looked up by address in a hash table (0 = a scan of all)
# (edge-gpu, cq1, 2026-11-25) Step 5 of the 2026-11-24 plan, job 220 (the batched ray / segment collision queries)
# natively (docs/JOB220_NATIVE.md), each piece on by default and read once at start-up; =0 from outside = before it:
#   PS3RECOMP_NATIVE_J220=1        the BSP traversal + hit sort 0x7470 natively (speculative float regions, exact rerun)
#   J220_LEANGET=1                 ... its GETs through the engine's one-call sync GET (0 = the lifted 0x91B8)
#   J220_FILTER=1                  the candidate filter 0x9670 (an opcode interpreter: one indirect branch an opcode) natively
#   PS3_SPU_OVL_LEAN=1             (engine, all jobs) the overlay note's common case written out (0 = the full function)
# (edge-gpu, dm1, 2026-11-25) Step 6 of the 2026-11-24 plan, M8: the SPU runtime's DMA / channel command path
# (docs/SPU_DMA_PATH.md), each piece on by default and read once at start-up; =0 from outside = before it:
#   PS3_COH_WALK_LEAN=1            (engine) the coherence notifies' walks filtered (a context only when its last GETLLAR's
#                                  line is the written one, a PPU slot only while its owner may hold a reservation; 2 = check)
#   PS3_SPU_CMD_LEAN=1             (engine) a plain GET / PUT with the run-wide gates decided once (2 = check)
#   PS3_WWS_DMA_LEAN=1             (engine) the runner's staging DMAs' channel accesses inline, as the lifted code makes them
#   PS3_SPU_GETPC_BI=1             (lift SPU_LIFT_GETPC_BI=1 + engine) the get-PC interrupt windows (brsl .+4; ai; bid) and the
#                                  conditional const-target branches as guarded gotos (0 = those sites take the indirect branch)
#   PS3_NATIVE_JOBS_ENTRY_ATOMIC=1 (engine, a fix) the job runner reads a job-array entry with one 8-byte load (0 = two
#                                  4-byte reads, which the compiler may order so that a concurrent append reads torn)
# (edge-gpu, bx1, 2026-11-29) the player's bugs (docs/AUDIO_TIMING.md, docs/STEAM_DECK_PERF.md section 6 "bx1"), each
# on by default and read once at start-up; =0 from outside = before it:
#   PS3_RSX_FBF1X_RADV=1           (engine) framebuffer fetch at render scale 1.0 on Mesa RADV too when PS3_RSX_FBF1X and
#                                  PS3RECOMP_ENG_FBFETCH are unset (0 = the decals' target copies on every AMD, as before:
#                                  a 16:9 720p picture with FBFETCH unset was GPU-bound on the Deck)
#   PS3_AUDIO_PRIO=1               (engine) the audio mixer and SDL's device thread at nice -10 through RealtimeKit
#                                  (2 = SCHED_RR; 0 = both at the game's nice 0, as before). (au2) This launcher
#                                  defaults it to 2 (PS3_OVERLAY_DEFAULTS below: the environment and settings.ini win);
#                                  mode 1's level is PS3_AUDIO_PRIO_NICE (engine default -15)
#   PS3RECOMP_DECK_PRESET=1        (engine) on a Steam Deck the "Steam Deck" preset for the settings the player has not
#                                  set (0 = the low-end choice, as before; the Graphics page's pill went with v0.6.4's
#                                  Quality preset row)
#   (always on: the late-audio counters, "[cellAudio] late audio ..." every 10 s when something happened)
# (edge-gpu, cp1, 2026-11-29) step 7, the critical path under auto (docs/SPU_GROUP_ENTRY.md, docs/STEAM_DECK_PERF.md
# section 6 "Step 7"), on by default and read once at start-up; =0 from outside = before it:
#   PS3_SPU_GROUP_ENTRY=1          (lift SPU_LIFT_GROUP_ENTRY=1 + engine) a chunk inside a merged group enters the group
#                                  function at its own address (0 = the single-chunk functions run their own bodies: the
#                                  rest of the group as tail calls and indirect branches, as before)
# (edge-gpu, rx1, 2026-11-29) step 8, the RSX thread and a third frame in flight (docs/FRAMES_IN_FLIGHT.md,
# docs/STEAM_DECK_PERF.md section 6 "Step 8"), each on by default and read once at start-up; =0 (or the value named)
# from outside = before it:
#   PS3RECOMP_VK_FRAMES=3          (engine) three frames in flight in the Vulkan backend: the RSX thread records frame
#                                  N+1 while N-1 and N may both be on the GPU (2 = two, as before; PS3RECOMP_VK_FIF=1 =
#                                  none). Costs one more set of per-frame arenas (~290 MB of system memory, ~57 MB GPU)
#                                  and up to one frame of latency when the GPU is the limit (1080p: ~+12 ms)
#   PS3RECOMP_ENG_DELTA_SIMD=1     (engine) the draw engine's dirty-register scan in AVX2 compares (0 = memcmp + words)
#   (rx1's R3, two successors per cache entry, was PS3RECOMP_ENG_PREDICT2=1 and off by default (a measured cost); since
#   the v0.6.4 merge (mg64) that name is v0.6.4's own per-way index-cache prediction, default 1, and R3 is gone)
# (edge-gpu, au2, 2026-11-30) the title's late audio blocks, the crackle in heavy fights (docs/AUDIO_TIMING.md section 6,
# docs/STEAM_DECK_PERF.md section 6 "au2"), on by default and read once at start-up; =0 from outside = before it:
#   PS3_AUDIO_CHAIN_PRIO=1         (engine) the title's own audio chain at nice PS3_AUDIO_CHAIN_NICE (default -10)
#                                  through RealtimeKit: the SPU host thread whose DMA writes the title's mix into a
#                                  port's ring (found by the SPU PUT hook from PortStart until that first PUT) and the
#                                  guest threads named in PS3_AUDIO_CHAIN_NAMES (default AK::EventManager, Wwise's audio
#                                  thread); 2 = SCHED_RR; 0 = both at the game's nice 0, as before
#   PS3_AUDIO_PRIO_NICE=-15        (engine) PS3_AUDIO_PRIO=1's level for the mixer and SDL's device thread, one step
#                                  above the chain (-10 = bx1's level, before: with the chain at -10 too, xruns came back);
#                                  this launcher's default PS3_AUDIO_PRIO=2 (SCHED_RR) puts them above any nice level
#   (diagnostic builds only, -DAU2_DIAG: PS3_AUDIO_DIAG=<file>, the ring's write watch and the writers' timeline)
# (edge-gpu, au3, 2026-11-30) audio round 2, the title's writer under a heavy load or a lower clock (docs/AUDIO_TIMING.md
# section 7, docs/STEAM_DECK_PERF.md section 6 "au3"), read once at start-up:
#   PS3_AUDIO_CHAIN_RT=0           (engine) OFF by default (measured as no fix; a real-time audio thread ran past
#                                  RLIMIT_RTTIME in the player's explosion scene): =1 puts the title's audio chain (the
#                                  ring's SPU writer, AK::EventManager) in SCHED_RR through RealtimeKit at SDL's HIGH
#                                  priority, below the host path's SCHED_RR, with a SIGXCPU handler that puts every
#                                  real-time audio thread back to its nice level (0 = nice -10, as before)
#   PS3_AUDIO_HOLD=4               (engine) the sound buffer, the menu's Audio page "Sound buffer" (Off / Small / Large =
#                                  0 / 4 / 8, live): keeps n more blocks (n x 5.33 ms: 4 = +21.3 ms, a fixed delay) queued
#                                  for the device, and the mixer waits for the title's next block (written marks from the
#                                  SPU PUT hook) instead of playing it unwritten, until the queue is down to two device
#                                  buffers; the samples are the same, only later (0 = off, exactly as before)
#   (bench only: PS3_AUDIO_DBG_WDELAY_US=<us>, the title's audio writer spins that long after each PUT into its ring:
#   a slow-down of the writer alone, a stand-in for its work taking longer at a lower clock)
# (edge-gpu, au4, 2026-11-30) audio round 3, the sound buffer's 85 ms holes (docs/AUDIO_TIMING.md section 8,
# docs/STEAM_DECK_PERF.md section 6 "au4"), read once at start-up:
#   PS3_AUDIO_HOLD_PAD=1           (engine) on by default with the sound buffer (no effect when it is Off): when the
#                                  buffer is down to two device buffers and the title's block is still late, the mixer
#                                  keeps the port's read index, sends no block event and feeds the device one device
#                                  buffer (5.33 ms) of silence at a time until the block lands, so a late title costs
#                                  only its lateness (0 = hd13's give-up: the late block played unwritten and the read
#                                  index pushed past the title's frame, a whole ring = 85.3 ms of silence each time;
#                                  2 = a test arm: the give-up without the refill burst)
#   PS3_AUDIO_HOLD_PAD_MS=200      (engine) the wait's limit, from its start (20..5000 ms): a writer that stopped (a
#                                  load, a pause) never holds the title's audio clock longer; after it the port's
#                                  unwritten blocks go at the device's pace, never in a burst
#   (diagnostic builds only, -DAU4_DIAG: PS3_AUDIO_AU4DIAG=<file>, the ring's PUTs, the consumed blocks, the waits)
# (edge-gpu, se1, 2026-11-30) the sound engine speed-up S1 (docs/AUDIO_TIMING.md section 9, docs/STEAM_DECK_PERF.md
# section 6 "se1"), read once at start-up; =0 from outside = before it:
#   PS3_NATIVE_REVERB=1            (module) the audio writer's reverb-like bus effect (the Wwise module relocmod_0090ce80,
#                                  0x16D8): its 4-line FDN loop 0x2AF8 and its block-delay allpass loop 0x22C0 natively,
#                                  exact (natives/spu/audio_reverb_native.c: the last iteration always in the lift's own
#                                  statements; a loop it does not know runs lifted); PS3_NATIVE_REVERB_FDN=0 / _AP=0 one
#                                  of them; PS3_NATIVE_REVERB_STATS=<n> a line every n calls
#   PS3_SPU_PUT_WIDE=1             (engine, every SPU) a DMA PUT's copy into guest memory in 16-byte aligned stores (0 =
#                                  one doubleword a store); every aligned doubleword still written whole, in order
#   PS3_SPU_GET_PREFETCH=1         (engine, every SPU) a plain GET of 512 bytes or more prefetches the guest lines 512
#                                  bytes ahead of its copy
#   PS3_SPU_NATIVE_CHECK=0         (engine, bench / diag only) n > 0: every n-th call of a region native (natives.txt
#                                  T@H:C) runs on a copy of the SPU context and is compared with the lifted code's
#                                  result (all registers, the local store, the MFC fields, the DMA commands) at the
#                                  region's exit; the game keeps the lifted result. PS3_SPU_NATIVE_CHECK_DUMP=<n> mismatches
#                                  printed in full (default 4)
# (edge-gpu, se2, 2026-11-30) the sound engine speed-up S2 (docs/AUDIO_TIMING.md section 10, docs/STEAM_DECK_PERF.md
# section 6 "se2"), all in the module, read once at start-up; =0 from outside = the lifted loop as before:
#   PS3_NATIVE_BIQUAD=1            the writer's two per-voice biquads (relocmod_008f4300:0x30's loop 0xC4, relocmod_00907980:
#                                  0x30's loop 0x118) natively, exact in all four lanes (the three the SPU code does not use
#                                  can saturate at the SPU's Smax: done in exact doubles, so the lifted code's float slow path
#                                  goes too; natives/spu/audio_biquad_native.c); PS3_NATIVE_BIQUAD_4300=0 / _7980=0 one of
#                                  them; PS3_NATIVE_BIQUAD_STATS=<n> a line every n calls
#   PS3_NATIVE_DEQUANT=1           the voice decoder's (relocmod_008f7300) dequantisation loop 0x2568 natively, exact
#   PS3_NATIVE_TWIDDLE=1           its inverse transform's three twiddle loops 0x36C0 / 0x3738 / 0x37C8 natively, exact
#   PS3_NATIVE_RADIX2=1            its two radix-2 passes 0x3948 / 0x39B8 natively, exact (the three:
#                                  natives/spu/audio_decode_native.c; the last iteration and any that leaves the ordinary
#                                  range in the lift's own statements; _STATS=<n> a line every n calls)
# (edge-gpu, se3, 2026-12-01) the sound engine speed-up S3 (docs/AUDIO_TIMING.md section 12, docs/STEAM_DECK_PERF.md
# section 6 "se3"), all in the module, the voice decoder relocmod_008f7300, read once at start-up; =0 from outside = the
# lifted loop as before:
#   PS3_NATIVE_BITREV=1            its transform's bit-reversal 0x3D48 (and its 8-byte swap 0x40AC) natively, exact (integer;
#                                  the last swap and the last iteration in the lift's own statements)
#   PS3_NATIVE_POST=1              its transform's post loops 0x3E90 / 0x3F68 / 0x4068 natively, exact (four float lanes,
#                                  the word shuffles from the pattern registers)
#   PS3_NATIVE_PCM=1               its output stage's loops 0x45F8 / 0x4728 (float to 16-bit PCM: clamp, cflts, the
#                                  halfwords into the interleaved buffer) natively, exact (the three:
#                                  natives/spu/audio_xform_native.c)
#   PS3_NATIVE_SCATTER=1           its unpack stage's scatter-add loop 0x1B10 natively, exact (integer;
#                                  natives/spu/audio_unpack_native.c; each: the last iteration and any that leaves the
#                                  ordinary range in the lift's own statements; _STATS=<n> a line every n calls)
# (edge-gpu, st1, 2026-11-30) audio round 4, the time stretch (docs/AUDIO_TIMING.md section 11, docs/STEAM_DECK_PERF.md
# section 6 "st1"), the Linux / SDL mixer, read once at start-up:
#   PS3_AUDIO_HOLD_STRETCH=0       (engine) OFF by default (measured: at the 10 W stand-in it did not clearly beat the pad
#                                  alone; the heavy moments' shortfall is 10-15 %, the stretch adds ~1 % of the time);
#                                  =1 with the sound buffer on: when the title's audio writer runs late (the slack = the
#                                  device queue above its floor + the title's written blocks ahead, in blocks), its blocks
#                                  are played up to a few percent longer, the pitch kept (engine/libs/audio/audio_stretch.h:
#                                  WSOLA in its sparse form, a block now and then 2.7-13.3 ms longer, spliced where the
#                                  sound repeats best), so the writer gets time before the pad's silence; the pad stays the
#                                  fall-back. No stretch while another port has sound (a movie's Bink sound keeps its
#                                  sync). At r = 1 the device gets the mix exactly as before (proven byte for byte)
#   PS3_AUDIO_HOLD_STRETCH_MAX=1.04  (engine) with the stretch on: the largest ratio (1.00..1.10)
#   PS3_AUDIO_HOLD_STRETCH_LO=8    (engine) the ratio rises from 1 below this slack (blocks; the maximum at half of it)
#   PS3_AUDIO_HOLD_STRETCH_HI=12   (engine) and falls back to 1 (over 4 blocks) only above this one
#   (bench only: PS3_AUDIO_WAV_PRESTRETCH=<file>, the mix before the stretcher in AUDIO_WAV's format: with no splice the
#   two files are equal byte for byte; PS3_AUDIO_HOLD_STRETCH_AB=1 / 2, the stretch only in the odd / even 10 s windows of
#   the late-audio lines, a within-run A/B)
# (edge-gpu, gp2, 2026-12-01) GPU frame round 2 (docs/GPU_PASSES.md sections 9-12, docs/STEAM_DECK_PERF.md section 6
# "gp2"), read once at start-up; =0 from outside = before it:
#   PS3RECOMP_VK_PS_WAVE32=1       (engine) ON by default: the listed guest fragment programs run as 32-wide waves where the driver offers
#                                  it (VK_EXT_subgroup_size_control: Mesa RADV); default list f384f111ad5956ba, the forward
#                                  pass's full-screen composite (ALU-bound: -11 % of its GPU time); the same bytes (the
#                                  dual check's pso kind). =0: a Vulkan 1.0 instance, no extension, every pipeline as before;
#                                  =all every guest program (a test: the blur / DOF / sun-mask programs get slower);
#                                  =<hex>[,<hex>...] that list
#   PS3RECOMP_ENG_FBF_RACE=0       (engine) OFF by default (it costs GPU time; the player decides). =1: the decal programs
#                                  known to race under framebuffer fetch (a draw whose own triangles overlap reads what
#                                  another triangle of the same draw is writing) take the per-draw target copies: the list
#                                  d85c140c710de801 (the pier's stripes in the opening): the same pixels every time, at
#                                  ~1 ms of GPU a frame on the pier (a render-pass break and three target copies a draw);
#                                  =<hex>[,<hex>...] that list. (gp2: the copies path missed the pier's "PIER13" sign
#                                  decal in 2 of 1,685 draws on the opening: not explained yet)
# (edge-gpu, jw1, 2026-12-01) main's job waits (docs/SPU_DMA_PATH.md section 11, docs/SPU_GROUP_ENTRY.md section 5,
# docs/STEAM_DECK_PERF.md section 6 "jw1"), each on by default and read once at start-up; =0 from outside = before it:
#   PS3_WWS_PGMASK_LEAN=1          (engine) the job runner's page masks a word at a time (0 = the byte loops: ~1.2 us more
#                                  of every lifted job)
#   (lift, no run-time switch) SPU_LIFT_GROUP_ENTRY_SKIP=jobmod_9cb47b0cc0eb_e60c0 (tools/rebuild_win.py's default): job 216
#                                  lifted without group entries (its lift = SPU_LIFT_GROUP_ENTRY=0's byte for byte; it gains
#                                  nothing from them); SPU_LIFT_GROUP_ENTRY_SKIP= (empty) at build time = before it
# (edge-gpu, jw2, 2026-12-01) job 204's declines and 213's branches (docs/STEAM_DECK_PERF.md section 6 "jw2",
# docs/SPU_GROUP_ENTRY.md section 6), each on by default and read once at start-up; =0 from outside = before it:
#   PS3_J204_STALE=1               (module, job204_native.c) job 204's native keeps main's three material buffers (LS
#                                  r7+0xE80, 0x300 each) as the lifted job leaves them, and a job declined only for reading
#                                  past its material (the stale bytes of the buffer) is built again reading through the
#                                  buffer (~1.6 % of 204's calls, ~65 us each). 0 = before: those jobs run lifted, and the
#                                  native leaves the buffers unlike the lifted job (as every build before it); 2 / 3 =
#                                  diagnostics (the rebuild only / the buffers only)
#   PS3_SPU_HINT_WIDE=1            (engine) the stack-reset hint table has 4096 slots ((pc >> 2) & 4095): job 213's
#                                  interrupt window 0x6848 no longer shares a slot with the SPURS kernel's stack-reset
#                                  entry 0x848 (its const-bi guard failed every time: 14 indirect branches a 213 job).
#                                  0 = each entry also marks its slot's aliases mod 1024: the 1024-slot table's hits
# (edge-gpu, jw3, 2026-12-01) the job API's calls and job 204's fragment-program declines (docs/STEAM_DECK_PERF.md section 6
# "jw3", docs/SPU_GROUP_ENTRY.md section 7), each on by default and read once at start-up; =0 from outside = before it:
#   PS3_SPU_API_DIRECT=1           (engine + lift) a job module's indirect calls (`bisl`: the job-manager API's
#                                  GetBufferInfo / AllocTag / FreeTag / LoadNextJob, 9 a 204 job, 14 a 213 job) go straight
#                                  to the function spu_indirect_branch would run, from a per-context memo of its answer
#                                  (re-checked: the registry, the resident code slots, the image, the overlay, a stop
#                                  request, an interrupt save, the stack-reset hint). 0 = every one through
#                                  spu_indirect_branch as before; 2 = a diagnostic: the resolver runs every call and its
#                                  answer is compared with the memo's ([api-direct] lines). The lift: SPU_LIFT_API_DIRECT=1
#                                  (tools/rebuild_win.py); =0 at build time = the lift before, byte for byte
#   PS3_J204_FPU=1                 (module, job204_native.c) job 204's native builds jobs that upload their fragment
#                                  program (0x62F0: the program copied to the allocator's ring, PUT, bound with
#                                  SET_SHADER_PROGRAM, cached by key); 0 = those jobs decline (FB_FPUPLOAD) as before.
#                                  A job's 33rd upload still declines (the module's PRNG picks the cache slot)
#   PS3_J204_OP11B=1               (module) the native patches the fragment program's constants with op 11's second
#                                  slot (0x15310) and sets the upload flag; 0 = those jobs decline (FB_OP11B) as before.
#                                  Needs PS3_J204_FPU=1 (with FPU=0 it is off too). PS3RECOMP_J204_BREAK=4: the checker's
#                                  self-test (a program byte of every patched job flipped: every such replay must fail)
#   PS3_SPU_PUT_DESC16=1           (engine + module, spu_dma.h) a PUT into RSX memory is copied top-down in aligned 16-byte
#                                  stores (guest_mem_atomic.h gm_copy_to_desc16: the same bytes, the FIFO walker's
#                                  guarantee kept; ~0.2 us less a cold 4 KB command block). 0 = doublewords as before
# The RSX (draw) thread alone on a core, every other thread on the rest (engine host_place.c, Linux):
# 30.5 -> 33.0 fps on the Deck, 34.7 with the job 210 native. PS3_CPU_PLACE=0 = the OS decides.
: "${PS3_CPU_PLACE:=rsxcore}"; export PS3_CPU_PLACE
fi   # deck
# (deck-merge) v0.6's game module (libInfamous2Game.so) has initial-exec thread-locals: glibc needs room for them
# in its static TLS, else the engine starts itself again through /proc/self/exe with this tunable
# (runtime/module/ps3_module_host.c) and the process is then called "exe" (pgrep -x Infamous2Recomp, the bench's
# budget.py and the game-running checks miss it). Set here, the first start already has it.
case ":${GLIBC_TUNABLES:-}:" in
    *glibc.rtld.optional_static_tls=*) ;;
    *) export GLIBC_TUNABLES="${GLIBC_TUNABLES:+$GLIBC_TUNABLES:}glibc.rtld.optional_static_tls=1048576" ;;
esac
: "${PS3_STATIC_TLS_RETRY:=1}"; export PS3_STATIC_TLS_RETRY
# An X screen without DRI3 (a headless machine's dummy screen, some remote desktops): Mesa's GPU drivers
# can present there only through their software path, else the game falls back to llvmpipe (the CPU).
if [ -z "${MESA_VK_WSI_DEBUG+x}" ] && [ -z "${WAYLAND_DISPLAY:-}" ] && command -v xdpyinfo >/dev/null &&
   xdpyinfo -queryExtensions 2>/dev/null | grep -q '^name of display' && ! xdpyinfo -queryExtensions 2>/dev/null | grep -q DRI3; then
    export MESA_VK_WSI_DEBUG=sw
fi

# Built inside a Distrobox container (tools/setup.sh notes it) and started outside: the program may not find the
# container's libraries (a player's Steam Deck, GitHub #24: sound but no window). Said, not refused.
if [ -f "$root/work/built-in-container" ] && [ ! -f /run/.containerenv ] && [ ! -f /.dockerenv ] && [ -z "${CONTAINER_ID:-}" ]; then
    box="$(head -n 1 "$root/work/built-in-container")"; [ -n "$box" ] || box="<the container's name>"
    echo "Note: the game was built inside a container ($box). If it does not start or shows no window here, start it from there:"
    echo "  distrobox enter $box -- \"$root/setup.sh\""
fi
echo "Starting inFAMOUS 2... F1 = FPS counter, F2 = settings."
[ $nolog = 0 ] && echo "Press F9 in the game window whenever something feels slow or stutters. Session folder: $out"
t0=$(date +%s)
run=0
# A Wayland desktop where the game's window cannot be made (GitHub #54, #44: the game went on without one: sound,
# no picture, and nothing to close). The cause seen there is fixed in the engine; should another one drop the
# window, the game is started once more through X11 (XWayland), which worked for those players. Only when the
# choice is ours: not with --wayland, not when SDL_VIDEODRIVER is set, not without an X display.
# x11_watch reads this run's part of stderr.log for up to 90 s: the window's swapchain line = all is well;
# "window disabled" after SDL chose 'wayland' = stop the game (retry-x11 tells the loop below why).
x11_retry=0
if [ $wayland = 0 ] && [ -z "${SDL_VIDEODRIVER+x}" ] && [ -n "${WAYLAND_DISPLAY:-}" ] && [ -n "${DISPLAY:-}" ]; then x11_retry=1; fi
x11_watch() {
    local n0="$1" pid="" new i
    for i in $(seq 1 90); do
        sleep 1
        if [ -z "$pid" ]; then pid="$(cat "$out/game.pid" 2>/dev/null)"; [ -n "$pid" ] || continue; fi
        kill -0 "$pid" 2>/dev/null || return 0
        new="$(tail -n +"$((n0 + 1))" "$out/stderr.log" 2>/dev/null)"
        case "$new" in
            *"window disabled, continuing headless"*)
                case "$new" in *"SDL video driver 'wayland'"*)
                    : > "$out/retry-x11"; kill "$pid" 2>/dev/null
                    for i in 1 2 3 4 5; do sleep 1; kill -0 "$pid" 2>/dev/null || return 0; done
                    kill -9 "$pid" 2>/dev/null ;;
                esac
                return 0 ;;
            *"window swapchain "*) return 0 ;;
        esac
    done
}
# F2 > Mods > "Restart to apply" ends the game with status 0x52455354 ("REST"; a Linux exit status
# keeps its low byte, 0x54) and the line "[restart] exit 0x52455354": started again here, same
# settings, same session folder; the game comes back at its title screen (Continue goes on).
while :; do
    run=$((run + 1))
    if [ $run -gt 1 ]; then
        echo "Restarting inFAMOUS 2 for the new mods (restart $((run - 1))): choose Continue at the title screen."
        mark="=== $(date +%H:%M:%S) restart $((run - 1)) (F2 > Mods: Restart to apply) ==="
        echo "$mark" >> "$out/stdout.log"; echo "$mark" >> "$out/stderr.log"
        [ -f "$out/playlog.tsv" ] && mv -f "$out/playlog.tsv" "$out/playlog.$((run - 1)).tsv"
        [ -f "$out/hitches.tsv" ] && mv -f "$out/hitches.tsv" "$out/hitches.$((run - 1)).tsv"
    fi
    n0=0; [ -f "$out/stderr.log" ] && n0=$(wc -l < "$out/stderr.log")
    rm -f "$out/game.pid" "$out/retry-x11"; watch=""
    if [ $x11_retry = 1 ]; then x11_watch "$n0" & watch=$!; fi
    (cd "$out" && echo "$BASHPID" > "$out/game.pid" && exec "$exe" "$root/work/EBOOT.elf") >> "$out/stdout.log" 2>> "$out/stderr.log"
    rc=$?
    if [ -n "$watch" ]; then kill "$watch" 2>/dev/null; wait "$watch" 2>/dev/null; fi
    if [ -f "$out/retry-x11" ]; then
        rm -f "$out/retry-x11"; x11_retry=0; run=$((run - 1))
        export SDL_VIDEODRIVER=x11
        echo "The game could not open its window on Wayland: starting it again through X11 (XWayland)."
        echo "Please report it with $out/stderr.log; SDL_VIDEODRIVER=x11 tools/play.sh starts it this way at once."
        echo "=== $(date +%H:%M:%S) no window on Wayland: started again with SDL_VIDEODRIVER=x11 ===" >> "$out/stderr.log"
        continue
    fi
    if [ $rc = 84 ] && tail -n +"$((n0 + 1))" "$out/stderr.log" | grep -q '^\[restart\] exit 0x52455354' && [ $run -lt 20 ]; then
        continue
    fi
    break
done
echo "Exited (code $rc) after $(( ($(date +%s) - t0) / 60 )) min. Logs: $out"
# the session's summary, with setup's own Python (tools-cache/python), else the system's
py="$root/tools-cache/python/bin/python3"; [ -x "$py" ] || py="$(command -v python3 || true)"
if [ $nolog = 0 ] && [ -f "$out/playlog.tsv" ] && [ -n "$py" ]; then
    cap=$(grep -oE 'frame cap (off|[0-9.]+)' "$out/stderr.log" | tail -1 | awk '{print $3}')
    [ "$cap" = off ] && cap=0
    "$py" -I "$root/tools/playlog_report.py" "$out" --cap "${cap:-60}" 2>&1 || true
fi
exit $rc
