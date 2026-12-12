/*
 * ps3_ftrace -- a timeline of who waits for whom, frame by frame.
 *
 * PS3_FTRACE=<start s>:<seconds>:<path> records timestamped spans from the PPU
 * syscall dispatcher, the SPU channel waits, the RSX FIFO walker and the Metal
 * backend for <seconds> starting <start s> after the first hook ran (~boot),
 * then writes them to <path> as text for tools/ftrace_report.py:
 *   # ps3_ftrace start_us=<n> end_us=<n> spans=<n> dropped=<n>
 *   T <tid> <name>                         PPU thread names
 *   <kind> <who> <a hex> <b hex> <t0 us> <t1 us>
 *
 * A sampling profile says where CPU time goes; it cannot say why a frame takes
 * 130 ms when no thread is busy for 130 ms. That is a latency chain -- the PPU
 * waiting on SPU tasks waiting on the RSX waiting on the GPU -- and only a
 * timeline shows it.
 *
 * Header-only on purpose: the hooked files are also compiled on their own by
 * self-contained tests, and a new link dependency would break each of them.
 * The state is one weak/selectany object the linker folds into a single copy;
 * the functions are static inline. Off (the default), every hook is a load
 * and a predictable branch. Knobs: PS3_FTRACE_MIN_US (shortest span kept,
 * default 20), PS3_FTRACE_MERGE_US (usleep polls of one thread at one call
 * site closer than this become one span, default 300), PS3_FTRACE_CAP (spans
 * kept, default 4M = 128 MB, allocated only when recording), PS3_FTRACE_KINDS
 * (comma-separated span kinds to keep, default all: a long A/B run keeps
 * 4,5,6,7,9,10,15 and leaves out the usleep polls that are most of a trace).
 */
#ifndef PS3EMU_PS3_FTRACE_H
#define PS3EMU_PS3_FTRACE_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#  include <windows.h>
#else
#  include <time.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

enum ps3_ft_kind {
    PS3_FT_SYSCALL     = 1,  /* who = PPU tid, a = syscall number, b = guest lr        */
    PS3_FT_USLEEP      = 2,  /* who = PPU tid, a = usleep calls merged, b = guest lr   */
    PS3_FT_SPU_WAIT    = 3,  /* who = SPU id,  a = channel,      b = LS pc             */
    PS3_FT_SPU_BUSY    = 4,  /* who = SPU id,  a = lifted image, b = SPURS wid (LS 0x1DC) */
    PS3_FT_SEMA        = 5,  /* RSX blocked on ACQUIRE: a = label offset, b = value    */
    PS3_FT_SEMA_GAVEUP = 6,  /* same, ended by a bounded acquire giving up            */
    PS3_FT_DRAIN       = 7,  /* one RSX FIFO drain pass, a = 1 if it ended on an ACQUIRE */
    PS3_FT_FLIP_FIFO   = 8,  /* instant: the RSX reached a flip, a = buffer            */
    PS3_FT_FLIP_REQ    = 9,  /* instant: the guest asked for a flip, a = buffer        */
    PS3_FT_PRESENT     = 10, /* the host presented a guest frame                       */
    PS3_FT_GPU_ENCODE  = 11, /* Metal: CPU encode of the recorded draws, a = 1 present / 0 flush, b = records */
    PS3_FT_GPU_WAIT    = 12, /* Metal: CPU waits for the GPU, a = 1 present / 0 flush / 2 in-flight bound, b = flush reason */
    PS3_FT_READBACK    = 13, /* Metal: render target read back to the CPU, a = w, b = h */
    PS3_FT_GPU_EXEC    = 14, /* Metal: a command buffer's own GPU time, ending when the CPU saw it
                              * complete; who = render passes, a = depth resolves | colour copies << 16,
                              * b = 1 present / 0 flush */
    PS3_FT_TOGGLE      = 15, /* instant: PS3_TOGGLE_FILE changed a knob (ps3_toggles.h); who = knob id
                              * (64 + n: the n-th name that is not a built-in knob), a = old value,
                              * b = new value (a string knob: a hash of its text) */
    PS3_FT_COMPILE     = 16, /* RSX thread built a shader or pipeline on first use: who = 0 the
                              * engine's whole pipeline miss (decompile + backend), 1 vertex /
                              * 2 fragment function (HLSL -> MSL -> Metal library), 3 Metal
                              * pipeline state, 4 the HLSL -> MSL translation alone (inside 1/2);
                              * a = 1 built / 0 failed */
    PS3_FT_TEXUP       = 17, /* RSX thread decoded + uploaded a guest texture: a = source KB,
                              * b = 0 new, 1 content changed; | 2 when it evicted another */
    PS3_FT_SPU_JOB     = 18, /* one WWS job-module call (needs PS3_JOBSTAT=1): who = SPU id,
                              * a = job overlay id (jobstat's ovl), b = entry LS pc; spans
                              * shorter than PS3_FTRACE_MIN_US are dropped */
    PS3_FT_MAIN_WAIT   = 26, /* (mainperf) a main-thread wait the job runner times (PS3_NATIVE_JOBS_WAITSTAT=1):
                              * who = guest thread id, b = the caller's lr, a = (the waited manager's job module << 8) | 0 token 0x38B43C, 1 array 0x38AA14, 2 arena, 3 drain
                              * 0x29A8EC, 4 job-1 0x350CE0, 5 RSX ref 0x13ACE8, 6 stream 0x1E485C, 7 job-2 0x351644 */
    PS3_FT_KICKWAIT    = 27, /* (mainperf) the FIFO walker waits for the title's next commands (cellGcm_fifo_kick_wait) */
    PS3_FT_EXEC_IDLE   = 28, /* (mainperf) the RSX split's draw engine (rsx_exec) has no records: spin + sleep */
    PS3_FT_POOL_IDLE   = 29, /* (mainperf) a native job pool thread finds no ticket: spin + sleep; who = pool index */
    PS3_FT_FLUSH       = 23, /* (mainperf) instant: a job-ring flush (0x38AC78) reaches the runner: who = guest thread,
                              * a = manager module, b = the caller's lr */
    PS3_FT_CELL_DEC    = 22, /* (mainperf) instant: a finished job counts a dependency cell down: who = pool index (100 = a
                              * waiter), a = job module | manager module << 8 | the count before << 16, b = the cell */
    PS3_FT_WAIT_BLOCK  = 31, /* (mainperf) instant at a token wait's start: the waited manager's barrier state
                              * (wws_runner.c ws_block_note) */
    PS3_FT_POOL_JOB    = 30, /* (mainperf) one job run by the native runner: who = pool index (100 = a waiter running
                              * it itself), a = job module | manager module << 8, b = microseconds it sat queued */
    PS3_FT_TQ_IDLE     = 32, /* (jw) the Vulkan recording worker has no records: spin + sleep (vk_threaded_rec.h) */
    PS3_FT_TQ_WAIT     = 33, /* (jw) a thread waits for the recording worker: a = 0 vk_tq_sync (a drain), 1 vk_tq_present_wait,
                              * 2 tq_alloc (the ring is full); who = 0 */
    PS3_FT_SP_WAIT     = 34, /* (jw) a thread waits for the RSX split's draw engine to consume its ring (rsx_split.c
                              * sp_wait_r): who = 0, b = the records still to consume when it began (bytes, capped) */
    PS3_FT_RT_WAIT     = 35, /* (small spoons 5) main waits in inf2_rthread.c: a = 1 the RSX reference (frame lag), 2 the
                              * job-ring reset, 3 the phase lists' partial fence, 4 a full fence; b = the ref target (1) */
    PS3_FT_RT_ITEM     = 36, /* (small spoons 5) pc-rthread runs one queued render-side call: a = its guest address */
    PS3_FT_REF_PUB     = 37, /* (small spoons 5) instant: a fence value reaches the guest's ref word, a = the value */
    PS3_FT_MAIN_LOOP   = 38, /* (small spoons 5) instant: main reaches the effect flip 0x2BBDE0 (frame mark) */
    PS3_FT_SPU_WAKE    = 19, /* an SPU channel wait that slept: t0 = first producer wake
                              * (spu_ch_wake), t1 = the thread runs again; who = SPU id,
                              * a = channel | 10 ms timeouts << 8, b = 1 woken by a producer,
                              * 0 = only the re-poll (t0 = t1) */
};

#if defined(_MSC_VER)
#  define PS3_FT_SHARED __declspec(selectany)
#else
#  define PS3_FT_SHARED __attribute__((weak))
#endif

typedef struct { uint64_t t0, t1; uint32_t a, b, who, kind; } ps3_ft_rec;

enum { PS3_FT_TIDS = 256 };

typedef struct {
    int on;              /* 0 unknown, 1 initialising, 2 recording, 3 off/done */
    int dumped;
    uint32_t n, cap, dropped;
    uint64_t base, start, end, min, merge;
    uint64_t kinds;      /* bit k: keep spans of kind k (PS3_FTRACE_KINDS; (jw) 64 kinds) */
    ps3_ft_rec* buf;
    char path[1024];
    struct { uint64_t t0, t1; uint32_t lr, n; } us[PS3_FT_TIDS];   /* usleep run being merged */
    char names[PS3_FT_TIDS][28];
} ps3_ft_state;

PS3_FT_SHARED ps3_ft_state g_ps3_ft = { 0 };

static inline uint64_t ps3_ft_now(void)
{
#ifdef _WIN32
    LARGE_INTEGER c, f;
    QueryPerformanceCounter(&c); QueryPerformanceFrequency(&f);
    return (uint64_t)((double)c.QuadPart * 1e9 / (double)f.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

static inline void ps3_ft_dump(void)
{
    ps3_ft_state* s = &g_ps3_ft;
    if (__atomic_exchange_n(&s->dumped, 1, __ATOMIC_ACQ_REL)) return;
    __atomic_store_n(&s->on, 3, __ATOMIC_RELEASE);
    /* Close the open usleep runs; their threads may still be in them. */
    for (uint32_t t = 0; t < PS3_FT_TIDS; t++) {
        if (!s->us[t].n) continue;
        const uint32_t i = __atomic_fetch_add(&s->n, 1, __ATOMIC_RELAXED);
        if (i >= s->cap) break;
        ps3_ft_rec r = { s->us[t].t0, s->us[t].t1, s->us[t].n, s->us[t].lr, t, PS3_FT_USLEEP };
        s->buf[i] = r;
    }
    uint32_t n = __atomic_load_n(&s->n, __ATOMIC_ACQUIRE);
    if (n > s->cap) n = s->cap;
    FILE* f = fopen(s->path, "w");
    if (!f) { fprintf(stderr, "[ftrace] cannot write %s\n", s->path); return; }
    fprintf(f, "# ps3_ftrace start_us=%.3f end_us=%.3f spans=%u dropped=%u\n",
            (double)(s->start - s->base) / 1e3, (double)(s->end - s->base) / 1e3, n, s->dropped);
    /* (jw1) the times' zero on the clock (ps3_ft_now): lines up a perf record -k CLOCK_MONOTONIC with the spans */
    fprintf(f, "# ps3_ftrace clock base_ns=%llu\n", (unsigned long long)s->base);
    for (uint32_t t = 0; t < PS3_FT_TIDS; t++)
        if (s->names[t][0]) fprintf(f, "T %u %s\n", t, s->names[t]);
    for (uint32_t i = 0; i < n; i++) {
        const ps3_ft_rec* r = &s->buf[i];
        if (!r->kind) continue;   /* claimed but never filled: a writer raced the dump */
        fprintf(f, "%u %u %x %x %.3f %.3f\n", r->kind, r->who, r->a, r->b,
                (double)(r->t0 - s->base) / 1e3, (double)(r->t1 - s->base) / 1e3);
    }
    fclose(f);
    fprintf(stderr, "[ftrace] wrote %u spans (%u dropped) to %s\n", n, s->dropped, s->path);
}

static inline void ps3_ft_dump_atexit(void) { ps3_ft_dump(); }

/* First hook: read PS3_FTRACE once. Hooks see "off" while another thread is
 * still setting up, which only loses spans before the window anyway. */
static inline int ps3_ft_init(void)
{
    ps3_ft_state* s = &g_ps3_ft;
    int expect = 0;
    if (!__atomic_compare_exchange_n(&s->on, &expect, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return expect == 2;
    int on = 3;
    const char* e = getenv("PS3_FTRACE");
    double start = 0, secs = 0;
    int used = 0;
    if (e && *e) {
        if (sscanf(e, "%lf:%lf:%n", &start, &secs, &used) < 2 || !used || secs <= 0) {
            fprintf(stderr, "[ftrace] PS3_FTRACE=<start s>:<seconds>:<path>, got '%s'\n", e);
        } else {
            snprintf(s->path, sizeof s->path, "%s", e + used);
            const char* m = getenv("PS3_FTRACE_MIN_US");
            s->min = (m ? strtoull(m, 0, 10) : 20ull) * 1000ull;
            const char* g = getenv("PS3_FTRACE_MERGE_US");
            s->merge = (g ? strtoull(g, 0, 10) : 300ull) * 1000ull;
            const char* kl = getenv("PS3_FTRACE_KINDS");
            s->kinds = ~0ull;
            if (kl && *kl) {
                s->kinds = 0;
                for (const char* q = kl; *q;) {
                    char* qe; const long k = strtol(q, &qe, 10);
                    if (qe == q) break;
                    if (k >= 0 && k < 64) s->kinds |= 1ull << k;
                    q = *qe == ',' ? qe + 1 : qe;
                }
            }
            const char* c = getenv("PS3_FTRACE_CAP");
            s->cap = c ? (uint32_t)strtoul(c, 0, 10) : 4u << 20;
            s->buf = (ps3_ft_rec*)calloc(s->cap, sizeof(ps3_ft_rec));
            if (!s->buf) {
                fprintf(stderr, "[ftrace] no memory for %u spans\n", s->cap);
            } else {
                s->base = ps3_ft_now();
                s->start = s->base + (uint64_t)(start * 1e9);
                s->end = s->start + (uint64_t)(secs * 1e9);
                atexit(ps3_ft_dump_atexit);
                fprintf(stderr, "[ftrace] recording %.1f s from t=%.1f s into %s\n", secs, start, s->path);
                on = 2;
            }
        }
    }
    __atomic_store_n(&s->on, on, __ATOMIC_RELEASE);
    return on == 2;
}

/* The hook guard: one load when off. */
static inline int ps3_ft_on(void)
{
    const int on = __atomic_load_n(&g_ps3_ft.on, __ATOMIC_RELAXED);
    if (__builtin_expect(on == 2, 0)) return 1;
    if (__builtin_expect(on != 0, 1)) return 0;
    return ps3_ft_init();
}
#define PS3_FT_ON() ps3_ft_on()

static inline uint64_t ps3_ft_min_ns(void) { return g_ps3_ft.min; }

static inline void ps3_ft_span(int kind, uint32_t who, uint32_t a, uint32_t b,
                               uint64_t t0, uint64_t t1)
{
    ps3_ft_state* s = &g_ps3_ft;
    if (__atomic_load_n(&s->on, __ATOMIC_RELAXED) != 2) return;
    if (t1 < s->start) return;
    if (t0 > s->end) { ps3_ft_dump(); return; }
    if (!(s->kinds >> (kind & 63) & 1u)) return;
    const uint32_t i = __atomic_fetch_add(&s->n, 1, __ATOMIC_RELAXED);
    if (i >= s->cap) { __atomic_fetch_add(&s->dropped, 1, __ATOMIC_RELAXED); return; }
    ps3_ft_rec r = { t0, t1, a, b, who, (uint32_t)kind };
    s->buf[i] = r;
}

/* sys_timer_usleep polls come tens of thousands a second; consecutive sleeps of
 * one thread from one call site within PS3_FTRACE_MERGE_US become one span.
 * Only the sleeping thread touches its slot. */
static inline void ps3_ft_usleep(uint32_t tid, uint32_t lr, uint64_t t0, uint64_t t1)
{
    ps3_ft_state* s = &g_ps3_ft;
    if (tid >= PS3_FT_TIDS || __atomic_load_n(&s->on, __ATOMIC_RELAXED) != 2) return;
    if (s->us[tid].n && s->us[tid].lr == lr && t0 - s->us[tid].t1 <= s->merge) {
        s->us[tid].t1 = t1; s->us[tid].n++;
        return;
    }
    if (s->us[tid].n)
        ps3_ft_span(PS3_FT_USLEEP, tid, s->us[tid].n, s->us[tid].lr, s->us[tid].t0, s->us[tid].t1);
    s->us[tid].t0 = t0; s->us[tid].t1 = t1; s->us[tid].lr = lr; s->us[tid].n = 1;
}

/* A PPU thread's name, for the report's labels. */
static inline void ps3_ft_name(uint32_t tid, const char* name)
{
    if (tid >= PS3_FT_TIDS || !name || !PS3_FT_ON()) return;
    snprintf(g_ps3_ft.names[tid], sizeof g_ps3_ft.names[tid], "%s", name);
}

#ifdef __cplusplus
}
#endif

#endif
