/* test_rsx_shadow_cache.c -- the draw engine's half of the kept shadow maps (rsx_shadow_cache.inc) against a backend
 * made of numbers: a depth buffer and a texture hold {the frame its city was drawn in, the frame its moving casters
 * were drawn in}. Frames as the game makes them (near, middle, far into one buffer, each read after it is drawn, by one
 * or two readers), the kinds from the real schedule. Checks what every reader gets, that nothing is released twice or
 * used after its release, and that nothing piles up. Exit 0 = all held. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../game/pc_shadow_sched.h"

typedef uint8_t u8; typedef uint32_t u32; typedef uint64_t u64;
static int s_bad;
#define CHECK(c, ...) do { if (!(c)) { if (s_bad++ < 20) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)

/* ---- the parts of the draw engine the file names ---- */
typedef struct { u32 location, offset, handle, w, h; int cleared, had_write; u32 stamp, kq;
                 u32 snapshot; int snapshot_valid; u32 snapshot_rgba; int snapshot_rgba_valid;
                 u32 crop_rgba, crop_w, crop_h; int crop_valid; u32 crop_z, crop_z_w, crop_z_h; int crop_z_valid; } eng_zdepth;
typedef struct { u32 (*depth_snapshot)(void*, u32, u32, u32); int (*depth_restore)(void*, u32, u32); void (*texture_release)(void*, u32); void* user; } backend;
typedef struct { u32 zeta_location, zeta_offset; } rsx_dsp_surface;
static struct { int ready; u32 n_zdepths; eng_zdepth zdepths[4]; const backend* be; int rsx; } g;
static void rsx_dsp_get_surface(const int* r, rsx_dsp_surface* s) { (void)r; s->zeta_location = 0; s->zeta_offset = 0x0F2F0000u; }
static u32 s_surf_clock;
enum { SHC_FULL, SHC_RGBA, SHC_CROPZ, SHC_CROPRGBA };
#define pcd_be() (g.be)   /* (pc_draws) nothing is collected here */
#include "../rsx_shadow_cache.inc"

/* ---- the backend ---- */
typedef struct { int city, movers; } content;
enum { TEX = 4096 };
static struct { int alive; u32 w, h; content c; } T[TEX];
static content Z;                                   /* the one depth buffer */
static int s_alive, s_peak, s_no_merge;
static u32 tex_new(u32 w, u32 h, content c)
{
    for (u32 i = 1; i < TEX; i++) if (!T[i].alive) { T[i].alive = 1; T[i].w = w; T[i].h = h; T[i].c = c; if (++s_alive > s_peak) s_peak = s_alive; return i; }
    CHECK(0, "textures pile up"); exit(1);
}
static u32 be_snapshot(void* u, u32 d, u32 w, u32 h) { (void)u; (void)d; return tex_new(w, h, Z); }
static void be_release(void* u, u32 t) { (void)u; CHECK(t < TEX && T[t].alive, "texture %u released twice", t); if (T[t].alive) { T[t].alive = 0; s_alive--; } }
static int be_restore(void* u, u32 d, u32 t)
{
    (void)u; (void)d;
    CHECK(t & PSM_MERGE, "laid over, not under");
    t &= ~PSM_MERGE;
    CHECK(T[t].alive, "texture %u used after its release", t);
    if (s_no_merge) return -1;
    if (!Z.city) Z.city = T[t].c.city;
    if (!Z.movers) Z.movers = T[t].c.movers;
    return 0;
}
static const backend kBe = { be_snapshot, be_restore, be_release, NULL };

/* ---- the engine's own steps around it, as rsx_draw_engine.c has them ---- */
static int pinned(u32 t) { return t && psm_pinned(t); }
static void clear_z(void)
{
    eng_zdepth* z = &g.zdepths[0];
    Z.city = Z.movers = 0;
    if (s_psm.slot == 0) psm_end();
    z->cleared = 1; z->had_write = 0; z->snapshot_valid = z->crop_z_valid = z->snapshot_rgba_valid = z->crop_valid = 0;
}
static void draw_z(int city, int movers)
{
    eng_zdepth* z = &g.zdepths[0];
    if (city) Z.city = city;
    if (movers) Z.movers = movers;
    z->had_write = 1; z->stamp = ++s_surf_clock; z->snapshot_valid = z->crop_z_valid = z->snapshot_rgba_valid = z->crop_valid = 0;
}
static u32 read_cropz(u32 w, u32 h)
{
    eng_zdepth* z = &g.zdepths[0];
    if (s_psm.slot == 0) { const u32 t = psm_read(0, SHC_CROPZ, w, h); if (t) return t; }
    if (!z->had_write) return 0;
    if (z->crop_z_valid && z->crop_z && z->crop_z_w == w && z->crop_z_h == h) return z->crop_z;
    const u32 t = be_snapshot(NULL, z->handle, w, h);
    if (z->crop_z && z->crop_z != t && !pinned(z->crop_z)) be_release(NULL, z->crop_z);
    z->crop_z = t; z->crop_z_w = w; z->crop_z_h = h; z->crop_z_valid = 1;
    if (s_psm.slot == 0) psm_made(SHC_CROPZ, w, h, t);
    return t;
}
static u32 read_croprgba(u32 w, u32 h)
{
    eng_zdepth* z = &g.zdepths[0];
    if (!z->had_write) return 0;                    /* the texture lookup asks this first for a colour format */
    if (s_psm.slot == 0) { const u32 t = psm_read(0, SHC_CROPRGBA, w, h); if (t) return t; }
    if (!z->had_write) return 0;
    if (z->crop_valid && z->crop_rgba && z->crop_w == w && z->crop_h == h) return z->crop_rgba;
    const u32 t = be_snapshot(NULL, z->handle, w, h);
    if (z->crop_rgba && z->crop_rgba != t && !pinned(z->crop_rgba)) be_release(NULL, z->crop_rgba);
    z->crop_rgba = t; z->crop_w = w; z->crop_h = h; z->crop_valid = 1;
    if (s_psm.slot == 0) psm_made(SHC_CROPRGBA, w, h, t);
    return t;
}

/* one run: readers 1 = depth, 2 = colour, 3 = both; movers / city: one frame in how many has none (0 = never) */
static void run(const char* name, int readers, int no_movers, int no_city, int rescale, int late_draw, int broken_merge)
{
    memset(&g, 0, sizeof g); memset(T, 0, sizeof T); memset(&s_psm, 0, sizeof s_psm); s_psm.slot = -1; s_alive = s_peak = 0;
    memset((void*)g_psh_faults, 0, sizeof g_psh_faults);
    memset((void*)g_psh_served, 0, sizeof g_psh_served); memset((void*)g_psh_merged, 0, sizeof g_psh_merged);
    g.ready = 1; g.n_zdepths = 1; g.be = &kBe; g.zdepths[0].offset = 0x0F2F0000u; g.zdepths[0].handle = 9; g.zdepths[0].w = 8192; g.zdepths[0].h = 8192;
    s_no_merge = broken_merge;
    psh_map st[2]; memset(st, 0, sizeof st);
    u32 seen[2] = { 0, 0 }; int hold_off[2] = { 0, 0 };
    int s_city[2] = { 0, 0 }, c_city[2] = { 0, 0 }, c_mov[2] = { 0, 0 }, wrong = 0, kinds[PSH_KINDS] = { 0 };
    double x = 0;
    srand(1);
    enum { N = 4000 };
    for (int f = 1; f <= N; f++) {
        x += rand() % 100 == 0 ? 5.0 : 0.002 * (rand() % 10);      /* now and then a cut */
        const u32 side = rescale && f / 500 % 2 ? 2048 : 1024;
        clear_z(); draw_z(f, f); if (readers & 1) read_cropz(side, side); if (readers & 2) read_croprgba(side, side);      /* near */
        int budget = 1;
        for (int k = 0; k < 2; k++) {
            psh_in in; int why;
            memset(&in, 0, sizeof in);
            in.m[0] = in.m[5] = in.m[10] = in.m[15] = 1; in.m[12] = -floor(x * 512) / 512;
            for (int a = 0; a < 3; a++) { in.lo[a] = a < 2 ? -0.6 : 0.2; in.hi[a] = a < 2 ? 0.6 : 0.8; }
            in.lo[0] += x + in.m[12]; in.hi[0] += x + in.m[12];
            in.age_max = k ? 16 : 8; in.edge = 0.01; in.other = st[1 - k].pend; in.city = (u32)(f / 211);
            in.far_map = k; in.reach = 0.05; in.rest = k && f % 3; in.gone = f % 89 == 0; in.gap = k ? 12 : 4;
            if (g_psh_faults[k] != seen[k]) { seen[k] = g_psh_faults[k]; psh_forget(&st[k], 1); hold_off[k] = 2; }
            if (hold_off[k] > 0) { hold_off[k]--; in.age_max = 1; }
            const int kind = psh_decide(&st[k], &in, &budget, &why);
            const int city = !(no_city && f / 40 % no_city == 0), mov = !(no_movers && f % no_movers == 0);
            kinds[kind]++;
            clear_z();
            const int shapes = kind != PSH_KEEP && city && f % 3 == 0;
            if (shapes) draw_z(f, 0);                                           /* the occluders' shapes come before the word */
            const u32 f0 = g_psh_faults[k];
            if (kind != PSH_GAME) rsx_draw_engine_pcshadow_marker((u32)k << 2 | ((u32)kind & 3u));
            if (kind != PSH_HOLD && kind != PSH_KEEP && city) draw_z(f, 0);
            if (kind != PSH_STATIC && kind != PSH_KEEP && mov) draw_z(0, f);
            if (kind == PSH_KEEP && f % 50 == 1) draw_z(0, f);                  /* a caster that got through all the same */
            /* what the readers should see */
            int ec, em;
            if (kind == PSH_STATIC) { ec = c_city[k]; em = c_mov[k]; s_city[k] = city ? f : 0; }
            else if (kind == PSH_KEEP) { ec = c_city[k]; em = c_mov[k]; }
            else if (kind == PSH_HOLD) { ec = shapes ? f : s_city[k]; em = mov ? f : 0; c_city[k] = ec; c_mov[k] = em; }
            else { ec = city ? f : 0; em = mov ? f : 0; c_city[k] = ec; c_mov[k] = em; }
            for (int r = 0; r < 4; r++) {
                if (!(r & 1 ? readers & 2 : readers & 1)) continue;
                const u32 t = r & 1 ? read_croprgba(side, side) : read_cropz(side, side);
                const content c = t ? T[t].c : (content){ 0, 0 };
                if (t) CHECK(T[t].alive, "%s frame %d: read after its release", name, f);
                if (g_psh_faults[k] != f0) { wrong++; break; }                  /* told to the game's half: one frame */
                CHECK(c.city == ec && c.movers == em, "%s frame %d map %d kind %d reader %d: city %d (%d) movers %d (%d)", name, f, k, kind, r, c.city, ec, c.movers, em);
                if (late_draw && r == 1 && kind == PSH_HOLD && f % 7 == 0) { draw_z(0, f); em = c_mov[k] = f; }    /* a caster after a read */
            }
        }
        CHECK(s_alive <= 14, "%s frame %d: %d textures alive", name, f, s_alive);
    }
    clear_z();
    if (!rescale && !broken_merge) CHECK(!(g_psh_faults[0] + g_psh_faults[1]), "%s: %u + %u faults", name, g_psh_faults[0], g_psh_faults[1]);
    printf("%-22s whole %4d city %4d movers %4d kept %4d game %4d | served as kept %5u, laid under %5u, faults %3u (%d frames) | textures at most %d\n", name, kinds[PSH_FULL], kinds[PSH_STATIC],
           kinds[PSH_HOLD], kinds[PSH_KEEP], kinds[PSH_GAME], g_psh_served[0] + g_psh_served[1], g_psh_merged[0] + g_psh_merged[1], g_psh_faults[0] + g_psh_faults[1], wrong, s_peak);
}
int main(void)
{
    run("depth reader", 1, 3, 0, 0, 0, 0);
    run("colour reader", 2, 3, 0, 0, 0, 0);
    run("both readers", 3, 3, 0, 0, 0, 0);
    run("never a mover", 1, 1, 0, 0, 0, 0);
    run("empty city at times", 1, 3, 4, 0, 0, 0);
    run("empty city, colour", 2, 2, 4, 0, 0, 0);
    run("a caster after a read", 1, 2, 0, 0, 1, 0);
    run("the maps' scale moves", 1, 3, 0, 1, 0, 0);
    run("no merge pass", 1, 3, 0, 0, 0, 1);
    printf(s_bad ? "%d FAILED\n" : "all held\n", s_bad);
    return s_bad != 0;
}
