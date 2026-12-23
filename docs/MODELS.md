# 3D models: out of the game, into Blender, and back

**Short answer.** Yes for reshaping: a character or a prop comes out of the player's own copy as a `.glb` with its
materials' names, skeleton and weights, its vertices can be moved, and it goes back as a small mod. **A whole character
of your own works too**: a `.glb`, with or without a skeleton, goes onto Cole's bones and takes his place
(`character`). A shape of your own can also take the place of a static model, a prop or a vehicle (`replace`). New
skeletons, animations and collision do not work.

Tested on the EU v1.04 files. Moved vertices and own characters were also seen in the running game (standing, running,
jumping, melee, shooting), and `replace` on a moving vehicle: shape, place, direction, colours and lighting right from
the front, the side and afar, one five minute run with it in view, two more clean runs (7 minutes) without it seen, no
errors. **Not tested yet: Blender itself** (it was not installed where this was made; the "edited" files were made by a
script that shuffles and splits vertices the way an exporter does).

## Using it

Python 3.8 or newer, nothing else. `<game>` is the folder that holds `dev_hdd0`; it is only read.

```
python modkit/models/inf2models.py list   <game> cole
python modkit/models/inf2models.py info   <game> cole_default
python modkit/models/inf2models.py export <game> cole_default cole.glb --picture cole.png
python modkit/models/inf2models.py import <game> cole_default cole_edited.glb "mods/My Cole" --name "My Cole"
python modkit/models/test_models.py <game> <scratch folder> crashed_chopper cole_default
```

In Blender: File > Import > glTF, move vertices (sculpt, proportional edit; no new vertices, no applied modifiers that
add any), File > Export > glTF with **Data > Mesh > Attributes** ticked. The two attributes `_INF2_PART` and `_INF2_VTX`
tell the importer which vertex is which, so order, names, splitting and joining don't matter. `.obj` works too, as
long as the program keeps the order of the vertices and the object names; it has no skeleton.

- Move the joined parts together: a shirt edge and the arm in it are separate vertices at the same place.
- Change the mesh itself, not the armature's pose: a pose, the skeleton and the weights are not imported.
- Normals and tangents turn with the surface by themselves (`--keep-normals` leaves them).
- The mod is a set of small patches (`files/xpps_patches/<file>.xpps/file_<i>_..._offset_....bin`, see
  `engine/docs/MODS.md`), so it merges with texture mods of the same file. With `"live": true` in its
  `mod.json` it goes on and off at once (`engine/docs/MODS.md`, "Live models"); without it, it needs a restart.
- Exports, pictures, `--xpps` files and patches contain the game's content. Keep exports to yourself.

## Your own character in Cole's place

```
python modkit/models/inf2models.py character <game> own.glb fit.json "mods/My Hero" --name "My Hero"
python modkit/models/test_character.py <game>
```

The file needs triangles, texture coordinates and its pictures inside (PNG). At most about 2,000 vertices and 3,000
triangles (two segments; the old buffers are used again, so the game's file does not grow), 16 materials. Pictures go
side by side into one 512 or 1024 texture, with flat bumps and little shine. Use only models you may use; a mod made
from somebody else's model is not yours to share.

`fit.json` says where the body's joints are in your file:

| key | |
|---|---|
| `up`, `front` | the file's axes: `"y"`, `"z"` (glTF's usual), `"-x"` .. |
| `points` | `pelvis spine chest neck head top`, and with `_l` / `_r` `shoulder elbow wrist hand hip knee ankle toe`: each `[front, left, up]` in the file's units, or the name of a joint in the file. Left and right are the character's. One side given: the other is mirrored |
| `scale` | centimetres per unit (Cole is 167 tall). Without it: the hips come to Cole's height |
| `joints` | a file with its own skeleton: `{"its joint": "our bone"}` keeps its weights for vertices held only by the joints named here |
| `parts` | `{"mesh name": ["hand_r"]}`: a separate thing held by one bone (a tool in the hand) |
| `behind` | `[{"line": [[up, front], ..], "bones": ["pelvis", "spine", "chest"]}]`: everything behind this line down the back (a cape) hangs on these bones only |
| `boxes` | `[{"z": [1.69, 3], "bones": ["head"]}]`: connected pieces wholly inside the box (hair, a helmet) |
| `rigid` | bones that keep the file's direction, usually `["foot_l", "foot_r"]` |
| `torso_radius`, `arm_radius`, `bend`, `soften` | cm, cm, cm, rounds: where the arm ends and the chest begins, how long a joint bends, how soft the shoulder is |
| `two_sided`, `shine` | mesh names drawn from both sides; 0 to 255 |

Bones: `pelvis spine chest neck head`, with `_l` / `_r`: `clav arm fore hand thigh shin foot toe`.

How it goes: node and skin transforms are applied, every vertex gets the nearest body region (the surface's connections
clean it up, left and right never mix), then at most 4 bones along that region; the file's pose is turned bone by bone
into Cole's rest pose, each bone stretched to Cole's length; the mesh becomes Edge segments in the buffers of the parts
it replaces, drawn in the place of the trousers (always shown); Cole's other parts shrink to a point. Cole's Amp and
the effects stay.

Every look of Cole is its own file (`cole_default`, `cole_gold_amp`, `cole_reaper`, ..): without `--files` all nine are
changed. Two character mods change the same files, so one can be on at a time; `modkit.py join` makes one mod of them, with a
drop-down to choose the character in F2 > Mods.

Limits: hands are one piece, the face does not move, capes and hair do not swing.

## Another shape in its place

```
python modkit/models/inf2models.py info    <game> <file>                      the models and their numbers
python modkit/models/inf2models.py replace <game> <file> mine.glb "mods/Mine" --model 12 --also 13 14 --turn 90 --fit width --picture mine.png
```

Your `.glb` (or `.gltf`) with one colour picture (PNG) becomes the model. All its objects are joined; one material is
carried over, opaque. `--also` names the models that go with it and must disappear (the wheels of a vehicle are models of
their own). `--turn` and `--fit width|length|height|inside|none` or `--scale` place it: in the middle of the old box, on
its lowest point. The game's vehicles look along +X.

How it fits without growing the file:

- **Room**: the vertex and index streams that no other part of the file names. Their bytes are free once the old shape is
  gone. The new shape is cut into as many pieces as the free ranges ask for, each in one of the model's own opaque parts
  (an ordinary vehicle has room for some thousands of vertices). Too little room: it says how many fit, and writes nothing.
- **Old parts**: their own ones draw one triangle without a size; ones shared with other models are left alone, only this
  model's list points elsewhere: to a hidden part of the same kind, or, with none, the part is shrunk to a thousandth
  through its own matrices. What can't be hidden either way stays visible and it says so. Parts of the second set (draw
  flag 0x8000: what a mission hangs on the model) that are drawn in several places stay; `--all` hides them too.
- **Material**: a plain opaque one of the model itself. The game files every place in a model's list under a drawing pass,
  and the job that draws a pass reads each material and vertex there by the pass's layout, whatever the part says (seen
  in the game: right places, wrong normals and texture coordinates, with the part, the material and the vertex bytes in
  memory all as written). Where the game keeps that filing is not found. So the new shape only goes into parts whose old
  material has the same shader, variant (material object +0x1C), number of textures, flags and bytes a vertex.
- **What it refuses**: at the end every place in every model of the file is compared with the game's own file by those
  five. One that differs: nothing is written, and it names the model, the part, what the game expects and what it found.
  An early build without this check gave wrong pictures, and one of its four runs stopped (job 204, "the job did not
  return", declines OP4 and OP5: a material's texture number above 6 and a zero where a size belongs). Since the check:
  none in 12 minutes, and none in 7 minutes without a mod. That the mixed materials were the cause fits, but it was not
  proven by catching the job's input.
- **One folder per build**: do not copy a new build over an old one; patches left from the old one mix with it and the
  model explodes. `replace` itself refuses a folder that already holds a mod.
- **Picture**: into a texture that only this model uses, the largest that few other files name; it tells you which other
  files show it too. A DXT5 texture becomes DXT1 with twice the pixels in the same bytes. `--texture <id>` picks another,
  `--no-texture` leaves the old one. It needs the kit's `modkit.py` (`--kit <folder>` if it is not the folder above).
- **Not changed**: collision, lights, sounds, people on it, and other copies of the model in other files (a wreck, a
  mission's own).

## What is proven

| Check | Result |
|---|---|
| Every mesh part of every `.xpps` (`inf2models.py check`) | 123,143 parts, 14.5 million vertices: every index in range, every position encodes back to the game's bytes |
| Each part's decoded shape against the box the game stores for it | all but 24 of 123,143 within 0.6 units or 0.2%; those are 12 flat shapes whose box the game padded by 0.5 and 12 large ones on a coarse grid (off by up to about 4 units in 2,000). For position-only helper shapes the box also helped to choose the layout, so there it proves less |
| Pictures from the decoded data (positions, indices, normals) | Cole and the crashed helicopter are whole and correctly lit |
| Skeleton and weights | joints lie inside the limbs; bending knee, elbow and head joints through the exported weights bends the mesh there |
| Export, import unchanged | 10 of 10 files (characters, props, a city tile): nothing to write, the file is byte for byte the game's |
| Export, grow the top by 25%, shuffle and split vertices, import | every moved vertex within half a step of the game's own number grid |
| The mod's patches over the original | the same bytes as the edited file; the file's size does not change |

The patches were laid over the file by a Python copy of the loader's rule, not by the port's loader itself.

## Where a model lives

`.xpps` = PACK container (header, chunks, packed files, link tables; `inf2pack.py`, `ppu_fs_xmerge.h`). Chunk `0xFF00`
goes to main memory, `0xFF01` to graphics memory (textures, then vertex and index streams), `0xFF02` is the link tables.
The link tables name every pointer: kind 0 = main memory, 1 = texture data, 2 = vertex/index streams. Finding meshes
starts from the kind-2 pointers. Numbers are big-endian; one unit is about a centimetre, Z is up.

**Model** (found by its lists; offsets from the model object)

| at | |
|---|---|
| +0xA0 | draws: pointer, count. 8 bytes each: u16 flags, u16 matrix number, u16 record number (low 14 bits), sort key |
| +0xA8 | matrices: pointer, count. 3 rows of 4 floats |
| +0xB0 | mesh records: pointer, count |
| +0x108 | byte: the grid of skinned parts, step = 2^(b-16) units (10 = 1/64; 11 and 13 occur) |

**Static record, 0x50 bytes** (props, city; drawn as it is, no SPU work on the vertices)

| at | |
|---|---|
| +0x00 | material id |
| +0x04 | u16 triangles, u16 flags |
| +0x08 | material object (+0x10 id, +0x14 shader id, +0x24/+0x28 texture list: 28 bytes each, the id first) |
| +0x10, +0x1C | box, lowest and highest corner (before offset and scale) |
| +0x28, +0x34 | offset (3 floats), scale: place = number / 32767 x scale + offset |
| +0x38, +0x3C, +0x40 | vertex streams: positions; everything else; unused (-1) |
| +0x44 | indices, u16 triangle list |
| +0x48, +0x4C | vertices; position format (1 = 3 x s16, 0 = the shader's layout says: 3 floats or 3 halves) |

The second stream's layout belongs to the shader. The tool reads the layouts from the player's `all_shaders.xpps`
(entries `n, stride, n, 0..` then 8 bytes per attribute: offset, type, count, .., attribute number). Usual: normal and
tangent 11-11-10, texture coordinates as 3 halves, colour 4 x u8; strides 10, 12, 14, 18.

**Skinned record, 0x40 bytes** (characters, weapons): the same start, box in real units, then +0x38 segment list, +0x3C
count. This is Sony's Edge Geometry: the SPU job 223 unpacks each segment every frame, so the question "does that
apply" has the answer yes, for characters and not for props.

**Segment, 0x50 bytes**, at most 1024 vertices

| at | |
|---|---|
| +0x01 | command room in 16-byte units: grows with the number of index batches |
| +0x06 | index kind, skin kind (3 = packed indices; 3 = weights, 0 = none) |
| +0x08 | u16 vertices, u16 indices |
| +0x10 | packed indices (header, "new or old vertex" bits, 2-bit triangle codes, delta-coded numbers) |
| | the list's header: u16 explicit numbers, u16 bias, u16 flag bytes, u8 bits a number, 0. No explicit numbers must mean 0 bits: with 1 bit the job never returns and the game stops. It is unpacked in place: 16-aligned start of the numbers + 2 bytes a number + 48 must stay below 6 bytes a triangle |
| +0x14 | 9 bytes a vertex: 3 x u16 position, 3 bytes normal (two 10-bit components, the axis of the third, signs) |
| +0x18 | 3 bytes a vertex: tangent, same packing |
| +0x1C | graphics memory stream: texture coordinates, colour (the shader's layout) |
| +0x20 | 8 bytes a vertex: four (weight, matrix number) pairs |
| +0x24.. | u16 sizes of those; +0x32/+0x34 and +0x36/+0x38: the two runs of joints (byte offset and size, 48 bytes a joint) |
| +0x3C | 3 x s32: zero point. Place = (u16 + zero point) x step |

**Skeleton**: an Edge animation block (`ES03`) with the game's header 0x30 bytes before it: u16 all joints, u16 skinned
joints, +0x24 inverse bind matrices. Parents come from its (joint, parent) pairs. Cole: 286 joints, 198 of them skinned.
Names are ids only. Some inverse matrices carry scale and shear (the body shape); the glTF joints keep place and direction.

**LODs**: the files looked at hold one full model each; Cole's has no second, coarser set. The meaning of the draw flags
(`0x8000` marks a second set on the Beast and on Cole's amp) is a guess. Position-only parts are invisible helper
shapes (`--helpers` exports them). City tiles: most parts (660 of 736 in `d13`) belong to no such model
list; they decode, but the tool does not group or export them yet.

## What is hard, and what it would take

Effort is in working days for someone who knows this file; the estimates are guesses.

| Want | Verdict | Effort |
|---|---|---|
| Move vertices (body shape, face, longer blade) | works offline; needs one look in the game | done, + half a day |
| See the game's textures on the model in Blender | the ids and addresses are in the file already; needs DXT to PNG and "which one is the colour" | 1 day |
| Change texture coordinates, vertex colours, weights at the same count | same streams, fixed sizes; only the import side is missing | 1 day |
| Fewer vertices or hiding a part | triangles collapsed or counts lowered in place; no file growth | 1 day |
| **New static shape** (other vertex count) | done inside the model's own room (`replace`). Larger: new streams can go at the end of the `0xFF01` chunk: nothing behind them is pointed to, so only the record's three pointers, two counts, box and scale change. The port's loader already takes a replaced, larger packed file. At most 65,535 vertices and triangles a part | growing the file: 2 days |
| **New skinned shape**, up to the size of the parts it replaces | `character` above: in the old buffers, packed indices, at most 1024 vertices a segment, two runs of joints | done |
| New skinned shape larger than that | the new main-memory data moves the chunks behind it, so every pointer past it shifts (`ppu_fs_xmerge.h` has that code; Python would need it) | about a week |
| Swap one character for another | both files whole; needs the same skeleton or the animations break. Not tried | 2 days to learn if it holds |
| New or changed skeleton | animations, physics and code refer to joints by number and id | not worth it |
| Animations | Edge animation clips, packed; not looked at beyond the skeleton | weeks, unknown |
| Collision | separate data; not looked at. A reshaped prop keeps its old collision | unknown |
| Memory limits | big shared files (`i2.core`) have chunks of one fixed size, so growth there will hit a budget; character files vary in size. Unknown until tried | part of the game test |

## Next

1. Own characters: fingers on Cole's finger bones, the jaw on his jaw bone, other people of the game than Cole.
2. One pass through real Blender: import, sculpt, export with attributes, `import`.
3. Textures on the exported model.
4. `replace` for models that need a larger file.
