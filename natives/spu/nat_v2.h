/* inFAMOUS 2 natives: the AVX2 natives in the game module for processors without AVX2 / FMA3 (cpu-compat 2,
 * 2026-12-02). tools/build_module.py --isa v2 (x86-64-v2: SSE4.2, POPCNT) compiles edge223_native.c,
 * job216_lift_native.c, job218_native.c and native_218.c too; each includes this header after its own includes.
 *
 * With AVX2 and FMA3 (the default module) it only defines NAT_BAR as before. Without them:
 *  - the 256-bit intrinsics those files call (and _mm_blend_epi32) are SIMDe 0.8.2's, by name: lane for lane the
 *    same result, through SSE4.1. (Clang's <immintrin.h> declares the AVX types whatever the target, so SIMDe's own
 *    native aliases, which typedef them again, cannot be used; these names are #defined to SIMDe's instead.)
 *  - every fused multiply-add is nat_fma128: a*b exact in double, + c rounded to double, narrowed to float. The SPU
 *    code runs at MXCSR round-toward-zero (PORT_SPU_ARCH -DSPU_FLOAT_RZ_ONLY; these natives set RZ | FZ | DAZ
 *    themselves), where trunc24(trunc53(v)) = trunc24(v): the one truncation vfmadd makes. The same as
 *    engine/libs/spurs/native_jobs/cull_core.h NJ_FMA and the toolkit's spu__xfma_rz (80 M random and edge lanes:
 *    the same bits as vfmadd). SIMDe's own fallback (a multiply and an add, two roundings) is never used.
 *  - NAT_BAR(v): the natives' "the compiler may not fold this float value" barrier (a fold would round to nearest,
 *    the SPU truncates) on a 256-bit value: on its two 128-bit halves, as there is no 256-bit register. */
#ifndef NAT_V2_H
#define NAT_V2_H

#if defined(__AVX2__) && defined(__FMA__)

#define NAT_V2 0
#define NAT_BAR(v) __asm__("" : "+x"(v))

#else /* x86-64-v2 */

#define NAT_V2 1
#include "simde-0.8.2/simde/x86/avx2.h"
#include "simde-0.8.2/simde/x86/fma.h"

#define NAT_BAR(v) do {                                                         \
        __m128 nat_bar_[2];                                                     \
        _Static_assert(sizeof(v) == sizeof nat_bar_, "NAT_BAR: a 256-bit value"); \
        __builtin_memcpy(nat_bar_, &(v), sizeof nat_bar_);                      \
        __asm__("" : "+x"(nat_bar_[0]), "+x"(nat_bar_[1]));                     \
        __builtin_memcpy(&(v), nat_bar_, sizeof nat_bar_);                      \
    } while (0)

/* a*b + c, one truncation (see the top) */
static inline __m128 nat_fma128(__m128 a, __m128 b, __m128 c)
{
    const __m128d lo = _mm_add_pd(_mm_mul_pd(_mm_cvtps_pd(a), _mm_cvtps_pd(b)), _mm_cvtps_pd(c));
    const __m128d hi = _mm_add_pd(_mm_mul_pd(_mm_cvtps_pd(_mm_movehl_ps(a, a)), _mm_cvtps_pd(_mm_movehl_ps(b, b))),
                                  _mm_cvtps_pd(_mm_movehl_ps(c, c)));
    return _mm_movelh_ps(_mm_cvtpd_ps(lo), _mm_cvtpd_ps(hi));
}
static inline __m128 nat_neg128(__m128 a) { return _mm_xor_ps(a, _mm_set1_ps(-0.0f)); }   /* exact */

static inline simde__m256 nat_fma256(simde__m256 a, simde__m256 b, simde__m256 c, int nega, int negc)
{
    simde__m256_private A = simde__m256_to_private(a), B = simde__m256_to_private(b), C = simde__m256_to_private(c), R;
    for (int h = 0; h < 2; h++) {
        const __m128 x = nega ? nat_neg128(A.m128[h]) : A.m128[h];
        const __m128 z = negc ? nat_neg128(C.m128[h]) : C.m128[h];
        R.m128[h] = nat_fma128(x, B.m128[h], z);
    }
    return simde__m256_from_private(R);
}

/* the 256-bit intrinsics, by name */
#define __m256  simde__m256
#define __m256i simde__m256i
#define __m256d simde__m256d
#define _mm256_add_epi32               simde_mm256_add_epi32
#define _mm256_add_ps                  simde_mm256_add_ps
#define _mm256_and_si256               simde_mm256_and_si256
#define _mm256_andnot_si256            simde_mm256_andnot_si256
#define _mm256_blend_epi32             simde_mm256_blend_epi32
#define _mm256_blendv_epi8             simde_mm256_blendv_epi8
#define _mm256_castps_si256            simde_mm256_castps_si256
#define _mm256_castsi128_si256         simde_mm256_castsi128_si256
#define _mm256_castsi256_ps            simde_mm256_castsi256_ps
#define _mm256_castsi256_si128         simde_mm256_castsi256_si128
#define _mm256_cmp_ps                  simde_mm256_cmp_ps
#define _mm256_cmpeq_epi16             simde_mm256_cmpeq_epi16
#define _mm256_cmpeq_epi32             simde_mm256_cmpeq_epi32
#define _mm256_cmpgt_epi32             simde_mm256_cmpgt_epi32
#define _mm256_cvtepi32_ps             simde_mm256_cvtepi32_ps
#define _mm256_cvtepu8_epi32           simde_mm256_cvtepu8_epi32
#define _mm256_cvttps_epi32            nat_cvtt256
#define _mm256_extracti128_si256       simde_mm256_extracti128_si256
#define _mm256_i32gather_epi32         simde_mm256_i32gather_epi32
#define _mm256_inserti128_si256        simde_mm256_inserti128_si256
#define _mm256_load_si256              simde_mm256_load_si256
#define _mm256_loadu_ps                simde_mm256_loadu_ps
#define _mm256_loadu_si256             simde_mm256_loadu_si256
#define _mm256_mask_i32gather_epi32    simde_mm256_mask_i32gather_epi32
#define _mm256_maskstore_epi32         simde_mm256_maskstore_epi32
#define _mm256_max_epi32               simde_mm256_max_epi32
#define _mm256_max_epu16               simde_mm256_max_epu16
#define _mm256_max_epu32               simde_mm256_max_epu32
#define _mm256_movemask_epi8           simde_mm256_movemask_epi8
#define _mm256_movemask_ps             simde_mm256_movemask_ps
#define _mm256_mul_ps                  simde_mm256_mul_ps
#define _mm256_mullo_epi32             simde_mm256_mullo_epi32
#define _mm256_or_si256                simde_mm256_or_si256
#define _mm256_permute2x128_si256      simde_mm256_permute2x128_si256
#define _mm256_permutevar8x32_epi32    simde_mm256_permutevar8x32_epi32
#define _mm256_set_m128i               simde_mm256_set_m128i
#define _mm256_set1_epi16              simde_mm256_set1_epi16
#define _mm256_set1_epi32              simde_mm256_set1_epi32
#define _mm256_set1_ps                 simde_mm256_set1_ps
#define _mm256_setr_epi16              simde_mm256_setr_epi16
#define _mm256_setr_epi32              simde_mm256_setr_epi32
#define _mm256_setr_epi8               simde_mm256_setr_epi8
#define _mm256_setzero_si256           simde_mm256_setzero_si256
#define _mm256_shuffle_epi32           simde_mm256_shuffle_epi32
#define _mm256_shuffle_epi8            simde_mm256_shuffle_epi8
#define _mm256_slli_epi32              simde_mm256_slli_epi32
#define _mm256_sllv_epi32              simde_mm256_sllv_epi32
#define _mm256_srai_epi32              simde_mm256_srai_epi32
#define _mm256_srav_epi32              simde_mm256_srav_epi32
#define _mm256_srli_epi32              simde_mm256_srli_epi32
#define _mm256_store_si256             simde_mm256_store_si256
#define _mm256_storeu_si256            simde_mm256_storeu_si256
#define _mm256_sub_epi32               simde_mm256_sub_epi32
#define _mm256_sub_ps                  simde_mm256_sub_ps
#define _mm256_testz_si256             simde_mm256_testz_si256
#define _mm256_unpackhi_epi32          simde_mm256_unpackhi_epi32
#define _mm256_unpackhi_epi64          simde_mm256_unpackhi_epi64
#define _mm256_unpacklo_epi32          simde_mm256_unpacklo_epi32
#define _mm256_unpacklo_epi64          simde_mm256_unpacklo_epi64
#define _mm256_xor_si256               simde_mm256_xor_si256
#define _mm256_zextsi128_si256         simde_mm256_zextsi128_si256
#define _mm_blend_epi32                simde_mm_blend_epi32
/* the fused ones: one truncation (nat_fma128), never SIMDe's multiply-then-add */
#define _mm256_fmadd_ps(a, b, c)       nat_fma256((a), (b), (c), 0, 0)
#define _mm256_fmsub_ps(a, b, c)       nat_fma256((a), (b), (c), 0, 1)
#define _mm256_fnmadd_ps(a, b, c)      nat_fma256((a), (b), (c), 1, 0)
#define _mm_fmadd_ps(a, b, c)          nat_fma128((a), (b), (c))
#define _mm_fnmadd_ps(a, b, c)         nat_fma128(nat_neg128(a), (b), (c))

/* float to int as the instruction does it (0x80000000 when it does not fit: SIMDe's is a C conversion, undefined there) */
static inline simde__m256i nat_cvtt256(simde__m256 a)
{
    const simde__m256_private A = simde__m256_to_private(a);
    simde__m256i_private R;
    for (int q = 0; q < 2; q++) R.m128i[q] = _mm_cvttps_epi32(A.m128[q]);
    return simde__m256i_from_private(R);
}

/* AVX-512 through SIMDe (edge223_native.c includes its headers before this one): its fused forms the same way */
#if defined(SIMDE_X86_AVX512_TYPES_H)
static inline simde__m512 nat_fma512(simde__m512 a, simde__m512 b, simde__m512 c, int nega, int negc)
{
    simde__m512_private A = simde__m512_to_private(a), B = simde__m512_to_private(b), C = simde__m512_to_private(c), R;
    for (int q = 0; q < 4; q++) {
        const __m128 x = nega ? nat_neg128(A.m128[q]) : A.m128[q];
        const __m128 z = negc ? nat_neg128(C.m128[q]) : C.m128[q];
        R.m128[q] = nat_fma128(x, B.m128[q], z);
    }
    return simde__m512_from_private(R);
}
#undef simde_mm512_fmadd_ps
#undef simde_mm512_fmsub_ps
#undef simde_mm512_fnmadd_ps
#define simde_mm512_fmadd_ps(a, b, c)  nat_fma512((a), (b), (c), 0, 0)
#define simde_mm512_fmsub_ps(a, b, c)  nat_fma512((a), (b), (c), 0, 1)
#define simde_mm512_fnmadd_ps(a, b, c) nat_fma512((a), (b), (c), 1, 0)
#endif

#endif /* x86-64-v2 */

#if defined(SIMDE_X86_AVX512_TYPES_H)      /* (both modules) */
static inline simde__m512i nat_cvtt512(simde__m512 a)
{
    const simde__m512_private A = simde__m512_to_private(a);
    simde__m512i_private R;
#if NAT_V2
    for (int q = 0; q < 4; q++) R.m128i[q] = _mm_cvttps_epi32(A.m128[q]);
#else
    for (int q = 0; q < 2; q++) R.m256i[q] = _mm256_cvttps_epi32(A.m256[q]);
#endif
    return simde__m512i_from_private(R);
}
#undef simde_mm512_cvttps_epi32
#define simde_mm512_cvttps_epi32(a) nat_cvtt512(a)
#endif
#endif /* NAT_V2_H */
