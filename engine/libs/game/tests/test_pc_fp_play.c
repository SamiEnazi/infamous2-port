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
        /* the gun is out and he goes up a wall: both hands are free for it, and the gun comes back when he stands */
        fpp_begin(&p); for (float t = 0.0f; t < 2.0f; t += dt) { g = calm(dt); g.armed = 1; fpp_choose(&p, &g); fpp_pass(&p, dt); } CHECK(p.gun, "the gun does not come out at %g", (double)rate[r]);
        { int kept = 0, up = 0; for (float t = 0.0f; t < 1.2f; t += dt) { g = calm(dt); g.armed = 1; g.state = 7; g.fresh = t == 0.0f; g.up = 500.0f; g.toward = 100.0f; g.grabs = 1; fpp_choose(&p, &g); fpp_pass(&p, dt); if (p.clip == FPC_CLIMB || p.clip == FPC_REACH) { up = 1; if (t > 0.5f) kept |= p.gun; } }
          CHECK(up && !kept, "the gun stays in the hand that climbs (climbs %d) at %g", up, (double)rate[r]); }
        for (float t = 0.0f; t < 2.0f; t += dt) { g = calm(dt); g.armed = 1; fpp_choose(&p, &g); fpp_pass(&p, dt); } CHECK(p.gun, "the gun does not come back at %g", (double)rate[r]);
    }
    printf("%ld checks, %ld wrong\n", n, bad); return bad != 0;
}
