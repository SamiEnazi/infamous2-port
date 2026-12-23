/* job218_aim_clip.h -- the aim's clip mode (included by job218_aim.h; engine/docs/AMP_AIM.md). With `clips = 1` and a pack
 * (PS3_AMP_AIM_CLIPS, tools/gun_clip_pack.py) the aim layer (job218_aim.h) changes in these ways:
 *   1. the chest takes only `clip_spine` of the aim's pitch, at most `clip_spine_max` degrees (the arms the rest): the body
 *      stays upright whether he aims up or down; the gun is placed from between the shoulders (aim_clip_at), so the arms
 *      turn about them and keep their bend at every pitch; with the low ready the aim stays within 75 degrees;
 *   1b. the fist's lag spring follows his speed (live_pos_moving): a steady walk leaves no lag, a start, stop or turn does;
 *   2. the elbows are turned about the shoulder-to-wrist line until they point at `elbow_pole` / `left_elbow_pole` (down,
 *      a little out, in the aim's frame): the hands stay where they are, the arm no longer takes whatever bend plane the
 *      game's clip had;
 *   3. the gunmen's MOTION is laid on the aim: the chest's turn (breathing, the walk's bob) and the right hand's sway against
 *      the chest, as turns and moves from their clip's average, picked by Cole's speed and stance (aim standing, walk-aim
 *      walking, the low-ready run running) and looped on the job's clock. Capped: chest 5 degrees, hand 8 degrees and 5 cm.
 * The gunmen's poses themselves are not used: their pistol aims lean the body 20-23 degrees forward with the hips back and
 * cross Cole's narrower arms (tests/amp_aim/clip_test.py --npc-proof). Every number is bounded and checked; not finite =
 * no motion, and the layer's own check puts the game's pose back. */
#ifndef JOB218_AIM_CLIP_H
#define JOB218_AIM_CLIP_H

#define AIM_C_1F0 11            /* the joint above the pelvis (1F0): the chest's motion is against it */
#define AIM_CLIP_CHEST_MAX 5.0f
#define AIM_CLIP_HAND_MAX 8.0f
#define AIM_CLIP_MOVE_MAX 5.0f

typedef struct { int on; v4 dc, dh, dt; } aim_clip;     /* this job's motion: chest turn (1F0's frame), hand turn (its own), hand move (chest's) */
/* what the clip mode aimed at last (host tests read it: tests/amp_aim) */
static struct { int have; v4 left, hold, tip; } s_clip_dbg;

SI v4 clip_ld(const float* p) { return _mm_loadu_ps(p); }
SI float clip_cl(float x, float lo, float hi) { return x > lo ? (x < hi ? x : hi) : lo; }

/* clip k's track at t frames (looping: frame last is followed by frame 0 of the next round) */
static void clip_track_at(const amp_clip* k, float t, v4* dc, v4* dh, v4* dt)
{
    uint32_t f = t > 0 ? (uint32_t)t : 0; if (f > k->last) f = k->last;
    const float fr = clip_cl(t - (float)f, 0, 1);
    const uint32_t f1 = f < k->last ? f + 1 : 0;
    const float *a = k->track + AMP_CLIP_TRACK * f, *b = k->track + AMP_CLIP_TRACK * f1;
    *dc = norm4(slerp(clip_ld(a), clip_ld(b), fr));
    *dh = norm4(slerp(clip_ld(a + 4), clip_ld(b + 4), fr));
    *dt = xyz0(lerp(clip_ld(a + 8), clip_ld(b + 8), fr));
}
/* the clip's time in frames at job time `now` (1440 a second; the clips are 30 frames a second), looping */
SI float clip_time(int32_t now, float rate, uint32_t last)
{
    if (!last) return 0;
    const double x = (double)(uint32_t)now * ((double)rate / 48.0);
    return (float)fmod(x, (double)last + 1.0);
}

/* this job's motion (live: the live part's speed and stance, NULL: standing). 0: clip mode off */
static int aim_clip_motion(const anim* a, const aim_live* live, aim_clip* c)
{
    c->on = 0; c->dc = c->dh = IDQ; c->dt = _mm_setzero_ps();
    const amp_pose* P = amp_aim_pose();
    if (!(P->clips > 0.5f)) return 0;
    const amp_clips* K = amp_aim_clips();
    if (!K) return 0;
    const uint32_t set = (uint32_t)P->clip_set;
    if (set >= K->nsets) {
        static int said;
        if (!said) { said = 1; fprintf(stderr, "[amp-aim] clip_set %u: the pack has %u sets: no clips\n", set, K->nsets); }
        return 0;
    }
    c->on = 1;                                         /* (the upright pitch and the elbows need no clip) */
    const int32_t* sl = K->slot[set];
    float sp = live ? live->speed : 0, st = live ? live->stance : 0;
    sp = sp == sp ? clip_cl(sp, 0, 1e5f) : 0; st = st == st ? clip_cl(st, 0, 1) : 0;
    int pick[3]; float wk[3]; int np = 0;
    if (P->clip_slot >= 0) {
        const int s = (int)P->clip_slot;
        pick[0] = sl[s] >= 0 ? sl[s] : sl[0]; wk[0] = 1; np = 1;
    } else {
        const float m = P->walk_speed > 1 ? clip_cl(sp / P->walk_speed, 0, 1) : 1;
        float sh[3] = { (1 - m) * (1 - st), m * (1 - st), st };
        if (sl[1] < 0) { sh[0] += sh[1]; sh[1] = 0; }
        if (sl[2] < 0) { sh[0] += sh[2]; sh[2] = 0; }
        for (int s = 0; s < 3; s++) if (sh[s] > 1e-3f) { pick[np] = sl[s]; wk[np] = sh[s]; np++; }
        if (!np) { pick[0] = sl[0]; wk[0] = 1; np = 1; }
    }
    /* blended (each one in by its share of the sum so far) */
    float sum = 0; v4 dc = IDQ, dh = IDQ, dt = _mm_setzero_ps();
    for (int i = 0; i < np; i++) {
        const amp_clip* k = &K->clip[pick[i]];
        v4 qc, qh, mt;
        clip_track_at(k, clip_time(a->now, P->clip_rate, k->last), &qc, &qh, &mt);
        const float s = i ? wk[i] / (sum + wk[i]) : 1.0f;
        dc = norm4(slerp(dc, qc, s)); dh = norm4(slerp(dh, qh, s)); dt = lerp(dt, mt, s);
        sum += wk[i];
    }
    const float k = clip_cl(P->clip_motion, 0, 2);
    dc = live_cap(aim_short(norm4(slerp(IDQ, aim_short(dc), k))), AIM_CLIP_CHEST_MAX);
    dh = live_cap(aim_short(norm4(slerp(IDQ, aim_short(dh), k))), AIM_CLIP_HAND_MAX);
    dt = scale(xyz0(dt), k);
    const float L = len3(dt);
    if (L > AIM_CLIP_MOVE_MAX) dt = scale(dt, AIM_CLIP_MOVE_MAX / L);
    if (aim_bad4(dc) || aim_bad4(dh) || bad3(dt)) return 1;           /* (no motion this time) */
    c->dc = dc; c->dh = dh; c->dt = dt;
    return 1;
}

/* the elbow of the limb b (op 15's 80 bytes: upper, lower, end) turned about the line from the shoulder to the wrist until
 * it points at `pole` (character space), by w; the wrist's turn kept (the hand stays as placed) */
static void aim_swivel(anim* a, const uint8_t* b, v4 pole, float w, const uint16_t* ord, uint32_t n, uint8_t* mark)
{
    const int32_t j0 = RH(b + 2), j1 = RH(b + 4), j2 = RH(b + 6);
    if (!aim_in(a, j0) || !aim_in(a, j1) || !aim_in(a, j2) || parent(a, j1) != j0 || parent(a, j2) != j1 || !(w > 1e-4f)) return;
    const v4 s = MP(a, j0)->t, d = sub4(MP(a, j2)->t, s);
    if (len3(d) < 1.0f) return;
    const v4 ax = norm3(d), u = sub4(MP(a, j1)->t, s);
    v4 cur = sub4(u, scale(ax, dot3(u, ax))), want = sub4(pole, scale(ax, dot3(pole, ax)));
    if (dot3(cur, cur) < 1e-4f || dot3(want, want) < 1e-6f) return;
    cur = norm3(cur); want = norm3(want);
    const float ang = atan2f(dot3(cross(cur, want), ax), dot3(cur, want)) * (180.0f / PI_);
    if (!(ang == ang)) return;
    const v4 keep = MP(a, j2)->q;
    aim_turn(a, j0, aim_qa(X(ax), Y(ax), Z(ax), ang * w), ord, n, mark);
    LP(a, j2)->q = norm4(qmul(conj4(MP(a, j1)->q), keep));
    to_model(a, j2);
    aim_below(a, j2, ord, n, mark);
}
/* where the right fist's hold goes in clip mode: from between the shoulders (as they stand after the chest's turn)
 * `hand_side` to the left (level), then `hand_fwd` along the aim and `hand_up` square to it. The arms turn about the line
 * through the shoulders as he aims up or down, so both elbows keep their bend at every pitch (the clips-off pose turns
 * about the chest joint, which bent them at -60 and straightened them at +60) */
static v4 aim_clip_at(const anim* a, const uint8_t* p15, const mat* To, const amp_pose* P)
{
    const int32_t sl = RH(p15 + 6), sr = RH(p15 + 86);
    const v4 mid = aim_in(a, sl) && aim_in(a, sr) ? scale(add4(MP(a, sl)->t, MP(a, sr)->t), 0.5f) : MP(a, AIM_CHEST)->t;
    const v4 right = norm3or(V(X(To->r[2]), Y(To->r[2]), 0, 0), To->r[2]);
    return xyz0(add4(mid, add4(scale(To->r[1], P->hand_up), add4(scale(right, -P->hand_side), scale(To->r[0], P->hand_fwd)))));
}
/* a pole given as (forward, left, up) of the aim (F: its frame, pitch too: the arms turn as one about the shoulders) */
SI v4 aim_pole(const float v[3], const mat* F) { return norm3or(aim_dir(F, v), V(0, 0, -1, 0)); }
#endif
