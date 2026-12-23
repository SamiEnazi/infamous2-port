/* pc_trail_sim.h -- the life of trails and streaks on the CPU (pc/arcs, PS3_PC_TRAILS): what is left of the jobs 205 and 207
 * once the GPU makes the picture (libs/video/pc_trail_eval.h). No guest memory in here: inf2_trails.c brings the settings, the
 * births and the planes; tests/test_pc_trails.c runs it beside the jobs.
 *
 * When what happens:
 *   once per piece      tr_birth_*: its place, speed or sides, life (the jobs' formulas and random numbers)
 *   when one is due     the dead are taken out (tr_node.due: no loop to find out)
 *   per 1/30 s of game  a trail's box; the streaks nobody sees are dropped, where the emitter wants that
 *   per update          pieces against the planes, only for emitters that have planes
 *   per drawn frame and node in view   tr_record_*: 32 (trail) or 48 bytes a piece, no maths
 * The PS3's jobs worked out every point of every piece on every run. */
#ifndef PC_TRAIL_SIM_H
#define PC_TRAIL_SIM_H
#include <stdlib.h>
#include "pc_arc_sim.h"

#define TR_TICK   48u                      /* 1/30 s */
#define TR_AHEAD  48u                      /* a hit is found this long before it happens, so that no drawn frame is late for it */
#define TR_BOUNCE 384u                     /* no new piece from a hit at this many */

typedef struct {                           /* a streak as its record has it; a trail: b unused */
    float p[3]; uint32_t born;
    float v[3], life;                      /* speed / the first side */
    float b[3], turn;
    uint16_t key, met;                     /* a trail: its colour; its end at a plane is known */
} tr_piece;
typedef struct { tr_piece* pc; uint32_t n, room, due, tick, last; int moved; av3 lo, hi; } tr_node;

/* ---- the jobs' random numbers (fx_core.h) ---- */
typedef struct { uint32_t table[32], x, last; int on; } tr_rnd;
static inline void tr_seed(tr_rnd* j, uint32_t seed) { j->x = seed; j->on = 0; }
static inline uint32_t tr_next(tr_rnd* j) { return j->x = j->x * 0x19660Du + 0x3C6EF35Fu; }
static uint32_t tr_30(tr_rnd* j)
{
    if (!j->on) {
        for (int i = 0; i < 8; i++) tr_next(j);
        for (int i = 0; i < 32; i++) j->table[i] = tr_next(j);
        j->last = j->table[31]; j->on = 1;
    }
    uint32_t* s = &j->table[j->last & 31u];
    const uint32_t v = *s;
    *s = tr_next(j); j->last = v;
    return v & 0x3FFFFFFFu;
}
static inline float tr_01(tr_rnd* j) { return (float)(int32_t)tr_30(j) * 0x1p-30f; }
static inline float tr_between(tr_rnd* j, const float r[2]) { const float u = tr_01(j); return (float)((double)(r[1] - r[0]) * u + r[0]); }

/* seconds or ticks to whole ticks, whatever they are */
static inline uint32_t tr_ticks(float t) { return (uint32_t)(int32_t)(t > -1e9f ? (t < 1e9f ? t + 0.5f : 1e9f) : t <= -1e9f ? -1e9f : 0.0f); }
static inline float tr_age(uint32_t born, uint32_t now) { return (float)(int32_t)(now - born) * (1.0f / ARC_HZ); }
static inline float tr_bound(float v, float m) { return v > -m ? (v < m ? v : m) : v <= -m ? -m : 0.0f; }
static inline av3 tr_v3(const float f[3]) { return av(f[0], f[1], f[2]); }
static inline void tr_put3(float o[3], av3 v) { o[0] = tr_bound(v.x, PC_REC_LIMIT); o[1] = tr_bound(v.y, PC_REC_LIMIT); o[2] = tr_bound(v.z, PC_REC_LIMIT); }

typedef struct { av3 x, y, z, t; } tr_mat;                                      /* columns */
static inline av3 tr_turn(const tr_mat* m, av3 v) { return av_mad(m->z, v.z, av_mad(m->y, v.y, av_mul(m->x, v.x))); }
static inline av3 tr_place(const tr_mat* m, av3 v) { return av_add(tr_turn(m, v), m->t); }
static inline tr_mat tr_columns(const uint8_t* p) { const tr_mat m = { ab_v3(p), ab_v3(p + 16), ab_v3(p + 32), ab_v3(p + 48) }; return m; }
static inline tr_mat tr_rows(const uint8_t* p)                                  /* 3 rows of 4 */
{
    float r[3][4]; for (int k = 0; k < 3; k++) ab_f4(r[k], p + 16 * k);
    const tr_mat m = { av(r[0][0], r[1][0], r[2][0]), av(r[0][1], r[1][1], r[2][1]), av(r[0][2], r[1][2], r[2][2]), av(r[0][3], r[1][3], r[2][3]) };
    return m;
}
/* planes n.p = d of the world in the space m leads to, n 1 long */
static void tr_plane_in(float o[4], const float w[4], const tr_mat* m)
{
    const av3 a = av_cross(m->y, m->z), b = av_cross(m->z, m->x), c = av_cross(m->x, m->y);
    const float det = av_dot(c, m->z), k = fabsf(det) > 1e-20f ? 1.0f / det : 0.0f;
    const av3 n = av_mul(av_mad(c, w[2], av_mad(b, w[1], av_mul(a, w[0]))), k);
    const float l = av_len(n), s = l > 1e-15f ? 1.0f / l : 0.0f, d = w[3] + av_dot(m->t, n);
    o[0] = n.x * s; o[1] = n.y * s; o[2] = n.z * s; o[3] = d * s;
}

/* ---- settings: the definition's two runs (header +0x140 .. +0x1DF, then +0x1E0 of the job) ---- */
#define TR_DEF_A 0xA0u
#define TR_DEF_S 0x10u                     /* a streak's second run */
#define TR_DEF_T 0x40u                     /* a trail's */
typedef struct {
    uint8_t raw[TR_DEF_A + TR_DEF_T];
    int have, kind;
    float size[3], alpha[3], far1, far_k, life[2], big[2], lo, hi, size_max;
    float turns, keep_age, keep_far; int drop, on_and_on, any_turn;             /* streak */
    float at0[3], at1[3], dir[3], speed[2], off[2], up[2], spread, squash, share, slip[2], back[2], stray, trail;
    uint32_t shape, aim, follow, npts, ntris, steps, keys, own;                 /* trail */
    int bad;                                                                    /* settings no piece can be made with */
} tr_style;
static int tr_style_read(tr_style* s, int kind, const uint8_t* a, const uint8_t* b)      /* 1 = changed */
{
    const uint32_t nb = kind == PC_REC_STREAKS ? TR_DEF_S : TR_DEF_T;
    if (s->have && s->kind == kind && !memcmp(s->raw, a, TR_DEF_A) && !memcmp(s->raw + TR_DEF_A, b, nb)) return 0;
    memset(s, 0, sizeof *s);
    memcpy(s->raw, a, TR_DEF_A); memcpy(s->raw + TR_DEF_A, b, nb); s->have = 1; s->kind = kind;
#define H(o) (s->raw + ((o) - 0x140))
#define P2(f, o) (f)[0] = ab_f(H(o)), (f)[1] = ab_f(H((o) + 4))
#define P3(f, o) (f)[0] = ab_f(H(o)), (f)[1] = ab_f(H((o) + 4)), (f)[2] = ab_f(H((o) + 8))
    P2(s->life, 0x19C);
    const float n1 = ab_f(H(0x17C)), f1 = ab_f(H(0x180));
    s->far1 = kind == PC_REC_STREAKS ? n1 : f1; s->far_k = 1.0f / fmaxf(1.0f, f1 - n1);
    if (kind == PC_REC_STREAKS) {
        P3(s->size, 0x164); P3(s->alpha, 0x170); P2(s->big, 0x1A4);
        s->lo = ab_f(H(0x1AC)); s->hi = ab_f(H(0x1B0));
        s->size_max = fmaxf(fminf(a_poly_max(s->size), fabsf(s->hi)), fabsf(s->lo));
        s->turns = ab_f(H(0x1E0)); s->keep_age = ab_f(H(0x1E4)); s->keep_far = ab_f(H(0x1E8));
        s->drop = H(0x1EC)[0] != 0; s->on_and_on = H(0x1ED)[0] != 0; s->any_turn = H(0x1EE)[0] != 0;
    } else {
        P3(s->at0, 0x140); P3(s->at1, 0x14C); P3(s->dir, 0x158);
        P2(s->speed, 0x184); P2(s->off, 0x18C); P2(s->up, 0x194);
        s->shape = ab_u32(H(0x1B4)); s->aim = ab_u32(H(0x1B8)); s->follow = ab_u32(H(0x1BC));
        s->spread = ab_f(H(0x1C0)); s->squash = ab_f(H(0x1C4)); s->share = ab_f(H(0x1C8));
        s->npts = ab_u32(H(0x1CC)) >> 16; s->ntris = ab_u32(H(0x1CC)) & 0xFFFFu;
        P3(s->size, 0x1F0); P2(s->back, 0x1FC); P2(s->slip, 0x204); s->stray = ab_f(H(0x20C));
        s->trail = fmaxf(ab_f(H(0x210)), 0.0f); s->steps = H(0x214)[0]; s->keys = H(0x215)[0]; s->own = H(0x216)[0] != 0;
        s->size_max = a_poly_max(s->size);
        s->bad = s->shape > 2 || s->aim > 2 || (s->aim == 2 && s->shape != 2) || (s->shape == 2 && (!s->npts || !s->ntris)) || s->keys > 56;
    }
#undef H
#undef P2
#undef P3
    return 1;
}

/* ---- pieces ---- */
static void tr_free(tr_node* n) { free(n->pc); memset(n, 0, sizeof *n); }
static tr_piece* tr_new(tr_node* n)
{
    if (n->n >= PC_PIECE_MAX) return NULL;
    if (n->n == n->room) {
        const uint32_t room = n->room ? n->room * 2u : 32u;
        tr_piece* p = (tr_piece*)realloc(n->pc, room * sizeof *p);
        if (!p) return NULL;
        n->pc = p; n->room = room;
    }
    tr_piece* p = &n->pc[n->n++];
    memset(p, 0, sizeof *p);
    n->moved = 1;
    return p;
}
static void tr_until(tr_node* n, const tr_style* s, const tr_piece* p, int first)        /* when the next one is over */
{
    const uint32_t end = p->born + tr_ticks((p->life + (s->kind == PC_REC_TRAILS ? s->trail : 0.0f)) * ARC_HZ);
    if (first || (int32_t)(end - n->due) < 0) n->due = end;
}
static inline int tr_over(const tr_style* s, const tr_piece* p, uint32_t now)
{
    const float age = tr_age(p->born, now);
    return s->kind == PC_REC_STREAKS ? !(p->life > age) : !(p->life > age) && !(p->life + s->trail - age > 0.0f);
}

/* the pieces of one block of births (144 bytes, job 207's emitter) */
static void tr_birth_streaks(tr_node* nd, const tr_style* s, tr_rnd* j, const uint8_t* e, uint32_t clock)
{
    const int32_t n = (int32_t)ab_u32(e + 0x40);
    const tr_mat m = tr_columns(e);
    const av3 at0 = ab_v3(e + 0x50), step = ab_v3(e + 0x60);
    const uint32_t now = clock + tr_ticks(ab_f(e + 0x70) * ARC_HZ);
    const float later = ab_f(e + 0x74) * ARC_HZ;
    for (int32_t i = 0; i < n; i++) {
        tr_piece* p = tr_new(nd);
        if (!p) return;
        p->life = tr_bound(tr_between(j, s->life), 1e5f); if (p->life < 0.0f) p->life = 0.0f;
        p->born = now + tr_ticks((float)i * later);
        p->turn = s->any_turn ? tr_01(j) : 0.0f;
        const float size = tr_between(j, s->big);
        tr_put3(p->p, tr_place(&m, av_mad(step, (float)i, at0)));
        tr_put3(p->v, av_mul(m.x, size)); tr_put3(p->b, av_mul(m.y, size));
        tr_until(nd, s, p, nd->n == 1u);
    }
}
/* n pieces of an emission (256 bytes, job 205's); mesh: big-endian points (16 bytes) and triangles (12), or NULL.
 * m: the world into the emitter's space */
static void tr_birth_trails(tr_node* nd, const tr_style* s, tr_rnd* j, const uint8_t* e, const uint8_t* pts, const uint8_t* tris, const tr_mat* m, uint32_t clock, uint32_t n)
{
    const av3 X1 = av(1, 0, 0), Y1 = av(0, 1, 0);
    if (s->bad || (s->shape == 2 && (!pts || !tris))) return;
    const float updiff = s->up[1] - s->up[0], upmid = updiff * 0.5f + s->up[0] + 1.57079625f;
    const int still = fabsf(s->speed[0]) < 1.0e-4f && fabsf(s->speed[1]) < 1.0e-4f, at_start = fabsf(s->off[0]) < 1.0e-4f && fabsf(s->off[1]) < 1.0e-4f;
    const float around_step = ab_f(e + 0xF4), time_step = ab_f(e + 0xE4) * ARC_HZ;
    const uint32_t now = clock + tr_ticks(ab_f(e + 0xE0) * ARC_HZ);
    const av3 move0 = ab_v3(e + 0xC0), move1 = ab_v3(e + 0xD0), aim = tr_v3(s->dir);
    const tr_mat world = tr_columns(e), spin = tr_columns(e + 0x40), moving = tr_columns(e + 0x80);
    float around = ab_f(e + 0xF0);
    for (uint32_t i = 0; i < n; i++) {
        av3 pos, dir = X1, vel = av(0, 0, 0);
        if (s->shape == 0) pos = tr_v3(s->at0);
        else if (s->shape == 1) {
            float c[3];
            for (int k = 0; k < 3; k++) { const float r[2] = { s->at0[k], s->at1[k] }; c[k] = tr_between(j, r); }
            pos = tr_v3(c);
        } else {                                                                /* a triangle by its share, then a place on it */
            float left = s->share * tr_01(j) - ab_f(tris);
            const uint8_t* t = tris;
            for (uint32_t k = 1; left > 0.0f && k < s->ntris; k++) { t += 12; left -= ab_f(t); }
            const uint32_t i0 = ab_u32(t + 4) >> 16, i1 = ab_u32(t + 4) & 0xFFFFu, i2 = ab_u32(t + 8) >> 16;
            if (i0 >= s->npts || i1 >= s->npts || i2 >= s->npts) return;
            const av3 a = ab_v3(pts + i0 * 16u), b = ab_v3(pts + i1 * 16u), c = ab_v3(pts + i2 * 16u);
            float u = tr_01(j), v = tr_01(j);
            if (u + v > 1.0f) { u = 1.0f - u; v = 1.0f - v; }
            pos = av_mad(c, 1.0f - u - v, av_mad(a, u, av_mul(b, v)));
            if (s->aim == 2) dir = av_unit(av_cross(av_sub(b, a), av_sub(c, a)), X1);
        }
        pos = av_mad(move1, (float)i, av_add(pos, move0));
        if (!still) {
            if (s->aim == 0) dir = aim;
            else if (s->aim == 1) dir = av_unit(av_sub(pos, aim), X1);
            if (!at_start) pos = av_mad(dir, tr_between(j, s->off), pos);
            float az = around, el = upmid;
            if (s->spread != 0.0f) {
                az = s->spread * (tr_01(j) - 0.5f) * around_step + around;
                el = s->spread * (tr_01(j) - 0.5f) * updiff + upmid;
            }
            const float speed = tr_between(j, s->speed);
            az = tr_bound(az, 1e4f); el = tr_bound(el, 1e4f);
            const float ce = cosf(el), lx = ce * cosf(az) * speed, ly = ce * sinf(az) * speed, lz = speed * sinf(el) * s->squash;
            av3 side = av_cross(X1, dir);
            if (av_dot(side, side) < 1.0e-4f) side = av_cross(Y1, dir);
            const av3 top = av_unit(av_cross(dir, side), Y1);
            side = av_unit(side, X1);
            vel = av_mad(dir, lz, av_mad(top, ly, av_mul(side, lx)));
            around += around_step;
        }
        const uint32_t born = now + tr_ticks((float)i * time_step);
        float life = tr_bound(tr_between(j, s->life), 1e5f);
        if (life < 6.103515625e-5f) life = 0.0f;                                /* as the job's halves: no life at all, but one drawn trail long */
        const uint32_t pick = tr_30(j) % 255u + 1u;
        uint32_t key = 0;
        if (s->keys > 1 && pick > e[0xF9]) for (key = 1; key < s->keys - 1 && 0xF9u + key < 0x100u && pick > e[0xF9 + key]; key++) { }
        if (e[0xF8]) {                                                          /* it stays where it began while the emitter moves on */
            const av3 w = tr_place(&world, pos);
            av3 v = vel;
            if (s->follow == 0) v = av_add(tr_turn(&world, vel), tr_place(&spin, w));
            else if (s->follow == 1) v = tr_turn(&world, vel);
            else if (s->follow > 3) v = av(0, 0, 0);
            pos = tr_place(m, w);
            vel = s->follow == 3 ? v : tr_turn(m, av_sub(v, tr_place(&moving, w)));
        }
        tr_piece* p = tr_new(nd);
        if (!p) return;
        tr_put3(p->p, pos); tr_put3(p->v, vel);
        p->born = born; p->life = life; p->key = (uint16_t)key;
        tr_until(nd, s, p, nd->n == 1u);
    }
}

/* the pieces against the planes (of the emitter's space): one that has gone behind a plane ends where it met it, and one that
 * bounces off begins there. Looked for `ahead` ticks before it happens: a piece not yet born is not drawn. */
static void tr_hits(tr_node* nd, const tr_style* s, tr_rnd* j, const float (*planes)[4], uint32_t nplanes, av3 pull, uint32_t now, uint32_t ahead)
{
    for (uint32_t i = 0; i < nd->n; i++) {
        tr_piece* p = &nd->pc[i];
        const float at_now = tr_age(p->born, now), age = at_now + (float)ahead / ARC_HZ;
        if (p->met || age < 0.0f || !(p->life > at_now)) continue;
        const av3 p0 = tr_v3(p->p), v0 = tr_v3(p->v), dv = av_mul(pull, age);
        const av3 vel = av_add(v0, dv), pos = av_mad(av_mad(dv, 0.5f, v0), age, p0);
        float t = 0.0f; uint32_t hit = nplanes;                                 /* the plane it meets first, and when */
        for (uint32_t k = 0; k < nplanes; k++) {
            const av3 pl = tr_v3(planes[k]);
            const float d = planes[k][3];
            if (!(av_dot(pl, pos) - d < 0.0f) || av_dot(vel, pl) > 0.0f) continue;
            const float a = av_dot(pull, pl) * 0.5f, b = av_dot(v0, pl), c = av_dot(p0, pl) - d;
            float z;                                                            /* 0 of a z^2 + b z + c */
            if (fabsf(a) < 1.0e-4f) z = fabsf(b) < 1.0e-4f ? age : -c / b;
            else {
                const float disc = b * b - a * 4.0f * c;
                if (!(disc >= 0.0f)) z = 0.0f;
                else {
                    const float r = sqrtf(disc);
                    if (r < 1.0e-4f) z = b * -0.5f / a;
                    else {
                        const float q = ((b < 0.0f ? -r : r) + b) * -0.5f, t0 = q / a, t1 = q != 0.0f ? c / q : t0;
                        const float lo = fminf(t0, t1), hi = fmaxf(t0, t1);
                        z = lo < 1.0e-4f ? hi : lo;
                    }
                }
            }
            if (z > p->life) continue;
            if (!(z > 0.0f)) z = 0.0f;                                          /* it began behind it */
            if (hit == nplanes || z < t) { t = z; hit = k; }
        }
        if (hit < nplanes) {
            const av3 pl = tr_v3(planes[hit]);
            nd->moved = 1; p->met = 1;
            if (!(t > 0.0f) || nd->n >= TR_BOUNCE) { p->life = fmaxf(fmaxf(t, at_now), 0.0f); tr_until(nd, s, p, 0); continue; }
            const float life = p->life;
            p->life = t; tr_until(nd, s, p, 0);
            const av3 dt = av_mul(pull, t), at = av_mad(av_mad(dt, 0.5f, v0), t, p0);
            av3 v = av_add(v0, dt);
            const float into = av_dot(pl, v);
            if (into > -1.0e-4f) continue;
            const av3 in = av_mul(pl, into), along = av_sub(v, in);
            const float keep = 1.0f - tr_between(j, s->slip), back = tr_between(j, s->back);
            v = av_sub(av_mul(along, keep), av_mul(in, back));
            const float l = av_dot(v, v);
            if (l > 1.0e-4f) {                                                  /* turned some way to a random direction away from the plane */
                float r[3];
                for (int q = 0; q < 3; q++) r[q] = tr_01(j) * 200.0f - 100.0f;
                av3 way = av_unit(tr_v3(r), av(0, 0, 1));
                if (av_dot(way, pl) < 0.0f) way = av_mul(way, -1.0f);
                v = av_mad(av_sub(av_mul(way, sqrtf(l)), v), s->stray, v);
            }
            const uint32_t born = p->born + tr_ticks(t * ARC_HZ), key = p->key;
            tr_piece* q = tr_new(nd);                                           /* p may have moved with the array */
            if (q) { tr_put3(q->p, at); tr_put3(q->v, v); q->born = born; q->life = fmaxf(life - t, 0.0f); q->key = (uint16_t)key; tr_until(nd, s, q, 0); }
        }
    }
}

static inline void tr_grow(tr_node* n, av3 at, float r)
{
    n->lo = av(fminf(n->lo.x, at.x - r), fminf(n->lo.y, at.y - r), fminf(n->lo.z, at.z - r));
    n->hi = av(fmaxf(n->hi.x, at.x + r), fmaxf(n->hi.y, at.y + r), fmaxf(n->hi.z, at.z + r));
}
/* the largest value of one axis' path is where its speed is 0, if that is on the way */
static inline void tr_path(tr_node* n, const tr_piece* p, av3 pull, float t0, float t1, float r)
{
    const float a[3] = { pull.x, pull.y, pull.z };
    float t[5] = { t0, t1 }; int k = 2;
    for (int q = 0; q < 3; q++) if (fabsf(a[q]) > 1e-12f) { const float z = -p->v[q] / a[q]; if (z > t0 && z < t1) t[k++] = z; }
    for (int q = 0; q < k; q++) tr_grow(n, av_mad(av_mad(pull, 0.5f * t[q], tr_v3(p->v)), t[q], tr_v3(p->p)), r);
}
/* how much of a streak is seen, as the job has it */
static float tr_seen(const arc_frame* f, const tr_style* s, float t, av3 from_eye, float dist)
{
    float a = a_01(a_poly(s->alpha, t)) * a_01((s->far1 - dist) * s->far_k);
    if (a > 0.0f && f->use_grid) a *= 1.0f - arc_grid(f, from_eye);
    if (a > 0.0f && f->use_depth) a *= 1.0f - a_01(a_poly(f->d_poly, a_01((from_eye.x * f->fwd[0] + from_eye.y * f->fwd[1] + from_eye.z * f->fwd[2]) * f->d_mul + f->d_add) * f->d_scale));
    return a;
}
/* After births and hits: the dead go, the unseen where the emitter wants it, and the box is made again when something changed or
 * a tick has gone by. pull: a trail's. Returns how many are left. */
static uint32_t tr_update(tr_node* n, const tr_style* s, const arc_frame* f, av3 pull)
{
    const uint32_t now = f->now, tick = now / TR_TICK;
    const int streak = s->kind == PC_REC_STREAKS, new_tick = tick != n->tick, sweep = streak && s->drop && new_tick;
    if (n->n && ((int32_t)(now - n->due) >= -1 || sweep)) {                     /* (-1: the end is rounded to a tick) */
        uint32_t k = 0;
        for (uint32_t i = 0; i < n->n; i++) {
            const tr_piece* p = &n->pc[i];
            if (tr_over(s, p, now)) continue;
            if (sweep) {
                const float age = tr_age(p->born, now);
                const av3 at = tr_v3(p->p), v = av_sub(at, f->eye);
                const float dist = av_len(v);
                if (!(s->keep_age > age) && !(s->keep_far > dist)) {
                    const float t = age / p->life, size = fmaxf(fminf(a_poly(s->size, t), s->hi), s->lo), r = fabsf(size) * av_len(tr_v3(p->v)) * 0.70710678f;
                    int out = tr_seen(f, s, t, v, dist) < 1.0f / 255.0f;
                    for (int q = 0; q < 4 && !out; q++) out = f->planes[q][0] * at.x + f->planes[q][1] * at.y + f->planes[q][2] * at.z - f->planes[q][3] + r < 0.0f;
                    if (out) continue;
                }
            }
            if (k != i) n->pc[k] = *p;
            k++;
        }
        if (k != n->n) { n->n = k; n->moved = 1; }
        for (uint32_t i = 0; i < k; i++) tr_until(n, s, &n->pc[i], i == 0u);
    }
    if (n->moved || (new_tick && !streak)) {
        n->lo = av(1e30f, 1e30f, 1e30f); n->hi = av(-1e30f, -1e30f, -1e30f);
        const uint32_t gap = now - n->last, to = now + TR_TICK + (gap < TR_TICK ? TR_TICK : gap < 480u ? gap : 480u);   /* true until the box is made again */
        for (uint32_t i = 0; i < n->n; i++) {
            const tr_piece* p = &n->pc[i];
            if (streak) { tr_grow(n, tr_v3(p->p), s->size_max * fmaxf(av_len(tr_v3(p->v)), av_len(tr_v3(p->b))) * 1.41421356f * 0.5f); continue; }
            const float end = fminf(fmaxf(tr_age(p->born, to), 0.0f), fmaxf(p->life, 0.0f)), from = fminf(fmaxf(tr_age(p->born, now) - s->trail, 0.0f), end);
            tr_path(n, p, pull, from, end, s->size_max);
        }
        if (!n->n) n->lo = n->hi = av(0, 0, 0);
        n->moved = 0; n->last = now;
    }
    n->tick = tick;
    return n->n;
}

/* ---- records ---- */
static inline float tr_bits(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }
static inline void tr_row(float r[4], float a, float b, float c, float d) { r[0] = a; r[1] = b; r[2] = c; r[3] = d; }
/* the picture the pieces' light fade looks at: once per frame of the game that has one */
static uint32_t tr_record_fade(float (*r)[4], const arc_frame* f)
{
    if (!f->use_grid) return 0;
    tr_row(r[0], tr_bits((uint32_t)PC_REC_FADE << 24), 0, 0, 0);
    for (int k = 0; k < 3; k++) memcpy(r[1 + k], f->view[k], 16);
    memcpy(r[4], f->g_sub, 16); memcpy(r[5], f->g_mul, 16);
    tr_row(r[6], f->g_poly[0], f->g_poly[1], f->g_poly[2], 0);
    memcpy(r[7], f->grid, 64u * 36u * 4u);
    return PC_FADE_RECROWS;
}
/* corners: a streak's 4 x 4 numbers; a trail's 2. eye: in the space of the pieces. The rows used, 0 = nothing to draw. */
static uint32_t tr_record(float (*r)[4], const tr_node* n, const tr_style* s, const arc_frame* f, av3 eye, av3 pull, uint32_t fade, const float* corners, uint32_t now)
{
    const int streak = s->kind == PC_REC_STREAKS;
    const uint32_t head = streak ? PC_STREAK_HEAD : PC_TRAIL_HEAD, per = streak ? PC_STREAK_ROWS : PC_TRAIL_ROWS;
    uint32_t k = 0;
    for (uint32_t i = 0; i < n->n; i++) {
        const tr_piece* p = &n->pc[i];
        if ((int32_t)(now - p->born) < 0 || tr_over(s, p, now)) continue;
        float (*o)[4] = r + head + per * k++;
        if (streak) { memcpy(o[0], p, 48); continue; }
        const int32_t since = (int32_t)(now - p->born), most = 0x7FFFFF;
        memcpy(o[0], p->p, 12); o[0][3] = tr_bits(((uint32_t)-(since < most ? since : most) & 0xFFFFFFu) | (p->key < 55u ? p->key : 55u) << 24);
        memcpy(o[1], p->v, 12); o[1][3] = p->life;
    }
    if (!k) return 0;
    const uint32_t keys = s->keys ? s->keys : 1u;
    const uint32_t flags = (f->use_depth ? 1u : 0u) | (streak ? (s->on_and_on ? 4u : 0u) : (s->own ? 2u : 0u) | (keys < 56u ? keys : 56u) << 8);
    tr_row(r[0], tr_bits(k | (uint32_t)s->kind << 24), tr_bits(streak ? 0u : s->steps), tr_bits(f->use_grid ? fade : 0u), tr_bits(flags));
    tr_row(r[1], eye.x, eye.y, eye.z, tr_bits(now));
    tr_row(r[2], s->size[0], s->size[1], s->size[2], streak ? s->lo : s->trail);
    if (streak) tr_row(r[3], s->alpha[0], s->alpha[1], s->alpha[2], s->hi); else tr_row(r[3], pull.x, pull.y, pull.z, 0);
    tr_row(r[4], s->far1, s->far_k, s->turns, 0);
    tr_row(r[5], f->fwd[0], f->fwd[1], f->fwd[2], 0);
    tr_row(r[6], f->d_mul, f->d_add, f->d_scale, 0);
    tr_row(r[7], f->d_poly[0], f->d_poly[1], f->d_poly[2], 0);
    if (streak) memcpy(r[8], corners, 64);
    else {
        tr_row(r[8], corners[0], corners[1], 0, 0);
        memset(r[9], 0, (PC_TRAIL_HEAD - 9u) * 16u);                            /* the word before the first colour and the colours */
        const uint32_t have = (TR_DEF_A + TR_DEF_T - (0x1DCu - 0x140u)) & ~3u, want = 4u * (keys + 1u);
        memcpy(r[9], s->raw + (0x1DCu - 0x140u), want < have ? want : have);
    }
    return head + per * k;
}
#endif
