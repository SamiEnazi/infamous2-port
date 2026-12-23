/* pc_light_shadow.c -- the table of pc_light_shadow.h and its reading. */
#include "pc_light_shadow.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ps3emu/ps3_settings.h"

/*                                                                              default   lo     hi       Low  Medium High Ultra */
static const struct pc_ls_knob s_knob[PC_LS_COUNT] = {
    [PC_LS_CLUSTER]          = { "PS3_PC_LIGHT_CLUSTER", "Light lists per cluster, lit pixels only",
                                                                                1.0f, 0.0f,   1.0f, { 1.0f, 1.0f, 1.0f, 1.0f } },
    [PC_LS_LIGHT_CUT]        = { "PS3_PC_LIGHT_CUT", "Where a light ends, in steps of the light buffer",
                                                                                1.0f, 0.0f,  32.0f, { 6.0f, 2.0f, 1.0f, 0.0f } },
    [PC_LS_LIGHT_MIN_PX]     = { "PS3_PC_LIGHT_MIN_PX", "Lights smaller than this many pixels fade out",
                                                                                1.0f, 0.0f,  64.0f, { 6.0f, 2.0f, 1.0f, 0.0f } },
    /* off since 2026-12-22: build p10 drew 5,000 shadow casters a frame where inf2_shadowcache.c (the far map every third frame)
     * drew 2,500, same route. pc/shadow2 has changed that: a frame draws a part of what the game culls for it, the far map only
     * on the older cache's frames. On again when a run's [pcshadow] lines show it ("frames above it 0") on the crowd, flight and
     * fight routes. */
    [PC_LS_SHADOW]           = { "PS3_PC_SHADOW", "Sun shadow maps redrawn when they have to be",
                                                                                0.0f, 0.0f,   1.0f, { 0.0f, 0.0f, 0.0f, 0.0f } },
    [PC_LS_SH_PER_FRAME]     = { "PS3_PC_SHADOW_PER_FRAME", "Kept shadow maps redrawn in one frame at most",
                                                                                1.0f, 1.0f,   2.0f, { 1.0f, 1.0f, 1.0f, 2.0f } },
    [PC_LS_SH_MID_DRIFT]     = { "PS3_PC_SHADOW_MID_DRIFT", "Middle map: texels the view may reach past its edge",
                                                                                8.0f, 0.0f, 256.0f, { 24.0f, 12.0f, 8.0f, 0.0f } },
    [PC_LS_SH_FAR_DRIFT]     = { "PS3_PC_SHADOW_FAR_DRIFT", "Far map: texels the view may reach past its edge",
                                                                               16.0f, 0.0f, 256.0f, { 48.0f, 24.0f, 16.0f, 0.0f } },
    [PC_LS_SH_MID_AGE]       = { "PS3_PC_SHADOW_MID_AGE", "Middle map: what stands still in it redrawn after at most this many frames",
                                                                                8.0f, 1.0f, 120.0f, { 16.0f, 12.0f, 8.0f, 1.0f } },
    [PC_LS_SH_FAR_AGE]       = { "PS3_PC_SHADOW_FAR_AGE", "Far map: what stands still in it redrawn after at most this many frames",
                                                                               16.0f, 1.0f, 240.0f, { 32.0f, 24.0f, 16.0f, 1.0f } },
    [PC_LS_SH_CASTER_TEXELS] = { "PS3_PC_SHADOW_CASTER_TEXELS", "Casters smaller than this many shadow texels are left out",
                                                                                1.0f, 0.0f,  16.0f, { 2.0f, 1.5f, 1.0f, 0.5f } },
    [PC_LS_JOBS]             = { "PS3_PC_LIGHT_JOBS", "Light jobs that would do nothing are not started",
                                                                                1.0f, 0.0f,   1.0f, { 1.0f, 1.0f, 1.0f, 1.0f } },
};
const char* const pc_ls_shadow_res_level[PC_LS_LEVELS] = { "1", "2", "2", "4" };

volatile int   g_pc_ls_ready;
volatile float g_pc_ls[PC_LS_COUNT];
static volatile unsigned s_gen = 1;
static unsigned char s_own[PC_LS_COUNT];        /* the variable is set: the player's value, presets leave it */
static int s_level = -1;                        /* the preset in effect, -1 = the defaults */

static float base_of(int id) { return s_level >= 0 ? s_knob[id].level[s_level] : s_knob[id].def; }
static int store(int id, float v)
{
    const struct pc_ls_knob* k = &s_knob[id];
    if (!isfinite(v)) return 0;
    v = v < k->lo ? k->lo : v > k->hi ? k->hi : v;
    if (g_pc_ls[id] != v) { g_pc_ls[id] = v; __atomic_add_fetch(&s_gen, 1u, __ATOMIC_RELEASE); }
    return 1;
}
/* every variable again (ps3_setting_apply has set the environment before it calls this) */
static int reread(const char* unused)
{
    (void)unused;
    for (int i = 0; i < PC_LS_COUNT; i++) {
        const char* e = getenv(s_knob[i].env);
        char* end = NULL;
        const float v = (e && *e) ? strtof(e, &end) : 0.0f;
        s_own[i] = (e && *e && end != e && isfinite(v));
        store(i, s_own[i] ? v : base_of(i));
    }
    return 1;
}
void pc_ls_init(void)
{
    static volatile int once;
    if (__atomic_exchange_n(&once, 1, __ATOMIC_ACQ_REL)) return;
    reread(NULL);
    for (int i = 0; i < PC_LS_COUNT; i++) ps3_setting_register(s_knob[i].env, reread);
    char b[512]; int n = 0; b[0] = 0;
    for (int i = 0; i < PC_LS_COUNT && n < (int)sizeof b - 64; i++)
        n += snprintf(b + n, sizeof b - (size_t)n, " %s=%g%s", s_knob[i].env + 7, (double)g_pc_ls[i], s_own[i] ? "*" : "");
    fprintf(stderr, "[lights] knobs (PS3_PC_<name>; * = set by the player):%s\n", b);
    __atomic_store_n(&g_pc_ls_ready, 1, __ATOMIC_RELEASE);
}
float pc_ls_slow(int id)
{
    if (id < 0 || id >= PC_LS_COUNT) return 0.0f;
    pc_ls_init();
    if (__atomic_load_n(&g_pc_ls_ready, __ATOMIC_ACQUIRE)) return g_pc_ls[id];
    return s_knob[id].def;                      /* another thread is reading the environment right now */
}
const struct pc_ls_knob* pc_ls_knob_get(int id) { return id >= 0 && id < PC_LS_COUNT ? &s_knob[id] : NULL; }
int pc_ls_set(int id, float value)
{
    if (id < 0 || id >= PC_LS_COUNT) return 0;
    pc_ls_init();
    return store(id, value);
}
void pc_ls_preset(int level)
{
    if (level < 0 || level >= PC_LS_LEVELS) return;
    pc_ls_init();
    s_level = level;
    for (int i = 0; i < PC_LS_COUNT; i++) if (!s_own[i]) store(i, s_knob[i].level[level]);
}
unsigned pc_ls_generation(void) { return __atomic_load_n(&s_gen, __ATOMIC_ACQUIRE); }
