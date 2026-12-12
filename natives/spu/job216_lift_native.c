/* inFAMOUS 2: natives of the lifted functions of image 216 (jobmod_9cb47b0cc0eb_e60c0, the BSP geometry job of
 * job modules 213 / 216) that jobs 213 and 216 spend their time in besides the clipper 0x68D8
 * (job216_bsp_native.c). Game-derived: natives/spu of the port, never the engine. (job-natives, 2026-11-27)
 *
 *   0x4D80  sort the polygons of a list for the BSP: a selection sort, at each position the polygon with the smallest
 *           count word (+0x10, at most 4), ties broken by the smallest of its largest plane dot products with the
 *           planes already placed (position 0: with the plane at r3). The lifted code recomputes every dot product
 *           against every placed plane for every candidate (n^3/6); here each candidate keeps its running maximum
 *           (n^2/2, the same products, the same compares).
 *   0x9DF8  the plane of a triangle (r4, r5, r6) into r3's quad, r3 = 1; r3 = 0 and nothing written when the
 *           triangle is degenerate (|e1||e2| < 0.1 or |sin| < 1e-4). The same SPU operations as the lift (the
 *           toolkit's helpers), in registers, the shuffles fixed (their LS patterns are checked). By default the
 *           equivalent version runs instead (IEEE sqrt/divide for the SPU estimate chains, a few ULP apart; the maintainer's
 *           rule of 2026-11-27: the same visible output, not the same bytes); J216L_9DF8_EXACT=1 runs the exact one.
 *   0xFC80  (image 213, jobmod_8fd02a060da4_ef430) push a 3-word item onto a queue block's array; the block's DMA
 *           path (its word at +8236 zero) stays lifted.
 *   (j213-216 natives, 2026-11-28) natives that call other lifted functions, so they take the context (natc):
 *   0x55A0  (image 216) a polygon set's triangle fans, transformed, into a quad buffer (job216_lift_gen216.inc; it
 *           declines the calls that would flush the buffer)
 *   0x7C40  (image 216) the BSP input builder of the light clipper job (transform, facing, polygons and planes, then
 *           the BSP build 0x6B90, lifted) (job216_lift_gen216.inc)
 *   0x103B8 (image 213) the AABB-tree overlap walk of the physics body job (its queue DMA 0xFC80 / 0xFE00, the node
 *           fetch, the pair callback 0x6230 called as in the lift) (job216_lift_gen213.inc)
 *   0x10C88 (image 213) the body job's per-body pass around it (job216_lift_gen213.inc)
 *   Their CHECK (FASTPATH-safe: the lifted TUs address ctx->ls_store, so the native runs on the real local store,
 *   saved first and put back for the lifted run) compares the whole LS and the registers a caller can see (r0, r1,
 *   r80..r127, and r3 for 0x103B8 / 0x10C88). The callees run lifted in both runs (J216L natives decline inside), so a
 *   checked call runs them twice: a CHECK run repeats their DMA (the same data to the same addresses).
 *
 * Exactness: a native leaves the local store and the registers a caller can see (r0, r1, r3, r80..r127) as the
 * lifted code does; r2 and r4..r79 are volatile (SPU ABI; the job replay compares the ABI-visible ones). Float:
 * 0x4D80 is host SSE at MXCSR RZ + FTZ + DAZ (the SPU's single precision for ordinary operands and results); an
 * exponent-255 operand or an overflow declines (the lifted function runs, nothing was changed); 0x9DF8 uses the
 * toolkit's own SPU float helpers, so it has their semantics exactly.
 *
 * Switches (read at the first call): PS3_NATIVE_J216L=0 all off; PS3_NATIVE_J216L_<ADDR>=0 one off (e.g.
 * PS3_NATIVE_J216L_4D80=0), =1 one on (0x103B8 and 0x10C88 are off by default: exact, but slower than the lift). Diagnostics (any of them routes calls through the diag path):
 *   J216L_CHECK=<n>    every n-th call (1: every call) runs the native on a copy of the LS and registers, then the
 *                      lifted function on the real ones; LS and r3 compared ("[j216l] CHECK 4D80: N compared, M differ,
 *                      K declined"); the other calls run the native.
 *   J216L_STATS=<n>    a line per function every n calls: calls, declined, mean TSC ticks a call (of whichever path
 *                      ran: with a function's switch off this times the lifted function).
 *   PS3_J216L_CAPTURE=<file>:<addr>:<skip>:<n>  calls skip..skip+n-1 of one function, for natives/spu/bench:
 *                      "J21L", u32 addr, u32 lifted-r3 word0, u32 0, u64 TSC of the lifted call, 128 registers in,
 *                      r3 out (16 bytes), LS in, LS out (both from the lifted function: needs J216L_CHECK or the
 *                      function's native off). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <immintrin.h>

#include "spu_context.h"
#include "spu_helpers.h"
#include "deck_host.h"   /* (mg64) J216L_9DF8_EXACT's default */

#include "nat_v2.h"   /* (cpu-compat 2) the module for processors without AVX2 too: SIMDe + the exact RZ fma */
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

#define J216L_IMAGE 216
#define J213_IMAGE  213                      /* jobmod_8fd02a060da4_ef430 (entry 0x13430) */
#define LSQ         0x3FFF0u
#define CSR_FAST    0xFFC0u                  /* RZ | FZ | DAZ, all exceptions masked, flags clear */
#define NOINL       __attribute__((noinline))

/* ------------------------------------------------------------------ local store access (big-endian words) */
static inline uint32_t RW(const uint8_t* ls, uint32_t q, int i)          /* word i of the quad at q */
{
    uint32_t v; memcpy(&v, ls + (q & LSQ) + 4 * i, 4); return __builtin_bswap32(v);
}
#define BSW _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)
static inline __m128i LQV(const uint8_t* ls, uint32_t q) { return _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(ls + (q & LSQ))), BSW); }
static inline void SQV(uint8_t* ls, uint32_t q, __m128i v) { _mm_storeu_si128((__m128i*)(ls + (q & LSQ)), _mm_shuffle_epi8(v, BSW)); }
static inline u128 U(__m128i v) { u128 r; _mm_storeu_si128((__m128i*)r._u8, v); return r; }
static inline __m128i X(u128 a) { return _mm_loadu_si128((const __m128i*)a._u8); }

/* the image's shuffle patterns the two functions load (checked: a native declines if the LS holds others) */
static const uint8_t PAT_A440[16] = { 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19 };   /* words 1,2,3,0 */
static const uint8_t PAT_A450[16] = { 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23 }; /* words 2,3,0,1 */
static const uint8_t PAT_A5A0[16] = { 4, 5, 6, 7, 8, 9, 10, 11, 0, 1, 2, 3, 0, 1, 2, 3 };          /* words 1,2,0,0 */
static inline int pats_ok(const uint8_t* ls) { return !memcmp(ls + 0xA440, PAT_A440, 16) && !memcmp(ls + 0xA450, PAT_A450, 16); }

/* SPU float compare key: a total order on the SPU's numbers (exponent 0 reads as +0) */
static inline int32_t fkey(uint32_t b)
{
    if (!(b & 0x7F800000u)) b = 0;
    return (int32_t)(b ^ ((uint32_t)((int32_t)b >> 31) >> 1));
}
static inline __m256i fkey8(__m256i b)
{
    b = _mm256_andnot_si256(_mm256_cmpeq_epi32(_mm256_and_si256(b, _mm256_set1_epi32(0x7F800000)), _mm256_setzero_si256()), b);
    return _mm256_xor_si256(b, _mm256_srli_epi32(_mm256_srai_epi32(b, 31), 1));
}
static inline int e255(uint32_t b) { return (b & 0x7F800000u) == 0x7F800000u; }

/* ================================================================== 0x4D80: the polygon sort */
#define S4_MAX 512
typedef struct {
    __m128i ent[S4_MAX];                     /* the list's entry quads (raw LS bytes), in their current order */
    int32_t cnt[S4_MAX];                     /* the count word of each entry's polygon (+0x10 word 0) */
    int32_t kP[S4_MAX];                      /* key of dot(plane, P) */
    int32_t kM[S4_MAX + 8];                  /* key of the running max of dot(plane, placed planes) */
    float x[S4_MAX + 8], y[S4_MAX + 8], z[S4_MAX + 8];
} S4;
static SPU_THREAD_LOCAL S4* t_s4;
static SPU_THREAD_LOCAL int t_why;           /* why the last call declined: 1 float, 2 layout, 3 size, 4 no pick, 5 DMA path */

static inline float FB(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
static inline uint32_t BF(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }

/* one polygon's dot with a plane, lane 0 of the lift's fm + rot1 fa + rot2 fa: (x*px + y*py) + z*pz */
static inline float dot3(float x, float y, float z, float px, float py, float pz) { return (x * px + y * py) + z * pz; }

static NOINL int n4d80(u128* gpr, uint8_t* ls)
{
    const uint32_t L = gpr[4]._u32[0] & LSQ;
    const uint32_t Pq = gpr[3]._u32[0];
    const __m128i hdr = LQV(ls, L);
    const int32_t n = (int32_t)_mm_extract_epi32(hdr, 0);
    const __m128i r3 = _mm_cmpgt_epi32(hdr, _mm_set1_epi32(1));            /* r3 = cgti(LS[r4], 1) */
    if (n <= 1) { gpr[3] = U(r3); return 1; }
    if (n > S4_MAX) { t_why = 3; return 0; }
    if (L + 16u * (uint32_t)(n + 1) > SPU_LS_SIZE) { t_why = 2; return 0; }
    if (!pats_ok(ls)) { t_why = 2; return 0; }
    if (!t_s4 && !(t_s4 = (S4*)_mm_malloc(sizeof(S4), 64))) { t_why = 2; return 0; }
    S4* s = t_s4;
    const uint32_t lo = L, hi = L + 16u * (uint32_t)(n + 1);               /* the list: [lo, hi) */
#define INLIST(q) ((q) >= lo && (q) < hi)
    const uint32_t P = Pq & LSQ;
    if (INLIST(P)) { t_why = 2; return 0; }
    const uint32_t pxb = RW(ls, P, 0), pyb = RW(ls, P, 1), pzb = RW(ls, P, 2);
    if (e255(pxb) | e255(pyb) | e255(pzb)) { t_why = 1; return 0; }
    const float px = FB(pxb), py = FB(pyb), pz = FB(pzb);
    for (int32_t j = 0; j < n; j++) {
        const uint32_t eq = L + 16u * (uint32_t)(j + 1);
        const __m128i raw = _mm_loadu_si128((const __m128i*)(ls + eq));
        s->ent[j] = raw;
        const uint32_t e = __builtin_bswap32((uint32_t)_mm_cvtsi128_si32(raw));
        const uint32_t pa = e & LSQ, ca = (e + 0x10u) & LSQ;
        if (INLIST(pa) || INLIST(ca)) { t_why = 2; return 0; }
        s->cnt[j] = (int32_t)RW(ls, ca, 0);
        const uint32_t xb = RW(ls, pa, 0), yb = RW(ls, pa, 1), zb = RW(ls, pa, 2);
        if (e255(xb) | e255(yb) | e255(zb)) { t_why = 1; return 0; }
        s->x[j] = FB(xb); s->y[j] = FB(yb); s->z[j] = FB(zb);
        s->kM[j] = fkey(0xFFFFFFFFu);
    }
#undef INLIST
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(CSR_FAST);
    for (int32_t j = 0; j < n; j++) s->kP[j] = fkey(BF(dot3(s->x[j], s->y[j], s->z[j], px, py, pz)));
    const int32_t kMAX = fkey(0x7FFFFFFFu);
    int ok = 1;
    for (int32_t i = 0;; i++) {
        int32_t bcnt = 4, bkey = kMAX, best = -1;
        const int32_t* cur = i == 0 ? s->kP : s->kM;
        for (int32_t j = i; j < n; j++) {
            const int32_t c = s->cnt[j];
            if (c > bcnt) continue;
            if (bkey > cur[j] || bcnt > c) { best = j; bcnt = c; bkey = cur[j]; }
        }
        if (best < 0) { ok = 0; t_why = 4; break; }                  /* the lift swaps with the header: not ported */
        if (best != i) {
#define SWP(a, T) { T t_ = s->a[i]; s->a[i] = s->a[best]; s->a[best] = t_; }
            SWP(ent, __m128i) SWP(cnt, int32_t) SWP(kP, int32_t) SWP(kM, int32_t) SWP(x, float) SWP(y, float) SWP(z, float)
#undef SWP
        }
        if (!(n - 1 > i + 1)) break;
        /* the plane now at i joins the placed ones: every later candidate's running max */
        const __m256 qx = _mm256_set1_ps(s->x[i]), qy = _mm256_set1_ps(s->y[i]), qz = _mm256_set1_ps(s->z[i]);
        int32_t j = i + 1;
        for (; j + 8 <= n; j += 8) {
            const __m256 d = _mm256_add_ps(_mm256_add_ps(_mm256_mul_ps(_mm256_loadu_ps(s->x + j), qx),
                                                         _mm256_mul_ps(_mm256_loadu_ps(s->y + j), qy)),
                                           _mm256_mul_ps(_mm256_loadu_ps(s->z + j), qz));
            const __m256i k = fkey8(_mm256_castps_si256(d));
            const __m256i m = _mm256_loadu_si256((const __m256i*)(s->kM + j));
            _mm256_storeu_si256((__m256i*)(s->kM + j), _mm256_max_epi32(m, k));
        }
        for (; j < n; j++) {
            const int32_t k = fkey(BF(dot3(s->x[j], s->y[j], s->z[j], s->x[i], s->y[i], s->z[i])));
            if (k > s->kM[j]) s->kM[j] = k;
        }
    }
    if (_mm_getcsr() & 0x9) { ok = 0; t_why = 1; }                    /* overflow or invalid */
    _mm_setcsr(csr);
    if (!ok) return 0;
    for (int32_t j = 0; j < n; j++) _mm_storeu_si128((__m128i*)(ls + L + 16u * (uint32_t)(j + 1)), s->ent[j]);
    gpr[3] = U(r3);
    return 1;
}

/* ================================================================== 0x9DF8: the plane of a triangle */
#define ROT1(v)  U(_mm_shuffle_epi32(X(v), _MM_SHUFFLE(0, 3, 2, 1)))
#define ROT2(v)  U(_mm_shuffle_epi32(X(v), _MM_SHUFFLE(1, 0, 3, 2)))
#define YZXX(v)  U(_mm_shuffle_epi32(X(v), _MM_SHUFFLE(0, 0, 2, 1)))
#define SPL0(v)  U(_mm_shuffle_epi32(X(v), _MM_SHUFFLE(0, 0, 0, 0)))
static NOINL int n9df8(u128* gpr, uint8_t* ls)
{
    if (!pats_ok(ls) || memcmp(ls + 0xA5A0, PAT_A5A0, 16)) { t_why = 2; return 0; }
    const u128 r4 = gpr[4], r5 = gpr[5], r6 = gpr[6];
    const u128 c05 = spu_ilhu(0x3F00), zero = spu_fsmbi(0x0), cmin = spu_ilhu(0x80), one = spu_ilhu(0x3F80);
    const u128 c01 = spu_iohl(spu_ilhu(0x3DCC), 0xCCCC), c1e4 = spu_iohl(spu_ilhu(0x38D1), 0xB717), sgn = spu_ilhu(0x8000);
    const u128 e2 = spu_fs_lean(r6, r4), e1 = spu_fs_lean(r5, r4);
    const u128 r70 = spu_fm_lean(e2, e2), r72 = spu_fm_lean(e1, e1);
    const u128 r75 = YZXX(e2), r27 = YZXX(e1);
    const u128 r69 = spu_fm_lean(e1, r75);
    const u128 r65 = spu_fa_lean(r70, ROT1(r70)), r67 = spu_fa_lean(r72, ROT1(r72));
    const u128 r61 = spu_fnms_lean(e2, r27, r69);
    const u128 r63 = spu_fa_lean(r65, ROT2(r70)), r64 = spu_fa_lean(r67, ROT2(r72));
    const u128 r18 = YZXX(r61);
    const u128 r42 = SPL0(r63), r44 = SPL0(r64);
    const u128 r57 = spu_fm_lean(r18, r18);
    const u128 r37 = spu_fcgt_lean(r42, cmin), r59 = spu_frsqest(r42);
    const u128 r39 = spu_fcgt_lean(r44, cmin), r60 = spu_frsqest(r44);
    const u128 r47 = spu_fi(r42, r59), r50 = spu_fi(r44, r60);
    const u128 r53 = spu_fa_lean(r57, ROT1(r57));
    const u128 r55 = spu_fm_lean(r47, r47), r56 = spu_fm_lean(r50, r50);
    const u128 r48 = spu_fm_lean(r47, c05), r51 = spu_fm_lean(r50, c05);
    const u128 r52 = spu_fa_lean(r53, ROT2(r57));
    const u128 r46 = spu_fnms_lean(r42, r55, one), r49 = spu_fnms_lean(r44, r56, one);
    const u128 r28 = SPL0(r52);
    const u128 r41 = spu_fma_lean(r46, r48, r47), r43 = spu_fma_lean(r49, r51, r50);
    const u128 r14 = spu_fcgt_lean(r28, cmin), r40 = spu_frsqest(r28);
    const u128 r36 = spu_fm_lean(r41, r42), r38 = spu_fm_lean(r43, r44);
    const u128 r29 = spu_fi(r28, r40);
    const u128 r35 = spu_selb(zero, r36, r37), r34 = spu_selb(zero, r38, r39);
    const u128 r16 = spu_fm_lean(r34, r35);
    const u128 r32 = spu_fm_lean(r29, r29), r13 = spu_fm_lean(r29, c05);
    const u128 r7 = spu_fcgt_lean(c01, r16);
    const u128 r30 = spu_frest(r16);
    const u128 r17 = spu_fnms_lean(r28, r32, one);
    const u128 r11 = spu_fi(r16, r30);
    const u128 r12 = spu_fma_lean(r17, r13, r29);
    const u128 r10 = spu_fnms_lean(r11, r16, one);
    const u128 r4a = spu_selb(zero, spu_fm_lean(r12, r28), r14);
    const u128 r9 = spu_fma_lean(r10, r11, r11);
    const u128 r5a = spu_andc(spu_fm_lean(r9, r4a), sgn);
    const u128 r3a = spu_fcgt_lean(c1e4, r5a);
    if ((r7._u32[0] | r3a._u32[0]) != 0) { gpr[3] = zero; return 1; }
    const u128 w3 = spu_fsmbi(0xF), xyz = spu_fsmbi(0xFFF0);
    const u128 r14b = spu_frest(r4a);
    const u128 r9b = spu_fi(r4a, r14b);
    const u128 r7b = spu_selb(r4, one, w3);
    const u128 r8b = spu_fnms_lean(r9b, r4a, one);
    const u128 r6b = spu_fma_lean(r8b, r9b, r9b);
    const u128 r76 = spu_fm_lean(r6b, r18);
    const u128 r2b = spu_fm_lean(r7b, spu_and(r76, xyz));
    const u128 d = spu_fa_lean(spu_fa_lean(r2b, ROT1(r2b)), ROT2(r2b));
    SQV(ls, gpr[3]._u32[0], X(spu_selb(r76, SPL0(d), w3)));
    gpr[3] = spu_il(1);
    return 1;
}

/* 0x9DF8, equivalent (the default; J216L_9DF8_EXACT=1 runs n9df8 above): the same plane by IEEE sqrt and divide in
 * place of the SPU's estimate + Newton steps. e1 = v1 - v0, e2 = v2 - v0, n = e1 x e2; degenerate (r3 = 0, nothing
 * written) when |e1||e2| < 0.1 or |n| / (|e1||e2|) < 1e-4 (a length of at most FLT_MIN counts as 0, as in the lift);
 * else LS[r3] = (n/|n|, dot(v0, n/|n|)) with lane 3 of the normal replaced by d, r3 = 1. The values agree with the
 * lift to a few ULP (round-to-nearest sqrt vs the SPU's estimate chain); CHECK compares them by tolerance. */
static int s_9df8_exact;
static inline int e255v(__m128 v) { return _mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(_mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7F800000)), _mm_set1_epi32(0x7F800000)))) & 7; }
static NOINL int n9df8f(u128* gpr, uint8_t* ls)
{
    if (s_9df8_exact) return n9df8(gpr, ls);
    const __m128 v0 = _mm_castsi128_ps(X(gpr[4])), v1 = _mm_castsi128_ps(X(gpr[5])), v2 = _mm_castsi128_ps(X(gpr[6]));
    if (e255v(v0) | e255v(v1) | e255v(v2)) { t_why = 1; return 0; }
    const __m128 e1 = _mm_sub_ps(v1, v0), e2 = _mm_sub_ps(v2, v0);
#define YZX(v) _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 0, 2, 1))
#define ZXY(v) _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 1, 0, 2))
    /* the lift's cross product exactly: e1.yzx * e2.zxy rounded, then the SPU's fused fnms of e1.zxy * e2.yzx (one
     * rounding; a separate mul + sub cancels the large products of an axis-aligned triangle far out to 0 where the
     * SPU keeps their low bits) */
    const __m128 n = _mm_fnmadd_ps(ZXY(e1), YZX(e2), _mm_mul_ps(YZX(e1), ZXY(e2)));   /* (cx, cy, cz, .) */
#undef YZX
#undef ZXY
    const __m128 m3 = _mm_castsi128_ps(_mm_setr_epi32(-1, -1, -1, 0));
    const float l1 = _mm_cvtss_f32(_mm_dp_ps(e1, e1, 0x71)), l2 = _mm_cvtss_f32(_mm_dp_ps(e2, e2, 0x71));
    const float ln = _mm_cvtss_f32(_mm_dp_ps(n, n, 0x71));
    const float FMIN = 1.17549435e-38f, FMAX = 3.40282347e+38f;
    if (!(l1 <= FMAX && l2 <= FMAX && ln <= FMAX)) { t_why = 1; return 0; }   /* SSE overflowed where the SPU saturates */
#define SQ(x) _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(x)))
    const float a1 = l1 > FMIN ? SQ(l1) : 0.0f, a2 = l2 > FMIN ? SQ(l2) : 0.0f, an = ln > FMIN ? SQ(ln) : 0.0f;
#undef SQ
    const float p = a2 * a1;
    uint32_t c01b = 0x3DCCCCCCu; float c01; memcpy(&c01, &c01b, 4);           /* the image's 0.1 (ilhu 0x3DCC, iohl 0xCCCC) */
    if (!(p >= c01) || !(an / p >= 1e-4f)) { gpr[3] = spu_fsmbi(0x0); return 1; }
    const __m128 nh = _mm_and_ps(_mm_mul_ps(n, _mm_set1_ps(1.0f / an)), m3);
    const float d = _mm_cvtss_f32(_mm_dp_ps(v0, nh, 0x71));
    const __m128 out = _mm_blend_ps(nh, _mm_set1_ps(d), 8);
    SQV(ls, gpr[3]._u32[0], _mm_castps_si128(out));
    gpr[3] = spu_il(1);
    return 1;
}
/* CHECK by tolerance for the equivalent 9DF8: everything but the plane quad byte-equal, r3 equal, the plane within
 * 4e-6 relative (normal) / 4e-6 * (1 + |d|) (d). Returns 1 equivalent, 0 not, 2 a threshold flip (r3 differs). */
static int tol9df8(const uint8_t* lsn, const uint8_t* lsl, const u128* gin, const u128* r3n, const u128* r3l)
{
    if (r3n->_u32[0] != r3l->_u32[0]) return 2;
    const uint32_t q = gin[3]._u32[0] & LSQ;
    if (memcmp(lsn, lsl, q) || memcmp(lsn + q + 16, lsl + q + 16, SPU_LS_SIZE - q - 16)) return 0;
    if (!r3l->_u32[0]) return !memcmp(lsn + q, lsl + q, 16);
    /* d = v0 . n: an error e in the unit normal moves d by up to e * (|v0x| + |v0y| + |v0z|), so d's bound scales
     * with v0, not with d (a plane through near the origin of a far triangle has |d| << |v0|) */
    float sv = 1.0f;
    for (int i = 0; i < 3; i++) { float c; memcpy(&c, &gin[4]._u32[i], 4); sv += c < 0 ? -c : c; }
    for (int i = 0; i < 4; i++) {
        uint32_t bn, bl; memcpy(&bn, lsn + q + 4 * i, 4); memcpy(&bl, lsl + q + 4 * i, 4);
        bn = __builtin_bswap32(bn); bl = __builtin_bswap32(bl);
        float fn, fl; memcpy(&fn, &bn, 4); memcpy(&fl, &bl, 4);
        const float dl = fn - fl, ad = dl < 0 ? -dl : dl, af = fl < 0 ? -fl : fl;
        const float lim = i < 3 ? 4e-6f : 4e-6f * (sv + af);
        if (!(ad <= lim)) {
            static volatile long s_bad_printed;
            if (__atomic_add_fetch(&s_bad_printed, 1, __ATOMIC_RELAXED) <= 8)
                fprintf(stderr, "[j216l] 9DF8 out of tolerance: lane %d native %.9g lifted %.9g (limit %.3g), v0 sum |.| %.6g\n", i, fn, fl, lim, sv);
            return 0;
        }
    }
    return 1;
}

/* ------------------------------------------------------------------ image 213's 0xFC80: push a 3-word item
 * r3 = the queue block s, r4 = the item q (3 words). If the word at s+8236 is nonzero, the item goes into the array at
 * s+8260 (12 bytes each, the count word at s+8256 then bumped); otherwise the lifted function DMAs it (declined
 * here: a native has no channels). The lift's quad loads, rotates and cwd/shufb inserts are word loads and stores
 * at (address & 0x3FFFC) when s and q are word aligned (they always are; otherwise this declines), in the same
 * order, so overlaps resolve as in the lift. r3 out = r3 + 8236 in every word, as the lift leaves it. */
static inline uint32_t LW(const uint8_t* ls, uint32_t a) { uint32_t v; memcpy(&v, ls + (a & 0x3FFFCu), 4); return __builtin_bswap32(v); }
static inline void SW(uint8_t* ls, uint32_t a, uint32_t v) { v = __builtin_bswap32(v); memcpy(ls + (a & 0x3FFFCu), &v, 4); }
static int nfc80(u128* gpr, uint8_t* ls)
{
    const uint32_t s = gpr[3]._u32[0], q = gpr[4]._u32[0];
    if ((s | q) & 3u) { t_why = 2; return 0; }
    if (!LW(ls, s + 8236u)) { t_why = 5; return 0; }      /* the DMA path */
    const uint32_t n = LW(ls, s + 8256u);
    const uint32_t d = 12u * n + s + 8256u;
    SW(ls, d + 4u, LW(ls, q));
    SW(ls, d + 8u, LW(ls, q + 4u));
    SW(ls, d + 12u, LW(ls, q + 8u));
    SW(ls, s + 8256u, n + 1u);
    gpr[3] = spu_a(gpr[3], spu_il(8236));
    return 1;
}

/* ================================================================== registration, switches, diagnostics */
int spu_native_register(int image_id, uint32_t addr, int (*fn)(spu_context*));
void jobmod_9cb47b0cc0eb_e60c0_spu_func_00004D80(spu_context* ctx);
void jobmod_9cb47b0cc0eb_e60c0_spu_func_00009DF8(spu_context* ctx);
void jobmod_8fd02a060da4_ef430_spu_func_0000FC80(spu_context* ctx);
void jobmod_9cb47b0cc0eb_e60c0_spu_func_000055A0(spu_context* ctx);
void jobmod_9cb47b0cc0eb_e60c0_spu_func_00007C40(spu_context* ctx);
void jobmod_8fd02a060da4_ef430_spu_func_000103B8(spu_context* ctx);
void jobmod_8fd02a060da4_ef430_spu_func_00010C88(spu_context* ctx);

/* the natives that take the context (job216_lift_gen*.inc): the LS through `ls`, masked as the lift masks it */
#define NLQ(a) U(LQV(ls, (uint32_t)(a)))
#define NSQ(a, v) SQV(ls, (uint32_t)(a), X(v))
/* their calls of 0xFC80 / 0x9DF8 / 0x4D80 take those natives directly (no registers stored and reloaded) unless the
 * function's switch is off or a CHECK runs (t_inlift: the lifted callee, as in the lifted reference run) */
static SPU_THREAD_LOCAL int t_inlift;        /* the diag path is running the lifted body: decline */
static int s_dir_fc80 = 1, s_dir_9df8 = 1, s_dir_4d80 = 1;
#define J216L_DIRECT(k, a3, a4, a5, a6) j216l_dir_##k(&(a3), a4, a5, a6, ls)
static inline int j216l_dir_fc80(u128* r3, u128 r4, u128 r5, u128 r6, uint8_t* ls)
{
    (void)r5; (void)r6;
    if (t_inlift || !s_dir_fc80) return 0;
    u128 t[5]; t[3] = *r3; t[4] = r4;
    if (!nfc80(t, ls)) return 0;
    *r3 = t[3]; return 1;
}
static inline int j216l_dir_9df8(u128* r3, u128 r4, u128 r5, u128 r6, uint8_t* ls)
{
    if (t_inlift || !s_dir_9df8) return 0;
    u128 t[7]; t[3] = *r3; t[4] = r4; t[5] = r5; t[6] = r6;
    if (!n9df8f(t, ls)) return 0;
    *r3 = t[3]; return 1;
}
static inline int j216l_dir_4d80(u128* r3, u128 r4, u128 r5, u128 r6, uint8_t* ls)
{
    (void)r5; (void)r6;
    if (t_inlift || !s_dir_4d80) return 0;
    u128 t[5]; t[3] = *r3; t[4] = r4;
    if (!n4d80(t, ls)) return 0;
    *r3 = t[3]; return 1;
}
#include "job216_lift_gen216.inc"
#include "job216_lift_gen213.inc"
#undef NLQ
#undef NSQ

typedef struct {
    int img;
    uint32_t addr;
    const char* tag;
    int (*nat)(u128*, uint8_t*);
    void (*lifted)(spu_context*);
    int on;
    int (*tol)(const uint8_t*, const uint8_t*, const u128*, const u128*, const u128*);   /* CHECK by tolerance, or 0: bytes */
    int (*natc)(spu_context*);               /* a native that takes the context (calls lifted functions), or 0 */
    int r3res;                               /* natc: r3 is a result (CHECK compares it) */
    int defoff;                              /* off unless PS3_NATIVE_J216L_<ADDR>=1 (slower than the lift) */
    volatile long long calls, decl, tsc, chk_n, chk_bad, chk_decl, cap_n, chk_tol, chk_flip, tsc_nat;
} NF;
static NF s_nf[] = {
    { J216L_IMAGE, 0x4D80u, "4D80", n4d80, jobmod_9cb47b0cc0eb_e60c0_spu_func_00004D80, 1 },
    { J216L_IMAGE, 0x9DF8u, "9DF8", n9df8f, jobmod_9cb47b0cc0eb_e60c0_spu_func_00009DF8, 1, tol9df8 },
    { J213_IMAGE,  0xFC80u, "FC80", nfc80, jobmod_8fd02a060da4_ef430_spu_func_0000FC80, 1 },
    { J216L_IMAGE, 0x55A0u, "55A0", 0, jobmod_9cb47b0cc0eb_e60c0_spu_func_000055A0, 1, 0, n55a0, 0 },
    { J216L_IMAGE, 0x7C40u, "7C40", 0, jobmod_9cb47b0cc0eb_e60c0_spu_func_00007C40, 1, 0, p7c40, 0 },
    { J213_IMAGE,  0x103B8u, "103B8", 0, jobmod_8fd02a060da4_ef430_spu_func_000103B8, 1, 0, p103b8, 1, 1 },
    { J213_IMAGE,  0x10C88u, "10C88", 0, jobmod_8fd02a060da4_ef430_spu_func_00010C88, 1, 0, p10c88, 1, 1 },
};
#define NNF ((int)(sizeof s_nf / sizeof s_nf[0]))
static volatile int s_init = -1;             /* -1 not read, 0 all off, 1 on */
static int s_diag, s_check, s_stats;
static FILE* s_cap; static uint32_t s_cap_addr; static long long s_cap_skip, s_cap_cnt; static volatile long s_cap_lock;
static SPU_THREAD_LOCAL uint8_t* t_ls2;
static SPU_THREAD_LOCAL uint8_t* t_ls_in;
static SPU_THREAD_LOCAL uint8_t* t_ls_sv;

static void j216l_init(void)
{
    static volatile long once;
    if (__atomic_exchange_n(&once, 1, __ATOMIC_ACQ_REL)) { while (__atomic_load_n(&s_init, __ATOMIC_ACQUIRE) < 0) _mm_pause(); return; }
    const char* e = getenv("PS3_NATIVE_J216L");
    const int all = !(e && e[0] == '0');
    for (int i = 0; i < NNF; i++) {
        char nm[64]; snprintf(nm, sizeof nm, "PS3_NATIVE_J216L_%s", s_nf[i].tag);
        const char* v = getenv(nm);
        s_nf[i].on = all && (v ? v[0] != '0' : !s_nf[i].defoff);
    }
    /* (mg64) unset: the exact 0x9DF8 on a Steam Deck (edge-gpu's rule there: only exact natives on by default; the
     * "equivalent" one changed 395 of 400 recorded street jobs' output by a last bit, m13rec-216 FULLPUT), v0.6.4's
     * equivalent one elsewhere */
    e = getenv("J216L_9DF8_EXACT"); s_9df8_exact = e && *e ? e[0] == '1' : nat_is_steam_deck();
    s_dir_4d80 = s_nf[0].on; s_dir_9df8 = s_nf[1].on; s_dir_fc80 = s_nf[2].on;
    if (s_9df8_exact) s_nf[1].tol = 0;
    e = getenv("J216L_CHECK"); s_check = e ? (atoi(e) > 0 ? atoi(e) : 1) : 0;
    e = getenv("J216L_STATS"); s_stats = e ? atoi(e) : 0;
    e = getenv("PS3_J216L_CAPTURE");
    if (e && *e) {
        char path[512]; const char* k = strchr(e + 2, ':');
        const size_t pl = k ? (size_t)(k - e) : strlen(e);
        if (pl < sizeof path && k) {
            memcpy(path, e, pl); path[pl] = 0;
            char* q; s_cap_addr = (uint32_t)strtoul(k + 1, &q, 16);
            s_cap_skip = *q == ':' ? (long long)strtoull(q + 1, &q, 10) : 0;
            s_cap_cnt = *q == ':' ? (long long)strtoull(q + 1, &q, 10) : 100;
            s_cap = fopen(path, "wb");
        }
        fprintf(stderr, "[j216l] capture of 0x%X calls %lld..%lld to %s: %s\n", s_cap_addr, s_cap_skip, s_cap_skip + s_cap_cnt - 1, e, s_cap ? "open" : "FAILED");
    }
    s_diag = s_check || s_stats > 0 || s_cap;
    for (int i = 0; i < NNF; i++)
        fprintf(stderr, "[j216l] native 0x%s (image %d): %s\n", s_nf[i].tag, s_nf[i].img, s_nf[i].on ? "on" : "off");
    __atomic_store_n(&s_init, all, __ATOMIC_RELEASE);
}

static NOINL int j216l_diag(spu_context* ctx, NF* f)
{
    const long long i = __atomic_fetch_add(&f->calls, 1, __ATOMIC_RELAXED);
    const int cap = s_cap && f->addr == s_cap_addr && i >= s_cap_skip && i < s_cap_skip + s_cap_cnt;
    const int chk = s_check && f->on && (i % s_check == 0 || cap);
    const int lift_ref = chk || (cap && !f->on);
    u128 g0[128];
    int r;
    unsigned long long dt;
    if (lift_ref || cap) memcpy(g0, ctx->gpr, sizeof g0);
    if (cap && (t_ls_in || (t_ls_in = (uint8_t*)malloc(SPU_LS_SIZE)))) memcpy(t_ls_in, ctx->ls, SPU_LS_SIZE);
    if (chk && f->natc && (t_ls2 || (t_ls2 = (uint8_t*)malloc(SPU_LS_SIZE))) && (t_ls_sv || (t_ls_sv = (uint8_t*)malloc(SPU_LS_SIZE)))) {
        /* the native on the real LS (the lifted TUs address ctx->ls_store), its result kept aside, the LS and the
         * registers put back, then the lifted function; both with the J216L natives inside declined (t_inlift) */
        memcpy(t_ls_sv, ctx->ls, SPU_LS_SIZE);
        t_inlift = 1;
        const unsigned long long tn0 = __rdtsc();
        const int rn = f->natc(ctx);
        __atomic_add_fetch(&f->tsc_nat, (long long)(__rdtsc() - tn0), __ATOMIC_RELAXED);
        u128 gn[128]; memcpy(gn, ctx->gpr, sizeof gn);
        memcpy(t_ls2, ctx->ls, SPU_LS_SIZE);
        memcpy(ctx->ls, t_ls_sv, SPU_LS_SIZE);
        memcpy(ctx->gpr, g0, sizeof g0);
        const unsigned long long t0 = __rdtsc();
        f->lifted(ctx);
        dt = __rdtsc() - t0;
        t_inlift = 0;
        __atomic_add_fetch(&f->chk_n, 1, __ATOMIC_RELAXED);
        if (!rn) __atomic_add_fetch(&f->chk_decl, 1, __ATOMIC_RELAXED);
        else {
            int rb = -1;
            if (memcmp(&gn[0], &ctx->gpr[0], 32)) rb = memcmp(&gn[0], &ctx->gpr[0], 16) ? 0 : 1;
            else if (f->r3res && memcmp(&gn[3], &ctx->gpr[3], 16)) rb = 3;
            else for (int k = 80; k < 128; k++) if (memcmp(&gn[k], &ctx->gpr[k], 16)) { rb = k; break; }
            if (rb >= 0 || memcmp(t_ls2, ctx->ls, SPU_LS_SIZE)) {
                uint32_t a = 0, z = SPU_LS_SIZE, nd = 0;
                while (a < SPU_LS_SIZE && t_ls2[a] == ctx->ls[a]) a++;
                while (z > a && t_ls2[z - 1] == ctx->ls[z - 1]) z--;
                for (uint32_t b = a; b < z; b++) nd += t_ls2[b] != ctx->ls[b];
                if (__atomic_add_fetch(&f->chk_bad, 1, __ATOMIC_RELAXED) <= 8)
                    fprintf(stderr, "[j216l] CHECK %s: call %lld differs: LS %u bytes in 0x%05X..0x%05X (r1 0x%05X), first register r%d "
                            "(native %08X lifted %08X)%s\n", f->tag, i, nd, a, z, g0[1]._u32[0], rb, rb >= 0 ? gn[rb]._u32[0] : 0,
                            rb >= 0 ? ctx->gpr[rb]._u32[0] : 0, f->addr != 0x55A0u ? "" : t_why55 == 1 ? ", the flush (declined)" :
                            t_why55 ? ", declined" : ", the fast path");
            }
        }
        r = 1;
    } else if (chk && !f->natc && (t_ls2 || (t_ls2 = (uint8_t*)malloc(SPU_LS_SIZE)))) {
        memcpy(t_ls2, ctx->ls, SPU_LS_SIZE);
        u128 g[128]; memcpy(g, ctx->gpr, sizeof g);
        const int rn = f->nat(g, t_ls2);
        int tv = 0;
        t_inlift = 1;
        const unsigned long long t0 = __rdtsc();
        f->lifted(ctx);
        dt = __rdtsc() - t0;
        t_inlift = 0;
        __atomic_add_fetch(&f->chk_n, 1, __ATOMIC_RELAXED);
        if (!rn) __atomic_add_fetch(&f->chk_decl, 1, __ATOMIC_RELAXED);
        else if ((memcmp(t_ls2, ctx->ls, SPU_LS_SIZE) || memcmp(&g[3], &ctx->gpr[3], 16)) && f->tol &&
                 (tv = f->tol(t_ls2, ctx->ls, g0, &g[3], &ctx->gpr[3])) != 0) {
            __atomic_add_fetch(tv == 2 ? &f->chk_flip : &f->chk_tol, 1, __ATOMIC_RELAXED);   /* 1: within tolerance */
        } else if (memcmp(t_ls2, ctx->ls, SPU_LS_SIZE) || memcmp(&g[3], &ctx->gpr[3], 16)) {
            uint32_t a = 0; while (a < SPU_LS_SIZE && t_ls2[a] == ctx->ls[a]) a++;
            if (__atomic_add_fetch(&f->chk_bad, 1, __ATOMIC_RELAXED) <= 8)
                fprintf(stderr, "[j216l] CHECK %s: call %lld differs: first LS byte 0x%05X, r3 native %08X lifted %08X\n", f->tag, i, a,
                        g[3]._u32[0], ctx->gpr[3]._u32[0]);
        }
        r = 1;
    } else if (f->on) {
        const unsigned long long t0 = __rdtsc();
        r = f->natc ? f->natc(ctx) : f->nat(ctx->gpr, ctx->ls);
        dt = __rdtsc() - t0;
        if (!r) __atomic_add_fetch(&f->decl, 1, __ATOMIC_RELAXED);
        if (!r && cap) r = -1;                       /* declined: the lifted body runs, not captured */
    } else {
        t_inlift = 1;
        const unsigned long long t0 = __rdtsc();
        f->lifted(ctx);
        dt = __rdtsc() - t0;
        t_inlift = 0;
        r = 1;
    }
    __atomic_add_fetch(&f->tsc, (long long)dt, __ATOMIC_RELAXED);
    if (cap && r == 1 && lift_ref && t_ls_in) {
        while (__atomic_exchange_n(&s_cap_lock, 1, __ATOMIC_ACQUIRE)) _mm_pause();
        const uint32_t h[3] = { f->addr, ctx->gpr[3]._u32[0], 0 };
        fwrite("J21L", 1, 4, s_cap); fwrite(h, 4, 3, s_cap); fwrite(&dt, 8, 1, s_cap);
        fwrite(g0, sizeof g0, 1, s_cap); fwrite(&ctx->gpr[3], 16, 1, s_cap);
        fwrite(t_ls_in, 1, SPU_LS_SIZE, s_cap); fwrite(ctx->ls, 1, SPU_LS_SIZE, s_cap);
        const long long w = __atomic_add_fetch(&f->cap_n, 1, __ATOMIC_RELAXED);
        if (w == s_cap_cnt) { fflush(s_cap); fprintf(stderr, "[j216l] capture: %lld calls of 0x%s written\n", w, f->tag); }
        __atomic_store_n(&s_cap_lock, 0, __ATOMIC_RELEASE);
    }
    if (s_stats && (i + 1) % s_stats == 0)
        fprintf(stderr, "[j216l] %s: %lld calls, %lld declined (last why %d), mean %.0f TSC ticks a call (%s)\n", f->tag, i + 1, f->decl,
                t_why, (double)f->tsc / (double)(i + 1), s_check && f->on ? "CHECK: the lifted time" : f->on ? "native" : "lifted");
    if (s_stats && (i + 1) % s_stats == 0 && f->natc && s_check && f->on && f->chk_n)
        fprintf(stderr, "[j216l] %s: CHECK native runs (callees lifted, as in the lifted run): mean %.0f TSC ticks a call\n", f->tag,
                (double)f->tsc_nat / (double)f->chk_n);
    if (s_stats && (i + 1) % s_stats == 0 && f->addr == 0x55A0u)
        fprintf(stderr, "[j216l] 55A0: %lld calls declined to the lifted function (the buffer flush, or a layout it leaves)\n", s55_slow);
    if (s_check && f->on && (i + 1) % (100000LL * s_check) == 0)
        fprintf(stderr, "[j216l] CHECK %s: %lld compared, %lld differ, %lld declined; %lld byte-different but within tolerance, %lld threshold flips\n",
                f->tag, f->chk_n, f->chk_bad, f->chk_decl, f->chk_tol, f->chk_flip);
    return r < 0 ? 0 : r;
}

static inline int j216l_entry(spu_context* ctx, NF* f)
{
    if (__builtin_expect(s_init < 0, 0)) j216l_init();
    if (__builtin_expect(t_inlift, 0)) return 0;
    if (__builtin_expect(s_diag, 0)) return j216l_diag(ctx, f);
    if (!f->on) return 0;
    return f->natc ? f->natc(ctx) : f->nat(ctx->gpr, ctx->ls);
}
static int e4d80(spu_context* ctx) { return j216l_entry(ctx, &s_nf[0]); }
static int e9df8(spu_context* ctx) { return j216l_entry(ctx, &s_nf[1]); }
static int efc80(spu_context* ctx) { return j216l_entry(ctx, &s_nf[2]); }
static int e55a0(spu_context* ctx) { return j216l_entry(ctx, &s_nf[3]); }
static int e7c40(spu_context* ctx) { return j216l_entry(ctx, &s_nf[4]); }
static int e103b8(spu_context* ctx) { return j216l_entry(ctx, &s_nf[5]); }
static int e10c88(spu_context* ctx) { return j216l_entry(ctx, &s_nf[6]); }
int j216l_run(uint32_t addr, u128* gpr, uint8_t* ls)            /* (the offline bench) */
{
    for (int i = 0; i < NNF; i++) if (s_nf[i].addr == addr && s_nf[i].nat) return s_nf[i].nat(gpr, ls);
    return 0;
}
int j216l_why(void) { return t_why; }
__attribute__((constructor)) static void j216l_register(void)
{
    spu_native_register(J216L_IMAGE, 0x4D80u, e4d80);
    spu_native_register(J216L_IMAGE, 0x9DF8u, e9df8);
    spu_native_register(J213_IMAGE, 0xFC80u, efc80);
    spu_native_register(J216L_IMAGE, 0x55A0u, e55a0);
    spu_native_register(J216L_IMAGE, 0x7C40u, e7c40);
    spu_native_register(J213_IMAGE, 0x103B8u, e103b8);
    spu_native_register(J213_IMAGE, 0x10C88u, e10c88);
}
