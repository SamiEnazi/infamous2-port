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

The program itself writes one file, `settings.ini` in the port's folder (and, for *Skip* while the shaders are prepared,
the empty file `work/skip-shaders`, which the script looks for). It downloads and unpacks nothing, needs no
administrator rights, doesn't touch the registry or the "downloaded from the internet" marks, and makes no copy of
itself. It is not packed or obfuscated. Up to v0.7.1 it is not signed (below). Closing it while it installs
asks first, then stops the script and everything the script started. The next start goes on from there, with the game
that was chosen (`work/setup-source.txt`, deleted when the install is done).

To remove the port: delete its folder and the desktop shortcut.

## Files

| File | What |
|---|---|
| `main.cpp` | the window, the pages, mouse, keyboard and gamepad |
| `steps.cpp` | starts the scripts and reads `work/setup.log` |
| `plan.cpp` | what an install will take on this PC, said before it starts: time, space, downloads |
| `settings.cpp` | the settings: `tools/setup_exe/settings_table.json` (made from the F2 menu) on `settings.ini` |
| `comic.cpp` | the look: the burst, captions, panels, the backdrop (or the picture from the player's own copy) |
| `fonts.cpp` | the open fonts of `assets/fonts`, carried inside |
| `render_sdl.cpp` | Dear ImGui's draw lists on SDL3's 2D renderer |
| `installer.rc`, `installer.manifest` | icon, fonts, version information, runs as the player |
| `version.h` | the version, the same as Setup.exe's |

Build: `build.cmd` on Windows (Visual Studio 2022, SDL3 in `deps`; the result is in `work/installer`). It also compiles
on Linux (`build.sh`), but Linux keeps its own installer (`setup.sh`). `build.cmd pictures` makes a test build that can
save pictures of its pages (`--page`, `--scale`, `--shot`). Options: `--folder <port>`, `--game <folder|.iso|.pkg>`,
`--update`.

## A signed release

Not in use yet: SignPath Foundation is still reviewing the project (the README's *Code signing policy*). If they agree,
`.github/workflows/programs.yml` builds this program and `Setup.exe` on GitHub and has them signed by
[SignPath Foundation](https://signpath.org). Its settings are listed at its top.
SignPath signs only what that workflow built from this repository.

1. Set the version in `version.h`, the same one at the top of `tools/setup_exe/SetupWizard.cs` and in
   `tools/setup_exe/setup.manifest`. Commit and push `main` (or a branch `release/...`).
2. GitHub → Actions → Programs → *Run workflow*, that branch, *Sign*: `launcher`, `setup` or both.
3. SignPath sends the approver an e-mail: open each request on app.signpath.io, look at the commit, approve it. The
   workflow waits two hours; after that, run it again.
4. Download the run's artifact `launcher-signed` (and `setup-signed`) and unpack it. An artifact named
   `...-TEST-do-not-publish` has SignPath's test signature: never for a release.
5. Make the zip from the commit the workflow built. The signed exe is another file than the unsigned one, so it has
   another SHA-256 and needs its own virus scan:

   ```
   tools\make_release_zip.ps1 -Full -Version <version> -Repo <clone> -ToolsFrom <folder> -Launcher <launcher-signed> -RequireSigned
   ```

   It refuses a program without a signature, and one whose signature Windows does not accept, is not SignPath
   Foundation's or has no timestamp.
6. The release's text ends with a link to the README's *Code signing policy*. SignPath's terms ask for it.

Known limit: a path with letters the fonts don't have (Chinese, Arabic...) shows `?` for them; the path itself works.
