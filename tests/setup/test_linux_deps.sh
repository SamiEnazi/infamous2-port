#!/usr/bin/env bash
# bash tests/setup/test_linux_deps.sh: tools/linux_deps.sh on made-up systems (no game; also runs in Git Bash, in under a minute),
# and that docs/LINUX.md names every package of tools/linux_deps.txt.
set -u
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
t="$(mktemp -d)"; trap 'rm -rf "$t"' EXIT
bad=0; n=0
say() { n=$((n + 1)); [ "$1" = 0 ] || { bad=$((bad + 1)); echo "FAILED: $2"; printf '%s\n' "${out:-}" | sed 's/^/    /'; }; }

tool() { printf '#!%s\nexec "%s" "$@"\n' "$BASH" "$(command -v "$2")" > "$1/$2"; chmod +x "$1/$2"; }
fake() { printf '#!%s\n%s\n' "$BASH" "$3" > "$1/$2"; chmod +x "$1/$2"; }
mkdir -p "$t/base"; for x in awk sed sort head tr cat uname readlink dirname grep getconf; do command -v $x >/dev/null && tool "$t/base" $x; done
# system <name> <ID> <ID_LIKE> <card's vendor> <driver's manifest or ->: a full system, for the tests to take things out of
system() {
    r="$t/$1"; mkdir -p "$r/etc" "$r/usr/lib64" "$r/usr/share/vulkan/icd.d" "$r/sys/class/drm/card1/device" "$r/bin"
    printf 'PRETTY_NAME="%s"\nID=%s\nID_LIKE="%s"\n' "$1" "$2" "$3" > "$r/etc/os-release"
    echo "$4" > "$r/sys/class/drm/card1/device/vendor"
    : > "$r/usr/lib64/libvulkan.so.1"; : > "$r/usr/lib64/libSDL3.so.0"
    [ "$5" = - ] || : > "$r/usr/share/vulkan/icd.d/$5"
    for x in curl tar gzip zenity c++ python3; do fake "$r/bin" $x "exit 0"; done
    fake "$r/bin" pkg-config 'echo 3.4.22'
}
run() { out="$(PATH="$r/bin:$t/base" CXX= LD_ROOT="$r" LD_ARCH="${arch:-x86_64}" LH_GLIBC="${glibc:-2.41}" "$BASH" "$repo/tools/linux_deps.sh" "$@" 2>&1)"; rc=$?; }
has() { case "$out" in *"$1"*) say 0 ;; *) say 1 "$r: should say \"$1\"" ;; esac; }
hasnt() { case "$out" in *"$1"*) say 1 "$r: should not say \"$1\"" ;; *) say 0 ;; esac; }
code() { say $([ "$rc" = "$1" ]; echo $?) "$r: exit code $rc, not $1"; }

system arch-full cachyos arch 0x1002 radeon_icd.json; run all; code 0; has "Nothing is missing."; hasnt MISS
rm "$r/usr/lib64/libSDL3.so.0"; run; code 0; has "note  SDL3"
rm "$r/bin/curl" "$r/usr/share/vulkan/icd.d/radeon_icd.json"; run; code 1; has "sudo pacman -S --needed curl vulkan-radeon"
: > "$r/usr/share/vulkan/icd.d/lvp_icd.json"; run; code 1; has "vulkan-radeon"   # a software driver is not the card's

system mint linuxmint "ubuntu debian" 0x8086 -; rm "$r/usr/lib64/libvulkan.so.1" "$r/bin/c++" "$r/bin/pkg-config"
run; code 1; has "sudo apt install libvulkan1 mesa-vulkan-drivers"; hasnt libsdl3-dev
run launcher; code 1; has "libvulkan1 mesa-vulkan-drivers g++ pkg-config libsdl3-dev"

system nobara nobara fedora 0x1002 radeon_icd.x86_64.json; fake "$r/bin" pkg-config "exit 1"; run launcher; code 1; has "sudo dnf install SDL3-devel"
system tumbleweed opensuse-tumbleweed "opensuse suse" 0x1002 -; run; code 1; has "sudo zypper install libvulkan_radeon"
system void void "" 0x8086 -; run; code 1; has "sudo xbps-install mesa-vulkan-intel"
system gentoo gentoo "" 0x1002 -; run; code 1; has "sudo emerge --ask --noreplace media-libs/mesa"

system nvidia debian "" 0x10de -; run; code 1; has "NVIDIA's own driver"; hasnt "sudo"
# two cards, one without a driver: the other draws the game
system two-cards fedora "" 0x1002 radeon_icd.x86_64.json; mkdir -p "$r/sys/class/drm/card0/device"; echo 0x10de > "$r/sys/class/drm/card0/device/vendor"
run; code 0; has "note  Vulkan driver"

system deck steamos arch 0x1002 radeon_icd.x86_64.json; run; code 0
rm "$r/bin/c++"; run launcher; code 1; has Distrobox; hasnt "sudo"
system bazzite bazzite fedora 0x1002 radeon_icd.x86_64.json; mkdir -p "$r/run"; : > "$r/run/ostree-booted"; rm "$r/bin/c++"; run launcher; code 1; has Distrobox; hasnt "sudo"

system tests-only arch "" 0x1002 radeon_icd.json; fake "$r/bin" python3 "exit 1"; run tests; code 1; has "sudo pacman -S --needed python-jsonschema"; run; code 0
rm "$r/bin/python3"; run tests; code 1; has "python python-jsonschema"
rm "$r/bin/zenity"; run; code 0; has "note  Installer's windows"

system nix nixos "" 0x1002 -; run; code 1; has fhs-env.nix; hasnt "sudo"
system unknown solus "" 0x1002 -; run; code 1; has "no package name is known"; hasnt "sudo"
system old rocky "rhel centos fedora" 0x1002 radeon_icd.x86_64.json; glibc=2.34 run; code 1; has "too old"; hasnt "sudo"
arch=aarch64 run; code 1; has "built for x86-64"
run nonsense; code 2; run list nonsense; code 2; run list; code 0

# the document has every name, and every family has every kind
out=""; doc="$(cat "$repo/docs/LINUX.md")"
while IFS= read -r p; do for w in $p; do case "$doc" in *"\`$w\`"*) say 0 ;; *) say 1 "docs/LINUX.md does not name $w" ;; esac; done
done < <(awk -F ' : ' '!/^#/ && NF == 3 { print $3 }' "$repo/tools/linux_deps.txt" | tr -d '\r' | sort -u)
k="$(awk -F ' : ' '!/^#/ && NF == 3 { c[$1]++; s[$2]=1 } END { for (w in s) m++; for (f in c) if (c[f] != m) print f }' "$repo/tools/linux_deps.txt")"
[ -z "$k" ]; say $? "linux_deps.txt: not every kind of package for: $k"

echo "$n checks, $bad failed"
[ $bad = 0 ]
