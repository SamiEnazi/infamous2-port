/* pc_skin_core.h -- which poses a character shows in a drawn frame, and where they are kept (pc_skin.c). No game memory
 * and no GPU here: tests/test_pc_skin.c runs it on the host.
 *
 * THE POOL. The poses' share of the skinning buffer, cut in 1 KB units (64 rows). A pose takes the units its bones need;
 * poses of one size share 128 KB pages, and a page nobody uses goes back to all sizes, so it never fills up with holes. A
 * pose that is no longer shown is not free yet: lists that name it may wait for the draw thread and the GPU may be reading
 * it. It is given away again only after PSK_KEEP more frames were FINISHED by the GPU (the frames in flight and the
 * command queue together hold fewer). No room: the character is drawn from the game's palette that frame, as before; the
 * pool never grows and the owned meshes' store is not touched.
 *
 * A CHARACTER. Its last two poses. A new pose (the game's palette record changed) after a new update (wc_serial changed):
 * last -> before, new -> last. An update that left the pose alone: both are the last one (or the blend would run over the
 * same step again). A pose changed without an update: it came a frame after its update (last -> before, new -> last), or
 * the model was moved after its pose (there is a pose before: it stays, the new one replaces the last).
 * One pose, no blend: every-frame characters, unknown ones, and after anything that is not a movement: another body, a
 * teleport, a turn no blend of matrices survives, the start or end of being driven by something else, the first sight or a
 * gap in which updates were not seen (psk_rejoin: unless what it holds is being blended just then).
 * pc_blend.c does the same with the joints, for rigid parts and what is held; the rules both need are in pc_blend.h. */
#ifndef PC_SKIN_CORE_H
#define PC_SKIN_CORE_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "pc_blend.h"

#define PSK_UNIT      1024u                       /* bytes */
#define PSK_UNIT_ROWS (PSK_UNIT / 16u)
#define PSK_PAGE      128u                        /* units */
#define PSK_BONES_MAX 1365u                       /* 64 units */
#define PSK_KEEP      12u                         /* finished frames before a pose's place is used again */
#define PSK_TICKS     1440.0f                     /* the game clock's ticks a second */

/* a pose's state: set to EMPTY by the main thread; whoever moves it to BUSY copies it */
enum { PSK_EMPTY = 0, PSK_BUSY = 1, PSK_READY = 2, PSK_BAD = 3 /* a value in it is not finite */ };
typedef struct { uint32_t state, ea, bones, pad; } psk_pose;

typedef struct { uint8_t k, n, used; uint8_t pad; uint64_t map[2]; } psk_page;   /* k units a pose (0: a free page), n places */
typedef struct { uint32_t unit, at; } psk_gone;
typedef struct {
    uint32_t  units, npages;
    psk_page* page;
    psk_pose* pose;                               /* by first unit */
    psk_gone* gone;                               /* a queue, in the order they went */
    uint32_t  gone_cap, gone_in, gone_out;
    uint32_t  live, live_max;                     /* units in use */
} psk_pool;

static inline uint32_t psk_units(uint32_t bones) { return (bones * 48u + PSK_UNIT - 1u) / PSK_UNIT; }

static int psk_pool_init(psk_pool* p, uint32_t bytes)
{
    memset(p, 0, sizeof *p);
    p->npages = bytes / (PSK_UNIT * PSK_PAGE);
    p->units = p->npages * PSK_PAGE;
    if (!p->units) return 0;
    p->gone_cap = 1u; while (p->gone_cap < p->units) p->gone_cap *= 2u;
    p->page = (psk_page*)calloc(p->npages, sizeof *p->page);
    p->pose = (psk_pose*)calloc(p->units, sizeof *p->pose);
    p->gone = (psk_gone*)calloc(p->gone_cap, sizeof *p->gone);
    if (p->page && p->pose && p->gone) return 1;
    free(p->page); free(p->pose); free(p->gone);
    memset(p, 0, sizeof *p);
    return 0;
}
static void psk_put(psk_pool* p, uint32_t unit)
{
    psk_page* g = &p->page[unit / PSK_PAGE];
    const uint32_t i = (unit % PSK_PAGE) / g->k;
    g->map[i >> 6] &= ~(1ull << (i & 63u));
    p->live -= g->k;
    if (!--g->used) memset(g, 0, sizeof *g);
}
/* a place for a pose of `bones`: its first unit + 1, 0 = no room. done: frames the GPU finished */
static uint32_t psk_get(psk_pool* p, uint32_t bones, uint32_t done)
{
    while (p->gone_out != p->gone_in) {
        const psk_gone* q = &p->gone[p->gone_out & (p->gone_cap - 1u)];
        if (done - q->at < PSK_KEEP) break;
        psk_put(p, q->unit);
        p->gone_out++;
    }
    if (!bones || bones > PSK_BONES_MAX) return 0;
    const uint32_t k = psk_units(bones);
    uint32_t at = ~0u;
    for (uint32_t i = 0; i < p->npages; i++) {
        const psk_page* g = &p->page[i];
        if (g->k == k && g->used < g->n) { at = i; break; }
        if (!g->k && at == ~0u) at = i;
    }
    if (at == ~0u) return 0;
    psk_page* g = &p->page[at];
    if (!g->k) { g->k = (uint8_t)k; g->n = (uint8_t)(PSK_PAGE / k); }
    uint32_t i = 0;
    while (g->map[i >> 6] >> (i & 63u) & 1u) i++;
    g->map[i >> 6] |= 1ull << (i & 63u);
    g->used++;
    p->live += k;
    if (p->live > p->live_max) p->live_max = p->live;
    return at * PSK_PAGE + i * k + 1u;
}
/* no longer shown (at most one entry per place: the queue has room for all) */
static void psk_drop(psk_pool* p, uint32_t* place, uint32_t done)
{
    if (!*place) return;
    p->gone[p->gone_in++ & (p->gone_cap - 1u)] = (psk_gone){ *place - 1u, done };
    *place = 0;
}

/* what the game says about a character at its first draw of a frame */
typedef struct {
    uint32_t model, body, bones;                  /* the model object, its mesh set + skeleton (another one: another body) */
    uint32_t driven;                              /* something else than its animation moves it */
    uint32_t ea, serial, tick, slot;              /* the palette record: where the matrices are, +0x40, +0x44, which of the two */
    uint64_t mark;                                /* a few of the matrices' own bits */
    float    root[4][4];                          /* the root it was made with: its axes, its place (cm) */
    int      known, every;                        /* the world clock knows it; every frame */
    uint32_t updates;                             /* wc_serial */
    int      follows;                             /* pc_blend.c blends what it holds: alpha and move are its word */
    float    alpha;                               /* the share of the last pose */
    float    move[3];                             /* added to every drawn place */
    uint32_t old_ea, old_serial, old_tick;        /* the other palette record: the pose before, as long as the game keeps it */
} psk_in;

typedef struct {
    uint32_t model, body, bones, driven;
    uint32_t cur, prev;                           /* places (+1); prev 0 = none */
    uint32_t ea, serial, tick, slot; uint64_t mark;
    float    root[4][4];
    uint32_t updates; int known;
    uint32_t frame;                               /* the last drawn frame it was in */
    float    w;                                   /* that frame's number */
    float    move[3];
    uint32_t lcur, lprev; float lw, lmove[3];     /* the frame before that one's, places + 1 */
    uint32_t gen;                                 /* pc_skin.c's */
} psk_char;

enum { PSK_S_NONE, PSK_S_FIRST, PSK_S_BODY, PSK_S_DRIVEN, PSK_S_FAR, PSK_S_TURN, PSK_S_GAP, PSK_S_LOST, PSK_S_N };
enum { PSK_NEW = 1, PSK_BLEND = 2, PSK_NOROOM = 4 };

/* the rule is pc_blend.h's, for the body as for what it holds */
static int psk_jump(const psk_char* t, const psk_in* in)
{
    static const uint8_t why[] = { [PCB_GOES_ON] = PSK_S_NONE, [PCB_LATE] = PSK_S_GAP, [PCB_FAR] = PSK_S_FAR, [PCB_TURNED] = PSK_S_TURN };
    return why[pcb_put_there(t->root, in->root, (float)(int32_t)(in->tick - t->tick) / PSK_TICKS)];
}
static void psk_forget(psk_pool* p, psk_char* t, uint32_t done)
{
    psk_drop(p, &t->cur, done); psk_drop(p, &t->prev, done);
    t->lcur = t->lprev = 0;
}
/* It comes into sight between two updates and pc_blend.c is already blending what it holds: go on from the game's other
 * palette record, as if it had been drawn all along (psk_step then takes the last pose as a new one, save() copies this). */
static int psk_rejoin(psk_pool* p, psk_char* t, const psk_in* in, uint32_t done)
{
    const int32_t age = (int32_t)(in->tick - in->old_tick);
    if (!in->follows || !in->known || in->every || !(in->alpha < 1.0f) || !in->old_ea || in->old_ea == in->ea) return 0;
    if (age <= 0 || age > (int32_t)(0.25f * PSK_TICKS)) return 0;
    if (t->cur && t->ea == in->old_ea && t->serial == in->old_serial && t->tick == in->old_tick) { t->updates = in->updates - 1u; return 1; }   /* (it has it) */
    const uint32_t a = psk_get(p, in->bones, done);
    if (!a) return 0;
    psk_forget(p, t, done);
    psk_pose* q = &p->pose[a - 1u];
    q->ea = in->old_ea; q->bones = in->bones;
    __atomic_store_n(&q->state, (uint32_t)PSK_EMPTY, __ATOMIC_RELEASE);
    t->cur = a;
    t->ea = in->old_ea; t->serial = in->old_serial; t->tick = in->old_tick; t->slot = in->slot ^ 1u; t->mark = 0;
    t->body = in->body; t->bones = in->bones; t->driven = in->driven;
    t->known = 1; t->updates = in->updates - 1u;
    return 1;
}
/* The character's first draw of drawn frame `frame`. save(ctx, t): make sure the pose t->cur is in the buffer, from the
 * game's other palette if nobody copied it yet; 0 = it is not and cannot be. *why: PSK_S_*, a blend that was left out.
 * Returns PSK_NEW (t->cur is a new place: to be copied), PSK_BLEND, or PSK_NOROOM (t holds nothing). */
static int psk_step(psk_pool* p, psk_char* t, const psk_in* in, uint32_t frame, uint32_t done,
                    int (*save)(void* ctx, const psk_char* t, const psk_in* in), void* ctx, int* why)
{
    int s = PSK_S_NONE, r = 0;
    const int seen = t->cur && t->frame == frame - 1u;
    if (!t->cur) s = PSK_S_FIRST;
    else if (t->body != in->body || t->bones != in->bones) s = PSK_S_BODY;
    else if ((t->driven != 0) != (in->driven != 0)) s = PSK_S_DRIVEN;
    if ((s == PSK_S_FIRST || (!s && !seen && in->updates != t->updates)) && psk_rejoin(p, t, in, done)) s = PSK_S_NONE;
    const int fresh = s == PSK_S_FIRST || s == PSK_S_BODY;
    const int changed = fresh || t->ea != in->ea || t->serial != in->serial || t->tick != in->tick || t->slot != in->slot || t->mark != in->mark;
    const int updated = in->known && (!t->known || in->updates != t->updates);
    /* the frame before this one, for the motion vectors (its places stay readable for PSK_KEEP frames) */
    uint32_t lc = seen && !s ? t->cur : 0u, lp = lc ? t->prev : 0u;
    const float lw = t->w;
    memcpy(t->lmove, t->move, sizeof t->lmove);
    for (int i = 0; i < 3; i++) t->move[i] = in->move[i] > -1000.0f && in->move[i] < 1000.0f ? in->move[i] : 0.0f;   /* (NaN: none) */
    if (changed) {
        const uint32_t b = psk_get(p, in->bones, done);
        if (!b) { psk_forget(p, t, done); return PSK_NOROOM; }
        if (!s) {
            s = in->follows && in->alpha < 1.0f ? PSK_S_NONE : psk_jump(t, in);   /* (what it holds is being blended: so is it) */
            if (s == PSK_S_GAP && !in->known) s = PSK_S_NONE;   /* (it has no blend, and it was drawn: no jump either) */
            if (!s && in->known && !in->every && updated && t->known && !seen && in->updates - t->updates > 1u) s = PSK_S_GAP;
            if (s) lc = lp = 0;
        }
        if (s || !in->known || in->every) { psk_drop(p, &t->prev, done); psk_drop(p, &t->cur, done); }
        else if (updated || !t->prev) {
            if (save(ctx, t, in)) { psk_drop(p, &t->prev, done); t->prev = t->cur; t->cur = 0; }
            else { s = PSK_S_LOST; psk_drop(p, &t->prev, done); psk_drop(p, &t->cur, done); lc = lp = 0; }
        } else psk_drop(p, &t->cur, done);   /* moved after its pose: t->prev stays */
        t->cur = b;
        psk_pose* q = &p->pose[b - 1u];
        q->ea = in->ea; q->bones = in->bones;
        __atomic_store_n(&q->state, (uint32_t)PSK_EMPTY, __ATOMIC_RELEASE);
        r |= PSK_NEW;
        t->ea = in->ea; t->serial = in->serial; t->tick = in->tick; t->slot = in->slot; t->mark = in->mark;
        memcpy(t->root, in->root, sizeof t->root);
    } else if (updated || s || in->every || !in->known) psk_drop(p, &t->prev, done);   /* the pose it already shows */
    t->model = in->model; t->body = in->body; t->bones = in->bones; t->driven = in->driven;
    t->known = in->known; t->updates = in->updates;
    t->lcur = lc; t->lprev = lp; t->lw = lw;
    t->frame = frame;
    float w = 1.0f;
    if (t->prev && in->known && !in->every) {
        w = pcb_share(in->alpha);
        if (w < 1.0f) r |= PSK_BLEND;
    }
    t->w = w;
    *why = s;
    return r;
}
#endif
