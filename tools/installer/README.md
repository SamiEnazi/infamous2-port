# inFAMOUS 2.exe: the installer and launcher

One normal native program (C++, SDL3 and Dear ImGui's drawing) in the "Living comic" look. It sits in the port's
folder, next to `tools`, as the first thing to click in the Windows-full zip.

- **The game is not built yet:** choose your game, INSTALL!, then PLAY!.
- **It is built:** PLAY!, the settings of the in-game F2 menu, update, install again.

## What it does, and what it doesn't

The work is done by the port's own scripts, which you can read. The program starts them with Windows PowerShell, in a
console window of their own (minimized to the taskbar, not hidden), and shows what they report:

| Button | Script |
|---|---|
| INSTALL! | `tools/run_steps.ps1 -Do install`, which runs `tools/setup_build.ps1` (the same as *Install inFAMOUS 2.cmd*) |
| UPDATE! | `tools/run_steps.ps1 -Do update`, which runs `tools/update_port.ps1` |
| PLAY! | `tools/play.ps1` (the same as *Play inFAMOUS 2.cmd*) |

The program itself writes one file, `settings.ini` in the port's folder. It downloads and unpacks nothing, needs no
administrator rights, doesn't touch the registry or the "downloaded from the internet" marks, and makes no copy of
itself. It is not packed or obfuscated. It is not code-signed yet. Closing it while it installs asks first, then stops
the script and everything the script started.

To remove the port: delete its folder and the desktop shortcut.

## Files

| File | What |
|---|---|
| `main.cpp` | the window, the pages, mouse, keyboard and gamepad |
| `steps.cpp` | starts the scripts and reads `work/setup.log` |
| `settings.cpp` | the settings: `tools/setup_exe/settings_table.json` (made from the F2 menu) on `settings.ini` |
| `comic.cpp` | the look: the burst, captions, panels, the backdrop (or the picture from the player's own copy) |
| `fonts.cpp` | the open fonts of `assets/fonts`, carried inside |
| `render_sdl.cpp` | Dear ImGui's draw lists on SDL3's 2D renderer |
| `installer.rc`, `installer.manifest` | icon, fonts, version information, runs as the player |

Build: `build.cmd` on Windows (Visual Studio 2022, SDL3 in `deps`; the result is in `work/installer`). It also compiles
on Linux (`build.sh`), but Linux keeps its own installer (`setup.sh`). `build.cmd pictures` makes a test build that can
save pictures of its pages (`--page`, `--scale`, `--shot`). Options: `--folder <port>`, `--game <folder|.iso|.pkg>`,
`--update`.

Known limit: a path with letters the fonts don't have (Chinese, Arabic...) shows `?` for them; the path itself works.
