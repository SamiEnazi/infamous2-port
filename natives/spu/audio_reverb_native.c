/* inFAMOUS 2: the title's audio writer (Wwise on the second SPURS instance's SPU, host thread ps3-spu2), its
 * reverb-like bus effect relocmod_0090ce80:0x16D8 -- the two hot loops natively (agent se1, 2026-11-30;
 * docs/AUDIO_TIMING.md section 9).
 *
 * 0x16D8 is ~3000 SPU instructions (a state machine around the delay lines, ~14 DMA commands, 7 sub-calls). Its
 * time in the writer's profile (the player's explosion scene, 13 % of the writer) is two loops:
 *   - 0x2AF8..0x2D94 (59 % of the function): four delay lines a pass, four samples an iteration. Unaligned 16-byte
 *     reads of the four lines, a 4x4 transpose, a one-pole filter per line (y = r87 * x - r88 * y_prev, four steps),
 *     the transpose back, a Householder-like mix (the sum times r98 added to each line, rotated one line on), the
 *     input buffer Y (r39) added into the lines, and the output tap (C + A - B - D) added into the buffer X (r37);
 *     the lines are written back in place and four position words (at r80/r83/r82/r81 + 8) advance by 4.
 *   - 0x22C0..0x2334 (16 %): a block-delay allpass, one sample an iteration: s0, s1 = the state pair n (r18, 8 bytes a
 *     sample), x = the sample n (r20, in place); the pair becomes (x, y) and the sample y = (x - s1) * c + s0
 *     (c = the word at r19 + 12).
 * Each is a REGION native (natives.txt `T@H:C`, spu_lifter.py): the lift calls spu_native_entry on the edge into
 * the loop and, when the native returns 1, goes on at the loop's exit C with the context exactly as the lifted loop
 * leaves it.
 *
 * Exactness. The loops' data lanes are run natively in the SPU threads' float mode (round toward zero, flush to zero,
 * denormals are zero: MXCSR while SPU code runs), each operation the lean form's fast path (spu_helpers.h
 * spu__xrz_*: the host op, the exponent-0 flush) with its range verdict collected: an iteration whose results leave
 * the ordinary range (|x| at FLT_MAX or beyond, an exponent-255 operand) is not stored, and that iteration and the
 * rest run in the exact form. The LAST iteration always runs in the exact form: the lift's own statements for the
 * loop body (spu_lifter.py's text for each instruction, tools: work/bench/se1/gen_tr.py), on the context's registers,
 * so every register the loop writes (the lanes the SPU code does not use included) ends as the lifted loop leaves it.
 * The native declines (nothing written, the lifted loop runs) unless: the code words at the loop match this game's
 * (the relocatable image's id depends on the lift's order: the native is registered for any image and checks its
 * own code), the shuffle patterns and the all-ones mask are the ones the loop's data movement assumes, the count is
 * 2..65536, and every buffer the loop reads or writes lies inside the local store without wrapping and no two
 * overlap (then the loop's order of reads and writes does not matter).
 * Checked with PS3_SPU_NATIVE_CHECK (runtime/spu/spu_channels.c): every register, the whole local store, the MFC
 * fields and the DMA log compared with the lifted loop's, live.
 *
 * PS3_NATIVE_REVERB (default 1; 0 = the lifted loops, as before). PS3_NATIVE_REVERB_FDN=0 / _AP=0: one loop each.
 * PS3_NATIVE_REVERB_STATS=<n>: a line every n calls (default 0: none). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <immintrin.h>

#include "spu_context.h"
#include "spu_helpers.h"

int spu_native_register_ex(int image_id, uint32_t addr, int (*fn)(spu_context*), uint32_t ck_flags, const char* name);
#define RV_ANY_IMAGE (-1)
#define RV_NCK_REGION 1u

static int s_fdn = -1, s_ap = -1;
static unsigned long long s_stats, s_calls[2], s_decl[2], s_iters[2], s_fast[2], s_bail[2];

static void rv_init(void)
{
    const char* e = getenv("PS3_NATIVE_REVERB");
    const int on = !(e && e[0] == '0');
    const char* f = getenv("PS3_NATIVE_REVERB_FDN");
    const char* a = getenv("PS3_NATIVE_REVERB_AP");
    const char* st = getenv("PS3_NATIVE_REVERB_STATS");
    s_stats = st ? strtoull(st, NULL, 10) : 0;
    __atomic_store_n(&s_ap, on && !(a && a[0] == '0'), __ATOMIC_RELAXED);
    __atomic_store_n(&s_fdn, on && !(f && f[0] == '0'), __ATOMIC_RELEASE);
    fprintf(stderr, "[reverb-native] PS3_NATIVE_REVERB: the reverb's FDN loop (0090ce80:0x2AF8) %s, its allpass loop (0x22C0) %s\n",
            s_fdn ? "native" : "lifted", s_ap ? "native" : "lifted");
}
static void rv_stat(int k)
{
    const unsigned long long n = ++s_calls[k];
    if (s_stats && n % s_stats == 0)
        fprintf(stderr, "[reverb-native] %s: %llu calls, %llu declined, %llu iterations (%llu fast), %llu fast runs stopped by the range\n",
                k ? "allpass 0x22C0" : "FDN 0x2AF8", n, s_decl[k], s_iters[k], s_fast[k], s_bail[k]);
}

/* the local store: SPU words are big-endian there; a vector lane = the SPU word at a + 4 * lane */
static inline uint32_t rv_w(const spu_context* ctx, uint32_t a) { uint32_t v; memcpy(&v, &ctx->ls_store[a], 4); return __builtin_bswap32(v); }
static inline void rv_ww(spu_context* ctx, uint32_t a, uint32_t v) { v = __builtin_bswap32(v); memcpy(&ctx->ls_store[a], &v, 4); }
static inline __m128i rv_bsw(void) { return _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12); }
static inline __m128 rv_ld(const spu_context* ctx, uint32_t a)
{
    return _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(const void*)&ctx->ls_store[a]), rv_bsw()));
}
static inline void rv_st(spu_context* ctx, uint32_t a, __m128 v)
{
    _mm_storeu_si128((__m128i*)(void*)&ctx->ls_store[a], _mm_shuffle_epi8(_mm_castps_si128(v), rv_bsw()));
}
static inline __m128i rv_gpr(const spu_context* ctx, int r) { return _mm_loadu_si128((const __m128i*)(const void*)ctx->gpr[r]._u8); }
static inline void rv_sgpr(spu_context* ctx, int r, __m128i v) { _mm_storeu_si128((__m128i*)(void*)ctx->gpr[r]._u8, v); }

/* The lean ops' fast path (spu_helpers.h spu__xrz_fa / _fm / _fma under the SPU MXCSR): the host op, |raw result|
 * collected for the range verdict (spu__xrz_out's test: below 0x7F7FFFFF in every lane), and the exponent-0 flush --
 * here only on the values that are stored (rv_fl): under FTZ a result is never denormal, so the flush only turns -0
 * into +0, and the sign of a zero operand changes no nonzero result of fa / fs / fm / fma (x + -0 = x, -0 * y is a
 * zero, a * b + -0 = a * b): an unflushed zero can only make another zero, which the flush at the store makes +0. */
static inline __m128 rv_out(__m128 r, __m128i* acc)
{
    *acc = _mm_max_epu32(*acc, _mm_and_si128(_mm_castps_si128(r), _mm_set1_epi32(0x7FFFFFFF)));
    return r;
}
static inline __m128 rv_fl(__m128 r) { return _mm_castsi128_ps(spu__xflush(_mm_castps_si128(r))); }
static inline __m128 rv_fa(__m128 a, __m128 b, __m128i* acc) { __asm__("" : "+x"(a)); return rv_out(_mm_add_ps(a, b), acc); }
static inline __m128 rv_fs(__m128 a, __m128 b, __m128i* acc)
{
    __asm__("" : "+x"(a));
    return rv_out(_mm_add_ps(a, _mm_xor_ps(b, _mm_castsi128_ps(_mm_set1_epi32((int)0x80000000u)))), acc);
}
static inline __m128 rv_fm(__m128 a, __m128 b, __m128i* acc) { __asm__("" : "+x"(a)); return rv_out(_mm_mul_ps(a, b), acc); }
static inline __m128 rv_fms(__m128 a, __m128 b, __m128 c, __m128i* acc)
{
    __asm__("" : "+x"(a));
    return rv_out(_mm_fmadd_ps(a, b, _mm_xor_ps(c, _mm_castsi128_ps(_mm_set1_epi32((int)0x80000000u)))), acc);
}
static inline int rv_ok(__m128i acc) { return _mm_testz_si128(_mm_cmpgt_epi32(acc, _mm_set1_epi32(0x7F7FFFFE)), _mm_set1_epi32(-1)); }
static inline __m256 rv_out8(__m256 r, __m256i* acc)
{
    *acc = _mm256_max_epu32(*acc, _mm256_and_si256(_mm256_castps_si256(r), _mm256_set1_epi32(0x7FFFFFFF)));
    return r;
}
static inline __m256 rv_fl8(__m256 r)
{
    const __m256i x = _mm256_castps_si256(r);
    return _mm256_castsi256_ps(_mm256_andnot_si256(_mm256_cmpeq_epi32(_mm256_and_si256(x, _mm256_set1_epi32(0x7F800000)),
                                                                      _mm256_setzero_si256()), x));
}

/* the code words this game's loop holds (LS = code_base + offset) */
static int rv_code_ok(const spu_context* ctx, const uint32_t* offs, const uint32_t* words, int n)
{
    for (int i = 0; i < n; i++) {
        const uint32_t a = ctx->code_base + offs[i];
        if (a + 4 > SPU_LS_SIZE || rv_w(ctx, a) != words[i]) return 0;
    }
    return 1;
}
typedef struct { uint32_t lo, hi; } rv_rng;
/* every range inside the local store and no two overlapping */
static int rv_disjoint(const rv_rng* r, int n)
{
    for (int i = 0; i < n; i++) {
        if (r[i].hi > SPU_LS_SIZE || r[i].lo >= r[i].hi) return 0;
        for (int j = 0; j < i; j++)
            if (r[i].lo < r[j].hi && r[j].lo < r[i].hi) return 0;
    }
    return 1;
}

/* ---- 0x2AF8: the FDN loop ---- */
static void fdn_exact_2ae8(spu_context* ctx)
{
#include "audio_reverb_tr_2ae8.inc"
}
static void fdn_exact_2af8(spu_context* ctx)
{
#include "audio_reverb_tr_2af8.inc"
}
static int fdn_2af8(spu_context* ctx)
{
    if (__builtin_expect(__atomic_load_n(&s_fdn, __ATOMIC_ACQUIRE) < 0, 0)) rv_init();
    if (!s_fdn) return 0;
    static const uint32_t offs[6] = { 0x2AE8, 0x2AF8, 0x2AFC, 0x2C74, 0x2D90, 0x2D94 };
    static const uint32_t words[6] = { 0x1C02282Au, 0x1403D19Bu, 0x340051BEu, 0x58812303u, 0x288928BCu, 0x207FAABBu };
    static const uint32_t pat[4][4] = {
        { 0x00010203u, 0x04050607u, 0x10111213u, 0x14151617u },   /* r89: a0 a1 b0 b1 */
        { 0x08090A0Bu, 0x0C0D0E0Fu, 0x18191A1Bu, 0x1C1D1E1Fu },   /* r90: a2 a3 b2 b3 */
        { 0x00010203u, 0x08090A0Bu, 0x10111213u, 0x18191A1Bu },   /* r91: a0 a2 b0 b2 */
        { 0x04050607u, 0x0C0D0E0Fu, 0x14151617u, 0x1C1D1E1Fu } }; /* r92: a1 a3 b1 b3 */
    rv_stat(0);
    const uint32_t n = ctx->gpr[45]._u32[0] - ctx->gpr[44]._u32[0];   /* r44 += 1 until r44 == r45 */
    const uint32_t pa = ctx->gpr[35]._u32[0], pb = ctx->gpr[34]._u32[0], pc = ctx->gpr[33]._u32[0], pd = ctx->gpr[32]._u32[0];
    const uint32_t px = ctx->gpr[37]._u32[0], py = ctx->gpr[39]._u32[0];
    const uint32_t f80 = ctx->gpr[80]._u32[0] + 8, f83 = ctx->gpr[83]._u32[0] + 8, f82 = ctx->gpr[82]._u32[0] + 8, f81 = ctx->gpr[81]._u32[0] + 8;
    int ok = n >= 2 && n <= 65536 && rv_code_ok(ctx, offs, words, 6) &&
             !memcmp(ctx->gpr[89]._u32, pat[0], 16) && !memcmp(ctx->gpr[90]._u32, pat[1], 16) &&
             !memcmp(ctx->gpr[91]._u32, pat[2], 16) && !memcmp(ctx->gpr[92]._u32, pat[3], 16) &&
             ctx->gpr[85]._u32[0] == ~0u && ctx->gpr[85]._u32[1] == ~0u && ctx->gpr[85]._u32[2] == ~0u && ctx->gpr[85]._u32[3] == ~0u &&
             !((f80 | f83 | f82 | f81) & 3);
    if (ok) {
        const uint32_t len = 16u * n;
        const rv_rng r[10] = { { pa, pa + len }, { pb, pb + len }, { pc, pc + len }, { pd, pd + len }, { px, px + len },
                               { py, py + len }, { f80, f80 + 4 }, { f83, f83 + 4 }, { f82, f82 + 4 }, { f81, f81 + 4 } };
        ok = pa < SPU_LS_SIZE && pb < SPU_LS_SIZE && pc < SPU_LS_SIZE && pd < SPU_LS_SIZE && px < SPU_LS_SIZE && py < SPU_LS_SIZE &&
             rv_disjoint(r, 10);
    }
    if (!ok) { s_decl[0]++; return 0; }
    s_iters[0] += n;

    const __m128 k87 = _mm_castsi128_ps(rv_gpr(ctx, 87)), k88 = _mm_castsi128_ps(rv_gpr(ctx, 88)), k98 = _mm_castsi128_ps(rv_gpr(ctx, 98));
    __m128 st = _mm_castsi128_ps(rv_gpr(ctx, 86));
    uint32_t k = 0;
    for (; k + 1 < n; k++) {      /* iterations 0 .. n-2; the last one below, exactly */
        const uint32_t o = 16u * k;
        __m128i acc = _mm_setzero_si128();
        const __m128 A = rv_ld(ctx, pa + o), B = rv_ld(ctx, pb + o), C = rv_ld(ctx, pc + o), D = rv_ld(ctx, pd + o);
        const __m128 X = rv_ld(ctx, px + o), Y = rv_ld(ctx, py + o);
        /* sample-major: s_j = (A_j, B_j, C_j, D_j) */
        const __m128 t0 = _mm_unpacklo_ps(A, B), t1 = _mm_unpacklo_ps(C, D), t2 = _mm_unpackhi_ps(A, B), t3 = _mm_unpackhi_ps(C, D);
        const __m128 s0 = _mm_movelh_ps(t0, t1), s1 = _mm_movehl_ps(t1, t0), s2 = _mm_movelh_ps(t2, t3), s3 = _mm_movehl_ps(t3, t2);
        const __m128 y0 = rv_fms(k87, s0, rv_fm(k88, st, &acc), &acc);
        const __m128 y1 = rv_fms(k87, s1, rv_fm(k88, y0, &acc), &acc);
        const __m128 y2 = rv_fms(k87, s2, rv_fm(k88, y1, &acc), &acc);
        const __m128 y3 = rv_fms(k87, s3, rv_fm(k88, y2, &acc), &acc);
        /* line-major: LA = (y0_A, y1_A, y2_A, y3_A) ... */
        const __m128 u0 = _mm_unpacklo_ps(y0, y1), u1 = _mm_unpacklo_ps(y2, y3), u2 = _mm_unpackhi_ps(y0, y1), u3 = _mm_unpackhi_ps(y2, y3);
        const __m128 LA = _mm_movelh_ps(u0, u1), LB = _mm_movehl_ps(u1, u0), LC = _mm_movelh_ps(u2, u3), LD = _mm_movehl_ps(u3, u2);
        const __m128 r3 = rv_fa(LA, LB, &acc), r26 = rv_fs(LA, LB, &acc);
        const __m128 r29 = rv_fa(LC, r3, &acc), r2 = rv_fa(LC, r26, &acc);
        const __m128 r8 = rv_fa(LD, r29, &acc), r9 = rv_fs(r2, LD, &acc);
        const __m128 g = rv_fm(r8, k98, &acc);
        const __m128 outx = rv_fa(r9, X, &acc);
        const __m128 na = rv_fa(rv_fa(LB, g, &acc), Y, &acc);     /* line A <- B + g + Y */
        const __m128 nb = rv_fa(rv_fa(LC, g, &acc), Y, &acc);     /* line B <- C + g + Y */
        const __m128 nc = rv_fa(rv_fa(LD, g, &acc), Y, &acc);     /* line C <- D + g + Y */
        const __m128 nd = rv_fa(rv_fa(LA, g, &acc), Y, &acc);     /* line D <- A + g + Y */
        if (__builtin_expect(!rv_ok(acc), 0)) { s_bail[0]++; break; }   /* nothing of iteration k stored */
        rv_st(ctx, px + o, rv_fl(outx));
        rv_st(ctx, pa + o, rv_fl(na)); rv_st(ctx, pb + o, rv_fl(nb)); rv_st(ctx, pc + o, rv_fl(nc)); rv_st(ctx, pd + o, rv_fl(nd));
        st = y3;
    }
    s_fast[0] += k;
    if (k) {   /* the state at 0x2AE8 after k iterations */
        const __m128i d16 = _mm_set1_epi32((int)(16u * k));
        rv_sgpr(ctx, 35, _mm_add_epi32(rv_gpr(ctx, 35), d16)); rv_sgpr(ctx, 34, _mm_add_epi32(rv_gpr(ctx, 34), d16));
        rv_sgpr(ctx, 33, _mm_add_epi32(rv_gpr(ctx, 33), d16)); rv_sgpr(ctx, 32, _mm_add_epi32(rv_gpr(ctx, 32), d16));
        rv_sgpr(ctx, 37, _mm_add_epi32(rv_gpr(ctx, 37), d16)); rv_sgpr(ctx, 39, _mm_add_epi32(rv_gpr(ctx, 39), d16));
        rv_sgpr(ctx, 44, _mm_add_epi32(rv_gpr(ctx, 44), _mm_set1_epi32((int)k)));
        rv_sgpr(ctx, 86, _mm_castps_si128(rv_fl(st)));
        rv_sgpr(ctx, 36, _mm_set1_epi32(8));                                 /* il $r36, 8 */
        rv_ww(ctx, f80, ctx->gpr[38]._u32[0] + 4u * k);                      /* iteration 0 wrote r38 + 4, each next +4 */
        rv_ww(ctx, f83, rv_w(ctx, f83) + 4u * k);
        rv_ww(ctx, f82, rv_w(ctx, f82) + 4u * k);
        rv_ww(ctx, f81, rv_w(ctx, f81) + 4u * k);
    }
    /* the rest exactly, as the lifted loop: iteration k entered at 0x2AF8 when it is the first, else at 0x2AE8 */
    if (!k) fdn_exact_2af8(ctx);
    else { fdn_exact_2ae8(ctx); fdn_exact_2af8(ctx); }   /* (r59 is only set by an iteration: at least one here) */
    while (ctx->gpr[59]._u32[0] == 0) { fdn_exact_2ae8(ctx); fdn_exact_2af8(ctx); }
    return 1;
}

/* ---- 0x22C0: the allpass loop ---- */
static void ap_exact_22c0(spu_context* ctx)
{
#include "audio_reverb_tr_22c0.inc"
}
static int ap_22c0(spu_context* ctx)
{
    if (__builtin_expect(__atomic_load_n(&s_fdn, __ATOMIC_ACQUIRE) < 0, 0)) rv_init();
    if (!s_ap) return 0;
    static const uint32_t offs[5] = { 0x22C0, 0x22C4, 0x2310, 0x2330, 0x2334 };
    static const uint32_t words[5] = { 0x40800232u, 0x34000A3Eu, 0xE60E1B37u, 0x1C010A14u, 0x207FF1ADu };
    rv_stat(1);
    const uint32_t n = ctx->gpr[101]._u32[0] - ctx->gpr[14]._u32[0];    /* r14 += 1 until r14 == r101 */
    const uint32_t ps = ctx->gpr[18]._u32[0], px = ctx->gpr[20]._u32[0], pcf = ctx->gpr[19]._u32[0] + 12;
    int ok = n >= 2 && n <= 65536 && rv_code_ok(ctx, offs, words, 5) && !((ps | px | pcf) & 3) &&
             ps < SPU_LS_SIZE && px < SPU_LS_SIZE && pcf < SPU_LS_SIZE;
    if (ok) {
        const rv_rng r[3] = { { ps, ps + 8u * n }, { px, px + 4u * n }, { pcf, pcf + 4 } };
        ok = rv_disjoint(r, 3);
    }
    if (!ok) { s_decl[1]++; return 0; }
    s_iters[1] += n;
    const uint32_t cw = rv_w(ctx, pcf);
    const __m256 c = _mm256_castsi256_ps(_mm256_set1_epi32((int)cw));
    const __m256i bs = _mm256_broadcastsi128_si256(rv_bsw());
    const __m256 sgn = _mm256_castsi256_ps(_mm256_set1_epi32((int)0x80000000u));
    uint32_t k = 0;
    for (; k + 8 < n; k += 8) {   /* samples k .. k+7 while at least one is left for the exact last iteration */
        __m256i acc = _mm256_setzero_si256();
        uint8_t* xs = &ctx->ls_store[px + 4u * k];
        uint8_t* ss = &ctx->ls_store[ps + 8u * k];
        const __m256 x = _mm256_castsi256_ps(_mm256_shuffle_epi8(_mm256_loadu_si256((const __m256i*)(void*)xs), bs));
        const __m256i q0 = _mm256_shuffle_epi8(_mm256_loadu_si256((const __m256i*)(void*)ss), bs);          /* pairs 0..3 */
        const __m256i q1 = _mm256_shuffle_epi8(_mm256_loadu_si256((const __m256i*)(void*)(ss + 32)), bs);   /* pairs 4..7 */
        /* s0 = the even words, s1 = the odd ones, in sample order */
        const __m256i ix = _mm256_setr_epi32(0, 2, 4, 6, 1, 3, 5, 7);
        const __m256i e0 = _mm256_permutevar8x32_epi32(q0, ix), e1 = _mm256_permutevar8x32_epi32(q1, ix);
        const __m256 s0 = _mm256_castsi256_ps(_mm256_permute2x128_si256(e0, e1, 0x20));
        const __m256 s1 = _mm256_castsi256_ps(_mm256_permute2x128_si256(e0, e1, 0x31));
        __m256 xa = x;
        __asm__("" : "+x"(xa));
        const __m256 t = rv_out8(_mm256_add_ps(xa, _mm256_xor_ps(s1, sgn)), &acc);       /* fs t, x, s1 */
        __m256 ta = t;
        __asm__("" : "+x"(ta));
        const __m256 y = rv_fl8(rv_out8(_mm256_fmadd_ps(ta, c, s0), &acc));               /* fma y, t, c, s0 */
        if (__builtin_expect(!_mm256_testz_si256(_mm256_cmpgt_epi32(acc, _mm256_set1_epi32(0x7F7FFFFE)), _mm256_set1_epi32(-1)), 0)) {
            s_bail[1]++; break;
        }
        /* the pairs become (x, y); the samples y */
        const __m256i lo = _mm256_unpacklo_epi32(_mm256_castps_si256(x), _mm256_castps_si256(y));   /* (x0 y0 x1 y1 | x4 y4 x5 y5) */
        const __m256i hi = _mm256_unpackhi_epi32(_mm256_castps_si256(x), _mm256_castps_si256(y));   /* (x2 y2 x3 y3 | x6 y6 x7 y7) */
        const __m256i p0 = _mm256_permute2x128_si256(lo, hi, 0x20), p1 = _mm256_permute2x128_si256(lo, hi, 0x31);
        _mm256_storeu_si256((__m256i*)(void*)ss, _mm256_shuffle_epi8(p0, bs));
        _mm256_storeu_si256((__m256i*)(void*)(ss + 32), _mm256_shuffle_epi8(p1, bs));
        _mm256_storeu_si256((__m256i*)(void*)xs, _mm256_shuffle_epi8(_mm256_castps_si256(y), bs));
    }
    s_fast[1] += k;
    if (k) {   /* the state at 0x22C0 after k iterations */
        rv_sgpr(ctx, 14, _mm_add_epi32(rv_gpr(ctx, 14), _mm_set1_epi32((int)k)));
        rv_sgpr(ctx, 18, _mm_add_epi32(rv_gpr(ctx, 18), _mm_set1_epi32((int)(8u * k))));
        rv_sgpr(ctx, 20, _mm_add_epi32(rv_gpr(ctx, 20), _mm_set1_epi32((int)(4u * k))));
    }
    do ap_exact_22c0(ctx); while (ctx->gpr[45]._u32[0] == 0);   /* the rest exactly, as the lifted loop */
    return 1;
}

__attribute__((constructor)) static void rv_register(void)
{
    spu_native_register_ex(RV_ANY_IMAGE, 0x2AF8u, fdn_2af8, RV_NCK_REGION, "reverb FDN loop relocmod_0090ce80:0x2AF8");
    spu_native_register_ex(RV_ANY_IMAGE, 0x22C0u, ap_22c0, RV_NCK_REGION, "reverb allpass loop relocmod_0090ce80:0x22C0");
}
