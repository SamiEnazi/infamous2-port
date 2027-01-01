# What Linux needs to build the port

`./setup.sh` needs almost nothing from your system. It downloads the compiler (LLVM), CMake, Ninja, Python, the C and C++ headers and SDL3's source itself, in fixed versions, into the port's own folder. They are the same on every distribution.

To see what your system still needs:

```sh
bash tools/linux_deps.sh            # to build and play the game
bash tools/linux_deps.sh launcher   # to build the launcher's window too
bash tools/linux_deps.sh tests      # to run the command line's test too
bash tools/linux_deps.sh all        # all three
```

Setup builds the port's window at its end with the compiler and the SDL3 it has made itself, so that needs no package either. `launcher` above is only for building the window by hand with your system's own compiler. What the window does: [LINUX_WINDOW.md](LINUX_WINDOW.md).

The installer's windows (**Install inFAMOUS 2**) show the same before the first install, with a button that installs what is missing.

The script only looks. It installs nothing, and prints the command that gets what is missing. `bash tools/linux_deps.sh list` shows the packages of every distribution. The exit code is 0 when nothing is missing and 1 when something is.

To check your copy of the game, the processor and the free space, use `./inf2.sh check --game <path>`.

## What every system must have

- A 64-bit x86 processor with SSE4.2. With AVX2 the game runs faster.
- glibc 2.35 or newer: Ubuntu 22.04, Debian 12, Fedora 36, SteamOS 3.5, or later. Alpine and other musl systems cannot run the game.
- About 20 GB of free space while it builds.

## Packages

Names in the same column belong to the same distribution and the ones made from it: CachyOS and Manjaro are Arch; Ubuntu, Mint and Pop!_OS are Debian; Nobara is Fedora.

| For | Arch | Debian, Ubuntu | Fedora | openSUSE | Void (glibc) | Gentoo |
|---|---|---|---|---|---|---|
| **The game** | | | | | | |
| Downloads | `curl` `tar` `gzip` | `curl` `tar` `gzip` | `curl` `tar` `gzip` | `curl` `tar` `gzip` | `curl` `tar` `gzip` | `net-misc/curl` `app-arch/tar` `app-arch/gzip` |
| Vulkan | `vulkan-icd-loader` | `libvulkan1` | `vulkan-loader` | `libvulkan1` | `vulkan-loader` | `media-libs/vulkan-loader` |
| AMD graphics | `vulkan-radeon` | `mesa-vulkan-drivers` | `mesa-vulkan-drivers` | `libvulkan_radeon` | `mesa-vulkan-radeon` | `media-libs/mesa` |
| Intel graphics | `vulkan-intel` | `mesa-vulkan-drivers` | `mesa-vulkan-drivers` | `libvulkan_intel` | `mesa-vulkan-intel` | `media-libs/mesa` |
| SDL3, if setup cannot build it | `sdl3` | `libsdl3-0` | `SDL3` | `libSDL3-0` | `SDL3` | `media-libs/libsdl3` |
| The installer's windows (optional) | `zenity` | `zenity` | `zenity` | `zenity` | `zenity` | `gnome-extra/zenity` |
| **The launcher** | | | | | | |
| C++ compiler | `gcc` | `g++` | `gcc-c++` | `gcc-c++` | `gcc` | `sys-devel/gcc` |
| pkg-config | `pkgconf` | `pkg-config` | `pkgconf-pkg-config` | `pkgconf-pkg-config` | `pkg-config` | `virtual/pkgconfig` |
| SDL3 | `sdl3` | `libsdl3-dev` | `SDL3-devel` | `SDL3-devel` | `SDL3-devel` | `media-libs/libsdl3` |
| **The command line's test** | | | | | | |
| Python | `python` | `python3` | `python3` | `python3` | `python3` | `dev-lang/python` |
| jsonschema | `python-jsonschema` | `python3-jsonschema` | `python3-jsonschema` | `python3-jsonschema` | `python3-jsonschema` | `dev-python/jsonschema` |

- **NVIDIA:** install NVIDIA's own driver the way your distribution describes.
- **KDE:** `kdialog` does the same as zenity, and most KDE desktops have it.
- **Gentoo:** Mesa needs the `vulkan` USE flag and your card in `VIDEO_CARDS`.
- **Debian 12, Ubuntu 22.04 and 24.04** have no SDL3 packages. The game only needs them when setup cannot build its own SDL3.
- **SteamOS, Bazzite and other systems with read-only folders** have what the game needs. Build the launcher inside a container, for example with Distrobox.
- **NixOS:** build and play inside [`tools/nixos/fhs-env.nix`](../tools/nixos/fhs-env.nix). Its first lines say how.

The names are in [`tools/linux_deps.txt`](../tools/linux_deps.txt), which the script reads. Change them there first, then here: `bash tests/setup/test_linux_deps.sh` fails when this page lacks one.
