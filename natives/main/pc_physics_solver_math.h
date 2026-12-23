/* What the two contact solvers share (pc_physics_solver.cpp, pc_physics_pile.cpp). */
#pragma once
#include "pc_physics_solver.h"

namespace game {
namespace phys {
namespace {

typedef __m128 V;
static const float kFar = 1.0e4f, kFast = 1.0e5f;           /* bounds on what one solve may do: 100 m, 1 km/s */

inline V splat4(float f) { return _mm_set1_ps(f); }
inline V dot(V a, V b) { return _mm_dp_ps(a, b, 0x7F); }
inline float dotf(V a, V b) { return _mm_cvtss_f32(_mm_dp_ps(a, b, 0x71)); }
inline V crossed(V a, V b)
{
    const V a1 = _mm_shuffle_ps(a, a, _MM_SHUFFLE(3, 0, 2, 1)), b1 = _mm_shuffle_ps(b, b, _MM_SHUFFLE(3, 0, 2, 1));
    const V r = _mm_sub_ps(_mm_mul_ps(a, b1), _mm_mul_ps(a1, b));
    return _mm_shuffle_ps(r, r, _MM_SHUFFLE(3, 0, 2, 1));
}
inline V times3(const V m[3], V v)
{
    return _mm_add_ps(_mm_add_ps(_mm_mul_ps(m[0], _mm_shuffle_ps(v, v, 0x00)), _mm_mul_ps(m[1], _mm_shuffle_ps(v, v, 0x55))),
                      _mm_mul_ps(m[2], _mm_shuffle_ps(v, v, 0xAA)));
}
inline bool good(float f) { return f > -1.0e30f && f < 1.0e30f; }
inline bool good3(V v) { return (_mm_movemask_ps(_mm_cmplt_ps(_mm_andnot_ps(_mm_set1_ps(-0.0f), v), _mm_set1_ps(1.0e30f))) & 7) == 7; }
inline float absf(float f) { return f < 0.0f ? -f : f; }
inline float minf(float a, float b) { return a < b ? a : b; }
inline float maxf(float a, float b) { return a > b ? a : b; }
inline float rootf(float f) { return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(f > 0.0f ? f : 0.0f))); }
/* a direction along the surface of normal n */
inline V anyAlong(V n)
{
    alignas(16) float q[4];
    _mm_store_ps(q, _mm_andnot_ps(splat4(-0.0f), n));
    const V axis = q[0] <= q[1] && q[0] <= q[2] ? _mm_setr_ps(1, 0, 0, 0) : q[1] <= q[2] ? _mm_setr_ps(0, 1, 0, 0) : _mm_setr_ps(0, 0, 1, 0);
    const V along = crossed(n, axis);
    return _mm_mul_ps(along, splat4(1.0f / rootf(dotf(along, along))));
}
/* no NaN, no infinity and no more than this comes out */
inline void bound(SolveResult& r, float mostLinear, float mostAngular)
{
    if (!good3(r.linear) || !good3(r.angular)) { r.linear = r.angular = _mm_setzero_ps(); return; }
    const float a = dotf(r.linear, r.linear), w = dotf(r.angular, r.angular);
    if (a > mostLinear * mostLinear) r.linear = _mm_mul_ps(r.linear, splat4(good(a) ? mostLinear / rootf(a) : 0.0f));
    if (w > mostAngular * mostAngular) r.angular = _mm_mul_ps(r.angular, splat4(good(w) ? mostAngular / rootf(w) : 0.0f));
}

/* The order in which contacts have their way (the lowest first; twice, as a tie is broken by one). The game took the deepest of a priority first.
 * Between the floor and a body of a lower rank that comes down on it that is the body: the floor's was then the contact that could not be
 * kept, its pair let go (0x29AE50), and the thing fell out of the world. What yields here is the body, not the world. */
inline int32_t rankOf(const SolveContact& c)
{
    const int32_t most = 0x1000000, p = c.priority < -most ? -most : c.priority > most ? most : c.priority;
    return 4 * p + (yields(c) ? 2 : 0);
}

/* A correction goes as far as the contacts of this look say, and they say nothing of what lies behind: something 40 cm inside a box that is
 * just above the floor was put 40 cm into the floor for a frame. So what only loose things push goes p.reach at a time, and the rest of the way
 * when it was looked at again. What the world pushes (or a lift, a car) goes as far as it has to. */
inline void withinReach(const Pile& p, SolveResult* out)
{
    if (!(p.reach > 0.0f)) return;
    for (uint32_t o = 0; o < p.bodyCount; o++) {
        SolveResult& r = out[o];
        const float way = rootf(dotf(r.linear, r.linear)), turn = rootf(dotf(r.angular, r.angular));
        if (way + turn * 1.0e3f <= p.reach) continue;      /* (nothing is 10 m from its center: nearly all end here) */
        float arm = 0.0f, most = p.reach;
        for (uint32_t i = 0; i < p.contactCount; i++) {
            const SolveContact& c = p.contacts[i];
            for (int s = 0; s < 2; s++) {
                if (c.body[s] != (int32_t)o) continue;
                const V d = _mm_sub_ps(c.point[s], p.bodies[o].center);
                arm = maxf(arm, dotf(d, d));
                if (!(c.flags & kSolveLoose) && (c.flags & kSolveDeep)) most = maxf(most, 2.0f * absf(c.separation));
            }
        }
        const float goes = way + turn * minf(rootf(arm), 1.0e3f);
        if (goes <= most) continue;
        const float part = most / goes;                    /* (below 1; not a number: it stays where it is) */
        const V q = splat4(part > 0.0f && part < 1.0f ? part : 0.0f);
        r.linear = _mm_mul_ps(r.linear, q); r.angular = _mm_mul_ps(r.angular, q);
    }
}

}   /* namespace */
}   /* namespace phys */
}   /* namespace game */
