/*
 * inf2_iowait.c -- (native/main) PS3_IO_WAIT: the main thread's waits for the stream queues end on the file thread's
 * progress, not on a usleep(3) + clock spin. Title knowledge for the v1.04 EBOOT (PPU-41a7d047...).
 *
 * The game's two loops over its stream queues w (the world loader object; [w+976], [w+984], [w+992] = the three
 * queues' heads, non-zero = work queued; 0xB31B0 runs one step of them: dispatch a read, or decompress / build what
 * a finished read brought):
 *   0xB0644 wait_for_pending_ops: until all three are empty, no deadline: 0xB31B0, usleep(3), again. Called from 14
 *           places (entity spawn lists 0xB0B3C, player_reset 0x37A08C, mission flushes, handle waits). The #15 log's
 *           boss-fight freeze at 24.4 s: main spent 310 ms in 46,260 of these usleeps in one frame ([slowf] us=).
 *   0xB1388 the per-frame loader slice (inf2_frame.c): until mftb passes w+8 (3.33 ms; 30 ms with NO early exit while
 *           the clock object's float [[0x9A14A4]+0x48] is 0.0), leaving early when the queues are empty.
 * On the PS3 the PPU spun because the reads came from a slow disc and nothing else wanted the core. Here the reads run
 * on the game's file thread (cellFsRead / sys_fs_read, a guest thread), and on a 4-core / 8-thread PC the spinning
 * main thread takes a core from it and from the job pool.
 *
 * PS3_IO_WAIT (bitmask, default 3; 0 = the game's loops as they were):
 *   1  the usleep(<= 20 us) of those two loops waits on an event instead of spinning, when the step before it was
 *      short (< PS3_IO_WAIT_BUSY_US, default 20: nothing for main to do but wait for a read). The event is set when a
 *      file read returns and whenever the thread that reads files enters any syscall or HLE call while main waits (it
 *      marks the request done and moves on: the moment main's next step can see it). A fallback timer
 *      (PS3_IO_WAIT_MAX_US, default 250; the Windows timer may round it up to ~0.5 ms) covers anything not seen that
 *      way. In 0xB1388 the wait never passes its deadline (w+8): under 300 us left, the loop spins as before.
 *   2  0xB1388's clock-stopped mode (30 ms, no early exit) leaves as soon as the queues are empty, like play mode:
 *      the loop's deadline w+8 is set to 0 (the loop's own exit store) at the first usleep that finds them empty.
 * Who runs a step never changes (main, in the game's order); only how main waits between steps.
 *
 * PS3_PC_LOAD_ONCE (default 1 since 2026-12-23: flying fast in real time from a cold disk +7 % fps, slowest 1 % +9 %, the same city second by second; 0: as before): in play 0xB1388 looks at the queues once a frame and does not wait for
 * them. Its steps run as before, with the same deadline for the heavy ones; only the time in which main has nothing to do
 * but wait for a read or for another thread is given back to the frame (up to 3.3 ms of every frame while anything loads).
 * Whoever needs a block at once does not come through here with the clock running, so for them nothing changes:
 *   - a loading screen or a stopped clock: [[0x9A14A4]+0x48] is 0.0 and the game itself asks for the 30 ms slice, or no
 *     world frame was drawn for 250 ms (inf2_frame_loading): waits as today;
 *   - missions, spawn lists, a reset after a death: 0xB0644, which has its own loop without a deadline: waits as today.
 * A package makes about ten round trips (open, header, its chunks in one go, fix-ups, dependencies), so it is ready some
 * frames later, not some seconds. Below 120 frames a second main still waits, a tenth of the frame's time like the PS3 did
 * (3.33 of 33 ms): a slow PC looks seldom, and the city must not come later there than it did on the PS3. With a frame cap that leaves the slice's time free anyway, main waits as today.
 * So it does while the benchmark holds the clock: there 24 s of flight pass in 3 to 7 s, so a load that is "some frames later" is
 * seconds of game time late, an empty street draws faster, and that leaves the loads still less time (2026-12-23: two of three first
 * flights went by without the busiest part of the city, at twice the fps).
 * Log: "[iowait]" every 30 s and at exit: waits, ended by a read / by the file thread / by the timer, busy steps
 * (spun as before), clock-stopped slices cut short, time waited.
 */
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../../include/ps3emu/inf2_frame.h"
#include "../../include/ps3emu/pc_bench.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void inf2_iowait_install(void);

#ifdef _WIN32
#include <windows.h>

extern uint8_t* vm_base;
extern int (*volatile g_ps3_iowait_hook)(ppu_context* ctx, uint64_t usec);   /* runtime/syscalls/sys_timer.c */
extern void (*volatile g_ps3_io_note)(int read_done);
uint64_t ppu_timebase_now(void);
void ppu_lean_st32(uint32_t ea, uint32_t v);

typedef uint32_t __attribute__((aligned(1))) iw_u32u;
static inline uint32_t R32(uint32_t ea) { return __builtin_bswap32(*(volatile const iw_u32u*)(vm_base + ea)); }
static inline uint64_t R64(uint32_t ea) { return ((uint64_t)R32(ea) << 32) | R32(ea + 4u); }
static inline int guest_ptr(uint32_t a) { return a >= 0x10000u && a < 0xC0000000u; }

#define IOW_B0644_LO 0x000B0644u
#define IOW_B0644_HI 0x000B06DCu
#define IOW_B1388_LO 0x000B1388u
#define IOW_B1388_HI 0x000B1514u
#define TB_PER_US    79.8                  /* PS3_TIMEBASE_FREQ / 1e6 */

static int s_mode;                         /* PS3_IO_WAIT bits */
static HANDLE s_ev;                        /* auto-reset: "the file thread made progress" */
static volatile long s_waiting;            /* main threads inside a wait */
static LONGLONG s_qpf, s_busy_ticks;
static int s_max_us;
static __declspec(thread) int t_io;                    /* this host thread has read a file */
static __declspec(thread) LONGLONG t_last_ret;         /* QPC when this thread's last poll wait returned */
static __declspec(thread) HANDLE t_timer;
static __declspec(thread) uint32_t t_w;                /* 0xB1388's w, while inside it */
static __declspec(thread) int t_stopped;               /* 0xB1388 in the clock-stopped (30 ms) mode */
static __declspec(thread) int t_cut;                   /* that slice already cut short */
static __declspec(thread) LONGLONG t_cut_at;           /* when the last one was */
static int s_once;                                     /* PS3_PC_LOAD_ONCE */
static LONGLONG s_once_ticks;                          /* a step shorter than this moved nothing */
static __declspec(thread) int t_once;                  /* this slice may end at the first step that moves nothing */
static __declspec(thread) LONGLONG t_budget;           /* ... after waiting this long in it (ticks; 0: at once) */
static __declspec(thread) LONGLONG t_begin;            /* when it began */
static volatile long long s_n_once, s_n_once_kept, s_once_left_us;
static ppu_hook_fn s_prev_slice;

static volatile long long s_n_wait, s_n_read, s_n_moved, s_n_timer, s_n_busy, s_n_cut, s_wait_us;
static volatile int s_why;                 /* 1 = a read, 2 = the file thread moved on (who set the event last) */
/* (native/all, first runs) A wait that ended by the timer with no file read in flight means the step main is waiting
 * for is not the file thread's (the suite's opening route: runs of several hundred short steps, each then slept
 * 250+ us on the timer -> 130-420 ms frames with ~5 ms of CPU; PS3_IO_WAIT=0 had none). From then on main spins as
 * the game did, until the file thread shows progress again (s_seq moves) or a read is in flight (s_inflight). */
static volatile long s_seq, s_inflight;
static __declspec(thread) long t_quiet_seq;
static __declspec(thread) int t_quiet;
static volatile long long s_n_quiet;
static __declspec(thread) long long t_f_us, t_f_n, t_f_timer, t_f_644, t_f_stop;   /* this frame's waits (the [iowait] frame line) */

static inline LONGLONG qpc(void) { LARGE_INTEGER c; QueryPerformanceCounter(&c); return c.QuadPart; }

static void io_note(int read_done)
{
    if (read_done == 2) { _InterlockedIncrement(&s_inflight); return; }
    if (read_done) {   /* always: a wait that starts just after sees it */
        _InterlockedDecrement(&s_inflight); _InterlockedIncrement(&s_seq);
        t_io = 1; s_why = 1; SetEvent(s_ev); return;
    }
    if (t_io && s_waiting) { _InterlockedIncrement(&s_seq); s_why = 2; SetEvent(s_ev); }
}

static inline int queues_empty(uint32_t w)
{
    return !R32(w + 976u) && !R32(w + 984u) && !R32(w + 992u);
}

static int iow_usleep(ppu_context* c, uint64_t usec)
{
    if (usec > 20) return 0;
    const uint32_t lr = (uint32_t)c->lr;
    const int in_b0644 = lr >= IOW_B0644_LO && lr < IOW_B0644_HI;
    const int in_b1388 = !in_b0644 && lr >= IOW_B1388_LO && lr < IOW_B1388_HI && t_w;
    long long once_us = 0;
    if (!in_b0644 && !in_b1388) return 0;
    const uint32_t w = in_b1388 ? t_w : 0;
    if ((s_mode & 2) && in_b1388 && t_stopped && !t_cut && queues_empty(w)) {
        /* the clock-stopped slice: nothing queued, so nothing to wait for; the loop's mftb test now ends it */
        /* The 30 ms slice was also what paced these screens. At most 250 of them a second, or the load and title screens
         * run at over 1,000 fps with the frame cap off (the cap's own wait leaves nothing to add here). */
        const LONGLONG gap = s_qpf / 250 - (qpc() - t_cut_at);
        if (t_cut_at && gap > s_qpf / 4000) {
            if (!t_timer) t_timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
            LARGE_INTEGER due; due.QuadPart = -(gap * 10000000 / s_qpf);
            if (t_timer && SetWaitableTimer(t_timer, &due, 0, NULL, NULL, FALSE)) WaitForSingleObject(t_timer, 5);
        }
        t_cut_at = qpc();
        t_cut = 1; __atomic_add_fetch(&s_n_cut, 1, __ATOMIC_RELAXED);
        ppu_lean_st32(w + 8u, 0u); ppu_lean_st32(w + 12u, 0u);
        return 1;
    }
    if (in_b1388 && t_once) {
        const LONGLONG at = qpc(), step = at - (t_last_ret ? t_last_ret : t_begin);
        const LONGLONG room = t_budget - (at - t_begin);
        if (step <= s_once_ticks && room > s_qpf / 4000) { once_us = room * 1000000 / s_qpf; goto wait; }   /* a slow frame: its share */
        if (step <= s_once_ticks) {   /* nothing for main to do but wait: the loop's mftb test ends it, the next frame looks again */
            const uint64_t dl = R64(w + 8u), tb = ppu_timebase_now();
            if (dl > tb) __atomic_add_fetch(&s_once_left_us, (long long)((double)(dl - tb) / TB_PER_US), __ATOMIC_RELAXED);
            __atomic_add_fetch(&s_n_once, 1, __ATOMIC_RELAXED);
            t_once = 0;
            ppu_lean_st32(w + 8u, 0u); ppu_lean_st32(w + 12u, 0u);
        }
        t_last_ret = at;              /* (a step that did something: look again at once, there may be more) */
        return 1;
    }
    if (!(s_mode & 1)) return 0;
wait:;
    const LONGLONG now = qpc();
    if (once_us) t_last_ret = now;
    if (!t_last_ret || now - t_last_ret > s_busy_ticks) {
        /* the step before this sleep took a while (or a new poll run): main may have work queued; spin as the game did */
        t_last_ret = now; __atomic_add_fetch(&s_n_busy, 1, __ATOMIC_RELAXED);
        return 0;
    }
    if (t_quiet) {
        if (t_quiet_seq == s_seq && s_inflight <= 0) { __atomic_add_fetch(&s_n_quiet, 1, __ATOMIC_RELAXED); return 0; }
        t_quiet = 0;
    }
    long long us = s_max_us;
    if (once_us && once_us < us) us = once_us;
    if (in_b1388) {
        const uint64_t dl = R64(w + 8u), tb = ppu_timebase_now();
        if (dl <= tb) { t_last_ret = qpc(); return once_us != 0; }
        const long long left = (long long)((double)(dl - tb) / TB_PER_US);
        if (left < 300) { t_last_ret = qpc(); return once_us != 0; }   /* the Windows timer could overshoot the deadline */
        if (left - 250 < us) us = left - 250;
    }
    if (!t_timer) t_timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    const long seq0 = s_seq;
    _InterlockedIncrement(&s_waiting);
    DWORD r;
    LARGE_INTEGER due; due.QuadPart = -(LONGLONG)us * 10;
    if (t_timer && SetWaitableTimer(t_timer, &due, 0, NULL, NULL, FALSE)) {
        HANDLE hs[2] = { s_ev, t_timer };
        r = WaitForMultipleObjects(2, hs, FALSE, INFINITE);
        if (r == WAIT_OBJECT_0) CancelWaitableTimer(t_timer);
    } else {
        r = WaitForSingleObject(s_ev, 1);
    }
    _InterlockedDecrement(&s_waiting);
    const LONGLONG end = qpc();
    t_last_ret = end;
    __atomic_add_fetch(&s_n_wait, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_wait_us, (long long)((end - now) * 1000000 / s_qpf), __ATOMIC_RELAXED);
    t_f_us += (long long)((end - now) * 1000000 / s_qpf); t_f_n++; t_f_644 += in_b0644; t_f_stop += in_b1388 && t_stopped;
    if (r != WAIT_OBJECT_0) t_f_timer++;
    if (r == WAIT_OBJECT_0) __atomic_add_fetch(s_why == 1 ? &s_n_read : &s_n_moved, 1, __ATOMIC_RELAXED);
    else {
        __atomic_add_fetch(&s_n_timer, 1, __ATOMIC_RELAXED);
        if (s_seq == seq0 && s_inflight <= 0) { t_quiet = 1; t_quiet_seq = seq0; }   /* nothing of the file thread's to wait for */
    }
    return 1;
}

/* 0xB1388 (chained over inf2_frame.c's hook_slice): w and the mode for the usleeps inside */
static void hook_slice_iow(ppu_context* c, ppu_hook_body b)
{
    const uint32_t w = (uint32_t)c->gpr[3];
    const uint32_t clk = R32(0x009A14A4u);
    t_stopped = guest_ptr(clk) && (R32(clk + 0x48u) & 0x7FFFFFFFu) == 0u;
    t_cut = 0;
    if (t_f_us > 30000) fprintf(stderr, "[iowait] a frame waited %.1f ms in %lld waits (%lld ended by the timer; %lld in 0xB0644, %lld clock-stopped)\n",
                                (double)t_f_us / 1000.0, t_f_n, t_f_timer, t_f_644, t_f_stop);
    t_f_us = t_f_n = t_f_timer = t_f_644 = t_f_stop = 0;
    t_w = guest_ptr(w) ? w : 0;
    t_last_ret = 0;
    t_once = s_once && t_w && !t_stopped && !inf2_frame_loading();
    if (t_once && (inf2_frame_slice_free() || pc_bench_clock_held())) { t_once = 0; __atomic_add_fetch(&s_n_once_kept, 1, __ATOMIC_RELAXED); }
    t_begin = t_once ? qpc() : 0;
    if (t_once) {
        /* The PS3 gave the loader 3.33 ms of its 33 ms: a tenth. The same share here, for a PC that draws few frames a second and so
         * looks seldom; above 120 a second the looks alone are four times the PS3's. */
        static LONGLONG last;      /* main only */
        const LONGLONG dt = t_begin - last;
        last = t_begin;
        t_budget = dt * 120 < s_qpf ? 0 : dt > s_qpf / 30 ? s_qpf / 300 : dt / 10;
    }
    if (s_prev_slice) s_prev_slice(c, b); else ppu_hook_call(c, b);
    t_w = 0; t_once = 0;
}

static void print_line(const char* when)
{
    fprintf(stderr, "[iowait] %s: waits %lld (ended by a read %lld, by the file thread %lld, by the timer %lld), %.0f ms waited; "
            "busy steps spun %lld, spun with the file thread quiet %lld; clock-stopped slices cut %lld\n", when, s_n_wait, s_n_read, s_n_moved, s_n_timer,
            (double)s_wait_us / 1000.0, s_n_busy, s_n_quiet, s_n_cut);
    if (s_once) fprintf(stderr, "[iowait] %s: looked once: %lld slices ended with loads still queued, %.0f ms of waiting not done; %lld slices "
            "waited in time the frame cap leaves free\n", when, s_n_once, (double)s_once_left_us / 1000.0, s_n_once_kept);
}
static DWORD WINAPI stats_main(LPVOID a) { (void)a; for (;;) { Sleep(30000); print_line("30s"); } return 0; }
static void at_exit(void) { print_line("at exit"); }

static int env_int(const char* n, int dflt)
{
    const char* e = getenv(n);
    return (e && *e) ? atoi(e) : dflt;
}

void inf2_iowait_install(void)
{
    static int done;
    if (done) return;
    done = 1;
    s_mode = env_int("PS3_IO_WAIT", 3);
    s_once = env_int("PS3_PC_LOAD_ONCE", 1) != 0;
    if (!s_mode && !s_once) { fprintf(stderr, "[iowait] PS3_IO_WAIT=0: the game's stream-queue polls spin as on the PS3\n"); return; }
    if (!(s_ev = CreateEventW(NULL, FALSE, FALSE, NULL))) { fprintf(stderr, "[iowait] no event: off\n"); return; }
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); s_qpf = f.QuadPart;
    int busy = env_int("PS3_IO_WAIT_BUSY_US", 20); if (busy < 1) busy = 1;
    s_busy_ticks = s_qpf * busy / 1000000;
    s_once_ticks = s_qpf * 50 / 1000000;
    if (s_once) fprintf(stderr, "[iowait] PS3_PC_LOAD_ONCE=1: in play the loader looks once a frame and does not wait%s\n",
                        ppu_hook_exists(0x000B1388u) ? "" : " -- NOT applied: this lift has no hook slot 0x000B1388");
    s_max_us = env_int("PS3_IO_WAIT_MAX_US", 250); if (s_max_us < 50) s_max_us = 50; if (s_max_us > 5000) s_max_us = 5000;
    s_prev_slice = ppu_hook_get(0x000B1388u);
    ppu_hook_set(0x000B1388u, hook_slice_iow);
    g_ps3_io_note = io_note;
    g_ps3_iowait_hook = iow_usleep;
    atexit(at_exit);
    CreateThread(NULL, 1u << 16, stats_main, NULL, 0, NULL);
    fprintf(stderr, "[iowait] PS3_IO_WAIT=%d: stream-queue polls (0xB0644, 0xB1388) %s%s; busy step %d us, timer %d us%s\n",
            s_mode, (s_mode & 1) ? "wait on the file thread's progress" : "spin",
            (s_mode & 2) ? ", the clock-stopped slice ends when the queues are empty" : "", busy, s_max_us,
            ppu_hook_exists(0x000B1388u) ? "" : " -- 0xB1388 NOT hooked: this lift has no slot (only 0xB0644's waits)");
}

#else   /* the Linux build: not ported (the waits stay the game's) */
void inf2_iowait_install(void) {}
#endif
