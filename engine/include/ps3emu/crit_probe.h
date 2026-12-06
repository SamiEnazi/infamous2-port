/* crit_probe.h -- PS3_CRIT_PROBE=1: the critical-jobs probe build (work/maps/critical-jobs/BRIEF.md, physics.md B1-B7,
 * animation.md P0-P5, renderpass.md P0-P7). Off (unset / 0) = nothing is hooked; the runner tests one cached flag.
 *
 * Two halves:
 *   engine/libs/spurs/wws_runner.c   the job side: per-entry module/state, the wait classification of every main-thread
 *                                    wait on a runner-owned manager, per-job timing, per-tag joins (213 / 218 / 220),
 *                                    the render passes' managers (per-pass waits, flushes, job spans)
 *   engine/libs/game/inf2_critprobe.c the PPU side: hooks (0x4B902C gather, 0x4BB2D0 kicks, 0x298FF4 queries, 0xCDE2C
 *                                    census, frame clock, frame-end stamps, bone readers) and the one-line-a-second log
 * The counters below are written by both and read by the log thread (plain u64 sums; a torn read costs one line).
 * Times are TSC ticks unless named _ns.
 */
#ifndef PS3EMU_CRIT_PROBE_H
#define PS3EMU_CRIT_PROBE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

extern int g_crit_probe;                 /* PS3_CRIT_PROBE (read once, in the runner's constructor) */

/* ---- wait sites: where the main thread waits ---- */
enum {
    CPS_PHYS213,      /* token wait 0x38B43C at lr 0x4B96B8 (0x4B902C's in-order waits) */
    CPS_DRAIN,        /* token tests inside the query drain 0x29A8EC (spin until every record is done) */
    CPS_ANIM,         /* token tests from the world tick's anim polls (lr 0x32FFC), committed for idle passes */
    CPS_CDE2C,        /* array waits inside 0xCDE2C flush_render_passes */
    CPS_LIGHTS,       /* token wait at lr 0x4825EC (0x482594 release_gcm_context, the object-lights cull) */
    CPS_TOKEN_OTHER,  /* any other token wait */
    CPS_ARRAY_OTHER,  /* any other array wait (0x38BA78 resets ...) */
    CPS_ARENA,        /* arena waits 0x38AAB8 */
    CPS_TEST_OTHER,   /* other polled token tests on the main thread (counted, not timed) */
    CPS_N
};
/* the blocker = the first unfinished entry k of the waited array: its state */
enum { CPST_QUEUED, CPST_RUNNING, CPST_UNCLAIMED, CPST_BARRIER, CPST_HELPED, CPST_N };
/* module groups of the blocker */
enum { CPM_213, CPM_218, CPM_220, CPM_201, CPM_200, CPM_204, CPM_210, CPM_208, CPM_216, CPM_223, CPM_OTHER, CPM_N };
static inline int cp_modg(int mod)
{
    switch (mod) {
    case 213: return CPM_213; case 218: return CPM_218; case 220: return CPM_220; case 201: return CPM_201;
    case 200: case 207: return CPM_200; case 204: return CPM_204; case 210: return CPM_210; case 208: return CPM_208;
    case 216: return CPM_216; case 223: return CPM_223; default: return CPM_OTHER;
    }
}

typedef struct cp_wait_t {
    volatile uint64_t t[CPS_N][2][CPST_N][CPM_N];   /* [site][0 own / 1 older][state][module group] ticks */
    volatile uint64_t total[CPS_N];                  /* ticks the site waited (sum of the above) */
    volatile uint64_t events[CPS_N];                 /* waits that were not done at once */
    volatile uint64_t owndone[CPS_N];                /* ticks in which the waited entry itself was done, the prefix not */
    volatile uint64_t own_mod[CPS_N][CPM_N];         /* per wait event: the module of the waited entry itself (P0) */
    volatile uint64_t anim_productive;               /* ticks between not-done anim polls in passes where something finished */
} cp_wait_t;
extern cp_wait_t g_cp_wait;

/* ---- per-job timing, per module (200..255) ---- */
typedef struct cp_jobs_t {
    volatile uint64_t n[256], run[256], queue[256], main_n[256], main_run[256], qmax[256];
} cp_jobs_t;
extern cp_jobs_t g_cp_jobs;

/* ---- physics (B1-B7) ---- */
typedef struct cp_phys_t {
    /* B1, per 0x4B902C call c (0 = call #1, before the tick lists; 1 = call #2) */
    volatile uint64_t calls[2], ticks[2], gathered[2][3], with_shapes[2], kicked[2], sigchg_bodies[2];
    /* B2 */
    volatile uint64_t hashed_kicks, same_input;
    /* B3 (jobs 213) */
    volatile uint64_t j_n, j_hist[5], j_chg_n, j_chg_t, j_same_n, j_same_t, j_nochg_n, j_nochg_t;
    volatile uint64_t j_same_chg, j_overflow, j_untagged, j_key_mismatch, j_contacts;
    volatile uint64_t j_n_c[2], j_chg_c[2], j_t_c[2];   /* per 0x4B902C call: jobs, signature changed, ticks */
    volatile uint64_t q_dec_t[10], q_dec_n[10], r_dec_t[10];  /* queue delay / run time by kick position (pos / 7) */
    volatile uint64_t crit_pos_hist[10], crit_chg, crit_n, crit_dur, crit_shapes, crit_lastkick;   /* the call's last job to end */
    double cor_n, cor_x, cor_y, cor_xx, cor_yy, cor_xy;      /* log(last dur) vs log(this dur), per body */
    double cs_n, cs_x, cs_y, cs_xx, cs_yy, cs_xy;            /* nshapes vs log(dur) */
    /* B5 */
    volatile uint64_t room_t, room_n, slack_pos_n, slack_neg_n, slack_t, slack_neg_t, slack_nopoll;
    volatile uint64_t w1_t, w1_n, sslack_pos_n, sslack_neg_n, sslack_t, sslack_neg_t, kickloop_t[2];
    volatile uint64_t xf_bodies, xf_changed, xf_changed_k[3], xf_frames;
    /* B6 (queries 220) */
    volatile uint64_t q_n, q_band[4];
    volatile uint64_t d_calls[2], d_t[2], d_pend[4], d_pend_calls, d_dirty_grew, d_dirty_calls;
} cp_phys_t;
extern cp_phys_t g_cp_phys;
/* B6 query families by the kick's caller lr: the first 15 distinct return addresses, 15 = the rest */
#define CP_QLR 16
extern volatile uint32_t g_cp_qlr[CP_QLR];
extern volatile uint64_t g_cp_q_n[CP_QLR], g_cp_q_run[CP_QLR], g_cp_q_queue[CP_QLR], g_cp_q_band_run[4], g_cp_q_band_n[4];

/* ---- animation (P1-P5) ---- */
typedef struct cp_anim_t {
    volatile uint64_t kicks, kick_band[4][4], job_band_n[4], job_band_run[4], job_vis_n[4], job_vis_run[4];
    volatile uint64_t kick_late;
    volatile uint64_t kick_dec[10], pass1_t, idle_passes, idle_t, passes, frames;
    volatile uint64_t postpones, postponed_ran, max_depth_sum;
    volatile uint64_t help_n[CPM_N], help_t[CPM_N];
    volatile uint64_t polls_notdone, polls_owndone;
    volatile uint64_t rd139_n, rd139_pend, rd4AAF_n, rd4AAF_pend, rd4AAF_unknown, bb_calls, bb_bones;
    volatile uint64_t root_bad;
} cp_anim_t;
extern cp_anim_t g_cp_anim;

/* ---- render passes (P1-P7) ---- */
#define CP_PASSES 8
typedef struct cp_pass_t {
    volatile uint32_t mgr, view, cls, flags, deferred, base_n;
    volatile uint64_t frames, wait_t, helped, jobs, draws, bytes, tris, empty, n204;
    volatile uint64_t cull_n, cull_run, cull_q, cull_first, cull_last;          /* first start / last end, ticks from walk0 */
    volatile uint64_t b_n, b_run, b_q, b_first, b_last, b_empty_n, b_empty_run, b_unknown;
    volatile uint64_t flush_t, flush_n, flush_cd, push_cull, push_204;       /* ticks from walk0 */
    /* this frame's values (reset at the walk) */
    volatile uint64_t f_cull_first, f_cull_last, f_b_first, f_b_last, f_flush, f_push_cull, f_push_204;
} cp_pass_t;
extern cp_pass_t g_cp_pass[CP_PASSES];
extern volatile uint64_t g_cp_walk0;       /* TSC of this frame's 0x2E7BEC entry */
extern volatile uint64_t g_cp_frames;      /* 0x2E7BEC entries (main thread) */
/* P7 frame end: stamps (TSC) of this frame: 0 CDE2C exit, 1 F1550, 2 350CE0, 3 drain from the main loop, 4 DD450,
 * 5 DD5D4; sums of (stamp k - CDE2C exit) for the first k after each CDE2C exit, and their counts */
extern volatile uint64_t g_cp_fe[8], g_cp_fe_sum[8], g_cp_fe_n[8];
static inline void cp_fe_stamp(int k, uint64_t t)
{
    g_cp_fe[k] = t;
    if (k && g_cp_fe[0] && t > g_cp_fe[0] && !(g_cp_fe[6] & (1ull << k))) {
        g_cp_fe[6] |= 1ull << k; g_cp_fe_sum[k] += t - g_cp_fe[0]; g_cp_fe_n[k]++;
    }
}
extern volatile int g_cp_npass;

/* ---- the runner's entry points for the PPU side ---- */
void wws_crit_tag_token(uint32_t tok, uint16_t tag, uint32_t aux);  /* tag the job behind a kicked token */
int  wws_crit_token_state(uint32_t tok);   /* 0 done, 1 queued, 2 running, 3 unclaimed, -1 unknown */
void wws_crit_phys_call(int call, int open);   /* 0x4B902C call scope: resets / closes the critical-job tracking */
void wws_crit_anim_pass(int idle);         /* the tick loop: a pass ended (commits the poll intervals) */
void wws_crit_cde2c(int in);               /* inside 0xCDE2C (main thread) */
void wws_crit_want_anim_poll(void);        /* B5: stamp the first anim poll from now on */
uint64_t wws_crit_first_anim_poll(void);
uint64_t wws_crit_call_max_end(int call);  /* B5: the latest end of a call's 213 jobs */
double   wws_crit_tsc_per_us(void);
/* inf2_critprobe.c, called from inf2_dlogic.c (the native world tick) */
void inf2_cp_anim_kick(uint32_t e, uint32_t a, int pass);
void inf2_cp_pass1_end(uint64_t t0, uint64_t t1);
void inf2_cp_solver1(uint32_t phys);

#ifdef __cplusplus
}
#endif
#endif
