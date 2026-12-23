# Cole's Amp aim

A new ability, built step by step. Step 1 (this one): Cole raises the Amp and aims with it, two-handed, held as long
as a button is held. No shot yet.

## Try it

| | |
|---|---|
| Hold to aim | the **G** key, or **R3** on a controller |
| Other key / buttons | `PS3_AMP_AIM_KEY=<key name>` (names as in `[keyboard]` of docs/INPUT.md; `none` = no key), `PS3_AMP_AIM_PAD=<buttons>` (`r3`, `l2+r2`, or a mask `0x0004`; `none`) |
| Always on (tests) | `PS3_AMP_AIM=1` (`0` = never) |
| Tune the pose | `PS3_AMP_AIM_POSE=<file>`; tools/amp_aim_pose.txt has every setting with its default. The game reads the file again within a second of a change. |
| Preset | `PS3_AMP_AIM_PRESET=amp` (default: the Amp in both hands like a rifle), `pistol` (one-handed: right arm out along the aim, wrist straight, left arm the game's), `rifle` (two-handed, stock at the shoulder, left hand on the fore-grip); or `preset = <name>` as the first line of a pose file |
| Which of Cole's joints a prop follows | `PS3_AMP_AIM_FIND=1`: every small rig's job (the Amp has its own 7-joint rig) logs the joint of Cole's its root sits on |
| Check for NaN | `PS3_AMP_AIM_NANCHECK=1`: every value of Cole's pose checked before it leaves the job, a count in the log every 600 of his jobs |

It needs the PC version of the animation job (the default; `PS3_NATIVE_J218=0`, the translated PS3 job, has no aim).
Nothing happens while a menu of the port is open. The log says `[amp-aim] aiming` the first time, and
`[amp-aim] Cole's rig: ...` when the pose first runs.

## How it works

Cole's skeletal animation runs as our own PC code (engine/libs/spurs/native_jobs/job218.c, the game's SPU job 218). After
the game's clips are blended and its rig program has run its first steps, we lay our own pose over his
(native_jobs/job218_aim.h):

1. the chest turned to face along the aim, then twisted (right shoulder back), shared out over the spine;
2. the head the same over the neck;
3. the right fist put before the chest and turned as the pose says, by the game's own two-bone limb step; the Amp
   (the joint the game carries to a hand for a swing) in that fist, pointing along the aim;
4. the left fist on the Amp, further towards its tip, the same way;
5. the fingers closed a little (`hand_curl`, `left_curl`: the knuckle bends least, the middle joints most);
6. after his rig program, the back socket (joint 35) to the same place as the Amp in the fist.

**Alive, not frozen** (native_jobs/job218_aim_live.h; settings at the end of tools/amp_aim_pose.txt):
- the clip's own chest motion stays on the aim: what the game's chest does faster than `motion_smooth` (the run's bob and
  twist, breathing, a landing) is laid on the aim, so the arms and the gun move with the body;
- the gun lags a turn or a step and settles (springs on the aim's direction and the fist's place, capped);
- the stance follows his ground speed: running, the gun goes down to a low ready, the arms give part of the pose back to the
  clip's swing and the chest turns less; the change takes 0.4 s at the least.
**With a gun, the game's own aim**: aiming is the game's (L1 / the right mouse button; G / R3 still work). The gun's
pitch is the aim camera's, read after its step each frame (cheats.cpp hooks 0x00098A00; the game turns Cole to the aim's
yaw itself); the chest takes half of it, the arm the rest. The shot is the game's Bolt with its own targeting and damage,
from the gun's hand. Every power Cole fires while aiming (0x00161C14 / 0x00161DBC) kicks the gun: `recoil_back`,
`recoil_up` (cm), `recoil_deg`, brought back by the lag's springs.
`PS3_AMP_AIM_FIND=1` also logs his speed and stance every 2 s (to set `walk_speed` / `run_speed`).
Without the game: `python tests/amp_aim/motion_test.py --game <game> --modkit <modkit/models>` (stands, runs and turns,
stops: every frame finite, the stance, no jump, settled).

The visible Amp is its own 7-joint rig whose root the game puts on one of Cole's joints: 188 (the carried joint) in a
swing, 35 (7BE7, under the spine helper 34, no skin on it) while it hangs on his back (`PS3_AMP_AIM_FIND=1` shows it: the
root sits exactly on that joint). The game keeps the Amp on 35 while aiming, so step 6 moves 35 into the fist, blended.

It runs right after the forward pass that follows the rig's "hands to a weapon" step. The legs keep the game's animation;
the rig's later steps (feet on the ground, the spine's helper joint, the curves that move the elbow and shoulder helper
joints) run on our pose, so the skin follows it as it follows any clip. Blended in and out over 0.2 s of game time
(native_jobs/amp_aim.c: the blend, the switches, the pose file).

**Cole's rig** is found by its own data, not by an address of one run: 286 joints, 198 animated, and the FNV-1a hash of
its parent table `03727786` (the same in cole_default, cole_gold_amp, cole_reaper; cole_kessler is another rig and gets
no aim). The joints, by the skeleton's name ids (modkit/models on feat/mod-character reads them from the model files):

| | joints |
|---|---|
| spine, turned | 36 (7C81), 37 (7ADB), 38 chest (1F2) |
| neck, turned | 101 (7B05), 102 neck (7CA4), 104 head (7CA5) |
| left arm (from the rig's op 15) | 40 upper arm, 41 forearm, 46 hand, 51 hand end, 68 prop joint (211) |
| right arm | 71, 72, 77, 82, 99 prop joint (20E) |
| the Amp | 188 (215), carried in a swing; 35 (7BE7) the back socket it hangs on; 189 / 190 its grip joints |
| fingers | right 83 / 87 / 91 / 95, thumb 78; left 52 / 56 / 60 / 64, thumb 47 (three joints each) |
| left alone | pelvis 12 and everything below it |

A hand's prop joint has its z along the thumb and its x from the wrist to the knuckles; `hand_thumb` / `hand_bone` say
where those point. The Amp's tip is its own -x (the model's long side), its up +z (`amp_fwd`, `amp_up`).

## Safety

- Off (not held, not blending out): nothing of it runs; the job's output is the same as without it.
- No value that is not a number can leave the job: a pose that comes in with one gets no layer; a layer that makes one
  is taken back whole (the game's pose, exactly). Every number of a pose file is checked for range; a bad one keeps its
  default and the log says which. Quaternions are normalised, the weight is clamped to 0 .. 1.
- No arm stretches: a hand goes no further than `reach` (0.97) of its arm's length.

## Without the game

    python tools/amp_aim_preview.py --modkit <feat/mod-character>/modkit/models [--pose tools/amp_aim_pose.txt]

builds tests/amp_aim/aimtest.c (the same layer code) as a library, lays the pose over Cole's rest pose from your own game
files, checks it (rig found, all finite, legs unmoved, no bone longer or shorter, NaN in and NaN inside both leave the
game's pose) and draws work/amp_aim_preview/pose.png. Use it to tune a pose before a game run.

A Blender pose: Cole's skeleton exports to glTF with the modkit (`inf2models.py export <game> cole_gold_amp out.glb`).
The pose here is a few numbers, not a joint-by-joint clip; reading a pose from a glTF file is a later step.

## In the game

tools/amp_aim.steps: the m08 save, R3 held standing, running, turning, let go, then melee, the Bolt and the camera, with
pictures along the way (a run of tools/fast.ps1; its first lines say how).

## A gun in his hand (weapon mods)

Weapon models stay in `work/train-model/` (never in the repository, the port or a release). The steps, each one
looked at before the next:

1. **Blender prepares the gun** (headless, a Blender that is open is never touched):
   `blender -b --factory-startup --python tools/blender/gun_prep.py -- <models>/alien_glock.glb <models>/gunfit/alien_glock_fit.glb 2200 19 310 0 -230 <models>/gunfit/alien_glock_fit.png`
   joins the meshes, applies the transforms, keeps the base-colour picture (the image wired to Base Color), Decimate
   (collapse: the UVs stay right), the origin on the grip point, the length to size, and draws side / top / front views.
   (The first gun went through a numpy edge collapse of my own: in the game it came out as stripes and spikes. Blender's
   Decimate replaced it; amp_gun_mod.py's own reduction only runs when a model is still too large.)
   A gun of many materials goes through `tools/blender/gun_bake.py` instead (the ray gun's command is its json's `prep`):
   tiny parts dropped, each part its own triangle budget (by area), and every material baked (Cycles, diffuse colour)
   into one picture on new UVs.
2. **The weapon file** (`tools/weapons/<gun>.json`: the prepared .glb, its axes, length, grip, `handle`) and **its pose
   file** (`tools/weapons/<gun>_hand.pose`: preset, `gun = 1`, `gun_hand = 1`, the fist, the holster).
   `python tools/gun_handle.py tools/weapons/<gun>.json --write --pose <pose file>` measures the handle from the mesh
   (its middle, its line, the gun's left, its size, the trigger) into the json's `handle` and the pose file's last lines;
   a `handle` with `"fixed": true` (set by hand, as on the alien pistol, whose handle the slices cannot part from the
   trigger guard) and a json `trigger` are kept.
3. **The fit in Blender before any game run**: `python tools/amp_gun_preview.py tools/weapons/alien_glock.json` runs the
   aim layer without the game (tests/amp_aim/aimtest.c), skins Cole's own mesh (the modkit's export, in
   `work/train-model/gunfit`) with its joints, puts the gun where the game puts it, and has Blender draw the whole body
   and close views of the hand (`work/gun_preview/view_*.png`; `--weight 0`: the holster). Tune the pose file, look again.
   `python tests/amp_aim/hand_test.py tools/weapons/raygun.json --modkit <modkit/models> --game <game>` does the same on
   Cole's own clips (idle, walk, run, Bolt aim and shot, two melee swings), checks every frame (finite, the fingers on
   the handle, the palm against it, the index at the trigger, the gun's top up, no gun inside the hand) and draws
   close-ups, the gameplay camera and one sheet per clip (`work/hand_test/sheet_<clip>.png`).
4. **The mod**: `python tools/amp_gun_mod.py tools/weapons/alien_glock.json work/train-model/gunmods/alien_glock --modkit <modkit/models>`.
5. **The game**: `PS3_GAME_MODS_DIR=work/train-model/gunmods`, `PS3_AMP_AIM_POSE=tools/weapons/alien_glock.pose`,
   route `tools/amp_gun.steps` (the holster, then aiming while the camera goes round him: back, side, front).

| | |
|---|---|
| The slot | The Amp is its own skinned model (7 joints, `cole_*.xpps` model 1); cole_default's has 4 parts, 7 segments, room for about 4,600 vertices (10 bytes a vertex on the GPU side, 20 more in main memory). The gun goes into its two plain parts (shader 5FC6, 4 segments of at most 1,000 vertices); the glow part and the small one get a few triangles of no size. The file does not grow: patches. Every vertex on the Amp's joint 0; the parts' third picture number is the game's (1: 0 draws it black). |
| The picture | The base colour over the Amp's colour texture (7A77, 512x512 DXT1); flat bumps, a plain shine. Checked in the game with an axis marker (tools/weapons/axes_test.json: red bar = aim, green fin = up, blue = left): colours, v direction and axes come out right. |
| In the hand | The aim layer turns the right hand by `hand_thumb` / `hand_bone` (the handle's line, wrist to knuckles) and places it so that `hand_hold` (a point in its prop joint's frame: x to the knuckles, y the palm's side, z the thumb's side) is the gun's grip; the gun's axes follow the aim (-x along it, +z up). The Amp's job puts its joint 0 on the socket (the Amp's own animation keeps it 18 cm back). |
| The fist (`grip_size` set) | The hand fitted to the handle instead (job218_aim_hand.h): the fingers set straight, the gun turned so its handle lies along the knuckle line (`grip_axis`) with its left side on the palm (`grip_side`), its front `grip_reach` cm along the fingers and `palm` cm off the palm, moved along the handle so the trigger is level with the index knuckle (the middle finger stays on it; the little one may hang below a short handle and closes as the middle one). Middle, ring and little finger close joint by joint until each bone touches the handle (a rounded box, 2 cm a side at least; `finger_r` the finger's thickness, `curl_max`); the index takes the knuckle and middle-joint turn that brings it nearest `trigger` without going through the gun; the thumb wraps the other side. The wrist then turns about the forearm (`hand_turn_max`) so the gun's top is up (`hand_up_fwd`: forward as the forearm hangs). |
| Fingers | First set straight as in the bind pose (so the game's clip does not matter), then bent towards the palm, each finger about one hinge (square to its first bone and the palm's side): `hand_curl` (middle, ring, little), `index_curl` (the trigger finger), `thumb_curl`, shared out by `curl_share` (knuckle, middle, last joint). |
| Holster | `gun = 1` (or PS3_AMP_AIM_GUN=1): when not aiming, the back socket (35) goes to `holster_pos` on `holster_joint` (pelvis 12; the right hip, muzzle down, the gun's top forward); aiming blends it from the holster to the fist. |
| Melee | The game swings its Amp on the carried joint 188. With a gun in the model, the Amp's own job (rig 0E405805) shrinks the palette to points (nothing drawn) when its root sits nearer Cole's 188 than the socket. So melee is empty-handed until the Amp comes back in phase 4. |
| Presets | `pistol` (one-handed: the Glock, the ray gun), `rifle` (two-handed, stock at the shoulder: the railgun, carried on the back = the game's own socket, no holster), `amp`. |

The ray gun (257k vertices, 15 materials) is the default pistol: gun_bake.py to 2,200 triangles, one 28 cm picture-baked
model (28, not a real 25: Cole's hand is about a third larger than a real one, and a 25 cm handle left two fingers off it).
Next: the railgun (72k vertices, 9 materials), through gun_bake.py too, with `preset = rifle` and no holster (`gun = 1` with `holster_joint` set to the back:
or leave the gun on the game's back socket, which needs `gun` split into "hide in melee" and "holster").

## Clip mode: an upright aim with the gunmen's motion

With a gun, clip mode gives a third-person-shooter aim: the body upright, the gun turned about the shoulders as he aims
up or down, the elbows down, both hands on a handgun, and the arm motion of the city's gunmen on top (job218_aim_clip.h).
The gunmen's poses themselves are not used: their two-handed pistol aims lean the body 21-23 degrees forward with the hips
back (`python tests/amp_aim/clip_test.py --npc-proof` draws the gunman's own body: his rest pose, a pistol idle and the
rifle aim stand within 2 degrees of upright through the same reconstruction, so the lean is the clips'). Off unless both
are set:

1. **The pack**, made once on your PC from your own game files (never shipped, never in git):
   `python tools/gun_clip_pack.py` -> `work/gun_clips/pack.bin` (`--check` reads one back). It keeps each clip's motion
   only: per frame the chest's turn against joint 1F0 and the right hand's prop joint against the chest, as turns and
   moves from the clip's average. Sets: `pistol` (0x7EECA0; it holds still, so a pistol gets no clip motion), `rifle`
   (aim 0xD6E0F0, walk-aim 0xD6E730, low-ready run 0xBB00A0, low-ready walk 0x66D9A0 and stand 0x10A8080), `pistol_b`.
2. **`PS3_AMP_AIM_CLIPS=<pack>`** and a pose file with **`clips = 1`**, **`clip_set = pistol|rifle|pistol_b`**:
   `tools/weapons/clip_pistol.pose` (the alien pistol in both hands), `tools/weapons/clip_rifle.pose`.
   The pack is read once and checked whole (version, size, checksum, every offset inside the file, every number finite
   and in range, every turn a unit quaternion); a bad one: one log line, no clips.

What changes in clip mode (without it the aim is exactly as before, byte for byte):

| | |
|---|---|
| The chest | takes `clip_spine` of the aim's pitch (0.33), at most `clip_spine_max` degrees (20); the arms the rest. |
| The gun | `hand_fwd` along the aim from between the shoulders, `hand_side` level to the left, `hand_up` square to the aim: the arms turn about the shoulders, so the elbows keep their bend from -60 to +60. With the low ready the aim never goes past 75 degrees. |
| The elbows | turned about the shoulder-to-wrist line until they point at `elbow_pole` / `left_elbow_pole` (forward, left, up of the aim); the hands stay. |
| The lag | the fist's spring follows his speed: a steady walk or run leaves the gun where the pose has it; a start, stop or turn swings it. |
| The motion | the clips' chest and right-hand motion (`clip_motion` 0-2), capped at 5 degrees (chest), 8 degrees and 5 cm (hand); slot by speed and stance (`clip_slot` -1, or 0-4), `clip_rate`. |

Without the game: `python tests/amp_aim/clip_test.py` runs both pose files standing, walking and running at pitch -60, 0
and +60 and checks the look as numbers (upright body, muzzle on the aim, forearms not crossing, elbow angles, hands
together on a pistol, gun height, a rifle's elbow not winged) besides the safety ones (finite, legs and bone lengths, no
jumps, damaged packs refused); pictures 600 pixels a view in `work/gun_clips/clipmode/<set>/sheet.png` (side, side close,
over the right shoulder, front, above).
## Next steps

- Step 2: the aim follows the camera (`aim_yaw` / `aim_pitch` from the camera's direction against Cole's facing, read
  from the game each frame), the chest and the head turning with it, the walk and run kept; only while on foot (not
  gliding, climbing, in a cutscene or a melee swing: Cole's state, docs in work/maps/modding/BOARD.md).
- Phase 3 (weapons-design.md): L1 aim / R1 fire with a gun out; the shot from the muzzle.
- Step 3: the charge-up (an effect at the Amp's tip, the fingers closed on it) and the shot.
