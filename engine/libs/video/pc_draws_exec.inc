/*
 * (pc_draws, 2026-12-22) PS3_PC_DRAWS (default 1; 0 = every draw recorded where it stands, as before): the native
 * executor's plain draws are collected as handles and recorded together. Included by rsx_pcr_native.inc before
 * np_draw_common; the engine-free part (which draws may move, the sort) is pc_draws.c, the backend's side vk_draws.inc.
 *
 * COLLECT (pcd_take, in place of the binds and the draw call): the material and the mesh are objects the executor
 * already found; what is the draw's own is copied: its object rows (~8 of 16 bytes), its dynamic state and viewport
 * transform (indexes: a batch has a few of each). The program's literals are kept once per material. No GPU call.
 * RECORD (rsx_pcd_flush): sorted (free draws only: pcd_free_class), the pass bound once, then per material and state one
 * bind and one draw_batch: a mesh drawn k times is one instanced command.
 *
 * WHEN a batch must be recorded: before anything reads or writes what its draws use --
 *   another pass (targets, clip, HUD flag), an engine draw or clear (sink_end / sink_clear), a present, a walker action
 *   that is not a label, a backend call that touches content (pcd_be() at those calls in rsx_draw_engine.c), a material
 *   of the batch about to be checked or changed, a skinned draw the batch's order does not leave free -- and before the
 *   draw thread tells the walker that it is done (rsx_split.c: the position is published only with nothing collected).
 * Labels need no record: what the game may overwrite after one was copied when the draw was collected (vertices and
 * indexes are the engine's own buffers, textures are uploaded by an engine call that records the batch first).
 *
 * CHARACTERS' PIECES (PS3_PC_DRAWS_SKIN, default 1; 0 = each drawn at once, as before): a skinned piece the executor knows
 * (nps_mesh: its indexes and vertex data proven by two captures) is collected like the rest, with the number of its row in
 * the skinning buffer (32 bytes for a pose, set_skin_pose writes them as ever). Its vertices, which were copied for every
 * draw, are a buffer made at the capture that proves them (nps_bake); most pieces have nothing but constants in it and
 * share one. Not collected: a piece whose tint or fade register differs from what its buffer holds, or whose pipeline has
 * no bindless twin yet (skin_take).
 *
 * PS3_PC_DRAWS_SORT=0: the game's order (only neighbours merge). PS3_PC_DRAWS_INST=0: one command per draw.
 * [draws] lines every 600 frames.
 */
int g_pcd_n;
int g_pcd_hold;
u32 g_pcd_higen = 1;
#define PCD_ROWS  65536u            /* the batch's constant rows: 1 MB */
#define PCD_DYN   256u
#define PCD_XF    16u
#define PCD_TAB   4096u             /* pipelines by handle, last draw by vertex buffer (a power of two) */
#define PCD_CALL  1024u             /* instances of one draw_batch, at most ... */
#define PCD_CALLB (256u << 10)      /* ... and their bytes (one record of the recording ring) */
typedef struct { u32 sh, sv, sr, pf, ps, pb, zc, bn, bx; int po, cl; } pcd_dyn;   /* bn, bx: the depth bounds (0 without the test) */
typedef struct {
    np_mat* m;
    u32 vbuf, vcount, ibuf, icount;
    u32 row, hi;                    /* its object rows, its program's literals: rows of the pool */
    u16 dyn, xf;
    u32 pose;                       /* a skinned piece: its pose, hashed (never 0); its rest in s_pcd.sk / ms */
} pcd_item;
#define PCD_PLACES (2u * PCD_MAX)
typedef struct { u32 ser, seg; u64 h, key; } pcd_place;
static struct {
    int on, sort, inst, skin;       /* the switches; on: -1 = not read, 0 = off */
    rsx_be_skin *sk, *bsk; const nps_mesh** ms; rsx_be_batch_raw* braw;   /* skinned pieces: by item; by instance / command of one draw_batch */
    u32 ser;                        /* this batch (np_mat / np_mesh pcd_ser) */
    u32 pser;                       /* s_np_pser when its pass was last compared */
    pcd_item* it; pcd_ref *ref, *tmp; u8* pool; u32 rows;
    rsx_be_batch_cmd* cmd; u32* row;
    pcd_seg seg; u32 cls;           /* cls: every draw so far is of this class (0: not so) */
    u32 nmat, npipe, nmesh, ndyn, nxf, ldyn, lxf;
    pcd_dyn dyn[PCD_DYN]; float xf[PCD_XF][8];
    u32 targets[RSX_BE_MAX_COLOR_TARGETS], n_targets, zslot, tkq, hud_w; int hud_v; float vpsy; rsx_dsp_surface sf;
    struct { u32 ser, key, val; } pt[PCD_TAB];      /* pipeline -> its rank in this batch */
    pcd_place pl[PCD_PLACES];       /* where a colour draw was: a mesh at a place -> its largest sort key in this segment (pcd_layered) */
} s_pcd = { .on = -1, .ser = 1 };
static struct { u64 n[PCD_WHY_N], batch, draws, moved, seg, grp, cmd, layer, big, skin, skcmd, skreg, bake, bakec; } s_pcdn;

static __attribute__((noinline)) int pcd_init(void)
{
    const char* e = getenv("PS3_PC_DRAWS");
    s_pcd.on = 0;
    if (!(e && *e == '0') && g.be->draw_batch && g.be->bind_vs_constants_range && g.be->draw_vbuf_ib) {
        s_pcd.it = (pcd_item*)malloc(PCD_MAX * sizeof(pcd_item));
        s_pcd.ref = (pcd_ref*)malloc(PCD_MAX * 2u * sizeof(pcd_ref)); s_pcd.tmp = s_pcd.ref ? s_pcd.ref + PCD_MAX : NULL;
        s_pcd.pool = (u8*)malloc(PCD_ROWS * 16u);
        s_pcd.cmd = (rsx_be_batch_cmd*)malloc(PCD_CALL * sizeof(rsx_be_batch_cmd)); s_pcd.row = (u32*)malloc(PCD_CALL * 4u);
        s_pcd.on = s_pcd.it && s_pcd.ref && s_pcd.pool && s_pcd.cmd && s_pcd.row;
    }
    e = getenv("PS3_PC_DRAWS_SKIN");
    if (s_pcd.on && !(e && *e == '0') && g.be->skin_take && g.be->draw_raw_ib && g.be->vbuf_create && g.be->vbuf_release) {
        s_pcd.sk = (rsx_be_skin*)malloc(PCD_MAX * sizeof(rsx_be_skin)); s_pcd.ms = (const nps_mesh**)malloc(PCD_MAX * sizeof(nps_mesh*));
        s_pcd.bsk = (rsx_be_skin*)malloc(PCD_CALL * sizeof(rsx_be_skin)); s_pcd.braw = (rsx_be_batch_raw*)malloc(PCD_CALL * sizeof(rsx_be_batch_raw));
        s_pcd.skin = s_pcd.sk && s_pcd.ms && s_pcd.bsk && s_pcd.braw;
    }
    e = getenv("PS3_PC_DRAWS_SORT"); s_pcd.sort = !(e && *e == '0');
    e = getenv("PS3_PC_DRAWS_INST"); s_pcd.inst = !(e && *e == '0');
    fprintf(stderr, "[draws] native draws collected and recorded by material (PS3_PC_DRAWS): %s; sorted where the order is free"
                    " (PS3_PC_DRAWS_SORT): %s; one mesh, one material = one instanced draw (PS3_PC_DRAWS_INST): %s; characters' pieces too (PS3_PC_DRAWS_SKIN): %s\n",
            s_pcd.on ? "on" : "off", s_pcd.sort ? "on" : "off", s_pcd.inst ? "on" : "off", s_pcd.skin ? "on" : "off");
    return s_pcd.on;
}
static inline int pcd_on(void) { return __builtin_expect(s_pcd.on < 0, 0) ? pcd_init() : s_pcd.on; }
static inline int pcd_skin_on(void) { return pcd_on() && s_pcd.skin; }

/* The constant rows a program reads, in the two parts a batch stores: the object's (below RSX_BE_VSC_HI) and the
 * program's literals. At the material's capture (its program is the current one). */
static void np_mat_rows(np_mat* m)
{
    u64 mask[8];
    const u32 e = m->vpc_lo + m->vpc_n;
    u32 lo = m->vpc_lo, le = e < RSX_BE_VSC_HI ? e : RSX_BE_VSC_HI, hf = lo > RSX_BE_VSC_HI ? lo : RSX_BE_VSC_HI, he = e;
    if (m->vp && m->vp->instrs && rsx_vp_const_mask(m->vp->bytes, m->vp->instrs * 16u, mask)) {
        #define PCD_BIT(i) (mask[(i) >> 6] >> ((i) & 63u) & 1u)
        while (le > lo && !PCD_BIT(le - 1u)) le--;
        while (hf < he && !PCD_BIT(hf)) hf++;
        #undef PCD_BIT
    }
    m->pcd_lo = (u16)(le > lo ? lo : 0u); m->pcd_ln = (u16)(le > lo ? le - lo : 0u);
    m->pcd_hf = (u16)(he > hf ? hf : 0u); m->pcd_hn = (u16)(he > hf ? he - hf : 0u);
    /* a program that reads the pixel under it (framebuffer fetch) is a blend: its place is part of the picture */
    m->pcd_cls[0] = m->fbf_applied ? 0u : pcd_free_class(&m->rs, 0);
    m->pcd_cls[1] = m->fbf_applied ? 0u : pcd_free_class(&m->rs, 1);
    m->pcd_ser = 0;
    u64 h = np_mix(0x3C6EF372A54FF53Aull, (u64)m->layout.mask << 32 | (u64)m->layout.stride << 8 | m->layout.count);
    for (u32 i = 0; i < m->layout.count; i++) h = np_mix(h, m->layout.attrs[i]);
    m->pcd_lay = h;                         /* (pc_draws_fast.inc) which arrays its program reads */
}

/* the batch's pass is the executor's current one (what the pass bind sends) */
static int pcd_same_pass(void)
{
    if (s_pcd.pser == s_np_pser) return 1;
    if (s_pcd.n_targets != s_np.n_targets || s_pcd.zslot != s_np.zslot || s_pcd.tkq != s_np.tkq || s_pcd.hud_v != s_np.hud_v ||
        s_pcd.hud_w != s_np.hud_w || memcmp(s_pcd.targets, s_np.targets, s_np.n_targets * sizeof(u32)) ||
        s_pcd.sf.clip_w != s_np.sf.clip_w || s_pcd.sf.clip_h != s_np.sf.clip_h || s_pcd.sf.zeta_offset != s_np.sf.zeta_offset) return 0;
    s_pcd.pser = s_np_pser;
    return 1;
}
static void pcd_open(void)
{
    s_pcd.pser = s_np_pser;
    memcpy(s_pcd.targets, s_np.targets, sizeof s_pcd.targets);
    s_pcd.n_targets = s_np.n_targets; s_pcd.zslot = s_np.zslot; s_pcd.tkq = s_np.tkq; s_pcd.sf = s_np.sf;
    s_pcd.hud_v = s_np.hud_v; s_pcd.hud_w = s_np.hud_w; s_pcd.vpsy = s_np.vpt.scale[1];
    if (++s_pcd.ser == 0) s_pcd.ser = 1;
    s_pcd.rows = s_pcd.nmat = s_pcd.npipe = s_pcd.nmesh = s_pcd.ndyn = s_pcd.nxf = 0;
    s_pcd.ldyn = s_pcd.lxf = 0;
    pcd_seg_reset(&s_pcd.seg); s_pcd.cls = 0;
}
static u32 pcd_pipe_rank(u32 pipeline)
{
    u32 i = (pipeline * 0x9E3779B1u) >> 20;
    for (u32 p = 0; p < 64u; p++, i = (i + 1u) & (PCD_TAB - 1u)) {
        if (s_pcd.pt[i].ser != s_pcd.ser) { s_pcd.pt[i].ser = s_pcd.ser; s_pcd.pt[i].key = pipeline; return s_pcd.pt[i].val = s_pcd.npipe++; }
        if (s_pcd.pt[i].key == pipeline) return s_pcd.pt[i].val;
    }
    return s_pcd.npipe++;                   /* (a crowded table: a rank of its own) */
}
/* The same surface twice (a second opaque layer, a detail laid on with another literal): equal depths, so which of the
 * two is drawn later is part of the picture. Each colour draw is looked up by its place -- the mesh's vertices and the
 * position rows (c[256..259] in all but a few programs, else the first rows it reads), or the piece and its pose. 1 = an
 * earlier draw of this segment at the same place has a larger sort key: the sort would turn the two around.
 * (Was: the last 8 draws of the vertex buffer, other materials only: a layer further back, or one that differed in its
 * dynamic state, could change places.) */
static u64 pcd_place_of(const np_mat* m, u32 vkey, u32 pose)
{
    u64 h = ((u64)vkey << 32 | pose) * 0x9E3779B97F4A7C15ull;
    if (!pose) {
        const u32 lo = m->pcd_lo <= 256u && (u32)m->pcd_lo + m->pcd_ln >= 260u ? 256u : m->pcd_lo;
        u64 w[8]; memcpy(w, g.rsx.constants[lo <= RSX_DSP_NUM_CONSTANTS - 4u ? lo : RSX_DSP_NUM_CONSTANTS - 4u], 64);
        for (u32 i = 0; i < 8u; i++) { h = (h ^ w[i]) * 0xFF51AFD7ED558CCDull; h ^= h >> 32; }
    }
    return h ^ (h >> 29);
}
static int pcd_layered(const np_mat* m, u32 vkey, u32 pose, u64 key)
{
    const u64 h = pcd_place_of(m, vkey, pose);
    for (u32 x = (u32)h & (PCD_PLACES - 1u), c = 0; c < 64u; c++, x = (x + 1u) & (PCD_PLACES - 1u)) {
        pcd_place* p = &s_pcd.pl[x];
        if (p->ser != s_pcd.ser) { p->ser = s_pcd.ser; p->seg = s_pcd.seg.seg; p->h = h; p->key = key; return 0; }
        if (p->h != h) continue;
        const int turned = p->seg == s_pcd.seg.seg && key < p->key;
        if (turned) p->seg = s_pcd.seg.seg + 1u;           /* the caller starts a new segment with this draw */
        else p->seg = s_pcd.seg.seg;
        p->key = key;
        return turned;
    }
    return 1;                                              /* a crowded table: this draw keeps its place */
}
/* is a collected draw at this place (any segment)? */
static int pcd_place_taken(u64 h)
{
    for (u32 x = (u32)h & (PCD_PLACES - 1u), c = 0; c < 64u; c++, x = (x + 1u) & (PCD_PLACES - 1u)) {
        if (s_pcd.pl[x].ser != s_pcd.ser) return 0;
        if (s_pcd.pl[x].h == h) return 1;
    }
    return 1;
}
/* one draw into the batch: its buffers (vkey: what tells its mesh for pcd_layered), its number (*ser, *rank: the mesh's),
 * a skinned piece's pose, row and mesh */
typedef struct { u32 vbuf, vcount, ibuf, icount, vkey, pose; u32 *ser, *rank; const nps_mesh* ms; const rsx_be_skin* sk; } pcd_geo;
static inline void pcd_dyn_of(pcd_dyn* d, const np_mat* m, u32 sh, u32 sv, u32 sr, u32 pf, u32 ps, u32 pb, u32 zc, u32 bn, u32 bx)
{
    d->sh = sh; d->sv = sv; d->sr = sr;
    d->pf = pf & 1u; d->ps = d->pf ? ps : 0u; d->pb = d->pf ? pb : 0u;
    d->zc = zc;
    d->bn = m->rs.depth_bounds ? bn : 0u; d->bx = m->rs.depth_bounds ? bx : 0u;
    d->po = __atomic_load_n(&s_poly_offset, __ATOMIC_RELAXED); d->cl = __atomic_load_n(&s_depth_clamp, __ATOMIC_RELAXED);
}
static inline void pcd_dyn_regs(pcd_dyn* d, const np_mat* m)     /* ... as the registers have it */
{
    pcd_dyn_of(d, m, rsx_dsp_reg(&g.rsx, M_SCISSOR_HORIZONTAL), rsx_dsp_reg(&g.rsx, M_SCISSOR_VERTICAL), rsx_dsp_reg(&g.rsx, M_STENCIL_FUNC_REF),
               rsx_dsp_reg(&g.rsx, M_POLY_OFFSET_FILL), rsx_dsp_reg(&g.rsx, M_POLY_OFFSET_SCALE), rsx_dsp_reg(&g.rsx, M_POLY_OFFSET_BIAS),
               rsx_dsp_reg(&g.rsx, 0x1D78), rsx_dsp_reg(&g.rsx, M_DEPTH_BOUNDS_MIN), rsx_dsp_reg(&g.rsx, M_DEPTH_BOUNDS_MAX));
}
static void pcd_add(np_mat* m, const pcd_geo* me, const float* xf, const pcd_dyn* dd)
{
    if ((u32)g_pcd_n >= PCD_MAX || s_pcd.rows + m->pcd_ln + m->pcd_hn > PCD_ROWS || s_pcd.ndyn >= PCD_DYN || s_pcd.nxf >= PCD_XF)
        rsx_pcd_flush(PCD_WHY_FULL);
    if (!g_pcd_n) pcd_open();
    const u32 i = (u32)g_pcd_n;
    pcd_item* it = &s_pcd.it[i];
    /* the dynamic state */
    const pcd_dyn d = *dd;
    u32 di = s_pcd.ldyn;
    if (di >= s_pcd.ndyn || memcmp(&s_pcd.dyn[di], &d, sizeof d)) {
        for (di = 0; di < s_pcd.ndyn && memcmp(&s_pcd.dyn[di], &d, sizeof d); di++) {}
        if (di == s_pcd.ndyn) s_pcd.dyn[s_pcd.ndyn++] = d;
        s_pcd.ldyn = di;
    }
    u32 xi = s_pcd.lxf;
    if (xi >= s_pcd.nxf || memcmp(s_pcd.xf[xi], xf, 32u)) {
        for (xi = 0; xi < s_pcd.nxf && memcmp(s_pcd.xf[xi], xf, 32u); xi++) {}
        if (xi == s_pcd.nxf) memcpy(s_pcd.xf[s_pcd.nxf++], xf, 32u);
        s_pcd.lxf = xi;
    }
    /* the material and the mesh: their ranks, by first appearance */
    if (m->pcd_ser != s_pcd.ser) {
        m->pcd_ser = s_pcd.ser; m->pcd_rank = s_pcd.nmat++; m->pcd_prank = pcd_pipe_rank(m->pipeline);
        m->pcd_hi = s_pcd.rows; m->pcd_hgen = g_pcd_higen;
        if (m->pcd_hn) { memcpy(s_pcd.pool + (size_t)s_pcd.rows * 16u, g.rsx.constants[m->pcd_hf], (size_t)m->pcd_hn * 16u); s_pcd.rows += m->pcd_hn; }
    } else if (m->pcd_hn && m->pcd_hgen != g_pcd_higen) {   /* a row up there was written since this material's last draw */
        m->pcd_hgen = g_pcd_higen;
        if (memcmp(s_pcd.pool + (size_t)m->pcd_hi * 16u, g.rsx.constants[m->pcd_hf], (size_t)m->pcd_hn * 16u)) {
            m->pcd_hi = s_pcd.rows;
            memcpy(s_pcd.pool + (size_t)s_pcd.rows * 16u, g.rsx.constants[m->pcd_hf], (size_t)m->pcd_hn * 16u); s_pcd.rows += m->pcd_hn;
        }
    }
    if (*me->ser != s_pcd.ser) { *me->ser = s_pcd.ser; *me->rank = s_pcd.nmesh++; }
    /* its place */
    const u32 cls = s_pcd.sort ? m->pcd_cls[d.pf && d.po] : 0u;
    u32 seg = pcd_seg_next(&s_pcd.seg, cls);
    if (i == 0) s_pcd.cls = cls; else if (cls != s_pcd.cls) s_pcd.cls = 0;
    if (cls && (m->rs.color_mask || m->rs.color_mask_mrt || m->rs.stencil_enable) &&
        pcd_layered(m, me->vkey, me->pose, pcd_key(0, m->pcd_prank, m->pcd_rank, di, *me->rank))) { seg = ++s_pcd.seg.seg; s_pcd.cls = 0; s_pcdn.layer++; }
    s_pcd.ref[i].key = pcd_key(seg, m->pcd_prank, m->pcd_rank, di, *me->rank); s_pcd.ref[i].idx = i; s_pcd.ref[i].pad = 0;
    it->m = m; it->dyn = (u16)di; it->xf = (u16)xi;
    it->vbuf = me->vbuf; it->vcount = me->vcount; it->ibuf = me->ibuf; it->icount = me->icount;
    it->pose = me->pose;
    if (me->sk) { s_pcd.sk[i] = *me->sk; s_pcd.ms[i] = me->ms; s_pcdn.skin++; }
    it->hi = m->pcd_hi; it->row = s_pcd.rows;
    if (m->pcd_ln) { memcpy(s_pcd.pool + (size_t)s_pcd.rows * 16u, g.rsx.constants[m->pcd_lo], (size_t)m->pcd_ln * 16u); s_pcd.rows += m->pcd_ln; }
    g_pcd_n = (int)i + 1;
}
static inline int pcd_take(np_mat* m, np_mesh* me, const float* xf, const pcd_dyn* d)
{
    const pcd_geo q = { me->vbuf, me->vcount, me->ibuf, me->icount, me->vbuf, 0u, &me->pcd_ser, &me->pcd_rank, NULL, NULL };
    pcd_add(m, &q, xf, d);
    return 1;
}

/* ---- the characters' pieces ---- */
/* The register-valued slots of a piece (a tint, a fade; most have one or two) as they are now, into its kept data;
 * 1 = its vertex buffer has the same. */
static int nps_regs(nps_mesh* ms, const np_mat* m)
{
    float v[16][4];
    u32 n = 0;
    for (u32 c = ms->cslots; c; c &= c - 1u) nps_const(m->layout.attrs[__builtin_ctz(c)], v[n++]);
    const u64 h = nps_hash(v, n * 16u);
    if (h != ms->rcv) {
        if (g_pcd_n && ms->pcd_ser == s_pcd.ser) rsx_pcd_flush(PCD_WHY_SKIN);   /* collected draws of it hold the others */
        n = 0;
        for (u32 c = ms->cslots; c; c &= c - 1u) memcpy(ms->raw + ms->at[__builtin_ctz(c)].offset, v[n++], 16);
        ms->rcv = h;
    }
    return h == ms->cvh;
}
/* Pieces with no array left (the skinning gives position, normal and tangent; the rest are constants): one buffer of
 * one row again and again for all of them. NULL row bytes never move. 0: none to be had. */
static u32 nps_const_vb(const u8* row, u32 stride, u32 n)
{
    static struct { u64 key; u32 vb, n; } t[64];
    static u32 nt;
    const u64 key = nps_hash(row, stride) ^ (u64)stride << 40;
    for (u32 i = 0; i < nt; i++) if (t[i].key == key && t[i].n >= n) return t[i].vb;
    if (nt >= 64u) {
        static int said;
        if (!said) { said = 1; fprintf(stderr, "[draws] 64 shared vertex rows of characters' pieces: pieces with other values are drawn one at a time\n"); }
        return 0;
    }
    u32 c = 1024u;
    while (c < n) c *= 2u;
    u8* b = (u8*)malloc((size_t)c * stride);
    if (!b) return 0;
    for (u32 i = 0; i < c; i++) memcpy(b + (size_t)i * stride, row, stride);
    g_rsx_vb_stride = stride;
    const u32 vb = g.be->vbuf_create(g.be->user, b, c * stride);
    g_rsx_vb_stride = 0;
    free(b);
    if (vb) { t[nt].key = key; t[nt].n = c; t[nt].vb = vb; nt++; s_pcdn.bakec++; }
    return vb;
}
/* At the capture that proved the piece's data (and again at a later one, NPS_RECHECK, when a register's value is another):
 * its vertices as its pipeline reads them. */
static void nps_bake(nps_mesh* me, const np_mat* m)
{
    if (!pcd_skin_on() || !me->at || !me->n || me->moves || m->layout.stride != (u32)m->raw_n * 16u || m->raw_n > 16u) return;
    if (nps_regs(me, m) && me->vb) return;
    u32 arrays = 0;
    for (u32 i = 0; i < m->raw_n; i++) {
        const u32 a = me->at[i].stride, e = me->at[i].type == 2u ? 4u : me->at[i].type == 4u || me->at[i].type == 7u ? 1u : 2u;
        if ((u64)me->at[i].offset + (u64)a * (me->n - 1u) + e * me->at[i].size > me->raw_bytes || me->at[i].slot >= m->raw_n) return;
        arrays |= a;
    }
    const u32 stride = m->layout.stride, nv = arrays ? me->n : 1u;
    u8* b = (u8*)malloc((size_t)nv * stride);
    if (!b) return;
    pcd_raw_expand(me->at, m->raw_n, me->raw, nv, stride, b);
    u32 vb = 0, own = 0;
    if (!arrays) vb = nps_const_vb(b, stride, me->n);
    else { g_rsx_vb_stride = stride; vb = g.be->vbuf_create(g.be->user, b, nv * stride); g_rsx_vb_stride = 0; own = 1; s_pcdn.bake++; }
    free(b);
    if (!vb) return;
    if (me->vb && me->vb_own) pcd_be()->vbuf_release(g.be->user, me->vb);
    me->vb = vb; me->vb_own = (u8)own; me->cvh = me->rcv;
}
/* may this piece be collected: its vertices are on the GPU with today's register values, its pipeline has its twin */
static int pcd_skin_ok(const np_mat* m, nps_mesh* ms)
{
    if (!ms->vb || !ms->at || !g.be->draw_batch || (m->pcd_ln && m->pcd_lo < 256u)) return 0;
    if (!nps_regs(ms, m)) { s_pcdn.skreg++; return 0; }
    return g.be->skin_take(g.be->user, m->pipeline, NULL);
}
/* which mesh, and which pose: the same one twice is the same surface twice. A palette of its own: by its first matrix */
static inline u32 pcd_skin_vkey(const nps_mesh* ms) { return (u32)(ms->uid * 0x9E3779B97F4A7C15ull >> 32) | 0x80000000u; }
static u32 pcd_skin_pose(void)
{
    const u64 h = g_pcr_pose ? nps_hash(&g_pcr_pose->cur, (u32)(offsetof(pcr_pose, lcur) - offsetof(pcr_pose, cur))) ^ nps_hash(g_pcr_pose->move, 12u) * 3u
                             : nps_hash(g_pcr_skin_pal, 48u);
    return (u32)(h >> 32) | 1u;
}
/* A piece that is drawn at once: may it go before the collected draws? They are of one class whose order is free, it is
 * of that class, and none of them is the same surface (equal depths: the later one shows). */
static int pcd_may_pass(const np_mat* m, const nps_mesh* ms)
{
    const u32 cls = m->pcd_cls[(rsx_dsp_reg(&g.rsx, M_POLY_OFFSET_FILL) & 1u) != 0];
    if (!s_pcd.cls || s_pcd.cls != cls) return 0;
    if (!(m->rs.color_mask || m->rs.color_mask_mrt || m->rs.stencil_enable)) return 1;
    return !pcd_place_taken(pcd_place_of(m, pcd_skin_vkey(ms), pcd_skin_pose()));
}
static void pcd_take_skin(np_mat* m, nps_mesh* ms, const float* xf, const rsx_be_skin* sk)
{
    const pcd_geo q = { ms->vb, ms->n, ms->ibuf, ms->icount, pcd_skin_vkey(ms), pcd_skin_pose(),
                        &ms->pcd_ser, &ms->pcd_rank, ms, sk };
    pcd_dyn d; pcd_dyn_regs(&d, m);
    pcd_add(m, &q, xf, &d);
}

static void pcd_dyn_send(const pcd_dyn* d, const pcd_dyn* o, const rsx_be_render_state* rs)
{
    /* The backend asks for the bounds at each draw (rsx_draw_engine_depth_bounds): the collected draw's, not the registers',
     * which hold a later one's by now (2026-12-22: every lamp of a batch lit only the strip the last one's bounds left). */
    s_dbounds_of[0] = d->bn; s_dbounds_of[1] = d->bx; s_dbounds_held = 1;
    if (!o || d->sh != o->sh || d->sv != o->sv) {
        u32 sc[4]; np_scissor_of(d->sh, d->sv, s_pcd.targets[0], s_pcd.tkq, sc);
        g.be->set_scissor(g.be->user, sc[0], sc[1], sc[2], sc[3]);
    }
    if (!o || d->sr != o->sr) g.be->set_stencil_ref(g.be->user, d->sr & 0xFFu);
    if (g.be->set_depth_bias && (!o || d->pf != o->pf || d->ps != o->ps || d->pb != o->pb || d->po != o->po)) {
        s_shres_bias_k = eng_shres_bias_k(s_pcd.tkq, s_pcd.targets[0]);
        eng_apply_depth_bias_v(s_pcd.sf.zeta_offset, rs, d->pf, d->ps, d->pb);
    }
    if (g.be->set_depth_clamp && (!o || d->zc != o->zc || d->cl != o->cl)) eng_apply_depth_clip_v(s_pcd.sf.zeta_offset, rs, s_pcd.vpsy, d->zc);
}
/* no draw_batch in the backend's table (PS3_DBG_VK_SKIP): one by one */
static void pcd_draw_each(const rsx_be_batch* b, u32 stride)
{
    static float rows[RSX_DSP_NUM_CONSTANTS][4];
    if (b->hi_count) memcpy(rows[b->hi_first], b->hi, (size_t)b->hi_count * 16u);
    const u32 f = b->count ? b->first : b->hi_first, e = b->hi_count ? b->hi_first + b->hi_count : b->first + b->count;
    for (u32 k = 0; k < b->ncmd; k++) {
        const rsx_be_batch_cmd* c = &b->cmd[k];
        for (u32 q = 0; q < c->ninst; q++) {
            memcpy(rows[b->first], b->pool + (size_t)b->row[c->inst0 + q] * 16u, (size_t)b->count * 16u);
            if (g.be->vs_constants_gen) g.be->vs_constants_gen(g.be->user, ++g.rsx.const_gen);
            g.be->bind_vs_constants_range(g.be->user, rows, f, e - f, b->tail, b->tail_bytes, b->total_bytes);
            g.be->draw_vbuf_ib(g.be->user, RSX_TOPOLOGY_TRIANGLES, c->vbuf, c->vertex_count, stride, c->ibuf, c->index_count);
        }
    }
}
/* Record what is collected. Draw thread only (or the walker while the draw thread is idle: then there is nothing). */
void rsx_pcd_flush(int why)
{
    const u32 n = (u32)g_pcd_n;
    if (!n) return;
    g_pcd_n = 0;                            /* first: the calls below must not come back here */
    s_pcdn.n[why]++; s_pcdn.batch++; s_pcdn.draws += n; s_pcdn.seg += s_pcd.seg.seg + 1u;
    if (n > s_pcdn.big) s_pcdn.big = n;
    pcd_ref* const r = s_pcd.ref;
    if (s_pcd.sort) { pcd_sort(r, s_pcd.tmp, n); for (u32 i = 0; i < n; i++) s_pcdn.moved += r[i].idx != i; }
    /* the pass: what the executor binds for a kept pass (np_draw_common, s_np.full) */
    {   u32 h[RSX_BE_MAX_COLOR_TARGETS];
        for (u32 i = 0; i < s_pcd.n_targets; i++) h[i] = g.surfaces[s_pcd.targets[i]].handle;
        g.be->bind_targets(g.be->user, h, s_pcd.n_targets, s_pcd.zslot != ENG_INVALID ? g.zdepths[s_pcd.zslot].handle : 0u);
        if (g.be->set_hud && s_pcd.hud_v >= 0) g.be->set_hud(g.be->user, s_pcd.hud_v, s_pcd.hud_w);
        const float W = s_pcd.sf.clip_w ? (float)s_pcd.sf.clip_w : (float)g.width, H = s_pcd.sf.clip_h ? (float)s_pcd.sf.clip_h : (float)g.height;
        const float fxk = s_pcd.tkq > 4u ? (float)s_pcd.tkq * 0.25f : 1.0f;
        g.be->set_viewport(g.be->user, 0.0f, 0.0f, W * fxk, H * fxk);
        u32 vt[RSX_BE_MAX_VERTEX_TEXTURES]; rsx_be_sampler_desc vs[RSX_BE_MAX_VERTEX_TEXTURES];
        memset(vt, 0, sizeof vt); memset(vs, 0, sizeof vs);
        g.be->bind_vertex_textures(g.be->user, vt, vs, 0u); }
    const np_mat* last = NULL;
    const pcd_dyn* ld = NULL;
    u32 pend = 0;                           /* the first draw after this pipeline's */
    for (u32 i = 0; i < n; ) {
        const pcd_item* a = &s_pcd.it[r[i].idx];
        const np_mat* m = a->m;
        if (i >= pend) for (pend = i + 1u; pend < n && s_pcd.it[r[pend].idx].m->pipeline == m->pipeline; pend++) {}
        if (m != last) {
            if (!last || m->pipeline != last->pipeline) g.be->bind_pipeline(g.be->user, m->pipeline);
            if (!last || m->tex_sig != last->tex_sig) g.be->bind_textures(g.be->user, m->textures, m->samplers, m->tex_mask);
            g.be->bind_ps_constants(g.be->user, m->fpb, m->fpb_bytes);
            last = m;
        }
        const pcd_dyn* d = &s_pcd.dyn[a->dyn];
        if (d != ld) { pcd_dyn_send(d, ld, &m->rs); ld = d; }
        u32 nc = 0, ni = 0;
        const u32 same = pend - i;
        const u32 lim = PCD_CALLB / ((u32)m->pcd_ln * 16u + 32u), maxi = lim < PCD_CALL ? lim : PCD_CALL;
        const pcd_item* q = a;
        do {
            rsx_be_batch_cmd* c = nc ? &s_pcd.cmd[nc - 1u] : NULL;
            if (s_pcd.inst && c && c->vbuf == q->vbuf && c->ibuf == q->ibuf && c->index_count == q->icount && c->vertex_count == q->vcount) c->ninst++;
            else { c = &s_pcd.cmd[nc++]; c->vbuf = q->vbuf; c->vertex_count = q->vcount; c->stride = m->layout.stride; c->ibuf = q->ibuf;
                   c->index_count = q->icount; c->inst0 = ni; c->ninst = 1u;
                   if (m->skin) { const nps_mesh* s = s_pcd.ms[r[i].idx]; s_pcd.braw[nc - 1u] = (rsx_be_batch_raw){ s->at, s->raw, m->raw_n, s->raw_bytes }; } }
            if (m->skin) s_pcd.bsk[ni] = s_pcd.sk[r[i].idx];
            s_pcd.row[ni++] = q->row;
            if (++i >= n || ni >= maxi) break;
            q = &s_pcd.it[r[i].idx];
        } while (q->m == m && q->dyn == a->dyn && q->xf == a->xf && q->hi == a->hi);
        const rsx_be_batch b = { s_pcd.cmd, nc, s_pcd.pool, s_pcd.row, m->pcd_lo, m->pcd_ln, s_pcd.pool + (size_t)a->hi * 16u, m->pcd_hf, m->pcd_hn,
                                 s_pcd.xf[a->xf], 32u, ENG_VP_CB_BYTES, m->tex_sig, same,
                                 m->skin ? s_pcd.bsk : NULL, m->skin ? s_pcd.braw : NULL };
        if (g.be->draw_batch) g.be->draw_batch(g.be->user, &b); else if (!m->skin) pcd_draw_each(&b, m->layout.stride);
        s_pcdn.grp++; s_pcdn.cmd += nc; if (m->skin) s_pcdn.skcmd += nc;
    }
    s_dbounds_held = 0;
    /* the backend holds this batch's last binds: the executor and the delta engine send all of theirs */
    s_np.full = 1; s_np.pipeline = ~0u; s_np.tex_sig = 0; s_np.last_m = NULL;
    for (int k = 0; k < 6; k++) s_np.dyn[k] = ~0u;
    s_np.dyn_poly = -12345; s_np.dyn_clamp = -12345;
    s_dl.valid = 0;
}
static void pcd_report(double f)
{
    if (s_pcd.on <= 0) return;
    static const char* const why[PCD_WHY_N] = { "another pass", "an engine draw", "a clear", "a walker action", "a content call", "idle / awaited",
                                                "full", "a skinned draw", "a material changed", "list end", "present" };
    char b[512]; int p = 0;
    for (int i = 0; i < PCD_WHY_N; i++) if (s_pcdn.n[i] && p < (int)sizeof b - 48) p += snprintf(b + p, sizeof b - (size_t)p, " %s %.1f", why[i], s_pcdn.n[i] / f);
    fprintf(stderr, "[draws] per frame: %.0f native draws in %.1f batches (largest %llu), %.0f segments, %.0f moved -> %.0f material groups, %.0f draw"
                    " commands; %.1f layered pairs kept in order | recorded because of:%s\n",
            s_pcdn.draws / f, s_pcdn.batch / f, (unsigned long long)s_pcdn.big, s_pcdn.seg / f, s_pcdn.moved / f, s_pcdn.grp / f, s_pcdn.cmd / f,
            s_pcdn.layer / f, p ? b : " -");
    if (s_pcd.skin)
        fprintf(stderr, "[draws] of them characters' pieces: %.0f in %.0f commands; %.1f drawn at once (a register value their buffer has not);"
                        " vertex buffers made in these 600 frames: %llu, shared ones %llu\n", s_pcdn.skin / f, s_pcdn.skcmd / f, s_pcdn.skreg / f,
                (unsigned long long)s_pcdn.bake, (unsigned long long)s_pcdn.bakec);
    np_mats_report(f);
    memset(&s_pcdn, 0, sizeof s_pcdn);
}
