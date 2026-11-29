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

So the input -> picture latency grows by ~0.6-1.4 ms on the mean and ~1-3.5 ms at p90 -- far less than one frame
(16.5-18 ms): the frames also come ~0.6-0.7 ms sooner, and a frame queues behind two others only ~2 % of the time.

## 5. Memory

The third slot's objects: system memory (host-visible arenas) 787 -> 1,076 MB at the Deck preset (+~290 MB: the
vertex / index / uniform / staging / bounce arenas of one more slot, grown to the street's use), the backend's GPU
memory 501 -> 558 MB (+~57 MB: Edge's third 32 MB arena and the rest). Edge's upload ring and stream cache, handed
back one frame later: allocations failed 0, slot arena full 0, stale records 0 in every run.
