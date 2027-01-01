# The port's window on Linux

One window to play, set up, update and look after the game. It is the same window as on Windows, with one page more: **Tools**.

![The window: the big button, the settings, and the Tools button](linux/home.jpg)

- [Open it](#open-it)
- [The big button](#the-big-button)
- [Settings](#settings)
- [Install, or build again](#install-or-build-again)
- [When your PC lacks something](#when-your-pc-lacks-something)
- [Update](#update)
- [Tools: your AppImage, your folders, this PC](#tools)
- [When something stops](#when-something-stops)
- [Language](#language)
- [Mouse, keyboard and controller](#mouse-keyboard-and-controller)
- [Where everything is](#where-everything-is)
- [Questions](#questions)
- [For developers](#for-developers)

## Open it

Double-click **Install inFAMOUS 2** in the port's folder.

**The very first install** asks its questions in simple windows like this one, because the port's window is built on your PC,
at the end of that install. From then on, the same double-click opens the port's window.

![The first install asks in simple windows](linux/first-install.jpg)

You will see the simple windows later too if the port's window can't be built or can't open. They can do the same work, and they
are also where you [add the game to Steam](#add-to-steam).

## The big button

The red button always does the next thing that makes sense:

| It says | What it does |
|---|---|
| **PLAY!** | Starts the game. |
| **UPDATE!** | A new version is out. Gets it and builds the game again. **JUST PLAY**, above it, starts the game as it is. |
| **INSTALL!** | Builds the game from your own copy. |
| **PREPARE MY PC!** | Your PC lacks something. Installs it with your system's own package manager. |
| **LOOK AGAIN!** | Your PC lacks something that you have to install yourself. Looks again after you did. |
| **TRY AGAIN!** | The work stopped. Goes on from there. |
| **CLOSE** | The window can't work in this folder. The right side says why. |

The yellow note beside the button says what is going on. The white one explains what the mouse is over.

## Settings

Every setting of the game's F2 menu is here too, on nine pages. Point at a setting to read what it does. **Click** for the next value,
**right click** for the one before. A grey row that says *In game (F2)* only works while the game runs. **RESET THIS PAGE** puts the
page back to the port's own values.

![The nine pages of settings](linux/settings.jpg)

| Page | What is on it |
|---|---|
| **Display** | frame rate cap, V-Sync, fullscreen, aspect ratio, field of view, first person |
| **Quality** | quality preset, resolution, upscaling, anti-aliasing, texture filtering, sharpening, HD texture pack |
| **World** | how far you see details, far shadows, how many people are on the streets |
| **Lighting and effects** | shadows, ambient occlusion, glow, depth of field, tones, and a way back to the PS3's look |
| **Controls** | controller or keyboard, button icons, vibration, mouse camera, map speed |
| **Audio and language** | volume, speakers, the game's language, voices and texts, the menu's language |
| **Interface** | menu theme, HUD size, Discord, quick saves, play time, performance display |
| **Mods** | mods on or off, their folder, Cole's guns, texture packs |
| **Updates and about** | update now, look for updates by itself |

**HD textures:** unpack their zip into the port's folder, so that a folder named `hdtex` is in it. Then turn on *HD texture pack* under
Quality. On Linux the window does not unpack the zip for you.

## Install, or build again

**Install again**, at the top of the window, opens this page. Use it to repair the game or to build it from another copy.

![The install page](linux/install.jpg)

1. **Your game.** Drop its folder, its `.iso` or its `.pkg` on the window, or choose it with a button. It is checked at once: you see which
   edition it is, or what is wrong. If the game is already in the port's folder, it is chosen by itself.
2. **What will happen.** How long it takes on your PC, how much space it needs, and what it downloads.
3. **Options.** *Copy the game into this folder* takes about 15 GB more. Without it a game folder is used where it is, and it has to be
   there whenever you play.
4. Press **INSTALL!**

An encrypted disc image needs its key file (`.dkey` or `.ird`), and the PSN version its license (`.rap`). The window asks for it:

![An encrypted disc image: the window asks for the key file](linux/key-needed.jpg)

While it works, the right side shows every step and what the script says. You can use your PC meanwhile.

![Building the game](linux/building.jpg)

At the end the game's shaders are prepared for your graphics card, so you don't wait for them in the game. **Skip this step** leaves that to the
game's first start.

![Preparing the shaders](linux/shaders.jpg)

**Stop** asks first. What is done so far is kept; start it again to go on.

![The window asks before it stops something](linux/question.jpg)

**How long it takes:** on a mini PC with a 6-core Ryzen 5 6600H, the first install took 25 minutes, with 2.4 GB of downloads. Building again
took 5 minutes.

## When your PC lacks something

The window looks by itself what the game needs, for example a Vulkan driver, and names what is missing.

![Something is missing: PREPARE MY PC](linux/missing.jpg)

**PREPARE MY PC!** installs it with your system's own package manager. Your system asks for your password in its own window; the port never sees it.

Some systems, like SteamOS and Bazzite, have read-only folders, and there the port can't install anything. The note then says what to do, and
the button says **LOOK AGAIN!**. *Install without what is missing* goes on anyway.

The packages of every distribution are in [LINUX.md](LINUX.md).

## Update

When it opens, the window asks GitHub whether a new version is out. It does not when *Check automatically* is off (Updates and about).

![A new version is out](linux/new-version.jpg)

**UPDATE!** does everything in one go:

1. makes a copy of your saves, and gets the new version;
2. builds the game again;
3. makes your AppImage again, if you have one.

![Updating: the steps, the AppImage is the last](linux/updating.jpg)

Your saves, settings, controls and mods stay. If the update doesn't work out, you keep the game you have.

To leave your AppImage as it is, press **Update** at the top of the window and untick *Update my AppImage too* before you start.

![The Update page, with the box for the AppImage](linux/update.jpg)

## Tools

The **TOOLS** button opens the page with your files and what this PC needs. **BACK** goes back to the settings.

![The Tools page](linux/tools.jpg)

### The game

The two lines are the port's folder, and the game's own data in it, with your saves. **Open the folder** and **Open my saves** show them in your
file manager.

### Your AppImage

An AppImage is one single file with your finished game in it, about 15 GB. It starts with a double-click, and you can copy it to
your other PCs. **It holds your game: never share it.**

| Press | What it does |
|---|---|
| **MAKE AN APPIMAGE** | Makes your first one. |
| **UPDATE MY APPIMAGE** | The one you have is older than the game here: makes a new one. The old file stays. |
| **MAKE IT AGAIN** | It is of this version already: the new one takes its place when it is finished. |
| **Open its folder** | Shows the file in your file manager. |
| **It is another file** | Choose the right file, when the window found the wrong one, or none. |
| **Put the next one in another folder** | Choose where the next one goes. |
| **Move the one before it to the trash** | Frees its space. It is there after an update. Try the new one first: the window asks. |

The window finds your AppImage by itself: the one it made last, else the one your application menu starts, else the newest in
the usual folders, like `~/Games` and `~/Downloads`. The line under the text is always the file it means.

![Making an AppImage](linux/appimage.jpg)

An AppImage keeps its saves and settings outside itself, in `~/.local/share/infamous2`. So a newer AppImage goes on where the old one was.
They are not the saves of the game in the port's folder. The very first AppImage takes a copy of those saves with it.

If the AppImage is **newer** than the game in this folder, the button opens the Update page: update first, then make the AppImage.

### This PC

Says that your PC has everything, or what is missing, with a button that installs it. It also warns when FUSE is missing, which AppImages need to start.

![Tools, with no AppImage yet and something missing](linux/tools-missing.jpg)

### Add to Steam

The link at the bottom opens the simple windows. Choose *Add to Steam* there.

## When something stops

![It stopped: the reason, and what you can do](linux/failed.jpg)

- **What happened** has the reason.
- **TRY AGAIN!** goes on from there.
- **OPEN THE LOG** opens everything the scripts said (`work/setup.log`).
- **REPORT THE PROBLEM** makes a zip of the logs and opens it with the port's GitHub page. Your user name, your home folder and your PC's name are taken out
  of it; names of other folders stay in. Look through it, add it to the page, and press Submit there. **Nothing is sent before that.**

| You see | What to do |
|---|---|
| *Unpack the whole zip first* | The program is alone in its folder. Unpack the whole download into one folder. |
| *Move it to another folder* | The port can't write where it is. Move its folder into your home folder. |
| *The game is already open* | Save and quit the game first. |
| *The game did not start* | Press PLAY! again. Its log is `work/play-window.log`. |
| *The game here was built with another version* | Press **Install again**, then make the AppImage. |

## Language

The window is in **English** until you pick another language at its top right: العربية, 简体中文, Português (Brasil) or Español. It switches at once and stays for
the next time. It is the setting *Menu language* (Audio and language), so the game's F2 menu uses it too. With *Automatic* there, the
F2 menu takes your system's language, and this window stays in English.

![The window in Spanish](linux/spanish.jpg)

What the scripts say, and some of their errors, are in English in every language. The texts that are new on Linux are in English and
Spanish so far; in the other languages these few stay English.

## Mouse, keyboard and controller

| | Mouse | Keyboard | Controller |
|---|---|---|---|
| Choose | point | arrows, Tab | D-pad or stick |
| Press, next value | click | Enter or Space | bottom button |
| The value before | right click | left arrow on a setting | left on a setting |
| Another settings page | click its name | Page Up, Page Down | shoulder buttons |
| Back | *Back* | Esc | right button |

On the page with the settings, Esc closes the window. While something is being built, closing asks first.

## Where everything is

All of it is in the port's folder, except the AppImage and its saves:

| What | Where |
|---|---|
| The saves of the game here | `game/gamedata/dev_hdd0/home/00000001/savedata` |
| Copies of them, made at every start and update | `saves-backup` |
| The settings | `settings.ini` |
| The log of an install, an update or an AppImage | `work/setup.log` |
| A bug report's zip | `play/bug-report-….zip` |
| This window | `work/installer` |
| The saves and settings of the AppImage | `~/.local/share/infamous2` |

**To remove the port**, delete its folder. Your saves are in it: keep a copy of them first if you want them.

## Questions

**Does it change my copy of the game?** No. It only reads it.

**Does it install anything on my system?** Only when you press PREPARE MY PC! or INSTALL WHAT IS MISSING. The rest stays in the port's folder, apart from an entry in
your application menu.

**Can I use the simple windows instead?** Yes: `PORT_NO_WINDOW=1 bash tools/install_gui.sh`. For a terminal or a script, there is [the command line](CLI.md).

**Can I close it while I play?** It closes by itself when the game is up.

## For developers

- The window is `tools/installer` (C++, SDL3, Dear ImGui). On Linux every button runs a command of `tools/window.sh`, and its first lines list them. That script starts
  `setup.sh`, `inf2.sh`, `tools/play.sh` and `tools/appimage/build-appimage.sh`, and asks nothing.
- `tools/setup.sh` builds it at its end with the compiler and the SDL3 it has already, so it needs no package of the system. By hand:
  `sh tools/installer/build.sh port`, or `sh tools/installer/build.sh` with the system's own (packages: [LINUX.md](LINUX.md)).
- Tests, without a game: `bash tests/setup/test_install_gui.sh` (about 25 seconds).
- The pictures here are from the test build: `sh tools/installer/build.sh port pictures`, then
  `work/installer-pictures/inFAMOUS\ 2 --folder <port> --page tools --shot tools.bmp`. Its pages show made-up examples. The names are in
  `PicturePage` in `main.cpp`.
- New texts: `python tools/menu_lang.py check --lang es` lists what has no translation. More in [tools/installer/README.md](../tools/installer/README.md).
