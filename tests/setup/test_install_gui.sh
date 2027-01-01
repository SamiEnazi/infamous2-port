#!/usr/bin/env bash
# bash tests/setup/test_install_gui.sh: the Linux installer's windows for what is missing, updates and the AppImage
# (tools/install_gui.sh with tools/install_gui_more.sh), in a made-up port folder. Linux only, in about 20 seconds.
# Its two halves run at the same time (one of them: the word first or second).
# No game, no network, no window, nothing outside a temporary folder: zenity, pkexec, curl, appimagetool and inf2.sh are
# stand-ins; tools/linux_deps.sh and tools/appimage/*.sh are the real ones.
set -u
[ "$(uname -s)" = Linux ] || { echo "Linux only."; exit 2; }
case "${1:-}" in
    "") bash "$0" first & a=$!; bash "$0" second & b=$!; rc=0; wait $a || rc=1; wait $b || rc=1; exit $rc ;;
    first|second) half="$1" ;;
    *) echo "first, second or nothing"; exit 2 ;;
esac
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
t="$(mktemp -d)" && [ -d "$t" ] || exit 2
trap 'rm -rf "${t:?}"' EXIT
bad=0; n=0; cases=0
say() { n=$((n + 1)); [ "$1" = 0 ] || { bad=$((bad + 1)); echo "FAILED ($name): $2"; sed 's/^/    /' "$c/seen"; }; }
has() { grep -qF -- "$1" "$c/seen"; say $? "should show \"$1\""; }
hasnt() { ! grep -qF -- "$1" "$c/seen"; say $? "should not show \"$1\""; }
is() { [ "$1" = "$2" ]; say $? "\"$1\" is not \"$2\""; }
fake() { printf '#!/bin/bash\n%s\n' "$3" > "$1/$2"; chmod +x "$1/$2"; }

# every window takes the next line of the file "answers": a tag for a list, yes or no for a question, a path for a folder
mkdir -p "$t/bin"
fake "$t/bin" zenity 'printf "%s\n" "WINDOW $*" >> "$T/seen"
case "$1" in --progress) exec cat >> "$T/bar" ;; --info|--error) exit 0 ;; esac
a="$(head -n 1 "$T/answers")"; sed -i 1d "$T/answers"
case "$a" in ""|no) exit 1 ;; yes) exit 0 ;; *) printf "%s\n" "$a" ;; esac'
fake "$t/bin" pkexec 'echo "pkexec $*" >> "$T/did"; [ ! -e "$T/refuse" ] || exit 126; : > "$T/sys/usr/lib64/libvulkan.so.1"'
fake "$t/bin" pgrep 'exit 1'

new() {   # new <the case's name> [built]: a folder of its own for each case, with a home, a port folder and a system
    name="$1"; cases=$((cases + 1)); c="$t/case$cases"; home="$c/home"; p="$c/port dir"
    games="$home/Games"; apps="$home/.local/share/applications"; e="$apps/infamous2-appimage.desktop"
    ai="$games/inFAMOUS2-v1.0.0-x86_64.AppImage"; ai2="$games/inFAMOUS2-v1.0.1-x86_64.AppImage"
    mkdir -p "$games" "$p/tools" "$p/work" "$c/sys"/{etc,usr/lib64,usr/share/vulkan/icd.d,sys/class/drm/card1/device}
    : > "$c/seen"; : > "$c/did"; : > "$c/bar"
    printf 'PRETTY_NAME="Made up"\nID=cachyos\nID_LIKE=arch\n' > "$c/sys/etc/os-release"; echo 0x1002 > "$c/sys/sys/class/drm/card1/device/vendor"
    : > "$c/sys/usr/lib64/libvulkan.so.1"; : > "$c/sys/usr/lib64/libSDL3.so.0"; : > "$c/sys/usr/share/vulkan/icd.d/radeon_icd.json"
    cp -r "$repo"/tools/{install_gui.sh,install_gui_more.sh,linux_deps.sh,linux_deps.txt,libc_headers.sh,buildenv.sh,appimage,play.sh,saves_backup.sh,playlog_report.py,hitch_stacks.py,dlc_readme.txt} "$p/tools/"
    printf 'Release v1.0.0 (x.zip)\n' > "$p/port-version.txt"
    for f in LICENSE README.md supporters.json; do echo x > "$p/$f"; done
    mkdir -p "$p/assets" "$p/engine/docs" "$p/work/fw"; : > "$p/engine/docs/input.example.toml"; : > "$p/work/EBOOT.elf"
    fake "$p" setup.sh 'echo "setup $*" >> "$T/did"; exit 1'
    # status: v1.0.1 is out; update: gets and builds it; install: builds what is there
    fake "$p" inf2.sh 'here="$(cd "$(dirname "$0")" && pwd)"; echo "inf2 $*" >> "$T/did"
build() { b="$here/work/port/build"; mkdir -p "$b"; printf "#!/bin/sh\n" > "$b/Infamous2Recomp"; chmod +x "$b/Infamous2Recomp"; echo g > "$b/libInfamous2Game.so"; }
case "$1" in
  status) echo "{\"type\":\"result\",\"data\":{\"state\":\"installed\",\"installed\":true,\"update\":{\"state\":\"${STATE:-available}\",\"installed\":\"v1.0.0\",\"latest\":\"v1.0.1\",\"title\":null,\"message\":\"no answer\"}}}" ;;
  update) echo " 10% Downloading"; sleep 1.5; [ -z "${BREAK:-}" ] || { echo "the disk is full"; exit 79; }
          echo "Release v1.0.1 (x.zip)" > "$here/port-version.txt"; build; echo "100% Ready" ;;
  install) echo " 50% Building"; build; echo "100% Ready" ;;
esac'
    [ -z "${2:-}" ] || { game; T="$c" bash "$p/inf2.sh" install > /dev/null; : > "$c/did"; }
}
game() {
    mkdir -p "$p/game/disc/PS3_GAME" "$p/game/dev_hdd0" "$p/game/dev_flash"
    echo sfo > "$p/game/disc/PS3_GAME/PARAM.SFO"; echo png > "$p/game/disc/PS3_GAME/ICON0.PNG"
}
run() {   # run <answer>...
    printf '%s\n' "$@" > "$c/answers"
    env -u WAYLAND_DISPLAY -u XDG_DATA_HOME -u INFAMOUS2_DATA DISPLAY=:made-up HOME="$home" T="$c" LD_ROOT="$c/sys" LD_ARCH=x86_64 LH_GLIBC=2.41 \
        PORT_STEAM_ROOT="$c/no-steam" PATH="$t/bin:$PATH" timeout 60 bash "$p/tools/install_gui.sh" > "$c/out" 2>&1 < /dev/null
    is "$(grep -iE 'unbound|syntax error|command not found|No such file' "$c/out")" ""
}

if [ $half = first ]; then
# ---- what is missing
new "nothing missing, not built"; run no; hasnt "still needs"; has "This builds inFAMOUS 2"
new "missing, installed by the button"; rm "$c/sys/usr/lib64/libvulkan.so.1"; run install no
has "MISSING: Vulkan loader"; has "--no-cancel"; has "This builds inFAMOUS 2"
is "$(cat "$c/did")" "pkexec pacman -S --needed --noconfirm vulkan-icd-loader"
new "missing, password refused, then closed"; rm "$c/sys/usr/lib64/libvulkan.so.1"; : > "$c/refuse"; run install; has "Nothing was installed"; hasnt "This builds"
new "missing, go on anyway"; rm "$c/sys/usr/lib64/libvulkan.so.1"; run on no; has "This builds inFAMOUS 2"; is "$(cat "$c/did")" ""
new "a system with read-only folders has no install button"; sed -i 's/cachyos/steamos/' "$c/sys/etc/os-release"; rm "$c/sys/usr/lib64/libvulkan.so.1"
run; has "Distrobox"; hasnt "asks for your password"
new "check from the menu" built; run check; has "has everything the game needs"

# ---- updates
new "no newer version" built; STATE=current run update; has "You have the newest version (v1.0.0)."; hasnt "A new version is out"
new "GitHub gives no answer" built; STATE=unknown run update; has "no answer"
new "update refused" built; run update no; has "A new version is out: v1.0.1"; is "$(grep -c "inf2 update" "$c/did")" 0
new "update" built; run update yes; has "is ready to play"; is "$(cat "$p/port-version.txt")" "Release v1.0.1 (x.zip)"; grep -q "^# Downloading" "$c/bar"; say $? "the bar says what it does"
new "update fails" built; BREAK=1 run update yes; has "the disk is full"; hasnt "is ready to play"

else
# ---- the AppImage. The stand-in makes a script that can give its files back, as --appimage-extract does
fake "$t/bin" appimagetool '[ -z "${NOPACK:-}" ] || { echo "the packer broke"; exit 1; }
out="${@: -1}"; d="${@: -2:1}"
{ printf "%s\n" "#!/bin/bash" "mkdir -p squashfs-root; sed 1,/^DATA/d \"\$0\" | tar x -C squashfs-root \"./\$2\" 2>/dev/null; exit 0" DATA; tar c -C "$d" .; } > "$out"; chmod +x "$out"'
new "the first AppImage, in the menu, then updated with the port, then made again" built
run appimage make yes; has "Your AppImage is ready"; has "Never share it"; hasnt "a copy of your saves"
is "$(ls "$games")" "${ai##*/}"; is "$(grep ^Exec= "$e")" "Exec=\"$ai\""; is "$(ls "$p/work" | grep -c AppDir)" 0
: > "$c/seen"; run update yes yes make; has "The old one is still there"; is "$(ls "$games" | wc -l)" 2; is "$(grep ^Exec= "$e")" "Exec=\"$ai2\""
: > "$c/seen"; run appimage make; has "Make my AppImage again"; has "takes its place"; is "$(ls "$games" | wc -l)" 2
new "packing fails" built; NOPACK=1 run appimage make; has "the packer broke"; is "$(ls -A "$games")" ""; [ ! -e "$p/work/appimage-mine" ]; say $? "it is not remembered"
new "a game built from another version is not packed" built; echo "Release v0.9.0 (x.zip)" > "$p/work/setup-built-from"; run appimage make; has "Choose Rebuild first"; is "$(ls -A "$games")" ""
new "another folder" built; mkdir "$home/My games"; run appimage folder "$home/My games" make no; is "$(ls "$home/My games")" "${ai##*/}"; [ ! -e "$e" ]; say $? "no menu entry"
new "with saves" built; mkdir -p "$p/game/gamedata/dev_hdd0/home/00000001/savedata/S1"; run appimage make yes no; has "a copy of your saves"; grep -qa S1 "$ai"; say $? "the saves are in it"
new "an AppImage the menu starts is found, its entry kept" built; old="$games/inFAMOUS2-v0.9.0-x86_64.AppImage"; echo old > "$old"
mkdir -p "$apps"; entry() { printf '[Desktop Entry]\nName=Mine\nExec="%s"\nTryExec=%s\n' "$1" "$1"; }; entry "$old" > "$apps/infamous2-port.desktop"
run appimage make; has "Update my AppImage (v0.9.0)"; is "$(cat "$apps/infamous2-port.desktop")" "$(entry "$ai")"; is "$(cat "$old")" old
new "the windows say where things are; an AppImage in a usual folder is found" built; mkdir "$home/Downloads"; echo old > "$home/Downloads/inFAMOUS2-v0.8.0-x86_64.AppImage"
run appimage; has "The game: $p"; has "Your AppImage (v0.8.0): $home/Downloads/inFAMOUS2-v0.8.0"; has "$home/Downloads/${ai##*/}"
new "an AppImage newer than the port is not offered an update to an older version" built; echo new > "$games/inFAMOUS2-v1.10.0-x86_64.AppImage"
run appimage; has "Make an AppImage of this older version (v1.0.0)"; has "It is newer than the game in this folder"; hasnt "Update my AppImage"
new "the player shows where the AppImage is" built; mkdir "$home/far away"; echo old > "$home/far away/inFAMOUS2-v0.8.0-x86_64.AppImage"
run appimage mine "$home/far away/inFAMOUS2-v0.8.0-x86_64.AppImage" make no; has "You have no AppImage yet"; is "$(ls "$home/far away" | wc -l)" 2; has "The old one is still there"

# ---- a new, empty port folder and an AppImage of the version before
ours() {   # an AppImage of v1.0.0 in the menu, and a new folder of v1.0.1 without a game
    new "$1" built; run appimage make yes; p="$c/new port"; cp -r "$c/port dir" "$p"; mv "$p/game" "$p/work" "$c/"; mkdir -p "$p/work/fw"; : > "$p/work/EBOOT.elf"
    echo "Release v1.0.1 (x.zip)" > "$p/port-version.txt"; : > "$c/seen"
}
ours "from the AppImage: packing breaks, then it goes on"
NOPACK=1 run on; has "You have an AppImage of the game (v1.0.0)"; has "the packer broke"; is "$(cat "$p/game/disc/PS3_GAME/PARAM.SFO")" sfo
: > "$c/seen"; mv "$p/work/port" "$c/port-built"; run on; has "was not finished"; is "$(ls "$games" | wc -l)" 2; is "$(grep ^Exec= "$e")" "Exec=\"$ai2\""
ours "an AppImage is there, the usual way is chosen"; run usual no; has "This builds inFAMOUS 2"

# ---- appimagetool is missing: asked first, and a wrong file is not used
mkdir "$t/lean"; for x in /usr/bin/*; do [ "${x##*/}" = appimagetool ] || ln -s "$x" "$t/lean/"; done   # the system without its own appimagetool
mv "$t/bin/appimagetool" "$t/appimagetool-aside"; PATH="$t/lean"
fake "$t/bin" curl 'echo "curl $*" >> "$T/did"; while [ "$1" != -o ]; do shift; done; echo wrong > "$2"'
new "the download refused" built; run appimage no; has "needs the program appimagetool"; is "$(cat "$c/did")" ""
new "a wrong download" built; run appimage yes; has "not the expected file"; [ ! -e "$p/tools-cache/appimage/appimagetool" ]; say $? "it is not used"; is "$(ls -A "$games")" ""
fi

echo "$half half: $n checks, $bad failed"; [ $bad = 0 ]
