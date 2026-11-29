# The GPU's work per pass (Steam Deck, GPU on auto)

Step 7 of the Steam Deck plan (agent cp1, 2026-11-29; docs/STEAM_DECK_PERF.md section 6, NOTES.md "2026-11-29 Step 7").
This page sizes the GPU's frame by kind of work, so that GPU rounds can be ranked. Nothing here changes the picture.

## 1. How it was measured

- A diagnostic engine (`-DCP1_GPU_DIAG`, commit 8188c39; a normal build has none of it): gpu2's labels of 2026-11-19
  ported to the current backend. `PS3RECOMP_VK_GPU_PROF=2` keys every GPU timestamp interval by what it is: an engine
  render pass by its colour target 0 (the guest address it was bound at), the number of targets and the depth target;
  a backend pass by its kind (light, ssao_*, lfx_*, zrgba_*, zr32, tone); the present's AA / CAS / FSR ("post") apart
  from the window blit. The interval before a pass ("gap": its copies, uploads, barriers) is counted with that pass.
- Edge's compute dispatch runs in a command buffer of its own; its time comes from its own line (sz3/gpums.py).
- Frame-stepped quick street (guest 2-22 s), the panel's 1280x800 fullscreen, GPU on `auto`, 2 runs per setting,
  hd10's code (bx1z's module). Tools: work/bench/cp1/gpucat.py, tables work/bench/cp1/gpucat-{deck,pl,gh}.txt.
- Settings: the Deck preset (zone2/settings-deck-default.ini: 16:9 1280x720, render scale 1, the game's SSAO, FXAA +
  CAS 0.1); the player's current settings (bx1/settings-player-now.ini: 16:10 1152x720, SSAO 1, soft shadows 1, FX
  full, DOF, glow, FSR, far shadows reduced); the 1080p 16:10 copy (st1/settings-deck-gpuheavy.ini: render scale 1.5,
  SSAO 2, FSR).

## 2. The frame's GPU work (ms a frame)

| Kind of work | Deck preset | Player's settings | 1080p copy |
|---|---|---|---|
| Scene: G-buffer, 3 targets at 0x00AB8000 (1,700-2,000 draws) | 3.15 | 2.71 | 3.75 |
| Scene: forward / composite into 0x011C0000 (lit objects, transparents, effects; ~700-760 draws) | 2.81 | 2.39 | 3.71 |
| Post: the full-screen buffers 0x003B0000 / 0x00734000 (DOF, edge blur, glow; ~100 draws in ~10 passes) | 1.87 | 1.71 | 2.38 |
| Lighting: the light pass (tiles, boxes, the dithered pass with its exact cull) | 1.25 | 0.98 | 1.48 |
| Post: AA / CAS / FSR at the present | 1.00 | 1.49 | 1.39 |
| Depth decodes (zrgba_d, 4 a frame) and the shadow maps' R32F snapshots (zr32) | 0.95 | 0.87 | 1.23 |
| Small FX buffers (water reflection 256x256, the glow / blur chain, half-res) | 0.93 | 0.79 | 0.80 |
| SSAO (Deck preset: the game's half-res chain; 1080p: SSAO 2, full resolution, 24 samples) | 0.89 | 1.20 | 2.65 |
| Shadow maps (three sun cascades, 1024x1024, 4,700-5,400 depth draws) | 0.86 | 0.62 | 0.54 |
| Scene: decals, 4 targets (framebuffer fetch) | 0.65 | 0.57 | 0.80 |
| Scene: G-buffer 1-target passes | 0.47 | 0.42 | 0.74 |
| Other screen-size passes (0x00E3C000 half-res depth export, ...) | 0.22 | 0.92 | 0.62 |
| Present: the window blit, the HUD | 0.20 | 0.19 | 0.26 |
| **GPU busy (the frame's own stamps)** | **15.24** | **14.89** | **20.35** |
| Edge's compute dispatch (its own command buffer) | 0.42 | 0.34 | 0.22 |

The GPU clock `auto` reached (gpu_metrics): Deck preset 742-761 MHz (89 % active), the player's settings 843-847 MHz
(90-91 %), the 1080p copy 1,235-1,264 MHz (96-97 %). The scene passes (G-buffer, forward, decals) are ~44 % of the
GPU's time at every setting; post (buffers + AA / CAS / FSR) ~19 %; lighting ~8 %; SSAO 6 % (Deck) to 13 % (SSAO 2).

## 3. What the GPU's time does to the frame under auto

- At the Deck preset the GPU runs ~89 % busy at ~750 MHz: auto keeps it busy rather than fast. The main thread's
  timeline (NOTES 0c) shows the GPU's share of the critical path indirectly: main's poll at the frame's end (guest lr
  0x13C280) waits ~1.0 ms a frame for our RSX thread (0.2 ms at manual 1100), whose present waits ~0.65 ms a frame for
  the GPU. So under auto a cheaper GPU frame can end the frame sooner -- or auto lowers the clock again and hands the
  CPU some watts (gc1: each +1 W of GFX costs the cores ~120 MHz). Which of the two happens is a measurement for each
  GPU change, read with gc1/power.py beside the fps.

## 4. Ranking for a GPU round (sizes from the table; gains estimated, not measured)

1. **The scene passes (G-buffer 3.15 + forward 2.81 + decals 0.65 ms at the Deck preset).** The largest share; the
   work follows the draws (2,400-2,700 a frame) and their fragment programs. Levers: the decompiled fragment programs'
   cost (per-program GPU time is not measured yet: the next diagnostic), fewer pipeline / descriptor changes, early-Z
   use in the forward pass. Exactness: a cheaper program must produce the same bytes (decompiler-level work).
2. **The full-screen post buffers (1.87 ms) and AA / CAS / FSR (1.0-1.5 ms).** ~10 full-screen passes plus the present's
   filter. Fusing FXAA and CAS into one pass can stay byte-exact only if the 8-bit intermediate is kept between the two
   stages inside the shader; ~0.2-0.4 ms (estimate).
3. **Depth decodes and snapshots (0.95 ms).** Four depth-as-RGBA8 decodes at 1280x720 and three R32F copies of the shadow
   cascades a frame; a decode whose depth target did not change since the last one could be skipped (exact by
   construction if the change test is). ~0.2-0.5 ms (estimate).
4. **Lighting (1.25 ms)** and **SSAO (0.9 ms at the preset, 2.65 at SSAO 2)**: already worked on (gpu2's tiles and
   the exact cull); what is left is the per-light loop.
5. **Shadow maps (0.86 ms)**, **small FX buffers (0.93 ms)**, **Edge (0.42 ms)**: small each.

Rejected before (STEAM_DECK_PERF.md section 5): PS3_RSX_BARBATCH on RADV (no GPU time saved).

## 5. A frame-exact picture test: the in-run dual render (design, rx1 2026-11-29; roadmap H; not built)

Why: the GPU items of section 4 change shaders or passes, and the change must give the same pixels. Frame captures
cannot show it: two runs of the bench are not the same frame for frame (bx1: the route's state, streaming and the
frame-stepped clock's real-time fallbacks differ), so a run-A capture and a run-B capture differ for reasons that are
not the change. The same holds for bx1's `PS3_RSX_FBF1X_RADV` (framebuffer fetch instead of the decals' target copies).

Idea: render the SAME work both ways inside ONE run, from the same inputs, and compare the two outputs on the GPU.
The game goes on with the old way's output, so the picture and the run are unchanged; only the check costs time.

- Unit: a pass instance (an engine render pass, or a backend pass: light, ssao_*, zrgba_*, the present's postfx). A
  pass reads its inputs (textures, the previous content of its attachments for loads / blending / framebuffer fetch)
  and writes only its attachments, so it can be repeated as long as its attachments' prior content is restored.
- Recording, for a pass P chosen by the check (`PS3RECOMP_VK_DUAL=<kind>[:<every n frames>]`, a check build only,
  `-DRX1_DUAL`), in P's own command buffer, at P's place in the frame:
  1. copy each attachment of P into a scratch image Si (vkCmdCopyImage; depth and stencil by aspect);
  2. record P the NEW way into the real attachments; copy the result into Ri (the "new" result);
  3. copy Si back into the attachments (the prior content again);
  4. record P the OLD way (as today) into the attachments: the frame continues from here exactly as today.
  The order keeps today's output the frame's output (step 4 last) and makes the two runs of P see identical inputs:
  nothing else is recorded between 1 and 4, and P's inputs are not its outputs (a pass that samples its own target is
  not a candidate; framebuffer fetch reads the attachment itself, which step 3 restores).
- Comparing: a compute shader over Ri and the attachment after step 4 writes, per attachment, the number of pixels
  that differ, the largest difference per channel and the first differing pixel into a 64-byte buffer slot; the slot is
  read at the frame's slot completion (vk_batch_completed, as Edge's mode 2 reads its words: no extra wait). A summary
  line every 5 s: pass instances checked, attachments, pixels compared, pixels different, max difference; a differing
  instance can dump both images once (PPM, as PS3RECOMP_SHOT_SEQ does).
- Choosing P: by the engine pass's identity cp1's CP1_GPU_DIAG labels already have (colour target 0's guest address,
  target count, depth target) or by backend pass kind; every n-th frame to keep the cost down (a 1280x720 RGBA8 target
  is ~3.5 MB: three copies + the compare ~0.2-0.3 ms of GPU per checked pass).
- What "the new way" is depends on the item: another fragment program for the same draws (section 4 item 1: the draws
  of P recorded twice with two pipelines; the engine's draw records are re-issued from a small per-pass log of
  (pipeline, set, buffers, offsets, dynamic state, draw) as R8_CHECK's vk_r5c_replay repeats captured draws), a fused
  post pass (item 2: P is the present's postfx), a skipped decode (item 3: the decode recorded anyway into Ri), or the
  framebuffer-fetch decals vs the target copies (PS3_RSX_FBF1X_RADV: P = the decal pass, the old way with its copies).
- Exactness rule: 0 differing pixels over many frames on the street, the plaza and the opening (and the player's
  settings), as for the CPU pieces' live checks. A float-path change that cannot be bit-exact reports its max
  difference instead, and the player decides (the 2026-11-19 rule for GPU work).
- Cost when off: none (the check build only). Effort: the scratch copies and the compare shader ~1 day; the per-pass
  draw log for re-issuing a scene pass ~1-2 days (vk_r5c_replay is the model).
