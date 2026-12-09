# The SPU runtime's DMA / channel command path (M8)

Step 6 of the plan of 2026-11-24 (docs/STEAM_DECK_PERF.md section 6). Agent dm1, 2026-11-25. This page says what the
path is, where its time goes on the street, the pieces of this round with their switches, and how each is checked.
Raw data: work/bench/NOTES.md, "2026-11-25 Step 6: M8, the DMA / channel command path (agent dm1)".

## 1. The path

Every SPU job talks to its MFC through channel writes and reads. A lifted job's DMA is Sony's usual sequence:

    (interrupts off) wrch LSA, EAL, Size, TagID; wrch Cmd (GET 0x40 / PUT 0x20 / a list 0x44.. / an atomic 0xB0..)
    (interrupts on) ... wrch WrTagMask; wrch WrTagUpdate; rdch RdTagStat   (the tag wait, often in its own window)

In the lift (spu_helpers.h) the parameter channels are context-field stores inline, MFC_Cmd calls
`spu_wrch_cmd_fast`, WrTagUpdate calls `spu_wrch_tagupd_fast`, RdTagStat reads the field. Everything else (lists,
atomics, the other channels, a job being recorded or replayed) goes through the generic `spu_wrch` / `spu_rdch`.

A plain GET or PUT then runs, in this order: the MFC engine of the context (`mfc_for`), the tag's bit cleared, the
transfer (`mfc_do_transfer_lean`: the size / alignment / range checks, the committed-page test, the copy; for a GET the
edge viewport hook and the overlay note `spu_overlay_note_get`; for a PUT the coherence test of every 128-byte line,
the copy, a notify for each reserved line, the PUT hook), the tag's bit set. Atomics (GETLLAR / PUTLLC / PUTLLUC) take
the lock-line stripes and the reservation protocol of spu_coherency.c.

Three callers besides the lifted code: the native job runner's staging (wws_native.c: the job's input buffers, lists
and the end-of-stage wait, through the generic spu_wrch), the natives (job 220's sync GET `spu_native_get_sync`, 204's
direct PUTs and atomics, 218's tag waits), and the PPU: every store or store-conditional of a PPU thread to a line any
SPU or PPU thread once reserved goes the careful way (the stripe lock, the store, a notify that breaks every reservation
on that line).

## 2. Where the time goes (cq1z's code, quick street, 800p)

See NOTES.md step 0 for the runs. In short (% of all samples; ~1.3 ms of pool CPU a frame per 1 %):

| Part | % | Note |
|---|---|---|
| Pool, lifted callers | 2.79 | 28.6 k plain GETs + 1.6 k PUTs a frame through spu_wrch_cmd_fast |
| Pool, the runner's staging | 2.02 | ~2 GETs + a wait a job, six out-of-line spu_wrch calls a DMA (14 k a frame) |
| Pool, natives | 1.32 | 220's 7.4 k sync GETs 0.90 |
| Pool, natives' atomics | 0.31 | 204 |
| Main thread | 1.22 | 0.89 = its own coherent stores (6.7-9 k a frame) |
| SPU threads | 0.88 | |

Inside: the GET copy 2.16 %, the per-command set-up ~1.8 %, the overlay note ~1.1 %, the PUT copy 0.5 %, coherence
~1.6 %, the generic spu_wrch 0.31 %, atomics 0.23 %. Every notify walked 16.5 PPU reservation slots (0.4 valid) and 11.6
SPU contexts (one pointer and one reservation word of a context each, written by other cores).

## 3. The pieces

Each switch is read once at start-up, on by default; `=0` gives the behaviour before that piece.

| # | Switch | What |
|---|---|---|
| 1 | `PS3_COH_WALK_LEAN` | (engine) the notify walks filtered: a context only when its last GETLLAR's line is the written line, a PPU slot only when its owner's byte says it may hold a reservation (2 = check mode) |
| 2 | `PS3_SPU_CMD_LEAN` | (engine) a plain GET / PUT with the run-wide gates decided once (the DMA statistics, the bench delay, FASTCH, DMA_FAST / DMA_LEAN, the fences, GET_WIDE, LS watch): the same steps in the same order, the PUT's line test in the coherence bitmap inline (2 = check mode) |
| 3 | `PS3_WWS_DMA_LEAN` | (engine) the runner's staging DMAs' channel accesses the way the lifted code makes them (context-field stores, spu_wrch_cmd_fast, spu_wrch_tagupd_fast, the tag-status field) under the lifted code's own conditions |
| 4 | `PS3_SPU_GETPC_BI` (lift: `SPU_LIFT_GETPC_BI`) | (lifter + engine) the get-PC interrupt windows `brsl rN, .+4; ai rN, rN, 8; bi* rN` and the conditional forms as guarded gotos, like const-bi's `ila; bi` |
| fix | `PS3_NATIVE_JOBS_ENTRY_ATOMIC` | (engine, runner) a job-array entry read with one 8-byte load: a pre-existing torn read (section 8) |

## 4. Piece 1: the notify walks

Every store to a line that some SPU or PPU thread once reserved ends in a notify: on the main thread its coherent
stores and store-conditionals (~7-9 k a frame on the street), on the pool the SPUs' PUTs to reserved lines, the PUTLLC /
PUTLLUC commits and the runner's line updates. The notify walked every registered SPU context (11.6 on the street: a
pointer and the context's reservation word, both on lines other cores write) and every PPU reservation slot below the
high mark (16.5, of which 0.4 were valid).

Two filters, each a compact array:

- `s_coh_hint[slot]`: the line of the slot's context's latest GETLLAR. spu_coh_reserve stores it; every GETLLAR runs
  spu_coh_reserve after dropping its old reservation and before RESV_SET publishes the new one. So a context whose
  reservation is valid on line L has hint L at every moment (the hint changes only after the reservation was dropped).
  The walk reads a context only when its hint is the written line.
- `s_ppu_live[slot]`: a byte the slot's owner sets (seq_cst) before it publishes a reservation and clears after it has
  dropped its own. A notifier skips a slot whose byte is 0. A reservation that another writer broke leaves the byte at
  1 (one wasted look, as before).

Why it is the same protocol: in both Dekker pairs the filter word is written before the reservation and before the
writer side's fence, so a notifier that reads the filter after its own fence sees it whenever it would have seen the
reservation. For the GETLLAR's lock-free path: if the notifier misses the hint, the GETLLAR's seqlock re-check fails and
it reads the line again, exactly as when the notifier missed the reservation word itself. The breaks (the CAS, the event,
the wake) are the old code's. With the job recorder on, the SPU walk is the old one (the recorder writes reservation
words directly).

Check mode (`PS3_COH_WALK_LEAN=2`): the old walks run, and every reservation they break is tested against the filter,
read between the reservation's load and its CAS (where it cannot change); a break the filter would have skipped counts
as a difference.

## 5. Piece 2: the plain command with its gates decided once

A plain GET or PUT went spu_wrch_cmd_fast -> spu_mfc_cmd_fast -> mfc_do_transfer -> mfc_do_transfer_lean and tested,
on every command, gates that do not change during a run: the DMA statistics (PS3_SPU_DMASTAT), the bench delay
(spu_dbg_dma_delay, an out-of-line call), PS3_SPU_FASTCH, PS3_SPU_DMA_FAST and PS3_SPU_DMA_LEAN (twice each), the
optional fences (twice), PS3_SPU_GET_WIDE, SPU_LS_WATCH. Several of these live in the game module (the slim split:
every engine access is a pointer and a load). A PUT also called spu_coh_is_reserved, in another TU, twice per 128-byte
line.

`PS3_SPU_CMD_LEAN=1`: the gates are read once (the verdict `s_cmd_ok`; PS3_SPU_DMA_LEAN's live toggle sets it again;
a PS3_LIVEAB run keeps the old path because the bench delay could be asked for), then the command runs spu_mfc_cmd_fast's
steps after its gates in the same order: the MFC engine, the tag's bit cleared, the recorder's hook, the transfer, the
tag's bit set unless its list is stalled. The transfer is mfc_do_transfer_lean transcribed (`mfc_do_transfer_lean_x`)
with GET_WIDE known on, no LS watch, and the PUT's line test inline (the same two loads). What stays per command: the
command kind, the context's policy mode and image (image 2 = the raw SPU's own path), the recorder, the edge viewport,
the overlay note. The header's function is untouched, so every other caller compiles as before.

Check mode (`=2`): the old path runs; for each plain command the lean verdict is compared with the old gates read at
that command.

## 6. Piece 3: the runner's staging DMAs

wws_native.c stages each job's input buffers (~2 GETs a job, a list for some) and waits for them. Every channel access
went through the out-of-line spu_wrch (six calls a DMA with the u128 through memory): 85 % of all spu_wrch calls on the
street, ~14 k a frame. `PS3_WWS_DMA_LEAN=1` makes them the way the lifted code does (spu_helpers.h spu_wrch_inl /
spu_rdch_inl), under the same conditions: the parameter channels as context fields while the inline stores are
published and the recorder is off, MFC_Cmd through spu_wrch_cmd_fast and WrTagUpdate through spu_wrch_tagupd_fast while
the fast channels are on, the tag status as the field. Otherwise spu_wrch / spu_rdch as before.

## 7. Piece 4: the get-PC interrupt windows

Sony's code opens and closes interrupt windows around MFC sequences and tag waits. The common form `ila $rN, <next>;
bid $rN` became a guarded goto with const-bi (spu_lifter.py, SPU_LIFT_CONST_BI). Two forms did not:

- the get-PC idiom `brsl $rN, .+4; ai $rN, $rN, 8; bid $rN` (the brsl links the address after itself, the ai adds 8, the
  bid jumps to the instruction after itself). The brsl's target starts a chunk of its own, so the scan for an il/ila
  never saw a constant;
- the conditional forms `biz / binz / bihz / bihnz $rC, $rN` (Sony's bihz in 218's windows).

Each such site went back to the drain loop, through spu_indirect_branch, and landed on the target's single-chunk
function: the rest of the merged group then ran chunk by chunk (each branch between chunks a tail call, the registers
through memory) until the next group start. That is why removing ~1.3 k windows a frame measured larger than the
windows alone.

`SPU_LIFT_GETPC_BI=1` (rebuild_win.py's default) extends compute_const_bi_targets: an `ai $rN, $rN, imm` that is the
first instruction of its chunk with `brsl $rN, <that ai>` right before it gives the constant ai + imm; the conditional
forms take either constant. Those sites get the guarded goto with `g_spu_const_bi > 1` in the guard. The engine's
default is 2; `PS3_SPU_GETPC_BI=0` sets 1, so those sites take the indirect branch exactly as before while every older
const-bi site stays a goto (`PS3_SPU_CONST_BI=0` = 0, all off). The guard's pc compare catches anything else that enters
the ai's chunk, as for every const-bi site. 18 job modules change (2 sites each, in a shared helper; 218: 14), the
helper programs 3.

## 8. A pre-existing torn read in the job runner (found this round; PS3_NATIVE_JOBS_ENTRY_ATOMIC)

The first PGO training runs of this round (the instrumented build) aborted with `[jobs] FATAL: job 00B01D00:0 #131 (desc
0047D180, module 0) not run: RunJob: code buffer not in use` (or `command list ends without RunJob`). A dump taken at the
abort without changing the binary (an LD_PRELOAD shim that interposes abort()) showed the array entry as
`00400001 : 4047D080` while the runner had read the descriptor as `0047D080`: the same word with its first byte 0,
pointing into PPU code.

The game appends a job (0x38B644, inlining 0x54D348) by storing the array's write index first and then the 8-byte
entry (type : descriptor) with one `std`. An entry not yet written is 0, and the runner's claim treats type 0 as "not
visible yet". The claim read the entry as two 4-byte values made of byte loads, which the compiler may order as it
likes. Every PGO-instrumented engine (cq1's too, before this round) loaded the descriptor's first bytes before the
type; when the `std` landed between those loads, the claim saw the type new and the descriptor's first byte old. The
PGO-optimized engines (the installed hd9, cq1z, this round's dm1b / dm1g) happen to load the type first, which x86's
load ordering makes safe. So the race is in the code as it was; this round's pieces only changed the timing.

`PS3_NATIVE_JOBS_ENTRY_ATOMIC=1` (wws_runner.c, default; 0 = the two reads) reads the entry with one 8-byte acquire
load when it is 8-aligned (the game's arrays are): all old or all new. Every value it returns, the two reads could
return too; only the torn ones are gone. The same helper reads the entries at a manager's first flush (its module) and
in the stall repair.

## 9. Exactness

- Job replays with `PS3_JOBREPLAY_FULLPUT=1` (every channel write, every PUT byte and the whole local store at each
  job's end compared), on the candidate with PS3_SPU_GETPC_BI at 1 and at 0: 213 (m13rec-213) 400, 218 (j218rec-st-jr,
  j218rec-pl-jr, edge1-strec-jr, edge1-plrec-jr) 2,000, 220 (j220rec-st / -pl) 1,000, rec-220-211-208 200 + the known 100
  FAILED of nx_208 (the replay limit, as before); valP2's pass / fail table as cq1z's (204 1,960; 210-218 202 + 202;
  223 150; mgrec 1,500 + 300 FAILED twice, 1,800 natives off). In a replay the recorder is on, so pieces 1-3 run their
  old forms there; piece 4's gotos run (the guard does not look at the recorder).
- Check modes live (PS3_COH_WALK_LEAN=2 and PS3_SPU_CMD_LEAN=2 together; the full street route twice, the plaza route
  twice, the new game's opening, plus a quick street each): 1.16 G walks with 7.2 M reservations broken, every one of
  them admitted by the filter; 1.46 G plain commands whose lean verdict matched the old path's gates; 0 differ.
- Piece 3 decides nothing once (its forms are the lifted code's own, under the lifted code's conditions); piece 4's
  guarded gotos are exact by the guard (the pc compare and SPU_CONST_BI_OK) and by the replays.
- The job runner's fix: an 8-byte load returns only values the two 4-byte reads could return. On the failing
  instrumented layout 14 FATAL in 18 runs before it (one with every switch of this round at 0), 0 in 10 after (4 with
  extra CPU load), none in the 6 training runs, the 5 check runs and every series run since.

## 10. Results

Each piece in the same build, off vs on, quick street, the Deck preset at 800p (pairs; NOTES.md has the raw runs):

| Piece | Pairs | fps | main ms | Other |
|---|---|---|---|---|
| 1 `PS3_COH_WALK_LEAN` | 8 | +0.11 % (SE 0.54) | -0.08 (SE 0.10) | main's notify_spus + ppu_resv_clear 0.80 -> 0.28 % of all samples |
| 2 `PS3_SPU_CMD_LEAN` | 8 | +0.37 % (SE 0.63) | -0.03 | with 3: the pool's DMA path 6.66 -> 6.21 % |
| 3 `PS3_WWS_DMA_LEAN` | 6 | -0.57 % (SE 0.54) | +0.09 (SE 0.07) | the pool's spu_wrch 1.92 -> 1.00 % |
| 4 `PS3_SPU_GETPC_BI` | 6 | +2.12 % (SE 0.92) | -0.31 (SE 0.16) | 218 -4.8 us, 216 -38 us, 210 -2.5 us a job |

The joint test (the job timeline, five arms x two runs): all on vs all off, frame -0.15 ms, main's waits -0.11 ms (the
204 drain), main's own code equal. Piece 1 cut main's own code by ~0.35 ms a frame by the profile, yet main's CPU moved
-0.08 ms: main reaches its waits earlier and spins longer while the jobs it waits for (204, 200, 213) end when they end.

One sitting (hd9 / cq1z / the candidate dm1z / dm1z with every switch of this round at 0; 8 rounds): dm1z 56.72 fps vs
cq1z 56.17 (+1.00 %, SE 0.75) and hd9 55.48 (+2.24 %, SE 0.47); main 16.21 / 16.38 / 16.68 ms; the all-off arm 55.59
(slower than cq1z, -1.01 %, SE 0.47).

Under auto (agent cp1, 2026-11-29, on hd10 = dm1z; NOTES.md step 7 "0b"): the leave-one-out (6 rounds) has every
switch at 0 slower per job (213 +0.1..+1.6 us, 204 +0.1..+1.0, all jobs +0.1..+1.4 ms a frame) and in fps (COH_WALK_LEAN
-2.83 %, CMD_LEAN -2.18 %, WWS_DMA_LEAN -1.88 %, GETPC_BI -0.39 %, SE 0.6-1.5; one round lost ~9 % to auto's clock
floor, without it -0.3..-1.2 %): no switch is a cost. Plaza vs cq1z by end state -0.7 / +1.7 %; the 1080p copy +0.23 %
(SE 0.67, GPU-bound). Profile, all on vs all off: the path main 1.11 -> 0.67 %, pool 7.23 -> 6.03 %, SPU threads 0.62 ->
0.53 % of all samples.

## 11. The runner's page masks (agent jw1, 2026-12-01; `PS3_WWS_PGMASK_LEAN`)

Main's job waits round (docs/STEAM_DECK_PERF.md section 6 "jw1"; work/bench/NOTES.md "2026-12-01 Main's job waits").
Placing every perf sample of a pool thread in the job run its thread was running (the job timeline's spans, lined up
with `perf record -k CLOCK_MONOTONIC` through the ftrace header's `base_ns`; work/bench/jw1/tlattr.py) split a live job:

| Job | us a job | lifted / native | DMA path | runner (wws_native_run) | indirect branches |
|---|---|---|---|---|---|
| 204 | 21.3 | native 10.6, lifted 3.6 (the 4.7 % declined jobs) | 3.2 (spu_wrch_cmd_fast 1.4, the native's block PUTs 0.9) | 2.1 (2.0) | 0.75 |
| 213 | 27.9 | lifted 19.0 | 6.4 (spu_wrch_cmd_fast 5.0) | 2.3 (2.0) | 1.1 |

About 61 % of wws_native_run was four small helpers that walk the 256-page local-store masks a page or a byte at a
time: pg_range (the mask of a buffer set's pages, up to 256 iterations) 40 %, pg_or 11.5 %, pg_clr 6 %, pg_overlap 4 %;
pg_or / pg_clr / pg_overlap reloaded ctx->ls at every byte (a uint8_t store may alias it).

`PS3_WWS_PGMASK_LEAN=1` (engine, default; read once; 0 = the byte loops): pg_range fills the bytes the range covers whole
with 0xFF and its first and last byte with the same MSB-first bits; the other three do their OR / AND-NOT / test on four
8-byte words of the same 32 bytes. The same bytes and answers by construction; checked by a unit test against the byte
loops (394,800 pg_range cases: every first page 0..299 with n up to 70,000; 2 M random cases each of the other three: 0
differ) and live with `PS3_NATIVE_JOBS_VERIFY=1` (the lifted policy module stages every job again on a copy and the
staged local store, page masks included, is compared: 294,179 jobs, 0 differ). Job replays do not run the runner.

On the job timeline (same build, the switch at 0 vs 1, two series of 3 rounds): 204 -1.27 / -1.11, 213 -1.38 / -0.91,
212 -1.54 / -0.94, 218 -1.8 / -2.5 us a job; ~830 lifted jobs a frame: ~1 ms of pool CPU a frame; main's job waits
-0.22 / -0.16 ms a frame. wws_native_run changed, so it
compiles without its PGO profile until the next retrain.

Not done, sized: 213's sync-GET helper (0x123F8) and its tag update cost only 0.46 us of its 27.9 us, so a native of the
helper would save less than that; the rest of its 5 us in spu_wrch_cmd_fast (~82 GETs, ~61 ns each) is the source
data's first touch (pointer chasing: the next address comes from the bytes just fetched).

## 12. The RSX PUT copy in 16-byte stores (agent jw3, 2026-12-01; `PS3_SPU_PUT_DESC16`)

A profile of jw2z on the quick street (flat perf, 4,999 Hz) put 74 % of job 204's j204_main in one loop: the top-down
doubleword copy of each 4 KB command block into RSX memory (gm_copy_to_desc, inlined through put_ls and publish), ~0.9 % of
the pool's samples. critic2's top-down order is what keeps the FIFO walker -- parked on a word, then reading upward -- from
decoding a segment an SPU is still writing.

`gm_copy_to_desc16` (runtime/memory/guest_mem_atomic.h) stores the body in aligned 16-byte stores, still top down: bytes to
the top's 8-byte alignment as before, one doubleword where the top is only 8-aligned, then 16-byte stores, then the
doubleword and byte tails as before. An aligned 16-byte store lies in one cache line and is single-copy atomic on processors
with AVX (PS3_SPU_PUT_WIDE, section 10's neighbour in spu_dma.h, relies on the same), so a reader that sees any new word sees
every word above it new, and an aligned doubleword is never seen half written: the walker's guarantee holds at least as
strongly, and the bytes are the same. spu_dma.h's spu_put_copy picks it (`PS3_SPU_PUT_DESC16`, default 1, read once per
translation unit; 0 = gm_copy_to_desc). spu_channels.c's atomic-line write into RSX memory keeps the doubleword copy.

Checks: runtime/memory/tests/test_gm_copy_order.c ported to Linux (pthreads; the scratchpad's jw3mb/order2.c against the
repo's header): gm_copy_to_desc16 400,000 segments, 0 read half-written; gm_copy_to_desc 0; the ascending control 105.
FULLPUT replays of 204 with =1 and =0 (every PUT byte compared). A microbenchmark (jw3mb/mb2.c, the header, clang -O2
-march=znver2, the Deck): a 4 KB block into cold memory 693-825 -> 501-523 ns, into warm memory 215 -> 167 ns; ~0.73 blocks a
204 job. spu_put_copy (the engine's, and the module's out-of-line copies in the 204 / 210 / Edge 223 natives) compiles
without its PGO profile until the retrain.

Measured (job timeline, quick street, 3 rounds, the same build with the switch 0 / 1): 204 +0.11 us a job with it off (SE
0.12), the frame-end drain +0.007 ms (SE 0.015): within the noise of 3 rounds (expected ~0.15 us a 204 job).
