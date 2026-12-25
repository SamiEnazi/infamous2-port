/* Along a ledge, hand over hand as the game does it: drawn, one hand never goes past the other, a hand that holds stays where it is, and nothing jumps.   python -I test_pc_blend_run.py --test test_pc_fp_beside.c */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "../pc_fp_climb.h"
static long n, bad;
#define OK(c, ...) do { n++; if (!(c)) { if (bad++ < 20) { printf("WRONG: " __VA_ARGS__); printf("\n"); } } } while (0)
int main(void)
{
    static const fpa_rot one = { { 1, 0, 0, 0, 1, 0, 0, 0, 1 } }; float least = 1e9f, slid = 0.0f, quick = 0.0f, plain = 1e9f;
    for (int fps = 30; fps <= 240; fps *= 2) for (int f = 0; f < 8; f++) for (int way = -1; way <= 1; way += 2) for (int cross = 0; cross < 4; cross++) for (float step = 0.35f; step < 0.8f; step += 0.2f) {
        const float front = 0.8f * (float)f - 3.0f, dt = 1.0f / (float)fps, side[2] = { sinf(front), -cosf(front) }, out[3] = { -cosf(front), -sinf(front), 0 }, stride = 55.0f;
        fpl_hand h[2]; memset(h, 0, sizeof h); float off[2] = { 0, 0 }, was[2][3], drawn[2][3], held[2][3]; int seen = 0, holds[2] = { 0, 0 };
        /* where each of the game's hands holds: the leading one goes first, then the other passes it by a part of the way */
        for (float t = 0.0f; t < 6.0f; t += dt) {
            for (int i = 0; i < 2; i++) {
                const int leads = (way > 0) == (i == 1); const float p = t / step + (leads ? 0.0f : 0.5f), k = floorf(p), u = p - k, s = u < 0.18f ? u / 0.18f : 1.0f;
                const float x = (float)way * ((k + s) * stride + (leads ? 0.0f : -28.0f + 24.0f * (float)cross));
                float at[3] = { 100.0f + side[0] * x, -50.0f + side[1] * x, 300.0f + 5.0f * s * (1.0f - s) }, real[3]; memcpy(real, at, 12);
                if (h[i].set && h[1 - i].set) fpl_beside(&h[i], i, at, was[i], h[1 - i].at, front, dt, &off[i]); else off[i] = 0.0f;
                fpl_step(&h[i], at, &one, out, dt); memcpy(was[i], real, 12);
                OK(h[i].at[0] == h[i].at[0] && fabsf(h[i].at[0]) < 1e5f, "not a number");
                if (seen > 1 && t > 1.0f) {
                    float d = 0; for (int a = 0; a < 3; a++) d += (h[i].at[a] - drawn[i][a]) * (h[i].at[a] - drawn[i][a]); d = sqrtf(d) / dt; if (d > quick) quick = d;
                    const int now = !h[i].goes && s >= 1.0f; if (now && holds[i]) { float e = 0; for (int a = 0; a < 3; a++) e += (h[i].at[a] - held[i][a]) * (h[i].at[a] - held[i][a]); e = sqrtf(e); if (e > slid) slid = e; OK(e < 1.0f, "a hand that holds slid %.1f cm (fps %d, cross %d, way %d)", (double)e, fps, cross, way); }
                    if (now && !holds[i]) memcpy(held[i], h[i].at, 12);
                    holds[i] = now;
                }
                memcpy(drawn[i], h[i].at, 12);
            }
            if (++seen > 1 && t > 1.0f) { const float g = (h[1].at[0] - h[0].at[0]) * side[0] + (h[1].at[1] - h[0].at[1]) * side[1], r = (was[1][0] - was[0][0]) * side[0] + (was[1][1] - was[0][1]) * side[1];
                if (g < least) least = g;
                if (r < plain) plain = r;
                OK(g > 10.0f, "the hands meet: %.1f cm (fps %d, cross %d, way %d, step %.2f, front %.1f, the game's %.1f)", (double)g, fps, cross, way, (double)step, (double)front, (double)r); }
        }
    }
    /* wrong numbers in: never wrong ones out */
    { float off = 0; fpl_hand h; memset(&h, 0, sizeof h); h.set = 1; const float b[3] = { NAN, 1, 2 }, g[3] = { 1, 2, 3 }; float at[3] = { 5, 6, 7 }; fpl_beside(&h, 1, at, g, b, 0.3f, 0.016f, &off); OK(off == off && at[0] == at[0], "NaN comes through"); off = NAN; fpl_beside(&h, 0, at, at, g, 0.3f, 0.016f, &off); OK(off == off && at[0] == at[0], "NaN stays"); }
    printf("%ld checks, %ld wrong; the hands at least %.1f cm apart (the game's %.1f), a holding one slid %.2f cm at most, the quickest %.0f cm/s\n", n, bad, (double)least, (double)plain, (double)slid, (double)quick);
    return bad != 0;
}
