/* pc_guns_fx.c -- the look of Cole's guns (pc_guns_fx.h): from what flies to triangles, marks, lights and the reticle's tick.
 *
 * Everything is worked out in the camera's own frame (right, up, ahead; cm). A line of lightning is a straight way with steps to the
 * side: the steps of length lam are halved again and again, each half as large, down to what the picture can still show at that
 * distance; so a bolt over 100 m costs 200 points and has the same crooks from near and from far. Lightning that stands strikes anew
 * a fixed number of times a SECOND (never a picture), and dies down between two strikes.
 *
 * What flies is only read. The little that must be remembered longer than the shooting keeps it (the scorch on a wall, how late a hit
 * is seen because the bolt is still on its way) is in pc_gfx_keep. */
#include "pc_guns_core.h"
#include "pc_guns_game.h"
#include "pc_guns_fx.h"
#include "pc_fp_sparks.h"
#include "pc_fp.h"
#include "pc_gun_model.h"

/* ---- the looks: a new bullet or gun is a new row ---------------------------------------------------------------------------------- */
typedef struct {
    float tint[3], edge[3];         /* the glow next to the white core; the thin arcs around it */
    float core, halo;               /* cm, half widths of the bolt */
    float jag, lam;                 /* how crooked (share of a step), the longest step in cm */
    float stay;                     /* seconds: the bolt behind its front dies down with this */
    float fork;                     /* cm between two side branches, 0 = none */
    float head;                     /* cm: the ball of light at the front */
    float hit, spark;               /* sizes at the end, 1 = Zap's */
    float light;                    /* what it throws on the walls */
} look;
static const look k_look[] = {
    /*  tint                    edge                    core  halo  jag    lam   stay   fork   head  hit   spark light */
    { { 0.12f, 0.52f, 1.00f }, { 0.36f, 0.22f, 1.00f }, 1.15f, 13.0f, 0.23f, 128, 0.080f, 170, 24.0f, 1.00f, 1.0f, 1.00f },     /* Zap */
    { { 1.00f, 0.52f, 0.06f }, { 1.00f, 0.20f, 0.28f }, 1.10f, 11.0f, 0.12f,  96, 0.120f, 0.0f, 40.0f, 0.95f, 1.2f, 1.00f },     /* Pinball */
    { { 1.00f, 0.10f, 0.24f }, { 0.75f, 0.12f, 1.00f }, 1.05f, 10.0f, 0.12f, 128, 0.090f, 0.0f, 24.0f, 0.75f, 0.7f, 0.80f },     /* Tripwire */
};
/* how large the flash is, how strong the lightning down the arm, how large what it makes where it hits; the fuses in the gun's drum: cm behind
 * the muzzle from .. to, how far from its middle line (0 = this gun has none); cm behind the muzzle where its spark rod is */
typedef struct { float flash, arm, hit, fuse_from, fuse_to, ring, rod; } gun_look;
static const gun_look k_gun[PC_GUN_COUNT] = { { 1.0f, 1.0f, 1.0f }, { 1.0f, 1.0f, 1.0f, 19.3f, 22.7f, 1.58f, 6.3f }, { 1.05f, 1.0f, 0.85f }, { 1.6f, 1.4f, 1.0f }, { 1.9f, 1.5f, 1.55f } };
static const gun_look* gun_of(int weapon) { return &k_gun[weapon > 0 && weapon < PC_GUN_COUNT ? weapon : PC_GUN_SHORT_FUSE]; }
static const look* look_of(int bullet) { return &k_look[bullet >= 0 && bullet < (int)(sizeof k_look / sizeof k_look[0]) ? bullet : 0]; }

/* ---- numbers ----------------------------------------------------------------------------------------------------------------------- */
static inline uint32_t mix(uint32_t a) { a ^= a >> 16; a *= 0x7FEB352Du; a ^= a >> 15; a *= 0x846CA68Bu; a ^= a >> 16; return a; }
static inline float h01(uint32_t s, uint32_t k) { return (float)(mix(s + k * 0x9E3779B9u) >> 8) * (1.0f / 16777216.0f); }
static inline float h11(uint32_t s, uint32_t k) { return h01(s, k) * 2.0f - 1.0f; }
/* -1 .. 1 along x, straight between whole numbers (that is what makes it crooked) */
static inline float jagged(uint32_t s, float x) { const float f = floorf(x); const uint32_t i = (uint32_t)(int32_t)f; const float t = x - f; return h11(s, i) * (1.0f - t) + h11(s, i + 1u) * t; }
static inline float smooth(float a, float b, float x) { const float t = pcg_clamp((x - a) / (b - a), 0, 1); return t * t * (3.0f - 2.0f * t); }
static inline void cross3(float* o, const float* a, const float* b) { const float x = a[1] * b[2] - a[2] * b[1], y = a[2] * b[0] - a[0] * b[2], z = a[0] * b[1] - a[1] * b[0]; o[0] = x; o[1] = y; o[2] = z; }
/* two directions across d */
static void sides(const float d[3], float u[3], float v[3])
{
    const float x[3] = { 1, 0, 0 }, y[3] = { 0, 1, 0 };
    const float* const k = fabsf(d[1]) < 0.8f ? y : x;
    cross3(u, d, k); pcg_unit(u, x); cross3(v, u, d); pcg_unit(v, y);
}
static void away_from(float o[3], uint32_t s, const float n[3], float open)     /* a direction of length 1 around n; open 0 = n itself, 1 = half a ball */
{
    float u[3], v[3]; sides(n, u, v);
    const float a = 6.2831853f * h01(s, 1), c = 1.0f - open * h01(s, 2), r = sqrtf(pcg_clamp(1.0f - c * c, 0, 1));
    for (int k = 0; k < 3; k++) o[k] = n[k] * c + (u[k] * cosf(a) + v[k] * sinf(a)) * r;
}

/* ---- the pen ------------------------------------------------------------------------------------------------------------------------ */
typedef struct {
    pc_gfx_scene* s; const pc_gfx_view* w;
    float down[3];                  /* the world's down, from the camera */
    float cm;                       /* pixels of a cm at 1 cm */
    int scoped; float nearer;       /* he looks through the scope: nothing large right in front of it; and how much nearer everything is in it */
    double now;
    int own;                        /* first person: the gun is in his own hand, right before the eye */
    float room;                     /* .. how much of a light's strength is left: with a wall right before him it would be all white */
    float most;                     /* a thing larger on the picture than this (1080ths) is that much weaker: a ball that bursts at arm's length would be all there is to see. 0: any size */
} pen;
static float fits_eye(const pen* g, float px) { if (!(g->most > 0.0f) || px <= g->most) return 1.0f; const float k = g->most / px; return k * k > 0.02f ? k * k : 0.02f; }
static void see(const pen* g, const float p[3], float o[3])
{
    float d[3]; pcg_sub(d, p, g->w->eye);
    o[0] = pcg_dot(d, g->w->right); o[1] = pcg_dot(d, g->w->up); o[2] = pcg_dot(d, g->w->ahead);
}
static void see_dir(const pen* g, const float d[3], float o[3]) { o[0] = pcg_dot(d, g->w->right); o[1] = pcg_dot(d, g->w->up); o[2] = pcg_dot(d, g->w->ahead); }
static int room(pen* g, int v, int i) { if (g->s->nv + v <= PC_GFX_VERTS && g->s->ni + i <= PC_GFX_IDX) return 1; g->s->lost++; return 0; }
#define NEAR_CM 6.0f
#define CLOSE_PX 330.0f

/* the open line: points one after the other; w = half width with its glow, core = the core's share, i = how bright */
typedef struct { float was[3], at[3], side[3], w, i; int n; const float* tint; float core, solid, least; int live; float run, hair, last[3]; } line;      /* live: strands in it (PC_GFX_LIVE), from `run` on */
static void line_begin(line* l, const float* tint, float core, float solid, float least) { memset(l, 0, sizeof *l); l->tint = tint; l->core = core; l->solid = solid; l->least = least; }
static void line_put(pen* g, line* l, const float p[3], const float t[3], float w, float i)
{
    float side[3]; cross3(side, t, p);
    if (pcg_dot(side, side) < 1.0e-6f * pcg_dot(p, p) * pcg_dot(t, t) + 1.0e-12f) memcpy(side, l->side, 12);      /* straight away from us */
    const float x[3] = { 1, 0, 0 }; pcg_unit(side, x);
    if (l->n && pcg_dot(side, l->side) < 0.0f) for (int k = 0; k < 3; k++) side[k] = -side[k];
    memcpy(l->side, side, 12);
    const float px = g->cm / p[2], have = w * px;
    float core = l->core * w * px, share = l->core;
    if (have < l->least) { w = l->least / px; i *= pcg_clamp(sqrtf(have / l->least), 0.3f, 1.0f); }     /* far away: thinner than the picture's points */
    const float full = w * px;
    if (core > 0.0f) { if (core < 0.75f) core = 0.75f; share = pcg_clamp(core / full, 0.02f, 1.0f); }
    if (l->live) { if (l->n) l->run += pcg_apart(p, l->last); memcpy(l->last, p, 12); }
    i *= fits_eye(g, full * 9.0f);          /* (a line is long: a ninth of the width is as much light) */
    pc_gfx_vert* v = &g->s->v[g->s->nv];
    for (int k = 0; k < 2; k++, v++) {
        const float s = k ? w : -w;
        v->x = p[0] + side[0] * s; v->y = p[1] + side[1] * s; v->z = p[2] + side[2] * s; if (v->z < 1.0f) v->z = 1.0f;
        v->u = 0; v->v = k ? 1.0f : -1.0f;
        v->r = l->tint[0] * i; v->g = l->tint[1] * i; v->b = l->tint[2] * i; v->a = l->solid * (i < 1.0f ? i : 1.0f);
        v->kind = PC_GFX_BOLT; v->p = share; v->q = w;
        if (l->live) { v->kind = PC_GFX_LIVE; v->u = l->run; v->p = w; v->q = l->hair; }
    }
    if (l->n) {
        const uint16_t b = (uint16_t)(g->s->nv - 2); uint16_t* x_ = &g->s->ix[g->s->ni];
        x_[0] = b; x_[1] = (uint16_t)(b + 1); x_[2] = (uint16_t)(b + 2); x_[3] = (uint16_t)(b + 2); x_[4] = (uint16_t)(b + 1); x_[5] = (uint16_t)(b + 3);
        g->s->ni += 6;
    }
    g->s->nv += 2; l->n++;
}
/* one point behind: a point's direction needs the next one */
static void line_to(pen* g, line* l, const float p[3], float w, float i)
{
    if (!pcg_fine(p) || p[2] < NEAR_CM || !(w > 0.0f) || !(i >= 0.0f)) { l->n = 0; l->w = 0; return; }        /* behind the camera: the line has a hole there */
    if (l->w > 0.0f) {
        if (!room(g, 2, 6)) return;
        float t[3]; pcg_sub(t, p, l->n ? l->was : l->at);
        line_put(g, l, l->at, t, l->w, l->i);
    }
    memcpy(l->was, l->at, 12); memcpy(l->at, p, 12); l->w = w; l->i = i;
}
static void line_end(pen* g, line* l)
{
    if (l->w > 0.0f && l->n && room(g, 2, 6)) { float t[3]; pcg_sub(t, l->at, l->was); line_put(g, l, l->at, t, l->w, l->i); }
    l->n = 0; l->w = 0;
}
/* a flat round thing that looks at the camera. least: pixels it has at least */
static void round_(pen* g, int kind, const float p[3], float r, const float col[3], float i, float a, float par, float least)
{
    if (!pcg_fine(p) || !(r > 0.01f) || !(i > 0.002f) || !room(g, 4, 6)) return;
    float z = p[2]; if (z < -r) return;
    const float at_z = z > 12.0f ? z : 12.0f, px = r * g->cm / at_z;
    if (px < least) { i *= pcg_clamp(px / least, 0.25f, 1.0f); r *= least / (px > 1.0e-3f ? px : 1.0e-3f); }
    if (px < 0.3f) return;
    if (kind != PC_GFX_MARK) { const float k = fits_eye(g, px); i *= k; a *= k; }
    pc_gfx_vert* v = &g->s->v[g->s->nv];
    const uint16_t b = (uint16_t)g->s->nv; uint16_t* x_ = &g->s->ix[g->s->ni];
    for (int k = 0; k < 4; k++, v++) {
        v->u = k & 1 ? 1.0f : -1.0f; v->v = k & 2 ? 1.0f : -1.0f;
        v->x = p[0] + v->u * r; v->y = p[1] + v->v * r; v->z = at_z;
        v->r = col[0] * i; v->g = col[1] * i; v->b = col[2] * i; v->a = a; v->kind = (float)kind; v->p = par; v->q = r;
    }
    x_[0] = b; x_[1] = (uint16_t)(b + 1); x_[2] = (uint16_t)(b + 2); x_[3] = (uint16_t)(b + 2); x_[4] = (uint16_t)(b + 1); x_[5] = (uint16_t)(b + 3);
    g->s->nv += 4; g->s->ni += 6;
}
static void glow(pen* g, const float p[3], float r, const float col[3], float i, float sharp, float least) { round_(g, PC_GFX_GLOW, p, r, col, i, 0.0f, sharp, least); }

/* a mark on the surface at p (from the camera) */
static void mark(pen* g, int kind, const float p[3], const float n[3], float r, const float col[3], float i, float t, float wide, uint32_t seed)
{
    if (g->s->n_mark >= PC_GFX_MARKS || !pcg_fine(p) || !(r > 1.0f) || !(i > 0.004f) || p[2] < -r) return;
    if (p[2] > 0 && r * g->cm / p[2] < 1.5f) return;
    pc_gfx_mark* m = &g->s->mark[g->s->n_mark];
    memset(m, 0, sizeof *m);
    memcpy(m->at, p, 12); m->radius = r; memcpy(m->n, n, 12); m->seed = (float)(seed & 1023u) * 0.37f; m->kind = (float)kind; m->t = t; m->wide = wide;
    /* his own eyes: he stands right before the wall he shoots at. The mark is on the wall and never on his arm, which is drawn at half the way to it
     * or nearer; and it is as bright as it is far, or it is all he sees */
    if (g->own && kind != 2) { m->from = 0.62f * p[2] > 42.0f ? 0.62f * p[2] : 42.0f; i *= pcg_clamp(pcg_len(p) / 260.0f, 0.10f, 1.0f); }
    for (int k = 0; k < 3; k++) m->col[k] = col[k] * i;
    /* the piece of the picture it can be in */
    if (!room(g, 4, 6)) return;
    const float z = p[2] - r > NEAR_CM ? p[2] - r : NEAR_CM;       /* its front: a square there that covers the ball around it */
    const float k = p[2] > r * 1.2f ? z / p[2] : 0.0f;
    const float one[3] = { 1, 1, 1 };
    const float q[3] = { p[0] * k, p[1] * k, z };
    const int was = g->s->nv;
    if (k > 0.0f) round_(g, PC_GFX_MARK, q, r * 1.25f, one, 1.0f, 0.0f, (float)g->s->n_mark, 0.0f);
    else round_(g, PC_GFX_MARK, (float[3]){ 0, 0, 12.0f }, 12.0f * 2.5f * (g->w->tan[0] > g->w->tan[1] ? g->w->tan[0] : g->w->tan[1]), one, 1.0f, 0.0f, (float)g->s->n_mark, 0.0f);   /* we stand in it */
    if (g->s->nv != was) g->s->n_mark++;
}
/* a light in the world; the weakest goes when there are too many */
static void light(pen* g, const float at[3], float out, const float col[3], float i)
{
    if (g->own || g->scoped) i *= g->room;
    if (g->most > 0.0f && pcg_fine(at)) i *= pcg_clamp(pcg_apart(at, g->w->eye) / (g->scoped ? 250.0f * g->nearer : 420.0f), 0.12f, 1.0f);
    if (!pcg_fine(at) || !(i > 0.01f) || !(out > 30.0f)) return;
    pc_gfx_light l; memcpy(l.at, at, 12); l.in = out * 0.04f; l.out = out;
    for (int k = 0; k < 3; k++) l.col[k] = col[k] * i;
    int to = g->s->n_light;
    if (to >= PC_GFX_LIGHTS) {
        float least = 1.0e9f; to = -1;
        for (int k = 0; k < PC_GFX_LIGHTS; k++) { const pc_gfx_light* o = &g->s->light[k]; const float v = (o->col[0] + o->col[1] + o->col[2]) * o->out / (300.0f + pcg_apart(o->at, g->w->eye)); if (v < least) { least = v; to = k; } }
        if ((l.col[0] + l.col[1] + l.col[2]) * out / (300.0f + pcg_apart(at, g->w->eye)) <= least) return;
        g->s->light[to] = l;
    } else g->s->light[g->s->n_light++] = l;
}

/* ---- lightning --------------------------------------------------------------------------------------------------------------------- */
typedef struct {
    uint32_t seed; float amp, lam;          /* cm: the largest step to the side, the length it takes */
    float core, halo;                       /* cm */
    float hold_a, hold_b;                   /* 1: that end stays where it is, 0: it may stand off */
    float slide;                            /* cm the crooks have moved along */
    float i, tau, speed;                    /* how bright; with tau > 0: dies down behind a front that moves at `speed` */
    float solid, least;
    float grow;                             /* > 0: thinner towards the end (a side branch) */
    float tip;                              /* cm before its end in which it runs out to a point */
} zap;
/* the point at s of the way a + d s; only steps of at least `step` */
static void zap_at(const zap* z, const float a[3], const float d[3], const float u[3], const float v[3], float len, float s, float step, float o[3])
{
    float x = 0, y = 0, lam = z->lam, amp = z->amp;
    for (uint32_t k = 0; k < 6 && (k == 0 || lam >= step * 0.99f); k++) {
        const float at = (s + z->slide) / lam;
        x += amp * jagged(z->seed + k * 2u, at); y += amp * jagged(z->seed + k * 2u + 1u, at);
        lam *= 0.5f; amp *= 0.56f;
    }
    const float ea = z->hold_a > 0 ? pcg_clamp(s / (0.7f * z->lam), 0, 1) : 1.0f, eb = z->hold_b > 0 ? pcg_clamp((len - s) / (0.5f * z->lam), 0, 1) : 1.0f, e = ea * eb;
    for (int k = 0; k < 3; k++) o[k] = a[k] + d[k] * s + (u[k] * x + v[k] * y) * e;
}
/* From s0 to s1 of the way a -> b (both from the camera). age: seconds since the front left a. Two bands: a narrow one with the white
 * core in every crook, and a wide soft one that follows only the crooks longer than it is wide (else it would fold over itself, and
 * every fold is a knot of light). */
#define THIN 3.4f
static void strike(pen* g, const zap* z, const float a[3], const float b[3], float s0, float s1, float age, const float tint[3])
{
    float d[3]; pcg_sub(d, b, a);
    const float len = pcg_fine(a) && pcg_fine(b) ? pcg_len(d) : 0.0f;
    if (!(len > 1.0f) || !(z->i > 0.004f)) return;
    if (g->s->nv > PC_GFX_VERTS - 32) { g->s->lost++; return; }       /* full */
    const float ahead[3] = { 0, 0, 1 }; pcg_unit(d, ahead);
    s0 = pcg_clamp(s0, 0, len); s1 = pcg_clamp(s1, s0, len);
    if (s1 - s0 < 0.5f) return;
    float u[3], v[3]; sides(d, u, v);
    for (int band = z->core > 0 ? 0 : 1; band < 2; band++) {
        const float wide = band ? z->halo : z->core * THIN, fine = wide * (band ? 1.6f : 0.55f);
        if (!(wide > 0.05f)) continue;
        line l; line_begin(&l, tint, band ? 0.0f : 1.0f / THIN, band ? 0.0f : z->solid, band ? z->least * 1.5f : z->least);
        float s = s0;
        for (int n = 0; n < 700; n++) {
            const float x[3] = { a[0] + d[0] * s, a[1] + d[1] * s, a[2] + d[2] * s }, far1 = pcg_len(x);
            float side = 1.0f;              /* how much of its length is seen (the sine of the angle it is looked at); a crook is never shorter on the picture than the line is wide */
            if (far1 > 1.0f) { float c[3]; cross3(c, d, x); side = pcg_clamp(pcg_len(c) / far1, 0.02f, 1.0f); }
            float step = z->lam * 0.0625f; while (step < z->lam && (step < far1 * 0.007f || step * side < fine)) step *= 2.0f;
            float p[3]; zap_at(z, a, d, u, v, len, s, step, p);
            float i = z->i * (band && z->core > 0 ? 0.42f : 1.0f), w = wide;
            if (z->tau > 0) i *= expf(-pcg_clamp(age - s / z->speed, 0, 10) / z->tau);
            if (z->grow > 0) { const float k = 1.0f - 0.92f * s / len; w *= 0.25f + 0.75f * k; i *= 0.15f + 0.85f * k; }
            if (z->tip > 0) { const float k = pcg_clamp((s1 - s) / z->tip, 0, 1); w *= 0.15f + 0.85f * k; i *= k; }
            { const float along = pcg_clamp(side * 3.5f, 0, 1); i *= band ? 0.12f + 0.88f * along : 0.6f + 0.4f * along; }       /* seen from behind the whole length lies on itself: less of the wide light then */
            line_to(g, &l, p, w, i);
            if (s >= s1 || g->s->nv > PC_GFX_VERTS - 4) break;
            s = (floorf(s / step + 1.0e-3f) + 1.0f) * step; if (s > s1 - 0.25f * step) s = s1;
        }
        line_end(g, &l);
    }
}
/* it strikes `rate` times a second; *k = which strike it is now, returns how much of its light is left (1 .. low) */
static float beat(double t, float rate, float low, uint32_t* k) { const double x = t * (double)rate, f = floor(x); *k = (uint32_t)(int64_t)f; return low + (1.0f - low) * (float)(1.0 - (x - f)); }

/* n arcs from p along the surface with the normal d (open 0) or into the air (open 1), of about `reach` cm */
static void crackle(pen* g, uint32_t seed, const float p[3], const float n[3], int count, float reach, float open, float core, float i, const float tint[3], double t, float rate)
{
    for (int k = 0; k < count; k++) {
        uint32_t hit; const float b = beat(t + (double)h01(seed, 77u + (uint32_t)k), rate * (0.8f + 0.4f * h01(seed, 60u + (uint32_t)k)), 0.35f, &hit);
        const uint32_t s = mix(seed + (uint32_t)k * 131u + hit * 7919u);
        float d[3], q[3]; away_from(d, s, n, 1.0f);
        const float flat = pcg_dot(d, n) * (1.0f - open);
        for (int j = 0; j < 3; j++) d[j] -= n[j] * flat;
        pcg_unit(d, n);
        const float r = reach * (0.45f + 0.75f * h01(s, 9));
        for (int j = 0; j < 3; j++) q[j] = p[j] + d[j] * r + n[j] * (2.0f + 5.0f * h01(s, 10));
        const zap z = { .seed = s, .amp = r * 0.16f, .lam = r * 0.8f, .core = core, .halo = core * 5.0f, .hold_a = 1, .i = i * b * (0.5f + 0.5f * h01(s, 11)), .solid = 0.25f, .least = 1.6f, .grow = 1 };
        strike(g, &z, p, q, 0, 1.0e6f, 0, tint);
    }
}
/* sparks that fly off, fall and go out. t: seconds since then */
static void sparks(pen* g, uint32_t seed, const float p[3], const float n[3], int count, float fast, float t, const float tint[3], float i)
{
    if (!(t >= 0.0f) || t > 0.75f) return;
    for (int k = 0; k < count; k++) {
        const uint32_t s = seed + 1000u + (uint32_t)k * 17u;
        const float life = 0.22f + 0.45f * h01(s, 3);
        if (t >= life) continue;
        float d[3]; away_from(d, s, n, 0.95f);
        const float v = fast * (0.35f + 0.9f * h01(s, 4)), left = 1.0f - t / life;
        line l; line_begin(&l, tint, 0.40f, 0.35f, 1.2f);
        const float tail = t < 0.042f ? t : 0.042f, thick = 0.40f + 0.35f * h01(s, 5);
        for (int j = 0; j <= 3; j++) {
            const float y = (float)j / 3.0f, x = t - tail * (1.0f - y), run = v * (1.0f - expf(-3.0f * x)) / 3.0f, fall = 0.5f * 800.0f * x * x;
            float q[3]; for (int c = 0; c < 3; c++) q[c] = p[c] + d[c] * run + g->down[c] * fall;
            line_to(g, &l, q, thick * (0.12f + 0.88f * y * (j == 3 ? 0.55f : 1.25f)), i * (0.10f + 0.90f * y) * (0.25f + 0.75f * left) * 2.4f);
        }
        line_end(g, &l);
    }
}

/* ---- what has to be remembered ------------------------------------------------------------------------------------------------------ */
#define KEEP_HITS 96
#define KEEP_MARKS 12
struct pc_gfx_keep {
    struct { uint32_t id; float late; double born; } hit[KEEP_HITS]; uint32_t n_hit;
    struct { uint32_t id; float at[3], n[3], size; double born; int bullet; } mark[KEEP_MARKS]; uint32_t n_mark;
    struct { uint32_t id; float cole[3], hand[3]; int have; double born; float alone; } flash;
    double last;                    /* the clock of the last picture */
    uint32_t dry, dry_seen; double dry_at;
    float muzzle[3], muzzle_dir[3], arm[3][3]; int have_muzzle, have_arm;       /* this picture's: filled by pc_guns_fx_build */
    int own, set; float close, over[3], turned;  /* own: first person: the gun is drawn that much nearer to the eye. set: what is up for it, in the world; degrees its drum has turned */
};
unsigned pc_guns_fx_keep_bytes(void) { return (unsigned)sizeof(pc_gfx_keep); }

void pc_guns_fx_test_keep(pc_gfx_keep* m, const pc_guns_fx_play* t) { m->have_muzzle = 1; memcpy(m->muzzle, t->muzzle, 12); memcpy(m->muzzle_dir, t->dir, 12); m->have_arm = 0; }

/* a hit is seen when the bolt gets there. Looked up once, when the hit is new: the bolt that ends in the same place */
static float hit_late(pc_gfx_keep* m, const pc_shot* e, const pc_shot* shot, int n, double now)
{
    for (uint32_t k = 0; k < KEEP_HITS; k++) if (m->hit[k].id == e->id) return m->hit[k].late;
    float late = 0.0f;
    if (e->bullet != PC_BULLET_PINBALL)
        for (int i = 0; i < n; i++) {
            const pc_shot* t = &shot[i];
            if (t->kind != PC_SHOT_TRACER || t->bullet != e->bullet || !(t->speed > 100.0f) || fabsf(t->age - e->age) > 0.004f || pcg_apart(t->b, e->a) > 5.0f) continue;
            late = pcg_clamp(t->start + pcg_apart(t->a, t->b) / t->speed, 0, 0.4f); break;
        }
    for (int i = 0; i < n && late <= 0.0f; i++) if (shot[i].kind == PC_SHOT_CHAIN && fabsf(shot[i].age - e->age) < 0.004f && pcg_apart(shot[i].b, e->a) < 5.0f) late = 0.045f;      /* JUMP */
    const uint32_t k = m->n_hit++ % KEEP_HITS;
    m->hit[k].id = e->id; m->hit[k].late = late; m->hit[k].born = now;
    return late;
}
int (*g_pc_gfx_wet)(const float at[3]);
static void keep_mark(pc_gfx_keep* m, const pc_shot* e, const float at[3], float size, double born)
{
    for (uint32_t k = 0; k < KEEP_MARKS; k++) if (m->mark[k].id == e->id) return;
    const uint32_t k = m->n_mark++ % KEEP_MARKS;
    m->mark[k].id = e->id; memcpy(m->mark[k].at, at, 12); memcpy(m->mark[k].n, e->dir, 12); m->mark[k].born = born; m->mark[k].bullet = e->bullet; m->mark[k].size = size;
}
static int near_cam(const float p[3], float cm) { return pcg_dot(p, p) < cm * cm; }

/* ---- each kind of thing ------------------------------------------------------------------------------------------------------------- */
static const float k_white[3] = { 1, 1, 1 };

static void tracer(pen* g, const pc_shot* e)
{
    look own = *look_of(e->bullet); const look* const L = &own;
    if (e->power > 0.0f) {              /* loaded (M16Hz): the same bolt, but a thick one that stays */
        const float x = pcg_clamp(e->power, 0, 1);
        own.core *= 1.0f + 1.3f * x; own.halo *= 1.0f + 0.9f * x; own.jag *= 1.0f + 0.35f * x; own.stay *= 1.0f + 1.2f * x; own.fork *= 1.0f - 0.45f * x; own.head *= 1.0f + 0.8f * x; own.light *= 1.0f + 0.7f * x;
    }
    const float age = e->age - e->start;
    if (!(age >= 0.0f) || !(e->speed > 10.0f)) return;
    float a[3], b[3]; see(g, e->a, a); see(g, e->b, b);
    float d[3]; pcg_sub(d, b, a);
    const float len = pcg_fine(d) ? pcg_len(d) : 0.0f;
    if (len < 2.0f) return;
    const float ahead[3] = { 0, 0, 1 }; pcg_unit(d, ahead);
    const float run = age * e->speed, front = run < len ? run : len, tail = run - 4.0f * L->stay * e->speed;
    const float end = smooth(e->life, e->life - 0.08f, e->age);         /* (never cut off while it is still bright) */
    /* he shoots away from the camera: seen along its length every crook lies on the next, so it is straighter then */
    float c[3]; { float m[3]; pcg_mad(m, a, d, len < 900.0f ? len * 0.6f : 540.0f); cross3(c, d, m); const float l = pcg_len(m); c[0] = pcg_clamp(pcg_len(c) / (l > 1 ? l : 1) * 2.6f, 0, 1); }
    const float amp = L->jag * L->lam * (0.22f + 0.78f * c[0]);
    const uint32_t seed = mix(e->id * 2654435761u);
    const int ball = e->bullet == PC_BULLET_PINBALL;
    uint32_t hit; const float b1 = beat(g->now + (double)h01(seed, 5), 30.0f, 0.75f, &hit);
    if (tail < front) {
        const float s0 = tail > 0 ? tail : 0;
        /* the wide glow along the way, the bolt, and a thinner one that winds around it and strikes anew */
        zap z = { .seed = seed, .amp = 0.0f, .lam = 512.0f, .core = 0.0f, .halo = L->halo * 2.6f, .i = 0.24f * end, .tau = L->stay * 1.5f, .speed = e->speed, .least = 3.0f };
        strike(g, &z, a, b, s0, front, age, L->edge);
        z = (zap){ .seed = seed, .amp = amp * 0.5f, .lam = L->lam, .core = L->core, .halo = L->halo, .hold_a = 1, .hold_b = 1, .i = 2.0f * b1 * end, .tau = L->stay, .speed = e->speed, .solid = 0.9f, .least = 2.6f };
        strike(g, &z, a, b, s0, front, age, L->tint);
        z = (zap){ .seed = mix(seed + hit), .amp = amp * 1.15f, .lam = L->lam, .core = L->core * 0.55f, .halo = L->halo * 0.4f, .hold_a = 1, .hold_b = 1, .i = 1.7f * b1 * end, .tau = L->stay * 0.7f, .speed = e->speed, .solid = 0.3f, .least = 1.6f };
        strike(g, &z, a, b, s0, front, age, L->edge);
        z = (zap){ .seed = seed, .amp = 1.2f, .lam = 96.0f, .core = L->core * 1.1f, .halo = L->halo * 0.7f, .hold_a = 1, .hold_b = 1, .i = 2.1f * end, .tau = L->stay * 0.45f, .speed = e->speed, .solid = 1.0f, .least = 3.0f };       /* the hot straight middle: gone first */
        strike(g, &z, a, b, s0, front, age, L->tint);
        if (L->fork > 0 && g->s->nv < PC_GFX_VERTS / 2) {              /* side branches, where it is still bright and near enough to be seen */
            const int k0 = (int)(s0 / L->fork), k1 = (int)(front / L->fork);
            for (int k = k0, made = 0; k <= k1 && made < 26; k++) {
                const uint32_t s = mix(seed + 77u + (uint32_t)k);
                const float at = ((float)k + h01(s, 1)) * L->fork, old = age - at / e->speed;
                if (at < 40.0f || at > front || at > len - 20.0f || old < 0) continue;
                const float left = expf(-old / 0.055f);
                float p[3]; pcg_mad(p, a, d, at);
                if (left < 0.06f || p[2] < NEAR_CM || p[2] > 7000.0f) continue;
                float o[3], q[3]; away_from(o, s, d, 0.5f);
                pcg_mad(q, p, o, 45.0f + 120.0f * h01(s, 4) * h01(s, 5));
                const zap f = { .seed = mix(s + hit), .amp = 9.0f, .lam = 48.0f, .core = L->core * 0.6f, .halo = L->halo * 0.4f, .hold_a = 1, .i = 2.3f * left * end, .solid = 0.3f, .least = 1.6f, .grow = 1 };
                strike(g, &f, p, q, 0, 1.0e6f, 0, h01(s, 6) < 0.6f ? L->edge : L->tint);
                made++;
            }
        }
    }
    if (run < len) {                    /* the front */
        float p[3]; pcg_mad(p, a, d, run);
        glow(g, p, L->head * 3.0f, L->tint, 0.45f, 2.0f, 7.0f);
        glow(g, p, L->head * 0.8f, L->tint, 2.6f, 2.5f, 3.0f);
        if (ball) {                     /* a ball of its own: arcs jump around it, and it trembles */
            uint32_t h2; const float b2 = beat(g->now + (double)h01(seed, 6), 26.0f, 0.5f, &h2);
            round_(g, PC_GFX_BURST, p, 34.0f, L->tint, 1.5f, 0.35f, h01(seed, 8 + h2) * 64.0f, 3.0f);
            for (int k = 0; k < 6; k++) {
                const uint32_t s = mix(seed + h2 * 31u + (uint32_t)k * 7u);
                float o1[3], o2[3], q1[3], q2[3]; const float back[3] = { -d[0], -d[1], -d[2] };
                away_from(o1, s, d, 2.0f); away_from(o2, s + 1u, k < 3 ? o1 : back, 0.8f);
                pcg_mad(q1, p, o1, 7.0f); pcg_mad(q2, p, o2, 20.0f + 34.0f * h01(s, 3));
                const zap z = { .seed = s, .amp = 7.0f, .lam = 32.0f, .core = 0.8f, .halo = 5.5f, .hold_a = 1, .i = 2.0f * b2, .solid = 0.3f, .least = 1.6f, .grow = 1 };
                strike(g, &z, q1, q2, 0, 1.0e6f, 0, k & 1 ? L->edge : L->tint);
            }
        }
        float w[3]; pcg_lerp(w, e->a, e->b, run / len);
        light(g, w, ball ? 700.0f : 650.0f, L->tint, (ball ? 1.5f : 1.1f) * L->light);
    }
    if (e->bullet != PC_BULLET_PINBALL && run >= len * 0.4f) {       /* the bolt itself shines on what it passes, close to where it ends */
        float w[3]; pcg_lerp(w, e->a, e->b, 0.55f);
        light(g, w, 550.0f, L->edge, 0.8f * L->light * end * expf(-pcg_clamp(age - 0.55f * len / e->speed, 0, 5) / L->stay));
    }
}

/* where the shot leaves: in front of the gun. `alone` 1: a single shot; 0: one of a fast row: half as wide, sooner gone and further out, so the
 * gun can be seen between the shots */
static void flash(pen* g, const pc_shot* e, const float at[3], const float dir[3], float scale, float alone)
{
    const look* L = look_of(e->bullet);
    const float t = e->age * (1.7f - 0.7f * alone), T = 0.11f;
    if (e->bullet == PC_BULLET_TRIPWIRE) scale *= 0.7f;       /* (it throws a small thing) */
    const float out = (7.0f + 9.0f * (1.0f - alone)) * scale; scale *= 0.5f + 0.5f * alone;
    if (!(t < T)) return;
    const float left = 1.0f - t / T, hot = expf(-t / 0.035f) * (g->own ? pcg_clamp(0.30f + 1.3f * g->room, 0, 1) : 1.0f);
    float p[3], d[3]; see(g, at, p); see_dir(g, dir, d);
    const uint32_t seed = mix(e->id * 40503u);
    float q[3]; pcg_mad(q, p, d, out);
    glow(g, q, 90.0f * scale, L->tint, 0.36f * hot, 2.4f, 4.0f);
    glow(g, q, 17.0f * scale * (0.8f + 0.6f * (1.0f - left)), L->tint, 1.8f * hot, 2.0f, 2.0f);
    round_(g, PC_GFX_BURST, q, (42.0f + 34.0f * (1.0f - left)) * scale, L->tint, 1.35f * hot + 0.25f * left, 0.22f * hot, h01(seed, 1) * 64.0f, 2.0f);
    /* a tongue of lightning out of the barrel, and arcs that jump back over the gun */
    uint32_t hit; const float b = beat(g->now + (double)h01(seed, 2), 40.0f, 0.6f, &hit);
    for (int k = 0; k < 7; k++) {
        const uint32_t s = mix(seed + (uint32_t)k * 97u + hit * 13u);
        float o[3], r[3]; away_from(o, s, d, k < 4 ? 0.12f : 0.75f);
        pcg_mad(r, p, o, scale * (k < 4 ? 45.0f + 75.0f * h01(s, 3) : 16.0f + 30.0f * h01(s, 3)));
        const zap z = { .seed = s, .amp = 7.5f, .lam = 36.0f, .core = 0.50f, .halo = 4.5f, .hold_a = 1, .i = 2.6f * b * left, .solid = 0.35f, .least = 1.6f, .grow = 1 };
        strike(g, &z, p, r, 0, 1.0e6f, 0, k & 1 ? L->edge : L->tint);
    }
    float w[3]; pcg_mad(w, at, dir, 25.0f);
    light(g, w, g->own ? 700.0f : 1000.0f, L->tint, 2.6f * L->light * scale * expf(-t / 0.045f));
}
static void dry(pen* g, const float at[3], const float dir[3], float t, uint32_t seed)
{
    if (!(t >= 0.0f) || t > 0.5f) return;
    static const float warm[3] = { 1.0f, 0.72f, 0.38f }, cold[3] = { 0.35f, 0.6f, 1.0f };
    float p[3], d[3]; see(g, at, p); see_dir(g, dir, d);
    const float left = pcg_clamp(1.0f - t / 0.09f, 0, 1);
    if (left > 0) {
        glow(g, p, 13.0f, cold, 0.9f * left, 2.0f, 2.0f);
        crackle(g, mix(seed), p, d, 2, 11.0f, 1.0f, 0.45f, 1.5f * left, cold, g->now, 30.0f);
    }
    sparks(g, mix(seed + 5u), p, d, 5, 190.0f, t, warm, 0.8f);
}

/* The fuses shine by themselves (the material of Cole's that the gun is drawn with cannot): they are as bright as he has energy, a shot
 * takes their light, and it is back when the gun is ready again */
static void fuses(pen* g, const gun_look* G, const float mz[3], const float dir[3], const float* over, float turned, const pc_guns_state* st, const float tint[3])
{
    if (!(G->ring > 0)) return;
    const float t = st->shot_age, full = pcg_clamp(st->refire, 0, 1);
    float i = (0.25f + 0.75f * pcg_clamp(st->energy, 0, 1)) * (0.30f + 0.70f * full * full);
    if (t >= 0 && t < 0.2f) i += 1.3f * expf(-t / 0.045f);
    i *= pcg_clamp(st->out_time / 0.3f, 0, 1);
    if (!(i > 0.01f)) return;
    float up[3] = { 0, 0, 1 }, side[3], a[3], b[3], c[3], p[3];
    const float y[3] = { 0, 1, 0 };
    if (over) memcpy(up, over, 12);
    cross3(side, up, dir); pcg_unit(side, y); cross3(up, dir, side);
    pcg_mad(a, mz, dir, -G->fuse_from); pcg_mad(b, mz, dir, -G->fuse_to);
    see(g, a, c);
    if (c[2] > 2500.0f || c[2] < NEAR_CM) return;          /* (25 m off nobody sees a fuse) */
    for (int k = 0; k < 6; k++) {
        float off[3], o[3], q[3]; const float w = (float)k * 1.0471976f - turned * 0.0174533f, cw = cosf(w), sw = sinf(w);
        for (int n = 0; n < 3; n++) off[n] = up[n] * cw + side[n] * sw;
        see_dir(g, off, o);
        const float face = -pcg_dot(o, c) / pcg_len(c);     /* 1: on our side of the drum */
        if (face < -0.1f) continue;
        const float out = G->ring + 0.75f;
        for (int n = 0; n < 3; n++) { p[n] = a[n] + off[n] * out; q[n] = b[n] + off[n] * out; }
        float pa[3], pb[3]; see(g, p, pa); see(g, q, pb);
        uint32_t h; const float now = beat(st->time + (double)h01(71u, (uint32_t)k), 17.0f, 0.55f, &h);
        const zap z = { .seed = mix(h * 31u + (uint32_t)k), .amp = 0.55f, .lam = 1.7f, .core = 0.10f, .halo = 1.0f, .hold_a = 1, .hold_b = 1,
                        .i = 1.5f * i * now * pcg_clamp((face + 0.1f) * 2.0f, 0, 1), .solid = 0.1f, .least = 0.8f };
        strike(g, &z, pa, pb, 0, 1.0e6f, 0, tint);
    }
    for (int n = 0; n < 3; n++) p[n] = 0.5f * (a[n] + b[n]);
    see(g, p, c); c[2] -= 3.2f; glow(g, c, 7.5f, tint, 0.34f * i, 2.0f, 1.0f);
    pcg_mad(p, mz, dir, -G->rod); see(g, p, c); c[2] -= 0.6f; glow(g, c, 3.6f, tint, 0.55f * i, 2.0f, 1.0f);
}
/* What shines on the other guns: lightning in glass, sparks in a gap, lamps. Places in gun space (x to the muzzle, y left, z up; tools/weapons), cm */
enum { LAMP_VALVE, LAMP_TUBE, LAMP_BULB, LAMP_GLOW, LAMP_READY };
typedef struct { uint8_t gun, kind, nth; float a[3], b[3], r, crook, wide, much; } lamp;     /* a .. b, r round it is glass; how crooked; the shine round it */
static const lamp k_lamp[] = {
    { PC_GUN_M16HZ, LAMP_VALVE, 0, { 13.9f, 0, 0.8f }, { 13.9f, 0, 9.0f }, 1.85f, 1.0f, 6.5f, 1.0f }, { PC_GUN_M16HZ, LAMP_VALVE, 1, { 18.2f, 0, 0.8f }, { 18.2f, 0, 9.0f }, 1.85f, 1.0f, 6.5f, 1.0f },
    { PC_GUN_M16HZ, LAMP_VALVE, 2, { 22.5f, 0, 0.8f }, { 22.5f, 0, 9.0f }, 1.85f, 1.0f, 6.5f, 1.0f }, { PC_GUN_M16HZ, LAMP_TUBE, 0, { 29.4f, 0, 9 }, { 43.2f, 0, 9 }, 0.55f, 0.6f, 5.0f, 0.7f },
    { PC_GUN_COLERAY, LAMP_BULB, 0, { 7.4f, 0, 9.5f }, { 13.6f, 0, 9.5f }, 0.0f, 1.3f, 9.5f, 1.2f }, { PC_GUN_COLERAY, LAMP_GLOW, 0, { 32.7f, 0, 9.5f }, { 32.7f, 0, 9.5f }, 0.95f, 0, 5.5f, 0.9f },
    { PC_GUN_COLERAY, LAMP_GLOW, 0, { -4.7f, 0, 9.5f }, { -4.7f, 0, 9.5f }, 0.6f, 0, 5.0f, 0.4f }, { PC_GUN_COLERAY, LAMP_TUBE, 0, { -1.9f, 0, 14.5f }, { 0.9f, 0, 14.5f }, 0.5f, 0.35f, 2.6f, 0.6f },
    { PC_GUN_BOLTACTION, LAMP_TUBE, 0, { 14.0f, 0, 9 }, { 24.2f, 0, 9 }, 2.65f, 1.4f, 7.0f, 1.0f }, { PC_GUN_BOLTACTION, LAMP_TUBE, 0, { 79.9f, 0, 9 }, { 81.7f, 0, 9 }, 0.5f, 0.4f, 3.2f, 0.7f },
    { PC_GUN_BOLTACTION, LAMP_READY, 0, { -2.87f, -1.08f, 12.46f }, { -2.87f, -1.08f, 12.46f }, 0.4f, 0, 1.7f, 1 }, { PC_GUN_BOLTACTION, LAMP_READY, 1, { -1.48f, -1.08f, 12.75f }, { -1.48f, -1.08f, 12.75f }, 0.4f, 0, 1.7f, 1 },
    { PC_GUN_BOLTACTION, LAMP_READY, 2, { -0.13f, -1.08f, 12.82f }, { -0.13f, -1.08f, 12.82f }, 0.4f, 0, 1.7f, 1 },
};
/* as bright as he has energy and the gun is ready. The M16Hz fires from one valve after the other: that one flares up and is dark until it is full again, and a load fills all three;
 * the Bolt Action's lamps come on one by one, the last when it can shoot */
static void lamps(pen* g, const float mz[3], const float dir[3], const float* over, const pc_guns_state* st, const look* L)
{
    const pc_gun_grip* const gr = pc_gun_model_grip(st->weapon);
    if (!gr) return;
    float up[3] = { 0, 0, 1 }, side[3], c[3]; const float y[3] = { 0, 1, 0 };
    if (over) memcpy(up, over, 12);
    cross3(side, up, dir); pcg_unit(side, y); cross3(up, dir, side);
    see(g, mz, c); if (c[2] > 2500.0f) return;
    const float t = st->shot_age, full = pcg_clamp(st->refire, 0, 1), out = pcg_clamp(st->out_time / 0.3f, 0, 1), base = (0.25f + 0.75f * pcg_clamp(st->energy, 0, 1)) * out, load = pcg_clamp(st->charge, 0, 1);
    const float hot = t >= 0 && t < 0.3f ? expf(-t / 0.05f) : 0.0f;
    for (int k = 0; k < (int)(sizeof k_lamp / sizeof k_lamp[0]); k++) {
        const lamp* const l = &k_lamp[k];
        if (l->gun != st->weapon) continue;
        float i = base * (0.30f + 0.70f * full * full) + 1.3f * hot * out;
        if (l->kind == LAMP_VALVE) {
            const int all = st->shot_strength > 0.6f, mine = st->shot_count && (all || (st->shot_count - 1u) % 3u == l->nth);
            i = base * (mine ? 0.12f + 0.88f * smooth(0.05f, 0.30f, t) : 1.0f) + (mine ? 1.6f * hot * out : 0.0f) + 0.9f * smooth(0.30f * (float)l->nth, 0.30f * (float)l->nth + 0.34f, load);
        } else if (l->kind == LAMP_READY) i = 1.1f * base * smooth(0.70f + 0.12f * (float)l->nth, 0.74f + 0.12f * (float)l->nth, full);
        i *= l->much;
        if (!(i > 0.01f)) continue;
        float p[3], q[3], a[3], b[3], d[3], to[3], m[3];
        for (int n = 0; n < 3; n++) {
            p[n] = mz[n] + dir[n] * (l->a[0] - gr->muzzle[0]) + side[n] * (l->a[1] - gr->muzzle[1]) + up[n] * (l->a[2] - gr->muzzle[2]);
            q[n] = mz[n] + dir[n] * (l->b[0] - gr->muzzle[0]) + side[n] * (l->b[1] - gr->muzzle[1]) + up[n] * (l->b[2] - gr->muzzle[2]);
        }
        see(g, p, a); see(g, q, b); for (int n = 0; n < 3; n++) { m[n] = 0.5f * (a[n] + b[n]); d[n] = b[n] - a[n]; }
        if (m[2] < NEAR_CM) continue;
        const float* const tint = l->kind == LAMP_BULB || (l->kind == LAMP_GLOW && l->gun == PC_GUN_COLERAY) ? L->edge : L->tint; const float far_ = pcg_len(m), len = pcg_len(d);
        /* on the side of the glass that looks at us */
        for (int n = 0; n < 3; n++) to[n] = -m[n] / far_;
        if (len > 0.1f) { const float x = pcg_dot(to, d) / (len * len); for (int n = 0; n < 3; n++) to[n] -= d[n] * x; }
        const float z1[3] = { 0, 0, -1 }; pcg_unit(to, z1);
        if (len > 0.1f && far_ < 1200.0f) for (int s = 0; s < (l->kind == LAMP_VALVE || l->kind == LAMP_BULB ? 2 : 1); s++) {
            float u[3], v[3]; for (int n = 0; n < 3; n++) { u[n] = a[n] + to[n] * (l->r + 0.15f); v[n] = b[n] + to[n] * (l->r + 0.15f); }
            uint32_t h; const float now = beat(st->time + (double)h01(83u + (uint32_t)k, (uint32_t)s), 15.0f + 4.0f * (float)s, 0.6f, &h);
            const zap z = { .seed = mix(h * 37u + (uint32_t)(k * 5 + s)), .amp = l->crook * (1.0f + 0.5f * (float)s), .lam = 0.42f * len, .core = 0.11f, .halo = 1.2f, .hold_a = 1, .hold_b = 1, .i = 1.3f * i * now, .solid = 0.1f, .least = 0.8f };
            strike(g, &z, u, v, 0, 1.0e6f, 0, tint);
        }
        for (int n = 0; n < 3; n++) m[n] += to[n] * (l->r + 0.8f);
        glow(g, m, l->wide, tint, 0.32f * i, 2.0f, 1.0f);
    }
}
/* what was drawn since then goes nearer to the eye, on the same lines, and as much smaller: as his own arms and the gun in his hand are (pc_fp.c) */
static void scene_nearer(pc_gfx_scene* sc, int v0, int m0, float close)
{
    if (!(close < 1.0f)) return;
    for (int i = v0; i < sc->nv; i++) {
        pc_gfx_vert* const o = &sc->v[i]; const int kind = (int)(o->kind + 0.5f);
        o->x *= close; o->y *= close; o->z *= close;
        if (kind == PC_GFX_GLOW || kind == PC_GFX_BURST || kind == PC_GFX_RING || kind == PC_GFX_BALL || kind == PC_GFX_ORB) o->q *= close;
    }
    for (int i = m0; i < sc->n_mark; i++) { for (int k = 0; k < 3; k++) sc->mark[i].at[k] *= close; sc->mark[i].radius *= close; sc->mark[i].wide *= close; }
}
/* what was drawn since then has its places against the eye his pose was made for: into this picture, whose eye may be a little beside it and turned (the
 * view shakes, bobs): so it is where the hands and what they hold are drawn */
static void scene_true(const pc_gfx_view* w, const pc_fp_sparks* h, pc_gfx_scene* sc, int v0, int m0)
{
    const float* ax[3] = { w->right, w->up, w->ahead }; float R[3][3], off[3], d[3];
    for (int k = 0; k < 3; k++) d[k] = h->eye[k] + g_pc_fp_moved[k] - w->eye[k];
    if (!pcg_fine(d) || !(pcg_len(d) < 60.0f)) return;
    for (int i = 0; i < 3; i++) { for (int j = 0; j < 3; j++) R[i][j] = pcg_dot(ax[i], h->ax[j]); off[i] = pcg_dot(ax[i], d); if (!pcg_fine(R[i]) || !(R[i][i] > 0.8f)) return; }
    #define TURN(p, o) { const float x_ = (p)[0], y_ = (p)[1], z_ = (p)[2]; for (int i_ = 0; i_ < 3; i_++) (p)[i_] = R[i_][0] * x_ + R[i_][1] * y_ + R[i_][2] * z_ + (o)[i_]; }
    const float none[3] = { 0, 0, 0 };
    for (int i = v0; i < sc->nv; i++) { float p[3] = { sc->v[i].x, sc->v[i].y, sc->v[i].z }; TURN(p, off); sc->v[i].x = p[0]; sc->v[i].y = p[1]; sc->v[i].z = p[2]; }
    for (int i = m0; i < sc->n_mark; i++) { TURN(sc->mark[i].at, off); TURN(sc->mark[i].n, none); }
    #undef TURN
}
/* the lightning that runs down his arm: from the shoulder to the muzzle. `front` 0 .. 1: how far it has come, i = how bright */
static void arm(pen* g, const float joint[4][3], const look* L, float front, float i, uint32_t seed)
{
    if (!(i > 0.02f)) return;
    float p[4][3], len[3], all = 0;
    for (int k = 0; k < 4; k++) { see(g, joint[k], p[k]); if (!pcg_fine(p[k])) return; }
    for (int k = 0; k < 3; k++) { len[k] = pcg_apart(p[k], p[k + 1]); all += len[k]; }
    if (!(all > 20.0f) || all > 260.0f) return;
    for (int strand = 0; strand < 5; strand++) {
        uint32_t hit; const float b = beat(g->now + (double)strand * 0.013, 22.0f + 5.0f * (float)strand, 0.45f, &hit);
        const uint32_t s = mix(seed + hit * 257u + (uint32_t)strand);
        line l; line_begin(&l, strand & 1 ? L->edge : L->tint, 0.28f, 0.6f, 1.6f);
        const float turn = (h01(s, 1) < 0.5f ? -1.0f : 1.0f) * (0.055f + 0.05f * h01(s, 2)), start = 6.2831853f * h01(s, 3);
        float done = 0;
        for (int k = 0; k < 3; k++) {
            float d[3], u[3], v[3]; pcg_sub(d, p[k + 1], p[k]); const float ahead[3] = { 0, 0, 1 }; pcg_unit(d, ahead); sides(d, u, v);
            const int n = (int)(len[k] / 2.2f) + 1;
            for (int j = k ? 1 : 0; j <= n; j++) {
                const float at = len[k] * (float)j / (float)n, x = (done + at) / all;
                if (x > front) break;
                const float a = start + turn * (done + at) + 1.5f * jagged(s + 5u, (done + at) / 9.0f) + 0.6f * jagged(s + 6u, (done + at) / 4.0f);
                const float r = (7.4f - 3.0f * x) * (1.0f + 0.30f * jagged(s + 9u, (done + at) / 6.0f) + 0.16f * jagged(s + 10u, (done + at) / 2.6f)) * (k == 2 ? 0.62f : 1.0f);
                float q[3]; for (int c = 0; c < 3; c++) q[c] = p[k][c] + d[c] * at + (u[c] * cosf(a) + v[c] * sinf(a)) * r;
                const float run = front < 1.0f ? expf(-(front - x) / 0.22f) : 0.55f + 0.45f * x;       /* brightest at its front */
                line_to(g, &l, q, strand == 0 ? 1.7f : 1.2f, i * b * run * 2.6f);
            }
            done += len[k];
        }
        line_end(g, &l);
    }
    float q[3]; const float x = pcg_clamp(front, 0, 1) * all;
    for (int k = 0, d = 0; k < 3 && !d; k++) { float s = x; for (int j = 0; j < k; j++) s -= len[j]; if (s <= len[k] || k == 2) { pcg_lerp(q, p[k], p[k + 1], pcg_clamp(s / (len[k] > 1 ? len[k] : 1), 0, 1)); d = 1; } }
    glow(g, q, 26.0f, L->tint, 0.55f * i, 2.0f, 2.0f);
    for (int k = 0; k < 6; k++) { float c[3]; const float y = ((float)k + 0.5f) / 6.0f * 3.0f; const int j = (int)y; if ((float)k / 6.0f > front) break; pcg_lerp(c, p[j], p[j + 1], y - (float)j); glow(g, c, 21.0f, L->tint, 0.20f * i, 1.6f, 2.0f); }     /* the light it has on his sleeve */
}

/* something was hit. n: away from the surface */
static void impact(pen* g, const pc_shot* e, float t)
{
    const look* L = look_of(e->bullet);
    if (!(t >= 0.0f)) return;
    const int foe = (e->what & PC_HIT_ENEMY) != 0, head = (e->what & PC_HIT_HEAD) != 0, down = (e->what & PC_HIT_DEFEATED) != 0;
    float p[3], n[3]; see(g, e->a, p); see_dir(g, e->dir, n); const float back[3] = { 0, 0, -1 }; pcg_unit(n, back);
    const uint32_t seed = mix(e->id * 69069u);
    float left = pcg_clamp(1.0f - t / (foe ? 0.42f : 0.30f), 0, 1), hot = expf(-t / 0.045f); const float S = (g->own ? pcg_clamp(pcg_len(p) / 600.0f, 0.30f, 1.0f) : 1.0f) * L->hit * gun_of(e->weapon)->hit * (down ? 1.5f : head ? 1.25f : foe ? 1.1f : 1.0f) * (e->n > 0 ? 0.85f : 1.0f);
    const float dim = g->own ? pcg_clamp(pcg_len(p) / 450.0f, 0.16f, 1.0f) : 1.0f; left *= dim; hot *= dim;      /* (a wall at arm's length: it would be all there is to see) */
    float q[3]; pcg_mad(q, p, n, 9.0f);
    glow(g, q, 115.0f * S, L->tint, (foe ? 0.75f : 0.55f) * hot, 2.4f, 7.0f);
    glow(g, q, 24.0f * S, L->tint, 3.0f * hot, 2.0f, 3.0f);
    round_(g, PC_GFX_BURST, q, (44.0f + 60.0f * pcg_clamp(t / 0.12f, 0, 1)) * S, L->tint, 2.4f * hot, 0.3f * hot, h01(seed, 1) * 64.0f, 4.0f);
    /* the ring: on the wall, or around him */
    const float r = pcg_clamp(t / (foe ? 0.20f : 0.17f), 0, 1), out = 1.0f - (1.0f - r) * (1.0f - r);
    if (r < 1.0f) {
        if (foe) round_(g, PC_GFX_RING, q, (24.0f + (down ? 118.0f : 62.0f) * out) * S, L->tint, 1.7f * (1.0f - r) * (1.0f - r), 0.0f, 0.035f + 0.09f * (1.0f - r), 4.0f);
        else mark(g, 1, p, n, (14.0f + 78.0f * out) * S, L->tint, 1.5f * (1.0f - r), out, 0.16f, seed);
    }
    if (left > 0) {
        if (!foe) crackle(g, seed, q, n, 7, 62.0f * S, 0.12f, 0.95f, 2.2f * left, L->tint, g->now, 24.0f);
        else {                          /* it runs over his body: from the hit to places on him, and into the ground */
            float mid[3]; for (int k = 0; k < 3; k++) mid[k] = p[k] - n[k] * 14.0f;
            const int count = down ? 16 : 11;
            for (int k = 0; k < count; k++) {
                uint32_t hit; const float b = beat(g->now + (double)h01(seed, 40u + (uint32_t)k), 21.0f + 8.0f * h01(seed, 50u + (uint32_t)k), 0.35f, &hit);
                const uint32_t s = mix(seed + (uint32_t)k * 131u + hit * 7919u);
                float to[3];
                const float side = 34.0f * h11(s, 1), tall = (head ? -95.0f : -50.0f) + 75.0f * h11(s, 2), deep = 18.0f * h11(s, 3);
                for (int c = 0; c < 3; c++) to[c] = mid[c] - g->down[c] * tall + (c == 0 ? side : 0) + (c == 2 ? -20.0f + deep : 0);
                if (down && k >= 11) for (int c = 0; c < 3; c++) to[c] = mid[c] + g->down[c] * (60.0f + 70.0f * h01(s, 5)) + (c == 0 ? side * 5.0f : 0) + (c == 2 ? 70.0f * h11(s, 6) : 0);
                const zap z = { .seed = s, .amp = 10.0f, .lam = 32.0f, .core = 0.75f, .halo = 6.0f, .hold_a = 1, .hold_b = 1, .i = 2.8f * b * left, .solid = 0.6f, .least = 1.8f, .tip = 26.0f };
                strike(g, &z, q, to, 0, 1.0e6f, 0, k % 3 == 2 ? L->edge : L->tint);
            }
            if (head) crackle(g, seed + 3u, q, (float[3]){ -g->down[0], -g->down[1], -g->down[2] }, 5, 52.0f, 1.0f, 0.9f, 2.4f * left, k_white, g->now, 26.0f);
            if (down) glow(g, mid, 210.0f, L->tint, 0.55f * left * left, 1.8f, 6.0f);
        }
    }
    sparks(g, seed, q, n, (int)((foe ? 16.0f : 13.0f) * L->spark * (down ? 1.6f : 1.0f)), foe ? 620.0f : 520.0f, t, L->tint, 1.0f);
    float w[3]; pcg_mad(w, e->a, e->dir, g->own ? pcg_clamp(0.15f * pcg_len(p), 8.0f, 35.0f) : 35.0f);        /* (as far out as it looks from there) */
    light(g, w, down ? 1100.0f : 800.0f, L->tint, (foe ? 2.6f : 2.0f) * L->light * S * dim * expf(-t / 0.07f));
}
/* the scorch that is left on a wall: t = its age */
#define SCORCH 2.6f
static void scorch(pen* g, const float at[3], const float dir[3], float size, float t, int bullet, uint32_t id)
{
    if (!(t >= 0.0f) || t >= SCORCH) return;
    float p[3], n[3]; see(g, at, p); see_dir(g, dir, n);
    const float x = t / SCORCH;
    mark(g, 0, p, n, 30.0f * size, look_of(bullet)->tint, (1.0f - x) * (1.0f - x) * 1.6f, x, 0, mix(id));
}

/* a Tripwire that sticks. waits: it has no partner yet */
static void mine(pen* g, const pc_shot* e, int waits)
{
    const look* L = look_of(e->bullet);
    float p[3], n[3]; see(g, e->a, p); see_dir(g, e->dir, n); const float back[3] = { 0, 0, -1 }; pcg_unit(n, back);
    const uint32_t seed = mix(e->id * 83492791u);
    const float in = pcg_clamp(e->age / 0.05f, 0, 1), gone = pcg_clamp((e->life - e->age) / 0.4f, 0, 1), k = in * gone;
    const double t = g->now + (double)h01(seed, 3);
    const float pulse = (float)(t * (waits ? 2.2 : 0.9) - floor(t * (waits ? 2.2 : 0.9))), blink = expf(-pulse * 4.0f);
    float q[3]; pcg_mad(q, p, n, 4.0f);
    glow(g, q, 13.0f, L->tint, 3.0f * k, 2.2f, 2.6f);
    glow(g, q, 60.0f, L->tint, (0.35f + 0.55f * blink) * k, 2.0f, 6.0f);
    round_(g, PC_GFX_BURST, q, 24.0f, L->tint, (0.8f + 1.2f * blink) * k, 0.2f, h01(seed, 4u + (uint32_t)(int64_t)floor(t * 14.0)) * 64.0f, 3.0f);
    if (waits) mark(g, 1, p, n, 12.0f + 62.0f * pulse, L->tint, 1.1f * (1.0f - pulse) * k, pulse, 0.18f, seed);
    if (near_cam(p, 4500.0f)) crackle(g, seed, q, n, 4, 30.0f, 0.25f, 0.7f, 1.7f * k, L->tint, t, 13.0f);
    float w[3]; pcg_mad(w, e->a, e->dir, 25.0f);
    light(g, w, 330.0f, L->tint, (0.55f + 0.6f * blink) * k * L->light);
}
/* the live fence: thick, crooked, moving, and never calm */
static void fence(pen* g, const pc_shot* e)
{
    const look* L = look_of(e->bullet);
    float a[3], b[3]; see(g, e->a, a); see(g, e->b, b);
    float d[3]; pcg_sub(d, b, a);
    const float len = pcg_fine(d) ? pcg_len(d) : 0.0f;
    if (len < 5.0f) return;
    const float ahead[3] = { 0, 0, 1 }; pcg_unit(d, ahead);
    const uint32_t seed = mix(e->id * 2246822519u);
    const double t = g->now + 7.0 * (double)h01(seed, 9);
    const float left = e->life - e->age;
    float k = pcg_clamp(left / 0.12f, 0, 1);
    if (left < 1.6f) k *= h01(seed, (uint32_t)(int64_t)floor(t * 17.0)) < 0.35f + 0.4f * left ? 1.0f : 0.3f;      /* it goes out: it flickers */
    const float in = pcg_clamp(e->age / 0.14f, 0, 1), first = expf(-e->age / 0.18f), front = len * in;          /* it snaps from one to the other */
    k *= 1.0f + 1.6f * first;
    const float slide = (float)fmod(t * 55.0, 8192.0);
    uint32_t h1, h2; const float b1 = beat(t, 13.0f, 0.55f, &h1), b2 = beat(t + 0.031, 17.0f, 0.25f, &h2);
    /* the glow of the whole, seen from far; two lines that wind around each other; two that strike anew; one straight hot wire */
    const float wave = (float)(t * 1.15 - floor(t * 1.15));
    const float tip = in < 1.0f ? 90.0f : 0.0f;
    zap z = { .seed = seed, .lam = 512.0f, .halo = 58.0f, .i = 0.55f * k, .least = 7.0f, .tip = tip };
    strike(g, &z, a, b, 0, front, 0, L->tint);
    z = (zap){ .seed = seed, .amp = 1.5f, .lam = 64.0f, .core = 1.25f, .halo = 10.0f, .hold_a = 1, .hold_b = 1, .slide = slide * 2.0f, .i = 2.6f * k, .solid = 0.9f, .least = 3.6f, .tip = tip };
    strike(g, &z, a, b, 0, front, 0, L->tint);
    z = (zap){ .seed = seed + 11u, .amp = 13.0f, .lam = 96.0f, .core = 0.85f, .halo = 7.0f, .hold_a = 1, .hold_b = 1, .slide = slide, .i = 2.2f * k, .solid = 0.7f, .least = 2.2f, .tip = tip };
    strike(g, &z, a, b, 0, front, 0, L->tint);
    z.seed = seed + 23u; z.slide = 8192.0f - slide * 0.8f; z.amp = 15.0f; z.i = 1.5f * k;
    strike(g, &z, a, b, 0, front, 0, L->edge);
    z = (zap){ .seed = mix(seed + h1 * 7919u), .amp = 21.0f, .lam = 96.0f, .core = 0.75f, .halo = 6.0f, .hold_a = 1, .hold_b = 1, .i = 2.5f * k * b1, .solid = 0.6f, .least = 2.0f, .tip = tip };
    strike(g, &z, a, b, 0, front, 0, L->tint);
    z.seed = mix(seed + 5u + h2 * 104729u); z.amp = 30.0f; z.i = 2.2f * k * b2;
    strike(g, &z, a, b, 0, front, 0, L->edge);
    if (in < 1.0f) { float p[3]; pcg_mad(p, a, d, front); glow(g, p, 60.0f, L->tint, 1.2f, 2.0f, 5.0f); round_(g, PC_GFX_BURST, p, 60.0f, L->tint, 2.4f, 0.3f, h01(seed, h1) * 64.0f, 4.0f); }
    /* a wave of light runs along it, and sparks jump off it, mostly to the ground */
    { float p[3]; pcg_mad(p, a, d, len * wave); glow(g, p, 40.0f, L->tint, 1.5f * k * in * smooth(0, 0.12f, wave) * smooth(1, 0.88f, wave), 2.0f, 5.0f); }
    if (near_cam((float[3]){ 0.5f * (a[0] + b[0]), 0.5f * (a[1] + b[1]), 0.5f * (a[2] + b[2]) }, 5500.0f + len)) {
        int count = 2 + (int)(len / 130.0f); if (count > 14) count = 14;
        for (int j = 0; j < count; j++) {
            uint32_t h; const float b3 = beat(t + (double)h01(seed, 100u + (uint32_t)j), 7.0f + 5.0f * h01(seed, 120u + (uint32_t)j), 0.0f, &h);
            const uint32_t s = mix(seed + (uint32_t)j * 31u + h * 15485863u);
            float p[3], o[3], q[3]; pcg_mad(p, a, d, front * h01(s, 1));
            away_from(o, s, h01(s, 2) < 0.7f ? g->down : (float[3]){ -g->down[0], -g->down[1], -g->down[2] }, 0.6f);
            pcg_mad(q, p, o, 28.0f + 62.0f * h01(s, 3));
            const zap f = { .seed = s, .amp = 10.0f, .lam = 40.0f, .core = 0.65f, .halo = 5.0f, .hold_a = 1, .i = 2.7f * k * b3, .solid = 0.3f, .least = 1.6f, .grow = 1 };
            strike(g, &f, p, q, 0, 1.0e6f, 0, j & 1 ? L->edge : L->tint);
        }
    }
    for (int j = 0; j < 3; j++) {       /* its light flickers, but not all of it at once */
        float w[3]; pcg_lerp(w, e->a, e->b, (0.5f + (float)j) / 3.0f * in);
        const float f = 0.8f + 0.2f * jagged(seed + (uint32_t)j, (float)fmod(t * 11.0, 4096.0));
        light(g, w, pcg_clamp(len * 0.55f, 420.0f, 800.0f), L->tint, 1.25f * k * f * L->light);
    }
}
/* the fence got somebody: a = on the fence, b = the middle of him */
static void zapped(pen* g, const pc_shot* e)
{
    const look* L = look_of(e->bullet);
    float a[3], b[3]; see(g, e->a, a); see(g, e->b, b);
    if (!pcg_fine(a) || !pcg_fine(b)) return;
    const uint32_t seed = mix(e->id * 3266489917u);
    const float left = pcg_clamp(1.0f - e->age / 0.4f, 0, 1), hot = expf(-e->age / 0.05f);
    const float up[3] = { -g->down[0], -g->down[1], -g->down[2] };
    glow(g, b, 170.0f, L->tint, 0.7f * hot + 0.25f * left, 2.0f, 6.0f);
    round_(g, PC_GFX_BURST, a, 85.0f, L->tint, 2.4f * hot, 0.3f * hot, h01(seed, 1) * 64.0f, 4.0f);
    for (int k = 0; k < 18; k++) {
        uint32_t hit; const float f = beat(g->now + (double)h01(seed, 40u + (uint32_t)k), 22.0f, 0.3f, &hit);
        const uint32_t s = mix(seed + (uint32_t)k * 131u + hit * 7919u);
        float p[3], q[3];
        for (int c = 0; c < 3; c++) {
            p[c] = k < 6 ? a[c] : b[c] + up[c] * 80.0f * h11(s, 4) + (c == 0 ? 30.0f * h11(s, 5) : 0) + (c == 2 ? -22.0f : 0);
            q[c] = b[c] + up[c] * 82.0f * h11(s, 1) + (c == 0 ? 32.0f * h11(s, 2) : 0) + (c == 2 ? -22.0f : 0);
        }
        if (k >= 6) { float r[3]; pcg_sub(r, q, p); const float l = pcg_len(r); if (l > 55.0f) pcg_mad(q, p, r, 55.0f / l); }      /* short ones, all over him */
        const zap z = { .seed = s, .amp = 9.0f, .lam = 32.0f, .core = 0.75f, .halo = 6.0f, .hold_a = 1, .i = 2.9f * f * left, .solid = 0.6f, .least = 1.8f, .grow = 1 };
        strike(g, &z, p, q, 0, 1.0e6f, 0, k % 3 == 2 ? L->edge : L->tint);
    }
    sparks(g, seed, a, up, 14, 480.0f, e->age, L->tint, 1.0f);
    light(g, e->b, 800.0f, L->tint, 2.4f * left * left * L->light);
}

/* ---- the guns that do more than shoot straight ------------------------------------------------------------------------------------- */
#define JUMP 0.045f                     /* seconds a jump of the loaded shot is on its way (pcg_chain: the next one starts 0.05 s later) */
/* M16Hz, loaded: from one enemy to the next. All jumps stay lit together, so for a moment the whole chain hangs in the air */
static void chain(pen* g, const pc_shot* e)
{
    const look* L = look_of(e->bullet);
    float a[3], b[3], d[3]; see(g, e->a, a); see(g, e->b, b); pcg_sub(d, b, a);
    const float len = pcg_fine(d) ? pcg_len(d) : 0.0f;
    if (!(len > 5.0f) || len > 10000.0f) return;
    const float ahead[3] = { 0, 0, 1 }; pcg_unit(d, ahead);
    const uint32_t seed = mix(e->id * 2246822519u);
    const float in = pcg_clamp(e->age / JUMP, 0, 1), front = len * in, tip = in < 1.0f ? 60.0f : 0.0f, big = 0.6f + 0.4f * pcg_clamp(e->power, 0, 1);
    const float k = smooth(e->life, e->life * 0.30f, e->age) * big, first = expf(-e->age / 0.07f), amp = pcg_clamp(len * 0.075f, 9.0f, 44.0f);
    zap z = { .seed = seed, .lam = 512.0f, .halo = 40.0f, .i = 0.40f * k, .least = 5.0f, .tip = tip };
    strike(g, &z, a, b, 0, front, 0, L->edge);
    z = (zap){ .seed = seed, .amp = amp * 0.35f, .lam = 128.0f, .core = 1.9f * big, .halo = 15.0f, .hold_a = 1, .hold_b = 1, .i = (2.0f + 1.6f * first) * k, .solid = 0.9f, .least = 3.2f, .tip = tip };
    strike(g, &z, a, b, 0, front, 0, L->tint);
    for (int j = 0; j < 4; j++) {       /* four that strike anew, each at its own beat */
        uint32_t hit; const float f = beat(g->now + (double)h01(seed, 11u + (uint32_t)j), 21.0f + 5.0f * (float)j, 0.25f, &hit);
        z = (zap){ .seed = mix(seed + hit * 7919u + (uint32_t)j), .amp = amp * (0.8f + 0.25f * (float)j), .lam = 192.0f, .core = 0.85f, .halo = 7.0f, .hold_a = 1, .hold_b = 1, .i = 2.3f * k * f, .solid = 0.5f, .least = 1.9f, .tip = tip };
        strike(g, &z, a, b, 0, front, 0, j & 1 ? L->edge : L->tint);
    }
    float p[3]; pcg_mad(p, a, d, front);
    if (in < 1.0f) { glow(g, p, 75.0f, L->tint, 0.9f, 2.0f, 6.0f); glow(g, p, 22.0f, L->tint, 2.6f, 2.2f, 3.0f); }
    else { const float hot = expf(-(e->age - JUMP) / 0.06f); round_(g, PC_GFX_BURST, b, 95.0f * big, L->tint, 2.0f * hot, 0.25f * hot, h01(seed, 1) * 64.0f, 4.0f); }
    float w[3]; pcg_lerp(w, e->a, e->b, 0.5f * in); light(g, w, pcg_clamp(len * 0.8f, 500.0f, 1000.0f), L->tint, (1.0f + 1.4f * first) * k * L->light);
}

/* ColeRay: the ball. It flies with a tail; then it stands, drinks everything in, trembles, and draws itself together before it bursts */
static void ball_(pen* g, const pc_shot* e)
{
    const look* L = look_of(e->bullet);
    float p[3], d[3]; see(g, e->a, p); see_dir(g, e->dir, d); const float ahead[3] = { 0, 0, 1 }; pcg_unit(d, ahead);
    const uint32_t seed = mix(e->id * 83492791u);
    const int stands = e->what != 0;
    const float x = stands ? pcg_clamp(e->power, 0, 1) : 0.0f, in = smooth(0, 0.10f, e->age), reach = pcg_clamp(e->size, 200.0f, 1500.0f);
    const float shut = smooth(0.86f, 1.0f, x);              /* the last moment: smaller and white */
    const float r = 36.0f * in * (1.0f + 0.75f * x) * (1.0f - 0.55f * shut) * (1.0f + (0.03f + 0.09f * x) * jagged(seed + 3u, (float)fmod(g->now * 31.0, 4096.0)));
    const double t = g->now + (double)h01(seed, 5);
    glow(g, p, r * 6.5f, L->tint, (0.40f + 0.45f * x) * in, 2.0f, 9.0f);
    glow(g, p, r * 2.6f, L->edge, 0.55f * in, 1.6f, 5.0f);
    round_(g, PC_GFX_ORB, p, r * 2.5f, L->tint, (1.5f + 1.0f * x + 2.5f * shut) * in, 0.05f + 0.95f * x, (float)fmod(t, 64.0), 5.0f);
    /* arcs out of it, into the air and down to the street */
    const float up[3] = { -g->down[0], -g->down[1], -g->down[2] };
    crackle(g, seed, p, up, 5 + (int)(4.0f * x), r * (2.6f + 1.2f * x), 1.0f, 0.95f, (1.9f + 0.8f * x) * in, L->tint, t, 19.0f + 9.0f * x);
    if (near_cam(p, 6000.0f)) for (int j = 0; j < 3 + (int)(4.0f * x); j++) {
        uint32_t hit; const float f = beat(t + (double)h01(seed, 60u + (uint32_t)j), 6.0f + 5.0f * h01(seed, 70u + (uint32_t)j) + 6.0f * x, 0.0f, &hit);
        const uint32_t s = mix(seed + hit * 7919u + (uint32_t)j * 131u);
        float o[3], q[3]; away_from(o, s, g->down, 0.75f); pcg_mad(q, p, o, 150.0f + 150.0f * h01(s, 3));
        const zap z = { .seed = s, .amp = 22.0f, .lam = 96.0f, .core = 0.85f, .halo = 7.0f, .hold_a = 1, .i = 2.4f * f * in, .solid = 0.4f, .least = 1.8f, .grow = 1 };
        strike(g, &z, p, q, 0, 1.0e6f, 0, j & 1 ? L->edge : L->tint);
    }
    /* what it drinks: threads of light that fall into it in a curve, from as far as it drags people once it stands */
    const int threads = near_cam(p, 7000.0f) ? stands ? 52 : 14 : 12;
    const float from = stands ? reach * (0.22f + 0.30f * smooth(0, 0.25f, x)) : r * 4.5f;
    for (int j = 0; j < threads; j++) {
        const double c = t * (double)((stands ? 1.5f + 1.3f * x : 1.6f) * (0.75f + 0.5f * h01(seed, 200u + (uint32_t)j))) + (double)h01(seed, 240u + (uint32_t)j), fc = floor(c);
        const uint32_t s = mix(seed + (uint32_t)j * 977u + (uint32_t)(int64_t)fc * 7919u);
        const float now = (float)(c - fc);
        float n[3], u[3], v[3]; away_from(n, s, up, 1.0f + 0.25f * h11(s, 7)); sides(n, u, v);
        const float far_ = from * (0.35f + 0.65f * h01(s, 4)), turn = 1.6f * h11(s, 5);
        line l; line_begin(&l, j % 3 ? L->tint : L->edge, 0.35f, 0.3f, 1.3f);
        for (int m = 0; m <= 5; m++) {
            const float y = pcg_clamp(now - 0.16f * (1.0f - (float)m / 5.0f), 0, 1), rr = r * 0.9f + far_ * (1.0f - y * y * (1.6f - 0.6f * y)), a = turn * y * y * 2.0f;
            float q[3]; for (int k = 0; k < 3; k++) q[k] = p[k] + (n[k] * cosf(a) + u[k] * sinf(a)) * rr;
            line_to(g, &l, q, (0.5f + 1.5f * y) * (0.25f + 0.75f * (float)m / 5.0f), in * (0.25f + 1.9f * y) * smooth(0, 0.15f, now) * ((float)m / 5.0f) * (stands ? 1.0f : 0.7f));
        }
        line_end(g, &l);
    }
    if (stands) for (int j = 0; j < 2; j++) {               /* rings that close in on it */
        const double c = t * (double)(1.7f + 1.8f * x) + 0.5 * j; const float y = (float)(c - floor(c));
        round_(g, PC_GFX_RING, p, r * 1.3f + reach * 0.42f * (1.0f - y) * (1.0f - y), L->tint, 0.85f * y * (1.0f - shut), 0.0f, 0.02f + 0.03f * y, 5.0f);
    } else {                            /* the tail */
        const float tail = pcg_clamp(e->age * e->speed, 0, 210.0f);
        for (int j = 0; j < 4 && tail > 20.0f; j++) {
            uint32_t hit; const float f = beat(t + 0.017 * j, 24.0f + 4.0f * (float)j, 0.4f, &hit);
            const uint32_t s = mix(seed + hit * 31u + (uint32_t)j * 7u);
            const float back[3] = { -d[0], -d[1], -d[2] }; float o[3], q[3]; away_from(o, s, back, 0.03f); pcg_mad(q, p, o, tail * (0.6f + 0.4f * h01(s, 2)));
            const zap z = { .seed = s, .amp = 13.0f, .lam = 64.0f, .core = 1.0f, .halo = 9.0f, .hold_a = 1, .i = 2.0f * f, .solid = 0.4f, .least = 1.8f, .grow = 1 };
            strike(g, &z, p, q, 0, 1.0e6f, 0, j & 1 ? L->edge : L->tint);
        }
    }
    light(g, e->a, 850.0f + 450.0f * x, L->tint, (1.3f + 1.5f * x + 1.2f * shut) * in * (0.88f + 0.12f * jagged(seed, (float)fmod(t * 17.0, 4096.0))) * L->light);
}
/* it has somebody: a = the middle of him, b = the ball */
static void dragged(pen* g, const pc_shot* e)
{
    const look* L = look_of(e->bullet);
    float a[3], b[3]; see(g, e->a, a); see(g, e->b, b);
    if (!pcg_fine(a) || !pcg_fine(b)) return;
    const uint32_t seed = mix(e->id * 3266489917u);
    const float left = pcg_clamp(1.0f - e->age / 0.30f, 0, 1), up[3] = { -g->down[0], -g->down[1], -g->down[2] };
    glow(g, a, 95.0f, L->tint, 0.30f * left, 2.0f, 5.0f);
    for (int j = 0; j < 2; j++) {
        uint32_t hit; const float f = beat(g->now + (double)h01(seed, 9u + (uint32_t)j), 23.0f + 6.0f * (float)j, 0.35f, &hit);
        const zap z = { .seed = mix(seed + hit * 7919u + (uint32_t)j), .amp = 19.0f + 9.0f * (float)j, .lam = 128.0f, .core = 0.95f, .halo = 8.0f, .hold_a = 1, .hold_b = 1, .i = 2.3f * f * left, .solid = 0.5f, .least = 1.9f };
        strike(g, &z, b, a, 0, 1.0e6f, 0, j ? L->edge : L->tint);
    }
    for (int k = 0; k < 7; k++) {       /* and it runs over him */
        uint32_t hit; const float f = beat(g->now + (double)h01(seed, 40u + (uint32_t)k), 22.0f, 0.3f, &hit);
        const uint32_t s = mix(seed + (uint32_t)k * 131u + hit * 7919u);
        float p[3], q[3];
        for (int c = 0; c < 3; c++) { p[c] = a[c] + up[c] * 70.0f * h11(s, 4) + (c == 0 ? 28.0f * h11(s, 5) : 0) + (c == 2 ? -22.0f : 0); q[c] = p[c] + up[c] * 45.0f * h11(s, 1) + (c == 0 ? 34.0f * h11(s, 2) : 0); }
        const zap z = { .seed = s, .amp = 7.0f, .lam = 32.0f, .core = 0.7f, .halo = 5.5f, .hold_a = 1, .i = 2.5f * f * left, .solid = 0.5f, .least = 1.7f, .grow = 1 };
        strike(g, &z, p, q, 0, 1.0e6f, 0, k % 3 == 2 ? L->edge : L->tint);
    }
}
/* ... and it bursts */
static void burst(pen* g, const pc_shot* e)
{
    const look* L = look_of(e->bullet);
    const float t = e->age, reach = pcg_clamp(e->size, 100.0f, 2000.0f);
    float p[3], n[3]; see(g, e->a, p); see_dir(g, e->dir, n); const float up[3] = { -g->down[0], -g->down[1], -g->down[2] }; pcg_unit(n, up);
    const uint32_t seed = mix(e->id * 69069u);
    const float hot = expf(-t / 0.075f), left = pcg_clamp(1.0f - t / 0.60f, 0, 1), y = pcg_clamp(t / 0.30f, 0, 1), out = 1.0f - (1.0f - y) * (1.0f - y) * (1.0f - y);
    float q0[3]; pcg_mad(q0, p, n, 60.0f);                    /* (its light a little off the wall or the street, else half of it is inside) */
    glow(g, q0, reach * 1.25f, L->tint, 1.25f * hot + 0.16f * left * left, 1.7f, 12.0f);
    glow(g, q0, reach * 0.42f, L->tint, 4.0f * hot, 1.8f, 6.0f);
    round_(g, PC_GFX_BURST, q0, reach * (0.55f + 0.65f * out), L->tint, 2.3f * hot + 0.35f * left * left, 0.35f * hot, h01(seed, 1) * 64.0f, 8.0f);
    if (y < 1.0f) {
        round_(g, PC_GFX_RING, p, reach * (0.10f + 0.95f * out), L->tint, 1.7f * (1.0f - y), 0.0f, 0.022f + 0.05f * (1.0f - y), 8.0f);
        float on[3]; pcg_mad(on, p, n, -30.0f);              /* (the ball stood that far off it) */
        mark(g, 1, on, n, reach * (0.15f + 0.9f * out), L->tint, 2.0f * (1.0f - y), out, 0.14f, seed);
    }
    for (int k = 0; k < 24 && left > 0; k++) {               /* bolts to all sides: they shoot out, then hang and strike anew */
        uint32_t hit; const float f = beat(g->now + (double)h01(seed, 20u + (uint32_t)k), 17.0f + 8.0f * h01(seed, 40u + (uint32_t)k), 0.2f, &hit);
        const uint32_t s = mix(seed + (uint32_t)k * 131u), h = mix(s + hit * 7919u);
        float o[3], q[3]; away_from(o, s, k % 6 == 5 ? g->down : n, 1.0f); for (int c = 0; c < 3; c++) o[c] += 0.12f * h11(h, 5u + (uint32_t)c);
        const float far_ = reach * (0.45f + 0.50f * h01(s, 3)); pcg_mad(q, p, o, far_);
        const zap z = { .seed = h, .amp = far_ * 0.07f, .lam = far_ * 0.4f, .core = 1.5f, .halo = 12.0f, .hold_a = 1, .i = 2.8f * hot + 2.6f * f * left, .solid = 0.6f, .least = 2.2f, .grow = 1, .tip = 40.0f };
        strike(g, &z, p, q, 0, far_ * 1.05f * out + 20.0f, 0, k % 3 == 2 ? L->edge : L->tint);
    }
    sparks(g, seed, p, up, 34, 1500.0f, t, L->tint, 1.3f);
    sparks(g, seed + 7u, p, n, 16, 800.0f, t - 0.04f, k_white, 0.8f);
    light(g, e->a, reach * 2.4f, L->tint, 4.2f * L->light * expf(-t / 0.10f) + 0.5f * left * left);
}

/* Bolt Action: the laser. There at once and dead straight: a white-hot bar that burns thinner, then breaks into glowing pieces that go out
 * one after the other */
static void beam(pen* g, const pc_shot* e)
{
    const look* L = look_of(e->bullet);
    float a[3], b[3], d[3]; see(g, e->a, a); see(g, e->b, b); pcg_sub(d, b, a);
    const float len = pcg_fine(d) ? pcg_len(d) : 0.0f, t = e->age;
    if (!(len > 5.0f)) return;
    const float ahead[3] = { 0, 0, 1 }; pcg_unit(d, ahead);
    const uint32_t seed = mix(e->id * 2654435761u);
    const float end = smooth(e->life, e->life - 0.10f, t), k = expf(-t / 0.085f), slow = expf(-t / 0.17f) * end;
    float s0 = 0; if (g->scoped && e->n == 0) s0 = len > 900.0f ? 450.0f : len * 0.5f;       /* (through the scope its first metres would be all of the picture) */
    zap z = { .seed = seed, .lam = 512.0f, .halo = 62.0f, .i = 0.55f * k * end, .least = 6.0f };
    strike(g, &z, a, b, s0, len, 0, L->tint);
    z = (zap){ .seed = seed, .lam = 512.0f, .core = 0.8f + 4.4f * k, .halo = 9.0f + 22.0f * k, .hold_a = 1, .hold_b = 1, .i = (0.7f * slow + 3.4f * k) * end, .solid = 1.0f, .least = 2.4f + 2.2f * k };
    strike(g, &z, a, b, s0, len, 0, L->tint);
    float c[3]; { float m[3]; pcg_mad(m, a, d, len < 900.0f ? len * 0.6f : 540.0f); cross3(c, d, m); const float l = pcg_len(m); c[0] = pcg_clamp(pcg_len(c) / (l > 1 ? l : 1) * 2.6f, 0.25f, 1); }       /* (as the tracer: straighter when seen along its length) */
    for (int j = 0; j < 2; j++) {       /* lightning that clings to it */
        uint32_t hit; const float f = beat(g->now + 0.021 * j, 27.0f + 6.0f * (float)j, 0.4f, &hit);
        z = (zap){ .seed = mix(seed + hit * 7919u + (uint32_t)j), .amp = (5.0f + 22.0f * (t / 0.4f) + 5.0f * (float)j) * c[0], .lam = 128.0f, .core = 0.6f, .halo = 5.0f, .hold_a = 1, .hold_b = 1, .i = 1.5f * f * slow, .solid = 0.3f, .least = 1.5f };
        strike(g, &z, a, b, s0, len < 9000.0f ? len : 9000.0f, 0, j ? L->edge : L->tint);
    }
    if (t > 0.05f) {                    /* the pieces: where the noise is above what time has eaten */
        const float eaten = -0.55f + 1.7f * (t - 0.05f) / 0.35f;
        line l; line_begin(&l, L->tint, 0.35f, 0.7f, 2.2f);
        for (float s = s0; s < len && g->s->nv < PC_GFX_VERTS - 64;) {
            float p[3]; pcg_mad(p, a, d, s);
            const float there = 0.65f * jagged(seed + 31u, s / 85.0f) + 0.35f * jagged(seed + 32u, s / 27.0f), left_ = smooth(eaten - 0.10f, eaten + 0.22f, there);
            const float drift = 26.0f * (t - 0.05f) * jagged(seed + 33u, s / 140.0f); for (int k_ = 0; k_ < 3; k_++) p[k_] += drift * -g->down[k_];
            line_to(g, &l, p, 1.6f + 3.4f * left_, 2.4f * left_ * end);
            const float at_ = p[2] > 0 ? p[2] : 0; s += at_ < 1200.0f ? 14.0f : at_ < 4000.0f ? 30.0f : 85.0f;
        }
        line_end(g, &l);
    }
    for (int j = 0; j < 3; j++) { float w[3]; pcg_lerp(w, e->a, e->b, j == 0 ? 0.15f : j == 1 ? 0.5f : 0.85f); light(g, w, 750.0f, L->tint, 1.9f * k * L->light); }
}

/* ---- the tick at the reticle: four short strokes, on the finished picture ------------------------------------------------------------ */
#define TICK_PX 1080.0f
static void stroke(pen* g, float x0, float y0, float x1, float y1, float half, const float col[3], float a)      /* 1080ths of the picture from its middle, y up */
{
    if (!room(g, 4, 6)) return;
    const float ax = g->w->tan[0] / g->w->tan[1], sx = 2.0f / (TICK_PX * ax), sy = 2.0f / TICK_PX;
    float dx = x1 - x0, dy = y1 - y0; const float l = sqrtf(dx * dx + dy * dy); if (!(l > 0.01f)) return;
    dx /= l; dy /= l;
    const float w = half + 1.5f;            /* the dark edge around it, and half a pixel to fade in */
    x0 -= dx * 1.5f; y0 -= dy * 1.5f; x1 += dx * 1.5f; y1 += dy * 1.5f;
    pc_gfx_vert* v = &g->s->v[g->s->nv]; const uint16_t b = (uint16_t)g->s->nv; uint16_t* x_ = &g->s->ix[g->s->ni];
    for (int k = 0; k < 4; k++, v++) {
        const float s = k & 1 ? 1.0f : -1.0f, X = (k & 2 ? x1 : x0) - dy * w * s, Y = (k & 2 ? y1 : y0) + dx * w * s;
        v->x = X * sx; v->y = Y * sy; v->z = 1;
        v->u = k & 2 ? l * 0.5f + 1.5f : -(l * 0.5f + 1.5f); v->v = s * w;
        v->r = col[0]; v->g = col[1]; v->b = col[2]; v->a = a; v->kind = PC_GFX_FLAT; v->p = half; v->q = l * 0.5f;
    }
    x_[0] = b; x_[1] = (uint16_t)(b + 1); x_[2] = (uint16_t)(b + 2); x_[3] = (uint16_t)(b + 2); x_[4] = (uint16_t)(b + 1); x_[5] = (uint16_t)(b + 3);
    g->s->nv += 4; g->s->ni += 6;
}
/* a number like 4 or 2.5 and an x behind it, out of strokes; x, y: its lower left corner, h: its height (1080ths of the picture) */
static void number(pen* g, float x, float y, float h, float value, const float col[3], float a)
{
    static const uint8_t seg[10] = { 0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F };       /* top, right up, right down, bottom, left down, left up, middle */
    const float at[7][4] = { { 0, 2, 1, 2 }, { 1, 2, 1, 1 }, { 1, 1, 1, 0 }, { 0, 0, 1, 0 }, { 0, 0, 0, 1 }, { 0, 1, 0, 2 }, { 0, 1, 1, 1 } };
    const int tenth = (int)(pcg_clamp(value, 0, 99) * 10.0f + 0.5f), whole = tenth / 10, part = tenth % 10; int put[3], n = 0, dot = -1;
    if (whole > 9) put[n++] = whole / 10;
    put[n++] = whole % 10; if (part) { dot = n; put[n++] = part; }
    const float w = 0.52f * h, half = h * 0.055f, gap = 0.34f * h;
    for (int i = 0; i < n; i++) {
        if (i == dot) { stroke(g, x, y, x + half, y, half, col, a); x += gap * 0.75f; }
        for (int k = 0; k < 7; k++) if (seg[put[i]] >> k & 1) stroke(g, x + at[k][0] * w, y + at[k][1] * h * 0.5f, x + at[k][2] * w, y + at[k][3] * h * 0.5f, half, col, a);
        x += w + gap;
    }
    stroke(g, x, y, x + w * 0.9f, y + h * 0.55f, half, col, a); stroke(g, x, y + h * 0.55f, x + w * 0.9f, y, half, col, a);
}
/* the scope: the whole picture is one piece, the shader draws it (its own round picture, lines of light, how far the gun is again). It
 * closes in with the zoom and opens with it */
static void scope(pen* g, const pc_guns_state* st)
{
    const float open = pcg_clamp((st->zoom - 1.0f) / 1.5f, 0, 1);
    if (!(open > 0.01f) || !room(g, 4, 6)) return;
    const float ax = g->w->tan[0] / g->w->tan[1]; const look* L = look_of(st->bullet);
    pc_gfx_vert* v = &g->s->v[g->s->nv]; const uint16_t b = (uint16_t)g->s->nv; uint16_t* x_ = &g->s->ix[g->s->ni];
    for (int k = 0; k < 4; k++, v++) {
        v->x = k & 1 ? 1.0f : -1.0f; v->y = k & 2 ? 1.0f : -1.0f; v->z = 1; v->u = v->x * ax; v->v = v->y;
        v->r = L->tint[0]; v->g = L->tint[1]; v->b = L->tint[2]; v->a = pcg_clamp(st->shot_age, 0, 8.0f); v->kind = PC_GFX_SCOPE; v->p = open; v->q = pcg_clamp(st->refire, 0, 1);
    }
    x_[0] = b; x_[1] = (uint16_t)(b + 1); x_[2] = (uint16_t)(b + 2); x_[3] = (uint16_t)(b + 2); x_[4] = (uint16_t)(b + 1); x_[5] = (uint16_t)(b + 3);
    g->s->nv += 4; g->s->ni += 6;
    const float show = smooth(0.75f, 1.0f, open); float pale[3]; for (int c = 0; c < 3; c++) pale[c] = 0.45f + 0.55f * L->tint[c];
    if (show > 0.02f) number(g, 205.0f, -318.0f, 34.0f, st->zoom, pale, 0.85f * show);
}
static void tick(pen* g, const pc_guns_state* st, const pc_shot* shot, int n)
{
    /* the newest of each kind; a kill goes before a head, a head before a body */
    float age[3] = { 9, 9, 9 };
    for (int i = 0; i < n; i++) {
        const pc_shot* e = &shot[i];
        const int k = e->what & PC_HIT_DEFEATED ? 2 : e->what & PC_HIT_HEAD ? 1 : 0;
        if ((e->kind != PC_SHOT_HIT && !(e->kind == PC_SHOT_ZAPPED && k == 2)) || !(e->what & PC_HIT_ENEMY)) continue;
        if (e->age < age[k]) age[k] = e->age;
    }
    static const float T[3] = { 0.20f, 0.28f, 0.42f }, col[3][3] = { { 1, 1, 1 }, { 1.0f, 0.80f, 0.22f }, { 1.0f, 0.20f, 0.16f } };
    int k = 2; while (k >= 0 && age[k] >= T[k]) k--;
    if (k < 0) return;
    const float x = age[k] / T[k], a = x < 0.55f ? 1.0f : 1.0f - (x - 0.55f) / 0.45f, open = 1.0f - expf(-age[k] / 0.035f);
    float c[3]; see(g, st->reticle, c);
    float cx = 0, cy = 0; const float cm = 0.5f * TICK_PX / g->w->tan[1];
    if (pcg_fine(c) && c[2] > NEAR_CM && (st->cam_tan[0] > 0.0f || c[2] > 50.0f)) { cx = c[0] * cm / c[2]; cy = c[1] * cm / c[2]; }
    if (!(fabsf(cx) < 0.45f * TICK_PX) || !(fabsf(cy) < 0.45f * TICK_PX)) cx = cy = 0;
    const float r0 = (k == 2 ? 9.0f : 10.0f + (k ? 2.0f : 0)) + open * (k == 2 ? 9.0f : 4.0f), l = k == 0 ? 9.0f : k == 1 ? 12.0f : 16.0f, h = k == 0 ? 1.1f : k == 1 ? 1.4f : 1.8f, q = 0.70710678f;
    for (int j = 0; j < 4; j++) {
        const float sx = j & 1 ? q : -q, sy = j & 2 ? q : -q;
        stroke(g, cx + sx * r0, cy + sy * r0, cx + sx * (r0 + l), cy + sy * (r0 + l), h, col[k], a);
    }
    if (k == 1) for (int j = 0; j < 2; j++) { const float s = j ? 1.0f : -1.0f; stroke(g, cx + s * (r0 + 4), cy, cx + s * (r0 + 9), cy, h, col[k], a); }     /* a head: two more, level */
}

/* as long as a bolt can be seen it begins at the barrel's tip: the gun kicks, he runs, rides and turns meanwhile, and what is left in the air
 * where the tip was looks as if it came from nowhere. Its other end stays */
static const pc_shot* at_the_tip(const pc_shot* e, const pc_gfx_keep* m, int out, pc_shot* own)
{
    if (e->n || !out || !m->have_muzzle || !(pcg_apart(m->muzzle, e->a) < 400.0f)) return e;
    const float k = 1.0f - smooth(0.30f, 0.45f, e->age - e->start);          /* (its near end is long out by then) */
    if (!(k > 0.0f)) return e;
    *own = *e; for (int c = 0; c < 3; c++) own->a[c] += (m->muzzle[c] - e->a[c]) * k;
    return own;
}

/* the drum goes on with every shot (pc_gun_parts.h) */
static float drum_at(const pc_guns_state* st) { pc_gun_move m; memset(&m, 0, sizeof m); pc_gun_shot(st->weapon, st->shot_count, st->shot_age, &m); return m.drum; }

/* ---- one picture --------------------------------------------------------------------------------------------------------------------- */
static int view_ok(const pc_gfx_view* w)
{
    return pcg_fine(w->eye) && fabsf(pcg_dot(w->ahead, w->ahead) - 1.0f) < 0.02f && fabsf(pcg_dot(w->right, w->right) - 1.0f) < 0.02f && fabsf(pcg_dot(w->up, w->up) - 1.0f) < 0.02f &&
           w->tan[0] > 0.02f && w->tan[0] < 20.0f && w->tan[1] > 0.02f && w->tan[1] < 20.0f && w->px >= 64.0f && w->px < 20000.0f;
}
static int shot_ok(const pc_shot* e)
{
    return e->kind > PC_SHOT_NONE && e->kind <= PC_SHOT_BEAM && pcg_fine(e->a) && pcg_fine(e->b) && pcg_fine(e->dir) && e->age >= 0.0f && e->age < 1.0e6f && e->life > 0.0f && e->life < 1.0e6f &&
           e->age < e->life && e->start >= 0.0f && e->start < 1.0e6f && e->speed >= 0.0f && e->speed < 1.0e7f &&
           e->power >= 0.0f && e->power < 100.0f && e->size >= 0.0f && e->size < 1.0e6f;
}
/* shoulder, elbow, hand, muzzle in the world */
static void arm_of(const pc_guns_state* st, const pc_gfx_keep* m, float j[4][3])
{
    memcpy(j[3], m->muzzle, 12);
    if (m->have_arm) { memcpy(j[0], m->arm[0], 12); memcpy(j[1], m->arm[1], 12); memcpy(j[2], m->arm[2], 12); return; }
    /* nobody says: the hand behind the muzzle, the shoulder on that side of him, the elbow a little under the line */
    const float yaw = st->cole_yaw * 0.0174533f, left[3] = { -sinf(yaw), cosf(yaw), 0 };
    float d[3]; pcg_sub(d, m->muzzle, st->cole);
    const float side = pcg_dot(d, left) >= 0.0f ? 17.0f : -17.0f;
    for (int k = 0; k < 3; k++) { j[2][k] = m->muzzle[k] - m->muzzle_dir[k] * 21.0f - (k == 2 ? 4.0f : 0); j[0][k] = st->cole[k] + left[k] * side + (k == 2 ? 143.0f : 0); }
    for (int k = 0; k < 3; k++) j[1][k] = 0.52f * j[0][k] + 0.48f * j[2][k] + left[k] * side * 0.3f - (k == 2 ? 7.0f : 0);
}
void pc_guns_fx_make(const pc_gfx_view* view, const pc_guns_state* st, const pc_shot* shot, int n, pc_gfx_keep* m, pc_gfx_scene* s)
{
    s->nv = s->ni = s->tick_i = s->tick_n = s->n_mark = s->n_light = s->lost = 0; s->time = 0;
    if (!view_ok(view) || !(st->time >= 0.0) || !(st->time < 1.0e9)) return;
    pen P, *g = &P; memset(g, 0, sizeof *g);
    g->s = s; g->w = view; g->now = st->time; g->own = m->own; g->room = pcg_clamp(pcg_apart(st->reticle, view->eye) / 900.0f, 0.08f, 0.55f); if (!(g->room > 0)) g->room = 0.3f; g->cm = 0.5f * view->px / view->tan[1];
    { const float down[3] = { 0, 0, -1 }; see_dir(g, down, g->down); }
    g->scoped = st->zoom > 1.25f && st->zoom < 100.0f; g->nearer = g->scoped ? st->zoom : 1.0f;
    s->time = (float)fmod(st->time, 64.0);
    if (st->time < m->last - 0.5) { m->n_mark = m->n_hit = 0; memset(m->mark, 0, sizeof m->mark); memset(m->hit, 0, sizeof m->hit); m->dry_seen = 0; }       /* another game: the clock went back */
    m->last = st->time;

    const int out = st->out && st->weapon > 0 && st->weapon < PC_GUN_COUNT;
    const look* L = look_of(st->bullet);
    const gun_look* G = gun_of(st->weapon);

    /* the newest flash sits on the gun, wherever the gun is by now */
    int newest = -1;
    for (int i = 0; i < n; i++) if (shot_ok(&shot[i]) && shot[i].kind == PC_SHOT_FLASH && (newest < 0 || shot[i].age <= shot[newest].age)) newest = i;
    if (newest >= 0 && m->flash.id != shot[newest].id) {
        const double born = st->time - (double)shot[newest].age, since = born - m->flash.born;
        m->flash.alone = m->flash.id && since >= 0 && since < 10.0 ? smooth(0.22f, 0.60f, (float)since) : 1.0f; m->flash.born = born;
        m->flash.id = shot[newest].id; memcpy(m->flash.cole, st->cole, 12); m->flash.have = 1; }

    const float close = g->scoped ? 0.5f * CLOSE_PX : g->own ? CLOSE_PX : 2.7f * CLOSE_PX;
    int waits = -1;                     /* the youngest charge without a fence */
    for (int i = 0; i < n; i++) if (shot[i].kind == PC_SHOT_FENCE && shot_ok(&shot[i])) fence(g, &shot[i]);      /* (what is dangerous first, then the newest: if there is ever too much, the oldest is left out) */
    for (int i = n - 1; i >= 0; i--) {
        const pc_shot* e = &shot[i];
        if (!shot_ok(e)) continue;
        g->most = 0.0f;
        switch (e->kind) {
        case PC_SHOT_TRACER: { pc_shot own; tracer(g, at_the_tip(e, m, out, &own)); break; }
        case PC_SHOT_ZAPPED: g->most = close; if (e->weapon == PC_GUN_COLERAY) dragged(g, e); else zapped(g, e); break;
        case PC_SHOT_CHAIN: g->most = close; chain(g, e); break;
        case PC_SHOT_BEAM: { pc_shot own; beam(g, at_the_tip(e, m, out, &own)); break; }
        case PC_SHOT_BALL: g->most = close; ball_(g, e); break;
        case PC_SHOT_MINE: {
            int tied = 0;
            for (int k = 0; k < n && !tied; k++) tied = shot[k].kind == PC_SHOT_FENCE && (pcg_apart(shot[k].a, e->a) < 2.0f || pcg_apart(shot[k].b, e->a) < 2.0f);
            if (!tied && (waits < 0 || e->id > shot[waits].id)) waits = i;
            break; }
        case PC_SHOT_FLASH: {
            if (!out) break;            /* (put away in that very moment: no flash in the air) */
            float at[3], dir[3]; memcpy(at, e->a, 12); memcpy(dir, e->dir, 12);
            const float x[3] = { 1, 0, 0 };
            if (i == newest && m->have_muzzle && pcg_apart(m->muzzle, e->a) < 250.0f) { memcpy(at, m->muzzle, 12); memcpy(dir, m->muzzle_dir, 12); }
            else if (i == newest) for (int k = 0; k < 3; k++) at[k] += pcg_clamp(st->cole[k] - m->flash.cole[k], -200, 200);
            pcg_unit(dir, x);
            const int v0 = s->nv, m0 = s->n_mark; const int in_hand = m->own && i == newest;
            flash(g, e, at, dir, gun_of(e->weapon)->flash * (e->weapon == PC_GUN_M16HZ ? 1.0f + 0.8f * pcg_clamp(e->power, 0, 1) : 1.0f) * (g->scoped ? 0.22f : in_hand ? 0.42f : 1.0f), e->power > 0.3f ? 1.0f : i == newest ? m->flash.alone : 0.0f);
            if (in_hand) scene_nearer(s, v0, m0, m->close);
            break; }
        case PC_SHOT_HIT: {
            const float late = hit_late(m, e, shot, n, st->time), t = e->age - late;
            if (t < 0) break;
            impact(g, e, t);
            if (!(e->what & PC_HIT_ENEMY)) keep_mark(m, e, e->a, look_of(e->bullet)->hit * gun_of(e->weapon)->hit, st->time - (double)t);
            break; }
        case PC_SHOT_BURST: {
            g->most = close; burst(g, e);
            float at[3]; pcg_mad(at, e->a, e->dir, -30.0f);          /* (it stood that far off the wall) */
            keep_mark(m, e, at, 4.2f, st->time - (double)e->age);
            break; }
        }
    }
    g->most = 0.0f;
    for (int i = 0; i < n; i++) if (shot[i].kind == PC_SHOT_MINE && shot_ok(&shot[i])) mine(g, &shot[i], i == waits);
    for (uint32_t k = 0; k < KEEP_MARKS; k++) if (m->mark[k].id && m->mark[k].size > 0.0f && g_pc_gfx_wet && g_pc_gfx_wet(m->mark[k].at)) m->mark[k].size = 0.0f;      /* no soot on water */
        else if (m->mark[k].id && m->mark[k].size > 0.0f) scorch(g, m->mark[k].at, m->mark[k].n, m->mark[k].size, (float)(st->time - m->mark[k].born), m->mark[k].bullet, m->mark[k].id);

    const int v0 = s->nv, m0 = s->n_mark;
    if (out && m->have_muzzle && !g->scoped) {
        float j[4][3]; arm_of(st, m, j);
        const float t = st->shot_age;
        const uint32_t seed = mix(st->shot_count + 99u);
        /* the next shot of a held trigger draws its power in; the shot itself lets it all go down the arm; a gun that charges hums with it */
        float i = 0, front = 1;
        if (t >= 0 && t < 0.16f) { i = 1.25f * expf(-t / 0.055f); front = pcg_clamp(0.55f + t / 0.05f, 0, 1); }
        if (st->aiming && t > 0.07f && t < 0.32f && st->refire > 0.35f && st->refire < 0.999f) { const float x = (st->refire - 0.35f) / 0.65f; if (x > i) { i = 0.75f * x; front = x; } }
        if (st->charge > 0.02f) { const float x = pcg_clamp(st->charge, 0, 1); if (0.35f + 0.9f * x > i) { i = 0.35f + 0.9f * x; front = 1; } }
        if (!m->own) arm(g, j, L, front, i * G->arm, seed);    /* (over his own hands the current is another: pc_fp_sparks.inc) */
        fuses(g, G, m->muzzle, m->muzzle_dir, m->set ? m->over : 0, m->set ? m->turned : st->shot_count ? drum_at(st) : 0.0f, st, L->tint);
        if (st->weapon != PC_GUN_SHORT_FUSE) lamps(g, m->muzzle, m->muzzle_dir, m->set ? m->over : 0, st, L);
        if (st->charge > 0.02f) {        /* (from his own eyes the muzzle is right under what he aims at: a small ball, or it hides who is there) */
            float p[3]; see(g, m->muzzle, p); const float x = pcg_clamp(st->charge, 0, 1), k = m->own ? 0.36f : 1.0f;
            glow(g, p, (12.0f + 34.0f * x) * k, L->tint, (0.6f + 2.0f * x) * (m->own ? 0.7f : 1.0f), 2.0f, 2.0f); crackle(g, seed, p, (float[3]){ 0, 0, -1 }, 2 + (int)(4 * x), (16.0f + 26.0f * x) * k, 1.0f, 0.7f, 1.0f + 1.4f * x, L->edge, g->now, 24.0f); }
        /* held still it is not dead: now and then an arc creeps over the gun */
        if (i < 0.05f && st->out_time > 0.25f && !m->own) {
            const double x = st->time * (st->aiming ? 2.4 : 1.1); const uint32_t k = (uint32_t)(int64_t)floor(x); const float f = (float)(x - floor(x));
            if (h01(k, 1) < 0.62f && f < 0.30f) {
                float p[3], q[3], o[3]; const float c = h01(k, 2);
                pcg_lerp(o, j[2], j[3], 0.2f + 0.5f * c); see(g, o, p); pcg_lerp(o, j[2], j[3], 0.7f + 0.3f * c); see(g, o, q);
                float up[3]; for (int a = 0; a < 3; a++) { up[a] = -g->down[a]; p[a] += up[a] * 4.0f; q[a] += up[a] * 3.0f; }
                uint32_t h; const float b = beat(st->time, 26.0f, 0.5f, &h);
                const zap z = { .seed = mix(k * 31u + h), .amp = 3.2f, .lam = 14.0f, .core = 0.45f, .halo = 3.0f, .hold_a = 1, .hold_b = 1, .i = 1.5f * b * (1.0f - f / 0.30f), .solid = 0.3f, .least = 1.5f };
                strike(g, &z, p, q, 0, 1.0e6f, 0, L->tint);
                glow(g, q, 9.0f, L->tint, 0.7f * (1.0f - f / 0.30f), 2.0f, 1.5f);
            }
        }
    }
    if (!m->dry_seen) { m->dry_seen = 1; m->dry = st->dry_count; m->dry_at = -1.0; }
    if (m->dry != st->dry_count) { m->dry = st->dry_count; m->dry_at = st->time; }
    if (m->dry_at >= 0 && m->have_muzzle) dry(g, m->muzzle, m->muzzle_dir, (float)(st->time - m->dry_at), m->dry * 977u + 3u);
    if (m->own) scene_nearer(s, v0, m0, m->close);

    s->tick_i = s->ni;
    if (out && st->zoom > 1.01f && st->zoom < 100.0f) scope(g, st);
    tick(g, st, shot, n);
    s->tick_n = s->ni - s->tick_i;
}

/* ---- the draw thread's side: the last frames of the game, and which of them the picture shows ----------------------------------------- */
#define PAST 5
static struct { pc_guns_state s; pc_shot shot[PC_SHOTS_MAX]; int n; } s_past[PAST];
static uint32_t s_past_n;
static struct { float pos[3], dir[3]; uint32_t frame; } s_mz[8]; static uint32_t s_mz_n;
static struct { volatile uint32_t seq; float j[3][3]; uint32_t frame; } s_arm[4]; static volatile uint32_t s_arm_n;
static uint32_t s_lag;              /* how many frames the picture was behind when it could be told */
static union { pc_gfx_keep k; } s_keep;

void pc_guns_fx_set_arm(const float shoulder[3], const float elbow[3], const float hand[3], uint32_t frame)
{
    if (!shoulder || !elbow || !hand || !pcg_fine(shoulder) || !pcg_fine(elbow) || !pcg_fine(hand)) return;
    const uint32_t k = __atomic_fetch_add(&s_arm_n, 1u, __ATOMIC_ACQ_REL) & 3u;
    uint32_t q = __atomic_load_n(&s_arm[k].seq, __ATOMIC_RELAXED);
    if ((q & 1u) || !__atomic_compare_exchange_n(&s_arm[k].seq, &q, q + 1u, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return;
    memcpy(s_arm[k].j[0], shoulder, 12); memcpy(s_arm[k].j[1], elbow, 12); memcpy(s_arm[k].j[2], hand, 12); s_arm[k].frame = frame;
    __atomic_store_n(&s_arm[k].seq, q + 2u, __ATOMIC_RELEASE);
}
static int arm_at(uint32_t frame, float j[3][3]);
static volatile int s_own_now;      /* the last picture was from his own eyes, with the gun in his hand */
/* The game keeps a bright ball and a blue light at his hand while he aims, ready for its own bolt. With a gun in that hand it hides the grip and
 * paints the wall beside him white. So with a gun out only a part of it is drawn; nothing of the game's own data is changed.
 * PS3_PC_GUNS_GLOW = how much of it is left, in hundredths (30, a long gun 9; 100 = as the game has it) */
float pc_guns_fx_hand(float hand[3])
{
    static int set = -2;
    if (set == -2) { const char* e = getenv("PS3_PC_GUNS_GLOW"); int v = e && *e ? atoi(e) : -1; set = v > 100 ? 100 : v; }
    if (set >= 100 || !pc_guns_on()) return 1.0f;
    pc_guns_state st;
    if (!pc_guns_read(&st) || !st.out || st.weapon <= 0) return 1.0f;
    /* (a long gun has both hands and his face at it, each with that light on it: white between the shots) */
    const int left = set >= 0 ? set : st.weapon == PC_GUN_M16HZ || st.weapon == PC_GUN_BOLTACTION ? 9 : 30;
    float j[3][3], d[3]; uint32_t f;
    if (arm_at(st.frame, j)) memcpy(hand, j[2], 12);
    else if (pc_guns_muzzle(hand, d, &f)) pcg_mad(hand, hand, d, -21.0f);
    else return 1.0f;
    if (!pcg_fine(hand)) return 1.0f;
    return (1.0f - (1.0f - 0.01f * (float)left) * smooth(0.0f, 0.2f, st.out_time)) * (s_own_now ? 0.2f : 1.0f);      /* (from his own eyes it is all there is to see) */
}
/* is this place on him: at the gun hand, or anywhere about his body (the game has the same light at his other hand) */
int pc_guns_fx_on_him(const float p[3], const float hand[3])
{
    if (pcg_apart(p, hand) < 100.0f) return 1;
    pc_guns_state st;
    if (!pc_guns_read(&st)) return 0;
    const float x = p[0] - st.cole[0], y = p[1] - st.cole[1], z = p[2] - st.cole[2];
    return x * x + y * y < 130.0f * 130.0f && z > -40.0f && z < 240.0f;
}
static int arm_at(uint32_t frame, float j[3][3])
{
    int best = -1; uint32_t off = 6;
    for (int k = 0; k < 4; k++) {
        const uint32_t q = __atomic_load_n(&s_arm[k].seq, __ATOMIC_ACQUIRE);
        if (!q || (q & 1u)) continue;
        const uint32_t f = s_arm[k].frame, d = f > frame ? f - frame : frame - f;
        if (d >= off) continue;
        float t[3][3]; memcpy(t, s_arm[k].j, sizeof t);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        if (__atomic_load_n(&s_arm[k].seq, __ATOMIC_RELAXED) != q) continue;
        memcpy(j, t, sizeof t); best = k; off = d;
    }
    return best >= 0;
}
#include "pc_fp_sparks.inc"
/* the same when there is a tick already: its indexes go behind the new ones again */
static void fp_sparks_under(const pc_gfx_view* view, const pc_fp_sparks* sp, pc_gfx_scene* s)
{
    static uint16_t tick[512];
    const int n = s->tick_n, at = s->tick_i;
    if (n > 512 || n <= 0) return;
    memcpy(tick, s->ix + at, (size_t)n * sizeof *tick);
    s->ni = at; fp_sparks(view, sp, s);
    if (s->ni + n > PC_GFX_IDX) s->ni = PC_GFX_IDX - n;
    memcpy(s->ix + s->ni, tick, (size_t)n * sizeof *tick); s->tick_i = s->ni; s->ni += n;
}
static pc_fp_sparks s_hands; static int s_hands_on;
static pc_gfx_view s_drawn_view; static int s_drawn_on;
int pc_gfx_drawn_of(const uint32_t rows[4][4], const float org[3], pc_gfx_view* o)
{
    float m[4][4]; memcpy(m, rows, sizeof m);
    {   /* the game sends it column by column: the place ahead is then in the fourth numbers */
        const float c = m[0][3] * m[0][3] + m[1][3] * m[1][3] + m[2][3] * m[2][3], r = m[3][0] * m[3][0] + m[3][1] * m[3][1] + m[3][2] * m[3][2];
        if (c > 0.96f && c < 1.04f && !(r > 0.96f && r < 1.04f && fabsf(m[2][3]) > 2.0f)) for (int i = 0; i < 4; i++) for (int j = 0; j < i; j++) { const float t = m[i][j]; m[i][j] = m[j][i]; m[j][i] = t; }
    }
    if (!pcg_fine(m[0]) || !pcg_fine(m[1]) || !pcg_fine(m[3]) || !pcg_fine(org)) return 0;
    const float at[3] = { m[0][3], m[1][3], m[3][3] }; if (!pcg_fine(at)) return 0;
    const float x = pcg_len(m[0]), y = pcg_len(m[1]), w = pcg_len(m[3]);
    if (!(x > 0.05f && x < 50.0f && y > 0.05f && y < 50.0f && w > 0.98f && w < 1.02f)) return 0;
    for (int k = 0; k < 3; k++) { o->right[k] = m[0][k] / x; o->up[k] = m[1][k] / y; o->ahead[k] = m[3][k] / w; }
    if (fabsf(pcg_dot(o->right, o->up)) > 0.01f || fabsf(pcg_dot(o->right, o->ahead)) > 0.01f || fabsf(pcg_dot(o->up, o->ahead)) > 0.01f) return 0;
    for (int k = 0; k < 3; k++) o->eye[k] = org[k] - o->right[k] * at[0] / x - o->up[k] * at[1] / y - o->ahead[k] * at[2] / w;
    o->tan[0] = 1.0f / x; o->tan[1] = 1.0f / y; o->px = 0;
    return pcg_fine(o->eye);
}
void pc_gfx_drawn_at(const pc_gfx_view* v) { s_drawn_view = *v; s_drawn_on = 1; }
void pc_gfx_drawn_none(void) { s_drawn_on = 0; }
int pc_gfx_drawn_is(pc_gfx_view* c)
{
    const pc_gfx_view* const d = &s_drawn_view;
    if (!s_drawn_on || !(pcg_dot(d->ahead, c->ahead) > 0.94f) || !(pcg_dot(d->right, c->right) > 0.94f) || !(pcg_apart(d->eye, c->eye) < 80.0f)) return 0;
    if (fabsf(d->tan[0] / c->tan[0] - 1.0f) > 0.05f || fabsf(d->tan[1] / c->tan[1] - 1.0f) > 0.05f) return 0;
    static int on = -1; if (on < 0) { const char* e = getenv("PS3_PC_GUNS_LOG"), *f = getenv("PS3_PC_FP_LOG"); on = (e && atoi(e)) || (f && atoi(f)); }
    if (on) {
        static uint32_t n, big; static float most[2]; const float a = pcg_apart(d->eye, c->eye), t = acosf(pcg_clamp(pcg_dot(d->ahead, c->ahead), -1, 1)) * 57.29578f;
        if (a > most[0]) most[0] = a;
        if (t > most[1]) most[1] = t;
        big += a > 0.3f;
        if (++n % 300u == 0) { fprintf(stderr, "[guns] the drawn view beside the game's camera, 300 pictures: %u with its eye more than 3 mm off, %.2f cm and %.2f degrees at most\n", big, (double)most[0], (double)most[1]); big = 0; memset(most, 0, sizeof most); }
    }
    memcpy(c->eye, d->eye, 12); memcpy(c->ahead, d->ahead, 12); memcpy(c->right, d->right, 12); memcpy(c->up, d->up, 12);
    return 1;
}
static double s_stood_since; static int s_stands;        /* when (wall clock) the game last gave a new frame; it has not for a moment: a pause, a loading picture, the title */
static int guns_take(double wall)
{
    if (pc_guns_fx_test_on()) return 1;
    if (!pc_guns_on()) return 0;
    const uint32_t at = s_past_n % PAST;
    if (!pc_guns_read(&s_past[at].s)) return 0;
    const int none = !s_past[at].s.weapon;                /* also when Cole's update no longer comes (a film): the last frame is still the newest then */
    const pc_guns_state* const was = s_past_n ? &s_past[(s_past_n - 1u) % PAST].s : 0;
    if (!was || was->frame != s_past[at].s.frame) {
        uint32_t f = 0;
        s_past[at].n = pc_guns_shots_read(s_past[at].shot, PC_SHOTS_MAX, &f);
        if (f != s_past[at].s.frame) { pc_guns_state t; if (pc_guns_read(&t) && t.frame == f) s_past[at].s = t; }     /* (a new one came in between) */
        s_past_n++;
        s_stood_since = wall;
    }
    s_stands = wall - s_stood_since > 0.25;
    float p[3], d[3]; uint32_t f;
    if (pc_guns_muzzle(p, d, &f) && (!s_mz_n || s_mz[(s_mz_n - 1u) & 7u].frame != f)) { const uint32_t k = s_mz_n++ & 7u; memcpy(s_mz[k].pos, p, 12); memcpy(s_mz[k].dir, d, 12); s_mz[k].frame = f; }
    const pc_guns_state* const s = &s_past[(s_past_n - 1u) % PAST].s;
    if (none || !s->weapon) {           /* the guns are off: whatever stood there is gone with them, also out of the older frames */
        if (s_past_n > 1u) { s_past_n = 0; memset(s_past, 0, sizeof s_past); memset(&s_keep, 0, sizeof s_keep); s_past[0].s.frame = 0; }
        return 0;
    }
    if (s->out) return 1;               /* else only what is still in the world: with the gun away and nothing left there is nothing to do */
    for (uint32_t k = 0; k < PAST && k < s_past_n; k++) if (s_past[k].n) return 1;
    for (uint32_t k = 0; k < KEEP_MARKS; k++) if (s_keep.k.mark[k].id && s->time - s_keep.k.mark[k].born < SCORCH) return 1;
    return 0;
}
/* PS3_PC_GUNS_LOG: how far from the drawn gun its light would be by the old ways, and how far the picture's eye is from the pose's */
static void beside(const pc_gfx_keep* m, const pc_gfx_view* view, const float p[3], const pc_guns_state* st)
{
    static int on = -1; if (on < 0) { const char* e = getenv("PS3_PC_GUNS_LOG"); on = e && atoi(e); }
    if (!on) return;
    static uint32_t n; static float most[4]; static double sum[2];
    if (m->own) {
        float q[3], d[3], w[3]; const pc_fp_sparks* h = &s_hands;
        for (int k = 0; k < 3; k++) { d[k] = h->close * (h->ax[0][k] * h->muzzle[0] + h->ax[1][k] * h->muzzle[1] + h->ax[2][k] * h->muzzle[2]); q[k] = h->eye[k] + g_pc_fp_moved[k] + d[k]; w[k] = view->eye[k] + h->close * (view->right[k] * h->muzzle[0] + view->up[k] * h->muzzle[1] + view->ahead[k] * h->muzzle[2]); }
        const float a = pcg_apart(q, p) / h->close, b = pcg_apart(w, p) / h->close, c = pcg_apart(h->eye, view->eye), t = acosf(pcg_clamp(pcg_dot(h->ax[2], view->ahead), -1, 1)) * 57.29578f;
        if (a > most[0]) most[0] = a;
        if (b > most[1]) most[1] = b;
        if (c > most[2]) most[2] = c;
        if (t > most[3]) most[3] = t;
        sum[0] += a; sum[1] += b;
    } else { const float a = m->have_muzzle ? pcg_apart(m->muzzle, p) : 0.0f; if (a > most[0]) most[0] = a; if (st->speed > most[1]) most[1] = st->speed; sum[0] += a; }
    if (++n % 120u) return;
    if (m->own) fprintf(stderr, "[guns] light beside the drawn gun, 120 pictures, cm: from the pose %.2f (most %.2f), on the view %.2f (most %.2f) | the eye off by %.2f cm, %.2f degrees at most, moved %.2f\n", sum[0] / 120, (double)most[0], sum[1] / 120, (double)most[1], (double)most[2], (double)most[3], (double)pcg_len(g_pc_fp_moved));
    else fprintf(stderr, "[guns] light beside the drawn gun, 120 pictures, cm: by the pose's own word %.2f (most %.2f), he went %.0f cm/s\n", sum[0] / 120, (double)most[0], (double)most[1]);
    memset(most, 0, sizeof most); memset(sum, 0, sizeof sum);
}
static void guns_build(const pc_gfx_view* view, pc_gfx_scene* s)
{
    pc_gfx_keep* const m = &s_keep.k;
    if (pc_guns_fx_test_on()) {
        static pc_guns_fx_play t;
        pc_guns_fx_test_play(view, -1.0, 0, &t);
        pc_guns_fx_test_keep(m, &t);
        pc_guns_fx_make(view, &t.st, t.shot, t.n, m, s);
        return;
    }
    s->nv = s->ni = s->tick_i = s->tick_n = s->n_mark = s->n_light = 0;
    if (!s_past_n) return;
    /* the frame with this picture's camera; when it stands still they all have it: as far behind as last time */
    const uint32_t have = s_past_n < PAST ? s_past_n : PAST;
    uint32_t best = s_lag < have ? s_lag : have - 1u, close = best; float lo = 1.0e9f, hi = -1.0f;
    for (uint32_t k = 0; k < have; k++) {
        const pc_guns_state* c = &s_past[(s_past_n - 1u - k) % PAST].s;
        const float d = pcg_apart(c->cam_eye, view->eye) + 300.0f * pcg_apart(c->cam_ahead, view->ahead);
        if (!(c->cam_tan[0] > 0.0f) || !(d < 1.0e6f)) continue;
        if (d < lo - 1.0e-3f) { lo = d; close = k; }
        if (d > hi) hi = d;
    }
    if (hi - lo > 0.5f && lo < 150.0f) best = s_lag = close;      /* (none of them is near: the camera has just jumped, into the scope for one. Then as far behind as last time) */
    const uint32_t at = (s_past_n - 1u - best) % PAST;
    const pc_guns_state* const st = &s_past[at].s;
    if (s_stands && pcg_apart(st->cam_eye, view->eye) > 1500.0f) return;       /* the game's clock stands and this is another place: the title, a loading picture. (In a pause the lightning stands still with the rest) */
    m->have_muzzle = 0;
    { uint32_t near_ = 9;
      for (uint32_t k = 0; k < 8 && k < s_mz_n; k++) { const uint32_t f = s_mz[k].frame, d = f > st->frame ? f - st->frame : st->frame - f; if (d < near_) { near_ = d; memcpy(m->muzzle, s_mz[k].pos, 12); memcpy(m->muzzle_dir, s_mz[k].dir, 12); m->have_muzzle = 1; } } }
    m->have_arm = arm_at(st->frame, m->arm);
    m->own = s_hands_on && s_hands.gun; m->set = 0;
    /* where this picture has drawn the gun and his arm. What the pose has said (above) is of a moment before or after: at a run that is a hand's breadth beside them */
    pc_gun_drawn dr; const int drawn = pc_gun_model_drawn(&dr) && dr.gun && pc_gun_model_grip(dr.gun); const pc_gun_grip* const gr = drawn ? pc_gun_model_grip(dr.gun) : NULL;
    if (drawn) {
        float p[3], d[3], o[3]; const float x1[3] = { 1, 0, 0 }, z1[3] = { 0, 0, 1 };
        for (int k = 0; k < 3; k++) { const float* r = dr.at + 4 * k; p[k] = r[0] * gr->muzzle[0] + r[1] * gr->muzzle[1] + r[2] * gr->muzzle[2] + r[3]; d[k] = r[0]; o[k] = r[2]; }
        pcg_unit(d, x1); pcg_unit(o, z1);
        const float close = m->own && s_hands.close > 0.05f && s_hands.close < 1.0f ? s_hands.close : 1.0f;
        if (pcg_fine(p) && pcg_fine(d) && pcg_fine(o) && pcg_apart(p, view->eye) < 1.0e5f) {
            beside(m, view, p, st);
            for (int k = 0; k < 3; k++) { m->muzzle[k] = view->eye[k] + (p[k] - view->eye[k]) / close; m->muzzle_dir[k] = d[k]; m->over[k] = o[k]; }
            m->have_muzzle = m->set = 1; m->turned = dr.turned; m->close = close;
            if (m->own) m->have_arm = 0; else if (dr.arm) { memcpy(m->arm, dr.joint, sizeof m->arm); m->have_arm = 1; }
        }
    } else if (m->own) {
        const pc_fp_sparks* const h = &s_hands;
        for (int k = 0; k < 3; k++) {
            m->muzzle[k] = view->eye[k] + view->right[k] * h->muzzle[0] + view->up[k] * h->muzzle[1] + view->ahead[k] * h->muzzle[2];
            m->muzzle_dir[k] = view->right[k] * h->way[0] + view->up[k] * h->way[1] + view->ahead[k] * h->way[2]; m->over[k] = view->right[k] * h->over[0] + view->up[k] * h->over[1] + view->ahead[k] * h->over[2];
        }
        if (pcg_fine(m->muzzle) && pcg_fine(m->muzzle_dir) && pcg_fine(m->over) && isfinite(h->turned) && h->close > 0.05f) { m->have_muzzle = m->set = 1; m->have_arm = 0; m->turned = h->turned; m->close = h->close; } else m->own = 0;
    }
    s_own_now = m->own;
    /* from his own eyes: the shooting has it out already and it is not in his hand yet (he climbs, he has just struck): there is nothing that could shine */
    const int bare = g_pc_fp_body && !drawn && !m->own;
    if (bare) m->have_muzzle = m->have_arm = 0;
    if (!m->have_muzzle && st->out && !bare) {        /* no pose yet: where the shooting lets its shots start */
        float d[3]; const float yaw = st->cole_yaw * 0.0174533f, f[3] = { cosf(yaw), sinf(yaw), 0 };
        const float sh[3] = { st->cole[0], st->cole[1], st->cole[2] + 140.0f };
        pcg_sub(d, st->reticle, sh); pcg_unit(d, f);
        for (int k = 0; k < 3; k++) { m->muzzle[k] = sh[k] + d[k] * 55.0f; m->muzzle_dir[k] = d[k]; }
        m->muzzle[0] += d[1] * 18.0f; m->muzzle[1] -= d[0] * 18.0f;
        m->have_muzzle = 1;
    }
    pc_guns_fx_make(view, st, s_past[at].shot, s_past[at].n, m, s);
    if (s_stands) { s->ni = s->tick_i; s->tick_n = 0; }     /* no tick over a menu */
}
int pc_guns_fx_take(double wall)
{
    s_hands_on = pc_fp_sparks_get(&s_hands, 0);
    return guns_take(wall) | s_hands_on;
}
volatile uint32_t g_pc_gfx_tint;
/* blue -> the tint: as bright as it was, as pale as it was */
static void tinted(float* c, const float t[3])
{
    const float top = c[2];
    if (!(top > 1.0e-4f) || !(c[0] < 0.7f * top) || !(c[1] < 0.95f * top)) return;
    const float pale = pcg_clamp((c[0] < c[1] ? c[0] : c[1]) / top, 0.0f, 1.0f);
    for (int k = 0; k < 3; k++) c[k] = top * (pale + (1.0f - pale) * t[k]);
}
static void tint_all(pc_gfx_scene* s)
{
    const uint32_t v = g_pc_gfx_tint;
    if (!v) return;
    const float t[3] = { (float)(v >> 16 & 255u) / 255.0f, (float)(v >> 8 & 255u) / 255.0f, (float)(v & 255u) / 255.0f };
    for (int i = 0; i < s->nv; i++) if (s->v[i].kind != (float)PC_GFX_FLAT) tinted(&s->v[i].r, t);
    for (int i = 0; i < s->n_mark; i++) tinted(s->mark[i].col, t);
    for (int i = 0; i < s->n_light; i++) tinted(s->light[i].col, t);
}
void pc_guns_fx_arcs(const pc_gfx_view* view, pc_gfx_scene* s, const float at[3], const float n[3], uint32_t seed, int count, int leaps, float reach, float i, double now)
{
    static const float blue[3] = { 0.42f, 0.68f, 1.30f };
    if (!view_ok(view) || !pcg_fine(at) || !pcg_fine(n) || !(i > 0.01f)) return;
    pen P, *g = &P; memset(g, 0, sizeof *g);
    g->s = s; g->w = view; g->now = now; g->nearer = 1.0f; g->room = 1.0f; g->cm = 0.5f * view->px / view->tan[1];
    { const float down[3] = { 0, 0, -1 }; see_dir(g, down, g->down); }
    float p[3], d[3]; see(g, at, p); see_dir(g, n, d);
    if (p[2] < NEAR_CM || p[2] > 9000.0f) return;
    const int v0 = s->nv;
    crackle(g, seed, p, d, count, reach, 0.0f, 0.55f, i, blue, now, 19.0f);
    crackle(g, seed + 977u, p, d, leaps, reach * 0.45f, 1.0f, 0.40f, i * 0.8f, blue, now, 27.0f);
    {   /* the place it comes from: small, and it trembles */
        uint32_t hit; const float b = beat(now, 23.0f, 0.3f, &hit); glow(g, p, reach * (0.16f + 0.10f * h01(seed, hit)), blue, i * 0.7f * b, 2.6f, 2.0f);
    }
    const uint32_t v = g_pc_gfx_tint;
    if (v) { const float t[3] = { (float)(v >> 16 & 255u) / 255.0f, (float)(v >> 8 & 255u) / 255.0f, (float)(v & 255u) / 255.0f }; for (int k = v0; k < s->nv; k++) tinted(&s->v[k].r, t); }
}
void pc_guns_fx_build(const pc_gfx_view* view, pc_gfx_scene* s)
{
    if (s_hands_on) s_hands_on = pc_fp_sparks_get(&s_hands, g_pc_fp_drawn);      /* (the pose is drawn by now) */
    guns_build(view, s);
    if (s_hands_on) {                                    /* before the reticle's tick, which has to stay the last */
        const int tick = s->tick_n;
        if (!tick) { fp_sparks(view, &s_hands, s); s->tick_i = s->ni; }
        else fp_sparks_under(view, &s_hands, s);
    }
    tint_all(s);
}
