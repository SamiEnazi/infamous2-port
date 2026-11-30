/* inFAMOUS 2: the title's audio writer (Wwise on the second SPURS instance's SPU, host thread ps3-spu2) -- loops of
 * its voice decoder relocmod_008f7300 natively (agent se2, 2026-11-30; docs/AUDIO_TIMING.md section 10).
 *
 * 0x2568..0x25CC (in 0x2320's stage): the dequantisation, one sample an SPU iteration, in place:
 *     r11 += r12; if (r11 >= r15) { r11 -= r15; r16 += r13; } else r16 += r18;     (signed: a Bresenham-like walk)
 *     x = the word at r8 (an integer); y = csflt(x, 155) * the word at r20 + 4 * r16; the word at r8 = y; r8 += 4
 *     r17 += 1, while r19 > r17 (signed)
 * The integer walk is four independent lanes (cgt / selb per lane): run here in four lanes, exactly. The sample is
 * the preferred slot; the other lanes of the conversion and the product are the quadwords' other words, recomputed
 * by every iteration from the loads, so the last iteration (in the lift's own statements, audio_decode_tr_2568.inc,
 * from work/bench/se2/gen_tr2.py) leaves them as the lifted loop does. The sample itself: the conversion under the SPU
 * threads' MXCSR (round toward zero) is the SPU's (spu__xi_csflt, scale 0), and the product in single precision is
 * the SPU's fm when the table word's exponent is not 255 and the product stays below FLT_MAX in magnitude (checked
 * per sample: an iteration that fails it is not stored, and it and the rest run in the lift's statements); a zero
 * product is stored as +0 (the SPU's zero; FTZ / DAZ as the SPU for the rest). The words are read and written in
 * the SPU's order (the sample, the table word, then the sample's word written), so a table that overlaps the block
 * reads what the SPU loop would.
 * Declines (the lifted loop runs) unless: MXCSR is the SPU threads', the code words match this game's (any image:
 * the native checks its own code), r8 and r20 are word-aligned, the count is 2..65536 and the block lies inside the
 * local store without wrapping.
 *
 * The inverse transform's twiddle loops (in 0x3650's stage), one complex value an SPU iteration, in place:
 *   0x36C0..0x372C: (re, im) at r14 / r14 + 8, (c, s) at r15 / r15 + 4:  re' = re*c + im*s, im' = im*c - re*s;
 *                   r14 -= 16, r15 += r37, while r14 >= r22 (unsigned)
 *   0x3738..0x37A4: the same pointers: re' = re*s + im*c, im' = im*s - re*c; r15 += r56, while r14 >= r32
 *   0x37C8..0x3894: a pair from both ends, A at r19 (up 16) and B at r18 (down 16), (c1, s1) at r21, (c2, s2) at r20
 *                   (both += r37): B' = (A.im*s1 - A.re*c1, A.re*s1 + A.im*c1), A' = (B.im*c2 - B.re*s2,
 *                   B.re*c2 + B.im*s2), B' stored first; while r18 >= r22
 * Each product / fused sum in single precision under the SPU threads' MXCSR is the SPU's when it stays below FLT_MAX
 * in magnitude (an exponent-255 operand gives Inf / NaN, which fails the same test): every result of an iteration is
 * tested before any of its stores; an iteration that fails is not stored, and it and the rest run in the lift's
 * statements (audio_decode_tr_36c0 / 3738 / 37c8.inc), as does always the last one. The other lanes of the products
 * are the loaded quadwords' other words, recomputed by every iteration: the last iteration leaves them as the lifted
 * loop does. The words are read and written in the SPU's order (0x37C8 reads (c2, s2) after B's stores: an iteration
 * whose (c2, s2) is one of B's words runs exactly).
 *
 * The transform's radix-2 passes (in 0x3650's stage), four lanes of data an SPU iteration, in place: A = the quadword
 * at r9, B = the one at r8 (both down 16 an iteration), T = the twiddle quadword at r12:
 *   0x3948..0x39AC: A <- (A0+A1, B1+B0, A2+A3, B3+B2); d = (A0-A1, A3-A2, B1-B0, B3-B2);
 *                   B <- (d0, d3, d1, d2) * T1 * r26 + (d1, d2, d0, d3) * T0 (fm, fm, fma); r12 += r11;
 *                   r10 += r11, while r23 > r10 - r11
 *   0x39B8..0x3A1C: the same with d = (A0-A1, A2-A3, B0-B1, B3-B2), B <- (d1, d2, d0, d3) * T1 * r25 + (d0, d3, d1, d2) * T0;
 *                   r12 += r13, r10 += r13, while r10 + r11 > r35
 * (word selections by the shuffle patterns in r20 r21 r29 r28 / r27 r24 and r14 r15 r17 r18: the native checks they
 * are this game's). Every lane is data: in single precision under the SPU threads' MXCSR, all results of an iteration
 * tested below FLT_MAX before its stores, as above; the last iteration and any the test stops in the lift's statements
 * (audio_decode_tr_3948 / 39b8.inc). The quadwords are read and written in the SPU's order (T is read after A's
 * store: an iteration whose T is A's quadword runs exactly).
 *
 * PS3_NATIVE_DEQUANT (default 1; 0 = the lifted loop, as before). PS3_NATIVE_DEQUANT_STATS=<n>: a line every n calls.
 * PS3_NATIVE_TWIDDLE (default 1; 0 = the three lifted loops). PS3_NATIVE_TWIDDLE_STATS=<n>: a line every n calls.
 * PS3_NATIVE_RADIX2 (default 1; 0 = the two lifted passes). PS3_NATIVE_RADIX2_STATS=<n>: a line every n calls. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <immintrin.h>

#include "spu_context.h"
#include "spu_helpers.h"

int spu_native_register_ex(int image_id, uint32_t addr, int (*fn)(spu_context*), uint32_t ck_flags, const char* name);
#define DC_ANY_IMAGE (-1)
#define DC_NCK_REGION 1u

static int s_dq = -1, s_tw, s_r2;
static unsigned long long s_dq_stats, s_dq_calls, s_dq_decl, s_dq_iters, s_dq_exact;
static unsigned long long s_tw_stats, s_tw_calls[3], s_tw_decl[3], s_tw_iters[3], s_tw_exact[3];
static unsigned long long s_r2_stats, s_r2_calls[2], s_r2_decl[2], s_r2_iters[2], s_r2_exact[2];

static void dc_init(void)
{
    const char* e = getenv("PS3_NATIVE_DEQUANT");
    const char* st = getenv("PS3_NATIVE_DEQUANT_STATS");
    const char* t = getenv("PS3_NATIVE_TWIDDLE");
    const char* tst = getenv("PS3_NATIVE_TWIDDLE_STATS");
    s_dq_stats = st ? strtoull(st, NULL, 10) : 0;
    s_tw_stats = tst ? strtoull(tst, NULL, 10) : 0;
    s_tw = !(t && t[0] == '0');
    const char* r2 = getenv("PS3_NATIVE_RADIX2");
    const char* r2s = getenv("PS3_NATIVE_RADIX2_STATS");
    s_r2_stats = r2s ? strtoull(r2s, NULL, 10) : 0;
    s_r2 = !(r2 && r2[0] == '0');
    __atomic_store_n(&s_dq, !(e && e[0] == '0'), __ATOMIC_RELEASE);
    fprintf(stderr, "[decode-native] PS3_NATIVE_DEQUANT: the voice decoder's dequantisation loop 008f7300:0x2568 %s; "
            "PS3_NATIVE_TWIDDLE: its transform's twiddle loops 0x36C0 / 0x3738 / 0x37C8 %s; PS3_NATIVE_RADIX2: its radix-2 passes "
            "0x3948 / 0x39B8 %s\n", s_dq ? "native" : "lifted", s_tw ? "native" : "lifted", s_r2 ? "native" : "lifted");
}

static inline uint32_t dc_w(const spu_context* ctx, uint32_t a) { uint32_t v; memcpy(&v, &ctx->ls_store[a], 4); return __builtin_bswap32(v); }
static inline void dc_ww(spu_context* ctx, uint32_t a, uint32_t v) { v = __builtin_bswap32(v); memcpy(&ctx->ls_store[a], &v, 4); }
static inline __m128i dc_gpr(const spu_context* ctx, int r) { return _mm_loadu_si128((const __m128i*)(const void*)ctx->gpr[r]._u8); }
static inline void dc_sgpr(spu_context* ctx, int r, __m128i v) { _mm_storeu_si128((__m128i*)(void*)ctx->gpr[r]._u8, v); }
static int dc_code_ok(const spu_context* ctx, uint32_t lo, const uint32_t* words, int n)
{
    if (ctx->code_base + lo + 4u * (uint32_t)n > SPU_LS_SIZE) return 0;
    for (int i = 0; i < n; i++)
        if (dc_w(ctx, ctx->code_base + lo + 4u * (uint32_t)i) != words[i]) return 0;
    return 1;
}

/* ---- 0x2568: the dequantisation ---- */
static void dq_exact_2568(spu_context* ctx)
{
#include "audio_decode_tr_2568.inc"
}
static int dq_2568(spu_context* ctx)
{
    if (__builtin_expect(__atomic_load_n(&s_dq, __ATOMIC_ACQUIRE) < 0, 0)) dc_init();
    if (!s_dq) return 0;
    static const uint32_t words[26] = { 0x1803058Bu, 0x34000426u, 0x18034823u, 0x3EC00407u, 0x4802C7A2u, 0x18048824u, 0x7C001110u,
                                        0x1C004891u, 0x8208D210u, 0x3B821325u, 0x0802C78Au, 0x0F608821u, 0x7C001109u, 0x76A6D28Eu,
                                        0x48044986u, 0x00200000u, 0x180510A0u, 0x3885109Au, 0x81628589u, 0x3B880D02u, 0x58C08704u,
                                        0xB0698207u, 0x4020007Fu, 0x24000403u, 0x1C010408u, 0x217FF386u };   /* 0x2568..0x25CC */
    const unsigned long long nc = ++s_dq_calls;
    if (s_dq_stats && nc % s_dq_stats == 0)
        fprintf(stderr, "[decode-native] dequantisation 0x2568: %llu calls, %llu declined, %llu samples, %llu iterations in the exact form\n",
                nc, s_dq_decl, s_dq_iters, s_dq_exact);
    const int32_t r17 = (int32_t)ctx->gpr[17]._u32[0], r19 = (int32_t)ctx->gpr[19]._u32[0];
    const uint32_t p0 = ctx->gpr[8]._u32[0], r20 = ctx->gpr[20]._u32[0];
    const int64_t n64 = (int64_t)r19 - (int64_t)r17;   /* r17 += 1 while r19 > r17: entered with r19 > r17 */
    if (n64 < 2 || n64 > 65536 || (p0 & 3) || (r20 & 3) || p0 + 4u * (uint32_t)n64 > SPU_LS_SIZE ||
        (_mm_getcsr() & 0xE040u) != 0xE040u || !dc_code_ok(ctx, 0x2568, words, 26)) {
        s_dq_decl++;
        return 0;
    }
    const uint32_t n = (uint32_t)n64;
    s_dq_iters += n;
    const __m128i R12 = dc_gpr(ctx, 12), R13 = dc_gpr(ctx, 13), R15 = dc_gpr(ctx, 15), R18 = dc_gpr(ctx, 18);
    __m128i R11 = dc_gpr(ctx, 11), R16 = dc_gpr(ctx, 16);
    const __m128 zero = _mm_setzero_ps();
    uint32_t k = 0;
    for (; k + 1 < n; k++) {   /* iterations 0 .. n-2; the last one (and any the range check stops) below, exactly */
        const __m128i a = _mm_add_epi32(R11, R12);
        const __m128i gt = _mm_cmpgt_epi32(R15, a);                                  /* r34: r15 > r11 */
        const __m128i i16 = _mm_blendv_epi8(_mm_add_epi32(R16, R13), _mm_add_epi32(R16, R18), gt);
        const __m128i i11 = _mm_blendv_epi8(_mm_sub_epi32(a, R15), a, gt);
        const uint32_t pa = p0 + 4u * k;
        const uint32_t ta = (((uint32_t)_mm_cvtsi128_si32(i16) << 2) + r20) & (SPU_LS_MASK & ~3u);   /* the word rotqby brings */
        __m128 x = _mm_castsi128_ps(_mm_cvtsi32_si128((int)dc_w(ctx, pa)));
        const __m128 t = _mm_castsi128_ps(_mm_cvtsi32_si128((int)dc_w(ctx, ta)));
        __asm__("" : "+x"(x));   /* no compile-time (round-to-nearest) conversion */
        const __m128 f = _mm_cvtsi32_ss(zero, _mm_cvtsi128_si32(_mm_castps_si128(x)));   /* csflt, scale 0: RZ */
        const __m128 y = _mm_add_ss(_mm_mul_ss(f, t), zero);   /* fm; -0 + +0 = +0 (round toward zero) */
        const uint32_t yb = (uint32_t)_mm_cvtsi128_si32(_mm_castps_si128(y));
        if (__builtin_expect((yb & 0x7FFFFFFFu) >= 0x7F7FFFFFu, 0)) break;   /* FLT_MAX or past it, Inf / NaN: exactly */
        dc_ww(ctx, pa, yb);
        R11 = i11; R16 = i16;
    }
    /* the registers the loop carries, after k iterations; then the rest exactly */
    dc_sgpr(ctx, 11, R11);
    dc_sgpr(ctx, 16, R16);
    dc_sgpr(ctx, 17, _mm_add_epi32(dc_gpr(ctx, 17), _mm_set1_epi32((int)k)));
    dc_sgpr(ctx, 8, _mm_add_epi32(dc_gpr(ctx, 8), _mm_set1_epi32((int)(4u * k))));
    s_dq_exact += n - k;
    do dq_exact_2568(ctx); while (ctx->gpr[6]._u32[0] != 0);
    return 1;
}

/* ---- the transform's twiddle loops ---- */
static void tw_exact_36c0(spu_context* ctx)
{
#include "audio_decode_tr_36c0.inc"
}
static void tw_exact_3738(spu_context* ctx)
{
#include "audio_decode_tr_3738.inc"
}
static void tw_exact_37c8(spu_context* ctx)
{
#include "audio_decode_tr_37c8.inc"
}
static void tw_stat(int i)
{
    static const char* const nm[3] = { "0x36C0", "0x3738", "0x37C8" };
    const unsigned long long nc = ++s_tw_calls[i];
    if (s_tw_stats && nc % s_tw_stats == 0)
        fprintf(stderr, "[decode-native] twiddle loop %s: %llu calls, %llu declined, %llu iterations, %llu in the exact form\n",
                nm[i], nc, s_tw_decl[i], s_tw_iters[i], s_tw_exact[i]);
}
static inline __m128 tw_f(uint32_t b) { return _mm_castsi128_ps(_mm_cvtsi32_si128((int)b)); }
/* a result's bits; *bad set when it is FLT_MAX or past it, Inf or NaN (not the SPU's value there) */
static inline uint32_t tw_out(__m128 r, uint32_t* bad)
{
    const uint32_t b = (uint32_t)_mm_cvtsi128_si32(_mm_castps_si128(r));
    *bad |= (b & 0x7FFFFFFFu) >= 0x7F7FFFFFu;
    return b;
}
/* +0 for a zero (-0 + +0 = +0 under round toward zero), else the value */
static inline uint32_t tw_st(__m128 r) { return (uint32_t)_mm_cvtsi128_si32(_mm_castps_si128(_mm_add_ss(r, _mm_setzero_ps()))); }
/* the iterations of `do { ...; p -= 16; } while (p >= lim)` (unsigned), entered at p: 0 = decline (fewer than 2, or
 * the pointer would wrap below 0 before the loop ends) */
static uint32_t tw_count(uint32_t p, uint32_t lim)
{
    if (p < lim || p > SPU_LS_SIZE) return 0;
    const uint32_t n = (p - lim) / 16u + 1u;
    if (n < 2 || n > 65536 || p - 16u * (n - 1u) < 16u) return 0;
    return n;
}
static inline __m128i tw_step(__m128i r, __m128i step, uint32_t k) { return _mm_add_epi32(r, _mm_mullo_epi32(step, _mm_set1_epi32((int)k))); }

/* 0x36C0 (kind 0) and 0x3738 (kind 1): the same pointers, the products in another order */
static inline __attribute__((always_inline)) int tw_single(spu_context* ctx, const int kind)
{
    if (__builtin_expect(__atomic_load_n(&s_dq, __ATOMIC_ACQUIRE) < 0, 0)) dc_init();
    if (!s_tw) return 0;
    static const uint32_t w0[28] = { 0x4080040Cu, 0x34000724u, 0x40800228u, 0x340007A2u, 0x1C020721u, 0x3883071Fu, 0x1C01079Eu,
                                     0x388A079Du, 0x3EC00715u, 0x3EC2070Bu, 0x3B83921Au, 0x3B83D119u, 0x1809478Fu, 0x3B884F97u,
                                     0x3B878E9Cu, 0x58C70B9Bu, 0x58C70D18u, 0xE2864D1Bu, 0xF2264B98u, 0xB2490A15u, 0x24000712u,
                                     0x38830710u, 0xB1A4088Bu, 0x2883070Du, 0x1CFC070Eu, 0x58038B0Au, 0x4020007Fu, 0x207FF28Au };
    static const uint32_t w1[28] = { 0x4080042Au, 0x340007C2u, 0x1C02073Fu, 0x34000741u, 0x40800240u, 0x388A873Eu, 0x1C0107BCu,
                                     0x3EC00734u, 0x389007BBu, 0x3EC20730u, 0x4020007Fu, 0x3B83E13Du, 0x180E078Fu, 0x3B83A0B5u,
                                     0x3B8FDF39u, 0x3B8F1DB7u, 0x58CF5ABAu, 0x58CF5CB6u, 0xF5EDDCBAu, 0xE66DDAB6u, 0xB63059B4u,
                                     0x24000731u, 0x388A872Eu, 0xB56B97B0u, 0x288A872Bu, 0x1CFC070Eu, 0x58039029u, 0x207FF2A9u };
    tw_stat(kind);
    const int rstep = kind ? 56 : 37, rlim = kind ? 32 : 22, rcond = kind ? 41 : 10;
    const uint32_t p0 = ctx->gpr[14]._u32[0], t0 = ctx->gpr[15]._u32[0], dt = ctx->gpr[rstep]._u32[0];
    const uint32_t n = tw_count(p0, ctx->gpr[rlim]._u32[0]);
    if (!n || ((p0 | t0 | dt) & 3) || p0 + 12u > SPU_LS_SIZE || (_mm_getcsr() & 0xE040u) != 0xE040u ||
        !dc_code_ok(ctx, kind ? 0x3738 : 0x36C0, kind ? w1 : w0, 28)) {
        s_tw_decl[kind]++;
        return 0;
    }
    s_tw_iters[kind] += n;
    uint32_t k = 0;
    for (; k + 1 < n; k++) {   /* iterations 0 .. n-2; the last one (and any the range test stops) below, exactly */
        const uint32_t a = p0 - 16u * k, t = t0 + dt * k;
        const __m128 re = tw_f(dc_w(ctx, a)), im = tw_f(dc_w(ctx, a + 8u));
        const __m128 c = tw_f(dc_w(ctx, t & (SPU_LS_MASK & ~3u))), sn = tw_f(dc_w(ctx, (t + 4u) & (SPU_LS_MASK & ~3u)));
        uint32_t bad = 0;
        __m128 yr, yi;
        if (kind == 0) {
            const __m128 p27 = _mm_mul_ss(im, sn), p24 = _mm_mul_ss(re, sn);   /* fm r27 = im*s, fm r24 = re*s */
            tw_out(p27, &bad); tw_out(p24, &bad);
            yr = _mm_fmadd_ss(re, c, p27);                                       /* fma r20 = re*c + r27 */
            yi = _mm_fmsub_ss(im, c, p24);                                       /* fms r17 = im*c - r24 */
        } else {
            const __m128 p58 = _mm_mul_ss(re, c), p54 = _mm_mul_ss(im, c);     /* fm r58 = re*c, fm r54 = im*c */
            tw_out(p58, &bad); tw_out(p54, &bad);
            yr = _mm_fmadd_ss(re, sn, p54);                                      /* fma r51 = re*s + r54 */
            yi = _mm_fmsub_ss(im, sn, p58);                                      /* fms r47 = im*s - r58 */
        }
        tw_out(yr, &bad); tw_out(yi, &bad);
        if (__builtin_expect(bad, 0)) break;
        dc_ww(ctx, a, tw_st(yr));
        dc_ww(ctx, a + 8u, tw_st(yi));
    }
    dc_sgpr(ctx, 14, _mm_add_epi32(dc_gpr(ctx, 14), _mm_set1_epi32(-(int)(16u * k))));
    dc_sgpr(ctx, 15, tw_step(dc_gpr(ctx, 15), dc_gpr(ctx, rstep), k));
    s_tw_exact[kind] += n - k;
    if (kind == 0) do tw_exact_36c0(ctx); while (ctx->gpr[rcond]._u32[0] == 0);
    else do tw_exact_3738(ctx); while (ctx->gpr[rcond]._u32[0] == 0);
    return 1;
}
static int tw_36c0(spu_context* ctx) { return tw_single(ctx, 0); }
static int tw_3738(spu_context* ctx) { return tw_single(ctx, 1); }

/* 0x37C8: a pair from both ends */
static int tw_37c8(spu_context* ctx)
{
    if (__builtin_expect(__atomic_load_n(&s_dq, __ATOMIC_ACQUIRE) < 0, 0)) dc_init();
    if (!s_tw) return 0;
    static const uint32_t w[52] = { 0x40800443u, 0x340009ABu, 0x4080020Du, 0x34000AAAu, 0x1C0209A9u, 0x3890C9A8u, 0x1C010AA2u,
                                    0x38834AA1u, 0x1C010A09u, 0x34000917u, 0x1C02091Fu, 0x3EC00918u, 0x3B84D599u, 0x3B855524u,
                                    0x18094A95u, 0x3B8A541Cu, 0x3B88909Bu, 0x3890C91Eu, 0x58C90C9Du, 0x3EC20910u, 0x58C90E1Au,
                                    0x3B848BCCu, 0x3EC009CBu, 0x3EC209C7u, 0x3B87CF05u, 0xF166CE1Du, 0xE186CC9Au, 0xB225C598u,
                                    0x24000911u, 0x3890C90Au, 0xB0628610u, 0x2890C903u, 0x1CFC0912u, 0x38834A04u, 0x34000A02u,
                                    0x340009C9u, 0x58048B0Fu, 0x3B824208u, 0x3B85014Eu, 0x18094A14u, 0x58C22606u, 0x58C202CDu,
                                    0xF9538286u, 0xE8D3A64Du, 0xB912654Bu, 0x240009C8u, 0x3890C9C5u, 0xB8916347u, 0x4020007Fu,
                                    0x2890C9C4u, 0x1C040993u, 0x207FE68Fu };
    tw_stat(2);
    const uint32_t pb = ctx->gpr[18]._u32[0], pa = ctx->gpr[19]._u32[0];
    const uint32_t t1 = ctx->gpr[21]._u32[0], t2 = ctx->gpr[20]._u32[0], dt = ctx->gpr[37]._u32[0];
    const uint32_t n = tw_count(pb, ctx->gpr[22]._u32[0]);
    if (!n || ((pa | pb | t1 | t2 | dt) & 3) || pb + 12u > SPU_LS_SIZE || pa + 16u * n + 12u > SPU_LS_SIZE ||
        (_mm_getcsr() & 0xE040u) != 0xE040u || !dc_code_ok(ctx, 0x37C8, w, 52)) {
        s_tw_decl[2]++;
        return 0;
    }
    s_tw_iters[2] += n;
    const uint32_t M = SPU_LS_MASK & ~3u;
    uint32_t k = 0;
    for (; k + 1 < n; k++) {
        const uint32_t a = pa + 16u * k, b = pb - 16u * k, u1 = t1 + dt * k, u2 = t2 + dt * k;
        const uint32_t c2a = u2 & M, s2a = (u2 + 4u) & M;
        if (c2a == b || c2a == b + 8u || s2a == b || s2a == b + 8u) break;   /* (c2, s2) read after B's stores: exactly */
        const __m128 are = tw_f(dc_w(ctx, a)), aim = tw_f(dc_w(ctx, a + 8u));
        const __m128 bre = tw_f(dc_w(ctx, b)), bim = tw_f(dc_w(ctx, b + 8u));
        const __m128 c1 = tw_f(dc_w(ctx, u1 & M)), s1 = tw_f(dc_w(ctx, (u1 + 4u) & M));
        const __m128 c2 = tw_f(dc_w(ctx, c2a)), s2 = tw_f(dc_w(ctx, s2a));
        uint32_t bad = 0;
        const __m128 p29 = _mm_mul_ss(are, c1), p26 = _mm_mul_ss(aim, c1);    /* fm r29 = A.re*c1, fm r26 = A.im*c1 */
        const __m128 y11 = _mm_fmsub_ss(aim, s1, p29), y12 = _mm_fmadd_ss(are, s1, p26);   /* fms r11, fma r12 */
        const __m128 p6 = _mm_mul_ss(bre, s2), p77 = _mm_mul_ss(bim, s2);     /* fm r6 = B.re*s2, fm r77 = B.im*s2 */
        const __m128 y74 = _mm_fmsub_ss(bim, c2, p6), y70 = _mm_fmadd_ss(bre, c2, p77);    /* fms r74, fma r70 */
        tw_out(p29, &bad); tw_out(p26, &bad); tw_out(y11, &bad); tw_out(y12, &bad);
        tw_out(p6, &bad); tw_out(p77, &bad); tw_out(y74, &bad); tw_out(y70, &bad);
        if (__builtin_expect(bad, 0)) break;
        dc_ww(ctx, b, tw_st(y11));
        dc_ww(ctx, b + 8u, tw_st(y12));
        dc_ww(ctx, a, tw_st(y74));
        dc_ww(ctx, a + 8u, tw_st(y70));
    }
    dc_sgpr(ctx, 18, _mm_add_epi32(dc_gpr(ctx, 18), _mm_set1_epi32(-(int)(16u * k))));
    dc_sgpr(ctx, 19, _mm_add_epi32(dc_gpr(ctx, 19), _mm_set1_epi32((int)(16u * k))));
    dc_sgpr(ctx, 21, tw_step(dc_gpr(ctx, 21), dc_gpr(ctx, 37), k));
    dc_sgpr(ctx, 20, tw_step(dc_gpr(ctx, 20), dc_gpr(ctx, 37), k));
    s_tw_exact[2] += n - k;
    do tw_exact_37c8(ctx); while (ctx->gpr[15]._u32[0] == 0);
    return 1;
}

/* ---- the transform's radix-2 passes ---- */
static void r2_exact_3948(spu_context* ctx)
{
#include "audio_decode_tr_3948.inc"
}
static void r2_exact_39b8(spu_context* ctx)
{
#include "audio_decode_tr_39b8.inc"
}
static inline __m128i r2_bsw(void) { return _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12); }
static inline __m128 r2_ld(const spu_context* ctx, uint32_t a)   /* the quadword at a (aligned), lane i = SPU word i */
{
    return _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(const void*)&ctx->ls_store[a]), r2_bsw()));
}
static inline void r2_st(spu_context* ctx, uint32_t a, __m128 v)
{
    _mm_storeu_si128((__m128i*)(void*)&ctx->ls_store[a], _mm_shuffle_epi8(_mm_castps_si128(v), r2_bsw()));
}
static inline void r2_out(__m128 r, __m128i* acc)
{
    *acc = _mm_max_epu32(*acc, _mm_and_si128(_mm_castps_si128(r), _mm_set1_epi32(0x7FFFFFFF)));
}
static inline int r2_bad(__m128i acc) { return !_mm_testz_si128(_mm_cmpgt_epi32(acc, _mm_set1_epi32(0x7F7FFFFE)), _mm_set1_epi32(-1)); }
static inline __m128 r2_fl(__m128 r) { return _mm_add_ps(r, _mm_setzero_ps()); }   /* -0 -> +0 (round toward zero) */
static int r2_pat(const spu_context* ctx, int r, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    return ctx->gpr[r]._u32[0] == a && ctx->gpr[r]._u32[1] == b && ctx->gpr[r]._u32[2] == c && ctx->gpr[r]._u32[3] == d;
}
static int r2_pass(spu_context* ctx, const int kind)
{
    if (__builtin_expect(__atomic_load_n(&s_dq, __ATOMIC_ACQUIRE) < 0, 0)) dc_init();
    if (!s_r2) return 0;
    static const uint32_t w0[26] = { 0x1802C50Au, 0x340004C5u, 0x34000446u, 0x080285C7u, 0x5811CBB5u, 0xB891A294u, 0xB871A295u,
                                     0xB831A29Du, 0xB851A29Cu, 0x589121C0u, 0x58B0A0BFu, 0x240004C0u, 0x1CFC0489u, 0x3400063Eu,
                                     0x1802C60Cu, 0xB78FDF8Eu, 0xB74FDF8Fu, 0xB7AF9F11u, 0xB76F9F12u, 0x58CF5E37u, 0x58CEDD39u,
                                     0xE6C69BB9u, 0x4020007Fu, 0x24000436u, 0x1CFC0408u, 0x217FF3B5u };
    static const uint32_t w1[26] = { 0x1803450Au, 0x340004ABu, 0x34000403u, 0x1802C507u, 0x5808C3C8u, 0xB540D594u, 0xB520D595u,
                                     0xB480D59Bu, 0xB500D598u, 0x588A9484u, 0x58AA1202u, 0x24000484u, 0x1CFC0489u, 0x34000606u,
                                     0x1803460Cu, 0xB9C0810Fu, 0xB980810Eu, 0xB0A18311u, 0xB9A18312u, 0x58C1674Au, 0x58D3664Bu,
                                     0xE926654Bu, 0x4020007Fu, 0x24000449u, 0x1CFC0408u, 0x217FF3C8u };
    const unsigned long long nc = ++s_r2_calls[kind];
    if (s_r2_stats && nc % s_r2_stats == 0)
        fprintf(stderr, "[decode-native] radix-2 pass %s: %llu calls, %llu declined, %llu iterations, %llu in the exact form\n",
                kind ? "0x39B8" : "0x3948", nc, s_r2_decl[kind], s_r2_iters[kind], s_r2_exact[kind]);
    /* the patterns: A/B word picks (r20 r21, then r29 r28 or r27 r24), the d picks r14 r15, the T picks r17 r18 */
    int ok = r2_pat(ctx, 20, 0x04050607u, 0x10111213u, 0x0C0D0E0Fu, 0x18191A1Bu) &&
             r2_pat(ctx, 21, 0x00010203u, 0x14151617u, 0x08090A0Bu, 0x1C1D1E1Fu) &&
             r2_pat(ctx, 14, 0x00010203u, 0x0C0D0E0Fu, 0x04050607u, 0x08090A0Bu) &&
             r2_pat(ctx, 15, 0x04050607u, 0x08090A0Bu, 0x00010203u, 0x0C0D0E0Fu) &&
             r2_pat(ctx, 17, 0x04050607u, 0x04050607u, 0x04050607u, 0x04050607u) &&
             r2_pat(ctx, 18, 0x00010203u, 0x00010203u, 0x00010203u, 0x00010203u) &&
             (kind ? r2_pat(ctx, 27, 0x00010203u, 0x08090A0Bu, 0x10111213u, 0x1C1D1E1Fu) &&
                     r2_pat(ctx, 24, 0x04050607u, 0x0C0D0E0Fu, 0x14151617u, 0x18191A1Bu)
                   : r2_pat(ctx, 29, 0x00010203u, 0x0C0D0E0Fu, 0x14151617u, 0x1C1D1E1Fu) &&
                     r2_pat(ctx, 28, 0x04050607u, 0x08090A0Bu, 0x10111213u, 0x18191A1Bu)) &&
             (_mm_getcsr() & 0xE040u) == 0xE040u && dc_code_ok(ctx, kind ? 0x39B8 : 0x3948, kind ? w1 : w0, 26);
    if (!ok) { s_r2_decl[kind]++; return 0; }
    const __m128 cm = _mm_castsi128_ps(dc_gpr(ctx, kind ? 25 : 26));   /* the fma's multiplier */
    const uint32_t p9 = ctx->gpr[9]._u32[0], p8 = ctx->gpr[8]._u32[0], p12 = ctx->gpr[12]._u32[0], r10 = ctx->gpr[10]._u32[0];
    const uint32_t st = ctx->gpr[kind ? 13 : 11]._u32[0], r11 = ctx->gpr[11]._u32[0], lim = ctx->gpr[kind ? 35 : 23]._u32[0];
    const uint32_t M = SPU_LS_MASK & ~15u;
    uint32_t k = 0;
    for (; k < 65536; k++) {
        /* iteration k is the last (run exactly) when its loop test fails */
        if (kind == 0 ? !(lim > r10 + st * k) : !(r10 + st * (k + 1u) + r11 > lim)) break;
        const uint32_t a = (p9 - 16u * k) & M, b = (p8 - 16u * k) & M, t = (p12 + st * k) & M;
        if (t == a) break;   /* T read after A's store: exactly */
        const __m128 A = r2_ld(ctx, a), B = r2_ld(ctx, b), T = r2_ld(ctx, t);
        const __m128 s1 = _mm_shuffle_ps(A, B, _MM_SHUFFLE(2, 0, 3, 1)), s2 = _mm_shuffle_ps(A, B, _MM_SHUFFLE(3, 1, 2, 0));
        const __m128 x20 = _mm_shuffle_ps(s1, s1, _MM_SHUFFLE(3, 1, 2, 0));   /* (A1, B0, A3, B2) */
        const __m128 x21 = _mm_shuffle_ps(s2, s2, _MM_SHUFFLE(3, 1, 2, 0));   /* (A0, B1, A2, B3) */
        __m128 xa, xb;
        if (kind == 0) {
            xa = _mm_shuffle_ps(A, B, _MM_SHUFFLE(3, 1, 3, 0));               /* r29: (A0, A3, B1, B3) */
            xb = _mm_shuffle_ps(A, B, _MM_SHUFFLE(2, 0, 2, 1));               /* r28: (A1, A2, B0, B2) */
        } else {
            xa = _mm_shuffle_ps(A, B, _MM_SHUFFLE(3, 0, 2, 0));               /* r27: (A0, A2, B0, B3) */
            xb = _mm_shuffle_ps(A, B, _MM_SHUFFLE(2, 1, 3, 1));               /* r24: (A1, A3, B1, B2) */
        }
        __m128i acc = _mm_setzero_si128();
        const __m128 sum = _mm_add_ps(x21, x20);                              /* fa (r67/r41, r68/r42) */
        const __m128 d = _mm_sub_ps(xa, xb);                                  /* fs */
        const __m128 d14 = _mm_shuffle_ps(d, d, _MM_SHUFFLE(2, 1, 3, 0));     /* r14: (d0, d3, d1, d2) */
        const __m128 d15 = _mm_shuffle_ps(d, d, _MM_SHUFFLE(3, 0, 2, 1));     /* r15: (d1, d2, d0, d3) */
        const __m128 t1 = _mm_shuffle_ps(T, T, _MM_SHUFFLE(1, 1, 1, 1)), t0 = _mm_shuffle_ps(T, T, _MM_SHUFFLE(0, 0, 0, 0));
        __m128 pa, pb;
        if (kind == 0) { pa = _mm_mul_ps(d14, t1); pb = _mm_mul_ps(d15, t0); }   /* fm r55 = r60*T1, fm r57 = r58*T0 */
        else { pa = _mm_mul_ps(d15, t1); pb = _mm_mul_ps(d14, t0); }             /* fm r74 = r78*T1, fm r75 = r76*T0 */
        const __m128 y = _mm_fmadd_ps(pa, cm, pb);                                /* fma */
        r2_out(sum, &acc); r2_out(d, &acc); r2_out(pa, &acc); r2_out(pb, &acc); r2_out(y, &acc);
        if (__builtin_expect(r2_bad(acc), 0)) break;
        r2_st(ctx, a, r2_fl(sum));
        r2_st(ctx, b, r2_fl(y));
    }
    s_r2_iters[kind] += k;   /* (+ the exact ones, counted below) */
    dc_sgpr(ctx, 9, _mm_add_epi32(dc_gpr(ctx, 9), _mm_set1_epi32(-(int)(16u * k))));
    dc_sgpr(ctx, 8, _mm_add_epi32(dc_gpr(ctx, 8), _mm_set1_epi32(-(int)(16u * k))));
    dc_sgpr(ctx, 12, tw_step(dc_gpr(ctx, 12), dc_gpr(ctx, kind ? 13 : 11), k));
    dc_sgpr(ctx, 10, tw_step(dc_gpr(ctx, 10), dc_gpr(ctx, kind ? 13 : 11), k));
    unsigned long long ne = 0;
    if (kind == 0) do { r2_exact_3948(ctx); ne++; } while (ctx->gpr[53]._u32[0] != 0);
    else do { r2_exact_39b8(ctx); ne++; } while (ctx->gpr[72]._u32[0] != 0);
    s_r2_exact[kind] += ne; s_r2_iters[kind] += ne;
    return 1;
}
static int r2_3948(spu_context* ctx) { return r2_pass(ctx, 0); }
static int r2_39b8(spu_context* ctx) { return r2_pass(ctx, 1); }

__attribute__((constructor)) static void dc_register(void)
{
    spu_native_register_ex(DC_ANY_IMAGE, 0x2568u, dq_2568, DC_NCK_REGION, "dequantisation relocmod_008f7300:0x2568");
    spu_native_register_ex(DC_ANY_IMAGE, 0x36C0u, tw_36c0, DC_NCK_REGION, "twiddle loop relocmod_008f7300:0x36C0");
    spu_native_register_ex(DC_ANY_IMAGE, 0x3738u, tw_3738, DC_NCK_REGION, "twiddle loop relocmod_008f7300:0x3738");
    spu_native_register_ex(DC_ANY_IMAGE, 0x37C8u, tw_37c8, DC_NCK_REGION, "twiddle loop relocmod_008f7300:0x37C8");
    spu_native_register_ex(DC_ANY_IMAGE, 0x3948u, r2_3948, DC_NCK_REGION, "radix-2 pass relocmod_008f7300:0x3948");
    spu_native_register_ex(DC_ANY_IMAGE, 0x39B8u, r2_39b8, DC_NCK_REGION, "radix-2 pass relocmod_008f7300:0x39B8");
}
