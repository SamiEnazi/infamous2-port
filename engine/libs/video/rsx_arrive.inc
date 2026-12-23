/* rsx_arrive.inc -- (city-keep) PS3_PC_ARRIVE_AHEAD (default 0; 1 = on): a city block's meshes made before their first draw.
 *
 * Included by rsx_draw_engine.c (after eng_hash_span and rsx_pcr_prep.inc) and by tests/test_rsx_arrive.c.
 *
 * Without it a mesh is learned from its draws: at the first sighting decoded, at the second hashed and decoded, at the third
 * hashed, decoded and kept in buffers, at the fourth the native executor takes it. A block the game has just loaded brings
 * about a thousand of them within a few pictures. With it a background thread looks at the game's table of loaded files
 * every few ms. A file that is new there is searched for its static mesh records; for each the thread makes what the draw
 * thread would make: the index list from 0 and its hash, the float4 vertices of both passes (picture, shadow) and the hash
 * of their bytes. At the first draw the draw thread only copies them into its buffers (ar_take_*), and the native executor
 * takes the mesh in that same picture. Whatever is not ready, or is not exactly what the draw asks for, goes the old way.
 *
 * Why a record can not be used for other bytes than its own: before the thread reads a mesh's memory it write-protects the
 * pages (rsx_wt_arm) and notes their version stamp, and asks for it again after reading; the draw thread asks once more at
 * the take. Any write in between -- the block left and another file was read to its place, a mod changed it -- makes the
 * stamp another one. The file table only says WHERE to look: a wrong or late answer from it costs time, never a picture.
 * Every span the record was made of (address, format, stride, first and last element) is compared with the draw's own plan.
 *
 * Memory: 96 MB for all blocks (48 on a PC with less than 12 GB; PS3_PC_ARRIVE_MB), about six city blocks. A block's memory
 * goes when its file leaves the table, or when a newer one needs the room: first one whose meshes the draw thread has taken
 * already, then the oldest, but none younger than AR_OLD_MS. Freed only when the draw thread is four pictures further (it holds a record within a draw only). */
#define AR_POOL     0x00A780C8u     /* the game's table of loaded files: +0 count, +0x14 element size (0x98), +0x20 first list */
#define AR_ELEM     0x98u
#define AR_PACK     0x5041434Bu     /* 'PACK' */
#define AR_BLOCKS   320u            /* files followed at once (the table has room for 512); one more is not looked at */
#define AR_CHUNKS   12u             /* of a file (the biggest, i2.core, has 15, 4 of them main memory, some never placed) */
#define AR_MESHES   4096u           /* meshes of a file */
#define AR_TAB_N    (1u << 16)
#define AR_WIN      24u
#define AR_ATTR     8u
#define AR_OLD_MS   4000u
#define AR_REDO     4u              /* a file is searched again at most so often (its materials were not in place, its bytes changed) */

typedef struct ar_at { u32 a, type, size, stride, elem, first, last; const u8* base; } ar_at;
typedef struct ar_vert {
    rsx_vertex_layout_plan lay;     /* lay.count 0: not made */
    ar_at at[AR_ATTR];
    u32 n, nm; const u8* ms[AR_ATTR]; u64 mn[AR_ATTR];      /* vertices; the merged spans, as eng_vc_probe merges them */
    u64 content, stamp;             /* the hash eng_vc_probe makes of them; their pages' versions */
    u8* verts;
} ar_vert;
typedef struct ar_mesh {
    const u8* run; u32 count, lo, hi;       /* u16 indices; the vertices they use */
    u64 content, stamp;
    u32* map;                       /* count: index - lo, the triangle list */
    struct ar_block* b;
    ar_vert v[2];
} ar_mesh;
typedef struct ar_piece { struct ar_piece* next; size_t used, size; } ar_piece;
typedef struct ar_chunk { u32 ea, size; } ar_chunk;
typedef struct ar_file { u32 e, name, tab, nch; ar_chunk ch[AR_CHUNKS]; } ar_file;     /* what tells an arrival from another */
typedef struct ar_block {
    ar_file f;
    int used, made; u32 redo, look, stale, taken;       /* the draw thread's: it found a changed mesh; vertex sets it took */
    u64 born, again, bytes;                 /* ms; when it is searched again (0: not) */
    ar_mesh* m; u32 nm;
    ar_piece* mem;
} ar_block;

static int s_ar_on = -1;
static u32 s_ar_mb;
static int ar_on(void)
{
    if (__builtin_expect(s_ar_on < 0, 0)) {
        const char* e = getenv("PS3_PC_ARRIVE_AHEAD");
        const char* m = getenv("PS3_PC_ARRIVE_MB");
        const int on = e && *e && *e != '0';
        s_ar_mb = 96u;
#ifdef _WIN32
        MEMORYSTATUSEX ms; ms.dwLength = sizeof ms;
        if (GlobalMemoryStatusEx(&ms) && ms.ullTotalPhys < 12ull << 30) s_ar_mb = 48u;
#endif
        if (m && *m) { const int v = atoi(m); s_ar_mb = v < 8 ? 8u : v > 1024 ? 1024u : (u32)v; }
        if (on) fprintf(stderr, "[arrive] PS3_PC_ARRIVE_AHEAD: on -- a loaded block's meshes are made before their first draw (at most %u MB)\n", s_ar_mb);
        s_ar_on = on;
    }
    return s_ar_on;
}
static ar_mesh** s_ar_tab;                  /* published meshes (atomic pointers; the thread is the only writer) */
static ar_block  s_ar_b[AR_BLOCKS];         /* the thread's; .stale also the draw thread's */
static u64 s_ar_bytes;                      /* the thread's: live and retired */
/* [0] index lists taken, [1] vertices taken, [2] asked for and not there, [3] changed since, [4] another layout or span;
 * the thread's: [5] files, [6] meshes, [7] vertex sets, [8] refused: changed while read, [9] no room, [10] no class, [11] formats */
static u64 s_ar_st[12];
#define AR_COUNT(i) __atomic_fetch_add(&s_ar_st[i], 1, __ATOMIC_RELAXED)

/* ---- the draw thread -------------------------------------------------------------------------------------------- */
static inline u32 ar_slot(const u8* run, u32 count)
{
    u64 h = ((u64)(uintptr_t)run * 0x9E3779B97F4A7C15ull) ^ (u64)count * 0xC2B2AE3D27D4EB4Full;
    h ^= h >> 31;
    return (u32)h & (AR_TAB_N - 1u);
}
static inline void ar_took(const ar_mesh* m) { __atomic_fetch_add(&m->b->taken, 1u, __ATOMIC_RELAXED); }
static void ar_changed(const ar_mesh* m) { AR_COUNT(3); __atomic_store_n(&m->b->stale, 1u, __ATOMIC_RELAXED); }
/* the index list for these indices, if its bytes are still the ones it was made of; *stamp: their pages' versions */
static const ar_mesh* ar_find_ic(const u8* run, u32 count, u64* stamp)
{
    ar_mesh** t = __atomic_load_n(&s_ar_tab, __ATOMIC_ACQUIRE);
    if (!t) return NULL;
    u32 p = ar_slot(run, count);
    for (u32 i = 0; i < AR_WIN; i++, p = (p + 1u) & (AR_TAB_N - 1u)) {
        const ar_mesh* m = __atomic_load_n(&t[p], __ATOMIC_ACQUIRE);
        if (!m || m->run != run || m->count != count) continue;
        u64 st = 0;
        if (!rsx_wt_query(run, (size_t)count * 2u, &st) || st != m->stamp) { ar_changed(m); return NULL; }
        *stamp = st;
        return m;
    }
    return NULL;
}
/* the vertices for these indices, this layout and exactly this plan's spans */
static const ar_vert* ar_find_vc(const u8* run, u32 count, u32 n_refs, const rsx_vertex_layout_plan* lay, const rsx_vertex_fetch_plan* pl, u64* stamp)
{
    ar_mesh** t = __atomic_load_n(&s_ar_tab, __ATOMIC_ACQUIRE);
    if (!t) return NULL;
    int met = 0;
    u32 p = ar_slot(run, count);
    for (u32 i = 0; i < AR_WIN; i++, p = (p + 1u) & (AR_TAB_N - 1u)) {
        const ar_mesh* m = __atomic_load_n(&t[p], __ATOMIC_ACQUIRE);
        if (!m || m->run != run || m->count != count) continue;
        for (u32 k = 0; k < 2u; k++) {
            const ar_vert* v = &m->v[k];
            if (!v->lay.count) continue;
            met = 1;
            if (v->n != n_refs || v->lay.count != lay->count || v->lay.stride != lay->stride || v->lay.mask != lay->mask) continue;
            u32 s = 0;
            for (; s < lay->count; s++) {
                const u32 a = lay->attrs[s];
                const rsx_vertex_fetch_attr* f = &pl->attr[a];
                const ar_at* x = &v->at[s];
                if (x->a != a || x->type != f->desc.type || x->size != f->desc.size || x->stride != f->stride || x->elem != f->elem_size ||
                    f->desc.frequency || x->base != f->stable_base || x->first != f->stable_first || x->last != f->stable_last) break;
            }
            if (s < lay->count) continue;
            u64 st = 0; int ok = 1;
            for (u32 j = 0; j < v->nm && ok; j++) ok = rsx_wt_query(v->ms[j], (size_t)v->mn[j], &st);
            if (!ok || st != v->stamp) { ar_changed(m); return NULL; }
            *stamp = st;
            ar_took(m);
            return v;
        }
    }
    AR_COUNT(met ? 4 : 2);
    return NULL;
}

/* ---- the thread: guest memory ------------------------------------------------------------------------------------ */
static u8 s_ar_known[8192];                 /* a bit a 64 KB page: seen committed. (Nothing is committed here; without the write tracker, as on Linux, no page is) */
static int ar_page(u32 p)
{
    if (s_ar_known[p >> 3] >> (p & 7u) & 1u) return 1;
#ifdef _WIN32
    MEMORY_BASIC_INFORMATION mi;
    if (!VirtualQuery(vm_base + ((size_t)p << 16), &mi, sizeof mi) || mi.State != MEM_COMMIT || (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return 0;
    s_ar_known[p >> 3] |= (u8)(1u << (p & 7u));
    return 1;
#else
    return 0;
#endif
}
static const u8* ar_g(u32 ea, u32 n)
{
    if (!vm_base || ea < 0x10000u || !n || ea + (n - 1u) < ea) return NULL;
    for (u32 p = ea >> 16, e = (ea + n - 1u) >> 16; p <= e; p++) if (!ar_page(p)) return NULL;
    return vm_base + ea;
}
static inline u32 ar32(const u8* p) { u32 v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline u32 ar16(const u8* p) { u16 v; memcpy(&v, p, 2); return __builtin_bswap16(v); }
static inline u32 ar_r32(u32 ea) { const u8* p = ar_g(ea, 4); return p ? ar32(p) : 0u; }
static int ar_in(const ar_file* f, const u8* p, u64 n)      /* the bytes lie in one of the file's chunks */
{
    if (!p || p < vm_base) return 0;
    const u64 ea = (u64)(p - vm_base);
    for (u32 i = 0; i < f->nch; i++) if (ea >= f->ch[i].ea && ea + n <= (u64)f->ch[i].ea + f->ch[i].size) return 1;
    return 0;
}
/* one entry of the game's table: 1 = a loaded file, read the same twice. A chunk in memory has type 0 (main) or 0x101 (video) and its address;
 * the same chunk of a block that is only known, not loaded, has 0xFF00 / 0xFF01 and no address (read in a running game, 2026-12-23). */
static int ar_entry(u32 e, ar_file* f)
{
    memset(f, 0, sizeof *f);
    const u8* E = ar_g(e, AR_ELEM);
    if (!E || ar32(E + 0x80) != 3u || ar32(E) != AR_PACK) return 0;
    f->e = e; f->name = ar32(E + 0x84); f->tab = ar32(E + 0x88);
    const u8* T = ar_g(f->tab, 0x20);
    const u32 n = T ? ar32(T + 0x1C) : 0u;
    const u8* c = n && n <= 64u ? ar_g(ar32(T + 0x18), 0x1Cu * n) : NULL;
    for (u32 i = 0; c && i < n && f->nch < AR_CHUNKS; i++) {
        const u32 type = ar32(c + 0x1C * i), size = ar32(c + 0x1C * i + 4), at = ar32(c + 0x1C * i + 12);
        if ((type != 0u && type != 0x101u) || !size || size > (64u << 20) || at < 0x10000u || at + (size - 1u) < at) continue;
        f->ch[f->nch].ea = at; f->ch[f->nch++].size = size;
    }
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return f->nch && ar32(E + 0x80) == 3u && ar32(E) == AR_PACK && ar32(E + 0x84) == f->name && ar32(E + 0x88) == f->tab;
}

/* ---- the thread: memory ------------------------------------------------------------------------------------------ */
static void* ar_mem(ar_block* b, size_t n)
{
    n = (n + 63u) & ~(size_t)63u;
    ar_piece* p = b->mem;
    if (!p || p->size - p->used < n) {
        const size_t sz = (n > (1u << 20) - 64u ? n : (1u << 20) - 64u) + 64u;
        if (s_ar_bytes + sz > (u64)s_ar_mb << 20) return NULL;
        p = (ar_piece*)malloc(sz);
        if (!p) return NULL;
        p->used = 64u; p->size = sz; p->next = b->mem; b->mem = p;
        b->bytes += sz; s_ar_bytes += sz;
    }
    void* q = (u8*)p + p->used;
    p->used += n;
    return q;
}
static struct { ar_piece* p; u32 f; } s_ar_ret[4u * AR_BLOCKS];
static u32 s_ar_nret;
static void ar_reclaim(void)
{
    const u32 now = __atomic_load_n(&g.frames, __ATOMIC_ACQUIRE);
    u32 k = 0;
    for (u32 i = 0; i < s_ar_nret; i++) {
        if (now - s_ar_ret[i].f < 4u) { s_ar_ret[k++] = s_ar_ret[i]; continue; }
        for (ar_piece *p = s_ar_ret[i].p, *n; p; p = n) { n = p->next; s_ar_bytes -= p->size; free(p); }
    }
    s_ar_nret = k;
}
/* a block's meshes out of the table, its memory behind the draw thread. 0 = no place in the list yet: it stays a round longer */
static int ar_drop(ar_block* b)
{
    if (b->mem && s_ar_nret == sizeof s_ar_ret / sizeof *s_ar_ret) { ar_reclaim(); if (s_ar_nret == sizeof s_ar_ret / sizeof *s_ar_ret) return 0; }
    for (u32 i = 0; i < b->nm; i++) {
        u32 p = ar_slot(b->m[i].run, b->m[i].count);
        for (u32 k = 0; k < AR_WIN; k++, p = (p + 1u) & (AR_TAB_N - 1u))
            if (s_ar_tab[p] == &b->m[i]) { __atomic_store_n(&s_ar_tab[p], (ar_mesh*)NULL, __ATOMIC_SEQ_CST); break; }
    }
    if (b->mem) { s_ar_ret[s_ar_nret].p = b->mem; s_ar_ret[s_ar_nret++].f = __atomic_load_n(&g.frames, __ATOMIC_SEQ_CST); }
    b->m = NULL; b->nm = 0; b->mem = NULL; b->bytes = 0; b->made = 0; b->taken = 0;
    return 1;
}

/* ---- the thread: a mesh ------------------------------------------------------------------------------------------ */
/* the class of a material in a pass (pc_city_src.c class_of): slot 0 the picture, 16 the shadow maps */
static u32 ar_class(u32 mat, u32 slot)
{
    const u8* b = ar_g(mat, 8);
    const u8* m = b ? ar_g(ar32(b + 4), 0x20) : NULL;
    const u8* S = m ? ar_g(ar32(m + 0x18), 0x60) : NULL;
    if (!S) return 0;
    const u32 set = ar32(m + 0x1C);
    const u8* t = set < 4096u ? ar_g(ar32(S + 76) + 21u * set + slot, 1) : NULL;
    return t && *t != 255u ? ar_r32(ar32(S + 92) + 4u * *t) : 0u;
}
/* the registers job 204 writes for this record with this class (f_draw), and the layout its vertex program reads. 0 = not known */
static int ar_regs(const u8* rec, u32 co_ea, rsx_dispatch* r, rsx_vertex_layout_plan* lay)
{
    const u8* co = ar_g(co_ea, 0x3C);
    const u8* I = co ? ar_g(ar32(co + 0x38), 0x180) : NULL;
    const u8* V = co ? ar_g(ar32(co + 8), 144) : NULL;
    if (!I || !V) return 0;
    const u32 vp = ar32(V + 32);
    const u8* h = ar_g(vp, 64);
    if (!h) return 0;
    const u32 n = ar16(h), at = ar32(h + 16);
    if (!n || n > 512u || at > 4096u || !(h = ar_g(vp + at, 16u * n))) return 0;
    static u32 uc[512 * 4];                                                 /* (the thread's own) */
    for (u32 i = 0; i < 4u * n; i++) uc[i] = ar32(h + 4 * i);
    rsx_vp_input_analysis an = { 0xFFFFu, 0 };
    if (rsx_vp_analyze_inputs((const u8*)uc, 16u * n, &an) <= 0 || !an.exact || !an.input_mask) return 0;
    rsx_vertex_layout_plan_init(lay, an.input_mask);
    if (!lay->count || lay->count > AR_ATTR || !lay->stride) return 0;
    for (u32 a = 0; a < RSX_DSP_NUM_VERTEX_ATTR; a++) r->regs[(0x1740u + 4u * a) >> 2] = r->regs[(0x1680u + 4u * a) >> 2] = 0;
    const u8* q = ar_g(ar32(co + 8) + 0x58, 8);
    const u32 ns = q ? ar32(q + 4) : 0u;
    const u8* p = ns && ns <= 3u ? ar_g(ar32(q), 4u * ns) : NULL;
    const u8* L = I + 0xD8;
    u32 have = 0;
    for (u32 st = 0; p && st < ns; st++) {
        const u32 ta = ar32(p + 4 * st);
        const u8* t = ar_g(ta, 8);
        const u8* e = t && t[0] ? ar_g(ta + 8u, 8u * t[0]) : NULL;
        for (u32 k = 0; e && k < t[0]; k++, e += 8) {
            const u32 a = e[5];
            for (u32 w = 0; a < 16u && w < L[0] && w < 16u; w++) if (L[1 + w] == a && (L[17 + w] & 3u) == st && st < 3u) {
                r->regs[(0x1680u + 4u * a) >> 2] = ar32(rec + 0x38 + 4 * st) + L[33 + w];
                r->regs[(0x1740u + 4u * a) >> 2] = (u32)t[1] << 8 | (u32)(e[2] & 15u) << 4 | (e[1] & 7u);
                have |= 1u << a;
            }
        }
    }
    const u32 pf = ar32(rec + 0x4C);
    if (pf > 5u || pf == 4u) return 0;
    r->regs[0x1740u >> 2] = (pf & 1u) ? 0x0630u | pf : 0x0C32u;
    return !(an.input_mask & ~have);                                        /* a register no stream fills: its value is not ours to guess */
}
/* where the plan's attributes lie, merged as eng_vc_probe merges them. 0 = one is no plain span of the file */
static int ar_spans(const ar_file* f, const rsx_vertex_fetch_plan* pl, ar_vert* v)
{
    const u8* lo[AR_ATTR]; const u8* hi[AR_ATTR];
    const u32 nr = v->lay.count;
    for (u32 s = 0; s < nr; s++) {
        const u32 a = v->lay.attrs[s];
        const rsx_vertex_fetch_attr* x = &pl->attr[a];
        if (!x->desc.type || !x->desc.size || !x->elem_size || !x->stable_base || x->desc.frequency) return 0;
        const u64 len = (u64)(x->stable_last - x->stable_first) * x->stride + x->elem_size;
        if (!ar_in(f, x->stable_base, len)) return 0;
        const ar_at y = { a, x->desc.type, x->desc.size, x->stride, x->elem_size, x->stable_first, x->stable_last, x->stable_base };
        v->at[s] = y; lo[s] = x->stable_base; hi[s] = x->stable_base + len;
    }
    for (u32 i = 1; i < nr; i++)
        for (u32 j = i; j > 0 && lo[j] < lo[j - 1]; j--) {
            const u8* t = lo[j]; lo[j] = lo[j - 1]; lo[j - 1] = t;
            t = hi[j]; hi[j] = hi[j - 1]; hi[j - 1] = t;
        }
    v->nm = 0;
    for (u32 i = 0; i < nr; ) {
        const u8* a0 = lo[i]; const u8* a1 = hi[i];
        for (i++; i < nr && lo[i] <= a1 + 64; i++) if (hi[i] > a1) a1 = hi[i];
        v->ms[v->nm] = a0; v->mn[v->nm++] = (u64)(a1 - a0);
    }
    return 1;
}
static rsx_dispatch* s_ar_rsx;                      /* the thread's own registers */
static rsx_vertex_ref* s_ar_refs; static u32 s_ar_nrefs;
static rsx_vertex_fetch_plan s_ar_pl;
/* the plan of pass k of the record; the mesh's lo and hi are known */
static int ar_plan(const ar_file* f, const u8* rec, u32 k, ar_mesh* m, ar_vert* v)
{
    const u32 co = ar_class(ar32(rec + 8), k ? 16u : 0u), n = m->hi - m->lo + 1u;
    if (!co || !ar_regs(rec, co, s_ar_rsx, &v->lay)) { AR_COUNT(10); return 0; }
    if (n > s_ar_nrefs) {
        void* q = realloc(s_ar_refs, (size_t)n * sizeof *s_ar_refs);
        if (!q) return 0;
        s_ar_refs = (rsx_vertex_ref*)q; s_ar_nrefs = n;
    }
    for (u32 i = 0; i < n; i++) { s_ar_refs[i].vertex_id = m->lo + i; s_ar_refs[i].base_index = 0; }
    memset(&s_ar_pl, 0, sizeof s_ar_pl);
    rsx_vertex_fetch_plan_init_layout(&s_ar_pl, s_ar_rsx, &v->lay, eng_guest_ptr, NULL);
    rsx_vertex_fetch_plan_prepare_ex(&s_ar_pl, s_ar_refs, n, 1);
    v->n = n;
    if (!ar_spans(f, &s_ar_pl, v)) { AR_COUNT(11); return 0; }
    return 1;
}
static int ar_same(const ar_vert* v)                /* the pages are protected and as they were */
{
    u64 st = 0;
    for (u32 j = 0; j < v->nm; j++) if (!rsx_wt_query(v->ms[j], (size_t)v->mn[j], &st)) return 0;
    return st == v->stamp;
}
static void ar_publish(ar_mesh* m)
{
    u32 p = ar_slot(m->run, m->count);
    for (u32 i = 0; i < AR_WIN; i++, p = (p + 1u) & (AR_TAB_N - 1u))
        if (!s_ar_tab[p]) { __atomic_store_n(&s_ar_tab[p], m, __ATOMIC_RELEASE); return; }
}
/* the record's indices: their place, how many, the vertices they use. 0 = not a static mesh of this file */
static int ar_record(const ar_file* f, const ar_chunk* c, u32 r, ar_mesh* m)
{
    const u8* p = vm_base + r;
    const u32 count = 3u * ar16(p + 4), nv = ar32(p + 0x48), mat = ar32(p + 8), ix = ar32(p + 0x44);
    if (!count || !nv || nv > 65536u || ar32(p + 0x4C) > 5u) return 0;
    if (mat < c->ea || mat - c->ea >= c->size - 0x30u || (mat & 3u) || ar32(vm_base + mat) != 0x1E06u) return 0;
    const u8* run = eng_guest_ptr(NULL, ix >> 31 ? RSX_LOCATION_MAIN : RSX_LOCATION_LOCAL, ix & 0x7FFFFFFFu, 2u * count);
    if (!ar_in(f, run, 2u * (u64)count)) return 0;
    m->run = run; m->count = count; m->hi = nv;     /* (nv until the indices are read) */
    return 1;
}
static int ar_range(ar_mesh* m, u32 nv)
{
    u32 lo = 65535u, hi = 0;
    for (u32 i = 0; i < m->count; i++) { const u32 v = ar16(m->run + 2u * i); lo = v < lo ? v : lo; hi = v > hi ? v : hi; }
    m->lo = lo; m->hi = hi;
    return hi >= lo && hi < nv && hi - lo < m->count;
}
/* the pages of a block's meshes, protected in as few calls as they allow (rsx_wtrack.c grants 256 a picture to everybody) */
static u8 s_ar_pg[1u << 17];                        /* a bit a 4 KB page of guest memory */
static void ar_mark(const u8* p, u64 n)
{
    const u64 a = (u64)(p - vm_base);
    for (u64 q = a >> 12, e = (a + n - 1u) >> 12; q <= e && q < (1u << 20); q++) s_ar_pg[q >> 3] |= (u8)(1u << (q & 7u));
}
static void ar_arm(const ar_file* f)
{
    u32 calls = 0;
    for (u32 i = 0; i < f->nch; i++) {
        const u32 p0 = f->ch[i].ea >> 12, p1 = (u32)(((u64)f->ch[i].ea + f->ch[i].size - 1u) >> 12);
        for (u32 p = p0; p <= p1; p++) {
            if (!(s_ar_pg[p >> 3] >> (p & 7u) & 1u)) continue;
            u32 q = p;
            while (q < p1 && (s_ar_pg[(q + 1u) >> 3] >> ((q + 1u) & 7u) & 1u)) q++;
            u64 st = 0;
            if (calls < 128u) (void)rsx_wt_arm(vm_base + ((size_t)p << 12), (size_t)(q - p + 1u) << 12, &st);
            calls++;
            p = q;
        }
        for (u32 p = p0; p <= p1; p++) s_ar_pg[p >> 3] &= (u8)~(1u << (p & 7u));
    }
}
/* everything of a block. 0 = its materials are not in place yet */
static int ar_make(ar_block* b)
{
    static u32 recs[AR_MESHES];
    const ar_file* f = &b->f;
    u32 n = 0, bad = 0, want = 0;
    const u64 cls0 = s_ar_st[10];
    AR_COUNT(5);
    for (u32 i = 0; i < f->nch; i++) if (!ar_g(f->ch[i].ea, f->ch[i].size)) return 1;
    for (u32 i = 0; i < f->nch; i++) {
        const ar_chunk* c = &f->ch[i];
        if (c->ea >= 0xC0000000u || c->size < 0x80u) continue;             /* records are in main memory */
        ar_mesh t;
        for (u32 r = (c->ea + 15u) & ~15u; r + 0x50u <= c->ea + c->size && n < AR_MESHES; r += 16u) if (ar_record(f, c, r, &t)) recs[n++] = r;
    }
    if (!n) return 1;
    b->m = (ar_mesh*)ar_mem(b, (size_t)n * sizeof *b->m);
    if (!b->m) { AR_COUNT(9); return 1; }
    memset(b->m, 0, (size_t)n * sizeof *b->m);
    /* where everything lies; then the pages protected; then the versions; and only then the bytes that count are read */
    for (u32 i = 0; i < n; i++) {
        ar_mesh* m = &b->m[b->nm];
        const u8* rec = vm_base + recs[i];
        u32 ci = 0; while (ci < f->nch && !(recs[i] >= f->ch[ci].ea && recs[i] - f->ch[ci].ea < f->ch[ci].size)) ci++;
        memset(m, 0, sizeof *m);
        if (ci == f->nch || !ar_record(f, &f->ch[ci], recs[i], m) || !ar_range(m, m->hi)) { bad++; continue; }
        m->b = b;
        int any = 0;
        for (u32 k = 0; k < 2u; k++) {
            want++;
            if (!ar_plan(f, rec, k, m, &m->v[k])) { m->v[k].lay.count = 0; continue; }
            for (u32 j = 0; j < m->v[k].nm; j++) ar_mark(m->v[k].ms[j], m->v[k].mn[j]);
            any = 1;
        }
        if (!any) continue;
        ar_mark(m->run, 2u * (u64)m->count);
        recs[b->nm++] = recs[i];
    }
    ar_arm(f);
    const int late = want && (s_ar_st[10] - cls0) * 2u > want;
    u32 k = 0;
    for (u32 i = 0; i < b->nm; i++) {
        ar_mesh* m = &b->m[i];
        const u8* rec = vm_base + recs[i];
        const u32 lo = m->lo, hi = m->hi;
        const size_t ib = (size_t)m->count * 2u;
        m->stamp = 0;
        if (!rsx_wt_query(m->run, ib, &m->stamp)) { AR_COUNT(8); continue; }
        for (u32 q = 0; q < 2u; q++) if (m->v[q].lay.count) {
            m->v[q].stamp = 0;
            for (u32 j = 0; j < m->v[q].nm; j++) if (!rsx_wt_query(m->v[q].ms[j], (size_t)m->v[q].mn[j], &m->v[q].stamp)) { m->v[q].lay.count = 0; AR_COUNT(8); break; }
        }
        if (!ar_range(m, 65536u) || m->lo != lo || m->hi != hi) { AR_COUNT(8); continue; }
        if (!(m->map = (u32*)ar_mem(b, (size_t)m->count * 4u))) { AR_COUNT(9); break; }
        for (u32 j = 0; j < m->count; j++) m->map[j] = ar16(m->run + 2u * j) - lo;
        m->content = eng_hash_span(m->run, ib, 0x2B992DDFA23249D6ull);      /* eng_ic_probe's seed */
        int any = 0;
        for (u32 q = 0; q < 2u; q++) {
            ar_vert* v = &m->v[q];
            if (!v->lay.count) continue;
            const ar_vert was = *v;
            v->lay.count = 0;
            ar_vert now; memset(&now, 0, sizeof now);
            if (!ar_plan(f, rec, q, m, &now)) continue;
            if (now.nm != was.nm || memcmp(now.ms, was.ms, sizeof(now.ms[0]) * now.nm) || memcmp(now.mn, was.mn, sizeof(now.mn[0]) * now.nm)) { AR_COUNT(8); continue; }
            now.stamp = was.stamp;
            if (!(now.verts = (u8*)ar_mem(b, (size_t)now.n * now.lay.stride))) { AR_COUNT(9); continue; }
            u64 c = 0x51ED270B27A3F5E1ull;                                  /* eng_vc_probe's */
            for (u32 j = 0; j < now.nm; j++) c = eng_hash_span(now.ms[j], now.mn[j], c);
            now.content = c;
            if (!rsx_vertex_fetch_all_ex(&s_ar_pl, s_ar_refs, now.n, now.verts, 1)) { AR_COUNT(11); continue; }
            if (!ar_same(&now)) { AR_COUNT(8); continue; }
            *v = now; any = 1; AR_COUNT(7);
        }
        u64 st = 0;
        if (!any || !rsx_wt_query(m->run, ib, &st) || st != m->stamp) { if (any) AR_COUNT(8); continue; }
        if (k != i) b->m[k] = *m;
        ar_publish(&b->m[k]); k++;
        AR_COUNT(6);
    }
    b->nm = k;
    return !late;
}

/* ---- the thread: the table of loaded files ------------------------------------------------------------------------ */
static void ar_round(u64 now)
{
    static ar_file f[AR_BLOCKS];
    u32 n = 0;
    const u8* P = ar_g(AR_POOL, 0x24);
    if (P && ar32(P + 0x14) == AR_ELEM) {
        const u32 count = ar32(P) < 4096u ? ar32(P) : 4096u;
        u32 l = ar32(P + 0x20);
        for (u32 g8 = 0; l && count && g8 < 16u; g8++) {
            const u8* L = ar_g(l, 16);
            if (!L) break;
            const u32 e0 = ar32(L);
            for (u32 i = 0; i < count && n < AR_BLOCKS; i++) if (ar_entry(e0 + AR_ELEM * i, &f[n])) n++;
            l = ar32(L + 4);
        }
    }
    static u8 seen[AR_BLOCKS];
    memset(seen, 0, sizeof seen);
    for (u32 i = 0; i < AR_BLOCKS; i++) {
        ar_block* b = &s_ar_b[i];
        if (!b->used) continue;
        u32 k = 0;
        while (k < n && (seen[k] || memcmp(&f[k], &b->f, sizeof f[k]))) k++;
        if (k < n) {
            seen[k] = 1;
            if (b->made && b->nm && b->redo < AR_REDO) {        /* the same entry, but is it the same file still? one mesh a look */
                const ar_mesh* m = &b->m[b->look++ % b->nm];
                u64 st = 0;
                if (!rsx_wt_query(m->run, (size_t)m->count * 2u, &st) || st != m->stamp) __atomic_store_n(&b->stale, 1u, __ATOMIC_RELAXED);
            }
            if (__atomic_exchange_n(&b->stale, 0u, __ATOMIC_RELAXED) && b->made && b->redo < AR_REDO) { if (ar_drop(b)) { b->redo++; b->again = now + 250u; } }
        } else if (ar_drop(b)) b->used = 0;            /* (else: next round) */
    }
    for (u32 k = 0; k < n; k++) {
        if (seen[k]) continue;
        u32 i = 0;
        while (i < AR_BLOCKS && s_ar_b[i].used) i++;
        if (i == AR_BLOCKS) break;
        ar_block* b = &s_ar_b[i];
        memset(b, 0, sizeof *b);
        b->f = f[k]; b->used = 1; b->born = now; b->again = now;
    }
    ar_reclaim();
    /* one block a round, the newest arrival first: it is the next to be shown */
    ar_block* b = NULL;
    for (u32 i = 0; i < AR_BLOCKS; i++) {
        ar_block* x = &s_ar_b[i];
        if (x->used && !x->made && x->again && now >= x->again && (!b || x->born > b->born)) b = x;
    }
    if (!b) return;
    if (s_ar_bytes + (16u << 20) > (u64)s_ar_mb << 20 && s_ar_bytes) {      /* room: the oldest one goes, if it is old */
        ar_block* o = NULL; int od = 0;
        for (u32 i = 0; i < AR_BLOCKS; i++) {
            ar_block* x = &s_ar_b[i];
            if (!x->used || !x->mem || now - x->born <= AR_OLD_MS) continue;
            const int done = __atomic_load_n(&x->taken, __ATOMIC_RELAXED) >= x->nm;      /* (two sets a mesh: half of them) */
            if (!o || done > od || (done == od && x->born < o->born)) { o = x; od = done; }
        }
        if (o && ar_drop(o)) o->again = 0;
        return;                                                             /* the memory comes back in four pictures */
    }
    if (ar_make(b)) { b->made = 1; b->again = 0; }
    else {
        if (!ar_drop(b)) { b->made = 1; b->again = 0; return; }
        if (b->redo++ < AR_REDO) b->again = now + 250u; else b->again = 0;
    }
}
#ifdef _WIN32
static u64 ar_ms(void) { return GetTickCount64(); }
static void ar_nap(void) { Sleep(16); }
#else
static u64 ar_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (u64)t.tv_sec * 1000u + (u64)t.tv_nsec / 1000000u; }
static void ar_nap(void) { usleep(16000); }
#endif
static void ar_report(void)
{
    static u64 was[12]; static u32 last;
    const u32 fr = __atomic_load_n(&g.frames, __ATOMIC_RELAXED);
    if (fr - last < 600u) return;
    last = fr;
    u64 c[12]; int any = 0;
    for (int i = 0; i < 12; i++) { c[i] = __atomic_load_n(&s_ar_st[i], __ATOMIC_RELAXED); any |= c[i] != was[i]; }
    if (!any) return;
    fprintf(stderr, "[arrive] frame %u: %llu files looked at, %llu meshes made (%llu vertex sets), %.0f MB | taken at a first draw: %llu lists, %llu vertices;"
            " not there %llu, changed %llu, another layout %llu | not made: changed while read %llu, no room %llu, no class %llu, formats %llu\n", fr,
            (unsigned long long)c[5], (unsigned long long)c[6], (unsigned long long)c[7], (double)s_ar_bytes / 1048576.0, (unsigned long long)c[0], (unsigned long long)c[1],
            (unsigned long long)c[2], (unsigned long long)c[3], (unsigned long long)c[4], (unsigned long long)c[8], (unsigned long long)c[9], (unsigned long long)c[10],
            (unsigned long long)c[11]);
    memcpy(was, c, sizeof was);
}
#ifdef _WIN32
static void __cdecl ar_thread(void* arg)
#else
static void* ar_thread(void* arg)
#endif
{
    (void)arg;
    while (__atomic_load_n(&s_ar_on, __ATOMIC_ACQUIRE) > 0) { ar_nap(); if (rsx_wt_mode_fast() == 1) ar_round(ar_ms()); ar_report(); }     /* (0: rsx_draw_engine_shutdown) */
#ifndef _WIN32
    return NULL;
#endif
}
static int ar_init(void)
{
    s_ar_rsx = (rsx_dispatch*)calloc(1, sizeof *s_ar_rsx);
    ar_mesh** t = (ar_mesh**)calloc(AR_TAB_N, sizeof *t);
    if (!s_ar_rsx || !t) { free(t); return 0; }
    __atomic_store_n(&s_ar_tab, t, __ATOMIC_RELEASE);
    return 1;
}
/* the draw thread, once */
static void ar_start(void)
{
    static int done;
    if (done) return;
    done = 1;
    if (!ar_init()) { s_ar_on = 0; return; }
#ifdef _WIN32
    if (_beginthread(ar_thread, 0, NULL) == (uintptr_t)-1L) s_ar_on = 0;
#else
    pthread_t th;
    if (pthread_create(&th, NULL, ar_thread, NULL) == 0) pthread_detach(th); else s_ar_on = 0;
#endif
}
