/* (pcr) PS3_PC_RENDER bit 8 (with bit 4): the native executor for native-list draws. Included by
 * rsx_draw_engine.c after sink_end.
 *
 * A native list (rsx_pcr_lists.c) runs on this thread: its state goes into the register file, and each draw
 * comes here first. The engine stays the source of truth: a draw this executor cannot take goes through the
 * engine's sinks, and from that finished draw two objects are captured --
 *   - a MATERIAL: everything a draw of that material binds (programs and layout, textures and samplers, the
 *     pipeline, the render state, the fragment-constant block), keyed by the pass (the surface, programs,
 *     pipeline-only and render-state registers the job never writes) + the texture units + the render-state
 *     registers the job does write (stencil, polygon offset); valid for the frame it was built in (the
 *     textures' per-frame content checks), with no engine event, table change or live switch since;
 *   - a MESH: the resident vertex and index buffers of the engine's caches, keyed by the vertex arrays the
 *     layout reads (offsets, formats, current values, base offset/index, divider), the index array and the
 *     index count; valid while both cache entries still hold those buffers and every byte under them is
 *     unwritten (write tracking: the same proof the pair memo makes, without its key, signature or probe).
 * A later draw whose material and mesh are objects is drawn here: the pipeline and textures bound only when
 * they differ from what the backend holds, the transform constants (the job's rows are in the register file),
 * the fragment block, the dynamic state when its registers changed, the draw. Targets and viewport are the
 * pass's: the list's first draw (an engine draw) bound them, and a job never writes them.
 * After a native draw the delta engine's previous-draw state no longer matches the backend's: s_dl.valid = 0.
 * Counters in the [pcr-native] line. */

/* (2026-11-28) 16k materials / 64k meshes in 4-way buckets, least recently used out, the keys in arrays of their own
 * (one cache line holds a bucket's four). Was 4k / 32k, 2-way: on a test save a render target that alternates
 * between two buffers every frame (0x0288, sampled by unit 4 the frame after) doubles the live materials, and the
 * 2-way buckets evicted each one a frame before it came back: ~100 material and ~100 mesh misses a frame, each draw
 * then the engine's whole way (~8 us). [pcr-miss] (PS3_PC_NATIVE_MISSLOG=1) showed half the declined positions
 * with no key register changed. */
#define NP_MAT_N  16384u
#define NP_MESH_N 65536u
#define NP_WAYS   4u
typedef struct {
    u64 key;
    u32 frame, ev, surf_gen, zgen, tex_tgen, icon_gen, vp_gen;
    int kn[DL_KNOBS];
    const eng_vp_memo* vp; const eng_fp_memo* fp;
    u64 vp_hash, fp_struct; u32 vp_instrs, vp_start, fp_loc, fp_off, fp_size;   /* the programs by content (a later frame) */
    u32 fp_fill, fpb_fill;   /* (M3) the program entry's fill when taken / when the fragment block was built */
    rsx_vertex_layout_plan layout;
    int vpc_full; u32 vpc_lo, vpc_n;
    u32 textures[RSX_BE_MAX_TEXTURES]; rsx_be_sampler_desc samplers[RSX_BE_MAX_TEXTURES]; u32 tex_mask;
    u64 tex_sig;
    u32 pipeline, fbf_applied; int pipe_fixed; const rsx_fp_constant_block* fp_constants;
    rsx_be_render_state rs;
    u8* fpb; u32 fpb_bytes, fpb_cap, fpb_win; float fpb_wpos; const rsx_fp_constant_block* fpb_src;   /* the fragment block, built once */
    eng_zsnap_notes zsn;   /* (M3) units that read the depth buffer as colour: re-checked at each native draw */
    u8 skin, raw_n;   /* (small spoons 2) a GPU-skinned owned mesh's material: the twin pipeline and its raw slots; */
    u64 raw_lhash;    /* the slots' layout hash (the mesh's data is kept per mesh and layout: nps_mesh) */
    rsx_be_raw_attr raw_attr[RSX_DSP_NUM_VERTEX_ATTR];
    /* (pc_draws) the rows its program reads (object, literals), its order classes (without / with a polygon offset),
     * and its place in the batch pcd_ser: material and pipeline rank, its literals' rows in the pool */
    u16 pcd_lo, pcd_ln, pcd_hf, pcd_hn; u32 pcd_cls[2], pcd_ser, pcd_rank, pcd_prank, pcd_hi, pcd_hgen; u64 pcd_lay;
    /* (pc_draws_mats.inc) 1: every unit is a plain guest texture: these entries of the texture table, with these numbers */
    u32 town, tix[RSX_BE_MAX_TEXTURES], tver[RSX_BE_MAX_TEXTURES];
} np_mat;
typedef struct {
    u64 key;
    eng_ic_entry* ic; u64 ic_key; u32 ibuf, icount;
    eng_vc_entry* vc; u64 vc_key; u32 vbuf, vcount, stride;
    const u8* span[6]; u32 len[6]; u32 nspan, nidx_runs;
    u64 st_i, st_v;
    u32 frame;                            /* last drawn or captured (the bucket's LRU) */
    u32 own;                              /* (M1) == s_own_gen: owned, its pages report writes (no per-draw proof) */
    u32 btag;                             /* (M1 step 2) != 0: its buffers are still the caches' (np_bref_fire clears it) */
    u32 pcd_ser, pcd_rank;                /* (pc_draws) its rank in the batch pcd_ser */
} np_mesh;
static np_mat* s_npm;
static np_mesh* s_npe;
/* (render spoons 4, 2026-12-05) PS3_PC_NP_GROW (default 1; 0 = before): the material table (16,384 x 4-way) was full in
 * flight (60-65k evictions a run, 2.8-6.8k of a material drawn in the last 30 frames) and the skinned-mesh table
 * (8,192) in the m04 crowd. Both now start from RAM and DOUBLE (rehashed, up to a RAM share) when a store would throw
 * out an entry drawn in the last 30 frames; the old eviction (least recently drawn) stays for the cap. */
static u32 s_npm_n = NP_MAT_N, s_npm_cap = NP_MAT_N, s_npm_used;   /* used: ways ever filled */
/* The materials themselves live in a pool of fixed chunks that never moves (a material is ~1.3 KB): the table holds
 * keys and pool indexes only, so doubling it rehashes 12 bytes an entry (a copy of the materials cost 8-34 ms) */
#define NPM_CHUNK 4096u
static np_mat** s_npmc;   /* the pool's chunks */
static u32* s_npmi;       /* the pool index of each way (valid while its key is) */
static u32 s_npm_pool;    /* pool entries handed out */
static np_mat s_npm_spare;   /* a store when the pool could not grow (never found again) */
static inline np_mat* npm_at(u32 i) { return &s_npmc[i / NPM_CHUNK][i % NPM_CHUNK]; }
static u32 npm_new(void)
{
    const u32 c = s_npm_pool / NPM_CHUNK;
    if (c > s_npm_cap / NPM_CHUNK) return ~0u;
    if (!s_npmc[c] && !(s_npmc[c] = (np_mat*)calloc(NPM_CHUNK, sizeof(np_mat)))) return ~0u;
    return s_npm_pool++;
}
static int s_np_grow = -1;
static struct { u64 pass_ev, pass_hot, pass_grow, mat_ev, mat_hot, mat_grow, nps_ev, nps_hot, nps_grow; } s_nsp;   /* [spoonfix] */
static u64* s_npmk; static u64* s_npek;   /* the keys of s_npm / s_npe, by index (0: empty) */
/* ---- (M1 step 2, 2026-11-28) meshes own their buffers (PS3_PC_NP_OWNBUF, default 1; 0 = before; 2 = check) -----
 * Each mesh that draws from an index-cache / vertex-cache entry's GPU buffer has a node on that entry's list
 * (eng_ic_entry / eng_vc_entry .bref); the cache tells the list whenever the buffer ends (rsx_draw_engine.c,
 * np_bref_fire), which clears the meshes' btag. A node names its mesh and the btag it was made for: a mesh slot
 * captured again (a new btag) leaves its old nodes stale, which the lists shed as they grow (npb_link). A draw then
 * checks the mesh's own btag, not the two entries. PS3_PC_NP_OWNBUF=2: the entries are checked as before too, and a
 * mesh the old check refuses while its btag holds is reported ("missed"), the other way counted ("stricter"). */
static int s_np_ownbuf;
#define NPB_NODES (1u << 20)
typedef struct { u32 mesh, next, tag, len; } npb_node;   /* len: the list's length, in its head node */
static npb_node* s_npb;
static u32 s_npb_n, s_npb_free, s_npb_live, s_npb_tag;
static u64 s_npb_st[6];   /* meshes given their buffers, meshes whose buffer went, list compactions, out of nodes; check: missed, stricter */
static void npb_init(void)
{
    const char* e = getenv("PS3_PC_NP_OWNBUF"); s_np_ownbuf = (e && *e) ? atoi(e) : 1;
    if (s_np_ownbuf > 0 && !(s_npb = (npb_node*)calloc(NPB_NODES, sizeof(npb_node)))) s_np_ownbuf = 0;
    if (!s_npe) s_np_ownbuf = 0;
    fprintf(stderr, "[pcr-ownbuf] meshes own their buffers (PS3_PC_NP_OWNBUF): %s\n",
            s_np_ownbuf == 2 ? "on, checked against the cache entries" : s_np_ownbuf ? "on" : "off");
}
static inline void npb_free(u32 n) { s_npb[n - 1u].next = s_npb_free; s_npb_free = n; s_npb_live--; }
static void np_bref_fire(u32* head)       /* the entry's buffer ended: its meshes let go */
{
    for (u32 n = *head; n; ) {
        const npb_node* nd = &s_npb[n - 1u];
        np_mesh* me = &s_npe[nd->mesh];
        if (me->btag == nd->tag) { me->btag = 0; s_npb_st[1]++; }
        const u32 nx = nd->next; npb_free(n); n = nx;
    }
    *head = 0;
}
static u32 np_bref_lastf(u32 head, u32 lf) /* the entry's last frame drawn, its meshes' native draws included */
{
    for (u32 n = head; n; n = s_npb[n - 1u].next) {
        const npb_node* nd = &s_npb[n - 1u]; const np_mesh* me = &s_npe[nd->mesh];
        if (me->btag == nd->tag && me->frame > lf) lf = me->frame;
    }
    return lf;
}
static void npb_link(u32* head, u32 mi, u32 tag)
{
    u32 len = *head ? s_npb[*head - 1u].len : 0u;
    if (len >= 8u && !(len & (len - 1u))) {   /* at 8, 16, 32 ... nodes: the stale ones go (amortized O(1) a link) */
        u32 keep = 0, *pp = head;
        for (u32 n = *head; n; ) {
            npb_node* nd = &s_npb[n - 1u]; const u32 nx = nd->next;
            if (s_npe[nd->mesh].btag == nd->tag) { *pp = n; pp = &nd->next; keep++; } else npb_free(n);
            n = nx;
        }
        *pp = 0; len = keep; s_npb_st[2]++;
    }
    u32 n;
    if (s_npb_free) { n = s_npb_free; s_npb_free = s_npb[n - 1u].next; } else n = ++s_npb_n;
    s_npb_live++;
    npb_node* nd = &s_npb[n - 1u];
    nd->mesh = mi; nd->tag = tag; nd->next = *head; nd->len = len + 1u; *head = n;
}
static void npb_restart(void)              /* the tags wrapped (~4e9 captures): every list and btag from nothing */
{
    for (u32 i = 0; i < NP_MESH_N; i++) s_npe[i].btag = 0;
    for (u32 i = 0; i < s_vc_n; i++) s_vc[i].bref = 0;
    for (u32 i = 0; i < s_ic_n; i++) s_ic[i].bref = 0;
    s_npb_n = s_npb_free = s_npb_live = 0; s_npb_tag = 0;
}
/* a mesh just captured from these entries' buffers: it owns them until they end */
static void npb_own(np_mesh* me, eng_ic_entry* e, eng_vc_entry* v)
{
    me->btag = 0;
    if (s_npb_live + 2u > NPB_NODES) { s_npb_st[3]++; return; }
    if (s_npb_tag >= 0xFFFFFF00u) npb_restart();
    const u32 tag = ++s_npb_tag, mi = (u32)(me - s_npe);
    npb_link(&e->bref, mi, tag); npb_link(&v->bref, mi, tag);
    me->btag = tag; s_npb_st[0]++;
}
static int s_np_vchit = 1;                 /* PS3_PC_NP_VCHIT=0: meshes captured from pair-memo hits only (before 2026-11-28) */
static int s_np_curval;                    /* PS3_PC_NP_CURVAL=1: array attributes' current values in the mesh key (before 2026-11-28) */
static struct {
    int valid;                            /* the pass below is this list's (its first engine draw) */
    u64 pass_key;
    u32 targets[RSX_BE_MAX_COLOR_TARGETS], n_targets, zslot, tkq, nbumps, bumps[8];
    rsx_dsp_surface sf; rsx_dsp_viewport vpt;
    /* what the backend holds after the list's last draw */
    u32 pipeline; u64 tex_sig; u32 dyn[6]; int dyn_poly, dyn_clamp;
    /* the texture registers' hash, cached per texture generation */
    u32 tgen; u64 tex_hash;
    float xf[8]; int xf_ok, xf_jit;               /* the viewport transform of this list's pass (jitter included) */
    int full;                             /* a kept pass: the first native draw binds targets, viewport, HUD flag, all */
    int hud_v; u32 hud_w;
    const void* last_m;                   /* (drawpath) the material of the list's previous draw when it was a native one */
} s_np;
static u32 s_np_pser;                     /* (pc_draws) counts what s_np's pass was set to */
/* (drawpath, 2026-12-09) PS3_PC_DRAWRUN (default 1; 0 = before): a native draw of the same material as the list's
 * previous native draw, with nothing else changed (no rebuilt fragment block, no recheck, the same pipeline, textures
 * and dynamic-state registers), goes to the backend's draw_run_append: appended to the open merged run of that
 * material (PS3_PC_DMERGE's indirect-count draw, vk_drawrun.inc) with only its transform rows and buffer offsets --
 * no binds, no constant-window search, no recorded Vulkan command. The backend checks its own side and says no
 * (nothing done) when the run is not open: then the draw goes the normal way below. */
static int s_drun = -1;
static u64 s_drun_n[3];   /* appended, tried and refused by the backend, same material but something changed */
/* The passes seen this frame (their lists' first engine draws): a later list on the same pass starts on it. */
#define NP_PASS_N 16384u   /* (M3, 2026-11-29) was 1024 direct-mapped: ~600 live pass keys (double-buffered targets alternate) collided ~150 times a frame, each a list starting on an engine draw */
typedef struct {
    u64 key; u32 frame, surf_gen, zgen;
    u32 targets[RSX_BE_MAX_COLOR_TARGETS], n_targets, zslot, tkq, nbumps, bumps[8];
    rsx_dsp_surface sf; rsx_dsp_viewport vpt; int hud_v; u32 hud_w;
    u64 tsig;   /* (small spoons 7) its own target / depth / stamped slots as they were (np_pass_tsig) */
} np_pass;
/* (small spoons 7) PS3_PC_NP_TSIG (default 1): a kept pass whose own slots still hold the same targets (handle, address,
 * size, format, scale) stays good when the tables moved elsewhere. The Beast stretch (the maintainer 2026-12-01) made or replaced
 * a target every frame: every kept pass went stale each frame, ~220 lists a frame started on an engine draw. */
static int s_np_tsig_on = -1;
static u64 np_pass_tsig(const u32* targets, u32 n, u32 zslot, const u32* bumps, u32 nbumps)
{
    u64 h = 0x84222325CBF29CE4ull ^ ((u64)n << 40) ^ ((u64)nbumps << 48);
    #define TS_MIX(v) do { h ^= (u64)(v); h *= 0x100000001B3ull; h ^= h >> 31; } while (0)
    for (u32 i = 0; i < n && i < RSX_BE_MAX_COLOR_TARGETS; i++) {
        const u32 t = targets[i];
        if (t >= ENG_MAX_SURFACES) { TS_MIX(0xFFFF0000u | t); continue; }
        const eng_surface* e = &g.surfaces[t];
        TS_MIX(t); TS_MIX(e->handle); TS_MIX(e->location); TS_MIX(e->offset); TS_MIX(((u64)e->w << 32) | e->h);
        TS_MIX(e->fmt); TS_MIX(((u32)e->kq << 8) | e->keep);
    }
    if (zslot < ENG_MAX_ZDEPTHS) {
        const eng_zdepth* z = &g.zdepths[zslot];
        TS_MIX(0x5A000000u | zslot); TS_MIX(z->handle); TS_MIX(z->location); TS_MIX(z->offset); TS_MIX(((u64)z->w << 32) | z->h);
    } else TS_MIX(0x5AFFFFFFu);
    for (u32 i = 0; i < nbumps && i < 8u; i++) {
        const u32 t = bumps[i];
        TS_MIX(0xB0000000u | t);
        if (t < ENG_MAX_SURFACES) TS_MIX(g.surfaces[t].handle);
    }
    #undef TS_MIX
    return h ? h : 1u;
}
/* (render spoons 3, 2026-12-05) PS3_PC_NP_PASSHASH (default 1; 0 = before): the table was direct-mapped by
 * (key ^ key >> 32) & 16383, so two live passes in one slot threw each other out 1-3 times EVERY frame on every route
 * at under 7% fill (the census: 28k in the fly run), and each such list started on an engine draw. Now a key is looked
 * for in a window of NPP_WIN slots; a store takes an empty slot of the window or its least recently stored one, and
 * the table doubles (rehashed) instead of throwing out a pass stored in the last 2 frames or past half full. */
static np_pass s_npps_fixed[NP_PASS_N];
static np_pass* s_npps = s_npps_fixed;
static u32 s_npps_n = NP_PASS_N, s_npps_used;
static int s_np_passhash = -1;
#define NPP_WIN 8u
static void np_passhash_init(void)
{
    const char* e = getenv("PS3_PC_NP_PASSHASH"); s_np_passhash = !(e && *e == '0');
    if (s_np_passhash) {
        np_pass* t = (np_pass*)calloc(4096u, sizeof(np_pass));
        if (t) { s_npps = t; s_npps_n = 4096u; } else s_np_passhash = 0;
    }
    fprintf(stderr, "[spoonfix] native pass table (PS3_PC_NP_PASSHASH=%d): %u slots%s\n", s_np_passhash, s_npps_n,
            s_np_passhash ? ", a window of 8, doubles before it throws out a live pass" : ", direct-mapped");
}
static int np_pass_grow(void)
{
    const u32 n2 = s_npps_n * 2u;
    if (n2 > (1u << 18)) return 0;
    np_pass* t = (np_pass*)calloc(n2, sizeof(np_pass));
    if (!t) return 0;
    u32 used = 0;
    for (u32 i = 0; i < s_npps_n; i++) {
        const np_pass* c = &s_npps[i];
        if (!c->key) continue;
        const u32 h = (u32)(c->key ^ (c->key >> 32));
        np_pass* v = NULL;
        for (u32 j = 0; j < NPP_WIN; j++) { np_pass* q = &t[(h + j) & (n2 - 1u)]; if (!q->key) { v = q; break; } if (!v || q->frame < v->frame) v = q; }
        if (!v->key) used++;
        *v = *c;
    }
    if (s_npps != s_npps_fixed) free(s_npps);
    s_npps = t; s_npps_n = n2; s_npps_used = used; s_nsp.pass_grow++;
    return 1;
}
/* The pass slot for a key: found (any mode), or (make) the slot to store it in; NULL = not found (window mode). Old
 * mode: the key's one slot, whatever it holds (the callers compare the key). */
static np_pass* np_pass_slot(u64 key, int make)
{
    if (__builtin_expect(s_np_passhash < 0, 0)) np_passhash_init();
    const u32 h = (u32)(key ^ (key >> 32));
    if (!s_np_passhash) {
        np_pass* c = &s_npps[h & (NP_PASS_N - 1u)];
        if (make && c->key && c->key != key) { s_nsp.pass_ev++; if (c->frame + 30u >= g.frames) s_nsp.pass_hot++; }
        return c;
    }
    for (;;) {
        const u32 m = s_npps_n - 1u;
        np_pass* v = NULL;
        for (u32 i = 0; i < NPP_WIN; i++) {
            np_pass* c = &s_npps[(h + i) & m];
            if (c->key == key) return c;
            if (!make) continue;
            if (!c->key) { if (!v || v->key) v = c; }
            else if (!v || (v->key && c->frame < v->frame)) v = c;
        }
        if (!make) return NULL;
        if (v->key && (v->frame + 2u >= g.frames || s_npps_used >= s_npps_n / 2u) && np_pass_grow()) continue;
        if (v->key) { s_nsp.pass_ev++; if (v->frame + 30u >= g.frames) s_nsp.pass_hot++; } else s_npps_used++;
        memset(v, 0, sizeof *v);
        return v;
    }
}
static u64 s_nppn[8];   /* [6] passes kept good by their own slots (tables moved elsewhere) */   /* lists started on a kept pass, lists whose first draw went to the engine, kept passes stored */
/* native draws, declined: off/pass/conditions, material missing, material stale, mesh missing, mesh stale;
 * captures: materials, meshes, refused */
static u64 s_npn[12];
static u64 s_nprf[5];   /* (M3 diag) material captures refused, by reason */
/* the play log: how many draws went the engine's way so far, by reason: [0] pass or conditions, [1] no material yet, [2] material stale,
 * [3] no mesh yet, [4] mesh stale (any thread; a race costs a count) */
void rsx_pcr_native_declined(unsigned long long o[5]) { for (int i = 0; i < 5; i++) o[i] = __atomic_load_n(&s_npn[i], __ATOMIC_RELAXED); }
static int s_ntv_site[16]; static u64 s_ntv_cnt[16]; static u32 s_ntv_n;   /* textures not ok: by site */

/* PS3_PC_NATIVE_STATS=1: rdtsc per stage of a native draw ([pcr-native] stages line): 0 keys+material, 1 mesh key+proof,
 * 2 prep (programs, fp block, xf, depth), 3 pipeline+textures, 4 constants (vs range + ps), 5 dynamic state, 6 draw call,
 * 7 after; 8 list ops applied (rsx_pcr_lists.c), 9 engine draws of lists */
int g_np_stats = -1;
u64 g_nst[12], g_nst_n;
u64 g_nsk[16];   /* (skin-store) the same stages for skinned draws alone (0-7), 8 their number, 9 set_skin, 10-12 skinned lists: whole, number, pick-up */
#define NPT(k) do { if (__builtin_expect(g_np_stats > 0, 0)) { const u64 _t = __builtin_ia32_rdtsc(); g_nst[k] += _t - _np_t; if (skin) g_nsk[k] += _t - _np_t; _np_t = _t; } } while (0)
static inline int np_on(void) { return (rsx_pcr_mask() & 12) == 12 && s_dl_on > 0 && s_fd_on > 0; }
static int np_init(void)
{
    static int done;
    if (done) return s_npm && s_npe;
    done = 1;
    { const char* e = getenv("PS3_PC_NP_GROW"); s_np_grow = !(e && *e == '0'); }
    if (s_np_grow) {   /* (render spoons 4) start: a 1/256 share of RAM (16 GB -> 32,768); cap: 1/32 (at most 1M) */
        const u64 ram = eng_ram_bytes();
        s_npm_n = eng_pow2_floor(ram / 256u / sizeof(np_mat), NP_MAT_N, 1u << 20);
        s_npm_cap = eng_pow2_floor(ram / 32u / sizeof(np_mat), s_npm_n, 1u << 20);
    }
    s_npmc = (np_mat**)calloc(s_npm_cap / NPM_CHUNK + 2u, sizeof(np_mat*));
    s_npm = s_npmc ? (s_npmc[0] = (np_mat*)calloc(NPM_CHUNK, sizeof(np_mat))) : NULL;   /* also the "on" mark */
    s_npmi = (u32*)calloc(s_npm_n, sizeof(u32));
    s_npe = (np_mesh*)calloc(NP_MESH_N, sizeof(np_mesh));
    s_npmk = (u64*)calloc(s_npm_n, sizeof(u64)); s_npek = (u64*)calloc(NP_MESH_N, sizeof(u64));
    if (!s_npmi) { free(s_npm); s_npm = NULL; }
    { const char* e = getenv("PS3_PC_NP_VCHIT"); s_np_vchit = !(e && *e == '0'); }
    { const char* e = getenv("PS3_PC_NP_CURVAL"); s_np_curval = e && *e == '1'; }
    if (!s_npmk || !s_npek) { free(s_npm); free(s_npe); s_npm = NULL; s_npe = NULL; }
    npb_init();
    fprintf(stderr, "[pcr-native] native executor: %s (materials %u x %.1f KB, meshes %u, %u-way)\n",
            s_npm && s_npe ? "on" : "NO MEMORY: off", s_npm_n, sizeof(np_mat) / 1024.0, NP_MESH_N, NP_WAYS);
    fprintf(stderr, "[spoonfix] native materials (PS3_PC_NP_GROW=%d): %u to start, grow to %u (%.0f MB) when a store would "
            "throw out one drawn in the last 30 frames\n", s_np_grow, s_npm_n, s_npm_cap, (double)s_npm_cap * sizeof(np_mat) / 1048576.0);
    return s_npm && s_npe;
}
/* (hitch20) At each present of the title: the executor's tables are made there and their pages touched, 1 MB a frame, not by
 * the first frame of the world (each page's first touch is a fault and 4 KB of zeroing, thousands of them in that one
 * frame). The drawing thread owns the tables, so nothing else can be writing them. PS3_PC_NP_AHEAD=0: at first use. */
static void np_ahead(void)
{
    static int st;                                  /* 0 the title runs, 1 touching, 2 done */
    static u32 at, part;
    static u64 bytes;
    if (__builtin_expect(st == 2, 1)) return;
    if (!st) {
        const char* e = getenv("PS3_PC_NP_AHEAD");
        if ((e && *e == '0') || g.guest_draws >= 600u) { st = 2; return; }
        if (g.frames < 90u || !np_on()) return;
        if (!np_init()) { st = 2; return; }
        st = 1;
        return;
    }
    if (g.guest_draws >= 600u) { st = 2; return; }
    for (u32 left = 1u << 20; left;) {
        const struct { const void* p; size_t n; } t[] = {
            { s_npe, NP_MESH_N * sizeof(np_mesh) }, { s_npm, NPM_CHUNK * sizeof(np_mat) }, { s_npek, NP_MESH_N * sizeof(u64) },
            { s_npmk, s_npm_n * sizeof(u64) }, { s_npmi, s_npm_n * sizeof(u32) }, { s_npb, (NPB_NODES / 8u) * sizeof(npb_node) } };   /* (its nodes go in order) */
        if (part >= sizeof t / sizeof t[0]) {
            st = 2;
            fprintf(stderr, "[ahead] the native executor's tables are ready: %.1f MB touched (PS3_PC_NP_AHEAD)\n", (double)bytes / 1048576.0);
            return;
        }
        if (!t[part].p || at >= t[part].n) { part++; at = 0; continue; }
        volatile u8* const q = (volatile u8*)t[part].p + at;
        *q = *q;
        at += 4096u; bytes += 4096u; left -= 4096u;
    }
}
static inline u64 np_mix(u64 h, u64 v) { return eng_vc_mix(h, v); }
static u64 np_regs_hash(u64 h, u32 m0, u32 m1)
{
    const u32* R = g.rsx.regs;
    for (u32 m = m0; m <= m1; m += 8u) h = np_mix(h, ((u64)R[m >> 2] << 32) | R[(m >> 2) + 1u]);
    return h;
}
/* The pass: every register a draw's parts read except the ones a job writes (texture units, stencil, polygon
 * offset, vertex and index arrays): the surface, DMA contexts, viewport, programs, pipeline-only state and the
 * rest of the render state. */
/* (M3 step 1b, 2026-11-29) PS3_PC_NP_FPSTRUCT (default 1): a pass names its fragment program by STRUCTURE (the memo's
 * structural hash + size), not by the address 0x08E4 the game re-uploads programs to every frame (D3): ~160 lists a
 * frame started on an engine draw only because their pass key moved. The material takes a moved program of the same
 * structure (its constants are the new entry's; the fragment block follows the entry's fill), and each native draw
 * checks the list's current program against the material's (same entry and fill, or the same structure taken over).
 * 0 = the address, as before. */
static int s_np_fps = -1;
static const eng_fp_memo* s_np_fpl;   /* the program of the list being run, looked up at its start */
static u32 s_np_fpl_reg, s_np_fpl_loc, s_np_fpl_fill;
static u64 s_np_fpl_moves, s_np_fpl_mv0;   /* program register changes inside lists */
static void np_fp_track(void)
{
    s_np_fpl_reg = rsx_dsp_reg(&g.rsx, 0x08E4); s_np_fpl_loc = rsx_dsp_reg(&g.rsx, 0x1EA0);
    s_np_fpl = s_np_fpl_reg ? eng_fp_current() : NULL; s_np_fpl_fill = s_np_fpl ? s_np_fpl->fill : 0u;
}
static u32 np_fp_ident(void)
{
    if (__builtin_expect(s_np_fps < 0, 0)) { const char* e = getenv("PS3_PC_NP_FPSTRUCT"); s_np_fps = e && *e ? atoi(e) : 1;
        fprintf(stderr, "[pcr-native] fragment programs in the pass key by %s (PS3_PC_NP_FPSTRUCT)\n", s_np_fps ? "structure" : "address"); }
    const u32 raw = rsx_dsp_reg(&g.rsx, 0x08E4);
    if (!s_np_fps || !raw) return raw;
    np_fp_track();
    if (!s_np_fpl) return raw;
    const u64 h = s_np_fpl->structural ^ ((u64)s_np_fpl->size * 0x9E3779B97F4A7C15ull);
    return (u32)(h ^ (h >> 32)) | 0x80000000u;
}
static u64 np_pass_key(void)
{
    u64 h = 0x1F83D9ABFB41BD6Bull;
    h = np_regs_hash(h, 0x0180, 0x01BC); h = np_regs_hash(h, 0x0200, 0x022C); h = np_regs_hash(h, 0x0280, 0x028C);
    h = np_regs_hash(h, 0x0300, 0x0320);                 /* alpha, blend, colour mask (0x0328.. is the job's stencil: the material key's) */
    h = np_regs_hash(h, 0x0340, 0x034C); h = np_regs_hash(h, 0x0360, 0x0374);
    h = np_regs_hash(h, 0x0A00, 0x0A3C); h = np_regs_hash(h, 0x0A6C, 0x0A74);
    h = np_mix(h, ((u64)np_fp_ident() << 32) | rsx_dsp_reg(&g.rsx, 0x1EA0));
    h = np_mix(h, ((u64)rsx_dsp_reg(&g.rsx, 0x1D60) << 32) | rsx_dsp_reg(&g.rsx, 0x1FEC));
    h = np_mix(h, ((u64)rsx_dsp_reg(&g.rsx, 0x1478) << 32) | rsx_dsp_reg(&g.rsx, 0x1D78));
    h = np_mix(h, ((u64)rsx_dsp_reg(&g.rsx, 0x183C) << 32) | rsx_dsp_reg(&g.rsx, 0x1834));   /* (0x1830: the material key's) */
     /* (not vp_gen: it moves every frame; a material checks its programs by content) */
    return h ? h : 1u;
}
static u64 np_tex_hash(void)
{
    if (s_np.tgen == g_rsx_dsp_tex_gen && s_np.tex_hash) return s_np.tex_hash;
    u64 h = 0x6A09E667F3BCC908ull;
    h = np_regs_hash(h, 0x1A00, 0x1BF8); h = np_regs_hash(h, 0x1840, 0x1878);
    h = np_regs_hash(h, 0x0900, 0x0978);
    if (g_rsx_dbounds_native) h = np_mix(h, ((u64)g.rsx.regs[0x0380u >> 2] << 32) | g.rsx.regs[0x038Cu >> 2]);   /* (M3) bounds: per draw */
    else h = np_regs_hash(h, 0x0380, 0x0388);
    s_np.tgen = g_rsx_dsp_tex_gen; s_np.tex_hash = h ? h : 1u;
    return s_np.tex_hash;
}
/* the render state the job writes: stencil (0x0330..0x033C, 0x0350..0x035C), polygon offset (0x0A68..0x0A7C) */
static u64 np_rs_hash(void)
{
    u64 h = 0x3C6EF372FE94F82Bull;
    h = np_regs_hash(h, 0x0328, 0x0328); h = np_mix(h, rsx_dsp_reg(&g.rsx, 0x1830)); h = np_regs_hash(h, 0x0330, 0x0348); h = np_regs_hash(h, 0x0350, 0x0360);   /* (M3) 0x0330..0x034C, 0x0350..0x0364 */ h = np_regs_hash(h, 0x0A68, 0x0A78);
    return h;
}
extern int g_npk_on; extern u64 g_npk_h; u64 rsx_pcr_npk_full(const u32* R);
static u64 s_npk_bad[2];   /* PS3_PC_NPK=2: draws checked, kept key part != the full one */
static inline u64 np_mat_key(void)
{
    if (g_npk_on > 0) {   /* (PS3_PC_NPK, rsx_pcr_lists.c) the register part kept as the list writes it */
        if (__builtin_expect(g_npk_on == 2, 0)) {
            s_npk_bad[0]++;
            if (rsx_pcr_npk_full(g.rsx.regs) != g_npk_h) {
                if (s_npk_bad[1]++ < 8u) fprintf(stderr, "[pcr-native] PS3_PC_NPK=2: kept material key differs from the full one (frame %u)\n", g.frames);
                g_npk_h = rsx_pcr_npk_full(g.rsx.regs);
            }
            if (!(s_npk_bad[0] & 0xFFFFFu)) fprintf(stderr, "[pcr-native] PS3_PC_NPK=2: %llu draws checked, %llu differ\n",
                                                    (unsigned long long)s_npk_bad[0], (unsigned long long)s_npk_bad[1]);
        }
        const u64 k = np_mix(s_np.pass_key, g_npk_h); return k ? k : 1u;
    }
    const u64 k = np_mix(np_mix(s_np.pass_key, np_tex_hash()), np_rs_hash()); return k ? k : 1u;
}
static u64 np_mesh_key(const rsx_vertex_layout_plan* lay, u32 ix_off, u32 ix_fmt, u32 nidx)
{
    const u32* R = g.rsx.regs;
    u64 h = np_mix(0x510E527FADE682D1ull, ((u64)lay->mask << 32) | ((u64)lay->stride << 8) | lay->count);
    h = np_mix(h, ((u64)ix_off << 32) | ix_fmt);
    h = np_mix(h, ((u64)nidx << 32) | R[0x173Cu >> 2]);
    h = np_mix(h, ((u64)R[0x1738u >> 2] << 32) | R[0x1FC0u >> 2]);
    h = np_mix(h, ((u64)R[0x1DACu >> 2] << 32) | R[0x1DB0u >> 2]);
    for (u32 s = 0; s < lay->count; s++) {
        const u32 a = lay->attrs[s] & 15u;
        const u32 fmt = R[(0x1740u >> 2) + a];
        h = np_mix(h, ((u64)fmt << 32) | R[(0x1680u >> 2) + a]);
        /* (motion, 2026-11-28) the current value only for an attribute without an array (size 0): it is then the data.
         * An array attribute never reads it, and the game rewrites those values per object every frame: hashing
         * them made ~80% of the ~900 mesh misses a frame while moving (test-1128 fly/spin route, [pcr-miss]).
         * PS3_PC_NP_CURVAL=1: hashed for every attribute (before). */
        if (!((fmt >> 4) & 15u) || s_np_curval) {
            const u32* d = &R[(0x1C00u >> 2) + a * 4u];
            h = np_mix(h, ((u64)d[0] << 32) | d[1]); h = np_mix(h, ((u64)d[2] << 32) | d[3]);
        }
    }
    return h ? h : 1u;
}
static u64 np_tex_sig(const u32* t, const rsx_be_sampler_desc* s, u32 mask)
{
    u64 h = np_mix(0x9B05688C2B3E6C1Full, mask);
    for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++) if (mask >> u & 1u) {
        h = np_mix(h, t[u]);
        u64 sw[(sizeof(rsx_be_sampler_desc) + 7) / 8] = { 0 };
        memcpy(sw, &s[u], sizeof s[u]);
        for (u32 q = 0; q < sizeof sw / 8; q++) h = np_mix(h, sw[q]);
    }
    return h;
}
/* (render spoons 4) twice the buckets: each old bucket's (at most 4) entries go to the two new buckets it splits into */
static int np_mat_grow(void)
{
    const u32 n2 = s_npm_n * 2u;
    u32* i2 = (u32*)calloc(n2, sizeof(u32));
    u64* k2 = (u64*)calloc(n2, sizeof(u64));
    if (!i2 || !k2) { free(i2); free(k2); s_npm_cap = s_npm_n; return 0; }
    const u64 t0 = ps3_ft_now();
    for (u32 i = 0; i < s_npm_n; i++) {
        const u64 key = s_npmk[i];
        if (!key) continue;
        const u32 b = (u32)(key ^ (key >> 31)) & (n2 - NP_WAYS);
        u32 w = 0; while (w < NP_WAYS && k2[b + w]) w++;
        if (w == NP_WAYS) continue;   /* cannot happen (see above); its pool entry is simply not reused */
        k2[b + w] = key; i2[b + w] = s_npmi[i];
    }
    free(s_npmi); free(s_npmk);
    s_npmi = i2; s_npmk = k2; s_npm_n = n2; s_nsp.mat_grow++;
    { static int n = 0; if (PS3_LOG_FIRST(n, 8))
        fprintf(stderr, "[spoonfix] native materials: %u -> %u (frame %u, %.2f ms)\n", n2 / 2u, n2, g.frames, (double)(ps3_ft_now() - t0) / 1e6); }
    return 1;
}
static inline np_mat* np_mat_slot(u64 key, int make)
{
    for (;;) {
        const u32 b = (u32)(key ^ (key >> 31)) & (s_npm_n - NP_WAYS);
        const u64* k = &s_npmk[b];
        for (u32 w = 0; w < NP_WAYS; w++) if (k[w] == key) return npm_at(s_npmi[b + w]);
        if (!make) return NULL;
        u32 v = 0;
        for (u32 w = 0; w < NP_WAYS; w++) { if (!k[w]) { v = w; break; } if (npm_at(s_npmi[b + w])->frame < npm_at(s_npmi[b + v])->frame) v = w; }
        if (k[v]) {
            const int hot = npm_at(s_npmi[b + v])->frame + 30u >= g.frames;
            /* grow only past half full: a hot victim in an emptier table is a bucket conflict, and a rehash of
             * 65k materials is a ~20 ms stop of its own */
            if (hot && s_np_grow > 0 && s_npm_used >= s_npm_n / 2u && s_npm_n < s_npm_cap && np_mat_grow()) continue;
            s_nsp.mat_ev++; if (hot) s_nsp.mat_hot++;
        } else {
            const u32 ni = npm_new();
            if (ni == ~0u) { free(s_npm_spare.fpb); memset(&s_npm_spare, 0, sizeof s_npm_spare); return &s_npm_spare; }
            s_npmi[b + v] = ni; s_npm_used++;
        }
        s_npmk[b + v] = key;
        return npm_at(s_npmi[b + v]);
    }
}
static inline np_mesh* np_mesh_slot(u64 key, int make)
{
    const u32 b = (u32)(key ^ (key >> 29)) & (NP_MESH_N - NP_WAYS);
    const u64* k = &s_npek[b];
    for (u32 w = 0; w < NP_WAYS; w++) if (k[w] == key) return &s_npe[b + w];
    if (!make) return NULL;
    u32 v = 0;
    for (u32 w = 0; w < NP_WAYS; w++) { if (!k[w]) { v = w; break; } if (s_npe[b + w].frame < s_npe[b + v].frame) v = w; }
    s_npek[b + v] = key;
    return &s_npe[b + v];
}
/* the mesh's buffers still the caches' and its bytes unwritten */
/* ---- (M1, 2026-11-28) renderer-owned meshes (pc-port-design M1; PS3_PC_NP_OWN=0: off) -------------------------
 * PS3 design replaced: a mesh in guest memory proven unchanged on every draw (a write-tracking query per span).
 * PC design: a captured mesh is OWNED -- its pages are marked in rsx_wtrack (g_rsx_wt_owned) and every later write
 * to one of them is pushed into a dirty ring by the writing thread; this thread drains the ring at every list start
 * and drops the meshes on those pages. A draw of an owned mesh checks one generation, not its pages. The game's
 * writes reach the ring before the commands that draw after them (a write faults before it lands). */
static int s_np_own = -1;
static u32 s_own_gen = 1, s_own_tail;
#define NPO_PAGES (1u << 20)
#define NPO_NODES (1u << 20)
typedef struct { u32 mesh, next; u64 key; } npo_node;
static u32* s_npo_head;                    /* page -> node index + 1 (valid when s_npo_hgen[page] == s_own_gen) */
static u32* s_npo_hgen;
static npo_node* s_npo; static u32 s_npo_n;
static u64 s_npo_st[7];                    /* meshes owned, pages dirtied, meshes dropped, overflows / resets, owned draws, proven draws */
static int npo_init(void)
{
    if (s_np_own >= 0) return s_np_own;
    const char* e = getenv("PS3_PC_NP_OWN"); s_np_own = (e && *e) ? atoi(e) : 1;
    if (s_np_own) {
        s_npo_head = (u32*)calloc(NPO_PAGES, sizeof(u32)); s_npo = (npo_node*)calloc(NPO_NODES, sizeof(npo_node));
        s_npo_hgen = (u32*)calloc(NPO_PAGES, sizeof(u32));
        if (!s_npo_head || !s_npo || !s_npo_hgen || !g_rsx_wt_base) { s_np_own = 0; }
        s_npo_n = 0; s_own_tail = __atomic_load_n(&g_rsx_wt_dirty_head, __ATOMIC_ACQUIRE);
    }
    fprintf(stderr, "[pcr-own] renderer-owned meshes (PS3_PC_NP_OWN): %s\n", s_np_own ? "on" : "off");
    return s_np_own;
}
static void npo_reset(void)                /* everything unowned: the pages, the map, the meshes (by generation) */
{
    /* O(1): a new generation; page heads of an older one read as empty (owned bits left set only cost a ring push) */
    s_npo_n = 0; s_own_gen++; if (!s_own_gen) s_own_gen = 1;
    s_npo_st[3]++;
}
/* the writes since the last drain: the meshes on those pages are no longer owned */
static void npo_drain(void)
{
    const u32 head = __atomic_load_n(&g_rsx_wt_dirty_head, __ATOMIC_ACQUIRE);
    if (head == s_own_tail) return;
    if (head - s_own_tail > RSX_WT_DIRTY_N) { npo_reset(); s_own_tail = head; return; }
    for (; s_own_tail != head; s_own_tail++) {
        const u32 v = rsx_wt_dirty_take(s_own_tail);
        if (!v) { npo_reset(); s_own_tail = head; return; }   /* a writer stalled mid-push: be safe */
        const u32 P = v - 1u;
        if (P >= NPO_PAGES) continue;
        s_npo_st[1]++;
        if (s_npo_hgen[P] != s_own_gen) { __atomic_store_n(&g_rsx_wt_owned[P], 0, __ATOMIC_RELAXED); continue; }
        for (u32 n = s_npo_head[P]; n; n = s_npo[n - 1u].next) {
            if (s_npo[n - 1u].mesh & 0x80000000u) {   /* (pc_draws_mats.inc) a texture */
                eng_texture* e = &g.textures[s_npo[n - 1u].mesh & 0x7FFFFFFFu];
                if (e->ver == (u32)s_npo[n - 1u].key && e->own == s_own_gen) { e->own = 0; s_npo_st[6]++; }
                continue;
            }
            np_mesh* me = &s_npe[s_npo[n - 1u].mesh];
            if (me->key == s_npo[n - 1u].key && me->own == s_own_gen) { me->own = 0; s_npo_st[2]++; }
        }
        s_npo_head[P] = 0;
        __atomic_store_n(&g_rsx_wt_owned[P], 0, __ATOMIC_RELAXED);
    }
}
/* own a mesh just proven: its pages report writes from now on */
static void npo_own(np_mesh* me)
{
    if (s_np_own <= 0) return;
    const uintptr_t base = g_rsx_wt_base;
    u32 need = 0;
    for (u32 k = 0; k < me->nspan; k++) {
        const uintptr_t a = (uintptr_t)me->span[k];
        if (!me->len[k] || a < base) return;
        need += (u32)(((a - base + me->len[k] - 1u) >> 12) - ((a - base) >> 12) + 1u);
    }
    if (s_npo_n + need > NPO_NODES) npo_reset();
    if (s_npo_n + need > NPO_NODES) return;
    const u32 mi = (u32)(me - s_npe);
    for (u32 k = 0; k < me->nspan; k++) {
        const uintptr_t a = (uintptr_t)me->span[k] - base;
        for (u32 P = (u32)(a >> 12); P <= (u32)((a + me->len[k] - 1u) >> 12) && P < NPO_PAGES; P++) {
            if (s_npo_hgen[P] != s_own_gen) { s_npo_hgen[P] = s_own_gen; s_npo_head[P] = 0; }
            npo_node* nd = &s_npo[s_npo_n++];
            nd->mesh = mi; nd->key = me->key; nd->next = s_npo_head[P]; s_npo_head[P] = s_npo_n;
            __atomic_store_n(&g_rsx_wt_owned[P], 1, __ATOMIC_SEQ_CST);
        }
    }
    /* a write that landed between the proof and the marks above: prove again once (the next draw) */
    u64 st = 0; int ok = 1;
    for (u32 k = 0; k < me->nidx_runs && ok; k++) ok = rsx_wt_query(me->span[k], me->len[k], &st);
    if (!ok || st != me->st_i) return;
    st = 0;
    for (u32 k = me->nidx_runs; k < me->nspan && ok; k++) ok = rsx_wt_query(me->span[k], me->len[k], &st);
    if (!ok || st != me->st_v) return;
    me->own = s_own_gen;
    s_npo_st[0]++;
}
/* the mesh's buffers still its cache entries' (before M1 step 2, and PS3_PC_NP_OWNBUF=2's check) */
static int np_mesh_bufs_old(const np_mesh* me)
{
    const eng_ic_entry* e = me->ic; const eng_vc_entry* v = me->vc;
    if (__builtin_expect(s_np_ownbuf == 2, 0)) {   /* the check: the entries where a prune moved them */
        if (e->key != me->ic_key) {
            e = NULL;
            for (u32 p = (u32)(me->ic_key ^ (me->ic_key >> 32)) & (s_ic_mask), k = 0; k < 32u; k++, p = (p + 1) & (s_ic_mask))
                if (s_ic[p].key == me->ic_key) { e = &s_ic[p]; break; }
            if (!e) return 0;
        }
        if (v->key != me->vc_key) {
            v = NULL;
            for (u32 p = (u32)(me->vc_key ^ (me->vc_key >> 32)) & (s_vc_mask), k = 0; k < 32u; k++, p = (p + 1) & (s_vc_mask))
                if (s_vc[p].key == me->vc_key) { v = &s_vc[p]; break; }
            if (!v) return 0;
        }
    }
    return e->key == me->ic_key && e->ibuf == me->ibuf && v->key == me->vc_key && v->vbuf == me->vbuf && e->wt_ok && v->wt_ok;
}
static int np_mesh_ok(const np_mesh* me)
{
    if (s_np_ownbuf > 0) {   /* (M1 step 2) its buffers: the mesh's own btag */
        if (__builtin_expect(s_np_ownbuf == 2, 0)) {
            const int old = np_mesh_bufs_old(me);
            if (me->btag && !old) {
                if (++s_npb_st[4] <= 10u) fprintf(stderr, "[pcr-ownbuf] CHECK: mesh %016llx holds its buffers, the cache entries say not (a missed notice)\n", (unsigned long long)me->key);
                return 0;
            }
            if (!me->btag && old) s_npb_st[5]++;
        }
        if (!me->btag) return 0;
    } else if (!np_mesh_bufs_old(me)) return 0;
    if (rsx_wt_mode_fast() != 1) return 0;
    if (me->own && me->own == s_own_gen) {   /* (M1) owned: its pages report writes */
        s_npo_st[4]++;
        if (__builtin_expect(s_np_own == 2, 0)) {   /* PS3_PC_NP_OWN=2: the old proof too; a failure = a write the ring missed */
            u64 sc = 0; int ok = 1;
            for (u32 k = 0; k < me->nidx_runs && ok; k++) ok = rsx_wt_query(me->span[k], me->len[k], &sc);
            if (ok && sc != me->st_i) ok = 0;
            sc = 0;
            for (u32 k = me->nidx_runs; k < me->nspan && ok; k++) ok = rsx_wt_query(me->span[k], me->len[k], &sc);
            if (ok && sc != me->st_v) ok = 0;
            static u64 chk, bad; chk++;
            if (!ok) { bad++; if (bad <= 10u) fprintf(stderr, "[pcr-own] CHECK: owned mesh %016llx failed its page proof (a write the ring missed)\n", (unsigned long long)me->key); return 0; }
            if (!(chk & 0xFFFFFu)) fprintf(stderr, "[pcr-own] CHECK: %llu owned draws proven again, %llu failed\n", (unsigned long long)chk, (unsigned long long)bad);
        }
        return 1;
    }
    s_npo_st[5]++;
    u64 st = 0;
    for (u32 k = 0; k < me->nidx_runs; k++) if (!rsx_wt_query(me->span[k], me->len[k], &st)) return 0;
    if (st != me->st_i) return 0;
    st = 0;
    for (u32 k = me->nidx_runs; k < me->nspan; k++) if (!rsx_wt_query(me->span[k], me->len[k], &st)) return 0;
    return st == me->st_v;
}

/* (M3) two constant blocks the same by content (verify: entries of the 8-slot memo come and go, so pointers differ
 * for the same program) */
static int np_fpc_same(const rsx_fp_constant_block* a, const rsx_fp_constant_block* b)
{
    if (a == b) return 1;
    if (!a || !b || a->count != b->count) return 0;
    return !memcmp(a->values, b->values, (size_t)a->count * 16u);
}
/* PS3_PC_NATIVE_VERIFY=1 (check mode): every draw the executor would take is planned -- what it would bind and
 * draw -- and then drawn by the engine, whose finished draw is compared with the plan field by field
 * ([pcr-verify] lines: the first differences in full, counts every 600 frames). Renders as the engine does. */
static int s_npv = -1;
static struct {
    int armed;
    u64 mkey, ekey, tex_sig;
    u32 pipeline, tex_mask, vbuf, vcount, stride, ibuf, icount, vpc_lo, vpc_n, fbf, n_targets, zslot;
    int pipe_fixed;
    const rsx_fp_constant_block* fpc;
    rsx_be_render_state rs;
    u32 targets[RSX_BE_MAX_COLOR_TARGETS];
} s_npp;
enum { NPV_CHECKED, NPV_DROPPED, NPV_PIPE, NPV_TEX, NPV_VBUF, NPV_VCOUNT, NPV_IBUF, NPV_ICOUNT, NPV_STRIDE, NPV_VPC,
       NPV_FPC, NPV_RS, NPV_TARGETS, NPV_VIEWPORT, NPV_BAD, NPV_N };
static u64 s_npvn[NPV_N];
static void np_verify_check(void)
{
    s_npp.armed = 0;
    s_npvn[NPV_CHECKED]++;
    char w[260]; int wp = 0; w[0] = 0; int bad = 0;
#define NPV(c, k, name) do { if (c) { s_npvn[k]++; bad = 1; if (wp < (int)sizeof w - 24) wp += snprintf(w + wp, sizeof w - (size_t)wp, " %s", name); } } while (0)
    if (!s_dl.valid || s_dl.frame != g.frames) {
        NPV(1, NPV_DROPPED, "engine-dropped-or-invalid");
    } else {
        NPV(s_dl.pipeline != s_npp.pipeline || s_dl.pipe_fixed != s_npp.pipe_fixed, NPV_PIPE, "pipeline");
        NPV(np_tex_sig(s_dl.textures, s_dl.samplers, s_dl.tex_mask) != s_npp.tex_sig || s_dl.tex_mask != s_npp.tex_mask, NPV_TEX, "textures");
        NPV(dc.vbuf != s_npp.vbuf, NPV_VBUF, "vbuf");
        NPV(dc.n_verts != s_npp.vcount, NPV_VCOUNT, "vcount");
        NPV(!s_ic_cur || s_ic_cur->ibuf != s_npp.ibuf, NPV_IBUF, "ibuf");
        NPV(!s_ic_cur || s_ic_cur->n_draw != s_npp.icount, NPV_ICOUNT, "icount");
        NPV(s_dl.layout.stride != s_npp.stride, NPV_STRIDE, "stride");
        NPV(g.vpc_lo != s_npp.vpc_lo || g.vpc_n != s_npp.vpc_n, NPV_VPC, "vp-constant-range");
        NPV(!np_fpc_same(s_dl.fp_constants, s_npp.fpc) || s_dl.fbf_applied != s_npp.fbf, NPV_FPC, "fp-block");
        NPV(memcmp(&s_dl.rs, &s_npp.rs, sizeof s_npp.rs) != 0, NPV_RS, "render-state");
        NPV(s_dl.n_targets != s_npp.n_targets || s_dl.zslot != s_npp.zslot ||
            memcmp(s_dl.targets, s_npp.targets, sizeof s_npp.targets) != 0, NPV_TARGETS, "targets");
        NPV(memcmp(&s_dl.vpt, &s_np.vpt, sizeof s_np.vpt) != 0 || memcmp(&s_dl.sf, &s_np.sf, sizeof s_np.sf) != 0, NPV_VIEWPORT, "viewport/surface");
    }
#undef NPV
    if (bad) {
        s_npvn[NPV_BAD]++;
        static u32 n;
        if (n++ < 60u || !(n & 4095u))
            fprintf(stderr, "[pcr-verify] #%u frame %u: native plan differs from the engine:%s (material %016llx mesh %016llx;"
                            " plan pipe %u vbuf %u/%u ibuf %u/%u | engine pipe %u vbuf %u/%u ibuf %u/%u)\n", n, g.frames, w,
                    (unsigned long long)s_npp.mkey, (unsigned long long)s_npp.ekey, s_npp.pipeline, s_npp.vbuf, s_npp.vcount,
                    s_npp.ibuf, s_npp.icount, s_dl.pipeline, dc.vbuf, dc.n_verts, s_ic_cur ? s_ic_cur->ibuf : 0u,
                    s_ic_cur ? s_ic_cur->n_draw : 0u);
    }
}

/* PS3_PC_NATIVE_MISSLOG=1 (diagnostic, 2026-11-28): why ~86 materials and ~20 passes a frame are new every frame on
 * a test save (each such draw takes the engine's whole way, ~8 us). At a draw declined for a missing pass or
 * material, the registers its keys read are kept per position (the list's place in the frame, the draw's place in
 * the list); when the same position is declined again in a later frame, every key register that differs is counted.
 * [pcr-miss] every 600 frames: the registers that changed most at those positions, with an example old -> new, and
 * the positions declined again with NO key register changed (an eviction, not a key change). */
#define NML_N 2048u
#define NML_R 384u
static int s_nml = -1;
static u16 s_nml_reg[NML_R]; static u32 s_nml_nr;
typedef struct { u32 pos, frame, kind; u32 v[NML_R]; } nml_slot;
static nml_slot* s_nmls;
static u32 s_nml_list, s_nml_draw, s_nml_frame;
static u32 s_nml_cnt[NML_R], s_nml_old[NML_R], s_nml_new[NML_R];
static u64 s_nml_n[4];   /* positions compared, with no key change, pass misses, material misses */
static void nml_add(u32 m0, u32 m1) { for (u32 m = m0; m <= m1 && s_nml_nr < NML_R; m += 4u) s_nml_reg[s_nml_nr++] = (u16)m; }
static int nml_init(void)
{
    if (s_nml >= 0) return s_nml;
    const char* e = getenv("PS3_PC_NATIVE_MISSLOG"); s_nml = e && *e == '1';
    if (!s_nml) return 0;
    /* pass (np_pass_key: each np_regs_hash range reads m0 .. m1 + 4) */
    nml_add(0x0180, 0x01C0); nml_add(0x0200, 0x0230); nml_add(0x0280, 0x0290); nml_add(0x0300, 0x0330 - 4);
    nml_add(0x0340, 0x0350 - 4); nml_add(0x0360, 0x0378); nml_add(0x0A00, 0x0A40); nml_add(0x0A6C, 0x0A78);
    nml_add(0x08E4, 0x08E4); nml_add(0x1EA0, 0x1EA0); nml_add(0x1D60, 0x1D60); nml_add(0x1FEC, 0x1FEC);
    nml_add(0x1478, 0x1478); nml_add(0x1D78, 0x1D78); nml_add(0x1830, 0x1834); nml_add(0x183C, 0x183C);
    /* material: textures (np_tex_hash) and the job's render state (np_rs_hash) */
    nml_add(0x1A00, 0x1BFC); nml_add(0x1840, 0x187C); nml_add(0x0900, 0x097C); nml_add(0x0380, 0x038C);
    nml_add(0x0330, 0x033C); nml_add(0x0350, 0x035C); nml_add(0x0A68, 0x0A7C);
    s_nmls = (nml_slot*)calloc(NML_N, sizeof(nml_slot));
    if (!s_nmls) s_nml = 0;
    fprintf(stderr, "[pcr-miss] diagnostic on: %u key registers kept per declined position\n", s_nml_nr);
    return s_nml;
}
static void nml_note(u32 pos, u32 kind)
{
    s_nml_n[2 + kind]++;
    const u32* R = g.rsx.regs;
    nml_slot* s = &s_nmls[(pos * 2654435761u) >> 21 & (NML_N - 1u)];
    if (s->pos == pos && s->frame != g.frames && s->frame) {
        s_nml_n[0]++; int any = 0;
        for (u32 i = 0; i < s_nml_nr; i++) {
            const u32 v = R[s_nml_reg[i] >> 2];
            if (v != s->v[i]) { any = 1; if (!s_nml_cnt[i]++) { s_nml_old[i] = s->v[i]; s_nml_new[i] = v; } }
        }
        if (!any) s_nml_n[1]++;
    }
    s->pos = pos; s->frame = g.frames; s->kind = kind;
    for (u32 i = 0; i < s_nml_nr; i++) s->v[i] = R[s_nml_reg[i] >> 2];
}
/* (motion) mesh misses by cause: per index address the last index count and first vertex address seen at a miss. */
#define NMM_N 16384u
#define NMM_W 64u
/* (motion) mesh misses: per (index address, first vertex address) the mesh key's words at its last miss; at a later
 * frame's miss the parts that differ are counted (which part of the key moves while the camera moves). */
static struct { u32 ix, vo, frame, n; u32 w[NMM_W]; } s_nmm[NMM_N];
static u64 s_nmm_n[6];   /* new, compared, compared with nothing different, again in the same frame */
static u64 s_nmm_p[10];  /* parts differing: layout, index format/count, 0x173C, 0x1738, 0x1FC0, 0x1DAC/B0, attr format, attr offset, attr current value */
static u32 nmm_words(const rsx_vertex_layout_plan* lay, u32 ix_fmt, u32 nidx, u32* w, u8* part)
{
    const u32* R = g.rsx.regs; u32 n = 0;
#define NW(v, pt) do { if (n < NMM_W) { w[n] = (v); part[n] = (pt); n++; } } while (0)
    NW(lay->mask, 0); NW(lay->stride, 0); NW(lay->count, 0); NW(ix_fmt, 1); NW(nidx, 1);
    NW(R[0x173Cu >> 2], 2); NW(R[0x1738u >> 2], 3); NW(R[0x1FC0u >> 2], 4); NW(R[0x1DACu >> 2], 5); NW(R[0x1DB0u >> 2], 5);
    for (u32 s = 0; s < lay->count; s++) {
        const u32 a = lay->attrs[s] & 15u;
        NW(R[(0x1740u >> 2) + a], 6); NW(R[(0x1680u >> 2) + a], 7);
        const u32* d = &R[(0x1C00u >> 2) + a * 4u];
        NW(d[0], 8); NW(d[1], 8); NW(d[2], 8); NW(d[3], 8);
    }
#undef NW
    return n;
}
static void nml_mesh(const rsx_vertex_layout_plan* lay, u32 ix_off, u32 ix_fmt, u32 nidx)
{
    const u32 vo = lay->count ? g.rsx.regs[(0x1680u >> 2) + (lay->attrs[0] & 15u)] : 0u;
    u32 w[NMM_W]; u8 part[NMM_W];
    const u32 n = nmm_words(lay, ix_fmt, nidx, w, part);
    u32 i = ((ix_off ^ vo * 0x9E3779B1u) * 2654435761u) >> 16 & (NMM_N - 1u);
    for (u32 p = 0; p < 8u; p++, i = (i + 1u) & (NMM_N - 1u)) {
        if (s_nmm[i].frame && s_nmm[i].ix == ix_off && s_nmm[i].vo == vo) {
            if (s_nmm[i].frame == g.frames) s_nmm_n[3]++;
            else {
                s_nmm_n[1]++;
                int any = 0; u32 seen = 0;
                if (s_nmm[i].n != n) { s_nmm_p[0]++; any = 1; }
                else for (u32 k = 0; k < n; k++) if (s_nmm[i].w[k] != w[k] && !(seen >> part[k] & 1u)) { seen |= 1u << part[k]; s_nmm_p[part[k]]++; any = 1; }
                if (!any) s_nmm_n[2]++;
            }
            s_nmm[i].frame = g.frames; s_nmm[i].n = n; memcpy(s_nmm[i].w, w, n * 4u);
            return;
        }
        if (!s_nmm[i].frame) break;
    }
    s_nmm_n[0]++;
    s_nmm[i].ix = ix_off; s_nmm[i].vo = vo; s_nmm[i].frame = g.frames; s_nmm[i].n = n; memcpy(s_nmm[i].w, w, n * 4u);
}
static u64 s_nmc[12];   /* capture: no index entry, no vertex entry, index miss, vertex miss, vbuf moved, no ibuf, index
                           pages unproven, vertex pages unproven, index runs, run count, passed (then the pair memo) */
static u64 s_nmk[4];    /* meshes captured, no material for the state, lookup key differs, of those the layouts differ */
static void nml_report(void)
{
    if (s_nml <= 0) return;
    fprintf(stderr, "[pcr-miss] mesh keys per frame: captured %.1f, no material for the state %.1f, the native draw's key would differ %.1f"
                    " (material layout != the draw's %.1f)\n", s_nmk[0] / 600.0, s_nmk[1] / 600.0, s_nmk[2] / 600.0, s_nmk[3] / 600.0);
    memset(s_nmk, 0, sizeof s_nmk);
    fprintf(stderr, "[pcr-miss] mesh captures per frame: no index entry %.1f, no vertex entry %.1f, index cache miss %.1f, vertex cache miss %.1f,"
                    " vbuf moved %.1f, no ibuf %.1f, index pages unproven %.1f, vertex pages unproven %.1f, index runs %.1f, run count %.1f,"
                    " to the pair check %.1f (no pair way %.1f)\n", s_nmc[0] / 600.0, s_nmc[1] / 600.0, s_nmc[2] / 600.0, s_nmc[3] / 600.0, s_nmc[4] / 600.0,
            s_nmc[5] / 600.0, s_nmc[6] / 600.0, s_nmc[7] / 600.0, s_nmc[8] / 600.0, s_nmc[9] / 600.0, s_nmc[10] / 600.0, s_nmc[11] / 600.0);
    memset(s_nmc, 0, sizeof s_nmc);
    fprintf(stderr, "[pcr-miss] mesh misses per frame: new object %.1f, seen in an earlier frame %.1f (key parts that changed: layout %.1f, index format/count %.1f, 0x173C %.1f, 0x1738 %.1f, 0x1FC0 %.1f, 0x1DAC/B0 %.1f, attr format %.1f, attr offset %.1f, attr current value %.1f; none %.1f), again in the same frame %.1f\n",
            s_nmm_n[0] / 600.0, s_nmm_n[1] / 600.0, s_nmm_p[0] / 600.0, s_nmm_p[1] / 600.0, s_nmm_p[2] / 600.0, s_nmm_p[3] / 600.0,
            s_nmm_p[4] / 600.0, s_nmm_p[5] / 600.0, s_nmm_p[6] / 600.0, s_nmm_p[7] / 600.0, s_nmm_p[8] / 600.0, s_nmm_n[2] / 600.0, s_nmm_n[3] / 600.0);
    memset(s_nmm_n, 0, sizeof s_nmm_n); memset(s_nmm_p, 0, sizeof s_nmm_p);
    char b[1400]; int bp = 0;
    for (int k = 0; k < 16; k++) {
        u32 best = ~0u, bc = 0;
        for (u32 i = 0; i < s_nml_nr; i++) if (s_nml_cnt[i] > bc) { bc = s_nml_cnt[i]; best = i; }
        if (best == ~0u) break;
        if (bp < (int)sizeof b - 64)
            bp += snprintf(b + bp, sizeof b - (size_t)bp, " 0x%04X x%u (%08X->%08X)", s_nml_reg[best], bc, s_nml_old[best], s_nml_new[best]);
        s_nml_cnt[best] = 0;
    }
    fprintf(stderr, "[pcr-miss] 600 frames: pass misses %.1f/f, material misses %.1f/f; positions declined again %llu, of them no key change %llu | changed:%s\n",
            s_nml_n[2] / 600.0, s_nml_n[3] / 600.0, (unsigned long long)s_nml_n[0], (unsigned long long)s_nml_n[1], bp ? b : " none");
    memset(s_nml_cnt, 0, sizeof s_nml_cnt); memset(s_nml_n, 0, sizeof s_nml_n);
}

static int np_pass_lookup(int at_start);
static int s_np_retry;
/* rsx_pcr_lists.c: a list starts / ends (a pass's context is the list's own) */
void rsx_pcr_native_list_begin(void)
{
    g_pcd_higen++;                        /* (pc_draws) the constants may be others than the last list's */
    if (__builtin_expect(s_nml != 0, 0) && nml_init()) {
        if (s_nml_frame != g.frames) { s_nml_frame = g.frames; s_nml_list = 0; } else s_nml_list++;
        s_nml_draw = 0;
    }
    s_np.valid = 0; s_np.tex_hash = 0; s_np.xf_ok = 0; s_np.full = 0; s_np.last_m = NULL;
    if (!np_on() || !s_npm) return;
    if (__builtin_expect(s_np_own < 0, 0)) npo_init();
    if (s_np_own > 0) npo_drain();
    s_np_retry = 0;
    if (np_pass_lookup(1)) return;
    s_np_retry = 1;   /* (M3) again at the list's first draw, its own register writes done */
}
/* (native/gfx) an inline native block ran a method the dispatcher acts on (an upload, a draw of its own, a clear): the
 * backend may hold that draw's state now, so nothing of what this executor last bound is trusted; the block's next draw
 * is the engine's (rsx_pcr_lists.c s_inl_force) and its capture makes s_np good again */
void rsx_pcr_native_engine_drew(void) { s_np.valid = 0; s_np.last_m = NULL; s_np_retry = 0; }
/* (native/gfx) a register of the pass key changed inside an inline block: the next draw looks its pass up again from
 * the registers as they are (np_pass_lookup at the draw, as a list does after its own writes: PS3_PC_NP_LATE) */
void rsx_pcr_native_pass_moved(void) { s_np.valid = 0; s_np.last_m = NULL; s_np_retry = 1; }
/* (M3, 2026-11-29) the pass for the registers as they are now; 1 = found (s_np valid). A list writes registers of its
 * pass before its first draw, and the pass is stored at that draw's capture: looked up only at the list's start, the
 * key never matched (~110-150 lists a frame started on an engine draw every frame). PS3_PC_NP_LATE=0: start only. */
static int s_np_late = -1; static u64 s_np_late_n[2];   /* lookups at the first draw: tried, found */
static int np_pass_lookup(int at_start)
{
    const u64 key = np_pass_key();
    np_pass* c = np_pass_slot(key, 0);
    if (!c) {   /* (render spoons 3) not in the table */
        if (at_start) { s_nppn[1]++; s_nppn[3]++; }
        return 0;
    }
    /* any frame: what a pass binds comes from its registers (the key) and the target / depth tables (their generations) */
    if (__builtin_expect(s_np_tsig_on < 0, 0)) {
        const char* e = getenv("PS3_PC_NP_TSIG"); s_np_tsig_on = !(e && *e == '0');
        fprintf(stderr, "[pcr-native] a kept pass stays good while its own targets are the same (PS3_PC_NP_TSIG): %s\n", s_np_tsig_on ? "on" : "off");
    }
    if (c->key == key && (c->surf_gen != s_surf_gen || c->zgen != s_dl_zgen) && s_np_tsig_on && c->tsig &&
        c->tsig == np_pass_tsig(c->targets, c->n_targets, c->zslot, c->bumps, c->nbumps)) {
        c->surf_gen = s_surf_gen; c->zgen = s_dl_zgen; s_nppn[6]++;
    }
    if (c->key != key || c->surf_gen != s_surf_gen || c->zgen != s_dl_zgen) {
        if (at_start) { s_nppn[1]++; s_nppn[c->key == key ? 5 : c->key ? 4 : 3]++; }
        return 0;
    }
    s_np.pass_key = key;
    memcpy(s_np.targets, c->targets, sizeof s_np.targets); s_np.n_targets = c->n_targets; s_np.zslot = c->zslot;
    s_np.tkq = c->tkq; s_np.nbumps = c->nbumps; memcpy(s_np.bumps, c->bumps, sizeof s_np.bumps);
    s_np.sf = c->sf; s_np.vpt = c->vpt; s_np.hud_v = c->hud_v; s_np.hud_w = c->hud_w;
    s_np.pipeline = ~0u; s_np.tex_sig = 0;                    /* the backend holds another draw's: all sent */
    for (int i = 0; i < 6; i++) s_np.dyn[i] = ~0u;
    s_np.dyn_poly = -12345; s_np.dyn_clamp = -12345;
    s_np.full = 1; s_np.valid = 1; s_np_pser++;
    if (at_start) s_nppn[0]++;
    return 1;
}

static void np_mat_rows(np_mat* m);   /* (pc_draws) pc_draws_exec.inc */
static void np_mat_own(np_mat* m);    /* (pc_draws) pc_draws_mats.inc */
/* After an engine draw of a list: its finished state as objects, and what the backend now holds. */
void rsx_pcr_native_capture(u32 ix_off, u32 ix_fmt, u32 nidx)
{
    s_np.last_m = NULL;                   /* (drawpath) an engine draw bound its own state */
    if (s_npp.armed) np_verify_check();   /* the check mode: this engine draw against the plan */
    if (!np_on() || !np_init()) { s_np.valid = 0; return; }
    /* (pc_draws) drawn into the soft layer (rsx_post.inc): its targets are not the ones the registers name. Kept under
     * their key, the effects buffer's draws went into the layer in a frame that has none, and were never seen */
    if (__builtin_expect(s_prt.on, 0)) { s_np.valid = 0; s_npn[10]++; return; }
    /* (M3, 2026-11-29) PS3_PC_NP_NOZ (default 1): a pass without a depth buffer is kept too (the draw path already
     * binds no zeta for it); ~120-170 lists a frame (effects, post passes) started on an engine draw every frame */
    static int noz = -1; if (noz < 0) { const char* e = getenv("PS3_PC_NP_NOZ"); noz = !(e && e[0] == '0'); }
    if (!s_dl.valid || s_dl.frame != g.frames || !s_dl.surf_ok || s_dl.n_targets == 0 || (s_dl.zslot == ENG_INVALID && !noz)) {
        s_np.valid = 0; s_npn[10]++; return;
    }
    s_np.pass_key = np_pass_key();
    memcpy(s_np.targets, s_dl.targets, sizeof s_np.targets);
    s_np.n_targets = s_dl.n_targets; s_np.zslot = s_dl.zslot; s_np.tkq = s_dl.tkq;
    s_np.nbumps = s_dl.nbumps; memcpy(s_np.bumps, s_dl.bumps, sizeof s_np.bumps);
    s_np.sf = s_dl.sf; s_np.vpt = s_dl.vpt;
    s_np.pipeline = s_dl.pipeline; s_np.tex_sig = np_tex_sig(s_dl.textures, s_dl.samplers, s_dl.tex_mask);
    memcpy(s_np.dyn, s_dl.dyn, sizeof s_np.dyn); s_np.dyn_poly = s_dl.dyn_poly; s_np.dyn_clamp = s_dl.dyn_clamp;
    s_np.valid = 1; s_np.full = 0; s_np_pser++;
    s_np.hud_v = s_pcr_hud_v; s_np.hud_w = s_pcr_hud_w;
    { np_pass* c = np_pass_slot(s_np.pass_key, 1);   /* kept for later lists */
      if (c->key != s_np.pass_key || c->frame != g.frames) s_nppn[2]++;
      c->key = s_np.pass_key; c->frame = g.frames; c->surf_gen = s_surf_gen; c->zgen = s_dl_zgen;
      memcpy(c->targets, s_np.targets, sizeof c->targets); c->n_targets = s_np.n_targets; c->zslot = s_np.zslot;
      c->tkq = s_np.tkq; c->nbumps = s_np.nbumps; memcpy(c->bumps, s_np.bumps, sizeof c->bumps);
      c->sf = s_np.sf; c->vpt = s_np.vpt; c->hud_v = s_np.hud_v; c->hud_w = s_np.hud_w;
      c->tsig = s_dl.surf_ok ? np_pass_tsig(c->targets, c->n_targets, c->zslot, c->bumps, c->nbumps) : 0; }
    /* the material */
    if ((s_dl.tex_ok || s_dl.zsnap_ok) && s_dl.pipeline && !s_dl.vtex_mask && s_dl.fp_constants && !s_dl.vpc_full) {
        const u64 key = np_mat_key();
        np_mat* m = np_mat_slot(key, 1);
        m->key = key;
        m->frame = g.frames; m->ev = s_dl_ev; m->surf_gen = s_surf_gen; m->zgen = s_dl_zgen; m->tex_tgen = s_tex_tgen;
        m->icon_gen = s_icon_gen; m->vp_gen = g.rsx.vp_gen;
        m->vp_hash = s_dl.vp ? s_dl.vp->hash : 0; m->vp_instrs = s_dl.vp ? s_dl.vp->instrs : 0; m->vp_start = s_dl.vp ? s_dl.vp->start : 0;
        m->fp_struct = s_dl.fp ? s_dl.fp->structural : 0; m->fp_loc = s_dl.fp ? s_dl.fp->loc : 0;
        m->fp_off = s_dl.fp ? s_dl.fp->off : 0; m->fp_size = s_dl.fp ? s_dl.fp->size : 0;
        m->fp_fill = s_dl.fp ? s_dl.fp->fill : 0;
        memcpy(m->kn, s_dl.kn, sizeof m->kn);
        m->vp = s_dl.vp; m->fp = s_dl.fp; m->layout = s_dl.layout;
        m->vpc_full = s_dl.vpc_full; m->vpc_lo = s_dl.vpc_lo; m->vpc_n = s_dl.vpc_n;
        memcpy(m->textures, s_dl.textures, sizeof m->textures);
        memcpy(m->samplers, s_dl.samplers, sizeof m->samplers);
        m->tex_mask = s_dl.tex_mask; m->tex_sig = s_np.tex_sig;
        m->pipeline = s_dl.pipeline; m->pipe_fixed = s_dl.pipe_fixed;
        m->fbf_applied = s_dl.fbf_applied; m->fp_constants = s_dl.fp_constants;
        m->rs = s_dl.rs;
        m->zsn = s_dl.tex_ok ? (eng_zsnap_notes){ 0 } : s_dl.zsn;   /* (M3) */
        m->skin = 0;
        np_mat_own(m);    /* (pc_draws) the engine has just bound its units */
        np_mat_rows(m);   /* (pc_draws) */
        s_npn[8]++;
    } else {   /* (2026-11-29 M3 diag) why: [0] textures not ok, [1] no pipeline, [2] vertex textures, [3] no fp block, [4] vp constants full */
        s_npn[10]++;
        s_nprf[!s_dl.tex_ok ? 0 : !s_dl.pipeline ? 1 : s_dl.vtex_mask ? 2 : !s_dl.fp_constants ? 3 : 4]++;
        if (!s_dl.tex_ok && !s_dl.zsnap_ok) {   /* which: a volatile texture (by the line that said so), depth bounds, fb fetch, vertex textures */
            const int site = s_tex_volatile ? s_texvol_site * 10 + (s_tex_vol_other ? 1 : 0) + (s_zsn.n ? 2 : 0) : s_dbz.unit ? -1 : s_fbf.cand ? -2 : -3;
            u32 k = 0; while (k < s_ntv_n && s_ntv_site[k] != site) k++;
            if (k == s_ntv_n && k < 16u) { s_ntv_site[k] = site; s_ntv_n++; }
            if (k < 16u) s_ntv_cnt[k]++;
        }
    }
    /* the mesh: an index-cache hit over a vertex-cache buffer whose spans the pair memo knows */
    eng_ic_entry* e = s_ic_cur;
    /* (motion, 2026-11-28) the vertex entry the draw used: the pair memo's (s_dl_pv), or the vertex cache's own hit.
     * Objects that share one index buffer with vertices of their own (civilians, cars, props) thrash the engine's
     * few pair ways, so their draws found the vertices through the cache with s_dl_pv empty, and were never captured:
     * ~1,000 mesh misses a frame while moving (test-1128 fly/spin route). The executor's mesh table holds each
     * object's spans itself; eng_pair_note (just called by that hit) left them in a pair way to copy from. */
    eng_vc_entry* v = s_dl_pv ? s_dl_pv : (dc.vbuf_hit && s_np_vchit ? dc.vce : NULL);
    if (s_nml > 0) {   /* (motion) why a mesh is not captured */
        const int r = !e ? 0 : !v ? 1 : !s_ic_hit ? 2 : !dc.vbuf_hit ? 3 : dc.vbuf != v->vbuf ? 4 : !e->ibuf ? 5 :
                      !e->wt_ok ? 6 : !v->wt_ok ? 7 : (dc.n_idx < 1u || dc.n_idx > 2u) ? 8 : s_icp_n != dc.n_idx ? 9 : 10;
        s_nmc[r]++;
    }
    if (e && v && s_ic_hit && dc.vbuf_hit && dc.vbuf == v->vbuf && e->ibuf && e->wt_ok && v->wt_ok &&
        dc.n_idx >= 1u && dc.n_idx <= 2u && s_icp_n == dc.n_idx && rsx_wt_mode_fast() == 1) {
        u32 w = 0;
        while (w < s_pair_ways && !(e->pair.vkey[w] == v->key && e->pair.sig[w] && !(e->pair.n[w] & 0x80u))) w++;
        if (w < s_pair_ways && e->pair.n[w] && e->pair.n[w] <= 2u) {
            const u64 key = np_mesh_key(&s_dl.layout, ix_off, ix_fmt, nidx);
            np_mesh* me = np_mesh_slot(key, 1);
            me->key = key; me->frame = g.frames; me->btag = 0;
            me->ic = e; me->ic_key = e->key; me->ibuf = e->ibuf; me->icount = e->n_draw;
            me->vc = v; me->vc_key = v->key; me->vbuf = v->vbuf; me->vcount = e->span; me->stride = s_dl.layout.stride;
            rsx_dsp_index_array ia; rsx_dsp_get_index_array(&g.rsx, &ia);
            const u32 esz = ia.is_u32 ? 4u : 2u;
            me->nidx_runs = dc.n_idx; me->nspan = 0;
            for (u32 b = 0; b < dc.n_idx; b++) { me->span[me->nspan] = s_icp_runs[b]; me->len[me->nspan] = dc.idx[b].count * esz; me->nspan++; }
            for (u32 k = 0; k < e->pair.n[w]; k++) { me->span[me->nspan] = e->pair.host[w][k]; me->len[me->nspan] = e->pair.len[w][k]; me->nspan++; }
            u64 st = 0; int ok = 1;
            for (u32 k = 0; k < me->nidx_runs && ok; k++) ok = rsx_wt_query(me->span[k], me->len[k], &st);
            me->st_i = st; st = 0;
            for (u32 k = me->nidx_runs; k < me->nspan && ok; k++) ok = rsx_wt_query(me->span[k], me->len[k], &st);
            me->st_v = st;
            if (!ok) { me->key = 0; s_npek[me - s_npe] = 0; }                          /* not provable: not an object */
            else { s_npn[9]++; me->own = 0; if (s_np_own > 0) npo_own(me); if (s_np_ownbuf > 0) npb_own(me, e, v); }
            if (s_nml > 0 && ok) {   /* (motion) would the next native draw of this state find it? (it keys by its material's layout) */
                const np_mat* mm = np_mat_slot(np_mat_key(), 0);
                s_nmk[0]++;
                if (!mm) s_nmk[1]++;
                else if (np_mesh_key(&mm->layout, ix_off, ix_fmt, nidx) != key) {
                    s_nmk[2]++;
                    if (memcmp(&mm->layout, &s_dl.layout, sizeof mm->layout)) s_nmk[3]++;
                }
            }
        } else { s_npn[11]++; if (s_nml > 0) s_nmc[11]++; }
    } else s_npn[11]++;
}

/* The scissor as the tail makes it (fd_scissor), for a target at its scale. */
static void np_scissor_of(u32 h, u32 v, u32 target, u32 tkq, u32 out[4])
{
    u32 sx = 0, sy = 0, sw = g.surfaces[target].w, sh = g.surfaces[target].h;
    const u32 gx = h & 0xFFFFu, gw = h >> 16, gy = v & 0xFFFFu, gh = v >> 16;
    if (gw > 0 && gh > 0) {
        u32 right = sx + sw, bottom = sy + sh;
        if (gx > sx) sx = gx;
        if (gy > sy) sy = gy;
        if (gx + gw < right) right = gx + gw;
        if (gy + gh < bottom) bottom = gy + gh;
        sw = right > sx ? right - sx : 0; sh = bottom > sy ? bottom - sy : 0;
    }
    if (tkq > 4u) {
        const u32 r = eng_fxres_px(sx + sw, tkq), b = eng_fxres_px(sy + sh, tkq);
        sx = sx * tkq / 4u; sy = sy * tkq / 4u; sw = r - sx; sh = b - sy;
    }
    out[0] = sx; out[1] = sy; out[2] = sw; out[3] = sh;
}
static void np_scissor(u32 h, u32 v, u32 out[4]) { np_scissor_of(h, v, s_np.targets[0], s_np.tkq, out); }

/* A material from another frame (or after an event / table change): good again when the live switches are the
 * same, its programs are still the memo entries it names with the same content, and binding its texture units
 * again (the registers are this draw's: the job's ops are applied) gives the same handles, samplers and mask with
 * nothing state-dependent. Then its stamp moves to now. */
static u64 s_nprc[10];
static int np_fp_take(np_mat* m)   /* (M3) the list's program (looked up again only if 0x08E4 / 0x1EA0 moved) is the material's */
{
    if (!s_np_fps || !m->fp) return 1;
    if (rsx_dsp_reg(&g.rsx, 0x08E4) != s_np_fpl_reg || rsx_dsp_reg(&g.rsx, 0x1EA0) != s_np_fpl_loc) { np_fp_track(); s_np_fpl_moves++; }
    const eng_fp_memo* fl = s_np_fpl;
    if (!fl || fl->fill != s_np_fpl_fill) return 0;   /* its entry was refilled since: the engine's way */
    if (fl != m->fp || fl->fill != m->fp_fill) {
        if (m->pipe_fixed || fl->structural != m->fp_struct || fl->size != m->fp_size) return 0;
        m->fp = fl; m->fp_constants = &fl->constants; m->fp_loc = fl->loc; m->fp_off = fl->off; m->fp_fill = fl->fill;
        s_nprc[9]++;
    }
    return 1;
}
#include "pc_draws_mats.inc"   /* (pc_draws) PS3_PC_DRAWS_MATS: np_mat_owned / np_mat_own */
                     /* s_nprc: recheck failures: knobs, vp, vp bytes, fp, fp bytes, vertex textures, textures, target tables; [8] new handles taken */
static int np_mat_recheck(np_mat* m)
{
    { int kn[DL_KNOBS]; dl_knobs(kn); if (memcmp(kn, m->kn, sizeof kn)) { s_nprc[0]++; return 0; } }
    /* the programs by content: the memos are small (32 / 64 entries), so the entry a material named last frame may
     * hold another program now -- the engine's own lookups find the current entries, which must be the same programs */
    const eng_vp_memo* vp = m->vp ? eng_vp_current() : NULL;
    if (m->vp && (!vp || vp->hash != m->vp_hash || vp->instrs != m->vp_instrs || vp->start != m->vp_start)) { s_nprc[1]++; return 0; }
    const eng_fp_memo* fp = m->fp ? eng_fp_current() : NULL;
    if (m->fp && (!fp || fp->structural != m->fp_struct || fp->size != m->fp_size)) { s_nprc[3]++; return 0; }
    if (m->fp && (fp->loc != m->fp_loc || fp->off != m->fp_off)) {   /* (M3) the same program at a new address */
        if (!s_np_fps || m->pipe_fixed) { s_nprc[3]++; return 0; }
        m->fp_loc = fp->loc; m->fp_off = fp->off; s_nprc[9]++;
    }
    if (fp) m->fp_fill = fp->fill;
    m->vp = vp; m->fp = fp;
    if (fp && !m->pipe_fixed) m->fp_constants = &fp->constants;   /* the pipeline stage's block is the entry's own */    if (eng_vtex_mask()) { s_nprc[5]++; return 0; }
    eng_guest_programs_carry(m->vp, m->fp);
    u32 tex[RSX_BE_MAX_TEXTURES]; rsx_be_sampler_desc samp[RSX_BE_MAX_TEXTURES];
    memset(tex, 0, sizeof tex); memset(samp, 0, sizeof samp);
    m->town = 0;
    const u32 mask = sink_bind_textures(s_np.targets, s_np.n_targets, s_np.zslot, tex, samp);
    if ((s_tex_volatile && (s_tex_vol_other || !s_zsn.n)) || s_dbz.unit || s_fbf.cand || mask != m->tex_mask) { s_nprc[6]++; return 0; }
    m->zsn = s_tex_volatile ? s_zsn : (eng_zsnap_notes){ 0 };   /* (M3) */
    const u64 sig = np_tex_sig(tex, samp, mask);
    if (sig != m->tex_sig) {
        /* other handles from the same registers (a target that alternates between two buffers, a re-upload): this
         * frame's are the engine's own answer -- taken, while the target / depth tables are the material's (the
         * pipeline depends on the registers, and on the targets only through those tables) */
        if (m->surf_gen != s_surf_gen || m->zgen != s_dl_zgen) { s_nprc[7]++; return 0; }
        memcpy(m->textures, tex, sizeof m->textures); memcpy(m->samplers, samp, sizeof m->samplers); m->tex_sig = sig;
        s_nprc[8]++;
    }
    m->frame = g.frames; m->ev = s_dl_ev; m->surf_gen = s_surf_gen; m->zgen = s_dl_zgen; m->tex_tgen = s_tex_tgen;
    m->icon_gen = s_icon_gen; m->vp_gen = g.rsx.vp_gen;
    np_mat_own(m);
    return 1;
}

/* ---- (small spoons 2, 2026-11-30) PS3_PC_NP_SKIN: GPU-skinned owned meshes through the executor ----------------------
 * A character piece (PCR_OP_MESH: an owned mesh, its palette in the list) went the engine's whole way every frame
 * (~200-260 a frame in the opening's crowds, 600-720 skinned draws in all): its u16 indexes decoded into references, the
 * run rebuilt, the pipeline looked up, its indexes uploaded again. Its MATERIAL is now captured like any other (salted
 * by the skin key: never a non-skinned draw's) with the raw slots the twin reads (all constants: the twin replaces
 * every array of an owned mesh), and its MESH (the owned mesh's identity + index count) keeps the remapped indexes in
 * a buffer of their own; a later draw binds what differs, puts the palette (set_skin) and draws over that buffer. */
#define NPS_N 8192u
/* a mesh + raw layout: its remapped indexes (a GPU buffer) and the vertex data of the arrays the twin does not replace
 * (UVs, colours: 0.8-11 KB a piece in flight; constants only for most), converted once at the capture */
typedef struct { u64 key, uid; u32 mkey, nidx, numv, e0, n, icount, ibuf, frame; u8* raw; u32 raw_bytes; u64 raw_hash;
                 u8 proven, moves;
                 u16 cslots;               /* (skin-store) raw slots that are a register's value, not an array: taken at each draw */
                 u32 vb; u8 vb_own;        /* (pc_draws) its vertices as the pipeline reads them (float4 per slot), made once; */
                 u32 pcd_ser, pcd_rank;    /* its number in the batch */
                 u64 cvh, rcv;             /* the register-valued slots' values: as vb has them, as raw has them */
                 rsx_be_raw_attr* at; } nps_mesh;   /* (skin-store) this mesh's raw slots (their offsets go by its vertex count) */
/* (small spoons 3) a mesh's kept data is drawn only once PROVEN (two captures, the same data); a change seen at any
 * capture marks it as moving (an animated array: UV scroll, vertex colour) and it stays the engine's way for good; and
 * every mesh goes the engine's way one frame in NPS_RECHECK (staggered by its key), so its capture checks the data
 * again (measured: ~0.3 of ~100 compares a frame changed). */
#define NPS_RECHECK 64u
static u64 s_npsd[6];   /* data: captures compared, data changed since kept, bytes kept now, verify/recheck declines,
                           not proven yet, moving */
static int s_nps_verify = -1;   /* PS3_PC_NP_SKIN_VERIFY=1: every other frame the engine draws and the capture compares the kept data */
static inline u64 nps_hash(const void* p, u32 n)
{
    const u8* b = (const u8*)p; u64 h = 0xCBF29CE484222325ull ^ n;
    u32 i = 0;
    for (; i + 8u <= n; i += 8u) { u64 w; memcpy(&w, b + i, 8); h = (h ^ w) * 0x100000001B3ull; h ^= h >> 29; }
    for (; i < n; i++) h = (h ^ b[i]) * 0x100000001B3ull;
    return h ? h : 1u;
}
static inline u64 nps_lhash(const rsx_be_raw_attr* a, u32 n)
{
    return nps_hash(a, (u32)(n * sizeof(rsx_be_raw_attr))) ^ ((u64)n << 56);
}
/* (skin-store, 2026-12-14) Three things sent 30-50% of the known pieces the engine's way every frame ("no mesh"):
 *  - the raw slots were kept with the MATERIAL, but a slot's offset in the data goes by the mesh's vertex count: two
 *    pieces of one material overwrote each other's slots at every capture, so each then looked for the other's mesh.
 *    The slots are the mesh's now, and the layout in its key leaves the offsets out;
 *  - the value of an attribute without an array (a register: a tint, a fade) was part of the kept data, so a value that
 *    differs between two objects of one mesh, or moves, marked the mesh as "moving" for good. Those slots are filled
 *    from the registers at each draw, as the fetch plan does (rsx_vertex_compact.c), and left out of the data's hash;
 *  - the hash ran over the padding between the arrays (the leftovers of the draw before): the same data looked changed. */
static inline u64 nps_lhash_noff(const rsx_be_raw_attr* a, u32 n)
{
    u64 h = 0xCBF29CE484222325ull ^ n;
    for (u32 i = 0; i < n; i++) { h = (h ^ ((u64)a[i].slot << 48 | (u64)a[i].type << 40 | (u64)a[i].size << 32 | a[i].stride)) * 0x100000001B3ull; h ^= h >> 29; }
    return h ^ ((u64)n << 56);
}
static void nps_const(u32 attr, float v[4])
{
    rsx_dsp_vertex_default(&g.rsx, attr, v);
    if (attr == 3u && v[0] == 0.0f && v[1] == 0.0f && v[2] == 0.0f && v[3] == 1.0f) v[0] = v[1] = v[2] = 1.0f;
}
static u32 nps_cslots(const rsx_vertex_layout_plan* lo, const rsx_be_raw_attr* a, u32 n, u32 own)
{
    u32 c = 0;
    for (u32 i = 0; i < n && i < 16u; i++) if (!a[i].stride && !(own >> lo->attrs[i] & 1u)) c |= 1u << i;
    return c;
}
static u64 nps_dhash(const u8* raw, u32 bytes, const rsx_be_raw_attr* a, u32 n, u32 cslots, u32 nv)   /* the arrays only, and only
                                                    * their nv elements: the 16-byte padding after each holds the previous draw's leftovers */
{
    u64 h = 0x9E3779B97F4A7C15ull ^ bytes;
    for (u32 i = 0; i < n; i++) {
        if (cslots >> i & 1u) continue;
        const u64 len = a[i].stride ? (u64)a[i].stride * nv : 16u;
        if (a[i].offset + len <= bytes) h = (h ^ nps_hash(raw + a[i].offset, (u32)len)) * 0x100000001B3ull;
    }
    return h ? h : 1u;
}
static nps_mesh* s_nps;
static int s_nps_on = -1;
static u32 s_nps_n = NPS_N, s_nps_cap = NPS_N, s_nps_used;   /* (render spoons 4) PS3_PC_NP_GROW: from RAM, doubles */
static u64 s_npcx[6];   /* capture skipped: no engine skin draw this frame, pass not valid, raw shape, material conditions, mesh run */
static u64 s_npsn[8];   /* drawn, no material, no mesh, captured materials, captured meshes, backend refused, mesh gone */
int rsx_vk_raw_ib_failed(void);
static int nps_on(void)
{
    if (__builtin_expect(s_nps_on < 0, 0)) {
        const char* e = getenv("PS3_PC_NP_SKIN");
        s_nps_on = !(e && e[0] == '0') && g.be && g.be->draw_raw_ib && g.be->set_skin && g.be->vbuf_create && g.be->vbuf_release;
        if (s_nps_on) {
            { const char* g2 = getenv("PS3_PC_NP_GROW"); if (!(g2 && *g2 == '0')) {   /* (render spoons 4) 16 GB -> 16,384; cap 1/256 of RAM */
                const u64 ram = eng_ram_bytes();
                s_nps_n = eng_pow2_floor(ram / 1024u / 1024u, NPS_N, 1u << 17);
                s_nps_cap = eng_pow2_floor(ram / 256u / sizeof(nps_mesh), s_nps_n, 1u << 20); } }
            s_nps = (nps_mesh*)calloc(s_nps_n, sizeof *s_nps); if (!s_nps) s_nps_on = 0;
            fprintf(stderr, "[spoonfix] native skinned meshes: %u to start, grow to %u\n", s_nps_n, s_nps_cap);
        }
        fprintf(stderr, "[pcr-native] GPU-skinned owned meshes in the executor (PS3_PC_NP_SKIN): %s\n", s_nps_on ? "on" : "off");
    }
    return s_nps_on;
}
static int eng_nps_rec_on(void) { return nps_on(); }
static inline u64 nps_salt(void) { return 0xA24BAED4963EE407ull * ((u64)g_pcr_skin_key + 1u); }
/* (skin-store, 2026-12-14) By the mesh's uid, not its address (the mesh can be freed and the address taken by another),
 * and by where the arrays the twin does not replace are (UVs, colours): one owned mesh now serves every object made of
 * that segment (before, each place in the frame's list had its own), and objects may bring their own arrays. */
extern u64 g_pcr_mesh_uid;
static int s_skin_store = -1;
static int eng_skin_store_on(void)
{
    if (__builtin_expect(s_skin_store < 0, 0)) { const char* e = getenv("PS3_PC_GPUSKIN_STORE"); s_skin_store = !(e && *e == '0'); }
    return s_skin_store;
}
static inline u32 nps_own(void)   /* the attributes the twin replaces (rsx_draw_engine.c's fetch: the same mask) */
{
    const u32 sk = g_pcr_skin_key, a = sk >> 4 & 15u, b = sk >> 8 & 15u;
    return 1u << (sk & 15u) | (a < 15u ? 1u << a : 0u) | (b < 15u ? 1u << b : 0u);
}
static inline u64 nps_key(u32 nidx)
{
    u64 k = g_pcr_mesh_uid ^ ((u64)g_pcr_skin->key << 32) ^ ((u64)nidx * 0x9E3779B97F4A7C15ull) ^ g_pcr_skin->numv;
    if (eng_skin_store_on()) {
        const u32 own = nps_own();
        for (u32 i = 0; i < 16u; i++) {
            const u32 fmt = rsx_dsp_reg(&g.rsx, 0x1740u + 4u * i);
            if ((own >> i & 1u) || !(fmt >> 4 & 15u)) continue;
            k = (k ^ ((u64)i << 32 | rsx_dsp_reg(&g.rsx, 0x1680u + 4u * i))) * 0x100000001B3ull; k ^= k >> 29;
            k = (k ^ fmt) * 0x100000001B3ull;
        }
    }
    k ^= k >> 29; k *= 0xBF58476D1CE4E5B9ull; k ^= k >> 32;
    return k ? k : 1u;
}
static void nps_drop(nps_mesh* v)
{
    if (v->key && v->ibuf) pcd_be()->vbuf_release(g.be->user, v->ibuf);
    if (v->key && v->vb && v->vb_own) pcd_be()->vbuf_release(g.be->user, v->vb);   /* (pc_draws) */
    if (v->raw) { s_npsd[2] -= v->raw_bytes; free(v->raw); }
    memset(v, 0, sizeof *v);
}
/* (skin-store) At each present: a slice of the table; what was not drawn for 2 minutes' worth of frames (10 s' worth
 * while the table is over half full) goes, with its GPU index buffer. Before, an entry left only when another took its
 * slot, so up to a table full of meshes (and their buffers) stayed for good. */
static u32 s_nps_sw; static u64 s_nps_aged;
static void eng_nps_sweep(void)
{
    if (s_nps_on <= 0 || !s_nps || !eng_skin_store_on()) return;
    const u32 keep = s_nps_used > s_nps_n / 2u ? 600u : 7200u;
    u32 out = 0;
    for (u32 i = 0; i < s_nps_n / 512u && out < 32u; i++) {
        nps_mesh* v = &s_nps[s_nps_sw];
        s_nps_sw = (s_nps_sw + 1u) & (s_nps_n - 1u);
        if (v->key && v->frame + keep < g.frames) { nps_drop(v); s_nps_used--; s_nps_aged++; out++; }
    }
}
static int nps_grow(void)   /* (render spoons 4) twice the slots, rehashed */
{
    const u32 n2 = s_nps_n * 2u;
    rsx_pcd_sync(PCD_WHY_SKIN);            /* (pc_draws) collected pieces name their entries */
    nps_mesh* t = (nps_mesh*)calloc(n2, sizeof *t);
    if (!t) { s_nps_cap = s_nps_n; return 0; }
    u32 used = 0;
    for (u32 i = 0; i < s_nps_n; i++) {
        nps_mesh* o = &s_nps[i];
        if (!o->key) continue;
        const u32 b = (u32)(o->key ^ (o->key >> 32)) & (n2 - 1u);
        nps_mesh* v = NULL;
        for (u32 j = 0; j < 8u; j++) { nps_mesh* q = &t[(b + j) & (n2 - 1u)]; if (!q->key) { v = q; break; } }
        if (!v) { nps_drop(o); continue; }
        *v = *o; used++;
    }
    free(s_nps);
    s_nps = t; s_nps_n = n2; s_nps_used = used; s_nsp.nps_grow++;
    { static int n = 0; if (PS3_LOG_FIRST(n, 8)) fprintf(stderr, "[spoonfix] native skinned meshes: %u -> %u (frame %u)\n", n2 / 2u, n2, g.frames); }
    return 1;
}
static nps_mesh* nps_find(u64 key, int make)
{
    for (;;) {
        const u32 m = s_nps_n - 1u;
        const u32 b = (u32)(key ^ (key >> 32)) & m;
        nps_mesh* v = NULL;
        for (u32 i = 0; i < 8u; i++) {
            nps_mesh* q = &s_nps[(b + i) & m];
            if (q->key == key) return q;
            if (make && (!v || !q->key || q->frame < v->frame)) v = q;
        }
        if (!make || !v) return NULL;
        if (v->key) {
            const int hot = v->frame + 30u >= g.frames;
            if ((hot || s_nps_used >= s_nps_n / 2u) && s_nps_n < s_nps_cap && nps_grow()) continue;
            s_nsp.nps_ev++; if (hot) s_nsp.nps_hot++;
        } else s_nps_used++;
        nps_drop(v); v->key = key;
        return v;
    }
}
/* after the engine drew an owned mesh (rsx_pcr_lists.c): the pass, its material (salted) and its mesh */
static void nps_capture_body(u32 nidx);
static void nps_bake(nps_mesh* me, const np_mat* m);   /* (pc_draws) pc_draws_exec.inc */
void rsx_pcr_native_skin_capture(u32 nidx)
{
    s_np.last_m = NULL;                   /* (drawpath) */
    nps_capture_body(nidx);
    if (s_dl_skin_left) { s_dl.valid = 0; s_dl_skin_left = 0; }   /* a skinned draw's record: never the next draw's */
}
static void nps_capture_body(u32 nidx)
{
    if (!nps_on() || !np_on() || !np_init() || !g_pcr_skin || !g_pcr_mesh_idx) return;
    if (__builtin_expect(s_prt.on, 0)) { s_np.valid = 0; s_npsk.ok = 0; return; }   /* (pc_draws) as rsx_pcr_native_capture */
    if (!s_npsk.ok || s_npsk.frame != g.frames) { s_npcx[0]++; return; }
    s_npsk.ok = 0;
    if (!s_dl.valid || s_dl.frame != g.frames || !s_dl.surf_ok || s_dl.n_targets == 0) { s_npcx[1]++; return; }
    if (!dc.raw || !dc.raw_n || dc.raw_n > RSX_DSP_NUM_VERTEX_ATTR || !dc.raw_bytes || dc.raw_bytes > (4u << 20)) {
        s_npcx[2]++;
        if (s_npcx[2] <= 6) fprintf(stderr, "[pcr-skin] capture: raw %d, %u attributes, %u bytes\n", (int)dc.raw, (unsigned)dc.raw_n, (unsigned)dc.raw_bytes);
        return;
    }
    /* the pass (as the plain capture takes it) */
    s_np.pass_key = np_pass_key();
    memcpy(s_np.targets, s_dl.targets, sizeof s_np.targets);
    s_np.n_targets = s_dl.n_targets; s_np.zslot = s_dl.zslot; s_np.tkq = s_dl.tkq;
    s_np.nbumps = s_dl.nbumps; memcpy(s_np.bumps, s_dl.bumps, sizeof s_np.bumps);
    s_np.sf = s_dl.sf; s_np.vpt = s_dl.vpt;
    s_np.pipeline = s_dl.pipeline; s_np.tex_sig = np_tex_sig(s_dl.textures, s_dl.samplers, s_dl.tex_mask);
    memcpy(s_np.dyn, s_dl.dyn, sizeof s_np.dyn); s_np.dyn_poly = s_dl.dyn_poly; s_np.dyn_clamp = s_dl.dyn_clamp;
    s_np.valid = 1; s_np.full = 0; s_np_pser++;
    s_np.hud_v = s_pcr_hud_v; s_np.hud_w = s_pcr_hud_w;
    /* (small spoons 3) the pass kept for later lists too, as the plain capture keeps it: ~95-100 lists a frame in flight
     * start on a skinned piece, found no pass (their table slot was never written) and drew that piece the engine's way */
    { np_pass* c = np_pass_slot(s_np.pass_key, 1);
      if (c->key != s_np.pass_key || c->frame != g.frames) s_nppn[2]++;
      c->key = s_np.pass_key; c->frame = g.frames; c->surf_gen = s_surf_gen; c->zgen = s_dl_zgen;
      memcpy(c->targets, s_np.targets, sizeof c->targets); c->n_targets = s_np.n_targets; c->zslot = s_np.zslot;
      c->tkq = s_np.tkq; c->nbumps = s_np.nbumps; memcpy(c->bumps, s_np.bumps, sizeof c->bumps);
      c->sf = s_np.sf; c->vpt = s_np.vpt; c->hud_v = s_np.hud_v; c->hud_w = s_np.hud_w;
      c->tsig = s_dl.surf_ok ? np_pass_tsig(c->targets, c->n_targets, c->zslot, c->bumps, c->nbumps) : 0; }
    /* the material */
    if (!((s_dl.tex_ok || s_dl.zsnap_ok) && s_dl.pipeline && !s_dl.vtex_mask && s_dl.fp_constants && !s_dl.vpc_full)) {
        s_npcx[3]++;
        if (s_npcx[3] <= 8) fprintf(stderr, "[pcr-skin] material not taken: tex_ok %d zsnap %d pipeline %d vtex 0x%X fpc %d vpc_full %d\n",
                                    (int)s_dl.tex_ok, (int)s_dl.zsnap_ok, s_dl.pipeline ? 1 : 0, (unsigned)s_dl.vtex_mask, s_dl.fp_constants ? 1 : 0, (int)s_dl.vpc_full);
        return;
    }
    const u64 key = np_mat_key() ^ nps_salt();
    np_mat* m = np_mat_slot(key, 1);
    m->key = key;
    m->frame = g.frames; m->ev = s_dl_ev; m->surf_gen = s_surf_gen; m->zgen = s_dl_zgen; m->tex_tgen = s_tex_tgen;
    m->icon_gen = s_icon_gen; m->vp_gen = g.rsx.vp_gen;
    m->vp_hash = s_dl.vp ? s_dl.vp->hash : 0; m->vp_instrs = s_dl.vp ? s_dl.vp->instrs : 0; m->vp_start = s_dl.vp ? s_dl.vp->start : 0;
    m->fp_struct = s_dl.fp ? s_dl.fp->structural : 0; m->fp_loc = s_dl.fp ? s_dl.fp->loc : 0;
    m->fp_off = s_dl.fp ? s_dl.fp->off : 0; m->fp_size = s_dl.fp ? s_dl.fp->size : 0;
    m->fp_fill = s_dl.fp ? s_dl.fp->fill : 0;
    memcpy(m->kn, s_dl.kn, sizeof m->kn);
    m->vp = s_dl.vp; m->fp = s_dl.fp; m->layout = s_dl.layout;
    m->vpc_full = s_dl.vpc_full; m->vpc_lo = s_dl.vpc_lo; m->vpc_n = s_dl.vpc_n;
    memcpy(m->textures, s_dl.textures, sizeof m->textures);
    memcpy(m->samplers, s_dl.samplers, sizeof m->samplers);
    m->tex_mask = s_dl.tex_mask; m->tex_sig = s_np.tex_sig;
    m->pipeline = s_dl.pipeline; m->pipe_fixed = s_dl.pipe_fixed;
    m->fbf_applied = s_dl.fbf_applied; m->fp_constants = s_dl.fp_constants;
    m->rs = s_dl.rs;
    m->zsn = s_dl.tex_ok ? (eng_zsnap_notes){ 0 } : s_dl.zsn;
    m->skin = 1; m->raw_n = (u8)dc.raw_n;
    np_mat_own(m);
    np_mat_rows(m);   /* (pc_draws) its order class */
    memcpy(m->raw_attr, dc.raw_attr, sizeof(rsx_be_raw_attr) * dc.raw_n);
    const int stor = eng_skin_store_on();
    const u32 atb = stor ? (u32)sizeof(rsx_be_raw_attr) * dc.raw_n : 0u;   /* (skin-store) the slots, kept after the data */
    const u32 cs = stor ? nps_cslots(&m->layout, dc.raw_attr, dc.raw_n, nps_own()) : 0u;
    m->raw_lhash = stor ? nps_lhash_noff(dc.raw_attr, dc.raw_n) ^ ((u64)cs << 32) : nps_lhash(dc.raw_attr, dc.raw_n);
    s_npsn[3]++;
    /* the mesh (+ this layout): the remapped indexes of this run and the converted vertex data, once */
    const u64 mk = nps_key(nidx) ^ m->raw_lhash;
    const u64 dh = stor ? nps_dhash(dc.raw_buf, dc.raw_bytes, dc.raw_attr, dc.raw_n, cs, s_npsk.n) : nps_hash(dc.raw_buf, dc.raw_bytes);
    nps_mesh* me = nps_find(mk ? mk : 1u, 0);
    if (me && me->ibuf && me->raw && me->icount == s_npsk.n_draw && me->e0 == s_npsk.e0 && me->n == s_npsk.n) {
        me->frame = g.frames;
        s_npsd[0]++;
        if (me->raw_hash == dh && me->raw_bytes == dc.raw_bytes) { me->proven = 1; nps_bake(me, m); return; }
        s_npsd[1]++;   /* the arrays changed since they were kept: an animated array -- the engine's way from now on */
        me->moves = 1;
        if (me->raw_bytes != dc.raw_bytes) {
            u8* nb = (u8*)realloc(me->raw, dc.raw_bytes + atb);
            if (!nb) return;
            s_npsd[2] += (u64)dc.raw_bytes - me->raw_bytes; me->raw = nb; me->raw_bytes = dc.raw_bytes;
        }
        memcpy(me->raw, dc.raw_buf, dc.raw_bytes); me->raw_hash = dh;
        if (atb) { me->at = (rsx_be_raw_attr*)(me->raw + dc.raw_bytes); memcpy(me->at, dc.raw_attr, atb); me->cslots = (u16)cs; }
        me->rcv = 0;                      /* (pc_draws) */
        return;
    }
    if (!s_npsk.n_draw || (u64)s_npsk.e0 + s_npsk.n > g_pcr_skin->numv) { s_npcx[4]++; return; }
    u8* rb = (u8*)malloc(dc.raw_bytes + atb);
    if (!rb) return;
    const u32 ib = g.be->vbuf_create(g.be->user, g.indices, s_npsk.n_draw * 4u);
    if (!ib) { free(rb); return; }
    memcpy(rb, dc.raw_buf, dc.raw_bytes);
    if (!me) me = nps_find(mk ? mk : 1u, 1);
    else {
        if (me->ibuf) pcd_be()->vbuf_release(g.be->user, me->ibuf);
        if (me->vb && me->vb_own) pcd_be()->vbuf_release(g.be->user, me->vb);   /* (pc_draws) */
        if (me->raw) { s_npsd[2] -= me->raw_bytes; free(me->raw); }
    }
    me->key = mk ? mk : 1u; me->uid = g_pcr_mesh_uid; me->mkey = g_pcr_skin->key; me->nidx = nidx; me->numv = g_pcr_skin->numv;
    me->e0 = s_npsk.e0; me->n = s_npsk.n; me->icount = s_npsk.n_draw; me->ibuf = ib; me->frame = g.frames;
    me->raw = rb; me->raw_bytes = dc.raw_bytes; me->raw_hash = dh; s_npsd[2] += dc.raw_bytes;
    me->vb = 0; me->vb_own = 0; me->cvh = me->rcv = 0;
    me->at = NULL; me->cslots = (u16)cs; if (atb) me->proven = me->moves = 0;
    if (atb) { me->at = (rsx_be_raw_attr*)(rb + dc.raw_bytes); memcpy(me->at, dc.raw_attr, atb); }   /* (raw_bytes: a multiple of 16) */
    s_npsn[4]++;
}

static int np_draw_common(int skin, u32 ix_off, u32 ix_fmt, u32 nidx);
int rsx_pcr_native_skin_draw(u32 nidx)
{
    if (!nps_on() || !g_pcr_skin || !g_pcr_mesh_idx || !g_pcr_skin_static) return 0;
    return np_draw_common(1, 0u, 0u, nidx);
}
int rsx_pcr_native_draw(rsx_dispatch* e, u32 ix_off, u32 ix_fmt, u32 nidx)
{
    (void)e;
    return np_draw_common(0, ix_off, ix_fmt, nidx);
}
#include "pc_draws_exec.inc"   /* (pc_draws) PS3_PC_DRAWS: pcd_take / rsx_pcd_flush */
/* (pc_draws) what a native draw does before it is drawn or collected, and after; also a compiled list's (pc_draws_fast.inc) */
static const np_mat* s_np_lmat; static np_mesh* s_np_lmesh;   /* the objects of the last draw drawn here; NULL: it was not */
static int np_draw_ready(np_mat* m, int* fpb_new)
{
    /* the draw, as the short tail draws a reused one (fd_draw_ex), on this material and this mesh */
    eng_guest_programs_carry(m->vp, m->fp);
    g.vpc_full = m->vpc_full; g.vpc_lo = m->vpc_lo; g.vpc_n = m->vpc_n;
    g.fp_constants = m->fp_constants;
    s_dbz.unit = 0; s_fbf.cand = 0; s_tex_volatile = 0; s_fbf.applied = m->fbf_applied;
    for (u32 i = 0; i < s_np.nbumps && i < 8u; i++) g.surfaces[s_np.bumps[i]].stamp = ++s_surf_clock;
    /* the fragment block: the program's constants, then fp_alpha -- per material, again only when what it is made of
     * moved (the constant block, the shader window, the WPOS scale) */
    const rsx_fp_constant_block* fc = m->fp_constants;
    const u32 win = rsx_dsp_reg(&g.rsx, 0x1D88);
    const float wpos = rsx_fp_wpos_inv_y();
    if (!m->fpb || m->fpb_src != fc || m->fpb_fill != m->fp_fill || m->fpb_win != win || m->fpb_wpos != wpos) {   /* (M3) fill */
        const u32 nslots = fc->count ? fc->count : 1u, bytes = (nslots + 1u) * 16u;
        if (g_pcd_n && m->pcd_ser == s_pcd.ser) rsx_pcd_flush(PCD_WHY_MAT);   /* (pc_draws) */
        if (m->fpb_cap < bytes) {
            u8* nb = (u8*)realloc(m->fpb, bytes);
            if (!nb) { s_npn[0]++; return 0; }
            m->fpb = nb; m->fpb_cap = bytes;
        }
        memset(m->fpb, 0, bytes);
        if (fc->count) memcpy(m->fpb, fc->values, fc->count * 16u);
        float* alpha = (float*)(m->fpb + nslots * 16u);
        alpha[0] = rsx_fp_alpha_ref(m->rs.alpha_ref_raw, m->rs.alpha_ref_format);
        const int bottom = (win >> 12) & 1;
        alpha[1] = bottom ? -1.0f : 1.0f; alpha[2] = bottom ? (float)(win & 0xFFFu) : 0.0f;
        alpha[3] = wpos;
        m->fpb_bytes = bytes; m->fpb_src = fc; m->fpb_fill = m->fp_fill; m->fpb_win = win; m->fpb_wpos = wpos;
        *fpb_new = 1;
    }
    /* [up] the jitter by this draw's own state. It took the last engine draw's (s_jit_ok): a list that starts on a kept
     * pass has had no engine draw yet, so a shadow map drawn after the scene was jittered, and scene draws after a
     * shadow map or a full-screen pass were not -- the far skyline stood still while everything else moved, and no
     * temporal upscaler or anti-aliasing could smooth it. PS3_PC_NP_JITTER=0: as before (A/B). */
    static int np_jit = -1;
    if (__builtin_expect(np_jit < 0, 0)) { const char* e = getenv("PS3_PC_NP_JITTER"); np_jit = !(e && *e == '0'); }
    const int jit = np_jit ? eng_jitter_rule(s_np.targets[0], m->rs.depth_test || m->rs.depth_write) : g.be->get_jitter && s_jit_ok;
    if (!s_np.xf_ok || s_np.xf_jit != jit) {   /* the pass's viewport transform, once per list (its jitter is the frame's) */
        float* xf = s_np.xf;
        xf[0] = 1; xf[1] = 1; xf[2] = 1; xf[3] = 0; xf[4] = 0; xf[5] = 0; xf[6] = 0; xf[7] = 0;
        const rsx_dsp_surface* sf = &s_np.sf; const rsx_dsp_viewport* vp = &s_np.vpt;
        const float W = sf->clip_w ? (float)sf->clip_w : (float)g.width, H = sf->clip_h ? (float)sf->clip_h : (float)g.height;
        if (vp->scale[0] != 0.0f || vp->translate[0] != 0.0f) {
            xf[0] = vp->scale[0] / (W * 0.5f); xf[1] = -(vp->scale[1] / (H * 0.5f)); xf[2] = vp->scale[2];
            xf[4] = (vp->translate[0] - W * 0.5f) / (W * 0.5f); xf[5] = -((vp->translate[1] - H * 0.5f) / (H * 0.5f));
            xf[6] = vp->translate[2];
        }
        if (jit) eng_jitter_add(xf);
        s_np.xf_ok = 1; s_np.xf_jit = jit;
    }
    float* const xf = s_np.xf;    const u32 zslot = s_np.zslot;
    if (zslot != ENG_INVALID && !g.zdepths[zslot].cleared) {
        pcd_be()->clear_depth_stencil(g.be->user, g.zdepths[zslot].handle, RSX_BE_CLEAR_DEPTH | RSX_BE_CLEAR_STENCIL, 1.0f, 0);
        g.zdepths[zslot].cleared = 1; g.zdepths[zslot].had_write = 0;
    }
    if (__builtin_expect(s_shc.ovr >= 0, 0) && zslot != ENG_INVALID && m->rs.depth_test && m->rs.depth_write)
        eng_shc_slot_written(zslot, 2);   /* [shcache] before the draw */
    return 1;
}
static void np_draw_done(np_mat* m, np_mesh* me)
{
    const u32 zslot = s_np.zslot;
    if (!m->pipe_fixed) g.guest_draws++;
    if (zslot != ENG_INVALID && m->rs.depth_test && m->rs.depth_write) {
        g.zdepths[zslot].had_write = 1; g.zdepths[zslot].stamp = ++s_surf_clock; g.zdepths[zslot].kq = (u8)s_np.tkq;
        g.zdepths[zslot].ndraw++;
        eng_shres_note_draw(s_np.tkq, s_np.targets[0]);
        g.zdepths[zslot].snapshot_valid = 0; g.zdepths[zslot].crop_z_valid = 0;
        g.zdepths[zslot].snapshot_rgba_valid = 0; g.zdepths[zslot].crop_valid = 0;
    }
    /* the caches keep what is drawn (M1 step 2: they ask the meshes, np_bref_lastf) */
    if (me && s_np_ownbuf <= 0) { me->vc->last_frame = g.frames; me->ic->last_frame = g.frames; }
    s_dl.valid = 0;                       /* the backend now holds this draw's binds, not the delta engine's last draw's */
    s_npn[6]++;
}
static int np_draw_common(int skin, u32 ix_off, u32 ix_fmt, u32 nidx)
{
    s_np_lmat = NULL; s_np_lmesh = NULL;
    if (__builtin_expect(s_po.np, 0) && post_np()) return 0;   /* (post) a soft layer is waiting, or the effects target */
    if (__builtin_expect(g_np_stats < 0, 0)) { const char* s = getenv("PS3_PC_NATIVE_STATS"); g_np_stats = s && *s == '1'; }
    u64 _np_t = g_np_stats > 0 ? __builtin_ia32_rdtsc() : 0;
    const u32 nml_pos = s_nml > 0 ? ((s_nml_list << 11) | (s_nml_draw++ & 2047u)) : 0u;
    const void* const prev_m = s_np.last_m;   /* (drawpath) set again only when this draw is drawn here */
    s_np.last_m = NULL;
    int rech = 0, fpb_new = 0;
    if (!s_np.valid && s_np_retry && s_npm && np_on()) {   /* (M3) the pass, now that the list wrote its registers */
        s_np_retry = 0;
        if (s_np_late < 0) { const char* le = getenv("PS3_PC_NP_LATE"); s_np_late = !(le && le[0] == '0'); }
        if (s_np_late) { s_np_late_n[0]++; if (np_pass_lookup(0)) s_np_late_n[1]++; }
    }
    if (!np_on() || !s_np.valid || !s_npm) { s_npn[0]++; if (s_nml > 0 && np_on() && s_npm && !s_np.valid) nml_note(nml_pos, 0); return 0; }
    /* (fix, 2026-11-28) a draw that carries a skin block or an owned mesh (PCR_OP_SKIN / PCR_OP_MESH, PS3_PC_GPUSKIN)
     * is the engine's: it skins on the GPU and an owned mesh's data is not in the guest arrays at all. Drawn here, the
     * executor ignored the skinning and, for an owned mesh, found a mesh object under the job's old output-ring
     * addresses (no longer written once the stand-in takes the segment) and drew stale geometry -- a playtest
     * of the opening, 2026-11-28: big black/grey planes. */
    if (!skin && (g_pcr_skin || g_pcr_mesh_idx)) { s_npn[0]++; return 0; }
    /* a draw of its own for the engine's per-draw caches (the texture units decoded once per draw, the programs
     * looked up once per draw): without it a recheck read the previous draw's units */
    if (++s_draw_serial == 0) s_draw_serial = 1;
    if ((s_wide_box && s_hud_after) || !g.be->bind_vs_constants_range || s_fd_hud_block != 0 ||
        __atomic_load_n(&s_fd_skipfp, __ATOMIC_RELAXED) > 1 || s_dl_verify || s_fd_verify) { s_npn[0]++; return 0; }
    /* the material */
    np_mat* m = np_mat_slot(skin ? (np_mat_key() ^ nps_salt()) : np_mat_key(), 0);
    if (!m || m->skin != (u8)skin) { s_npn[1]++; if (skin) s_npsn[1]++; else if (s_nml > 0) nml_note(nml_pos, 1); return 0; }
    if (m->frame != g.frames || m->ev != s_dl_ev || m->surf_gen != s_surf_gen || m->zgen != s_dl_zgen ||
        m->tex_tgen != s_tex_tgen || m->icon_gen != s_icon_gen || m->vp_gen != g.rsx.vp_gen) {
        /* made in another frame (or something moved since): checked again -- the live switches, the programs by
         * content, and the textures bound again through the engine's own texture stage (its per-frame content
         * checks, the texture table) to the very handles and samplers the material holds; then good for the frame */
        const u64 osig = m->tex_sig;
        const int owned = np_mat_owned(m);                                    /* (pc_draws_mats.inc) its textures say so */
        if (!owned || s_mats > 1) {
            if (g_pcd_n && m->pcd_ser == s_pcd.ser) rsx_pcd_flush(PCD_WHY_MAT);   /* (pc_draws) collected draws hold it as it was */
            const int ok = np_mat_recheck(m);
            s_mats_st[1]++;
            if (owned && (!ok || m->tex_sig != osig) && s_mats_st[5]++ < 8u)
                fprintf(stderr, "[draws] CHECK: material %016llx was good by ownership, its full check says %s\n", (unsigned long long)m->key, ok ? "other textures" : "no");
            if (!ok) { s_npn[2]++; return 0; }
            rech = 1;
        }
        s_npn[5]++;
    }
    if (m->zsn.n && !eng_zsnap_check(&m->zsn)) { s_npn[2]++; return 0; }   /* (M3) a depth snapshot moved */
    if (!np_fp_take(m)) { s_npn[2]++; return 0; }
    NPT(0);
    /* the mesh */
    np_mesh* me = NULL;
    nps_mesh* ms = NULL;
    if (skin) {   /* (small spoons 2) the owned mesh, by its identity; its run inside what the palette rows cover */
        if (__builtin_expect(s_nps_verify < 0, 0)) { const char* e = getenv("PS3_PC_NP_SKIN_VERIFY"); s_nps_verify = e && *e == '1'; }
        if (s_nps_verify && (g.frames & 1u)) { s_npsd[3]++; return 0; }   /* the engine's way: its capture compares the kept data */
        const u64 mk = nps_key(nidx) ^ m->raw_lhash;
        ms = nps_find(mk ? mk : 1u, 0);
        if (!ms || !ms->ibuf || !ms->raw || ms->uid != g_pcr_mesh_uid || ms->mkey != g_pcr_skin->key || ms->numv != g_pcr_skin->numv ||
            (u64)ms->e0 + ms->n > g_pcr_skin->numv) { s_npn[3]++; s_npsn[2]++; return 0; }
        if (!ms->proven || ms->moves) { s_npsd[ms->moves ? 5 : 4]++; s_npn[3]++; return 0; }
        if (((g.frames + (u32)(ms->key >> 7)) & (NPS_RECHECK - 1u)) == 0u) { s_npsd[3]++; return 0; }   /* this mesh's recheck frame */
        ms->frame = g.frames;
    } else {
        me = np_mesh_slot(np_mesh_key(&m->layout, ix_off, ix_fmt, nidx), 0);
        if (!me) { s_npn[3]++; if (s_nml > 0) nml_mesh(&m->layout, ix_off, ix_fmt, nidx); return 0; }
        if (!np_mesh_ok(me) || me->stride != m->layout.stride) { s_npn[4]++; return 0; }
        if (me->own != s_own_gen && s_np_own > 0) npo_own(me);
        me->frame = g.frames;
    }
    NPT(1);

    /* the check mode: the plan, then the engine draws it (rsx_pcr_native_capture compares) */
    if (__builtin_expect(s_npv < 0, 0)) { const char* v = getenv("PS3_PC_NATIVE_VERIFY"); s_npv = v && *v == '1';
                                          if (s_npv) fprintf(stderr, "[pcr-verify] check mode: every native draw is planned, drawn by the engine and compared\n"); }
    if (s_npv && skin) return 0;   /* the check mode compares plain meshes only: skinned draws go the engine's way */
    if (s_npv) {
        s_npp.armed = 1; s_npp.mkey = m->key; s_npp.ekey = me->key;
        s_npp.pipeline = m->pipeline; s_npp.pipe_fixed = m->pipe_fixed; s_npp.tex_sig = m->tex_sig; s_npp.tex_mask = m->tex_mask;
        s_npp.vbuf = me->vbuf; s_npp.vcount = me->vcount; s_npp.stride = me->stride; s_npp.ibuf = me->ibuf; s_npp.icount = me->icount;
        s_npp.vpc_lo = m->vpc_lo; s_npp.vpc_n = m->vpc_n; s_npp.fpc = m->fp_constants; s_npp.fbf = m->fbf_applied; s_npp.rs = m->rs;
        s_npp.n_targets = s_np.n_targets; s_npp.zslot = s_np.zslot; memcpy(s_npp.targets, s_np.targets, sizeof s_npp.targets);
        s_npn[7]++;
        return 0;
    }

    /* (pc_draws) the collected draws stay collected while this one is of their pass, and, when it is drawn at once (a
     * skinned mesh), while it may go before them: all of one order-free class, its own */
    const int coll = pcd_on();
    const int cs = skin && coll && pcd_skin_on() && pcd_skin_ok(m, ms);   /* a piece of a character that can be collected too */
    if (g_pcd_n) {
        if (!pcd_same_pass() || g_eng_city_due) rsx_pcd_flush(PCD_WHY_PASS);
        else if (skin && !cs && !pcd_may_pass(m, ms)) rsx_pcd_flush(PCD_WHY_SKIN);
    }

    if (!np_draw_ready(m, &fpb_new)) return 0;
    const u32 fp_bytes = m->fpb_bytes;
    float* const xf = s_np.xf; const u32 zslot = s_np.zslot;
    NPT(2);
    int sk_set = 0;                       /* (pc_draws) collected: recorded with its batch */
    /* (city) a draw that teaches a material is drawn at once: its binds are read back */
    if (coll && !skin && !g_eng_city_due) { pcd_dyn d; pcd_dyn_regs(&d, m); pcd_take(m, me, xf, &d); NPT(6); goto np_drawn; }
    if (cs) {
        rsx_be_skin sk;
        eng_set_skin(ms->e0, ms->n); sk_set = 1;
        if (g.be->skin_take(g.be->user, m->pipeline, &sk)) { pcd_take_skin(m, ms, xf, &sk); s_npsn[0]++; NPT(6); goto np_drawn; }
        rsx_pcd_sync(PCD_WHY_SKIN);       /* nothing prepared for it: below, as ever */
    }
    /* (drawpath) PS3_PC_DRAWRUN: the same material as the previous native draw, nothing else moved -> appended to the
     * backend's open run of it; the backend refuses (0, nothing done) when its side moved, then the normal way */
    if (__builtin_expect(s_drun < 0, 0)) {
        const char* e = getenv("PS3_PC_DRAWRUN"); s_drun = !(e && *e == '0');
        fprintf(stderr, "[pcr-native] draws of one material appended to the GPU's merged run (PS3_PC_DRAWRUN): %s\n", s_drun ? "on" : "off");
    }
    if (!skin && prev_m == (const void*)m && s_drun > 0 && g.be->draw_run_append) {
        const u32 sh = rsx_dsp_reg(&g.rsx, M_SCISSOR_HORIZONTAL), sv = rsx_dsp_reg(&g.rsx, M_SCISSOR_VERTICAL);
        const u32 sr = rsx_dsp_reg(&g.rsx, M_STENCIL_FUNC_REF);
        const u32 pf = rsx_dsp_reg(&g.rsx, M_POLY_OFFSET_FILL), ps = rsx_dsp_reg(&g.rsx, M_POLY_OFFSET_SCALE),
                  pb = rsx_dsp_reg(&g.rsx, M_POLY_OFFSET_BIAS);
        const int po = __atomic_load_n(&s_poly_offset, __ATOMIC_RELAXED), cl = __atomic_load_n(&s_depth_clamp, __ATOMIC_RELAXED);
        if (!rech && !fpb_new && !s_np.full && m->pipeline == s_np.pipeline && m->tex_sig == s_np.tex_sig &&
            sh == s_np.dyn[0] && sv == s_np.dyn[1] && sr == s_np.dyn[2] &&
            (!g.be->set_depth_bias || (pf == s_np.dyn[3] && ps == s_np.dyn[4] && pb == s_np.dyn[5] && po == s_np.dyn_poly)) &&
            (!g.be->set_depth_clamp || cl == s_np.dyn_clamp)) {
            if (g.be->draw_run_append(g.be->user, g.rsx.constants, g.vpc_lo, g.vpc_n, xf, 8u * sizeof(float), ENG_VP_CB_BYTES,
                                      g.rsx.const_gen, me->vbuf, me->vcount, me->stride, me->ibuf, me->icount)) {
                s_drun_n[0]++;
                NPT(6);
                goto np_drawn;
            }
            s_drun_n[1]++;
        } else s_drun_n[2]++;
    }
    if (s_np.full) {   /* a kept pass: what the engine's whole tail binds for the pass, once for the list */
        u32 handles[RSX_BE_MAX_COLOR_TARGETS];
        for (u32 i = 0; i < s_np.n_targets; i++) handles[i] = g.surfaces[s_np.targets[i]].handle;
        g.be->bind_targets(g.be->user, handles, s_np.n_targets, zslot != ENG_INVALID ? g.zdepths[zslot].handle : 0u);
        if (g.be->set_hud && s_np.hud_v >= 0) g.be->set_hud(g.be->user, s_np.hud_v, s_np.hud_w);
        { const float W = s_np.sf.clip_w ? (float)s_np.sf.clip_w : (float)g.width, H = s_np.sf.clip_h ? (float)s_np.sf.clip_h : (float)g.height;
          const float fxk = s_np.tkq > 4u ? (float)s_np.tkq * 0.25f : 1.0f;
          g.be->set_viewport(g.be->user, 0.0f, 0.0f, W * fxk, H * fxk); }
        { u32 vt[RSX_BE_MAX_VERTEX_TEXTURES]; rsx_be_sampler_desc vs[RSX_BE_MAX_VERTEX_TEXTURES];
          memset(vt, 0, sizeof vt); memset(vs, 0, sizeof vs);
          g.be->bind_vertex_textures(g.be->user, vt, vs, 0u); }
        s_np.full = 0;
    }
    if (m->pipeline != s_np.pipeline) { g.be->bind_pipeline(g.be->user, m->pipeline); s_np.pipeline = m->pipeline; }
    if (m->tex_sig != s_np.tex_sig) { g.be->bind_textures(g.be->user, m->textures, m->samplers, m->tex_mask); s_np.tex_sig = m->tex_sig; }
    NPT(3);
    if (g.be->vs_constants_gen) g.be->vs_constants_gen(g.be->user, g.rsx.const_gen);
    g.be->bind_vs_constants_range(g.be->user, g.rsx.constants, g.vpc_lo, g.vpc_n, xf, 8u * sizeof(float), ENG_VP_CB_BYTES);
    g.be->bind_ps_constants(g.be->user, m->fpb, fp_bytes);
    NPT(4);
    { const u32 sh = rsx_dsp_reg(&g.rsx, M_SCISSOR_HORIZONTAL), sv = rsx_dsp_reg(&g.rsx, M_SCISSOR_VERTICAL);
      if (sh != s_np.dyn[0] || sv != s_np.dyn[1]) { u32 sc[4]; np_scissor(sh, sv, sc); g.be->set_scissor(g.be->user, sc[0], sc[1], sc[2], sc[3]);
                                                     s_np.dyn[0] = sh; s_np.dyn[1] = sv; }
      const u32 sr = rsx_dsp_reg(&g.rsx, M_STENCIL_FUNC_REF);
      if (sr != s_np.dyn[2]) { g.be->set_stencil_ref(g.be->user, sr & 0xFFu); s_np.dyn[2] = sr; }
      const u32 pf = rsx_dsp_reg(&g.rsx, M_POLY_OFFSET_FILL), ps = rsx_dsp_reg(&g.rsx, M_POLY_OFFSET_SCALE),
                pb = rsx_dsp_reg(&g.rsx, M_POLY_OFFSET_BIAS);
      const int po = __atomic_load_n(&s_poly_offset, __ATOMIC_RELAXED);
      if (g.be->set_depth_bias && (pf != s_np.dyn[3] || ps != s_np.dyn[4] || pb != s_np.dyn[5] || po != s_np.dyn_poly)) {
          s_shres_bias_k = eng_shres_bias_k(s_np.tkq, s_np.targets[0]);
          eng_apply_depth_bias(s_np.sf.zeta_offset, &m->rs);
          s_np.dyn[3] = pf; s_np.dyn[4] = ps; s_np.dyn[5] = pb; s_np.dyn_poly = po;
      }
      const int cl = __atomic_load_n(&s_depth_clamp, __ATOMIC_RELAXED);
      if (g.be->set_depth_clamp && cl != s_np.dyn_clamp) { eng_apply_depth_clip(s_np.sf.zeta_offset, &m->rs, s_np.vpt.scale[1]); s_np.dyn_clamp = cl; } }
    NPT(5);
    /* the backend's fast record when it holds (nothing bound since its last draw but this draw's buffers and
     * constants: it checks that itself and records in full otherwise) */
    if (skin) {   /* (small spoons 2) the palette of this draw, the owned rows of the run, the indexes on the GPU */
        if (!sk_set) eng_set_skin(ms->e0, ms->n);
        if (g_np_stats > 0) g_nsk[9] += __builtin_ia32_rdtsc() - _np_t;
        if (ms->at && pcd_skin_on()) (void)nps_regs(ms, m);
        else if (ms->at)
            for (u32 c = ms->cslots; c; c &= c - 1u) {   /* (skin-store) the register values as they are now */
                const u32 i = (u32)__builtin_ctz(c);
                float v[4]; nps_const(m->layout.attrs[i], v);
                memcpy(ms->raw + ms->at[i].offset, v, 16);
            }
        g.be->draw_raw_ib(g.be->user, RSX_TOPOLOGY_TRIANGLES, ms->at ? ms->at : m->raw_attr, m->raw_n, ms->raw, ms->raw_bytes, ms->n, ms->ibuf, ms->icount);
        if (rsx_vk_raw_ib_failed()) { s_npsn[5]++; s_dl.valid = 0; return 0; }   /* not drawn: the engine's way (binds stay valid) */
        s_npsn[0]++;
    } else if (g.be->draw_vbuf_ib_again) g.be->draw_vbuf_ib_again(g.be->user, RSX_TOPOLOGY_TRIANGLES, me->vbuf, me->vcount, me->stride, me->ibuf, me->icount);
    else g.be->draw_vbuf_ib(g.be->user, RSX_TOPOLOGY_TRIANGLES, me->vbuf, me->vcount, me->stride, me->ibuf, me->icount);
    NPT(6);
np_drawn:
    ENG_CITY_DREW();
    np_draw_done(m, me);
    s_np.last_m = skin ? NULL : (const void*)m;   /* (drawpath) the next draw may append to this one's run */
    if (!skin) { s_np_lmat = m; s_np_lmesh = me; }
    NPT(7);
    if (g_np_stats > 0) { g_nst_n++; if (skin) g_nsk[8]++; }
    return 1;
}
#include "pc_draws_fast.inc"   /* (pc_draws) PS3_PC_DRAWS_LISTS: a compiled list's draw */

/* rsx_pcr_lists.c's [pcr-native] line adds this one */
void rsx_pcr_native_report(u32 frame)
{
    if (!np_on() || !s_npm || frame % 600u) return;
    static u64 p[12];
    const double f = 600.0;
#define D(i) ((double)(s_npn[i] - p[i]) / f)
    fprintf(stderr, "[pcr-native] executor per frame: native draws %.0f | declined: off/conditions %.0f, material new %.0f, "
            "material stale %.0f (rechecked ok %.0f), mesh new %.0f, mesh stale %.0f | captured: materials %.0f, meshes %.0f, refused %.0f / %.0f\n",
            D(6), D(0), D(1), D(2), D(5), D(3), D(4), D(8), D(9), D(10), D(11));
    { static u64 pd[3];   /* (drawpath) */
      fprintf(stderr, "[pcr-native] PS3_PC_DRAWRUN per frame: appended to the GPU's merged run %.0f, refused by the backend %.0f,"
              " same material but state moved %.0f\n", (s_drun_n[0] - pd[0]) / f, (s_drun_n[1] - pd[1]) / f, (s_drun_n[2] - pd[2]) / f);
      memcpy(pd, s_drun_n, sizeof pd); }
    { static u64 pr[5]; fprintf(stderr, "[pcr-native] materials refused per frame: textures not ok %.1f, no pipeline %.1f, vertex textures %.1f, no fp block %.1f, vp constants full %.1f\n",
        (s_nprf[0] - pr[0]) / f, (s_nprf[1] - pr[1]) / f, (s_nprf[2] - pr[2]) / f, (s_nprf[3] - pr[3]) / f, (s_nprf[4] - pr[4]) / f);
      memcpy(pr, s_nprf, sizeof pr);
      static u64 pt[16]; fprintf(stderr, "[pcr-native] textures not ok per frame, by site (draw engine line; -1 depth bounds, -2 fb fetch, -3 vertex textures):");
      for (u32 k = 0; k < s_ntv_n; k++) { fprintf(stderr, " %d:%.1f", s_ntv_site[k], (s_ntv_cnt[k] - pt[k]) / f); pt[k] = s_ntv_cnt[k]; }
      fprintf(stderr, "\n"); }
    { static u64 pp[8], pl[2]; static u32 lsg, lzg; fprintf(stderr, "[pcr-native] passes per frame: lists on a kept pass %.1f, lists whose first draw went to the engine %.1f"
                                        " (no such pass %.1f, its slot another pass's %.1f, target tables moved %.1f), passes kept %.1f; at the first draw: tried %.1f, found %.1f;"
                                        " kept good by their own targets %.1f; targets made %.2f, depth targets made %.2f\n",
        (s_nppn[0] - pp[0]) / f, (s_nppn[1] - pp[1]) / f, (s_nppn[3] - pp[3]) / f, (s_nppn[4] - pp[4]) / f, (s_nppn[5] - pp[5]) / f,
        (s_nppn[2] - pp[2]) / f, (double)(s_np_late_n[0] - pl[0]) / f, (double)(s_np_late_n[1] - pl[1]) / f, (s_nppn[6] - pp[6]) / f,
        (double)(u32)(s_surf_gen - lsg) / f, (double)(u32)(s_dl_zgen - lzg) / f);
      memcpy(pp, s_nppn, sizeof pp); memcpy(pl, s_np_late_n, sizeof pl); lsg = s_surf_gen; lzg = s_dl_zgen; }
#undef D
    memcpy(p, s_npn, sizeof p);
    fprintf(stderr, "[spoonfix] native frame %u (cumulative): passes %u slots, thrown out %llu (drawn in the last 30 frames %llu), "
            "grown %llu | materials %u, thrown out %llu (hot %llu), grown %llu | skinned meshes %u, thrown out %llu (hot %llu), grown %llu, %u in use, aged out %llu\n",
            frame, s_npps_n, (unsigned long long)s_nsp.pass_ev, (unsigned long long)s_nsp.pass_hot, (unsigned long long)s_nsp.pass_grow,
            s_npm_n, (unsigned long long)s_nsp.mat_ev, (unsigned long long)s_nsp.mat_hot, (unsigned long long)s_nsp.mat_grow,
            s_nps ? s_nps_n : 0u, (unsigned long long)s_nsp.nps_ev, (unsigned long long)s_nsp.nps_hot, (unsigned long long)s_nsp.nps_grow,
            s_nps_used, (unsigned long long)s_nps_aged);
    pcd_report(600.0);
    nml_report();
    if (s_nps_on > 0) { static u64 q[8], qc[6], qd[6]; fprintf(stderr, "[pcr-skin] per frame: skinned owned meshes drawn natively %.1f | declined: no material %.1f,"
        " no mesh %.1f, backend refused %.1f | captured: materials %.1f, meshes %.1f | capture skipped: no engine skin draw %.1f,"
        " pass %.1f, raw %.1f, material %.1f, mesh run %.1f | kept data: compared %.1f, changed %.2f, %.1f KB kept, rechecks %.1f, not proven %.1f, moving %.1f\n",
        (s_npsn[0] - q[0]) / f, (s_npsn[1] - q[1]) / f, (s_npsn[2] - q[2]) / f, (s_npsn[5] - q[5]) / f, (s_npsn[3] - q[3]) / f, (s_npsn[4] - q[4]) / f,
        (s_npcx[0] - qc[0]) / f, (s_npcx[1] - qc[1]) / f, (s_npcx[2] - qc[2]) / f, (s_npcx[3] - qc[3]) / f, (s_npcx[4] - qc[4]) / f,
        (s_npsd[0] - qd[0]) / f, (s_npsd[1] - qd[1]) / f, s_npsd[2] / 1024.0, (s_npsd[3] - qd[3]) / f, (s_npsd[4] - qd[4]) / f, (s_npsd[5] - qd[5]) / f);
      memcpy(q, s_npsn, sizeof q); memcpy(qc, s_npcx, sizeof qc); memcpy(qd, s_npsd, sizeof qd); }
    if (s_np_own > 0) { static u64 q[6]; fprintf(stderr, "[pcr-own] per frame: meshes owned %.1f, owned pages written %.1f, meshes dropped %.1f, resets %.2f | draws: owned %.0f, proven %.0f | nodes %u\n",
        (s_npo_st[0] - q[0]) / f, (s_npo_st[1] - q[1]) / f, (s_npo_st[2] - q[2]) / f, (s_npo_st[3] - q[3]) / f, (s_npo_st[4] - q[4]) / f, (s_npo_st[5] - q[5]) / f, s_npo_n);
      memcpy(q, s_npo_st, sizeof q); }
    if (s_np_ownbuf > 0) { static u64 q[6]; fprintf(stderr, "[pcr-ownbuf] per frame: meshes given their buffers %.1f, meshes whose buffer went %.1f, list compactions %.2f, out of nodes %.2f | check (=2): missed %.0f, stricter %.1f | nodes %u\n",
        (s_npb_st[0] - q[0]) / f, (s_npb_st[1] - q[1]) / f, (s_npb_st[2] - q[2]) / f, (s_npb_st[3] - q[3]) / f, (s_npb_st[4] - q[4]) / f, (s_npb_st[5] - q[5]) / f, s_npb_live);
      memcpy(q, s_npb_st, sizeof q); }
    { static u64 rp[10]; fprintf(stderr, "[pcr-native] material recheck failures per frame: switches %.1f, vp %.1f, vp bytes %.1f, fp %.1f, fp bytes %.1f, vertex textures %.1f, textures %.1f, target tables %.1f; new handles taken %.1f; moved programs taken %.1f, program changes inside lists %.1f\n",
        (s_nprc[0] - rp[0]) / f, (s_nprc[1] - rp[1]) / f, (s_nprc[2] - rp[2]) / f, (s_nprc[3] - rp[3]) / f, (s_nprc[4] - rp[4]) / f, (s_nprc[5] - rp[5]) / f, (s_nprc[6] - rp[6]) / f, (s_nprc[7] - rp[7]) / f, (s_nprc[8] - rp[8]) / f, (s_nprc[9] - rp[9]) / f, (double)(s_np_fpl_moves - s_np_fpl_mv0) / f); s_np_fpl_mv0 = s_np_fpl_moves;
      memcpy(rp, s_nprc, sizeof rp); }
    if (g_np_stats > 0 && g_nst_n) {
        static u64 q[12], qn, t0n, t0c;
        struct timespec ts; timespec_get(&ts, TIME_UTC);
        const u64 nowns = (u64)ts.tv_sec * 1000000000ull + (u64)ts.tv_nsec, nowc = __builtin_ia32_rdtsc();
        if (t0n) {
            const double tpn = (double)(nowc - t0c) / (double)(nowns - t0n);   /* ticks per ns */
            const double n = (double)(g_nst_n - qn);
            fprintf(stderr, "[pcr-native] stages ns/native draw (%.0f draws/frame): keys+material %.0f, mesh %.0f, prep %.0f, binds %.0f,"
                    " constants %.0f, dynamic %.0f, draw call %.0f, after %.0f | per frame: list ops %.3f ms, engine draws of lists %.3f ms\n",
                    n / f, (g_nst[0] - q[0]) / tpn / n, (g_nst[1] - q[1]) / tpn / n, (g_nst[2] - q[2]) / tpn / n, (g_nst[3] - q[3]) / tpn / n,
                    (g_nst[4] - q[4]) / tpn / n, (g_nst[5] - q[5]) / tpn / n, (g_nst[6] - q[6]) / tpn / n, (g_nst[7] - q[7]) / tpn / n,
                    (g_nst[8] - q[8]) / tpn / 1e6 / f, (g_nst[9] - q[9]) / tpn / 1e6 / f);
        }
        { static u64 k[16]; u64 d[16]; for (int i = 0; i < 16; i++) { d[i] = g_nsk[i] - k[i]; k[i] = g_nsk[i]; }   /* (skin-store) */
          if (t0n && d[8] && d[11]) {
              const double tpn = (double)(nowc - t0c) / (double)(nowns - t0n), n = (double)d[8] * tpn, ln = (double)d[11] * tpn;
              fprintf(stderr, "[pcr-skin] stages ns/skinned native draw (%.0f draws/frame): keys+material %.0f, mesh %.0f, prep %.0f, binds %.0f, constants %.0f, dynamic %.0f,"
                      " draw call %.0f (set_skin %.0f of it), after %.0f | a list with a skinned piece (%.0f/frame) %.0f ns whole, %.0f its pick-up\n",
                      (double)d[8] / f, d[0] / n, d[1] / n, d[2] / n, d[3] / n, d[4] / n, d[5] / n, d[6] / n, d[9] / n, d[7] / n, (double)d[11] / f, d[10] / ln, d[12] / ln);
          } }
        t0n = nowns; t0c = nowc; memcpy(q, g_nst, sizeof q); qn = g_nst_n;
    }
    if (s_npv > 0) {
        static u64 q[NPV_N];
#define V(i) ((double)(s_npvn[i] - q[i]) / f)
        fprintf(stderr, "[pcr-verify] per frame: checked %.0f, differing %.1f -- engine dropped %.1f, pipeline %.1f, textures %.1f,"
                " vbuf %.1f, vcount %.1f, ibuf %.1f, icount %.1f, stride %.1f, vp-range %.1f, fp-block %.1f, render-state %.1f,"
                " targets %.1f, viewport %.1f\n", V(NPV_CHECKED), V(NPV_BAD), V(NPV_DROPPED), V(NPV_PIPE), V(NPV_TEX), V(NPV_VBUF),
                V(NPV_VCOUNT), V(NPV_IBUF), V(NPV_ICOUNT), V(NPV_STRIDE), V(NPV_VPC), V(NPV_FPC), V(NPV_RS), V(NPV_TARGETS), V(NPV_VIEWPORT));
#undef V
        memcpy(q, s_npvn, sizeof q);
    }
}
