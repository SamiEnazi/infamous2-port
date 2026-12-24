/*
 * Lightning arcs (pc/arcs): pc_arcs.cpp and vk_arcs.inc, no game, no window, a few seconds.
 *   1. the evaluator against job 217 itself (native_jobs/job217.c, compiled in): thousands of whole arcs and branches with
 *      the same settings; the shapes are other random ones, their statistics must agree: how far the zigzag leaves the
 *      curve, the length of its line, segment turns, widths, brightness, colours, texture, box
 *   2. a branch starts on its parent's joint; the jitter holds for a tick and changes with it; degenerate input stays finite
 *   3. whole lives (libs/game/pc_arc_sim.h): bursts run for a second beside the job, frame by frame, in every kind of
 *      emitter: living arcs, light, strength, widths, where the branches go; nothing outside the box
 *   4. the compute pass (the backend's own code) against the evaluator: the same vertices from the same records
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
#include "../../spurs/native_jobs/job217.c"
#undef S1
#undef CAP
#include "../pc_arcs.h"
#include "../../game/pc_arc_sim.h"

static int s_bad;
#define CHECK(c, ...) do { const int c_ = (c); printf("  [%s] ", c_ ? "ok" : "FAIL"); printf(__VA_ARGS__); printf("\n"); s_bad += !c_; } while (0)
static uint32_t s_r = 12345u;
static float frnd(float a, float b) { s_r = s_r * 1664525u + 1013904223u; return a + (b - a) * (float)(s_r >> 8) / 16777216.0f; }
static float bf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

/* ---- the job's services over one block of memory; guest addresses are offsets into it ---- */
static u8 s_mem[1 << 20] __attribute__((aligned(128)));
static const uint8_t* t_read(wws_njob* nj, uint32_t ea, uint32_t n) { (void)nj; return ea + n <= sizeof s_mem ? s_mem + ea : NULL; }
static void t_put(wws_njob* nj, uint32_t ea, const uint8_t* s, uint32_t n, const uint8_t* dc) { (void)nj; (void)dc; memcpy(s_mem + ea, s, n); }
static uint32_t t_add(wws_njob* nj, uint32_t ea, uint32_t v) { (void)nj; const uint32_t o = r32(s_mem + ea); w32(s_mem + ea, o + v); return o; }

enum { A_E = 0x1000, A_ODDS = 0x2000, A_LIST = 0x3000, A_CUR = 0x4000, A_PAR = 0x5000, A_OUT = 0x6000, A_ITEMS = 0x10000, A_VERTS = 0x40000 };
typedef struct { float w[3], cone, lo, hi, in, out, j[3], texrep, span; int ncol; u8 col[32]; float len; } style;

static void make_E(u8* E, const style* s, uint32_t now, uint32_t nseed)
{
    memset(E, 0, EBLK);
    for (int k = 0; k < 4; k++) { wf(E + 0x10 + 20 * k, 1.0f); }
    for (int k = 0; k < 4; k++) wf(E + 0xA0 + 16 * k + 12, -1e9f);             /* view planes that hold everything */
    w32(E + 0x120, now); wf(E + 0x124, 1.0f / 30.0f);
    w32(E + 0x128, A_CUR); w32(E + 0x12C, A_VERTS + 0x40000); w32(E + 0x130, A_CUR + 128); w32(E + 0x134, A_ITEMS + 0x10000);
    wf(E + 0x138, 1.0f);
    wf(E + 0x164, 1.0f); wf(E + 0x170, 1.0f); wf(E + 0x17C, 1e6f); wf(E + 0x180, 2e6f);
    wf(E + 0x19C, 1.0f); wf(E + 0x1A0, 1.0f);
    wf(E + 0x1AC, 0.0f); wf(E + 0x1B0, 100.0f);
    for (int k = 0; k < 3; k++) wf(E + 0x1E0 + 4 * k, s->w[k]);
    wf(E + 0x1FC, 0.25f);                                                      /* a branch at every fourth joint */
    wf(E + 0x208, 0.4f); wf(E + 0x20C, 1.0f);
    wf(E + 0x210, 0.4f); wf(E + 0x214, 0.8f);
    wf(E + 0x218, 0.1f); wf(E + 0x21C, 0.4f); wf(E + 0x220, 0.9f); wf(E + 0x224, 1.0f);
    wf(E + 0x250, 0.0f); wf(E + 0x254, 1.0f); wf(E + 0x258, 0.0f); wf(E + 0x25C, 0.0f);
    wf(E + 0x260, s->lo); wf(E + 0x264, s->hi); wf(E + 0x268, s->in); wf(E + 0x26C, s->out); wf(E + 0x270, acosf(s->cone));
    wf(E + 0x27C, s->texrep); wf(E + 0x284, s->span);
    for (int k = 0; k < 3; k++) wf(E + 0x288 + 4 * k, s->j[k]);
    wf(E + 0x294, 0.5f);
    memcpy(E + 0x2A0, s->col, 32);
    E[0x2C1] = (u8)s->ncol; E[0x2C2] = s->ncol == 0;
    w32(E + 0x2E8, nseed);
    const float L = s->len, p[12] = { 1, 2, 3, 1 + L, 2, 3, 0, L * 0.4f, 0, 0, -L * 0.3f, 0 };
    for (int k = 0; k < 12; k++) wf(E + 0x320 + 4 * k, p[k]);
    wf(E + 0x35C, cosf(0.4f)); wf(E + 0x360, cosf(1.0f));
    w32(E + 0x374, now); w32(E + 0x378, now);
}
static float sty_row(const style* s, float (*r)[4], uint32_t n, uint32_t nw, uint32_t nb, uint32_t tick)
{
    memset(r, 0, PC_ARC_HEAD * 16u);
    r[0][0] = bf(n); r[0][1] = bf(nw); r[0][2] = bf(nb); r[0][3] = bf(tick);
    r[1][0] = s->w[0]; r[1][1] = s->w[1]; r[1][2] = s->w[2]; r[1][3] = s->cone;
    r[2][0] = s->lo; r[2][1] = s->hi - s->lo; r[2][2] = s->j[0]; r[2][3] = s->j[1];
    r[3][0] = s->j[2]; r[3][1] = 1.0f / s->in; r[3][2] = 0.0f; r[3][3] = -1.0f / (1.0f - s->out);
    r[4][0] = 1.0f / (1.0f - s->out); r[4][1] = s->texrep; r[4][2] = s->span; r[4][3] = (float)s->ncol;
    r[5][0] = 0.0f; r[5][1] = 1.0f;
    memcpy(r[6], s->col, 32);
    return 0;
}
static void test_row(float (*r)[4], uint32_t i, const float p0[3], const float p1[3], const float d0[3], const float d1[3], uint32_t seed, uint32_t bits,
                    float size, float alpha, float glow, float tex, float start)
{
    float (*a)[4] = r + PC_ARC_HEAD + PC_ARC_ROWS * i;
    for (int k = 0; k < 3; k++) { a[0][k] = p0[k]; a[1][k] = p1[k]; a[2][k] = d0[k]; a[3][k] = d1[k]; }
    a[0][3] = bf(seed); a[1][3] = bf(bits); a[2][3] = size; a[3][3] = alpha;
    a[4][0] = glow; a[4][1] = tex; a[4][2] = start; a[4][3] = 0;
}

/* what is compared: sums over many arcs */
typedef struct { double n, line, off, offmax, width, turn, rgb[3], a, v; double lo, hi; } stat;
static void curve_pt(const style* s, float t, float o[3])
{
    const float L = s->len, u = 1 - t, ws = t * t * (3 * u + t), w0 = t * u * u, w1 = -t * t * u;
    o[0] = 1 + L * ws; o[1] = 2 + L * 0.4f * w0 - L * 0.3f * w1; o[2] = 3;
}
static void add_arc(stat* st, const float (*pos)[4], const float (*dir)[4], const float (*col)[4], int n, const style* s, int whole)
{
    double line = 0, off = 0, mx = 0, w = 0, turn = 0;
    float prev[3] = { 0 };
    for (int i = 0; i <= n; i++) {
        double best = 1e30;
        if (whole) {                                                          /* how far from the curve */
            for (int k = 0; k <= 200; k++) {
                float c[3]; curve_pt(s, (float)k / 200.0f, c);
                const double d = (c[0] - pos[i][0]) * (c[0] - pos[i][0]) + (c[1] - pos[i][1]) * (c[1] - pos[i][1]) + (c[2] - pos[i][2]) * (c[2] - pos[i][2]);
                if (d < best) best = d;
            }
        } else {
            double q[3], e[3], ee = 0, qe = 0;
            for (int k = 0; k < 3; k++) { q[k] = pos[i][k] - pos[0][k]; e[k] = pos[n][k] - pos[0][k]; ee += e[k] * e[k]; qe += q[k] * e[k]; }
            best = 0; for (int k = 0; k < 3; k++) { const double d = q[k] - e[k] * (ee > 0 ? qe / ee : 0); best += d * d; }
        }
        off += sqrt(best); if (sqrt(best) > mx) mx = sqrt(best);
        w += pos[i][3];
        for (int k = 0; k < 3; k++) st->rgb[k] += col[i][k] / (n + 1);
        st->a += col[i][3] / (n + 1); st->v += dir[i][3] / (n + 1);
        if (i) {
            float e[3]; double l = 0; for (int k = 0; k < 3; k++) { e[k] = pos[i][k] - pos[i - 1][k]; l += e[k] * e[k]; }
            l = sqrt(l); line += l;
            for (int k = 0; k < 3; k++) e[k] /= (float)(l > 0 ? l : 1);
            if (i > 1) turn += acos(fmax(-1, fmin(1, e[0] * prev[0] + e[1] * prev[1] + e[2] * prev[2])));
            memcpy(prev, e, sizeof prev);
        }
    }
    st->n++; st->line += line; st->off += off / (n + 1); st->offmax += mx; st->width += w / (n + 1); st->turn += turn / (n - 1);
}
static void near_check(const char* what, double a, double b, double rel, double abs_)
{
    CHECK(fabs(a - b) <= fabs(a) * rel + abs_, "%-34s job %10.5f  record %10.5f", what, a, b);
}

static void against_job(const style* s, const char* name)
{
    printf("%s\n", name);
    stat J[2], R[2]; memset(J, 0, sizeof J); memset(R, 0, sizeof R);
    static float rec[PC_ARC_RECROWS(PC_ARC_MAX)][4], v[PC_ARC_MAX * PC_ARC_WVERTS][4][4];
    static const int8_t slot[4] = { 0, 1, 2, 3 };
    uint32_t branches = 0, wholes = 0;
    for (uint32_t it = 0; it < 400; it++) {
        u8* E = s_mem + A_E;
        make_E(E, s, 100000u + it * 48u, 0x1234567u + it * 977u);
        E[0x38D] = 8;
        memset(s_mem + A_ODDS, 0, 16);
        s_mem[A_ODDS] = 85; s_mem[A_ODDS + 1] = 170;
        w32(s_mem + A_LIST, EBLK); w32(s_mem + A_LIST + 4, A_E); w32(s_mem + A_LIST + 8, 16); w32(s_mem + A_LIST + 12, A_ODDS);
        w32(s_mem + A_CUR, A_VERTS); w32(s_mem + A_CUR + 128, A_ITEMS); w32(s_mem + A_PAR, A_OUT);
        wws_njob nj; memset(&nj, 0, sizeof nj);
        nj.buf[1].used = nj.buf[1].load = nj.buf[1].list = 1; nj.buf[1].ea = A_LIST; nj.buf[1].size = 16;
        nj.params = s_mem + A_PAR; nj.params_len = 4; nj.read = t_read; nj.put = t_put; nj.atomic_add = t_add;
        if (!run217(&nj)) { CHECK(0, "job 217 declined (%u)", nj.fallback); return; }
        const u8* st = s_mem + A_OUT;                                          /* its state: node +0x00 .. */
        const uint32_t items = r32(st + 0xB0), verts = r32(st + 0xB4), count = st[0xBA];
        const u8* vp = s_mem + verts;
        for (uint32_t i = 0; i < count; i++) {
            const u8* a = s_mem + items + ITEM * i;
            const int n = a[0x67] - 1, whole = a[0x64] == 0xFF;
            if (n < 1) continue;
            float pos[22][4], dir[22][4], col[22][4];
            for (int k = 0; k <= n; k++, vp += VERT) {
                for (int q = 0; q < 4; q++) { pos[k][q] = rf(vp + 4 * q); dir[k][q] = h2f(r16(vp + 16 + 2 * q)); col[k][q] = vp[24 + q] / 255.0f; }
            }
            if (!whole) for (int k = 0; k <= n; k++) pos[k][3] /= h2f(r16(a + 0x48));
            add_arc(&J[!whole], pos, dir, col, n, s, whole);
            if (whole) wholes++; else branches++;
        }
        /* the same number of arcs from a record: whole ones between the same ends, branches as straight pieces like the job's */
        const float L = s->len, p0[3] = { 1, 2, 3 }, p1[3] = { 1 + L, 2, 3 }, d0[3] = { 0, L * 0.4f, 0 }, d1[3] = { 0, -L * 0.3f, 0 }, z[3] = { 0, 0, 0 };
        uint32_t nw = 8, nb = 0;                                               /* every branch the job made, not the first few: those sit near the start */
        for (uint32_t k = 0; k < count; k++) { const u8* q = s_mem + items + ITEM * k; nb += q[0x64] != 0xFF && q[0x67] > 1; }
        sty_row(s, rec, nw + nb, nw, nb, it);
        for (uint32_t i = 0; i < nw; i++) test_row(rec, i, p0, p1, d0, d1, it * 64u + i, PC_ARC_SEGS | 256u | (uint32_t)frnd(0, 2.999f) << 9, 1.0f, 1.0f, 0.5f, frnd(0, 1), 0.0f);
        for (uint32_t i = 0; i < nb; i++) {
            const u8* a = NULL;                                                /* the end and place of one of the job's */
            for (uint32_t k = 0, skip = i; k < count; k++) { const u8* q = s_mem + items + ITEM * k; if (q[0x64] != 0xFF && q[0x67] > 1 && !skip--) { a = q; break; } }
            uint32_t joint = 5; float e[3] = { 1 + L * 0.5f, 2 + L * 0.2f, 3 }, start = 0.25f, tex = 0.5f;
            if (a) { for (int k = 0; k < 3; k++) e[k] = rf(a + 12 + 4 * k); start = a[0x65] / 255.0f; joint = (uint32_t)(start * 21.0f + 0.5f); tex = h2f(r16(a + 0x4A)); }
            test_row(rec, nw + i, z, e, z, z, it * 64u + 32u + i, PC_ARC_BSEGS | (a ? a[0x66] & 7u : 0u) << 9 | joint << 12 | (i % nw) << 20, 1.0f, a ? 1.0f : 1e-9f, 0.5f, tex, start);
        }
        const uint32_t nv = pc_arcs_eval((const float (*)[4])rec, PC_ARC_RECROWS(nw + nb), slot, 4, &v[0][0][0], PC_ARC_MAX * PC_ARC_WVERTS);
        if (nv != nw * PC_ARC_WVERTS + nb * PC_ARC_BVERTS) { CHECK(0, "evaluator wrote %u vertices", nv); return; }
        const float (*q)[4][4] = (const float (*)[4][4])v;
        for (uint32_t i = 0; i < nw + nb; i++) {
            const int whole = i < nw, n = whole ? (int)PC_ARC_SEGS : (int)PC_ARC_BSEGS;
            float pos[22][4], dir[22][4], col[22][4];
            for (int k = 0; k <= n; k++, q += 2) { memcpy(pos[k], q[0][0], 16); memcpy(col[k], q[0][1], 16); memcpy(dir[k], q[0][2], 16); }
            if (whole || rec[PC_ARC_HEAD + PC_ARC_ROWS * i + 3][3] > 0.5f) add_arc(&R[!whole], pos, dir, col, n, s, whole);
        }
    }
    printf("  the job made %u whole arcs with %.2f branches each (a branch at 1/4 of 21 joints: 5.25 before its size limit and its room for 64)\n", wholes, (double)branches / wholes);
    for (int b = 0; b < 2; b++) {
        stat *x = &J[b], *y = &R[b];
        printf(" %s\n", b ? "branches" : "whole arcs");
        near_check("length of the line / arc", x->line / x->n, y->line / y->n, b ? 0.10 : 0.02, 0);
        near_check("mean distance from the curve", x->off / x->n, y->off / y->n, b ? 0.10 : 0.04, 0);
        near_check("largest distance from the curve", x->offmax / x->n, y->offmax / y->n, b ? 0.10 : 0.04, 0);
        near_check("turn between segments (rad)", x->turn / x->n, y->turn / y->n, 0.05, 0);
        near_check("half width", x->width / x->n, y->width / y->n, 0.02, 0.001);
        near_check("red", x->rgb[0] / x->n, y->rgb[0] / y->n, 0.03, 0.006);
        near_check("green", x->rgb[1] / x->n, y->rgb[1] / y->n, 0.03, 0.006);
        near_check("blue", x->rgb[2] / x->n, y->rgb[2] / y->n, 0.03, 0.006);
        near_check("glow", x->a / x->n, y->a / y->n, 0.03, 0.006);
        near_check("texture position", x->v / x->n, y->v / y->n, 0.06, 0.03);
    }
}

static void own_rules(const style* s)
{
    printf("the record's own rules\n");
    static float rec[PC_ARC_RECROWS(4)][4], a[2 * 44][4][4], b[2 * 44][4][4];
    static const int8_t slot[4] = { 0, 1, 2, 3 };
    const float p0[3] = { 1, 2, 3 }, p1[3] = { 11, 2, 3 }, d0[3] = { 0, 4, 0 }, d1[3] = { 0, -3, 0 }, z[3] = { 0, 0, 0 }, e[3] = { 6, 9, 3 };
    style still = *s; still.j[0] = still.j[1] = still.j[2] = 0;
    sty_row(&still, rec, 2, 1, 1, 7);
    test_row(rec, 0, p0, p1, d0, d1, 99, PC_ARC_SEGS | 256u, 1, 1, 0.5f, 0, 0);
    test_row(rec, 1, z, e, z, z, 100, PC_ARC_BSEGS | 9u << 12, 1, 1, 0.5f, 0, 0.4f);
    pc_arcs_eval((const float (*)[4])rec, PC_ARC_RECROWS(2), slot, 4, &a[0][0][0], 88);
    CHECK(!memcmp(a[18][0], a[44][0], 12), "without jitter a branch starts exactly on its parent's joint");
    {   /* like the job's: the zigzag of a branch does not come back to the line at its tip, so along the line only */
        float ln = 0, al = 0; for (int k = 0; k < 3; k++) { const float q = e[k] - a[44][0][k]; ln += q * q; al += q * (a[44 + 14][0][k] - a[44][0][k]); }
        CHECK(fabsf(al / ln - 1.0f) < 1e-4f, "and reaches its end (%.5f of the way)", al / ln);
    }
    CHECK(fabsf(a[0][0][0] - 1) + fabsf(a[42][0][0] - 11) < 1e-3f, "a whole arc runs from end to end");
    sty_row(s, rec, 2, 1, 1, 7);
    pc_arcs_eval((const float (*)[4])rec, PC_ARC_RECROWS(2), slot, 4, &a[0][0][0], 88);
    pc_arcs_eval((const float (*)[4])rec, PC_ARC_RECROWS(2), slot, 4, &b[0][0][0], 88);
    CHECK(!memcmp(a, b, 60 * 64), "the same tick: the same arc");
    rec[0][3] = bf(8);
    pc_arcs_eval((const float (*)[4])rec, PC_ARC_RECROWS(2), slot, 4, &b[0][0][0], 88);
    double d = 0, m = 0;
    for (int i = 0; i < 22; i++) for (int k = 0; k < 3; k++) { const double q = fabs(a[2 * i][0][k] - b[2 * i][0][k]); d += q / 66; if (q > m) m = q; }
    const double J = s->j[0] + s->j[1] * 0.5 + s->j[2] / 3;                    /* two uniform numbers of +-J are 2J/3 apart on average */
    CHECK(d > J * 0.45 && d < J * 0.9 && m <= 2.0 * (fabs(s->j[0]) + fabs(s->j[1]) + fabs(s->j[2])) + 1e-4, "the next tick moves every joint: %.4f on average (2/3 of the jitter %.4f is %.4f), %.4f at most", d, J, J * 2 / 3, m);
    pc_arc_shape sh; pc_arcs_shape((const float (*)[4])rec, PC_ARC_RECROWS(2), 0, 18, &sh);
    float c[3]; const float t = sh.light_t, u = 1 - t, ws = t * t * (3 * u + t), w0 = t * u * u, w1 = -t * t * u;
    for (int k = 0; k < 3; k++) c[k] = p0[k] + (p1[k] - p0[k]) * ws + d0[k] * w0 + d1[k] * w1 + sh.light_off[k];
    float jt[3]; pc_arcs_jitter(99, 8, 18, jt);
    CHECK(fabsf(c[0] - sh.joint[18][0]) + fabsf(c[1] - sh.joint[18][1]) + fabsf(c[2] - sh.joint[18][2]) < 1e-3f, "the light's place from (parameter, offset)");
    CHECK(sh.zig > 0 && sh.zig < 0.5f && sh.length > 9.9f, "shape: zigzag %.3f of the length %.3f", sh.zig, sh.length);
    float worst = 0;                                                           /* no joint may leave the box the game side makes from it */
    for (uint32_t q = 0; q < 2000; q++) {
        rec[PC_ARC_HEAD][3] = bf(q * 7u); pc_arcs_shape((const float (*)[4])rec, PC_ARC_RECROWS(2), 0, 18, &sh);
        for (int i = 0; i <= 21; i++) {
            const float r = sh.zig * sh.length + 1e-3f, lo[3] = { 1 - r, 1 - r, 3 - r }, hi[3] = { 11 + r, 2 + 4 / 3.0f + r, 3 + r };
            for (int k = 0; k < 3; k++) { worst = fmaxf(worst, lo[k] - sh.joint[i][k]); worst = fmaxf(worst, sh.joint[i][k] - hi[k]); }
        }
    }
    CHECK(worst <= 0.0f, "2000 arcs stay in the box of their four control points and their zigzag (%.4f)", worst);
    /* nothing that is not a number, whatever comes in */
    int bad = 0;
    for (int q = 0; q < 4000; q++) {
        style w = *s; if (q % 5 == 0) w.lo = w.hi = 0; if (q % 7 == 0) w.span = 0;
        sty_row(&w, rec, 2, 1, 1, (uint32_t)q);
        float x[4][3]; for (int i = 0; i < 4; i++) for (int k = 0; k < 3; k++) x[i][k] = q % 3 == 0 ? 0.0f : q % 3 == 1 ? frnd(-1e6f, 1e6f) : frnd(-1e-20f, 1e-20f);
        if (q % 11 == 0) memcpy(x[1], x[0], 12);
        test_row(rec, 0, x[0], x[1], x[2], x[3], (uint32_t)q, PC_ARC_SEGS | 256u, 1, 1, 0.5f, 0, 0);
        test_row(rec, 1, z, x[1], z, z, (uint32_t)q + 1u, PC_ARC_BSEGS | 20u << 12, 1, 1, 0.5f, 0, 1.0f);
        pc_arcs_eval((const float (*)[4])rec, PC_ARC_RECROWS(2), slot, 4, &a[0][0][0], 88);
        for (int i = 0; i < 60 * 16; i++) if (!isfinite((&a[0][0][0])[i])) { bad++; break; }
    }
    CHECK(!bad, "4000 degenerate arcs (no length, no segments, 1e6 and 1e-20 apart): %d with a value that is not finite", bad);
    /* the ring */
    uint32_t id = pc_arcs_publish((const float (*)[4])rec, PC_ARC_RECROWS(2)), nw = 0, nb = 0; static float back[PC_ARC_RECROWS(4)][4];
    CHECK(id && pc_arcs_counts(id, &nw, &nb) && nw == 1 && nb == 1 && pc_arcs_take(id, back, PC_ARC_RECROWS(4)) == PC_ARC_RECROWS(2) && !memcmp(back, rec, PC_ARC_RECROWS(2) * 16u), "a published record comes back");
    for (uint32_t i = 0; i < PC_ARC_KEEP; i++) pc_arcs_publish((const float (*)[4])rec, PC_ARC_RECROWS(2));
    CHECK(!pc_arcs_counts(id, &nw, &nb) && !pc_arcs_take(id, back, PC_ARC_RECROWS(4)) && !pc_arcs_fresh(id), "and is gone after %u more", PC_ARC_KEEP);
}

/* ---- whole lives beside the job ---- */
enum { L_SWING = 1, L_OWN = 2, L_LOCAL = 4, L_FADE = 8, L_PULSE = 16 };
enum { A_GRID = 0x8000, A_PTS = 0xC000, A_KEEP = 0xD000 };
typedef struct { double alive, made, lit, la, l[3], nv, hw, red, a, p[3], tipz, ntip; } sums;
static void life_E(u8* E, const style* s, uint32_t now, uint32_t nseed, int kind)
{
    make_E(E, s, now, nseed);
    wf(E + 0x164, 0.6f); wf(E + 0x168, 0.8f); wf(E + 0x16C, -0.9f);            /* size, strength and glow over the life */
    wf(E + 0x170, 1.0f); wf(E + 0x174, -0.2f); wf(E + 0x178, -0.6f);
    wf(E + 0x294, 0.5f); wf(E + 0x298, 0.3f);
    wf(E + 0x19C, 0.2f); wf(E + 0x1A0, 0.8f); wf(E + 0x220, 0.1f); wf(E + 0x224, 0.4f);
    wf(E + 0x258, 0.5f); wf(E + 0x25C, 1.5f); wf(E + 0x274, 0.1f);
    if (kind & (L_SWING | L_OWN)) {
        wf(E + 0x1EC, 0.1f); wf(E + 0x1F0, 0.5f); wf(E + 0x1F4, 0.8f); wf(E + 0x1F8, 1.3f); wf(E + 0x278, 0.3f); wf(E + 0x280, 0.2f);
        wf(E + 0x238, 0.5f); wf(E + 0x23C, 1.5f); wf(E + 0x240, 0.2f); wf(E + 0x244, 0.7f); wf(E + 0x248, 0.3f); wf(E + 0x24C, 0.9f);
        for (int k = 0; k < 6; k++) w16(E + 0x350 + 2 * k, 300u + 170u * (uint32_t)k);
        w32(E + 0x374, now - 5000u);
        E[0x2C0] = (kind & L_OWN) != 0;
    }
    const float mt[12] = { 0.8f, -0.6f, 0, 3, 0.6f, 0.8f, 0, -2, 0, 0, 1, 5 };
    for (int k = 0; k < 12; k++) wf(E + 0x2F0 + 4 * k, mt[k]);
    if (kind & L_LOCAL) { w32(E + 0x1B4, 2); w16(E + 0x1CC, 6); w16(E + 0x1D0, 4); E[0x38E] = 1; }
    if (kind & L_FADE) {
        wf(E + 0x110, -12); wf(E + 0x114, 1); wf(E + 0x118, 4); wf(E + 0x17C, 10); wf(E + 0x180, 40);
        wf(E, 1); wf(E + 4, 0); wf(E + 8, 0); wf(E + 12, 0);
        const float vm[16] = { 0, 0, 0, 1,  -0.5f, 0, 0, 0,  0, 0.5f, 0, 0,  0, 0, 0, 0 };
        for (int k = 0; k < 16; k++) wf(E + 0x10 + 4 * k, vm[k]);
        for (int k = 0; k < 4; k++) { wf(E + 0x50 + 4 * k, 5.0f + (float)k); wf(E + 0x60 + 4 * k, 0.1f); }
        wf(E + 0x70, 0.05f); wf(E + 0x74, 0.7f); wf(E + 0x78, 0.1f); E[0x7C] = 1; E[0x7D] = 1;
        wf(E + 0x80, 0.1f); wf(E + 0x84, 0.02f); wf(E + 0x88, 0.5f); wf(E + 0x8C, 0.1f); wf(E + 0x90, 0.8f);
        for (int k = 0; k < 64 * 36 * 4; k++) s_mem[A_GRID + k] = (u8)(40 + (k * 37) % 90);
    }
    if (kind & L_PULSE) { wf(E + 0x228, 0.2f); wf(E + 0x22C, 0.4f); wf(E + 0x230, 0.05f); wf(E + 0x234, 0.15f); w32(E + 0x378, now); wf(E + 0x37C, 0.3f); }
    for (int k = 0; k < 6; k++) { const float pt[4] = { (float)(k * 2), (float)(k % 3), (float)(k & 1) * 2, 1 }; for (int q = 0; q < 4; q++) wf(s_mem + A_PTS + 16 * k + 4 * q, pt[q]); }
    for (int k = 0; k < 4; k++) { w16(s_mem + A_PTS + 96 + 4 * k, (uint32_t)k); w16(s_mem + A_PTS + 98 + 4 * k, (uint32_t)(5 - k)); }
}
static int job_run(u8* E, uint32_t nnew, uint32_t items, uint32_t count)
{
    uint32_t n = 0;
#define LST(sz, ea) (w32(s_mem + A_LIST + 8 * n, sz), w32(s_mem + A_LIST + 8 * n + 4, ea), n++)
    E[0x38D] = (u8)nnew;
    LST(EBLK, A_E);
    if (E[0x7C]) LST(64 * 36 * 4, A_GRID);
    if (nnew) { s_mem[A_ODDS] = 85; s_mem[A_ODDS + 1] = 170; LST(16, A_ODDS); if (r16(E + 0x1CC)) LST(96 + 16, A_PTS); }
    if (count) { memcpy(s_mem + A_KEEP, s_mem + items, count * ITEM); LST(count * ITEM, A_KEEP); }
    w32(s_mem + A_CUR, A_VERTS); w32(s_mem + A_CUR + 128, A_ITEMS); w32(s_mem + A_PAR, A_OUT);
    wws_njob nj; memset(&nj, 0, sizeof nj);
    nj.buf[1].used = nj.buf[1].load = nj.buf[1].list = 1; nj.buf[1].ea = A_LIST; nj.buf[1].size = 8 * n;
    nj.params = s_mem + A_PAR; nj.params_len = 4; nj.read = t_read; nj.put = t_put; nj.atomic_add = t_add;
    const int ok = run217(&nj);
    if (!ok) printf("   job 217 declined: %u\n", nj.fallback);
    return ok;
}
static void sum_vert(sums* q, const float p[3], float hw, float red, float a) { q->nv++; q->hw += hw; q->red += red; q->a += a; for (int k = 0; k < 3; k++) q->p[k] += p[k]; }
static void lives(const style* s, int kind, const char* name)
{
    enum { RUNS = 3000, FR = 26 };
    static sums J[FR], R[FR];
    static float rec[PC_ARC_RECROWS(PC_ARC_MAX)][4], v[PC_ARC_MAX * PC_ARC_WVERTS][4][4];
    static arc_style st; static arc_node node; static arc_frame fr;
    static const int8_t slot[4] = { 0, 1, 2, 3 };
    double out = 0, big[2] = { 0, 0 }; int bad = 0;
    memset(J, 0, sizeof J); memset(R, 0, sizeof R); st.have = 0;
    for (uint32_t run = 0; run < RUNS; run++) {
        u8* E = s_mem + A_E;
        const uint32_t t0 = 500000u + run * 4800u;
        life_E(E, s, t0, 0x9000u + run * 77773u, kind);
        arc_reset(&node, run);
        uint32_t items = 0, count = 0;
        for (uint32_t f = 0; f < FR; f++) {
            const uint32_t now = t0 + f * 48u, nnew = f == 0 ? 6u : f == 3 ? 3u : 0u;
            w32(E + 0x120, now); w32(E + 0x2E8, r32(E + 0x2E8) + 1u);
            /* the emitter climbs and drifts: the branches' tips must go along as the job's do */
            const float L = s->len, dz = 0.03f * (float)f, p[6] = { 1 + dz, 2, 3 + dz, 1 + L + dz, 2, 3 + dz };
            for (int k = 0; k < 6; k++) wf(E + 0x320 + 4 * k, p[k]);
            wf(E + 0x31C, 5.0f + dz);
            arc_in in; memset(&in, 0, sizeof in);
            in.ends.p0 = ab_v3(E + 0x320); in.ends.p1 = ab_v3(E + 0x32C); in.ends.d0 = ab_v3(E + 0x338); in.ends.d1 = ab_v3(E + 0x344);
            in.local = E[0x38E];
            for (int k = 0; k < 12; k++) in.m[k / 4][k % 4] = rf(E + 0x2F0 + 4 * k);
            for (int k = 0; k < 6; k++) in.rate[k] = (float)r16(E + 0x350 + 2 * k) * 0.001f;
            in.cos_lo = rf(E + 0x35C); in.cos_hi = rf(E + 0x360); in.swing_from = r32(E + 0x374);
            in.pulse_at = f ? node.in.pulse_at : r32(E + 0x378); in.pulse_per = f ? node.in.pulse_per : rf(E + 0x37C);
            arc_frame_read(&fr, E, E[0x7C] ? s_mem + A_GRID : NULL);
            if (run == 0 && f == 0) arc_style_read(&st, E + 0x140, E + 0x1E0);
            arc_move(&node, &in);
            if (nnew) { static const uint8_t od[2] = { 85, 170 }; arc_spawn(&node, &st, now, nnew, od, s_mem + A_PTS, r16(E + 0x1CC), s_mem + A_PTS + 96, r16(E + 0x1D0)); }
            arc_out o; const uint32_t alive = arc_update(&node, &st, &fr, &o);
            sums *q = &R[f];
            q->alive += alive; q->made += node.total; q->lit += o.nlight; q->la += o.light[3]; for (int k = 0; k < 3; k++) q->l[k] += o.light[k];
            const uint32_t rows = arc_record(&node, &st, &fr, 1.0f, rec);
            const uint32_t nv = rows ? pc_arcs_eval((const float (*)[4])rec, rows, slot, 4, &v[0][0][0], PC_ARC_MAX * PC_ARC_WVERTS) : 0u;
            if (rows && !nv) bad++;
            uint32_t nw = 0, nb = 0; if (rows) { memcpy(&nw, &rec[0][1], 4); memcpy(&nb, &rec[0][2], 4); }
            for (uint32_t i = 0; i < nv; i += 2) {
                sum_vert(q, v[i][0], v[i][0][3], v[i][1][0], v[i][1][3]);
                const float lo[3] = { o.lo.x, o.lo.y, o.lo.z }, hi[3] = { o.hi.x, o.hi.y, o.hi.z };
                for (int k = 0; k < 3; k++) { out = fmax(out, lo[k] - (v[i][0][k] - v[i][0][3])); out = fmax(out, v[i][0][k] + v[i][0][3] - hi[k]); }
                for (int k = 0; k < 16; k++) if (!isfinite(v[i][k / 4][k % 4])) bad++;
            }
            for (uint32_t i = 0; i < nb; i++) { q->tipz += v[nw * PC_ARC_WVERTS + i * PC_ARC_BVERTS + 14][0][2] - v[nw * PC_ARC_WVERTS + i * PC_ARC_BVERTS][0][2]; q->ntip++; }
            /* the job, on what it left the last time */
            if (!job_run(E, nnew, items, count)) { CHECK(0, "%s", name); return; }
            memcpy(E + STATE, s_mem + A_OUT, EBLK - STATE);
            items = r32(E + 0x380); count = E[0x38A];
            q = &J[f];
            q->alive += E[0x38B]; q->made += count; q->lit += E[0x38C]; q->la += rf(E + 0x370); for (int k = 0; k < 3; k++) q->l[k] += rf(E + 0x364 + 4 * k);
            const u8* vp = s_mem + r32(E + 0x384);
            for (uint32_t i = 0; i < count; i++) {
                const u8* it = s_mem + items + ITEM * i; const u32 n = it[0x67];
                for (uint32_t k = 0; k < n; k++) { const float pp[3] = { rf(vp + VERT * k), rf(vp + VERT * k + 4), rf(vp + VERT * k + 8) }; sum_vert(q, pp, rf(vp + VERT * k + 12), vp[VERT * k + 24] / 255.0f, vp[VERT * k + 27] / 255.0f); }
                if (n == 8) { q->tipz += rf(vp + VERT * 7 + 8) - rf(vp + 8); q->ntip++; }
                vp += VERT * n;
            }
            if (alive && E[0x38B] && rf(E + STATE) < 1e6f && r32(E + STATE) != 0x7FFFFFFFu) for (int k = 0; k < 3; k++) { big[0] += rf(E + STATE + 12 + 4 * k) - rf(E + STATE + 4 * k); big[1] += (&o.hi.x)[k] - (&o.lo.x)[k]; }
        }
    }
    printf("whole lives: %s\n", name);
    static const int at[5] = { 0, 2, 6, 12, 20 };
    double worst[8] = { 0 }; static const char* const what[8] = { "living arcs", "arcs made", "lit arcs", "light's strength", "vertices seen", "half width", "colour", "glow" };
    for (int z = 0; z < 5; z++) {
        const sums *a = &J[at[z]], *b = &R[at[z]];
        const double av_[8] = { a->alive, a->made, a->lit, a->la, a->nv, a->hw / fmax(a->nv, 1), a->red / fmax(a->nv, 1), a->a / fmax(a->nv, 1) }, bv[8] = { b->alive, b->made, b->lit, b->la, b->nv, b->hw / fmax(b->nv, 1), b->red / fmax(b->nv, 1), b->a / fmax(b->nv, 1) };
        printf("   frame %2d   job: %6.2f living %5.2f lit %7.3f strength %7.1f vertices, hw %.4f red %.4f glow %.4f\n            here: %6.2f        %5.2f     %7.3f          %7.1f              %.4f     %.4f      %.4f\n", at[z],
               a->alive / RUNS, a->lit / RUNS, a->la / RUNS, a->nv / RUNS, av_[5], av_[6], av_[7], b->alive / RUNS, b->lit / RUNS, b->la / RUNS, b->nv / RUNS, bv[5], bv[6], bv[7]);
        for (int k = 0; k < 8; k++) { const double base = k < 5 ? fmax(av_[k], RUNS * 0.5) : fmax(av_[k], 0.02); worst[k] = fmax(worst[k], fabs(av_[k] - bv[k]) / base); }
    }
    for (int k = 0; k < 8; k++) CHECK(worst[k] < (k < 5 ? 0.08 : 0.06), "%-18s at most %.1f%% apart", what[k], 100 * worst[k]);
    double dl = 0, dp = 0, dt = 0;
    for (int z = 0; z < 3; z++) {
        const sums *a = &J[at[z]], *b = &R[at[z]];
        for (int k = 0; k < 3; k++) { dl = fmax(dl, fabs(a->l[k] / fmax(a->lit, 1) - b->l[k] / fmax(b->lit, 1))); dp = fmax(dp, fabs(a->p[k] / fmax(a->nv, 1) - b->p[k] / fmax(b->nv, 1))); }
        dt = fmax(dt, fabs(a->tipz / fmax(a->ntip, 1) - b->tipz / fmax(b->ntip, 1)));
        printf("   frame %2d   tips above their foot: job %.4f here %.4f\n", at[z], a->tipz / fmax(a->ntip, 1), b->tipz / fmax(b->ntip, 1));
    }
    CHECK(dl < 0.03 * s->len && dp < 0.03 * s->len, "the light's place %.3f, the middle of all vertices %.3f apart (arcs %.0f long)", dl, dp, s->len);
    CHECK(dt < 0.02 * s->len, "the branches' tips rise alike (%.3f)", dt);
    CHECK(out <= 0.0, "every vertex inside the box (%.4f outside)", out);
    CHECK(!bad, "every number finite");
    CHECK(big[1] < 3.0 * big[0] || !(big[0] > 0), "the box is not much larger than the arcs");
    printf("   box edges: job %.2f, here %.2f on average\n", big[0] / (3.0 * RUNS * FR), big[1] / (3.0 * RUNS * FR));
}

/* ---- the compute pass on a device of its own ---- */
#include "pc_arcs_gpu.h"
static void on_gpu(const style* s)
{
    printf("the compute pass\n");
    if (!device()) return;
    if (!vk_arc_init()) { CHECK(0, "vk_arc_init"); return; }
    const long long priv = pass_private_memory();
    if (priv < 0) printf("  [SKIP] the driver does not tell the pass's private memory\n");
    else CHECK(priv == 0, "the pass needs no private memory (%lld bytes a thread)", priv);
    enum { NODES = 20 };
    static float rec[NODES][PC_ARC_RECROWS(PC_ARC_MAX)][4], v[PC_ARC_MAX * PC_ARC_WVERTS * 6 * 4];
    static const s8 slot[4] = { 0, 2, 1, 5 };                                  /* slots 3 and 4: an attribute the arcs do not have */
    u32 id[NODES], nw[NODES], nb[NODES], cpu0 = 0;
    for (int frame = 0; frame < 3; frame++) {                                  /* 0: not armed, the CPU's; 1: armed; 2: more than the buffers hold at first */
        s_ndraw = 0; s_fif_cur = (u32)frame & 1u;
        vk_arc_done();
        CK(pvkResetCommandBuffer(s_vk.cmd, 0));
        VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO }; CK(pvkBeginCommandBuffer(s_vk.cmd, &bi));
        vk_arc_open(s_vk.cmd);
        for (u32 q = 0; q < NODES; q++) {
            nw[q] = 1 + q * 2; nb[q] = q == 3 ? 0 : 22;
            sty_row(s, rec[q], nw[q] + nb[q], nw[q], nb[q], q + (u32)frame);
            for (u32 i = 0; i < nw[q]; i++) {
                float x[4][3]; for (int a = 0; a < 4; a++) for (int k = 0; k < 3; k++) x[a][k] = frnd(-20, 20);
                test_row(rec[q], i, x[0], x[1], x[2], x[3], s_r, PC_ARC_SEGS | 256u | (i & 7u) << 9, frnd(0.01f, 1), frnd(0.1f, 1), 0.5f, frnd(0, 1), 0);
            }
            for (u32 i = 0; i < nb[q]; i++) {
                const float z[3] = { 0, 0, 0 }; float e[3]; for (int k = 0; k < 3; k++) e[k] = frnd(-20, 20);
                test_row(rec[q], nw[q] + i, z, e, z, z, s_r, PC_ARC_BSEGS | (i & 7u) << 9 | (i % 21u) << 12 | (i % nw[q]) << 20, frnd(0.01f, 1), frnd(0.1f, 1), 0.5f, frnd(0, 1), frnd(0, 1));
            }
            id[q] = pc_arcs_publish((const float (*)[4])rec[q], PC_ARC_RECROWS(nw[q] + nb[q]));
            if (frame) { vk_eng_draw_arcs(NULL, id[q], slot, 6); if (q == 5) { const u32 j = s_arc.n_job; vk_eng_draw_arcs(NULL, id[q], slot, 6); CHECK(j == s_arc.n_job, "a second pass over the same record makes nothing again"); s_ndraw -= 2; } }
            else { vk_eng_draw_arcs(NULL, id[q], slot, 6); cpu0 += s_draw[s_ndraw - 1].v != NULL; }
        }
        CK(pvkEndCommandBuffer(s_vk.cmd));
        VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &s_vk.cmd };
        CK(pvkQueueSubmit(s_vk.q, 1, &si, VK_NULL_HANDLE)); CK(pvkQueueWaitIdle(s_vk.q));
        if (!frame) { CHECK(cpu0 == NODES && s_arc.armed, "the first frame's arcs come from the CPU (%u of %u) and arm the pass", cpu0, NODES); continue; }
        double worst = 0, sum = 0; u64 cnt = 0; u32 d = 0, gpu = 0, bad = 0;
        for (u32 q = 0; q < NODES; q++) {
            const u32 nv = pc_arcs_eval((const float (*)[4])rec[q], PC_ARC_RECROWS(nw[q] + nb[q]), (const int8_t*)slot, 6, v, PC_ARC_MAX * PC_ARC_WVERTS);
            if (s_draw[d].v) { d++; continue; }                                /* made by the CPU: no room */
            gpu++;
            const float* o = (const float*)((const u8*)s_arc.out[s_fif_cur].ptr + s_draw[d].vo);
            for (u32 i = 0; i < nv * 24u; i++) { const double e = fabs(o[i] - v[i]) / (1.0 + fabs(v[i])); if (!(e < 1e9)) bad++; else { sum += e; cnt++; if (e > worst) worst = e; } }
            if (s_draw[d].nv != nw[q] * PC_ARC_WVERTS || (nb[q] && s_draw[d + 1].nv != nb[q] * PC_ARC_BVERTS)) bad++;
            d += nb[q] ? 2 : 1;
        }
        CHECK(!bad && gpu >= (frame == 1 ? 1u : NODES), "frame %d: %u of %u records by the GPU, %u values not finite or draws of the wrong size", frame, gpu, NODES, bad);
        CHECK(sum / (double)cnt < 1e-4 && worst < 2e-2, "GPU against CPU over %llu values: mean %.2g, largest %.2g", (unsigned long long)cnt, sum / (double)cnt, worst);
    }
    vk_arc_shutdown();
}

int main(void)
{
    const style a = { { 0.3f, 0.2f, -0.1f }, 0.7f, 1.0f, 1.6f, 0.15f, 0.85f, { 0.02f, 0.05f, 0.03f }, 2.0f, 0.0f, 3,
                      { 200, 220, 255, 255, 120, 160, 255, 200, 40, 80, 255, 128, 255, 0, 0, 255 }, 10.0f };
    style b = a; b.cone = 0.3f; b.lo = 0.6f; b.hi = 2.2f; b.ncol = 0; b.span = 0.12f; b.len = 3.0f; b.in = 0.4f; b.out = 0.6f;
    printf("pc_arcs: style A\n"); against_job(&a, "against job 217, style A (gradient colours)");
    against_job(&b, "against job 217, style B (own colours, wide zigzag, texture span)");
    own_rules(&a);
    lives(&a, 0, "still ends");
    lives(&a, L_SWING | L_FADE, "swinging ends, faded by distance, light grid and depth");
    lives(&a, L_OWN, "every arc swings on its own");
    lives(&a, L_LOCAL, "ends from pairs of points, the emitter's matrix");
    lives(&a, L_PULSE, "pulses");
    on_gpu(&a);
    printf("%s: %d failed\n", s_bad ? "FAILED" : "PASSED", s_bad);
    return s_bad != 0;
}
