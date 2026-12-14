/*
 * ps3recomp - Timer and time syscalls (implementation)
 */

#include "sys_timer.h"
#include "../../include/ps3emu/log_first.h"   /* PS3_LOG_FIRST */
#include "sys_event.h"
#include "../memory/vm.h"
#include <stdlib.h>   /* getenv -- an implicit decl returns int, truncating the pointer */
#include <string.h>
#include <sched.h>   /* sched_yield: the PS3_USLEEP_SPIN_US spin */
#include <stdatomic.h> /* PS3_TB_SCALE: the scaled clock's lock */
#include <stdlib.h>

/* ---------------------------------------------------------------------------
 * Globals
 * -----------------------------------------------------------------------*/
sys_timer_info g_sys_timers[SYS_TIMER_MAX];
#include "../../include/ps3emu/ps3_limits.h"   /* PS3RECOMP_LIMITS: runtime gauges */
extern PPU_THREAD_LOCAL ppu_context* g_active_ctx;
static ps3_lim s_lim_timer = PS3_LIM_INIT("timer", SYS_TIMER_MAX);

#ifdef _WIN32
static LARGE_INTEGER s_qpc_freq;
static int           s_qpc_init = 0;

/* (native/main) PS3_FAST_TB=0 = the guest clock divides as before. The #15 player's freezes (i7-3770) had 16-32% of
 * the main thread's samples in ntdll!RtlQueryPerformanceCounter: main was polling (0xB1388's usleep(3) + mftb loop and
 * the like), and every mftb read paid QPC plus two 64-bit divisions (DIV r64: ~40-90 cycles each on Ivy Bridge).
 * Default: one 64x64->128 multiply by PS3_TIMEBASE_FREQ / QPC frequency in 32.32 fixed point (the error is under
 * 1 tick per 2^32 QPC ticks: ~0.1 us after an hour; monotonic as before). */
static uint64_t s_tb_mul;            /* 0 = the old divisions */
static void ensure_qpc_init(void)
{
    if (!s_qpc_init) {
        QueryPerformanceFrequency(&s_qpc_freq);
        const char* e = getenv("PS3_FAST_TB");
        if (!(e && e[0] == '0') && s_qpc_freq.QuadPart > 0)
            s_tb_mul = (PS3_TIMEBASE_FREQ << 32) / (uint64_t)s_qpc_freq.QuadPart;   /* 79.8e6 << 32 < 2^64: no 128-bit divide */
        s_qpc_init = 1;
    }
}

int64_t lv2_usec_deadline(uint64_t usec)
{
    LARGE_INTEGER now;
    ensure_qpc_init();
    QueryPerformanceCounter(&now);
    return now.QuadPart +
        (int64_t)((usec * (uint64_t)s_qpc_freq.QuadPart) / 1000000ULL);
}

int lv2_deadline_passed(int64_t deadline)
{
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return now.QuadPart >= deadline;
}
#endif

/* ---------------------------------------------------------------------------
 * PPU timebase (mftb/mftbu) -- THE guest clock.
 *
 * One global monotonic counter scaled to the PS3 timebase (79.8 MHz),
 * anchored at first use. The old lifter emission was a per-call-site
 * static that advanced 16667 ticks PER READ -- not a clock at all: every
 * guest timing loop (media pacers, throttles, profilers) computed garbage
 * from it, and each call site had a PRIVATE counter that only moved when
 * polled. Overflow-safe split multiply (rem < qpf, so
 * rem * 79.8e6 < ~8e14 << 2^63).
 * -----------------------------------------------------------------------*/
static uint64_t ppu_timebase_raw(void);

/* PS3_TB_SCALE=<percent> (default 100): the guest timebase runs at that
 * percentage of real time. A diagnostic for frame-rate dependence: a title
 * that derives its frame delta from mftb (inFAMOUS 2 does) then steps its
 * simulation with deltas as small as at percent/100 x the real frame rate,
 * whatever the host manages, so 25 shows what 4x the fps would compute --
 * slowed down in wall time. ps3_tb_scale_pct may also be changed while the
 * game runs (a port's live toggle); the clock stays continuous and monotonic.
 * At 100 the cost is one load and a compare. */
volatile int ps3_tb_scale_pct = 100;

/* (deck) PS3_TB_FRAMESTEP_US=<us>: a benchmark clock. Once armed (ppu_timebase_framestep_arm,
 * from the pad route's anchor), the guest timebase stops following real time: every flip request
 * (ppu_timebase_frame_tick, cellGcmSys.c) moves it on by exactly <us>, and each read in between
 * by one tick (so it stays strictly increasing and a loop polling it still sees time pass). A
 * title that steps its simulation by the mftb delta of its main loop (inFAMOUS 2) then steps by
 * <us> per frame whatever the host's frame rate, and a recorded route replayed on the same clock
 * (cellPad.c) takes the same path in every run. Off (unset) = nothing changes. */
static uint64_t s_fs_ticks;                /* the step in timebase ticks; 0 = off */
static _Atomic int s_fs_armed;
static _Atomic uint64_t s_fs_now;          /* the virtual timebase, once armed */
static _Atomic uint64_t s_fs_base;         /* the current frame's start (written by the flip thread) */
static _Atomic uint64_t s_fs_flip_real;    /* the real timebase at the last flip (or the arming) */
/* No flip for this long (real time): the virtual clock flows with real time from the frame's start on,
 * until the next flip. A guest thread that waits for a deadline on mftb while the frame it waits on never
 * comes (no flip, so no time) would otherwise wait forever. Frames this slow are hitches, not the
 * benchmark's frames, so the stepped frames stay exact. */
#define FS_STALL_TICKS (PS3_TIMEBASE_FREQ / 10)    /* 100 ms */
static uint64_t ppu_timebase_now_real(void);

/* (main1) PS3_TB_FRAMESTEP_IDLE_US=<us> (default 0 = off): a timed wait of the frame's own thread. The
 * frame-stepped clock stands still inside a frame, so a guest wait for an mftb deadline inside a frame (inFAMOUS 2's
 * 0xB1388: deadline = mftb + f x 1/30 s, usleep(3) polls until then unless three flags of its object allow an early
 * exit) could only end by the 100 ms stall rule above: the street bench's fixed ~120 ms frames at guest 8 / 10 /
 * 16-17 s. With this set, the thread that flips (the frame's producer), once it has polled with sleeps and mftb reads
 * for longer than <us> real time in one frame, sees the clock flow with real time from the start of those polls, so
 * the wait ends after its own length, as on the real clock. Shorter waits (and every other thread) see the stepped
 * clock as before. Real clock (no PS3_TB_FRAMESTEP_US): nothing changes. */
static uint64_t s_fs_idle_ticks;               /* 0 = off */
static _Atomic uint64_t s_fs_flip_thr;         /* the flipping PPU thread's id + 1 */
static PPU_THREAD_LOCAL uint64_t t_run_r0, t_run_v0, t_run_last, t_run_base;   /* this thread's sleep-poll run */
static PPU_THREAD_LOCAL uint32_t t_run_reads;  /* mftb reads right after its sleeps */
#define FS_RUN_GAP_TICKS (PS3_TIMEBASE_FREQ / 1000)   /* a run ends after 1 ms without a sleep */
#define FS_POLL_TICKS (PS3_TIMEBASE_FREQ / 3333)      /* a read within 300 us of a sleep's end polls the clock */
#define FS_POLL_MIN 8                                 /* clock polls before a run counts as a wait on time */

static void ppu_fs_env(void)
{
    static _Atomic int done;
    if (atomic_load_explicit(&done, memory_order_acquire)) return;
    const char* e = getenv("PS3_TB_FRAMESTEP_US");
    if (e && atoll(e) > 0) s_fs_ticks = (uint64_t)atoll(e) * PS3_TIMEBASE_FREQ / 1000000ull;
    const char* ie = getenv("PS3_TB_FRAMESTEP_IDLE_US");
    if (s_fs_ticks && ie && atoll(ie) > 0) {
        s_fs_idle_ticks = (uint64_t)atoll(ie) * PS3_TIMEBASE_FREQ / 1000000ull;
        fprintf(stderr, "[timer] PS3_TB_FRAMESTEP_IDLE_US=%lld: the flipping thread's timed waits over that long see real time\n",
                atoll(ie));
    }
    atomic_store_explicit(&done, 1, memory_order_release);
}
int ppu_timebase_framestep_arm(void)
{
    ppu_fs_env();
    if (!s_fs_ticks) return 0;
    if (!atomic_load(&s_fs_armed)) {
        const uint64_t r = ppu_timebase_now_real();
        atomic_store(&s_fs_base, r);
        atomic_store(&s_fs_flip_real, r);
        atomic_store(&s_fs_now, r);
        atomic_store(&s_fs_armed, 1);
        fprintf(stderr, "[timer] PS3_TB_FRAMESTEP_US: the guest clock moves %llu ticks per flip from now\n",
                (unsigned long long)s_fs_ticks);
    }
    return 1;
}
void ppu_timebase_frame_tick(void)
{
    if (!atomic_load_explicit(&s_fs_armed, memory_order_relaxed)) return;
    if (s_fs_idle_ticks && g_active_ctx) atomic_store_explicit(&s_fs_flip_thr, g_active_ctx->thread_id + 1, memory_order_relaxed);
    /* the next frame starts a step after this one, or where a stalled clock already got to */
    uint64_t cur = atomic_load(&s_fs_now);
    uint64_t base = atomic_load(&s_fs_base) + s_fs_ticks;
    if (base < cur) base = cur;
    atomic_store(&s_fs_base, base);
    atomic_store(&s_fs_flip_real, ppu_timebase_now_real());
    while (cur < base && !atomic_compare_exchange_weak(&s_fs_now, &cur, base)) { }
}
/* the clock the pad route uses: the virtual one once armed, in microseconds (0 = not armed) */
uint64_t ppu_timebase_framestep_us(void)
{
    if (!atomic_load_explicit(&s_fs_armed, memory_order_acquire)) return 0;
    return atomic_load(&s_fs_now) * 1000000ull / PS3_TIMEBASE_FREQ;
}

uint64_t ppu_timebase_now(void)
{
    if (__builtin_expect(atomic_load_explicit(&s_fs_armed, memory_order_relaxed), 0)) {
        uint64_t v = atomic_fetch_add(&s_fs_now, 1) + 1;
        const uint64_t r = ppu_timebase_now_real(), lf = atomic_load(&s_fs_flip_real);
        if (__builtin_expect(s_fs_idle_ticks != 0, 0) && t_run_r0 && t_run_base == atomic_load(&s_fs_base) &&
            (int64_t)(r - t_run_last) < (int64_t)FS_POLL_TICKS && ++t_run_reads >= FS_POLL_MIN &&
            r - t_run_r0 > s_fs_idle_ticks) {
            /* (main1) the frame's thread has polled the clock between sleeps for longer than IDLE (a wait on time,
             * not on another thread: 0x13ACE8's wait for the RSX sleeps without reading the clock): real time flows */
            const uint64_t floor = t_run_v0 + (r - t_run_r0);
            uint64_t cur = v;
            while (cur < floor && !atomic_compare_exchange_weak(&s_fs_now, &cur, floor)) { }
            if (v < floor) v = floor;
        }
        if (r > lf + FS_STALL_TICKS) {                     /* a stall: real time from the frame's start */
            const uint64_t floor = atomic_load(&s_fs_base) + (r - lf - FS_STALL_TICKS);
            uint64_t cur = v;
            while (cur < floor && !atomic_compare_exchange_weak(&s_fs_now, &cur, floor)) { }
            if (v < floor) v = floor;
        }
        return v;
    }
    return ppu_timebase_now_real();
}

static uint64_t ppu_timebase_now_real(void)
{
    static int env_done;
    if (!env_done) {
        const char* e = getenv("PS3_TB_SCALE");
        if (e && atoi(e) > 0) ps3_tb_scale_pct = atoi(e);
        env_done = 1;
    }
    static int s_scaled;                 /* ever left real time: offsets in use */
    const int pct = ps3_tb_scale_pct;
    if (pct == 100 && !s_scaled) return ppu_timebase_raw();
    static atomic_flag lk = ATOMIC_FLAG_INIT;
    static uint64_t base_raw, base_out, last_out; static int cur_pct = 100;
    while (atomic_flag_test_and_set_explicit(&lk, memory_order_acquire)) { }
    const uint64_t raw = ppu_timebase_raw();
    if (!s_scaled) { base_raw = raw; base_out = raw; s_scaled = 1; }
    if (pct != cur_pct && pct > 0) {
        base_out = base_out + (raw - base_raw) * (uint64_t)cur_pct / 100u;
        base_raw = raw; cur_pct = pct;
    }
    uint64_t out = base_out + (raw - base_raw) * (uint64_t)cur_pct / 100u;
    if (out < last_out) out = last_out;
    last_out = out;
    atomic_flag_clear_explicit(&lk, memory_order_release);
    return out;
}

static uint64_t ppu_timebase_raw(void)
{
#ifdef _WIN32
    static LONGLONG t0 = 0;
    ensure_qpc_init();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!t0) t0 = now.QuadPart;   /* benign race: same anchor either way */
    uint64_t d = (uint64_t)(now.QuadPart - t0);
    if (__builtin_expect(s_tb_mul != 0, 1)) return (uint64_t)(((unsigned __int128)d * s_tb_mul) >> 32);
    uint64_t q = (uint64_t)s_qpc_freq.QuadPart;
    return (d / q) * PS3_TIMEBASE_FREQ + (d % q) * PS3_TIMEBASE_FREQ / q;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * PS3_TIMEBASE_FREQ +
           (uint64_t)ts.tv_nsec * PS3_TIMEBASE_FREQ / 1000000000ull;
#endif
}

static void write_be32(uint32_t addr, uint32_t val)
{
    uint32_t* p = (uint32_t*)vm_to_host(addr);
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ || defined(_WIN32)
    val = ((val >> 24) & 0xFF) | ((val >> 8) & 0xFF00) |
          ((val <<  8) & 0xFF0000) | ((val << 24) & 0xFF000000u);
#endif
    *p = val;
}

static void write_be64(uint32_t addr, uint64_t val)
{
    uint64_t* p = (uint64_t*)vm_to_host(addr);
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__ || defined(_WIN32)
    val = ((val >> 56) & 0xFFULL) |
          ((val >> 40) & 0xFF00ULL) |
          ((val >> 24) & 0xFF0000ULL) |
          ((val >>  8) & 0xFF000000ULL) |
          ((val <<  8) & 0xFF00000000ULL) |
          ((val << 24) & 0xFF0000000000ULL) |
          ((val << 40) & 0xFF000000000000ULL) |
          ((val << 56) & 0xFF00000000000000ULL);
#endif
    *p = val;
}

/* ---------------------------------------------------------------------------
 * sys_timer_usleep
 *
 * r3 = microseconds
 * -----------------------------------------------------------------------*/
/* (main1) PS3_TB_FRAMESTEP_IDLE_US: the flipping thread's sleep-poll run (see above) */
static void fs_note_sleep(const ppu_context* ctx, uint64_t usec)
{
    if (!atomic_load_explicit(&s_fs_armed, memory_order_relaxed) ||
        ctx->thread_id + 1 != atomic_load_explicit(&s_fs_flip_thr, memory_order_relaxed)) return;
    const uint64_t r = ppu_timebase_now_real(), base = atomic_load(&s_fs_base);
    if (!t_run_r0 || t_run_base != base || (int64_t)(r - t_run_last) >= (int64_t)FS_RUN_GAP_TICKS) {
        t_run_r0 = r; t_run_v0 = atomic_load(&s_fs_now); t_run_base = base; t_run_reads = 0;
    }
    t_run_last = r + usec * PS3_TIMEBASE_FREQ / 1000000ull;   /* the sleep's expected end */
}

int (*volatile g_ps3_usleep_hook)(ppu_context* ctx, uint64_t usec);
/* (native/main) PS3_IO_WAIT (libs/game/inf2_iowait.c): the game's stream-queue polls wait on the file thread's progress
 * instead of spinning usleep(3); called before g_ps3_usleep_hook, 1 = it waited for the guest. g_ps3_io_note(1) after a
 * file read, (0) at every syscall / HLE entry: the title code wakes the waiting main thread from the file thread. */
int (*volatile g_ps3_iowait_hook)(ppu_context* ctx, uint64_t usec);
void (*volatile g_ps3_io_note)(int read_done);
/* With PS3_LABEL_WAKE on: called when the RSX writes one of its labels (libs/spurs/wws_runner.c sets it while
 * perf064's kick-wake owns the light kicker's sleeps, so the kicker re-polls on the label write as well as on
 * the main thread's wait). NULL otherwise. */
void (*volatile g_ps3_label_wake_hook)(void);

/* (input-c4) PS3_INPUT_PACE=2 (libs/input/cellPad.c): sees every guest usleep's return address, to
 * time the game's waits for the draw engine (0x13ACE8, 0x350CE0). NULL unless that mode is on. */
typedef void (*ps3_usleep_note_fn)(unsigned lr, unsigned long long usec);
ps3_usleep_note_fn g_ps3_usleep_note;

/* (input-c4, C6 in work/maps/input-latency.md) PS3_LABEL_WAKE (on; =0 off): a guest thread that polls for
 * an RSX label with blind sleeps re-polls as soon as the RSX writes that label.
 * inFAMOUS 2's SPU Light Task Kicker (0x350C2C) waits for labels 0x850/0x860 (the RSX's "copies
 * done") with usleep(900) polls before it kicks the light job, and the draw engine then blocks on
 * the job's labels 0x870/0x890 (~0.9 ms a frame, PS3_FTRACE SEMA spans): the poll slop is draw-
 * engine time. Sleeps of >= 500 us whose lr is in PS3_LABEL_WAKE_LR (hex, default 350C54,350C88:
 * the kicker's two sleep sites) end at their deadline as before (high-resolution timer, then a
 * spin to the exact time) or as soon as the RSX writes one of PS3_LABEL_WAKE_OFF (hex label
 * offsets, default 850,860) -- ps3_label_written, called from rsx_commands.c. The guest sees a
 * sleep that ended early: the same poll it would make later, made when its condition came true.
 * On by default (=0 off) since the map's C6 A/B: GPU-bound city (PS3RECOMP_RENDER_SCALE=4) fps
 * +4.5%, 1% low +9%, the 0x890 wait 0.73 -> 0.29 ms a frame; gameplay and 4c/8t not worse. The
 * default sites are inFAMOUS 2's (EBOOT v1.04) -- another title sets PS3_LABEL_WAKE=0 or its own. */
enum { LW_MAX = 4 };
static int s_lw_on = -1;
static uint32_t s_lw_lr[LW_MAX], s_lw_off[LW_MAX];
static unsigned s_lw_nlr, s_lw_noff;
static volatile long long s_lw_wakes, s_lw_sleeps;
#ifdef _WIN32
static HANDLE s_lw_ev;
#endif
static unsigned lw_parse(const char* e, const char* def, uint32_t* out)
{
    unsigned n = 0;
    const char* q = (e && *e) ? e : def;
    while (*q && n < LW_MAX) {
        char* end; const unsigned long v = strtoul(q, &end, 16);
        if (end == q) break;
        if (v) out[n++] = (uint32_t)v;
        q = end; while (*q == ',' || *q == ' ') q++;
    }
    return n;
}
static void lw_init(void)
{
    const char* e = getenv("PS3_LABEL_WAKE");
    int on = !(e && e[0] == '0');
#ifdef _WIN32
    if (on) s_lw_ev = CreateEventW(NULL, FALSE, FALSE, NULL);   /* auto-reset: one re-poll per write */
    if (!s_lw_ev) on = 0;
#else
    on = 0;   /* not on Linux yet: the sleep below is the Windows timer path */
#endif
    s_lw_nlr = lw_parse(getenv("PS3_LABEL_WAKE_LR"), "350C54,350C88", s_lw_lr);
    s_lw_noff = lw_parse(getenv("PS3_LABEL_WAKE_OFF"), "850,860", s_lw_off);
    if (!s_lw_nlr || !s_lw_noff) on = 0;
    fprintf(stderr, "[sys_timer] PS3_LABEL_WAKE: %s\n", on ? "on: the light kicker's polls wake on the RSX's labels 0x850/0x860"
                                                          : "off (=0, or not Windows): the light kicker's polls sleep their full time");
    s_lw_on = on;
}
void ps3_label_written(uint32_t off)
{
    if (s_lw_on <= 0) return;
    for (unsigned i = 0; i < s_lw_noff; i++)
        if (s_lw_off[i] == off) {
#ifdef _WIN32
            SetEvent(s_lw_ev);
#endif
            { void (*const h)(void) = g_ps3_label_wake_hook; if (h) h(); }   /* kick-wake's event too */
            return;
        }
}
long long ps3_label_wake_stats(long long* sleeps) { if (sleeps) *sleeps = s_lw_sleeps; return s_lw_wakes; }
static int lw_sleep(const ppu_context* ctx, uint64_t usec)
{
    if (usec < 500) return 0;
    const uint32_t lr = (uint32_t)ctx->lr;
    unsigned i = 0;
    while (i < s_lw_nlr && s_lw_lr[i] != lr) i++;
    if (i == s_lw_nlr) return 0;
#ifdef _WIN32
    ensure_qpc_init();
    static __declspec(thread) HANDLE t_tm;
    if (!t_tm) t_tm = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!t_tm) return 0;
    LARGE_INTEGER t0, now; QueryPerformanceCounter(&t0);
    const int64_t deadline = t0.QuadPart + (int64_t)((usec * (uint64_t)s_qpc_freq.QuadPart) / 1000000ULL);
    s_lw_sleeps++;
    { static int64_t t_log; static long long l_s, l_w;
      if (!t_log) t_log = t0.QuadPart;
      else if (t0.QuadPart - t_log >= 10 * s_qpc_freq.QuadPart) {
          fprintf(stderr, "[sys_timer] C6 10 s: light kicker sleeps %lld, ended by an RSX label %lld\n",
                  s_lw_sleeps - l_s, s_lw_wakes - l_w);
          l_s = s_lw_sleeps; l_w = s_lw_wakes; t_log = t0.QuadPart; } }
    LARGE_INTEGER due; due.QuadPart = -((LONGLONG)(usec - 250) * 10);   /* the timer wakes ~250 us early, */
    if (!SetWaitableTimer(t_tm, &due, 0, NULL, NULL, FALSE)) return 0;
    HANDLE hs[2] = { s_lw_ev, t_tm };
    if (WaitForMultipleObjects(2, hs, FALSE, INFINITE) == WAIT_OBJECT_0) { s_lw_wakes++; CancelWaitableTimer(t_tm); return 1; }
    for (;;) {                                                           /* then a spin to the exact time */
        QueryPerformanceCounter(&now);
        if (now.QuadPart >= deadline) break;
        if (WaitForSingleObject(s_lw_ev, 0) == WAIT_OBJECT_0) { s_lw_wakes++; break; }
        for (int k = 0; k < 16; k++) YieldProcessor();
    }
    return 1;
#else
    (void)usec; return 0;
#endif
}

int64_t sys_timer_usleep(ppu_context* ctx)
{
    uint64_t usec = LV2_ARG_U64(ctx, 0);
    if (__builtin_expect(g_ps3_usleep_note != 0, 0)) g_ps3_usleep_note((unsigned)ctx->lr, (unsigned long long)usec);
    if (__builtin_expect(s_fs_idle_ticks != 0, 0)) fs_note_sleep(ctx, usec);
    { extern unsigned long long ps3_qpc_us(void);
      static int n=0; if (PS3_LOG_FIRST(n, 60))
        fprintf(stderr, "[WAIT] t=%lluus timer_usleep(%llu us) lr=0x%08llX cia=0x%08llX\n", ps3_qpc_us(),
        (unsigned long long)usec, (unsigned long long)ctx->lr, (unsigned long long)ctx->cia); }
    /* PS3_POLLTOP=<seconds>: name the usleep poll sites.
     *
     * A title that is "hung" is usually not blocked on anything -- every thread
     * is spinning on sys_timer_usleep waiting for a flag, and [BLOCKSUM] only
     * says "syscall 141, 12s". This histograms the callers over a window and
     * prints the top ones, so the answer is a guest address rather than a
     * count. Keyed on ctx->lr: a host-stack backtrace through lifted code has
     * no unwind tables and invents chains (see the Guitar Hero III writeup),
     * and lr is the only guest chain that survives.
     *
     * Deliberately unlocked: the counts are a diagnostic, and a lost increment
     * under a race cannot change which site is at the top of a 30k-per-second
     * poll. */
    { static _Atomic long s_pt = -1;
      if (s_pt < 0) { const char* e = getenv("PS3_POLLTOP");
                      s_pt = e ? (long)strtoul(e, 0, 10) : 0;
                      if (s_pt < 0) s_pt = 0; }
      if (s_pt > 0) {
        enum { PT_MAX = 128 };
        static uint32_t pt_lr[PT_MAX]; static uint32_t pt_n[PT_MAX];
        static uint64_t pt_us[PT_MAX]; static int pt_used = 0;
        static uint32_t pt_tid[PT_MAX];
        static unsigned long long pt_win = 0;
        uint32_t lr = (uint32_t)ctx->lr;
        int i = 0;
        for (; i < pt_used; i++) if (pt_lr[i] == lr) break;
        if (i == pt_used && pt_used < PT_MAX) {
            pt_lr[pt_used] = lr;
            /* The thread matters as much as the site: "who is waiting" is the
             * half that says whether a poll is the engine idling or the main
             * thread stuck. */
            pt_tid[pt_used] = (uint32_t)ctx->thread_id;
            pt_used++;
        }
        if (i < PT_MAX) { pt_n[i]++; pt_us[i] += usec; }
        { extern unsigned long long ps3_qpc_us(void);
          unsigned long long now = ps3_qpc_us();
          if (!pt_win) pt_win = now;
          else if (now - pt_win >= (unsigned long long)s_pt * 1000000ull) {
            fprintf(stderr, "--- usleep poll sites (last %lds) ---\n", s_pt);
            for (int k = 0; k < 8; k++) {
              int best = -1;
              for (int j = 0; j < pt_used; j++)
                if (pt_n[j] && (best < 0 || pt_n[j] > pt_n[best])) best = j;
              if (best < 0) break;
              fprintf(stderr, "  %8u calls  %6llums slept  tid=%-3u lr=0x%08X\n",
                      pt_n[best], (unsigned long long)(pt_us[best] / 1000),
                      pt_tid[best], pt_lr[best]);
              pt_n[best] = 0;
            }
            fflush(stderr);
            for (int j = 0; j < pt_used; j++) { pt_n[j] = 0; pt_us[j] = 0; }
            pt_win = now;
          } } } }

    /* PS3_STALL_DUMP=<lr hex>:<seconds>:<dir>:<ea>:<len>[,<ea>:<len>...]: when a
     * thread has been polling with usleep from that return address for that
     * long without leaving it, write the guest ranges to <dir>/stall_<ea>.bin
     * once -- the state a hang is waiting on, taken while it waits. */
    { static int on = -1; static uint32_t want_lr; static double secs; static char dir[512], ranges[1024];
      static int done; static __thread uint32_t t_lr; static __thread unsigned long long t_since;
      if (on < 0) {
          const char* e = getenv("PS3_STALL_DUMP"); on = 0;
          if (e) { char* q; want_lr = (uint32_t)strtoul(e, &q, 16);
                   if (*q == ':') { secs = strtod(q + 1, &q);
                       if (*q == ':') { const char* d = q + 1; const char* c = strchr(d, ':');
                           if (c) { snprintf(dir, sizeof dir, "%.*s", (int)(c - d), d);
                                    snprintf(ranges, sizeof ranges, "%s", c + 1); on = 1; } } } }
      }
      if (on && !done && (uint32_t)ctx->lr == want_lr) {
          extern unsigned long long ps3_qpc_us(void);
          const unsigned long long now = ps3_qpc_us();
          if (t_lr != want_lr) { t_lr = want_lr; t_since = now; }
          else if ((double)(now - t_since) > secs * 1e6) {
              done = 1;
              char buf[1024]; snprintf(buf, sizeof buf, "%s", ranges);
              for (char* tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
                  char* c = strchr(tok, ':'); if (!c) continue;
                  const uint32_t ea = (uint32_t)strtoul(tok, 0, 16), len = (uint32_t)strtoul(c + 1, 0, 16);
                  char path[1200]; snprintf(path, sizeof path, "%s/stall_%08x.bin", dir, ea);
                  FILE* f = fopen(path, "wb");
                  if (f) { fwrite(vm_base + ea, 1, len, f); fclose(f); }
              }
              fprintf(stderr, "[stall-dump] tid %u polled at lr 0x%08X for %.0f s -> %s\n",
                      (unsigned)ctx->thread_id, want_lr, secs, dir);
          }
      } else if ((uint32_t)ctx->lr != want_lr) t_lr = 0; }

    /* PS3_WAIT_OBJ=<lr-hex>: when a usleep spin is reached from this return
     * address, dump the registers and the object they point at. A poll loop
     * tells you WHERE it is spinning; this tells you WHAT it is spinning on,
     * which is the part you actually need to find who never releases it. */
    { static _Atomic long s_wo = -1;
      if (s_wo < 0) { const char* e = getenv("PS3_WAIT_OBJ");
                      s_wo = e ? (long)strtoul(e, 0, 16) : 0; }
      if (s_wo && (uint32_t)ctx->lr == (uint32_t)s_wo) {
        static int _n = 0;
        if (PS3_LOG_FIRST(_n, 8)) {
          /* Dump the words at EVERY plausible object register, not just r29.
           * Which register holds the object is per-title -- r29 was right for
           * the title this was written for and is a spin COUNTER in Guitar
           * Hero III, where the object is in r30/r31. Printing one guess makes
           * the tool silently report the wrong memory as "the thing it waits
           * on", which is worse than printing nothing. */
          fprintf(stderr, "[wait-obj] lr=0x%08X sleep=%lluus", (uint32_t)ctx->lr,
                  (unsigned long long)usec);
          static const int regs[] = { 28, 29, 30, 31, 3 };
          for (unsigned ri = 0; ri < sizeof regs / sizeof regs[0]; ri++) {
            const int r = regs[ri];
            const uint32_t o = (uint32_t)ctx->gpr[r];
            fprintf(stderr, "  r%d=0x%08X", r, o);
            /* Only deref something that looks like a guest pointer: a small
             * integer is a count, and dumping "memory at 4" is noise. */
            if (vm_base && o >= 0x10000u) {
              fprintf(stderr, "[");
              for (int w = 0; w < 4; w++) {
                const uint8_t* q = vm_base + o + (unsigned)w * 4u;
                uint32_t v = ((uint32_t)q[0] << 24) | ((uint32_t)q[1] << 16) |
                             ((uint32_t)q[2] << 8)  | (uint32_t)q[3];
                fprintf(stderr, "%s%08X", w ? " " : "", v);
              }
              fprintf(stderr, "]");
            }
          }
          fprintf(stderr, "\n"); fflush(stderr);
        } } }

    /* POLLSITE: resolve the host chain of the 1ms poller (LBP bringup) to
     * guest functions -- names the stage that is starving. */
    { static _Atomic int _ps = -1; if (_ps < 0) _ps = getenv("POLLSITE") ? 12 : 0;
      if (_ps > 0 && usec == 1000) { _ps--;
        extern void ppu_log_host_chain(const char*);
        ppu_log_host_chain("usleep1ms"); } }

    /* (C6) PS3_LABEL_WAKE: read once (ps3_label_written does nothing before this) */
    if (__builtin_expect(s_lw_on < 0, 0)) lw_init();
    /* A title's own pacing of a guest thread's sleeps (perf064: inFAMOUS 2's light-task kicker,
     * libs/spurs/wws_runner.c "kick-wake", which also wakes on C6's labels): 1 = it slept for the guest. */
    { int (*const h)(ppu_context*, uint64_t) = g_ps3_iowait_hook;   /* (native/main) PS3_IO_WAIT */
      if (h && h(ctx, usec)) return CELL_OK; }
    { int (*const h)(ppu_context*, uint64_t) = g_ps3_usleep_hook;
      if (h && h(ctx, usec)) return CELL_OK; }
    /* (C6) without kick-wake (PS3_KICK_WAKE=0): the light kicker's polls end when the RSX writes their label */
    if (s_lw_on > 0 && lw_sleep(ctx, usec)) return CELL_OK;

#ifdef _WIN32
    /* PS3_USLEEP_EARLY_US=<m> (default 250; 0 = the two timer paths below as they
     * were): a sleep of PS3_USLEEP_TIMER_US (500) us or more waits on the thread's
     * high-resolution timer for all but the last m us and spins (PAUSE, no yield)
     * to the exact deadline. Both old timer paths fire on the host's timer ticks
     * (~0.5 ms for the high-resolution timer, the 1 ms timeBeginPeriod tick for
     * the plain one) at or AFTER the due time, so a guest usleep(500) took
     * 500-1000 us and usleep(900) 1000-1500 (fight trace spu3-p4: 900 -> p50
     * 1034, p90 1340 us). The SPU task kickers pace their stages with exactly
     * those sleeps -- the light-task kicker sleeps 900+100+100+500 us per frame,
     * the Edge geometry kicker 500 us per stage -- and the main thread waits
     * for the light kicker's last stage (func_00350CE0: 6.8% of the main
     * thread in the m1 fight profile, with the SPUs 44% idle meanwhile), so
     * every late tick there was main-thread wait the console does not have.
     * Waking m us early and spinning the rest makes the sleep end on time
     * whenever the tick lands within m us; the cost is up to m us of spin per
     * sleep (the kickers make a few hundred such sleeps a second). */
    { static int s_early = -1;
      if (s_early < 0) { const char* e = getenv("PS3_USLEEP_EARLY_US"); int v = e ? atoi(e) : 250;
                         s_early = v < 0 ? 0 : (v > 100000 ? 100000 : v); }
      static int s_tus2 = -1;
      if (s_tus2 < 0) { const char* e = getenv("PS3_USLEEP_TIMER_US"); s_tus2 = e ? atoi(e) : 500; if (s_tus2 < 0) s_tus2 = 0; }
      if (s_early > 0 && s_tus2 > 0 && usec >= (uint64_t)s_tus2) {
          ensure_qpc_init();
          LARGE_INTEGER t0, now;
          QueryPerformanceCounter(&t0);
          const int64_t deadline = t0.QuadPart + (int64_t)((usec * (uint64_t)s_qpc_freq.QuadPart) / 1000000ULL);
          static __declspec(thread) HANDLE t_et;
          if (!t_et) t_et = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
          if (usec > (uint64_t)s_early) {
              LARGE_INTEGER due; due.QuadPart = -((LONGLONG)(usec - (uint64_t)s_early) * 10);
              if (t_et && SetWaitableTimer(t_et, &due, 0, NULL, NULL, FALSE)) WaitForSingleObject(t_et, INFINITE);
              else Sleep((DWORD)((usec - (uint64_t)s_early) / 1000));
          }
          for (;;) {
              QueryPerformanceCounter(&now);
              if (now.QuadPart >= deadline) break;
              for (int k = 0; k < 16; k++) YieldProcessor();
          }
          return CELL_OK;
      } }
    /* Use high-resolution sleep via waitable timer for better precision */
    if (usec >= 1000) {
        HANDLE timer = CreateWaitableTimerW(NULL, TRUE, NULL);
        if (timer) {
            LARGE_INTEGER due;
            due.QuadPart = -((LONGLONG)usec * 10); /* 100ns units, negative = relative */
            SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE);
            WaitForSingleObject(timer, INFINITE);
            CloseHandle(timer);
        } else {
            Sleep((DWORD)(usec / 1000));
        }
    } else if (usec > 0) {
        /* Sub-millisecond sleep. Sleep()/waitable timers round up to the
         * ~0.5-1 ms scheduler quantum, far too coarse for a guest that relies
         * on accurate microsecond pacing -- a short usleep() spin waiting on
         * another thread to make progress otherwise collapses to a single yield
         * and busy-spins at full speed (so the wait is effectively a no-op).
         * Busy-wait to a precise QPC deadline, yielding inside the spin
         * (SwitchToThread) so a sibling host thread the guest may be waiting on
         * still gets the core. Mirrors RPCS3's "Usleep Only" TSC busy-tail.
         *
         * PS3_USLEEP_WAIT (timing only, A/B) picks how the wait is spent:
         *   spin          the yield-spin above (default)
         *   pause         spin on the deadline with PAUSE, a SwitchToThread only
         *                 every ~64 us: no syscall per turn (in a profile of the
         *                 docks walk the main thread's job waits were ~13% kernel
         *                 entry/exit for the yields)
         *   sleep[:<us>]  a thread that has polled from one guest call site
         *                 (same lr, calls < 30 us apart) for <us> (default 200)
         *                 sleeps each further usleep on a high-resolution
         *                 waitable timer (~0.5 ms granularity here) instead:
         *                 a real wait, at the cost of seeing the condition up
         *                 to ~0.5 ms late. */
        ensure_qpc_init();
        /* (perf60) PS3_USLEEP_WAIT unset or "auto": pause where the CPU has two
         * hardware threads a core (a thread that spins through the kernel takes
         * most of its core from the sibling -- an SPU worker, when cores are few;
         * PAUSE leaves it to the sibling), the yield-spin where it has one (there
         * the yield is what hands the core to a waiting SPU thread). Measured
         * 2026-11-13 at inFAMOUS 2's cathedral spire on 4 cores / 8 threads:
         * 54.4 -> 57.1 fps, 1% low 23.6 -> 21.2 ms (work\brain\perf60\LOG.md).
         * "spin" = the yield-spin everywhere, as before. */
        static int s_wmode = -1; static int64_t s_sleep_after;
        if (s_wmode < 0) {
            extern int ps3_host_cpus(void), ps3_host_cores(void);   /* platform/host_place.c */
            const char* e = getenv("PS3_USLEEP_WAIT");
            int m = 0; long us = 200;
            if (!e || !*e || !strcmp(e, "auto")) m = ps3_host_cpus() > ps3_host_cores() ? 1 : 0;
            else if (!strncmp(e, "pause", 5)) m = 1;
            else if (!strncmp(e, "sleep", 5)) { m = 2; if (e[5] == ':' && atol(e + 6) >= 0) us = atol(e + 6); }
            s_sleep_after = (int64_t)us * s_qpc_freq.QuadPart / 1000000;
            fprintf(stderr, "[sys_timer] short sleeps wait by %s (PS3_USLEEP_WAIT=%s)\n",
                    m == 1 ? "PAUSE" : m == 2 ? "timer after a poll run" : "yielding", e && *e ? e : "auto");
            s_wmode = m;
        }
        LARGE_INTEGER qpc_start, qpc_now;
        QueryPerformanceCounter(&qpc_start);
        const int64_t qpc_deadline = qpc_start.QuadPart +
            (int64_t)((usec * (uint64_t)s_qpc_freq.QuadPart) / 1000000ULL);
        /* PS3_USLEEP_TIMER_US=<n> (default 500; 0 = off, the old spin): a sleep of n us or more is
         * slept on a high-resolution waitable timer, not spun. inFAMOUS 2's SPU task
         * kickers poll with usleep(100/500/900) -- spun, that is most of two P-cores
         * while the SPU worker threads that set the frame rate in the heavy view run
         * partly on E-cores. The timer here wakes on ~0.5 ms ticks, so the sleep may
         * end up to ~0.5 ms late; whatever is left of the request is still spun.
         * Same-session A/B on the register-locals build (2026-11-08): +3.5% fps over the
         * run, the heavy pier view's slowest half-seconds 55.3 -> 58.0 fps (the SPU
         * threads did the same work in 5% less core time). The main thread's usleep(1)
         * job polls stay spun. */
        { static int s_tus = -1;
          if (s_tus < 0) { const char* e = getenv("PS3_USLEEP_TIMER_US"); s_tus = e ? atoi(e) : 500; if (s_tus < 0) s_tus = 0; }
          if (s_tus > 0 && usec >= (uint64_t)s_tus) {
              static __declspec(thread) HANDLE t_ht;
              if (!t_ht) t_ht = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
              LARGE_INTEGER due; due.QuadPart = -((LONGLONG)usec * 10);
              if (t_ht && SetWaitableTimer(t_ht, &due, 0, NULL, NULL, FALSE)) {
                  WaitForSingleObject(t_ht, INFINITE);
                  do { QueryPerformanceCounter(&qpc_now); } while (qpc_now.QuadPart < qpc_deadline);
                  return CELL_OK;
              }
          } }
        if (s_wmode == 2) {
            static __declspec(thread) uint32_t t_lr;
            static __declspec(thread) int64_t t_run0, t_last;
            static __declspec(thread) HANDLE t_timer;
            const uint32_t lr = (uint32_t)ctx->lr;
            if (lr != t_lr || qpc_start.QuadPart - t_last > s_qpc_freq.QuadPart / 33333) {
                t_lr = lr; t_run0 = qpc_start.QuadPart;   /* a new poll run */
            }
            if (qpc_start.QuadPart - t_run0 >= s_sleep_after) {
                if (!t_timer) t_timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                               TIMER_ALL_ACCESS);
                LARGE_INTEGER due; due.QuadPart = -((LONGLONG)usec * 10);
                if (t_timer && SetWaitableTimer(t_timer, &due, 0, NULL, NULL, FALSE)) {
                    WaitForSingleObject(t_timer, INFINITE);
                    QueryPerformanceCounter(&qpc_now); t_last = qpc_now.QuadPart;
                    return CELL_OK;
                }
            }
            do { SwitchToThread(); QueryPerformanceCounter(&qpc_now); } while (qpc_now.QuadPart < qpc_deadline);
            t_last = qpc_now.QuadPart;
        } else if (s_wmode == 1) {
            /* (perf60) the yield mark is the thread's, not the call's: a poll run
             * is thousands of 1 us sleeps, none of which reached 64 us by itself,
             * so a polling thread never offered its CPU to a ready one. */
            static __declspec(thread) int64_t t_next_yield;
            const int64_t y64 = s_qpc_freq.QuadPart / 15625;   /* 64 us */
            if (qpc_start.QuadPart - t_next_yield > y64) t_next_yield = qpc_start.QuadPart + y64;   /* a new poll run */
            for (;;) {
                for (int i = 0; i < 16; i++) YieldProcessor();   /* PAUSE */
                QueryPerformanceCounter(&qpc_now);
                if (qpc_now.QuadPart >= t_next_yield) { SwitchToThread(); QueryPerformanceCounter(&qpc_now); t_next_yield = qpc_now.QuadPart + y64; }
                if (qpc_now.QuadPart >= qpc_deadline) break;
            }
        } else {
            do {
                SwitchToThread();
                QueryPerformanceCounter(&qpc_now);
            } while (qpc_now.QuadPart < qpc_deadline);
        }
    }
#else
    /* PS3_USLEEP_SPIN_US=<n>: a sleep of n microseconds or less spins to a
     * CLOCK_MONOTONIC deadline, yielding each turn, instead of nanosleep.
     * nanosleep(3 us) on macOS returns after ~50 us at best and after a
     * coalesced timer tick at worst, so a title that paces a producer/consumer
     * loop with usleep(3)/usleep(10) -- inFAMOUS 2's SPU light-task kicker and
     * its main thread's wait for those tasks -- runs that loop 20-100x slower
     * than on the console, with the SPUs starved between kicks. The Windows
     * branch above has always done this for sub-millisecond sleeps. Off by
     * default: two spinning threads cost cores an SPU-bound title may need. */
    { static long spin_us = -1;
      if (spin_us < 0) { const char* e = getenv("PS3_USLEEP_SPIN_US"); spin_us = e ? atol(e) : 0; if (spin_us < 0) spin_us = 0; }
      if (usec > 0 && usec <= (uint64_t)spin_us) {
          struct timespec t0, now;
          clock_gettime(CLOCK_MONOTONIC, &t0);
          const uint64_t deadline = (uint64_t)t0.tv_sec * 1000000000ull + (uint64_t)t0.tv_nsec + usec * 1000ull;
          do {
              sched_yield();
              clock_gettime(CLOCK_MONOTONIC, &now);
          } while ((uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec < deadline);
          return CELL_OK;
      } }
    if (usec > 0) {
        struct timespec ts;
        ts.tv_sec  = (time_t)(usec / 1000000);
        ts.tv_nsec = (long)((usec % 1000000) * 1000);
        nanosleep(&ts, NULL);
    }
#endif

    return CELL_OK;
}

/* ---------------------------------------------------------------------------
 * sys_timer_sleep
 *
 * r3 = seconds
 * -----------------------------------------------------------------------*/
int64_t sys_timer_sleep(ppu_context* ctx)
{
    uint32_t sec = LV2_ARG_U32(ctx, 0);

#ifdef _WIN32
    Sleep(sec * 1000);
#else
    sleep(sec);
#endif

    return CELL_OK;
}

/* ---------------------------------------------------------------------------
 * sys_time_get_timezone
 *
 * r3 = pointer to receive timezone offset in minutes (s32*)
 * r4 = pointer to receive daylight-saving offset in minutes (s32*)
 *
 * RPCS3 reports the configured region; the default is UTC with no DST,
 * which is what we report (call sites in guest CRTs just cache the values).
 * -----------------------------------------------------------------------*/
int64_t sys_time_get_timezone(ppu_context* ctx)
{
    uint32_t tz_addr  = LV2_ARG_PTR(ctx, 0);
    uint32_t dst_addr = LV2_ARG_PTR(ctx, 1);

    if (tz_addr != 0) {
        write_be32(tz_addr, 0);
    }
    if (dst_addr != 0) {
        write_be32(dst_addr, 0);
    }

    return CELL_OK;
}

/* ---------------------------------------------------------------------------
 * sys_time_get_current_time
 *
 * r3 = pointer to receive seconds (u64*)
 * r4 = pointer to receive nanoseconds (u64*)
 * -----------------------------------------------------------------------*/
int64_t sys_time_get_current_time(ppu_context* ctx)
{
    uint32_t sec_addr  = LV2_ARG_PTR(ctx, 0);
    uint32_t nsec_addr = LV2_ARG_PTR(ctx, 1);

    uint64_t sec, nsec;

#ifdef _WIN32
    ensure_qpc_init();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);

    /* Convert QPC to seconds + nanoseconds */
    sec  = (uint64_t)(now.QuadPart / s_qpc_freq.QuadPart);
    uint64_t remainder = (uint64_t)(now.QuadPart % s_qpc_freq.QuadPart);
    nsec = (remainder * 1000000000ULL) / (uint64_t)s_qpc_freq.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    sec  = (uint64_t)ts.tv_sec;
    nsec = (uint64_t)ts.tv_nsec;
#endif

    if (sec_addr != 0) {
        write_be64(sec_addr, sec);
    }
    if (nsec_addr != 0) {
        write_be64(nsec_addr, nsec);
    }

    return CELL_OK;
}

/* ---------------------------------------------------------------------------
 * sys_time_get_timebase_frequency
 *
 * Returns the PS3 timebase frequency in r3.
 * -----------------------------------------------------------------------*/
int64_t sys_time_get_timebase_frequency(ppu_context* ctx)
{
    (void)ctx;
    return (int64_t)PS3_TIMEBASE_FREQ;
}

/* ---------------------------------------------------------------------------
 * Periodic timer thread
 * -----------------------------------------------------------------------*/

/* Forward declaration */
static void timer_send_event(sys_timer_info* t);

#ifdef _WIN32
static DWORD WINAPI timer_thread_proc(LPVOID param)
{
    sys_timer_info* t = (sys_timer_info*)param;

    while (t->running) {
        DWORD ms = (DWORD)(t->period_usec / 1000);
        if (ms == 0) ms = 1;

        DWORD result = WaitForSingleObject(t->stop_event, ms);
        if (result == WAIT_OBJECT_0) {
            break; /* stop signaled */
        }

        if (t->running) {
            timer_send_event(t);
        }
    }

    return 0;
}
#else
static void* timer_thread_proc(void* param)
{
    sys_timer_info* t = (sys_timer_info*)param;

    pthread_mutex_lock(&t->mtx);
    while (!t->stop_flag) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec  += (time_t)(t->period_usec / 1000000);
        ts.tv_nsec += (long)((t->period_usec % 1000000) * 1000);
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec++;
            ts.tv_nsec -= 1000000000L;
        }

        int rc = pthread_cond_timedwait(&t->cv, &t->mtx, &ts);
        if (t->stop_flag) break;

        if (rc == ETIMEDOUT) {
            pthread_mutex_unlock(&t->mtx);
            timer_send_event(t);
            pthread_mutex_lock(&t->mtx);
        }
    }
    pthread_mutex_unlock(&t->mtx);

    return NULL;
}
#endif

static void timer_send_event(sys_timer_info* t)
{
    if (t->event_queue_id <= 0 || t->event_queue_id > SYS_EVENT_QUEUE_MAX)
        return;

    sys_event_queue_info* q = &g_sys_event_queues[t->event_queue_id - 1];
    if (!q->active)
        return;

    sys_event_t evt;
    evt.source = t->source;
    evt.data1  = t->data1;
    evt.data2  = 0;
    evt.data3  = 0;

    /* Push event (ignore if queue full) */
#ifdef _WIN32
    EnterCriticalSection(&q->lock);
#else
    pthread_mutex_lock(&q->lock);
#endif

    if (q->count < q->capacity) {
        q->buffer[q->tail] = evt;
        q->tail = (q->tail + 1) % q->capacity;
        q->count++;
#ifdef _WIN32
        WakeConditionVariable(&q->not_empty);
#else
        pthread_cond_signal(&q->not_empty);
#endif
    }

#ifdef _WIN32
    LeaveCriticalSection(&q->lock);
#else
    pthread_mutex_unlock(&q->lock);
#endif
}

/* ---------------------------------------------------------------------------
 * sys_timer_create
 *
 * r3 = pointer to receive timer ID (u32*)
 * -----------------------------------------------------------------------*/
int64_t sys_timer_create(ppu_context* ctx)
{
    uint32_t id_out_addr = LV2_ARG_PTR(ctx, 0);

    int slot = -1;
    for (int i = 0; i < SYS_TIMER_MAX; i++) {
        if (!g_sys_timers[i].active) { slot = i; break; }
    }
    if (slot < 0) {
        ps3_lim_full(&s_lim_timer, "sys_timer_create -> EAGAIN");
        return (int64_t)(int32_t)CELL_EAGAIN;
    }

    sys_timer_info* t = &g_sys_timers[slot];
    memset(t, 0, sizeof(*t));
    t->active  = 1;
    PS3_LIM_COUNT(s_lim_timer, g_sys_timers, SYS_TIMER_MAX, active);
    t->running = 0;
    t->event_queue_id = 0;

#ifdef _WIN32
    t->stop_event    = NULL;
    t->thread_handle = NULL;
    t->timer_handle  = NULL;
#else
    pthread_mutex_init(&t->mtx, NULL);
    pthread_cond_init(&t->cv, NULL);
    t->stop_flag = 0;
#endif

    uint32_t timer_id = (uint32_t)(slot + 1);
    if (id_out_addr != 0) {
        write_be32(id_out_addr, timer_id);
    }

    return CELL_OK;
}

/* ---------------------------------------------------------------------------
 * sys_timer_destroy
 *
 * r3 = timer_id
 * -----------------------------------------------------------------------*/
int64_t sys_timer_destroy(ppu_context* ctx)
{
    uint32_t timer_id = LV2_ARG_U32(ctx, 0);

    if (timer_id == 0 || timer_id > SYS_TIMER_MAX)
        return (int64_t)(int32_t)CELL_ESRCH;

    sys_timer_info* t = &g_sys_timers[timer_id - 1];
    if (!t->active)
        return (int64_t)(int32_t)CELL_ESRCH;

    /* Stop if running */
    if (t->running) {
        t->running = 0;
#ifdef _WIN32
        if (t->stop_event) SetEvent(t->stop_event);
        if (t->thread_handle) {
            WaitForSingleObject(t->thread_handle, 3000);
            CloseHandle(t->thread_handle);
        }
        if (t->stop_event) CloseHandle(t->stop_event);
#else
        pthread_mutex_lock(&t->mtx);
        t->stop_flag = 1;
        pthread_cond_signal(&t->cv);
        pthread_mutex_unlock(&t->mtx);
        pthread_join(t->thread, NULL);
        pthread_mutex_destroy(&t->mtx);
        pthread_cond_destroy(&t->cv);
#endif
    }

    t->active = 0;
    return CELL_OK;
}

/* ---------------------------------------------------------------------------
 * sys_timer_connect_event_queue
 *
 * r3 = timer_id
 * r4 = queue_id
 * r5 = source
 * r6 = data1
 * -----------------------------------------------------------------------*/
int64_t sys_timer_connect_event_queue(ppu_context* ctx)
{
    uint32_t timer_id = LV2_ARG_U32(ctx, 0);
    uint32_t queue_id = LV2_ARG_U32(ctx, 1);
    uint64_t source   = LV2_ARG_U64(ctx, 2);
    uint64_t data1    = LV2_ARG_U64(ctx, 3);

    if (timer_id == 0 || timer_id > SYS_TIMER_MAX)
        return (int64_t)(int32_t)CELL_ESRCH;

    sys_timer_info* t = &g_sys_timers[timer_id - 1];
    if (!t->active)
        return (int64_t)(int32_t)CELL_ESRCH;

    if (queue_id == 0 || queue_id > SYS_EVENT_QUEUE_MAX)
        return (int64_t)(int32_t)CELL_ESRCH;

    t->event_queue_id = (int32_t)queue_id;
    t->source         = source;
    t->data1          = data1;

    return CELL_OK;
}

/* ---------------------------------------------------------------------------
 * sys_timer_disconnect_event_queue
 *
 * r3 = timer_id
 * -----------------------------------------------------------------------*/
int64_t sys_timer_disconnect_event_queue(ppu_context* ctx)
{
    uint32_t timer_id = LV2_ARG_U32(ctx, 0);

    if (timer_id == 0 || timer_id > SYS_TIMER_MAX)
        return (int64_t)(int32_t)CELL_ESRCH;

    sys_timer_info* t = &g_sys_timers[timer_id - 1];
    if (!t->active)
        return (int64_t)(int32_t)CELL_ESRCH;

    t->event_queue_id = 0;
    return CELL_OK;
}

/* ---------------------------------------------------------------------------
 * sys_timer_start
 *
 * r3 = timer_id
 * r4 = base_time (absolute start time, 0 = now)
 * r5 = period_usec
 * -----------------------------------------------------------------------*/
int64_t sys_timer_start(ppu_context* ctx)
{
    uint32_t timer_id    = LV2_ARG_U32(ctx, 0);
    /* uint64_t base_time = LV2_ARG_U64(ctx, 1); -- ignored for now */
    uint64_t period      = LV2_ARG_U64(ctx, 2);

    if (timer_id == 0 || timer_id > SYS_TIMER_MAX)
        return (int64_t)(int32_t)CELL_ESRCH;

    sys_timer_info* t = &g_sys_timers[timer_id - 1];
    if (!t->active)
        return (int64_t)(int32_t)CELL_ESRCH;

    if (t->running)
        return (int64_t)(int32_t)CELL_EBUSY;

    if (period == 0)
        return (int64_t)(int32_t)CELL_EINVAL;

    t->period_usec = period;
    t->running     = 1;

#ifdef _WIN32
    t->stop_event    = CreateEventA(NULL, TRUE, FALSE, NULL);
    t->thread_handle = CreateThread(NULL, 0, timer_thread_proc, t, 0, NULL);
#else
    t->stop_flag = 0;
    pthread_create(&t->thread, NULL, timer_thread_proc, t);
#endif

    return CELL_OK;
}

/* ---------------------------------------------------------------------------
 * sys_timer_stop
 *
 * r3 = timer_id
 * -----------------------------------------------------------------------*/
int64_t sys_timer_stop(ppu_context* ctx)
{
    uint32_t timer_id = LV2_ARG_U32(ctx, 0);

    if (timer_id == 0 || timer_id > SYS_TIMER_MAX)
        return (int64_t)(int32_t)CELL_ESRCH;

    sys_timer_info* t = &g_sys_timers[timer_id - 1];
    if (!t->active)
        return (int64_t)(int32_t)CELL_ESRCH;

    if (!t->running)
        return CELL_OK;

    t->running = 0;

#ifdef _WIN32
    if (t->stop_event) SetEvent(t->stop_event);
    if (t->thread_handle) {
        WaitForSingleObject(t->thread_handle, 3000);
        CloseHandle(t->thread_handle);
        t->thread_handle = NULL;
    }
    if (t->stop_event) {
        CloseHandle(t->stop_event);
        t->stop_event = NULL;
    }
#else
    pthread_mutex_lock(&t->mtx);
    t->stop_flag = 1;
    pthread_cond_signal(&t->cv);
    pthread_mutex_unlock(&t->mtx);
    pthread_join(t->thread, NULL);
#endif

    return CELL_OK;
}

/* ---------------------------------------------------------------------------
 * Registration
 *
 * NOTE: There are syscall number collisions in the existing table:
 *   SYS_TIMER_USLEEP (141) == SYS_EVENT_FLAG_WAIT (141)
 *   SYS_TIMER_SLEEP  (142) == SYS_EVENT_FLAG_TRYWAIT (142)
 *   SYS_TIME_GET_CURRENT_TIME (145) == SYS_EVENT_FLAG_CANCEL (145)
 * The event flag handlers are registered separately and will win.
 * Timer sleep/time functions should be called via wrapper functions
 * or fixed syscall numbers should be assigned.
 * For now, we register the timer-specific syscalls that don't collide.
 * -----------------------------------------------------------------------*/
void sys_timer_init(lv2_syscall_table* tbl)
{
    memset(g_sys_timers, 0, sizeof(g_sys_timers));

#ifdef _WIN32
    ensure_qpc_init();
#endif

    lv2_syscall_register(tbl, SYS_TIMER_CREATE,                   sys_timer_create);
    lv2_syscall_register(tbl, SYS_TIMER_DESTROY,                  sys_timer_destroy);
    lv2_syscall_register(tbl, SYS_TIMER_START,                    sys_timer_start);
    lv2_syscall_register(tbl, SYS_TIMER_STOP,                     sys_timer_stop);
    lv2_syscall_register(tbl, SYS_TIMER_CONNECT_EVENT_QUEUE,      sys_timer_connect_event_queue);
    lv2_syscall_register(tbl, SYS_TIMER_DISCONNECT_EVENT_QUEUE,   sys_timer_disconnect_event_queue);

    /* These have conflicting numbers with event flag syscalls.
     * Register them here -- last registration wins. If events are
     * registered after timers, the event handlers will override.
     * The runtime should dispatch timer_usleep/sleep/get_current_time
     * via direct function calls instead. */
    lv2_syscall_register(tbl, SYS_TIME_GET_TIMEBASE_FREQUENCY, sys_time_get_timebase_frequency);

    /* Register these but be aware of collisions */
    lv2_syscall_register(tbl, SYS_TIMER_USLEEP,            sys_timer_usleep);
    lv2_syscall_register(tbl, SYS_TIMER_SLEEP,             sys_timer_sleep);
    lv2_syscall_register(tbl, SYS_TIME_GET_TIMEZONE,        sys_time_get_timezone);
    lv2_syscall_register(tbl, SYS_TIME_GET_CURRENT_TIME,   sys_time_get_current_time);
}
