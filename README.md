<div align="center">

![inFAMOUS 2 native PC port for Windows and Linux](docs/social-preview.png)

# inFAMOUS 2: native PC port

**Your own PS3 copy of inFAMOUS 2, rebuilt as a real PC game for Windows and Linux.**<br>
No emulator. Native resolution up to 4K, DLSS, FSR, mods, cheats and any controller.

[![Latest release](https://img.shields.io/github/v/release/SamiEnazi/infamous2-port?label=latest&color=f2b200)](../../releases/latest)
[![Windows 10/11](https://img.shields.io/badge/Windows-10%20%7C%2011-0078D6?logo=windows&logoColor=white)](#what-you-need)
[![Linux and Steam Deck](https://img.shields.io/badge/Linux-Steam%20Deck-FCC624?logo=linux&logoColor=black)](#install-on-linux-and-steam-deck)
[![DLSS + DLAA](https://img.shields.io/badge/NVIDIA-DLSS%20%2B%20DLAA-76B900?logo=nvidia&logoColor=white)](#new-in-v064)
[![AMD FSR](https://img.shields.io/badge/AMD-FSR-ED1C24?logo=amd&logoColor=white)](#new-in-v064)
[![Older CPUs welcome](https://img.shields.io/badge/CPU-no%20AVX2%20needed-6250d6)](#new-in-v064)
[![Any controller](https://img.shields.io/badge/controllers-plug%20%26%20play-1baf7a?logo=steamdeck&logoColor=white)](#what-you-get)
[![License: MIT](https://img.shields.io/badge/license-MIT-1baf7a)](LICENSE)
[![Visitors](https://komarev.com/ghpvc/?username=SamiEnazi-infamous2-port&label=visitors&color=3fa9ff&style=flat)](https://github.com/SamiEnazi/infamous2-port)

<a href="../../releases/latest"><img alt="Download for Windows" src="https://img.shields.io/badge/Download-Windows%20zip-f2b200?style=for-the-badge&logo=windows&logoColor=black" height="48"></a>
<a href="https://recomplauncher.com/game/infamous2-port"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>
<a href="https://paypal.me/samiEnazi"><img alt="Support the port on PayPal" src="https://img.shields.io/badge/Support%20the%20port-PayPal-00457C?style=for-the-badge&logo=paypal&logoColor=white" height="48"></a>

</div>

## New in v0.7.8: steadier on Linux, lighter MSAA

- **Linux: two crashes fixed.** The game could close by itself after you had used first person once, and on AMD cards with an older Mesa driver.
  Full screen fills the screen on Wayland now, too.
- **MSAA costs much less.** With MSAA on, the city was drawn the old, heavy way. Now it takes the same fast way as without it, and the picture
  is the same. The quality level **Ultra** uses Temporal SMAA now: smooth edges for far less work.
- **Nobody gets stuck at a kerb any more.** At high frame rates people could stop at an edge for ever. This should also free the Beast in the
  last evil mission.
- **One press counts once.** Steam's desktop layout or DS4Windows no longer press a second button behind your controller's back.
- **Brazilian Portuguese** for the launcher and the F2 menu, and **Ultra Performance** for DLSS and FSR.

## New in v0.7.7: sprint as smooth as your screen

- **Sprinting is smooth now.** When Cole runs, the camera sways a little with him. That sway used to move in small jumps, however high your
  frame rate was, and far buildings shook. Now it moves in every single frame, so a 144 Hz or 240 Hz screen finally shows it.
- **Graffiti stay whole.** Pictures on train cars and walls no longer lose pieces when you see them from far away.
- **The right logo at the start.** The small inFAMOUS 2 logo on the black loading screen is back. Gun pictures flashed in its place.

## New in v0.7.6: calm faces, and shadows that stay

- **No more flickering faces.** Characters no longer flash with dark stripes in cutscenes. You could see it from the very first
  scene on the ship.
- **Sharp shadows reach twice as far:** 60 metres instead of 30. The thin shadows of wires, poles and railings no longer vanish on the
  other side of the street and pop back in as you walk closer.
- It's on by itself at the quality levels High and Ultra. **F2 → Lighting and effects → Shadow distance** switches it, live.

## New in v0.7.5: three more guns

**Cole built himself an arsenal.** Pause → Powers → Weapons, pick one, hold aim, fire. Like the Short Fuse, every one of them was made
from nothing for this port, and every one works in third and first person, on foot, in the air and while you ride a rail or a power line.

![Cole's new guns: the M16Hz rifle, the ColeRay ray gun and the Bolt Action sniper](docs/feat-guns.jpg)

- **M16Hz: the rifle.** A quick burst for each pull. Hold the trigger instead and it loads one strong shot that **jumps from enemy to enemy**.
- **ColeRay: the ray gun.** Fires a slow ball of lightning that **drags everyone near it together, and then it bursts**.
- **Bolt Action: the sniper.** Aim to look through the scope, four times nearer. One heavy shot goes straight through people and thin walls.
  Then Cole works the bolt.

The long guns hang on his back and take both hands. In a fist fight, on a wall or in a story scene they put themselves away.
The three bullets, **Zap, Pinball and Tripwire**, work in all of them, and each gun changes what a bullet does.

### 🔧 Fixed
- The mark that tells you a shot hit was missing in many moments. Now it is always there.
- A shot right in front of Cole no longer fills the screen with white.

## New in v0.7.4: saves the way you always wanted them

**Save as often as you like, see everything about a save at a glance, and jump back to any mission.**

![The new Load Game screen: pictures, names, a favourite, a locked save, and what is still left to find](docs/feat-saves.jpg)

### 💾 A save screen made for PC
- **No limit.** The PS3 stopped at nine saves. Now you make as many as you want, and the screen shows how much room each one
  and all of them take.
- **A picture of the moment** on every new save, instead of the same logo nine times. Older saves keep working.
- **Everything about it, beside it:** play time, karma, difficulty, XP, side missions, powers, and how many blast shards
  and dead drops **are still left to find**.
- **Yours to sort out:** give a save its own name and a note, make it a favourite, copy it, or **lock** it, so nobody
  overwrites it by mistake. Sort by newest, oldest, progress, play time or name.
- **Safe:** a full disk, a crash or a power cut in the middle of saving no longer costs you the save you had.

### 🏁 For speedrunners, and everyone who wants another try
- **Every mission is kept.** The first save of each mission you reach goes onto a page of its own. Want that boss fight again,
  or the other karma choice? Load the mission.
- **F5 saves, F8 loads**, in about a second and without a menu, and you stand on the exact spot again (in a mission: at the last
  checkpoint). The last three quick saves are kept.
- **Play time on the screen:** a clock down to the tenth of a second that stands still while the game loads or is paused
  (**F2 → Interface**).

### 🎮 Feel it, read it, see it right
- **Surround sound:** the game's own 5.1 mix, in play and in the story films. If your PC is set up for 5.1 or 7.1 speakers, it is
  on by itself; stereo sounds as before (**F2 → Audio and language → Speakers**).
- **DualSense triggers:** L2 pulses while Cole drains, faster as he fills up, and R2 pushes back when he grabs a car. Turn it on
  in **F2 → Controls** (PS5 controller, by cable or Bluetooth), and tell us how it feels.
- **简体中文:** the launcher, the F2 menu and the save screen in Simplified Chinese. On a Chinese PC they start in it by themselves.
- **Português (Brasil):** the launcher, the F2 menu and the save screen in Brazilian Portuguese. On a PC in Portuguese they start in it by themselves.
- **MSAA:** faces are lit the way they should be, without the little bright triangles.
- **Calm in the distance:** the doors of far freight cars no longer flicker.

## New in v0.7.3: see New Marais through Cole's eyes

**First person, a gun of his own, the whole game in Arabic,** and an install that looks after itself.

### 👁️ First person: be Cole
**Tap R3** (or **T** on the keyboard) and you're behind his eyes. Tap again and you're back outside, any time, even in mid-air.
The hands and their animations were made for this view: he climbs hand over hand, catches ledges, swings the Amp, fires the
Short Fuse, and plays with the lightning between his fingers when you leave him alone. Fly, glide or drop out of the sky and you feel how
fast he really is. Field of view, camera movement and the sense of speed each have their own slider in **F2 → Display**.
[Watch it on YouTube](https://youtu.be/evP4jiMeS9E).

### 🗣️ inFAMOUS 2 بالعربية
**The whole game in Arabic:** every subtitle, mission, menu and hint, written from right to left the way it should be, in a font
made to match the game's own. Every character talks like themselves. The voices stay English. Pick it in **F2** or in the
launcher, and they speak Arabic too.

### ⚡ Short Fuse: Cole gets a gun
**A lightning revolver of his own.** Pick it under **Pause → Powers → Weapons**, hold aim, and fire: Cole draws it from his belt,
kicks with every shot and holsters it to fight hand to hand. Three kinds of bullets: **Zap** hits at once, **Pinball** bounces off walls and
turns to the nearest enemy, and two **Tripwires** make an electric fence. The gun was made from nothing for this port. Not your thing? Leave it on the page, and
the game plays as it always did.

### 🧰 Drop your game. Press Install. Done.
- **Your game is checked the moment you drop it on the window.** You see at once which edition it is, or exactly what is missing.
- **It doesn't get stuck.** A step that stands still starts again by itself, and a lost internet connection is waited for.
- **Updates can't break your game.** Power gone in the middle? Press Play: the version from before is still there.
- **HD textures:** drop their zip on the same window. It goes in and is turned on.
- **Something wrong?** One button makes the report for you, without your name or folders in it.
- **2.4 GB less on your drive**, and no more copying at the first start.

An update now brings the newest **inFAMOUS 2.exe** as well, even to a folder that began with the old Setup.exe.

### 🔧 Fixed
- The walls of freight containers flicker less in the distance (gone in v0.7.4).
- MSAA on integrated graphics: the menu says that it is slow there.

Already playing? Press **F2 → Updates and About → Update**. Your saves and settings come along.

## New in v0.7.1 and v0.7.2: quick fixes

- **Game folder unpacked for mods?** (The Ability Manager's Unlocker does that.) It installs and updates like any other
  now, and its shaders are prepared too. The update to v0.7.1 stopped at the very end for such a copy.
- **GeForce RTX 40 cards:** the lightning is made in a new way that avoids a bug in NVIDIA's driver. It could close the
  game seconds after the city appeared.
- **Mission signs shine steadily**, near and far. In v0.7.0 they flickered or were missing.
- **Digital (PSN) copy, first installed before v0.6.0?** Updating can free up to 16 GB: an old Setup may have stored your
  game twice, and now it is kept once.
- **Older AMD cards:** a fix for the white layer over the picture.
- **Linux:** setup uses the speed profile again. v0.7.0 left it out by mistake.

Already playing? Press **F2 → Updates and About → Update**. Your saves and settings come along.

## New in v0.7.0: New Marais, unleashed

**The biggest update this port has ever had.** Up to **56% more frames**. No more waiting for shaders. Mods that put a new
hero in Cole's boots. And a frame rate with no ceiling.

Already playing? Press **F2 → Updates and About → Update**. Your saves and settings come along.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/perf070-dark.svg">
  <img alt="Frames per second: v0.6.4 against v0.7.0" src="docs/perf070-light.svg" width="760">
</picture>

### ⚡ Up to 56% more frames
We tore out the parts that still worked like a PlayStation 3 and built them again for your PC. The whole city now lives on
your graphics card, and every frame asks up to **67% less** of your PC for the same picture. That is work gone on *every*
machine, from a small laptop to a big rig.

### 🚀 Fly without the brakes
The game used to stop and wait, every single frame, while the next streets loaded. Not any more: fly over New Marais at full
speed at close to **300 fps** on our test PC, with the streets lit and full of people by the time you get there.

### 🎯 Shaders? Already done.
The first minutes of a PC game shouldn't stutter while shaders are made. The install now makes them for **your** graphics
card before you press PLAY.

### 🏙️ 30, 60, 120, 300 fps. Same game.
Cole falls, jumps and blasts the same at every frame rate, enemies and traffic too, and the picture is smoothed in between.
Set your monitor free. **Quality → Auto** picks the right look for your PC, and the resolution can follow the action, so a
big fight stays smooth.

### 🎭 Be someone else
**Mods can now replace Cole himself**, reshape models, and run small scripts that change what happens in the game. Mods
marked *Instant* switch while you play. Want to make one? The [mod kit](modkit/README.md) has examples to start from.

### 🛠️ An install that respects your time
A comic-book window, your game's own art, one big button. It is faster, tells you how long it takes and how much space it
needs, speaks plain words when something is wrong, and goes on where it stopped if you close it.

<p align="center">
  <img alt="The new Setup: pick your game, tick your options, press INSTALL" src="docs/setup-r7.jpg" width="49%">
  <img alt="The new launcher: comic art from your own game, every setting, and a big PLAY button" src="docs/launcher-r7.jpg" width="49%">
</p>

### And there's more
- **DLSS and FSR look cleaner:** characters now tell them how they move, so they leave less of a trail.
- **Lights stay where they belong:** none is drawn over things it should not touch.
- **Steadier with a full graphics card:** no lost window, no old textures left on the screen.
- **Lightning in your colour, all the way through:** the hot core of every bolt takes it too, not just the glow.
- **Linux:** the drawing work is spread over all your cores (6 or more).
- **Your buttons everywhere:** the skip prompt shows your controller's icons. And no more console window behind the game.

[Every change in v0.7.0](../../releases/tag/v0.7.0)

## New in v0.6.4

### NVIDIA DLSS and DLAA
NVIDIA's AI upscaling for a sharp, clean picture, or **DLAA** for the smoothest edges at full resolution. On every
NVIDIA RTX card.

### AMD FSR
Sharp upscaling and anti-aliasing on **any** graphics card: FSR 3.1, and FSR 4 on AMD cards that support it.
Pick **Auto** and the game chooses the best one for your card.

### HD Texture Pack support
<!-- "inFAMOUS 2.exe" links to this heading (tools/installer/main.cpp): keep its words -->
Sharper, more detailed surfaces everywhere. The pack is a separate download, so you add it yourself:

1. Download the [HD texture pack](https://drive.google.com/file/d/19hss_ldQopYeGIXAQNuyZIBQpf29qCXW/view?usp=sharing) (a zip, 894 MB).
2. Drop the zip on the window of **inFAMOUS 2.exe**. It unpacks the pack and turns it on. No need to wait for the
   install: drop it while the game is being built, and it goes in when that is done.

By hand (and on Linux): unzip it into the port's folder, the one with `Play inFAMOUS 2.cmd`, so that a folder named `hdtex`
is in it, and turn on Quality → *HD texture pack* in the game with F2.

It works on every graphics card. One with 8 GB of memory shows the pack in full; with less, each texture is loaded at a
lower size (6 GB: up to 2048 pixels, 4 GB: 1024, less or built-in graphics: 512). *Texture mod pack* under Mods is for
texture mods, not for this pack.

### Older CPUs are welcome
**No AVX2 needed any more.** Sandy Bridge, Ivy Bridge, AMD FX and other older processors now run the game: Setup
sees your CPU and builds the right version for it.

### Up to 14% faster
**Up to 14% more frames per second and up to 16% smoother** than v0.6.3 on the same PC, plus less input lag and steadier frame pacing.

### And much more
- **Detail distance:** buildings and streets stay detailed much farther away.
- **Change resolution and upscaler while you play,** no restart.
- **Trophy popups** in the game, and a trophy page in the menu.
- **Lightning colours:** paint Cole's lightning in any colour, even black.
- **New cheats:** all karmic boosts at once, and unlocked powers that stay unlocked.
- **Skip cutscene movies:** hold START or ✕.
- **Less input lag,** smoother frame pacing and no more shader stutter when the cache saves.
- **Discord status:** your friends see your karma rank and time played.
- **Big fixes:** the freeze after the karma movies, wrong colours in Japanese, Korean and Chinese, "Save failed"
  on autosaves, the ultrawide HUD blink, black floors after long sessions, and more.

[Every change in v0.6.4](#every-change-in-v064)

## See the difference

**Upscalers:** native 1080p, FSR, DLSS and DLAA, close up on the same frame.

![Native 1080p, FSR, DLSS and DLAA on the same frame](docs/v064-upscalers.jpg)

**HD textures:** the original textures (left) and the HD pack (right).

![Original textures (left) and the HD texture pack (right)](docs/v064-hd.jpg)

**Detail distance:** Low (left) and Ultra (right): the far buildings keep their full detail.

![Detail distance Low (left) and Ultra (right)](docs/v064-detail.jpg)

**Resolution:** the PS3's 720p (left) and native 4K (right).

![720p (left) and native 4K (right)](docs/v064-resolution.jpg)

## Less work, more game

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/perf070-draws-dark.svg">
  <img alt="Draw calls in a frame: v0.6.4 against v0.7.0" src="docs/perf070-draws-light.svg" width="760">
</picture>

A draw call is one order from the processor to the graphics card. Fewer orders for the same picture: that is where the new
speed comes from, and why it helps every PC. Both charts: our test PC (i5-13600K, RTX 2070 Super), the same places and settings
in both versions. Your numbers depend on your PC.

> **No game content is included, and none is downloaded.** You need your own copy of the game: Setup builds the PC
> version from it, on your PC. Builds of the game are never shared.

## Install in 3 steps

1. Download **`inFAMOUS2-port-v…-Windows-full.zip`** from the [latest release](../../releases/latest) and unpack the
   whole zip into a folder of its own, for example `C:\Games\inFAMOUS2`. Don't start it from inside the zip, and don't
   use Program Files.
2. Double-click **inFAMOUS 2.exe**. Windows may ask first, because the program is new and
   [not code-signed yet](#code-signing-policy): click *More info*, then *Run anyway*. Get the zip only from this
   project's [Releases page](../../releases/latest).
3. Drop **your game** on the window (its folder, a disc image `.iso` or a PSN package `.pkg`). It is checked at once: you
   see which version it is, or exactly what is missing. Press **Install**, wait, press **Play**. Later, start the same program (also the shortcut on your desktop): it has Play, the settings and updates.

That's all. No RPCS3, no Git, no Python, no Visual Studio, no admin rights, and nothing is installed into Windows.
The program only shows the window: the install is done by plain scripts in the zip's `tools` folder that you can read,
and the port's own tools are inside. Prefer scripts only? **Install inFAMOUS 2.cmd** and **Play inFAMOUS 2.cmd** do the
same without the program. It still downloads one small script from GitHub, and 433 MB from Sony's servers (the
game's 1.04 update and the PS3 system software, the same files a PS3 downloads; you can also
[get those yourself](#sony-files)). Then it copies your game into the port's folder and builds it once. The install
takes about 5 to 30 minutes, depending on your processor and drive; the window says how long on your PC before you start. If you close
it, or the PC goes off, it goes on from there the next time. A lost connection or a step that hangs is started again by
itself. If it still stops, **Report the problem** opens a filled-in report on GitHub, with your name and folders taken
out; nothing is sent until you press Submit. At the end it prepares the game's shaders for your graphics
card, so you don't wait for them in the game (you can skip that).

<a name="sony-files"></a>
**Sony's files by hand:** the zip has *Sony files - download links.txt*. Put what you downloaded into its `Sony files`
folder before you press Install.

**Installed with the old `Setup.exe`?** Just update: **F2 → Updates and About → Update** in the game, or start `Setup.exe`
again. The update puts the new **inFAMOUS 2.exe** into your folder, and from then on every update renews the installer
too. Your saves, settings and mods stay, and old shortcuts go on working.

![Setup: pick your game, tick your options, press INSTALL](docs/setup-r7.jpg)

Linux and the Steam Deck: [the next section](#install-on-linux-and-steam-deck). More detail on copies and keys:
[FAQ](#faq).

## Install on Linux and Steam Deck

It is meant to work the same on any 64-bit Linux (SteamOS, Bazzite, Ubuntu, Fedora, Arch, ...; tested on a Steam Deck
and Ubuntu 22.04), with nothing to install first and no password: everything the build needs is downloaded into the port's own folder. Your PC needs a 64-bit CPU
(with AVX2 for the faster build; without it the version for older processors is built, new and not yet tried on
Linux), a graphics driver with Vulkan (Mesa or NVIDIA's; desktops have it already) and a Linux from 2022 or later
(glibc 2.35: Ubuntu 22.04, Debian 12, Fedora 36, SteamOS 3.5 and newer). On a Steam Deck, switch to Desktop Mode first.
`bash tools/linux_deps.sh` says what your system still needs, and [docs/LINUX.md](docs/LINUX.md) has the packages of each
distribution.

1. Download **`inFAMOUS2-port-v…-Linux-x64.zip`** from the [latest release](../../releases/latest) and unpack it
   where the game should live, for example `~/Games/inFAMOUS2` (on a Deck: the internal storage, with about 10 GB
   free).
2. Double-click the program **Install inFAMOUS 2** in that folder. If the desktop asks whether to run it, choose
   Execute / Run.
   **GNOME** (Ubuntu, Fedora Workstation): if the file manager does not start it, right-click it and choose
   **Run as a Program**, or open a terminal in the folder and type `bash tools/install_gui.sh`. Without zenity or
   kdialog the installer asks its questions in a terminal window.
3. The first window says what the install does, with two boxes, both ticked: **Optimise for this PC** (see below)
   and **Add to Steam** (shown when Steam is installed). With Add to Steam you can change the name the game gets in
   your Steam library. Press **Install**.
4. **Your game folder.** The one in RPCS3's game list is offered (EmuDeck: `Emulation/roms/ps3/…`, also on the SD
   card); press **Use it**, or **Choose another** and pick the folder that holds `PS3_GAME`.
5. **How to use it:**
   - **Use the game from its folder** (the default): nothing is copied, which saves about 14 GB. The game only reads
     that folder and never changes it, so it has to be there whenever you play: keep the SD card in. If it is
     missing, Play says so; put the card back in and start again.
   - **Copy the game into this folder**: about 14 GB more and a few minutes longer. Afterwards the port needs nothing
     outside its folder, the SD card can go, and the folder can be moved anywhere.
6. Wait while it builds. A window shows each step and the minutes so far. On a Steam Deck the whole install takes
   about 25 minutes, or about 40 with Optimise (copying the game adds about 4). With Optimise, a game window opens
   in the middle and plays by itself for about 7 minutes, with the sound off: don't touch it or close it.
7. With Add to Steam: Steam has to be closed for a moment, because it rewrites its list of games when it exits.
   The installer asks to close it (or waits until you have), adds the shortcut, and tells you to start Steam again.
8. Press **Play now**. Later, double-click the program **Play inFAMOUS 2** in the same folder (no Steam needed),
   start **inFAMOUS 2 (PC port)** from the application menu, or, with Add to Steam, start it from your Steam library,
   also in Game Mode. Before the game is built, Play inFAMOUS 2 starts the installer.

**Add to Steam** adds one non-Steam game that starts this folder's `tools/play.sh`, with artwork made from your
game's own icon and background (`PS3_GAME/ICON0.PNG`, `PIC1.PNG`). It only ever adds an entry: your other shortcuts
are not changed, a name that is already taken gets another one (you are asked), and Steam's list is copied to
`shortcuts.vdf.bak-<time>` first. If you move the port's folder, add it again (installer menu: Add to Steam).

**Optimise for this PC** (PGO): the game is compiled once with counters, plays a new game by itself, and is compiled
again with what it learned on your PC. The new game is the same for every copy and every region: the title, the
opening, and the tutorial on the pier played the way it asks (look around, run to the gate, blast it open, on toward
the disturbance). On Linux both the game code and the engine are optimised (on Windows only the game code: the engine
comes prebuilt). On a Steam Deck that made a busy street about 9 % and a plaza about 7 % faster. If any part of
it fails, you get the normal build. The profile stays on your PC.

**DLC** is found by itself when it is installed in RPCS3. Without RPCS3, put the DLC's unlock files (`*.edat`)
into the `dlc` folder in the port's folder: they are picked up at the next start.

Once the game is built, **Install inFAMOUS 2** opens the same window as on Windows: one big button, the settings, and
**Tools** with your AppImage and your folders. When a new version is out, the button says Update, and it updates your
AppImage too. It is in English until you pick another language in it. **[The guide to the window](docs/LINUX_WINDOW.md)** shows every page. Without that window (it could not be built, or `PORT_NO_WINDOW=1` is set) it asks with lists, as in the first install.

Double-click **Install inFAMOUS 2** again at any time. Your saves and settings stay. It can:
- play the game, rebuild it (to repair it) or add it to Steam;
- **look for a new version**, and install it;
- **make your own AppImage**, the finished game in one file, or update the one you have. It holds your game: never share it;
- **check what this PC needs for the game**. Before the first install it looks by itself. When something is missing, a
  button installs it with your system's own package manager, which asks for your password.

**For the best performance on a Steam Deck, set the GPU clock to 1100 MHz:** in Game Mode, open Quick Access (…)
→ Performance → Advanced view → Manual GPU clock control → 1100 MHz, ideally with "Use per-game profile" on for this
game. The Deck's CPU and GPU share one 15 W budget. Above about 1100 MHz the GPU takes power the CPU needs, and the
game gets slower and less steady: on a busy street, 1400 MHz was 5-7 % slower than 1100 and 1600 MHz about 10 %
slower. 1000-1200 MHz were about the same.

## Every change in v0.6.4

<details>
<summary>The full list (new, faster, fixed)</summary>

**New**
- **Upscalers** (F2 → Resolution): *Upscaler* **Auto** (the default: DLSS on NVIDIA RTX cards, else FSR), **FSR 1**,
  **FSR** (AMD FSR 3.1, or FSR 4 on AMD cards that have it) and **DLSS**; *Upscaler quality*: Off, **DLAA / native
  (100%)**, Ultra Quality, Quality, Balanced, Performance. DLAA draws the game at your window's size and uses DLSS or
  FSR only to smooth the edges ([#147](../../issues/147), [#26](../../issues/26)). The game has no motion data for
  people and effects, so those can look a little rougher while they move.
- **Resolution and upscaler change in the running game,** no restart.
- **HD texture pack support** (F2 → Quality → *HD texture pack*): sharper textures from the HD pack, a separate download:
  [how to add it](#hd-texture-pack-support). Smaller graphics cards load each texture at a lower size.
- **Trophies:** a popup with the trophy's icon, grade, name and description when one unlocks, and an F2 → Trophies
  page.
- **Detail distance** (F2 → World detail): a slider from 25% to 250% of the game's level-of-detail distances
  (100% = the game's, 70% ~ Low, 150% ~ High, 250% ~ Ultra), so buildings keep their detailed models farther away
  ([#42](../../issues/42), [#149](../../issues/149)); the slider was OutlawsProductions' ([EddyGameDev](https://github.com/EddyGameDev)) idea.
- **Skip cutscene movies:** hold START or ✕ (or Enter, Esc, Space) for a little over a second; a ring fills while you hold.
  It works in the comic movies; scenes the game plays live, with its own characters, cannot be skipped ([#197](../../issues/197)).
- **Depth of field at the render resolution** (F2 → Effects, off by default): the background blur in cutscenes is
  smooth instead of blocky ([#136](../../issues/136), by legentus, [#138](../../pull/138)).
- **Lightning colours** (F2 → Cheats): the inside and the outline of Cole's arcs, for good and evil karma, plus his
  power particles, fingertip and hand glows, the HUD meter and the karma ring. Black and your own hues too.
- **New cheats:** *All karmic boosts* (all six at once, whatever your karma; [#85](../../issues/85), from bungholio's
  patch), and *Unlock all powers* now survives saves and reloads ([#102](../../issues/102)).
- **inFAMOUS 1's trophies count for "Continue your story"** when its unlocks are on your PC: a
  `trophies/NPWR00660.json`, or an RPCS3 trophy folder ([#49](../../issues/49), from 3941701's patch). The game finds
  RPCS3's by itself: Setup writes `PS3_TROPHY_RPCS3_READ=<folder>` into `settings.ini` when the RPCS3 it finds has
  them, and the game also looks in RPCS3's usual folders. It only reads them there ([#58](../../issues/58)).
- **Older processors:** the port now runs on CPUs without AVX2 (Sandy Bridge, Ivy Bridge, AMD FX and similar). Setup
  sees it and builds a version for them: slower than on an AVX2 CPU, but it plays ([#15](../../issues/15)). Tested
  by making the test PC act as such a CPU; no real one yet, so reports are welcome.
- **The F2 menu:** named groups, fully usable with a controller, bigger text.
- **Discord:** F2 → About → *Show on Discord* shows "Playing inFAMOUS 2" with the box art, your karma rank and the
  time played.
- **World map panning** with a controller, WASD or the mouse ([#112](../../pull/112), by legentus); a **second
  controller button** for each control ([#129](../../issues/129)); **live mods** switch on and off without a
  restart ([#109](../../pull/109), by legentus); the sound **follows Windows' default output** device
  ([#113](../../pull/113), by legentus).

**Faster and smoother**
- **Up to 14 % faster than v0.6.3,** and the slowest 1 % of frames up to 16 % faster: 241 fps against 211 at 720p
  (slowest 1 %: 225 against 194), 194 against 183 at 1080p, on the test PC (i5-13600K, RTX 2070 Super), same save,
  same route through the opening, the build Setup makes, alternating runs. Less work per frame for the main thread,
  the PS3 job system and the drawing, a native draw path for most of the game's scenery, and a better-trained
  optimised engine.
- **Less input lag:** about 2.5 ms less from button to screen uncapped, about 4 ms less at a 60 fps cap.
- **Shaders:** "Preparing shaders: N of M" while they build, the important ones first, and a freeze of about a
  second when the shader cache was saved is gone.
- One game frame in about 700 was never shown (a micro-stutter), and single white, brown or black frames flashed:
  both fixed.

**Fixed**
- **Freeze after the karma rank-up movies** ([#94](../../issues/94)): the port sometimes ran the wrong piece of the
  game's audio code on the sound processor, which stopped the game. Audio jobs now always get the code they ask for.
- **Rainbow colours and about 30 fps with Japanese, Korean or Chinese text** ([#117](../../issues/117)).
- **"Save failed" on autosaves,** which came and went between starts ([#99](../../issues/99)).
- **Floors going black after a long session,** and the black fog ([#115](../../issues/115),
  [#38](../../issues/38); [#111](../../pull/111) by legentus).
- **Ultrawide (21:9, 32:9): the blinking HUD** ([#105](../../issues/105), [#47](../../issues/47)).
- **A green line around movies** ([#134](../../issues/134), by legentus, [#137](../../pull/137)).
- **Setup:**
  - It no longer stops at the firmware step on PCs where PowerShell isn't in the PATH
    ([#144](../../issues/144)).
  - An encrypted disc image with its key no longer gives scrambled files ([#86](../../issues/86)).
  - A PSN copy in a hand-made `PS3_GAME` folder installs ([#77](../../issues/77)).
- **Settings load and save** when the game is started through its .exe ([#121](../../issues/121)); a desktop
  shortcut you deleted is not made again ([#75](../../issues/75), [#110](../../issues/110)).
- **HUD:** the minimap and meters no longer wash out to white, and the pause menu's Powers list is no longer black.
- **Striped ice** (our lightning-colour cheat recoloured textures the ice shares).
- **Linux and Steam Deck:**
  - Deck performance work, the wide-picture flicker fix, the optimising installer and Steam shortcut
    ([#119](../../pull/119), by karellopez).
  - No more crash at start with a controller on Bazzite / SteamOS ([#120](../../issues/120),
    [#122](../../issues/122), [#132](../../issues/132); [#130](../../pull/130) by gwennocas).
  - An update now really rebuilds the engine ([#95](../../issues/95)).
  - RecompLauncher runs `setup.sh` ([#148](../../pull/148), by Xarishark).

</details>

## Earlier versions

<details>
<summary>v0.6.3, v0.6.2, v0.6.1, v0.6.0</summary>

### v0.6.3

A hotfix.

- **The freeze in "Powering Up Flood Town" is fixed** ([#87](../../issues/87), [#88](../../issues/88)): the picture
  stopped while the sound went on. Other freezes of the same kind are fixed with it, and if the game ever waits on
  work that nobody is doing, it now notices after a second and carries on.
- **"Optimise for this PC" works again** ([#90](../../issues/90)). In v0.6.2 its training run ended after 40
  seconds and Setup built the game without it.
- **Setup no longer stops with *"Cannot bind argument to parameter 'Path'"*** ([#89](../../issues/89)) when the
  RPCS3 folder an older install took the game from has been removed. Pick your game again and it is copied in.
- **No more freezes of up to a second when the game checks the controllers.** They came with Bluetooth
  controllers, most of all when one reconnected.
- **Esc pauses the game** (the game's own menu, START), and **F2** alone opens the port's menu. Enter no longer
  pauses and is free to bind in F2 → Controls. Your `input.toml` follows by itself, unless you had changed the
  pause key. F2 or Alt+Tab frees the mouse.

### v0.6.2

A stability update.

- **Windows: no Visual C++ runtime needed.** On a PC without it the game did not start ("MSVCP140.dll was not
  found"). The game now carries what it needs.
- **Linux: the game's window opens on Wayland** ([#54](../../issues/54), [#44](../../issues/44)); Setup's folder
  question no longer becomes the folder; and Setup stops, and says what to do, when the game would be built
  without its shader translator and draw nothing ([#61](../../issues/61), [#69](../../issues/69)).
- **Direct mouse: a fast flick turns the camera 1:1** ([#59](../../issues/59)): the whole turn at once, nothing
  after the mouse stops. And the **Alt keys can be bound** ([#68](../../issues/68)).
- **Low-end PCs:** the start notice names the 720p picture it chose ([#73](../../issues/73)).

### v0.6.1

- **Windows 10: Setup installs again.** v0.6.0 stopped on Windows 10 with *"unpacking llvm-22.1.8-slim-win-x64.7z
  failed: tar.exe: LZMA codec is unsupported"* ([#62](../../issues/62), [#70](../../issues/70)): it used Windows'
  own tar.exe, and only Windows 11's can read that file. Setup now unpacks its compiler with its own Python and
  needs nothing from Windows for it. If v0.6.0 stopped there for you: get this `Setup.exe` and run it in the
  same folder, or just press **Try again**.
- **DLC is picked up** ([#56](../../issues/56), [#48](../../issues/48)): Setup copies your DLC's unlock files
  from RPCS3 when it has them, and files you put in the port's `dlc` folder are used at the next start
  ([FAQ](#faq)).

### v0.6.0

**Install**
- **One small Setup, one pick.** About 85 MB from GitHub instead of 1.3 GB of build tools, and no Microsoft
  license to accept.
- **No RPCS3 needed.** The update and firmware come from Sony's servers.
- **PSN copies and encrypted disc images are supported,** new in this version: a PSN copy with your `.rap`
  license, an encrypted disc image with its disc key file.
- **A progress display that always moves:** each long step says in plain words what it is, how far it is and
  about how many minutes are left.
- **Fully portable.** Your game is copied into the port's folder (about 9 GB), and settings, saves, mods and the
  shader cache live there too. Copy the folder to another drive or PC and it plays.
- **Any folder name works:** `&`, `%`, `!`, `'`, `( )`, `[ ]`, other alphabets, very long paths
  ([#34](../../issues/34), [#19](../../issues/19), [#41](../../issues/41)).

**In the game**
- **A new F2 menu** over the live game: [see below](#the-f2-menu).
- **Sharper shadows:** the sun's shadows are drawn at twice the PS3's resolution by default, with a 4x option.
- **MSAA 2x / 4x** as an option. Off by default: it costs a lot of GPU time (4x: about 40% of the frame rate at
  1080p on the test PC).
- **Mesh trimming is off by default:** whole meshes are drawn, so nothing small goes missing.
- **Faster, most of all on small CPUs:** [Performance](#performance).

**Linux**
- `./setup.sh` now works on distributions that keep their libraries in `lib64` (Fedora, openSUSE), stops with a
  clear message when glslang could not be built, and NixOS has its own environment file
  ([#64](../../pull/64), the first community pull request, thanks to [ANewJanuary](https://github.com/ANewJanuary)).

**Fixed**
- The digital (PSN) version's own folder is taken directly ([#40](../../issues/40)).
- 16:9 on an ultrawide screen keeps its shape with black bars ([#35](../../issues/35)); the wide picture no longer
  flickers to 16:9 ([#47](../../issues/47)).
- The window can be resized, and F2 → Display → *Capture-friendly window* helps Lossless Scaling and OBS
  ([#51](../../issues/51)).
- The game's first-start HDD install finishes properly (it was made again at every start).
- AMD Radeon RX 7000 / 9000 with an Adrenalin driver older than 26.6.1: the game says so once.

**Known limits of this version**
- **AMD graphics cards** keep the earlier, conservative graphics path: the new GPU-side optimisations are off
  there until they are tested on AMD hardware. The CPU-side gains apply.
- **Linux:** this version was built and run by us on one Linux PC only (Ubuntu 22.04, Radeon RX 550, RADV). Other
  distributions and graphics cards: please [report](../../issues).
- **`inFAMOUS 2.exe` is not code-signed yet,** so Windows or an antivirus may warn about it ([FAQ](#faq)). The two
  `.cmd` files in the zip and RecompLauncher install and play without it.

Every version and its changes: [Releases](../../releases).

</details>

## The F2 menu

![The F2 menu over the live game: the Quality page](docs/menu-r7.jpg)

Press **F2** (or hold L3+R3) while you play:

- The game stays visible behind the menu.
- **11 pages:** Display, Quality, World, Lighting and effects, Controls, Audio and language, Interface, Mods, Cheats,
  Trophies, Updates and About. Change page with L1 / R1, Q / E, or a click. Each page has the everyday settings
  first and an **Advanced** part below them.
- **Quality preset** on the Quality page: Low, Medium, High (the default) or Ultra sets resolution, anti-aliasing,
  shadows, ambient occlusion, detail distance and crowd density at once. Change one of them and it becomes *Custom*.
- **The same settings in the launcher:** everything here is also in the launcher, before you start the game.
- **And in the game's own Options:** Pause > Options > *PC settings*, drawn by the game itself. Trophies and Updates stay
  in F2. `PS3_GAME_MENU=0` leaves the game's screen as it was.
- **One line of help per setting:** what it does, what it costs, and whether it applies at once or after a restart.
- **A PS3 | YOURS compare line** for the picture settings: drag it across the screen to see the PS3's picture
  beside yours. Hold **F3** for the whole PS3 look.
- **About:** the version, the project page, and the people who support the port.
- Two themes: Hero (blue) and Infamous (red).

## Performance against RPCS3

Everything here was measured on one test PC on 17 Nov 2026: i5-13600K, RTX 2070 Super, 32 GB, Windows 11. The game
drew at 720p internal (the PS3's own resolution) on both sides, uncapped, with the build Setup makes.

**Against RPCS3**

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/perf-dark.svg">
  <img alt="Frames per second at the same spot in the city: RPCS3 0.0.42 43 fps, this port 147 fps" src="docs/perf-light.svg" width="760">
</picture>

Same PC, same save, same spot (the city dock right after loading): RPCS3 0.0.42 ran at **43 fps**, this port at
**147 fps: 3.4x**. In the three lighter views from the same spot it is 3.6x to 4.9x (up to 251 fps against 51).
RPCS3 ran with its default settings (LLVM recompilers, Vulkan, 100% resolution scale), with its frame limit and
VSync off so it is uncapped too; the settings RPCS3's own database recommends for this game were slower (31 fps),
so they were not used. Medians of 3 runs.

![The same spot from the same save: this port (left), RPCS3 (right)](docs/same-spot.jpg)

**On a smaller CPU**

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/perf-cpu-dark.svg">
  <img alt="The same spot with the test PC held to fewer cores: RPCS3, the previous version and v0.6.0" src="docs/perf-cpu-light.svg" width="760">
</picture>

The same spot with the test PC held to fewer cores, average fps:

| CPU limit | RPCS3 0.0.42 | Previous version | v0.6.0 | v0.6.0 against the previous version |
|---|:-:|:-:|:-:|:-:|
| Whole CPU (20 threads) | 43 | 120 | **147** | +23% |
| 4 cores / 8 threads | 28 | 84 | **109** | +30% |
| 4 cores / 4 threads | 6 | 63 | **110** | **+75%** |
| 2 cores / 4 threads | 7 | not measured | **74** | |

- On 4 cores / 4 threads the port went from 63 to 110 fps. RPCS3 is not playable there on this PC (6 fps).
- These rows are the i5-13600K held to its fast cores by process affinity, **not a real old 4-core PC**. No real
  low-end PC was measured: if you play on one, your numbers in an [issue](../../issues) are welcome.
- "Previous version" is v0.6.0's Setup with the engine of v0.5.7.
- A browser and other programs were open during the runs (0.2 to 0.5 cores); the runs repeat within 1-3%.
- The average is higher everywhere, but the slowest 1% of frames at the whole CPU is not better than before (84
  fps against 95), so this version does not claim to be smoother.

At native 1080p with the default picture settings, where the graphics card does more of the work, v0.6.0 is 9%
and 12% faster than the previous version in the two heaviest city views, and 2.5% to 19% in the opening fight.

Story videos and cutscenes run at 30 fps in both, as on the PS3.

## What you get

- **Native 1080p and up:** F2 → Quality → *Internal resolution*: 720p / 1080p / 1440p / 4K, with SMAA, temporal SMAA,
  FXAA or MSAA, NVIDIA DLSS and DLAA, AMD FSR, and sharpening; resolution and upscaler change in the running game.
- **HD texture pack support:** sharper textures with the HD pack ([a separate download](https://drive.google.com/file/d/19hss_ldQopYeGIXAQNuyZIBQpf29qCXW/view?usp=sharing)).
- **Any controller, plug and play:** Xbox, DualShock 4, DualSense, Switch Pro, 8BitDo and every pad in the
  community [SDL_GameControllerDB](https://github.com/mdqinc/SDL_GameControllerDB). The button pictures follow what
  you play with. Every button and key can be remapped in F2 → Controls.
- **Direct mouse aiming:** the mouse turns the camera directly, as in a PC game, with separate sensitivity for
  aiming.
- **Enhanced lighting:** soft, sharper sun shadows, full-resolution ambient occlusion, smooth light gradients.
  F3 flips to the original PS3 look.
- **HD fire, smoke and effects:** drawn at full resolution instead of the PS3's 512×288, plus texture packs.
- **Widescreen:** 21:9, 32:9 and 16:10. You see more at the sides, nothing is stretched.
- **Cheats (F2 → Cheats):** invincibility, infinite energy, super jump, karma rank, all karmic boosts, unlock all
  powers, one-hit kills, longer glide, black lightning, saved spots (F7) and more.
- **Mods:** [see below](#mods).
- **Save manager:** as many saves as you like, each with a picture of the moment, play time, karma and what is still left
  to find; own names, notes, favourites, locks and copies; every mission kept to go back to; quick save (F5) and quick load (F8).
- **Trophies:** the game's 52 trophies unlock as on a PS3, with a popup and an F2 → Trophies page, and Playnite and
  RecompLauncher can read them.
- **Music volume (Vulkan):** F2 → Audio and language → *Music volume* adjusts the in-game score live. The setting is saved in `settings.ini`. Music mixed into a prerecorded video follows the video's audio.
- **Languages:** F2 → Audio and language → *Game language* picks voice and text separately, from what your disc has.
- **Field of view slider, detail distance, depth of field switch, a frame rate cap, an fps counter (F1).**
- **Discord:** shows the game, your karma rank and the time played (F2 → Interface → *Show on Discord*).

![720p upscaled (left) vs native 1080p (right)](docs/feat-1080p.jpg)

![The original PS3 look (left) vs the new lighting (right)](docs/feat-lighting.jpg)

![Sun shadows: PS3 (1024), High (2048, the default), Ultra (4096)](docs/shadows.jpg)

![Fire and smoke: as the PS3 drew them (top), at full resolution (middle), plus an HD texture pack (bottom)](docs/feat-effects.jpg)

<details>
<summary>Trophies in Playnite and RecompLauncher</summary>

The port keeps its trophies in `game\gamedata\trophies\NPWR01730.json` and also writes them the way RPCS3 does,
in `game\gamedata\dev_hdd0\home\00000001\trophy\NPWR01730_00\`, so trophy trackers made for RPCS3 can read them.

**Playnite** ([Playnite Achievements](https://github.com/justin-delano/PlayniteAchievements) or
[SuccessStory](https://github.com/Lacro59/playnite-successstory-plugin)). Both look for an emulator with RPCS3 in
its name, so the port gets one:
1. Library → Configure Emulators → Add: name it `RPCS3 inFAMOUS 2 port`, installation folder
   `<port folder>\game\gamedata`, and one custom profile whose executable is `<port folder>\Play inFAMOUS 2.cmd`.
2. Add the game by hand: installation folder `<port folder>\game\disc\PS3_GAME`, and a play action of the Emulator
   type with that emulator and profile.
3. Playnite Achievements: turn on its RPCS3 source. SuccessStory: Settings → RPCS3 → turn it on and add
   `<port folder>\game\gamedata\dev_hdd0\home\00000001` as a home user folder.
4. Start the game once (the folder is made then), then refresh the game's achievements.

Already set up for RPCS3? Add `PS3_TROPHY_RPCS3_DIR=<your RPCS3 folder>` to `settings.ini` and the port also
copies its unlocks into RPCS3's own trophy folder for the game. It never locks anything or moves a date later
there, and it keeps a copy of RPCS3's file once (`TROPUSR.DAT.port-backup`).

**RecompLauncher:** started from RecompLauncher, the port reports each trophy to
[Recomp Achievements](https://github.com/elripalda/RecompAchievements). A cheat that changes play makes the
session's later unlocks Casual. Picking or saving a spot and the Lightning colours don't.
</details>

## What you need

- **Your copy of inFAMOUS 2.** Confirmed by players: the Europe disc (BCES01143), the Turkey disc (BCES01229) and
  the US disc (BCUS98125), and the digital (PSN) version 01.03 (NPUA80638 / NPEA00318). The second Europe disc
  (BCES01144) and the Asia disc (BCAS20181) have the same 1.04 code and Setup takes them, but no player has reported
  on them yet. In one of these forms:
  - the game's **folder** (the one that holds `PS3_GAME`, or the PSN version's own folder)
  - a **disc image** (`.iso`)
  - a **PSN package** (`.pkg`)
- **A PC with:** Windows 10/11 64-bit (or [Linux](#linux-and-steam-deck)), a 64-bit CPU with SSE4.2 (AVX2, Intel 4th gen / AMD
  Ryzen or newer, is faster; older ones get a slower build), a Vulkan graphics card, 16 GB RAM, about 16 GB free disk space on a local drive (not a network
  drive).
- **Internet for the install:** about 150 MB from GitHub and 433 MB from Sony.

Tested PCs: the test PC above at 1080p to 4K; players on Windows 10 and 11 up to an RTX 5070 at 1440p; Linux on
Ubuntu 22.04 with a Radeon RX 550 (RADV), and a player's Steam Deck ([#24](../../issues/24)).

## Linux and Steam Deck

The port builds and runs natively on Linux, with no Wine or Proton. There is no Setup.exe on Linux: `./setup.sh`
does the same job, and needs no RPCS3 either.

**The easy way:** the installer, see [Install on Linux and Steam Deck](#install-on-linux-and-steam-deck).

**In a terminal:** unpack the zip and run `./setup.sh` (`./setup.sh --pgo` = Optimise for this PC). The first time it
asks for your game folder, gets the update and firmware from Sony's servers, copies the game into the port's folder
(`--link-game`: uses it where it is instead, no copy), builds it, then starts it. After that, `./setup.sh` just plays.
Or from git:

```
git clone https://github.com/SamiEnazi/infamous2-port
cd infamous2-port
./setup.sh                      # or: ./setup.sh --disc <your game folder>
```

- **Your game, the same picks as on Windows:** the disc's folder (the one holding `PS3_GAME`), the PSN version's
  folder (`NPUA80638` / `NPEA00318`, also found by itself in RPCS3's `dev_hdd0/game`), its `.pkg`, or an `.iso`
  (`./setup.sh --disc <it>`). The PSN version is unlocked with your own license: put `<CONTENT_ID>.rap` beside the
  game (or the `.pkg`) and it is found by itself, as it is in RPCS3's `dev_hdd0/home/00000001/exdata`; otherwise
  give it with `--rap <file>` (the installer asks for it) ([#124](../../issues/124)).

- **Nothing to install, on any distribution:** `tools/setup.sh` downloads its whole build environment into the
  port's `tools-cache/` (each file pinned to a version and SHA-256 checked; about 2 GB, nothing outside the folder):
  LLVM 22.1.8, CMake, Ninja, a portable Python 3.14, the C/C++ headers and libraries (a sysroot made of Ubuntu
  22.04's glibc 2.35 and GCC 12 packages, so the game builds the same everywhere and runs on any glibc 2.35 or newer,
  with the C++ library linked in), SDL3 (built from its official source and put beside the game, or the system's) and the Vulkan headers.
  It checks only what cannot be downloaded: an x86-64 CPU (AVX2, or SSE4.2 for the older-processor build), glibc 2.35 or newer, a Vulkan driver and free
  space. Unlike Windows, it builds the engine itself: there are no prebuilt Linux tools yet.
- **Fedora, openSUSE** and other `lib64` distributions work since v0.6.0 ([#64](../../pull/64)).
- **NixOS:** build and play inside the FHS environment in [`tools/nixos/fhs-env.nix`](tools/nixos/fhs-env.nix)
  (the commands are at the top of that file). Tested by its author on NixOS 26.05 with a Radeon 780M.
- **Steam Deck (SteamOS 3.5 and later):** the installer or `./setup.sh` in Desktop Mode, nothing to install first,
  the same as on any other distribution. If the build environment cannot be downloaded or does not work, setup falls
  back to the way before it: SteamOS's own glibc, linux-api-headers and gcc packages (from Valve's package mirror,
  SHA-256 checked; [#81](../../issues/81)). A game built inside a Distrobox container is started from that container
  too (`distrobox enter <name> -- <port folder>/setup.sh`, [#24](../../issues/24)).
- **v0.6.0 on Linux was built and run by us on Ubuntu 22.04 with a Radeon RX 550 (RADV)**: it installs, starts and
  plays there (slowly: that card is the limit). The frame rates in this section were measured on a Steam Deck; no
  frame rate is claimed for other Linux PCs. Please [report](../../issues) how it runs on
  your distribution and GPU.

## Updates

- When the game starts it asks GitHub whether a new version is out (in the background, at most every 6 hours;
  offline it just starts). **F2 → Updates and About** shows what's new and installs it. Your saves, settings, mods and
  controls are kept, and the saves are copied to `saves-backup\` first.
- An update rebuilds only what changed, so it takes minutes.
- An install made from the Windows-full zip is updated by the port's scripts, in the same window. By hand: unpack a newer
  full zip over the folder and install again.
- **From v0.5.x:** F2 → Updates and About (or `Setup.exe` on your folder) moves the install to the new layout. It deletes the
  old 2 GB of build tools and copies your game folder into the port's folder (it asks once and shows the size;
  your folder is not changed).
- F2 → Updates and About → *Check for updates automatically* turns the check off, and with it the supporters list of the
  About page. Nothing about you or your PC is sent.
- A copy installed by RecompLauncher is updated by RecompLauncher. Its zip has no `Setup.exe`: `RecompLauncher.cmd` runs
  the port's scripts (`tools/recomplauncher.ps1`).

## For launchers and AI assistants

`tools\inf2.ps1` (Windows) and `inf2.sh` (Linux) do everything from the command line: check, install, update, play, settings,
mods, a copy of the saves, and a zip of the logs for a bug report. With `--json` each answer is one JSON line, with a fixed error id.

```
powershell -NoProfile -ExecutionPolicy Bypass -File tools\inf2.ps1 status --json
powershell -NoProfile -ExecutionPolicy Bypass -File tools\inf2.ps1 install --game "D:\My games\inFAMOUS 2" --json
powershell -NoProfile -ExecutionPolicy Bypass -File tools\inf2.ps1 play --json
```

- [`AGENTS.md`](AGENTS.md): the short guide for launchers, scripts and AI assistants (and for working on the code)
- [`docs/CLI.md`](docs/CLI.md): every command, JSON field and exit code

## Playing

Start with `Play inFAMOUS 2.cmd` or the desktop shortcut. With `Setup.exe` in the folder, the shortcut opens the launcher (`Setup.exe --launcher`):
comic art taken from your own game, the main settings (fullscreen, resolution, upscaler, detail distance, frame rate
cap, HD textures, lightning colour, Discord, update check) and a big PLAY button; *Repair / update* opens Setup. For Steam, Playnite and other launchers, add
`work\port\build\Infamous2Recomp.exe` from the port's folder; Steam Input and the Steam overlay work.

| Key | Action |
|---|---|
| **F1** | fps counter |
| **F2** (or hold L3+R3) | the port's settings menu |
| **Esc** | pause: the game's own menu (START) |
| **F3** | your picture vs the original PS3 look |
| **F5** | quick save |
| **F7** | go to your saved spot |
| **F8** | quick load |
| **F9** | mark a moment in the session log (a stutter, a glitch) |
| **Alt+Enter** | fullscreen |

Keyboard and mouse: WASD to move, mouse for the camera, right button to aim, left button to shoot,
Space = ✕, Shift = ○, F = □, Q = △, Esc = pause. A click in the game holds the mouse; F2 or Alt+Tab
frees it. Remap anything in F2 → Controls → *Buttons and keys* (Enter is free to bind: it was pause before v0.6.3).

## Mods

The community's inFAMOUS 2 mods made for tiffsomniac's **inFAMOUS Mod Manager** work as they are (whole files,
texture patches, xpps patches, and mods with options).

- **F2 → Mods → Install from a zip** takes the zips in your Downloads folder (only mod files are taken out,
  never a program), or unzip a mod into the `mods` folder yourself (`mods\<mod>\mod.json`).
- No Unlocker and nothing to install: your game files are never changed.
- Turn each mod on or off and pick its options in F2 → Mods, then **Restart to apply**.
  Mods marked *Instant* need no restart. The same rows are in the game's own menu: Pause → Options → PC settings → Mods.
- When two mods change the same file, the port combines them where it can; **Use this one instead** picks a winner.
- **New kinds of mods:** another character in Cole's place, reshaped or replaced models, and small scripts that react to
  what happens in the game. A mod is only ever pictures, data and scripts in a box, never a program: a script cannot
  open files or reach the network, and one that fails or takes too long is switched off, with the reason on its row.

**Make your own** with the mod kit (Python, nothing else to install): [`modkit/README.md`](modkit/README.md), your first
texture mod in five steps, seen in the running game. Then [scripts](docs/SCRIPTING.md), [models](docs/MODELS.md), the
[map of the game](docs/GAME_MAP.md) and the whole [mod format](engine/docs/MODS.md).

## FAQ

**Do I need RPCS3?**
No. Since v0.6.0 Setup gets the game's update and the PS3 system software from Sony's servers itself. If RPCS3 is on
your PC and already has them, Setup copies them from there instead, and that is all it is used for.

**I have the disc. How do I get the game onto my PC?**
You need a Blu-ray drive that can read PS3 discs, and only some PC drives can:
[RPCS3's guide](https://rpcs3.net/quickstart#dumping_drives) lists them and shows how to copy a disc. You get a folder
with `PS3_GAME` in it. Drop that folder on the installer's window: you don't need an `.iso`, and nothing has to be
converted. The port can't give you the game, and please don't ask for it in the issues.

**I have the PSN (digital) version.**
Pick its folder (`NPUA80638` / `NPEA00318`) or its `.pkg`. It is unlocked with your own license, the `.rap` file:
put `<CONTENT_ID>.rap` beside the game and it is found by itself, otherwise Setup asks for it. No license is
shipped with the port. PSN support is new in this version and was made without a real PSN copy on the test PC, so
if Setup stops, please [report](../../issues) it with Setup's log (Details → Copy log).

**My disc image (`.iso`) is encrypted.**
A decrypted image is read directly. An encrypted one (a raw copy of the disc) needs its disc key, a `.dkey` or
`.ird` file: put it beside the image with the same name (`game.iso` + `game.dkey`), otherwise Setup asks for it. A
3K3Y image carries its key. No key is shipped with the port. New in this version.

**Windows or my antivirus warns about the download.**
The programs are new and [not code-signed yet](#code-signing-policy), and the install starts scripts. To an antivirus that
can look suspicious even when nothing is wrong. The results of VirusTotal, which asks about 60 antivirus engines, are in
the notes of each [release](../../releases/latest). A clean scan is no promise: if Windows, your browser or your
antivirus still stops it, don't go on if you are not sure, and [tell us](../../issues) the name it shows. The source of
everything is in this repository (`tools/`, `tools/installer/`).
`Setup.exe`, the installer of the earlier releases, is flagged by many engines
([VirusTotal](https://www.virustotal.com/gui/file/0409c899c36dfb8a65ed4f742f80b9edbb2fd6e0d93a0f26225c80828d8fb197)). Use the
Windows-full zip instead. [RecompLauncher](https://recomplauncher.com/game/infamous2-port) needs neither: the zip it
installs has no program in it, only scripts and source code.

**Setup said it was ready, but Play does nothing / the game is missing.**
Your antivirus most likely removed the game right after Setup built it (`work\port\build\Infamous2Recomp.exe` or
`Infamous2Game.dll`): a program built on your own PC is new to it. Setup and Play now say so. Add the port's folder
as an exclusion (Windows Security → Virus & threat protection → Manage settings → Exclusions → Add an exclusion →
Folder), restore the file from Protection history if it is there, then run Setup again ([#40](../../issues/40)).

**The game runs but there is no sound (Windows).**
Some antivirus programs block the game's sound output until they trust it. Add `Infamous2Recomp.exe` (in the port's
`work\port\build` folder) to your antivirus' exclusions, then start the game again. Also check F2 → Audio and language: the
master volume and the output device.

**Does DLC work?**
Yes, when its unlock files are in the port's folder. inFAMOUS 2's DLC (the extra skins, amps and powers) is a set
of small unlock files, `dev_hdd0\game\<your game's ID>\USRDIR\dlc\ulf\unlock_*.edat`; the content itself is
already in the game. A game copy that carries them (a PSN folder with the DLC installed) brings them along. From
v0.6.1 Setup also copies them from RPCS3 when it is on your PC and has the DLC installed, on install and on every
update (added DLC to RPCS3 later? run Setup again). And there is a `dlc` folder in the port's folder: put the
`.edat` files there and they are picked up the next time the game starts. The DLC must be for the same version
(region) of the game as your copy. Use the files as they are, with their own names: ones bound to a license
(`.rap`) work too, there's no need to decrypt them. The skins' models come with the game's update
(`patch1.psarc_s`), so a skin shows an invisible Cole when the update is incomplete.

**Where are my saves and settings?**
All in the port's folder. Saves: `game\gamedata\dev_hdd0\home\00000001\savedata`, backed up to `saves-backup\`
before every session. Settings: `settings.ini`, `mods.ini`, `spots.ini`, and your controls in `input.toml`.

**Can I move the folder?**
Yes. Move or copy the whole port folder to another drive or PC and start `Play inFAMOUS 2.cmd`. The desktop
shortcut is made again by itself.

**How do I uninstall?**
Delete the port's folder and the desktop shortcut (copy your saves out first). Nothing was installed into Windows.
Your original game is never touched. Only if you used a version before v0.6.0: also delete
`%APPDATA%\inFAMOUS2-port` and `%LOCALAPPDATA%\inFAMOUS2-port`.

**The game looks or runs wrong.**
Please [open an issue](../../issues) and attach the newest `play\<date-time>` folder: it holds the frame times,
your F9 marks and every long frame with what the game was doing.

## Contributing

- **Bug reports** with the session's `play\<date-time>` folder are the most useful thing.
- **Test reports** are wanted for: AMD graphics cards, Linux distributions, a real PSN copy, an encrypted disc
  image, and old or small CPUs.
- **Pull requests** are welcome and are reviewed by the owner before they are merged. The first one,
  [#64](../../pull/64), is in v0.6.0.
- Never post game files, keys, licenses or builds of the game.

<a name="without-setupexe"></a>
<details>
<summary>Without Setup.exe (git)</summary>

```
git clone https://github.com/SamiEnazi/infamous2-port
```

Then run **`Setup.cmd`**, or from PowerShell:

```
tools\setup_build.ps1 -Source <your game folder, .iso or .pkg> [-Rpcs3 <your RPCS3 folder>] -Cleanup
```

Updating later is the same (`git pull` first). `-Cleanup` keeps the tools and build files, so only what changed
is built again. `-NoBuildCache` deletes them too.
</details>

<details>
<summary>Your own decryption tool (advanced)</summary>

Setup hands the game's 1.04 `EBOOT.BIN` and three firmware modules to a decryptor, by default ps3tool
(`tools/ps3tool.py`), and checks that what comes back is a decrypted program. To use another tool, put a line
like this in `config.local.json` in the port's folder:

```
"decryptor": "\"C:\\Tools\\mydecrypt.exe\" \"{in}\" \"{out}\""
```

`{in}` is the encrypted file and `{out}` where the decrypted one must go.
</details>

## Supporters

The port is free. If you'd like to support the work, you can here: [paypal.me/samiEnazi](https://paypal.me/samiEnazi).
Supporters and contributors are listed in the game, in **F2 → Updates and About**.

Contributors: [ANewJanuary](https://github.com/ANewJanuary) (Linux setup, [#64](../../pull/64));
[legentus](https://github.com/legentus) (movie border fix, depth of field resolution, map panning, live mods,
audio output, GPU light; [#137](../../pull/137), [#138](../../pull/138), [#112](../../pull/112),
[#109](../../pull/109), [#113](../../pull/113), [#111](../../pull/111)); [karellopez](https://github.com/karellopez)
(Steam Deck performance, [#119](../../pull/119)); [gwennocas](https://github.com/gwennocas) (the Linux controller
crash, [#130](../../pull/130), and Brazilian Portuguese, [#231](../../pull/231)); [Xarishark](https://github.com/Xarishark) (RecompLauncher on Linux,
[#148](../../pull/148)); [3941701](https://github.com/3941701) (inFAMOUS 1 trophies, [#49](../../issues/49));
[LxLiner](https://github.com/LxLiner) (the AMD black screen fix, [#161](../../pull/161));
[kenbuntux](https://github.com/kenbuntux) (full screen on Linux, [#224](../../pull/224)).

## How it works

- [ps3recomp](https://github.com/sp00nznet/ps3recomp) translates the game's PowerPC (PPU) and SPU code, and
  three PS3 firmware modules from **your** download of the PS3 system software, into C/C++. The small clang + lld
  compiler Setup brings then compiles it on your PC.
- The engine is prebuilt: it is a release asset with no game code in it.
- The engine's runtime stands in for the PS3 system (files, threads, audio, input, saves, system dialogs), draws
  the PS3 graphics chip's commands with Vulkan at any internal resolution, and runs the game's heaviest PS3 helper
  jobs as plain PC code on all cores.

| Folder | What it is |
|---|---|
| [`engine/`](engine/) | The engine: the recompiler (`engine/tools/`) and the runtime (`engine/runtime/`, `engine/libs/`). It started as [sp00nznet's ps3recomp](https://github.com/sp00nznet/ps3recomp) and is maintained here now. MIT, [`engine/LICENSE`](engine/LICENSE). |
| [`base/`](base/) | The port base: [Erik Martins' infamous2-recomp](https://github.com/erikomis/infamous2-recomp) as he published it (commit 8077cda). MIT, [`base/LICENSE`](base/LICENSE). |
| `patches/port/` | Our changes to the port base's files, applied to its copy at build time. |
| `port_src/` | Files we add to the port. |
| `cheats/` | The game side of the cheats and of the mouse camera. |
| [`natives/`](natives/) | Native versions of the game's heaviest SPU jobs. |
| `tools/` | The build, Setup, `tools/play.ps1`, and the tools used to test it. |

## Thanks and credits

This port stands on other people's work:

- **[ps3recomp](https://github.com/sp00nznet/ps3recomp)** by Ned Heller / sp00nznet and its
  contributors, and **[Noah Peterson's fork](https://github.com/NoahBPeterson/ps3recomp)**: the
  recompiler and runtime this port is built on (MIT, Copyright (c) 2026 Ned Heller / sp00nznet). This
  project started from it and our fork of it ([SamiEnazi/ps3recomp](https://github.com/SamiEnazi/ps3recomp/tree/infamous2),
  up to v0.4.2); since v0.5.0 that engine is the `engine/` folder of this repository and is maintained here,
  with its full license in [`engine/LICENSE`](engine/LICENSE) and its contributors in `engine/CONTRIBUTORS.md`.
- **[erikomis/infamous2-recomp](https://github.com/erikomis/infamous2-recomp)** by Erik Martins: the
  inFAMOUS 2 port this one started from, and the camera patch behind widescreen (MIT, Copyright (c) 2026 Erik
  Martins). It is the `base/` folder of this repository (his commit 8077cda, unchanged), with its license in
  [`base/LICENSE`](base/LICENSE) and its credits in [`base/CREDITS.md`](base/CREDITS.md).
- **[ThiagoFraga761/infamous2-pc](https://github.com/ThiagoFraga761/infamous2-pc)**: the Vulkan SSAO and
  lighting passes and Windows groundwork we adopted, the texture-cache and buffer-growth ideas behind the
  freeze fix, and the idea of giving the game's Edge geometry code the real picture size (MIT). Also
  the **native versions of the game's heaviest SPU jobs** in [`natives/spu/`](natives/): the Edge geometry
  kernels (skinning, culling, vertex decompression), the BSP polygon clipper and the render-list builder are
  ports of his `edge_kernels_native.c`, `job220_native.c` and `ec5f_native.c` to this game version (MIT,
  Copyright (c) 2026 the infamous2-recomp contributors; his notice is kept in each file), with AVX2 paths
  added here. They are what makes the port fast on 4- and 6-core CPUs.
- **[SIMDe](https://github.com/simd-everywhere/simde)** (MIT): the 68 headers the Edge kernels need are in
  `natives/spu/simde-0.8.2/`, with its license.
- **bungholio** and the [ArtemisPS3](https://github.com/bucanero/ArtemisPS3) cheat-code collection: three of the
  cheats (jump height, AI speed, enemies hold fire) are their codes for this exact game version, turned into
  menu switches, their "Hold L2 + X To Fly" code led us to the game's glide physics, and their "Have All Powers" and
  "Can Use All Powers" codes to the game's power state (see `cheats/NOTES.md`). bungholio's RPCS3 patch "All 6
  Karmic Boosts Are Active At The Same Time" is the cheat "All karmic boosts", re-made as a run-time hook.
- **L_**: the RPCS3 patches "Black Lightning", "Static Thrusters - Flight" and "Static Thrusters - Fast" for this
  exact game version. On the port they are re-made as run-time hooks with the same effect (F2 → Cheats; how in
  `cheats/NOTES.md`).
- **tiffsomniac**: the **inFAMOUS Mod Manager** and its mod format (whole files, texture and xpps patches,
  options). The port reads these mods as they are (F2 → Mods); its own code, written from the format.
- **Yahfz**: the RPCS3 community patch "Disable Mesh Trimming" (one instruction word in the game's Edge
  geometry SPU program), which first showed why faces get holes above 720p. F2 → World detail → *Mesh trimming*:
  *Off: whole meshes* (the default since v0.6.0) is Yahfz's patch; *At the render resolution* keeps the game's
  culling but at the real picture size, so no holes and a little faster; *The PS3's 720p culling* is the original.
- **OutlawsProductions** ([EddyGameDev](https://github.com/EddyGameDev)): the idea of making Detail distance a slider (F2 → World detail) instead of four steps, and the three CPU settings (RSX split, main / RSX thread priority, high QoS) that are now on by default on Windows PCs with fewer than 8 cores.
- **[RPCS3](https://github.com/RPCS3/rpcs3)** and its team. Until v0.6.0, RPCS3 decrypted the game and
  firmware for Setup. It was also our reference while building the port: we compared our output against it, and its research and
  wiki taught us much of what we know about the PS3. **No RPCS3 code is included** here (RPCS3 is GPL).
- Third-party libraries used by the build, each under its own license:
  - [SDL3](https://libsdl.org) (zlib)
  - [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) (Apache-2.0)
  - [glslang](https://github.com/KhronosGroup/glslang) (BSD-3 and others)
  - [Dear ImGui](https://github.com/ocornut/imgui) (MIT)
  - [Lua](https://www.lua.org) 5.4 (MIT): the scripts of mods
  - [SMAA](https://github.com/iryoku/smaa) (MIT)
  - AMD FidelityFX FSR 1 / CAS and FSR 2 (MIT)
  - AMD FidelityFX FSR 3.1 / 4: AMD's `amd_fidelityfx_*_vk.dll`, shipped beside the prebuilt engine, are AMD's, under
    AMD's FidelityFX SDK license (`amd_fidelityfx_LICENSE.md` next to them), not this project's license.
  - NVIDIA FXAA 3.11
  - NVIDIA DLSS: the port uses NVIDIA's DLSS SDK. Its `nvngx_dlss.dll`, shipped beside the prebuilt engine, is
    NVIDIA's, under the NVIDIA DLSS SDK license (`nvngx_dlss_LICENSE.txt` next to it), not this project's license.
  - [SDL_GameControllerDB](https://github.com/mdqinc/SDL_GameControllerDB) (zlib)
  - at3_standalone (LGPL-2.1)
  - [Recomp Achievements](https://github.com/elripalda/RecompAchievements) (its own license: free for
    games, not MIT; it bundles rcheevos and cJSON, both MIT)

  Their license files are in `engine/third_party/`.

- Fonts, each under the [SIL Open Font License 1.1](https://openfontlicense.org) (`assets/fonts/`, with their
  license files and sources in `assets/fonts/README.md`): [Comic Neue](https://github.com/crozynski/comicneue),
  [Anton](https://github.com/googlefonts/AntonFont) and [Barlow Condensed](https://github.com/jpt/barlow) in Setup and
  the launcher, [Noto Sans](https://github.com/notofonts/latin-greek-cyrillic) and
  [Noto Sans Arabic](https://github.com/notofonts/arabic) (cut down to the letters a menu needs) in the F2 menu.

## Code signing policy

**No program of this project is signed today** (v0.7.3 and older). We have asked
[SignPath Foundation](https://signpath.org/), which signs open-source projects for free, and they are still reviewing the
project. If they agree, a later release will have a signed **`inFAMOUS 2.exe`**, the installer and launcher in the
Windows-full zip (source: `tools/installer`), built by GitHub Actions from this repository
(`.github/workflows/programs.yml`), with every signature approved by hand. This page will say so then.

Not to be signed by this project in any case:

- `Infamous2Recomp.exe`, the game engine, and the scripts. Setup uses the engine only if its archive has the SHA-256
  in `tools/slim_assets.json`.
- `Infamous2Game.dll`, the game itself: your own PC builds it from your copy, so nobody else can sign it.
- Other projects' files, which come as they were published: SDL3, LLVM, Python, and NVIDIA's and AMD's upscalers.

- Committers and reviewers: [SamiEnazi](https://github.com/SamiEnazi). Pull requests from anyone else are reviewed
  before they are merged.
- Approvers: [SamiEnazi](https://github.com/SamiEnazi).

**Privacy.** This program will not transfer any information to other networked systems unless specifically
requested by the user or the person installing or operating it. What it does on its own, both with an off switch
in Setup and in the F2 menu:

- **Discord** (*Show what I'm playing on Discord*; F2 → Interface → *Show on Discord*): when the Discord app is running
  on your PC, the game tells it the game's name, your karma and the time played, for your Discord profile.
- **Updates** (*Check GitHub for updates*; F2 → Updates and About): the game asks GitHub for this repository's newest release
  and its supporters list. Nothing about you or your PC is sent.

Setup downloads the port's tools from this repository's GitHub releases and the game's update and system software
from Sony's own servers. NVIDIA DLSS (`nvngx_dlss.dll`, NVIDIA's redistributable runtime under its own license) is
used only on NVIDIA RTX graphics cards.

**Uninstall.** Delete the port's folder and the desktop shortcut (copy your saves out first). Nothing is installed
into Windows.

## Legal

This is a fan project for people who own the game. It is not affiliated with or endorsed by Sony
Interactive Entertainment or Sucker Punch Productions. *inFAMOUS* is a trademark of Sony Interactive
Entertainment LLC. The screenshots show the game running on this port and in RPCS3, for comparison.

This repository contains no game assets, firmware or keys, and no copy of the game's program: that is read and
translated from your own copy, on your own PC. What it does hold is what a port has to know about the game: addresses,
memory layouts, constants, fingerprints of its shaders and textures, and the few instruction words the cheats switch
(taken from public community codes). Parts of `engine/libs`, `natives/` and `cheats/` replace functions of the game with
PC code. That code was written for this project (or comes from the projects credited here), by studying how the original
works. Do not share builds of the game, or files taken from it.

The code in this repository is MIT-licensed (see `LICENSE`). The engine (`engine/`, from sp00nznet's ps3recomp)
and the port base (`base/`, Erik Martins' infamous2-recomp) keep their own MIT licenses and copyright notices
(`engine/LICENSE`, `base/LICENSE`). The libraries in `engine/third_party/` keep theirs;
`engine/third_party/rl_achievements` is under the Recomp Achievements License 1.0, not MIT. The fonts in `assets/fonts/`
are under the SIL Open Font License 1.1. The third-party
libraries the build downloads keep their own licenses.
