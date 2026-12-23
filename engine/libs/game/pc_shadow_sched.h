/* pc_shadow_sched.h -- when a kept sun-shadow map may be used again, and when it has to be drawn (pc/gpu, track R2b;
 * pc/shadow2: never more than the game's own frame).
 *
 * Only numbers in, a decision out: no guest memory, no hooks, so tests/test_pc_shadow_sched.c runs it on its own.
 * pc_shadow.c feeds it once a frame for the middle and once for the far cascade.
 *
 * The rule over all of them: a frame of a cascade draws a part of what the game itself culled for that frame, and the
 * far cascade draws only on the frames on which inf2_shadowcache.c, the older cache, would have drawn it (psh_old).
 *
 * A cascade keeps two maps:
 *   S  the static one: the casters that do not move. Which ones it holds is known draw by draw (pc_shadow_filter.h);
 *   C  the complete one: what the receivers read last (S with that frame's other casters on it).
 * and a frame of it is one of:
 *   PSH_GAME    the game's own frame, nothing kept (the switch is off, the numbers are not usable, "every frame" is set)
 *   PSH_FULL    everything culled is drawn with this frame's matrix; becomes C. After a camera cut.
 *   PSH_STATIC  everything culled but what moves is drawn with this frame's matrix; becomes S. The receivers read C as
 *               it is, with the matrix C was drawn with.
 *   PSH_HOLD    of what was culled, only what S does not hold is drawn, with S's matrix; S is laid under it; becomes C.
 *   PSH_KEEP    nothing is culled or drawn; the receivers read C as it is (the far cascade, between two draws).
 *
 * A matrix here is the game's: a row vector times it. m[4 j + i] = how component i of the map's -1..1 box grows with
 * world axis j, m[12 + i] = the translation. Receiver bounds are in that box (lo / hi, x y z). */
#ifndef PC_SHADOW_SCHED_H
#define PC_SHADOW_SCHED_H
#include <math.h>
#include <stdint.h>
#include <string.h>

enum { PSH_GAME, PSH_FULL, PSH_STATIC, PSH_HOLD, PSH_KEEP, PSH_KINDS };
/* why a map was drawn (counters) */
enum { PSH_W_NONE, PSH_W_OFF, PSH_W_NEW, PSH_W_VIEW, PSH_W_SOON, PSH_W_AGE, PSH_W_CITY, PSH_W_SCALE, PSH_W_MOVED, PSH_W_COST, PSH_W_COUNT };

/* the sides of what the game culled for, as it made them (the outline of the view's slice seen from the sun):
 * inside when n . p >= d. n = 0: not known */
enum { PSH_SIDES = 8 };
typedef struct { int n; double p[PSH_SIDES][4]; } psh_hull;

typedef struct {
    double ms[16], mc[16];
    int ok_s, ok_c;             /* the map exists (as far as this side knows) */
    int fresh_c;                /* C was made the last time this cascade was drawn: only then may a STATIC frame show it */
    int age;                    /* frames since S was drawn */
    int since;                  /* frames since the last STATIC frame, whatever became of its map */
    int bad;                    /* an object S holds has moved or gone: S shows a shadow where nothing stands */
    uint32_t city;              /* what the city looked like when S was drawn */
    double pend;                /* how badly a refresh is wanted that the budget did not give (0 = not) */
    int have_prev; double prev_over;   /* the reach past S's edge at the last HOLD, for the look ahead */
    double spent, whole;        /* draws of things that stand still, made again on HOLD frames since S was drawn; of the
                                 * last frame: all draws of things that stand still */
    psh_hull hull_c; double lo_c[2], hi_c[2];   /* what C was culled for: world space; its bounds in C's own box */
} psh_map;

typedef struct {
    double m[16];               /* this frame's matrix, as the game fitted it */
    double lo[3], hi[3];        /* the receivers in it */
    psh_hull hull;              /* what the game culls for in this frame */
    uint32_t city;              /* the city's signature now */
    int age_max;                /* redrawn after at most this many frames; 1 = nothing kept: the middle map is the game's
                                 * own, the far one is drawn whole when it is drawn */
    double edge;                /* how far (in the box's units) the receivers may reach past the kept map's sides */
    double reach;               /* and past what C was culled for, on a frame that shows C once more */
    double other;               /* the other cascade's pend */
    int far_map;                /* 1 = the far cascade, which ... */
    int rest;                   /* ... is not drawn in this frame (psh_old_draws said no) */
    int gone;                   /* pc_shadow_still.h: something S holds has moved or gone since the last frame */
    int gap;                    /* at least this many frames between two STATIC frames: each shows C one draw longer */
} psh_in;

static inline int psh_finite(const double* v, int n) { for (int i = 0; i < n; i++) if (!isfinite(v[i])) return 0; return 1; }

/* the matrix is a parallel projection in the layout this file expects, not degenerate, in a sane range */
static inline int psh_matrix_ok(const double m[16])
{
    if (!psh_finite(m, 16)) return 0;
    if (fabs(m[3]) > 1e-6 || fabs(m[7]) > 1e-6 || fabs(m[11]) > 1e-6 || fabs(m[15] - 1.0) > 1e-5) return 0;
    for (int i = 0; i < 3; i++) {
        const double l2 = m[i] * m[i] + m[4 + i] * m[4 + i] + m[8 + i] * m[8 + i];
        if (!(l2 > 1e-16) || !(l2 < 1e4)) return 0;
    }
    return 1;
}
/* component i's growth per world unit */
static inline double psh_scale(const double m[16], int i) { return sqrt(m[i] * m[i] + m[4 + i] * m[4 + i] + m[8 + i] * m[8 + i]); }
/* the cosine between the two maps' light directions (their depth axes) */
static inline double psh_light_cos(const double a[16], const double b[16])
{
    const double la = psh_scale(a, 2), lb = psh_scale(b, 2);
    if (!(la > 0.0) || !(lb > 0.0)) return -1.0;
    return (a[2] * b[2] + a[6] * b[6] + a[10] * b[10]) / (la * lb);
}

/* the inverse of the linear part (rows j, columns i); 0 = none */
static inline int psh_inverse3(const double m[16], double r[9])
{
    const double a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], k = m[10];
    const double A = e * k - f * h, B = f * g - d * k, C = d * h - e * g, det = a * A + b * B + c * C;
    /* against the product of the axes' lengths: three light axes that are nearly one plane have no inverse worth using */
    if (!(fabs(det) > 1e-6 * psh_scale(m, 0) * psh_scale(m, 1) * psh_scale(m, 2))) return 0;
    const double t = 1.0 / det;
    r[0] = A * t; r[1] = (c * h - b * k) * t; r[2] = (b * f - c * e) * t;
    r[3] = B * t; r[4] = (a * k - c * g) * t; r[5] = (c * d - a * f) * t;
    r[6] = C * t; r[7] = (b * g - a * h) * t; r[8] = (a * e - b * d) * t;
    return psh_finite(r, 9);
}
/* the box lo..hi of matrix m, seen in matrix k: its bounds there. 0 = cannot say */
static inline int psh_reproject(const double m[16], const double lo[3], const double hi[3], const double k[16], double olo[3], double ohi[3])
{
    double inv[9];
    if (!psh_inverse3(m, inv)) return 0;
    for (int i = 0; i < 3; i++) {
        /* q in m's box -> world = (q - t) inv -> k's box: per component one sum of three intervals */
        double mn = k[12 + i], mx;
        double w[3];
        for (int a = 0; a < 3; a++) w[a] = inv[3 * a] * k[i] + inv[3 * a + 1] * k[4 + i] + inv[3 * a + 2] * k[8 + i];
        for (int a = 0; a < 3; a++) mn -= m[12 + a] * w[a];
        mx = mn;
        for (int a = 0; a < 3; a++) {
            const double p = lo[a] * w[a], q = hi[a] * w[a];
            mn += p < q ? p : q; mx += p < q ? q : p;
        }
        olo[i] = mn; ohi[i] = mx;
    }
    return psh_finite(olo, 3) && psh_finite(ohi, 3);
}
/* How far the receivers reach past the kept map k: <= 0 = inside (minus the room left at the tightest side). The
 * sides may be passed by `edge`; the depth range may not (a receiver past the far end would read as in shadow). */
static inline double psh_over(const psh_in* in, const double k[16])
{
    double lo[3], hi[3];
    if (!psh_reproject(in->m, in->lo, in->hi, k, lo, hi)) return 1e9;
    double o = -1e9;
    for (int i = 0; i < 2; i++) {
        const double a = -1.0 - in->edge - lo[i], b = hi[i] - 1.0 - in->edge;
        if (a > o) o = a;
        if (b > o) o = b;
    }
    /* the near end: 0 when this frame's own receivers start there, else -1 (which of the two the box uses) */
    const double zn = in->lo[2] < -1e-3 ? -1.0 : 0.0, eps = 2e-5;
    const double a = zn - eps - lo[2], b = hi[2] - 1.0 - eps;
    if (a > o) o = a;
    if (b > o) o = b;
    return o;
}
/* Map k can stand in for a map with matrix m at all: the same sun (within 1 degree) and about the same texel size */
static inline int psh_alike(const double m[16], const double k[16])
{
    if (!(psh_light_cos(m, k) > 0.99985)) return 0;
    for (int i = 0; i < 2; i++) {
        const double r = psh_scale(k, i) / psh_scale(m, i);
        if (!(r > 0.8 && r < 1.25)) return 0;
    }
    return 1;
}

/* A world-space side as a line over the box of the matrix whose inverse is `inv`: r[0] x + r[1] y >= r[2], r[0..1] of
 * length 1. 0 = it is no side (it looks along the light) */
static inline int psh_line(const double m[16], const double inv[9], const double p[4], double r[3])
{
    double w[3], d = p[3];
    for (int a = 0; a < 3; a++) { w[a] = inv[3 * a] * p[0] + inv[3 * a + 1] * p[1] + inv[3 * a + 2] * p[2]; d += m[12 + a] * w[a]; }
    const double l = sqrt(w[0] * w[0] + w[1] * w[1]);
    if (!(l > 1e-9) || !(fabs(w[2]) < 0.05 * l) || !isfinite(d)) return 0;
    r[0] = w[0] / l; r[1] = w[1] / l; r[2] = d / l;
    return 1;
}
/* What `now` encloses lies inside `then`, `tol` (in the box's units) past its sides allowed: 1 / 0, or -1 = cannot say */
static inline int psh_hull_in(const double m[16], const psh_hull* now, const psh_hull* then, double tol)
{
    double inv[9], a[PSH_SIDES][3], b[PSH_SIDES][3];
    int na = 0, nb = 0, corners = 0;
    if (now->n > PSH_SIDES || then->n > PSH_SIDES || !psh_inverse3(m, inv)) return -1;
    for (int i = 0; i < now->n; i++) na += psh_line(m, inv, now->p[i], a[na]);
    for (int i = 0; i < then->n; i++) nb += psh_line(m, inv, then->p[i], b[nb]);
    if (na < 3 || nb < 3) return -1;
    for (int i = 0; i < na; i++) for (int j = 0; j < i; j++) {
        const double det = a[i][0] * a[j][1] - a[i][1] * a[j][0];
        if (fabs(det) < 1e-6) continue;
        const double x = (a[i][2] * a[j][1] - a[i][1] * a[j][2]) / det, y = (a[i][0] * a[j][2] - a[i][2] * a[j][0]) / det;
        int in = 1;
        for (int k = 0; k < na && in; k++) in = a[k][0] * x + a[k][1] * y >= a[k][2] - 1e-6;
        if (!in) continue;
        corners++;
        for (int k = 0; k < nb; k++) if (!(b[k][0] * x + b[k][1] * y >= b[k][2] - tol)) return 0;
    }
    return corners >= 3 ? 1 : -1;
}
/* C has the casters of everything this frame's receivers can see (C was culled for its own frame's receivers only) */
static inline int psh_c_reaches(const psh_map* s, const psh_in* in)
{
    const int h = psh_hull_in(in->m, &in->hull, &s->hull_c, in->reach);
    if (h >= 0) return h;
    double lo[3], hi[3];
    if (!psh_reproject(in->m, in->lo, in->hi, s->mc, lo, hi)) return 0;
    for (int i = 0; i < 2; i++) if (!(lo[i] >= s->lo_c[i] - in->reach && hi[i] <= s->hi_c[i] + in->reach)) return 0;
    return 1;
}
static inline void psh_made_c(psh_map* s, const psh_in* in, const double m[16])
{
    double lo[3], hi[3];
    if (s->mc != m) memcpy(s->mc, m, sizeof s->mc);
    s->ok_c = s->fresh_c = 1;
    s->hull_c = in->hull;
    const int ok = psh_reproject(in->m, in->lo, in->hi, m, lo, hi);
    for (int i = 0; i < 2; i++) { s->lo_c[i] = ok ? lo[i] : 0.0; s->hi_c[i] = ok ? hi[i] : 0.0; }
}
/* S is of no use any more */
static inline void psh_drop_s(psh_map* s) { s->ok_s = 0; s->bad = 0; s->have_prev = 0; s->spent = 0.0; s->pend = 0.0; }

/* This frame's kind for one cascade; the state moves on with it. *budget: refreshes still free this frame. */
static inline int psh_decide(psh_map* s, const psh_in* in, int* budget, int* why)
{
    *why = PSH_W_NONE;
    if (!psh_matrix_ok(in->m) || !psh_finite(in->lo, 3) || !psh_finite(in->hi, 3) || !(in->edge >= 0.0) || (in->age_max <= 1 && !in->far_map)) {
        memset(s, 0, sizeof *s);
        *why = PSH_W_OFF;
        return PSH_GAME;
    }
    if (s->age < 1 << 20) s->age++;
    if (s->since < 1 << 20) s->since++;
    if (in->gone && s->ok_s) s->bad = 1;
    if (in->rest && s->ok_c) { s->pend = 0.0; return PSH_KEEP; }
    if (in->age_max <= 1) {
        psh_drop_s(s); psh_made_c(s, in, in->m);
        *why = PSH_W_OFF;
        return PSH_FULL;
    }
    const int c_serves = s->ok_c && s->fresh_c && s->since >= in->gap && psh_alike(in->m, s->mc) && psh_over(in, s->mc) <= 0.0 && psh_c_reaches(s, in);
    const double over = s->ok_s && psh_alike(in->m, s->ms) ? psh_over(in, s->ms) : 1e9;
    double want = 0.0;                              /* >= 1: a refresh is due */
    if (over > 0.0) { *why = s->ok_s ? PSH_W_VIEW : PSH_W_NEW; want = 100.0; }
    else if (s->bad) { *why = PSH_W_MOVED; want = 100.0; }
    else {
        const double step = s->have_prev ? over - s->prev_over : 0.0;
        const double left = step > 1e-9 ? -over / step : 1e9;       /* draws until the view leaves the map */
        const double rs = psh_scale(s->ms, 0) / psh_scale(in->m, 0);
        if (s->age >= in->age_max) { want = (double)s->age / in->age_max; *why = PSH_W_AGE; }
        if (s->whole > 0.0 && s->spent >= s->whole && want < 2.0) { want = 1.0 + fmin(s->spent / s->whole, 4.0); *why = PSH_W_COST; }
        if (s->city != in->city && want < 2.0) { want = 1.5 + (double)s->age / in->age_max; *why = PSH_W_CITY; }
        if ((!(rs > 0.98 && rs < 1.02) || psh_light_cos(in->m, s->ms) < 0.999999) && want < 2.0) { want = 2.0; *why = PSH_W_SCALE; }
        /* ahead of the edge while C still covers the view: one redraw instead of the two after it */
        if (left < 3.0) { want = 10.0 + (3.0 - left); *why = PSH_W_SOON; }
    }
    int kind;
    if (want >= 100.0) kind = c_serves ? PSH_STATIC : PSH_FULL;     /* now, whatever the budget says */
    else if (want >= 1.0 && *budget > 0 && c_serves && !(in->other > want)) kind = PSH_STATIC;
    else kind = PSH_HOLD;

    if (kind != PSH_HOLD) --*budget;
    else if (want < 1.0) *why = PSH_W_NONE;
    switch (kind) {
    case PSH_FULL:
        psh_drop_s(s); psh_made_c(s, in, in->m);
        break;
    case PSH_STATIC:
        psh_drop_s(s);
        memcpy(s->ms, in->m, sizeof s->ms);
        s->ok_s = 1; s->fresh_c = 0; s->age = 0; s->since = 0; s->city = in->city;
        break;
    default:
        psh_made_c(s, in, s->ms);
        s->pend = want; s->have_prev = 1; s->prev_over = over;
        break;
    }
    return kind;
}
/* what the frame drew, once it is known: `again` of things that stand still and that S lacks, `all` that stand still */
static inline void psh_drew(psh_map* s, int kind, double again, double all)
{
    if (kind == PSH_STATIC) { s->spent = 0.0; s->whole = all; }
    else if (kind == PSH_HOLD) { s->spent += again; s->whole = all; }
}
/* the cascade was not drawn for a frame, or the renderer lost a map */
static inline void psh_forget(psh_map* s, int s_too) { s->ok_c = 0; s->fresh_c = 0; s->have_prev = 0; if (s_too) psh_drop_s(s); }

/* ---- the older cache's rule (inf2_shadowcache.c): on which frames it draws the far cascade ----
 * a, b: the 64 bytes of a cascade's composed shadow matrix (view +0x8A50) as they lie in guest memory. How far the
 * matrix moves points round Cole between the two, in texels of a 1024 map: both storage orders are tried, the larger
 * wins (the guard against cuts and fast turns). */
static inline float psh_moved_texels(const uint8_t a[64], const uint8_t b[64], const float cole[3])
{
    float A[16], B[16];
    for (int i = 0; i < 16; i++) {
        const uint8_t* p = a + 4 * i; const uint8_t* q = b + 4 * i;
        const uint32_t u = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
        const uint32_t v = (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3];
        memcpy(&A[i], &u, 4); memcpy(&B[i], &v, 4);
    }
    static const float off[5][3] = { { 0, 0, 0 }, { 30000, 0, 0 }, { -30000, 0, 0 }, { 0, 0, 30000 }, { 0, 0, -30000 } };
    float worst = 0.f;
    for (int k = 0; k < 5; k++) {
        const float p[4] = { cole[0] + off[k][0], cole[1] + off[k][1], cole[2] + off[k][2], 1.f };
        for (int lay = 0; lay < 2; lay++) {
            float ua[4], ub[4];
            for (int r = 0; r < 4; r++) {
                ua[r] = ub[r] = 0.f;
                for (int c = 0; c < 4; c++) {
                    const int i = lay ? c * 4 + r : r * 4 + c;
                    ua[r] += A[i] * p[c]; ub[r] += B[i] * p[c];
                }
            }
            const float wa = fabsf(ua[3]) > 1e-6f ? ua[3] : 1.f, wb = fabsf(ub[3]) > 1e-6f ? ub[3] : 1.f;
            const float dx = ua[0] / wa - ub[0] / wb, dy = ua[1] / wa - ub[1] / wb;
            const float d = sqrtf(dx * dx + dy * dy) * 1024.f;
            if (d == d && d > worst) worst = d;
        }
    }
    return worst;
}
typedef struct { int ok, age; uint8_t saved[64]; } psh_old;
/* once a frame, with this frame's matrix: 1 = it would draw the far cascade now. period: PS3_PC_SHADOW_CACHE. */
static inline int psh_old_draws(psh_old* o, const uint8_t now[64], const float cole[3], int period, float texels)
{
    if (o->ok && o->age + 1 < period && !(psh_moved_texels(now, o->saved, cole) > texels)) { o->age++; return 0; }
    memcpy(o->saved, now, 64);
    o->ok = 1; o->age = 0;
    return 1;
}

/* The square of the smallest box (its diagonal, world units) that can be `texels` wide on a map of `res` texels;
 * 0 = leave nothing out */
static inline float psh_min_box2(const double m[16], double res, double texels)
{
    const double a = psh_scale(m, 0), b = psh_scale(m, 1), l = a > b ? a : b;
    if (!(l > 0.0) || !(res >= 64.0) || !(texels > 0.0)) return 0.0f;
    const double d = 2.0 / (l * res) * texels, q = d * d;
    return isfinite(q) && q < 1e12 ? (float)q : 0.0f;
}
#endif
