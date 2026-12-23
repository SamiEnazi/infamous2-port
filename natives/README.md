# natives/ -- native versions of the game's heaviest SPU jobs

The PS3 game runs most of its heavy work as "jobs" on the console's SPU cores. The port translates that
SPU code instruction by instruction, which is exact but slow. The files in `spu/` are the same jobs
written as ordinary C with AVX2, checked bit for bit against the translated code (the job replay,
`tools/jobreplay.ps1`: every output byte of 1,753 recorded jobs is equal).

| File | Job | What it does | Off switch (settings.ini or environment) |
|---|---|---|---|
| `spu/edge223_native.c` | 223, Edge geometry | skinning, cull transform, culling, vertex decompression | `PS3_NATIVE_EDGE=0` (per kernel: `PS3_NATIVE_EDGE_SKIN`, `_XF`, `_CULL`, `_DEC` = 0) |
| `spu/job204_native.c` | 204, render list | builds the draw command blocks of a frame | `PS3RECOMP_NATIVE_J204=0` |
| `spu/job216_bsp_native.c` | 216, BSP | the polygon clipper | `PS3_NATIVE_J220=0` |

`PS3_SPU_NATIVE=0` turns all of them off at once. `PS3_NATIVE_FLOAT_LEAN=0` makes their float arithmetic go through the engine's
per-lane reference helpers again (`spu/native_float.h`: the same results, slower). A build without them: `PORT_SPU_NATIVES=0` before Setup.
A native that meets an input it does not know declines, and the translated job runs instead.

Measured on a PC cut down to 4 cores / 8 threads (the cathedral spire, 2026-11-13): 45 -> 54 fps in the
heaviest view, 57 -> 70 fps in a light one.

`spu/natives.txt` tells the build which translated functions each file may take over. They are for the
game's 1.04 code (EU and US discs with the 1.04 update: the same EBOOT); the build stops on another one.

## Credits and licenses

All three files are ports of [ThiagoFraga761/infamous2-pc](https://github.com/ThiagoFraga761/infamous2-pc)
(`edge_kernels_native.c`, `job220_native.c`, `ec5f_native.c`; MIT, Copyright (c) 2026 the infamous2-recomp
contributors) to this game version, with hand-written AVX2 paths added; his MIT notice is at the top of
each file. `spu/simde-0.8.2/` holds the 68 headers of [SIMDe](https://github.com/simd-everywhere/simde)
0.8.2 that the Edge kernels include (MIT, `spu/simde-0.8.2/COPYING`).

## main: the game's main thread

`natives/main` holds functions of the game's own main thread, written by hand as PC code (C++, SSE4.1, FMA3 where the
build has it): the scene nodes' transforms and motion (`scene_nodes.*`), skinned models (`models.cpp`) and the math
they use (`math3d.h`, `trig.h`), the jobs of the render passes (`render_passes.cpp`), the glow of the lamps
(`light_glow.cpp`), the frame's small lists (`phase_lists.cpp`) and the memory copy (`memory_blocks.cpp`).
`game_memory.h` is the only place that knows the PS3's memory format. `main_thread.cpp`
lists every function with its address in the game and puts it into the hook slots `[main1]` of `cheats/hooks.txt`.

* `PS3_PC_MAIN1=0`: off, the translated functions run. `PS3_PC_MAIN1_OFF=<address>,...`: only these stay translated.
* `PS3_PC_MAIN1_CHECK=1`: every call runs both versions on the same input, compares and times them (a table every 10 s).
  `=2`: made-up input first, with zeros, denormals, NaN, infinities and output = input.

Much of the thread's time is not arithmetic but waiting for memory: lists whose nodes lie all over the game's heap.
`trail.h` remembers the order in which a list was walked the last time and fetches the node a few steps ahead;
`read_ahead.cpp` does only that for functions that still run translated (shown as "(ahead)" in the check's table).
The engine does the same for the tick loop (`PS3_D_AHEAD=0`: off), the program lookups and the recorder's blocks.
What a change is worth: `PS3_PC_MAIN1_AB=<address>/<address>/tick/gfx/rec`, then `tools/main1_ab.py` on the run's log.

A function that returns `bool` may leave a call to the game's version (false), before it has changed anything.

A new function: write it, add it to `game_functions.h`, the table in `main_thread.cpp` and `cheats/hooks.txt`, and run
the check on a crowd and a flight route.
