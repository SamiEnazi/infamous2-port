/* pc_light_kicks.c -- light jobs that would do nothing are not started (pc/gpu, track R2b). PS3_PC_LIGHT_JOBS=0: all of
 * them are, as before. Title knowledge for the v1.04 EBOOT.
 *
 * The PS3 lit the frame on its SPUs, tile by tile, and put many workers on one picture: 15 jobs 219 (light) and 10 jobs 226
 * (ambient occlusion) a frame, all pulling tiles from one counter. Here the GPU has the pixels and the first job of each
 * frame does all the bookkeeping that is left (native_jobs/job219.c); the other 14 + 9 start, find the counter at its end
 * and stop. One of each is started. What the RSX and the game wait on (labels 135-137, the counters) is that first job's.
 *   0x350864 (job)  the light kicker's state machine. Its state 3 starts u32[job+768] jobs and counts that word down; the
 *                   frame's begin (0x351108) sets it to 15 before it sets the state to 0. -> 1 as long as none is started.
 *                   (A lifted job that gives up its place counts the word up and is started again, as ever.)
 *   0xF49F8         one job 226; its only caller 0x35435C calls it ten times in a row and looks at nothing it returns.
 * Only while the PC versions of those jobs run and the GPU passes are on: else the SPU code has pixels to do.
 *
 * Job 212 (sixty a frame) gathers the occluders for the visibility trees, and that is read; but most find none:
 * pc_light_gather_wanted (pc_occluder_need.h) looks at the first boxes before the job is made. */
#include "../../include/ps3emu/pc_stats.h"
#include "../../include/ps3emu/ps3_settings.h"
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../spurs/wws_njob.h"
#include "../video/pc_light_shadow.h"
#include "pc_light_kicks.h"
#include "pc_occluder_need.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern uint8_t* vm_base;
void ppu_lean_st32(uint32_t ea, uint32_t v);
extern void (*volatile g_wws_219_lights)(const void* frame_be, const void* lights_be, uint32_t count);     /* job219.c */
extern void (*volatile g_wws_226_passes)(const uint8_t* table_be, int npass);

#define LIGHT_POLL  0x00350864u
#define AO_KICK     0x000F49F8u
#define JOB_WANTED  768u
#define JOB_STATE   792u
#define AO_JOBS     10u

static struct {
    int runner;                                         /* the PC job runner is on (the PS3's SPURS runs the SPU code) */
    ppu_hook_fn prev_poll;
    uint32_t ao_n; int ao_one;                          /* the kicker thread's */
    uint64_t frames, light_less, ao_less;
} K;
static volatile uint64_t s_looks, s_none;               /* the walk's thread */
static uint64_t *s_st_light, *s_st_ao, *s_st_gather;    /* pc_stats.h */
static void stats_frame(uint32_t light_less)            /* at the light kicker's poll, once a frame */
{
    static uint64_t ao, none;
    if (!s_st_light) return;
    const uint64_t n = s_none;
    pc_stat_add(s_st_light, light_less); pc_stat_add(s_st_ao, K.ao_less - ao); pc_stat_add(s_st_gather, n - none);
    ao = K.ao_less; none = n;
}
static void set_jobs(int on) { ps3_setting_apply("PS3_PC_LIGHT_JOBS", on ? "1" : "0"); }   /* read at every kick */

static inline uint32_t R32(uint32_t ea) { uint32_t v; memcpy(&v, vm_base + ea, 4); return __builtin_bswap32(v); }
static int one_is_enough(int module) { return pc_lsi(PC_LS_JOBS) && K.runner && wws_nmod_mode() == 1 && wws_nmod_enabled(module); }

static void h_poll(ppu_context* x, ppu_hook_body body)
{
    const uint32_t job = (uint32_t)x->gpr[3];
    if (job >= 0x10000u && job < 0xC0000000u && R32(job + JOB_STATE) < 3u) {
        const uint32_t n = R32(job + JOB_WANTED);
        if (n > 1u && n <= 64u && g_wws_219_lights && one_is_enough(219)) {
            ppu_lean_st32(job + JOB_WANTED, 1u);
            K.light_less += n - 1u;
            stats_frame(n - 1u);
            if (++K.frames % 6000u == 0)
                fprintf(stderr, "[pclight] jobs not started, per frame: %.1f light, %.1f ambient occlusion; occluder gathers: %.1f of %.1f\n",
                        (double)K.light_less / (double)K.frames, (double)K.ao_less / (double)K.frames,
                        (double)s_none / (double)K.frames, (double)s_looks / (double)K.frames);
        }
    }
    if (K.prev_poll) K.prev_poll(x, body); else ppu_hook_call(x, body);
}
static void h_ao(ppu_context* x, ppu_hook_body body)
{
    if (K.ao_n++ % AO_JOBS == 0) K.ao_one = g_wws_226_passes && one_is_enough(226);
    else if (K.ao_one) { K.ao_less++; return; }         /* r3, where the token would go, is what it returns */
    ppu_hook_call(x, body);
}

static const uint8_t* rd(void* u, uint32_t ea, uint32_t size)
{
    (void)u;
    return ea >= 0x10000u && ea < 0xC0000000u && size <= 0x10000u ? vm_base + ea : NULL;    /* main and video memory, as the job itself reads */
}
int pc_light_gather_wanted(uint32_t head, uint32_t planes, uint32_t items)
{
    if (!pc_lsi(PC_LS_JOBS)) return 1;
    const uint8_t* h = rd(NULL, head, 0xA0);
    const uint32_t size = h ? R32(head + 0x78u) : 0;
    const uint8_t *p = rd(NULL, planes, 64u * 32u), *i = rd(NULL, items, size);
    if (!h || !p || !i || size > 0x8000u) return 1;
    s_looks++;
    if (pc_occluder_need(h, p, i, size, rd, NULL)) return 1;
    s_none++;
    return 0;
}

void pc_light_kicks_install(void)
{
    const char* e = getenv("PS3_NATIVE_JOBS");
    K.runner = !(e && *e) || atoi(e) != 0;
    const int poll = ppu_hook_exists(LIGHT_POLL), ao = ppu_hook_exists(AO_KICK);
    s_st_light = pc_stat_slot("Lights and shadows", "light jobs left out", "light work not started because it had nothing to do", PC_STAT_COUNT);
    s_st_ao = pc_stat_slot("Lights and shadows", "shading jobs left out", "soft-shading work not started because it had nothing to do", PC_STAT_COUNT);
    s_st_gather = pc_stat_slot("Lights and shadows", "occluder searches left out", "searches for hiding walls that would find none", PC_STAT_COUNT);
    pc_switch_add("PS3_PC_LIGHT_JOBS", "Lights and shadows", "light work with nothing to do is not started", pc_lsi(PC_LS_JOBS), poll || ao ? set_jobs : NULL);
    if (poll) { K.prev_poll = ppu_hook_get(LIGHT_POLL); ppu_hook_set(LIGHT_POLL, h_poll); }
    if (ao && !ppu_hook_get(AO_KICK)) ppu_hook_set(AO_KICK, h_ao);
    fprintf(stderr, "[pclight] light jobs that would do nothing are not started: %s (PS3_PC_LIGHT_JOBS)%s%s\n", pc_lsi(PC_LS_JOBS) ? "on" : "off",
            poll ? "" : "; no hook at 350864", ao ? "" : "; no hook at F49F8 (needs a lift with cheats/hooks.txt)");
}
