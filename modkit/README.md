# The mod kit

Make a texture mod for inFAMOUS 2 on PC and see your changes in the running game.

You need the port, your own copy of the game set up with it, and
[Python](https://www.python.org/downloads/) 3.8 or newer (nothing else). Any paint program that saves PNG will do.

## Your first mod in five steps

Open a command window in the port's folder (the one with `mods` and `modkit` in it).

1. **Make the mod.**

   ```
   python modkit\modkit.py new "My First Mod"
   ```

   It is now in `mods\My First Mod`, with a test pattern of coloured squares in place of the skin of Cole's arms.

2. **Start the game** and load a save. Cole's arms have the test pattern. (**F2 > Mods** shows the mod and what it does.
   If his arms look as always, he may use another skin there, such as `002a2ec0_512x512_DXT1_m10`, the pale one with dark
   veins: "Change another texture" below.)

3. **Let the kit watch your picture**, while the game runs:

   ```
   python modkit\modkit.py watch "My First Mod"
   ```

4. **Paint.** Open the PNG in `mods\My First Mod\source\cole_default.xpps` and save your changes under the same name.
   The game shows them a few seconds later, without a restart. The game's own picture is in `source\original`,
   if you want to start from that.

5. **Share it.** Write your name in `mods\My First Mod\mod.json`, then:

   ```
   python modkit\modkit.py pack "My First Mod"
   ```

   This checks the mod and makes `mods\My First Mod.zip`. Players install it with **F2 > Mods > Install from a zip**.

## Change another texture

```
python modkit\modkit.py files zeke                                    the game's files with "zeke" in their name
python modkit\modkit.py textures cole_default.xpps                    the textures in one file
python modkit\modkit.py export "My First Mod" cole_default.xpps       all of them as pictures, into source\original
```

Copy the picture you want from `source\original\<file>` to `source\<file>`, keep its name, paint on it and save.
What is in `source\<file>` goes into the mod; `source\original` is only for you.

Good to know:

- Keep the size, or make the picture 2 or 4 times as large: the kit makes it smaller. A mod cannot make a texture
  larger than the game's. (A texture pack can: F2 > Mods > Texture packs.)
- Many pictures are not colours. The blue-violet ones are bumps, the grey and the green-and-pink ones are shine and masks.
- Walls, streets and other things that stand still show a new picture after a second or two.
- If nothing changes in the game, look at the mod's line in F2 > Mods. It says how many places were changed, or what is wrong.
- Colours in DXT textures come in blocks of 4x4 pixels. Single bright pixels next to each other can smear a little.

## Other kinds of mods

Small whole examples are in `modkit\examples`. Copy a folder into `mods` and look at it in F2 > Mods.

| Example | What it shows |
|---|---|
| `scripts\big-landings` | a script that answers an event with a message |
| `scripts\second-wind` | a script with its own settings on the mod's page |
| `textures\striped-sleeves` | one texture of your own, switched on and off at once |
| `options\pick-a-pattern` | a drop-down: one of three patterns for the same texture |

Scripts: `docs\SCRIPTING.md`. Characters and other 3D models: `docs\MODELS.md`. There is no model example, because
a model mod holds parts of the game's file: make one from your own copy with the commands there.

## One mod, several choices

Two mods that change the same things, such as two characters, cannot be on together. `join` makes one mod of them with a
drop-down, so players choose in F2 > Mods:

```
python modkit\modkit.py join "mods\My Heroes" "Hero one=mods\Hero One" "Hero two=mods\Hero Two" --group Character --none Cole --live
```

`--none Cole` adds a choice that changes nothing. The choice whose name comes first in the alphabet is used until the player
picks another one. `--live` switches without a restart; it needs patches that keep every size (textures, `_offset_` patches).

## When something is wrong

```
python modkit\modkit.py check "My First Mod"
```

It names each problem and how to correct it. The rules are the same as the game's. It also takes a zip:
`check "C:\Downloads\Some Mod.zip"`.

If the kit says it cannot find the game's files, name the port's `game` folder (the one with `disc` and `dev_hdd0` in it):
`python modkit\modkit.py --game "D:\inFAMOUS 2\game" ...`

## What is in a mod

```
My First Mod\
  mod.json                                           name, author, version, switches
  files\texture_patches\cole_default.xpps\*.dds      the textures, made by "watch" and "build"
  source\cole_default.xpps\*.png                     your pictures (not packed)
  source\original\cole_default.xpps\*.png            the game's pictures (never packed, never share them)
```

`mod.json`:

| Key | |
|---|---|
| `"game": "inf2"` | needed: the mod is for inFAMOUS 2 |
| `"name"`, `"author"`, `"version"` | shown in F2 > Mods |
| `"image": "picture.png"` | a preview picture for F2 > Mods |
| `"live": true` | the mod goes on and off at once, without a restart. Only for texture patches and `_offset_` patches |
| `"dev": true` | the running game looks at the mod's files once a second and shows your changes. Needs `"live": true`. `pack` takes it out |
| `"scripts": ["scripts/main.lua"]` | Lua scripts of the mod: `docs/SCRIPTING.md` |

You can make the DDS files yourself instead (GIMP, Paint.NET, texconv): put them into `files\texture_patches\<file>` under
the exported name, in the format, size and number of mipmaps the name says. While `"dev"` is on, the game shows those too.

Without the kit: copy `modkit\template` into `mods`, and you have the same test pattern mod by hand.

The whole format (options to pick from, karma levels, patches for other files): `engine/docs/MODS.md`.

## Please

Share only your own work. The pictures in `source\original`, and any other file of the game, are not yours to share.
