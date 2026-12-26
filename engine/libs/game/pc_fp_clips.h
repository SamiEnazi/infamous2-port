/* pc_fp_clips.h -- first person: how his hands move, made for the eye. A clip is a few keys; a key is where both hands are, how they are
 * turned and how the fingers stand, in plain numbers (cm and degrees), written by hand: nothing here comes from the game. Between keys runs
 * a smooth curve. tools/fp_hands/preview.py draws them without the game.
 *
 * One hand, written as if it were the left one (the right is its mirror image):
 *   ahead, out, up     the wrist against the eye
 *   turn, lift, roll   from "fingers ahead, thumb up": fingers outwards, fingers up, palm up (90 = palm to the sky, -90 = to the ground)
 *   elbow              0 = down, 90 = straight out
 *   thumb across, bent; index, middle, ring, little: 0 straight .. 100 closed; fan: degrees between two fingers */
#ifndef PC_FP_CLIPS_H
#define PC_FP_CLIPS_H
#include "pc_fp_hands.h"
#include "pc_fp_sparks.h"
#include <string.h>

typedef struct fpc_side { float ahead, out, up, turn, lift, roll, elbow, across, bent, index, middle, ring, little, fan; } fpc_side;
typedef struct fpc_key { float t; fpc_side l, r; } fpc_key;
/* the current beside it: how much runs over the left and the right hand and under the skin; how hard it is to hold (his hands shake); the ball: its
 * radius, how bright, how wild, on which hand (-1 left, 0 between them, 1 right), cm above that; the single spark: how bright, where (fps_place); what runs from
 * the right hand's first finger into the gun's drum */
typedef struct fpc_glow { float t, left, right, vein, tense, radius, ball, wild, side, hop, bead, run, feed; } fpc_glow;
/* what the gun does in his left hand meanwhile: how far thumb and the three fingers have let go of the grip, how far the first finger is off the trigger
 * (0 .. 1: then they stand as the key says); apart: how far his right hand is from the second handle of a long gun; the gun's turn round that finger (+ = the muzzle goes down) and about its own up (+ = to the left), its drum's; degrees */
typedef struct fpc_hold { float t, loose, index, spin, tilt, drum, apart; } fpc_hold;
typedef struct fpc_event { float t; int kind, hand; float power; } fpc_event;                /* hand: 0 left, 1 right, 2 the ball's place, 3 each of them, 4 the gun's muzzle, 5 its drum */
enum { FPC_N = 15 };                                     /* numbers of a hand once its turn is a quaternion: at 3, q 4, elbow, thumb 2, finger 4, fan */

static inline void fpc_hand(const fpc_side* s, int right, float o[FPC_N])
{
    const float d = 0.01745329252f, a = s->turn * d * 0.5f, b = -s->lift * d * 0.5f, c = -s->roll * d * 0.5f;
    /* about up, then across, then along */
    const float ca = cosf(a), sa = sinf(a), cb = cosf(b), sb = sinf(b), cc = cosf(c), sc = sinf(c);
    const float x = ca * cb * sc - sa * sb * cc, y = ca * sb * cc + sa * cb * sc, z = sa * cb * cc - ca * sb * sc, w = ca * cb * cc + sa * sb * sc;
    const float m = right ? -1.0f : 1.0f;
    o[0] = s->ahead; o[1] = m * s->out; o[2] = s->up;
    o[3] = m * x; o[4] = y; o[5] = m * z; o[6] = w;
    o[7] = s->elbow * d; o[8] = s->across * d; o[9] = s->bent * d;
    o[10] = s->index * 0.01f; o[11] = s->middle * 0.01f; o[12] = s->ring * 0.01f; o[13] = s->little * 0.01f; o[14] = s->fan * d;
}
static inline void fpc_unit4(float q[4]) { const float l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]); if (l > 1e-6f) for (int i = 0; i < 4; i++) q[i] /= l; else { q[0] = q[1] = q[2] = 0; q[3] = 1; } }
/* a clip at a time: both hands, 2 x FPC_N numbers. loop: its last key is its first again */
static inline void fpc_eval(const fpc_key* k, int n, int loop, float t, float out[2 * FPC_N])
{
    const float len = k[n - 1].t;
    if (loop && len > 0.0f) { t = fmodf(t, len); if (t < 0.0f) t += len; }
    if (!(t > 0.0f)) t = 0.0f;
    if (t > len) t = len;
    int i = 0; while (i < n - 2 && t >= k[i + 1].t) i++;
    if (n < 2) { fpc_hand(&k[0].l, 0, out); fpc_hand(&k[0].r, 1, out + FPC_N); return; }
    const int a = i > 0 ? i - 1 : loop ? n - 2 : 0, b = i, c = i + 1, d = i + 2 < n ? i + 2 : loop ? 1 : n - 1;
    const float tb = k[b].t, tc = k[c].t, ta = i > 0 ? k[a].t : loop ? k[a].t - len : tb, td = i + 2 < n ? k[d].t : loop ? k[d].t + len : tc;
    const float h = tc - tb, u = h > 1e-5f ? (t - tb) / h : 1.0f;
    const float u2 = u * u, u3 = u2 * u, h00 = 2 * u3 - 3 * u2 + 1, h10 = u3 - 2 * u2 + u, h01 = 3 * u2 - 2 * u3, h11 = u3 - u2;
    for (int s = 0; s < 2; s++) {
        float p[4][FPC_N];
        const int id[4] = { a, b, c, d };
        for (int j = 0; j < 4; j++) {
            fpc_hand(s ? &k[id[j]].r : &k[id[j]].l, s, p[j]);
            if (j) { float dot = 0; for (int q = 3; q < 7; q++) dot += p[j][q] * p[j - 1][q]; if (dot < 0) for (int q = 3; q < 7; q++) p[j][q] = -p[j][q]; }
        }
        for (int v = 0; v < FPC_N; v++) {
            /* at the turning points of a movement the curve stands, so no key is overshot */
            const float in = tb - ta > 1e-5f ? (p[1][v] - p[0][v]) / (tb - ta) : 0.0f, mid = h > 1e-5f ? (p[2][v] - p[1][v]) / h : 0.0f, on = td - tc > 1e-5f ? (p[3][v] - p[2][v]) / (td - tc) : 0.0f;
            const float mb = in * mid > 0.0f ? 2.0f * in * mid / (in + mid) : 0.0f, mc = mid * on > 0.0f ? 2.0f * mid * on / (mid + on) : 0.0f;
            out[s * FPC_N + v] = h00 * p[1][v] + h10 * h * mb + h01 * p[2][v] + h11 * h * mc;
        }
        fpc_unit4(out + s * FPC_N + 3);
    }
}

static inline fpc_hold fpc_hold_at(const fpc_hold* k, int n, float t)    /* the same curve; before and after it stands */
{
    fpc_hold o; memset(&o, 0, sizeof o); o.t = t;
    if (!k || n < 1) return o;
    if (n < 2 || t <= k[0].t) { o = k[0]; o.t = t; return o; }
    if (t >= k[n - 1].t) { o = k[n - 1]; o.t = t; return o; }
    int i = 0; while (i < n - 2 && t >= k[i + 1].t) i++;
    const float h = k[i + 1].t - k[i].t, u = (t - k[i].t) / h, u2 = u * u, u3 = u2 * u;
    const float *a = &k[i > 0 ? i - 1 : i].t, *b = &k[i].t, *c = &k[i + 1].t, *d = &k[i + 2 < n ? i + 2 : i + 1].t; float* z = &o.t;
    for (int j = 1; j < (int)(sizeof o / sizeof(float)); j++) {
        const float in = b[0] - a[0] > 1e-5f ? (b[j] - a[j]) / (b[0] - a[0]) : 0.0f, mid = (c[j] - b[j]) / h, on = d[0] - c[0] > 1e-5f ? (d[j] - c[j]) / (d[0] - c[0]) : 0.0f;
        const float mb = in * mid > 0.0f ? 2.0f * in * mid / (in + mid) : 0.0f, mc = mid * on > 0.0f ? 2.0f * mid * on / (mid + on) : 0.0f;
        z[j] = (2 * u3 - 3 * u2 + 1) * b[j] + (u3 - 2 * u2 + u) * h * mb + (3 * u2 - 2 * u3) * c[j] + (u3 - u2) * h * mc;
    }
    return o;
}
static inline fpc_glow fpc_glow_at(const fpc_glow* k, int n, float t)
{
    fpc_glow o; memset(&o, 0, sizeof o); o.t = t;
    if (!k || n < 1 || t <= k[0].t || t >= k[n - 1].t) return o;
    int i = 0; while (i < n - 2 && t >= k[i + 1].t) i++;
    const float u = (t - k[i].t) / (k[i + 1].t - k[i].t); const float *x = &k[i].t, *y = &k[i + 1].t; float* z = &o.t;
    for (int j = 1; j < (int)(sizeof o / sizeof(float)); j++) z[j] = x[j] + (y[j] - x[j]) * u;
    return o;
}

/* ---- the clips ---------------------------------------------------------------------------------------------------------------------- */
#define HAND(...) { __VA_ARGS__ }
#include "pc_fp_clips.inc"
#undef HAND
#endif
