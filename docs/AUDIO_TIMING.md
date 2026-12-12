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

**Corrected in section 8:** the "0 title gaps, 0 dropouts" in this section is wrong. Both checks were blind to runs
longer than 8 blocks, and every wait that ran to the floor was an 85.3 ms hole (16 blocks).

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

## 8. Round 3: the buffer's 85 ms holes (agent au4, 2026-11-30)

The player played hd13 (section 7's buffer) and said: "Even with the sound buffer, there still A LOT of sound cuts, I
would say the same or worst." A recording of their session (1440p = render scale 2.0, GPU auto, 15 W, the Deck's
speakers, Sound buffer Large = 8; work/bench/live/20261130-142343/) showed why. Details: work/bench/NOTES.md
"2026-11-30 Audio round 3: the buffer's 85 ms holes (agent au4)".

### A correction to section 7

Section 7 said the buffer gave "0 title gaps, 0 dropouts in the capture" in the player's scene. That was wrong. Both
checks were blind to the buffer's own failure:

- the engine's "title gaps" counted only runs of 1..8 silent blocks (AT_GAP_MAX);
- the capture check (au2's rule, as au3/samp.py used it) stopped at 2100 frames, about 8 blocks.

Every time the buffer ran out (a wait "held to the floor"), the listener got a hole of exactly 16 blocks (4096 frames,
85.3 ms) of digital silence, a whole port ring, and neither check could see it. au3's final runs had 1-29 waits to the
floor, so as many 85 ms holes. In the player's session: 103 of 108 dropouts were exactly 16 blocks, one per floor
event (107 floor events, 105 dropouts in the 10 s windows with a counter line).

### The measuring, fixed

- work/bench/au4/silscan.py counts every run of exact digital silence inside sound from 1 ms to 2 s, by length in
  blocks. It reports the silent ms a minute, the longest run, and the count >= 20 ms. au2's wavgaps.py is unchanged.
- The engine's 10 s line also counts "long gaps N (M blocks)", runs of 9 to 375 silent blocks (2 s). This is a counter
  only.
- In the au4 builds the line also has "padded N (M ms of silence, longest X ms), resynced K" and "delay mean (max)".
  The delay is from the PUT that wrote a block to the moment it is mixed, plus the device queue in front of it.

### The true baseline (the scene px2, 2.0x, GPU auto, 3 runs an arm)

| arm | silent ms a minute inside sound, mean (SE) | silent runs a run | of them 16 blocks | >= 20 ms a run |
|---|---|---|---|---|
| hd12 | 3025 (772) | 346 (90), mostly 1-3 blocks | 1 in all 3 runs together | 26.0 (6.7) |
| hd13, buffer Small (4) | 686 (477) | 10.7 (7.4) | 31 of 32 | 10.7 (7.4) |
| hd13, buffer Large (8) | 735 (300) | 11.3 (4.6) | 34 of 34 | 11.3 (4.6) |
| hd13, buffer Off (0) | 535 (238) | 64.0 (24.3) | 0 | 4.0 (2.6) |

So hd13 did cut the silence about 4x against hd12 in this scene, but it changed its shape. hd12 had many 5-16 ms gaps.
hd13 had fewer, much longer cuts, each 85 ms, which are easier to hear. Off at 535 is below hd12 (the same reader)
by chance in the scene's load: those three runs' writer worked 506-576 ms/s against hd12's 595-646 at the same clocks.
An earlier run with hd13 Off at 631 ms/s had 352 gaps, in hd12's range. xruns: 0 in every run.

### The mechanism (a diag build, -DAU4_DIAG; work/bench/au4/mech.py)

The title writes its port ring (16 blocks) in 4-block frames. With the buffer, the mixer waits for a block the title
has not written yet while the device plays from the queue. When the queue is down to the floor (two device buffers),
hd13 gave up. Measured, block by block:

1. The give-up consumes the late block unwritten and marks the port "stalled", so there are no more waits.
2. The queue is far below its target (the base + n blocks), so the mix loop refills it at once. In 0.05 ms it consumes
   the late block and the next 5-9 blocks (6 at Small, 10 at Large), all unwritten, and sends their block events.
3. The title's late PUT lands 0.06-16.8 ms after the give-up (median about 2 ms). By then the reader is already 6-10
   slots past it.
4. The title's frame now sits in slots the reader has just left. The reader meets it again one ring later: exactly 16
   blocks, 85.3 ms. The slots in between are consumed unwritten at the device's pace.

5 of 5 give-ups at Large and 12 of 12 at Small were such ring slips. Nothing is lost: all the title's samples play,
85 ms later. The title was late by the wait plus a few milliseconds, but the burst moved the reader past its frame, so
each give-up cost a whole ring. hd12's reader never waits. A late block there costs just its own gap (1-3 blocks mostly),
but there are many more of them.

### The fix: PS3_AUDIO_HOLD_PAD (default 1 with the buffer; 0 = hd13's give-up)

At the floor the mixer does not give up. It keeps the port's read index where it is and sends no block event. It feeds
the device one device buffer (256 frames, 5.33 ms) of silence each time the queue is down to the floor. When the block
lands, play goes on from it. A late title then costs only the part of its lateness the buffer could not cover.

The wait has a limit, PS3_AUDIO_HOLD_PAD_MS (default 200 ms, from the wait's start), so that a writer that stopped (a
load, a pause, the start-up) never holds the title's audio clock longer. After the limit the port counts as stalled, as
before, and its unwritten blocks are consumed at the device's pace only, one each time the queue is down to the floor,
never in a burst.

What it keeps:
- a movie's Bink port (another port's sound ends the wait, as before);
- the menu row's live switch (switching the buffer off ends a pad at once);
- Off = hd12's reader exactly.

PS3_AUDIO_HOLD_PAD=2 is a test arm: hd13's give-up without the burst.

The limit comes from the diag run (Large, limit 1000 ms for that run):
- 86 waits reached the floor and 85 ended when the block came, after 1-4 device buffers of silence (43 / 26 / 11 / 5).
  The longest such wait was 45 ms.
- The only wait that reached the limit was the start-up, before the title's first block.

200 ms is 4.4x the longest real wait.

### Measured (the scene px2, GPU auto, 3 runs an arm, interleaved; xruns 0 in all 33 runs)

hd12 = work/port/au2z, hd13 = work/port/au3z (Small), the fix = work/port/au4a (Small, the pad on). The capture is
scanned over the fight window (anchor + 5..84 s). The numbers are mean (SE).

| arm | silent ms a minute inside sound | silent runs a run | the longest | >= 20 ms a run | waits to the floor a run |
|---|---|---|---|---|---|
| 2.0x hd12 | 1445 (943) | 174 (96) | 85.3 ms | 10.0 (8.5) | - |
| 2.0x hd13 | 972 (357) | 15.0 (5.5), all 16 blocks | 85.3 ms | 15.0 (5.5) | 7-26 |
| 2.0x **the fix** | **741 (318)** | 123 (47), all 1-5 blocks | **26.7 ms** | **2.7 (1.2)** | 60-216 |
| 2.0x the fix's binary, PAD=0 (hd13's give-up) | 971 (488) | 15.0 (7.5) | 85.3 ms | 15.0 (7.5) | 3-29 |
| 2.0x the fix's binary, PAD=2 (no burst) | 1466 (712) | 139 (70) | 85.3 ms | 16.7 (8.2) | 65-281 |
| 1.5x hd12 | 54 (41) | 9.0 (6.7) | 16.0 ms | 0 | - |
| 1.5x hd13 | 130 (99) | 2.0 (1.5), all 16 blocks | 85.3 ms | 2.0 (1.5) | 1-6 |
| 1.5x **the fix** | **45 (39)** | 7.7 (6.2) | **16.0 ms** | 0 | 1-21 |
| 1.5x + 4 busy threads, all three | 0-11 | 0-1.3 | 0-16 ms | 0 | 1 (the start-up) |

What this shows:

- The fix removes the 85 ms holes. At 2.0x the longest silent run is 26.7 ms (5 blocks) instead of 85.3, and runs of
  20 ms or more fall from 15 to 2.7 a run.
- The total silence falls 972 -> 741 ms a minute (-24 %), but that is inside the run-to-run noise.
- The fix reaches the floor about 8 times as often (124 against 16 times a run), each time with a short pad of about 8
  ms on average. hd13's give-up paid 85 ms at once, and that refilled the queue, which gave slack for the next late
  frames. The pad pays only the lateness, so in a heavy stretch the queue stays near the floor.
- The silence that is left is the writer's own deficit: it is CPU-bound, and only a faster writer removes it.
- The test arm PAD=2 (the give-up without the burst) gives hd12's short gaps and hd12's total. The burst is what made
  the ring slip, but stopping the burst alone is no better than hd12.

**The stress arm does not stand in for 10 W.** The 4 busy threads slow the whole game (28-31 fps against 47-55 at 1.5x),
so the writer has less sound to make each second (about 417 against 523-563 ms of CPU a second), and no arm had a gap.
A real 10 W run was not made, since the TDP may not be changed. What the player hears at 10 W is still unmeasured.

**The added delay.** The engine's counter measures a written block from the PUT to the mix, plus the device queue in
front of it. Fix against PAD=0 on the same binary at 2.0x, over the whole run:
- mean: 84.8 / 77.3 / 83.6 ms against 83.7 / 90.4 / 84.2 ms;
- per 10 s window outside the start-up: 52-105 ms (max 106-114) against 77-105 ms (max 108-118).

The fix's delay is lowest in the heaviest windows, when the queue is near the floor, and goes back to about 86 ms after
the fight. It does not grow over a run. The one ~300 ms maximum in each fix run is in the first 10 s: the start-up wait
ran to the limit (192-197 ms of silence before the title's first block, then one resync).

**HOLD=0 against hd12.** In the baseline, HOLD=0 (hd12's reader on hd13's binary) had less silence than hd12 itself
(535 against 3025 ms a minute). That was chance in the scene's load, not the binary. At the same clocks, the writer did
less work in those three runs (506-576 against 595-646 ms/s), and an earlier HOLD=0 run at 631 ms/s had 352 gaps,
in hd12's range. The gaps follow the writer's load on one curve for both binaries.

**The sitting (no fps cost).** hd13 against the fix: the quick street run, the Deck preset 800p, GPU auto, a 1280x800
window, 6 rounds alternating (work/bench/au4/sit.sh, sit-table.txt; 16:33-16:47).
- fps: hd13 57.65 (SE 0.38), runs 56.00 57.38 57.87 58.85 58.04 57.75; the fix 57.45 (SE 0.45), runs 56.67 57.81 58.73
  57.11 55.87 58.51.
- Fix against hd13 by round: fps -0.32 % (SE 0.97); main +0.13 ms (SE 0.13); RSX +0.09 ms (SE 0.05).
- p99: 34.0 ms against 31.1 ms, -2.92 ms by round (SE 2.15). Frames over 33 ms: 5.17 against 3.67 a run (-1.50, SE
  0.76).

All of it is within the noise, so there is no fps cost. The two binaries share the PGO profile (mg18r); only
cellAudio.c differs.

### The candidate: not built yet

The PGO retrain (into a new real work/pgo-edge13, never work/pgo) waits for the round's final code, since a time
stretch may join it. The chain is written and has not been run: work/bench/au4/chain-cand.sh (build-pgogen19, training
mg19 by au4/pgotrain-mg19.sh, merges mg19 / mg19r by au4/pgomerge-mg19.sh, the candidate work/port/au4z).

### Next (a sketch, not built): a time stretch when the lead runs low

*Built and measured in section 11 (agent st1): it works and is exact at r = 1, but it is off by default; the thresholds
had to be 8 / 12 blocks, not 4 / 8.*

The pad pays a late frame with silence. A stretch would pay it with slightly slower sound: when the title's lead runs
low, the mixer would play its blocks a few percent longer, so the reader takes blocks more slowly and the writer gets
time to catch up before the floor.

- **Where.** In the mixer thread, between `audio_mix_one_block()` (one 256-frame block of the mix) and
  `audio_backend_submit()`. A stretcher with a small output FIFO turns 256 frames into 256 x r frames (a fractional
  carry), and the backend takes a variable frame count (SDL_QueueAudio takes bytes). The read index, block events and
  marks are unchanged: each consumed block still moves the reader by one, so the port is read at the device's rate / r.
- **What it keys on.** The slack before a pad would be needed: (queue - floor) + the title's lead. The lead is the
  number of written slots ahead of the reader (the PUT hook's marks, s_hw_written, counted from the reader's slot).
  - Under about 4 blocks of slack, r ramps from 1.00 towards the maximum, more as the slack nears 0.
  - Above about 8 blocks, r ramps back to 1.00 over a few blocks.
  - No stretch while another port has sound (a Bink movie keeps its sync), and none with the buffer Off (Off stays
    hd12).
- **The ratio.** 1.00-1.04, maybe 1.05. In m1 the fix padded 100-300 ms in a heavy 10 s window at 2.0x (1-3 % of the
  time), and at most 448 ms (4.5 %). A 4 % ceiling covers nearly every window measured. The rest falls to the pad.
- **The fall-back.** If the slack still reaches 0 (the block is not written and the queue is at the floor), the pad
  takes over exactly as now: 5.33 ms of silence at a time, the 200 ms limit, the resync. The stretcher bypasses
  (r = 1, flushed) during a pad, and PS3_AUDIO_HOLD_STRETCH=0 would be the pad alone.
- **How.** WSOLA, which keeps the pitch: overlap-add of about 10 ms windows with a short search for the best overlap,
  and a plain bypass at r = 1. A resampler is cheaper but lowers the pitch (4 % = 68 cents, more than half a semitone,
  audible on voices and music), so it would only serve as an A/B arm.
- **The cost.**
  - CPU: on the mixer thread, not on the writer (the writer is the bottleneck). WSOLA with a decimated search is about
    10-30 µs a block while active (an estimate, not measured), well under 1 % of a core; nothing at r = 1.
  - Latency: up to one window (about 10 ms) while active. The queue never goes above its target, so the delay stays
    bounded as now.
  - Sound: up to 4 % slower in the heaviest stretches. Dialogue in an in-engine scene would drift up to about 40 ms a
    second against the picture while it lasts, the same direction as the pad but smoother. WSOLA's own artefacts at
    <= 5 % are small (some phasiness on steady tones).
  - Code: about 150-250 lines in cellAudio.c, counters ("stretched N blocks, mean / max r"), one diag build, and an
    m1-like series (2.0x and 1.5x, plus the player's Large, 3 runs an arm). silscan cannot see a stretch, so the counter
    must show it.

### Not covered

- The player's own buffer size (Large = 8) with the pad was run once (the diag run), not as a 3-run arm. m1 used the
  default Small.
- 10 W itself: the TDP was not changed, and the busy-thread arm is no stand-in (see above).
- The pad's effect on lip-sync: each pad stops the title's audio clock for its length, as the waits always did.
- Windows' WASAPI loop: the hold and the pad are on the Linux / SDL mixer only.

## 9. The sound engine faster, round S1 (agent se1, 2026-11-30)

Section 7's profile put the writer (Wwise on the audio SPU, host thread ps3-spu2) at 16.9 ms of a 21.3 ms Wwise frame
in the heaviest seconds at 1.8 GHz; the player's last 10 W session showed it ~16 % short of real time. Only a faster
writer fixes that, and the samples must stay the same bit for bit. Raw data: work/bench/NOTES.md, "2026-11-30 Sound
engine speed-up S1 (agent se1)". Tools: work/bench/se1. Code: edge-gpu 8cf8bf0 and the GET prefetch's move (below).

### A live check for audio-SPU natives (PS3_SPU_NATIVE_CHECK, default 0)

The audio SPU runs SPURS tasks, not WWS jobs, so the job replay cannot check a native of its code. The check runs live:

- A **region native** (natives/spu/natives.txt `T@H:C`) takes over a stretch of a lifted function: the lift puts
  `if (spu_native_entry(ctx, T)) goto loc_C;` on the edge from the instruction H into T, and `spu_native_probe(ctx, T)`
  on the lifted code's own fall-through into C (engine/tools/spu_lifter.py, load_native_edges). A relift of all 30
  relocatable modules: 29 byte-identical, relocmod_0090ce80 differs by exactly those four lines.
- With `PS3_SPU_NATIVE_CHECK=<n>`, every n-th entry copies the whole SPU context (the 128 registers, the 256 KB local
  store, the MFC fields) and runs the native on the copy: its GETs read guest memory into the copy, its PUTs are hashed
  and not written, its tag updates see the real MFC's completed tags. Then the lifted region runs on the real context
  as always, its DMA commands and tag updates logged (a GET's source bytes and a PUT's local-store bytes hashed). At
  the probe the two are compared bit for bit: all 128 registers, the whole local store, the MFC parameter fields, the
  tag mask and status, int_enable, the event status and mask, and both DMA logs. The game keeps the lifted result.
- Counted per native: checked, differ, declined (the native refused; the lifted code ran), lost (the lifted code left
  the region another way); a line every 10 s; the first `PS3_SPU_NATIVE_CHECK_DUMP` (4) mismatches in full.
- What it cannot see: effects of a native outside the context and the local store other than DMA, list DMA (counted
  as a mismatch), and a PUT the native would read back through guest memory inside the same region.

### The reverb's two hot loops natively (PS3_NATIVE_REVERB, default 1)

relocmod_0090ce80:0x16D8 is ~3,000 SPU instructions (a state machine around the delay lines, ~14 DMA commands, 7
sub-calls). By the writer's profile (host samples mapped to SPU code by each host region's float operations), 59 % of
it is one loop and 16 % another:

- **0x2AF8..0x2D94, a 4-line FDN.** Four delay lines read and written in place (unaligned 16-byte windows), a 4x4
  transpose, a one-pole filter per line run over the four samples (y = r87 * x - r88 * y_prev), the transpose back, a
  Householder-like mix (the sum times r98 added to each line, each result written one line on), the input buffer Y
  added into the lines and the output tap (C + A - B - D) added into the buffer X; four position words advance by 4.
  Four samples x four lines an iteration, ~38 iterations a call, ~145 calls a Wwise frame.
- **0x22C0..0x2334, a block-delay allpass.** For each sample n: the state pair (s0, s1) becomes (x, y), the sample
  becomes y = (x - s1) * c + s0. No recurrence inside a block, so it vectorizes 8 samples at a time.

Both are region natives (natives/spu/audio_reverb_native.c). The data lanes run natively in the SPU threads' float
mode (round toward zero, flush to zero, denormals are zero), each operation the lean helpers' fast path with the range
verdict collected; an iteration whose results leave the ordinary range is not stored, and it and the rest run in the
exact form. The **last iteration always runs in the lift's own statements** (audio_reverb_tr_*.inc, generated from
spu_lifter.py's own translation by work/bench/se1/gen_tr.py), so every register the loop writes, the lanes the SPU
code does not use included, ends as the lifted loop leaves it. The -0 flush is applied only to the values stored:
under FTZ it only turns -0 into +0, and a zero operand's sign changes no nonzero result of fa / fs / fm / fma. The
native declines (nothing written) unless the code words match, the shuffle patterns and the all-ones mask are the
expected ones, the count is 2..65536, and every buffer lies in the local store with no two overlapping.

**Exactness.** Offline, against the lift's statements run for every iteration: 4,000 + 4,000 random contexts (-0,
denormals, huge values, exponent-255 patterns, misaligned windows), 0 differ. Live, `PS3_SPU_NATIVE_CHECK=1` (every
call checked), at each run's last counter line:

| scene | FDN 0x2AF8: checked / differ / declined | allpass 0x22C0: checked / differ |
|---|---|---|
| px2 (the player's explosion scene), 2.0x | 530,417 / 0 / 8,477 | 33,084 / 0 |
| px2 at 1.5x | 455,126 / 0 / 7,421 | 28,845 / 0 |
| au2's street fight (zone 2 save) | 706,067 / 0 / 11,286 | 44,043 / 0 |

0 lost in every run. The loops issue no DMA (0 DMA operations compared). The declined 1.6 % ran lifted.

**Cost** (m1: px2 at 2.0x, GPU auto, perf on the writer for 60 s, 3 rounds interleaved; se1/m1-table.txt). The
reverb's load is bimodal by run: in 3 of the 15 runs it did half the work for the whole run. Normalised by its helper
0xB50 (called a fixed number of times per reverb pass, unchanged by the native), the function and its natives cost
8.75-9.20 x B50 lifted (6 runs) and 3.81-4.50 x B50 native (9 runs): **2.2x faster**. In the runs with the full reverb
load: 0x16D8 2.1 ms a frame lifted, 0.58 + 0.44 (the natives) = 1.02 ms native: **-1.1 ms a frame** at the writer's
1.6 GHz.

### The float slow path: analysed, no change kept

The lifted code's float contract (spu_helpers.h, spu__xrz_*) already has the SPU's rules in its fast path: MXCSR at
round toward zero with FTZ and DAZ while SPU code runs, so denormals in and out and the truncation cost nothing. The
slow path (spu__xv_fa / fm / fma_slow) runs only when a lane's raw result is at or past FLT_MAX: an exponent-255
operand (the SPU's extended range is Inf / NaN to the host) or a result of 2^128 or more. In the writer these are the
unused lanes of two per-voice IIR filters: 008f4300:0x30's biquad (the sample in the preferred slot; the other three
lanes recurse with the neighbouring coefficients, saturate at Smax and stay there, so two of its fma a sample go
slow: 2.5 % of the writer) and 00907980:0x30 (the same shape, 1.0 %). An exact faster slow body was written and tested
(cvtps_pd with an exponent-255 lane halved and doubled back; cvtpd_ps with results from 2^128 halved and the exponent
raised, which also gives Smax at 2^129: 20 M lanes x 3 ops against spu__*_lane, 0 differ), but it was 5 % slower in a
dependent chain (31.2 against 29.6 TSC ticks an fma). Inlining the slow path would change every lifted function (their
PGO profiles would no longer apply) and add ~250 bytes to each of ~32,000 float sites. Nothing is kept; the cure is a
native of those two filters that computes the sample lane only (S2, below).

### The DMA copies (engine, every SPU)

- `PS3_SPU_PUT_WIDE` (default 1): a PUT's copy into guest memory in 16-byte aligned stores after a byte / doubleword
  head (0 = one doubleword a store). Every aligned doubleword of the guest is still written by one store that covers
  it whole, in ascending order; the RSX copy is unchanged. Unit test: 200,000 copies (sizes 0..16,384, every guest
  alignment 0..63) against gm_copy_to, 0 differ. In the writer: the PUT copy 2.12 % -> 0.95 % of its CPU; the DMA path
  1.48 -> 1.36 ms a frame (the full-reverb runs of m1: nput against all, the same binary).
- `PS3_SPU_GET_PREFETCH` (default 1): a wide GET of 512 bytes or more prefetches the guest lines 512 bytes ahead. In
  se1a it sat in the lean command path only, which the audio SPU's SPURS context does not take (no effect measured:
  the DMA path 1.30 against 1.36 ms a frame, noise); moved into spu_get_copy, which every path uses (build se1g = se1a
  + this move). Unit test: 200,000 GETs against gm_copy_from, 0 differ. In the writer (g1: px2 2.0x, 3 runs on / off,
  se1/g1-table.txt): the GET copy 1.24 / 1.15 / 1.32 % -> 1.12 / 1.11 / 1.18 % of the writer's CPU, the DMA path 1.32
  -> 1.30 ms a frame: a small gain inside ~2 SE, no cost; kept on (exact).

### Combined (se1a = edge-gpu 8cf8bf0, the previous PGO profiles mg18r, no retrain)

The scene px2 (the player's save, 2.0x, GPU auto; perf on the writer 10..70 s after the world loads; 3 runs an arm,
interleaved; mean (SE)). hd14t = work/port/au4a, the installed test build. se1a's engine compiled 15 changed functions
without their profile (spu_wrch_cmd_fast, spu_wrch, mfc_do_transfer: the GET copy and the overlay note left out of line);
the module matched its profile throughout.

| | hd14t | se1a |
|---|---|---|
| the writer's CPU | 703 (30) ms/s | 663 (20) ms/s |
| M cycles a Wwise frame (its clock while it runs) | 24.57 (1.98) (1.63 GHz) | 22.70 (0.75) (1.61 GHz) |
| ms a frame, light / heavy third of the seconds | 12.08 / 17.57 | 10.65 / 17.25 |
| the reverb 0x16D8 + 0xB50 + natives, ms a frame | 2.26 (0.08) | 1.09 (0.19) |
| the DMA path, ms a frame | 1.32 (0.06) | 1.30 (0.06) |
| silent ms a minute inside sound; runs >= 20 ms a run | 1321 (526); 10 (5) | 377 (169); 2 (2) |
| fps; the cores' clock | 31.1 (1.7); 1817 MHz | 31.3 (0.8); 1805 MHz |

The writer's load in this scene varies run to run (the voices; the reverb's load is bimodal), so the totals are noisy;
the pieces' own numbers above are the like-for-like ones. The heavy third moves little: in the busiest seconds the
writer works back to back to catch up, so its CPU a second is near its ceiling either way. The silence falls by ~70 %
but inside a wide spread (hd14t's runs 1940, 1746, 275; se1a's 421, 65, 644 ms a minute).

**The 10 W stand-in (LABELLED: the GPU on manual 1600 MHz, px2 at 2.0x; se1/w1-table.txt).** The fixed GPU clock took
the cores to 1.45 GHz (1.80 on auto) and the writer to 1.29 GHz while it runs, and hd14t then gave **9,732 (SE 1,405)
silent ms a minute** -- the player's 10 W session had 1,573 ms in 10 s (9.4 s a minute): the pattern reproduces.
se1a: 6,850 (1,791) ms a minute (-30 %), runs >= 20 ms 103 (33) -> 77 (31) a run, the writer 792 -> 747 ms/s, 21.74 ->
20.44 M cycles a frame, the reverb 2.37 -> 1.01 ms a frame. At 1.3 GHz the writer is still well short of real time:
S1 alone does not fix 10 W.

**The sitting** (the quick street run, the Deck preset 800p, GPU auto, a 1280x800 window, 6 rounds alternating;
se1/sit-table.txt): hd14t 57.10 (SE 0.48), se1a 57.22 (SE 0.11) fps; by round +0.25 % (SE 0.83), p99 -0.28 ms (SE 1.28),
frames over 33 ms -0.33 a run (SE 0.71). No change: the street has little reverb and few voices.

**Engine-wide.** dm1's replay sets on se1a (FULLPUT): m13rec-213 400/400, rp-rec-220-211-208 200 + the known 100
FAILED of nx_208, j218rec-st-jr 400/400, j220rec-st 500/500, edge1-strec-jr 600/600 -- dm1's table. (The replay serves
DMA from its recording, so it does not run the PUT copy itself; the copy's proof is its unit test.)

### The next round (S2): the voice decoder and the per-voice filters (a plan, not built)

Profile: hd14t in px2 at 2.0x (se1p0-base-1: 25.97 M cycles a Wwise frame at 1.69 GHz; ms a frame in the light / heavy
third of the seconds, au3/grow.py). Sizes are the lifted function's SPU span; loops by their back-edges; what each is
by its code (the modules carry no names). Together the pieces below are ~55 % of the writer and grow x1.4-1.8 with the
voices.

| piece | what it is | SPU size | light / heavy ms | grows |
|---|---|---|---|---|
| 008f7300:0x3650 | an inverse transform: complex-multiply twiddle loops (0x36C0, 0x3738, 0x37C8: fm fm fma fms), a 12-bit bit-reversal by nibble tables (0x3D48, integer), radix butterflies on 128-byte blocks in place (0x3AF8: 12 fa, 12 fs, 7 fm, 13 fma, 69 shuffles an iteration), post loops (0x3E90, 0x3F68, 0x4148) | ~816 instrs, 144 float ops | 1.86 / 2.96 | x1.6 |
| 008f7300:0x1068 | a codebook decode: a bit-serial Huffman tree walk (`a r9,r8,r3; a r44,r9,r9; lqx; rotqby; and` a bit), no float | ~516, 0 float | 0.77 / 1.23 | x1.6 |
| 008f7300:0x1888, 0x1B78 | unpack / copy loops (lqd, stqd, selb) | ~162, ~146 | 0.66 / 0.92, 0.32 / 0.59 | x1.4, x1.8 |
| 008f7300:0x2320 | a stage with 4 float ops (windowing / overlap) | ~234 | 0.56 / 0.91 | x1.6 |
| 008f7300:0x4398 | table-driven (19 lqr, xshw, chx; 11 float ops): a floor / dequantisation stage | ~304 | 0.39 / 0.67 | x1.7 |
| 008f7300:0x48F8, 0x2720 | integer decode loops (many nested) | ~924, ~382 | 0.22 / 0.36, ~0.15 | x1.7 |
| 008f4300:0x30 + its slow path | a per-voice biquad, one sample an iteration (fa, fm, 3 fma); two of its fma a sample take the float slow path through the saturated unused lanes | 56 instrs | 0.56 / 0.88 + ~0.45 / 0.63 | x1.6 |
| 00907980:0x30 + its slow path | the same shape (fm + 4 fma) | ~60 | ~0.15 + 0.15 | |

An integer tree-walk decoder feeding a float inverse transform, per voice: a Vorbis-like codec decoder.

The plan, in order of gain for the effort (each a region or function native with S1's machinery: the data lanes
natively, the last iteration in the lift's own statements, `PS3_SPU_NATIVE_CHECK=1` live in several scenes with 0
mismatches before its switch goes on by default):
1. **The two biquads** (008f4300:0x30, 00907980:0x30): the sample lane only, a scalar chain of ~5 float ops (~20
   cycles a sample against the lifted ~150 plus two slow calls). Small (~0.2 round). ~1.0-1.3 ms off a heavy frame,
   and most of the float slow path with it.
2. **The inverse transform 008f7300:0x3650**, loop by loop: the bit-reversal (integer: exact by construction), the
   twiddle loops and the butterflies (AVX: the same op on the same lanes; the shuffles become fixed permutes). ~1 round.
   Halving it: ~1.5 ms off a heavy frame.
3. **The integer decode stages** (0x1068, 0x1888, 0x1B78, 0x48F8, 0x2720, ~2,100 instructions): integer, so exact by
   construction, but large control flow; the tree walk can become a table decode with the same results. ~1 round.
   Halving them: ~1.5 ms off a heavy frame.

**The loop-level profile** (se1h = se1g with the module's line tables: PORT_SPU_ARCH="-march=x86-64-v3;
-fno-stack-protector;-DSPU_LS_FASTPATH=1;-DSPU_FLOAT_RZ_ONLY=1;-gline-tables-only", work/bench/se1/gbuild.sh; PORT_C_EXTRA
does not reach the module; px2 2.0x, one run; work/bench/se1/s2map.py: each sample's outermost inline frame -> the
lifted line -> the SPU basic block; se1/s2map-7300.txt). 008f7300 was 48.7 % of the writer's samples (the reverb
native on); 20.9 % of its samples had no lifted line (an inlined helper's outer frame lost). Share of the writer:

| SPU range | what | % of the writer |
|---|---|---|
| 0x1068-0x1880 | the codebook tree walks | 5.7 |
| 0x2320-0x26DC | of it the loop 0x2568 alone 4.5 %: an integer sample -> float (csflt, scale 155) times a table value stepped by an integer walk (a, cgt, selb), one sample an iteration, in place: a dequantisation | 4.9 |
| 0x3DF8-0x4310 | the transform's post loops | 3.6 |
| 0x3650-0x3894 | the twiddle loops 0x36C0 / 0x3738 / 0x37C8 | 3.4 |
| 0x1888-0x1B10 | unpack / accumulate (0x1B10: an integer scatter-add loop) | 3.2 |
| 0x4398-0x4858 | its loops 0x45F8 and 0x4728 (1.5 % each) | 3.2 |
| 0x38F0-0x3AF4 | the 26-instruction loops 0x3948 / 0x39B8 (fa, fs, 2 fm, fma) | 3.2 |
| 0x3D48-0x3DF4 | the bit-reversal | 2.9 |
| 0x1B78-0x1E00, 0x48F8-0x5774, 0x2720-0x2D18 | integer decode | 1.8, 1.6, 1.0 |
| 0x3AF8-0x3D2C | the butterflies | 0.6 |

So the transform's butterflies are cheap; its data movement (bit-reversal, twiddles, post loops: ~10 %) and the
dequantisation loop 0x2568 (4.5 %, a simple per-sample loop: the best first target in 008f7300) matter more. Item 2
should start with 0x2568 (~0.2 round, ~0.6 ms off a heavy frame).

S1 (-1.2 ms) plus 1-3 (~4 ms) is the ~16.9 -> ~11.5 ms goal. Left after that: libsre (~1 ms), 00905b00:0x30 (a
1,838-instruction bus stage, ~1 ms), the DMA path (~1.3 ms).

### Not covered

- A function native (one that replaces a whole lifted function) cannot be checked live yet: the lift puts the probe
  only on a region's fall-through; a probe before each return of a hooked function would add it.
- The remaining 25 % of 0x16D8 (a third loop ~6 %, the rest scattered) and its helper 0xB50 (1.7 %) stay lifted.
- No PGO retrain: the test builds reuse mg18r, and se1a's engine compiled the DMA path's changed functions without
  their profile. The install candidate gets a retrain when asked.
- The 10 W stand-in is the GPU on manual 1600 MHz, not a TDP change (not touched).

## 10. The sound engine faster, round S2 (agent se2, 2026-11-30)

Section 9's plan, items 1 and 2: the writer's two per-voice filters and its voice decoder's float loops natively, each
exact bit for bit, each with its own switch (default 1; `=0` = the lifted code as before; tools/play.sh lists them).
Raw data: work/bench/NOTES.md, "2026-11-30 Sound engine speed-up S2 (agent se2)". Tools: work/bench/se2. Code:
natives/spu/audio_biquad_native.c, natives/spu/audio_decode_native.c, their generated `*_tr_*.inc` (the lift's own
statements for a loop body, work/bench/se2/gen_tr2.py) and natives/spu/natives.txt (eight region hooks in three
modules). Code commit edge-gpu c3d46d8.

### The two per-voice biquads (PS3_NATIVE_BIQUAD, default 1; PS3_NATIVE_BIQUAD_4300=0 / _7980=0 one each)

- **008f4300:0x30, its loop 0xC4..0x10C**: y = c11 * y1 + (c7 * y2 + (c13 * x1 + c18 * (x + x2))) (fa, fm, 3 fma), one
  sample an iteration, in place: the quadword holding the sample is loaded, rotated so the sample is the preferred slot,
  run through the five ops in all four lanes, and its preferred slot written back. ~546 samples a call, ~800 calls a
  second in px2.
- **00907980:0x30, its loop 0x108..0x154** (entered at 0x118): y = c16 * y1 + (c19 * y2 + (c18 * x1 + (c20 * x + c17 *
  x2))) (fm, 4 fma), the same shape.

The three lanes the SPU code does not use are not recomputed each iteration as in S1's loops: the history registers
(y1, y2) carry them from one iteration to the next, each lane its own recurrence with the coefficient registers' other
words and the quadword's other words as input. Some of them grow to the SPU's extended range and saturate at Smax
(section 9: the lifted code's slow path). So the last iteration in the lift's statements (S1's way) is not enough alone:
the history it starts from must be exact in every lane. The native therefore computes all four lanes, exactly:

1. the sample lane alone (it depends on no other lane), in single precision under the SPU threads' MXCSR (round toward
   zero, FTZ, DAZ: the SPU's own arithmetic for ordinary values). The verdict per chunk of 256 samples is MXCSR's
   sticky overflow and invalid flags (cleared before the chunk, read after it, put back with the chunk's added; empty
   asm statements keep every op between the two) plus a check that no input has exponent 255 (Inf / NaN to the host);
   a chunk that fails is redone in exact doubles. In px2 no chunk failed (0 of ~40 M samples);
2. all four lanes in exact doubles, as spu_helpers.h's slow path does (spu__xw_wide: an SPU single, exponent 255
   included, is an ordinary double; a product of two 24-bit significands is exact; the round-toward-zero double add or
   fma gives trunc53 of the exact result and masking the low 29 bits gives trunc24 of it; then the SPU's range: from
   2^129 up saturates to +-Smax, below 2^-126 (zero included) becomes +0). The quadword is kept in a register with step
   1's outputs inserted, so no iteration's output feeds the next one's input through this chain; the part that does not
   depend on the recurrence and the recurrence itself run in one loop;
3. the last iteration in the lift's own statements (audio_biquad_tr_*.inc) on the exact registers: the history
   registers handed to it are the exact bit patterns (copies of loaded words, the computed values, or an initial
   register's own bits where the SPU only copies it).

Offline cost (best of 20,000, n = 1,024, realistic coefficients): step 1 7.0, steps 2+3 20.1 TSC ticks a sample, ~32
core cycles, against ~110 TSC ticks for the lift's statements run per iteration (which also take the slow path). A first
version that ran all four lanes in one double chain took ~55 cycles: on Zen 2 the long dependent chain (each op plus four
for the rounding) filled the FP scheduler.

### The voice decoder's float loops (relocmod_008f7300; PS3_NATIVE_DEQUANT / _TWIDDLE / _RADIX2, default 1)

- **The dequantisation loop 0x2568** (in 0x2320's stage; PS3_NATIVE_DEQUANT): a Bresenham-like integer walk over a table
  (r11 += r12; if r11 >= r15 then r11 -= r15, r16 += r13, else r16 += r18), the sample (an integer) converted (csflt,
  scale 0) and multiplied by the table word, in place. ~87 samples a call, ~7,000 calls a second. The integer walk runs
  in all four lanes (each lane independent); the float lanes other than the sample are recomputed by every iteration from
  the loads, so the last iteration in the lift's statements leaves them as the lifted loop does.
- **The inverse transform's twiddle loops 0x36C0 / 0x3738 / 0x37C8** (PS3_NATIVE_TWIDDLE): one complex multiply an
  element (re' = re*c + im*s, im' = im*c - re*s, and the conjugate form; 0x37C8 a pair from both ends), ~92 iterations a
  call, ~800 calls a second each.
- **The transform's radix-2 passes 0x3948 / 0x39B8** (PS3_NATIVE_RADIX2): four data lanes an iteration (sum and
  difference of word pairs picked by shuffle patterns, the difference times the twiddle pair, fm fm fma); the native
  checks the eight pattern registers hold this game's patterns.

All three: each op in single precision under the SPU MXCSR is the SPU's while its result stays below FLT_MAX (an
exponent-255 operand gives Inf / NaN, which fails the same test); every result of an iteration is tested before any of
its stores, an iteration that fails is not stored and it and the rest run in the lift's statements, as always does the
last one; a stored zero is +0. The words are read and written in the SPU's order; where a later read could see an
earlier store of the same iteration (0x37C8's second twiddle pair, the radix-2 passes' twiddle quadword) and the
addresses meet, that iteration runs exactly. Each declines (the lifted loop runs) unless MXCSR is the SPU threads', the
code words match this game's (the natives are registered for any image), the pointers are word-aligned and the count is
in range.

### Exactness

**Offline** (work/bench/se2/test_*.c, built with the lifted TUs' flags; the native against the lift's own statements
run for every iteration, on random contexts: realistic data and coefficients, and adversarial ones: -0, denormals,
exponent-255 words, values near Smin, near FLT_MAX, silence, overlapping buffers, wrong patterns and misaligned
pointers, which must decline). The final code, seeds 21-23 (se2/offline-final.txt): biquad 0xC4 5,805 and 0x118 5,805
contexts, dequantisation 11,388, each twiddle loop 3,906, each radix-2 pass 5,886: **0 differ** (the declined ones are the
misaligned / wrong-pattern contexts, by design). The sample lane's double fallback ran in ~5,900 chunks of each biquad.

**Live** (`PS3_SPU_NATIVE_CHECK=1`: every call; at each run's last counter line, checked / differ; se2/ck.sh):

| scene | biquad 0xC4 | biquad 0x118 | dequant 0x2568 | twiddles (each) | radix-2 (each) |
|---|---|---|---|---|---|
| px2 2.0x (se2a / se2b) | 83,784 / 64,872 | 6,304 / 3,190 | 641,604 / 429,584 | 77,583 / 51,803 | - / 1,164,073 |
| px2 1.5x | 97,692 / 61,519 | 10,348 / 3,607 | 746,862 / 456,174 | 86,423 / 55,338 | - / 1,249,934 |
| street fight | 25,242 / 15,996 | 15,162 / 8,156 | 683,206 / 418,823 | 73,703 / 45,521 | - / 1,117,787 |
| total, differ | 349,105, **0** | 46,767, **0** | 3,376,253, **0** | 390,371, **0** | 3,531,794, **0** |

0 lost, 0 MISMATCH lines; the loops issue no DMA (0 DMA operations compared). Declined (ran lifted): biquad 0xC4 9,
dequantisation 4,152 (fewer than 2 iterations). se2a is the code before two changes (the radix-2 hooks; the sample
lane's ops in four-lane form with zero upper lanes); se2b is the committed code. S1's reverb natives: 0 differ in all
six runs. What the check cannot see: as section 9 (effects outside the context and the local store; none here).
In game (the natives' stats, px2): the biquad 0xC4 ~546 samples a call, no chunk redone in double; the dequantisation
~87 samples a call and the twiddle loops ~92 iterations a call, no range fallback (one exact iteration a call, the
last); the radix-2 passes ~10 iterations a call (~12,000 calls a second each).

### Measured

**m2** (the scene px2, the player's save, 2.0x, GPU auto; perf on the writer 10..70 s after the world loads; 3 runs an
arm, interleaved; mean (SE); se2/m2-table.txt). base = se1a (S1), se2b = all of S2; each piece's arm = se2b with that
switch at 0. The pieces' own groups, ms a Wwise frame at the writer's own clock (all the window / the heavy third of the
seconds), switch off -> on:

| piece | its code | off | on | saving |
|---|---|---|---|---|
| biquads (PS3_NATIVE_BIQUAD) | 008f4300 + 00907980 + the float slow path | 1.59 / 1.97 | 0.81 / 0.96 | -0.78 / -1.01 |
| dequantisation (PS3_NATIVE_DEQUANT) | 008f7300:0x2320 | 0.77 / 0.98 | 0.24 / 0.32 | -0.53 / -0.66 |
| twiddles (PS3_NATIVE_TWIDDLE) | 008f7300:0x3650 | 2.56 / 3.31 | 2.07 / 2.66 | -0.49 / -0.65 |
| radix-2 passes (PS3_NATIVE_RADIX2) | 008f7300:0x3650 | 2.31 / 2.94 | 2.07 / 2.66 | -0.24 / -0.28 |

Together -2.0 ms (all) / -2.6 ms (heavy third) of the writer's frame. By symbol in one pair of runs, the two filters
went from 10.9 % of the writer (008f4300:0x30 5.70, 00907980:0x30 1.44, their slow-path copies 2.55 + 1.22) to 4.7 %
(the natives 3.83 + 0.87): in game the biquad native costs ~76 cycles a sample, not the bench's ~32 (the writer's SMT
sibling is busy in game). The rest of 008f7300 is unchanged in every arm (3.7-4.0 ms a frame).

| | se1a | se2b |
|---|---|---|
| the writer's CPU | 676 (24) ms/s | 594 (14) ms/s |
| M cycles a Wwise frame (its clock while it runs) | 23.26 (1.18) (1.61 GHz) | 19.15 (0.49) (1.51 GHz) |
| ms a frame, light / heavy third | 11.68 / 16.91 | 9.53 / 15.50 |
| silent ms a minute inside sound; runs >= 20 ms a run | 489 (299); 4 (2) | 42 (40); 0 (0) |
| fps; the cores' clock | 31.4 (2.1); 1810 MHz | 31.3 (1.1); 1750 MHz |

The M cycles a frame are the like-for-like figure: -17.7 %. The ms figures understate it: with less CPU work the shared
15 W budget moved to the GPU (the cores 1810 -> 1750 MHz, the writer's own clock 1.61 -> 1.51 GHz). As in S1 the heavy
third moves least (the writer works back to back in the busiest seconds). Silence per run: se1a 219, 1086, 162; se2b 4,
0, 122 ms a minute.

**The 10 W stand-in (LABELLED: the GPU on manual 1600 MHz, px2 at 2.0x, 3 runs an arm interleaved; se2/w2-table.txt).**

| | hd14t (au4a, installed) | se1a | se2b |
|---|---|---|---|
| silent ms a minute (per run) | 8,325 (1,719) (6,044 11,694 7,238) | 6,543 (2,533) (11,569 4,585 3,475) | **464 (219)** (292 203 899) |
| runs >= 20 ms a run; longest | 110 (51); 26.7-85.3 ms | 98 (40); 37.3-74.7 | 3 (3); 10.7-37.3 |
| the writer ms/s; M cycles a frame | 778; 21.36 | 748; 19.77 | 653; 17.99 |
| ms a frame light / heavy (its clock ~1.27 GHz) | 14.74 / 18.17 | 14.17 / 17.65 | 10.91 / 16.76 |

The stand-in reproduces the player's 10 W pattern (section 9: their session 9.4 s a minute; hd14t here 8.3, se1a 6.5,
as se1's w1 6.9). se2b brings it to 0.46 s a minute, 93 % below se1a: at the stand-in's clocks the writer now keeps up
in most seconds; the remaining silence is a few short runs in the heaviest seconds (one run had 9 of 20 ms or more).
This is the stand-in, not a 10 W session: the player's own TDP was not touched.

**The sitting** (the quick street run, the Deck preset 800p, GPU auto, a 1280x800 window, 6 rounds alternating;
se2/sit-table.txt): se1a 57.01 (SE 0.30), se2b 57.25 (SE 0.21) fps; by round +0.44 % (SE 0.71), p99 -1.80 ms (SE 1.61),
frames over 33 ms -0.67 a run (SE 0.88). No change: the street has few voices.

### What is left in the writer (a plan for S3)

From section 9's loop-level map (% of the writer before S2; S2 took the dequantisation loop 0x2568, the twiddle loops
0x36C0 / 0x3738 / 0x37C8 and the 26-instruction loops 0x3948 / 0x39B8 out of it), what is left, in order of gain for the
effort:
- 008f7300's transform, the rest: the post loops 0x3E90 / 0x3F68 (3.6 %: full four-lane loops like the radix-2 passes,
  13 shuffle patterns and 13 float ops an iteration: the same method, ~0.3 round), the bit-reversal 0x3D48 (2.9 %,
  integer: two exits (a swap routine at 0x40AC returns to the loop or leaves by `br 0x3DF8`), so a region native needs a
  probe on both ways out, or the swap's last execution replayed in the lift's statements), 0x4398's loops 0x45F8 /
  0x4728 (3.2 %, table-driven).
- 008f7300's integer decode: the codebook tree walks 0x1068 (5.7 %), the unpack / scatter-add 0x1888 (3.2 %), 0x1B78,
  0x48F8, 0x2720 (4.4 %): integer, exact by construction, large control flow.
- 00905b00:0x30 (a 1,838-instruction bus stage, ~5.9 %), libsre (~5.7 %), the DMA command path (~1.3 ms a frame).
- A function-native probe before each return (section 9, "Not covered") would let whole functions be checked live.

### Not covered

- No PGO retrain: the test builds reuse mg18r (the module's changed TUs compiled without their profile for the changed
  functions; 16 engine functions as in se1g). An install candidate gets a retrain when asked.
- Step 3 of the plan (the integer decode stages) was not started this round (the S3 plan above).
- The biquad native's in-game cost (~76 cycles a sample) is 2.4x its bench cost; a software-pipelined form could take
  some of that back.
- The check's limits are section 9's; the natives here touch nothing outside the context and the local store and
  issue no DMA.
- The 10 W stand-in is the GPU on manual 1600 MHz, not a TDP change (not touched).

## 11. Round 4: a time stretch when the lead runs low, and the sound candidate (agent st1, 2026-11-30)

Section 8's sketch, built and measured: when the title's audio writer runs late, play its blocks a few percent longer
(the pitch kept), so it gets time before the pad's silence. It works as designed, it is exact at r = 1, and it is **off
by default**: at the 10 W stand-in it did not clearly beat the pad alone. Details: work/bench/NOTES.md "2026-11-30 Audio
time stretch and the sound candidate (agent st1)"; tools in work/bench/st1.

### How it works (PS3_AUDIO_HOLD_STRETCH; engine/libs/audio/audio_stretch.h, cellAudio.c; code edge-gpu 714b619)

- **Where.** The Linux / SDL mixer thread, between `audio_mix_one_block()` and the backend. `audio_submit_mix()` became
  `audio_submit_frames(buf, frames)`, so a block can leave longer than 256 frames. Each consumed block still moves the
  read index by one, so while the stretch is on the port is read at the device's rate / r.
- **The key.** Before each mixed block: slack = (the device queue - the floor) / 256 + the title's lead (its written
  blocks from the reader's slot on, the PUT hook's marks), in blocks. Below `PS3_AUDIO_HOLD_STRETCH_LO` (8) the ratio r
  rises from 1, reaching `PS3_AUDIO_HOLD_STRETCH_MAX` (1.04) at half that slack; it stays up until the slack is above
  `PS3_AUDIO_HOLD_STRETCH_HI` (12), then falls back to 1 over 4 blocks.
- **Why 8 and 12, not the sketch's 4 and 8.** The title writes its ring in 4-block frames (every PUT in au4's diag logs is
  8,192 bytes), so the lead at a mixed block is at least 1 and jumps by 4 when a late frame lands. Before a floor event
  the slack is 4-6 blocks; below 4 it was in 4 of 22,598 blocks (st1/slackdiag.py on au4's logs). A threshold of 4 never
  fired in the game (m3's lo4 arm: 0 blocks stretched in 3 runs).
- **The stretcher.** WSOLA in its sparse form. At r > 1, a credit of 256 (r - 1) frames a block accrues. When it is
  positive (at once for the first block of an episode), the block is spliced:
  - a similarity search finds the lag L (128-640 frames, 2.7-13.3 ms) where the block's 256 frames best match the sound
    L frames earlier (normalised cross-correlation of L + R, on a 4x box-filtered copy, then +-3 frames at full rate);
  - the block is cross-faded into that earlier sound over its 256 frames (a raised cosine whose weights sum to 1);
  - then it plays on to the block's end.
  The block leaves 256 + L frames long (the title's own sound, repeated where it repeats best: whole pitch periods for a
  voice or a note), and the credit drops by L. A poor match waits for a better block: the bar is 0.7 and falls 0.1 a
  block, so it waits at most 7 blocks.
- **No delay of its own.** No FIFO: every block leaves in the pass it was mixed. A splice is limited to the room under
  the queue's target (the queue never goes above where a plain block could take it), so the delay stays bounded as
  before.
- **When not.** No stretch while another port has sound (a movie's Bink sound keeps its sync; counted as "another port's
  sound N"), on an unwritten block, for a writer that stopped, or with the buffer Off (Off = hd12's reader exactly). The
  pad stays the fall-back: a pad breaks the stretcher's history (no splice reaches back across the silence) and drops
  any credit owed.
- **Counters** (the 10 s line, next to the pad's): "stretched N blocks (r mean / max), S splices (+M ms), X us a block
  (max Y), another port's sound K". silscan cannot see a stretch (it finds only digital silence): these show it.
- **Bench switches.** `PS3_AUDIO_WAV_PRESTRETCH=<file>`: the mix before the stretcher, and the pads, in AUDIO_WAV's
  format. `PS3_AUDIO_HOLD_STRETCH_AB=1 / 2`: the stretch only in the odd / even 10 s windows, for a within-run A/B.

### Exact at r = 1 (proven in the game) and the bug the proof found

- **Never triggered.** The stretch on but held at r = 1 (`PS3_AUDIO_HOLD_STRETCH_MAX=1.0`: the bypass path, the history
  copied every block), the 10 W stand-in, px2. What the device got (AUDIO_WAV) and the mix before the stretcher (the
  pre-stretch tap = what se2b's path hands the device) were **equal byte for byte**: 22,929 blocks, 122.3 s.
- **Triggered.** With the stretch working (the fixed build), work/bench/st1/splicecheck.py walked both files:
  - **22,644 blocks bit-identical**;
  - **112 splices, each verified to the bit**: the tail an exact copy, the fade equal to the float32 formula on every
    sample;
  - +42,999 frames = 895.8 ms (the counter said +896), 0 mismatches.
- **The bug.** The first triggered run did not verify. A splice's tail (frames 256..256 + L = the sound L frames back)
  read the mixed block at negative offsets when L > 256, so in the engine it read whatever lies before `s_mix_buffer`.
  The offline harness had missed it, because its block pointer pointed into the whole recording. It was fixed (the tail
  reads the history), and the harness now gives the stretcher each block alone in a NaN-guarded buffer: the old code
  gave 41,924 NaN samples in 27 s, the fixed code 0. No measurement used the buggy build except that one run.
- **CPU** (the counters, the mixer thread): 1.9-6.4 us a stretched block on average per run, at most 96 us (a block with
  a splice). At r = 1 only the history copy runs (0.5-0.8 us a block offline).

### The sound, checked without ears (work/bench/st1/sttest.c on the player's session game-1.wav; st1/offline.txt)

- **Bypass.** r = 1 over all 326 s: the output is the input bit for bit.
- **Splices.** Constant r over the 145 s with no dropout: 347 splices at 1.02 (2.5-3.1 a second), 668 at 1.04
  (4.4-5.7 a second); the matches average 0.43-0.68 (the game's mix is dense).
- **Discontinuities.** Per splice, the largest sample-to-sample step in what was played, against the largest step in
  the source frames it was made from: **0 of 1,015 splices above it by more than 1e-3** (-60 dBFS); the largest step
  in all is the source's own in every stretch.
- **Level.** The fade's level against its two sources: mean 0.91-0.98, the lowest 0.65 (-3.7 dB for a few ms on a poor
  match). A level-keeping fade removed the dip but made steps up to 0.04 larger than the source's, so it was not kept.
- **Pitch.** A steady 220 Hz tone with harmonics keeps its pitch: 220.00 / 220.01 Hz at r 1.02 / 1.04 (660.01 / 660.02
  for the third harmonic). A plain resampler gives 215.69 / 211.54 Hz.
- **Listening samples** (work/bench/st1/listen/): the same 10 s of the player's session at r 1.00 (the source), 1.02 and
  1.04, constant for the whole 10 s. That is the worst case: in the game the stretch comes in episodes.

### Measured at the 10 W stand-in (LABELLED: GPU manual 1600 MHz, px2 2.0x, the Small buffer)

**Arms, 3 rounds interleaved (m3).** Silent ms a minute, mean (SE) and per run:

| arm | silent ms a minute | per run |
|---|---|---|
| se2b | 3,412 (334) | 3,783 3,706 2,746 |
| the stretch (1.04, 8 / 12) | 3,268 (1,333) | 3,733 5,310 762 |
| LO 4 (never stretched: se2b's path) | 2,835 (1,468) | 3,455 41 5,011 |
| MAX 1.06 | 1,638 (996) | 762 3,625 527 |
| LO 12 / HI 16 | 2,317 (1,847) | 883 85 5,982 |

The silence follows each run's load, not the arm: the writer's CPU over the window, 516 ms/s -> 41 ms of silence a
minute, 652-664 ms/s -> 3,706-5,982 ms a minute, in every arm.

**Within-run A/B (8 runs).** The stretch on only in every other 10 s window; the two phases across runs put each window
of the scene on and off. Pad ms in a window, on minus off: the defaults +49 (SE 113), MAX 1.06 with LO 12 / HI 16 -125
(SE 143). The splices added about 100 ms in each on window.

**Why it cannot do much here.** Where the pads are, the writer is 10-15 % short of real time (0.5-1.7 s of pads in a
heavy 10 s window). A stretch of 4-6 % for part of the time adds about 1 % of the time in all (+0.6-1.6 s a 122 s run).
So even a perfect stretch could take back at most the ~100 ms a window it adds, which this scene's noise hides.

**se2's figure was not reproduced tonight.** Section 10 gave se2b 464 ms a minute at the stand-in; tonight it gave 3,412
on the same binary, with the same core clocks (1,410-1,520 MHz) and APU power (14.7 W). The writer had more work: 19.0-20.6
against 17.7-18.2 M cycles a Wwise frame (+10 %), at the same IPC (1.79-1.92 against 1.85-1.95) and its own clock (1.28-1.33
GHz). The extra cycles sat in the voice decoder (008f7300: 4.5-4.9 against 4.0-4.4 ms a frame, its transform 2.5-2.7
against 2.2-2.4), which points to more voices in the scene. The temperature was not logged for those runs.

**The decision.** `PS3_AUDIO_HOLD_STRETCH` defaults to 0, the pad alone, exactly as se2b. `=1` turns it on, with MAX 1.04
and LO 8 / HI 12. LO 8 is the lowest threshold that fires at all. MAX 1.06 and LO 12 could not be told apart from the
defaults, and they stretch more sound (LO 12 stretched 1.7x the blocks for 16 % more time).

### Measured elsewhere (px2, 3 rounds interleaved; se2b against the final code with `PS3_AUDIO_HOLD_STRETCH=1`)

Silent ms a minute, mean (SE) and per run:

| arm | se2b | the stretch | stretched a run |
|---|---|---|---|
| GPU auto, 2.0x | 47 (47): 142, 0, 0 | 19 (19): 0, 57, 0 | 169 blocks, 2 splices, +15 ms |
| GPU auto, 1.5x | 0: 0, 0, 0 | 0: 0, 0, 0 | never fired |
| the player's Large buffer at the 10 W stand-in | 2,252 (1,797): 5,817, 73, 867 | 628 (394): 454, 49, 1,381 | 1,525 blocks, +296 ms |

- At GPU auto, S1 + S2 already leave almost nothing for the stretch to fix.
- With Large at the stand-in, the stretch's arm is lower but inside the noise: the writer's load ran 546-678 ms/s across
  the runs.
- The delay: the stretch adds a few ms to the mean, from the queue it fills (2.0x: 79.8 -> 87.9 ms; Large: 84.2 -> 92.7).
  It adds nothing to the maximum (115-139 ms, set by the queue's target). Nothing grew over a run.
- xruns: 0 in all 45 runs of the round so far (pw-top).
- **The menu.** The pause menu at the stand-in, with the stretch on: 0 blocks stretched and no wait at all. The writer
  keeps up there, so the menu needs no gate.

### The sound candidate st1z (S1 + S2 + the pad + the buffer + the stretch, off; not installed)

**Build.** Code edge-gpu 714b619, built with a fresh PGO retrain on the final code. au4's never-run chain was used, with
its paths redone (work/bench/st1/chain-cand.sh), and mg18r's recipe.
- The training: six runs (spin, spot 1, two video routes, the plaza, the street), GPU auto, all exit 0. The profiles
  went into the new real directory work/pgo-edge13: mg19 is the training alone; mg19r adds the player's deck.profdata,
  read only, at weight 2 against 5.
- Both the engine and the module were rebuilt with mg19r:
  - module: every function matched its profile;
  - engine: everything matched but `main` (cold).
- work/port/st1z hashes:
  - engine `2caeb832e72f0033770539513ea3ca1bb5a6f60344d4326d2aed0cd4509702e0`
  - module `ffffec5af135ed7dd1c81a5b5776215f39731fb866e64edd07fb3062ba912cba`
- The S1 / S2 natives all have profile counts now. Their largest block counts in mg19: the reverb FDN 148 M, the
  biquads 51 M / 80 M, the dequantisation 89 M, each twiddle loop 11 M, the radix-2 pass 143 M. The stretch has none:
  it is off, so the training never ran it.

**At the 10 W stand-in** (LABELLED: GPU manual 1600 MHz, px2 2.0x, the Small buffer). The installed hd14t, st1z and se2b,
5 rounds interleaved. xruns 0, the APU at 75-76 °C in every run, the core clocks overlapping (1,388-1,479 MHz).

| | hd14t (installed) | st1z | se2b |
|---|---|---|---|
| silent ms a minute, mean (SE) | 7,699 (2,044) | **989 (627)** | 4,670 (1,482) |
| per run (the same round in each column) | 3,367 7,456 5,832 6,743 15,356 | 16 452 624 371 3,420 | 7,576 308 6,709 1,892 6,652 |
| runs >= 20 ms a run; the longest | 118 (52); 90.7 ms | 13 (12); 90.7 ms | 66 (24); 74.7 ms |
| the writer: ms/s; M cycles a Wwise frame; IPC | 708; 20.37; 2.01 | 586; 17.17; 1.93 | 643; 18.51; 1.87 |
| fps | 30.8 | 33.8 | 31.2 |

- **Against hd14t.** st1z cuts the silence by ~87 % and the runs of 20 ms or more by ~89 %. Every st1z run is far below
  the hd14t run of its round.
- **Against se2b**, the same audio code: the writer used 7 % fewer cycles a frame, in the decoder, its transform, the
  biquads and the DMA path. The retrained profile now covers the natives and the changed DMA path; se2b compiled them
  without their profile. Part of the gap may be the scene (se2b's SE is 1.23 M).
- **The load-matched view.** The 10 s windows binned by the writer's ms/s over the same 10 s (work/bench/st1/winbin.py),
  mean pad ms a window:

  | writer ms/s | hd14t | st1z | se2b |
  |---|---|---|---|
  | 550-600 | 478 | 62 | 424 |
  | 600-650 | 1,517 | 39 | 395 |
  | 650-700 | 2,178 | 347 | 851 |

  The writer's ms/s is not the same scene load on different code (hd14t needs about 1 / 0.84 the cycles for the same
  sound). Scaled by that estimate, hd14t's windows move down a bin and still pad several times more than st1z's.

**The start test** (st1z, GPU auto, px2 2.0x). st1z was started from copies of the player's settings, with the Sound
buffer row Off, Small or Large. Each run played and exited by itself, with xruns 0.
- **Off** is hd12's reader: no hold counters, one 3-block title gap in the run.
- **Small and Large** worked as before: the delay averaged 88.8 and 111.1 ms.
- **The live switch** (the overlay menu's own test script, au3/menutest.sh) went Small -> Large -> Off -> Small. The
  engine applied each change at once ("PS3_AUDIO_HOLD: 4 -> 8 ... live"), and the run's settings copy followed.

**The sitting** (the quick street, the Deck preset 800p, GPU auto, a 1280x800 window, 6 rounds alternating). No fps cost,
and no stutter change within the noise:

| | hd14t | st1z | st1z - hd14t, by round (SE) |
|---|---|---|---|
| fps | 56.96 (SE 0.34) | 57.50 (SE 0.25) | +0.97 % (0.57) |
| p99 | 33.1 ms | 33.7 ms | +0.62 ms (1.30) |
| frames over 33 ms a run | 4.50 | 4.83 | +0.33 (0.67) |

**Not installed.** The coordinator asks the player.

### Not covered

- A real 10 W session: the TDP was not changed. The stand-in is the GPU on manual 1600 MHz, and its load varies a lot
  from run to run and from night to night (section 11 above).
- The stretch's benefit where the writer's shortfall is under ~4 %. That is where it could help, but tonight's
  stand-in was heavier and GPU auto had nothing left to fix. The listening samples are there for the player's ears.
- The stretch on Windows (WASAPI): the hold, the pad and the stretch are on the Linux / SDL mixer only.
- Lip-sync while stretching: up to 4 % slower, in episodes. It is off by default.

## 12. The sound engine faster, round S3 (agent se3, 2026-12-01)

Section 10's S3 plan, item 1 (the transform's rest) and a first piece of item 2 (the integer decode), in the voice
decoder relocmod_008f7300. Each piece is exact bit for bit and has its own switch (default 1; `=0` = the lifted code as
before; tools/play.sh lists them). Raw data: work/bench/NOTES.md, "2026-12-01 Sound engine speed-up S3 (agent se3)". Tools:
work/bench/se3. Code: natives/spu/audio_xform_native.c, natives/spu/audio_unpack_native.c, their generated `*_tr_*.inc`
(the lift's own statements for a loop body, work/bench/se3/gen_tr3.py), natives/spu/natives.txt (seven region hooks) and
one lifter change; code commits edge-gpu 7bd3d4d (se3a) and ab89f2c (se3b: the post loops' fixed shuffles, a faster
code-word check, 0x45F8's decline reasons).

### The pieces

| switch | loops | what they do |
|---|---|---|
| PS3_NATIVE_BITREV | 0x3D48 (+ its swap 0x40AC) | the transform's bit-reversal: a 12-bit index reversed by nibble tables, the 8-byte elements swapped |
| PS3_NATIVE_POST | 0x3E90, 0x3F68, 0x4068 | the transform's post loops: four float lanes, 16 word shuffles and 17 float ops an iteration (0x4068: 3 ops) |
| PS3_NATIVE_PCM | 0x45F8, 0x4728 (in 0x4398) | the output stage: four samples (fm, fma / fms, fm by 1/512), clamped to 16 bits (fcgt / selb), cflts, the halfwords into the interleaved buffer |
| PS3_NATIVE_SCATTER | 0x1B10 (in 0x1888) | the unpack stage's scatter-add: a word added into one of two arrays in turn |

- **The bit-reversal** is integer, but its swap (0x40AC) is a general unaligned one and leaves ~20 registers as the last
  swap that ran set them. With the game's swap pattern (r22) and mask (r21), and the two addresses a < p inside the
  local store, its effect on memory is exactly "x = the 8 bytes at a, y = the 8 at p; a <- y; then p <- x" (the window
  bytes around are written back as they were read; this holds for p - a < 8 too). The native therefore runs in two
  passes: (1) the iteration count and the last iteration L before the last one that swaps (integer only; it declines
  unless no swap before the last iteration touches the nibble table); (2) the swaps before L as plain exchanges,
  iteration L in the lift's own statements (so the swap's registers come out right), the iterations after it skipped
  (they neither swap nor store, and the last one rewrites all their registers), the last iteration in the lift's
  statements. The loop has two ways out (its back edge's fall-through and the swap's `br 0x3DF8`): natives.txt now takes
  `T@H:C+X`, and the lift puts the live check's probe on X's branch too (engine/tools/spu_lifter.py; only this module's
  lift changes).
- **The post loops and the output loops** follow S2's float rules: each op in single precision under the SPU threads'
  MXCSR, every result of an iteration tested below FLT_MAX before its stores, an iteration that fails and the last one
  in the lift's statements, stored zeros +0. Each iteration reads all its quadwords before its stores, as the SPU code
  does, so any overlap is the SPU's. The shuffle patterns must pick whole words; they run as permutes from the pattern
  registers, or (se3b) as fixed shuffles when all twelve are the game's. The output loops' clamp is the lifted fcgt's
  (a denormal or zero compares as 0, as the host compare under DAZ); the clamp constants must have no exponent-255 lane
  and lie below 2^31, so the truncating conversion is the SPU's cflts. The halfword stores go in the SPU's order (its
  read-modify-write of a quadword has nothing else in between).
- **The scatter-add** is integer, in the SPU's load / store order; an address that is not word-aligned stops it (the rest
  in the lift's statements).
- Each native declines (the lifted loop runs) unless the code words are this game's (checked each call, four at a time
  in se3b), MXCSR is the SPU threads' (the float ones) and its other preconditions hold.

### Exactness

**Offline** (work/bench/se3/test_xf.c, test_up.c, built with the lifted TUs' flags; the native against the lift's own
statements run for every iteration, the whole context compared): realistic contexts (the game's patterns, tables and
constants) and adversarial ones (-0, denormals, exponent-255 words, values near FLT_MAX and Smin, random word patterns,
a pattern that is not whole words, twiddles inside the data, the nibble table inside the array or wrapping, the index
past 4095, wrong swap patterns or masks, swaps near the end of the local store, odd output strides, odd clamp
constants, MXCSR not the SPU's, misaligned scatter bases): **0 differ** in every run (the final code's counts below).

**Live** (`PS3_SPU_NATIVE_CHECK=1`: every call; se3a and se3b, three scenes each; work/bench/se3/c1-check.txt, c2-check.txt):

| native | px2 2.0x (se3a + se3b) | px2 1.5x | street fight | total, differ |
|---|---|---|---|---|
| bit-reversal 0x3D48 | 66,912 | 70,088 | 60,237 | 197,237, **0** |
| post 0x3E90, 0x3F68 (each) | 66,912 | 70,088 | 60,237 | 197,237, **0** |
| post 0x4068 | 60,538 | 63,565 | 54,069 | 178,172, **0** |
| output 0x45F8 | 91,070 | 94,481 | 83,161 | 268,712, **0** |
| output 0x4728 | 75,253 | 77,631 | 70,164 | 223,048, **0** |
| scatter-add 0x1B10 | 5,251,455 | 5,351,693 | 5,144,845 | 15,747,993, **0** |

0 lost (the probe on 0x411C saw the bit-reversal's second way out), 0 MISMATCH lines, 0 DMA operations compared (none of
the loops issues DMA). S1's and S2's natives: 0 differ in all six runs too. Declined, so run lifted: 0x45F8 in ~7 % of
its calls, all because r30 (loaded from the module's 0x57F0) was not a whole-word pattern then (se3b's reason counters).
In game (px2), a call is ~387 bit-reversal iterations (2 in the lift's statements), 48 / 48 / 162 post iterations, ~64 /
~77 output iterations, and only ~4.3 scatter-add iterations. What the check cannot see: section 9's limits (effects
outside the context and the local store; these loops have none).

### Measured (se3b = the final code on st1z's profiles mg19r, no retrain; base st1z)

**m1** (px2, the player's save, 2.0x, GPU auto; perf on the writer 10..70 s after the world loads; 3 rounds interleaved;
work/bench/se3/m1-table.txt). Each piece's own code, ms a Wwise frame at the writer's own clock (all the window / the
heavy third of the seconds), its switch off -> on in the same binary:

| piece | its code | off | on | saving |
|---|---|---|---|---|
| bit-reversal (PS3_NATIVE_BITREV) | 008f7300:0x3650 (+ its chunks) | 1.76 / 2.30 | 1.26 / 1.70 | -0.50 / -0.60 |
| post loops (PS3_NATIVE_POST) | 008f7300:0x3650 | 1.49 / 1.96 | 1.26 / 1.70 | -0.23 / -0.26 |
| output loops (PS3_NATIVE_PCM) | 008f7300:0x4398 | 0.62 / 0.80 | 0.20 / 0.27 | -0.42 / -0.53 |
| scatter-add (PS3_NATIVE_SCATTER) | 008f7300:0x1888 + 0xEF0 | 1.01 / 1.33 | 0.82 / 1.17 | -0.19 / -0.16 |

Together -1.34 / -1.55 ms of the writer's frame (~2.0 M cycles). One catch, from not retraining: st1z's PGO-compiled
0x1888 stage inlines its callee 0xEF0; with the hook in the stage (the same profiles) se3b's does not. Against st1z the
0x1888 stage is therefore about even (0.90 -> 0.82 ms a frame, the heavy third 1.10 -> 1.17). A retrain on the final code
should give the inlining back.

**st1z against se3b in px2 2.0x, GPU auto** (m1 and f1 pooled, 7 runs an arm; f1 = 4 rounds with the order alternating):

| | st1z | se3b |
|---|---|---|
| the writer's CPU | 562 (18) ms/s | 517 (19) ms/s |
| M cycles a Wwise frame (its clock 1.47 / 1.48 GHz) | 17.69 (0.77) | 16.36 (0.99) |
| ms a frame, light / heavy third | 8.84 / 14.82 | 8.02 / 13.88 |
| S3's code (0x3650 + 0x4398 + 0x1888 stages) | 3.33 ms a frame | 2.27 ms a frame |
| the rest of 008f7300 (unchanged code: the same load) | 2.40 | 2.46 |
| silent ms a minute inside sound | 22 (18) | 5 (5) |

The M cycles a frame -7.5 % (S3's own code -1.06 ms a frame); the writer's totals swing with the scene by more than that
(SE ~1 M cycles), so the stages' own figures are the like-for-like ones. **fps:** m1 alone gave st1z 33.7 against se3b's
29.3, but there se3b always ran second in its round, right after st1z. f1 alternates the order: st1z 31.5 (0.8), se3b 31.2
(1.0). In f1 the second run of a pair was slower whichever build it was (29.5-31.7 fps, against 31.2-33.5 for the first).

**The 10 W stand-in (LABELLED: the GPU on manual 1600 MHz, px2 at 2.0x, 5 rounds, the order alternating; se3/w1-*.txt).**

| | st1z | se3b |
|---|---|---|
| silent ms a minute (per run, rounds 1..5) | 1,544 (985) (5,335 101 648 1,551 85) | 915 (369) (1,288 899 57 235 2,094) |
| runs >= 20 ms a run; longest | 15.4 (12.0); 10.7-48.0 ms | 13.8 (5.9); 16.0-58.7 ms |
| the writer: M cycles a frame (its clock) | 17.66 (0.83) (1.28 GHz) | 17.00 (0.38) (1.25 GHz) |
| S3's code, ms a frame | 3.87 | 2.85 |
| the reverb (S1's 0x16D8 + its natives), ms a frame | 1.16 (runs 1.55 0.79 0.84 1.58 1.02) | 1.55 (1.67 1.67 1.61 1.20 1.63) |
| fps; the cores; the APU temperature | 32.4; 1,461 MHz; 75.6-76.4 °C | 31.5; 1,442 MHz; 75.9-76.6 °C |

xruns 0 in all 10 runs. The reverb's load is bimodal by run (section 9): 3 of the 5 st1z runs drew its light mode,
1 of the 5 se3b runs did, and the full mode costs ~0.6 ms a frame more with its DMA. By that mode: full reverb st1z 3,443
(n = 2) against se3b 1,085 (n = 4) ms a minute; light st1z 278 (n = 3) against se3b 235 (n = 1). st1's load-matched
view (10 s windows binned by the writer's ms/s, se3/w1-winbin.txt) is printed there, but it bins se3b's windows a bin too
high: the same scene load costs se3b ~7 % fewer cycles. This is the stand-in, not a 10 W session.

**The sitting** (the quick street, the Deck preset 800p, GPU auto, a 1280x800 window, 6 rounds alternating;
se3/sit-table.txt): st1z 58.11 (SE 0.28), se3b 57.80 (SE 0.18) fps; by round -0.52 % (SE 0.40), p99 -0.63 ms (SE 1.04),
frames over 33 ms +0.33 a run (SE 0.42). No change.

### What is left in the writer (a plan for S4, not built)

The writer's cycles by function in se3b (px2 2.0x, the mean of m1's three "all" runs, % of the writer):

| function | % | what it is |
|---|---|---|
| 008f7300:0x1068 | 9.8 | the codebook decode: five variants (0x10E8, 0x1250, 0x1430, 0x1608, 0x1760) of one per-symbol loop (~60 SPU instructions) around a bit-serial tree walk (13-16 a bit) |
| spu_wrch_cmd_fast + mfc_do_transfer | 9.3 | the DMA command path (engine) |
| 00905b00:0x30 | 6.8 | the bus stage: one 1,838-instruction function, control-heavy (a 253-instruction loop with 34 branches inside, small integer loops; 1 float op in its big loop) |
| libsre 2A080:0x1450 (+ 20280:0x290) | 5.4 (+ 0.8) | the SPURS runtime's code (lifted firmware) |
| 008f7300:0x1B78 | 5.4 | integer decode (unpack / copy) |
| the reverb 0090ce80 (0x16D8, fdn_2af8, 0xB50) | 9.2 | S1's natives and the rest of the function |
| r2_pass, bq_4300 / 7980, dq_2568 (S2's natives) | 3.7, 3.3 / 0.8, 1.6 | |
| 008f7300:0xEF0 | 3.6 | the 0x1888 stage's per-element callee (inlined again after a retrain, probably) |
| 008ed580:0x568 / 0xB10 | 3.3 / 1.3 | another Wwise module |
| 008f7300:0x3650, 0x48F8, 0x2720, 0x35E8 | 2.9, 2.5, 1.6, 1.1 | the transform's rest, integer decode loops |
| S3's natives (sa_1b10, br_3d48, pc_*, po_*) | 2.6, 1.6, 1.4, ~1 | |

In order of gain for the effort:
1. **The codebook decode 0x1068** (~10 %): one native per variant of the per-symbol loop, the tree walk inside it (a
   table walk with the same results; integer, exact by construction). The inner walk has two ways out (a leaf at
   `brhnz` to 0x1710, or the bits running out), so a region native around the inner loop alone needs a lifter hook with
   two continuations (the native's return value picking the label); around the outer loop it has one. ~1 round;
   halving it: ~1 ms off a heavy frame.
2. **0x1B78, 0x48F8, 0x2720** (~9.5 % together): integer, as above; size each by its loops first (work/bench/se3/loops.py).
3. **The scatter-add's per-call cost**: ~4.3 iterations a call, so the native's entry and its last iteration in the lift's
   statements dominate (offline 29 against 41 TSC ticks an iteration on such calls, against 5 against 21 on long ones).
   A last iteration written as vector C (integer: exact by construction) would take most of that.
4. **The biquad's in-game cost** (bq_4300 3.3 %: ~76 cycles a sample in game against ~32 offline, the writer's SMT sibling
   busy): a software-pipelined form, two samples' independent work interleaved.
5. **00905b00:0x30** (6.8 %) and **libsre** (6.2 %): large, branchy, little float work; no single loop stands out
   without a block-level profile. The next step is se1's line-table build (se1/gbuild.sh, s2map.py) on se3b, then the
   hottest blocks as region natives. The DMA path (9.3 %) is the engine's: the command path's fixed cost per command.
6. A PGO retrain on the final code (an install candidate gets one anyway) should give back 0xEF0's inlining.

### Not covered

- No PGO retrain: se3b reuses st1z's mg19r. The hooked functions keep their profiles, but the compiler no longer
  inlines 0xEF0 into the 0x1888 stage (above); the new natives have no counts.
- Item 2 of the S3 plan beyond the scatter-add (the codebook decode, 0x1B78, 0x48F8, 0x2720) was not started.
- 0x45F8 declines in ~7 % of its calls (r30 not a whole-word pattern then: the lifted loop runs; a general shufb form
  would take those too).
- The check's limits are section 9's; the natives touch nothing outside the context and the local store and issue no DMA.
- The 10 W stand-in is the GPU on manual 1600 MHz, not a TDP change (not touched). Its runs split by the reverb's mode,
  so 5 rounds leave a wide spread.

### The candidate se3z, and se3h (agent cz2, 2026-12-01; not installed)

The install candidate of the sound work through S3. No new code: a PGO retrain on the final code (03551e0), the checks, and
one change of plan after the sitting. Raw data: work/bench/NOTES.md, "2026-12-01 The sound candidate se3z (agent cz2)"; tools
work/bench/cz2.

**The retrain.** st1's chain with its paths redone (cz2/chain-cand.sh), mg19r's recipe: six training runs (spin, spot 1, two
video routes, the plaza, the street), GPU auto, all exit 0. The profiles are in the new real directory work/pgo-edge14: mg20
(the training alone) and mg20r (with the player's deck.profdata, read only, weight 2 against 5).
- Every S3 native now has counts (mg20, the largest block count): the scatter-add 156 M, the bit-reversal 45 M, the post
  loops 5.7 / 5.7 / 22 M, the output loops 11.0 / 10.9 M.
- se3z (work/port/se3z, both binaries on mg20r): the module matched its profile in every function; the engine in all but
  `main` (cold), as st1z.
- **0xEF0 is inlined into the 0x1888 stage again** (the stage 8,110 bytes with no call to 0xEF0, as st1z's; se3b called it).
  Against the unchanged rest of the decoder the stage costs the same as st1z's (about a third of `dec` in both), so the
  inlining gave back nothing measurable.

**Exact.** The live check (`PS3_SPU_NATIVE_CHECK=1`, every call, px2 2.0x): every audio native 0 differ, 0 lost.
- S3: the bit-reversal 29,166, the post loops 29,166 / 29,166 / 26,385, the output loops 40,440 / 33,078, the scatter-add
  2,512,791.
- S1's and S2's natives 0 differ too. The limits are section 9's.

**The 10 W stand-in** (LABELLED: the GPU on manual 1600 MHz, px2 2.0x, the Small buffer). hd14t (installed), st1z and se3z,
6 rounds with the order rotating, 18 runs. xruns 0, the APU at 74.9-76.5 °C, the cores 1,362-1,454 MHz.

| | hd14t | st1z | se3z |
|---|---|---|---|
| silent ms a minute, mean (SE) | 6,110 (972) | 2,761 (643) | **1,542 (562)** |
| per run, rounds 1..6 | 6,732 7,101 9,523 6,481 2,860 3,966 | 5,108 2,487 2,734 587 1,798 3,848 | 45 1,248 960 2,240 814 3,945 |
| runs >= 20 ms a run; the longest | 55.2; 53.3 ms | 33.3; 96.0 ms | 16.3; 64.0 ms |
| the writer: M cycles a Wwise frame (its clock) | 21.00 (1.30 GHz) | 18.04 (1.26) | 17.28 (1.27) |
| S3's code, ms a frame | | 3.88 | 2.77 |

- **By round.** se3z - st1z: -1,218 ms a minute (SE 915). That is inside the noise on its own. se3z is below hd14t in every
  round (by 21 ms in the last one).
- **The reverb's two load modes switch inside a run** (4 of the 18 runs switch once from light to full; one dips to light for
  ~6 s). The reverb's helper 0xB50 shows them: ~28 perf samples a second in the light mode, ~58 in the full one. So the
  split is also given by 10 s window. Mean pad ms a window, with its mode:

  | reverb mode | hd14t | st1z | se3z |
  |---|---|---|---|
  | full | 1,203 (n 21) | 584 (n 20) | 413 (n 22) |
  | light | 932 (n 15) | 315 (n 16) | 93 (n 14) |

  By run (at least 80 % of the perf window in one mode), the full-reverb runs are hd14t 7,702, st1z 3,814 and se3z 2,333
  ms a minute (n = 3 each).
- **The load.** se3z's runs drew ~5 % more voice load than st1z's (the unchanged `dec` 2.98 against 2.84 ms a frame).
  Tonight's stand-in was heavier than st1's (st1z 2,761 against 989 ms a minute).

**px2 2.0x on GPU auto** (st1z / se3z, 3 rounds with the order alternating):
- silent ms a minute 66 (64) / 0 (all three se3z runs 0);
- fps 32.2 (1.0) / 33.4 (1.3);
- the writer 18.58 / 16.80 M cycles a frame (by round -1.78, SE 0.71); S3's code 3.40 -> 2.30 ms a frame.

**The sitting found a cost, and its cause.** In the quick street (the Deck preset 800p, GPU auto, 6 rounds), se3z ran -1.68 %
fps against hd14t (SE 0.54, below in every round). The RSX thread took **+0.75 ms a frame** (SE 0.04).
- **The cause is the engine's profile.** The engine's code is the same since 714b619, and se3b's engine has the same .text as
  st1z's. A hybrid (se3b's engine on mg19r + se3z's module) was run against se3z and hd14t (4 rounds rotating):
  - the RSX thread: hd14t 13.57, se3z 14.35, the hybrid 13.76 ms;
  - fps, the hybrid against se3z: +1.03 % (SE 0.59);
  - the hybrid against hd14t: -1.35 % (SE 0.90).
- **What changed in the engine.** mg20r and mg19r agree closely on the RSX thread's functions (within a few %). The compiler
  still laid out 65 functions differently, the draw path among them: rsx_draw_engine_write_topology_indices -313 bytes,
  vk_eng_draw_ex_inner -222. Which change costs the time was not measured.
- **So the candidate is se3h** (work/port/se3h, copies): **se3z's module (mg20r) with se3b's engine (mg19r; its .text is
  st1z's)**.
  - engine `06a2aaa0d675ee53ce66490fbebfdd650218feedfae0ac4e8cc17bb39856bf43`
  - module `ac37084ba3cbdb4c05f56cd26e5ddf48608763b9ab21698885f846d77822f119`
- **se3h's sound.** At the 10 W stand-in (3 rounds, se3h against se3z), se3h's sound is the same as se3z's within the noise:
  - silent 1,457 (977) / 1,264 (505) ms a minute;
  - the engine's DMA path 1.49 / 1.49 ms a frame.
- **se3h's sitting** against st1z and hd14t (6 rounds rotating). se3h and st1z run the same engine .text, so the
  difference is the module's.

  | | hd14t | st1z | se3h |
  |---|---|---|---|
  | fps | 57.65 (SE 0.27) | 58.02 (SE 0.20) | 57.38 (SE 0.45) |
  | the RSX thread, ms a frame | 13.56 | 13.66 | 13.80 |
  | frames over 33 ms a run | 4.17 | 3.83 | 5.33 |

  - By round: se3h -1.11 % against st1z (SE 0.86) and -0.47 % against hd14t (SE 0.73).
  - se3h's first run was an outlier (55.28 fps, the RSX thread 14.62 ms, 10 frames over 33 ms; its other runs 13.58-13.70
    ms). Without that round: -0.42 % against st1z (SE 0.63), the RSX thread equal (-0.01 ms).
  - The module shows no cost this can separate from the noise.

**The start test** (se3z, GPU auto, px2). Copies of the player's settings with the Sound buffer row Off, Small or Large each
started, played and exited by themselves (xruns 0). The live menu switch Small -> Large -> Off -> Small applied each change
at once, and the run's settings copy followed.

**Not covered.** A real 10 W session (the TDP was not changed); the stand-in's load varies a lot from run to run and night to
night. se3h's own start test (its module is se3z's, tested above; its engine's .text is st1z's, tested by st1).
