/* gcc -std=gnu11 -O2 -Wall -msse4.1 -I include tests/test_pc_fp_play.c -lm (from engine/libs/game): what his hands do never gets stuck: a power whose shot
 * never comes, a blow while the view is outside; nothing he does is ever not finite, at 20 to 240 pictures a second */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "../pc_fp_play.h"
static long n, bad;
#define CHECK(c, ...) do { n++; if (!(c)) { if (bad++ < 12) { printf("line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)
static fpp p; static float out[2 * FPC_N];
static fpp_in calm(float dt) { fpp_in g; memset(&g, 0, sizeof g); g.dt = dt; g.far_ = 1500.0f; g.shot_age = 9.0f; g.amp = 1; return g; }
static fpp_rig rig_of(int gun) { fpp_rig r; memset(&r, 0, sizeof r); r.kind = gun == 1 ? FPC_SHORT : gun == 3 ? FPC_RAY : FPC_LONG; r.muzzle[0] = gun == 4 ? 100.0f : 40.0f; r.muzzle[1] = -4.0f; r.muzzle[2] = 9.0f; r.sights = gun == 4 ? 16.0f : 14.6f; return r; }
static void go(fpp_in g, float s) { for (float t = 0.0f; t < s; t += g.dt) { fpp_choose(&p, &g); g.cast = g.fired = g.over = g.blow = g.fresh = 0; fpp_step(&p, g.dt, out); for (int i = 0; i < 2 * FPC_N; i++) CHECK(isfinite(out[i]), "not finite: %d", i); } }
int main(void)
{
    static const float rate[] = { 20, 30, 60, 144, 240 };
    for (int r = 0; r < 5; r++) {
        const float dt = 1.0f / rate[r]; fpp_in g;
        for (int k = FPP_BOLT + 1; k <= FPP_SHIELD; k++) {
            fpp_begin(&p); go(calm(dt), 1.0f); g = calm(dt); g.cast = k; go(g, 0.1f); CHECK(p.act, "power %d never began", k);
            if (k != FPP_SHIELD) { go(calm(dt), 3.0f); CHECK(!p.act, "power %d stays without its shot at %g", k, (double)rate[r]); }
            fpp_begin(&p); go(calm(dt), 1.0f); g = calm(dt); g.cast = k; go(g, 0.1f); g = calm(dt); g.over = k; go(g, 0.05f); if (k != FPP_SHIELD) CHECK(!p.act, "power %d stays when it is over at %g", k, (double)rate[r]);
            fpp_begin(&p); go(calm(dt), 1.0f); g = calm(dt); g.cast = k; go(g, 0.3f); g = calm(dt); g.fired = k; go(g, 0.1f); if (k != FPP_SHIELD) CHECK(p.act && p.act_gone, "power %d does not leave the hand at %g", k, (double)rate[r]);
            g = calm(dt); g.over = k; go(g, 3.0f); CHECK(!p.act, "power %d never ends at %g", k, (double)rate[r]);
        }
        /* a long gun after a blow: the Amp goes away first and at once, though the game leaves it in his hand; then the gun comes, never both */
        for (int gun = 2; gun <= 4; gun += 2) {
            fpp_begin(&p); go(calm(dt), 1.0f); g = calm(dt); g.state = 15; g.blow = 1; g.amp = 2; go(g, 0.5f); CHECK(p.hold, "a blow without the Amp at %g", (double)rate[r]);
            float t = 0.0f; int both = 0;
            for (; t < 3.0f && p.have != 2; t += dt) { g = calm(dt); g.state = 3; g.amp = 2; g.armed = gun; g.rig = rig_of(gun); g.aim = t > 0.3f; go(g, dt * 0.5f); both += p.gun && p.hold; }
            CHECK(p.have == 2 && !p.hold && t < 1.3f, "gun %d is there after %.2f s (Amp held %d) at %g", gun, (double)t, p.hold, (double)rate[r]); CHECK(!both, "gun %d and the Amp in his hands for %d frames at %g", gun, both, (double)rate[r]);
            if (rate[r] == 60) printf("gun %d after a blow: ready after %.2f s\n", gun, (double)t);
        }
        /* a blow, the view goes outside for 3 s, and back */
        fpp_begin(&p); go(calm(dt), 1.0f); g = calm(dt); g.state = 15; g.blow = 1; g.amp = 2; go(g, 0.1f); CHECK(fpp_swing(p.clip), "no blow");
        for (float t = 0.0f; t < 3.0f; t += dt) { g = calm(dt); g.amp = 2; g.state = 15; fpp_choose(&p, &g); fpp_pass(&p, dt); }
        g = calm(dt); g.state = 3; g.amp = 2; g.stick = 1.0f; g.speed = 300.0f; go(g, dt * 1.5f); CHECK(!fpp_swing(p.clip), "the blow comes again at %g", (double)rate[r]);
        /* his arms come up only for something to hold: whatever the jump, whatever he comes from, however the game calls it */
        for (int k = 0; k < 96; k++) {
            const int from_hold = k & 1, grabs = k >> 1 & 1, open = !(k >> 2 & 1); const float up = (float)(k >> 3) * 150.0f - 700.0f;
            fpp_begin(&p); go(calm(dt), 0.5f); if (from_hold) { g = calm(dt); g.state = 14; g.hang = 1; go(g, 0.5f); }
            int raised = 0; float high = -1e9f;
            for (float t = 0.0f; t < 0.8f; t += dt) {
                g = calm(dt); g.state = 7; g.fresh = t == 0.0f; g.up = up; g.toward = 100.0f; g.grabs = grabs; g.open = open; fpp_choose(&p, &g); { float drawn[2 * FPC_N]; fpp_step(&p, dt, drawn);
                raised |= p.clip == FPC_CLIMB || p.clip == FPC_REACH;
                if (p.clip >= 0) { float both[2 * FPC_N]; fpp_both(&p, 0.0f, both); high = fmaxf(high, fmaxf(both[2], both[FPC_N + 2])); } }
            }
            if (open) CHECK(!raised && high < -20.0f, "arms up over nothing: from a hold %d, grabs %d, up %g, %g fps: %g cm", from_hold, grabs, (double)up, (double)rate[r], (double)high);
            else if (grabs) CHECK(raised && high > -8.0f, "no hand for the hold: from a hold %d, up %g, %g fps: %g cm", from_hold, (double)up, (double)rate[r], (double)high);
        }
        for (int gun = 1; gun < 5; gun++) {
        /* the gun is out and he goes up a wall: both hands are free for it, and the gun comes back when he stands */
        fpp_begin(&p); for (float t = 0.0f; t < 2.0f; t += dt) { g = calm(dt); g.armed = gun; g.rig = rig_of(gun); fpp_choose(&p, &g); fpp_pass(&p, dt); } CHECK(p.gun && p.which == gun, "gun %d does not come out at %g", gun, (double)rate[r]);
        { int kept = 0, up = 0; for (float t = 0.0f; t < 1.2f; t += dt) { g = calm(dt); g.armed = gun; g.rig = rig_of(gun); g.state = 7; g.fresh = t == 0.0f; g.up = 500.0f; g.toward = 100.0f; g.grabs = 1; fpp_choose(&p, &g); fpp_pass(&p, dt); if (p.clip == FPC_CLIMB || p.clip == FPC_REACH) { up = 1; if (t > 0.5f) kept |= p.gun; } }
          CHECK(up && !kept, "the gun stays in the hand that climbs (climbs %d) at %g", up, (double)rate[r]); }
        for (float t = 0.0f; t < 2.0f; t += dt) { g = calm(dt); g.armed = gun; g.rig = rig_of(gun); fpp_choose(&p, &g); fpp_pass(&p, dt); } CHECK(p.gun && p.which == gun, "gun %d does not come back at %g", gun, (double)rate[r]);
        /* another one: the one in his hand goes first, and the other comes; also when he changes his mind on the way */
        for (int to = 1; to < 5; to++) if (to != gun) for (int late = 0; late < 5; late++) {
            fpp_begin(&p); for (float t = 0.0f; t < 1.5f; t += dt) { g = calm(dt); g.armed = gun; g.rig = rig_of(gun); go(g, dt * 0.5f); }
            int was = p.which, bare = 0;
            for (float t = 0.0f; t < 3.2f; t += dt) { const int w = late && t > 0.17f * (float)late ? gun : to; g = calm(dt); g.armed = w; g.rig = rig_of(w); go(g, dt * 0.5f);
                if (!p.gun) bare = 1; if (p.which != was) { CHECK(bare, "gun %d turns into %d in his hand", was, p.which); was = p.which; bare = 0; } CHECK(p.rig.kind == rig_of(p.which).kind, "gun %d held like another", p.which); }
            CHECK(p.gun && p.which == (late ? gun : to), "gun %d to %d (%d): he has %d, %d", gun, to, late, p.which, p.gun); CHECK(p.which == 2 || p.which == 4 ? p.with > 0.9f : p.with == 0.0f, "gun %d: his right hand on it: %g", p.which, (double)p.with);
        }
        }
        /* anything at any time */
        fpp_begin(&p); unsigned dice = 1u + (unsigned)r; g = calm(dt); float next = 0.0f; unsigned shots = 0; float age = 9.0f;
        for (float t = 0.0f; t < 240.0f; t += dt) {
            if (t >= next) { const int s[] = { 3, 3, 7, 8, 14, 15, 4, 9 }; float x[8]; for (int k = 0; k < 8; k++) { dice = dice * 1664525u + 1013904223u; x[k] = (float)(dice >> 8) / 16777216.0f; }
                next = t + 0.02f + 0.9f * x[0] * x[0]; g = calm(dt); g.state = s[(int)(x[1] * 8.0f)]; g.fresh = 1; g.blow = g.state == 15; g.amp = g.blow ? 2 : 1; g.hang = g.state == 14; g.armed = g.blow || g.hang ? 0 : (int)(x[2] * 5.0f); if (g.armed) g.rig = rig_of(g.armed);
                g.aim = g.armed && x[3] > 0.4f; g.speed = x[4] * 600.0f; g.stick = x[4]; g.up = 1400.0f * x[5] - 700.0f; g.cast = x[6] > 0.9f ? 1 + (int)(x[7] * 4.9f) : 0; g.quiet = x[7] > 0.7f ? 12.0f : 0.0f; if (g.aim) { shots++; age = 0.0f; } }
            age += dt; g.shots = shots; g.shot_age = age; g.kick = 1.0f; fpp_choose(&p, &g); g.cast = g.blow = g.fresh = 0; fpp_step(&p, dt, out);
            for (int i = 0; i < 2 * FPC_N; i++) CHECK(isfinite(out[i]) && fabsf(out[i]) < 400.0f, "%d is %g", i, (double)out[i]);
            CHECK(p.with >= 0.0f && p.with <= 1.0f && isfinite(p.move.drum) && isfinite(p.move.hammer) && isfinite(p.move.spin), "with %g", (double)p.with);
        }
    }
    printf("%ld checks, %ld wrong\n", n, bad); return bad != 0;
}
