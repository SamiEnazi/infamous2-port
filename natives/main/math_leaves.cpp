/* Small math functions of the game's main thread, written as PC code: the float library's fmod, atan2 and floor
 * (Dinkumware's, with its special cases), float to half, sine and cosine, quadratic roots, planes of triangles,
 * quaternions from matrices and from Euler angles, closest points, the hex grid's cells and a sort comparison.
 * They call nothing of the game; the few cases that would (the math error of fmod) or that read memory the
 * original never wrote (stack garbage) are left to the game (bool functions return false, having touched nothing).
 *
 * Same output, not the same bytes: rounding may differ in the last bits (the PS3 fuses multiply-adds, its
 * estimates of 1/x and 1/sqrt(x) are refined once; here the division is exact and refined the same way), but
 * every branch, compare (NaN = unordered), integer conversion and memory word is the original's. */
#include "math_leaves.h"
#include "math3d.h"
#include "nan_check.h"

namespace game {
namespace {

const int kGroup = 2;                                           /* PS3_PC_MATH2: nan_check.h reports under this group */

/* ---- scalars ---- */
PC_INLINE float argFloat(const ppu_context* c, int f) { return (float)c->fpr[f]; }       /* as stfs leaves it */
PC_INLINE void returnFloat(ppu_context* c, float f) { c->fpr[1] = (double)f; }
PC_INLINE uint32_t bitsOf(float f) { uint32_t v; memcpy(&v, &f, 4); return v; }
PC_INLINE float fromBits(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }
PC_INLINE uint16_t load16(Addr a) { uint16_t v; memcpy(&v, vm_base + a, 2); return __builtin_bswap16(v); }
PC_INLINE void store16(Addr a, uint16_t v)
{
    if (__builtin_expect(g_ppu_st_pmap[a >> 12] == 1, 1)) {
        const uint16_t b = __builtin_bswap16(v);
        memcpy(vm_base + a, &b, 2);
        __atomic_signal_fence(__ATOMIC_SEQ_CST);
        if (__builtin_expect(__atomic_load_n(&g_ppu_st_pmap[a >> 12], __ATOMIC_RELAXED) != 1, 0)) ppu_store_pm_recheck(a, 2);
        return;
    }
    ppu_lean_st16(a, v);
}
/* a*b + c, fused where the processor can (the PS3's fmadds) */
PC_INLINE float fmadd(float a, float b, float c)
{
#if defined(__FMA__)
    return _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(c)));
#else
    return a * b + c;
#endif
}
/* c - a*b (fnmsubs) */
PC_INLINE float fnmsub(float a, float b, float c)
{
#if defined(__FMA__)
    return _mm_cvtss_f32(_mm_fnmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(c)));
#else
    return c - a * b;
#endif
}
PC_INLINE float squareRoot(float x) { return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(x))); }
PC_INLINE float floorOf(float x) { const __m128 v = _mm_set_ss(x); return _mm_cvtss_f32(_mm_round_ss(v, v, _MM_FROUND_TO_NEG_INF | _MM_FROUND_NO_EXC)); }
/* fctiwz: toward zero, saturating; NaN -> INT_MIN */
PC_INLINE int32_t toIntTruncated(float x)
{
    if (!(x < 2147483648.0f)) return x != x ? INT32_MIN : INT32_MAX;
    return _mm_cvttss_si32(_mm_set_ss(x));                      /* below -2^31: INT_MIN, as fctiwz */
}

/* ---- vectors ---- */
static const float kFltMin = 1.17549435e-38f;                   /* the smallest normal float: below it a length is 0 */
/* the length from a squared length in every lane: the refined 1/sqrt times the square, 0 below the smallest normal */
PC_INLINE Vec lengthOfSquare(Vec s) { return _mm_and_ps(mul(inverseSqrt(s), s), _mm_cmpgt_ps(s, splat(kFltMin))); }
PC_INLINE Vec lanesXY(Vec v) { const Vec p = mul(v, v); return add(lane<0>(p), lane<1>(p)); }    /* x*x + y*y */
PC_INLINE Vec noZ(Vec v) { return _mm_blend_ps(v, zero(), 4); }                            /* z = 0 */
/* lanes y z x y; the game's cross product keeps its x in w */
PC_INLINE Vec yzxy(Vec v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(1, 0, 2, 1)); }
PC_INLINE Vec crossKeepW(Vec a, Vec b) { return yzxy(subMul(mul(a, yzxy(b)), yzxy(a), b)); }
template <int I> PC_INLINE float laneOf(Vec v) { return first(lane<I>(v)); }

/* ---- Dinkumware's float classes ---- */
enum { kFinite = -1, kZero = 0, kInfinity = 1, kNotNumber = 2 };
PC_INLINE int classOf(float f)
{
    const uint32_t b = bitsOf(f) & 0x7FFFFFFFu;
    if (b >= 0x7F800000u) return b == 0x7F800000u ? kInfinity : kNotNumber;
    return b ? kFinite : kZero;
}

/* x mod y of finite, nonzero x and y: exact (as the game's loop of scaled subtractions), the sign of x */
static float exactRemainder(float x, float y)
{
    uint32_t ux = bitsOf(x);
    const uint32_t uy = bitsOf(y) & 0x7FFFFFFFu, sign = ux & 0x80000000u;
    ux &= 0x7FFFFFFFu;
    if (ux <= uy) return ux == uy ? fromBits(sign) : x;
    int ex = (int)(ux >> 23), ey = (int)(uy >> 23);
    uint32_t mx = ux & 0x7FFFFFu, my = uy & 0x7FFFFFu;
    if (ex) mx |= 0x800000u; else { ex = 1; while (!(mx & 0x800000u)) { mx <<= 1; ex--; } }
    if (ey) my |= 0x800000u; else { ey = 1; while (!(my & 0x800000u)) { my <<= 1; ey--; } }
    for (; ex > ey; ex--) { if (mx >= my) mx -= my; mx <<= 1; }
    if (mx >= my) mx -= my;
    if (!mx) return fromBits(sign);
    while (!(mx & 0x800000u)) { mx <<= 1; ex--; }
    const uint32_t r = ex > 0 ? ((uint32_t)ex << 23) | (mx & 0x7FFFFFu) : mx >> (1 - ex);
    return fromBits(r | sign);
}

/* the arc tangent of a ratio in [0, inf), and which of the 12 sectors it lies in (Dinkumware's _FAtan) */
static float atanSector(float z, uint32_t sector)
{
    static const uint32_t kBase[8] = {0x00000000u, 0x3F060A92u, 0x3FC90FDBu, 0x3F860A92u, 0x3FC90FDBu, 0x40060A92u, 0x40490FDBu, 0x40278D36u};
    const float kSqrt3 = 1.73205078f;
    if (z > 0.267949194f) { sector |= 1; z = fmadd(z, kSqrt3, -1.0f) / (z + kSqrt3); }   /* fmsubs: z*sqrt3 - 1 */
    if (-0.000244140625f > z || z > 0.000244140625f) {
        const float z2 = z * z, a = fmadd(z2, 0.0828021392f, 0.848308086f);
        z = fmadd(z * z2, 0.51497519f, z) / fmadd(z2, a, 1.0f);
    }
    if (sector & 2) z = -z;
    z += fromBits(kBase[sector & 7]);
    return sector & 8 ? -z : z;
}

/* ---- quadratic roots (004F3C68): a t^2 + b t + c = 0, the two in order ---- */
struct Roots { int n; float r0, r1; };
static Roots quadratic(float a, float b, float c)
{
    Roots q = {0, 0.0f, 0.0f};
    const float disc = fmadd(b, b, c * (a * -4.0f));
    if (disc < 0.0f) return q;
    const float sign = b >= 0.0f ? 1.0f : -1.0f, root = squareRoot(disc), bb = fmadd(sign, root, b);
    if (root < 9.99999975e-05f) { q.n = 1; q.r0 = (b * -0.5f) / a; return q; }
    const float h = bb * -0.5f;
    q.n = 2; q.r0 = h / a; q.r1 = c / h;
    if (!(q.r1 >= q.r0)) { const float t = q.r0; q.r0 = q.r1; q.r1 = t; }
    return q;
}

/* ---- 004F3D08: one step of travel toward a distance with an acceleration profile (p, q, s = v.x, v.y, v.z).
 * result = the new place, speed = what it writes through its pointer; false = the roots ran out (the game reads
 * a stack word it never wrote there: left to it) ---- */
struct Travel { bool slow; float result, speed; };
static bool travel(Vec v, float at, float target, float limit, Travel* o)
{
    const float p = laneOf<0>(v), q = laneOf<1>(v), s = laneOf<2>(v);
    o->slow = !(p >= 9.99999975e-05f);
    if (o->slow) { o->speed = 0.0f; return true; }                   /* the result stays the caller's f1 */
    const float d = at - target;
    const bool negative = d < 0.0f;
    const float distance = negative ? -d : d, brake = (p + q) * (s * 0.5f);
    const bool pastBrake = negative ? !(distance < brake) : distance >= brake;
    float limitLeft = limit, toCover = distance, moved, speed;
    bool solve;
    if (pastBrake) {
        const float beyond = (distance - brake) / p;
        if (limit <= beyond) { moved = fnmsub(p, limit, distance); speed = -p; solve = false; }
        else { limitLeft = limit - beyond; toCover = brake; solve = !(s < 9.99999994e-09f); moved = speed = 0.0f; }
    } else {
        solve = s >= 9.99999994e-09f;
        moved = speed = 0.0f;
    }
    if (solve) {
        const float pq = p - q, s2 = s + s;
        const Roots r = quadratic(pq / s2, q, -toCover);
        if (!r.n) return false;
        const float t = (r.n == 2 ? r.r1 : r.r0) - limitLeft;
        if (t <= 0.0f) { moved = 0.0f; speed = -q; }
        else {
            moved = fmadd(q, t, (t * (pq * t)) / s2);
            speed = (t * (q - p)) / s - q;
        }
    }
    if (!negative) { o->result = moved + target; o->speed = speed; }
    else { o->result = target - moved; o->speed = -speed; }
    return true;
}

/* ---- 00547D00: the unit quaternion of a rotation matrix's rows (Shepperd: the trace, else the largest diagonal) ---- */
static Vec quatOfRows(Vec r0, Vec r1, Vec r2)
{
    float m[3][4];
    _mm_storeu_ps(m[0], r0); _mm_storeu_ps(m[1], r1); _mm_storeu_ps(m[2], r2);
    float q[4];
    const float trace = (m[0][0] + m[1][1]) + m[2][2];
    if (trace > 0.0f) {
        const float s = squareRoot(trace + 1.0f), k = 0.5f / s;
        q[3] = s * 0.5f;
        q[0] = (m[1][2] - m[2][1]) * k;
        q[1] = (m[2][0] - m[0][2]) * k;
        q[2] = (m[0][1] - m[1][0]) * k;
    } else {
        static const int kNext[3] = {1, 2, 0};
        int i = m[1][1] > m[0][0] ? 1 : 0;
        if (m[2][2] > m[i][i]) i = 2;
        const int j = kNext[i], k = kNext[j];
        const float s = squareRoot((m[i][i] - (m[j][j] + m[k][k])) + 1.0f), f = s == 0.0f ? s : 0.5f / s;
        q[i] = s * 0.5f;
        q[3] = (m[j][k] - m[k][j]) * f;
        q[j] = (m[i][j] + m[j][i]) * f;
        q[k] = (m[i][k] + m[k][i]) * f;
    }
    return _mm_loadu_ps(q);
}

/* sine and cosine of four angles, the game's vector library's way (trig.h's sinCos in four lanes; vctsxs saturates) */
static void sinCos4(Vec angle, Vec* sine, Vec* cosine)
{
    const Vec turns = mul(angle, splat(0.636619747f));
    const Vec half = _mm_or_ps(_mm_and_ps(turns, splat(-0.0f)), splat(0.5f));
    const Vec x = add(turns, half);
    __m128i q = _mm_cvttps_epi32(x);
    q = _mm_xor_si128(q, _mm_castps_si128(_mm_cmpge_ps(x, splat(2147483648.0f))));      /* too big: INT_MAX */
    q = _mm_and_si128(q, _mm_castps_si128(_mm_cmpord_ps(x, x)));                         /* NaN: 0 */
    const Vec qf = _mm_cvtepi32_ps(q);
    const Vec r = subMul(subMul(angle, qf, splat(1.57079625f)), qf, splat(7.54979013e-08f)), r2 = mul(r, r);
    const Vec c = mulAdd(mulAdd(mulAdd(r2, splat(-0.00136022491f), splat(0.0416566953f)), r2, splat(-0.499999017f)), r2, one());
    const Vec s = mulAdd(mulAdd(mulAdd(r2, splat(-0.000195072702f), splat(0.00833207555f)), r2, splat(-0.166666523f)), mul(r2, r), r);
    const __m128i one32 = _mm_set1_epi32(1), two32 = _mm_set1_epi32(2), q1 = _mm_add_epi32(q, one32), z = _mm_setzero_si128();
    const Vec sinFirst = _mm_castsi128_ps(_mm_cmpeq_epi32(_mm_and_si128(q, one32), z));
    const Vec cosFirst = _mm_castsi128_ps(_mm_cmpeq_epi32(_mm_and_si128(q1, one32), z));
    const Vec S = _mm_blendv_ps(c, s, sinFirst), C = _mm_blendv_ps(c, s, cosFirst);
    const Vec flipS = _mm_andnot_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(_mm_and_si128(q, two32), z)), splat(-0.0f));
    const Vec flipC = _mm_andnot_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(_mm_and_si128(q1, two32), z)), splat(-0.0f));
    *sine = _mm_xor_ps(S, flipS);
    *cosine = _mm_xor_ps(C, flipC);
}

/* ---- 004E0A60: six pairs of points from a box of the hex grid (A = box, B = box + 16) ---- */
static void hexCorners(Vec a, Vec b, Vec* out)
{
    const float k = 0.577350259f, two = 2.0f;                   /* 1/sqrt(3) */
    const float ax = laneOf<0>(a), ay = laneOf<1>(a), az = laneOf<2>(a), aw = laneOf<3>(a);
    const float bx = laneOf<0>(b), by = laneOf<1>(b), bz = laneOf<2>(b), bw = laneOf<3>(b);
    const float x[6] = {(bx * two - bz) * k, (bx + by) * k, (by * two + az) * k, (ax * two - az) * k, (ax + ay) * k, (ay * two + bz) * k};
    const float y[6] = {bz, bx - by, az, az, ax - ay, bz};
    for (int i = 0; i < 6; i++) {
        out[2 * i] = _mm_setr_ps(x[i], y[i], bw, bw);
        out[2 * i + 1] = _mm_setr_ps(x[i], y[i], aw, bw);
    }
}

}   /* namespace */

/* ================================================================================================================ */

float exact_fmodf(float x, float y) { return exactRemainder(x, y); }

/* 00622830 fmodf(x = f1, y = f2) -> f1 */
bool fmod_float(ppu_context* c)
{
    const float x = argFloat(c, 1), y = argFloat(c, 2);
    const int cx = classOf(x), cy = classOf(y);
    float r;
    if (cx == kFinite && cy == kFinite) r = exactRemainder(x, y);
    else if (cx == kNotNumber) r = x;
    else if (cy == kNotNumber) r = y;
    else if (cx == kInfinity || cy == kZero) return false;       /* the game raises its math error (errno) and gives NaN */
    else r = x;                                                 /* x = 0 or y infinite */
    returnFloat(c, r);                                          /* NaN out only as the game's: the NaN operand itself */
    nanValue(kGroup, "fmod_float", "fmod result", r);
    return true;
}

/* 006222A0 atan2f(y = f1, x = f2) -> f1 */
float atan2_scalar(float y, float x)
{
    const int cy = classOf(y), cx = classOf(x);
    float z;
    uint32_t sector;
    if (cx <= 0 && cy <= 0) {
        sector = 0;
        if (bitsOf(y) >> 31) { y = -y; sector = 8; }
        if (bitsOf(x) >> 31) { x = -x; sector ^= 6; }
        if (x >= y) z = cx == kZero ? 0.0f : y / x;
        else { sector ^= 2; z = x / y; }
    } else {
        if (cy == kNotNumber) return y;   /* the NaN operand, as the game */
        if (cx == kNotNumber) return x;
        z = cx == cy ? 1.0f : 0.0f;                             /* both infinite: 45 degrees */
        sector = (bitsOf(y) >> 31 ? 8u : 0u) | (bitsOf(x) >> 31 ? 6u : 0u);
        if (cy == kInfinity) sector ^= 2;
    }
    return atanSector(z, sector);                               /* finite for every non-NaN input: no NaN to choose bits for */
}
void atan2_float(ppu_context* c)
{
    const float angle = atan2_scalar(argFloat(c, 1), argFloat(c, 2));
    returnFloat(c, angle);
    nanValue(kGroup, "atan2_float", "atan2 angle", angle);
}

/* 006227B0 floorf(f1) -> f1 (the function map calls it ceil: it is floor) */
void floor_float(ppu_context* c)
{
    const float r = floorOf(argFloat(c, 1));                    /* NaN only from a NaN operand: roundss keeps it (quiet) */
    returnFloat(c, r);
    nanValue(kGroup, "floor_float", "floor result", r);
}

/* 0062400C Dinkumware's _FDint(float* r3, short r4): drops the bits of *r3 below 2^-r4 (toward zero) and says what
 * happened: 2 NaN, 1 infinity, 0 zero or nothing dropped, -1 something dropped */
void float_drop_fraction(ppu_context* c)
{
    const Addr at = argInt(c, 3);
    const uint32_t w = load32(at), e = (w >> 23) & 0xFFu;
    if (e == 0xFFu) { returnInt(c, (w & 0x7FFFFFu) ? 2 : 1); return; }
    if (!(w & 0x7FFFFFFFu)) { returnInt(c, 0); return; }
    const int n = (int16_t)(uint16_t)(0x96u - e - argInt(c, 4));   /* how many low bits are fraction */
    if (n <= 0) { returnInt(c, 0); return; }
    if (n > 23) { store32(at, w & 0x80000000u); returnInt(c, -1); return; }
    const uint32_t dropped = w & ((1u << n) - 1u);
    store32(at, w ^ dropped);                                   /* integer bit work on a finite float: no NaN made */
    nanFloats(kGroup, "float_drop_fraction", "truncated float", at, 1);
    returnInt(c, dropped ? -1 : 0);
}

/* 004F2D34 a float (f1) to a half (r3, sign-extended), the game's way: no rounding, exponent clamped to 1..31 (a
 * float of exponent 0 keeps 0), the top 10 mantissa bits (NaN with only low bits set -> infinity) */
void float_to_half(ppu_context* c)
{
    /* the word the game's stfs stores: a NaN's bits as they are (a double-to-float conversion quiets a signaling NaN,
     * 7F800001 -> 7FC00001, and its half came out 7E00 instead of the game's 7C00: tools/host/nan_leaves_host, 2026-12-22) */
    uint64_t d;
    memcpy(&d, &c->fpr[1], 8);
    const bool nan = (d & 0x7FFFFFFFFFFFFFFFull) > 0x7FF0000000000000ull;
    const uint32_t w = nan ? (uint32_t)(d >> 32 & 0x80000000u) | 0x7F800000u | (uint32_t)(d >> 29 & 0x7FFFFFu) : bitsOf(argFloat(c, 1)),
                   e = (w >> 23) & 0xFFu;
    nanValue(kGroup, "float_to_half", "half source", fromBits(w));   /* integer bit work: the game's own bits for NaN too */
    int32_t ex = (int32_t)e - 112;
    ex = e == 0 ? 0 : ex < 1 ? 1 : ex > 31 ? 31 : ex;
    const uint32_t half = ((w >> 31) << 15) | ((uint32_t)ex << 10) | ((w & 0x7FFFFFu) >> 13);
    returnInt(c, (int16_t)(uint16_t)half);
}

/* 004F3B5C sine and cosine of f1: *r4 = sine (clamped to -1..1, also left in f1), *r5 = cosine as the root of 1 - sine^2 */
/* the scalar sine and cosine of 0x4F3B5C without its registers and stores (S4b's 0x4ECA60 uses it too) */
void sin_cos_scalar(float angle, float* sineOut, float* cosineOut)
{
    const float t = (angle + 1.57079637f) * 0.318309873f;
    int32_t half = toIntTruncated(t);
    if (t < 0.0f) half = (int32_t)((uint32_t)half - 1u);
    const bool odd = half & 1;
    float x = fmadd((float)half, -3.14159274f, angle);
    if (odd) x = -x;
    const float x2 = x * x, x3 = x * x2, x5 = x2 * x3, x7 = x2 * x5;
    const float s = fmadd(x7, x2 * 2.60188699e-06f, fmadd(x7, -0.000198074136f, fmadd(x5, 0.00833302550f, fmadd(x3, -0.166666567f, x))));
    const float upper = s - 1.0f >= 0.0f ? 1.0f : s;                 /* fsel */
    const float sine = upper + 1.0f >= 0.0f ? upper : -1.0f;
    float cosine = squareRoot(fnmsub(sine, sine, 1.0f));
    if (odd) cosine = -cosine;
    *sineOut = sine;
    *cosineOut = cosine;
}
void sin_cos_clamped(ppu_context* c)
{
    float sine, cosine;
    sin_cos_scalar(argFloat(c, 1), &sine, &cosine);
    /* NaN only from a NaN or infinite angle (a fault the check reports): which NaN's bits does not matter */
    storeFloat(argInt(c, 5), cosine);
    storeFloat(argInt(c, 4), sine);
    returnFloat(c, sine);
    nanValue(kGroup, "sin_cos_clamped", "sine", sine);
    nanValue(kGroup, "sin_cos_clamped", "cosine", cosine);
}

/* 004F3C68 roots of f1 t^2 + f2 t + f3 = 0 -> r3 = how many (0..2), in order at r6 (1: one float, 2: two) */
void quadratic_roots(ppu_context* c)
{
    const Roots r = quadratic(argFloat(c, 1), argFloat(c, 2), argFloat(c, 3));
    const Addr out = argInt(c, 6);
    if (r.n >= 1) storeFloat(out, r.r0);
    if (r.n == 2) storeFloat(out + 4, r.r1);                    /* NaN roots only from NaN or infinite coefficients: bits don't matter */
    if (r.n) nanFloats(kGroup, "quadratic_roots", "root", out, (uint32_t)r.n);
    returnInt(c, r.n);
}

/* 004F3D08 travel(v2 = profile p q s, f1 = where, f2 = target, f3 = limit, r9 = speed out or 0) -> f1 */
bool travel_with_accel(ppu_context* c)
{
    Travel t;
    if (!travel(argVec(c, 2), argFloat(c, 1), argFloat(c, 2), argFloat(c, 3), &t)) return false;
    const Addr out = argInt(c, 9);
    if (out) storeFloat(out, t.speed);                          /* NaN only from NaN or infinite input: bits don't matter */
    if (!t.slow) returnFloat(c, t.result);
    nanValue(kGroup, "travel_with_accel", "travel speed", t.speed);
    if (!t.slow) nanValue(kGroup, "travel_with_accel", "travel place", t.result);
    return true;
}

bool travel_step(__m128 profile, float from, float to, float limit, float* place)
{
    Travel t;
    if (!travel(profile, from, to, limit, &t)) return false;
    if (!t.slow) *place = t.result;
    return true;
}

/* 004EFEAC move from v2 toward v3 (profile v4, f1 = limit) -> v2 = the new place; the velocity vector to the 9th
 * argument (the word at the caller's r1 + 0x74) if it is not 0 */
bool move_toward_point(ppu_context* c)
{
    const Vec from = argVec(c, 2), to = argVec(c, 3), d = sub(to, from);
    const Vec length = lengthOfSquare(dot3(d, d));
    const Addr out = load32((Addr)c->gpr[1] + 0x74);
    if (!(first(length) > 9.99999975e-05f)) {
        if (out) storeVec(out, zero());
        returnVec(c, to);
        nanVec(kGroup, "move_toward_point", "move place", w0(to));
        return true;
    }
    Travel t;
    if (!travel(argVec(c, 4), 0.0f, first(length), argFloat(c, 1), &t)) return false;
    const float result = t.slow ? 0.0f : t.result;              /* slow: the f1 it passed, 0 */
    const Vec inverse = reciprocal(length);
    /* NaN only from NaN or infinite points or profile (a fault the check reports): which NaN's bits does not matter */
    const Vec velocity = mul(mul(inverse, splat(t.speed)), d), place = mulAdd(mul(inverse, splat(result)), d, from);
    if (out) storeVec(out, velocity);
    returnVec(c, place);
    /* x, y, z only: a NaN w is the caller's own (all ones at 0x46D0B8, which drops w); the game's code gives a NaN there
     * too, 7FC00000 where this keeps the caller's bits (tools/host/nan_leaves_host) */
    nanVec(kGroup, "move_toward_point", "move velocity", w0(velocity));
    nanVec(kGroup, "move_toward_point", "move place", w0(place));
    return true;
}

/* 004E50DC the plane of the triangle v2 v3 v4 -> r3 = 1 and at r3's vector (unit normal, normal . v2), or 0 for a
 * sliver (edge lengths' product below 0.1, or the sine of the corner below 0.0001): then nothing is written */
void triangle_plane(ppu_context* c)
{
    const Vec a = argVec(c, 2), e1 = sub(argVec(c, 3), a), e2 = sub(argVec(c, 4), a);
    const Vec n = cross(e1, e2);
    const Vec l1 = lengthOfSquare(dot3(e1, e1)), l2 = lengthOfSquare(dot3(e2, e2)), ln = lengthOfSquare(dot3(n, n));
    const Vec product = mul(l1, l2);
    if (!(first(product) >= 0.100000001f)) { returnInt(c, 0); return; }
    if (first(absolute(mul(reciprocal(product), ln))) < 9.99999975e-05f) { returnInt(c, 0); return; }
    const Vec unit = mul(reciprocal(ln), n);
    storeVec(argInt(c, 3), _mm_blend_ps(unit, dot3(a, unit), 8));   /* NaN only from NaN or infinite corners: bits don't matter */
    nanVecs(kGroup, "triangle_plane", "triangle plane", argInt(c, 3), 1);
    returnInt(c, 1);
}

/* 004E52A0 the plane n with n . v2 = v2.w, n . v3 = v3.w, n . v4 = v4.w -> r3 = 1 and (n, 0) at r9, or 0 when the
 * three points are too flat (|determinant| below 1e-5) */
void plane_through_points(ppu_context* c)
{
    const Vec pa = argVec(c, 2), pb = argVec(c, 3), pc = argVec(c, 4);
    const Vec A = w0(pa), B = w0(pb), C = w0(pc);
    if (1e-05f > first(absolute(dot3(C, cross(A, B))))) { returnInt(c, 0); return; }
    Vec X = A, Y = B, Z = C, W = zero();
    _MM_TRANSPOSE4_PS(X, Y, Z, W);
    Vec r0 = cross(Y, Z), r1 = cross(Z, X), r2 = cross(X, Y), r3 = zero();
    const Vec inverse = w0(reciprocal(dot3(r2, Z)));
    _MM_TRANSPOSE4_PS(r0, r1, r2, r3);
    const Vec n = mulAdd(mul(r2, inverse), lane<3>(pc), mulAdd(mul(r1, inverse), lane<3>(pb), mul(mul(r0, inverse), lane<3>(pa))));
    storeVec(argInt(c, 9), w0(n));                              /* NaN only from NaN or infinite points: bits don't matter */
    nanVecs(kGroup, "plane_through_points", "plane normal", argInt(c, 9), 1);
    returnInt(c, 1);
}

/* 00547D00 the quaternion of the rotation matrix whose rows are at r4 -> r3. When r3 is one of the rows the game
 * reads its own half-written output: left to it */
bool quat_from_matrix_rows(ppu_context* c)
{
    const Addr out = argInt(c, 3) & ~15u, rows = argInt(c, 4) & ~15u;
    if (out - rows < 48u) return false;
    /* NaN only from a NaN matrix or the root of a negative (not a rotation): which NaN's bits does not matter */
    storeVec(out, quatOfRows(loadVec(rows), loadVec(rows + 16), loadVec(rows + 32)));
    nanVecs(kGroup, "quat_from_matrix_rows", "orientation quaternion", out, 1);
    return true;
}

/* 00548068 the quaternion of the Euler angles f1 (about x), f2 (y), f3 (z) in the order r7 -> r3 */
Vec quat_of_euler(float x, float y, float z, uint32_t order)
{
    Vec s, k;
    sinCos4(_mm_setr_ps(x, y, z, 0.0f), &s, &k);
    const float sx = laneOf<0>(s), cx = laneOf<0>(k), sy = laneOf<1>(s), cy = laneOf<1>(k), sz = laneOf<2>(s), cz = laneOf<2>(k);
    const Vec w = _mm_setr_ps(0, 0, 0, 1);
    const Mat4 rx = {_mm_setr_ps(1, 0, 0, 0), _mm_setr_ps(0, cx, sx, 0), _mm_setr_ps(0, 0.0f - sx, cx, 0), w};
    const Mat4 ry = {_mm_setr_ps(cy, 0, 0.0f - sy, 0), _mm_setr_ps(0, 1, 0, 0), _mm_setr_ps(sy, 0, cy, 0), w};
    const Mat4 rz = {_mm_setr_ps(cz, sz, 0, 0), _mm_setr_ps(0.0f - sz, cz, 0, 0), _mm_setr_ps(0, 0, 1, 0), w};
    const Mat4* m[3];
    switch (order) {                                            /* first, second, third: the product first * second * third */
    case 1: m[0] = &ry; m[1] = &rz; m[2] = &rx; break;
    case 2: m[0] = &rz; m[1] = &rx; m[2] = &ry; break;
    case 3: m[0] = &rx; m[1] = &rz; m[2] = &ry; break;
    case 4: m[0] = &ry; m[1] = &rx; m[2] = &rz; break;
    case 5: m[0] = &rz; m[1] = &ry; m[2] = &rx; break;
    default: m[0] = &rx; m[1] = &ry; m[2] = &rz; break;
    }
    const Mat4 r = compose(*m[2], compose(*m[1], *m[0]));        /* rows: row * second, then * third */
    return quatOfRows(r.x, r.y, r.z);                           /* NaN only from a NaN or infinite angle: bits don't matter */
}
Vec quat_of_rows(Vec x, Vec y, Vec z) { return quatOfRows(x, y, z); }
void quat_from_euler(ppu_context* c)
{
    storeVec(argInt(c, 3), quat_of_euler(argFloat(c, 1), argFloat(c, 2), argFloat(c, 3), (uint32_t)c->gpr[7]));
    nanVecs(kGroup, "quat_from_euler", "orientation quaternion", argInt(c, 3), 1);
}

/* 004F15C0 / 004F004C the point of the line (segment, clamped) v3 -> v4 nearest to v2, in x and y only (z of v3
 * kept): r10 = the fraction (float), r9 = the point (vector), the 9th argument (word at caller's r1 + 0x74) = the
 * distance in x and y; each only if its pointer is not 0. Below 0.0001 of squared length the fraction is 0. */
template <bool kClamp>
static void closestPointXY(ppu_context* c)
{
    const Vec p = argVec(c, 2), a = argVec(c, 3);
    const Vec e = noZ(sub(argVec(c, 4), a)), pa = noZ(sub(p, a));
    const Vec ee = dot3(e, e);
    Vec t = zero();
    if (first(ee) >= 9.99999975e-05f) {
        t = mul(reciprocal(ee), dot3(pa, e));
        if (kClamp) t = ps3Max(ps3Min(t, one()), zero());   /* vminfp, vmaxfp: the PS3's NaN */
    }
    const Vec q = mulAdd(e, t, a);
    const char* fn = kClamp ? "closest_point_on_segment_xy" : "closest_point_on_line_xy";
    /* NaN in q or the distance only from NaN or infinite points (a fault the check reports): bits don't matter there */
    if (const Addr fraction = argInt(c, 10)) { storeFloat(fraction, first(t)); nanFloats(kGroup, fn, "segment fraction", fraction, 1); }
    if (const Addr point = argInt(c, 9)) { storeVec(point, q); nanVecs(kGroup, fn, "closest point", point, 1); }
    if (const Addr distance = load32((Addr)c->gpr[1] + 0x74)) {
        storeFloat(distance, first(lengthOfSquare(lanesXY(sub(p, q)))));
        nanFloats(kGroup, fn, "distance in x and y", distance, 1);
    }
}
void closest_point_on_line_xy(ppu_context* c) { closestPointXY<false>(c); }
void closest_point_on_segment_xy(ppu_context* c) { closestPointXY<true>(c); }

/* 004F02C0 from v2, the point where a tangent touches the circle around v3 (radius v3.w) in x and y, turned by the
 * axis v4 (the side) -> r3 = 1 and the point at r9, or 0 (v2 at the centre or inside the circle) */
void circle_tangent_point_xy(ppu_context* c)
{
    const Vec from = argVec(c, 2), centre = argVec(c, 3), axis = argVec(c, 4);
    const Vec d = noZ(sub(centre, from)), radius = lane<3>(centre);
    const Vec length = lengthOfSquare(lanesXY(d));
    if (first(length) == 0.0f) { returnInt(c, 0); return; }
    const Vec inverse = reciprocal(length), ratio = mul(inverse, radius);              /* sine of the tangent's angle */
    if (first(ratio) > 1.0f) { returnInt(c, 0); return; }
    const Vec tangent = lengthOfSquare(sub(mul(length, length), mul(radius, radius)));
    const Vec cosine = lengthOfSquare(sub(one(), mul(ratio, ratio)));
    const Vec direction = mulAdd(cosine, d, mul(ratio, crossKeepW(d, axis)));
    storeVec(argInt(c, 9), mulAdd(mul(inverse, tangent), direction, from));   /* NaN only from NaN or infinite input: bits don't matter */
    nanVecs(kGroup, "circle_tangent_point_xy", "tangent point", argInt(c, 9), 1);
    returnInt(c, 1);
}

/* 002952B8 v2 / (the scale r3->[0]+0xA0 .x times r3+0x2C) / (the lengths of the three rows of the matrix at
 * r3->[0x24] + 0xB0) -> v2 */
void divide_by_axis_lengths(ppu_context* c)
{
    const Addr object = argInt(c, 3), rows = load32(object + 0x24) + 0xB0;
    const Vec r0 = loadVec(rows), r1 = loadVec(rows + 16), r2 = loadVec(rows + 32);
    const Vec scale = lane<0>(mul(splat(loadFloat(object + 0x2C)), loadVec(load32(object) + 0xA0)));
    const Vec lengths = mul(mul(inverseSqrt(dot3(r0, r0)), inverseSqrt(dot3(r1, r1))), inverseSqrt(dot3(r2, r2)));
    const Vec r = mul(mul(reciprocal(scale), argVec(c, 2)), lengths);   /* NaN from a zero scale or row (as the game's): bits don't matter */
    returnVec(c, r);
    nanVec(kGroup, "divide_by_axis_lengths", "scaled vector", r);
}

/* 004E0A60 the twelve corner points (6 pairs: z = B.w then z = A.w) of the hex box at r3 (A, B) -> r4 (192 bytes).
 * Writing over its own input changes what the game reads: left to it */
bool hex_corners(ppu_context* c)
{
    const Addr box = argInt(c, 3) & ~15u, out = argInt(c, 4) & ~15u;
    if (out < box + 32u && box < out + 192u) return false;
    Vec p[12];
    hexCorners(loadVec(box), loadVec(box + 16), p);
    for (int i = 0; i < 12; i++) storeVec(out + 16 * i, p[i]);  /* NaN only from a NaN or infinite box: bits don't matter */
    nanVecs(kGroup, "hex_corners", "hex corner", out, 12);
    return true;
}

/* 004E0F64 the bounds of a hex box (r4) through the matrix at r5, in the grid's three axes and height: min -> r3,
 * max -> r3 + 16; r3 returned */
void hex_bounds(ppu_context* c)
{
    const Addr out = argInt(c, 3), box = argInt(c, 4) & ~15u;
    Vec p[12];
    hexCorners(loadVec(box), loadVec(box + 16), p);
    const Mat4 m = loadMat4(argInt(c, 5));
    const Vec P = _mm_setr_ps(0.5f, -0.5f, 1.0f, 0.0f), Q = _mm_setr_ps(0.866025388f, 0.866025388f, 0.0f, 0.0f);
    Vec lo = zero(), hi = zero();
    for (int i = 0; i < 12; i++) {
        const Vec t = transform(m, p[i]);
        const Vec u = _mm_blend_ps(mulAdd(Q, lane<0>(t), mul(P, lane<1>(t))), lane<2>(t), 8);
        if (i == 0) { lo = hi = u; continue; }
        hi = ps3Max(hi, u);
        lo = ps3Min(lo, u);
    }
    storeVec(out, lo);                                          /* ps3Max / ps3Min: vmaxfp / vminfp's NaN */
    storeVec(out + 16, hi);
    nanVecs(kGroup, "hex_bounds", "hex bounds", out, 2);
    returnAddr(c, out);
}

/* 004E13E8 the hex cell of the point v2 -> three halfwords at r3 (column, row, level); r3 returned */
void hex_cell_of_point(ppu_context* c)
{
    const Vec p = argVec(c, 2);
    const Addr out = argInt(c, 3);
    const float y = laneOf<1>(p) * fromBits(0x38ACF85Eu), x = laneOf<0>(p) * fromBits(0x3915CBECu);
    const float a = floorOf(x + y), b = floorOf(x - y);
    /* the floats are checked before they become halfwords (fctiwz: NaN -> INT_MIN, as toIntTruncated) */
    const float columnF = floorOf((b + (a + 2.0f)) * 0.333333343f);
    nanValue(kGroup, "hex_cell_of_point", "hex column", columnF);
    const int32_t column = toIntTruncated(columnF);
    store16(out, (uint16_t)column);
    const float row = floorOf(fmadd(floorOf(y + y) - (float)(int16_t)column, 0.5f, 0.5f));
    nanValue(kGroup, "hex_cell_of_point", "hex row", row);
    store16(out + 2, (uint16_t)toIntTruncated(row));
    const float level = floorOf(first(add(mul(reciprocal(splat(600.0f)), lane<2>(p)), splat(0.5f))));
    nanValue(kGroup, "hex_cell_of_point", "hex level", level);
    store16(out + 4, (uint16_t)toIntTruncated(level));
    returnAddr(c, out);
}

/* 00678898 sort comparison of two drawn parts (r4, r5 -> {object, part}): -1 when the second's bone is farther from
 * the camera, 1 when the first's is, 0 otherwise */
void compare_by_camera_distance(ppu_context* c)
{
    const Addr cameraTable = load32(0x009A5554u);
    const Vec camera = loadVec(load32(cameraTable + 0xC418u) + 0x89F0u);
    float distance[2];
    for (int i = 0; i < 2; i++) {
        const Addr item = argInt(c, 4 + i), object = load32(item), part = load32(item + 4);
        const Addr bone = load32(load32(object + 0x30) + 8) + 48u * load16(part + 8);
        Vec x = loadVec(bone), y = loadVec(bone + 16), z = loadVec(bone + 32), w = one();
        _MM_TRANSPOSE4_PS(x, y, z, w);                          /* w = the bone's place */
        const Vec at = transform(loadMat4(load32(object + 0x1C) + 64u * load16(part + 0xA)), w);
        const Vec d = sub(camera, at);
        distance[i] = first(dot3(d, d));                        /* only compared: NaN bits don't matter (NaN -> 0, as the game) */
        nanValue(kGroup, "compare_by_camera_distance", "bone distance to camera", distance[i]);
    }
    returnInt(c, distance[1] > distance[0] ? -1 : distance[0] > distance[1] ? 1 : 0);
}

}   /* namespace game */
