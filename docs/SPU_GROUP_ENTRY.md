# Entering a merged group in its middle (SPU_LIFT_GROUP_ENTRY)

Step 7 of the Steam Deck plan (agent cp1, 2026-11-29; docs/STEAM_DECK_PERF.md section 6, NOTES.md "2026-11-29 Step 7").
A lifter change with a run-time switch; it touches every lifted SPU image (the job modules and the raw SPU images).

## 1. The problem: execution falls out of the merged groups

The SPU lifter (engine/tools/spu_lifter.py) starts a function at every branch target, so a real SPU function arrives as
basic-block-sized chunks. `--merge-chunks` (on since 2026-11-08) also lifts each run of contiguous chunks as one group
function, in which branches between the chunks are gotos, and `--const-bi` / `SPU_LIFT_GETPC_BI` turn the interrupt
windows' constant-target `bi` (`ila $rN, next; bid / bie $rN`, around every MFC command sequence and tag wait) into
guarded gotos inside the group.

Every chunk is still lifted on its own as well, and the lookup table registers the single-chunk function at the chunk's
address; the group function exists only for the group's first chunk. So when execution enters a group anywhere but at
its start -- an indirect branch the drain loop dispatches (a const-bi guard that failed, an interrupt return, a window
whose target lies outside the group), a branch from another function, a fall-through -- it runs the single-chunk
functions from there: every chunk boundary a tail call, and every interrupt window an indirect branch through the drain
loop and spu_indirect_branch, until a branch reaches the next group start. A loop inside one group never reaches one.

Job 213 (the 218 manager's token jobs main waits for, NOTES 0c) shows it most: 174 indirect branches a job
(spu_indirect_branch counted by job and target, PS3_CP1_IBSTAT=1 in a CP1_DIAG build). Its hottest targets are the
tag-wait loop `ila; bid; wrch MFC_WrTagMask / WrTagUpdate; rdch MFC_RdTagStat; ila; bie; ceq; brz` and the DMA windows
after it (0x6408 / 0x6420 / 0x6820 / 0x6848: 13.8 a job each; eight more at 11.9): labels of a merged group whose windows
are gotos there, run as single-chunk functions. Statically, 82 of the 84 unguarded `bi` sites of 213's lift are in such
single-chunk copies. In all, ~84 k indirect branches a frame on the quick street (204 25 k, 213 23 k, raw SPU threads
19 k, 218 4.7 k, 212 3.5 k, 220 2.9 k).

## 2. The change

`SPU_LIFT_GROUP_ENTRY=1` (lift time; tools/rebuild_win.py sets it for the job and SPU image lifts, `=0` = the old lift
byte for byte, checked on job 213):

- the group function of a group with entries gets, as its first statement,
  `if (ctx->grp_entry) { e = grp_entry; grp_entry = 0; switch (e) { case <chunk>: goto loc_<chunk>; ... } }`;
- the single-chunk function of a chunk inside a group first does
  `if (g_spu_group_entry > 0) { ctx->grp_entry = <chunk>; tail call <group function>; }` and otherwise runs its own
  body as before.

`ctx->grp_entry` (a new last field of spu_context, 0 after spu_context_init) is nonzero only between the chunk function
and the group function's first statement, which clears it. `g_spu_group_entry` (PS3_SPU_GROUP_ENTRY, default 1, read
once at start-up, a module-shared variable like g_spu_const_bi): `=0` makes the chunk functions run their own bodies,
the behaviour before, without a re-lift.

Why it is exact: from the label on, the group function runs the same instructions the chunk functions would run, in
the same order; what differs is only how control passes between chunks (a goto instead of a tail call or an indirect
branch). The register file is in ctx->gpr at every label (the lifter's dead-store and speculative-float rewrites work
on straight runs that end at labels), and a window's guarded goto is taken only when the drain loop would do nothing
but dispatch to that same address (SPU_CONST_BI_OK). Two limits, both from measurements (section 4): only a chunk that is a label of the group function already (a
branch or a const-bi window inside the group targets it) gets an entry, so the group's code gets no new label (a label
ends the lifter's dead-store and speculative-float runs: a first build that labelled every chunk start made the group
code itself slower); and a group that holds a native rewrite's entry gets no entries at all (entered before that chunk,
the group would run its lifted code inline instead of the native: job 218's root loop 0x5814 and evaluator loop
0x14E58 are such mid-group natives). Not with --trace or --relocatable lifts. Job 213: 600 entries into 68 groups,
job 204: 623 into 50.

## 3. How exactness is checked

- FULLPUT job replays (tools/jobreplay.sh, PS3_JOBREPLAY_FULLPUT=1: every channel write, every PUT byte and the whole
  local store at each job's end) of 213 (m13rec-213, 400), 218 (j218rec-st-jr / -pl-jr, 800), 220 (j220rec-st / -pl,
  1,000), Edge 223 (edge1-strec-jr / -plrec-jr, 1,200) and 220-211-208 (300): with PS3_SPU_GROUP_ENTRY=1, with =0,
  and with =1 plus PS3_SPU_CONST_BI=0 -- every const-bi window then takes the indirect branch, lands on a chunk inside
  a group and enters the group there: the stress test of every entry the replays reach. All pass (the known 100
  FAILED of nx_208 in 220-211-208 in all three modes, as before).
- The valP2 set (work/bench/valP2.sh): the same table as hd10 / bx1z.
- New live recordings with the candidate (204 / 213 / 200 on the quick street, 204 / 213 on the plaza; 400-500 jobs
  each), replayed in the three modes: all pass but one 204 job in each 204 set ("native atomic store to ea=0x00A6E200
  differs from the recording"), which fails in every mode and on hd10 too with the same final-state hash: a live
  atomic race the recording captured.

## 4. Results (quick street, the Deck preset 800p; NOTES.md has the raw runs)

| Build / sitting | GPU | Pairs | fps, entries on vs off | main | pool | 213 / 204 us a job (off -> on) |
|---|---|---|---|---|---|---|
| cp1c (hd10's profile mg13r) | auto | 8 | -0.35 % (SE 1.44) | -0.08 | -0.21 | 33.3 -> 28.0 / 21.8 -> 21.2 |
| cp1z (retrained mg14r), the one sitting | auto | 10 | -0.02 % (SE 0.48) | 0.00 | -0.56 (SE 0.34) | 31.9 -> 27.0 / 21.8 -> 20.6 |
| cp1z, labelled diagnostic | manual 1100 | 6 | +1.39 % (SE 0.87) | -0.29 (SE 0.14) | -1.22 (SE 0.68) | 32.6 -> 27.9 / 21.9 -> 21.0 |

spu_indirect_branch a job (a CP1_DIAG census build): 213 174 -> 32, 204 49 -> 20, 200 78 -> 44, 223 24 -> 15.
On the job timeline under auto the entries take main's waits on 213 from 0.85 to 0.67 ms a frame; the frame does not
follow because under auto ~1 ms of it is the GPU seen through the 2-frame pipeline (main's frame-end poll on the RSX
thread, which waits ~1.3 ms a frame for the GPU at the slot swap). At a fixed 1100 MHz the same saving shows (+1.4 %).

Costs inside the piece: the new lift makes job 216 ~18 us a job slower in either setting (the entry test and switch in
its code; 216 gains nothing from them; ~0.11 ms of pool a frame); 201 +0.4..+3.5 us a job with the entries on, 200 not
resolved (its mean follows its rare 1.8 ms jobs). Next lift change: no entries for modules that gain none (216).

## 5. Job 216 without entries (agent jw1, 2026-12-01; `SPU_LIFT_GROUP_ENTRY_SKIP`)

Section 4's "next lift change". `SPU_LIFT_GROUP_ENTRY_SKIP=<image>[,<image>...]` (spu_lifter.py; the symbol prefix without
its trailing `_`) lifts the named images without entries even with `SPU_LIFT_GROUP_ENTRY=1`; tools/rebuild_win.py names
job 216 (`jobmod_9cb47b0cc0eb_e60c0`). Empty = every image with entries, the lift before. There is no run-time switch:
the binary holds one lift of 216; `PS3_SPU_GROUP_ENTRY=0` still turns the other images' entries off.

Exact: 216's lift with the skip is the `SPU_LIFT_GROUP_ENTRY=0` lift byte for byte (lift_jobmods.py on 216's image alone
both ways: 868,051 bytes, sha256 16eaa6ef..., the header too; with the skip empty: 925,762 bytes, 278 chunk entries and 29
group switches, as section 4 counted); FULLPUT replays m13rec-216 400 / 400; the valP2 set as hd10.

Measured (job timeline, quick street, us a 216 job): gp2c's code 566.8 / 558.8 / 568.3, the candidate jw1z 576.6 / 551.4 /
553.4 (and 566.0 / 551.9 / 582.2, 553.8 / 573.4 / 565.2 in its other two arms): no difference within the noise (~10 us a
run). The changed functions (all 307 of 216's lifted functions) compile without their PGO profile until the next retrain,
which is where cp1's ~18 us (549 us a job on hd10's own profile without entries) is expected back.

## 6. The hint table's shared slot: job 213's 0x6848 (agent jw2, 2026-12-01; `PS3_SPU_HINT_WIDE`)

jw1's census left 14 indirect branches a 213 job at 0x6848: the `ila $r2, 0x6848; bie $r2` window right after a DMA
command in group 0x6230, lifted as `if (ctx->pc == 0x6848 && SPU_CONST_BI_OK(ctx, 0x6848)) goto loc_00006848;`. The guard
failed on every pass. SPU_CONST_BI_OK also tests the stack-reset hint byte `g_spu_stack_reset_hint[(pc >> 2) & 1023]`, and
0x6848's slot (0x212) is the slot of 0x848, one of the SPURS kernel's stack-reset entries (lift_firmware_spu.py registers
0x808 / 0x818 / 0x838 / 0x848). So the drain loop ran the full check (`spu_check_stack_reset`: the pc is not 0x848, nothing
to do) and then dispatched to 0x6848 through spu_indirect_branch. The group's other windows (0x6408 / 0x6420 / 0x6820) have
free slots.

The fix: the table has 4096 slots, `(pc >> 2) & 4095` (`SPU_HINT_SLOTS` / `SPU_HINT_IDX` in spu_context.h; the module
variable's size in ps3_module.h; spu_channels.c and spu_drain.c index through the macro). A hit only sends a PC to the full
check, so the table's size cannot change what runs; the PCs a 4096-slot table sends there are a subset of the 1024-slot
table's (a PC 0x4000 away from an entry still shares its slot). `PS3_SPU_HINT_WIDE=0` (read at the first registration):
each entry also marks its slot's three aliases mod 1024, i.e. exactly the old table's hits. The generated code does not
change (the guard reads a constant slot either way): no lifted function loses its PGO profile (checked on 204's and 213's
lifts with the profile warnings on); the module recompiles whole for the header.

Measured: indirect branches a 213 job 32.7 -> **18.5** (0x6848 14.1 -> 0; CP1_DIAG census, one quick street run each way);
on the job timeline (3 rounds, the same build with the switch 0 / 1) **-1.6 us a 213 job** (SE 0.5) and ~0.06 ms less of
main's 213-token waits a frame. Exact: FULLPUT replays of 213 (m13rec-213, cp1rec-st-213) and of 204 / 216 / 218 / 220 pass
with the switch on and off; valP2 = hd10's table.

## 7. The job API's calls as direct calls (agent jw3, 2026-12-01; `SPU_LIFT_API_DIRECT`, `PS3_SPU_API_DIRECT`)

jw2's section 6 left 14 indirect branches a 213 job and 10 a 204 job on the job-manager API: a job calls GetBufferInfo
(0x2EB0), AllocTag (0x1738), FreeTag (0x1740) and LoadNextJob (0x1760) (GetBufferInfos 0x16E0 too, unused here) through the
table at its context + 0x30.. (`lqr` the context pointer, `lqd` the slot, `bisl`), and the lift made every `bisl` a host call
to spu_indirect_branch. The resolver's inline cache keys these addresses on resident_ovl, which every job of another module
changes, so the first call of each after such a job walks the registry (perf of jw2z: 20 % of the resolver's pool samples on
the cache entry's cold line, ~15 % in spu_lookup's walk).

`SPU_LIFT_API_DIRECT=1` (spu_lifter.py, tools/rebuild_win.py's default; images whose symbol prefix starts with `jobmod_`):
a `bisl` calls the engine's `spu_bisl_ib` instead of spu_indirect_branch. Only the callee's name changes, so the lifted
functions keep their PGO profiles (a first version put the memo check inline at the call site: every lifted function holding
a `bisl` -- 213's hottest, 0x103B8, among them -- lost its profile). `SPU_LIFT_API_DIRECT=0` at build time = the old lift,
byte for byte.

`spu_bisl_ib` (spu_channels.c) answers the five API addresses from a per-context memo of the resolver's own resolution:
`spu_context.api_pc / api_fn` (16 slots by (pc >> 4) & 15; the five addresses have distinct slots), keyed by an epoch (0 =
off; renewed at every registry change -- the three places that bump g_spu_reg_gen -- and at every PS3_SPU_FASTJOB toggle;
0 while the resolver's diagnostics or the job trace route branches to its slow path), `slot_gen` (new: bumped wherever
resident_code[] changes -- the two GET-hook sites, jr_restore, the API replay's slot clear -- never on an overlay switch),
image_id, and the overlay (accepted only when the registry has no function of that image at any of the five addresses;
cached per overlay and epoch). The fill repeats the resolver's resolution for an address below the task images with no
resident code slot covering it: lookup(pc, image_id), then the non-relocatable slots' images; a covered address gets no memo.
Each call re-checks a stop request, an armed interrupt save (taken as "ask the resolver") and the stack-reset hint byte, then
does what the resolver does before it calls (pc masked, resident_task = 0) and tail-calls the function. Anything else goes to
the resolver. Its early exits that cannot apply to these addresses (the recorder's job-call hook acts only at pc >= 0x4000;
pc 0xA70 / 0xA00 / 0x808 / 0x290 / 0x3FF00) are listed in the code. The inline cache is untouched. Not counted by the
resolver's DM1 / CP1 diagnostic counters.

`PS3_SPU_API_DIRECT` (default 1; 0 = every `bisl` through spu_indirect_branch, one call level more; 2 = a check: the resolver
runs every call and its inline-cache entry for the address -- what it ran -- is compared with the memo's answer).

Exact: live with =2, one quick street run each: the final build jw3z 16,776,945 API calls compared, 0 differ, 0 outside the
resolver's cache (the development build 17,058,086 / 0); FULLPUT replays of 204 (500 + 500 + 8,000), 213 (400 + 400), 216, 218, 220
with =1 / =0 / =2 (the replays' contexts are the native runner's: their API calls take the direct path; =2 in a replay
compares >= 4,096 calls a set); valP2 = hd10's table. Indirect branches a job (a CP1_DIAG engine, PS3_CP1_IBSTAT=1, one quick
street run each, the switch 0 vs 1): 213 18.6 -> 4.5, 204 21.6 -> 11.9, 220 42.0 -> 28.0, 218 70.8 -> 67.8, 216 unchanged.

Measured (job timeline, quick street, 3 rounds, the same build with the switch 0 / 1): 213 +0.35 us a job with it off (SE
0.39), 204 -0.31 (SE 0.26): within the noise of 3 rounds (the expectation at ~25 ns a resolver call: ~0.35 us a 213 job, ~0.25
a 204 job); the round's three pieces together: -0.93 us a 213 job (SE 0.65), -0.73 a 204 job (SE 0.27). Gains after the
retrain are expected to be the same: no lifted function lost its profile; spu_bisl_ib and its helpers are new (no profile).
