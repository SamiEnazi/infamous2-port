/* wws_runner.c -- inFAMOUS 2's native job runner (Track B1): the WWS job managers' jobs on a host thread
 * pool, completed through the same words the game's waits read. Title side of wws_native.c.
 *
 * The game's job manager (PPU, 384-byte objects "mgr"; work/native/B1_CONTRACT.md):
 *   kick 0x38B644 appends `(len<<16|type) : desc` to the current array of the manager (two arrays,
 *   headers at mgr+164+28*s: base +0, cap +4, widx +8, seq byte +20); the flush 0x38AC78 tells SPURS
 *   (cellSpursReadyCountStore). Waits read, per array s, the u16 words of the quad at mgr+0x40+16*s:
 *   token t of array s is done when min(+2, +4..+0xE) >= t (0x54C730); the array is drained when that
 *   minimum reaches its zero-terminated end (0x54CE30, which for the active array u32[mgr+8] also wants
 *   the workload's readyCount and contention at 0).
 *
 * The runner hooks the flush. A manager is OWNED from its first flush on (PS3_NATIVE_JOBS: "1" = every
 * manager, or a list of job modules, e.g. "220,213": a manager whose first job is one of them); for an
 * owned manager the flush never reaches SPURS, so its readyCount stays 0 and no policy module ever runs
 * it. A flush (and a finished job, and a barrier cell reaching 0) claims the new entries in the policy
 * module's order:
 *   type 1 a job: queued for the pool;
 *   type 2 a barrier on the u16 cell at desc: passed when the cell is 0, else nothing after it is claimed;
 *   type 4 a marker (array switch): claiming it sets u32[mgr+8] = its array and u32[mgr+0xC] -= 1, and
 *          the claim continues in that array;
 *   type 3: claimed, nothing else.
 * Jobs of one manager run concurrently and finish in any order; the runner publishes, per array, the
 * length k of the finished prefix: +2 = k (and +0 = max(+0, k)) in one lock-line update after the jobs'
 * outputs are written. The six per-SPU words stay 0xFFFF (the PPU's reset), so min(...) = k. After a job
 * the cells its ReqDepDec commands name are decremented (the policy module's retire); a cell that
 * reaches 0 opens the barriers waiting on it.
 *
 * Waits (PS3_NATIVE_JOBS_WAIT, default on): the token wait 0x38B43C, the array wait 0x38AA14 (and so the
 * swap 0x38AE0C and the reset 0x38BA78, which call it) and the arena wait 0x38AAB8 of an owned manager
 * do not poll with the guest's 1 ms yields: the waiting thread runs that manager's queued jobs itself and
 * spins briefly between checks. The words stay exact, so every reader that is not hooked still works.
 *
 * Switches (environment / settings.ini):
 *   PS3_NATIVE_JOBS=0|1|<modules>   0 = off: every job goes to SPURS as before; unset = 1 (the default since the
 *                                   combined native/integ build, 2026-11-16; the native jobs run only with it on)
 *   PS3_NATIVE_JOBS_THREADS=<n>     pool threads (default: physical cores - 2, 2..8)
 *   PS3_NATIVE_JOBS_WAIT=0|1        the wait hooks (default 1)
 *   PS3_NATIVE_JOBS_STATS=1|<s>     a line per 10 s (or every <s> s, 2..60): jobs, per module, pool busy time,
 *                                   waits, claim->start latency, and a health line (queues, stalls, warnings)
 *   PS3_NATIVE_JOBS_HELP=0|1|2      waiters run queued jobs: never / only the ones they wait for (default) / any
 *   PS3_NATIVE_JOBS_STICKY=0|1      a pool thread takes the next job of the manager it just ran first (default 1)
 *   PS3_NATIVE_JOBS_HELP_PEEK=0|1   a waiter looks at the queue without the lock before it takes it (default 1)
 *   PS3_NATIVE_JOBS_WAITSTAT=1      a line per 10 s: time in the four job waits (runner on or off)
 *   PS3_NATIVE_JOBS_LOG=1           managers as they are first seen, ownership, dependency cells
 *   PS3_NATIVE_JOBS_HEAL=0|1        the stall repair (default 1): a wait that makes no progress for 1 s with nothing
 *                                   of its manager queued or running re-reads the manager from guest memory (below)
 *   PS3_NATIVE_JOBS_NODETECT=1      tests only: a manager re-created in place is seen by its workload id and array
 *                                   bases alone, as before the fix (tests/jobrunner drives the repair with it)
 *   PS3_NATIVE_JOBS_PRIO=0|1        (deck, s1) the pool's pick order (default 0 = one FIFO for every manager): 1 = the
 *                                   long jobs of managers other threads flush (Edge) go behind the rest (below:
 *                                   "priority classes"; 2-5 bench modes)
 *   PS3_NATIVE_JOBS_PRIO_AGE_US=<n> with PRIO: a low-class job that waited <n> us goes first anyway (default 8000; 0 = never)
 *   PS3_NATIVE_JOBS_PRIO_LONG_US=<n> with PRIO 1: "long" = a manager's mean job time >= <n> us (default 250)
 *   PS3_NATIVE_JOBS_ENTRY_ATOMIC=0|1 (dm1) the claim reads an array entry (type:desc) with one 8-byte load (default 1;
 *                                   0 = two 4-byte reads, as before: torn when the game's append lands between them and
 *                                   the compiler loaded the desc first; 2 = test: the desc word read first, on purpose)
 * Always on (cheap): a loud first-occurrence warning ([jobs] WARN, the first 8 of each kind, then every
 * 1000th) for anything the runner does not expect: an unknown entry type, a wait or a barrier stalled for
 * more than 2 s (with the manager's state), a cell of no known manager, an array reset with work left.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE   /* (deck) pthread_setname_np (the engine build sets it; tests/jobrunner builds this file alone) */
#endif
#include "wws_native.h"
#include "wws_njob.h"
#include "../../runtime/spu/spu_context.h"
#include "../../runtime/spu/spu_dm1_diag.h"   /* (dm1) -DDM1_DIAG only: t_dm1_mod, dm1_print */
#include "../../runtime/ppu/ppu_context.h"
#include "../../runtime/platform/win32_compat.h"
#include "../../runtime/platform/host_place.h"
#include "../../include/ps3emu/ppu_hooks.h"
#ifdef SZ1_DIAG
#include "../../include/ps3emu/ps3_ftrace.h"   /* (sz1) PS3_FTRACE kinds 20, 21, 24, 25: the job timeline (diag build only) */
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__linux__)
#include <pthread.h>
#endif
#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#include <x86intrin.h>   /* (ft1) __rdtsc: PS3_JOBDELAY */
#define CPU_PAUSE() _mm_pause()
#else
#define CPU_PAUSE() ((void)0)
#endif

extern uint8_t* vm_base;
extern int spu_overlay_match_sig(const uint8_t hdr[16]);
void wws_native_verify_stats(uint64_t* verified, uint64_t* bad);   /* wws_native.c */
extern void spurs_kernel_notify(uint32_t ea);

/* ---- guest memory, big-endian -------------------------------------------------------------- */
static inline uint32_t G32(uint32_t ea)
{
    const uint8_t* p = vm_base + ea;
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static inline uint32_t G16(uint32_t ea) { const uint8_t* p = vm_base + ea; return ((uint32_t)p[0] << 8) | p[1]; }
static inline uint32_t G8(uint32_t ea) { return vm_base[ea]; }
static int s_entry_atomic = 1;   /* PS3_NATIVE_JOBS_ENTRY_ATOMIC (below, ent_read) */
/* (dm1, 2026-11-25) a job-array entry (type : desc) as the claim reads it: one 8-byte acquire load when
 * PS3_NATIVE_JOBS_ENTRY_ATOMIC is on and the entry is 8-aligned (the game's arrays are), else the two 4-byte reads as
 * before. The game's append (0x38B644 -> 0x54D348) stores the write index first and then the entry with one std; an
 * entry not yet written is 0 ("not visible yet"). The two reads were byte loads the compiler may order as it likes:
 * an engine that loaded the desc word's bytes before the type half-word (every PGO-instrumented build) read the
 * type new and the desc's first byte old when the std landed between them -- desc 0x4047D080 read as 0x0047D080, PPU
 * code, "[jobs] FATAL ... command list ends without RunJob". The PGO-optimized builds loaded the type first, which
 * x86 orders safely, by the compiler's choice. One 8-byte load sees the entry all old or all new: every value it
 * returns, the two reads could return too; only the torn ones are gone. */
static inline void ent_read(uint32_t base, uint32_t i, uint32_t* hi, uint32_t* lo)
{
    const uint32_t a = base + 8u * i;
    if (__builtin_expect(s_entry_atomic == 1, 1) && !(a & 7u)) {
        const uint64_t v = __builtin_bswap64(__atomic_load_n((const uint64_t*)(const void*)(vm_base + a), __ATOMIC_ACQUIRE));
        *hi = (uint32_t)(v >> 32); *lo = (uint32_t)v;
    } else if (__builtin_expect(s_entry_atomic == 2, 0)) {
        /* test mode only: the descriptor word read first, then the type (the order the instrumented builds' code
         * had), to show the race on any build */
        *lo = G32(a + 4); __atomic_signal_fence(__ATOMIC_SEQ_CST); *hi = G32(a);
    } else {
        *hi = G32(a); *lo = G32(a + 4);
    }
}

/* the game's manager layout (v1.04) */
enum {
    MGR_CTRL_SLOT = 8, MGR_CTRL_VER = 0xC, MGR_QUAD = 0x40,
    MGR_SPURS = 132, MGR_WID = 136, MGR_ARR0 = 164, MGR_ARR_STRIDE = 28, MGR_CUR = 256, MGR_SEQ = 260,
    ARR_BASE = 0, ARR_CAP = 4, ARR_WIDX = 8, ARR_SEQ = 20,
    MGR_CELLS = 280,
};
#define HOOK_FLUSH      0x0038AC78u
#define HOOK_TOKEN_WAIT 0x0038B43Cu
#define HOOK_ARRAY_WAIT 0x0038AA14u
#define HOOK_ARENA_WAIT 0x0038AAB8u
#define HOOK_TOKEN_TEST 0x0038ABF8u
#define HOOK_DRAIN      0x0029A8ECu

/* ---- configuration ------------------------------------------------------------------------- */
static int s_on, s_all, s_threads, s_wait, s_stats, s_log, s_waitstat, s_help, s_sticky, s_stats_sec = 10;
/* (sz1, bench only) PS3_LIVEAB's PS3_NATIVE_JOBS_STICKY writes s_sticky through this pointer (no code in the pool loop) */
int* const g_wws_sticky_ptr = &s_sticky;
static int s_help_peek;   /* (main1) PS3_NATIVE_JOBS_HELP_PEEK, see help_one */
static int s_heal = 1, s_nodetect;
static unsigned char s_mod_on[256];
/* (s1) PS3_NATIVE_JOBS_PRIO (see "priority classes" at the ready ring) */
static int s_prio;
static uint64_t s_prio_age_ns = 8000000, s_prio_long_ns = 250000;
static unsigned char s_prio_lowmod[256];   /* mode 2 (bench): the low class by module, PS3_NATIVE_JOBS_PRIO_LOW */

static int env_int(const char* n, int dflt) { const char* e = getenv(n); return e && *e ? atoi(e) : dflt; }

/* (ft1) PS3_JOBDELAY=<module>:<us>[:all|main|pool][:mwait|spin] (bench only, default off): a causal test -- every job of
 * that module takes <us> longer: after its code, before its completion is published (so whoever waits for it waits
 * that much more). `main` = only the jobs the process thread (the main PPU thread) runs itself in its waits, `pool` =
 * only the pool threads' (ps3-spuj*), `all` = both. `mwait` (default): MONITORX + MWAITX with a TSC timeout (user mode
 * on Zen 2; the thread sleeps in C0 without issuing work, so the delay draws little power and leaves the core to its
 * SMT sibling), `spin` = a PAUSE loop (the power of a busy thread). PS3_LIVEAB can change <us> while the game runs
 * (PS3_JOBDELAY_US=<a>|<b>). Read once; off = one compare per job. */
static int s_jd_mod = -1, s_jd_us, s_jd_where, s_jd_spin;
static double s_jd_tsc_us;
static volatile long s_jd_n[2];
#if defined(__GNUC__) && defined(__linux__)
extern volatile int g_ps3_lab[] __attribute__((weak));   /* ps3_liveab.c (absent from tests/jobrunner's build) */
extern volatile unsigned long long g_ps3_liveab_ev __attribute__((weak));   /* ditto: the delays, per liveab block */
#endif
static SPU_THREAD_LOCAL int t_jd_pool, t_jd_main = -1;
static void jd_cfg(void)
{
    const char* e = getenv("PS3_JOBDELAY");
    if (!e || !*e) return;
    int mod = 0, us = 0; char where[16] = "all", kind[16] = "mwait";
    if (sscanf(e, "%d:%d:%15[a-z]:%15[a-z]", &mod, &us, where, kind) < 2 || mod < 200 || mod > 255 || us < 0) {
        fprintf(stderr, "[jobdelay] cannot read PS3_JOBDELAY=%s (<module>:<us>[:all|main|pool][:mwait|spin])\n", e);
        return;
    }
#if defined(__x86_64__) && defined(__linux__)
    struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a); const uint64_t r0 = __rdtsc();
    do clock_gettime(CLOCK_MONOTONIC, &b); while ((b.tv_sec - a.tv_sec) * 1000000000ll + (b.tv_nsec - a.tv_nsec) < 20000000ll);
    s_jd_tsc_us = (double)(__rdtsc() - r0) / (((b.tv_sec - a.tv_sec) * 1000000000ll + (b.tv_nsec - a.tv_nsec)) / 1000.0);
    s_jd_mod = mod; s_jd_us = us; s_jd_where = !strcmp(where, "main") ? 1 : !strcmp(where, "pool") ? 2 : 0;
    s_jd_spin = !strcmp(kind, "spin");
    fprintf(stderr, "[jobdelay] PS3_JOBDELAY: every job of module %d %d us longer (%s, %s; TSC %.1f MHz)\n", mod, us,
            s_jd_where == 1 ? "only those the main thread runs" : s_jd_where == 2 ? "only the pool's" : "on every thread",
            s_jd_spin ? "PAUSE spin" : "MONITORX/MWAITX", s_jd_tsc_us);
#else
    fprintf(stderr, "[jobdelay] PS3_JOBDELAY: x86-64 Linux only, off\n");
#endif
}
#if defined(__x86_64__) && defined(__linux__)
static void jd_job(void)
{
    if (t_jd_main < 0) t_jd_main = (pid_t)syscall(SYS_gettid) == getpid();
    if ((s_jd_where == 1 && !t_jd_main) || (s_jd_where == 2 && !t_jd_pool)) return;
    int us = s_jd_us;
#if defined(__GNUC__)
    if (g_ps3_lab) { const int lab = g_ps3_lab[5 /* PS3_LAB_JOBDELAY_US */]; if (lab >= 0) us = lab; }
#endif
    if (us <= 0) return;
    const long n = __atomic_add_fetch(&s_jd_n[t_jd_main ? 0 : 1], 1, __ATOMIC_RELAXED);
    if (n == 1 || n % 100000 == 0) fprintf(stderr, "[jobdelay] %ld delays on %s so far (%d us)\n", n, t_jd_main ? "the main thread" : "other threads", us);
#if defined(__GNUC__)
    if (&g_ps3_liveab_ev) __atomic_add_fetch(&g_ps3_liveab_ev, 1, __ATOMIC_RELAXED);
#endif
    const uint64_t t0 = __rdtsc(), len = (uint64_t)(us * s_jd_tsc_us);
    if (s_jd_spin) { while (__rdtsc() - t0 < len) CPU_PAUSE(); return; }
    char line[128] __attribute__((aligned(64)));   /* a line nobody writes: MWAITX ends by its timer */
    for (;;) {
        const uint64_t el = __rdtsc() - t0;
        if (el >= len) break;
        const uint64_t left = len - el;
        __asm__ volatile(".byte 0x0f,0x01,0xfa" :: "a"(line + 64), "c"(0), "d"(0) : "memory");   /* monitorx */
        __asm__ volatile(".byte 0x0f,0x01,0xfb" :: "a"(0xF0), "b"((uint32_t)(left > 0xFFFFFFFFull ? 0xFFFFFFFFull : left)),
                         "c"(2) : "memory");                                                       /* mwaitx, timer on */
    }
}
#else
static void jd_job(void) {}
#endif
static __attribute__((noinline)) void jd_after(int module) { if (__builtin_expect(s_jd_mod >= 0, 0) && module == s_jd_mod) jd_job(); }

/* (sz1, bench only) PS3_KICKDELAY=<manager module>:<us>[:before|after][:mwait|spin] (default off): a causal test of the
 * main thread as the bursts' producer -- the main thread (the process thread) waits <us> in each flush of that manager
 * (hook_flush: the guest's kick), `before` = before the flush's claim (the jobs it kicked become visible <us> later:
 * main AND the burst delayed), `after` = after it (the pool already has them: only main delayed). The manager's module
 * is that of its first job (mgr_state.module). PS3_LIVEAB's PS3_KICKDELAY_US flips <us>; delays count in
 * g_ps3_liveab_ev. Off: hook_flush calls this twice, one compare each. */
#include "../../include/ps3emu/ps3_dbgdelay.h"
static int s_kd_mod = -1, s_kd_us, s_kd_after, s_kd_spin;
static void kd_cfg(void)
{
    const char* e = getenv("PS3_KICKDELAY");
    if (!e || !*e) return;
    int mod = 0, us = 0; char where[16] = "after", kind[16] = "mwait";
    if (sscanf(e, "%d:%d:%15[a-z]:%15[a-z]", &mod, &us, where, kind) < 2 || us < 0) {
        fprintf(stderr, "[kickdelay] cannot read PS3_KICKDELAY=%s (<module>:<us>[:before|after][:mwait|spin])\n", e);
        return;
    }
    s_kd_mod = mod; s_kd_us = us; s_kd_after = strcmp(where, "before") != 0; s_kd_spin = !strcmp(kind, "spin");
    fprintf(stderr, "[kickdelay] PS3_KICKDELAY: the main thread waits %d us %s each flush of manager module %d (%s)\n",
            us, s_kd_after ? "after" : "before", mod, s_kd_spin ? "PAUSE spin" : "MONITORX/MWAITX");
}
static __attribute__((noinline)) void kd_flush(int module, int after)
{
    if (__builtin_expect(s_kd_mod < 0, 1) || module != s_kd_mod || after != s_kd_after) return;
#if defined(__x86_64__) && defined(__linux__)
    static SPU_THREAD_LOCAL int t_main = -1;
    if (t_main < 0) t_main = (pid_t)syscall(SYS_gettid) == getpid();
    if (!t_main) return;
    int us = s_kd_us;
#if defined(__GNUC__)
    if (g_ps3_lab) { const int lab = g_ps3_lab[10 /* PS3_LAB_KICKDELAY_US */]; if (lab >= 0) us = lab; }
    if (us > 0 && &g_ps3_liveab_ev) __atomic_add_fetch(&g_ps3_liveab_ev, 1, __ATOMIC_RELAXED);
#endif
    if (us > 0) ps3_dbg_wait_ns((uint64_t)us * 1000ull, s_kd_spin);
#endif
}

#ifdef SZ1_DIAG
/* ---- (sz1) PS3_FTRACE timeline of the runner (diag build only, -DSZ1_DIAG; main1's kinds 20-21 + the kicks):
 *   20 JOB_WAIT  a waiter's wait (wait_until / the polls of one token test merged): who = PPU thread id,
 *                a = hook (0 token, 1 array, 2 arena, 3 arena's drain part, 4 token test) | slot << 4 | barrier-blocked
 *                << 5 | needed jobs queued << 8 | needed jobs running << 16 | needed entries not yet claimed << 24
 *                (each capped at 255, at the wait's start), b = the manager's module | target index << 8
 *   21 JOB_RUN   one job run: who = PPU thread id of a waiter that ran it, or 1000 + pool thread index,
 *                a = the job's module | source << 8 (0 pool, 1 wait help, 2 token-test help, 3 world-tick help)
 *                | queue latency (claim -> start, us, capped 65535) << 16, b = index | slot << 15 | manager module << 16
 *   24 JOB_KICK  instant: a claim queued jobs: who = as 21 (PPU tid or 1000 + pool index), a = manager module | jobs
 *                queued (capped 4095) << 8 | slot << 20 | stopped at a barrier << 21 | source << 24 (0 flush hook,
 *                1 wait, 2 token test, 3 a job's completion, 4 a cell opened, 5 heal, 6 other), b = first index | last
 *                index << 16
 *   25 POOL_SLEEP a pool thread asleep on the ready ring's condition variable (after its 3000-PAUSE spin):
 *                who = 1000 + pool index */
enum { FT_JOB_WAIT = 20, FT_JOB_RUN = 21, FT_JOB_KICK = 24, FT_POOL_SLEEP = 25 };
static SPU_THREAD_LOCAL uint32_t t_ft_who = 0xFFFFFFFFu, t_ft_src, t_ft_hook, t_ft_csrc = 6;
static inline int ft_kind_on(int k) { return __builtin_expect(PS3_FT_ON(), 0) && ((g_ps3_ft.kinds >> k) & 1u); }
#endif

static void cfg_init(void)
{
    const char* e = getenv("PS3_NATIVE_JOBS");
    if (!e || !*e) e = "1";            /* the default: every manager to the runner (PS3_NATIVE_JOBS=0 = SPURS) */
    if (strcmp(e, "0") != 0) {
        s_on = 1;
        if (!strcmp(e, "1") || !strcmp(e, "all")) s_all = 1;
        else for (const char* p = e; *p; ) {
            char* q; const long m = strtol(p, &q, 10);
            if (q == p) { p++; continue; }
            if (m >= 200 && m < 256) s_mod_on[m] = 1;
            p = q;
        }
    }
    s_threads = env_int("PS3_NATIVE_JOBS_THREADS", 0);
    /* physical cores - 2 (main, RSX), at most 8: on the i5-13600K (14 cores, 6 of them P-cores) 12 threads
     * burned 7.2 cores for the frame rate 8 threads gave with 5.7 and 6 with 4.5 (more E-core and SMT
     * sharing per job); 8 was the fastest of 6/8/12 in the city */
    if (s_threads <= 0) { s_threads = ps3_host_cores() - 2; if (s_threads > 8) s_threads = 8; }
    if (s_threads < 2) s_threads = 2;
    if (s_threads > 32) s_threads = 32;
    s_wait = env_int("PS3_NATIVE_JOBS_WAIT", 1);
    s_stats = env_int("PS3_NATIVE_JOBS_STATS", 0);
    s_stats_sec = s_stats > 1 ? (s_stats > 60 ? 60 : s_stats) : 10;
    s_help = env_int("PS3_NATIVE_JOBS_HELP", 1);
    s_sticky = env_int("PS3_NATIVE_JOBS_STICKY", 1);   /* 0 = waiters never run jobs, 1 = only jobs they wait for, 2 = any */
    s_log = env_int("PS3_NATIVE_JOBS_LOG", 0);
    s_waitstat = env_int("PS3_NATIVE_JOBS_WAITSTAT", 0);
    s_help_peek = env_int("PS3_NATIVE_JOBS_HELP_PEEK", 1);
    s_heal = env_int("PS3_NATIVE_JOBS_HEAL", 1);
    s_nodetect = env_int("PS3_NATIVE_JOBS_NODETECT", 0);
    s_entry_atomic = env_int("PS3_NATIVE_JOBS_ENTRY_ATOMIC", 1);
    s_prio = env_int("PS3_NATIVE_JOBS_PRIO", 0);
    { const int a = env_int("PS3_NATIVE_JOBS_PRIO_AGE_US", 8000); s_prio_age_ns = a > 0 ? (uint64_t)a * 1000u : 0; }
    { const int a = env_int("PS3_NATIVE_JOBS_PRIO_LONG_US", 250); s_prio_long_ns = a > 0 ? (uint64_t)a * 1000u : 0; }
    {   const char* p = getenv("PS3_NATIVE_JOBS_PRIO_LOW");
        if (!p || !*p) p = "221";      /* mode 2: Edge's manager (its first job is module 221; its jobs are 223) */
        while (*p) { char* q; const long v = strtol(p, &q, 10); if (q == p) { p++; continue; } if (v >= 0 && v < 256) s_prio_lowmod[v] = 1; p = q; }
    }
    jd_cfg();                         /* (ft1) PS3_JOBDELAY */
    kd_cfg();                         /* (sz1) PS3_KICKDELAY */
}

/* ---- managers ------------------------------------------------------------------------------- */
#define MAX_MGRS 256
#define SLOT_MAX 2048                  /* entries per array (the game's arrays hold a few hundred) */
#define MQ_CAP   2048                  /* queued jobs per manager */

typedef struct qjob { uint32_t slot, index, hi, lo; int module; uint64_t t_push; } qjob;

typedef struct slot_state {
    uint32_t seq;                      /* the array's sequence byte this state belongs to (0x100 = none) */
    uint32_t claimed;                  /* entries [0, claimed) claimed */
    uint32_t k;                        /* entries [0, k) finished and published */
    uint8_t  done[SLOT_MAX];
} slot_state;

typedef struct mgr_state {
    uint32_t ea;
    int      owned;
    int      module;                   /* of its first job */
    uint32_t wid, spurs;
    SRWLOCK  lock;                     /* claims, completion, the queue */
    uint32_t active;                   /* the array claims come from (mirrors u32[mgr+8]) */
    uint32_t base[2];                  /* the arrays' bases as last seen: a change = re-initialized in place */
    uint32_t ver;                      /* u32[mgr+0xC] as this runner left it (only a marker claim and the game's
                                          manager init write it: another value = re-initialized in place) */
    uint64_t idle_since;               /* GetTickCount64 of the first token test that found work left and nothing
                                          queued or running (0 = none): the polled waits' stall clock */
    uint32_t blocked_cell;             /* the barrier cell the claim waits on (0 = none) */
    uint64_t blocked_since;            /* GetTickCount64 when the claim first stopped at it */
    slot_state s[2];
    qjob     q[MQ_CAP];
    uint32_t qh, qt;
    volatile long running;             /* jobs queued or running */
    volatile int main_flush;           /* (s1) its last flush came from the main PPU thread (PS3_NATIVE_JOBS_PRIO's class) */
    volatile uint64_t job_ns;          /* (s1) the mean run time of its jobs (measured while PRIO 1 / 4 needs it) */
    volatile uint64_t job_sum, job_cnt;
} mgr_state;

static mgr_state* s_mgr[MAX_MGRS];
static volatile long s_nmgr;
static SRWLOCK s_mgr_lock = SRWLOCK_INIT;

static mgr_state* volatile s_mgr_hash[1024];  /* by (ea >> 7): the hot hooks find their manager in one load */
static mgr_state* mgr_find(uint32_t ea)
{
    mgr_state* h = s_mgr_hash[(ea >> 7) & 1023];
    if (h && h->ea == ea) return h;
    const long n = __atomic_load_n(&s_nmgr, __ATOMIC_ACQUIRE);
    for (long i = 0; i < n; i++) if (s_mgr[i]->ea == ea) return s_mgr[i];
    return NULL;
}

/* the module of a job: its descriptor's code buffer (UseBuffer of set 0 with load), by its signature */
static uint32_t s_img_ea[64]; static int s_img_mod[64]; static volatile long s_nimg;
static SRWLOCK s_img_lock = SRWLOCK_INIT;
static int module_of_desc(uint32_t desc, uint32_t len)
{
    for (uint32_t o = 0; o + 8 <= len; o += 8) {
        const uint32_t F = G32(desc + o), D = G32(desc + o + 4);
        const uint32_t cmd = (F >> 9) & 7;
        if (cmd == 5) break;
        if (cmd != 2 || ((F >> 5) & 15) != 0 || !(F & 0x8000u)) continue;
        const uint32_t ea = D & ~15u;
        const long n = __atomic_load_n(&s_nimg, __ATOMIC_ACQUIRE);
        for (long i = 0; i < n; i++) if (s_img_ea[i] == ea) return s_img_mod[i];
        const int m = spu_overlay_match_sig(vm_base + ea);
        AcquireSRWLockExclusive(&s_img_lock);      /* not s_mgr_lock: mgr_get holds that one when it asks */
        if (s_nimg < 64) { s_img_ea[s_nimg] = ea; s_img_mod[s_nimg] = m; __atomic_store_n(&s_nimg, s_nimg + 1, __ATOMIC_RELEASE); }
        ReleaseSRWLockExclusive(&s_img_lock);
        return m;
    }
    return 0;
}

static uint32_t arr_hdr(uint32_t mgr, uint32_t s) { return mgr + MGR_ARR0 + MGR_ARR_STRIDE * s; }

static mgr_state* mgr_get(uint32_t ea)
{
    mgr_state* m = mgr_find(ea);
    if (m) return m;
    AcquireSRWLockExclusive(&s_mgr_lock);
    m = mgr_find(ea);
    if (!m && s_nmgr < MAX_MGRS) {
        m = (mgr_state*)calloc(1, sizeof *m);
        m->ea = ea;
        m->wid = G32(ea + MGR_WID);
        m->spurs = G32(ea + MGR_SPURS);
        InitializeSRWLock(&m->lock);
        m->active = G32(ea + MGR_CTRL_SLOT) & 1;
        m->ver = G32(ea + MGR_CTRL_VER);
        m->s[0].seq = m->s[1].seq = 0x100;
        m->base[0] = G32(arr_hdr(ea, 0) + ARR_BASE);
        m->base[1] = G32(arr_hdr(ea, 1) + ARR_BASE);
        /* ownership: decided once, here, at the manager's first flush */
        const uint32_t h = arr_hdr(ea, m->active);
        const uint32_t base = G32(h + ARR_BASE), widx = G32(h + ARR_WIDX);
        for (uint32_t i = 0; i < widx && i < 64 && !m->module; i++) {
            uint32_t hi, lo; ent_read(base, i, &hi, &lo);
            if ((hi & 0xFFFF) == 1) m->module = module_of_desc(lo, (hi >> 16) & 511);
        }
        m->owned = s_all || (m->module >= 200 && m->module < 256 && s_mod_on[m->module]);
        s_mgr[s_nmgr] = m;
        __atomic_store_n(&s_nmgr, s_nmgr + 1, __ATOMIC_RELEASE);
        if (!s_mgr_hash[(ea >> 7) & 1023]) __atomic_store_n(&s_mgr_hash[(ea >> 7) & 1023], m, __ATOMIC_RELEASE);
        if (s_log)
            fprintf(stderr, "[jobs] manager %08X (wid %u, first job module %d): %s\n", ea, m->wid, m->module,
                    m->owned ? "native runner" : "SPURS");
    }
    ReleaseSRWLockExclusive(&s_mgr_lock);
    return m;
}

/* ---- the ready ring: one ticket (the manager) per queued job ---------------------------------------
 * A claim adds its tickets under one lock and wakes ONE sleeping thread, and only when no thread is
 * spinning (a spinner takes the first ticket itself); a thread that takes a ticket and sees more wakes the
 * next sleeper. The producer (usually the main thread, at a flush) so pays at most one wake per claim: one
 * wake per job cost it ~8 alert syscalls per flush, about a millisecond a frame in the city. A ticket whose
 * job a waiter or a sticky thread already ran is stale: the thread that pops it finds the queue empty.
 *
 * (deck, s1) Priority classes, PS3_NATIVE_JOBS_PRIO (default 0: everything in ring 0 = one FIFO, as before). The
 * street frame's critical path is the main PPU thread: it kicks the anim and render streams one flush at a time
 * and waits for the jobs it kicked, while the Edge kicker thread queues Edge's ~15 one-millisecond jobs at the
 * frame start. In one FIFO the anim jobs the main thread kicks 1-4 ms into the frame queued behind all of them
 * (mean 2.2 ms) and the main thread then waited ~1.5 ms a frame (work/bench/NOTES.md, "sizing (agent sz1)").
 * With PRIO = 1 a manager is in the low class (its tickets go to ring 1) when BOTH: its last flush came from a
 * thread other than the main PPU thread (guest thread id 1), and its jobs are long (the mean of all its jobs so far
 * is at least PS3_NATIVE_JOBS_PRIO_LONG_US, default 250 us); everything else is high (ring 0). On the street that is
 * Edge (221, jobs ~640 us, flushed by the Edge kicker) alone. Why both: a job that has started is never interrupted, so a long
 * job of another thread delays the main thread's next job by up to its whole length, a short one by little; and
 * short jobs of other threads can be on another thread's critical path -- the SPU light jobs (219, ~14 us, flushed
 * by the light kicker) feed the RSX thread, which waits for their label: with them in the low class too (mode 5)
 * the RSX thread was 0.5 ms a frame slower and fps 1.9 % lower than with Edge alone (NOTES.md "job priority (agent
 * s1)"). A pool thread takes ring 0 first; the order inside a class stays FIFO, and the sticky pick only stays on a
 * low manager while ring 0 is empty. No starvation: a low ticket older than PS3_NATIVE_JOBS_PRIO_AGE_US goes first
 * anyway (it is also bounded by the game: the main thread stops kicking when it waits for Edge's kicker).
 * PS3_LIVEAB's PS3_NATIVE_JOBS_PRIO flips the mode while the game runs (a flip only changes where new tickets go:
 * both rings are always drained). Bench modes (the alternatives measured, kept for measurement): 2 = the low class
 * by module (PS3_NATIVE_JOBS_PRIO_LOW, default "221" = Edge), 3 = no classes but the manager the main thread is
 * waiting on right now goes first, 4 = 1 + 3, 5 = by the flushing thread alone (every other thread's manager low). */
#define RING_CAP (1u << 16)
static mgr_state* s_ready[2][RING_CAP];
static uint64_t s_ready_t[RING_CAP];          /* ring 1: when each ticket was added (the aging) */
static volatile uint32_t s_rh[2], s_rt[2];
static SRWLOCK s_rlock = SRWLOCK_INIT;
static CONDITION_VARIABLE s_rcv = CONDITION_VARIABLE_INIT;
static volatile long s_rsleepers, s_rspinners;
static uint64_t now_ns(void);
static volatile uint64_t s_prio_low_n, s_prio_aged_n, s_prio_wait_max, s_prio_yield_n, s_prio_await_n;

static inline int prio_mode(void)
{
    int v = s_prio;
#if defined(__GNUC__) && defined(__linux__)
    if (g_ps3_lab) { const int lab = g_ps3_lab[13 /* PS3_LAB_JOBPRIO */]; if (lab >= 0) v = lab; }
#endif
    return v;
}
/* the ring of m's tickets: 1 = the low class */
static inline int prio_ring(const mgr_state* m, int mode)
{
    if (mode == 1 || mode == 4) return !m->main_flush && m->job_ns >= s_prio_long_ns;
    if (mode == 2) return s_prio_lowmod[m->module & 255];
    if (mode == 5) return !m->main_flush;
    return 0;
}
static inline int ready_empty(void)
{
    return __atomic_load_n(&s_rh[0], __ATOMIC_ACQUIRE) == __atomic_load_n(&s_rt[0], __ATOMIC_ACQUIRE)
        && __atomic_load_n(&s_rh[1], __ATOMIC_ACQUIRE) == __atomic_load_n(&s_rt[1], __ATOMIC_ACQUIRE);
}
/* ring 1's oldest ticket waited longer than the age limit (no lock: a slot is rewritten only after the ring wraps) */
static int prio_low_aged(void)
{
    const uint32_t h = __atomic_load_n(&s_rh[1], __ATOMIC_ACQUIRE);
    if (!s_prio_age_ns || h == __atomic_load_n(&s_rt[1], __ATOMIC_ACQUIRE)) return 0;
    return now_ns() - s_ready_t[h % RING_CAP] >= s_prio_age_ns;
}

static void ready_add_n(mgr_state* m, uint32_t n)   /* caller holds m->lock: n tickets for jobs just queued */
{
    if (!n) return;
    const int r = prio_ring(m, prio_mode());
    const uint64_t t = r ? now_ns() : 0;
    AcquireSRWLockExclusive(&s_rlock);
    if (s_rt[r] - s_rh[r] + n > RING_CAP) { fprintf(stderr, "[jobs] FATAL: ready ring full\n"); fflush(stderr); abort(); }
    for (uint32_t i = 0; i < n; i++) s_ready[r][(s_rt[r] + i) % RING_CAP] = m;
    if (r) for (uint32_t i = 0; i < n; i++) s_ready_t[(s_rt[1] + i) % RING_CAP] = t;
    __atomic_store_n(&s_rt[r], s_rt[r] + n, __ATOMIC_RELEASE);
    const long sl = s_rsleepers;
    ReleaseSRWLockExclusive(&s_rlock);
    if (sl && !__atomic_load_n(&s_rspinners, __ATOMIC_ACQUIRE)) WakeConditionVariable(&s_rcv);
}
/* (s1) a ticket of ring 1 taken (caller holds s_rlock): the longest wait, and whether the age limit chose it */
static __attribute__((noinline)) void prio_took_low(uint64_t t_add, int aged)
{
    const uint64_t w = now_ns() - t_add;
    s_prio_low_n++;
    if (aged) s_prio_aged_n++;
    if (w > s_prio_wait_max) s_prio_wait_max = w;
}
static mgr_state* ready_pop(void)
{
    __atomic_add_fetch(&s_rspinners, 1, __ATOMIC_ACQ_REL);
    for (int spin = 0; spin < 3000 && ready_empty(); spin++)
        CPU_PAUSE();                       /* a burst's next job usually comes within microseconds */
    AcquireSRWLockExclusive(&s_rlock);
    __atomic_sub_fetch(&s_rspinners, 1, __ATOMIC_ACQ_REL);
    while (s_rh[0] == s_rt[0] && s_rh[1] == s_rt[1]) {
        s_rsleepers++;
#ifdef SZ1_DIAG
        const uint64_t fts = ft_kind_on(FT_POOL_SLEEP) ? ps3_ft_now() : 0;
#endif
        SleepConditionVariableSRW(&s_rcv, &s_rlock, INFINITE, 0);
#ifdef SZ1_DIAG
        if (fts) ps3_ft_span(FT_POOL_SLEEP, t_ft_who, 0, 0, fts, ps3_ft_now());
#endif
        s_rsleepers--;
    }
    /* ring 0 first; ring 1 when ring 0 is empty or its oldest ticket is past the age limit */
    int r = s_rh[0] == s_rt[0], aged = 0;
    if (!r && s_rh[1] != s_rt[1] && prio_low_aged()) r = aged = 1;
    mgr_state* m = s_ready[r][s_rh[r] % RING_CAP];
    if (r) prio_took_low(s_ready_t[s_rh[1] % RING_CAP], aged);
    __atomic_store_n(&s_rh[r], s_rh[r] + 1, __ATOMIC_RELEASE);
    const int more = (s_rh[0] != s_rt[0] || s_rh[1] != s_rt[1]) && s_rsleepers;
    ReleaseSRWLockExclusive(&s_rlock);
    if (more) WakeConditionVariable(&s_rcv);   /* the chain: the next sleeper for the next ticket */
    return m;
}

static void mq_push_locked(mgr_state* m, const qjob* j)   /* the claim adds the tickets (ready_add_n) */
{
    if (m->qt - m->qh >= MQ_CAP) { fprintf(stderr, "[jobs] FATAL: queue of %08X full\n", m->ea); fflush(stderr); abort(); }
    m->q[m->qt++ % MQ_CAP] = *j;
}
/* take a job of m (caller holds m->lock); when `relist`, m goes back to the ready ring if it has more */
static int mq_pop_locked(mgr_state* m, qjob* out)
{
    if (m->qh == m->qt) return 0;
    *out = m->q[m->qh++ % MQ_CAP];
    return 1;
}

/* the SPU numbers a job reads at API+0 (only Edge 223 does): 0..5, one per running Edge job */
static volatile long s_spu_tokens = 0x3F;
static uint32_t token_take(void)
{
    for (;;) {
        long t = __atomic_load_n(&s_spu_tokens, __ATOMIC_ACQUIRE);
        if (t) {
            const uint32_t b = (uint32_t)__builtin_ctz((unsigned)t);
            if (__atomic_compare_exchange_n(&s_spu_tokens, &t, t & ~(1L << b), 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
                return b;
        } else SwitchToThread();
    }
}
static void token_give(uint32_t b) { __atomic_fetch_or(&s_spu_tokens, 1L << b, __ATOMIC_ACQ_REL); }

static volatile uint64_t s_mod_jobs[256], s_mod_ns[256], s_busy_ns, s_jobs_total, s_help_jobs, s_help_ns, s_wait_ns, s_waits, s_test_help;
static volatile uint64_t s_lat_ns, s_lat_n, s_lat_b[4];
enum { W_TYPE, W_WAIT, W_BARRIER, W_CELL, W_RESET, W_REINIT, W_HEAL, W_N };
static const char* const s_warn_name[W_N] = { "unknown entry type", "stalled wait", "stalled barrier",
                                              "cell of no known manager", "array reset with work left",
                                              "manager re-initialized", "stall repaired" };
static volatile long s_warn_n[W_N];
/* 1 = print this one: the first 8 of a kind, then every 1000th */
static int warn_take(int kind)
{
    const long n = __atomic_add_fetch(&s_warn_n[kind], 1, __ATOMIC_RELAXED);
    return n <= 8 || n % 1000 == 0;
}   /* claim -> start: sum, count, <20 us / <100 us / <1 ms / more */

static uint64_t now_ns(void)
{
    static double s_scale;
    LARGE_INTEGER c;
    if (!s_scale) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); s_scale = 1e9 / (double)f.QuadPart; }
    QueryPerformanceCounter(&c);
    return (uint64_t)((double)c.QuadPart * s_scale);
}

/* ---- publishing --------------------------------------------------------------------------------- */
typedef struct pub_arg { uint32_t quad_off, k; int marker; uint32_t marker_slot; } pub_arg;
static void put32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static uint32_t get32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static void pub_fn(uint8_t* line, void* a)
{
    const pub_arg* p = (const pub_arg*)a;
    if (p->marker) {                   /* the claim of a marker: active array, table version */
        put32(line + MGR_CTRL_SLOT, p->marker_slot);
        put32(line + MGR_CTRL_VER, get32(line + MGR_CTRL_VER) - 1);
        return;
    }
    uint8_t* q = line + p->quad_off;
    const uint32_t h0 = ((uint32_t)q[0] << 8) | q[1];
    if (p->k > h0) { q[0] = (uint8_t)(p->k >> 8); q[1] = (uint8_t)p->k; }
    q[2] = (uint8_t)(p->k >> 8); q[3] = (uint8_t)p->k;
}
static void publish_k(mgr_state* m, uint32_t s, uint32_t k)
{
    pub_arg a = { MGR_QUAD + 16 * s, k, 0, 0 };
    __atomic_thread_fence(__ATOMIC_RELEASE);   /* the jobs' outputs before the word */
    wws_line_update(m->ea, pub_fn, &a);
}
static void publish_marker(mgr_state* m, uint32_t slot)
{
    pub_arg a = { 0, 0, 1, slot };
    wws_line_update(m->ea, pub_fn, &a);
    m->ver = G32(m->ea + MGR_CTRL_VER);     /* caller holds m->lock */
}

/* entries [0, k) done -> publish (caller holds m->lock) */
static void advance_locked(mgr_state* m, uint32_t s)
{
    slot_state* ss = &m->s[s];
    uint32_t k = ss->k;
    while (k < ss->claimed && ss->done[k]) k++;
    if (k != ss->k) { ss->k = k; publish_k(m, s, k); }
}

/* a slot whose sequence byte changed was reset by the producer (0x38AE0C). So was one whose finished-prefix
 * word (quad +2) is not the value this runner published: only the runner and the game's slot reset 0x54C6D0
 * (the swap, the manager init) write it, and a manager created again at the same address can come back with
 * the same sequence byte. Only for the array the claim reads: the other one may be inside a swap. */
static int slot_check_locked(mgr_state* m, uint32_t s, int force)
{
    const uint32_t seq = G8(arr_hdr(m->ea, s) + ARR_SEQ);
    slot_state* ss = &m->s[s];
    if (ss->seq == seq && G32(arr_hdr(m->ea, s) + ARR_WIDX) >= ss->claimed
        && ((s_nodetect && !force) || G16(m->ea + MGR_QUAD + 16 * s + 2) == ss->k)) return 0;
    if (ss->seq != 0x100 && ss->k != ss->claimed && warn_take(W_RESET))
        fprintf(stderr, "[jobs] WARN #%ld %s: manager %08X array %u reset (seq %02X -> %02X) with %u of %u claimed "
                "entries unfinished\n", s_warn_n[W_RESET], s_warn_name[W_RESET], m->ea, s, ss->seq & 0xFF, seq,
                ss->claimed - ss->k, ss->claimed);
    ss->seq = seq;
    ss->claimed = 0;
    ss->k = 0;
    memset(ss->done, 0, sizeof ss->done);
    {   /* The game's reset leaves the word at 0. Should it ever not be: the entries below it are finished for
         * the game and are not run again, and the check above holds from here on (no reset per claim). */
        uint32_t w = G16(m->ea + MGR_QUAD + 16 * s + 2);
        const uint32_t widx = G32(arr_hdr(m->ea, s) + ARR_WIDX);
        if (w > widx) w = widx;
        if (w > SLOT_MAX) w = SLOT_MAX;
        if (w && !(s_nodetect && !force)) { memset(ss->done, 1, w); ss->claimed = ss->k = w; }
    }
    return 1;
}

/* A manager re-initialized in place (0x38B10C again at the same address: a checkpoint / game-state change
 * re-creates 0xB01E80's manager with a new SPURS workload and fresh arrays, whose sequence bytes may equal the
 * old ones). The b1-roam hang: the old claim count stayed above the new write index, nothing was claimed and
 * the next wait never returned. Seen by the workload id or an array base changing; everything per instance
 * starts over (the game waited for the old instance's jobs before it destroyed it).
 *
 * The new instance can get the SAME workload id and the SAME two array addresses (the allocator hands the
 * blocks just freed back in the same order): the hang of "Powering Up Flood Town". The old instance had
 * swapped to array 1, the new one starts in array 0 (the init writes u32[mgr+8] = 0), the runner kept
 * claiming from array 1 and no job of the new instance ever ran. So also: the two control words only a
 * marker claim of this runner and the game's manager init write, the active array u32[mgr+8] and the table
 * version u32[mgr+0xC] (the init decrements it), must be what the runner left there. */
static int reinit_check_locked(mgr_state* m, int force)
{
    const uint32_t wid = G32(m->ea + MGR_WID);
    const uint32_t b0 = G32(arr_hdr(m->ea, 0) + ARR_BASE), b1 = G32(arr_hdr(m->ea, 1) + ARR_BASE);
    const uint32_t act = G32(m->ea + MGR_CTRL_SLOT) & 1, ver = G32(m->ea + MGR_CTRL_VER);
    if (wid == m->wid && b0 == m->base[0] && b1 == m->base[1]) {
        if ((s_nodetect && !force) || (act == m->active && ver == m->ver)) return 0;
        /* the game waits for every job of an instance before it destroys it, and a job leaves `running` under
         * this lock: with a job queued or running this is no new instance, and nothing is touched */
        if (m->qh != m->qt || __atomic_load_n(&m->running, __ATOMIC_ACQUIRE)) return 0;
    }
    if (warn_take(W_REINIT))
        fprintf(stderr, "[jobs] WARN #%ld %s: manager %08X wid %u -> %u, arrays %08X/%08X -> %08X/%08X, active %u -> %u,"
                " version %08X -> %08X; old instance: queued %u, running %ld, claimed %u/%u, prefix %u/%u\n",
                s_warn_n[W_REINIT], s_warn_name[W_REINIT],
                m->ea, m->wid, wid, m->base[0], m->base[1], b0, b1, m->active, act, m->ver, ver, m->qt - m->qh,
                m->running, m->s[0].claimed, m->s[1].claimed, m->s[0].k, m->s[1].k);
    m->wid = wid;
    m->spurs = G32(m->ea + MGR_SPURS);
    m->base[0] = b0; m->base[1] = b1;
    m->active = act;
    m->ver = ver;
    m->blocked_cell = 0; m->blocked_since = 0;
    for (int s = 0; s < 2; s++) {
        m->s[s].seq = 0x100; m->s[s].claimed = 0; m->s[s].k = 0;
        memset(m->s[s].done, 0, sizeof m->s[s].done);
    }
    return 1;
}

/* claim what can be claimed (caller holds m->lock) */
static void claim_locked(mgr_state* m)
{
    reinit_check_locked(m, 0);
    uint32_t pushed = 0;
    for (int guard = 0; guard < 4; guard++) {
        const uint32_t s = m->active;
        slot_check_locked(m, s, 0);
        slot_state* ss = &m->s[s];
        const uint32_t h = arr_hdr(m->ea, s);
        const uint32_t base = G32(h + ARR_BASE);
        const uint32_t widx = G32(h + ARR_WIDX);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        int switched = 0;
        while (ss->claimed < widx) {
            const uint32_t i = ss->claimed;
            if (i >= SLOT_MAX) { fprintf(stderr, "[jobs] FATAL: array of %08X longer than %u\n", m->ea, SLOT_MAX); fflush(stderr); abort(); }
            uint32_t hi, lo; ent_read(base, i, &hi, &lo);   /* (dm1) PS3_NATIVE_JOBS_ENTRY_ATOMIC */
            const uint32_t type = hi & 0xFFFF;
            if (type == 0) break;                      /* not visible yet */
            if (type == 2) {                           /* barrier */
                if (G16(lo) != 0) {
                    if (m->blocked_cell != lo) m->blocked_since = GetTickCount64();
                    m->blocked_cell = lo;
                    break;
                }
                m->blocked_cell = 0; m->blocked_since = 0;
                ss->done[i] = 1; ss->claimed++;
                continue;
            }
            if (type == 4) {                           /* marker: the claim moves to array `lo` */
                ss->done[i] = 1; ss->claimed++;
                publish_marker(m, lo & 1);
                m->active = lo & 1;
                switched = 1;
                break;
            }
            if (type > 4 && warn_take(W_TYPE))
                fprintf(stderr, "[jobs] WARN #%ld %s: manager %08X array %u entry %u = %08X:%08X (claimed as type 3)\n",
                        s_warn_n[W_TYPE], s_warn_name[W_TYPE], m->ea, s, i, hi, lo);
            if (type == 1) {
#ifdef SZ1_DIAG
                qjob j = { s, i, hi, lo, module_of_desc(lo, (hi >> 16) & 511), now_ns() };
#else
                qjob j = { s, i, hi, lo, module_of_desc(lo, (hi >> 16) & 511), s_stats ? now_ns() : 0 };
#endif
                __atomic_add_fetch(&m->running, 1, __ATOMIC_ACQ_REL);
                mq_push_locked(m, &j);
                pushed++;
            } else {
                ss->done[i] = 1;                       /* type 3: claimed, nothing else */
            }
            ss->claimed++;
        }
        advance_locked(m, s);
        if (!switched) break;
    }
#ifdef SZ1_DIAG
    if (pushed && ft_kind_on(FT_JOB_KICK)) {
        const qjob* f = &m->q[(m->qt - pushed) % MQ_CAP]; const qjob* l = &m->q[(m->qt - 1) % MQ_CAP];
        const uint64_t now = ps3_ft_now();
        ps3_ft_span(FT_JOB_KICK, t_ft_who, (uint32_t)(m->module & 255) | ((pushed > 4095 ? 4095u : pushed) << 8) |
                    ((l->slot & 1) << 20) | ((m->blocked_cell != 0) << 21) | ((t_ft_csrc & 7) << 24),
                    (f->index & 0xFFFF) | ((l->index & 0xFFFF) << 16), now, now);
    }
#endif
    ready_add_n(m, pushed);
}
static void claim(mgr_state* m)
{
    AcquireSRWLockExclusive(&m->lock);
    claim_locked(m);
    ReleaseSRWLockExclusive(&m->lock);
}

/* a dependency cell reached 0: barriers waiting on it may pass */
static void cell_opened(uint32_t cell, mgr_state* from)
{
    int owner_owned = 0, any = 0;
    const long n = __atomic_load_n(&s_nmgr, __ATOMIC_ACQUIRE);
    for (long i = 0; i < n; i++) {
        mgr_state* m = s_mgr[i];
        if (cell >= m->ea + MGR_CELLS && cell < m->ea + MGR_CELLS + 16) { any = 1; owner_owned = m->owned; }
#ifdef SZ1_DIAG
        if (m->owned && m->blocked_cell == cell) { const uint32_t o = t_ft_csrc; t_ft_csrc = 4; claim(m); t_ft_csrc = o; }
#else
        if (m->owned && m->blocked_cell == cell) claim(m);
#endif
    }
    if (!owner_owned) {
        /* the cell belongs to a manager SPURS runs: wake its workload as the policy module did */
        const uint32_t wid = G8(cell + 2), count = G8(cell + 3);
        if (count && wid < 16 && from && from->spurs) {
            __atomic_store_n(vm_base + from->spurs + wid, (uint8_t)count, __ATOMIC_SEQ_CST);
            spurs_kernel_notify(from->spurs);
        }
        if (!any && warn_take(W_CELL))
            fprintf(stderr, "[jobs] WARN #%ld %s: cell %08X reached 0 (wid byte %02X, wake %02X); from manager %08X\n",
                    s_warn_n[W_CELL], s_warn_name[W_CELL], cell, G8(cell + 2), G8(cell + 3), from ? from->ea : 0);
    }
}

/* ---- running a job ----------------------------------------------------------------------------- */
/* (s1) PRIO 1 / 4: a job's run time for its manager's mean (m->job_ns = all its measured jobs' time / their number),
 * taken only for managers another thread flushes (the class needs it only there: on the street ~30 jobs a frame); calls,
 * no branch in run_one. The mean over the manager's whole life, not a running one: Edge's single jobs range from tens of
 * us to ms, and a running mean (1/8 per job, binary s1b) hovered around the 250 us limit, so Edge's class flapped. */
static __attribute__((noinline)) uint64_t prio_job_t0(const mgr_state* m)
{
    const int mode = prio_mode();
    return ((mode == 1 || mode == 4) && !m->main_flush) ? now_ns() : 0;
}
static __attribute__((noinline)) void prio_job_t1(mgr_state* m, uint64_t t0)
{
    if (!t0) return;
    const uint64_t d = now_ns() - t0;
    const uint64_t sum = __atomic_add_fetch(&m->job_sum, d, __ATOMIC_RELAXED), n = __atomic_add_fetch(&m->job_cnt, 1, __ATOMIC_RELAXED);
    m->job_ns = sum / n;                             /* (two counters updated apart: a mean, near enough) */
}
static void run_one(wws_worker* w, uint32_t own_spu, mgr_state* m, const qjob* q)
{
    const uint32_t base = G32(arr_hdr(m->ea, q->slot) + ARR_BASE);
    const uint32_t pair = base + 8 * (q->index ^ 1);
    wws_job j = { m->ea, q->slot, q->index, q->hi, q->lo, G32(pair), G32(pair + 4), m->wid, m->spurs };
    uint32_t tok = 0xFF;
    if (q->module == 223) { tok = token_take(); wws_worker_set_spu_num(w, tok); }
    else wws_worker_set_spu_num(w, own_spu);
#ifdef SZ1_DIAG
    const int ft = ft_kind_on(FT_JOB_RUN);
    const uint64_t ft0 = ft ? ps3_ft_now() : 0;
    const uint64_t ftl = ft && q->t_push ? (now_ns() - q->t_push) / 1000u : 0;
#endif
    const uint64_t t0 = s_stats ? now_ns() : 0;
    if (s_stats && q->t_push) {
        const uint64_t l = t0 - q->t_push;
        __atomic_add_fetch(&s_lat_ns, l, __ATOMIC_RELAXED); __atomic_add_fetch(&s_lat_n, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&s_lat_b[l < 20000 ? 0 : l < 100000 ? 1 : l < 1000000 ? 2 : 3], 1, __ATOMIC_RELAXED);
    }
    wws_result r;
    /* Track B2: a native job module (wws_njob.c, PS3_NATIVE_CULL) instead of the lifted job; 0 = declined */
    const uint64_t tp = prio_job_t0(m);   /* (s1) PS3_NATIVE_JOBS_PRIO 1: the job's length (a call) */
#ifdef DM1_DIAG
    const int dm1_prev = t_dm1_mod; t_dm1_mod = (int)(q->module & 255);
#endif
#ifdef CP1_DIAG
    { extern void cp1_job_begin(int); cp1_job_begin((int)(q->module & 255)); }
#endif
    const int nat = wws_njob_try(w, &j, q->module, &r);
    if (!nat) wws_native_run(w, &j, &r);
#ifdef CP1_DIAG
    { extern void cp1_job_end(void); cp1_job_end(); }
#endif
#ifdef DM1_DIAG
    t_dm1_mod = dm1_prev;
#endif
    jd_after(r.module);               /* (ft1) PS3_JOBDELAY (a call, no branch here: run_one keeps its PGO profile) */
    prio_job_t1(m, tp);
    if (tok != 0xFF) token_give(tok);
#ifdef SZ1_DIAG
    if (ft) ps3_ft_span(FT_JOB_RUN, t_ft_who, (uint32_t)(q->module & 255) | ((t_ft_src & 15) << 8) | ((ftl > 65535 ? 65535u : (uint32_t)ftl) << 16),
                        (q->index & 0x7FFF) | ((q->slot & 1) << 15) | ((uint32_t)(m->module & 255) << 16), ft0, ps3_ft_now());
#endif
    if (s_stats) {
        const uint64_t d = now_ns() - t0;
        __atomic_add_fetch(&s_busy_ns, d, __ATOMIC_RELAXED);
        __atomic_add_fetch(&s_mod_ns[r.module & 255], d, __ATOMIC_RELAXED);
    }
    if (!r.ok) {
        fprintf(stderr, "[jobs] FATAL: job %08X:%u #%u (desc %08X, module %d) not run: %s\n",
                m->ea, q->slot, q->index, q->lo, r.module, r.why ? r.why : "?");
        fflush(stderr);
        abort();
    }
    __atomic_add_fetch(&s_mod_jobs[r.module & 255], 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_jobs_total, 1, __ATOMIC_RELAXED);
    /* completion: the prefix, then the dependency cells (the policy module's order), then the next
     * claim: a policy module that finishes a job claims the next entry, flushed or not (221's kick has
     * no flush of its own) */
    AcquireSRWLockExclusive(&m->lock);
    m->s[q->slot].done[q->index] = 1;
    advance_locked(m, q->slot);
    __atomic_sub_fetch(&m->running, 1, __ATOMIC_ACQ_REL);   /* under the lock: "queue empty and running 0" there
                                                               means no job of this manager is anywhere */
    ReleaseSRWLockExclusive(&m->lock);
    for (uint32_t d = 0; d < r.n_deps; d++)
        if (wws_cell_dec(r.dep_ea[d]) == 1) cell_opened(r.dep_ea[d], m);
#ifdef SZ1_DIAG
    { const uint32_t o = t_ft_csrc; t_ft_csrc = 3; claim(m); t_ft_csrc = o; }
#else
    claim(m);
#endif
}

/* (s1) PS3_NATIVE_JOBS_PRIO, the pool's side (see "priority classes" at the ready ring). The sticky pick: a thread
 * stays on its last manager while that is in the high class and no low ticket is past the age limit, or, for a
 * low manager, while ring 0 is empty (so the four threads Edge holds at the frame start move to the main thread's
 * jobs as each Edge job ends; that is why the sizing's prototype needed PS3_NATIVE_JOBS_STICKY=0). */
static __attribute__((noinline)) int prio_sticky_ok(const mgr_state* last, int mode)
{
    if (prio_ring(last, mode)) {
        const int ok = __atomic_load_n(&s_rh[0], __ATOMIC_ACQUIRE) == __atomic_load_n(&s_rt[0], __ATOMIC_ACQUIRE);
        if (!ok) __atomic_add_fetch(&s_prio_yield_n, 1, __ATOMIC_RELAXED);
        return ok;
    }
    return !prio_low_aged();
}
/* modes 3 / 4: the manager the main PPU thread waits on now (its token / array / arena waits and its polled token
 * tests that said "not yet"); a pool thread takes its queued jobs before anything else (their tickets go stale) */
static mgr_state* volatile s_awaited;
static SPU_THREAD_LOCAL int t_main_ppu;       /* this host thread runs guest thread 1 (set at its flushes) */
static __attribute__((noinline)) int prio_awaited_pop(mgr_state** pm, qjob* q)
{
    mgr_state* a = __atomic_load_n(&s_awaited, __ATOMIC_ACQUIRE);
    if (!a || __atomic_load_n(&a->qh, __ATOMIC_ACQUIRE) == __atomic_load_n(&a->qt, __ATOMIC_ACQUIRE)) return 0;
    AcquireSRWLockExclusive(&a->lock);
    const int got = mq_pop_locked(a, q);
    ReleaseSRWLockExclusive(&a->lock);
    if (got) { *pm = a; __atomic_add_fetch(&s_prio_await_n, 1, __ATOMIC_RELAXED); }
    return got;
}
static __attribute__((noinline)) void prio_await(mgr_state* m, int on)
{
    if (!t_main_ppu) return;
    const int mode = prio_mode();
    if (mode != 3 && mode != 4) return;
    if (on) __atomic_store_n(&s_awaited, m, __ATOMIC_RELEASE);
    else if (__atomic_load_n(&s_awaited, __ATOMIC_ACQUIRE) == m) __atomic_store_n(&s_awaited, NULL, __ATOMIC_RELEASE);
}
/* a flush: its class (the main PPU thread = guest thread id 1) */
static __attribute__((noinline)) void prio_note_flush(mgr_state* m, uint64_t thread_id)
{
    const int mainppu = thread_id == 1;
    t_main_ppu = mainppu;
    if (m->main_flush != mainppu) {
        m->main_flush = mainppu;
        if (s_log) fprintf(stderr, "[jobs] manager %08X (module %d): flushed by PPU thread %llu -> %s class\n", m->ea,
                           m->module, (unsigned long long)thread_id, mainppu ? "high" : "low");
    }
}

static DWORD WINAPI pool_main(LPVOID arg)
{
    const uint32_t idx = (uint32_t)(uintptr_t)arg;
    ps3_host_place_self(PS3_PLACE_SPU);
#if defined(__linux__)
    /* (deck-merge) host_place.c names SPU-role threads ps3-spu<n> in creation order (the SPURS workers too):
     * the pool's own name, still in work/bench/budget.py's "ps3-spu" group, so perf / top tell them apart */
    { char nm[16]; snprintf(nm, sizeof nm, "ps3-spuj%u", idx); pthread_setname_np(pthread_self(), nm); }
#endif
    t_jd_pool = 1;                    /* (ft1) PS3_JOBDELAY's `pool` */
#ifdef SZ1_DIAG
    t_ft_who = 1000u + idx; t_ft_src = 0;
#endif
    wws_worker* w = wws_worker_create(idx % 6);
    mgr_state* last = NULL;
    for (;;) {
        /* PS3_NATIVE_JOBS_STICKY (default on): the next job of the manager this thread just ran first --
         * a manager is one module, so its code stays in this worker's local store (the module's shareable
         * reuse); its ticket goes stale and the thread that pops it moves on. Fan-out is the tickets'. */
        mgr_state* m = NULL;
        qjob q;
        int got = 0;
        const int pm = prio_mode();    /* (s1) PS3_NATIVE_JOBS_PRIO (default 0) */
        if (pm == 3 || pm == 4) got = prio_awaited_pop(&m, &q);
        if (!got && last && s_sticky && (!pm || prio_sticky_ok(last, pm))) {
            AcquireSRWLockExclusive(&last->lock);
            got = mq_pop_locked(last, &q);
            ReleaseSRWLockExclusive(&last->lock);
            if (got) m = last;
        }
        if (!got) {
            m = ready_pop();
            AcquireSRWLockExclusive(&m->lock);
            got = mq_pop_locked(m, &q);
            ReleaseSRWLockExclusive(&m->lock);
        }
        if (got) { run_one(w, idx % 6, m, &q); last = m; }
    }
    return 0;
}

/* ---- helping: a thread that waits for a manager runs its queued jobs ------------------------------- */
static SPU_THREAD_LOCAL wws_worker* t_helper;
/* The waiter runs the manager's oldest queued job only if it needs it: a job of the array it waits on,
 * below the index it waits for (PS3_NATIVE_JOBS_HELP=1). Any other job would only delay it: a pool thread
 * runs it. The queue is in claim order, so its head is the lowest such index. */
/* PS3_NATIVE_JOBS_HELP_PEEK (main1, default 1): look at the queue without the lock first. The waiter's spin calls
 * this on every turn -- ~15,000 times a frame on the main thread in the city (street bench, LD_PRELOAD count of the
 * pthread_rwlock calls: the main thread's 3.4% in pthread_rwlock_* were these) -- and each locked look took the
 * manager's lock away from the pool threads that finish and claim its jobs. Head and tail only change under the lock;
 * a stale look skips one turn or takes the lock for nothing, and the locked test below still decides. */
static int help_one(mgr_state* m, uint32_t slot, uint32_t below)
{
    if (!s_help) return 0;
    if (s_help_peek) {
        const uint32_t qh = __atomic_load_n(&m->qh, __ATOMIC_ACQUIRE), qt = __atomic_load_n(&m->qt, __ATOMIC_ACQUIRE);
        if (qh == qt) return 0;
        if (s_help < 2) {
            const qjob* h = &m->q[qh % MQ_CAP];
            if (__atomic_load_n(&h->slot, __ATOMIC_RELAXED) != slot || __atomic_load_n(&h->index, __ATOMIC_RELAXED) >= below) return 0;
        }
    }
    qjob q;
    int got = 0;
    AcquireSRWLockExclusive(&m->lock);
    if (m->qh != m->qt) {
        const qjob* h = &m->q[m->qh % MQ_CAP];
        if (s_help >= 2 || (h->slot == slot && h->index < below)) got = mq_pop_locked(m, &q);
    }
    ReleaseSRWLockExclusive(&m->lock);
    if (!got) return 0;
    if (!t_helper) t_helper = wws_worker_create(5);
    const uint64_t t0 = s_stats ? now_ns() : 0;
#ifdef SZ1_DIAG
    t_ft_src = t_ft_hook == 4 ? 2u : 1u;
#endif
    run_one(t_helper, 5, m, &q);
    if (s_stats) __atomic_add_fetch(&s_help_ns, now_ns() - t0, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_help_jobs, 1, __ATOMIC_RELAXED);
    return 1;
}

/* the words, as 0x54C730 reads them */
static uint32_t words_min(uint32_t mgr, uint32_t s)
{
    const uint32_t q = mgr + MGR_QUAD + 16 * s;
    uint32_t v = G16(q + 2);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    for (uint32_t o = 4; o <= 0xE; o += 2) { const uint32_t x = G16(q + o); if (x < v) v = x; }
    return v;
}
/* array s drained (0x54CE30 with readyCount = contention = 0): the entry at the words' minimum is the end */
static int array_drained(uint32_t mgr, uint32_t s)
{
    const uint32_t base = G32(arr_hdr(mgr, s) + ARR_BASE);
    const uint32_t k = words_min(mgr, s);
    return (G32(base + 8 * k) & 0xFFFF) == 0 && G32(base + 8 * k + 4) == 0;
}

typedef int (*wait_pred)(mgr_state* m, uint32_t a, uint32_t b);
static int pred_token(mgr_state* m, uint32_t s, uint32_t t) { return words_min(m->ea, s) >= t; }
static int pred_drained(mgr_state* m, uint32_t s, uint32_t unused) { (void)unused; return array_drained(m->ea, s); }

static void mgr_dump(const char* why, mgr_state* m, uint32_t a, uint32_t b, uint64_t ms)
{
    const uint32_t s = a & 1, h = arr_hdr(m->ea, s);
    const slot_state* ss = &m->s[s];
    fprintf(stderr, "[jobs] WARN %s: manager %08X (module %d) array %u for %llu ms: wants %s%u, words min %u, claimed %u,"
            " prefix %u, widx %u, seq %02X/%02X, active %u (u32[+8] %u), queued %u, running %ld, barrier cell %08X = %u\n",
            why, m->ea, m->module, s, (unsigned long long)ms, b == 0xFFFFFFFFu ? "drained " : "index ",
            b == 0xFFFFFFFFu ? 0u : b, words_min(m->ea, s), ss->claimed, ss->k, G32(h + ARR_WIDX), ss->seq & 0xFF,
            G8(h + ARR_SEQ), m->active, G32(m->ea + 8), m->qt - m->qh, m->running, m->blocked_cell,
            m->blocked_cell ? G16(m->blocked_cell) : 0);
}

/* The stall repair (PS3_NATIVE_JOBS_HEAL, default on). A wait made no progress for a second. If a job of the
 * manager is queued or running, that is a long job and nothing is done. Otherwise the runner's picture of
 * the manager may be wrong, and the game would wait forever (a frozen picture with the sound still playing):
 * the picture is taken again from guest memory, which is the truth the game's own waits read:
 *   1. the manager checks of the claim, without exceptions (re-created in place; an array reset);
 *   2. a claimed entry that is neither finished nor queued nor running (nothing is, here) is queued again;
 *   3. the claim runs.
 * If none of this changes anything (the claim stands at a barrier whose cell another manager still holds,
 * or at an entry the game has not written yet), nothing is reported and the wait goes on.
 * What keeps the game state exact: nothing is completed by decree. Every entry the game still waits for
 * runs through the same job code as always, and the finished-prefix word is published in order as always;
 * entries below the word the game already reads as finished are never run again. The one case that is not
 * bit-for-bit the normal run is a job that ran without the runner recording it, which would run twice; the
 * runner records a job under the same lock that publishes it, so no known path leads there. */
static int heal(mgr_state* m, const char* where, uint32_t a, uint32_t b, uint64_t ms)
{
    if (!s_heal) return 0;
    int what = 0; uint32_t lost = 0;
    char before[400];
    AcquireSRWLockExclusive(&m->lock);
    if (m->qh != m->qt || __atomic_load_n(&m->running, __ATOMIC_ACQUIRE)) { ReleaseSRWLockExclusive(&m->lock); return 0; }
    const uint32_t k0 = m->s[0].k, k1 = m->s[1].k, c0 = m->s[0].claimed, c1 = m->s[1].claimed, qt0 = m->qt;
    {   /* the state the stall was in, for the report */
        const uint32_t s = a & 1, h = arr_hdr(m->ea, s);
        snprintf(before, sizeof before, "array %u wants %s%u, words min %u, claimed %u, prefix %u, widx %u, seq %02X/%02X,"
                 " active %u (u32[+8] %u), version %08X (u32[+C] %08X), barrier cell %08X = %u", s,
                 b == 0xFFFFFFFFu ? "drained " : "index ", b == 0xFFFFFFFFu ? 0u : b, words_min(m->ea, s),
                 m->s[s].claimed, m->s[s].k, G32(h + ARR_WIDX), m->s[s].seq & 0xFF, G8(h + ARR_SEQ), m->active,
                 G32(m->ea + MGR_CTRL_SLOT), m->ver, G32(m->ea + MGR_CTRL_VER), m->blocked_cell,
                 m->blocked_cell ? G16(m->blocked_cell) : 0);
    }
    if (reinit_check_locked(m, 1)) what |= 1;
    if (slot_check_locked(m, m->active, 1)) what |= 2;
    for (uint32_t s = 0; s < 2; s++) {
        slot_state* ss = &m->s[s];
        const uint32_t h = arr_hdr(m->ea, s), base = G32(h + ARR_BASE);
        uint32_t n = 0;
        if (ss->seq != G8(h + ARR_SEQ)) continue;
        for (uint32_t i = ss->k; i < ss->claimed; i++) {
            if (ss->done[i]) continue;
            uint32_t hi, lo; ent_read(base, i, &hi, &lo);
            if ((hi & 0xFFFF) == 1) {
                qjob j = { s, i, hi, lo, module_of_desc(lo, (hi >> 16) & 511), s_stats ? now_ns() : 0 };
                __atomic_add_fetch(&m->running, 1, __ATOMIC_ACQ_REL);
                mq_push_locked(m, &j);
            } else ss->done[i] = 1;
            n++;
        }
        if (n) advance_locked(m, s);
        lost += n;
    }
    if (lost) { what |= 4; ready_add_n(m, m->qt - qt0); }
    claim_locked(m);
    const int moved = what || m->qt != qt0 || m->s[0].k != k0 || m->s[1].k != k1 || m->s[0].claimed != c0 || m->s[1].claimed != c1;
    const uint32_t queued = m->qt - qt0;
    ReleaseSRWLockExclusive(&m->lock);
    if (moved && warn_take(W_HEAL)) {
        fprintf(stderr, "[jobs] WARN #%ld %s: manager %08X (module %d): %s made no progress for %llu ms with nothing"
                " queued or running. The manager was read again from the game's memory (%s%s%s%s), %u jobs queued;"
                " the game goes on. Please report this line. Before: %s\n", s_warn_n[W_HEAL], s_warn_name[W_HEAL],
                m->ea, m->module, where, (unsigned long long)ms,
                (what & 1) ? "re-created in place; " : "", (what & 2) ? "array reset; " : "",
                (what & 4) ? "claimed entries lost; " : "", what ? "" : "entries not claimed; ", queued, before);
        fflush(stderr);
    }
    return moved;
}

#ifdef SZ1_DIAG
/* (main1) the waited-for entries at a wait's start: queued / running / not claimed (see FT_JOB_WAIT) */
static uint32_t ft_wait_state(mgr_state* m, uint32_t s, uint32_t below)
{
    AcquireSRWLockExclusive(&m->lock);
    const slot_state* ss = &m->s[s];
    const uint32_t widx = G32(arr_hdr(m->ea, s) + ARR_WIDX);
    const uint32_t lim = below < ss->claimed ? below : ss->claimed;
    uint32_t nq = 0, nd = 0;
    for (uint32_t i = m->qh; i != m->qt; i++) { const qjob* q = &m->q[i % MQ_CAP]; if (q->slot == s && q->index < lim) nq++; }
    for (uint32_t i = ss->k; i < lim; i++) if (!ss->done[i]) nd++;
    const uint32_t want = below == 0xFFFFFFFFu ? widx : below;
    const uint32_t uncl = want > ss->claimed ? want - ss->claimed : 0;
    const uint32_t blocked = m->blocked_cell != 0;
    ReleaseSRWLockExclusive(&m->lock);
    const uint32_t nr = nd > nq ? nd - nq : 0;
    return (blocked << 5) | ((nq > 255 ? 255 : nq) << 8) | ((nr > 255 ? 255 : nr) << 16) | ((uncl > 255 ? 255 : uncl) << 24);
}
#endif
static void wait_until(mgr_state* m, wait_pred p, uint32_t a, uint32_t b)
{
    if (p(m, a, b)) return;
    const uint64_t t0 = s_stats ? now_ns() : 0;
    const uint64_t w0 = GetTickCount64();
    uint64_t next_warn = 2000, next_heal = 1000;
#ifdef SZ1_DIAG
    const int ft = ft_kind_on(FT_JOB_WAIT);
    const uint64_t ft0 = ft ? ps3_ft_now() : 0;
    t_ft_csrc = 1;
#endif
    prio_await(m, 1);                          /* (s1) PS3_NATIVE_JOBS_PRIO 3 / 4 (bench): a call, no branch here */
    claim(m);                                  /* entries kicked but not flushed yet */
#ifdef SZ1_DIAG
    const uint32_t below = p == pred_token ? b : 0xFFFFFFFFu;
    const uint32_t fst = ft ? ft_wait_state(m, a & 1, below) : 0;
#endif
    for (unsigned spin = 0; !p(m, a, b); spin++) {
        if (help_one(m, a, p == pred_token ? b : 0xFFFFFFFFu)) { spin = 0; continue; }
        if (spin < 4000) CPU_PAUSE();
        else if (spin < 4200) SwitchToThread();
        else {
            Sleep(0);
            if ((spin & 255) == 0) {
                claim(m);
                const uint64_t waited = GetTickCount64() - w0;
                if (waited >= next_heal) {      /* nothing moved for a second: is the runner's picture wrong? */
                    next_heal = waited + 1000;
                    if (heal(m, "a wait", a, p == pred_token ? b : 0xFFFFFFFFu, waited)) { spin = 0; continue; }
                }
                if (waited >= next_warn) {      /* a stall: say what the manager looks like, once per doubling */
                    next_warn *= 2;
                    if (warn_take(W_WAIT)) mgr_dump("stalled wait", m, a, p == pred_token ? b : 0xFFFFFFFFu, waited);
                }
            }
        }
    }
    prio_await(m, 0);
    if (s_stats) { __atomic_add_fetch(&s_wait_ns, now_ns() - t0, __ATOMIC_RELAXED); __atomic_add_fetch(&s_waits, 1, __ATOMIC_RELAXED); }
#ifdef SZ1_DIAG
    if (ft) ps3_ft_span(FT_JOB_WAIT, t_ft_who, t_ft_hook | ((a & 1) << 4) | fst,
                        (uint32_t)(m->module & 255) | ((below > 0xFFFFFFu ? 0xFFFFFFu : below) << 8), ft0, ps3_ft_now());
    t_ft_csrc = 6;
#endif
}

/* the token's array: by its sequence byte; -1 = an older generation (done) */
static int token_slot(uint32_t mgr, uint32_t tok)
{
    const uint32_t seq = G8(tok + 1);
    if (G8(mgr + 184) == seq) return 0;
    if (G8(mgr + 212) == seq) return 1;
    return -1;
}

/* ---- the hooks ---------------------------------------------------------------------------------- */
static volatile long s_started;
static DWORD WINAPI stats_main(LPVOID arg);
static void pool_start(void)
{
    if (__atomic_exchange_n(&s_started, 1, __ATOMIC_ACQ_REL)) return;
    for (int i = 0; i < s_threads; i++) CreateThread(NULL, 1u << 20, pool_main, (LPVOID)(uintptr_t)i, 0, NULL);
    if (s_stats) CreateThread(NULL, 1u << 16, stats_main, NULL, 0, NULL);
    fprintf(stderr, "[jobs] native job runner: %d pool threads, managers: %s, waits %s\n", s_threads,
            s_all ? "all" : getenv("PS3_NATIVE_JOBS"), s_wait ? "native" : "the game's");
}

static mgr_state* owned(uint32_t ea)
{
    mgr_state* m = mgr_find(ea);
    return m && m->owned ? m : NULL;
}

/* 0x38AC78 ring_buffer_flush(r3 mgr) = cellSpursReadyCountStore(spurs, wid, count) */
static void hook_flush(ppu_context* ctx, ppu_hook_body body)
{
    mgr_state* m = mgr_get((uint32_t)ctx->gpr[3]);
    if (!m || !m->owned) { ppu_hook_call(ctx, body); return; }
    pool_start();
#ifdef SZ1_DIAG
    t_ft_who = (uint32_t)ctx->thread_id; t_ft_csrc = 0;
#endif
    kd_flush(m->module, 0);            /* (sz1) PS3_KICKDELAY `before` (bench only, default off) */
    prio_note_flush(m, ctx->thread_id);   /* (s1) PS3_NATIVE_JOBS_PRIO's class: before the claim queues its tickets */
    claim(m);
    kd_flush(m->module, 1);            /* (sz1) PS3_KICKDELAY `after` */
#ifdef SZ1_DIAG
    t_ft_csrc = 6;
#endif
    ctx->gpr[3] = 0;                   /* CELL_OK */
}

/* 0x38B43C token wait(r3 mgr, r4 -> token): until done, then token byte 0 = 0xFF */
static void hook_token_wait(ppu_context* ctx, ppu_hook_body body)
{
    const uint32_t ea = (uint32_t)ctx->gpr[3], tok = (uint32_t)ctx->gpr[4];
    mgr_state* m = owned(ea);
    if (!m) { ppu_hook_call(ctx, body); return; }
    const int s = token_slot(ea, tok);
#ifdef SZ1_DIAG
    t_ft_who = (uint32_t)ctx->thread_id; t_ft_hook = 0;
#endif
    if (s >= 0) { wait_until(m, pred_token, (uint32_t)s, G16(tok + 2)); ctx->gpr[3] = 1; }
    vm_base[tok] = 0xFF;
}

/* 0x38AA14 array wait(r3 mgr, r4 array) */
static void hook_array_wait(ppu_context* ctx, ppu_hook_body body)
{
    mgr_state* m = owned((uint32_t)ctx->gpr[3]);
    if (!m) { ppu_hook_call(ctx, body); return; }
#ifdef SZ1_DIAG
    t_ft_who = (uint32_t)ctx->thread_id; t_ft_hook = 1;
#endif
    wait_until(m, pred_drained, (uint32_t)ctx->gpr[4] & 1, 0);
    ctx->gpr[3] = 1;
}

/* 0x38AAB8 arena wait(r3 mgr, r4 -> token): the token done, and if it is of the current generation the
 * other array drained too; then token byte 0 = 0xFF */
static void hook_arena_wait(ppu_context* ctx, ppu_hook_body body)
{
    const uint32_t ea = (uint32_t)ctx->gpr[3], tok = (uint32_t)ctx->gpr[4];
    mgr_state* m = owned(ea);
    if (!m) { ppu_hook_call(ctx, body); return; }
    const int s = token_slot(ea, tok);
#ifdef SZ1_DIAG
    t_ft_who = (uint32_t)ctx->thread_id; t_ft_hook = 2;
#endif
    if (s >= 0) {
        wait_until(m, pred_token, (uint32_t)s, G16(tok + 2));
#ifdef SZ1_DIAG
        t_ft_hook = 3;
#endif
        if (G8(tok + 1) == G8(ea + MGR_SEQ)) wait_until(m, pred_drained, (uint32_t)(s ^ 1), 0);
    }
    vm_base[tok] = 0xFF;
    ctx->gpr[3] = 1;
}

/* 0x38ABF8 token test(r3 mgr, r4 -> token): 1 = done or older; never writes the token. Its callers poll it
 * (the completion drain 0x29A8EC, the anim wait 0x32F24, the Edge kicker 0x3522E8 every 500 us). A test that
 * says "not yet" first claims: 0xF4568 kicks 221 WITHOUT a flush and the kicker then only tests the token (on
 * the PS3 a policy module still polling the workload picks such an entry up; with publish-at-flush alone the
 * job waited for the next flush, about a frame, and the main thread waited for the kicker at 0x350CE0).
 * Then it runs the asked-for job on the calling thread if it is queued. */
#ifdef SZ1_DIAG
/* (main1) FT_JOB_WAIT of the token tests: the polls of one thread on one token, from the first "not yet" to
 * the answer "done" (or to a poll of another token / a gap of more than 2 ms), as one span */
static SPU_THREAD_LOCAL struct { uint64_t t0, t1; uint32_t tok, a, b, n; } t_tt;
static void ft_tt_flush(void)
{
    if (t_tt.n) ps3_ft_span(FT_JOB_WAIT, t_ft_who, t_tt.a, t_tt.b, t_tt.t0, t_tt.t1);
    t_tt.n = 0;
}
#endif
static void hook_token_test(ppu_context* ctx, ppu_hook_body body)
{
    const uint32_t ea = (uint32_t)ctx->gpr[3], tok = (uint32_t)ctx->gpr[4];
    mgr_state* m = owned(ea);
    if (!m) { ppu_hook_call(ctx, body); return; }
    const int s = token_slot(ea, tok);
#ifdef SZ1_DIAG
    const int ft = ft_kind_on(FT_JOB_WAIT);
    if (ft && t_tt.n && t_tt.tok == tok) { t_tt.t1 = ps3_ft_now(); }
    if (s < 0) { if (ft && t_tt.n && t_tt.tok == tok) ft_tt_flush(); ctx->gpr[3] = 1; return; }
    const uint32_t t = G16(tok + 2);
    if (words_min(ea, (uint32_t)s) >= t) { if (ft && t_tt.n && t_tt.tok == tok) ft_tt_flush(); ctx->gpr[3] = 1; prio_await(m, 0); return; }
    t_ft_who = (uint32_t)ctx->thread_id; t_ft_hook = 4; t_ft_csrc = 2;
    if (ft) {
        const uint64_t now = ps3_ft_now();
        if (t_tt.n && (t_tt.tok != tok || now - t_tt.t1 > 2000000ull)) ft_tt_flush();
        if (!t_tt.n) {
            claim(m);
            t_tt.t0 = now; t_tt.tok = tok;
            t_tt.a = 4u | ((uint32_t)(s & 1) << 4) | ft_wait_state(m, (uint32_t)s, t);
            t_tt.b = (uint32_t)(m->module & 255) | ((t > 0xFFFFFFu ? 0xFFFFFFu : t) << 8);
        }
        t_tt.n++;
    }
#else
    if (s < 0) { ctx->gpr[3] = 1; return; }
    const uint32_t t = G16(tok + 2);
    if (words_min(ea, (uint32_t)s) >= t) { ctx->gpr[3] = 1; prio_await(m, 0); return; }
#endif
    claim(m);
    if (help_one(m, (uint32_t)s, t)) __atomic_add_fetch(&s_test_help, 1, __ATOMIC_RELAXED);
    else for (int i = 0; i < 64; i++) CPU_PAUSE();
    const int done = words_min(ea, (uint32_t)s) >= t;
    ctx->gpr[3] = done ? 1 : 0;
    prio_await(m, !done);              /* (s1) PS3_NATIVE_JOBS_PRIO 3 / 4 (bench) */
#ifdef SZ1_DIAG
    t_ft_csrc = 6;
    if (ft) { t_tt.t1 = ps3_ft_now(); if (done) ft_tt_flush(); }
#endif
    /* the callers that poll this test never reach wait_until: their stall clock. It runs while tests of this
     * manager say "not yet" with nothing of it queued or running; a job or a finished test restarts it. */
    if (done || m->qh != m->qt || __atomic_load_n(&m->running, __ATOMIC_RELAXED)) { if (m->idle_since) m->idle_since = 0; }
    else {
        const uint64_t now = GetTickCount64(), since = m->idle_since;
        if (!since) m->idle_since = now;
        else if (now - since >= 1000) { m->idle_since = now; heal(m, "a polled token test", (uint32_t)s, t, now - since); }
    }
}

/* Track D seam (libs/game/inf2_dlogic.c, PS3_D_HELP=1 default): the native world tick's poll of an entity whose anim
 * job is not done, after the token test above found nothing of that array to run: run this manager's oldest
 * queued job (either array) on the main thread instead of spinning on. Counters: inf2_dlogic_help_*. */
extern void (*volatile inf2_dlogic_help)(uint32_t mgr, uint32_t token);
extern volatile uint64_t inf2_dlogic_help_jobs, inf2_dlogic_help_ns, inf2_dlogic_help_left;
static void dlogic_help(uint32_t ea, uint32_t tok)
{
    mgr_state* m = owned(ea);
    if (!m) { inf2_dlogic_help_left++; return; }
    const int s = token_slot(ea, tok);
    if (s < 0 || words_min(ea, (uint32_t)s) >= G16(tok + 2)) return;
    qjob q;
    AcquireSRWLockExclusive(&m->lock);
    const int got = mq_pop_locked(m, &q);
    ReleaseSRWLockExclusive(&m->lock);
    if (!got) { inf2_dlogic_help_left++; return; }
    if (!t_helper) t_helper = wws_worker_create(5);
    const uint64_t t0 = now_ns();
#ifdef SZ1_DIAG
    { extern PPU_THREAD_LOCAL ppu_context* g_active_ctx;   /* the world tick's PPU thread (the main thread) */
      t_ft_src = 3; if (g_active_ctx) t_ft_who = (uint32_t)g_active_ctx->thread_id; }
#endif
    run_one(t_helper, 5, m, &q);
    inf2_dlogic_help_ns += now_ns() - t0;
    inf2_dlogic_help_jobs++;
    __atomic_add_fetch(&s_help_jobs, 1, __ATOMIC_RELAXED);
}

static DWORD WINAPI stats_main(LPVOID arg)
{
    (void)arg;
    uint64_t last = 0, lastbusy = 0, lasthelp = 0, lastwait = 0, lastwn = 0, lasthns = 0, lastth = 0;
    const int P = s_stats_sec;                  /* seconds per line */
    for (;;) {
        Sleep((DWORD)P * 1000u);
        const uint64_t n = s_jobs_total, b = s_busy_ns, h = s_help_jobs, wt = s_wait_ns, wn = s_waits;
        const uint64_t hns = s_help_ns, th = s_test_help;
        uint64_t reuse, loads; wws_native_stats(NULL, &reuse, &loads);
        fprintf(stderr, "[jobs] %llu jobs/s (%llu by waiters, %.2f ms/s, %llu/s from token tests), pool busy %.0f%% of %d threads,"
                " waits %llu/s %.2f ms/s, code reuse %llu / loads %llu, managers %ld;",
                (unsigned long long)((n - last) / P), (unsigned long long)((h - lasthelp) / P),
                (double)(hns - lasthns) / 1e6 / P, (unsigned long long)((th - lastth) / P),
                (double)(b - lastbusy) / 1e9 / P / s_threads * 100.0, s_threads,
                (unsigned long long)((wn - lastwn) / P), (double)(wt - lastwait) / 1e6 / P,
                (unsigned long long)reuse, (unsigned long long)loads, s_nmgr);
        {   /* per module over the last period: jobs/s and the average run time */
            static uint64_t lj[256], lns[256];
            for (int i = 200; i < 256; i++) {
                const uint64_t jn = s_mod_jobs[i], jt = s_mod_ns[i];
                if (jn != lj[i]) fprintf(stderr, " %d:%llu/s,%.0fus", i, (unsigned long long)((jn - lj[i]) / P),
                                         (double)(jt - lns[i]) / (double)(jn - lj[i]) / 1e3);
                lj[i] = jn; lns[i] = jt;
            }
        }
        fprintf(stderr, "\n");
#ifdef DM1_DIAG
        dm1_print();
#endif
        {   /* claim -> start latency over the last 10 s */
            static uint64_t ll = 0, ln = 0, lb[4];
            const uint64_t a = s_lat_ns, n2 = s_lat_n, b0 = s_lat_b[0], b1 = s_lat_b[1], b2 = s_lat_b[2], b3 = s_lat_b[3];
            const double dn = (double)(n2 - ln);
            if (dn > 0)
                fprintf(stderr, "[jobs] claim->start: avg %.1f us; <20 us %.1f%%, <100 us %.1f%%, <1 ms %.1f%%, >=1 ms %.2f%%\n",
                        (double)(a - ll) / dn / 1e3, (b0 - lb[0]) * 100.0 / dn, (b1 - lb[1]) * 100.0 / dn,
                        (b2 - lb[2]) * 100.0 / dn, (b3 - lb[3]) * 100.0 / dn);
            ll = a; ln = n2; lb[0] = b0; lb[1] = b1; lb[2] = b2; lb[3] = b3;
        }
        {   /* health: deepest queue, managers stopped at a barrier for more than 2 s, warnings so far */
            uint32_t qmax = 0, blocked = 0; const uint64_t now = GetTickCount64();
            const long nm = __atomic_load_n(&s_nmgr, __ATOMIC_ACQUIRE);
            for (long i = 0; i < nm; i++) {
                mgr_state* m = s_mgr[i];
                if (!m->owned) continue;
                const uint32_t q = m->qt - m->qh; if (q > qmax) qmax = q;
                const uint64_t since = m->blocked_since;
                if (m->blocked_cell && since && now - since > 2000) {
                    blocked++;
                    if (warn_take(W_BARRIER)) mgr_dump("stalled barrier", m, m->active, 0xFFFFFFFFu, now - since);
                }
            }
            fprintf(stderr, "[jobs] health: deepest queue %u, managers at a barrier > 2 s %u, warnings", qmax, blocked);
            for (int k = 0; k < W_N; k++) fprintf(stderr, " %s %ld%s", s_warn_name[k], s_warn_n[k], k + 1 < W_N ? "," : "\n");
        }
        {   /* (s1) PS3_NATIVE_JOBS_PRIO: low-class tickets taken, of them by the age limit, the longest low wait in the
             * period, sticky picks given up for the high class, jobs taken as the awaited manager's (modes 3 / 4) */
            static uint64_t ll, la, ly, lw;
            const uint64_t lo = s_prio_low_n, ag = s_prio_aged_n, yi = s_prio_yield_n, aw = s_prio_await_n;
            const uint64_t mx = __atomic_exchange_n(&s_prio_wait_max, 0, __ATOMIC_ACQ_REL);
            const long nm = __atomic_load_n(&s_nmgr, __ATOMIC_ACQUIRE);
            if (prio_mode() || lo != ll) {
                fprintf(stderr, "[jobs] prio mode %d: low-class jobs %llu/s (by the age limit %llu/s), longest low wait %.2f ms,"
                        " sticky yields %llu/s, awaited picks %llu/s; low:", prio_mode(), (unsigned long long)((lo - ll) / P),
                        (unsigned long long)((ag - la) / P), (double)mx / 1e6, (unsigned long long)((yi - ly) / P),
                        (unsigned long long)((aw - lw) / P));
                for (long i = 0; i < nm; i++)
                    if (s_mgr[i]->owned && prio_ring(s_mgr[i], prio_mode()))
                        fprintf(stderr, " %d (%.0f us a job)", s_mgr[i]->module, (double)s_mgr[i]->job_ns / 1e3);
                fprintf(stderr, "\n");
            }
            ll = lo; la = ag; ly = yi; lw = aw;
        }
        {   /* PS3_NATIVE_JOBS_VERIFY: the lifted policy module staged the same jobs on a copy */
            uint64_t v, bad; wws_native_verify_stats(&v, &bad);
            if (v) fprintf(stderr, "[jobs] verify: %llu jobs staged by both, %llu differ\n",
                           (unsigned long long)v, (unsigned long long)bad);
        }
        last = n; lastbusy = b; lasthelp = h; lastwait = wt; lastwn = wn; lasthns = hns; lastth = th;
    }
    return 0;
}

/* ---- PS3_NATIVE_JOBS_WAITSTAT=1: time spent in the job waits, runner on or off ------------------- */
enum { WS_TOKEN, WS_ARRAY, WS_ARENA, WS_DRAIN, WS_N };
static const char* const s_ws_name[WS_N] = { "token wait 38B43C", "array wait 38AA14", "arena wait 38AAB8", "drain 29A8EC" };
static volatile uint64_t s_ws_ns[WS_N], s_ws_n[WS_N];
static ppu_hook_fn s_ws_inner[WS_N];
static void ws_pass(ppu_context* c, ppu_hook_body b) { ppu_hook_call(c, b); }
#define WS_WRAP(kind) \
    static void ws_wrap_##kind(ppu_context* c, ppu_hook_body b) { \
        const uint64_t t0 = now_ns(); s_ws_inner[kind](c, b); \
        __atomic_add_fetch(&s_ws_ns[kind], now_ns() - t0, __ATOMIC_RELAXED); \
        __atomic_add_fetch(&s_ws_n[kind], 1, __ATOMIC_RELAXED); }
WS_WRAP(WS_TOKEN) WS_WRAP(WS_ARRAY) WS_WRAP(WS_ARENA) WS_WRAP(WS_DRAIN)
static DWORD WINAPI ws_main(LPVOID arg)
{
    (void)arg;
    uint64_t last[WS_N] = { 0 }, lastn[WS_N] = { 0 };
    for (;;) {
        Sleep(10000);
        fprintf(stderr, "[jobs] waits per s:");
        for (int k = 0; k < WS_N; k++) {
            const uint64_t ns = s_ws_ns[k], n = s_ws_n[k];
            fprintf(stderr, " %s %.2f ms (%llu)", s_ws_name[k], (double)(ns - last[k]) / 1e7, (unsigned long long)((n - lastn[k]) / 10));
            last[k] = ns; lastn[k] = n;
        }
        fprintf(stderr, "\n");
    }
    return 0;
}
static void waitstat_install(void)
{
    s_ws_inner[WS_TOKEN] = (s_on && s_wait) ? hook_token_wait : ws_pass;
    s_ws_inner[WS_ARRAY] = (s_on && s_wait) ? hook_array_wait : ws_pass;
    s_ws_inner[WS_ARENA] = (s_on && s_wait) ? hook_arena_wait : ws_pass;
    s_ws_inner[WS_DRAIN] = ws_pass;
    ppu_hook_set(HOOK_TOKEN_WAIT, ws_wrap_WS_TOKEN);
    ppu_hook_set(HOOK_ARRAY_WAIT, ws_wrap_WS_ARRAY);
    ppu_hook_set(HOOK_ARENA_WAIT, ws_wrap_WS_ARENA);
    ppu_hook_set(HOOK_DRAIN, ws_wrap_WS_DRAIN);
    CreateThread(NULL, 1u << 16, ws_main, NULL, 0, NULL);
}

/* The engine is a static library: an object nothing references is not linked, and its constructor
 * never runs. spu_jobrec.c references wws_native.c, which references this. */
void wws_runner_link(void) {}

__attribute__((constructor)) static void wws_runner_ctor(void)
{
    cfg_init();
    if (!s_on) { if (s_waitstat) waitstat_install(); return; }
    ppu_hook_set(HOOK_FLUSH, hook_flush);
    if (s_wait) {
        ppu_hook_set(HOOK_TOKEN_WAIT, hook_token_wait);
        ppu_hook_set(HOOK_ARRAY_WAIT, hook_array_wait);
        ppu_hook_set(HOOK_ARENA_WAIT, hook_arena_wait);
        ppu_hook_set(HOOK_TOKEN_TEST, hook_token_test);
    }
    if (env_int("PS3_D_HELP", 1)) inf2_dlogic_help = dlogic_help;   /* Track D's tick loop (above) */
    if (s_waitstat) waitstat_install();
    { const char* e = getenv("PS3_NATIVE_JOBS");
      fprintf(stderr, "[jobs] PS3_NATIVE_JOBS=%s: the job managers go to the native runner\n", e && *e ? e : "1 (default)"); }
}
