/* The arithmetic of the city's rates (world_traffic.cpp, world_zones.cpp), free of the game's memory: tests/city_rates_test.cpp
 * runs it on its own in under a second. Times are seconds of game time. */
#pragma once
#include <math.h>
#include <stdint.h>

namespace game {

static const float kWorldStep = 1.0f / 30.0f;           /* the PS3's own frame */
static const float kLongestStep = 0.1f;                 /* no step of the traffic job is longer: a hitch is not driven through */

/* a frame length as the clock gives it -> one that can be added up (NaN, negative and infinite: 0) */
static inline float cleanStep(float dt) { return dt > 0.0f ? (dt < kLongestStep ? dt : kLongestStep) : 0.0f; }

/* Something that runs `period` apart. The time left over from one run counts for the next, so the rate holds at any frame rate;
 * at a frame longer than the period it runs every frame. */
struct Rate {
    float since;
    bool due(float dt, float period)
    {
        since += dt;
        if (since + 0.5f * dt < period) return false;
        since -= period;
        if (since > 0.5f * period) since = 0.0f;
        if (since < -0.5f * period) since = -0.5f * period;
        return true;
    }
    void ranNow() { since = 0.0f; }
};

/* The road's cars are moved by one job for all of them. It runs at the world rate and gives each car the place it drives to
 * in the step it was given; the frames until the next run show the way there. No time is lost: what a step's frames did not
 * show yet is part of the next step.
 *   frame():  once per drawn frame, first       step():   the job runs now -> the time it has to move the cars by
 *   shown():  after the job, once per frame -> how much of the step's way has been driven, 0..1 */
struct Drive {
    float owed, step, left, dt;
    void reset() { owed = step = left = dt = 0.0f; }
    void frame(float d) { dt = d; owed += d; }
    float beginStep()
    {
        if (!(owed > 0.0f)) owed = 0.0f;
        if (owed > kLongestStep) owed = kLongestStep;
        step = left = owed;
        return step;
    }
    float shown()
    {
        const float d = dt < left ? dt : left;
        left -= d;
        owed -= d;
        if (left < 1e-5f) { owed -= left; left = 0.0f; }
        if (owed < 0.0f) owed = 0.0f;
        return step > 1e-5f ? 1.0f - left / step : 1.0f;
    }
};

/* an angle in -pi..pi (the game's 0x4F41C8); not finite: 0 */
static inline float wrapAngle(float a)
{
    const float pi = 3.14159274f, turn = 6.28318548f;
    if (a <= pi && a >= -pi) return a;
    if (!(a < 1.0e7f && a > -1.0e7f)) return 0.0f;
    float t = (a + pi) * (1.0f / turn);
    t -= (float)(int)t;
    if (t < 0.0f) t += 1.0f;
    return t * turn - pi;
}

/* sine and cosine (the polynomials of trig.h; the module has no sinf of its own); not finite or huge: those of 0 */
static inline void sineCosine(float a, float* sine, float* cosine)
{
    if (!(a < 1.0e5f && a > -1.0e5f)) a = 0.0f;
    const float turns = a * 0.636619747f;
    const int quarter = (int)(turns + (turns < 0.0f ? -0.5f : 0.5f));
    const float r = (a - (float)quarter * 1.57079625f) - (float)quarter * 7.54979013e-8f, r2 = r * r;
    const float c = ((-0.00136022491f * r2 + 0.0416566953f) * r2 - 0.499999017f) * r2 + 1.0f;
    const float s = ((-0.000195072702f * r2 + 0.00833207555f) * r2 - 0.166666523f) * (r2 * r) + r;
    const float sn = quarter & 1 ? c : s, cs = quarter & 1 ? s : c;
    *sine = quarter & 2 ? -sn : sn;
    *cosine = (quarter + 1) & 2 ? -cs : cs;
}

/* a wheel's rotation: the steering about z, then the spin about y -> x, y, z, w */
static inline void wheelRotation(float steer, float spin, float q[4])
{
    float s1, c1, s2, c2;
    sineCosine(steer * 0.5f, &s1, &c1);
    sineCosine(spin * 0.5f, &s2, &c2);
    q[0] = -s1 * s2; q[1] = c1 * s2; q[2] = s1 * c2; q[3] = c1 * c2;
}

/* A rotation q = Rz Ry Rx: the same with another angle about x. The game takes it apart into three angles and builds it anew
 * (0x547368, 0x548068); turning by the difference about x is the same rotation. Not a unit quaternion or not finite: false. */
static inline bool setRoll(const float q[4], float roll, float out[4])
{
    const float n = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
    if (!(n > 0.25f && n < 4.0f) || !(roll < 100.0f && roll > -100.0f)) return false;
    /* the present angle as its half's sine and cosine, from its sine and cosine */
    const float y = 2.0f * (q[1] * q[2] + q[3] * q[0]), x = n - 2.0f * (q[0] * q[0] + q[1] * q[1]), len = sqrtf(x * x + y * y);
    float hs = 0.0f, hc = 1.0f;
    if (len > 1e-6f) {
        const float cs = x / len < -1.0f ? -1.0f : x / len > 1.0f ? 1.0f : x / len;
        hc = sqrtf(0.5f * (1.0f + cs));
        hs = sqrtf(0.5f * (1.0f - cs));
        if (y < 0.0f) hs = -hs;
    }
    float rs, rc;
    sineCosine(0.5f * roll, &rs, &rc);
    const float s = rs * hc - rc * hs, c = rc * hc + rs * hs, k = 1.0f / sqrtf(n);
    out[0] = (q[0] * c + q[3] * s) * k;
    out[1] = (q[1] * c + q[2] * s) * k;
    out[2] = (q[2] * c - q[1] * s) * k;
    out[3] = (q[3] * c - q[0] * s) * k;
    return true;
}

}   /* namespace game */
