/* job218_aim.h -- Cole's Amp aim: a pose of our own laid over the game's animation, inside the skeletal animation job
 * (job218.c), the first new animation of the PC version (engine/docs/AMP_AIM.md). Off, nothing here runs.
 *
 * When: on Cole's rig only (below), in his program right after the forward pass that follows the "hands to a weapon"
 * step (op 15). The game's clips, look-at, springs and hand steps are done by then; the steps after it (feet on the
 * ground, the spine's helper joint, the channel curves of the elbows and shoulders, the last forward pass) run on our
 * pose, so the body's helper joints follow it as they follow any clip. The legs keep the game's animation.
 * What, blended by the aim's weight w (0 .. 1, amp_aim.c):
 *   1. the chest turned to face along the aim (its bind turn, then the pose's twist), shared out over the spine
 *   2. the head the same over the neck
 *   3. the right fist before the chest, turned as the pose says, with the game's own two-bone limb step (op 16's); the
 *      Amp (the joint op 15 carries to a hand for a swing) in that fist, pointing along the aim
 *   4. the left fist on the Amp, further towards its tip, the same way
 * The arms, the hands' prop joints and the carried Amp joint are read from the rig's own op 15 step, the spine and neck are
 * Cole's joint numbers. Every value is checked at the end: anything not finite and the whole pose is put back as the
 * game had it (the job's output is then exactly the game's). */
#ifndef JOB218_AIM_H
#define JOB218_AIM_H
#include "job218_ops.h"
#include "amp_aim.h"
#include <math.h>

/* Cole's rig: 286 joints, 198 of them animated, FNV-1a of its s16 parent table 03727786 (the same in cole_default,
 * cole_gold_amp and cole_reaper; cole_kessler is another rig). Joints by the skeleton's name ids
 * (modkit/models, inf2mesh.Skeleton): */
#define AIM_TOT 286u
#define AIM_N 198u
#define AIM_HASH 0x03727786u
static const int32_t s_aim_spine[3] = { 36, 37, 38 };      /* 7C81 and 7ADB (spine; 203 / 204 between), 1F2 the chest */
static const int32_t s_aim_neck[3] = { 101, 102, 104 };    /* 7B05, 7CA4 the neck, 7CA5 the head */
static const float s_aim_neck_share[3] = { 0.3f, 0.4f, 0.3f };
/* the fingers: the first joint of each (index .. little finger, then the thumb), three joints down each; right, left */
static const int32_t s_aim_fingers[2][5] = { { 83, 87, 91, 95, 78 }, { 52, 56, 60, 64, 47 } };
#define AIM_CHEST 38
#define AIM_HEAD 104
/* The visible Amp is its own 7-joint rig whose root the game puts on one of Cole's joints: 188 (the carried joint)
 * in a swing, 35 (7BE7, under the spine helper 34; no skin on it) while it hangs on his back (PS3_AMP_AIM_FIND showed
 * it). The aim moves the carried joint into the fist and, after his rig program, the back socket the same way. */
#define AIM_SHEATH 35
#define AIM_SHEATH_PARENT 34
#define AIM_CARRIED 188
#define AIM_AMP_HASH 0x0E405805u   /* the Amp's own rig: 7 joints, parents -1 0 0 0 -1 -1 -1 */
typedef struct { int on; float w; v4 q, t; } aim_amp;     /* the Amp's place in the fist (character space), the blend */
#define AIM_MAXJ 512u

static uint32_t aim_hash(const uint8_t* p, uint32_t n)
{
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}
static int aim_is_cole(const anim* a)
{
    return a->tot == AIM_TOT && a->N == AIM_N && aim_hash(a->par, 2 * a->tot) == AIM_HASH;
}

/* the joints parents first (0: the parent table has a loop) */
static uint32_t aim_order(const anim* a, uint16_t* ord)
{
    uint8_t dep[AIM_MAXJ]; uint32_t at[65] = { 0 };
    const uint32_t n = a->tot < AIM_MAXJ ? a->tot : AIM_MAXJ;
    for (uint32_t i = 0; i < n; i++) {
        int32_t j = (int32_t)i; uint32_t d = 0;
        for (;;) { const int32_t p = parent(a, j); if (p < 0 || (uint32_t)p >= a->tot) break; if (++d > 63) return 0; j = p; }
        dep[i] = (uint8_t)d; at[d + 1]++;
    }
    for (int d = 1; d < 65; d++) at[d] += at[d - 1];
    for (uint32_t i = 0; i < n; i++) ord[at[dep[i]]++] = (uint16_t)i;
    return n;
}
/* the model places of everything below joint r, from their locals */
static void aim_below(anim* a, int32_t r, const uint16_t* ord, uint32_t n, uint8_t* mark)
{
    memset(mark, 0, n);
    mark[r] = 1;
    for (uint32_t k = 0; k < n; k++) {
        const int32_t i = ord[k], p = parent(a, i);
        if (i != r && p >= 0 && (uint32_t)p < n && mark[p]) { mark[i] = 1; to_model(a, i); }
    }
}

SI int aim_bad4(v4 v) { const v4 ex = _mm_castsi128_ps(_mm_set1_epi32(0x7F800000)); return _mm_movemask_ps(_mm_cmpeq_ps(_mm_and_ps(v, ex), ex)); }
static int aim_finite(const jnt* j, uint32_t n)
{
    int bad = 0;
    for (uint32_t i = 0; i < n; i++) bad |= aim_bad4(j[i].q) | bad3(j[i].t) | bad3(j[i].s);
    return !bad;
}
/* about the unit axis (x, y, z) by deg degrees */
SI v4 aim_qa(float x, float y, float z, float deg) { float s, c; sincos1(deg * (PI_ / 360.0f), &s, &c); return V(x * s, y * s, z * s, c); }
SI v4 aim_short(v4 q) { return W(q) < 0 ? neg4(q) : q; }
/* joint k's bind turn (in the character's space), from its inverse bind matrix: its 3x3's rows are the bind's axes */
static v4 aim_bind_q(const uint8_t* ib, int32_t k)
{
    mat m;
    for (int r = 0; r < 3; r++) m.r[r] = xyz0(RV(ib + 48 * k + 16 * r));
    m.r[3] = IDQ;
    const mat o = mortho(&m);
    return norm4(m2q(&o));
}
/* joint k turned by D in the character's space, about itself; everything below it follows */
static void aim_turn(anim* a, int32_t k, v4 D, const uint16_t* ord, uint32_t n, uint8_t* mark)
{
    const int32_t p = parent(a, k);
    const v4 P = p >= 0 && (uint32_t)p < a->tot ? MP(a, p)->q : IDQ;
    jnt* L = LP(a, k);
    L->q = norm4(qmul(conj4(P), qmul(D, qmul(P, L->q))));
    to_model(a, k);
    aim_below(a, k, ord, n, mark);
}
/* the last of three joints brought by the share w to the turn `want`, the turn shared out over the three by `share` */
static void aim_chain(anim* a, const int32_t j[3], const float share[3], v4 want, float w, const uint16_t* ord, uint32_t n, uint8_t* mark)
{
    if (!(w > 1e-4f)) return;
    const v4 D = norm4(slerp(IDQ, aim_short(norm4(qmul(want, conj4(MP(a, j[2])->q)))), w));
    for (int k = 0; k < 3; k++) if (share[k] > 1e-4f) aim_turn(a, j[k], norm4(slerp(IDQ, D, share[k])), ord, n, mark);
}
/* the parent's model place from a child's model place and the child's local (the parent's scale ps) */
SI jnt aim_up(const jnt* C, const jnt* L, v4 ps)
{
    jnt P;
    P.q = norm4(qmul(C->q, conj4(L->q))); P.s = ps;
    P.t = sub4(C->t, qrot(P.q, mul4(L->t, ps)));
    return P;
}
/* a limb of op 15 / 16 (b: its 80 bytes) whose target is further than `reach` of the limb's length: the target moved in */
static void aim_reach(anim* a, const uint8_t* b, float reach)
{
    const int32_t j0 = RH(b + 2), j1 = RH(b + 4), j2 = RH(b + 6), j3 = RH(b + 8), jt = RH(b + 10);
    jnt* T = MP(a, jt);
    const v4 tq = qmul(T->q, RV(b + 64));
    const v4 e = sub4(T->t, qrot(tq, mul4(LP(a, j3)->t, LP(a, j2)->s)));
    const v4 m0 = MP(a, j0)->t, d = sub4(e, m0);
    const float all = len3(sub4(MP(a, j1)->t, m0)) + len3(sub4(MP(a, j2)->t, MP(a, j1)->t)), L = len3(d), most = reach * all;
    if (L > most && L > 1e-6f) T->t = add4(T->t, scale(d, most / L - 1.0f));
}
SI int aim_in(const anim* a, int32_t j) { return j >= 0 && (uint32_t)j < a->tot; }

/* directions given as (forward, left, up) against a frame whose rows are forward, up, right (maxes(forward, up)) */
SI v4 aim_dir(const mat* F, const float v[3]) { return add4(scale(F->r[0], v[0]), add4(scale(F->r[2], -v[1]), scale(F->r[1], v[2]))); }
/* a hand's prop joint turned so that its z (the thumb's way, in Cole's rig) and its x (wrist to knuckles) point so */
static v4 aim_hand_q(v4 thumb, v4 bone) { const mat M = maxes(bone, cross(thumb, bone)); return norm4(m2q(&M)); }

/* a hand to the model place M of its prop joint h, by the game's two-bone limb step (b: the limb's 80 bytes in op 15).
 * The limb's target joints are set for it (two_bone: the hand turned as target (x) offset, the joint after the hand on the
 * target's place and turned as the target's parent) and get the game's values back after. 0: the rig is not as expected */
static int aim_limb(anim* a, const uint8_t* b, int32_t h, const jnt* M, float w, float reach, const uint16_t* ord, uint32_t n, uint8_t* mark)
{
    const int32_t j0 = RH(b + 2), j1 = RH(b + 4), j2 = RH(b + 6), j3 = RH(b + 8), jt = RH(b + 10), jtp = parent(a, jt);
    const int32_t all[] = { h, j0, j1, j2, j3, jt, jtp };
    for (unsigned i = 0; i < sizeof all / sizeof all[0]; i++) if (!aim_in(a, all[i])) return 0;
    if (parent(a, j3) != j2 || (h != j3 && parent(a, h) != j3)) return 0;
    if (!(w > 1e-4f)) return 1;
    const jnt Mj3 = h == j3 ? *M : aim_up(M, LP(a, h), MP(a, j3)->s), Mj2 = aim_up(&Mj3, LP(a, j3), MP(a, j2)->s);
    const jnt s0[4] = { *LP(a, jt), *MP(a, jt), *LP(a, jtp), *MP(a, jtp) };
    MP(a, jt)->q = norm4(qmul(Mj2.q, conj4(RV(b + 64)))); MP(a, jt)->t = Mj3.t;
    MP(a, jtp)->q = Mj3.q;
    aim_reach(a, b, reach);
    two_bone(a, b, w, 1);
    *LP(a, jt) = s0[0]; *MP(a, jt) = s0[1]; *LP(a, jtp) = s0[2]; *MP(a, jtp) = s0[3];
    aim_below(a, j0, ord, n, mark);
    return 1;
}

/* a hand's fingers straight as in the bind pose (whatever the game's clip has them doing), by the share w */
static void aim_straight(anim* a, int side, float w, const uint8_t* ib, const uint16_t* ord, uint32_t n, uint8_t* mark)
{
    for (int f = 0; f < 5; f++)
        for (int k = 0; k < 3; k++) {
            const int32_t j = s_aim_fingers[side][f] + k, pj = parent(a, j);
            if (pj < 0 || (uint32_t)pj >= a->N) continue;
            const v4 bl = norm4(qmul(conj4(aim_bind_q(ib, pj)), aim_bind_q(ib, j)));
            LP(a, j)->q = norm4(slerp(LP(a, j)->q, (dot4(bl, LP(a, j)->q) < 0 ? neg4(bl) : bl), w));
            to_model(a, j);
            aim_below(a, j, ord, n, mark);
        }
}
/* the palm's side of the hand whose prop joint is h: the hand's y, turned from the knuckles towards the prop joint (where a
 * held thing sits) */
static v4 aim_palm(const anim* a, int side, int32_t h)
{
    const v4 pn = qrot(MP(a, h)->q, V(0, 1, 0, 0));
    return dot3(sub4(MP(a, h)->t, MP(a, s_aim_fingers[side][1])->t), pn) < 0 ? neg4(pn) : pn;
}
/* the fingers of the hand whose prop joint is h closed by deg a joint, about the hand's knuckle line (the prop joint's z, the
 * thumb's way): each joint turned so that the finger runs from the knuckles (x) towards the palm (y on the right hand, -y on
 * the left); the thumb half as much */
static void aim_curl(anim* a, int side, int32_t h, float deg, float w, const uint8_t* ib, const uint16_t* ord, uint32_t n, uint8_t* mark)
{
    const amp_pose* P = amp_aim_pose();
    if (!aim_in(a, h)) return;
    for (int f = 0; f < 5; f++) if (!aim_in(a, s_aim_fingers[side][f] + 3) || (uint32_t)(s_aim_fingers[side][f] + 2) >= a->N) return;
    /* with a gun: first the fingers straight, then the curl on that, so the grip is the same in every animation and as the
     * Blender previews show it. The Amp keeps the clip's fist. */
    if (amp_aim_gun()) aim_straight(a, side, w, ib, ord, n, mark);
    const v4 pn = aim_palm(a, side, h);
    for (int f = 0; f < 5; f++) {
        float c = deg;
        if (!side && f == 0 && P->index_curl >= 0) c = P->index_curl;
        else if (f == 4) c = !side && P->thumb_curl >= 0 ? P->thumb_curl : 0.5f * deg;
        /* the finger's hinge: square to its first bone and to the palm's side (bending towards the palm); one for its three
         * joints, as the bones turn towards the palm on the way */
        const int32_t j0 = s_aim_fingers[side][f];
        const v4 hg = cross(sub4(MP(a, j0 + 1)->t, MP(a, j0)->t), pn);
        const float L = sqrtf(dot3(hg, hg));
        if (!(L > 1e-4f)) continue;
        for (int k = 0; k < 3; k++) {
            const float d = w * c * P->curl_share[k];
            if (d * d > 0.25f) aim_turn(a, j0 + k, aim_qa(X(hg) / L, Y(hg) / L, Z(hg) / L, d), ord, n, mark);
        }
    }
}

#include "job218_aim_live.h"
#include "job218_aim_clip.h"

/* 3 and 4: the hands and the Amp. F: the aim's frame, Q: the Amp's turn along it, at: where the right fist goes; w the
 * aim's weight, wa the arms' share of it (less while running: the clip's swing shows, the gun stays in the fist) */
static int aim_hands(anim* a, const uint8_t* p15, const uint8_t* ib, const jnt* rest, const mat* F, v4 Q, v4 at, const amp_pose* P, float w, float wa, aim_amp* out, const uint16_t* ord, uint32_t n, uint8_t* mark, const aim_clip* clip)
{
    const int32_t c = RH(p15 + 176), hl = RH(p15 + 168), hr = RH(p15 + 170);  /* the carried Amp, the hands' prop joints */
    if (!aim_in(a, c) || !aim_in(a, hl) || !aim_in(a, hr)) return 0;
    /* with a gun: the hand's prop joint first back to the rig's rest pose against the hand. The game's clips move it (it
     * carries what the hand holds), the Blender preview has the rest pose: without this the same pose file turned the hand
     * palm-up in the game and not in the preview */
    if (amp_aim_gun() && rest && (uint32_t)hr < a->N) {
        jnt* Lh = LP(a, hr);
        const jnt keep = *Lh;
        Lh->q = norm4(slerp(keep.q, rest[hr].q, w)); Lh->t = withw(lerp(keep.t, rest[hr].t, w), keep.t);
        if (aim_bad4(Lh->q) || bad3(Lh->t)) *Lh = keep;
        else { to_model(a, hr); aim_below(a, hr, ord, n, mark); }
    }
    /* the right fist at `at`, turned as the pose says */
    v4 hq = aim_hand_q(aim_dir(F, P->hand_thumb), aim_dir(F, P->hand_bone));
    if (clip) hq = norm4(qmul(hq, clip->dh));               /* clip mode: the clip's hand sway (job218_aim_clip.h) */
    const v4 hold = V(P->hand_hold[0], P->hand_hold[1], P->hand_hold[2], 0);
    const jnt M = { hq, sub4(at, qrot(hq, hold)), MP(a, hr)->s };      /* the hand placed so that its hold point is at `at` */
    if (!aim_limb(a, p15 + 84, hr, &M, wa, P->reach, ord, n, mark)) return 0;
    aim_curl(a, 0, hr, P->hand_curl, w, ib, ord, n, mark);
    /* the Amp in that fist as it stands against the hand it got (an arm that could not reach, or is still blending in):
     * blended from where the game had it, as op 15 carries it to a hand */
    const v4 af = V(P->amp_fwd[0], P->amp_fwd[1], P->amp_fwd[2], 0), au = V(P->amp_up[0], P->amp_up[1], P->amp_up[2], 0);
    const v4 q = norm4(qmul(MP(a, hr)->q, qmul(conj4(M.q), Q)));
    const v4 tip = qrot(q, af);
    if (clip) { s_clip_dbg.have = 1; s_clip_dbg.left = _mm_setzero_ps(); s_clip_dbg.hold = add4(MP(a, hr)->t, qrot(MP(a, hr)->q, hold)); s_clip_dbg.tip = tip; }
    out->q = q; out->t = add4(add4(MP(a, hr)->t, qrot(MP(a, hr)->q, hold)), scale(tip, P->amp_shift)); out->w = w;
    {
        const mat U = unscaled(a, c);
        mat N = turned_on(&U, basis_q(&U), q, w);
        N.r[3] = one3(lerp(MP(a, c)->t, out->t, w));
        place(a, c, &N);
        aim_below(a, c, ord, n, mark);
    }
    /* the left hand on the Amp, left_grip on from the right fist towards the tip */
    if (P->left_hand > 1e-4f) {
        const mat G = maxes(tip, qrot(q, au));
        const v4 at_l = add4(add4(MP(a, hr)->t, qrot(MP(a, hr)->q, hold)), aim_dir(&G, (const float[3]){ P->left_grip + P->left_off[0], P->left_off[1], P->left_off[2] }));
        const jnt L = { aim_hand_q(aim_dir(&G, P->left_thumb), aim_dir(&G, P->left_bone)), at_l, MP(a, hl)->s };
        if (!aim_limb(a, p15 + 4, hl, &L, wa * P->left_hand, P->reach, ord, n, mark)) return 0;
        if (clip) s_clip_dbg.left = at_l;
        aim_curl(a, 1, hl, P->left_curl, w * P->left_hand, ib, ord, n, mark);
    }
    return 1;
}

/* PS3_AMP_AIM_FIND=1: Cole's job keeps his joints' world matrices; the job of every small rig (props: the Amp's own rig
 * has 7 joints) says which of them its root follows, a line every two seconds of game time a rig */
static float s_find_w[AIM_TOT][4][4];
static volatile int s_find_have;
static void aim_find(const anim* a, int cole)
{
    if (cole) {
        for (uint32_t j = 0; j < a->N; j++) {
            const mat M = j2mat(&a->mp[j]), W = mmul(&M, &a->root);
            for (int r = 0; r < 4; r++) _mm_storeu_ps(s_find_w[j][r], W.r[r]);
        }
        s_find_have = 1;
        return;
    }
    if (!s_find_have || a->tot > 16) return;
    static struct { uint32_t h; int32_t next; } seen[32]; static int ns;
    const uint32_t h = aim_hash(a->par, 2 * a->tot);
    int k = 0; while (k < ns && seen[k].h != h) k++;
    if (k == ns) { if (ns == 32) return; seen[ns].h = h; seen[ns].next = a->now; ns++; }
    if ((int32_t)(a->now - seen[k].next) < 0) return;
    seen[k].next = a->now + 2880;
    float R[4][4]; for (int r = 0; r < 4; r++) _mm_storeu_ps(R[r], a->root.r[r]);
    int best = -1, second = -1; float bd = 1e30f, sd = 1e30f, be = 0;
    for (uint32_t j = 0; j < AIM_N; j++) {
        float d = 0, e = 0;
        for (int c = 0; c < 3; c++) d += (R[3][c] - s_find_w[j][3][c]) * (R[3][c] - s_find_w[j][3][c]);
        for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) e += (R[r][c] - s_find_w[j][r][c]) * (R[r][c] - s_find_w[j][r][c]);
        d = sqrtf(d) + 10.0f * sqrtf(e);
        if (d < bd) { second = best; sd = bd; best = (int)j; bd = d; be = sqrtf(e); } else if (d < sd) { second = (int)j; sd = d; }
    }
    fprintf(stderr, "[amp-find] rig of %u joints (%08X) at (%.1f %.1f %.1f): follows Cole's joint %d (score %.2f, axes %.3f), next %d (%.2f); Cole's 188 at (%.1f %.1f %.1f)\n",
            a->tot, h, R[3][0], R[3][1], R[3][2], best, bd, be, second, sd, s_find_w[188][3][0], s_find_w[188][3][1], s_find_w[188][3][2]);
}

static J218_TLS room t_aim;
/* the layer: Cole's job, after the forward pass behind op 15 (p15: that step), ib: the inverse bind matrices, rest: the rig's
 * rest pose (locals of the N animated joints; NULL: none), w: 0 .. 1 */
static void aim_layer(anim* a, const uint8_t* p15, const uint8_t* ib, const jnt* rest, float w, aim_amp* out)
{
    out->on = 0;
    static int said;
    if (!(w > 0)) return;
    if (w > 1) w = 1;
    const amp_pose* P = amp_aim_pose();
    const uint32_t tot = a->tot;
    jnt* keep = (jnt*)room_for(&t_aim, sizeof(jnt) * 2 * (tot + 1));
    if (!keep) return;
    uint16_t ord[AIM_MAXJ]; uint8_t mark[AIM_MAXJ];
    const uint32_t n = aim_order(a, ord);
    if (n != tot || !aim_finite(a->lp, tot) || !aim_finite(a->mp, tot)) {
        if (!(said & 1)) { said |= 1; fprintf(stderr, "[amp-aim] Cole's pose %s: no aim pose on it\n", n != tot ? "has a joint loop" : "came in with a value not finite"); }
        return;
    }
    memcpy(keep, a->lp, sizeof(jnt) * (tot + 1)); memcpy(keep + tot + 1, a->mp, sizeof(jnt) * (tot + 1));
    if (!(said & 4)) {
        said |= 4;
        fprintf(stderr, "[amp-aim] Cole's rig: %u joints (%u animated), parent table %08X; the Amp joint %d, the hands' prop joints %d / %d, their limbs from %d / %d\n",
                tot, a->N, AIM_HASH, RH(p15 + 176), RH(p15 + 168), RH(p15 + 170), RH(p15 + 6), RH(p15 + 86));
    }
    /* the live part (job218_aim_live.h): the stance by speed, the clip's chest motion kept, the lag of a turn */
    aim_live* live = live_begin(a, P);
    const float st = live ? live->stance : 0.0f;
    aim_clip clip;                                         /* clip mode (job218_aim_clip.h) */
    const int cm = aim_clip_motion(a, live, &clip);
    /* the aim: Cole's facing turned by the pose's yaw and pitch (lower while running), then moved as the body moves */
    float pitch = P->aim_pitch;
    if (amp_aim_game_aiming(&pitch)) {                     /* with a gun: the game's aim camera's pitch (it turns Cole to its yaw) */
        pitch += P->aim_pitch;
        pitch = pitch < -70.0f ? -70.0f : pitch > 70.0f ? 70.0f : pitch;
    }
    if (cm) pitch = clip_cl(pitch + st * P->run_pitch, -75.0f, 75.0f) - st * P->run_pitch;   /* clip mode: never past 75 degrees with the low ready */
    v4 R = norm4(qmul(aim_qa(0, 0, 1, P->aim_yaw), aim_qa(0, 1, 0, -(pitch + st * P->run_pitch))));
    /* the chest takes half of the aim's pitch (the arms the rest: no body bent 70 degrees to aim at a roof); in clip mode
     * clip_spine of it, at most clip_spine_max degrees */
    const float cpitch = cm ? clip_cl(P->clip_spine * (pitch + st * P->run_pitch), -P->clip_spine_max, P->clip_spine_max) : 0.5f * (pitch + st * P->run_pitch);
    v4 Rc = norm4(qmul(aim_qa(0, 0, 1, P->aim_yaw), aim_qa(0, 1, 0, -cpitch)));
    R = live_motion(live, P, R); Rc = live_motion(live, P, Rc);
    const v4 lag = live_dir(live, a, P, norm3or(qrot(R, V(1, 0, 0, 0)), V(1, 0, 0, 0)));
    R = norm4(qmul(lag, R)); Rc = norm4(qmul(lag, Rc));
    /* 1, 2: chest and head */
    v4 chest = qmul(Rc, qmul(aim_qa(0, 0, 1, P->chest_yaw), qmul(aim_qa(0, 1, 0, -P->chest_pitch), qmul(aim_qa(1, 0, 0, P->chest_roll), aim_bind_q(ib, AIM_CHEST)))));
    if (cm) {                                              /* the clip's chest motion, against 1F0 */
        const v4 b = MP(a, AIM_C_1F0)->q;
        chest = qmul(norm4(qmul(b, qmul(clip.dc, conj4(b)))), chest);
    }
    aim_chain(a, s_aim_spine, P->spine_share, norm4(chest), w * P->chest_follow * (1.0f - st * (1.0f - P->run_chest)), ord, n, mark);
    const v4 head = qmul(R, qmul(aim_qa(0, 0, 1, P->head_yaw), qmul(aim_qa(0, 1, 0, -P->head_pitch), aim_bind_q(ib, AIM_HEAD))));
    aim_chain(a, s_aim_neck, s_aim_neck_share, norm4(head), w * P->head_follow, ord, n, mark);
    /* 3, 4: the Amp's axes onto the aim (rows: forward, up, right) and its grip before the chest */
    const mat To = maxes(qrot(R, V(1, 0, 0, 0)), V(0, 0, 1, 0));
    const mat From = maxes(V(P->amp_fwd[0], P->amp_fwd[1], P->amp_fwd[2], 0), V(P->amp_up[0], P->amp_up[1], P->amp_up[2], 0));
    v4 Q = norm4(qmul(m2q(&To), conj4(m2q(&From))));
    Q = norm4(qmul(aim_qa(X(To.r[0]), Y(To.r[0]), Z(To.r[0]), P->amp_roll), Q));
    v4 at = add4(MP(a, AIM_CHEST)->t, add4(scale(To.r[0], P->hand_fwd), add4(scale(To.r[1], P->hand_up), scale(To.r[2], -P->hand_side))));
    if (cm) at = aim_clip_at(a, p15, &To, P);
    at = add4(at, add4(V(0, 0, -st * P->run_drop, 0), live_pos(live, a, P, at, To.r[0], cm)));
    live_end(live);
    if (cm) at = add4(at, qrot(MP(a, AIM_CHEST)->q, clip.dt));          /* the clip's hand sway, in the chest's frame */
    const int ok = aim_hands(a, p15, ib, rest, &To, Q, at, P, w, w * (1.0f - st * (1.0f - P->run_arm)), out, ord, n, mark, cm ? &clip : NULL);
    if (ok && cm) {                                        /* the elbows down (the hands stay) */
        aim_swivel(a, p15 + 84, aim_pole(P->elbow_pole, &To), w, ord, n, mark);
        if (P->left_hand > 1e-4f) aim_swivel(a, p15 + 4, aim_pole(P->left_elbow_pole, &To), w * P->left_hand, ord, n, mark);
    }
    if (!ok && !(said & 2)) { said |= 2; fprintf(stderr, "[amp-aim] Cole's hands-to-weapon step is not as expected: chest and head only\n"); }
    /* not one value that is not a number leaves here */
    if (!aim_finite(a->lp, tot) || !aim_finite(a->mp, tot)) {
        memcpy(a->lp, keep, sizeof(jnt) * (tot + 1)); memcpy(a->mp, keep + tot + 1, sizeof(jnt) * (tot + 1));
        if (!(said & 8)) { said |= 8; fprintf(stderr, "[amp-aim] the aim pose came out with a value not finite: the game's pose kept (this time and whenever it happens)\n"); }
        return;
    }
    out->on = ok && !aim_bad4(out->q) && !bad3(out->t);
}
/* after Cole's rig program: the back socket to the Amp's place in the fist, by the blend (the visible Amp hangs on it) */
/* joint k's bind place (character space): its inverse bind matrix is [A^T | -A^T p], the rows of A^T its axes */
static v4 aim_bind_t(const uint8_t* ib, int32_t k)
{
    v4 p = V(0, 0, 0, 0);
    for (int r = 0; r < 3; r++) { const v4 row = RV(ib + 48 * k + 16 * r); p = add4(p, scale(xyz0(row), -W(row))); }
    return p;
}
/* a gun's holster now: the pose's place in the rest pose, carried by the holster joint as it moved from its rest place */
static int aim_holster(const anim* a, const uint8_t* ib, v4* q, v4* t)
{
    const amp_pose* P = amp_aim_pose();
    const int32_t j = (int32_t)P->holster_joint;
    if (j < 0 || (uint32_t)j >= a->N) return 0;
    const mat To = maxes(V(P->holster_fwd[0], P->holster_fwd[1], P->holster_fwd[2], 0), V(P->holster_up[0], P->holster_up[1], P->holster_up[2], 0));
    const mat From = maxes(V(P->amp_fwd[0], P->amp_fwd[1], P->amp_fwd[2], 0), V(P->amp_up[0], P->amp_up[1], P->amp_up[2], 0));
    const v4 bq = aim_bind_q(ib, j), bt = aim_bind_t(ib, j);
    const v4 D = norm4(qmul(MP(a, j)->q, conj4(bq)));
    *q = norm4(qmul(D, qmul(m2q(&To), conj4(m2q(&From)))));
    *t = add4(MP(a, j)->t, qrot(D, sub4(V(P->holster_pos[0], P->holster_pos[1], P->holster_pos[2], 0), bt)));
    return !aim_bad4(*q) && !bad3(*t);
}
/* where Cole's job last put the back socket and the carried joint (world): the Amp's own job tells by them whether the
 * game hangs its model on the socket (hand or holster) or swings it on the carried joint */
static volatile float s_gun_at[2][3];
static volatile int s_gun_have, s_gun_aiming;
static void aim_world(const anim* a, int32_t j, float o[3])
{
    const v4 t = MP(a, j)->t; float r[4][4];
    for (int i = 0; i < 4; i++) _mm_storeu_ps(r[i], a->root.r[i]);
    for (int k = 0; k < 3; k++) o[k] = X(t) * r[0][k] + Y(t) * r[1][k] + Z(t) * r[2][k] + r[3][k];
}
/* after Cole's rig program: the back socket to the Amp's place in the fist, by the blend (the visible Amp hangs on it);
 * a gun goes between its holster and the fist instead */
static void aim_sheath(anim* a, const aim_amp* o, const uint8_t* ib, int gun)
{
    if (parent(a, AIM_SHEATH) != AIM_SHEATH_PARENT) return;
    jnt* M = MP(a, AIM_SHEATH); const jnt keep = *M;
    v4 q = keep.q, t = keep.t;
    if (gun && !aim_holster(a, ib, &q, &t)) gun = 0;
    if (!gun && !o->on) return;
    if (o->on) { q = slerp(q, o->q, o->w); t = lerp(t, o->t, o->w); }
    M->q = norm4(q);
    M->t = withw(t, keep.t);
    if (aim_bad4(M->q) || bad3(M->t)) { *M = keep; return; }
    if (gun && aim_in(a, AIM_CARRIED)) {
        float w[3];
        aim_world(a, AIM_SHEATH, w); for (int k = 0; k < 3; k++) s_gun_at[0][k] = w[k];
        aim_world(a, AIM_CARRIED, w); for (int k = 0; k < 3; k++) s_gun_at[1][k] = w[k];
        s_gun_aiming = o->on;          /* (the carried joint is in the fist too then) */
        s_gun_have = 1;
    }
}
/* the Amp's own rig (7 joints): with a gun in its model, hidden while the game swings it on the carried joint */
SI int hand_on(void);
static int aim_is_amp(const anim* a) { return a->tot == 7 && aim_hash(a->par, 14) == AIM_AMP_HASH; }
static int aim_gun_hidden(const anim* a)
{
    if (hand_on()) return 0;                               /* in his hand all the time */
    if (!s_gun_have) return 0;
    float w[3], d[2] = { 0, 0 };
    aim_world(a, 0, w);
    for (int s = 0; s < 2; s++) for (int k = 0; k < 3; k++) { const float e = w[k] - s_gun_at[s][k]; d[s] += e * e; }
    if (s_gun_aiming) d[1] = 1e30f;
    const int hide = d[1] < d[0];
    if (amp_aim_find()) {                                  /* PS3_AMP_AIM_FIND=1: a line every 2 s of game time */
        static int32_t last = INT32_MIN / 2;
        if (a->now - last > 2880 || a->now < last) {
            last = a->now;
            fprintf(stderr, "[amp-find] gun: root (%.0f %.0f %.0f), socket (%.0f %.0f %.0f) %.0f away, carried (%.0f %.0f %.0f) %.0f away, aiming %d: %s\n",
                    w[0], w[1], w[2], s_gun_at[0][0], s_gun_at[0][1], s_gun_at[0][2], sqrtf(d[0]), s_gun_at[1][0], s_gun_at[1][1], s_gun_at[1][2], sqrtf(d[1]),
                    s_gun_aiming, hide ? "hidden" : "shown");
        }
    }
    return hide;
}
/* the gun's joint (the Amp's joint 0, which the Amp's own animation keeps 18 cm back from the place the game hangs the
 * model on) on that place itself: the gun's grip is where the socket is, in the fist or the holster */
static void aim_gun_root(anim* a)
{
    jnt* j = MP(a, 0);
    j->q = IDQ;
    j->t = withw(_mm_setzero_ps(), j->t);
}
/* every joint of the palette shrunk to its own point: the model's triangles have no size (nothing is drawn) */
static void aim_hide(uint8_t* pal, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) for (int r = 0; r < 3; r++) memset(pal + 48 * i + 16 * r, 0, 12);
}
#include "job218_aim_hand.h"
#endif
