/* What he holds on to he holds: his hand stays there, and while it goes from one side of his view to the other the elbow goes over with it, bit by bit (pc_fp_hands.h) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "../pc_fp_hands.h"
static long n, bad;
#define OK(c, ...) do { n++; if (!(c)) { if (bad++ < 20) { printf("WRONG: " __VA_ARGS__); printf("\n"); } } } while (0)
/* an arm made up for this, straight ahead: 28 and 26 cm, a hand of 18 (no part of the game's) */
static fph_mat joint(void* of, int j)
{
    (void)of; int right = 0, l = j;
    if (j >= 71 && j < 102) for (int k = 40; k < 71; k++) if (fph_side(k, 1) == j) { right = 1; l = k; break; }
    float x = 44, y = 0, z = 0;
    if (l == 40) x = -10; else if (l == 41) x = 18; else if (l == 69) x = 34;
    else for (int f = 0; f < 5; f++) { static const int first[5] = { 47, 52, 56, 64, 60 }; if (l >= first[f] && l < first[f] + 4) { x = f ? 53.0f + 3.0f * (float)(l - first[f]) : 47.0f + 3.0f * (float)(l - 47); z = f ? 4.0f - 2.0f * (float)f : 4.0f; y = f ? 0.0f : -3.0f; } }
    if (l == 51) x = 47;
    fph_mat m; memset(&m, 0, sizeof m); m.m[0] = m.m[5] = m.m[10] = 1.0f; m.m[3] = x; m.m[7] = (right ? -1.0f : 1.0f) * (18.0f + y); m.m[11] = -25.0f + z; return m;
}
int main(void)
{
    static float m[160 * 12]; static uint8_t part[160]; static int16_t up[160];
    for (int i = 0; i < 160; i++) up[i] = -1;
    float most = 0.0f;
    for (int right = 0; right < 2; right++) for (int hz = 0; hz < 9; hz++) for (int ah = 0; ah < 5; ah++) for (int look = 0; look < 5; look++) {
        fph_in in; memset(&in, 0, sizeof in); in.joint = joint; in.parent = up; in.joints = 160; in.anchored = 1; in.held = 1.0f; in.grips = 1; in.pitch = -0.8f + 0.4f * (float)look;
        for (int k = 0; k < 2; k++) in.turned[k] = (fpa_rot){ { 1, 0, 0, 0, 1, 0, 0, 0, 1 } };
        fph_hand h; memset(&h, 0, sizeof h); h.at[0] = 20; h.q[3] = 1;
        float was[3] = { 0, 0, 0 }; int set = 0;
        for (float y = 30.0f; y >= -30.0f; y -= 0.5f) {
            const float at[3] = { 22.0f + 5.0f * (float)ah, y, -16.0f + 4.0f * (float)hz }; memcpy(in.grip[right], at, 12);
            fpa_arm a; fpa_moves mv; fph_mat tip; fph_points p;
            const int on = fph_arm(&in, &h, right, 0.5f, 1.0f, part, m, &a, &mv, &tip, &p);
            OK(on, "no arm: hand %d at %.0f %.1f %.0f", right, at[0], at[1], at[2]);
            if (!on) { set = 0; continue; }
            float d = 0, e = 0; for (int k = 0; k < 3; k++) { d += (p.wrist[k] - at[k]) * (p.wrist[k] - at[k]); e += (p.elbow[k] - was[k]) * (p.elbow[k] - was[k]); }
            OK(sqrtf(d) < 0.6f, "the hand is %.1f cm from what it holds (hand %d at %.0f %.1f %.0f)", sqrtf(d), right, at[0], at[1], at[2]);
            if (set) { e = sqrtf(e); if (e > most) most = e; OK(e < 2.6f, "the elbow jumps %.1f cm (hand %d at %.0f %.1f %.0f)", e, right, at[0], at[1], at[2]); }
            memcpy(was, p.elbow, 12); set = 1;
        }
    }
    printf("%ld checks, %ld wrong; the elbow's largest step for half a centimetre of the hand: %.2f cm\n", n, bad, most);
    return bad != 0;
}
