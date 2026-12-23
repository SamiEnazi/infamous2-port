/* test_pc_shadow_sched.c -- the kept shadow maps (libs/game/pc_shadow_sched.h, pc_shadow_filter.h, pc_shadow_still.h) in
 * a made-up city: a fit as the game's (a box as wide as the slice's longest diagonal, its middle on whole texels, the
 * outline of the slice as cull volume), five ways to move, the preset levels. Casters: buildings that stand, 25 objects
 * that move, some 400 that can and now and then do, more that come and go with the city round the camera; two shapes
 * each (near, far), and some hidden behind others for a while. The test plays the cull jobs and the draw engine and
 * checks, every frame, against the older cache (every caster culled for the frame; the far map every third frame):
 *   - never more draws than the older cache in the same frame, map by map
 *   - a map drawn in this frame shows every caster the game culled for it, where it stands now, and no moving thing
 *     anywhere else
 *   - a map shown once more (STATIC, KEEP) shows what was right when it was made, at most so many frames ago
 *   - the receivers lie inside the map they are read from, with the matrix that map was drawn with
 *   - at most the budget's refreshes a frame, the urgent ones aside
 * Prints the draws a frame. Exit 0 = all held. */
#include "../../game/pc_shadow_sched.h"
#include "../../game/pc_shadow_filter.h"
#include "../../game/pc_shadow_still.h"
#include <stdio.h>
#include <stdlib.h>

static int s_bad;
#define CHECK(c, ...) do { if (!(c)) { if (s_bad++ < 20) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)

typedef struct { double p[3], yaw, pitch, fov; } cam;
static const double kSun[3] = { 0.42, -0.35, -0.84 };           /* the way the light goes; z is up */

static void norm(double* v) { const double l = sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); for (int i = 0; i < 3; i++) v[i] /= l; }
static void crossp(const double* a, const double* b, double* r) { r[0] = a[1] * b[2] - a[2] * b[1]; r[1] = a[2] * b[0] - a[0] * b[2]; r[2] = a[0] * b[1] - a[1] * b[0]; }

/* the slice near..far of the camera -> the cascade's matrix (floats, as the game's), the receivers' bounds in it and the
 * outline of the slice seen from the sun, as planes */
static void fit(const cam* c, const double* sun, double n, double f, int res, double m[16], double lo[3], double hi[3], psh_hull* hull)
{
    const double cy = cos(c->yaw), sy = sin(c->yaw), cp = cos(c->pitch), sp = sin(c->pitch);
    const double fw[3] = { cy * cp, sy * cp, sp }, rt[3] = { sy, -cy, 0 }; double up[3];
    crossp(rt, fw, up);
    const double ty = tan(c->fov * 0.5), tx = ty * 16.0 / 9.0;
    double v[8][3], diag = 0;
    for (int i = 0; i < 8; i++) {
        const double d = i & 4 ? f : n, x = (i & 1 ? 1 : -1) * tx * d, y = (i & 2 ? 1 : -1) * ty * d;
        for (int a = 0; a < 3; a++) v[i][a] = c->p[a] + fw[a] * d + rt[a] * x + up[a] * y;
    }
    for (int i = 0; i < 8; i++) for (int j = 0; j < i; j++) {
        const double dx = v[i][0] - v[j][0], dy = v[i][1] - v[j][1], dz = v[i][2] - v[j][2], l = sqrt(dx * dx + dy * dy + dz * dz);
        if (l > diag) diag = l;
    }
    diag = (double)(float)diag;
    double az[3] = { sun[0], sun[1], sun[2] }, ax[3], ay[3]; const double wup[3] = { 0, 0, 1 };
    norm(az); crossp(wup, az, ax); norm(ax); crossp(az, ax, ay);
    const double* A[3] = { ax, ay, az };
    double b0[3] = { 1e30, 1e30, 1e30 }, b1[3] = { -1e30, -1e30, -1e30 }, w[8][2];
    for (int i = 0; i < 8; i++) for (int a = 0; a < 3; a++) {
        const double q = v[i][0] * A[a][0] + v[i][1] * A[a][1] + v[i][2] * A[a][2];
        if (a < 2) w[i][a] = q;
        if (q < b0[a]) b0[a] = q;
        if (q > b1[a]) b1[a] = q;
    }
    const double texel = diag / res;
    memset(m, 0, 16 * sizeof(double)); m[15] = 1;
    for (int a = 0; a < 3; a++) {
        double mid = 0.5 * (b0[a] + b1[a]);
        if (a < 2) mid = floor(mid / texel) * texel;
        const double k = a < 2 ? 2.0 / diag : 1.0 / diag, off = a < 2 ? 0.0 : 0.5;     /* depth 0..1 */
        for (int j = 0; j < 3; j++) m[4 * j + a] = (double)(float)(A[a][j] * k);
        m[12 + a] = (double)(float)(off - mid * k);
        lo[a] = b0[a] * k + m[12 + a]; hi[a] = b1[a] * k + m[12 + a];
    }
    if (!hull) return;
    hull->n = 0;
    for (int i = 0; i < 8; i++) for (int j = 0; j < 8; j++) {           /* the pairs with all others on one side */
        const double ex = w[j][0] - w[i][0], ey = w[j][1] - w[i][1], l = sqrt(ex * ex + ey * ey);
        if (i == j || l < 1e-6) continue;
        int side = 1;
        for (int k = 0; k < 8 && side; k++) side = (ex * (w[k][1] - w[i][1]) - ey * (w[k][0] - w[i][0])) / l >= -1e-6 * diag;
        if (!side || hull->n == PSH_SIDES) continue;
        const double nx = -ey / l, ny = ex / l;
        double* p = hull->p[hull->n++];
        for (int a = 0; a < 3; a++) p[a] = (double)(float)(ax[a] * nx + ay[a] * ny);
        p[3] = (double)(float)(nx * w[i][0] + ny * w[i][1]);
    }
}

typedef struct { const char* name; int age[2]; double drift[2]; int per_frame, res; } level;
static const level kLevel[] = { { "low", { 16, 32 }, { 24, 48 }, 1, 1024 }, { "medium", { 12, 24 }, { 12, 24 }, 1, 2048 },
                                { "high", { 8, 16 }, { 8, 16 }, 1, 2048 }, { "ultra", { 1, 1 }, { 0, 0 }, 2, 4096 } };

static void move(int way, int f, cam* c)
{
    const double dt = 1.0 / 60;
    switch (way) {
    case 0: c->yaw += 0.02 * sin(f * 0.01) * dt; break;                                         /* standing, nearly still */
    case 1: c->p[0] += cos(c->yaw) * 700 * dt; c->p[1] += sin(c->yaw) * 700 * dt; c->yaw += 0.5 * sin(f * 0.013) * dt; break;   /* running */
    case 2: c->yaw += 2.5 * dt; c->pitch = -0.15 + 0.2 * sin(f * 0.02); break;                  /* turning fast */
    case 3: c->p[0] += cos(c->yaw) * 4000 * dt; c->p[1] += sin(c->yaw) * 4000 * dt; c->p[2] = 3000 + 1500 * sin(f * 0.01);
            c->yaw += 0.7 * sin(f * 0.021) * dt; break;                                         /* flying */
    default:
        c->yaw += 0.3 * dt;
        if (f % 97 == 0) { c->p[0] += 90000; c->yaw += 2; }                                     /* cuts */
        c->fov = f % 200 < 100 ? 0.9 : 0.9 - 0.004 * (f % 100 < 50 ? f % 100 : 100 - f % 100);  /* aiming in and out */
        break;
    }
}

/* ---- the city ---- */
enum { MAXC = 4096, SIDE = 40, STEP = 1900, NMOVE = 25 };
typedef struct { uint32_t id; int can_move; double p[3]; float place[12]; } caster;
static caster s_c[MAXC]; static int s_nc;
static uint32_t hsh(uint32_t a, uint32_t b, uint32_t c) { uint32_t h = a * 2654435761u ^ (b + 0x9E3779B9u) * 2246822519u ^ (c + 77u) * 3266489917u; h ^= h >> 15; h *= 2246822519u; return h ^ h >> 13; }
static void be_place(const double p[3], uint8_t out[48])
{
    for (int i = 0; i < 12; i++) { const float f = i >= 9 ? (float)p[i - 9] : i % 4 == 0; uint32_t u; memcpy(&u, &f, 4); for (int k = 0; k < 4; k++) out[4 * i + k] = (uint8_t)(u >> (24 - 8 * k)); }
}
static void city(const cam* c, int f)
{
    s_nc = 0;
    const int ci = (int)floor(c->p[0] / STEP), cj = (int)floor(c->p[1] / STEP);
    for (int i = ci - SIDE / 2; i < ci + SIDE / 2; i++) for (int j = cj - SIDE / 2; j < cj + SIDE / 2; j++) {
        const uint32_t h = hsh((uint32_t)i, (uint32_t)j, 1);
        caster* o = &s_c[s_nc++];
        o->can_move = h % 4 == 0; o->id = (h & ~7u) | (o->can_move ? 3u : 1u);
        o->p[0] = (i + (h >> 8 & 255) / 256.0) * STEP; o->p[1] = (j + (h >> 16 & 255) / 256.0) * STEP; o->p[2] = h >> 24;
        /* one in fifty of those that can: pushed once, for a second, and left standing there; one of 200 is destroyed */
        if (o->can_move && h / 4 % 50 == 0) { const int at = (int)(h >> 5 & 4095), n = f < at ? 0 : f - at > 60 ? 60 : f - at; o->p[0] += 9.0 * n; }
        if (o->can_move && h / 4 % 200 == 1 && f > (int)(h >> 7 & 4095)) s_nc--;
    }
    for (int i = 0; i < NMOVE; i++) {                                   /* cars: round the camera */
        caster* o = &s_c[s_nc++];
        const double a = i * 0.7 + f * 0.004 * (1 + i % 3), r = 1500 + 900 * i;
        o->id = 0x80000003u + 8u * (uint32_t)i; o->can_move = 1;
        o->p[0] = c->p[0] + r * cos(a); o->p[1] = c->p[1] + r * sin(a); o->p[2] = 50;
    }
}
/* does the game's culling let it through: its shadow inside the slice's outline, and not hidden this half second */
static int culled_in(const caster* o, const psh_hull* h, int f, int k)
{
    for (int i = 0; i < h->n; i++) if (h->p[i][0] * o->p[0] + h->p[i][1] * o->p[1] + h->p[i][2] * o->p[2] < h->p[i][3] - 300.0) return 0;
    return hsh(o->id, (uint32_t)(f / 30), (uint32_t)k) % 10 != 0;
}
static uint32_t entry_of(const caster* o, const cam* c)                 /* two shapes, by the distance */
{
    const double dx = o->p[0] - c->p[0], dy = o->p[1] - c->p[1];
    return 0x30000000u + (hsh(o->id, 5, 5) & 0x0FFFFFu) * 32u + (dx * dx + dy * dy > 1.5e4 * 1.5e4 ? 16u : 0u);
}
static uint32_t inst_of(const caster* o) { return 0x40000000u + (hsh(o->id, 9, 9) & 0x3FFFFFu) * 16u; }

/* ---- what the draw engine holds: which caster was drawn where ---- */
typedef struct { uint32_t id; float x, y; } shown;
typedef struct { int ok, frame; double m[16]; int n; shown s[MAXC * 2]; } picture;
static picture s_map[2][2];                                             /* [cascade][S, C] */
static uint16_t s_find[1 << 14]; static uint8_t s_in[MAXC];               /* id -> index + 1; the game culled it in */
static int find(uint32_t id)
{
    for (uint32_t h = id >> 3 & 16383u; s_find[h]; h = (h + 1) & 16383u) if (s_c[s_find[h] - 1].id == id) return s_find[h] - 1;
    return -1;
}
static double past(const caster* o, const psh_hull* h)                  /* how far it stands outside */
{
    double d = 0;
    for (int i = 0; i < h->n; i++) d = fmax(d, h->p[i][3] - (h->p[i][0] * o->p[0] + h->p[i][1] * o->p[1] + h->p[i][2] * o->p[2]));
    return d;
}
static void put(picture* p, const caster* o) { CHECK(p->n < MAXC * 2, "picture full"); shown* s = &p->s[p->n++]; s->id = o->id; s->x = (float)o->p[0]; s->y = (float)o->p[1]; }

static psf_view s_f[2];
static pst_table s_t;
static void scan(void)
{
    pst_begin(&s_t);
    for (int i = 0; i < s_nc; i++) if (s_c[i].can_move) { uint8_t b[48]; be_place(s_c[i].p, b); pst_see(&s_t, inst_of(&s_c[i]), 0, b); }
    pst_end(&s_t);
    CHECK(!s_t.full, "the table of objects is full");
}

static void run(int way, const level* L)
{
    static const char* const ways[] = { "standing", "running", "turning", "flying", "cuts and zoom" };
    static const double slice[2][2] = { { 1500, 6000 }, { 6000, 30000 } };
    cam c = { { 12000, -8000, 400 }, 0.3, -0.1, 0.9 };
    psh_map s[2]; psh_old old, ref;
    memset(s, 0, sizeof s); memset(&old, 0, sizeof old); memset(&ref, 0, sizeof ref); memset(&s_t, 0, sizeof s_t);
    for (int k = 0; k < 2; k++) for (int j = 0; j < 2; j++) s_map[k][j].ok = 0;
    long n[2][PSH_KINDS] = { { 0 } }, why_n[PSH_W_COUNT] = { 0 }; int oldest = 0;
    double drawn[2] = { 0, 0 }, was[2] = { 0, 0 };
    uint32_t sig = 7;
    enum { N = 2400 };
    for (int f = 0; f < N; f++) {
        move(way, f, &c);
        city(&c, f);
        scan();
        memset(s_find, 0, sizeof s_find);
        for (int i = 0; i < s_nc; i++) { uint32_t h = s_c[i].id >> 3 & 16383u; while (s_find[h]) h = (h + 1) & 16383u; s_find[h] = (uint16_t)(i + 1); }
        if (f % 151 == 150) sig++;
        int budget = L->per_frame, refreshes = 0;
        for (int k = 0; k < 2; k++) {
            psh_in in; int why;
            memset(&in, 0, sizeof in);
            double sun[3] = { kSun[0], kSun[1], kSun[2] };
            if (way == 4 && f >= N / 2) sun[0] += 0.3;                                         /* another time of day */
            fit(&c, sun, slice[k][0], slice[k][1], 1024, in.m, in.lo, in.hi, &in.hull);
            CHECK(in.hull.n >= 4 && in.hull.n <= 8, "an outline of %d sides", in.hull.n);
            /* the older cache on its own, and inside the schedule */
            uint8_t now[64]; float cole[3] = { (float)c.p[0], (float)c.p[1], (float)c.p[2] };
            for (int i = 0; i < 16; i++) { const float v = (float)in.m[i]; uint32_t u; memcpy(&u, &v, 4); for (int b = 0; b < 4; b++) now[4 * i + b] = (uint8_t)(u >> (24 - 8 * b)); }
            const int old_draws = !k || psh_old_draws(&ref, now, cole, 3, 24.0f);
            if (k && !s[1].ok_c) old.ok = 0;
            in.far_map = k; in.rest = k && !psh_old_draws(&old, now, cole, 3, 24.0f);
            in.city = sig; in.age_max = L->age[k]; in.edge = L->drift[k] * 2.0 / L->res; in.other = s[1 - k].pend;
            in.reach = k ? 48.0 / 1024.0 : 4.0 * in.edge; in.gap = k ? 12 : 4;
            in.gone = s_t.gone >> k & 1;
            const int kind = psh_decide(&s[k], &in, &budget, &why);
            n[k][kind]++; why_n[why]++;
            if (!s[k].ok_s) pst_not_held(&s_t, k);
            if (kind == PSH_STATIC && why != PSH_W_VIEW && why != PSH_W_NEW && why != PSH_W_MOVED) refreshes++;

            /* the cull jobs: what the game lets through, and what the filter leaves of it */
            psf_view* F = &s_f[k]; psf_count cnt; memset(&cnt, 0, sizeof cnt);
            uint32_t fk = 0; psf_view* job = NULL;
            if (kind == PSH_STATIC || kind == PSH_HOLD) {
                psf_moving_none(F);
                for (uint32_t i = 0; i < s_t.n; i++) if (s_t.o[i].moves) CHECK(psf_moving_add(F, (uint32_t)(s_t.o[i].key >> 32)), "no room for what moves");
                if (kind == PSH_STATIC) psf_new_map(F);
                psf_arm(F, 0x1000u + (uint32_t)k, (uint32_t)f, (uint32_t)kind);
                CHECK(!psf_job(s_f, 0x999u, (uint32_t)f, 0, &fk), "another view's job got the filter");
                job = psf_job(s_f, 0x1000u + (uint32_t)k, (uint32_t)f, 0, &fk);
                CHECK(job == F && fk == (uint32_t)kind, "no filter for the job");
            }
            static picture P; P.n = 0;                                  /* what this frame draws */
            int all = 0, draws = 0;
            for (int i = 0; i < s_nc; i++) {
                if (!(s_in[i] = (uint8_t)culled_in(&s_c[i], &in.hull, f, k))) continue;
                all++;
                if (kind == PSH_KEEP) continue;
                if (job && psf_draw(job, fk, entry_of(&s_c[i], &c), inst_of(&s_c[i]), &cnt)) continue;
                draws++; put(&P, &s_c[i]);
            }
            if (job) {
                psf_job_end(job, &cnt, 1); psf_disarm(F);
                CHECK(F->sum.drawn == (uint32_t)draws && F->sum.drawn + F->sum.kept + F->sum.moving == (uint32_t)all, "the filter's sums");
                CHECK(!F->unfiltered && F->jobs == 1 && F->done == 1 && !F->lost, "the filter's jobs");
                if (kind == PSH_STATIC) pst_held(&s_t, k, s[k].ms);
                psh_drew(&s[k], kind, F->sum.extra, kind == PSH_STATIC ? F->sum.drawn : F->sum.extra + F->sum.kept);
            }
            const int before = old_draws ? all : 0;
            CHECK(draws <= before, "%s %s frame %d map %d kind %d: %d draws, the older cache %d", ways[way], L->name, f, k, kind, draws, before);
            drawn[k] += draws; was[k] += before;

            /* the draw engine */
            picture *SM = &s_map[k][0], *C = &s_map[k][1]; const picture* read = C;
            if (kind == PSH_GAME || kind == PSH_FULL) { C->n = P.n; memcpy(C->s, P.s, sizeof(shown) * (size_t)P.n); memcpy(C->m, in.m, sizeof C->m); C->ok = 1; C->frame = f; if (kind == PSH_GAME) SM->ok = C->ok = 0; }
            else if (kind == PSH_STATIC) { SM->n = P.n; memcpy(SM->s, P.s, sizeof(shown) * (size_t)P.n); memcpy(SM->m, in.m, sizeof SM->m); SM->ok = 1; }
            else if (kind == PSH_HOLD) {
                CHECK(SM->ok && !memcmp(SM->m, s[k].ms, sizeof SM->m), "frame %d map %d: no such static map", f, k);
                C->n = SM->n; memcpy(C->s, SM->s, sizeof(shown) * (size_t)SM->n);
                for (int i = 0; i < P.n && C->n < MAXC * 2; i++) C->s[C->n++] = P.s[i];
                memcpy(C->m, SM->m, sizeof C->m); C->ok = 1; C->frame = f;
            }
            if (kind == PSH_STATIC || kind == PSH_KEEP) {
                CHECK(C->ok && !memcmp(C->m, s[k].mc, sizeof C->m), "frame %d map %d kind %d: read with another matrix", f, k, kind);
                if (f - C->frame > oldest) oldest = f - C->frame;
                CHECK(f - C->frame <= (k ? 5 : 1), "frame %d map %d: a map of %d frames ago", f, k, f - C->frame);
                /* what stands still and is not in it lies, but for a little, outside of what that map was culled for */
                static uint8_t have[MAXC]; memset(have, 0, sizeof have);
                for (int i = 0; i < C->n; i++) { const int at = find(C->s[i].id); if (at >= 0) have[at] = 1; }
                const double slack = 1.0 + in.reach / psh_scale(C->m, 0);
                if (kind == PSH_STATIC && f / 30 == C->frame / 30)
                    for (int i = 0; i < s_nc; i++) if (s_in[i] && !have[i] && !s_c[i].can_move && past(&s_c[i], &in.hull) <= 0)
                        CHECK(past(&s_c[i], &s[k].hull_c) <= slack, "%s %s frame %d map %d: caster %08X missing, %.0f past what the map was culled for (%.0f)", ways[way], L->name, f, k, s_c[i].id, past(&s_c[i], &s[k].hull_c), slack);
            }
            if (kind == PSH_FULL || kind == PSH_HOLD) {
                /* every caster the game culled in is there, where it stands; nothing that moves is anywhere else */
                static uint8_t have[MAXC]; memset(have, 0, sizeof have);
                for (int i = 0; i < read->n; i++) {
                    const shown* q = &read->s[i];
                    const int at = find(q->id);
                    if (at < 0) { CHECK((q->id & 7u) != 3u, "%s %s frame %d map %d kind %d: caster %08X is gone, its shadow is not", ways[way], L->name, f, k, kind, q->id); continue; }
                    if (q->x == (float)s_c[at].p[0] && q->y == (float)s_c[at].p[1]) have[at] = 1;
                    else CHECK(0, "%s %s frame %d map %d kind %d: caster %08X where it is not any more", ways[way], L->name, f, k, kind, q->id);
                }
                for (int i = 0; i < s_nc; i++) if (s_in[i]) CHECK(have[i], "%s %s frame %d map %d kind %d: no shadow of caster %08X", ways[way], L->name, f, k, kind, s_c[i].id);
            }
            /* the receivers in the map they are read from: the slice's corners in world space, through that matrix.
             * (KEEP: the older cache's rule lets them go past by its own 24 texels of 1024) */
            const double* rm = kind == PSH_GAME ? in.m : read->m;
            double inv[9], out = 0, zout = 0;
            CHECK(psh_inverse3(in.m, inv), "no inverse");
            for (int i = 0; i < 8; i++) {
                double q[3], w[3];
                for (int a = 0; a < 3; a++) q[a] = (i >> a & 1 ? in.hi[a] : in.lo[a]) - in.m[12 + a];
                for (int a = 0; a < 3; a++) w[a] = q[0] * inv[a] + q[1] * inv[3 + a] + q[2] * inv[6 + a];
                for (int a = 0; a < 3; a++) {
                    const double t = w[0] * rm[a] + w[1] * rm[4 + a] + w[2] * rm[8 + a] + rm[12 + a];
                    if (a < 2) { if (fabs(t) - 1 > out) out = fabs(t) - 1; }
                    else { if (t - 1 > zout) zout = t - 1; if (-t > zout) zout = -t; }
                }
            }
            if (kind != PSH_KEEP) CHECK(out <= in.edge + 4e-3 && zout <= 1e-4, "%s %s frame %d map %d kind %d: %.4f past the side, %.5f past the depth", ways[way], L->name, f, k, kind, out, zout);
            /* whole texels between two maps of the same box size */
            if (kind == PSH_HOLD && fabs(psh_scale(SM->m, 0) - psh_scale(in.m, 0)) < 1e-12)
                for (int a = 0; a < 2; a++) {
                    const double t = (SM->m[12 + a] - in.m[12 + a]) * 512.0, d = fabs(t - floor(t + 0.5));
                    CHECK(d < 0.05, "frame %d map %d: %.3f texels off the grid", f, k, d);
                }
        }
        CHECK(refreshes <= L->per_frame, "frame %d: %d refreshes", f, refreshes);
    }
    for (int k = 0; k < 2; k++)
        printf("%-14s %-7s %-6s draws a frame %5.0f, older cache %5.0f (%3.0f%%) | per 1000 frames: whole %4ld still things %4ld kept %4ld not drawn %4ld\n", ways[way], L->name, k ? "far" : "middle",
               drawn[k] / N, was[k] / N, 100.0 * drawn[k] / (was[k] > 0 ? was[k] : 1), (n[k][PSH_FULL] + n[k][PSH_GAME]) * 1000 / N, n[k][PSH_STATIC] * 1000 / N, n[k][PSH_HOLD] * 1000 / N, n[k][PSH_KEEP] * 1000 / N);
    printf("%-14s %-7s redrawn: new %ld, view %ld, soon %ld, age %ld, city %ld, sun %ld, moved %ld, cost %ld | oldest map shown %d frames\n", "", "",
           why_n[PSH_W_NEW], why_n[PSH_W_VIEW], why_n[PSH_W_SOON], why_n[PSH_W_AGE], why_n[PSH_W_CITY], why_n[PSH_W_SCALE], why_n[PSH_W_MOVED], why_n[PSH_W_COST], oldest);
}

static void bad_numbers(void)
{
    const double inf = INFINITY, nan_ = NAN;
    cam c = { { 0, 0, 0 }, 0, 0, 0.9 };
    for (int t = 0; t < 72; t++) {
        psh_map s; memset(&s, 0, sizeof s);
        psh_in in; int why, budget = 1;
        memset(&in, 0, sizeof in);
        fit(&c, kSun, 1500, 6000, 1024, in.m, in.lo, in.hi, &in.hull);
        in.age_max = 8; in.edge = 0.01; in.reach = 0.03; in.far_map = t & 1;
        for (int i = 0; i < 3; i++) psh_decide(&s, &in, &budget, &why);
        const double v = t % 4 == 0 ? nan_ : t % 4 == 1 ? inf : t % 4 == 2 ? -inf : 0.0;
        const int at = t / 4;
        if (at < 4) { if (t % 4 == 3) memset(in.m, 0, sizeof in.m); else in.m[at * 5] = v; }
        else if (at < 7) in.lo[at - 4] = v; else if (at < 10) in.hi[at - 7] = v; else in.hull.p[at % 8 % (in.hull.n ? in.hull.n : 1)][t % 4] = v;
        budget = 1;
        const int kind = psh_decide(&s, &in, &budget, &why);
        if ((t % 4 != 3 || at < 4) && at < 10) CHECK(kind == PSH_GAME, "broken input %d gave kind %d", t, kind);
        CHECK(kind >= 0 && kind < PSH_KINDS && psh_finite(s.ms, 16) && psh_finite(s.mc, 16), "broken input %d kept", t);
    }
    double m[16] = { 0 };
    CHECK(psh_min_box2(m, 1024, 1) == 0.0f, "a box size from no matrix");
    uint8_t a[64], b[64]; const float cole[3] = { 0, 0, 0 };
    memset(a, 0xFF, sizeof a); memset(b, 0, sizeof b);
    const float d = psh_moved_texels(a, b, cole); CHECK(d == d && d >= 0.f, "movement from no numbers");
}

/* the table of noted draws: full, over a wrap of its map numbers, and what cannot be noted */
static void filter(void)
{
    psf_view* f = &s_f[0]; memset(f, 0, sizeof *f);
    for (int map = 0; map < 600; map++) {
        psf_new_map(f);
        CHECK(f->gen >= 1 && f->gen <= 255, "map number %u", f->gen);
        psf_count n; memset(&n, 0, sizeof n);
        psf_arm(f, 1, 1, PSF_NOTE);
        const uint32_t many = map % 200 == 199 ? 60000u : 2000u;
        for (uint32_t i = 0; i < many; i++) CHECK(!psf_draw(f, PSF_NOTE, 0x10000u + 16u * (i + (uint32_t)map * 7u), 0x500000u + 16u * (i % 900u), &n), "left out while noting");
        CHECK(n.drawn == many && (many > PSF_DRAWS ? f->lost >= many - PSF_DRAWS : !f->lost), "noted %u, no room for %u", n.drawn, f->lost);
        psf_count h; memset(&h, 0, sizeof h);
        for (uint32_t i = 0; i < many; i++) psf_draw(f, PSF_LEAVE, 0x10000u + 16u * (i + (uint32_t)map * 7u), 0x500000u + 16u * (i % 900u), &h);
        CHECK(h.kept + f->lost == many && h.extra == f->lost, "map %d: kept %u, again %u, lost %u of %u", map, h.kept, h.extra, f->lost, many);
        for (uint32_t i = 0; i < 500; i++) CHECK(!psf_draw(f, PSF_LEAVE, 0x9000000u + 16u * i, 0x500000u, &h), "a draw nobody noted left out");
    }
    psf_count n; memset(&n, 0, sizeof n);
    CHECK(!psf_draw(f, PSF_NOTE, 0x10008u, 0x500000u, &n) && f->lost >= 1 && !psf_draw(f, PSF_LEAVE, 0x10008u, 0x500000u, &n), "an odd address");
    psf_moving_none(f);
    int room = 1; uint32_t in = 0;
    while (room && in < PSF_MOVING) room = psf_moving_add(f, 0x600000u + 16u * in++);
    CHECK(!room && in > 1000, "no end to what moves: %u", in);
    CHECK(psf_moves(f, 0x600000u) && !psf_moves(f, 0x5FFFF0u), "what moves");
    CHECK(psf_draw(f, PSF_NOTE, 0x20000u, 0x600000u, &n) == 1 && psf_draw(f, PSF_LEAVE, 0x20000u, 0x600000u, &n) == 0, "a moving thing's draws");
}

int main(void)
{
    filter();
    for (int w = 0; w < 5; w++) for (unsigned l = 0; l < sizeof kLevel / sizeof kLevel[0]; l++) run(w, &kLevel[l]);
    bad_numbers();
    printf(s_bad ? "%d FAILED\n" : "all held\n", s_bad);
    return s_bad != 0;
}
