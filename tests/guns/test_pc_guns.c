/* test_pc_guns.c -- Cole's guns without the game (engine/libs/game/pc_guns_core.h): a room with a floor and walls, enemies who
 * walk, a trigger. The same play at 30, 60, 144 and 300 frames a second must give the same shots, hits and shocks.
 *   gcc -O1 -Wall -Wextra -o work/tmp/test_guns.exe tests/guns/test_pc_guns.c && work/tmp/test_guns.exe [folder with the weapon files] */
#include "../../engine/libs/game/pc_guns_core.h"

static int s_bad, s_n;
#define OK(c, ...) do { s_n++; if (!(c)) { s_bad++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

typedef struct { uint32_t key; float at[3], hp, took[8]; int hits; } man;
static struct { man m[80]; int n; float wall[8][4]; int n_wall, nan; float box[6][6]; int n_box, drags; } W;      /* box: low x y z, high x y z; solid, seen from outside only */

static int ray(void* u, const float a[3], const float b[3], uint32_t skip, pcg_hit* h)
{
    (void)u;
    if (!pcg_fine(a) || !pcg_fine(b)) W.nan++;
    float best = 2.0f, d[3]; pcg_sub(d, b, a);
    for (int i = 0; i < W.n_wall; i++) {                /* planes n.p = w */
        const float* p = W.wall[i]; const float dn = pcg_dot(d, p), t = fabsf(dn) > 1e-9f ? (p[3] - pcg_dot(a, p)) / dn : -1;
        if (t > 0 && t < best && t <= 1 && dn < 0) { best = t; memset(h, 0, sizeof *h); memcpy(h->n, p, 12); h->object = 0x100u + (uint32_t)i; }
    }
    for (int i = 0; i < W.n; i++) {
        if (W.m[i].key == skip || W.m[i].hp <= 0) continue;
        float c[3]; pcg_sub(c, a, W.m[i].at); c[2] *= 0.4f;
        float e[3] = { d[0], d[1], d[2] * 0.4f };       /* a man = a ball stretched upwards */
        const float A = pcg_dot(e, e), B = pcg_dot(e, c), C = pcg_dot(c, c) - 35.0f * 35.0f, D = B * B - A * C;
        if (D < 0 || A < 1e-9f) continue;
        const float t = (-B - sqrtf(D)) / A;
        if (t > 0 && t < best && t <= 1) {
            best = t; memset(h, 0, sizeof *h); h->object = W.m[i].key; h->enemy = 1;
            pcg_mad(h->n, c, e, t); const float up[3] = { 0, 0, 1 }; pcg_unit(h->n, up);
        }
    }
    for (int i = 0; i < W.n_box; i++) {
        const float* b_ = W.box[i]; float t0 = -1e9f, t1 = 1e9f; int ax = 0;
        for (int k = 0; k < 3; k++) {
            if (fabsf(d[k]) < 1e-9f) { if (a[k] < b_[k] || a[k] > b_[k + 3]) t1 = -1e9f; continue; }
            float u_ = (b_[k] - a[k]) / d[k], v = (b_[k + 3] - a[k]) / d[k]; if (u_ > v) { const float x = u_; u_ = v; v = x; }
            if (u_ > t0) { t0 = u_; ax = k; } if (v < t1) t1 = v;
        }
        if (t0 > t1 || t0 <= 0 || t0 >= best || t0 > 1) continue;
        best = t0; memset(h, 0, sizeof *h); h->n[ax] = d[ax] > 0 ? -1.0f : 1.0f; h->object = 0x200u + (uint32_t)i;
    }
    if (best > 1.0f) return 0;
    pcg_mad(h->at, a, d, best);
    return 1;
}
static int hurt(void* u, uint32_t o, const float from[3], const float at[3], const float n[3], const float dir[3], float points, float push, int weapon, int bullet)
{
    (void)u; (void)push; (void)weapon; (void)bullet;
    if (!pcg_fine(from) || !pcg_fine(at) || fabsf(pcg_len(n) - 1) > 0.01f || fabsf(pcg_len(dir) - 1) > 0.01f || !isfinite(points)) W.nan++;
    for (int i = 0; i < W.n; i++) if (W.m[i].key == o) {
        if (W.m[i].hp <= 0) return PC_HIT_WORLD;
        if (W.m[i].hits < 8) W.m[i].took[W.m[i].hits] = points;
        W.m[i].hp -= points; W.m[i].hits++;
        return PC_HIT_ENEMY | (W.m[i].hp <= 0 ? PC_HIT_DEFEATED : 0);
    }
    return PC_HIT_WORLD;
}
static int s_kind = 1;
static int frame(void* u, uint32_t o, float m[12])
{
    (void)u;
    for (int i = 0; i < W.n; i++) if (W.m[i].key == o) { static const float I[9] = { 1,0,0, 0,1,0, 0,0,1 }; memcpy(m, I, 36); memcpy(&m[9], W.m[i].at, 12); return s_kind; }
    return 0;
}
static int drag(void* u, uint32_t o, const float by[3], float at[3])
{
    (void)u;
    if (!pcg_fine(by)) W.nan++;
    for (int i = 0; i < W.n; i++) if (W.m[i].key == o) { pcg_mad(W.m[i].at, W.m[i].at, by, 1); memcpy(at, W.m[i].at, 12); W.drags++; return 1; }
    return 0;
}
static const pcg_world V = { 0, ray, hurt, frame, drag };
static pcg_sim S; static pcg_rules R;
static void room(void)
{
    memset(&W, 0, sizeof W); memset(&S, 0, sizeof S); pcg_sim_reset(&S); pcg_defaults(&R);
    static const float w[4][4] = { { 0, 0, 1, 0 }, { -1, 0, 0, -3000 }, { 0, -1, 0, -1500 }, { 0, 1, 0, -1500 } };      /* floor, far wall x = 3000, sides y = +-1500 */
    memcpy(W.wall, w, sizeof w); W.n_wall = 4;
}
static void add(uint32_t key, float x, float y, float hp) { man* m = &W.m[W.n++]; m->key = key; m->at[0] = x; m->at[1] = y; m->at[2] = 90; m->hp = hp; }
static void begin(double now)
{
    pcg_foe f[80]; int n = 0;
    for (int i = 0; i < W.n; i++) if (W.m[i].hp > 0) { f[n].key = W.m[i].key; memcpy(f[n++].at, W.m[i].at, 12); }
    pcg_begin(&S, now, f, n);
}
static pcg_aim aim_at(float x, float y, float z)        /* from a man at 0 0 */
{
    pcg_aim a; memset(&a, 0, sizeof a);
    const float eye[3] = { -300, 40, 200 }; float to[3] = { x, y, z }, d[3];
    a.muzzle[0] = 60; a.muzzle[1] = -20; a.muzzle[2] = 140;
    pcg_sub(d, to, eye); const float X[3] = { 1, 0, 0 }; pcg_unit(d, X); memcpy(a.ahead, d, 12);
    pcg_mad(to, eye, d, 10000);
    a.hits = ray(0, eye, to, 0, &a.under);
    memcpy(a.aim, a.hits ? a.under.at : to, 12);
    return a;
}
static int fine_shots(void)
{
    for (int i = 0; i < S.n_shot; i++) { const pc_shot* e = &S.shot[i]; if (!pcg_fine(e->a) || !pcg_fine(e->b) || !pcg_fine(e->dir) || !(e->age >= 0) || !(e->life >= 0)) return 0; }
    return 1;
}

static void test_trigger(void)
{
    static const int fps[] = { 30, 60, 144, 300, 17 };
    pcg_rules r; pcg_defaults(&r);
    pcg_weapon w = r.w[PC_GUN_SHORT_FUSE];
    for (int hi = 0; hi < 2; hi++) {
        w.rate = hi ? 13.0f : 4.5f;
        for (int k = 0; k < 5; k++) {
            pcg_trigger g; pcg_trigger_reset(&g);
            int shots = 0; const double dt = 1.0 / fps[k];
            for (int i = 0; i < 20 * fps[k]; i++) shots += pcg_trigger_step(&g, &w, 5.0 + (i + 1) * dt, dt, i == 0, 1, 1);
            OK(abs(shots - (int)(20 * w.rate)) <= 1, "held 20 s at %d fps: %d shots, not %g", fps[k], shots, 20.0 * (double)w.rate);
            pcg_trigger_reset(&g); shots = 0;           /* six pulls a second, each far shorter than a frame */
            double next = 0;
            for (int i = 0; i < 10 * fps[k]; i++) { const double t = (i + 1) * dt; int pulls = 0; while (next <= t) { pulls++; next += 1.0 / 6; } shots += pcg_trigger_step(&g, &w, t, dt, pulls, 0, 1); }
            OK(shots >= 60 && shots <= 61, "tapped 6 a second for 10 s at %d fps: %d", fps[k], shots);
        }
    }
    pcg_trigger g; pcg_trigger_reset(&g);
    OK(pcg_trigger_step(&g, &w, 1, 0.01, 1, 1, 0) == 0 && pcg_trigger_step(&g, &w, 1.01, 0.01, 0, 0, 1) == 0, "a pull while it can't fire is kept");
    OK(pcg_trigger_step(&g, &w, 1.02, 0, 0, 1, 1) <= 1, "a frame of no time fires more than once");
}
static void test_zap(void)
{
    room(); add(1, 1500, 0, 100); begin(1);
    pcg_aim a = aim_at(1500, 0, 120);
    OK(a.hits && a.under.enemy, "the reticle is on him");
    pcg_fire(&S, &V, &R, PC_GUN_SHORT_FUSE, PC_BULLET_ZAP, &a, 1); pcg_step(&S, &V, &R);
    OK(W.m[0].hits == 1 && fabsf(W.m[0].hp - 25) < 0.01f, "zap: %d hits, %g left", W.m[0].hits, (double)W.m[0].hp);
    int tr = 0; for (int i = 0; i < S.n_shot; i++) if (S.shot[i].kind == PC_SHOT_TRACER) { tr++; OK(pcg_apart(S.shot[i].b, a.aim) < 0.01f, "ends off the reticle"); OK(S.shot[i].what & PC_HIT_ENEMY, "tracer says %d", S.shot[i].what); }
    OK(tr == 1, "%d tracers", tr);
    /* degenerate: aim point on the muzzle, no direction at all, not a number */
    memcpy(a.aim, a.muzzle, 12); a.hits = 0; pcg_fire(&S, &V, &R, PC_GUN_SHORT_FUSE, PC_BULLET_ZAP, &a, 1);
    memset(a.ahead, 0, 12); a.ahead[0] = 1; a.aim[0] = NAN; pcg_fire(&S, &V, &R, PC_GUN_SHORT_FUSE, PC_BULLET_PINBALL, &a, 1);
    a.aim[0] = INFINITY; a.wide = 3; pcg_fire(&S, &V, &R, PC_GUN_SHORT_FUSE, PC_BULLET_TRIPWIRE, &a, 1);
    pcg_step(&S, &V, &R);
    OK(fine_shots() && !W.nan, "a number that is none got out (%d)", W.nan);
    /* the wire he rides, right before the muzzle, does not catch the shot; a wall does, there and at 4 m */
    room(); add(1, 1500, 0, 100); begin(1);
    a = aim_at(1500, 0, 120);
    W.wall[W.n_wall][0] = -1; W.wall[W.n_wall][3] = -110; W.n_wall++;      /* x = 110, the muzzle is at 60 */
    pcg_fire(&S, &V, &R, PC_GUN_SHORT_FUSE, PC_BULLET_ZAP, &a, 1);
    OK(W.m[0].hits == 0, "it went through a wall at the muzzle");
    a.wire = 1; pcg_fire(&S, &V, &R, PC_GUN_SHORT_FUSE, PC_BULLET_ZAP, &a, 1);
    OK(W.m[0].hits == 1, "the wire he is on caught the shot");
    W.wall[4][3] = -500; pcg_fire(&S, &V, &R, PC_GUN_SHORT_FUSE, PC_BULLET_ZAP, &a, 1);
    OK(W.m[0].hits == 1, "it went through a wall 4 m away");
}
static void test_pinball(void)
{
    double done[4]; int hits[4];
    static const int fps[] = { 30, 60, 300, 144 };
    for (int k = 0; k < 4; k++) {
        room(); add(1, 1500, 300, 1000); add(2, 1200, -600, 1000); add(3, 700, 500, 1000); add(4, 2500, -900, 1000); add(5, 400, -200, 1000);
        const double dt = 1.0 / fps[k]; double t = 0; done[k] = 0;
        begin(t);
        pcg_aim a = aim_at(3000, 200, 400);              /* the wall, not a man */
        OK(a.hits && !a.under.enemy, "aims at the wall");
        pcg_fire(&S, &V, &R, PC_GUN_SHORT_FUSE, PC_BULLET_PINBALL, &a, t);
        for (int i = 0; i < 3 * fps[k]; i++) { t += dt; begin(t); pcg_step(&S, &V, &R); int live = 0; for (int b = 0; b < PCG_BALLS; b++) live += S.ball[b].live; if (live) done[k] = S.ball[0].t; OK(fine_shots(), "not a number"); }
        hits[k] = 0; for (int i = 0; i < W.n; i++) { hits[k] += W.m[i].hits; OK(W.m[i].hits <= 1, "man %d met %d times", i, W.m[i].hits); }
        OK(hits[k] == 4 && S.n_bounce == 4, "pinball at %d fps: %d men, %u bounces", fps[k], hits[k], S.n_bounce);
        OK(k == 0 || fabs(done[k] - done[0]) < 1e-6, "at %d fps the last bounce is at %g, not %g", fps[k], done[k], done[0]);
        OK(!pcg_busy(&S), "still busy after 3 s");
    }
    /* nobody there: it leaves the wall as it came, and dies after its bounces */
    room(); begin(0); pcg_aim a = aim_at(3000, 700, 300); a.under.object = 0;
    pcg_fire(&S, &V, &R, PC_GUN_SHORT_FUSE, PC_BULLET_PINBALL, &a, 0);
    const float dy = S.ball[0].d[1];
    begin(0.6); pcg_step(&S, &V, &R);
    OK(S.n_bounce >= 1 && (!S.ball[0].live || S.ball[0].n > 1 || (S.ball[0].d[0] < 0 && fabsf(S.ball[0].d[1] - dy) < 1e-4f)), "mirrored wrongly");
    begin(10); pcg_step(&S, &V, &R); OK(S.n_bounce <= 4 && !S.ball[0].live, "%u bounces", S.n_bounce);
    /* a man behind the wall it hits is not seen */
    room(); add(1, 3300, 0, 100); begin(0); a = aim_at(3000, 0, 100);
    pcg_fire(&S, &V, &R, PC_GUN_SHORT_FUSE, PC_BULLET_PINBALL, &a, 0); begin(5); pcg_step(&S, &V, &R);
    OK(W.m[0].hits == 0, "it went through the wall");
}
static void test_tripwire(void)
{
    static const int fps[] = { 30, 60, 300, 10 };
    for (int speed = 200; speed <= 6000; speed *= 5) for (int k = 0; k < 4; k++) {
        room(); add(1, 800, -1200, 1000); double t = 0; const double dt = 1.0 / fps[k];
        begin(t);
        pcg_aim a = aim_at(1200, 0, 0); a.under.object = 0; pcg_fire(&S, &V, &R, PC_GUN_SHORT_FUSE, PC_BULLET_TRIPWIRE, &a, t);
        OK(S.waiting && S.mine[0].live, "the first one sticks");
        a = aim_at(400, 10, 0); pcg_fire(&S, &V, &R, PC_GUN_SHORT_FUSE, PC_BULLET_TRIPWIRE, &a, t);
        OK(S.fence[0].live && !S.waiting, "the second one makes a fence");
        const float need = 2400.0f / (float)speed;
        for (int i = 0; (float)t < need && t < 12; i++) { t += dt; W.m[0].at[1] = -1200 + (float)(speed * t); W.m[0].at[2] = 85; begin(t); pcg_step(&S, &V, &R); OK(fine_shots(), "not a number"); }
        /* he is in it for about 90 cm */
        const int most = (int)(105.0f / (float)speed / 0.5f) + 1;
        OK(W.m[0].hits >= 1 && W.m[0].hits <= most + (fps[k] <= 10), "crossing at %d cm/s and %d fps: %d shocks (at most %d)", speed, fps[k], W.m[0].hits, most);
        t = 14.5; begin(t); pcg_step(&S, &V, &R); pcg_step(&S, &V, &R);
        OK(!S.fence[0].live && !S.mine[0].live && !S.mine[1].live, "it stands for ever");
    }
    /* standing in it: every half second, at any frame rate */
    for (int k = 0; k < 4; k++) {
        room(); add(1, 800, 0, 10000); double t = 0; const double dt = 1.0 / fps[k]; W.m[0].at[1] = 700;
        begin(t); pcg_aim a = aim_at(1200, 0, 0); a.under.object = 0; pcg_fire(&S, &V, &R, 1, PC_BULLET_TRIPWIRE, &a, t);
        a = aim_at(400, 10, 0); pcg_fire(&S, &V, &R, 1, PC_BULLET_TRIPWIRE, &a, t); W.m[0].at[1] = 0;
        for (int i = 0; i < 10 * fps[k]; i++) { t += dt; begin(t); pcg_step(&S, &V, &R); }
        OK(abs(W.m[0].hits - 20) <= 1, "10 s in the fence at %d fps: %d shocks", fps[k], W.m[0].hits);
    }
    /* too far apart, a wall between: no fence, the new one waits */
    room(); begin(0); pcg_aim a = aim_at(300, 0, 0); a.under.object = 0; pcg_fire(&S, &V, &R, 1, PC_BULLET_TRIPWIRE, &a, 0);
    a = aim_at(3000, 0, 300); pcg_fire(&S, &V, &R, 1, PC_BULLET_TRIPWIRE, &a, 0);
    OK(!S.fence[0].live && S.waiting == 2, "a fence of 27 m");
    /* on a man: it goes with him, and he is not shocked by his own end; the most fences: the oldest goes */
    room(); add(7, 900, 300, 1000); add(8, 900, -900, 1000); begin(0);
    a = aim_at(900, 300, 110); OK(a.under.enemy, "on him"); pcg_fire(&S, &V, &R, 1, PC_BULLET_TRIPWIRE, &a, 0);
    a = aim_at(1100, -1500, 90); a.under.object = 0; pcg_fire(&S, &V, &R, 1, PC_BULLET_TRIPWIRE, &a, 0);
    const int before = W.m[0].hits; OK(S.fence[0].live, "a fence from man to wall");
    W.m[0].at[0] = 700; begin(0.1); pcg_step(&S, &V, &R);
    OK(fabsf(S.mine[0].at[0] - 700) < 60 && W.m[0].hits == before, "it did not go with him (%g)", (double)S.mine[0].at[0]);
    for (int i = 0; i < 9; i++) { a = aim_at(1000.0f + 40 * i, 0, 0); a.under.object = 0; pcg_fire(&S, &V, &R, 1, PC_BULLET_TRIPWIRE, &a, 0.1); }
    int live = 0; for (int i = 0; i < PCG_FENCES; i++) live += S.fence[i].live;
    OK(live == 3, "%d fences at once", live);
    for (int i = 0; i < 400; i++) { a = aim_at(1000.0f + i, 100, 0); a.under.object = 0; pcg_fire(&S, &V, &R, 1, i % 3, &a, 0.1); }
    OK(S.n_shot <= PC_SHOTS_MAX && fine_shots() && !W.nan, "the lists");
    begin(100); pcg_step(&S, &V, &R); pcg_step(&S, &V, &R); OK(!pcg_busy(&S), "something is left after 100 s (%d)", S.n_shot);
    /* what it hangs on is freed, and another object is made at its address: in another place, or another kind in the same place. It stays where
     * it was; but it goes with everything that only goes fast, also when the game moves it on every 0.13 s only */
    for (int how = 0; how < 6; how++) {
        static const int fps[] = { 17, 30, 60, 144, 300, 60 };
        room(); add(7, 900, 300, 1000); begin(0); s_kind = 1;
        pcg_aim b = aim_at(900, 300, 110); pcg_fire(&S, &V, &R, 1, PC_BULLET_TRIPWIRE, &b, 0);
        const double dt = 1.0 / fps[how]; double t = 0, moved = 0;
        for (int i = 0; i < 2 * fps[how]; i++) {        /* 25 m/s, a car */
            t += dt; if (how != 5 || t - moved > 0.13) { W.m[0].at[0] = 900 + 2500.0f * (float)t; moved = t; }
            begin(t); pcg_step(&S, &V, &R);
            if (fabsf(S.mine[0].at[0] - W.m[0].at[0]) > 60) { OK(0, "%d fps: it lost a car at %.2f s", fps[how], t); break; }
        }
        OK(S.mine[0].object == 7, "it let go of a car");
        const float x = S.mine[0].at[0];
        if (how & 1) W.m[0].at[0] += 1500; else s_kind = 2;
        t += dt; begin(t); pcg_step(&S, &V, &R);
        OK(!S.mine[0].object && fabsf(S.mine[0].at[0] - x) < 1, "%d: it hangs on another object (%.0f, was %.0f)", how, (double)S.mine[0].at[0], (double)x);
        s_kind = 1; W.m[0].at[0] = x; t += dt; begin(t); pcg_step(&S, &V, &R);
        OK(!S.mine[0].object, "it caught hold again"); OK(fine_shots() && !W.nan, "not finite");
    }
}
/* ---- the three other guns ------------------------------------------------------------------------------------------------------------ */
static const int kFps[] = { 30, 60, 300, 144, 47 };
static int count(int kind) { int n = 0; for (int i = 0; i < S.n_shot; i++) n += S.shot[i].kind == kind; return n; }
static void test_burst_and_load(void)
{
    pcg_rules r; pcg_defaults(&r); const pcg_weapon* w = &r.w[PC_GUN_M16HZ];
    for (int k = 0; k < 5; k++) {
        const double dt = 1.0 / kFps[k];
        pcg_trigger g; pcg_trigger_reset(&g); int shots = 0; double last = 0;
        for (int i = 0; i < 3 * kFps[k]; i++) { const int n = pcg_trigger_step(&g, w, 1 + (i + 1) * dt, dt, i == 0, 1, 1); if (n) last = g.last; shots += n; }
        OK(shots == 3 && fabs(last - 1 - 2 / 14.0) < dt + 1e-6, "one pull at %d fps: %d shots, the last at %g", kFps[k], shots, last - 1);
        pcg_trigger_reset(&g); shots = 0; double next = 0;      /* pulled 20 times a second: 3 shots, then 1 / tap_rate */
        for (int i = 0; i < 10 * kFps[k]; i++) { const double t = (i + 1) * dt; int pulls = 0; while (next <= t) { pulls++; next += 0.05; } shots += pcg_trigger_step(&g, w, t, dt, pulls, 0, 1); }
        const double each = 2.0 / 14 + 0.2; OK(abs(shots - (int)(3 * 10 / each)) <= 4, "pulled like mad at %d fps: %d shots, not %g", kFps[k], shots, 30 / each);
        pcg_trigger_reset(&g); shots = pcg_trigger_step(&g, w, 1, 0.001, 1, 1, 1); pcg_trigger_step(&g, w, 1.001, 0.001, 0, 1, 0);
        for (int i = 0; i < 100; i++) shots += pcg_trigger_step(&g, w, 1.01 + i * 0.01, 0.01, 0, 1, 1);
        OK(shots == 1, "a burst goes on after the gun was away: %d", shots);
        /* loading */
        for (int m = 0; m < 5; m++) {
            static const double hold[] = { 0.02, 0.2, 0.4, 0.8, 5 }; static const float want[] = { 0, 0, 0.5f, 1, 1 };
            pcg_load l; memset(&l, 0, sizeof l); float got = 0; int times = 0;
            for (double t = 2; t < 9; t += dt) { const float x = pcg_load_step(&l, w, t, t - dt < 2, t < 2 + hold[m], 1); if (x > 0) { got = x; times++; } OK(l.level >= 0 && l.level <= 1, "level %g", (double)l.level); }
            OK(times == (want[m] > 0) && fabsf(got - want[m]) <= (float)(2 * dt / 0.8) + 1e-4f, "held %g s at %d fps: %d shots of %g, not %g", hold[m], kFps[k], times, (double)got, (double)want[m]);
        }
    }
    pcg_load l; memset(&l, 0, sizeof l);
    pcg_load_step(&l, w, 1, 1, 1, 1); pcg_load_step(&l, w, 2, 0, 1, 1); OK(l.level == 1, "loaded: %g", (double)l.level);
    OK(pcg_load_step(&l, w, 2.1, 0, 1, 0) == 0 && l.level == 0 && pcg_load_step(&l, w, 2.2, 0, 0, 1) == 0, "the load outlives the gun being away");
    pcg_load_step(&l, w, 3, 1, 1, 1); OK(pcg_load_step(&l, w, 4, 1, 1, 1) == 1 && l.on && l.level == 0, "let go and pulled in one frame");
    OK(pcg_load_step(&l, &r.w[PC_GUN_SHORT_FUSE], 9, 1, 1, 1) == 0 && !l.on, "the Short Fuse loads");
    OK(fabsf(pcg_cost(w, &r.b[0], 1) - 9.8f) < 1e-3f && fabsf(pcg_cost(w, &r.b[0], 0) - 0.7f) < 1e-3f, "cost");
    OK(pcg_afford(w, 1, 100) == 1 && fabsf(pcg_afford(w, 1, 4.9f) - 0.5f) < 1e-4f && pcg_afford(w, 1, 1) == 0 && pcg_afford(w, 1, 0) == 0 && pcg_afford(w, 1, NAN) == 0, "a load on an empty meter");
}
static void test_chain(void)
{
    for (int k = 0; k < 5; k++) {
        room(); for (int i = 0; i < 7; i++) add(1 + (uint32_t)i, 700 + 300 * (float)i, i & 1 ? 100 : -100, 100000);
        double t = 1; const double dt = 1.0 / kFps[k]; begin(t);
        pcg_aim a = aim_at(700, -100, 95); OK(a.under.object == 1, "aims at the first");
        pcg_fire_loaded(&S, &V, &R, PC_GUN_M16HZ, &a, 1, t); pcg_step(&S, &V, &R);
        for (int i = 0; i < kFps[k]; i++) { t += dt; begin(t); pcg_step(&S, &V, &R); OK(fine_shots(), "a number that is none"); if (i * dt < 0.12) continue; }
        float want = 45 * 9;
        for (int i = 0; i < 7; i++) { OK(W.m[i].hits == (i < 5), "chain at %d fps: man %d met %d times", kFps[k], i, W.m[i].hits); if (i < 5) OK(fabsf(W.m[i].took[0] - want) < 0.05f, "man %d took %g, not %g", i, (double)W.m[i].took[0], (double)want); want *= 0.85f; }
        OK(S.n_link == 4 && !pcg_busy(&S), "%u jumps, busy %d", S.n_link, pcg_busy(&S));
    }
    /* what is seen: links that hang together, each later than the one before */
    room(); for (int i = 0; i < 5; i++) add(1 + (uint32_t)i, 700 + 300 * (float)i, 0, 100000);
    begin(1); pcg_aim a = aim_at(700, 0, 95); pcg_fire_loaded(&S, &V, &R, PC_GUN_M16HZ, &a, 0.5f, 1); begin(1.2); pcg_step(&S, &V, &R);
    OK(count(PC_SHOT_CHAIN) == 2, "half a load: %d jumps", count(PC_SHOT_CHAIN));
    const pc_shot* was = 0; for (int i = 0; i < S.n_shot; i++) if (S.shot[i].kind == PC_SHOT_CHAIN) { const pc_shot* e = &S.shot[i]; OK(e->power > 0 && e->power < 1 && (e->what & PC_HIT_ENEMY), "link: power %g what %d", (double)e->power, e->what); if (was) OK(pcg_apart(was->b, e->a) < 0.1f && was->age > e->age && e->n == was->n + 1, "the links do not hang together"); was = e; }
    /* a wall between them, somebody too far, and somebody who stands in the same place */
    room(); add(1, 700, 0, 1e6f); add(2, 700, 400, 1e6f); add(3, 700, -900, 1e6f);
    static const float wall_[6] = { 500, 180, 0, 900, 200, 400 }; memcpy(W.box[0], wall_, sizeof wall_); W.n_box = 1; R.w[PC_GUN_M16HZ].chain_seek = 800;
    begin(1); a = aim_at(700, 0, 95); pcg_fire_loaded(&S, &V, &R, PC_GUN_M16HZ, &a, 1, 1); begin(2); pcg_step(&S, &V, &R);
    OK(W.m[0].hits == 1 && !W.m[1].hits && !W.m[2].hits, "through a wall (%d) or too far (%d)", W.m[1].hits, W.m[2].hits);
    room(); add(1, 700, 0, 1e6f); add(2, 700, 0, 1e6f); add(3, 700, 100, 1e6f);
    begin(1); a = aim_at(700, 0, 95); pcg_fire_loaded(&S, &V, &R, PC_GUN_M16HZ, &a, 1, 1); begin(2); pcg_step(&S, &V, &R);
    OK(W.m[0].hits <= 1 && W.m[1].hits <= 1 && W.m[2].hits == 1 && fine_shots() && !W.nan, "two in one place: %d %d %d", W.m[0].hits, W.m[1].hits, W.m[2].hits);
    room(); add(1, 1500, 900, 1e6f); begin(1); a = aim_at(3000, 0, 100); pcg_fire_loaded(&S, &V, &R, PC_GUN_M16HZ, &a, 1, 1); begin(2); pcg_step(&S, &V, &R);
    OK(!W.m[0].hits, "it jumps from a wall");
}
static void box(float x0, float x1) { float* b = W.box[W.n_box++]; b[0] = x0; b[3] = x1; b[1] = -400; b[4] = 400; b[2] = -10; b[5] = 500; }
static void test_laser(void)
{
    const int g = PC_GUN_BOLTACTION;
    room(); for (int i = 0; i < 7; i++) add(1 + (uint32_t)i, 800 + 250 * (float)i, 0, 1e6f);
    begin(1); pcg_aim a = aim_at(1000, 0, 95); a.muzzle[1] = 0; a.muzzle[2] = 95; a.aim[1] = 0; a.aim[2] = 95; a.hits = 0; a.aim[0] = 9000;
    pcg_fire(&S, &V, &R, g, PC_BULLET_ZAP, &a, 1); float want = 600;
    for (int i = 0; i < 7; i++) { OK(W.m[i].hits == (i < 5), "laser: man %d hit %d times", i, W.m[i].hits); if (i < 5) OK(fabsf(W.m[i].took[0] - want) < 0.05f, "man %d took %g, not %g", i, (double)W.m[i].took[0], (double)want); want *= 0.85f; }
    pcg_step(&S, &V, &R); int beams = 0; for (int i = 0; i < S.n_shot; i++) if (S.shot[i].kind == PC_SHOT_BEAM) { beams++; OK(S.shot[i].b[0] > 1750 && S.shot[i].b[0] < 1850 && S.shot[i].object == 5, "it ends at %g on %u", (double)S.shot[i].b[0], S.shot[i].object); } OK(beams == 1, "%d beams", beams);
    /* thin things, a thick one, five thin ones */
    static const struct { float thick; int n, through; } t[] = { { 20, 1, 1 }, { 39, 1, 1 }, { 60, 1, 0 }, { 400, 1, 0 }, { 20, 4, 1 } };
    for (int k = 0; k < 5; k++) {
        room(); for (int i = 0; i < t[k].n; i++) box(500 + 100 * (float)i, 500 + 100 * (float)i + t[k].thick); add(1, 1400, 0, 1e6f); begin(1);
        pcg_fire(&S, &V, &R, g, PC_BULLET_ZAP, &a, 1);
        OK(W.m[0].hits == t[k].through, "%d walls of %g cm: the man behind was hit %d times", t[k].n, (double)t[k].thick, W.m[0].hits);
    }
    room(); box(700, 720); add(1, 733, 0, 1e6f); add(2, 1400, 0, 1e6f); begin(1); pcg_fire(&S, &V, &R, g, PC_BULLET_ZAP, &a, 1);
    OK(W.m[0].hits <= 1 && W.m[1].hits == 1, "somebody leans on the wall: %d %d", W.m[0].hits, W.m[1].hits);
    /* Pinball: off the wall to somebody it could not see; each man once */
    room(); add(1, 1500, 900, 1e6f); add(2, 700, -900, 1e6f); begin(1); a = aim_at(3000, 0, 200); pcg_fire(&S, &V, &R, g, PC_BULLET_PINBALL, &a, 1); pcg_step(&S, &V, &R);
    OK(W.m[0].hits == 1 && W.m[1].hits == 1 && count(PC_SHOT_BEAM) >= 3 && count(PC_SHOT_BEAM) <= 5 && fine_shots(), "laser pinball: %d %d, %d legs", W.m[0].hits, W.m[1].hits, count(PC_SHOT_BEAM));
    room(); begin(1); a = aim_at(3000, 0, 200); pcg_fire(&S, &V, &R, g, PC_BULLET_TRIPWIRE, &a, 1); a = aim_at(3000, 500, 200); pcg_fire(&S, &V, &R, g, PC_BULLET_TRIPWIRE, &a, 1); pcg_step(&S, &V, &R);
    OK(count(PC_SHOT_FENCE) == 1, "laser tripwire: %d fences", count(PC_SHOT_FENCE));
}
static void test_ball(void)
{
    const int g = PC_GUN_COLERAY; double burst[5]; float took[5][3];
    for (int k = 0; k < 5; k++) {
        room(); add(1, 2000, 300, 1e6f); add(2, 1700, -500, 1e6f); add(3, 2400, 0, 1e6f); add(4, 2000, 1400, 1e6f); add(5, 2100, -600, 1e6f);
        float* b = W.box[W.n_box++]; b[0] = 1800; b[1] = -420; b[2] = 0; b[3] = 2400; b[4] = -400; b[5] = 400;        /* the fifth is behind it */
        double t = 1; const double dt = 1.0 / kFps[k]; begin(t);
        pcg_aim a = aim_at(2000, 0, 0); OK(a.hits && !a.under.enemy, "aims at the ground");
        pcg_fire(&S, &V, &R, g, PC_BULLET_ZAP, &a, t); pcg_step(&S, &V, &R); burst[k] = 0;
        float before[3] = { 0, 0, 0 };
        for (int i = 0; i < 4 * kFps[k]; i++) {
            const int was = S.orb[0].live; for (int j = 0; j < 3; j++) before[j] = W.m[j].hp;
            t += dt; begin(t); pcg_step(&S, &V, &R); OK(fine_shots() && !W.nan, "a number that is none");
            if (was && !S.orb[0].live) { burst[k] = S.orb[0].dies; for (int j = 0; j < 3; j++) took[k][j] = before[j] - W.m[j].hp; }
        }
        const float X[3] = { 2000, 0, 90 };
        for (int j = 0; j < 3; j++) OK(pcg_apart(W.m[j].at, X) < 75, "ball at %d fps: man %d ends %g cm away", kFps[k], j, (double)pcg_apart(W.m[j].at, X));
        OK(W.m[3].at[1] == 1400 && !W.m[3].hits, "somebody 14 m away was dragged");
        OK(W.m[4].at[1] == -600 && !W.m[4].hits, "somebody behind a wall was dragged (%g)", (double)W.m[4].at[1]);
        OK(fabs(burst[k] - burst[0]) < 1e-9 && fabs(burst[k] - 1 - (1950 / 1600.0 + 0.9)) < 0.03, "it bursts at %g", burst[k] - 1);
        for (int j = 0; j < 3; j++) OK(took[k][j] > 380 && took[k][j] <= 432 && fabsf(took[k][j] - took[0][j]) < 14, "the burst at %d fps: man %d took %g (at 30: %g)", kFps[k], j, (double)took[k][j], (double)took[0][j]);
        OK(S.n_burst == 1 && !pcg_busy(&S), "bursts %u, busy %d", S.n_burst, pcg_busy(&S));
    }
    /* what it takes while it drags is by the second, not by the frame: a man in the core for the whole time, 70 others too */
    for (int k = 0; k < 3; k++) {
        room(); R.w[g].ball_hold = 4; for (int i = 0; i < 64; i++) add(1 + (uint32_t)i, 1500 + 10 * (float)(i % 8), 10 * (float)(i / 8), 1e6f);
        double t = 1; const double dt = 1.0 / kFps[k]; begin(t); pcg_aim a = aim_at(1500, 700, 0); pcg_fire(&S, &V, &R, g, PC_BULLET_ZAP, &a, t);
        while (t < 5) { t += dt; begin(t); pcg_step(&S, &V, &R); }
        for (int i = 0; i < 64; i++) OK(1e6f - W.m[i].hp >= 120 && 1e6f - W.m[i].hp <= 170, "dragged for 4 s at %d fps: man %d lost %g", kFps[k], i, (double)(1e6f - W.m[i].hp));
    }
    /* open sky: it bursts after its life. Tripwire: it stands four times as long. Pinball: off a wall towards somebody */
    room(); W.n_wall = 1; begin(1); pcg_aim a = aim_at(3000, 0, 2000); OK(!a.hits, "open sky"); pcg_fire(&S, &V, &R, g, PC_BULLET_ZAP, &a, 1); for (double t = 1; t < 3.4; t += 0.02) { begin(t); pcg_step(&S, &V, &R); } OK(S.orb[0].live, "gone too early"); begin(3.52); pcg_step(&S, &V, &R); OK(!S.orb[0].live && S.n_burst == 1, "it never bursts");
    room(); begin(1); a = aim_at(1000, 0, 0); pcg_fire(&S, &V, &R, g, PC_BULLET_TRIPWIRE, &a, 1); for (double t = 1; t < 4.9; t += 0.02) { begin(t); pcg_step(&S, &V, &R); } OK(S.orb[0].live && S.orb[0].held, "the tripwire ball is gone"); begin(5.4); pcg_step(&S, &V, &R); OK(!S.orb[0].live, "the tripwire ball stays");
    room(); add(1, 700, 900, 1e6f); begin(1); a = aim_at(1200, -1500, 200); pcg_fire(&S, &V, &R, g, PC_BULLET_PINBALL, &a, 1); for (double t = 1; t < 6; t += 0.02) { begin(t); pcg_step(&S, &V, &R); } OK(S.n_bounce >= 1 && S.n_burst == 1 && W.m[0].hits > 0, "the pinball ball: %u bounces, he met it %d times", S.n_bounce, W.m[0].hits);
    /* the full list: more balls than there is room for */
    room(); begin(1); for (int i = 0; i < 9; i++) { a = aim_at(1000 + 50 * (float)i, 0, 0); pcg_fire(&S, &V, &R, g, PC_BULLET_TRIPWIRE, &a, 1); } pcg_step(&S, &V, &R); OK(count(PC_SHOT_BALL) == PCG_ORBS, "%d balls", count(PC_SHOT_BALL));
}
static void test_scope(void)
{
    pcg_rules r; pcg_defaults(&r);
    for (int k = 0; k < 5; k++) {
        float at = 0, z = 1, was = 1; const double dt = 1.0 / kFps[k]; double t = 0;
        while (z < 4) { z = pcg_scope_step(&at, &r.w[PC_GUN_BOLTACTION], 1, dt); t += dt; OK(z >= was && z <= 4.0001f, "zoom %g after %g", (double)z, (double)was); was = z; if (t > 1) break; }
        OK(t < 0.16 + dt + 1e-6 && t >= 0.16 - 1e-6, "in the scope after %g s at %d fps", t, kFps[k]);
        t = 0; while (z > 1 && t < 1) { z = pcg_scope_step(&at, &r.w[PC_GUN_BOLTACTION], 0, dt); t += dt; } OK(z == 1 && t < 0.08 + dt + 1e-6, "out of it after %g s", t);
    }
    float at = 0; OK(pcg_scope_step(&at, &r.w[PC_GUN_SHORT_FUSE], 1, 1) == 1 && pcg_scope_step(&at, &r.w[PC_GUN_BOLTACTION], 1, 0) == 1 && pcg_scope_step(&at, &r.w[PC_GUN_BOLTACTION], 1, NAN) == 1, "zoom without a scope or a time");
    at = NAN; const float z = pcg_scope_step(&at, &r.w[PC_GUN_BOLTACTION], 1, 0.01); OK(z >= 1 && z <= 4, "%g", (double)z);
}
/* every gun with every bullet, aimed anywhere: at himself, into the ground, at nothing; people on top of each other and inside the walls */
static void test_anything(void)
{
    uint32_t seed = 77; uint32_t most = 0;
    for (int round = 0; round < 400; round++) {
        room(); if (round & 1) box(900, 900 + 300 * pcg_random(&seed)); if (round & 2) W.n_wall = 0;
        const int men = (int)(70 * pcg_random(&seed)); for (int i = 0; i < men; i++) { add(1 + (uint32_t)i, 4000 * pcg_random(&seed) - 500, round & 4 ? 0 : 3000 * pcg_random(&seed) - 1500, 50 + 3000 * pcg_random(&seed)); if (round & 8) W.m[i].at[2] = 600 * pcg_random(&seed); }
        if (round % 5 == 0) for (int i = 0; i < men; i++) memcpy(W.m[i].at, W.m[0].at, 12);
        double t = 1;
        for (int i = 0; i < 150; i++) {
            const double dt = i % 17 == 0 ? 0 : 0.002 + 0.06 * (double)pcg_random(&seed) * (double)pcg_random(&seed); t += dt; begin(t);
            if (pcg_random(&seed) < 0.4f) {
                pcg_aim a = aim_at(4000 * pcg_random(&seed) - 300, 3000 * pcg_random(&seed) - 1500, 500 * pcg_random(&seed) - 100);
                const int how = (int)(8 * pcg_random(&seed)); if (how == 0) { memcpy(a.aim, a.muzzle, 12); } if (how == 1) memset(a.ahead, 0, 12), a.ahead[2] = 1; if (how == 2 && men) { memcpy(a.muzzle, W.m[0].at, 12); } if (how == 3) a.wide = 5; if (how == 4) a.aim[1] = NAN, a.hits = 0;
                const int g = 1 + (int)(4 * pcg_random(&seed)) % 4, b = (int)(3 * pcg_random(&seed)) % 3; const double at = t - dt * (double)pcg_random(&seed);
                if (g == PC_GUN_M16HZ && how & 1) pcg_fire_loaded(&S, &V, &R, g, &a, how == 5 ? NAN : pcg_random(&seed), at); else pcg_fire(&S, &V, &R, g, b, &a, at);
            }
            pcg_step(&S, &V, &R);
            OK(fine_shots() && !W.nan && S.n_shot <= PC_SHOTS_MAX, "round %d step %d: a number that is none (%d)", round, i, W.nan);
            for (int k = 0; k < S.n_shot; k++) OK(S.shot[k].power >= 0 && S.shot[k].power <= 1 && S.shot[k].size >= 0 && S.shot[k].size <= 5000, "power %g size %g of kind %d", (double)S.shot[k].power, (double)S.shot[k].size, S.shot[k].kind);
        }
        if (S.next_id > most) most = S.next_id;
        begin(t + 100); pcg_step(&S, &V, &R); begin(t + 200); pcg_step(&S, &V, &R); OK(!pcg_busy(&S), "round %d: something never ends", round);
    }
}
/* the ring is a promise. Cole at 0 0, the camera as measured in the game (209 cm behind his shoulder, 68 to the right, 8 up; 1410 pixels to
 * the radian at 1280x720), things in the way at 0.3, 1, 2 and 4 m from the barrel */
static int s_shots, s_straight, s_round, s_behind, s_corner; static float s_off_most;
static void look(float yaw, float pitch, int bullet, const char* what)
{
    const float f[3] = { cosf(yaw) * cosf(pitch), sinf(yaw) * cosf(pitch), sinf(pitch) }, r[3] = { sinf(yaw), -cosf(yaw), 0 };
    const float u[3] = { r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2], r[0] * f[1] - r[1] * f[0] };
    pcg_aim a; memset(&a, 0, sizeof a);
    float eye[3] = { 0, 0, 145 }, to[3]; pcg_mad(eye, eye, f, -209); pcg_mad(eye, eye, r, 68); pcg_mad(eye, eye, u, 8);
    if (eye[2] < 5) return;
    for (int i = 0; i < W.n_box; i++) { const float* q = W.box[i]; if (eye[0] > q[0] && eye[0] < q[3] && eye[1] > q[1] && eye[1] < q[4] && eye[2] > q[2] && eye[2] < q[5]) return; }
    memcpy(a.ahead, f, 12); pcg_mad(to, eye, f, 10000); a.hits = ray(0, eye, to, 0, &a.under); memcpy(a.aim, a.hits ? a.under.at : to, 12);
    a.muzzle[2] = 145; pcg_mad(a.muzzle, a.muzzle, f, 55); pcg_mad(a.muzzle, a.muzzle, r, 18);
    a.eyes[2] = 165; a.has_eyes = 1;
    pcg_hit h; const int barrel = pcg_blocked(&V, a.muzzle, a.aim, &a.under, &h), eyes = pcg_blocked(&V, a.eyes, a.aim, &a.under, &h);
    const uint32_t bent = S.n_bent, cover = S.n_cover; S.n_shot = 0;
    S.now = 5; pcg_fire(&S, &V, &R, PC_GUN_SHORT_FUSE, bullet, &a, 5);
    const pc_shot *e = 0, *first = 0; for (int i = 0; i < S.n_shot; i++) if (S.shot[i].kind == PC_SHOT_TRACER) { if (!first) first = &S.shot[i]; e = &S.shot[i]; }
    s_shots++;
    OK(e && fine_shots(), "%s: no shot", what); if (!e) return;
    float d[3]; pcg_sub(d, e->b, eye); const float z = pcg_dot(d, f), off = z > 1 ? sqrtf(pcg_dot(d, r) * pcg_dot(d, r) + pcg_dot(d, u) * pcg_dot(d, u)) / z * 1410 : 9999;
    if (!barrel || !eyes) {
        if (off > s_off_most) s_off_most = off;
        OK(off < 5, "%s, yaw %.3f pitch %.3f: %.0f pixels off (barrel %d, eyes %d)", what, yaw, pitch, off, barrel, eyes);
        if (!barrel) { s_straight++; OK(first == e && S.n_bent == bent && S.n_cover == cover, "%s: bent for nothing", what); }
        else {
            s_round++; OK(first != e && S.n_bent == bent + 1 && pcg_apart(first->b, e->a) < 0.01f && e->n && !first->n, "%s: not one bend", what);
            OK(fabsf(e->start - pcg_apart(first->a, first->b) / first->speed) < 0.001f, "%s: the second part begins at %.3f", what, e->start);
            OK(!pcg_blocked(&V, e->a, e->b, &a.under, &h), "%s: from the bend on it is blocked", what);
            if (pcg_apart(first->a, first->b) > 1 && ray(0, first->a, first->b, 0, &h)) s_corner++;
        }
    } else {
        s_behind++; OK(first == e && S.n_cover == cover + 1 && !ray(0, a.muzzle, (const float[3]){ e->b[0] - e->dir[0], e->b[1] - e->dir[1], e->b[2] - e->dir[2] }, 0, &h), "%s: through his cover", what);
    }
}
static void test_promise(void)
{
    static const float far_[4] = { 30, 100, 200, 400 }; char what[80];
    for (int f = 0; f < 4; f++) for (int thick = 0; thick < 2; thick++) for (int bullet = 0; bullet < PC_BULLET_COUNT; bullet++) {
        const float x = 55 + far_[f], x1 = x + (thick ? 300.0f : 20.0f);
        for (int kind = 0; kind < 4; kind++) for (int e = -4; e <= 4; e++) {
            room(); add(1, 1500, 0, 1e9f); begin(5); const float at = (float)e * 25.0f;
            if (kind == 0) { const float q[6] = { x, at, 0, x1, 1400, 600 }; memcpy(W.box[W.n_box++], q, 24); }              /* on the left */
            else if (kind == 1) { const float q[6] = { x, -1400, 0, x1, at, 600 }; memcpy(W.box[W.n_box++], q, 24); }       /* on the right */
            else if (kind == 2) { const float q[6] = { x, -1400, 0, x1, 1400, 140 + at * 0.4f }; memcpy(W.box[W.n_box++], q, 24); }      /* a low wall, 100 to 180 cm */
            else { const float q[3][6] = { { x, at + 50, 0, x1, 1400, 600 }, { x, -1400, 0, x1, at - 50, 600 }, { x, at - 50, 210, x1, at + 50, 600 } }; memcpy(W.box, q, sizeof q); W.n_box = 3; }      /* a door */
            static const char* const name[4] = { "edge on the left", "edge on the right", "low wall", "door" };
            snprintf(what, sizeof what, "%s at %.1f m, %s, %g, bullet %d", name[kind], far_[f] / 100, thick ? "thick" : "thin", at, bullet);
            for (int i = -14; i <= 14; i++) for (int k = -3; k <= 2; k++) look((float)i * 0.045f, (float)k * 0.07f, bullet, what);
        }
    }
    /* the ring on somebody's head, his shoulder nearer to the barrel: the head counts; somebody else in front of him catches it */
    room(); add(1, 1500, 0, 1e6f); begin(5); pcg_aim o = aim_at(1500, 0, 120); OK(o.under.enemy, "the ring is on him"); o.under.head = 1; o.aim[2] += 30; memcpy(o.under.at, o.aim, 12); o.aim[0] += 40; o.under.at[0] += 40;
    pcg_hit g; pcg_way y; pcg_trace(&S, &V, &o, 10000, &g, &y); OK(g.head && pcg_apart(y.end, o.aim) < 0.01f, "his own shoulder caught it");
    add(2, 800, -8, 1e6f); pcg_trace(&S, &V, &o, 10000, &g, &y); OK(g.enemy && g.object == 2 && !y.bent, "went through somebody (%u)", g.object);
    OK(!W.nan, "a bad number");
    printf("the ring's promise: %d shots; %d straight, %d round an edge (%d touch its corner), %d into his cover; most off the ring %.2f pixels\n", s_shots, s_straight, s_round, s_corner, s_behind, (double)s_off_most);
}
/* the three other guns round an edge: the barrel is behind it, his eyes and the camera are not */
static void test_round(void)
{
    for (int g = PC_GUN_M16HZ; g < PC_GUN_COUNT; g++) for (int later = 0; later < 2; later++) {
        room(); add(1, 1500, 0, 1e6f); begin(1);
        const float q[6] = { 200, -1400, 0, 500, -8, 600 }; memcpy(W.box[W.n_box++], q, 24);
        pcg_aim a; memset(&a, 0, sizeof a); a.muzzle[0] = 60; a.muzzle[1] = -30; a.muzzle[2] = 140; a.eyes[2] = 165; a.eyes[1] = 5; a.has_eyes = 1; a.ahead[0] = 1;
        a.aim[0] = 1465; a.aim[2] = 100; a.hits = 1; a.under.enemy = 1; a.under.object = 1; memcpy(a.under.at, a.aim, 12); a.under.n[0] = -1;
        pcg_hit h; OK(pcg_blocked(&V, a.muzzle, a.aim, &a.under, &h) == 1 && !pcg_blocked(&V, a.eyes, a.aim, &a.under, &h), "gun %d: not the case meant", g);
        S.later = later;
        if (g == PC_GUN_M16HZ) pcg_fire_loaded(&S, &V, &R, g, &a, 1, 1); else pcg_fire(&S, &V, &R, g, PC_BULLET_ZAP, &a, 1);
        S.later = 0;
        if (later) { OK(W.m[0].hits == 0, "gun %d: hurt too early", g); begin(1.016); pcg_land(&S, &V); }
        for (double t = 1.016; t < 6; t += 0.016) { begin(t); pcg_step(&S, &V, &R); OK(fine_shots() && !W.nan, "gun %d: a bad number", g); }
        OK(W.m[0].hits > 0 && S.n_bent == 1 && !S.n_cover, "gun %d later %d: %d hits, bent %u, cover %u", g, later, W.m[0].hits, S.n_bent, S.n_cover);
    }
}
/* fired while nobody may be hurt, hurt in the next frame: the same as at once, only later */
static void test_later(void)
{
    for (int b = 0; b < PC_BULLET_COUNT; b++) {
        float hp[2]; int kinds[2][16], what[2] = { 0, 0 }, trace[2] = { 0, 0 };
        for (int late = 0; late < 2; late++) {
            room(); memset(kinds[late], 0, sizeof kinds[late]);
            W.m[0] = (man){ .key = 7, .at = { 1000, 0, 95 }, .hp = 20 }; W.n = 1;
            pcg_foe f = { 7, { 1000, 0, 95 } }; pcg_begin(&S, 1.0, &f, 1);
            pcg_aim a; memset(&a, 0, sizeof a); a.muzzle[2] = 95; a.aim[0] = 1000; a.aim[2] = 95; a.ahead[0] = 1;
            S.later = late;
            pcg_fire(&S, &V, &R, PC_GUN_SHORT_FUSE, b, &a, 1.0);
            S.later = 0;
            if (late) { OK(W.m[0].hits == 0, "bullet %d: hurt too early", b); pcg_begin(&S, 1.016, &f, 1); pcg_land(&S, &V); OK(!S.n_late && !S.later, "bullet %d: %d left", b, S.n_late); }
            for (int k = 0; k < 30; k++) { pcg_step(&S, &V, &R); pcg_begin(&S, 1.016 + 0.004 * k, &f, 1); }
            for (int i = 0; i < S.n_shot; i++) { kinds[late][S.shot[i].kind & 15]++; if (S.shot[i].kind == PC_SHOT_HIT) what[late] |= S.shot[i].what; if (S.shot[i].kind == PC_SHOT_TRACER) trace[late] |= S.shot[i].what; }
            hp[late] = W.m[0].hp;
            OK(!W.nan, "bullet %d: a bad number", b);
        }
        OK(hp[0] == hp[1] && what[0] == what[1] && trace[0] == trace[1] && !memcmp(kinds[0], kinds[1], sizeof kinds[0]), "bullet %d late: health %f and %f, what %X %X, tracer %X %X", b, hp[0], hp[1], what[0], what[1], trace[0], trace[1]);
        OK(b == PC_BULLET_PINBALL || (what[1] & PC_HIT_DEFEATED), "bullet %d: he should be down (%X)", b, what[1]);
    }
    room(); W.m[0] = (man){ .key = 7, .at = { 1000, 0, 95 }, .hp = 1e9f }; W.n = 1; S.now = 1;      /* more than there is room for: nothing is written past the end */
    pcg_aim a; memset(&a, 0, sizeof a); a.muzzle[2] = 95; a.aim[0] = 1000; a.aim[2] = 95; a.ahead[0] = 1;
    S.later = 1; for (int i = 0; i < 100; i++) pcg_fire(&S, &V, &R, PC_GUN_SHORT_FUSE, PC_BULLET_ZAP, &a, 1.0);
    OK(S.n_late == PCG_LATE, "%d wait", S.n_late); pcg_land(&S, &V); OK(W.m[0].hits == PCG_LATE, "%d hits", W.m[0].hits);
}
/* the camera comes in: slowing down, from a far view; the first shot waits, never longer than PCG_COME */
static void test_come(void)
{
    static const double fps[] = { 30, 60, 144, 300 };
    for (int f = 0; f < 4; f++) for (int speed = 0; speed < 5; speed++) {
        const double dt = 1 / fps[f], k = speed == 4 ? 0 : 10.0 * (1 << speed); pcg_come c; memset(&c, 0, sizeof c);
        double went = -1, left = 0;
        for (int i = 0; i < 400 && went < 0; i++) {
            const double t = i * dt, far_ = speed == 4 ? 0 : 250.0 * exp(-k * t); const float o[3] = { (float)(-150.0 - far_), 40, 20 };
            if (pcg_come_step(&c, 5 + t, dt, 1, o, 1.4f)) { went = t; left = far_ * 1.4; }
        }
        OK(went >= 0 && went <= PCG_COME + dt, "%.0f fps, speed %.0f: waited %.3f s", fps[f], k, went);
        if (speed == 4) OK(went <= PCG_STILL + 2 * dt, "%.0f fps: the camera is there and it waits %.3f s", fps[f], went);
        else OK(went > 0.001, "%.0f fps, speed %.0f: did not wait", fps[f], k);
        if (k >= 40) OK(left < 25, "%.0f fps, speed %.0f: %.0f pixels are left", fps[f], k, left);
        const float o[3] = { 900, 0, 0 };                /* once there: a jerk does not close it again; L1 up and down does */
        OK(pcg_come_step(&c, 9, dt, 1, o, 1.4f) == 1, "closed again"); OK(!pcg_come_step(&c, 9.1, dt, 0, o, 1.4f) && !pcg_come_step(&c, 9.2, dt, 1, o, 1.4f), "open at once");
    }
    for (int f = 0; f < 4; f++) {                        /* it starts slowly: 200 cm in 0.25 s, slow at both ends */
        const double dt = 1 / fps[f]; pcg_come c; memset(&c, 0, sizeof c); double went = -1;
        for (int i = 0; i < 400 && went < 0; i++) { const double t = i * dt, u = t < 0.25 ? t / 0.25 : 1; const float o[3] = { (float)(-350 + 200 * u * u * (3 - 2 * u)), 40, 20 }; if (pcg_come_step(&c, 5 + t, dt, 1, o, 1.4f)) went = t; }
        OK(went > PCG_COME - dt - 1e-9 && went <= PCG_COME + dt, "%.0f fps, a slow start: waited %.3f s", fps[f], went);
    }
    pcg_come c; memset(&c, 0, sizeof c); const float bad[3] = { NAN, INFINITY, 0 };      /* no camera at all: after PCG_COME */
    OK(!pcg_come_step(&c, 1.0, 0.01, 1, bad, NAN) && !pcg_come_step(&c, 1.1, 0.01, 1, bad, NAN) && pcg_come_step(&c, 1.15, 0.01, 1, bad, NAN), "bad numbers");
    OK(!pcg_come_step(&c, 1.2, 0, 0, bad, 0) && !pcg_come_step(&c, 1.3, 0, 1, bad, 0), "a frame of no time");
}
static void test_files(const char* dir)
{
    pcg_rules r, d; char err[120]; pcg_defaults(&r); pcg_defaults(&d);
    OK(pcg_parse(kPcgWeapon, &r.w[1].rate, "# x\r\nrate = 7 # so\r\n damage=1e9\nspread = nan\nfoo = 1\nrange 5\n", err, sizeof err) == 2 && r.w[1].rate == 7 && r.w[1].damage == 100000 && r.w[1].spread == d.w[1].spread && err[0], "a bad file: %s", err);
    OK(isfinite(r.w[1].damage), "bounds");
    for (int i = 1 - (PC_GUN_COUNT - 1); dir && i < 1 + PC_BULLET_COUNT; i++) {        /* the guns 1 .. (-i), then the bullets */
        const int gun = 1 - i;
        char p[400], t[4000]; snprintf(p, sizeof p, "%s/%s.txt", dir, i > 0 ? kPcgBulletName[i - 1] : kPcgWeaponName[gun]);
        FILE* f = fopen(p, "rb"); OK(f != 0, "no %s", p); if (!f) continue;
        t[fread(t, 1, sizeof t - 1, f)] = 0; fclose(f);
        pcg_defaults(&r);
        if (i > 0) pcg_parse(kPcgBullet, &r.b[i - 1].damage, t, err, sizeof err); else pcg_parse(kPcgWeapon, &r.w[gun].rate, t, err, sizeof err);
        OK(!err[0], "%s: %s", p, err);
        OK(!memcmp(&r, &d, sizeof r), "%s is not what the game has without it", p);
    }
}
int main(int argc, char** argv)
{
    test_trigger(); test_zap(); test_pinball(); test_tripwire(); test_later(); test_come(); test_promise(); test_round(); test_burst_and_load(); test_chain(); test_laser(); test_ball(); test_scope(); test_anything(); test_files(argc > 1 ? argv[1] : 0);
    printf("%s: %d checks, %d wrong\n", s_bad ? "FAIL" : "PASS", s_n, s_bad);
    return s_bad != 0;
}
