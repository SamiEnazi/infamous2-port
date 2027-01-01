# inFAMOUS 2 PC port: guide for AI assistants and launchers

A native Windows and Linux port of the PS3 game inFAMOUS 2. It has no game files in it: it builds the game on the player's PC from the player's own copy.

Two parts: [operating the port](#operating-the-port) for a player, and [working on the code](#working-on-the-code).

## Operating the port

Use the port's command line, `inf2`. Don't click through the windows, don't edit the port's files and don't call the other scripts in `tools/` yourself.

- Windows, in cmd and in PowerShell: `powershell -NoProfile -ExecutionPolicy Bypass -File "D:\Games\inf2\tools\inf2.ps1" status --json`
- Linux: `/games/inf2/inf2.sh status --json`

It can be started from any folder. Below, `inf2` stands for all of it up to the command. Add `--json` to every command.

With `--json`, stdout has one JSON object per line. Lines with `"type":"event"` show progress. The last line is always the `"type":"result"`. Read these fields of it:

- `ok`: did it work. `exit_code` is also the exit code of the process.
- `error`: a fixed id to decide by, or null.
- `message`: what happened, for the player. After an error, the exact reason. `help`: general advice for this kind of error.
- `data`: what was asked for.

A command never asks a question. Every command can be run again safely.

| To do this | Run |
|---|---|
| List every command, option and exit code | `inf2 help` |
| Is it installed, which version, where are its folders | `inf2 status` (`data.installed`, `data.state`, `data.folders`) |
| Is there a newer version | `inf2 status --online` (`data.update.state`) |
| Can this PC run it, is this game copy right (builds nothing) | `inf2 check --game <path>` |
| Install, or repair | `inf2 install --game <path>` (10 to 60 minutes) |
| Install the newest version | `inf2 update` |
| Play; returns when the game ends | `inf2 play` |
| Settings | `inf2 settings list`, `settings get <name>`, `settings set <name> <value>`, `settings reset <name>` |
| Mods | `inf2 mods list`, `mods enable <folder>`, `mods disable <folder>`. `data.use_mods` false: no mod is used, whatever `enabled` says |
| Saves | `inf2 saves list`, `saves backup` |
| Where the logs are; a zip for a bug report | `inf2 logs latest`, `inf2 logs bundle` |

[docs/CLI.md](docs/CLI.md) has every field, option and exit code, and a worked example. [docs/cli-output.schema.json](docs/cli-output.schema.json) is the JSON Schema of a line.

To change a setting, take its name and value from `settings list` (`name`, and `choices` or `min`, `max`, `step`). Don't guess them. Example: `inf2 settings set fps 60`.

### When something fails

1. Read `message` first: it has the exact reason, for example which game files are missing. `not-a-game` (71) is also an incomplete or encrypted copy of the right game. "Setup" in a message is `inf2 install`.
2. `data.input` (`check` and `install`) names what the player has to give again: `game`, `rap` (the PSN license) or `disckey`.
3. `build-failed` (79): `data.log` is the path of the whole log. The reason is near its end.
4. `game-running` (87): the player has to save and quit the game first. Don't end it yourself: unsaved progress is lost.
5. `setup-running` (69): another install or update works in this folder. Wait. Don't end it.
6. Still not solved: `inf2 logs bundle` makes a zip of the newest play session's logs, the setup log, the settings and the versions. The user name, home folder and PC name are taken out; names of other folders and of programs stay in. It sends nothing. Ask the player to look through it and to attach it to a [bug report](https://github.com/SamiEnazi/infamous2-port/issues).

### What only the player can give

- The game: their own copy of inFAMOUS 2, as a folder, an `.iso` or a `.pkg`. Ask where it is.
- For the digital (PSN) version: their own license file, `<CONTENT_ID>.rap`.
- For an encrypted `.iso`: their own disc key file, `.dkey` or `.ird`.

`install` gets everything else itself: the build tools from GitHub, the game's update and the PS3 system software from Sony's own servers. When RPCS3 is on the PC, it uses RPCS3's copies instead (`--no-rpcs3`: don't look for it).

### Never

- Never look for, link to or download the game, its update, a license, a key or PS3 system software from anywhere. The only downloads are the ones `inf2 install` and `inf2 update` do themselves.
- Never delete, move, edit or overwrite saves (`data.folders.saves`) or the copies in `saves-backup`. inf2 has no command for that, on purpose. To put a copy back, tell the player which folders these are and let them do it.
- Never tell the player to turn off their antivirus. If it took a file of the port away, they can restore that file and add the port's folder as an exception; then run `inf2 install` again.
- Never run inf2 as administrator or root. It doesn't need it.
- Never upload a log, a save or any game file for the player. Never share a built game: it has the game's code in it.

## Working on the code

### Layout

| Path | What it is |
|---|---|
| `engine/` | The recompiler (`engine/tools/`) and the runtime (`engine/runtime/`, `engine/libs/`): threads, files, audio, input, the Vulkan renderer, the F2 menu. `engine/docs/` has its documents; `engine/docs/MODS.md` is the mod format. |
| `base/` | The port base as its author published it. Don't edit it: changes go into `patches/port/`. |
| `patches/port/` | Our changes to `base/`, applied to a copy at build time. |
| `port_src/`, `cheats/` | Files added to the port; the game side of the cheats and the mouse camera. |
| `natives/` | Plain C versions of the game's heaviest SPU jobs. |
| `modkit/` | The kit for mod makers: the tool, a template, examples, 3D models. Its guide is `modkit/README.md`; scripts: `docs/SCRIPTING.md`; the game's addresses: `modkit/map/game_map.json`. |
| `tools/` | The build, setup, update, play and test scripts. |
| `tools/inf2.ps1` | The command line on Windows. |
| `inf2.sh`, `tools/inf2.py` | The command line on Linux. |
| `tools/inf2_cli.json` | The one list of its commands, options, errors and exit codes. Both scripts read it. |
| `tools/recomplauncher.ps1`, `recomplauncher.json` | RecompLauncher's setup step and Play button. `inf2 install` and `inf2 play` use this script. |
| `work/`, `game/`, `eboot/`, `play/`, `saves-backup/`, `tools-cache/`, `deps/` | Made on the PC. Never in git. |

### Build

- The normal way: `inf2 install --game <your copy>`. On Windows it uses the release's prebuilt engine, so a change in `engine/runtime` or `engine/libs` is not in the result. On Linux the engine is built from this folder.
- After a change in a git clone: on Windows `inf2 install` builds again; on Linux use `./setup.sh --setup` (there `inf2 install` sees no new version and says "already built").
- `tools/rebuild_win.py` is the build driver of both systems; its first lines say how to run single steps, and how the engine is built on Windows (Visual Studio 2022's C++ tools and LLVM, see `tools/port_paths.py`).

### Test

- The command line: `pip install jsonschema`, then `python tests/cli/test_cli.py`. It needs no game and takes some minutes. On Windows `python tests/cli/test_cli.py windows linux` also runs the Linux script in Git Bash and compares the answers of both.
- Setup on Windows, with a made-up game (copy, stop, go on, errors, shaders): `python tests/setup/test_setup_flow.py`. It needs no game and takes 1 to 2 minutes.
- What a Linux system still needs (`tools/linux_deps.sh`, `docs/LINUX.md`), on made-up systems: `bash tests/setup/test_linux_deps.sh`.
- The build and the copy with too little memory: `python tests/setup/test_low_memory.py` (a second).
- The F2 menu's settings and `recomplauncher.json` agree: `python -I tools/make_rl_settings.py --check`.
- The other folders in `tests/` each have their own usage in their first lines.

### Conventions

- Line ends are LF, except `.cmd` and `.bat` (`.gitattributes`).
- Windows scripts must run on Windows PowerShell 5.1, which every Windows 10 and 11 has. No `&&`, `??` or `?:` in them.
- `tools/inf2.py` uses Python's standard library only, 3.8 or newer.
- Folder names can have spaces, `&`, brackets and any alphabet: use `-LiteralPath` in PowerShell and quotes in bash.
- A new command, option, error or exit code of `inf2` goes into `tools/inf2_cli.json` first, then into both scripts, `docs/CLI.md` and `docs/cli-output.schema.json`. The test fails when one is missing. Existing exit codes and error ids keep their meaning.
- `recomplauncher.json`'s settings are made by `tools/make_rl_settings.py`. Don't edit them by hand.
- Scripts stay readable: no encoded commands, no hidden downloads, no change of system settings.

### Never commit

- Game files of any kind, also parts of them: `.psarc`, `EBOOT.BIN`, `PARAM.SFO`, `.pkg`, `.iso`, trophies, saves.
- PS3 system software, license files (`.rap`), disc keys (`.dkey`, `.ird`) or any other key.
- Code made from the game: anything under `work/`, the built game, decrypted `.elf` files.
- Logs, crash dumps, or names and paths of a person's PC.
