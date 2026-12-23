/* test_pc_fx_screen.c -- pc_fx_screen (an emitter's box on the screen) against rsx_fx_card over its particles one by one:
 * nothing that shows may lie outside, nothing that shows may be called unseen, the class may not turn a sharp emitter soft.
 *   clang -std=gnu17 -O2 -msse4.1 -I ../../../include test_pc_fx_screen.c -o t -lm     Exit 0 = passed. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../pc_fx_screen.h"

static uint32_t s_rng = 7;
static float rnd(float a, float b) { s_rng = s_rng * 1664525u + 1013904223u; return a + (b - a) * (float)(s_rng >> 8) / 16777216.0f; }
static uint32_t ri(uint32_t n) { return (uint32_t)rnd(0, (float)n) % n; }
static void wf(uint8_t* p, float f) { uint32_t u; memcpy(&u, &f, 4); p[0] = (uint8_t)(u >> 24); p[1] = (uint8_t)(u >> 16); p[2] = (uint8_t)(u >> 8); p[3] = (uint8_t)u; }
static void wh(uint8_t* p, float x) { uint32_t b; memcpy(&b, &x, 4); const uint32_t m = b >> 16 & 0x7FFF, h = m < 0x3880 ? 0 : (m > 0x477F ? 0x7BFF : (b - 0x38000000u) >> 13 & 0x7FFF) | (b >> 16 & 0x8000); p[0] = (uint8_t)(h >> 8); p[1] = (uint8_t)h; }

static void view(rsx_fx_view* v, const float* eye)
{
    memset(v, 0, sizeof *v);
    const float a = rnd(-3.1f, 3.1f), e = rnd(-0.6f, 0.6f), f = rnd(1.0f, 2.5f);
    const float z[3] = { cosf(e) * sinf(a), sinf(e), cosf(e) * cosf(a) }, x[3] = { cosf(a), 0, -sinf(a) };
    const float y[3] = { z[1] * x[2] - z[2] * x[1], z[2] * x[0] - z[0] * x[2], z[0] * x[1] - z[1] * x[0] };
    for (int k = 0; k < 3; k++) { v->m[k][0] = x[k] * f; v->m[k][1] = y[k] * f * 1.78f; v->m[k][2] = z[k]; v->m[k][3] = z[k]; }
    for (int c = 0; c < 4; c++) v->m[3][c] = -(eye[0] * v->m[0][c] + eye[1] * v->m[1][c] + eye[2] * v->m[2][c]);
    v->w = 512; v->h = 288; v->vs[0] = 256; v->vs[1] = -144; v->vt[0] = 256; v->vt[1] = 144; v->sx1 = 512; v->sy1 = 288;
    v->k = 2.5f; v->grid = 0.5f;
    rsx_fx_view_make(v);
}
int main(void)
{
    uint32_t bad = 0, unseen = 0, unseen_true = 0, softer = 0, same = 0, sharper = 0, wild = 0, points = 0;
    const rsx_fx_state st = { 1, 0x03050302u, 0x00010303u, 0x80068006u, 0x01010101u, 1, 0, 0, 1, 0x0203u, 0 };
    if (!rsx_fx_state_ok(&st)) { printf("[FAIL] the test's own blend state\n"); return 1; }
    for (uint32_t t = 0; t < 60000; t++) {
        rsx_fx_view v; float eye[3], at[3];
        for (int k = 0; k < 3; k++) { eye[k] = rnd(-1e5f, 1e5f); }
        view(&v, eye);
        const float away = ri(3) ? rnd(800, 20000) : rnd(0, 1500), r = rnd(20, 900), size = ri(2) ? rnd(2, 60) : rnd(60, 600);
        float d[3], l = 0; for (int k = 0; k < 3; k++) { d[k] = ri(3) ? v.m[k][3] + rnd(-0.7f, 0.7f) : rnd(-1, 1); l += d[k] * d[k]; }
        for (int k = 0; k < 3; k++) at[k] = eye[k] + d[k] / sqrtf(l) * away;
        const uint32_t n = 1 + ri(60);
        rsx_fx_bounds want, got; rsx_fx_bounds_init(&want); rsx_fx_bounds_init(&got);
        pc_fx_box b; memset(&b, 0, sizeof b);
        float lo[3] = { 1e30f, 1e30f, 1e30f }, hi[3] = { -1e30f, -1e30f, -1e30f };
        static float pt[720][2]; uint32_t npt = 0;
        for (uint32_t i = 0; i < n; i++) {
            uint8_t c[36]; memset(c, 0, sizeof c);
            float p[3], u[3], ul = 0; const float s = size * rnd(0.4f, 1.0f);
            for (int k = 0; k < 3; k++) { p[k] = at[k] + rnd(-r, r); u[k] = rnd(-1, 1); ul += u[k] * u[k]; if (p[k] < lo[k]) lo[k] = p[k]; if (p[k] > hi[k]) hi[k] = p[k]; }
            for (int k = 0; k < 3; k++) { wf(c + 4 * k, p[k]); wh(c + 16 + 2 * k, u[k] / sqrtf(ul) * s); }
            wh(c + 22, s);
            rsx_fx_card(&v, c, &want, NULL, NULL);
            for (int q = 0; q < 12; q++) {            /* points of the card, however it is turned (rsx_fx_card's own box is rounded up) */
                float e[3], el = 0; for (int k = 0; k < 3; k++) { e[k] = rnd(-1, 1); el += e[k] * e[k]; }
                for (int k = 0; k < 3; k++) e[k] = p[k] + e[k] / sqrtf(el + 1e-9f) * 0.707f * s;
                const float w = e[0] * v.m[0][3] + e[1] * v.m[1][3] + e[2] * v.m[2][3] + v.m[3][3];
                if (!(w > 10.0f)) continue;
                const float x = 256 + 256 * (e[0] * v.m[0][0] + e[1] * v.m[1][0] + e[2] * v.m[2][0] + v.m[3][0]) / w, y = 144 - 144 * (e[0] * v.m[0][1] + e[1] * v.m[1][1] + e[2] * v.m[2][1] + v.m[3][1]) / w;
                if (x < 0 || y < 0 || x > 512 || y > 288 || npt == 720) continue;
                pt[npt][0] = x; pt[npt++][1] = y;
            }
        }
        for (int k = 0; k < 3; k++) { const float m = 50.0f + 0.71f * size; b.at[k] = 0.5f * (lo[k] + hi[k]); b.half[k] = 0.5f * (hi[k] - lo[k]) + m; }
        b.size = 0.7f * size; b.live = n;
        if (!pc_fx_screen(&b, 1.0f, &v, &got)) { if (bad++ < 9) printf("[FAIL] %u: not known\n", t); continue; }
        const int shows = want.shown || want.wild;
        unseen += !got.shown; unseen_true += !shows;
        uint32_t out = 0;
        for (uint32_t q = 0; q < npt; q++) out += !got.shown || pt[q][0] < got.x0 - 0.05f || pt[q][0] > got.x1 + 0.05f || pt[q][1] < got.y0 - 0.05f || pt[q][1] > got.y1 + 0.05f;
        if (out) { if (bad++ < 9) printf("[FAIL] %u: %u of %u points on the screen outside (shown %u)\n", t, out, npt, got.shown); continue; }
        points += npt;
        if (!shows || !got.shown) continue;
        if (want.wild) { wild++; continue; }
        const int a = rsx_fx_class(&st, 1, &want, 0, 1, 24, 100), c = rsx_fx_class(&st, 1, &got, 0, 1, 24, 100);
        if (a == c) same++; else if (c == RSX_FX_SOFT) softer++; else sharper++;
        if (!(got.area >= 0 && got.area <= 8.0f)) { if (bad++ < 9) printf("[FAIL] %u: area %g\n", t, got.area); }
    }
    /* numbers that are none: never a class made of them */
    static const uint32_t odd[6] = { 0x7FC00000u, 0x7F800000u, 0xFF800000u, 0x7F7FFFFFu, 0xFF7FFFFFu, 0x80000000u };
    for (uint32_t t = 0; t < 20000; t++) {
        const float eye[3] = { 0, 0, 0 }; rsx_fx_view v; view(&v, eye);
        pc_fx_box b = { { rnd(-900, 900), rnd(-900, 900), rnd(-900, 900) }, { 100, 100, 100 }, 50, 20 };
        memcpy((uint8_t*)&b + 4 * ri(7), &odd[ri(6)], 4);
        if (ri(4) == 0) memcpy(&v.m[ri(4)][ri(4)], &odd[ri(3)], 4);
        rsx_fx_bounds g; rsx_fx_bounds_init(&g);
        if (!pc_fx_screen(&b, 1.0f, &v, &g)) continue;
        if (g.shown && !(isfinite(g.x0) && isfinite(g.x1) && isfinite(g.y0) && isfinite(g.y1) && isfinite(g.area) && isfinite(g.big) && isfinite(g.thin))) { if (bad++ < 9) printf("[FAIL] odd %u: %g %g %g %g area %g big %g\n", t, g.x0, g.y0, g.x1, g.y1, g.area, g.big); }
    }
    const uint32_t all = same + softer + sharper;
    printf("%u points looked at; unseen %u of %u truly unseen; class: same %u, sharper %u, softer %u of %u (%u at the camera)\n", points, unseen, unseen_true, same, sharper, softer, all, wild);
    if (softer * 50u > all) { printf("[FAIL] soft too often\n"); bad++; }
    if (!unseen || same * 10u < all * 8u) { printf("[FAIL] of no use\n"); bad++; }
    printf(bad ? "%u checks failed\n" : "all checks passed\n", bad);
    return bad != 0;
}
