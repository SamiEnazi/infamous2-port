/* natives/main/steps_passed.h without the game: a walking clip looked at at 7.5 to 500 frames a second, its segments' lengths and
 * the look's moment uneven; every segment it enters must be told once, in order, forwards and backwards; a small step back of a blend
 * must not become nearly a whole lap. Exit 0 = so. */
#include "../../natives/main/steps_passed.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
using namespace game;
static uint32_t s_r = 7;
static float rnd(float a, float b) { s_r = s_r * 1664525u + 1013904223u; return a + (b - a) * (float)(s_r >> 8) / 16777216.0f; }
int main()
{
    long told = 0, bad = 0, looks = 0, lostByGame = 0;
    for (int t = 0; t < 20000; t++) {
        const int count = 2 + (int)rnd(0, 6.99f);
        float len[16], length = 0;
        for (int j = 0; j < count; j++) length += len[j] = rnd(0.02f, 0.4f);
        while (length < 0.6f) { length = 0; for (int j = 0; j < count; j++) length += len[j] *= 1.5f; }
        const float rate = rnd(0.5f, 1.6f) * (t & 1 ? 1.0f : -1.0f), dt = exp2f(rnd(-9.0f, -2.0f));
        float into = 0;
        auto where = [&](float at) { int j = 0; while (j < count - 1 && at >= len[j]) at -= len[j++]; into = at / len[j]; into = into < 0 ? 0 : into > 1 ? 1 : into; return j; };
        double truth = rnd(0, length);                                    /* unwrapped */
        float at = (float)truth;
        int seg = where(at);
        float in = into;
        for (int f = 0; f < 60; f++) {
            /* what really goes by: fine steps */
            int want[64], nw = 0, now = seg;
            const float wasIn = in;
            double x = truth, step = (double)(rate * dt * rnd(0.6f, 1.4f)) / 4096;
            for (int i = 0; i < 4096; i++) {
                x += step;
                const int j = where((float)(x - floor(x / length) * length));
                if (j != now && nw < 64) want[nw++] = now = j;
            }
            truth = x;
            const float was = at;
            at = (float)(x - floor(x / length) * length);
            const int is = where(at);
            in = into;
            looks++;
            {
                int32_t out[kMostSteps];
                const int n = stepsPassed(seg, wasIn, is, in, count, clipMoved(was, at, length, rate), [&](int32_t j) { return len[j] * rnd(0.9f, 1.1f); }, out);
                bool same = n == nw;
                for (int i = 0; i < n && same; i++) same = out[i] == want[i];
                if (!same && bad++ < 8) printf("count %d dt %.4f rate %.2f: %d -> %d told %d, went by %d\n", count, dt, rate, seg, is, n, nw);
                told += n; lostByGame += nw - (is != seg);
            }
            seg = is;
        }
    }
    /* back over a segment's start by a hair while playing on: that one, not nearly a lap */
    for (int count = 3; count <= 8; count++) for (int s = 0; s < count; s++) {
        int32_t out[kMostSteps];
        const int back = (s + count - 1) % count;
        if (stepsPassed(s, 0.02f, back, 0.97f, count, 0.03f, [](int32_t) { return 0.25f; }, out) != 1 || out[0] != back) bad++;
        if (stepsPassed(s, 0.50f, s, 0.45f, count, 0.03f, [](int32_t) { return 0.25f; }, out) != 0) bad++;
    }
    /* damaged input: never more than there is room for, the segment itself last */
    const float odd[] = {NAN, INFINITY, -INFINITY, 0.0f, 1e30f, 0.3f, -0.3f, 1e-30f};
    for (float m : odd) for (float l : odd) for (float i : odd) for (int a = -2; a < 40; a += 3) for (int count = 0; count < 40; count += 7) {
        int32_t out[kMostSteps];
        const int n = stepsPassed(a, i, 5, l, count, clipMoved(m, l, i, 1.0f), [&](int32_t) { return l; }, out);
        if (n < 0 || n > kMostSteps || (n && out[n - 1] != 5) || (!n && a != 5)) bad++;
    }
    printf("steps: %ld looks, %ld segments told, %ld of them the game would have lost, %ld wrong\n", looks, told, lostByGame, bad);
    return bad != 0;
}
