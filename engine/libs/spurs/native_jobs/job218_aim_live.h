/* job218_aim_live.h -- the aim pose made alive (included by job218_aim.h): without this, the arms hold one fixed pose
 * against the chest and look frozen. Three things, all bounded:
 *   1. the clip's own chest motion kept on top of the aim: the game's chest turn, averaged over `motion_smooth` seconds, is
 *      the part the aim replaces; what the clip does faster than that (the run's bob and twist, breathing, a landing) is
 *      laid back on the aim, so the arms and the gun move with the body (at most `motion_max` degrees)
 *   2. a lag on the aim's direction and on the fist's place in the world, as springs (`sway_hz`, `sway_damp`): when Cole
 *      turns, starts or stops, the gun trails a little and settles (at most `sway_turn_max` degrees, `sway_max` cm)
 *   3. a stance by his ground speed: from `walk_speed` to `run_speed` the gun goes down (`run_pitch`, `run_drop`), the arms
 *      give part of their pose back to the clip's swing (`run_arm`) and the chest turns less (`run_chest`)
 * State is kept across Cole's jobs (one rig, one job a frame); a second job of the same frame reuses the step. A job that
 * finds the state busy (two of Cole's jobs at once) runs without it. Every result is checked: not finite = no effect. */
#ifndef JOB218_AIM_LIVE_H
#define JOB218_AIM_LIVE_H

typedef struct {
    int have, dir_fresh, pos_fresh;
    int kick;                   /* a shot since the last step: the recoil goes in once */
    int32_t shots;              /* amp_aim_shots() at the last step */
    int32_t now;
    float dt;                   /* this job's step in seconds (0: the same frame again) */
    float speed;                /* ground speed, smoothed (game units a second) */
    float stance;               /* 0 standing .. 1 running (eased) */
    float stance_lin;           /* the same before easing, moved at a bounded rate */
    v4 S;                       /* the clip's chest turn, averaged (character space) */
    v4 D;                       /* the clip's chest now against that average: the motion kept */
    v4 root_t;                  /* the character's place (world) at the last step */
    v4 dp, dv;                  /* the aim's direction (world, lagged) and its rate */
    v4 pp, pv;                  /* the fist's place (world, lagged) and its rate */
    int pos_mode;               /* 1: the fist's lag is clip mode's (live_pos_moving) */
    v4 pt, tv, mo, mv;          /* clip mode: the fist's target at the last step (world), its rate (smoothed), the lag and its rate */
} aim_live;
static aim_live s_live;
static volatile char s_live_busy;

SI v4 live_wvec(const mat* R, v4 v) { return xyz0(add4(scale(R->r[0], X(v)), add4(scale(R->r[1], Y(v)), scale(R->r[2], Z(v))))); }
SI v4 live_lvec(const mat* R, v4 w)
{
    return V(dot3(w, R->r[0]) * rcpf(dot3(R->r[0], R->r[0])), dot3(w, R->r[1]) * rcpf(dot3(R->r[1], R->r[1])), dot3(w, R->r[2]) * rcpf(dot3(R->r[2], R->r[2])), 0);
}
SI float live_angle(v4 q) { const float w = absf(W(q)); return w >= 1.0f ? 0.0f : 2.0f * acos1(w) * (180.0f / PI_); }
/* q's turn cut to at most `most` degrees */
SI v4 live_cap(v4 q, float most)
{
    const float g = live_angle(q);
    return g > most && g > 1e-3f ? norm4(slerp(IDQ, q, most / g)) : q;
}
/* the shortest turn from unit a to unit b (none when they are opposite: the caller caps angles far below that) */
SI v4 live_arc(v4 a, v4 b)
{
    const float d = dot3(a, b);
    if (!(d > -0.999f)) return IDQ;
    return norm4(withw(cross(a, b), F1(1.0f + d)));
}
/* a damped spring of p (rate v) towards T over dt seconds, in steps of at most 1/240 s */
static void live_spring(v4* p, v4* v, v4 T, float dt, float hz, float damp)
{
    const float w = 6.28318531f * hz;
    int n = (int)(dt * 240.0f) + 1; if (n > 60) n = 60;
    const float h = dt / (float)n;
    for (int i = 0; i < n; i++) {
        const v4 acc = sub4(scale(sub4(T, *p), w * w), scale(*v, 2.0f * damp * w));
        *v = add4(*v, scale(acc, h));
        *p = add4(*p, scale(*v, h));
    }
}
SI int live_ok(v4 v) { return !bad3(v) && !aim_bad4(v); }

/* before the aim's chain: the step, the speed, the clip's chest motion. NULL: no live part this job */
static aim_live* live_begin(const anim* a, const amp_pose* P)
{
    if (P->motion_keep <= 0 && P->sway_max <= 0 && P->sway_turn_max <= 0 && P->run_arm >= 1 && P->run_pitch == 0 && P->run_drop == 0 && P->run_chest >= 1) return NULL;
    if (__atomic_test_and_set(&s_live_busy, __ATOMIC_ACQUIRE)) return NULL;
    aim_live* L = &s_live;
    const v4 C = norm4(MP(a, AIM_CHEST)->q), rt = xyz0(a->root.r[3]);
    int32_t d = 0;
    if (L->have) d = (int32_t)((uint32_t)a->now - (uint32_t)L->now);
    float dt = d > 0 ? (float)d * (1.0f / 1440.0f) : 0.0f;
    if (!L->have || d < 0 || dt > 0.25f || !live_ok(L->S) || !live_ok(L->pp) || !live_ok(L->dp) || len3(sub4(rt, L->root_t)) > 500.0f) {
        L->S = C; L->D = IDQ; L->speed = 0; L->stance = L->stance_lin = 0; L->dir_fresh = L->pos_fresh = 1; dt = 0;
        L->shots = amp_aim_shots();
    }
    {
        const int32_t s = amp_aim_shots();
        L->kick = s != L->shots;
        L->shots = s;
    }
    if (dt > 0) {
        const v4 up = norm3or(a->root.r[2], V(0, 0, 1, 0)), mv = sub4(rt, L->root_t);
        const v4 flat = sub4(mv, scale(up, dot3(mv, up)));
        const float sp = len3(flat) / dt, k = dt / 0.15f;
        if (sp == sp && sp < 1e5f) L->speed += (sp - L->speed) * (k < 1 ? k : 1);
        const float m = dt / P->motion_smooth;
        L->S = norm4(slerp(L->S, C, m < 1 ? m : 1));
    }
    const float span = P->run_speed - P->walk_speed;
    float s = span > 1 ? (L->speed - P->walk_speed) / span : (L->speed > P->run_speed);
    s = s > 0 ? (s < 1 ? s : 1) : 0;
    /* the stance changes over 0.4 s at the least (no snap between standing and running), eased at both ends */
    const float step = dt / 0.4f;
    L->stance_lin = s > L->stance_lin ? (s < L->stance_lin + step ? s : L->stance_lin + step) : (s > L->stance_lin - step ? s : L->stance_lin - step);
    s = L->stance_lin;
    L->stance = s * s * (3 - 2 * s);
    L->D = live_cap(aim_short(norm4(qmul(C, conj4(L->S)))), P->motion_max);
    L->root_t = rt; L->now = a->now; L->have = 1; L->dt = dt;
    if (amp_aim_find()) {
        static int32_t last = INT32_MIN / 2;
        if (a->now - last > 2880 || a->now < last) {
            last = a->now;
            fprintf(stderr, "[amp-live] speed %.0f a second, stance %.2f, chest motion kept %.1f deg\n", L->speed, L->stance, live_angle(L->D));
        }
    }
    return L;
}
/* the clip's motion on the aim's turn R (character space) */
SI v4 live_motion(const aim_live* L, const amp_pose* P, v4 R)
{
    if (!L || P->motion_keep <= 0) return R;
    return norm4(qmul(slerp(IDQ, L->D, P->motion_keep), R));
}
/* the lag of the aim's direction: fc the aim (character space, unit); returns the turn that lags it */
static v4 live_dir(aim_live* L, const anim* a, const amp_pose* P, v4 fc)
{
    if (!L || P->sway_turn_max <= 0) return IDQ;
    const v4 fw = norm3or(live_wvec(&a->root, fc), V(1, 0, 0, 0));
    if (L->dir_fresh) { L->dp = fw; L->dv = _mm_setzero_ps(); L->dir_fresh = 0; }
    else if (L->dt > 0) { live_spring(&L->dp, &L->dv, fw, L->dt, P->sway_hz, P->sway_damp); L->dp = norm3or(L->dp, fw); }
    if (L->kick && P->recoil_deg > 0) {                 /* the muzzle kicked up: the spring brings it back */
        const v4 up = norm3or(a->root.r[2], V(0, 0, 1, 0)), ax = cross(L->dp, up);
        const float l = len3(ax);
        if (l > 1e-3f) L->dp = norm3or(qrot(aim_qa(X(ax) / l, Y(ax) / l, Z(ax) / l, P->recoil_deg), L->dp), L->dp);
    }
    v4 q = live_arc(fw, L->dp);
    const float g = live_angle(q);
    if (g > P->sway_turn_max) {                         /* held at the cap: the spring's state too, so it does not wind up */
        q = live_cap(q, P->sway_turn_max);
        L->dp = qrot(q, fw);
        L->dv = scale(L->dv, 0.5f);
    }
    const v4 dl = norm3or(live_lvec(&a->root, L->dp), fc);
    const v4 r = live_arc(fc, dl);
    return live_ok(r) ? r : IDQ;
}
/* clip mode's lag of the fist (live_pos, moving = 1): a spring on the fist's offset driven by the change of the target's
 * speed (smoothed over 0.12 s), not by the speed itself: a steady walk or run leaves the gun where the pose has it; a start,
 * a stop, a turn or a change of aim swings it and it settles */
static v4 live_pos_moving(aim_live* L, const mat* R, const amp_pose* P, v4 T, v4 fwd)
{
    if (L->pos_fresh || L->pos_mode != 1 || !live_ok(L->pt) || !live_ok(L->tv) || !live_ok(L->mo) || !live_ok(L->mv)) {
        L->mo = L->mv = L->tv = _mm_setzero_ps(); L->pt = T; L->pos_fresh = 0; L->pos_mode = 1;
    } else if (L->dt > 0) {
        v4 Tv = scale(sub4(T, L->pt), 1.0f / L->dt);
        if (bad3(Tv) || len3(Tv) > 2000.0f) Tv = L->tv;              /* (a jump of the character: no swing) */
        const float k = L->dt / 0.12f;
        const v4 tv = add4(L->tv, scale(sub4(Tv, L->tv), k < 1 ? k : 1));
        const v4 A = scale(sub4(tv, L->tv), 1.0f / L->dt);
        L->tv = xyz0(tv);
        const float w = 6.28318531f * P->sway_hz;
        int n = (int)(L->dt * 240.0f) + 1; if (n > 60) n = 60;
        const float h = L->dt / (float)n;
        for (int i = 0; i < n; i++) {
            const v4 acc = sub4(sub4(scale(L->mo, -w * w), scale(L->mv, 2.0f * P->sway_damp * w)), A);
            L->mv = xyz0(add4(L->mv, scale(acc, h)));
            L->mo = xyz0(add4(L->mo, scale(L->mv, h)));
        }
    }
    L->pt = T;
    if (L->kick) L->mo = xyz0(add4(L->mo, live_wvec(R, add4(scale(fwd, -P->recoil_back), V(0, 0, P->recoil_up, 0)))));
    L->kick = 0;
    const float n = len3(L->mo);
    if (n > P->sway_max) { L->mo = scale(L->mo, P->sway_max / n); L->mv = scale(L->mv, 0.5f); }
    const v4 r = live_lvec(R, L->mo);
    return live_ok(r) ? r : _mm_setzero_ps();
}/* the lag of the fist's place: at the target (character space); returns the offset to add (character space) */
static v4 live_pos(aim_live* L, const anim* a, const amp_pose* P, v4 at, v4 fwd, int moving)
{
    if (!L || P->sway_max <= 0) return _mm_setzero_ps();
    const mat* R = &a->root;
    const v4 T = add4(live_wvec(R, at), xyz0(R->r[3]));
    if (moving) return live_pos_moving(L, R, P, T, fwd);
    L->pos_mode = 0;
    if (L->pos_fresh) { L->pp = T; L->pv = _mm_setzero_ps(); L->pos_fresh = 0; }
    else if (L->dt > 0) live_spring(&L->pp, &L->pv, T, L->dt, P->sway_hz, P->sway_damp);
    if (L->kick) L->pp = add4(L->pp, live_wvec(R, add4(scale(fwd, -P->recoil_back), V(0, 0, P->recoil_up, 0))));
    L->kick = 0;
    v4 o = sub4(L->pp, T);
    const float n = len3(o);
    if (n > P->sway_max) { o = scale(o, P->sway_max / n); L->pp = add4(T, o); L->pv = scale(L->pv, 0.5f); }
    const v4 r = live_lvec(R, o);
    return live_ok(r) ? r : _mm_setzero_ps();
}SI void live_end(aim_live* L) { if (L) __atomic_clear(&s_live_busy, __ATOMIC_RELEASE); }
#endif
