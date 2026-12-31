/* (shader-once, 2026-12-22) Every shader before play. Included by rsx_vulkan_backend.c after vk_pipe_async.inc (the pipeline
 * workers, the recipes, the harvest) and the draw twins.
 *
 * A player with a weak PC, an empty driver cache or a new driver played while hundreds of pipelines were still being made on
 * the few cores the game needs, and saw things appear late. Here is what makes the title do the whole of it, and quickly:
 *
 *   PS3_VK_KEY_TURN (1)      The recipes name their shaders by a key over the shader's text. The same program gets another
 *       text under other settings, on another make of GPU, after a change of the port -- and each recipe that named the old
 *       key was lost: its shaders were made, its pipeline was built when a draw asked. The harvest knows which recorded text
 *       became which: the recipes are turned to today's keys, the player's own and the shipped ones, also those recorded
 *       under other settings (another context). Several recorded texts that are one today are made once. 0: a recipe whose
 *       keys changed is left out, as before.
 *   PS3_VK_TWIN_TITLE (1)    The bindless draw twins (vk_dmerge.inc) of the pipelines the lists name are made here as well,
 *       after the pipelines. Their text holds this device's table sizes, so no shipped list can carry them: a first start
 *       translated some 240-380 of their programs in the middle of play. 0: only the ones this PC used before.
 *   PS3_VK_CITY_TITLE (1)    The static city's pipelines, from recipes of their own (pc_city_recipes.inc): the title's work like
 *       the others. 0: made while the game runs, the ones of the last sessions first.
 *   PS3_VK_TITLE_WORKERS     (default: every CPU but one, at most 16) workers while nobody plays: from the start until the
 *       world is drawn, and again on every loading screen; while the player plays, PS3RECOMP_VK_PIPE_THREADS of them, below
 *       normal priority. 0: always the few.
 *   PS3_VK_LOAD_WAIT_S (30)  The game was loaded before the work was done: the loading screen's last picture stays, with the
 *       count, while all the workers finish it -- at most this many seconds in all for a run, then play begins and the rest is
 *       made behind it. 0: play begins at once, as before.
 *   PS3_VK_ONE_NOTICE (1)    One count for all of it: "Preparing shaders: x of y" (texts, pipelines, draw twins), shown after
 *       one second, gone when it is done; it says so when a new graphics driver or new settings are the reason. 0: the notices as before.
 *
 * What was done is noted in <shader cache>/prepared.bin (this device, its driver, the settings the texts depend on): the next
 * start knows whether anything changed. rsx_vulkan_prepare_shaders (Infamous2Recomp --prepare-shaders, the installer's last
 * step) does the same without a game, a window or sound, on every CPU.
 * PS3_VK_RECIPES_OUT=<folder> (maintainer): the lists to ship, written at the end of the title's work: every pipeline that was
 * built, with today's keys and a shader recipe for each (tools/recipes_check.py). */

static struct {
    int turn, twins, one, wait_s;       /* the switches; -1 not read */
    u32 ad0, ad1;                       /* records taken over from other settings: [ad0, ad1) of s_pw.rec */
    u32 stale_cap;
    u32 n_same, n_moved, n_lost, n_twin, n_adopted;
    u32 tw_made, tw_refused;            /* draw twins' texts (workers, atomic) */
    int why;                            /* 0 prepared before, 1 never, 2 another driver or GPU, 3 other settings, 4 another version of the port */
    int ended;                          /* the last pass is over */
    u64 t0, nt_last, hold_ns; int nt_shown; u32 last_x, last_y, last_draws, holds;
    int hold;                           /* this present waits (vk_tw_load_look) */
    int quit;                           /* the window was closed while the loading screen was held */
} s_tw = { -1, -1, -1, -1 };
static int vk_tw_env(const char* n, int def) { const char* e = getenv(n); return e && *e ? atoi(e) : def; }
/* first by vk_pa_start's thread, before any worker */
static int vk_tw_turn_on(void)
{
    if (__builtin_expect(s_tw.turn < 0, 0)) {
        vk_pw_lock();
        s_tw.turn = vk_tw_env("PS3_VK_KEY_TURN", 1) != 0 && vk_tw_env("PS3RECOMP_VK_HARVEST", 1) != 0 && s_pa.prewarm && s_sc.on && s_xr.n;
        vk_pw_unlock();
    }
    return s_tw.turn;
}
static int vk_tw_twins_on(void)
{
    if (__builtin_expect(s_tw.twins < 0, 0)) s_tw.twins = vk_tw_env("PS3_VK_TWIN_TITLE", 1) != 0 && vk_tw_turn_on() && vk_ta_on();
    return s_tw.twins;
}
static int vk_tw_one_notice(void)
{
    if (__builtin_expect(s_tw.one < 0, 0)) s_tw.one = vk_tw_env("PS3_VK_ONE_NOTICE", 1) != 0;
    return s_tw.one;
}

/* ---- keys and the jobs that made them ---- */
typedef struct { u64 a, b; u32 job; } vk_tw_slot;
typedef struct { vk_tw_slot* e; u32 cap; } vk_tw_tab;
static int vk_tw_tab_new(vk_tw_tab* t, u32 n)
{
    t->cap = 1024u;
    while (t->cap < n * 2u) t->cap *= 2u;
    t->e = (vk_tw_slot*)calloc(t->cap, sizeof *t->e);
    return t->e != NULL;
}
static vk_tw_slot* vk_tw_at(const vk_tw_tab* t, u64 a, u64 b)
{
    u32 i = (u32)(a ^ (a >> 29) ^ (b >> 7)) & (t->cap - 1u);
    while (t->e[i].job && !(t->e[i].a == a && t->e[i].b == b)) i = (i + 1u) & (t->cap - 1u);
    return &t->e[i];
}
static void vk_tw_put(const vk_tw_tab* t, u64 a, u64 b, u32 job)       /* the first one stays; job: + 1 */
{
    vk_tw_slot* s = vk_tw_at(t, a, b);
    if (!s->job) { s->a = a; s->b = b; s->job = job; }
}
#define VK_TW_PAIR_A(v, f) ((v).a ^ ((f).a << 1 | (f).a >> 63))
#define VK_TW_PAIR_B(v, f) ((v).b * 3u ^ (f).b)
static int vk_tw_same(vk_sc_key x, vk_sc_key y) { return x.a == y.a && x.b == y.b; }

/* ---- the plan (vk_pw_plan: the backend's thread, before any worker) ---- */
/* The fragment texts that are likely others today: recorded with the kinds of idle units in them. */
static vk_sc_key* vk_tw_stale(void)
{
    if (!rsx_eng_used_units()) return NULL;
    u32 cap = 1024u;
    while (cap < s_xr.n * 4u) cap *= 2u;
    vk_sc_key* t = (vk_sc_key*)calloc(cap, sizeof *t);
    if (!t) return NULL;
    s_tw.stale_cap = cap;
    for (int pass = 0; pass < 2; pass++)                   /* those in; then out again what a record of today has as well */
        for (u32 i = 0; i < s_xr.n; i++) {
            const vk_xr_rec* r = &s_xr.r[i];
            const int used = (r->key_ok & VK_XR_USED) != 0;
            if (used != pass || (!pass && !rsx_eng_xlate_kinds(r->blob, s_xr.blob_size)) || !(r->fs.a | r->fs.b)) continue;
            u32 j = vk_scp_slot(r->fs, cap);
            while ((t[j].a | t[j].b) && !vk_tw_same(t[j], r->fs)) j = (j + 1u) & (cap - 1u);
            if (!pass) t[j] = r->fs;
            else if (t[j].a | t[j].b) t[j] = (vk_sc_key){ ~0ull, ~0ull };
        }
    return t;
}
static u32 vk_tw_held(const vk_sc_key* stale, const vk_pw_rec* r)
{
    if (!vk_tw_turn_on()) return 0;
    if (r->flags & VK_PW_F_DM) return (u32)vk_tw_twins_on();        /* made from its plain pipeline after the harvest */
    if (r->fbf_in && (int)r->fbf_in != s_ropt.fbf_in) return 1;                      /* (#187) this session's programs read copies: vk_tw_merge turns it */
    const u32 i = (u32)(r - s_pw.rec);
    if (i >= s_tw.ad0 && i < s_tw.ad1) return 1;
    if (!stale) return 0;
    for (u32 j = vk_scp_slot(r->fs, s_tw.stale_cap); stale[j].a | stale[j].b; j = (j + 1u) & (s_tw.stale_cap - 1u))
        if (vk_tw_same(stale[j], r->fs)) return 1;
    return 0;
}
/* The recipes this PC recorded under other settings (their context is another one: MSAA on or off, another version of the
 * port, a device feature), and with MSAA the multisampled form of the shipped ones: the same pipelines, wanted now. Not
 * saved unless a draw asks (last_day 1). */
static void vk_tw_other_settings(void)
{
    vk_pw_lock();
    const u32 n = s_pw.nrec;
    const int ms = s_ms.n > 1u;
    s_tw.ad0 = n;
    for (u32 i = 0; i < n; i++) {
        vk_pw_rec r = s_pw.rec[i];
        const int here = r.ctx == s_pw.ctx, shipped = r.last_day <= 1u;
        if ((r.flags & VK_PW_F_DM) || (here && !(ms && shipped))) continue;
        if (r.last_day > 1u && !here && vk_pw_today() - r.last_day >= VK_PW_KEEP_DAYS) continue;
        if (!ms) r.vk_idx &= 3u;
        r.ctx = s_pw.ctx; r.last_run = 0; r.last_day = 1; r.flags &= ~VK_PW_F_KEEP;
        for (int m = 0; m < 2; m++) {
            /* (city-ahead) without a depth test too: glows, screen fades and stencil marks go into the multisampled picture as well
             * (24 of the 185 pipelines with one target that a run on Ultra drew with; they were made in play) */
            if (m) { if (!ms || r.vk_idx >= 4u) break; r.vk_idx |= 4u; }
            else if (here) continue;
            const u32 before = s_pw.nrec;
            vk_pw_add_locked(&r, vk_pw_hash(&r), 0);
            s_tw.n_adopted += s_pw.nrec - before;
        }
    }
    s_tw.ad1 = s_pw.nrec;
    vk_pw_unlock();
    if (s_tw.n_adopted) VK_LOG("[title] %u pipelines recorded under other settings are wanted under these too\n", s_tw.n_adopted);
}
/* a pipeline whose draws may go through a bindless draw twin (vk_dmg_twin, vk_dmg_want) */
static int vk_tw_twin_of(const vk_pw_rec* r)
{
    return r->topo == (u32)RSX_TOPOLOGY_TRIANGLES - 1u && r->rs.depth_test && !r->neg && !r->sblend && !r->fbf_in &&
           !(r->flags & VK_PW_F_DM) && !(r->rs.depth_bounds && s_vk_dbounds_ok);
}
static int vk_tw_twins_ready(void)
{
    return vk_tw_twins_on() && vk_twin_ahead() && (vk_dmg_on() & 3) == 3 && !(vk_dmg_on() & 12) && vk_bl_usable();
}
static u32 vk_tw_count_twins(void)
{
    u32 n = 0;
    if (vk_tw_twins_ready())
        for (u32 i = 0; i < s_pw.mapcap; i++) n += s_pw.map[i].h && vk_tw_twin_of(&s_pw.rec[s_pw.map[i].rec]);
    return n;
}

/* ---- the harvest's jobs (its loader thread): each different text once, the ones used first in front ---- */
static u32 vk_tw_jobs(const rsx_eng_harvest* idx, vk_hv_job** jobs, vk_hv_rec** recs, u32* nrecs, u32* blob_size)
{
    const int turn = s_tw.turn > 0;
    vk_pw_lock();
    const u32 n = s_xr.n, bsz = s_xr.blob_size;
    vk_hv_job* job = (vk_hv_job*)calloc(n ? n : 1u, sizeof *job);
    vk_hv_rec* rec = (vk_hv_rec*)calloc(n ? n : 1u, sizeof *rec);
    u8* blob = (u8*)malloc((size_t)n * bsz + 1u);
    for (u32 i = 0; job && rec && blob && i < n; i++) {
        memcpy(blob + (size_t)i * bsz, s_xr.r[i].blob, bsz);
        rec[i].vs = s_xr.r[i].vs; rec[i].fs = s_xr.r[i].fs; rec[i].xr = i;
    }
    vk_pw_unlock();
    *blob_size = bsz;
    vk_tw_tab by = { NULL, 0 }, pair = { NULL, 0 };
    u32 nj = 0;
    if (job && rec && blob && n && vk_tw_tab_new(&by, n * 2u) && vk_tw_tab_new(&pair, n * 2u)) {
        for (u32 i = 0; i < n; i++) {
            u8* const b = blob + (size_t)i * bsz;
            u64 k[2] = { i, 0 };
            if (turn) {
                const u64 was = vk_xr_hash(b, bsz);
                if (!rsx_eng_harvest_canon(idx, b, bsz)) { s_hv.noprog++; continue; }
                rec[i].other = vk_xr_hash(b, bsz) != was;
                if (!rsx_eng_text_key(b, bsz, k)) { s_hv.bad++; continue; }
            }
            vk_tw_slot* s = vk_tw_at(&by, k[0], k[1]);
            if (!s->job) {
                u8* own = (u8*)malloc(bsz);
                if (!own) continue;
                memcpy(own, b, bsz);
                s->a = k[0]; s->b = k[1]; s->job = nj + 1u;
                job[nj].blob = own; job[nj].vs = rec[i].vs; job[nj].fs = rec[i].fs; job[nj].rank = ~0ull;
                nj++;
            }
            rec[i].job = s->job;
            vk_tw_put(&pair, VK_TW_PAIR_A(rec[i].vs, rec[i].fs), VK_TW_PAIR_B(rec[i].vs, rec[i].fs), s->job);
        }
        if (turn && nj) {                                  /* the pipelines' order is the texts' order */
            vk_pw_lock();
            for (u32 i = 0; i < s_pw.mapcap; i++) {
                if (!s_pw.map[i].h) continue;
                const vk_pw_rec* r = &s_pw.rec[s_pw.map[i].rec];
                const vk_tw_slot* s = vk_tw_at(&pair, VK_TW_PAIR_A(r->vs, r->fs), VK_TW_PAIR_B(r->vs, r->fs));
                const u64 k = s->job ? vk_pw_rank(r, s_pw.map[i].dyn, 0) : 0;
                if (s->job && k < job[s->job - 1u].rank) job[s->job - 1u].rank = k;
            }
            vk_pw_unlock();
            vk_pw_ord* o = (vk_pw_ord*)malloc((size_t)nj * sizeof *o);
            vk_hv_job* nw = (vk_hv_job*)malloc((size_t)n * sizeof *nw);
            u32* to = (u32*)malloc((size_t)nj * sizeof *to);
            if (o && nw && to) {
                for (u32 i = 0; i < nj; i++) { o[i].key = job[i].rank; o[i].pos = o[i].j = i; }
                qsort(o, nj, sizeof *o, vk_pw_ord_cmp);
                for (u32 i = 0; i < nj; i++) { nw[i] = job[o[i].j]; to[o[i].j] = i; }
                for (u32 i = 0; i < n; i++) if (rec[i].job) rec[i].job = to[rec[i].job - 1u] + 1u;
                vk_hv_job* const t = job; job = nw; nw = t;
            }
            free(o); free(nw); free(to);
        }
    }
    free(by.e); free(pair.e); free(blob);
    *jobs = job; *recs = rec; *nrecs = n;
    return nj;
}

/* ---- after the harvest: the recipes under today's keys ---- */
/* the record's index; one that is there learns what r knows. s_pw_mx held. */
static u32 vk_tw_learn(const vk_pw_rec* r)
{
    const u32 before = s_pw.nrec;
    if (vk_pw_set_grow()) return ~0u;
    const u64 h = vk_pw_hash(r);
    const u32 at = *vk_pw_set_slot(h);
    if (at) {
        vk_pw_rec* o = &s_pw.rec[at - 1u];
        vk_pw_count_max(o, r);
        if (r->last_run > o->last_run) o->last_run = r->last_run;
        if (r->last_day > o->last_day) { o->last_day = r->last_day; s_pw.dirty = 1; }
        return at - 1u;
    }
    vk_pw_add_locked(r, h, 0);
    if (s_pw.nrec == before) return ~0u;
    if (r->last_day > 1u) s_pw.dirty = 1;
    return before;
}
/* the map's entry of a recipe, made when there is none: queued unless it was dealt with. ~0: nothing to build. s_pw_mx held */
static u32 vk_tw_want(const vk_pw_rec* r, u32 dyn, u32 job)
{
    const u32 ri = vk_tw_learn(r);
    if (ri == ~0u) return ~0u;
    const u64 h = vk_pw_id(r);
    vk_pw_ent* e = vk_pw_find(h);
    if (!e) {
        if ((s_pw.mapn + 1u) * 4u > s_pw.mapcap * 3u) return ~0u;
        u32 j = (u32)(h ^ (h >> 29)) & (s_pw.mapcap - 1u);
        while (s_pw.map[j].h) j = (j + 1u) & (s_pw.mapcap - 1u);
        e = &s_pw.map[j];
        e->rec = ri; e->dyn = dyn; e->job = job; e->st = VK_PW_QUEUED;
        s_pw.mapn++;
        __atomic_store_n(&e->h, h, __ATOMIC_RELEASE);      /* (a draw looks here without a lock) */
        return j;
    }
    e->job = job;
    int st = __atomic_load_n(&e->st, __ATOMIC_ACQUIRE);
    if (st != VK_PW_NOSHADER && st != VK_PW_MOVED && st != VK_PW_FAILED && st != VK_PW_QUEUED) return ~0u;
    if (dyn) e->dyn = 1;
    if (e->rec != ri) {
        if (vk_pw_rank(&s_pw.rec[ri], e->dyn, 0) < vk_pw_rank(&s_pw.rec[e->rec], e->dyn, 0)) { e->rec2 = e->rec + 1u; e->rec = ri; }
        else if (!e->rec2) e->rec2 = ri + 1u;
    }
    if (st != VK_PW_QUEUED && !__atomic_compare_exchange_n(&e->st, &st, VK_PW_QUEUED, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return ~0u;
    return (u32)(e - s_pw.map);
}
static void vk_tw_old(u32 rec)                             /* a record of this PC another one stands for now: not saved again */
{
    vk_pw_rec* o = &s_pw.rec[rec];
    if (o->last_day > 1u && !(o->flags & VK_PW_F_KEEP)) { o->last_day = 1u; s_pw.dirty = 1; }
}
static void vk_tw_push(u32* item, u32* n, u32 j)           /* each entry once */
{
    if (s_pw.map[j].held & 2u) return;
    s_pw.map[j].held |= 2u;
    item[(*n)++] = j;
}
static u32 vk_ca_merge(const vk_tw_tab* pair, const vk_tw_tab* tv, const vk_tw_tab* tf, u32* item);     /* (city-ahead) */
static void vk_ca_lists_out(const char* dir);
/* Between the passes, on the worker that ended the harvest. The new pass's items are s_pw.order; how many: returned. */
static u32 vk_tw_merge(void)
{
    vk_tw_tab pair = { NULL, 0 }, tv = { NULL, 0 }, tf = { NULL, 0 };
    const u32 form = VK_PW_F_SKIN | VK_PW_F_SKINI | VK_PW_F_SKINP, now = vk_hv_form_flags(vk_hv_form());
    u32 *ids = NULL, *item = NULL, n = 0, ni = 0, nn = 0;
    if (!vk_tw_tab_new(&pair, (s_hv.n + s_hv.nrec) * 5u) || !vk_tw_tab_new(&tv, (s_hv.n + s_hv.nrec) * 5u) || !vk_tw_tab_new(&tf, (s_hv.n + s_hv.nrec) * 2u)) goto out;
    #define VK_TW_ALL(v, f, j) do { vk_tw_put(&pair, VK_TW_PAIR_A(v, f), VK_TW_PAIR_B(v, f), j); vk_tw_put(&tv, (v).a, (v).b, j); vk_tw_put(&tf, (f).a, (f).b, j); } while (0)
    for (u32 i = 0; i < s_hv.n; i++) { const vk_hv_job* j = &s_hv.job[i]; if (j->st == 1) VK_TW_ALL(j->kv, j->kf, i + 1u); }
    for (u32 i = 0; i < s_hv.nrec; i++) {
        const vk_hv_rec* r = &s_hv.rec[i];
        const vk_hv_job* j = r->job ? &s_hv.job[r->job - 1u] : NULL;
        if (!j || j->st != 1) continue;
        VK_TW_ALL(r->vs, r->fs, r->job);
        for (int f = 0; j->skin && f < 3; f++) if (j->form[f].a | j->form[f].b) VK_TW_ALL(j->form[f], r->fs, r->job);
    }
    #undef VK_TW_ALL
    vk_pw_lock();
    /* the shader recipes as today's draws would record them */
    for (u32 i = 0; i < s_hv.nrec; i++) {
        const vk_hv_rec* r = &s_hv.rec[i];
        const vk_hv_job* j = r->job ? &s_hv.job[r->job - 1u] : NULL;
        if (!j || j->st != 1 || r->xr >= s_xr.n) continue;
        vk_xr_rec* o = &s_xr.r[r->xr];
        const u32 used = rsx_eng_used_units() ? VK_XR_USED : 0u, own = o->last_day > 1u;
        if (!r->other) {
            if (vk_tw_same(o->vs, j->kv) && vk_tw_same(o->fs, j->kf) && (o->key_ok & VK_XR_USED) == used) continue;
            o->vs = j->kv; o->fs = j->kf; o->key_ok = (o->key_ok & ~VK_XR_USED) | used;
            if (own) s_xr.dirty = 1;
        } else if (own) {
            const u32 day = o->last_day;
            o->last_day = 1u; s_xr.dirty = 1;
            const int at = vk_xr_find_locked(vk_xr_hash(j->blob, s_hv.bsz), NULL);
            if (at >= 0) { if (s_xr.r[at].last_day < day) s_xr.r[at].last_day = day; }
            else vk_xr_add_locked(&j->kv, &j->kf, (o->key_ok & ~VK_XR_USED) | used, day, j->blob, s_hv.bsz, 0);
        }
    }
    ids = (u32*)malloc((size_t)(s_pw.mapn + 1u) * sizeof *ids);
    item = (u32*)malloc((size_t)(s_pw.mapcap * 2u + vk_ca_count()) * sizeof *item);
    if (!ids || !item) { vk_pw_unlock(); goto out; }
    for (u32 i = 0; i < s_pw.mapcap && n < s_pw.mapn; i++) if (s_pw.map[i].h) ids[n++] = i;
    for (u32 q = 0; q < n; q++) {
        vk_pw_ent* const e = &s_pw.map[ids[q]];
        const int st = __atomic_load_n(&e->st, __ATOMIC_ACQUIRE);
        const vk_pw_rec r = s_pw.rec[e->rec];
        if (r.neg) continue;
        if (r.flags & VK_PW_F_DM) {
            if (st != VK_PW_NOSHADER) continue;
            if (vk_tw_twins_ready() && !(r.last_run && r.last_run + 3u > s_pw.run)) e->st = VK_PW_MOVED;   /* comes back as its pipeline's twin */
            else { e->st = VK_PW_QUEUED; vk_tw_push(item, &ni, ids[q]); }                                 /* used just now: also as it was recorded */
            continue;
        }
        if (e->dyn && (!s_vk_setvi || !s_raw_fmts)) continue;
        const u32 pj = vk_tw_at(&pair, VK_TW_PAIR_A(r.vs, r.fs), VK_TW_PAIR_B(r.vs, r.fs))->job;
        const u32 vj = pj ? pj : vk_tw_at(&tv, r.vs.a, r.vs.b)->job, fj = pj ? pj : vk_tw_at(&tf, r.fs.a, r.fs.b)->job;
        if (!vj || !fj) {                                  /* no shader recipe makes one of them: as it is, if it was not tried */
            s_tw.n_lost++;
            if (e->held && st == VK_PW_NOSHADER) { e->st = VK_PW_QUEUED; vk_tw_push(item, &ni, ids[q]); }
            continue;
        }
        vk_pw_rec t = r;
        t.vs = s_hv.job[vj - 1u].kv; t.fs = s_hv.job[fj - 1u].kf;
        if (r.flags & VK_PW_F_SKIN) t.flags = (r.flags & ~form) | now;
        t.fbf_in = s_hv.job[fj - 1u].fbf == (u32)s_ropt.fbf_in ? (u32)s_ropt.fbf_in : 0u;  /* (#187) goes with today's text, as vk_eng_pipeline_create says it */
        const u32 job = vj == fj ? vj : 0u;
        const int same = vk_tw_same(t.vs, r.vs) && vk_tw_same(t.fs, r.fs) && t.flags == r.flags && t.fbf_in == r.fbf_in;
        const u32 dyn = e->dyn, rec = e->rec, rec2 = e->rec2;
        u32 to = ~0u;
        if (same) {
            s_tw.n_same++;
            e->job = job;
            int w = VK_PW_NOSHADER;
            if (__atomic_compare_exchange_n(&e->st, &w, VK_PW_QUEUED, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) to = ids[q];
        } else {
            s_tw.n_moved++;
            to = vk_tw_want(&t, dyn, job);
            if (dyn && vk_vi_one()) {                      /* both kinds of draws ask by their own record */
                vk_pw_rec o = t;
                o.flags ^= VK_PW_F_RAW;
                const u32 oi = vk_tw_learn(&o);
                vk_pw_ent* const ne = vk_pw_find(vk_pw_id(&t));
                if (ne && oi != ~0u && ne->rec != oi) ne->rec2 = oi + 1u;
            }
            int w = VK_PW_NOSHADER;
            if (!__atomic_compare_exchange_n(&e->st, &w, VK_PW_MOVED, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) && w == VK_PW_FAILED) e->st = VK_PW_MOVED;
            vk_tw_old(rec);
            if (rec2) vk_tw_old(rec2 - 1u);
        }
        if (to != ~0u) vk_tw_push(item, &ni, to);
        const vk_hv_job* const fjob = &s_hv.job[fj - 1u];
        if (r.sblend && (fjob->kn.a | fjob->kn.b)) {       /* a signed blend is drawn twice: the other half */
            vk_pw_rec m = t;
            m.fs = fjob->kn; m.neg = 1u; m.flags &= ~VK_PW_F_RAW;
            if ((to = vk_tw_want(&m, 0, job)) != ~0u) vk_tw_push(item, &ni, to);
        }
    }
    for (u32 q = 0; q < n; q++) {                          /* halves nobody asked for just now */
        vk_pw_ent* const e = &s_pw.map[ids[q]];
        const vk_pw_rec* r = &s_pw.rec[e->rec];
        const int st = __atomic_load_n(&e->st, __ATOMIC_ACQUIRE);
        if (r->neg && (st == VK_PW_NOSHADER || st == VK_PW_FAILED)) {
            if (vk_tw_at(&tv, r->vs.a, r->vs.b)->job) { vk_tw_old(e->rec); e->st = VK_PW_MOVED; }
            else if (st == VK_PW_NOSHADER) { e->st = VK_PW_QUEUED; vk_tw_push(item, &ni, ids[q]); }
        }
    }
    if (vk_tw_twins_ready())
        for (u32 i = 0; i < s_pw.mapcap; i++) {
            const vk_pw_ent* e = &s_pw.map[i];
            if (!e->h || !e->job || e->st == VK_PW_MOVED || e->st == VK_PW_FAILED || e->st == VK_PW_NOSHADER) continue;
            const vk_pw_rec* r = &s_pw.rec[e->rec];
            const vk_hv_job* j = &s_hv.job[e->job - 1u];
            if (!vk_tw_twin_of(r) || !j->ta || j->sbl || j->fbf || (j->skin && s_bls.ready <= 0)) continue;
            item[ni++] = i | VK_PW_TWIN;
            s_tw.n_twin++;
        }
    for (u32 i = 0; i < s_pw.modcap; i++) {
        vk_pw_mod* m = &s_pw.mods[i];
        if (m->st == 3 || (m->st == 2 && !m->m)) m->st = 4;   /* not there before / dropped: made again */
    }
    const u32 ncity = vk_ca_merge(&pair, &tv, &tf, item + ni);     /* (city-ahead) */
    ni += ncity;
    vk_pw_sort(item, ni);
    u32 live = 0;
    for (u32 i = 0; i < s_pw.mapcap; i++) live += s_pw.map[i].h && s_pw.map[i].st != VK_PW_MOVED && !(s_pw.rec[s_pw.map[i].rec].flags & VK_PW_F_DM);
    s_pw.nall = live + s_tw.n_twin + ncity;
    s_pw.tot = s_pw.fin + ni;
    free(s_pw.order);
    s_pw.order = item; item = NULL;
    vk_pw_unlock();
    nn = ni;
    VK_LOG("[title] recipes and today's shaders: %u with the recorded keys, %u with other keys here, %u no shader recipe names; "
           "%u draw twins and %u pipelines of the city to make; %u pipelines for the workers now\n", s_tw.n_same, s_tw.n_moved, s_tw.n_lost, s_tw.n_twin, ncity, ni);
out:
    free(pair.e); free(tv.e); free(tf.e); free(ids); free(item);
    return nn;
}
/* (the loader) no shader file: what waited for it goes as it was recorded; its shaders may be in the cache */
static void vk_tw_no_harvest(void)
{
    if (s_tw.turn <= 0 || !s_pw.mapcap) return;
    while (!s_pa.quit) {
        vk_pa_lock();
        const int ok = s_pw.done && s_pw.dropped;
        vk_pa_unlock();
        if (ok) break;
        vk_pa_nap(5);
    }
    vk_pw_lock();
    u32* item = (u32*)malloc((size_t)(s_pw.mapn + 1u) * sizeof *item);
    u32 n = 0;
    for (u32 i = 0; item && i < s_pw.mapcap; i++)
        if (s_pw.map[i].h && s_pw.map[i].held && s_pw.map[i].st == VK_PW_NOSHADER) { s_pw.map[i].st = VK_PW_QUEUED; item[n++] = i; }
    if (item) { vk_pw_sort(item, n); free(s_pw.order); s_pw.order = item; }
    vk_pw_unlock();
    vk_pa_lock();
    s_pw.pass = 1;
    s_pw.tot = s_pw.fin + n;
    if (n) { s_pw.npw = n; s_pw.next = 0; s_pw.done = s_pw.dropped = s_pw.said = 0; s_pw.t0 = ps3_ft_now(); vk_pa_wake(1); }
    vk_pa_unlock();
    if (!n) vk_tw_ended();
}

/* ---- a pipeline's bindless draw twin, on a worker ---- */
static void vk_tw_twin(u32 src, u32* spv, char* log, u32 log_size)
{
    vk_pw_lock();
    vk_pw_rec r = s_pw.rec[s_pw.map[src].rec];
    const u32 job = s_pw.map[src].job;
    vk_pw_unlock();
    vk_hv_job* const j = &s_hv.job[job - 1u];
    int t = 0;
    if (__atomic_compare_exchange_n(&j->tst, &t, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        const vk_ta_ent* const te = &s_ta.e[j->ta - 1u];   /* (published: nothing is added any more) */
        const char* why = NULL;
        char* const sk = j->skin && s_skb.inst ? vk_si_vs_hlsl(s_ta.t[te->vs - 1u].s, s_skb.pose) : NULL;
        char* const v = j->skin && s_skb.inst && !sk ? NULL : vk_bl_vs_hlsl_why(sk ? sk : s_ta.t[te->vs - 1u].s, &why);
        char* const f = v ? vk_bl_fs_hlsl_why(s_ta.t[te->ps - 1u].s, s_bl.nt, s_bl.ns, &why) : NULL;
        if (f) {
            vk_hv_text(v, RSX_SHADER_STAGE_VERTEX, &j->tv, spv, log, log_size);
            vk_hv_text(f, RSX_SHADER_STAGE_FRAGMENT, &j->tf, spv, log, log_size);
        }
        free(sk); free(v); free(f);
        t = f ? 2 : 3;
        __atomic_add_fetch(f ? &s_tw.tw_made : &s_tw.tw_refused, 1u, __ATOMIC_RELAXED);
        __atomic_store_n(&j->tst, t, __ATOMIC_RELEASE);
    } else while ((t = __atomic_load_n(&j->tst, __ATOMIC_ACQUIRE)) == 1) vk_pa_nap(1);
    u32 at = ~0u;
    if (t == 2) {
        r.flags = VK_PW_F_DM | (r.flags & (VK_PW_F_SKIN | VK_PW_F_SKINI | VK_PW_F_SKINP | ~0xFFu));   /* vk_pw_from_dm */
        r.vs = j->tv; r.fs = j->tf; r.sblend = r.fbf_in = r.neg = 0;
        r.ctx = s_pw.ctx ^ VK_PW_DM_CTX;
        r.last_run = 0; r.last_day = 1u;                   /* saved when a draw asks for it */
        vk_pw_lock();
        at = vk_tw_want(&r, 0, job);
        vk_pw_unlock();
    }
    if (at != ~0u) vk_pw_build(at, spv);
    else __atomic_add_fetch(&s_pw.fin, 1u, __ATOMIC_RELAXED);
}

/* ---- what was prepared, and for which driver and settings: <shader cache>/prepared.bin ---- */
typedef struct { char magic[8]; u32 version, vendor, device, driver; u8 uuid[16]; u64 ctx, text, port; u32 total, days; } vk_tw_stamp;
static void vk_tw_stamp_now(vk_tw_stamp* s)
{
    VkPhysicalDeviceProperties p;
    memset(s, 0, sizeof *s);
    pvkGetPhysicalDeviceProperties(s_vk.phys, &p);
    memcpy(s->magic, "INF2PREP", 8);
    s->version = 1u; s->vendor = p.vendorID; s->device = p.deviceID; s->driver = p.driverVersion;
    memcpy(s->uuid, p.pipelineCacheUUID, 16);
    s->ctx = s_pw.ctx;
    s->text = rsx_fp_text_settings() ^ (u64)(rsx_vp_precise() != 0) ^ (u64)rsx_eng_used_units() << 1;
    s->port = vk_pw_mix(vk_pw_mix(VK_SC_SEED_A, VK_SC_VERSION, strlen(VK_SC_VERSION)), &s_sc.fp, sizeof s_sc.fp);
}
static vk_tw_stamp s_tw_stamp;
/* vk_pa_start, before the workers */
static void vk_tw_start(void)
{
    static const char* const k[5] = { "nothing changed since they were prepared", "first preparation on this PC", "another graphics driver or graphics card",
                                      "other settings", "another version of the port" };
    char path[VK_SC_PATH];
    size_t got = 0;
    vk_tw_stamp was;
    s_tw.t0 = ps3_ft_now();
    if (!s_sc.on || !s_pw.nall) return;
    vk_tw_stamp_now(&s_tw_stamp);
    s_tw.why = 1;
    if (vk_sc_join(path, sizeof path, s_sc.dir, "prepared.bin") == 0 && vk_sc_read_into(path, &was, sizeof was, &got) == 0 && got == sizeof was &&
        !memcmp(was.magic, "INF2PREP", 8) && was.version == 1u)
        s_tw.why = was.vendor != s_tw_stamp.vendor || was.device != s_tw_stamp.device || was.driver != s_tw_stamp.driver || memcmp(was.uuid, s_tw_stamp.uuid, 16) ? 2 :
                   was.port != s_tw_stamp.port ? 4 : was.ctx != s_tw_stamp.ctx || was.text != s_tw_stamp.text ? 3 : 0;
    VK_LOG("[title] shaders before play: %s; %u workers until the world is drawn, %u after that; a loading screen waits at most %d s for them "
           "(PS3_VK_TITLE_WORKERS, PS3_VK_LOAD_WAIT_S)\n", k[s_tw.why], s_pa.nmax, s_pa.nthreads, vk_tw_env("PS3_VK_LOAD_WAIT_S", 30));
}
static void vk_tw_lists_out(const char* dir);
/* The last pass is over (the worker that ended it; no lock held): noted for the next start. */
static void vk_tw_ended(void)
{
    if (s_pa.quit) return;
    const char* out = getenv("PS3_VK_RECIPES_OUT");
    if (out && *out) vk_tw_lists_out(out);
    char path[VK_SC_PATH];
    if (s_sc.on && s_tw_stamp.version && __atomic_load_n(&s_hv.state, __ATOMIC_ACQUIRE) >= 3 && vk_sc_join(path, sizeof path, s_sc.dir, "prepared.bin") == 0) {
        s_tw_stamp.total = s_pw.nall; s_tw_stamp.days = vk_pw_today();
        (void)vk_sc_write_file(path, &s_tw_stamp, sizeof s_tw_stamp, NULL, 0);
    }
    __atomic_store_n(&s_tw.ended, 1, __ATOMIC_RELEASE);
}

/* ---- how much is left, and what the player sees ---- */
static int vk_tw_left(void)                                /* 1 = the title's work is not done */
{
    if (!s_pa.started || __atomic_load_n(&s_pa.nrun, __ATOMIC_ACQUIRE) <= 0) return 0;
    const int st = __atomic_load_n(&s_hv.state, __ATOMIC_ACQUIRE);
    return st == 1 || st == 2 || st == 3 || !(s_pw.done && s_pw.dropped);
}
static void vk_tw_count(u32* x, u32* y)
{
    const int st = __atomic_load_n(&s_hv.state, __ATOMIC_ACQUIRE);
    const u32 texts = st >= 2 ? s_hv.n : st == 1 ? s_xr.n : 0u;
    u32 at = st >= 3 ? texts : st == 2 ? __atomic_load_n(&s_hv.next, __ATOMIC_RELAXED) : 0u;
    if (at > texts) at = texts;
    *x = at + __atomic_load_n(&s_pw.fin, __ATOMIC_RELAXED);
    *y = texts + s_pw.tot;
    if (*x > *y) *x = *y;
    if (*y == s_tw.last_y && *x < s_tw.last_x) *x = s_tw.last_x;   /* (it never runs backwards) */
    s_tw.last_x = *x; s_tw.last_y = *y;
}
static void vk_tw_notice(u64 now)
{
    static const char* const k[5] = { "Preparing shaders", "First start: preparing shaders", "New graphics driver: preparing shaders",
                                      "New settings: preparing shaders", "New version: preparing shaders" };
    static int on = -1;
    if (on < 0) { const char* e = getenv("PS3RECOMP_VK_PIPE_NOTICE"); on = !(e && *e == '0'); }
    if (!on || !vk_tw_one_notice() || !s_tw.t0 || now - s_tw.t0 < 1000000000ull || now - s_tw.nt_last < 200000000ull) return;
    const int st = __atomic_load_n(&s_hv.state, __ATOMIC_ACQUIRE);
    char t[128];
    if (vk_tw_left()) {
        if (st == 1 && s_pw.done) return;                  /* (nothing to do before the game opens its files) */
        u32 x, y;
        vk_tw_count(&x, &y);
        snprintf(t, sizeof t, "%s, %u of %u", k[s_tw.why], x, y);
        vk_overlay_notice_update(k[s_tw.why], t, 1.5);          /* (replaces the one that begins with these words) */
        if (!s_tw.nt_shown) VK_LOG("[title] notice \"%s\" (still at it after 1 s)\n", t);
        s_tw.nt_shown = 1; s_tw.nt_last = now;
    } else if (s_tw.nt_shown == 1) {
        s_tw.nt_shown = 2;
        snprintf(t, sizeof t, "Preparing shaders: done");
        vk_overlay_notice_update(k[s_tw.why], t, 2.0);
    }
}

/* ---- all the cores while nobody plays ---- */
static void vk_tw_crew_set(u32 n)
{
    if (s_pa.crew == n) return;
    vk_pa_lock();
    const int more = n > s_pa.crew;
    s_pa.crew = n;
    if (more) vk_pa_unpark(); else vk_pa_wake(1);          /* (those that wait for work and are too many now go to rest) */
    vk_pa_unlock();
}
/* every present, the backend's thread */
static void vk_tw_crew(u64 now)
{
    if (rsx_vulkan_backend_guest_draws() >= VK_PA_WORLD) {
        s_pa.quiet_t0 = 0;
        if (!s_pa.world_t0) __atomic_store_n(&s_pa.world_t0, now, __ATOMIC_RELAXED);
        if (s_pa.nmax > s_pa.nthreads) vk_tw_crew_set(s_pa.nthreads);
        return;
    }
    if (!s_pa.quiet_t0) s_pa.quiet_t0 = now;
    if (s_pa.nmax > s_pa.nthreads && (!s_pa.world_t0 || now - s_pa.quiet_t0 >= 500000000ull) && vk_tw_left()) vk_tw_crew_set(s_pa.nmax);
}

/* ---- the loading screen waits for them ---- */
/* The first thing of a present: is this frame the first of the world after a loading screen, with work left? */
static void vk_tw_load_look(void)
{
    s_tw.hold = 0;
    if (!s_pa.started || !s_vk.eng_active) return;
    const u32 d = rsx_draw_engine_draws_now(), was = s_tw.last_draws;
    s_tw.last_draws = d;
    if (d < VK_PA_WORLD || was >= VK_PA_WORLD) return;
    if (s_tw.wait_s < 0) { s_tw.wait_s = vk_tw_env("PS3_VK_LOAD_WAIT_S", 30); if (s_tw.wait_s < 0) s_tw.wait_s = 0; if (s_tw.wait_s > 600) s_tw.wait_s = 600; }
    const u64 limit = (u64)s_tw.wait_s * 1000000000ull, t0 = ps3_ft_now();
    if (s_tw.hold_ns >= limit || !vk_tw_left() || __atomic_load_n(&s_hv.state, __ATOMIC_ACQUIRE) == 1) return;
    if (s_pa.world_t0 && (!s_pa.quiet_t0 || t0 - s_pa.quiet_t0 < 1000000000ull)) return;   /* (a dark moment of play, not a loading screen) */
    s_tw.hold = s_vk.windowed && s_vk.swapchain && !s_sc_minimized;
}
/* vk_eng_present, all of the frame drawn, before its picture goes to the window's (the thread of every present, the backend's
 * worker idle). The window keeps the last picture it was given, the loading screen's, with the count; its messages are
 * served; the game waits for this frame as for any slow one (its step is at most 1/15 s). */
static void vk_tw_load_wait(void)
{
    if (__builtin_expect(!s_tw.hold, 1)) return;
    s_tw.hold = 0;
    const u64 limit = (u64)s_tw.wait_s * 1000000000ull, t0 = ps3_ft_now();
    const int flag = s_pa.hold_flag;                       /* this frame lacks a pass: that is for its own present */
    u32 x0, y0, x, y;
    s_pa.hold_flag = 0;
    vk_tw_count(&x0, &y0);
    vk_tw_crew_set(s_pa.nmax);
    s_tw.holds++;
    ps3_stopped_hold(1);                                   /* (not a game that stands still: no report) */
    u64 now = t0;
    while (!s_pa.quit && s_vk.windowed && vk_tw_left() && s_tw.hold_ns + (now - t0) < limit) {
        if (rsx_vulkan_backend_pump_messages() != 0) { s_tw.quit = 1; break; }
        vk_tw_notice(now);
        vk_pa_store_commits();
        vk_present_window();
        ps3_hc_frame(vk_pl_now());                          /* the same for the hitch catcher: these are not one long frame */
        if (ps3_ft_now() - now < 12000000ull) vk_pa_nap(12);
        now = ps3_ft_now();
    }
    ps3_stopped_hold(0);
    s_tw.hold_ns += now - t0;
    vk_tw_count(&x, &y);
    s_pa.hold_flag = flag;
    VK_LOG("[title] the loading screen waited %.1f s for the shaders (%u of %u done, %u when it began%s)\n", (double)(now - t0) / 1e9, x, y, x0,
           vk_tw_left() ? "; the rest is made while the player plays" : "");
}
static void vk_tw_stats(void)
{
    if (s_tw.holds) VK_LOG("[title] loading screens waited for shaders %u times, %.1f s in all (PS3_VK_LOAD_WAIT_S)\n", s_tw.holds, (double)s_tw.hold_ns / 1e9);
    if (s_tw.tw_made + s_tw.tw_refused)
        VK_LOG("[title] draw twins made ahead: %u programs, %u not possible\n", s_tw.tw_made, s_tw.tw_refused);
}

/* ---- the lists to ship ---- */
static void vk_tw_file(const char* dir, const char* name, const u8* head, u32 nhead, const u8* body, size_t n)
{
    char path[VK_SC_PATH];
    if (vk_sc_join(path, sizeof path, dir, name) == 0 && vk_sc_write_file(path, head, nhead, body, n) == 0) return;
    VK_LOG("[title] could not write %s in %s\n", name, dir);
}
static void vk_tw_lists_out(const char* dir)
{
    vk_pw_lock();
    u32* item = (u32*)malloc((size_t)(s_pw.mapn + 1u) * sizeof *item);
    vk_pw_rec* out = (vk_pw_rec*)calloc((size_t)s_pw.mapn * 2u + 1u, sizeof *out);
    const u32 bsz = s_hv.bsz, rsz = 40u + bsz;
    u8* xr = (u8*)calloc((size_t)s_hv.n + 1u, rsz);
    u32 n = 0, k = 0, nx = 0;
    if (item && out && xr) {
        for (u32 i = 0; i < s_pw.mapcap; i++) {
            const vk_pw_ent* e = &s_pw.map[i];
            if (!e->h || e->st != VK_PW_READY || !e->job || (s_pw.rec[e->rec].flags & VK_PW_F_DM)) continue;
            if (s_pw.rec[e->rec].vk_idx >= 4u) {           /* (city-ahead) recorded on Ultra, into the multisampled picture: its plain form is shipped (vk_tw_other_settings) */
                vk_pw_rec r = s_pw.rec[e->rec];
                r.vk_idx &= 3u;
                if (vk_pw_find(vk_pw_id(&r))) continue;    /* (that one is here too) */
            }
            item[n++] = i;
        }
        vk_pw_sort(item, n);
        for (u32 i = 0; i < n; i++)
            for (int two = 0; two < 2; two++) {
                const vk_pw_ent* e = &s_pw.map[item[i]];
                if (two && !e->rec2) break;
                vk_pw_rec r = s_pw.rec[two ? e->rec2 - 1u : e->rec];
                if (two && ((r.flags ^ s_pw.rec[e->rec].flags) & VK_PW_F_RAW) == 0) break;      /* (only the other kind of draws' record) */
                if (!VK_PW_USES(r.flags) && r.last_run && r.last_run + 1u == s_pw.run) r.flags |= 1u << 16;   /* (recorded before uses were counted: the last run asked for it) */
                r.ctx = 0; r.last_run = 0; r.last_day = 0; r.flags &= ~VK_PW_F_KEEP; r.vk_idx &= 3u;
                out[k++] = r;
            }
        for (u32 i = 0; i < s_hv.n; i++) {
            const vk_hv_job* j = &s_hv.job[i];
            if (j->st != 1) continue;
            u8* p = xr + (size_t)nx++ * rsz;
            const u32 ok = 3u | (j->sbl ? 4u : 0u) | (rsx_eng_used_units() ? VK_XR_USED : 0u);
            memcpy(p, &j->kv, 16); memcpy(p + 16, &j->kf, 16); memcpy(p + 36, &ok, 4); memcpy(p + 40, j->blob, bsz);
        }
        u8 h1[VK_PW_HEADER] = { 0 }, h2[VK_XR_HEADER] = { 0 };
        const u32 v1[5] = { VK_PW_VERSION, (u32)sizeof(vk_pw_rec), (u32)sizeof(rsx_be_render_state), k, 0 }, v2[3] = { 1u, bsz, nx };
        const u64 s1 = vk_sc_blob_hash((const u8*)out, (size_t)k * sizeof *out), s2 = vk_sc_blob_hash(xr, (size_t)nx * rsz);
        memcpy(h1, VK_PW_MAGIC, 8); memcpy(h1 + 8, v1, sizeof v1); memcpy(h1 + 32, &s1, 8);
        memcpy(h2, VK_XR_MAGIC, 8); memcpy(h2 + 8, v2, sizeof v2); memcpy(h2 + 24, &s2, 8);
        vk_tw_file(dir, "pipelines.rcp", h1, sizeof h1, (const u8*)out, (size_t)k * sizeof *out);
        vk_tw_file(dir, "shaders.xrc", h2, sizeof h2, xr, (size_t)nx * rsz);
        VK_LOG("[title] lists to ship: %u pipelines in %u recipes, %u shader recipes -> %s\n", n, k, nx, dir);
    }
    vk_pw_unlock();
    free(item); free(out); free(xr);
    vk_ca_lists_out(dir);
}

/* ---- --prepare-shaders: the whole of it without a game ---- */
static void vk_own_tick(void);                             /* vk_own_ahead.inc: the port's own passes */
static int  vk_own_left(void);
/* After rsx_vulkan_backend_init (headless is fine). `say` hears every change of the count. 0 done; 1 no shader cache or no workers;
 * 2 the game's shader file was not found; 3 some of it could not be made (what was made stays). */
int rsx_vulkan_backend_prepare(void (*say)(u32 done, u32 total))
{
    vk_pa_start();
    if (!s_sc.on || !s_pw.nall || !s_pa.started || __atomic_load_n(&s_pa.nrun, __ATOMIC_ACQUIRE) <= 0) return 1;
    u32 x = 0, y = 0, lx = ~0u, ly = 0;
    u64 saved = ps3_ft_now();
    __atomic_store_n(&s_sc_hurry, 1, __ATOMIC_RELEASE);     /* (nobody else needs the disk) */
    while (vk_tw_left()) {
        vk_pa_store_commits();
        vk_tw_count(&x, &y);
        if (say && (x != lx || y != ly)) say(x, y);
        lx = x; ly = y;
        const u32 nb = __atomic_exchange_n(&s_pa.bg_pc_new, 0u, __ATOMIC_ACQ_REL);
        s_sc.pc_new += nb;
        const u64 now = ps3_ft_now();
        if (s_sc.pc_new >= VK_SC_SAVE_EVERY && now - saved >= 15000000000ull) { saved = now; vk_sc_save_async(0); }   /* (stopped here, it goes on there) */
        vk_pa_nap(100);
    }
    for (u32 i = 0; i < 6000u && vk_own_left(); i++) { vk_own_tick(); vk_pa_nap(5); }   /* (two dozen of them; never for ever) */
    vk_pa_store_commits();
    s_sc.pc_new += __atomic_exchange_n(&s_pa.bg_pc_new, 0u, __ATOMIC_ACQ_REL);
    if (s_sc.pc_new) vk_sc_save_async(1);
    vk_sc_save_wait();
    for (u32 i = 0; i < 60u && __atomic_load_n(&s_scw.pending, __ATOMIC_ACQUIRE) > 0; i++) vk_sc_write_flush();
    vk_scp_again(s_sc.dir);
    vk_tw_count(&x, &y);
    if (say) say(y, y);
    vk_hv_frame();                                         /* its line in the log */
    vk_pa_stats();
    if (s_hv.state < 0 && s_hv.rc != 1) return 2;
    if (s_sc.warned & 1u) return 1;                        /* a file could not be written: a full disk, a folder without the right */
    return s_pw.failed ? 3 : 0;
}

extern int ps3_fs_game_shaders_at(const char* hdd0, const char* disc);   /* runtime/ppu/ppu_fs.cpp */
int rsx_vulkan_prepare_shaders(u32 width, u32 height, const char* title, void (*say)(u32 done, u32 total), const char** why)
{
    static const char* const k[5] = {
        "The game's files were not found, so its shaders could not be prepared; the game prepares them at its title screen instead.",
        "This PC's graphics driver could not start Vulkan, which the game needs; install the newest driver from NVIDIA, AMD or Intel.",
        "The folder for the prepared shaders cannot be written; the game prepares them at every start instead.",
        "Some shaders could not be prepared; the game makes those while it runs.",
        "" };
    const char* none;
    if (!why) why = &none;
    *why = k[4];
    s_vk_prepare = 1;                                      /* the quality settings and the workers of a game start */
    ps3_setting_setenv("PS3RECOMP_VK_WINDOW", "0");
    ps3_setting_setenv("PS3RECOMP_VK_GUEST_PROGRAMS", "1");
    if (!ps3_fs_game_shaders_at(getenv("PS3_HDD0_ROOT"), getenv("PS3_VFS_ROOT"))) { *why = k[0]; return 2; }
#ifdef _WIN32
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);   /* (a laptop left alone does not go to sleep over it) */
#endif
    /* no window, but the Auto quality level looks at the screen's height (vk_overlay_lowend.inc), and the shadows' softness is
     * in the shaders' texts: without it a 4K screen's first start had other settings than these. No desktop: it goes on without. */
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) VK_LOG("[title] no screen to ask (%s)\n", SDL_GetError());
    if (rsx_vulkan_backend_init(width, height, title)) { *why = k[1]; return 5; }
    switch (rsx_vulkan_backend_prepare(say)) {
    case 0:  return 0;
    case 1:  *why = k[2]; return 6;
    case 2:  *why = k[0]; return 2;
    default: *why = k[3]; return 7;
    }
}
