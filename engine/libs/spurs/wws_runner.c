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
 *   PS3_NATIVE_JOBS_THREADS=<n>     pool threads (default: physical cores - 2, with SMT at least SMT_MIN; 2..8)
 *   PS3_NATIVE_JOBS_SMT=0|1         (cpu-big-bites) count the cores' second hardware threads for the pool (default 1
 *                                   on Windows): see cfg_init
 *   PS3_NATIVE_JOBS_WAIT=0|1        the wait hooks (default 1)
 *   PS3_NATIVE_JOBS_STATS=1|<s>     a line per 10 s (or every <s> s, 2..60): jobs, per module, pool busy time,
 *                                   waits, claim->start latency, and a health line (queues, stalls, warnings)
 *   PS3_NATIVE_JOBS_HELP=0|1|2      waiters run queued jobs: never / only the ones they wait for (default) / any
 *   PS3_NATIVE_JOBS_LIFO=<modules>  pool threads take these modules' newest queued job first (default none; bench:
 *                                   213 shortens 0x4B902C, but m07 fps -2%: see work/maps/physics-rewrite.md)
 *   PS3_NATIVE_JOBS_STICKY=0|1      a pool thread takes the next job of the manager it just ran first (default 1)
 *   PS3_NATIVE_JOBS_HELP_PEEK=0|1   a waiter looks at the queue without the lock before it takes it (default 1)
 *   PS3_NATIVE_JOBS_WAITSTAT=1      a line per 10 s: time in the four job waits (runner on or off); with the runner on also
 *                                   the main thread's flush time and the pool wakes (by a claim / left to a wake in flight / chained)
 *   PS3_NATIVE_JOBS_WAKE1=0|1       (jw) a claim does not wake a sleeping pool thread while another wake is still in flight
 *                                   (the woken thread wakes the next one for the next ticket; see the ready ring).
 *                                   Default 0: at m08 it took 0.7% off the main thread but cost ~2.5% fps (5 of 5
 *                                   A/B pairs, m08 + m07; the later chained wakes start jobs later), so it stays a
 *                                   bench switch (work/maps/job-waits.md §2)
 *   PS3_NATIVE_JOBS_HOT=<n>[,<us>]  (mes) n pool threads spin up to <us> (default 2000) for the next ticket before
 *                                   they sleep, so a flush seldom pays a kernel wake (see ready_pop); default 0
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
 *   PS3_NATIVE_JOBS_LSCACHE=<k>     (spu-cost) local stores a thread keeps, one per job module (default 4; 1 = one, as
 *                                   before): see "the local-store cache" at the pool loop
 * (native/jobs, 2026-12-10: the PS3 job habits out of the runner; work/maps/native-port-plan.md Log)
 *   PS3_NATIVE_JOBS_LAZYW=0|1       a job whose native module runs it takes no local store at all (default 1): the worker
 *                                   (an SPU context) is picked only when the lifted job has to run, so native jobs (204,
 *                                   210, 208, 209, 212, 220, most of 213 / 218) no longer push lifted modules' code out
 *                                   of the local-store cache. 0 = every job picks its worker first, as before
 *   PS3_NATIVE_JOBS_EVWAIT=0|1      the waits block on an event (default 1): a waiter spins PS3_NATIVE_JOBS_WAIT_SPIN_US
 *                                   (default 50) and then sleeps on its manager's progress word (WaitOnAddress), which
 *                                   every finished prefix / new claim of that manager moves and wakes; no SwitchToThread
 *                                   / Sleep(0) polling. Also the collision-query drain 0x29A8EC (its token polls block
 *                                   on the event once a spin found nothing) and the world tick's anim passes (a pass in
 *                                   which nothing finished and every entity left waits for its anim job blocks until
 *                                   that job's manager moves: inf2_dlogic.c). 0 = the old poll loops
 *   PS3_NATIVE_JOBS_SPINTIME=0|1    spins are times, not PAUSE counts (default 1; PAUSE is ~10 cycles on some CPUs and
 *                                   ~140 on others): the pool spins PS3_NATIVE_JOBS_POOL_SPIN_US (default 100, what 3000
 *                                   PAUSEs were on the 13600K the count was tuned on) before it sleeps. 0 = 3000 / 4000
 *   PS3_NATIVE_JOBS_MAILFLUSH=0|1   a flush does not claim on the kicking thread when a pool thread is awake (default 1):
 *                                   it sets the manager's bit in a mailbox, and a spinning (or next free) pool thread
 *                                   claims it, so back-to-back kicks become one claim and the kicker pays neither the
 *                                   claim nor a kernel wake; with every pool thread asleep the kicker claims (and wakes)
 *                                   as before. Every wait and token test empties the mailbox first
 *   PS3_NATIVE_JOBS_COREMAP=0|1     the pool size from the machine's core map (default 1): fast cores - 2 (main, RSX) +
 *                                   half the efficiency cores, with SMT at least SMT_MIN, at most 12 (13600K: 6 - 2 + 4 =
 *                                   8, the count measured best there). 0 = physical cores - 2, at most 8
 * (j201e, 2026-12-10)
 *   PS3_PC_J201_EARLY=0|1           (default 1) the particle getters' token waits (0x2D1E64 ribbons, 0x2C3C0C emitters) end when their
 *                                   own job is done, not when every older entry of the array is; the waiter runs its own
 *                                   job first, then other queued 201 jobs (see pred_own, help_own, hook_token_wait). With
 *                                   PS3_NATIVE_JOBS_STATS a [j201e] line: time in those waits and the main thread's CPU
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
#include "wws_sf.h"            /* (freeze-events) PS3_SLOWFRAME */
#include "../../runtime/spu/spu_context.h"
#include "../../runtime/spu/spu_dm1_diag.h"   /* (dm1) -DDM1_DIAG only: t_dm1_mod, dm1_print */
#include "../../runtime/ppu/ppu_context.h"
#include "../../runtime/platform/win32_compat.h"
#include "../../runtime/platform/host_place.h"
#include "../../include/ps3emu/pc_stats.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../../include/ps3emu/ps3_hitchcatch.h"   /* (mainperf) pool threads in the hitch catcher */
#include "../../include/ps3emu/ps3_ftrace.h"   /* (sz1) kinds 20, 21, 24, 25 (diag build); (mainperf) 26 and 29 in every build */
#include "../../include/ps3emu/pc_phys_host.h" /* (pc/phys) batches on the pool: pc_batch.c */
#include "../../include/ps3emu/crit_probe.h"   /* (critprobe) PS3_CRIT_PROBE: work/maps/critical-jobs */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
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

#if defined(_WIN32) && defined(_MSC_VER)
#pragma comment(lib, "synchronization.lib")   /* (native/jobs) WaitOnAddress / WakeByAddressAll */
#endif

extern uint8_t* vm_base;
extern int spu_overlay_match_sig(const uint8_t hdr[16]);
void wws_native_verify_stats(uint64_t* verified, uint64_t* bad);   /* wws_native.c */
extern void spurs_kernel_notify(uint32_t ea);

/* (critprobe) PS3_CRIT_PROBE=1: the critical-jobs probes (include/ps3emu/crit_probe.h). Off = one cached flag tested. */
int g_crit_probe;
cp_wait_t g_cp_wait;
cp_jobs_t g_cp_jobs;
cp_phys_t g_cp_phys;
cp_anim_t g_cp_anim;
cp_pass_t g_cp_pass[CP_PASSES];
volatile uint64_t g_cp_walk0;
volatile int g_cp_npass;
volatile uint32_t g_cp_qlr[CP_QLR];
volatile uint64_t g_cp_q_n[CP_QLR], g_cp_q_run[CP_QLR], g_cp_q_queue[CP_QLR], g_cp_q_band_run[4], g_cp_q_band_n[4];
static inline uint64_t cp_tsc(void)
{
#if defined(__x86_64__) || defined(_M_X64)
    return __rdtsc();
#else
    LARGE_INTEGER c; QueryPerformanceCounter(&c); return (uint64_t)c.QuadPart;
#endif
}

static uint64_t spin_ticks(uint32_t us);   /* (native/jobs) below: TSC ticks of `us` microseconds */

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
static int s_wake1;       /* (jw) PS3_NATIVE_JOBS_WAKE1, see ready_add_n */
static int s_hot_n;                     /* (mes) PS3_NATIVE_JOBS_HOT, see ready_pop */
static int s_lscache = 4;               /* (spu-cost) PS3_NATIVE_JOBS_LSCACHE, see wset_pick */
static int s_lazyw = 1, s_evwait = 1, s_spintime = 1, s_mailflush = 1, s_coremap = 1;   /* (native/jobs) see the top */
static uint32_t s_pool_spin_us = 100, s_wait_spin_us = 50;
static uint64_t s_hot_ns = 2000000u;
static unsigned char s_lifo[256];   /* (phys) PS3_NATIVE_JOBS_LIFO, see mq_pop_pool_locked */
static int s_lifo_any;
static int s_heal = 1, s_nodetect;
static unsigned char s_mod_on[256];
/* (s1) PS3_NATIVE_JOBS_PRIO (see "priority classes" at the ready ring) */
static int s_prio;
static uint64_t s_prio_age_ns = 8000000, s_prio_long_ns = 250000;
static unsigned char s_prio_lowmod[256];   /* mode 2 (bench): the low class by module, PS3_NATIVE_JOBS_PRIO_LOW */
/* (j201e) PS3_PC_J201_EARLY: the particle getters' token waits wait for their OWN job, not the finished prefix (see
 * pred_own). Counters for the stats line: per site 0 = 0x2D1E64 (ribbons), 1 = 0x2C3C0C (emitters). */
static int s_j201e;
static volatile uint64_t s_j2_n[2], s_j2_ns[2], s_j2_own[2], s_j2_ahead[2], s_j2_early[2];
static HANDLE s_main_thread;   /* (j201e) the main PPU thread, for its CPU time in the stats line */

#define SMT_KEEP 4   /* (cpu-big-bites) with SMT the pool leaves this many logical CPUs to main, RSX and the rest */
#define SMT_MIN 4    /* (cpu-big-bites) and takes them up to this many pool threads (see cfg_init) */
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

/* ---- (critcuts) the main thread's job waits, cut (work/maps/critical-jobs: RESULTS.md, renderpass.md, physics.md,
 * animation.md). All four are scheduling or a job the game would have run with no effect; none changes what a job
 * computes, the order its results are applied in, or the words the game's waits read.
 *   PS3_CRIT_RPASS=0|1  the render passes: the jobs of the view managers (any manager that has carried a 210 / 208 /
 *                       204 job: the culls and the render-list builders 0xCDE2C waits for at the end of the frame) take
 *                       the critical ring, which every pool thread empties before rings 0 and 1. ~90% of that wait was
 *                       queue time. A claim that pushed a 201 job goes there too (main waits on 201 soon after; behind
 *                       the promoted passes it starved and main ran it itself).
 *   PS3_CRIT_ANIM=0|1   the anim / physics manager (first job module 218: jobs 218, 213, 220, 201) takes the critical
 *                       ring while the main thread runs the world tick's entity loop (inf2_dlogic.c tick_list sets
 *                       g_wws_crit_window bit 1): its 218 jobs waited 300-690 us to start and main ran 5-6 a frame itself.
 *   PS3_CRIT_PHYS=0|1   the same manager takes the critical ring inside 0x4B902C (window bit 2), and a pool thread that
 *                       takes a job of that manager takes its queued 213 job with the longest predicted run first (the
 *                       body's last measured job time; its shape count before that). 0x4B902C kicks its bodies sorted
 *                       with the expensive ones last, so the job that ended the call started 110-300 us after its kick.
 *                       Any order of claimed jobs is a legal SPURS order; the finished prefix is still published in
 *                       index order, the game applies the outputs in its own record order: results are the same.
 *   PS3_CRIT_E204=0|1   a render-list builder (job 204) with nothing to draw is finished without staging the job
 *                       (wws_njob.c wws_njob_204_empty: the same decision the job makes first, read from the same
 *                       inputs at the same point, and the job's one guest write, its 32-byte record, made the same way).
 * Defaults (critcuts measurement, 2026-12-05, all off vs all on, 6C/6T and 4C/8T, m04 and m08): RPASS, PHYS and
 * E204 on (0xCDE2C wait -0.17 to -0.22 ms, 213 wait -0.10 ms, exact); ANIM off (its wait did not move). */
static int s_cut_rpass, s_cut_anim, s_cut_phys, s_cut_e204;
static int s_b204, s_b204_chk;                    /* (native/lists) PS3_PC_J204 bit 1: "the batch"; bit 8: its bookkeeping checked too (b204_check_locked) */
volatile int g_wws_crit_window;        /* the game side (main thread): 1 = the world tick's entity loop, 2 = in 0x4B902C */
static volatile uint64_t s_cut_e204_n, s_cut_pick_n, s_cut_crit_n;
void wws_critcuts_counters(uint64_t out[3]) { out[0] = s_cut_e204_n; out[1] = s_cut_pick_n; out[2] = s_cut_crit_n; }
static void critcuts_cfg(void)
{
    s_cut_rpass = env_int("PS3_CRIT_RPASS", 1);
    s_cut_anim = env_int("PS3_CRIT_ANIM", 0);
    s_cut_phys = env_int("PS3_CRIT_PHYS", 1);
    s_cut_e204 = env_int("PS3_CRIT_E204", 1);
    fprintf(stderr, "[critcuts] render passes first %d (PS3_CRIT_RPASS), anim jobs first in the tick %d (PS3_CRIT_ANIM),"
            " physics first + longest 213 first %d (PS3_CRIT_PHYS), empty 204 jobs skipped %d (PS3_CRIT_E204)\n",
            s_cut_rpass, s_cut_anim, s_cut_phys, s_cut_e204);
}
/* (critcuts) PS3_CRIT_PHYS: a 213 job's predicted run time = its body's last measured one (keyed by the body; racy
 * stores are fine: a prediction only orders the pool's picks) */
#define PHYS_COST_CAP 4096u                           /* (12 bits: the hash) */
static volatile uint32_t s_pc_body[PHYS_COST_CAP], s_pc_ns[PHYS_COST_CAP];
static inline int pc_gptr(uint32_t ea) { return ea >= 0x10000u && ea < 0xF0000000u; }
static uint32_t phys_body_of(uint32_t desc)
{
    const uint32_t param = G32(desc + 132);           /* the parameter block (RESULTS.md: descriptor +132) */
    if (!pc_gptr(param) || (param & 15u)) return 0;
    const uint32_t body = G32(param + 64);
    return pc_gptr(body) ? body : 0;
}
static uint32_t phys_cost(uint32_t desc)
{
    const uint32_t body = phys_body_of(desc);
    if (!body) return 0;
    uint32_t sl = (body * 2654435761u) >> 20;         /* the high bits: a body's address ends in zeros */
    for (int i = 0; i < 16; i++, sl = (sl + 1) & (PHYS_COST_CAP - 1)) {
        const uint32_t b = s_pc_body[sl];
        if (b == body) return s_pc_ns[sl] | 1u;
        if (!b) break;
    }
    const uint32_t ns = G32(G32(desc + 132) + 100);   /* no measurement yet: ~4 us a shape */
    return (ns > 256 ? 256 : ns) * 4000u;
}
static void phys_cost_note(uint32_t desc, uint64_t ns)
{
    const uint32_t body = phys_body_of(desc);
    if (!body) return;
    static uint32_t turn;
    const uint32_t home = (body * 2654435761u) >> 20;
    uint32_t sl = home;
    int i = 0;
    for (; i < 16; i++, sl = (sl + 1) & (PHYS_COST_CAP - 1)) if (s_pc_body[sl] == body || !s_pc_body[sl]) break;
    if (i == 16) sl = (home + (turn++ & 15u)) & (PHYS_COST_CAP - 1);        /* 16 others: bodies from before a load stay behind; one goes, the next time another */
    s_pc_body[sl] = body; s_pc_ns[sl] = ns > 0x7FFFFFFFu ? 0x7FFFFFFFu : (uint32_t)ns;
}

static void pcs_jobs_frame(void);
static void cfg_init(void)
{
    pc_stats_on_frame(pcs_jobs_frame);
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
    s_coremap = env_int("PS3_NATIVE_JOBS_COREMAP", 1);
    if (s_threads <= 0) {
        /* (native/jobs) PS3_NATIVE_JOBS_COREMAP: from the core map. Main and RSX each own a fast core; an efficiency
         * core counts as half a fast one (host_place.c's small-CPU rule). The 13600K the old rule was tuned on (6 P + 8 E)
         * gets the same 8; a uniform CPU gets cores - 2 as before; a bigger hybrid one is no longer capped at the dev
         * PC's 8 (up to 12: six SPUs' worth of jobs a frame, ~1,000 of them, do not feed more) */
        s_threads = s_coremap ? ps3_host_fast_cores() - 2 + ps3_host_slow_cores() / 2 : ps3_host_cores() - 2;
        /* (cpu-big-bites, 2026-12-04) PS3_NATIVE_JOBS_SMT=0|1 (default 1 on Windows, 0 elsewhere until measured there):
         * on a CPU with two hardware threads per core the pool gets at least SMT_MIN threads, taken from the cores'
         * second hardware threads (logical CPUs - SMT_KEEP at most). The PS3 had six SPUs for this work; on 4 cores /
         * 8 threads "physical - 2" left TWO pool threads for ~1,000 jobs a frame: pool busy 103%, a job waited 1 ms
         * on average to start, the main thread waited ~40% of the frame on jobs (m08, 13600K cut to 4C/8T with
         * PS3_HOST_AFFINITY=FF + the SSE4.1 module: 64 fps; 3 threads 76, 4 threads 80, 5 80 (worse p99), 6 74; lows
         * +29% at 4). Only up to SMT_MIN: on 6C/12T (FFF, AVX2 module) 4 threads ran 139 fps and 7 threads 114 -- pool
         * threads on the second hardware threads slow main and RSX down when the pool is not short of threads. The
         * cap of 8 stays (13600K: 8 was the fastest of 6/8/12), so a big CPU keeps its count. */
        const char* se = getenv("PS3_NATIVE_JOBS_SMT");
#ifdef _WIN32
        const int smt = !(se && se[0] == '0');
#else
        const int smt = se && se[0] == '1';
#endif
        const int lg = ps3_host_cpus(), ph = ps3_host_cores();
        if (smt && lg > ph && s_threads < SMT_MIN) {
            const int want = lg - SMT_KEEP < SMT_MIN ? lg - SMT_KEEP : SMT_MIN;
            if (want > s_threads) s_threads = want;
        }
        if (s_threads > (s_coremap ? 12 : 8)) s_threads = s_coremap ? 12 : 8;
    }
    if (s_threads < 2) s_threads = 2;
    if (s_threads > 32) s_threads = 32;
    s_wait = env_int("PS3_NATIVE_JOBS_WAIT", 1);
    s_stats = env_int("PS3_NATIVE_JOBS_STATS", 0);
    s_stats_sec = s_stats > 1 ? (s_stats > 60 ? 60 : s_stats) : 10;
    s_help = env_int("PS3_NATIVE_JOBS_HELP", 1);
    {   /* (phys) PS3_NATIVE_JOBS_LIFO=<m1,m2,...> | 0: see mq_pop_pool_locked */
        const char* e = getenv("PS3_NATIVE_JOBS_LIFO");
        if (!e) e = "0";
        for (const char* q = e; *q;) {
            const int v = atoi(q);
            if (v >= 200 && v < 256) { s_lifo[v] = 1; s_lifo_any = 1; }
            while (*q && *q != ',') q++;
            if (*q == ',') q++;
        }
        if (s_lifo_any) fprintf(stderr, "[jobs] PS3_NATIVE_JOBS_LIFO=%s: pool threads take these modules' newest job first\n", e);
    }
    s_sticky = env_int("PS3_NATIVE_JOBS_STICKY", 1);   /* 0 = waiters never run jobs, 1 = only jobs they wait for, 2 = any */
    s_log = env_int("PS3_NATIVE_JOBS_LOG", 0);
    s_waitstat = env_int("PS3_NATIVE_JOBS_WAITSTAT", 0);
    s_wake1 = env_int("PS3_NATIVE_JOBS_WAKE1", 0);
#ifdef _WIN32
    s_help_peek = env_int("PS3_NATIVE_JOBS_HELP_PEEK", 0);   /* (PR #119) Deck-measured: opt-in on Windows */
#else
    s_help_peek = env_int("PS3_NATIVE_JOBS_HELP_PEEK", 1);
#endif
    s_heal = env_int("PS3_NATIVE_JOBS_HEAL", 1);
    s_j201e = env_int("PS3_PC_J201_EARLY", 1);   /* default on (Beast normal +5% fps, v2 4C/8T +0.6%, flight same) */
    s_lscache = env_int("PS3_NATIVE_JOBS_LSCACHE", 4);
    s_lazyw = env_int("PS3_NATIVE_JOBS_LAZYW", 1);
    s_evwait = env_int("PS3_NATIVE_JOBS_EVWAIT", 1);
    s_spintime = env_int("PS3_NATIVE_JOBS_SPINTIME", 1);
    s_mailflush = env_int("PS3_NATIVE_JOBS_MAILFLUSH", 1);
    { const int u = env_int("PS3_NATIVE_JOBS_POOL_SPIN_US", 100); s_pool_spin_us = u < 0 ? 0u : u > 100000 ? 100000u : (uint32_t)u; }
    { const int u = env_int("PS3_NATIVE_JOBS_WAIT_SPIN_US", 50); s_wait_spin_us = u < 0 ? 0u : u > 100000 ? 100000u : (uint32_t)u; }
    if (s_lscache < 1) s_lscache = 1;
    if (s_lscache > 8) s_lscache = 8;
    {   /* (mes) PS3_NATIVE_JOBS_HOT=<n>[,<us>] (see ready_pop) */
        const char* e = getenv("PS3_NATIVE_JOBS_HOT");
        if (e && *e) {
            char* q; long n = strtol(e, &q, 10);
            if (n < 0) n = 0;
            if (n > s_threads) n = s_threads;
            s_hot_n = (int)n;
            if (*q == ',') { const long us = strtol(q + 1, NULL, 10); if (us > 0 && us <= 1000000) s_hot_ns = (uint64_t)us * 1000u; }
        }
    }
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
    s_b204 = wws_204_batch_on(); s_b204_chk = s_b204 && (env_int("PS3_PC_J204", 0) & 8);   /* (native/lists) PS3_PC_J204 */
    critcuts_cfg();                   /* (critcuts) PS3_CRIT_RPASS / ANIM / PHYS / E204 */
}

/* ---- managers ------------------------------------------------------------------------------- */
#define MAX_MGRS 256
#define SLOT_MAX 2048                  /* entries per array (the game's arrays hold a few hundred) */
#define MQ_CAP   2048                  /* queued jobs per manager */

struct b204;                           /* (native/lists) a render pass's list builders as one item, see "the batch" */
typedef struct qjob { uint32_t slot, index, hi, lo; int module; uint64_t t_push, t_q; uint32_t cost; struct b204* b; } qjob;   /* t_q: (critprobe) TSC at the claim;
                                                                                                         cost: (critcuts) a 213 job's predicted ns */

typedef struct slot_state {
    uint32_t seq;                      /* the array's sequence byte this state belongs to (0x100 = none) */
    uint32_t claimed;                  /* entries [0, claimed) claimed */
    uint32_t k;                        /* entries [0, k) finished and published */
    uint8_t  done[SLOT_MAX];
    /* (critprobe, PS3_CRIT_PROBE only) per entry: job module, 1 queued / 2 running, the PPU side's tag and word */
    uint8_t  cp_mod[SLOT_MAX], cp_st[SLOT_MAX];
    uint16_t cp_tag[SLOT_MAX];
    uint32_t cp_aux[SLOT_MAX];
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
    volatile int rp_crit;              /* (critcuts) it has carried a render-pass job (204/210/208): a view's
                                          manager starts with other modules, so its first job doesn't tell */
    int      idx;                      /* (native/jobs) its index in s_mgr: its bit in the flush mailbox */
    /* (native/jobs) PS3_NATIVE_JOBS_EVWAIT: the progress word. Moves (mgr_progress) after the finished prefix advanced or
     * a claim changed something (jobs queued, a barrier / marker passed), after the words were written; a waiter that
     * found nothing to do sleeps on it (mgr_park). nwait: threads asleep on it (the wake is skipped at 0). */
    char     pad_prog[64];             /* (its own cache line: the pool's lock traffic stays off it) */
    volatile uint32_t prog;
    volatile long nwait;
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
        m->idx = (int)s_nmgr;
        s_mgr[s_nmgr] = m;
        __atomic_store_n(&s_nmgr, s_nmgr + 1, __ATOMIC_RELEASE);
        if (!s_mgr_hash[(ea >> 7) & 1023]) __atomic_store_n(&s_mgr_hash[(ea >> 7) & 1023], m, __ATOMIC_RELEASE);
        if (s_log)
            fprintf(stderr, "[jobs] manager %08X (wid %u, first job module %d): %s\n", ea, m->wid, m->module,
                    m->owned ? "native runner" : "SPURS");
    } else if (!m) {
        static int said;
        if (!said) { said = 1; fprintf(stderr, "[jobs] %u job managers: %08X and other new ones go to SPURS\n", MAX_MGRS, ea); }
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
static mgr_state* s_ready[3][RING_CAP];       /* (critcuts) ring 2: the critical ring, taken before 0 and 1 */
static uint64_t s_ready_t[RING_CAP];          /* ring 1: when each ticket was added (the aging) */
static volatile uint32_t s_rh[3], s_rt[3];
static SRWLOCK s_rlock = SRWLOCK_INIT;
static CONDITION_VARIABLE s_rcv = CONDITION_VARIABLE_INIT;
static volatile long s_rsleepers, s_rspinners;
static volatile uint32_t s_sf_ring_max;       /* (freeze-events) PS3_SLOWFRAME: the ready ring's deepest point */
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
static inline int crit_empty(void)
{
    return __atomic_load_n(&s_rh[2], __ATOMIC_ACQUIRE) == __atomic_load_n(&s_rt[2], __ATOMIC_ACQUIRE);
}
static inline int ready_empty(void)
{
    return __atomic_load_n(&s_rh[0], __ATOMIC_ACQUIRE) == __atomic_load_n(&s_rt[0], __ATOMIC_ACQUIRE)
        && __atomic_load_n(&s_rh[1], __ATOMIC_ACQUIRE) == __atomic_load_n(&s_rt[1], __ATOMIC_ACQUIRE) && crit_empty();
}
/* (critcuts) m's tickets go to the critical ring now (see "the main thread's job waits, cut" above) */
static inline int crit_ring(const mgr_state* m)
{
    const int md = m->module;
    if (md == 218) {
        const int w = __atomic_load_n(&g_wws_crit_window, __ATOMIC_RELAXED);
        return ((w & 1) && s_cut_anim) || ((w & 2) && s_cut_phys);
    }
    return s_cut_rpass && (md == 204 || md == 210 || md == 208 || m->rp_crit);
}
/* ring 1's oldest ticket waited longer than the age limit (no lock: a slot is rewritten only after the ring wraps) */
static int prio_low_aged(void)
{
    const uint32_t h = __atomic_load_n(&s_rh[1], __ATOMIC_ACQUIRE);
    if (!s_prio_age_ns || h == __atomic_load_n(&s_rt[1], __ATOMIC_ACQUIRE)) return 0;
    return now_ns() - s_ready_t[h % RING_CAP] >= s_prio_age_ns;
}

/* (jw) PS3_NATIVE_JOBS_WAKE1: one wake in flight at a time. The main thread flushes ~420 times a frame, often one job
 * each, 4-40 us apart; every flush that found the pool asleep paid a kernel wake (WakeConditionVariable ->
 * NtAlertThreadByThreadId, ~1-3 us). A woken thread takes its ticket and, seeing more, wakes the next sleeper itself
 * (ready_pop's chain), so a claim made while a wake is still in flight leaves the next wake to that thread.
 * s_wake_t = when the wake in flight was issued (0 = none; the woken thread clears it under s_rlock before it looks
 * for "more"); a wake older than WAKE1_NS is presumed lost (a sleeper counted but already woken by an earlier wake)
 * and the claim wakes again, so a lost wake costs at most that long, never a stall. Read and written under s_rlock:
 * a claim either sees the wake in flight before its taker looked for more (the taker then sees the new ticket), or
 * sees it cleared. s_wk_n (WAITSTAT): wakes by a claim, claims that left it to the wake in flight, chain wakes. */
#define WAKE1_NS 200000u
static uint64_t s_wake_t;
static volatile uint64_t s_wk_n[3];
static void ready_add_n(mgr_state* m, uint32_t n, int crit)   /* caller holds m->lock: n tickets for jobs just queued;
                                                                crit: (critcuts) the claim pushed a job main waits on next */
{
    if (!n) return;
    const int r = (crit || crit_ring(m)) ? 2 : prio_ring(m, prio_mode());
    if (r == 2) __atomic_add_fetch(&s_cut_crit_n, n, __ATOMIC_RELAXED);
    const uint64_t t = (r == 1 || s_wake1) ? now_ns() : 0;
    AcquireSRWLockExclusive(&s_rlock);
    if (s_rt[r] - s_rh[r] + n > RING_CAP) { fprintf(stderr, "[jobs] FATAL: ready ring full\n"); fflush(stderr); abort(); }
    for (uint32_t i = 0; i < n; i++) s_ready[r][(s_rt[r] + i) % RING_CAP] = m;
    if (r == 1) for (uint32_t i = 0; i < n; i++) s_ready_t[(s_rt[1] + i) % RING_CAP] = t;
    __atomic_store_n(&s_rt[r], s_rt[r] + n, __ATOMIC_RELEASE);
    {   /* (freeze-events) PS3_SLOWFRAME: the ring's deepest point (all rings) */
        const uint32_t dep = (s_rt[0] - s_rh[0]) + (s_rt[1] - s_rh[1]) + (s_rt[2] - s_rh[2]);
        if (dep > s_sf_ring_max) s_sf_ring_max = dep;
    }
    const long sl = s_rsleepers;
    int wake = sl && !__atomic_load_n(&s_rspinners, __ATOMIC_ACQUIRE);
    int left = 0;
    if (wake && s_wake1) {
        if (s_wake_t && t - s_wake_t < WAKE1_NS) { wake = 0; left = 1; }
        else s_wake_t = t;
    }
    ReleaseSRWLockExclusive(&s_rlock);
    if (s_waitstat && (wake || left)) __atomic_add_fetch(&s_wk_n[wake ? 0 : 1], 1, __ATOMIC_RELAXED);
    if (wake) WakeConditionVariable(&s_rcv);
}
/* (s1) a ticket of ring 1 taken (caller holds s_rlock): the longest wait, and whether the age limit chose it */
static __attribute__((noinline)) void prio_took_low(uint64_t t_add, int aged)
{
    const uint64_t w = now_ns() - t_add;
    s_prio_low_n++;
    if (aged) s_prio_aged_n++;
    if (w > s_prio_wait_max) s_prio_wait_max = w;
}
static SPU_THREAD_LOCAL uint32_t t_pool_idx;   /* (mainperf) the pool thread's index, for PS3_FT_POOL_IDLE */
/* (mainperf) the job module each pool thread runs now (-1 = none): the hitch catcher's "ovl" for pool threads */
static volatile int s_pool_mod[64], s_pool_zero[64];
static wws_worker* volatile s_pool_w[64];   /* (stall report) the worker a pool thread picked last */
static SPU_THREAD_LOCAL int t_cur_job_mod = -1;
int wws_cur_job_module(void) { return t_cur_job_mod; }   /* (m2, 2026-11-28) the job module this thread runs, -1 = none */
static volatile uint32_t s_pool_pc0[64];
/* (freeze-events) PS3_SLOWFRAME (include/ps3emu/ps3_slowframe.h, wws_sf.h): main's job waits and the jobs it ran
 * itself, per frame; each pool thread's jobs, busy and asleep time and wakes, as running totals. TSC reads only on
 * main's waits / jobs and around a pool thread's sleep and job: no lock, no kernel call. */
static SPU_THREAD_LOCAL int t_sf_main;          /* guest thread 1's host thread (ps3_slowframe.c marks it) */
static SPU_THREAD_LOCAL uint32_t t_sf_lr;       /* main's current wait hook's guest lr */
static wws_sf_pool s_sfp[WWS_SF_POOL_MAX] __attribute__((aligned(64)));
static struct { wws_sf_frame f; uint64_t mod_t[256]; uint32_t mod_n[256]; } s_sfm;   /* main only */
static inline uint64_t sf_tsc(void) { return cp_tsc(); }
void wws_sf_mark_main(void) { t_sf_main = 1; }
void wws_sf_take(wws_sf_frame* out)
{
    wws_sf_frame* f = &s_sfm.f;
    for (int k = 0; k < WWS_SF_TOPMOD; k++) { f->top_mod[k] = -1; f->top_n[k] = 0; f->top_t[k] = 0; }
    if (f->ran_n)
        for (int m = 0; m < 256; m++) {
            if (!s_sfm.mod_n[m]) continue;
            const uint64_t t = s_sfm.mod_t[m];
            int k = WWS_SF_TOPMOD;
            while (k > 0 && t > f->top_t[k - 1]) k--;
            if (k < WWS_SF_TOPMOD) {
                for (int j = WWS_SF_TOPMOD - 1; j > k; j--) { f->top_mod[j] = f->top_mod[j - 1]; f->top_n[j] = f->top_n[j - 1]; f->top_t[j] = f->top_t[j - 1]; }
                f->top_mod[k] = m; f->top_n[k] = s_sfm.mod_n[m]; f->top_t[k] = t;
            }
            s_sfm.mod_n[m] = 0; s_sfm.mod_t[m] = 0;
        }
    f->ring_max = __atomic_exchange_n(&s_sf_ring_max, 0u, __ATOMIC_RELAXED);
    f->threads = s_threads < WWS_SF_POOL_MAX ? s_threads : WWS_SF_POOL_MAX;
    f->pool = s_sfp;
    *out = *f;
    memset(f, 0, sizeof *f);
}
static __attribute__((noinline)) void sf_main_job(int module, uint64_t dt)
{
    s_sfm.f.ran_n++; s_sfm.f.ran_t += dt;
    s_sfm.mod_n[module & 255]++; s_sfm.mod_t[module & 255] += dt;
}
/* (mes) PS3_NATIVE_JOBS_HOT=<n>[,<us>]: the first n pool threads keep spinning for a ticket up to <us> microseconds
 * (default 2000) after their last job before they sleep; the others spin as before (3000 pauses, ~0.1 ms). A claim
 * wakes a sleeper only when nobody spins (ready_add_n), and the main thread's ~400 flushes a frame paid that wake
 * whenever the pool had gone to sleep between two flushes: WakeConditionVariable -> NtAlertThreadByThreadId, ~2% of
 * the main thread's samples at m08 (work/maps/main-engine-share.md). With a hot spinner the flush finds a spinner,
 * skips the wake, and the spinner starts the job without a kernel wake; a further ticket is chained from the pool
 * thread as before. Unlike WAKE1 (job-waits) no job starts later. The price is that many host cores spinning while
 * the game runs frames (the PC's idle cores). Which thread runs a job never changes its result (the runner is exact
 * whatever thread runs a job), so this is scheduling only. 0 = off (default until measured). s_hot_n / s_hot_ns:
 * with the other switches at the top. */
/* ---- (native/jobs) the progress word and the flush mailbox ---------------------------------------- */
static inline void mgr_progress(mgr_state* m)
{
    __atomic_add_fetch(&m->prog, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&m->nwait, __ATOMIC_SEQ_CST)) WakeByAddressAll((PVOID)&m->prog);
}
/* sleep until m's progress word is no longer `seen` (or `ms` pass). The waiter read `seen` BEFORE it last tested its
 * condition; a change after that read is either seen by WaitOnAddress's compare or wakes it (nwait is raised first). */
static volatile uint64_t s_park_n, s_park_ns;
static void mgr_park(mgr_state* m, uint32_t seen, DWORD ms)
{
    const uint64_t t0 = s_stats ? now_ns() : 0;
    __atomic_add_fetch(&m->nwait, 1, __ATOMIC_SEQ_CST);
    WaitOnAddress((volatile VOID*)&m->prog, &seen, sizeof seen, ms);
    __atomic_sub_fetch(&m->nwait, 1, __ATOMIC_SEQ_CST);
    if (t0) { __atomic_add_fetch(&s_park_ns, now_ns() - t0, __ATOMIC_RELAXED); __atomic_add_fetch(&s_park_n, 1, __ATOMIC_RELAXED); }
}
/* PS3_NATIVE_JOBS_MAILFLUSH: a flush sets its manager's bit; pool threads claim the managers whose bits they take.
 * Nothing is lost: the kicker leaves the claim to the pool only when a pool thread spins (it looks at the mailbox in
 * its spin and again after it counts itself a sleeper, before it sleeps) or none sleeps (every thread is between jobs
 * or running one, and looks at the mailbox before its next job); with a sleeper and no spinner it claims itself. A
 * claim with nothing new is harmless, so a bit taken late costs only a look. Every wait and token test empties the
 * mailbox first, so no waiter depends on the pool's timing. */
static void claim(mgr_state* m);
static volatile uint64_t s_mail[MAX_MGRS / 64] __attribute__((aligned(64)));
static volatile uint64_t s_mail_post, s_mail_self, s_mail_taken;
static inline int mail_pending(void)
{
    for (int i = 0; i < MAX_MGRS / 64; i++) if (__atomic_load_n(&s_mail[i], __ATOMIC_SEQ_CST)) return 1;
    return 0;
}
static void mail_drain(void)
{
    for (int i = 0; i < MAX_MGRS / 64; i++) {
        if (!__atomic_load_n(&s_mail[i], __ATOMIC_RELAXED)) continue;
        uint64_t b = __atomic_exchange_n(&s_mail[i], 0, __ATOMIC_SEQ_CST);
        while (b) {
            const int k = __builtin_ctzll(b);
            b &= b - 1;
            mgr_state* const m = s_mgr[i * 64 + k];
            if (m) { claim(m); if (s_stats) __atomic_add_fetch(&s_mail_taken, 1, __ATOMIC_RELAXED); }
        }
    }
}
/* 1 = posted (a pool thread claims it), 0 = the caller claims */
static int mail_post(mgr_state* m)
{
    __atomic_fetch_or(&s_mail[m->idx >> 6], 1ull << (m->idx & 63), __ATOMIC_SEQ_CST);
    const long sp = __atomic_load_n(&s_rspinners, __ATOMIC_SEQ_CST), sl = __atomic_load_n(&s_rsleepers, __ATOMIC_SEQ_CST);
    if (sp > 0 || sl == 0) { if (s_stats) __atomic_add_fetch(&s_mail_post, 1, __ATOMIC_RELAXED); return 1; }
    if (s_stats) __atomic_add_fetch(&s_mail_self, 1, __ATOMIC_RELAXED);
    return 0;
}

static mgr_state* ready_pop(void)
{
again:
    __atomic_add_fetch(&s_rspinners, 1, __ATOMIC_SEQ_CST);
    const uint64_t fp0 = (ready_empty() && PS3_FT_ON()) ? ps3_ft_now() : 0;   /* (mainperf) PS3_FT_POOL_IDLE */
    if (s_spintime) {                      /* (native/jobs) the same time on every CPU, not a PAUSE count */
        const uint64_t end = cp_tsc() + spin_ticks(s_pool_spin_us);
        for (unsigned spin = 1; ready_empty() && !(s_mailflush && mail_pending()); spin++) {
            CPU_PAUSE();
            if (!(spin & 15) && cp_tsc() >= end) break;
        }
    } else
    for (int spin = 0; spin < 3000 && ready_empty() && !(s_mailflush && mail_pending()); spin++)
        CPU_PAUSE();                       /* a burst's next job usually comes within microseconds */
    if (s_mailflush && mail_pending()) {   /* a kick left to the pool: claim it here, then take its ticket */
        __atomic_sub_fetch(&s_rspinners, 1, __ATOMIC_SEQ_CST);
        mail_drain();
        goto again;
    }
    if (__builtin_expect(t_pool_idx < (uint32_t)s_hot_n, 0) && ready_empty()) {   /* (mes) PS3_NATIVE_JOBS_HOT */
        const uint64_t h0 = now_ns();
        for (unsigned spin = 1; ready_empty(); spin++) {
            CPU_PAUSE();
            if (!(spin & 255) && now_ns() - h0 >= s_hot_ns) break;
        }
    }
    AcquireSRWLockExclusive(&s_rlock);
    __atomic_sub_fetch(&s_rspinners, 1, __ATOMIC_SEQ_CST);
    while (s_rh[0] == s_rt[0] && s_rh[1] == s_rt[1] && s_rh[2] == s_rt[2]) {
        __atomic_add_fetch(&s_rsleepers, 1, __ATOMIC_SEQ_CST);
        if (s_mailflush && mail_pending()) {   /* (native/jobs) a kick posted while this thread was going to sleep */
            __atomic_sub_fetch(&s_rsleepers, 1, __ATOMIC_SEQ_CST);
            ReleaseSRWLockExclusive(&s_rlock);
            mail_drain();
            AcquireSRWLockExclusive(&s_rlock);
            continue;
        }
#ifdef SZ1_DIAG
        const uint64_t fts = ft_kind_on(FT_POOL_SLEEP) ? ps3_ft_now() : 0;
#endif
        wws_sf_pool* const sfp = t_pool_idx < WWS_SF_POOL_MAX ? &s_sfp[t_pool_idx] : NULL;   /* (freeze-events) */
        const uint64_t sfs = sfp ? sf_tsc() : 0;
        if (sfp) sfp->state = -2;
        SleepConditionVariableSRW(&s_rcv, &s_rlock, INFINITE, 0);
        if (sfp) { sfp->sleep += sf_tsc() - sfs; sfp->sleeps++; sfp->state = -1; }
#ifdef SZ1_DIAG
        if (fts) ps3_ft_span(FT_POOL_SLEEP, t_ft_who, 0, 0, fts, ps3_ft_now());
#endif
        __atomic_sub_fetch(&s_rsleepers, 1, __ATOMIC_SEQ_CST);
        s_wake_t = 0;                      /* (jw) WAKE1: the wake in flight is taken up (before the look for "more") */
    }
    /* (critcuts) the critical ring first; then ring 0; ring 1 when ring 0 is empty or its oldest ticket is past the
     * age limit */
    int r, aged = 0;
    if (s_rh[2] != s_rt[2]) r = 2;
    else {
        r = s_rh[0] == s_rt[0];
        if (!r && s_rh[1] != s_rt[1] && prio_low_aged()) r = aged = 1;
    }
    mgr_state* m = s_ready[r][s_rh[r] % RING_CAP];
    if (r == 1) prio_took_low(s_ready_t[s_rh[1] % RING_CAP], aged);
    __atomic_store_n(&s_rh[r], s_rh[r] + 1, __ATOMIC_RELEASE);
    const int more = (s_rh[0] != s_rt[0] || s_rh[1] != s_rt[1] || s_rh[2] != s_rt[2]) && s_rsleepers;
    if (more && s_wake1) s_wake_t = now_ns();   /* (jw) the chain's wake is the one in flight now */
    ReleaseSRWLockExclusive(&s_rlock);
    if (more && s_waitstat) __atomic_add_fetch(&s_wk_n[2], 1, __ATOMIC_RELAXED);
    if (fp0) ps3_ft_span(PS3_FT_POOL_IDLE, t_pool_idx, 0, 0, fp0, ps3_ft_now());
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
/* (phys) PS3_NATIVE_JOBS_LIFO=<modules> (work/maps/physics-rewrite.md): a POOL thread takes the newest queued job
 * first when it is one of these modules. 0x4B902C kicks its 64 body jobs sorted with the biggest last; in FIFO the
 * longest (~105 us) started ~140 us after the first kick, behind the small ones, and ended the call (the main thread
 * waits for all of them). Any order of the queued jobs is a legal SPURS order (they are claimed, their dependencies
 * met); the finished prefix is still published in index order (done[]). Waiters that help keep taking the head
 * (the lowest index, the one they wait for). */
static __attribute__((noinline)) void phys_pick_locked(mgr_state* m)
{
    /* (critcuts) PS3_CRIT_PHYS: the queued 213 job with the longest predicted run moves to the head (the others keep
     * their order behind it). Any order of the queued jobs is a legal SPURS order (see LIFO below). */
    const uint32_t qh = m->qh, n = m->qt - qh < 128u ? m->qt - qh : 128u;
    uint32_t best = 0, bc = 0;
    for (uint32_t i = 0; i < n; i++) {
        const qjob* q = &m->q[(qh + i) % MQ_CAP];
        if (q->module == 213 && q->cost > bc) { bc = q->cost; best = i; }
    }
    if (!best || bc <= m->q[qh % MQ_CAP].cost) return;
    const qjob b = m->q[(qh + best) % MQ_CAP];
    for (uint32_t i = best; i > 0; i--) m->q[(qh + i) % MQ_CAP] = m->q[(qh + i - 1) % MQ_CAP];
    m->q[qh % MQ_CAP] = b;
    s_cut_pick_n++;
}
static int mq_pop_pool_locked(mgr_state* m, qjob* out)
{
    if (s_cut_phys && m->module == 218 && m->qt - m->qh >= 2) phys_pick_locked(m);
    if (s_lifo_any && m->qt - m->qh >= 2) {
        const qjob* t = &m->q[(m->qt - 1) % MQ_CAP];
        if (t->module >= 0 && t->module < 256 && s_lifo[t->module]) { *out = *t; m->qt--; return 1; }
    }
    return mq_pop_locked(m, out);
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
/* ---- pc_stats.h: job programs per frame, as PC code / as translated code, from s_mod_jobs and the natives' own counts.
 * Rows "all"; the eight most frequent kinds get rows of their own once enough jobs have run to tell which they are ---- */
uint64_t wws_njob_pc_count(int module);
#define PCS_KINDS 8
static void pcs_jobs_frame(void)
{
    static uint64_t was_all[256], was_pc[256], *all[2], *own[PCS_KINDS][2];
    static char name[PCS_KINDS][2][48];
    static int kind[PCS_KINDS], kinds;
    if (!all[0]) {
        all[0] = pc_stat_slot("Jobs", "as PC code", "job programs run as PC code", PC_STAT_COUNT);
        all[1] = pc_stat_slot("Jobs", "as translated code", "job programs run as translated PS3 code", PC_STAT_COUNT);
    }
    if (!kinds && s_jobs_total >= 200000u) {
        uint8_t taken[256] = { 0 };
        for (; kinds < PCS_KINDS; kinds++) {
            int best = -1;
            for (int m = 0; m < 256; m++) if (!taken[m] && s_mod_jobs[m] && (best < 0 || s_mod_jobs[m] > s_mod_jobs[best])) best = m;
            if (best < 0) break;
            taken[best] = 1; kind[kinds] = best;
            for (int k = 0; k < 2; k++) {
                snprintf(name[kinds][k], sizeof name[0][0], "job %d, %s", best, k ? "translated" : "PC code");
                own[kinds][k] = pc_stat_slot("Jobs", name[kinds][k], "job programs of this one kind", PC_STAT_COUNT);
            }
        }
    }
    for (int m = 0; m < 256; m++) {
        const uint64_t total = __atomic_load_n(&s_mod_jobs[m], __ATOMIC_RELAXED);
        uint64_t pc = wws_njob_pc_count(m);
        if (m == 204) pc += __atomic_load_n(&s_cut_e204_n, __ATOMIC_RELAXED);
        const uint64_t dt = total - was_all[m];
        uint64_t dp = pc - was_pc[m];
        was_all[m] = total; was_pc[m] = pc;
        if (dp > dt) dp = dt;                   /* (the two are counted a moment apart) */
        if (!dt) continue;
        pc_stat_add(all[0], dp); pc_stat_add(all[1], dt - dp);
        for (int i = 0; i < kinds; i++) if (kind[i] == m) { pc_stat_add(own[i][0], dp); pc_stat_add(own[i][1], dt - dp); }
    }
}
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
static int advance_locked(mgr_state* m, uint32_t s)   /* 1 = the prefix moved (published) */
{
    slot_state* ss = &m->s[s];
    uint32_t k = ss->k;
    while (k < ss->claimed && ss->done[k]) k++;
    if (k != ss->k) { ss->k = k; publish_k(m, s, k); return 1; }
    return 0;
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
    __atomic_store_n(&ss->seq, 0x100, __ATOMIC_SEQ_CST);   /* no generation while done[] is cleared: pred_own reads both without the lock */
    ss->claimed = 0;
    ss->k = 0;
    memset(ss->done, 0, sizeof ss->done);
    if (g_crit_probe) { memset(ss->cp_st, 0, sizeof ss->cp_st); memset(ss->cp_tag, 0, sizeof ss->cp_tag); }
    {   /* The game's reset leaves the word at 0. Should it ever not be: the entries below it are finished for
         * the game and are not run again, and the check above holds from here on (no reset per claim). */
        uint32_t w = G16(m->ea + MGR_QUAD + 16 * s + 2);
        const uint32_t widx = G32(arr_hdr(m->ea, s) + ARR_WIDX);
        if (w > widx) w = widx;
        if (w > SLOT_MAX) w = SLOT_MAX;
        if (w && !(s_nodetect && !force)) { memset(ss->done, 1, w); ss->claimed = ss->k = w; }
    }
    __atomic_store_n(&ss->seq, seq, __ATOMIC_RELEASE);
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
        if (g_crit_probe) { memset(m->s[s].cp_st, 0, sizeof m->s[s].cp_st); memset(m->s[s].cp_tag, 0, sizeof m->s[s].cp_tag); }
    }
    return 1;
}

/* ---- (native/lists, 2026-12-14) the batch: PS3_PC_J204 bit 1 --------------------------------------------------------
 * A render pass's list builders (module 204) become claimable together, when its culls have counted the barrier cell
 * down: ~100-130 entries, ~70% of them with nothing to draw. One queue item and one wake for the run of them instead of
 * one each. Whoever takes the item prepares it (wws_204_scan: the pass's headers read once, every entry's inputs, the
 * empty entries finished), adds helper tickets when there is work for more threads (by the items to draw), and all of
 * them take the live entries one by one, the big ones first. The last one out marks the whole run finished: the finished
 * prefix is published once, at the batch's end, the same words the entries would have left one by one. An entry the
 * native declines runs its SPU job here as before; one that is no 204 of the known form goes back to the queue. */
typedef struct b204 {
    struct b204* next;
    uint32_t slot, first, n, nlive;
    volatile uint32_t take, done;
    volatile long refs;
    wws_204_ent e[SLOT_MAX];
    uint16_t live[SLOT_MAX];
    uint8_t ran[SLOT_MAX];             /* the check: how often each entry was run */
} b204;
static volatile uint32_t s_bck_n, s_bck_bad, s_bck_ent, s_bck_pub;
static int s_b204;                     /* on (read with the other switches) */
static b204* s_b204_free;
static SRWLOCK s_b204_lock = SRWLOCK_INIT;
static b204* b204_get(void)
{
    AcquireSRWLockExclusive(&s_b204_lock);
    b204* b = s_b204_free;
    if (b) s_b204_free = b->next;
    ReleaseSRWLockExclusive(&s_b204_lock);
    return b ? b : (b204*)malloc(sizeof *b);
}
static void b204_put(b204* b)
{
    if (__atomic_sub_fetch(&b->refs, 1, __ATOMIC_ACQ_REL)) return;
    AcquireSRWLockExclusive(&s_b204_lock);
    b->next = s_b204_free; s_b204_free = b;
    ReleaseSRWLockExclusive(&s_b204_lock);
}
static int b204_gather_locked(mgr_state* m, uint32_t s, slot_state* ss, uint32_t base, uint32_t widx, uint32_t hi, uint32_t lo)
{
    if (g_crit_probe || ((hi >> 16) & 511) < 0x60 || module_of_desc(lo, (hi >> 16) & 511) != 204 || !wws_204_batch_on()) return 0;
    b204* b = b204_get();
    if (!b) return 0;
    const uint32_t i0 = ss->claimed, end = widx < SLOT_MAX ? widx : SLOT_MAX;
    uint32_t k = 0, h = hi, l = lo;
    do {
        b->e[k].hi = h; b->e[k].lo = l; k++;
        if (i0 + k >= end) break;
        ent_read(base, i0 + k, &h, &l);
    } while (h == hi);                                 /* the same kind of entry (type 1, the same descriptor length) */
    if (s_b204_chk) memset(b->ran, 0, k);
    b->slot = s; b->first = i0; b->n = k; b->nlive = 0; b->take = b->done = 0; b->refs = 1;
    qjob j = { s, i0, hi, lo, 204, s_stats ? now_ns() : 0 };
    j.b = b;
    if (s_cut_rpass) m->rp_crit = 1;
    __atomic_add_fetch(&m->running, 1, __ATOMIC_ACQ_REL);
    mq_push_locked(m, &j);
    ss->claimed += k;
    return 1;
}

/* claim what can be claimed (caller holds m->lock); 1 = something changed (jobs queued, entries passed, the prefix) */
static int claim_locked(mgr_state* m)
{
    int changed = reinit_check_locked(m, 0);
    uint32_t pushed = 0;
    int crit = 0;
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
                    /* opened between the test and the store: cell_opened may have looked before it (nobody would claim on) */
                    __atomic_thread_fence(__ATOMIC_SEQ_CST);
                    if (G16(lo) != 0) break;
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
            if (type == 1 && s_b204 && (m->rp_crit || !s_cut_rpass) && b204_gather_locked(m, s, ss, base, widx, hi, lo)) {
                pushed++; changed = 1;                 /* (native/lists) the run of 204 entries from i: one item */
                continue;
            }
            if (type == 1) {
#ifdef SZ1_DIAG
                qjob j = { s, i, hi, lo, module_of_desc(lo, (hi >> 16) & 511), now_ns() };
#else
                qjob j = { s, i, hi, lo, module_of_desc(lo, (hi >> 16) & 511), s_stats ? now_ns() : 0, 0 };
#endif
                if (g_crit_probe) { j.t_q = cp_tsc(); ss->cp_mod[i] = (uint8_t)j.module; ss->cp_st[i] = 1; ss->cp_tag[i] = 0; }
                if (s_cut_phys && j.module == 213) j.cost = phys_cost(lo);   /* (critcuts) */
                if (s_cut_rpass && !m->rp_crit && (j.module == 204 || j.module == 210 || j.module == 208)) m->rp_crit = 1;
                /* (critcuts) 201 shares the anim/physics manager and main waits on it soon after its kick (the probe's
                 * TOKOTHER): with the render passes promoted it starved (main ran it, 0.35-0.46 ms a frame), so its
                 * claim's tickets go ahead too */
                if (s_cut_rpass && j.module == 201) crit = 1;
                __atomic_add_fetch(&m->running, 1, __ATOMIC_ACQ_REL);
                mq_push_locked(m, &j);
                pushed++;
            } else {
                ss->done[i] = 1;                       /* type 3: claimed, nothing else */
            }
            ss->claimed++;
            changed = 1;
        }
        changed |= advance_locked(m, s);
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
    ready_add_n(m, pushed, crit);
    return changed;
}
static void claim(mgr_state* m)
{
    AcquireSRWLockExclusive(&m->lock);
    const int changed = claim_locked(m);
    ReleaseSRWLockExclusive(&m->lock);
    if (changed) mgr_progress(m);     /* (native/jobs) waiters asleep on m look again */
}

/* a dependency cell reached 0: barriers waiting on it may pass */
static void cell_opened(uint32_t cell, mgr_state* from)
{
    int owner_owned = 0, any = 0;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);   /* the cell's 0 is out before blocked_cell is read (claim_locked's other half) */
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

static mgr_state* owned(uint32_t ea);
static int token_slot(uint32_t mgr, uint32_t tok);
static uint32_t words_min(uint32_t mgr, uint32_t s);
/* ---- (critprobe) PS3_CRIT_PROBE: the job side (include/ps3emu/crit_probe.h; work/maps/critical-jobs) ------------
 * The wait classification: while the main thread waits on a runner-owned manager, the time goes, in small steps
 * (every spin of wait_until, every polled test), to the state of the waited array's FIRST UNFINISHED entry k (the
 * prefix rule: a token reads "done" only when every entry before it is done): queued / running / not claimed / held
 * by a barrier / run by the waiter itself, its module, and whether k is the waited entry itself (own) or an older
 * one. Per job: claim->start, run time, who ran it; joins with the tags the PPU side puts on kicked tokens. */
volatile uint64_t g_cp_frames;
volatile uint64_t g_cp_fe[8], g_cp_fe_sum[8], g_cp_fe_n[8];
static SPU_THREAD_LOCAL int t_cp_site = -1;      /* the main thread's current wait site (the wait hooks set it) */
static SPU_THREAD_LOCAL int t_cp_help_mod = -1;  /* help_one: the module of the job this waiter just ran */
static SPU_THREAD_LOCAL uint32_t t_cp_helped;    /* jobs run by this thread as a waiter */
static SPU_THREAD_LOCAL int t_cp_in_cde2c, t_cp_in_drain;
static SPU_THREAD_LOCAL uint64_t t_cp_pt;        /* polled sites: the open interval's start (a not-done test) */
static SPU_THREAD_LOCAL int t_cp_pcls = -1, t_cp_pown, t_cp_psite;
static SPU_THREAD_LOCAL uint32_t t_cp_tt_mgr, t_cp_tt_tok;   /* the token test's arguments */
static SPU_THREAD_LOCAL uint64_t t_cp_anim[2][CPST_N][CPM_N], t_cp_anim_own, t_cp_anim_sum;   /* this pass's anim polls */
static SRWLOCK s_cp_lock = SRWLOCK_INIT;
static uint64_t s_cp_q0, s_cp_t0;
double wws_crit_tsc_per_us(void)
{
    LARGE_INTEGER f, c; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c);
    const double us = (double)(c.QuadPart - (int64_t)s_cp_q0) * 1e6 / (double)f.QuadPart;
    return us > 1000.0 ? (double)(cp_tsc() - s_cp_t0) / us : 3000.0;
}
static double s_cp_tus = 3000.0;   /* ticks per us, refreshed by the log thread */

/* (native/jobs) PS3_NATIVE_JOBS_SPINTIME: spins by time. TSC ticks per microsecond from two clock reads once 20 ms have
 * passed since the start (no benchmark), 3000 (a 3 GHz TSC) before that; the spins themselves read only the TSC (QPC
 * is a slow call on some PCs: the #15 logs). */
static uint64_t s_cal_tsc0, s_cal_qpc0;
static volatile double s_tsc_us;
static uint64_t spin_ticks(uint32_t us)
{
    double t = s_tsc_us;
    if (t <= 0.0) {
        LARGE_INTEGER f, c; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c);
        const double el = (double)(c.QuadPart - (int64_t)s_cal_qpc0) * 1e6 / (double)f.QuadPart;
        if (!s_cal_qpc0 || el < 20000.0) return (uint64_t)us * 3000u;
        t = (double)(cp_tsc() - s_cal_tsc0) / el;
        if (t < 1.0) t = 1.0;
        s_tsc_us = t;
    }
    return (uint64_t)((double)us * t);
}

/* the module of entry i read from the guest (an entry not claimed yet): >0 a job's module, <0 = -1 - its type */
static int cp_entry_mod_guest(mgr_state* m, uint32_t s, uint32_t i)
{
    const uint32_t base = G32(arr_hdr(m->ea, s) + ARR_BASE);
    const uint32_t hi = G32(base + 8 * i), lo = G32(base + 8 * i + 4);
    if ((hi & 0xFFFF) != 1) return -1 - (int)(hi & 0xFFFF);
    return module_of_desc(lo, (hi >> 16) & 511);
}
/* -1 = done; else (older << 8) | (state << 4) | module group */
static int cp_classify(mgr_state* m, uint32_t s, uint32_t t, int token, int* owndone)
{
    slot_state* ss = &m->s[s & 1];
    const uint32_t k = __atomic_load_n(&ss->k, __ATOMIC_ACQUIRE), cl = __atomic_load_n(&ss->claimed, __ATOMIC_ACQUIRE);
    *owndone = 0;
    if ((token && k >= t) || k >= SLOT_MAX) return -1;
    int state, mod;
    if (k >= cl) {
        const int em = cp_entry_mod_guest(m, s & 1, k);
        state = (em == -3 || m->blocked_cell) ? CPST_BARRIER : CPST_UNCLAIMED;
        mod = em > 0 ? em : 0;
    } else {
        state = ss->cp_st[k] == 2 ? CPST_RUNNING : CPST_QUEUED;
        mod = ss->cp_mod[k];
    }
    if (token && t >= 1 && t - 1 < SLOT_MAX) *owndone = ss->done[t - 1];
    return ((token && k + 1 != t) << 8) | (state << 4) | cp_modg(mod);
}
static inline int cp_helped_cls(int cls) { return (cls & 0x100) | (CPST_HELPED << 4) | cp_modg(t_cp_help_mod); }
static inline void cp_add(int site, int cls, int owndone, uint64_t dt)
{
    if (cls < 0 || site < 0) return;
    __atomic_add_fetch(&g_cp_wait.t[site][(cls >> 8) & 1][(cls >> 4) & 15][cls & 15], dt, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_cp_wait.total[site], dt, __ATOMIC_RELAXED);
    if (owndone) __atomic_add_fetch(&g_cp_wait.owndone[site], dt, __ATOMIC_RELAXED);
}
static void cp_event(mgr_state* m, uint32_t s, uint32_t t, int token, int site)
{
    __atomic_add_fetch(&g_cp_wait.events[site], 1, __ATOMIC_RELAXED);
    if (!token || !t || t - 1 >= SLOT_MAX) return;
    slot_state* ss = &m->s[s & 1];
    const int mod = t - 1 < __atomic_load_n(&ss->claimed, __ATOMIC_ACQUIRE) ? ss->cp_mod[t - 1] : cp_entry_mod_guest(m, s & 1, t - 1);
    __atomic_add_fetch(&g_cp_wait.own_mod[site][cp_modg(mod > 0 ? mod : 0)], 1, __ATOMIC_RELAXED);
}

/* the polled sites (anim polls, the drain): an interval from a not-done test to the next test is waiting */
static inline void cp_poll_close(uint64_t now)
{
    if (t_cp_pcls < 0) return;
    const uint64_t dt = now - t_cp_pt;
    const int cls = t_cp_pcls;
    if (t_cp_psite == CPS_ANIM) {
        t_cp_anim[(cls >> 8) & 1][(cls >> 4) & 15][cls & 15] += dt;
        t_cp_anim_sum += dt;
        if (t_cp_pown) t_cp_anim_own += dt;
    } else cp_add(t_cp_psite, cls, t_cp_pown, dt);
    t_cp_pcls = -1;
}
void wws_crit_anim_pass(int idle)
{
    if (!g_crit_probe) return;
    const uint64_t now = cp_tsc();
    if (t_cp_psite == CPS_ANIM) cp_poll_close(now);
    if (idle) {
        for (int r = 0; r < 2; r++) for (int st = 0; st < CPST_N; st++) for (int g = 0; g < CPM_N; g++)
            if (t_cp_anim[r][st][g]) cp_add(CPS_ANIM, (r << 8) | (st << 4) | g, 0, t_cp_anim[r][st][g]);
        g_cp_wait.owndone[CPS_ANIM] += t_cp_anim_own;
        if (t_cp_anim_sum) g_cp_wait.events[CPS_ANIM]++;
    } else g_cp_wait.anim_productive += t_cp_anim_sum;
    memset(t_cp_anim, 0, sizeof t_cp_anim);
    t_cp_anim_own = t_cp_anim_sum = 0;
}
void wws_crit_cde2c(int in) { t_cp_in_cde2c = in; }

/* tokens of the PPU side: the manager from the token's pool slot byte (the game's table at 0x0099F698, 384 bytes a
 * manager: how 0x32F24 finds an anim token's manager); the entry = the token's index - 1 */
static mgr_state* cp_tok_mgr(uint32_t tok, int* s, uint32_t* t)
{
    const int8_t slot = (int8_t)G8(tok);
    if (slot < 0) return NULL;
    mgr_state* m = owned((uint32_t)(384 * (int32_t)slot) + G32(0x0099F698u));
    if (!m) return NULL;
    *s = token_slot(m->ea, tok);
    *t = G16(tok + 2);
    return m;
}
static volatile uint64_t s_cp_tag_bad, s_cp_tag_ok;
void wws_crit_tag_token(uint32_t tok, uint16_t tag, uint32_t aux)
{
    int s; uint32_t t;
    mgr_state* m = cp_tok_mgr(tok, &s, &t);
    if (!m || s < 0 || !t || t - 1 >= SLOT_MAX) { s_cp_tag_bad++; return; }
    s_cp_tag_ok++;
    m->s[s].cp_aux[t - 1] = aux;
    __atomic_store_n(&m->s[s].cp_tag[t - 1], tag, __ATOMIC_RELEASE);
}
int wws_crit_token_state(uint32_t tok)
{
    int s; uint32_t t;
    mgr_state* m = cp_tok_mgr(tok, &s, &t);
    if (!m) return -1;
    if (s < 0 || words_min(m->ea, (uint32_t)s) >= t) return 0;
    if (!t || t - 1 >= SLOT_MAX) return -1;
    slot_state* ss = &m->s[s];
    if (ss->done[t - 1]) return 0;
    if (t - 1 >= __atomic_load_n(&ss->claimed, __ATOMIC_ACQUIRE)) return 3;
    return ss->cp_st[t - 1] == 2 ? 2 : 1;
}

/* B3 / B5: the 0x4B902C call scope; the latest-ending 213 job of the open call */
static int s_cp_call = -1;
static uint64_t s_cp_max_end[2];
static uint32_t s_cp_crit_pos, s_cp_crit_shapes, s_cp_crit_chg; static uint64_t s_cp_crit_dur;
void wws_crit_phys_call(int call, int open)
{
    AcquireSRWLockExclusive(&s_cp_lock);
    if (open) { s_cp_call = call; s_cp_max_end[call & 1] = 0; s_cp_crit_dur = 0; }
    else {
        if (s_cp_max_end[call & 1] && s_cp_crit_dur) {
            const uint32_t d = s_cp_crit_pos / 7 > 9 ? 9 : s_cp_crit_pos / 7;
            g_cp_phys.crit_pos_hist[d]++; g_cp_phys.crit_n++; g_cp_phys.crit_chg += s_cp_crit_chg;
            g_cp_phys.crit_dur += s_cp_crit_dur; g_cp_phys.crit_shapes += s_cp_crit_shapes;
        }
        s_cp_call = -1;
    }
    ReleaseSRWLockExclusive(&s_cp_lock);
}
uint64_t wws_crit_call_max_end(int call) { return s_cp_max_end[call & 1]; }
static volatile int s_cp_want_poll; static volatile uint64_t s_cp_first_poll;
void wws_crit_want_anim_poll(void) { s_cp_first_poll = 0; s_cp_want_poll = 1; }
uint64_t wws_crit_first_anim_poll(void) { return s_cp_first_poll; }

#define CP_BODY_CAP 4096u
static struct { uint32_t body; float ldur; } s_cp_body[CP_BODY_CAP];
static void cp_job213(const qjob* q, uint16_t tag, uint32_t aux, uint64_t t0, uint64_t t1, uint64_t ql)
{
    cp_phys_t* P = &g_cp_phys;
    uint32_t param = aux;
    const uint32_t k132 = G32(q->lo + 132);
    int untagged = 0, mism = 0;
    if (!(tag & 0x8000)) { untagged = 1; param = k132; } else if (k132 != aux) mism = 1;
    const uint32_t out = param ? G32(param + 116) : 0;
    const uint32_t body = param ? G32(param + 64) : 0, nsh = param ? G32(param + 100) : 0;
    const uint32_t sig_new = out ? G32(out + 4) : 0, ovf = out ? G8(out + 8) : 0, nc = out ? G16(out + 10) : 0;
    const uint32_t sig_old = body ? G32(body + 96) : 0;
    const int chg = out && sig_new != sig_old;
    const uint64_t d = t1 - t0;
    const double us = (double)d / s_cp_tus;
    const int hb = us < 10 ? 0 : us < 30 ? 1 : us < 60 ? 2 : us < 120 ? 3 : 4;
    const uint32_t pos = tag & 63, callno = (tag >> 6) & 1, hashed = (tag >> 7) & 1, same = (tag >> 8) & 1;
    AcquireSRWLockExclusive(&s_cp_lock);
    P->j_n++; P->j_hist[hb]++; P->j_untagged += untagged; P->j_key_mismatch += mism; P->j_overflow += ovf != 0; P->j_contacts += nc;
    if (chg) { P->j_chg_n++; P->j_chg_t += d; } else { P->j_nochg_n++; P->j_nochg_t += d; }
    if (!untagged && hashed && same) { P->j_same_n++; P->j_same_t += d; P->j_same_chg += chg; }
    if (!untagged) {
        const uint32_t dec = pos / 7 > 9 ? 9 : pos / 7;
        P->q_dec_t[dec] += ql; P->q_dec_n[dec]++; P->r_dec_t[dec] += d;
        P->j_n_c[callno]++; P->j_chg_c[callno] += chg; P->j_t_c[callno] += d;
        if (s_cp_call == (int)callno && t1 > s_cp_max_end[callno]) {
            s_cp_max_end[callno] = t1; s_cp_crit_pos = pos; s_cp_crit_dur = d; s_cp_crit_shapes = nsh; s_cp_crit_chg = chg;
        }
    }
    if (body) {
        const float ly = (float)log(us + 1.0);
        uint32_t sl = (body * 2654435761u) & (CP_BODY_CAP - 1);
        for (int i = 0; i < 64 && s_cp_body[sl].body && s_cp_body[sl].body != body; i++) sl = (sl + 1) & (CP_BODY_CAP - 1);
        if (s_cp_body[sl].body == body) {
            const double x = s_cp_body[sl].ldur, y = ly;
            P->cor_n++; P->cor_x += x; P->cor_y += y; P->cor_xx += x * x; P->cor_yy += y * y; P->cor_xy += x * y;
        }
        if (!s_cp_body[sl].body || s_cp_body[sl].body == body) { s_cp_body[sl].body = body; s_cp_body[sl].ldur = ly; }
        const double x = (double)nsh, y = ly;
        P->cs_n++; P->cs_x += x; P->cs_y += y; P->cs_xx += x * x; P->cs_yy += y * y; P->cs_xy += x * y;
    }
    ReleaseSRWLockExclusive(&s_cp_lock);
}
static inline void cp_min(volatile uint64_t* p, uint64_t v) { uint64_t o = *p; while (v < o && !__atomic_compare_exchange_n(p, &o, v, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {} }
static inline void cp_max(volatile uint64_t* p, uint64_t v) { uint64_t o = *p; while (v > o && !__atomic_compare_exchange_n(p, &o, v, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {} }
static int cp_pass_of(uint32_t mgr)
{
    const int n = g_cp_npass;
    for (int i = 0; i < n && i < CP_PASSES; i++) if (g_cp_pass[i].mgr == mgr) return i;
    return -1;
}
static void cp_pass_job(int pi, const qjob* q, uint64_t t0, uint64_t t1, uint64_t ql)
{
    cp_pass_t* P = &g_cp_pass[pi];
    const uint64_t w0 = g_cp_walk0, s0 = t0 > w0 ? t0 - w0 : 0, e0 = t1 > w0 ? t1 - w0 : 0, d = t1 - t0;
    const int mod = q->module;
    if (mod == 210 || mod == 208) {
        __atomic_add_fetch(&P->cull_n, 1, __ATOMIC_RELAXED); __atomic_add_fetch(&P->cull_run, d, __ATOMIC_RELAXED);
        __atomic_add_fetch(&P->cull_q, ql, __ATOMIC_RELAXED);
        cp_min(&P->f_cull_first, s0); cp_max(&P->f_cull_last, e0);
    } else if (mod == 204) {
        __atomic_add_fetch(&P->b_n, 1, __ATOMIC_RELAXED); __atomic_add_fetch(&P->b_run, d, __ATOMIC_RELAXED);
        __atomic_add_fetch(&P->b_q, ql, __ATOMIC_RELAXED);
        cp_min(&P->f_b_first, s0); cp_max(&P->f_b_last, e0);
        /* the job's 64-byte entry (view+0x780 array): a word of its descriptor that points into the array */
        const uint32_t view = P->view, base = G32(view + 0x780), n = G32(view + 0x784), len = (q->hi >> 16) & 511;
        uint32_t ent = 0;
        if (base && n && n < 4096)
            for (uint32_t o = 0; o + 4 <= len; o += 4) { const uint32_t w = G32(q->lo + o); if (w >= base && w < base + 64 * n) { ent = base + ((w - base) & ~63u); break; } }
        if (!ent) __atomic_add_fetch(&P->b_unknown, 1, __ATOMIC_RELAXED);
        else if (G32(ent + 0x18) == 0) { __atomic_add_fetch(&P->b_empty_n, 1, __ATOMIC_RELAXED); __atomic_add_fetch(&P->b_empty_run, d, __ATOMIC_RELAXED); }
    }
}
static void cp_job_end(mgr_state* m, const qjob* q, uint64_t t0, uint64_t t1)
{
    const int mod = q->module & 255;
    const uint64_t d = t1 - t0, ql = q->t_q && t0 > q->t_q ? t0 - q->t_q : 0;
    __atomic_add_fetch(&g_cp_jobs.n[mod], 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_cp_jobs.run[mod], d, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_cp_jobs.queue[mod], ql, __ATOMIC_RELAXED);
    if (ql > g_cp_jobs.qmax[mod]) g_cp_jobs.qmax[mod] = ql;
    if (!t_jd_pool) { __atomic_add_fetch(&g_cp_jobs.main_n[mod], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_cp_jobs.main_run[mod], d, __ATOMIC_RELAXED); }
    slot_state* ss = &m->s[q->slot & 1];
    const uint16_t tag = __atomic_load_n(&ss->cp_tag[q->index], __ATOMIC_ACQUIRE);
    const uint32_t aux = ss->cp_aux[q->index];
    if (mod == 213) cp_job213(q, tag, aux, t0, t1, ql);
    else if (mod == 220 && (tag & 0x8000)) {
        const int f = tag & 15, b = (tag >> 4) & 3;
        __atomic_add_fetch(&g_cp_q_n[f], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_cp_q_run[f], d, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_cp_q_queue[f], ql, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_cp_q_band_n[b], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_cp_q_band_run[b], d, __ATOMIC_RELAXED);
    } else if (mod == 218 && (tag & 0x8000)) {
        const int b = tag & 3, v = (tag >> 2) & 3;
        __atomic_add_fetch(&g_cp_anim.job_band_n[b], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_cp_anim.job_band_run[b], d, __ATOMIC_RELAXED);
        __atomic_add_fetch(&g_cp_anim.job_vis_n[v], 1, __ATOMIC_RELAXED); __atomic_add_fetch(&g_cp_anim.job_vis_run[v], d, __ATOMIC_RELAXED);
    }
    const int pi = g_cp_npass ? cp_pass_of(m->ea) : -1;
    if (pi >= 0) cp_pass_job(pi, q, t0, t1, ql);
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
static volatile int s_main_lw;         /* (main-waits) the main thread stands in the light wait 0x350CE0 */
static void light_wake_kicker(void);   /* below */
typedef struct wset wset;
static wws_worker* wset_pick(wset* s, uint32_t spu, int module);
/* ws: the running thread's workers. (native/jobs) PS3_NATIVE_JOBS_LAZYW: one is picked only when the lifted job runs
 * (or the verify mode needs it): a job its native module runs touches no local store and moves no cached code. */
static void b204_run(wset* ws, uint32_t own_spu, mgr_state* m, const qjob* q);
static void run_one(wset* ws, uint32_t own_spu, mgr_state* m, const qjob* q)
{
    if (q->b) { b204_run(ws, own_spu, m, q); return; }   /* (native/lists) */
    const uint64_t ja0 = q->module == 204 ? j4p_tsc() : 0;
    const uint32_t base = G32(arr_hdr(m->ea, q->slot) + ARR_BASE);
    const uint32_t pair = base + 8 * (q->index ^ 1);
    wws_job j = { m->ea, q->slot, q->index, q->hi, q->lo, G32(pair), G32(pair + 4), m->wid, m->spurs };
    uint32_t tok = 0xFF;
    wws_worker* w = NULL;
    if (q->module == 223) { w = wset_pick(ws, own_spu, q->module); tok = token_take(); wws_worker_set_spu_num(w, tok); }
    else if (!s_lazyw || wws_nmod_mode() == 2) { w = wset_pick(ws, own_spu, q->module); wws_worker_set_spu_num(w, own_spu); }
#ifdef SZ1_DIAG
    const int ft = ft_kind_on(FT_JOB_RUN);
    const uint64_t ft0 = ft ? ps3_ft_now() : 0;
    const uint64_t ftl = ft && q->t_push ? (now_ns() - q->t_push) / 1000u : 0;
#endif
    const uint64_t t0 = s_stats ? now_ns() : 0;
    const uint64_t fj0 = PS3_FT_ON() ? ps3_ft_now() : 0;   /* (mainperf) PS3_FT_POOL_JOB */
    if (t_jd_pool && t_pool_idx < 64) s_pool_mod[t_pool_idx] = q->module;
    t_cur_job_mod = q->module;          /* (m2) wws_cur_job_module: who writes what an SPU PUT carries */
    uint64_t cpt0 = 0;
    if (g_crit_probe) { m->s[q->slot & 1].cp_st[q->index] = 2; cpt0 = cp_tsc(); }
    /* (freeze-events) PS3_SLOWFRAME: who runs this job, and for how long */
    wws_sf_pool* const sfp = (t_jd_pool && t_pool_idx < WWS_SF_POOL_MAX) ? &s_sfp[t_pool_idx] : NULL;
    if (sfp) sfp->state = q->module & 255;
    else if (t_sf_main && __atomic_load_n(&s_rsleepers, __ATOMIC_RELAXED) && !ready_empty()) s_sfm.f.hs++;
    const uint64_t sf0 = (sfp || t_sf_main) ? sf_tsc() : 0;
    if (s_stats && q->t_push) {
        const uint64_t l = t0 - q->t_push;
        __atomic_add_fetch(&s_lat_ns, l, __ATOMIC_RELAXED); __atomic_add_fetch(&s_lat_n, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&s_lat_b[l < 20000 ? 0 : l < 100000 ? 1 : l < 1000000 ? 2 : 3], 1, __ATOMIC_RELAXED);
    }
    wws_result r;
    /* Track B2: a native job module (wws_njob.c, PS3_NATIVE_CULL) instead of the lifted job; 0 = declined */
    const uint64_t tp = prio_job_t0(m);   /* (s1) PS3_NATIVE_JOBS_PRIO 1: the job's length (a call) */
    const uint64_t tc0 = (s_cut_phys && q->module == 213) ? now_ns() : 0;   /* (critcuts) PS3_CRIT_PHYS's prediction */
#ifdef DM1_DIAG
    const int dm1_prev = t_dm1_mod; t_dm1_mod = (int)(q->module & 255);
#endif
#ifdef CP1_DIAG
    { extern void cp1_job_begin(int); cp1_job_begin((int)(q->module & 255)); }
#endif
    int nat = 0;
    const uint64_t jp0 = q->module == 204 ? j4p_tsc() : 0;
    if (s_cut_e204 && q->module == 204) {
        if (wws_njob_204_empty(&j, &r)) { nat = 1; __atomic_add_fetch(&s_cut_e204_n, 1, __ATOMIC_RELAXED); }
        if (jp0) { const uint64_t d = j4p_tsc() - jp0; if (nat) { J4P_ADD(empty_n, 1); J4P_ADD(empty_cyc, d); } else J4P_ADD(miss_cyc, d); }
    }
    if (!nat) nat = wws_njob_try(w, &j, q->module, &r);   /* w = NULL: not the verify mode (it needs one) */
    if (!nat) {
        if (!w) { w = wset_pick(ws, own_spu, q->module); wws_worker_set_spu_num(w, own_spu); }
        const uint64_t js0 = jp0 ? j4p_tsc() : 0;
        wws_native_run(w, &j, &r);
        if (js0) wws_j4p_lifted(&j, j4p_tsc() - js0);
    }
    if (tc0) phys_cost_note(q->lo, now_ns() - tc0);
#ifdef CP1_DIAG
    { extern void cp1_job_end(void); cp1_job_end(); }
#endif
#ifdef DM1_DIAG
    t_dm1_mod = dm1_prev;
#endif
    jd_after(r.module);               /* (ft1) PS3_JOBDELAY (a call, no branch here: run_one keeps its PGO profile) */
    prio_job_t1(m, tp);
    if (cpt0) cp_job_end(m, q, cpt0, cp_tsc());
    if (sf0) {
        const uint64_t sfd = sf_tsc() - sf0;
        if (sfp) { sfp->busy += sfd; sfp->jobs++; sfp->state = -1; }
        else sf_main_job(q->module, sfd);
    }
    if (tok != 0xFF) token_give(tok);
    if (t_jd_pool && t_pool_idx < 64) s_pool_mod[t_pool_idx] = -1;
    t_cur_job_mod = -1;
    if (fj0) {   /* (mainperf) who = pool thread (100 = a waiter helping), a = job module, b = queue us (0 = unknown) */
        const uint64_t qn = q->t_push && fj0 > q->t_push ? (fj0 - q->t_push) / 1000u : 0;
        ps3_ft_span(PS3_FT_POOL_JOB, t_jd_pool ? t_pool_idx : 100u, (uint32_t)(q->module & 255) | ((uint32_t)(m->module & 255) << 8),
                    qn > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)qn, fj0, ps3_ft_now());
    }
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
    const int moved = advance_locked(m, q->slot);
    const int idle = __atomic_sub_fetch(&m->running, 1, __ATOMIC_ACQ_REL) == 0;   /* under the lock: "queue empty and running 0" there
                                                               means no job of this manager is anywhere */
    ReleaseSRWLockExclusive(&m->lock);
    if (moved || s_j201e) mgr_progress(m);   /* (native/jobs) the event the waiters sleep on: after the words;
                                              (j201e) also an entry finished out of order (pred_own's waiters) */
    if (__builtin_expect(s_main_lw, 0) && idle) light_wake_kicker();   /* (main-waits) the light job may have just drained */
    for (uint32_t d = 0; d < r.n_deps; d++) {
        const uint32_t was = wws_cell_dec(r.dep_ea[d]);
        if (fj0) ps3_ft_span(PS3_FT_CELL_DEC, t_jd_pool ? t_pool_idx : 100u,   /* (mainperf) who counts a barrier down */
                             (uint32_t)(q->module & 255) | ((uint32_t)(m->module & 255) << 8) | ((was > 0xFFFF ? 0xFFFFu : was) << 16),
                             r.dep_ea[d], ps3_ft_now(), ps3_ft_now());
        if (was == 1) cell_opened(r.dep_ea[d], m);
    }
#ifdef SZ1_DIAG
    { const uint32_t o = t_ft_csrc; t_ft_csrc = 3; claim(m); t_ft_csrc = o; }
#else
    claim(m);
#endif
    if (ja0) { J4P_ADD(all_n, 1); J4P_ADD(all_cyc, j4p_tsc() - ja0); }
    if (g_j4p_on) wws_j4p_report();
}

/* (native/lists) the check at a batch's end (m->lock held, the prefix just advanced): every live entry ran exactly once
 * and no other, the prefix passed the whole run when nothing before it is open, the word the game reads is that prefix;
 * and the entries called empty are the ones the per-entry test (wws_njob_204_empty, on since 12-05) calls empty. */
static void b204_check_locked(mgr_state* m, const b204* b)
{
    int bad = 0;
    for (uint32_t k = 0; k < b->n; k++) {
        if (b->ran[k] != (b->e[k].st == W204_LIVE ? 1 : 0)) bad |= 1;
        if (b->e[k].st == W204_OTHER) bad |= 8;                 /* (allowed, but none is known: worth a line) */
    }
    const uint32_t kk = m->s[b->slot].k;
    if (kk >= b->first && kk < b->first + b->n) bad |= 2;
    if (G16(m->ea + MGR_QUAD + 16 * b->slot + 2) != kk) bad |= 4;
    if (kk >= b->first + b->n) s_bck_pub++;
    __atomic_add_fetch(&s_bck_ent, b->n, __ATOMIC_RELAXED);
    const uint32_t n = __atomic_add_fetch(&s_bck_n, 1, __ATOMIC_RELAXED);
    if (bad && __atomic_add_fetch(&s_bck_bad, 1, __ATOMIC_RELAXED) <= 20)
        fprintf(stderr, "[j204b] batch check: PROBLEM %X, manager %08X:%u entries %u..%u, prefix %u\n", bad, m->ea, b->slot, b->first, b->first + b->n, kk);
    if (!(n & (n - 1)) || !(n & 2047u))
        fprintf(stderr, "[j204b] batch check: %u batches, %u entries, %u batches with a problem, prefix past the batch at its end %u\n",
                n, s_bck_ent, s_bck_bad, s_bck_pub);
}
/* (native/lists) a thread's part of a batch (see "the batch" at the claim) */
#define B204_SHARE 96u                 /* items to draw worth another thread (~20-30 us) */
static void b204_run(wset* ws, uint32_t own_spu, mgr_state* m, const qjob* q)
{
    b204* const b = q->b;
    const uint64_t t0 = s_stats ? now_ns() : 0, p0 = j4p_tsc();
    wws_sf_pool* const sfp = (t_jd_pool && t_pool_idx < WWS_SF_POOL_MAX) ? &s_sfp[t_pool_idx] : NULL;
    const uint64_t sf0 = (sfp || t_sf_main) ? sf_tsc() : 0;
    if (sfp) sfp->state = 204;
    if (t_jd_pool && t_pool_idx < 64) s_pool_mod[t_pool_idx] = 204;
    t_cur_job_mod = 204;
    if (t0 && q->t_push) {
        const uint64_t l = t0 - q->t_push;
        __atomic_add_fetch(&s_lat_ns, l, __ATOMIC_RELAXED); __atomic_add_fetch(&s_lat_n, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(&s_lat_b[l < 20000 ? 0 : l < 100000 ? 1 : l < 1000000 ? 2 : 3], 1, __ATOMIC_RELAXED);
    }
    int finish = 0;
    uint32_t other = 0;
    if (!q->cost) {                                    /* the batch itself: prepare it */
        const uint32_t n = b->n;
        const uint32_t live = wws_204_scan(b->e, n);
        if (s_b204_chk) wws_204_scan_check(b->e, n, m->ea, b->slot, b->first);
        uint32_t w = 0, a = 0, z = 0;
        for (uint32_t k = 0; k < n; k++) { if (b->e[k].st == W204_LIVE) w += b->e[k].weight; else if (b->e[k].st == W204_OTHER) other++; }
        const uint32_t big = live ? w / live : 0;      /* the ones above the mean first: the end stays even */
        for (uint32_t k = 0; k < n; k++) if (b->e[k].st == W204_LIVE && b->e[k].weight > big) b->live[a++] = (uint16_t)k;
        for (uint32_t k = 0; k < n; k++) if (b->e[k].st == W204_LIVE && b->e[k].weight <= big) b->live[a++] = (uint16_t)k;
        b->nlive = a;
        __atomic_add_fetch(&s_cut_e204_n, n - live - other, __ATOMIC_RELAXED);
        if (p0) { J4P_ADD(bat_n, 1); J4P_ADD(bat_ent, n); J4P_ADD(bat_prep, j4p_tsc() - p0); J4P_ADD(empty_n, n - live - other); J4P_ADD(all_n, n); }
        z = w / B204_SHARE;
        if (z > a) z = a;
        z = z > 1 ? z - 1 : 0;
        if (z > (uint32_t)s_threads - 1) z = (uint32_t)s_threads - 1;
        if (z || other) {
            AcquireSRWLockExclusive(&m->lock);
            uint32_t pushed = 0;
            for (uint32_t k = 0; other && k < n; k++) {   /* not the known form: an entry of its own, the old way */
                if (b->e[k].st != W204_OTHER) continue;
                qjob o = { b->slot, b->first + k, b->e[k].hi, b->e[k].lo, module_of_desc(b->e[k].lo, (b->e[k].hi >> 16) & 511), q->t_push };
                __atomic_add_fetch(&m->running, 1, __ATOMIC_ACQ_REL);
                mq_push_locked(m, &o); pushed++;
            }
            if (z) {
                qjob o = *q; o.cost = 1; o.t_push = s_stats ? now_ns() : 0;
                __atomic_add_fetch(&b->refs, (long)z, __ATOMIC_ACQ_REL);
                for (uint32_t k = 0; k < z; k++) mq_push_locked(m, &o);
                pushed += z;
            }
            ready_add_n(m, pushed, s_cut_rpass);
            ReleaseSRWLockExclusive(&m->lock);
            if (p0) J4P_ADD(bat_help, z);
            mgr_progress(m);                           /* a waiter asleep on m may help too */
        }
        if (!a) finish = 1;
    }
    uint32_t did = 0;
    for (;;) {
        const uint32_t i = __atomic_fetch_add(&b->take, 1, __ATOMIC_ACQ_REL);
        if (i >= b->nlive) break;
        const uint32_t k = b->live[i], idx = b->first + k;
        const wws_204_ent* e = &b->e[k];
        if (s_b204_chk) __atomic_add_fetch(&b->ran[k], 1, __ATOMIC_RELAXED);
        wws_job j = { m->ea, b->slot, idx, e->hi, e->lo, 0, 0, m->wid, m->spurs };
        if (!wws_204_exec(e, &j)) {
            const uint32_t pair = G32(arr_hdr(m->ea, b->slot) + ARR_BASE) + 8 * (idx ^ 1);
            wws_result r;
            j.pair_hi = G32(pair); j.pair_lo = G32(pair + 4);
            wws_worker* w = wset_pick(ws, own_spu, 204);
            wws_worker_set_spu_num(w, own_spu);
            const uint64_t js0 = p0 ? j4p_tsc() : 0;
            wws_native_run(w, &j, &r);
            if (js0) wws_j4p_lifted(&j, j4p_tsc() - js0);
            if (!r.ok) {
                fprintf(stderr, "[jobs] FATAL: job %08X:%u #%u (desc %08X, module %d, a batch's) not run: %s\n",
                        m->ea, b->slot, idx, e->lo, r.module, r.why ? r.why : "?");
                fflush(stderr);
                abort();
            }
            for (uint32_t d = 0; d < r.n_deps; d++)    /* (0x34B948's jobs name none) */
                if (wws_cell_dec(r.dep_ea[d]) == 1) cell_opened(r.dep_ea[d], m);
        }
        did++;
    }
    if (did && __atomic_add_fetch(&b->done, did, __ATOMIC_ACQ_REL) == b->nlive) finish = 1;
    if (sf0) {
        const uint64_t sfd = sf_tsc() - sf0;
        if (sfp) { sfp->busy += sfd; sfp->jobs++; sfp->state = -1; }
        else sf_main_job(204, sfd);
    }
    if (t_jd_pool && t_pool_idx < 64) s_pool_mod[t_pool_idx] = -1;
    t_cur_job_mod = -1;
    if (t0) {
        const uint64_t d = now_ns() - t0;
        __atomic_add_fetch(&s_busy_ns, d, __ATOMIC_RELAXED);
        __atomic_add_fetch(&s_mod_ns[204], d, __ATOMIC_RELAXED);
    }
    __atomic_add_fetch(&s_mod_jobs[204], 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_jobs_total, 1, __ATOMIC_RELAXED);
    if (finish) {
        AcquireSRWLockExclusive(&m->lock);
        uint8_t* const dn = m->s[b->slot].done + b->first;
        for (uint32_t k = 0; k < b->n; k++) if (b->e[k].st != W204_OTHER) dn[k] = 1;
        /* helper tickets nobody took: out of the queue now. The game may destroy the manager as soon as the words say
         * drained, and reinit_check_locked reads a queued job as "still the same instance". */
        uint32_t w = m->qh, gone = 0;
        for (uint32_t i = m->qh; i != m->qt; i++) {
            const qjob* o = &m->q[i % MQ_CAP];
            if (o->b == b) { gone++; continue; }
            if (w != i) m->q[w % MQ_CAP] = *o;
            w++;
        }
        m->qt = w;
        if (gone) __atomic_sub_fetch(&b->refs, (long)gone, __ATOMIC_ACQ_REL);   /* never to 0: this thread holds one */
        const int moved = advance_locked(m, b->slot);
        if (s_b204_chk) b204_check_locked(m, b);
        __atomic_sub_fetch(&m->running, 1, __ATOMIC_ACQ_REL);
        ReleaseSRWLockExclusive(&m->lock);
        if (moved || s_j201e) mgr_progress(m);
        claim(m);
    }
    b204_put(b);
    if (p0) { const uint64_t d = j4p_tsc() - p0; J4P_ADD(bat_cyc, d); J4P_ADD(all_cyc, d); }
    if (g_j4p_on) wws_j4p_report();
    wws_njob_stats_tick();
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
    const int got = mq_pop_pool_locked(a, q);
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
/* a flush: its class (the main PPU thread = guest thread id 1; also the M7 render thread pc-rthread, guest context id
 * 0x7FFF0F01 (libs/game/inf2_rthread.c, PS3_PC_RTHREAD=2), which runs main's frame-end work and waits on these jobs) */
static __attribute__((noinline)) void prio_note_flush(mgr_state* m, uint64_t thread_id)
{
    const int mainppu = thread_id == 1 || thread_id == 0x7FFF0F01ull;
    t_main_ppu = mainppu;
    if (m->main_flush != mainppu) {
        m->main_flush = mainppu;
        if (s_log) fprintf(stderr, "[jobs] manager %08X (module %d): flushed by PPU thread %llu -> %s class\n", m->ea,
                           m->module, (unsigned long long)thread_id, mainppu ? "high" : "low");
    }
}

/* ---- the local-store cache (spu-cost, 2026-12-09) ------------------------------------------------------------
 * A worker is one SPU context: one 256 KB local store. A job's code is a buffer the job manager loads into it (30-110
 * KB: 204 89 KB, 218 109 KB, 213 65 KB, 223 47 KB) and keeps for the next job only when that job is of the same module
 * (wws_native.c, the module's shareable reuse). A thread that runs 204, then 218, then 204 loaded 204's code twice:
 * a 16 KB-piece GET through the MFC each (spu_get_copy + the overlay bookkeeping of every piece, which also drops the
 * context's indirect-branch cache), ~13,000 code loads a second on the 4-core L2 run (j217v-on: "loads 86185" in
 * 10 s), and the main thread's waits run jobs of whatever manager they wait on, so its single worker reloaded code at
 * most of its helps. PC RAM instead: each thread keeps up to PS3_NATIVE_JOBS_LSCACHE workers (default 4, ~0.3 MB
 * each), the one that ran a module last runs its next job, so the code (and 218's shareable rig) is already in its
 * local store; a module new to the thread takes a free worker or the least recently used one. Which worker runs a
 * job never changes what the job writes (a job sees only the buffers its commands stage; the pool already runs any
 * job on any thread's worker), so this is placement only. A worker set aside leaves the SPU reserving set
 * (wws_worker_park), so the set (32 contexts) holds no more of a thread's contexts than before. */
#define WSET_MAX 8
struct wset { wws_worker* w[WSET_MAX]; int mod[WSET_MAX]; uint32_t age[WSET_MAX]; uint32_t clock; int last; };
static volatile uint64_t s_ls_hit, s_ls_miss;
static wws_worker* wset_pick(wset* s, uint32_t spu, int module)
{
    const int k = s_lscache;
    int i = 0;
    if (__builtin_expect(!s->w[0], 0))   /* all of them at the thread's first job (prepared, not made mid-game) */
        for (int j = 0; j < k; j++) { s->w[j] = wws_worker_create(spu); s->mod[j] = -1; }
    if (k > 1) {
        i = -1;
        for (int j = 0; j < k; j++) if (s->w[j] && s->mod[j] == module) { i = j; break; }
        if (i >= 0) __atomic_add_fetch(&s_ls_hit, 1, __ATOMIC_RELAXED);
        else {
            for (int j = 0; j < k && i < 0; j++) if (s->mod[j] < 0) i = j;      /* an unused one */
            if (i < 0) { i = 0; for (int j = 1; j < k; j++) if (s->age[j] < s->age[i]) i = j; }   /* the oldest */
            __atomic_add_fetch(&s_ls_miss, 1, __ATOMIC_RELAXED);
        }
    }
    if (s->last != i) wws_worker_park(s->w[s->last]);
    s->last = i; s->mod[i] = module; s->age[i] = ++s->clock;
    if (t_jd_pool && t_pool_idx < 64) s_pool_w[t_pool_idx] = s->w[i];
    return s->w[i];
}

/* (pc/phys) pc_batch.c's tickets: this manager has no queue and no game object, only its address in the ring */
static mgr_state s_batch_mgr;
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
    t_pool_idx = idx;
    if (idx < WWS_SF_POOL_MAX) s_sfp[idx].state = -1;   /* (freeze-events) PS3_SLOWFRAME */
    if (idx < 64) {   /* (mainperf) the hitch catcher samples pool threads too, tagged with the running job module */
        s_pool_mod[idx] = -1;
        static ps3_hc_spu_view v[64];
        v[idx].ovl = &s_pool_mod[idx]; v[idx].img = &s_pool_zero[idx]; v[idx].pc = &s_pool_pc0[idx]; v[idx].policy = &s_pool_zero[idx];
        char nm[24]; snprintf(nm, sizeof nm, "jobpool %u", idx);
        ps3_hc_thread_begin(PS3_HC_SPU, 0x900u + idx, nm, &v[idx]);
    }
#ifdef SZ1_DIAG
    t_ft_who = 1000u + idx; t_ft_src = 0;
#endif
    wset ws;                          /* (spu-cost) this thread's workers, see wset_pick: made here, before any job */
    memset(&ws, 0, sizeof ws);
    (void)wset_pick(&ws, idx % 6, -1);
    mgr_state* last = NULL;
    for (;;) {
        /* PS3_NATIVE_JOBS_STICKY (default on): the next job of the manager this thread just ran first --
         * a manager is one module, so its code stays in this worker's local store (the module's shareable
         * reuse); its ticket goes stale and the thread that pops it moves on. Fan-out is the tickets'. */
        if (s_mailflush && mail_pending()) mail_drain();   /* (native/jobs) kicks left to the pool, before its next job */
        mgr_state* m = NULL;
        qjob q;
        int got = 0;
        const int pm = prio_mode();    /* (s1) PS3_NATIVE_JOBS_PRIO (default 0) */
        if (pm == 3 || pm == 4) got = prio_awaited_pop(&m, &q);
        if (!got && last && s_sticky && (!pm || prio_sticky_ok(last, pm)) && (crit_empty() || crit_ring(last))) {
            AcquireSRWLockExclusive(&last->lock);
            got = mq_pop_pool_locked(last, &q);
            ReleaseSRWLockExclusive(&last->lock);
            if (got) m = last;
        }
        if (!got) {
            m = ready_pop();
            if (m == &s_batch_mgr) { pc_batch_help(); continue; }   /* (pc/phys) a ticket of a batch, no job behind it */
            AcquireSRWLockExclusive(&m->lock);
            got = mq_pop_pool_locked(m, &q);
            ReleaseSRWLockExclusive(&m->lock);
        }
        if (got) { run_one(&ws, idx % 6, m, &q); last = m; }
    }
    return 0;
}

/* ---- helping: a thread that waits for a manager runs its queued jobs ------------------------------- */
static SPU_THREAD_LOCAL wset t_helper;   /* (spu-cost) a waiting thread's workers, see wset_pick */
/* The waiter runs the manager's oldest queued job only if it needs it: a job of the array it waits on,
 * below the index it waits for (PS3_NATIVE_JOBS_HELP=1). Any other job would only delay it: a pool thread
 * runs it. The queue is in claim order, so its head is the lowest such index. */
/* PS3_NATIVE_JOBS_HELP_PEEK (main1, default 1): look at the queue without the lock first. The waiter's spin calls
 * this on every turn -- ~15,000 times a frame on the main thread in the city (street bench, LD_PRELOAD count of the
 * pthread_rwlock calls: the main thread's 3.4% in pthread_rwlock_* were these) -- and each locked look took the
 * manager's lock away from the pool threads that finish and claim its jobs. Head and tail only change under the lock;
 * a stale look skips one turn or takes the lock for nothing, and the locked test below still decides. */
/* (phys) a scope of inf2_physics.c (PS3_PHYS_HELP): inside 0x4B902C's waits and 0x29C23C's drain the main thread
 * needs every queued job of the manager it waits on before it can go on, so it runs any of them, like
 * PS3_NATIVE_JOBS_HELP=2 but only there and only for that manager. Who runs a job never changes what it writes. */
static SPU_THREAD_LOCAL uint32_t t_help_any_mgr;   /* 0 = off, 1 = the first manager waited on in the scope, else its ea */
static int help_any_here(const mgr_state* m)
{
    if (!t_help_any_mgr) return 0;
    if (t_help_any_mgr == 1) t_help_any_mgr = m->ea;
    return t_help_any_mgr == m->ea;
}
static int help_one(mgr_state* m, uint32_t slot, uint32_t below)
{
    if (!s_help) return 0;
    const int any = s_help >= 2 || help_any_here(m);
    if (s_help_peek) {
        const uint32_t qh = __atomic_load_n(&m->qh, __ATOMIC_ACQUIRE), qt = __atomic_load_n(&m->qt, __ATOMIC_ACQUIRE);
        if (qh == qt) return 0;
        if (!any) {
            const qjob* h = &m->q[qh % MQ_CAP];
            if (__atomic_load_n(&h->slot, __ATOMIC_RELAXED) != slot || __atomic_load_n(&h->index, __ATOMIC_RELAXED) >= below) return 0;
        }
    }
    qjob q;
    int got = 0;
    AcquireSRWLockExclusive(&m->lock);
    if (m->qh != m->qt) {
        const qjob* h = &m->q[m->qh % MQ_CAP];
        if (any || (h->slot == slot && h->index < below)) got = mq_pop_locked(m, &q);
    }
    ReleaseSRWLockExclusive(&m->lock);
    if (!got) return 0;
    const uint64_t t0 = s_stats ? now_ns() : 0;
#ifdef SZ1_DIAG
    t_ft_src = t_ft_hook == 4 ? 2u : 1u;
#endif
    if (g_crit_probe) { t_cp_help_mod = q.module; t_cp_helped++; }
    run_one(&t_helper, 5, m, &q);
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

/* ---- (j201e) PS3_PC_J201_EARLY: the particle getters wait for their own job ---------------------------------------
 * Why main ran job 201 (Beast fight, 2026-12-10): the actor update 0x2C0020 kicks the emitter (0x2C7C8C) and ribbon
 * (0x2D523C) jobs, and 0x2BBD00 -> 0x2D4A64 waits for every ribbon's job right after it (0x2D1E64), the scene walk
 * for every emitter's (0x2C3C0C). The game's token test is the PS3's: the waited entry AND every entry before it in
 * the array finished (the SPUs' progress words). So main waited for, and ran (help_one: the queue head below its
 * token), whatever was kicked before its job in that manager. These two getters read only their own job's output
 * (the ribbon / emitter object it wrote, then the buffer it made), and set the token's byte 0 to 0xFF after: the
 * entry's own done flag is the PC's answer. The waiter runs its own job if it is still queued (out of the queue's
 * order: any order of claimed jobs is legal), else a queued job 201 (main waits for every one of them this frame),
 * else sleeps on the manager's progress word, which a finished job moves while this switch is on. The finished
 * prefix and the words are published exactly as before, so every other reader still sees the PS3's semantics. */
static int pred_own(mgr_state* m, uint32_t s, uint32_t t)
{
    if (words_min(m->ea, s) >= t) return 1;
    if (t == 0 || t - 1 >= SLOT_MAX) return 0;
    /* done[] is of the generation the last claim saw: after the game's reset of the array (its sequence byte moves) and
     * before the next claim it still holds the old entries' flags */
    const uint32_t seq = __atomic_load_n(&m->s[s].seq, __ATOMIC_ACQUIRE);
    if (seq != G8(arr_hdr(m->ea, s) + ARR_SEQ)) return 0;
    const int d = __atomic_load_n(&m->s[s].done[t - 1], __ATOMIC_ACQUIRE) != 0;
    return d && __atomic_load_n(&m->s[s].seq, __ATOMIC_ACQUIRE) == seq;
}
static SPU_THREAD_LOCAL int t_j2_site = -1;
static int help_own(mgr_state* m, uint32_t slot, uint32_t t)
{
    if (!s_help || !t) return 0;
    const uint32_t idx = t - 1;
    qjob q;
    int got = 0, ahead = 0;
    AcquireSRWLockExclusive(&m->lock);
    const uint32_t qh = m->qh, n = m->qt - qh < 512u ? m->qt - qh : 512u;
    uint32_t pick = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < n; i++) {
        const qjob* h = &m->q[(qh + i) % MQ_CAP];
        if (h->slot == slot && h->index == idx) { pick = i; ahead = 0; break; }
        if (pick == 0xFFFFFFFFu && h->module == 201) { pick = i; ahead = 1; }
    }
    if (pick != 0xFFFFFFFFu) {
        q = m->q[(qh + pick) % MQ_CAP];
        for (uint32_t i = pick; i > 0; i--) m->q[(qh + i) % MQ_CAP] = m->q[(qh + i - 1) % MQ_CAP];
        m->qh = qh + 1;
        got = 1;
    }
    ReleaseSRWLockExclusive(&m->lock);
    if (!got) return 0;
    if (g_crit_probe) { t_cp_help_mod = q.module; t_cp_helped++; }
    run_one(&t_helper, 5, m, &q);
    __atomic_add_fetch(&s_help_jobs, 1, __ATOMIC_RELAXED);
    if (t_j2_site >= 0) __atomic_add_fetch(ahead ? &s_j2_ahead[t_j2_site] : &s_j2_own[t_j2_site], 1, __ATOMIC_RELAXED);
    return 1;
}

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

/* (2026-12-14) One start in 4,545 recorded runs hung for good: the light job's (219) first 15 jobs, 13 done, two pool threads
 * at 100% inside theirs, and the log could not say where. So a stalled wait now also prints what each running lifted job
 * stands on, twice 5 ms apart (moving = a loop), and for 219 its tile iterator: h0 pass, h1 handed out, h2 done, h3 tiles in
 * the pass (gpu_light.c): h1 == h3 with h2 < h3 and nobody left to finish = a lost completion. Reads only. */
static void stuck_jobs_dump(void)
{
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < 64; i++) {
            const int mod = s_pool_mod[i]; wws_worker* const w = s_pool_w[i];
            if (mod < 0 || !w || i >= s_threads) continue;
            const spu_context* const c = wws_worker_ctx(w); if (!c) continue;
            fprintf(stderr, "[jobs] stuck? pool %d module %d: pc %05X lr %05X sp %05X r3 %08X r4 %08X", i, mod, c->pc & 0x3FFFF,
                    c->gpr[0]._u32[0], c->gpr[1]._u32[0], c->gpr[3]._u32[0], c->gpr[4]._u32[0]);
            if (mod == 219) {
#define LS16B(a) ((unsigned)c->ls[(a) & 0x3FFFF] << 8 | c->ls[((a) + 1) & 0x3FFFF])
                const uint32_t ea = LS16B(0x9E20) << 16 | LS16B(0x9E22), l = 0x9E80 + (ea & 0x78);
                if (ea >= 0x10000u && ea < 0xD0000000u)
                    fprintf(stderr, " | tiles %08X: h0 %u h1 %u h2 %u h3 %u (its copy %u %u %u %u)", ea, G16(ea), G16(ea + 2),
                            G16(ea + 4), G16(ea + 6), LS16B(l), LS16B(l + 2), LS16B(l + 4), LS16B(l + 6));
#undef LS16B
            }
            fputc('\n', stderr);
        }
        if (!pass) { const uint64_t e = now_ns() + 5000000u; while (now_ns() < e) CPU_PAUSE(); }
    }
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
    if (lost) { what |= 4; ready_add_n(m, m->qt - qt0, 0); }
    claim_locked(m);
    const int moved = what || m->qt != qt0 || m->s[0].k != k0 || m->s[1].k != k1 || m->s[0].claimed != c0 || m->s[1].claimed != c1;
    const uint32_t queued = m->qt - qt0;
    ReleaseSRWLockExclusive(&m->lock);
    if (moved) mgr_progress(m);       /* (native/jobs) other waiters on m */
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
    const uint64_t sfw0 = t_sf_main ? sf_tsc() : 0, sfr0 = s_sfm.f.ran_t;   /* (freeze-events) PS3_SLOWFRAME */
    const uint64_t t0 = s_stats ? now_ns() : 0;
    const uint64_t w0 = GetTickCount64();
    uint64_t next_warn = 2000, next_heal = 1000;
#ifdef SZ1_DIAG
    const int ft = ft_kind_on(FT_JOB_WAIT);
    const uint64_t ft0 = ft ? ps3_ft_now() : 0;
    t_ft_csrc = 1;
#endif
    prio_await(m, 1);                          /* (s1) PS3_NATIVE_JOBS_PRIO 3 / 4 (bench): a call, no branch here */
    if (s_mailflush) mail_drain();             /* (native/jobs) kicks left to the pool: claimed now, by the waiter */
    claim(m);                                  /* entries kicked but not flushed yet */
    /* (critprobe) the main thread's waits: time by the state of the first unfinished entry */
    const int cps = g_crit_probe ? t_cp_site : -1, cptok = p == pred_token;
    uint64_t cpt = 0; int cpc = -1, cpo = 0;
    if (cps >= 0) { cp_event(m, a, b, cptok, cps); cpt = cp_tsc(); cpc = cp_classify(m, a, b, cptok, &cpo); }
#ifdef SZ1_DIAG
    const uint32_t below = p == pred_token ? b : 0xFFFFFFFFu;
    const uint32_t fst = ft ? ft_wait_state(m, a & 1, below) : 0;
#endif
    if (s_evwait) {
        /* (native/jobs) PS3_NATIVE_JOBS_EVWAIT: run what it waits for if it is queued; spin a short time (most waits end
         * within a few us); then sleep on the manager's progress word, which the publish of the awaited prefix (or a
         * claim that queued something this waiter may run) moves. The progress word is read before the test, so a
         * prefix published after the test wakes it or fails WaitOnAddress's compare: it never sleeps on a done job.
         * The 1 ms timeout keeps the old bookkeeping (claim, heal, stall warning) at its old pace. */
        uint64_t spin_end = cp_tsc() + spin_ticks(s_wait_spin_us);
        uint64_t next_bk = w0 + 1;
        for (;;) {
            const uint32_t seen = __atomic_load_n(&m->prog, __ATOMIC_SEQ_CST);
            if (p(m, a, b)) break;
            if (p == pred_own ? help_own(m, a, b) : help_one(m, a, p == pred_token ? b : 0xFFFFFFFFu)) {
                if (cps >= 0) { const uint64_t n = cp_tsc(); cp_add(cps, cp_helped_cls(cpc < 0 ? 0 : cpc), 0, n - cpt); cpt = n; cpc = cp_classify(m, a, b, cptok, &cpo); }
                spin_end = cp_tsc() + spin_ticks(s_wait_spin_us);
                continue;
            }
            if (cps >= 0) { const uint64_t n = cp_tsc(); cp_add(cps, cpc, cpo, n - cpt); cpt = n; cpc = cp_classify(m, a, b, cptok, &cpo); }
            if (cp_tsc() < spin_end) { for (int i = 0; i < 16; i++) CPU_PAUSE(); continue; }
            mgr_park(m, seen, 1);
            const uint64_t now = GetTickCount64();
            if (now >= next_bk) {
                next_bk = now + 1;
                if (s_mailflush) mail_drain();
                claim(m);
                const uint64_t waited = now - w0;
                if (waited >= next_heal) {
                    next_heal = waited + 1000;
                    if (heal(m, "a wait", a, (p == pred_token || p == pred_own) ? b : 0xFFFFFFFFu, waited)) { spin_end = cp_tsc() + spin_ticks(s_wait_spin_us); continue; }
                }
                if (waited >= next_warn) {
                    next_warn *= 2;
                    if (warn_take(W_WAIT)) { mgr_dump("stalled wait", m, a, (p == pred_token || p == pred_own) ? b : 0xFFFFFFFFu, waited); stuck_jobs_dump(); }
                }
            }
        }
    } else
    for (unsigned spin = 0; !p(m, a, b); spin++) {
        if (p == pred_own ? help_own(m, a, b) : help_one(m, a, p == pred_token ? b : 0xFFFFFFFFu)) {
            if (cps >= 0) { const uint64_t n = cp_tsc(); cp_add(cps, cp_helped_cls(cpc < 0 ? 0 : cpc), 0, n - cpt); cpt = n; cpc = cp_classify(m, a, b, cptok, &cpo); }
            spin = 0; continue;
        }
        if (cps >= 0) { const uint64_t n = cp_tsc(); cp_add(cps, cpc, cpo, n - cpt); cpt = n; cpc = cp_classify(m, a, b, cptok, &cpo); }
        if (spin < 4000) CPU_PAUSE();
        else if (spin < 4200) SwitchToThread();
        else {
            Sleep(0);
            if ((spin & 255) == 0) {
                claim(m);
                const uint64_t waited = GetTickCount64() - w0;
                if (waited >= next_heal) {      /* nothing moved for a second: is the runner's picture wrong? */
                    next_heal = waited + 1000;
                    if (heal(m, "a wait", a, (p == pred_token || p == pred_own) ? b : 0xFFFFFFFFu, waited)) { spin = 0; continue; }
                }
                if (waited >= next_warn) {      /* a stall: say what the manager looks like, once per doubling */
                    next_warn *= 2;
                    if (warn_take(W_WAIT)) { mgr_dump("stalled wait", m, a, (p == pred_token || p == pred_own) ? b : 0xFFFFFFFFu, waited); stuck_jobs_dump(); }
                }
            }
        }
    }
    prio_await(m, 0);
    if (sfw0) {
        const uint64_t all = sf_tsc() - sfw0, ran = s_sfm.f.ran_t - sfr0, d = all > ran ? all - ran : 0;
        s_sfm.f.wait_n++; s_sfm.f.wait_t += d;
        if (d > s_sfm.f.wait_max) { s_sfm.f.wait_max = d; s_sfm.f.wait_mod = m->module; s_sfm.f.wait_lr = t_sf_lr; }
    }
    if (cps >= 0) cp_add(cps, cpc, cpo, cp_tsc() - cpt);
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

/* (pc/phys) n tickets of the critical ring for pc_batch_help(); 0 = the pool does not run (the caller does the work) */
uint32_t wws_pool_threads(void) { return __atomic_load_n(&s_started, __ATOMIC_ACQUIRE) ? (uint32_t)s_threads : 0u; }
uint32_t wws_pool_lend(uint32_t n)
{
    const uint32_t have = wws_pool_threads();
    if (n > have) n = have;
    ready_add_n(&s_batch_mgr, n, 1);
    return n;
}

static mgr_state* owned(uint32_t ea)
{
    mgr_state* m = mgr_find(ea);
    return m && m->owned ? m : NULL;
}

/* (phys) the scopes inf2_physics.c opens on the main thread (work/maps/physics-rewrite.md):
 *   wws_phys_scope(help, n): help = 1 runs any queued job of the first manager waited on (help_one), n > 1 defers
 *   the claims of that thread's flushes to every n-th one. Deferred kicks are in the guest's ring already; a
 *   claim publishes them in their order, and every wait and token test claims first (wait_until, hook_token_test),
 *   so nothing waits on a deferred kick. wws_phys_scope(0, 0) claims what is deferred and closes the scope. */
static SPU_THREAD_LOCAL int t_defer_n, t_defer_k;
static SPU_THREAD_LOCAL uint32_t t_defer_mgr;
static volatile uint64_t s_defer_n;
void wws_phys_scope(int help, int n)
{
    if (t_defer_mgr) { mgr_state* m = owned(t_defer_mgr); if (m) claim(m); }
    t_defer_mgr = 0; t_defer_k = 0;
    t_defer_n = n;
    t_help_any_mgr = help ? 1u : 0u;
}
uint64_t wws_phys_deferred(void) { return s_defer_n; }

/* 0x38AC78 ring_buffer_flush(r3 mgr) = cellSpursReadyCountStore(spurs, wid, count) */
static volatile uint64_t s_fl_ns, s_fl_n;   /* (jw, WAITSTAT) the main PPU thread's flushes: time in the claim, count */
static void hook_flush(ppu_context* ctx, ppu_hook_body body)
{
    mgr_state* m = mgr_get((uint32_t)ctx->gpr[3]);
    if (!m || !m->owned) { ppu_hook_call(ctx, body); return; }
    if (PS3_FT_ON()) { const uint64_t t = ps3_ft_now();   /* (mainperf) PS3_FT_FLUSH: who kicks which manager, from where */
        ps3_ft_span(PS3_FT_FLUSH, (uint32_t)ctx->thread_id, (uint32_t)(m->module & 255), (uint32_t)ctx->lr, t, t); }
    pool_start();
#ifdef SZ1_DIAG
    t_ft_who = (uint32_t)ctx->thread_id; t_ft_csrc = 0;
#endif
    if (t_defer_n > 1) {               /* (phys) PS3_PHYS_FLUSHN: 0x4B902C's kick loop publishes every n-th kick */
        if (t_defer_mgr && t_defer_mgr != m->ea) { mgr_state* o = owned(t_defer_mgr); if (o) claim(o); t_defer_k = 0; }
        t_defer_mgr = m->ea;
        if (++t_defer_k < t_defer_n) { __atomic_add_fetch(&s_defer_n, 1, __ATOMIC_RELAXED); ctx->gpr[3] = 0; return; }
        t_defer_k = 0; t_defer_mgr = 0;
    }
    if (g_crit_probe && g_cp_npass) {   /* (critprobe) P3: a render pass manager's flush */
        const int pi = cp_pass_of(m->ea);
        if (pi >= 0) {
            const uint64_t t = cp_tsc(), w0 = g_cp_walk0;
            g_cp_pass[pi].f_flush = t > w0 ? t - w0 : 0; g_cp_pass[pi].flush_n++;
            if ((uint32_t)ctx->lr >= 0x000CD6BCu && (uint32_t)ctx->lr < 0x000CDC40u) g_cp_pass[pi].flush_cd++;
        }
    }
    kd_flush(m->module, 0);            /* (sz1) PS3_KICKDELAY `before` (bench only, default off) */
    prio_note_flush(m, ctx->thread_id);   /* (s1) PS3_NATIVE_JOBS_PRIO's class: before the claim queues its tickets */
    const uint64_t wf0 = (s_waitstat && ctx->thread_id == 1) ? now_ns() : 0;
    if (!(s_mailflush && mail_post(m))) claim(m);   /* (native/jobs) PS3_NATIVE_JOBS_MAILFLUSH: an awake pool thread claims */
    if (wf0) { __atomic_add_fetch(&s_fl_ns, now_ns() - wf0, __ATOMIC_RELAXED); __atomic_add_fetch(&s_fl_n, 1, __ATOMIC_RELAXED); }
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
    t_sf_lr = (uint32_t)ctx->lr;       /* (freeze-events) */
#ifdef SZ1_DIAG
    t_ft_who = (uint32_t)ctx->thread_id; t_ft_hook = 0;
#endif
    if (g_crit_probe && ctx->thread_id == 1) {   /* (critprobe) the wait's site */
        const uint32_t lr = (uint32_t)ctx->lr;
        t_cp_site = lr == 0x004B96B8u ? CPS_PHYS213 : lr == 0x004825ECu ? CPS_LIGHTS : CPS_TOKEN_OTHER;
    }
    /* (j201e) the particle getters 0x2D1E64 (ribbons, lr 0x2D1EB4) and 0x2C3C0C (emitters, lr 0x2C3C5C) */
    const uint32_t lr = (uint32_t)ctx->lr;
    const int j2 = lr == 0x002D1EB4u ? 0 : lr == 0x002C3C5Cu ? 1 : -1;
    if (j2 >= 0 && s >= 0) {
        if (!s_main_thread && ctx->thread_id == 1)
            DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &s_main_thread, 0, FALSE, DUPLICATE_SAME_ACCESS);
        const uint32_t t = G16(tok + 2);
        const uint64_t t0 = s_stats ? now_ns() : 0;
        if (s_j201e) {
            if (!pred_token(m, (uint32_t)s, t)) {   /* claim first: the flags below are of this array's generation then */
                if (s_mailflush) mail_drain();
                claim(m);
            }
            if (!pred_token(m, (uint32_t)s, t) && pred_own(m, (uint32_t)s, t))
                __atomic_add_fetch(&s_j2_early[j2], 1, __ATOMIC_RELAXED);
            t_j2_site = j2;
            wait_until(m, pred_own, (uint32_t)s, t);
            t_j2_site = -1;
        } else wait_until(m, pred_token, (uint32_t)s, t);
        if (t0) { __atomic_add_fetch(&s_j2_ns[j2], now_ns() - t0, __ATOMIC_RELAXED); __atomic_add_fetch(&s_j2_n[j2], 1, __ATOMIC_RELAXED); }
        ctx->gpr[3] = 1;
    } else
    if (s >= 0) { wait_until(m, pred_token, (uint32_t)s, G16(tok + 2)); ctx->gpr[3] = 1; }
    t_cp_site = -1;
    vm_base[tok] = 0xFF;
}

/* 0x38AA14 array wait(r3 mgr, r4 array) */
static void hook_array_wait(ppu_context* ctx, ppu_hook_body body)
{
    mgr_state* m = owned((uint32_t)ctx->gpr[3]);
    if (!m) { ppu_hook_call(ctx, body); return; }
    t_sf_lr = (uint32_t)ctx->lr;       /* (freeze-events) */
#ifdef SZ1_DIAG
    t_ft_who = (uint32_t)ctx->thread_id; t_ft_hook = 1;
#endif
    if (g_crit_probe && ctx->thread_id == 1) {   /* (critprobe) P2: 0xCDE2C's waits, per render pass */
        t_cp_site = t_cp_in_cde2c ? CPS_CDE2C : CPS_ARRAY_OTHER;
        const int pi = t_cp_in_cde2c ? cp_pass_of(m->ea) : -1;
        const uint64_t t0 = cp_tsc(); const uint32_t h0 = t_cp_helped;
        wait_until(m, pred_drained, (uint32_t)ctx->gpr[4] & 1, 0);
        if (pi >= 0) { g_cp_pass[pi].wait_t += cp_tsc() - t0; g_cp_pass[pi].helped += t_cp_helped - h0; }
        t_cp_site = -1;
    } else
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
    t_sf_lr = (uint32_t)ctx->lr;       /* (freeze-events) */
#ifdef SZ1_DIAG
    t_ft_who = (uint32_t)ctx->thread_id; t_ft_hook = 2;
#endif
    if (g_crit_probe && ctx->thread_id == 1) t_cp_site = CPS_ARENA;
    if (s >= 0) {
        wait_until(m, pred_token, (uint32_t)s, G16(tok + 2));
#ifdef SZ1_DIAG
        t_ft_hook = 3;
#endif
        if (G8(tok + 1) == G8(ea + MGR_SEQ)) wait_until(m, pred_drained, (uint32_t)(s ^ 1), 0);
    }
    t_cp_site = -1;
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
/* (GitHub #100, freezes.md heal gap 5) one token that stays "not done": the game polls this test from an entity's
 * anim update (0x32F24: "not done" = the entity is skipped this tick), the frame-end drain (0x29A8EC) and the Edge
 * kicker (0x3522E8). The stall clock below is per manager and restarts whenever that manager has anything queued or
 * running, or any of its tokens is done, so on a busy manager one stuck token never shows. Here: per host thread, 64
 * slots by the token's address; a token polled "not done" with the same sequence byte and index for 3 s (polls at
 * most 1 s apart) gets one line, and a line again if it finishes later (a long wait, not a lost job). Nothing is changed. */
#define TT_WATCH_MS 3000u
typedef struct { uint32_t tok, key, logged, pad; uint64_t since, last; } tt_slot;
static SPU_THREAD_LOCAL tt_slot t_ttw[64];
static volatile long s_tt_stuck, s_tt_late;
static inline void tt_done(uint32_t tok)
{
    tt_slot* w = &t_ttw[(tok >> 2) & 63];
    if (w->tok != tok) return;
    if (w->logged) {
        const long n = __atomic_add_fetch(&s_tt_late, 1, __ATOMIC_RELAXED);
        if (n <= 16 || n % 100 == 0)
            fprintf(stderr, "[jobs] token %08X finished after %llu ms of polls (#%ld)\n", tok,
                    (unsigned long long)(GetTickCount64() - w->since), n);
    }
    w->tok = 0;
}
static void tt_notyet(mgr_state* m, uint32_t ea, uint32_t tok, uint32_t s, uint32_t t, uint32_t lr)
{
    tt_slot* w = &t_ttw[(tok >> 2) & 63];
    const uint32_t key = (uint32_t)G8(tok + 1) << 16 | (t & 0xFFFF);
    const uint64_t now = GetTickCount64();
    /* (a gap of over 1 s between two polls, e.g. the pause menu, starts the clock again) */
    if (w->tok != tok || w->key != key || (!w->logged && now - w->last > 1000)) {
        w->tok = tok; w->key = key; w->since = w->last = now; w->logged = 0; return;
    }
    w->last = now;
    if (w->logged || now - w->since < TT_WATCH_MS) return;
    w->logged = 1;
    const long n = __atomic_add_fetch(&s_tt_stuck, 1, __ATOMIC_RELAXED);
    if (n > 16 && n % 100) return;
    const uint32_t h = arr_hdr(ea, s);
    fprintf(stderr, "[jobs] WARN #%ld polled token not done for %llu ms: manager %08X (module %d), token %08X seq %02X"
            " index %u, array %u (seq %02X/%02X) words min %u claimed %u prefix %u, queued %u running %ld, poller lr %08X"
            " (0x32F24 an entity's anim, 0x29A8EC the drain, 0x3522E8 the Edge kicker). Please report this line.\n",
            n, (unsigned long long)(now - w->since), ea, m->module, tok, G8(tok + 1), t, s, m->s[s].seq & 0xFF,
            G8(h + ARR_SEQ), words_min(ea, s), m->s[s].claimed, m->s[s].k, m->qt - m->qh,
            (long)__atomic_load_n(&m->running, __ATOMIC_RELAXED), lr);
    fflush(stderr);
}
static void hook_token_test_inner(ppu_context* ctx, ppu_hook_body body);
/* (native/jobs) PS3_NATIVE_JOBS_EVWAIT in the collision-query drain 0x29A8EC: the drain walks its pending records and
 * tests each token until every one is done, with no sleep. Inside it a "not yet" with nothing to run spins a short time
 * (from the first "not yet" since a token was last found done), then sleeps on that token's manager's progress word:
 * the drain needs every record, so sleeping on any one that is not done costs nothing, and a job of that manager
 * finishing (or 1 ms) wakes it to walk again. */
static SPU_THREAD_LOCAL int t_in_drain;
static SPU_THREAD_LOCAL uint64_t t_drain_end;
static volatile uint64_t s_drain_parks;
static void drain_block(mgr_state* m, uint32_t s, uint32_t t)
{
    const uint64_t now = cp_tsc();
    if (!t_drain_end) t_drain_end = now + spin_ticks(s_wait_spin_us);
    if (now < t_drain_end) { for (int i = 0; i < 64; i++) CPU_PAUSE(); return; }
    const uint32_t seen = __atomic_load_n(&m->prog, __ATOMIC_SEQ_CST);
    if (words_min(m->ea, s) >= t) return;
    mgr_park(m, seen, 1);
    __atomic_add_fetch(&s_drain_parks, 1, __ATOMIC_RELAXED);
}
static void hook_drain(ppu_context* c, ppu_hook_body b)
{
    const int o = t_in_drain;
    t_in_drain = 1; t_drain_end = 0;
    ppu_hook_call(c, b);
    t_in_drain = o; t_drain_end = 0;
}
/* (critprobe) the main thread's polls: anim (lr 0x32FFC) and the drain (inside 0x29A8EC) are timed as intervals */
static void hook_token_test_cp(ppu_context* ctx, ppu_hook_body body)
{
    if (ctx->thread_id != 1) { hook_token_test_inner(ctx, body); return; }
    const uint32_t lr = (uint32_t)ctx->lr;
    const int site = lr == 0x00032FFCu ? CPS_ANIM : t_cp_in_drain ? CPS_DRAIN : CPS_TEST_OTHER;
    const uint64_t now = cp_tsc();
    if (t_cp_pcls >= 0) { if (t_cp_psite == site) cp_poll_close(now); else t_cp_pcls = -1; }
    if (site == CPS_ANIM && s_cp_want_poll) { s_cp_first_poll = now; s_cp_want_poll = 0; }
    const uint32_t h0 = t_cp_helped;
    hook_token_test_inner(ctx, body);
    if ((uint32_t)ctx->gpr[3] != 0 || site == CPS_TEST_OTHER) {
        if (site == CPS_TEST_OTHER && !(uint32_t)ctx->gpr[3]) g_cp_wait.events[CPS_TEST_OTHER]++;
        return;
    }
    /* not done: classify by the waited token (r3 now holds the answer: the arguments were kept) */
    mgr_state* m = owned(t_cp_tt_mgr);
    if (!m) return;
    const int s = token_slot(m->ea, t_cp_tt_tok);
    if (s < 0) return;
    int own = 0;
    int cls = cp_classify(m, (uint32_t)s, G16(t_cp_tt_tok + 2), 1, &own);
    if (t_cp_helped != h0) cls = cp_helped_cls(cls < 0 ? 0 : cls);
    if (cls < 0) return;
    if (site == CPS_ANIM) { g_cp_anim.polls_notdone++; g_cp_anim.polls_owndone += own; }
    t_cp_pcls = cls; t_cp_pown = own; t_cp_pt = now; t_cp_psite = site;
}
static void hook_token_test(ppu_context* ctx, ppu_hook_body body)
{
    if (g_crit_probe) { t_cp_tt_mgr = (uint32_t)ctx->gpr[3]; t_cp_tt_tok = (uint32_t)ctx->gpr[4]; hook_token_test_cp(ctx, body); return; }
    hook_token_test_inner(ctx, body);
}
static void hook_token_test_inner(ppu_context* ctx, ppu_hook_body body)
{
    const uint32_t ea = (uint32_t)ctx->gpr[3], tok = (uint32_t)ctx->gpr[4];
    mgr_state* m = owned(ea);
    if (!m) { ppu_hook_call(ctx, body); return; }
    const int s = token_slot(ea, tok);
#ifdef SZ1_DIAG
    const int ft = ft_kind_on(FT_JOB_WAIT);
    if (ft && t_tt.n && t_tt.tok == tok) { t_tt.t1 = ps3_ft_now(); }
    if (s < 0) { if (ft && t_tt.n && t_tt.tok == tok) ft_tt_flush(); tt_done(tok); ctx->gpr[3] = 1; return; }
    const uint32_t t = G16(tok + 2);
    if (words_min(ea, (uint32_t)s) >= t) { if (ft && t_tt.n && t_tt.tok == tok) ft_tt_flush(); tt_done(tok); ctx->gpr[3] = 1; prio_await(m, 0); return; }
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
    if (s < 0) { tt_done(tok); t_drain_end = 0; ctx->gpr[3] = 1; return; }
    const uint32_t t = G16(tok + 2);
    if (words_min(ea, (uint32_t)s) >= t) { tt_done(tok); t_drain_end = 0; ctx->gpr[3] = 1; prio_await(m, 0); return; }
#endif
    if (s_mailflush) mail_drain();     /* (native/jobs) kicks left to the pool: claimed by the tester */
    claim(m);
    if (help_one(m, (uint32_t)s, t)) { __atomic_add_fetch(&s_test_help, 1, __ATOMIC_RELAXED); t_drain_end = 0; }
    else if (t_in_drain && s_evwait) drain_block(m, (uint32_t)s, t);
    else for (int i = 0; i < 64; i++) CPU_PAUSE();
    const int done = words_min(ea, (uint32_t)s) >= t;
    if (done) t_drain_end = 0;
    ctx->gpr[3] = done ? 1 : 0;
    if (!done && t_sf_main) { s_sfm.f.tests_notyet++; s_sfm.f.test_lr = (uint32_t)ctx->lr; s_sfm.f.test_mod = m->module; }   /* (freeze-events) */
    if (done) tt_done(tok); else tt_notyet(m, ea, tok, (uint32_t)s, t, (uint32_t)ctx->lr);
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
    const uint64_t t0 = now_ns();
#ifdef SZ1_DIAG
    { extern PPU_THREAD_LOCAL ppu_context* g_active_ctx;   /* the world tick's PPU thread (the main thread) */
      t_ft_src = 3; if (g_active_ctx) t_ft_who = (uint32_t)g_active_ctx->thread_id; }
#endif
    if (g_crit_probe) {   /* (critprobe) the anim poll's interval: the main thread runs a job */
        t_cp_help_mod = q.module; t_cp_helped++;
        if (t_cp_pcls >= 0) t_cp_pcls = cp_helped_cls(t_cp_pcls);
        const uint64_t c0 = cp_tsc();
        run_one(&t_helper, 5, m, &q);
        const int g = cp_modg(q.module);
        g_cp_anim.help_n[g]++; g_cp_anim.help_t[g] += cp_tsc() - c0;
    } else
    run_one(&t_helper, 5, m, &q);
    inf2_dlogic_help_ns += now_ns() - t0;
    inf2_dlogic_help_jobs++;
    __atomic_add_fetch(&s_help_jobs, 1, __ATOMIC_RELAXED);
}

/* (native/jobs) PS3_NATIVE_JOBS_EVWAIT in the world tick (inf2_dlogic.c): a pass of the entity loop in which nothing
 * finished and every entity left waits for its anim job would only be repeated at once. Instead the main thread runs
 * a queued job of that job's manager, or spins a short time, then sleeps until the manager moves (any of its jobs
 * finishing; at most 1 ms) and returns, and the loop polls again. */
extern void (*volatile inf2_dlogic_idle_wait)(uint32_t mgr, uint32_t token);
static volatile uint64_t s_anim_parks;
static void dlogic_idle_wait(uint32_t ea, uint32_t tok)
{
    mgr_state* m = owned(ea);
    if (!m) return;
    const int s = token_slot(ea, tok);
    if (s < 0) return;
    const uint32_t t = G16(tok + 2);
    if (s_mailflush) mail_drain();
    claim(m);
    const uint32_t seen0 = __atomic_load_n(&m->prog, __ATOMIC_SEQ_CST);
    const uint64_t end = cp_tsc() + spin_ticks(s_wait_spin_us);
    for (;;) {
        const uint32_t seen = __atomic_load_n(&m->prog, __ATOMIC_SEQ_CST);
        if (seen != seen0 || words_min(ea, (uint32_t)s) >= t) return;
        if (help_one(m, (uint32_t)s, t)) return;
        if (cp_tsc() < end) { for (int i = 0; i < 16; i++) CPU_PAUSE(); continue; }
        mgr_park(m, seen, 1);
        __atomic_add_fetch(&s_anim_parks, 1, __ATOMIC_RELAXED);
        return;
    }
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
        if (s_lscache > 1) {   /* (spu-cost) the local-store cache: jobs whose module's worker was there / taken over */
            static uint64_t lh, lm;
            const uint64_t h2 = s_ls_hit, m2 = s_ls_miss;
            fprintf(stderr, "[jobs] local-store cache (PS3_NATIVE_JOBS_LSCACHE=%d): %llu/s on their module's worker, %llu/s moved\n",
                    s_lscache, (unsigned long long)((h2 - lh) / P), (unsigned long long)((m2 - lm) / P));
            lh = h2; lm = m2;
        }
        {   /* (native/jobs) the mailbox flushes and the event waits */
            static uint64_t lp, lsf, lt, lpn, lpt, ld, la;
            const uint64_t p2 = s_mail_post, sf2 = s_mail_self, t2 = s_mail_taken, pn = s_park_n, pt = s_park_ns, d2 = s_drain_parks, a2 = s_anim_parks;
            fprintf(stderr, "[jobs] flushes left to the pool %llu/s (claimed there %llu/s), claimed by the kicker %llu/s; waits asleep %llu/s, "
                    "%.2f ms/s (drain %llu/s, anim passes %llu/s)\n",
                    (unsigned long long)((p2 - lp) / P), (unsigned long long)((t2 - lt) / P), (unsigned long long)((sf2 - lsf) / P),
                    (unsigned long long)((pn - lpn) / P), (double)(pt - lpt) / 1e6 / P, (unsigned long long)((d2 - ld) / P),
                    (unsigned long long)((a2 - la) / P));
            lp = p2; lsf = sf2; lt = t2; lpn = pn; lpt = pt; ld = d2; la = a2;
        }
        {   /* (j201e) the particle getters' waits, and the main thread's CPU time */
            static uint64_t ln[2], lns[2], lo[2], la[2], le[2], lcpu;
            uint64_t cpu = 0;
            if (s_main_thread) {
                FILETIME c, e, k, u;
                if (GetThreadTimes(s_main_thread, &c, &e, &k, &u))
                    cpu = ((((uint64_t)k.dwHighDateTime << 32) | k.dwLowDateTime) + (((uint64_t)u.dwHighDateTime << 32) | u.dwLowDateTime)) * 100u;
            }
            fprintf(stderr, "[j201e] %s: main CPU %.1f ms/s;", s_j201e ? "on" : "off", (double)(cpu - lcpu) / 1e6 / P);
            for (int i = 0; i < 2; i++) {
                const uint64_t n = s_j2_n[i], ns = s_j2_ns[i], o = s_j2_own[i], a = s_j2_ahead[i], e = s_j2_early[i];
                fprintf(stderr, " %s %llu/s %.2f ms/s (own run %llu/s, 201 ahead %llu/s, own done before the prefix %llu/s)%s",
                        i ? "emitters 0x2C3C0C" : "ribbons 0x2D1E64", (unsigned long long)((n - ln[i]) / P),
                        (double)(ns - lns[i]) / 1e6 / P, (unsigned long long)((o - lo[i]) / P), (unsigned long long)((a - la[i]) / P),
                        (unsigned long long)((e - le[i]) / P), i ? "\n" : ";");
                ln[i] = n; lns[i] = ns; lo[i] = o; la[i] = a; le[i] = e;
            }
            lcpu = cpu;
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

/* ---- (perf064) kick-wake: the SPU Light Task Kicker's polls, woken when the main thread waits on them ----------
 * The kicker (guest thread "SPU Light Task Kicker", entry 0x350C2C) runs job 1's state machine 0x350864 and between
 * two polls sleeps usleep(table[state]), the table at 0x74A8B0 = 900 / 100 / 100 / 500 us for states 0..3 (state 0:
 * the main thread's frame counter, 1: a flag, 2: a manager's arrays drained, 3: the Edge-post workload's done word);
 * state 4 = this frame's light work done. The main thread waits for state 4 at 0x350CE0 (main loop step 7, job-1
 * begin 0x351108 at frame end) with usleep(10) polls. Sized for the PS3's 33 ms frame, a 500-900 us poll was a few
 * percent of it; here a frame is 4-16 ms and the stages' jobs run natively, so the kicker usually sleeps past the
 * moment its condition came true and the main thread waits for the rest of the sleep (map frame-time.md §7 R1).
 * Retune: the kicker's 500/900 us sleeps wait on a high-resolution timer OR an event, and the main thread sets the
 * event while it waits in 0x350CE0, so the kicker re-polls within ~10 us of each of the main thread's polls. The
 * kicker polls no more often than before while nobody waits for it; the 100 us sleeps keep their old path.
 * The state machine and its order are the game's (polling earlier is a timing the PS3 could have had too).
 *   PS3_KICK_WAKE=0|1   (default 1, Windows) the above; 0 = the guest's sleeps as before
 * PS3_NATIVE_JOBS_WAITSTAT=1 also times 0x350CE0, the RSX reference wait 0x13ACE8 and the stream handshake 0x1E485C
 * (the main thread's other waits; hooks that only time) and counts the kicker's sleeps. */
#define HOOK_LIGHT_KICKER 0x00350C2Cu   /* the kicker thread's entry (never returns while the game runs) */
#define HOOK_LIGHT_WAIT   0x00350CE0u   /* wait until job 1's state u32[obj+792] == 4, then reset its manager */
#define HOOK_RSX_REF_WAIT 0x0013ACE8u   /* end_frame: the GPU at most one frame behind (CellGcmControl.ref) */
#define HOOK_STREAM_HS    0x001E485Cu   /* end_frame: the streaming handshake, <= 250 ms on a condition */
extern int (*volatile g_ps3_usleep_hook)(ppu_context* ctx, uint64_t usec);   /* runtime/syscalls/sys_timer.c */
static int s_kwake;
static SPU_THREAD_LOCAL int t_light_kicker, t_in_light_wait;
static volatile uint64_t s_kick_sleeps, s_kick_woken, s_kick_ns;
#ifdef _WIN32
static HANDLE s_kick_ev;               /* auto-reset: "the main thread waits for job 1" */
#endif
static void hook_light_kicker(ppu_context* ctx, ppu_hook_body body)
{
    t_light_kicker = 1;                /* this host thread runs the kicker's whole life */
    ppu_hook_call(ctx, body);
}
/* (perf064 E1) the Edge Geom Task Kicker (thread entry 0x3524EC = job 2's run loop, r3 = its object): per frame the
 * main thread posts the event at obj+1688 from end_frame / flush_render_passes (0x351738, which first waits for state
 * 3 at 0x351644); the kicker then runs job 2's state machine 0x3522E8 (0: the main thread's queue at obj+4 not empty
 * -> build the RSX packet and kick Edge's SPU jobs; 1: the batch's fence; 2: kick what was queued since, or wait for
 * the last batch's read; 3: done, wait for the event) with usleep(500) between polls, ~300-470 a second here.
 * Our usleep sleeps all but the last PS3_USLEEP_EARLY_US (250 us) on a high-resolution timer and spins the rest, so
 * the sleep ends on time: 70-120 ms a second of PAUSE spin on a host thread next to the main / RSX threads, for a
 * poll whose timing nothing waits on (WAITSTAT: the main thread's 0x351644 wait is ~0.05 ms/s). Retune: the
 * kicker's usleep(500) sleeps on the high-resolution timer alone (it may end a few hundred us late, as a PS3 poll
 * may). Only the poll timing changes; the states and their order are the game's (frame-time.md §7 E1).
 *   PS3_EDGE_TIMER=0|1   (default 0, Windows) 1 = the above; measured +10-13% 1% low on a 14-core PC, neutral on
 *   4 cores / 8 threads (frame-time.md §7 E1), so off until a play test decides */
#define HOOK_EDGE_KICKER 0x003524ECu    /* the Edge kicker thread's entry (job 2's run loop; returns at shutdown) */
#define HOOK_EDGE_WAIT   0x00351644u    /* wait until job 2's state u32[obj+1696] == 3 (usleep(100) polls): WAITSTAT */
static int s_etimer;
static SPU_THREAD_LOCAL int t_edge_kicker;
static volatile uint32_t s_edge_obj;
static volatile uint64_t s_edge_sleeps[5], s_edge_woken, s_edge_ns;
static void hook_edge_kicker(ppu_context* ctx, ppu_hook_body body)
{
    t_edge_kicker = 1;
    s_edge_obj = (uint32_t)ctx->gpr[3];
    ppu_hook_call(ctx, body);
    t_edge_kicker = 0;
}
#ifdef _WIN32
/* sleep usec on a per-thread high-resolution timer or until ev (if not NULL) is set; 1 = slept here, 0 = the guest's */
static int ev_sleep(HANDLE ev, uint64_t usec, volatile uint64_t* woken, volatile uint64_t* ns)
{
    static SPU_THREAD_LOCAL HANDLE t_tm;
    if (!t_tm) t_tm = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!t_tm) return 0;
    const uint64_t t0 = s_waitstat ? now_ns() : 0;
    LARGE_INTEGER due; due.QuadPart = -(LONGLONG)usec * 10;
    if (!SetWaitableTimer(t_tm, &due, 0, NULL, NULL, FALSE)) return 0;
    HANDLE h[2] = { ev, t_tm };
    const DWORD r = ev ? WaitForMultipleObjects(2, h, FALSE, INFINITE) : WaitForSingleObject(t_tm, INFINITE) + 1u;
    if (ev && r == WAIT_OBJECT_0) CancelWaitableTimer(t_tm);
    if (s_waitstat) {
        if (ev && r == WAIT_OBJECT_0) __atomic_add_fetch(woken, 1, __ATOMIC_RELAXED);
        __atomic_add_fetch(ns, now_ns() - t0, __ATOMIC_RELAXED);
    }
    return 1;
}
#endif
static void lw_tick(void);   /* (S1 diag) below */
static uint64_t s_lw_begin; static volatile uint32_t s_lw_obj2;   /* (main-waits) this light wait: since, its object */
/* (main-waits, 2026-12-14) PS3 design: the main PPU had its core to itself, so end_frame (0x13ACE8, its only call site
 * 0x13C280) waits for the RSX with usleep(5) polls. On a PC that is a hardware thread spinning at 100% next to the draw
 * and job threads it waits for: in the #15 player's slow frames (i7-3770, 4 cores / 8 threads, all busy) main spent 52%
 * of its time there. Now it polls for a short while as before, then sleeps until the RSX publishes a fence or a flip /
 * vblank is there to deliver (cellGcmSys.c gcm_wake_main); a 500 us timer is the safety net for anything else.
 *   PS3_MAIN_WAIT=<us>  how long it polls first; 0 = always poll. Default since 2026-12-17: 30 with 8 hardware threads or
 *                       fewer, else 0. Measured by CPU time a frame, not fps (v2, 4C/8T, with PS3RECOMP_GCM_SPIN_US=50; four
 *                       crowd runs): 31.1 -> 29.6 ms, fps 164.9 -> 167.2, low 149.6 -> 150.8. The job pool's spin
 *                       (PS3_NATIVE_JOBS_POOL_SPIN_US) stays at 100: 40 and 10 save more CPU but cost 2-4% fps in the crowd. */
#ifdef _WIN32
extern void cellGcm_main_wait_event(void* ev);
extern int cellGcm_ref_held(void);
extern int ps3_host_cpus(void);
static HANDLE s_mw_ev; static int64_t s_mw_spin_ns = -1;
static volatile uint64_t s_mw_sleeps, s_mw_woken, s_mw_ns;
static int main_wait_us(void) { return env_int("PS3_MAIN_WAIT", ps3_host_cpus() <= 8 ? 30 : 0); }
static int main_ref_wait(void)
{
    static uint64_t t_run0, t_last, t_log, l_n, l_w, l_ns;   /* the main thread only (one call site) */
    if (__builtin_expect(s_mw_spin_ns < 0, 0)) {
        const int us = main_wait_us();
        if (us > 0 && (s_mw_ev = CreateEventW(NULL, FALSE, FALSE, NULL))) cellGcm_main_wait_event(s_mw_ev);
        s_mw_spin_ns = s_mw_ev ? (int64_t)us * 1000 : 0;
        fprintf(stderr, s_mw_spin_ns ? "[main-wait] end_frame polls for the RSX for %d us, then sleeps until it is done\n"
                                     : "[main-wait] off: end_frame polls for the RSX all the time (%d)\n", us);
    }
    if (!s_mw_spin_ns) return 0;
    const uint64_t t = now_ns();
    if (t - t_last > 100000u) t_run0 = t;                    /* a new wait */
    t_last = t;
    if ((int64_t)(t - t_run0) < s_mw_spin_ns || cellGcm_ref_held()) return 0;
    static SPU_THREAD_LOCAL HANDLE t_tm;
    if (!t_tm && !(t_tm = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS))) return 0;
    LARGE_INTEGER due; due.QuadPart = -5000;                 /* 500 us */
    if (!SetWaitableTimer(t_tm, &due, 0, NULL, NULL, FALSE)) return 0;
    HANDLE h[2] = { s_mw_ev, t_tm };
    if (WaitForMultipleObjects(2, h, FALSE, INFINITE) == WAIT_OBJECT_0) s_mw_woken++;
    const uint64_t t1 = now_ns();
    s_mw_sleeps++; s_mw_ns += t1 - t; t_last = t1;
    if (!t_log) t_log = t1;
    else if (t1 - t_log >= 10000000000ull) {
        const double sec = (double)(t1 - t_log) / 1e9;
        fprintf(stderr, "[main-wait] per s: %.0f sleeps (%.0f ended by the RSX), %.1f ms slept\n",
                (double)(s_mw_sleeps - l_n) / sec, (double)(s_mw_woken - l_w) / sec, (double)(s_mw_ns - l_ns) / 1e6 / sec);
        l_n = s_mw_sleeps; l_w = s_mw_woken; l_ns = s_mw_ns; t_log = t1;
    }
    return 1;
}
#endif
/* (main-waits) the light wait 0x350CE0: main's usleep(10) polls each woke the kicker, so one wait kept two threads running.
 * Now the end of a manager's last job (run_one) and the RSX's labels wake the kicker, and the kicker wakes main once job 1
 * reaches state 4 (hook_light_poll). State 3 (the Edge-post workload) has no such signal: the kicker polls it every ~20 us
 * while main waits. 500 us timers on both sides are the safety net. Same switch as above (PS3_MAIN_WAIT=0 = as before). */
#define HOOK_LIGHT_POLL 0x00350864u    /* job 1's state machine, the kicker's only */
static void light_wake_kicker(void)
{
#ifdef _WIN32
    if (s_kick_ev) SetEvent(s_kick_ev);
#endif
}
#ifdef _WIN32
static HANDLE s_lw_ev; static int s_lw_spin_us;   /* 0 = off */
static volatile uint64_t s_lws_sleeps, s_lws_woken, s_lws_ns;
static volatile int s_lw_poll_ok;   /* hook_light_poll has run: a module lifted without this hook (cheats/hooks.txt) has no wake-up */
static void hook_light_poll(ppu_context* ctx, ppu_hook_body body)
{
    const uint32_t obj = (uint32_t)ctx->gpr[3];
    s_lw_poll_ok = 1;
    ppu_hook_call(ctx, body);
    if (__builtin_expect(s_main_lw, 0) && G32(obj + 792) == 4) SetEvent(s_lw_ev);
}
static int main_light_wait(void)
{
    static SPU_THREAD_LOCAL HANDLE t_tm; static uint64_t t_log, l_n, l_w, l_ns;
    const uint64_t t = now_ns();
    if (!s_lw_spin_us || !s_lw_poll_ok || t - s_lw_begin < (uint64_t)s_lw_spin_us * 1000u) return 0;
    if (!t_tm && !(t_tm = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS))) return 0;
    LARGE_INTEGER due; due.QuadPart = -5000;
    if (!SetWaitableTimer(t_tm, &due, 0, NULL, NULL, FALSE)) return 0;
    SetEvent(s_kick_ev);
    HANDLE h[2] = { s_lw_ev, t_tm };
    if (WaitForMultipleObjects(2, h, FALSE, INFINITE) == WAIT_OBJECT_0) s_lws_woken++;
    const uint64_t t1 = now_ns();
    s_lws_sleeps++; s_lws_ns += t1 - t;
    if (!t_log) t_log = t1;
    else if (t1 - t_log >= 10000000000ull) {
        const double sec = (double)(t1 - t_log) / 1e9;
        fprintf(stderr, "[main-wait] light job, per s: %.0f sleeps (%.0f ended by the kicker), %.1f ms slept\n",
                (double)(s_lws_sleeps - l_n) / sec, (double)(s_lws_woken - l_w) / sec, (double)(s_lws_ns - l_ns) / 1e6 / sec);
        l_n = s_lws_sleeps; l_w = s_lws_woken; l_ns = s_lws_ns; t_log = t1;
    }
    return 1;
}
#endif
static int kick_usleep(ppu_context* ctx, uint64_t usec)
{
#ifdef _WIN32
    if (usec <= 10 && (uint32_t)ctx->lr == 0x0013C280u && ctx->thread_id == 1) return main_ref_wait();
#endif
    if (t_in_light_wait) {             /* the main thread's usleep(10) inside 0x350CE0: wake the kicker, then sleep as before */
        if (s_waitstat) lw_tick();
#ifdef _WIN32
        if (s_lw_spin_us && main_light_wait()) return 1;
        if (s_kwake) SetEvent(s_kick_ev);
#endif
        return 0;
    }
    if (t_edge_kicker) {
        if (s_waitstat) { const uint32_t st = G32(s_edge_obj + 1696); __atomic_add_fetch(&s_edge_sleeps[st < 4 ? st : 4], 1, __ATOMIC_RELAXED); }
#ifdef _WIN32
        if (s_etimer && usec >= 500) return ev_sleep(NULL, usec, &s_edge_woken, &s_edge_ns);
#endif
        return 0;
    }
    if (!t_light_kicker) return 0;
    if (s_waitstat) __atomic_add_fetch(&s_kick_sleeps, 1, __ATOMIC_RELAXED);
#ifdef _WIN32
    if (s_lw_spin_us && s_lw_poll_ok && s_main_lw) {   /* main sleeps until this thread is done: state 3 has no wake-up, poll it */
        if (G32(s_lw_obj2 + 792) == 3) { for (const uint64_t e = now_ns() + 20000u; now_ns() < e;) _mm_pause(); return 1; }
        return ev_sleep(s_kick_ev, usec > 500 ? 500 : usec, &s_kick_woken, &s_kick_ns);
    }
    if (!s_kwake || usec < 500) return 0;
    return ev_sleep(s_kick_ev, usec, &s_kick_woken, &s_kick_ns);
#else
    (void)usec;
    return 0;
#endif
}
/* ---- PS3_NATIVE_JOBS_WAITSTAT=1: time spent in the job waits, runner on or off ------------------- */
enum { WS_TOKEN, WS_ARRAY, WS_ARENA, WS_DRAIN, WS_LIGHT, WS_RSXREF, WS_STREAM, WS_EDGE, WS_N };
static const char* const s_ws_name[WS_N] = { "token wait 38B43C", "array wait 38AA14", "arena wait 38AAB8", "drain 29A8EC",
                                             "job-1 wait 350CE0", "RSX ref 13ACE8", "stream hs 1E485C", "job-2 wait 351644" };
static volatile uint64_t s_ws_ns[WS_N], s_ws_n[WS_N], s_ws_max[WS_N], s_ws_long[WS_N][3];   /* waits >= 4 / 12 / 30 ms */
/* (2026-11-29 S1) WAITSTAT: while main waits in 0x350CE0, the time by job 1's state (0..3; 4 = done) */
static volatile uint64_t s_lw_state_ns[5], s_lw_entry_state[5];
static uint32_t s_lw_obj; static uint64_t s_lw_t;
static void lw_tick(void)
{
    const uint64_t t = now_ns(); uint32_t st = G32(s_lw_obj + 792); if (st > 4) st = 4;
    __atomic_add_fetch(&s_lw_state_ns[st], t - s_lw_t, __ATOMIC_RELAXED); s_lw_t = t;
}
/* (2026-11-29 S1) PS3_PC_LIGHTWAIT_DEFER=1 (default 0 until measured): the main loop's step-7 wait (lr 0x1EF2A0) for job 1's
 * state 4 is skipped; the frame-end kick of job 1 (0x351108, lr 0x35114C) waits for the same state and resets the
 * same manager before it kicks job 1 again. Job 1's state 0 waits for the RSX's labels 0x850 / 0x860 (the G-buffer
 * drawn, for the PS3's SPU lighting); the GPU light pass needs no CPU result, so main need not stop mid-frame for the
 * draw thread. s_lwd_skips counts the skipped waits. */
static int s_lwdefer = -1; static volatile uint64_t s_lwd_skips;
static void hook_light_wait(ppu_context* ctx, ppu_hook_body body)
{
    if (s_lwdefer < 0) s_lwdefer = env_int("PS3_PC_LIGHTWAIT_DEFER", 0);
    if (s_lwdefer && (uint32_t)ctx->lr == 0x001EF2A0u) { __atomic_add_fetch(&s_lwd_skips, 1, __ATOMIC_RELAXED); return; }
    if (g_crit_probe && ctx->thread_id == 1 && (uint32_t)ctx->lr == 0x001EF2A0u) cp_fe_stamp(2, cp_tsc());
    if (s_waitstat) { s_lw_obj = (uint32_t)ctx->gpr[3]; s_lw_t = now_ns(); uint32_t st = G32(s_lw_obj + 792); if (st > 4) st = 4;
                      __atomic_add_fetch(&s_lw_entry_state[st], 1, __ATOMIC_RELAXED); }
    if (s_kwake && G32((uint32_t)ctx->gpr[3] + 792) != 4) {
#ifdef _WIN32
        SetEvent(s_kick_ev);
#endif
    }
    t_in_light_wait = 1;
    const int lws = G32((uint32_t)ctx->gpr[3] + 792) != 4;
    if (lws) { s_lw_obj2 = (uint32_t)ctx->gpr[3]; s_lw_begin = now_ns(); s_main_lw = 1; }
    ppu_hook_call(ctx, body);
    if (lws) s_main_lw = 0;
    if (s_waitstat) lw_tick();
    t_in_light_wait = 0;
}
static ppu_hook_fn s_ws_inner[WS_N];
static void ws_pass(ppu_context* c, ppu_hook_body b) { ppu_hook_call(c, b); }
static void ws_note(int kind, uint64_t d)
{
    __atomic_add_fetch(&s_ws_ns[kind], d, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_ws_n[kind], 1, __ATOMIC_RELAXED);
    uint64_t m = __atomic_load_n(&s_ws_max[kind], __ATOMIC_RELAXED);
    while (d > m && !__atomic_compare_exchange_n(&s_ws_max[kind], &m, d, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
    if (d >= 4000000u) __atomic_add_fetch(&s_ws_long[kind][d >= 30000000u ? 2 : d >= 12000000u ? 1 : 0], 1, __ATOMIC_RELAXED);
}
/* (mainperf) the waited manager's job module for the timeline (255 = not the runner's) */
static uint32_t ws_mod(ppu_context* c) { mgr_state* m = owned((uint32_t)c->gpr[3]); return m ? (uint32_t)(m->module & 255) : 255u; }
/* (mainperf) at a token wait's start: is the waited manager's claim held at a barrier, and whose cell is it?
 * PS3_FT_WAIT_BLOCK (instant): a = the waited manager's module | (the cell owner's module << 8, 255 = none / not
 * found) | (blocked << 16) | ((queued + running) << 17), b = the cell's guest address */
static void ws_block_note(ppu_context* c, uint64_t t)
{
    mgr_state* m = owned((uint32_t)c->gpr[3]);
    if (!m) return;
    const uint32_t cell = m->blocked_cell;
    uint32_t om = 255;
    if (cell) {
        const long n = __atomic_load_n(&s_nmgr, __ATOMIC_ACQUIRE);
        for (long i = 0; i < n; i++) { mgr_state* o = s_mgr[i]; if (cell >= o->ea + MGR_CELLS && cell < o->ea + MGR_CELLS + 16) { om = (uint32_t)(o->module & 255); break; } }
    }
    uint32_t pend = (uint32_t)(m->qt - m->qh) + (uint32_t)__atomic_load_n(&m->running, __ATOMIC_ACQUIRE);
    if (pend > 0x7FFF) pend = 0x7FFF;
    ps3_ft_span(PS3_FT_WAIT_BLOCK, (uint32_t)c->thread_id, (uint32_t)(m->module & 255) | (om << 8) | ((cell != 0) << 16) | (pend << 17), cell, t, t);
}
#define WS_WRAP(kind)     static void ws_wrap_##kind(ppu_context* c, ppu_hook_body b) {         const uint64_t t0 = now_ns(); const uint64_t f0 = PS3_FT_ON() ? ps3_ft_now() : 0;         const uint32_t fa = f0 ? ((uint32_t)kind | (ws_mod(c) << 8)) : 0, flr = (uint32_t)c->lr;         if (f0 && kind == WS_TOKEN) ws_block_note(c, f0);         s_ws_inner[kind](c, b); ws_note(kind, now_ns() - t0);         if (f0) ps3_ft_span(PS3_FT_MAIN_WAIT, (uint32_t)c->thread_id, fa, flr, f0, ps3_ft_now()); }
WS_WRAP(WS_TOKEN) WS_WRAP(WS_ARRAY) WS_WRAP(WS_ARENA) WS_WRAP(WS_DRAIN)
WS_WRAP(WS_LIGHT) WS_WRAP(WS_RSXREF) WS_WRAP(WS_STREAM) WS_WRAP(WS_EDGE)
static DWORD WINAPI ws_main(LPVOID arg)
{
    (void)arg;
    uint64_t last[WS_N] = { 0 }, lastn[WS_N] = { 0 }, lk[3] = { 0 };
    for (;;) {
        Sleep(10000);
        fprintf(stderr, "[jobs] waits per s:");
        for (int k = 0; k < WS_N; k++) {
            const uint64_t ns = s_ws_ns[k], n = s_ws_n[k], mx = __atomic_exchange_n(&s_ws_max[k], 0, __ATOMIC_RELAXED);
            fprintf(stderr, " %s %.2f ms (%llu, max %.2f)", s_ws_name[k], (double)(ns - last[k]) / 1e7,
                    (unsigned long long)((n - lastn[k]) / 10), (double)mx / 1e6);
            last[k] = ns; lastn[k] = n;
        }
        fprintf(stderr, "\n");
        { static uint64_t lst[5], len[5]; fprintf(stderr, "[jobs] main in 0x350CE0 by job-1 state, ms/s:");
          for (int k = 0; k < 5; k++) { const uint64_t v = s_lw_state_ns[k], e = s_lw_entry_state[k];
              fprintf(stderr, " s%d %.2f (entered in it %llu/s)", k, (double)(v - lst[k]) / 1e7, (unsigned long long)((e - len[k]) / 10)); lst[k] = v; len[k] = e; }
          { static uint64_t lsk; const uint64_t sk = s_lwd_skips; fprintf(stderr, "; step-7 waits skipped %llu/s", (unsigned long long)((sk - lsk) / 10)); lsk = sk; }
          fprintf(stderr, "\n"); }
        if (s_on) {   /* (jw) */
            static uint64_t lf[2], lw[3];
            const uint64_t fn = s_fl_n, fns = s_fl_ns, w0 = s_wk_n[0], w1 = s_wk_n[1], w2 = s_wk_n[2];
            fprintf(stderr, "[jobs] main-thread flushes per s: %llu, %.2f ms in the claim; pool wakes per s: by a claim %llu, left to "
                    "the wake in flight %llu, chained %llu (wake1 %s)\n", (unsigned long long)((fn - lf[0]) / 10),
                    (double)(fns - lf[1]) / 1e7, (unsigned long long)((w0 - lw[0]) / 10), (unsigned long long)((w1 - lw[1]) / 10),
                    (unsigned long long)((w2 - lw[2]) / 10), s_wake1 ? "on" : "off");
            lf[0] = fn; lf[1] = fns; lw[0] = w0; lw[1] = w1; lw[2] = w2;
        }
        const uint64_t ks = s_kick_sleeps, kw = s_kick_woken, kn = s_kick_ns;
        fprintf(stderr, "[jobs] light kicker per s: %llu sleeps, %.2f ms on the timer or event, %llu woken by the main thread's wait (kick-wake %s)\n",
                (unsigned long long)((ks - lk[0]) / 10), (double)(kn - lk[2]) / 1e7, (unsigned long long)((kw - lk[1]) / 10), s_kwake ? "on" : "off");
        lk[0] = ks; lk[1] = kw; lk[2] = kn;
        {
            static uint64_t le[7];
            uint64_t e[7];
            for (int i = 0; i < 5; i++) e[i] = s_edge_sleeps[i];
            e[5] = s_edge_woken; e[6] = s_edge_ns;
            fprintf(stderr, "[jobs] edge kicker per s: sleeps in state 0/1/2/other %llu/%llu/%llu/%llu, %.2f ms on the timer (edge-timer %s)\n",
                    (unsigned long long)((e[0] - le[0]) / 10), (unsigned long long)((e[1] - le[1]) / 10), (unsigned long long)((e[2] - le[2]) / 10),
                    (unsigned long long)((e[3] + e[4] - le[3] - le[4]) / 10), (double)(e[6] - le[6]) / 1e7,
                    s_etimer ? "on" : "off");
            for (int i = 0; i < 7; i++) le[i] = e[i];
        }
        fprintf(stderr, "[jobs] long main-thread waits in 10 s (>= 4 / 12 / 30 ms):");
        for (int k = 0; k < WS_N; k++) {
            uint64_t c[3];
            for (int i = 0; i < 3; i++) c[i] = __atomic_exchange_n(&s_ws_long[k][i], 0, __ATOMIC_RELAXED);
            if (c[0] | c[1] | c[2]) fprintf(stderr, " %s %llu/%llu/%llu", s_ws_name[k], (unsigned long long)(c[0] + c[1] + c[2]),
                                            (unsigned long long)(c[1] + c[2]), (unsigned long long)c[2]);
        }
        fprintf(stderr, "\n");
    }
    return 0;
}
/* (critprobe) the query drain 0x29A8EC (r3 phys): B6 pending states at entry, B7 the broadphase dirty count around
 * it, the polled waiting inside it (site CPS_DRAIN, see hook_token_test_cp) */
static void cp_drain(ppu_context* c, ppu_hook_body b)
{
    if (c->thread_id != 1) { ppu_hook_call(c, b); return; }
    const uint32_t phys = (uint32_t)c->gpr[3], lr = (uint32_t)c->lr;
    const int g = (lr >= 0x0029C23Cu && lr < 0x0029C600u) ? 0 : 1;
    const uint64_t t0 = cp_tsc();
    if (g == 1) cp_fe_stamp(3, t0);
    uint32_t rec = G32(phys + 262468);
    for (int n = 0; rec && n < 512; n++) {
        const int st = wws_crit_token_state(rec + 24);
        g_cp_phys.d_pend[st < 0 ? 3 : st]++;
        rec = G32(rec + 32);
    }
    g_cp_phys.d_pend_calls++;
    const uint32_t dirty0 = G32(phys + 212);
    t_cp_in_drain = 1; t_cp_pcls = -1;
    if (s_on && s_wait && s_evwait) hook_drain(c, b); else ppu_hook_call(c, b);
    t_cp_in_drain = 0; t_cp_pcls = -1;
    g_cp_phys.d_calls[g]++; g_cp_phys.d_t[g] += cp_tsc() - t0;
    if (g == 0) { g_cp_phys.d_dirty_calls++; if (G32(phys + 212) > dirty0) g_cp_phys.d_dirty_grew++; }
}
/* (critprobe) the job side's log: cumulative values, one [critw] and one [critj] line a second (tools: work/maps/
 * critical-jobs/cp_agg.py takes the difference over a window). Times in us. */
static DWORD WINAPI cp_log_main(LPVOID arg)
{
    (void)arg;
    static const char* const site[CPS_N] = { "PHYS213", "DRAIN", "ANIM", "CDE2C", "LIGHTS", "TOKOTHER", "ARROTHER", "ARENA", "TESTOTHER" };
    static const char st[CPST_N] = { 'Q', 'R', 'U', 'B', 'H' };
    static const char* const mg[CPM_N] = { "213", "218", "220", "201", "200", "204", "210", "208", "216", "223", "oth" };
    static char line[16384];
    const uint64_t q0 = GetTickCount64();
    for (;;) {
        Sleep(1000);
        s_cp_tus = wws_crit_tsc_per_us();
        const double tu = s_cp_tus;
        int o = snprintf(line, sizeof line, "[critw] t=%llu tus=%.1f f=%llu", (unsigned long long)(GetTickCount64() - q0), tu,
                         (unsigned long long)g_cp_frames);
        for (int k = 0; k < CPS_N && o < (int)sizeof line - 512; k++) {
            o += snprintf(line + o, sizeof line - o, " %s=%.0f,%llu,%.0f,%.0f", site[k], g_cp_wait.total[k] / tu,
                          (unsigned long long)g_cp_wait.events[k], g_cp_wait.owndone[k] / tu,
                          k == CPS_ANIM ? g_cp_wait.anim_productive / tu : 0.0);
            for (int r = 0; r < 2; r++) for (int x = 0; x < CPST_N; x++) for (int gg = 0; gg < CPM_N; gg++) {
                const uint64_t v = g_cp_wait.t[k][r][x][gg];
                if (v && o < (int)sizeof line - 64) o += snprintf(line + o, sizeof line - o, " %s.%c%c%s=%.0f", site[k], r ? 'x' : 'o', st[x], mg[gg], v / tu);
            }
            for (int gg = 0; gg < CPM_N; gg++) if (g_cp_wait.own_mod[k][gg] && o < (int)sizeof line - 64)
                o += snprintf(line + o, sizeof line - o, " %s.wm%s=%llu", site[k], mg[gg], (unsigned long long)g_cp_wait.own_mod[k][gg]);
        }
        for (int k = 0; k < WS_N && o < (int)sizeof line - 64; k++)
            o += snprintf(line + o, sizeof line - o, " ws%d=%.0f,%llu", k, s_ws_ns[k] / 1e3, (unsigned long long)s_ws_n[k]);
        o += snprintf(line + o, sizeof line - o, " tagok=%llu tagbad=%llu", (unsigned long long)s_cp_tag_ok, (unsigned long long)s_cp_tag_bad);
        fprintf(stderr, "%s\n", line);
        o = snprintf(line, sizeof line, "[critj] t=%llu f=%llu", (unsigned long long)(GetTickCount64() - q0), (unsigned long long)g_cp_frames);
        for (int md = 0; md < 256 && o < (int)sizeof line - 128; md++) {
            if (!g_cp_jobs.n[md]) continue;
            o += snprintf(line + o, sizeof line - o, " m%d=%llu,%.0f,%.0f,%llu,%.0f,%.0f", md, (unsigned long long)g_cp_jobs.n[md],
                          g_cp_jobs.run[md] / tu, g_cp_jobs.queue[md] / tu, (unsigned long long)g_cp_jobs.main_n[md],
                          g_cp_jobs.main_run[md] / tu, g_cp_jobs.qmax[md] / tu);
        }
        fprintf(stderr, "%s\n", line);
    }
    return 0;
}
static void waitstat_install(void)
{
    s_ws_inner[WS_TOKEN] = (s_on && s_wait) ? hook_token_wait : ws_pass;
    s_ws_inner[WS_ARRAY] = (s_on && s_wait) ? hook_array_wait : ws_pass;
    s_ws_inner[WS_ARENA] = (s_on && s_wait) ? hook_arena_wait : ws_pass;
    s_ws_inner[WS_DRAIN] = g_crit_probe ? cp_drain : (s_on && s_wait && s_evwait) ? hook_drain : ws_pass;
    s_ws_inner[WS_LIGHT] = hook_light_wait;
    s_ws_inner[WS_RSXREF] = ws_pass;
    s_ws_inner[WS_STREAM] = ws_pass;
    s_ws_inner[WS_EDGE] = ws_pass;
    ppu_hook_set(HOOK_TOKEN_WAIT, ws_wrap_WS_TOKEN);
    ppu_hook_set(HOOK_ARRAY_WAIT, ws_wrap_WS_ARRAY);
    ppu_hook_set(HOOK_ARENA_WAIT, ws_wrap_WS_ARENA);
    ppu_hook_set(HOOK_DRAIN, ws_wrap_WS_DRAIN);
    ppu_hook_set(HOOK_LIGHT_WAIT, ws_wrap_WS_LIGHT);
    ppu_hook_set(HOOK_RSX_REF_WAIT, ws_wrap_WS_RSXREF);
    ppu_hook_set(HOOK_STREAM_HS, ws_wrap_WS_STREAM);
    ppu_hook_set(HOOK_EDGE_WAIT, ws_wrap_WS_EDGE);
    CreateThread(NULL, 1u << 16, ws_main, NULL, 0, NULL);
}
#ifdef _WIN32
extern void (*volatile g_ps3_label_wake_hook)(void);   /* runtime/syscalls/sys_timer.c (C6 PS3_LABEL_WAKE) */
static void kick_label_wake(void) { SetEvent(s_kick_ev); }
#endif
/* kick-wake (above): the kicker's thread mark, the main thread's wait, the sleep hook */
static void kick_install(void)
{
#ifdef _WIN32
    s_kwake = env_int("PS3_KICK_WAKE", 1);
    if (s_kwake && !(s_kick_ev = CreateEventW(NULL, FALSE, FALSE, NULL))) s_kwake = 0;
    s_etimer = env_int("PS3_EDGE_TIMER", 0);   /* off: +10-13% 1% low on 14 cores, neutral on 4c/8t (§7 E1) */
#endif
    if (!s_kwake && !s_etimer && !s_waitstat) return;
    ppu_hook_set(HOOK_LIGHT_KICKER, hook_light_kicker);
    ppu_hook_set(HOOK_LIGHT_WAIT, hook_light_wait);   /* WAITSTAT replaces it with its timing wrapper */
    ppu_hook_set(HOOK_EDGE_KICKER, hook_edge_kicker);
    g_ps3_usleep_hook = kick_usleep;
#ifdef _WIN32
    { const int us = main_wait_us();   /* (main-waits) */
      if (s_kwake && us > 0 && (s_lw_ev = CreateEventW(NULL, FALSE, FALSE, NULL))) {
          s_lw_spin_us = us; ppu_hook_set(HOOK_LIGHT_POLL, hook_light_poll); } }
#endif
#ifdef _WIN32
    if (s_kwake) g_ps3_label_wake_hook = kick_label_wake;   /* C6 PS3_LABEL_WAKE: the RSX's labels wake it too */
#endif
}

/* The engine is a static library: an object nothing references is not linked, and its constructor
 * never runs. spu_jobrec.c references wws_native.c, which references this. */
void wws_runner_link(void) {}

__attribute__((constructor)) static void wws_runner_ctor(void)
{
    { LARGE_INTEGER c; QueryPerformanceCounter(&c); s_cal_tsc0 = cp_tsc(); s_cal_qpc0 = (uint64_t)c.QuadPart; }   /* spin_ticks */
    cfg_init();
    g_crit_probe = env_int("PS3_CRIT_PROBE", 0);
    if (g_crit_probe) {   /* (critprobe) implies WAITSTAT (the drain hook, the frame-end waits' totals) */
        s_waitstat = 1;
        LARGE_INTEGER c; QueryPerformanceCounter(&c); s_cp_q0 = (uint64_t)c.QuadPart; s_cp_t0 = cp_tsc();
        CreateThread(NULL, 1u << 16, cp_log_main, NULL, 0, NULL);
        fprintf(stderr, "[critw] PS3_CRIT_PROBE=%d: the critical-jobs probes are on (work/maps/critical-jobs)\n", g_crit_probe);
    }
    kick_install();
    if (!s_on) { if (s_waitstat) waitstat_install(); return; }
    ppu_hook_set(HOOK_FLUSH, hook_flush);
    if (s_wait) {
        ppu_hook_set(HOOK_TOKEN_WAIT, hook_token_wait);
        ppu_hook_set(HOOK_ARRAY_WAIT, hook_array_wait);
        ppu_hook_set(HOOK_ARENA_WAIT, hook_arena_wait);
        ppu_hook_set(HOOK_TOKEN_TEST, hook_token_test);
        if (s_evwait) ppu_hook_set(HOOK_DRAIN, hook_drain);   /* (native/jobs) the drain's polls block (above) */
    }
    if (env_int("PS3_D_HELP", 1)) inf2_dlogic_help = dlogic_help;   /* Track D's tick loop (above) */
    if (s_wait && s_evwait) inf2_dlogic_idle_wait = dlogic_idle_wait;   /* (native/jobs) its idle passes */
    if (s_waitstat) waitstat_install();
    { const char* e = getenv("PS3_NATIVE_JOBS");
      fprintf(stderr, "[jobs] PS3_NATIVE_JOBS=%s: the job managers go to the native runner\n", e && *e ? e : "1 (default)"); }
}
