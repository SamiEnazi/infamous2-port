/* inFAMOUS 2: natives of the lifted functions of image 217 (jobmod_a8878f357356_e58a0, the arc / sprite particle job:
 * one job per emitter instance, kicked by 0x2D14CC from the spawner 0x2CFAB8, def type 3B7). Game-derived: natives/spu
 * of the port, never the engine. (l2-drop-15, 2026-12-08, GitHub #15)
 *
 * Why: holding L2 (drain / the "highlight" pulse) makes the game spawn many arc emitters; on a 4-core PC (i7-3770, the
 * SSE4.1 module) the pool threads then spent 40% of their samples in job 217 and the frame went from 33 to 66-100 ms
 * (the player's hitches.tsv, refresh 13). The hitch-catcher profile of the job here (m08, L2 held): 0x46D0 36%,
 * 0x6740 19% (+0x4078 15% inside it), 0x5E58 12-17% (+0x4150), the random number generator 0x9A78 8.5%: ~95%.
 *
 *   0x46D0  the emitter's particles (with 0x9310 / 0x9168 the 64x36 lighting-grid sample, 0x9478, 0x97C0 / 0x9800 / 0x9830
 *           half floats, 0x9A78 the random numbers, 0x9BC8)
 *   0x6740  the arc segments (with 0x4078 the closest point of a segment, 0x97C0 / 0x9800, 0x9A78, 0x9BC8)
 * Both are written out as plain C (job217_vec.inc, j217-vec, 2026-12-08): the same arcs (the random numbers exactly, the
 * floats to their last bits), 4.9x / 5.7x faster a call than the lift's own code with its callees inlined, the job 3.1x
 * faster with L2 held at m08 (96-101 -> 31-33 us, the SSE4.1 module). They run only when the PC version of job 217
 * (engine/libs/spurs/native_jobs/job217.c, the default) is off.
 *
 * Switches (read at the first call): PS3_NATIVE_J217=0 both off (the lifted job); PS3_NATIVE_J217_<ADDR>=0 one off
 * (e.g. PS3_NATIVE_J217_46D0=0). PS3_SPU_NATIVE=0 turns off every SPU native. Diagnostics (any routes the calls through
 * the diag path):
 *   J217_VCHECK=<n>  every n-th call runs the native on the real local store, keeps its result, puts the LS and the
 *                    registers back, runs the lifted function and compares with float tolerance (see jv_vcheck_cmp);
 *                    the lifted result is kept, so a job replay still matches ("[j217] VCHECK 46D0: N compared; all: W
 *                    words differ, C close, B not")
 *   J217_STATS=<n>   a line per function every n calls: mean TSC ticks a call of whichever path ran */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <immintrin.h>

#include "spu_context.h"
#include "spu_helpers.h"

#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

#define J217_IMAGE 217
#define NOINL      __attribute__((noinline))

#include <math.h>
#include "job217_vec.inc"   /* (j217-vec) 0x6740 / 0x46D0 as plain C */

int spu_native_register(int image_id, uint32_t addr, int (*fn)(spu_context*));
void jobmod_a8878f357356_e58a0_spu_func_000046D0(spu_context* ctx);
void jobmod_a8878f357356_e58a0_spu_func_00006740(spu_context* ctx);

typedef struct {
    uint32_t addr;
    const char* tag;
    int (*nat)(spu_context*);
    void (*lifted)(spu_context*);
    int on;
    volatile long long calls, tsc, chk_n;
} NF;
static NF s_nf[] = {
    { 0x46D0u, "46D0", v46d0, jobmod_a8878f357356_e58a0_spu_func_000046D0, 1 },
    { 0x6740u, "6740", v6740, jobmod_a8878f357356_e58a0_spu_func_00006740, 1 },
};
#define NNF ((int)(sizeof s_nf / sizeof s_nf[0]))
static volatile int s_init = -1;             /* -1 not read, 0 all off, 1 on */
static int s_diag, s_stats, s_vcheck;
static SPU_THREAD_LOCAL int t_inlift;        /* the diag path runs the lifted body: decline */
static SPU_THREAD_LOCAL uint8_t* t_ls_nat;
static SPU_THREAD_LOCAL uint8_t* t_ls_in;

static void j217_init(void)
{
    static volatile long once;
    if (__atomic_exchange_n(&once, 1, __ATOMIC_ACQ_REL)) { while (__atomic_load_n(&s_init, __ATOMIC_ACQUIRE) < 0) _mm_pause(); return; }
    const char* e = getenv("PS3_NATIVE_J217");
    const int all = !(e && e[0] == '0');
    for (int i = 0; i < NNF; i++) {
        char nm[64]; snprintf(nm, sizeof nm, "PS3_NATIVE_J217_%s", s_nf[i].tag);
        const char* v = getenv(nm);
        s_nf[i].on = all && !(v && v[0] == '0');
    }
    e = getenv("J217_VCHECK"); s_vcheck = e ? (atoi(e) > 0 ? atoi(e) : 1) : 0;
    e = getenv("J217_STATS"); s_stats = e ? atoi(e) : 0;
    s_diag = s_vcheck || s_stats > 0;
    fprintf(stderr, "[j217] natives of the arc / sprite job (PS3_NATIVE_J217):");
    for (int i = 0; i < NNF; i++) fprintf(stderr, " 0x%s %s", s_nf[i].tag, s_nf[i].on ? "on" : "off");
    fprintf(stderr, "%s\n", s_vcheck ? " (VCHECK on)" : "");
    __atomic_store_n(&s_init, all, __ATOMIC_RELEASE);
}

/* (j217-vec) VCHECK: the plain-C result against the lifted one, with float tolerance. The SPU stack below r1 and the
 * link save at r1+16 are skipped (the lifted function's spills); a word that differs counts as "close" when both
 * are floats within 1e-4 relative (or 1e-5 absolute), or its halfwords are half floats within 2 steps, or its
 * bytes within 1; anything else is printed. */
static volatile long long s_vc_words, s_vc_close, s_vc_bad, s_vc_r3;
static int jv_close(uint32_t a, uint32_t b)
{
    float fa, fb; memcpy(&fa, &a, 4); memcpy(&fb, &b, 4);
    if (fa == fa && fb == fb) {
        const float d = fabsf(fa - fb), m = fmaxf(fabsf(fa), fabsf(fb));
        if (d <= 1e-4f * m || d <= 1e-5f) return 1;
    }
    int ok = 1;
    for (int h = 0; h < 2; h++) {
        const int32_t x = (int32_t)((a >> (16 * h)) & 0xFFFFu), y = (int32_t)((b >> (16 * h)) & 0xFFFFu);
        if (x == y) continue;
        if (((x ^ y) & 0x8000) == 0 && abs(x - y) <= 2) continue;
        if ((x & 0x7FFF) <= 2 && (y & 0x7FFF) <= 2) continue;
        ok = 0;
        break;
    }
    if (ok) return 1;
    for (int k = 0; k < 4; k++) if (abs((int)((a >> (8 * k)) & 255u) - (int)((b >> (8 * k)) & 255u)) > 1) return 0;
    return 1;
}
static void jv_vcheck_cmp(NF* f, long long call, const uint8_t* a, const uint8_t* b, uint32_t r1, uint32_t r3a, uint32_t r3b)
{
    long long words = 0, close = 0;
    for (uint32_t o = 0; o < SPU_LS_SIZE; o += 4) {
        if (o >= ((r1 - 0x1000u) & ~15u) && o < r1) continue;
        if (o >= r1 + 16 && o < r1 + 32) continue;
        uint32_t x, y; memcpy(&x, a + o, 4); memcpy(&y, b + o, 4);
        if (x == y) continue;
        words++;
        x = __builtin_bswap32(x); y = __builtin_bswap32(y);
        if (jv_close(x, y)) { close++; continue; }
        if (__atomic_add_fetch(&s_vc_bad, 1, __ATOMIC_RELAXED) <= 60) {
            float fx, fy; memcpy(&fx, &x, 4); memcpy(&fy, &y, 4);
            fprintf(stderr, "[j217] VCHECK %s call %lld: LS 0x%05X plain C %08X (%g) lifted %08X (%g)\n", f->tag, call, o, x, fx, y, fy);
        }
    }
    if (f->addr == 0x46D0u && r3a != r3b && __atomic_add_fetch(&s_vc_r3, 1, __ATOMIC_RELAXED) <= 20)
        fprintf(stderr, "[j217] VCHECK %s call %lld: r3 plain C %08X lifted %08X\n", f->tag, call, r3a, r3b);
    __atomic_add_fetch(&s_vc_words, words, __ATOMIC_RELAXED);
    __atomic_add_fetch(&s_vc_close, close, __ATOMIC_RELAXED);
}

static NOINL int j217_diag(spu_context* ctx, NF* f)
{
    const long long i = __atomic_fetch_add(&f->calls, 1, __ATOMIC_RELAXED);
    if (s_vcheck && f->on && i % s_vcheck == 0 && (t_ls_nat || (t_ls_nat = (uint8_t*)malloc(SPU_LS_SIZE))) &&
        (t_ls_in || (t_ls_in = (uint8_t*)malloc(SPU_LS_SIZE)))) {
        u128 g0[128];
        memcpy(g0, ctx->gpr, sizeof g0);
        memcpy(t_ls_in, SPU_LS_BASE(ctx), SPU_LS_SIZE);
        f->nat(ctx);
        const uint32_t r3v = ctx->gpr[3]._u32[0];
        memcpy(t_ls_nat, SPU_LS_BASE(ctx), SPU_LS_SIZE);
        memcpy(SPU_LS_BASE(ctx), t_ls_in, SPU_LS_SIZE);
        memcpy(ctx->gpr, g0, sizeof g0);
        t_inlift = 1;
        f->lifted(ctx);
        t_inlift = 0;
        const long long n = __atomic_add_fetch(&f->chk_n, 1, __ATOMIC_RELAXED);
        jv_vcheck_cmp(f, i, t_ls_nat, SPU_LS_BASE(ctx), g0[1]._u32[0], r3v, ctx->gpr[3]._u32[0]);
        if (n % 100 == 0)
            fprintf(stderr, "[j217] VCHECK %s: %lld compared; all: %lld words differ, %lld close, %lld not, r3 %lld\n", f->tag, n,
                    s_vc_words, s_vc_close, s_vc_bad, s_vc_r3);
        return 1;
    }
    unsigned long long dt;
    int r = 1;
    if (f->on) {
        const unsigned long long t0 = __rdtsc();
        r = f->nat(ctx);
        dt = __rdtsc() - t0;
    } else {
        t_inlift = 1;
        const unsigned long long t0 = __rdtsc();
        f->lifted(ctx);
        dt = __rdtsc() - t0;
        t_inlift = 0;
    }
    __atomic_add_fetch(&f->tsc, (long long)dt, __ATOMIC_RELAXED);
    if (s_stats && (i + 1) % s_stats == 0)
        fprintf(stderr, "[j217] %s: %lld calls, mean %.0f TSC ticks a call (%s)\n", f->tag, i + 1, (double)f->tsc / (double)(i + 1),
                f->on ? "native" : "lifted");
    return r;
}

static inline int j217_entry(spu_context* ctx, NF* f)
{
    if (__builtin_expect(s_init < 0, 0)) j217_init();
    if (__builtin_expect(t_inlift, 0)) return 0;
    if (__builtin_expect(s_diag, 0)) return j217_diag(ctx, f);
    if (!f->on) return 0;
    return f->nat(ctx);
}
static int e46d0(spu_context* ctx) { return j217_entry(ctx, &s_nf[0]); }
static int e6740(spu_context* ctx) { return j217_entry(ctx, &s_nf[1]); }
__attribute__((constructor)) static void j217_register(void)
{
    spu_native_register(J217_IMAGE, 0x46D0u, e46d0);
    spu_native_register(J217_IMAGE, 0x6740u, e6740);
}
