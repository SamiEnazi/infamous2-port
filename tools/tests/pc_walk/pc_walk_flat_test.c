/* The flat lists' half of pc_walk_test.c: job 208's own code beside pw_flat_* on recorded frames (jobrec_extract.py),
 * and a made-up list that changes under the reader. */
#include "../../../engine/libs/spurs/native_jobs/job208.c"
#include "../../../engine/libs/game/pc_walk_core.h"
#include <stdio.h>
volatile uint32_t g_caps_cull_room[2], g_caps_cull_drop[2], g_caps_q210[2], g_wws_cull_room[2], g_wws_lod_shadow_div;
int g_spu_edge_vp_on;
psf_view g_psf[2];                      /* (job210.c has it: no shadow map is a kept one here) */
wws_owned_view_fn volatile g_wws_cull_owned_view;
wws_owned_fn volatile g_wws_cull_owned;
volatile uint32_t g_psh_cull[3][2];      /* job210.c: the kept shadow maps' own smallest sizes (pc_shadow.c); none here */
static int s_bad;
#define CHECK(x, ...) do { if (!(x)) { s_bad++; printf("  WRONG line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
typedef struct { uint32_t ea, n; uint8_t* p; } blk;
static blk* s_blk; static uint32_t s_nblk; static uint8_t* s_file;
static const uint8_t* find(uint32_t ea, uint32_t n) { for (uint32_t i = 0; i < s_nblk; i++) if (ea >= s_blk[i].ea && (uint64_t)ea + n <= (uint64_t)s_blk[i].ea + s_blk[i].n) return s_blk[i].p + (ea - s_blk[i].ea); return NULL; }
static const uint8_t* rd(void* u, uint32_t ea, uint32_t n) { (void)u; return find(ea, n); }
static const uint8_t* nj_rd(wws_njob* nj, uint32_t ea, uint32_t n) { (void)nj; return find(ea, n); }
static int load(const char* path)
{
    FILE* f = fopen(path, "rb"); if (!f) return 0;
    fseek(f, 0, SEEK_END); const long z = ftell(f); fseek(f, 0, SEEK_SET);
    free(s_file); free(s_blk); s_file = (uint8_t*)malloc((size_t)z); const size_t got = fread(s_file, 1, (size_t)z, f); fclose(f); if (got != (size_t)z) return 0;
    memcpy(&s_nblk, s_file, 4); s_blk = (blk*)calloc(s_nblk, sizeof *s_blk);
    size_t o = 4; for (uint32_t i = 0; i < s_nblk; i++) { memcpy(&s_blk[i].ea, s_file + o, 4); memcpy(&s_blk[i].n, s_file + o + 4, 4); s_blk[i].p = s_file + o + 8; o += 8 + s_blk[i].n; }
    return 1;
}
typedef struct { uint32_t e, h, b; } trip;
static int cmp3(const void* a, const void* b) { return memcmp(a, b, sizeof(trip)); }
static uint32_t s_own; static int own(uint32_t e, uint32_t p) { (void)p; return s_own && (e >> 4 & 3) != 3; }

/* one prop that is drawn from a blend of its last two places (pc_blend.h): culled round both, both read anew */
static void wr32(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }
static void wrf(uint8_t* p, float f) { uint32_t v; memcpy(&v, &f, 4); wr32(p, v); }
static void place(uint8_t* m, float x) { memset(m, 0, 64); for (int i = 0; i < 4; i++) wrf(m + 20 * i, 1.f); wrf(m + 48, x); }
static void two_places(void)
{
    static uint8_t list[28], inst[0x20], mat[64], drawn[64], lev[8], geo[8 + 28 + 16];
    static blk b[6] = { { 0x1000, 28, list }, { 0x2000, 0x20, inst }, { 0x3000, 64, mat }, { 0x4000, 64, drawn }, { 0x5000, 8, lev }, { 0x6000, sizeof geo, geo } };
    blk* const was = s_blk; const uint32_t nwas = s_nblk; s_blk = b; s_nblk = 6;
    memset(list, 0, 28); wr32(list + 4, 0x2000); wr32(list + 8, 0x3000); wr32(list + 12, 0x7000); wr32(list + 16, 0x6000); wr32(list + 20, 0x5000); list[25] = 1; list[27] = sizeof geo;
    memset(geo, 0, sizeof geo); wr32(geo, 1); wr32(geo + 4, 1);
    for (int k = 0; k < 3; k++) { wrf(geo + 8 + 4 * k, -1.f); wrf(geo + 20 + 4 * k, 1.f); }
    geo[8 + 28 + 9] = 1;                                                            /* the one item: always shown, bucket 0 */
    pw_flat F; memset(&F, 0, sizeof F); pw_out o; memset(&o, 0, sizeof o); pw_counts cnt = { 0, 0, 0 };
    s_own = 0;
    for (int c = 0; c < 5; c++) {       /* where it is drawn: its own matrix, 100 to the right, 100 to the left, NaN, nowhere readable */
        static const float at[5] = { 0.f, 100.f, -100.f, 0.f, 0.f };
        place(mat, 0.f); place(drawn, at[c]); if (c == 3) wrf(drawn + 48, NAN);
        wr32(inst + 0x1C, c == 0 ? 0x3000 : c == 4 ? 0x9000 : 0x4000);
        const int e = pw_flat_read(&F, list, 1, 0, rd, NULL, own, 0); CHECK(!e && F.boxes == 1, "place %d: refused (%d)", c, e);
        CHECK(pw_flat_same(&F, list, 1, rd, NULL), "place %d: not the same as itself", c);
        CHECK(F.ent[0].two == (c == 1 || c == 2), "place %d: two = %d", c, F.ent[0].two);
        for (int side = 0; side < 3; side++) {      /* views that see only the left, the middle, the right */
            pw_view v; memset(&v, 0, sizeof v); v.hscale = 1.f; v.planes = 2;
            const float mid = side * 100.f - 100.f; v.plane[0][0] = 1.f; v.plane[0][3] = mid - 5.f; v.plane[1][0] = -1.f; v.plane[1][3] = -mid - 5.f;
            o.n = 0; pw_flat_cull(&F, &v, rd, NULL, &o, &cnt);
            const int want = side == 1 || (c == 1 && side == 2) || (c == 2 && side == 0);
            CHECK((o.n == 1) == want, "place %d, view %d: %u draws", c, side, o.n);
        }
        if (c == 1) { place(drawn, 101.f); CHECK(!pw_flat_same(&F, list, 1, rd, NULL), "the drawn place moved: not seen"); }
        if (c == 2) { wr32(inst + 0x1C, 0x3000); CHECK(!pw_flat_same(&F, list, 1, rd, NULL), "the blend ended: not seen"); }
        if (c == 0) { place(drawn, 7.f); wr32(inst + 0x1C, 0x4000); CHECK(!pw_flat_same(&F, list, 1, rd, NULL), "a blend began: not seen"); }
    }
    pw_flat_free(&F); free(o.entry); free(o.inst); free(o.bucket);
    s_blk = was; s_nblk = nwas;
    printf("a prop drawn between two places: %s\n", s_bad ? "FAILED" : "all right");
}

int main(int argc, char** argv)
{
    two_places();
    static trip a[65536], b[65536]; uint32_t files = 0, nj_all = 0, no_all = 0, more = 0, dec = 0;
    for (int f = 1; f < argc; f++) for (int open = 0; open < 2; open++) {        /* open: the same view with no border and no buildings */
        if (!load(argv[f])) { CHECK(0, "cannot read %s", argv[f]); continue; }
        const uint8_t *H = s_blk[0].p, *bsp = s_blk[1].p, *ents = s_blk[2].p;
        const uint32_t n = R32(H + 0x14), mode = R32(H + 0x24);
        static J j; static wws_njob nj; memset(&nj, 0, sizeof nj); nj.read = nj_rd; j.nj = &nj; j.fallback = 0; cull_out_reset(&j.out);
        const F4 h30 = LQ(H + 0x30), h40 = LQ(H + 0x40);
        j.V.cam = LQ(H); j.V.minsize2 = FLANE(h30, 2); j.V.ratio = FLANE(h30, 3); j.V.hscale = FLANE(h40, 0); j.V.cliph = FLANE(h40, 1); j.V.clip = H[0x48] != 0;
        j.V.bsp.p = bsp; j.V.bsp.nbytes = s_blk[1].n; j.V.bsp.n = open ? 0 : s_blk[1].n / 32; cull_bsp_prepare(&j.V.bsp); memset(j.out.hdr0, 0, 16);
        const unsigned c = cull_float_enter(); walk(&j, H, ents, n); cull_float_leave(c);
        if (j.fallback) { dec++; continue; }
        uint32_t na = 0;
        for (uint32_t k = 0; k < j.out.nbatch; k++) { uint32_t from = 0; const cull_batch* t = &j.out.batch[k]; for (uint32_t q = 0; q < 248; q++) { const uint32_t to = R16(t->hdr + 0x10 + 2 * q); for (; from < to; from++) { a[na].e = R32(t->list + 8 * from); a[na].h = R32(t->list + 8 * from + 4); a[na++].b = q; } } }
        qsort(a, na, sizeof *a, cmp3);
        pw_view v; memset(&v, 0, sizeof v);
        for (int i = 0; i < 3; i++) v.cam[i] = pw_rf(H + 4 * i);
        v.minsize2 = pw_rf(H + 0x38); v.ratio = pw_rf(H + 0x3C); v.hscale = pw_rf(H + 0x40); v.clipz = pw_rf(H + 0x44); v.clip = H[0x48] != 0;
        for (uint32_t i = 0; !open && i < s_blk[1].n / 32 && i < PW_MAX_PLANES; i++) { const uint8_t* p = bsp + 32 * i; if (R32(p + 16)) break; for (int q = 0; q < 4; q++) v.plane[v.planes][q] = pw_rf(p + 4 * q); v.planes++; if (R32(p + 20) != 1) break; }
        pw_flat F; memset(&F, 0, sizeof F); pw_out o; memset(&o, 0, sizeof o); pw_counts cnt = { 0, 0, 0 };
        s_own = 0; const int e = pw_flat_read(&F, ents, n, mode, rd, NULL, own, 0); CHECK(!e, "%s refused (%d)", argv[f], e);
        CHECK(pw_flat_same(&F, ents, n, rd, NULL), "%s: not the same as itself", argv[f]);
        CHECK(pw_flat_cull(&F, &v, rd, NULL, &o, &cnt), "memory");
        for (uint32_t i = 0; i < o.n; i++) { b[i].e = o.entry[i]; b[i].h = o.inst[i]; b[i].b = o.bucket[i]; } qsort(b, o.n, sizeof *b, cmp3);
        uint32_t i = 0, k = 0, lost = 0; while (i < na || k < o.n) { const int q = i == na ? 1 : k == o.n ? -1 : cmp3(&a[i], &b[k]); if (q < 0) { lost++; i++; } else if (q > 0) { more++; k++; } else { i++; k++; } }
        CHECK(!lost, "%s: %u of %u draws lost", argv[f], lost, na);
        const uint32_t all = o.n; s_own = 1; pw_flat_owners(&F, own, 0); o.n = 0; pw_flat_cull(&F, &v, rd, NULL, &o, &cnt);
        uint32_t want = 0; for (uint32_t q = 0; q < all; q++) want += (b[q].e >> 4 & 3) == 3; CHECK(o.n == want, "the city's draws left out: %u, not %u", o.n, want);
        const uint8_t keep = F.ent[0].mat[3]; uint8_t* m = (uint8_t*)find(R32(ents + 8), 64); if (m) { m[3] ^= 1; CHECK(!pw_flat_same(&F, ents, n, rd, NULL), "a moved entry not seen"); m[3] = keep; }
        files++; nj_all += na; no_all += all; pw_flat_free(&F); free(o.entry); free(o.inst); free(o.bucket);
    }
    printf("flat lists: %u views (each recorded one twice: as it was, and with nothing hidden), job %u draws, ours %u (+%u), %u declined by the job itself\n%s\n", files, nj_all, no_all, more, dec, s_bad ? "FAILED" : "all right");
    return s_bad != 0;
}
