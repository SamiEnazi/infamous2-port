/* pose_image.h -- a character's pose request, taken from the lists the main thread's walk over its layers left (0x30158 and the
 * attachments), with no job in between.
 *
 * The PS3 made a job of them: 0xF3668 and 0x33B88 copied the lists into the jobs' ring, 0xF3B18 wrote a transfer list over the
 * copies and over the pieces that lie elsewhere, 0xF3DE8 a descriptor with a block of parameters, and the SPU loaded all of it
 * into its own memory, one piece after the other, each from the next multiple of 16 on. The evaluator's values are offsets into
 * that one block, so the block is what is made here, in the memory of the thread that poses:
 *     the clips 16 x nl | the blends 16 x nn | the touch index (u16 each) | the touch lists | the cursor | the values | {bytes, address}
 *     of what is handed back
 *   pi_take    main: notes the lists, which the next character's walk writes over; checks every count and name against its room
 *   pi_params  main: the parameters as 0xF3DE8 has them (root, places of the results)
 *   pi_block   the posing thread: the block; the pieces that lie elsewhere stay as they are until the pose is done (the SPU read
 *              them as late), so they are read here
 *   pi_request the block as the evaluator's request
 *   pi_job218  the same block for job 218's PC function, for a request the evaluator does not take
 * tools/host/pose_image_host.py holds all of it against the game's own functions. Everything here is a function of its arguments. */
#ifndef POSE_IMAGE_H
#define POSE_IMAGE_H
#include <stdint.h>
#include <string.h>
#include "pc_pose.h"

enum { PI_PAIRS = 128, PI_PIECES = 128, PI_CURSOR = 256, PI_BLOCK = 0x7FF0, PI_OWN = 0x10000,
       PI_HEAD = 16 * (2 * PP_MAX_LEAVES) + 2 * PI_PAIRS + 16, PI_OWN_BYTES = PI_HEAD + 2 * PI_CURSOR + 8 * (PP_MAX_BACK + 2) + 32 };
typedef struct pi_note {
    uint32_t nl, nn, npiece, nown;
    uint8_t kp[0xA0];                        /* the parameters, big-endian */
    pp_piece piece[PI_PIECES];               /* in order; an address below PI_OWN (nothing of the game lies there) is one in own[] */
    uint8_t own[PI_OWN_BYTES];
} pi_note;

static inline uint32_t pi_r32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline uint32_t pi_r16(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }
static inline void pi_w32(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }
static inline void pi_w16(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static inline float pi_rf(const uint8_t* p) { const uint32_t v = pi_r32(p); float f; memcpy(&f, &v, 4); return f; }

static inline int pi_add(pi_note* n, uint32_t size, uint32_t ea) { if (n->npiece == PI_PIECES) return 0; n->piece[n->npiece].size = size; n->piece[n->npiece++].ea = ea; return 1; }
/* a list of {bytes, address} of the game's: its pieces after the others. Bytes as a transfer list may have them (16 KB at most) */
static inline int pi_add_list(pi_note* n, const uint8_t* g, uint32_t at, uint32_t count, uint32_t* bytes)
{
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t size = pi_r32(g + at + 8 * i), ea = pi_r32(g + at + 8 * i + 4);
        if (!size) continue;
        if (size > 0x4000 || ea < PI_OWN || (uint64_t)ea + size > 0xF0000000u || !pi_add(n, size, ea)) return 0;
        *bytes += (size + 15) & ~15u;
    }
    return 1;
}

/* g: the game's memory. jobs: the pose jobs' manager, whose first 48 bytes and clock go along. 0: more than there is room for, or a
 * list that is none; nothing of the game was changed */
static inline int pi_take(pi_note* n, const uint8_t* g, uint32_t jobs, uint32_t block, uint32_t list)
{
    const uint8_t *b = g + block, *l = g + list;
    const uint32_t nl = pi_r32(b + 8), nn = pi_r32(b + 0x18), pairs = pi_r32(b + 0x28), rooms = pi_r32(b + 0x38);
    const uint32_t ncur = pi_r32(l + 4), nval = pi_r32(l + 0x14), nback = pi_r32(l + 0x28);
    if (!nl || nl > PP_MAX_LEAVES || nn != nl - 1 || pairs > PI_PAIRS || rooms > PI_PIECES || ncur >= PI_CURSOR || nval > PI_PIECES || nback > PP_MAX_BACK) return 0;
    const uint32_t at[7] = { pi_r32(b + 4), pi_r32(b + 0x14), pi_r32(b + 0x24), pi_r32(b + 0x34), pi_r32(l), pi_r32(l + 0x10), pi_r32(l + 0x24) }, many[7] = { nl, nn, pairs, rooms, ncur, nval, nback };
    for (int i = 0; i < 7; i++) if (many[i] && (at[i] < PI_OWN || at[i] > 0xEFFF0000u)) return 0;

    /* 0xF3668: the clips, the blends, the index of the touch lists; whoever has touch lists learns which and how many. The game
     * counts one too many for all but the last one that has any: its first list touches the one before it as well. As it is. */
    const uint32_t index = (2 * pairs + 15) & ~15u, head = 16 * (nl + nn) + index;
    n->nl = nl; n->nn = nn; n->npiece = 0;
    memcpy(n->own, g + at[0], 16 * nl);
    if (nn) memcpy(n->own + 16 * nl, g + at[1], 16 * nn);
    memset(n->own + 16 * (nl + nn), 0, index);
    uint32_t last = ~0u, first = 0; uint8_t* mark = 0;
    for (uint32_t i = 0; i < pairs; i++) {
        const uint32_t name = pi_r32(g + at[2] + 8 * i);
        pi_w16(n->own + 16 * (nl + nn) + 2 * i, pi_r32(g + at[2] + 8 * i + 4));
        const int same = name == last;
        last = name;
        if (same) continue;
        const uint32_t k = name & 0x4000 ? name & ~0x4000u : name & ~0x8000u;
        if (k >= (name & 0x4000 ? nn : nl)) return 0;
        if (mark) mark[1] = (uint8_t)(i - first + 1);
        mark = n->own + 16 * (name & 0x4000 ? nl + k : k) + 12;
        first = i;
        pi_w16(mark + 2, i);
        mark[0] |= 2;
    }
    if (mark) mark[1] = (uint8_t)(pairs - first);
    uint32_t bytes = head, own = head;
    pi_add(n, head, 0);
    if (!pi_add_list(n, g, at[3], rooms, &bytes)) return 0;

    /* 0x33B88: the cursor (which of the program's steps have values, and where), with an end behind it */
    uint32_t cursor = 0;
    if (ncur) {
        cursor = (2 * (ncur + 1) + 15) & ~15u;
        memcpy(n->own + own, g + at[4], 2 * ncur);
        memset(n->own + own + 2 * ncur, 0, cursor - 2 * ncur);
        pi_w16(n->own + own + 2 * ncur, 0xFFFF);
        if (!pi_add(n, cursor, own)) return 0;
        own += cursor; bytes += cursor;
    }
    if (!pi_add_list(n, g, at[5], nval, &bytes)) return 0;
    /* 0xF3B18: where the values go back to, an even number of them, an empty one behind if need be */
    const uint32_t even = (nback + 1) & ~1u;
    if (even) {
        memcpy(n->own + own, g + at[6], 8 * nback);
        if (nback & 1) memset(n->own + own + 8 * nback, 0, 8);
        if (!pi_add(n, 8 * even, own)) return 0;
        own += 8 * even; bytes += 8 * even;
    }
    n->nown = own;
    if (bytes > PI_BLOCK) return 0;

    memset(n->kp, 0, sizeof n->kp);
    memcpy(n->kp, g + jobs, 0x34);
    pi_w16(n->kp + 0x8C, nn); pi_w16(n->kp + 0x8E, nl); pi_w16(n->kp + 0x90, index); pi_w16(n->kp + 0x92, pi_r32(b));
    pi_w16(n->kp + 0x94, cursor); pi_w16(n->kp + 0x96, pi_r32(l + 0x20)); pi_w16(n->kp + 0x98, pi_r32(l + 0x34)); pi_w16(n->kp + 0x9A, even);
    return 1;
}
/* root: its matrix as the game has it (big-endian) */
static inline void pi_params(pi_note* n, const uint8_t root[64], uint32_t bones, uint32_t palette, uint32_t channels)
{
    memcpy(n->kp + 0x40, root, 64);
    pi_w32(n->kp + 0x80, bones); pi_w32(n->kp + 0x84, palette); pi_w32(n->kp + 0x88, channels);
}

/* the block at `to` (16-aligned, room for PI_BLOCK + 64): its bytes, 0 = a piece cannot be read */
static inline uint32_t pi_block(const pi_note* n, const pp_io* io, uint8_t* to)
{
    uint32_t at = 0;
    for (uint32_t i = 0; i < n->npiece; i++) {
        const uint32_t size = n->piece[i].size, ea = n->piece[i].ea, low = ea & 15, room = (low + size + 15) & ~15u;
        const uint8_t* s = ea < PI_OWN ? n->own + ea : io->read(io->me, ea, size);
        if (!s || at + room > PI_BLOCK + 32) return 0;
        memset(to + at + room - 16, 0, 16);
        memcpy(to + at + low, s, size);       /* (a transfer keeps an address's last four bits) */
        at += (size + 15) & ~15u;
    }
    memset(to + at, 0, 32);
    return at;
}

/* 0, or why not (PP_NO_*). The request's data is the block itself: it has to stay while the request is worked on */
static inline int pi_request(const pi_note* n, uint8_t* block, uint32_t bytes, uint32_t rig, uint32_t rig_size, pp_req* q)
{
    const uint8_t* kp = n->kp; const uint32_t nl = n->nl, nn = n->nn;
    memset(q, 0, offsetof(pp_req, leaf));
    q->rig = rig; q->rig_size = rig_size; q->now = (int32_t)pi_r32(kp + 0x30);
    for (int i = 0; i < 16; i++) q->root[i] = pi_rf(kp + 0x40 + 4 * i);
    q->bones = pi_r32(kp + 0x80); q->palette = pi_r32(kp + 0x84); q->chans = pi_r32(kp + 0x88);
    q->nl = (uint16_t)nl; q->nn = (uint16_t)nn;
    for (uint32_t i = 0; i < nl; i++) { const uint8_t* e = block + 16 * i; pp_leaf* o = &q->leaf[i]; o->clip = pi_r32(e); o->time = pi_rf(e + 8); o->mirror = e[7] & 1; o->swaps = e[12] & 1; o->ntouch = e[12] & 2 ? e[13] : 0; o->touch = (uint16_t)pi_r16(e + 14); o->unused = 0; }
    for (uint32_t i = 0; i < nn; i++) { const uint8_t* e = block + 16 * (nl + i); pp_node* o = &q->node[i]; o->kind = (uint16_t)pi_r16(e); o->a = (uint16_t)pi_r16(e + 2); o->b = (uint16_t)pi_r16(e + 4); o->mirror = e[7] & 1; o->swaps = e[12] & 1; o->ntouch = e[12] & 2 ? e[13] : 0; o->touch = (uint16_t)pi_r16(e + 14); o->t = pi_rf(e + 8); }
    q->touch_at = 16 * (nl + nn); q->touch = q->touch_at + pi_r16(kp + 0x90);
    q->cursor = q->touch + pi_r16(kp + 0x92); q->cursor_size = pi_r16(kp + 0x94); q->values = q->cursor + q->cursor_size;
    q->back_size = pi_r16(kp + 0x98);
    const uint32_t table = q->values + pi_r16(kp + 0x96), nback = pi_r16(kp + 0x9A);
    q->data = block; q->data_size = bytes + 16;
    if (table + 8 * nback > bytes || q->values > bytes) return PP_NO_STEP;
    q->nback = 0;
    for (uint32_t k = 0; k < nback; k++) {
        const uint32_t size = pi_r32(block + table + 8 * k) & 0x7FFF, ea = pi_r32(block + table + 8 * k + 4);
        if (!size) continue;
        if (q->nback == PP_MAX_BACK) return PP_NO_STEP;
        q->back[q->nback].size = size; q->back[q->nback++].ea = ea;
    }
    return PP_OK;
}
#endif
