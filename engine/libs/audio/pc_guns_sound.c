/* pc_guns_sound.c -- see pc_guns_sound.h.
 *
 * What makes it sound like electricity: a spark is a very short burst of noise. Many at random = crackling; many in an even row = the
 * howl of a Tesla coil, whose note is the number of sparks a second. A shot is such a howl falling from high to low within a tenth of a
 * second, a hard crack at its start, a push of low air under it, and a few late sparks; then the same once more, dull and quiet, from
 * the houses around. Every sound is made several times with other chance numbers, no two in a row are the same one, and each is played a
 * little higher or lower. */
#include "pc_guns_sound.h"
#include "../game/pc_guns_core.h"
#include "../game/pc_guns_fx.h"
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

#define FS 48000.0f
#define TAU 6.2831853f

/* ---- the sounds -------------------------------------------------------------------------------------------------------------------- */
enum { SND_SHORT_FUSE, SND_M16HZ, SND_COLERAY, SND_BOLTACTION,                       /* the gun's own part of a shot */
       SND_ZAP, SND_PINBALL, SND_TRIPWIRE,                                      /* the bullet's */
       SND_BOUNCE, SND_WALL, SND_STICK, SND_BODY, SND_HEAD, SND_KILL, SND_DRY, SND_SNAP, SND_FENCE, SND_CHARGE,
       SND_TICK, SND_TICK_HEAD, SND_TICK_KILL,
       SND_LOADED, SND_JUMP, SND_LASER, SND_BALL, SND_BURST, SND_COUNT };      /* the M16Hz's loaded shot and its jumps, the Bolt Action's laser, the ColeRay's ball */
static const struct { const char* name; float sec; int many; float peak; } k_snd[SND_COUNT] = {
    { "gun_short_fuse", 0.42f, 5, 0.80f }, { "gun_m16hz", 0.30f, 5, 0.70f }, { "gun_coleray", 0.70f, 4, 0.90f }, { "gun_boltaction", 1.10f, 4, 0.95f },
    { "zap", 0.55f, 6, 0.85f }, { "pinball", 0.55f, 5, 0.80f }, { "tripwire", 0.45f, 5, 0.75f },
    { "bounce", 0.40f, 6, 0.75f }, { "wall", 0.45f, 6, 0.70f }, { "stick", 0.40f, 4, 0.70f }, { "body", 0.45f, 6, 0.85f }, { "head", 0.35f, 4, 0.80f },
    { "kill", 1.10f, 4, 0.95f }, { "dry", 0.22f, 5, 0.50f }, { "fence_snap", 0.60f, 4, 0.90f }, { "fence_hum", 4.0f, 2, 0.60f }, { "charge", 2.0f, 1, 0.50f },
    { "tick", 0.05f, 3, 0.60f }, { "tick_head", 0.10f, 2, 0.60f }, { "tick_kill", 0.20f, 2, 0.70f },
    { "loaded", 0.95f, 4, 0.95f }, { "jump", 0.32f, 6, 0.80f }, { "laser", 1.30f, 4, 0.95f }, { "ball", 3.0f, 2, 0.60f }, { "burst", 1.80f, 3, 0.98f } };
#define MANY 6
static struct { float* s; int n; } s_snd[SND_COUNT][MANY];

typedef struct { uint32_t r; float* o; int n; int loop; } desk;       /* one sound in the making */
static inline float r01(desk* d) { d->r ^= d->r << 13; d->r ^= d->r >> 17; d->r ^= d->r << 5; return (float)(d->r >> 8) * (1.0f / 16777216.0f); }
static inline float r11(desk* d) { return r01(d) * 2.0f - 1.0f; }
static inline float vary(desk* d, float v, float by) { return v * (1.0f + by * r11(d)); }
static inline void put(desk* d, int i, float v) { if (d->loop) { i %= d->n; } if (i >= 0 && i < d->n) d->o[i] += v; }
/* a band around f (two poles). q: how narrow */
typedef struct { float lo, bd; } band;
static inline float band_run(band* b, float x, float f, float q)
{
    const float g = 2.0f * sinf(3.1415927f * (f < 7500.0f ? f : 7500.0f) / FS);
    b->lo += g * b->bd; const float hi = x - b->lo - b->bd / q; b->bd += g * hi;
    return b->bd;
}
/* one spark: noise that is gone after `ms` */
static void spark(desk* d, int at, float a, float ms, float f, float q)
{
    band b = { 0, 0 }; const float k = expf(-1.0f / (ms * 0.001f * FS)); const int n = (int)(ms * 0.001f * FS * 5.0f);
    float e = a;
    for (int i = 0; i < n; i++, e *= k) { const float x = r11(d) * e; put(d, at + i, 0.13f * x + 1.2f * band_run(&b, x, f, q)); }
}
/* sparks at random: `rate` a second at first, dying down with `tau` seconds */
static void crackling(desk* d, float from, float len, float rate, float tau, float a, float ms, float f)
{
    for (float t = from; t < from + len;) {
        const float now = rate * expf(-(t - from) / tau);
        if (now < 1.0f) break;
        t += -logf(r01(d) + 1.0e-6f) / now;
        const float big = r01(d); spark(d, (int)(t * FS), a * (0.25f + 0.75f * big * big) * (0.4f + 0.6f * expf(-(t - from) / tau)), ms * (0.5f + r01(d)), vary(d, f, 0.45f), 1.6f);
    }
}
/* the coil: sparks in a row, f0 a second falling (or rising) to f1 with `slide` seconds; rough: how uneven. The sparks of a row are alike
 * (that makes the row a note; if each were another noise it would only hiss), with a little of another noise on each */
static void coil(desk* d, float from, float len, float f0, float f1, float slide, float a, float fade, float rough, float tone, float ms)
{
    float one[2048]; const int many = ms * 0.001f * FS * 5.0f < 2048.0f ? (int)(ms * 0.001f * FS * 5.0f) : 2048;
    { band b = { 0, 0 }; const float k = expf(-1.0f / (ms * 0.001f * FS)); float e = 1.0f; for (int i = 0; i < many; i++, e *= k) one[i] = 1.5f * band_run(&b, (i ? r11(d) : 1.6f) * e, tone, 1.3f); }
    for (float t = 0; t < len;) {
        const float f = f1 + (f0 - f1) * expf(-t / slide), x = t / len, e = expf(-t / fade) * (1.0f - x * x);
        const float v = a * e * (1.0f - rough * 0.6f * r01(d)) * (r01(d) < rough * 0.12f ? 0.2f : 1.0f); const int at = (int)((from + t) * FS);
        for (int i = 0; i < many; i++) put(d, at + i, v * one[i]);
        spark(d, at, v * (0.18f + 0.45f * rough), ms, tone * (0.7f + 0.3f * e) * (1.0f + 0.15f * r11(d)), 1.8f);
        t += (1.0f + rough * 0.35f * r11(d)) / (f > 20.0f ? f : 20.0f);
    }
}
/* low air: a falling sine */
static void push_(desk* d, float from, float f0, float f1, float slide, float a, float fade)
{
    float p = 0; f0 = vary(d, f0, 0.06f); f1 = vary(d, f1, 0.07f); fade = vary(d, fade, 0.10f); const int i0 = (int)(from * FS), n = (int)(fade * 7.0f * FS);
    for (int i = 0; i < n; i++) { const float t = (float)i / FS; p += (f1 + (f0 - f1) * expf(-t / slide)) / FS; put(d, i0 + i, a * sinf(TAU * p) * expf(-t / fade) * (t < 0.0012f ? t / 0.0012f : 1.0f)); }
}
/* noise through a band that moves from f0 to f1 */
static void rush(desk* d, float from, float len, float f0, float f1, float q, float a, float rise, float fade)
{
    band b = { 0, 0 }; const int i0 = (int)(from * FS), n = (int)(len * FS);
    for (int i = 0; i < n; i++) { const float t = (float)i / FS, x = t / len; put(d, i0 + i, a * band_run(&b, r11(d), f0 * powf(f1 / f0, x), q) * (t < rise ? t / rise : expf(-(t - rise) / fade)) * (1.0f - x * x)); }
}
/* metal or glass: a few notes that do not fit together */
static void ring_(desk* d, float from, float f, const float* part, int parts, float a, float fade)
{
    for (int k = 0; k < parts; k++) {
        const float fk = f * part[k] * (1.0f + 0.012f * r11(d)), ak = a / (1.0f + 0.7f * (float)k), tk = fade / (1.0f + 0.45f * (float)k), ph = r01(d);
        if (fk > 16000.0f) continue;
        const int i0 = (int)(from * FS), n = (int)(tk * 6.0f * FS);
        for (int i = 0; i < n; i++) { const float t = (float)i / FS; put(d, i0 + i, ak * sinf(TAU * (fk * t + ph)) * expf(-t / tk) * (t < 0.0004f ? t / 0.0004f : 1.0f)); }
    }
}
/* bright at first, then darker: high notes die first in the air */
static void darken(desk* d, float from, float to, float tau)
{
    float a = 0, b = 0;
    for (int i = 0; i < d->n; i++) {
        const float hz = to + (from - to) * expf(-(float)i / FS / tau), k = 1.0f - expf(-TAU * hz / FS);
        a += k * (d->o[i] - a); b += k * (a - b); d->o[i] = b;
    }
}
static void drive(desk* d, float g) { for (int i = 0; i < d->n; i++) d->o[i] = tanhf(d->o[i] * g); }
/* the same again from the houses: late, dull, quiet */
static void houses(desk* d, float a)
{
    const int at[3] = { (int)(vary(d, 0.061f, 0.12f) * FS), (int)(vary(d, 0.097f, 0.12f) * FS), (int)(vary(d, 0.151f, 0.12f) * FS) };
    float lp = 0, lp2 = 0;
    float* const dry = (float*)malloc((size_t)d->n * sizeof(float)); if (!dry) return;
    memcpy(dry, d->o, (size_t)d->n * sizeof(float));
    for (int i = 0; i < d->n; i++) {
        lp += 0.20f * (dry[i] - lp); lp2 += 0.35f * (lp - lp2);
        for (int k = 0; k < 3; k++) put(d, i + at[k], lp2 * a / (1.0f + 0.7f * (float)k));
    }
    free(dry);
}
static const float k_metal[5] = { 1.0f, 1.483f, 2.136f, 2.917f, 3.862f }, k_glass[4] = { 1.0f, 1.71f, 2.43f, 3.37f };

static void make(desk* d, int kind)
{
    switch (kind) {
    /* the gun: crack, push, and its moving parts */
    case SND_SHORT_FUSE:
        spark(d, 0, 1.3f, 1.6f, 3200, 0.8f); rush(d, 0, 0.09f, 2600, 700, 0.8f, 0.9f, 0.0005f, 0.018f);
        push_(d, 0, vary(d, 210, 0.05f), 58, 0.022f, 1.25f, 0.050f);
        ring_(d, 0.034f, vary(d, 2350, 0.04f), k_metal, 5, 0.10f, 0.011f); ring_(d, 0.071f, vary(d, 1780, 0.04f), k_metal, 5, 0.085f, 0.014f);
        drive(d, 1.5f); houses(d, 0.30f); break;
    case SND_M16HZ:
        spark(d, 0, 1.2f, 1.1f, 4200, 0.8f); rush(d, 0, 0.06f, 3600, 1100, 0.8f, 0.9f, 0.0004f, 0.012f);
        push_(d, 0, vary(d, 240, 0.05f), 74, 0.016f, 1.1f, 0.032f); ring_(d, 0.022f, vary(d, 2900, 0.04f), k_metal, 5, 0.10f, 0.009f);
        drive(d, 1.6f); houses(d, 0.22f); break;
    case SND_COLERAY:
        spark(d, 0, 1.2f, 3.0f, 2100, 0.8f); rush(d, 0, 0.25f, 1500, 260, 0.7f, 1.0f, 0.001f, 0.060f); push_(d, 0, vary(d, 170, 0.05f), 40, 0.045f, 1.5f, 0.120f);
        coil(d, 0, 0.35f, 340, 90, 0.07f, 0.5f, 0.11f, 0.5f, 1500, 1.2f); drive(d, 1.5f); houses(d, 0.34f); break;
    case SND_BOLTACTION:
        spark(d, 0, 1.6f, 2.2f, 3600, 0.7f); rush(d, 0, 0.30f, 3800, 380, 0.7f, 1.2f, 0.0004f, 0.045f); push_(d, 0, vary(d, 240, 0.05f), 38, 0.030f, 1.6f, 0.130f);
        ring_(d, 0.42f, vary(d, 1500, 0.04f), k_metal, 5, 0.09f, 0.016f); ring_(d, 0.58f, vary(d, 1900, 0.04f), k_metal, 5, 0.10f, 0.013f); drive(d, 1.7f); houses(d, 0.42f); break;
    /* the bullets */
    case SND_ZAP:
        spark(d, 0, 1.1f, 1.2f, 5200, 0.9f);
        coil(d, 0, 0.30f, vary(d, 1500, 0.10f), vary(d, 150, 0.10f), 0.034f, 1.00f, 0.060f, 0.35f, 3400, 0.55f);
        rush(d, 0, 0.16f, 6200, 900, 3.0f, 0.55f, 0.001f, 0.030f);
        push_(d, 0, vary(d, 1500, 0.06f), 170, 0.018f, 0.30f, 0.026f);
        crackling(d, 0.045f, 0.42f, 420, 0.095f, 0.55f, 0.55f, 3900); darken(d, 15000, 6000, 0.09f); drive(d, 1.6f); houses(d, 0.20f); break;
    case SND_PINBALL:
        spark(d, 0, 0.9f, 1.4f, 3000, 0.9f);
        coil(d, 0, 0.26f, vary(d, 260, 0.06f), vary(d, 520, 0.06f), 0.070f, 0.85f, 0.085f, 0.25f, 2300, 0.8f);
        ring_(d, 0.002f, vary(d, 640, 0.02f), k_glass, 4, 0.34f, 0.095f); push_(d, 0, 330, vary(d, 120, 0.05f), 0.030f, 0.55f, 0.060f);
        crackling(d, 0.05f, 0.35f, 170, 0.10f, 0.40f, 0.6f, 3400); darken(d, 13000, 5500, 0.10f); drive(d, 1.5f); houses(d, 0.18f); break;
    case SND_TRIPWIRE:
        spark(d, 0, 0.8f, 0.9f, 4600, 0.9f); rush(d, 0, 0.13f, 1100, 6000, 2.6f, 0.95f, 0.008f, 0.040f);
        coil(d, 0.004f, 0.22f, vary(d, 620, 0.05f), vary(d, 300, 0.05f), 0.05f, 0.65f, 0.060f, 0.15f, 2900, 0.6f); push_(d, 0, 260, 80, 0.020f, 0.7f, 0.040f);
        crackling(d, 0.04f, 0.25f, 120, 0.09f, 0.30f, 0.5f, 4600); darken(d, 14000, 6000, 0.10f); drive(d, 1.5f); houses(d, 0.14f); break;
    /* where it lands */
    case SND_BOUNCE:
        spark(d, 0, 1.0f, 0.9f, 4200, 1.0f); ring_(d, 0, vary(d, 980, 0.015f), k_glass, 4, 0.50f, 0.070f); coil(d, 0, 0.14f, 700, 300, 0.03f, 0.55f, 0.035f, 0.3f, 3300, 0.5f);
        push_(d, 0, 300, 130, 0.02f, 0.45f, 0.028f); crackling(d, 0.01f, 0.30f, 230, 0.07f, 0.45f, 0.5f, 4400); darken(d, 14000, 7000, 0.12f); drive(d, 1.4f); houses(d, 0.12f); break;
    case SND_WALL:
        spark(d, 0, 1.1f, 2.0f, 2500, 0.8f); rush(d, 0, 0.10f, 900, 300, 0.8f, 0.9f, 0.0006f, 0.022f); push_(d, 0, 170, 70, 0.02f, 0.7f, 0.034f);
        coil(d, 0, 0.12f, 500, 160, 0.03f, 0.45f, 0.035f, 0.5f, 2700, 0.7f); crackling(d, 0.012f, 0.42f, 520, 0.085f, 0.62f, 0.45f, 4400); darken(d, 13000, 6500, 0.12f); drive(d, 1.5f); houses(d, 0.12f); break;
    case SND_STICK:
        spark(d, 0, 1.0f, 1.0f, 3000, 1.0f); push_(d, 0, 210, 95, 0.015f, 0.8f, 0.025f); ring_(d, 0.001f, vary(d, 1500, 0.02f), k_metal, 4, 0.22f, 0.030f);
        coil(d, 0.055f, 0.26f, 190, vary(d, 430, 0.04f), 0.10f, 0.60f, 0.11f, 0.15f, 2600, 0.7f); drive(d, 1.3f); break;
    case SND_BODY: {
        spark(d, 0, 1.2f, 2.2f, 2300, 0.8f); push_(d, 0, 150, 62, 0.03f, 1.0f, 0.055f);
        float t = 0; while (t < 0.32f) { const float on = 0.03f + 0.05f * r01(d); coil(d, t, on, vary(d, 175, 0.35f), vary(d, 120, 0.2f), 0.03f, 1.0f * expf(-t / 0.16f), 0.09f, 0.9f, vary(d, 2300, 0.3f), 1.3f); t += on + 0.012f * r01(d); }     /* it holds him: short grabs, not one even note */
        crackling(d, 0, 0.40f, 330, 0.13f, 0.55f, 0.6f, 3800); darken(d, 12000, 5000, 0.12f); drive(d, 1.8f); break; }
    case SND_HEAD:
        spark(d, 0, 1.4f, 0.8f, 6200, 1.0f); ring_(d, 0, vary(d, 2150, 0.02f), k_glass, 4, 0.40f, 0.040f); ring_(d, 0.028f, vary(d, 3200, 0.02f), k_glass, 3, 0.25f, 0.050f);
        push_(d, 0, 420, 110, 0.012f, 0.9f, 0.030f); crackling(d, 0.01f, 0.28f, 420, 0.07f, 0.45f, 0.4f, 6500); drive(d, 1.5f); houses(d, 0.10f); break;
    case SND_KILL:
        spark(d, 0, 1.5f, 3.0f, 2600, 0.8f); push_(d, 0, 190, 34, 0.09f, 1.5f, 0.20f);
        coil(d, 0, 0.80f, vary(d, 620, 0.06f), 42, 0.17f, 1.0f, 0.26f, 0.45f, 2600, 1.0f); rush(d, 0, 0.50f, 5200, 300, 1.4f, 0.55f, 0.002f, 0.11f);
        crackling(d, 0.05f, 0.95f, 460, 0.24f, 0.65f, 0.6f, 3900); darken(d, 14000, 3800, 0.22f); drive(d, 1.8f); houses(d, 0.24f); break;
    case SND_DRY:
        ring_(d, 0, vary(d, 2700, 0.05f), k_metal, 5, 0.45f, 0.007f); ring_(d, 0.021f, vary(d, 1900, 0.05f), k_metal, 4, 0.25f, 0.009f); spark(d, 0, 0.6f, 0.5f, 3500, 1.0f);
        for (int k = 0; k < 4; k++) spark(d, (int)((0.030f + 0.11f * r01(d)) * FS), 0.55f * (0.4f + 0.6f * r01(d)), 0.4f, vary(d, 5500, 0.3f), 1.5f);
        break;
    /* the fence */
    case SND_SNAP:
        spark(d, 0, 1.2f, 1.5f, 3300, 0.9f); coil(d, 0, 0.40f, 90, vary(d, 480, 0.05f), 0.09f, 1.0f, 0.14f, 0.3f, 2700, 0.9f); push_(d, 0, 120, 60, 0.05f, 1.1f, 0.09f);
        rush(d, 0, 0.20f, 700, 5200, 2.0f, 0.6f, 0.02f, 0.07f); crackling(d, 0.08f, 0.50f, 320, 0.16f, 0.5f, 0.6f, 4000); darken(d, 13000, 5000, 0.20f); drive(d, 1.6f); houses(d, 0.16f); break;
    case SND_FENCE: {                   /* four seconds that begin where they end: every note fits a whole number of times */
        d->loop = 1;
        const float len = (float)d->n / FS;
        for (int i = 0; i < d->n; i++) {
            const float t = (float)i / FS, w = TAU * t;
            const float breath = 0.75f + 0.15f * sinf(w * 1.25f) + 0.10f * sinf(w * 3.75f + 1.0f);
            d->o[i] += breath * (0.13f * sinf(w * 50.0f) + 0.24f * sinf(w * 100.0f + 0.4f) + 0.17f * sinf(w * 200.25f) + 0.10f * sinf(w * 300.0f + 1.1f) + 0.06f * sinf(w * 500.5f));
        }
        float one[240]; { band b = { 0, 0 }; float e = 1.0f; for (int i = 0; i < 240; i++, e *= 0.978f) one[i] = 1.4f * band_run(&b, (i ? r11(d) : 1.5f) * e, 1900, 1.4f); }
        for (float t = 0; t < len - 0.004f; t += 0.010f) {                       /* a hundred sparks a second: the angry part */
            const float e = 0.30f + 0.25f * sinf(TAU * t * 0.75f) * sinf(TAU * t * 2.5f + 0.7f);
            const int at = (int)((t + 0.0002f * r01(d)) * FS); const float v = 0.75f * e * (0.7f + 0.3f * r01(d));
            for (int i = 0; i < 240; i++) put(d, at + i, v * one[i]);
            spark(d, at, 0.35f * v, 0.9f, vary(d, 2100, 0.25f), 1.8f);
        }
        for (int k = 0; k < 70; k++) spark(d, (int)(r01(d) * (len - 0.01f) * FS), 0.5f * r01(d) * r01(d) + 0.08f, 0.6f, vary(d, 4600, 0.4f), 1.5f);
        for (int k = 0; k < 5; k++) { const float at = r01(d) * len; for (int j = 0; j < 9; j++) spark(d, (int)((at + 0.0045f * (float)j * (0.8f + 0.4f * r01(d))) * FS), 0.75f * (1.0f - 0.09f * (float)j), 0.8f, vary(d, 3400, 0.2f), 1.8f); }
        break; }
    case SND_CHARGE:
        d->loop = 1;
        for (int i = 0; i < d->n; i++) { const float w = TAU * (float)i / FS; d->o[i] += 0.3f * sinf(w * 220.0f + 0.8f * sinf(w * 110.0f)) + 0.12f * sinf(w * 441.0f) * (0.6f + 0.4f * sinf(w * 7.0f)); }
        for (float t = 0; t < 1.996f; t += 1.0f / 110.0f) spark(d, (int)(t * FS), 0.22f * (0.7f + 0.3f * r01(d)), 0.6f, vary(d, 3000, 0.2f), 2.0f);
        break;
    /* the reticle: small and dry, only for his ears */
    case SND_TICK: ring_(d, 0, vary(d, 2300, 0.03f), k_glass, 2, 0.8f, 0.006f); spark(d, 0, 0.5f, 0.35f, 5000, 1.0f); break;
    case SND_TICK_HEAD: ring_(d, 0, 2500, k_glass, 3, 0.7f, 0.010f); ring_(d, 0.034f, vary(d, 3750, 0.01f), k_glass, 2, 0.8f, 0.014f); spark(d, 0, 0.5f, 0.35f, 6000, 1.0f); break;
    case SND_TICK_KILL: ring_(d, 0, 1480, k_glass, 3, 0.8f, 0.016f); ring_(d, 0.045f, vary(d, 1110, 0.01f), k_glass, 3, 0.9f, 0.034f); push_(d, 0, 260, 120, 0.02f, 0.6f, 0.035f); spark(d, 0, 0.6f, 0.5f, 4500, 1.0f); break;
    /* the guns that do more. The loaded shot: everything that was wound up lets go at once */
    case SND_LOADED:
        spark(d, 0, 1.6f, 2.4f, 2900, 0.8f); push_(d, 0, vary(d, 260, 0.05f), 40, 0.040f, 1.5f, 0.13f);
        coil(d, 0, 0.55f, vary(d, 2100, 0.06f), 95, 0.060f, 1.0f, 0.15f, 0.40f, 3000, 0.8f); rush(d, 0, 0.30f, 7000, 500, 1.2f, 0.9f, 0.0006f, 0.060f);
        crackling(d, 0.04f, 0.80f, 620, 0.17f, 0.65f, 0.6f, 4000); darken(d, 15000, 4500, 0.16f); drive(d, 1.8f); houses(d, 0.30f); break;
    case SND_JUMP:                      /* from one to the next: a whip */
        spark(d, 0, 1.2f, 1.0f, 4600, 0.9f); coil(d, 0, 0.13f, vary(d, 380, 0.08f), vary(d, 1500, 0.08f), 0.035f, 1.0f, 0.050f, 0.30f, 3300, 0.6f);
        rush(d, 0, 0.10f, 1800, 7000, 2.2f, 0.7f, 0.004f, 0.030f); push_(d, 0, 260, 90, 0.018f, 0.6f, 0.035f); crackling(d, 0.02f, 0.24f, 480, 0.06f, 0.55f, 0.5f, 4600); darken(d, 15000, 6500, 0.09f); drive(d, 1.6f); break;
    case SND_LASER: {                   /* a hard tone that falls out of hearing's top, thunder behind it, and the air that closes again */
        spark(d, 0, 1.7f, 0.9f, 5600, 0.8f); push_(d, 0, vary(d, 330, 0.05f), 33, 0.035f, 1.5f, 0.17f);
        float a = 0, b = 0; const float hi = vary(d, 3300, 0.05f), lo = vary(d, 210, 0.05f);
        for (int i = 0; i < d->n; i++) { const float t = (float)i / FS, f = lo + (hi - lo) * expf(-t / 0.055f); a += f / FS; b += f * 1.507f / FS; put(d, i, (0.75f * sinf(TAU * a + 1.6f * sinf(TAU * b)) + 0.25f * sinf(TAU * 2.0f * a)) * expf(-t / 0.085f) * (t < 0.0006f ? t / 0.0006f : 1.0f)); }
        rush(d, 0, 0.60f, 5200, 160, 0.8f, 1.0f, 0.0005f, 0.12f); crackling(d, 0.05f, 1.0f, 260, 0.26f, 0.45f, 0.6f, 4300); darken(d, 16000, 3200, 0.17f); drive(d, 1.8f); houses(d, 0.45f); break; }
    case SND_BALL: {                    /* three seconds that begin where they end: it turns, and every turn swallows a breath of air */
        d->loop = 1;
        for (int i = 0; i < d->n; i++) {
            const float t = (float)i / FS, w = TAU * t, turn = 0.5f + 0.5f * sinf(w * 7.0f), slow = 0.8f + 0.2f * sinf(w * 1.0f + 0.6f);
            d->o[i] += slow * ((0.20f + 0.16f * turn) * sinf(w * 62.0f + 0.9f * sinf(w * 31.0f)) + (0.05f + 0.16f * turn * turn) * sinf(w * 186.0f + 1.4f * sinf(w * 93.0f)) + 0.05f * turn * sinf(w * 559.0f));
        }
        for (int k = 0; k < 21; k++) {      /* the breaths: noise that rises and is cut off */
            band b = { 0, 0 }; const int at = (int)((float)k / 7.0f * FS), n = (int)(0.125f * FS);
            for (int i = 0; i < n; i++) { const float x = (float)i / (float)n; put(d, at + i, 0.42f * band_run(&b, r11(d), 500.0f * powf(6.5f, x), 2.4f) * x * x * (x > 0.94f ? (1.0f - x) / 0.06f : 1.0f)); }
        }
        for (int k = 0; k < 110; k++) spark(d, (int)(r01(d) * 2.99f * FS), 0.42f * r01(d) * r01(d) + 0.06f, 0.6f, vary(d, 4200, 0.4f), 1.5f);
        break; }
    case SND_BURST:                     /* everything it drank comes out */
        rush(d, 0, 0.012f, 1500, 7000, 1.4f, 0.8f, 0.009f, 0.003f);
        spark(d, (int)(0.008f * FS), 1.8f, 3.5f, 2200, 0.7f); push_(d, 0.008f, vary(d, 170, 0.05f), 26, 0.075f, 2.0f, 0.30f); push_(d, 0.008f, 420, 70, 0.03f, 0.9f, 0.07f);
        rush(d, 0.008f, 0.90f, 4600, 140, 0.7f, 1.3f, 0.001f, 0.17f); coil(d, 0.010f, 0.90f, vary(d, 900, 0.06f), 38, 0.13f, 1.0f, 0.24f, 0.55f, 2500, 1.1f);
        crackling(d, 0.05f, 1.50f, 640, 0.36f, 0.70f, 0.6f, 4000); darken(d, 15000, 2800, 0.26f); drive(d, 2.0f); houses(d, 0.40f); break;
    }
}
int pc_guns_sound_make(void)
{
    for (int k = 0; k < SND_COUNT; k++) {
        /* one loudness for a kind, not for each: a round that turned out weaker stays weaker */
        for (int j = 0; j < k_snd[k].many; j++) {
            desk d = { .r = 0x9E3779B9u * (uint32_t)(k * 8 + j + 1) | 1u, .n = (int)(k_snd[k].sec * FS) };
            if (!(d.o = (float*)calloc((size_t)d.n, sizeof(float)))) return 0;
            for (int i = 0; i < 8; i++) r01(&d);
            make(&d, k);
            float hp = 0, was = 0, top = 1.0e-6f;
            if (!d.loop) for (int i = 0; i < d.n; i++) { hp = 0.9975f * (hp + d.o[i] - was); was = d.o[i]; d.o[i] = hp; }            /* no standing push of the speaker */
            for (int i = 0; i < d.n; i++) { if (!(fabsf(d.o[i]) < 1.0e6f)) d.o[i] = 0; if (fabsf(d.o[i]) > top) top = fabsf(d.o[i]); }
            const float g = k_snd[k].peak / top; const int out = d.loop ? 0 : d.n / 6;
            for (int i = 0; i < d.n; i++) d.o[i] *= g * (i >= d.n - out ? (float)(d.n - 1 - i) / (float)out : 1.0f);
            s_snd[k][j].s = d.o; s_snd[k][j].n = d.n;
        }
    }
    return 1;
}
const float* pc_guns_sound_get(int kind, int which, int* samples, const char** name)
{
    if (kind < 0 || kind >= SND_COUNT || which < 0 || which >= k_snd[kind].many) return 0;
    *samples = s_snd[kind][which].n; *name = k_snd[kind].name;
    return s_snd[kind][which].s;
}

/* ---- the voices ----------------------------------------------------------------------------------------------------------------------- */
#define VOICES 40
typedef struct {
    const float* s; int n, loop, late;          /* late: samples until it begins */
    double at, rate;
    float g[2], to[2], cut, lp[2];              /* left / right now and where they go; how dull (one pole) */
    uint32_t tag;                               /* a loop's owner */
    int held;                                   /* a loop is still wanted */
} voice;
static voice s_v[VOICES];
static struct {
    uint32_t seen[256], n_seen, frame, shots, dry; int first;
    double time; int still;                     /* samples since the world's clock last moved */
    float open;                                 /* 1 = plays, 0 = the game stands still */
    float eye[3], right[3]; int have_ear;
    uint8_t last[SND_COUNT]; uint32_t rnd;
} s_m = { .rnd = 0x1234567u };

static float chance(void) { s_m.rnd ^= s_m.rnd << 13; s_m.rnd ^= s_m.rnd >> 17; s_m.rnd ^= s_m.rnd << 5; return (float)(s_m.rnd >> 8) * (1.0f / 16777216.0f); }
/* how loud and where; p = 0: in his ears */
static void place(const float* p, float gain, float near_, float g[2], float* cut)
{
    float pan = 0, d = 0;
    if (p && s_m.have_ear && pcg_fine(p)) {
        float v[3]; pcg_sub(v, p, s_m.eye); d = pcg_len(v);
        const float k = d > 1.0f ? pcg_dot(v, s_m.right) / d : 0.0f;
        pan = pcg_clamp(k, -1, 1) * pcg_clamp(d / 250.0f, 0, 1) * 0.75f;
    }
    const float far_ = near_ / (near_ + (d > near_ * 0.5f ? d - near_ * 0.5f : 0.0f)), a = gain * far_ * (1.0f - pcg_clamp((d - 6000.0f) / 5000.0f, 0, 1));
    g[0] = a * sqrtf(0.5f * (1.0f - pan)) * 1.41421356f; g[1] = a * sqrtf(0.5f * (1.0f + pan)) * 1.41421356f;
    const float hz = 17000.0f / (1.0f + d / 2200.0f);
    *cut = pcg_clamp(1.0f - expf(-TAU * hz / FS), 0.05f, 1.0f);
}
static voice* say(int kind, const float* p, float gain, float near_, float pitch, float late)
{
    if (kind < 0 || kind >= SND_COUNT) return 0;
    const int many = k_snd[kind].many;
    int which = (int)(chance() * (float)many); if (which >= many) which = many - 1;
    if (many > 1 && which == s_m.last[kind]) which = (which + 1) % many;
    s_m.last[kind] = (uint8_t)which;
    if (!s_snd[kind][which].s) return 0;
    voice* v = 0; float least = 1.0e9f;
    for (int k = 0; k < VOICES && !(v && !v->s); k++) {         /* a free one, else the one of which the least is left */
        voice* c = &s_v[k];
        if (!c->s) { v = c; break; }
        if (c->loop) continue;
        const float left = (c->to[0] + c->to[1]) * (float)(1.0 - c->at / (double)c->n);
        if (left < least) { least = left; v = c; }
    }
    if (!v) return 0;
    memset(v, 0, sizeof *v);
    place(p, gain, near_, v->to, &v->cut);
    if (v->to[0] + v->to[1] < 0.0008f) return 0;
    v->s = s_snd[kind][which].s; v->n = s_snd[kind][which].n; v->rate = (double)pitch; v->late = late > 0 ? (int)(late * FS) : 0;
    v->g[0] = v->to[0]; v->g[1] = v->to[1];
    return v;
}
static void hold(int kind, uint32_t tag, const float p[3], float gain, float near_, float pitch)      /* a loop that is there as long as it is asked for */
{
    voice* v = 0;
    for (int k = 0; k < VOICES; k++) if (s_v[k].s && s_v[k].loop && s_v[k].tag == tag) { v = &s_v[k]; break; }
    if (!v) {
        if (!(v = say(kind, p, gain, near_, pitch, 0))) return;
        v->loop = 1; v->tag = tag; v->g[0] = v->g[1] = 0; v->at = (double)chance() * 0.9 * (double)v->n;
    } else place(p, gain, near_, v->to, &v->cut);
    v->rate = (double)pitch; v->held = 1;
}
static int fresh(uint32_t id) { for (int k = 0; k < 256; k++) if (s_m.seen[k] == id) return 0; s_m.seen[s_m.n_seen++ & 255u] = id; return 1; }

void pc_guns_sound_feed(const pc_guns_state* st, const pc_shot* shot, int n)
{
    if (st->time != s_m.time) { if (st->time < s_m.time - 0.5) s_m.first = 0; s_m.time = st->time; s_m.still = 0; }
    s_m.frame = st->frame;
    s_m.have_ear = pcg_fine(st->cam_eye) && pcg_fine(st->cam_right) && st->cam_tan[0] > 0;
    if (s_m.have_ear) { memcpy(s_m.eye, st->cam_eye, 12); memcpy(s_m.right, st->cam_right, 12); }
    const int first = !s_m.first; s_m.first = 1;                 /* what flew before we began is not news */
    if (first) s_m.dry = st->dry_count;
    for (int k = 0; k < VOICES; k++) s_v[k].held = 0;
    int zapped = 0, balls = 0; float fence_at[3] = { 0, 0, 0 }, fence_d = 1.0e9f; int fences = 0; float fence_g = 0;
    for (int i = 0; i < n; i++) {
        const pc_shot* e = &shot[i];
        if (e->kind <= PC_SHOT_NONE || e->kind > PC_SHOT_BEAM || !pcg_fine(e->a) || !pcg_fine(e->b) || !(e->age >= 0.0f)) continue;
        const int is_new = fresh(e->id) && !first && e->age < 0.25f;
        const float p = 0.965f + 0.07f * chance(), g = 0.88f + 0.12f * chance();
        const int foe = (e->what & PC_HIT_ENEMY) != 0, down = (e->what & PC_HIT_DEFEATED) != 0, head = (e->what & PC_HIT_HEAD) != 0;
        switch (e->kind) {
        case PC_SHOT_FLASH: if (is_new) {
            const int w = e->weapon > PC_GUN_AMP && e->weapon < PC_GUN_COUNT ? e->weapon : PC_GUN_SHORT_FUSE, b = e->bullet >= 0 && e->bullet < PC_BULLET_COUNT ? e->bullet : 0;
            const float big = w == PC_GUN_BOLTACTION || w == PC_GUN_COLERAY ? 1.15f : 1.0f;
            say(SND_SHORT_FUSE + w - PC_GUN_SHORT_FUSE, e->a, 0.46f * g * big, 900, p, 0);
            if (w == PC_GUN_M16HZ && e->power > 0.0f) say(SND_LOADED, e->a, (0.42f + 0.33f * pcg_clamp(e->power, 0, 1)) * g, 1300, p * (1.12f - 0.12f * pcg_clamp(e->power, 0, 1)), 0);
            else if (w == PC_GUN_BOLTACTION) { say(SND_LASER, e->a, 0.76f * g, 1700, p, 0); say(SND_ZAP + b, e->a, 0.24f * g, 900, p, 0); }
            else say(SND_ZAP + b, e->a, (w == PC_GUN_M16HZ ? 0.50f : w == PC_GUN_COLERAY ? 0.40f : 0.62f) * g * big, 900, p * (0.98f + 0.04f * chance()) * (w == PC_GUN_M16HZ ? 1.12f : 1.0f), 0);      /* (three in a row: lighter, each a little higher) */
            } break;
        case PC_SHOT_HIT: if (is_new) {
            float late = 0;
            if (e->bullet != PC_BULLET_PINBALL)         /* it is heard when the bolt that is seen gets there (as pc_guns_fx.c) */
                for (int k = 0; k < n; k++) { const pc_shot* t = &shot[k]; if (t->kind == PC_SHOT_TRACER && t->speed > 100.0f && fabsf(t->age - e->age) <= 0.004f && pcg_apart(t->b, e->a) <= 5.0f) { late = pcg_clamp(t->start + pcg_apart(t->a, t->b) / t->speed - e->age, 0, 0.4f); break; } }
            if (foe) {
                say(SND_BODY, e->a, 0.50f * g, 1100, p, late);
                if (head) say(SND_HEAD, e->a, 0.55f * g, 1400, p, late);
                if (down) say(SND_KILL, e->a, 0.70f * g, 1600, p, late + 0.02f);
                say(down ? SND_TICK_KILL : head ? SND_TICK_HEAD : SND_TICK, 0, down ? 0.30f : head ? 0.26f : 0.20f, 1000, down || head ? 1.0f : p, late);
            } else if (e->bullet == PC_BULLET_PINBALL) say(SND_BOUNCE, e->a, 0.58f * g, 1000, (0.94f + 0.085f * (float)(e->n > 0 ? e->n < 8 ? e->n : 8 : 0)) * p, late);      /* each bounce a little higher */
            else if (e->bullet != PC_BULLET_TRIPWIRE) say(SND_WALL, e->a, 0.50f * g, 800, p, late);
            } break;
        case PC_SHOT_CHAIN: if (is_new) say(SND_JUMP, e->a, (0.42f + 0.20f * pcg_clamp(e->power, 0, 1)) * g, 1300, (0.94f + 0.07f * (float)(e->n > 0 ? e->n < 8 ? e->n : 8 : 0)) * p, 0); break;       /* each jump a little higher */
        case PC_SHOT_BALL: if (balls < 3) {              /* it hums where it is; the nearer its burst, the faster and louder it turns */
            const float x = e->what ? pcg_clamp(e->power, 0, 1) : 0.0f; balls++;
            hold(SND_BALL, 16u + (e->id & 0xFFFFu), e->a, (0.30f + 0.34f * x) * pcg_clamp(e->age / 0.08f, 0, 1), 900, 0.92f + 0.95f * x * x);
            } break;
        case PC_SHOT_BURST: if (is_new) say(SND_BURST, e->a, 0.78f * (0.92f + 0.08f * chance()), 2600, p, 0); break;
        case PC_SHOT_MINE: if (is_new) say(SND_STICK, e->a, 0.55f * g, 900, p, 0); break;
        case PC_SHOT_FENCE: {
            float d[3], q[3]; pcg_sub(d, e->b, e->a); const float l2 = pcg_dot(d, d);
            float x[3]; pcg_sub(x, s_m.have_ear ? s_m.eye : st->cole, e->a);
            pcg_lerp(q, e->a, e->b, l2 > 1.0f ? pcg_clamp(pcg_dot(x, d) / l2, 0, 1) : 0.0f);             /* heard from where it is nearest */
            if (is_new) say(SND_SNAP, q, 0.66f * g, 1200, p, 0);
            const float away = pcg_apart(q, s_m.have_ear ? s_m.eye : st->cole), left = e->life - e->age;
            fences++;
            if (away < fence_d) { fence_d = away; memcpy(fence_at, q, 12); fence_g = pcg_clamp(left / 0.3f, 0, 1) * (left < 1.6f ? 0.55f + 0.45f * chance() : 1.0f); }
            } break;
        case PC_SHOT_ZAPPED: if (is_new && zapped++ < 3) {
            say(SND_BODY, e->a, (e->weapon == PC_GUN_COLERAY ? 0.26f : 0.62f) * g, 1200, 0.88f * p, 0);          /* (the ColeRay's ball: four small ones a second for everybody it holds) */
            if (down) { say(SND_KILL, e->a, 0.62f * g, 1500, p, 0.02f); say(SND_TICK_KILL, 0, 0.26f, 1000, 1, 0); }
            } break;
        }
    }
    if (fences) hold(SND_FENCE, 1u, fence_at, 0.42f * fence_g * (fences > 1 ? 1.15f : 1.0f), 420, 1.0f);                   /* one hum, of the nearest */
    if (st->out && st->charge > 0.02f) hold(SND_CHARGE, 2u, 0, 0.10f + 0.22f * pcg_clamp(st->charge, 0, 1), 1000, 0.8f + 1.2f * pcg_clamp(st->charge, 0, 1));
    if (st->dry_count != s_m.dry) { s_m.dry = st->dry_count; const float at[3] = { st->cole[0], st->cole[1], st->cole[2] + 135.0f }; say(SND_DRY, at, 0.42f, 900, 0.96f + 0.08f * chance(), 0); }
    for (int k = 0; k < VOICES; k++) if (s_v[k].loop && !s_v[k].held) s_v[k].to[0] = s_v[k].to[1] = 0;
}
void pc_guns_sound_render(float* out, int frames, float volume)
{
    s_m.still += frames;
    const float want = s_m.still < (int)(0.2f * FS) ? 1.0f : 0.0f;          /* the world's clock stands: a pause, a film, a loading picture */
    if (want == 0.0f && s_m.open <= 0.0f) {                                 /* (the voices wait where they are, but not for long: no old tail after a loading picture) */
        if (s_m.still > 3 * FS && s_m.still - frames <= 3 * FS) for (int k = 0; k < VOICES; k++) s_v[k].s = 0;
        if (s_m.still > 8 * FS) s_m.still = 8 * FS;
        return;
    }
    { int any = 0; for (int k = 0; k < VOICES && !any; k++) any = s_v[k].s != 0; if (!any) { s_m.open = want; return; } }
    float bus[2 * 512];
    while (frames > 0) {
        const int n = frames < 512 ? frames : 512;
        int any = 0;
        memset(bus, 0, (size_t)n * 2u * sizeof(float));
        for (int k = 0; k < VOICES; k++) {
            voice* v = &s_v[k];
            if (!v->s) continue;
            any = 1;
            for (int i = 0; i < n; i++) {
                if (v->late > 0) { v->late--; continue; }
                int a = (int)v->at;
                if (a >= v->n - 1) { if (!v->loop) { v->s = 0; break; } if (a >= v->n) { v->at -= (double)v->n; a = (int)v->at; } }
                const float f = (float)(v->at - (double)a), x = v->s[a] + (v->s[a + 1 < v->n ? a + 1 : 0] - v->s[a]) * f;
                v->at += v->rate;
                v->lp[0] += v->cut * (x - v->lp[0]);
                for (int c = 0; c < 2; c++) { v->g[c] += (v->to[c] - v->g[c]) * 0.0012f; bus[2 * i + c] += v->lp[0] * v->g[c]; }
            }
            if (v->s && v->loop && v->to[0] + v->to[1] <= 0.0f && v->g[0] + v->g[1] < 0.0004f) v->s = 0;
        }
        for (int i = 0; i < n; i++) {
            if (s_m.open != want) { s_m.open += want > s_m.open ? 1.0f / (0.02f * FS) : -1.0f / (0.05f * FS); s_m.open = pcg_clamp(s_m.open, 0, 1); }
            if (!any) continue;
            for (int c = 0; c < 2; c++) { const float x = bus[2 * i + c] * volume, y = x > -3.0f && x < 3.0f ? x * (27.0f + x * x) / (27.0f + 9.0f * x * x) : x > 0 ? 1.0f : -1.0f; out[2 * i + c] += 0.92f * y * s_m.open; }        /* many at once press together instead of breaking */
        }
        out += 2 * n; frames -= n;
    }
}

/* ---- in the game ----------------------------------------------------------------------------------------------------------------------- */
#define LEVEL 0.42f                              /* against the game's own mix: a shot is as loud as the loudest hundredth of its fights (-16 dB over 50 ms), not more */
extern unsigned char* vm_base;
#define EFFECTS_VOLUME 0x00A6576Cu              /* the game's own setting: music, EFFECTS, dialogue (a number 0 .. 1 each) */
static volatile int s_state;                    /* 0 not asked, 1 being made, 2 ready, -1 off */
static float s_volume = 1.0f;
#ifdef _WIN32
static DWORD WINAPI maker(void* x) { (void)x; const int ok = pc_guns_sound_make(); __atomic_store_n(&s_state, ok ? 2 : -1, __ATOMIC_RELEASE); return 0; }
#else
static void* maker(void* x) { (void)x; const int ok = pc_guns_sound_make(); __atomic_store_n(&s_state, ok ? 2 : -1, __ATOMIC_RELEASE); return 0; }
#endif
static void begin(void)
{
    const char* e = getenv("PS3_PC_GUNS_SOUND");
    if (!pc_guns_on() || (e && *e && atoi(e) <= 0)) { s_state = -1; return; }
    if (e && atoi(e) > 1) s_volume = pcg_clamp((float)atoi(e) / 100.0f, 0, 2);
    s_state = 1;
#ifdef _WIN32
    HANDLE h = CreateThread(0, 0, maker, 0, 0, 0);
    if (h) { SetThreadPriority(h, THREAD_PRIORITY_BELOW_NORMAL); CloseHandle(h); } else s_state = -1;
#else
    pthread_t t; if (pthread_create(&t, 0, maker, 0) == 0) pthread_detach(t); else s_state = -1;
#endif
    fprintf(stderr, "[guns] own sounds: being made\n");
}
float pc_effects_volume(void)
{
    float v = 1.0f;
    if (vm_base) { const unsigned char* p = vm_base + EFFECTS_VOLUME; const uint32_t w = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; float g; memcpy(&g, &w, 4); if (g >= 0.0f && g <= 1.0f) v = g; }
    return v;
}
void pc_guns_sound_mix(float* out, int frames)
{
    const int now = __atomic_load_n(&s_state, __ATOMIC_ACQUIRE);
    if (now != 2) { if (!now) begin(); return; }
    static pc_guns_state st; static pc_shot shot[PC_SHOTS_MAX];
    if (!pc_guns_read(&st)) return;
    if (st.frame != s_m.frame || !s_m.first) { uint32_t f; const int n = pc_guns_shots_read(shot, PC_SHOTS_MAX, &f); pc_guns_sound_feed(&st, shot, n); }
    pc_guns_sound_render(out, frames, pc_effects_volume() * s_volume * LEVEL);
}
