/* pc_city.c -- the city registry's records (pc_city.h). No Vulkan, no guest memory, no guest calls: the source side is
 * pc_city_src.c, the GPU side pc_city_vk.inc, the culling pc_city_cull.c.
 *
 * WHO WRITES WHAT. The arrays (meshes, instances, materials, buckets) are written by the render thread only, in
 * pc_city_frame. Everyone else hands changes in; a frame takes them over, so what a frame reads never moves under it.
 * Per frame with nothing streaming: one load of the change count.
 *
 * WHO DRAWS WHAT, WHEN. Every instance has a life per pass: the generations [from, until) in which the city draws it.
 * pc_city_owns_at(entry, pass, g) and the drawing of a mark with generation g read the same life, so an object is drawn
 * by exactly one of the two paths however late the GPU gets there. A life is opened and closed in pc_city_frame only,
 * always at the generation being published, which nobody has asked for yet: an answer once given never changes. What has
 * left (an instance, its mesh, its material, its bucket) stays as it was until no view that may still be drawn, and none on
 * the GPU, was built before it left: the culling knows that frame (city_set_settled). */
#include "pc_city_core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif

struct pc_city_stats g_city_stats;
uint32_t g_city_way[CW_COUNT];
static uint32_t s_way_block[2];                         /* the last pass block that was not the class's, and the class's */
void city_count(uint32_t* c, uint32_t n) { __atomic_add_fetch(c, n, __ATOMIC_RELAXED); }

#ifdef _WIN32
static __declspec(thread) int t_low, t_held;
#define LK(l) ((PSRWLOCK)(void*)&(l)->v)
void city_thread_is_low(void) { t_low = 1; SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); }
int city_lock_try(city_lock* l)
{
    for (int i = 0; i < 1000; i++) { if (TryAcquireSRWLockExclusive(LK(l))) { t_held++; return 1; } YieldProcessor(); }
    return 0;
}
void city_lock_take(city_lock* l)
{
    if (t_low && !t_held) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    if (!TryAcquireSRWLockExclusive(LK(l))) AcquireSRWLockExclusive(LK(l));
    t_held++;
}
void city_lock_give(city_lock* l)
{
    ReleaseSRWLockExclusive(LK(l));
    if (!--t_held && t_low) SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
}
#else
void city_thread_is_low(void) {}
int  city_lock_try(city_lock* l)
{
    for (int i = 0; i < 1000; i++) { if (!pthread_mutex_trylock(&l->v)) return 1; __builtin_ia32_pause(); }
    return 0;
}
void city_lock_take(city_lock* l) { pthread_mutex_lock(&l->v); }
void city_lock_give(city_lock* l) { pthread_mutex_unlock(&l->v); }
#endif

int pc_city_on(void)
{
    static int s = -1;
    int v = __atomic_load_n(&s, __ATOMIC_RELAXED);
    if (v < 0) {
        const char* e = getenv("PS3_PC_CITY");
        v = !(e && *e == '0');
        __atomic_store_n(&s, v, __ATOMIC_RELAXED);
    }
    return v;
}

int pc_city_keep(void)
{
    static int s = -1;
    int v = __atomic_load_n(&s, __ATOMIC_RELAXED);
    if (v < 0) {
        const char* e = getenv("PS3_PC_CITY_KEEP");
        v = e && *e >= '0' && *e <= '2' ? *e - '0' : 0;  /* 0 until its pictures are checked; 1 = keep, 2 = new materials are learned from their files too (AHEAD) */
        __atomic_store_n(&s, v, __ATOMIC_RELAXED);
    }
    return v;
}

int pc_city_lists(void)
{
    static int s = -1;
    int v = __atomic_load_n(&s, __ATOMIC_RELAXED);
    if (v < 0) {
        const char* e = getenv("PS3_PC_CITY_LISTS");
        v = e && *e >= '0' && *e <= '2' ? *e - '0' : 0;
        __atomic_store_n(&s, v, __ATOMIC_RELAXED);
    }
    return v;
}

/* the live switch (the debug tool): off = no view hands the city over any more, so the old path draws all of it from the next
 * frame on; what is registered stays, for the way back */
static int s_live = 1;
int  pc_city_live(void) { return __atomic_load_n(&s_live, __ATOMIC_RELAXED) && pc_city_on(); }
void pc_city_set_live(int on)
{
    if (__atomic_exchange_n(&s_live, on != 0, __ATOMIC_RELAXED) != (on != 0)) fprintf(stderr, "[city] switched %s\n", on ? "on" : "off: the old path draws everything");
}

/* ---- what the draw engine drew in the frame that ends (pc_city_cull.c's line has the city's own part) ---- */
static uint32_t s_drew[2];
void pc_city_drew(uint32_t draws, uint32_t shadow)
{
    static uint64_t sum[2]; static uint32_t n;
    s_drew[0] = draws; s_drew[1] = shadow;
    if (pc_city_on() || draws <= 100u) return;
    sum[0] += draws; sum[1] += shadow;
    if (++n < 1800u) return;
    fprintf(stderr, "[city] off: a frame has %u draws, %u of them shadow maps (mean of %u)\n", (uint32_t)(sum[0] / n), (uint32_t)(sum[1] / n), n);
    sum[0] = sum[1] = n = 0;
}
void pc_city_drew_get(uint32_t out[2]) { out[0] = s_drew[0]; out[1] = s_drew[1]; }

/* ---- ranges ---------------------------------------------------------------------------------------------------------- */
int city_alloc_init(struct city_alloc* a, uint64_t size)
{
    memset(a, 0, sizeof *a);
    a->cap = 256; a->f = (struct city_free*)malloc(a->cap * sizeof *a->f);
    if (!a->f) return 0;
    a->size = size; a->n = size ? 1u : 0u;
    a->f[0].at = 0; a->f[0].size = size;
    return 1;
}
void city_alloc_done(struct city_alloc* a) { free(a->f); memset(a, 0, sizeof *a); }
static int alloc_insert(struct city_alloc* a, uint32_t i, uint64_t at, uint64_t size)
{
    if (a->n == a->cap) {
        struct city_free* n = (struct city_free*)realloc(a->f, 2u * a->cap * sizeof *n);
        if (!n) return 0;
        a->f = n; a->cap *= 2u;
    }
    memmove(a->f + i + 1, a->f + i, (a->n - i) * sizeof *a->f);
    a->f[i].at = at; a->f[i].size = size; a->n++;
    return 1;
}
uint64_t city_alloc_take(struct city_alloc* a, uint64_t size, uint32_t align)
{
    if (!size || !align) return ~0ull;
    for (uint32_t i = 0; i < a->n; i++) {
        const uint64_t at = (a->f[i].at + align - 1u) / align * align, pad = at - a->f[i].at;
        if (a->f[i].size < pad || a->f[i].size - pad < size) continue;
        const uint64_t rest = a->f[i].size - pad - size;
        if (pad && rest) { if (!alloc_insert(a, i + 1, at + size, rest)) return ~0ull; a->f[i].size = pad; }
        else if (pad) a->f[i].size = pad;
        else if (rest) { a->f[i].at = at + size; a->f[i].size = rest; }
        else { memmove(a->f + i, a->f + i + 1, (a->n - i - 1) * sizeof *a->f); a->n--; }
        a->used += size; if (a->used > a->peak) a->peak = a->used;
        return at;
    }
    return ~0ull;
}
void city_alloc_free(struct city_alloc* a, uint64_t at, uint64_t size)
{
    if (!size || at + size > a->size) return;
    uint32_t lo = 0, hi = a->n;                         /* the first free range behind it */
    while (lo < hi) { const uint32_t m = (lo + hi) / 2u; if (a->f[m].at < at) lo = m + 1; else hi = m; }
    const int prev = lo && a->f[lo - 1].at + a->f[lo - 1].size == at, next = lo < a->n && at + size == a->f[lo].at;
    if (prev && next) {
        a->f[lo - 1].size += size + a->f[lo].size;
        memmove(a->f + lo, a->f + lo + 1, (a->n - lo - 1) * sizeof *a->f); a->n--;
    } else if (prev) a->f[lo - 1].size += size;
    else if (next) { a->f[lo].at = at; a->f[lo].size += size; }
    else if (!alloc_insert(a, lo, at, size)) return;    /* (no memory for the list: the range is lost, not handed out twice) */
    a->used -= size;
}

/* ---- ids ------------------------------------------------------------------------------------------------------------- */
struct ids { uint32_t cap, high, nfree, head, tail; uint32_t* free; uint32_t *rid, *rfr; };   /* rid / rfr: a ring of ids waiting */
static int ids_init(struct ids* d, uint32_t cap)
{
    memset(d, 0, sizeof *d);
    d->cap = cap; d->free = (uint32_t*)malloc(4u * cap); d->rid = (uint32_t*)malloc(4u * cap); d->rfr = (uint32_t*)malloc(4u * cap);
    return d->free && d->rid && d->rfr;
}
static uint32_t ids_take(struct ids* d) { return d->nfree ? d->free[--d->nfree] : d->high < d->cap ? d->high++ : PC_CITY_NONE; }
static void ids_retire(struct ids* d, uint32_t id, uint32_t frame) { const uint32_t k = d->tail++ % d->cap; d->rid[k] = id; d->rfr[k] = frame; }
static void ids_frame(struct ids* d, uint32_t frame)
{
    while (d->head != d->tail && (int32_t)(frame - d->rfr[d->head % d->cap]) >= (int32_t)CITY_RETIRE) d->free[d->nfree++] = d->rid[d->head++ % d->cap];
}

/* ---- the registry ------------------------------------------------------------------------------------------------------ */
enum { CH_MESH = 1, CH_MESH_DEL, CH_INST, CH_INST_DEL, CH_MAT_DEL };
struct change { uint32_t kind, id, material, was;       /* was: CH_INST in place of that instance (+ 1) */
    union { struct city_mesh m; struct city_instance i; } u; };
struct changes { struct change* c; uint32_t n, cap; };
#define MAX_ROWS CITY_CAP_ROWS
#define ROW_PAGE 64u                    /* 1 KB */
struct mat {
    uint64_t content; uint32_t refs, shader[CITY_PASS_COUNT], first, count, next, dead;
    uint32_t leave, lframe;             /* what was learned of it goes: 1 asked for, 2 its instances left in frame lframe */
    uint32_t older, newer;              /* kept (no user, still whole): its place in the list, R.oldest first */
    uint8_t kept, keep;                 /* keep: it may be */
    struct city_learned l[CITY_PASS_COUNT];
};
#define MH_N 32768u
#define KIND_N 2048u
#define OWN_LIVE(p) (1u << (16u + (p)))
/* an entry of the game: v = material | the passes it is registered in; by[p]: the instance (+ 1) its life is a copy of */
struct own { uint32_t ea, v; struct city_life life[CITY_PASS_COUNT]; uint32_t by[CITY_PASS_COUNT]; };
struct owntab { uint32_t mask, used, pad[6]; struct own e[]; };
struct dead_tab { struct owntab* t; uint32_t frame; };
struct leave { uint32_t kind, id; };
#define CITY_FLIGHT 8u                  /* without the culling's word (the tests): a frame is over after so many */
#define OPEN_BUDGET 8192u               /* lives opened in one frame */

static city_lock s_lk;                  /* changes, ids, materials, the ownership table's writers */
static struct {
    int ready;
    struct city_mesh* mesh; struct city_instance* inst; struct city_material* gmat;
    uint32_t* inst_entry; uint32_t* inst_mat;           /* per instance: its entry, its material (render thread) */
    struct ids im, ii;
    struct changes in, out;                             /* in: being filled; out: being applied */
    struct mat* mat; uint32_t nmat, mh[MH_N], mat_free;
    uint32_t (*live)[CITY_PASS_COUNT];                  /* per material: its instance records per pass */
    uint32_t oldest, newest, nkept, inuse, kmax;        /* the kept ones' list; ids that have rows; how many of those there may be */
    uint8_t* idle;                                      /* per material: kept, and nothing about it left to do in buckets() */
    uint64_t (*unit)[CITY_PASS_COUNT][PC_CITY_MAT_TEX]; uint8_t* hunit;
    uint64_t (*sig)[CITY_PASS_COUNT]; struct city_kind* kind; uint32_t nkind, aserial;     /* AHEAD */
    uint8_t *rdy, *on;                                  /* per material, bit p: its pipeline is ready; its instances may be the city's */
    struct city_shader* shader; uint32_t nshader;
    struct city_layout* layout; uint32_t nlayout;
    uint32_t (*rows)[4]; struct city_alloc ra; uint32_t rows_high, rlo, rhi;
    uint64_t rpage[CITY_CAP_ROWS / ROW_PAGE / 64u];     /* the pages of rows that changed, a bit each */
    struct { uint64_t at; uint32_t n, frame; } *rdead; uint32_t nrdead, caprdead;
    struct owntab* own; struct dead_tab odead[8];
    /* the render thread's own */
    struct city_bucket* bucket[CITY_PASS_COUNT]; uint32_t* bshader[CITY_PASS_COUNT]; uint32_t* bmat[CITY_PASS_COUNT];
    uint32_t* bucket_of[CITY_PASS_COUNT]; uint32_t capb[CITY_PASS_COUNT];
    uint32_t *chm, *chi, nchm, nchi; uint8_t *chmf, *chif;
    uint32_t *chg, nchg; uint8_t* chgf;                 /* materials whose GPU record changed (pc_city_keep) */
    uint8_t *delm, *gone;                               /* per instance: its removal is on the way; its entry's memory is no longer the game object's */
    struct city_life (*life)[CITY_PASS_COUNT]; uint32_t* wframe;    /* per instance: its lives, the frame one was closed in last */
    uint32_t nopen[CITY_PASS_COUNT];
    uint32_t *cand, ncand, capcand;                     /* instances whose lives have to be looked at */
    uint32_t *late, *late2, nlate, caplate, caplate2;                     /* (pc_city_keep) those that could not open theirs yet: again in a few frames */
    uint32_t (*swap)[2], nswap, capswap;                /* (pc_city_keep) instances: the old one, the one in its place */
    uint32_t *lch, nlch; uint8_t *lchf, *lmat; int lmats;                 /* (pc_city_lists) instances this generation moves in the draw lists; materials all of whose instances do */
    uint8_t* mchg; int mat_lives;                       /* (pc_city_keep, pc_city_lists) per material: its `on` changed, so its instances' lives do */
    struct leave* lv; uint32_t nlv, lvh, caplv;         /* what has left and is still drawable, oldest first */
    int all_lives, lives, pend_lives, lives_ever; uint32_t opened;
    uint8_t* mflag; int mflag_new;                      /* per material: CITY_MESH_* its programs turned out to need */
    struct pc_city_view view;
    uint32_t frame, held, pend_ready, ndel; int bindless, buckets_dirty;
    int (*pipe_ready)(uint32_t, uint32_t);
    void (*forgotten)(uint32_t, uint32_t);
    uint32_t (*settled)(void); uint32_t old;            /* old: everything built from what was published before that frame is over */
    uint32_t* bempty[CITY_PASS_COUNT];                  /* per bucket: the frame it was last in use */
} R;
static uint8_t s_drawing[CITY_PASS_COUNT];
static uint32_t s_gen;                  /* the newest generation in which a life began or ended */
static int s_urgent;

static int reg_init(void)
{
    if (__atomic_load_n(&R.ready, __ATOMIC_ACQUIRE)) return R.ready > 0;
    city_lock_take(&s_lk);
    if (!R.ready) {
        int ok = ids_init(&R.im, CITY_CAP_MESH) && ids_init(&R.ii, CITY_CAP_INST);
#define NEW(p, n) ok = ok && (((p) = calloc((n), sizeof *(p))) != NULL)
        NEW(R.mesh, CITY_CAP_MESH); NEW(R.inst, CITY_CAP_INST); NEW(R.gmat, CITY_CAP_MAT);
        NEW(R.inst_entry, CITY_CAP_INST); NEW(R.inst_mat, CITY_CAP_INST);
        NEW(R.mat, CITY_CAP_MAT); NEW(R.live, CITY_CAP_MAT); NEW(R.rdy, CITY_CAP_MAT); NEW(R.on, CITY_CAP_MAT);
        if (pc_city_keep()) { NEW(R.idle, CITY_CAP_MAT); NEW(R.unit, CITY_CAP_MAT); NEW(R.hunit, CITY_CAP_MAT); NEW(R.chg, CITY_CAP_MAT); NEW(R.chgf, CITY_CAP_MAT); }
        if (pc_city_keep() || pc_city_lists()) NEW(R.mchg, CITY_CAP_MAT);
        if (pc_city_lists()) { NEW(R.lch, CITY_CAP_INST); NEW(R.lchf, CITY_CAP_INST); NEW(R.lmat, CITY_CAP_MAT); }
        if (pc_city_keep() > 1) { NEW(R.sig, CITY_CAP_MAT); NEW(R.kind, KIND_N); }
        NEW(R.shader, CITY_CAP_SHADER); NEW(R.layout, CITY_CAP_LAYOUT); NEW(R.rows, MAX_ROWS);
        NEW(R.chm, CITY_CAP_MESH); NEW(R.chi, CITY_CAP_INST); NEW(R.chmf, CITY_CAP_MESH); NEW(R.chif, CITY_CAP_INST);
        NEW(R.delm, CITY_CAP_INST); NEW(R.gone, CITY_CAP_INST); NEW(R.life, CITY_CAP_INST); NEW(R.wframe, CITY_CAP_INST); NEW(R.mflag, CITY_CAP_MAT);
        for (int p = 0; p < CITY_PASS_COUNT; p++) {
            NEW(R.bucket_of[p], CITY_CAP_MAT);
            if (ok) memset(R.bucket_of[p], 0xFF, 4u * CITY_CAP_MAT);
        }
#undef NEW
        ok = ok && city_alloc_init(&R.ra, MAX_ROWS);
        if (ok) {
            R.own = (struct owntab*)calloc(1, sizeof(struct owntab) + 32768u * sizeof(struct own));
            if (R.own) R.own->mask = 32767u; else ok = 0;
        }
        R.kmax = CITY_CAP_MAT / 4u * 3u;
        R.nmat = 1; R.rlo = ~0u;                         /* (material 0 is never handed out) */
        __atomic_store_n(&R.ready, ok ? 1 : -1, __ATOMIC_RELEASE);
        if (!ok) fprintf(stderr, "[city] no memory for the registry: the old path draws everything\n");
    }
    city_lock_give(&s_lk);
    return R.ready > 0;
}

#define GROW2(p, n, cap, first) ((n) < (cap) ? 1 : grow2((void**)&(p), &(cap), sizeof *(p), first))
static int grow2(void** p, uint32_t* cap, size_t each, uint32_t first)
{
    const uint32_t nc = *cap ? 2u * *cap : first;
    void* q = realloc(*p, nc * each);
    if (!q) return 0;
    *p = q; *cap = nc;
    return 1;
}
static struct change* change_new(void)                  /* locked */
{
    struct changes* q = &R.in;
    if (q->n == q->cap) {
        const uint32_t nc = q->cap ? 2u * q->cap : 1024u;
        struct change* n = (struct change*)CITY_REALLOC(q->c, nc * sizeof *n);
        if (!n) return NULL;
        q->c = n; q->cap = nc;
    }
    return &q->c[q->n++];
}

/* ---- ownership: which entries the city draws (lock-free readers) ---------------------------------------------------------- */
_Static_assert(sizeof(struct own) == 32, "two entries a cache line");
#define ST(p, v) __atomic_store_n(&(p), (v), __ATOMIC_RELEASE)
#define LD(p)    __atomic_load_n(&(p), __ATOMIC_ACQUIRE)
/* The order of the two words matters to readers without a lock, who read until first. Opening: every generation asked so
 * far is before c, whatever the old until was. */
static void life_open(struct city_life* l, uint32_t c) { ST(l->from, c); ST(l->until, ~0u); }
static void life_close(struct city_life* l, uint32_t c) { ST(l->until, c); }
static void life_none(struct city_life* l) { ST(l->until, 0u); ST(l->from, 0u); }

static inline uint32_t own_hash(uint32_t ea) { return (ea >> 4) * 0x9E3779B1u; }
static struct own* own_find(struct owntab* t, uint32_t ea, int make)     /* locked when make */
{
    for (uint32_t i = own_hash(ea) >> 7, k = 0; k <= t->mask; i++, k++) {
        struct own* e = &t->e[i & t->mask];
        const uint32_t a = LD(e->ea);
        if (a == ea) return e;
        if (!a) { if (!make) return NULL; t->used++; ST(e->ea, ea); return e; }
    }
    return NULL;
}
static int own_used(const struct own* e) { return e->v || e->by[0] || e->by[1]; }
static struct own* own_make(uint32_t ea)                 /* locked */
{
    struct owntab* t = R.own;
    if (t->used * 4u >= (t->mask + 1u) * 3u) {           /* full of old keys: the live ones into a new table, the old one later */
        uint32_t live = 0;
        for (uint32_t i = 0; i <= t->mask; i++) live += own_used(&t->e[i]);
        uint32_t n = t->mask + 1u;
        while (n < live * 4u) n *= 2u;
        struct owntab* q = (struct owntab*)calloc(1, sizeof *q + sizeof(struct own) * (size_t)n);
        int slot = -1;
        for (int k = 0; k < 8; k++) if (!R.odead[k].t) { slot = k; break; }
        if (q && slot >= 0) {
            q->mask = n - 1u;
            for (uint32_t i = 0; i <= t->mask; i++) if (own_used(&t->e[i])) *own_find(q, t->e[i].ea, 1) = t->e[i];
            R.odead[slot].t = t; R.odead[slot].frame = R.frame;
            ST(R.own, q); t = q;
        } else free(q);
    }
    return own_find(t, ea, 1);
}
static const struct own* own_get(uint32_t ea)
{
    return LD(R.ready) <= 0 || !ea ? NULL : own_find(LD(R.own), ea, 0);
}
int pc_city_owns_at(uint32_t entry_ea, uint32_t pass, uint32_t g)
{
    if (!g || g == CITY_GENERATION_TRIAL || pass >= CITY_PASS_COUNT) return 0;
    const struct own* e = own_get(entry_ea);
    if (!e) return 0;
    const uint32_t until = LD(e->life[pass].until), from = LD(e->life[pass].from);
    return g >= from && g < until;
}
int pc_city_owns(uint32_t entry_ea, uint32_t pass) { return pc_city_owns_at(entry_ea, pass, pc_city_generation()); }
uint32_t pc_city_wants(uint32_t entry_ea, uint32_t pass, uint32_t job_ea)
{
    if (pass >= CITY_PASS_COUNT) return 0;
    const struct own* e = own_get(entry_ea);
    const uint32_t v = e ? LD(e->v) : 0u, m = v & 0xFFFFu;
    if (!(v & OWN_LIVE(pass)) || LD(R.mat[m].l[pass].state) != 0 || !__atomic_load_n(&s_live, __ATOMIC_RELAXED)) {
        if (!R.lives_ever) { CITY_WAY(CW_ASKED); CITY_WAY(!e || !v ? CW_ENTRY : !(v & OWN_LIVE(pass)) ? CW_PASS : CW_KNOWN); }
        return 0;
    }
    const uint32_t s = LD(R.mat[m].shader[pass]);
    const int ok = s < CITY_CAP_SHADER && R.shader[s].job_ea == job_ea;
    if (!R.lives_ever) {
        CITY_WAY(CW_ASKED); CITY_WAY(ok ? CW_NAMED : CW_BLOCK);
        if (!ok) { __atomic_store_n(&s_way_block[0], job_ea, __ATOMIC_RELAXED); __atomic_store_n(&s_way_block[1], s < CITY_CAP_SHADER ? R.shader[s].job_ea : 0u, __ATOMIC_RELAXED); }
    }
    return ok ? m + 1u : 0u;
}
void pc_city_set_drawing(uint32_t pass, int on)
{
    if (pass >= CITY_PASS_COUNT || __atomic_exchange_n(&s_drawing[pass], (uint8_t)(on != 0), __ATOMIC_ACQ_REL) == (uint8_t)(on != 0)) return;
    fprintf(stderr, "[city] %s: %s\n", pass ? "shadow maps" : "main picture", on ? "the city is drawn" : "the city is not drawn");
}
/* what left in frame f: no view built before that is still to be drawn, or on the GPU */
static int past(uint32_t f) { return (int32_t)(R.old - f) >= 0; }

uint32_t city_frame_now(void) { return __atomic_load_n(&R.frame, __ATOMIC_RELAXED); }
void city_urgent(void) { ST(s_urgent, 1); }
void city_inst_gone(const uint32_t* id, uint32_t n)
{
    if (LD(R.ready) <= 0) return;
    for (uint32_t i = 0; i < n; ) {                      /* in pieces: the render thread takes this lock too */
        city_lock_take(&s_lk);
        for (uint32_t end = i + 512u < n ? i + 512u : n; i < end; i++) {
            const uint32_t k = id[i], ea = k < CITY_CAP_INST ? R.inst_entry[k] : 0u;
            if (!ea) continue;
            R.gone[k] = 1; R.inst_entry[k] = 0;
            struct own* e = own_find(R.own, ea, 0);
            if (!e) continue;
            ST(e->v, 0u);
            for (int p = 0; p < CITY_PASS_COUNT; p++) { life_none(&e->life[p]); e->by[p] = 0; }     /* (an earlier registration's too) */
        }
        city_lock_give(&s_lk);
    }
}
/* the same by the entries' addresses: one whose instance was taken back a moment ago is still the city's until its life ends */
void city_entry_gone(uint32_t ea, uint32_t step, uint32_t n)
{
    if (LD(R.ready) <= 0) return;
    for (uint32_t i = 0; i < n; ) {
        city_lock_take(&s_lk);
        for (uint32_t end = i + 512u < n ? i + 512u : n; i < end; i++) {
            struct own* e = own_find(R.own, ea + step * i, 0);
            if (!e || !own_used(e)) continue;
            ST(e->v, 0u);
            for (int p = 0; p < CITY_PASS_COUNT; p++) {
                if (e->by[p]) { R.gone[e->by[p] - 1u] = 1; R.inst_entry[e->by[p] - 1u] = 0; }
                life_none(&e->life[p]); e->by[p] = 0;
            }
        }
        city_lock_give(&s_lk);
    }
}

/* ---- records -------------------------------------------------------------------------------------------------------------- */
uint32_t city_mesh_add(const struct city_mesh* m)
{
    if (!reg_init()) return PC_CITY_NONE;
    city_lock_take(&s_lk);
    uint32_t id = ids_take(&R.im);
    struct change* c = id == PC_CITY_NONE ? NULL : change_new();
    if (c) { c->kind = CH_MESH; c->id = id; c->u.m = *m; c->u.m.flags |= CITY_MESH_LIVE; }
    else if (id != PC_CITY_NONE) { R.im.free[R.im.nfree++] = id; id = PC_CITY_NONE; }
    city_lock_give(&s_lk);
    return id;
}
uint32_t city_mesh_del(uint32_t id)
{
    uint32_t t = 0;
    if (id >= CITY_CAP_MESH) return 0;
    city_lock_take(&s_lk);
    struct change* c = change_new();
    if (c) { c->kind = CH_MESH_DEL; c->id = id; t = ++R.ndel; }     /* (no memory for the change: the record stays, nothing names it) */
    city_lock_give(&s_lk);
    return t;
}
/* the ring of ids is in the order of the removals: the t-th is out of it once no frame reads the record */
int city_mesh_free(uint32_t t) { return (int32_t)(LD(R.im.head) - t) >= 0; }
uint32_t city_mesh_dels(void) { return LD(R.ndel); }
/* gone, at (may be NULL): the object left when *gone is set (nothing is added: *at stays 0), else *at = id + 1. Both under
 * the lock, so whoever sets *gone and then takes the lock once (city_added) finds every id there will ever be: a worker
 * that is not on a core for a few frames right here must not leave an entry of a freed object to the city */
uint32_t city_inst_add_of(const struct city_instance* i, uint32_t entry_ea, uint32_t material, volatile int* gone, uint32_t* at)
{
    if (!reg_init()) return PC_CITY_NONE;
    city_lock_take(&s_lk);
    if (gone && __atomic_load_n(gone, __ATOMIC_SEQ_CST)) { city_lock_give(&s_lk); return 0; }
    uint32_t id = ids_take(&R.ii);
    struct change* c = id == PC_CITY_NONE ? NULL : change_new();
    if (c) { c->kind = CH_INST; c->id = id; c->material = material; c->was = 0; c->u.i = *i; c->u.i.flags |= CITY_INST_LIVE; R.inst_entry[id] = entry_ea; }
    else if (id != PC_CITY_NONE) { R.ii.free[R.ii.nfree++] = id; id = PC_CITY_NONE; }
    if (at && id != PC_CITY_NONE) __atomic_store_n(at, id + 1u, __ATOMIC_SEQ_CST);
    city_lock_give(&s_lk);
    return id;
}
int city_inst_swap(const struct city_instance* const in[CITY_PASS_COUNT], uint32_t entry_ea, uint32_t material, volatile int* gone, uint32_t at[CITY_PASS_COUNT])
{
    uint32_t id[CITY_PASS_COUNT] = { 0 }, n = 0;
    if (!reg_init()) return 0;
    for (int p = 0; p < CITY_PASS_COUNT; p++) { if (!in[p] != !at[p]) return 0; n += in[p] != NULL; }
    if (!n) return 0;
    city_lock_take(&s_lk);
    int ok = !(gone && __atomic_load_n(gone, __ATOMIC_SEQ_CST)) && R.ii.nfree + (R.ii.cap - R.ii.high) >= n;
    if (ok && R.in.n + n > R.in.cap) { const uint32_t k = R.in.n; R.in.n = R.in.cap; ok = change_new() != NULL; R.in.n = k; }
    for (int p = 0; p < CITY_PASS_COUNT && ok; p++) if (in[p]) {
        id[p] = ids_take(&R.ii);
        struct change* c = change_new();                 /* (there is room for all of them) */
        c->kind = CH_INST; c->id = id[p]; c->material = material; c->was = at[p]; c->u.i = *in[p]; c->u.i.flags |= CITY_INST_LIVE;
        R.inst_entry[id[p]] = entry_ea;
        __atomic_store_n(&at[p], id[p] + 1u, __ATOMIC_SEQ_CST);
    }
    city_lock_give(&s_lk);
    return ok;
}
uint32_t city_inst_add(const struct city_instance* i, uint32_t entry_ea, uint32_t material) { return city_inst_add_of(i, entry_ea, material, NULL, NULL); }
void city_added(void) { if (LD(R.ready) > 0) { city_lock_take(&s_lk); city_lock_give(&s_lk); } }
int city_inst_del(uint32_t id)
{
    if (id >= CITY_CAP_INST) return 1;
    city_lock_take(&s_lk);
    const uint32_t e = R.inst_entry[id];
    struct own* o = e ? own_find(R.own, e, 0) : NULL;
    if (o) ST(o->v, 0u);                                 /* nothing to learn from it any more; its lives end with the next generation */
    struct change* c = change_new();
    R.delm[id] = 1;
    if (c) { c->kind = CH_INST_DEL; c->id = id; }
    else { R.all_lives = 1; ST(R.buckets_dirty, 1); }    /* its lives end with the next generation all the same; its record and its id stay */
    city_lock_give(&s_lk);
    return c != NULL;
}

/* ---- kinds, materials ------------------------------------------------------------------------------------------------------ */
uint32_t city_layout_id(const struct city_layout* l)
{
    if (!reg_init()) return PC_CITY_NONE;
    city_lock_take(&s_lk);
    uint32_t i;
    for (i = 0; i < R.nlayout; i++) if (!memcmp(&R.layout[i], l, sizeof *l)) break;
    if (i == R.nlayout) { if (i < CITY_CAP_LAYOUT) { R.layout[i] = *l; __atomic_store_n(&R.nlayout, i + 1u, __ATOMIC_RELEASE); } else i = PC_CITY_NONE; }
    city_lock_give(&s_lk);
    return i;
}
uint32_t city_shader_id(const struct city_shader* s)
{
    if (!reg_init()) return PC_CITY_NONE;
    city_lock_take(&s_lk);
    uint32_t i;
    for (i = 0; i < R.nshader; i++) if (!memcmp(&R.shader[i], s, sizeof *s)) break;
    if (i == R.nshader) { if (i < CITY_CAP_SHADER) { R.shader[i] = *s; __atomic_store_n(&R.nshader, i + 1u, __ATOMIC_RELEASE); } else i = PC_CITY_NONE; }
    city_lock_give(&s_lk);
    return i;
}
const struct city_layout* pc_city_layout(uint32_t i) { return i < __atomic_load_n(&R.nlayout, __ATOMIC_ACQUIRE) ? &R.layout[i] : NULL; }
const struct city_shader* pc_city_shader(uint32_t i) { return i < __atomic_load_n(&R.nshader, __ATOMIC_ACQUIRE) ? &R.shader[i] : NULL; }

static uint32_t mat_hash(const struct city_mat_desc* d)
{
    uint64_t h = d->content ^ ((uint64_t)d->shader[0] << 32 | d->shader[1]) * 0x9E3779B97F4A7C15ull;
    h ^= h >> 29; h *= 0xBF58476D1CE4E5B9ull;
    return (uint32_t)(h >> 40) & (MH_N - 1u);
}
static void rows_dirty(uint32_t lo, uint32_t n)          /* locked */
{
    if (lo < R.rlo) R.rlo = lo;
    if (lo + n > R.rhi) R.rhi = lo + n;
    if (lo + n > R.rows_high) R.rows_high = lo + n;
    if (n) for (uint32_t p = lo / ROW_PAGE; p <= (lo + n - 1u) / ROW_PAGE; p++) R.rpage[p / 64u] |= 1ull << (p % 64u);
}
/* ---- kept materials (pc_city.h, KEEPING): in the look-up, whole, without a user ---- */
static void kept_out(uint32_t id)                        /* locked: out of the list of kept ones */
{
    struct mat* m = &R.mat[id];
    if (m->older) R.mat[m->older].newer = m->newer; else R.oldest = m->newer;
    if (m->newer) R.mat[m->newer].older = m->older; else R.newest = m->older;
    m->older = m->newer = 0; m->kept = 0; R.nkept--; R.idle[id] = 0;
    g_city_stats.mats_kept = R.nkept;
}
static void mat_away(uint32_t id)                        /* locked: out of the look-up; its id and rows after its last frame (buckets) */
{
    struct mat* m = &R.mat[id];
    struct city_mat_desc d = { m->content, { m->shader[0], m->shader[1] }, { 0 }, { 0 }, { 0 }, 0 };
    for (uint32_t* q = &R.mh[mat_hash(&d)]; *q; q = &R.mat[*q].next) if (*q == id) { *q = m->next; break; }
    m->next = 0; R.inuse--;
    struct change* c = change_new();                     /* (behind its instances' removals; no memory: it stays) */
    if (c) { c->kind = CH_MAT_DEL; c->id = id; }
}
static uint32_t keep_drop(uint32_t n)                    /* locked */
{
    uint32_t k = 0;
    for (; k < n && R.oldest; k++) { const uint32_t id = R.oldest; kept_out(id); mat_away(id); g_city_stats.mats_dropped++; }
    return k;
}
uint32_t city_keep_drop(uint32_t n)
{
    if (R.ready <= 0 || !n || !LD(R.nkept)) return 0;
    city_lock_take(&s_lk);
    const uint32_t k = keep_drop(n);
    city_lock_give(&s_lk);
    return k;
}
void city_keep_limit(uint32_t max) { if (max && max < CITY_CAP_MAT) ST(R.kmax, max); }
void city_mat_keep_not(uint32_t id)
{
    if (R.ready <= 0 || !id || id >= CITY_CAP_MAT) return;
    city_lock_take(&s_lk);
    if (R.mat[id].refs) R.mat[id].keep = 0;
    city_lock_give(&s_lk);
}
const uint64_t* city_mat_units(uint32_t id, uint32_t pass) { return R.hunit && id && id < CITY_CAP_MAT && pass < CITY_PASS_COUNT && LD(R.hunit[id]) ? R.unit[id][pass] : NULL; }
uint32_t city_mat_ref(const struct city_mat_desc* d)
{
    if (!reg_init()) return PC_CITY_NONE;
    const uint32_t h = mat_hash(d);
    city_lock_take(&s_lk);
    uint32_t id = 0;
    for (uint32_t i = R.mh[h]; i; i = R.mat[i].next)
        if (R.mat[i].content == d->content && R.mat[i].shader[0] == d->shader[0] && R.mat[i].shader[1] == d->shader[1]) { id = i; break; }
    if (id) {
        struct mat* k = &R.mat[id];
        if (k->kept) { kept_out(id); if (k->l[0].state == 1 || k->l[1].state == 1) g_city_stats.mats_back++; }
        k->refs++;
        city_lock_give(&s_lk);
        return id;
    }
    uint32_t per = 0;
    for (int p = 0; p < CITY_PASS_COUNT; p++) if (d->shader[p] != PC_CITY_NONE && d->nrow[p] > per) per = d->nrow[p];
    per += CITY_ROW_CONST;
    if (R.mat_free) { id = R.mat_free; R.mat_free = R.mat[id].next; }
    else if (R.nmat < CITY_CAP_MAT) id = R.nmat++;
    const uint64_t at = id ? city_alloc_take(&R.ra, (uint64_t)per * CITY_PASS_COUNT, 1) : ~0ull;
    if (at == ~0ull) {
        if (id) { R.mat[id].next = R.mat_free; R.mat_free = id; }
        g_city_stats.refused_material++;
        city_lock_give(&s_lk);
        return PC_CITY_NONE;
    }
    struct mat* m = &R.mat[id];
    memset(m, 0, sizeof *m);
    m->content = d->content; m->refs = 1; m->first = (uint32_t)at; m->count = per;
    for (int p = 0; p < CITY_PASS_COUNT; p++) {
        m->shader[p] = d->shader[p];
        uint32_t* r = R.rows[at + p * per];
        memset(r, 0, 16u * per);
        if (d->shader[p] == PC_CITY_NONE) continue;
        r[2] = (uint32_t)at + p * per + CITY_ROW_TEX; r[3] = (uint32_t)at + p * per + CITY_ROW_CONST;
        if (d->nrow[p]) memcpy(r + 4u * CITY_ROW_CONST, d->row[p], 16u * d->nrow[p]);
    }
    rows_dirty((uint32_t)at, per * CITY_PASS_COUNT);
    R.inuse++;
    if (R.hunit) {
        m->keep = d->keep != 0;
        const uint8_t have = d->unit[0] || d->unit[1];
        for (int p = 0; have && p < CITY_PASS_COUNT; p++)
            if (d->unit[p]) memcpy(R.unit[id][p], d->unit[p], sizeof R.unit[id][p]); else memset(R.unit[id][p], 0, sizeof R.unit[id][p]);
        ST(R.hunit[id], have);
        if (R.sig) memcpy(R.sig[id], d->sig, sizeof R.sig[id]);
    }
    m->next = R.mh[h]; R.mh[h] = id;
    R.buckets_dirty = 1;
    city_lock_give(&s_lk);
    return id;
}
void city_mat_unref(uint32_t id)
{
    if (!id || id >= CITY_CAP_MAT) return;
    city_lock_take(&s_lk);
    struct mat* m = &R.mat[id];
    if (m->refs && !--m->refs) {
        if (m->keep && !m->leave && (m->l[0].state == 1 || m->l[1].state == 1)) {                      /* it stays as it is, the newest of those without a user */
            m->kept = 1; m->older = R.newest; m->newer = 0;
            if (R.newest) R.mat[R.newest].newer = id; else R.oldest = id;
            R.newest = id; R.nkept++; g_city_stats.mats_kept = R.nkept;
            if (R.inuse > R.kmax || R.ra.used > R.ra.size / 4u * 3u) (void)keep_drop(2);      /* (their rows come back in a few frames) */
        } else mat_away(id);
    }
    city_lock_give(&s_lk);
}
/* (count: it has its rows until its last frame is over; refs and dead are both 0 for the few frames its removal waits in the queue) */
const struct city_material* pc_city_material(uint32_t id) { return id && id < R.nmat && R.mat[id].count ? &R.gmat[id] : NULL; }
uint32_t city_mat_shader(uint32_t id, uint32_t pass) { return id && id < R.nmat && pass < CITY_PASS_COUNT && R.mat[id].refs ? R.mat[id].shader[pass] : PC_CITY_NONE; }
uint32_t city_mat_fs_row(uint32_t id, uint32_t pass) { return id && id < R.nmat && pass < CITY_PASS_COUNT ? R.rows[R.mat[id].first + pass * R.mat[id].count][1] : 0u; }
const struct city_learned* city_learned_get(uint32_t id, uint32_t pass) { return id && id < R.nmat && pass < CITY_PASS_COUNT ? &R.mat[id].l[pass] : NULL; }

/* what the material's programs do that a mesh record says (CITY_MESH_TWOSIDED, CITY_MESH_ALPHATEST) */
void city_mat_flags(uint32_t id, uint32_t f)
{
    if (!id || id >= CITY_CAP_MAT) return;
    city_lock_take(&s_lk);
    if ((R.mflag[id] | f) != R.mflag[id]) { R.mflag[id] |= (uint8_t)f; R.mflag_new = 1; }
    city_lock_give(&s_lk);
}
/* ---- AHEAD (pc_city.h): the kinds ---- */
static struct city_kind* kind_find(uint32_t shader, uint64_t sig, int add)               /* locked */
{
    uint32_t i = (uint32_t)((sig ^ shader * 0x9E3779B97F4A7C15ull) * 0xBF58476D1CE4E5B9ull >> 53) & (KIND_N - 1u);
    for (; R.kind[i].sig; i = (i + 1u) & (KIND_N - 1u)) if (R.kind[i].sig == sig && R.kind[i].shader == shader) return &R.kind[i];
    if (!add || R.nkind >= KIND_N * 3u / 4u) return NULL;
    R.nkind++; g_city_stats.kinds++;
    R.kind[i].sig = sig; R.kind[i].shader = shader;
    return &R.kind[i];
}
static void ahead_again(void) { __atomic_add_fetch(&R.aserial, 1u, __ATOMIC_ACQ_REL); }
uint32_t city_ahead_serial(void) { return LD(R.aserial); }
int city_ahead_ask(uint32_t id, uint32_t pass, struct city_kind* k)
{
    if (R.ready <= 0 || !R.kind || !id || id >= CITY_CAP_MAT || pass >= CITY_PASS_COUNT) return 0;
    int r = 0;
    city_lock_take(&s_lk);
    const struct mat* m = &R.mat[id];
    if (m->refs && m->keep && m->shader[pass] != PC_CITY_NONE && R.sig[id][pass]) {
        struct city_kind* q = kind_find(m->shader[pass], R.sig[id][pass], 0);
        if (!q) r = m->l[pass].state == 0;
        else if (q->state == 2) r = 0;
        else if (q->fresh && q->key == m->content) r = 2;
        else if (m->l[pass].state) r = 0;
        else r = q->state == 1 ? 3 : 1;
        if (r > 1) { *k = *q; k->key = m->content; }
    }
    city_lock_give(&s_lk);
    return r;
}
void city_ahead_checked(const struct city_kind* k, int ok)
{
    city_lock_take(&s_lk);
    struct city_kind* q = kind_find(k->shader, k->sig, 0);
    if (q && q->fresh && q->key == k->key && q->state != 2) {
        q->fresh = 0;
        if (!ok) { q->state = 2; g_city_stats.kinds_off++; }
        else if (!q->state) { q->state = 1; ahead_again(); }
    }
    city_lock_give(&s_lk);
}
/* a material was learned from a draw: its kind is known now, or its pipeline is another one now (a setting) */
static void kind_note(uint32_t id, uint32_t pass, uint32_t pipeline, const void* rows, uint32_t nrow)       /* locked */
{
    const struct mat* m = &R.mat[id];
    if (!R.kind || !m->keep || !R.sig[id][pass] || nrow > 64u) return;
    struct city_kind* q = kind_find(m->shader[pass], R.sig[id][pass], 1);
    if (!q || q->state == 2) return;
    if (q->pipeline != pipeline || q->nrow != nrow) q->state = 0;
    q->pass = (uint8_t)pass; q->pipeline = pipeline; q->nrow = nrow; q->key = m->content; q->fresh = 1;
    memcpy(q->row, rows, 16u * nrow);
    if (!q->state) ahead_again();                        /* (one that is good already is checked against this draw at the next occasion) */
}
static void learned(uint32_t id, uint32_t pass, const uint64_t* key, uint32_t pipeline, const uint32_t tex[PC_CITY_MAT_TEX], const void* rows, uint32_t nrow)
{
    if (R.ready <= 0 || !id || id >= CITY_CAP_MAT || pass >= CITY_PASS_COUNT) return;
    city_lock_take(&s_lk);
    struct mat* m = &R.mat[id];
    if (m->refs && m->shader[pass] != PC_CITY_NONE && m->l[pass].state == 0 && (!key || m->content == *key)) {
        if (pipeline == PC_CITY_NONE || nrow > CITY_FS_ROWS) { __atomic_store_n(&m->l[pass].state, 2, __ATOMIC_RELEASE); g_city_stats.refused_material++; }
        else {
            const uint32_t at = m->first + pass * m->count;
            uint32_t fs = 0;
            if (nrow) {                                  /* the fragment constants: each material its own rows */
                const uint64_t f = city_alloc_take(&R.ra, nrow, R.bindless ? 1u : 16u);     /* (a uniform buffer's offset: up to 256 bytes) */
                if (f == ~0ull) { __atomic_store_n(&m->l[pass].state, 2, __ATOMIC_RELEASE); g_city_stats.refused_material++; city_lock_give(&s_lk); return; }
                memcpy(R.rows[f], rows, 16u * nrow); rows_dirty((uint32_t)f, nrow); fs = (uint32_t)f;
            }
            R.rows[at][0] = nrow; R.rows[at][1] = fs;    /* (word 0 is no shader's: the count, for the free) */
            memcpy(R.rows[at + CITY_ROW_TEX], tex, 4u * PC_CITY_MAT_TEX); rows_dirty(at, CITY_ROW_CONST);
            memcpy(m->l[pass].tex, tex, sizeof m->l[pass].tex); m->l[pass].pipeline = pipeline;
            __atomic_store_n(&m->l[pass].state, 1, __ATOMIC_RELEASE);
            R.buckets_dirty = 1;
            if (key) g_city_stats.mats_ahead++; else { g_city_stats.mats_new++; kind_note(id, pass, pipeline, rows, nrow); }
        }
    }
    city_lock_give(&s_lk);
}
void pc_city_learned(uint32_t id, uint32_t pass, uint32_t pipeline, const uint32_t tex[PC_CITY_MAT_TEX], const void* rows, uint32_t nrow) { learned(id, pass, NULL, pipeline, tex, rows, nrow); }
void pc_city_learned_ahead(uint32_t id, uint32_t pass, uint64_t key, uint32_t pipeline, const uint32_t tex[PC_CITY_MAT_TEX], const void* rows, uint32_t nrow) { learned(id, pass, &key, pipeline, tex, rows, nrow); }
static void rows_retire(uint64_t at, uint32_t n)         /* locked */
{
    if (!n) return;
    if (R.nrdead == R.caprdead) {
        const uint32_t nc = R.caprdead ? 2u * R.caprdead : 256u;
        void* q = realloc(R.rdead, nc * sizeof *R.rdead);
        if (!q) return;
        R.rdead = q; R.caprdead = nc;
    }
    R.rdead[R.nrdead].at = at; R.rdead[R.nrdead].n = n; R.rdead[R.nrdead++].frame = R.frame;
}
/* what was learned of a material is gone when its last instance has left: 1 = nothing of it is drawn any more */
static void forget(uint32_t id)                          /* locked, render thread */
{
    struct mat* m = &R.mat[id];
    uint32_t had = 0;
    for (int p = 0; p < CITY_PASS_COUNT; p++) if (m->l[p].state == 1) {
        uint32_t* r = R.rows[m->first + p * m->count];
        rows_retire(r[1], r[0]);
        r[0] = r[1] = 0; had |= 1u << p;
        ST(m->l[p].state, (uint8_t)0);
    }
    R.rdy[id] = 0; m->leave = 0;
    if (had && m->refs && R.kind) ahead_again();         /* (its textures went, or a setting changed: learned again) */
    if (had && R.forgotten) R.forgotten(id, had);
}
/* (its materials were never ready in that pass: no draw list names them there) */
void city_pipeline_failed(uint32_t pipeline)
{
    if (R.ready <= 0) return;
    city_lock_take(&s_lk);
    for (uint32_t id = 1; id < R.nmat; id++) for (uint32_t p = 0; p < CITY_PASS_COUNT; p++) {
        struct mat* m = &R.mat[id];
        if (m->l[p].state != 1 || m->l[p].pipeline != pipeline || (R.rdy[id] >> p & 1u)) continue;
        uint32_t* r = R.rows[m->first + p * m->count];
        rows_retire(r[1], r[0]); r[0] = r[1] = 0;
        ST(m->l[p].state, (uint8_t)2); g_city_stats.refused_material++;
        if (R.forgotten) R.forgotten(id, 1u << p);
    }
    R.buckets_dirty = 1;
    city_lock_give(&s_lk);
}
void pc_city_unlearn(uint32_t id)
{
    if (R.ready <= 0 || !id || id >= CITY_CAP_MAT) return;
    city_lock_take(&s_lk);
    struct mat* m = &R.mat[id];
    if (m->kept) { kept_out(id); mat_away(id); g_city_stats.mats_dropped++; }    /* nobody draws it: gone */
    else if (m->refs && !m->leave && (m->l[0].state == 1 || m->l[1].state == 1)) { m->leave = 1; R.buckets_dirty = 1; g_city_stats.unlearned++; city_urgent(); }
    city_lock_give(&s_lk);
}
void city_rows_take(struct city_rows* o)
{
    memset(o, 0, sizeof *o);
    if (R.ready <= 0) return;
    city_lock_take(&s_lk);
    static uint32_t run[CITY_CAP_ROWS / ROW_PAGE / 2u + 1u][2];
    o->row = (const uint32_t (*)[4])R.rows; o->n = R.rows_high; o->dirty_lo = R.rlo < R.rhi ? R.rlo : 0u; o->dirty_hi = R.rlo < R.rhi ? R.rhi : 0u;
    o->run = (const uint32_t (*)[2])run;
    if (!pc_city_keep()) { run[0][0] = o->dirty_lo; run[0][1] = o->dirty_hi; o->nrun = o->dirty_hi > o->dirty_lo; }
    else for (uint32_t w = o->dirty_lo / ROW_PAGE / 64u; o->dirty_hi > o->dirty_lo && w <= (o->dirty_hi - 1u) / ROW_PAGE / 64u; w++)
        for (uint64_t b = R.rpage[w]; b; b &= b - 1u) {  /* pages next to each other, or with one or two clean ones between: one run */
            const uint32_t p = 64u * w + (uint32_t)__builtin_ctzll(b);
            uint32_t lo = p * ROW_PAGE, hi = lo + ROW_PAGE;
            if (lo < o->dirty_lo) lo = o->dirty_lo;
            if (hi > o->dirty_hi) hi = o->dirty_hi;
            if (o->nrun && lo <= run[o->nrun - 1u][1] + 2u * ROW_PAGE) run[o->nrun - 1u][1] = hi;
            else { run[o->nrun][0] = lo; run[o->nrun++][1] = hi; }
        }
    memset(R.rpage, 0, sizeof R.rpage);
    R.rlo = ~0u; R.rhi = 0;
    city_lock_give(&s_lk);
}

int city_rows_dirty(void) { return R.ready > 0 && LD(R.rlo) < LD(R.rhi); }

/* ---- the frame -------------------------------------------------------------------------------------------------------------- */
static void mark_mesh(uint32_t id) { if (!R.chmf[id]) { R.chmf[id] = 1; R.chm[R.nchm++] = id; } }
static void mark_list(uint32_t id) { if (R.lch && !R.lchf[id]) { R.lchf[id] = 1; R.lch[R.nlch++] = id; } }
static void mark_inst(uint32_t id) { if (!R.chif[id]) { R.chif[id] = 1; R.chi[R.nchi++] = id; } mark_list(id); }
static void mark_mat(uint32_t id)  { if (!R.chgf[id]) { R.chgf[id] = 1; R.chg[R.nchg++] = id; } }
/* the ids in their order (so that neighbours go up in one piece): read off the marks when there are many */
static void in_order(uint32_t* id, uint32_t n, const uint8_t* mark, uint32_t high)
{
    uint32_t up = 1;
    while (up < n && id[up - 1u] < id[up]) up++;
    if (up >= n) return;
    if (n < 24u) { for (uint32_t i = 1; i < n; i++) { const uint32_t v = id[i]; uint32_t k = i; for (; k && id[k - 1u] > v; k--) id[k] = id[k - 1u]; id[k] = v; } return; }
    uint32_t k = 0;
    for (uint32_t i = 0; i < high && k < n; i += 8u) {
        uint64_t w; memcpy(&w, mark + i, 8);             /* (the arrays are a multiple of 8 long) */
        for (; w; w &= w - 1u) id[k++] = i + (uint32_t)__builtin_ctzll(w) / 8u;
    }
}
void city_changed_get(struct city_changed* o)
{
    if (pc_city_keep() && R.ready > 0) {
        in_order(R.chm, R.nchm, R.chmf, R.im.cap); in_order(R.chi, R.nchi, R.chif, R.ii.cap); in_order(R.chg, R.nchg, R.chgf, CITY_CAP_MAT);
    }
    o->mesh = R.chm; o->nmesh = R.nchm; o->inst = R.chi; o->ninst = R.nchi; o->mat = R.chg; o->nmat = R.nchg;
}
void city_changed_clear(void)
{
    for (uint32_t i = 0; i < R.nchm; i++) R.chmf[R.chm[i]] = 0;
    for (uint32_t i = 0; i < R.nchi; i++) R.chif[R.chi[i]] = 0;
    for (uint32_t i = 0; i < R.nchg; i++) R.chgf[R.chg[i]] = 0;
    R.nchm = R.nchi = R.nchg = 0;
}
static void inst_count(uint32_t id, int d)
{
    const uint32_t f = R.inst[id].flags, m = R.inst_mat[id];
    if (!(f & CITY_INST_LIVE) || !m) return;
    for (int p = 0; p < CITY_PASS_COUNT; p++) if (f >> (CITY_INST_PASS_SHIFT + p) & 1u) R.live[m][p] += (uint32_t)d;
}
static void cand(uint32_t id)
{
    if (R.ncand == R.capcand) {
        const uint32_t nc = R.capcand ? 2u * R.capcand : 1024u;
        uint32_t* q = (uint32_t*)realloc(R.cand, 4u * nc);
        if (!q) { R.all_lives = 1; return; }
        R.cand = q; R.capcand = nc;
    }
    R.cand[R.ncand++] = id;
}
static void life_late(uint32_t id)                       /* its life cannot be opened yet: looked at again in a few frames */
{
    R.pend_lives = 1;
    if (!R.mchg) return;                                 /* (every instance is, then) */
    if (R.nlate == R.caplate) {
        const uint32_t nc = R.caplate ? 2u * R.caplate : 1024u;
        uint32_t* q = (uint32_t*)realloc(R.late, 4u * nc);
        if (!q) { R.all_lives = 1; return; }
        R.late = q; R.caplate = nc;
    }
    R.late[R.nlate++] = id;
}
static void leave_add(uint32_t kind, uint32_t id)
{
    if (R.lvh > 1024u && R.lvh * 2u > R.nlv) { memmove(R.lv, R.lv + R.lvh, (R.nlv - R.lvh) * sizeof *R.lv); R.nlv -= R.lvh; R.lvh = 0; }
    if (R.nlv == R.caplv) {
        const uint32_t nc = R.caplv ? 2u * R.caplv : 1024u;
        struct leave* q = (struct leave*)realloc(R.lv, nc * sizeof *q);
        if (!q) return;                                  /* (the record stays, with its lives over) */
        R.lv = q; R.caplv = nc;
    }
    R.lv[R.nlv++] = (struct leave){ kind, id };
}
static void close_life(uint32_t i, uint32_t p, uint32_t gen)             /* locked */
{
    life_close(&R.life[i][p], gen);
    R.wframe[i] = R.frame; R.nopen[p]--; R.lives = 1; mark_inst(i);
    struct own* e = R.inst_entry[i] ? own_find(R.own, R.inst_entry[i], 0) : NULL;
    if (e && e->by[p] == i + 1u) life_close(&e->life[p], gen);
}
/* an instance's lives as they should be from this generation on */
static void inst_lives(uint32_t i, uint32_t gen)         /* locked */
{
    const uint32_t f = R.inst[i].flags, on = R.delm[i] || R.gone[i] || !(f & CITY_INST_LIVE) ? 0u : R.on[R.inst_mat[i]];
    for (uint32_t p = 0; p < CITY_PASS_COUNT; p++) {
        struct city_life* l = &R.life[i][p];
        const int open = l->until == ~0u, want = (f >> (CITY_INST_PASS_SHIFT + p) & 1u) && (on >> p & 1u);
        if (open == want) continue;
        if (open) { close_life(i, p, gen); continue; }
        struct own* e = R.inst_entry[i] ? own_find(R.own, R.inst_entry[i], 0) : NULL;
        if (!e) continue;                                /* nobody would leave it out */
        /* the entry's life before this one (its own, or another instance's that stood for it) is still asked for */
        if (R.opened >= OPEN_BUDGET || (e->by[p] && e->by[p] != i + 1u) || (l->until && !past(R.wframe[i]))) { life_late(i); continue; }
        e->by[p] = i + 1u;
        life_open(&e->life[p], gen); life_open(l, gen);
        R.opened++; R.nopen[p]++; R.lives = 1; mark_inst(i);
    }
}
/* one instance for another: the entry's life goes on, the old one's record ends where the new one's begins */
static void swaps(uint32_t gen)                          /* locked */
{
    for (uint32_t k = 0; k < R.nswap; k++) {
        const uint32_t o = R.swap[k][0], i = R.swap[k][1];
        if (R.delm[i]) {                                 /* changed again in the same batch: the last one takes over from the first */
            uint32_t j = k + 1u;
            while (j < R.nswap && R.swap[j][0] != i) j++;
            if (j < R.nswap) { R.swap[j][0] = o; continue; }
        }
        struct own* e = R.inst_entry[i] ? own_find(R.own, R.inst_entry[i], 0) : NULL;
        const uint32_t f = R.inst[i].flags, on = R.delm[i] || R.gone[i] || !e || !(f & CITY_INST_LIVE) ? 0u : R.on[R.inst_mat[i]];
        for (uint32_t p = 0; p < CITY_PASS_COUNT; p++) {
            if (R.life[o][p].until != ~0u) continue;
            if ((on >> p & 1u) && (f >> (CITY_INST_PASS_SHIFT + p) & 1u) && e->by[p] == o + 1u && !R.life[i][p].until) {
                e->by[p] = i + 1u;                       /* (so the old one's end is not the entry's) */
                life_open(&R.life[i][p], gen); R.nopen[p]++; mark_inst(i);
            }
            close_life(o, p, gen);
        }
        cand(i);                                         /* (what could not go on is opened when it can) */
    }
    R.nswap = 0;
}
static void lives(uint32_t gen)                          /* locked */
{
    const int all = R.all_lives;
    R.all_lives = R.pend_lives = 0; R.opened = 0;
    if (R.nswap) swaps(gen);
    if (R.mchg) {                                        /* only those of materials that changed, the new ones and the late ones */
        uint32_t* const q = R.late; const uint32_t n = R.nlate, cap = R.caplate;
        R.late = R.late2; R.caplate = R.caplate2; R.nlate = 0; R.late2 = q; R.caplate2 = cap;      /* (this round's late ones into the other list) */
        if (all) for (uint32_t i = 0; i < R.ii.high; i++) { if (R.inst[i].flags & CITY_INST_LIVE) inst_lives(i, gen); }
        else {
            if (R.mat_lives) for (uint32_t i = 0; i < R.ii.high; i++) if (R.mchg[R.inst_mat[i]] && (R.inst[i].flags & CITY_INST_LIVE)) inst_lives(i, gen);
            for (uint32_t k = 0; k < n; k++) if (R.inst[q[k]].flags & CITY_INST_LIVE) inst_lives(q[k], gen);
            for (uint32_t k = 0; k < R.ncand; k++) inst_lives(R.cand[k], gen);
        }
        if (R.mat_lives) memset(R.mchg, 0, CITY_CAP_MAT);
        R.mat_lives = 0; R.ncand = 0;
        g_city_stats.owned[0] = R.nopen[0]; g_city_stats.owned[1] = R.nopen[1];
        return;
    }
    if (all) for (uint32_t i = 0; i < R.ii.high; i++) { if (R.inst[i].flags & CITY_INST_LIVE) inst_lives(i, gen); }
    else for (uint32_t k = 0; k < R.ncand; k++) inst_lives(R.cand[k], gen);
    R.ncand = 0;
    if (R.pend_lives) R.all_lives = 1;                   /* (looked at again in a few frames) */
    g_city_stats.owned[0] = R.nopen[0]; g_city_stats.owned[1] = R.nopen[1];
}
/* 1 = the oldest thing that left is no longer drawn by anyone */
static int left(void)
{
    if (R.lvh == R.nlv) return 0;
    const struct leave* q = &R.lv[R.lvh];
    if (q->kind == CH_INST_DEL)
        for (uint32_t p = 0; p < CITY_PASS_COUNT; p++) { const struct city_life* l = &R.life[q->id][p]; if (l->until && (l->until == ~0u || !past(R.wframe[q->id]))) return 0; }
    return 1;
}
static void retire(void)                                 /* locked */
{
    for (; left(); R.lvh++) {
        const uint32_t id = R.lv[R.lvh].id;
        if (R.lv[R.lvh].kind == CH_MESH_DEL) { R.mesh[id].flags = 0; R.view.live_meshes--; mark_mesh(id); ids_retire(&R.im, id, R.frame); continue; }
        struct own* e = R.inst_entry[id] ? own_find(R.own, R.inst_entry[id], 0) : NULL;
        for (int p = 0; p < CITY_PASS_COUNT; p++) {
            if (e && e->by[p] == id + 1u) { life_none(&e->life[p]); e->by[p] = 0; }
            life_none(&R.life[id][p]);
        }
        inst_count(id, -1); R.inst[id].flags = 0; R.inst_entry[id] = 0; R.inst_mat[id] = 0; R.delm[id] = R.gone[id] = 0;
        R.view.live_instances--; mark_inst(id); ids_retire(&R.ii, id, R.frame);
    }
    if (R.lvh == R.nlv) R.lvh = R.nlv = 0;
}
/* the changes handed in since the last take, in their order */
static void apply(uint32_t gen)                          /* locked */
{
    struct changes t = R.out; R.out = R.in; R.in = t; R.in.n = 0;
    for (uint32_t k = 0; k < R.out.n; k++) {
        const struct change* c = &R.out.c[k];
        switch (c->kind) {
        case CH_MESH: R.mesh[c->id] = c->u.m; R.mesh[c->id].flags |= R.mflag[c->u.m.material & (CITY_CAP_MAT - 1u)]; R.view.live_meshes++; mark_mesh(c->id); break;
        case CH_MESH_DEL: leave_add(CH_MESH_DEL, c->id); break;
        case CH_INST: {
            R.inst[c->id] = c->u.i; R.inst_mat[c->id] = c->material;
            inst_count(c->id, 1); R.view.live_instances++; mark_inst(c->id);
            uint32_t bits = 0;
            for (int p = 0; p < CITY_PASS_COUNT; p++) if (c->u.i.flags >> (CITY_INST_PASS_SHIFT + p) & 1u) bits |= OWN_LIVE(p);
            if (R.inst_entry[c->id] && !R.delm[c->id]) {        /* (not: taken back already) */
                struct own* e = own_make(R.inst_entry[c->id]);
                if (e) ST(e->v, (e->v & 0xFFFF0000u) | bits | c->material);
                if (!c->was) cand(c->id);
            }
            if (c->was) {
                const uint32_t o = c->was - 1u;
                R.delm[o] = 1;
                if (!GROW2(R.swap, R.nswap, R.capswap, 256)) {      /* (no memory: one goes, the other comes) */
                    for (uint32_t p = 0; p < CITY_PASS_COUNT; p++) if (R.life[o][p].until == ~0u) close_life(o, p, gen);
                    cand(c->id);
                } else { R.swap[R.nswap][0] = o; R.swap[R.nswap++][1] = c->id; }
                leave_add(CH_INST_DEL, o);
            }
            break; }
        case CH_INST_DEL:
            for (uint32_t p = 0; p < CITY_PASS_COUNT; p++) if (R.life[c->id][p].until == ~0u) close_life(c->id, p, gen);
            leave_add(CH_INST_DEL, c->id);
            break;
        case CH_MAT_DEL: R.mat[c->id].dead = R.frame | 1u; R.buckets_dirty = 1; break;
        }
    }
    R.view.mesh_count = R.im.high; R.view.instance_count = R.ii.high;
}
static uint32_t bucket_hash(uint32_t pipe, uint32_t shader, uint32_t set) { return (pipe * 0x9E3779B1u ^ shader * 0x85EBCA6Bu ^ set * 0xC2B2AE35u) >> 15; }
static int bucket_room(uint32_t p, uint32_t n)
{
    if (n <= R.capb[p]) return 1;
    const uint32_t nc = n + n / 2u + 64u;
    struct city_bucket* b = (struct city_bucket*)realloc(R.bucket[p], nc * sizeof *b); if (b) R.bucket[p] = b;
    uint32_t* s = (uint32_t*)realloc(R.bshader[p], 4u * nc); if (s) R.bshader[p] = s;
    uint32_t* m = (uint32_t*)realloc(R.bmat[p], 4u * nc); if (m) R.bmat[p] = m;
    uint32_t* f = (uint32_t*)realloc(R.bempty[p], 4u * nc); if (f) R.bempty[p] = f;
    if (!b || !s || !m || !f) return 0;
    R.capb[p] = nc;
    return 1;
}
/* which materials can be drawn, and their buckets: only after something changed. A bucket's number keeps its pipeline, kind
 * and texture set for as long as an older draw list may name it; an empty one stays in its place (max_draws 0). */
static int buckets(void)                                 /* locked */
{
    int waiting = 0;
    const uint32_t nmat = R.nmat;
    const uint8_t* const idle = R.idle;                  /* (kept ones: whole, nobody's, passed over) */
    for (uint32_t i = 1; i < nmat; i++) {                /* the GPU's copy; ids whose last frame is over come back */
        if (idle && idle[i]) continue;
        struct mat* m = &R.mat[i];
        if (m->dead && (R.live[i][0] | R.live[i][1])) m->dead = R.frame | 1u;           /* (its last instances still leave) */
        if (m->dead && (int32_t)(R.old - m->dead) >= (int32_t)CITY_RETIRE) {
            if (R.forgotten) R.forgotten(i, (1u << CITY_PASS_COUNT) - 1u);     /* (also what never was learned: its place is another's from here on) */
            for (int p = 0; p < CITY_PASS_COUNT; p++) if (m->l[p].state == 1) { const uint32_t* r = R.rows[m->first + p * m->count]; if (r[0]) city_alloc_free(&R.ra, r[1], r[0]); }
            city_alloc_free(&R.ra, m->first, (uint64_t)m->count * CITY_PASS_COUNT);
            memset(m, 0, sizeof *m); R.mflag[i] = 0; R.rdy[i] = R.on[i] = 0; m->next = R.mat_free; R.mat_free = i;
            continue;
        }
        if (m->dead) { waiting = 1; continue; }
        if (!m->refs && !m->kept) continue;
        if (m->leave == 1u) { m->leave = 2; m->lframe = R.frame; waiting = 1; }
        else if (m->leave == 2u) { if (past(m->lframe)) forget(i); else waiting = 1; }
        struct city_material* g = &R.gmat[i];
        if (idle) {
            struct city_material t;
            memcpy(t.tex, m->l[0].tex, sizeof t.tex); t.const_first = m->first; t.const_count = m->count; t.shader = m->shader[0]; t.flags = 1;
            if (memcmp(g, &t, sizeof t)) { *g = t; mark_mat(i); }
            continue;
        }
        g->const_first = m->first; g->const_count = m->count; g->shader = m->shader[0]; g->flags = 1;
        memcpy(g->tex, m->l[0].tex, sizeof g->tex);
    }
    for (uint32_t p = 0; p < CITY_PASS_COUNT; p++) {
        uint32_t nb = R.view.bucket_count[p], at = 0, spare = 0;
        /* a material's bucket: its kind and pipeline (and, without bindless textures, itself) */
        enum { BH = 32768 };         /* (without bindless textures: a bucket per material) */
        static uint32_t bh[BH];
        memset(bh, 0, sizeof bh);
        while (nb && R.bmat[p][nb - 1u] == PC_CITY_NONE) nb--;
        for (uint32_t b = 0; b < nb; b++) {
            struct city_bucket* q = &R.bucket[p][b];
            if (q->max_draws) R.bempty[p][b] = R.frame;
            else if (R.bmat[p][b] != PC_CITY_NONE) { if ((int32_t)(R.old - R.bempty[p][b]) >= (int32_t)CITY_RETIRE) R.bmat[p][b] = R.bshader[p][b] = q->pipeline = PC_CITY_NONE; }
            q->max_draws = 0;
            if (R.bmat[p][b] == PC_CITY_NONE) continue;
            for (uint32_t k = 0, h = bucket_hash(q->pipeline, R.bshader[p][b], q->texture_set); k < BH; k++, h++) if (!bh[h & (BH - 1)]) { bh[h & (BH - 1)] = b + 1u; break; }
        }
        for (uint32_t i = 1; i < nmat; i++) {
            if (idle && idle[i]) continue;
            struct mat* m = &R.mat[i];
            const uint32_t was = R.bucket_of[p][i];
            R.bucket_of[p][i] = PC_CITY_NONE;
            uint8_t on = R.on[i] & (uint8_t)~(1u << p);
            if (m->count && m->shader[p] != PC_CITY_NONE && m->l[p].state == 1) {
                if (!(R.rdy[i] >> p & 1u) && (!R.pipe_ready || R.pipe_ready(m->l[p].pipeline, m->shader[p]))) R.rdy[i] |= (uint8_t)(1u << p);
                uint32_t b = PC_CITY_NONE;
                if (!(R.rdy[i] >> p & 1u)) waiting = 1;
                else if (R.live[i][p]) {
                    const uint32_t ts = R.bindless ? 0u : i;
                    uint32_t h = bucket_hash(m->l[p].pipeline, m->shader[p], ts);
                    for (uint32_t k = 0; k < BH && bh[h & (BH - 1)]; k++, h++) {
                        const uint32_t c = bh[h & (BH - 1)] - 1u;
                        if (R.bucket[p][c].pipeline == m->l[p].pipeline && R.bshader[p][c] == m->shader[p] && R.bucket[p][c].texture_set == ts) { b = c; break; }
                    }
                    if (b == PC_CITY_NONE) {
                        while (spare < nb && R.bmat[p][spare] != PC_CITY_NONE) spare++;
                        if (spare < nb || bucket_room(p, nb + 1u)) {
                            b = spare < nb ? spare : nb++;
                            R.bucket[p][b] = (struct city_bucket){ m->l[p].pipeline, ts, 0, 0 };
                            R.bshader[p][b] = m->shader[p]; R.bmat[p][b] = i;
                            if (!bh[h & (BH - 1)]) bh[h & (BH - 1)] = b + 1u;
                        }
                    }
                    if (b != PC_CITY_NONE) { R.bucket[p][b].max_draws += R.live[i][p]; R.bucket_of[p][i] = b; }
                }
                if ((R.rdy[i] >> p & 1u) && (b != PC_CITY_NONE || !R.live[i][p]) && (m->refs || m->kept) && !m->leave) on |= (uint8_t)(1u << p);
            }
            if (R.lmat && R.bucket_of[p][i] != was) R.lmat[i] = 1, R.lmats = 1;
            if (on != R.on[i]) { R.on[i] = on; if (R.mchg) R.mchg[i] = 1, R.mat_lives = 1; else R.all_lives = 1; }
            if (m->kept && p == CITY_PASS_COUNT - 1u && !(R.live[i][0] | R.live[i][1]) && !m->leave && (m->l[0].state != 1 || (R.rdy[i] & 1u)) && (m->l[1].state != 1 || (R.rdy[i] & 2u))) R.idle[i] = 1;
        }
        for (uint32_t b = 0; b < nb; b++) { R.bucket[p][b].first_draw = at; at += R.bucket[p][b].max_draws; waiting |= !R.bucket[p][b].max_draws && R.bmat[p][b] != PC_CITY_NONE; }
        R.view.bucket_count[p] = nb; R.view.draw_capacity[p] = at;
        R.view.buckets[p] = R.bucket[p]; R.view.bucket_of[p] = R.bucket_of[p];
    }
    if (R.mflag_new) {                                   /* (while materials are being learned only) */
        R.mflag_new = 0;
        for (uint32_t i = 0; i < R.im.high; i++) {
            struct city_mesh* q = &R.mesh[i]; const uint32_t f = R.mflag[q->material & (CITY_CAP_MAT - 1u)];
            if ((q->flags & CITY_MESH_LIVE) && (q->flags | f) != q->flags) { q->flags |= f; mark_mesh(i); if (R.lmat) R.lmat[q->material & (CITY_CAP_MAT - 1u)] = 1, R.lmats = 1; }
        }
    }
    uint32_t w = 0;
    for (uint32_t k = 0; k < R.nrdead; k++) {
        if ((int32_t)(R.old - R.rdead[k].frame) >= (int32_t)CITY_RETIRE) city_alloc_free(&R.ra, R.rdead[k].at, R.rdead[k].n);
        else R.rdead[w++] = R.rdead[k];
    }
    R.nrdead = w; if (w) waiting = 1;
    R.view.material_count = nmat;
    return waiting;
}
void pc_city_frame(uint32_t frame)
{
    __atomic_store_n(&R.frame, frame, __ATOMIC_RELAXED);      /* (the source side waits by it before anything is registered) */
    if (frame && frame % 6000u == 0 && pc_city_on() && !R.view.live_instances) city_src_say();     /* (before the first one there is no registry) */
    if (!pc_city_on() || __atomic_load_n(&R.ready, __ATOMIC_ACQUIRE) <= 0) return;
    /* changes in batches while a cell streams in: each batch makes the culling rebuild its list. The lock is asked for once,
     * and not waited for: whoever has it (a cell leaves, the worker hands in an entry) is done by the next frame */
    const uint32_t n = __atomic_load_n(&R.in.n, __ATOMIC_RELAXED);
    const int urgent = __atomic_exchange_n(&s_urgent, 0, __ATOMIC_ACQ_REL);
    int odead = 0;
    for (int k = 0; k < 8; k++) odead |= R.odead[k].t && frame - R.odead[k].frame > 3000u;       /* (a reader holds it for one lookup: ten seconds at 300 fps) */
    if (n) R.held++;
    uint32_t gen = R.view.generation + 1u; if (!gen) gen = 1;
    int changed = 0;
    for (uint32_t k = 0; k < R.nlch; k++) R.lchf[R.lch[k]] = 0;
    R.nlch = 0;
    R.old = R.settled ? R.settled() : frame - CITY_FLIGHT;
    const int slow = (frame & 3u) == 0, take = n && (R.held >= 4u || n > 8192u || urgent), ids = R.im.head != R.im.tail || R.ii.head != R.ii.tail;
    const int mats = (R.pend_lives && slow) || (LD(R.buckets_dirty) && (urgent || slow)) || (R.pend_ready && (frame & 7u) == 0);
    if (take || (slow && left()) || ids || odead || mats) {
        if (!city_lock_try(&s_lk)) { g_city_stats.frames_late++; if (urgent) city_urgent(); }
        else {
            if (take) { apply(gen); R.held = 0; changed = 1; }
            if (left() && (changed || slow)) { retire(); changed = 1; }
            if (ids) { ids_frame(&R.im, R.old); ids_frame(&R.ii, R.old); }
            for (int k = 0; odead && k < 8; k++) if (R.odead[k].t && frame - R.odead[k].frame > 3000u) { free(R.odead[k].t); R.odead[k].t = NULL; }
            if (changed || mats) {
                __atomic_store_n(&R.buckets_dirty, 0, __ATOMIC_RELEASE);
                R.pend_ready = (uint32_t)buckets();
                if (R.all_lives || R.ncand || R.mat_lives || R.nlate || R.nswap) lives(gen);
                changed = 1;
            }
            city_lock_give(&s_lk);
        }
    }
    if (changed) {
        R.view.meshes = R.mesh; R.view.instances = R.inst; R.view.materials = R.gmat;
        R.view.life = (const struct city_life (*)[CITY_PASS_COUNT])R.life;
        if (R.lmats) {                                   /* (a material's bucket or kind changed: all it has) */
            for (uint32_t i = 0; i < R.ii.high; i++) if (R.lmat[R.inst_mat[i]]) mark_list(i);
            memset(R.lmat, 0, CITY_CAP_MAT); R.lmats = 0;
        }
        R.view.moved = R.lch; R.view.nmoved = R.nlch; R.view.moved_from = R.view.generation;
        R.view.generation = gen;
        if (R.lives) R.lives_ever = 1;
        if (R.lives || !s_gen) ST(s_gen, gen);           /* (nothing began or ended: the walk need not ask again) */
        R.lives = 0;
    }
    if (frame && frame % 6000u == 0 && R.view.live_instances && !R.lives_ever) {
        uint32_t w[CW_COUNT];
        for (int k = 0; k < CW_COUNT; k++) w[k] = __atomic_load_n(&g_city_way[k], __ATOMIC_RELAXED);
        fprintf(stderr, "[city] nothing is drawn by the city yet. The scene job asked for %u draws: entry not registered %u, not in this pass %u, material known %u, another pass block %u (last %08X, the class's %08X), named %u | "
                "the renderer got %u: known %u, no mark in this pass yet %u, other targets %u, no pipeline %u, not ready %u\n", w[CW_ASKED], w[CW_ENTRY], w[CW_PASS], w[CW_KNOWN], w[CW_BLOCK],
                s_way_block[0], s_way_block[1], w[CW_NAMED], w[CW_ARRIVED], w[CW_L_KNOWN], w[CW_L_NOMARK], w[CW_L_TARGETS], w[CW_L_PIPE], w[CW_L_WAIT]);
    }
    if (frame && frame % 600u == 0 && R.view.live_instances) {
        struct pc_city_stats s; pc_city_stats_get(&s);
        fprintf(stderr, "[city] %u meshes, %u instances, %u materials, %u buckets (%s) | drawable: main %u, shadow %u | "
                "geometry %.1f + %.1f MB of %.0f MB | left to the old path: class %u, distance %u, format %u, material %u, memory %u | "
                "thrown out %u, guard %u of %u, learned again %u, %u frames put it off",
                s.meshes, s.instances, s.materials, s.buckets, R.bindless ? "bindless" : "a texture set each", s.owned[0], s.owned[1],
                (double)s.vertex_bytes / 1048576.0, (double)s.index_bytes / 1048576.0, (double)s.budget_bytes / 1048576.0,
                s.refused_dynamic, s.refused_distance, s.refused_format, s.refused_material, s.refused_memory, s.thrown_out, s.guard_changed,
                s.guard_checked, s.unlearned, s.frames_late);
        if (!pc_city_keep()) { fputc('\n', stderr); return; }
        static struct pc_city_stats q;                   /* (since the last line) */
        fprintf(stderr, " | materials: kept %u, came back %u, learned new %u from a draw + %u ahead (%u kinds, %u not), let go %u, moved on %u; shapes: kept %u, came back %u, made new %u, let go %u\n",
                s.mats_kept, s.mats_back - q.mats_back, s.mats_new - q.mats_new, s.mats_ahead - q.mats_ahead, s.kinds, s.kinds_off, s.mats_dropped - q.mats_dropped, s.mats_moved - q.mats_moved,
                s.geoms_kept, s.geoms_back - q.geoms_back, s.geoms_new - q.geoms_new, s.geoms_dropped - q.geoms_dropped);
        q = s;
    }
}
const struct pc_city_view* pc_city_view_get(void) { return &R.view; }
uint32_t pc_city_generation(void) { return __atomic_load_n(&s_gen, __ATOMIC_ACQUIRE); }
void city_set_bindless(int on) { R.bindless = on; __atomic_store_n(&R.buckets_dirty, 1, __ATOMIC_RELEASE); }
void city_set_pipeline_ready(int (*fn)(uint32_t, uint32_t)) { R.pipe_ready = fn; }
void city_set_forgotten(void (*fn)(uint32_t, uint32_t)) { R.forgotten = fn; }
void city_set_settled(uint32_t (*fn)(void)) { R.settled = fn; }
uint32_t city_bucket_shader(uint32_t p, uint32_t b) { return p < CITY_PASS_COUNT && b < R.view.bucket_count[p] ? R.bshader[p][b] : PC_CITY_NONE; }
uint32_t city_bucket_material(uint32_t p, uint32_t b) { return p < CITY_PASS_COUNT && b < R.view.bucket_count[p] ? R.bmat[p][b] : PC_CITY_NONE; }
void pc_city_stats_get(struct pc_city_stats* o)
{
    *o = g_city_stats;
    o->meshes = R.view.live_meshes; o->instances = R.view.live_instances;
    o->buckets = R.view.bucket_count[0] + R.view.bucket_count[1];
    o->materials = 0;
    for (uint32_t i = 1; i < R.nmat && R.mat; i++) o->materials += R.mat[i].refs != 0;
}
uint32_t city_inst_entry(uint32_t id) { return id < CITY_CAP_INST && R.inst_entry ? R.inst_entry[id] : 0u; }
