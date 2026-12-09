# Edge geometry on the GPU (`PS3RECOMP_EDGE_GPU`): map and design (step 1)

Agent edge1, 2026-11-23, branch `edge-gpu` (from `deck-perf` 646cad5). Step 1 only: nothing of the GPU path is built.
**Step 2 part A (agent edge2, the same day) built it: section 8** (what was built, where it differs from this design, the
results: bit-exact in check mode, +7.3 % on the street and +6.7 % on the plaza route in mode 1). **Parts B and C (agent
edge3, the same night) took the job's stream DMA and its index work: section 9** (caches validated by write tracking,
still bit-exact; B + C +2.0 % over part A on the street; the PGO-retrained candidate edge3c +8.3 % over the installed
build on the street). **What is left of Edge on the CPU (agent sz3, 2026-11-24): section 11** (5.4 ms a frame of job
223 in mode 1: control code 1.6, plan and lookups 1.45, runtime ~1.6; step 2 can reach ~3-4 ms of it; job 218's matrices
are read by the game logic too, so they stay on the CPU). **Part D, job 223's loop as native code (agent fe1, 2026-11-24):
section 12** (a native chunk at the loop head makes ~99 % of the segments from guest memory, byte for byte; the last
output format on the GPU too; job 223 5.4 -> 2.0 ms of pool CPU a frame; all of it together ~+1 % at the frame (edge5d vs the build before, one sitting; the pool 2.4-3 ms lighter), one switch a piece (12.3,
12.7); only the odd draws' meshes stay on the SPU path, by choice).
Working notes and raw numbers: work/bench/NOTES.md, "## 2026-11-23 Edge on the GPU, step 1 (agent edge1)".

Conditions of every number below unless noted: Steam Deck OLED, the Deck preset (work/bench/zone2/settings-deck-default.ini,
mesh trimming off = the default), HUD on, GPU 1100 MHz, PROF=ours (play.sh's defaults: 4 job threads, PRIO 1, R8 3,
recording worker), frame-stepped clock, the quick street (guest 4-20 s) and the plaza (guest 16-100 s). Builds: hd6c
(installed module mg5r, engine mg6r) and edge1d (HEAD's engine + the diagnostic below, same module).

## 0. The answers in brief

1. **Pipeline.** Job 223 claims mesh segments one at a time from a per-batch work queue (an atomic counter in main
   memory), fetches each segment's descriptors and streams by DMA, then per segment: initialise (0x7198), decompress the
   vertices (0x4448), skin them (0x5490 + 0xD0A8), push shadow casters along their normals (0x41F8), decompress the
   indexes (0xD030 -> 0xC7B8), cull (0xA798, a no-op with mesh trimming off), allocate output space in its SPU's ring in
   RSX local memory (0x6E08 + 0x7860), PUT the u16 indexes (0x7570), compress the vertices to the RSX formats (0x9780 ->
   0x99E8/0x9C20 for "float3 + two X11Y11Z10", 0x9950 for "float3") and PUT them (0x76C0), and write the segment's RSX
   commands into its command-buffer hole (0x7B70, 0x6A40, inline, 0x7EC0). **0x9C20 is the per-vertex loop of the
   format-1 output compression** (position copy + two 11-11-10 packs).
2. **Output side.** The SPU job writes the RSX commands itself: each segment has a hole in a main-memory command block
   (EA in its work record), which the SPU overwrites with one fenced PUT: vertex array formats/offsets for the attributes
   Edge makes (0, 2, 9), invalidate vertex cache, index array address, BEGIN / DRAW_INDEX_ARRAY / END, a semaphore
   release that tells the SPU how far the RSX has read its ring, and a NOP filler. Until then the hole holds a park (a
   jump to itself; inferred from the engine's FIFO walker, not dumped), so the RSX cannot run ahead of the job. The PPU writes no Edge command. The ring is reused under a
   label protocol (labels 0x800-0x840, one per SPU).
3. **Other readers.** None found: the output lives in RSX local memory (0xC15E0000-0xC1D60000), no recorded job of eight
   other modules (2,700 recorded jobs) reads local memory, and the only consumer in the command stream is the RSX. The
   inputs are another matter: the skinning matrices are written by job 218 (Edge Animation) each frame.
4. **Cost.** Edge = 17.8-18.5 ms of pool CPU a frame on the street (18.0 in the 1280x800 run), 16.7-18.1 on the
   plaza (16.7 at 1280x800); sz2's 13.8 ms was hd5c with the player's settings and ~320 segments a frame, today's Deck
   preset runs ~510-600. Math (decompression, skinning, normal offset, index decompression) ~8 ms, output compression
   ~2.4 ms, the job's own DMA / ring / command code ~2.6 ms, the SPU runtime and runner (DMA engine, channels,
   dispatch; by difference) ~4-5 ms. And on the RSX thread: the Edge draws cost **3.2-3.7 ms a frame** (27-28 % of
   its draw time; ~2 ms of it vertex/index fetch, 0 vertex-cache hits). ~100-118 k vertices, ~140-168 k triangles,
   ~2.4-3 MB in and ~2.7 MB out a frame. Details in section 4.
5. **Design.** Keep the job's control flow (claims, descriptor GETs, ring allocation, label protocol, the hole's
   commands, completion) exactly; replace its per-vertex work by a snapshot of each segment's inputs and a record for
   the GPU; a compute pass makes the vertex attributes in the draw engine's own decoded layout; the draw engine binds
   them as a second vertex binding for the draws whose arrays point into the rings, and keeps fetching the rest (which
   then hit its vertex cache). Culling is already off by default and stays off. Mode 2 runs both and compares.
6. **Step 2.** ~16-25 working days for stages A-C, in pieces that build and measure on their own; the first (stage A: the GPU makes the
   vertices, the CPU keeps the indexes and the input DMA) carries most of the gain: ~9-10 ms of pool CPU and ~1.5-2.5 ms
   of RSX thread a frame. Section 6.

## 1. Edge's pipeline in job 223

### 1.1 The job and its loop

- Module `jobmod_d0d15ec83992_ea2a0` (image 223), loaded at LS 0x4000, 46,800 bytes, entry 0xE2A0 (WWS crt0: PIC
  setup, constructors, `br 0x6238` -> main 0x5E98). Kicked by the Edge kicker thread (ppu8) at the frame start (sz1);
  ~26 jobs a frame on 4 pool threads, ~690 us each live.
- main (0x5E98): two LS buffers / tags from the WWS job API (the table at LS 0xF6B0), then a loop per segment:
  1. `0x5210` ring free space: GETLLAR of the SPU's ring line + a GET of the RSX label word (section 2) -> free bytes.
     With less than 48 KB free the job ends early (the remaining segments go to the next job).
  2. `0x5428` -> `0x5398`/`0x53A0`/`0x53B8`/`0x5400` **claim the next segment**: GETLLAR/PUTLLC on a 128-byte work-queue
     line (h0 = h1 = segment count, h2 = next index, word 3 = base EA of the 32-byte work records); index -> record EA
     = base + 32 x index. 0 = queue empty -> leave. (edge_watch.c calls this loop "the output-slot allocation": it is
     the work-queue claim. Several queues per frame, one per Edge batch: e.g. lines 0x00A94380, 0x00A94400.)
  3. `0x4DF8` the segment's descriptors (sync GETs of the 32-byte work record, the 80-byte spuConfigInfo, the
     24-byte format info), and the two DMA lists of its streams (`0x4030` adds list elements, split at 16 KB).
  4. GETL of list 1 (vertex streams, viewport info, position offsets, format descriptors) and list 2 (output format,
     indexes, the slices of the matrix palette, skin weights).
  5. `0x5740` **the segment driver** (below).
  6. A time budget (decrementer against a value in the job's parameters): the job yields when spent.
  At the end `0xE3E8` atomically adds 1 to a completion counter (line 0x00A93F00) and returns to the job manager.
- Every job runs the same code; there is no per-pass variant. Shadow passes and the main view differ only in the
  segment's formats (section 1.4).

### 1.2 Per-segment inputs

| Item | Size | Where (example EA) | Content (observed) | Written by |
|---|---|---|---|---|
| Work record | 32 B | 0x47E3xxxx (queue base + 32 i) | +0 hole EA (0x40Axxxxx), +4 spuConfigInfo EA, +8 matrix palette EA (0x49xxxxxx), +0x0C (usually 0), +0x10 format info EA, +0x14 viewport info EA, +0x18 half-float normal-offset weight (0 or 0x2E66 = 0.1), +0x1A cull flags, +0x1C/+0x1E small counters | PPU, per frame |
| spuConfigInfo | 80 B | 0x42Axxxxx / 0x473xxxxx | flags / uniform-table count, hole size / 16, input / secondary / output / delta format ids (0xFF = custom), indexes + skinning flavor (0x33 nearly always), matrix format, numVertexes, numIndexes, then the segment's stream EAs and sizes (indexes, vertexes A, vertexes B, skin weights, matrix-palette slices as offset/size pairs, the position offsets EA) | static (mesh data) |
| Format info + descriptors | 24 B + 3 x 16-32 B | 0x4726xxxx | the custom formats: input A (stride 9: u16 x 3 "fixed point" position, 24-bit unit-vector normal), input B (stride 3: 24-bit unit-vector tangent), output (stride 20 / 16 / 12, below), position bit counts (10.6) | static |
| Vertex stream A / B | 9 / 3 B per vertex | 0x414xxxxx-0x474xxxxx | compressed vertices | static |
| Indexes | ~0.3 B per index (e.g. 112 B for 351) | | flags, 2-bit triangle codes, bit-packed delta-coded vertex numbers (flavor 3); they expand 6-7x into the u16 list | static |
| Skin weights | 8 B per vertex (4 x weight byte + bone byte) or 1 B (one bone) | | | static |
| Matrix palette slices | 48 B per matrix (3 x 4 floats, BE) | 0x497xxxxx-0x4A2xxxxx | ~0.5-0.9 KB a segment | **job 218 (Edge Animation)**, per frame: 76 % (street) / 96 % (plaza) of the matrix GETs fall inside ranges that the recorded 218 jobs of the same run PUT (only 1 job in 37 recorded) |
| Position offsets | 16 B | | int32 x 3 added to the u16 positions | static |
| Viewport info | 128 B | 0x4950D6xx | scissor 0,0,1280,720, depth range, matrix, viewport scales/offsets (the cull's; PS3RECOMP_EDGE_VP scales it) | PPU, per pass |

All inputs are main memory (0x4xxxxxxx). The static ones are mesh assets loaded with the level. The matrices change
every frame and are read by the Edge job of the next frame's start, so they must be snapshotted at job time (the GPU
runs a frame later and job 218 rewrites them).

### 1.3 The stages of a segment (0x5740)

| # | Stage | SPU address | Inputs (LS) | Outputs (LS) | Code today |
|---|---|---|---|---|---|
| 1 | Initialise the Edge context | 0x7198 | spuConfigInfo, format info | context S (~0x1B0 B), LS buffer layout | lifted |
| 2 | Vertex decompression | 0x4448 (generic attribute loop 0x44F8-0x4D18) | stream A (+B), position offsets, bit counts, the unit-vector table at 0xF380 | uniform tables (float4 per vertex): position (S+0x5C), normal (S+0x60), tangent (S+0x64) | **native** (edge223_native.c edge_dec_core; the custom pair only, else the lifted loop) |
| 3 | Wait for DMA list 2 | 0x58B0 | | | lifted |
| 4 | Skinning | 0x5490 (matrix count, setup) + 0xD0A8 | matrices (48 or 64 B), weights, the uniform tables | blended matrices (scratch, 48 B per vertex), skinned position / normal / tangent; renormalised (frsqest + fi) unless type 1/4; cofactor transform for non-uniform types 3/6 | 0x5490 lifted, 0xD0A8 **native** |
| 5 | Normal offset (when the record's half > 0) | 0x41F8 | position, normal, weight w | position = fma(normal, -w, position) | lifted |
| 6 | Index decompression | 0xD030 -> 0xC7B8 (flavors 2/3; others use the stream as is) | compressed indexes | u16 triangle list (S+0x50) | **native** (6 % of calls decline to the lift) |
| 7 | Culling | 0xA798 (transform 0xA3C8) | positions, viewport info, indexes | compacted index list + count | native; with mesh trimming off (default) the r4 = 0 path: no transform, the count copied |
| 8 | Output size + ring allocation | 0x6E08, 0x7860 (0x6608, 0x68C0) | count, stride | allocation (EA, RSX offset) | lifted; GETLLAR/PUTLLUC of the SPU's ring line (section 2) |
| 9 | Output indexes | 0x7570 (0xE478) | u16 list | PUT to the ring | lifted |
| 10 | Vertex compression | 0x42E8 -> 0x9780 dispatch: format 0 = 0x9950 (float3, stride 12), format 1 = 0x99E8/**0x9C20** (float3 + 2 x X11Y11Z10, stride 20), 2/3 = 0x9D18/0x9FD8, custom = function pointer or 0x8458 | uniform tables | packed vertices (LS) | lifted (the native 0x99E8 exists but is not hooked: no gain in the replay) |
| 11 | Output vertexes | 0x76C0 (0xE478) | packed vertices | PUT(s) of up to 16 KB to the ring | lifted |
| 12 | RSX commands | 0x7B70 (begin), 0x6A40 (vertex arrays by output format), inline in 0x5B18-0x5E90 (invalidate, index array, draw packets of <= 256 indexes), 0x7EC0 (end: semaphore, NOP fill, GETF + PUTF) | allocation, formats, count | the hole (section 2.3) | lifted |

The X11Y11Z10 pack (format 1) per component: fma(v, scale, bias) with scale 0x3F7FE000 / 0x3F7FC000 and bias
0xBA000000 / 0xBA800000, converted with truncation and saturation (edge223_native.c k_enc_scale / k_enc_bias).

### 1.4 What the street and the plaza use (job recordings of 300 jobs each, mesh trimming off)

| | Street (4,394 segments) | Plaza (6,084 segments) |
|---|---|---|
| Input formats | custom A+B in 99 %, 1-1.5 % custom A + format 6 | same |
| Indexes / skinning flavor | 0x33 99 %, 0x30 1 % (the ~1 % of segments without a skinning call) | same |
| Output: float3 pos + X11Y11Z10 normal (attr 2) + tangent (attr 9), stride 20 | 58 %, 261 vertices, 386 triangles a segment | 51 %, 156 / 221 |
| Output: float3 pos only, stride 12 (shadow casters, with the 0.1 normal offset) | 41 %, 217 / 310 | 49 %, 131 / 182 |
| Output: pos + normal, stride 16 | 1 % (tiny segments) | 0 % |
| Per segment GET / PUT | 6.6 KB / 6.4 KB | 4.4 KB / 3.7 KB |

So one input format pair, three output formats and the skinning types the native kernel already handles (1-4 bones,
renormalised or not, cofactor or not; 48-byte matrices) cover all but a handful of segments. Anything else can stay on
the CPU path per segment.

## 2. The output side

### 2.1 Output space: five rings in RSX local memory

- One ring per SPU index (5): 0xC15E0000, 0xC1760000, 0xC18E0000, 0xC1A60000, 0xC1BE0000, 1.5 MB each (to
  0xC1D60000). Each has a 128-byte info line in main memory at 0x00A94000 + 0x80 x spu: start EA, start RSX offset, end
  EA, current EA, -, the label EA (0x20000800 + 0x10 x spu = GCM label 0x800-0x840), the last label value read.
- Allocation (0x7860): GETLLAR of the line, current += size (rounded to 128 B), PUTLLUC (unconditional: only this SPU
  index uses its line). Size = vertexes (stride x n, 16 B aligned) + indexes (2 B, 8-aligned count).
- Reuse: the RSX writes the label with the end of each segment's allocation when it passes the segment's hole
  (semaphore release in the hole). Before wrapping, the SPU GETs the label to see what the RSX has consumed; with less
  than 48 KB free the job ends instead of waiting.

### 2.2 What goes to memory, per segment

1. PUT the u16 indexes to the ring (ch 0x20, 2.1 KB on the street).
2. PUT the packed vertices (ch 0x20, chunks of 16 KB; 4.1 KB).
3. GETF of 4 bytes just past the vertices (a fenced read: orders the hole's PUT after the data).
4. PUTF of the hole (ch 0x22, 144-256+ bytes, mostly 160-176).

### 2.3 The hole: the SPU writes the RSX commands

The PPU builds the frame's command blocks with one hole per Edge segment (its size is in the spuConfigInfo: 0x0A x 16
= 160 bytes = the PUT). Until the job writes it, the hole holds a self-JUMP and the RSX parks there: inferred, not dumped
(the engine's FIFO walker handles such parks, and the SPU PUT into IO-mapped memory is copied top-down so that the park
word is replaced last: spu_dma.h `spu_put_copy` "the FIFO walker never decodes a command segment an SPU is still
writing over the park it waited on", cellGcmSys.c "parked on a self-JUMP"). Parks are rare: 8-56 in 30 s (< 0.04 a frame, GCM_PARK_STATS): the jobs are
done long before the RSX reaches their holes. A recorded hole (street, format 1):

    00041740 00001432   SET_VERTEX_DATA_ARRAY_FORMAT[0]  stride 20, float x 3
    00041680 0172E6C0   SET_VERTEX_DATA_ARRAY_OFFSET[0]  local 0x0172E6C0 (the ring)
    00041748 00001416   FORMAT[2]  stride 20, CMP (X11Y11Z10) x 1      00041688 0172E6CC  OFFSET[2] = +12
    00041764 00001416   FORMAT[9]  stride 20, CMP x 1                  000416A4 0172E6D0  OFFSET[9] = +16
    00041714 00000000   INVALIDATE_VERTEX_FILE
    0008181C 0172E400 00000010   SET_INDEX_ARRAY_ADDRESS (ring) + DMA (local, u16)
    00041808 00000005   BEGIN triangles
    40081824 FF000000 5E000100   DRAW_INDEX_ARRAY (non-incrementing): 256 from 0, 95 from 256
    00041808 00000000   END
    00041D6C 00000800   SET_SEMAPHORE_OFFSET 0x800 (this SPU's ring label)
    00041D74 C172EF00   TEXTURE_READ_SEMAPHORE_RELEASE = end of this segment's allocation
    402C0100 ...        NOP (method 0x100, non-incrementing) over the rest of the hole

The draw's other attributes (3 = colour, 8 / 10 = texture coordinates 0 / 2 in the RSX's naming; 9 is Edge's tangent
in texture coordinate 1) come from the PPU's commands before the hole and point outside the rings; Edge writes only
the attributes of its output format. The counts the RSX draws are the
job's (with culling on, the compacted count; off, numIndexes).

### 2.4 Ordering, labels, semaphores

- RSX after the job: the park at the hole (hard), plus the fence (GETF / PUTF) so the commands land after the data.
- Job after the RSX: the per-SPU ring labels 0x800-0x840 (the RSX's read position), read at ring-space checks.
- Jobs among themselves: the work-queue lines (claims), the ring lines (per SPU), the completion counter (0x00A93F00).
- The PPU: builds the work records, the holes and the queue lines; who waits for the completion counter was not
  traced (not needed: the GPU path keeps it).

### 2.5 What this decides

The job owns everything the RSX sees of a segment (addresses, counts, the draw, the label), and the RSX never reads the
ring before the job wrote the hole. So the GPU path can keep the hole, the ring allocation and the labels exactly as
they are and change only where the vertex data comes from: the ring offsets in the hole become the keys of the
GPU-made data. No PPU change, no new label, no command patching.

## 3. Does anything else read Edge's output?

- No SPU job: GETs of every recorded job of modules 204, 208, 210, 211, 213, 216, 218, 220 (2,700 recorded jobs,
  203,000 GETs; today's street and plaza recordings of 218 among them): none from RSX local memory.
- No PPU code was traced, but the rings are RSX local memory (uncached and slow for the PPU on the real machine),
  rewritten continuously under a label protocol only the SPU and the RSX take part in; game logic (collision,
  gameplay) uses its own data. The draw engine reads the rings through the hole's vertex/index arrays only.
- So nothing must stay on the CPU for other readers. What must stay is the job's bookkeeping (claims, ring, labels,
  commands, completion), which other agents of the frame depend on.
- Two input-side facts matter instead: the matrices are produced by job 218 during the previous frame (snapshot them at
  job time), and the static streams are shared by every frame (cacheable on the GPU).

## 4. Cost and volumes

### 4.1 Pool CPU a frame (ms), by stage

Sources: PS3RECOMP_EDGE_TSC=1 (cycles per native kernel, cumulative, over the measured window; TSC 2.8 GHz), perf
(cycles:u, whole game, 10 s of the street / 20 s of the plaza, runs edge1-st1 / -pl1; lifted functions grouped by stage,
calibrated against the TSC kernels: 1 % of the pool's samples = 0.68 ms a frame in both scenes), the runner's per-job
time (PS3_NATIVE_JOBS_STATS=5). Ranges = the runs of this round: street st1 / st2 / st4, plaza pl1 / pl2 / pl4 (st4 /
pl4 = the 1280x800 fullscreen runs; the others ran in a 1280x718 window, which changes nothing on the CPU side).

| Stage | Street | Plaza | Source |
|---|---|---|---|
| Vertex decompression (0x4448) | 2.04-2.14 | 1.89-2.04 | TSC |
| Skinning (0xD0A8 native + 0x5490 setup) | 4.62-4.73 + 0.31 | 4.24-4.56 + 0.35 | TSC + perf |
| Normal offset (0x41F8, shadow casters) | 0.23 | 0.22 | perf |
| Index decompression (0xC7B8 native + 6-7 % of calls lifted) | 0.64-0.68 + 0.07 | 0.61-0.68 + 0.09 | TSC + perf |
| Culling (0xA798) | 0.01 (with mesh trimming on: 4.81 = transform 1.11 + triangles 3.49) | 0.02 | TSC |
| **Math subtotal** | **~8.0** | **~7.6-7.9** | |
| Output compression (0x9780 et al.; **0x9C20 alone 2.2**) | 2.50 | 2.38 | perf |
| Descriptors + DMA lists (0x4DF8, 0x4030) | 0.54 | 0.59 | perf |
| Init, driver, main loop, claims (0x7198, 0x5740, 0x5E98, 0x5398) | 0.65 | 0.79 | perf |
| Ring allocation, output PUT calls, RSX commands + hole PUT | 0.89 | 1.04 | perf |
| Native entry / slow paths, crt0 / memcpy / DMA helpers | 0.50 | 0.51 | perf |
| **Edge's own code** | **~13.1** | **~12.7-13.2** | |
| SPU runtime (DMA engine, channels, dispatch) + runner, by difference | ~4.7-5.4 | ~4.0-4.9 | runner - own code |
| **Edge total (runner)** | **17.8-18.5**; 18.0 at 800p (1,228 jobs/s x 700 us at 47.6 fps) | **16.7-18.1**; 16.7 at 800p (1,353 jobs/s x 653 us at 52.9 fps) | |

So: math ~8 ms (44 %), packing ~2.4 ms (14 %), the job's DMA / descriptor / ring / command code ~2.6 ms (15 %), the
runtime under it ~4-5 ms (27 %). A 1-thread replay of the 300 street jobs runs them in 352 us each (live 653-703): about
half of the live time is contention (the SMT sibling, caches, the memory bus), which goes with the work.

### 4.2 Volumes a frame

| | Street | Plaza | Source |
|---|---|---|---|
| Segments | 500-516 | 540-598 | TSC calls (one cull call a segment) |
| Edge draws (one per segment, 1-17 DRAW_INDEX_ARRAY packets) | 261-585 by 300-frame window, 511 over st2's | 557-598 | EDGESTAT |
| Vertices / triangles drawn (all: no culling) | 102-118 k / 151-168 k | 98-102 k / 141-146 k | EDGESTAT |
| With mesh trimming on (PS3RECOMP_MESH_TRIM=1, edge1-st3) | 158 k triangles in, 41 k kept (26 %), 45 segments dropped whole | | cull counters |
| Input GETs (per vertex ~20 B of streams + weights, ~1 B a triangle of indexes, ~0.5-0.9 KB of matrices and ~0.3 KB of descriptors a segment) | ~2.9 MB | ~2.4-2.6 MB | census x segments |
| Output PUTs | indexes 0.90 MB + vertexes 1.78 MB + commands 0.09 MB | 0.85 + 1.65 + 0.10 MB | census x EDGESTAT |

The census (job recordings of 300 jobs per scene, every 37th, mesh trimming off) gives the per-segment means used here;
its own per-frame extrapolation is 20 % low on the street (a sampling effect), so the counts come from the live counters.

### 4.3 The RSX thread's cost of Edge draws (edge1d, PS3RECOMP_ENG_EDGESTAT)

| | Street (st4, 1280x800; two 300-frame windows of the walk) | Street (st2) | Plaza (pl4, 1280x800, 2,400 frames) | Plaza (pl2) |
|---|---|---|---|---|
| Draws a frame (Edge) | 7,972 (585) / 8,298 (261) | 7,815 (511) | 8,101 (557) | 8,092 (598) |
| RSX thread in sink_end: all draws / Edge draws | 13.4 / **3.92 ms** (29 %); 11.3 / **2.53** (22 %) | 13.1 / **3.66** (28 %) | 12.8 / **3.45** (27 %) | 13.2 / **3.71** (28 %) |
| of which vertex + index fetch (dc_fetch): all / Edge | 4.63 / 2.37; 3.50 / 1.58 | 4.49 / 2.23 | 3.59 / 2.08 | 3.79 / 2.23 |
| Vertex-cache hits of Edge draws | 0 | 0 | 0 | 0 |
| Attribute masks (from the rings / elsewhere) | 0,2,9 / 3,8: 45 %; 0 / -: 35 %; 0,2,9 / 3,8,10: 17 % | same | 42 % / 41 % / 14 % | same |

Every Edge draw decodes all its vertices every frame: the ring moves, so the vertex cache (keyed by the attributes'
spans) never hits, and the static attributes 3/8/10 are decoded again with them. (The diagnostic's own clock reads cost
~0.1 us a draw, ~0.05 ms of the Edge share.)

## 5. Design of `PS3RECOMP_EDGE_GPU`

### 5.1 Principles

- 0 = today's path, byte for byte (no new code runs: one int tested per hook).
- 1 = the GPU makes the vertex attributes of every segment it supports; unsupported segments take the CPU path.
- 2 = check: the CPU path draws, the GPU path runs beside it, outputs compared.
- The job keeps every side effect another agent sees: claims, ring allocation and labels, the hole's commands,
  completion, time budget. Only per-vertex work and the data PUTs go.
- Platform-neutral: the shared Vulkan backend; a backend without the capability (D3D12, Metal, a Vulkan device without
  the needed features) leaves the switch off with one log line.
- The name is taken: edge223_native.c already reads `PS3RECOMP_EDGE_GPU` (edgegpu, 2026-11-11: 1 = no cull stage, 2 =
  drop whole segments only; rejected in docs section 5: "SPU -1 %, RSX +8 points"). Step 2 renames that one
  `PS3RECOMP_EDGE_GPU_CULL` (or removes it: with mesh trimming off by default it does nothing).

### 5.2 Where the hook goes (SPU side)

The pattern of gpu_light.c / gpu_ssao.c, at the kernel level rather than the walk: the job's lifted control flow
stays, the heavy kernels change behaviour. All of them are function heads, already hooked in natives.txt (0x4448,
0xD0A8, 0xC7B8, 0xA798) or to be added there (0x41F8, 0x9780, 0x76C0; a re-lift of the SPU side, ~1 min); the segment
driver 0x5740 and main stay lifted and see the same registers and LS results:

| Kernel | Mode 1 | Kept |
|---|---|---|
| 0x4448 decompression | copy the raw streams A/B (12 B a vertex) and the position offsets into the segment's upload slot; decode nothing | the context fields later code reads (uniform-table pointers) |
| 0x5490 + 0xD0A8 skinning | copy the weights and the matrix slices (the snapshot), record the skinning type and matrix format | registers / LS as the ABI requires |
| 0x41F8 normal offset | record the weight | |
| 0xD030 / 0xC7B8 indexes | stage A: as today (CPU, native) and PUT as today; stage C: from a cache | |
| 0xA798 cull | always the no-cull path (= mesh trimming off, today's default) | the count = numIndexes |
| 0x6E08 / 0x7860 ring | **as today** (keeps the ring protocol; the offsets become the keys) | everything |
| 0x7570 index PUT | stage A: as today | |
| 0x42E8 -> 0x9780 compression | nothing | the return value |
| 0x76C0 vertex PUT | the allocation bookkeeping without the DMA; publish the segment record | allocInfo as 0x6A40 / the hole need it |
| 0x7B70 / 0x6A40 / inline / 0x7EC0 commands, hole PUTF | **as today** | everything |

The decision is per segment, at 0x4448 (the first hook a segment meets): a segment whose formats, skinning type and
sizes the GPU path supports is marked GPU on the SPU context, and the later hooks of that segment follow the mark; any
other segment runs the CPU path in full, so mode 1 never needs every shape.

The segment record (host memory, published with a release store before the hole's PUT, so before the RSX can reach
the draw): frame serial, ring vertex RSX offset (the key), vertex count, output format (attributes, stride), upload
slot offset, skinning type / matrix format / count, normal-offset weight, the decompression parameters (bit counts,
which streams). Upload slots live in a per-frame-in-flight host-visible arena (Vulkan buffer, persistently mapped;
~3 MB a frame in stage A, ~0.5 MB once static streams are cached: stage B).

### 5.3 What the GPU computes

One compute pipeline pair per batch of records (one dispatch, a workgroup per segment or per 64 vertices, a segment
table in a storage buffer):

1. Pass 1 (SPIR-V float_controls: RoundingModeRTZ + DenormFlushToZero for fp32, every op `precise`): the SPU math in
   the job's operation order: position = (u16 + offset) x 2^(b-16) through the same two conversions; unit vectors by
   the 10-bit fields through the mantissa of 1.0 and fma(m, K1, K2), the third by frsqest + fi emulated in integer ops
   (the table of edge223_native.c k_rsq_lut); blend the 1-4 matrices (weight byte x 1/255 as cuflt + fm), transform,
   cofactor for types 3/6, renormalise; normal offset; then the output pack (float3; X11Y11Z10 with the job's scale,
   bias, truncation and saturation). Output: the RSX-format words, as the job would have PUT them.
2. Pass 2 (default rounding): the draw engine's own decode of those words (BE float -> float, CMP -> x/1023, y/1023,
   z/511 through a 3,072-entry table the CPU fills with the engine's exact values: rsx_vertex_compact.c), float4 per
   attribute, interleaved per segment in a per-frame device-local "Edge vertex arena".

Cost estimate: ~100 k vertices x ~250 ops + ~3 MB read + ~5 MB written: ~0.1-0.3 ms of GPU a frame (~0.1 W).

### 5.4 The RSX thread / draw engine

- Detection: at a draw whose enabled vertex arrays include local-memory offsets inside a ring, look the vertex array
  offset up in the record table (hash of ring offset -> record; one table per frame serial). A record found = a GPU
  segment; none = a CPU segment (unsupported, or mode 0/2): today's path.
- Binding: binding 0 = the engine's usual buffer for the attributes not from the ring (texture coordinates); its
  vertex-cache key then covers only those spans, which are static: hits. Binding 1 = the Edge arena at the record's
  offset, the ring attributes at 16-byte slots. The pipeline key gets the binding-1 mask and stride (a few more
  pipelines: three output formats x the vertex programs that draw Edge meshes).
- Indexes, stage A: as today (the ring's u16 list, the engine's index path). Stage C: a GPU-resident u32 list per static
  index stream (decompressed once, cached by EA + size + content hash), bound directly.
- Synchronisation: a dispatch cannot sit inside a render pass. The backend records the pending records' dispatches
  into its own command buffer and submits it before every graphics submission that can contain their draws (a frame
  end, or a mid-frame flush), with a global barrier COMPUTE_SHADER_WRITE -> VERTEX_ATTRIBUTE_READ at the head of the
  graphics command buffer. The record for a draw is always published before the RSX reaches the hole (the park), so
  "dispatch everything published before this submission" covers every draw in it. With the recording worker
  (PS3RECOMP_VK_THREADED=1, play.sh's default) the compute command buffer is recorded on the RSX thread and submitted
  by whoever submits, in order.
- Lifetime: the arena is per frame in flight (recycled at its fence), never addressed by ring offsets, so the ring's
  reuse by the next frame cannot clobber data a late GPU frame still reads.
- The record table: one slot per ring offset (the latest record wins). The label protocol makes that race-free: the SPU
  reuses a ring offset only after the RSX passed the old segment's hole (its semaphore release is processed at walk
  time, the same moment the draw engine takes the old record into its draw), and it publishes the new record before
  the new hole. A ring draw without a record is a CPU segment (an unsupported shape, or modes 0 / 2) and reads the ring
  as today: the job wrote it. A GPU segment whose record went missing would read stale ring bytes (the job no longer
  PUTs them): a bug; a debug option of mode 1 PUTs a 16-byte signature at each GPU segment's vertex area so the draw
  engine can name such a miss.

### 5.5 Culling

Mesh trimming is off by default since 2026-11-17 (spu_patches.txt `mesh_trim`, Yahfz's patch): the job already sends
every triangle (151 k a frame on the street) and the GPU already culls back faces / clips by the RSX state. Mode 1
always takes that path, whatever PS3RECOMP_MESH_TRIM says (logged once): Edge's cull needs the transformed positions
on the CPU, which mode 1 no longer has. The counts in the hole are numIndexes, the same as today's default; the holes
are sized for the full lists. With trimming on, the job would keep 26 % of the triangles and spend 4.8 ms more a frame
(edge1-st3): not worth keeping for the GPU path.

### 5.6 Mode 2 (check)

The CPU path runs in full and draws. Each GPU-capable segment also gets its record and upload slot, and the job copies
its own LS output (the packed vertices, before the PUT) into a check slot. At the frame end the backend copies the
GPU's pass-1 output for those segments into a readback buffer; after the frame's fence the RSX thread compares word by
word: per attribute bit-exact count, max ULP (floats), max LSB (X11Y11Z10 fields), the first mismatch with its
segment's formats. Every Nth frame (default 30) to keep it cheap; `[edge-gpu] check` lines every 5 s. Stage C adds
the indexes.

### 5.7 Float rules and how close the GPU gets

- SPU single precision: fm / fa / fs / fma / fms / fnms round toward zero, denormal inputs and results are zero, no
  infinities or NaNs (exponent 255 is a normal number), fma fused. RADV on the Deck exposes shaderRoundingModeRTZFloat32
  and shaderDenormFlushToZeroFloat32 (vulkaninfo); AMD's v_fma_f32 is fused; with `precise` (NoContraction) the shader
  can repeat the job's operation order. Expected: bit-exact for every value in normal range.
- Estimates: frsqest / fi are table lookups plus integer steps: emulated bit-exactly (as edge223_native.c does).
- Conversions: csflt / cuflt with scale (exact for these ranges), cflts / cfltu truncate and saturate (explicit clamp).
- Where it can differ: values beyond 2^128 (SPU extended range; the GPU makes Inf) and NaN payloads: only garbage
  data (e.g. uninitialised matrices of hidden objects). Devices without RTZ fp32 (some Windows drivers): RTE, last-bit
  differences; mode 2 measures, the player decides (his rule: accepted when the switch is on).
- Pass 2 repeats the engine's CPU decode exactly (table-driven), so the picture equals today's whenever pass 1 equals
  the job.

### 5.8 Risks and open questions

- Integration with the draw engine is the largest piece: the second vertex binding touches the pipeline key, the vertex
  layout plan, the vertex/index caches' keys and the backend's bind path (vk_bind_vb_at), and the PGO profile of
  sink_end_body (it will need the retrain).
- The recording worker (VK_THREADED) and the submission points must order compute before graphics on every path,
  including the mid-frame flushes (readbacks, light / SSAO passes).
- Segment shapes outside the census (cutscenes, other districts: blend shapes / vertex deltas = delta format id, other
  custom formats, 64-byte matrices): per segment the CPU path takes them; how often is unknown.
- The hole's initial content is inferred from the engine's park handling and its notes, not dumped (a one-line
  diagnostic in step 2 confirms it).
- Who waits for the job-completion counter (0x00A93F00) and whether anything reads the work records after the job is
  not traced (the GPU path keeps both as they are).
- The time budget and the "less than 48 KB of ring free" exit stay; with less work a job may claim more segments: the
  ring then fills faster in time, not in bytes (unchanged sizes).
- The gain's size: the memo test (sz2) removed ~2.1 ms of Edge job time for +3.4 % (still street); stage A removes
  ~9-10 ms of pool CPU and ~1.5-2.5 ms of RSX thread. The pool's relief is not linear (contention, then slack); the RSX part
  counts where the RSX thread paces (plaza, standing views).
- Mesh trimming on + mode 1 changes what is drawn compared with trimming on + mode 0 (more triangles): by design
  (section 5.5), to be said in the menu text.

## 6. Step 2: the pieces, in the order of their gain

| # | Piece | Builds on | Can be measured by | Effort |
|---|---|---|---|---|
| A1 | Engine plumbing: record table + per-frame upload / vertex arenas; compute pipelines with float controls; dispatch-before-submit + barrier; capability report; the second vertex binding in the pipeline key and the bind path; detection of ring draws in the draw engine | - | builds; mode 1 with a stub shader drawing zeros = the plumbing's own CPU/GPU cost | 5-7 days |
| A2 | The compute passes for the census formats (custom A/B; 4-bone / 1-bone, renorm, cofactor; normal offset; outputs 12 / 16 / 20) and the decode tables | A1 | mode 2: bit-exact counts on the street / plaza | 3-5 days |
| A3 | SPU hooks for mode 1 stage A (snapshot instead of decode / skin; no compression; no vertex PUT; record) + mode 2's CPU-output copy | A1, A2 | job replays (mode 0 exact; mode 1 = the same holes and PUTs minus the vertex data); in-run A/B and abseq street + plaza | 2-3 days |
| A4 | Mode 2 checker and its report | A2, A3 | itself | 1-2 days |
| | **Stage A total: removes ~9-10 ms of pool CPU (decompression, skinning, normal offset, packing, the vertex PUT; minus ~0.3 ms of snapshot copies) and ~1.5-2.5 ms of RSX thread (the Edge draws' vertex decode; their static attributes then hit the vertex cache) a frame** | | | **~11-17 days** |
| B | No input DMA for GPU segments: hook 0x4DF8 to keep the descriptor GETs only; snapshot the matrices from guest memory; static streams uploaded once into a GPU cache (EA + size + content hash, revalidated by write tracking) | A | counters + abseq | 3-5 days, ~2-3 ms of pool CPU (the runtime's share) |
| C | Indexes on the GPU: decompressed once per static index stream, cached; no index decompression, no index PUT; bound directly | A | counters + abseq | 2-3 days, ~0.7-1 ms pool + ~0.5-1 ms of the RSX's index work (450 k BE indexes a frame converted today) |
| D | (optional) the job's remaining control code natively (claims, ring, commands) | A-C | replays + counters | 3-4 days, ~1-2 ms |

Expected frame gain of stage A: the memo test (sz2) took ~2.1 ms of Edge job time for +3.4 % (SE 0.85) on the still
street, through the main thread (-0.75 ms at the same clock: less contention on the shared cores). Stage A takes ~4-5x
that from the pool and ~2 ms from the RSX thread; the pool's part cannot stay linear (+15 %) once the pool has slack,
so +5..+10 % on the street and more where the RSX thread paces (plaza, standing views) is the working estimate. To be
measured after A3 (abseq street + plaza, in-run A/B), before B and C.

Order: A1 -> A2 -> A4 -> A3 (the checker before the switch draws anything), then the gate (street, plaza, standing,
replays, a PGO retrain), then B, C. On the staged path: yes, stage A gets most of it. The per-vertex math and the
packing are ~10.5 of the ~17-18 ms, the RSX side's ~1.5-2.5 ms comes with the same piece (the binding), and A does not depend
on the harder parts (input caching, index caching). Culling needs no stage: it is already off by default. A cheaper
CPU-only step exists and is independent: a native 0x9C20 (~2.2 ms of pool CPU, days, exact), but it is wasted work if
stage A follows.

## 7. Step-1 changes and tools

- In git (uncommitted, branch edge-gpu): engine/libs/video/rsx_draw_engine.c `PS3RECOMP_ENG_EDGESTAT=<lo>-<hi>` (bench
  only, default off: three noinline calls per draw that test one int; no branch in sink_end / sink_end_body, so their
  PGO profiles stay: the build's stale list is HEAD's 4 functions); this file; a section 6 entry in
  docs/STEAM_DECK_PERF.md.
- Not in git (work/ is ignored): work/bench/NOTES.md section; edge1-run.sh (a Deck-preset run, perf, window or
  fullscreen), edge1-chain1.sh / edge1-chain2.sh and their .out files; edge1_jrec.py (job-recording reader),
  edge1-census.py (segment census of a job-223 recording), edge1-tsc.py (Edge TSC and runner lines over a window),
  edge1-esum.py (EDGESTAT over a window), edge1-poolgrp.py + edge1-stagemap.txt + edge1-native-syms.txt (the pool's
  perf samples by Edge stage). Exe dir work/port/edge1d (engine build work/port/build-edge1d-eng + hd6c's module).
- Job recordings for step 2's replays: native/recordings/edge1-strec-jr, edge1-plrec-jr (300 x 218 + 300 x 223 each,
  mesh trimming off as recorded).

## 8. Step 2 part A: what was built (agent edge2, 2026-11-23)

Branch `edge-gpu`. Working notes and raw numbers: work/bench/NOTES.md, "## 2026-11-23 Edge on the GPU, step 2 part A
(agent edge2)". The switch is `PS3RECOMP_EDGE_GPU`: 0 (default) off, 1 the GPU makes the vertices, 2 check.

### 8.1 Pieces

| Piece | Where | What |
|---|---|---|
| Switch, upload ring, record table, check queue, report | engine/libs/video/rsx_edge_gpu.{h,c} | the module's interface (`rsx_edge_gpu_api()`, one new module import), the draw engine's lookup, 5 s `[edge-gpu]` lines |
| Compute pass | engine/libs/video/vk_edge.inc, vulkan/rsx_vk_edge.comp (+ generated rsx_vk_edge_glsl.h) | per frame-in-flight slot: jobs, 64-vertex chunks, a device-local arena, a word buffer (mode 2); one dispatch in a command buffer submitted in front of every submission of the frame's, then a barrier compute -> vertex input / host |
| Second vertex binding | rsx_vulkan_backend.c, rsx_draw_engine.c | binding 1 = the arena; the attributes Edge makes come from it, the others (texture coordinates, colour) are fetched as before (binding 0) |
| SPU hooks | natives/spu/edge223_native.c (`eg_hook_*`), natives/spu/natives.txt | 0x4448, 0xD0A8 (existing hooks), 0x41F8, 0x76C0, 0x9950:0x98B0, 0x99E8:0x98B0 (new lift entries) |
| Float rules | rsx_shader_spirv.cpp `rsx_glsl_to_spirv_fc` | the compute module gets fp32 RoundingModeRTZ, DenormFlushToZero, SignedZeroInfNanPreserve |

### 8.2 How a segment goes (mode 1)

1. 0x4448 (the job's decompression): `eg_dec_begin` decides. The GPU takes a segment when it has the job's custom input
   pair (as the native decompression), output id 0 or 1 at S+4 (a custom output descriptor, S+4 = 0xFF, is resolved the
   way 0x42E8 later does), not the "no output" flag (S byte 0 bit 4), selector nibbles 0..11 in every unit vector, the
   module's selector table at LS 0xF380, and room in the upload ring. Then it copies stream A (9 bytes a vertex) and, for
   output 1, stream B (3 bytes) into the upload ring and writes only the decompression's local-store side effects later
   code reads (S+0x50.., S+0x60.., the slot bytes at S+0x170). Otherwise the native kernel runs as always.
2. 0xD0A8 (skinning): the weights (8 bytes a vertex, or the bone byte a vertex as the job reads it) and the matrices up to
   the largest bone used, in the job's 48-byte layout after the kernel's own conversion, host order, into a second
   allocation; the flags (one or four bones, renormalise, cofactor or 3x3 normals, tangents). Side effect kept: S+0x58 =
   min(palette, weights). A segment whose skinning the GPU cannot repeat (another stream, an error path) is decompressed
   there after all (`eg_dec_loops`) and continues on the CPU.
3. 0x41F8 (normal offset): the weight goes into the record; nothing else.
4. 0x9950 / 0x99E8 (the packing loops of 0x9780, hooked as chunks going on at 0x98B0): nothing. 0x9780's own control
   (output pointer, size, the LS allocator) stays lifted. The format predicted at 0x4448 is checked here.
5. 0x76C0 (vertex PUT): its bookkeeping without the DMA (the vertex info the commands read, the allocation advanced, the
   flag byte), then `publish` (record keyed by the vertex area's RSX offset). A segment the CPU makes clears its key here.
6. The hole's commands, the index decompression and PUT, the ring and its labels: unchanged.
7. The draw: `eng_edge_pre` (no branch in sink_end_body) finds the record by attribute 0's offset; the attributes at the
   record's offsets 0 / 12 / 16 come from binding 1, the others are fetched as before (now static: vertex-cache hits).
   Any other array that points into the rings is fetched from the ring as mode 0 does: outside the record's vertices
   from binding 0 (never seen); inside them in another shape the whole draw goes the mode-0 way (once a frame, see
   8.5). `edge_bind` (through the recording worker's ring) appends the job and arms binding 1 for that draw.
8. Every submission of the frame's command buffer: one dispatch over the slot's jobs first (64 vertices a workgroup),
   then a barrier compute -> vertex input. The slot's completion retires the upload ring up to the head at its submit.

Mode 2: steps 1-5 copy the same inputs but every kernel runs as always; 0x76C0 hands the record and the CPU's packed
words (from the local store) to the engine; the next submission dispatches the checks into a host-cached buffer, the
slot's completion compares word by word (`[edge-gpu] check` every 5 s; PS3RECOMP_EDGE_GPU_CHECK_EVERY=<n> frames,
default 30; PS3RECOMP_EDGE_GPU_DUMP=<dir> writes the first 64 differing segments for work/bench/edge2/segtest).

### 8.3 Where part A differs from the step-1 design (5.2-5.6)

- One compute pass, not two: the shader writes the RSX words (mode 2) and the arena's float4 directly; the position words
  are bit copies, the X11Y11Z10 decode is a 3,072-entry table the engine fills with its own decode (rsx_vertex_compact.c).
- The barrier is at the end of the compute command buffer (its second scope is every later command on the queue), not
  at the head of the graphics one.
- 0x9780 is not hooked as a function: its format-0/1 chunks are (0x9950:0x98B0, 0x99E8:0x98B0), so its control path and
  0x42E8 stay lifted. 0x76C0 is replaced in mode 1 (its bookkeeping redone natively, ~20 lines).
- The inputs are copied at the kernels' entries (as the kernels read them), in two allocations for a skinned segment
  (streams + weights at 0x4448, matrices at 0xD0A8, whose count is known only there).
- Culling: mode 1 does not force trimming off; with PS3RECOMP_MESH_TRIM=1 (not the default) a segment with a cull mode
  stays on the CPU (its cull reads the positions mode 1 no longer makes).
- The pipeline key: a binding-1 pipeline carries its whole vertex input in the layout's stride field (binding 0's stride
  in bits 0..8, the binding-1 slots, the arena format, each slot's place), so the engine's key code, its memo and the
  backend's recorded pipeline recipes (vk_pipe_async.inc) need no change.
- PGO: the draw engine's hooks are five unconditional noinline calls (sink_end / sink_end_body / eng_pipeline_get keep
  their profiles); the step-1 diagnostic PS3RECOMP_ENG_EDGESTAT is removed. The recording worker's vk_eng_draw_ex_body
  loses its profile (the binding-1 logic has to sit right before its bind: a flush inside the draw re-appends the job).
- Mode 1 can be flipped live for the SPU side (PS3_LIVEAB `PS3RECOMP_EDGE_GPU=1|0` in a run started with 1).
- The 5 s report also counts ring draws of CPU segments (the 1-3 % the job keeps) and the odd draws (8.5), and the module
  reports why a segment stayed on the CPU (output format, trimming, ring full, ...).
- Registration: the new SPU rewrites are registered only when PS3RECOMP_EDGE_GPU is set at start; unset, the lift's four
  new entries find none (mode 0 runs the old code plus one table scan per entry: ~2,000 a frame).

### 8.4 Results

Conditions of every number: Steam Deck OLED undocked (the panel, `window swapchain 1280x800`), the Deck preset, HUD on,
PROF=ours, GPU 1100 MHz, EPP balance_performance, the frame-stepped clock with PS3_TB_FRAMESTEP_IDLE_US=2000 unless
stated. Paired runs of one build (edge2b: this branch's engine with mg6r-engine PGO, module seeded from hd6c with
mg5r-module PGO), abseq's rotated pairs; ms are a frame's CPU time per thread group over the window.

**Exactness (mode 2).** Every word equal to the SPU's: quick street 249,814 segments / 60.8 M vertices, plaza route
1,468,450 segments / 279 M vertices (positions as float bits, the normal and tangent X11Y11Z10 words; 0 ulp, 0 lsb). The
float-controls test behind it (work/bench/edge2/fctest): RADV's fp32 mul / add / sub / fma / fms / fnms and int-to-float
conversions under RoundingModeRTZ + DenormFlushToZero + SignedZeroInfNanPreserve equal the engine's exact SPU lanes on
1 M random cases each. Not modelled (no case seen): results in the SPU's exponent-255 binade (beyond 2^128).

**Mode 1 vs mode 0, same build.**

| Route (window) | pairs | fps m0 -> m1 | fps change | main ms | RSX ms | pool + SPU ms | GPU ms | p99 ms | frames > 33 / > 50 ms (m0 -> m1) |
|---|---|---|---|---|---|---|---|---|---|
| Quick street (guest 4-20 s) | 3 (ACCEPT at pair 3) | 47.83 -> 51.34 | **+7.34 %** (SE 0.14) | -1.31 | -1.38 | -7.70 | -0.47 | -3.0 | 6.0 -> 3.3 / 1 -> 1 |
| Plaza route (guest 16-100 s) | 4 on the route (of 6) | 52.87 -> 56.99 | **+6.65 %** (SE 1.41) | -1.11 | -1.15 | -7.03 | -0.10 | -1.45 | 0 -> 0 / 0 -> 0 |

The pool's relief (7-8 ms a frame of the ~17-18 ms Edge cost) is smaller than the 9-10 ms estimated in section 6: the
job still GETs its streams and keeps its control code (stage B), and the copies into the upload ring cost ~0.3 ms. The
main thread gains 1.1-1.3 ms (less contention on the shared cores), the RSX thread 1.2-1.4 ms (the Edge draws' vertex
decode; their static attributes now hit the vertex cache), the GPU even loses 0.1-0.5 ms (the dispatch costs less than
reading the staged vertex streams did).

Both modes draw the same: frame-weighted, the street's mode-0 runs average 7,973 draws a frame and mode 1's 7,919, the
plaza's 8,190 and 8,101 (-1.1 %, 1.7 SE, inside the walk's scatter); the in-run A/B below shows equal draws. (zstat's own
`draws` figure is a median of ~10 one-second rows and moved by up to 600 between the modes: an artefact of the faster
run's window ending earlier on the wall clock.)

**In-run A/B (PS3_LIVEAB flips the SPU side of mode 1: new segments on the GPU or on the SPU, 16 blocks of 300 frames,
build edge2c).** Street standing: GPU blocks 52.67 fps vs SPU blocks 47.92 (**+9.9 %**; main -1.83 ms, RSX -1.71, pool
-9.33, GPU -0.14, CPU power -0.34 W, GPU power +0.29 W). Spot 2 standing (the plaza save): 69.79 vs 67.36 (**+3.6 %**;
main -0.45, RSX -0.77, pool -3.80). The blocks of one run draw the same number of draws in both modes.

**Real clock, spot 2 standing, 300 s (build edge2c).** Mode 1: 59.97 fps, p99 17.4 ms (max 27.3), worst frame 27 ms,
0 frames > 33 ms. Mode 0: 59.84 fps, p99 18.0 (max 34.8), worst 35 ms, 1 frame > 33 ms. Both at the 60 fps cap; no
memory growth after 5 minutes in either.

**Cutscenes (mode 2).** The new game's opening (pgo_train.py's opening route, the Deck preset; city-falls and Zeke
cutscenes, the pier): 2,171,555 segments, 817 M vertices, every word equal.

**Stability.** About 37 minutes of mode 1 over 18 runs (street, plaza, the in-run A/Bs, the 300 s real-clock run): no
crash, no hang, no Vulkan error from the engine's checks.

**Mode 0 vs the player's build (wide4).** Quick street, 8 pairs: -0.01 % (SE 0.57); main -0.02 ms, RSX +0.10 (SE 0.12),
pool +0.05 (0.64), GPU +0.05 (0.03): no regression measurable. PGO without a retrain: the engine's vk_eng_draw_ex_body
(the recording worker's per-draw body) and the module's lifted 0x99E8, 0x41F8, 0x76C0, 0x9950 (the four new native
entries) compile without profile; sink_end / sink_end_body / eng_pipeline_get keep theirs.

### 8.5 Left for parts B-D, open points

- **B (input DMA).** The job still GETs every segment's streams, weights and matrices into its LS, and the hooks copy them
  on into the upload ring (~0.3 ms of pool CPU a frame). Next: hook 0x4DF8 to keep only the descriptor GETs, read the
  matrices from guest memory at job time (job 218 rewrites them every frame), keep the static streams on the GPU (EA +
  size + content hash). Expected ~2-3 ms of pool CPU (the SPU runtime's DMA work under it).
- **C (indexes).** Index decompression (0xC7B8) and the index PUT stay on the CPU; the RSX thread still converts ~450 k
  big-endian indexes a frame. A GPU-resident u32 list per static index stream would take both.
- **D.** The job's own control code (claims, ring, commands) natively.
- **PGO.** No retrain in part A: vk_eng_draw_ex_body (engine) and the lifted 0x99E8 / 0x41F8 / 0x76C0 / 0x9950 (module)
  compile without profile (mode 0 shows no cost; a retrain belongs with part B or the next install candidate).
- **Formats.** Output formats other than 0 / 1 (the stride-16 position + normal, custom descriptors 0x42E8 does not
  resolve) stay on the SPU: 1-3 % of the street's and the plaza's segments, none in the opening.
- **Not modelled.** The SPU's exponent-255 binade (values past 2^128); mesh trimming on (PS3RECOMP_MESH_TRIM=1) keeps the
  culled segments on the CPU. Selector nibbles 12-15 (never seen) keep a segment on the CPU.
- **Memory.** Mode 1: a 64 MB host-visible upload ring + 2 x 32 MB device-local arenas + small tables; mode 2 adds 2 x 24 MB
  of host-cached readback and a 32 MB heap ring.
- **Platforms.** Only the Vulkan backend has `edge_init`; D3D12 / Metal (and a Vulkan device without fp32 RTZ + FTZ +
  signed-zero/Inf/NaN preserve, or with no rounding-mode independence) leave the switch at 0 with one log line.
- **Validation.** No Khronos validation layer exists on this Deck (host or build container; not installed): the runs were
  checked with the engine's own Vulkan result checks (no failure logged) and by the pictures and mode 2.
- **The odd draw.** Once a frame on the street and the plaza a 3-vertex draw follows a 39-vertex skinned segment's draw
  with array 0's format set to float4 / stride 48 and its offset left at the segment's key: it reads 144 bytes of the
  segment's positions as float4s. Mode 0 gives it the CPU's packed positions, mode 1 the ring's stale bytes (the PUT is
  skipped); both are nonsense as float4s. Mode 1 draws it the mode-0 way from the ring (edge2c and earlier dropped it).
  Exact parity would need those bytes written: only if a picture ever shows a difference.
- **Debug.** `PS3RECOMP_EDGE_GPU_DBG=words:<lo>-<hi>` feeds the job's own packed words through the GPU path (a test of
  the binding and the decode against mode 0's picture); `PS3RECOMP_EDGE_GPU_DUMP=<dir>` + work/bench/edge2/segtest replay
  differing segments off-line.

## 9. Parts B and C: the static inputs from caches (agent edge3, 2026-11-23)

Branch `edge-gpu`. Working notes and raw numbers: work/bench/NOTES.md, "## 2026-11-23 Edge on the GPU, parts B + C and the
candidate (agent edge3)". Sub-switch `PS3RECOMP_EDGE_GPU_CACHE` inside modes 1 and 2: 1 (default) = parts B and C,
0 = part A exactly. PS3_LIVEAB flips it (`PS3RECOMP_EDGE_GPU_CACHE=1|0`).

### 9.1 What the job fetches, and what it no longer fetches

0x4DF8 (section 1.1 step 3) builds two DMA lists that main GETLs right after it returns. Read from the code and checked
on live segments:

| List | Item (its LS place) | Source | Mode 1 with parts B + C |
|---|---|---|---|
| 1 | output descriptor (D+4) | format info +16 / +20 | fetched |
| 1 | compressed indexes (D+8) | config +0x10 (EA), +0x24 (bytes) | not fetched when the index cache has the list |
| 1 | matrix palette, two slices (D+12) | work record +8 + config +0x32 / +0x34, sizes +0x36 / +0x38 | fetched (at the GETL's moment) |
| 1 | skin weights (D+16) | config +0x20, +0x30 | not fetched (stream cache) |
| 2 | stream A, 9 B a vertex (D+20) | config +0x14, +0x26 | not fetched (stream cache) |
| 2 | stream B, 3 B a vertex (D+24) | config +0x18, +0x28 | not fetched (stream cache) |
| 2 | viewport (D+28), a matrix (D+32, usually none), position offsets (D+40), input descriptors (D+44, D+48) | | fetched |

The config's first 16 bytes become S+0..15 (0x7198): +4 the output format id, +6 the index format (high nibble; 0xD030
decompresses formats 2 and 3 with 0xC7B8) and the skinning type (low nibble), +8 numVertexes, +0x0A numIndexes.

### 9.2 How a segment goes now (mode 1)

1. 0x4DF8 (new hook): the lifted body runs (descriptors, lists). Then the plan: the stream elements are identified by
   EA, size and LS place against the config and D; every other element is done here with the DMA engine's own GET
   (spu_native_get: its checks, the edgevp viewport scaling, the overlay note), so the matrices are read from guest
   memory at the moment the job would have read them; eg_dec_begin's format checks run on the config and the
   descriptors; streams A, B and the weights are looked up in the stream cache, the compressed index stream in the index
   cache. A segment that passes has both lists' counts set to 0: its GETLs move nothing.
2. 0x4448, 0xD0A8, 0x41F8, 0x9950 / 0x99E8: as part A, except the record names the cached streams (absolute offsets in
   the buffer the compute pass reads, `up_off` 0) and the weights' largest bone comes from the cache entry. The matrices
   still go through 0x5490 (lifted) in the LS and into the upload ring at 0xD0A8.
3. 0xD030 (new hook): a cached list needs no decompression; its side effects are kept (S+0x58 = B + 48 x groups,
   S+0x50 = B).
4. 0x7570 (new hook): no index PUT; its bookkeeping is kept (the commands' words 0..2, the allocation advanced by
   2 x 8-aligned(count), the flag byte). The index area's ring offset goes into the record. A list the cache did not have
   (its compressed bytes were fetched and 0xC7B8 decompressed them) is stored first, then not PUT either.
5. 0x76C0: publish, the record now carrying its stream-cache entries and the index list (area offset, count, entry, fill
   id).
6. The draw: the draw engine finds the record as before; when the draw's index array is the record's area (local,
   u16) its index runs come from the cached list (host memory, the job's own big-endian words) instead of the ring, and
   the engine's index cache keys the draw by the list's fill id instead of the ring offset (which moves every frame),
   with that id as its content. So the second sighting makes its rebuilt u32 list resident and later frames bind it
   with no index work at all, as a static mesh's draw does.
7. Any segment that leaves the GPU path after its plan (a refusal at 0x4448 or 0xD0A8, a later mismatch) fetches what
   the plan left out (static bytes: what the GETL would have read) and runs the job's path from there.

### 9.3 The caches and why they cannot serve stale data

- Keys: (guest EA, bytes, kind) for streams; (EA, bytes, numIndexes, index format) for index lists.
- Storage: streams in a 96 MB region after the 64 MB upload ring, in the same Vulkan buffer (size classes 128 B..128 KB in
  256 KB chunks); index lists in host memory (64 MB budget).
- Validation: rsx_wtrack, the engine's page-protection write tracker (already used by the draw engine's vertex,
  index and texture caches). A fill arms the pages first (write-protect, then read their version sum) and copies the
  bytes after; any later write to those pages faults, unprotects and bumps a version. A lookup takes an entry only
  while every page is still protected with the version sum of its fill; anything else drops the entry (to a graveyard,
  freed once no draw can read it) and fills a new one. A write cannot slip past: guest code (PPU, SPU DMA, the RSX
  emulation's copies) writes through the protected mapping and faults; kernel writes into guest memory either go
  through the tracker's g_vm_host_io_hook bracket (cellFs / sys_fs reads) or fail on the read-only page.
  A span the tracker will not arm (a page it rests because it faults every few frames, a kernel write in flight) is not
  cached for 240 frames: that segment takes part A's path.
- Cost: a hit is one hash probe under a spin lock plus rsx_wtrack_query over the span's 1-3 pages (no byte read). The
  alternative, a content hash or compare per use, would read ~2 MB of guest bytes a frame (~0.2-0.4 ms of pool CPU) to
  save ~1.3 MB of copies: most of what part B is for.
- Lifetime: an entry is freed or its block reused only when it is cold (no lookup for 16 presented frames) and the last
  submission that read it has completed (a sequence number per submission; rsx_edge_gpu_use marks the entries a bound
  record or a queued check reads). A sweep frees entries nobody looked up for 1800 frames.
- Mode 2 keeps the job's DMA and checks the caches three ways: the cached stream bytes against what the DMA put in the
  LS (audit), the cached index list against the job's decompressed list at 0x7570 (audit), and the GPU's words made from
  the cached streams against the SPU's (the part A check). A wrong cached byte that matters shows up in the last; any
  wrong byte at all in the first two.

### 9.4 Where this differs from the design (6 B, 6 C, 8.5)

- B1 and B2 are one piece: skipping the stream GETs needs the streams to come from somewhere other than the LS, and that
  is the cache; a no-cache variant would copy the same bytes from guest memory each frame. The commit is one too.
- Not a 0x4DF8 rewrite: the hook wraps the lifted 0x4DF8 and then does the lists' remaining elements itself; it never
  changes the LS layout the rest of the job reads.
- The matrices are still copied into the LS (by the engine's GET, at the GETL's moment) because 0x5490 (lifted) adjusts
  them there (the translation minus the camera offset, an optional extra matrix); the 0xD0A8 snapshot then converts
  them as in part A. Reading them straight into the upload ring would need 0x5490 natively.
- Validation by write tracking rather than a content hash (9.3).
- Indexes: the design said "a GPU-resident u32 list ... bound directly". The draw engine already has that mechanism for
  static meshes: its index cache keeps the rebuilt u32 list of a draw resident once the same bytes come back. Part C
  feeds it the cached big-endian words and a stable key, so the u32 list it binds is the one mode 0 would build, by the
  same code.
- 0xD030 and 0x7570 are hooked instead of 0xC7B8: 0xD030 is the decompression's only caller and also writes S+0x50.

### 9.5 Results

Conditions of every number: Steam Deck OLED undocked (the panel, `window swapchain 1280x800` in every run), the Deck
preset, HUD on, PROF=ours (play.sh's launcher variables), GPU 1100 MHz, EPP balance_performance, the frame-stepped clock
with PS3_TB_FRAMESTEP_IDLE_US=2000 unless stated. Build: the candidate edge3c (this branch, PGO mg7r) unless stated.

**Exactness (mode 2, parts B + C on).** Every word equal to the SPU's, and the caches' bytes equal to what the job's DMA
fetched:

| Run | Route | Segments checked | Vertices | Stream audits (differ) | Index-list audits (differ) |
|---|---|---|---|---|---|
| e3c-m2s (the candidate) | quick street | 258,463 | 60 M | 673,260 (0) | 258,015 (0) |
| e3-m2p | plaza route | 1,667,313 | 304 M | 4,298,345 (0) | 1,666,619 (0) |
| e3-open2 | the new game's opening (city-falls, bus, emerge, reveal, lift cutscenes, the pier) | 1,999,050 | 926 M | 4,773,273 (0) | 1,995,358 (0) |

The opening crosses area loads: 70 stream entries were invalidated by writes to their pages and refilled, 858 spans
were on pages the tracker would not arm (part A's path for those segments), and still nothing differed.

**Caches (mode 1).** Hit rates over whole runs:

| Run (mode 1, edge3c unless stated) | Stream lookups | Hits | Fills | Invalidated | Index-list lookups | Hits | Fills |
|---|---|---|---|---|---|---|---|
| e3c-m1s quick street | 1,616,200 | 99.95 % | 848 | 40 | 650,849 | 99.96 % | 279 |
| e3c-lc-st street standing (in-run A/B) | 3,551,189 | 99.97 % | 1,070 | 40 | 1,399,380 | 99.97 % | 355 |
| e3c-lg-s2 spot 2 standing | 1,324,891 | 99.94 % | 787 | 6 | 485,001 | 99.95 % | 265 |
| pgomg7-plaza (instrumented, the plaza route) | 3,110,327 | 99.98 % | 619 | 7 | 1,198,686 | 99.98 % | 210 |
| pgomg7-street (instrumented, the full street route) | 2,640,312 | 99.97 % | 898 | 39 | 1,064,852 | 99.97 % | 296 |

A run's fills are its first frames plus what new areas bring (~600-1,100 streams, ~200-360 lists); the invalidations
(6-40 a run) are writes to stream pages, mostly while the level loads. The working set is small: 500-1,100 entries,
3 MB of the 96 MB stream region, 0.3-0.7 MB of index lists. No entry was ever evicted for room; the sweep frees entries
nobody looked up for 1,800 frames. The DMA no longer done: ~5.8 KB a segment, ~3 MB a frame on the street.
In mode 1 through the opening (8.69 M segments, 7 min with the cutscenes): streams 99.98 % hits, index lists 99.99 %,
82 invalidations, 2,950 spans not trackable (pages the tracker rests while areas load: part A's path for those).

**B + C over part A, same build (the sub-switch).**

| Measure | Street | Spot 2 / plaza |
|---|---|---|
| In-run A/B (16 x 300 frames, PS3_LIVEAB `PS3RECOMP_EDGE_GPU_CACHE=1\|0`), standing | +1.4 % fps (SE 0.95); pool -2.36 ms, RSX -0.42, main -0.25, GPU 0 | spot 2: +0.8 % (SE 1.0); pool -1.55, RSX -0.40 |
| Paired runs, quick street (guest 4-20 s) | **+1.96 % (SE 0.62, ACCEPT, 6 pairs)**; pool -2.55 ms, RSX -0.56, main -0.27 | plaza route: see the route's two states below |

**The whole GPU path (parts A-C) against the SPU path.**

| Measure | Street | Spot 2 / plaza |
|---|---|---|
| In-run A/B (`PS3RECOMP_EDGE_GPU=1\|0`, the SPU side of mode 1), standing | **+11.1 %** (SE 0.5); pool -11.6 ms, RSX -2.2, main -1.8 (part A: +9.9 %) | spot 2: **+5.3 %**; pool -6.5, RSX -1.5, main -0.7 (part A: +3.6 %) |
| Paired runs, mode 1 vs mode 0, same build | quick street **+8.0 % (SE 1.15)**; main -1.30, RSX -2.04, pool -10.4 (part A: +7.3 %) | plaza route, high state, 3 pairs: **+9.45 % (SE 0.52)**; main -1.55, RSX -1.90, pool -9.8, p99 -2.4 (part A: +6.7 %) |

**The candidate edge3c against the installed build (wide4).** Quick street, paired: **+8.29 % (SE 0.91, ACCEPT after
3 pairs)**, 48.4 -> 52.4 fps; main -1.23 ms, RSX -1.88, pool -10.2, p99 -2.8 ms, frames > 33 ms 4.7 -> 3.3. Real clock,
spot 2 standing, 300 s at the 60 fps cap: 59.96 fps (p99 17.6 ms, worst 28 ms, 0 frames > 33 ms) vs 59.77 (p99 18.1,
worst 33 ms, 0); no memory growth after 5 minutes in either (777 / 789 MB). Mode 0 of the candidate vs wide4, quick
street, 8 pairs: +0.05 % (SE 1.80); main, RSX and pool within their noise: no regression measurable.

**The plaza route has two states.** Each frame-stepped plaza run ends in one of two places: the umbrella plaza
(8,000-8,400 draws a frame, 52-59 fps) or the house wall by Hank's (6,400-7,500 draws, 66-72 fps), decided ~5 s after the
world appears. Only runs in one state compare. The state follows the first seconds' frame rate: every run faster than
54 fps over the world's first 5 s went to the wall (7 of 7); at 52.6-53.8 fps 1 of 10; below 51 fps 2 of 13. Mode 1 with
B + C is the fastest configuration and went to the wall in 8 of 12 runs, every other configuration in 2 of 24. So the
candidate's plaza runs against wide4 had no same-state pair (3 of 3 at the wall vs 0 of 3), and the paired plaza series
that mixed states are not results.

Within one state the plaza compares cleanly. In-run on the plaza walk (both sides of each run landed at the wall): B + C
over part A +1.1 % (SE 1.0), pool -2.8 ms, RSX -0.5; the whole GPU path over the SPU path +7.2 % (SE 1.1), pool -7.2,
RSX -1.5. Paired, high state, mode 1 vs mode 0 of the candidate: +9.45 % (3 pairs, above). On the real clock (the plaza
route of the benches before frame stepping; 4 + 4 runs alternating), the candidate went to the wall once (its first
seconds at 57 fps), wide4 never; in the high state the candidate ran 58.1 fps against wide4's 51.7 (+12.3 %; per pair
+16.3, +8.5, +9.0 %).

Why the candidate reaches the wall more often: the split follows the first seconds' frame rate, on either clock, and
the GPU path with B + C is the fastest configuration (the wall's end shot has a pedestrian in Cole's way: where the
crowd is when he turns the corner decides it). Two slowdowns were tried: a delay on job 223's pool runs hardly changed
the first seconds (the main thread paces them) and settled nothing; a busy wait on every flip from the first frame
(PS3_DBG_FLIP_DELAY_US=1500) brought the cache-on runs to mode 0's pace (50.3-51.5 fps) and their wall rate from 10 of
16 to 1 of 4 (the fastest of the four). Nothing in parts B and C writes to anything the game logic reads: the caches only
change where the GPU reads the job's inputs from, the job's outputs (holes, labels, ring allocations) are the same, and
mode 2 shows the GPU's vertex words and the index lists equal to the job's.

**Replays (mode 0, the default).** The merged build's replay set (valP2.sh) gives a pass / fail table and native lines
identical to wide4's; edge1's job-218 + 223 recordings of the street and the plaza with PS3_JOBREPLAY_FULLPUT: 600 / 600
each.

**Stability.** 40 mode-1 runs of the candidate, 75.5 minutes: the paired and in-run runs, the 300 s standing run and
the opening with its cutscenes. No crash, no hang, no Vulkan error line, every run ended as its steps asked; the caches
never ran full.

**PGO.** Retrain mg7r = the mg6 recipe (six routes; x5 + the old real-play deck.profdata x2) with the Deck preset and
`PS3RECOMP_EDGE_GPU=1` in every run; the street run steered (an unsteered one left its route and was dropped).
Profiles in work/pgo-edge3 (a real directory, not the player's work/pgo). Stale after the use build: the engine's
`main` only (the instrumented build's dump code); job 223's TU and edge223's compiled by hand: none. With the old mg5r
the same TU had seven stale functions (0x41F8, 0x4DF8, 0xD030, 0x7570, 0x76C0, 0x9950, 0x99E8).

**Cost of the new path.** perf on a mode-1 street run: the plan's lookups and checks (api_stream, eg_plan, api_ilookup)
~0.45 % of the process's samples, ~0.5 ms of pool CPU a frame, inside the measured -2.4 to -2.8 ms.

### 9.6 Left and open

- **Part D** (the job's control code natively: claims, ring, commands) is not started.
- **Other output formats** (the stride-16 position + normal, custom descriptors 0x42E8 does not resolve): 1-3 % of
  segments stay on the SPU, with part A's path and the full DMA.
- **The odd draws** (part A 8.5): in the opening's cutscenes ~100 k in 7 minutes (up to ~9,000 per 5 s; the street ~270):
  3- and 24-vertex float4 draws whose array 0 sits on a GPU segment's vertices. Mode 1 gives them the ring's zeros (w = 0:
  degenerate), mode 0 the CPU's packed words (nonsense as float4 too). No cutscene picture was compared.
- **The plaza route's two states** (above): a bench issue for every fast build; the frame-stepped plaza needs its end
  state checked per run (draws) or a steering of its own, as the street route has.
- **A cheaper hit path**: the stream lookups take a spin lock and the tracker's two loads a page; a lock-free read of
  ready entries could take part of the ~0.5 ms.
- **mode 0 vs wide4** measured +0.05 % (SE 1.8): no regression seen, but this check's noise was three times part A's.
- **Platforms**: Vulkan only, as part A; the caches need rsx_wtrack (Windows and Linux); without it parts B and C stay off
  and part A runs.

## 10. Cutscene pictures, GPU-bound frames, area loads (agent st1, 2026-11-24)

Branch `edge-gpu`. Working notes and raw numbers: work/bench/NOTES.md, "## 2026-11-24 Cutscene check, GPU-bound waits,
area-load hitches (agent st1)"; scripts and pictures in work/bench/st1.

### 10.1 The cutscene picture, mode 0 against mode 1

- Tool: `PS3RECOMP_SHOT_SEQ=<dir>[,<count>[,<rise>]]` (rsx_vulkan_backend.c) writes the display image of every
  presented frame (the game's own picture at its internal size, before postfx, the window blit and the HUD) as
  f<n>.ppm from a trigger (the <rise>-th rise of a frame's draws above 2500 after 120 quiet frames: the opening's
  first in-engine cutscene). work/bench/st1/seqcmp compares two sequences pixel by pixel.
- A frame-exact comparison across runs was NOT reached. The opening's cutscenes follow more than the guest timebase:
  with the frame-stepped clock armed, the audio clock stepped with the flips and the clock's real-time floors
  quantized (three diagnostics, kept out of the tree: work/bench/st1/diag-cutscene-determinism.patch), two mode-0 runs
  still drift apart from frame ~7 on (mean |difference| 2 at frames 0-100, 35-42 later); mode 0 against mode 1 drifts
  the same amount (2.0 / 38-44). No anomaly in the mode-1 pictures looked at; that is a look, not a pixel test.
- The odd draws (8.5, 9.6), from their logged render state: 3 vertices, depth test off, RGBA written, no blend, target
  A. In mode 0 they can draw a triangle made of the CPU's positions read as float4 (x, y, z of vertex 4i, x of 4i+1);
  in mode 1 they read the ring's zeros (w = 0: nothing). ~10 a frame in the cutscenes, ~1 on the street.

### 10.2 GPU-bound frames: no loss

The player's hd8 session waited on the GPU more often than hd7's (HITCH lines with fif > 20 ms: 162 in 235 s against
29 in 1,322 s). Checked against the code and measured:

- vk_edge.inc: the compute command buffer rides in the frame's own vkQueueSubmit (in front), one dispatch, one barrier
  COMPUTE_SHADER -> VERTEX_INPUT | HOST (it waits for earlier compute work only, not for the previous frame's fragment
  work); no semaphore, no fence of its own; the arena is per frame-in-flight slot and reused after the slot's own fence
  wait, which the frame makes anyway. Nothing adds a wait.
- The dispatch's GPU time was never in the "GPU ms" figures (vk_gprof stamps only the frame's command buffer). With
  PS3RECOMP_VK_GPU_PROF it is now stamped (`[gpu-prof] edge dispatch (outside the frame stamps)`, and PS3_LIVEAB's GPU
  column includes it): 0.17-0.26 ms a frame on the street (~100 k vertices).
- Measured at the GPU-heavy copy of the Deck preset (render scale 1.5 = 1728x1080, FSR, SSAO 2, 16:10: a stress test;
  the player's realistic setting is the Deck preset at 800p), quick street, frame-stepped: mode 1 vs mode 0 +1.42 %
  (SE 0.49, 6 pairs), mode 1 vs wide4 (hd7) +1.65 % (SE 0.49, ACCEPT); standing in-run (GPU-bound: both sides 43.5
  fps) equal fps, GPU +0.10 ms (SE 0.16), CPU -20 ms a frame. Mode 1's longer fif wait (+2.8 ms a frame) is the CPU
  side finishing ~3 ms earlier and waiting for the GPU, as the player's log shows; the frame still ends earlier.
- The player's slow stretch (121-129 s, ~20 fps, 6,500-7,200 draws) had the session's fewest Edge vertices (9-12 M per
  5 s); the Edge-heaviest stretch ran at its normal rate. A GPU-heavy place, not Edge.

### 10.3 The odd draws' parity switch (`PS3RECOMP_EDGE_GPU_ODD`, default off)

Mode 1 never PUTs a GPU segment's vertex words, so an odd draw (8.5, 9.6, 10.1) reads the ring's stale bytes where mode
0 reads the job's packed positions. With `PS3RECOMP_EDGE_GPU_ODD=1`:

- At an odd draw on a GPU segment (the draw engine's existing `misses fmt` count, so the draw engine is unchanged) the
  engine puts the segment's mesh (stream A's guest EA, from the record's stream-cache entry) into an odd set (4,096
  entries, insert-only).
- The module asks (`odd(ea)`, a new function at the end of the API table; the version is unchanged, so an older module
  keeps working with a newer engine and the other way round the module checks the table's size) at the plan
  (0x4DF8 hook): a marked mesh gets no plan, and eg_dec_begin keeps it on the SPU path. The job then decompresses,
  skins, packs and PUTs it as in mode 0: the ring holds mode 0's bytes, and every draw of that segment, the odd one
  included, is drawn the mode-0 way. Only a mesh's first odd draw (before its mark) still reads the stale bytes.
- The plan sets no stream entry for a marked mesh: eg_dec_begin's existing plan check refuses it and eg_late hands it
  back to the job (nothing was cut from its lists), so eg_dec_begin and the other hooks keep their PGO profiles; only
  eg_plan and eg_hook_vput (a call to eg_odd_put) lose theirs, and the engine's rsx_edge_gpu_count / _find (count gained
  a branch and is inlined into find).
- The check: a kept segment's PUT hands its first 12 x n (<= 192) packed bytes to the engine (`oddput`), and at the
  present the engine compares the ring at the segment's key with them (`[edge-gpu] odd draws' parity 5 s: ... ring
  bytes = the job's PUT n, differ m`). A verification build (`-DST1_ODD_DRAWCHECK`) compares at the segment's first
  draw instead.
- Results (Deck preset; sums of the 5 s reports): quick street 3 odd draws on GPU segments (each a mesh's first
  sighting), 3 meshes marked, 1,088 segments kept (up to ~2.3 a frame), 1,066 ring checks equal, 0 differ; plaza route
  1 / 1 / 1,937 / 1,922 / 0; the new game's opening (real clock) 39 odd draws on GPU segments (without the switch
  ~100 k), 14 meshes, 576,784 segments kept (up to ~130 a frame in the cutscenes), 540,387 equal, 175 differ (0.03 %,
  in the busiest cutscenes: the frame-end check runs after the next frame's jobs have begun to reuse the ring).
  At the draw (the verification build): street 848 equal, 0 differ; the opening 249,170 equal, 0 differ (31 odd
  draws on GPU segments, 12 meshes, 517,031 segments kept).
  Cost, paired on the quick street: -1.00 % fps (SE 0.71, 5 pairs; RSX +0.20 ms, pool +0.58 ms). Default off: no
  picture difference was ever shown, and the switch brings back whatever mode 0 draws there.

### 10.4 Edge's cache fills at area loads

The play log's HITCH line now carries `eg=<fills>/<ms>` (the stream and index-list caches' fills on every thread: the
pages' mprotect, the copy, the scan) and `wt=<faults>/<protects>` (the write tracker, every cache's). Full street route,
Deck preset, frame-stepped, 2 runs per build: the first world frame after the load holds all of mode 1's fills (645
fills, 22.2 ms of pool time over 4 threads, inside a 271 ms frame whose RSX thread is busy for 268 ms with 853 new
textures and every mesh's first sighting); in play the hitch frames have no fills at all. The load's three long frames
are the same in mode 0, mode 1 and hd7 (263-292, 135-143, 117-123 ms). Not a new hitch source.

### 10.5 Left and open

- A frame-exact cutscene comparison needs a fully deterministic run: the timebase, the audio clock and a quantized
  clock were not enough (work/bench/st1/diag-cutscene-determinism.patch); the next sources would be the streaming I/O
  and the SPU jobs' timing.
- The odd draws' parity stays a switch (default off): it restores mode 0's bytes; whether mode 0's triangle shows on
  screen was not shown either way.
- PGO: no retrain this round; rsx_edge_gpu_find / _count, eg_plan, eg_hook_vput and the dispatch functions compile
  without profile (no regression measured: edge4f vs edge3c +1.0 %, SE 1.0).

## 11. What is left of Edge on the CPU (agent sz3, 2026-11-24)

Branch `edge-gpu`, step 1 of the plan of 2026-11-24 (docs/STEAM_DECK_PERF.md section 6). Working notes and raw numbers:
work/bench/NOTES.md, "## 2026-11-24 Step 1: sizing on hd8's code (agent sz3)". Build edge4g (HEAD's code, PGO mg7r), the
Deck preset at 800p, quick street (guest 4-20 s), frame-stepped, HUD on, GPU 1100 MHz.

**Job 223's CPU, mode 1 against mode 0 (the runner's 5 s stats, 4 + 4 paired runs).** Mode 1: 5.37 ms a frame (16.1 jobs
of 333 us); mode 0: 16.94 ms (25.2 jobs of 672 us). Mode 1 against mode 0 on this build: +6.66 % fps (SE 0.92, 4 pairs),
main -0.88 ms, RSX -1.93, pool + SPU -9.60.

**Where the 5.4 ms go (perf, cycles:u at 999 Hz, 10 s of the street; 1 % of the pool's samples = 0.61 ms a frame):**

| Part | ms a frame | What |
|---|---|---|
| The plan and the cache lookups | 1.45 | the plan's own GETs (descriptors, matrices) through spu_native_get 0.61, api_stream 0.22, eg_plan 0.19, api_publish 0.10, api_ilookup 0.07, api_cnote 0.06 |
| Control: job, segment loop, claims | 0.55 | 0x5740, 0x7198, 0x6020, 0x6138 (lifted) |
| Control: ring and RSX commands | 0.53 | 0x7EC0, 0x7B70, 0x6AE0, 0x7860 |
| Control: DMA lists and descriptors | 0.53 | 0x4030 (the list builder), 0x4DF8 |
| Matrices | 0.43 | 0x5490 (lifted, adjusts them in the LS) 0.28, the 0xD0A8 snapshot into the upload ring 0.15 |
| GPU-path hooks | 0.19 | eg_dec_begin, eg_hook_idx / iput / dec |
| Output compression control | 0.13 | 0x98B0 / 0x9780 / 0x42E8, still run for every segment |
| SPU-path kernels | 0.07 | the 1.5-1.8 % of segments in other output formats (cpu reasons 1) |
| The SPU runtime under the job | ~1.6 | the runner's time minus the job's own code: the remaining DMA commands, dispatch, the runner |

**Size of step 2.** Part D (the control code natively, ~1.6 ms, and most of the ~1.6 ms of runtime under it), a cheaper
hit path (part of the 1.45 ms; the 0.6 ms of GETs stays unless the matrices are read straight from guest memory into the
upload ring, which would also take 0x5490's 0.3 ms) and the other formats (0.07 ms plus their ring draws): ~3-4 ms of the
5.4 ms of pool CPU. At Edge's own rate (pool -10.4 ms -> frame +8 %) that is ~+2..+3 %, the rate the 218 skip test
measured (0.165 ms of frame per ms of pool) gives the same: 3-4 ms x 0.13-0.17 = 0.4-0.7 ms of a 19.2 ms frame.

**Edge's matrix input and job 218 (part D of the plan's step 1).** Edge reads job 218's skinning matrices (the previous
frame's, every one written < 50 ms before its GET), but it is not their only reader: job 204's render lists read the
skinning and world matrices, and the main PPU thread's game code reads the world matrices, skinning matrices, extra
floats and capsule records every frame (and writes some of those bytes). So the matrices cannot stay on the GPU: the
GPU route for 218 is closed; a faster 218 has to be a native CPU job (docs/STEAM_DECK_PERF.md section 6).

**The odd draws' parity is the launcher's default now** (`PS3RECOMP_EDGE_GPU_ODD=1`, commit 88efe32; =0 from outside =
hd8). Its cost by counting: 0.3-2.5 segments a frame kept on the SPU path on the quick street (~23 us of pool CPU and
~4 us of RSX thread each, the check ~1 us): <= 0.07 ms of CPU a frame, <= ~0.1 % fps (estimated); measured on the
PGO-retrained candidate edge4p, ODD 0 vs 1: +0.71 % (SE 0.49, 6 pairs); with st1's 5 pairs (-1.00 %, SE 0.71) -0.07 %
(SE 0.48, 11 pairs): no cost measurable. In the opening's busiest cutscenes (up to ~130 kept segments a frame) it costs
~3.5 ms of CPU a frame, the only place worth making it cheaper (not attempted: it would mean running the SPU kernels on
only the few vertices an odd draw reads).

**PGO mg8r and the candidate edge4p.** The mg7r recipe with `PS3RECOMP_EDGE_GPU=1 PS3RECOMP_EDGE_GPU_ODD=1` in every
training run (work/bench/pgotrain-mg8.sh; profiles in work/pgo-edge4). After the use build only the engine's `main` is
without profile; rsx_edge_gpu_find / _count / _frame / _setup, vk_edge_presubmit / _completed, vk_eng_edge_init, eg_plan
and eg_hook_vput (stale since st1's round) have theirs again. edge4p against hd8 at 800p: quick street -0.25 % (SE 0.47,
8 pairs), plaza within each end state -1.1 % (SE 1.4) / -1.4 % (one run), the 1080p copy -0.03 % (SE 0.20): the same
speed, with the exact odd draws.

## 12. Part D: job 223's loop as native code (agent fe1, 2026-11-24)

Branch `edge-gpu`, step 2 of the plan of 2026-11-24 (docs/STEAM_DECK_PERF.md section 6). Working notes and raw numbers:
work/bench/NOTES.md, "## 2026-11-24 Step 2: finishing Edge (agent fe1)". Code: natives/spu/edge223_job.inc (included by
edge223_native.c), the engine's switch and the lock-free cache hits in rsx_edge_gpu.c, output format 2 in the
shader, vk_edge.inc, the checker and the draw engine.

### 12.1 How a segment goes now (mode 1)

1. The job is staged and its lifted prologue runs as before (the job manager's buffers and tags, the start time).
2. Every pass of main's loop enters the native chunk at 0x6020 (natives.txt `0x6020:0x61D8`):
   - with r84 (the ring's free bytes as the job tracks them) at or below 0xBFFF: the ring's info line and the RSX's
     label are read (0x5210's rule); still at or below 0xBFFF: the loop ends with the completion;
   - the work queue's line, the next segment's work record, config, format info and descriptors are read from guest
     memory; the segment is checked with edge3's plan rules (the two DMA lists as 0x4DF8 builds them), edge2's
     decompression and skinning rules, and the caches are looked up (streams A, B, the weights, the index list);
   - a segment the native cannot make goes to the lifted pass, unclaimed: the job claims and makes it as before
     (other output formats, an odd draw's mesh, a cache fill, ...);
   - otherwise it claims the segment (a lock-line update, only if the index is still the one it read), then:
     the matrices from guest memory (0x5490: translation minus the camera; the extra matrix; 0xD0A8's layout) into
     the upload ring; the ring allocation in the ring's info line (0x7860 / 0x6608); the record published; the hole
     built and PUT (vertex arrays from the output descriptor, index array, draw packets, the label's semaphore, the
     128-byte-line splits, the NOP); r84 and the time budget as main keeps them.
3. The loop's end (0x61D8, lifted): the completion counter (0xE3E8, when the loop ends that way), the tag freed.
4. The draw: as in section 9 (the record by the vertex area's ring offset, binding 1, the cached index list).

### 12.2 What is the same as before, byte for byte

The queue line, the ring's info line (current position, the label last read), the hole's command words, the record,
the matrices in the upload ring, the completion counter. Not reproduced: the job's local store (descriptors, lists,
stack frames: dead at the loop head, a lifted pass fetches and rebuilds what it reads), the NOP's argument words in
the hole (stale local store in the job; the RSX skips them), the 4-byte fenced GET before the hole's PUT, the job's
own reservations.

### 12.3 Pieces, switches, checks

| Piece | Where | What |
|---|---|---|
| The native loop | natives/spu/edge223_job.inc, natives.txt `0x6020:0x61D8` | registered with the other edge2/edge3 rewrites (only with PS3RECOMP_EDGE_GPU set at start) |
| `PS3RECOMP_EDGE_GPU_NATIVE` | rsx_edge_gpu.c `api_native` (appended to the API table, version unchanged), PS3_LIVEAB slot `PS3_LAB_EDGE_GPU_NATIVE` | 1 native (default), 0 edge3's path, 2 check, 3 native and checked segments alternating |
| Check (2 / 3) | edge223_job.inc `nat_check_pass`, eg_skin_snap / eg_hook_vput (`eg_exp_*`) | the lifted pass makes the segment; the native's prediction of the hole's bytes (all but the NOP's arguments), the ring line's current / last label, the allocation size, the record (all but the matrices' upload offsets) and the matrices are compared; another segment claimed in between or a cache entry refilled = "raced"; both reading the label at different moments = "label reads apart" |
| Lock-free cache hits | rsx_edge_gpu.c `ec_find_lf`, `ec_hit_lf`, `ec_take` | 9.6's "cheaper hit path" |
| Format 2 | rsx_edge_gpu.h `RSX_EDGE_OUT_F3_CMP`, the shader, vk_edge.inc, the checker, eng_edge_detect; the module's `eg_fmt2` | piece 3 (12.6) |
| Diagnostics | `PS3RECOMP_EDGE_NATIVE_TSC=1` (cycles in the loop), `PS3RECOMP_EDGE_NATIVE_LOG=<n>` (descriptors left for their format) | default off |

The switches of this round, each read once at start-up, on by default (the engine / the module; tools/play.sh lists
them); =0 gives the behaviour before that piece exactly:

| Switch | Default | Piece | 0 = |
|---|---|---|---|
| `PS3RECOMP_EDGE_GPU_NATIVE` | 1 | 1: part D, the native loop (2 = check, 3 = native and checked mixed; PS3_LIVEAB can flip it) | edge3's path (the lifted loop with the hooks) |
| `PS3RECOMP_EDGE_GPU_LOCKFREE` | 1 | 2: the caches' hits without the lock (engine) | every lookup under the lock |
| `PS3RECOMP_EDGE_NATIVE_FAST` | 1 | 2: the native loop's claim and ring update as one lock-line update, the matrices read as quads (module) | the DMA engine's GETLLAR / PUTLLC, the matrices word by word |
| `PS3RECOMP_EDGE_GPU_FMT2` | 1 | 3: the 2-attribute descriptor on the GPU (module) | that format on the SPU path |

The 5 s report's "native loop" part: jobs, segments made, passes left to the job (reasons 32.. in "native loop left to
the job": 36 an odd draw's mesh, 38 another output format, 44 / 46 / 47 a cache miss / busy / index fill, 50 (before
the extra matrix was added) ...), segments claimed then handed to the job, and the checks' counts.

### 12.4 Results

Conditions: Steam Deck OLED undocked (`window swapchain 1280x800` in every run), the Deck preset, HUD on, PROF=ours,
GPU 1100 MHz, frame-stepped clock + idle 2000, PS3RECOMP_EDGE_GPU=1 PS3RECOMP_EDGE_GPU_ODD=1; quick street (guest 4-20
s), paired runs of edge2-abseq.sh's rotation, 8 pairs, no early stop. Job 223's CPU from the runner's 5 s lines.

| Step | Job 223 ms a frame (us x jobs) | fps | main ms | RSX ms | pool + SPU ms |
|---|---|---|---|---|---|
| edge3's path (NATIVE=0, fe1a) | 5.41 (335 x 16.2) | 52.32 | 17.75 | 14.67 | 65.66 |
| piece 1: the native loop (fe1a) | 3.42 (223 x 15.4) | +1.79 % (SE 0.77) | -0.23 (0.14) | -0.10 (0.05) | -2.29 (0.39) |
| piece 2: + lock-free hits, wws_line_update, matrices as quads (fe1c vs fe1a) | 2.22 (145 x 15.3) | +0.29 % (SE 0.57) | +0.02 (0.12) | -0.26 (0.07) | -1.64 (0.16) |
| piece 3: + format 2 (edge5d, FMT2 1 vs 0, 6 pairs; 12.7) | 1.98 (129 x 15.3) from 2.13 | +0.8 % (SE 0.63) | -0.12 (0.13) | -0.26 (0.08) | -0.17 (0.30) |

Each row against the row before it, on that row's build (pieces 1 and 2: PGO mg8r, no retrain; piece 3: the
candidate). 12.7 has each piece against the candidate with only that piece off, and all of them together.

In-run A/B of piece 1 on the street standing (16 x 300 frames): pool -2.86 ms (SE 0.68), RSX -0.30 (0.13), main -0.15
(0.14), fps +0.9 % (SE 0.86). What is left in a native segment (PS3RECOMP_EDGE_NATIVE_TSC): 9,300-10,800 cycles (3.3-3.8
us) inside the loop: the plan's guest reads and rules, the cache lookups, the matrices (data job 218 wrote on another
core), the hole's PUT (the DMA engine's coherence and the RSX put hook), two lock-line updates.

Exactness: GPU mode 2 bit-exact on the quick street (172 k segments), the plaza route (1.45 M) and the opening (1.94 M,
880 M vertices; cache audits 0 differ); the native check 0 differences over ~1 M segments on the street, 2.5 M on the
plaza, 2.4 M in the opening (mixed with 3.4 M native ones); the odd draws at the draw (verification build) 0 differ on
the street (179) and the opening (303,766); the job replays (mode 0) identical to edge3c's (edge1's recordings 600 /
600 each with FULLPUT, the valP2 set).

### 12.5 What is left of Edge on the CPU, and why it stays

Job 223 in mode 1 now takes ~2.0 ms of pool CPU a frame on the quick street (5.4 before part D, 16.9 in mode 0):
- The native loop, 3.3-3.8 us a segment: the claim on the work queue (the game's job system: other jobs and the PPU
  share those lines), the ring's info line and the RSX's label (the ring protocol with the RSX), the hole's command
  words (the RSX parks at the hole until they are in guest memory; the draw engine reads them through its FIFO
  walker), the record (the draw engine's lookup), the matrices (job 218's output of the frame, read every frame and
  read by the game logic too: section 11), the cache lookups (their validation by write tracking). The single largest
  costs are memory traffic (the matrices a core of job 218 just wrote, the meshes' static descriptors) and the
  DMA engine's PUT path for the hole (coherence, the RSX put hook).
- Per job (~15 a frame): the job's staging by the runner and main's lifted prologue / epilogue (the job manager's
  buffers and tags, the completion counter): ~10 us a job.
- The segments on the SPU path (~1 % of them): the odd draws' meshes (PS3RECOMP_EDGE_GPU_ODD=1, the player's
  choice: 0-2.5 a frame on the street, up to ~130 in the opening's busiest cutscenes), segments whose inputs are being
  cached (an area's first frames). No output format is left on the SPU path (12.6).
Not on the CPU any more for a GPU segment: the decompression, skinning, normal offset and packing (part A), the stream
and index DMA and the index decompression (parts B, C), the list building, the descriptors' DMA, the lifted control
code, 0x5490, the output-compression control, the DMA command emulation and dispatch under them (part D).

### 12.6 Piece 3: the last output format on the GPU

- What was left (PS3RECOMP_EDGE_NATIVE_LOG on the quick street): one custom output descriptor, two attributes, float3
  position at +0 (type 2, 3 components, Edge id 1, RSX attribute 0) and one CMP normal at +12 (type 6, 1 component, id
  2, attribute 2), stride 16: edge1's "pos + normal" (section 1.4). Tiny skinned segments (9-42 vertices, skinning
  type 3), 600-1,540 per 5 s on the quick street (2.5-6 a frame). 0x42E8 resolves only 1- and 3-attribute descriptors
  to the built-in packers; this one goes through 0x8458, the generic attribute packer (~2,000 instructions). Its CMP
  handler (0x927C) uses 0x9C20's constants (scale / bias at 0xE920 / 0xE930), the same fma(v, scale, bias) and cflts 142,
  only its bit assembly is written with shuffles.
- Format 2 (`RSX_EDGE_OUT_F3_CMP`): the shader writes the position words and pack(N) (4 words), its arena vertex is
  format 1's (three 16-byte slots, the third unused), so the draw engine maps attributes 0 and 2 at +0 / +12 with
  stride 16 and the pipeline key keeps its bits; the checker compares 4 words a vertex. The module resolves the
  descriptor (every field: count, stride, offsets, types, components, ids) in eg_plan, eg_dec_begin and the native
  loop's plan; the lifted path's 0x8458 still runs for such a segment when the lifted pass makes it (harmless: its LS
  output is never PUT for a GPU segment).
- Exact: GPU mode 2 on the quick street with format 2 on: every word equal, ~25 k format-2 vertices among them (the
  CMP words counted beside format 1's); the native loop's mixed check 0 differences. `PS3RECOMP_EDGE_GPU_FMT2=0`: the
  format goes back to the SPU path (the reasons return).

### 12.7 Each piece alone and together (leave-one-out on the candidate edge5d)

The candidate edge5d (the final code, PGO mg10r), quick street, 6 rotated pairs a switch, "on" = all defaults, "off"
= the one switch at 0 (the last row: all four at 0 = the code before this round); job 223 from the runner's 5 s lines.

| Switch at 0 | Job 223 ms a frame on -> off | fps off vs on | main ms | RSX ms | pool + SPU ms |
|---|---|---|---|---|---|
| `PS3RECOMP_EDGE_GPU_NATIVE` | 1.99 -> 5.39 | -1.34 % (SE 0.51) | +0.14 (0.10) | +0.21 (0.12) | +3.32 (0.52) |
| `PS3RECOMP_EDGE_GPU_LOCKFREE` | 2.03 -> 2.65 | +0.37 % (SE 1.00) | -0.02 (0.17) | -0.04 (0.10) | -0.40 (0.58) |
| `PS3RECOMP_EDGE_NATIVE_FAST` | 1.96 -> 3.20 | -0.36 % (SE 0.47) | +0.06 (0.09) | +0.14 (0.08) | +1.23 (0.37) |
| `PS3RECOMP_EDGE_GPU_FMT2` | 1.98 -> 2.13 | -0.83 % (SE 0.63) | +0.12 (0.13) | +0.26 (0.08) | +0.17 (0.30) |
| all four | 2.02 -> 5.52 | -2.11 % (SE 0.37) | +0.26 (0.04) | +0.23 (0.09) | +4.08 (0.52) |

Part D carries most of it; the fast lock-line updates are worth 1.2 ms of job 223 (the emulated GETLLAR / PUTLLC are
dear); the lock-free hits save 0.6 ms of job 223 with no frame effect measurable in 6 pairs; format 2 saves 0.15 ms
of job 223 and measured RSX -0.26 ms (more than estimated). Gains within noise are kept (they remove CPU work, none
measures as a cost). The job 223 and pool columns are the solid per-piece numbers; the fps column's batches have SE
0.4-1.0 and differ between sittings: the all-off row's -2.11 % is the high end. In one sitting with all arms
interleaved (12.8) edge5d on vs all off is +0.97 % (SE 0.58), and edge5d all off runs like edge4p (-0.16 %, SE 0.74;
job 223 5.60 vs 5.50 ms): the profile trained with the switches on costs the off paths ~0.1 ms of job 223, no more.

### 12.8 The candidate edge5d

work/port/edge5d: the final code (edge-gpu 8e86fd8), PGO mg10r (work/pgo-edge5, trained on build-pgogen10 with the
launcher's defaults incl. Edge on and ODD=1; every route checked by its draws). The module's functions all matched
their profile; the engine's `main` (start-up) without. sha256: engine
1b86c4c580f57b85398b6bc388f73b1e532967ef1bfd20e6ced789a9178c2f91, module
ba54292ef166ab5db57009ab5ac12f22ca6c766b82f3da091d6c1adee13a05ba. Not installed.

| Check (the Deck preset 800p unless said) | Result |
|---|---|
| **Quick street, one sitting, four arms interleaved (hd8, edge4p, edge5d, edge5d all off), 8 rounds** | edge5d vs hd8 **+1.26 % (SE 0.54)**, pool -3.00 ms (SE 0.65), main -0.11 (0.07); vs edge4p +0.78 % (SE 0.48), pool -2.39; edge5d all off vs edge4p -0.16 % (SE 0.74), vs hd8 +0.30 % (SE 0.39); edge4p vs hd8 +0.49 % (SE 0.56) |
| Quick street vs edge4p (sz3's), 8 pairs, a separate sitting | +1.39 % (SE 0.90; one pair +6.5 %, without it +0.66 %), pool -2.44 ms (SE 0.54), main -0.17, RSX -0.11, p99 -1.4 ms |
| Quick street vs hd8 (edge3c, installed), 8 pairs, a separate sitting | -0.09 % (SE 0.33), pool -2.61 ms (SE 0.27), main +0.16 (0.07), RSX +0.03 (hd8 ran 0.8 fps faster in that sitting than in the four-arm one) |
| Plaza vs edge4p, 6 pairs, within each end state | slow state (8.2 k draws) 58.75 vs 57.77 fps (+1.7 %, SE ~1.4, 3 vs 5 runs), pool -4.2 ms; fast state 70.56 vs one run 69.31 |
| The 1080p 16:10 copy vs edge4p, 6 pairs | +0.07 % (SE 0.19), GPU-bound (GPU busy 22.8 ms both), main -0.38 ms (0.09), pool -3.65 (0.62) |
| GPU busy, 800p | 11.70-11.72 ms on every side (the Edge dispatch 0.26 ms a frame) |
| GPU mode 2, the opening | 2.21 M segments, 980 M vertices, every word equal |
| Job replays (mode 0) | edge1's street and plaza recordings 600 / 600 each (FULLPUT); valP2 the same as edge3c's |
| Cutscene frames | the opening's first in-engine cutscene: whole and right (work/bench/fe1/frames/fe1d-frames) |

The pool's 2.4-4.1 ms a frame are clear in every comparison. At the frame, like for like (the four-arm sitting):
edge5d vs hd8 +1.3 % (SE 0.5); the two two-arm series in other sittings give -0.1 % (SE 0.3) and, for edge5c, +1.9 %
(SE 0.9): 0 to +1.3 % is the honest range. Step 2's gain at the frame is about +1 % (edge5d vs edge4p +0.8 %, on vs
off +1.0 %, one sitting); the main thread sets the pace here (17.6 ms), so the pool's 3 ms show up as ~1 %.

