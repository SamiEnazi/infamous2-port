/* inFAMOUS 2: the title's audio writer (Wwise on the second SPURS instance's SPU, host thread ps3-spu2) -- its two
 * per-voice IIR filters natively (agent se2, 2026-11-30; docs/AUDIO_TIMING.md section 10).
 *
 * Two relocatable Wwise modules run a biquad over a voice's block in place, one sample an SPU iteration:
 *   - relocmod_008f4300:0x30, its loop 0xC4..0x10C (pointer r14, bound r17: while r17 > r14):
 *       y = c11 * y1 + (c7 * y2 + (c13 * x1 + c18 * (x + x2)))         (fa, fm, fma, fma, fma)
 *     history r15 = x1, r10 = x2, r8 = y1, r9 = y2; coefficients r18, r13, r7, r11.
 *   - relocmod_00907980:0x30, its loop 0x108..0x154, entered at 0x118 (pointer r8, bound r9: while r9 > r8):
 *       y = c16 * y1 + (c19 * y2 + (c18 * x1 + (c20 * x + c17 * x2)))    (fm, fma, fma, fma, fma)
 *     history r12 = x1, r15 = x2, r11 = y1, r14 = y2; coefficients r17, r20, r18, r19, r16.
 * Each SPU iteration loads the quadword holding the sample, rotates it so the sample is in the preferred slot, runs
 * the five float ops on all four lanes and writes the result's preferred slot back into the quadword. The other three
 * lanes are the quadword's other words (inputs, or outputs already written) run through the same recurrence with the
 * coefficient registers' other words: nobody reads them, but they stay in the registers, and there they saturate at
 * +-Smax (the SPU's extended range): to the host an exponent-255 value, so the lifted code's two fma a sample take the
 * float slow path (S1's analysis, section 9).
 *
 * Exactness. Each is a REGION native (natives.txt `T@H:C`, spu_lifter.py): the lift calls spu_native_entry on the edge
 * into the loop and, when the native returns 1, goes on at the loop's exit C. All but the last iteration run here:
 *   1. the sample lane alone, in order (a scalar chain: it does not depend on the other lanes), giving the outputs;
 *   2. all four lanes, as the SPU computes them, with the quadword kept in a register: its lanes are the block's
 *      words as the SPU loop sees them at that iteration (outputs below the sample, inputs above), the outputs taken
 *      from step 1, so the four-lane chain carries no dependency from one iteration's output into the next one's
 *      input; the finished quadwords are written back as the SPU's stores leave them.
 * Every float op is done on the exact values in double precision, as spu_helpers.h's slow path does (spu__xw_wide /
 * spu__xv_*_slow: an SPU single, the exponent-255 binade included, is an ordinary double; a product of two 24-bit
 * significands is exact; the round-toward-zero double add / fma gives trunc53 of the exact result and masking the low
 * 29 bits gives the SPU's one truncation of it, trunc24(trunc53(v)) = trunc24(v); then the SPU's range: from 2^129
 * up saturates to +-Smax, below 2^-126 (zero included) is +0). So every lane is the SPU's value whatever its range:
 * nothing is ever redone, and the lifted code's slow path has no counterpart here.
 * The LAST iteration runs in the lift's own statements (audio_biquad_tr_*.inc, generated from spu_lifter.py's own
 * translation by work/bench/se2/gen_tr2.py) on the registers as the lifted loop leaves them before it, so every
 * register the loop writes ends as the lifted loop leaves it; the history registers handed to it are the exact bit
 * patterns (copies of loaded words, or the computed values; an initial register's own bits where the SPU copies it).
 * The native declines (nothing written, the lifted loop runs) unless: MXCSR is the SPU threads' (round toward zero,
 * FTZ, DAZ), the code words of the loop match this game's (the relocatable image's id depends on the lift's order:
 * registered for any image, the native checks its own code), the pointer is word-aligned, the count is 2..65536 and
 * the block lies inside the local store without wrapping.
 * Checked with PS3_SPU_NATIVE_CHECK (runtime/spu/spu_channels.c): every register, the whole local store, the MFC
 * fields and the DMA log compared with the lifted loop's, live.
 *
 * PS3_NATIVE_BIQUAD (default 1; 0 = the lifted loops, as before). PS3_NATIVE_BIQUAD_4300=0 / _7980=0: one filter each.
 * PS3_NATIVE_BIQUAD_STATS=<n>: a line every n calls (default 0: none). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <immintrin.h>

#include "spu_context.h"
#include "spu_helpers.h"

int spu_native_register_ex(int image_id, uint32_t addr, int (*fn)(spu_context*), uint32_t ck_flags, const char* name);
#define BQ_ANY_IMAGE (-1)
#define BQ_NCK_REGION 1u
#define BQ_CHUNK 256u

static int s_bq = -1, s_bq_on[2];
static unsigned long long s_bq_stats, s_bq_calls[2], s_bq_decl[2], s_bq_iters[2], s_bq_dchunk[2];

static void bq_init(void)
{
    const char* e = getenv("PS3_NATIVE_BIQUAD");
    const int on = !(e && e[0] == '0');
    const char* a = getenv("PS3_NATIVE_BIQUAD_4300");
    const char* b = getenv("PS3_NATIVE_BIQUAD_7980");
    const char* st = getenv("PS3_NATIVE_BIQUAD_STATS");
    s_bq_stats = st ? strtoull(st, NULL, 10) : 0;
    s_bq_on[0] = on && !(a && a[0] == '0');
    s_bq_on[1] = on && !(b && b[0] == '0');
    __atomic_store_n(&s_bq, 1, __ATOMIC_RELEASE);
    fprintf(stderr, "[biquad-native] PS3_NATIVE_BIQUAD: the voice filter 008f4300:0xC4 %s, 00907980:0x118 %s\n",
            s_bq_on[0] ? "native" : "lifted", s_bq_on[1] ? "native" : "lifted");
}
static void bq_stat(int k)
{
    const unsigned long long n = ++s_bq_calls[k];
    if (s_bq_stats && n % s_bq_stats == 0)
        fprintf(stderr, "[biquad-native] %s: %llu calls, %llu declined, %llu samples, %llu chunks of the sample lane redone in double\n",
                k ? "00907980:0x118" : "008f4300:0xC4", n, s_bq_decl[k], s_bq_iters[k], s_bq_dchunk[k]);
}

/* the local store: SPU words are big-endian there; a vector lane = the SPU word at a + 4 * lane */
static inline uint32_t bq_w(const spu_context* ctx, uint32_t a) { uint32_t v; memcpy(&v, &ctx->ls_store[a], 4); return __builtin_bswap32(v); }
static inline __m128i bq_bsw(void) { return _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12); }
static inline __m128i bq_lq(const spu_context* ctx, uint32_t a)
{
    return _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(const void*)&ctx->ls_store[a]), bq_bsw());
}
static inline void bq_stq(spu_context* ctx, uint32_t a, __m128i q)
{
    _mm_storeu_si128((__m128i*)(void*)&ctx->ls_store[a], _mm_shuffle_epi8(q, bq_bsw()));
}
static inline __m128i bq_gpr(const spu_context* ctx, int r) { return _mm_loadu_si128((const __m128i*)(const void*)ctx->gpr[r]._u8); }
static inline void bq_sgpr(spu_context* ctx, int r, __m128i v) { _mm_storeu_si128((__m128i*)(void*)ctx->gpr[r]._u8, v); }

/* The SPU's single precision on exact values held as doubles (see the head comment). */
#define BQ_SMAX 0x1.fffffep+128                 /* 0x7FFFFFFF: (2 - 2^-23) * 2^128 */
static inline __m256d bq_rnd(__m256d v)
{
    const __m256d t = _mm256_and_pd(v, _mm256_castsi256_pd(_mm256_set1_epi64x((long long)~0x1FFFFFFFull)));
    const __m256d tiny = _mm256_cmp_pd(_mm256_andnot_pd(_mm256_set1_pd(-0.0), v), _mm256_set1_pd(0x1p-126), _CMP_LT_OQ);
    return _mm256_andnot_pd(tiny, _mm256_min_pd(_mm256_max_pd(t, _mm256_set1_pd(-BQ_SMAX)), _mm256_set1_pd(BQ_SMAX)));
}
static inline __m128d bq_rnd1(__m128d v)
{
    const __m128d t = _mm_and_pd(v, _mm_castsi128_pd(_mm_set1_epi64x((long long)~0x1FFFFFFFull)));
    const __m128d tiny = _mm_cmplt_pd(_mm_andnot_pd(_mm_set1_pd(-0.0), v), _mm_set1_pd(0x1p-126));
    return _mm_andnot_pd(tiny, _mm_min_pd(_mm_max_pd(t, _mm_set1_pd(-BQ_SMAX)), _mm_set1_pd(BQ_SMAX)));
}
/* one SPU single -> its value (exponent 0 = +0); one rounded value -> its SPU bits */
static inline __m128d bq_wide1(uint32_t x)
{
    const uint64_t e = (x >> 23) & 0xFFu;
    const uint64_t u = (((uint64_t)(x >> 31) << 63) | ((e + 896u) << 52) | ((uint64_t)(x & 0x7FFFFFu) << 29)) & (0 - (uint64_t)(e != 0));
    return _mm_castsi128_pd(_mm_cvtsi64_si128((long long)u));
}
static inline uint32_t bq_narrow1(__m128d d)
{
    const uint64_t u = (uint64_t)_mm_cvtsi128_si64(_mm_castpd_si128(d));
    const uint32_t r = (uint32_t)((u >> 32) & 0x80000000u) | (uint32_t)((((u >> 52) & 0x7FFu) - 896u) << 23) | (uint32_t)((u >> 29) & 0x7FFFFFu);
    return u ? r : 0u;   /* a rounded value is +0 or inside the SPU's range */
}
static inline __m256d bq_c(const spu_context* ctx, int r) { return spu__xw_wide(bq_gpr(ctx, r)); }

static int bq_code_ok(const spu_context* ctx, uint32_t lo, const uint32_t* words, int n)
{
    if (ctx->code_base + lo + 4u * (uint32_t)n > SPU_LS_SIZE) return 0;
    for (int i = 0; i < n; i++)
        if (bq_w(ctx, ctx->code_base + lo + 4u * (uint32_t)i) != words[i]) return 0;
    return 1;
}
/* the loop's count: do { ...; p += 4; } while (bound > p) (unsigned), entered with bound > p; 0 = decline */
static uint32_t bq_count(uint32_t p, uint32_t bound)
{
    if ((p & 3) || bound <= p || bound > SPU_LS_SIZE) return 0;
    const uint32_t n = (bound - p + 3) >> 2;
    if (n < 2 || n > 65536 || p + 4u * n > SPU_LS_SIZE) return 0;   /* the block inside the LS, no wrap */
    return n;
}
static inline int bq_mxcsr_ok(void) { return (_mm_getcsr() & 0xE040u) == 0xE040u; }

/* the quadword lanes rotated so that lane P comes first (rotqby by 4P), doubles and words */
#define BQ_ROTD(Q, P) ((P) == 0 ? (Q) : _mm256_permute4x64_pd((Q), (P) == 1 ? 0x39 : (P) == 2 ? 0x4E : 0x93))
#define BQ_ROTW(Q, P) ((P) == 0 ? (Q) : _mm_shuffle_epi32((Q), (P) == 1 ? 0x39 : (P) == 2 ? 0x4E : 0x93))

/* ---- the two filters' common core ----
 * Uniform names: the history X1 = x(k-1), X2 = x(k-2), Y1 = y(k-1), Y2 = y(k-2); the coefficients C0..C4:
 *   kind 0 (008f4300): y = C4*Y1 + (C3*Y2 + (C1*X1 + C0*(x + X2)))        C0 = r18, C1 = r13, C3 = r7, C4 = r11
 *   kind 1 (00907980): y = C4*Y1 + (C3*Y2 + (C1*X1 + (C2*x + C0*X2)))     C0 = r17, C1 = r18, C2 = r20, C3 = r19, C4 = r16
 * in the SPU code's order of operations. Per chunk of BQ_CHUNK iterations:
 *   1. the sample lane in order, in single precision under the SPU threads' MXCSR (round toward zero, FTZ, DAZ: for
 *      ordinary values that mode is the SPU's arithmetic, as in the lean helpers' fast path), every result's magnitude
 *      collected; if one is not below FLT_MAX (an exponent-255 operand, an overflow) the chunk is redone exactly in
 *      double precision. The outputs, flushed (-0 -> +0, the SPU's zero; under FTZ nothing is denormal), go to yd
 *      (values) and yb (bits);
 *   2. the part of each iteration the recurrence does not feed, all four lanes in exact doubles: F = C1*X1 + C0*(x +
 *      X2), or C1*X1 + (C2*x + C0*X2), x the rotated quadword (step 1's outputs already in it): nothing carried from
 *      one iteration to the next but the history, so it runs at the machine's throughput;
 *   3. the recurrence, all four lanes in exact doubles: y = C4*Y1 + (C3*Y2 + F).
 * The finished quadwords are written back in step 2 (the next chunk's step 1 reads only the words above them). */
typedef struct {
    __m256d C[5], X1, X2, Y1, Y2;   /* four-lane values */
    __m128i Qb, Xb1, Xb2;           /* the current quadword's bits; the last two rotated quadwords' bits */
    __m256d Qd;                     /* the current quadword's values */
    uint32_t cb[5];                 /* the coefficients' sample-lane bits */
    uint32_t s[4];                  /* the sample lane's history bits: x1, x2, y1, y2 */
    uint32_t qa, p;                 /* the current quadword's address, the sample's word in it */
} bq_state;

static inline __m128 bq_f(uint32_t b) { return _mm_castsi128_ps(_mm_cvtsi32_si128((int)b)); }
static inline uint32_t bq_fb(__m128 f) { return (uint32_t)_mm_cvtsi128_si32(_mm_castps_si128(f)); }
static inline int bq_e255(uint32_t b) { return (b & 0x7F800000u) == 0x7F800000u; }
/* step 1 in single precision; 0 = an operand or a result outside the ordinary range (the chunk is then redone in
 * double): an operand with exponent 255 (Inf / NaN to the host: the coefficients and the history checked here, the
 * samples' exponents collected), or a result past FLT_MAX (under round toward zero it comes out as FLT_MAX with
 * MXCSR's sticky overflow flag set: the flags are cleared before the chunk and read after it, then put back as they
 * were plus the chunk's). With finite operands nothing else leaves the range: no Inf, no NaN, no invalid operation. */
static inline __attribute__((always_inline)) int bq_s1f(const spu_context* ctx, const int kind, uint32_t a, uint32_t c,
                                                        bq_state* S, double* yd, uint32_t* yb)
{
    if (bq_e255(S->cb[0]) || bq_e255(S->cb[1]) || bq_e255(S->cb[2]) || bq_e255(S->cb[3]) || bq_e255(S->cb[4]) ||
        bq_e255(S->s[0]) || bq_e255(S->s[1]) || bq_e255(S->s[2]) || bq_e255(S->s[3]))
        return 0;
    __m128 c0 = bq_f(S->cb[0]), c1 = bq_f(S->cb[1]), c2 = bq_f(S->cb[2]), c3 = bq_f(S->cb[3]), c4 = bq_f(S->cb[4]);
    __m128 x1 = bq_f(S->s[0]), x2 = bq_f(S->s[1]), y1 = bq_f(S->s[2]), y2 = bq_f(S->s[3]);
    const unsigned csr0 = _mm_getcsr();
    _mm_setcsr(csr0 & ~0x3Fu);
    /* every float op below takes one of these: none can be done before the flags are cleared. The ops are four-lane
     * with lanes 1-3 zero in every operand (movd), so they stay zero and raise no flag: no lane merges on the chain */
    __asm__ volatile("" : "+x"(c0), "+x"(c1), "+x"(c2), "+x"(c3), "+x"(c4), "+x"(x1), "+x"(x2), "+x"(y1), "+x"(y2));
    __m128i xe = _mm_setzero_si128();
    const __m128 z = _mm_setzero_ps();
    for (uint32_t i = 0; i < c; i++) {
        const __m128i xi = _mm_cvtsi32_si128((int)bq_w(ctx, a + 4u * i));
        const __m128 x = _mm_castsi128_ps(xi);
        xe = _mm_max_epu32(xe, _mm_and_si128(xi, _mm_set1_epi32(0x7F800000)));
        __m128 r;
        if (kind == 0) {
            r = _mm_mul_ps(c0, _mm_add_ps(x, x2));
        } else {
            r = _mm_fmadd_ps(c2, x, _mm_mul_ps(c0, x2));
        }
        r = _mm_fmadd_ps(c1, x1, r);
        r = _mm_fmadd_ps(c3, y2, r);
        const __m128 y = _mm_fmadd_ps(c4, y1, r);
        const __m128 yf = _mm_add_ps(y, z);   /* -0 + +0 = +0 (round toward zero), the SPU's zero; else y */
        yb[i] = bq_fb(yf);
        _mm_store_sd(&yd[i], _mm_cvtss_sd(_mm_setzero_pd(), yf));
        x2 = x1; x1 = x; y2 = y1; y1 = y;
    }
    /* every op above feeds y1 (each output feeds the next): all done before the flags are read */
    __asm__ volatile("" : "+x"(x1), "+x"(x2), "+x"(y1), "+x"(y2));
    const unsigned csr1 = _mm_getcsr();
    _mm_setcsr(csr0 | (csr1 & 0x3Fu));
    if ((csr1 & 0x9u) || (uint32_t)_mm_cvtsi128_si32(xe) == 0x7F800000u) return 0;   /* invalid, overflow; a sample at exponent 255 */
    S->s[0] = bq_fb(x1); S->s[1] = bq_fb(x2); S->s[2] = bq_fb(y1); S->s[3] = bq_fb(y2);
    return 1;
}
/* step 1 exactly, in double precision */
static inline __attribute__((always_inline)) void bq_s1d(const spu_context* ctx, const int kind, uint32_t a, uint32_t c,
                                                         bq_state* S, double* yd, uint32_t* yb)
{
    const __m128d c0 = bq_wide1(S->cb[0]), c1 = bq_wide1(S->cb[1]), c2 = bq_wide1(S->cb[2]), c3 = bq_wide1(S->cb[3]),
                  c4 = bq_wide1(S->cb[4]);
    __m128d x1 = bq_wide1(S->s[0]), x2 = bq_wide1(S->s[1]), y1 = bq_wide1(S->s[2]), y2 = bq_wide1(S->s[3]);
    uint32_t xb1 = S->s[0], xb2 = S->s[1], yb1 = S->s[2], yb2 = S->s[3];
    for (uint32_t i = 0; i < c; i++) {
        const uint32_t xb = bq_w(ctx, a + 4u * i);
        const __m128d x = bq_wide1(xb);
        __m128d r;
        if (kind == 0) {
            r = bq_rnd1(_mm_add_sd(x, x2));
            r = bq_rnd1(_mm_mul_sd(c0, r));
        } else {
            r = bq_rnd1(_mm_mul_sd(c0, x2));
            r = bq_rnd1(_mm_fmadd_sd(c2, x, r));
        }
        r = bq_rnd1(_mm_fmadd_sd(c1, x1, r));
        r = bq_rnd1(_mm_fmadd_sd(c3, y2, r));
        const __m128d y = bq_rnd1(_mm_fmadd_sd(c4, y1, r));
        _mm_store_sd(&yd[i], y);
        yb[i] = bq_narrow1(y);
        x2 = x1; x1 = x; y2 = y1; y1 = y;
        xb2 = xb1; xb1 = xb; yb2 = yb1; yb1 = yb[i];
    }
    S->s[0] = xb1; S->s[1] = xb2; S->s[2] = yb1; S->s[3] = yb2;
}
/* steps 2 and 3 for iterations k .. k+c-1 (m in all), in one loop: the recurrence's latency hides under step 2's work */
static inline __attribute__((always_inline)) void bq_s23(spu_context* ctx, const int kind, uint32_t k, uint32_t c, uint32_t m,
                                                         bq_state* S, const double* yd, const uint32_t* yb)
{
    const __m256d C0 = S->C[0], C1 = S->C[1], C2 = S->C[2], C3 = S->C[3], C4 = S->C[4];
    __m256d X1 = S->X1, X2 = S->X2, Y1 = S->Y1, Y2 = S->Y2, Qd = S->Qd;
    __m128i Qb = S->Qb, Xb1 = S->Xb1, Xb2 = S->Xb2;
    uint32_t p = S->p, qa = S->qa;
#define BQ_S2(P, I)                                                                                    \
        {                                                                                              \
            const __m256d X = BQ_ROTD(Qd, P);                                                          \
            const __m128i XB = BQ_ROTW(Qb, P);                                                         \
            __m256d r = kind == 0 ? bq_rnd(_mm256_mul_pd(C0, bq_rnd(_mm256_add_pd(X, X2))))            \
                                  : bq_rnd(_mm256_fmadd_pd(C2, X, bq_rnd(_mm256_mul_pd(C0, X2))));     \
            const __m256d F = bq_rnd(_mm256_fmadd_pd(C1, X1, r));                                      \
            const __m256d y = bq_rnd(_mm256_fmadd_pd(C4, Y1, bq_rnd(_mm256_fmadd_pd(C3, Y2, F))));     \
            X2 = X1; X1 = X; Xb2 = Xb1; Xb1 = XB; Y2 = Y1; Y1 = y;                                     \
            Qd = _mm256_blend_pd(Qd, _mm256_broadcast_sd(&yd[I]), 1 << (P));                           \
            Qb = _mm_insert_epi32(Qb, (int)yb[I], P);                                                  \
        }
    for (uint32_t i = 0; i < c;) {
        if (p == 0 && c - i >= 4) {   /* a whole quadword */
            BQ_S2(0, i) BQ_S2(1, i + 1) BQ_S2(2, i + 2) BQ_S2(3, i + 3)
            i += 4;
        } else {
            switch (p) {
            case 0: BQ_S2(0, i) break;
            case 1: BQ_S2(1, i) break;
            case 2: BQ_S2(2, i) break;
            default: BQ_S2(3, i) break;
            }
            i++;
            if (p != 3) { p++; continue; }
        }
        /* the quadword is done: written back as the SPU's stores leave it */
        bq_stq(ctx, qa, Qb);
        p = 0;
        if (k + i < m) { qa += 16; Qb = bq_lq(ctx, qa); Qd = spu__xw_wide(Qb); }
    }
#undef BQ_S2
    S->X1 = X1; S->X2 = X2; S->Qd = Qd; S->Qb = Qb; S->Xb1 = Xb1; S->Xb2 = Xb2; S->p = p; S->qa = qa;
    S->Y1 = Y1; S->Y2 = Y2;
}
/* iterations 0 .. m-1 of the loop at p0 (the block's words from p0 on); the finished part written back */
static inline __attribute__((always_inline)) void bq_run(spu_context* ctx, const int kind, uint32_t p0, uint32_t m, bq_state* S)
{
    double yd[BQ_CHUNK];
    uint32_t yb[BQ_CHUNK];
    S->qa = p0 & ~15u; S->p = (p0 >> 2) & 3u;
    S->Qb = bq_lq(ctx, S->qa);
    S->Qd = spu__xw_wide(S->Qb);
    for (uint32_t k = 0; k < m;) {
        const uint32_t c = m - k < BQ_CHUNK ? m - k : BQ_CHUNK;
        if (!bq_s1f(ctx, kind, p0 + 4u * k, c, S, yd, yb)) { s_bq_dchunk[kind]++; bq_s1d(ctx, kind, p0 + 4u * k, c, S, yd, yb); }
        bq_s23(ctx, kind, k, c, m, S, yd, yb);
        k += c;
    }
    if (S->p) bq_stq(ctx, S->qa, S->Qb);
}
static inline void bq_load(const spu_context* ctx, bq_state* S, const int* cr, int x1, int x2, int y1, int y2)
{
    for (int i = 0; i < 5; i++) {
        S->C[i] = cr[i] >= 0 ? bq_c(ctx, cr[i]) : _mm256_setzero_pd();
        S->cb[i] = cr[i] >= 0 ? ctx->gpr[cr[i]]._u32[0] : 0u;
    }
    S->X1 = bq_c(ctx, x1); S->X2 = bq_c(ctx, x2); S->Y1 = bq_c(ctx, y1); S->Y2 = bq_c(ctx, y2);
    S->Xb1 = bq_gpr(ctx, x1); S->Xb2 = bq_gpr(ctx, x2);
    S->s[0] = ctx->gpr[x1]._u32[0]; S->s[1] = ctx->gpr[x2]._u32[0]; S->s[2] = ctx->gpr[y1]._u32[0]; S->s[3] = ctx->gpr[y2]._u32[0];
}

/* ---- relocmod_008f4300:0xC4 ---- */
static void bq4300_exact(spu_context* ctx)
{
#include "audio_biquad_tr_4300_c4.inc"
}
static int bq_4300(spu_context* ctx)
{
    if (__builtin_expect(__atomic_load_n(&s_bq, __ATOMIC_ACQUIRE) < 0, 0)) bq_init();
    if (!s_bq_on[0]) return 0;
    static const uint32_t words[19] = { 0x34000726u, 0x3EC00720u, 0x3B839323u, 0x588291A5u, 0x3FE0078Au, 0x58C94924u, 0x00200000u,
                                        0xE443C6A4u, 0x3FE0118Fu, 0xE42243A2u, 0x3FE00409u, 0xE3E205A1u, 0x00200000u, 0x04000F88u,
                                        0xB3A98FA0u, 0x2400071Du, 0x1C01070Eu, 0x5803889Cu, 0x217FF71Cu };   /* 0xC4..0x10C */
    static const int cr[5] = { 18, 13, -1, 7, 11 };
    bq_stat(0);
    const uint32_t p0 = ctx->gpr[14]._u32[0];
    const uint32_t n = bq_count(p0, ctx->gpr[17]._u32[0]);
    if (!n || !bq_mxcsr_ok() || !bq_code_ok(ctx, 0xC4, words, 19)) { s_bq_decl[0]++; return 0; }
    s_bq_iters[0] += n;
    const uint32_t m = n - 1;   /* iterations here; the last one below, exactly */
    bq_state S;
    bq_load(ctx, &S, cr, 15, 10, 8, 9);
    const __m128i y1i = bq_gpr(ctx, 8);
    bq_run(ctx, 0, p0, m, &S);
    /* the registers before iteration m, as the lifted loop leaves them; then iteration m exactly */
    bq_sgpr(ctx, 14, _mm_add_epi32(bq_gpr(ctx, 14), _mm_set1_epi32((int)(4u * m))));
    bq_sgpr(ctx, 15, S.Xb1);
    bq_sgpr(ctx, 10, S.Xb2);
    bq_sgpr(ctx, 8, spu__xw_narrow(S.Y1));
    bq_sgpr(ctx, 9, m >= 2 ? spu__xw_narrow(S.Y2) : y1i);
    bq4300_exact(ctx);
    return 1;
}

/* ---- relocmod_00907980:0x118 ---- */
static void bq7980_exact_108(spu_context* ctx)
{
#include "audio_biquad_tr_7980_108.inc"
}
static void bq7980_exact_118(spu_context* ctx)
{
#include "audio_biquad_tr_7980_118.inc"
}
static int bq_7980(spu_context* ctx)
{
    if (__builtin_expect(__atomic_load_n(&s_bq, __ATOMIC_ACQUIRE) < 0, 0)) bq_init();
    if (!s_bq_on[1]) return 0;
    static const uint32_t words[20] = { 0x0400030Cu, 0x127FFF92u, 0x0400018Bu, 0x00200000u, 0x58C3C8AFu, 0x34000430u, 0x0400060Fu,
                                        0x3EC0042Bu, 0x3B821806u, 0xE5C18A2Fu, 0xE5A3092Eu, 0x00200000u, 0xE58389ADu, 0x3FE0058Eu,
                                        0xE062C82Cu, 0xB52C01ABu, 0x24000429u, 0x1C010408u, 0x580204A8u, 0x217FF6A8u };   /* 0x108..0x154 */
    static const int cr[5] = { 17, 18, 20, 19, 16 };
    bq_stat(1);
    const uint32_t p0 = ctx->gpr[8]._u32[0];
    const uint32_t n = bq_count(p0, ctx->gpr[9]._u32[0]);
    if (!n || !bq_mxcsr_ok() || !bq_code_ok(ctx, 0x108, words, 20)) { s_bq_decl[1]++; return 0; }
    s_bq_iters[1] += n;
    const uint32_t m = n - 1;
    bq_state S;
    bq_load(ctx, &S, cr, 12, 15, 11, 14);
    const __m128i y1i = bq_gpr(ctx, 11);
    bq_run(ctx, 1, p0, m, &S);
    /* the registers at 0x108 before iteration m (r6 = x1, r3 = y1, r15 = x2, r14 = y2); then iteration m exactly */
    bq_sgpr(ctx, 8, _mm_add_epi32(bq_gpr(ctx, 8), _mm_set1_epi32((int)(4u * m))));
    bq_sgpr(ctx, 6, S.Xb1);
    bq_sgpr(ctx, 15, S.Xb2);
    bq_sgpr(ctx, 3, spu__xw_narrow(S.Y1));
    bq_sgpr(ctx, 14, m >= 2 ? spu__xw_narrow(S.Y2) : y1i);
    bq7980_exact_108(ctx);
    bq7980_exact_118(ctx);
    return 1;
}

__attribute__((constructor)) static void bq_register(void)
{
    spu_native_register_ex(BQ_ANY_IMAGE, 0xC4u, bq_4300, BQ_NCK_REGION, "voice biquad relocmod_008f4300:0xC4");
    spu_native_register_ex(BQ_ANY_IMAGE, 0x118u, bq_7980, BQ_NCK_REGION, "voice biquad relocmod_00907980:0x118");
}
