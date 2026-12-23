/* test_pc_debug.c -- the debug tool's logic without a game: frames and freezes, what limits the frame, a box on the screen,
 * the report's text. Build: clang -std=gnu17 -I engine/include tests/pc_debug/test_pc_debug.c engine/libs/video/pc_debug.c
 * engine/libs/video/pc_debug_report.c engine/libs/video/pc_stats.c */
#include "ps3emu/pc_debug.h"
#include "ps3emu/pc_stats.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int ps3_setting_setenv(const char* k, const char* v) { (void)k; (void)v; return 0; }

static int s_bad, s_n;
#define OK(c) do { s_n++; if (!(c)) { s_bad++; printf("line %d: %s\n", __LINE__, #c); } } while (0)

static pc_dbg_frame frame(double t, float ms) { pc_dbg_frame f; memset(&f, 0, sizeof f); f.t = t; f.ms = ms; return f; }
static int has(const pc_dbg_freeze* z, const char* what)
{
    char l[256];
    for (int k = 0; pc_dbg_freeze_line(z, k, l, sizeof l); k++) if (strstr(l, what)) return 1;
    return 0;
}

static void freezes(void)
{
    static pc_dbg_freeze z[PC_DBG_FREEZES];
    uint64_t* slot = pc_stat_slot("Test", "things", "things done", PC_STAT_COUNT);
    const int row = pc_stats_find("Test", "things");
    pc_dbg_reset(); pc_dbg_freezes_clear();
    double t = 0;
    pc_dbg_frame f = frame(t, 200.0f);
    pc_dbg_frame_done(&f);                              /* nothing usual is known yet: not a freeze */
    OK(pc_dbg_freezes(z, PC_DBG_FREEZES) == 0);
    for (int i = 0; i < 60; i++) { pc_stat_add(slot, 5); pc_stats_frame(); f = frame(t += 0.016, 16.0f); pc_dbg_frame_done(&f); }
    OK(pc_dbg_freezes(z, PC_DBG_FREEZES) == 0);
    f = frame(t += 0.049, 49.0f); pc_dbg_frame_done(&f);                                    /* under 50 ms */
    OK(pc_dbg_freezes(z, PC_DBG_FREEZES) == 0);
    pc_stat_add(slot, 900); pc_stats_frame();
    f = frame(t += 0.120, 120.0f); f.shaders = 3; f.shader_ms = 80; f.reads = 2; f.read_mb = 4; f.read_ms = 30; f.tex = 7; f.tex_mb = 9; f.tex_ms = 12;
    pc_dbg_frame_done(&f);
    OK(pc_dbg_freezes(z, PC_DBG_FREEZES) == 1);
    OK(z[0].f.ms == 120.0f && fabsf(z[0].usual_ms - 16.0f) < 0.01f && z[0].number >= 1);
    OK(z[0].njumps >= 1 && z[0].jump[0].row == row && z[0].jump[0].now == 900.0f);
    OK(has(&z[0], "things"));
    char l[256];
    OK(pc_dbg_freeze_line(&z[0], 0, l, sizeof l) && l[0]);
    for (int k = 0; pc_dbg_freeze_line(&z[0], k, l, 8); k++) OK(strlen(l) < 8 && k < 64);   /* a small buffer is closed */
    /* a slow PC: 60 ms is its usual frame, not a freeze */
    pc_dbg_reset(); pc_dbg_freezes_clear();
    for (int i = 0; i < 80; i++) { pc_stats_frame(); f = frame(t += 0.06, 60.0f); pc_dbg_frame_done(&f); }
    OK(pc_dbg_freezes(z, PC_DBG_FREEZES) == 0);
    f = frame(t += 0.2, 200.0f); pc_dbg_frame_done(&f);
    OK(pc_dbg_freezes(z, PC_DBG_FREEZES) == 1);
    /* the list holds the last 32, newest first */
    for (int k = 0; k < 50; k++) {
        for (int i = 0; i < 20; i++) { f = frame(t += 0.016, 16.0f); pc_dbg_frame_done(&f); }
        f = frame(t += 0.3, 300.0f + k); pc_dbg_frame_done(&f);
    }
    OK(pc_dbg_freezes(z, PC_DBG_FREEZES) == PC_DBG_FREEZES);
    for (int k = 0; k + 1 < PC_DBG_FREEZES; k++) OK(z[k].number == z[k + 1].number + 1);
    OK(z[0].f.ms == 349.0f);
    OK(pc_dbg_freezes(z, 3) == 3 && z[0].f.ms == 349.0f);
    /* what is not a number is not shown as one */
    f = frame(t, NAN); pc_dbg_frame_done(&f);
    f = frame(t, INFINITY); pc_dbg_frame_done(&f);
    static pc_dbg_frame all[PC_DBG_WINDOW];
    const int n = pc_dbg_frames(all, PC_DBG_WINDOW);
    OK(n == PC_DBG_WINDOW);
    for (int i = 0; i < n; i++) OK(isfinite(all[i].ms));
}

static int limit_of(float ms, float mn, float dr, float gpu, float gw, float cap, float scr)
{
    pc_dbg_frame f[32]; pc_dbg_limit l;
    for (int i = 0; i < 32; i++) { f[i] = frame(i, ms); f[i].main_ms = mn; f[i].draw_ms = dr; f[i].gpu_ms = gpu; f[i].gpu_wait_ms = gw; f[i].cap_ms = cap; f[i].screen_ms = scr; }
    pc_dbg_limits(f, 32, &l);
    OK(pc_dbg_limit_name(l.what)[0] && pc_dbg_limit_help(l.what)[0]);
    return l.what;
}
static void limits(void)
{
    pc_dbg_limit l;
    pc_dbg_limits(NULL, 0, &l); OK(l.what == PC_LIM_UNKNOWN);
    OK(limit_of(20, 19.5f, 8, 0, 0, 0, 0) == PC_LIM_MAIN);
    OK(limit_of(20, 9, 19.5f, 0, 0, 0, 0) == PC_LIM_DRAW);
    OK(limit_of(20, 9, 8, 19, 9, 0, 0) == PC_LIM_GPU);
    OK(limit_of(20, 9, 8, 0, 9, 0, 0) == PC_LIM_GPU);                   /* not measured, but waited for */
    OK(limit_of(16.7f, 6, 5, 7, 0, 8, 0) == PC_LIM_CAP);
    OK(limit_of(16.7f, 6, 5, 7, 0, 0, 9) == PC_LIM_SCREEN);
}

static void boxes(void)
{
    pc_dbg_camera c = { .eye = { 100, 200, 300 }, .right = { 1, 0, 0 }, .up = { 0, 0, 1 }, .ahead = { 0, 1, 0 }, .tan_x = 1.0f, .tan_y = 0.5f, .ok = 1 };
    float r[4], d = 0;
    OK(pc_dbg_camera_ok(&c));
    const float on[3] = { 100, 1200, 300 }, behind[3] = { 100, -800, 300 }, right[3] = { 1100, 1200, 300 }, nan3[3] = { NAN, 1200, 300 }, big[3] = { 1e30f, 1e30f, 1e30f }, at_eye[3] = { 100, 200, 300 };
    OK(pc_dbg_box(&c, on, 50, 0, 100, r, &d));
    OK(fabsf(d - 1000.0f) < 60.0f && r[0] < 0.5f && r[2] > 0.5f && r[1] < r[3]);
    OK(fabsf((r[0] + r[2]) * 0.5f - 0.5f) < 0.01f && r[3] <= 0.56f);    /* in the middle; it stands on its feet */
    OK(!pc_dbg_box(&c, behind, 50, 0, 100, r, &d));
    OK(!pc_dbg_box(&c, nan3, 50, 0, 100, r, &d));
    OK(!pc_dbg_box(&c, big, 50, 0, 100, r, &d));
    OK(!pc_dbg_box(&c, on, NAN, 0, 100, r, &d));
    if (pc_dbg_box(&c, right, 50, 0, 100, r, &d)) OK(r[2] > 0.95f);     /* at the picture's right edge */
    if (pc_dbg_box(&c, at_eye, 50, 0, 100, r, &d)) for (int i = 0; i < 4; i++) OK(isfinite(r[i]) && r[i] >= -0.5f && r[i] <= 1.5f);
    srand(7);
    for (int i = 0; i < 200000; i++) {                                  /* whatever comes in, a finite box or none */
        float p[3], w = (float)(rand() % 4000 - 500), b = (float)(rand() % 4000 - 500), a = (float)(rand() % 4000 - 500);
        for (int k = 0; k < 3; k++) { const uint32_t u = (uint32_t)rand() << 17 ^ (uint32_t)rand() << 2 ^ (uint32_t)rand(); if (i & 1) memcpy(&p[k], &u, 4); else p[k] = (float)(rand() - RAND_MAX / 2) * 0.5f; }
        if (!pc_dbg_box(&c, p, w, b, a, r, &d)) continue;
        for (int k = 0; k < 4; k++) if (!(isfinite(r[k]) && r[k] >= -0.5f && r[k] <= 1.5f)) { OK(!"a box out of bounds"); return; }
        if (!(isfinite(d) && d > 0 && r[0] <= r[2] && r[1] <= r[3])) { OK(!"a box inside out"); return; }
    }
    c.tan_x = 0; OK(!pc_dbg_camera_ok(&c));
    c.tan_x = NAN; OK(!pc_dbg_camera_ok(&c));
    c.tan_x = 1; c.right[0] = 0; OK(!pc_dbg_camera_ok(&c));
}

static void sw(int on) { (void)on; }
static void report(void)
{
    static char b[64 * 1024];
    pc_dbg_text t = { b, sizeof b, 0 };
    pc_switch_add("PC_TEST_LIVE", "Test", "a live one", 1, sw);
    pc_switch_add("PC_TEST_OFF", "Test", "one that is off", 1, sw);
    OK(pc_switches_count() == 2 && pc_switch_set(1, 0) == 1);
    pc_dbg_report_limits(&t); pc_dbg_report_switches(&t); pc_dbg_report_freezes(&t); pc_dbg_report_stats(&t);
    OK(strstr(b, "What limits the frame") && strstr(b, "PC_TEST_OFF") && !strstr(b, "PC_TEST_LIVE") && strstr(b, "things") && strstr(b, "#"));
    OK(t.n == strlen(b));
    char s[64]; memset(s, 'x', sizeof s);
    t = (pc_dbg_text){ s, 32, 0 };
    pc_dbg_report_stats(&t); pc_dbg_report_stats(&t);                   /* full: closed, nothing after it */
    OK(t.n == 31 && s[31] == 0 && s[32] == 'x');
    char u[200] = "C:\\Users\\Someone\\saves c:/users/someone/x SOMEONE on MYPC";
    OK(pc_dbg_scrub(u, "C:\\Users\\Someone", "<home>") == 2);
    OK(pc_dbg_scrub(u, "someone", "<user>") == 1 && pc_dbg_scrub(u, "MyPc", "<pc>") == 1);
    OK(!strcmp(u, "<home>\\saves <home>/x <user> on <pc>"));
    OK(pc_dbg_scrub(u, "on", "x") == 0 && pc_dbg_scrub(u, NULL, "x") == 0 && pc_dbg_scrub(u, "", "x") == 0);
}

int main(void)
{
    freezes(); limits(); boxes(); report();
    printf("%d checks, %d wrong\n", s_n, s_bad);
    return s_bad != 0;
}
