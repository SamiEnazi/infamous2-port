/* ps3_slowframe.h -- PS3_SLOWFRAME: one line for every slow frame of the game's main thread
 * (runtime/diag/ps3_slowframe.c; fix/freeze-events, 2026-12-05).
 *
 * The suite's routes and players' sessions stall about once a minute for 50-500 ms with the RSX side idle: the main
 * thread (guest thread 1) was late (work/maps/perf-review-2026-12-05/REVIEW.md F1). The play log's HITCH line says
 * what the RSX thread did in such a frame; this says what MAIN did. On by default (cheap: a few counters on paths that
 * already take a lock or enter the kernel, and two kernel queries per frame on main):
 *
 *   PS3_SLOWFRAME=0          off
 *   PS3_SLOWFRAME_MS=<ms>    the threshold (default 50): main's frame, mark to mark (0x2BBDE0 from the main loop)
 *
 * A frame over the threshold gives one "[slowf]" line on stderr and a "SLOW" line in the play log (when it is on),
 * both through the renderer's log writer (never a disk write on main). Fields (ms unless said):
 *   t       play-log clock (s)                    fr     main's frame number
 *   ms      the frame, mark to mark                cpu    main's own CPU time in it (QueryThreadCycleTime):
 *                                                         ms - cpu = main neither ran nor spun (preempted or asleep)
 *   own     ms minus every wait and job below      tick   the native world tick (inf2_dlogic), waits included
 *   jw      job waits n/ms (helped jobs excluded), the longest: ms, module, guest lr
 *   ran     jobs main ran itself n/ms [module:n/ms of the top 4]
 *   hs      jobs main started itself while a pool thread slept with tickets in the ready ring (a missed wake)
 *   sc      lv2 syscalls n/ms, the longest #num@lr:ms; us = sys_timer_usleep n/ms; yl = thread yields n
 *   hle     HLE calls n/ms, the longest name:ms   rt     waits for the render thread (PS3_PC_RTHREAD=2)
 *   pool    per pool thread: jobs/busy ms/sleep ms/wakes, then its state at the frame's end
 *           (S asleep, - looking for work, a number = the job module it runs)
 *   ring    the ready ring's deepest point (tickets)    pjobs  jobs the pool ran
 *   wt      write-tracking faults / protect calls (all threads); wtm = faults taken on main n/ms
 *   gfs     guest file reads n/KB/ms, opens n         pf     the process's page faults
 *   ev      the script event lists (0x360770): drops / overwrites with a new value / deepest list
 *   shot    a test screenshot in progress (state, clip frames left, encoders running)
 *
 * The hitch catcher (PS3RECOMP_HITCHCATCH, on with the play log) gives the same frames' stacks.
 * Every function is cheap and safe to call when off. */
#ifndef PS3EMU_PS3_SLOWFRAME_H
#define PS3EMU_PS3_SLOWFRAME_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifdef _WIN32
#  define PS3_SF_TLS __declspec(thread)
#else
#  define PS3_SF_TLS __thread
#endif

extern int g_ps3_sf_on;                    /* 1 = recording (set at main's first frame mark) */
extern PS3_SF_TLS int ps3_sf_t_main;       /* 1 on guest thread 1's host thread (set at its frame mark) */

static inline uint64_t ps3_sf_tsc(void)
{
#if defined(__x86_64__) || defined(_M_X64)
    return __builtin_ia32_rdtsc();
#else
    extern uint64_t ps3_sf_tsc_slow(void);
    return ps3_sf_tsc_slow();
#endif
}
static inline int ps3_sf_main(void) { return ps3_sf_t_main && g_ps3_sf_on; }

/* main, at its frame mark: 0x2BBDE0 called from the main loop (inf2_rthread.c) */
void ps3_sf_main_frame(void);
/* main only (callers test ps3_sf_main()) */
void ps3_sf_syscall(uint32_t num, uint32_t lr, uint64_t dt);
void ps3_sf_hle(const char* name, uint64_t dt);
void ps3_sf_wtfault(uint64_t dt);
/* any thread: the script event lists (libs/game/inf2_evbus.c) */
void ps3_sf_ev(int drop, int overwrite, uint32_t depth);
/* the renderer: a screenshot's state for the line (rsx_vulkan_backend.c) */
int rsx_vk_shot_state(void);
/* the renderer's log writer: one line to stderr (and the play log when it is on, as "SLOW\t...") */
void rsx_vk_log_lines(const char* err_line, unsigned err_n, const char* pl_line, unsigned pl_n);
double rsx_vk_playlog_t0(void);

#ifdef __cplusplus
}
#endif
#endif
