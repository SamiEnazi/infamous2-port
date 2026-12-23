/* The kept shadow maps' filter inside the cull jobs (engine/libs/game/pc_shadow_filter.h in job210.c / job208.c), on
 * recorded jobs of a run (tools/tests/pc_walk/jobrec_extract.py; game data, stays on this PC). No game, about a second.
 *
 *   sh tools/tests/pc_shadow/run.sh <.blk files of job 210 or of job 208>
 *
 * Each job is run as the game's runner runs it: without the filter; as a frame that makes the kept map, with every
 * seventh of its objects said to move; as the frame after, which must draw those and nothing else; for another view,
 * for another frame's number, and in verify mode, which must leave it as it was. */
#if defined(TEST_208)
#include "../../../engine/libs/spurs/native_jobs/job208.c"
#define RUN run208
#define H_VIEW 0x1C
psf_view g_psf[2]; volatile uint32_t g_psh_cull[3][2];      /* job210.c's */
#else
#include "../../../engine/libs/spurs/native_jobs/job210.c"
#define RUN run210
#define H_VIEW 0x3C
#endif
#include <stdio.h>

/* what the jobs take from the engine */
volatile uint32_t g_caps_cull_room[2], g_caps_cull_drop[2], g_caps_q210[2], g_wws_cull_room[2], g_wws_lod_shadow_div;
int g_spu_edge_vp_on;
wws_owned_view_fn volatile g_wws_cull_owned_view;
wws_owned_fn volatile g_wws_cull_owned;

static int s_bad;
#define CHECK(x, ...) do { if (!(x)) { if (s_bad++ < 20) { printf("  WRONG line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)

typedef struct { uint32_t ea, n; const uint8_t* p; } blk;
static blk* s_blk; static uint32_t s_nblk; static uint8_t* s_file;
static uint8_t s_list[32]; enum { LIST_EA = 0x7F000000u };
static const uint8_t* rd(wws_njob* nj, uint32_t ea, uint32_t n)
{
    static uint8_t none[0x4000];
    (void)nj;
    if (!none[0]) memset(none, 20, sizeof none);            /* a stream the recorded job did not visit: nothing in it */
    if (ea == LIST_EA) return s_list;
    for (uint32_t i = 0; i < s_nblk; i++) if (ea >= s_blk[i].ea && (uint64_t)ea + n <= (uint64_t)s_blk[i].ea + s_blk[i].n) return s_blk[i].p + (ea - s_blk[i].ea);
    return n <= sizeof none ? none : NULL;
}
static void put(wws_njob* nj, uint32_t ea, const uint8_t* p, uint32_t n, const uint8_t* dc) { (void)nj; (void)ea; (void)p; (void)n; (void)dc; }
static uint32_t add(wws_njob* nj, uint32_t ea, uint32_t v) { (void)nj; (void)ea; (void)v; return 0x100u; }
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
typedef struct { uint32_t entry, inst; } item;
enum { MOST = 65536 };
static int cmp(const void* a, const void* b) { return memcmp(a, b, sizeof(item)); }
/* the whole job; its draws, sorted; -1 = it gave up */
static int go(item* t, int capture)
{
    static wws_njob nj;
    memset(&nj, 0, sizeof nj);
    nj.read = rd; nj.put = put; nj.atomic_add = add; nj.capture = capture;
    nj.buf[1].used = 1; nj.buf[1].list = 1; nj.buf[1].ea = LIST_EA; nj.buf[1].size = 24; nj.buf[1].pages = 64;
    nj.buf[2].used = nj.buf[3].used = 1; nj.buf[2].pages = nj.buf[3].pages = 200;
    if (!RUN(&nj)) return -1;
    int n = 0;
    for (uint32_t k = 0; k < t_j->out.nbatch; k++) for (uint32_t i = 0; i < t_j->out.batch[k].n && n < MOST; i++, n++) {
        t[n].entry = R32(t_j->out.batch[k].list + 8 * i); t[n].inst = R32(t_j->out.batch[k].list + 8 * i + 4);
    }
    qsort(t, (size_t)n, sizeof *t, cmp);
    return n;
}
static item A[MOST], B[MOST];
static int same(int a, int b) { return a == b && !memcmp(A, B, sizeof(item) * (size_t)(a > 0 ? a : 0)); }
static int moves(const item* t) { return (t->inst >> 4) % 7u == 0; }

int main(int argc, char** argv)
{
    long jobs = 0, gave_up = 0, items = 0, moving = 0;
    for (int a = 1; a < argc; a++) {
        if (!load(argv[a]) || s_nblk < 3) { CHECK(0, "cannot read %s", argv[a]); continue; }
        for (int i = 0; i < 3; i++) { P32(s_list + 8 * i, s_blk[i].n); P32(s_list + 8 * i + 4, s_blk[i].ea); }
        const uint32_t view = R32(s_blk[0].p + H_VIEW), id = R32(s_blk[0].p + H_VIEW + 4);
        psf_view* f = &g_psf[a & 1];
        psf_disarm(&g_psf[0]); psf_disarm(&g_psf[1]);
        const int all = go(A, 0);
        jobs++;
        if (all < 0) {
            gave_up++;
            psf_arm(f, view, id, PSF_NOTE);
            CHECK(go(B, 0) == -1 && f->unfiltered == 1, "%s: a job that gives up is not told", argv[a]);
            continue;
        }
        items += all;
        int still = 0;
        psf_moving_none(f);
        for (int i = 0; i < all; i++) if (moves(&A[i])) CHECK(psf_moving_add(f, A[i].inst), "no room"); else still++;
        moving += all - still;
        psf_new_map(f); psf_arm(f, view, id, PSF_NOTE);                             /* the map is made */
        int n = go(B, 0);
        CHECK(n == still && f->sum.drawn == (uint32_t)still && f->sum.moving == (uint32_t)(all - still) && f->jobs == 1 && f->done == 1 && !f->unfiltered && !f->lost, "%s: made: %d of %d, %d still", argv[a], n, all, still);
        for (int i = 0; i < n; i++) CHECK(!moves(&B[i]), "%s: a moving object in the kept map", argv[a]);
        psf_arm(f, view, id, PSF_LEAVE);                                            /* the frame after */
        n = go(B, 0);
        CHECK(n == all - still && f->sum.kept == (uint32_t)still && !f->sum.extra, "%s: after: %d, %d expected", argv[a], n, all - still);
        for (int i = 0; i < n; i++) CHECK(moves(&B[i]), "%s: a still object drawn again", argv[a]);
        psf_new_map(f); psf_arm(f, view, id, PSF_LEAVE);                            /* a map that holds nothing */
        n = go(B, 0); CHECK(same(all, n) && f->sum.extra == (uint32_t)still, "%s: with an empty map: %d of %d", argv[a], n, all);
        psf_arm(f, view + 0x100u, id, PSF_NOTE);                                    /* not this one's */
        n = go(B, 0); CHECK(same(all, n) && !f->jobs && !f->unfiltered, "%s: another view: %d of %d", argv[a], n, all);
        psf_arm(f, view, id + 1u, PSF_NOTE);
        n = go(B, 0); CHECK(same(all, n) && f->unfiltered == 1, "%s: another frame: %d of %d", argv[a], n, all);
        psf_arm(f, view, id, PSF_NOTE);
        n = go(B, 1); CHECK(same(all, n) && f->unfiltered == 1, "%s: verify mode: %d of %d", argv[a], n, all);
    }
    printf("%ld jobs (%ld give up), %ld draws, %ld of them of objects said to move, %s\n", jobs, gave_up, items, moving, s_bad ? "WRONG" : "all held");
    return s_bad != 0;
}
