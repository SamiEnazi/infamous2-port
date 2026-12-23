/* The springs of the world that the game steps once a frame, at 30, 60, 120 and 300 frames a second, each against the same spring
 * with its time cut very fine:
 *   - a car on its wheels: on the road 0x478E98, by a script 0x47BEE4;
 *   - a tram or script car that gains speed and brakes 0x479D54, and its trailer 0x47B484;
 *   - 0x113EA8 (a lean), 0x113BCC (a missile's), 0x4A108 (an aim blend): v' = v + (k (to - x) - c v) dt, x += (v + v') dt / 2;
 *   - coats, hair and bags: chain() of job218_ops.h itself (step 14 of a character's animation).
 * None multiplies a speed by a fixed number a frame: the error is one of the step's length. Asked for here: nearer to the fine one
 * at each higher rate, the same place in the end, the same swing, no NaN.
 * The arithmetic of all but the last is written off the game's code; the chain is the code that runs.
 * tests/world_rates/run_tests.py builds and runs it. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <vector>

static int s_bad;
static const int kRates[] = {30, 60, 120, 300};
typedef std::vector<double> Path;                          /* one number every 1/30 s: the frames all rates have */
static void bad(const char* who, const char* what, double a, double b) { s_bad++; printf("BAD %s: %s (%g %g)\n", who, what, a, b); }
static double apart(const Path& a, const Path& b, size_t from = 0) { double m = 0; for (size_t i = from; i < a.size(); i++) { const double d = fabs(a[i] - b[i]); if (!(d <= m)) m = d; } return m; }
/* play(fps) for the four rates and for `fine`; The worst numbers of all calls with one name are printed */
struct Worst { const char* name; double off[4], end; int n; };
static std::vector<Worst> s_worst;
template <class F> static void same(const char* name, F play, double endsWithin = 0.01, int fine = 30 * 512)
{
    const Path truth = play(fine);
    double most = 0, off[4], end = 0;
    for (double v : truth) if (fabs(v - truth[0]) > most) most = fabs(v - truth[0]);
    if (!(most > 0) || !isfinite(most)) { bad(name, "the fine one does not move", most, 0); return; }
    for (int i = 0; i < 4; i++) {
        const Path p = play(kRates[i]);
        off[i] = apart(p, truth) / most;
        const double e = apart(p, truth, p.size() - 3) / most;
        if (!isfinite(off[i])) bad(name, "no number", kRates[i], off[i]);
        if (i && !(off[i] <= off[0] + 1e-3)) bad(name, "further off than at 30", kRates[i], off[i]);
        if (i && !(off[i] <= off[i - 1] * 1.05 + 1e-3)) bad(name, "a higher rate is no nearer", kRates[i], off[i]);
        if (!(e < endsWithin)) bad(name, "it ends elsewhere", kRates[i], e);
        if (e > end) end = e;
    }
    Worst* w = 0;
    for (Worst& x : s_worst) if (x.name == name) w = &x;
    if (!w) { s_worst.push_back(Worst{name, {0, 0, 0, 0}, 0, 0}); w = &s_worst.back(); }
    for (int i = 0; i < 4; i++) if (off[i] > w->off[i]) w->off[i] = off[i];
    if (end > w->end) w->end = end;
    w->n++;
}

/* k (to - x) - c v, the game's step */
static Path spring(int fps, double k, double c)
{
    const double dt = 1.0 / fps;
    double x = 0, v = 0;
    Path p;
    for (int f = 0; f <= 3 * fps; f++) {
        if (f % (fps / 30) == 0) p.push_back(x);
        const double to = f < fps ? 1.0 : 0.25;            /* it is moved twice */
        const double was = v;
        v += (k * (to - x) - c * v) * dt;
        x += 0.5 * (was + v) * dt;
    }
    return p;
}
/* 0x478E98: the height of a car that drives over a kerb. Each of `wheels` pushes with weight / wheels * x + c * (its speed in); x = how far it
 * is in / `travel`, squared above 1, never pulls. The place goes on by (v + v') / 2 and the speed kept is the way / dt (0x4A7744) */
static Path road(int fps, double travel, double c, double kerb, bool script)
{
    const double dt = 1.0 / fps, g = 980;
    const int wheels = 4;
    double z = 0, v = 0;                                   /* 0: at rest on the flat road */
    Path p;
    for (int f = 0; f <= 4 * fps; f++) {
        if (f % (fps / 30) == 0) p.push_back(z);
        const double t = f * dt;
        double a = -g;
        for (int w = 0; w < wheels; w++) {                 /* the front wheels first, the rear ones a quarter of a second later */
            const double ground = t >= 0.5 + (w >= 2 ? 0.25 : 0) ? kerb : 0;
            double in = (travel - (z - ground)) / travel;
            if (in <= 0) continue;
            if (in > 1) in *= in;
            const double push = script ? 110.0 * travel * in / wheels + c * -v / wheels + (g - 110.0 * travel) / wheels : g / wheels * in + c * -v;
            if (push > 0) a += push;
        }
        const double v1 = v + a * dt, way = 0.5 * (v + v1) * dt;
        z += way;
        v = script ? v1 : way / dt;
    }
    return p;
}

/* 0x479D54 and 0x47B484: a vehicle on a path gains speed towards its target by at most `gain` a second, goes on by the mean of the old and
 * the new speed, brakes for a stop; its trailer is drawn after the hitch and keeps its length. How far aside the trailer is, and how far
 * along the vehicle */
static double pathAside(double s) { return 300 * sin(s / 500); }
static Path trailer(int fps, double top, double gain, bool along)
{
    const double dt = 1.0 / fps, length = 700;
    double at = 0, speed = 0, tx = -length, ty = 0;
    Path p;
    for (int f = 0; f <= 9 * fps; f++) {
        if (f % (fps / 30) == 0) p.push_back(along ? at : ty);
        const double to = f < 6 * fps ? top : 0, was = speed;
        double a = (to - speed) / dt;
        a = a > gain ? gain : a < -gain ? -gain : a;
        speed += a * dt;
        at += 0.5 * (was + speed) * dt;
        const double hx = at, hy = pathAside(at), dx = hx - tx, dy = hy - ty, d = sqrt(dx * dx + dy * dy);
        tx = hx - dx / d * length; ty = hy - dy / d * length;
    }
    return p;
}

/* tail_chain.c: a coat's tail on a body that starts, runs and stops; `out`: how far behind its end hangs, every 1/30 s for 4 s */
struct Tail { int links, steps; float stiff, drag, dragp, limit; };
extern "C" int tail_chain(int fps, const Tail* s, double* out);
static Path tail(int fps, const Tail& s) { Path p(200); p.resize((size_t)tail_chain(fps, &s, p.data())); return p; }

/* A long tail with little drag whips: where its end is at one moment hangs on the smallest things, so one path says little. All
 * settings together: how far it swings, and the mean distance from the fine one */
static void tails()
{
    double off[4] = {0, 0, 0, 0}, swing[5] = {0, 0, 0, 0, 0}, end[4] = {0, 0, 0, 0};
    int n = 0;
    for (float limit : {0.8f, 1.4f}) for (int links : {1, 2, 4}) for (int steps : {1, 2, 4}) for (float stiff : {40.0f, 120.0f}) for (float drag : {1.5f, 4.0f, 8.0f}) {
        const Tail t{links, steps, stiff, drag, 1.0f, limit};
        const double size = 20.0 * links;
        Path p[5];
        n++;
        for (int i = 0; i < 5; i++) {
            p[i] = tail(i < 4 ? kRates[i] : 3840, t);
            double most = 0;
            for (double x : p[i]) { if (!isfinite(x) || fabs(x) > size * 1.001) { bad("coats and hair", "no number, or longer than it is", x, size); break; } if (fabs(x) > most) most = fabs(x); }
            swing[i] += most / size;
        }
        for (int i = 0; i < 4; i++) {
            double sum = 0;
            for (size_t k = 0; k < p[i].size(); k++) sum += fabs(p[i][k] - p[4][k]) / size;
            off[i] += sum / (double)p[i].size();
            end[i] += fabs(p[i].back() - p[4].back()) / size;
        }
    }
    printf("%-16s %2d cases, swings to", "coats and hair", n);
    for (int i = 0; i < 4; i++) printf(" %.0f%%", 100 * swing[i] / n);
    printf(" of its length (the fine one %.0f%%), off it on average", 100 * swing[4] / n);
    for (int i = 0; i < 4; i++) printf(" %.1f%%", 100 * off[i] / n);
    printf(", at the end");
    for (int i = 0; i < 4; i++) printf(" %.1f%%", 100 * end[i] / n);
    printf("\n");
    for (int i = 0; i < 4; i++) {
        if (!(fabs(swing[i] / swing[4] - 1) < 0.05)) bad("coats and hair", "it swings another way", kRates[i], swing[i] / swing[4]);
        if (i && !(off[i] < off[i - 1])) bad("coats and hair", "a higher rate is no nearer", kRates[i], off[i] / n);
    }
}

int main()
{
    for (double c : {4.0, 5.0, 6.0}) for (double k : {8.0, 14.0, 20.0}) same("0x113BCC", [=](int f) { return spring(f, k, c); });
    same("0x113EA8", [](int f) { return spring(f, 100, 20); });
    same("0x4A108", [](int f) { return spring(f, 50, 10); });
    for (double c : {7.0, 8.0, 9.0}) for (double travel : {12.0, 20.0, 35.0}) for (double kerb : {4.0, 10.0, -10.0}) {
        same("on the road", [=](int f) { return road(f, travel, c, kerb, false); });
        same("by a script", [=](int f) { return road(f, travel, c, kerb, true); });
    }
    for (double top : {400.0, 900.0}) for (double gain : {300.0, 800.0}) {
        same("on a track", [=](int f) { return trailer(f, top, gain, true); });
        same("its trailer", [=](int f) { return trailer(f, top, gain, false); }, 0.02);      /* (nothing pulls it to a place of its own: it keeps what the steps left it with) */
    }
    tails();
    for (const Worst& w : s_worst)
        printf("%-16s %2d cases, off the fine one by at most %4.1f%% at 30, %4.1f%% at 60, %4.1f%% at 120, %4.1f%% at 300; at the end %.2f%%\n", w.name, w.n, 100 * w.off[0], 100 * w.off[1], 100 * w.off[2], 100 * w.off[3], 100 * w.end);
    printf(s_bad ? "FAILED: %d\n" : "ok\n", s_bad);
    return s_bad != 0;
}
