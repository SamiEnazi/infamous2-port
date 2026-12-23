/*
 * (pc_draws) The engine-free part of PS3_PC_DRAWS (pc_draws.c): which draws are free to move, the segments, the sort.
 * The order rule is checked against a small software depth/stencil/colour target: a random list of draws is drawn in
 * its own order and in the sorted one, and every pixel must come out the same.
 *     python -I test_pc_draws_win.py
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../pc_draws.h"

static int s_pass, s_fail;
static void ok(const char* what, int c) { if (c) s_pass++; else { s_fail++; printf("[FAIL] %s\n", what); } }
static u32 s_rng = 1;
static u32 rnd(u32 n) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 17; s_rng ^= s_rng << 5; return s_rng % n; }

static rsx_be_render_state opaque(void)
{
    rsx_be_render_state r; memset(&r, 0, sizeof r);
    r.depth_test = 1; r.depth_write = 1; r.depth_func = 0x0203; r.color_mask = 0xF;
    r.s_func = r.bs_func = 0x0207; r.s_func_mask = 0xFF; r.s_write_mask = 0xFF;
    r.s_fail = r.s_zfail = r.s_zpass = r.bs_fail = r.bs_zfail = r.bs_zpass = 0x1E00;
    return r;
}

/* one draw on a row of pixels: covers [x0, x1) at depth z (unique per draw and pixel) with a colour */
typedef struct { rsx_be_render_state rs; int bias; u32 ref, x0, x1, z, col; } drw;
#define NPX 32
typedef struct { u32 z[NPX], c[NPX], s[NPX]; } tgt;
static int zcmp(u32 f, u32 a, u32 b) { return f == 0x201 ? a < b : f == 0x203 ? a <= b : f == 0x204 ? a > b : f == 0x206 ? a >= b : f == 0x202 ? a == b : 1; }
static u32 sop(u32 op, u32 v, u32 ref) { return op == 0x1E01 ? ref : op == 0x1E02 ? (v + 1u) & 0xFFu : v; }
static void draw(tgt* t, const drw* d, u32 at)
{
    for (u32 x = d->x0; x < d->x1; x++) {
        const u32 z = d->z * 64u + (x * 7u + at) % 64u;   /* a slope: two draws cross */
        const rsx_be_render_state* r = &d->rs;
        if (r->stencil_enable) {
            const u32 v = t->s[x];
            const int sp = r->s_func == 0x207 || (r->s_func == 0x202 && (v & r->s_func_mask) == (d->ref & r->s_func_mask));
            const int zp = !r->depth_test || zcmp(r->depth_func, z, t->z[x]);
            const u32 op = !sp ? r->s_fail : !zp ? r->s_zfail : r->s_zpass;
            t->s[x] = (v & ~r->s_write_mask) | (sop(op, v, d->ref) & r->s_write_mask);
            if (!sp) continue;
        }
        if (r->depth_test && !zcmp(r->depth_func, z, t->z[x])) continue;
        if (r->depth_write) t->z[x] = z;
        if (r->color_mask) t->c[x] = r->blend_enable ? t->c[x] / 2u + d->col / 2u : d->col;
    }
}

static void order_classes(void)
{
    rsx_be_render_state r = opaque();
    const u32 c0 = pcd_free_class(&r, 0);
    ok("opaque is free", c0 != 0);
    ok("a polygon offset in a colour pass keeps its place", !pcd_free_class(&r, 1));
    r.blend_enable = 1; ok("blending keeps its place", !pcd_free_class(&r, 0));
    r = opaque(); r.blend_mrt = 2; ok("a blended second target keeps its place", !pcd_free_class(&r, 0));
    r = opaque(); r.depth_write = 0; ok("no depth write keeps its place", !pcd_free_class(&r, 0));
    r = opaque(); r.depth_test = 0; ok("no depth test keeps its place", !pcd_free_class(&r, 0));
    r = opaque(); r.depth_func = 0x0202; ok("depth EQUAL keeps its place", !pcd_free_class(&r, 0));
    r = opaque(); r.depth_func = 0x0207; ok("depth ALWAYS keeps its place", !pcd_free_class(&r, 0));
    r = opaque(); r.depth_bounds = 1; ok("depth bounds keep their place", !pcd_free_class(&r, 0));
    r = opaque(); r.depth_func = 0x0206; ok("another depth function is another class", pcd_free_class(&r, 0) && pcd_free_class(&r, 0) != c0);
    r = opaque(); r.color_mask = 7; ok("another colour mask is another class", pcd_free_class(&r, 0) && pcd_free_class(&r, 0) != c0);
    r = opaque(); r.color_mask = 0; const u32 sh = pcd_free_class(&r, 0);
    ok("a shadow draw is free with a polygon offset", sh && pcd_free_class(&r, 1) == sh);
    r = opaque(); r.stencil_enable = 1; const u32 st = pcd_free_class(&r, 0);
    ok("a stencil that is only read is free, in its own class", st && st != c0);
    r.s_zpass = 0x1E01; const u32 sr = pcd_free_class(&r, 0);
    ok("the nearest surface's stencil value is free", sr && sr != st);
    r.s_write_mask = 0x80; ok("another stencil write mask is another class", pcd_free_class(&r, 0) && pcd_free_class(&r, 0) != sr);
    r.s_func = 0x0202; ok("a stencil written after a test keeps its place", !pcd_free_class(&r, 0));
    r.s_func = 0x0207; r.s_zpass = 0x1E02; ok("a counting stencil keeps its place", !pcd_free_class(&r, 0));
    r.s_zpass = 0x1E01; r.s_zfail = 0x1E01; ok("a stencil written where the depth test fails keeps its place", !pcd_free_class(&r, 0));
    r.s_zfail = 0x1E00; r.stencil_two_sided = 1; ok("... and one whose back side differs", !pcd_free_class(&r, 0));
}

static void segments(void)
{
    pcd_seg s; pcd_seg_reset(&s);
    ok("seg 1", pcd_seg_next(&s, 5) == 0); ok("seg 2", pcd_seg_next(&s, 5) == 0);
    ok("a kept draw opens a segment", pcd_seg_next(&s, 0) == 1); ok("the next kept one its own", pcd_seg_next(&s, 0) == 2);
    ok("free draws after it another", pcd_seg_next(&s, 5) == 3); ok("they share it", pcd_seg_next(&s, 5) == 3);
    ok("a class change another", pcd_seg_next(&s, 7) == 4);
    pcd_seg_reset(&s); ok("a kept first draw", pcd_seg_next(&s, 0) == 0); ok("a free second", pcd_seg_next(&s, 9) == 1);
}

static void sorting(void)
{
    static pcd_ref a[PCD_MAX], b[PCD_MAX], tmp[PCD_MAX];
    int good = 1;
    for (int it = 0; it < 400; it++) {
        const u32 n = it < 60 ? (u32)it : 1u + rnd(it < 390 ? 600u : PCD_MAX);
        const u32 spread = 1u + rnd(40);
        for (u32 i = 0; i < n; i++) { a[i].key = pcd_key(rnd(spread), rnd(spread), rnd(PCD_MAX), rnd(3), rnd(spread) * 100u); if (it & 1) a[i].key &= ~0xFFFFFull; a[i].idx = i; a[i].pad = 0; }
        memcpy(b, a, sizeof *a * n);
        pcd_sort(a, tmp, n);
        u8* seen = (u8*)calloc(n + 1u, 1);
        for (u32 i = 0; i < n; i++) {
            if (a[i].idx >= n || seen[a[i].idx] || a[i].key != b[a[i].idx].key) { good = 0; break; }
            seen[a[i].idx] = 1;
            if (i && (a[i - 1].key > a[i].key || (a[i - 1].key == a[i].key && a[i - 1].idx > a[i].idx))) { good = 0; break; }
        }
        free(seen);
    }
    ok("the sort is a stable permutation", good);
    ok("key fields do not overlap", pcd_key(1, 0, 0, 0, 0) > pcd_key(0, 4095, 4095, 4095, 4095) && pcd_key(0, 1, 0, 0, 0) > pcd_key(0, 0, 4095, 4095, 4095) &&
       pcd_key(0, 0, 1, 0, 0) > pcd_key(0, 0, 0, 4095, 4095) && pcd_key(0, 0, 0, 1, 0) > pcd_key(0, 0, 0, 0, 4095));
}

/* random passes: the picture in the game's order and in the sorted order */
static void pictures(void)
{
    int bad = 0; u32 moved = 0, segs = 0, draws = 0;
    for (int it = 0; it < 20000 && !bad; it++) {
        static drw d[48]; static pcd_ref r[48], tmp[48];
        const u32 n = 2u + rnd(46);
        const int greater = rnd(4) == 0, depth_only = rnd(3) == 0;
        pcd_seg sg; pcd_seg_reset(&sg);
        for (u32 i = 0; i < n; i++) {
            drw* q = &d[i];
            q->rs = opaque(); q->bias = 0;
            q->rs.depth_func = greater ? 0x0204 : 0x0201;       /* strict: equal depths (one surface drawn twice) aside */
            if (depth_only) q->rs.color_mask = 0;
            q->ref = rnd(4); q->x0 = rnd(NPX - 1); q->x1 = q->x0 + 1u + rnd(NPX - q->x0 - 1u + 1u); if (q->x1 > NPX) q->x1 = NPX;
            q->z = rnd(4096); q->col = 1000u + i;
            switch (rnd(14)) {
            case 0: q->rs.blend_enable = 1; break;
            case 1: q->rs.depth_write = 0; break;
            case 2: q->rs.stencil_enable = 1; q->rs.s_zpass = 0x1E01; break;
            case 3: q->rs.stencil_enable = 1; q->rs.s_zpass = 0x1E01; break;
            case 4: q->rs.stencil_enable = 1; q->rs.s_func = 0x0202; q->rs.s_func_mask = 3; break;
            case 5: q->rs.stencil_enable = 1; q->rs.s_zpass = 0x1E02; break;
            case 6: q->rs.depth_func = 0x0202; break;
            default: break;
            }
            const u32 cls = pcd_free_class(&q->rs, q->bias);
            r[i].key = pcd_key(pcd_seg_next(&sg, cls), rnd(3), rnd(6), 0, rnd(5)); r[i].idx = i;
        }
        tgt t1, t2;
        for (u32 x = 0; x < NPX; x++) { t1.z[x] = greater ? 0u : ~0u; t1.c[x] = 0; t1.s[x] = 0; }
        t2 = t1;
        for (u32 i = 0; i < n; i++) draw(&t1, &d[i], i * 13u);
        pcd_sort(r, tmp, n);
        for (u32 i = 0; i < n; i++) { draw(&t2, &d[r[i].idx], r[i].idx * 13u); if (r[i].idx != i) moved++; }
        segs += sg.seg + 1u; draws += n;
        /* two different surfaces at exactly one depth in one pixel: the winner is the first drawn (a tie the game's own
         * order decides); such lists are skipped */
        int tie = 0;
        for (u32 x = 0; x < NPX && !tie; x++) for (u32 i = 0; i < n && !tie; i++) for (u32 j = i + 1; j < n; j++)
            if (x >= d[i].x0 && x < d[i].x1 && x >= d[j].x0 && x < d[j].x1 &&
                d[i].z * 64u + (x * 7u + i * 13u) % 64u == d[j].z * 64u + (x * 7u + j * 13u) % 64u) { tie = 1; break; }
        if (!tie && memcmp(&t1, &t2, sizeof t1)) { bad = it + 1; }
    }
    printf("  %u draws in %u segments, %u of them moved\n", draws, segs, moved);
    ok("the picture (depth, colour, stencil) is the same in the sorted order", !bad);
    ok("draws did move", moved > draws / 4u);
}

int main(void)
{
    order_classes(); segments(); sorting(); pictures();
    printf("%d passed, %d failed\n", s_pass, s_fail);
    return s_fail ? 1 : 0;
}
