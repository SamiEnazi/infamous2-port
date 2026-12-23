/* pc_city_recipes.inc -- the city's pipelines and programs before play (PS3_VK_CITY_TITLE; included by pc_city_vk.inc).
 *
 * A city pipeline is one of the backend's pipelines with one drawing kind of the registry: its two programs are that
 * pipeline's texts, rewritten (pc_city_hlsl.h, vk_bindless_hlsl.h). Nobody but the city's own thread knew them, so a new
 * player's first session translated 119-132 programs and made some 130 pipelines while it was played (2026-12-23), and
 * neither the title's work nor --prepare-shaders nor their count said a word about it.
 *
 * So a city pipeline has a recipe like any other: which two plain programs (by the keys the other lists name them by), the
 * render state, the targets, and the kind -- where each constant register comes from and how the vertices lie. Numbers only,
 * no program of the game. city.rcp in the shader cache's folder holds this PC's, assets/pipelines/city.rcp the shipped
 * ones. After the harvest the title's workers make each from the texts it kept (vk_title_work.inc); the city takes them
 * the moment it first sees one (ca_ask), without a thread between. What no recipe names is made by the city's own thread as
 * before and becomes a recipe. The programs are in the shader cache like all others, not in a file of the city's own.
 *
 * PS3_VK_CITY_TITLE=0: city_pipes.bin as before (pc_city_pipes.inc). So too where the title makes no recipes' shaders
 * (PS3_VK_KEY_TURN=0, PS3_VK_TEXT_AHEAD=0, no shader cache).
 *
 * THREADS. ca_ask: the backend's. ca_work, ca_save: the city's own thread. vk_ca_item, vk_ca_merge: the title's workers.
 * The table only grows and never moves; what is in an entry before CA_READY belongs to who set CA_MAKING, r's last fields
 * are under the lock. */
#define CA_MAGIC  "PS3CITYR"
#define CA_HEADER 32u
#define CA_MAX    4096u
typedef struct {
    vk_sc_key vs, fs;               /* the plain programs' keys; 0: the depth-only program (k_city_depth_vs) */
    rsx_be_render_state rs;
    u32 rt_count, pass, flags, ncon;            /* pass, flags, ncon, slot, con: struct city_shader's, as far as its text goes */
    struct city_layout lay;
    u16 slot[64]; struct city_const con[64];
    /* -- not part of what it is -- */
    u32 clamps;                     /* bit c: drawn as variant c (CV_VARIANTS) */
    u32 uses, last_day;             /* runs that drew with it; days since 1970, 1 = shipped */
    u32 zero;
} ca_rec;
enum { CA_WAIT = 0, CA_MAKING, CA_READY, CA_FAILED };
typedef struct {
    u64 h; ca_rec r;
    u32 vj, fj;                     /* the harvest's jobs its two texts are of, + 1 */
    volatile int st; volatile u32 have;         /* bit c: p[c] is there */
    struct city_vs_info info; const char* why;
    VkPipeline p[CV_VARIANTS];
    u8 listed, asked, title;        /* an item of the title's; drawn with in this run; made there */
} ca_ent;
static struct {
    int on;                         /* 1, -1; 0 = vk_ca_start has not run */
    city_lock lk;
    ca_rec* raw; u32 nraw, nship; u8* mapped;   /* the lists as read, the shipped one first; 1 = it is an entry */
    ca_ent* e; volatile u32 n; u32* map;        /* map: entry + 1 by h, 4 * CA_MAX */
    volatile int quit, busy;
    int dirty; u64 t_save;
    u32 lost, full; volatile u32 made, refused;
} s_ca;

static u64 ca_id(const ca_rec* r)
{
    rsx_be_render_state rs = r->rs;
    rs.alpha_test_enable = rs.alpha_func = rs.alpha_ref_raw = rs.alpha_ref_format = rs.rt_fp16 = 0;       /* (as vk_pw_hash) */
    if (vk_pw_canon_on()) vk_pw_canon(&rs, r->rt_count);
    u64 h = vk_pw_mix(VK_SC_SEED_B, r, 2u * sizeof(vk_sc_key));
    h = vk_pw_mix(h, &rs, sizeof rs);
    h = vk_pw_mix(h, &r->rt_count, offsetof(ca_rec, clamps) - offsetof(ca_rec, rt_count));
    h ^= h >> 29; h *= 0xBF58476D1CE4E5B9ull; h ^= h >> 32;
    return h ? h : 1u;
}
static u32 ca_slot(u64 h)                               /* where in the map it is, or would be. Locked */
{
    u32 i = (u32)(h ^ h >> 32) & (4u * CA_MAX - 1u);
    while (s_ca.map[i] && s_ca.e[s_ca.map[i] - 1u].h != h) i = (i + 1u) & (4u * CA_MAX - 1u);
    return i;
}
/* the entry of a recipe, a new one if there is none. Locked. NULL = no room */
static ca_ent* ca_ent_of(const ca_rec* r)
{
    const u64 h = ca_id(r);
    const u32 i = ca_slot(h);
    ca_ent* a;
    if (s_ca.map[i]) {
        a = &s_ca.e[s_ca.map[i] - 1u];
        a->r.clamps |= r->clamps;
        if (r->uses > a->r.uses) a->r.uses = r->uses;
        if (r->last_day > a->r.last_day) a->r.last_day = r->last_day;
        return a;
    }
    if (s_ca.n == CA_MAX) { if (!s_ca.full++) VK_LOG("[city] %u recipes kept: the pipelines of new ones are not made ahead at the next start\n", CA_MAX); return NULL; }
    a = &s_ca.e[s_ca.n];
    a->h = h; a->r = *r;
    s_ca.map[i] = ++s_ca.n;
    return a;
}

/* ---- the lists ---- */
static int ca_rec_ok(const ca_rec* r)
{
    return r->rt_count >= 1u && r->rt_count <= RSX_BE_MAX_COLOR_TARGETS && r->ncon <= 64u && r->lay.nattr <= PC_CITY_ATTRS && r->pass < CITY_PASS_COUNT &&
           r->clamps && r->clamps < 1u << CV_VARIANTS && (r->lay.stride || !(r->vs.a | r->vs.b)) && r->lay.stride <= 2048u;
}
static void ca_read(u8* f, size_t size, int shipped, const char* from)
{
    if (!f) return;
    u32 v[4] = { 0 }, n = 0; u64 h = 0;
    if (size >= CA_HEADER) { memcpy(v, f + 8, 16); memcpy(&h, f + 24, 8); }
    if (size < CA_HEADER || memcmp(f, CA_MAGIC, 8) || v[0] != 1u || v[1] != (u32)sizeof(ca_rec) || size - CA_HEADER != (size_t)v[2] * sizeof(ca_rec) ||
        v[2] > CA_MAX || vk_sc_blob_hash(f + CA_HEADER, size - CA_HEADER) != h)
        VK_LOG("[city] %s: another version, or damaged: left out\n", from);
    else {
        ca_rec* q = (ca_rec*)realloc(s_ca.raw, (size_t)(s_ca.nraw + v[2] + 1u) * sizeof *q);
        if (q) {
            s_ca.raw = q;
            for (u32 i = 0; i < v[2]; i++) {
                ca_rec* r = &q[s_ca.nraw];
                memcpy(r, f + CA_HEADER + (size_t)i * sizeof *r, sizeof *r);
                if (shipped) r->last_day = 1u;
                else if (vk_pw_today() - r->last_day >= s_pw_keep_days && r->last_day < vk_pw_today()) continue;
                if (ca_rec_ok(r)) { s_ca.nraw++; n++; }
            }
        }
        VK_LOG("[city] %u recipes of its pipelines from %s\n", n, from);
    }
    free(f);
}
static u8* ca_shipped(size_t* size, char* path, size_t cap)    /* beside the other shipped lists */
{
    static const char name[] = "city.rcp";
    const char* e = getenv("PS3RECOMP_VK_PIPE_SHIPPED");
    if (e && *e) {
        if (e[0] == '0' && !e[1]) return NULL;
        size_t at = strlen(e);
        while (at && e[at - 1u] != '/' && e[at - 1u] != '\\') at--;
        if (at + sizeof name > cap) return NULL;
        memcpy(path, e, at); memcpy(path + at, name, sizeof name);
        return vk_sc_read_all(path, size);
    }
    const char* base = SDL_GetBasePath();
    char b[VK_SC_PATH];
    snprintf(b, sizeof b, "%s", base ? base : "");
    for (int up = 0; up < 5 && b[0]; up++) {
        snprintf(path, cap, "%sassets/pipelines/%s", b, name);
        u8* f = vk_sc_read_all(path, size);
        if (f) return f;
        const size_t n = strlen(b);
        if (n + 3u < sizeof b) memcpy(b + n, "../", 4);
    }
    return NULL;
}
static int cv_layouts(void);
/* vk_pa_start (the backend's thread, before any worker): the lists, and what a pipeline of the city's is made with */
static void vk_ca_start(void)
{
    char path[VK_SC_PATH];
    size_t size = 0;
    s_ca.on = -1;
    if (!vk_tw_env("PS3_VK_CITY_TITLE", 1) || !vk_tw_turn_on() || !vk_ta_on() || !cv_layouts()) return;
    s_ca.e = (ca_ent*)calloc(CA_MAX, sizeof *s_ca.e); s_ca.map = (u32*)calloc(4u * CA_MAX, sizeof *s_ca.map);
    if (!s_ca.e || !s_ca.map) return;
    u8* f = ca_shipped(&size, path, sizeof path);
    ca_read(f, size, 1, path);
    s_ca.nship = s_ca.nraw;
    if (vk_sc_join(path, sizeof path, s_sc.dir, "city.rcp") == 0) { size = 0; f = vk_sc_read_all(path, &size); ca_read(f, size, 0, path); }
    s_ca.mapped = (u8*)calloc(s_ca.nraw + 1u, 1);
    if (!s_ca.mapped) s_ca.nraw = s_ca.nship = 0;
    s_ca.on = 1;
}
static u32 vk_ca_count(void) { return s_ca.on > 0 ? s_ca.nraw : 0u; }
static u8* ca_file(const ca_rec* r, u32 n, u8 head[CA_HEADER])
{
    const u32 v[4] = { 1u, (u32)sizeof(ca_rec), n, 0u };
    const u64 h = vk_sc_blob_hash((const u8*)r, (size_t)n * sizeof *r);
    memcpy(head, CA_MAGIC, 8); memcpy(head + 8, v, 16); memcpy(head + 24, &h, 8);
    return head;
}
/* the city's thread: this PC's list, when it has something new (at most every ten seconds, and at the end) */
static void ca_save(int now)
{
    if (s_ca.on <= 0 || !s_ca.dirty) return;
    const u64 t = ps3_ft_now();
    if (!now && t - s_ca.t_save < 10000000000ull) return;
    s_ca.t_save = t;
    ca_rec* out = (ca_rec*)malloc((size_t)(CA_MAX + s_ca.nraw) * sizeof *out);
    if (!out) return;
    u32 n = 0;
    city_lock_take(&s_ca.lk);
    for (u32 i = 0; i < s_ca.n; i++) if (s_ca.e[i].r.last_day > 1u) out[n++] = s_ca.e[i].r;
    for (u32 i = s_ca.nship; i < s_ca.nraw && n < CA_MAX; i++)      /* those whose programs are not known (yet, or under these settings) */
        if (!s_ca.mapped[i] && !s_ca.map[ca_slot(ca_id(&s_ca.raw[i]))]) out[n++] = s_ca.raw[i];
    s_ca.dirty = 0;
    city_lock_give(&s_ca.lk);
    char path[VK_SC_PATH]; u8 head[CA_HEADER];
    if (n && vk_sc_join(path, sizeof path, s_sc.dir, "city.rcp") == 0) (void)vk_sc_write_file(path, ca_file(out, n, head), CA_HEADER, out, (size_t)n * sizeof *out);
    free(out);
}
static void vk_ca_lists_out(const char* dir)            /* PS3_VK_RECIPES_OUT: every one that was made, with today's keys */
{
    if (s_ca.on <= 0) return;
    ca_rec* out = (ca_rec*)malloc((size_t)CA_MAX * sizeof *out);
    u32 n = 0;
    if (!out) return;
    city_lock_take(&s_ca.lk);
    for (u32 i = 0; i < s_ca.n; i++) {
        if (__atomic_load_n(&s_ca.e[i].st, __ATOMIC_ACQUIRE) != CA_READY) continue;
        out[n] = s_ca.e[i].r;
        if (!out[n].uses && out[n].last_day > 1u) out[n].uses = 1u;
        out[n++].last_day = 0;
    }
    city_lock_give(&s_ca.lk);
    u8 head[CA_HEADER];
    vk_tw_file(dir, "city.rcp", ca_file(out, n, head), CA_HEADER, (const u8*)out, (size_t)n * sizeof *out);
    VK_LOG("[title] lists to ship: %u pipelines of the city -> %s\n", n, dir);
    free(out);
}

/* ---- making one ---- */
/* a text's module, its SPIR-V from this session, the shader cache or, at last, the translator (and into the cache). The city's thread */
static VkShaderModule ca_module(const char* text, int stage, u32* spv, char* log, u32 log_size)
{
    const vk_sc_key k = vk_sc_spv_key(VK_SC_VERSION, s_sc.fp, s_sc.frag_rcp, stage, text);
    const vk_scp_ent* e;
    char path[VK_SC_PATH];
    size_t got = 0; u32 n = 0;
    const int have = vk_sc_spv_path(path, sizeof path, s_sc.dir, k) == 0;
    if (vk_pw_spv_copy(k, spv, VK_SPV_WORDS, &n, 0)) return cp_shader(spv, 4u * n);
    vk_scp_wait();
    if ((e = vk_scp_get(k)) != NULL) return cp_shader(e->w, 4u * e->n);
    if (have && !vk_scn_absent(k) && vk_sc_read_into(path, spv, (size_t)VK_SPV_WORDS * 4u, &got) == 0 && vk_sc_spirv_ok(spv, got)) return cp_shader(spv, (u32)got);
    if (rsx_hlsl_to_spirv(text, stage, spv, VK_SPV_WORDS, &n, log, log_size) != 0 || !n) return VK_NULL_HANDLE;
    s_cp.translated++;
    if (have && vk_sc_spirv_ok(spv, (size_t)n * 4u)) { (void)vk_hv_write(path, spv, (size_t)n * 4u); vk_pw_keep(k, spv, n); }
    return cp_shader(spv, 4u * n);
}
static VkShaderModule ca_text(const char* text, int stage, int title, u32* spv, char* log, u32 log_size)
{
    if (!title) return ca_module(text, stage, spv, log, log_size);
    vk_sc_key k;
    vk_hv_text(text, stage, &k, spv, log, log_size);
    return vk_pw_module(k, spv);                        /* (the prewarm's: it goes when the pass is over) */
}
/* The pipelines `clamps` of an entry that is this thread's (CA_MAKING), or whose pipelines nobody else adds to any more.
 * NULL = made; else why not. *later: another try may do better */
static const char* ca_make(ca_ent* a, const char* vs, const char* fs, u32 clamps, int title, int* later, u32* spv, char* log, u32 log_size)
{
    const int plain = (a->r.vs.a | a->r.vs.b) != 0;
    const char* why = NULL;
    struct city_vs_info info; memset(&info, 0, sizeof info);
    char *tv = NULL, *tf = NULL;
    *later = 0; log[0] = 0;
    if (plain) {
        struct city_shader S; memset(&S, 0, sizeof S);
        u32 f;
        S.pass = a->r.pass; S.flags = a->r.flags; S.ncon = a->r.ncon;
        memcpy(S.slot, a->r.slot, sizeof S.slot); memcpy(S.con, a->r.con, sizeof S.con);
        if ((why = city_fs_refused(fs, &f)) != NULL) return why;
        tv = city_vs_hlsl(vs, &S, &a->r.lay, &info, &why);
        if (!tv) return why ? why : "no memory";
        tf = s_cv.bindless ? vk_bl_fs_hlsl_why(fs, s_bl.nt, s_bl.ns, &why) : vk_hlsl_unarray(fs);
        if (!tf && s_cv.bindless) { free(tv); return why ? why : "no memory"; }
        why = NULL;                                     /* (it names the step it is at, also when none failed) */
    }
    const VkShaderModule mv = ca_text(plain ? tv : k_city_depth_vs, RSX_SHADER_STAGE_VERTEX, title, spv, log, log_size);
    const VkShaderModule mf = plain && mv ? ca_text(tf ? tf : fs, RSX_SHADER_STAGE_FRAGMENT, title, spv, log, log_size) : VK_NULL_HANDLE;
    free(tv); free(tf);
    if (!mv || (plain && !mf)) { why = mv ? "fragment translation" : "vertex translation"; *later = title; }
    else {
        const int first = __atomic_load_n(&a->st, __ATOMIC_ACQUIRE) != CA_READY;
        cp_pipe d; memset(&d, 0, sizeof d);
        d.rs = a->r.rs; d.rt_count = a->r.rt_count;
        if (plain) {
            d.stride = a->r.lay.stride; d.nattr = info.n;
            for (u32 i = 0; i < info.n; i++) { d.at[i].format = (u32)cv_format(info.in[i].attr, info.in[i].fmt); d.at[i].offset = info.in[i].offset; }
        }
        if (first) a->info = info;
        for (u32 c = 0; c < CV_VARIANTS; c++) {
            if (!(clamps >> c & 1u) || (a->have >> c & 1u) || (c & 1u && !s_vk_depth_clamp_ok) || (c & 2u && s_ms.n < 2u)) continue;
            d.clamp = c;
            if ((a->p[c] = cp_create(&d, mv, mf)) != VK_NULL_HANDLE) __atomic_or_fetch(&a->have, 1u << c, __ATOMIC_ACQ_REL);
        }
        if (!a->have) why = "the driver refused the pipeline";
    }
    if (!title) { if (mv) pvkDestroyShaderModule(s_vk.device, mv, NULL); if (mf) pvkDestroyShaderModule(s_vk.device, mf, NULL); }
    return why;
}
static int ca_claim(ca_ent* a)
{
    int w = CA_WAIT;
    return __atomic_compare_exchange_n(&a->st, &w, CA_MAKING, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

/* ---- the title's workers ---- */
/* the variants a recipe needs under this session's MSAA: its depth clamps, and into the twins what the main picture draws */
static u32 ca_variants(u32 seen, u32 kind)
{
    const u32 c = (seen | seen >> 2) & 3u;
    return s_ms.n > 1u && kind != CITY_PASS_SHADOW ? c << 2 : c;
}
/* After the harvest (vk_tw_merge, under its lock): the recipes under today's keys. The items for the workers: their number */
static u32 vk_ca_merge(const vk_tw_tab* pair, const vk_tw_tab* tv, const vk_tw_tab* tf, u32* item)
{
    u32 n = 0, clamps[CITY_PASS_COUNT + 1u] = { 0 };
    if (s_ca.on <= 0 || !vk_city_ms_ok()) return 0;      /* (the city is off with MSAA: nothing to make for it) */
    #define CA_KIND(r) ((r)->vs.a | (r)->vs.b ? (r)->pass : CITY_PASS_COUNT)
    for (u32 i = 0; i < s_ca.nraw; i++) clamps[CA_KIND(&s_ca.raw[i])] |= s_ca.raw[i].clamps;     /* (a pass is drawn one way: its pipelines all have it) */
    city_lock_take(&s_ca.lk);
    for (u32 i = 0; i < s_ca.nraw; i++) {
        ca_rec r = s_ca.raw[i];
        u32 vj = 0, fj = 0;
        r.clamps = ca_variants(r.clamps | clamps[CA_KIND(&r)], CA_KIND(&r));
        if (r.vs.a | r.vs.b) {
            const u32 pj = vk_tw_at(pair, VK_TW_PAIR_A(r.vs, r.fs), VK_TW_PAIR_B(r.vs, r.fs))->job;
            vj = pj ? pj : vk_tw_at(tv, r.vs.a, r.vs.b)->job; fj = pj ? pj : vk_tw_at(tf, r.fs.a, r.fs.b)->job;
            const vk_hv_job *v = vj ? &s_hv.job[vj - 1u] : NULL, *f = fj ? &s_hv.job[fj - 1u] : NULL;
            if (!v || !f || !v->ta || !f->ta || v->skin || f->fbf || f->sbl) { s_ca.lost++; continue; }
            r.vs = v->kv; r.fs = f->kf;
        }
        ca_ent* a = ca_ent_of(&r);
        if (!a) continue;
        s_ca.mapped[i] = 1;
        if (memcmp(&s_ca.raw[i].vs, &r.vs, 2u * sizeof r.vs) && r.last_day > 1u) s_ca.dirty = 1;
        if (!a->listed) { a->listed = 1; a->vj = vj; a->fj = fj; item[n++] = (u32)(a - s_ca.e) | VK_PW_CITY; }
    }
    city_lock_give(&s_ca.lk);
    #undef CA_KIND
    VK_LOG("[title] the city: %u recipes (%u shipped, %u of this PC), %u different pipelines to make; %u whose programs no shader recipe makes here\n",
           s_ca.nraw, s_ca.nship, s_ca.nraw - s_ca.nship, n, s_ca.lost);
    return n;
}
static u64 vk_ca_rank(u32 i)                            /* with the draw twins (vk_pw_rank) */
{
    const u32 u = s_ca.e[i].r.uses;
    return (u64)(u ? 4u : 5u) << 60 | (u64)(0xFFFFu - (u > 0xFFFFu ? 0xFFFFu : u)) << 44 | 255ull << 32;
}
static void vk_ca_item(u32 i, u32* spv, char* log, u32 log_size)
{
    ca_ent* const a = &s_ca.e[i];
    __atomic_add_fetch(&s_ca.busy, 1, __ATOMIC_SEQ_CST);        /* (one of the two sees the other: ca_close) */
    if (!__atomic_load_n(&s_ca.quit, __ATOMIC_SEQ_CST) && ca_claim(a)) {
        const u64 t0 = ps3_ft_now();
        const vk_ta_ent *v = a->vj ? &s_ta.e[s_hv.job[a->vj - 1u].ta - 1u] : NULL, *f = a->fj ? &s_ta.e[s_hv.job[a->fj - 1u].ta - 1u] : NULL;
        int later;
        const char* why = ca_make(a, v ? s_ta.t[v->vs - 1u].s : NULL, f ? s_ta.t[f->ps - 1u].s : NULL, a->r.clamps, 1, &later, spv, log, log_size);
        a->why = why; a->title = 1;
        __atomic_add_fetch(why ? &s_ca.refused : &s_ca.made, 1u, __ATOMIC_RELAXED);
        if (!why) __atomic_add_fetch(&s_pw.built, 1ull, __ATOMIC_RELAXED);
        __atomic_add_fetch(&s_pw.built_ns, ps3_ft_now() - t0, __ATOMIC_RELAXED);
        __atomic_store_n(&a->st, !why ? CA_READY : later ? CA_WAIT : CA_FAILED, __ATOMIC_RELEASE);
        if (why && __atomic_load_n(&s_ca.refused, __ATOMIC_RELAXED) <= 4u) VK_LOG("[title] a pipeline of the city's was not made: %s%s%.300s\n", why, log[0] ? ": " : "", log);
    }
    __atomic_sub_fetch(&s_ca.busy, 1, __ATOMIC_ACQ_REL);
    __atomic_add_fetch(&s_pw.fin, 1u, __ATOMIC_RELAXED);
}

/* ---- the city ---- */
/* a pipeline the city has not had before: its recipe, and at once what is made of it. P: the backend's, NULL = the depth-only one */
static void ca_ask(cv_pipe* e, const vk_eng_pipe* P)
{
    if (s_ca.on <= 0 || (P && (P->key_ok & 3u) != 3u)) return;
    ca_rec r; memset(&r, 0, sizeof r);
    r.rs = e->rs; r.rt_count = e->rt_count;
    if (P) {
        const struct city_shader* S = pc_city_shader(e->shader);
        const struct city_layout* L = S ? pc_city_layout(S->layout) : NULL;
        if (!L || S->ncon > 64u || L->nattr > PC_CITY_ATTRS || S->pass >= CITY_PASS_COUNT) return;
        r.vs = P->key[0]; r.fs = P->key[1];
        r.pass = S->pass; r.flags = S->flags & 1u; r.ncon = S->ncon;
        r.lay.nattr = L->nattr; r.lay.stride = L->stride;
        for (u32 i = 0; i < L->nattr; i++) { r.lay.a[i] = L->a[i]; r.lay.a[i].pad = 0; }
        memcpy(r.slot, S->slot, S->ncon * sizeof r.slot[0]); memcpy(r.con, S->con, S->ncon * sizeof r.con[0]);
    }
    r.last_day = vk_pw_today();
    city_lock_take(&s_ca.lk);
    ca_ent* a = ca_ent_of(&r);
    if (a && !a->asked) { a->asked = 1; a->r.uses++; s_ca.dirty = 1; }
    city_lock_give(&s_ca.lk);
    if (!a) return;
    e->ca = (u32)(a - s_ca.e) + 1u;
    if (__atomic_load_n(&a->st, __ATOMIC_ACQUIRE) != CA_READY) return;
    const u32 have = __atomic_load_n(&a->have, __ATOMIC_ACQUIRE);
    e->info = a->info;
    for (u32 c = 0; c < CV_VARIANTS; c++) if (have >> c & 1u) { e->p[c] = a->p[c]; s_cp.used += a->title; }
    city_lock_take(&s_cvj.lk); e->want |= have; city_lock_give(&s_cvj.lk);
    __atomic_or_fetch(&e->done, have, __ATOMIC_ACQ_REL);
}
static void ca_work(cv_pipe* e, u32 clamp, u32* spv, char* log, u32 log_size)
{
    ca_ent* const a = &s_ca.e[e->ca - 1u];
    int later, st;
    city_lock_take(&s_ca.lk);
    if (!(a->r.clamps >> clamp & 1u)) { a->r.clamps |= 1u << clamp; s_ca.dirty = 1; }
    city_lock_give(&s_ca.lk);
    if (ca_claim(a)) {
        const char* why = ca_make(a, e->vs, e->fs, 1u << clamp, 0, &later, spv, log, log_size);
        a->why = why; a->title = 0;
        if (!why) s_cp.built++;
        __atomic_store_n(&a->st, why ? CA_FAILED : CA_READY, __ATOMIC_RELEASE);
    } else {
        while ((st = __atomic_load_n(&a->st, __ATOMIC_ACQUIRE)) == CA_MAKING && !__atomic_load_n(&s_cvj.quit, __ATOMIC_ACQUIRE)) vk_pa_nap(1);
        if (st == CA_WAIT) { ca_work(e, clamp, spv, log, log_size); return; }           /* (the title gave it back) */
        if (st == CA_READY && !(a->have >> clamp & 1u)) { if (!ca_make(a, e->vs, e->fs, 1u << clamp, 0, &later, spv, log, log_size)) s_cp.built++; }
        else if (st == CA_READY) s_cp.used += a->title;
    }
    st = __atomic_load_n(&a->st, __ATOMIC_ACQUIRE);
    if (st == CA_READY && (a->have >> clamp & 1u)) {
        if (!e->done) e->info = a->info;
        e->p[clamp] = a->p[clamp];
        __atomic_or_fetch(&e->done, 1u << clamp, __ATOMIC_ACQ_REL);
    } else { e->why = a->why ? a->why : "the driver refused the pipeline"; __atomic_store_n(&e->failed, 1, __ATOMIC_RELEASE); }
}
/* the city's pipelines are no longer drawn with, its thread is over: the title's workers out of it, then all of them go */
static void ca_close(void)
{
    __atomic_store_n(&s_ca.quit, 1, __ATOMIC_SEQ_CST);          /* (in one order with busy: else it may still be on its way while busy is read) */
    while (__atomic_load_n(&s_ca.busy, __ATOMIC_SEQ_CST)) vk_pa_nap(1);
    for (u32 i = 0; i < s_ca.n; i++) for (u32 c = 0; c < CV_VARIANTS; c++) if (s_ca.e[i].p[c]) { pvkDestroyPipeline(s_vk.device, s_ca.e[i].p[c], NULL); s_ca.e[i].p[c] = VK_NULL_HANDLE; }
    if (__atomic_load_n(&s_pa.nrun, __ATOMIC_ACQUIRE) <= 0) {       /* (else a worker may still look at an item: at quit, no more) */
        free(s_ca.raw); free(s_ca.mapped); free(s_ca.e); free(s_ca.map);
        s_ca.raw = NULL; s_ca.mapped = NULL; s_ca.e = NULL; s_ca.map = NULL; s_ca.n = s_ca.nraw = s_ca.nship = 0;
    }
    s_ca.on = -1;
}
/* what the city had made while the game ran: pipelines, programs (vk_hv_stats) */
static void vk_ca_new(unsigned long long out[2]) { out[0] = s_cp.built; out[1] = s_cp.translated; }
