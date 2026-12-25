/* test_pc_guns.c -- Cole's guns without the game (engine/libs/game/pc_guns_core.h): a room with a floor and walls, enemies who
 * walk, a trigger. The same play at 30, 60, 144 and 300 frames a second must give the same shots, hits and shocks.
 *   gcc -O1 -Wall -Wextra -o work/tmp/test_guns.exe tests/guns/test_pc_guns.c && work/tmp/test_guns.exe [folder with the weapon files] */
#include "../../engine/libs/game/pc_guns_core.h"

static int s_bad, s_n;
#define OK(c, ...) do { s_n++; if (!(c)) { s_bad++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

typedef struct { uint32_t key; float at[3], hp; int hits; } man;
static struct { man m[8]; int n; float wall[8][4]; int n_wall, nan; float box[6][6]; int n_box; } W;        /* box: low corner, high corner */

static int ray(void* u, const float a[3], const float b[3], uint32_t skip, pcg_hit* h)
{
    (void)u;
    if (!pcg_fine(a) || !pcg_fine(b)) W.nan++;
    float best = 2.0f, d[3]; pcg_sub(d, b, a);
    for (int i = 0; i < W.n_wall; i++) {                /* planes n.p = w */
        const float* p = W.wall[i]; const float dn = pcg_dot(d, p), t = fabsf(dn) > 1e-9f ? (p[3] - pcg_dot(a, p)) / dn : -1;
        if (t > 0 && t < best && t <= 1 && dn < 0) { best = t; memset(h, 0, sizeof *h); memcpy(h->n, p, 12); h->object = 0x100u + (uint32_t)i; }
    }
    for (int i = 0; i < W.n_box; i++) {
        const float* q = W.box[i]; float in = 0, out = 2; int side = -1;
        for (int k = 0; k < 3; k++) {
            if (fabsf(d[k]) < 1e-9f) { if (a[k] < q[k] || a[k] > q[k + 3]) out = -1; continue; }
            float t0 = (q[k] - a[k]) / d[k], t1 = (q[k + 3] - a[k]) / d[k]; if (t0 > t1) { const float x = t0; t0 = t1; t1 = x; }
            if (t0 > in) { in = t0; side = k; }
            if (t1 < out) out = t1;
        }
        if (side >= 0 && in < out && in <= 1 && in < best) { best = in; memset(h, 0, sizeof *h); h->n[side] = d[side] > 0 ? -1.0f : 1.0f; h->object = 0x200u + (uint32_t)i; }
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
static const pcg_world V = { 0, ray, hurt, frame };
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
    pcg_foe f[8]; int n = 0;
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
/* fired while nobody may be hurt, hurt in the next frame: the same as at once, only later */
static void test_later(void)
{
    for (int b = 0; b < PC_BULLET_COUNT; b++) {
        float hp[2]; int kinds[2][16], what[2] = { 0, 0 }, trace[2] = { 0, 0 };
        for (int late = 0; late < 2; late++) {
            room(); memset(kinds[late], 0, sizeof kinds[late]);
            W.m[0] = (man){ 7, { 1000, 0, 95 }, 20, 0 }; W.n = 1;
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
    room(); W.m[0] = (man){ 7, { 1000, 0, 95 }, 1e9f, 0 }; W.n = 1; S.now = 1;      /* more than there is room for: nothing is written past the end */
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
    for (int i = 0; dir && i < 1 + PC_BULLET_COUNT; i++) {
        char p[400], t[4000]; snprintf(p, sizeof p, "%s/%s.txt", dir, i ? kPcgBulletName[i - 1] : "short_fuse");
        FILE* f = fopen(p, "rb"); OK(f != 0, "no %s", p); if (!f) continue;
        t[fread(t, 1, sizeof t - 1, f)] = 0; fclose(f);
        pcg_defaults(&r);
        if (i) pcg_parse(kPcgBullet, &r.b[i - 1].damage, t, err, sizeof err); else pcg_parse(kPcgWeapon, &r.w[1].rate, t, err, sizeof err);
        OK(!err[0], "%s: %s", p, err);
        OK(!memcmp(&r, &d, sizeof r), "%s is not what the game has without it", p);
    }
}
int main(int argc, char** argv)
{
    test_trigger(); test_zap(); test_pinball(); test_tripwire(); test_later(); test_come(); test_promise(); test_files(argc > 1 ? argv[1] : 0);
    printf("%s: %d checks, %d wrong\n", s_bad ? "FAIL" : "PASS", s_n, s_bad);
    return s_bad != 0;
}
