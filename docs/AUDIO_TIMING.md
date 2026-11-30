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

## 5. Not covered (sections 3 and 6)

- Game mode: the player's sessions run under Steam, whose environment may bring another SDL2 (the start line
  `[cellAudio] SDL <version>, audio driver <name>` now says which) and gamescope; RealtimeKit serves that session too,
  but it was not tested there. The PS3_AUDIO_PRIO lines say whether the request was granted ("NOT CHANGED" if not).
- PS3_AUDIO_CHAIN_PRIO=2 (the chain in SCHED_RR) and PS3_AUDIO_FRAMES above 256: built, not measured. PS3_AUDIO_PRIO=2:
  measured in section 6 (3 stressed runs, a 4-round fps A/B), not on Windows or in game mode.
- A lower TDP (10 W / 8 W) as a test arm: not measured (not allowed in au2's session); the stress arm stands in.
- The player's own fight scene (soldiers, many cars) was not replayed: the street fight plus 4 busy threads reproduces
  the same counter pattern (title gaps, device late ~0).
- Windows (WASAPI) is unchanged: its mixer already runs TIME_CRITICAL with MMCSS "Pro Audio" and a 60 ms buffer; only
  the title-gap counters run there.

## 6. The title's late blocks: PS3_AUDIO_CHAIN_PRIO (agent au2, 2026-11-30)

hd11 has section 3's fix, and the player still heard crackles in heavy fights: lots of cars and soldiers, everything
exploding at once, worse at a 10 W TDP or at 1080p. Their logs showed "device late" at ~0 (the host side holds) but
"title gaps" up to 77 in 10 s: the port played blocks the title had not written. Raw data: work/bench/NOTES.md,
"2026-11-29 Audio: the title's late blocks (agent au2)". Tools: work/bench/au2.

### Who writes the title's audio

- The title never registers a notify queue (no cellAudioCreateNotifyEventQueue / SetNotifyEventQueue in any log), so
  it paces itself. Its sound engine is Wwise (Audiokinetic: the PPU threads AK::EventManager and AK::BankManager).
- A diagnostic build (`-DAU2_DIAG`, run with `PS3_AUDIO_DIAG=<file>`) made each ring page read-only after the mixer
  consumed it. The first store into the page faults once and names its thread. The result: **every page of port 0's
  ring is written by one SPU's DMA PUT**. That SPU is the one SPU of the title's second SPURS instance
  (`CellSpursKernelGroup num=1 prio=255`). Its host thread is a ps3-spu* thread at nice 0, and the number in its name
  changes from run to run. Nothing else runs on that SPU (PS3_FTRACE shows only one lifted image there). Port 1, a
  movie's sound, is written by the PPU thread "Bink Snd" itself.
- Wwise renders 1024-sample frames (21.3 ms). Each frame is one burst of two ring pages (4 blocks), and the ring
  (16 blocks, 85 ms) holds 4 frames. AK::EventManager waits on a semaphore with a 10 ms timeout and reads the ring's read
  index. It then kicks the SPU and answers its events, about 7 a frame: each event-queue receive ends when an SPU busy
  span ends. When the title keeps up, a page is written 37-78 ms before the mixer plays it (p50 58 ms).
- The counter's "lead min 0" means little on its own: a sound that ends in written silence also shows lead 0. "Title
  gaps" is the real signal. The diag build classes each gap: in the reproduction below, 89 of 90 counted gaps were
  late (a block in a page the title had not written again since it was played) and 1 was silence the title meant.

### Reproducing it, and checking against what was played

The scene is work/bench/au2/fight-street.steps: the street save, real clock, and a pad replay (au2/routes) where Cole
aims and fires bolts at the street for 90 s, with infinite energy and invincibility from the cheats' test knob
PS3_CHEATS. The settings are the 1080p copy, the 60 cap and a 1280x800 window, with the GPU on auto. The stress arm runs
n busy threads at nice 0 on CPUs 0-5 (the CPUs the game's threads use) for the whole run. It takes CPU time from the
game's threads in place of a lower TDP, which was not tested (it was not allowed in this session).

To check against what was actually played, the game's real mix went at volume 100 into a PipeWire null sink made for
the run (the speakers stay silent and the default output is unchanged), and pw-record kept that sink's monitor. A
dropout in the recording is a run of 256-2048 frames of exact digital zero with sound on both sides.

| arm (hd11z, 130 s runs) | title gaps (blocks) | dropouts in the recording | xruns (pw-top) |
|---|---|---|---|
| no stress, 2 busy threads, or job 204 +20 / +40 us (PS3_JOBDELAY spin) | 0 (each) | - | 0-2 |
| 4 busy threads, run 1 | 220 (451) | 220 (453 blocks) | 0 |
| 4 busy threads, run 2 | 418 (865) | 418 (867) | 0 |
| 4 busy threads, run 3 | 199 (383) | 200 (391) | 0 |

Every counted gap is in the recording, as whole blocks of silence (1-8 blocks).

### Where a frame's time goes

This comes from work/bench/au2/frames.py. A frame runs from the moment the SPU leaves its idle wait to the frame's last
ring write. The SPU host thread's CPU time and run-queue wait come from /proc schedstat, sampled every 1 ms by the diag's
own thread. The SPU's channel waits and wake-ups come from PS3_FTRACE. Setup: diag build, 4 busy threads, one run each,
values are the mean per frame over ~2,800 frames, in ms.

| | wall | SPU CPU | SPU run-queue wait | SPU blocked on the PPU's replies (of it: wake-up latency) | AK::EventManager CPU / run-queue |
|---|---|---|---|---|---|
| chain at nice 0 (before) | 13.95 | 7.20 | 5.17 | 1.22 (0.36) | 0.77 / 1.03 |
| chain at nice -10 | 11.98 | 7.84 | 1.40 | 1.04 (0.31) | 0.80 / 0.58 |

The mean frame fits in 21.3 ms. The gaps come from the tail. Once the title falls behind, it renders several frames back
to back to catch up. With the chain at nice 0 there were 634 such busy periods out of 1,740; the longest lasted 200 ms
(9 frames), and 103 ms of that was the SPU thread waiting for a CPU. With the chain at -10 there were 378 out of 2,384,
and the longest lasted 71 ms. The SPU's own CPU time, 7-8 ms a frame, is about a third of the budget. So the frame is
late because its two threads wait for a CPU behind the game's threads, not because the mixing is too slow. No native
version of the mixer is needed.

### The fix: PS3_AUDIO_CHAIN_PRIO (default 1) and PS3_AUDIO_PRIO_NICE (default -15)

In engine/libs/audio/cellAudio.c, plus one call where a guest thread starts in sys_ppu_thread.c:

| Switch | What |
|---|---|
| PS3_AUDIO_CHAIN_PRIO=1 (default) | Puts the title's audio chain at nice PS3_AUDIO_CHAIN_NICE (default -10) through RealtimeKit (SDL_LinuxSetThreadPriority): the SPU host thread whose DMA writes a port's ring, plus the guest threads named in PS3_AUDIO_CHAIN_NAMES (default `AK::EventManager`) when they start. 2 = SCHED_RR (not measured). 0 = neither, as before. |
| PS3_AUDIO_PRIO_NICE=-15 (default) | PS3_AUDIO_PRIO=1's level for the mixer and SDL's device thread: one step above the chain (RealtimeKit's floor is -15). -10 = bx1's level, as before. tools/play.sh defaults PS3_AUDIO_PRIO to 2 (SCHED_RR, above any nice level; measured below). |

How the writer is found: from a port's PortStart, the SPU PUT hook (`g_spu_put_hook`, kept by the GCM layer for its
pushbuffer search) is wrapped with a range test until the first PUT lands in that port's ring. That PUT's host thread
is the writer. The mixer then puts GCM's hook back, under the audio mutex and only if ours is still the one in place.
If no SPU writes the ring within 10 s (a PPU writer such as port 1's Bink thread), the hook goes back anyway and only
the named threads count. No page protection and no signal handler are involved, so a syscall writing into the ring
can't hit EFAULT. Cost on the Deck: for port 0 the hook stayed in 71-76 ms and 2 PUTs went through it. For the boot
movie's port 1 it stayed the full 10 s and 59,427 PUTs (~6,000 a second) each paid one range test and one extra call.
After that nothing pays.

The order is host path (-15) > chain (-10) > game (0). With the host path and the chain both at -10, the SDL device
thread shared a CPU with Wwise's SPU thread as an equal, and xruns came back under load.

| arm (4 busy threads, the 1080p copy, 130 s) | title gaps | xruns | recording's dropouts |
|---|---|---|---|
| hd11z (host -10, no chain) | 220, 418, 199 | 0, 0, 0 | 220, 418, 200 |
| host -10, chain -10 | 1, 1, 0, 0, 0 | 2, 1, 8, 2, 2 | 2, 2, 4, 1, 1 |
| host -10, chain -5 | 0, 0, 0 | 0, 2, 0 | 0, 1, 0 |
| host -15, chain -5 | 1, 1 | 0, 2 | 1, 2 |
| **host -15, chain -10 (the defaults)** | 0, 0, 0 | 0, 0, 0 | 0, 0, 0 |
| the fix with PS3_AUDIO_CHAIN_PRIO=0 | 333 | 0 | 331 |

The rows with the chain at -10 or -5 come from engine-only test builds (au2e / au2f / au2g / au2h: hd11z's module and
hd11's engine profile). Each row's runs are listed in NOTES.md. The defaults' third run is the final engine au2h.

What it changes: only when these threads run. What is mixed is the same, sample for sample. Added latency: none (the
queue, the device buffer and the ring are unchanged).

### The candidate au2z (PGO mg16r retrained on the final code)

The same scene, the real mix into the null sink, 130 s per run:

| arm | title gaps | xruns | recording's dropouts | fps (60-120 s) |
|---|---|---|---|---|
| 1080p copy, 4 busy threads, the fix (5 runs) | 0, 0, 0, 0, 0 | 2, 4, 0, 0, 0 | 1, 1, 0, 0, 0 | 30.0, 31.9, 31.4, 30.8, 27.8 |
| 1080p copy, 4 busy threads, PS3_AUDIO_CHAIN_PRIO=0 PS3_AUDIO_PRIO_NICE=-10 (= before, 2 runs) | 329, 56 | 0, 0 | 328, 55 | 29.2, 31.3 |
| the player copy (720p 16:10), no stress, the fix (2 runs) | 0, 0 | 0, 0 | 0, 0 | 60.0, 60.0 (p99 max 19.5, 19.6 ms) |

Across the final engine's 6 stressed runs (au2h + au2z), the title gaps went to 0. What is left is a host xrun burst in 2
of the runs, in a single second each time. The runs at =0 had none, so it may be a cost of the chain's CPU share.

PS3_AUDIO_PRIO=2 (the host path in SCHED_RR through RealtimeKit; measured here for the first time) on au2z, the same
stressed scene, 3 runs: title gaps 0, 1, 0, xruns 0, 0, 0, dropouts in the recording 0, 1, 0, fps 31.6, 28.0, 30.4.
RealtimeKit granted priority 20 every time, the host threads' run-queue wait fell to ~0, and no run hit SIGXCPU or an
RLIMIT_RTTIME problem. Against nice -15 that is 0 xruns in 3 of 3 runs, where 2 of 6 runs had xruns. Its fps cost, from a
4-round A/B on au2z (defaults vs PS3_AUDIO_PRIO=2; the same sitting setup as below): -0.34 % (SE 1.13; rounds -3.62
-0.03 +1.27 +1.02), main +0.14 ms (SE 0.20). That is no cost beyond the noise. **tools/play.sh now defaults it to 2**
through its PS3_OVERLAY_DEFAULTS (the launcher's defaults: the environment and settings.ini still win; checked:
"[overlay] PS3_OVERLAY_DEFAULTS: 1 default(s) applied", then "PS3_AUDIO_PRIO=2: ... SCHED_RR priority 20"). The
engine's own default stays 1 (nice PS3_AUDIO_PRIO_NICE, -15), and so does the binary's PGO profile. Bench runs through
tools/linux_run.py do not get the launcher's defaults: they need PS3_AUDIO_PRIO=2 set themselves.

Fps (quick street, the Deck preset, GPU auto, the async present, a 1280x800 window; docs/STEAM_DECK_PERF.md section 6
"au2"): hd11z 57.70, au2z 57.37, au2z vs hd11z -0.56 % (SE 0.92, 6 rounds), within the noise. The fix alone, on the
same binary (au2z's defaults vs PS3_AUDIO_CHAIN_PRIO=0 PS3_AUDIO_PRIO_NICE=-10): +1.15 % (SE 0.98, 6 rounds). No cost.
