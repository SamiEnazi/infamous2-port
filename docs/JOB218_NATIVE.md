# Job 218 natively (character animation)

Step 3 of the plan of 2026-11-24 (docs/STEAM_DECK_PERF.md section 6). Agent an1, from 2026-11-25. This page says what
the job does, how much of it runs as native code, the switches, and how each piece is checked. Raw data: work/bench/
NOTES.md, "2026-11-25 Step 3: job 218 natively (agent an1)". Older specs: work/bench/job218-analysis.md (the job, the
blend), job218-fk-spec.md (hierarchy and finalize kernels), job218-decoders-spec.md (the clip sampler).

## 1. What the job does

Job 218 (`jobmod_ab654d30fd90_efe70`) poses one character a job. On the quick street at 800p it runs about 62 times a
frame at about 260 us each: 15.5-16 ms of the job pool's ~55 ms a frame, the biggest job left.

A job has three parts:

1. **The blend tree** (0x4568 -> 0x14D78, recursive, callbacks 0x4B30 / 0x4828). It fetches the tree's nodes, the
   clips' key data and the bone masks from main memory (DMA GETB into a ring in the local store), samples clips into
   pose slots (the clip sampler 0x18EC0) and blends poses (0x145C8 -> 0x16320 for the bones, 0x17280 for the float
   channels). A pose is 48 bytes a bone (rotation, translation, scale) plus float channels and a weight byte a bone.
2. **The node program** (the dispatch loop at 0x56A8, 18 node types): type 3 turns a list of bones into model space
   (0x179C0); types 4, 6-17 are game nodes (look-at, IK-like, pose overrides: 0x6CE0, 0x7220, 0x8608, 0x11330, ...).
3. **Finalize** (node type 0, 0x578C): model pose -> 3x4 matrices (0x17780), times the character's world transform (the
   loop 0x5814), times the inverse bind matrices (0x18B80) = the skinning matrices; PUTs of the skinning matrices
   (params +0x84), 8 extra floats (+0x88), an optional capsule list, and the world matrices expanded to 4x4 (0x4F60,
   +0x80).

Who reads the output (sz3): Edge (job 223, the skinning matrices), job 204's render lists (skinning and world matrices)
and the main PPU thread's game code every frame (world matrices, skinning matrices, extra floats, capsule records). So
every output byte must be the lifted job's, at the same time as today. A pose frozen for good crashed the game.

## 2. Where a job's time goes (edge5d, quick street, 800p; NOTES step 0)

Per job (16 us a job = 1 ms a frame):

| Part | us a job | ms a frame | Native before this round |
|---|---|---|---|
| Blend 0x16320 | 48 | 3.0 | yes (upstream's AVX2 k16320) |
| Hierarchy 0x179C0 | 29 | 1.8 | yes (fk_core) |
| Clip sampler + decoders | 43 | 2.7 | yes (clip_core, c_1B5F0, c_1C510) |
| Quad copy, root loop, matrices | 15 | 0.9 | yes |
| Node program (types 4, 6-17) and their math helpers | 35 | 2.2 | no (lifted) |
| Blend tree control | 22 | 1.4 | no (lifted) |
| Main, handlers, 0x4F60, 0x17280, 0x186A0 | 14 | 0.9 | no (lifted) |
| SPU runtime under the job (DMA, channels, indirect branches) | 51 | 3.2 | -- |

The main thread runs about 6.6 of these jobs a frame itself (1.7 ms of its frame), in its token tests, when the pool
has not started them yet. That is how 218 reaches the frame: a job half as long takes ~0.85 ms off main directly, and a
lighter pool shortens main's waits on jobs 213 and 204 (2.4 ms a frame, the pool 87-93 % busy during them).

## 3. The pieces and their switches

Each switch is read once at start-up, on by default; `=0` gives the behaviour before that piece.

| Piece | Switch | What it does |
|---|---|---|
| 1a | `PS3_NATIVE_ANIM_ZSKIP` | blend 0x16320: a block of eight bones where every bone has a zero weight byte on one side takes that side's records whole; only the weight bytes are computed (b16320_zrun) |
| 1b | `J218_FKRAW` | hierarchy 0x179C0: the first pass in raw x86 float ops under the SPU float mode, the result magnitudes gathered, the flush only where a zero's sign can be seen |
| 1c | `PS3_NATIVE_ANIM_CHAN` | 0x17280, the float-channel blend after each 0x16320, natively (model: the Switch fork's j218_chan, MIT) |
| 2a | `J218_ROOTRAW` | the root loop 0x5814: two matrices a pass on 256-bit registers in raw ops, the magnitudes gathered, the flush at the store |
| 2b | `J218_SLOT` | the pose-slot lookup 0x14450 natively (job218_ctl_native.c), with its tag wait: the same channel operations, stack slots and interrupt state as the lifted code |
| 2c | `PS3_NATIVE_ANIM_4F60` | 0x4F60, the world matrices' 3x4 -> 4x4 expansion, natively |
| 3 | `J218_BLENDNODE` | the blend node 0x145C8 (its three slot lookups, then 0x16320 and 0x17280 natively) natively |
| 4 | `J218_NODE9` | node type 9, the pose overrides 0x6CE0 (job218_node_native.c): two record groups of scale / rotation / translation overrides |
| 5 | `J218_EVAL` | the blend-tree evaluator's loop 0x14E58 .. 0x162A0 as one native chunk, generated from the lifter's own translation (section 5) |
| 6 | `J218_EVALN` | that loop by hand for the node kinds the game uses (0-4; section 6); any other stage goes to the chunk of piece 5 |
| 7 | `J218_CLIPLS` | the clip sampler native's local-store accesses as whole words / quads (byte swaps) instead of byte by byte |
| 8 | `PS3_NATIVE_ANIM_QCOPY` | the quad copy 0x13FC0 as one memcpy when its source and destination quads are apart |
| 9 | `PS3_NATIVE_STATS_BATCH` | native_218.c's counters per thread, added to the shared ones every 256 calls |
| 10 | `PS3_SPU_NATIVE_HASH` | (engine, all jobs) the native rewrites looked up by address in a hash table instead of a scan |

All of them together, against all off in the same build (job replay, x86 instructions a street job): pieces 1-2 -78 k,
3 -11 k, 4 -16 k, 5 -20 k, 6 -42 k, 7 -23 k, 8 -17 k, 9 -1 k, 10 -14 k, of ~780 k. Live numbers: section 7.

## 4. How exactness is checked

- Job replays (tools/jobreplay.sh) with `PS3_JOBREPLAY_FULLPUT=1`: the street and plaza recordings
  native/recordings/j218rec-st-jr and j218rec-pl-jr (400 jobs each), and the valP2 set (work/bench/valP2.sh). A replay
  compares every channel write, every PUT byte and the whole local store at the job's end.
- The check modes in the replays and live: `PS3_NATIVE_ANIM=2` (every native_218.c call on a copy of the local store
  against the lifted function, the whole local store compared), `J218_CHECK=1` (job218_native.c's kernels the same way).
- Float math: the SPU's rules (round toward zero, denormals and -0 are +0, no Inf / NaN: exponent 255 is a normal
  binade) through spu_helpers.h / spu_avx2.h, built with `-ffp-contract=off` (the build's PORT_C_EXTRA) and an empty
  asm barrier on every raw op, so the compiler neither contracts nor folds float math.
- The check modes of this round's control natives: `J218CTL_CHECK=1` (0x14450, 0x145C8) and `J218NODE_CHECK=1`
  (0x6CE0): the native runs on the real local store, its result is kept, a snapshot is put back and the lifted function
  runs; the two results are compared outside the dead stack. (Swapping ctx->ls to a copy does not work here: the
  lifted code addresses the local store through ctx->ls_store.)

## 5. The relift generator (natives/spu/gen/j218_relift.py)

Piece 5 is not written by hand. `j218_relift.py <name> <start> <end> <continuation> <jump tables>` takes one region of
the job's SPU code and emits it as one C function (`<name>_body`, natives/spu/gen/j218_evloop.inc), using the lifter
(engine/tools/spu_lifter.py) for every instruction. Only the way the region is put together changes:

- every branch inside the region is a goto (no chain of fragment tail calls);
- the get-PC interrupt windows (`brsl rN, .+4; ai rN, rN, 8; bi / bihz rN`) become the int_enable store and a
  fall-through (the native declines when an event mask is set, so no interrupt can be due there);
- the jump tables (listed on the command line, read from the code) become if / goto chains over their targets, and
  any other target halts with a message;
- the SPU registers live in C locals (the lifter's reg_localize). They are written back before a call only for r0-r79
  (the callees keep r80-r127; their save slots below the evaluator's stack pointer are declared dead to the job
  replay), and only r0 / r3 are reloaded after a call;
- the two callbacks the game installs (0x4828, 0x4B30) are called directly; any other target goes through
  spu_indirect_branch.

The output is the lifted code's operations in the lifted order, so the job replay checks it like the lift. The same
generator on the float-heavy node kernels (0xDEE8, 0x8608, 0x11330, 0x13218) cost instructions (+7 k a job):
register locals turn off the lifter's speculative float runs. Those kernels need hand ports.

With `entries=14F68,15018` the generator emits `j218ev_at(ctx, at)`: the same body, entered at its start or at one of
those labels, every register loaded from ctx->gpr first. Piece 6 uses that to hand a single stage to the chunk.

## 6. The evaluator by hand (piece 6)

The evaluator (0x14D78) runs a three-stage pipeline over the blend tree's node list (nodes of 8 bytes, the kind in
the first halfword, the data pointer in the second word; a list ends at a kind-0 node). Each pass of its loop does:

- stage A on the newest node (r81, ring slot r92): for a clip leaf (kinds 1, 2), the clip header's GET into the slot's
  buffer inside an interrupt window, and the r97 callback; for a blend node (kind 3), the r103 callback;
- stage B on the node before (r85, slot r93): for a clip leaf, the header's tag wait, the magic "EA05", the key frame
  (the sample time times the clip's rate, by binary search over the clip's key table), the two key halfwords and the
  key data's LS address into the frame, the key data's GET (64-bit address), the r97 callback; for kind 3, r103;
- stage C on the oldest node (r86, slot r94): for a clip leaf, 0x14B58 (kind 2 only), the pose-slot lookup 0x14450,
  the pose slot's own GET (or its flag), the tag waits, the rest-pose copy 0x13FC0, the channel words zeroed, the
  sample's frame and fraction, the clip sampler 0x18EC0, the rig's extra bones, channels and weight bytes, the memmove
  0x1D8E8, the r97 callback; for kind 3 (sub-kinds 0 1 3 5), the blend node 0x145C8, 0x14950, r103; for kind 4, the
  slot lookup and 0x18CA0;
- the rotation: C takes B's node, B takes A's, A the next node in the list; the slots rotate.

A register liveness pass over the loop shows that between the stages only r81 r85 r86 r91-r94 and the evaluator's
constants are live; everything else lives in the local store (the frame's per-slot words at sp+0x30 / 0x40 / 0x50,
the slot lookup's output at sp+0x60). So the hand loop keeps those seven registers in C and can give any one stage to
the generated chunk at that stage's dispatch (0x14E58 / 0x14F68 / 0x15018): another kind or sub-kind, or a stage whose
module asserts (lines 506, 573, 610) or DMA halt checks would fire, which it tests before the stage does anything. The
chunk then runs the rest of that evaluator call. Inside a stage, every channel operation, interrupt window, store and
call is the lifted code's, in its order; the quads passed to callees are computed lane for lane with the lifter's own
helpers (spu_rotqby, spu_selb, spu_fm_lean, ...), and the values only the loop itself uses are plain C scalars.


## 7. Results (the candidate an1z = HEAD fd3b07b, PGO mg11r; NOTES "The end-of-round series")

One sitting, quick street, the Deck preset at 800p, four arms interleaved in a Williams order, 8 rounds (abseq's guest
4:20 fps; every run 1280x800):

| Arm | fps | main ms | RSX ms | pool ms | p99 ms | >33 / >50 a run | GPU busy ms | job 218 |
|---|---|---|---|---|---|---|---|---|
| hd8 (installed) | 52.27 | 17.76 | 14.64 | 65.70 | 30.9 | 3.75 / 1.25 | 11.75 | 262.1 us x 60.4 = 15.82 ms a frame |
| edge5d | 53.50 | 17.44 | 14.49 | 62.12 | 29.2 | 3.25 / 1.00 | 11.71 | 260.8 us x 60.1 = 15.69 ms |
| candidate | 54.86 | 16.85 | 14.51 | 59.67 | 29.9 | 3.38 / 1.00 | 11.69 | 188.7 us x 60.8 = 11.48 ms |
| candidate, step 3 off | 52.81 | 17.67 | 14.56 | 62.98 | 30.2 | 3.12 / 1.00 | 11.74 | 269.3 us x 61.3 = 16.51 ms |

With the rounds as pairs: candidate vs edge5d fps +2.55 % (SE 0.25), main -0.59 ms (SE 0.04), pool -2.45 ms (SE 0.40);
vs hd8 +4.96 % (SE 0.56); vs itself with step 3 off +3.88 % (SE 0.44). Job 218 -27.6 % a job against edge5d (-4.21 ms of
pool CPU a frame). The off arm is slower than edge5d (-1.27 %, SE 0.38): PGO was trained with every switch on, so the off
paths are cold code in this build; the switches are for testing single effects, not a second configuration.

The leave-one-out in one sitting (all on and each switch at 0, 4 rounds of 15 arms) does not resolve single switches
in fps (the all-on arm had two low rounds; SE 0.5-2.3 %), but job 218's time per arm resolves the larger pieces: the
zero-weight shortcut -11.4 us a job, the evaluator by hand -20.1 us, the clip LS accessors -7.5 us, the hash lookup
-3.7 us; the rest within the arm's ~3 us noise (their gains show in the replays and the same-build A/Bs: pieces 1-2
-22 us together, 7-9 -12 us). No switch measured as a cost. The plaza route ends in one of two states, which here
followed the build (edge5d 5 of 6 runs in the slow one, the candidate 5 of 6 in the fast one): within a state +2.6 %
(slow) and +6.7 % (fast), each against a single run of one side. The 1080p 16:10 stress copy is GPU-bound: +0.37 %
(SE 0.49), GPU busy 22.24 / 22.30 ms, main -1.12 ms, pool -3.83 ms.

## 8. Where the remaining ~189 us a job goes

Live profile of the candidate (perf, all threads), the runner's numbers of the same run for the scale, scaled to the
sitting's 188.7 us a job (11.48 ms a frame); the runtime by difference, as in step 0 (section 2):

| Part | us a job | ms a frame | edge5d (step 0) |
|---|---|---|---|
| Blend 0x16320 + float channels 0x17280 | 37 | 2.25 | 48 + part of the lifted |
| Clip sampler + decoders | 41 | 2.51 | 43 |
| Hierarchy (FK) | 25 | 1.53 | 29 |
| Evaluator loop (by hand) | 5 | 0.33 | lifted |
| Slot lookup, blend node, node type 9 | 5 | 0.32 | lifted |
| Matrices 0x17780 / 0x18B80, root loop, 0x4F60 | 7 | 0.42 | 5 + lifted |
| Quad copy | 0.4 | 0.02 | 7 |
| Lifted code (types 16, 8, 10, 4, 14 and their math helpers; the clip-leaf callback, the node dispatch) | 29 | 1.74 | 72 |
| Runtime + runner under it (DMA commands ~4-6 us, calls / returns / dispatch of the lifted code, native entries, the runner's per-job set-up) | 39 | 2.37 | 51 |

The natives are now ~65 % of the job, the lifted code ~15 %, the runtime ~20 %.

The candidate's end-of-round checks (NOTES): the replays with FULLPUT (edge1-strec / -plrec 600 + 600, the valP2 set with
the same pass / fail table as edge5d), GPU mode 2 on the quick street (295,421 segments) and the opening (2,901,446
segments, 994 M vertices: every word equal), job 223's native check on the plaza (2,966,472 segments, 0 differ), and the
opening's first cutscene frames (Cole and Zeke skinned and animated, no spikes or holes).

## 9. What a second round could take

From the same profile (~1.1-1.4 ms of pool CPU a frame per 1 % of all samples), with rough estimates:

- Job 218 again: wider / fused exact natives (FK and the clip decoders work 4 lanes at a time; the blend reads and
  writes every pose once per layer) maybe -15 to -25 us a job; the float node kernels and the control code still
  lifted maybe -10 us; the runtime under it (DMA commands ~5 us, the lifted code's calls and dispatch) a few us. In all
  ~30-40 us a job, ~2-2.5 ms of pool a frame, at high effort (each piece exact on the SPU's float rules).
- Job 220 natively: 7.4 ms a frame (110.6 us x 66.7 jobs), mostly lifted (4.1 % of all samples), one function (0x7470)
  2.5 % alone. A native loop like 218's evaluator could take ~1.5-2 ms a frame from that function, ~3-4 ms for the job.
- M8, the DMA / channel command path of all jobs: ~6.7 % of all samples (spu_wrch_cmd_fast 3.6, spu_wrch 2.1, the
  coherence notify 0.4, ...; ~1.8 M commands a second, ~33 k a frame); a leaner path could take ~2-3 ms of pool a frame.
- The get-PC lifter idiom (STEAM_DECK_PERF.md section 6): spu_indirect_branch is 1.9 % of all samples over all jobs;
  for 218 little is left (its windows now run in natives).
- Main's own code: flat (no PPU function above 0.2 % of all samples); it moves through broad codegen work, or through
  the jobs (this round: -4.2 ms of 218 pool time gave main -0.59 ms).

