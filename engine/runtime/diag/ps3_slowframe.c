/* ps3_slowframe.c -- PS3_SLOWFRAME, see include/ps3emu/ps3_slowframe.h (fix/freeze-events, 2026-12-05).
 *
 * Main's frame = from one call of the effect buffers' flip 0x2BBDE0 by the main loop to the next (inf2_rthread.c's
 * hook). Per frame, main itself sums what it waited on and what it ran (the job runner: wws_runner.c / wws_sf.h;
 * lv2 syscalls: ppu_loader.cpp; HLE calls: ppu_hle.cpp; write-tracking faults: rsx_wtrack.c); the other threads keep
 * running totals that main differences at each mark (pool threads, write tracking, guest file reads, the world
 * tick, the render thread's fence). At each mark main also reads its own CPU time (QueryThreadCycleTime) and the
 * process's page faults: two kernel queries, ~1-2 us a frame. A frame over the threshold is formatted on main and
 * handed to the renderer's log writer (no disk write on main). */
#include "ps3emu/ps3_slowframe.h"
#include "../../libs/spurs/wws_sf.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <psapi.h>
#else
#  include <sys/resource.h>
#endif

int g_ps3_sf_on;
PS3_SF_TLS int ps3_sf_t_main;

uint64_t ps3_sf_tsc_slow(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* the other modules' running totals */
uint64_t inf2_rthread_main_wait_ns(void);                     /* libs/game/inf2_rthread.c */
uint64_t inf2_dlogic_tick_tsc(void);                          /* libs/game/inf2_dlogic.c */
void rsx_wt_totals(uint64_t* faults, uint64_t* arms);         /* libs/video/rsx_wtrack.c */
void ps3_gfs_totals(unsigned long long out[4]);               /* runtime/syscalls/sys_fs.c */

/* main's per-frame sums (main only) */
static struct {
    uint64_t sc_n, sc_t, sc_max; uint32_t sc_max_num, sc_max_lr;
    uint64_t us_n, us_t, yl_n;
    uint64_t hle_n, hle_t, hle_max; const char* hle_max_name;
    uint64_t wtm_n, wtm_t;
} s_m;
/* any thread: the script event lists, since main's last mark */
static volatile uint32_t s_ev_drop, s_ev_ovw, s_ev_dep;

void ps3_sf_syscall(uint32_t num, uint32_t lr, uint64_t dt)
{
    if (num == 141) { s_m.us_n++; s_m.us_t += dt; return; }      /* sys_timer_usleep */
    if (num == 43) s_m.yl_n++;                                    /* sys_ppu_thread_yield */
    s_m.sc_n++; s_m.sc_t += dt;
    if (dt > s_m.sc_max) { s_m.sc_max = dt; s_m.sc_max_num = num; s_m.sc_max_lr = lr; }
}
void ps3_sf_hle(const char* name, uint64_t dt)
{
    s_m.hle_n++; s_m.hle_t += dt;
    if (dt > s_m.hle_max) { s_m.hle_max = dt; s_m.hle_max_name = name; }
}
void ps3_sf_wtfault(uint64_t dt) { s_m.wtm_n++; s_m.wtm_t += dt; }
void ps3_sf_ev(int drop, int overwrite, uint32_t depth)
{
    if (drop) __atomic_add_fetch(&s_ev_drop, 1u, __ATOMIC_RELAXED);
    if (overwrite) __atomic_add_fetch(&s_ev_ovw, 1u, __ATOMIC_RELAXED);
    if (depth > s_ev_dep) s_ev_dep = depth;                        /* a gauge: a lost race loses a sample */
}

/* ---- the mark ------------------------------------------------------------------------------------------------- */
static int s_cfg;                    /* 0 unread, 1 on, -1 off */
static uint64_t s_thr;               /* threshold, TSC ticks */
static double s_tick_ms;             /* ms per TSC tick */
static uint64_t s_cal_tsc, s_cal_ns; /* calibration start */
static uint64_t s_last, s_frame;
static uint64_t s_now_qpc_ns;        /* this mark's wall clock (t=, the frame's end: as the play log's HITCH t) */
/* the previous mark's running totals */
static struct {
    uint64_t cpu, pf, rt_ns, tick, wt_f, wt_a, gfs[4];
    uint64_t pool_jobs[WWS_SF_POOL_MAX], pool_busy[WWS_SF_POOL_MAX], pool_sleep[WWS_SF_POOL_MAX], pool_sleeps[WWS_SF_POOL_MAX];
} s_p;
static uint64_t s_lines;

static uint64_t wall_ns(void)
{
#ifdef _WIN32
    static double f;
    LARGE_INTEGER c;
    if (f == 0.0) { LARGE_INTEGER q; QueryPerformanceFrequency(&q); f = 1e9 / (double)q.QuadPart; }
    QueryPerformanceCounter(&c);
    return (uint64_t)((double)c.QuadPart * f);
#else
    return ps3_sf_tsc_slow();
#endif
}
static uint64_t main_cpu(void)       /* main's CPU, TSC-like ticks (Windows) or ns */
{
#ifdef _WIN32
    ULONG64 c = 0;
    QueryThreadCycleTime(GetCurrentThread(), &c);
    return (uint64_t)c;
#else
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}
static uint64_t proc_pf(void)
{
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pm; pm.cb = sizeof pm;
    return K32GetProcessMemoryInfo(GetCurrentProcess(), &pm, sizeof pm) ? (uint64_t)pm.PageFaultCount : 0;
#else
    struct rusage ru;
    return getrusage(RUSAGE_SELF, &ru) == 0 ? (uint64_t)(ru.ru_minflt + ru.ru_majflt) : 0;
#endif
}
static void sf_config(void)
{
    const char* e = getenv("PS3_SLOWFRAME");
    if (e && e[0] == '0') { s_cfg = -1; return; }
    const char* m = getenv("PS3_SLOWFRAME_MS");
    const double ms = (m && atof(m) > 0.0) ? atof(m) : 50.0;
    /* the TSC's rate: QPC over ~100 ms of the first frames (a provisional 3 GHz until then) */
    s_cal_tsc = ps3_sf_tsc(); s_cal_ns = wall_ns();
    s_tick_ms = 1.0 / 3.0e6;
    s_thr = (uint64_t)(ms / s_tick_ms);
    s_cfg = 1;
    ps3_sf_t_main = 1;
    wws_sf_mark_main();
    fprintf(stderr, "[slowf] main's slow-frame record: frames over %.0f ms (PS3_SLOWFRAME_MS; PS3_SLOWFRAME=0 off)\n", ms);
}
double ps3_sf_frame_ms(void)
{
    return (s_cfg == 1 && s_last) ? (double)(ps3_sf_tsc() - s_last) * s_tick_ms : 0.0;
}

#define AP(...) do { if (o < (int)sizeof line - 160) o += snprintf(line + o, sizeof line - o, __VA_ARGS__); } while (0)
static void sf_emit(uint64_t dt, const wws_sf_frame* j, double cpu_ms, uint64_t pf, double rt_ms, double tick_ms,
                    uint64_t wt_f, uint64_t wt_a, const uint64_t gfs[4])
{
    static char line[3072];
    const double T = s_tick_ms, ms = (double)dt * T;
    const double t0 = rsx_vk_playlog_t0();
    const double t = t0 > 0.0 ? (double)s_now_qpc_ns / 1e9 - t0 : (double)s_now_qpc_ns / 1e9;   /* the frame's end */
    const double jw = (double)j->wait_t * T, ran = (double)j->ran_t * T, sc = (double)s_m.sc_t * T, us = (double)s_m.us_t * T;
    const double hle = (double)s_m.hle_t * T, wtm = (double)s_m.wtm_t * T;
    double own = ms - jw - ran - sc - us - hle - rt_ms - wtm;
    if (own < 0.0) own = 0.0;
    int o = 0;
    AP("t=%.2f\tfr=%llu\tms=%.1f\tcpu=%.1f\town=%.1f\ttick=%.1f", t, (unsigned long long)s_frame, ms, cpu_ms, own, tick_ms);
    AP("\tjw=%llu/%.1f(max %.1f m%d @%06X)", (unsigned long long)j->wait_n, jw, (double)j->wait_max * T, j->wait_mod, j->wait_lr);
    AP("\tran=%llu/%.1f[", (unsigned long long)j->ran_n, ran);
    for (int k = 0; k < WWS_SF_TOPMOD && j->top_mod[k] >= 0; k++)
        AP("%sm%d:%u/%.1f", k ? "," : "", j->top_mod[k], j->top_n[k], (double)j->top_t[k] * T);
    AP("]\ths=%llu\ttn=%llu(m%d @%06X)", (unsigned long long)j->hs, (unsigned long long)j->tests_notyet, j->test_mod, j->test_lr);
    AP("\tsc=%llu/%.1f(max #%u@%06X:%.1f)\tus=%llu/%.1f\tyl=%llu", (unsigned long long)s_m.sc_n, sc, s_m.sc_max_num, s_m.sc_max_lr,
       (double)s_m.sc_max * T, (unsigned long long)s_m.us_n, us, (unsigned long long)s_m.yl_n);
    AP("\thle=%llu/%.1f(max %s:%.1f)\trt=%.1f", (unsigned long long)s_m.hle_n, hle, s_m.hle_max_name ? s_m.hle_max_name : "-",
       (double)s_m.hle_max * T, rt_ms);
    AP("\tpool=");
    uint64_t pj = 0;
    for (int i = 0; i < j->threads; i++) {
        const wws_sf_pool* P = &j->pool[i];
        const uint64_t jobs = P->jobs - s_p.pool_jobs[i], busy = P->busy - s_p.pool_busy[i];
        const uint64_t sl = P->sleep - s_p.pool_sleep[i], sls = P->sleeps - s_p.pool_sleeps[i];
        const int st = P->state;
        pj += jobs;
        char sb[8];
        if (st == -2) snprintf(sb, sizeof sb, "S"); else if (st < 0) snprintf(sb, sizeof sb, "-"); else snprintf(sb, sizeof sb, "%d", st);
        AP("%s%llu/%.1f/%.1f/%llu:%s", i ? "," : "", (unsigned long long)jobs, (double)busy * T, (double)sl * T, (unsigned long long)sls, sb);
    }
    AP("\tpjobs=%llu\tring=%u", (unsigned long long)pj, j->ring_max);
    AP("\twt=%llu/%llu\twtm=%llu/%.1f", (unsigned long long)wt_f, (unsigned long long)wt_a, (unsigned long long)s_m.wtm_n, wtm);
    AP("\tgfs=%llu/%llu/%.1f\topen=%llu\tpf=%llu", (unsigned long long)gfs[0], (unsigned long long)(gfs[1] >> 10), (double)gfs[2] / 1e6,
       (unsigned long long)gfs[3], (unsigned long long)pf);
    AP("\tev=%u/%u/%u", __atomic_load_n(&s_ev_drop, __ATOMIC_RELAXED), __atomic_load_n(&s_ev_ovw, __ATOMIC_RELAXED), s_ev_dep);
    const int shot = rsx_vk_shot_state();
    AP("\tshot=%d/%d/%d", shot & 15, (shot >> 4) & 255, (shot >> 12) & 15);
    /* stderr: "[slowf] " + fields with spaces; the play log: "SLOW\t<t>\t<ms>\t" + the same tab-separated fields */
    static char err[3200], pl[3200];
    int eo = snprintf(err, sizeof err, "[slowf] ");
    for (int i = 0; i < o && eo < (int)sizeof err - 2; i++) err[eo++] = line[i] == '\t' ? ' ' : line[i];
    err[eo++] = '\n';
    int po = snprintf(pl, sizeof pl, "SLOW\t%.2f\t%.1f\t", t, ms);
    for (int i = 0; i < o && po < (int)sizeof pl - 2; i++) pl[po++] = line[i];
    pl[po++] = '\n';
    rsx_vk_log_lines(err, (unsigned)eo, pl, (unsigned)po);
    s_lines++;
}

void ps3_sf_main_frame(void)
{
    if (s_cfg == 0) sf_config();
    if (s_cfg < 0) return;
    const uint64_t now = ps3_sf_tsc();
    s_now_qpc_ns = wall_ns();
    const uint64_t cpu = main_cpu(), pf = proc_pf(), rt = inf2_rthread_main_wait_ns(), tick = inf2_dlogic_tick_tsc();
    uint64_t wt_f = 0, wt_a = 0; rsx_wt_totals(&wt_f, &wt_a);
    unsigned long long gfs[4]; ps3_gfs_totals(gfs);
    wws_sf_frame j;
    wws_sf_take(&j);
    if (s_cal_tsc && s_frame > 0) {             /* calibrate the TSC against QPC once ~0.5 s has passed */
        const uint64_t w = s_now_qpc_ns;
        if (w - s_cal_ns > 500000000ull) {
            s_tick_ms = (double)(w - s_cal_ns) / 1e6 / (double)(now - s_cal_tsc);
            s_thr = (uint64_t)((double)s_thr * (1.0 / 3.0e6) / s_tick_ms);
            s_cal_tsc = 0;
            g_ps3_sf_on = 1;                    /* the first lines come after the calibration */
        }
    }
    if (s_last && g_ps3_sf_on && now - s_last >= s_thr) {
        const uint64_t g[4] = { gfs[0] - s_p.gfs[0], gfs[1] - s_p.gfs[1], gfs[2] - s_p.gfs[2], gfs[3] - s_p.gfs[3] };
#ifdef _WIN32
        const double cpu_ms = (double)(cpu - s_p.cpu) * s_tick_ms;   /* cycle time counts at the TSC's rate here */
#else
        const double cpu_ms = (double)(cpu - s_p.cpu) / 1e6;
#endif
        sf_emit(now - s_last, &j, cpu_ms, pf - s_p.pf, (double)(rt - s_p.rt_ns) / 1e6, (double)(tick - s_p.tick) * s_tick_ms,
                wt_f - s_p.wt_f, wt_a - s_p.wt_a, g);
    }
    /* the next frame starts here */
    s_last = now; s_frame++;
    s_p.cpu = cpu; s_p.pf = pf; s_p.rt_ns = rt; s_p.tick = tick; s_p.wt_f = wt_f; s_p.wt_a = wt_a;
    for (int i = 0; i < 4; i++) s_p.gfs[i] = gfs[i];
    for (int i = 0; i < j.threads; i++) {
        s_p.pool_jobs[i] = j.pool[i].jobs; s_p.pool_busy[i] = j.pool[i].busy;
        s_p.pool_sleep[i] = j.pool[i].sleep; s_p.pool_sleeps[i] = j.pool[i].sleeps;
    }
    memset(&s_m, 0, sizeof s_m);
    s_ev_drop = s_ev_ovw = s_ev_dep = 0;
}
