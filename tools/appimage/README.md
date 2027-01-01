# Your own AppImage (Linux)

Packs **your own** finished build of the port into one AppImage. There are no game files here.

> **Never share the AppImage you make.** It holds the whole game and its translated code. It is for your own PCs. Share the port's link instead.

## Use

**With windows:** double-click **Install inFAMOUS 2** in the port's folder and choose **Make an AppImage** or **Update my AppImage**. It gets appimagetool when you have none (it asks first) and can put the AppImage in the application menu. In a new port folder without a game it offers to take the game out of the AppImage you have. It looks for the AppImage you have in this order: the one made or chosen there last, the one the application menu starts, then `Games`, `Applications`, `Downloads`, `Desktop` and your home folder. Every window shows the full paths, and **Show where the AppImage I have is** lets you choose another file. The steps below do the same in a terminal.

1. Install the port with its own Setup, from your own copy of the game.
2. Get [appimagetool](https://github.com/AppImage/appimagetool) and put it in your `PATH`.
3. In the port's folder, run:

```bash
./tools/appimage/build-appimage.sh
```

The AppImage is written to the current folder and is about 15 GB. Add `--with-saves` to put your saves and trophies in it.
To pack a port in another folder, add its path at the end.

To update the port and pack again: `./tools/appimage/update.sh` (`--rebuild` compiles the same version again).
If it was stopped or failed, run it again in the same folder: it goes on, and doesn't compile a finished build twice.

Keep the port's folder for the next update. If it is gone, the game can come out of your AppImage: unpack the newest Linux zip of the port into a new folder and run there

```bash
./tools/appimage/update.sh --from ~/path/to/your.AppImage
```

It needs about 2.5 times the AppImage's size in free space. Your old AppImage stays as it is.

## How it works

- Inside, read-only: the game, the build and the prepared shaders.
- Outside, in `~/.local/share/infamous2` (or `$INFAMOUS2_DATA`): saves, settings, mods, shader cache, logs. A new AppImage keeps them.
- `AppRun` makes that folder look like the port's folder, with links into the AppImage, and starts the port's own `tools/play.sh`.
- `AppRun` sets `PS3_INSTALL_COPY=0`, so that the game reads its files from the AppImage and doesn't copy 2.4 GB at the first start. Start it with `PS3_INSTALL_COPY=1` to override that.

## Limits

- Tested on two PCs: port v0.7.2 (US disc version, CachyOS, AMD integrated graphics), and v0.7.3 on Ubuntu, where `PS3_INSTALL_COPY=0` read the game without the 2.4 GB copy. With v0.7.4, `update.sh` made a real update from v0.7.2 without errors, and the updated AppImage was played for 16 minutes with an existing save.
- A build with AVX2 needs a CPU with AVX2. Other systems need glibc 2.35 or newer and a Vulkan driver.
- The in-game updater can't change an AppImage: use `update.sh`.
