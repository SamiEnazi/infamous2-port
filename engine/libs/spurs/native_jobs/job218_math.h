/* job218_math.h -- the small vector library of the character animation job (job218.c): quaternions, joint transforms,
 * 3x4 matrices, the angle functions. Plain SSE floats (a multiply-add is one instruction where the CPU has FMA3, two
 * elsewhere). The fits for sine, arc cosine, arc tangent and the exponential are the ones the game uses, so a pose is the
 * game's within a few units in the last place.
 *   quaternion = x y z w; a joint = rotation, translation, scale (16 bytes each, w of the last two unused);
 *   matrix = three axis rows + the translation row; a point p goes through it as p.x r0 + p.y r1 + p.z r2 + r3. */
#ifndef JOB218_MATH_H
#define JOB218_MATH_H
#include <stdint.h>
#include <string.h>
#include <immintrin.h>

typedef __m128 v4;
typedef struct { v4 q, t, s; } jnt;
typedef struct { v4 r[4]; } mat;
#define SI static inline __attribute__((always_inline))

#ifdef __FMA__
SI v4 mad(v4 a, v4 b, v4 c) { return _mm_fmadd_ps(a, b, c); }      /* a b + c */
SI v4 nmad(v4 a, v4 b, v4 c) { return _mm_fnmadd_ps(a, b, c); }    /* c - a b */
SI float fmad(float a, float b, float c) { return _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(c))); }
#else
SI v4 mad(v4 a, v4 b, v4 c) { return _mm_add_ps(_mm_mul_ps(a, b), c); }
SI v4 nmad(v4 a, v4 b, v4 c) { return _mm_sub_ps(c, _mm_mul_ps(a, b)); }
SI float fmad(float a, float b, float c) { return a * b + c; }
#endif
#define add4 _mm_add_ps
#define sub4 _mm_sub_ps
#define mul4 _mm_mul_ps
#define SPL(v, i) _mm_shuffle_ps((v), (v), _MM_SHUFFLE(i, i, i, i))
#define F1(x) _mm_set1_ps(x)
SI v4 V(float x, float y, float z, float w) { return _mm_setr_ps(x, y, z, w); }
SI float X(v4 v) { return _mm_cvtss_f32(v); }
SI float Y(v4 v) { return _mm_cvtss_f32(SPL(v, 1)); }
SI float Z(v4 v) { return _mm_cvtss_f32(_mm_movehl_ps(v, v)); }
SI float W(v4 v) { return _mm_cvtss_f32(SPL(v, 3)); }
SI v4 xyz0(v4 v) { return _mm_blend_ps(v, _mm_setzero_ps(), 8); }
SI v4 withw(v4 v, v4 w) { return _mm_blend_ps(v, w, 8); }
#define IDQ _mm_setr_ps(0, 0, 0, 1)
SI v4 yzx(v4 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 0, 2, 1)); }
SI v4 zxy(v4 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 1, 0, 2)); }
SI v4 neg4(v4 v) { return _mm_xor_ps(v, _mm_set1_ps(-0.0f)); }
SI v4 conj4(v4 q) { return _mm_xor_ps(q, _mm_setr_ps(-0.0f, -0.0f, -0.0f, 0)); }
SI float absf(float x) { return _mm_cvtss_f32(_mm_andnot_ps(_mm_set_ss(-0.0f), _mm_set_ss(x))); }
SI float sqrf(float x) { return x > 0 ? _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(x))) : 0.0f; }
/* 1 / x; 0 gives a big finite number, as on the SPU (a later multiply by 0 is then 0, not NaN) */
SI float rcpf(float x) { return x != 0 ? 1.0f / x : 3e38f; }
SI v4 rcp4(v4 x) { return _mm_max_ps(_mm_min_ps(_mm_div_ps(F1(1), x), F1(3e38f)), F1(-3e38f)); }
SI float rsqf(float x) { return 1.0f / _mm_cvtss_f32(_mm_sqrt_ss(_mm_max_ss(_mm_set_ss(x), _mm_set_ss(1e-30f)))); }

SI v4 dot3v(v4 a, v4 b)      /* the dot product in lane 0 */
{
    const v4 m = mul4(a, b);
    return _mm_add_ss(_mm_add_ss(m, SPL(m, 1)), _mm_movehl_ps(m, m));
}
SI float dot3(v4 a, v4 b) { return _mm_cvtss_f32(dot3v(a, b)); }
SI float dot4(v4 a, v4 b)
{
    const v4 m = mul4(a, b), s = add4(m, _mm_movehl_ps(m, m));
    return _mm_cvtss_f32(_mm_add_ss(s, SPL(s, 1)));
}
SI v4 cross(v4 a, v4 b) { return yzx(nmad(b, yzx(a), mul4(a, yzx(b)))); }
SI v4 scale(v4 v, float f) { return mul4(v, F1(f)); }
SI v4 norm3(v4 v) { return scale(v, rsqf(dot3(v, v))); }
SI v4 norm4(v4 q) { return scale(q, rsqf(dot4(q, q))); }
SI v4 norm3or(v4 v, v4 other) { const float d = dot3(v, v); return d > 1e-30f ? scale(v, rsqf(d)) : other; }     /* too short: `other` */
SI float len3(v4 v) { return sqrf(dot3(v, v)); }
SI v4 lerp(v4 a, v4 b, float t) { return mad(sub4(b, a), F1(t), a); }

/* a (x) b */
SI v4 qmul(v4 a, v4 b)
{
    const v4 wzyx = _mm_shuffle_ps(a, a, _MM_SHUFFLE(0, 1, 2, 3)), zwxy = _mm_shuffle_ps(a, a, _MM_SHUFFLE(1, 0, 3, 2)), yxwz = _mm_shuffle_ps(a, a, _MM_SHUFFLE(2, 3, 0, 1));
    v4 r = mul4(a, SPL(b, 3));
    r = mad(SPL(b, 0), _mm_xor_ps(wzyx, _mm_setr_ps(0, 0, -0.0f, -0.0f)), r);
    r = mad(SPL(b, 1), _mm_xor_ps(zwxy, _mm_setr_ps(-0.0f, 0, 0, -0.0f)), r);
    return mad(SPL(b, 2), _mm_xor_ps(yxwz, _mm_setr_ps(0, -0.0f, 0, -0.0f)), r);
}
SI v4 qrot(v4 q, v4 v)       /* v turned by q */
{
    const v4 c = add4(cross(q, v), mul4(SPL(q, 3), v));
    return mad(F1(2), cross(q, c), v);
}
SI v4 nlerp_id(v4 q, float t) /* from no rotation to q */
{
    const v4 r = lerp(IDQ, q, t); const float d = dot4(r, r);
    return d > 1e-30f ? scale(r, rsqf(d)) : IDQ;
}

/* ---- matrices ---- */
SI mat q2rot(v4 q)
{
    const v4 a = zxy(q), b = yzx(q), q2 = add4(q, q), w2 = SPL(q2, 3);
    const v4 D = nmad(a, zxy(q2), nmad(b, yzx(q2), F1(1)));          /* 1 - 2yy - 2zz, 1 - 2zz - 2xx, 1 - 2xx - 2yy */
    const v4 P = mad(a, q2, mul4(b, w2)), M = nmad(a, w2, mul4(b, q2)), z = _mm_setzero_ps();
    mat m;
    m.r[0] = _mm_blend_ps(_mm_blend_ps(_mm_blend_ps(D, P, 2), M, 4), z, 8);
    m.r[1] = _mm_blend_ps(_mm_blend_ps(_mm_blend_ps(M, D, 2), P, 4), z, 8);
    m.r[2] = _mm_blend_ps(_mm_blend_ps(_mm_blend_ps(P, M, 2), D, 4), z, 8);
    m.r[3] = IDQ;
    return m;
}
SI mat j2mat(const jnt* j)
{
    mat m = q2rot(j->q);
    m.r[0] = mul4(m.r[0], SPL(j->s, 0)); m.r[1] = mul4(m.r[1], SPL(j->s, 1)); m.r[2] = mul4(m.r[2], SPL(j->s, 2));
    m.r[3] = withw(j->t, IDQ);
    return m;
}
SI v4 mdir(const mat* m, v4 v) { return mad(SPL(v, 2), m->r[2], mad(SPL(v, 1), m->r[1], mul4(SPL(v, 0), m->r[0]))); }
SI v4 mpoint(const mat* m, v4 v) { return add4(mdir(m, v), m->r[3]); }
SI mat mmul(const mat* a, const mat* b)     /* first a, then b */
{
    mat m;
    for (int i = 0; i < 3; i++) m.r[i] = mdir(b, a->r[i]);
    m.r[3] = mpoint(b, a->r[3]);
    return m;
}
SI mat mmul4(const mat* a, const mat* b)    /* with the w column */
{
    mat m;
    for (int i = 0; i < 4; i++) m.r[i] = mad(SPL(a->r[i], 3), b->r[3], mdir(b, a->r[i]));
    return m;
}
/* some of x y z is NaN or infinite: a value the SPU (no NaN or infinity in its floats) would have kept as a finite number */
SI int bad3(v4 v) { const v4 ex = _mm_castsi128_ps(_mm_set1_epi32(0x7F800000)); return _mm_movemask_ps(_mm_cmpeq_ps(_mm_and_ps(v, ex), ex)) & 7; }
SI mat minv3(const mat* a)                  /* the 3x3's inverse; row 3 = 0 0 0 1; a flat one (a part scaled to 0) gives 0, not huge rows that overflow later */
{
    const v4 c0 = cross(a->r[1], a->r[2]), c1 = cross(a->r[2], a->r[0]), c2 = cross(a->r[0], a->r[1]), z = _mm_setzero_ps();
    const float det = dot3(c2, a->r[2]);
    const v4 d = F1(absf(det) > 1e-30f ? 1.0f / det : 0.0f);
    const v4 l = _mm_unpacklo_ps(c0, c1), h = _mm_unpackhi_ps(c0, c1);
    mat m;
    m.r[0] = mul4(xyz0(_mm_shuffle_ps(l, c2, _MM_SHUFFLE(3, 0, 1, 0))), d);
    m.r[1] = mul4(xyz0(_mm_shuffle_ps(l, c2, _MM_SHUFFLE(3, 1, 3, 2))), d);
    m.r[2] = mul4(xyz0(_mm_shuffle_ps(h, c2, _MM_SHUFFLE(3, 2, 1, 0))), d);
    m.r[3] = IDQ; (void)z;
    return m;
}
SI mat minv(const mat* a)
{
    mat m = minv3(a);
    m.r[3] = withw(neg4(mdir(&m, a->r[3])), IDQ);
    return m;
}
SI mat mortho(const mat* a)                 /* axes made square and unit length: x kept, z = x X y, y = z X x */
{
    mat m;
    m.r[0] = xyz0(norm3(a->r[0]));
    m.r[2] = xyz0(norm3(cross(m.r[0], a->r[1])));
    m.r[1] = xyz0(norm3(cross(m.r[2], m.r[0])));
    m.r[3] = withw(a->r[3], IDQ);
    return m;
}
SI mat unscale(mat m, v4 s) { const v4 r = rcp4(s); m.r[0] = mul4(m.r[0], SPL(r, 0)); m.r[1] = mul4(m.r[1], SPL(r, 1)); m.r[2] = mul4(m.r[2], SPL(r, 2)); return m; }
static v4 perp3(v4 a)                       /* some unit vector at a right angle to a */
{
    const float x = X(a), y = Y(a), z = Z(a);
    v4 b;
    if (absf(x) > absf(y)) b = absf(y) > absf(z) ? V(y, -x, 0, 0) : V(z, 0, -x, 0);
    else b = absf(x) > absf(z) ? V(y, -x, 0, 0) : V(0, z, -y, 0);
    return norm3(cross(a, b));
}
SI mat maxes(v4 x, v4 y)                    /* a square basis from two axes */
{
    mat m;
    m.r[0] = xyz0(norm3or(x, V(1, 0, 0, 0)));
    const v4 c = cross(m.r[0], y); const float l = len3(c);
    m.r[2] = xyz0(1e-4f > l ? perp3(m.r[0]) : scale(c, 1.0f / l));
    m.r[1] = xyz0(cross(m.r[2], m.r[0]));
    m.r[3] = IDQ;
    return m;
}
static v4 m2q(const mat* a)
{
    float m[3][4], q[4];
    for (int i = 0; i < 3; i++) _mm_storeu_ps(m[i], a->r[i]);
    const float tr = m[0][0] + m[1][1] + m[2][2];
    if (tr > 0) {
        const float s = sqrf(tr + 1.0f), f = 0.5f / s;
        return V((m[1][2] - m[2][1]) * f, (m[2][0] - m[0][2]) * f, (m[0][1] - m[1][0]) * f, s * 0.5f);
    }
    static const int nx[3] = { 1, 2, 0 };
    int i = m[1][1] > m[0][0];
    if (m[2][2] > m[i][i]) i = 2;
    const int j = nx[i], k = nx[j];
    const float s = sqrf(m[i][i] - (m[j][j] + m[k][k]) + 1.0f), f = s != 0 ? 0.5f / s : 0;
    q[i] = s * 0.5f;
    q[3] = (m[j][k] - m[k][j]) * f;
    q[j] = (m[i][j] + m[j][i]) * f;
    q[k] = (m[i][k] + m[k][i]) * f;
    return _mm_loadu_ps(q);
}

/* ---- angles (the game's own fits) ---- */
#define PI_ 3.1415925f
#define HPI 1.57079625f
SI v4 sin4(v4 x, int plus)                  /* sin(x + plus quarter turns) */
{
    const v4 k = mul4(x, F1(0.636619747f));
    const __m128i n = _mm_cvttps_epi32(add4(k, _mm_or_ps(_mm_and_ps(k, F1(-0.0f)), F1(0.5f))));
    const v4 nf = _mm_cvtepi32_ps(n), r = nmad(nf, F1(7.54978942e-08f), nmad(nf, F1(1.57079613f), x)), r2 = mul4(r, r);
    const v4 s = mad(mad(mad(r2, F1(-0.000195072687f), F1(0.00833207555f)), r2, F1(-0.166666523f)), mul4(r2, r), r);
    const v4 c = mad(mad(mad(r2, F1(-0.00136022479f), F1(0.0416566916f)), r2, F1(-0.499999017f)), r2, F1(1));
    const __m128i m = _mm_add_epi32(n, _mm_set1_epi32(plus));
    const v4 v = _mm_blendv_ps(s, c, _mm_castsi128_ps(_mm_slli_epi32(m, 31)));
    return _mm_xor_ps(v, _mm_castsi128_ps(_mm_slli_epi32(_mm_and_si128(m, _mm_set1_epi32(2)), 30)));
}
SI void sincos1(float x, float* s, float* c)
{
    const float k = x * 0.636619747f;
    const int n = _mm_cvttss_si32(_mm_set_ss(k + (k < 0 ? -0.5f : 0.5f)));
    const float nf = (float)n, r = fmad(nf, -7.54978942e-08f, fmad(nf, -1.57079613f, x)), r2 = r * r;
    const float sp = fmad(fmad(fmad(r2, -0.000195072687f, 0.00833207555f), r2, -0.166666523f), r2 * r, r);
    const float cp = fmad(fmad(fmad(r2, -0.00136022479f, 0.0416566916f), r2, -0.499999017f), r2, 1.0f);
    const float a = n & 1 ? cp : sp, b = n & 1 ? sp : cp;
    *s = n & 2 ? -a : a;
    *c = (n + 1) & 2 ? -b : b;
}
SI float acos1(float c)
{
    const float a = absf(c), a2 = a * a;
    const float p = fmad(fmad(fmad(fmad(a, -0.0012624911f, 0.0066700899f), a, -0.0170881264f), a, 0.0308918804f), a2 * a2,
                         fmad(fmad(fmad(a, -0.0501743034f, 0.0889789909f), a, -0.214598805f), a, HPI));
    const float r = sqrf(1.0f - a) * p;
    return c < 0 ? PI_ - r : r;
}
SI float atan2_(float y, float x)
{
    float t = y * rcpf(x), off = 0;
    if (absf(t) > 1.0f) { off = t < 0 ? -HPI : HPI; t = -1.0f / t; }
    const float u = t * t, u2 = u * u, u4 = u2 * u2;
    const float lo = fmad(fmad(fmad(u, -0.142088994f, 0.199935511f), u, -0.333331466f), u * t, t + off);
    const float r = fmad(fmad(fmad(fmad(fmad(u, 0.00286622578f, -0.0161657371f), u, 0.0429096147f), u, -0.0752896369f), u, 0.106562637f), u4 * t, lo);
    return x < 0 ? r + (y < 0 ? -PI_ : PI_) : r;
}
static float exp_(float x)
{
    const float k = x * 1.44269502f;
    if (k < -125.0f) return 0;
    const int n = _mm_cvttss_si32(_mm_set_ss(k > 127.0f ? 127.0f : k + (x < 0 ? -0.5f : 0.5f)));
    const float nf = (float)n, r = fmad(nf, -1.1730463e-07f, fmad(nf, -0.693147063f, x)), r2 = r * r;
    const float a = r2 * 0.0999748558f, b = r * fmad(r2, 0.00832082517f, 0.49999997f);
    const union { uint32_t u; float f; } p = { (uint32_t)(n + 127) << 23 };
    return (a + b + 1.0f) / (a - b + 1.0f) * p.f;
}
/* a wrapped to -pi .. pi */
SI float wrap_pi(float a)
{
    if (!(absf(a) > PI_)) return a;
    const float y = 6.28318501f, x = a + PI_;
    float r = fmad(-y, _mm_cvtss_f32(_mm_floor_ss(_mm_setzero_ps(), _mm_set_ss(x / y))), x);
    if (r < 0) r += y;
    return r - PI_;
}
static v4 slerp(v4 a, v4 b, float t)
{
    float d = dot4(a, b), ka = 1.0f - t, kb = t;
    if (d < 0) { d = -d; b = neg4(b); }
    if (d < 0.998999953f) {
        const v4 s = sin4(mul4(V(1, ka, t, 0), F1(acos1(d))), 0);
        const float r = 1.0f / X(s);
        ka = Y(s) * r; kb = Z(s) * r;
    }
    return mad(a, F1(ka), mul4(b, F1(kb)));
}
SI mat axis_angle(v4 ax, float ang)
{
    float s, c; sincos1(ang, &s, &c);
    const v4 a = xyz0(ax), as = scale(a, s), k = scale(a, 1.0f - c);
    const v4 ss = _mm_xor_ps(as, _mm_setr_ps(-0.0f, -0.0f, -0.0f, 0)), z = _mm_setzero_ps();
    /* rows: (c, z, -y), (-z, c, x), (y, -x, c) + (1 - c) a a^T */
    const float x = X(as), y = Y(as), zz = Z(as); (void)ss; (void)z;
    mat m;
    m.r[0] = mad(SPL(a, 0), k, V(c, zz, -y, 0));
    m.r[1] = mad(SPL(a, 1), k, V(-zz, c, x, 0));
    m.r[2] = mad(SPL(a, 2), k, V(y, -x, c, 0));
    m.r[3] = IDQ;
    return m;
}
SI v4 quat_aa(v4 axis, float half)          /* unit axis, half angle */
{
    float s, c; sincos1(half, &s, &c);
    return norm4(withw(scale(axis, s), F1(c)));
}
/* the angle between two vectors and (ax != NULL) the axis that turns a into b */
static float angle_between(v4 a, v4 b, v4* ax)
{
    const float la = len3(a), lb = len3(b);
    if (1e-4f > la || 1e-4f > lb) { if (ax) *ax = V(1, 0, 0, 0); return 0; }
    a = scale(a, 1.0f / la); b = scale(b, 1.0f / lb);
    if (ax) {
        const v4 c = cross(a, b); const float l = len3(c);
        *ax = l > 1e-8f ? scale(c, 1.0f / l) : perp3(a);
    }
    const float d = dot3(a, b);
    return acos1(d > 1 ? 1 : d < -1 ? -1 : d);
}
/* XYZ Euler angles of a rotation and back (rotation = Rx Ry Rz, row vectors) */
static void q2euler(v4 q, float e[3])
{
    const float x = X(q), y = Y(q), z = Z(q), w = W(q), xx = x * x, yy = y * y, zz = z * z, ww = w * w;
    const float s = 2 * (w * y - x * z), a = absf(s);
    const int big = a > 0.5f;
    /* a turn not quite unit long can give |s| a hair over 1: the SPU's square root (x * its 1/sqrt estimate, which takes |x|) then
     * goes negative and the angle runs on past 90 degrees, smoothly; cut off at 90 the steps driven by this angle (op 8 curves) put
     * joints elsewhere, and a punch's arm sent the game back to its last save (2026-12-18) */
    const float g = big ? a * -0.5f + 0.5f : a * a, r = big ? -2.0f * (g < 0 ? -sqrf(-g) : sqrf(g)) : a;
    const float as = r + r * g * (g * -0.504400551f + 0.933933198f) / ((g + -5.54846716f) * g + 5.60360289f) + (big ? HPI : 0);
    e[0] = atan2_(2 * (y * z + w * x), (zz + ww) - (xx + yy));
    e[1] = s > 0 ? as : -as;
    e[2] = atan2_(2 * (x * y + w * z), (xx + ww) - (yy + zz));
}
static v4 euler2q(float ax, float ay, float az)
{
    float sx, cx, sy, cy, sz, cz;
    sincos1(ax, &sx, &cx); sincos1(ay, &sy, &cy); sincos1(az, &sz, &cz);
    mat m;
    m.r[0] = V(cy * cz, cy * sz, -sy, 0);
    m.r[1] = V(sx * sy * cz - cx * sz, sx * sy * sz + cx * cz, sx * cy, 0);
    m.r[2] = V(cx * sy * cz + sx * sz, cx * sy * sz - sx * cz, cx * cy, 0);
    return m2q(&m);
}
#endif
