/* inf2_transforms.h -- the scene's transforms as one pass (track C3; natives/main/transforms.cpp implements it).
 *
 * The world tick (inf2_dlogic.c, track W1b) hands a tick list over once its parent-first order is known:
 *
 *     uint8_t due[n];                 // 1 = the scheduler wants this item's tick in this frame (wc_due), 0 = not
 *     uint8_t done[n];                // zeroed
 *     inf2_xf_list l = { c, L, items, parents, due, done, n };
 *     inf2_xf_begin(&l);
 *       ... tick every item k with done[k] == 0 (as before: its tick, retried until it says 2) ...
 *     inf2_xf_end(&l);
 *
 * begin: raises due[] of what hangs on an object that is due (a child follows its parent), marks everything not due as done,
 * and takes the items whose whole tick is "where am I now" (no running controller, no animation: props, attachments,
 * markers) out of the tick: done[k] = 1, no guest call. Those under nothing that ticks are finished in begin, those under a
 * ticking object in end, both parents first in one pass; only nodes that moved are computed and written.
 * An item that must sit between two ticking ones is left with done[k] == 0.
 * Without an implementation (or PS3_PC_TRANSFORMS=0): begin only marks what is not due, end does nothing.
 * Main thread only; lists do not nest. */
#ifndef INF2_TRANSFORMS_H
#define INF2_TRANSFORMS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void* ctx;                  /* the main thread's ppu_context */
    uint32_t list;              /* the guest list {.., +4 -> items, +8 count}: an item gone from it before end is left alone */
    const uint32_t* items;      /* [n] host words: the guest address of each item (object + 0xA0), parents first */
    const int32_t* parents;     /* [n] index of the parent's item in this list, -1 = none or in another list */
    uint8_t* due;               /* [n] in / out; may be NULL = everything is due */
    uint8_t* done;              /* [n] out: 1 = nothing left to tick */
    int32_t n;
} inf2_xf_list;

void inf2_xf_begin(inf2_xf_list* l);
void inf2_xf_end(inf2_xf_list* l);

typedef void (*inf2_xf_fn)(inf2_xf_list*);
void inf2_xf_install(inf2_xf_fn begin, inf2_xf_fn end);

#ifdef __cplusplus
}
#endif
#endif
