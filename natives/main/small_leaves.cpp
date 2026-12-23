/* A second batch of small, hot main-thread functions of the game, written as PC code (main_thread.cpp lists them
 * with their addresses; small_leaves.h names them):
 *   math       a fast log10, a node matrix's inverse, curve and table lookups, a matrix's longest axis, the closest
 *              point of a segment or a line, the float library's scaled exp, a matrix product, an analog stick's
 *              step, a time-range table, a job array's size, a sort comparison, two matrices "the same within a
 *              tolerance";
 *   entities   a HUD widget's alpha, the light transforms an entity hands its lights, two float getters, an
 *              actor's world matrix, an entity's tint, an anim object's bone matrix, an effect's matrix, a light's
 *              distance bands, the current viewport as fractions of the screen;
 *   trees      a box against a tree of planes (the visibility culling's), a point against a 2D tree of lines
 *              (which leaf: the collision's), the items of a tree of boxes that overlap a box.
 *
 * Same output, not the same bytes: rounding may differ in the last bits (the PS3 fuses multiply-adds; a v2 build
 * without FMA3 rounds twice), but every branch, every compare (NaN = unordered, as fcmpu and vcmp), every integer,
 * every word written (and its order where the game could read it back) and every call into the game (same
 * arguments, the original frame size and return address, lr as it came) is the original's. Where the PS3's
 * vector unit flushes tiny numbers to zero (non-Java mode) and that can change a decision, it is done here too.
 * The game's calls that the engine hooks (the frame allocator's push and pop, GCM) are called, never written
 * here. A bool function may leave a rare case to the game's own version (false: it has changed nothing). */
#include <stdio.h>

#include "small_leaves.h"
#include "space_world.h"
#include "math3d.h"
#include "nan_check.h"

/* PS3_PC_MAIN2_NANCHECK (nan_check.h): every float this file writes or returns is looked at (group 9, PS3_PC_LEAVES2).
 * vmaxfp / vminfp copies are ps3Max / ps3Min (the PS3's NaN). Elsewhere the NaN's bits are left as SSE makes them
 * where nobody reads them as bits: each function says so in one line. */
enum { kGroup = 9 };

/* ================================================================================================================
 * math (helpers in slm)
 * ================================================================================================================ */
namespace game {
namespace slm {

/* ---- scalars ---- */
PC_INLINE float argFloat(const ppu_context* c, int f) { return (float)c->fpr[f]; }       /* as stfs leaves it */
PC_INLINE void returnFloat(ppu_context* c, float f) { c->fpr[1] = (double)f; }
PC_INLINE uint32_t bitsOf(float f) { uint32_t v; memcpy(&v, &f, 4); return v; }
PC_INLINE float fromBits(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }
/* a*b + c rounded once (the PS3's fmadds). Without FMA3 in double: the product of two floats is exact there, so only
 * the sum rounds twice (a last-bit difference in rare halfway cases); the exp's x - n ln 2 needs this precision */
PC_INLINE float fmadd(float a, float b, float c)
{
#if defined(__FMA__)
    return _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(c)));
#else
    return (float)((double)a * (double)b + (double)c);
#endif
}
/* fctiwz: toward zero, saturating; NaN -> INT_MIN */
PC_INLINE int32_t toIntTruncated(float x)
{
    if (!(x < 2147483648.0f)) return x != x ? INT32_MIN : INT32_MAX;
    return _mm_cvttss_si32(_mm_set_ss(x));                      /* below -2^31: INT_MIN, as fctiwz */
}
/* fctidz: toward zero, saturating; NaN -> INT64_MIN */
PC_INLINE int64_t toInt64Truncated(double x)
{
    if (!(x < 9223372036854775808.0)) return x != x ? INT64_MIN : INT64_MAX;
    return _mm_cvttsd_si64(_mm_set_sd(x));                      /* below -2^63: INT64_MIN, as fctidz */
}

/* ---- vectors ---- */
static const float kFltMin = 1.17549435e-38f;                   /* the smallest normal float */
/* the squares of v's lanes as the PS3's vector unit gives them: below the smallest normal, 0 (NaN stays) */
PC_INLINE Vec squares(Vec v)
{
    const Vec p = mul(v, v);
    return _mm_andnot_ps(_mm_cmplt_ps(p, splat(kFltMin)), p);
}
PC_INLINE Vec squaredLength3(Vec v)
{
    const Vec p = squares(v);
    return add(add(lane<0>(p), lane<1>(p)), lane<2>(p));
}
/* below the smallest normal: 0 of the same sign (the PS3's vector unit, non-Java mode; NaN stays) */
PC_INLINE Vec flushed(Vec v) { return _mm_andnot_ps(_mm_cmplt_ps(absolute(v), splat(kFltMin)), v); }
/* 1/x and 1/sqrt(x) refined once as the game does, with the vector unit's flushes: for x beyond 2^126 the estimate
 * (or its square) is a denormal, so 1/x is 0 and 1/sqrt(x) comes out 1.5 times too big there, as on the PS3 */
PC_INLINE Vec reciprocalVmx(Vec x)
{
    const Vec e = flushed(_mm_div_ps(one(), x));
    return mulAdd(subMul(one(), e, x), e, e);
}
PC_INLINE Vec inverseSqrtVmx(Vec x)
{
    const Vec e = flushed(_mm_div_ps(one(), _mm_sqrt_ps(x)));
    return mulAdd(subMul(one(), x, flushed(mul(e, e))), mul(e, splat(0.5f)), e);
}
/* the length from a squared length in every lane: the refined 1/sqrt times the square, 0 below the smallest normal */
PC_INLINE Vec lengthOfSquare(Vec s) { return _mm_and_ps(mul(inverseSqrtVmx(s), s), _mm_cmpgt_ps(s, splat(kFltMin))); }
/* a*b + 0, as vmaddfp with a zero addend gives it (a -0 product becomes +0) */
PC_INLINE Vec mulPlus0(Vec a, Vec b) { return mulAdd(a, b, zero()); }

/* ---- 004EE174 / 004EE674: the point of the segment (clamped) or line a -> b nearest to p ---- */
/* NaN bits: the clamp is the PS3's (ps3Min / ps3Max); the products' NaNs are left as SSE makes them (the callers use
 * the point, fraction and distance as numbers: a NaN there is a fault either way, which the check reports) */
template <bool kClamp>
static void closestPoint(ppu_context* c)
{
    const char* fn = kClamp ? "closest_point_on_segment" : "closest_point_on_line";
    const Vec p = argVec(c, 2), a = argVec(c, 3), d = sub(argVec(c, 4), a);
    const Addr distance = load32((Addr)c->gpr[1] + 0x74);       /* the 9th argument, read before any store */
    const Vec dd = squaredLength3(d);
    Vec t = zero();
    if (first(dd) >= 9.99999975e-05f) {
        t = mulPlus0(reciprocalVmx(dd), dot3(sub(p, a), d));
        if (kClamp) t = ps3Max(ps3Min(t, one()), zero());
    }
    const Vec q = mulAdd(d, t, a);
    if (const Addr fraction = argInt(c, 10)) { storeFloat(fraction, first(t)); nanFloats(kGroup, fn, "fraction along the line", fraction, 1); }
    if (const Addr point = argInt(c, 9)) { storeVec(point, q); nanVecs(kGroup, fn, "closest point", point, 1); }
    if (distance) { storeFloat(distance, first(lengthOfSquare(squaredLength3(sub(q, p))))); nanFloats(kGroup, fn, "distance to the point", distance, 1); }
}

/* ---- 0062423C: Dinkumware's _FDscale (00629BE8) on a float's bits: times 2^lexp, no rounding below the normal
 * range. code: -1 a number, 0 zero, 1 infinity, 2 NaN. false = a denormal input (the game normalizes it first) ---- */
static bool scaleBits(uint32_t w, int32_t lexp, uint32_t* out, int32_t* code)
{
    const uint32_t xchar = (w >> 23) & 0xFFu, sign = w & 0x80000000u;
    *out = w;
    if (xchar == 0xFFu) { *code = (w & 0x7FFFFFu) ? 2 : 1; return true; }
    if (xchar == 0) { *code = 0; return !(w & 0x7FFFFFu); }
    const int32_t e = (int32_t)xchar + lexp;
    if (lexp > 0xFE || e > 0xFE) { *out = sign | 0x7F800000u; *code = 1; return true; }
    if (e > 0) { *out = (w & 0x807FFFFFu) | ((uint32_t)e << 23); *code = -1; return true; }
    if (e < -22) { *out = sign; *code = 0; return true; }
    *out = sign | (((w & 0x7FFFFFu) | 0x800000u) >> (1 - e));     /* truncated, as the game's shifts */
    *code = -1;
    return true;
}

}   /* namespace slm */


/* ================================================================================================================ */

/* 005D6138 (map: fast_log2_approx) log10 of f1 -> f1, fast: the exponent bits times ln 2 plus 2 atanh((m-1)/(m+1))
 * of the mantissa with the exponent bits OR-ed with 127's (not replaced: as the game), times log10(e). Nothing left. */
void log10_fast(ppu_context* c)
{
    const uint32_t w = slm::bitsOf(slm::argFloat(c, 1));
    const float m = slm::fromBits(w | 0x3F800000u), e = (float)((w >> 23) & 0xFFu);
    const float s = ps3NanPick((m - 1.0f) / (m + 1.0f), m - 1.0f, m + 1.0f, m - 1.0f);   /* inf / inf: the PS3's 0x7FC00000 */
    const float series = slm::fmadd(s, s * (s * 0.333333343f), s);              /* one NaN at most from here on: it passes as is */
    const float r = slm::fmadd(e - 127.0f, 0.693147182f, series + series) * 0.434294492f;
    slm::returnFloat(c, r);
    nanValue(kGroup, "log10_fast", "log10 result", r);                          /* x >= 2 gives NaN on the PS3 too (the OR quirk) */
}

/* 00033014 (map: mat4_inverse_altivec) r3 = out (64 bytes), r4 = an object, r5 = an index: the 3x4 matrix number r5
 * of the table at r4->[0x14]->[0x24] (48 bytes each; its rows are the columns of an affine matrix: axes in x y z,
 * the position in w) -> its inverse as a 4x4 matrix of rows (axes, position; w 0 0 0 1) at r3; r3 returned (32 bits).
 * A zero (or tiny: the vector unit flushes it) determinant gives NaN as in the game. All input is read before the
 * output is written. Nothing left. */
void matrix_inverse_from_columns(ppu_context* c)
{
    const Addr out = argInt(c, 3);
    const Addr src = load32(load32(argInt(c, 4) + 0x14) + 0x24) + argInt(c, 5) * 48u;
    Vec X = loadVec(src), Y = loadVec(src + 16), Z = loadVec(src + 32), T = _mm_setr_ps(0, 0, 0, 1);
    _MM_TRANSPOSE4_PS(X, Y, Z, T);                              /* columns: axes (w 0) and position (w 1) */
    const Vec c12 = cross(Y, Z), c20 = cross(Z, X), c01 = cross(X, Y);
    const Vec p = slm::mulPlus0(c01, Z);
    const Vec det = slm::flushed(add(add(lane<0>(p), lane<1>(p)), lane<2>(p)));   /* a tiny one is 0 */
    const Vec r = w0(slm::reciprocalVmx(det));
    Vec R0 = c12, R1 = c20, R2 = c01, R3 = zero();
    _MM_TRANSPOSE4_PS(R0, R1, R2, R3);                          /* the adjugate's rows, w 0 */
    const Vec nT = negate(T);
    const Vec moved = mulAdd(R2, lane<2>(nT), mulAdd(R1, lane<1>(nT), slm::mulPlus0(R0, lane<0>(nT))));
    const Mat4 inv = {slm::mulPlus0(R0, r), slm::mulPlus0(R1, r), slm::mulPlus0(R2, r), add(slm::mulPlus0(moved, r), _mm_setr_ps(0, 0, 0, 1))};
    storeMat4(out, inv);
    nanVecs(kGroup, "matrix_inverse_from_columns", "inverse matrix", out, 4);
    c->gpr[3] = out;
}
/* NaN bits (matrix_inverse_from_columns): a singular or NaN matrix gives NaN rows either way; the game uses them as
 * numbers (products, never compared as integers), so the payload SSE picks is left */

/* 0057F8EC (map: sample_curve_linear) r3 = a table {floats*, ?, start, ?, scale}: at i = (f1 - start) * scale the
 * table's two floats [i] and [i+1] mixed by the fraction -> f1. The index is the 64-bit truncation; the address and
 * the fraction use its low 32 bits (as the game: a negative index reads before the table). Nothing left. */
void curve_table_sample(ppu_context* c)
{
    const Addr curve = argInt(c, 3);
    const float at = (slm::argFloat(c, 1) - loadFloat(curve + 8)) * loadFloat(curve + 0x10);
    const uint32_t i = (uint32_t)slm::toInt64Truncated(at);
    const Addr entry = load32(curve) + (i << 2);
    const float a = loadFloat(entry), b = loadFloat(entry + 4);
    const float r = slm::fmadd(at - (float)i, b - a, a);
    slm::returnFloat(c, r);
    nanValue(kGroup, "curve_table_sample", "curve value", r);                  /* NaN bits: f1 is used as a number */
}

/* 004F34C4 (map: curve_linear_eval) r3 = {x0, x1, y0, y1}: t = (f1 - x0) / (x1 - x0) clamped to 0..1 (NaN -> 0,
 * as the game's fsel) -> f1 = y0 + t (y1 - y0). Nothing left. */
void remap_clamped(ppu_context* c)
{
    const Addr r = argInt(c, 3);
    const float x0 = loadFloat(r), y0 = loadFloat(r + 8);
    const float t = (slm::argFloat(c, 1) - x0) / (loadFloat(r + 4) - x0);
    const float upper = t - 1.0f >= 0.0f ? 1.0f : t;
    const float clamped = upper >= 0.0f ? upper : 0.0f;
    const float v = slm::fmadd(clamped, loadFloat(r + 12) - y0, y0);
    slm::returnFloat(c, v);
    nanValue(kGroup, "remap_clamped", "remapped value", v);                    /* NaN bits: f1 is used as a number (the fsel above is exact) */
}

/* 004E9AC0 (map: mat4_square_lengths) the matrix at r3: the longest of its first three rows' x y z lengths -> f1
 * (0 below the smallest normal squared length; NaN if a row is NaN, as vmaxfp). Nothing left. */
void matrix_longest_axis(ppu_context* c)
{
    const Addr m = argInt(c, 3);
    const Vec l = ps3Max(ps3Max(slm::squaredLength3(loadVec(m)), slm::squaredLength3(loadVec(m + 16))), slm::squaredLength3(loadVec(m + 32)));
    const float r = first(slm::lengthOfSquare(l));
    slm::returnFloat(c, r);
    nanValue(kGroup, "matrix_longest_axis", "longest axis length", r);         /* the maxima are the PS3's; the root's NaN is used as a number */
}

/* 004EE174 (map: ray_sphere_intersect_clamped) the point of the segment v3 -> v4 nearest to v2: r10 = the fraction
 * (float, 0..1), r9 = the point (vector), the 9th argument (word at the caller's r1 + 0x74) = the distance; each only
 * if its pointer is not 0. Below 0.0001 of squared length (or NaN) the fraction is 0. Nothing left. */
void closest_point_on_segment(ppu_context* c) { slm::closestPoint<true>(c); }

/* 004EE674 (map: ray_sphere_intersect_unclamped) the same on the whole line (the fraction not clamped). */
void closest_point_on_line(ppu_context* c) { slm::closestPoint<false>(c); }

/* 0062423C (map: exp_float_alt) Dinkumware's _FExp(float* r3, f1 = y, short r5 = eoff): *r3 = y e^(*r3) scaled by
 * 2^eoff -> r3 = -1 a number, 0 zero (also *r3 < -229: 0, and f1 = 0), 1 infinity (*r3 > 229: +inf), 2 NaN. The
 * game's own scaling (00629BE8) is done here. Left to the game: a result that is a denormal before the scaling
 * (the game normalizes it in 00634A20). */
bool float_exp_scaled(ppu_context* c)
{
    const Addr px = argInt(c, 3);
    const float x = loadFloat(px);
    const double y = c->fpr[1];
    /* the library's announced results (code 1 infinity, 2 NaN) are what its callers test for; a NaN or infinity with
     * code -1 or 0 would be ours: that is checked. NaN bits: the callers read the code, not the payload. */
    if (x < -229.0f) { c->fpr[1] = 0.0; storeFloat(px, 0.0f); returnInt(c, 0); return true; }
    if (y == 0.0) { storeFloat(px, (float)y); nanFloats(kGroup, "float_exp_scaled", "exp result", px, 1); returnInt(c, 0); return true; }
    if (x > 229.0f) { store32(px, 0x7F800000u); returnInt(c, 1); return true; }
    const float scaled = x * 1.44269502f;
    const int16_t n = (int16_t)slm::toIntTruncated((scaled < 0.0f ? -0.5f : 0.5f) + scaled);   /* the low halfword */
    const float g = slm::fmadd((float)n, -1.17304637e-07f, slm::fmadd((float)n, -0.693147063f, x));  /* x - n ln 2 */
    const float eps = 2.98023224e-08f;
    float v;
    if (-eps < g && g < eps) v = (float)y;
    else {
        const float z = g * g, odd = g * slm::fmadd(z, 0.00832082611f, 0.5f), even = z * 0.0999748558f;
        v = (float)(((double)even + (double)odd + 1.0) / ((double)even - (double)odd + 1.0) * y);
    }
    uint32_t bits;
    int32_t code;
    if (!slm::scaleBits(slm::bitsOf(v), (int32_t)n + (int16_t)(uint16_t)c->gpr[5], &bits, &code)) return false;
    store32(px, bits);
    if (code <= 0) nanFloats(kGroup, "float_exp_scaled", "exp result", px, 1);
    returnInt(c, (int16_t)code);
    return true;
}

/* 006AB288 (map: mat4x4_transform_vec4_altivec) r3 = r4 * r5: each row of r4 (its x y z; w unused) through r5's
 * axes, r5's position added to the last row -> r3 (64 bytes); r3 returned (32 bits). All input is read before the
 * output is written (r3 may be r4 or r5). Nothing left. */
void matrix_multiply(ppu_context* c)
{
    const Addr out = argInt(c, 3);
    const Mat4 a = loadMat4(argInt(c, 4)), b = loadMat4(argInt(c, 5));
    auto row = [&](Vec v) { return mulAdd(b.z, lane<2>(v), mulAdd(b.y, lane<1>(v), slm::mulPlus0(b.x, lane<0>(v)))); };
    const Mat4 m = {row(a.x), row(a.y), row(a.z), add(row(a.pos), b.pos)};
    storeMat4(out, m);
    nanVecs(kGroup, "matrix_multiply", "product matrix", out, 4);              /* NaN bits: the rows are used as numbers */
    c->gpr[3] = out;
}

/* 00461BC0 (map: input_analog_deadzone_scale) the stick value f1 in -range..range (range = the float at
 * [0x009AEC80], steps = the word after it) -> r3 = 1 + truncated((steps - 1) / (2 range) * (range + f1)), 32 bits
 * (fctidz: NaN -> 0x80000000 + 1 = 1). Nothing left. */
void analog_to_step(ppu_context* c)
{
    const Addr cfg = load32(0x009AEC80u);
    const float range = loadFloat(cfg);
    const float steps = (float)(uint32_t)(load32(cfg + 4) - 1u);
    const float v = steps / (range + range) * (range + slm::argFloat(c, 1));
    c->gpr[3] = (uint32_t)((uint64_t)slm::toInt64Truncated(v) + 1u);
}

/* 0012D0F4 (map: find_time_range) the first of the 7 {start, end} float pairs at [0x009A33B8] with not (start > f1)
 * and not (end < f1) (NaN counts as inside) -> r3 = its index, or 3 when none. Nothing left. */
void time_range_index(ppu_context* c)
{
    const Addr table = load32(0x009A33B8u);
    const double t = c->fpr[1];
    for (int i = 0; i < 7; i++) {
        const Addr pair = table + 8u * i;
        if (!((double)loadFloat(pair) > t) && !((double)loadFloat(pair + 4) < t)) { returnInt(c, i); return; }
    }
    returnInt(c, 3);
}

/* 0054D598 (map: job_array_get_size_kb) r3 -> {array}: (the words at array + 0x14 and + 0x18 + 0x3FF) / 1024, of
 * the 32-bit sum (rldicl keeps 22 bits) -> r3. Nothing left. */
void job_array_size_kb(ppu_context* c)
{
    const Addr array = load32(argInt(c, 3));
    c->gpr[3] = (load32(array + 0x14) + 0x3FFu + load32(array + 0x18)) >> 10;
}

/* 0001DF74 (not in the map; the sort/search comparison passed to qsort 00628B4C and bsearch 00625868) the first
 * word of r3 minus the first word of r4, as a signed 32-bit difference (it wraps) -> r3. Nothing left. */
void compare_first_word(ppu_context* c)
{
    returnInt(c, (int32_t)(load32(argInt(c, 3)) - load32(argInt(c, 4))));
}

}   /* namespace game */

/* ================================================================================================================
 * entities (helpers in sle::ent): the vector products are the PS3's vmaddfp chains, each first product + 0 as
 * vmaddfp gives it; their denormal results are not flushed except where a compare decides on them (0x13810C).
 * Lookups the game makes through other functions are inlined where those are plain loads and compares and no
 * engine hook sits on them (0x46342C with its comparator 0x1DF74 through 0x625868's binary search; 0x16518 and
 * 0x16470); the rest is called (0x4652EC, 0x324A00, 0x4AB55C, 0x4EA460 and the virtual calls).
 * ================================================================================================================ */
namespace game {
namespace sle {
namespace ent {                     /* this part's own (the merged file has other parts' helpers in sle) */

PC_INLINE float argFloat(const ppu_context* c, int f) { return (float)c->fpr[f]; }
PC_INLINE void returnFloat(ppu_context* c, float f) { c->fpr[1] = (double)f; }
PC_INLINE uint16_t load16(Addr a) { uint16_t v; memcpy(&v, vm_base + a, 2); return __builtin_bswap16(v); }
PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress); }
/* the word the function's own r30 points at: r30 = [r2 + tocOffset] */
PC_INLINE Addr baseOf(const ppu_context* c, int32_t tocOffset) { return load32((Addr)c->gpr[2] + (uint32_t)tocOffset); }

/* a*b + c, fused where the processor can (fmadds) */
PC_INLINE float fmadd(float a, float b, float c)
{
#if defined(__FMA__)
    return _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(c)));
#else
    return a * b + c;
#endif
}
/* VMX non-Java mode: a denormal result is 0 */
PC_INLINE float flushed(float x) { return __builtin_fabsf(x) < 1.17549435e-38f ? 0.0f * x : x; }

/* the original leaves with its caller's link register */
struct KeepLink {
    ppu_context* c;
    uint64_t lr;
    explicit KeepLink(ppu_context* ctx) : c(ctx), lr(ctx->lr) {}
    ~KeepLink() { c->lr = lr; }
};

/* m.x * v.x + 0, then + m.y * v.y, + m.z * v.z: the game's chain of vmaddfp */
PC_INLINE Vec turn(const Mat4& m, Vec v)
{
    return mulAdd(m.z, lane<2>(v), mulAdd(m.y, lane<1>(v), mulAdd(m.x, lane<0>(v), zero())));
}
/* rows of `child` through `parent` (rows x y z turned, the fourth a point), stored in row order */
PC_INLINE void storeComposed(Addr out, const Mat4& parent, const Mat4& child)
{
    storeVec(out, turn(parent, child.x));
    storeVec(out + 16, turn(parent, child.y));
    storeVec(out + 32, turn(parent, child.z));
    storeVec(out + 48, add(turn(parent, child.pos), parent.pos));
}
/* lvx / stvx row by row, in the game's order (a copy onto itself shifted by rows reads what it wrote, as there) */
PC_INLINE void copyRows(Addr to, Addr from)
{
    for (uint32_t k = 0; k < 64; k += 16) storeVec(to + k, loadVec(from + k));
}
/* 16 bytes at any address (lvlx + lvrx + vor), bit for bit */
PC_INLINE Vec loadUnaligned(Addr a)
{
    return _mm_castsi128_ps(_mm_setr_epi32((int)load32(a), (int)load32(a + 4), (int)load32(a + 8), (int)load32(a + 12)));
}

/* ---- 0x46342C (object, key): the element {key, word, u16, -} of 12 bytes with that key in the sorted array
 * {data at +0x24C, count at +0x250}: the game's bsearch 0x625868 with the comparator 0x1DF74 (key - element's key,
 * as a 32-bit difference). Another comparator in the descriptor: the game's 0x46342C is called. ---- */
enum : uint32_t { kLookup = 0x0046342C, kKeyCompare = 0x0001DF74 };
static Addr lookup(ppu_context* c, Addr object, uint32_t key, uint32_t returnAddress)
{
    const Addr compare = load32(baseOf(c, -0x79C8) - 0x7F94);
    if (__builtin_expect(load32(compare) != kKeyCompare, 0)) {
        c->gpr[3] = object;
        c->gpr[4] = (uint64_t)(int64_t)(int32_t)key;
        callGame(c, kLookup, returnAddress);
        return (Addr)c->gpr[3];
    }
    Addr low = load32(object + 0x24C);
    uint32_t n = load32(object + 0x250);
    while (n) {
        const uint32_t half = n >> 1;
        const Addr mid = low + half * 12u;
        const int32_t order = (int32_t)(key - load32(mid));
        if (order == 0) return mid;
        if (order > 0) { low = mid + 12u; n = n - half - 1; }
        else n = half;
    }
    return 0;
}

/* ---- 0x16470 (a, b, c, entry): does the entry's sorted table {data, count} at +0x14 of 12-byte keys {k0, k1, k2}
 * (-1 = any, for k1 and k2) hold (a, b, c)? Walked in order, it stops at the first key past (a, b). ---- */
static bool matchEntry(int32_t a, int32_t b, int32_t want, Addr entry)
{
    const Addr table = entry + 0x14;
    const int32_t n = (int32_t)load32(table + 4);
    if (n <= 0) return false;
    const Addr data = load32(table);
    for (uint32_t i = 0; i < (uint32_t)n; i++) {
        const Addr k = data + 12u * i;
        const int32_t k0 = (int32_t)load32(k);
        if (k0 < a) continue;
        if (k0 > a) return false;
        const int32_t k1 = (int32_t)load32(k + 4);
        if (k1 != -1) {
            if (k1 < b) continue;
            if (k1 > b) return false;
        }
        const int32_t k2 = (int32_t)load32(k + 8);
        if (k2 == -1) return true;
        if (want == -1) return false;
        if (k2 >= want) return k2 == want;
    }
    return false;
}
/* 0x16518 (list {entries, count}, a, b, c): the first entry that matches, or 0 (the count is read again each time) */
static Addr findMatching(Addr list, int32_t a, int32_t b, int32_t want)
{
    if ((int32_t)load32(list + 4) <= 0) return 0;
    for (int32_t i = 0;;) {
        const Addr e = load32(load32(list) + 4u * (uint32_t)i);
        i++;
        if (matchEntry(a, b, want, e)) return e;
        if (!((int32_t)load32(list + 4) > i)) return 0;
    }
}

/* ---- 0x2EC588's work: the 3x4 matrix (rows x y z, position; the first three floats of each) to +0x10 of each of
 * the five objects at entity +0x7C, +0x8C, +0x80, +0x84, +0x88 (in this order) that are not 0 ---- */
static const uint32_t kLightSlots[5] = {0x7C, 0x8C, 0x80, 0x84, 0x88};
PC_INLINE void rowWords(uint32_t* w, Vec v)
{
    alignas(16) uint32_t t[4];
    _mm_store_si128((__m128i*)t, _mm_castps_si128(v));
    w[0] = t[0]; w[1] = t[1]; w[2] = t[2];
}

/* ---- the check of 0x139350 ---- */
struct LightCopyCheck { uint64_t calls, copies, wrong, shown; };
static LightCopyCheck s_lightCopyCheck;


/* ================================================================================================================ */

/* 0x00465404 entity_light_attenuation (the function map's name; it is a HUD widget's alpha):
 * (r3 widget, r4 key) -> f1. alpha = the widget's opacity (+0x2D8), times, for a widget with USE_HUD_ALPHA (byte
 * +0x310), the HUD option's factor (table [r30-0x7F38] + 0x20, index = the profile's word +0x69C of [r30-0x7F18]).
 * At 1/255 or more (the float [r30-0x7F14]; NaN: returned as it is), the widget's animated tracks: the element with
 * the key in the array of [widget+0x14] (0x46342C; none: returned). Its word +4 is the mode. Then for each element of
 * the chain: a u16 at +8 >= 0 multiplies alpha by the float at that index of [[E+0x190]+0x634] (E = the entity the
 * chain is at, first the widget); below 1/255, or mode 1, ends it; mode 0 ends it after the first element; else the
 * next element comes from the game's 0x4652EC(&E, &key) (bone links and the parent, a virtual call), until 0.
 * Nothing left to the game; a comparator other than 0x1DF74 in the lookup's descriptor = the game's 0x46342C. */
void entity_light_attenuation(ppu_context* c)
{
    const Addr widget = argInt(c, 3);
    const uint32_t key = argInt(c, 4);
    const Addr base = baseOf(c, -0x79C8);
    float alpha = loadFloat(widget + 0x2D8);
    if (load8(widget + 0x310)) {
        const Addr options = load32(base - 0x7F18), table = load32(base - 0x7F38);
        alpha *= loadFloat(table + (load32(options + 0x69C) << 2) + 0x20);
    }
    const float threshold = loadFloat(base - 0x7F14);
    if (!(alpha >= threshold)) { returnFloat(c, alpha); nanValue(kGroup, "hud_widget_alpha", "widget alpha", alpha); return; }
    KeepLink keep(c);
    StackFrame f(c, 0xC0 - 0x70);
    Addr element = lookup(c, load32(widget + 0x14), key, 0x004654C4);
    if (element) {
        const int32_t mode = (int32_t)load32(element + 4);
        const Addr at = f.room();                                   /* the original's sp+0x70 {E, key} */
        store32(at, widget);
        store32(at + 4, key);
        for (;;) {
            const int32_t h = (int16_t)load16(element + 8);
            if (h >= 0) {
                const Addr entity = load32(at);
                alpha *= loadFloat(load32(load32(entity + 0x190) + 0x634) + ((uint32_t)h << 2));
                if (alpha < threshold || mode == 1) break;
            }
            if (mode == 0) break;
            c->gpr[3] = at;
            c->gpr[4] = at + 4;
            callGame(c, 0x004652EC, 0x00465538);
            element = (Addr)c->gpr[3];
            if (!element) break;
        }
    }
    returnFloat(c, alpha);
    nanValue(kGroup, "hud_widget_alpha", "widget alpha", alpha);               /* NaN bits: products (fmuls); f1 is used as a number */
}

/* 0x002EC588 copy_light_transforms (r4 entity, r5 matrix): rows x y z and the position (three floats each) of the
 * matrix at r5 to +0x10 of each of the entity's five light objects (+0x7C, +0x8C, +0x80, +0x84, +0x88; 0 = none),
 * read from r5 again for each, as the game does (r3 = r5 after it, ctr = 0) */
void copy_light_transforms(ppu_context* c)
{
    const Addr entity = argInt(c, 4), matrix = argInt(c, 5);
    for (int s = 0; s < 5; s++) {
        const Addr p = load32(entity + kLightSlots[s]);
        if (!p) continue;
        for (uint32_t k = 0; k < 4; k++) {
            uint32_t w[3];
            rowWords(w, loadVec(matrix + 16 * k));
            storeWords(p + 0x10 + 12 * k, w, 3);
        }
        nanFloats(kGroup, "copy_light_transforms", "light transform", p + 0x10, 12);   /* a bit copy: no NaN of ours */
    }
    c->gpr[3] = c->gpr[5];
    c->ctr = 0;
}

/* 0x00139350 entity_visibility_update (r3 entity): flags byte +0x59, state (signed byte) +0x58. Nothing when bit
 * 0x40 is set. State 0, or bit 0x04: bit 0x08 cleared. Else bit 0x01 with state 2: the bone matrix
 * [[+0x50]+0xF8] + 64 (the s16 at +0x5C + 1) to the five light objects (0x2EC588's copy, of a snapshot of it), the
 * flags read again; then bit 0x08 cleared when 0x80 or 0x20 is set. */
void entity_visibility_update(ppu_context* c)
{
    const Addr e = argInt(c, 3);
    uint8_t flags = load8(e + 0x59);
    if (flags & 0x40) return;
    const int8_t state = (int8_t)load8(e + 0x58);
    if (state == 0 || (flags & 0x04)) { store8(e + 0x59, flags & ~8u); return; }
    if ((flags & 0x01) && state == 2) {
        const Addr m = load32(load32(e + 0x50) + 0xF8) + (((uint32_t)(int32_t)(int16_t)load16(e + 0x5C) + 1u) << 6);
        const Mat4 rows = loadMat4(m);
        uint32_t w[12];
        rowWords(w, rows.x); rowWords(w + 3, rows.y); rowWords(w + 6, rows.z); rowWords(w + 9, rows.pos);
        for (int s = 0; s < 5; s++)
            if (const Addr p = load32(e + kLightSlots[s])) { storeWords(p + 0x10, w, 12); nanFloats(kGroup, "entity_visibility_update", "light transform", p + 0x10, 12); }
        c->gpr[3] = c->gpr[1] - 0xC0 + 0x70;                        /* as 0x2EC588 leaves it */
        flags = load8(e + 0x59);
    }
    if (flags & 0xA0) store8(e + 0x59, flags & ~8u);
}

/* PS3_PC_MAIN1_CHECK for 0x139350: what the PC version would write (the flags byte, the 12 words of each light
 * object), predicted without writing; then the game's version runs; the two compared */
void entity_light_copy_check(ppu_context* c, ppu_hook_body body)
{
    LightCopyCheck& k = s_lightCopyCheck;
    const Addr e = argInt(c, 3);
    const uint8_t flags = load8(e + 0x59);
    const int8_t state = (int8_t)load8(e + 0x58);
    bool copy = false;
    uint32_t w[12];
    Addr to[5] = {0, 0, 0, 0, 0};
    if (!(flags & 0x40) && state != 0 && !(flags & 0x04) && (flags & 0x01) && state == 2) {
        copy = true;
        const Mat4 rows = loadMat4(load32(load32(e + 0x50) + 0xF8) + (((uint32_t)(int32_t)(int16_t)load16(e + 0x5C) + 1u) << 6));
        rowWords(w, rows.x); rowWords(w + 3, rows.y); rowWords(w + 6, rows.z); rowWords(w + 9, rows.pos);
        for (int s = 0; s < 5; s++) to[s] = load32(e + kLightSlots[s]);
    }
    const uint8_t expect = (flags & 0x40) || !(state == 0 || (flags & 0x04) || (flags & 0xA0)) ? flags : (uint8_t)(flags & ~8u);
    runBody(c, body);
    k.calls++;
    bool same = load8(e + 0x59) == expect;
    if (copy) {
        k.copies++;
        for (int s = 0; s < 5; s++)
            if (to[s])
                for (int i = 0; i < 12; i++) same &= load32(to[s] + 0x10 + 4 * i) == w[i];
    }
    if (same) return;
    k.wrong++;
    if (k.shown++ < 8)
        fprintf(stderr, "[main1-check] entity_visibility_update(%08X): flags %02X state %d, game left %02X, pc %02X, copy %d\n", e, flags, state,
                load8(e + 0x59), expect, copy);
}
void entity_light_copy_check_report()
{
    const LightCopyCheck& k = s_lightCopyCheck;
    fprintf(stderr, "[main1-check] entity_visibility_update: %llu calls, %llu with the light copy, %llu not the same\n", (unsigned long long)k.calls,
            (unsigned long long)k.copies, (unsigned long long)k.wrong);
}

/* 0x0001E1E8 get_float_by_state (r3 object) -> f1: the float +0x28 of the table [r30-0x7FE8] when the object's
 * entity ([+0x1C]) has, at [[+0x190]+0x614], a part whose byte +0x10 is set; else its float +8 */
void get_float_by_state(ppu_context* c)
{
    const Addr part = load32(load32(load32(argInt(c, 3) + 0x1C) + 0x190) + 0x614);
    const Addr table = load32(baseOf(c, -0x7F90) - 0x7FE8);
    const float r = loadFloat(table + (part && load8(part + 0x10) ? 0x28 : 8));
    returnFloat(c, r);
    nanValue(kGroup, "get_float_by_state", "state float", r);                  /* a load: its bits are the game's */
}

/* 0x0001E25C get_height (r3 object) -> f1: the float +0x2C of [+0x8C], or the float [r30-0x7FF0] (0) without one */
void get_height(ppu_context* c)
{
    const Addr p = load32(argInt(c, 3) + 0x8C);
    const float r = p ? loadFloat(p + 0x2C) : loadFloat(baseOf(c, -0x7F90) - 0x7FF0);
    returnFloat(c, r);
    nanValue(kGroup, "get_height", "height", r);                               /* a load: its bits are the game's */
}

/* 0x002C11AC actor_get_world_matrix (r3 out, r4 actor) -> r3 = out: the actor's local matrix (+0x120) as it is
 * (byte +0x1AC set, or no parent at +0x178 and byte +0x1AE clear), through its own parent matrix (+0xB0; no parent,
 * +0x1AE set), or through its parent's: a parent whose type (virtual +0x10, word +4) is 5..0xD9 gives its bone
 * matrix [+0xF8] + 64 (the actor's bone +0x17C + 1); another gives its world matrix (the game's 0x4AB55C) */
void actor_get_world_matrix(ppu_context* c)
{
    const Addr out = argInt(c, 3), actor = argInt(c, 4), local = actor + 0x120;
    if (load8(actor + 0x1AC)) { copyRows(out, local); returnAddr(c, out); return; }
    const Addr parent = load32(actor + 0x178);
    if (!parent) {
        if (!load8(actor + 0x1AE)) copyRows(out, local);
        else {
            const Mat4 p = loadMat4(actor + 0xB0);
            storeComposed(out, p, loadMat4(local));
        }
        returnAddr(c, out);
        return;
    }
    const uint32_t bone = load32(actor + 0x17C);
    Mat4 m;
    {
        KeepLink keep(c);
        StackFrame f(c, 0xE0 - 0x70);
        c->gpr[3] = parent;
        call(c, method(parent, 0x10), 0x002C121C);
        const int32_t type = (int32_t)load32((Addr)c->gpr[3] + 4);
        if (type > 4 && type <= 0xD9) m = loadMat4(load32(parent + 0xF8) + ((bone + 1u) << 6));
        else {
            c->gpr[3] = f.room();
            c->gpr[4] = parent;
            callGame(c, 0x004AB55C, 0x002C1244);
            m = loadMat4(f.room());
        }
    }
    storeComposed(out, m, loadMat4(local));
    returnAddr(c, out);
}

/* 0x0001F5C4 get_entity_transform (r3 a, r4 b) -> v2: a colour (or scale) vector: s * (v * b's vector +0x1280),
 * with s = a's +0x6C x the definition's (d = [[[a+0x34]]], 0 when [[a+0x34]] is 0) +0x5C x its +0x58 x the entry's
 * float +0x24, v = the entry's vector +0x30; the entry = the first of the list [b+0x190]+0x65C that matches
 * (a's +0x10, d's +0x10, any) (0x16518; none: 1.0 and (1,1,1,1)). r3 = 0x3F800000 after it, as the game leaves it. */
Vec entity_scale(Addr a, Addr b)
{
    const Addr holder = load32(load32(a + 0x34));
    const Addr d = holder ? load32(holder) : 0;
    const Addr entry = findMatching(load32(b + 0x190) + 0x65C, (int32_t)load32(a + 0x10), (int32_t)load32(d + 0x10), -1);
    float scale;
    Vec v;
    if (entry) { scale = loadFloat(entry + 0x24); v = loadVec(entry + 0x30); }
    else { scale = 1.0f; v = one(); }
    const float s = ((loadFloat(a + 0x6C) * loadFloat(d + 0x5C)) * loadFloat(d + 0x58)) * scale;
    const Vec t = mulAdd(v, loadVec(b + 0x1280), zero());
    return mulAdd(splat(s), t, zero());
}
void get_entity_transform(ppu_context* c)
{
    returnVec(c, entity_scale(argInt(c, 3), argInt(c, 4)));
    c->gpr[3] = 0x3F800000u;
}

/* 0x0036576C anim_get_bone_matrix (r3 out, r4 anim) -> r3 = out: a copy of a matrix of [anim+0xF8]: with a rig
 * ([+0x814]): its part ([+0x14]) has a u16 bone at +0x20; when the part's table {data, count} at +0x18 counts more,
 * the matrix of (the 80-byte record's word +0x4C) + 1, else the first; without a rig: the bone of the name 0x1FA
 * (the game's 0x324A00 on [anim+0x14]) + 1, or the identity when it has none (-1) */
void anim_get_bone_matrix(ppu_context* c)
{
    const Addr out = argInt(c, 3), anim = argInt(c, 4);
    const Addr rig = load32(anim + 0x814);
    if (rig) {
        const Addr part = load32(rig + 0x14), table = part + 0x18;
        const uint32_t bone = load16(part + 0x20);
        uint32_t offset = 0;
        if ((int32_t)load32(table + 4) > (int32_t)bone) offset = (load32(load32(table) + bone * 80u + 0x4C) + 1u) << 6;
        copyRows(out, load32(anim + 0xF8) + offset);
        returnAddr(c, out);
        return;
    }
    int32_t index;
    {
        KeepLink keep(c);
        StackFrame f(c, 0x90 - 0x70);
        c->gpr[3] = load32(anim + 0x14);
        c->gpr[4] = 0x1FA;
        c->gpr[5] = 0x10;
        c->gpr[6] = 0;
        callGame(c, 0x00324A00, 0x00365850);
        index = (int32_t)(uint32_t)c->gpr[3];
    }
    if (index == -1) {
        storeVec(out, _mm_setr_ps(1, 0, 0, 0));
        storeVec(out + 0x30, _mm_setr_ps(0, 0, 0, 1));
        storeVec(out + 0x10, _mm_setr_ps(0, 1, 0, 0));
        storeVec(out + 0x20, _mm_setr_ps(0, 0, 1, 0));
    } else copyRows(out, load32(anim + 0xF8) + (((uint32_t)index + 1u) << 6));
    returnAddr(c, out);
}

/* 0x002BF708 (the body of 0x2BF704 effect_build_matrix, which only sets v8 = 1 1 1 1 and goes on here; this version
 * reads no v8, so it is right at either address) (r3 out, r4 effect, r5 matrix, f1 t) -> r3 = out:
 * out = identity; then scale s = t * [+0xDC] + 1 on the axes; the position t * d, d = the effect's direction +0xB8
 * (mode +0xEC: 0 as it is, 1 turned by the matrix at r5 (w = 0), else 0), w = 1; when the spin [+0xE0] is not 0:
 * out = the rotation (the game's 0x4EA460: axis +0xC4, angle t * spin) through out. Every store of the game's, in
 * its order (its later loads of r5 and of out could see them). */
void effect_build_matrix(ppu_context* c)
{
    const Addr out = argInt(c, 3), effect = argInt(c, 4), base = baseOf(c, -0x7BB0);
    const float t = argFloat(c, 1);
    storeVec(out + 0x30, _mm_setr_ps(0, 0, 0, 1));
    storeVec(out, _mm_setr_ps(1, 0, 0, 0));
    storeVec(out + 0x20, _mm_setr_ps(0, 0, 1, 0));
    storeVec(out + 0x10, _mm_setr_ps(0, 1, 0, 0));
    const int32_t mode = (int32_t)load32(effect + 0xEC);
    Vec d;
    if (mode == 0) d = loadUnaligned(effect + 0xB8);
    else if (mode == 1) {
        const Addr r = argInt(c, 5);
        const Vec x = loadVec(r), dir = loadUnaligned(effect + 0xB8), y = loadVec(r + 0x10), z = loadVec(r + 0x20);
        d = mulAdd(z, lane<2>(dir), mulAdd(y, lane<1>(dir), mulAdd(x, lane<0>(dir), zero())));
    } else d = zero();
    const float s = fmadd(t, loadFloat(effect + 0xDC), loadFloat(base - 0x7F40));
    const float w1 = first(loadVec(load32(base - 0x7EDC)));          /* 1.0 */
    storeVec(out + 0x10, _mm_setr_ps(0, s, 0, 0));
    storeVec(out + 0x20, _mm_setr_ps(0, 0, s, 0));
    storeVec(out + 0x30, _mm_setr_ps(0, 0, 0, 1));
    storeVec(out, _mm_setr_ps(s, 0, 0, 0));
    storeVec(out + 0x30, _mm_blend_ps(mulAdd(splat(t), d, zero()), _mm_set1_ps(w1), 8));
    const float spin = loadFloat(effect + 0xE0);
    if (spin == loadFloat(base - 0x7FAC)) { returnAddr(c, out); return; }
    {
        KeepLink keep(c);
        StackFrame f(c, 0x110 - 0x70);
        const Addr q = f.room();
        c->gpr[3] = q;
        returnVec(c, loadUnaligned(effect + 0xC4));                  /* v2 = the axis */
        c->fpr[1] = (double)(t * spin);
        callGame(c, 0x004EA460, 0x002BF8A8);
        storeComposed(out, loadMat4(out), loadMat4(q));
    }
    returnAddr(c, out);
}

/* 0x0013810C check_light_affects_object (r3 object, r4 light handle, r5 view, f1 distance^2) -> r3: 1 when the
 * object's flags (+0x59) have 0x10; else 0 when the near band squared is above f1 or f1 is above the far band
 * squared, else 1 (a NaN: 1). The bands: the light's record (the handle's low word & ~15) bytes +0xD and +0xE index
 * the table [r30-0x8000] (near: [k], far: [k + 1]), times the camera's level-of-detail factor ([view+0x2F0]+0x2B0). */
void check_light_affects_object(ppu_context* c)
{
    if (load8(argInt(c, 3) + 0x59) & 0x10) { returnInt(c, 1); return; }
    const Addr record = load32(argInt(c, 4) + 4) & ~15u, bands = load32(baseOf(c, -0x7DA0) - 0x8000);
    const float lod = loadFloat(load32(argInt(c, 5) + 0x2F0) + 0x2B0);
    const float nearBand = loadFloat(bands + 4u * load8(record + 0xD)) * lod;
    const float farBand = loadFloat(bands + 4u * load8(record + 0xE) + 4) * lod;
    const double d = c->fpr[1];
    if ((double)flushed(nearBand * nearBand) > d) { returnInt(c, 0); return; }
    returnInt(c, d > (double)flushed(farBand * farBand) ? 0 : 1);
}

/* 0x0021FD14 gcm_get_viewport (r3 out) -> r3 = out: x/W, y/H, w/W, h/H of the top of the viewport stack
 * ([r30-0x7FF8]: {entries of 20 bytes {&{W, H}, x, y, w, h}, count}); an empty stack: 0, 0, 1, 1. It only reads
 * (no GCM call). */
void gcm_get_viewport(ppu_context* c)
{
    const Addr out = argInt(c, 3), stack = load32(baseOf(c, -0x7C78) - 0x7FF8);
    const int32_t n = (int32_t)load32(stack + 4);
    if (n <= 0) {
        store32(out + 4, 0);
        store32(out + 0xC, 0x3F800000u);
        store32(out, 0);
        store32(out + 8, 0x3F800000u);
    } else {
        const Addr e = load32(stack) + 20u * (uint32_t)n - 20u, size = load32(e);
        const float W = (float)(int32_t)load32(size), H = (float)(int32_t)load32(size + 4);
        const float x = (float)(int32_t)load32(e + 4), y = (float)(int32_t)load32(e + 8);
        const float w = (float)(int32_t)load32(e + 12), h = (float)(int32_t)load32(e + 16);
        storeFloat(out + 4, y / H);
        storeFloat(out + 8, w / W);
        storeFloat(out + 0xC, h / H);
        storeFloat(out, x / W);
    }
    returnAddr(c, out);
}

}   /* namespace ent */
}   /* namespace sle */

/* ---- the public functions (what each does: above its body in sle::ent) ---- */
/* 0x00465404 entity_light_attenuation */
void entity_light_attenuation(ppu_context* c) { sle::ent::entity_light_attenuation(c); }
/* 0x002EC588 copy_light_transforms */
void copy_light_transforms(ppu_context* c) { sle::ent::copy_light_transforms(c); }
/* 0x00139350 entity_visibility_update */
void entity_visibility_update(ppu_context* c) { sle::ent::entity_visibility_update(c); }
/* 0x0001E1E8 get_float_by_state */
void get_float_by_state(ppu_context* c) { sle::ent::get_float_by_state(c); }
/* 0x0001E25C get_height */
void get_height(ppu_context* c) { sle::ent::get_height(c); }
/* 0x002C11AC actor_get_world_matrix */
/* NaN bits: copies keep the game's bits; the products' NaNs are left as SSE makes them (the matrix is used as numbers) */
void actor_get_world_matrix(ppu_context* c)
{
    const Addr out = argInt(c, 3);
    sle::ent::actor_get_world_matrix(c);
    nanVecs(kGroup, "actor_get_world_matrix", "actor world matrix", out, 4);
}
Vec entityScale(Addr clips, Addr entity) { return sle::ent::entity_scale(clips, entity); }      /* walk_clips.h */
/* 0x0001F5C4 get_entity_transform */
/* NaN bits: products (vmaddfp + 0) whose NaN SSE picks; v2 is used as a colour, as numbers */
void get_entity_transform(ppu_context* c)
{
    sle::ent::get_entity_transform(c);
    nanVec(kGroup, "get_entity_transform", "entity tint", argVec(c, 2));
}
/* 0x0036576C anim_get_bone_matrix */
/* a bit copy (or the identity): no NaN of ours */
void anim_get_bone_matrix(ppu_context* c)
{
    const Addr out = argInt(c, 3);
    sle::ent::anim_get_bone_matrix(c);
    nanVecs(kGroup, "anim_get_bone_matrix", "bone matrix", out, 4);
}
/* 0x002BF708 effect_build_matrix */
/* NaN bits: products whose NaN SSE picks; the matrix is used as numbers */
void effect_build_matrix(ppu_context* c)
{
    const Addr out = argInt(c, 3);
    sle::ent::effect_build_matrix(c);
    nanVecs(kGroup, "effect_build_matrix", "effect matrix", out, 4);
}
/* 0x0013810C check_light_affects_object */
void check_light_affects_object(ppu_context* c) { sle::ent::check_light_affects_object(c); }
/* 0x0021FD14 gcm_get_viewport */
/* NaN bits: x / W of integers: a NaN only from 0 / 0 (0x7FC00000 on the PS3, SSE's sign set); the fractions are used as numbers */
void gcm_get_viewport(ppu_context* c)
{
    const Addr out = argInt(c, 3);
    sle::ent::gcm_get_viewport(c);
    nanFloats(kGroup, "gcm_get_viewport", "viewport fraction", out, 4);
}
/* the check of 0x00139350 (PS3_PC_MAIN1_CHECK) and its report line */
void entity_light_copy_check(ppu_context* c, ppu_hook_body body) { sle::ent::entity_light_copy_check(c, body); }
void entity_light_copy_check_report() { sle::ent::entity_light_copy_check_report(); }

}   /* namespace game */

/* ================================================================================================================
 * trees (helpers in slc)
 * ================================================================================================================ */
namespace game {
namespace slc {

/* ---- the vector unit's way with tiny numbers (VMX non-Java mode): a denormal input counts as 0 and a denormal
 * result becomes 0 (each keeps its sign). Applied to what feeds a decision, so every compare is the PS3's. ---- */
static const float kFltMin = 1.17549435e-38f;
PC_INLINE Vec ftz(Vec v)
{
    const Vec tiny = _mm_cmplt_ps(absolute(v), splat(kFltMin));                 /* false for NaN */
    return _mm_andnot_ps(_mm_and_ps(tiny, _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF))), v);
}
PC_INLINE Vec vload(Addr a) { return ftz(loadVec(a)); }                         /* lvx, as the vector unit reads it */
PC_INLINE Vec vadd(Vec a, Vec b) { return ftz(add(a, b)); }
PC_INLINE Vec vsub(Vec a, Vec b) { return ftz(sub(a, b)); }
PC_INLINE Vec vmul(Vec a, Vec b) { return ftz(mul(a, b)); }                     /* vmaddfp a, b, +0 */
PC_INLINE Vec vmadd(Vec a, Vec b, Vec c) { return ftz(mulAdd(a, b, c)); }
/* vmaxfp / vminfp: the PS3's (nan_check.h). The trees and matrices_close only decide on their results (they write no
 * float: their outputs are 1 / 0, leaf numbers and item pointers, nothing to check) */
PC_INLINE Vec maxNaN(Vec a, Vec b) { return ps3Max(a, b); }
PC_INLINE Vec minNaN(Vec a, Vec b) { return ps3Min(a, b); }
/* vcmpgtfp. ... all lanes x y z */
PC_INLINE bool allGreaterXYZ(Vec a, Vec b) { return (_mm_movemask_ps(_mm_cmpgt_ps(a, b)) & 7) == 7; }
/* a.x + a.y + a.z in lane 0 and b.x + b.y + b.z in lane 1, added in the game's order ((x + y) + z) */
PC_INLINE Vec sumsXYZ(Vec a, Vec b)
{
    const Vec xy = _mm_unpacklo_ps(a, b), zw = _mm_unpackhi_ps(a, b);        /* ax bx ay by / az bz aw bw */
    return vadd(vadd(xy, _mm_movehl_ps(xy, xy)), zw);
}

/* ---- 00482D74: a box against a tree of planes. node (32 bytes) = {plane n.xyz d, +0x10 back, +0x14 front}: the
 * links are counts of nodes forward from the node, 0 = a leaf. n . p over the box, its least and its most. ---- */
struct BoxSums { float least, most; };
PC_INLINE BoxSums boxAgainstPlane(Vec plane, Vec lo, Vec hi)
{
    const Vec a = vmul(plane, lo), b = vmul(plane, hi);
    const Vec s = sumsXYZ(minNaN(a, b), maxNaN(a, b));
    const Vec d = vsub(s, lane<3>(plane));                                     /* lane 0: least - d, lane 1: most - d */
    return BoxSums{first(d), first(lane<1>(d))};
}
enum { kPlaneStack = 64 };                                                     /* the game's frame has room for 64 */
/* 1 = some of the box is in a front leaf, 0 = none, -1 = more open branches than the game's stack holds */
static int boxInPlaneTree(Addr tree, Addr box)
{
    const Vec lo = vload(box), hi = vload(box + 16);
    /* the first four nodes along the front links: is the whole box behind one of them? */
    Addr node = tree;
    bool behind = false;
    for (int i = 0; i < 4; i++) {
        const Vec plane = vload(node), a = vmul(plane, lo), b = vmul(plane, hi);
        const Vec most = sumsXYZ(maxNaN(a, b), zero());
        behind |= first(lane<3>(plane)) > first(most);
        node += load32(node + 0x14) << 5;                                      /* the fourth's front link: where the walk starts */
    }
    if (behind) return 0;
    Addr open[kPlaneStack];
    int n = 0;
    for (;;) {
        const BoxSums s = boxAgainstPlane(vload(node), lo, hi);
        if (!(s.least > 0.0f)) {
            const uint32_t back = load32(node + 0x10);
            if (s.most < 0.0f) {                                               /* all behind: the back side only */
                if (back) { node += back << 5; continue; }
                if (!n) return 0;
                node = open[--n];
                continue;
            }
            if (back) {                                                        /* across (or NaN): both sides */
                if (n == kPlaneStack) return -1;
                open[n++] = node + (back << 5);
            }
        }
        const uint32_t front = load32(node + 0x14);
        if (!front) return 1;
        node += front << 5;
    }
}

/* ---- 006ECE10: a point against a 2D tree of lines. node (16 bytes) = {a, b, c, pad, +0xC halfword below, +0xE
 * halfword above}: a child >= 0 = that many nodes forward, < 0 = a leaf's number. Distance a x + b y - c; within
 * radius r of the line: both sides, the lower (as unsigned words) of the two answers. ---- */
PC_INLINE float fusedMulAdd(float a, float b, float c)
{
#if defined(__FMA__)
    return _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(c)));
#else
    return (float)((double)a * (double)b + (double)c);                         /* the product is exact in double */
#endif
}
static int32_t leafOfPoint(Addr node, float r, float x, float y)
{
    const float minusR = -r;
    for (;;) {
        const float d = fusedMulAdd(x, loadFloat(node), y * loadFloat(node + 4)) - loadFloat(node + 8);
        int32_t below = (int16_t)(load32(node + 0xC) >> 16), above = (int16_t)load32(node + 0xC);
        if (r < d) {
            if (above < 0) return above;
            node += (uint32_t)above << 4;
        } else if (minusR > d) {
            if (below < 0) return below;
            node += (uint32_t)below << 4;
        } else {                                                               /* within r, or NaN */
            if (below >= 0) below = leafOfPoint(node + ((uint32_t)below << 4), r, x, y);
            if (above >= 0) above = leafOfPoint(node + ((uint32_t)above << 4), r, x, y);
            return (uint32_t)below <= (uint32_t)above ? below : above;
        }
    }
}

/* ---- 0029A1E0: the items of a tree of boxes that overlap a box ---- */
struct KeepLink {
    ppu_context* c;
    uint64_t lr;
    explicit KeepLink(ppu_context* ctx) : c(ctx), lr(ctx->lr) {}
    ~KeepLink() { c->lr = lr; }
};
PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress); }
/* a node's box, through its matrix (byte +0xD >= 0: the matrix base + 64 * it) as a box around the turned box */
PC_INLINE void nodeBox(Addr node, Addr matrices, Vec* lo, Vec* hi)
{
    const Vec a = vload(node), b = vload(node + 16);
    const int8_t m = (int8_t)load8(node + 0xD);
    if (m < 0) { *lo = a; *hi = b; return; }
    const Addr at = matrices + ((uint32_t)(int32_t)m << 6);
    const Vec mx = vload(at), my = vload(at + 16), mz = vload(at + 32), mp = vload(at + 48);
    const Vec centre = vmul(vadd(a, b), splat(0.5f)), half = vsub(b, centre);
    const Vec c = vadd(vmadd(mz, lane<2>(centre), vmadd(my, lane<1>(centre), vmul(mx, lane<0>(centre)))), mp);
    const Vec e = vmadd(lane<2>(half), absolute(mz), vmadd(lane<0>(half), absolute(mx), vmul(lane<1>(half), absolute(my))));
    *hi = vadd(c, e);
    *lo = vsub(c, e);
}

}   /* namespace slc */

/* ================================================================================================================ */

/* 004E9C38 (map: aabb_overlap_test) are two matrices (r3, r4: four rows) the same within a tolerance: every number of
 * the first three rows within f1, of the fourth within f2 (|difference| < tolerance; NaN = no) -> r3 1 / 0 */
void matrices_close(ppu_context* c)
{
    using namespace slc;
    const Addr a = (Addr)c->gpr[3], b = (Addr)c->gpr[4];
    const Vec rowsTolerance = ftz(splat((float)c->fpr[1])), lastTolerance = ftz(splat((float)c->fpr[2]));
    bool close = true;
    for (uint32_t row = 0; row < 4 && close; row++) {
        const Vec d = absolute(vsub(vload(a + 16 * row), vload(b + 16 * row)));
        const Vec most = maxNaN(maxNaN(maxNaN(lane<0>(d), lane<1>(d)), lane<2>(d)), lane<3>(d));
        close = first(row < 3 ? rowsTolerance : lastTolerance) > first(most);
    }
    returnInt(c, close ? 1 : 0);
}

/* 00482D74 (map: frustum_cull_node) is any of the box at r4 (min, max) in the open space of the plane tree at r3?
 * r5 = 0: 1 at once. The box wholly behind one of the first four planes along the front links: 0. Then the walk:
 * wholly in front of a plane -> its front child (a front leaf: 1), wholly behind -> its back child (a back leaf: the
 * next open branch, none left: 0), across -> both (back kept for later). -> r3. More than 64 open branches (the game's
 * own stack would run over its saved registers): left to the game. */
bool box_in_plane_tree(ppu_context* c)
{
    if (!(uint32_t)c->gpr[5]) { returnInt(c, 1); return true; }
    const int r = slc::boxInPlaneTree((Addr)c->gpr[3], (Addr)c->gpr[4]);
    if (r < 0) return false;
    returnInt(c, r);
    return true;
}

/* 006ECE10 (map: bvh_ray_query) the leaf of the 2D line tree at r4 that the point v3.xy is in (v2.x = a radius:
 * points that close to a line are in both sides, the lower answer as unsigned wins) -> r3 (a negative number).
 * r3 in = only passed on. */
void point_tree_leaf(ppu_context* c)
{
    const Vec r = argVec(c, 2), p = argVec(c, 3);
    returnInt(c, slc::leafOfPoint((Addr)c->gpr[4], first(r), first(p), first(lane<1>(p))));
}
/* 004D8F60: the same for the tree at [r3] (the game's wrapper with a scratch frame it never uses) */
void point_tree_leaf_of(ppu_context* c)
{
    const Vec r = argVec(c, 2), p = argVec(c, 3);
    returnInt(c, slc::leafOfPoint(load32((Addr)c->gpr[3]), first(r), first(p), first(lane<1>(p))));
}

/* 0029A1E0 (map: cull_octree_nodes) the items of the box tree of r3 that overlap the box with corners v2 and v3,
 * strictly (touching = no; NaN = no), each accepted by the filter at r9 ({function, context}: none = all) -> the 9th
 * argument's array (the word at the caller's r1 + 0x74), at most r10 of them; r3 = how many.
 * S4b (2026-12-22): the walk's stack of {count, nodes, matrices, items} is a host array of 1024 entries on this
 * function's own stack. The game's version took the allocator at 0x9A8C78 (push a block, a 16 KB alloc through a
 * descriptor it filled in, the free, the pop: four game calls and the guest words around them) for every call; none of
 * it is seen by anyone (the block is balanced, the filter's own allocations come after the push either way).
 * A node (32 bytes): box min, max (through the matrix +0xD if >= 0), +0xC its kind: 0 = a group (+0xE count, +0x1C
 * nodes), 1 = an item (+0x1C = its number among items; items are 32 bytes, +4 = 0: none), 2 = a model ([+0x1C] = {+4
 * items, +0xA matrices, +0xC count, +0x10 matrices of 128 bytes, then its nodes}).
 * The filter, when given, is a game function called with r3 = its context, r4 = the item. */
static uint64_t s_filterCalls, s_filterFns[8], s_filterFnCalls[8];
static uint32_t s_filterFnCount;
static void boxesWalk(ppu_context* c, uint32_t* foundItems)
{
    using namespace slc;
    KeepLink keep(c);
    const Vec qa = argVec(c, 2), qb = argVec(c, 3);
    const Vec qlo = ftz(minNaN(qa, qb)), qhi = ftz(maxNaN(qa, qb));
    const Addr root = (Addr)c->gpr[3], filter = (Addr)c->gpr[9];
    const int32_t most = (int32_t)c->gpr[10];
    const Addr out = load32((Addr)c->gpr[1] + 0x74);
    StackFrame f(c, 0x1C0 - 0x70);                                             /* the game's frame: a filter's callees run below it */
    struct Entry { int32_t n; Addr nodes, matrices, items; };
    Entry stack[1024];
    int32_t count = 1;
    stack[0] = Entry{(int32_t)(load32(root + 0x7C) & 0xFFFFu), load32(root + 0x8C), 0, 0};
    int32_t found = 0;
    const Addr filterFn = filter ? load32(filter) : 0;
    const bool kindFilter = filterFn && load32(filterFn) == 0x0007ACC8u && space_on(kSpaceFilter);
    while (count) {
        const Entry item = stack[--count];
        const int32_t n = item.n;
        const Addr items = item.items, nodes = item.nodes, matrices = item.matrices;
        for (int32_t k = 0; k < n; k++) {
            const Addr node = nodes + 32u * (uint32_t)k;
            Vec lo, hi;
            nodeBox(node, matrices, &lo, &hi);
            if (!allGreaterXYZ(hi, qlo) || !allGreaterXYZ(qhi, lo)) continue;
            const int8_t kind = (int8_t)load8(node + 0xC);
            if (kind == 0 || kind == 2) {
                if (!(0x400 > count)) continue;
                const Addr x = load32(node + 0x1C);
                if (kind == 0) {
                    stack[count++] = Entry{(int32_t)(load32(node + 0xC) & 0xFFFFu), x, matrices, items};
                } else {
                    const Addr models = x + 0x10;
                    stack[count++] = Entry{(int32_t)load32(x + 0xC), models + ((load32(x + 8) & 0xFFFFu) << 7), models, load32(x + 4)};
                }
            } else if (kind == 1) {
                const Addr thing = items + (load32(node + 0x1C) << 5);
                if (!load32(thing + 4)) continue;
                if (kindFilter) {                                              /* 0x7ACC8, the filter of nearly every call: the thing's three kind bits */
                    if (!(load32(load32(thing) + 0x3C) & 0x38u)) continue;
                } else if (filterFn) {
                    c->gpr[3] = load32(filter + 4);
                    c->gpr[4] = thing;
                    call(c, Method{load32(filterFn), load32(filterFn + 4)}, 0x0029A618);
                    const uint8_t ok = (uint8_t)c->gpr[3];
                    s_filterCalls++;
                    uint32_t slot = 0;
                    while (slot < s_filterFnCount && s_filterFns[slot] != filterFn) slot++;
                    if (slot == s_filterFnCount && slot < 8) { s_filterFns[slot] = filterFn; s_filterFnCount++; }
                    if (slot < 8) s_filterFnCalls[slot]++;
                    if (!ok) continue;
                }
                if (found < most) {
                    if (foundItems) foundItems[found] = thing; else store32(out + 4u * (uint32_t)found, thing);
                    found++;
                }
            }
        }
    }
    returnInt(c, found);
}
void boxes_in_tree(ppu_context* c) { boxesWalk(c, 0); }

/* PS3_PC_MAIN1_CHECK / PS3_PC_S4B_CHECK for 0029A1E0 (its output array is not at an argument register, and it calls the
 * game): this version runs first, into a host array (it writes no guest word but what its filter writes), then the game's
 * on the same input, whose results stay. The filter (all the calls on the routes have one) is called by both walks, so a
 * filter that is not a pure question shows up as a difference: the check counts the items and the order they came in. */
struct BoxesInTreeCheck { uint64_t calls, compared, wrong, shown, items; };
static BoxesInTreeCheck s_boxesCheck;
void boxes_in_tree_check(ppu_context* c, ppu_hook_body body)
{
    BoxesInTreeCheck& k = s_boxesCheck;
    k.calls++;
    const int32_t most = (int32_t)c->gpr[10];
    const Addr out = load32((Addr)c->gpr[1] + 0x74);
    if (most > 1024 || most < 0) { runBody(c, body); return; }
    const ppu_context entry = *c;
    uint32_t pc[1024];
    boxesWalk(c, pc);
    const int32_t pcFound = (int32_t)c->gpr[3];
    *c = entry;
    runBody(c, body);
    const int32_t gameFound = (int32_t)c->gpr[3];
    k.compared++;
    k.items += gameFound > 0 ? (uint64_t)gameFound : 0;
    bool same = pcFound == gameFound;
    for (int32_t i = 0; same && i < gameFound && i < most; i++) same = load32(out + 4u * (uint32_t)i) == pc[i];
    if (same) return;
    k.wrong++;
    if (k.shown++ < 8)
        fprintf(stderr, "[main1-check] boxes_in_tree(%08X) from %08X: game found %d, pc %d (or other items)\n", (uint32_t)entry.gpr[3], (uint32_t)entry.lr, gameFound, pcFound);
}
void boxes_in_tree_check_report()
{
    const BoxesInTreeCheck& k = s_boxesCheck;
    fprintf(stderr, "[main1-check] boxes_in_tree: %llu calls, %llu compared (%llu items found, %llu filter calls by %u filter functions), %llu not the same\n", (unsigned long long)k.calls,
            (unsigned long long)k.compared, (unsigned long long)k.items, (unsigned long long)s_filterCalls, s_filterFnCount, (unsigned long long)k.wrong);
    for (uint32_t i = 0; i < s_filterFnCount && i < 8; i++) fprintf(stderr, "[main1-check] boxes_in_tree: filter function %08X called %llu times\n", (uint32_t)s_filterFns[i], (unsigned long long)s_filterFnCalls[i]);
}

}   /* namespace game */
