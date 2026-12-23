/* natives/main/pc_physics_clock.cpp over the real world clock (clock_world.c): objects that come into piles, leave them, fall
 * asleep, die and are hit, for minutes, at several frame rates. In every update of every object: its step is the time since
 * its last one, neither lost nor given twice, whoever it follows at that moment. And what it is for: a pile away from Cole is
 * updated at one moment, 30 times a second; one near him, or with a person in it, in every drawn frame.
 * With clang, the include paths of test_world.cpp:
 *   clang -c -std=gnu17 -O2 -msse4.1 tests/pc_physics/clock_world.c
 *   clang++ -O2 -std=c++20 -march=x86-64-v2 -DPS3_GAME_MODULE=0 tests/pc_physics/test_clock.cpp natives/main/pc_physics_clock.cpp clock_world.o */
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include "../../natives/main/pc_physics.h"
using namespace game;
using namespace game::phys;

extern "C" {
extern unsigned char g_ppu_st_pmap[];
int wc_on(void); int wc_tier(uint32_t); int wc_due(uint32_t, float*); int wc_turn(uint32_t); void wc_promote(uint32_t, float); void wc_steady(uint32_t, float);
void wc_lead(uint32_t, uint32_t); void wc_forget(uint32_t); uint32_t wc_serial(uint32_t); float wc_alpha(uint32_t);
void world_make(void); void world_object(uint32_t, int, float, float); void world_place(uint32_t, float, float); void world_cole(float, float); void world_tick(float, float);
uint32_t world_every(int); uint32_t world_groups(void);
}
extern "C" void ppu_lean_st8(uint32_t, uint8_t) { abort(); }
extern "C" void ppu_lean_st16(uint32_t, uint16_t) { abort(); }
namespace game {
bool g_nanCheck = true;
void nanHitAt(int, const char*, const char*, Addr, uint32_t) { }
namespace phys { const pc_phys_host* g_host; Switches g_on; Counts g_counts; }
}
static uint32_t s_r = 4711;
static float rnd() { s_r = s_r * 1664525u + 1013904223u; return (float)(s_r >> 8) / 16777216.0f; }
static int below(int n) { return (int)(rnd() * (float)n) % n; }
static int s_bad;
#include <map>
#include <string>
static std::map<std::string, int> s_said;
static void bad(const char* what, int who, double a, double b, int frame) { s_bad++; if (s_said[what]++ < 5) printf("BAD %s: object %d, frame %d: %g, %g\n", what, who, frame, a, b); }

enum { N = 120, PILES = 14 };
static Addr obj(int k) { return 0x01000000u + (uint32_t)k * 0x2000u; }
struct Thing { int pile, id; bool awake, first; double last; int ran; double sleeps, moved, with, died; int woke; };
static Thing s_t[N];
static float s_x[PILES], s_y[PILES];
static uint32_t s_steps, lostWithLead;

static double s_time, s_first;
static void put(int k) { const int p = s_t[k].pile; s_t[k].moved = s_time; if (p >= 0) world_place(obj(k), s_x[p] + 300.0f * rnd(), s_y[p] + 300.0f * rnd()); }
static void born(int k, bool told)
{
    Thing& t = s_t[k];
    if (told) wc_forget(obj(k));
    for (Thing& o : s_t) if (o.pile == t.pile || s_time - o.moved < 0.5) o.died = s_time;        /* (somebody of its pile did: perhaps its lead) */
    t.pile = below(PILES + 2) - 2; t.id = t.pile == 0 && k % 5 == 0 ? 9 : k & 1 ? 90 : 61;      /* a person in the first pile */
    t.awake = true; t.first = true; t.last = s_time;
    const int p = t.pile < 0 ? below(PILES) : t.pile;
    world_object(obj(k), t.id, s_x[p] + 300.0f * rnd(), s_y[p] + 300.0f * rnd());
}
static void oneFrame(float dt, float speed, int frame, bool changes)
{
    world_tick(dt, speed);
    const double was = s_time;
    s_time += (double)(dt * speed);
    if (changes) {
        if (rnd() < 0.05f) { const int k = below(N); if (s_t[k].id != 9) { s_t[k].pile = below(PILES + 2) - 2; put(k); } }     /* rolls to another, or away */
        if (rnd() < 0.004f) { const int a = below(PILES), b = below(PILES); if (a && b) for (int k = 0; k < N; k++) if (s_t[k].pile == a) { s_t[k].pile = b; put(k); } }     /* two meet */
        if (rnd() < 0.02f) { const int k = below(N); s_t[k].awake = false; s_t[k].sleeps = s_time + 3.0 * rnd() * rnd(); }
        if (rnd() < 0.01f) { const int p = below(PILES); for (Thing& t : s_t) if (t.pile == p) { t.awake = false; t.sleeps = s_time + 5.0 * rnd() * rnd(); } }
        if (rnd() < 0.02f) born(below(N), rnd() < 0.7f);
        if (rnd() < 0.03f) wc_promote(obj(below(N)), 2.0f * rnd());        /* a hit, before the updates */
    }
    for (Thing& t : s_t) if (!t.awake && s_time > t.sleeps) { t.awake = true; t.first = true; t.woke = 2; }
    for (int k = 0; k < N; k++) {                          /* the updates, as the world's tick asks */
        Thing& t = s_t[k];
        if (!t.awake) continue;
        float d = 0;
        if (!wc_turn(obj(k)) || !wc_due(obj(k), &d)) { if (!t.first && s_time - t.last > (s_time - t.with < 0.2 * speed ? 0.055 : 0.2) * speed + 2 * (double)(dt * speed) && s_time - t.moved > 0.4 * speed) bad("waits too long", k, s_time - t.last, 0, frame); continue; }
        const double want = s_time - (t.first ? was : t.last);
        if (t.woke > 0 && !t.first) t.woke--;              /* (what it slept is given in parts of 0.25 s: the clock's rule) */
        else if (!t.first && fabs((double)d - want) > 2e-4) {
            if (d < want && s_time - t.died < 0.08 * speed) lostWithLead++;        /* the clock forgets the lead's turns with it: once, less than one 30 Hz step */
            else bad(d > want ? "time given twice" : "time lost", k, d, want, frame);
        }
        t.first = false; t.last = s_time; t.ran = frame; s_steps++;
    }
    if (changes && rnd() < 0.03f) wc_promote(obj(below(N)), 2.0f * rnd());         /* and after them */
    clock_frame();
    for (int p = 0; p < PILES; p++) {                      /* what ticked() hands over: the awake ones, some twice */
        Addr list[2 * N]; uint32_t n = 0, bodies = 0; bool loose = true;
        for (int k = 0; k < N; k++) if (s_t[k].pile == p && s_t[k].awake) { bodies++; list[n++] = obj(k); if (k % 3 == 0) list[n++] = obj(k); loose &= s_t[k].id != 9; }
        if (n > 1 && (!changes || rnd() < 0.9f)) { clock_together(list, n, loose); for (int k = 0; k < N && bodies > 1; k++) if (s_t[k].pile == p && s_t[k].awake) s_t[k].with = s_time; }         /* (a pile can be apart for a moment) */
    }
}
int main()
{
    world_make();
    static pc_phys_host host;
    host.size = sizeof host; host.wc_on = wc_on; host.wc_tier = wc_tier; host.wc_due = wc_due; host.wc_promote = wc_promote; host.wc_serial = wc_serial; host.wc_lead = wc_lead; host.wc_steady = wc_steady; host.wc_forget = wc_forget;
    g_host = &host;
    for (int share = 1; share >= 0; share--) for (float fps : {60.0f, 144.0f, 240.0f, 45.0f}) for (float speed : {1.0f, 0.3f}) {
        if (speed < 1 && fps != 144) continue;             /* (slow motion once) */
        g_on = Switches{}; g_on.clock = true; g_on.share = share != 0;
        for (int p = 0; p < PILES; p++) { const float d = p == 1 ? 700.0f : 3000.0f + 5000.0f * rnd(), a = 6.2831f * rnd(); s_x[p] = d * cosf(a); s_y[p] = d * sinf(a); }     /* the second one lies near Cole */
        for (int k = 0; k < N; k++) born(k, true);
        int frame = 0;
        uint64_t calmSteps = 0, calmAll = 0, calmTogether = 0; int apart = 0, slowNear = 0, calmFrames = 0;
        for (int round = 0; round < 25; round++) {
            for (int f = 0; f < (int)(6 * fps); f++) oneFrame((1.0f / fps) * (1.0f + 0.4f * (rnd() - 0.5f)), speed, ++frame, true);
            for (Thing& t : s_t) if (!t.awake) { t.awake = true; t.first = true; t.woke = 2; }
            for (int f = 0; f < (int)(5 * fps); f++) {     /* nothing happens any more */
                const uint64_t steps0 = s_steps, together0 = g_counts.together;
                oneFrame(1.0f / fps, speed, ++frame, false);
                if (f < (int)(4 * fps)) continue;
                calmFrames++; calmTogether += g_counts.together - together0;
                calmSteps += s_steps - steps0; calmAll += N;
                for (int p = 0; p < PILES; p++) {
                    int in = 0, now = 0; bool drawn = p == 1;
                    for (const Thing& t : s_t) if (t.pile == p) { in++; now += t.ran == frame; drawn |= t.id == 9; }
                    if (now && now < in) apart++;
                    if (drawn && in > 1 && now < in) slowNear++;
                }
            }
        }
        printf("%s, %3.0f fps, time x %.1f: %d frames, when nothing changes any more %.0f%% of every drawn frame's updates (a far object alone at %.0f fps: %.0f%%); promoted then %.2f a frame; groups %u\n", share ? "shared" : "every frame", (double)fps, (double)speed, frame,
               100.0 * (double)calmSteps / (double)calmAll, (double)fps, 100.0 / world_every(1), (double)calmTogether / calmFrames, world_groups());
        if (apart) bad("a pile's members are updated at different moments", 0, apart, 0, frame);
        if (slowNear) bad("a pile near Cole, or with a person in it, misses drawn frames", 0, slowNear, 0, frame);
        /* piles 0 and 1 and nobody else on every frame: about 2 of 16 */
        if (share && (double)calmSteps / (double)calmAll > 1.0 / world_every(1) + 0.3) bad("far piles are updated too often", 0, (double)calmSteps / (double)calmAll, 0, frame);
    }
    /* everybody goes: nothing is left in the clock */
    for (int k = 0; k < N; k++) s_t[k].awake = false, s_t[k].sleeps = 1e9;
    g_on.share = true;
    for (int f = 0; f < 600; f++) oneFrame(1.0f / 100, 1, f, false);
    if (world_groups()) bad("groups left", 0, world_groups(), 0, 0);
    printf("%u updates; %u had less time than went by, all of them when their lead died\n", s_steps, lostWithLead);
    printf(s_bad ? "FAILED: %d\n" : "ok\n", s_bad);
    return s_bad != 0;
}
