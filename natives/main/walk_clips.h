/* Which clips of a blended animation play how much for a wanted movement (0x2498C, 0x2521C), as PC code: walk_clips.cpp.
 *
 * A blend has up to 32 clips and rows of them for rising speeds. A row (80 bytes) names 11 clips by direction: 0 the middle,
 * 1/2 more/less of y (a lean), 3/4 unused by both, 5 more of x (6, 7: the same for y >= 0 and y < 0 when there is no 5), 8 less of x
 * (9, 10 likewise). */
#pragma once
#include "math3d.h"

namespace game {

enum { kDirections = 11, kMostBlendClips = 32 };

/* 0x223E4C: the share of each direction for a lean (x, y) */
PC_INLINE void leanShares(const int32_t* clips, float x, float y, float* share)
{
    for (int k = 0; k < kDirections; k++) share[k] = 0.0f;
    const auto over0 = [](float v) { return v > 0.0f ? v : 0.0f; };
    share[0] = 1.0f - __builtin_fabsf(y) - __builtin_fabsf(x);
    share[1] = over0(y);
    share[2] = over0(-y);
    share[clips[5] >= 0 ? 5 : y < 0.0f ? 7 : 6] = over0(x);
    share[clips[8] >= 0 ? 8 : y < 0.0f ? 10 : 9] = over0(-x);
}

/* How much of three clips gives the wanted velocity: each clip's step (its velocity's distance from the wanted one times its length) is
 * a corner of a triangle, and the shares are where the origin lies in it (0x24B68 with the 4x4 inverse 0x546E98). share: b, a, middle,
 * together 1. A triangle without area (the PS3 divides by 0 there): the middle clip alone. */
PC_INLINE void triangleShares(Vec middle, Vec a, Vec b, float* shareB, float* shareA, float* shareMiddle)
{
    const Vec toA = sub(a, middle), toB = sub(b, middle), n = cross(toA, toB), from = negate(middle);
    const float area = first(dot3(n, n));
    float sa = 0.0f, sb = 0.0f;
    if (area > 1e-24f && area < 1e30f) {
        sa = first(dot3(cross(from, toB), n)) / area;
        sb = first(dot3(cross(toA, from), n)) / area;
    }
    const float length = _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(sa * sa + sb * sb)));
    if (length > 1.0f) { sa /= length; sb /= length; }           /* faster than the clips can: the nearest they do */
    *shareA = sa;
    *shareB = sb;
    *shareMiddle = 1.0f - sb - sa;
}

/* the blend's weights go toward these at the profile's rates (rise, fall, slope) */
void leanClips(ppu_context* c, Addr blend, Vec profile, Vec lean, float speed);          /* 0x2498C */
void walkClips(ppu_context* c, Addr blend, Vec profile, Vec velocity, float speed);      /* 0x2521C */
/* blend_weights.cpp, 0x1FD5C with the wanted weights as host floats (room for 4 more); false: the game's has to do it, nothing is written */
bool moveBlendWeights(Addr blend, const float* wanted, uint32_t count, Vec profile);
Vec entityScale(Addr clips, Addr entity);                                                /* small_leaves.cpp, 0x1F5C4 */

}   /* namespace game */
