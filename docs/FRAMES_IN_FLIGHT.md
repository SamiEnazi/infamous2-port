# Frames in flight in the Vulkan backend (agent rx1, 2026-11-29)

Where the CPU and the GPU wait for each other in a frame, how many frames the backend lets the GPU hold, and the
third slot `PS3RECOMP_VK_FRAMES=3`. Numbers: work/bench/NOTES.md "2026-11-29 Step 8: the RSX thread and a third frame
in flight (agent rx1)"; the round's entry in docs/STEAM_DECK_PERF.md section 6.

## 1. The pipeline

Three CPU threads and the GPU take part in a frame:

- **main** (the guest's PPU main thread) builds frame N: game code, SPU jobs, and the FIFO commands. At its end it
  asks for the flip and waits (usleep loop at guest lr 0x13C280, the reference waiter func_0013ACE8) until our RSX
  thread has walked far enough.
- **our RSX thread** walks the FIFO: every method becomes its effect at once (labels, the reference, reports, copies)
  and every draw becomes Vulkan commands recorded into the active slot's command buffer (through the recording worker,
  `PS3RECOMP_VK_THREADED=1`). At the flip it presents: the slot's command buffer is submitted, and the next slot
  becomes active.
- **the recording worker** makes the vkCmd* calls; with the async present (the player's game) it also records
  postfx + blit + HUD and submits and presents.
- **the GPU** runs the submitted frames in queue order.

A **slot** is everything one frame in flight owns: its command buffer and fence, the swapchain acquire semaphore, the
vertex / index / uniform / staging / bounce arenas, the per-draw descriptor pool (and R5's kept sets), the dead-object
lists, the light / SSAO passes' UBOs and sets, Edge's job table and arena, the GPU-timestamp pool. The active slot's
objects live in `s_vk` / `s_batch` / `s_lp`; the others are parked (`s_fif_bs`, `s_lp_park`).

With **two slots** (`PS3RECOMP_VK_FRAMES=2`, the behaviour since 2026-11-07): after presenting frame N in slot A, the
RSX thread makes slot B active and waits for B's previous frame, N-1, before it records N+1. When the GPU is slower
than the CPU side, that wait is where the GPU shows on the CPU.

With **three slots** (`PS3RECOMP_VK_FRAMES=3`): the slots go in turn (0, 1, 2, 0, ...). After presenting N the RSX
thread waits for N-2; N-1 and N may both still be on the GPU while N+1 is recorded.

`PS3RECOMP_VK_FIF=1` (no frames in flight: every present waits for its own frame) wins over both.

## 2. Every place the CPU reads what the GPU (or our RSX thread) made

(the table of step 0b; see NOTES.md for the code references)

| # | What | Made by / ready when | Read where | Wait today |
|---|---|---|---|---|
| 1 | the slot's objects | GPU: the slot's fence | our backend (the slot swap) | N-1 before N+1 (2 slots); N-2 (3 slots) |
| 2 | labels / semaphores (NV406E 0x6C, NV4097 0x1D70 / 0x1D74) | CPU: the walker's vm_write32 at the method | PPU / SPU polls | none |
| 3 | the reference (NV406E 0x50), GET / PUT | CPU: queued at walk time, published paced | main's frame-end poll (lr 0x13C280), cellGcmFinish | none |
| 4 | reports (GET_REPORT, ZPASS), zcull stats, timestamps | CPU: constants at walk time (ZPASS "visible"), host time | cellGcmGetReport, the report area | none |
| 5 | flip status, flip / vblank handlers | CPU: the 60 Hz frame clock | cellGcmSetWaitFlip / GetFlipStatus, the flip handler | none |
| 6 | guest-to-guest copies (NV0039, NV3089, NV309E) | CPU: the walker | whatever reads the destination | none |
| 7 | write-back of a GPU-drawn colour / depth target into guest memory | GPU: submit-and-wait + readback at the blit's FIFO point | the guest after a later label | the whole queue, at that point |
| 8 | debug readbacks (centre pixel, dumps, the light cull check) | GPU, submit-and-wait | debug only | the whole queue |
| 9 | Edge on the GPU | GPU makes the vertices, only GPU draws read them | none on the CPU; the upload ring / stream cache are handed back at the slot's completion | the slot (row 1) |
| 10 | GPU light / SSAO / tone | GPU only | none | - |
| 11 | job 204's render lists <-> our RSX thread | CPU (the SPU job) -> CPU (the walker); the labels back are row 2 | the FIFO walk | 204's label protocol |
| 12 | screenshots, SHOT_SEQ, GPU timestamps | GPU, read at the slot's completion | bench tools | row 1 |

So no GPU-made value reaches the game within the frame in normal play, and the one that can (row 7) waits for the
whole queue at its own FIFO point: the number of slots changes only row 1 and the CPU's bookkeeping of completions
(rows 9 and 12, one frame later with three slots).

## 3. Measurements (rx1, 2026-11-29; NOTES.md step 8 "Step 1, the sitting")

One binary (work/port/rx1c: cp1z's module + this engine), `PS3RECOMP_VK_FRAMES=2` vs `3` alternating run by run, the
GPU on auto, quick street frame-stepped unless said otherwise, every run with `PS3RECOMP_VK_FIF_STATS=1`. "Async" =
without the GPU profiler, as the player plays; "sync" = with `PS3RECOMP_VK_GPU_PROF=1` (the present on the RSX
thread; every bench run before rx1 was this).

| Setting | Rounds | fps 2 slots | fps 3 slots | 3 vs 2 (SE) | p99 ms 2 / 3 | > 33 ms a run 2 / 3 |
|---|---|---|---|---|---|---|
| Deck preset 800p, async (headline) | 8 | 55.59 | 57.46 | **+3.40 % (0.92)** | 38.9 / 33.9 | 7.1 / 4.4 |
| Deck preset 800p, sync (GPU busy rows) | 4 | 56.06 | 56.97 | +1.62 % (0.99) | 38.8 / 32.9 | 5.8 / 4.3 |
| The player-settings copy, async | 4 | 58.16 | 60.62 | **+4.22 % (0.37)** | 37.1 / 32.1 | 6.3 / 3.8 |
| The 1080p 16:10 copy (GPU-bound), async | 4 | 47.41 | 48.19 | +1.66 % (1.14) | 43.5 / 41.1 | 8.5 / 11.0 |

Where the time went (Deck preset, async, means of 8 + 8 runs): the RSX thread's slot-swap fence wait 1.93 -> 0.23 ms a
frame; main's frame-end poll 1.04 -> 0.31 ms a frame; GPU active 88 -> 91 %, at the same clock (~735-740 MHz); the
GPU's work a frame unchanged (sync rows: 15.18 / 15.23 ms busy). The swap waited (>= 50 us) at 46 % of the frames with
two slots; with three, the frame before (N-1) was still on the GPU at 57 % of the swaps (the third slot in use), and
the swap waited at 3 %.

## 4. Latency

What the third slot costs is queue time on the GPU: a frame may wait behind two earlier frames instead of one.
Measured per presented frame (rx1/lat.py on the runs above): the frames still on the GPU when it is submitted
("queued ahead"), submit -> GPU done (a watcher thread waits for each fence), the guest's flip request -> GPU done, and
the PREVIOUS flip request -> GPU done (~ from when main started the frame and read the pad to the picture done).

| Setting | queued ahead 2 / 3 | flip req -> done, mean (p90) 2 / 3 | prev flip req -> done, mean (p90) 2 / 3 | added (mean / p90) |
|---|---|---|---|---|
| Deck preset, async | 0.43 / 0.58 (2 ahead: 2.2 %) | 19.00 (23.88) / 20.28 (27.28) | 36.99 (44.99) / 37.68 (47.74) | +0.7 / +2.8 ms |
| Deck preset, sync | 0.40 / 0.55 (2.2 %) | 18.57 (22.96) / 20.22 (26.35) | 36.41 (43.20) / 37.78 (46.72) | +1.4 / +3.5 ms |
| Player copy, async | 0.49 / 0.66 (2.5 %) | 18.34 (22.53) / 19.64 (25.68) | 35.53 (42.67) / 36.12 (43.71) | +0.6 / +1.0 ms |
| 1080p copy, async (GPU-bound) | 0.76 / 1.31 (39.1 %) | 24.09 (27.80) / 36.43 (44.74) | 45.18 (52.06) / 57.17 (65.23) | **+12.0 / +13.2 ms** |

Where the CPU side is the limit (the Deck preset, the player's settings) the input -> picture latency grows by
~0.6-1.4 ms on the mean and ~1-3.5 ms at p90 -- far less than one frame (16.5-18 ms): the frames also come ~0.6-0.7 ms
sooner, and a frame queues behind two others only ~2 % of the time. Where the GPU is the limit (the 1080p copy) the
queue fills: 39 % of the frames wait behind two others, and the latency grows by ~12 ms (~0.6 of a 20.8 ms frame) for
+1.7 % fps (not resolved). That is the case for `PS3RECOMP_VK_FRAMES=2`.

The default is 3 (step 8's rule: on if it gains under auto at the Deck preset or the player copy and adds at most one
frame of latency). `PS3RECOMP_VK_FRAMES=2` is exactly the two slots of before.

## 5. Memory

The third slot's objects: system memory (host-visible arenas) 787 -> 1,076 MB at the Deck preset (+~290 MB: the
vertex / index / uniform / staging / bounce arenas of one more slot, grown to the street's use), the backend's GPU
memory 501 -> 558 MB (+~57 MB: Edge's third 32 MB arena and the rest). Edge's upload ring and stream cache, handed
back one frame later: allocations failed 0, slot arena full 0, stale records 0 in every run.

## 6. The RSX thread's CPU (step 8's step 2)

With the third slot the RSX thread no longer waits for the GPU at the slot swap; its own CPU time (13.8-14.0 ms a
frame at the Deck preset) is now close to main's (15.8 ms) and would be a wall at 70 fps (14.3 ms). Its profile with
the async present and three slots (perf, 28,654 samples, inlining resolved; NOTES.md step 8):

| Part | Share of the thread | ~ms a frame | Largest items |
|---|---|---|---|
| FIFO walk + method dispatch | 26.4 % | 3.7 | gcm_rsx_process_fifo 7.9 %, rsx_dispatch_burst 7.1, burst_const_run 2.7, rsx_dispatch_method 2.2, dsp_dirty 2.0 |
| Vertex / index work | 12.9 % | 1.8 | eng_ic_probe 3.2 % (its key compare: a miss in the 5 MB index table), eng_pair_try 1.8, dc_fetch 1.4 |
| Our backend | 10.1 % | 1.4 | vk_eng_batch_set 2.9 %, vk_eng_draw_ex_body 1.9, constants 1.0 |
| libc (memcpy / memcmp) | 8.8 % | 1.2 | |
| Delta engine (dirty tracking) | 5.3 % | 0.7 | dl_scan 2.2 % + dl_scan_reg 0.9 (4.4 % before R4), dl_knobs 0.9 |
| Textures | 5.2 % | 0.7 | eng_texture_slot_impl 2.2 %, rsx_dsp_get_texture 1.4, sink_bind_textures 1.3 |
| sink_end_body itself, pipeline lookup, write tracking, fast tail | 10.8 % | 1.5 | |

The pieces:

- **R4, `PS3RECOMP_ENG_DELTA_SIMD` (default 1; 0 = before).** dl_scan compared each dirty 16-register block with its
  snapshot by a 64-byte memcmp and then a 16-step word loop. Now two AVX2 compares make a mask of the changed words,
  which get the old loop's work in the same order. Exact: a check build (`-DRX1_CHECK`) computes the old mask beside
  the new one for every block: 0 differences in 34 M (street), 186 M (plaza), 30 M (opening) blocks. Measured: RSX
  thread -0.27 ms a frame (SE 0.06), fps +0.41 % (SE 0.27), 4 rounds.
- **R3, `PS3RECOMP_ENG_PREDICT2` (default 0; 1 = on).** The index / vertex caches prefetch the entry the next draw
  used last time. An entry drawn by two passes a frame (a shadow cascade and the main pass) flipped its one successor
  link every time; with two successors kept and both prefetched, the prefetched entry is right 57-62 % (index) and
  61-67 % (vertex) of the time instead of 44-45 / 50-54 %. But the second entry's prefetch (up to six cache lines a
  probe) cost the thread more than the better predictions saved: +0.26 ms (SE 0.10). Off by default; a cheaper form
  (only the second entry's key line, or a per-frame sequence of entries) is the open idea.

What is left on the thread is spread: no single item is above ~8 %. The FIFO walk and the dispatch (3.7 ms) are
already one tight loop per header; their cost is the FIFO words' cache misses (written by main on another core) and
the per-register stores. The next exact candidates: the index probe's key compare (a compact key array beside the
5 MB table, so the probe's compares hit the L2), the descriptor-set lookups (vk_eng_batch_set's R5 table entry, a
miss in a 2.9 MB table), the per-draw switch loads (dl_knobs). Each is ~0.1-0.3 ms.
