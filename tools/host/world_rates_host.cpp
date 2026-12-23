/* Host test (no game) of natives/main/world_rates_math.h: the same seconds of play at 30, 60, 120, 144 and 300 frames, the game's
 * way (its arithmetic as read in its code) next to the PC's.
 *   clang++ (Windows: --target=x86_64-w64-mingw32 --sysroot=C:/mingw64 -static) -std=gnu++20 -O2 -Inatives/main tools/host/world_rates_host.cpp -o <somewhere>/world_rates_host && <somewhere>/world_rates_host */
#include <math.h>
#include <stdio.h>
#include "world_rates_math.h"
using namespace game::worldrate;

static int s_bad;
static void want(bool ok, const char* what, double got) { printf("  %-4s %s: %.5g\n", ok ? "ok" : "BAD", what, got); s_bad += !ok; }

/* the game's pieces: 0x621D8 once a frame, then 0x63C24 for each piece. Returns the seconds until 20 are left */
static double pieces(int fps, bool pc, int jitter)
{
    float at[60];
    bool there[60];
    for (int i = 0; i < 60; i++) { at[i] = 300.0f + 40.0f * (float)((i * 37) % 60); there[i] = true; }
    float last = 3e38f, thisOne = 0.0f;                     /* (the first frame: nothing to compare with yet) */
    int count = 60;
    PerPs3Frame turn = {};
    for (int f = 0; f < fps * 20; f++) {
        uint32_t t = 7000u + (uint32_t)((double)f * 1440.0 / fps);
        if (jitter && (f & 1)) t += (uint32_t)jitter;
        const bool due = turn.due(t);
        if (f) last = pc && !due ? 3e38f : thisOne;
        thisOne = 0.0f;
        for (int i = 0; i < 60; i++) {
            if (!there[i]) continue;
            if (count > 20 && at[i] >= last) { there[i] = false; count--; continue; }
            if (at[i] > thisOne) thisOne = at[i];
        }
        if (count <= 20) {
            for (int i = 0; i < 60; i++) if (there[i] && at[i] >= 300.0f + 40.0f * 20) return -1.0;    /* not the farthest ones went */
            return (double)f / fps;
        }
    }
    return 1e9;
}

/* somebody who stands and has a way to go: seconds until he starts, as the job limits the wish (job200.c step(), flag 64) */
static double starts(int fps, bool pc, float push, float likes, float blocked)
{
    const float h = 1.0f / (float)fps, least = 5.0f;
    const Flat going = {0.0f, 0.0f}, freely = {likes * 0.6f, likes * 0.8f};
    for (int f = 0; f < fps * 5; f++) {
        Flat w = {freely.x * blocked, freely.y * blocked};
        const float l = lengthOf(w.x, w.y), lim = push * h;
        if (l > lim) { w.x *= lim / l; w.y *= lim / l; }
        const float asked = pc ? wishAfterPs3Frame(going, w, freely, push, h) : lengthOf(w.x, w.y);
        if (asked > least) return (double)f / fps;
    }
    return 1e9;                                             /* never */
}

/* clouds: ten minutes, then how far they came against what they should have */
static double clouds(int fps, bool pc, float way, float speed)
{
    const float dt = 1.0f / (float)fps, start = 0.6f;
    float at = start;
    Drift d = {};
    double turns = 0;
    const int frames = fps * 600;
    for (int f = 0; f < frames; f++) {
        const float was = at;
        if (pc) at = d.next(was, (double)way * speed * dt / 86400.0);
        else at = fmodf(was + way * (dt * 1.15741e-05f * speed), 1.0f);
        if (at < was - 0.5f) turns += 1;
    }
    return (turns + at - start) / ((double)way * speed * 600.0 / 86400.0);
}

/* somebody in the air: 0x367810's step (velocity += gravity * dt; now = next = that; place += (now + next) / 2 * dt). A step off an edge
 * (up = 0) or a knock upwards; how high above the start he is after each 1/30 s, against the PS3's. The worst difference, cm */
static double fall(int fps, bool pc, float up, float seconds, double* end, float pace = 1.0f)
{
    const float g = -1500.0f, dt = pace / (float)fps, h = pace / 30.0f, ps3 = ps3Frame(1.0f / (float)fps, pace);
    double z = 0, z3 = 0, worst = 0;
    float v = up, v3 = up;
    for (int f = 1; f <= (int)(seconds * (float)fps + 0.5f); f++) {
        const float next = v + g * dt;
        float now = next;
        if (pc && fallStep(g, dt, ps3) && isGravityStep(v, next, g, dt)) now = fallNow(next, g, dt, ps3);
        z += 0.5 * ((double)now + next) * dt;
        v = next;
        if (f % (fps / 30 ? fps / 30 : 1) == 0 && fps % 30 == 0) {
            v3 += g * h; z3 += (double)v3 * h;
            if (fabs(z - z3) > worst) worst = fabs(z - z3);
        }
    }
    *end = z;
    return worst;
}

/* a damped spring let go 1 from its target: the worst distance from the PS3's path at the PS3's frames, and where it is after 2 s */
static double spring(int fps, bool pc, float pull, float brake, double* end, float pace = 1.0f)
{
    const float dt = pace / (float)fps, h = pace / 30.0f, ps3 = ps3Frame(1.0f / (float)fps, pace);
    double x = 1, v = 0, x3 = 1, v3 = 0, worst = 0;
    for (int f = 1; f <= fps * 2; f++) {
        SpringStep s;
        if (pc && springStep(pull, brake, dt, ps3, &s)) { const double to = s.pp * x + s.ps * v; v = s.sp * x + s.ss * v; x = to; }
        else { const double to = v + (-pull * x - brake * v) * dt; x += (v + to) * 0.5 * dt; v = to; }
        if (fps % 30 == 0 && f % (fps / 30) == 0) {
            const double to = v3 + (-pull * x3 - brake * v3) * h; x3 += (v3 + to) * 0.5 * h; v3 = to;
            if (fabs(x - x3) > worst) worst = fabs(x - x3);
        }
    }
    *end = x;
    return worst;
}

/* Cole's long fall. A frame: the clock takes the pace as it stands (0x89610), 0x19BAB8 sets the next frame's from the speed he has (700 cm/s: 1,
 * 2000: 0.7), 0x19B53C moves him (exact for any step). `down`: gravity, 1500, or 350 with the thrusters lit; `from`: his speed as it begins.
 * `uneven`: every other frame is that much longer and the next one shorter. How far down he is after `seconds` */
static double longFall(int fps, bool pc, double seconds, float down, float from, double uneven = 0, float* least = nullptr)
{
    double z = 0, t = 0;
    float v = from, held = 1.0f;
    PaceOfPs3 p;
    p.begun = false;
    uint32_t ticks = 100000;
    double left = 0;
    for (int f = 0; t < seconds - 1e-9; f++) {
        double h = (1.0 + (f & 1 ? -uneven : uneven)) / fps;
        if (t + h > seconds) h = seconds - t;               /* (only the last of uneven ones) */
        const float dt = (float)h * held;
        left += dt * 1440.0; ticks += (uint32_t)left; left -= (uint32_t)left;
        const float k = v < 700 ? 0 : v > 2000 ? 1 : (v - 700) / 1300, set = 1.0f - 0.3f * k;
        held = pc ? p.next(set, held, (float)h, ticks) : set;
        if (least && held < *least) *least = held;
        z += (double)v * dt + 0.5 * down * dt * dt;
        v += down * dt;
        t += h;
    }
    return z;
}

int main()
{
    const int kFps[] = {30, 60, 120, 144, 300};
    const double ps3 = pieces(30, false, 0);
    for (int fps : kFps) {
        printf("%d fps\n", fps);
        const double g = pieces(fps, false, 0), p = pieces(fps, true, 0), j = pieces(fps, true, 1);
        printf("       the game's own: 40 pieces gone in %.3f s; starts after %.3f s; clouds at %.3f of their speed (1 a day) and %.3f (100)\n", g,
               starts(fps, false, 1000, 150, 1), clouds(fps, false, 1.0f, 1.0f), clouds(fps, false, 100.0f, 1.0f));
        want(p > 0 && fabs(p - ps3) < 0.08, "40 pieces too many, the farthest first, gone in (s)", p);
        want(j > 0 && fabs(j - ps3) < 0.08, "the same with frames of uneven length", j);
        want(starts(fps, true, 1000, 150, 1) == 0, "one with a way to go starts after (s)", starts(fps, true, 1000, 150, 1));
        want(starts(fps, true, 1000, 150, 0.01f) > 1e8, "one whose way is blocked stands", 1);
        want(starts(fps, true, 1000, 3, 1) > 1e8, "one who would like 3 cm/s stands", 1);
        want(starts(fps, true, 100, 150, 1) > 1e8, "a push of 100 cm/s2 does not start him, as at 30", 1);
        const double slow = clouds(fps, true, 1.0f, 1.0f), fast = clouds(fps, true, 100.0f, 1.0f), back = clouds(fps, true, -1.0f, 1.0f);
        want(fabs(slow - 1) < 0.002 && fabs(fast - 1) < 0.002 && fabs(back - 1) < 0.002, "clouds, part of their speed", slow);
        int frames = 0;
        for (int f = 0; f < fps; f++) frames += stillThatFrame(5000u + (uint32_t)((double)f * 1440.0 / fps), 5000u);
        want(fabs((double)frames / fps - 1.0 / 30) <= 1.0 / fps + 1e-9 && frames >= 1, "siblings spared for (s)", (double)frames / fps);
        double ps3End, end, own;
        fall(30, false, 0, 1, &ps3End);
        const double off = fall(fps, false, 0, 1, &own), put = fall(fps, true, 0, 1, &end);
        printf("       the game's own: a fall of 1 s: %.1f cm (30 frames: %.1f)\n", own, ps3End);
        want(put < 0.2 && fabs(end - ps3End) < 0.2 && (fps != 30 || off == 0), "a fall of 1 s, cm from the PS3's path at worst", put);
        want(fall(fps, true, 500, 0.6f, &end) < 0.2, "a knock upwards of 500 cm/s, cm from the PS3's path", fall(fps, true, 500, 0.6f, &end));
        const float springs[][2] = {{100, 12}, {60, 10}, {30, 6}, {200, 20}, {100, 20}, {400, 30}, {25, 0}, {0, 4}};
        double worst = 0, worstOwn = 0;
        for (auto& k : springs) {
            const double a = spring(fps, true, k[0], k[1], &end), b = spring(fps, false, k[0], k[1], &end);
            if (a > worst) worst = a;
            if (b > worstOwn) worstOwn = b;
        }
        printf("       the game's own: a spring's swing is up to %.3f of the way from the one at 30 frames\n", worstOwn);
        want(fall(fps, true, 0, 1, &end, 0.7f) < 0.2 && spring(fps, true, 100, 12, &end, 0.7f) < 0.0005, "both in slow motion (0.7), the spring's part of the way", spring(fps, true, 100, 12, &end, 0.7f));
        want(fps != 30 || (!fallStep(-1500, 0.7f / 30, ps3Frame(1 / 30.0f, 0.7f)) && !springStep(100, 12, 0.7f / 30, ps3Frame(1 / 30.0f, 0.7f), nullptr)), "a PS3 frame in slow motion is the game's own", 0);
        want(worst < 0.0005, "springs, part of the way from the PS3's path at worst", worst);
        double mine = 0, its = 0;
        for (double sec = 0.5; sec < 4.01; sec += 0.5) {
            const float falls[][2] = {{1500, 0}, {350, 0}, {350, 900}, {1500, 650}};      /* a fall; a glide; a glide begun in the middle of a fall; a jump off a roof */
            for (auto& k : falls) {
                const double at30 = longFall(30, false, sec, k[0], k[1]), g = fabs(longFall(fps, false, sec, k[0], k[1]) / at30 - 1), h = fabs(longFall(fps, true, sec, k[0], k[1]) / at30 - 1);
                if (g > its) its = g;
                if (h > mine) mine = h;
            }
        }
        printf("       the game's own: long falls and glides, height lost up to %.2f%% off the one at 30 frames\n", its * 100);
        want(mine < 0.0025 && (fps != 30 || mine == 0), "the same with the slow motion as late as at 30, %", mine * 100);
        const double uneven = longFall(fps, true, 2, 1500, 0, 0.3) / longFall(30, false, 2, 1500, 0) - 1;
        want(fps == 30 || fabs(uneven) < 0.003, "with frames of uneven length, %", uneven * 100);
    }
    printf("what makes no sense\n");
    const float nan = NAN, inf = INFINITY;
    const Flat o = {0, 0}, w = {3, 0}, v = {150, 0};
    want(wishAfterPs3Frame(o, w, v, 1000, 1 / 300.0f) > 29, "(the plain case)", wishAfterPs3Frame(o, w, v, 1000, 1 / 300.0f));
    want(wishAfterPs3Frame(o, w, v, 1000, 0) == 3, "a step of 0: the wish itself", 3);
    want(wishAfterPs3Frame(o, w, v, 1000, nan) == 3 && wishAfterPs3Frame(o, w, v, 1000, inf) == 3 && wishAfterPs3Frame(o, w, v, 1000, -1) == 3, "a step that is none", 3);
    want(wishAfterPs3Frame(o, w, v, nan, 1 / 300.0f) == 3 && wishAfterPs3Frame(o, w, v, 0, 1 / 300.0f) == 3 && wishAfterPs3Frame(o, w, v, inf, 1 / 300.0f) == 3, "a push that is none", 3);
    want(wishAfterPs3Frame({nan, 0}, w, v, 1000, 1 / 300.0f) == 3 && wishAfterPs3Frame(o, w, {nan, 0}, 1000, 1 / 300.0f) == 3, "a velocity that is none", 3);
    want(!(wishAfterPs3Frame(o, {nan, 0}, v, 1000, 1 / 300.0f) > 5), "a wish that is none does not start him", 0);
    want(wishAfterPs3Frame({100, 0}, {96.7f, 0}, o, 1000, 1 / 300.0f) < 97, "one who is told to stop is not hurried", 96.7);
    Drift d = {0.5, 0.5f};
    want(d.next(nan, 1e-6) == 0 && d.next(0.25f, nan) == 0 && d.next(0.25f, 1e30) == 0, "clouds: no number, a huge step", 0);
    want(d.next(0.25f, 0) == 0.25f && fabsf(d.next(0.75f, 0.5) - 0.25f) < 1e-6f, "clouds: put elsewhere by the game, once round", 0.25);
    PerPs3Frame t = {};
    want(t.due(100) && !t.due(100) && !t.due(110) && t.due(50) && t.due(5000) && !t.due(5001), "turns: standing still, a clock that goes back, a long wait", 1);
    want(!stillThatFrame(100, 200) && stillThatFrame(200, 200) && !stillThatFrame(248, 200), "siblings: made later than now, now, a PS3 frame ago", 1);
    {
    SpringStep k;
    const float f = 1 / 30.0f, t = 1 / 300.0f;
    want(ps3Frame(t, 1) == f && ps3Frame(f, 0.7f) == 0 && ps3Frame(0, 1) == 0 && ps3Frame(nan, 1) == 0 && ps3Frame(t, nan) == f && ps3Frame(t, 0) == f && ps3Frame(t, inf) == f, "a PS3 frame: lengths and paces that are none", f);
    want(!springStep(100, 12, 0, f, &k) && !springStep(100, 12, nan, f, &k) && !springStep(100, 12, inf, f, &k) && !springStep(100, 12, -1, f, &k) && !springStep(100, 12, t, 0, &k) && !springStep(100, 12, t, nan, &k) && !springStep(100, 12, t, inf, &k), "springs: a step that is none", 0);
    want(!springStep(nan, 12, t, f, &k) && !springStep(100, nan, t, f, &k) && !springStep(-1, 12, t, f, &k) && !springStep(100, -1, t, f, &k) && !springStep(1e30f, 1, t, f, &k), "springs: constants that are none", 0);
    want(!springStep(100, 45, t, f, &k) && !springStep(100, 12, f, f, &k), "springs: too stiff for a part of a frame, a PS3 frame: the game's own", 0);
    want(!fallStep(-1500, 0, f) && !fallStep(-1500, nan, f) && !fallStep(nan, t, f) && !fallStep(-1500, 1, f) && !fallStep(-1500, f, f) && !fallStep(0, t, f) && !fallStep(-1500, t, 0) && !fallStep(-1500, t, nan), "falls: steps that are none, a PS3 frame", 0);
    want(!isGravityStep(nan, -5, -1500, t) && !isGravityStep(0, nan, -1500, t) && !isGravityStep(0, 0, -1500, t) && isGravityStep(-900, -905, -1500, t), "falls: not gravity's step", 1);
    }
    {
    const float t = 1 / 300.0f;
    PaceOfPs3 p;
    p.begun = false;
    want(p.next(0.9f, 1.0f, t, 100) == 1.0f, "slow motion: a fall that begins fast: the pace there was", 1);
    float g = 1.0f;
    for (uint32_t i = 1; i < 60; i++) g = p.next(0.9f, g, t, 100 + i * 5);
    want(g == 0.9f, "... and 50 ms later its own", g);
    want(p.next(nan, g, t, 400) != p.next(nan, g, t, 400) && !p.begun && p.next(0.9f, nan, t, 401) == 0.9f, "a pace that is none: the game's own, begun anew", 0.9);
    want(p.next(0.8f, 0.9f, nan, 402) == 0.8f && p.next(0.8f, 0.8f, inf, 403) == 0.8f && p.next(0.8f, 0.8f, -1, 404) == 0.8f && p.next(0.8f, 0.8f, 5, 405) == 0.8f && !p.begun, "a frame that is none: the game's own", 0.8);
    want(p.next(0, 1, t, 406) == 0 && p.next(0.025f, 1, t, 407) == 0.025f && p.next(1.5f, 1, t, 408) == 1.5f, "a world that is stopped or nearly: left alone", 0);
    p.next(0.9f, 1.0f, t, 410);
    want(p.next(0.7f, 1.0f, 0, 410) == 1.0f && p.next(0.7f, 0.025f, t, 412) == 0.7f, "no time gone by: as it was; somebody else set it: begun anew", 0.7);
    p.begun = false;
    g = p.next(1.0f, 1.0f, 1e-4f, 0);
    for (uint32_t i = 1; i < 5000; i++) { const float is = 1.0f - 0.3f * (float)i / 5000; g = p.next(is, g, 1e-4f, i / 7); if (!(g >= is && g < is + 0.016f)) { want(false, "at 10000 frames a second", g - is); break; } }
    want(g > 0.714f && g < 0.716f, "10000 frames a second: the oldest it keeps, 26 ms", g);
    }
    printf(s_bad ? "%d BAD\n" : "all good\n", s_bad);
    return s_bad != 0;
}
