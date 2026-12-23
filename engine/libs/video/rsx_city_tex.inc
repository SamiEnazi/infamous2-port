/* rsx_city_tex.inc -- the static city and the draw engine's texture cache (PS3_PC_CITY; included by rsx_draw_engine.c).
 *
 * What a material is on the GPU (pipeline, textures, fragment constants) is not worked out a second time: the old path
 * draws an object of it, and the backend takes over what is bound (city_learn). The list builder names the material right in
 * front of that draw (ps3_pcr.h PCR_OP_CITY); it counts only once the draw has really gone to the backend.
 *
 * From then on nobody binds the material's textures here any more, but the entries of this cache are still what follows the
 * game's memory: the sweep looks at each entry a city material draws with every ENG_CITY_TEX_FRAMES frames, the way a bind
 * does. So an entry never gets old enough to be dropped, and one whose picture changed is made again: the backend hears of
 * it (texture_release / city_stale), the city forgets the material's textures, the old path draws it, and it is learned
 * again. */
#include "pc_city.h"

u32 g_eng_city_due;                 /* the material + 1 | pass << 31 of the draw being made (rsx_pcr_lists.c), 0 = none */

static __attribute__((noinline)) void eng_city_drew(void)
{
    const u32 v = g_eng_city_due;
    g_eng_city_due = 0;
    if (g.be->city_learn) g.be->city_learn(g.be->user, (v & 0x7FFFFFFFu) - 1u, v >> 31);
}
#define ENG_CITY_DREW() do { if (__builtin_expect(g_eng_city_due != 0u, 0)) eng_city_drew(); } while (0)

#define ENG_CITY_TEX_FRAMES 120u    /* a whole round; under ENG_TEX_STALE */
#define ENG_CITY_TEX_MAX    32u     /* entries looked at as a bind does, a frame: the round is longer when there are more */

/* once a present, between frames: nothing is bound from these entries now */
static void eng_city_tex_sweep(void)
{
    static u32 at;
    if (!g.be || !g.be->city_holds || !g.n_textures || !pc_city_on()) return;
    u32 left = g.n_textures / ENG_CITY_TEX_FRAMES + 1u, done = 0;
    if (left > g.n_textures) left = g.n_textures;
    for (; left && done < ENG_CITY_TEX_MAX; left--) {
        if (at >= g.n_textures) at = 0;
        const eng_texture e = g.textures[at++];         /* (a copy: the look may move entries) */
        if (!e.handle || !g.be->city_holds(g.be->user, e.handle)) continue;
        done++;
        eng_texture_slot(e.location, e.offset, e.format, e.width, e.height, e.levels, e.pitch, (int)e.cubemap, e.remap, e.depth);
    }
}

/* Materials the worker read from their files (pc_city.h, AHEAD): this cache makes or finds their textures, as a bind would, and
 * the backend takes them over. So long a frame at most, begun once a frame: what a loaded part of the city needs is spread over
 * the next frames, whether it is looked at or not. */
unsigned long long ilp_now_us(void);
#define ENG_CITY_AHEAD_US  250u
#define ENG_CITY_AHEAD_MAX 32u
static void eng_city_ahead(void)
{
    if (!g.be || !g.be->city_ahead || !pc_city_on() || pc_city_keep() < 2) return;
    const u64 t0 = ilp_now_us();
    const struct pc_city_ahead* a;
    for (u32 n = 0; n < ENG_CITY_AHEAD_MAX && (a = pc_city_ahead_next()) != NULL; n++) {
        u32 tex[RSX_BE_MAX_TEXTURES] = { 0 }; rsx_be_sampler_desc samp[RSX_BE_MAX_TEXTURES];
        memset(samp, 0, sizeof samp);
        int ok = 1;
        for (u32 u = 0; u < RSX_BE_MAX_TEXTURES && ok; u++) {
            if (!(a->mask >> u & 1u)) continue;
            const u32* d = a->d[u];
            const u32 loc = (d[1] & 3u) == 2u ? RSX_LOCATION_MAIN : RSX_LOCATION_LOCAL, cube = (d[1] >> 2) & 1u, fmt = (d[1] >> 8) & 0xFFu;
            const u32 vol = ((d[1] >> 4) & 0xFu) == 3u && !cube, w = d[6] >> 16, h = d[6] & 0xFFFFu;
            /* only what is a plain texture for sure: what the frame itself draws is learned from a draw */
            ok = a->unit[u] && (d[3] >> 31) && w && h && w <= ENG_MAX_TEX_DIM && h <= ENG_MAX_TEX_DIM && !eng_surface_maybe(loc, d[0]);
            if (!ok) break;
            eng_decode_sampler(d[5], d[2], d[3], &samp[u]);
            samp[u].border = eng_border_class(fmt, d[7]);
            tex[u] = eng_texture_slot(loc, d[0], fmt, w, h, d[1] >> 16, d[8] & 0xFFFFFu, (int)cube, d[4] & 0x1FFFFu, vol && d[8] >> 20 ? d[8] >> 20 : 1u);
            ok = tex[u] != 0;
        }
        g.be->city_ahead(g.be->user, a, tex, samp);     /* (one without a texture is only counted) */
        pc_city_ahead_done();
        if (ilp_now_us() - t0 >= ENG_CITY_AHEAD_US) break;
    }
}
