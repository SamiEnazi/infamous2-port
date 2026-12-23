/* The frame's length as the game gets it (../inf2_frameclock.h) against the beat the pictures are shown at. No game.
 *   clang -std=gnu17 -O1 test_frameclock.c -o t.exe -lm && t.exe */
#include "../inf2_frameclock.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int s_fails;
#define CHECK(x, ...) do { if (!(x)) { s_fails++; printf("FAIL line %d: %s: ", __LINE__, #x); printf(__VA_ARGS__); printf("\n"); } } while (0)
static unsigned s_rnd = 12345;
static double rnd(void) { s_rnd = s_rnd * 1103515245u + 12345u; return ((s_rnd >> 8) & 0xFFFFFF) / 16777216.0; }     /* 0..1 */

/* the game's 0x89610: from its last call to this one, cut at 1/15 s */
typedef struct { double last, used; } clk;
static void tick(clk* c, double now) { double d = now - c->last; c->last = now; c->used = d < 0 ? 0 : d > 1.0 / 15.0 ? 1.0 / 15.0 : d; }

typedef struct { double old_dev, new_dev, old_sum, new_sum, real, new_max, new_min; } res;
enum { CAP_LATE, CAP_FIRST, FREE };
/* n frames whose build takes work +- wob; at a cap the pictures are shown on the beat */
static res run(int how, double per, double work, double wob, int n, int scene, double hitch)
{
    res r = { 0, 0, 0, 0, 0, 0, 1e9 };
    fclk f = { 0 };
    clk a = { 0 }, b = { 0 };
    double now = 1000.0, beat = now;
    tick(&a, now); tick(&b, now);
    int m = 0;
    for (int i = 0; i < n; i++) {
        double w = work + wob * (2.0 * rnd() - 1.0) + (hitch > 0 && i == n / 2 ? hitch : 0);
        double call;
        if (how == CAP_LATE) {                               /* the old order: the clock, the wait, the build */
            call = now;
            beat = beat + per > now ? beat + per : now;
            now = beat + w;
        } else if (how == CAP_FIRST) {                       /* the wait, the clock, the build */
            beat = beat + per > now ? beat + per : now;
            call = beat + 5e-6 * rnd();
            now = beat + w;
        } else { call = now; now += w; }
        const double t0 = a.last;
        tick(&a, call);
        fclk_used(&f, b.used, scene);
        const double want = fclk_step(&f, call, scene);
        if (want >= 0.0) b.last = call - want;
        tick(&b, call + 1e-7);
        if (i < 64) continue;
        const double ideal = how == FREE ? work : per;
        r.old_dev += fabs(a.used - ideal); r.new_dev += fabs(b.used - ideal);
        r.old_sum += a.used; r.new_sum += b.used; r.real += call - t0; m++;
        if (b.used > r.new_max) r.new_max = b.used;
        if (b.used < r.new_min) r.new_min = b.used;
    }
    r.old_dev /= m; r.new_dev /= m;
    return r;
}

int main(void)
{
    static const double fps[] = { 30, 60, 61, 90, 120, 144, 240, 300, 1000 };
    printf("mean |length - beat|, us: the game's own | wait first | + the flywheel\n");
    for (unsigned i = 0; i < sizeof fps / sizeof *fps; i++) {
        const double per = 1.0 / fps[i], work = 0.6 * per, wob = 0.25 * per;
        const res late = run(CAP_LATE, per, work, wob, 20000, 0, 0), first = run(CAP_FIRST, per, work, wob, 20000, 0, 0), free_ = run(FREE, per, per, 0.2 * per, 20000, 0, 0);
        printf("  cap %4.0f: %7.1f | %5.1f | %5.1f     no cap: %7.1f | %6.1f\n", fps[i], late.old_dev * 1e6, first.old_dev * 1e6, first.new_dev * 1e6, free_.old_dev * 1e6, free_.new_dev * 1e6);
        CHECK(late.old_dev > 0.05 * per, "the old order should wobble at %.0f", fps[i]);
        CHECK(first.new_dev < 6e-6, "%.1f us at %.0f", first.new_dev * 1e6, fps[i]);
        CHECK(free_.new_dev < 0.45 * free_.old_dev, "%.1f of %.1f us at %.0f", free_.new_dev * 1e6, free_.old_dev * 1e6, fps[i]);
        CHECK(fabs(first.new_sum - first.real) < 0.006 && fabs(free_.new_sum - free_.real) < 0.006, "time lost: %f %f", first.new_sum - first.real, free_.new_sum - free_.real);
        CHECK(free_.new_min > 0.2 * per, "a length of %.1f us", free_.new_min * 1e6);
    }
    /* frame rates that change: the new length is there at once, nothing is lost */
    {
        fclk f = { 0 }; double now = 50, sum = 0, t0 = 0; int bad = 0;
        fclk_step(&f, now, 0); t0 = now;
        for (int i = 0; i < 4000; i++) {
            const double d = (i / 100) % 2 ? 1.0 / 60 : 1.0 / 300;
            now += d;
            const double w = fclk_step(&f, now, 0);
            CHECK(w > 0, "a length of %g", w);
            sum += w;
            if (fabs(w - d) > 0.31 * d + 1e-9) bad++;
        }
        CHECK(!bad, "%d frames far from their own length", bad);
        CHECK(fabs(sum - (now - t0)) < 0.0051, "time lost %g", sum - (now - t0));
    }
    /* one long frame. In play: cut at 1/15 s, never faster after it. In a scene: given back at a quarter more */
    for (int scene = 0; scene < 2; scene++) {
        const double per = 1.0 / 120;
        fclk f = { 0 }; clk b = { 0 }; double now = 10, sum = 0, most = 0, t0;
        fclk_step(&f, now, scene); tick(&b, now); t0 = now;
        for (int i = 0; i < 600; i++) {
            const double d = i == 100 ? 0.2 : per;
            now += d;
            fclk_used(&f, b.used, scene);
            const double w = fclk_step(&f, now, scene);
            if (w >= 0) b.last = now - w;
            tick(&b, now);
            sum += b.used;
            if (i > 100 && b.used > most) most = b.used;
        }
        const double lost = (now - t0) - sum;
        printf("a 200 ms frame, %s: %.1f ms not given, at most x%.2f after it\n", scene ? "a scene" : "in play", lost * 1e3, most / per);
        CHECK(scene ? fabs(lost) < 0.001 : fabs(lost - (0.2 - 1.0 / 15)) < 0.001, "%g", lost);
        CHECK(most <= per * (scene ? 1.251 : 1.001), "x%g", most / per);
    }
    /* always under 15 fps: slow, no debt without end */
    {
        fclk f = { 0 }; clk b = { 0 }; double now = 10;
        fclk_step(&f, now, 1); tick(&b, now);
        for (int i = 0; i < 200; i++) { now += 0.1; fclk_used(&f, b.used, 1); const double w = fclk_step(&f, now, 1); b.last = now - w; tick(&b, now); CHECK(f.owed <= FCLK_OWED && b.used <= 1.0 / 15 + 1e-9, "owed %g", f.owed); }
        for (int i = 0; i < 400; i++) { now += 0.01; fclk_used(&f, b.used, 1); const double w = fclk_step(&f, now, 1); b.last = now - w; tick(&b, now); }
        CHECK(f.owed == 0 && fabs(b.used - 0.01) < 1e-4, "owed %g, %g", f.owed, b.used);
    }
    /* stops, a clock that stands still or goes back, not a number */
    {
        fclk f = { 0 }; double now = 10;
        CHECK(fclk_step(&f, now, 0) < 0, "the first");
        CHECK(fclk_step(&f, now += 0.01, 0) > 0, "the second");
        CHECK(fclk_step(&f, now += 3.0, 0) < 0, "a load");
        CHECK(fclk_step(&f, now += 0.01, 0) > 0, "after a load");
        CHECK(fclk_step(&f, now, 0) < 0, "no time");
        CHECK(fclk_step(&f, now - 1, 0) < 0, "back");
        CHECK(fclk_step(&f, NAN, 0) < 0, "nan");
        CHECK(fclk_step(&f, now += 1, 0) < 0, "after nan");
        const double w = fclk_step(&f, now += 0.01, 0);
        CHECK(w > 0.0099 && w < 0.0101, "%g", w);
        fclk_used(&f, NAN, 1); fclk_used(&f, INFINITY, 1); fclk_used(&f, -1, 1);
        CHECK(f.owed == 0 && f.s == f.s, "used");
    }
    printf(s_fails ? "%d FAILED\n" : "all held\n", s_fails);
    return s_fails != 0;
}
