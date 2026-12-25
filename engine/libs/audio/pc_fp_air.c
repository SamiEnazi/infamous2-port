/* pc_fp_air.c -- see pc_fp_air.h. How fast he goes is pc_fp_rush.h's one number.
 *
 * Wind at an ear is noise with two parts: a low rumble, where the air tears at the ear itself, and a softer rush above it that gets higher the
 * faster he is. Neither is even: gusts of a second and a flutter of a tenth. Each ear has its own, and the one that is turned to the air is
 * louder. It is meant to be missed when it is gone, not to be listened to: under everything the game plays. */
#include "pc_fp_air.h"
#include "pc_guns_sound.h"
#include "../game/pc_fp.h"
#include <math.h>
#include <string.h>
#define FS 48000.0f
#define TAU 6.2831853f
#define LEVEL 0.17f
static struct { uint32_t r; float now, side, gust[3], to[3], lo[2][2], bd[2][2], hp[2]; int next[3]; float ears[2]; } s = { .r = 0x7F4A7C15u };
static inline float r11(void) { s.r ^= s.r << 13; s.r ^= s.r >> 17; s.r ^= s.r << 5; return (float)(s.r >> 8) * (2.0f / 16777216.0f) - 1.0f; }
void pc_fp_air_render(float* out, int frames, float fast, float side, float volume)
{
    fast = fast > 0.0f ? fast < 1.3f ? fast : 1.3f : 0.0f; side = side > -1.0f ? side < 1.0f ? side : 1.0f : side <= -1.0f ? -1.0f : 0.0f;
    volume = volume > 0.0f ? volume < 2.0f ? volume : 2.0f : 0.0f;
    if (!(fast > 0.0f) && s.now < 0.002f) { if (s.now != 0.0f) { const uint32_t r = s.r; memset(&s, 0, sizeof s); s.r = r; } return; }
    while (frames > 0) {
        const int n = frames < 64 ? frames : 64;                         /* what changes slowly: once in 64 */
        const float dt = (float)n / FS;
        s.now += (fast - s.now) * (1.0f - expf(-(fast > s.now ? 9.0f : 16.0f) * dt)); s.side += (side - s.side) * (1.0f - expf(-5.0f * dt));
        static const float every[3] = { 0.8f, 0.8f, 0.09f };             /* the gusts of each ear, and the flutter both have */
        for (int k = 0; k < 3; k++) { if ((s.next[k] -= n) <= 0) { s.next[k] = (int)(every[k] * (0.6f + 0.4f * fabsf(r11()) * 2.0f) * FS); s.to[k] = r11(); } s.gust[k] += (s.to[k] - s.gust[k]) * (1.0f - expf(-2.6f / every[k] * dt)); }
        const float f = s.now, a = LEVEL * volume * f * sqrtf(f);
        float g[2], k_lo[2], k_mid[2];
        for (int c = 0; c < 2; c++) {
            const float e = 1.0f + 0.30f * s.gust[c] + 0.16f * s.gust[2] + (c ? 0.30f : -0.30f) * s.side;
            g[c] = a * (e > 0.2f ? e : 0.2f);
            k_lo[c] = 1.0f - expf(-TAU * (130.0f + 170.0f * f + 40.0f * s.gust[2]) / FS);
            k_mid[c] = 2.0f * sinf(3.1415927f * (320.0f + 620.0f * f + 130.0f * s.gust[c] + 60.0f * s.gust[2]) / FS);
        }
        const float hiss = 0.10f * f * f;
        for (int i = 0; i < n; i++) {
            const float both = r11();
            for (int c = 0; c < 2; c++) {
                const float x = 0.55f * both + 0.83f * r11();
                s.lo[c][0] += k_lo[c] * (x - s.lo[c][0]); s.lo[c][1] += k_lo[c] * (s.lo[c][0] - s.lo[c][1]);
                s.bd[c][0] += k_mid[c] * s.bd[c][1]; s.bd[c][1] += k_mid[c] * (x - s.bd[c][0] - 1.25f * s.bd[c][1]);
                s.hp[c] += 0.32f * (x - s.hp[c]);
                s.ears[c] += 0.004f * (g[c] - s.ears[c]);                /* (no steps) */
                out[2 * i + c] += s.ears[c] * (3.4f * s.lo[c][1] + 0.95f * s.bd[c][1] + hiss * (x - s.hp[c]));
            }
        }
        out += 2 * n; frames -= n;
    }
    for (int c = 0; c < 2; c++) if (!(fabsf(s.lo[c][1]) < 100.0f) || !(fabsf(s.bd[c][0]) < 100.0f) || !(fabsf(s.bd[c][1]) < 100.0f) || !(fabsf(s.hp[c]) < 100.0f) || !(fabsf(s.ears[c]) < 10.0f)) { const uint32_t r = s.r; memset(&s, 0, sizeof s); s.r = r; break; }
}
#ifndef PC_FP_AIR_TEST
void pc_fp_air_mix(float* out, int frames)
{
    static uint32_t alive; static int still = 1 << 20;
    pc_fp_rush r;
    const int on = pc_fp_rushes(&r);
    if (!on && s.now == 0.0f) return;
    if (r.alive != alive) { alive = r.alive; still = 0; } else if (still < 1 << 20) still += frames;      /* a pause, a film: the world stands, and so does the air */
    pc_fp_air_render(out, frames, on && still < (int)(0.12f * FS) ? r.fast : 0.0f, r.side, pc_effects_volume());
}
#endif
