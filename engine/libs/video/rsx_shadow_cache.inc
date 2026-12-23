/* rsx_shadow_cache.inc -- the kept sun-shadow maps, the draw engine's half (pc/gpu, track R2b; part of
 * rsx_draw_engine.c). The game's half, and what the kinds of a pass mean: libs/game/pc_shadow.c, pc_shadow_sched.h.
 *
 * The game draws its cascades one after the other into one depth buffer and reads each right after it is drawn; a
 * reader gets a copy of the buffer (eng_zdepth_snapshot*). A command word at the start of a pass's casters says which
 * cascade this is and which kind of frame it has. Everything is decided at the pass's first read, in stream order:
 *   FULL    the copy the reader gets is kept as C (no extra work: it is made anyway)
 *   STATIC  a copy of the buffer is kept as S; the reader gets C
 *   HOLD    nothing drawn: the reader gets S itself. Casters drawn: S is laid into the buffer under them (nearest
 *           depth wins, so the order does not matter), then the copy the reader gets is kept as C.
 *   KEEP    the reader gets C; whatever is in the buffer is left alone.
 * A kept copy is the engine's to release only through here (eng_shc_pinned covers both caches).
 * g_psh_faults: a map that could not be kept or served; the game's half then draws that cascade whole. */
volatile u32 g_psh_faults[2], g_psh_served[2], g_psh_merged[2];
enum { PSM_KEEP = 0, PSM_FULL = 1, PSM_STATIC = 2, PSM_HOLD = 3 };      /* pc_shadow_sched.h's kinds, two bits of them */
#define PSM_COPIES 4u
#define PSM_MERGE  0x80000000u                                  /* depth_restore: under what is there, not over it */
typedef struct { u32 rk, w, h, tex; } psm_copy;                 /* rk: SHC_*, the way it is read */
typedef struct {
    psm_copy c[PSM_COPIES]; u32 nc;
    int c_none;                                                 /* the complete map holds nothing: no caster was drawn */
    u32 s, sw, sh;                                              /* S: an R32F copy of sw x sh */
    int s_ok;                                                   /* 0 none, 1 = in s, 2 = the city has no caster there */
} psm_maps;
static struct {
    int slot;                                                   /* the depth buffer of the open pass, -1 = none */
    u32 k, kind;
    int taken, fits, merged, new_c, failed;                     /* what this pass has done so far */
    int pre; u32 stamp;                                         /* written before the word; the write clock at it */
    psm_maps m[2];
} s_psm = { .slot = -1 };

static int psm_pinned(u32 tex)
{
    for (u32 k = 0; k < 2u; k++) {
        if (s_psm.m[k].s == tex) return 1;
        for (u32 i = 0; i < s_psm.m[k].nc; i++) if (s_psm.m[k].c[i].tex == tex) return 1;
    }
    return 0;
}
/* a copy no longer named by S or C goes; the depth table forgets it first (it would release it again) */
static void psm_let_go(u32 tex)
{
    if (!tex || psm_pinned(tex)) return;
    for (u32 i = 0; i < g.n_zdepths; i++) {
        eng_zdepth* z = &g.zdepths[i];
        if (z->snapshot == tex) { z->snapshot = 0; z->snapshot_valid = 0; }
        if (z->snapshot_rgba == tex) { z->snapshot_rgba = 0; z->snapshot_rgba_valid = 0; }
        if (z->crop_rgba == tex) { z->crop_rgba = 0; z->crop_valid = 0; }
        if (z->crop_z == tex) { z->crop_z = 0; z->crop_z_valid = 0; }
    }
    if (g.be->texture_release) pcd_be()->texture_release(g.be->user, tex);
}
static void psm_fault(void)
{
    if (s_psm.failed) return;
    s_psm.failed = 1;
    __atomic_add_fetch(&g_psh_faults[s_psm.k], 1u, __ATOMIC_RELAXED);
}
/* the pass's first new copy: last frame's complete map goes */
static void psm_new_c(psm_maps* m)
{
    if (s_psm.new_c) return;
    s_psm.new_c = 1;
    u32 old[PSM_COPIES]; const u32 n = m->nc;
    for (u32 i = 0; i < n; i++) old[i] = m->c[i].tex;
    m->nc = 0; m->c_none = 0;
    for (u32 i = 0; i < n; i++) psm_let_go(old[i]);
}
static void psm_add_c(psm_maps* m, u32 rk, u32 w, u32 h, u32 tex)
{
    psm_new_c(m);
    for (u32 i = 0; i < m->nc; i++)
        if (m->c[i].rk == rk && m->c[i].w == w && m->c[i].h == h) {
            const u32 old = m->c[i].tex;
            m->c[i].tex = tex;
            if (old != tex) psm_let_go(old);
            return;
        }
    if (m->nc < PSM_COPIES) { const psm_copy c = { rk, w, h, tex }; m->c[m->nc++] = c; }
    else psm_fault();                                           /* a fifth way to read it: never seen */
}
static inline int psm_drawn(const eng_zdepth* z) { return s_psm.pre || z->stamp != s_psm.stamp; }

/* a read of the open pass's buffer, before the engine makes a copy: the kept one, or 0 = make it */
static u32 psm_read(u32 slot, u32 rk, u32 w, u32 h)
{
    psm_maps* m = &s_psm.m[s_psm.k];
    eng_zdepth* z = &g.zdepths[slot];
    const u32 cw = w ? w : z->w, ch = h ? h : z->h;             /* w = 0: the whole buffer */
    if (s_psm.kind == PSM_FULL) { if (!z->had_write) { psm_new_c(m); m->c_none = 1; } return 0; }
    if (s_psm.kind == PSM_STATIC || s_psm.kind == PSM_KEEP) {
        if (s_psm.kind == PSM_STATIC && !s_psm.taken) {
            s_psm.taken = 1;
            const u32 old = m->s;
            m->s = 0; m->s_ok = 0;
            if (!psm_drawn(z)) m->s_ok = 2;
            else if (g.be->depth_snapshot && (m->s = pcd_be()->depth_snapshot(g.be->user, z->handle, cw, ch)) != 0) { m->s_ok = 1; m->sw = cw; m->sh = ch; }
            else psm_fault();
            psm_let_go(old);                                    /* it stays when C is that very copy */
        }
        for (u32 i = 0; i < m->nc; i++)
            if (m->c[i].rk == rk && m->c[i].w == w && m->c[i].h == h) {
                __atomic_add_fetch(&g_psh_served[s_psm.k], 1u, __ATOMIC_RELAXED);
                return m->c[i].tex;
            }
        if (m->c_none) { z->had_write = 0; return 0; }          /* as a pass without casters reads */
        psm_fault();
        return 0;
    }
    if (s_psm.merged || !m->s_ok) return 0;                     /* (no S: told at the word) */
    if (m->s_ok == 2) {
        if (!psm_drawn(z)) { psm_new_c(m); m->c_none = 1; z->had_write = 0; }
        return 0;
    }
    if (!s_psm.fits && (m->sw != cw || m->sh != ch)) { psm_fault(); return 0; }     /* the maps' scale was changed */
    s_psm.fits = 1;
    if (!psm_drawn(z) && (rk == SHC_FULL || rk == SHC_CROPZ) && m->sw == cw && m->sh == ch) {
        psm_add_c(m, rk, w, h, m->s);
        __atomic_add_fetch(&g_psh_served[s_psm.k], 1u, __ATOMIC_RELAXED);
        return m->s;
    }
    if (!g.be->depth_restore || pcd_be()->depth_restore(g.be->user, z->handle, m->s | PSM_MERGE) != 0) { psm_fault(); return 0; }
    s_psm.merged = 1;
    z->had_write = 1; z->cleared = 1; z->stamp = ++s_surf_clock;
    z->snapshot_valid = 0; z->crop_z_valid = 0; z->snapshot_rgba_valid = 0; z->crop_valid = 0;
    __atomic_add_fetch(&g_psh_merged[s_psm.k], 1u, __ATOMIC_RELAXED);
    return 0;
}
/* the engine made a copy of the open pass's buffer */
static void psm_made(u32 rk, u32 w, u32 h, u32 tex)
{
    if (s_psm.kind == PSM_STATIC || s_psm.kind == PSM_KEEP || s_psm.failed) return;
    psm_add_c(&s_psm.m[s_psm.k], rk, w, h, tex);
}
/* the next depth clear of the buffer (or the buffer replaced): the pass is over */
static void psm_end(void)
{
    psm_maps* m = &s_psm.m[s_psm.k];
    if (s_psm.kind == PSM_KEEP) { s_psm.slot = -1; return; }     /* nothing was to be made, read or not */
    if (!psm_drawn(&g.zdepths[s_psm.slot])) {                   /* no caster: a reader may not even have asked */
        if (s_psm.kind == PSM_STATIC && !s_psm.taken) { const u32 old = m->s; s_psm.taken = 1; m->s = 0; m->s_ok = 2; psm_let_go(old); }
        else if ((s_psm.kind == PSM_FULL || (s_psm.kind == PSM_HOLD && m->s_ok == 2)) && !s_psm.new_c) { psm_new_c(m); m->c_none = 1; }
    }
    /* nobody read it: what the next frames count on was never made */
    if ((s_psm.kind == PSM_STATIC && !s_psm.taken) || (s_psm.kind != PSM_STATIC && !s_psm.new_c)) psm_fault();
    s_psm.slot = -1;
}
/* the word (cellGcmSys.c, in stream order): bit 2 the cascade (middle, far), bits 0-1 the kind */
void rsx_draw_engine_pcshadow_marker(u32 code)
{
    if (!g.ready) return;
    if (s_psm.slot >= 0) psm_end();
    rsx_dsp_surface sf;
    rsx_dsp_get_surface(&g.rsx, &sf);
    s_psm.k = code >> 2 & 1u; s_psm.kind = code & 3u;
    s_psm.taken = s_psm.fits = s_psm.merged = s_psm.new_c = s_psm.failed = 0;
    for (u32 i = 0; i < g.n_zdepths; i++)
        if (g.zdepths[i].handle && g.zdepths[i].location == sf.zeta_location && g.zdepths[i].offset == sf.zeta_offset) { s_psm.slot = (int)i; break; }
    if (s_psm.slot < 0) { psm_fault(); return; }
    const psm_maps* m = &s_psm.m[s_psm.k];
    eng_zdepth* z = &g.zdepths[s_psm.slot];
    if (s_psm.kind == PSM_HOLD && !m->s_ok) psm_fault();
    s_psm.pre = z->had_write;
    /* there is something to read here, also when this frame draws nothing into it */
    if ((s_psm.kind == PSM_HOLD && m->s_ok == 1) || ((s_psm.kind == PSM_STATIC || s_psm.kind == PSM_KEEP) && m->nc)) { z->had_write = 1; z->stamp = ++s_surf_clock; }
    s_psm.stamp = z->stamp;
}
