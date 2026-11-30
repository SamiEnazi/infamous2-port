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
- PS3_AUDIO_FRAMES above 256: built, not measured. PS3_AUDIO_CHAIN_PRIO=2 (the chain in SCHED_RR): measured in
  section 7 (au3): unsafe without a SIGXCPU handler (it ended a run with signal 24). PS3_AUDIO_PRIO=2: measured in
  section 6 (3 stressed runs, a 4-round fps A/B), not on Windows or in game mode.
- A lower TDP (10 W / 8 W) as a test arm: not measured (not allowed in au2's session); the stress arm stands in.
- The player's own fight scene (soldiers, many cars) was not replayed: the street fight plus 4 busy threads reproduces
  the same counter pattern (title gaps, device late ~0). (au3: section 7 replays an explosion scene on a copy of the
  player's save and reproduces their case without a TDP change.)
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

## 7. Round 2: the writer under the player's load (agent au3, 2026-11-30)

hd12 has section 6's fix, and the player still heard crackles: in heavy fights, worse at a 10 W TDP, at higher render
scales, also above 30 fps. Their two hd12 logs show the fix's lines all present (SCHED_RR 20 on the mixer and SDL's device
thread, nice -10 on AK::EventManager and the port-0 writer), the host side at 0 in every 10 s window, and title gaps 5-77
per 10 s. The player plays with the GPU on auto. Raw data: work/bench/NOTES.md, "2026-11-30 Audio round 2: the writer
under the player's load (agent au3)". Tools: work/bench/au3.

### What the bench could and could not reproduce

The TDP was not touched. On hd12 every arm this session could run gave 0 title gaps and 0 dropouts in pw-record's
capture (the real mix into a null sink, 130 s runs):

- the old air-shooting fight with the player's settings (render scale 1.5) on GPU auto and at manual 1400 MHz, 3 runs
  each; render scale 2.0; the 1080p copy;
- the same with six busy threads in SCHED_IDLE on CPUs 0-5 (they take only idle time but burn the package's power and
  keep every SMT sibling busy), and with 6 or 8 busy threads at nice 0;
- an explosion scene on the spot-1 bench save (one or two cars burning at a time), at render scale 2.0 and 1.5.

At 1.5x, GPU auto takes more power than manual 1400: the GPU ran at ~1500 MHz and the cores at 2.06-2.14 GHz, against
2.52-2.58 GHz at manual 1400. A heavier picture lowers the fps and with it the CPU's work a second, so it does not make
the writer's frame harder by itself. Two differences from the player's sessions stayed untested: the lsfg-vk layer
(loaded in every session of theirs with gaps, multiplier 1) and the TDP.

### The player's scene: reproduced

With a copy of the player's save (slot 0: the recruitment-office plaza at night; every run plays a fresh writable copy),
the route work/bench/au3/px2.steps (a pad replay only) turns Cole to the arch, walks him 5.2 s through the park to the
road, then holds the bolt stream (L1 + R1 held), throws a grenade every 2 s (L1 + R2: the player's ice grenades) and a
blast every 6 s (L1 + square) at the traffic for 75 s, the camera sweeping slowly. The cars pile up wrecked on the road;
by 40-48 s two or three burn at once next to a struck taxi, with ice bursts, smoke and people fleeing. hd12, the player's
settings, GPU auto, 3 runs each (the window 5-84 s after the world loads):

| render scale | title gaps a run (per 10 s) | dropouts in the capture | writer CPU | its run-queue | cores | GPU | fps |
|---|---|---|---|---|---|---|---|
| 2.0 (the menu's 1440p) | 484, 399, 285 (61, 50, 36) | 484, 398, 285 | 657-675 ms/s | 30-32 ms/s | 1.77-1.89 GHz | ~1500 MHz | ~31 |
| 1.5 (1080p) | 0, 38, 41 (0, 4.7, 5.2) | 0, 37, 41 | 546-555 ms/s | 38-41 ms/s | 2.14-2.37 GHz | ~1430 MHz | ~50 |

That is the player's pattern (5-77 per 10 s, more at the higher resolution), and every counted gap is a dropout in what
the game played. On GPU auto the higher resolution takes the power for the GPU and the cores drop to ~1.8 GHz; the scene's
explosions bring more voices. The writer's profile there (2.0x): 23.4 M cycles a Wwise frame (the air fight 18.8 M) at
1.60 GHz effective (IPC 2.17): 14.6 ms a frame on average, 16.9 ms in the heaviest third of the seconds.

### Where the writer's frame goes

perf's context-switch records of the whole game (`perf record -e dummy --switch-events --sample-cpu`, user rights only)
give each thread's runs, its run-queue waits (a switch-out flagged "preempt") and its blocks, and which CPU every game
thread was on. perf stat counts the writer's own cycles. The old fight, the player copy at 1.5x, manual 1400, 40 s:

| | no load | six SCHED_IDLE threads |
|---|---|---|
| writer CPU | 361 ms/s | 551 ms/s |
| writer run-queue wait | 12 ms/s (p99 1.0 ms) | 44 ms/s (p99 2.5 ms) |
| cycles a Wwise frame (IPC) | 18.8 M (2.06) | 24.7 M (1.67) |
| effective clock | 2.38 GHz | 2.05 GHz |
| a game thread on its SMT sibling | 54 % of its run time | 45 % (+ the idle threads) |
| busy stretches: CPU / run-queue / waits for AK | 81 / 3 / 17 % | 82 / 7 / 12 % |
| longest busy stretch | 53 ms (CPU 40) | 246 ms (CPU 195) |

The round trips with AK::EventManager come ~8 a frame (389 a second), 0.19 ms each on average (AK's wake-up 0.09). When
it is behind, the writer works back to back. So the writer is CPU-bound: its own work and its round trips fill the
frame. A busy SMT sibling costs it ~30 % more cycles a frame. The run-queue wait is a few % of its time.

The writer's profile (perf record -e cycles:u on its thread; au3/grow.py splits the seconds by how busy the writer was):

| | share | ms a frame, light / heavy seconds | grows |
|---|---|---|---|
| relocmod_008f7300 (11 functions; top 0x3650 15 %) | 41 % | 2.6 / 3.8 | x1.3-2.0: the per-voice path |
| relocmod_0090ce80:0x16D8 | 19 % | 1.48 / 1.55 | x1.05: a fixed per-frame cost (a bus effect, likely the FDN reverb) |
| libsre (the SPU runtime library) | 7 % | 0.47 / 0.62 | x1.3 |
| relocmod_00905b00 | 6 % | 0.44 / 0.55 | x1.24 |
| the engine (spu_wrch_cmd_fast's GET copies and the PUTs' 8-byte copy loop, spu_wrch) | 12 % | 0.73 / 0.88 | x1.2 |
| the float helpers' slow path | 2-3 % | 0.14 / 0.18 | |

In the player's scene at 2.0x (au3pxp-x2, 60 s), the same split, ms a frame in the light / heavy third of the seconds
(the writer at 524 / 792 ms/s): relocmod_008f7300 grows the most (0x3650 1.59 / 2.93, 0x1068 0.67 / 1.18, 0x1888
0.55 / 1.01, 0x2320 0.46 / 0.85, 0x4398 0.34 / 0.62: x1.8 each), relocmod_008f4300 0.48 / 0.85 (x1.8), the float slow
paths 0.39 / 0.63 (x1.6), libsre 0.67 / 0.98, relocmod_0090ce80:0x16D8 1.98 / 2.21 (x1.12), the engine's DMA path 0.93 /
1.24. What grows with the explosions is the per-voice work.

### A reproduction: the writer slowed alone

`PS3_AUDIO_DBG_WDELAY_US=<us>` (bench only, default 0) makes the writer spin that long on its own thread after each PUT
into its ring (about one a Wwise frame): a stand-in for its work taking longer at a lower clock. The old fight, the
player copy at 1.5x, manual 1400, one run each:

| added a frame | writer CPU | title gaps a run (per 10 s of the fight) | dropouts in the capture |
|---|---|---|---|
| 2 ms | 428 ms/s (9.1 ms a frame) | 0 | 0 |
| 4 ms | 525 ms/s (11.2) | 0 | 0 |
| 8 ms | 707 ms/s (15.1) | 19 (2.2) | 19 |
| 12 ms | 846 ms/s (18.0) | 1136 (129) | 1135 |

A cliff between a ~15 and an ~18 ms writer frame; the player's 5-77 per 10 s fall between. The arm sits on that cliff,
so one run says little: hd12's chain at 12 ms gave 1136 gaps in one run and 89 in another.

### The fixes measured in the player's scene

The player's scene at render scale 2.0 on GPU auto, test build au3c (this round's engine, hd12's module), the window
5-84 s; title gaps a run / dropouts in the capture / the writer's CPU:

| arm | run 1 | run 2 | run 3 |
|---|---|---|---|
| hd12's chain (PS3_AUDIO_CHAIN_RT=0, PS3_AUDIO_HOLD=0) | 11 / 11 / 533 ms/s | 62 / 62 / 589 | 290 / 290 / 655 |
| PS3_AUDIO_CHAIN_RT=1 | 445 / 445 / 664 | 19 / 19 / 589 | 192 / 191 / 649 |
| PS3_AUDIO_CHAIN_RT=1 + PS3_AUDIO_HOLD=8 | 0 / 0 / 660 | 0 / 1 / 609 | |
| **PS3_AUDIO_HOLD=8** (the chain as hd12) | **0 / 0 / 686** | | |

(hd12's own binary in the same scene, for scale: 484, 399, 285.) The gap count follows how hard the writer works in that
run (533-686 ms/s), which depends on what blows up. With the hold the three heaviest runs gave no gap: up to 867 waits a
run, the longest 46-47 ms, 9.5-14 s of waiting in all; 1-29 waits a run ran to the floor, and the counters found no gap
there (one 1-block dropout in the capture of the second CHAIN_RT=1 + hold run).

The writer's switches in this scene (2.0x, 30 s): CPU 687 ms/s, run-queue 17 ms/s (p99 1 ms), blocked 297 ms/s; its busy
stretches 86 % CPU, 2 % run-queue, 12 % round trips; the longest 360 ms (318 ms of CPU). The writer is CPU-bound.

### PS3_AUDIO_HOLD (default 4: +21.3 ms) and the menu's "Sound buffer"

The player said yes to the buffer as a menu option (relayed: a fixed delay that never grows, all sounds delayed
together). The size: n = 4 gave 0 title gaps, 0 dropouts in the capture and 0 xruns in 3 of 3 runs of the scene at 2.0x
on GPU auto (heavy runs, the writer at 623-645 ms/s; at most 254 waits a run, the longest 27.6 ms), as n = 8 did, so the
default is the smaller one: **+21.3 ms of latency**, always the same. `PS3_AUDIO_HOLD=0` is exactly hd12's behaviour.

| PS3_AUDIO_HOLD (the scene, 2.0x, GPU auto) | title gaps a run | dropouts in the capture | waits a run (to the floor), the longest |
|---|---|---|---|
| 0 (hd12's binary) | 484, 399, 285 | 484, 398, 285 | - |
| 4 (the default, +21.3 ms; test build au3d) | 0, 0, 0 | 0, 0, 0 | 245 (12), 254 (17), 172 (8); 26.5-27.6 ms |
| 8 (+42.7 ms; au3c, the first two with PS3_AUDIO_CHAIN_RT=1) | 0, 0, 0 | 0, 1, 0 | 614 (17), 1 (1), 867 (29); 45.7-47.4 ms |

The Audio page's row "Sound buffer": Off / Small (21 ms, default) / Large (43 ms) writes PS3_AUDIO_HOLD=0 / 4 / 8 and
takes effect at once (the size is read by the mixer on every pass). If the buffer was off at the start, switching it on
arms the writer search again and the watch begins at the writer's next PUT. Switched off, the mixer stops waiting at
once; the watch stays, so switching back on is immediate. It is Linux / SDL only (the row is greyed out on Windows).

How it works: with `PS3_AUDIO_HOLD=<n>` (0-16) the mixer keeps n more blocks queued for the device (n x 5.33 ms more
latency). When the block it would consume next on a watched port has not been written since it was last
consumed, the mixer waits for it instead of playing the cleared block. A watched port is one whose SPU writer the PUT hook
found: Wwise's port 0. While the mixer waits, the device plays from the queue and the port's read index stops. That
index is the title's audio clock (cellAudioGetPortTimestamp is the block count x 5.33 ms). When the block lands, the
mixer goes on and refills the queue from what the title has written ahead. The samples are the same, only later.

- Written marks: the SPU PUT hook stays in for the whole run. A PUT that ends inside one of the ring's blocks marks that
  block (the hook runs after the copy). The mixer clears the mark when it consumes the block. Cost: one more call and a
  range test for every SPU PUT of the game.
- The wait ends at the latest when the queue is down to two device buffers (10.7 ms); the block is then consumed as
  today (a title gap). A title late by up to n + 2 blocks is not heard.
- A port that ran to that floor is not waited for again until it writes a block, so a writer that stops (a load) costs
  one wait.
- While an unwatched port plays sound (a movie's Bink stream, port 1, written by a PPU thread), the mixer waits for
  nobody: a wait would stop the movie's audio clock too.
- Counted in the 10 s line: `held N (max, sum), held to the floor M`.

### PS3_AUDIO_CHAIN_RT (default 0): the chain in the real-time class, measured and left off

`PS3_AUDIO_CHAIN_RT=1` puts the chain (the ring's SPU writer and AK::EventManager) in SCHED_RR through RealtimeKit at
SDL's HIGH priority (15), below the host path's SCHED_RR 20. RealtimeKit limits a real-time thread to 100 ms of CPU
without blocking (RLIMIT_RTTIME soft; 200 ms hard). Past the soft limit the kernel sends SIGXCPU, whose default action
ends the process. That happened once with section 6's untested mode 2 (`PS3_AUDIO_CHAIN_PRIO=2`, SCHED_RR without a
handler): the game died with signal 24 at ~101 s of a slowed-writer run. So this mode comes with two guards:

- a SIGXCPU handler that takes every real-time audio thread back to SCHED_OTHER at once (their nice levels come back
  afterwards, set from a thread of its own);
- the writer sleeps 1 us on a ring PUT when it has not slept for 40 ms.

Measured against `=0` with the buffer on (n = 4), in the player's scene at 2.0x on GPU auto (a), and in the same scene
with the writer slowed by 12 ms a frame, the stand-in for 10 W (b). 3 runs each, interleaved:

| | title gaps | dropouts in the capture | xruns | waits that ran to the floor | fps | p99 | SIGXCPU fallback |
|---|---|---|---|---|---|---|---|
| (a) RT=1 | 0, 0, 1 | 0, 1, 1 | 0 | 1, 2, 5 | 31.6, 32.5, 34.3 | 35.5, 37.3, 33.8 ms | 2 of 3 runs |
| (a) RT=0 | 0, 0, 0 | 0, 0, 0 | 0 | 13, 2, 39 | 32.4, 33.9, 29.7 | 34.9, 32.8, 38.3 ms | - |
| (b) RT=1 | 17, 42, 48 | 17, 42, 48 | 0 | 58, 71, 166 | 31.7, 32.4, 30.0 | 35.2, 35.1, 37.3 ms | 2 of 3 runs |
| (b) RT=0 | 16, 20, 16 | 16, 20, 16 | 0 | 221, 271, 239 | 35.0, 29.6, 34.6 | 32.5, 37.5, 31.9 ms | - |

The real-time class takes the writer's run-queue wait to ~0 and fewer waits run to the floor. But the gaps are not lower
(higher in (b)), and a real-time audio thread still ran past RLIMIT_RTTIME in 4 of the 6 runs. The fallback caught it
every time and the game went on. The main thread's, the RSX thread's and the job pool's run-queue waits and the fps show
no difference beyond the run-to-run spread. The player's condition was "do not ruin game performance or stability",
and the SIGXCPU fallbacks fail it. So the switch stays, off by default. (In s10's earlier test build with the buffer off,
it gave 445 / 19 / 192 gaps against 11 / 62 / 290 without it, and SIGXCPU in all three runs.)

### The candidate (work/port/au3z)

**work/port/au3z** = edge-gpu 5a245cd (PS3_AUDIO_HOLD default 4, the "Sound buffer" row, PS3_AUDIO_CHAIN_RT default 0),
PGO **mg18r** retrained on that code by au2's recipe. The work: the instrumented build build-pgogen18; the six training
runs of au3/pgotrain-mg18.sh (spin, spot1, videoA, videoB, plaza, street; GPU auto; every one exit_code 0); the merges
mg18 and mg18r (REAL=5 REALW=2: the player's deck.profdata read only). All of it went into the new real directory
**work/pgo-edge12**, made first; work/pgo was never touched. The build reports "PGO: 1 function(s) changed since the
profile and compiled without it; hottest: main" (the engine) and "every compiled function matched its profile" (the
module). sha256: engine 8fc0d2a06e492deda565be476eca45e86ed654b032e9e078988f98507e33cfaf, module
aae62aa6af22a79a5f538f09abca3e554b70526f1db8ab0c6f335688b839ed39. Not installed.

One sitting (rx1/fsser.sh: quick street, the Deck preset 800p, GPU auto, the async present, a 1280x800 window, 6 rounds
alternating; au3/final.out, final-table.txt):

| | fps (SE) | rounds | main / RSX ms | p99 | frames > 33 / > 50 ms a run |
|---|---|---|---|---|---|
| hd12 (au2z) | 56.49 (0.37) | 56.41 55.99 56.15 57.35 57.75 55.30 | 15.94 / 14.13 | 32.9 ms | 3.83 / 0.83 |
| au3z | 56.69 (0.24) | 56.38 56.44 56.67 56.91 56.00 57.74 | 15.89 / 13.78 | 33.5 ms | 4.83 / 1.33 |

au3z vs hd12 by round: fps **+0.38 % (SE 1.00)**, main -0.04 ms (SE 0.16), RSX -0.35 ms (SE 0.08), p99 +0.55 ms (SE 0.88),
frames > 33 ms +1.0 a run (SE 0.45). That is within the noise, except one more frame over 33 ms a run (2.2 SE; worth
watching). The buffer's PUT hook, in for the whole run, costs nothing visible.

The audio check (au3/s11.arms, s11-table.txt; GPU auto, the real mix into the null sink, pw-record; the player's scene
window 5-84 s):

| arm | title gaps | dropouts in the capture | xruns | waits (to the floor), the longest | fps | p99 |
|---|---|---|---|---|---|---|
| the scene, 2.0x, the defaults (Small) | 0, 0, 0 | 0, 0, 0 | 0, 0, 0 | 39 (4), 574 (39), 17 (1); 27.6 ms | 35.6, 31.0, 35.3 | 31.2, 35.4, 32.0 ms |
| the scene, 2.0x, the row's Off (PS3_AUDIO_HOLD=0) | 352 (44 per 10 s) | 351 | 0 | - | 31.7 | 35.0 ms |
| the scene, 1.5x, the defaults | 0 | 0 | 0 | 56 (3) | 51.7 | 23.6 ms |
| the scene, 1.0x (the player copy at scale 1), the defaults | 0 | 0 | 0 | 0 (1) | 59.2 | 19.0 ms |
| au2's arm: the old fight, the 1080p copy, 4 busy threads | 1 (outside the window) | 1 in the whole capture | 0 | 0 (1) | 29.3 | 53.0 ms |
| the SIGXCPU fallback: PS3_AUDIO_CHAIN_RT=1, the writer spinning 150 ms a PUT | - | - | 0 | 1 (890) | 18.1 | - |

The row's Off gives hd12's numbers (hd12 itself: 285-484 gaps). In the last arm one SIGXCPU came, the fallback took all
four real-time audio threads back to their nice levels and the run ended normally (exit code 0). The fallback's log
shows the threads still in SCHED_RR when its RealtimeKit calls began, so the handler's own sched_setscheduler call did
not take; the RealtimeKit calls (milliseconds later, inside the 100 ms between the soft and the hard limit) did. Worth
a look if the switch is ever used; it is off by default.

### The next round: a faster writer (the player asked for the sound engine itself)

Where the writer's time goes in the player's scene at 2.0x on GPU auto (au3pxp-x2: 1.60 GHz effective, 23.4 M cycles
a Wwise frame; ms a frame in the light / heavy third of the seconds; work/bench/au3/grow-pxp.txt):

| piece | share | light / heavy ms | grows | what it likely is |
|---|---|---|---|---|
| relocmod_008f7300 (0x3650, 0x1068, 0x1888, 0x2320, 0x4398, 0x1B78, 0x48F8, ...) | ~41 % | ~4.1 / ~7.3 | x1.8 | the per-voice pipeline (decode / resample / filter / mix into the buses: shuffle-heavy, 4-wide float FMAs; it grows with the number of voices) |
| relocmod_0090ce80:0x16D8 (+0xB50) | ~16 % | 2.2 / 2.5 | x1.1 | a bus effect with a fixed cost and ~110 DMA commands in one function: most likely the FDN reverb (CAkFDNReverbFX; its delay lines stream from main memory) |
| relocmod_008f4300:0x30 | 4.9 % | 0.48 / 0.85 | x1.8 | a per-voice stage (grows like 008f7300) |
| relocmod_00905b00:0x30 | 4.4 % | 0.57 / 0.71 | x1.25 | another bus stage |
| libsre (the SPU runtime library) | 5.7 % | 0.67 / 0.98 | x1.5 | job / DMA bookkeeping |
| the float helpers' slow path (spu__xv_fma/fa/fm_slow) | 3.8 % | 0.39 / 0.63 | x1.6 | denormals / specials out of the fast float path (decaying tails) |
| spu_wrch_cmd_fast + spu_wrch (the engine's DMA path) | ~7.7 % | 0.93 / 1.24 | x1.3 | the GETs' copies (cache misses) and the PUTs' 8-byte copy loop |

The identifications are by behaviour (what grows, the op mix, the DMA count); the modules carry no names.

What it could give at 1.8 GHz in the heaviest seconds (16.9 ms a frame today; ~11 ms is the goal: 10 W margin and a
smaller buffer):
- an exact native of the voice pipeline (AVX2, the lifted code's SPU float rules: round toward zero, no denormals, with a
  check mode against the lift; the audio SPU has no replay harness yet, so the check runs live): if it halves the
  module, ~3.5 ms a frame. Effort: the biggest piece, ~2 rounds (as job 218's natives).
- an exact native of the reverb (0090ce80:0x16D8): halved, ~1.2 ms. ~1 round.
- the float slow path handled exactly in the fast path (flush the denormals the SPU would): ~0.4 ms. Small.
- the PUTs' copy in 16- / 32-byte stores where the guest's 8-byte atomicity allows; GET prefetch: ~0.3 ms. Small, but
  engine-wide (every SPU), so checked with the job replays too.
Together ~5.4 ms: 16.9 -> ~11.5 ms. A better lift (a general change to how the lifter emits SPU floats and LS accesses)
would help every SPU program but is harder to size; measure the voice module's lifted code first.

### Not covered

- The TDP at 10 W (not touched) and the lsfg-vk layer (it would load the plugin's files): the player's sessions had
  both at times; the scene above reproduces their gap pattern without them.
- A faster writer (the per-voice module natively, exactly): the next round's candidate.
- The hold's effect on lip-sync and the title's timers was not measured: each wait stops the title's audio clock (the
  port's read index and its timestamps) for up to ~47 ms, and the mixer then refills the device queue from the blocks the
  title has written ahead. Movies are left alone (no wait while an unwatched port plays sound). The hold is on the
  Linux / SDL mixer only; Windows' WASAPI loop and game mode were not run.
