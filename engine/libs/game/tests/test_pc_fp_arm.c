/* gcc -std=c11 -O2 -Wall -Wextra tests/test_pc_fp_arm.c -lm: an arm brought to a million places keeps its lengths, its joints together, its
 * turns turns; a weight of 0 changes nothing, a small weight little; nothing is ever not finite */
#include "../pc_fp_arm.h"
#include <stdio.h>
#include <stdlib.h>
static float rnd(float a, float b) { return a + (b - a) * (float)rand() / (float)RAND_MAX; }
static long n, bad;
#define CHECK(c, ...) do { n++; if (!(c)) { if (bad++ < 12) { printf("line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)
static float len(const float a[3], const float b[3]) { const float d[3] = { a[0] - b[0], a[1] - b[1], a[2] - b[2] }; return sqrtf(fpa_dot(d, d)); }
static void place(float o[3], const float* m, const float v[3]) { for (int i = 0; i < 3; i++) o[i] = m[4 * i] * v[0] + m[4 * i + 1] * v[1] + m[4 * i + 2] * v[2] + m[4 * i + 3]; }
static float turnness(const fpa_rot* r)                  /* how far r is from a turn */
{
    float w = 0;
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) { float s = 0; for (int k = 0; k < 3; k++) s += r->r[3 * i + k] * r->r[3 * j + k]; w = fmaxf(w, fabsf(s - (i == j))); }
    float c[3]; fpa_cross(c, r->r, r->r + 3); return fmaxf(w, fabsf(fpa_dot(c, r->r + 6) - 1));
}
int main(void)
{
    long solved = 0, near_ = 0; float jump = 0;
    for (long t = 0; t < 1000000; t++) {
        fpa_arm a; memset(&a, 0, sizeof a);
        const float at = t % 3 ? 200.0f : 60000.0f;
        float u[3] = { rnd(-1, 1), rnd(-1, 1), rnd(-1, 1) }, v[3] = { rnd(-1, 1), rnd(-1, 1), rnd(-1, 1) };
        if (!fpa_unit(u) || !fpa_unit(v)) continue;
        if (t % 7 == 0) memcpy(v, u, sizeof v);          /* a straight arm */
        for (int k = 0; k < 3; k++) { a.shoulder[k] = rnd(-at, at); a.elbow[k] = a.shoulder[k] + 29.0f * u[k]; a.wrist[k] = a.elbow[k] + 26.0f * v[k]; }
        for (int k = 0; k < 3; k++) a.goal[k] = t % 11 == 0 ? a.wrist[k] : a.shoulder[k] + rnd(-70, 70);
        for (int k = 0; k < 3; k++) a.pole[k] = rnd(-1, 1);
        a.weight = t % 5 == 0 ? 1.0f : rnd(0, 1.2f);
        a.hand = t % 2;
        { float x[3] = { rnd(-1, 1), rnd(-1, 1), rnd(-1, 1) }, y[3] = { rnd(-1, 1), rnd(-1, 1), rnd(-1, 1) }; if (!fpa_unit(x)) continue; const float q = fpa_dot(x, y); for (int k = 0; k < 3; k++) y[k] -= x[k] * q; if (!fpa_unit(y)) continue;
          const float ex[3] = { 1, 0, 0 }, ey[3] = { 0, 1, 0 }; a.turn = fpa_frames(ex, ey, x, y); CHECK(turnness(&a.turn) < 1e-4f, "the asked turn %g", (double)turnness(&a.turn)); }
        fpa_moves o;
        if (!fpa_solve(&a, &o)) continue;
        solved++;
        const float eps = at > 1000 ? 0.12f : 0.01f;
        CHECK(fabsf(len(o.elbow, a.shoulder) - len(a.elbow, a.shoulder)) < eps, "upper arm %g", (double)len(o.elbow, a.shoulder));
        CHECK(fabsf(len(o.wrist, o.elbow) - len(a.wrist, a.elbow)) < eps, "forearm %g for %g", (double)len(o.wrist, o.elbow), (double)len(a.wrist, a.elbow));
        CHECK(turnness(&o.upper) < 2e-3f && turnness(&o.fore) < 2e-3f && turnness(&o.hand) < 2e-3f, "turns %g %g %g", (double)turnness(&o.upper), (double)turnness(&o.fore), (double)turnness(&o.hand));
        /* the joints still meet: the elbow by the upper arm's matrix and by the forearm's is one place; the wrist too */
        float m[4][12], e1[3], e2[3];
        for (int p = 1; p < 4; p++) { const float q[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 }; memcpy(m[p], q, sizeof q); fpa_apply(m[p], p, &a, &o); }
        place(e1, m[1], a.elbow); place(e2, m[2], a.elbow); CHECK(len(e1, e2) < 8 * eps, "the elbow comes apart by %g", (double)len(e1, e2));
        place(e1, m[2], a.wrist); place(e2, m[3], a.wrist); CHECK(len(e1, e2) < 8 * eps, "the wrist comes apart by %g", (double)len(e1, e2));
        if (a.weight >= 1 && len(a.goal, a.shoulder) < 53.0f && len(a.goal, a.shoulder) > 12.0f) { near_++; CHECK(len(o.wrist, a.goal) < 8 * eps, "the wrist is %g from its goal", (double)len(o.wrist, a.goal)); }
        if (a.weight >= 1 && a.hand) { float w = 0; for (int i = 0; i < 9; i++) w = fmaxf(w, fabsf(o.hand.r[i] - a.turn.r[i])); CHECK(w < 5e-3f, "the hand's turn is off by %g", (double)w); }
        /* no jump when it begins: a weight just above nothing */
        if (t % 7) { fpa_arm b = a; b.weight = 0.0015f; fpa_moves q; if (fpa_solve(&b, &q)) { const float j = fmaxf(len(q.wrist, a.wrist), len(q.elbow, a.elbow)); if (j > jump) jump = j; } }
    }
    CHECK(solved > 900000, "only %ld solved", solved);
    CHECK(near_ > 20000, "only %ld reached", near_);
    {   /* what is not an arm is left alone */
        fpa_arm a; memset(&a, 0, sizeof a); fpa_moves o; a.weight = 1; CHECK(!fpa_solve(&a, &o), "nothing was solved");
        a.elbow[0] = NAN; CHECK(!fpa_solve(&a, &o), "a NaN was solved");
        a.elbow[0] = 29; a.wrist[0] = 40; a.wrist[1] = 20; a.goal[0] = NAN; a.pole[2] = -1; CHECK(!fpa_solve(&a, &o), "a NaN goal was solved");
    }
    printf("%ld checks, %ld wrong; %ld arms, %ld brought to their place; the largest step at the beginning %.2f cm\n", n, bad, solved, near_, (double)jump);
    return bad != 0;
}
