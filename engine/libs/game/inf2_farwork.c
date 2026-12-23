/*
 * inf2_farwork.c -- (spoons2) small-spoons item 9: far work at a lower rate, ONLY ON SMALL CPUs
 * (work/maps/small-spoons/PLAN-5-7-9-10.md item 9, CENSUS.md rows Animation / Ground probes / Character controllers).
 * Title knowledge for the v1.04 EBOOT (PPU-41a7d047...).
 *
 * WITH THE WORLD CLOCK (inf2_worldclock.c, PS3_PC_WORLDCLOCK, on by default) this file decides no rate any more, on any PC:
 * the clock has the distances and the never-touch list below, for every kind of object. What is left here is the ground-probe
 * hook, which leaves a query out in the frames in which the clock leaves its owner out (wc_peek; PS3_FAR_PROBE=0: never). The
 * pose part is off then (inf2_farwork_on() = 0): the poses' owner asks the clock itself. All below is the clock switched off.
 *
 * Decided once at start-up from the core map, never from a timing: on when ps3_host_small_cpu() (6 fast cores or
 * fewer, runtime/platform/host_place.c), off on bigger CPUs so they run exactly as the PS3 does.
 *   PS3_FAR_WORK      unset = small CPU decides; 0 = off; 1 = on on any PC
 *   PS3_FAR_WORK_M    "<near>,<far>" metres (default 40,80): past <near> every 2nd frame, past <far> every 4th
 *   PS3_FAR_PROBE     0/1 = the ground-probe part alone off / on (default: as PS3_FAR_WORK)
 *   PS3_CRIT_HALFANIM <m> still forces the pose part at <m> (0 = off); unset = it follows PS3_FAR_WORK (inf2_dlogic.c)
 * Who: only walkers of the pedestrian manager (g_inf2_ped_mgr, list +0x180 / count +0x184, entry +0x20, as
 * inf2_dlogic.c half_walker), never Cole, a mission or story character; only while the title says the player's camera
 * runs (no cutscene); only on the main thread.
 *
 * Parts:
 *  1. Poses (inf2_dlogic.c hook_F3DE8, the old PS3_CRIT_HALFANIM cut, now with the 4th-frame band). The pose's time
 *     needs no step change: 0x30158 (layer weights, phases, fades) runs every frame before the kick at 0x32C04, so the
 *     animation clock advances every frame; the pose computed on the next kicked frame samples the current time (real
 *     speed). A skipped frame re-roots last frame's limbs onto the new root, which moves every frame. The 4th-frame band
 *     only lets the skip repeat (frames 1-3 after a kick); the re-root chains, each frame from the previous record.
 *  2. Ground probes (hook 0x0014936C; the hot caller is 0x14A094, the probe class's per-frame vtable slot
 *     (vtable 0x93DBA8 slot 2), tail-calling 0x14936C(probe, .., 2, 4)). 0x14936C builds a filter block and submits one
 *     collision query 0x298FF4 (job 220) at probe+160 with the callback object probe+8; the drain 0x29A8EC later calls
 *     probe+8's vt[0] (thunk 0x66EAA8 -> 0x14AB48(probe, id|1, n, ..)). 0x14AB48 only takes a result newer than
 *     probe[+148] (0x14A9D8 stores the id), rebuilds the owner's contact list (0x48D3F0 on [probe+12]+1168: cleared and
 *     refilled only there) and the transform. No per-frame flag is reset anywhere: a frame without a query leaves last
 *     frame's result in place. A probe has no time step (a position sample); the walker's movement comes from its
 *     controller / root, which run every frame, so speed is untouched; the result is 1-3 frames old (10 cm at 80 m).
 *     A deferred call returns the last accepted id in r3 (the real return is the new query's id; 0x14A094 passes it on).
 *     Match: [probe+12] (the owner) within 0x200 bytes of a ped-manager entry (an entity, several KB; the entry may be
 *     the tick item or the entity a few bytes in), never Cole's. Distance: probe+160 vs Cole [[0xA6E9E4]+0x1560] (cm).
 *  3. Character controllers: NOT built (always runs). 0x1DDFA4 (phase list 0x46B7EC) runs 0x1DBFA0 on every controller
 *     in [[0x9A61B8]+484], gathers them in one list and cuts it into at most 8 jobs (0x352758; the count from the table
 *     at [0x9A61F4]); every job's descriptor carries ONE time value for all its controllers ([[0x9A61A8]+4] tick count,
 *     the float at +8). 0x1DFE78 waits those jobs, then runs 0x1DF860 per controller (state changes stamped with the same
 *     tick count). There is no per-controller time step to double: a far controller left out of a frame would lose that
 *     frame's movement (slower far walkers), and a doubled step for some needs its own batch with its own descriptor.
 *     So it stays off (no switch) until that split is mapped; the census "a job per character" is in fact <= 8 jobs.
 * Counters (cheap): one "[spoons2] far work 30s" line every 30 s (probes and poses run vs deferred) and a total at exit.
 */
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../../include/ps3emu/ps3_title_view.h"
#include "inf2_worldclock.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern uint8_t* vm_base;
extern volatile uint32_t g_inf2_ped_mgr;            /* inf2_dlogic.c (cheats.cpp hook_ped_spawn sets it) */
int ps3_host_small_cpu(void);                         /* runtime/platform/host_place.c */
unsigned long long ps3_ms_now(void);
int inf2_dlogic_frame(uint32_t* f);                   /* inf2_dlogic.c: the tick's frame number; 0 = no native tick */
void inf2_dlogic_half_counts(uint64_t* ran, uint64_t* deferred);
int inf2_dlogic_half_on(void);

typedef uint32_t __attribute__((aligned(1))) fw_u32u;
static inline uint32_t R32(uint32_t ea) { return __builtin_bswap32(*(volatile const fw_u32u*)(vm_base + ea)); }
static inline float RF(uint32_t ea) { const uint32_t u = R32(ea); float f; memcpy(&f, &u, 4); return f; }
static inline int gok(uint32_t ea) { return ea >= 0x10000u && ea < 0xF0000000u; }

/* ---- the switches (read once) ----------------------------------------------------------------------------------- */
static int s_on = -1, s_small, s_forced, s_probe, s_clock;    /* s_clock: the world clock decides */
static double s_near_m = 40.0, s_far_m = 80.0;
static float s_near_cm2, s_far_cm2;
static void cfg(void)
{
    if (s_on >= 0) return;
    const char* e = getenv("PS3_FAR_WORK");
    s_small = ps3_host_small_cpu();
    s_forced = e && *e;
    s_clock = wc_on();
    s_on = s_clock ? 0 : s_forced ? atoi(e) != 0 : s_small;
    const char* m = getenv("PS3_FAR_WORK_M");
    if (m && *m) {
        double a = 0, b = 0;
        const int n = sscanf(m, "%lf,%lf", &a, &b);
        if (n >= 1 && a > 0) s_near_m = a;
        if (n >= 2 && b > 0) s_far_m = b;
    }
    if (s_far_m < s_near_m) s_far_m = s_near_m;
    s_near_cm2 = (float)(s_near_m * 100.0 * s_near_m * 100.0);
    s_far_cm2 = (float)(s_far_m * 100.0 * s_far_m * 100.0);
    const char* p = getenv("PS3_FAR_PROBE");
    s_probe = p && *p ? atoi(p) != 0 : s_on || s_clock;
}
int inf2_farwork_on(void) { cfg(); return s_on; }
double inf2_farwork_near_m(void) { cfg(); return s_near_m; }
double inf2_farwork_far_m(void) { cfg(); return s_far_m; }

/* ---- counters --------------------------------------------------------------------------------------------------- */
static uint64_t s_pr_ran, s_pr_def, s_pr_far_other, s_pr_offmain;   /* main-thread only (offmain: approximate) */
static uint64_t s_last[4], s_last_anim[2];
static unsigned long long s_next_ms;
static void report(const char* what, const uint64_t pr_ran, const uint64_t pr_def, const uint64_t other, const uint64_t off,
                   const uint64_t an_ran, const uint64_t an_def)
{
    fprintf(stderr, "[spoons2] far work %s: probes ran %llu deferred %llu (far but not a walker %llu, off main %llu); "
            "poses ran %llu deferred %llu; controllers not deferred (not built)\n", what,
            (unsigned long long)pr_ran, (unsigned long long)pr_def, (unsigned long long)other, (unsigned long long)off,
            (unsigned long long)an_ran, (unsigned long long)an_def);
}
/* main thread, from the probe hook and from inf2_dlogic.c hook_F3DE8: one line every 30 s */
void inf2_farwork_poll(void)
{
    static uint32_t k;
    if ((++k & 63u) != 0) return;
    const unsigned long long now = ps3_ms_now();
    if (!s_next_ms) { s_next_ms = now + 30000ull; return; }
    if (now < s_next_ms) return;
    s_next_ms = now + 30000ull;
    uint64_t ar = 0, ad = 0;
    inf2_dlogic_half_counts(&ar, &ad);
    report("30s", s_pr_ran - s_last[0], s_pr_def - s_last[1], s_pr_far_other - s_last[2], s_pr_offmain - s_last[3],
           ar - s_last_anim[0], ad - s_last_anim[1]);
    s_last[0] = s_pr_ran; s_last[1] = s_pr_def; s_last[2] = s_pr_far_other; s_last[3] = s_pr_offmain;
    s_last_anim[0] = ar; s_last_anim[1] = ad;
}
static void at_exit(void)
{
    uint64_t ar = 0, ad = 0;
    inf2_dlogic_half_counts(&ar, &ad);
    report("total", s_pr_ran, s_pr_def, s_pr_far_other, s_pr_offmain, ar, ad);
}

/* ---- the walkers of this frame (main thread) -------------------------------------------------------------------- */
static uint32_t s_wf = 0xFFFFFFFFu, s_wn, s_w[128];
static void walkers(uint32_t f)
{
    if (s_wf == f) return;
    s_wf = f; s_wn = 0;
    const uint32_t a = g_inf2_ped_mgr;
    if (!gok(a)) return;
    const uint32_t arr = R32(a + 0x180);
    const int32_t n = (int32_t)R32(a + 0x184);
    if (!gok(arr) || n <= 0 || n > 128) return;
    for (int32_t i = 0; i < n; i++) {
        const uint32_t w = R32(arr + 48u * (uint32_t)i + 0x20u);
        if (gok(w)) s_w[s_wn++] = w;
    }
}
static int is_walker(uint32_t o)
{
    for (uint32_t i = 0; i < s_wn; i++) { const uint32_t d = o - s_w[i]; if (d < 0x200u || (uint32_t)-d < 0x200u) return 1; }
    return 0;
}

/* ---- probe -> the frame of its last query (main thread) --------------------------------------------------------- */
#define PR_CAP 2048u
static struct { uint32_t a, f; } s_pr[PR_CAP];
static uint32_t* pr_slot(uint32_t a)
{
    uint32_t sl = (a * 2654435761u) & (PR_CAP - 1), old = sl;
    for (int i = 0; i < 32; i++, sl = (sl + 1) & (PR_CAP - 1)) {
        if (s_pr[sl].a == a) return &s_pr[sl].f;
        if (!s_pr[sl].a) { s_pr[sl].a = a; s_pr[sl].f = 0xFFFFFFF0u; return &s_pr[sl].f; }
        if (s_pr[sl].f < s_pr[old].f) old = sl;
    }
    s_pr[old].a = a; s_pr[old].f = 0xFFFFFFF0u;
    return &s_pr[old].f;
}

static ppu_hook_fn s_prev_probe;
static inline void probe_body(ppu_context* c, ppu_hook_body body)
{
    if (s_prev_probe) s_prev_probe(c, body); else ppu_hook_call(c, body);
}
static void hook_14936C(ppu_context* c, ppu_hook_body body)
{
    const uint32_t p = (uint32_t)c->gpr[3];
    uint32_t f;
    if (c->thread_id != 1) { s_pr_offmain++; probe_body(c, body); return; }
    inf2_farwork_poll();
    if (!gok(p) || !inf2_dlogic_frame(&f)) { probe_body(c, body); return; }
    uint32_t* last = pr_slot(p);
    const uint32_t since = f - *last;
    if (s_clock) {                                      /* its owner (the entity, or its tick item) has no turn in this frame */
        const uint32_t o = R32(p + 12u);
        if (since >= 1u && since <= 64u && gok(o) && !(wc_peek(o) && wc_peek(o - 0xA0u))) {
            s_pr_def++;
            c->gpr[3] = (uint64_t)(int64_t)(int32_t)R32(p + 148u);
            return;
        }
        s_pr_ran++;
        probe_body(c, body);
        *last = f;
        return;
    }
    if (since >= 1u && since <= 3u) {
        const uint32_t o = R32(p + 12u), cole = R32(0x00A6E9E4u);
        if (gok(o) && gok(cole)) {
            double d2 = 0;
            for (int k = 0; k < 3; k++) { const double d = (double)RF(p + 160u + 4u * k) - (double)RF(cole + 0x1560u + 4u * k); d2 += d * d; }
            const uint32_t every = d2 > (double)s_far_cm2 ? 4u : d2 > (double)s_near_cm2 ? 2u : 1u;
            if (since < every) {
                const uint32_t dc = o - cole;
                walkers(f);
                if (dc >= 0x200u && (uint32_t)-dc >= 0x200u && is_walker(o) && ps3_title_view_gameplay(ps3_ms_now()) == 1) {
                    s_pr_def++;
                    c->gpr[3] = (uint64_t)(int64_t)(int32_t)R32(p + 148u);   /* the last accepted query id */
                    return;
                }
                s_pr_far_other++;
            }
        }
    }
    s_pr_ran++;
    probe_body(c, body);
    *last = f;
}

void inf2_farwork_install(void)
{
    static int done;
    if (done) return;
    done = 1;
    inf2_worldclock_install();
    cfg();
    const int anim = inf2_dlogic_half_on();
    uint32_t f;
    const int tick = inf2_dlogic_frame(&f);
    int probe = s_probe && tick;
    if (probe) {
        s_prev_probe = ppu_hook_get(0x0014936Cu);
        if (!ppu_hook_exists(0x0014936Cu) || !ppu_hook_set(0x0014936Cu, hook_14936C)) probe = 0;
    }
    if (s_clock) {
        fprintf(stderr, "[spoons2] far work: the world clock decides (PS3_PC_WORLDCLOCK); ground probes with their owner's turn: %s\n",
                probe ? "on" : s_probe && !tick ? "off (needs the native tick loop)" : s_probe ? "off (this lift has no hook slot 0x0014936C)" : "off");
        if (anim || probe) atexit(at_exit);
        return;
    }
    fprintf(stderr, "[spoons2] far work: %s (%s; small CPU: %s) -- past %.0f m every 2nd frame, past %.0f m every 4th: "
            "poses %s, ground probes %s%s, character controllers off (one time step per batch job, not built)\n",
            s_on ? "on" : "off", s_forced ? "PS3_FAR_WORK set" : "from the core map", s_small ? "yes" : "no",
            s_near_m, s_far_m, anim ? "on" : "off", probe ? "on" : "off",
            s_probe && !tick ? " (needs the native tick loop)" : s_probe && !probe ? " (this lift has no hook slot 0x0014936C)" : "");
    if (anim || probe) atexit(at_exit);
}
