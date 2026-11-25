/* inFAMOUS 2: job 220 (jobmod_cbb4b5c85d75_e59f8), TSC brackets around its main phases (agent cq1, 2026-11-25;
 * a measurement only, docs/JOB220_NATIVE.md section 2).
 *
 * With J220_TSC=1 set at start, the hooks at the heads of main 0x47F0, the work function 0x4030, the BVH traversal
 * 0x6BA0, its candidate callback 0x41B8, its node fetch / wait 0x65E8, the phase-2 driver 0x8B48 and its atomic
 * reservation 0x9B40 run the lifted function itself from here (the way the check modes run it: host depth + 1, the
 * drain to the link, the image restored), between two TSC reads, and add the cycles to per-hook totals; 0x4030 also
 * reads the thread's CPU clock (CLOCK_THREAD_CPUTIME_ID) around it, so wall vs CPU shows preemption or sleeping. The
 * 0x7470 native's own J220_TSC counts (job220_native.c) cover 0x7470 and its GETs. Every J220_TSC_EVERY (default 20000)
 * jobs one line: us a job per hook (inclusive). Unset (the default), nothing is registered: the lifted code's head
 * calls find no rewrite there and run on as before. Inside a timed call the same hook is not re-entered. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <x86intrin.h>

#include "spu_context.h"
#include "spu_helpers.h"
#include "spu_jobrec.h"

int spu_native_register(int image_id, uint32_t addr, int (*fn)(spu_context*));
#define LF(a) void jobmod_cbb4b5c85d75_e59f8_spu_func_0000##a(spu_context* ctx);
LF(47F0) LF(4030) LF(6BA0) LF(41B8) LF(65E8) LF(8B48) LF(9B40)
#undef LF

enum { H47F0, H4030, H6BA0, H41B8, H65E8, H8B48, H9B40, HN };
static const char* const k_name[HN] = { "main 47F0", "work 4030", "BVH 6BA0", "callback 41B8", "node fetch 65E8", "phase2 8B48", "atomic 9B40" };
static void (*const k_fn[HN])(spu_context*) = {
    jobmod_cbb4b5c85d75_e59f8_spu_func_000047F0, jobmod_cbb4b5c85d75_e59f8_spu_func_00004030,
    jobmod_cbb4b5c85d75_e59f8_spu_func_00006BA0, jobmod_cbb4b5c85d75_e59f8_spu_func_000041B8,
    jobmod_cbb4b5c85d75_e59f8_spu_func_000065E8, jobmod_cbb4b5c85d75_e59f8_spu_func_00008B48,
    jobmod_cbb4b5c85d75_e59f8_spu_func_00009B40 };
static unsigned long long s_cyc[HN], s_n[HN], s_cpu_ns, s_wall_ns, s_jobs, s_every = 20000, s_t0, s_ns0;
static _Thread_local int t_in[HN];

static unsigned long long ns_now(clockid_t c) { struct timespec t; clock_gettime(c, &t); return (unsigned long long)t.tv_sec * 1000000000ull + (unsigned long long)t.tv_nsec; }
static void tm_print(void)
{
    const double ghz = (double)(__rdtsc() - s_t0) / (double)(ns_now(CLOCK_MONOTONIC) - s_ns0);
    const double jobs = (double)(s_jobs ? s_jobs : 1);
    char b[1024]; int o = snprintf(b, sizeof b, "[j220t] %llu jobs, us a job (inclusive, calls a job):", s_jobs);
    for (int k = 0; k < HN; k++)
        o += snprintf(b + o, sizeof b - (size_t)o, " | %s %.2f (%.1f)", k_name[k], (double)s_cyc[k] / ghz / 1000.0 / jobs, (double)s_n[k] / jobs);
    snprintf(b + o, sizeof b - (size_t)o, " | 4030 wall %.2f cpu %.2f us; TSC %.3f GHz", (double)s_wall_ns / 1000.0 / jobs, (double)s_cpu_ns / 1000.0 / jobs, ghz);
    fprintf(stderr, "%s\n", b);
}
static int tm_run(spu_context* ctx, int k)
{
    if (t_in[k] || g_spu_jobrec_mode) return 0;
    t_in[k] = 1;
    const u128 r0 = ctx->gpr[0];
    const int32_t si = (int32_t)ctx->image_id;
    unsigned long long w0 = 0, c0 = 0;
    if (k == H4030) { w0 = ns_now(CLOCK_MONOTONIC); c0 = ns_now(CLOCK_THREAD_CPUTIME_ID); }
    const unsigned long long t0 = __rdtsc();
    ctx->host_depth++;
    k_fn[k](ctx);
    spu_drain_call(ctx, r0._u32[0]);
    ctx->host_depth--;
    spu_img_restore(ctx, si);
    const unsigned long long t1 = __rdtsc();
    t_in[k] = 0;
    __atomic_add_fetch(&s_cyc[k], t1 - t0, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_n[k], 1, __ATOMIC_RELAXED);
    if (k == H4030) {
        __atomic_add_fetch(&s_cpu_ns, ns_now(CLOCK_THREAD_CPUTIME_ID) - c0, __ATOMIC_RELAXED);
        __atomic_add_fetch(&s_wall_ns, ns_now(CLOCK_MONOTONIC) - w0, __ATOMIC_RELAXED);
    }
    if (k == H47F0 && __atomic_add_fetch(&s_jobs, 1, __ATOMIC_RELAXED) % s_every == 0) tm_print();
    return 1;
}
#define TW(a) static int tm_##a(spu_context* ctx) { return tm_run(ctx, H##a); }
TW(47F0) TW(4030) TW(6BA0) TW(41B8) TW(65E8) TW(8B48) TW(9B40)
#undef TW

__attribute__((constructor)) static void j220t_register(void)
{
    const char* e = getenv("J220_TSC");
    if (!e || e[0] == '0') return;
    e = getenv("J220_TSC_EVERY"); if (e && atoll(e) > 0) s_every = (unsigned long long)atoll(e);
    s_t0 = __rdtsc(); s_ns0 = ns_now(CLOCK_MONOTONIC);
    spu_native_register(220, 0x47F0u, tm_47F0);
    spu_native_register(220, 0x4030u, tm_4030);
    spu_native_register(220, 0x6BA0u, tm_6BA0);
    spu_native_register(220, 0x41B8u, tm_41B8);
    spu_native_register(220, 0x65E8u, tm_65E8);
    spu_native_register(220, 0x8B48u, tm_8B48);
    spu_native_register(220, 0x9B40u, tm_9B40);
    fprintf(stderr, "[j220t] J220_TSC=1: TSC brackets around job 220's 0x47F0 0x4030 0x6BA0 0x41B8 0x65E8 0x8B48 0x9B40\n");
}
