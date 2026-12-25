/* pc_fp_climb.h -- first person: he hangs on something with his hands. Where the eye is then, and how a hand goes from one hold to the next.
 * No game in it: places in the world go in (cm), so that the test runs the very thing the game runs.
 *
 * The holds stay the game's: its hands grip right wherever it plants them. But it was made to be seen from behind: his face hangs at the stone, his hands
 * are high above the eye, and they snap from hold to hold in three pictures. From his own eyes: the eye is where his hands are, an arm's length off the
 * wall, so that he sees what he holds and the next hold above it; and a hand lets go, comes towards the eye in an arc and closes on the next hold */
#ifndef PC_FP_CLIMB_H
#define PC_FP_CLIMB_H
#include "pc_fp_arm.h"

static inline float fpl_ramp(float x, float a, float b) { x = (x - a) / (b - a); x = x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x; return x * x * (3.0f - 2.0f * x); }
#define FPL_BACK  44.0f                                  /* cm from what he holds */
#define FPL_ABOVE 13.0f
/* the game's palms and neck, the way he faces (radians); under: he hangs under a wire -> how much he hangs by his hands (0 .. 1), and where the eye is then */
static inline float fpl_eye(const float l[3], const float r[3], const float neck[3], float front, int under, float eye[3])
{
    const float fx = cosf(front), fy = sinf(front);
    float mid[3], ld[3], rd[3]; for (int k = 0; k < 3; k++) { mid[k] = 0.5f * (l[k] + r[k]); ld[k] = l[k] - neck[k]; rd[k] = r[k] - neck[k]; }
    const float low = ld[2] < rd[2] ? ld[2] : rd[2], ahead = (mid[0] - neck[0]) * fx + (mid[1] - neck[1]) * fy;
    const float wide = fabsf((ld[1] - rd[1]) * fx - (ld[0] - rd[0]) * fy);
    const float w = fpl_ramp(low, -24.0f, -8.0f) * (under ? 1.0f : fpl_ramp(ahead, 6.0f, 20.0f)) * (1.0f - fpl_ramp(wide, 96.0f, 125.0f));
    eye[0] = mid[0] - fx * (under ? 34.0f : FPL_BACK); eye[1] = mid[1] - fy * (under ? 34.0f : FPL_BACK); eye[2] = mid[2] + (under ? -22.0f : FPL_ABOVE);
    return w == w ? w : 0.0f;
}

typedef struct fpl_hand {
    int set, goes;                                       /* it has a place; it is on its way to another */
    float at[3], from[3], was[3];                        /* the wrist in the picture; where it let go; the game's a picture ago */
    fpa_rot turn, begun;                                 /* the same of its turn, against the game's hand */
    float t, len, far_, still;                           /* s on the way, s for all of it, how far; s the game's hand has stood */
} fpl_hand;
/* one picture. at: the game's wrist, hand: its turn; to_eye: a unit way from the hold to the eye. h->at is then the wrist's place, h->turn what the hand is turned by on top */
static inline void fpl_step(fpl_hand* h, const float at[3], const fpa_rot* hand, const float to_eye[3], float dt)
{
    static const fpa_rot one = { { 1, 0, 0, 0, 1, 0, 0, 0, 1 } };
    if (!h->set) { memset(h, 0, sizeof *h); memcpy(h->at, at, 12); memcpy(h->was, at, 12); h->turn = one; h->begun = *hand; h->set = 1; return; }
    if (!(dt > 1e-5f)) return;
    float d[3], v = 0.0f, far_ = 0.0f;
    for (int k = 0; k < 3; k++) { d[k] = at[k] - h->was[k]; v += d[k] * d[k]; h->was[k] = at[k]; d[k] = at[k] - h->at[k]; far_ += d[k] * d[k]; }
    v = sqrtf(v) / dt; far_ = sqrtf(far_);
    if (far_ > 250.0f) { h->set = 0; fpl_step(h, at, hand, to_eye, dt); return; }      /* (he is somewhere else) */
    const float stood = h->still; h->still = v < 45.0f ? h->still + dt : 0.0f;
    if (!h->goes && far_ > 2.5f && stood > 0.05f) {      /* it leaves a hold */
        h->goes = 1; h->t = 0.0f; h->far_ = far_; memcpy(h->from, h->at, 12);
        /* h->begun: the hand's turn while it stood */
    }
    if (h->goes) {
        h->t += dt; if (far_ > h->far_) h->far_ = far_;
        h->len = 0.15f + 0.0022f * (h->far_ < 70.0f ? h->far_ : 70.0f);
        const float u = h->t < h->len ? h->t / h->len : 1.0f, s = u * u * u * (10.0f - 15.0f * u + 6.0f * u * u), up = 16.0f * u * u * (1.0f - u) * (1.0f - u), off = up * (2.0f + 0.14f * (h->far_ < 70.0f ? h->far_ : 70.0f));
        for (int k = 0; k < 3; k++) h->at[k] = h->from[k] + (at[k] - h->from[k]) * s + (to_eye[k] + (k == 2 ? 0.35f : 0.0f)) * off;
        fpa_rot back, d_; for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) back.r[3 * i + j] = hand->r[3 * j + i];
        d_ = fpa_mul(&h->begun, &back); h->turn = fpa_part(&d_, 1.0f - s);              /* from how it held there to how it holds here */
        if (u >= 1.0f) { h->goes = 0; h->turn = one; h->begun = *hand; h->still = 0.0f; }
        return;
    }
    memcpy(h->at, at, 12); h->turn = one; h->begun = *hand;                             /* (it goes with the game's: on a hold, or swinging free) */
}

#define FPL_BESIDE 27.0f                                 /* cm, wrist to wrist */
/* Along a ledge the game goes hand over hand: one arm crosses the other, which from his own eyes is a knot. Here the hand that follows closes beside the one
 * that leads, and stays there as long as the game's holds. mine: the hand as it is drawn, at: the game's wrist, was: that a picture ago, other: the other one as it is drawn,
 * front: the way he faces, off: kept from picture to picture -> at, moved along the ledge */
static inline void fpl_beside(const fpl_hand* mine, int right, float at[3], const float was[3], const float other[3], float front, float dt, float* off)
{
    const float side[2] = { sinf(front), -cosf(front) }, gap = ((at[0] - other[0]) * side[0] + (at[1] - other[1]) * side[1]) * (right ? 1.0f : -1.0f);
    float v = 0.0f; for (int k = 0; k < 3; k++) { const float d = at[k] - was[k]; v += d * d; }
    if (!mine->set || mine->goes || !(v < 45.0f * 45.0f * dt * dt)) {                   /* (on its way: where it will hold) */
        float need = (FPL_BESIDE - gap) * fpl_ramp(-fabsf(at[2] - other[2]), -30.0f, -14.0f); need = need > 0.0f ? need < 110.0f ? need : 110.0f : 0.0f;
        *off = need;
    }
    if (!(*off >= 0.0f && *off <= 110.0f)) *off = 0.0f;
    const float by = *off * (right ? 1.0f : -1.0f); at[0] += by * side[0]; at[1] += by * side[1];
}
#endif
