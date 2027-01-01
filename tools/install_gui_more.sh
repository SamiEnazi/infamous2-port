# tools/install_gui.sh reads this: its windows for what this PC still needs, a new version of the port, and the player's
# own AppImage. The work is done by the scripts that do it without windows too: tools/linux_deps.sh, inf2.sh and
# tools/appimage/*.sh. Nothing is downloaded or installed before the player pressed the button that says so.
# tests/setup/test_install_gui.sh runs these windows with made-up answers.

job() {   # job <log> <text> <percent's function or -> <stop or nostop> <command...>: a command behind the progress window; its exit code
    # its lines "NN% text" (inf2.sh) move the bar; 130 = the player stopped it
    local out="$1" text="$2" how="$3" stop="$4" pid rc pct=0 line i; shift 4
    mkdir -p "$(dirname "$out")"
    if [ $ui = tty ]; then "$@" 2>&1 | tee "$out"; return "${PIPESTATUS[0]}"; fi
    : > "$out"
    setsid "$@" > "$out" 2>&1 < /dev/null &
    pid=$!
    trap '' PIPE
    ui_open "$stop"
    while kill -0 "$pid" 2>/dev/null; do
        sleep 1
        line="$(grep -aE '^ *[0-9]+% ' "$out" | tail -n 1)"
        if [ -n "$line" ]; then line="${line#"${line%%[! ]*}"}"; pct="${line%%%*}"; text="${line#*% }"; fi
        [ "$how" = - ] || pct="$($how)"
        [ "$pct" -lt 100 ] || pct=99      # (zenity closes itself at 100)
        ui_set "$pct" "$text"
        if [ "$stop" = stop ] && ui_cancelled && kill -0 "$pid" 2>/dev/null; then
            if ask "Stop now? You can start it again later." "Stop it" "Go on"; then
                kill -TERM -- "-$pid" 2>/dev/null
                for i in $(seq 1 30); do kill -0 -- "-$pid" 2>/dev/null || break; sleep 1; done   # (it tidies up first)
                kill -KILL -- "-$pid" 2>/dev/null
                wait "$pid" 2>/dev/null; ui_close; trap - PIPE
                return 130
            fi
            ui_open "$stop"
        fi
    done
    wait "$pid"; rc=$?
    ui_close; trap - PIPE
    return $rc
}
job_why() { grep -avE '^ *[0-9]+% |^ *$' "$1" | tail -n "${2:-3}"; }   # job_why <log>: the last things it said

# ------------------------------------------------------------------ what this PC still needs
sys_look() {   # sys_rc (0 = nothing is missing), sys_list (for the window), sys_cmd (the command that installs it, or nothing)
    local r
    r="$(bash "$here/tools/linux_deps.sh" game 2>&1)"; sys_rc=$?
    sys_list="$(printf '%s\n' "$r" | sed -n -e 's/^  ok  */OK: /p' -e 's/^  MISS  */MISSING: /p' -e 's/^  note  */Good to know: /p')"
    sys_cmd="$(printf '%s\n' "$r" | sed -n 's/^  sudo //p')"
    sys_say="$(printf '%s\n' "$r" | sed -n '/^$/,$p' | sed 1d)"
}
sys_install() {   # the distribution's own package manager, as root through the desktop's password window; only names from linux_deps.txt
    local p=() out="$here/work/logs/packages.log" rc
    case "$sys_cmd" in
        "pacman -S --needed "*) p=(pacman -S --needed --noconfirm ${sys_cmd#pacman -S --needed }) ;;
        "apt install "*) p=(sh -c 'apt-get update && DEBIAN_FRONTEND=noninteractive exec apt-get install -y "$@"' sh ${sys_cmd#apt install }) ;;
        "dnf install "*) p=(dnf install -y ${sys_cmd#dnf install }) ;;
        "zypper install "*) p=(zypper --non-interactive install ${sys_cmd#zypper install }) ;;
        "xbps-install "*) p=(xbps-install -Sy ${sys_cmd#xbps-install }) ;;
        *) return 1 ;;
    esac
    job "$out" "Installing what is missing. Your system asks for your password first." - nostop pkexec "${p[@]}"; rc=$?
    case $rc in
        0) ;;
        126|127) msg info "Nothing was installed: the password window was closed, or this account may not install programs." ;;
        *) msg error "Your system could not install it. This is what it said:

$(job_why "$out" 4)

Often an update of the system helps first. You can also type this in a terminal:
sudo $sys_cmd" ;;
    esac
}
sys_check() {   # sys_check first|menu: 0 = go on
    local c opts how
    while :; do
        sys_look
        if [ $sys_rc != 1 ]; then
            [ "$1" = first ] || msg info "This PC has everything the game needs.

$sys_list"
            return 0
        fi
        opts=(); how="$sys_say"
        if [ -n "$sys_cmd" ] && [ "${sys_cmd%% *}" != emerge ] && [ $ui != tty ] && command -v pkexec >/dev/null 2>&1; then
            opts+=(install "Install what is missing (your system asks for your password)")
            how="Your own system installs it, from the same place as its other programs."
        fi
        opts+=(look "Look again (I installed it myself)")
        [ "$1" = first ] && opts+=(on "Go on without it")
        c="$(menu "This PC still needs something for the game:

$(printf '%s\n' "$sys_list" | grep '^MISSING')

$how" "${opts[@]}")" || return 1
        case "$c" in install) sys_install ;; look) ;; on) return 0 ;; *) return 1 ;; esac
    done
}

# ------------------------------------------------------------------ a new version of the port
upd_field() { printf '%s' "$upd_json" | sed -n "s/.*\"$1\":\"\([^\"]*\)\".*/\1/p"; }
upd_run() {   # asks GitHub, then the player; 0 = the new version is built
    local state new old rc out="$here/work/logs/update.log"
    job "$here/work/logs/update-look.log" "Asking GitHub for the newest version..." - nostop bash "$here/inf2.sh" status --online --json
    upd_json="$(tail -n 1 "$here/work/logs/update-look.log")"; upd_json="${upd_json##*\"update\":}"
    state="$(upd_field state)"; new="$(upd_field latest)"; old="$(upd_field installed)"
    case "$state" in
        current) msg info "You have the newest version${old:+ ($old)}."; return 1 ;;
        available) ;;
        *) msg error "It could not be found out if there is a new version. $(upd_field message)"; return 1 ;;
    esac
    ask "A new version is out: $new. You have $old.

It is downloaded from the port's page on GitHub and the game is built again, which takes 15-60 minutes.
Your saves and settings stay, and a copy of them is made first." "Update" "Not now" || return 1
    job "$out" "Starting..." - stop bash "$here/inf2.sh" update; rc=$?
    [ $rc = 0 ] && return 0
    [ $rc = 130 ] || msg error "The update did not finish:

$(job_why "$out")

Everything it said is in $out"
    return 1
}

# ------------------------------------------------------------------ the player's own AppImage
apps="${XDG_DATA_HOME:-$HOME/.local/share}/applications"
ai_note="$here/work/appimage-mine"      # the AppImage made here last: its path, then the port version in it
ai_ver() { sed -n 's/^Release \(v[0-9.]*\).*/\1/p' "$here/port-version.txt" 2>/dev/null; }
ai_exec() { sed -n 's/^Exec="\{0,1\}\(\/.*\.AppImage\)"\{0,1\}\( .*\)\{0,1\}$/\1/p' "$1" 2>/dev/null | head -n 1 | sed 's/%%/%/g'; }
ai_name_ver() { basename "$1" | grep -oE 'v[0-9]+(\.[0-9]+)+'; }   # the version in an AppImage's file name
ai_find() {   # ai_old: the AppImage the player has; ai_old_ver: its version
    # the one made or chosen here last, else the one the application menu starts, else the newest in the usual folders
    local f
    ai_old="$(sed -n 1p "$ai_note" 2>/dev/null)"; ai_old_ver="$(sed -n 2p "$ai_note" 2>/dev/null)"
    [ -n "$ai_old" ] && [ -f "$ai_old" ] && return 0
    ai_old_ver=""
    for f in "$apps/infamous2-appimage.desktop" "$apps/infamous2-port.desktop"; do
        ai_old="$(ai_exec "$f")"
        if [ -n "$ai_old" ] && [ -f "$ai_old" ]; then ai_old_ver="$(ai_name_ver "$ai_old")"; return 0; fi
    done
    ai_old="$(ls -t "$HOME"/{Games,Applications,Downloads,Desktop,.}/inFAMOUS2*.AppImage 2>/dev/null | head -n 1)"
    [ -n "$ai_old" ] && { ai_old_ver="$(ai_name_ver "$ai_old")"; return 0; }
    return 1
}
# appimagetool and the small program at the start of every AppImage, in fixed versions (checked with SHA-256)
ai_tool_url="https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-x86_64.AppImage"
ai_tool_sha=ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0
ai_start_url="https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64"
ai_start_sha=2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d
ai_get() {   # (a job of its own) into tools-cache/appimage; the program "appimagetool" last: with it the folder is complete
    local d="$here/tools-cache/appimage" n
    mkdir -p "$d" && cd "$d" || return 1
    for n in tool start; do
        local url="ai_${n}_url" sha="ai_${n}_sha"
        curl -fL --retry 3 -sS -o "$n.part" "${!url}" || { echo "The download failed: ${!url}"; return 1; }
        [ "$(sha256sum < "$n.part" | cut -d' ' -f1)" = "${!sha}" ] || { rm -f "$n.part"; echo "The download is not the expected file, so it is not used: ${!url}"; return 1; }
        mv -f "$n.part" "$n"
    done
    chmod +x tool
    printf '%s\n' '#!/bin/sh' 'd="$(dirname "$(readlink -f "$0")")"' \
        'APPIMAGE_EXTRACT_AND_RUN=1 exec "$d/tool" --runtime-file "$d/start" "$@"' > appimagetool.new
    chmod +x appimagetool.new && mv -f appimagetool.new appimagetool
}
ai_tool() {   # 0 = appimagetool can be started
    command -v appimagetool >/dev/null 2>&1 && return 0
    PATH="$PATH:$here/tools-cache/appimage"; export PATH
    command -v appimagetool >/dev/null 2>&1 && return 0
    ask "Making an AppImage needs the program appimagetool. Download it now (16 MB, from the AppImage project's page
on GitHub)? It goes into this folder only." "Download" "Cancel" || return 1
    local out="$here/work/logs/appimagetool.log"
    export -f ai_get; export here ai_tool_url ai_tool_sha ai_start_url ai_start_sha
    job "$out" "Downloading appimagetool..." - stop bash -c ai_get && return 0
    [ $? = 130 ] || msg error "appimagetool could not be downloaded:

$(job_why "$out")"
    return 1
}
ai_closed() {   # 0 = the game is not running
    while pgrep -x Infamous2Recomp >/dev/null 2>&1; do
        ask "The game is running. Save and close it first." "I closed it" "Cancel" || return 1
    done
}
ai_percent() {   # packing: how big it is so far (the game's files hardly get smaller)
    local now; now="$(stat -c %s "$ai_out.new" 2>/dev/null || echo 0)"
    echo $(( now / (ai_size / 100 + 1) ))
}
ai_menu_entry() {   # the application menu starts the new AppImage: an entry that started the old one is changed, a new one is asked for
    local f old e="${ai_out//%/%%}" icon
    for f in "$apps/infamous2-appimage.desktop" "$apps/infamous2-port.desktop"; do
        old="$(ai_exec "$f")"; [ -n "$old" ] || continue
        [ "$old" = "$ai_out" ] && return 0
        [ "$old" = "$ai_old" ] || continue
        E="$e" T="$ai_out" awk '/^Exec=/ { print "Exec=\"" ENVIRON["E"] "\""; next } /^TryExec=/ { print "TryExec=" ENVIRON["T"]; next } { print }' \
            "$f" > "$f.new" && mv -f "$f.new" "$f" && ai_said="$ai_said
The application menu starts the new one now."
        return 0
    done
    ask "The AppImage is ready. Put it in the application menu?" "Yes" "No" || return 0
    icon="${apps%/applications}/icons/infamous2-appimage.png"
    mkdir -p "$apps" "$(dirname "$icon")"
    cp -fL "$here/game/disc/PS3_GAME/ICON0.PNG" "$icon" 2>/dev/null || icon=""
    printf '%s\n' '[Desktop Entry]' Type=Application 'Name=inFAMOUS 2 (AppImage)' 'Comment=inFAMOUS 2 PC port (your own copy)' \
        "Exec=\"$e\"" "TryExec=$ai_out" ${icon:+"Icon=$icon"} Terminal=false 'Categories=Game;' > "$apps/infamous2-appimage.desktop"
}
ai_done() {   # ai_done <its version>: it is at ai_out
    printf '%s\n%s\n' "$ai_out" "$1" > "$ai_note"
    ai_said="Your AppImage is ready:
$ai_out"
    ai_menu_entry
    [ -n "$ai_old" ] && [ "$ai_old" != "$ai_out" ] && printf '%s\n' "$ai_old" > "$here/work/appimage-before"
    [ -n "$ai_old" ] && [ "$ai_old" != "$ai_out" ] && [ -f "$ai_old" ] && ai_said="$ai_said

The old one is still there. Try the new one first; then you can delete the old one yourself ($(gb "$(stat -c %s "$ai_old")") GB):
$ai_old"
    command -v fusermount3 >/dev/null 2>&1 || command -v fusermount >/dev/null 2>&1 || ai_said="$ai_said

This PC lacks FUSE, which AppImages need to start: install your distribution's package fuse3."
    msg info "$ai_said

It has your whole game in it: it is for your own PCs only. Never share it."
}
ai_make() {   # packs the game as it is built here
    local dir ver opt=() c have out="$here/work/logs/appimage.log" why rc data="${INFAMOUS2_DATA:-${XDG_DATA_HOME:-$HOME/.local/share}/infamous2}" again=""
    ver="$(ai_ver)"; ver="${ver:-local}"
    c="$(cat "$here/work/setup-built-from" 2>/dev/null)"
    if [ -n "$c" ] && [ "$c" != "$(tail -n 1 "$here/port-version.txt" 2>/dev/null)" ]; then
        msg info "The game here was built with another version of the port than the one in this folder. Choose Rebuild first, then make the AppImage."
        return 1
    fi
    ai_find
    dir="$(ai_dir)"
    ai_closed && ai_tool || return 1
    while :; do
        have="You have no AppImage yet, or it was not found."
        [ -n "$ai_old" ] && have="The one you have${ai_old_ver:+ ($ai_old_ver)}:
$ai_old"
        ai_newer && have="$have
It is newer than the game in this folder ($ver). Cancel and choose \"Look for a new version\" first, to get the newest one."
        ai_out="$dir/inFAMOUS2-$ver-x86_64.AppImage"
        again=""; [ -e "$ai_out" ] && again="
There is one of this version already: the new one takes its place when it is finished."
        c="$(menu "An AppImage is one single file with your finished game in it. It starts with a double-click, and you can
copy it to your other PCs. Your saves and settings are kept outside it, so a newer AppImage goes on with them.
It is about as big as the game and takes some minutes to make.

$have

The new one will be:
$ai_out$again" make "Make it" folder "Put it in another folder" mine "Show where the AppImage I have is")" || return 1
        case "$c" in
            make) ;;
            folder) c="$(ai_folder "$dir")" && [ -d "$c" ] && dir="${c%/}"; continue ;;
            mine)
                c="$(pick_file "Choose your inFAMOUS 2 AppImage" "AppImage" "*.AppImage")" && [ -f "$c" ] || continue
                ai_mine "$c"; dir="$(dirname "$c")"; continue ;;
            *) return 1 ;;
        esac
        why="$(bash "$here/tools/appimage/build-appimage.sh" --check "$here" "$dir/.inFAMOUS2-check.AppImage" 2>&1)" && break
        msg error "It can't be made there: $(printf '%s\n' "$why" | tail -n 2)"
    done
    # the saves of this folder: only for the very first start of an AppImage on a PC (tools/appimage/AppRun)
    if [ ! -e "$data/.seeded" ] && [ -n "$(ls -A "$here/game/gamedata/dev_hdd0/home/00000001/savedata" 2>/dev/null)" ] \
       && ask "Put a copy of your saves in the AppImage, so that it goes on where you are now?" "Yes" "No, start fresh"; then opt=(--with-saves); fi
    ai_size="$(du -sbLc "$here/game/disc" "$here/work/port/build" 2>/dev/null | tail -n 1 | cut -f1)"; ai_size="${ai_size:-1}"
    rm -f "$ai_out.new"
    job "$out" "Making your AppImage..." ai_percent stop bash "$here/tools/appimage/build-appimage.sh" ${opt[@]+"${opt[@]}"} "$here" "$ai_out.new"; rc=$?
    if [ $rc = 0 ] && mv -f "$ai_out.new" "$ai_out"; then ai_done "$ver"; return 0; fi
    [ $rc = 130 ] || msg error "The AppImage was not made:

$(job_why "$out")

Everything it said is in $out"
    return 1
}
ai_folder() {   # ai_folder <start>: prints the folder the player picked
    local d
    case $ui in
        zenity) zenity --file-selection --directory --title="Where to put the AppImage" --filename="$1/" 2>/dev/null | tail -n 1 ;;
        kdialog) kdialog --title "Where to put the AppImage" --getexistingdirectory "$1" 2>/dev/null | tail -n 1 ;;
        *) read -r -p "Folder: " d; printf '%s\n' "$d" ;;
    esac
}
ai_mine() {   # ai_mine <file>: the player showed where their AppImage is
    ai_old="$1"; ai_old_ver="$(ai_name_ver "$1")"
    printf '%s\n%s\n' "$ai_old" "$ai_old_ver" > "$ai_note"
}
ai_dir() {   # (after ai_find) where the next AppImage goes: the folder chosen in the port's window, else beside the one there is
    local d; d="$(sed -n 1p "$here/work/appimage-folder" 2>/dev/null)"
    if [ -n "$d" ] && [ -d "$d" ]; then printf '%s\n' "$d"
    elif [ -n "$ai_old" ]; then dirname "$ai_old"
    elif [ -d "$HOME/Games" ]; then printf '%s\n' "$HOME/Games"
    else printf '%s\n' "$HOME"; fi
}
ai_newer() {   # 0 = the AppImage the player has is of a newer version than this folder
    local v; v="$(ai_ver)"
    [ -n "$v" ] && [ -n "$ai_old_ver" ] && [ "$v" != "$ai_old_ver" ] && printf '%s\n%s\n' "$v" "$ai_old_ver" | sort -V -C
}
ai_label() {   # the main menu's line
    ai_find || { echo "Make an AppImage (the whole game in one file)"; return; }
    if [ "$ai_old_ver" = "$(ai_ver)" ]; then echo "Make my AppImage again"
    elif ai_newer; then echo "Make an AppImage of this older version ($(ai_ver))"
    else echo "Update my AppImage${ai_old_ver:+ ($ai_old_ver)} to this version"; fi
}
ai_take() {   # this folder has no game yet, but the player has an AppImage: 0 = a new AppImage was made from it, 1 = the usual way
    local c todo="$here/work/appimage-to-pack" out="$here/work/logs/appimage.log" from=() rc ready
    ai_find || return 1
    if [ -f "$todo" ]; then c="$(menu "Your AppImage's update was not finished. What now?" on "Go on with it" usual "Install from my game folder instead")" || exit 0
    elif [ -e "$here/game/disc" ] || [ -L "$here/game/disc" ] || ai_newer; then return 1
    else
        c="$(menu "You have an AppImage of the game${ai_old_ver:+ ($ai_old_ver)}:
$ai_old

Your game can be taken out of it, built with this version$( v="$(ai_ver)"; printf '%s' "${v:+ ($v)}" ), and packed into a new AppImage. It takes
15-60 minutes and about $(( $(gb "$(stat -c %s "$ai_old")") * 5 / 2 )) GB of free space. Your saves and settings stay, and so does the old AppImage." \
             on "Update my AppImage" usual "Install from my game folder instead")" || exit 0
        from=(--from "$ai_old")
    fi
    [ "$c" = on ] || { [ -n "$c" ] || exit 0; return 1; }
    ai_closed && ai_tool || exit 0
    job "$out" "Taking your game out of the AppImage..." - stop \
        bash -c 'cd "$1" && shift && exec bash "$@"' - "$(dirname "$ai_old")" "$here/tools/appimage/update.sh" ${from[@]+"${from[@]}"} "$here"; rc=$?
    ready="$(sed -n 's/^Ready: //p' "$out" | tail -n 1)"
    if [ $rc = 0 ] && [ -f "$ready" ]; then ai_out="$ready"; ai_done "$(ai_ver)"; return 0; fi
    [ $rc = 130 ] || msg error "The AppImage was not updated:

$(job_why "$out")

Open the installer again to go on. Everything it said is in $out"
    exit 1
}
