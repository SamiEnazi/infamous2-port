# Audio timing on Linux / the Steam Deck: the late-audio counters and PS3_AUDIO_PRIO

Agent bx1, 2026-11-29. The player heard crackles in heavy scenes (explosions, bombs, cars) on the Steam Deck, mostly
with the 1080p 16:10 settings, sometimes at 800p, while the game stayed at 38 fps or more. No log line showed anything.
Raw data: work/bench/NOTES.md, "2026-11-28 Bugs: 16:9 cost, audio crackle, live settings, Deck preset (agent bx1)".

## 1. The path (engine/libs/audio/cellAudio.c, Linux)

- The title opens one 2-channel port with 16 blocks of 256 samples (85 ms of ring at 48 kHz) and writes PCM into it in
  guest memory (0x58000000). It reads the port's read index; it never asks for the notify queue.
- The mixer thread (`ps3-audio` since this round; before it had no name) wakes every 1 ms (usleep), and whenever the
  SDL queue holds less than 4 blocks (21 ms) it consumes one block from each port, clears it (as the firmware does),
  advances the read index and hands the mix to SDL (`SDL_QueueAudio`).
- SDL (the system's sdl2-compat 2.32.70 on SDL3 3.4.12 on SteamOS) plays it through PipeWire. SDL asks for 256-frame
  device buffers, so PipeWire runs the game's stream, and the whole graph with the speaker, at a 256-frame quantum:
  5.3 ms. SDL's device thread (`SDLAudioP<n>`, a pw_thread_loop) must answer every quantum; when it does not, PipeWire
  counts an xrun on the stream (pw-top's ERR column) and the speaker plays what it has: a crackle.
- Threads and CPUs: `PS3_CPU_PLACE=rsxcore` leaves CPUs 0-5 to every thread but the RSX thread (CPU 6) and its
  recording worker (CPU 7). Both audio threads ran there at nice 0, SCHED_OTHER, with the main thread, four job-pool
  threads and the busiest SPU thread, which keep those six CPUs full in heavy scenes. (SDL3 did not raise its device
  thread; PipeWire's module-rt threads in the game are SCHED_OTHER nice 0 too.)

## 2. The counters (always on)

One line on stderr every 10 s, only when one of them moved, and the totals when the mixer stops:

    [cellAudio] late audio in the last 10 s: queue empty 0, mixer late 2 (max 11.3 ms), device late 1 (max 9.8 ms), title gaps 0 (0 block(s)), lead min 3 block(s)

| Counter | Meaning |
|---|---|
| queue empty | the SDL queue was found empty at a mixer pass: the device had played everything; it plays silence until the mixer refills it |
| mixer late | the mixer woke more than 8 ms after its previous pass (it sleeps 1 ms) |
| device late | the device took nothing from a queue holding data for more than two device buffers (10.7 ms at 256 frames): its thread missed a PipeWire cycle (an xrun of the stream; the exact count is pw-top's ERR, see section 4) |
| title gaps | 1-8 consumed blocks of exact digital silence between blocks of sound on a port (the title had not written them in time) |
| lead min | the fewest written blocks ahead of the read slot when a block was consumed |

Cost: a clock read and a few compares a mixer pass, a scan of the consumed block and of the blocks ahead until the
first silent one; the mix itself is untouched. Also at the start: `[cellAudio] SDL <version>, audio driver <name>,
<rate> Hz, <frames> frames a device buffer`.

## 3. The fix: PS3_AUDIO_PRIO (default 1)

At the mixer's start (engine/libs/audio/cellAudio.c `audio_prio_boost`, `audio_prio_sdl_threads`):

| Value | What |
|---|---|
| 1 (default) | the mixer `ps3-audio` and SDL's device thread(s) `SDLAudioP*` at nice -10, through `SDL_LinuxSetThreadPriority` (setpriority where RLIMIT_NICE allows it, else RealtimeKit) |
| 2 | both in the real-time class, SCHED_RR, through RealtimeKit (`SDL_LinuxSetThreadPriorityAndPolicy`) |
| 0 | neither: both stay at the game's nice 0, as before |

The device thread is found by its name in /proc/self/task, and again every 10 s (a new output device opens a new
thread). One line per thread at the start, e.g. `[cellAudio] PS3_AUDIO_PRIO=1: the SDL device thread SDLAudioP19
(thread 34633): SCHED_OTHER nice 0 -> nice -10`. The process's RLIMIT_NICE is not raised: the game's PPU threads ask
for nice -5 (SetThreadPriority ABOVE_NORMAL), which fails today; a raised limit would have turned those on too.

What it changes: only when the two threads run. The mix, the samples, the queue depth and the latency are the same
(the queue target stays 4 blocks, 21 ms; the device buffer stays 256 frames). Both threads do a little work each time
they wake (a block's mix, one callback a quantum); the fps sitting of the candidate (docs/STEAM_DECK_PERF.md, bx1)
shows no cost.

`PS3_AUDIO_FRAMES=<256..4096>` (a test switch, default 256 = as before): the device buffer SDL asks for, so PipeWire's
quantum while the game plays; the mixer then keeps two device buffers queued. Not needed (section 4) and not measured above 256.

## 4. Measured (Steam Deck OLED, the GPU on auto, sound muted: PS3_AUDIO_VOLUME=0 plays silence through the same path)

The scene: the new game's opening played by itself (work/bench/bx1/opening.py, a copy of tools/pgo_train.py's
opening player on a normal build): the look tutorial, the run down the pier, the gate blown open with bolts, the pier
collapsing, the Beast fight. Real clock, the panel's 1280x800, the 60 fps cap, ~7 minutes a run. The exact xrun count
comes from PipeWire itself (pw-top's ERR column for the game's node, logged once a second by work/bench/bx1/audmon.py,
read-only); the run-queue waits from /proc/<pid>/task/<tid>/schedstat. Settings: the 1080p 16:10 copy
(work/bench/st1/settings-deck-gpuheavy.ini: 1.5x + FSR, SSAO 2) and the player's settings now (720p 16:10, SSAO 1,
soft shadows 1, FX full, far shadows reduced).

| Settings | PS3_AUDIO_PRIO | Runs (time) | xruns (pw-top ERR) | a minute | SDL thread / mixer run-queue wait a wakeup |
|---|---|---|---|---|---|
| 1080p 16:10 copy | 0 (before) | 3 (20.5 min) | **19** (5, 8, 6) | 0.92 | 80-98 / 57-59 us |
| 1080p 16:10 copy | 1 | 3 (20.5 min) | **0** (0, 0, 0) | 0 | 63-76 / 47-50 us |
| the player's 720p 16:10 | 0 (before) | 2 (13.7 min) | **8** (6, 2) | 0.58 | 77-81 / 48-50 us |
| the player's 720p 16:10 | 1 | 2 (13.7 min) | **0** (0, 0) | 0 | 58-61 / 39-44 us |

(Runs bx1au-* on build bx1a, the first pair, and bx1av-* on bx1b: the same audio path, interleaved; the per-run lines
in work/bench/bx1/audtab1.txt.) The mean wait
moves little (it is the rare long wait that misses a 5.3 ms quantum); with nice -10 the device thread is scheduled
ahead of the busy threads when it wakes. Added latency: none (the queue and the device buffer are unchanged).

Where the xruns came (seconds after the opening's anchor, the first play after the cutscenes): the cutscene-to-play
change (-3, +13), the gate's bolts (+63 .. +84), the pier's end and the Beast (+113 .. +197): the heavy moments the
player named. The title was never late: no title gap in any run, and at least 4 blocks (21 ms) written ahead in
every 10 s window logged during play.

The engine's "device late" count is close to the xruns but not the same number: it sees the device's pulls through
the mixer's ~1 ms passes. Calibrated on these runs: every PS3_AUDIO_PRIO=1 run's longest pull gap was <= 10.5 ms (no
xrun), the PS3_AUDIO_PRIO=0 runs' 10.8-12.0 ms; the bound is therefore two quanta (10.7 ms). Checked on the candidate
bx1z (the 1080p copy, one run each): PS3_AUDIO_PRIO=1 0 xruns, device late 0; PS3_AUDIO_PRIO=0 4 xruns (pw-top),
device late 6 (max 11.3 ms). pw-top's ERR stays the exact count.

## 5. Not covered

- Game mode: the player's sessions run under Steam, whose environment may bring another SDL2 (the start line
  `[cellAudio] SDL <version>, audio driver <name>` now says which) and gamescope; RealtimeKit serves that session too,
  but it was not tested there. The PS3_AUDIO_PRIO lines say whether the request was granted ("NOT CHANGED" if not).
- PS3_AUDIO_PRIO=2 (SCHED_RR) and PS3_AUDIO_FRAMES above 256: built, not measured (nice -10 already took the xruns to
  0 in this scene).
- Windows (WASAPI) is unchanged: its mixer already runs TIME_CRITICAL with MMCSS "Pro Audio" and a 60 ms buffer; only
  the title-gap counters run there.
