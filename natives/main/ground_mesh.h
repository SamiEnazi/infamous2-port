/* A ground mesh of the game and what can be asked of it, as inline PC code (track C1b). Shared by ground_query.cpp (the
 * nav layers) and space_world.cpp (the world's ground).
 *
 * A mesh: +0x14 its description; +0xB0 its matrix; +0x108 its own 2D line tree; +0x130 / +0x140 its box, min / max, on
 * the hex axes (0.866x + 0.5y, 0.866x - 0.5y, y, z). The description: +0x90 the vertices (12 bytes), +0x98 a u16 per leaf
 * of the tree: where its polygon starts among the corners (the next one's start = its end), +0xA0 the corners (4 bytes, the
 * vertex' number in the first two), +0xC0 a byte: not world ground, +0xD0 not 0: its tree is in world space, +0xD4 the layers' bits.
 *
 * The arithmetic is the game's where a choice hangs on it (the point on the hex axes, the box test, the tree's sides);
 * the rest agrees to the last digits. A number that is not finite gives "no ground" here, never a NaN. */
#pragma once
#include "math3d.h"

namespace game {
namespace ground {

const Addr kWorldAt = 0x009A61D4;         /* -> the world; its ground: +0x21C the records of all meshes, +0x220 their count,
                                             +0x22C the first record of each region (8 bytes a region) */
const Addr kPool = 0x00A78550;            /* the meshes' record pool ([0x9A87A8]); a record: +4 the mesh, 0 = gone */

/* ---- the vector unit's numbers ---- */
PC_INLINE Vec flushTiny(Vec v)                         /* a denormal counts as 0 (its sign kept); NaN stays */
{
    const Vec tiny = _mm_cmplt_ps(absolute(v), splat(1.17549435e-38f));
    return _mm_andnot_ps(_mm_and_ps(tiny, _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF))), v);
}
PC_INLINE Vec nj(Vec v, bool on) { return on ? flushTiny(v) : v; }
PC_INLINE float fusedMulAdd(float a, float b, float c)
{
#if defined(__FMA__)
    return _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(c)));
#else
    return (float)((double)a * (double)b + (double)c);  /* the product is exact in double */
#endif
}
/* a * b + c in four lanes, rounded once as the vector unit does, with or without FMA3: an upright triangle's normal has
 * nothing but its rounding in z, and whether it counts as ground hangs on that */
PC_INLINE Vec fused(Vec a, Vec b, Vec c)
{
#if defined(__FMA__)
    return _mm_fmadd_ps(a, b, c);
#else
    const __m128d lo = _mm_add_pd(_mm_mul_pd(_mm_cvtps_pd(a), _mm_cvtps_pd(b)), _mm_cvtps_pd(c));
    const __m128d hi = _mm_add_pd(_mm_mul_pd(_mm_cvtps_pd(_mm_movehl_ps(a, a)), _mm_cvtps_pd(_mm_movehl_ps(b, b))), _mm_cvtps_pd(_mm_movehl_ps(c, c)));
    return _mm_movelh_ps(_mm_cvtpd_ps(lo), _mm_cvtpd_ps(hi));
#endif
}
PC_INLINE bool allGE(Vec a, Vec b) { return _mm_movemask_ps(_mm_cmpge_ps(a, b)) == 15; }   /* ordered: NaN = no */
PC_INLINE bool finite(Vec v) { return _mm_movemask_ps(_mm_cmplt_ps(absolute(v), splat(__builtin_inff()))) == 15; }

/* 0x4D8F60's walk (small_leaves.cpp leafOfPoint): the leaf of the 2D line tree at node for the point x, y within r */
static inline int32_t leafOfPoint(Addr node, float r, float x, float y)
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
        } else {
            if (below >= 0) below = leafOfPoint(node + ((uint32_t)below << 4), r, x, y);
            if (above >= 0) above = leafOfPoint(node + ((uint32_t)above << 4), r, x, y);
            return (uint32_t)below <= (uint32_t)above ? below : above;
        }
    }
}
/* 0x4E84D4's lookup (runtime_leaves.cpp heap_ptr_to_index_fast): (pool, handle) -> the record, 0 outside */
PC_INLINE Addr recordOf(Addr pool, uint32_t handle)
{
    const int32_t d = (int32_t)(handle - load32(pool + 0x34));
    const int32_t blocks = (int32_t)load32(pool + 0x28);
    if (d < 0 || blocks == 0) return 0;
    const int32_t first = (int32_t)load32(pool + 4);
    const int32_t rest = d - first;
    const Addr table = load32(pool + 0x24);
    if (rest < 0) return (uint32_t)d * load32(pool + 0x18) + load32(table);
    const int32_t per = (int32_t)load32(pool + 0xC);
    const int32_t q = (per == 0 || (rest == INT32_MIN && per == -1)) ? 0 : rest / per;
    const int32_t at = q + (first != 0);
    return at < blocks ? ((uint32_t)rest - (uint32_t)q * (uint32_t)per) * load32(pool + 0x18) + load32(table + 4u * (uint32_t)at) : 0;
}

/* a point on the boxes' axes: (0.866x + 0.5y, 0.866x - 0.5y, 0x + y, z), each lane two fused multiply-adds */
PC_INLINE Vec onHexAxes(Vec p, float hex, bool njOn)
{
    const Vec in = nj(p, njOn);
    const float x = first(in), y = first(lane<1>(in));
    const Vec t = nj(_mm_setr_ps(fusedMulAdd(0.5f, y, 0.0f), fusedMulAdd(-0.5f, y, 0.0f), fusedMulAdd(1.0f, y, 0.0f), 0.0f), njOn);
    float tl[4];
    _mm_storeu_ps(tl, t);
    const Vec h = nj(_mm_setr_ps(fusedMulAdd(hex, x, tl[0]), fusedMulAdd(hex, x, tl[1]), fusedMulAdd(0.0f, x, tl[2]), 0.0f), njOn);
    return nj(_mm_blend_ps(h, lane<2>(p), 8), njOn);
}
/* a mesh's box in the test's form */
PC_INLINE void boxOf(Addr mesh, bool njOn, Vec* lo, Vec* hi)
{
    *lo = nj(loadVec(mesh + 0x130), njOn);
    *hi = nj(loadVec(mesh + 0x140), njOn);
}
PC_INLINE bool boxHolds(Addr mesh, Vec at, bool njOn)
{
    Vec lo, hi;
    boxOf(mesh, njOn, &lo, &hi);
    return allGE(at, lo) && allGE(hi, at);
}

/* 0x287B5C the polygon of the mesh over / under the world point p -> the address of its first corner's number, 0 = none.
 * (A leaf is a negative 16-bit number, its low 15 bits the polygon.) */
static inline Addr polygonAt(Addr mesh, Vec p)
{
    const Addr description = load32(mesh + 0x14);
    const Vec q = load32(description + 0xD0) ? p : rotate(inverseAxes(loadMat4(mesh + 0xB0)), sub(p, loadVec(mesh + 0xE0)));
    if (!finite(_mm_movelh_ps(q, q))) return 0;                              /* (x and y: a matrix without an inverse) */
    const int32_t leaf = leafOfPoint(load32(load32(mesh + 0x108)), 1.0f, first(q), first(lane<1>(q)));
    if (leaf == -1) return 0;
    return load32(description + 0x98) + (((uint32_t)leaf << 1) & 0xFFFEu);
}

PC_INLINE uint32_t index16(Addr a) { return (uint32_t)load8(a) << 8 | load8(a + 1); }
PC_INLINE Vec corner(Addr description, const Mat4& m, uint32_t k)
{
    const Addr v = load32(description + 0x90) + 12u * index16(load32(description + 0xA0) + 4u * k);
    return add(fused(m.z, splat(loadFloat(v + 8)), fused(m.y, splat(loadFloat(v + 4)), mul(m.x, splat(loadFloat(v))))), m.pos);
}
/* 0x2881C4 the height of the mesh's polygon at p.x, p.y: the plane of the fan's first triangle that is no sliver (0x4E50DC:
 * the edges' product at least 0.1, the corner's sine at least 0.0001). No such triangle: p's own height, as in the game.
 * false: the polygon is upright or not finite there (the game's NaN, that no comparison takes). */
static inline bool heightAt(Addr mesh, Addr polygon, Vec p, float* z)
{
    const uint32_t from = index16(polygon), last = index16(polygon + 2) - 1u;
    const Addr description = load32(mesh + 0x14);
    *z = first(lane<2>(p));
    if ((int32_t)from >= (int32_t)last) return finite(p);
    const Mat4 m = loadMat4(mesh + 0xB0);
    const Vec a = corner(description, m, from);
    Vec b = corner(description, m, from + 1);
    for (uint32_t k = from + 1; (int32_t)k < (int32_t)last; k++) {
        const Vec c3 = corner(description, m, k + 1);
        const Vec e1 = sub(b, a), e2 = sub(c3, a), n = yzx(fused(negate(yzx(e1)), e2, mul(e1, yzx(e2))));
        const float l1 = first(dot3(e1, e1)), l2 = first(dot3(e2, e2)), ln = first(dot3(n, n));
        const float product = __builtin_sqrtf(l1) * __builtin_sqrtf(l2), length = __builtin_sqrtf(ln);
        b = c3;
        if (!(product >= 0.100000001f) || !(length >= product * 9.99999975e-05f)) continue;
        const float nz = first(lane<2>(n));
        const float dz = first(dot3(n, sub(a, p)));                          /* (n not made a unit: it divides out) */
        const float up = __builtin_fabsf(nz) > 0.0f ? dz / nz : __builtin_inff();
        *z += up;
        return __builtin_isfinite(*z) && finite(p);
    }
    return finite(p);
}

}   /* namespace ground */
}   /* namespace game */
