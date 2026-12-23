/* The stick's spring-back guard at any frame rate (include/ps3emu/ps3_stick_hold.h).
 *   cc -std=gnu17 libs/input/tests/test_stick_hold.c -lm -o t && ./t   (Windows: clang -std=gnu17 ... -o t.exe) */
#include "../../../include/ps3emu/ps3_stick_hold.h"
#include <stdio.h>

static int s_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); s_fail++; } } while (0)

typedef struct { float x, y, held; } Stick;

/* the game's own filter, one axis: v = this frame's signed length after the dead zone */
static void game(Stick* s, float v)
{
    const float f = fabsf(v);
    float left = s->held - 0.2f;
    if (left < 0.0f) left = 0.0f;
    if (left > f) { s->x *= f / s->held; s->held = left; return; }
    s->x = v; s->held = f;
}
static void ours(Stick* s, float v, float dt)
{
    float x, y, h;
    if (!ps3_stick_hold_wanted(dt)) { game(s, v); return; }
    if (ps3_stick_hold(s->x, s->y, s->held, fabsf(v), dt, &x, &y, &h)) { s->x = x; s->y = y; s->held = h; return; }
    s->x = v; s->y = 0.0f; s->held = fabsf(v);
}
/* let go at t = 0 from full: at the centre after 25 ms, over to -0.3 at 40 ms, back at 60 ms */
static float spring(float t)
{
    if (t <= 0.0f) return 1.0f;
    if (t < 0.025f) return 1.0f - t / 0.025f;
    if (t < 0.040f) return -0.3f * (t - 0.025f) / 0.015f;
    if (t < 0.060f) return -0.3f * (0.060f - t) / 0.020f;
    return 0.0f;
}
static float worst(int fps, int fixed, float phase)
{
    Stick s = { 1.0f, 0.0f, 1.0f };
    float w = 0.0f;
    const float dt = 1.0f / (float)fps;
    for (int i = 0; i < fps / 4; i++) {
        const float v = spring((float)i * dt + phase * dt);
        if (fixed) ours(&s, v, dt); else game(&s, v);
        if (s.x < w) w = s.x;
        CHECK(isfinite(s.x) && fabsf(s.x) <= 1.0f);
    }
    CHECK(fabsf(s.x) < 1e-6f);
    return w;
}

int main(void)
{
    static const int rate[] = { 30, 60, 90, 120, 144, 240, 300, 500, 1000 };
    for (unsigned r = 0; r < sizeof rate / sizeof *rate; r++) {
        float g = 0.0f, o = 0.0f;
        for (int p = 0; p < 16; p++) {
            const float a = worst(rate[r], 0, p / 16.0f), b = worst(rate[r], 1, p / 16.0f);
            if (a < g) g = a;
            if (b < o) o = b;
        }
        printf("%4d fps: the other way by %.2f (the game's), %.2f (ours)\n", rate[r], (double)-g, (double)-o);
        CHECK(o == 0.0f);
    }
    /* a slow let-go is followed exactly, at every rate */
    for (unsigned r = 0; r < sizeof rate / sizeof *rate; r++) {
        const float dt = 1.0f / (float)rate[r];
        Stick s = { 1.0f, 0.0f, 1.0f };
        for (float t = 0.0f; t < 0.5f; t += dt) { const float v = 1.0f - 2.0f * t; ours(&s, v, dt); CHECK(fabsf(s.x - v) < 1e-6f); }
    }
    /* a full push the other way is never held back */
    for (unsigned r = 0; r < sizeof rate / sizeof *rate; r++) {
        Stick s = { 1.0f, 0.0f, 1.0f };
        ours(&s, -1.0f, 1.0f / (float)rate[r]);
        CHECK(s.x == -1.0f);
    }
    /* what is no number changes nothing */
    float x = 7.0f, y = 7.0f, h = 7.0f;
    CHECK(!ps3_stick_hold(1, 0, 1, 0, NAN, &x, &y, &h) && !ps3_stick_hold(1, 0, 1, 0, 0, &x, &y, &h));
    CHECK(!ps3_stick_hold(NAN, 0, 1, 0, 0.003f, &x, &y, &h) && !ps3_stick_hold(1, 0, NAN, 0, 0.003f, &x, &y, &h));
    CHECK(!ps3_stick_hold(1, 0, 1, NAN, 0.003f, &x, &y, &h) && !ps3_stick_hold(1, 0, 1, 0, INFINITY, &x, &y, &h));
    CHECK(x == 7.0f && y == 7.0f && h == 7.0f);
    printf(s_fail ? "%d FAILED\n" : "stick hold: all passed\n", s_fail);
    return s_fail != 0;
}
