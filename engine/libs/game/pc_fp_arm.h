/* pc_fp_arm.h -- first person: one arm of the picture's own pose is brought to a place in front of the eye (pc_fp.c). No game memory here:
 * tests/test_pc_fp_arm.c runs it on the host.
 *
 * The pose is a list of 3x4 matrices (rows, the place in column 3, in the world), one a joint, made for vertices of the bind pose. An arm is
 * three stiff parts, each a rigid motion in the world put in front of what the game made: the upper arm turns about the shoulder, the
 * forearm about the elbow, the hand about the wrist. So nothing has to be known of the bind pose, fingers and sleeves go along, and with a
 * weight of 0 the pose is the game's own, bit for bit. */
#ifndef PC_FP_ARM_H
#define PC_FP_ARM_H
#include <math.h>
#include <stdint.h>
#include <string.h>

typedef struct { float r[9]; } fpa_rot;                  /* rows */
static inline float fpa_dot(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static inline void fpa_cross(float o[3], const float a[3], const float b[3])
{
    const float x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0];
    o[0] = x; o[1] = y; o[2] = z;
}
static inline float fpa_unit(float v[3])                 /* its length before; too short: left alone, 0 */
{
    const float l = sqrtf(fpa_dot(v, v));
    if (!(l > 1e-4f) || !(l < 1e6f)) return 0.0f;
    for (int k = 0; k < 3; k++) v[k] /= l;
    return l;
}
static inline void fpa_turn(float o[3], const fpa_rot* m, const float v[3])
{
    const float a[3] = { v[0], v[1], v[2] };
    for (int k = 0; k < 3; k++) o[k] = m->r[3 * k] * a[0] + m->r[3 * k + 1] * a[1] + m->r[3 * k + 2] * a[2];
}
static inline fpa_rot fpa_mul(const fpa_rot* a, const fpa_rot* b)
{
    fpa_rot o;
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) o.r[3 * i + j] = a->r[3 * i] * b->r[j] + a->r[3 * i + 1] * b->r[3 + j] + a->r[3 * i + 2] * b->r[6 + j];
    return o;
}
/* the turn that takes the frame (u, n) to (v, m): u, v units; n, m units across them */
static inline fpa_rot fpa_frames(const float u[3], const float n[3], const float v[3], const float m[3])
{
    float a[3], b[3];
    fpa_cross(a, u, n); fpa_cross(b, v, m);
    fpa_rot o;
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) o.r[3 * i + j] = v[i] * u[j] + m[i] * n[j] + b[i] * a[j];
    return o;
}
/* part of a turn, by its quaternion */
static inline fpa_rot fpa_part(const fpa_rot* m, float w)
{
    const float* r = m->r;
    float q[4];                                          /* x y z w */
    const float t = r[0] + r[4] + r[8];
    if (t > 0.0f) { const float s = 0.5f / sqrtf(t + 1.0f); q[3] = 0.25f / s; q[0] = (r[7] - r[5]) * s; q[1] = (r[2] - r[6]) * s; q[2] = (r[3] - r[1]) * s; }
    else {
        const int i = r[4] > r[0] ? (r[8] > r[4] ? 2 : 1) : (r[8] > r[0] ? 2 : 0), j = (i + 1) % 3, k = (i + 2) % 3;
        const float d = r[4 * i] - r[4 * j] - r[4 * k] + 1.0f, s = sqrtf(d > 1e-6f ? d : 1e-6f);
        q[i] = 0.5f * s;
        q[3] = (r[3 * k + j] - r[3 * j + k]) * 0.5f / s; q[j] = (r[3 * j + i] + r[3 * i + j]) * 0.5f / s; q[k] = (r[3 * k + i] + r[3 * i + k]) * 0.5f / s;
    }
    if (q[3] < 0.0f) for (int i = 0; i < 4; i++) q[i] = -q[i];
    const float c = q[3] < 1.0f ? q[3] : 1.0f, half = acosf(c), sn = sinf(half);
    const float k = sn > 1e-4f ? sinf(half * w) / sn : w;
    float x = q[0] * k, y = q[1] * k, z = q[2] * k, v = cosf(half * w);
    const float l = 1.0f / sqrtf(x * x + y * y + z * z + v * v); x *= l; y *= l; z *= l; v *= l;
    return (fpa_rot){ { 1 - 2 * (y * y + z * z), 2 * (x * y - z * v), 2 * (x * z + y * v), 2 * (x * y + z * v), 1 - 2 * (x * x + z * z), 2 * (y * z - x * v),
                        2 * (x * z - y * v), 2 * (y * z + x * v), 1 - 2 * (x * x + y * y) } };
}
/* one joint's matrix, turned about `from` and set down at `to` */
static inline void fpa_move(float* m, const fpa_rot* r, const float from[3], const float to[3])
{
    float o[12];
    for (int i = 0; i < 3; i++) {
        for (int c = 0; c < 3; c++) o[4 * i + c] = r->r[3 * i] * m[c] + r->r[3 * i + 1] * m[4 + c] + r->r[3 * i + 2] * m[8 + c];
        o[4 * i + 3] = r->r[3 * i] * (m[3] - from[0]) + r->r[3 * i + 1] * (m[7] - from[1]) + r->r[3 * i + 2] * (m[11] - from[2]) + to[i];
    }
    memcpy(m, o, sizeof o);
}

typedef struct fpa_arm {
    float shoulder[3], elbow[3], wrist[3];               /* where the pose has them */
    float goal[3];                                       /* where the wrist should be */
    float pole[3];                                       /* which way the elbow points, about */
    float weight;                                        /* 0 the game's pose .. 1 there */
    int   hand;                                          /* 1: the hand also turns, by `turn` (in the world, on top of the pose's own) */
    fpa_rot turn;
    float twist, bend;                                   /* (pc_fp_hands.h, out) the hand against the forearm, radians */
} fpa_arm;
typedef struct fpa_moves { fpa_rot upper, fore, hand; float elbow[3], wrist[3]; } fpa_moves;

/* 0 = left as it is (weight 0, or places no arm has) */
static inline int fpa_solve(const fpa_arm* a, fpa_moves* o)
{
    const float w = a->weight < 1.0f ? a->weight : 1.0f;
    if (!(w > 0.001f)) return 0;
    float u1[3], u2[3], d[3], to[3];
    for (int k = 0; k < 3; k++) { u1[k] = a->elbow[k] - a->shoulder[k]; u2[k] = a->wrist[k] - a->elbow[k]; to[k] = a->wrist[k] + (a->goal[k] - a->wrist[k]) * w; d[k] = to[k] - a->shoulder[k]; }
    const float l1 = fpa_unit(u1), l2 = fpa_unit(u2);
    if (!(l1 > 5.0f) || !(l2 > 5.0f) || !(l1 < 100.0f) || !(l2 < 100.0f)) return 0;
    float l = fpa_unit(d);
    if (!(l > 0.0f)) return 0;
    /* never quite straight, never folded flat */
    const float most = 0.985f * (l1 + l2), least = fabsf(l1 - l2) + 0.25f * (l1 < l2 ? l1 : l2);
    float was[3]; for (int k = 0; k < 3; k++) was[k] = a->wrist[k] - a->shoulder[k];
    const float l_was = fpa_unit(was);
    const float hi = l_was > most ? l_was + (most - l_was) * w : most;       /* (his own arm may be straighter than that) */
    const float lo = l_was < least ? l_was + (least - l_was) * w : least;
    if (l > hi) l = hi; else if (l < lo) l = lo;
    /* the elbow's side: from where it is to where it should be */
    float side[3], want[3];
    const float along = fpa_dot(u1, was);
    for (int k = 0; k < 3; k++) side[k] = u1[k] - was[k] * along;
    const float bent = l_was > 0.0f ? fpa_unit(side) : 0.0f;
    memcpy(want, a->pole, sizeof want);
    if (!(fpa_unit(want) > 0.0f)) return 0;
    if (!(bent > 0.0f)) memcpy(side, want, sizeof side);
    for (int k = 0; k < 3; k++) side[k] += (want[k] - side[k]) * w;
    const float s = fpa_dot(side, d);
    for (int k = 0; k < 3; k++) side[k] -= d[k] * s;
    if (!(fpa_unit(side) > 0.02f)) {                     /* it points along the arm: any way across it */
        const float any[3] = { 0.0f, 0.0f, -1.0f }; const float q = fpa_dot(any, d);
        for (int k = 0; k < 3; k++) side[k] = any[k] - d[k] * q;
        if (!(fpa_unit(side) > 0.02f)) return 0;
    }
    float c = (l1 * l1 + l * l - l2 * l2) / (2.0f * l1 * l);
    c = c < -1.0f ? -1.0f : c > 1.0f ? 1.0f : c;
    const float h = sqrtf(1.0f - c * c);
    float v1[3], v2[3];
    for (int k = 0; k < 3; k++) { v1[k] = d[k] * c + side[k] * h; o->elbow[k] = a->shoulder[k] + v1[k] * l1; o->wrist[k] = a->shoulder[k] + d[k] * l; v2[k] = o->wrist[k] - o->elbow[k]; }
    if (!(fpa_unit(v1) > 0.0f) || !(fpa_unit(v2) > 0.0f)) return 0;
    /* across both parts: the hinge of the elbow, before and after */
    float n0[3], n1[3];
    fpa_cross(n1, v1, v2);
    if (!(fpa_unit(n1) > 0.02f)) { fpa_cross(n1, side, d); if (!(fpa_unit(n1) > 0.0f)) return 0; }
    fpa_cross(n0, u1, u2);
    if (!(fpa_unit(n0) > 0.02f)) {                       /* his arm is straight: the hinge that turns least */
        const float q = fpa_dot(n1, u1);
        for (int k = 0; k < 3; k++) n0[k] = n1[k] - u1[k] * q;
        if (!(fpa_unit(n0) > 0.02f)) return 0;
    }
    float m0[3], m1[3];                                  /* the same across the forearm */
    { const float q = fpa_dot(n0, u2), p = fpa_dot(n1, v2); for (int k = 0; k < 3; k++) { m0[k] = n0[k] - u2[k] * q; m1[k] = n1[k] - v2[k] * p; } }
    if (!(fpa_unit(m0) > 0.0f) || !(fpa_unit(m1) > 0.0f)) return 0;
    o->upper = fpa_frames(u1, n0, v1, n1);
    o->fore = fpa_frames(u2, m0, v2, m1);
    o->hand = o->fore;
    if (a->hand) {                                       /* from what the forearm gives it to what is asked */
        fpa_rot back, d_; for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) back.r[3 * i + j] = o->fore.r[3 * j + i];
        d_ = fpa_mul(&a->turn, &back); d_ = fpa_part(&d_, w);
        o->hand = fpa_mul(&d_, &o->fore);
    }
    for (int i = 0; i < 9; i++) if (!(fabsf(o->upper.r[i]) < 1.01f) || !(fabsf(o->fore.r[i]) < 1.01f) || !(fabsf(o->hand.r[i]) < 1.01f)) return 0;
    return 1;
}
/* which part of the arm a joint belongs to: 0 none, 1 upper arm, 2 forearm, 3 hand */
static inline void fpa_apply(float* m, int part, const fpa_arm* a, const fpa_moves* o)
{
    if (part == 1) fpa_move(m, &o->upper, a->shoulder, a->shoulder);
    else if (part == 2) fpa_move(m, &o->fore, a->elbow, o->elbow);
    else if (part == 3) fpa_move(m, &o->hand, a->wrist, o->wrist);
}
#endif
