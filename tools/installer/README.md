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
| a game is dropped or chosen | `tools/check_game.ps1`: which copy it is, and what is missing. It changes nothing |
| the HD textures' zip is dropped | `tools/add_hdtex.ps1`: unpacks it into `hdtex` and turns it on |
| REPORT THE PROBLEM | `tools/report.ps1`: `work/report.txt` without names and folders, on the clipboard, and the address of a filled-in GitHub issue. The program opens it in the browser; nothing is sent before the player presses Submit there |

The last three write their lines to `work/<script>-lines.txt`, which the program reads. If one of them can't run, the
window works as it did without it.

An update brings a new version of this program too: `update_port.ps1` hands over to the new version's own
`update_port.ps1`, and `tools/launcher.ps1` puts the program into installs that never had it (made by `Setup.exe`), or
have an older one, from the prebuilt engine's zip. **Raise `version.h` for every release**: an install keeps the program
with the higher version. After an update the old window starts the new program and closes.

The program itself writes one file, `settings.ini` in the port's folder (and, for *Skip* while the shaders are prepared,
the empty file `work/skip-shaders`, which the script looks for). It downloads and unpacks nothing, needs no
administrator rights, doesn't touch the registry or the "downloaded from the internet" marks, and makes no copy of
itself. It opens a page in the browser only when you click for it (the HD textures' page, the report). It is not packed or obfuscated. Up to v0.7.3 it is not signed (below). Closing it while it installs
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
| `lang.cpp` | the window in Arabic, in Chinese, in Portuguese and in Spanish (below) |
| `render_sdl.cpp` | Dear ImGui's draw lists on SDL3's 2D renderer |
| `installer.rc`, `installer.manifest` | icon, fonts, Arabic, Chinese, Portuguese and Spanish texts, version information, runs as the player |
| `version.h` | the version, the same as Setup.exe's |

Build: `build.cmd` on Windows (Visual Studio 2022, SDL3 in `deps`; the result is in `work/installer`). On Linux
`build.sh` makes the same window (below). `build.cmd pictures` makes a test build that can
save pictures of its pages (`--page`, `--scale`, `--shot`, and `--do` for clicks, keys and dropped files before that;
`tests/installer/test_window.ps1` uses it). Options: `--folder <port>`, `--game <folder|.iso|.pkg>`,
`--update`.

## On Linux

The same window, with one page more (*Tools*: the AppImage, the folders, what the PC lacks). Every button runs a command of
`tools/window.sh`, which starts the port's own scripts (`setup.sh`, `inf2.sh`, `tools/appimage/build-appimage.sh`,
`tools/play.sh`), asks nothing, and writes the lines the window reads. Its first lines list the commands.

`tools/setup.sh` builds the window at its end with the compiler and the SDL3 it has made itself (`build.sh port`), so it runs on
other PCs too. `tools/install_gui.sh` (*Install inFAMOUS 2*) opens it when it is there, and asks with zenity's or kdialog's lists when it is not:
in the first install, and when it can't open. `tests/setup/test_install_gui.sh window` tests the script, without a game.
`build.sh pictures` makes the test build.

The window starts in English there, whatever the system's language is, until the player picks another one in it (`Language` in
`main.cpp`). The player's guide, with a picture of every page: [docs/LINUX_WINDOW.md](../../docs/LINUX_WINDOW.md).

## In Arabic, in Chinese, in Portuguese and in Spanish

The links at the top of the window and the setting *Menu language* switch at once. It is the F2 menu's setting, `PS3_MENU_LANG` in
`settings.ini`: `en`, `ar`, `zh`, `pt`, `es`, or `auto`, which is Arabic when the game's text is (`PS3_TEXT_LANG`), simplified Chinese, Portuguese or Spanish when the
game's text or Windows is, else English. It never changes the game's own language. The code is the F2 menu's too:
`engine/libs/video/vk_overlay_lang.h`.

- The source keeps its English texts and the places of the English window. A text is looked up when it is drawn, in
  `assets/lang/ar/launcher.txt` and `menu.txt` (both inside the program), and the finished picture is mirrored. Letters, the burst, ticks and
  paths are turned back; mouse, arrow keys and gamepad go by what is seen.
- A sentence put together from pieces is looked up whole, by its form (`Step %d of %d`). For anything built from pieces that are
  themselves shortened or listed, `Tr()` gives the translation of a piece.
- The lines of the scripts (`work/setup.log`) are found the same way; one that is not known stays English, from left to right.
- After a change of a text, here or in a script: `python tools/menu_lang.py check` says what is missing, and what is no longer there.
  `python tools/menu_lang.py launcher <translations.jsonl>... [--lang zh|pt|es]` writes the file. The test build tells the texts without a translation that it
  drew (`PS3_MENU_LANG_GAPS=<file>`).
- Arabic letters are Noto Sans Arabic; in the headings and the burst their strokes are drawn thicker, to stand beside Anton.
- Chinese (`assets/lang/zh`) is not mirrored. Its letters are the PC's own: Microsoft YaHei on Windows, Noto Sans CJK or WenQuanYi on
  Linux. No font for it is in the program. The font is read while the window is already there; on a PC without one the link is
  missing and the window stays English. `PS3_HOST_LANG=zh-CN` (as if Windows were Chinese) and `PS3_MENU_CN_FONT=<file>` or `none` are for tests.
- Brazilian Portuguese (`assets/lang/pt`) only has other words: the three fonts have its letters. `PS3_HOST_LANG=pt-BR`: as if Windows were in it.
- Spanish (`assets/lang/es`) works the same way. It is one neutral text for Spain and Latin America; every `es` and `es-..` counts as it (`PS3_HOST_LANG=es-MX`).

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

Known limit: a path with letters the fonts don't have (Chinese, Cyrillic...) shows `?` for them; the path itself works.
