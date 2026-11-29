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
