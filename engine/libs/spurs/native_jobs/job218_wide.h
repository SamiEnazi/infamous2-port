/* job218_wide.h -- job218.c's loops over many joints at once: eight a step with AVX, four without. A pose lies in memory joint
 * by joint ({turn, place, scale}); here number k of four or eight joints is one register. */
#ifndef JOB218_WIDE_H
#define JOB218_WIDE_H
#include "job218_math.h"

#if !defined(NJ_V2) || defined(NJ_AVX1)
#define WIDE 8
typedef __m256 vf;
#define vadd _mm256_add_ps
#define vsub _mm256_sub_ps
#define vmul _mm256_mul_ps
#define vone(x) _mm256_set1_ps(x)
#ifdef __FMA__
#define vmad(a, b, c) _mm256_fmadd_ps((a), (b), (c))
#define vnmad(a, b, c) _mm256_fnmadd_ps((a), (b), (c))
#else
#define vmad(a, b, c) vadd(vmul((a), (b)), (c))
#define vnmad(a, b, c) vsub((c), vmul((a), (b)))
#endif
SI vf pair(v4 lo, v4 hi) { return _mm256_insertf128_ps(_mm256_castps128_ps256(lo), hi, 1); }
SI v4 half(vf v, int hi) { return hi ? _mm256_extractf128_ps(v, 1) : _mm256_castps256_ps128(v); }
SI void turn4(vf o[4])                      /* rows <-> columns, in each half */
{
    const vf a = _mm256_unpacklo_ps(o[0], o[1]), b = _mm256_unpackhi_ps(o[0], o[1]), c = _mm256_unpacklo_ps(o[2], o[3]), d = _mm256_unpackhi_ps(o[2], o[3]);
    o[0] = _mm256_shuffle_ps(a, c, 0x44); o[1] = _mm256_shuffle_ps(a, c, 0xEE); o[2] = _mm256_shuffle_ps(b, d, 0x44); o[3] = _mm256_shuffle_ps(b, d, 0xEE);
}
#else
#define WIDE 4
typedef __m128 vf;
#define vadd _mm_add_ps
#define vsub _mm_sub_ps
#define vmul _mm_mul_ps
#define vone(x) _mm_set1_ps(x)
#define vmad(a, b, c) mad((a), (b), (c))
#define vnmad(a, b, c) nmad((a), (b), (c))
SI vf pair(v4 lo, v4 hi) { (void)hi; return lo; }
SI v4 half(vf v, int hi) { (void)hi; return v; }
SI void turn4(vf o[4]) { _MM_TRANSPOSE4_PS(o[0], o[1], o[2], o[3]); }
#endif

/* vector `at` of WIDE joints of `step` vectors each -> its numbers */
SI void in_wide(const v4* p, int step, int at, vf o[4])
{
    for (int k = 0; k < 4; k++) o[k] = pair(p[step * k + at], p[step * (WIDE == 8 ? k + 4 : k) + at]);
    turn4(o);
}
/* the same from big-endian game data (48 bytes a joint) */
SI void in_wide_be(const uint8_t* p, int at, vf o[4])
{
    for (int k = 0; k < 4; k++) o[k] = pair(RV(p + 48 * k + at), WIDE == 8 ? RV(p + 48 * (k + 4) + at) : _mm_setzero_ps());
    turn4(o);
}
/* NaN -> 0 and infinity -> the largest float: the SPU's floats have neither, so nothing of that kind may reach the game */
#if WIDE == 8
SI vf vclean(vf x) { x = _mm256_and_ps(x, _mm256_cmp_ps(x, x, _CMP_ORD_Q)); return _mm256_min_ps(_mm256_max_ps(x, vone(-3.4028235e38f)), vone(3.4028235e38f)); }
#else
SI vf vclean(vf x) { x = _mm_and_ps(x, _mm_cmpord_ps(x, x)); return _mm_min_ps(_mm_max_ps(x, vone(-3.4028235e38f)), vone(3.4028235e38f)); }
#endif
SI void out_wide_be(uint8_t* p, int step, vf a, vf b, vf c, vf d)
{
    vf o[4] = { vclean(a), vclean(b), vclean(c), vclean(d) };
    turn4(o);
    for (int k = 0; k < 4; k++) { WV(p + step * k, half(o[k], 0)); if (WIDE == 8) WV(p + step * (k + 4), half(o[k], 1)); }
}

/* n joints from the character's space through `root` into the world (4x4), and times the inverse rest matrix `ib` (3x4) the skinning
 * palette. Both outputs have room for a multiple of 8 joints; reads up to 7 joints behind mp[n]. */
static void matrices(const jnt* mp, uint32_t n, const mat* root, const uint8_t* ib, uint8_t* world, uint8_t* pal)
{
    vf R[4][3]; float r[4][4];
    for (int i = 0; i < 4; i++) { _mm_storeu_ps(r[i], root->r[i]); for (int k = 0; k < 3; k++) R[i][k] = vone(r[i][k]); }
    const vf one = vone(1), zero = vone(0);
    for (uint32_t i = 0; i < n; i += WIDE) {
        uint8_t last[48 * WIDE]; const uint8_t* b = ib + 48 * i;
        if (i + WIDE > n) { memset(last, 0, sizeof last); memcpy(last, b, 48 * (n - i)); b = last; }
        vf q[4], t[4], s[4], L[3][3], M[4][3], I[4];
        in_wide((const v4*)&mp[i], 3, 0, q); in_wide((const v4*)&mp[i], 3, 1, t); in_wide((const v4*)&mp[i], 3, 2, s);
        /* the turn as a matrix, its rows scaled */
        const vf x2 = vadd(q[0], q[0]), y2 = vadd(q[1], q[1]), z2 = vadd(q[2], q[2]);
        const vf xx = vmul(q[0], x2), yy = vmul(q[1], y2), xw = vmul(q[3], x2), yw = vmul(q[3], y2), zw = vmul(q[3], z2);
        const vf oz = vnmad(q[2], z2, one);
        L[0][0] = vmul(vsub(oz, yy), s[0]); L[0][1] = vmul(vmad(q[0], y2, zw), s[0]); L[0][2] = vmul(vnmad(q[3], y2, vmul(q[0], z2)), s[0]);
        L[1][0] = vmul(vnmad(q[3], z2, vmul(q[0], y2)), s[1]); L[1][1] = vmul(vsub(oz, xx), s[1]); L[1][2] = vmul(vmad(q[1], z2, xw), s[1]);
        L[2][0] = vmul(vmad(q[0], z2, yw), s[2]); L[2][1] = vmul(vnmad(q[3], x2, vmul(q[1], z2)), s[2]); L[2][2] = vmul(vsub(vsub(one, yy), xx), s[2]);
        /* through the root */
        for (int k = 0; k < 3; k++) {
            for (int a = 0; a < 3; a++) M[a][k] = vmad(L[a][2], R[2][k], vmad(L[a][1], R[1][k], vmul(L[a][0], R[0][k])));
            M[3][k] = vadd(vmad(t[2], R[2][k], vmad(t[1], R[1][k], vmul(t[0], R[0][k]))), R[3][k]);
        }
        for (int a = 0; a < 4; a++) out_wide_be(world + 64 * i + 16 * a, 64, M[a][0], M[a][1], M[a][2], a == 3 ? one : zero);
        /* the palette: P[k] = M's column k over the inverse rest matrix's rows */
        vf P[3][4];
        in_wide_be(b, 0, I);
        for (int k = 0; k < 3; k++) for (int c = 0; c < 4; c++) P[k][c] = vmul(M[0][k], I[c]);
        in_wide_be(b, 16, I);
        for (int k = 0; k < 3; k++) for (int c = 0; c < 4; c++) P[k][c] = vmad(M[1][k], I[c], P[k][c]);
        in_wide_be(b, 32, I);
        for (int k = 0; k < 3; k++) {
            for (int c = 0; c < 4; c++) P[k][c] = vmad(M[2][k], I[c], P[k][c]);
            out_wide_be(pal + 48 * i + 16 * k, 48, P[k][0], P[k][1], P[k][2], vadd(P[k][3], M[3][k]));
        }
    }
}
#endif
