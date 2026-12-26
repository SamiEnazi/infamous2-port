/* (guns) pc_guns_fx.c by itself: broken numbers in, a full fight, and the same picture at 30 and at 300 pictures a second.
 *   gcc -std=gnu17 -O2 -o t test_pc_guns_fx.c ../../engine/libs/game/pc_guns_fx.c ../../engine/libs/game/pc_guns_fx_test.c -lm && ./t */
#include "../../engine/libs/game/pc_guns_core.h"
#include "../../engine/libs/game/pc_guns_fx.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
unsigned long long ps3_ms_now(void) { return 0; }
#include "../../engine/libs/video/tests/pc_fp_test_stubs.h"
int pc_guns_on(void) { return 1; }
static pc_guns_state g_st; static pc_shot g_shot[PC_SHOTS_MAX]; static int g_n;
int pc_guns_read(pc_guns_state* o) { *o = g_st; return g_st.frame != 0; }
int pc_guns_shots_read(pc_shot* o, int m, uint32_t* f) { const int n = g_n < m ? g_n : m; memcpy(o, g_shot, (size_t)n * sizeof *o); if (f) *f = g_st.frame; return n; }
int pc_guns_muzzle(float p[3], float d[3], uint32_t* f) { p[0] = 40; p[1] = -20; p[2] = 135; d[0] = 1; d[1] = d[2] = 0; *f = g_st.frame; return 1; }
static pc_gfx_vert v[PC_GFX_VERTS]; static uint16_t ix[PC_GFX_IDX]; static pc_gfx_scene s;
static int fails;
static void check(int ok, const char* what) { printf("%s %s\n", ok ? "[PASS]" : "[FAIL]", what); fails += !ok; }
static int scene_ok(void)
{
    if (s.nv > PC_GFX_VERTS || s.ni > PC_GFX_IDX || s.n_mark > PC_GFX_MARKS || s.n_light > PC_GFX_LIGHTS || s.ni % 3) return 0;
    for (int i = 0; i < s.nv; i++) { const float* f = &v[i].x; for (int k = 0; k < 12; k++) if (!(fabsf(f[k]) < 1.0e8f)) return 0; }
    for (int i = 0; i < s.ni; i++) if (ix[i] >= s.nv) return 0;
    for (int i = 0; i < s.n_light; i++) for (int k = 0; k < 8; k++) if (!(fabsf(s.light[i].at[k < 3 ? k : 0]) < 1.0e8f) || !(s.light[i].out > s.light[i].in) || !(s.light[i].col[k % 3] >= 0 && s.light[i].col[k % 3] < 100)) return 0;
    for (int i = 0; i < s.n_mark; i++) { const float* f = s.mark[i].at; for (int k = 0; k < 16; k++) if (!(fabsf(f[k]) < 1.0e8f)) return 0; }
    return 1;
}
static uint32_t rnd = 77; static float r01(void) { rnd ^= rnd << 13; rnd ^= rnd >> 17; rnd ^= rnd << 5; return (float)(rnd >> 8) / 16777216.0f; }
int main(void)
{
    s.v = v; s.ix = ix;
    pc_gfx_view cam = { { -300, 40, 190 }, { 1, 0, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0.72f, 0.405f }, 1080 };
    pc_gfx_keep* keep = (pc_gfx_keep*)calloc(1, pc_guns_fx_keep_bytes());
    /* every picture of 30 a second against what 300 a second show at that moment, or up to one of its frames earlier (what begins between two
     * frames is seen by the next one) */
    #define SEC 27
    static pc_guns_fx_play t; const char* steps = "zepdtmcso"; int at_all = 0, off = 0; static int nv[2][SEC * 300]; static float sum[2][SEC * 300];
    for (int r = 0; r < 2; r++) {
        memset(keep, 0, pc_guns_fx_keep_bytes());
        const int fps = r ? 300 : 30;
        for (int f = 0; f < SEC * fps; f++) {
            const double now = 1000.0 + (double)f / fps;
            pc_guns_fx_test_play(&cam, now, steps, &t); pc_guns_fx_test_keep(keep, &t);
            pc_guns_fx_make(&cam, &t.st, t.shot, t.n, keep, &s);
            if (!scene_ok()) at_all++;
            nv[r][f] = s.nv; for (int i = 0; i < s.nv; i++) sum[r][f] += v[i].r + v[i].g + v[i].b;
        }
    }
    for (int f = 0; f < SEC * 30; f++) {
        int n0 = 1 << 30, n1 = 0; float l0 = 1e30f, l1 = 0;
        for (int k = f * 10 - 10 < 0 ? 0 : f * 10 - 10; k <= f * 10; k++) { if (nv[1][k] < n0) n0 = nv[1][k]; if (nv[1][k] > n1) n1 = nv[1][k]; if (sum[1][k] < l0) l0 = sum[1][k]; if (sum[1][k] > l1) l1 = sum[1][k]; }
        if (nv[0][f] < n0 - 40 - n0 / 8 || nv[0][f] > n1 + 40 + n1 / 8 || sum[0][f] < l0 * 0.85f - 20 || sum[0][f] > l1 * 1.15f + 20) { if (off++ < 8) printf("   step %c, %.3f s: %d corners (%d .. %d), light %.0f (%.0f .. %.0f)\n", steps[f / 90], (f % 90) / 30.0, nv[0][f], n0, n1, sum[0][f], l0, l1); }
    }
    const int same = off <= SEC * 30 / 100; printf("   %d of %d pictures differ\n", off, SEC * 30);
    check(!at_all, "every number of a made-up fight is in range");
    check(same, "30 and 300 pictures a second show the same moment");
    /* broken numbers everywhere */
    const float evil[8] = { NAN, INFINITY, -INFINITY, 1e30f, -1e30f, 0, 1e-30f, -1 }; int bad = 0;
    for (int k = 0; k < 20000; k++) {
        pc_guns_state st = t.st; pc_shot e[24]; int n = 1 + (int)(r01() * 23);
        for (int i = 0; i < n; i++) {
            memset(&e[i], 0, sizeof e[i]); e[i].id = (uint32_t)(k * 24 + i + 1); e[i].kind = (int16_t)(1 + (int)(r01() * 11)); e[i].bullet = (int16_t)(r01() * 4 - 1); e[i].weapon = (int16_t)(r01() * 7 - 1);
            e[i].what = (int16_t)(r01() * 16); e[i].n = (int)(r01() * 5); e[i].age = r01(); e[i].life = 1 + r01(); e[i].speed = 30000 * r01(); e[i].start = r01() * 0.3f; e[i].power = r01(); e[i].size = 900 * r01();
            for (int c = 0; c < 3; c++) { e[i].a[c] = 3000 * (r01() - 0.5f); e[i].b[c] = 3000 * (r01() - 0.5f); e[i].dir[c] = r01() - 0.5f; }
            if (r01() < 0.4f) { float* f = e[i].a; ((float*)f)[(int)(r01() * 9)] = evil[(int)(r01() * 8)]; }
            if (r01() < 0.2f) (&e[i].age)[(int)(r01() * 2)] = evil[(int)(r01() * 8)];
            if (r01() < 0.2f) (&e[i].start)[(int)(r01() * 2)] = evil[(int)(r01() * 8)];
            if (r01() < 0.2f) (&e[i].power)[(int)(r01() * 2)] = evil[(int)(r01() * 8)];
        }
        if (r01() < 0.3f) { float* f = st.reticle; f[(int)(r01() * 3)] = evil[(int)(r01() * 8)]; }
        st.scoped = r01() < 0.3f; st.zoom = 1 + 3 * r01(); if (r01() < 0.2f) st.zoom = evil[(int)(r01() * 8)]; if (r01() < 0.1f) st.refire = evil[(int)(r01() * 8)]; if (r01() < 0.1f) st.shot_age = evil[(int)(r01() * 8)];
        if (r01() < 0.2f) st.charge = evil[(int)(r01() * 8)];
        if (r01() < 0.2f) st.cole[(int)(r01() * 3)] = evil[(int)(r01() * 8)];
        pc_gfx_view c = cam; if (r01() < 0.1f) c.eye[(int)(r01() * 3)] = evil[(int)(r01() * 8)];
        st.time = 2000.0 + k * 0.01; st.out = 1; st.weapon = 1 + k % (PC_GUN_COUNT - 1); st.bullet = (int)(r01() * 5) - 1;
        pc_guns_fx_test_keep(keep, &t);
        pc_guns_fx_make(&c, &st, e, n, keep, &s);
        if (!scene_ok()) { if (!bad++) printf("   first at %d: %d corners\n", k, s.nv); }
    }
    check(!bad, "20000 lists with broken numbers");
    /* the fullest list there can be */
    { pc_shot e[PC_SHOTS_MAX]; pc_guns_state st = t.st; double most = 0, all = 0; int lost = 0, big = 0, ok = 1;
      memset(keep, 0, pc_guns_fx_keep_bytes());
      for (int f = 0; f < 300; f++) {
        const double now = 9000.0 + f / 60.0; st.time = now;
        for (int i = 0; i < PC_SHOTS_MAX; i++) {
            memset(&e[i], 0, sizeof e[i]); const float per = 0.5f, a = fmodf((float)i * 0.043f + (float)f / 60.0f, per);
            e[i].id = (uint32_t)(i + 1 + 1000 * (int)(((float)i * 0.043f + (float)f / 60.0f) / per)); e[i].kind = (int16_t)(i < 3 ? PC_SHOT_FENCE : i < 9 ? PC_SHOT_MINE : i % 3 == 0 ? PC_SHOT_TRACER : i % 3 == 1 ? PC_SHOT_HIT : PC_SHOT_FLASH);
            e[i].bullet = (int16_t)(i < 9 ? 2 : i % 2); e[i].weapon = 1; e[i].what = (int16_t)(1 + i % 2); e[i].age = a; e[i].life = 0.5f; e[i].speed = 30000; e[i].dir[0] = -1;
            e[i].a[0] = 50; e[i].a[1] = (float)(i % 7) * 20 - 60; e[i].a[2] = 130; e[i].b[0] = 1500 + 300 * (float)(i % 11); e[i].b[1] = (float)(i % 13) * 150 - 900; e[i].b[2] = 100 + 20 * (float)(i % 9);
            if (e[i].kind == PC_SHOT_HIT) memcpy(e[i].a, e[i].b, 12);
        }
        struct timespec a0, a1; clock_gettime(CLOCK_MONOTONIC, &a0);
        pc_guns_fx_make(&cam, &st, e, PC_SHOTS_MAX, keep, &s);
        clock_gettime(CLOCK_MONOTONIC, &a1); const double us = (double)(a1.tv_sec - a0.tv_sec) * 1e6 + (double)(a1.tv_nsec - a0.tv_nsec) / 1e3;
        all += us; if (us > most) most = us;
        lost += s.lost > 0; if (s.nv > big) big = s.nv;
        ok &= scene_ok();
      }
      printf("   192 things at once: %.0f us a picture (most %.0f), %d corners, %d pictures left something out\n", all / 300, most, big, lost); check(ok, "the fullest list"); }
    /* a real rate of fire: nine shots a second, two fences, two people hit */
    /* what the draw thread sees of a game: a fence, the gun put away, a pause, another place, the guns off, on again */
    { double wall = 100; const float eye[3] = { -300, 40, 190 };
      #define FRAME(sec) do { g_st.frame++; g_st.time += (sec); wall += (sec); live = pc_guns_fx_take(wall); s.nv = s.ni = s.tick_n = 0; if (live) pc_guns_fx_build(&cam, &s); } while (0)
      #define STANDS(sec) do { wall += (sec); live = pc_guns_fx_take(wall); s.nv = s.ni = s.tick_n = 0; if (live) pc_guns_fx_build(&cam, &s); } while (0)
      int live = 0;
      memset(&g_st, 0, sizeof g_st); g_n = 0;
      check(!pc_guns_fx_take(wall), "nothing yet: nothing to do");
      g_st.time = 50; g_st.weapon = PC_GUN_SHORT_FUSE; g_st.bullet = PC_BULLET_TRIPWIRE; g_st.shot_age = 1e9f;
      memcpy(g_st.cam_eye, eye, 12); g_st.cam_ahead[0] = 1; g_st.cam_right[1] = -1; g_st.cam_up[2] = 1; g_st.cam_tan[0] = 0.72f; g_st.cam_tan[1] = 0.405f; g_st.reticle[0] = 900; g_st.reticle[2] = 140;
      for (int i = 0; i < 8; i++) FRAME(0.016);
      check(!live, "a gun is chosen but put away: nothing to do");
      g_st.out = 1; FRAME(0.016); check(live, "the gun is out");
      memset(g_shot, 0, sizeof g_shot[0]); g_shot[0].id = 5; g_shot[0].kind = PC_SHOT_FENCE; g_shot[0].bullet = PC_BULLET_TRIPWIRE; g_shot[0].weapon = PC_GUN_SHORT_FUSE; g_shot[0].life = 8; g_shot[0].age = 1;
      g_shot[0].a[0] = g_shot[0].b[0] = 600; g_shot[0].a[1] = -150; g_shot[0].b[1] = 150; g_shot[0].a[2] = g_shot[0].b[2] = 100; g_n = 1;
      FRAME(0.016); check(live && s.ni > 100, "a fence is seen");
      { const pc_shot was = g_shot[0]; const float tip[3] = { 40, -20, 135 }, old[3] = { 60, 45, 90 };      /* (tip: what pc_guns_muzzle says above) */
        memset(&g_shot[0], 0, sizeof g_shot[0]); g_shot[0].id = 7; g_shot[0].kind = PC_SHOT_TRACER; g_shot[0].weapon = PC_GUN_SHORT_FUSE; g_shot[0].life = 0.3f; g_shot[0].speed = 30000; g_shot[0].dir[0] = 1;
        memcpy(g_shot[0].a, old, 12); g_shot[0].b[0] = 1200; g_shot[0].b[2] = 120; float far_ = 0, near_ = 1e9f;
        for (int i = 0; i < 6; i++) {
            g_shot[0].age = 0.02f + 0.03f * (float)i; FRAME(0.03); float a = 1e9f, b = 1e9f;
            for (int k = 0; k + 1 < s.nv; k++) if (v[k].kind == (float)PC_GFX_BOLT && v[k].p > 0) {      /* the middle of the line's two edges, in the world */
                const float p[3] = { cam.eye[0] + 0.5f * (v[k].z + v[k + 1].z), cam.eye[1] - 0.5f * (v[k].x + v[k + 1].x), cam.eye[2] + 0.5f * (v[k].y + v[k + 1].y) }, x = pcg_apart(p, tip), y = pcg_apart(p, old);
                if (x < a) a = x;
                if (y < b) b = y; }
            if (a > far_) far_ = a;
            if (b < near_) near_ = b; }
        printf("   the bolt begins %.1f cm from the barrel's tip at most, %.1f cm from where that was at the shot\n", far_, near_);
        check(far_ < 3.0f && near_ > 15.0f, "a bolt begins at the barrel's tip wherever the gun has gone since the shot"); g_shot[0] = was; }
      { const pc_shot was = g_shot[0]; float size[4], gone[4]; static const float after[4] = { 5.0f, 0.15f, 0.15f, 2.0f };      /* one shot, two more in a row, one much later */
        for (int k = 0; k < 4; k++) {
            g_shot[0].kind = PC_SHOT_NONE; for (float t = 0; t < after[k] - 0.11f; t += 0.02f) FRAME(0.02);
            memset(&g_shot[0], 0, sizeof g_shot[0]); g_shot[0].id = 900u + (uint32_t)k; g_shot[0].kind = PC_SHOT_FLASH; g_shot[0].weapon = PC_GUN_SHORT_FUSE; g_shot[0].life = 0.2f; g_shot[0].dir[0] = 1; g_shot[0].a[0] = 40; g_shot[0].a[1] = -20; g_shot[0].a[2] = 135;
            size[k] = gone[k] = 0;
            for (int i = 0; i < 11; i++) { g_shot[0].age = 0.01f * (float)i; FRAME(0.01); for (int q = 0; q < s.nv; q++) if (v[q].kind == (float)PC_GFX_BURST) { if (i < 2 && v[q].q > size[k]) size[k] = v[q].q; gone[k] = 0.01f * (float)i; } } }
        printf("   the flash: %.0f cm for %.2f s alone; %.0f cm for %.2f s and %.0f cm in a row; %.0f cm after a pause\n", size[0], gone[0], size[1], gone[1], size[2], size[3]);
        check(size[1] < 0.6f * size[0] && size[2] < 0.6f * size[0] && gone[1] < 0.75f * gone[0] && size[3] > 0.95f * size[0], "in a fast row the flash is half as wide and sooner gone"); g_shot[0] = was; }
      { float h[3] = { 0 }; const pc_guns_state was = g_st; g_st.out = 1; g_st.out_time = 1.0f; const float a = pc_guns_fx_hand(h);
        g_st.out_time = 0.0f; const float b = pc_guns_fx_hand(h); g_st.out = 0; g_st.out_time = 1.0f; const float c = pc_guns_fx_hand(h); g_st = was;
        printf("   of the game's glow at the hand: %.2f with a gun out, %.2f as it comes out, %.2f without; the hand at %.0f %.0f %.0f\n", a, b, c, h[0], h[1], h[2]);
        { const pc_guns_state w = g_st; memset(g_st.cole, 0, 12); const float gun[3] = { 40, -20, 135 }, other[3] = { -30, 45, 70 }, lamp[3] = { 0, 300, 100 }, roof[3] = { 0, 0, 400 };
          check(pc_guns_fx_on_him(gun, gun) && pc_guns_fx_on_him(other, gun) && !pc_guns_fx_on_him(lamp, gun) && !pc_guns_fx_on_him(roof, gun), "his other hand's light counts too, a lamp beside or above him does not"); g_st = w; }
        check(fabsf(a - 0.3f) < 1.0e-4f && b == 1.0f && c == 1.0f && pcg_apart(h, (float[3]){ 40, -20, 135 }) < 25.0f, "the game's glow at the hand is weaker only while a gun is out"); }
      g_st.out = 0; for (int i = 0; i < 8; i++) FRAME(0.016); check(live && s.ni > 100, "it stays when the gun is put away");
      STANDS(20); check(live && s.ni > 100 && !s.tick_n, "it stands still in a pause");
      cam.eye[0] += 9000; STANDS(1); check(!s.ni, "it is not in the title or a loading picture"); cam.eye[0] -= 9000;
      const uint32_t f = g_st.frame; const double at = g_st.time; g_n = 0;
      memset(&g_st, 0, sizeof g_st); g_st.frame = f + 1; g_st.shot_age = 1e9f;       /* as pc_guns_game.c off(): once */
      int seen = 0; for (int i = 0; i < 50; i++) { STANDS(0.016); seen += live || s.ni; } check(!seen, "the guns are off: nothing stays behind");
      g_st.time = at; g_st.weapon = PC_GUN_SHORT_FUSE; g_st.out = 1; memcpy(g_st.cam_eye, eye, 12); g_st.cam_ahead[0] = 1; g_st.cam_tan[0] = 0.72f; g_st.cam_tan[1] = 0.405f; g_shot[0].id = 6; g_n = 1;
      FRAME(0.016); FRAME(0.016); check(live && s.ni > 100, "on again"); }
    printf("%s\n", fails ? "FAILED" : "all passed");
    return fails != 0;
}
