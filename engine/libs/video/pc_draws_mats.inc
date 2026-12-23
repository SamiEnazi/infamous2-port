/*
 * (pc_draws, 2026-12-22) PS3_PC_DRAWS_MATS (default 1; 0 = every material bound again to be checked, once a frame and
 * after every clear, as before; 2 = both, compared): textures are owned, as meshes are. Included by rsx_pcr_native.inc
 * before np_mat_recheck.
 *
 * BEFORE a material drawn in another frame (or before a clear, a present, any texture made meanwhile) was proven good by
 * binding its units again: sixteen units decoded, samplers, a search for a target at each address, the texture's pages
 * asked one by one. NOW a cached texture whose pages are write-protected reports a write to them through the ring the
 * meshes use (npo_drain, at every list's start), and carries a number (eng_texture.ver) that is new whenever its picture is
 * another. A material whose units were all plain guest textures at its last full check stays good while each of them is
 * the same number, owned, and no target or depth buffer came to its address (looked at only when those tables moved).
 * Not covered (the full check, as before): a unit that reads a target, a depth buffer or a GPU pass's output, a texture on
 * pages that are written all the time (rsx_wtrack leaves those unprotected).
 */
static int s_mats = -1;
static u64 s_mats_st[6];   /* good by ownership, checked in full, textures owned, -, over the frame's budget; compared: different */
static int np_mats_on(void)
{
    if (__builtin_expect(s_mats < 0, 0)) {
        const char* e = getenv("PS3_PC_DRAWS_MATS"); s_mats = (e && *e) ? atoi(e) : 1;
        fprintf(stderr, "[draws] textures owned: a material is checked when one of them is written, not every frame (PS3_PC_DRAWS_MATS): %s\n",
                s_mats > 1 ? "on, and compared with the full check" : s_mats > 0 ? "on" : "off");
    }
    return s_mats > 0 && s_np_own > 0;
}
/* Own texture i: its upload is what its armed pages hold (wt_ok), and from here on they report a write. */
#define NPO_TEX 0x80000000u
static void npo_own_tex(u32 i)
{
    eng_texture* e = &g.textures[i];
    if (!e->wt_ok || !e->handle || !e->span || e->own == s_own_gen) return;
    static u32 frame, left;                 /* a new area's textures over a few frames: 32 MB of pages a frame */
    if (frame != g.frames) { frame = g.frames; left = 8192u; }
    if (!left) { s_mats_st[4]++; return; }
    const u8* p = eng_guest_ptr(NULL, e->location, e->offset, e->span);
    const uintptr_t a = (uintptr_t)p, base = g_rsx_wt_base;
    if (!p || a < base) return;
    const uintptr_t P0 = (a - base) >> 12, P1 = (a - base + e->span - 1u) >> 12;
    if (P1 >= NPO_PAGES || s_npo_n + (u32)(P1 - P0 + 1u) > NPO_NODES) return;   /* (full: a mesh's turn starts the map again) */
    for (u32 P = (u32)P0; P <= (u32)P1; P++) {
        if (s_npo_hgen[P] != s_own_gen) { s_npo_hgen[P] = s_own_gen; s_npo_head[P] = 0; }
        npo_node* nd = &s_npo[s_npo_n++];
        nd->mesh = NPO_TEX | i; nd->key = e->ver; nd->next = s_npo_head[P]; s_npo_head[P] = s_npo_n;
        __atomic_store_n(&g_rsx_wt_owned[P], 1, __ATOMIC_SEQ_CST);
    }
    const u32 np = (u32)(P1 - P0 + 1u);
    left = left > np ? left - np : 0u;
    u64 st = 0;                             /* a write between the check and the marks above: not owned, asked again next time */
    if (!rsx_wt_query(p, e->span, &st) || st != e->wt_stamp) return;
    e->own = s_own_gen; s_mats_st[2]++;
}
/* what a unit at this address would read instead of guest memory (sink_bind_textures' order of lookups) */
static int np_unit_gpu(const eng_texture* e, int tables)
{
    if (e->location == RSX_LOCATION_MAIN) { if (s_gl.on > 0 && (e->offset == s_gl.diff_off || e->offset == s_gl.spec_off)) return 1; }
    else if (s_gs.on > 0 && e->offset == s_gs.off) return 1;
    if (!tables) return 0;
    for (u32 i = 0; i < g.n_zdepths; i++) if (g.zdepths[i].location == e->location && g.zdepths[i].offset == e->offset) return 1;
    return eng_surface_maybe(e->location, e->offset);
}
/* Right after a full check, or the draw m was captured from: may ownership answer for it from now on? The handles are
 * compared: units bound for another draw (one whose binds the delta engine kept) cannot pass for m's. */
static void np_mat_own(np_mat* m)
{
    m->town = 0;
    if (!np_mats_on() || !s_bt_plain || m->zsn.n || m->pipe_fixed || !m->vp || !m->fp) return;
    for (u32 q = m->tex_mask; q; q &= q - 1u) {
        const u32 u = (u32)__builtin_ctz(q), i = s_bt_tix[u];
        if (i >= g.n_textures || g.textures[i].handle != m->textures[u]) return;
        const eng_texture* e = &g.textures[i];
        if (e->location == RSX_LOCATION_MAIN && (e->format & RSX_TEX_FMT_BASE_MASK) == RSX_TEX_FMT_X32_FLOAT) return;   /* (the SSAO's half depth) */
        m->tix[u] = i; m->tver[u] = e->ver;
    }
    for (u32 q = m->tex_mask; q; q &= q - 1u) npo_own_tex(m->tix[__builtin_ctz(q)]);
    m->town = 1;
}
/* 1 = as good as after a full check, and stamped so; 0 = check it. */
static int np_mat_owned(np_mat* m)
{
    if (!m->town || !s_np_fps || !np_mats_on() || m->icon_gen != s_icon_gen) return 0;
    { int kn[DL_KNOBS]; dl_knobs(kn); if (memcmp(kn, m->kn, sizeof kn)) return 0; }
    const int tables = m->surf_gen != s_surf_gen || m->zgen != s_dl_zgen;
    for (u32 q = m->tex_mask; q; q &= q - 1u) {
        const u32 u = (u32)__builtin_ctz(q);
        const eng_texture* e = &g.textures[m->tix[u]];
        if (m->tix[u] >= g.n_textures || e->ver != m->tver[u] || e->own != s_own_gen || e->handle != m->textures[u] || e->icon_atlas || np_unit_gpu(e, tables)) return 0;
    }
    if (m->vp_gen != g.rsx.vp_gen) {
        const eng_vp_memo* vp = eng_vp_current();
        if (!vp || vp->hash != m->vp_hash || vp->instrs != m->vp_instrs || vp->start != m->vp_start) return 0;
        m->vp = vp;
    }
    /* the program too, before anything is stamped: another one may read other units, and then these are not bound now */
    if (!np_fp_take(m)) return 0;
    for (u32 q = m->tex_mask; q; q &= q - 1u) {   /* used and good this frame, as a bind leaves them */
        eng_texture* e = &g.textures[m->tix[__builtin_ctz(q)]];
        if (e->ws_frame != g.frames) { e->ws_frame = g.frames; s_tex_ws++; }
        e->last_hash_frame = g.frames; e->last_use_serial = ++g.texture_use_serial;
    }
    m->frame = g.frames; m->ev = s_dl_ev; m->surf_gen = s_surf_gen; m->zgen = s_dl_zgen; m->tex_tgen = s_tex_tgen;
    m->vp_gen = g.rsx.vp_gen;
    s_mats_st[0]++;
    return 1;
}
static void np_mats_report(double f)
{
    if (s_mats <= 0) return;
    static u64 p[6];
    fprintf(stderr, "[draws] materials of another frame or before a clear: good by ownership %.0f a frame, checked in full %.0f; textures owned %.1f,"
                    " dropped by a write %.1f, left for the next frame %.1f\n", (double)(s_mats_st[0] - p[0]) / f, (double)(s_mats_st[1] - p[1]) / f,
            (double)(s_mats_st[2] - p[2]) / f, (double)(s_npo_st[6] - p[3]) / f, (double)(s_mats_st[4] - p[4]) / f);
    if (s_mats > 1) fprintf(stderr, "[draws] CHECK: owned materials checked in full too, different: %llu\n", (unsigned long long)s_mats_st[5]);
    memcpy(p, s_mats_st, sizeof p); p[3] = s_npo_st[6];
}
