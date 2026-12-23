/* Prefetching along a path through memory that is nearly the same every frame.
 *
 * The game walks lists whose nodes lie all over the memory; where the next node is, only the node before tells,
 * so a processor waits for each of them in turn. But the order hardly changes from one frame to the next. A Trail
 * remembers, for every node, the one that came Ahead steps later last time, and says so when the walk gets to the
 * node again. A wrong answer costs nothing but a useless prefetch.
 * Trails belong to the main thread: other threads go without (mainThread). */
#pragma once
#include "game_memory.h"

namespace game {

PC_INLINE bool mainThread(const ppu_context* c) { return c->thread_id == 1; }

template <int Ahead, int Bits> struct Trail {
    Addr later[1 << Bits], last[Ahead];
    uint32_t step;

    static uint32_t row(Addr a) { return (a >> 4) * 2654435761u >> (32 - Bits); }
    /* the walk is at a -> the node it was at Ahead steps after it last time (0 = not known) */
    Addr visit(Addr a)
    {
        Addr& oldest = last[step++ % Ahead];
        later[row(oldest)] = a;
        oldest = a;
        return later[row(a)];
    }
};

}   /* namespace game */
