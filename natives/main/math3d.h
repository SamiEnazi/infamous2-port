/* Vector and matrix math of the game, in plain SSE (SSE4.1; with FMA3 where the build has it).
 *
 * A Mat4 is four rows: the three axes and the position, so a point p becomes x*p.x + y*p.y + z*p.z + pos.
 * The results agree with the PS3's to the last digits, not to the bit: the PS3 fuses every multiply and add,
 * a processor without FMA3 rounds twice. What has to agree exactly is what happens to bad input: a zero
 * length or a zero determinant gives NaN here as it did there. */
#pragma once
#include "game_memory.h"

namespace game {

PC_INLINE Vec add(Vec a, Vec b) { return _mm_add_ps(a, b); }
PC_INLINE Vec sub(Vec a, Vec b) { return _mm_sub_ps(a, b); }
PC_INLINE Vec mul(Vec a, Vec b) { return _mm_mul_ps(a, b); }
#if defined(__FMA__)
PC_INLINE Vec mulAdd(Vec a, Vec b, Vec c) { return _mm_fmadd_ps(a, b, c); }         /* a*b + c */
PC_INLINE Vec subMul(Vec c, Vec a, Vec b) { return _mm_fnmadd_ps(a, b, c); }        /* c - a*b */
#else
PC_INLINE Vec mulAdd(Vec a, Vec b, Vec c) { return _mm_add_ps(_mm_mul_ps(a, b), c); }
PC_INLINE Vec subMul(Vec c, Vec a, Vec b) { return _mm_sub_ps(c, _mm_mul_ps(a, b)); }
#endif
PC_INLINE Vec splat(float f) { return _mm_set1_ps(f); }
PC_INLINE Vec zero() { return _mm_setzero_ps(); }
PC_INLINE Vec one() { return _mm_set1_ps(1.0f); }
template <int I> PC_INLINE Vec lane(Vec v) { return _mm_shuffle_ps(v, v, I * 0x55); }
PC_INLINE float first(Vec v) { return _mm_cvtss_f32(v); }
PC_INLINE Vec yzx(Vec v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 0, 2, 1)); }
PC_INLINE Vec zxy(Vec v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 1, 0, 2)); }
PC_INLINE Vec negate(Vec v) { return _mm_sub_ps(_mm_setzero_ps(), v); }
PC_INLINE Vec absolute(Vec v) { return _mm_andnot_ps(_mm_set1_ps(-0.0f), v); }
PC_INLINE Vec w0(Vec v) { return _mm_blend_ps(v, _mm_setzero_ps(), 8); }             /* a direction: w = 0 */
PC_INLINE Vec w1(Vec v) { return _mm_blend_ps(v, _mm_set1_ps(1.0f), 8); }            /* a point: w = 1 */

PC_INLINE Vec cross(Vec a, Vec b) { return yzx(subMul(mul(a, yzx(b)), yzx(a), b)); }
/* a.x*b.x + a.y*b.y + a.z*b.z in every lane */
PC_INLINE Vec dot3(Vec a, Vec b)
{
    const Vec p = mul(a, b);
    return add(add(lane<0>(p), lane<1>(p)), lane<2>(p));
}
PC_INLINE Vec dot4(Vec a, Vec b)
{
    const Vec p = mul(a, b), q = add(p, _mm_movehl_ps(p, p));
    return add(lane<0>(q), lane<1>(q));
}
/* 1/x and 1/sqrt(x). The last step changes nothing for a good x (the division is exact already); for x = 0 it
 * turns the infinity into the NaN the game gets there. */
PC_INLINE Vec reciprocal(Vec x)
{
    const Vec r = _mm_div_ps(one(), x);
    return mulAdd(subMul(one(), r, x), r, r);
}
PC_INLINE Vec inverseSqrt(Vec x)
{
    const Vec r = _mm_div_ps(one(), _mm_sqrt_ps(x));
    return mulAdd(subMul(one(), x, mul(r, r)), mul(r, splat(0.5f)), r);
}
PC_INLINE Vec normalize3(Vec v) { return mul(v, inverseSqrt(dot3(v, v))); }
PC_INLINE Vec normalize4(Vec v) { return mul(v, inverseSqrt(dot4(v, v))); }

struct Mat4 { Vec x, y, z, pos; };

PC_INLINE Mat4 loadMat4(Addr a) { return Mat4{loadVec(a), loadVec(a + 16), loadVec(a + 32), loadVec(a + 48)}; }
PC_INLINE void storeMat4(Addr a, const Mat4& m)
{
    storeVec(a, m.x); storeVec(a + 16, m.y); storeVec(a + 32, m.z); storeVec(a + 48, m.pos);
}
PC_INLINE Mat4 identity()
{
    return Mat4{_mm_setr_ps(1, 0, 0, 0), _mm_setr_ps(0, 1, 0, 0), _mm_setr_ps(0, 0, 1, 0), _mm_setr_ps(0, 0, 0, 1)};
}

/* a direction and a point through a matrix */
PC_INLINE Vec rotate(const Mat4& m, Vec v)
{
    return mulAdd(m.z, lane<2>(v), mulAdd(m.y, lane<1>(v), mul(m.x, lane<0>(v))));
}
PC_INLINE Vec transform(const Mat4& m, Vec p) { return add(rotate(m, p), m.pos); }
/* with a fourth column (a projection) */
PC_INLINE Vec transform4(const Mat4& m, Vec p) { return mulAdd(m.pos, lane<3>(p), rotate(m, p)); }
/* a matrix in the parent's space -> in the space the parent's matrix leads to (both affine: w is 0 0 0 1) */
PC_INLINE Mat4 compose(const Mat4& parent, const Mat4& child)
{
    return Mat4{rotate(parent, child.x), rotate(parent, child.y), rotate(parent, child.z), transform(parent, child.pos)};
}

/* The inverse's axes only: the transposed cross products of the axes over the determinant */
PC_INLINE Mat4 inverseAxes(const Mat4& m)
{
    const Vec c12 = cross(m.y, m.z), c20 = cross(m.z, m.x), c01 = cross(m.x, m.y);
    const Vec r = w0(reciprocal(dot3(c01, m.z)));
    const Vec lo = _mm_unpacklo_ps(c12, c01), hi = _mm_unpackhi_ps(c12, c01);
    const Vec lo0 = _mm_unpacklo_ps(c20, zero()), hi0 = _mm_unpackhi_ps(c20, zero());
    Mat4 i;
    i.x = mul(_mm_unpacklo_ps(lo, lo0), r);          /* c12.x c20.x c01.x 0 */
    i.y = mul(_mm_unpackhi_ps(lo, lo0), r);          /* c12.y c20.y c01.y 0 */
    i.z = mul(_mm_unpacklo_ps(hi, hi0), r);          /* c12.z c20.z c01.z 0 */
    i.pos = _mm_setr_ps(0, 0, 0, 1);
    return i;
}
/* The inverse of an affine matrix (rotation, scale, skew and position) */
PC_INLINE Mat4 inverse(const Mat4& m)
{
    Mat4 i = inverseAxes(m);
    i.pos = w1(rotate(i, negate(m.pos)));
    return i;
}

/* A unit quaternion's rotation matrix with the axes scaled by scale.x, .y, .z; no position */
PC_INLINE Mat4 rotationScale(Vec q, Vec scale)
{
    const Vec q2 = add(q, q), ww = lane<3>(q2), qy = yzx(q), qz = zxy(q);
    const Vec s = subMul(mul(qy, q2), qz, ww);                                       /* 2xy-2zw  2yz-2xw  2zx-2yw */
    const Vec t = mulAdd(qz, q2, mul(qy, ww));                                       /* 2xz+2yw  2xy+2zw  2yz+2xw */
    const Vec d = subMul(subMul(one(), qy, yzx(q2)), qz, zxy(q2));                   /* 1-2yy-2zz  1-2zz-2xx  1-2xx-2yy */
    Mat4 m;
    m.x = w0(mul(_mm_blend_ps(_mm_blend_ps(t, d, 1), s, 4), lane<0>(scale)));
    m.y = w0(mul(_mm_blend_ps(_mm_blend_ps(d, s, 1), t, 4), lane<1>(scale)));
    m.z = w0(mul(_mm_blend_ps(_mm_blend_ps(s, t, 1), d, 4), lane<2>(scale)));
    m.pos = _mm_setr_ps(0, 0, 0, 1);
    return m;
}
/* The axes of m made perpendicular and of length 1, starting from x; the position stays */
PC_INLINE Mat4 orthonormalize(const Mat4& m)
{
    const Vec x = normalize3(m.x), z = normalize3(cross(x, m.y)), y = normalize3(cross(z, x));
    return Mat4{w0(x), w0(y), w0(z), w1(m.pos)};
}

}   /* namespace game */
