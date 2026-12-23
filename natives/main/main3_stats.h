/* PS3_PC_MAIN3_STATS=1: machine-independent counts of the PC code of the groups POSE, PHYSSTEP, ANIMCLIPS and RENDERWORK
 * (native/main3, 2026-12-21), so their cost is shown by what they do, not by the clock of one PC:
 *   calls      calls of the PC function
 *   items      the things it handled (bodies, shapes, clips, entities, particles ... each counter says which)
 *   game       calls it made back into translated game code (callGame / call): work that is still PS3 code
 *   bytes      guest memory it read or wrote, roughly (the counters that know it)
 * Printed every ~10 s as per-frame values (a frame = one world_run_first_phases on the main thread).
 * Off: one predictable branch per counted call. */
#pragma once
#include <stdint.h>

namespace game {

struct Main3Stat {
    const char* name;                   /* "function: what items are" */
    uint64_t calls, items, game, bytes;
    Main3Stat* next;
    bool listed;
};
extern bool g_main3Stats;
void main3_stat_list(Main3Stat* s);     /* (once, on its first count) */
void main3_stats_frame();               /* the main thread, once a frame */

static inline __attribute__((always_inline)) void main3Count(Main3Stat& s, uint64_t items, uint64_t game, uint64_t bytes = 0)
{
    if (__builtin_expect(!g_main3Stats, 1)) return;
    if (__builtin_expect(!s.listed, 0)) main3_stat_list(&s);
    __atomic_fetch_add(&s.calls, 1, __ATOMIC_RELAXED);
    if (items) __atomic_fetch_add(&s.items, items, __ATOMIC_RELAXED);
    if (game) __atomic_fetch_add(&s.game, game, __ATOMIC_RELAXED);
    if (bytes) __atomic_fetch_add(&s.bytes, bytes, __ATOMIC_RELAXED);
}

}   /* namespace game */
