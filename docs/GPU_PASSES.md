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

## 6. The in-run dual-render check as built (agent gp1, 2026-12-01; NOTES.md "2026-12-01 GPU frame round 1")

Code: engine/libs/video/vk_dual.inc (included by rsx_vulkan_backend.c) and the draw-level hook in rsx_draw_engine.c (sink_end,
eng_dual_draw), all under `-DRX1_DUAL`: a normal build has none of it (built from this tree with hd14's profile, every function keeps its
profile and its size; 151 bytes of .text differ, the __LINE__ constants a few calls pass). Switch:
`PS3RECOMP_VK_DUAL=<kind>[:<every n frames>]`; `PS3RECOMP_VK_DUAL_DIR` (dumps), `_STRIDE` (one draw in n, default 16),
`_CAP` (draws a frame, default 48), `_NRT` (passes of n targets only), `_FP` (one program, approximate).

- **Compare:** a compute shader per attachment (RGBA8: the bytes; depth / R32F: the float's bits; stencil: the byte) counts
  pixels compared (per workgroup: a compare that did not run shows as "incomplete"), pixels that differ, the largest difference
  per channel and the first differing pixel, into a 32-byte slot of a host-visible buffer (a region per frame slot), read at
  the slot's completion (vk_batch_completed): no wait. `[dual] <kind> <class>` lines every 5 s (window | run totals). The first
  differing colour instance is dumped as PPMs (a = the frame's run, b = the other, s = before both, d = |a - b| x 32). The
  compute work is recorded directly on the RSX thread after draining the recording worker (the real entry points).
- **Backend passes** (`zd`, `zd0`, `zdt`: the depth decodes zrgba and the R32F snapshots zr32): the pass recorded once more
  into a scratch target from the same inputs (the real one last for zrgba), then compared; `zd` compares a new decode with the
  previous decode of the same (depth, size), i.e. what a skip would have served.
- **Draw level** (`fbf`, `fbf0`, `fbft`): a draw that may sample one of its own colour targets is recorded twice by running the
  engine's draw (sink_end_body) twice: first the frame's way (from the engine state the frame has), its result kept aside, the
  attachments (colour, depth, stencil) put back as they were, then the other way (fbf: the per-draw target copies when the
  frame fetches; fbf0: the same way again; fbft: one pixel to the right), the two compared, and the frame's result put back.
  The design's order (the other way first, the old way last) was tried first and changed: running a draw's body twice is not
  always the same work -- **11-23 % of the picked draws (decals) record MORE INDICES the second time in the same frame** (e.g.
  24 vertices / 63 indices, then 24 / 87), so the second run sees a different draw. The draw's source references grow by
  exactly its unique reference count (30 -> 46 with 16 unique, 78 -> 108 with 30, the full-screen 32bc composite 3 -> 6): the
  first run leaves its own state in the draw-collection buffers and the second reads it again -- an artefact of running the
  body twice (a normal frame runs it once per guest draw), not a draw the game makes. Each run's first backend draw leaves a
  digest (pipeline, textures, samplers, dynamic state, PS / VS constant bytes, vertex / index counts); an instance whose runs
  differ where the kind must not is excluded and counted. The restores are themselves compared ("restore" lines: 0 always).
- **Proof:** old vs old: fbf0 with the copies 1,088 draws, with fetch 1,236 draws (2.8 / 3.1 Gpx), 0 px differ; zd0 9,283
  decodes + 7,028 snapshots, 0. Changed passes caught: fbft 663 of 1,942 draws (the rest are flat over their area); zdt (a
  test shader flipping one bit in every 256th column) every one of 8,071 decodes and 6,048 snapshots, max difference 1.
- **First use, PS3_RSX_FBF1X_RADV (fetch vs the copies, the Deck preset):** quick street 1,427 draws, plaza 12,612 draws:
  0 px differ (35.7 Gpx compared on the plaza). The opening: 14,727 draws, **18 differ, all of one decal program
  (fp d85c140c710de801, the pier's painted stripes)**, a few to a few hundred pixels each. fbf0 on the opening (fetch vs
  fetch) shows the same program differing from itself (12 of its 800 draws): **under fetch that decal is not deterministic**
  -- it overlaps itself, and a fragment reads through the input attachment a pixel another triangle of the same draw is
  writing (the by-region barrier is between draws). The copies take one copy before the draw: no race.
- **Cost:** check builds only; a checked draw costs three full copies of its attachments and a compare per attachment (the
  quick street runs at ~10-25 fps frame-stepped with the defaults).

## 7. The scene passes by fragment program (gp1, `PS3RECOMP_VK_GPU_PROF=3`, CP1_GPU_DIAG builds)

A timestamp wherever the engine pipeline changes inside an engine pass; each interval is credited to that group of draws'
fragment program (the engine's structural hash, set at its bind) and pass. Bottom-of-pipe stamps between draws: an interval
is the time the GPU's completion advanced while that group was the newest work (overlapping groups split by when they
finish; the sum is the pass). The stamps cost nothing visible: the categories agree with section 2 (G-buffer 3.12 ms,
forward 2.68, decals 0.65, G-buffer 1-target 0.44; GPU busy 15.60 vs 15.80 ms at =2). Tool: work/bench/gp1/progcat.py,
table work/bench/gp1/progcat-deck.txt (the Deck preset, the panel's 1280x800 fullscreen as section 2, GPU auto, 2 runs,
guest 2-22 s, 1,135 frames).

| fp (structural) | pass | ms a frame | draws a frame | what it is |
|---|---|---|---|---|
| f384f111ad5956ba | forward / composite 0x011C0000 | 1.03 | 1 | one full-screen draw (38 % of the forward pass) |
| d206f53b30311400 | G-buffer (3 targets) | 0.84 | 90 | 9.3 us a draw (27 % of the G-buffer) |
| 32bc9d574d84b5a0 | forward / composite | 0.37 | 1 | one full-screen draw |
| d19bc3a8f8f548d7 | decals (4 targets) | 0.36 | 1 | one full-screen draw (55 % of the decal pass) |
| 307505fb9a7b70fd | G-buffer | 0.30 | 77 | 3.9 us a draw |
| 20e579e1b50ec50d | G-buffer 1-target | 0.27 | 3 | 91 us a draw |
| 59313a119f622eb5 | forward / composite | 0.25 | 1 | one full-screen draw |
| 83d934dc18efcea3 | forward | 0.24 | 18 | 13 us a draw |
| a7a0f128989a0f31 | G-buffer | 0.21 | 23 | 9.4 us a draw |
| df75760410b0ebc3 | G-buffer | 0.17 | 0.9 | 183 us a draw (one large mesh) |
| 67de822cd6878355 | G-buffer 1-target | 0.16 | 2 | 80 us a draw |
| 6304bfd61114c039 | forward | 0.15 | 3.4 | 43 us a draw |
| d8be777a85b02b1a | G-buffer | 0.15 | 20 | 7.5 us a draw |
| c18ae6f0c25198de | forward / composite | 0.14 | 1 | one full-screen draw |
| 5c30dd09fbf7b7ec | G-buffer | 0.13 | 8 | 17 us a draw |

Five one-draw full-screen programs of the forward pass (f384, 32bc, 5931, c18a, 0a57) are 1.88 of its 2.68 ms; with the
decal pass's d19b (0.36) and the two 1-target G-buffer programs (0.43) that is **2.7 ms in ~10 draws a frame**. The G-buffer's
1,600 draws are spread: 79 programs, the top one 27 %, the top six 59 %. A program's draws come in one group a frame (the
title sorts by program), so its interval is its cost. The decompiled programs (PS3RECOMP_ENG_SHADER_DUMP, one quick street run
on se3h: work/bench/gp1/shaders, manifest.txt maps fp to p<n>_ps.hlsl): f384 172 HLSL lines, 11 texture samples (6 through the
decompiler's gamma-input helper, one cube-map lookup with an explicit level), no discard or depth output; 32bc 85 lines, 4
samples; d19b 203 lines, 11 samples (3 with a LOD bias); d206 103 lines, 8 samples; 3075 76 lines, 4 samples.

## 8. The GPU pieces tried in round 1 (gp1)

- **Skip an unchanged depth decode** (section 4 item 3). Measured first with the zd check: half of the zrgba decodes (3,492 of
  7,012 on the quick street) are byte-identical to the previous decode of the same target, so ~0.25 ms of the 0.50 ms was
  there. Built exact (`PS3RECOMP_VK_ZSKIP`, a change serial per depth object: creation, clears, and every pipeline bind that can
  change depth or stencil values with it attached -- depth writes with a compare other than NEVER / EQUAL, stencil ops other
  than KEEP), and it **never fired**: every identical decode followed a pipeline that could have written the depth (the values
  came out the same). An exact CPU-side test cannot see that, and a GPU-side test costs what the decode costs (~0.1 ms). Not
  kept (patch work/bench/gp1/gp1-with-zskip.patch). The zr32 snapshots change every time (6,029 of 6,030); the three sun
  cascades' are crops (1024x1024 of a 1280x1024 zeta), so a view of the depth itself cannot stand in for them either.
- **FXAA + CAS in one pass** (item 2). Measured split: FXAA 1.00 ms, CAS 0.42, both 1.20 ms a frame (postfx profiler, quick
  street, the window). A fused pass saves the intermediate's write + read (~0.05-0.1 ms) and must compute FXAA again for CAS's
  border (+13-27 % of 1.0 ms): ~0 or a cost before the byte-exactness work. Not built.
- **What is next for the GPU (sizes from section 7; gains are estimates):**
  1. The forward pass's full-screen composites (f384 1.03 ms, 32bc 0.37, 5931 0.25, c18a 0.14) and the decal pass's d19b (0.36):
     2.2 ms in five draws. What each program spends (ISA, texture fetches, the decompiler's code for it) is the next look; a
     cheaper program must give the same bytes (decompiler-level work, proven with a dual-check kind "another pipeline for the
     same draw").
  2. The G-buffer's top programs (d206 0.84 ms in 90 draws, 3075 0.30, a7a0 0.21): per-draw cost 4-9 us.
  3. The fetch race on self-overlapping decals (d85c on the pier; fbf0 with the copies on the opening: 0 of its 823 draws
     differ, with fetch 12 of 800): a picture question, not speed (fetch stays faster: 12.2-12.7 vs 14.3-15.0 ms of GPU busy,
     rx1). The player's call: keep fetch (a few pixels at a stripe's edge vary frame to frame) or the copies for that program.

## 9. What the costly programs spend (gp2, 2026-12-01; NOTES.md "2026-12-01 GPU frame round 2")

Measured with a new diag, `GP2_PSTATS` builds (engine/libs/video/vk_pstats.inc): `PS3RECOMP_VK_PSTATS=<dir>` builds every
engine pipeline with VK_KHR_pipeline_executable_properties' capture flags and writes RADV's statistics, NIR, ACO IR and the
ISA of each variant. Mesa 26.2.0-devel, RADV VANGOGH (8 CUs = 16 SIMD32s), ACO; fragment shaders are compiled as 64-wide waves.
Quick street, Deck preset (work/bench/gp2/pssum-deck.txt). The ms are gp1's / gp2's =3 tables at GPU auto (~730 MHz).

| fp | ms a frame | draws | instr | VALU | VMEM | transc. | VGPR | waves / SIMD | cycles a wave (ACO) | bound by |
|---|---|---|---|---|---|---|---|---|---|---|
| f384 (forward composite) | 1.03 | 1 | 440 | 337 | 10 | 33 | 40 | 24 | 674 | ALU (13 pow) |
| d206 (G-buffer) | 0.84 | 90 | 189 | 141 | 7 | 1 | 32 | 32 | 282 | texture / ROP |
| 32bc (forward composite) | 0.37 | 1 | 161 | 112 | 3 | 4 | 32 | 32 | 224 | ALU + its own target's read |
| d19b (decal mesh, 922 vertices, 4 targets) | 0.36 | 1 | 756 | 623 | 10 | 49 | 40 | 24 | 1248 | ALU on ~1/4 of the screen |
| 3075 (G-buffer) | 0.30 | 77 | 142 | 104 | 3 | 4 | 32 | 32 | 208 | texture / ROP |
| 5931 (forward composite) | 0.25 | 1 | 90 | 54 | 4 | 1 | 24 | 32 | 108 | texture / bandwidth |
| a7a0 (G-buffer) | 0.21 | 23 | 214 | 160 | 7 | 1 | 32 | 32 | 320 | texture / ROP |
| c18a (forward composite) | 0.14 | 1 | 348 | 257 | 6 | 8 | 32 | 32 | 514 | ALU on ~1/4 of the screen |

- **No program spills, none uses scratch**, VGPRs 8-40, 24-32 waves a SIMD: occupancy is not what bounds them.
- **Their textures** (PS3RECOMP_ENG_TEXSTATE and a GP2_DIAG per-program log): f384, 32bc, 5931 read the frame's 1280x720
  A8R8G8B8 targets point-sampled (filter 0x01012000), plus small cubes / 1x1s / a 1024x8 ramp; the G-buffer programs (d206,
  3075, a7a0) and d19b read DXT1 / DXT5 textures of 256-1024 texels, mipmapped, trilinear (0x02062000; d206 with ctl0
  0x80078020, an anisotropy bit). d19b is not a full-screen draw (gp1's "one draw a frame"): one decal mesh of 922
  vertices into the G-buffer targets.
- **How the HLSL reaches the GPU:** glslang's HLSL front end, built without SPIRV-Tools (deps/glslang-install-linux), so
  `disableOptimizer = false` runs no pass; the decompiler's `float4 r[48], h[48]` arrays arrive as function-local arrays and
  NIR splits them into SSA values completely. The way the code is emitted is not a lead.
- **f384** is ALU-bound: at 1000 MHz the model (14,400 wave64s at 1280x720, 674 cycles each, 16 SIMDs) gives 0.61 of its
  0.80 ms. 26 of its 33 transcendentals are 13 `pow`: the gamma decode `_rsx_gamma_input` on tex0 (rgb), tex2 (b), tex8 (rgb,
  an 8x8 A8R8G8B8 cube, linear) and tex9 (rgb, a 128x128 DXT1 cube, an explicit level), and the sRGB output `_rsx_srgb_output`
  (rgb). A decode channel is 9 instructions with 2 transcendentals, ~30 cycles a wave64.
- **Diag stubs** (`GP2_DIAG` builds, `PS3RECOMP_GP2_STUB`; wrong pictures, never shipped): without the decode's pow f384
  takes 0.87 ms instead of 1.03 (-0.16); without the output's pow 1.00 (-0.04).
- **Exact options for that ALU, and why not:** a 256-entry table gives the decode's exact value only for an 8-bit input read
  without filtering: tex0 and tex2 (4 of the 10 decode channels; at most ~0.06 ms before the lookups' own texture cost);
  the cubes are filtered, and the output feeds a blend (the blend sees more than 8 bits). **Inexact:** a hardware sRGB view
  (decode before the filter) for every decoded unit would save up to the stub's 0.16 ms; not built, its max difference not
  measured.
- **The wave size** (RADV_PERFTEST=pswave32 for a test, every fragment shader 32-wide), LABELLED manual 1000 MHz arm, 2+2
  runs: f384 0.796 / 0.796 -> 0.705 / 0.710 ms; every other scene program within the runs' spread (+-0.03 ms); the
  full-screen post programs slower (the sun mask 55295a0f6cc1985b +0.057, 136d0d1989147bd8 +0.019) and the backend's passes
  slower (=2: AA / CAS 0.858 -> 1.096, the depth decodes 0.653 -> 0.842, light +0.05, SSAO +0.06): GPU busy 12.48 -> 13.11.
  At GPU auto the clock rose with it (732 / 692 -> 755 / 771 MHz), which is why the fixed-clock arm decides. So 32-wide only
  per program: f384 (section 11).

## 10. The pso check: another pipeline for the same draw (gp2)

`PS3RECOMP_VK_DUAL=pso | pso0 | psot` (RX1_DUAL builds; vk_dual.inc, vk_wave32.inc, rsx_draw_engine.c eng_dual_draw):
- **Selection:** any engine draw (fbf*'s selection without its "samples its own target" test; `_FP` / `_STRIDE` / `_CAP`
  as there). `_FP` is now exact: sink_end takes a new draw serial before it asks for the program, so the program is the
  draw's own (before, it was the previous draw's memo: gp1's "approximate").
- **The two runs** as fbf's (the frame's way first and kept; attachments copied aside, put back, compared, the frame's result
  put back; the digest of each run's first backend draw; restores compared). The second run asks the backend for the OTHER
  pipeline of the same engine pipeline (vk_dual_pso_alt, thread-local: the pipeline workers keep building the frame's):
  **pso** every gp2 pipeline piece the other way (PS3RECOMP_VK_PS_WAVE32: the driver's 64-wide waves where the frame runs
  32-wide), **pso0** the frame's pipeline again, **psot** the frame's pipeline with colour target 0's red not written. Those
  pipelines are built then and there and kept apart (destroyed with the engine pipeline).
- **gp1's re-run artefact fixed:** run 1's index decode appends its references after the draw collection's counts (dc_push_ref),
  and run 2 used to decode the draw's indices again behind them ("source refs 3 -> 6": 11-23 % of the decals and every
  full-screen triangle were excluded). eng_dual_draw now puts the draw collection's counts (refs, source refs, cuts, vertices,
  remap flag, fetch flag) back as the guest's draw left them before run 2: **0 excluded** in every pso run (and the fbf kinds
  gain the same).
- **Proof both ways** (quick street, Deck preset, every f384 draw, `PS3RECOMP_VK_DUAL_FP=f384f111ad5956ba _STRIDE=1`):
  pso0 1,533 draws, 1.41 Gpx: 0 differ, 0 excluded. psot 1,470 draws: **all 1,470 caught** (1,307 M px; max 255 in red, and 1 in
  green / blue: probably RADV exports at another precision with a partial write mask; not looked into).
- **pso, f384 32-wide vs the driver's 64-wide** (section 11): quick street 1,535 draws (1.41 Gpx), the plaza 7,091 (6.54 Gpx),
  the player's settings copy 1,795 (1.49 Gpx), the opening 15,520 (14.3 Gpx): **0 px differ** in colour, depth and stencil,
  0 excluded. What it sees: every f384 draw's attachments in full; not: other programs (their pipelines are unchanged).
- **pso with every guest program 32-wide** (`=all`, a test, not shipped), street, one draw in 16: 7,501 draws, 2 differed (one
  draw each of the G-buffer programs 16c8f03daf63c4ac and d8be777a85b02b1a, consecutive instances, ~200 px each with depth);
  the same run again 7,278 draws 0 differ, and pso0 =all 7,287 draws 0: a one-off between the two runs of a draw (the scene
  is frame-stepped, so a wave-size effect would have come back at the same draw), not the wave size.

## 11. The piece kept: f384 as 32-wide waves (gp2): `PS3RECOMP_VK_PS_WAVE32`

- **What:** the guest fragment programs on a list run as 32-wide waves where the driver offers it (VK_EXT_subgroup_size_control
  with the fragment stage in requiredSubgroupSizeStages; RADV on the Deck: sizes 32-64). Default list: f384f111ad5956ba, the
  forward pass's full-screen composite. RADV compiles fragment shaders 64-wide on RDNA2, whose SIMDs are 32 lanes: a 64-wide
  wave issues each vector instruction twice. The per-lane code is the same, so the bytes are the same (section 10's pso).
- **How:** rsx_draw_engine.c eng_w32_mark puts the comment line `// ps3recomp-wave32` first in a listed program's HLSL (a plain
  call in eng_pipeline_get, which keeps its PGO profile); rsx_hlsl_to_spirv adds `OpSourceExtension "ps3recomp-wave32"` to that
  program's SPIR-V (a debug instruction: the driver compiles the same code); the backend (vk_wave32.inc) sets the engine
  pipeline's w32 from the text and the pipeline prewarm's from the cached words (vk_pw_module -> vk_w32_words), and
  vk_eng_variant_build chains VkPipelineShaderStageRequiredSubgroupSizeCreateInfoEXT {32} into a marked pipeline's fragment
  stage. Every other pipeline is built as before. The extension needs a Vulkan 1.1 instance: the instance asks for 1.1 only
  while the switch is on and the loader has 1.1; a failed vkCreateDevice drops the extension first.
- **Switch:** on by default; `=0` = before (a 1.0 instance, no extension, no program marked: the SPIR-V and every pipeline as
  before); `=all` every guest program (a test: the blur / DOF / sun-mask programs get slower, section 9); `=<hex list>`.
- **Why only f384:** RADV_PERFTEST=pswave32 at a fixed 1000 MHz (section 9): f384 -0.09 ms, every other scene program within
  the runs' spread, the full-screen post programs and the backend passes slower.
- **Pixel proof** (section 10's pso kind, every f384 draw): quick street 1,535 draws, the plaza 7,091, the player's settings
  copy 1,795, the opening 15,520: 0 px differ (colour, depth, stencil), 0 excluded.
- **GPU time** (CP1_GPU_DIAG build of the same tree, quick street frame-stepped, the panel's 1280x800 fullscreen, the Deck
  preset, =3; `=0` vs default, 2 + 2 runs, alternating):
  - LABELLED fixed 1000 MHz: f384 0.796 / 0.794 -> 0.706 / 0.708 ms (-0.088, -11 %); every other category within +-0.01 ms;
    GPU busy 12.42 -> 12.34. The other passes (=2, one run each): light, SSAO, AA / CAS, depth decodes, the blur / DOF post
    passes, shadows all within +-0.03 ms (the G-buffer's +0.1 is the scene: 1,626 vs 1,758 draws a frame in those two runs).
  - GPU auto: f384 1.014 / 0.966 -> 0.908 / 0.898 ms (clocks 736 / 737 vs 733 / 717 MHz). One =0 run drew fewer G-buffer
    draws (d206 62 a frame instead of 88-90), so its busy (14.65) is not like-for-like; the others 15.51 / 15.64 / 15.51.
- **fps** (the candidate gp2c = this piece on, vs hd14; STEAM_DECK_PERF.md section 6 "gp2"): the sitting +0.56 % (SE 1.03,
  6 rounds), the 1080p copy +0.51 % (SE 0.48, 3 rounds): within the noise, as ~0.09 ms of a 15-16 ms GPU frame must be. Kept
  because it is exact.

## 12. The pier-stripe decal's fetch race (gp2): `PS3RECOMP_ENG_FBF_RACE` (off by default)

- **The race** (gp1, section 8 item 3): under framebuffer fetch (PS3_RSX_FBF1X_RADV) a decal draw reads its own targets
  through input attachments while it writes them; the by-region barrier sits between draws. One decal program draws
  triangles that overlap inside one draw (fp d85c140c710de801, the painted stripes on the pier): a fragment can read, at a
  pixel, what another triangle of the same draw is writing there, or not, by the GPU's timing. gp1: fetch vs fetch 12 of its
  800 checked draws differed; with the copies 0 of 823.
- **The fix:** rsx_draw_engine.c eng_fbf_race_gate (a plain call in eng_fbf_candidate, which keeps its PGO profile): a
  program on the list is no fetch candidate, so its units take the per-draw target copies (one copy of each target it reads,
  taken before the draw). `=1`: the list d85c140c710de801; `=<hex list>` another list; unset / `=0` = before (it fetches).
- **Not taken:** detecting the self-overlap in general (it is in screen space, after the vertex program, which the CPU does
  not run; the check's fbf0 kind finds such programs); fragment-shader interlock (RADV offers it through POPS, but an earlier
  fragment's colour reaches memory through the colour cache after its wave ends, so an input-attachment read inside the
  ordered section still races); one draw per triangle with a self-dependency barrier between them (a drain per triangle).
- **Proof** (the opening, real clock, the Deck preset, check build): fbf0 15,243 draws (10,878 with fetch), 36.2 Gpx, **0
  differ**, 0 excluded, d85c's 1,460 checked draws all on the copies; fbf (vs the other way) 9,760 draws: d85c 1,284 draws 0
  differ; one draw of another decal, 253fa4c8bfc0f2ad, differed (1 of ~113 checked, ~1,100 px on each of its 3 targets).
- **253fa4c8bfc0f2ad, every draw on the opening:** fetch vs fetch 1,704 draws, 0 differ (no race); fetch vs the copies 1,685
  draws, **2 differ**. It is the "PIER13" lettering on the pier's sign: with fetch the letters are drawn; in those 2 draws the
  copies' run left the sign as it was before the draw (dumps work/bench/gp2/dumps/gp2c-opfr). So the per-draw copies miss this
  decal about once in 800 draws -- not looked into (the snapshot or its view in that draw, or the check's second run). It
  matters for `PS3RECOMP_ENG_FBF_RACE=1` and `PS3RECOMP_ENG_FBFETCH=0`; the shipped default (fetch) draws the sign.
- d85c is drawn only on the pier (the opening from ~120 s on, ~1.6 draws a frame); never on the quick street or the plaza
  (there the fix costs nothing).
- **The cost** (one opening run each, GPU auto, =2 on a CP1_GPU_DIAG build; the pier = the 5 s blocks from 140 s): the passes
  into the G-buffer targets 2.78 -> 3.55 ms a frame and their gaps (the copies) 0.11 -> 0.53: ~+1.2 ms of GPU work a frame,
  a render-pass break and three full 1280x720 copies per d85c draw. Under auto the governor answered with the clock (696 ->
  985 MHz while busy, GFX 2.00 -> 2.78 W, the CPU's watts 9.85 -> 8.87), so GPU busy stayed 13.3 ms.
- **Default: OFF** (a measurable cost; the player decides): unset / `=0` fetch as before, `=1` the list above.

## 13. What is next for the GPU (gp2's view after round 2)

First, a picture item: the per-draw copies path misses the "PIER13" sign decal (253fa4c8bfc0f2ad) in ~1 of 800 draws on the
opening (section 12): find why before anyone turns PS3RECOMP_ENG_FBF_RACE on.


The programs the brief named have no more exact savings of size: f384's remaining ALU is the texture gamma decode and
the sRGB output (exact only as a table for its two point-sampled 8-bit inputs, ~0.06 ms at most before the lookups' cost;
a hardware sRGB view would be inexact, up to ~0.16 ms); the G-buffer programs and 32bc / 5931 are bound by texture and
bandwidth (DXT, trilinear, three RGBA8 targets), not by code a rewrite could shorten; d19b and c18a cover ~1/4 of the screen.
Unexamined, by size at 1000 MHz (=2, gp2m2-0): the full-screen post programs into 0x003B0000 / 0x00734000 (blur, DOF, glow,
the sun mask: 1.45 ms), the backend's light pass (0.96), AA / CAS (0.86), SSAO (0.69), the depth decodes (0.65) and the
shadow maps (0.66). The 32-wide experiment says the post programs and the backend passes are texture-bound too.
