# Job 220 natively (the batched ray / segment collision queries)

Step 5 of the plan of 2026-11-24 (docs/STEAM_DECK_PERF.md section 6). Agent cq1, 2026-11-25; commits c21d0fc, 56b0952,
1485e93 on edge-gpu; the candidate work/port/cq1z (PGO mg12r). This page says what the
job does, where its time goes live, the pieces of this round with their switches, and how each is checked. Raw data:
work/bench/NOTES.md, "2026-11-25 Step 5: job 220 natively (agent cq1)". The job's analysis and the verified reference
of 0x7470: work/bench/job220-spec.md, work/bench/emu220/ref7470.py.

## 1. What the job does

Job 220 (`jobmod_cbb4b5c85d75_e59f8`) casts 1-4 segments (rays) a job against the world's collision geometry. On the
quick street at 800p it runs about 67 times a frame at about 110 us each: 7.4 ms of the job pool's ~50 ms a frame.

1. **Phase 1, the broad phase** (0x6BA0): a bounding-volume tree of instances streamed from main memory in node blocks
   (0x65E8 fetches and decodes a block; the next block's GET is issued before the current one is used), child boxes
   against the query box; at the end the callback 0x41B8 fetches each candidate's data and runs the candidate filter
   0x9670 (a small opcode program over the candidate's flags and ids). The accepted instances go to a list.
2. **Phase 2, the narrow phase** (0x8B48 -> 0x7470): per candidate instance its BSP tree, read through two 256-byte
   software-cache windows (node records, planes) filled by synchronous GETs; the segments are clipped into solid
   intervals, the hits sorted per ray (a quicksort) and merged; then 0x8B48 reserves output space with an atomic
   (GETLLAR / PUTLLC on a line the PPU reads), builds 48-byte contact records and PUTs them.

The PPU reads the results through that reservation, so every output byte must be the lifted job's.

## 2. Where a job's time goes live (hd9's code, quick street)

TSC brackets around the job's phases (job220_time.c, `J220_TSC=1`; one run each, per job):

| Part | us a job | Note |
|---|---|---|
| The runner's set-up around main | ~4-5 | |
| Phase 1, 0x6BA0 | 41-45 | node block fetch / wait 0x65E8 10-12 us (~28 calls), callback 0x41B8 18 us, the loop ~14 us |
| Phase 2, 0x8B48 | ~60 | 0x7470 57 us (lifted), the atomic 0x9B40 0.8-1.0 us (no reservation retries), the output ~2 us |
| Off the CPU (wall - CPU of 0x4030) | ~4 % | |

Inside the native 0x7470 (piece 1): GETs 21-27 us (106-108 a call at ~200-250 ns each), compute ~21 us (~4 us in a
replay). The GET sources are in cache (reading each source line first costs 14-17 ns a GET). Inside one GET
(`PS3_SPU_GETSYNC_TSC=1`): the checks and fields 38 TSC cycles, the set-up 73, the copy 75, the overlay note ~330
(piece 3), the tag update 40-65.

The pool as a whole is frontend-bound: IPC 1.47, instruction-fetch stalls 54 % of its cycles, L2-fill waits 21 % (an
event group sampled on cycles; only the pool totals are reliable). The live compute of the native is ~5x its replay
time for every part alike (no single hot spot in its profile).

## 3. The pieces and their switches

Each switch is read once at start-up, on by default; `=0` gives the behaviour before that piece.

| Piece | Switch | What it does |
|---|---|---|
| 1 | `PS3RECOMP_NATIVE_J220` | 0x7470 natively (job220_native.c): the per-node math (0x6140's plane transform + the box test), the per-fragment distances and the split parameter each one speculative float region (one range verdict; a failed region runs again in the per-op exact forms, out of line); frsqest / frest / fi on the one lane used; the local store as whole words / quads; an undo journal for the paths the reference does not model |
| 1b | `J220_LEANGET` | its GETs through the engine's `spu_native_get_sync`: the lifted 0x91B8's context effects on the fast channel paths in one call (else, and with =0, the lifted 0x91B8 runs at the same point) |
| 2 | `J220_FILTER` | the candidate filter 0x9670 natively (job220_filter_native.c, section 6) |
| 3 | `PS3_SPU_OVL_LEAN` | (engine, every job) the overlay note's common case written out (section 5) |

Measurement switches (default off): `J220_TSC=1` (TSC brackets: 0x7470 and its GETs; job220_time.c's phase hooks),
`PS3RECOMP_NATIVE_J220=2` (the lifted 0x7470 run and timed from its native entry), `PS3_SPU_GETSYNC_TSC=1` (the sync
GET's parts, the overlay note's parts). Check modes: `J220_CHECK=1` (0x7470), `PS3_SPU_OVL_LEAN=2` (the overlay note).

## 4. How exactness is checked

- Job replays (tools/jobreplay.sh) with `PS3_JOBREPLAY_FULLPUT=1`: the new recordings native/recordings/j220rec-st
  (quick street) and j220rec-pl (plaza), 500 jobs each, and rec-220-211-208's 100 jobs of 220; also with `J220_SPEC=0`
  (every region in the exact forms). A replay compares every channel write, every PUT byte and the whole local store
  at the job's end. In a replay the GETs go through the lifted 0x91B8 (the sync GET declines while the recorder runs).
- `J220_CHECK=1` live: the native on the real local store (its sync GETs included), its result kept aside, the
  snapshot put back, the lifted 0x7470 run; every LS byte outside the dead stack window [sp-0xB00, sp) and r3 compared.
- `PS3_SPU_OVL_LEAN=2` live: the lean verdict, then the full function anyway; a "no effect" verdict whose full run
  changed the context's resident spans, resident_ovl or ib_gen is counted.

## 5. The overlay note (piece 3)

Every DMA GET calls spu_overlay_note_get: a GET that lands a registered overlay's code makes it resident in that
SPU context. Its fast test (the resident spans' box, ovl_cannot_match's hashes and page bits) lets through every GET
on a local-store page that a fixed-address lift covers. The raw-SPU image 2's lift covers LS 0x80..0x18570, so
nearly every job's GET into low local store went on to the full function: its diagnostics' checks, the slot loop, the
hash test again, a candidate list of every lift source plus the address chain, an insertion sort, ovl_try_source per
candidate and gm_equal's head compare (a copy into a buffer and a bcmp). `PS3_SPU_OVL_LEAN=1` decides the common case
in place: when the GET's address chain and (for 512 bytes or more) its signature chain are empty, the candidates are
the lift sources alone, in table order; each is tried with ovl_try_source's own first tests (the LS overlap, the
length rule, the 16-byte head compare as two 8-byte loads a side). A source whose head differs cannot hit and has no
effect; when all miss so, the GET has no effect, as in the full function. Anything else goes to the full function.

## 6. The candidate filter (piece 2)

0x9670, called by the candidate callback 0x41B8 about 12 times a job, is not float math: it runs a filter program of
32-bit opcodes (0..14; each opcode's operand length from the table at LS 0xA160) over a bit stack in r8 (push a bit,
and / or / not of the top bits; tests of the candidate's flag words, its ids, a range of a halfword, a bit field), and
returns (stack != 0) in r3. Its dispatch is `bi $r3` through the jump table at 0x96DC, so in the lift every opcode
(~18 a call) went back to the drain loop and spu_indirect_branch, then into the handler's fragment and two tail calls.
The native runs the lift's own statements one for one (the same helpers on full quads, so every lane of r3 is the
SPU's) in a C loop; the table's entry is read from the local store as the SPU reads it, and an entry that is not one
of the fifteen handlers makes it decline. It writes no local store and no channel; it declines with an event mask, a
saved interrupt state or a stop request, while the recorder records, and past 4096 opcodes. `J220F_CHECK=1` compares
its r3 with the lifted function's.

## 7. Results of each piece (same build, off vs on, quick street, the Deck preset 800p)

| Piece | Pairs | Job 220 us a job | Pool ms | Main ms | fps |
|---|---|---|---|---|---|
| 1 + 1b (cq1a) | 4 | 108.3 -> 90.9 | -1.15 (SE 0.43) | -0.26 (SE 0.03) | +1.36 % (SE 0.29) |
| 3 (cq1j) | 6 | 94.0 -> 82.2 | -0.87 (SE 0.67) | -0.11 (SE 0.10) | +0.53 % (SE 0.69) |
| 2 (cq1k) | 6 | 81.2 -> 74.9 | -1.27 (SE 0.62) | -0.21 (SE 0.09) | +1.15 % (SE 0.64) |

The fps of such batches is the high end of the noise; the job and pool numbers are the precise ones.

## 7b. The candidate against hd9 (one sitting)

The candidate work/port/cq1z (HEAD 1485e93, PGO mg12r) against hd9 (work/port/an1z, installed) and against itself with
every switch of this round at 0, quick street, the Deck preset at 800p, three arms interleaved in a Williams order, 8
rounds (cq1/way3.sh; every run 1280x800):

| Arm | fps | main ms | RSX ms | pool ms | p99 ms | >33 / >50 a run | GPU busy ms | job 220 |
|---|---|---|---|---|---|---|---|---|
| hd9 | 55.20 | 16.75 | 14.33 | 58.89 | 29.1 | 3.38 / 1.00 | 11.65 | 110.6 us x 66.0 = 7.30 ms a frame |
| candidate | 55.91 | 16.55 | 14.37 | 56.86 | 27.9 | 3.50 / 1.00 | 11.68 | 71.7 us x 66.6 = 4.77 ms |
| candidate, step 5 off | 54.87 | 16.91 | 14.35 | 59.61 | 28.0 | 3.12 / 1.00 | 11.68 | 114.5 us x 62.7 = 7.18 ms |

Rounds as pairs: candidate vs hd9 +1.28 % (SE 0.64), main -0.20 ms (SE 0.11), pool -2.03 ms (SE 0.60); vs its all-off
arm +1.90 % (SE 0.57), main -0.37 ms (SE 0.08); the all-off arm vs hd9 -0.60 % (SE 0.62). Job 220 -35 % a job.

The leave-one-out (all on and each switch at 0, 4 rounds) does not resolve single switches in fps (the all-on arm had
two low rounds); job 220's us a job per arm does: the native 0x7470 -18.5, its sync GETs -4.3, the filter -7.6, the lean
overlay note -19.6. Measured again in the candidate, 6 pairs each against all on: J220_FILTER -0.15 % (SE 0.34; job
220 -5.8 us), PS3_SPU_OVL_LEAN +1.10 % (SE 0.75; job 220 -18.8 us): no switch is a cost. Plaza (6 pairs, each pair in one end state): +0.32 % (SE 0.74) as pairs, job 220 117.3 -> 77.4 us a
job over the route. 1080p 16:10 copy: GPU-bound, -0.12 % (SE 0.39), GPU busy unchanged (22.18 / 22.25 ms), main -0.44 ms.
Exactness of the candidate: FULLPUT replays 1,100 jobs; valP2's table as hd9's; live, every check mode on, 0 differ over
2.55 M calls of 0x7470 (street 1.30 M, plaza 1.25 M) and 0.5 M in the opening, 32.5 M filter calls, 977 M overlay-note
GETs.

## 8. What is left in job 220 (after pieces 1-3, ~75 us a job)

From the profile cq1e-pfc (~21 us a job per 1 % of all samples) and the TSC runs:

- The BVH loop 0x6C64 (~15 us): an affine box transform per child (fm / fma / andc), the node kinds, the callback.
- The node-block fetch 0x65E8 (~5 us) and its decode 0x4B88 (~2 us): double-buffer bookkeeping as quad shuffles, the
  next block's GET, the tag wait.
- The candidate callback 0x41B8 (~4 us of its own code): four GET sites and two tag waits.
- The native 0x7470's compute (~21 us live, ~4 us in a replay: the pool runs ~5x slower than a replay for every part
  alike) and its ~106 GETs at ~200 ns.
- Each GET's runtime path: ~470 TSC cycles in the lean path (set-up 73, copy 75, overlay note ~240 after piece 3,
  tag 45); that is M8's ground, for every job.
