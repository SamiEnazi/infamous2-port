/* The city's rates (natives/main/city_rates.h) on their own: clang++ -std=c++20 -O1 -I natives/main tests/city_rates_test.cpp */
#include <stdio.h>
#include "city_rates.h"
using namespace game;
static int bad;
#define CHECK(x, ...) do { if (!(x)) { bad++; printf("FAIL %s: ", #x); printf(__VA_ARGS__); printf("\n"); } } while (0)
static void mulq(const float a[4], const float b[4], float o[4])
{
    o[0] = a[3]*b[0] + a[0]*b[3] + a[1]*b[2] - a[2]*b[1];
    o[1] = a[3]*b[1] + a[1]*b[3] + a[2]*b[0] - a[0]*b[2];
    o[2] = a[3]*b[2] + a[2]*b[3] + a[0]*b[1] - a[1]*b[0];
    o[3] = a[3]*b[3] - a[0]*b[0] - a[1]*b[1] - a[2]*b[2];
}
int main()
{
    /* a car at 1000 units a second: distance shown = time passed, no jump, at any frame rate and with uneven frames */
    const float rates[] = {20, 30, 45, 50, 60, 75, 90, 120, 144, 165, 240, 500};
    for (int jitter = 0; jitter < 2; jitter++) for (float fps : rates) {
        Rate r = {0}; Drive d; d.reset();
        float time = 0, start = 0, target = 0, shown = 0, biggest = 0; int runs = 0, frames = 0; unsigned rnd = 1;
        while (time < 20) {
            rnd = rnd * 1103515245u + 12345u;
            const float dt = (jitter ? 0.5f + (float)(rnd >> 16 & 1023) / 1023.0f : 1.0f) / fps;
            time += dt; frames++;
            d.frame(cleanStep(dt));
            if (r.due(dt, kWorldStep)) { start = shown; target = start + 1000 * d.beginStep(); runs++; }
            const float now = start + (target - start) * d.shown();
            CHECK(now >= shown - 0.01f, "back at %g fps: %g -> %g", fps, shown, now);
            const float step = (now - shown) / (1000 * dt);
            if (time > 1 && step > biggest) biggest = step;
            shown = now;
        }
        CHECK(fabsf(shown - 1000 * time) < 80, "%g fps%s: shown %g of %g", fps, jitter ? " uneven" : "", shown, 1000 * time);
        const float want = fps < 30 ? fps : 30;
        CHECK(fabsf(runs / time - want) < (jitter ? 4.0f : 0.5f)  /* uneven: frames longer than the period give fewer runs */, "%g fps%s: %g runs a second", fps, jitter ? " uneven" : "", runs / time);
        printf("%5g fps%s: %.1f runs a second, %.0f of %.0f units, fastest frame %.2fx\n", fps, jitter ? " uneven" : "       ", runs / time, shown, 1000 * time, biggest);
    }
    CHECK(cleanStep(NAN) == 0 && cleanStep(-1) == 0 && cleanStep(INFINITY) == kLongestStep, "cleanStep");
    Drive z; z.reset(); z.frame(0); CHECK(z.beginStep() == 0 && z.shown() == 1.0f, "a step of no time");
    /* setRoll against Rz Ry Rx built anew */
    for (float x = -3; x < 3.1f; x += 0.37f) for (float y = -1.5f; y < 1.55f; y += 0.25f) for (float zz = -3; zz < 3.1f; zz += 0.61f) for (float want = -0.8f; want < 0.9f; want += 0.4f) {
        const float qz[4] = {0, 0, sinf(zz/2), cosf(zz/2)}, qy[4] = {0, sinf(y/2), 0, cosf(y/2)}, qx[4] = {sinf(x/2), 0, 0, cosf(x/2)}, qn[4] = {sinf(want/2), 0, 0, cosf(want/2)};
        float t[4], q[4], ref[4], got[4];
        mulq(qz, qy, t); mulq(t, qx, q); mulq(t, qn, ref);
        CHECK(setRoll(q, want, got), "refused");
        const float dot = fabsf(ref[0]*got[0] + ref[1]*got[1] + ref[2]*got[2] + ref[3]*got[3]);
        CHECK(dot > 0.9999f, "roll %g pitch %g yaw %g -> %g: dot %g", x, y, zz, want, dot);
    }
    float o[4]; const float zero[4] = {0, 0, 0, 0}, nan4[4] = {NAN, 0, 0, 1}, ident[4] = {0, 0, 0, 1};
    CHECK(!setRoll(zero, 0, o) && !setRoll(nan4, 0, o) && !setRoll(ident, NAN, o), "bad input taken");
    for (float a = -50; a < 50; a += 0.13f) { const float w = wrapAngle(a); CHECK(w >= -3.1416f && w <= 3.1416f && fabsf(sinf(w) - sinf(a)) < 1e-3f, "wrap %g -> %g", a, w); }
    CHECK(wrapAngle(NAN) == 0 && wrapAngle(INFINITY) == 0, "wrap of no number");
    float w[4]; wheelRotation(0.3f, 1.1f, w);
    CHECK(fabsf(w[0]*w[0]+w[1]*w[1]+w[2]*w[2]+w[3]*w[3] - 1) < 1e-4f && fabsf(w[0] + sinf(.15f)*sinf(.55f)) < 1e-4f, "wheel");
    printf(bad ? "%d FAILED\n" : "all good\n", bad);
    return bad != 0;
}
