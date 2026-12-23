/* pc_shadow_still.h -- which placed objects move (pc/shadow2, track R2b).
 *
 * The game keeps every object that CAN move apart from the streamed city: parked cars, lamps, benches, crates, doors. In
 * the recordings of a crowd run that is 496 objects, nearly all casters of the middle shadow map, and 29 of them ever
 * moved. So what moves is found out here: once a frame the places are compared with the last frame's (52 bytes an object).
 *
 *   pst_begin, pst_see for every object, pst_end     -> T->gone: a bit per kept map that holds an object which has moved
 *                                                       or is no longer there: that map shows a shadow where none is
 *   o->moves       it moved, or came, in the last PST_STILL frames: not to be drawn into a kept map
 *   pst_held(T, k, m)  map k has been drawn now, with everything that does not move, by the matrix m (pc_shadow_sched.h's)
 *
 * An object is {instance, where its matrix lies (0 = in its own record)}, its place twelve floats, the position last.
 * Plain C, no guest memory. */
#ifndef PC_SHADOW_STILL_H
#define PC_SHADOW_STILL_H
#include <math.h>
#include <stdint.h>
#include <string.h>

enum { PST_PLACE = 48, PST_STILL = 90, PST_MAX = 4096 };
typedef struct { uint64_t key; uint32_t moved, seen; uint8_t held, moves, place[PST_PLACE]; } pst_object;
typedef struct {
    pst_object o[PST_MAX]; uint32_t n;
    uint16_t order[PST_MAX]; uint32_t at;                   /* the object seen at each place of the walk, last frame */
    uint16_t hash[PST_MAX * 2];                             /* index + 1, 0 = free */
    uint32_t frame, gone, moving; int full, first;          /* full: more objects than this holds: nothing may be kept */
} pst_table;

static inline uint32_t pst_slot(uint64_t key) { return (uint32_t)(key * 0x9E3779B97F4A7C15ull >> 40) & (PST_MAX * 2 - 1); }
static inline void pst_rehash(pst_table* T)
{
    memset(T->hash, 0, sizeof T->hash);
    for (uint32_t i = 0; i < T->n; i++) {
        uint32_t h = pst_slot(T->o[i].key);
        while (T->hash[h]) h = (h + 1) & (PST_MAX * 2 - 1);
        T->hash[h] = (uint16_t)(i + 1);
    }
}
static inline void pst_begin(pst_table* T) { T->frame++; T->at = 0; T->gone = 0; T->moving = 0; T->full = 0; T->first = !T->n; }
static inline void pst_see(pst_table* T, uint32_t inst, uint32_t matrix, const uint8_t place[PST_PLACE])
{
    const uint64_t key = (uint64_t)inst << 32 | matrix;
    const uint32_t at = T->at++;
    uint32_t i = at < PST_MAX ? T->order[at] : PST_MAX;
    if (i >= T->n || T->o[i].key != key) {
        uint32_t h = pst_slot(key);
        while (T->hash[h] && T->o[T->hash[h] - 1].key != key) h = (h + 1) & (PST_MAX * 2 - 1);
        if (T->hash[h]) i = T->hash[h] - 1u;
        else {
            if (T->n == PST_MAX) { T->full = 1; return; }
            i = T->n++;
            T->hash[h] = (uint16_t)(i + 1);
            pst_object* o = &T->o[i];
            /* a thing that turns up in play may be in flight (debris, a car put on the road): it waits like a moving one */
            o->key = key; o->held = 0; o->moves = 0; o->moved = T->first ? T->frame - PST_STILL : T->frame;
            memcpy(o->place, place, PST_PLACE);
        }
        if (at < PST_MAX) T->order[at] = (uint16_t)i;
    }
    pst_object* o = &T->o[i];
    o->seen = T->frame;
    if (memcmp(o->place, place, PST_PLACE)) { memcpy(o->place, place, PST_PLACE); o->moved = T->frame; T->gone |= o->held; o->held = 0; }
    o->moves = T->frame - o->moved < PST_STILL;
    T->moving += o->moves;
}
static inline void pst_end(pst_table* T)
{
    int less = 0;
    for (uint32_t i = 0; i < T->n; ) {
        if (T->o[i].seen == T->frame) { i++; continue; }
        T->gone |= T->o[i].held;
        T->o[i] = T->o[--T->n];
        less = 1;
    }
    if (less) pst_rehash(T);
}
/* it may reach into the map: its position is at most a fifth of the map's half width past the sides */
static inline int pst_near(const pst_object* o, const double m[16])
{
    double p[3];
    for (int i = 0; i < 3; i++) {
        const uint8_t* b = o->place + 36 + 4 * i;
        const uint32_t u = (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
        float f; memcpy(&f, &u, 4); p[i] = f;
    }
    for (int i = 0; i < 2; i++) if (fabs(p[0] * m[i] + p[1] * m[4 + i] + p[2] * m[8 + i] + m[12 + i]) > 1.2) return 0;
    return 1;                                               /* (also when it is no number) */
}
static inline void pst_held(pst_table* T, int k, const double m[16])
{
    for (uint32_t i = 0; i < T->n; i++) {
        pst_object* o = &T->o[i];
        if (!o->moves && pst_near(o, m)) o->held |= (uint8_t)(1u << k); else o->held &= (uint8_t)~(1u << k);
    }
}
static inline void pst_not_held(pst_table* T, int k) { for (uint32_t i = 0; i < T->n; i++) T->o[i].held &= (uint8_t)~(1u << k); }
#endif
