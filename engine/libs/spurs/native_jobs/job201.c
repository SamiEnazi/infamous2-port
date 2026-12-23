/* job201.c -- job module 201 (jobmod_14e77a6441c8_e6ce0), the particle emitters, as a PC function on the job runner
 * (wws_njob.h, Track B2): no SPU, no local store, no DMA, no channels. (native/j201, 2026-12-17; the loop came
 * from natives/spu/job201_loop_native.c of native/particles, 2026-12-14, now gone; work/maps/pc-port-design.md 8.3)
 *
 * One job = one emitter for one frame. Input (the descriptor's list load, buffer set 1; its elements end to end):
 *   S, 1024 bytes: the frame's globals (+0x000: the fades, the planes, the camera, now and dt), the effect (+0x140:
 *     what is born and how), its curves (+0x1E0), the emitter (+0x2E0: matrices, counts; this part is written back);
 *   the fade picture, 64 x 36 RGBA (only with S+0x7C); the colliders, 128 bytes each (S+0x3E1 of them);
 *   the birth block, 256 bytes, with its points (16 bytes each) and triangles (12 bytes each) (only with S+0x3B4);
 *   the trail list, S+0x3B8 bytes, 48 each; the living particles, 32 bytes each (S+0x3B0 of them).
 * Work: the frame's matrices; births (0x43A8: a point / box / mesh, speed in a cone, four ways to set the first velocity)
 * and trail particles (0x5498); then ONE loop over all particles, N at a time, each variable one vector across them:
 *   1. dead when birth + life has passed: dropped, the list closes up;
 *   2. size = clamp(a + b t + c t^2) x its own size, t = age / life;
 *   3. velocity through the emitter's matrix, then gravity or drag to a wind with curl noise (nine 4-D noise values);
 *   4. position += dt (velocity + k x the emitter's own motion);
 *   5. S+0x3E1 ellipsoid colliders push it out and bend the velocity;
 *   6. S+0x3E0 collision planes: bounce with a random turn (one at a time: the random numbers have an order);
 *   7. the drawn position is pushed along the view ray; born later than now = not drawn yet;
 *   8. two axes by the emitter's type S+0x274 (0 camera-facing, 1 / 3 / 5 along the velocity, 2 a spinning card, 4 free);
 *   9. outside one of the four planes at S+0xA0 = not drawn;
 *  10. colour (two keys of a gradient), alpha (distance fades, S+0x7C the fade picture, S+0x7D the fog-like ramp);
 *      alpha byte 0 = not drawn;
 *  11. a 36-byte record: the position in the emitter's space, the frame, the axis as 3 halves, the width, the colour and
 *      four halves. ONE record a particle: the quad's corners are made by the GPU.
 * Then the bounds, the order (farthest first with S+0x3E2, the list backwards with S+0x3E3), the room in the frame's
 * vertex buffer (one atomic add) and three writes: the emitter (0x120 bytes), the particles, the records.
 *
 * Floats: plain IEEE singles, rounded toward zero as the SPU rounds (one MXCSR write a job), so rounding does not lean the
 * other way; division and square root are the PC's; without FMA3 a multiply-add rounds twice. Two steps make a last-bit
 * rounding visible in a comparison (tools/spuemu/j201/README.txt has the numbers): the noise's differences divide by 1e-4,
 * and a collider takes every particle into its space and back at world coordinates of 60000 and reads the rest as speed.
 * -DJ201_EXACT=1 (the offline proof only) builds the SPU's own estimates and fused forms: that build equals the lifted job
 * bit for bit, which shows that the steps are right.
 *
 * Built twice: here for SSE4.1, job201_v3.c for AVX2 + FMA3. PS3_PC_J201=0: the lifted job runs. */
#ifndef J201_V3
#define J201_V3 0
#endif
#if J201_V3 && defined(__clang__)
#pragma clang attribute push(__attribute__((target("avx2,fma,sse4.1,bmi,bmi2,popcnt"))), apply_to = function)
#ifndef __FMA__
#define __FMA__ 1
#endif
#endif
#ifndef PS3_GAME_MODULE
#define PS3_GAME_MODULE 1
#endif
#include "../wws_njob.h"
#include "../../../runtime/spu/spu_helpers.h"
#include <stdlib.h>
#include <string.h>
#include <immintrin.h>

#ifndef J201_EXACT
#define J201_EXACT 0
#endif
#if defined(__clang__)
#pragma clang fp contract(off)
#endif
#if defined(_WIN32)
#define J201_TLS __declspec(thread)
#else
#define J201_TLS __thread
#endif
#define AI static inline __attribute__((always_inline))

/* ------------------------------------------------------------------------------------------ four lanes */
typedef __m128 F4;
typedef __m128i I4;
#define BSW4 _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12)
AI I4 lq(const uint8_t* p) { return _mm_shuffle_epi8(_mm_loadu_si128((const I4*)p), BSW4); }
AI void sq(uint8_t* p, I4 v) { _mm_storeu_si128((I4*)p, _mm_shuffle_epi8(v, BSW4)); }
AI uint32_t R32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
AI void P32(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }
AI void P16(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
AI float BF(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }
AI uint32_t FB(float f) { uint32_t v; memcpy(&v, &f, 4); return v; }
#if J201_EXACT
AI F4 z4(F4 r) { const I4 v = _mm_castps_si128(r); return _mm_castsi128_ps(_mm_andnot_si128(_mm_cmpeq_epi32(_mm_and_si128(v, _mm_set1_epi32(0x7F800000)), _mm_setzero_si128()), v)); }
AI F4 add4(F4 a, F4 b) { return z4(_mm_add_ps(a, b)); }
AI F4 sub4(F4 a, F4 b) { return z4(_mm_sub_ps(a, b)); }
AI F4 mul4(F4 a, F4 b) { return z4(_mm_mul_ps(a, b)); }
AI F4 fma4(F4 a, F4 b, F4 c) { return z4(spu__xfma_rz(a, b, c)); }
AI F4 fnms4(F4 a, F4 b, F4 c) { return z4(spu__xfma_rz(_mm_xor_ps(a, _mm_set1_ps(-0.0f)), b, c)); }
AI F4 rcp4(F4 x)
{
    const u128 u = spu__xs(_mm_castps_si128(x));
    const F4 r = _mm_castsi128_ps(spu__xl(spu_fi(u, spu_frest(u))));
    return fma4(fnms4(r, x, _mm_set1_ps(1.0f)), r, r);
}
AI F4 rsq4(F4 x)
{
    const u128 u = spu__xs(_mm_castps_si128(x));
    const F4 r = _mm_castsi128_ps(spu__xl(spu_fi(u, spu_frsqest(u))));
    return fma4(fnms4(x, mul4(r, r), _mm_set1_ps(1.0f)), mul4(r, _mm_set1_ps(0.5f)), r);
}
#else
AI F4 add4(F4 a, F4 b) { return _mm_add_ps(a, b); }
AI F4 sub4(F4 a, F4 b) { return _mm_sub_ps(a, b); }
AI F4 mul4(F4 a, F4 b) { return _mm_mul_ps(a, b); }
#if J201_V3
AI F4 fma4(F4 a, F4 b, F4 c) { return _mm_fmadd_ps(a, b, c); }
AI F4 fnms4(F4 a, F4 b, F4 c) { return _mm_fnmadd_ps(a, b, c); }
#else
AI F4 fma4(F4 a, F4 b, F4 c) { return _mm_add_ps(_mm_mul_ps(a, b), c); }
AI F4 fnms4(F4 a, F4 b, F4 c) { return _mm_sub_ps(c, _mm_mul_ps(a, b)); }
#endif
#endif

AI F4 sp4(F4 v, int k) { return k == 0 ? _mm_shuffle_ps(v, v, 0x00) : k == 1 ? _mm_shuffle_ps(v, v, 0x55) : k == 2 ? _mm_shuffle_ps(v, v, 0xAA) : _mm_shuffle_ps(v, v, 0xFF); }
#if !J201_EXACT
AI F4 rcp4(F4 x) { return _mm_min_ps(_mm_div_ps(_mm_set1_ps(1.0f), x), _mm_set1_ps(0x1.fffffep127f)); }
AI F4 rsq4(F4 x) { return _mm_min_ps(_mm_div_ps(_mm_set1_ps(1.0f), _mm_sqrt_ps(x)), _mm_set1_ps(0x1.fffffep127f)); }
#endif

/* ------------------------------------------------------------------------------------------ N lanes */
#if J201_V3 && !J201_EXACT
#define J201_N 8
typedef __m256 V;
typedef __m256i VI;
#define VADD _mm256_add_ps
#define VSUB _mm256_sub_ps
#define VMUL _mm256_mul_ps
#define VFMA _mm256_fmadd_ps
#define VFNMS _mm256_fnmadd_ps
#define VSET _mm256_set1_ps
#define VGT(a, b) _mm256_cmp_ps((a), (b), _CMP_GT_OQ)
#define VSEL(a, b, m) _mm256_blendv_ps((a), (b), (m))      /* m ? b : a */
#define VAND _mm256_and_ps
#define VOR _mm256_or_ps
#define VANDN _mm256_andnot_ps                              /* ~a & b */
#define VXOR _mm256_xor_ps
#define VZERO _mm256_setzero_ps()
#define VMASK _mm256_movemask_ps
#define VLD _mm256_loadu_ps
#define VST _mm256_storeu_ps
#define VABS(a) VAND((a), _mm256_castsi256_ps(_mm256_set1_epi32(0x7FFFFFFF)))
#define VFI _mm256_castps_si256
#define VIF _mm256_castsi256_ps
#define VTOI _mm256_cvttps_epi32
#define VTOF _mm256_cvtepi32_ps
#define VIS _mm256_set1_epi32
#define VIADD _mm256_add_epi32
#define VISUB _mm256_sub_epi32
#define VIAND _mm256_and_si256
#define VIANDN _mm256_andnot_si256
#define VIOR _mm256_or_si256
#define VIEQ _mm256_cmpeq_epi32
#define VIGT _mm256_cmpgt_epi32
#define VISHL _mm256_slli_epi32
#define VISHR _mm256_srli_epi32
#define VISAR _mm256_srai_epi32
#define VISEL(a, b, m) _mm256_blendv_epi8((a), (b), (m))
#define VILD(p) _mm256_loadu_si256((const VI*)(p))
#define VIST(p, v) _mm256_storeu_si256((VI*)(p), (v))
#define VMIN _mm256_min_ps
AI V vrcp(V x) { return VMIN(_mm256_div_ps(VSET(1.0f), x), VSET(0x1.fffffep127f)); }
AI V vrsq(V x) { return VMIN(_mm256_div_ps(VSET(1.0f), _mm256_sqrt_ps(x)), VSET(0x1.fffffep127f)); }
#else
#define J201_N 4
typedef F4 V;
typedef I4 VI;
#define VADD add4
#define VSUB sub4
#define VMUL mul4
#define VFMA fma4
#define VFNMS fnms4
#define VSET _mm_set1_ps
#define VGT _mm_cmpgt_ps
#define VSEL(a, b, m) _mm_blendv_ps((a), (b), (m))
#define VAND _mm_and_ps
#define VOR _mm_or_ps
#define VANDN _mm_andnot_ps
#define VXOR _mm_xor_ps
#define VZERO _mm_setzero_ps()
#define VMASK _mm_movemask_ps
#define VLD _mm_loadu_ps
#define VST _mm_storeu_ps
#define VABS(a) VAND((a), _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF)))
#define VFI _mm_castps_si128
#define VIF _mm_castsi128_ps
#define VTOI _mm_cvttps_epi32
#define VTOF _mm_cvtepi32_ps
#define VIS _mm_set1_epi32
#define VIADD _mm_add_epi32
#define VISUB _mm_sub_epi32
#define VIAND _mm_and_si128
#define VIANDN _mm_andnot_si128
#define VIOR _mm_or_si128
#define VIEQ _mm_cmpeq_epi32
#define VIGT _mm_cmpgt_epi32
#define VISHL _mm_slli_epi32
#define VISHR _mm_srli_epi32
#define VISAR _mm_srai_epi32
#define VISEL(a, b, m) _mm_blendv_epi8((a), (b), (m))
#define VILD(p) _mm_loadu_si128((const VI*)(p))
#define VIST(p, v) _mm_storeu_si128((VI*)(p), (v))
#define VMIN _mm_min_ps
#define vrcp rcp4
#define vrsq rsq4
#endif
#define N J201_N

typedef struct { V x, y, z; } V3;
typedef struct { V c[3][4]; } M34;                          /* column k = the k-th quad, row = its word; c[row][k] */

AI V dot3(V3 a, V3 b) { return VADD(VADD(VMUL(a.x, b.x), VMUL(a.y, b.y)), VMUL(a.z, b.z)); }
AI V vclamp01(V x) { const V o = VSET(1.0f), z = VZERO; x = VSEL(x, o, VGT(x, o)); return VSEL(z, x, VGT(x, z)); }
/* q0 x + q1 y + q2 z [+ q3], in the job's order: the product, then two fused adds */
AI V3 mrot(const M34* m, V3 p)
{
    V3 r;
    r.x = VFMA(m->c[0][2], p.z, VFMA(m->c[0][1], p.y, VMUL(m->c[0][0], p.x)));
    r.y = VFMA(m->c[1][2], p.z, VFMA(m->c[1][1], p.y, VMUL(m->c[1][0], p.x)));
    r.z = VFMA(m->c[2][2], p.z, VFMA(m->c[2][1], p.y, VMUL(m->c[2][0], p.x)));
    return r;
}
AI V3 mpt(const M34* m, V3 p) { V3 r = mrot(m, p); r.x = VADD(r.x, m->c[0][3]); r.y = VADD(r.y, m->c[1][3]); r.z = VADD(r.z, m->c[2][3]); return r; }
AI void mset(M34* m, int k, const float* q) { for (int r = 0; r < 3; r++) m->c[r][k] = VSET(q[r]); }

/* the job's half -> float (0xAC40): no denormals, no exponent 31 */
AI VI half_up(VI h)
{
    const VI w = VISHL(h, 16), s = VIANDN(VIS(0x70000000), VISAR(w, 3));
    return VIADD(s, VIANDN(VIEQ(VIAND(w, VIS(0x7FFFFFFF)), VIS(0)), VIS(0x38000000)));
}
AI uint32_t half_up1(uint32_t h)
{
    const int32_t w = (int32_t)(h << 16);
    return ((uint32_t)(w >> 3) & ~0x70000000u) + ((w & 0x7FFFFFFF) ? 0x38000000u : 0u);
}
/* float -> half (0xAC00 / 0xAC70): truncated, 0 below 2^-15, 0x7BFF from 2^16 on */
AI VI half_dn(V x)
{
    const VI b = VFI(x), hi = VISHR(b, 16), mag = VIAND(hi, VIS(0x7FFF));
    VI v = VIAND(VISHR(VISUB(b, VIS(0x38000000)), 13), VIS(0xFFFF));
    v = VISEL(v, VIS(0x7BFF), VIGT(mag, VIS(0x477F)));
    v = VIOR(VIAND(v, VIS(0x7FFF)), VIAND(hi, VIS(0x8000)));
    return VIANDN(VIGT(VIS(0x3800), mag), v);
}

/* ------------------------------------------------------------------------------------------ the curl noise (0xA418) */
/* The differences below divide by a step of 1e-4, so a rounding in the last bit of a noise value is 1e-3 in the wind; the
 * multiply-add is the processor's (fused with FMA3, rounded twice without). */
/* Perlin's published permutation, and the 32 gradients (x, y, z, time) */
static const uint8_t s_perm[256] = {
    151, 160, 137, 91, 90, 15, 131, 13, 201, 95, 96, 53, 194, 233, 7, 225, 140, 36, 103, 30, 69, 142, 8, 99,
    37, 240, 21, 10, 23, 190, 6, 148, 247, 120, 234, 75, 0, 26, 197, 62, 94, 252, 219, 203, 117, 35, 11, 32,
    57, 177, 33, 88, 237, 149, 56, 87, 174, 20, 125, 136, 171, 168, 68, 175, 74, 165, 71, 134, 139, 48, 27, 166,
    77, 146, 158, 231, 83, 111, 229, 122, 60, 211, 133, 230, 220, 105, 92, 41, 55, 46, 245, 40, 244, 102, 143, 54,
    65, 25, 63, 161, 1, 216, 80, 73, 209, 76, 132, 187, 208, 89, 18, 169, 200, 196, 135, 130, 116, 188, 159, 86,
    164, 100, 109, 198, 173, 186, 3, 64, 52, 217, 226, 250, 124, 123, 5, 202, 38, 147, 118, 126, 255, 82, 85, 212,
    207, 206, 59, 227, 47, 16, 58, 17, 182, 189, 28, 42, 223, 183, 170, 213, 119, 248, 152, 2, 44, 154, 163, 70,
    221, 153, 101, 155, 167, 43, 172, 9, 129, 22, 39, 253, 19, 98, 108, 110, 79, 113, 224, 232, 178, 185, 112, 104,
    218, 246, 97, 228, 251, 34, 242, 193, 238, 210, 144, 12, 191, 179, 162, 241, 81, 51, 145, 235, 249, 14, 239, 107,
    49, 192, 214, 31, 181, 199, 106, 157, 184, 84, 204, 176, 115, 121, 50, 45, 127, 4, 150, 254, 138, 236, 205, 93,
    222, 114, 67, 29, 24, 72, 243, 141, 128, 195, 78, 66, 215, 61, 156, 180 };
#define G4(a, b, c, d) { a, b, c, d }
static const float s_grad[32][4] __attribute__((aligned(16))) = {
    G4(0, -1, -1, -1), G4(0, -1, -1, 1), G4(0, -1, 1, -1), G4(0, -1, 1, 1),
    G4(0, 1, -1, -1), G4(0, 1, -1, 1), G4(0, 1, 1, -1), G4(0, 1, 1, 1),
    G4(-1, -1, 0, -1), G4(-1, 1, 0, -1), G4(1, -1, 0, -1), G4(1, 1, 0, -1),
    G4(-1, -1, 0, 1), G4(-1, 1, 0, 1), G4(1, -1, 0, 1), G4(1, 1, 0, 1),
    G4(-1, 0, -1, -1), G4(1, 0, -1, -1), G4(-1, 0, -1, 1), G4(1, 0, -1, 1),
    G4(-1, 0, 1, -1), G4(1, 0, 1, -1), G4(-1, 0, 1, 1), G4(1, 0, 1, 1),
    G4(0, -1, -1, 0), G4(0, -1, -1, 0), G4(0, -1, 1, 0), G4(0, -1, 1, 0),
    G4(0, 1, -1, 0), G4(0, 1, -1, 0), G4(0, 1, 1, 0), G4(0, 1, 1, 0) };
#undef G4
typedef struct { int32_t i[4]; F4 G[4][4]; int ok; } Cell;
AI void cell_read(Cell* c)
{
#define PM(k) ((uint32_t)s_perm[(uint32_t)(k) & 255u])
    uint32_t hb[16];
    for (uint32_t cx = 0; cx < 2; cx++) {
        const uint32_t a = PM((uint32_t)c->i[0] + cx);
        for (uint32_t cy = 0; cy < 2; cy++) {
            const uint32_t b = PM((uint32_t)c->i[1] + cy + a);
            for (uint32_t cz = 0; cz < 2; cz++) {
                const uint32_t d = PM((uint32_t)c->i[2] + cz + b);
                hb[cx | cy << 1 | cz << 2] = ((uint32_t)c->i[3] + d) & 31u;
                hb[cx | cy << 1 | cz << 2 | 8] = ((uint32_t)c->i[3] + 1u + d) & 31u;
            }
        }
    }
#undef PM
    for (uint32_t q = 0; q < 4; q++) {
        F4 g[4];
        for (uint32_t l = 0; l < 4; l++) {
            const uint32_t j = (q & 1u) * 4u + l, k = (q >> 1) | j << 1;
            g[l] = _mm_load_ps(s_grad[hb[k]]);
        }
        _MM_TRANSPOSE4_PS(g[0], g[1], g[2], g[3]);
        for (int k = 0; k < 4; k++) c->G[q][k] = g[k];
    }
    c->ok = 1;
}
/* one noise value (0x9D98) with the cell kept from the call before when it is the same */
AI F4 noise1(F4 x, Cell* c)
{
    const I4 ti = _mm_cvttps_epi32(x);
    const F4 tf = _mm_cvtepi32_ps(ti), gt = _mm_cmpgt_ps(tf, x);
    const I4 ii = _mm_add_epi32(ti, _mm_castps_si128(gt));
    const F4 f = sub4(x, _mm_cvtepi32_ps(ii));
    if (!c->ok || _mm_movemask_epi8(_mm_cmpeq_epi32(ii, _mm_loadu_si128((const I4*)c->i))) != 0xFFFF) {
        _mm_storeu_si128((I4*)c->i, ii);
        cell_read(c);
    }
    const F4 f1 = add4(f, _mm_set1_ps(-1.0f));
#define SP(v, k) _mm_shuffle_ps((v), (v), (k) * 0x55)
    const F4 y = _mm_unpacklo_ps(SP(f, 1), SP(f1, 1));      /* lanes cy = 0 1 0 1 */
    const F4 z = _mm_shuffle_ps(f, f1, 0xAA);               /* lanes cz = 0 0 1 1 */
    const F4 X0 = SP(f, 0), X1 = SP(f1, 0), W0 = SP(f, 3), W1 = SP(f1, 3);
#define CORNERS(q, X, W) add4(add4(add4(mul4(c->G[q][0], X), mul4(c->G[q][1], y)), mul4(c->G[q][2], z)), mul4(c->G[q][3], W))
    const F4 D0 = CORNERS(0, X0, W0), D1 = CORNERS(1, X0, W1), D2 = CORNERS(2, X1, W0), D3 = CORNERS(3, X1, W1);
#undef CORNERS
    const F4 f2 = mul4(f, f);
    const F4 t = mul4(mul4(f2, f), add4(
                      fma4(f2, _mm_set1_ps(6.0f), _mm_xor_ps(mul4(f, _mm_set1_ps(15.0f)), _mm_set1_ps(-0.0f))),
                      _mm_set1_ps(10.0f)));
    const F4 tx = SP(t, 0), ty = SP(t, 1), tz = SP(t, 2), tw = SP(t, 3);
#undef SP
    const F4 A0 = fma4(sub4(D2, D0), tx, D0), A1 = fma4(sub4(D3, D1), tx, D1);
    const F4 Ya = _mm_shuffle_ps(A0, A1, _MM_SHUFFLE(2, 0, 2, 0)), Yb = _mm_shuffle_ps(A0, A1, _MM_SHUFFLE(3, 1, 3, 1));
    const F4 Y = fma4(sub4(Yb, Ya), ty, Ya);
    const F4 Za = _mm_shuffle_ps(Y, Y, _MM_SHUFFLE(2, 0, 2, 0)), Zb = _mm_shuffle_ps(Y, Y, _MM_SHUFFLE(3, 1, 3, 1));
    const F4 Z = fma4(sub4(Zb, Za), tz, Za);              /* two lanes, then one, are read from here on */
    const F4 Wa = _mm_shuffle_ps(Z, Z, 0x00), Wb = _mm_shuffle_ps(Z, Z, 0x55);
    return fma4(sub4(Wb, Wa), tw, Wa);
}
/* 0xA418: the curl of three noise fields by forward differences (step 1e-4, x 10000) at p = (x, y, z, time) */
static void curl(F4 p, float out[3])
{
    const F4 e = _mm_set_ss(BF(0x38D1B717u));
    const F4 ex = e, ey = _mm_shuffle_ps(e, e, _MM_SHUFFLE(1, 1, 0, 1)), ez = _mm_shuffle_ps(e, e, _MM_SHUFFLE(1, 0, 1, 1));
    const F4 p1 = add4(p, _mm_set1_ps(100.0f)), p2 = add4(p, _mm_set1_ps(200.0f));
    Cell c;
    c.ok = 0; const F4 a0 = noise1(p, &c), a0z = noise1(add4(p, ez), &c), a0y = noise1(add4(p, ey), &c);
    c.ok = 0; const F4 b0 = noise1(p1, &c), b0x = noise1(add4(p1, ex), &c), b0z = noise1(add4(p1, ez), &c);
    c.ok = 0; const F4 c0 = noise1(p2, &c), c0y = noise1(add4(p2, ey), &c), c0x = noise1(add4(p2, ex), &c);
    const F4 k = _mm_set_ss(BF(0x461C4000u));
    _mm_store_ss(out + 0, mul4(sub4(sub4(c0y, c0), sub4(b0z, b0)), k));
    _mm_store_ss(out + 1, mul4(sub4(sub4(a0z, a0), sub4(c0x, c0)), k));
    _mm_store_ss(out + 2, mul4(sub4(sub4(b0x, b0), sub4(a0y, a0)), k));
}

/* ------------------------------------------------------------------------------------------ the job's state */
typedef struct { F4 c[4]; } Mx;                              /* four columns; w is not used */
struct Key { int32_t k; uint32_t i; };
typedef struct {
    uint8_t S[0x400] __attribute__((aligned(16)));           /* as in guest memory: its last 0x120 bytes are the output */
    uint32_t W[0x100];                                       /* the same words in the PC's order */
    Mx inv;                                                  /* the emitter's space -> the world */
    Mx cfwd[32], cinv[32];                                   /* the colliders in the world, their inverses */
    wws_njob* nj;
    uint32_t fb, bad_ea, bad_size;
    struct { uint32_t off, ea, size; } el[48];               /* the input list: offset in the job's layout, EA, bytes */
    uint32_t nel, end;
    /* the random numbers (0xB008 / 0xAEB8): a 32-entry shuffled linear generator, seeded by the emitter each frame */
    uint32_t rs, ry, rtab[32]; int rok;
    /* buffers that only grow */
    uint8_t *born, *out, *rec, *srt, *dcp, *dcr, *tmp[6];
    struct Key* key;
    uint32_t cap, capt[6];
} J;
enum { FB_BUF = 1, FB_EA = 2, FB_SIZE = 4, FB_MESH = 8, FB_NOMEM = 16, FB_TRAIL = 32 };
static const char* const s_reasons[] = { "BUF", "EA", "SIZE", "MESH", "NOMEM", "TRAIL", NULL };

AI uint32_t H16(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }
#define WF(o) BF(j->W[(o) >> 2])
AI F4 LF(const uint8_t* p) { return _mm_castsi128_ps(lq(p)); }
#define SQF(o) LF(j->S + (o))
AI F4 one4(void) { return _mm_set1_ps(1.0f); }
AI float lane0(F4 v) { return _mm_cvtss_f32(v); }
AI F4 neg4(F4 v) { return _mm_xor_ps(v, _mm_set1_ps(-0.0f)); }
/* the dot product of x, y, z in all four lanes */
AI F4 d3(F4 a, F4 b) { const F4 q = mul4(a, b); return sp4(add4(add4(q, sp4(q, 1)), sp4(q, 2)), 0); }
#define YZX(v) _mm_shuffle_ps((v), (v), _MM_SHUFFLE(0, 0, 2, 1))
AI F4 cross(F4 a, F4 b) { const F4 r = fnms4(b, YZX(a), mul4(a, YZX(b))); return YZX(r); }
AI F4 rot4(const Mx* m, F4 p) { return fma4(m->c[2], sp4(p, 2), fma4(m->c[1], sp4(p, 1), mul4(m->c[0], sp4(p, 0)))); }
AI F4 pt4(const Mx* m, F4 p) { return add4(rot4(m, p), m->c[3]); }
#define EPS30 _mm_set1_ps(BF(0x0DA2425Fu))
AI F4 norm_or(F4 v, F4 d) { const F4 q = d3(v, v); return _mm_blendv_ps(d, mul4(v, rsq4(q)), _mm_cmpgt_ps(q, EPS30)); }
/* the inverse of an affine matrix: cofactors over the determinant */
static Mx inverse(const Mx* m)
{
    const F4 a = m->c[0], b = m->c[1], c = m->c[2], t = neg4(m->c[3]);
    const F4 ab = cross(a, b), ca = cross(c, a), bc = cross(b, c), rd = rcp4(d3(ab, c)), z = _mm_setzero_ps();
    const F4 l0 = _mm_unpacklo_ps(bc, ab), l1 = _mm_unpacklo_ps(ca, z), h0 = _mm_unpackhi_ps(bc, ab), h1 = _mm_unpackhi_ps(ca, z);
    Mx q, r;
    q.c[0] = _mm_unpacklo_ps(l0, l1); q.c[1] = _mm_unpackhi_ps(l0, l1); q.c[2] = _mm_unpacklo_ps(h0, h1);
    for (int k = 0; k < 3; k++) r.c[k] = mul4(q.c[k], rd);
    r.c[3] = mul4(rot4(&q, t), rd);
    return r;
}
AI Mx cols(const uint8_t* p) { Mx m; for (int k = 0; k < 4; k++) m.c[k] = LF(p + 16 * k); return m; }
/* three rows of four in memory */
AI Mx rows(const uint8_t* p)
{
    F4 a = LF(p), b = LF(p + 16), c = LF(p + 32), d = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f);
    _MM_TRANSPOSE4_PS(a, b, c, d);
    Mx m = { { a, b, c, d } };
    return m;
}
AI Mx mulm(const Mx* a, const Mx* b)
{
    Mx r;
    for (int k = 0; k < 3; k++) r.c[k] = rot4(a, b->c[k]);
    r.c[3] = pt4(a, b->c[3]);
    return r;
}

/* ------------------------------------------------------------------------------------------ random numbers */
static __attribute__((noinline)) void rnd_fill(J* j)
{
    uint32_t x = j->rs;
    for (int k = 0; k < 8; k++) x = x * 0x19660Du + 0x3C6EF35Fu;
    for (int k = 0; k < 32; k++) j->rtab[k] = x = x * 0x19660Du + 0x3C6EF35Fu;
    j->rs = x; j->ry = x; j->rok = 1;
}
AI uint32_t rnd(J* j)                                        /* 30 bits */
{
    if (__builtin_expect(!j->rok, 0)) rnd_fill(j);
    const uint32_t k = j->ry & 31u, y = j->rtab[k];
    j->rs = j->rs * 0x19660Du + 0x3C6EF35Fu;
    j->rtab[k] = j->rs; j->ry = y;
    return y & 0x3FFFFFFFu;
}
AI F4 rnd01(J* j) { return mul4(_mm_cvtepi32_ps(_mm_set1_epi32((int32_t)rnd(j))), _mm_set1_ps(0x1p-30f)); }
AI F4 between(J* j, float a, float b) { const F4 va = _mm_set1_ps(a); return fma4(sub4(_mm_set1_ps(b), va), rnd01(j), va); }
AI uint32_t half1(F4 v)                                      /* float -> half, the job's way (half_dn) */
{
    const uint32_t b = FB(lane0(v)), hi = b >> 16, mag = hi & 0x7FFFu;
    if (mag < 0x3800u) return 0;
    const uint32_t m = mag > 0x477Fu ? 0x7BFFu : ((b - 0x38000000u) >> 13) & 0x7FFFu;
    return m | (hi & 0x8000u);
}

/* ------------------------------------------------------------------------------------------ births (0x43A8) */
/* sine and cosine of an angle (0xAAD0) */
AI void sincos1(F4 x, F4* s, F4* c)
{
    const F4 q = mul4(add4(x, _mm_set1_ps(BF(0x3FC90FDAu))), _mm_set1_ps(BF(0x3EA2F983u)));
    const I4 n = _mm_add_epi32(_mm_cvttps_epi32(q), _mm_castps_si128(_mm_cmpgt_ps(_mm_setzero_ps(), q)));
    const F4 odd = _mm_castsi128_ps(_mm_slli_epi32(n, 31));
    const F4 r = _mm_xor_ps(fma4(_mm_cvtepi32_ps(n), _mm_set1_ps(BF(0xC0490FDAu)), x), odd);
    const F4 r2 = mul4(r, r), r3 = mul4(r, r2), r5 = mul4(r2, r3), r7 = mul4(r2, r5);
    F4 v = fma4(r5, _mm_set1_ps(BF(0x3C08873Du)), fma4(r3, _mm_set1_ps(BF(0xBE2AAAA3u)), r));
    v = fma4(r7, mul4(r2, _mm_set1_ps(BF(0x362E9C13u))), fma4(r7, _mm_set1_ps(BF(0xB94FB21Fu)), v));
    v = _mm_blendv_ps(v, one4(), _mm_cmpgt_ps(v, one4()));
    v = _mm_blendv_ps(v, _mm_set1_ps(-1.0f), _mm_cmpgt_ps(_mm_set1_ps(-1.0f), v));
    const F4 c2 = fnms4(v, v, one4());
#if J201_EXACT
    const u128 u = spu__xs(_mm_castps_si128(c2));
    const F4 e = _mm_castsi128_ps(spu__xl(spu_fi(u, spu_frsqest(u)))), m = mul4(e, c2);
    const F4 w = _mm_and_ps(fma4(fnms4(e, m, _mm_set1_ps(BF(0x3F800001u))), mul4(m, _mm_set1_ps(0.5f)), m), _mm_cmpgt_ps(c2, _mm_setzero_ps()));
#else
    const F4 w = _mm_sqrt_ps(_mm_max_ps(c2, _mm_setzero_ps()));
#endif
    *s = v; *c = _mm_xor_ps(w, odd);
}
/* out of an ellipsoid (0x4280) */
static F4 push_out(F4 p, const Mx* fwd, const Mx* inv)
{
    F4 q = pt4(inv, p);
    const F4 d2 = d3(q, q);
    const F4 len = _mm_and_ps(mul4(rsq4(d2), d2), _mm_cmpgt_ps(d2, _mm_set1_ps(BF(0x00800000u))));
    const F4 in = _mm_and_ps(_mm_cmpgt_ps(one4(), len), _mm_cmpgt_ps(len, _mm_set1_ps(BF(0x38D1B717u))));
    q = _mm_blendv_ps(q, mul4(rcp4(len), q), in);
    return pt4(fwd, q);
}
/* n new particles: where (a point, a box, a triangle mesh, spaced along a line), which way (a cone about a direction),
 * when (spread over the frame), and what of the owner's move they carry (S+0x1BC) */
static __attribute__((noinline)) int births(J* j, uint32_t n, const uint8_t* blk, const uint8_t* pts, const uint8_t* tri, uint8_t* out)
{
    const uint32_t shape = j->W[0x1B4 >> 2], dmode = j->W[0x1B8 >> 2], vmode = j->W[0x1BC >> 2], type = j->W[0x274 >> 2];
    const Mx M = cols(blk), M40 = cols(blk + 0x40), M80 = cols(blk + 0x80);
    const F4 C0 = LF(blk + 0xC0), D0 = LF(blk + 0xD0), axisX = _mm_setr_ps(1, 0, 0, 0), axisY = _mm_setr_ps(0, 1, 0, 0);
    const float e0 = BF(R32(blk + 0xE0)), e1 = BF(R32(blk + 0xE4)), az_step = BF(R32(blk + 0xF4));
    const F4 k1440 = _mm_set1_ps(1440.0f), half = _mm_set1_ps(0.5f);
    const F4 lo = _mm_set1_ps(WF(0x194)), span = sub4(_mm_set1_ps(WF(0x198)), lo);
    const F4 el0 = add4(add4(lo, mul4(span, half)), _mm_set1_ps(BF(0x3FC90FDAu)));
    const float tiny = BF(0x38D1B717u);
#define SMALL(o) (tiny > BF(j->W[(o) >> 2] & 0x7FFFFFFFu))
    const int still = SMALL(0x184) && SMALL(0x188), no_off = SMALL(0x18C) && SMALL(0x190);
#undef SMALL
    const float spread = WF(0x1C0), squash = WF(0x1C4);
    const F4 from = _mm_setr_ps(WF(0x158), WF(0x15C), WF(0x160), 0);
    const int32_t now0 = (int32_t)(j->W[0x120 >> 2] + (uint32_t)_mm_cvttss_si32(fma4(_mm_set1_ps(e0), k1440, half)));
    const F4 every = mul4(_mm_set1_ps(e1), k1440);
    const int flip = (j->S[0x27D] & 0x40) != 0, rcol = (j->S[0x27D] & 0x80) != 0, moved = blk[0xF8] != 0;
    const uint32_t nkeys = j->S[0x27C];
    const uint32_t ntri = H16(j->S + 0x1CE), npts = H16(j->S + 0x1CC);
    uint32_t b4[3] = { 0, 0, 0 };
    if (type == 4) {                                         /* the free card: its normal, the owner's move, as bytes */
        Mx d; for (int k = 0; k < 4; k++) d.c[k] = sub4(M40.c[k], M80.c[k]);
        const F4 u = norm_or(rot4(&j->inv, pt4(&d, M.c[3])), axisX);
        const I4 b = _mm_cvttps_epi32(fma4(u, _mm_set1_ps(127.5f), _mm_set1_ps(128.0f)));
        b4[0] = (uint32_t)_mm_extract_epi32(b, 0); b4[1] = (uint32_t)_mm_extract_epi32(b, 1); b4[2] = (uint32_t)_mm_extract_epi32(b, 2);
    }
    F4 facing = _mm_setzero_ps();
    if (shape == 2) {
        if (!ntri || !tri || !pts) { j->fb |= FB_MESH; return 0; }
        const Mx mi = inverse(&M);
        facing = rot4(&mi, sub4(_mm_setr_ps(WF(0x390), WF(0x394), WF(0x398), 0), pt4(&M40, M.c[3])));
    }
    F4 dir = axisX;                                          /* "a mesh's normal" without a mesh: the SPU had a leftover there */
    float az0 = BF(R32(blk + 0xF0));
    uint32_t tries = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint8_t* const p = out + 32 * i;
        F4 pos;
        if (shape == 1) {                                    /* a box */
            const F4 x = between(j, WF(0x140), WF(0x14C)), y = between(j, WF(0x144), WF(0x150)), z = between(j, WF(0x148), WF(0x154));
            pos = _mm_movelh_ps(_mm_unpacklo_ps(x, y), z);
        } else if (shape == 2) {                             /* a mesh: a triangle by its area, then a point on it */
            float left = lane0(mul4(_mm_set1_ps(WF(0x1C8)), rnd01(j)));
            uint32_t t = 0;
            for (;;) {
                left = lane0(sub4(_mm_set1_ps(left), _mm_set1_ps(BF(R32(tri + 12 * t)))));
                if (!(left > 0.0f) || t + 1 == ntri) break;
                t++;
            }
            const uint32_t ia = H16(tri + 12 * t + 4), ib = H16(tri + 12 * t + 6), ic = H16(tri + 12 * t + 8);
            if (ia >= npts || ib >= npts || ic >= npts) { j->fb |= FB_MESH; return 0; }
            const F4 A = LF(pts + 16 * ia), B = LF(pts + 16 * ib), C = LF(pts + 16 * ic);
            F4 u = rnd01(j), v = rnd01(j);
            if (lane0(add4(u, v)) > 1.0f) { u = sub4(one4(), u); v = sub4(one4(), v); }
            pos = fma4(C, sub4(sub4(one4(), u), v), fma4(A, u, mul4(B, v)));
            const F4 nr = cross(sub4(B, A), sub4(C, A));
            if (dmode == 2) dir = norm_or(nr, axisX);
            /* only the side that faces the way it goes. The lifted job tries without end: a mesh with no such side holds it */
            if (flip && 0.0f > lane0(d3(facing, nr)) && tries++ < 8192u) { i--; continue; }
        } else pos = _mm_setr_ps(WF(0x140), WF(0x144), WF(0x148), 0);
        pos = add4(pos, fma4(_mm_set1_ps((float)(int32_t)i), D0, C0));
        F4 vel = _mm_setzero_ps();
        if (!still) {
            if (dmode == 0) dir = from;
            else if (dmode == 1) dir = norm_or(sub4(pos, from), axisX);
            if (!no_off) pos = fma4(dir, between(j, WF(0x18C), WF(0x190)), pos);
            F4 az = _mm_set1_ps(az0), el = el0;
            if (spread != 0.0f) {
                const F4 r1 = fma4(one4(), rnd01(j), _mm_set1_ps(-0.5f));
                az = add4(az, mul4(mul4(_mm_set1_ps(spread), r1), _mm_set1_ps(az_step)));
                const F4 r2 = fma4(one4(), rnd01(j), _mm_set1_ps(-0.5f));
                el = add4(el, mul4(mul4(_mm_set1_ps(spread), r2), span));
            }
            const F4 speed = between(j, WF(0x184), WF(0x188));
            F4 s1, c1, s2, c2;
            sincos1(az, &s1, &c1); sincos1(el, &s2, &c2);
            const F4 v = _mm_movelh_ps(_mm_unpacklo_ps(mul4(mul4(c2, c1), speed), mul4(speed, mul4(c2, s1))), mul4(mul4(speed, s2), _mm_set1_ps(squash)));
            /* a frame about the direction (0xA858) */
            const F4 d = mul4(dir, rsq4(d3(dir, dir)));
            const F4 xa = cross(axisX, d), ua = tiny > lane0(d3(xa, xa)) ? cross(axisY, d) : xa, ub = cross(d, ua);
            Mx f;
            f.c[0] = mul4(ua, rsq4(d3(ua, ua))); f.c[1] = mul4(ub, rsq4(d3(ub, ub))); f.c[2] = d;
            vel = rot4(&f, v);
            az0 = lane0(add4(_mm_set1_ps(az0), _mm_set1_ps(az_step)));
        }
        P32(p + 12, (uint32_t)now0 + (uint32_t)_mm_cvttss_si32(fma4(_mm_set1_ps((float)(int32_t)i), every, half)));
        P16(p + 16, half1(between(j, WF(0x19C), WF(0x1A0))));
        if (moved) {
            const F4 w = pt4(&M, pos);
            pos = pt4(&j->inv, w);
            if (vmode != 3) {
                const F4 v = vmode == 0 ? add4(rot4(&M, vel), pt4(&M40, w)) : vmode == 1 ? rot4(&M, vel) : vmode == 2 ? vel : _mm_setzero_ps();
                vel = rot4(&j->inv, sub4(v, pt4(&M80, w)));
            }
        }
        for (uint32_t c = 0; c < j->S[0x3E1]; c++) pos = push_out(pos, &j->cfwd[c], &j->cinv[c]);
        P32(p, FB(lane0(pos))); P32(p + 4, FB(lane0(sp4(pos, 1)))); P32(p + 8, FB(lane0(sp4(pos, 2))));
        P16(p + 18, half1(vel)); P16(p + 20, half1(sp4(vel, 1))); P16(p + 22, half1(sp4(vel, 2)));
        P16(p + 24, half1(between(j, WF(0x1A4), WF(0x1A8))));
        p[29] = rcol ? (uint8_t)rnd(j) : 0;
        p[26] = p[27] = p[28] = p[31] = 0;
        if (type == 2) {
            p[28] = (uint8_t)rnd(j);
            if (j->S[0x1EC]) P16(p + 26, half1(fma4(_mm_set1_ps(BF(0x40C90FDAu)), rnd01(j), _mm_set1_ps(BF(0xC0490FDAu)))));
        } else if (type == 3 || type == 5) { p[26] = p[24]; p[27] = p[25]; }
        else if (type == 4) { p[26] = (uint8_t)b4[0]; p[27] = (uint8_t)b4[1]; p[28] = (uint8_t)b4[2]; }
        const uint32_t r = rnd(j) % 255u + 1u;
        uint32_t k = 0;                                      /* the colour key set, by the block's running weights */
        if (nkeys > 1) while (k < nkeys - 1 && 0xF9 + k < 0x100 && r > blk[0xF9 + k]) k++;
        p[30] = (uint8_t)k;
    }
    return 1;
}

/* ------------------------------------------------------------------------------------------ trail particles (0x5498) */
/* a 48-byte entry: a segment p0 .. p1 and the particles to lay on it: how many, from which t, in which steps */
static __attribute__((noinline)) uint32_t trail(J* j, const uint8_t* e, uint32_t bytes, uint8_t* out, uint32_t room)
{
    uint32_t m = 0;
    const F4 axisX = _mm_setr_ps(1, 0, 0, 0);
    for (uint32_t o = 0; o < bytes; o += 48, e += 48) {
        const F4 a = LF(e), d = sub4(LF(e + 16), a), dir = norm_or(d, axisX);
        F4 t = _mm_set1_ps(BF(half_up1(H16(e + 32))));
        const F4 dt = _mm_set1_ps(BF(half_up1(H16(e + 34))));
        const uint32_t n = H16(e + 38);
        for (uint32_t k = 0; k < n; k++) {
            if (m == room) return room + 1;
            uint8_t* p = out + 32 * m++;
            const F4 s0 = between(j, WF(0x184), WF(0x188)), s = _mm_blendv_ps(s0, one4(), _mm_cmpgt_ps(one4(), s0));
            const F4 v = mul4(dir, s), x = fma4(d, t, a);
            t = add4(t, dt);
            P32(p, FB(lane0(x))); P32(p + 4, FB(lane0(sp4(x, 1)))); P32(p + 8, FB(lane0(sp4(x, 2)))); P32(p + 12, j->W[0x120 >> 2]);
            p[16] = e[40]; p[17] = e[41];
            P16(p + 18, half1(v)); P16(p + 20, half1(sp4(v, 1))); P16(p + 22, half1(sp4(v, 2)));
            P16(p + 24, half1(between(j, WF(0x1A4), WF(0x1A8))));
            p[26] = e[36]; p[27] = e[37];
            p[28] = p[29] = p[30] = p[31] = 0;
        }
    }
    return m;
}

/* ------------------------------------------------------------------------------------------ turns, planes, fades */
/* 0xA630: the matrix about an axis; sine and cosine as the job has them */
AI void about(M34* R, V3 ax, V ang)
{
    const V one = VSET(1.0f), half = VSET(0.5f), neg = VSET(-0.0f);
    V s, c;
    {
        const V q0 = VMUL(ang, VSET(BF(0x3F22F983u)));
        const VI q = VTOI(VADD(q0, VOR(VAND(q0, neg), half)));
        const V qf = VTOF(q);
        const V r = VFNMS(qf, VSET(BF(0x33A22168u)), VFNMS(qf, VSET(BF(0x3FC90FD9u)), ang));
        const V r2 = VMUL(r, r), r3 = VMUL(r2, r);
        const V pc = VFMA(VFMA(VFMA(r2, VSET(BF(0xBAB24992u)), VSET(BF(0x3D2AA035u))), r2, VSET(BF(0xBEFFFFDFu))), r2, one);
        const V ps = VFMA(VFMA(VFMA(r2, VSET(BF(0xB94C8C6Du)), VSET(BF(0x3C088342u))), r2, VSET(BF(0xBE2AAAA1u))), r3, r);
        const V odd = VIF(VIEQ(VIAND(q, VIS(1)), VIS(1)));
        s = VSEL(ps, pc, odd); c = VSEL(pc, ps, odd);
        s = VXOR(s, VIF(VISHL(VIAND(q, VIS(2)), 30)));
        c = VXOR(c, VIF(VISHL(VIAND(VIADD(q, VIS(1)), VIS(2)), 30)));
    }
    const V C = VSUB(one, c), sx = VMUL(ax.x, s), sy = VMUL(ax.y, s), sz = VMUL(ax.z, s);
#define RC(a, b, e) VFMA(VMUL(a, b), C, e)
    R->c[0][0] = RC(ax.x, ax.x, c);             R->c[1][0] = RC(ax.y, ax.x, sz);            R->c[2][0] = RC(ax.z, ax.x, VXOR(sy, neg));
    R->c[0][1] = RC(ax.x, ax.y, VXOR(sz, neg)); R->c[1][1] = RC(ax.y, ax.y, c);             R->c[2][1] = RC(ax.z, ax.y, sx);
    R->c[0][2] = RC(ax.x, ax.z, sy);            R->c[1][2] = RC(ax.y, ax.z, VXOR(sx, neg)); R->c[2][2] = RC(ax.z, ax.z, c);
#undef RC
}

/* 0x58C0: one particle (radius rad) against the emitter's collision planes; p and v change when it hits */
static __attribute__((noinline)) void bounce(J* j, float rad, float* p, float* v, uint32_t npl)
{
    F4 x = _mm_setr_ps(p[0], p[1], p[2], 0), vel = _mm_setr_ps(v[0], v[1], v[2], 0);
    const F4 q = d3(vel, vel), len = _mm_and_ps(mul4(rsq4(q), q), _mm_cmpgt_ps(q, _mm_set1_ps(BF(0x00800000u))));
    if (lane0(len) == 0.0f) return;
    F4 dir = mul4(rcp4(len), vel);
    F4 dt = _mm_set1_ps(WF(0x124));                          /* the time a hit may go back: the frame, then what the last hit left */
    const F4 pi = _mm_set1_ps(BF(0x40490FDAu));
    for (uint32_t k = 0; k < npl; k++) {
        const F4 n = SQF(0x3C0 + 16 * k), vn = d3(vel, n);
        const F4 depth = sub4(sub4(d3(x, n), sp4(n, 3)), _mm_set1_ps(rad));
        if (!(0.0f > lane0(vn)) || !(0.0f > lane0(depth))) continue;
        const F4 vnn = mul4(vn, n);
        const F4 cs = neg4(d3(dir, n));                      /* head on: any turn; else a fifth of the cosine */
        const F4 w = mul4(BF(0x3F733333u) > lane0(cs) ? mul4(cs, _mm_set1_ps(BF(0x3E4CCCCCu))) : cs, pi);
        F4 back = mul4(rcp4(vn), depth);                     /* the time since it went through */
        back = _mm_blendv_ps(back, dt, _mm_cmpgt_ps(back, dt));
        dt = back;
        x = fnms4(vel, add4(back, _mm_set1_ps(BF(0x38D1B717u))), x);
        const F4 tg = sub4(vel, vnn), tq = d3(tg, tg);
        const F4 other = _mm_movelh_ps(_mm_unpacklo_ps(neg4(sp4(n, 1)), sp4(n, 2)), sp4(n, 0));
        const F4 slide = _mm_blendv_ps(other, mul4(tg, rsq4(tq)), _mm_cmpgt_ps(tq, EPS30));
        const F4 ang = fma4(sub4(w, neg4(w)), rnd01(j), neg4(w));
        float o[4], an[4], sl[4];
        _mm_storeu_ps(an, n); _mm_storeu_ps(sl, slide);
        {
            M34 R;
            const V3 ax = { VSET(an[0]), VSET(an[1]), VSET(an[2]) }, e = { VSET(sl[0]), VSET(sl[1]), VSET(sl[2]) };
            about(&R, ax, VSET(lane0(ang)));
            const V3 t = mrot(&R, e);
            float a[N];
            VST(a, t.x); o[0] = a[0]; VST(a, t.y); o[1] = a[0]; VST(a, t.z); o[2] = a[0]; o[3] = 0;
        }
        const F4 turned = _mm_loadu_ps(o), mirror = mul4(rcp4(len), fnms4(vnn, _mm_set1_ps(2.0f), vel));
        F4 mix = between(j, WF(0x298), WF(0x29C));
        mix = _mm_blendv_ps(mix, one4(), _mm_cmpgt_ps(mix, one4()));
        mix = _mm_and_ps(mix, _mm_cmpgt_ps(mix, _mm_setzero_ps()));
        const F4 m = fma4(sub4(mirror, turned), mix, turned), mq = d3(m, m);
        vel = mul4(len, _mm_blendv_ps(turned, mul4(m, rsq4(mq)), _mm_cmpgt_ps(mq, EPS30)));
        x = fma4(vel, back, x);
        dir = vel;                                           /* the job's own: the next plane sees the speed in it */
    }
    float a[4];
    _mm_storeu_ps(a, x); p[0] = a[0]; p[1] = a[1]; p[2] = a[2];
    _mm_storeu_ps(a, vel); v[0] = a[0]; v[1] = a[1]; v[2] = a[2];
}
#undef SQF

/* 0x9C90: a ramp of the depth */
AI V fade_ramp(const J* j, V dz)
{
    const V t = VMUL(vclamp01(VFMA(dz, VSET(WF(0x84)), VSET(WF(0x80)))), VSET(WF(0x88)));
    return vclamp01(VADD(VADD(VSET(WF(0x8C)), VMUL(t, VSET(WF(0x90)))), VMUL(VMUL(t, t), VSET(WF(0x94)))));
}
/* 0x9B28 / 0x9980: the fade picture where the particle is on the screen, its four channels weighted by the depth */
AI V fade_pic(const J* j, V3 d, V dz, const uint8_t* pic, int vis)
{
#define PJ(k) VFMA(d.z, VSET(WF(0x30 + 4 * (k))), VFMA(d.y, VSET(WF(0x20 + 4 * (k))), VMUL(VSET(WF(0x10 + 4 * (k))), d.x)))
    const V rw = vrcp(PJ(3)), half = VSET(0.5f);
    V u = VFMA(VMUL(rw, PJ(0)), half, half), v = VFMA(VMUL(rw, PJ(1)), VSET(-0.5f), half);
#undef PJ
    const V u1 = VSET(BF(0x3F7E0000u)), u0 = VSET(BF(0x3C000000u)), v1 = VSET(BF(0x3F7C71C7u)), v0 = VSET(BF(0x3C638E38u));
    u = VSEL(u, u1, VGT(u, u1)); u = VSEL(u0, u, VGT(u, u0));
    v = VSEL(v, v1, VGT(v, v1)); v = VSEL(v0, v, VGT(v, v0));
    int32_t ix[N], tx[N];
    VIST(ix, VIADD(VISHL(VTOI(VMUL(v, VSET(36.0f))), 6), VTOI(VMUL(u, VSET(64.0f)))));
    for (int k = 0; k < N; k++) { uint32_t w = 0; if (vis >> k & 1) memcpy(&w, pic + 4 * (uint32_t)ix[k], 4); tx[k] = (int32_t)w; }
    const VI t = VILD(tx);                                   /* byte 0 of the texel = the low one */
    V f = VZERO;
    for (int c = 0; c < 4; c++) {
        const VI b = VIAND(c == 0 ? t : c == 1 ? VISHR(t, 8) : c == 2 ? VISHR(t, 16) : VISHR(t, 24), VIS(255));
        const V on = vclamp01(VMUL(VSUB(dz, VSET(WF(0x50 + 4 * c))), VSET(WF(0x60 + 4 * c))));
        const V a = VMUL(VMUL(VTOF(b), VSET(BF(0x3B808080u))), on);
        f = c ? VADD(f, a) : a;
    }
    f = vclamp01(f);
    return vclamp01(VADD(VADD(VSET(WF(0x70)), VMUL(f, VSET(WF(0x74)))), VMUL(VMUL(f, f), VSET(WF(0x78)))));
}

/* the colour of key-set idx at time t (0x8078..0x80D0, 0x8DB8..0x9080), as the job's word */
static uint32_t colour(const uint32_t* W, uint32_t idx, float t)
{
    if (idx > 15) idx = 15;                                  /* the keys end with S */
    const uint32_t* K = W + (0x1F0 >> 2);
    if (BF(K[8u * idx]) > t) return K[8u * idx + 1u];
    if (!(BF(K[8u * idx + 6u]) > t)) return K[8u * idx + 7u];
    uint32_t k = 4u * idx + 1u;
    for (int g = 0; g < 4 && !(BF(K[2u * k]) > t); g++) k++;
    const float ta = BF(K[2u * (k - 1)]), tb = BF(K[2u * k]);
    const uint32_t a = K[2u * (k - 1) + 1u], b = K[2u * k + 1u];
#define S1(x) _mm_set_ss(x)
    const F4 f = mul4(sub4(S1(t), S1(ta)),
#if J201_EXACT
                      rcp4(_mm_set1_ps(_mm_cvtss_f32(sub4(S1(tb), S1(ta)))))
#else
                      _mm_min_ss(_mm_div_ss(S1(1.0f), _mm_sub_ss(S1(tb), S1(ta))), S1(0x1.fffffep127f))
#endif
                     );
    const F4 m = S1(BF(0x3F7FBE76u)), inv = sub4(S1(1.0f), f);
    uint32_t out = 0;
    for (int sh = 24; sh >= 0; sh -= 8) {
        const uint32_t ca = a >> sh & 255u, cb = b >> sh & 255u;
        uint32_t c = ca;
        if (ca != cb) {
            const F4 fa = S1((float)ca), fb = S1((float)cb);
            if (cb > ca) c = ca + (uint32_t)_mm_cvttss_si32(mul4(f, sub4(add4(fb, m), fa)));
            else c = cb + (uint32_t)_mm_cvttss_si32(mul4(inv, sub4(add4(fa, m), fb)));
        }
        out |= (c & 255u) << sh;
    }
#undef S1
    return out;
}


/* ------------------------------------------------------------------------------------------ the loop */
AI V poly(const V* c, V t, V t2) { return VADD(VADD(c[0], VMUL(t, c[1])), VMUL(t2, c[2])); }
#define POLY(name, o) const V name[3] = { VSET(WF(o)), VSET(WF((o) + 4)), VSET(WF((o) + 8)) }
typedef struct { const uint8_t* p; uint32_t n; } Seg;
/* what the frame's matrices give the loop */
typedef struct {
    Mx vm, em, lm;                                           /* velocity -> world; the emitter's own motion; world -> its space */
    float cam[4], org[4];                                    /* the camera: in the world, in the emitter's space */
    float up[4], axis[4], look[4], wind[4];                  /* the card's axis, the axis it spins about, the view, the wind */
    float plane[4][4], back, rfar, rbig;
    uint32_t alive, drawn; float lo[3], hi[3];               /* results */
} Frame;
AI void mset4(M34* m, const Mx* a) { for (int k = 0; k < 4; k++) { float q[4]; _mm_storeu_ps(q, a->c[k]); mset(m, k, q); } }

static __attribute__((noinline)) void loop(J* j, Frame* c, const Seg* sg, int nseg, const uint8_t* pic)
{
    const uint8_t* const S = j->S;
    int seg = 0;
    const uint8_t* src = sg[0].p;
    uint32_t left = sg[0].n, alive = 0, drawn = 0;
    const uint32_t type = j->W[0x274 >> 2], ncol = S[0x3E1], npl = S[0x3E0], spin = j->W[0x1E8 >> 2];
    const int wind = S[0x3BA] != 0, ramp = S[0x7D] != 0;
    const V one = VSET(1.0f), zero = VZERO, half = VSET(0.5f), tiny = VSET(BF(0x00800000u)), eps30 = VSET(BF(0x0DA2425Fu));
    M34 Mv, Me, Ml;
    mset4(&Mv, &c->vm); mset4(&Me, &c->em); mset4(&Ml, &c->lm);
    const V3 cam = { VSET(c->cam[0]), VSET(c->cam[1]), VSET(c->cam[2]) };
    const V3 org = { VSET(c->org[0]), VSET(c->org[1]), VSET(c->org[2]) };
    const V dt = VSET(WF(0x124)), ndt = VXOR(dt, VSET(-0.0f));
    const V rdt = ncol ? vrcp(dt) : zero;
    const int32_t now = (int32_t)j->W[0x120 >> 2];
    const V c1440 = VSET(BF(0x3A360B60u));
    POLY(Psize, 0x164); POLY(Pg, 0x2A0); POLY(Pk, 0x2CC); POLY(Pcam, 0x2B8);
    const V smin = VSET(WF(0x1AC)), smax = VSET(WF(0x1B0)), kmin = VSET(WF(0x2C4)), kmax = VSET(WF(0x2C8));
    const float namp = WF(0x3A4);
    float ninv = 0, ntime = 0;
    if (wind && namp > 0.0f) {
        ninv = lane0(rcp4(_mm_set1_ps(WF(0x39C))));
        ntime = lane0(mul4(_mm_cvtepi32_ps(_mm_set1_epi32(now)), mul4(_mm_set1_ps(WF(0x3A0)), _mm_set1_ps(BF(0x3A360B60u)))));
    }
    M34 Cf[32], Cb[32];
    for (uint32_t h = 0; h < ncol; h++) { mset4(&Cb[h], &j->cfwd[h]); mset4(&Cf[h], &j->cinv[h]); }
    V pl[4][4];
    for (int k = 0; k < 4; k++) for (int w = 0; w < 4; w++) pl[k][w] = VSET(c->plane[k][w]);
    const V3 ax200 = { VSET(c->up[0]), VSET(c->up[1]), VSET(c->up[2]) };
    V3 lo = { VSET(0x1.fffffep127f), VSET(0x1.fffffep127f), VSET(0x1.fffffep127f) };
    V3 hi = { VSET(-0x1.fffffep127f), VSET(-0x1.fffffep127f), VSET(-0x1.fffffep127f) };

    while (left) {
        /* ---- 1. the next N living ones ---- */
        I4 Q0[N], Q1[N];
        int32_t n = 0;
        do {
            const uint8_t* p = src;
            const double life = (double)BF(half_up1((uint32_t)p[16] << 8 | p[17]));
            const double tk = life * 1440.0 + 0.5;           /* exact in a double; the job cuts to a float, then to a tick */
            const int32_t ticks = tk >= 2147483647.0 ? 0x7FFFFFFF : _mm_cvttss_si32(_mm_cvtsd_ss(_mm_setzero_ps(), _mm_set_sd(tk)));
            if ((int32_t)((uint32_t)ticks + R32(p + 12)) > now) { Q0[n] = lq(p); Q1[n] = lq(p + 16); n++; }
            src += 32;
            if (!--left && ++seg < nseg) { src = sg[seg].p; left = sg[seg].n; }
        } while (n < N && left);
        if (!n) break;
        for (int k = n; k < N; k++) { Q0[k] = Q0[0]; Q1[k] = Q1[0]; }
        const int nm = (1 << n) - 1;
        V3 pos; VI birth, w0, w1, w2, w3;
#if J201_N == 8
        {
#define TR8(Q, A, B, C, D) do { \
            const __m256i q04 = _mm256_inserti128_si256(_mm256_castsi128_si256(Q[0]), Q[4], 1), q15 = _mm256_inserti128_si256(_mm256_castsi128_si256(Q[1]), Q[5], 1), \
                          q26 = _mm256_inserti128_si256(_mm256_castsi128_si256(Q[2]), Q[6], 1), q37 = _mm256_inserti128_si256(_mm256_castsi128_si256(Q[3]), Q[7], 1); \
            const __m256i a = _mm256_unpacklo_epi32(q04, q15), b = _mm256_unpackhi_epi32(q04, q15), c = _mm256_unpacklo_epi32(q26, q37), d = _mm256_unpackhi_epi32(q26, q37); \
            A = _mm256_unpacklo_epi64(a, c); B = _mm256_unpackhi_epi64(a, c); C = _mm256_unpacklo_epi64(b, d); D = _mm256_unpackhi_epi64(b, d); } while (0)
            VI x, y, z;
            TR8(Q0, x, y, z, birth); TR8(Q1, w0, w1, w2, w3);
            pos.x = VIF(x); pos.y = VIF(y); pos.z = VIF(z);
        }
#else
        {
#define TR4(Q, A, B, C, D) do { \
            const I4 a = _mm_unpacklo_epi32(Q[0], Q[1]), b = _mm_unpackhi_epi32(Q[0], Q[1]), c = _mm_unpacklo_epi32(Q[2], Q[3]), d = _mm_unpackhi_epi32(Q[2], Q[3]); \
            A = _mm_unpacklo_epi64(a, c); B = _mm_unpackhi_epi64(a, c); C = _mm_unpacklo_epi64(b, d); D = _mm_unpackhi_epi64(b, d); } while (0)
            VI x, y, z;
            TR4(Q0, x, y, z, birth); TR4(Q1, w0, w1, w2, w3);
            pos.x = VIF(x); pos.y = VIF(y); pos.z = VIF(z);
        }
#endif
        const V life = VIF(half_up(VISHR(w0, 16)));
        V3 vel = { VIF(half_up(w0)), VIF(half_up(VISHR(w1, 16))), VIF(half_up(w1)) };
        /* ---- 2. age, size ---- */
        const V age = VMUL(VTOF(VISUB(VIS(now), birth)), c1440);
        const V t = VMUL(vrcp(life), age), t2 = VMUL(t, t);
        V size = poly(Psize, t, t2);
        size = VSEL(size, smax, VGT(size, smax));
        size = VSEL(smin, size, VGT(size, smin));
        size = VMUL(size, VIF(half_up(VISHR(w2, 16))));
        /* ---- 3. velocity ---- */
        vel = mpt(&Mv, vel);
        {
            const V gk = poly(Pg, t, t2);
            if (!wind) {
                vel.x = VFMA(VMUL(vel.x, dt), gk, vel.x); vel.y = VFMA(VMUL(vel.y, dt), gk, vel.y); vel.z = VFMA(VMUL(vel.z, dt), gk, vel.z);
            } else {
                V3 w = { VSET(c->wind[0]), VSET(c->wind[1]), VSET(c->wind[2]) };
                if (namp > 0.0f) {
                    float px[N], py[N], pz[N], o[3][N];
                    const V iv = VSET(ninv);
                    VST(px, VMUL(iv, pos.x)); VST(py, VMUL(iv, pos.y)); VST(pz, VMUL(iv, pos.z));
                    for (int k = 0; k < n; k++) {
                        float cu[3];
                        curl(_mm_setr_ps(px[k], py[k], pz[k], ntime), cu);
                        o[0][k] = cu[0]; o[1][k] = cu[1]; o[2][k] = cu[2];
                    }
                    for (int k = n; k < N; k++) { o[0][k] = o[0][0]; o[1][k] = o[1][0]; o[2][k] = o[2][0]; }
                    const V a = VSET(namp);
                    w.x = VFMA(a, VLD(o[0]), w.x); w.y = VFMA(a, VLD(o[1]), w.y); w.z = VFMA(a, VLD(o[2]), w.z);
                }
                const V s = VMUL(gk, ndt);
                vel.x = VFMA(VSUB(w.x, vel.x), s, vel.x); vel.y = VFMA(VSUB(w.y, vel.y), s, vel.y); vel.z = VFMA(VSUB(w.z, vel.z), s, vel.z);
            }
        }
        /* ---- 4. position ---- */
        {
            const V k = vclamp01(poly(Pk, t, t2));
            const V3 e = mpt(&Me, pos);
            pos.x = VFMA(VFMA(k, e.x, vel.x), dt, pos.x); pos.y = VFMA(VFMA(k, e.y, vel.y), dt, pos.y); pos.z = VFMA(VFMA(k, e.z, vel.z), dt, pos.z);
        }
        /* ---- 5. the ellipsoid colliders ---- */
        if (ncol) {
            const V3 p0 = pos;
            for (uint32_t h = 0; h < ncol; h++) {
                V3 q = mpt(&Cf[h], pos);
                const V d2 = dot3(q, q);
                V len = VMUL(vrsq(d2), d2);
                len = VSEL(zero, len, VGT(d2, tiny));
                const V in = VAND(VGT(one, len), VGT(len, VSET(BF(0x38D1B717u))));
                if (VMASK(in) & nm) {                        /* inside: out to the surface (the rest go there and back) */
                    const V r = vrcp(len);
                    q.x = VSEL(q.x, VMUL(r, q.x), in); q.y = VSEL(q.y, VMUL(r, q.y), in); q.z = VSEL(q.z, VMUL(r, q.z), in);
                }
                pos = mpt(&Cb[h], q);
            }
            const V3 d = { VMUL(VSUB(pos.x, p0.x), rdt), VMUL(VSUB(pos.y, p0.y), rdt), VMUL(VSUB(pos.z, p0.z), rdt) };
            const V v2 = dot3(vel, vel), d2 = dot3(d, d);
            const V vl = VMUL(VSEL(zero, VMUL(vrsq(v2), v2), VGT(v2, tiny)), half);
            const V rd = vrsq(d2), dl = VSEL(zero, VMUL(rd, d2), VGT(d2, tiny)), ok = VGT(d2, eps30);
            const V3 u = { VSEL(one, VMUL(d.x, rd), ok), VAND(VMUL(d.y, rd), ok), VAND(VMUL(d.z, rd), ok) };
            const V m = VSEL(dl, vl, VGT(dl, vl));
            vel.x = VFMA(m, u.x, vel.x); vel.y = VFMA(m, u.y, vel.y); vel.z = VFMA(m, u.z, vel.z);
        }
        /* ---- 6. collision planes: all against each plane, a hit one at a time (the random numbers go round in order) ---- */
        if (npl) {
            int hit = 0;
            const V r = VMUL(size, VSET(BF(0x3E4CCCCCu)));
            for (uint32_t h = 0; h < npl; h++) {
                const V3 pn = { VSET(WF(0x3C0 + 16 * h)), VSET(WF(0x3C4 + 16 * h)), VSET(WF(0x3C8 + 16 * h)) };
                hit |= VMASK(VAND(VGT(zero, dot3(vel, pn)), VGT(zero, VSUB(VSUB(dot3(pos, pn), VSET(WF(0x3CC + 16 * h))), r))));
            }
            if (hit &= nm) {
                float a[6][N], rf[N];
                VST(rf, r);
                VST(a[0], pos.x); VST(a[1], pos.y); VST(a[2], pos.z); VST(a[3], vel.x); VST(a[4], vel.y); VST(a[5], vel.z);
                for (int k = 0; k < n; k++) if (hit >> k & 1) {
                    float pp[3] = { a[0][k], a[1][k], a[2][k] }, vv[3] = { a[3][k], a[4][k], a[5][k] };
                    bounce(j, rf[k], pp, vv, npl);
                    for (int q = 0; q < 3; q++) { a[q][k] = pp[q]; a[3 + q][k] = vv[q]; }
                }
                pos.x = VLD(a[0]); pos.y = VLD(a[1]); pos.z = VLD(a[2]); vel.x = VLD(a[3]); vel.y = VLD(a[4]); vel.z = VLD(a[5]);
            }
        }
        /* ---- the particle goes back (its angle may follow) ---- */
        uint8_t* const D = j->out + 32u * alive;
        {
            uint32_t a[6][N];
            VIST(a[0], VFI(pos.x)); VIST(a[1], VFI(pos.y)); VIST(a[2], VFI(pos.z));
            VIST(a[3], VIOR(VIAND(w0, VIS((int)0xFFFF0000)), half_dn(vel.x)));
            VIST(a[4], VIOR(VISHL(half_dn(vel.y), 16), half_dn(vel.z)));
            for (int k = 0; k < n; k++) {
                uint8_t* d = D + 32 * k;
                P32(d, a[0][k]); P32(d + 4, a[1][k]); P32(d + 8, a[2][k]);
                _mm_storeu_si128((I4*)(d + 16), _mm_shuffle_epi8(Q1[k], BSW4));
                P32(d + 16, a[3][k]); P32(d + 20, a[4][k]);
                P32(d + 12, (uint32_t)_mm_extract_epi32(Q0[k], 3));
            }
        }
        alive += (uint32_t)n;
        /* ---- 7. the drawn position ---- */
        V3 rp;
        {
            const V3 d = { VSUB(pos.x, cam.x), VSUB(pos.y, cam.y), VSUB(pos.z, cam.z) };
            const V r = vrsq(dot3(d, d));
            V k = poly(Pcam, t, t2);
            k = VSEL(k, kmax, VGT(k, kmax));
            k = VSEL(kmin, k, VGT(k, kmin));
            rp.x = VFMA(k, VMUL(d.x, r), pos.x); rp.y = VFMA(k, VMUL(d.y, r), pos.y); rp.z = VFMA(k, VMUL(d.z, r), pos.z);
        }
        const V born = VIF(VIGT(birth, VIS(now)));
        int vis = ~VMASK(born) & nm;
        if (!vis) continue;
        /* ---- 8. the two axes ---- */
        V A = zero;                                          /* the radius (all lanes of the job's vector are the same) */
        V3 B = { zero, zero, zero };
        switch (type) {
        case 0:
            A = size;
            B.x = VMUL(size, ax200.x); B.y = VMUL(size, ax200.y); B.z = VMUL(size, ax200.z);
            break;
        case 1: {
            const V back = VSET(c->back);
            B.x = VMUL(back, vel.x); B.y = VMUL(back, vel.y); B.z = VMUL(back, vel.z);
            const V d2 = dot3(B, B);
            A = VSEL(zero, VMUL(vrsq(d2), d2), VGT(d2, tiny));
            break; }
        case 2: {
            const V h = VIF(half_up(w2));
            const V3 ax = { VSET(c->axis[0]), VSET(c->axis[1]), VSET(c->axis[2]) }, nv = { VSET(c->look[0]), VSET(c->look[1]), VSET(c->look[2]) };
            V ang = h;
            const V d = dot3(nv, vel);
            if (spin == 1) ang = VXOR(h, VAND(VGT(d, zero), VSET(-0.0f)));
            M34 R;
            about(&R, ax, ang);
            const V3 e = { VMUL(size, ax200.x), VMUL(size, ax200.y), VMUL(size, ax200.z) };
            B = mrot(&R, e);
            A = size;
            /* the angle moves on: a speed between two by the particle's byte 12 */
            const float s0 = WF(0x1E0), s1 = WF(0x1E4);
            const V rng = VSET(_mm_cvtss_f32(mul4(sub4(_mm_set_ss(s1), _mm_set_ss(s0)), _mm_set_ss(BF(0x3B808080u)))));
            V sp1 = VFMA(VTOF(VISHR(w3, 24)), rng, VSET(s0));
            if (spin == 2) {                                 /* rolling: by the speed over the size */
                const V m = VSEL(size, one, VGT(one, size));
                sp1 = VMUL(sp1, VMUL(vrcp(m), VXOR(d, VSET(-0.0f))));
            }
            V na = VFMA(sp1, VSET(WF(0x124)), h);
            {
                const V pi = VSET(BF(0x40490FDAu)), tau = VSET(BF(0x40C90FDAu)), over = VGT(VABS(na), pi);
                if (VMASK(over) & vis) {                     /* 0xAA70 with 0xA9D0: back into -pi..pi */
                    const V x = VADD(na, pi);
#if J201_N == 8
                    const V nq = VTOF(VTOI(_mm256_div_ps(x, tau)));
#else
                    const V nq = VTOF(VTOI(_mm_div_ps(x, tau)));
#endif
                    V r = VAND(VFNMS(nq, tau, x), VGT(VSET(1048576.0f), VABS(nq)));
                    r = VSEL(r, VADD(r, tau), VGT(zero, r));
                    na = VSEL(na, VSUB(r, pi), over);
                }
            }
            uint32_t a[N];
            VIST(a, half_dn(na));
            for (int k = 0; k < n; k++) if (vis >> k & 1) P16(D + 32 * k + 26, a[k]);
            break; }
        case 4: {
            const V k255 = VSET(BF(0x3C008080u)), ns = VXOR(size, VSET(-0.0f));
            const VI m = VIS(255);
            const V x = VTOF(VIAND(VISHR(w2, 8), m)), y = VTOF(VIAND(w2, m)), z = VTOF(VISHR(w3, 24));
#define FMS1(a) VFMA((a), k255, VSET(-1.0f))
            B.x = VMUL(FMS1(x), ns); B.y = VMUL(FMS1(y), ns); B.z = VMUL(FMS1(z), ns);
            A = size;
            break; }
        case 3: case 5: {
            V3 u;
            V ok;
            if (type == 3) {
                const V d2 = dot3(vel, vel), r = vrsq(d2);
                ok = VGT(d2, eps30);
                u.x = VMUL(vel.x, r); u.y = VMUL(vel.y, r); u.z = VMUL(vel.z, r);
            } else {
                const V3 d = { VSUB(rp.x, cam.x), VSUB(rp.y, cam.y), VSUB(rp.z, cam.z) };
                const V r = vrsq(dot3(d, d));
                const V3 w = { VMUL(d.x, r), VMUL(d.y, r), VMUL(d.z, r) };
                const V k = dot3(vel, w);
                const V3 p = { VFNMS(w.x, k, vel.x), VFNMS(w.y, k, vel.y), VFNMS(w.z, k, vel.z) };
                const V d2 = dot3(p, p), rr = vrsq(d2);
                ok = VGT(d2, eps30);
                u.x = VMUL(p.x, rr); u.y = VMUL(p.y, rr); u.z = VMUL(p.z, rr);
            }
            u.x = VSEL(ax200.x, u.x, ok); u.y = VSEL(ax200.y, u.y, ok); u.z = VSEL(ax200.z, u.z, ok);
            const V Pa[3] = { VSET(WF(0x1E0)), VSET(WF(0x1E4)), VSET(WF(0x1E8)) };
            A = VMUL(VIF(half_up(w2)), poly(Pa, t, t2));
            const V na = VXOR(A, VSET(-0.0f));
            B.x = VMUL(u.x, na); B.y = VMUL(u.y, na); B.z = VMUL(u.z, na);
            break; }
        default: break;
        }
        /* ---- 9. the four planes ---- */
        const V rad = VMUL(A, VSET(BF(0x3F3504F3u)));        /* the card's half diagonal */
        {
            V out = zero;
            for (int k = 0; k < 4; k++) {
                const V d = VADD(VADD(VMUL(pl[k][0], rp.x), VMUL(pl[k][1], rp.y)), VMUL(pl[k][2], rp.z));
                out = VOR(out, VGT(zero, VADD(VSUB(d, pl[k][3]), rad)));
            }
            vis &= ~VMASK(out);
        }
        if (!vis) continue;
        /* ---- 10. alpha ---- */
        V al;
        const V3 tc = { VSUB(cam.x, rp.x), VSUB(cam.y, rp.y), VSUB(cam.z, rp.z) };
        {
            POLY(Pa, 0x170);
            const V d2 = dot3(tc, tc), B2 = dot3(B, B);
            const V a = vclamp01(poly(Pa, t, t2));
            const V d = VSEL(zero, VMUL(vrsq(d2), d2), VGT(d2, tiny));
            const V dm = VSEL(d, one, VGT(one, d));
            const V f1 = vclamp01(VMUL(VSUB(VSET(WF(0x180)), d), VSET(c->rfar)));
            const V f2 = vclamp01(VMUL(VFNMS(vrcp(dm), B2, VSET(WF(0x3AC))), VSET(c->rbig)));
            al = VMUL(VMUL(a, f1), f2);
        }
        if (pic || ramp) {
            const V3 d = { VSUB(rp.x, cam.x), VSUB(rp.y, cam.y), VSUB(rp.z, cam.z) };
            const V dz = VADD(VADD(VMUL(d.x, VSET(WF(0))), VMUL(d.y, VSET(WF(4)))), VMUL(d.z, VSET(WF(8))));
            if (pic) al = VMUL(al, VSUB(one, fade_pic(j, d, dz, pic, vis)));
            if (ramp) al = VMUL(al, VSUB(one, fade_ramp(j, dz)));
        }
        uint32_t col[N], abyte[N];
        {
            float tf[N], af[N];
            VST(tf, t); VST(af, VMUL(al, VSET(BF(0x3F7FFFFFu))));
            for (int k = 0; k < n; k++) if (vis >> k & 1) {
                col[k] = colour(j->W, (uint32_t)_mm_extract_epi8(Q1[k], 13), tf[k]);   /* byte 14 of the second quad */
                const F4 a = fma4(_mm_set_ss((float)(col[k] & 255u)), _mm_set_ss(af[k]), _mm_set_ss(0.5f));
                abyte[k] = (uint32_t)_mm_cvttss_si32(a) & 255u;
                if (!abyte[k]) vis &= ~(1 << k);
            }
        }
        if (!vis) continue;
        /* ---- 11. the records ---- */
        {
            float d2key[N];
            const V3 lp = mpt(&Ml, rp), la = mrot(&Ml, B);
            const V3 d = { VSUB(lp.x, org.x), VSUB(lp.y, org.y), VSUB(lp.z, org.z) };
            VST(d2key, dot3(d, d));
            V3 cr = { VFNMS(la.y, d.z, VMUL(d.y, la.z)), VFNMS(la.z, d.x, VMUL(d.z, la.x)), VFNMS(la.x, d.y, VMUL(d.x, la.y)) };
            const V rc = vrsq(dot3(cr, cr));
            cr.x = VMUL(cr.x, rc); cr.y = VMUL(cr.y, rc); cr.z = VMUL(cr.z, rc);
            const V3 lc = mrot(&Ml, cr);
            const V w2n = dot3(lc, lc);
            const V width = VMUL(size, VSEL(zero, VMUL(vrsq(w2n), w2n), VGT(w2n, tiny)));
            POLY(PA, 0x280); POLY(PB, 0x2AC); POLY(PC, 0x28C);
            V a = VMUL(poly(PA, t, t2), VSET(WF(0x138)));
            a = VADD(VSEL(a, zero, VGT(zero, a)), one);
            const V b = vclamp01(poly(PB, t, t2)), cc = vclamp01(poly(PC, t, t2));
            /* the frame: the age times the rate + the particle's byte 13 / 256, its fraction (0xA9D0 with 1) */
            V fr = VFMA(age, VSET(WF(0x270)), VMUL(VTOF(VIAND(VISHR(w3, 16), VIS(255))), VSET(0.00390625f)));
            {
                const V ar = VABS(fr), tr = VTOF(VTOI(fr));
                V r = VAND(VSUB(fr, tr), VGT(VSET(1048576.0f), ar));
                fr = VSEL(r, VADD(r, one), VGT(zero, r));
            }
            uint32_t o[8][N];
            VIST(o[0], VFI(lp.x)); VIST(o[1], VFI(lp.y)); VIST(o[2], VFI(lp.z)); VIST(o[3], VFI(fr));
            VIST(o[4], VIOR(VISHL(half_dn(la.x), 16), half_dn(la.y))); VIST(o[5], VIOR(VISHL(half_dn(la.z), 16), half_dn(width)));
            VIST(o[6], VIOR(VISHL(half_dn(a), 16), half_dn(cc))); VIST(o[7], half_dn(b));
            {                                                /* the bounds */
                static const int32_t lane[8] = { 1, 2, 4, 8, 16, 32, 64, 128 };
                const V in = VIF(VIEQ(VIAND(VIS(vis), VILD(lane)), VILD(lane)));
#define GROW(m, M, p) do { const V a_ = VSUB(p, rad), b_ = VADD(p, rad); m = VSEL(m, a_, VANDN(VGT(a_, m), in)); M = VSEL(M, b_, VANDN(VGT(M, b_), in)); } while (0)
                GROW(lo.x, hi.x, rp.x); GROW(lo.y, hi.y, rp.y); GROW(lo.z, hi.z, rp.z);
#undef GROW
            }
            for (int k = 0; k < n; k++) if (vis >> k & 1) {
                uint8_t* r = j->rec + 36u * drawn;
                P32(r, o[0][k]); P32(r + 4, o[1][k]); P32(r + 8, o[2][k]); P32(r + 12, o[3][k]);
                P32(r + 16, o[4][k]); P32(r + 20, o[5][k]);
                P32(r + 24, (col[k] & ~255u) | abyte[k]);
                P32(r + 28, o[6][k]); P32(r + 32, o[7][k] << 16);
                j->key[drawn].k = (int32_t)FB(d2key[k]); j->key[drawn].i = drawn;
                drawn++;
            }
        }
    }
    c->alive = alive; c->drawn = drawn;
    {
        float a[N];
#define RED(dst, v, op) do { VST(a, v); float r_ = a[0]; for (int k = 1; k < N; k++) if (a[k] op r_) r_ = a[k]; dst = r_; } while (0)
        RED(c->lo[0], lo.x, <); RED(c->lo[1], lo.y, <); RED(c->lo[2], lo.z, <);
        RED(c->hi[0], hi.x, >); RED(c->hi[1], hi.y, >); RED(c->hi[2], hi.z, >);
#undef RED
    }
}

/* ------------------------------------------------------------------------------------------ the order */
/* farthest first. The job's own quicksort (0x6D28 / 0x5DF8), on (distance, number) pairs: records at the same distance
 * come out in the order they always had */
AI void kswap(struct Key* a, struct Key* b) { const struct Key t = *a; *a = *b; *b = t; }
static int32_t kpart(struct Key* a, int32_t n)
{
    if (n == 2) { if (!(a[0].k > a[1].k)) kswap(&a[0], &a[1]); return 0; }
    const int32_t last = n - 1, mid = n >> 1, k0 = a[0].k, km = a[mid].k, kl = a[last].k;
    int32_t piv;
    if (km > k0) piv = k0 > kl ? 0 : kl > km ? mid : last;
    else piv = kl > k0 ? 0 : km > kl ? mid : last;
    const struct Key pv = a[piv];
    a[piv] = a[last];
    int32_t i = 0, e = last;
    while (e > i) {
        if (a[i].k > pv.k) { i++; continue; }
        while (e > i && a[e - 1].k < pv.k) e--;
        if (!(e > i)) break;
        kswap(&a[i], &a[e - 1]); e--; i++;
    }
    a[last] = a[i]; a[i] = pv;
    return i;
}
static void ksort(struct Key* a, int32_t n)
{
    while (n > 1) {
        const int32_t p = kpart(a, n);
        if (n - p > p) { ksort(a, p); a += p + 1; n -= p + 1; }
        else { ksort(a + p + 1, n - p - 1); n = p; }
    }
}

/* ------------------------------------------------------------------------------------------ the job */
/* [off, off + size) of the job's input, where it lies in guest memory; a copy (slot) only if the list cuts it */
static const uint8_t* in(J* j, uint32_t off, uint32_t size, int slot)
{
    static const uint8_t none[16];
    if (!size) return none;
    uint32_t k = 0;
    while (k < j->nel && off >= j->el[k].off + j->el[k].size) k++;
    if (k < j->nel && off >= j->el[k].off && (uint64_t)off + size <= (uint64_t)j->el[k].off + j->el[k].size) {
        const uint8_t* p = j->nj->read(j->nj, j->el[k].ea + (off - j->el[k].off), size);
        if (!p) { j->fb |= FB_EA; j->bad_ea = j->el[k].ea; j->bad_size = size; }
        return p;
    }
    if (j->capt[slot] < size) {
        uint8_t* p = (uint8_t*)realloc(j->tmp[slot], size + 4096u);
        if (!p) { j->fb |= FB_NOMEM; return NULL; }
        j->tmp[slot] = p; j->capt[slot] = size + 4096u;
    }
    uint8_t* const t = j->tmp[slot];
    for (uint32_t at = off; at < off + size; ) {
        while (k < j->nel && at >= j->el[k].off + j->el[k].size) k++;
        if (k == j->nel || at < j->el[k].off) { j->fb |= FB_BUF; j->bad_ea = off; j->bad_size = size; return NULL; }
        uint32_t m = j->el[k].off + j->el[k].size - at;
        if (m > off + size - at) m = off + size - at;
        const uint8_t* p = j->nj->read(j->nj, j->el[k].ea + (at - j->el[k].off), m);
        if (!p) { j->fb |= FB_EA; j->bad_ea = j->el[k].ea; j->bad_size = m; return NULL; }
        memcpy(t + (at - off), p, m);
        at += m;
    }
    return t;
}
static int room(J* j, uint32_t n)
{
    if (j->cap >= n) return 1;
    const uint32_t c = (n + 1023u) & ~1023u;
    free(j->born); free(j->out); free(j->rec); free(j->srt); free(j->key); free(j->dcp); free(j->dcr);
    j->born = (uint8_t*)malloc(32u * c); j->out = (uint8_t*)malloc(32u * c + 64u);
    j->rec = (uint8_t*)malloc(36u * c + 64u); j->srt = (uint8_t*)malloc(36u * c + 64u); j->key = (struct Key*)malloc(sizeof(struct Key) * c);
    j->dcp = (uint8_t*)malloc(32u * c + 64u); j->dcr = (uint8_t*)malloc(36u * c + 64u);
    j->cap = j->born && j->out && j->rec && j->srt && j->key && j->dcp && j->dcr ? c : 0;
    return j->cap != 0;
}
AI void st4(float* d, F4 v) { _mm_storeu_ps(d, v); }
AI void SW(J* j, uint32_t o, uint32_t v) { j->W[o >> 2] = v; P32(j->S + o, v); }

/* the frame's matrices, the births, the loop; 0 = declined */
static __attribute__((noinline)) int work(J* j, Frame* c)
{
    uint8_t* const S = j->S;
    const uint8_t* s0 = in(j, 0, 0x400, 0);
    if (!s0) return 0;
    for (int k = 0; k < 0x400; k += 16) {
        const I4 q = _mm_loadu_si128((const I4*)(s0 + k));
        _mm_store_si128((I4*)(S + k), q); _mm_storeu_si128((I4*)&j->W[k / 4], _mm_shuffle_epi8(q, BSW4));
    }
    /* the parts behind S: which are there is said by S */
    const uint32_t ncol = S[0x3E1], nborn = H16(S + 0x3B4), ntrail = H16(S + 0x3B6), trail_bytes = H16(S + 0x3B8), had = j->W[0x3B0 >> 2];
    if (ncol > 32u || S[0x3E0] > 2u || had > 0x4000u || nborn > 0x4000u || ntrail > 0x4000u) { j->fb |= FB_SIZE; j->bad_size = had; return 0; }
    uint32_t o = 0x400;
    const uint8_t *pic = NULL, *blk = NULL, *pts = NULL, *tri = NULL;
    if (S[0x7C]) { if (!(pic = in(j, o, 0x2400, 1))) return 0; o += 0x2400; }
    const uint32_t ocol = o;
    o += 128u * ncol;
    if (nborn) {
        const uint32_t np = H16(S + 0x1CC), nt = H16(S + 0x1CE);
        if (!(blk = in(j, o, 0x100, 2))) return 0;
        o += 0x100;
        if (np && !(pts = in(j, o, 16u * np, 3))) return 0;
        o += 16u * np;
        if (nt && !(tri = in(j, o, 12u * nt, 4))) return 0;
        o = (o + 12u * nt + 15u) & ~15u;
    }
    const uint32_t otrail = o, opart = o + trail_bytes;
    const uint32_t fresh = nborn + ntrail, count = had + fresh;
    if (!room(j, count + 2 * N)) { j->fb |= FB_NOMEM; return 0; }

    /* the matrices */
    c->lm = rows(S + 0x300);
    j->inv = inverse(&c->lm);
    const F4 X = _mm_setr_ps(1, 0, 0, 0), Y = _mm_setr_ps(0, 1, 0, 0), look = LF(S + 0xF0);
    const F4 org = LF(S + 0x110);
    st4(c->org, org); st4(c->cam, pt4(&j->inv, org));
    st4(c->axis, norm_or(rot4(&j->inv, LF(S + 0xE0)), X));
    st4(c->up, norm_or(rot4(&j->inv, look), Y));
    st4(c->look, norm_or(look, Y));
    for (int k = 0; k < 4; k++) {                            /* the planes, from the emitter's space to the world's */
        const F4 p = LF(S + 0xA0 + 16 * k);
        const F4 n = fma4(LF(S + 0x320), sp4(p, 2), fma4(LF(S + 0x310), sp4(p, 1), mul4(LF(S + 0x300), sp4(p, 0))));
        const F4 q = _mm_blend_ps(n, add4(sp4(p, 3), d3(j->inv.c[3], n)), 8), m = d3(q, q);
        st4(c->plane[k], _mm_blendv_ps(q, mul4(q, rsq4(m)), _mm_cmpgt_ps(m, EPS30)));
    }
    st4(c->wind, rot4(&j->inv, _mm_setr_ps(WF(0x390), WF(0x394), WF(0x398), 0)));
    if (ncol) {
        const uint8_t* C = in(j, ocol, 64u * ncol, 5);
        if (!C) return 0;
        for (uint32_t k = 0; k < ncol; k++) {
            const Mx m = cols(C + 64u * k);
            j->cfwd[k] = mulm(&j->inv, &m);
            j->cinv[k] = inverse(&j->cfwd[k]);
        }
    }
    {
        const Mx d = rows(S + 0x360), a = mulm(&d, &c->lm);
        c->em = mulm(&j->inv, &a);
    }
    c->vm = rows(S + 0x330);
    c->back = lane0(mul4(_mm_set1_ps(WF(0x1E0)), _mm_set1_ps(BF(0xBC888888u))));
    {
        const F4 f = sub4(_mm_set1_ps(WF(0x180)), _mm_set1_ps(WF(0x17C))), b = sub4(_mm_set1_ps(WF(0x3AC)), _mm_set1_ps(WF(0x3A8)));
        c->rfar = lane0(rcp4(_mm_blendv_ps(f, one4(), _mm_cmpgt_ps(one4(), f))));
        c->rbig = lane0(rcp4(_mm_blendv_ps(b, one4(), _mm_cmpgt_ps(one4(), b))));
    }
    /* the new particles */
    j->rs = j->W[0x2F8 >> 2]; j->rok = 0;
    if (nborn && !births(j, nborn, blk, pts, tri, j->born)) return 0;
    if (trail_bytes) {
        const uint8_t* e = in(j, otrail, trail_bytes, 0);
        if (!e) return 0;
        if (trail_bytes % 48u || trail(j, e, trail_bytes, j->born + 32u * nborn, ntrail) != ntrail) { j->fb |= FB_TRAIL; return 0; }
    } else if (ntrail) { j->fb |= FB_TRAIL; return 0; }
    /* all of them */
    Seg sg[2]; int ns = 0;
    if (had) {
        const uint8_t* p = in(j, opart, 32u * had, 0);
        if (!p) return 0;
        sg[ns].p = p; sg[ns++].n = had;
    }
    if (fresh) { sg[ns].p = j->born; sg[ns++].n = fresh; }
    c->alive = c->drawn = 0;
    if (ns) loop(j, c, sg, ns, pic);
    return 1;
}

#define REC 36u
static int run201(wws_njob* nj)
{
    static J201_TLS J* t_j;
    if (!t_j) { t_j = (J*)_mm_malloc(sizeof(J), 64); if (!t_j) { nj->fallback = FB_NOMEM; return 0; } memset(t_j, 0, sizeof *t_j); }
    J* j = t_j;
    j->nj = nj; j->fb = 0; j->nel = 0;
    const wws_nbuf* b = &nj->buf[1];
    const uint8_t* L = b->used && b->load && b->list && b->size && b->size <= 8u * 48u ? nj->read(nj, b->ea, b->size) : NULL;
    if (!L || !nj->params || nj->params_len < 8) { nj->fallback = FB_BUF; nj->bad_ea = b->ea; nj->bad_size = b->size; return 0; }
    uint32_t at = 0;
    for (uint32_t o = 0; o + 8 <= b->size; o += 8) {
        const uint32_t sz = R32(L + o) & 0x7FFFu, ea = R32(L + o + 4);
        if (!sz) continue;
        j->el[j->nel].off = at | (ea & 15u); j->el[j->nel].ea = ea; j->el[j->nel].size = sz; j->nel++;
        at += (sz + 15u) & ~15u;
    }
    Frame f;
    const unsigned csr = _mm_getcsr(), want = (csr & ~0xE07Fu) | SPU_MXCSR_RZFZ | 0x1F80u;
    if (csr != want) _mm_setcsr(want);
    const int ok = work(j, &f);
    if (csr != want) _mm_setcsr(csr);
    if (!ok) { nj->fallback = j->fb ? j->fb : FB_BUF; nj->bad_ea = j->bad_ea; nj->bad_size = j->bad_size; return 0; }

    /* the records in their order */
    const uint32_t n = f.drawn;
    uint8_t* rec = j->rec;
    if (n) {
        struct Key* const key = j->key;
        if (j->S[0x3E2]) {
            ksort(key, (int32_t)n);
            for (uint32_t k = 0; k < n; k++) memcpy(j->srt + REC * k, j->rec + REC * key[k].i, REC);
            rec = j->srt;
            SW(j, 0x3EC, (uint32_t)key[n - 1].k); SW(j, 0x3F0, (uint32_t)key[0].k);
        } else {
            const uint32_t d = (uint32_t)key[j->S[0x3E3] ? n - 1 : 0].k;   /* the job measures the first record only */
            if (j->S[0x3E3]) {
                for (uint32_t k = 0; k < n; k++) memcpy(j->srt + REC * k, j->rec + REC * (n - 1 - k), REC);
                rec = j->srt;
            }
            SW(j, 0x3EC, d); SW(j, 0x3F0, d);
        }
    }
    for (uint32_t k = 0; k < 3; k++) {                       /* nothing drawn: the inside-out box the job starts from */
        SW(j, 0x2E0 + 4 * k, n ? FB(f.lo[k]) : 0x7FFFFFFFu); SW(j, 0x2EC + 4 * k, n ? FB(f.hi[k]) : 0xFFFFFFFFu);
    }
    SW(j, 0x3B0, f.alive); SW(j, 0x3E4, n);
    memset(j->S + 0x3B4, 0, 6);
    /* the room in the frame's vertex buffer */
    const uint32_t bytes = (REC * n + 15u) & ~15u;
    uint32_t dst = 0;
    if (bytes) {
        const uint32_t old = nj->atomic_add(nj, j->W[0x128 >> 2], bytes);
        if (old + bytes <= j->W[0x12C >> 2]) dst = old;
        memset(rec + REC * n, 0, bytes - REC * n);
    }
    SW(j, 0x3E8, dst);
    /* for the checks only: the bytes the lifted job leaves as they were in its local store, and the half floats */
    const uint8_t *dp = NULL, *dr = NULL;
    if (!nj->job) {
        const uint32_t t = j->W[0x274 >> 2];
        memset(j->dcp, 0, 32u * f.alive); memset(j->dcr, 0, bytes);
        for (uint32_t k = 0; k < f.alive; k++) {
            uint8_t* d = j->dcp + 32 * k;
            memset(d + 16, WWS_DC_HALF, 12);
            if (j->out[32 * k + 31]) continue;
            d[31] = 1;
            if (t != 2 && t != 4) d[28] = 1;
            if (t < 2 || t > 5) d[26] = d[27] = 1;
        }
        for (uint32_t k = 0; k < n; k++) {
            uint8_t* d = j->dcr + REC * k;
            memset(d + 16, WWS_DC_HALF, 8); memset(d + 28, WWS_DC_HALF, 6); d[34] = d[35] = 1;
        }
        memset(j->dcr + REC * n, 1, bytes - REC * n);
        dp = j->dcp; dr = j->dcr;
    }
    const uint32_t hdr = R32(nj->params), pea = R32(nj->params + 4);
    nj->put(nj, hdr, j->S + 0x2E0, 0x120, NULL);
    for (uint32_t o = 0; o < 32u * f.alive; o += 0x4000u) {
        const uint32_t m = 32u * f.alive - o;
        nj->put(nj, pea + o, j->out + o, m > 0x4000u ? 0x4000u : m, dp ? dp + o : NULL);
    }
    if (dst) for (uint32_t o = 0; o < bytes; o += 0x4000u) nj->put(nj, dst + o, rec + o, bytes - o > 0x4000u ? 0x4000u : bytes - o, dr ? dr + o : NULL);
    return 1;
}

const wws_nmod wws_nmod_201 = { 201, "particle emitters", run201, NULL, s_reasons, 0x2u };
#if J201_V3 && defined(__clang__)
#pragma clang attribute pop
#endif
