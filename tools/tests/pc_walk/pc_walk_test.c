/* The unit test of the PC scene walk (engine/libs/game/pc_walk_core.h). Runs in about a second, needs no game.
 *
 *   sh tools/tests/pc_walk/run.sh [<folder with .blk files of job 210> [<... of job 208>]]
 *
 * 1. Made-up objects: nested boxes, near / far pairs, group bits, facing planes; add, remove, compact; the city taking
 *    draws over and giving them back; NaN and infinity in every input; damaged streams; the batches.
 * 2. Recorded frames (jobrec_extract.py; game data, stays on this PC): the same inputs through job 210's / 208's own code
 *    and through this one. With the view's border planes alone both must pass the same draws; with the occluders the job's
 *    draws must all be in ours, and what we pass on top is counted. */
#include "../../../engine/libs/spurs/native_jobs/job210.c"
#include "../../../engine/libs/game/pc_walk_sync.h"
#include <stdio.h>

/* what job210.c takes from the engine */
volatile uint32_t g_caps_cull_room[2], g_caps_cull_drop[2], g_caps_q210[2], g_wws_cull_room[2], g_wws_lod_shadow_div;
int g_spu_edge_vp_on;
wws_owned_view_fn volatile g_wws_cull_owned_view;
wws_owned_fn volatile g_wws_cull_owned;

static int s_bad;
#define CHECK(x, ...) do { if (!(x)) { s_bad++; printf("  WRONG line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---- recorded memory ---- */
typedef struct { uint32_t ea, n; const uint8_t* p; } blk;
static blk* s_blk; static uint32_t s_nblk; static uint8_t* s_file;
static const uint8_t* find(uint32_t ea, uint32_t n)
{
    for (uint32_t i = 0; i < s_nblk; i++) if (ea >= s_blk[i].ea && (uint64_t)ea + n <= (uint64_t)s_blk[i].ea + s_blk[i].n) return s_blk[i].p + (ea - s_blk[i].ea);
    return NULL;
}
static const uint8_t* rd(void* u, uint32_t ea, uint32_t n) { (void)u; return find(ea, n); }
/* a stream the recorded job did not visit: the reference reads "nothing here" (opcode 20 all through) */
static const uint8_t* nj_rd(wws_njob* nj, uint32_t ea, uint32_t n)
{
    static uint8_t none[0x4000];
    (void)nj;
    const uint8_t* p = find(ea, n);
    if (!p && !none[0]) memset(none, 20, sizeof none);
    return p ? p : none;
}
static int load(const char* path)
{
    FILE* f = fopen(path, "rb"); if (!f) return 0;
    fseek(f, 0, SEEK_END); const long z = ftell(f); fseek(f, 0, SEEK_SET);
    free(s_file); free(s_blk);
    s_file = (uint8_t*)malloc((size_t)z); if (fread(s_file, 1, (size_t)z, f) != (size_t)z) { fclose(f); return 0; }
    fclose(f);
    memcpy(&s_nblk, s_file, 4); s_blk = (blk*)calloc(s_nblk, sizeof *s_blk);
    size_t o = 4;
    for (uint32_t i = 0; i < s_nblk; i++) { memcpy(&s_blk[i].ea, s_file + o, 4); memcpy(&s_blk[i].n, s_file + o + 4, 4); s_blk[i].p = s_file + o + 8; o += 8 + s_blk[i].n; }
    return 1;
}

typedef struct { uint32_t e, h, b; } trip;
static int cmp3(const void* a, const void* b) { return memcmp(a, b, sizeof(trip)); }
static uint32_t job_items(J* j, trip* t)
{
    uint32_t n = 0;
    for (uint32_t k = 0; k < j->out.nbatch; k++) {
        const cull_batch* b = &j->out.batch[k]; uint32_t from = 0;
        for (uint32_t q = 0; q < 248; q++) { const uint32_t to = R16(b->hdr + 0x10 + 2 * q); for (; from < to; from++) { t[n].e = R32(b->list + 8 * from); t[n].h = R32(b->list + 8 * from + 4); t[n].b = q; n++; } }
    }
    qsort(t, n, sizeof *t, cmp3);
    return n;
}
static J* walk_with(const uint8_t* hdr, const uint8_t* root, uint32_t rootlen, uint32_t rootsz, const uint8_t* bsp, uint32_t nb)
{
    static J* j; static wws_njob nj;
    if (!j) { j = (J*)calloc(1, sizeof *j); j->q = (QE*)malloc(sizeof(QE) * QMAX); j->qcap = QMAX; }
    memset(&nj, 0, sizeof nj); nj.read = nj_rd;
    j->nj = &nj; j->fallback = 0; j->qn = 0; cull_out_reset(&j->out);
    j->hdr = hdr; j->cam = LQ(hdr); j->bdiv = 1.f;
    const F4 k = LQ(hdr + 0x70);
    j->hscale = FLANE(k, 0); j->V.cam = j->cam; j->V.hscale = j->hscale; j->V.minsize2 = FLANE(k, 1); j->V.ratio = FLANE(k, 2); j->V.cliph = FLANE(k, 3);
    j->V.clip = hdr[0x81] != 0; j->V.bsp.p = bsp; j->V.bsp.nbytes = nb; j->V.bsp.n = nb / 32; cull_bsp_prepare(&j->V.bsp);
    memset(j->out.hdr0, 0, 16);
    const unsigned c = cull_float_enter(); walk(j, root, rootlen, root + rootsz); cull_float_leave(c);
    return j;
}
static void view_of(const uint8_t* cam, const uint8_t* mask, const uint8_t* radii, const uint8_t* k, uint32_t flags, int clip, const uint8_t* bsp, uint32_t nb, pw_view* v)
{
    memset(v, 0, sizeof *v);
    for (int i = 0; i < 3; i++) v->cam[i] = pw_rf(cam + 4 * i);
    pw_view_groups(v, mask);
    for (int i = 0; i < 7; i++) v->radius2[i] = pw_square(pw_rf(radii + 4 * i));
    v->hscale = pw_rf(k); v->minsize2 = pw_rf(k + 4); v->ratio = pw_rf(k + 8); v->clipz = pw_rf(k + 12); v->clip = clip; v->facing = flags >> 5 & 1;
    for (uint32_t i = 0; i < nb / 32 && i < PW_MAX_PLANES; i++) {
        const uint8_t* n = bsp + 32 * i;
        if (R32(n + 16)) break;
        for (int q = 0; q < 4; q++) v->plane[v->planes][q] = pw_rf(n + 4 * q);
        v->planes++;
        if (R32(n + 20) != 1) break;
    }
}
static uint32_t border_tree(const pw_view* v, uint8_t* t)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < v->planes || i < 5; i++, n++) {
        for (int q = 0; q < 4; q++) { uint32_t w = 0; if (i < v->planes) memcpy(&w, &v->plane[i][q], 4); else if (q == 3) w = 0xF149F2CAu; P32(t + 32 * i + 4 * q, w); }
        P32(t + 32 * i + 16, 0); P32(t + 32 * i + 20, i + 1 < v->planes || i + 1 < 5 ? 1 : 0); P32(t + 32 * i + 24, 0); P32(t + 32 * i + 28, 0);
    }
    return 32 * n;
}

static trip *s_a, *s_b;
static uint32_t ours(const pw_out* o, trip* t) { for (uint32_t i = 0; i < o->n; i++) { t[i].e = o->entry[i]; t[i].h = o->inst[i]; t[i].b = o->bucket[i]; } qsort(t, o->n, sizeof *t, cmp3); return o->n; }
static void diff(const trip* a, uint32_t na, const trip* b, uint32_t nb, uint32_t* only_a, uint32_t* only_b)
{
    uint32_t i = 0, k = 0; *only_a = *only_b = 0;
    while (i < na || k < nb) { const int c = i == na ? 1 : k == nb ? -1 : cmp3(&a[i], &b[k]); if (c < 0) { ++*only_a; i++; } else if (c > 0) { ++*only_b; k++; } else { i++; k++; } }
}
static double now(void) { struct timespec t; timespec_get(&t, TIME_UTC); return (double)t.tv_sec * 1e6 + (double)t.tv_nsec * 1e-3; }

typedef struct { uint32_t files, items_job, items_ours, lost, extra, border_only_job, border_only_ours, tested, missing, open, open_declined; double us, us_read; } sum;

static void recorded(const char* path, sum* S)
{
    if (!load(path)) { CHECK(0, "cannot read %s", path); return; }
    const uint8_t *hdr = s_blk[0].p, *bsp = s_blk[1].p, *root = s_blk[2].p;
    const uint32_t rootlen = R32(hdr + 0x34);
    J* j = walk_with(hdr, root, rootlen, s_blk[2].n, bsp, s_blk[1].n);
    if (j->fallback) { printf("  %s: the job itself declines (%X), left out\n", path, j->fallback); return; }
    const uint32_t nj = job_items(j, s_a);

    pw_list L; memset(&L, 0, sizeof L);
    pw_view v; view_of(hdr, hdr + 0x10, hdr + 0x54, hdr + 0x70, R32(hdr + 0x38), hdr[0x81], bsp, s_blk[1].n, &v);
    uint32_t at = s_blk[2].ea, len = rootlen, miss = 0;
    const double t0 = now();
    for (int g = 0; at && len && g < 256; g++) {
        const uint8_t* p = find(at, len); if (!p) { CHECK(g, "no root"); break; }
        uint32_t next = 0, nlen = 0, o = 0;
        if (p[0] == 18) { next = R32(p + 4); nlen = (uint32_t)p[1] * p[3] + 8; o = 8; }
        for (; o + 72 <= len; o += 72) { pw_reader why; const int e = pw_object_add(&L, p + o, at + o, rd, NULL, NULL, 0, 0, 1, &why); miss += why.missing; CHECK(!e, "%s: object at %X refused (%d, ea %X op %u)", path, at + o, e, why.bad_ea, why.bad_op); }
        at = next; len = nlen;
    }
    const double t1 = now();
    pw_out out; memset(&out, 0, sizeof out); pw_counts c = { 0, 0, 0 };
    CHECK(pw_cull(&L, &v, &out, &c), "memory");
    out.n = 0; c.tested = c.passed = c.items = 0;
    const double t2 = now();
    pw_cull(&L, &v, &out, &c);
    const double t3 = now();
    const uint32_t no = ours(&out, s_b);
    uint32_t lost, extra; diff(s_a, nj, s_b, no, &lost, &extra);
    CHECK(!lost, "%s: %u of the job's %u draws are not in ours (%u)", path, lost, nj, no);
    uint8_t tree[32 * 20]; const uint32_t tb = border_tree(&v, tree);
    j = walk_with(hdr, root, rootlen, s_blk[2].n, tree, tb);
    const uint32_t nb = job_items(j, s_a);
    uint32_t oa, ob; diff(s_a, nb, s_b, no, &oa, &ob);
    CHECK(!oa, "%s: border planes only: %u draws lost", path, oa);
    /* nothing hidden: every condition of every object the recording holds */
    pw_view w = v; w.planes = 0; w.minsize2 = 0.f; w.ratio = 0.f; w.clip = 0;
    static uint8_t h2[0x90]; memcpy(h2, hdr, 0x90); h2[0x81] = 0; memset(h2 + 0x74, 0, 8);
    out.n = 0; pw_counts c2 = { 0, 0, 0 }; pw_cull(&L, &w, &out, &c2);
    j = walk_with(h2, root, rootlen, s_blk[2].n, tree, 0);
    if (!j->fallback) {
        const uint32_t ja = job_items(j, s_a), oo = ours(&out, s_b); uint32_t la, lb; diff(s_a, ja, s_b, oo, &la, &lb);
        CHECK(!la && !lb, "%s: with nothing hidden: %u lost, %u too many of %u", path, la, lb, ja); S->open += ja;
    } else S->open_declined++;
    S->files++; S->items_job += nj; S->items_ours += no; S->lost += lost; S->extra += extra; S->border_only_job += oa; S->border_only_ours += ob; S->tested += c.tested; S->missing += miss;
    S->us += t3 - t2; S->us_read += t1 - t0;
    printf("  %-34s flags %2X planes %2u: objects %3u clusters %4u | job %4u, ours %4u (+%u, border only +%u, lost %u) | %.1f us, read %.0f us, %u streams not recorded\n",
           strrchr(path, '/') ? strrchr(path, '/') + 1 : path, R32(hdr + 0x38), v.planes, L.objs, L.visits, nj, no, extra, ob, lost + oa, t3 - t2, t1 - t0, miss);
    free(out.entry); free(out.inst); free(out.bucket); pw_list_free(&L);
}

#include "pc_walk_made_up.h"

int main(int argc, char** argv)
{
    s_a = (trip*)malloc(sizeof(trip) * 200000); s_b = (trip*)malloc(sizeof(trip) * 200000);
    made_up();
    sum S; memset(&S, 0, sizeof S);
    for (int i = 1; i < argc; i++) recorded(argv[i], &S);
    if (S.files) printf("recorded: %u views, %u boxes tested, job %u draws, ours %u (+%u; beside a job that knows only the view's border +%u), lost %u, %.1f us a view, %.0f us to read a cell's objects\n"
                        "the same views with nothing hidden: %u draws, the same in both (%u declined by the job itself)\n",
                        S.files, S.tested, S.items_job, S.items_ours, S.extra, S.border_only_ours, S.lost, S.us / S.files, S.us_read / S.files, S.open, S.open_declined);
    printf("%s\n", s_bad ? "FAILED" : "all right");
    return s_bad != 0;
}
