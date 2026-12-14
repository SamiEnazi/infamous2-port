/* inFAMOUS 2: job 201 (jobmod_14e77a6441c8_e6ce0, the particle emitters' job) -- its 4-D gradient noise 0x9D98 as
 * plain SIMD C. Game-derived: natives/spu of the port, never the engine. (native/spu2, 2026-12-10)
 *
 * The function (read off the lift with tools/spuemu/sym.py's shadow over a recorded call; every float op below is the
 * lift's own, in its order):
 *   r3 = (x, y, z, w). Per coordinate: fl = |v| < 2^23 ? float(trunc(v)) - (float(trunc(v)) > v) : v (cflts / csflt,
 *   fcmgt, fcgt, selb), f = v - fl (fs), i = int(fl).
 *   16 corners c = (cx, cy, cz, cw) in {0,1}^4: hash h = (iw + cw + perm[(iz + cz + perm[(iy + cy + perm[(ix + cx) & 255])
 *   & 255]) & 255]) & 31 over the permutation words at LS 0xB1D0; gradient = the quad at LS 0xB710 + 16 h; the corner's
 *   value = ((g0 p0 + g1 p1) + g2 p2) + g3 p3 with p = f + (-c) (fa, then fm per lane, then fa in that order).
 *   fade t = (f f f) ((f f) 6 - f 15 [fused fms] + 10), per coordinate.
 *   lerp(a, b, t) = fma(b - a, t, a) [fs, fused fma]: over x, then y, then z, then w, the low corner as a.
 *   r3 = the result in all four words. The only store is the back chain quad at sp - 0x30.
 * Here: the 16 corner products are 16 quads, transposed four at a time so each lane sums its own corner in the same
 * order; the lerps run 8 / 4 / 2 / 1 wide. SPU single precision = SSE under the SPU threads' MXCSR (round toward zero,
 * FTZ, DAZ; checked, else decline), every result's exponent-0 made +0 (the SPU never gives -0 or a denormal), fused
 * fma = FMA3 in the AVX2 module and spu_helpers.h's exact double form in the SSE4.1 one. A result the SPU would
 * represent past FLT_MAX (exponent 255) or an input lane |v| >= 2^23 (or exponent 255) = decline: the lifted function
 * runs, nothing was written. So the bits are the lift's.
 * Checked at every call: the module's offset quads (LS 0xB0C0..0xB19F) are the ones this was read from.
 *
 * PS3_NATIVE_J201N=0: off (the lifted code); default on. PS3_SPU_NATIVE=0: every rewrite off. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <immintrin.h>

#include "spu_context.h"
#include "spu_helpers.h"

int spu_native_register(int image_id, uint32_t addr, int (*fn)(spu_context*));

#define J201N_IMAGE 201                 /* jobmod_14e77a6441c8_e6ce0 */
#define J201N_ADDR  0x9D98u

/* LS 0xB0C0..0xB19F of the module (the corner offsets the lift adds; SPU byte order) */
static const uint8_t k_off[0xE0] = {
    0xBF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xBF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xBF, 0x80, 0x00, 0x00, 0xBF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xBF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xBF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xBF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xBF, 0x80, 0x00, 0x00,
    0xBF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xBF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xBF, 0x80, 0x00, 0x00, 0xBF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xBF, 0x80, 0x00, 0x00, 0xBF, 0x80, 0x00, 0x00, 0xBF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xBF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xBF, 0x80, 0x00, 0x00,
    0xBF, 0x80, 0x00, 0x00, 0xBF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xBF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xBF, 0x80, 0x00, 0x00, 0xBF, 0x80, 0x00, 0x00,
    0xBF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xBF, 0x80, 0x00, 0x00, 0xBF, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xBF, 0x80, 0x00, 0x00, 0xBF, 0x80, 0x00, 0x00, 0xBF, 0x80, 0x00, 0x00 };

#define CSR_SPU 0xE040u                 /* RZ (0x6000) | FTZ (0x8000) | DAZ (0x40) */
#define LSQ     0x3FFF0u

typedef __m128 F;
typedef __m128i I;
#define BSW _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)

/* a result as the SPU has it: exponent 0 -> +0; |bits| folded into the overflow check */
static inline __attribute__((always_inline)) F out(F r, I* acc)
{
    const I v = _mm_castps_si128(r);
    *acc = _mm_max_epu32(*acc, _mm_and_si128(v, _mm_set1_epi32(0x7FFFFFFF)));
    return _mm_castsi128_ps(_mm_andnot_si128(_mm_cmpeq_epi32(_mm_and_si128(v, _mm_set1_epi32(0x7F800000)), _mm_setzero_si128()), v));
}
#define FA(a, b) out(_mm_add_ps((a), (b)), &acc)
#define FS(a, b) out(_mm_sub_ps((a), (b)), &acc)
#define FM(a, b) out(_mm_mul_ps((a), (b)), &acc)
#if defined(__FMA__)
#define FMA(a, b, c) out(_mm_fmadd_ps((a), (b), (c)), &acc)
#define FMS(a, b, c) out(_mm_fmsub_ps((a), (b), (c)), &acc)
#else
#define FMA(a, b, c) out(spu__xfma_rz((a), (b), (c)), &acc)
#define FMS(a, b, c) out(spu__xfma_rz((a), (b), _mm_xor_ps((c), _mm_set1_ps(-0.0f))), &acc)
#endif

static inline __attribute__((always_inline)) uint32_t R32(const uint8_t* ls, uint32_t a)
{
    uint32_t v; memcpy(&v, ls + (a & 0x3FFFCu), 4); return __builtin_bswap32(v);
}

/* the noise of r3; 0 = decline */
static inline __attribute__((always_inline)) int noise(const uint8_t* ls, F x, F* res)
{
    I acc = _mm_setzero_si128();
    const I xb = _mm_castps_si128(x);
    /* |v| < 2^23 in every lane (also excludes exponent 255) */
    if (_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(_mm_and_si128(xb, _mm_set1_epi32(0x7FFFFFFF)), _mm_set1_epi32(0x4AFFFFFF)))))
        return 0;
    const I ti = _mm_cvttps_epi32(x);                     /* cflts(v, 173): trunc (DAZ: a denormal is 0) */
    const F tf = _mm_cvtepi32_ps(ti);                      /* csflt: exact (|t| < 2^23) */
    const F gt = _mm_cmpgt_ps(tf, x);                      /* fcgt (DAZ) */
    const I ii = _mm_add_epi32(ti, _mm_castps_si128(gt)); /* trunc - 1 where trunc > v */
    const F fl = _mm_blendv_ps(tf, _mm_cvtepi32_ps(ii), gt);
    const F f = FS(x, fl);
    uint32_t iv[4]; _mm_storeu_si128((I*)iv, ii);
    /* hashes: a[cx] -> b[cx][cy] -> c[cx][cy][cz] -> h */
    const uint32_t P = 0xB1D0u;
    uint32_t hb[16];                                       /* corner k = cx | cy << 1 | cz << 2 | cw << 3 */
    for (uint32_t cx = 0; cx < 2; cx++) {
        const uint32_t a = R32(ls, P + 4 * ((iv[0] + cx) & 255));
        for (uint32_t cy = 0; cy < 2; cy++) {
            const uint32_t b = R32(ls, P + 4 * ((iv[1] + cy + a) & 255));
            for (uint32_t cz = 0; cz < 2; cz++) {
                const uint32_t c = R32(ls, P + 4 * ((iv[2] + cz + b) & 255));
                hb[cx | cy << 1 | cz << 2] = (iv[3] + c) & 31;
                hb[cx | cy << 1 | cz << 2 | 8] = (iv[3] + 1 + c) & 31;
            }
        }
    }
    /* corner values, four corners per vector: D[q] lane j = corner k = cx | j << 1 with cx = q >> 1, j = cy|cz<<1|cw<<2
     * for q = 0,1: j = 0..3 (q 0) / 4..7 (q 1) of cx = 0; q = 2, 3: the same of cx = 1 */
    F D[4];
    const F m1 = _mm_set1_ps(-1.0f), z = _mm_setzero_ps();
    for (int q = 0; q < 4; q++) {
        const uint32_t cx = (uint32_t)q >> 1;
        F p[4];
        for (int l = 0; l < 4; l++) {
            const uint32_t j = (uint32_t)(q & 1) * 4 + (uint32_t)l, k = cx | j << 1;
            const F off = _mm_setr_ps(cx ? -1.0f : 0.0f, (k & 2) ? -1.0f : 0.0f, (k & 4) ? -1.0f : 0.0f, (k & 8) ? -1.0f : 0.0f);
            const F g = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const I*)(ls + ((0xB710u + 16u * hb[k]) & LSQ))), BSW));
            p[l] = FM(g, FA(f, off));
        }
        (void)m1; (void)z;
        _MM_TRANSPOSE4_PS(p[0], p[1], p[2], p[3]);        /* p[c] lane l = component c of corner l */
        D[q] = FA(FA(FA(p[0], p[1]), p[2]), p[3]);
    }
    /* fade per coordinate */
    const F f2 = FM(f, f);
    const F fd = FM(FM(f2, f), FA(FMS(f2, _mm_set1_ps(6.0f), FM(f, _mm_set1_ps(15.0f))), _mm_set1_ps(10.0f)));
    const F tx = _mm_shuffle_ps(fd, fd, 0x00), ty = _mm_shuffle_ps(fd, fd, 0x55), tz = _mm_shuffle_ps(fd, fd, 0xAA),
            tw = _mm_shuffle_ps(fd, fd, 0xFF);
    /* x: lanes j = cy | cz << 1 | cw << 2 */
    const F X0 = FMA(FS(D[2], D[0]), tx, D[0]), X1 = FMA(FS(D[3], D[1]), tx, D[1]);
    /* y: lanes m = cz | cw << 1 */
    const F Ya = _mm_shuffle_ps(X0, X1, _MM_SHUFFLE(2, 0, 2, 0)), Yb = _mm_shuffle_ps(X0, X1, _MM_SHUFFLE(3, 1, 3, 1));
    const F Y = FMA(FS(Yb, Ya), ty, Ya);
    /* z: lanes n = cw (twice) */
    const F Za = _mm_shuffle_ps(Y, Y, _MM_SHUFFLE(2, 0, 2, 0)), Zb = _mm_shuffle_ps(Y, Y, _MM_SHUFFLE(3, 1, 3, 1));
    const F Z = FMA(FS(Zb, Za), tz, Za);
    /* w */
    const F Wa = _mm_shuffle_ps(Z, Z, 0x00), Wb = _mm_shuffle_ps(Z, Z, 0x55);
    const F r = FMA(FS(Wb, Wa), tw, Wa);
    if (!_mm_testz_si128(_mm_cmpgt_epi32(acc, _mm_set1_epi32(0x7F7FFFFE)), _mm_set1_epi32(-1))) return 0;
    *res = r;
    return 1;
}

static int s_mode = -1;
static volatile long long s_calls, s_decl;
static int j201n_entry(spu_context* ctx)
{
    if (__builtin_expect(s_mode < 0, 0)) {
        const char* e = getenv("PS3_NATIVE_J201N");
        const int m = !(e && e[0] == '0');
        int unset = -1;
        if (__atomic_compare_exchange_n(&s_mode, &unset, m, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            fprintf(stderr, "[j201n] native noise 0x%X (image %d): %s\n", J201N_ADDR, J201N_IMAGE, m ? "on" : "off");
        }
    }
    if (!s_mode) return 0;
    uint8_t* ls = SPU_LS_BASE(ctx);
    const uint32_t sp = ctx->gpr[1]._u32[0];
    F x, r;
    memcpy(&x, &ctx->gpr[3], 16);
    const int why = (sp & 15u) || sp < 0x40u || sp > 0x40000u ? 1 : (_mm_getcsr() & CSR_SPU) != CSR_SPU ? 2 :
                    memcmp(ls + 0xB0C0, k_off, sizeof k_off) ? 3 : !noise(ls, x, &r) ? 4 : 0;
    if (why) {
        const long long d = __atomic_add_fetch(&s_decl, 1, __ATOMIC_RELAXED);
        if (d <= 4 || !(d & 0xFFFF)) fprintf(stderr, "[j201n] declined (%s), %lld so far\n",
                                             why == 1 ? "sp" : why == 2 ? "MXCSR" : why == 3 ? "offset quads" : "range / overflow", d);
        return 0;
    }
    /* the lift's one store: its back chain (r1) at sp - 0x30 */
    _mm_storeu_si128((I*)(ls + ((sp - 0x30u) & LSQ)), _mm_shuffle_epi8(_mm_loadu_si128((const I*)&ctx->gpr[1]), BSW));
    memcpy(&ctx->gpr[3], &r, 16);
    ctx->pc = ctx->gpr[0]._u32[0];
    const long long n = __atomic_add_fetch(&s_calls, 1, __ATOMIC_RELAXED);
    if (!(n & 0x3FFFFFF)) fprintf(stderr,   /* ~2.8M calls/s in the Beast fight: a line every ~20 s, not 680/s */ "[j201n] %lld calls native, %lld declined\n", n, (long long)s_decl);
    return 1;
}

__attribute__((constructor)) static void j201n_register(void)
{
    spu_native_register(J201N_IMAGE, J201N_ADDR, j201n_entry);
}
