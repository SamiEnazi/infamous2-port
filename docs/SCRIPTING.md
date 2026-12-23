# Scripts in mods (API version 1)

A mod can hold small scripts, text files in Lua 5.4, that react to what happens in the game and change a few things about
Cole. This page is for mod authors first; how it works inside is at the end.

Status: works, with Lua 5.4.9. Two example mods and a test mod ran in the game (2026-12-14); the limits are tested by
about 60 small bad scripts without it.

## A first script

```
mods/My mod/mod.json           {"game": "inf2", "name": "My mod", "author": "me", "version": "1.0",
                                "scripts": ["scripts/main.lua"]}
mods/My mod/scripts/main.lua   your script
```

```lua
game.on("landed", function(e)
  if e.height > 2000 then
    game.message("That was " .. e.height // 100 .. " metres!")
  end
end)
```

- The file runs once, as soon as Cole is in the world. It says with `game.on(event, function)` what it wants to hear about.
- Turn the mod on or off in F2 > Mods: its scripts start and stop at once, no restart (a mod that also changes game files
  needs the restart for those).
- While you write it, put `"dev": true` in `mod.json`: save the file, and a second later the game runs the new one.
- `print(...)` and `game.log(text)` write a line `[script] My mod: ...` into the game's log.
- Two whole examples: `modkit/examples/scripts/second-wind` and `big-landings`. Copy one of the folders into `mods`.

## Events

`game.on(name, function(e) ... end)`. `e` is a table with the fields below. You can register more than one function for an event.
"Tested": seen in a running game with the right values. "Code only": the place in the game is known and read,
but the event did not happen in a test yet.

| Event | Fields | When | Status |
|---|---|---|---|
| `tick` | a number `dt`, not a table | every frame while Cole is in the world; `dt` = real seconds since the last one, at most 0.1 | tested |
| `spawned` | `respawn` | your script starts (`false`), another game was loaded (`false`), or Cole is back after a death (`true`) | tested (another game loaded: not) |
| `died` |  | Cole died | tested (deep water) |
| `damaged` | `amount`, `health` (what is left) | Cole lost health; steady damage (water, fire) comes ten times a second | tested |
| `healed` | `amount`, `health` | Cole got health; gathered, twice a second at most | tested |
| `hit` | `amount`, `health` (theirs), `melee`, `civilian` | Cole hurt a person | tested |
| `defeated` | `by_player`, `civilian`, `kind` | someone went down: dead, wounded, frozen or tied. The same person can come again after they got up. `kind` is the game's character number (docs/GAME_MAP.md) | tested (civilians) |
| `jumped` |  | Cole jumps off something | tested |
| `landed` | `air_time` (s), `height` (from the highest point), `speed` | Cole stands on something again: ground, roof, ledge, car | tested |
| `power_used` | `power` | a power fired, its number (1 = the bolt) | tested (bolts) |
| `energy_spent` | `amount`, `energy` | energy went down; ten times a second at most | tested |
| `karma_changed` | `old`, `new` | + is hero, - is infamous | tested |
| `xp_changed` | `old`, `new` | the XP he can spend | tested |
| `power_changed` | `power`, `owned` | a power was given or taken | tested |
| `mission_started` | `retry` |  | code only |
| `mission_finished` |  |  | code only |
| `mission_failed` | `abandoned` |  | code only |
| `checkpoint` |  | a mission's checkpoint was reached | code only |
| `pickup` | `kind` | something was picked up | code only |

Good to know:
- A script hears about an event one frame after it happened at the latest, never in the middle of it: you cannot stop a hit, only
  answer it.
- Changes a script makes cause events too (`player.set_health` can cause `healed`), in the next frame.
- Nothing runs while the game is paused or loading, or during the port's benchmark. What happens there is not told later.
- Count time with `dt` or `game.time()`, never in frames: one PC draws 30 a second, another 300. Both are real time, also
  while the game runs in slow motion. Far people and cars are updated less often than Cole; `tick` still comes every frame.

## Functions

| Function | Gives back | Notes | Status |
|---|---|---|---|
| `player.health()` | health, the most he can have |  | tested |
| `player.set_health(n)` | true / false, reason | from 1 to the most; a script cannot kill Cole | tested |
| `player.energy()` | energy, the most |  | tested |
| `player.set_energy(n)` | true |  | tested |
| `player.position()` | x, y, z, facing |  | tested |
| `player.set_position(x, y, z [, facing])` | true / false, reason | refused while Cole climbs, is down or in a scripted moment. Over 100 m away he is held for 4 s if the ground is not there yet | tested (near by) |
| `player.velocity()` | x, y, z | units a second; read only | tested |
| `player.on_ground()` | true / false |  | tested |
| `player.karma()` | karma, the rank's name | -3200 to 3200 | tested |
| `player.add_karma(n)` | the new karma | as the game does it: may show the rank screen | tested |
| `player.xp()` | XP to spend, XP earned |  | tested |
| `player.add_xp(n)` | the new XP | whole number; also less than 0 | tested |
| `player.has_power(id)` | true / false | numbers: docs/GAME_MAP.md | tested |
| `player.set_power(id, on)` | true / false, reason | the game takes a given power back at its next story step or load; the Pincer Bolt is left to its mission | tested |
| `pad.held(button)` | true / false | "up" "down" "left" "right" "cross" "circle" "square" "triangle" "l1" "l2" "l3" "r1" "r2" "r3" | tested |
| `game.on(event, function)` |  |  | tested |
| `game.time()` | seconds | played since the start of the game, without pauses | tested |
| `game.message(text [, seconds])` | true, or false if it came too soon | the port's own line at the bottom right; 1 to 10 s, 123 characters | tested |
| `game.option(id)` | true / false / nil | your mod's settings, below | tested without the game |
| `game.in_mission()` | true / false |  | code only: read, but no mission was played |
| `game.log(text)` |  |  | tested |

- Units: lengths are the game's own, about 1 cm (100 = 1 metre); z is up; angles are degrees.
- A function that the game can refuse gives `true`, or `false` and the reason as text.
- A wrong argument (text for a number, nothing at all, not a number) is an error in your script, with the line.
- Numbers that are too large are cut to what the game allows (health above the most = full).
- **XP, karma and powers are real: the game writes them into the save** the next time it saves.

### Your mod's own settings

The options of `modular.json` (the rows on your mod's page in F2 > Mods) are your script's settings. Give an option an empty
`"paths"` list and read it with `game.option("its id")`: `true`, `false`, or `nil` if there is no such option. A change in the menu
is there at once.

## Rules

- What Lua offers: the basic functions, `string`, `table`, `math`, `utf8`, `coroutine`. Not
  there: files, programs, the network, the clock, `require`, `load`, `debug`, compiled Lua.
- A script that fails is switched off, and only that script. A message on the screen, the mod's row in F2 > Mods and the log say why:
  `scripts/main.lua:12: player.set_health: argument 1 must be a number`. Turn the mod off and on to try again.
- The same happens to a script that takes too long (an endless loop: about half a million steps in one event, five million
  when the file runs) or takes more than 16 MB of memory.
- A script that takes more than 8 thousandths of a second in every frame, for about 600 frames in a row, is switched off too:
  it would halve the frame rate. Do heavy work once and keep the result.
- At most 2 messages a second, 20 log lines a second and 32 calls a frame that make the game do something.
- A script file is at most 1 MB of text. At most 32 scripts run at once, of all mods together; the row of a mod that found no
  room says so.

## Not in version 1

- Pushing Cole (`set_velocity`): the game's own function did nothing while he stood on the ground.
- Killing Cole: putting his health to 0 leaves him standing, not dead.
- Enemies and other people: making them, moving them, changing them.
- Which mission runs, its name and its goals.
- Keeping numbers between two starts of the game, and number settings in the menu.

---

# Inside

| File | What it is |
|---|---|
| `engine/libs/game/inf2_script.h` | the three sides and the plain C tables between them |
| `engine/libs/game/inf2_script.c` | the host: event queue, argument checks, limits, loading, switching off |
| `engine/libs/game/inf2_script_lua.c` | Lua 5.4: the binding and the sandbox |
| `engine/libs/game/inf2_script_test.c` | the self-test |
| `cheats/cheats.cpp`, section `[script]` | the game's side: reads, writes and hooks |

**When scripts run.** In `inf2_script_tick()`, on the game's main thread, from the hook on Cole's own update (0x001578F8) after the game's
code for it: nothing of Cole is half done and the game's functions can be called (the cheats do it there too). Hooks never run
a script; they put an event in a queue of 128. The queue is taken once a tick; what the scripts cause goes to the next one, so two scripts
cannot chase each other inside a frame.

**Where events come from.** Mostly the game's event bus, `RaiseEvent` 0x0030A038 (docs/GAME_MAP.md), one hook for all of them. Cole's health:
`SetHealth` 0x00363904. Hits: `TakeDamage` 0x00364044. Karma, XP, powers, energy and the ground are compared once a tick.
After a death the game makes a new Cole object: that is `spawned` with `respawn`.

**Cost.** Each hook is set only while a running script listens to an event that needs it. With no script on, a frame costs one call and two
compares. The bus's slot is shared with the port's world clock (`inf2_worldclock.c`): the script hook goes on top of the
clock's, calls it, and is taken off again when no script needs events (`bus_hook_update`).

**Loading.** `ps3_game_mods_scripts_gen()` changes when the list of scripts does; then a thread that lives for that one job reads and compiles the files, and the main
thread takes the finished list. A script whose text did not change goes on running.

**The sandbox.** One `lua_State` per file.
- `loslib.c`, `liolib.c`, `loadlib.c`, `ldblib.c` and `linit.c` are not compiled.
- Steps are counted by Lua's count hook, with the thread's processor time as a second net (0.25 s; a stall of the PC does not
  count). A coroutine takes the hook over from the state that
  makes it. Once over the limit every further step raises, so `pcall` cannot hold a runaway script.
- Lua runs some code with the hook off, where a loop could not be stopped. Finalisers: `setmetatable` refuses `__gc`. The handler
  of `xpcall`: ours runs it after the failed call is gone. `__close` in a coroutine that died in the hook: the hook is put on again.
- The loops inside Lua's C library that run no steps are counted as well (patterns, `table.*`); `string.rep` is our own.
- Memory goes through our allocator: 16 MB a script, 64 MB handed out in one call.
- Only text is loaded: the first byte is checked, and Lua is told the same.
- A script gets numbers, text and true/false, never an address of the game.

**An error** comes back as one line of text from `lua_pcall`; `fail()` reports it, closes that script's state and leaves the others alone. No game
function is on the stack between the two.

**Test switches** (not for players): `PS3_SCRIPT_SELFTEST=1` the self-test (use a copy of a save), `PS3_SCRIPT_LOG=1` every event in the
log, `PS3_SCRIPT_PROBE=1` the raw bus, pad and ground words, `PS3_SCRIPT_FILES=<a.lua;b.lua>` files without a mod, `PS3_SCRIPT=0` no
scripts at all.

**Tests.** `python -I tests/script_host/run.py` (`--asan` with the address sanitizer): the real host and Lua with a made-up Cole,
no game. In the game: `PS3_SCRIPT_SELFTEST=1`.

**Lua's source** is in `engine/third_party/lua/src`, unmodified (version and sha256 in LICENSE there). `inf2_script_lua.c` includes
the files it needs; no build file knows them. Without the folder the port builds too, and says that it cannot run scripts. A newer
5.4: replace the files, touch `inf2_script_lua.c`, run the tests.

## What is missing

- The events marked "code only" need a run through a mission.
- Not looked at in the game yet: a script mod's rows in F2 > Mods, `game.option` changed there, a script mod turned off and on there,
  and `second-wind` at work (it starts in the game; what it does is tested in `tests/script_host` only).
- The frame time with several heavy script mods on was not measured in the game.
- Linux: the code has its branches for it; nothing was built or run there.
