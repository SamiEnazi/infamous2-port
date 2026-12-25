# inf2: the port's command line

`inf2` does what the installer and the game's menus do, for programs: launchers, scripts and AI assistants. On Windows it is a script in the port's `tools` folder, on Linux `inf2.sh` in its top folder.

| System | Start it with | Behind it |
|---|---|---|
| Windows 10 and 11 | `powershell -NoProfile -ExecutionPolicy Bypass -File tools\inf2.ps1 <command>` | `tools\inf2.ps1` (Windows PowerShell 5.1, part of Windows) |
| Linux | `./inf2.sh <command>` | `tools/inf2.py` (Python 3.8 or newer) |

Both take the same commands and options and give the same JSON and exit codes. The list they work from is `tools/inf2_cli.json`; `inf2 help --json` prints it. The few differences are [at the end](#windows-and-linux).

Rules that hold for every command:

- It never asks a question and reads nothing from stdin. It opens no window except the game's.
- It can be run again at any time. A second `install` with nothing to do says so and ends with 0.
- It never deletes or overwrites a save. There is no command to restore or delete saves.
- It sends nothing anywhere. Only `install`, `update` and `status --online` use the internet.
- It needs no administrator or root rights and changes no setting of the system.

## The output

Without `--json`: short text for people. What was asked for is on stdout, the reason of a failure on stderr. Programs should not read this text; it can change.

With `--json` (anywhere on the line): stdout has one JSON object per line, in plain ASCII (other letters are `\uXXXX`). `event` lines come while something runs. The last line is always one `result`. Everything else (the build's or the game's own lines) goes to stderr.

[`docs/cli-output.schema.json`](cli-output.schema.json) is the JSON Schema (draft 7) of a line.

**result**

| Field | Type | Meaning |
|---|---|---|
| `schema` | number | The version of this format: `1`. New fields may be added without a new number, so ignore fields you don't know. |
| `type` | text | `"result"` |
| `command` | text | The command, for example `"settings set"`. Empty when the line had no known command. |
| `ok` | true/false | `true` exactly when `exit_code` is 0. |
| `exit_code` | number | The same number the process ends with. |
| `error` | text or null | A fixed id from [the list](#exit-codes-and-errors). Decide by this, not by `message`. |
| `message` | text | What happened, for people, in English. After an error: the exact reason in this case, often with the fix. Some messages say "Setup": that is `inf2 install`. |
| `help` | text | General advice for this exit code. `message` is more exact. Empty when `ok`. |
| `data` | object | The command's own fields, below. After an error it can be empty. |

**event**

| Field | Type | Meaning |
|---|---|---|
| `schema`, `type`, `command` | | As above; `type` is `"event"`. |
| `event` | text | `"progress"` (`install`, `update`) or `"started"` (`play`). |
| `fraction` | number | `progress`: 0 to 1. It never goes back. |
| `text` | text | `progress`: what it does now. |
| `session` | text | `started`: the folder of this session's logs. |

If a process ends without a `result` line, it was ended from outside.

## A worked example

Below, `inf2` stands for the way to start it on your system, from the table above. Is the game installed?

```
> inf2 status --json
{"schema":1,"type":"result","command":"status","ok":true,"exit_code":0,"error":null,"message":"The game is not installed here yet. Run install with --game.","help":"","data":{"folder":"D:\\Games\\inf2","state":"not-installed","installed":false, ...}}
```

`data.installed` is `false`, so install it from the player's own copy. This folder turns out to hold another game:

```
> inf2 install --game "D:\My discs\infamous" --json
{"schema":1,"type":"event","command":"install","event":"progress","fraction":0,"text":"Checking your PC and your game"}
{"schema":1,"type":"result","command":"install","ok":false,"exit_code":71,"error":"not-a-game","message":"Game folder: Another game [BLES00001] 01.00 -- not inFAMOUS 2","help":"Give the folder that holds PS3_GAME, ...","data":{"already_built":false,"dry_run":false,"input":"game","log":"D:\\Games\\inf2\\play\\setup.log"}}
```

`data.input` is `"game"`: the thing to ask the player for again is the game. With the right folder the same command ends with 0 after about 5 to 40 minutes:

```
{"schema":1,"type":"event","command":"install","event":"progress","fraction":0.42,"text":"Translating and compiling the game: translating the game's code"}
...
{"schema":1,"type":"result","command":"install","ok":true,"exit_code":0,"error":null,"message":"The game is built and ready to play.","help":"","data":{"already_built":false,"dry_run":false,"input":null,"log":"D:\\Games\\inf2\\play\\setup.log"}}
```

Then set the frame rate cap and play. `play` ends when the game ends:

```
> inf2 settings set fps 60 --json
> inf2 play --json
{"schema":1,"type":"event","command":"play","event":"started","session":"D:\\Games\\inf2\\play\\20261216-201500"}
{"schema":1,"type":"result","command":"play","ok":true,"exit_code":0,"error":null,"message":"The game ended normally after 34 min.", ...}
```

## Writing a command line

- `--game "D:\My games\inf2"` and `"--game=D:\My games\inf2"` are the same. An option with an empty value (`--rap=`) counts as not given.
- Paths may be relative to the folder you start it in.
- On Windows, don't end a quoted path with a backslash: Windows reads `\"` as a quote inside the text. Write `"D:\My games"`, not `"D:\My games\"`.
- It can be started from any folder, by its full path. On Windows, in cmd and in PowerShell: `powershell -NoProfile -ExecutionPolicy Bypass -File "D:\Games\inf2\tools\inf2.ps1" status --json`.
- `-ExecutionPolicy Bypass` is for this one start only: Windows does not run script files otherwise. It changes nothing in Windows and needs no administrator rights.
- When Windows does not let the script run at all (a work or school PC), PowerShell ends with 1 and there is no JSON line. The script itself never ends with 1.

## Commands

### `inf2 help [command]`

The commands and their options. `inf2 <command> --help` is the same. Without a command at all: this list.

`data`: `commands` (each with `name`, `usage`, `text`, `options`), `options` (for every command), `exit_codes` (each with `code`, `errors`, `means`, `help`).

### `inf2 version`

`data`: `version` (the port's, such as `"0.6.4"`, or null), `commit`, `source` (the first line of `port-version.txt`), `cli_schema` (the `schema` number), `platform` (`"windows"` or `"linux"`).

### `inf2 status [--online]`

What is in this folder. Always ends with 0, also when nothing is installed.

| Option | |
|---|---|
| `--online` | Also ask GitHub whether there is a newer version (`data.update`). Without it nothing is asked. |

| `data` field | Meaning |
|---|---|
| `folder` | The port's folder. |
| `state` | `installed`; `not-installed`; `damaged` (it was built, but the game's program or its game files are gone: run `install`); `installing` (an install or update runs now). |
| `installed` | `true` only for `installed`: `play` can start it. |
| `version`, `commit` | The port in this folder, or null. |
| `build` | `exists`; `from_version` (what the game was built from); `current` (`false`: the port's files are newer than the built game, run `install`; null: not known); `missing` (the program files that are not there). |
| `game` | null, or the game copy in this folder: `title_id` (such as `BCES01143`), `title`, `kind` (`disc` or `psn`), `folder`, `linked` (`true`: a link to a folder outside). |
| `running` | The game runs from this folder now. |
| `setup_running` | An install or update runs in this folder now. |
| `folders` | Full paths: `game`, `saves`, `backups`, `mods`, `logs`, `settings` (the file). They may not exist yet. |
| `update` | null without `--online`. Else `state` (`current`, `available`, `unknown`: no answer, `off`: this copy has no version to compare), `installed`, `latest`, `title`, `published`, `url`, `checked`, `message`. |

### `inf2 check [options]`

Can this PC run the port, and can this game copy be used? Builds nothing and copies nothing. The same checks `install` starts with. A failed check ends with its own exit code, so a PC that can't run the port is `pc-not-supported` (77).

| Option | |
|---|---|
| `--game <path>` | The game: its folder, an `.iso` or a `.pkg`. Without it: the copy this folder keeps, else only the PC is checked. |
| `--rap <file>` | The digital (PSN) version's license, `<CONTENT_ID>.rap`. |
| `--disc-key <file>` | An encrypted `.iso`'s key: a `.dkey` or `.ird` file. |
| `--rpcs3 <folder>` | Use this RPCS3. Optional: its update and firmware files are copied instead of downloaded. |
| `--no-rpcs3` | Don't look for RPCS3. Without this, its usual folders on this PC are searched. |

`data`: `game` (the path used, or null), `input` (which thing the player has to give again: `game`, `rap`, `disckey` or null), `checks` (each with `name`, `result` `ok`/`note`/`fail`, `detail`). The names are for people and differ between the systems.

### `inf2 install [options]`

Checks, then builds the game in this folder from the player's own copy. Run it again after an update of the port's files, or to repair a `damaged` install. It needs about 16 GB of free space (Linux: 20 GB) and an internet connection, and takes about 5 to 40 minutes. What it downloads and from where: the port's build tools, the PS3 system software and the disc game's update from Sony's own servers, `ps3tool` from its project on GitHub.

| Option | |
|---|---|
| `--game <path>` | The game: its folder, an `.iso` or a `.pkg`. Needed the first time. Later the copy this folder keeps is used. |
| `--rap <file>` | The digital (PSN) version's license, `<CONTENT_ID>.rap`. |
| `--disc-key <file>` | An encrypted `.iso`'s key: a `.dkey` or `.ird` file. |
| `--rpcs3 <folder>` | Use this RPCS3. Optional. |
| `--no-rpcs3` | Don't look for RPCS3. Without this, its usual folders on this PC are searched, and its copies of the game's update, the firmware files and installed DLC are used instead of downloads. |
| `--dry-run` | Only the checks; nothing is built. |

`data`: `already_built` (there was nothing to do), `dry_run`, `input` (as in `check`), `log` (the whole log of this install, `play/setup.log`; null when there is none). When an early check fails on Linux, `data` can be the one of `check`.

When the process that called it is ended, or inf2 itself, the build stops too. The next `install` goes on from there, also without `--game`.

The last thing it does is to prepare the game's shaders, so nobody waits for them in the game. The install is good without them too: what is missing the game makes at its first title screen. The log is `work/prepare-shaders.log`. `PORT_PREPARE_SHADERS=0` in the environment leaves this out.

### `inf2 update [--dry-run]`

Gets the newest release from GitHub, checks its size and SHA-256, puts its files in this folder and builds the game again. Saves, settings, mods and controls stay as they are; a copy of the saves and settings is made first, in `saves-backup`. If the download fails, nothing is changed. If the build fails, the game from before is put back.

| Option | |
|---|---|
| `--dry-run` | Only say whether there is a newer version. |

`data`: `updated`, `dry_run`, `update` (as in `status`), `log`.

`update` refuses (89) in a git clone, and in a copy that RecompLauncher manages (the variable `RECOMPLAUNCHER=1`): that launcher brings the updates itself.

A release whose files are replaced under the same version number is seen as newer only by a copy from the Windows-full zip. Other copies compare the version number.

### `inf2 play [options]`

Starts the game and waits until it ends. Copies the saves to `saves-backup` first when they changed.

| Option | |
|---|---|
| `--fullscreen` | Fullscreen, this time. |
| `--volume <0-100>` | The volume, this time. |
| `--fps <n>` | The frame rate cap, this time; 0 = no cap. |
| `--no-hud` | Start with the FPS counter hidden. |
| `--no-kbm` | Keyboard and mouse off (controller only). |
| `--no-log` | Without the heavier session records. |
| `--dry-run` | Check that the game is built; don't start it. |

`data`: `dry_run`, `session` (the folder with this session's logs, or null), `minutes`, `game_exit_code` (the game's own; null when it did not start), `log` (`play/launcher.log`).

### `inf2 settings list`

The settings of the game's F2 menu, from `settings.ini`. A change counts from the next start of the game.

`data`: `file`, `settings`: a list of

| Field | Meaning |
|---|---|
| `name` | What `get`, `set` and `reset` take, such as `fps`. The label works too. Upper or lower case doesn't matter. |
| `label`, `group`, `help` | As the menu shows them. |
| `advanced` | The menu has it among its advanced rows. |
| `kind` | `choice` (has `choices`) or `range` (has `min`, `max`, `step`). |
| `value` | The choice's text, or the number. null: `settings.ini` has a value that is none of the choices (see `keys`). |
| `default` | The same, without a line in `settings.ini`. |
| `keys` | The lines of `settings.ini` behind it and their values now. |

### `inf2 settings get <name>`

`data`: `file`, `setting` (one entry as above).

### `inf2 settings set <name> <value>`

`inf2 settings set fps 60`, `inf2 settings set fps Unlimited`. The value is one of `choices` (a value with spaces in quotes), or a number within the range and its steps. Anything else is `bad-value` (2) and nothing is written. Only this setting's own lines change; every other line of the file stays, also ones inf2 doesn't know. One exception, the same as in the game's menu: changing a row that the Quality preset covers turns the preset to Custom.

`data`: `file`, `changed` (`false`: it had this value), `before`, `setting`.

### `inf2 settings reset [name] [--all]`

Back to the default, by taking the lines out of `settings.ini`.

| Option | |
|---|---|
| `--all` | Every setting in the list, in place of a name. |

`data`: `file`, `changed`, `settings` (those that were reset).

### `inf2 mods list`

The mods in the `mods` folder (unpacked folders with a `mod.json`; the game unpacks `.zip` files at its next start). Which are on is in `mods.ini`, the file that F2 > Mods uses. A mod is on unless it was turned off.

`data`: `folder`, `use_mods` (`false`: no mod is used, whatever its own `enabled` says; `inf2 settings set mods On` changes that), `mods`: each with `folder` (what `enable` and `disable` take), `name`, `version`, `author`, `enabled`, `problem` (null, or why the game doesn't use it).

### `inf2 mods enable <folder>`

From the next start. `data`: `changed`, `mod` (one entry as above).

### `inf2 mods disable <folder>`

From the next start. The mod's files stay. `data`: as `enable`.

### `inf2 saves list`

`data`: `folder`, `saves` (each with `folder`, `kind`: `autosave`, `save`, `quick` or `mission`, the player's own `name` and `note`, `played` in seconds or null when unknown, `title`, `detail`, `bytes`, `modified`), `backup_folder`, `backups` (the copies' folder names, newest first).

### `inf2 saves backup`

Copies all save slots to `saves-backup/<date-time>`. Nothing is copied when the saves have not changed since the last copy.

`data`: `changed` (a new copy was made), `files`, `folder` (the newest copy).

### `inf2 logs latest`

`data`: `session` (the newest session's folder, or null), `files` (its files), `setup_log` and `launcher_log` (`play/setup.log` and `play/launcher.log`, or null). A file is `path`, `bytes`, `modified`.

### `inf2 logs bundle [--out <file.zip>]`

Makes a zip for a bug report: the newest session's logs (its folder's name is the date and time it started; it can be older than the problem), `setup.log`, `launcher.log`, `settings.ini`, `mods.ini`, `port-version.txt` and `status.json`. The user name, the home folder and the PC's name are replaced by `<user>`, `<home>` and `<pc>` in all of them. Crash dumps are left out, because they can't be cleaned (`left_out`). From a file over 16 MB only the end is taken. **Nothing is sent.** The player should look through it before giving it to anyone: names of other folders and of programs on the PC stay in it.

| Option | |
|---|---|
| `--out <file.zip>` | Where to write it. Default: a new file in the `play` folder. An existing file is never overwritten. |

`data`: `zip`, `bytes`, `files`, `left_out`.

## Exit codes and errors

The number the process ends with, and `exit_code` in the result. 69 to 85 are the numbers that the Windows setup program and RecompLauncher use too.

| Code | `error` | Meaning |
|---|---|---|
| 0 | | It worked, or there was nothing to do. |
| 2 | `usage`, `unknown-setting`, `bad-value` | The command line is wrong. Nothing was done. |
| 4 | `cpu-too-old` | `play`: this processor can't run the game. |
| 5 | `vulkan-failed` | `play`: the game couldn't start Vulkan on this PC's graphics card. |
| 69 | `setup-running` | Another setup or update is running in this folder. |
| 70 | `port-files-missing` | Files of the port are missing from this folder. |
| 71 | `not-a-game` | No usable copy of inFAMOUS 2 at `--game`: no game folder, another game, incomplete, or still encrypted. `message` says which. |
| 72 | `game-not-supported` | This version of the game is not supported. |
| 73 | `license-not-found` | Not used any more; see 85. |
| 74 | `firmware-missing` | Not used any more; see 79. |
| 75 | `game-update-missing` | The game's update is missing: a PSN copy that is not version 01.03, or a copy with no known update. |
| 76 | `rpcs3-open` | Not used any more. |
| 77 | `pc-not-supported` | This PC can't run the port. |
| 78 | `network-drive` | The port's folder is on a network drive. |
| 79 | `build-failed`, `check-failed` | The build stopped, or a check failed that has no code of its own. Read `message` and `data.log`. |
| 80 | `not-built` | The game isn't built here, or its program is gone. |
| 82 | `play-failed` | The game couldn't be started. |
| 83 | `script-blocked` | Windows did not let the port's script run. |
| 84 | `disc-key-needed` | The disc image is encrypted and needs its disc key. |
| 85 | `license-needed` | The digital (PSN) version needs the player's license. |
| 86 | `game-ended-badly` | `play`: the game ended with an error (a crash, or something ended it). |
| 87 | `game-running` | The game is running from this folder. |
| 88 | `no-logs`, `no-saves`, `unknown-mod` | What the command needs is not there. |
| 89 | `update-failed` | The new version could not be fetched, or this copy can't be updated this way. |
| 90 | `internal-error`, `python-missing` | The command itself could not finish. |

While the game runs, `install`, `update`, `play`, `settings set`, `settings reset`, `mods enable` and `mods disable` end with 87: the running game writes `settings.ini` and `mods.ini` itself, over any change. Everything in them can be changed in the game (F2).

## Windows and Linux

- `check` runs other checks and gives them other names. 72, 78 and 83 only come on Windows.
- On Linux an encrypted `.iso` without a key is found out during the build, not by `check`.
- On Linux inf2 uses `python3` of the system, or the port's own in `tools-cache/python`. With neither, `install` and `update` download the port's own first; the others end with `python-missing`. The variable `PORT_PYTHON` names another one.
- `setup-running` (69) and `data.setup_running`: on Windows inf2 sees another inf2, RecompLauncher's setup step and Setup.exe, but not the install windows that `Setup.cmd`, `Install inFAMOUS 2.cmd` and `inFAMOUS 2.exe` open. On Linux it sees only another inf2, not `setup.sh` or the double-click installer. Don't start two of them in one folder.
- On Windows `play` ends the program DS4Windows when it runs, as the port's own start does: the game would read two controllers. It stays open when HidHide hides the real controller, or with the variable `PS3_KEEP_DS4WINDOWS=1`. Start it again after the game if the player uses it.
- The end of a session's log is added to `play/launcher.log` on Windows only.
- `inf2 play` sets what RecompLauncher sets on Windows: the game then doesn't look for updates itself. Use `status --online` and `update`.
