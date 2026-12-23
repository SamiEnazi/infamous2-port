/* inf2_tick_core.h -- which objects are updated in this frame (track W1b, work/maps/pc-game-blueprint.md P1).
 *
 * The game keeps twelve lists of pointers: ten phase lists (0x46B7EC runs 0-4, 0x46B9E4 runs 5-9) and two tick lists
 * (0x32E030), and went through every one of them for every drawn frame, looking into each object. This is the same
 * membership as PC data: host arrays per list, a row per entity, a tree per group of entities that hang together. A frame
 * decides tree by tree who is due; what is not due is a zero byte in the list's due[] and nothing of it is read.
 *
 * How a change is seen: a member leaves a list by a 0 in its slot and joins at the end (0x1939D0; the phase lists' inline
 * copies of the same), so comparing the lists' pointer arrays with the copies (~70 cache lines for all twelve) finds every
 * change, an address used again included: it comes back in another slot. Re-parenting is told by 0x4AF3D8's hook
 * (tk_reparented). Order and trees are made again only after a change.
 *
 * Trees: an entity and everything that hangs on it (+0x1C) run together, in the same frame, all their phases and their
 * tick: a child is never ahead of its parent and never behind it. Its top is asked (wc_due) for all of them, and the clock
 * is told who that is (wc_lead), so whoever asks it about a member -- the brains, the blending -- hears what this loop does.
 * A member that has to run every frame (tk_class.cat TK_EVERY) keeps its whole tree there: the top is promoted.
 *
 * Time: a member runs with the game time since ITS last run (at most TK_MAX_DT).
 *
 * Host logic only, included once by inf2_dlogic.c (through inf2_tick_run.h) and by tools/host/tick_core_host.c. The includer
 * defines R32 / W32 (guest words) and, below, TK_CLASSIFY and TK_PARENT. Main thread only. */
#ifndef INF2_TICK_CORE_H
#define INF2_TICK_CORE_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define TK_LISTS 12
#define TK_TICK0 10                     /* lists 10, 11 = the tick lists 0 and 1 */
#define TK_MAX_DT 0.25                  /* no member gets more than this at once */

enum { TK_HOLE = 0, TK_ALONE, TK_SCHED, TK_EVERY };   /* cat: empty slot; every frame, by itself; with its tree; every frame and its tree too */
/* flags: its parent is not its +0x1C (asked); its entity is in no tick list yet: classified again after the next change;
 * joined in this frame: runs at once, due tree or not. The upper four bits are the includer's (tk_aux) */
enum { TK_ASKPARENT = 1, TK_LATE = 2, TK_NEW = 4, TK_AUX = 16 };

typedef struct { uint32_t e; uint8_t cat, flags; } tk_class;   /* e = the entity a member belongs to (0 = none) */
static tk_class TK_CLASSIFY(void* ctx, int list, uint32_t obj);
static uint32_t TK_PARENT(void* ctx, uint32_t e, uint32_t item, int ask);   /* the entity it hangs on, 0 = none */

typedef struct {
    uint32_t at;                        /* the guest's {+0 -> slots, +4 count}; 0 = not known yet */
    int32_t n, room, holes;
    uint32_t *raw, *obj;                /* the slots, as they lie in guest memory / as host words (0 = hole) */
    int32_t *row, *parent;              /* the member's entity; tick lists: the slot of its parent's item in this list, -1 = none */
    uint8_t *cat, *flags, *due, *base;  /* due: runs in this frame; base: whoever does whatever the trees say */
    float* credit;                      /* tick lists: seconds of the current step an extra run has used already */
} tk_list;

typedef struct {
    uint32_t e, up;                     /* the entity, what it hangs on (addresses) */
    int32_t parent, tree;               /* rows / trees; -1 = none, not grouped yet */
    int32_t members, every;
    int32_t slot[2];                    /* its item in the tick lists, -1 = none */
    uint32_t lead;                      /* the top it runs with, as the clock was told; 0 = itself */
    double last;                        /* game seconds at its last run */
    uint8_t used, ask, known;           /* ask: TK_ASKPARENT; known: the clock has been told of it */
    uint8_t turn, own;                  /* (a top) turn: the clock gave it one in this frame; own: it had none at its last run, so the clock's step is not its */
    uint8_t ran;                        /* runs in this frame (kept over a regrouping within the frame) */
} tk_row;

typedef struct {
    int32_t top, rows, nrows, refs, nrefs, every;
    uint8_t due, tier;
    float wdt;                          /* the step wc_due gave, 0 = none */
} tk_tree;

/* the clock's side: the wc_* calls in the port, the test's own in the test */
typedef struct {
    int (*tier)(uint32_t);
    int (*turn)(uint32_t);              /* is it due? without looking into it; a no holds for the frame */
    int (*due)(uint32_t, float*);
    void (*promote)(uint32_t, float);
    void (*forget)(uint32_t);
    void (*lead)(uint32_t, uint32_t);
} tk_clock_fns;

typedef struct { uint64_t frames, changes, regroups, reorders, compactions, asked, scanned, due_trees, trees, due_rows, rows, loose_tops, tier_trees[4], every_trees; int32_t largest; } tk_stats;

static struct {
    tk_list l[TK_LISTS];
    tk_row* r; int32_t nr, rroom, rfree;             /* rows; rfree: first free one (its .parent = the next), -1 = none */
    tk_tree* t; int32_t nt, troom;
    int32_t* trows;                                   /* the trees' rows, tree by tree */
    uint32_t* trefs; int32_t refroom;                 /* the trees' members: list << 27 | slot */
    uint32_t *hkey; int32_t* hrow; uint32_t hmask;    /* entity -> row */
    int32_t* tmp; int32_t tmproom;
    double now, real; float dt;                       /* game / real seconds so far; this frame's game step */
    uint32_t frame;
    int untold;                                       /* nobody tells of new parents (no hook) */
    int recheck;                                      /* set by any thread: every parent is looked at again at the next frame */
    int all, still, changed, decided, joined;         /* all: everybody is due; still: the game stands (step 0); joined: TK_NEW set somewhere */
    tk_clock_fns fn;
    tk_stats st;
} T = { .rfree = -1 };

/* ---- memory: every array grows by itself, none has a fixed end ---- */
static int tk_grow(void** p, size_t size, int32_t want)
{
    void* q = realloc(*p, size * (size_t)want);
    if (!q) return 0;
    *p = q;
    return 1;
}
#define TK_GROW(p, want) tk_grow((void**)&(p), sizeof *(p), (want))
static int tk_list_room(tk_list* l, int32_t n)
{
    if (n <= l->room) return 1;
    const int32_t want = n + n / 2 + 256;
    if (!(TK_GROW(l->raw, want) && TK_GROW(l->obj, want) && TK_GROW(l->row, want) && TK_GROW(l->parent, want) && TK_GROW(l->cat, want) &&
          TK_GROW(l->flags, want) && TK_GROW(l->due, want) && TK_GROW(l->base, want) && TK_GROW(l->credit, want))) return 0;
    l->room = want;
    return 1;
}
static int tk_tmp_room(int32_t n)
{
    if (n <= T.tmproom) return 1;
    if (!TK_GROW(T.tmp, n + n / 2 + 1024)) return 0;
    T.tmproom = n + n / 2 + 1024;
    return 1;
}

/* ---- rows ---- */
static uint32_t tk_hash(uint32_t e) { return (e >> 4) * 2654435761u >> 7; }
static int32_t tk_find(uint32_t e)
{
    if (!T.hkey || !e) return -1;
    for (uint32_t h = tk_hash(e) & T.hmask; T.hkey[h]; h = (h + 1) & T.hmask)
        if (T.hkey[h] == e) return T.hrow[h];
    return -1;
}
static int tk_hash_room(void)
{
    if (T.hkey && (uint32_t)T.nr * 2 < T.hmask) return 1;
    const uint32_t size = T.hkey ? (T.hmask + 1) * 2 : 4096;
    uint32_t* k = (uint32_t*)calloc(size, sizeof *k);
    int32_t* v = (int32_t*)malloc(size * sizeof *v);
    if (!k || !v) { free(k); free(v); return 0; }
    for (uint32_t h = 0; T.hkey && h <= T.hmask; h++)
        if (T.hkey[h]) {
            uint32_t j = tk_hash(T.hkey[h]) & (size - 1);
            while (k[j]) j = (j + 1) & (size - 1);
            k[j] = T.hkey[h]; v[j] = T.hrow[h];
        }
    free(T.hkey); free(T.hrow);
    T.hkey = k; T.hrow = v; T.hmask = size - 1;
    return 1;
}
static void tk_hash_del(uint32_t e)
{
    uint32_t h = tk_hash(e) & T.hmask;
    while (T.hkey[h] && T.hkey[h] != e) h = (h + 1) & T.hmask;
    if (!T.hkey[h]) return;
    for (uint32_t j = (h + 1) & T.hmask; T.hkey[j]; j = (j + 1) & T.hmask) {   /* (the run behind it closes up) */
        const uint32_t home = tk_hash(T.hkey[j]) & T.hmask;
        if (((j - home) & T.hmask) < ((j - h) & T.hmask)) continue;
        T.hkey[h] = T.hkey[j]; T.hrow[h] = T.hrow[j]; h = j;
    }
    T.hkey[h] = 0;
}
static int32_t tk_row_for(void* ctx, uint32_t e, uint32_t item, int ask)
{
    int32_t i = tk_find(e);
    if (i >= 0) return i;
    if (!tk_hash_room()) return -1;
    if (T.rfree >= 0) { i = T.rfree; T.rfree = T.r[i].parent; }
    else {
        if (T.nr == T.rroom) {
            const int32_t want = T.rroom ? T.rroom * 2 : 2048;
            if (!TK_GROW(T.r, want)) return -1;
            T.rroom = want;
        }
        i = T.nr++;
    }
    tk_row* r = &T.r[i];
    memset(r, 0, sizeof *r);
    r->used = 1; r->e = e; r->parent = r->tree = -1; r->slot[0] = r->slot[1] = -1;
    r->last = T.now;                                    /* its first run gets the frame's own step */
    r->ask = (uint8_t)ask;
    r->up = TK_PARENT(ctx, e, item, ask);
    uint32_t h = tk_hash(e) & T.hmask;
    while (T.hkey[h]) h = (h + 1) & T.hmask;
    T.hkey[h] = e; T.hrow[h] = i;
    return i;
}
static void tk_row_free(int32_t i)
{
    tk_row* r = &T.r[i];
    if (T.fn.forget) T.fn.forget(r->e);
    tk_hash_del(r->e);
    r->used = 0; r->e = 0; r->tree = -1; r->parent = T.rfree;
    T.rfree = i;
}

/* ---- members ---- */
static void tk_detach(int list, int32_t k)              /* the member leaves its entity */
{
    tk_list* l = &T.l[list];
    const int32_t i = l->row[k];
    if (i < 0) return;
    tk_row* r = &T.r[i];
    r->members--; r->every -= l->cat[k] == TK_EVERY;
    if (list >= TK_TICK0 && r->slot[list - TK_TICK0] == k) r->slot[list - TK_TICK0] = -1;
    l->row[k] = -1;
    T.changed = 1;
    if (!r->members) tk_row_free(i);
}
static void tk_attach(void* ctx, int list, int32_t k)
{
    tk_list* l = &T.l[list];
    const tk_class c = TK_CLASSIFY(ctx, list, l->obj[k]);
    l->cat[k] = c.cat; l->flags[k] = c.flags; l->row[k] = -1;
    if (c.cat == TK_ALONE || !c.e) { if (c.cat != TK_EVERY) l->cat[k] = TK_ALONE; return; }
    const int32_t i = tk_row_for(ctx, c.e, list >= TK_TICK0 ? l->obj[k] : 0, (c.flags & TK_ASKPARENT) != 0);
    if (i < 0) { l->cat[k] = TK_ALONE; return; }        /* (no memory: it runs every frame) */
    tk_row* r = &T.r[i];
    l->row[k] = i;
    r->members++; r->every += c.cat == TK_EVERY;
    if (list >= TK_TICK0) {
        r->slot[list - TK_TICK0] = k;
        r->ask |= (c.flags & TK_ASKPARENT) != 0;
        r->up = TK_PARENT(ctx, c.e, l->obj[k], r->ask);
    }
    T.changed = 1;
}
/* who left the list. For all lists before anybody joins: an entity that died and one made at its address in the same frame
 * are two, and the second must not get the first one's row (its time) */
static void tk_leavers(int list)
{
    tk_list* l = &T.l[list];
    const uint32_t slots = R32(l->at);
    int32_t n = (int32_t)R32(l->at + 4);
    if (n < 0 || !slots) n = 0;
    const int32_t both = n < l->n ? n : l->n;
    if (both && memcmp(l->raw, vm_base + slots, 4u * (size_t)both) != 0)
        for (int32_t k = 0; k < both; k++) {
            uint32_t w;
            memcpy(&w, vm_base + slots + 4u * (uint32_t)k, 4);
            if (w == l->raw[k] || !l->obj[k]) continue;
            tk_detach(list, k);
            l->holes++; l->raw[k] = l->obj[k] = 0; l->cat[k] = TK_HOLE; l->flags[k] = l->due[k] = 0;
            T.changed = 1; T.st.changes++;
        }
    for (int32_t k = n; k < l->n; k++) { if (l->obj[k]) tk_detach(list, k); else l->holes--; T.changed = 1; T.st.changes++; }
    if (n < l->n) l->n = n;
}
/* the list as the game left it against the copy; who joined is due at once. 0 = no memory */
static int tk_sync(void* ctx, int list)
{
    tk_list* l = &T.l[list];
    tk_leavers(list);
    const uint32_t slots = R32(l->at);
    int32_t n = (int32_t)R32(l->at + 4);
    if (n < 0 || !slots) n = 0;
    if (!tk_list_room(l, n)) return 0;
    const int32_t had = l->n;
    const int grown = n > had || (l->holes && memcmp(l->raw, vm_base + slots, 4u * (size_t)had) != 0);
    for (int32_t k = l->holes && grown ? 0 : had; grown && k < n; k++) {
        uint32_t w;
        memcpy(&w, vm_base + slots + 4u * (uint32_t)k, 4);
        if (k < had && w == l->raw[k]) continue;
        l->raw[k] = w; l->obj[k] = __builtin_bswap32(w); l->row[k] = -1; l->parent[k] = -1; l->credit[k] = 0; l->cat[k] = TK_HOLE; l->flags[k] = 0;
        l->due[k] = l->base[k] = w != 0;
        if (k >= had) { l->n = k + 1; l->holes += !w; } else l->holes--;
        if (w) { tk_attach(ctx, list, k); l->flags[k] |= TK_NEW; T.joined = 1; }
        T.changed = 1; T.st.changes++;
    }
    return 1;
}

/* the guest's list and the copy put into the order perm[0..m) (slots; what is not in it is a hole): each member's +4 is its slot */
static void tk_permute(int list, const int32_t* perm, int32_t m)
{
    tk_list* l = &T.l[list];
    if (!tk_tmp_room(l->n * 8)) return;                 /* (perm lies in T.tmp's first l->n words: tk_order made the room) */
    int32_t* const b = T.tmp + l->n;                    /* seven more columns behind it */
    const uint32_t slots = R32(l->at);
    for (int32_t j = 0; j < m; j++) {
        const int32_t k = perm[j];
        b[j * 6] = (int32_t)l->raw[k]; b[j * 6 + 1] = (int32_t)l->obj[k]; b[j * 6 + 2] = l->row[k];
        b[j * 6 + 3] = l->cat[k] | l->flags[k] << 8 | l->due[k] << 16;
        memcpy(&b[j * 6 + 4], &l->credit[k], 4);
    }
    for (int32_t j = 0; j < m; j++) {
        const uint32_t obj = (uint32_t)b[j * 6 + 1];
        const int moved = l->obj[j] != obj;
        l->raw[j] = (uint32_t)b[j * 6]; l->obj[j] = obj; l->row[j] = b[j * 6 + 2];
        l->cat[j] = (uint8_t)b[j * 6 + 3]; l->flags[j] = (uint8_t)(b[j * 6 + 3] >> 8); l->due[j] = (uint8_t)(b[j * 6 + 3] >> 16);
        memcpy(&l->credit[j], &b[j * 6 + 4], 4);
        l->parent[j] = -1;
        if (moved) { W32(slots + 4u * (uint32_t)j, obj); W32(obj + 4, (uint32_t)j); }
        if (list >= TK_TICK0 && l->row[j] >= 0) T.r[l->row[j]].slot[list - TK_TICK0] = j;
    }
    for (int32_t j = m; j < l->n; j++) if (l->obj[j]) W32(slots + 4u * (uint32_t)j, 0);
    W32(l->at + 4, (uint32_t)m);
    l->n = m; l->holes = 0;
    T.changed = 1;
}
/* parents first, otherwise as they came: only when a parent stands behind a child, or the holes are worth it */
static int tk_many_holes(const tk_list* l) { return l->holes > 32 && l->holes * 4 > l->n; }
static int tk_misplaced(int list)                       /* a parent behind its child */
{
    const tk_list* l = &T.l[list];
    const int w = list - TK_TICK0;
    if (w >= 0)
        for (int32_t k = 0; k < l->n; k++) {
            const int32_t i = l->row[k], p = i >= 0 ? T.r[i].parent : -1;
            if (p >= 0 && T.r[p].slot[w] > k) return 1;
        }
    return 0;
}
static void tk_order(int list)                          /* only right after tk_sync: it writes the game's list */
{
    tk_list* l = &T.l[list];
    const int w = list - TK_TICK0, holes = tk_many_holes(l);
    if ((!holes && !tk_misplaced(list)) || !tk_tmp_room(l->n * 8)) return;
    int32_t* const perm = T.tmp;                         /* [n] */
    uint8_t* const placed = (uint8_t*)(T.tmp + l->n);    /* [n], then a stack of slots */
    int32_t* const stack = T.tmp + l->n * 2;
    memset(placed, 0, (size_t)l->n);
    int32_t m = 0;
    for (int32_t k = 0; k < l->n; k++) {
        if (!l->obj[k] || placed[k]) continue;
        int32_t s = 0, at = k;
        for (;;) {
            stack[s++] = at; placed[at] = 1;
            const int32_t i = l->row[at], p = w >= 0 && i >= 0 ? T.r[i].parent : -1, up = p >= 0 ? T.r[p].slot[w] : -1;
            if (up < 0 || placed[up]) break;             /* (placed: above it already, or a ring of parents: cut here) */
            at = up;
        }
        while (s) perm[m++] = stack[--s];
    }
    T.st.reorders += !holes; T.st.compactions += holes;
    tk_permute(list, perm, m);
}

/* ---- trees ---- */
/* e hangs on something else now (0x4AF3D8's hook) */
static void tk_reparented(void* ctx, uint32_t e)
{
    const int32_t i = tk_find(e);
    if (i < 0) return;
    tk_row* r = &T.r[i];
    const int32_t s = r->slot[0] >= 0 ? r->slot[0] : r->slot[1];
    const uint32_t up = TK_PARENT(ctx, e, s < 0 ? 0 : T.l[r->slot[0] >= 0 ? TK_TICK0 : TK_TICK0 + 1].obj[s], r->ask);
    if (up != r->up) { r->up = up; T.changed = 1; }
}
static int tk_tier(uint32_t e)
{
    const int t = T.fn.tier ? T.fn.tier(e) : 0;
    return t < 0 ? 0 : t > 3 ? 3 : t;
}
/* who runs whatever its tree says: members without an entity, and those that joined in this frame */
static void tk_bases(void)
{
    for (int list = 0; list < TK_LISTS; list++) {
        tk_list* l = &T.l[list];
        for (int32_t k = 0; k < l->n; k++) l->base[k] = l->cat[k] != TK_HOLE && (l->row[k] < 0 || (l->flags[k] & TK_NEW));
    }
}
/* parents, order, trees: after a change, never in the middle of a list. synced: the only list known to be as the game has it,
 * -1 = all are. The others stay as they are -- somebody may have left them or joined -- and are put in order when their turn comes */
static int tk_regroup(void* ctx, int synced)
{
    int later = 0;
    T.st.regroups++;
    for (int list = 0; list < TK_LISTS; list++) {
        tk_list* l = &T.l[list];
        for (int32_t k = 0; k < l->n; k++)
            if (l->flags[k] & TK_LATE) { const uint8_t joined = l->flags[k] & TK_NEW; tk_attach(ctx, list, k); l->flags[k] |= joined; }
    }
    for (int32_t i = 0; i < T.nr; i++) {
        tk_row* r = &T.r[i];
        if (!r->used) continue;
        r->parent = r->up ? tk_find(r->up) : -1;
        if (r->up && r->parent < 0) {                    /* gone, or never in a list: what does it hang on now? */
            const int32_t s = r->slot[0] >= 0 ? r->slot[0] : r->slot[1];
            r->up = TK_PARENT(ctx, r->e, s < 0 ? 0 : T.l[r->slot[0] >= 0 ? TK_TICK0 : TK_TICK0 + 1].obj[s], r->ask);
            r->parent = r->up ? tk_find(r->up) : -1;
        }
        if (r->parent == i) r->parent = -1;
        r->tree = -1;
    }
    for (int list = 0; list < TK_LISTS; list++) {
        if (!T.l[list].at) continue;
        if (synced < 0 || synced == list) tk_order(list); else later |= tk_misplaced(list);
    }
    T.changed = later;
    /* a tree per top; a ring of parents is cut where the walk meets itself */
    if (!tk_tmp_room(T.nr + 1)) return 0;
    T.nt = 0;
    int32_t live = 0, refs = 0;
    for (int32_t i = 0; i < T.nr; i++) {
        if (!T.r[i].used) continue;
        live++;
        int32_t s = 0, at = i;
        while (T.r[at].tree == -1) {
            T.tmp[s++] = at; T.r[at].tree = -2;
            const int32_t p = T.r[at].parent;
            if (p < 0) break;
            if (T.r[p].tree == -2) { T.r[at].parent = -1; break; }
            at = p;
        }
        int32_t t = T.r[at].tree;
        if (t < 0) {
            if (T.nt == T.troom) {
                const int32_t want = T.troom ? T.troom * 2 : 1024;
                if (!TK_GROW(T.t, want)) return 0;
                T.troom = want;
            }
            t = T.nt++;
            memset(&T.t[t], 0, sizeof T.t[t]);
            T.t[t].top = at;
        }
        while (s) T.r[T.tmp[--s]].tree = t;
    }
    for (int list = 0; list < TK_LISTS; list++) refs += T.l[list].n;
    if (live + 1 > T.refroom || refs + 1 > T.refroom) {
        const int32_t want = (live > refs ? live : refs) * 2 + 1024;
        if (!(TK_GROW(T.trows, want) && TK_GROW(T.trefs, want))) return 0;
        T.refroom = want;
    }
    for (int32_t i = 0; i < T.nr; i++) if (T.r[i].used) T.t[T.r[i].tree].nrows++;
    for (int list = 0; list < TK_LISTS; list++)
        for (int32_t k = 0; k < T.l[list].n; k++) if (T.l[list].row[k] >= 0) T.t[T.r[T.l[list].row[k]].tree].nrefs++;
    T.st.largest = 0;
    for (int32_t t = 0, a = 0, b = 0; t < T.nt; t++) {
        tk_tree* g = &T.t[t];
        if (g->nrows > T.st.largest) T.st.largest = g->nrows;
        g->rows = a; a += g->nrows; g->nrows = 0;
        g->refs = b; b += g->nrefs; g->nrefs = 0;
    }
    for (int32_t i = 0; i < T.nr; i++) {
        tk_row* r = &T.r[i];
        if (!r->used) continue;
        tk_tree* g = &T.t[r->tree];
        T.trows[g->rows + g->nrows++] = i;
        const uint32_t lead = g->top == i ? 0 : T.r[g->top].e;
        if (lead != r->lead) { r->lead = lead; r->own = 1; if (!lead) r->known = 0; if (T.fn.lead) T.fn.lead(r->e, lead); }
        g->every += r->every;
        g->due |= r->ran;
    }
    for (int list = 0; list < TK_LISTS; list++) {
        tk_list* l = &T.l[list];
        for (int32_t k = 0; k < l->n; k++) {
            const int32_t i = l->row[k];
            if (i < 0) continue;
            tk_tree* g = &T.t[T.r[i].tree];
            T.trefs[g->refs + g->nrefs++] = (uint32_t)list << 27 | (uint32_t)k;
            if (list >= TK_TICK0) {
                const int32_t p = T.r[i].parent, up = p >= 0 ? T.r[p].slot[list - TK_TICK0] : -1;
                l->parent[k] = up < k ? up : -1;         /* (behind it only in a cut ring) */
            }
        }
    }
    tk_bases();
    for (int32_t t = 0; t < T.nt; t++) T.t[t].tier = (uint8_t)tk_tier(T.r[T.t[t].top].e);
    return 1;
}

/* ---- a frame ---- */
/* who ran in the last frame has the time up to it (not while the game stands: nobody got any) */
static void tk_commit(void)
{
    if (T.joined) {
        T.joined = 0;
        for (int list = 0; list < TK_LISTS; list++) for (int32_t k = 0; k < T.l[list].n; k++) T.l[list].flags[k] &= (uint8_t)~TK_NEW;
        tk_bases();
    }
    if (!T.decided) return;
    T.decided = 0;
    for (int32_t t = 0; t < T.nt; t++) {
        const tk_tree* g = &T.t[t];
        if (!g->due) continue;
        for (int32_t j = 0; j < g->nrows; j++) {
            tk_row* r = &T.r[T.trows[g->rows + j]];
            const int ran = r->ran;
            const uint8_t turn = r->turn;
            r->ran = r->turn = 0;
            if (T.still || !ran) continue;
            r->last = T.now;
            r->own = !turn;
        }
    }
}
/* the due bytes of the members whose entity runs in this frame */
static void tk_mark(const tk_tree* g)
{
    for (int32_t j = 0; j < g->nrefs; j++) {
        const uint32_t ref = T.trefs[g->refs + j];
        tk_list* l = &T.l[ref >> 27];
        l->due[ref & 0x7FFFFFF] |= T.r[l->row[ref & 0x7FFFFFF]].ran;
    }
}
static void tk_marks(void)
{
    for (int list = 0; list < TK_LISTS; list++) if (T.l[list].n) memcpy(T.l[list].due, T.l[list].base, (size_t)T.l[list].n);
    for (int32_t t = 0; t < T.nt; t++) if (T.t[t].due) tk_mark(&T.t[t]);
}
static void tk_ask(tk_tree* g)
{
    /* wc_due looks into the object: only for one whose turn it is. Whose turn it is not was told so by `turn`, for the whole
     * frame: a brain that asks later in the frame, promoted or not, hears the same as its body */
    tk_row* const r = &T.r[g->top];
    g->due = 0; g->wdt = 0;
    if (T.all) { g->due = 1; return; }
    g->tier = (uint8_t)tk_tier(r->e);
    if (g->every && g->tier) { T.fn.promote(r->e, 0.5f); g->tier = 0; }
    if (!r->known || T.fn.turn(r->e)) {
        float d = 0;
        T.st.asked++;
        r->known = 1;
        if (T.fn.due(r->e, &d)) { g->due = r->turn = 1; if (!r->own && d > 0 && d <= TK_MAX_DT) g->wdt = d; }
    }
    if (g->every) g->due = 1;
}
/* The frame's start. step: the game clock's frame length (0 = the game stands), real: seconds since the last frame,
 * all: everybody is due (no world clock, or a frame whose phases are not ours). 0 = no memory: the caller takes the old way */
static int tk_begin(void* ctx, float step, float real, int all)
{
    tk_commit();
    if (!(step >= 0)) step = 0;                          /* (also not a number) */
    if (step > (float)TK_MAX_DT) step = (float)TK_MAX_DT;
    if (!(real >= 0) || real > 1.0f) real = step;
    T.frame++; T.st.frames++;
    T.dt = step; T.now += step; T.real += real;
    T.still = step == 0; T.all = all || T.still;
    for (int list = 0; list < TK_LISTS; list++) if (T.l[list].at) tk_leavers(list);
    for (int list = 0; list < TK_LISTS; list++) {
        if (T.l[list].at && !tk_sync(ctx, list)) return 0;
        if (T.l[list].holes > 32 && T.l[list].holes * 4 > T.l[list].n) T.changed = 1;
    }
    if (__atomic_exchange_n(&T.recheck, 0, __ATOMIC_ACQ_REL)) for (int32_t i = 0; i < T.nr; i++) if (T.r[i].used) tk_reparented(ctx, T.r[i].e);
    if (T.changed && !tk_regroup(ctx, -1)) return 0;
    if (T.untold)                                        /* (no hook that tells of new parents: a quarter of them a frame, and who is due) */
        for (int32_t i = (int32_t)(T.frame & 3); i < T.nr; i += 4) if (T.r[i].used && !T.r[i].ask) tk_reparented(ctx, T.r[i].e);
    int moved = 0;
    for (int32_t t = 0; t < T.nt; t++) {
        tk_tree* g = &T.t[t];
        tk_ask(g);
        if (g->due)
            for (int32_t j = 0; j < g->nrows; j++) {
                tk_row* r = &T.r[T.trows[g->rows + j]];
                r->ran = 1;
                if (!r->ask && !T.untold) continue;      /* the few whose parent has no hook to tell: asked when they are due */
                const int32_t s = r->slot[0] >= 0 ? r->slot[0] : r->slot[1];
                if (s < 0) continue;
                const uint32_t up = TK_PARENT(ctx, r->e, T.l[r->slot[0] >= 0 ? TK_TICK0 : TK_TICK0 + 1].obj[s], r->ask);
                if (up != r->up) { r->up = up; moved = 1; }
            }
    }
    T.decided = 1;
    if (moved) {                                         /* who was due stays due, and whom it met now is too: nothing ran yet */
        if (!tk_regroup(ctx, -1)) return 0;
        for (int32_t t = 0; t < T.nt; t++) if (T.t[t].due) for (int32_t j = 0; j < T.t[t].nrows; j++) T.r[T.trows[T.t[t].rows + j]].ran = 1;
    }
    tk_marks();
    for (int32_t t = 0; t < T.nt; t++) {
        const tk_tree* g = &T.t[t];
        T.st.trees++; T.st.rows += (uint64_t)g->nrows; T.st.tier_trees[g->tier]++; T.st.every_trees += g->every != 0; T.st.loose_tops += T.r[g->top].up != 0;
        if (g->due) { T.st.due_trees++; T.st.due_rows += (uint64_t)g->nrows; }
    }
    return 1;
}
/* a member's entity is another one now (found when it runs): it runs all the same */
static void tk_rehome(void* ctx, int list, int32_t k)
{
    tk_detach(list, k);
    tk_attach(ctx, list, k);
    T.changed = 1;
}
/* before a tick list runs: who joined or moved since the frame began. A newcomer runs now, by itself; the tree it joined
 * keeps its own turn (its phases did not run in this frame) */
static int tk_refresh(void* ctx, int list)
{
    if (!tk_sync(ctx, list)) return 0;
    if (!T.changed) return 1;
    if (!tk_regroup(ctx, list)) return 0;
    tk_marks();
    return 1;
}
/* the step of member k: 0 = the frame's own (nothing to set) */
static float tk_step(int list, int32_t k)
{
    const tk_list* l = &T.l[list];
    const int32_t i = l->row[k];
    if (i < 0 || T.still || (l->flags[k] & TK_NEW)) return 0;
    const tk_row* r = &T.r[i];
    double own = T.now - r->last - (list >= TK_TICK0 ? (double)l->credit[k] : 0.0);
    if (r->tree >= 0) {
        const tk_tree* g = &T.t[r->tree];
        if (g->wdt > 0 && r->last == T.r[g->top].last && !(list >= TK_TICK0 && l->credit[k] > 0)) own = g->wdt;
    }
    if (!(own > 1e-6)) return 0;
    if (own > TK_MAX_DT) own = TK_MAX_DT;
    const double d = own - T.dt;
    return d < 1e-5 && d > -1e-5 ? 0 : (float)own;
}
/* after an item's tick: with its tree the extra runs are paid; without (C3's pass raised it), this one is an extra run */
static void tk_ticked(int list, int32_t k)
{
    tk_list* l = &T.l[list];
    const int32_t i = l->row[k];
    if (i < 0 || T.still) return;
    if (T.r[i].ran) { l->credit[k] = 0; return; }
    const double own = T.now - T.r[i].last;
    l->credit[k] = own > 0 ? (float)own : 0;
}
/* the next slot at or after k whose byte is `want` != 0 (due) / == 0 (not done): eight at a time */
static inline int32_t tk_next_set(const uint8_t* b, int32_t k, int32_t n)
{
    while (k < n) {
        if (k + 8 <= n) { uint64_t w; memcpy(&w, b + k, 8); if (!w) { k += 8; continue; } return k + (int32_t)(__builtin_ctzll(w) >> 3); }
        if (b[k]) return k;
        k++;
    }
    return n;
}

#endif
