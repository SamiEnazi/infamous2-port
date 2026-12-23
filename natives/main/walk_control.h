/* Row 86 PS3_PC_WALKCONTROL: what a character's controller makes of its wish (walk_control.cpp). */
#pragma once
#include "math3d.h"

namespace game {

/* 0x1DF860 with everything it runs every frame; false: nothing done, the game's has to do it */
bool finishWalk(ppu_context* c, Addr controller);
void s4a_walk_report();
void setFacing(ppu_context* c, Addr body, int32_t how, Vec to);   /* 0x1DAB2C, slot 1: 2 a direction, -1 nothing */
Vec ownVelocity(ppu_context* c, struct Node n);                  /* over the ground it stands on (0x4AB0E8, 0x14850C) */

/* a tuned line y = a + b x + c x^2, kept between two values: {c0, c1, c2} and, 16 bytes on, {least, most} */
struct Curve { float c0, c1, c2, least, most; };
PC_INLINE float at(const Curve& k, float x)
{
    float y = k.c0 + k.c1 * x + k.c2 * x * x;
    if (y > k.most) y = k.most;
    return y > k.least ? y : k.least;                            /* (NaN: the least) */
}
/* how a character leans into a change of its speed (0x4A398, 0x4A108): a damped spring toward the push */
struct LeanTuning { Curve pull, brake, against, faster; };
struct Lean { Vec place, speed; };

/* 0x4A398: the lean it goes for. have, want: velocities; topSpeed, topPush: its fastest, its hardest acceleration; step: seconds */
PC_INLINE Vec leanFor(const LeanTuning& k, Vec have, Vec want, float topSpeed, float topPush, float step, float* paceOut)
{
    const Vec flat = _mm_blend_ps(sub(want, have), zero(), 4 | 8), going = w0(have);
    const float flatHave = _mm_cvtss_f32(_mm_sqrt_ss(dot3(_mm_blend_ps(going, zero(), 4), _mm_blend_ps(going, zero(), 4))));
    float pace = topSpeed > 0.0f ? flatHave / topSpeed : 1.0f;
    if (!(pace < 1.0f)) pace = 1.0f;
    *paceOut = pace;
    const float most = topPush * step;
    if (!(most > 0.0f)) return zero();                           /* (no time: the PS3 divides by 0) */
    Vec push = mul(flat, splat(1.0f / most));
    const float push2 = first(dot3(push, push));
    if (push2 > 1.0f) push = mul(push, splat(1.0f / _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(push2)))));
    const auto unit = [](Vec v) { const Vec l2 = dot3(v, v); return first(l2) > 1e-30f ? mul(v, inverseSqrt(l2)) : zero(); };
    const float along = first(dot3(unit(flat), unit(going)));
    const float slowing = at(k.against, along), moving = at(k.faster, pace);
    return mul(push, splat(slowing > moving ? slowing : moving));
}
/* the lean stays within 1, and a speed outwards ends there */
PC_INLINE void leanWithin(Vec* place, Vec* speed)
{
    const Vec flat = _mm_blend_ps(*place, zero(), 4 | 8);
    const float l2 = first(dot3(flat, flat));
    if (l2 > 1.0f) {
        *place = mul(*place, splat(1.0f / _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(l2)))));
        *speed = sub(*speed, mul(*place, dot3(*speed, *place)));
    }
}
/* the same spring, its step worked out for this frame's length (world_rates_math.h springStep) */
template <class Step> PC_INLINE void leanStepAs(const Step& s, Lean* lean, Vec target)
{
    const Vec off = sub(lean->place, target);
    Vec place = add(target, add(mul(off, splat(s.pp)), mul(lean->speed, splat(s.ps))));
    Vec speed = add(mul(off, splat(s.sp)), mul(lean->speed, splat(s.ss)));
    leanWithin(&place, &speed);
    lean->place = place;
    lean->speed = speed;
}
/* 0x4A108: one step of the spring; the lean stays within 1. A long step goes in parts of 1/30 s: the PS3's sum swings up above ~0.2 s */
PC_INLINE void leanStep(const LeanTuning& k, Lean* lean, Vec target, float pace, float step)
{
    const float pull = at(k.pull, pace), brake = at(k.brake, pace);
    int parts = step > 0.034f ? (int)(step * 30.0f) + 1 : 1;
    if (parts > 8) parts = 8;
    const Vec dt = splat(step / (float)parts);
    for (int i = 0; i < parts; i++) {
        const Vec push = sub(mul(splat(pull), sub(target, lean->place)), mul(splat(brake), lean->speed));
        Vec speed = mulAdd(push, dt, lean->speed);
        Vec place = mulAdd(mul(add(speed, lean->speed), splat(0.5f)), dt, lean->place);
        leanWithin(&place, &speed);
        lean->place = place;
        lean->speed = speed;
    }
}

}   /* namespace game */
