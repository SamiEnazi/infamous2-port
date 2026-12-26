/* inf2_shadowdist.c -- how far the sharp sun shadows reach (GitHub #213, #210). Title knowledge for the v1.04 EBOOT.
 *
 * The game draws the sun's shadows in rings round the camera, each with a map of its own. 0x2F4E20 reads where they end from the
 * table at 0x9DA0F8, in centimetres (9.1 m and 30 m; 3 m before them in the scenes that have a fourth map); the last map covers
 * everything the light reaches. In play the maps are 9, 35 and 197 m wide, all with the same number of texels, and the filter is as
 * many texels wide in each, so a shadow gets coarser and softer by 4 x at the first border and by 6 x at the second, 30 m from the
 * camera: a wall across the street had a sharp shadow from near and a pale smear from a few steps further back.
 *
 * PS3_SHADOW_DISTANCE=<k>, 1..3: the rings end k times further out. At 2 the maps are 20, 85 and 197 m wide: the last border is
 * 60 m away, and the step there is 2 x. More than 2 gains nothing: at 3 the middle map is 160 m wide, nearly the last one. The
 * PS3's maps had 1024 texels, the port's have 2048 or 4096, so at 2 the ground at Cole's feet still has the PS3's detail or more;
 * a ring that covers more ground holds more casters, all of them things one can see a shadow of (leaving out the small ones saves
 * nothing): in the crowd of m07 1,096 caster draws a frame instead of 751, 7 % off the frame rate; in flight no loss. So without
 * the variable it is 2, and 1 (the game's) at the quality levels Low and Medium and where the maps have the PS3's size.
 * Live (F2 > Lighting and effects > Shadow distance). Only the main thread reads the table, once a frame: a value written
 * between two reads gives one frame with one old ring.
 */
#include "../../include/ps3emu/ps3_settings.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern uint8_t* vm_base;

#define RING_TABLE 0x009DA0F8u
#define RINGS 3
static const float kRing[RINGS] = { 300.0f, 910.0f, 3000.0f };
static float s_k = 1.0f;

static float rd(uint32_t ea) { uint32_t v; memcpy(&v, vm_base + ea, 4); v = __builtin_bswap32(v); float f; memcpy(&f, &v, 4); return f; }
static void wr(uint32_t ea, float f) { uint32_t v; memcpy(&v, &f, 4); v = __builtin_bswap32(v); memcpy(vm_base + ea, &v, 4); }

float inf2_shadowdist_get(void) { return s_k; }

static int apply(const char* v)
{
    char* end = NULL;
    const char* res = getenv("PS3RECOMP_SHADOW_RES"), *level = getenv("PS3_QUALITY_PRESET");
    const int light = (res && *res && atof(res) < 1.5) || (level && (!strcmp(level, "low") || !strcmp(level, "medium")));
    float k = v && *v ? strtof(v, &end) : light ? 1.0f : 2.0f;
    if ((v && *v && end == v) || !isfinite(k)) return 0;
    k = k < 1.0f ? 1.0f : k > 3.0f ? 3.0f : k;
    for (uint32_t i = 0; i < RINGS; i++)     /* only over the game's own numbers or ours: another title or update has other data here */
        if (!(fabsf(rd(RING_TABLE + 4u * i) - kRing[i] * s_k) <= 0.5f)) {
            fprintf(stderr, "[shadowdist] off: the table at 0x%08X is not the one expected\n", RING_TABLE);
            return 0;
        }
    for (uint32_t i = 0; i < RINGS; i++) wr(RING_TABLE + 4u * i, kRing[i] * k);
    if (k != s_k) fprintf(stderr, "[shadowdist] sharp sun shadows reach x%.2f: rings end at %.1f, %.1f and %.1f m (PS3_SHADOW_DISTANCE)\n",
                          (double)k, (double)(kRing[0] * k / 100.0f), (double)(kRing[1] * k / 100.0f), (double)(kRing[2] * k / 100.0f));
    s_k = k;
    return 1;
}

void inf2_shadowdist_install(void)
{
    ps3_setting_register("PS3_SHADOW_DISTANCE", apply);
    apply(getenv("PS3_SHADOW_DISTANCE"));
}
