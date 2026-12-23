/* Host test (no game) of natives/main/fight_rates_math.h: the same seconds of play at 30, 60, 120 and 300 frames.
 *   clang++ -std=gnu++20 -O2 -Inatives/main tools/host/fight_rates_host.cpp -o <somewhere>/fight_rates_host && <somewhere>/fight_rates_host */
#include <initializer_list>
#include <math.h>
#include <stdio.h>
#include "fight_rates_math.h"
using namespace game::rates;

static int s_bad;
static void want(bool ok, const char* what, double got) { printf("  %-4s %s: %.3f\n", ok ? "ok" : "BAD", what, got); s_bad += !ok; }

int main()
{
    const int kFps[] = {30, 60, 120, 144, 300};
    for (int fps : kFps) {
        printf("%d fps\n", fps);
        const float dt = 1.0f / (float)fps;
        auto tickOf = [&](int frame) { return 5000u + (uint32_t)((double)frame * 1440.0 / fps); };

        {   /* choices of one character, whose turn comes every third frame; the time until one of them takes a fresh point */
            uint32_t rng = 12345, tick = tickOf(0), turn = tick;
            int choices = 0, longest = 0;
            for (int f = 3; f < fps * 60; f += 3) {
                const uint32_t now = tickOf(f), apart = now - turn;
                turn = now;
                if (nextTurnInTime(now - tick, apart, 150)) continue;
                if ((int)(now - tick) > longest) longest = (int)(now - tick);
                tick = now; choices++;
            }
            want(choices >= 9.4 * 60 && choices <= 11.7 * 60, "choices a second (the PS3: 10)", choices / 60.0);
            want(longest <= 150, "longest time between two, ticks", longest);
            double sum = 0;
            const int people = 20000;
            for (int p = 0; p < people; p++) {
                uint32_t last = tickOf(0), before = last;
                for (int f = p % 3 + 1;; f += 3) {
                    const uint32_t now = tickOf(f), apart = now - before;
                    before = now;
                    if (nextTurnInTime(now - last, apart, 150)) continue;
                    last = now;
                    const float age = (float)(now - tickOf(0)) / 1440.0f;
                    rng = rng * 1664525u + 1013904223u;
                    if (age >= 0.75f || (rng >> 8) % (7u - (uint32_t)(int)(age * 9.333f)) == 0) { sum += age; break; }
                }
            }
            const double mean = sum / people;
            want(mean > 0.30 && mean < 0.50, "mean time to notice, s (the PS3: about 0.4)", mean);
        }
        {   /* a turret asks about two targets in every frame: a new roll for each 30 times a second, the first time at once */
            HeldRoll r[2] = {};
            int rolls = 0;
            const bool first = r[0].due(7, 1, tickOf(0)) && r[1].due(7, 2, tickOf(0));
            for (int f = 1; f <= fps * 20; f++) rolls += r[0].due(7, 1, tickOf(f)) + r[1].due(7, 2, tickOf(f));
            want(first && fabs(rolls / 40.0 - 30.0) < 0.6, "rolls a second for one target (the PS3: 30)", rolls / 40.0);
            want(r[0].due(7, 3, tickOf(fps * 20)), "another target: a new roll", 1);
        }
        {   /* a slow hand (0.7 a second, noise 0.02) is no shake; 0.5 to and fro within 1/30 s is one */
            for (int hard = 0; hard < 2; hard++) {
                TiltPast past; past.clear();
                float most = 0, last = 0;
                for (int f = 0; f < fps * 4; f++) {
                    const double t = (double)f / fps;
                    float v = (float)(hard ? 0.5 * sin(t * 6.2832 * 8) : 0.35 * sin(t * 2) + 0.01 * ((f * 7919) % 5 - 2));
                    const uint32_t now = tickOf(f);
                    if (shortFrame(dt)) {
                        Tilt old; uint32_t age = 0;
                        if (!past.before(now, old, age)) { old = Tilt{v, 0, 0}; age = kPs3Ticks; }
                        last = asLastSample(v, old.x, dt, age);
                    }
                    const float speed = f ? fabsf((v - last) / dt) : 0;
                    past.add(now, Tilt{v, 0, 0});
                    last = v;
                    if (speed > most) most = speed;
                }
                want(hard ? most > 10 : most < 5, hard ? "a shake, change a second (> 10)" : "a slow hand, change a second (< 10)", most);
            }
        }
        {   /* births from contacts: one touch of one frame; a scrape of a second stepped in every frame; one stepped 30 times a second */
            for (float rate : {15.0f, 30.0f, 45.0f}) {
                for (int kind = 0; kind < 3; kind++) {
                    float sum = 0;
                    int births = 0;
                    uint32_t looked = 0;
                    const int frames = kind == 0 ? 1 : fps;
                    double due = 0;
                    for (int f = 1; f <= frames; f++) {
                        if (kind == 2) { due += 30.0 / fps; if (due < 0.999) continue; due -= 1.0; }
                        const uint32_t now = tickOf(f);
                        sum += birthsMissed(rate, dt, looked ? now - looked : 0);
                        looked = now;
                        sum += rate * dt;
                        const float whole = floorf(sum);
                        if (whole > 0) { sum -= whole; births++; }
                    }
                    const double ps3 = rate / 30 >= 1 ? 1 : 0;
                    char what[96];
                    snprintf(what, sizeof what, "rate %.0f, %s: births", (double)rate, kind == 0 ? "one touch" : kind == 1 ? "scrape, a step a frame" : "scrape, 30 steps a second");
                    want(kind == 0 ? births == (int)ps3 : births >= (rate < 30 ? rate : 30) - 1.5 && births <= rate + 1.5, what, births);
                }
            }
            want(rateOfOnce(30.5f, dt) * dt >= 1.0f && rateOfOnce(20.0f, dt) == 20.0f && rateOfOnce(-1.0f, dt) == -1.0f, "a shot's impact, rate 30.5 -> rate x frame", rateOfOnce(30.5f, dt) * dt);
        }
    }
    printf("nonsense in\n");
    const float bad[] = {NAN, INFINITY, -INFINITY, 0.0f, -1.0f, 1e-9f, 1e9f};
    bool ok = true;
    for (float dt : bad) {
        ok = ok && !shortFrame(dt);
        for (float rate : bad) ok = ok && birthsMissed(rate, dt, 5) == 0.0f && birthsMissed(rate, 0.003f, 5) >= 0.0f && finite(birthsMissed(rate, 0.003f, 5));
    }
    want(ok, "no short frame, no births", ok);
    printf(s_bad ? "%d BAD\n" : "all ok\n", s_bad);
    return s_bad != 0;
}
