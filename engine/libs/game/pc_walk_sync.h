/* pc_walk_sync.h -- keeps a pw_list equal to one of the game's cell trees (track R1c; pc_walk_core.h has the list).
 *
 * The game's tree of a cell is a chain of blocks {18, 72, count, next block's count, next block's address} with one
 * 72-byte record per placed object. Records are added at the end, and a removed one is filled with the last. An object is
 * read when its record is new and dropped when its record is gone; a record that only changed its place keeps its data.
 *
 * pw_tree_sync   after the game said something changed: the whole chain compared with what is kept (72 bytes an object)
 * pw_tree_watch  every other time: a few objects in turn, so a change nobody told us about is found within seconds
 * pw_tree_owners who draws what, in turn, when the city's registry changed; at once when a draw was given back
 */
#ifndef PC_WALK_SYNC_H
#define PC_WALK_SYNC_H
#include "pc_walk_core.h"

typedef struct {
    pw_list L;
    uint32_t* order; uint32_t places, order_cap;        /* the object at each place of the chain */
    uint32_t root, first;                               /* the chain's first block and its count, as last compared */
    uint32_t shape;                                     /* all its blocks' addresses and counts, mixed */
    uint32_t stamp, turn, probe;
    uint32_t gen, gen_to, own_at;                       /* the city's generation all draws were asked at; the one being asked for */
    uint8_t ready;                                      /* the list holds the whole tree */
    uint8_t asked;
    uint32_t moved;                                     /* the last sync: places whose object said something else than before */
    int why; uint32_t why_ea, why_op;                   /* the last refusal */
} pw_tree;

/* what made objects be read again (the log): the record's words that differed, and why a tree was compared whole */
enum { PW_W_ROOT, PW_W_SHAPE, PW_W_LINK, PW_W_HOLE, PW_W_RECORD, PW_W_STREAM, PW_W_COUNT };
typedef struct { uint32_t added, dropped, late, word[PW_REC_BYTES / 4u], why[PW_W_COUNT], link_ea, link_was, link_is; } pw_news;
static pw_news s_pw_news;

static void pw_tree_free(pw_tree* T) { pw_list_free(&T->L); free(T->order); memset(T, 0, sizeof *T); }

#define PW_NONE 0xFFFFFFFFu
enum { PW_MAX_BLOCKS = 4096 };

static uint32_t pw_shape(uint32_t was, uint32_t block, uint32_t count) { return (was * 31u ^ block) * 0x9E3779B1u + count; }

/* 1 = the chain has the blocks and counts it had at the last sync (a record added at the end changes a count) */
static int pw_tree_shape_same(const pw_tree* T, uint32_t root, pw_read_fn read, void* user)
{
    uint32_t at = root, count = T->first, shape = 0;
    for (uint32_t g = 0; at; g++) {
        const uint8_t* b = g < PW_MAX_BLOCKS ? read(user, at, 8) : NULL;
        if (!b || b[0] != 18u || b[2] != (uint8_t)count) return 0;
        shape = pw_shape(shape, at, count);
        count = b[3]; at = pw_r32(b + 4);
    }
    return shape == T->shape;
}

static uint32_t pw_rec_hash(const uint8_t* r) { return (pw_r32(r + 12) * 0x9E3779B1u ^ pw_r32(r + 4)) * 0x85EBCA6Bu; }

/* 1 = the list holds the whole tree now. budget: how many objects may still be read in this step; with it used up the tree
 * stays unready and the next call goes on. */
static int pw_tree_sync(pw_tree* T, uint32_t root, pw_read_fn read, void* user, pw_owns_fn owns, uint32_t pass, uint32_t gen, int* budget)
{
    pw_list* L = &T->L;
    const uint32_t stamp = ++T->stamp;
    T->ready = 0; T->why = PW_OK; T->moved = 0;
    uint32_t* pend = NULL; uint32_t pends = 0, pend_cap = 0, places = 0;        /* places whose record is not the one kept there */
    int bad = PW_OK;
    uint32_t at = root, count = 0, shape = 0;
    if (root) { const uint8_t* h = read(user, root, 8); if (!h) bad = PW_BAD_READ; else { count = h[2]; T->first = count; if (h[0] != 18u || h[1] != PW_REC_BYTES) { bad = PW_BAD_OP; T->why_op = h[0]; } } if (bad) T->why_ea = root; }
    for (uint32_t g = 0; at && !bad; g++) {
        const uint8_t* b = g < PW_MAX_BLOCKS ? read(user, at, 8u + PW_REC_BYTES * count) : NULL;
        if (!b || b[0] != 18u) { bad = b ? PW_BAD_OP : PW_BAD_READ; T->why_ea = at; break; }
        if (!pw_room((void**)&T->order, &T->order_cap, places + count, sizeof *T->order) || !pw_room((void**)&pend, &pend_cap, pends + count, 4u)) { bad = PW_NO_MEMORY; break; }
        for (uint32_t i = 0; i < count; i++, places++) {
            const uint8_t* r = b + 8 + PW_REC_BYTES * i;
            const uint32_t was = places < T->places ? T->order[places] : PW_NONE, ea = at + 8u + PW_REC_BYTES * i;
            pw_object* o = was < L->objs ? &L->obj[was] : NULL;
            if (o && o->live && o->stamp != stamp && !memcmp(o->rec, r, PW_REC_BYTES)) { o->stamp = stamp; o->at = ea; continue; }
            if (o && o->live && o->stamp != stamp) T->moved++;
            if (o && o->live && o->stamp != stamp) for (uint32_t k = 0; k < PW_REC_BYTES / 4u; k++) s_pw_news.word[k] += memcmp(o->rec + 4u * k, r + 4u * k, 4) != 0;
            pend[pends++] = places;
            if (places >= T->places) T->order[places] = PW_NONE;
        }
        shape = pw_shape(shape, at, count);
        const uint32_t next = pw_r32(b + 4);
        count = b[3]; at = next;
    }
    if (bad) { T->why = bad; free(pend); return 0; }
    T->root = root; T->places = places; T->shape = shape;
    if (pends) {
        /* the objects whose place was taken by another: found again by their record */
        uint32_t loose = 0, size = 64u;
        for (uint32_t i = 0; i < L->objs; i++) loose += L->obj[i].live && L->obj[i].stamp != stamp;
        while (size < 2u * loose) size *= 2u;
        uint32_t* table = loose ? (uint32_t*)malloc((size_t)size * 4u) : NULL;
        if (table) {
            memset(table, 0xFF, (size_t)size * 4u);
            for (uint32_t i = 0; i < L->objs; i++) {
                if (!L->obj[i].live || L->obj[i].stamp == stamp) continue;
                uint32_t h = pw_rec_hash(L->obj[i].rec) & (size - 1u);
                while (table[h] != PW_NONE) h = (h + 1u) & (size - 1u);
                table[h] = i;
            }
        }
        uint32_t k = 0, place = 0; int late = 0;
        at = root; count = T->first;
        while (at && k < pends && !bad) {
            const uint8_t* b = read(user, at, 8u + PW_REC_BYTES * count);
            if (!b) { bad = PW_BAD_READ; T->why_ea = at; break; }
            for (; k < pends && pend[k] < place + count; k++) {
                const uint32_t i = pend[k] - place, ea = at + 8u + PW_REC_BYTES * i;
                const uint8_t* r = b + 8 + PW_REC_BYTES * i;
                uint32_t found = PW_NONE;
                if (table)
                    for (uint32_t h = pw_rec_hash(r) & (size - 1u); table[h] != PW_NONE; h = (h + 1u) & (size - 1u)) {
                        pw_object* o = &L->obj[table[h]];
                        if (o->stamp != stamp && !memcmp(o->rec, r, PW_REC_BYTES)) { found = table[h]; o->stamp = stamp; o->at = ea; break; }
                    }
                if (found == PW_NONE) {
                    if (*budget <= 0) { late = 1; s_pw_news.late++; T->order[pend[k]] = PW_NONE; continue; }
                    --*budget;
                    pw_reader why;
                    const int e = pw_object_add(L, r, ea, read, user, owns, pass, stamp, 0, &why);
                    if (e) { bad = e; T->why_ea = why.bad_ea ? why.bad_ea : ea; T->why_op = why.bad_op; T->order[pend[k]] = PW_NONE; continue; }
                    found = L->objs - 1u; s_pw_news.added++;
                }
                T->order[pend[k]] = found;
            }
            place += count;
            const uint32_t next = pw_r32(b + 4);
            count = b[3]; at = next;
        }
        free(table);
        T->ready = !late;
    } else T->ready = 1;
    free(pend);
    for (uint32_t i = 0; i < L->objs; i++) if (L->obj[i].live && L->obj[i].stamp != stamp) { pw_object_remove(L, i); s_pw_news.dropped++; }
    if (L->cls_dead > 256u && L->cls_dead * 2u > L->cls) {
        uint32_t* moved = (uint32_t*)malloc(((size_t)L->objs + 1u) * 4u);
        const uint32_t objs = L->objs;
        if (moved && pw_list_compact(L, moved)) {
            for (uint32_t i = 0; i < places; i++) T->order[i] = T->order[i] < objs ? moved[T->order[i]] : PW_NONE;
            T->own_at = 0;
        }
        free(moved);
    }
    if (!T->asked) { T->asked = 1; T->gen = T->gen_to = gen; }                  /* (all of it was asked just now) */
    if (bad) { T->why = bad; T->ready = 0; }
    return T->ready;
}

/* 0 = something is not as it was read: sync. tmp: an empty list the check may use */
static int pw_tree_watch(pw_tree* T, uint32_t root, pw_read_fn read, void* user, pw_list* tmp)
{
    pw_list* L = &T->L;
    if (root != T->root) { s_pw_news.why[PW_W_ROOT]++; return 0; }
    if (!root) return 1;
    if (!pw_tree_shape_same(T, root, read, user)) { s_pw_news.why[PW_W_SHAPE]++; return 0; }
    for (uint32_t i = 0; i < L->links; i++) {
        const pw_link* k = &L->link[i];
        if (!L->obj[k->obj].live) continue;
        const uint8_t* p = read(user, k->ea, 4);
        if (!p || pw_r32(p) != k->was) { s_pw_news.why[PW_W_LINK]++; s_pw_news.link_ea = k->ea; s_pw_news.link_was = k->was; s_pw_news.link_is = p ? pw_r32(p) : 0; pw_object_remove(L, k->obj); return 0; }       /* (its place then holds no object: read anew) */
    }
    for (uint32_t i = 0; i < 16u && i < T->places; i++) {
        const uint32_t o = T->order[(T->turn * 16u + i) % T->places];
        if (o >= L->objs || !L->obj[o].live) { s_pw_news.why[PW_W_HOLE]++; return 0; }
        const uint8_t* r = read(user, L->obj[o].at, PW_REC_BYTES);
        if (!r || memcmp(r, L->obj[o].rec, PW_REC_BYTES)) { s_pw_news.why[PW_W_RECORD]++; return 0; }
    }
    if (T->places) {
        const uint32_t o = T->order[T->turn % T->places];
        if (!pw_object_same(L, o, tmp, read, user)) { s_pw_news.why[PW_W_STREAM]++; pw_object_remove(L, o); return 0; }
    }
    T->turn++;
    return 1;
}

/* gen: the city's generation now. clusters: how many may be asked in this step */
static void pw_tree_owners(pw_tree* T, uint32_t gen, pw_owns_fn owns, uint32_t pass, uint32_t clusters)
{
    pw_list* L = &T->L;
    if (!owns || !L->cls) { T->gen = T->gen_to = gen; T->own_at = 0; return; }
    /* a few draws the city had: does it still have them? If not, all are asked again at once: a draw nobody makes is a
     * hole in the picture, one made twice is not seen */
    int all = 0;
    for (uint32_t k = 0, tries = 0; k < 4u && tries < 64u && !all; tries++) {
        const pw_cluster* c = &L->cl[T->probe++ % L->cls];
        if (c->dead || c->left >= c->items) continue;
        k++;
        all = !owns(L->item[c->item0 + c->left + T->probe % (uint32_t)(c->items - c->left)].entry, pass);
    }
    /* (a round once begun is finished before the next: while a district streams in the generation changes every few frames,
     * and a round begun anew each time would never come to the list's end) */
    if (all) { T->gen_to = gen; T->own_at = 0; clusters = L->cls; }
    else if (T->gen == T->gen_to) { if (gen == T->gen) return; T->gen_to = gen; T->own_at = 0; }
    for (; clusters && T->own_at < L->cls; T->own_at++) {
        if (L->cl[T->own_at].dead) continue;
        clusters--;
        if (!pw_cluster_owners(L, T->own_at, owns, pass)) { T->ready = 0; T->gen = T->gen_to = ~gen; T->own_at = 0; return; }   /* (no memory for the visit arrays: all again next time) */
    }
    if (T->own_at >= L->cls) { T->gen = T->gen_to; T->own_at = 0; }
}
#endif
