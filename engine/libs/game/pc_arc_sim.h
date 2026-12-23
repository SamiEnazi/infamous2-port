/* pc_arc_sim.h -- the life of lightning arcs on the CPU (pc/arcs, PS3_PC_ARCS): what is left of job 217 once the GPU makes
 * the shapes (libs/video/pc_arcs.h). No guest memory in here: inf2_arcs.c brings the emitter's settings and ends and takes
 * the counts, the box and the light; tests/test_pc_arcs.c runs it against the job.
 *
 * A node = one burst of arcs of an emitter, at most ARC_ITEMS of them. When it happens:
 *   once per arc        arc_spawn: life, texture, colour, swing rates, its branches; how wide its zigzag is (one evaluation)
 *   per 1/30 s of game  the emitter's light from its whole arcs
 *   per update          the box from the ends and what was kept of the arcs (no loop over them), dead arcs when one is due
 *   per drawn frame and node in view   arc_record: 80 bytes per arc
 * The PS3's job did all of it, and every arc's 21 x 7 random numbers and its vertices, on every run. */
#ifndef PC_ARC_SIM_H
#define PC_ARC_SIM_H
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "../video/pc_arcs.h"

#define ARC_ITEMS 128u
#define ARC_CAP   64u                     /* no more branches once a node has made this many arcs */
#define ARC_HZ    1440.0f                 /* the game clock */
#define ARC_LIGHT_JOINT 18u               /* 87% of the way */

typedef struct { float x, y, z; } av3;
static inline av3 av(float x, float y, float z) { av3 r = { x, y, z }; return r; }
static inline av3 av_add(av3 a, av3 b) { return av(a.x + b.x, a.y + b.y, a.z + b.z); }
static inline av3 av_sub(av3 a, av3 b) { return av(a.x - b.x, a.y - b.y, a.z - b.z); }
static inline av3 av_mul(av3 a, float s) { return av(a.x * s, a.y * s, a.z * s); }
static inline av3 av_mad(av3 a, float s, av3 b) { return av(a.x * s + b.x, a.y * s + b.y, a.z * s + b.z); }
static inline float av_dot(av3 a, av3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline av3 av_cross(av3 a, av3 b) { return av(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
static inline float av_len(av3 a) { const float d = av_dot(a, a); return d > 1e-30f ? sqrtf(d) : 0.0f; }
static inline av3 av_unit(av3 a, av3 other) { const float d = av_dot(a, a); return d > 1e-30f && d < 1e30f ? av_mul(a, 1.0f / sqrtf(d)) : other; }
static inline av3 av_lerp(av3 a, av3 b, float t) { return av_add(a, av_mul(av_sub(b, a), t)); }
static inline float a_01(float v) { return v > 0.0f ? (v < 1.0f ? v : 1.0f) : 0.0f; }          /* (not a number = 0) */
static inline float a_poly(const float p[3], float x) { return p[0] + x * p[1] + x * x * p[2]; }
static inline float a_poly_max(const float p[3])            /* the largest |value| over 0..1 */
{
    float m = fmaxf(fabsf(p[0]), fabsf(p[0] + p[1] + p[2]));
    if (fabsf(p[2]) > 1e-12f) { const float x = -0.5f * p[1] / p[2]; if (x > 0.0f && x < 1.0f) m = fmaxf(m, fabsf(a_poly(p, x))); }
    return m;
}
static inline float a_wrap(float x) { return x - (float)(int32_t)(x < 0.0f ? x - 0.5f : x + 0.5f); }

/* big-endian settings, bounded: whatever the bytes are, a number comes out */
static inline uint32_t ab_u32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline float ab_f(const uint8_t* p) { const uint32_t v = ab_u32(p); float f; memcpy(&f, &v, 4); return f > -1e12f ? (f < 1e12f ? f : 1e12f) : f <= -1e12f ? -1e12f : 0.0f; }
static inline av3 ab_v3(const uint8_t* p) { return av(ab_f(p), ab_f(p + 4), ab_f(p + 8)); }

/* ---- the frame: the camera block the effects fill at the start of their step (job 217's E+0x000..0x13F) ---- */
typedef struct {
    uint32_t now; av3 eye; float glow;                      /* game clock; the scene's glow */
    float view[4][4], fwd[4], planes[4][4];                 /* rows as the job reads them */
    int use_grid, use_depth;
    float g_sub[4], g_mul[4], g_poly[3], d_mul, d_add, d_scale, d_poly[3];
    const uint8_t* grid;                                    /* 64 x 36 x 4, NULL = none */
} arc_frame;
static inline void ab_f4(float o[4], const uint8_t* p) { for (int k = 0; k < 4; k++) o[k] = ab_f(p + 4 * k); }
static void arc_frame_read(arc_frame* f, const uint8_t* E, const uint8_t* grid)
{
    ab_f4(f->fwd, E);
    for (int k = 0; k < 4; k++) { ab_f4(f->view[k], E + 0x10 + 16 * k); ab_f4(f->planes[k], E + 0xA0 + 16 * k); }
    ab_f4(f->g_sub, E + 0x50); ab_f4(f->g_mul, E + 0x60);
    for (int k = 0; k < 3; k++) { f->g_poly[k] = ab_f(E + 0x70 + 4 * k); f->d_poly[k] = ab_f(E + 0x8C + 4 * k); }
    f->d_add = ab_f(E + 0x80); f->d_mul = ab_f(E + 0x84); f->d_scale = ab_f(E + 0x88);
    f->use_grid = E[0x7C] != 0 && grid; f->use_depth = E[0x7D] != 0; f->grid = grid;
    f->eye = ab_v3(E + 0x110); f->now = ab_u32(E + 0x120); f->glow = ab_f(E + 0x138);
}

/* ---- an emitter's settings: the definition's two runs, E+0x140..0x1DF and E+0x1E0..0x2CF of the job ---- */
#define ARC_DEF_A 0xA0u
#define ARC_DEF_B 0xF0u
typedef struct {
    uint8_t raw[ARC_DEF_A + ARC_DEF_B];
    int have, points, own_swing, ncol;                      /* ends from pairs of points; each arc swings on its own */
    float size[3], alpha[3], far0, far_k, far1, klo, khi, life[2], tex0[2], texv[2];
    float width[3], lean[2], stretch[2], odds[3], turn_lo, turn_hi, b_size[2], b_len[2], b_life[2], b_min;
    float rate[3][2], pulse, pulse_len[2], pulse_gap[2], lag, roll, glow[3], jit[3];
    float hw_max, jit_max, swell;                           /* for the box */
    float head[PC_ARC_HEAD][4];                             /* the record's first rows */
} arc_style;
static int arc_style_read(arc_style* s, const uint8_t* a, const uint8_t* b)      /* 1 = changed */
{
    if (s->have && !memcmp(s->raw, a, ARC_DEF_A) && !memcmp(s->raw + ARC_DEF_A, b, ARC_DEF_B)) return 0;
    memset(s, 0, sizeof *s);
    memcpy(s->raw, a, ARC_DEF_A); memcpy(s->raw + ARC_DEF_A, b, ARC_DEF_B); s->have = 1;
#define A(o) (s->raw + ((o) - 0x140))
#define B(o) (s->raw + ARC_DEF_A + ((o) - 0x1E0))
#define P2(f, p) (f)[0] = ab_f(p), (f)[1] = ab_f((p) + 4)
#define P3(f, p) (f)[0] = ab_f(p), (f)[1] = ab_f((p) + 4), (f)[2] = ab_f((p) + 8)
    P3(s->size, A(0x164)); P3(s->alpha, A(0x170));
    s->far1 = ab_f(A(0x180)); s->far_k = 1.0f / fmaxf(1.0f, s->far1 - ab_f(A(0x17C)));
    P2(s->life, A(0x19C)); s->klo = ab_f(A(0x1AC)); s->khi = ab_f(A(0x1B0)); s->points = ab_u32(A(0x1B4)) == 2u;
    P3(s->width, B(0x1E0)); P2(s->lean, B(0x1EC)); P2(s->stretch, B(0x1F4)); P3(s->odds, B(0x1FC));
    s->turn_lo = ab_f(B(0x208)); s->turn_hi = ab_f(B(0x20C));
    P2(s->b_size, B(0x210)); P2(s->b_len, B(0x218)); P2(s->b_life, B(0x220));
    P2(s->pulse_len, B(0x228)); s->pulse = ab_f(B(0x22C)); P2(s->pulse_gap, B(0x230));
    P2(s->rate[1], B(0x238)); P2(s->rate[0], B(0x240)); P2(s->rate[2], B(0x248));   /* 0 spin, 1 lean, 2 stretch */
    P2(s->tex0, B(0x250)); P2(s->texv, B(0x258));
    s->b_min = ab_f(B(0x274)); s->lag = ab_f(B(0x278)); s->roll = ab_f(B(0x280));
    P3(s->jit, B(0x288)); P3(s->glow, B(0x294));
    s->own_swing = B(0x2C0)[0] != 0;
    s->ncol = B(0x2C2)[0] ? 0 : B(0x2C1)[0] < 8 ? B(0x2C1)[0] : 8;
    const int own_colour = B(0x2C2)[0] != 0;
    if (!own_colour && !s->ncol) s->ncol = 1;
    const float lo = fminf(fmaxf(ab_f(B(0x260)), -PC_ARC_LEN_LIMIT), PC_ARC_LEN_LIMIT), hi = fminf(fmaxf(ab_f(B(0x264)), -PC_ARC_LEN_LIMIT), PC_ARC_LEN_LIMIT), in = ab_f(B(0x268)), out = ab_f(B(0x26C)), cone = cosf(fmodf(ab_f(B(0x270)), 6.28318531f));
    const int noin = fabsf(in) < 1e-4f, noout = fabsf(1.0f - out) < 1e-4f;
    float (*h)[4] = s->head;
    memcpy(h[1], s->width, 12); h[1][3] = cone;
    h[2][0] = lo; h[2][1] = hi - lo; h[2][2] = s->jit[0]; h[2][3] = s->jit[1];
    h[3][0] = s->jit[2]; h[3][1] = noin ? 0.0f : 1.0f / in; h[3][2] = noin ? 1.0f : 0.0f; h[3][3] = noout ? 0.0f : -1.0f / (1.0f - out);
    h[4][0] = noout ? 1.0f : 1.0f / (1.0f - out); h[4][1] = ab_f(B(0x27C)); h[4][2] = ab_f(B(0x284)); h[4][3] = (float)s->ncol;
    h[5][0] = 0.0f; h[5][1] = 1.0f;
    memcpy(h[6], B(0x2A0), 32);
    s->hw_max = fmaxf(fminf(a_poly_max(s->size), fabsf(s->khi)), fabsf(s->klo)) * a_poly_max(s->width) * fmaxf(1.0f, fmaxf(fabsf(s->b_size[0]), fabsf(s->b_size[1])));
    s->jit_max = a_poly_max(s->jit);
    {   /* how much longer than given a direction that swings by itself can get, its drift over the life included */
        const float t = fminf(fmaxf(fmaxf(s->life[0], s->life[1]), 0.0f), 60.0f) + fabsf(s->lag);
        s->swell = fmaxf(fabsf(s->stretch[0]), fabsf(s->stretch[1])) * (1.0f + fabsf(s->roll) * t);
    }
#undef A
#undef B
#undef P2
#undef P3
    return 1;
}

/* ---- a node ---- */
typedef struct {
    uint32_t seed, born, dies;
    uint8_t  whole, col, joint, pad; int16_t parent;
    float    size, start, tex, texv, zig, len;              /* zig: how far it leaves its line, as a part of its length */
    av3      p0, p1, d0, d1;                                /* whole: from a pair of points, the emitter's space; branch: p1 = its tip */
    float    rate[6];                                       /* turns a second: spin 0 1, lean 0 1, stretch 0 1 */
    float    light_t; av3 light_off;                        /* whole: where joint 18 is on the curve and off it */
    float    drift0, drift, up0;                            /* branch: how its tip rises (below) */
} arc_item;
typedef struct { av3 p0, p1, d0, d1; } arc_ends;
typedef struct {                                            /* what the glue reads from the game's node for every update */
    arc_ends ends; float m[3][4]; int local;                /* the emitter's own path; its matrix by rows, used when local */
    uint32_t swing_from; float rate[6];                     /* the emitter's swing: since when, its rates */
    float cos_lo, cos_hi;                                   /* branches lean between these */
    uint32_t pulse_at; float pulse_per;                     /* in and out: the pulse running */
} arc_in;
typedef struct {
    arc_item it[ARC_ITEMS]; uint32_t n, total;              /* living (and just died); all it ever made */
    arc_in   in; arc_ends was;                              /* this update's, the one before's ends */
    uint32_t serial, now, tick, next_death, rng, nwhole;
    int      still, moved;                                  /* `was` can be blended from; there was an update before */
    float    up, zig, bmargin, rise;                        /* upward way of the ends so far; box margins of the arcs that live */
    av3      lbox[2], tips[2]; int nbranch;                 /* the box of the pairs' curves in the emitter's space; the branches' tips */
    av3      light_rel; float light_a; uint32_t light_n, light_k;    /* the light from the middle of the ends, its strength; living and lit arcs in it */
    uint32_t rec_id, rec_now, rec_serial, rec_eye; float rec_blend;
} arc_node;

static inline float ar_01(arc_node* n) { n->rng = n->rng * 1664525u + 1013904223u; const uint32_t x = (n->rng ^ (n->rng >> 15)) * 0x2C1B3C6Du; return (float)((x ^ (x >> 13)) >> 8) * (1.0f / 16777216.0f); }
static inline float ar_in(arc_node* n, const float r[2]) { return r[0] + (r[1] - r[0]) * ar_01(n); }

static av3 a_square(av3 v)                                  /* a direction square to v */
{
    const float ax = fabsf(v.x), ay = fabsf(v.y), az = fabsf(v.z);
    const av3 o = ax > ay ? (ay > az ? av(v.y, -v.x, 0) : av(v.z, 0, -v.x)) : ax > az ? av(v.y, -v.x, 0) : av(0, v.z, -v.y);
    return av_unit(av_cross(v, o), av(0, 0, 1));
}
static av3 a_turn(av3 v, av3 axis, float angle)
{
    const float s = sinf(angle), c = cosf(angle);
    return av_add(av_mad(av_cross(axis, v), s, av_mul(v, c)), av_mul(axis, av_dot(axis, v) * (1.0f - c)));
}
/* a direction swung about itself; t in seconds, rates in turns a second. The turns are taken in double: t grows for hours */
static inline float a_angle(double t, float rate) { return (float)(fmod(t * (double)rate, 1.0) * 6.283185307179586); }
static av3 arc_swing(const arc_style* s, double t, av3 v, float r_spin, float r_lean, float r_stretch, float roll)
{
    const float len = av_len(v);
    if (!(len >= 1e-4f)) return v;
    if (r_spin == 0.0f && r_lean == 0.0f && r_stretch == 0.0f && !(fabsf(roll) > 1e-4f)) return v;
    const av3 dir = av_mul(v, 1.0f / len), side = a_turn(a_square(dir), dir, a_angle(t, r_spin));
    const float a = s->lean[0] + (s->lean[1] - s->lean[0]) * (sinf(a_angle(t, r_lean)) * 0.5f + 0.5f);
    const float k = s->stretch[0] + (s->stretch[1] - s->stretch[0]) * (sinf(a_angle(t, r_stretch)) * 0.5f + 0.5f);
    av3 r = av_mad(side, sinf(a), av_mul(dir, cosf(a)));
    r.z += roll * (float)t;
    return av_mul(r, k * len);
}
static inline av3 a_point(const float m[3][4], av3 v, float w)
{
    return av(m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z + m[0][3] * w, m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z + m[1][3] * w,
              m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z + m[2][3] * w);
}
static inline double a_secs(uint32_t from, uint32_t to) { return (double)(int32_t)(to - from) * (1.0 / 1440.0); }
/* the emitter's own path at `now`, swung when the arcs do not swing one by one */
static arc_ends arc_path_node(const arc_node* n, const arc_style* s, arc_ends e, uint32_t now)
{
    if (!s->own_swing) {
        const double t = a_secs(now, n->in.swing_from);     /* (runs backwards, as the game's) */
        e.d0 = arc_swing(s, t, e.d0, n->in.rate[0], n->in.rate[2], n->in.rate[4], s->roll);
        e.d1 = arc_swing(s, t + s->lag, e.d1, n->in.rate[1], n->in.rate[3], n->in.rate[5], -s->roll);
    }
    return e;
}
/* a whole arc's path: `e` = the node's (above), moved by `move` when it has ends of its own */
static arc_ends arc_path_item(const arc_node* n, const arc_style* s, const arc_item* it, const arc_ends* e, av3 move, uint32_t now)
{
    arc_ends r = *e;
    if (n->in.local) {
        r.p0 = av_add(a_point(n->in.m, it->p0, 1.0f), move); r.p1 = av_add(a_point(n->in.m, it->p1, 1.0f), move);
        r.d0 = a_point(n->in.m, it->d0, 0.0f); r.d1 = a_point(n->in.m, it->d1, 0.0f);
    }
    if (s->own_swing) {
        const double t = a_secs(it->born, now);
        r.d0 = arc_swing(s, t, r.d0, it->rate[0], it->rate[2], it->rate[4], s->roll);
        r.d1 = arc_swing(s, t + s->lag, r.d1, it->rate[1], it->rate[3], it->rate[5], -s->roll);
    }
    return r;
}
static inline av3 arc_at(const arc_ends* e, float t)
{
    const float u = 1.0f - t;
    return av_add(av_add(e->p0, av_mul(av_sub(e->p1, e->p0), t * t * (3.0f * u + t))), av_sub(av_mul(e->d0, t * u * u), av_mul(e->d1, t * t * u)));
}
static inline av3 arc_slope(const arc_ends* e, float t)
{
    const float t2 = t * t;
    return av_add(av_mul(av_sub(e->p1, e->p0), (t - t2) * 6.0f), av_add(av_mul(e->d0, 1.0f - 4.0f * t + 3.0f * t2), av_mul(e->d1, 3.0f * t2 - 2.0f * t)));
}
static inline float a_uf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static void arc_row(float (*a)[4], const arc_ends* e, uint32_t seed, uint32_t bits, float hw, float alpha, float glow, float tex, float start)
{
    a[0][0] = e->p0.x; a[0][1] = e->p0.y; a[0][2] = e->p0.z; a[0][3] = a_uf(seed);
    a[1][0] = e->p1.x; a[1][1] = e->p1.y; a[1][2] = e->p1.z; a[1][3] = a_uf(bits);
    a[2][0] = e->d0.x; a[2][1] = e->d0.y; a[2][2] = e->d0.z; a[2][3] = hw;
    a[3][0] = e->d1.x; a[3][1] = e->d1.y; a[3][2] = e->d1.z; a[3][3] = alpha;
    a[4][0] = glow; a[4][1] = tex; a[4][2] = start; a[4][3] = 0.0f;
}

static void arc_reset(arc_node* n, uint32_t seed) { const uint32_t ser = n->serial; memset(n, 0, offsetof(arc_node, it)); memset((char*)n + sizeof n->it, 0, sizeof *n - sizeof n->it); n->rng = seed * 2654435761u + 77u; n->serial = ser + 1u; }

/* the emitter's place for this update. A jump (another target) is not blended: the arc is simply there */
static void arc_move(arc_node* n, const arc_in* in)
{
    if (n->moved) {
        const av3 a = av_sub(in->ends.p0, n->in.ends.p0), b = av_sub(in->ends.p1, n->in.ends.p1), sp = av_sub(in->ends.p1, in->ends.p0);
        const float up = 0.5f * (a.z + b.z);
        n->was = n->in.ends;
        n->still = fmaxf(av_dot(a, a), av_dot(b, b)) <= fmaxf(av_dot(sp, sp) * 0.0625f, 1.0f);
        if (n->still && up > 0.0f) n->up += up;
    } else n->was = in->ends;
    n->in = *in;
    n->moved = 1;
}
/* what the box and the light need of the arcs that live now */
static void arc_summary(arc_node* n, const arc_style* s)
{
    n->zig = n->bmargin = 0.0f; n->rise = -1e30f; n->nwhole = 0; n->nbranch = 0; n->next_death = 0;
    n->lbox[0] = n->tips[0] = av(1e30f, 1e30f, 1e30f); n->lbox[1] = n->tips[1] = av(-1e30f, -1e30f, -1e30f);
    int first = 1;
    for (uint32_t i = 0; i < n->n; i++) {
        const arc_item* it = &n->it[i];
        if (first || (int32_t)(it->dies - n->next_death) < 0) n->next_death = it->dies;
        first = 0;
#define GROW(b, p) do { const av3 q_ = (p); (b)[0] = av(fminf((b)[0].x, q_.x), fminf((b)[0].y, q_.y), fminf((b)[0].z, q_.z)); (b)[1] = av(fmaxf((b)[1].x, q_.x), fmaxf((b)[1].y, q_.y), fmaxf((b)[1].z, q_.z)); } while (0)
        if (it->whole) {
            n->nwhole++;
            n->zig = fmaxf(n->zig, it->zig);
            GROW(n->lbox, it->p0); GROW(n->lbox, it->p1);
            GROW(n->lbox, av_add(it->p0, av_mul(it->d0, 1.0f / 3.0f))); GROW(n->lbox, av_sub(it->p1, av_mul(it->d1, 1.0f / 3.0f)));
        } else {
            n->nbranch++;
            GROW(n->tips, it->p1);
            n->rise = fmaxf(n->rise, it->drift0 - it->up0 + it->drift * (float)(int32_t)(it->dies - it->born) * (1.0f / (float)PC_ARC_TICK));
            n->bmargin = fmaxf(n->bmargin, it->len * it->zig * 1.5f);      /* (its line grows and shrinks as its foot moves) */
        }
    }
}
static void arc_bury(arc_node* n, uint32_t now)             /* the living move together, branches follow their arcs */
{
    int16_t to[ARC_ITEMS];
    uint32_t k = 0;
    for (uint32_t i = 0; i < n->n; i++) {
        const arc_item* it = &n->it[i];
        const int lives = (int32_t)(it->dies - now) > 0 && (it->whole || (it->parent >= 0 && to[it->parent] >= 0));     /* (a parent stands in front of its branches) */
        to[i] = lives ? (int16_t)k : (int16_t)-1;
        if (!lives) continue;
        if (k != i) n->it[k] = *it;
        if (!n->it[k].whole) n->it[k].parent = to[n->it[k].parent];
        k++;
    }
    n->n = k;
}

/* a branch from joint k of whole arc `pi` */
static void arc_branch(arc_node* n, const arc_style* s, uint32_t pi, const arc_ends* e, const pc_arc_shape* sh, uint32_t k, uint32_t now)
{
    const arc_item* par = &n->it[pi];
    const float t = (float)k * (1.0f / (float)PC_ARC_SEGS);
    const float size = par->size * a_poly(s->width, t) * ar_in(n, s->b_size);
    const float f = fmaxf(fminf(s->size[0], s->khi), s->klo);
    if (n->total >= ARC_CAP || n->n >= ARC_ITEMS || !(f * size >= s->b_min)) return;
    arc_item* c = &n->it[n->n];
    memset(c, 0, sizeof *c);
    n->total++;
    c->seed = n->rng ^ (n->total * 0x9E3779B9u);
    const float length = ar_in(n, s->b_len), left = (float)a_secs(now, par->dies);
    const float life = fminf(ar_in(n, s->b_life), left);
    c->born = par->born; c->dies = now + (uint32_t)(int32_t)(fminf(fmaxf(life, 0.0f), 3600.0f) * ARC_HZ + 0.5f);
    c->size = size; c->col = par->col; c->joint = (uint8_t)k; c->parent = (int16_t)pi; c->start = t;
    c->tex = a_wrap(par->tex + t); c->texv = par->texv;
    const av3 at = arc_at(e, t), dir = av_unit(arc_slope(e, t), av(1, 0, 0));
    /* a random direction, no closer to the arc's than one angle and no further than another */
    av3 d = av_unit(av(ar_01(n) * 2.0f - 1.0f, ar_01(n) * 2.0f - 1.0f, ar_01(n) * 2.0f - 1.0f), dir);
    const float cosd = av_dot(dir, d);
    const av3 axis = av_unit(av_cross(dir, d), a_square(dir));
    if (cosd > n->in.cos_lo) d = a_turn(dir, axis, s->turn_lo);
    else if (n->in.cos_hi > cosd) d = a_turn(dir, axis, s->turn_hi);
    c->len = fabsf(length) * sh->length;
    c->p1 = av_mad(d, length * sh->length, at);
    /* The job moved a branch's foot with its joint and its tip up by every upward part of that move (never down), jitter
     * included: the tip starts higher by the joint's way off the curve, then rises by a third of the jitter per 1/30 s (what
     * two throws of -J..J differ by, upward) and with the arc's own upward moves. */
    c->drift0 = fmaxf(0.0f, sh->joint[k][2] - at.z);
    c->drift = fabsf(s->jit[0] + t * s->jit[1] + t * t * s->jit[2]) * (1.0f / 3.0f);
    c->up0 = n->up;
    float rec[PC_ARC_RECROWS(1)][4];                        /* how wide its zigzag is */
    const arc_ends line = { at, c->p1, av(0, 0, 0), av(0, 0, 0) };
    memcpy(rec, s->head, sizeof s->head);
    rec[0][0] = a_uf(1); rec[0][1] = 0.0f; rec[0][2] = a_uf(1); rec[0][3] = a_uf(0);
    arc_row(rec + PC_ARC_HEAD, &line, c->seed, PC_ARC_BSEGS, 0, 0, 0, 0, 0);
    pc_arc_shape b;
    pc_arcs_shape((const float (*)[4])rec, PC_ARC_RECROWS(1), 0, ARC_LIGHT_JOINT, &b);
    c->zig = b.zig;
    n->n++;
}
static inline av3 arc_tip(const arc_node* n, const arc_item* c, uint32_t now)
{
    const float ticks = (float)(int32_t)(now - c->born) * (1.0f / (float)PC_ARC_TICK);
    return av(c->p1.x, c->p1.y, c->p1.z + c->drift0 + (n->up - c->up0) + c->drift * fminf(fmaxf(ticks, 0.0f), 1.0e5f));
}

/* `count` new whole arcs and their branches. odds: how often colours 0 and 1 come up, of 255. pts: npts big-endian vec4,
 * pairs: npairs x two u16 */
static void arc_spawn(arc_node* n, const arc_style* s, uint32_t now, uint32_t count, const uint8_t odds[2], const uint8_t* pts, uint32_t npts,
                      const uint8_t* pairs, uint32_t npairs)
{
    const arc_ends e = arc_path_node(n, s, n->in.ends, now);
    const uint32_t first = n->n;
    for (uint32_t i = 0; i < count && n->n < ARC_ITEMS; i++) {
        arc_item* it = &n->it[n->n++];
        memset(it, 0, sizeof *it);
        n->total++;
        it->seed = (n->rng ^ (n->rng >> 16)) * 0x45D9F3Bu + n->total;
        it->whole = 1; it->parent = -1; it->size = 1.0f;
        const float life = ar_in(n, s->life);
        it->born = now; it->dies = now + (uint32_t)(int32_t)(fminf(fmaxf(life, 0.0f), 3600.0f) * ARC_HZ + 0.5f);
        it->tex = a_wrap(ar_in(n, s->tex0)); it->texv = ar_in(n, s->texv);
        const uint32_t d = 1u + (uint32_t)(ar_01(n) * 255.0f);
        it->col = (uint8_t)(d > odds[0] ? d > odds[1] ? 2 : 1 : 0);
        if (s->points && npairs && npts && pts && pairs) {
            uint32_t k = (uint32_t)(ar_01(n) * (float)npairs);
            if (k >= npairs) k = npairs - 1u;
            const uint32_t a = (uint32_t)pairs[4 * k] << 8 | pairs[4 * k + 1], b = (uint32_t)pairs[4 * k + 2] << 8 | pairs[4 * k + 3];
            if (a < npts) it->p0 = ab_v3(pts + 16u * a);
            if (b < npts) it->p1 = ab_v3(pts + 16u * b);
            it->d0 = it->d1 = av_mul(av_sub(it->p1, it->p0), 0.33f);
        }
        for (int q = 0; q < 6; q++) it->rate[q] = fminf(fmaxf(ar_in(n, s->rate[q >> 1]), 0.0f), 65.535f);
    }
    const uint32_t wholes = n->n;
    for (uint32_t i = first; i < wholes; i++) {
        arc_item* it = &n->it[i];
        const arc_ends p = arc_path_item(n, s, it, &e, av(0, 0, 0), now);
        float rec[PC_ARC_RECROWS(1)][4];                    /* its shape, once: how wide it is, where its light sits */
        memcpy(rec, s->head, sizeof s->head);
        rec[0][0] = a_uf(1); rec[0][1] = a_uf(1); rec[0][2] = 0.0f; rec[0][3] = a_uf(0);
        arc_row(rec + PC_ARC_HEAD, &p, it->seed, PC_ARC_SEGS | 256u, 0, 0, 0, 0, 0);
        pc_arc_shape sh;
        memset(&sh, 0, sizeof sh);
        pc_arcs_shape((const float (*)[4])rec, PC_ARC_RECROWS(1), 0, ARC_LIGHT_JOINT, &sh);
        it->zig = sh.zig; it->len = sh.length; it->light_t = sh.light_t; it->light_off = av(sh.light_off[0], sh.light_off[1], sh.light_off[2]);
        for (uint32_t k = 0; k < PC_ARC_SEGS; k++)
            if (a_poly(s->odds, (float)k * (1.0f / (float)PC_ARC_SEGS)) > ar_01(n)) arc_branch(n, s, i, &p, &sh, k, now);
    }
    arc_summary(n, s);
}

/* how much of an arc is seen: its age, its distance, what lies in front of it. mid: the middle of its ends */
static float arc_grid(const arc_frame* f, av3 at)           /* the lit scene in front of the point (64 x 36) */
{
    const float depth = at.x * f->fwd[0] + at.y * f->fwd[1] + at.z * f->fwd[2];
    float p[4], sum = 0.0f;
    for (int k = 0; k < 4; k++) p[k] = f->view[0][k] * at.x + f->view[1][k] * at.y + f->view[2][k] * at.z;
    const float w = p[3] != 0.0f ? 1.0f / p[3] : 0.0f;
    const float x = fminf(fmaxf(p[0] * w * 0.5f + 0.5f, 0.0078125f), 0.9921875f), y = fminf(fmaxf(p[1] * w * -0.5f + 0.5f, 0.013888889f), 0.98611111f);
    const uint8_t* c = f->grid + ((uint32_t)(y * 36.0f) * 64u + (uint32_t)(x * 64.0f)) * 4u;
    for (int k = 0; k < 4; k++) sum += (float)c[k] * (1.0f / 255.0f) * a_01((depth - f->g_sub[k]) * f->g_mul[k]);
    return a_01(a_poly(f->g_poly, a_01(sum)));
}
static float arc_strength(const arc_frame* f, const arc_style* s, float life, av3 mid)
{
    if (!(life >= 0.0f)) return 0.0f;
    const av3 v = av_sub(mid, f->eye);
    float a = a_01(a_poly(s->alpha, life)) * a_01(s->far_k * (s->far1 - av_len(v)));
    if (a > 0.0f && f->use_grid) a *= 1.0f - arc_grid(f, v);
    if (a > 0.0f && f->use_depth) {
        const float d = a_01((v.x * f->fwd[0] + v.y * f->fwd[1] + v.z * f->fwd[2]) * f->d_mul + f->d_add);
        a *= 1.0f - a_01(a_poly(f->d_poly, d * f->d_scale));
    }
    return a;
}
static inline float arc_life(const arc_node* n, const arc_style* s, const arc_item* it, uint32_t now)
{
    if (s->pulse > 1e-4f) {
        const float age = (float)a_secs(n->in.pulse_at, now);
        return n->in.pulse_per > 1e-6f ? fminf(age / n->in.pulse_per, 1.0f) : 0.0f;
    }
    const int32_t whole = (int32_t)(it->dies - it->born);
    return whole > 0 ? fminf((float)(int32_t)(now - it->born) / (float)whole, 1.0f) : 0.0f;
}

typedef struct { av3 lo, hi; int seen; float light[4]; uint32_t nlight; } arc_out;
/* One update: n->in is new (arc_in), arcs due are buried, the box and the light made. Returns the arcs that live. */
static uint32_t arc_update(arc_node* n, const arc_style* s, const arc_frame* f, arc_out* o)
{
    const uint32_t now = f->now, tick = now / PC_ARC_TICK;
    memset(o, 0, sizeof *o);
    n->serial++;
    if (n->n && (int32_t)(n->next_death - now) <= 0) { arc_bury(n, now); arc_summary(n, s); }
    if (s->pulse > 1e-4f) {                                 /* every arc at the same point of its life, over and over, with a pause between */
        const float age = (float)a_secs(n->in.pulse_at, now), per = n->in.pulse_per;
        if (age > per) {
            const float round_ = fmaxf(per + ar_in(n, s->pulse_gap), 1e-3f), next = ar_in(n, s->pulse_len);
            const float gone = (floorf((age - per) / round_) + 1.0f) * round_;
            n->in.pulse_per = next;
            n->in.pulse_at += (uint32_t)(int32_t)(fminf(gone, 1.0e6f) * ARC_HZ + 0.5f);
        }
    }
    const arc_ends e = arc_path_node(n, s, n->in.ends, now);
    const av3 mid = av_mul(av_add(n->in.ends.p0, n->in.ends.p1), 0.5f);     /* (the light is kept from here) */
    n->now = now;
    if (!n->n) return 0;

    /* the box: the four control points of a curve hold it, the zigzag, jitter and half width go around */
    av3 b[2] = { av(1e30f, 1e30f, 1e30f), av(-1e30f, -1e30f, -1e30f) };
    float way;                                              /* no curve is longer than the way through its control points */
    const float third = 1.0f / 3.0f;
    float d0 = av_len(e.d0), d1 = av_len(e.d1);
    const float swell = s->own_swing ? s->swell : 1.0f;
    if (n->nwhole) {
        if (n->in.local) {
            const av3 c = av_mul(av_add(n->lbox[0], n->lbox[1]), 0.5f), h = av_mul(av_sub(n->lbox[1], n->lbox[0]), 0.5f), m = a_point(n->in.m, c, 1.0f);
            const float (*q)[4] = (const float (*)[4])n->in.m;
            const av3 r = av(fabsf(q[0][0]) * h.x + fabsf(q[0][1]) * h.y + fabsf(q[0][2]) * h.z, fabsf(q[1][0]) * h.x + fabsf(q[1][1]) * h.y + fabsf(q[1][2]) * h.z,
                             fabsf(q[2][0]) * h.x + fabsf(q[2][1]) * h.y + fabsf(q[2][2]) * h.z);
            GROW(b, av_sub(m, r)); GROW(b, av_add(m, r));
            d0 = d1 = av_len(r) * 0.66f; way = av_len(r) * 2.0f + (d0 + d1) * 2.0f * third;
        } else {
            GROW(b, e.p0); GROW(b, e.p1);
            if (!s->own_swing) { GROW(b, av_add(e.p0, av_mul(e.d0, third))); GROW(b, av_sub(e.p1, av_mul(e.d1, third))); }
            way = av_len(av_sub(e.p1, e.p0)) + (d0 + d1) * 2.0f * third * fmaxf(swell, 1.0f);
        }
        const float g = way * n->zig * 1.25f + s->jit_max * 1.7320508f + s->hw_max + (s->own_swing ? fmaxf(d0, d1) * swell * third : 0.0f);
        b[0] = av_sub(b[0], av(g, g, g)); b[1] = av_add(b[1], av(g, g, g));
    }
    if (n->nbranch) {
        const float g = n->bmargin + s->jit_max * 1.7320508f + s->hw_max;
        GROW(b, av_sub(n->tips[0], av(g, g, g))); GROW(b, av_add(n->tips[1], av(g, g, g + n->up + n->rise)));
    }
#define KEEP(x, other) (fabsf(x) < 1e9f ? (x) : (other))   /* the game reads these: no NaN, no infinity, whatever the settings */
    b[0] = av(KEEP(b[0].x, -1e9f), KEEP(b[0].y, -1e9f), KEEP(b[0].z, -1e9f)); b[1] = av(KEEP(b[1].x, 1e9f), KEEP(b[1].y, 1e9f), KEEP(b[1].z, 1e9f));
    o->lo = b[0]; o->hi = b[1];
    o->seen = 1;
    for (int k = 0; k < 4; k++) {                           /* against the view, as the job did for every arc */
        const float* p = f->planes[k];
        if (!(fmaxf(p[0] * b[0].x, p[0] * b[1].x) + fmaxf(p[1] * b[0].y, p[1] * b[1].y) + fmaxf(p[2] * b[0].z, p[2] * b[1].z) - p[3] >= 0.0f)) o->seen = 0;
    }

    /* the light sits on the arcs: made again when the jitter is, carried with the ends in between */
    if (tick != n->tick || n->light_n != n->nwhole) {
        av3 sum = av(0, 0, 0); float al = 0.0f; uint32_t k = 0;
        for (uint32_t i = 0; i < n->n; i++) {
            const arc_item* it = &n->it[i];
            if (!it->whole) continue;
            const arc_ends p = arc_path_item(n, s, it, &e, av(0, 0, 0), now);
            const float a = arc_strength(f, s, arc_life(n, s, it, now), av_mul(av_add(p.p0, p.p1), 0.5f));
            k++;
            if (!(a >= 1.0f / 255.0f)) continue;
            float j[3]; pc_arcs_jitter(it->seed, tick, ARC_LIGHT_JOINT, j);
            const float u = 0.87f, jm = s->jit[0] + u * s->jit[1] + u * u * s->jit[2];
            sum = av_add(sum, av_add(av_add(arc_at(&p, it->light_t), it->light_off), av(j[0] * jm, j[1] * jm, j[2] * jm)));
            al += a; o->nlight++;
        }
        n->light_n = k; n->light_a = al; n->tick = tick;
        n->light_rel = o->nlight ? av_sub(av_mul(sum, 1.0f / (float)o->nlight), mid) : av(0, 0, 0);
        n->light_k = o->nlight;
    } else o->nlight = n->light_k;
    if (o->nlight) {
        const av3 l = av_mul(av_add(n->light_rel, mid), (float)o->nlight);
        o->light[0] = KEEP(l.x, 0.0f); o->light[1] = KEEP(l.y, 0.0f); o->light[2] = KEEP(l.z, 0.0f); o->light[3] = KEEP(n->light_a, 0.0f);
    }
    return n->n;
}

/* The record of what is seen at f->now, ends `blend` of the way from the update before to the last. Rows; 0 = nothing to draw. */
static uint32_t arc_record(const arc_node* n, const arc_style* s, const arc_frame* f, float blend, float (*rec)[4])
{
    arc_ends e = n->in.ends; av3 move = av(0, 0, 0);
    if (n->still && blend < 1.0f) {
        const float b = a_01(blend);
        const arc_ends w = n->was;
        move = av_mul(av_sub(av_add(w.p0, w.p1), av_add(e.p0, e.p1)), 0.5f * (1.0f - b));
        e.p0 = av_lerp(w.p0, e.p0, b); e.p1 = av_lerp(w.p1, e.p1, b); e.d0 = av_lerp(w.d0, e.d0, b); e.d1 = av_lerp(w.d1, e.d1, b);
    }
    e = arc_path_node(n, s, e, f->now);
    int16_t at[ARC_ITEMS];                                  /* a whole arc's place in the record */
    float str[ARC_ITEMS], life[ARC_ITEMS]; arc_ends path[ARC_ITEMS];
    uint32_t nw = 0, nb = 0, k = 0;
    for (uint32_t i = 0; i < n->n; i++) {
        const arc_item* it = &n->it[i];
        at[i] = -1; str[i] = 0.0f;
        if (it->whole) path[i] = arc_path_item(n, s, it, &e, move, f->now);
        else {
            path[i].p0 = arc_at(&path[it->parent], it->start); path[i].p1 = arc_tip(n, it, f->now); path[i].d0 = path[i].d1 = av(0, 0, 0);
        }
        if ((int32_t)(it->dies - f->now) <= 0) continue;    /* died since the last update */
        life[i] = arc_life(n, s, it, f->now);
        const float a = arc_strength(f, s, life[i], av_mul(av_add(path[i].p0, path[i].p1), 0.5f));
        if (a >= 1.0f / 255.0f) { str[i] = a; if (it->whole) nw++; else nb++; }
    }
    if (!(nw + nb)) return 0;
    memcpy(rec, s->head, sizeof s->head);
    uint32_t w = 0, b = nw;                                 /* whole arcs drawn, branches drawn, arcs only branches ask for */
    k = nw + nb;
    for (uint32_t i = 0; i < n->n; i++) if (n->it[i].whole && str[i] > 0.0f) at[i] = (int16_t)w++;
    for (uint32_t i = 0; i < n->n; i++) if (!n->it[i].whole && str[i] > 0.0f && at[n->it[i].parent] < 0) at[n->it[i].parent] = (int16_t)k++;
    for (uint32_t i = 0; i < n->n; i++) {
        const arc_item* it = &n->it[i];
        if (it->whole ? at[i] < 0 : !(str[i] > 0.0f)) continue;
        const uint32_t bits = it->whole ? PC_ARC_SEGS | 256u | (uint32_t)(it->col & 7u) << 9
                                        : PC_ARC_BSEGS | (uint32_t)(it->col & 7u) << 9 | (uint32_t)it->joint << 12 | (uint32_t)at[it->parent] << 20;
        const float l = str[i] > 0.0f ? life[i] : 0.0f;
        arc_row(rec + PC_ARC_HEAD + PC_ARC_ROWS * (it->whole ? (uint32_t)at[i] : b++), &path[i], it->seed, bits, fmaxf(fminf(a_poly(s->size, l), s->khi), s->klo) * it->size,
                str[i], a_01(a_poly(s->glow, l)) * f->glow, a_wrap(it->tex - it->texv * (float)a_secs(it->born, f->now)), it->start);
    }
    rec[0][0] = a_uf(k); rec[0][1] = a_uf(nw); rec[0][2] = a_uf(nb); rec[0][3] = a_uf(f->now / PC_ARC_TICK);
    return PC_ARC_RECROWS(k);
}
#undef GROW
#endif
