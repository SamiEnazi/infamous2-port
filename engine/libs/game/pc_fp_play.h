/* pc_fp_play.h -- first person: which of his clips each hand is in, and how one goes over into the next. No game in it: numbers go in, both hands come
 * out, so that the preview and the test (every way from one clip to another, 60 pictures a second) run the very thing the game runs.
 *
 * Each hand has a clip of its own: mostly the same one, but what he holds in his right hand has to be put away before the hand is free.
 * From one clip to the next nothing jumps: what the hand was doing (place, turn, fingers, and how fast each of them went) is kept beside the new
 * clip and dies away. */
#ifndef PC_FP_PLAY_H
#define PC_FP_PLAY_H
#include "pc_fp_clips.h"
#include "pc_fp_show.h"
#include "pc_gun_parts.h"

typedef struct fpp_soft { float x, v; } fpp_soft;
/* a gun in his hand: FPC_SHORT .. FPC_LONG; its muzzle against his wrist when that is not turned (all 0: Short Fuse's); how high its sights are over its own zero, cm */
typedef struct fpp_rig { int kind; float muzzle[3], sights; } fpp_rig;
/* what the game says, once a frame */
typedef struct fpp_in {
    int state, fresh, blow;                              /* the game's number for what he does; it has just begun; a blow begins (or the next of a chain) */
    int wire, hover, aim, armed, amp;                    /* on a wire or a rail; held up; aiming; which gun is out (0: none); the Amp: 0 none, 1 on his back, 2 in his hand */
    float dt, speed, stick, up, quiet;                   /* s; cm/s; 0 .. 1; cm/s upwards; for how long nobody has touched anything */
    unsigned chance;
    unsigned shots, dry; float shot_age, kick, far_;     /* the gun: how often it has fired, and clicked with nothing in it; s since the last shot, how hard it was; cm to what he aims at */
    int hang, grabs, drop; float soon, toward;           /* he hangs by his hands; the game is about to catch something with them; the thunder drop: s until the ground; cm/s towards what he last hung on */
    int cast, fired, over;                               /* his own powers (FPP_BOLT ..): one begins, it leaves his hand, it is over */
    int open, thrown;                                    /* nothing in front of him that hands could take hold of; a blow threw him down */
    fpp_rig rig;                                         /* what the gun that is out is like: read when it comes into his hand */
} fpp_in;
enum { FPP_BOLT = 1, FPP_THROW, FPP_LAUNCH, FPP_BLAST, FPP_SHIELD };
typedef struct fpp_hand {
    int clip, set; float t;                              /* which one it follows; from there on: 1 it has been somewhere, 2 a new one */
    float at[FPC_N], was[FPC_N], speed[14];              /* what is shown: place, quaternion, elbow, thumb, fingers, fan; the speeds of these */
    fpp_soft off[14];
} fpp_hand;
typedef struct fpp {
    int lead;                                            /* which hand reaches first: this time the right one */
    int clip, mirror, gun, moment, hold;                 /* the clip both are in (-1: the game's own hands); hold: the Amp is in his right hand */
    float t, time, phase;                                /* s in it; all of it; his steps, 0 .. 1 */
    float w, paced, was_phase; fpp_soft soft;            /* 0 the game's own hands .. 1 ours; steps a second */
    fpp_hand hand[2];
    int blows, blow, last, land, up, right; float blow_at, land_for, air, next, right_t, drawn;
    /* the gun in his left hand: which one (the last he had out); 0 none, 1 on its way out of the holster, 2 in the hand, 3 on its way back; what the hand does; since when */
    fpp_rig rig; float with;                             /* .. and what that one is like; 0 .. 1: his right hand is on its second handle */
    int which, have, left, armed, in_hand; float left_t, dry_t, shot_t, far_, aimed;
    unsigned shots, dry; float age; fpp_soft up_, back_, way_[6], sway[3];   /* the kick; what the gun did in the hand before another movement began: it dies away */
    float sunk;                                          /* s since the thunder drop was last at it */
    float hung, held;                                    /* s since he last hung by his hands; s on what he holds now */
    int act, act_gone; float act_t, act_for, cast_t;              /* a power of his own: its clip (0 none), whether it has left the hand; since when; since the last one left */
    fpc_hold hold_; pc_gun_move move;                    /* in the picture: how far the fingers have let go (hold_.loose, .index); where the gun's parts are */
} fpp;
enum { FPP_FREE = 6 };
#define FPP_UP   3.2f                                    /* the kick: there in two or three pictures, back before the next shot */
#define FPP_BACK 3.6f

static inline int fpp_swing(int c) { return c >= FPC_SWING1 && c <= FPC_SWING3; }
static inline int fpp_drops(int c) { return c == FPC_DROP || c == FPC_SLAM; }        /* the thunder drop: the Amp is in his hand as in a blow */
static inline float fpp_left_t(const fpp* p) { return p->left == p->clip ? p->t : p->left_t; }      /* the same movement as both: in step with it */
static inline float fpp_len(int c) { return kClip[c].key[kClip[c].n - 1].t; }
static inline const fpc_clip* fpp_clip(const fpp* p, int c) { return fpc_of(p->rig.kind, c); }      /* a clip as the gun he has makes it */
static inline float fpp_long(const fpp* p, int c) { const fpc_clip* k = fpp_clip(p, c); return k->key[k->n - 1].t; }
static inline void fpp_follow(fpp_soft* s, float hz, float dt)               /* to nothing, without going past it */
{
    const float w = 6.28318531f * hz, e = expf(-w * dt), j = s->v + w * s->x;
    s->v = (s->v - w * j * dt) * e; s->x = (s->x + j * dt) * e;
}
static inline void fpp_qmul(const float a[4], const float b[4], float o[4])
{
    const float x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0], z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    o[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]; o[0] = x; o[1] = y; o[2] = z;
}
static inline void fpp_qvec(const float a[4], const float b[4], float v[3])    /* the turn from b to a, as a vector */
{
    const float back[4] = { -b[0], -b[1], -b[2], b[3] }; float q[4]; fpp_qmul(a, back, q);
    const float s = q[3] < 0.0f ? -1.0f : 1.0f, l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]), k = l > 1e-5f ? 2.0f * atan2f(l, fabsf(q[3])) / l * s : 2.0f * s;
    for (int i = 0; i < 3; i++) v[i] = q[i] * k;
}
static inline void fpp_qof(const float v[3], float q[4])
{
    const float a = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]), k = a > 1e-5f ? sinf(0.5f * a) / a : 0.5f;
    for (int i = 0; i < 3; i++) q[i] = v[i] * k;
    q[3] = cosf(0.5f * a); fpc_unit4(q);
}
#define FPP_READY_FOR 3.5f                               /* s after his last blow he stands ready; then his hands are down again */
static inline void fpp_begin(fpp* p) { memset(p, 0, sizeof *p); p->clip = p->right = p->left = p->hand[0].clip = p->hand[1].clip = -1; p->dry_t = p->shot_t = p->cast_t = 99.0f; p->far_ = 1000.0f; p->shots = p->dry = ~0u; p->blow_at = p->land_for = p->hung = p->sunk = 99.0f; p->next = 8.0f; p->last = FPC_SPARK; }
static inline void fpp_landed(fpp* p, float fall) { if (fall > 320.0f && !fpp_drops(p->clip)) { p->land = fall > 1150.0f ? FPC_LAND_HARD : FPC_LAND; p->land_for = 0.0f; } }

/* the view is outside for a while (a finisher): what he does goes on by itself, and back behind his eyes his hands are where they are then */
static inline void fpp_pass(fpp* p, float dt) { if (p->clip >= 0) { p->t += dt; p->right_t += dt; p->left_t += dt; } p->hand[0].set = p->hand[1].set = 0; }
/* once a frame of play: what he does with his hands now */
static inline void fpp_choose(fpp* p, const fpp_in* g)
{
    p->time += g->dt; if (p->time > 4096.0f) p->time -= 4096.0f;
    p->blow_at += g->dt; p->land_for += g->dt; p->shot_t += g->dt; p->dry_t += g->dt; p->cast_t += g->dt; p->act_t += g->dt; p->act_for += g->dt;
    if (g->blow) { p->blows = p->blow_at < 1.6f && p->hold ? (p->blows + 1) % 3 : 0; p->blow++; p->blow_at = 0.0f; }
    if (g->state == 7) { if (g->fresh) { p->up = g->up > 150.0f; p->air = 0.0f; } p->air += g->dt; if (g->up > 150.0f) p->up = 1; }
    p->sunk = g->drop ? 0.0f : p->sunk + g->dt;
    p->hung = g->hang ? 0.0f : g->state != 7 && g->state != 13 && g->state != 14 ? 99.0f : p->hung + g->dt; p->held = g->state == 13 || g->state == 14 ? p->held + g->dt : 0.0f;
    const int goes = g->stick > 0.2f && (g->state == 2 || g->state == 3 || g->state == 0);
    const int long_ = g->armed && g->rig.kind == FPC_LONG;      /* it needs both hands: the Amp goes away first, and at once */
    int want = -1;
    switch (g->state) {
    case 0: case 2: case 3: want = goes && g->speed > 40.0f ? g->speed > (p->clip == FPC_RUN ? 470.0f : 560.0f) ? FPC_RUN : FPC_WALK : FPC_IDLE; break;
    case 4: case 6: want = FPC_IDLE; break;
    case 1: want = g->thrown ? FPC_FALL : FPC_IDLE; break;      /* a blow that makes him stumble is felt in the view; the game throws his arms up right before his eyes */
    case 5: want = FPC_DODGE; break;
    case 7:
        if (g->drop || (p->sunk < 0.12f && fpp_drops(p->clip))) want = p->clip == FPC_SLAM || (p->clip == FPC_DROP && g->soon < FPC_STRUCK - 0.01f) ? FPC_SLAM : FPC_DROP;
        else if (g->hover) want = FPC_HOVER;
        else if (!g->open && p->hung < 1.6f && g->up > -350.0f && g->toward > (p->clip == FPC_CLIMB ? -280.0f : -120.0f) &&
                 (g->up > 60.0f || g->grabs || (p->clip == FPC_CLIMB ? p->t >= FPC_UP || p->t + g->dt < FPC_UP : p->hung < 0.12f))) want = FPC_CLIMB;      /* from hold to hold: his arms come up when he does, or the game's do */
        else if (g->grabs && !g->open && (p->air > 0.21f || p->hung < 1.6f)) want = p->clip == FPC_CLIMB ? FPC_CLIMB : FPC_REACH;      /* (on something too thin to stand on the game lets him hop, five times a second) */
        else want = p->up && p->air < 0.85f && g->up > -900.0f ? FPC_JUMP : FPC_FALL;
        break;
    case 8: case 9: case 10: case 11: case 12: want = p->clip == FPC_LAND || p->clip == FPC_LAND_HARD ? p->clip : fpp_drops(p->clip) || p->clip == FPC_READY ? FPC_IDLE : FPC_LAND; break;
    case 13: case 14:                                    /* by his hands: the game's, they grip right; aiming, one hand holds on out of his sight, and what the other does is ours (the game's
                                                          * arm goes past right before his eyes). On top of something: his own, for the balance, and then he stands */
        want = g->wire ? FPC_GRIND : g->hang ? g->aim ? FPC_IDLE : -1 : p->held < 0.18f && p->clip != FPC_IDLE && p->clip != FPC_LAND && p->clip != FPC_LAND_HARD ? p->clip : p->held < fpp_len(FPC_BALANCE) + 0.18f ? FPC_BALANCE : FPC_IDLE;
        break;
    case 15: want = FPC_READY; break;
    case 21: want = FPC_DRAIN; break;
    default: break;
    }
    /* the thunder drop: he is down, and the Amp is in the ground. What he does next ends it, but not in the first moment */
    if (g->state != 7 && fpp_drops(p->clip) && want >= 0 && !g->blow && g->state != 5) {
        if (p->clip == FPC_DROP) want = FPC_SLAM; else if (p->t < (goes ? 0.80f : fpp_len(FPC_SLAM))) want = FPC_SLAM;
        if (want == FPC_SLAM) { p->blow_at = 0.0f; p->land = 0; }
    }
    /* a blow is shown to its end, whatever the game calls the time after it; when he walks on, until the Amp has gone through */
    if (g->blow) want = FPC_SWING1 + p->blows;
    else if (fpp_swing(p->clip) && want >= 0 && (want == FPC_IDLE || want == FPC_READY || want == FPC_WALK || want == FPC_RUN) && p->t < (goes && g->state != 15 ? 0.62f : fpp_len(p->clip))) want = p->clip;
    /* and then he stands ready, as long as the game has the Amp out */
    else if (want == FPC_IDLE && p->hold && !long_ && (g->amp == 2 || p->blow_at < 1.5f) && p->blow_at < FPP_READY_FOR) want = FPC_READY;
    /* a landing is shown to its end, standing; walking on, its first part */
    if (p->land) {
        if (want < 0 || g->state == 7 || g->state == 13 || g->state == 14 || g->state == 15 || fpp_swing(want) || g->state == 5 || p->land_for > (goes ? 0.24f : fpp_len(p->land))) p->land = 0;
        else want = p->land;
    }
    /* nothing to do: now and then he plays with the current */
    const int still = want == FPC_IDLE && g->state == 0 && g->quiet > 0.0f && !p->hold && !g->aim && g->armed == p->armed && (!g->armed || p->have == 2);
    p->armed = g->armed;
    if (!still) { p->moment = 0; if (!(g->quiet > 0.0f)) p->next = 7.0f + (float)(g->chance % 400u) * 0.01f; }
    else if (p->moment) { if (p->clip == p->moment && p->t >= fpp_long(p, p->moment)) { p->moment = 0; p->next = g->quiet + 11.0f + (float)(g->chance % 900u) * 0.01f; } }
    else if (g->quiet > p->next) {
        p->last = g->armed ? p->last == FPC_GUN_TWIRL ? FPC_GUN_CHARGE : FPC_GUN_TWIRL : p->last == FPC_SPARK ? FPC_BALL : FPC_SPARK;
        p->moment = p->last; p->mirror = p->last == FPC_SPARK && (g->chance >> 7 & 1u);
    }
    if (p->moment) want = p->moment;
    if ((want == FPC_CLIMB || want == FPC_REACH) && p->clip != FPC_CLIMB && p->clip != FPC_REACH) p->lead = !p->lead;      /* one hand, then the other */
    if (want != p->clip || g->blow) { p->t = 0.0f; p->clip = want; }
    if (want == FPC_SLAM) { if (g->state == 7) { if (p->t > FPC_STRUCK - 0.01f) p->t = FPC_STRUCK - 0.01f; } else if (p->t < FPC_STRUCK - 0.03f) p->t = FPC_STRUCK - 0.03f; }      /* the ground says when it strikes */
    /* his right hand: with the Amp in it, it has the Amp to see to first */
    int right = want;
    if (want < 0) p->hold = g->amp == 2;                 /* (the game's hands: as the game has it) */
    else if (fpp_swing(want) || fpp_drops(want)) { if (!p->hold && (p->t >= FPC_DRAWN || want == FPC_SLAM)) { p->hold = 1; p->drawn = 0.0f; } }
    else if (want == FPC_READY) { if (!p->hold && g->amp == 2) p->hold = 1; }
    else if (p->hold) right = p->right == FPC_AWAY || long_ || !(g->amp == 2 && p->blow_at < FPP_READY_FOR) ? FPC_AWAY : FPC_CARRY;
    else if (p->right == FPC_AWAY && p->right_t < fpp_len(FPC_AWAY)) right = FPC_AWAY;
    /* his own powers, without the gun: a hand towards the place, and what each of them does */
    const int bare = want >= 0 && !g->armed && !p->have && !fpp_swing(want) && !fpp_drops(want) && !kClip[want].hold && want != FPC_GRIND && want != FPC_HOVER && want != FPC_DRAIN;
    int anew = 0;
    if (g->cast > FPP_BOLT && bare) { p->act = g->cast == FPP_THROW ? FPC_THROW : g->cast == FPP_LAUNCH ? FPC_LAUNCH : g->cast == FPP_BLAST ? FPC_BLAST : FPC_SHIELD; p->act_t = p->act_for = 0.0f; p->act_gone = 0; anew = 1; }
    if (p->act) {
        const float goes_ = p->act == FPC_THROW ? FPC_THROWN : p->act == FPC_LAUNCH ? FPC_LAUNCHED : p->act == FPC_BLAST ? FPC_BLASTED : 0.0f;
        if (g->fired > FPP_BOLT) p->act_gone = 1;
        const int waits = !p->act_gone && goes_ > 0.0f;
        if (waits && p->act_t > goes_ - 0.02f) p->act_t = goes_ - 0.02f;      /* the game takes its time: so does he */
        if (!bare || (waits && (p->act_for > 1.2f || (g->over > FPP_BOLT && !g->fired))) || (p->act == FPC_SHIELD ? g->over == FPP_SHIELD || p->act_t > 12.0f : p->act_t >= fpp_len(p->act))) p->act = 0;
    }
    if (g->fired) {
        if (g->fired == FPP_BOLT && bare) {              /* a bolt throws the hand up and back, a series less than the first */
            const float k = p->cast_t < 0.35f ? 0.55f : 1.0f, wild = 0.8f + 0.4f * (float)(g->chance >> 9 & 255u) / 255.0f;
            p->up_.v += 9.0f * k * wild * 2.71828f * 6.28318531f * FPP_UP; p->back_.v += 5.6f * k * 2.71828f * 6.28318531f * FPP_BACK;
        }
        p->cast_t = 0.0f;
    }
    if (p->act && p->act != FPC_LAUNCH && p->act != FPC_SHIELD && !p->hold) right = p->act;
    /* his left: the gun */
    if (g->shots != p->shots) {
        if (p->shots != ~0u && g->armed) {               /* the arm takes the kick: up and back, a series less than the first */
            const float k = (g->kick < 0.2f ? 0.2f : g->kick > 1.0f ? 1.0f : g->kick) * (p->shot_t < 0.35f ? 0.65f : 1.0f), wild = 0.8f + 0.4f * (float)(g->chance >> 9 & 255u) / 255.0f;
            p->up_.v += (p->rig.kind == FPC_LONG ? 6.5f : 17.0f) * k * wild * 2.71828f * 6.28318531f * FPP_UP; p->back_.v += 4.6f * k * 2.71828f * 6.28318531f * FPP_BACK; p->shot_t = 0.0f;
        }
        p->shots = g->shots;
    }
    p->age = g->shot_age;
    if (g->dry != p->dry) { if (p->dry != ~0u && g->armed) p->dry_t = 0.0f; p->dry = g->dry; }
    p->far_ += ((g->far_ > 60.0f ? g->far_ < 20000.0f ? g->far_ : 20000.0f : 60.0f) - p->far_) * (1.0f - expf(-14.0f * g->dt));
    const int hot = g->aim || p->shot_t < 0.45f || p->dry_t < 0.4f;
    int other = g->armed && g->armed != p->which;        /* another gun: first the one he has goes, and then the one he wants comes */
    if (other && (want < 0 || !p->in_hand)) p->have = other = 0;
    if (g->armed && !p->have) p->which = g->armed;
    if (g->armed == p->which) p->rig = g->rig;
    if (want < 0) p->have = g->armed && !g->hang ? 2 : 0;      /* (on a wall his hands are the game's, and both hold on) */
    else if (g->armed && want != FPC_CLIMB && want != FPC_REACH && !(g->state == 7 && p->hung < 0.6f && !g->aim)) {      /* (up a wall, and from hold to hold, he needs both hands) */
        if (other) { if (p->have != 3) { p->have = 3; p->left = -1; } }
        else if (p->have == 3) p->have = p->in_hand ? 2 : 0;
        if (!p->have) { if (!(long_ && p->hold)) { p->have = 1; p->left = -1; } }
        else if (p->have == 1 && (p->left_t >= fpp_long(p, FPC_GUN_DRAW) || (hot && p->left_t >= FPC_GUN_GRAB + 0.05f))) p->have = 2;
    } else if (p->have == 1 && p->left_t < FPC_GUN_GRAB) p->have = 0;
    else if (p->have == 1 || p->have == 2) { p->have = 3; p->left = -1; }
    else if (p->have == 3 && p->left_t >= fpp_long(p, p->left)) p->have = 0;
    const int quick = other || g->state == 15 || g->state == 5 || g->state == 7 || fpp_swing(want) || fpp_drops(want);
    int left = want;
    if (want >= 0 && p->have) left = p->have == 1 ? FPC_GUN_DRAW : p->have == 3 ? p->left == FPC_GUN_STOW && !quick ? FPC_GUN_STOW : p->left == FPC_GUN_DROP || quick ? FPC_GUN_DROP : FPC_GUN_STOW :
        hot ? FPC_GUN_AIM : kClip[want].hold ? want : want == FPC_RUN ? FPC_GUN_RUN : FPC_GUN;
    if (bare && p->act && p->act != FPC_THROW) left = p->act;
    else if (bare && (g->aim || p->act || p->cast_t < 0.45f)) left = FPC_CAST;
    if (left != p->left || (g->blow && left == want) || (anew && left == p->act)) { p->left = left; p->left_t = 0.0f; }
    if (p->rig.kind == FPC_LONG && p->have && right == want && !p->hold) right = left;      /* a long gun is for both hands */
    if (right != p->right || g->blow || (anew && right == p->act)) { p->right = right; p->right_t = 0.0f; }
    if (right == left && right >= FPC_GUN && right <= FPC_GUN_CHARGE) p->right_t = fpp_left_t(p);
    if (right == FPC_AWAY && long_) p->right_t += g->dt * (hot ? 1.7f : 0.8f);      /* the gun waits for that hand: quicker, and quickest when he aims */
    if (right == FPC_AWAY && p->right_t >= FPC_STOWED) p->hold = 0;
    if (p->act) { if (left == p->act) p->left_t = p->act_t; if (right == p->act) p->right_t = p->act_t; }
    p->in_hand = p->have == 2 || (p->have == 1 && p->left_t >= FPC_GUN_GRAB) || (p->have == 3 && p->left_t < (p->left == FPC_GUN_DROP ? FPC_GUN_LOST : FPC_GUN_GONE));
    p->gun = p->in_hand;
}
static inline void fpp_turn(const float up, float q[4])      /* about the view's own across: up, degrees */
{
    const float a = -0.5f * 0.01745329252f * up, t[4] = { 0.0f, sinf(a), 0.0f, cosf(a) }; float o[4]; fpp_qmul(t, q, o); memcpy(q, o, 16);
}
/* the gun in his hand, on top of what the hand does: brought onto the place he aims at, the kick, a click with nothing in it; and its parts */
static inline void fpp_gun(fpp* p, float dt, float o[FPC_N])
{
    const int with = p->left >= 0 && fpp_clip(p, p->left)->hold; fpc_hold h; memset(&h, 0, sizeof h);
    if (with) h = fpc_hold_at(fpp_clip(p, p->left)->hold, fpp_clip(p, p->left)->holds, fpp_left_t(p));
    float *a = &h.loose, *was = &p->hold_.loose;
    if (p->hold_.t != (float)p->left) {                  /* another movement: from where it is, the short way round */
        for (int k = 0; k < FPP_FREE; k++) {
            float d = was[k] - a[k]; if (k == 2 || k == 3) d -= 360.0f * floorf(d / 360.0f + 0.5f); if (k == 4) d -= 60.0f * floorf(d / 60.0f + 0.5f);
            p->way_[k].x = p->gun && p->hold_.t >= 0.0f ? d : 0.0f; p->way_[k].v = 0.0f;
        }
        p->hold_.t = (float)p->left;
    }
    for (int k = 0; k < FPP_FREE; k++) { fpp_follow(&p->way_[k], 4.2f, dt); was[k] = a[k] + p->way_[k].x; }
    for (int k = 0; k < FPP_FREE; k += k == 1 ? 4 : 1) was[k] = was[k] < 0.0f ? 0.0f : was[k] > 1.0f ? 1.0f : was[k];
    { const float to = p->rig.kind == FPC_LONG && p->gun && !p->hold && p->right == p->left ? 1.0f - p->hold_.apart : 0.0f; p->with += (to - p->with) * (1.0f - expf(-18.0f * dt)); if (p->with < 0.001f) p->with = 0.0f; }
    fpp_follow(&p->up_, FPP_UP, dt); fpp_follow(&p->back_, FPP_BACK, dt);
    p->up_.x = p->up_.x > 34.0f ? 34.0f : p->up_.x; p->back_.x = p->back_.x > 9.0f ? 9.0f : p->back_.x;
    memset(&p->move, 0, sizeof p->move);
    pc_gun_idle(p->which, p->time, &p->move); pc_gun_shot(p->which, p->shots == ~0u ? 0u : p->shots, p->age, &p->move);
    if (p->which == 1) p->move.drum += p->hold_.drum; p->move.spin = p->hold_.spin; p->move.tilt = p->hold_.tilt;
    if (p->dry_t < 0.3f && p->dry_t < p->shot_t) { pc_gun_move m; memset(&m, 0, sizeof m); pc_gun_shot(p->which, 1u, p->dry_t, &m); if (p->which == 1) p->move.hammer = m.hammer; p->move.press = m.press; }
    const float to = p->left == FPC_GUN_AIM ? 1.0f : 0.0f; p->aimed += (to - p->aimed) * (1.0f - expf(-13.0f * dt));
    if (!p->gun) {                                       /* the bare hand takes its own kick, and the fingers fly open */
        if (p->left != FPC_CAST) return;
        const float open = p->up_.x > 0.0f ? p->up_.x / 9.0f : 0.0f;
        o[0] -= p->back_.x; o[2] += 0.12f * p->up_.x; fpp_turn(p->up_.x, o + 3); fpc_unit4(o + 3);
        for (int k = 10; k < 14; k++) o[k] *= 1.0f - 0.9f * (open > 1.0f ? 1.0f : open);
        o[14] += 0.10f * (open > 1.0f ? 1.0f : open);
        return;
    }
    if (p->aimed > 0.004f) {                             /* the barrel's line through the place itself: from the muzzle, 30.5 cm before the wrist, 3.6 to its right, 7.6 above it */
        static const float kShort[3] = { 30.5f, -3.56f, 7.65f };
        if (p->rig.kind == FPC_LONG) o[2] -= p->aimed * (p->rig.sights - 15.0f);
        const fpa_rot r = fph_quat(o + 3); const float* const m = p->rig.muzzle[0] > 1.0f ? p->rig.muzzle : kShort; float v[3]; fpa_turn(v, &r, m);
        const float x = p->far_ - o[0] - v[0], f = x > 25.0f ? x : 25.0f, yaw = p->aimed * atan2f(-(o[1] + v[1]), f), up = p->aimed * atan2f(-(o[2] + v[2]), f);
        const float t[4] = { 0.0f, 0.0f, sinf(0.5f * yaw), cosf(0.5f * yaw) }; float q[4]; fpp_qmul(t, o + 3, q); memcpy(o + 3, q, 16); fpp_turn(up * 57.29578f, o + 3);
    }
    const float shake = p->dry_t < 0.5f ? (1.0f - p->dry_t / 0.5f) * sinf(p->dry_t * 40.0f) * (p->dry_t < 0.05f ? p->dry_t / 0.05f : 1.0f) : 0.0f;
    o[0] -= p->back_.x; o[2] += 0.10f * p->up_.x + 0.25f * shake; fpp_turn(p->up_.x + 2.6f * shake, o + 3); fpc_unit4(o + 3);
}
static inline void fpp_mirror(float o[2 * FPC_N])        /* left and right change places */
{
    for (int i = 0; i < FPC_N; i++) { const float s = i == 1 || i == 3 || i == 5 ? -1.0f : 1.0f, a = o[i]; o[i] = s * o[FPC_N + i]; o[FPC_N + i] = s * a; }
}
/* what a clip has at its time t, both hands */
static inline void fpp_at(const fpp* p, int clip, float t, float o[2 * FPC_N])
{
    const fpc_clip* c = fpp_clip(p, clip);
    fpc_eval(c->key, c->n, c->loop, clip == FPC_RUN || clip == FPC_WALK || clip == FPC_GUN_RUN ? p->phase : t, o);
}
static inline float fpp_rate(int c)                      /* how quickly what was before dies away, Hz */
{
    return c == FPC_GUN_DROP || c == FPC_THROW || c == FPC_BLAST || c == FPC_LAUNCH ? 5.0f : c == FPC_CAST || c == FPC_SHIELD || c == FPC_DRAIN ? 3.6f : c == FPC_SLAM ? 9.0f : c == FPC_REACH ? 4.2f : c == FPC_CLIMB || c == FPC_DROP ? 4.4f : fpp_swing(c) || c == FPC_GUN_AIM || c == FPC_GUN_DRAW ? 3.8f : c == FPC_LAND || c == FPC_LAND_HARD || c == FPC_JUMP || c == FPC_DODGE ? 3.6f : c == FPC_READY || c == FPC_AWAY ? 2.6f : 1.9f;
}
/* what both hands go after, `on` seconds from now */
static inline void fpp_both(const fpp* p, float on, float both[2 * FPC_N])
{
    const float phase = p->phase + p->paced * on, u = phase - floorf(phase);
    fpp q; q.phase = u; q.rig = p->rig;
    fpp_at(&q, p->clip, p->t + on, both);
    { const fpc_clip* const c = fpp_clip(p, p->clip); if (c->glow) fps_alive(both, fpc_glow_at(c->glow, c->glows, c->loop ? 1.0f : p->t).tense, p->time + on); }
    if ((p->moment && p->mirror) || (p->lead && (p->clip == FPC_CLIMB || p->clip == FPC_REACH))) fpp_mirror(both);
    if (p->right != p->clip && p->right >= 0) { float r[2 * FPC_N]; fpp_at(&q, p->right, p->right == FPC_CARRY ? u * fpp_len(FPC_CARRY) : p->right_t + on, r); memcpy(both + FPC_N, r + FPC_N, FPC_N * sizeof(float)); }
    if (p->left != p->clip && p->left >= 0) {
        float l[2 * FPC_N]; fpp_at(&q, p->left, p->left_t + on, l);
        for (int i = 0; i < 3; i++) l[i] += p->sway[i].x + p->sway[i].v * on;
        memcpy(both, l, FPC_N * sizeof(float));
    }
}
/* what the rest of him does shakes the gun too: as far as the arm would move from the middle of its way, but it is heavy, so less, and never at once */
static inline void fpp_shake(fpp* p, float dt)
{
    const float k = p->clip < 0 || p->clip >= FPC_GUN || p->left == p->clip ? 0.0f : p->left == FPC_GUN_AIM ? 0.05f : p->left == FPC_GUN ? 0.15f : p->left == FPC_CAST ? 0.12f : 0.0f;
    float to[3] = { 0.0f, 0.0f, 0.0f };
    if (k > 0.0f) {
        float now[2 * FPC_N], a[FPC_N], b[FPC_N]; const fpc_clip* c = &kClip[p->clip];
        fpp_at(p, p->clip, p->t, now); fpc_hand(&c->key[0].l, 0, a); fpc_hand(&c->key[c->loop ? c->n / 2 : 0].l, 0, b);
        for (int i = 0; i < 3; i++) to[i] = k * (now[i] - 0.5f * (a[i] + b[i]));
    }
    for (int i = 0; i < 3; i++) { fpp_soft s = { p->sway[i].x - to[i], p->sway[i].v }; fpp_follow(&s, 3.0f, dt); p->sway[i].x = to[i] + s.x; p->sway[i].v = s.v; }
}
/* for a picture: both hands, 2 x FPC_N numbers; p->w says how much of them */
static inline void fpp_step(fpp* p, float dt, float out[2 * FPC_N])
{
    const float goal = p->clip >= 0 ? 1.0f : 0.0f;
    if (goal > 0.0f && !(p->w > 0.0f)) p->hand[0].set = p->hand[1].set = 0;      /* nothing of ours was there */
    p->soft.x = p->w - goal; fpp_follow(&p->soft, goal > 0.0f ? 2.6f : 4.2f, dt); p->w = goal + p->soft.x;
    if (!(p->w > 0.003f)) { p->w = 0.0f; if (!(goal > 0.0f)) p->soft.v = 0.0f; } else if (p->w > 0.997f) { p->w = 1.0f; p->soft.v = 0.0f; }
    if (dt > 1e-4f) { float d = p->phase - p->was_phase; d -= floorf(d + 0.5f); p->paced = fabsf(d) < 5.0f * dt ? d / dt : 0.0f; p->was_phase = p->phase; }      /* (a step count that starts anew is no pace) */
    if (p->clip < 0) {                                   /* the game's own hands take over: ours go on as they went, and slow down */
        const float slow = expf(-11.0f * dt);
        for (int i = 0; i < 2; i++) {
            fpp_hand* const h = &p->hand[i];
            if (h->set) {
                float d[3], q[4]; for (int k = 0; k < 3; k++) { h->at[k] += h->speed[k] * dt; d[k] = h->speed[3 + k] * dt; }
                fpp_qof(d, q); fpp_qmul(q, h->at + 3, h->at + 3); fpc_unit4(h->at + 3);
                for (int k = 0; k < 14; k++) h->speed[k] *= slow;
            }
            h->clip = -1; memcpy(out + i * FPC_N, h->at, FPC_N * sizeof(float));
        }
        p->hold_.t = -1.0f; p->up_.x = p->up_.v = p->back_.x = p->back_.v = p->aimed = 0.0f;
        return;
    }
    p->t += dt; p->right_t += dt; p->left_t += dt;
    fpp_shake(p, dt);
    float both[2 * FPC_N], ahead[2 * FPC_N]; fpp_both(p, 0.0f, both); int looked = 0;
    for (int i = 0; i < 2; i++) {
        fpp_hand* const h = &p->hand[i]; const float* const n = both + i * FPC_N;
        const int from = i ? p->right : p->left; const float t = i ? p->right_t : fpp_left_t(p);
        const int anew = from != h->clip || t < h->t;
        /* the speed of what it goes to, so that nothing changes its speed at once */
        float v[14], d[3]; memset(v, 0, sizeof v);
        const float* a = n; const float* b = h->was; float per = dt > 1e-4f ? 1.0f / dt : 0.0f;
        if (anew) { if (!looked) { fpp_both(p, 1.0f / 120.0f, ahead); looked = 1; } a = ahead + i * FPC_N; b = n; per = 120.0f; }
        for (int k = 0; k < 3; k++) v[k] = (a[k] - b[k]) * per;
        fpp_qvec(a + 3, b + 3, d); for (int k = 0; k < 3; k++) v[3 + k] = d[k] * per;
        for (int k = 0; k < 8; k++) v[6 + k] = (a[7 + k] - b[7 + k]) * per;
        if (!h->set) memset(h->off, 0, sizeof h->off);
        else if (anew) {
            fpp_qvec(h->at + 3, n + 3, d);
            /* beside where the new one was a picture ago: it has gone on since. Without that the hand steps back by that much in this one picture */
            for (int k = 0; k < 3; k++) { h->off[k] = (fpp_soft){ h->at[k] - n[k] + v[k] * dt, h->speed[k] - v[k] }; h->off[3 + k] = (fpp_soft){ d[k] + v[3 + k] * dt, h->speed[3 + k] - v[3 + k] }; }
            for (int k = 0; k < 8; k++) h->off[6 + k] = (fpp_soft){ h->at[7 + k] - n[7 + k] + v[6 + k] * dt, h->speed[6 + k] - v[6 + k] };
        }
        const float hz = fpp_rate(from);
        for (int k = 0; k < 14; k++) { fpp_follow(&h->off[k], hz, dt); h->speed[k] = v[k] + h->off[k].v; }
        float q[4]; for (int k = 0; k < 3; k++) { h->at[k] = n[k] + h->off[k].x; d[k] = h->off[3 + k].x; }
        fpp_qof(d, q); fpp_qmul(q, n + 3, h->at + 3); fpc_unit4(h->at + 3);
        for (int k = 0; k < 8; k++) h->at[7 + k] = n[7 + k] + h->off[6 + k].x;
        memcpy(h->was, n, sizeof h->was); h->clip = from; h->t = t; h->set = 1;
        memcpy(out + i * FPC_N, h->at, FPC_N * sizeof(float));
    }
    fpp_gun(p, dt, out);
}
#endif
