/* The arithmetic of aim_reticle.cpp, without the game (host test: tools/host/aim_reticle_host.cpp). */
#pragma once

namespace game {
namespace reticle {

/* how much of a PS3 frame (1/30 s) this one is, at most all of it; a time that is none (NaN, negative): the game's own step */
static inline float shareOfStep(float dt)
{
    if (!(dt >= 0.0f)) return 1.0f;
    const float s = dt * 30.0f;
    return s < 1.0f ? s : 1.0f;
}
/* one axis: from where it was, that share of the way to where the game put it. Both are inside the game's bounds, so this is too */
static inline float along(float was, float put, float share)
{
    const float p = was + (put - was) * share;
    return __builtin_isfinite(p) ? p : put;
}

}   /* namespace reticle */
}   /* namespace game */
