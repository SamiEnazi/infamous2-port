/*
 * inf2_frame.c -- (spoons2) the frame's own clock (include/ps3emu/inf2_frame.h) and small-spoons item 5: the world
 * loader's time slice sized for the PC (work/maps/small-spoons/PLAN-5-7-9-10.md, CENSUS.md H7).
 * Title knowledge for the v1.04 EBOOT (PPU-41a7d047...).
 *
 * The game's slice (0x000B1388, called once a frame by the main loop 0x1EF000):
 *     deadline = mftb + f * (timebase / 30)      f = [0x009A14A8] = 0.1 (or [0x009A14B0] = 0.9 while the float
 *                                                [[0x009A14A4] + 0x48] is 0.0, with NO early exit)
 * (#171, 2026-12-07, from the lifted code; the IDA pseudo-C's [[0x009A14EC]] is not what the code reads) The float is
 * the clock object 0xA2C500's (which game states make it 0.0 is not mapped yet; the 30.0 ms "longest" of the #171
 * player's log sits in a second with draws=1, a fade into a loading screen). A slice in that mode reads [0x009A14B0],
 * so PS3_LOAD_SLICE_* below (which write [0x009A14A8]) do not reach it. The counters now keep the clock-stopped calls
 * next to world frames apart from play.
 *     0xB5274 (bucket flush); 0xB31B0 (one step of the five stream queues)
 *     while mftb < deadline and a queue is not empty ([w+976], [w+984], [w+992]): yield, 0xB31B0
 * so 3.33 ms a frame, a PS3 30 fps frame's tenth, at any frame rate. The loop leaves at once when the queues are
 * empty, so a longer slice costs nothing while nothing is loading; while something is, it runs the queues' steps
 * (the decompress and build work in 0xB26E8 / 0xB2FBC / 0xB2E68) and yields between them while a read is in
 * flight (the file reads run on the game's file thread, ppu_fs.cpp). Only 0xB1388 reads [0x009A14A8] (fn map).
 *
 * The change: f is written before each call, from the frame:
 *   PS3_LOAD_SLICE_PLAY=1 (default 0 = the game's 3.33 ms; see the verdict below): in play the slice is the frame's spare time,
 *       target frame time (the cap, else the display's refresh) minus the game's own work (the frame's length less
 *       the slice and the cap's beat waits; the max of the last 8 frames); floor 3.33 ms, ceiling half the target.
 *   PS3_LOAD_SLICE_SCREEN=1 (default 0 = the game's): on a loading screen (no world frame for 250 ms: the light
 *       list 0x1BA6C4 runs once a world frame) the slice is the whole target frame.
 * (native/frame, 2026-12-10) DEFAULT ON, both: a PC frame gives the loader what it can spare instead of a PS3 frame's
 * tenth. In play it only grows when the frame has room (under a cap, or a fast PC on a 60 Hz screen), so it never
 * makes a frame late; on loading screens it costs nothing (the 2026-12-06 finding below). 0 = the game's 3.33 ms.
 * Verdict of the 2026-12-06 batch (feat/spoons-2, 9 routes on and off): DEFAULT OFF. Loading screens are not slice-bound:
 * 96-98% of the loading-screen calls leave with the queues empty well before the 3.33 ms deadline, and the time in
 * loading-screen slices is the same 14.7-14.9 s in every run, off or on (the wait is outside the slice: the file reads
 * and whatever the loader waits for between steps). In play at a 144 Hz target the frame has no spare time (work 5-10 ms
 * against 6.94 ms), so the slice stays at the 3.33 ms floor; the play part only does something under a cap or on a
 * slow display. Kept behind the switches for that case.
 * Counters (one "[spoons2] loader" line every 30 s and at exit): frames in play whose slice ended with loads still
 * queued, the longest slice, the time in slices on loading screens.
 *
 * (native/frame, 2026-12-10) The contact budget (CENSUS T6): 0x28254C (the character contact list flush, once a frame
 * from 0x2827D4 in the phase lists) asks 0x217104 for 0.05 x (timebase / 30) = 1.67 ms, stores it at
 * [[0x009A84E4] + 624] and leaves its contact loop when that budget is <= 0 (the rest waits for the next frame). That
 * is 5% of a PS3 frame. PS3_CONTACT_BUDGET=1 (default): the larger of the game's 1.67 ms and 5% of the measured
 * frame (the frame's length, smoothed): never less than the PS3 gave, more on a small CPU whose frames run longer than
 * 33 ms, so it never runs out where the PS3 value did not. 0 = the game's. The "[frame] contact budget" part of
 * the loader line counts the calls and how many left with the budget used up.
 */
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../../include/ps3emu/inf2_frame.h"
#include "../../include/ps3emu/ps3_settings.h"   /* ps3_setting_read */
#include "../../include/ps3emu/pc_bench.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../include/ps3emu/pc_saves.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#endif

extern uint8_t* vm_base;
void ppu_lean_st32(uint32_t ea, uint32_t v);
void ppu_lean_st64(uint32_t ea, uint64_t v);
extern volatile unsigned long long g_ps3_pace_wait_us;   /* cellPad.c / rsx_vulkan_backend.c: the cap's beat waits */

typedef uint32_t __attribute__((aligned(1))) fr_u32u;
static inline uint32_t R32(uint32_t ea) { return __builtin_bswap32(*(volatile const fr_u32u*)(vm_base + ea)); }

static double now_ms(void)
{
#ifdef _WIN32
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
#else
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
#endif
}

/* ---- target frame time: the cap, else the display's refresh (as the OS reports it), re-read every 2 s ----------
 * The main thread never asks Windows for the refresh in play: how long that call takes is up to Windows (300 calls
 * outside the game: 0.07 ms on average, 1.9 ms at worst). Asked once at install, then every 2 s by stats_main below. */
static volatile double s_target_ms = 1000.0 / 60.0;
static volatile double s_hz = 60.0;                /* the display's refresh; written by ask_refresh only */
static double s_target_read_at = -1e9;
static void ask_refresh(void)
{
    double hz = 0.0;
#ifdef _WIN32
    DEVMODEW dm; memset(&dm, 0, sizeof dm); dm.dmSize = sizeof dm;
    if (EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1) hz = (double)dm.dmDisplayFrequency;
#endif
    if (hz < 24.0 || hz > 1000.0) hz = 60.0;
    s_hz = hz;
}
static int s_capped;                               /* the player's own frame cap is on */
static double read_target(void)
{
    char b[32];
    const char* e = ps3_setting_read("PS3RECOMP_FPS_CAP", b, sizeof b);   /* (the F2 menu's setting writes the variable) */
    const double cap = e ? atof(e) : 0.0;
    s_capped = cap > 1.0;
    return 1000.0 / (cap > 1.0 ? cap : s_hz);
}
double inf2_frame_target_ms(void) { return s_target_ms; }

/* ---- the frame's own work ----------------------------------------------------------------------------------------- */
static double s_last_start, s_last_slice;          /* the last slice's start and length (ms) */
static unsigned long long s_last_wait_us;
static double s_work[8]; static int s_work_i, s_work_n;
static volatile double s_work_max;                 /* max of the last 8 */
static volatile double s_over_ema;                 /* smoothed (frame - waits) / target */
static volatile double s_period_ema;               /* (native/frame) the frame's whole length (ms), smoothed */
double inf2_frame_period_ms(void) { return s_period_ema; }
double inf2_frame_work_ms(void) { return s_work_n ? s_work_max : 0.0; }
/* (#171) the last frame alone: the game's own work (ms) and, into *slice_ms, its loader slice (the play log's DIP lines) */
static volatile double s_last_work;
static volatile uint32_t s_main_frames;            /* how often the main loop came round */
uint32_t inf2_frame_count(void) { return s_main_frames; }
double inf2_frame_last_ms(double* slice_ms) { if (slice_ms) *slice_ms = s_last_slice; return s_last_work; }
int inf2_frame_over_target(void) { return s_work_n >= 8 && s_over_ema > 1.02 && !pc_bench_active(); }   /* (the benchmark: the same work on every PC) */
/* a frame cap is set and the last 8 frames left room for the loader's whole slice under it: waiting there costs nothing */
int inf2_frame_slice_free(void) { return s_capped && s_work_n >= 8 && s_work_max + 4.0 < s_target_ms && !pc_bench_active(); }
static volatile int s_loader_busy;                 /* the last slice left loads queued */
int inf2_frame_loader_busy(void) { return s_loader_busy; }

static volatile double s_world_ms;                 /* the last world frame (0x1BA6C4) */
int inf2_frame_loading(void) { const double w = s_world_ms; return w <= 0.0 || now_ms() - w > 250.0; }

/* ---- the slice ------------------------------------------------------------------------------------------------------- */
static int s_play_on, s_screen_on;
static double s_fixed_ms;                        /* PS3_LOAD_SLICE_FIXED_MS: a test: this long in play, whatever the rest says; 0 = off */
static uint32_t s_f_orig;                          /* [0x009A14A8] as the game has it (0.1) */
static volatile long long s_c_play, s_c_play_left, s_c_screen, s_c_screen_left, s_c_stop;
static volatile double s_c_max_ms, s_c_screen_ms, s_c_play_ms, s_c_stop_ms, s_c_stop_max;
static ppu_hook_fn s_prev_slice, s_prev_world;

static inline int stream_pending(uint32_t w)
{
    for (uint32_t o = 976u; o < 1000u; o += 4u) if (R32(w + o)) return 1;
    return 0;
}

extern void (*g_ps3_frame_point)(void);   /* ppu_fs.cpp: NULL, or a live mod's switch (ppu_fs_mods_place.h) */

static void hook_slice(ppu_context* c, ppu_hook_body b)
{
    /* (models) between two frames on the main thread: the last one is submitted (0xDD450, and pc-rthread's fence in
     * 0xDD5D4), this one has kicked no geometry job yet */
    void (*const fp)(void) = __atomic_load_n(&g_ps3_frame_point, __ATOMIC_ACQUIRE);
    if (__builtin_expect(fp != NULL, 0)) fp();
    const double t0 = now_ms();
    static int checked;
    s_main_frames++;
    pc_bench_clock();   /* the benchmark: every frame is 1/60 s of game time */
    pc_playtime_frame();   /* [saves] */
    if (!checked) {   /* the EBOOT's 0.1 must be there, or this is not the lift the addresses are for */
        checked = 1;
        if (R32(0x009A14A8u) != s_f_orig) {
            fprintf(stderr, "[spoons2] loader slice: [0x009A14A8] is 0x%08X, not 0.1: slice left to the game\n", R32(0x009A14A8u));
            s_f_orig = 0;
        }
    }
    const unsigned long long wus = __atomic_load_n(&g_ps3_pace_wait_us, __ATOMIC_RELAXED);
    if (t0 - s_target_read_at > 2000.0) { s_target_read_at = t0; s_target_ms = read_target(); }
    const double target = s_target_ms;
    /* the last frame: its length less the slice less the beat waits = the game's own work */
    if (s_last_start > 0.0) {
        const double T = t0 - s_last_start;
        const double wait = (double)(wus - s_last_wait_us) / 1000.0;
        double work = T - s_last_slice - wait;
        if (work < 0.0) work = 0.0;
        if (T < 250.0) {   /* (a longer gap is a load or a pause, not a frame) */
            s_work[s_work_i] = work; s_work_i = (s_work_i + 1) & 7; if (s_work_n < 8) s_work_n++;
            s_last_work = work;
            double m = 0.0; for (int i = 0; i < s_work_n; i++) if (s_work[i] > m) m = s_work[i];
            s_work_max = m;
            s_over_ema = s_over_ema * 0.9 + 0.1 * ((T - wait) / target);
            s_period_ema = s_period_ema > 0.0 ? s_period_ema * 0.9 + 0.1 * T : T;
        }
    }
    s_last_wait_us = wus;
    const int loading = inf2_frame_loading();
    /* (#171) the game's own mode, read as 0xB1388 reads it (lifted code: [[0x009A14A4] + 0x48], the clock object
     * 0xA2C500's float, against 0.0): 0 = the game gives the loader 0.9 x 1/30 s = 30 ms with NO early exit; else
     * 0.1 (3.33 ms) with one. Such a slice in the 250 ms after the last world frame was counted as play: the
     * "longest 30.0 ms" of a player's log (#171) sits in a second with draws=1 (a fade into a loading screen), most
     * likely this mode rather than a loader step in play. Counted apart now, so the next log tells. */
    const uint32_t clk = R32(0x009A14A4u);
    const int stopped = clk >= 0x10000u && clk < 0xC0000000u && (R32(clk + 0x48u) & 0x7FFFFFFFu) == 0u;
    const uint32_t w = (uint32_t)c->gpr[3];
    double slice = -1.0;   /* < 0 = the game's own */
    if (loading) { if (s_screen_on) slice = target; }
    else if (s_fixed_ms > 0.0) slice = s_fixed_ms;
    else if (s_play_on) {
        slice = s_work_n ? target - s_work_max : 10.0 / 3.0;
        const double floor_ms = 10.0 / 3.0, ceil_ms = target * 0.5;
        if (slice > ceil_ms) slice = ceil_ms;
        if (slice < floor_ms) slice = floor_ms;
    }
    if (slice > 0.0 && s_f_orig) {
        const float f = (float)(slice * 30.0 / 1000.0);   /* deadline = f * (timebase / 30) */
        uint32_t u; memcpy(&u, &f, 4);
        if (R32(0x009A14A8u) != u) ppu_lean_st32(0x009A14A8u, u);   /* (a guest store only when it changes) */
    } else if (s_f_orig && R32(0x009A14A8u) != s_f_orig) {
        ppu_lean_st32(0x009A14A8u, s_f_orig);
    }
    if (s_prev_slice) s_prev_slice(c, b); else ppu_hook_call(c, b);
    const double t1 = now_ms(), d = t1 - t0;
    s_last_start = t0; s_last_slice = d;
    const int left = w >= 0x10000u && w < 0xC0000000u && stream_pending(w);
    s_loader_busy = left;
    if (loading) { s_c_screen++; s_c_screen_ms += d; s_c_screen_left += left; }
    else if (stopped) { s_c_stop++; s_c_stop_ms += d; if (d > s_c_stop_max) s_c_stop_max = d; }   /* (#171) */
    else { s_c_play++; s_c_play_ms += d; s_c_play_left += left; if (d > s_c_max_ms) s_c_max_ms = d; }
}

static void hook_world(ppu_context* c, ppu_hook_body b)
{
    s_world_ms = now_ms();
    if (s_prev_world) s_prev_world(c, b); else ppu_hook_call(c, b);
}

/* ---- (native/frame) the contact budget: see the header -------------------------------------------------------------- */
static int s_cb_on;
static volatile long long s_cb_calls, s_cb_set, s_cb_out;
static volatile double s_cb_ms_sum;
static inline uint64_t R64(uint32_t ea) { return ((uint64_t)R32(ea) << 32) | R32(ea + 4u); }
static void hook_contact_budget(ppu_context* c, ppu_hook_body b)   /* 0x217104(r3 -> the 64-bit budget out) */
{
    const uint32_t out = (uint32_t)c->gpr[3];
    const uint32_t tbp = R32(0x009A7034u);
    const double period = s_period_ema;
    const uint64_t tb = tbp >= 0x10000u && tbp < 0xC0000000u ? R64(tbp) : 0;
    if (!s_cb_on || period <= 0.0 || tb < 1000000ull || tb > 10000000000ull || out < 0x10000u || out >= 0xF0000000u) {
        ppu_hook_call(c, b);
        return;
    }
    double ms = 0.05 * period;   /* (period < 250 ms: at most 12.5 ms) */
    const double game_ms = 0.05 * 1000.0 / 30.0;
    if (pc_bench_active()) ms = 8.0;   /* never used up, so a slow PC solves the same contacts */
    if (ms < game_ms) ms = game_ms;   /* never below the PS3's 1.67 ms: it only grows where frames are long */
    ppu_lean_st64(out, (uint64_t)(int64_t)((double)tb * ms / 1000.0));
    s_cb_set++; s_cb_ms_sum += ms;
}
static void hook_contact_flush(ppu_context* c, ppu_hook_body b)    /* 0x28254C: did the budget run out? */
{
    ppu_hook_call(c, b);
    const uint32_t g = R32(0x009A84E4u);
    s_cb_calls++;
    if (g >= 0x10000u && g < 0xC0000000u && (int64_t)R64(g + 624u) <= 0) s_cb_out++;
}

static void print_line(const char* when)
{
    fprintf(stderr, "[spoons2] loader %s: play frames %lld, left with loads queued %lld, %.0f ms in slices, longest %.1f ms; "
            "loading-screen calls %lld (left queued %lld), %.0f ms; clock-stopped calls next to world frames %lld, %.0f ms, "
            "longest %.1f ms (the game's 30 ms mode); target %.2f ms, work %.2f ms\n",
            when, s_c_play, s_c_play_left, s_c_play_ms, s_c_max_ms, s_c_screen, s_c_screen_left, s_c_screen_ms,
            s_c_stop, s_c_stop_ms, s_c_stop_max, s_target_ms, inf2_frame_work_ms());
    fprintf(stderr, "[frame] contact budget %s: %lld flushes, %lld budgets set (mean %.2f ms), %lld left with the budget used up\n",
            s_cb_on ? "max(1.67 ms, 5% of the frame)" : "the game's 1.67 ms", s_cb_calls, s_cb_set,
            s_cb_set ? s_cb_ms_sum / (double)s_cb_set : 0.0, s_cb_out);
}
#ifdef _WIN32
static DWORD WINAPI stats_main(LPVOID a)
{
    (void)a;
    for (unsigned n = 1;; n++) { Sleep(2000); ask_refresh(); if (n % 15u == 0) print_line("30s"); }
    return 0;
}
#else
static void* stats_main(void* a) { (void)a; for (;;) { sleep(30); print_line("30s"); } return NULL; }
#endif
static void at_exit(void) { print_line("at exit"); }

static int env_on(const char* n, int dflt)
{
    const char* e = getenv(n);
    if (!e || !*e) return dflt;
    return !(e[0] == '0' && e[1] == 0);
}

void inf2_frame_install(void)
{
    static int done;
    if (done) return;
    done = 1;
    s_play_on = env_on("PS3_LOAD_SLICE_PLAY", 1);     /* (native/frame) default on */
    s_screen_on = env_on("PS3_LOAD_SLICE_SCREEN", 1);
    { const char* e = getenv("PS3_LOAD_SLICE_FIXED_MS"); const double v = e && *e ? atof(e) : 0.0; s_fixed_ms = v >= 0.05 && v <= 30.0 ? v : 0.0; }
    s_cb_on = env_on("PS3_CONTACT_BUDGET", 1);
    ppu_hook_set(0x00217104u, hook_contact_budget);
    ppu_hook_set(0x0028254Cu, hook_contact_flush);
    s_f_orig = 0x3DCCCCCDu;   /* 0.1f: the EBOOT's value at 0x009A14A8 (checked against memory at the first call) */
    ask_refresh(); s_target_ms = read_target(); s_target_read_at = now_ms();
    /* the frame clock is needed by the other spoons2 parts (item 10's governor) even with both slices off */
    s_prev_slice = ppu_hook_get(0x000B1388u);
    ppu_hook_set(0x000B1388u, hook_slice);
    s_prev_world = ppu_hook_get(0x001BA6C4u);
    ppu_hook_set(0x001BA6C4u, hook_world);
    atexit(at_exit);
#ifdef _WIN32
    CreateThread(NULL, 1u << 16, stats_main, NULL, 0, NULL);
#else
    { pthread_t t; if (pthread_create(&t, NULL, stats_main, NULL) == 0) pthread_detach(t); }
#endif
    fprintf(stderr, "[spoons2] loader slice: in play %s, loading screens %s (PS3_LOAD_SLICE_PLAY / _SCREEN); target %.2f ms%s\n",
            s_play_on ? "the frame's spare time (3.33 ms .. half a frame)" : "the game's 3.33 ms",
            s_screen_on ? "the whole frame" : "the game's 3.33 ms", s_target_ms,
            ppu_hook_exists(0x000B1388u) ? "" : " -- NOT applied: this lift has no hook slot 0x000B1388");
    fprintf(stderr, "[frame] contact budget: %s (PS3_CONTACT_BUDGET)%s\n",
            s_cb_on ? "the larger of 1.67 ms and 5% of the measured frame" : "the game's 1.67 ms",
            ppu_hook_exists(0x00217104u) ? "" : " -- NOT applied: this lift has no hook slot 0x00217104");
}
