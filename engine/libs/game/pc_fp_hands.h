/* pc_fp_hands.h -- first person: his arms as his own eyes see them. The game's clips are made to be seen from behind him; these are made for
 * the eye (tools/fp_hands: every place and turn in them is ours, nothing is taken from the game). A hand is a place, a turn, an elbow and
 * its fingers, all against the eye; this file puts that onto the picture's copy of his joints: the arm by two bones (pc_fp_arm.h), the
 * fingers joint by joint. No game memory here: pc_fp.c and the preview (tools/fp_hands/preview.py) use the same code. */
#ifndef PC_FP_HANDS_H
#define PC_FP_HANDS_H
#include "pc_fp_arm.h"
#include "pc_gun_parts.h"

/* against the eye: x ahead, y left, z up, cm. The hand's own frame: x to the knuckles, z to the index finger's side, y the third: so no turn at
 * all is a hand held out with the thumb up */
typedef struct fph_hand {
    float at[3];                                         /* the wrist */
    float q[4];                                          /* x y z w */
    float elbow;                                         /* radians: 0 = down, on = out to its side */
    float thumb[2];                                      /* across the palm, bent; radians */
    float finger[4];                                     /* index, middle, ring, little: 0 straight .. 1 closed */
    float fan;                                           /* the fingers spread, radians between two */
} fph_hand;                                              /* 15 numbers */
typedef struct fph_pose { fph_hand hand[2]; float eye[3]; float follow; } fph_pose;     /* 0 left, 1 right; the eye's own way; 0 .. 1: how much the hands go with looking up and down */

enum { FPH_JOINTS = 24 };
#ifndef FPH_ACROSS
#define FPH_ACROSS 0.30f
#endif
#define FPH_GIVE 17.0f                                   /* cm */
/* the joints below his left wrist, parents first; the right one's are 31 (the last five: 6) further on. The turn a finger joint takes: thumb 0-2, then
 * four fingers of three; -1 = keeps to its parent, -2 = flat (the palm) */
static const uint8_t kFphJoint[FPH_JOINTS][2] = {        /* joint, parent */
    { 46, 0 }, { 51, 46 }, { 206, 46 }, { 207, 51 }, { 208, 51 }, { 209, 51 }, { 210, 51 }, { 47, 206 }, { 48, 47 }, { 49, 48 }, { 50, 49 },
    { 52, 207 }, { 53, 52 }, { 54, 53 }, { 55, 54 }, { 56, 208 }, { 57, 56 }, { 58, 57 }, { 59, 58 }, { 64, 210 }, { 65, 64 }, { 66, 65 }, { 67, 66 }, { 60, 209 } };
static const uint8_t kFphLittle[3][2] = { { 61, 60 }, { 62, 61 }, { 63, 62 } };
/* the fingers' bases (206 .. 210): the game has no matrix of them. Each stands where its finger's first joint is, turned a little against the palm (the thumb's:
 * against the wrist): degrees about x, y, z, small, so taken as one turn */
static const int8_t kFphBase[5][4] = { { 47, -12, -14, -20 }, { 52, 3, 4, -13 }, { 56, 5, 5, -11 }, { 60, -9, 8, -14 }, { 64, -4, 6, -11 } };
static inline int fph_side(int joint, int right) { return !right ? joint : joint >= 206 ? joint + 6 : joint + 31; }

typedef struct { float m[12]; } fph_mat;                 /* rows of 3x4, the place in 3, 7, 11 */
static inline fph_mat fph_mul(const fph_mat* a, const fph_mat* b)
{
    fph_mat o;
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 4; j++) o.m[4 * i + j] = a->m[4 * i] * b->m[j] + a->m[4 * i + 1] * b->m[4 + j] + a->m[4 * i + 2] * b->m[8 + j];
        o.m[4 * i + 3] += a->m[4 * i + 3];
    }
    return o;
}
static inline int fph_inv(const fph_mat* a, fph_mat* o)
{
    const float* m = a->m;
    const float c0 = m[5] * m[10] - m[6] * m[9], c1 = m[6] * m[8] - m[4] * m[10], c2 = m[4] * m[9] - m[5] * m[8], d = m[0] * c0 + m[1] * c1 + m[2] * c2;
    if (!(fabsf(d) > 1e-6f) || !(fabsf(d) < 1e6f)) return 0;
    const float k = 1.0f / d;
    float* r = o->m;
    r[0] = c0 * k; r[1] = (m[2] * m[9] - m[1] * m[10]) * k; r[2] = (m[1] * m[6] - m[2] * m[5]) * k;
    r[4] = c1 * k; r[5] = (m[0] * m[10] - m[2] * m[8]) * k; r[6] = (m[2] * m[4] - m[0] * m[6]) * k;
    r[8] = c2 * k; r[9] = (m[1] * m[8] - m[0] * m[9]) * k; r[10] = (m[0] * m[5] - m[1] * m[4]) * k;
    for (int i = 0; i < 3; i++) r[4 * i + 3] = -(r[4 * i] * m[3] + r[4 * i + 1] * m[7] + r[4 * i + 2] * m[11]);
    return 1;
}
static inline fpa_rot fph_axis(float x, float y, float z, float a)       /* about a unit axis */
{
    const float c = cosf(a), s = sinf(a), k = 1.0f - c;
    return (fpa_rot){ { c + x * x * k, x * y * k - z * s, x * z * k + y * s, y * x * k + z * s, c + y * y * k, y * z * k - x * s, z * x * k - y * s, z * y * k + x * s, c + z * z * k } };
}
static inline fpa_rot fph_quat(const float q[4])
{
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    return (fpa_rot){ { 1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w), 2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w), 2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y) } };
}
static inline fpa_rot fph_turn_of(const fph_mat* a)      /* without its size */
{
    fpa_rot o;
    for (int c = 0; c < 3; c++) { const float l = sqrtf(a->m[c] * a->m[c] + a->m[4 + c] * a->m[4 + c] + a->m[8 + c] * a->m[8 + c]), k = l > 1e-4f ? 1.0f / l : 0.0f; for (int i = 0; i < 3; i++) o.r[3 * i + c] = a->m[4 * i + c] * k; }
    return o;
}
static inline float fph_about_x(const fpa_rot* a, const fpa_rot* b)      /* how far b is turned about a's x, radians */
{
    fpa_rot l; for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) l.r[3 * i + j] = a->r[i] * b->r[j] + a->r[3 + i] * b->r[3 + j] + a->r[6 + i] * b->r[6 + j];
    return 2.0f * atan2f(l.r[7] - l.r[5], 1.0f + l.r[0] + l.r[4] + l.r[8]);
}
/* The thumb: how its three joints share the way across the palm and the bending, found by a search for the turns that pull least on the skin between thumb and hand
 * (turned at its root alone it drew the skin there to ten times its length): a turn about x, y, z of each joint, 1 + across + bent. The rest pose's own turns first */
static const float kFphThumb[3][3][3] = {
    { { 0.251f, -0.006f, -0.083f }, { 0.154f, -0.067f, 0.059f }, { -0.110f, -0.104f, 0.067f } },
    { { -0.210f, 0.275f, 0.246f }, { 0.167f, -0.339f, 0.768f }, { -0.228f, -0.830f, -0.250f } },
    { { -0.150f, -0.052f, -0.109f }, { 0.054f, -0.166f, 0.623f }, { -0.137f, -0.189f, -0.056f } } };
static const float kFphThumbRest[3][4] = { { -0.134f, -0.386f, -0.033f, 0.912f }, { 0.057f, 0.222f, -0.085f, 0.970f }, { 0.068f, -0.087f, 0.041f, 0.993f } };
static inline fpa_rot fph_thumb(const fph_hand* h, int k)               /* on the wrist, then each on the one before */
{
    float v[3]; for (int i = 0; i < 3; i++) v[i] = kFphThumb[k][i][0] + kFphThumb[k][i][1] * h->thumb[0] + kFphThumb[k][i][2] * h->thumb[1];
    float a = sqrtf(fpa_dot(v, v)); const fpa_rot t = a > 1e-5f ? fph_axis(v[0] / a, v[1] / a, v[2] / a, a) : fph_axis(1, 0, 0, 0);
    float q[4], l = 0; for (int i = 0; i < 4; i++) l += kFphThumbRest[k][i] * kFphThumbRest[k][i];
    l = 1.0f / sqrtf(l); for (int i = 0; i < 4; i++) q[i] = kFphThumbRest[k][i] * l;
    const fpa_rot r = fph_quat(q);
    return fpa_mul(&r, &t);
}
/* the local turn of a finger's joint k (0 the knuckle): they bend about their own -z; both hands alike */
static inline fpa_rot fph_bend(const fph_hand* h, int finger, int k)
{
    if (finger == 0) return fph_thumb(h, k);
    const float c = h->finger[finger - 1];
    static const float most[3] = { 1.38f, 1.75f, 1.10f };
    const fpa_rot b = fph_axis(0, 0, 1, -most[k] * (k == 0 ? c : c * (0.55f + 0.45f * c) + 0.10f * (1.0f - c)));     /* never quite straight at the end joints */
    if (k) return b;
    const float fan = -h->fan * (2.4f - (float)finger) * (1.0f - 0.8f * (c < 0 ? 0 : c > 1 ? 1 : c));                /* a closed hand has no spread */
    const fpa_rot f = fph_axis(0, 1, 0, fan);
    return fpa_mul(&f, &b);
}
typedef struct fph_in {
    fph_mat (*joint)(void* of, int j);                   /* a joint's matrix in the world, as the pose has it */
    fph_mat (*rest)(void* of, int j);                    /* the same as he was modelled (0: not known) */
    void* of;
    const int16_t* parent;                               /* of the skeleton */
    int joints;
    float eye[3], yaw, pitch;
    int anchored;                                        /* 1: his shoulders are kept near where they are when he stands and looks ahead, however the pose turns him */
    const float (*fist[2])[4];                           /* left, right: 0, or the hand holds something (the gun, the Amp): its fingers' turns round it (fph_fist), .. */
    float loose[2][5];                                   /* .. and how far each finger, the thumb first, has let go of it and stands as the hand says: 0 .. 1 */
    float held, back[3];                                 /* 0 .. 1: the hand has hold of the world (a ledge, a pole): it stays the pose's own, less `back`; only the arm comes from below */
    float fix[2], fix_at[2][3]; fpa_rot fix_turn[2];     /* 0 .. 1: the hand is on what the other one holds (a long gun): there its wrist is in the world, and so its joint is turned (fph_other) */
    int grips; float grip[2][3]; fpa_rot turned[2];      /* 1: and this is where its wrist is in the world, and what the hand is turned by on top (pc_fp_climb.h) */
} fph_in;
/* the turns round the grip as the gun's pack has them (a joint and x y z w each), put in the order of the joints here; a joint it does not name stays 0 0 0 0 */
typedef struct fph_fist { float q[FPH_JOINTS + 3][4]; } fph_fist;
static inline void fph_fist_of(int n, const int* joint, const float (*q)[4], fph_fist* o)
{
    for (int i = 0; i < FPH_JOINTS + 3; i++) {
        const int j = i < FPH_JOINTS ? kFphJoint[i][0] : kFphLittle[i - FPH_JOINTS][0];
        for (int c = 0; c < 4; c++) o->q[i][c] = 0.0f;
        for (int k = 0; k < n; k++) if (joint[k] == j) for (int c = 0; c < 4; c++) o->q[i][c] = q[k][c];
    }
}
/* Round the Amp's shaft (a rod of 3.4 cm): every joint has a turn of its own, for with one number a finger they close on nothing. The order of the joints here,
 * x y z w; found by a search for a hand that lies on the rod all round and goes neither into it nor into itself (ours: work of this port) */
static const float kFphAmp[FPH_JOINTS + 3][4] = {
#include "pc_fp_amp.inc"
};
/* A clip says it with the fingers' own numbers (FIST, pc_fp_clips.inc): how far a hand is from them is how far it has let go */
static const float kFphRound[6] = { 1.0647f, 0.8203f, 0.59f, 0.61f, 0.70f, 0.55f };
static inline float fph_let_go(const fph_hand* h)
{
    float far_ = fmaxf(fabsf(h->thumb[0] - kFphRound[0]), fabsf(h->thumb[1] - kFphRound[1]));
    for (int k = 0; k < 4; k++) far_ = fmaxf(far_, fabsf(h->finger[k] - kFphRound[2 + k]));
    const float x = fminf(fmaxf((far_ - 0.02f) / 0.24f, 0.0f), 1.0f); return x * x * (3.0f - 2.0f * x);
}
static inline void fph_round(fph_in* in, const fph_hand* h, int right)
{
    const float x = fph_let_go(h); in->fist[right] = x < 1.0f ? kFphAmp : 0; for (int f = 0; f < 5; f++) in->loose[right][f] = x;
}
/* A long gun has a second handle, and his right hand lies on it as the left one does on the first: his hands are each other's mirror image. gun: the gun in the world, rows; hold:
 * gun space -> the left wrist's joint, as its pack has it; X: from the first handle to where the right hand has hold (pc_gun_other). Out: where the right wrist belongs, and how its
 * joint is turned then */
static inline void fph_other(const float gun[12], const float hold[12], const float X[12], float at[3], fpa_rot* turn)
{
    float t[3], v[3]; fpa_rot r, back; fph_mat m, x, o;  /* gun -> the right wrist's joint, on the first handle: the hold turned half round about y */
    for (int i = 0; i < 3; i++) { r.r[3 * i] = -hold[4 * i]; r.r[3 * i + 1] = hold[4 * i + 1]; r.r[3 * i + 2] = -hold[4 * i + 2]; }
    for (int i = 0; i < 3; i++) t[i] = hold[4 * i + 3];
    for (int i = 0; i < 3; i++) for (int c = 0; c < 3; c++) back.r[3 * i + c] = r.r[3 * c + i];
    fpa_turn(v, &back, t); memcpy(m.m, gun, 48); memcpy(x.m, X, 48); o = fph_mul(&m, &x);
    for (int i = 0; i < 3; i++) at[i] = o.m[4 * i] * v[0] + o.m[4 * i + 1] * v[1] + o.m[4 * i + 2] * v[2] + o.m[4 * i + 3];
    const fpa_rot g = fph_turn_of(&o); *turn = fpa_mul(&g, &back);
}
/* his right elbow in gun space, about: it hangs under the shoulder, and that is where fph_arm will have it, low on the right behind the eye */
static inline void fph_elbow(const float gun[12], const float eye[3], float yaw, float l[3])
{
    const float cy = cosf(yaw), sy = sinf(yaw), elbow[3] = { eye[0] + 4.0f * cy + 24.0f * sy, eye[1] + 4.0f * sy - 24.0f * cy, eye[2] - 46.0f }; float d[3];
    for (int i = 0; i < 3; i++) d[i] = elbow[i] - gun[4 * i + 3];
    for (int i = 0; i < 3; i++) l[i] = gun[i] * d[0] + gun[4 + i] * d[1] + gun[8 + i] * d[2];
}
/* round a handle that has no trigger the first finger closes like the second */
static inline void fph_fist_plain(fph_fist* o)
{
    for (int i = 0; i < FPH_JOINTS; i++) for (int k = 0; k < FPH_JOINTS; k++) if (kFphJoint[i][0] >= 52 && kFphJoint[i][0] <= 55 && kFphJoint[k][0] == kFphJoint[i][0] + 4) memcpy(o->q[i], o->q[k], sizeof o->q[i]);
}
/* where our own lightning finds his hand, in the world: thumb, index, middle, ring, little; the palm and the way it looks */
typedef struct fph_points { float tip[5][3], mid[5][3], knuckle[5][3], palm[3], way[3], wrist[3], elbow[3]; } fph_points;
/* one arm of the palette `m` (3x4 rows a joint) is brought to where `h` says, by `weight`. part[j]: 1 upper arm, 2 forearm, 3 hand and below (+4: the right
 * arm). 0 = not possible, nothing changed */
static inline int fph_arm(const fph_in* in, const fph_hand* h, int right, float follow, float weight, const uint8_t* part, float* m, fpa_arm* a, fpa_moves* mv, fph_mat* tip, fph_points* pts)
{
    if (!(weight > 0.001f)) return 0;
    const float side = right ? -1.0f : 1.0f, up_ = in->pitch > 0.0f ? in->pitch : 0.0f;
    const float p = up_ > 0.0f ? up_ * (0.75f + 0.25f * follow) : in->pitch * follow;             /* looking up takes the hands along: what they hold stays in the picture */
    const float cy = cosf(in->yaw), sy = sinf(in->yaw), cp = cosf(p), sp = sinf(p);
    const fpa_rot eye = { { cp * cy, -sy, -sp * cy, cp * sy, cy, -sp * sy, sp, 0.0f, cp } };       /* columns: ahead, left, up */
    static const int kArm[3] = { 40, 41, 46 };
    fph_mat w[3];
    for (int k = 0; k < 3; k++) w[k] = in->joint(in->of, fph_side(kArm[k], right));
    memset(a, 0, sizeof *a);
    for (int k = 0; k < 3; k++) { a->shoulder[k] = w[0].m[4 * k + 3]; a->elbow[k] = w[1].m[4 * k + 3]; a->wrist[k] = w[2].m[4 * k + 3]; }
    float v[3], pole[3];
    fpa_turn(v, &eye, h->at); for (int k = 0; k < 3; k++) a->goal[k] = in->eye[k] + v[k];
    { const float d[3] = { -0.25f, side * sinf(h->elbow), -cosf(h->elbow) }; fpa_turn(pole, &eye, d); memcpy(a->pole, pole, sizeof pole); }
    const float held = in->held < 0.0f ? 0.0f : in->held > 1.0f ? 1.0f : in->held, ours = weight * (1.0f - held);
    float low_[3] = { 0, 0, 0 };                         /* his shoulder then: under the view, on the hand's side of it */
    if (held > 0.0f) {
        float at[3], to_l; for (int k = 0; k < 3; k++) { at[k] = in->grips ? in->grip[right][k] : a->wrist[k] - in->back[k]; a->goal[k] += (at[k] - a->goal[k]) * held; at[k] -= in->eye[k]; }
        const float ahead = at[0] * cy + at[1] * sy; to_l = -at[0] * sy + at[1] * cy;
        const float l = 0.5f * to_l + side * 8.0f, f = 0.25f * (ahead < 0.0f ? 0.0f : ahead > 40.0f ? 40.0f : ahead) - 2.0f, own_ = side * to_l, out = side * (own_ > 9.0f ? 0.45f : own_ < -9.0f ? FPH_ACROSS : FPH_ACROSS + (0.45f - FPH_ACROSS) * (own_ + 9.0f) / 18.0f);      /* (a hand that reaches across: the elbow comes in under it) */
        low_[0] = in->eye[0] + f * cy - l * sy; low_[1] = in->eye[1] + f * sy + l * cy; low_[2] = in->eye[2] - 34.0f;
        const float d[3] = { -0.2f * cy - out * sy, -0.2f * sy + out * cy, -0.85f }; for (int k = 0; k < 3; k++) a->pole[k] += (d[k] - a->pole[k]) * held;
    }
    a->weight = weight;
    /* the hand's frame as the pose has it, from its knuckles */
    fph_mat iw; if (!fph_inv(&w[2], &iw)) return 0;
    float kn[4][3], x[3] = { 0, 0, 0 }, z[3], y[3];
    static const int kKnuckle[4] = { 52, 56, 64, 60 };
    for (int i = 0; i < 4; i++) { const fph_mat q = in->joint(in->of, fph_side(kKnuckle[i], right)); for (int k = 0; k < 3; k++) { kn[i][k] = q.m[4 * k + 3]; x[k] += 0.25f * (kn[i][k] - a->wrist[k]); } }
    if (!(fpa_unit(x) > 1.0f)) return 0;
    for (int k = 0; k < 3; k++) z[k] = kn[0][k] - kn[3][k];
    { const float d = fpa_dot(z, x); for (int k = 0; k < 3; k++) z[k] -= d * x[k]; }
    if (!(fpa_unit(z) > 0.5f)) return 0;
    fpa_cross(y, z, x);
    const fpa_rot from = { { x[0], x[1], x[2], y[0], y[1], y[2], z[0], z[1], z[2] } };             /* its inverse: rows */
    const fpa_rot q = fph_quat(h->q); fpa_rot to = fpa_mul(&eye, &q);
    a->turn = fpa_mul(&to, &from); a->hand = 1;
    if (held > 0.0f) {
        const fpa_rot own_ = { { x[0], y[0], z[0], x[1], y[1], z[1], x[2], y[2], z[2] } };
        a->turn = held < 0.999f ? fpa_part(&a->turn, 1.0f - held) : (fpa_rot){ { 1, 0, 0, 0, 1, 0, 0, 0, 1 } };
        if (in->grips) { const fpa_rot more = held < 0.999f ? fpa_part(&in->turned[right], held) : in->turned[right]; a->turn = fpa_mul(&more, &a->turn); }
        to = fpa_mul(&a->turn, &own_);
    }
    if (in->fix[right] > 0.0f) {                         /* (with the place the shoulder and the elbow follow as they do else) */
        const float f = in->fix[right] < 1.0f ? in->fix[right] : 1.0f;
        const fpa_rot has = fph_turn_of(&w[2]), own_ = { { x[0], y[0], z[0], x[1], y[1], z[1], x[2], y[2], z[2] } };
        fpa_rot b, d; for (int i = 0; i < 3; i++) for (int c = 0; c < 3; c++) b.r[3 * i + c] = has.r[3 * c + i];
        const fpa_rot want = fpa_mul(&in->fix_turn[right], &b);
        for (int i = 0; i < 3; i++) for (int c = 0; c < 3; c++) b.r[3 * i + c] = a->turn.r[3 * c + i];
        d = fpa_mul(&want, &b); d = fpa_part(&d, f); a->turn = fpa_mul(&d, &a->turn); to = fpa_mul(&a->turn, &own_);
        for (int k = 0; k < 3; k++) a->goal[k] += (in->fix_at[right][k] - a->goal[k]) * f;
    }
    /* where the palette has them, before anything is moved: every part is turned about its own end of these */
    const float own[2][3] = { { a->shoulder[0], a->shoulder[1], a->shoulder[2] }, { a->elbow[0], a->elbow[1], a->elbow[2] } }, own_w[3] = { a->wrist[0], a->wrist[1], a->wrist[2] };
    if (in->anchored) {
        /* (his shoulders go most of the way round the eye with them; an arm that hangs from a shoulder that stays is too short for it) */
        const float c_ = cosf(0.8f * up_), s_ = sinf(0.8f * up_), back = -10.0f * c_ + 25.0f * s_, down = -10.0f * s_ - 25.0f * c_;
        const float at[3] = { in->eye[0] + back * cy - side * 18.0f * sy, in->eye[1] + back * sy + side * 18.0f * cy, in->eye[2] + down };
        float d[3]; for (int k = 0; k < 3; k++) d[k] = at[k] + (low_[k] - at[k]) * held - a->shoulder[k];
        const float l = fpa_unit(d), g = (l > 9.0f && l < 200.0f ? l - 9.0f : 0.0f) * (weight < 1.0f ? weight : 1.0f);
        for (int k = 0; k < 3; k++) { a->shoulder[k] += d[k] * g; a->elbow[k] += d[k] * g; a->wrist[k] += d[k] * g; }
    }
    /* what his arm is too short for his shoulder gives: nobody sees it from there */
    {
        float d[3], l1[3], l2[3]; for (int k = 0; k < 3; k++) { d[k] = a->goal[k] - a->shoulder[k]; l1[k] = a->elbow[k] - a->shoulder[k]; l2[k] = a->wrist[k] - a->elbow[k]; }
        const float far_ = fpa_unit(d), give = far_ - 0.94f * (sqrtf(fpa_dot(l1, l1)) + sqrtf(fpa_dot(l2, l2)));
        const float g = (give < 0.0f ? 0.0f : give > FPH_GIVE ? FPH_GIVE : give) * (weight < 1.0f ? weight : 1.0f);
        for (int k = 0; k < 3; k++) { a->shoulder[k] += d[k] * g; a->elbow[k] += d[k] * g; a->wrist[k] += d[k] * g; }
    }
    if (!fpa_solve(a, mv)) return 0;
    /* A hand that turns over takes the skin along bit by bit: nothing at the elbow, a little on the forearm, most at its second joint (69, which lies
     * at the wrist), all at the hand. How far the hand is turned is measured from how the arm was modelled, not from the pose */
    fpa_rot low = mv->fore;
    {
        const fpa_rot o41 = fph_turn_of(&w[1]), o46 = fph_turn_of(&w[2]); const fph_mat m69 = in->joint(in->of, fph_side(69, right)); const fpa_rot o69 = fph_turn_of(&m69);
        const fpa_rot n41 = fpa_mul(&mv->fore, &o41), n46 = fpa_mul(&mv->hand, &o46);
        float t = fph_about_x(&n41, &n46) - 0.35f; if (t < -3.14159265f) t += 6.28318531f;
        const float was69 = fph_about_x(&o41, &o69), part_ = weight < 1.0f ? weight : 1.0f;
        const float x0[3] = { n41.r[0], n41.r[3], n41.r[6] };
        const fpa_rot t_up = fph_axis(x0[0], x0[1], x0[2], 0.15f * t * part_), t_low = fph_axis(x0[0], x0[1], x0[2], (0.58f * t + 0.187f - was69) * part_);
        low = fpa_mul(&t_low, &mv->fore);
        mv->fore = fpa_mul(&t_up, &mv->fore);
        a->twist = t;
        const float e[3] = { 1, 0, 0 }; float hx[3], ax[3]; fpa_turn(hx, &to, e); for (int k = 0; k < 3; k++) ax[k] = mv->wrist[k] - mv->elbow[k];
        if (!(fpa_unit(ax) > 1.0f)) return 0;
        const float c = fpa_dot(hx, ax); a->bend = acosf(c < -1.0f ? -1.0f : c > 1.0f ? 1.0f : c);
    }
    /* the hand, joint by joint: each keeps its place on its parent and its size (the joints are scaled, some not alike in all ways) */
    fph_mat was[FPH_JOINTS + 3], now[FPH_JOINTS + 3];
    fpa_rot rot[FPH_JOINTS + 3], old[FPH_JOINTS + 3];
    uint8_t id[FPH_JOINTS + 3];
    for (int n = 0; n < FPH_JOINTS + 3; n++) {
        const uint8_t* jp = n < FPH_JOINTS ? kFphJoint[n] : kFphLittle[n - FPH_JOINTS];
        float size[3];
        id[n] = jp[0];
        const int base = jp[0] >= 206 ? jp[0] - 206 : -1;
        was[n] = in->joint(in->of, fph_side(base >= 0 ? kFphBase[base][0] : jp[0], right));
        if (base >= 0) {
            int u = 0; for (int i = 0; i < n; i++) if (id[i] == jp[1]) { u = i; break; }
            float v[3]; for (int k = 0; k < 3; k++) v[k] = (float)kFphBase[base][1 + k] * 0.01745329252f;
            const float l = fpa_unit(v);
            const fpa_rot t = fph_axis(v[0], v[1], v[2], l), r = fpa_mul(&old[u], &t);
            for (int c = 0; c < 3; c++) { const float z = sqrtf(was[u].m[c] * was[u].m[c] + was[u].m[4 + c] * was[u].m[4 + c] + was[u].m[8 + c] * was[u].m[8 + c]); for (int i = 0; i < 3; i++) was[n].m[4 * i + c] = r.r[3 * i + c] * z; }
        }
        for (int c = 0; c < 3; c++) {
            size[c] = sqrtf(was[n].m[c] * was[n].m[c] + was[n].m[4 + c] * was[n].m[4 + c] + was[n].m[8 + c] * was[n].m[8 + c]);
            if (!(size[c] > 1e-3f) || !(size[c] < 1e3f)) return 0;
            for (int i = 0; i < 3; i++) old[n].r[3 * i + c] = was[n].m[4 * i + c] / size[c];
        }
        if (n == 0) { fpa_move(memcpy(now[0].m, was[0].m, sizeof was[0].m), &mv->hand, own_w, mv->wrist); rot[0] = fpa_mul(&mv->hand, &old[0]); continue; }
        int up = 0; for (int i = 0; i < n; i++) if (id[i] == jp[1]) { up = i; break; }
        fph_mat iv; if (!fph_inv(&was[up], &iv)) return 0;
        fph_mat l = fph_mul(&iv, &was[n]);
        if (in->rest) {      /* the bones of the hand he was modelled with: the game's poses pull the roots of the fingers about */
            const int jn = base >= 0 ? kFphBase[base][0] : jp[0], ju = jp[1] >= 206 ? kFphBase[jp[1] - 206][0] : jp[1];
            const fph_mat rn = in->rest(in->of, fph_side(jn, right)), ru = in->rest(in->of, fph_side(ju, right)); fph_mat ir;
            if (jp[1] < 206 && fph_inv(&ru, &ir)) { const fph_mat r = fph_mul(&ir, &rn); const float k_ = ours < 1.0f ? ours : 1.0f; for (int i = 0; i < 3; i++) l.m[4 * i + 3] += (r.m[4 * i + 3] - l.m[4 * i + 3]) * k_; }
        }
        const fph_mat at = fph_mul(&now[up], &l);
        const int on = jp[0] == 47 ? 0 : up;             /* (the thumb turns against the wrist) */
        fpa_rot inv, turn_; for (int i = 0; i < 3; i++) for (int c = 0; c < 3; c++) inv.r[3 * i + c] = old[on].r[3 * c + i];
        turn_ = fpa_mul(&inv, &old[n]);                  /* the pose's own, on its parent */
        const int f = jp[0] >= 47 && jp[0] <= 49 ? 0 : jp[0] >= 52 && jp[0] <= 54 ? 1 : jp[0] >= 56 && jp[0] <= 58 ? 2 : jp[0] >= 64 && jp[0] <= 66 ? 3 : jp[0] >= 60 && jp[0] <= 62 ? 4 : -1;
        const int first = f == 0 ? 47 : f == 1 ? 52 : f == 2 ? 56 : f == 3 ? 64 : 60;
        if (f >= 0 || jp[0] == 51) {
            fpa_rot t = f >= 0 ? fph_bend(h, f, jp[0] - first) : (fpa_rot){ { 1, 0, 0, 0, 1, 0, 0, 0, 1 } };
            const float free_ = f >= 0 ? in->loose[right][f] : 1.0f;
            if (in->fist[right] && free_ < 1.0f && fabsf(in->fist[right][n][3]) + fabsf(in->fist[right][n][0]) + fabsf(in->fist[right][n][1]) + fabsf(in->fist[right][n][2]) > 0.5f) {
                fpa_rot g = fph_quat(in->fist[right][n]), back_, d;
                if (jp[0] == 47) {                       /* (round its base, which the thumb here has no turn of) */
                    float v[3]; for (int k = 0; k < 3; k++) v[k] = (float)kFphBase[0][1 + k] * 0.01745329252f;
                    const float l_ = fpa_unit(v); const fpa_rot b = fph_axis(v[0], v[1], v[2], l_); g = fpa_mul(&b, &g);
                }
                for (int i = 0; i < 3; i++) for (int c = 0; c < 3; c++) back_.r[3 * i + c] = g.r[3 * c + i];
                d = fpa_mul(&t, &back_); d = fpa_part(&d, free_ > 0.0f ? free_ : 0.0f); t = fpa_mul(&d, &g);
            }
            if (ours < 1.0f) {                           /* from the pose's own turn to ours */
                fpa_rot back_, d; for (int i = 0; i < 3; i++) for (int c = 0; c < 3; c++) back_.r[3 * i + c] = turn_.r[3 * c + i];
                d = fpa_mul(&t, &back_); d = fpa_part(&d, ours); t = fpa_mul(&d, &turn_);
            }
            turn_ = t;
        }
        rot[n] = fpa_mul(&rot[on], &turn_);
        for (int i = 0; i < 3; i++) { for (int c = 0; c < 3; c++) now[n].m[4 * i + c] = rot[n].r[3 * i + c] * size[c]; now[n].m[4 * i + 3] = at.m[4 * i + 3]; }
    }
    /* onto the palette */
    for (int j = 0; j < in->joints; j++) {
        const int pt = part[j];
        if (!pt || (pt >> 2) != right) continue;
        if ((pt & 3) == 1) { fpa_move(m + 12 * j, &mv->upper, own[0], a->shoulder); continue; }
        if ((pt & 3) == 2) { fpa_move(m + 12 * j, j == fph_side(69, right) ? &low : &mv->fore, own[1], mv->elbow); continue; }
        int n = -1;                                      /* the hand's joint it is, or hangs on */
        for (int k = 0, i = j; k < 8 && i >= 0 && n < 0; k++, i = in->parent[i]) for (int c = 0; c < FPH_JOINTS + 3; c++) if (fph_side(id[c], right) == i) { n = c; break; }
        if (n < 0) n = 0;
        fph_mat iv, r, o; if (!fph_inv(&was[n], &iv)) return 0;
        memcpy(o.m, m + 12 * j, sizeof o.m);
        r = fph_mul(&now[n], &iv); o = fph_mul(&r, &o);
        memcpy(m + 12 * j, o.m, sizeof o.m);
    }
    if (pts) {
        static const uint8_t kEnd[5][3] = { { 50, 49, 48 }, { 55, 53, 52 }, { 59, 57, 56 }, { 67, 65, 64 }, { 63, 61, 60 } }, kLast[5] = { 49, 54, 58, 66, 62 };
        for (int f = 0; f < 5; f++) for (int e = 0; e < 3; e++) for (int c = 0; c < FPH_JOINTS + 3; c++) if (id[c] == kEnd[f][e]) for (int k = 0; k < 3; k++) (e == 0 ? pts->tip[f] : e == 1 ? pts->mid[f] : pts->knuckle[f])[k] = now[c].m[4 * k + 3];
        for (int f = 0; f < 5; f++) for (int c = 0; c < FPH_JOINTS + 3; c++) if (id[c] == kLast[f]) for (int k = 0; k < 3; k++) { const float l = now[c].m[4 * k + 3]; pts->tip[f][k] = l + 0.52f * (pts->tip[f][k] - l); }      /* (the end joint is past the skin) */
        const float y0[3] = { 0, right ? 1.0f : -1.0f, 0 };
        fpa_turn(pts->way, &to, y0);
        for (int k = 0; k < 3; k++) { pts->wrist[k] = mv->wrist[k]; pts->elbow[k] = mv->elbow[k]; pts->palm[k] = 0.42f * mv->wrist[k] + 0.58f * 0.25f * (pts->knuckle[1][k] + pts->knuckle[2][k] + pts->knuckle[3][k] + pts->knuckle[4][k]) + 2.2f * pts->way[k]; }
    }
    if (tip) { fph_mat iv; if (fph_inv(&was[1], &iv)) *tip = fph_mul(&now[1], &iv); }      /* what the palm did: for what the hand holds */
    return 1;
}
#endif
