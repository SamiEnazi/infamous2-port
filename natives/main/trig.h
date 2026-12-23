/* Sine and cosine the way the game computes them (the polynomials of its vector library), and the rotations
 * built from them. */
#pragma once
#include "math3d.h"

namespace game {

struct SinCos { float s, c; };

PC_INLINE SinCos sinCos(float angle)
{
    const float turns = angle * 0.636619747f;                                        /* quarter turns */
    const int quarter = (int)(turns + __builtin_copysignf(0.5f, turns));
    const float r = (angle - (float)quarter * 1.57079625f) - (float)quarter * 7.54979013e-8f, r2 = r * r;
    const float c = ((-0.00136022491f * r2 + 0.0416566953f) * r2 - 0.499999017f) * r2 + 1.0f;
    const float s = ((-0.000195072702f * r2 + 0.00833207555f) * r2 - 0.166666523f) * (r2 * r) + r;
    SinCos o;
    o.s = quarter & 1 ? c : s;
    o.c = quarter & 1 ? s : c;
    if (quarter & 2) o.s = -o.s;
    if ((quarter + 1) & 2) o.c = -o.c;
    return o;
}

/* the length; 0 when the squared length is below the smallest normal float */
PC_INLINE Vec safeLength3(Vec v)
{
    const Vec l2 = dot3(v, v), big = _mm_cmpgt_ps(l2, splat(1.17549435e-38f));
    return _mm_and_ps(mul(inverseSqrt(l2), l2), big);
}

/* a rotation vector is the axis times the angle; below 0.0001 rad it counts as no rotation */
static const float kNoRotation = 9.99999975e-05f;

PC_INLINE Vec quatFromRotationVector(Vec v)
{
    const Vec length = safeLength3(v);
    if (first(length) < kNoRotation) return _mm_setr_ps(0, 0, 0, 1);
    const SinCos h = sinCos(first(length) * 0.5f);
    const Vec axis = mul(v, reciprocal(length));
    return normalize4(_mm_blend_ps(mul(axis, splat(h.s)), splat(h.c), 8));
}

PC_INLINE Mat4 rotationAboutAxis(Vec unitAxis, float angle)
{
    const SinCos t = sinCos(angle);
    const Vec a = w0(unitAxis), s = mul(a, splat(t.s)), k = splat(1.0f - t.c);
    const float sx = first(s), sy = first(lane<1>(s)), sz = first(lane<2>(s));
    Mat4 m;
    m.x = mulAdd(mul(a, lane<0>(a)), k, _mm_setr_ps(t.c, sz, -sy, 0));
    m.y = mulAdd(mul(a, lane<1>(a)), k, _mm_setr_ps(-sz, t.c, sx, 0));
    m.z = mulAdd(mul(a, lane<2>(a)), k, _mm_setr_ps(sy, -sx, t.c, 0));
    m.pos = _mm_setr_ps(0, 0, 0, 1);
    return m;
}

PC_INLINE Mat4 rotationFromVector(Vec v)
{
    const Vec length = safeLength3(v);
    if (first(length) < kNoRotation) return identity();
    return rotationAboutAxis(mul(v, reciprocal(length)), first(length));
}

/* quaternion product: the rotation b, then the rotation a */
PC_INLINE Vec quatMul(Vec a, Vec b)
{
    const Vec n = negate(a);
    const Vec px = _mm_shuffle_ps(_mm_shuffle_ps(a, a, _MM_SHUFFLE(2, 3, 2, 3)), n, _MM_SHUFFLE(0, 1, 1, 0));   /*  w  z -y -x */
    const Vec zw = _mm_shuffle_ps(n, a, _MM_SHUFFLE(0, 3, 1, 2));                                               /* -z -y  w  x */
    const Vec py = _mm_shuffle_ps(zw, zw, _MM_SHUFFLE(1, 3, 2, 0));                                             /* -z  w  x -y */
    const Vec yx = _mm_shuffle_ps(a, n, _MM_SHUFFLE(2, 0, 3, 1));                                               /*  y  w -x -z */
    const Vec pz = _mm_shuffle_ps(yx, yx, _MM_SHUFFLE(3, 1, 2, 0));                                             /*  y -x  w -z */
    return mulAdd(pz, lane<2>(b), mulAdd(py, lane<1>(b), mulAdd(px, lane<0>(b), mul(a, lane<3>(b)))));
}

}   /* namespace game */
