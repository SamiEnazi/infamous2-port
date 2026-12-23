/*
 * Trails and streaks (pc/arcs): libs/game/pc_trail_sim.h, pc_trail_eval.h and vk_arcs.inc beside the jobs 205 and 207
 * (native_jobs, compiled in); no game, no window, a few seconds.
 *   1. lives: the same settings, births and seeds through the job, run for run, and through the PC code: the same pieces, each
 *      drawn at the same place, with the same size, colour, strength and turn; the job's box lies inside ours
 *   2. the rate: stepped 30, 60 and 240 times a second the picture at the same moment is the same
 *   3. garbage as settings, births, planes and pieces: every record and every vertex is made of numbers
 *   4. the compute pass (the backend's own code) against the evaluator
 *     python -I test_pc_arcs_win.py
 */
#define VK_NO_PROTOTYPES
#define VK_ARC_TEST
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include "rsx_draw_engine.h"
#include "rsx_shader_spirv.h"
#include "../pc_arcs.h"
#include "../../game/pc_trail_sim.h"
#undef small
#undef near
#undef far
#define J J205
#define step step205
#define begin_new begin205
#define run_job run_job205
#define s_reasons reasons205
#include "../../spurs/native_jobs/job205.c"
#undef J
#undef step
#undef begin_new
#undef run_job
#undef s_reasons
#undef HEAD
#undef IN_BYTES
#define J J207
#define step step207
#define begin_new begin207
#define run_job run_job207
#define s_reasons reasons207
#pragma clang attribute push(__attribute__((target("sse4.1"))), apply_to = function)
#include "../../spurs/native_jobs/job207.c"
#undef J
#undef S
#undef X
#undef Y
#undef Z
#undef MA
#undef MX

static int s_bad;
#define CHECK(c, ...) do { const int c_ = (c); printf("  [%s] ", c_ ? "ok" : "FAIL"); printf(__VA_ARGS__); printf("\n"); s_bad += !c_; } while (0)
static uint32_t s_r = 777u;
static uint32_t urnd(void) { s_r = s_r * 1664525u + 1013904223u; return s_r >> 8; }
static float frnd(float a, float b) { return a + (b - a) * (float)urnd() / 16777216.0f; }

static u8 s_mem[1 << 21] __attribute__((aligned(128)));
static const uint8_t* t_read(wws_njob* nj, uint32_t ea, uint32_t n) { (void)nj; return ea + n <= sizeof s_mem ? s_mem + ea : NULL; }
static void t_put(wws_njob* nj, uint32_t ea, const uint8_t* s, uint32_t n, const uint8_t* dc) { (void)nj; (void)dc; memcpy(s_mem + ea, s, n); }
static uint32_t t_add(wws_njob* nj, uint32_t ea, uint32_t v) { (void)nj; const uint32_t o = R32(s_mem + ea); W32(s_mem + ea, o + v); return o; }

enum { A_H = 0x1000, A_LIST = 0x2000, A_PAR = 0x2800, A_CUR = 0x2900, A_GRID = 0x3000, A_BIRTH = 0x8000, A_MESH = 0x9000, A_TRIS = 0xA000,
       A_PARTS = 0x20000, A_OUT = 0x80000, A_PARTS2 = 0x40000 };
enum { K_FADE = 1, K_DROP = 2, K_ROUND = 4, K_MESH = 8, K_AIM_MESH = 16, K_BOX = 32, K_STAYS = 64, K_PLANES = 128, K_OWN = 256, K_SPACE = 512, K_EVEN = 1024 };
static const float s_corner[16] = { -1, -1, 0, 1, 1, -1, 0, 1, 1, 1, 0, 1, -1, 1, 0, 1 }, s_side[2] = { -1.0f, 1.0f };

static void f4(uint8_t* p, float a, float b, float c, float d) { WF(p, a); WF(p + 4, b); WF(p + 8, c); WF(p + 12, d); }
static void camera(uint8_t* h, uint32_t now, int kind)
{
    f4(h, 0.1f, 0.2f, 0.97f, 0);
    f4(h + 0x10, 1, 0.1f, 0, 0.1f); f4(h + 0x20, 0, 1.2f, 0.1f, 0.2f); f4(h + 0x30, 0.2f, 0, 1, 0.97f); f4(h + 0x40, 0, 0, 0, 1);
    for (int k = 0; k < 4; k++) f4(h + 0xA0 + 16 * k, 0, 0, 0, -1e9f);
    if (kind & K_DROP) { f4(h + 0xA0, 1, 0, 0, -6); f4(h + 0xB0, -1, 0, 0, -6); }
    f4(h + 0x110, 1, 2, -20, 1);
    W32(h + 0x120, now); WF(h + 0x124, 1.0f / 30.0f);
    W32(h + 0x128, A_CUR); W32(h + 0x12C, A_OUT + 0x80000); W32(h + 0x130, A_CUR + 128); W32(h + 0x134, A_PARTS2 + 0x20000);
    if (kind & K_FADE) {
        h[0x7C] = h[0x7D] = 1;
        for (int k = 0; k < 4; k++) { WF(h + 0x50 + 4 * k, 5.0f * k); WF(h + 0x60 + 4 * k, 0.1f + 0.05f * k); }
        WF(h + 0x70, 0.05f); WF(h + 0x74, 0.7f); WF(h + 0x78, 0.1f);
        WF(h + 0x80, 0.1f); WF(h + 0x84, 0.02f); WF(h + 0x88, 0.5f); WF(h + 0x8C, 0.1f); WF(h + 0x90, 0.8f); WF(h + 0x94, 0.05f);
        for (int k = 0; k < 64 * 36 * 4; k++) s_mem[A_GRID + k] = (u8)(20 + (k * 37 + k / 256) % 90);
    }
}
static void settings(uint8_t* h, int streak, int kind)
{
    WF(h + 0x17C, streak ? 90.0f : 30.0f); WF(h + 0x180, streak ? 120.0f : 100.0f);
    WF(h + 0x19C, 0.3f); WF(h + 0x1A0, 1.1f);
    if (streak) {
        WF(h + 0x164, 0.2f); WF(h + 0x168, 2.5f); WF(h + 0x16C, -1.0f);
        WF(h + 0x170, 1.2f); WF(h + 0x174, -0.4f); WF(h + 0x178, -0.7f);
        WF(h + 0x1A4, 0.5f); WF(h + 0x1A8, 2.0f); WF(h + 0x1AC, 0.3f); WF(h + 0x1B0, 1.5f);
        WF(h + 0x1E0, 1.7f); WF(h + 0x1E4, 0.1f); WF(h + 0x1E8, 4.0f);
        h[0x1EC] = (kind & K_DROP) != 0; h[0x1ED] = (kind & K_ROUND) != 0; h[0x1EE] = 1;
        return;
    }
    f4(h + 0x140, -1, -2, -1, 0); WF(h + 0x14C, 1); WF(h + 0x150, 2); WF(h + 0x154, 1.5f);
    WF(h + 0x158, 0.3f); WF(h + 0x15C, 0.9f); WF(h + 0x160, 0.1f);
    WF(h + 0x184, 3); WF(h + 0x188, 9); WF(h + 0x18C, 0.1f); WF(h + 0x190, 0.5f); WF(h + 0x194, 0.2f); WF(h + 0x198, 0.9f);
    W32(h + 0x1B4, kind & K_MESH ? 2 : kind & K_BOX ? 1 : 0); W32(h + 0x1B8, kind & K_AIM_MESH ? 2 : kind & K_BOX ? 1 : 0); W32(h + 0x1BC, kind & K_STAYS ? (kind & K_BOX ? 3 : 0) : 1);
    WF(h + 0x1C0, 1.5f); WF(h + 0x1C4, 0.8f);
    static const u8 cols[20] = { 9, 9, 9, 9, 255, 240, 200, 255, 255, 120, 40, 200, 90, 20, 10, 80, 7, 7, 7, 7 };
    memcpy(h + 0x1DC, cols, 20);
    WF(h + 0x1F0, 0.1f); WF(h + 0x1F4, 0.3f); WF(h + 0x1F8, -0.25f);
    const float wide = kind & K_EVEN ? 0.0f : 0.3f;
    WF(h + 0x1FC, 0.4f); WF(h + 0x200, 0.4f + wide); WF(h + 0x204, 0.1f); WF(h + 0x208, 0.1f + wide); WF(h + 0x20C, kind & K_EVEN ? 0.0f : 0.25f);
    WF(h + 0x210, 0.15f); h[0x214] = 7; h[0x215] = 3; h[0x216] = (kind & K_OWN) != 0;
    if (kind & K_MESH) {
        W16(h + 0x1CC, 5); W16(h + 0x1CE, 3); WF(h + 0x1C8, 3.5f);
        for (int k = 0; k < 5; k++) f4(s_mem + A_MESH + 16 * k, (float)(k % 3), (float)(k / 2), 0.3f * k, 1);
        for (int k = 0; k < 3; k++) { uint8_t* t = s_mem + A_TRIS + 12 * k; WF(t, 1.0f + 0.25f * k); W16(t + 4, k); W16(t + 6, k + 1); W16(t + 8, k + 2); }
    }
}
static void births(int streak, uint8_t* e, int n, int kind)
{
    memset(e, 0, 256);
    const float a = frnd(-1, 1), c = cosf(a), s = sinf(a);
    f4(e, c, s, 0, 0); f4(e + 16, -s, c, 0, 0); f4(e + 32, 0, 0, 1, 0); f4(e + 48, frnd(-8, 8), frnd(-3, 3), frnd(-2, 9), 1);
    if (streak) { W32(e + 0x40, (uint32_t)n); f4(e + 0x50, 0.5f, 0, 0, 1); f4(e + 0x60, 0.3f, 0.1f, 0, 0); WF(e + 0x70, -0.03f); WF(e + 0x74, 0.004f); return; }
    f4(e + 0x40, 0, 0.1f, 0, 0); f4(e + 0x50, -0.1f, 0, 0, 0); f4(e + 0x70, 0.5f, 0.2f, 0, 0);
    f4(e + 0x80, 0, 0.05f, 0, 0); f4(e + 0x90, -0.05f, 0, 0, 0); f4(e + 0xB0, 0.3f, 0, 0.1f, 0);
    f4(e + 0xC0, 0.2f, 0.1f, 0, 0); f4(e + 0xD0, 0.05f, 0, 0.02f, 0);
    WF(e + 0xE0, -0.03f); WF(e + 0xE4, 0.005f); WF(e + 0xF0, 0.4f); WF(e + 0xF4, 0.9f);
    e[0xF8] = (kind & K_STAYS) != 0; e[0xF9] = 80; e[0xFA] = 170; e[0xFB] = 255;
}
static void space(uint8_t* h, int kind)
{
    if (kind & K_SPACE) { f4(h + 0x240, 0.8f, -0.6f, 0, 1.0f); f4(h + 0x250, 0.6f, 0.8f, 0, -2.0f); f4(h + 0x260, 0, 0, 1, 0.5f); }
    else { f4(h + 0x240, 1, 0, 0, 0); f4(h + 0x250, 0, 1, 0, 0); f4(h + 0x260, 0, 0, 1, 0); }
    if (kind & K_PLANES) { h[0x290] = kind & K_EVEN ? 2 : 1;                    /* the job takes the first of two in the list, we the one met first */ f4(h + 0x270, 0, 1, 0, -4.0f); f4(h + 0x280, 0.6f, 0.8f, 0, -9.0f); }
    WF(h + 0x2A8, 0.5f); WF(h + 0x2AC, -14.0f); WF(h + 0x2B0, 0.2f);
}
/* one run of the job on the header at A_H; its pieces are kept at A_PARTS */
static int job(int streak, int births_n)
{
    uint8_t* h = s_mem + A_H;
    uint32_t n = 0;
#define LST(sz, ea) (W32(s_mem + A_LIST + 8 * n, sz), W32(s_mem + A_LIST + 8 * n + 4, ea), n++)
    const uint32_t count = R32(h + (streak ? 0x20C : 0x2A0));
    LST(streak ? 544 : 704, A_H);
    if (h[0x7C]) LST(9216, A_GRID);
    W32(h + (streak ? 0x210 : 0x2A4), (uint32_t)births_n);
    if (streak) W32(h + 0x21C, births_n ? 144 : 0);
    if (births_n) { LST(streak ? 144 : 256, A_BIRTH); if (!streak && R16(h + 0x1CC)) { LST(R16(h + 0x1CC) * 16, A_MESH); LST(R16(h + 0x1CE) * 12, A_TRIS); } }
    if (count) LST(count * (streak ? 36 : 32), A_PARTS);
    W32(s_mem + A_CUR, A_OUT); W32(s_mem + A_CUR + 128, A_PARTS2);
    W32(s_mem + A_PAR, A_H + (streak ? 0x1F0 : 0x220)); W32(s_mem + A_PAR + 4, A_PARTS);
    wws_njob nj; memset(&nj, 0, sizeof nj);
    nj.buf[1].used = nj.buf[1].load = nj.buf[1].list = 1; nj.buf[1].ea = A_LIST; nj.buf[1].size = 8 * n;
    nj.params = s_mem + A_PAR; nj.params_len = 8; nj.read = t_read; nj.put = t_put; nj.atomic_add = t_add;
    const int ok = streak ? run207(&nj) : run205(&nj);
    if (!ok) printf("   job declined: %x\n", nj.fallback);
    if (!streak && ok && R32(h + 0x2A0)) memcpy(s_mem + A_PARTS, s_mem + R32(h + 0x29C), R32(h + 0x2A0) * 32u);
    return ok;
}
typedef struct { tr_node n; tr_style s; arc_frame f; tr_rnd j; } pc;
static av3 s_pull;
static int s_halves;                    /* the job keeps a life as a half, up to 1/1024 shorter: so do we where the two are compared */
static void halves(pc* p, uint32_t from)
{
    if (s_halves) for (uint32_t i = from; i < p->n.n; i++) { tr_piece* q = &p->n.pc[i]; q->life = from_half(to_half(q->life)); tr_until(&p->n, &p->s, q, !i); }
}
/* the same moment for the PC code; r: its record, the rows returned */
static uint32_t ours(pc* p, const uint8_t* h, int streak, int births_n, uint32_t seed, uint32_t ahead, float (*r)[4], uint32_t* fade)
{
    arc_frame_read(&p->f, h, s_mem + A_GRID);
    tr_style_read(&p->s, streak ? PC_REC_STREAKS : PC_REC_TRAILS, h + 0x140, h + 0x1E0);
    tr_seed(&p->j, seed);
    tr_mat m = { av(1, 0, 0), av(0, 1, 0), av(0, 0, 1), av(0, 0, 0) };
    s_pull = av(0, 0, 0);
    if (!streak) { m = tr_rows(h + 0x240); s_pull = ab_v3(h + 0x2A8); }
    if (births_n) {
        if (streak) tr_birth_streaks(&p->n, &p->s, &p->j, s_mem + A_BIRTH, p->f.now);
        else tr_birth_trails(&p->n, &p->s, &p->j, s_mem + A_BIRTH, s_mem + A_MESH, s_mem + A_TRIS, &m, p->f.now, (uint32_t)births_n);
        if (!streak) halves(p, 0);
    }
    if (!streak && h[0x290]) {
        float w[2][4], pl[2][4]; const uint32_t np = h[0x290] < 2 ? h[0x290] : 2;
        for (uint32_t k = 0; k < np; k++) { ab_f4(w[k], h + 0x270 + 16 * k); tr_plane_in(pl[k], w[k], &m); }
        tr_hits(&p->n, &p->s, &p->j, (const float (*)[4])pl, np, s_pull, p->f.now, ahead);
        halves(p, 0);
    }
    tr_update(&p->n, &p->s, &p->f, s_pull);
    if (p->f.use_grid) { static float fr[PC_FADE_RECROWS][4]; *fade = pc_arcs_publish((const float (*)[4])fr, tr_record_fade(fr, &p->f)); } else *fade = 0;
    return tr_record(r, &p->n, &p->s, &p->f, streak ? p->f.eye : tr_place(&m, p->f.eye), s_pull, *fade, streak ? s_corner : s_side, p->f.now);
}

static const int8_t s_slot[4] = { 0, 1, 2, 3 };
static float s_v[PC_PIECE_MAX * 24][16];
typedef struct { double e, top; uint64_t n; } err;
static void add(err* q, double a, double b, double scale) { const double d = fabs(a - b) / scale; q->e += d; q->n++; if (!(d <= q->top)) q->top = d; }
static float half(const uint8_t* p) { return from_half(R16(p)); }

static void lives(int streak, int kind, const char* what)
{
    printf("%s against job %d: %s\n", streak ? "streaks" : "trails", streak ? 207 : 205, what);
    static float rec[PC_REC_ROWS][4];
    s_halves = 1;
    err place = { 0 }, size = { 0 }, look = { 0 }, way = { 0 };
    uint64_t runs = 0, pieces = 0, drawn = 0, wrong_n = 0, wrong_seen = 0, outside = 0; double vol = 0, jvol = 0; int declined = 0;
    for (int run = 0; run < 40 && !declined; run++) {
        pc p; memset(&p, 0, sizeof p);
        uint8_t* h = s_mem + A_H;
        memset(h, 0, 704);
        settings(h, streak, kind); if (!streak) space(h, kind);
        for (int fr = 0; fr < 60; fr++) {
            const uint32_t now = 100000u + (uint32_t)fr * 48u, seed = urnd() * 7u;
            camera(h, now, kind);
            const int nb = fr < 30 && !(urnd() % 3u) ? 1 + (int)(urnd() % 9u) : 0;
            if (nb) births(streak, s_mem + A_BIRTH, nb, kind);
            uint32_t fade = 0;
            if (!streak) space(h, kind);                                        /* the job puts its planes back in the emitter's space */
            const uint32_t rows = ours(&p, h, streak, nb, seed, 0, rec, &fade);
            W32(h + (streak ? 0x208 : 0x238), seed);
            if (!job(streak, nb)) { declined = 1; break; }
            const uint32_t left = R32(h + (streak ? 0x20C : 0x2A0)), sprites = R32(h + (streak ? 0x214 : 0x298));
            pieces += left; runs++;
            if (left != p.n.n) { wrong_n++; continue; }                         /* one at the very end of its life (the job rounds toward zero): not compared */
            const uint32_t id = rows ? pc_arcs_publish((const float (*)[4])rec, rows) : 0; uint32_t a = 0, b = 0;
            if (rows) { static float back[PC_REC_ROWS][4]; pc_arcs_counts(id, &a, &b); if (pc_arcs_take(id, back, PC_REC_ROWS) != rows) { wrong_seen++; continue; } memcpy(rec, back, rows * 16u); }
            const uint32_t nv = rows ? pc_arcs_eval((const float (*)[4])rec, rows, s_slot, 4, s_v[0], PC_PIECE_MAX * 24) : 0;
            const uint32_t per = pc_rec_unit(streak ? PC_REC_STREAKS : PC_REC_TRAILS, b);
            const uint8_t* q = s_mem + R32(h + (streak ? 0x218 : 0x294)); uint32_t got = 0;
            for (uint32_t i = 0; i < a && nv; i++) {
                const float (*v)[16] = (const float (*)[16])s_v + i * per;
                if (streak) {                                                   /* the job has a sprite for the unseen and the not yet born as well */
                    while (got < sprites && (int32_t)(now - R32(s_mem + A_PARTS + got * 36 + 16)) < 0) got++, q += 28;
                    if (got++ >= sprites) { wrong_seen++; break; }
                    for (int k = 0; k < 3; k++) add(&place, v[0][k], RF(q + 4 * k), 1);
                    const float str = half(q + 18);
                    add(&look, v[0][11], str, 1);
                    if (str > 0.004f) { drawn++; for (int k = 0; k < 3; k++) { add(&size, v[0][8 + k], half(q + 12 + 2 * k), 1); add(&size, v[0][4 + k], half(q + 20 + 2 * k), 1); } const double t = fabs(v[0][7] - half(q + 26)); add(&way, t > 0.5 ? 1 - t : t, 0, 1); }
                    q += 28;
                    continue;
                }
                float most = 0; for (uint32_t k = 0; k < per; k++) most = fmaxf(most, v[k][3]);
                if (most <= 0.0f) continue;                                     /* unseen */
                if ((got += b + 1u) > sprites) { wrong_seen++; break; }
                drawn++;
                for (uint32_t k = 0; k <= b; k++, q += 28) {
                    const float* w = v[2 * (k + 1)];
                    for (int c = 0; c < 3; c++) { add(&place, w[c], RF(q + 4 * c), 1); add(&way, w[8 + c], half(q + 16 + 2 * c), 1); }
                    add(&size, w[3], RF(q + 12), 1); add(&way, w[11], half(q + 22), 1);
                    for (int c = 0; c < 4; c++) add(&look, w[4 + c], q[24 + c] / 255.0, 1);
                }
            }
            if (nv && !streak && got != sprites) wrong_seen++;
            if (sprites && a) {                                                 /* the box */
                float lo[3], hi[3]; for (int k = 0; k < 3; k++) { lo[k] = RF(h + (streak ? 0x1F0 : 0x220) + 4 * k); hi[k] = RF(h + (streak ? 0x1FC : 0x22C) + 4 * k); }
                const float L[3] = { p.n.lo.x, p.n.lo.y, p.n.lo.z }, H[3] = { p.n.hi.x, p.n.hi.y, p.n.hi.z };
                double v0 = 1, v1 = 1; int out = 0;
                for (int k = 0; k < 3; k++) { out |= L[k] > lo[k] + 2e-2f || H[k] < hi[k] - 2e-2f; v0 *= hi[k] - lo[k]; v1 *= H[k] - L[k]; }
                outside += (uint64_t)out; if (v0 > 0) { vol += pow(v1 / v0, 1.0 / 3.0); jvol++; }
            }
        }
        tr_free(&p.n);
    }
    s_halves = 0;
    if (declined) { CHECK(0, "the job ran"); return; }
#define MEAN(q) ((q).n ? (q).e / (double)(q).n : 0)
    CHECK(pieces > 1000 && wrong_n * (kind & K_PLANES ? 100u : 400u) <= runs /* planes: a piece at rest hops on for less than a tick, how often is rounding */, "%llu pieces in %llu runs, the count differs in %llu", (unsigned long long)pieces, (unsigned long long)runs, (unsigned long long)wrong_n);
    CHECK(drawn > 500 && !wrong_seen, "%llu drawn, others than the job's in %llu runs", (unsigned long long)drawn, (unsigned long long)wrong_seen);
    CHECK(MEAN(place) < 2e-3 && place.top < 0.05, "places: %.2g off on average, at most %.2g", MEAN(place), place.top);
    CHECK(MEAN(size) < 2e-3 && size.top < 0.02, "sizes: %.2g, at most %.2g", MEAN(size), size.top);
    CHECK(MEAN(look) < 5e-3 && look.top < 0.05, "%s: %.2g, at most %.2g", streak ? "strength" : "colours", MEAN(look), look.top);
    CHECK(MEAN(way) < 5e-3 && way.top < 0.08, "%s: %.2g, at most %.2g", streak ? "turn" : "directions and ages", MEAN(way), way.top);
    CHECK(!outside, "the job's box lies in ours (outside: %llu), which is %.2f times as wide", (unsigned long long)outside, jvol > 0 ? vol / jvol : 0);
}

/* the same births; stepped at three rates, looked at every 1/30 s */
static void rates(int streak, int kind, const char* what)
{
    printf("%s at 30, 60 and 240 steps a second: %s\n", streak ? "streaks" : "trails", what);
    static const uint32_t gap[3] = { 48, 24, 6 };
    static float rec[3][PC_REC_ROWS][4];
    static float v[3][PC_PIECE_MAX * 24][16];
    static uint8_t block[60][256]; int nb[60]; uint32_t seed[60];
    double worst = 0; uint64_t n = 0, other = 0;
    for (int run = 0; run < 20; run++) {
        for (int k = 0; k < 60; k++) { nb[k] = k < 40 && !(urnd() % 3u) ? 1 + (int)(urnd() % 6u) : 0; seed[k] = urnd(); if (nb[k]) births(streak, block[k], nb[k], kind); }
        pc p[3]; memset(p, 0, sizeof p);
        uint8_t* h = s_mem + A_H; memset(h, 0, 704); settings(h, streak, kind); if (!streak) space(h, kind);
        for (uint32_t t = 0; t < 60u * 48u; t += 6u) {
            uint32_t rows[3] = { 0 }, fade;
            camera(h, 5000u + t, kind);
            for (int q = 0; q < 3; q++) {
                if (t % gap[q]) continue;
                const uint32_t k = t / 48u; const int born = t % 48u ? 0 : nb[k];
                if (born) memcpy(s_mem + A_BIRTH, block[k], 256);
                rows[q] = ours(&p[q], h, streak, born, seed[k], TR_AHEAD, rec[q], &fade);
            }
            if (t % 48u) continue;
            uint32_t nv[3];
            for (int q = 0; q < 3; q++) nv[q] = rows[q] ? pc_arcs_eval((const float (*)[4])rec[q], rows[q], s_slot, 4, v[q][0], PC_PIECE_MAX * 24) : 0;
            if (nv[0] != nv[1] || nv[0] != nv[2]) { other++; continue; }
            const uint32_t per = pc_rec_unit(streak ? PC_REC_STREAKS : PC_REC_TRAILS, 7u);
            for (int q = 1; q < 3; q++)                                         /* pieces from hits may stand in another order */
                for (uint32_t i = 0; i < nv[0]; i += per) {
                    double best = 1e9;
                    for (uint32_t o = 0; o < nv[0]; o += per) { double d = 0; for (uint32_t w = 0; w < per; w++) for (int c = 0; c < 12; c++) { const double e = fabs(v[0][i + w][c] - v[q][o + w][c]); if (e > d) d = e; } if (d < best) best = d; }
                    n++; if (best > worst) worst = best;
                }
        }
        for (int q = 0; q < 3; q++) tr_free(&p[q].n);
    }
    CHECK(n > 1000 && !other && worst < 2e-2, "%llu pieces compared, pictures with another number of them: %llu, largest difference %.2g", (unsigned long long)n, (unsigned long long)other, worst);
}

static void garbage(void)
{
    printf("garbage\n");
    static float rec[PC_REC_ROWS][4], back[PC_REC_ROWS][4];
    uint64_t recs = 0, bad_rec = 0, bad_v = 0, boxes = 0;
    static const uint32_t odd[8] = { 0x7FC00000u, 0x7F800000u, 0xFF800000u, 0x7F7FFFFFu, 0xFF7FFFFFu, 0x00000001u, 0xFFFFFFFFu, 0x80000000u };
    for (int run = 0; run < 6000; run++) {
        const int streak = run & 1, kind = (int)(urnd() & 1023u);
        pc p; memset(&p, 0, sizeof p);
        uint8_t* h = s_mem + A_H; memset(h, 0, 704);
        settings(h, streak, kind); if (!streak) space(h, kind);
        for (int fr = 0; fr < 6; fr++) {
            camera(h, 1000u + (uint32_t)fr * (run % 5 ? 48u : urnd() * 99u), kind);
            births(streak, s_mem + A_BIRTH, 5, kind);
            for (uint32_t k = 0, m = 1u + urnd() % 12u; k < m; k++) {
                const uint32_t v = urnd() & 1u ? odd[urnd() & 7u] : urnd() << 8 ^ urnd(), at = (urnd() % (streak ? 0x1F0u : 0x2C0u)) & ~3u;
                if (at != 0x120u) W32(h + at, v);
                W32(s_mem + A_BIRTH + ((urnd() % 256u) & ~3u), urnd() & 1u ? odd[urnd() & 7u] : v);
            }
            if (streak && (int32_t)R32(s_mem + A_BIRTH + 0x40) > 200) W32(s_mem + A_BIRTH + 0x40, 200);
            uint32_t fade = 0;
            const uint32_t rows = ours(&p, h, streak, 5, urnd(), run & 2 ? TR_AHEAD : 0, rec, &fade);
            const float box[6] = { p.n.lo.x, p.n.lo.y, p.n.lo.z, p.n.hi.x, p.n.hi.y, p.n.hi.z };
            for (int k = 0; k < 6; k++) if (!(fabsf(box[k]) <= 1e31f)) { boxes++; break; }
            if (!rows) continue;
            recs++;
            const uint32_t id = pc_arcs_publish((const float (*)[4])rec, rows); uint32_t a = 0, b = 0;
            const int kd = pc_arcs_counts(id, &a, &b);
            if (!kd || pc_arcs_take(id, back, PC_REC_ROWS) != rows) { bad_rec++; continue; }
            static float* v; static uint32_t room; const uint32_t nv = pc_rec_verts(kd, a, b);
            if (nv > room) { free(v); v = (float*)malloc((size_t)nv * 64u); room = nv; }
            if (pc_arcs_eval((const float (*)[4])back, rows, s_slot, 4, v, room) != nv) { bad_rec++; continue; }
            for (uint32_t k = 0; k < nv * 16u; k++) if (!(fabsf(v[k]) < 1e30f)) { bad_v++; break; }
        }
        tr_free(&p.n);
    }
    CHECK(recs > 5000 && !bad_rec && !bad_v && !boxes, "%llu records: %llu refused, %llu with a vertex that is no number, %llu boxes that are none",
          (unsigned long long)recs, (unsigned long long)bad_rec, (unsigned long long)bad_v, (unsigned long long)boxes);
    float one[PC_STREAK_HEAD + PC_STREAK_ROWS][4]; memset(one, 0, sizeof one);
    one[0][0] = tr_bits(1u | (uint32_t)PC_REC_STREAKS << 24); one[2][0] = tr_bits(0x7FC00000u); one[5][1] = tr_bits(0x7F800000u); one[12][3] = tr_bits(0xFFFFFFFFu); one[13][0] = 3e9f;
    const uint32_t ch = pc_rec_bound(one, PC_STREAK_HEAD + PC_STREAK_ROWS); uint32_t w; memcpy(&w, &one[12][3], 4);
    CHECK(ch == 3 && one[2][0] == 0.0f && one[5][1] == PC_REC_LIMIT && one[13][0] == PC_REC_LIMIT && w == 0xFFFFFFFFu, "the bounds: 3 numbers of a record changed (%u), a clock left alone", ch);
}

/* ---- the compute pass ---- */
#include "pc_arcs_gpu.h"
static void on_gpu(void)
{
    printf("the compute pass\n");
    if (!device()) return;
    if (!vk_arc_init()) { CHECK(0, "vk_arc_init"); return; }
    enum { NODES = 24 };
    static float rec[NODES][PC_REC_ROWS][4]; static float v[PC_PIECE_MAX * 24 * 6 * 4];
    static const s8 slot[4] = { 0, 2, 1, 5 };
    pc p[NODES]; memset(p, 0, sizeof p);
    static uint8_t heads[NODES][704];
    for (int q = 0; q < NODES; q++) { settings(heads[q], q & 1, K_FADE | (q & 2 ? K_BOX : 0) | (q & 4 ? K_OWN | K_ROUND : 0)); if (!(q & 1)) space(heads[q], q & 8 ? K_SPACE : 0); }
    u32 id[NODES], rows[NODES], cpu0 = 0;
    for (int frame = 0; frame < 6; frame++) {
        s_ndraw = 0; s_fif_cur = (u32)frame & 1u;
        vk_arc_done();
        CK(pvkResetCommandBuffer(s_vk.cmd, 0));
        VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }; CK(pvkBeginCommandBuffer(s_vk.cmd, &bi));
        vk_arc_open(s_vk.cmd);
        for (int q = 0; q < NODES; q++) {
            uint32_t fade;
            camera(heads[q], 9000u + (uint32_t)frame * 60u, K_FADE);
            const int nb = frame < 2 ? 6 + q : 0;
            if (nb) births(q & 1, s_mem + A_BIRTH, nb, 0);
            rows[q] = ours(&p[q], heads[q], q & 1, nb, urnd(), 0, rec[q], &fade);
            id[q] = rows[q] ? pc_arcs_publish((const float (*)[4])rec[q], rows[q]) : 0;
            const u32 d = s_ndraw;
            vk_eng_draw_arcs(NULL, id[q], slot, 6);
            if (s_ndraw != d + 1u) { CHECK(0, "one draw a record"); return; }
            cpu0 += !frame && s_draw[d].v != NULL;
        }
        CK(pvkEndCommandBuffer(s_vk.cmd));
        VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &s_vk.cmd };
        CK(pvkQueueSubmit(s_vk.q, 1, &si, VK_NULL_HANDLE)); CK(pvkQueueWaitIdle(s_vk.q));
        if (!frame) { CHECK(cpu0 == NODES && s_arc.armed, "the first frame's records come from the CPU (%u of %u) and arm the pass", cpu0, NODES); continue; }
        double worst = 0, sum = 0; u64 cnt = 0; u32 gpu = 0, bad = 0;
        for (int q = 0; q < NODES; q++) {
            const u32 nv = pc_arcs_eval((const float (*)[4])rec[q], rows[q], (const int8_t*)slot, 6, v, PC_PIECE_MAX * 24);
            if (s_draw[q].v) continue;
            gpu++;
            const float* o = (const float*)((const u8*)s_arc.out[s_fif_cur].ptr + s_draw[q].vo);
            for (u32 i = 0; i < nv * 24u; i++) { const double e = fabs(o[i] - v[i]) / (1.0 + fabs(v[i])); if (!(e < 1e9)) bad++; else { sum += e; cnt++; if (e > worst) worst = e; } }
            uint32_t a, b; const int kd = pc_arcs_counts(id[q], &a, &b);
            if (s_draw[q].nv != nv || s_draw[q].ni != pc_rec_index_count(kd, a, b)) bad++;
            static u32 ix[PC_PIECE_MAX * 80]; const u32 ni = pc_rec_indices(kd, a, b, ix);
            if (ni != s_draw[q].ni || memcmp(ix, (const u8*)s_arc.idx.ptr + s_draw[q].io, (size_t)ni * 4u)) bad++;
        }
        CHECK(!bad && gpu >= (frame < 4 ? 1u : NODES), "frame %d: %u of %u records by the GPU, %u values not finite or draws of the wrong size", frame, gpu, NODES, bad);
        CHECK(sum / (double)cnt < 1e-4 && worst < 2e-2, "GPU against CPU over %llu values: mean %.2g, largest %.2g", (unsigned long long)cnt, sum / (double)cnt, worst);
    }
    vk_arc_shutdown();
}

int main(void)
{
    lives(1, 0, "at most once round");
    lives(1, K_ROUND | K_FADE, "turning on and on, faded by light and depth");
    lives(1, K_DROP | K_FADE, "the unseen dropped");
    lives(0, 0, "from a point");
    lives(0, K_BOX | K_FADE | K_SPACE, "from a box, away from a place, faded, a space of its own");
    lives(0, K_MESH | K_AIM_MESH | K_STAYS | K_SPACE | K_OWN, "from a mesh, staying behind, a colour each");
    lives(0, K_BOX | K_STAYS | K_PLANES | K_SPACE, "bouncing off planes");
    rates(1, K_ROUND, "streaks");
    rates(0, K_BOX | K_STAYS | K_SPACE, "trails");
    rates(0, K_BOX | K_STAYS | K_PLANES | K_EVEN, "trails that bounce, every bounce the same way");
    garbage();
    on_gpu();
    printf("%s: %d failed\n", s_bad ? "FAILED" : "PASSED", s_bad);
    return s_bad != 0;
}
