/* job218_gun.h -- (guns) Cole holds a gun: a layer over the game's animation, inside his pose (job218.c, after op 15's forward pass; the
 * rest of his rig program then makes the twist joints and the cloth follow). PS3_PC_GUNS=1 and a gun chosen; else nothing here runs.
 *
 * What it reads: pc_guns.h (out, aiming, the reticle, the shots). What it writes: his joints, where the gun is (pc_gun_model.h), the
 * muzzle in the world. His legs are never moved. In order:
 *   1 the chest and the head turn to the aim, whatever the clip has them doing; the clip's own small motion stays on them
 *   2 the left arm brings the gun onto the line to the reticle: exact in the same frame, no lag
 *   3 a shot: a flash of tension down the arm, the kick through wrist, elbow, shoulder and chest one after the other, a settle. A
 *     function of the seconds since each of the last shots: nothing is added up, so fast fire cannot drift and every frame rate is alike
 *   4 taking out and putting away: the hand to the holster on his belt and back
 *   5 the fist
 * A long gun (its pack has a second handle) is held with both hands: 2 to 4 are gun_two()'s, where the gun goes its way first and his arms follow it.
 * Every number that comes in is bounded; a pose with a value that is not finite is dropped for the game's own. */
#ifndef JOB218_GUN_H
#define JOB218_GUN_H
#include "../../game/pc_guns_fx.h"
#include "../../game/pc_guns.h"
#include "../../game/pc_gun_model.h"
#include <math.h>

int pc_gun_test(pc_guns_state* s, const float root[4][4]);     /* game/pc_gun_test.c: a test's state over the game's, a moment held still */
extern volatile float g_gun_show_age, g_gun_show_way;

enum { GJ_PELVIS = PC_GUN_BELT, GJ_CLAV = 39, GJ_UP = 40, GJ_FORE = 41, GJ_HAND = PC_GUN_HAND, GJ_AFTER = 51, GJ_INDEX = 52,
       GJ_RCLAV = 70, GJ_RUP = 71, GJ_RFORE = 72, GJ_RHAND = 77, GJ_RAFTER = 82, GJ_RINDEX = 83, GJ_OTHER = 31 /* from a joint of his left arm to the same of his right one, its mirror image */ };
/* seconds of the way out of the holster: the hand gets there, the gun goes with it, the hand is where it belongs */
#define GUN_T_REACH 0.15f
#define GUN_T_GRAB  0.19f
#define GUN_T_OUT   0.54f

enum { GUN_SHOTS = 6 };
typedef struct {
    int have, gun; uint32_t frame; double time;
    int grip; float both;               /* a long gun: his right hand can hold it now; how much of it does, 0 .. 1 */
    float side, one, into;              /* a long gun at the shoulder the camera looks past: 0 his left one, 1 the right; how much he holds it with one hand; how far he turns into it (cm) */
    float way;                          /* 0 .. GUN_T_OUT: how far out of the holster */
    float aim;                          /* 0 .. 1, before easing */
    v4 chest, pelvis;                   /* the clip's own, slow (character space) */
    int turn; float swing0, swing;      /* the aim goes round his back the other way: what is left of the old way (degrees, 0 .. 1) */
    float yaw;                          /* the last aim, unwrapped (from the pelvis) */
    double shot_t[GUN_SHOTS]; float shot_k[GUN_SHOTS], shot_s[GUN_SHOTS] /* 0: alone .. 1: right after another */; uint32_t shots, nshot;
    float face, high, up;               /* the last frame's facing (degrees), height, and speed upwards */
    int hurry;                          /* a shot waits for the gun: out at once */
    float pace;                         /* 0 standing .. 1 running, slow */
    float wide;                         /* 0 .. 1: on a rail or in the air, the free arm goes out for balance */
    v4 other;                           /* the clip's own free arm (against the chest), slow */
    v4 off;                             /* the push that keeps the gun out of his body, slow (character space) */
    float par[2], parc, near; int parok;   /* the aim against the camera's own direction (degrees): the arm's, the chest's; 1 / the distance */
    float lag[2], lagv[2];              /* the hanging arm behind his turns, and his landings (degrees, and a second): a spring each */
} gun_live;
static gun_live s_gun;
static volatile char s_gun_busy;
static uint32_t s_gun_dropped;
static J218_TLS room t_gun;

typedef struct { int on, where, held, exact /* no kick, no swing: the barrel's line meets the reticle */; pc_guns_state st; float way, aim, fist, trigger, dt; int show; } gun_pose;   /* one pose's */

SI float gcl(float x, float lo, float hi) { return x > lo ? (x < hi ? x : hi) : lo; }          /* (not a number: lo) */
SI float gease(float x) { x = gcl(x, 0, 1); return x * x * (3 - 2 * x); }
SI v4 gyaw(float d) { return aim_qa(0, 0, 1, d); }
SI v4 gpitch(float d) { return aim_qa(0, 1, 0, -d); }                                          /* + = up */
/* a turn as axis x degrees, and back */
SI v4 gun_log(v4 q) { q = aim_short(norm4(q)); const float s = len3(q), a = 2.0f * atan2f(s, W(q)) * (180.0f / PI_); return s > 1e-6f ? scale(xyz0(q), a / s) : _mm_setzero_ps(); }
SI v4 gun_exp(v4 d) { const float a = len3(d); return a > 1e-4f ? aim_qa(X(d) / a, Y(d) / a, Z(d) / a, a) : IDQ; }
SI void gun_quat(const float m[12], v4* q, v4* t)
{
    mat R; R.r[0] = V(m[0], m[4], m[8], 0); R.r[1] = V(m[1], m[5], m[9], 0); R.r[2] = V(m[2], m[6], m[10], 0); R.r[3] = IDQ;
    *q = norm4(m2q(&R)); *t = V(m[3], m[7], m[11], 0);
}

/* ---- the shot ---------------------------------------------------------------------------------------------------------------------- */
/* 0 at 0, 1 after 0.04 s, a half at 0.11 s, back through 0 at 0.24 s, a little past it, still by 0.7 s */
static float gun_kick(float s)
{
    if (!(s > 0) || s > 0.9f) return 0;
    if (s < 0.04f) return sinf(s * (0.5f * PI_ / 0.04f));
    s -= 0.04f;
    return expf(-7.0f * s) * cosf(8.0f * s) * gease((0.86f - s) * 4.0f);
}
static float gun_tension(float s) { return s > 0 && s < 0.085f ? gease(s / 0.014f) * gease((0.085f - s) / 0.04f) : 0; }
static float gun_trigger(float s) { return s >= 0 && s < 0.16f ? gease((0.16f - s) / 0.11f) : 0; }
typedef struct { float tense, wrist, elbow, shoulder, chest, head, trigger; } gun_shot;
/* One shot alone: the whole kick, slow to settle. In a series each one after the first kicks `series` as hard and is over in `back` seconds,
 * so the barrel is on the ring again when the next bolt leaves it; what the last kick has left goes as the next one leaves. His shoulders
 * and head keep the slow shake */
#define GUN_KICK_OVER 0.19f                             /* seconds until a kick alone is down to a third of itself */
static void gun_shots(const gun_live* L, double now, float series, float back, gun_shot* o)
{
    memset(o, 0, sizeof *o);
    if (!(back > 0)) { series = 0.5f; back = 0.1f; }     /* a weapon that does not say */
    series = gcl(series, 0, 1); back = gcl(back, 0.05f, GUN_KICK_OVER);
    for (uint32_t i = 0; i < L->nshot && i < GUN_SHOTS; i++) {
        const float s = (float)(now - L->shot_t[i]), q = gcl(L->shot_s[i], 0, 1), x = s * (1.0f + (GUN_KICK_OVER / back - 1.0f) * q);
        const float left = i ? 1.0f - gease((float)(now - L->shot_t[i - 1]) / 0.02f) : 1.0f;
        const float body = L->shot_k[i] * (1.0f + 0.5f * (series - 1.0f) * q), k = L->shot_k[i] * (1.0f + (series - 1.0f) * q) * left;
        o->tense += k * gun_tension(x); o->trigger += gun_trigger(s);
        o->wrist += k * gun_kick(x - 0.030f); o->elbow += k * gun_kick(x - 0.040f); o->shoulder += k * gun_kick(x - 0.055f);
        o->chest += body * gun_kick(s - 0.068f); o->head += body * gun_kick(s - 0.080f);
    }
    float* f = &o->tense;                               /* fast fire: they add up to a little more than one, never to a lot */
    for (int i = 0; i < 7; i++) f[i] = f[i] > 0 ? f[i] / (1.0f + 0.75f * gcl(f[i] - 1.0f, 0, 10)) : gcl(f[i], -0.3f, 0);
    o->trigger = gcl(o->trigger, 0, 1); o->tense = gcl(o->tense, 0, 1);
}

/* his rig, whatever he wears (pc_gun_model.h) */
static int gun_is_cole(const anim* a)
{
    const pc_gun_rig* his = pc_gun_rig_of(a->tot, a->N);
    return his && aim_hash(a->par, 2 * a->tot) == his->parents;
}
/* ---- the state ------------------------------------------------------------------------------------------------------------------------ */
/* 1 = there is a gun to show. The caller holds s_gun_busy */
static int gun_state(const anim* a, gun_live* L, gun_pose* o)
{
    pc_guns_state* st = &o->st;
    float at[4][4];
    for (int i = 0; i < 4; i++) _mm_storeu_ps(at[i], a->root.r[i]);
    const int game = pc_guns_read(st), show = pc_gun_test(st, at);
    if (!game && !show) return 0;
    if (st->weapon <= 0 || st->weapon >= PC_GUN_COUNT) { L->have = 0; return 0; }
    /* another body on his rig (a film's double) is not him */
    const v4 d = sub4(xyz0(a->root.r[3]), V(st->cole[0], st->cole[1], st->cole[2], 0));
    if (!(len3(d) < 400.0f)) return 0;
    pc_gun_model_his(a->N);
    if (!pc_gun_model_can(-1) || !pc_gun_model_grip(st->weapon)) { L->have = 0; return 0; }           /* (this outfit cannot show the gun) */
    const float dt = gcl((float)(st->time - L->time), 0, 0.1f);
    const float face = atan2f(Y(a->root.r[0]), X(a->root.r[0])) * (180.0f / PI_);
    const v4 C = norm4(MP(a, AIM_CHEST)->q), P = norm4(MP(a, GJ_PELVIS)->q), O = norm4(qmul(conj4(C), MP(a, GJ_RUP)->q));
    if (!L->have || st->time < L->time || st->time - L->time > 0.5 || aim_bad4(L->chest) || aim_bad4(L->pelvis) || aim_bad4(L->other)) {
        L->chest = C; L->pelvis = P; L->way = st->out ? GUN_T_OUT : 0; L->aim = st->out && st->aiming; L->turn = 0; L->swing0 = 0; L->swing = 1; L->yaw = 0;
        L->shots = st->shot_count; L->nshot = 0; L->hurry = 0; L->off = _mm_setzero_ps(); L->have = 1; L->gun = st->weapon; L->grip = 1; L->both = L->way >= GUN_T_OUT;
        L->face = face; L->high = Z(a->root.r[3]); L->up = 0; L->lag[0] = L->lag[1] = L->lagv[0] = L->lagv[1] = 0; L->pace = gcl(st->speed / 350.0f, 0, 1); L->wide = st->grinding || st->balancing || st->in_air; L->other = O;
    } else if (dt > 0) {
        if (L->gun != st->weapon) { L->gun = st->weapon; L->way = 0; L->nshot = 0; L->hurry = 0; L->both = 0; }        /* another gun: out it comes */
        /* out: quicker when he aims already, quickest when a shot has gone off; away: out of the way of a melee swing */
        const float rate = st->out ? (L->hurry ? 4.0f : st->aiming ? 1.7f : 1.0f) : st->away == PC_AWAY_MELEE ? 2.2f : 1.0f;
        L->way = gcl(L->way + (st->out ? dt : -dt) * rate * (pc_gun_model_grip(st->weapon)->two && !L->hurry && st->away != PC_AWAY_MELEE ? 0.78f : 1.0f), 0, GUN_T_OUT);     /* (a long gun is heavy) */
        if (!st->out || L->way >= GUN_T_OUT) L->hurry = 0;
        const int up = st->out && st->aiming && L->way >= GUN_T_GRAB;
        L->aim = gcl(L->aim + (up ? dt / (L->hurry ? 0.06f : 0.13f) : -dt / 0.24f), 0, 1);
        L->chest = norm4(slerp(L->chest, C, gcl(dt / 0.22f, 0, 1)));
        L->pelvis = norm4(slerp(L->pelvis, P, gcl(dt / 0.12f, 0, 1)));
        L->swing = gcl(L->swing + dt / 0.34f, 0, 1);
        L->other = norm4(slerp(L->other, dot4(L->other, O) < 0 ? neg4(O) : O, gcl(dt / 0.25f, 0, 1)));
        L->wide = gcl(L->wide + (st->grinding || st->balancing || st->in_air ? dt : -dt) / 0.3f, 0, 1);
        L->pace += (gcl(st->speed / 350.0f, 0, 1) - L->pace) * gcl(dt / 0.18f, 0, 1);
        /* what he does pushes the springs by how much it changed, then they run in steps of at most 4 ms: alike at every frame rate */
        const float turned = remainderf(face - L->face, 360.0f), rise = gcl((Z(a->root.r[3]) - L->high) / dt, -3000, 3000);
        if (absf(turned) < 120.0f) L->lag[0] = gcl(L->lag[0] - 0.30f * turned, -26, 26);
        if (dt > 0.001f) { L->lagv[1] = gcl(L->lagv[1] - 0.16f * gcl(rise - L->up, -900, 900), -220, 220); L->up = rise; }
        L->face = face; L->high = Z(a->root.r[3]);
        const int n = 1 + (int)(dt / 0.004f); const float h = dt / (float)n;
        for (int i = 0; i < n; i++) for (int k = 0; k < 2; k++) {
            const float w0 = k ? 13.0f : 9.5f;
            L->lagv[k] += h * (-w0 * w0 * L->lag[k] - 2.0f * 0.45f * w0 * L->lagv[k]); L->lag[k] = gcl(L->lag[k] + h * L->lagv[k], -26, 26);
        }
    }
    if (st->shot_count != L->shots) {                   /* new ones: the last of them at its own time, those before it a little earlier */
        uint32_t n = st->shot_count - L->shots;
        if (n > GUN_SHOTS) n = GUN_SHOTS;
        for (uint32_t i = n; i-- > 0;) {
            memmove(L->shot_t + 1, L->shot_t, sizeof(double) * (GUN_SHOTS - 1)); memmove(L->shot_k + 1, L->shot_k, sizeof(float) * (GUN_SHOTS - 1));
            memmove(L->shot_s + 1, L->shot_s, sizeof(float) * (GUN_SHOTS - 1));
            L->shot_t[0] = st->time - gcl(st->shot_age, 0, 10) - 0.03 * i; L->shot_k[0] = gcl(st->shot_strength, 0.15f, 1.5f);
            L->shot_s[0] = L->nshot ? 1.0f - gease(((float)(L->shot_t[0] - L->shot_t[1]) - 0.28f) / 0.32f) : 0.0f;
            if (L->nshot < GUN_SHOTS) L->nshot++;
        }
        L->shots = st->shot_count;
        if (st->out && L->way < GUN_T_OUT) L->hurry = 1;
    }
    L->time = st->time; L->frame = st->frame;
    if (show && g_gun_show_way >= 0) L->way = gcl(g_gun_show_way, 0, GUN_T_OUT);
    if (show && g_gun_show_age >= 0) { L->nshot = 1; L->shot_t[0] = st->time - g_gun_show_age; L->shot_k[0] = 1; L->shot_s[0] = 0; }
    o->dt = dt; o->show = show == 1;      /* (2: the game's own state) */
    o->on = 1; o->way = L->way; o->aim = gease(L->aim);
    o->held = L->way >= GUN_T_GRAB;
    o->where = o->held ? PC_GUN_AT_HAND : PC_GUN_AT_BELT;
    o->fist = gease((L->way - (GUN_T_REACH - 0.07f)) / 0.10f);
    return 1;
}

/* ---- the arm --------------------------------------------------------------------------------------------------------------------------- */
typedef struct { uint16_t ord[AIM_MAXJ]; uint8_t mark[AIM_MAXJ]; uint32_t n; } gun_tree;
/* a hand joint (the left one, or its like on the right) to (q, t) of the character's space, the elbow towards `pole`; 0 = the rig is not as expected */
static int gun_reach_(anim* a, const uint8_t* limb, int32_t hand_, v4 q, v4 t, v4 pole, gun_tree* T)
{
    const int32_t next = hand_ + (GJ_AFTER - GJ_HAND);
    const jnt hand = { q, t, MP(a, hand_)->s }, *l = LP(a, next);
    const jnt after = compose(l, LP(a, hand_), &hand, own_scale(a, next));
    if (!aim_limb(a, limb, next, &after, 1.0f, 0.985f, T->ord, T->n, T->mark)) return 0;
    aim_swivel(a, limb, pole, 1.0f, T->ord, T->n, T->mark);
    return 1;
}
static int gun_reach(anim* a, const uint8_t* limb, v4 q, v4 t, v4 pole, gun_tree* T) { return gun_reach_(a, limb, GJ_HAND, q, t, pole, T); }
static const int32_t s_gun_arm[4] = { GJ_CLAV, GJ_UP, GJ_FORE, GJ_HAND };
SI void gun_keep_(const anim* a, int side, jnt o[4]) { for (int i = 0; i < 4; i++) o[i] = *LP(a, s_gun_arm[i] + side); }      /* side: 0, or GJ_OTHER */
SI void gun_keep(const anim* a, jnt o[4]) { gun_keep_(a, 0, o); }
/* the arm's own turns from `from` to what they are now, by w */
static void gun_mix_(anim* a, int side, const jnt from[4], float w, gun_tree* T)
{
    if (w >= 1.0f) return;
    for (int i = 0; i < 4; i++) {
        jnt* l = LP(a, s_gun_arm[i] + side);
        l->q = norm4(slerp(from[i].q, dot4(from[i].q, l->q) < 0 ? neg4(l->q) : l->q, w)); l->t = lerp(from[i].t, l->t, w); l->s = lerp(from[i].s, l->s, w);
    }
    to_model(a, GJ_CLAV + side);
    aim_below(a, GJ_CLAV + side, T->ord, T->n, T->mark);
}
static void gun_mix(anim* a, const jnt from[4], float w, gun_tree* T) { gun_mix_(a, 0, from, w, T); }
/* the turn that brings direction f to t the short way (both unit) */
static v4 gun_arc(v4 f, v4 t)
{
    const float d = dot3(f, t);
    if (d < -0.9995f) return aim_qa(0, 0, 1, 180);
    const v4 c = cross(f, t);
    return norm4(withw(c, F1(1.0f + d)));
}

/* The gun, the hand and the forearm stay out of his legs, trunk and head: balls along them against tapering sticks (sizes: his mesh).
 * How far the hand should move, in his space: per stick one direction (away from it, and back to where the arm comes from: a gun that lies
 * across his thigh would else be pushed both ways at once), as far as clears every ball */
static v4 gun_off_body(const anim* a, const uint8_t* ib, v4 gq, v4 gt)
{
    enum { STICKS = 6, BALLS = 6 };
    static const float ball[4][4] = { { -6, 0, 7, 3.5f }, { 4, 0, 3, 4 }, { 14, 0, 4, 3.5f }, { 22, 0, 4.7f, 2.5f } };      /* on the gun, cm */
    static const int32_t bone[STICKS][2] = { { 14, 15 }, { 15, 16 }, { 24, 25 }, { 25, 26 }, { GJ_PELVIS, AIM_CHEST }, { AIM_HEAD, AIM_HEAD } };
    static const float fat[STICKS][2] = { { 12.0f, 9.0f }, { 9.0f, 8.0f }, { 12.0f, 9.0f }, { 9.0f, 8.0f }, { 14.0f, 13.0f }, { 8.5f, 9.5f } };
    v4 at[BALLS], moved = _mm_setzero_ps(); float r[BALLS];
    const jnt* H = MP(a, GJ_HAND);
    const v4 Q = norm4(qmul(H->q, gq)), o = add4(H->t, qrot(H->q, gt)), S = MP(a, GJ_UP)->t;
    for (int i = 0; i < 4; i++) { at[i] = add4(o, qrot(Q, V(ball[i][0], ball[i][1], ball[i][2], 0))); r[i] = ball[i][3]; }
    at[4] = H->t; r[4] = 4.0f;
    at[5] = lerp(MP(a, GJ_FORE)->t, H->t, 0.6f); r[5] = 4.0f;
    for (int turn = 0; turn < 3; turn++) {
        v4 sum = _mm_setzero_ps(); float all = 0;
        for (int k = 0; k < STICKS; k++) {
            const v4 A = MP(a, bone[k][0])->t;
            const v4 d = k == STICKS - 1 ? qrot(norm4(qmul(MP(a, AIM_HEAD)->q, conj4(aim_bind_q(ib, AIM_HEAD)))), V(1, 0, 9, 0)) : sub4(MP(a, bone[k][1])->t, A);
            const float dd = dot3(d, d);
            if (!(dd > 1.0f && dd < 1e6f)) continue;
            v4 n[BALLS], u = _mm_setzero_ps(); float l[BALLS], rr[BALLS], most = 0, go = 0;
            for (int i = 0; i < BALLS; i++) {
                const float s = gcl(dot3(sub4(at[i], A), d) / dd, 0, 1);
                rr[i] = fat[k][0] + (fat[k][1] - fat[k][0]) * s + r[i];
                n[i] = sub4(at[i], add4(A, scale(d, s))); l[i] = len3(n[i]);
                const float deep = gcl(rr[i] - l[i], 0, 100);
                if (deep > most) most = deep;
                if (deep > 0) u = add4(u, scale(n[i], deep * deep / (l[i] > 0.01f ? l[i] : 0.01f)));
            }
            if (!(most > 0.02f)) continue;
            const v4 back = norm3or(sub4(S, add4(A, scale(d, 0.5f))), V(0, 0, 1, 0));
            u = norm3or(add4(u, scale(back, 0.5f * most * most)), back);
            for (int i = 0; i < BALLS; i++) {
                const float deep = rr[i] - l[i], nu = dot3(n[i], u), in = nu * nu + rr[i] * rr[i] - l[i] * l[i];
                if (!(deep > 0 && in > 0)) continue;
                const float t = (sqrtf(in) - nu) * gease(deep / 3.0f);
                if (t > go) go = t;
            }
            sum = add4(sum, scale(u, most * go)); all += most;
        }
        if (!(all > 0.02f)) break;
        v4 v = scale(sum, 1.0f / all);
        const float len = len3(v);
        if (!(len > 0.05f)) break;
        if (len > 12.0f) v = scale(v, 12.0f / len);
        for (int i = 0; i < BALLS; i++) at[i] = add4(at[i], i < 5 ? v : scale(v, 0.6f));
        moved = add4(moved, v);
    }
    const float len = len3(moved);
    return len > 14.0f ? scale(moved, 14.0f / len) : len >= 0 ? moved : _mm_setzero_ps();
}

/* the free arm while he aims, whatever the clip does with it (the game holds it out for the bolt, or he scratches his head): it hangs a
 * little behind him, the elbow bent; on a rail and in the air it goes out to the side. The clip's quick motion, his turns, his landings and
 * the shot move it. The hand is the rest pose's */
static void gun_free_arm(anim* a, const uint8_t* ib, const gun_live* L, const gun_shot* K, float now, float w, gun_tree* T)
{
    uint16_t js[80]; v4 was[80]; uint32_t n = 0;
    const uint32_t N = a->N;
    aim_below(a, GJ_RUP, T->ord, T->n, T->mark);
    for (uint32_t j = 0; j < N && n < 80; j++) if (j == GJ_RUP || T->mark[j]) { js[n] = (uint16_t)j; was[n++] = LP(a, j)->q; }
    const v4 C = norm4(MP(a, AIM_CHEST)->q), face = qrot(norm4(qmul(C, conj4(aim_bind_q(ib, AIM_CHEST)))), V(1, 0, 0, 0));
    if (X(face) * X(face) + Y(face) * Y(face) < 0.02f) return;
    v4 quick = gun_log(qmul(norm4(qmul(conj4(C), MP(a, GJ_RUP)->q)), conj4(L->other)));     /* (in the chest's space) */
    const float ql = len3(quick);
    quick = scale(quick, ql > 14.0f ? 0.6f * 14.0f / ql : 0.6f);
    const v4 F = qmul(gyaw(atan2f(Y(face), X(face)) * (180.0f / PI_) + 0.6f * L->lag[0]), IDQ);
    const float k = gease(L->wide), br = 0.02f * sinf(now * (2.0f * PI_ * 0.27f)), sw = 0.015f * sinf(now * (2.0f * PI_ * 0.19f) + 2.0f);
    const float still = 1.0f - gcl(L->pace, 0, 1);         /* standing the elbow is bent, not hanging */
    const v4 up = lerp(V(-0.22f - 0.12f * still + sw, -0.30f - 0.10f * K->chest, -0.93f, 0), V(-0.12f, -0.80f, -0.58f + 0.15f * K->chest, 0), k);
    const v4 fo = lerp(V(0.42f + 0.33f * still + br + 0.008f * L->lag[1], -0.10f + 0.12f * still - 0.12f * K->chest, -0.90f + 0.25f * still, 0), V(0.38f, -0.66f, -0.64f + 0.02f * L->lag[1], 0), k);
    for (uint32_t i = 0; i < n; i++) {                      /* the rest pose's own turns */
        const int32_t p = parent(a, js[i]);
        if (p < 0 || (uint32_t)p >= N) continue;
        const int f = js[i] - GJ_RINDEX, curl = f >= 0 && f < 15 && (f & 3) < 3 ? 26 + 5 * (f & 3) : 0;       /* a hand at ease, half closed */
        LP(a, js[i])->q = norm4(qmul(qmul(conj4(aim_bind_q(ib, p)), aim_bind_q(ib, js[i])), aim_qa(0, 0, 1, -(float)curl)));
    }
    to_model(a, GJ_RUP); aim_below(a, GJ_RUP, T->ord, T->n, T->mark);
    aim_turn(a, GJ_RUP, gun_arc(norm3or(sub4(MP(a, GJ_RFORE)->t, MP(a, GJ_RUP)->t), V(0, 0, -1, 0)), norm3or(qrot(F, up), V(0, 0, -1, 0))), T->ord, T->n, T->mark);
    aim_turn(a, GJ_RFORE, gun_arc(norm3or(sub4(MP(a, GJ_RHAND)->t, MP(a, GJ_RFORE)->t), V(0, 0, -1, 0)), norm3or(qrot(F, fo), V(0, 0, -1, 0))), T->ord, T->n, T->mark);
    { const v4 d = norm3or(sub4(MP(a, GJ_RHAND)->t, MP(a, GJ_RFORE)->t), V(0, 0, -1, 0)); aim_turn(a, GJ_RHAND, aim_qa(X(d), Y(d), Z(d), -45), T->ord, T->n, T->mark); }   /* the palm to his side */
    if (ql > 0.01f) aim_turn(a, GJ_RUP, norm4(qmul(C, qmul(gun_exp(quick), conj4(C)))), T->ord, T->n, T->mark);
    for (uint32_t i = 0; i < n; i++) { v4* q = &LP(a, js[i])->q; *q = norm4(slerp(was[i], dot4(was[i], *q) < 0 ? neg4(*q) : *q, w)); }
    to_model(a, GJ_RUP); aim_below(a, GJ_RUP, T->ord, T->n, T->mark);
}

/* from one place against his chest to another, w of the way, round him and never through him: its line and its place as angles about his chest, left of him
 * and right of him being two ways. `near_`: which way round the second one is meant (degrees, + = left) */
static void gun_round(v4* Q, v4* at, v4 Qa, v4 ata, float near_, float w, v4 chest, v4 mid)
{
    float e[2][6];
    for (int i = 0; i < 2; i++) {
        const v4 q = norm4(qmul(conj4(chest), i ? Qa : *Q)), p = qrot(conj4(chest), sub4(i ? ata : *at, mid)), x = qrot(q, V(1, 0, 0, 0)), y = qrot(q, V(0, 1, 0, 0));
        e[i][0] = atan2f(Y(x), X(x)) * (180.0f / PI_); e[i][1] = asinf(gcl(Z(x), -1, 1)) * (180.0f / PI_);
        const v4 flat = qrot(gyaw(e[i][0]), V(0, 1, 0, 0)), up = cross(x, flat);
        e[i][2] = atan2f(dot3(y, up), dot3(y, flat)) * (180.0f / PI_);
        e[i][3] = atan2f(Y(p), X(p)) * (180.0f / PI_); e[i][4] = sqrtf(X(p) * X(p) + Y(p) * Y(p)); e[i][5] = Z(p);
        e[i][3] -= 360.0f * floorf((e[i][3] + 120.0f) / 360.0f);           /* (his left hand: -120 .. 240) */
    }
    e[1][0] += 360.0f * floorf((near_ - e[1][0]) / 360.0f + 0.5f); e[1][2] -= 360.0f * floorf((e[1][2] - e[0][2]) / 360.0f + 0.5f);
    for (int k = 0; k < 6; k++) e[0][k] += (e[1][k] - e[0][k]) * w;
    *Q = norm4(qmul(chest, qmul(gyaw(e[0][0]), qmul(gpitch(e[0][1]), aim_qa(1, 0, 0, e[0][2])))));
    const float s = e[0][3] * (PI_ / 180.0f);
    *at = add4(mid, qrot(chest, V(e[0][4] * cosf(s), e[0][4] * sinf(s), e[0][5], 0)));
}
/* 2 to 4 for a long gun. Where it is comes first: on his back, across his body with the muzzle down (standing) or up (running), over his other shoulder; between
 * them it goes its own smooth way. Then both arms reach for its handles, so his hands and the gun cannot come apart. Round behind his left, where his other
 * arm would have to go through him, that hand lets go and he holds it with one.
 * `rel`: the aim against his chest (degrees, + = to his left) */
static float s_gun_hips;                                 /* (for the log) */
/* how far the wrist of his other hand has to be from its shoulder to hold the front handle of a gun that is there, less what the arm has (cm; + = too far) */
static float gun_short(const anim* a, const pc_gun_grip* g, v4 Q, v4 at, v4 chest, v4 gq, v4 gt)
{
    const v4 S = MP(a, GJ_RUP)->t, rq = norm4(qmul(gq, aim_qa(0, 1, 0, 180))), e = qrot(conj4(Q), sub4(add4(S, qrot(chest, V(3, -5, -21, 0))), at));
    const float elbow[3] = { X(e), Y(e), Z(e) }; float m[12];
    pc_gun_other(g->fore, g->knob, g->pins.hammer, elbow, 99.0f, m);
    v4 xq, xt; gun_quat(m, &xq, &xt);
    const v4 ht = add4(add4(at, qrot(Q, xt)), qrot(norm4(qmul(Q, xq)), qrot(conj4(rq), gt)));
    return len3(sub4(ht, S)) - 0.94f * (len3(sub4(MP(a, GJ_RFORE)->t, S)) + len3(sub4(MP(a, GJ_RHAND)->t, MP(a, GJ_RFORE)->t)));
}
static int gun_two(anim* a, const uint8_t* p15, const uint8_t* ib, const pc_gun_grip* g, gun_live* L, gun_pose* o, const gun_shot* K, v4 dir, v4 aimp, v4 sky, float rel, float swing, float b, int settled, float now, gun_tree* T)
{
    const uint8_t *left = p15 + 4, *right = p15 + 84;
    if (RH(right + 2) != GJ_RUP || RH(right + 4) != GJ_RFORE || RH(right + 6) != GJ_RHAND || RH(right + 8) != GJ_RAFTER || !aim_in(a, g->hang)) return 0;
    const float w = o->aim, pace = gcl(L->pace, 0, 1), slow = 1.0f - pace;
    v4 gq, gt; gun_quat(g->hand, &gq, &gt);                  /* gun -> left hand joint */
    const v4 bc = aim_bind_q(ib, AIM_CHEST); v4 chest = norm4(qmul(MP(a, AIM_CHEST)->q, conj4(bc)));
    v4 Q = IDQ, at = _mm_setzero_ps();
    if (o->held) {
        /* a: carried. Against his chest, so it goes with his breath and his steps; it trails his turns and dips on a landing */
        const float up = gease(pace), s1 = sinf(now * (2.0f * PI_ * 0.27f)), s2 = sinf(now * (2.0f * PI_ * 0.171f) + 1.3f);
        v4 mid = scale(add4(MP(a, GJ_UP)->t, MP(a, GJ_RUP)->t), 0.5f);
        const float yaw = -58.0f - 8.0f * up + 0.5f * L->lag[0], pitch = -34.0f + 62.0f * up + slow * (1.2f * s1 + 0.6f * s2) + 0.5f * L->lag[1];
        Q = norm4(qmul(chest, qmul(gyaw(yaw), qmul(gpitch(pitch), aim_qa(1, 0, 0, -18.0f + 6.0f * up)))));
        at = add4(mid, qrot(chest, add4(V(19.0f - 1.0f * up, 9.0f + 1.0f * up, -23.0f - 5.0f * up + slow * 0.4f * s1 + 0.12f * L->lag[1], 0), scale(V(0, 1, 0, 0), 0.05f * L->lag[0]))));
        /* b: at the shoulder, on the line to the reticle */
        if (w > 1e-4f) {
            const v4 ad = swing != 0 ? norm3(qrot(gyaw(swing), dir)) : dir;
            const v4 level = norm3or(cross(sky, ad), V(0, 1, 0, 0)), over = norm3or(cross(ad, level), sky);
            aim_turn(a, GJ_RCLAV, aim_qa(X(over), Y(over), Z(over), 12.0f * w), T->ord, T->n, T->mark);      /* both shoulders come round the gun */
            aim_turn(a, GJ_CLAV, norm4(qmul(aim_qa(X(over), Y(over), Z(over), -6.0f * w), aim_qa(X(ad), Y(ad), Z(ad), 7.0f * w))), T->ord, T->n, T->mark);
            const v4 butt = V(g->butt[0], g->butt[1], g->butt[2], 0), mz = V(g->muzzle[0], g->muzzle[1], g->muzzle[2], 0);
            v4 S = MP(a, GJ_UP)->t; float into = 0;
            /* The stock goes over the shoulder that the game's camera looks past, so there the gun is seen (his right one: nine tenths of it; four at his
             * left cheek, behind his head). Down the shoulder comes forward, and the stock rises off it */
            const float low = gcl(asinf(gcl(-Z(ad), -1, 1)) * (180.0f / PI_) / 35.0f, 0, 1.3f), sd = gease(L->side), on = 6.0f + sd * (6.0f - 4.0f * low), high = 7.0f + sd * (10.0f * low - 5.0f), aside = -6.0f - 22.0f * sd;
            const int fresh = w < 0.05f || !(L->one >= 0 && L->one <= 1 && L->into >= 0 && L->into <= 20);
            {
                /* The game has him stand with his other side back, 65 degrees off the aim: from there that arm does not reach the front handle. He
                 * turns into the gun as far as it takes: first the back, his head staying where it looks, then that shoulder and the gun a little to it */
                const mat G = maxes(ad, norm3or(cross(sky, ad), level)); const v4 Q0 = norm4(m2q(&G));
                const v4 a0 = sub4(add4(S, add4(scale(ad, on), add4(scale(level, aside), scale(over, high)))), qrot(Q0, butt));
                const float need_ = rel < 40.0f ? gcl(gun_short(a, g, Q0, a0, chest, gq, gt) + 2.0f, 0, 20) * (1.0f - gease((rel - 8.0f) / 32.0f)) : 0.0f;
                L->into = into = fresh || o->show ? need_ : L->into + gcl(need_ - L->into, -90.0f * o->dt, 90.0f * o->dt);
                if (into > 0.01f) {
                    const float back = 24.0f * gcl(into / 16.0f, 0, 1) * w;
                    for (int i = 0; i < 3; i++) aim_turn(a, s_aim_spine[i], gyaw(back / 3.0f), T->ord, T->n, T->mark);
                    aim_turn(a, s_aim_neck[0], gyaw(-back), T->ord, T->n, T->mark);
                    aim_turn(a, GJ_RCLAV, aim_qa(X(over), Y(over), Z(over), 14.0f * gcl(into / 14.0f, 0, 1) * w), T->ord, T->n, T->mark);
                    chest = norm4(qmul(MP(a, AIM_CHEST)->q, conj4(bc))); S = MP(a, GJ_UP)->t; mid = scale(add4(S, MP(a, GJ_RUP)->t), 0.5f); rel -= back;
                }
            }
            { const float to = o->st.amp && !o->show ? 1.0f : gease((rel - 8.0f) / 45.0f); L->one = fresh || o->show ? to : L->one + gcl(to - L->one, -o->dt / 0.2f, o->dt / 0.2f); }
            const float len = len3(sub4(MP(a, GJ_FORE)->t, S)) + len3(sub4(MP(a, GJ_HAND)->t, MP(a, GJ_FORE)->t)), one = L->one;
            const v4 in = add4(S, add4(scale(ad, on - 3.5f * K->elbow - 0.6f * K->tense - 0.20f * into), add4(scale(level, aside + 0.12f * s2 - 0.12f * into), scale(over, high + 0.2f * s1 + 1.5f * K->shoulder))));     
            const v4 out = add4(S, add4(scale(ad, 0.66f * len - 9.0f * K->elbow), scale(over, 3.0f)));          /* the handle, held in one hand */
            v4 f = ad, Qa = IDQ, ata = in;
            for (int i = 0; i < 3; i++) {
                const mat G = maxes(f, norm3or(cross(sky, f), level));
                Qa = norm4(m2q(&G)); ata = lerp(sub4(in, qrot(Qa, butt)), out, one);
                if (swing != 0) break;
                const v4 d = sub4(aimp, add4(ata, qrot(Qa, mul4(mz, V(0, 1, 1, 0)))));
                if (len3(d) > 90.0f) f = norm3(d);
            }
            o->exact = settled && w >= 1.0f && b <= 0 && swing == 0 && K->wrist == 0 && K->tense == 0 && len3(sub4(aimp, ata)) > 250.0f;
            if (K->wrist != 0) { Qa = norm4(qmul(Qa, gpitch((5.5f + 23.5f * one) * K->wrist))); ata = lerp(sub4(in, qrot(Qa, butt)), out, one); }       /* it turns about his shoulder */
            if (w < 1.0f) gun_round(&Q, &at, Qa, ata, rel, w, chest, mid); else { Q = Qa; at = ata; }
        }
    }
    /* c: on his back, and the pack's way there: up over his shoulder */
    if (b > 1e-4f) {
        float bm[12]; if (!pc_gun_model_belt(ib, g, bm)) return 0;
        v4 bq, bt; gun_quat(bm, &bq, &bt);
        const jnt *H = MP(a, g->hang), *W = MP(a, PC_GUN_BACK);      /* it hangs on his pack; its way there goes by his chest */
        const v4 on = norm4(qmul(W->q, conj4(aim_bind_q(ib, PC_GUN_BACK)))), o0 = W->t;
        v4 Qb = norm4(qmul(H->q, bq)), atb = add4(H->t, qrot(H->q, mul4(bt, H->s)));
        if (o->held && g->nway > 1) {
            const float s = gcl((o->way - GUN_T_GRAB) / (GUN_T_OUT - GUN_T_GRAB) / 0.85f, 0, 1), x = (1.0f - gease(s)) * (float)(g->nway - 1), fr = x - floorf(x);
            const int i = (int)x, k = i + 1 < g->nway ? i + 1 : i;
            const v4 qi = _mm_loadu_ps(g->way_q[i]), qk = _mm_loadu_ps(g->way_q[k]);
            const v4 ti = lerp(V(g->way_t[i][0], g->way_t[i][1], g->way_t[i][2], 0), V(g->way_t[k][0], g->way_t[k][1], g->way_t[k][2], 0), fr);
            const v4 Qw = qmul(on, norm4(slerp(qi, dot4(qi, qk) < 0 ? neg4(qk) : qk, fr))), atw = add4(o0, qrot(on, ti));
            const float keep = gease(1.0f - s);              /* (the way ends where it hangs in his rest pose) */
            Qb = norm4(slerp(Qw, dot4(Qw, Qb) < 0 ? neg4(Qb) : Qb, x > (float)(g->nway - 2) ? keep * (x - (float)(g->nway - 2)) : 0.0f)); atb = lerp(atw, atb, x > (float)(g->nway - 2) ? x - (float)(g->nway - 2) : 0.0f);
        }
        const v4 pole = qrot(on, V(-0.35f, 0.9f, 0.45f, 0));
        if (!o->held) {                                      /* the empty hand goes there, or comes back */
            jnt was[4]; gun_keep(a, was);
            const v4 hq = norm4(qmul(Qb, conj4(gq)));
            if (!gun_reach(a, left, hq, sub4(atb, qrot(hq, gt)), pole, T)) return 0;
            gun_mix(a, was, b, T);
        } else { Q = norm4(slerp(Q, dot4(Q, Qb) < 0 ? neg4(Qb) : Qb, b)); at = lerp(at, atb, b); }
    }
    const float dt = o->dt;
    if (!o->held) { L->both = gcl(L->both - dt / 0.12f, 0, 1); L->grip = 1; return 1; }
    if (b < 1.0f && L->both > 0) {
        /* While he comes round to an aim, and at some steps of a run, his other shoulder is too far behind: the gun gives way towards it, so that hand need not let go */
        const v4 S = MP(a, GJ_RUP)->t; const float arm = len3(sub4(MP(a, GJ_RFORE)->t, S)) + len3(sub4(MP(a, GJ_RHAND)->t, MP(a, GJ_RFORE)->t));
        const v4 ft = add4(at, qrot(Q, V(g->fore[0], g->fore[1], g->fore[2], 0)));
        const float far_ = gun_short(a, g, Q, at, chest, gq, gt) - 0.05f * arm, give = gcl(far_, 0, 24) * (1.0f - gease(L->one * w)) * (1.0f - b) * gease(L->both);
        if (give > 0) { at = add4(at, scale(norm3or(sub4(S, ft), V(0, 0, 0, 0)), give)); if (give > 0.3f) o->exact = 0; }
    }
    {
        const v4 hq = norm4(qmul(Q, conj4(gq)));
        const v4 pole = lerp(qrot(chest, lerp(V(-0.25f, 0.75f, -0.62f, 0), V(0.3f, 0.6f, -0.75f, 0), w * gease(L->side) * (1.0f - L->one))), qrot(chest, V(-0.35f, 0.9f, 0.45f, 0)), b);
        if (!gun_reach(a, left, hq, sub4(at, qrot(hq, gt)), norm3or(pole, V(0, 0, -1, 0)), T)) return 0;
        const jnt* H = MP(a, GJ_HAND);                       /* where the hand has it (it may have been too far) */
        Q = norm4(qmul(H->q, gq)); at = add4(H->t, qrot(H->q, gt));
    }
    /* his other hand: the mirror image of the first one's hold, on the handle at `fore`; and after a shot it works the bolt, if there is one */
    if (w > 1e-4f && L->both < 1.0f) gun_free_arm(a, ib, L, K, now, w, T);
    {
        const v4 S = MP(a, GJ_RUP)->t, rq = norm4(qmul(gq, aim_qa(0, 1, 0, 180)));      /* gun -> right hand joint, on the first handle */
        const v4 e = qrot(conj4(Q), sub4(add4(S, qrot(chest, V(3, -5, -21, 0))), at));     /* about where his elbow is */
        const float elbow[3] = { X(e), Y(e), Z(e) }; float X_[12];
        const int busy = pc_gun_other(g->fore, g->knob, g->pins.hammer, elbow, o->st.shot_count && !o->show ? gcl(o->st.shot_age, 0, 99) : 99.0f, X_);
        v4 xq, xt; gun_quat(X_, &xq, &xt);
        const v4 Qx = norm4(qmul(Q, xq)), hq = norm4(qmul(Qx, conj4(rq))), ht = add4(add4(at, qrot(Q, xt)), qrot(Qx, qrot(conj4(rq), gt)));
        const float len = len3(sub4(MP(a, GJ_RFORE)->t, S)) + len3(sub4(MP(a, GJ_RHAND)->t, MP(a, GJ_RFORE)->t)), far_ = len3(sub4(ht, S)) / (len > 1.0f ? len : 1.0f);
        const int had = L->grip;
        if (!(far_ < (L->grip || busy ? 1.06f : 0.99f))) L->grip = 0; else L->grip = 1;
#ifndef PC_GUN_POSE_TEST
        static int n_; if (L->grip != had || ++n_ % 30 == 0) { static int s_say = -1; if (s_say < 0) { const char* e = getenv("PS3_PC_GUNS_LOG"); s_say = e && atoi(e) > 1; }
            if (s_say) fprintf(stderr, "[gun-pose] the front handle %s: %.2f arms away, the aim %.0f degrees off his chest, %.0f off his hips, aimed %.2f\n", L->grip ? "held" : "let go", (double)far_, (double)rel, (double)s_gun_hips, (double)w); }
#endif
        const float to = L->grip && (!o->st.amp || o->show) ? 1.0f - gease(b / 0.55f) : 0.0f;      /* (with the Amp in it that hand has the Amp to put away: his own clip does it) */
        L->both = o->show || L->both == to ? to : gcl(L->both < to ? L->both + dt / 0.18f : L->both - dt / 0.14f, L->both < to ? 0 : to, L->both < to ? to : 1);
        const float k = gease(L->both);
        if (k > 1e-3f) {
            jnt was[4]; gun_keep_(a, GJ_OTHER, was);
            if (!gun_reach_(a, right, GJ_RHAND, hq, ht, norm3or(qrot(chest, V(-0.1f, -0.55f, -0.83f, 0)), V(0, 0, -1, 0)), T)) return 0;
            gun_mix_(a, GJ_OTHER, was, k, T);
        }
    }
    return 1;
}

/* `limb`: the left arm's 80 bytes of op 15 */
static int gun_layer(anim* a, const uint8_t* p15, const uint8_t* ib, gun_live* L, gun_pose* o)
{
    const pc_gun_grip* g = pc_gun_model_grip(o->st.weapon);
    const uint8_t* limb = p15 + 4;
    if (!g || RH(limb + 2) != GJ_UP || RH(limb + 4) != GJ_FORE || RH(limb + 6) != GJ_HAND || RH(limb + 8) != GJ_AFTER) return 0;
    gun_tree T; T.n = aim_order(a, T.ord);
    if (T.n != a->tot) return 0;
    const pc_guns_state* st = &o->st;
    const float w = o->aim, now = (float)fmod(st->time, 1000.0);
    gun_shot K; gun_shots(L, st->time, st->kick_series, st->kick_back, &K);
    o->trigger = K.trigger;
    v4 gq, gt; gun_quat(g->hand, &gq, &gt);                  /* gun -> hand joint */

    /* where: the reticle's point in his own space (his root's axes made square and unit first) */
    mat R = mortho(&a->root);
    const v4 to = sub4(V(gcl(st->reticle[0], -1e6f, 1e6f), gcl(st->reticle[1], -1e6f, 1e6f), gcl(st->reticle[2], -1e6f, 1e6f), 0), xyz0(a->root.r[3]));
    v4 aimp = V(dot3(to, R.r[0]), dot3(to, R.r[1]), dot3(to, R.r[2]), 0);
    const v4 sky = norm3or(V(Z(R.r[0]), Z(R.r[1]), Z(R.r[2]), 0), V(0, 0, 1, 0));   /* the world's up */
    const v4 mid = scale(add4(MP(a, GJ_UP)->t, MP(a, GJ_RUP)->t), 0.5f);
    v4 dir = sub4(aimp, mid);
    if (len3(dir) < 60.0f || !(len3(dir) < 1e7f)) {          /* too near to have a direction: the angles */
        dir = qrot(qmul(gyaw(gcl(st->aim_yaw, -180, 180)), gpitch(gcl(st->aim_pitch, -89, 89))), V(1, 0, 0, 0));
        aimp = add4(mid, scale(dir, 1000.0f));
    }
    /* Somebody who walks through the reticle close by brings the point near in one frame, and from his shoulders that is another direction.
     * The camera's own direction is followed at once; what the near point adds to it is bounded, and comes quickly to the arm and slowly to
     * the chest: a passer-by does not throw him about */
    float far_off = len3(dir), chest_off = 0;
    int settled = 1;
    dir = norm3(dir);
    {
        const v4 cw = V(gcl(st->cam_ahead[0], -2, 2), gcl(st->cam_ahead[1], -2, 2), gcl(st->cam_ahead[2], -2, 2), 0);
        const v4 cam = V(dot3(cw, R.r[0]), dot3(cw, R.r[1]), dot3(cw, R.r[2]), 0);
        const float cl = len3(cam);
        if (o->show || !(cl > 0.5f && cl < 2.0f) || w <= 0) L->parok = 0;
        else {
            const float cy0 = atan2f(Y(cam), X(cam)) * (180.0f / PI_), cp0 = asinf(gcl(Z(cam) / cl, -1, 1)) * (180.0f / PI_);
            const float dy = gcl(remainderf(atan2f(Y(dir), X(dir)) * (180.0f / PI_) - cy0, 360.0f), -34, 34);
            const float dp = gcl(asinf(gcl(Z(dir), -1, 1)) * (180.0f / PI_) - cp0, -24, 24), dn = 1.0f / gcl(far_off, 60.0f, 1e6f);
            if (!L->parok || !(absf(L->par[0]) <= 34.0f && absf(L->par[1]) <= 24.0f && absf(L->parc) <= 34.0f && L->near >= 0 && L->near <= 1)) {
                L->par[0] = L->parc = dy; L->par[1] = dp; L->near = dn; L->parok = 1;
            } else {
                const float k = 1.0f - expf(-o->dt / 0.09f), kc = 1.0f - expf(-o->dt / 0.30f);
                L->par[0] += (dy - L->par[0]) * k; L->par[1] += (dp - L->par[1]) * k; L->near += (dn - L->near) * k;
                L->parc += (dy - L->parc) * kc;
            }
            settled = absf(L->par[0] - dy) < 0.1f && absf(L->par[1] - dp) < 0.1f && absf(L->near - dn) < 1e-4f;
            chest_off = L->parc - L->par[0];
            dir = qrot(qmul(gyaw(cy0 + L->par[0]), gpitch(gcl(cp0 + L->par[1], -89, 89))), V(1, 0, 0, 0));
            far_off = 1.0f / gcl(L->near, 1e-6f, 1.0f);
            aimp = add4(mid, scale(dir, far_off));
        }
    }
    const float yaw = atan2f(Y(dir), X(dir)) * (180.0f / PI_), pitch = asinf(gcl(Z(dir), -1, 1)) * (180.0f / PI_);
    if (g->two) {                                        /* the game looks past his right shoulder on foot, past the left one on some wires */
        const v4 cw = sub4(V(gcl(st->cam_eye[0], -1e6f, 1e6f), gcl(st->cam_eye[1], -1e6f, 1e6f), gcl(st->cam_eye[2], -1e6f, 1e6f), 0), xyz0(a->root.r[3])), c = sub4(V(dot3(cw, R.r[0]), dot3(cw, R.r[1]), dot3(cw, R.r[2]), 0), mid);
        const float left = dot3(c, norm3or(cross(sky, dir), V(0, 1, 0, 0))), to_ = !L->parok || !(absf(left) < 2000.0f) ? 1.0f : left > 14.0f ? 0.0f : left < -14.0f ? 1.0f : L->side > 0.5f ? 1.0f : 0.0f;
        L->side = w < 0.05f || !(L->side >= 0 && L->side <= 1) ? to_ : L->side + gcl(to_ - L->side, -o->dt / 0.35f, o->dt / 0.35f);
    }

    /* 1: chest and head. The left arm reaches from a little across his chest to behind his left side, the chest turns most of the way,
     * so every direction is in reach one way round or the other: the aim is followed from -155 to 205 degrees off his pelvis (12 more
     * before he changes over: no flicker straight behind). When he changes over, the arm goes the other way round his front */
    const v4 bp = aim_bind_q(ib, GJ_PELVIS), bc = aim_bind_q(ib, AIM_CHEST), bh = aim_bind_q(ib, AIM_HEAD);
    const v4 pf = qrot(norm4(qmul(L->pelvis, conj4(bp))), V(1, 0, 0, 0));
    const float py = X(pf) * X(pf) + Y(pf) * Y(pf) > 0.05f ? gcl(atan2f(Y(pf), X(pf)) * (180.0f / PI_), -100, 100) : 0.0f;
    float rel = yaw - py;
    rel -= 360.0f * floorf((rel + 155.0f) / 360.0f);          /* -155 .. 205 */
    if (w > 0) {
        if (L->turn > 0 && rel < -143.0f) rel += 360.0f; else if (L->turn < 0 && rel > 193.0f) rel -= 360.0f;
        const int side = rel > 90 ? 1 : rel < -90 ? -1 : 0;
        if (absf(rel - L->yaw) > 180.0f && L->aim > 0.05f) { const float left = L->swing0 * (1.0f - gease(L->swing)); L->swing0 = gcl(L->yaw - rel + left, -400, 400); L->swing = 0; }
        L->turn = side; L->yaw = rel;
    } else { L->turn = 0; L->swing = 1; }
    const float swing = L->swing0 * (1.0f - gease(L->swing)), aimed = rel + swing;
    /* one hand: his gun's shoulder comes forward. Both: the other one, to the gun's front */
    const float cy = py + 94.0f * tanhf((aimed + chest_off + (g->two ? 46.0f - 16.0f * gease(L->side) : -54.0f)) / 94.0f), cp = 30.0f * tanhf((g->two ? 0.62f : 0.42f) * pitch / 30.0f);
    /* how much of the arm is the holster's: all of it from the reach to the grab, then less */
    const float b = o->way <= 0 || o->way >= GUN_T_OUT ? 0.0f : o->way < GUN_T_GRAB ? gease(o->way / GUN_T_REACH)
                                                               : 1.0f - gease(((o->way - GUN_T_GRAB) / (GUN_T_OUT - GUN_T_GRAB) - 0.35f) / 0.65f);
    if (b > 1e-4f) aim_turn(a, AIM_CHEST, norm4(slerp(IDQ, qmul(gyaw(7), qmul(aim_qa(1, 0, 0, -4), gpitch(-5))), b)), T.ord, T.n, T.mark);
    if (w > 1e-4f) {
        const float still = (1.0f - gcl(L->pace, 0, 1)) * (1.0f - gease(L->wide));      /* he stands: into the shot a little, chin to the sights */
        v4 want = qmul(gyaw(cy), qmul(gpitch(cp - 2.0f - 5.0f * still), bc));
        want = qmul(norm4(qmul(want, conj4(L->chest))), MP(a, AIM_CHEST)->q);      /* the clip's quick motion stays on it */
        if (K.chest != 0) want = qmul(gyaw(cy), qmul(gpitch(6.0f * K.chest), qmul(gyaw(9.0f * K.chest), qmul(gyaw(-cy), want))));
        /* the weapon's kick_body: his shoulders go back and the gun's side up. From behind, where he hides the gun, this is what is seen */
        const float body = gcl(st->shot_body, 0, 8), ay = aimed + py;
        if (body > 0 && K.chest != 0) want = qmul(gyaw(ay), qmul(qmul(aim_qa(1, 0, 0, body * K.chest), gpitch(0.7f * body * K.chest)), qmul(gyaw(-ay), want)));
        static const float share[3] = { 0.3f, 0.33f, 0.37f };
        aim_chain(a, s_aim_spine, share, norm4(want), w, T.ord, T.n, T.mark);
        const float hy = gcl(aimed + 0.7f * chest_off + py, cy - 72.0f, cy + 72.0f), hp = gcl(pitch, -48, 48);
        const v4 head = qmul(gyaw(hy), qmul(gpitch(hp - 5.0f * still + (1.6f * body - 2.5f) * K.head), qmul(aim_qa(1, 0, 0, 5.0f + 4.0f * still + body * K.head), bh)));   /* (a little towards the gun) */
        aim_chain(a, s_aim_neck, s_aim_neck_share, norm4(head), 0.88f * w, T.ord, T.n, T.mark);
    }

    s_gun_hips = aimed;
    if (g->two) { if (!gun_two(a, p15, ib, g, L, o, &K, dir, aimp, sky, aimed + py - cy, swing, b, settled, now, &T)) return 0; }
    else {
    /* 2: the arm. Carried: the clip's arm, the elbow a little bent so that the barrel looks ahead and down, clear of the leg; breath and
     * sway; it trails a quick turn and dips on a landing. Then the aim on it */
    const float c = o->held ? 1.0f - b : 0.0f;
    if (c > 1e-3f) {
        const float s1 = sinf(now * (2.0f * PI_ * 0.27f)), s2 = sinf(now * (2.0f * PI_ * 0.171f) + 1.3f), s3 = sinf(now * (2.0f * PI_ * 0.113f) + 0.4f);
        const float slow = 1.0f - gcl(L->pace, 0, 1);     /* running, the clip has motion enough */
        const v4 u = norm3or(sub4(MP(a, GJ_FORE)->t, MP(a, GJ_UP)->t), V(0, 0, -1, 0));
        const v4 ahead = qrot(norm4(qmul(MP(a, GJ_PELVIS)->q, conj4(bp))), V(1, 0, 0, 0));
        const v4 hinge = norm3or(cross(u, ahead), V(0, -1, 0, 0));      /* + brings the forearm forward */
        const v4 out = gun_exp(scale(norm3or(cross(u, V(0, 1, 0, 0)), V(1, 0, 0, 0)), c * (4.0f * slow + 0.5f * s2)));
        aim_turn(a, GJ_UP, qmul(gyaw(c * 0.55f * L->lag[0]), qmul(out, gun_exp(scale(hinge, c * (0.45f * L->lag[1] - 3.0f * slow))))), T.ord, T.n, T.mark);
        aim_turn(a, GJ_FORE, qmul(gyaw(c * 0.45f * L->lag[0]), gun_exp(scale(hinge, c * (slow * (20.0f + 1.3f * s1) + 0.55f * L->lag[1])))), T.ord, T.n, T.mark);
        aim_turn(a, GJ_HAND, qmul(gyaw(c * slow * (1.6f * s3 + 0.35f * L->lag[0])), gun_exp(scale(hinge, c * slow * (4.0f + 1.5f * s2)))), T.ord, T.n, T.mark);
    }
    jnt carry[4]; gun_keep(a, carry);
    if (w > 1e-4f) {
        const v4 ad = swing != 0 ? norm3(qrot(gyaw(swing), dir)) : dir;
        const v4 level = norm3or(cross(sky, ad), V(0, 1, 0, 0)), up = norm3or(cross(ad, level), sky);   /* his left of the aim; its up */
        const float across = gease((aimed + py - cy + 60.0f) / 70.0f);         /* 0: he aims across his own chest */
        /* the collar bone gives a share of a high, low or far-back aim, and brings the shoulder forward (not across his own chest) */
        const v4 rest = qrot(qmul(gyaw(cy), gpitch(cp)), V(0.80f, 0.58f, -0.15f, 0));
        aim_turn(a, GJ_CLAV, norm4(qmul(aim_qa(X(up), Y(up), Z(up), -8.0f * across), slerp(IDQ, gun_arc(norm3(rest), ad), 0.16f))), T.ord, T.n, T.mark);
        const v4 S = MP(a, GJ_UP)->t;
        const float len = len3(sub4(MP(a, GJ_FORE)->t, S)) + len3(sub4(MP(a, GJ_HAND)->t, MP(a, GJ_FORE)->t));
        const float breath = sinf(now * (2.0f * PI_ * 0.27f)), wander = sinf(now * (2.0f * PI_ * 0.171f) + 1.3f);
        v4 at = add4(S, scale(ad, 0.93f * len - 13.0f * K.elbow - 1.2f * K.tense));
        at = add4(at, add4(scale(up, 7.0f + 3.0f * (1.0f - across) + 0.35f * breath + 8.0f * K.shoulder - 0.8f * K.tense), scale(level, -15.0f * across + 0.25f * wander)));
        /* the gun's line: from the muzzle to the point; twice, as the muzzle moves with the turn */
        const v4 mz = V(g->muzzle[0], g->muzzle[1], g->muzzle[2], 0);
        v4 f = ad, Q = IDQ;
        for (int i = 0; i < 3; i++) {
            const mat G = maxes(f, norm3or(cross(sky, f), level));
            Q = norm4(m2q(&G));
            if (swing != 0) break;
            const v4 d = sub4(aimp, add4(at, qrot(Q, xyz0(mul4(mz, V(0, 1, 1, 0))))));
            if (len3(d) > 90.0f) f = norm3(d);
        }
        o->exact = settled && w >= 1.0f && b <= 0 && swing == 0 && K.wrist == 0 && K.tense == 0 && len3(sub4(aimp, at)) > 250.0f;
        if (K.wrist != 0 || K.tense != 0) Q = norm4(qmul(Q, gpitch(34.0f * K.wrist - 1.5f * K.tense)));
        const v4 hq = norm4(qmul(Q, conj4(gq)));
        const v4 pole = norm3or(add4(scale(up, -0.55f), add4(scale(level, 0.85f), scale(ad, -0.1f))), V(0, 0, -1, 0));
        if (!gun_reach(a, limb, hq, sub4(at, qrot(hq, gt)), pole, &T)) return 0;
        gun_mix(a, carry, w, &T);
        gun_free_arm(a, ib, L, &K, now, w, &T);
    }

    /* 4: to the holster and back. Empty, the hand goes there straight; with the gun it takes the pack's way: up out of
     * the holster, round in front of the hip, and from there to where the arm belongs */
    if (b > 1e-4f) {
        jnt was[4]; gun_keep(a, was);
        float bm[12]; if (!pc_gun_model_belt(ib, g, bm)) return 0;
        v4 bq, bt; gun_quat(bm, &bq, &bt);
        const jnt* P = MP(a, GJ_PELVIS);
        const v4 hips = norm4(qmul(P->q, conj4(bp)));                    /* his hips against the rest pose */
        v4 Q = norm4(qmul(P->q, bq)), at = add4(P->t, qrot(P->q, mul4(bt, P->s)));
        if (o->way > GUN_T_GRAB && g->nway > 1 && aim_in(a, AIM_C_1F0)) {
            const float s = gcl((o->way - GUN_T_GRAB) / (GUN_T_OUT - GUN_T_GRAB) / 0.85f, 0, 1);      /* 0: in the holster */
            const float x = (1.0f - gease(s)) * (float)(g->nway - 1), fr = x - floorf(x);
            const int i = (int)x, k = i + 1 < g->nway ? i + 1 : i, e = g->nway - 1;
            v4 qi = _mm_loadu_ps(g->way_q[i]), qk = _mm_loadu_ps(g->way_q[k]), qe = _mm_loadu_ps(g->way_q[e]);
            const v4 ti = lerp(V(g->way_t[i][0], g->way_t[i][1], g->way_t[i][2], 0), V(g->way_t[k][0], g->way_t[k][1], g->way_t[k][2], 0), fr);
            const v4 te = V(g->way_t[e][0], g->way_t[e][1], g->way_t[e][2], 0), o0 = MP(a, AIM_C_1F0)->t;
            qi = norm4(slerp(qi, dot4(qi, qk) < 0 ? neg4(qk) : qk, fr));
            /* the way ends where the holster is in his rest pose: what his hips do to it goes along and fades */
            const float keep = 1.0f - gease(s);
            const v4 dq = aim_short(norm4(qmul(Q, conj4(norm4(qmul(hips, qe)))))), dt = sub4(at, add4(o0, qrot(hips, te)));
            Q = norm4(qmul(norm4(slerp(IDQ, dq, keep)), qmul(hips, qi)));
            at = add4(add4(o0, qrot(hips, ti)), scale(dt, keep));
        }
        const v4 hq = norm4(qmul(Q, conj4(gq))), pole = qrot(hips, V(-0.85f, 0.5f, 0.1f, 0));
        if (!gun_reach(a, limb, hq, sub4(at, qrot(hq, gt)), pole, &T)) return 0;
        gun_mix(a, was, b, &T);
    }

    /* 4b: out of his body, wherever the clip, a low aim or the way out of the holster took it; it comes and goes softly, so a leg that
     * kicks up through the arm does not make it jump */
    {
        const v4 want = c > 1e-3f ? scale(gun_off_body(a, ib, gq, gt), c) : _mm_setzero_ps();
        if (!(len3(L->off) <= 15.0f)) L->off = _mm_setzero_ps();
        L->off = xyz0(lerp(L->off, want, 1.0f - expf(-o->dt / 0.07f)));
        if (c > 1e-3f && len3(L->off) > 0.05f) {
            const jnt hand = { norm4(MP(a, GJ_HAND)->q), add4(MP(a, GJ_HAND)->t, L->off), MP(a, GJ_HAND)->s };
            const jnt after = compose(LP(a, GJ_AFTER), LP(a, GJ_HAND), &hand, own_scale(a, GJ_AFTER));
            if (!aim_limb(a, limb, GJ_AFTER, &after, 1.0f, 0.985f, T.ord, T.n, T.mark)) return 0;
            o->exact = 0;
        }
    }
    }

    /* 5: the fist, the index finger at the trigger */
    if (o->fist > 1e-3f) {
        for (int i = 0; i < g->nfist; i++) {
            const int32_t j = g->fist_j[i];
            if (!aim_in(a, j)) return 0;
            jnt* l = LP(a, j);
            v4 q = _mm_loadu_ps(g->fist_q[i]);
            if (j >= GJ_INDEX && j < GJ_INDEX + 3) q = norm4(qmul(q, aim_qa(0, 0, 1, -13.0f * K.trigger)));
            l->q = norm4(slerp(l->q, dot4(l->q, q) < 0 ? neg4(q) : q, o->fist));
        }
        to_model(a, GJ_HAND); aim_below(a, GJ_HAND, T.ord, T.n, T.mark);
        for (int i = 0; i < g->nfist; i++) if (!T.mark[g->fist_j[i]]) { to_model(a, g->fist_j[i]); }
    }
    /* the other one is its mirror image, and so are the joints' own spaces: the same turns. No trigger there: its first finger closes as the second does */
    const float other = g->two ? gease(L->both) : 0.0f;
    if (other > 1e-3f) {
        for (int i = 0; i < g->nfist; i++) {
            const int32_t j = g->fist_j[i], as = j >= GJ_INDEX && j < GJ_INDEX + 3 ? j + 4 : j;
            int k = i; for (int n = 0; n < g->nfist; n++) if (g->fist_j[n] == as) k = n;
            if (!aim_in(a, j + GJ_OTHER)) return 0;
            jnt* l = LP(a, j + GJ_OTHER); const v4 q = _mm_loadu_ps(g->fist_q[k]);
            l->q = norm4(slerp(l->q, dot4(l->q, q) < 0 ? neg4(q) : q, other));
        }
        to_model(a, GJ_RHAND); aim_below(a, GJ_RHAND, T.ord, T.n, T.mark);
    }
    return 1;
}
/* the layer with its safety net */
static void gun_pose_layer(anim* a, const uint8_t* p15, const uint8_t* ib, gun_pose* o)
{
    static int said;
    memset(o, 0, sizeof *o);
    if (__atomic_test_and_set(&s_gun_busy, __ATOMIC_ACQUIRE)) return;
    const uint32_t tot = a->tot;
    jnt* keep = (jnt*)room_for(&t_gun, sizeof(jnt) * 2 * (tot + 1));
    if (keep && aim_finite(a->lp, tot) && aim_finite(a->mp, tot) && aim_finite((const jnt*)&a->root, 1) && !aim_bad4(a->root.r[3]) && gun_state(a, &s_gun, o)) {
        memcpy(keep, a->lp, sizeof(jnt) * (tot + 1)); memcpy(keep + tot + 1, a->mp, sizeof(jnt) * (tot + 1));
        const int ok = gun_layer(a, p15, ib, &s_gun, o);
        if (!ok || !aim_finite(a->lp, tot) || !aim_finite(a->mp, tot)) {
            memcpy(a->lp, keep, sizeof(jnt) * (tot + 1)); memcpy(a->mp, keep + tot + 1, sizeof(jnt) * (tot + 1));
            s_gun.have = 0; s_gun_dropped++;
            if (!(said & (1 << ok))) { said |= 1 << ok; fprintf(stderr, "[gun-pose] %s: the game's own pose kept\n", ok ? "a value was not finite" : "no gun pack, or his rig is not as expected"); }
            if (!ok) o->on = 0;
        }
    }
    __atomic_clear(&s_gun_busy, __ATOMIC_RELEASE);
}
/* after his rig program: where the gun and its muzzle are */
static void gun_done(const anim* a, const gun_pose* o, const uint8_t* ib, uint32_t palette)
{
    static int nan = -1;                                    /* PS3_PC_GUNS_NAN=1: every joint of every pose looked at */
    if (__builtin_expect(nan < 0, 0)) { const char* e = getenv("PS3_PC_GUNS_NAN"); nan = e && *e == '1'; }
    if (nan) {
        static uint32_t n, on, bad;
        const uint32_t k = __atomic_add_fetch(&n, 1u, __ATOMIC_RELAXED), b = !aim_finite(a->mp, a->tot) || !aim_finite(a->lp, a->tot);
        if (o->on) __atomic_add_fetch(&on, 1u, __ATOMIC_RELAXED);
        if (b) __atomic_add_fetch(&bad, 1u, __ATOMIC_RELAXED);
        if (k % 1000u == 0 || (b && bad == 1u)) fprintf(stderr, "[gun-nan] %u poses of Cole, %u with a gun, %u with a number that is not finite, %u dropped by the net\n", k, on, bad, s_gun_dropped);
    }
    if (!o->on) { pc_gun_model_posed(palette, 0, PC_GUN_AT_NONE); return; }
    pc_gun_model_rig(o->st.weapon, ib);
    pc_gun_model_posed(palette, o->st.weapon, o->where);
    const pc_gun_grip* g = pc_gun_model_grip(o->st.weapon);
    if (!g || !o->held) return;
    const mat J = j2mat(MP(a, GJ_HAND)), W = mmul(&J, &a->root);
    v4 q, t; gun_quat(g->hand, &q, &t);
    const v4 p = mpoint(&W, add4(t, qrot(q, V(g->muzzle[0], g->muzzle[1], g->muzzle[2], 0)))), d = norm3or(mdir(&W, qrot(q, V(1, 0, 0, 0))), V(1, 0, 0, 0));
    if (bad3(p) || bad3(d)) return;
    if (nan && o->exact) {                                  /* how far beside the reticle the barrel's line goes (degrees) */
        static uint32_t n; static float most, sum;
        const float off = asinf(gcl(len3(cross(d, norm3or(sub4(V(o->st.reticle[0], o->st.reticle[1], o->st.reticle[2], 0), p), d))), 0, 1)) * (180.0f / PI_);
        if (off > most) most = off;
        sum += off;
        if (++n % 1000u == 0) { fprintf(stderr, "[gun-nan] %u poses aimed and still: the barrel off the reticle by %.2f degrees on average, %.2f at most\n", n, (double)sum / 1000, (double)most); sum = 0; most = 0; }
    }
    { const v4 u = mpoint(&a->root, MP(a, GJ_UP)->t), f = mpoint(&a->root, MP(a, GJ_FORE)->t), h = mpoint(&a->root, MP(a, GJ_HAND)->t);        /* the lightning runs down this arm */
      pc_guns_fx_set_arm((const float[3]){ X(u), Y(u), Z(u) }, (const float[3]){ X(f), Y(f), Z(f) }, (const float[3]){ X(h), Y(h), Z(h) }, o->st.frame); }
    pc_guns_set_muzzle((const float[3]){ X(p), Y(p), Z(p) }, (const float[3]){ X(d), Y(d), Z(d) }, o->st.frame);
}
#endif
