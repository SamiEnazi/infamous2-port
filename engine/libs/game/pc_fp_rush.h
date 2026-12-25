/* pc_fp_rush.h -- first person: the feel of speed. One number says how fast he goes, and everything that shows it asks for that number: the
 * view that opens a little, the air at his arms and his ears, the softness of what goes by close, the lean into a turn.
 *
 *   What counts is what carries him: through the air, on the thrusters, along a wire. On his feet he has no speed to show, however fast he
 *   runs; a jump is over before it is felt.
 *   It comes slowly and goes faster, so that nobody sees it come. The thunder drop alone comes at once, and is gone with the strike.
 *   Taken from the way of the eye itself, so a wall that stops him stops it.
 * No part of the game and none of the port is needed to run this file (the test and the previews do). */
#ifndef PC_FP_RUSH_H
#define PC_FP_RUSH_H
#include <math.h>
enum { FPR_NONE, FPR_AIR, FPR_HOVER, FPR_WIRE, FPR_DROP, FPR_STRUCK };
#define FPR_MOST 1.3f                    /* the drop's; 1 = all of it everywhere else */
#define FPR_LEAN 0.026f                  /* the most he leans into a turn, radians (1.5 degrees) */
typedef struct {
    float go[3];                         /* the eye's way, cm/s */
    float fast;                          /* 0 .. FPR_MOST */
    float lean, leanv, turns, head;      /* radians, to the left; the turn of his way, radians/s; where he went at the last picture */
    float t;                             /* s, for what trembles */
    float was[3]; int had, headed;
} fpr;
static inline float fpr_clamp(float v, float a, float b) { return v > a ? v < b ? v : b : a; }      /* (not a number: a) */
static inline float fpr_speed(const fpr* r) { return sqrtf(r->go[0] * r->go[0] + r->go[1] * r->go[1] + r->go[2] * r->go[2]); }
static inline float fpr_wants(int way, float v)      /* cm/s: a run 620, a jump up to 800, a glide 600 .. 1350 (2000 with the cheat), a wire 1100, a long fall 1500, the drop 2400 */
{
    static const float k[6][2] = { { 0, 0 }, { 750, 1900 }, { 250, 1900 }, { 450, 1700 }, { 300, 1700 }, { 0, 0 } };
    if (way <= FPR_NONE || way >= FPR_STRUCK) return 0.0f;
    return fpr_clamp((v - k[way][0]) / (k[way][1] - k[way][0]), 0.0f, 1.0f) * (way == FPR_DROP ? FPR_MOST : 1.0f);
}
static inline void fpr_stop(fpr* r) { const float t = r->t; const fpr none = { { 0, 0, 0 }, 0, 0, 0, 0, 0, 0, { 0, 0, 0 }, 0, 0 }; *r = none; r->t = t; }
/* the eye is somewhere else at once (a scene, a jump of the camera) */
static inline void fpr_cut(fpr* r) { r->had = r->headed = 0; }
static inline void fpr_step(fpr* r, const float eye[3], int way, int aims, float dt)
{
    if (!(dt > 1e-4f) || !(dt < 1.0f)) return;       /* the world stands still */
    float d[3], l = 0;
    for (int k = 0; k < 3; k++) { d[k] = (eye[k] - r->was[k]) / dt; l += d[k] * d[k]; }
    const int good = r->had && l < 6000.0f * 6000.0f, there = eye[0] - eye[0] == 0.0f && eye[1] - eye[1] == 0.0f && eye[2] - eye[2] == 0.0f;
    const float k_ = 1.0f - expf(-14.0f * dt);
    for (int k = 0; k < 3; k++) { r->go[k] += ((good ? d[k] : 0.0f) - r->go[k]) * k_; if (there) r->was[k] = eye[k]; }
    r->had = there;
    r->t += dt; if (r->t > 600.0f) r->t -= 600.0f;
    const float to = fpr_wants(way, fpr_speed(r)), in = way == FPR_DROP ? 5.0f : 1.2f, out = way == FPR_STRUCK ? 12.0f : way == FPR_NONE ? 3.5f : 2.2f;
    r->fast = fpr_clamp(r->fast + (to - r->fast) * (1.0f - expf(-(to > r->fast ? in : out) * dt)), 0.0f, FPR_MOST);
    if (r->fast < 0.004f && !(to > 0.0f)) r->fast = 0.0f;
    /* into a turn: as much as the turn throws him outwards, never upside down for a turn on the spot */
    const float along = sqrtf(r->go[0] * r->go[0] + r->go[1] * r->go[1]), h = along > 1.0f ? atan2f(r->go[1], r->go[0]) : 0.0f;
    float turn = 0.0f;
    if (along > 400.0f) { if (r->headed) { turn = h - r->head; if (turn > 3.14159265f) turn -= 6.28318531f; else if (turn < -3.14159265f) turn += 6.28318531f; turn = fpr_clamp(turn / dt, -4.0f, 4.0f); } r->head = h; r->headed = 1; }
    else r->headed = 0;
    r->turns += (turn - r->turns) * (1.0f - expf(-6.0f * dt));
    const float goal = aims || way == FPR_DROP || way == FPR_STRUCK ? 0.0f : fpr_clamp(r->turns * along / 2600.0f, -1.0f, 1.0f) * FPR_LEAN * fpr_clamp(1.7f * r->fast, 0.0f, 1.0f);
    {   /* a spring without a swing, 0.8 a second: exact for any length of step */
        const float w = 5.0f, e = expf(-w * dt), x = r->lean - goal, b = r->leanv + w * x;
        r->lean = fpr_clamp(goal + (x + b * dt) * e, -FPR_LEAN, FPR_LEAN); r->leanv = fpr_clamp((r->leanv - w * b * dt) * e, -1.0f, 1.0f);
    }
}
/* what the air does to the head, radians: so little that it is felt, not seen (a pixel or two) */
static inline void fpr_shiver(const fpr* r, float o[2])
{
    const float a = 0.0011f * r->fast * r->fast, t = r->t;
    o[0] = a * (0.6f * sinf(47.0f * t) + 0.4f * sinf(78.3f * t + 1.3f)); o[1] = a * (0.6f * sinf(53.7f * t + 0.6f) + 0.4f * sinf(88.1f * t));
}
/* and to a hand (i = 0 left, 1 right): turned by so much, pushed back and out by so many cm, and each finger bent by so much (of 100) */
typedef struct { float turn[2], back, out, finger[4]; } fpr_wind;
static inline void fpr_hand(const fpr* r, int i, float much, fpr_wind* o)
{
    const float f = fpr_clamp(r->fast * much, 0.0f, FPR_MOST), t = r->t, p = i ? 1.9f : 0.0f, gust = 0.75f + 0.25f * sinf(2.3f * t + 1.7f * p) * sinf(3.7f * t + p);
    const float a = 0.0052f * f * gust;
    o->turn[0] = a * (0.6f * sinf(41.0f * t + p) + 0.4f * sinf(67.0f * t + 2.0f * p)); o->turn[1] = a * (0.6f * sinf(46.3f * t + 2.0f + p) + 0.4f * sinf(73.0f * t + p));
    /* and slowly, as he keeps his balance in it: one arm rises while the other gives way */
    o->turn[0] += 0.011f * f * sinf(1.9f * t + 2.2f * p); o->turn[1] += 0.014f * f * sinf(1.43f * t + 2.9f * p + 0.5f);
    o->back = 2.4f * f * (0.8f + 0.2f * gust); o->out = 1.1f * f;
    for (int k = 0; k < 4; k++) o->finger[k] = -5.0f * f + 3.4f * f * gust * sinf((38.0f + 5.0f * (float)k) * t + 1.3f * (float)k + p);
}
#endif
