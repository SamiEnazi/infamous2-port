/* The world's physics as a PC game does it (track C4 of work/maps/pc-game-blueprint.md).
 *
 * The PS3 asked every body, in every drawn frame, what it touches (a job each), rebuilt eight box trees from scratch
 * for that, and solved every pile of bodies whether it moved or not. Here:
 *   pc_physics_boxes.cpp   the box trees stay from call to call: a part's box in its tree has a margin, and the tree is
 *                          only touched for a part that left it (0x29C23C)
 *   pc_physics_step.cpp    a body whose surroundings did not change since it was last looked at is not looked at again;
 *                          the others are looked at in one batch on the pool, straight from host arrays (0x4B902C)
 *   pc_physics_islands.cpp the piles: only awake ones, and sleeping ones something happened to, are gathered and solved
 *                          (0x4BB070)
 *   pc_physics_solver.cpp  the contact solver on host arrays, many piles in one batch (0x4B9FCC, 0x4B8D80)
 *   pc_physics_pile.cpp    the one for piles of more than 76 contacts: all of them together, sweep by sweep
 *   pc_physics_queries.cpp the characters' and effects' collision queries in one batch (0x298FF4, 0x29A8EC)
 *   pc_physics_clock.cpp   which bodies need every drawn frame and which the world's 30 steps a second
 *
 * Switches, all on by default, 0 = the old path whole: PS3_PC_PHYS (all of it), PS3_PC_PHYS_STEP, PS3_PC_PHYS_TREE
 * (needs STEP), PS3_PC_PHYS_SLEEP (needs TREE), PS3_PC_PHYS_SOLVER, PS3_PC_PHYS_QUERIES, PS3_PC_PHYS_CLOCK.
 * (CLOCK: a pile is solved when it was updated or something touched it, its pushes make their way in the bodies' own steps.)
 * PS3_PC_PHYS_SHARE (needs CLOCK; 0 = every pile gets the drawn frames' steps, also far from Cole).
 * PS3_PC_PHYS_PILES (needs SOLVER; 0 = a pile of more than 76 contacts is cut into halves, as in the game).
 * PS3_PC_PHYS_SLEEPTIME (0 = as before, in updates, passes and calls): how long a pile has to be slow before it sleeps, how
 * long what a contact pushed with is good for, and when a quiet body's turn comes are seconds of the game's clock: the
 * same on a screen of 30 and of 300 frames a second.
 * PS3_PC_PHYS_FLOOR (needs SOLVER; 0 = as in the game: what a body of a lower rank comes down on is pressed into the ground, and may lose
 * the ground for good): between the two it is the body that yields, and what only loose things push goes 20 cm a correction. And an impact
 * is answered once, also when what it hit is not updated in every frame.
 * PS3_PC_PHYS_CHECK=1: every solved pile is looked at again (numbers that are none, what still goes in): [phys-check] lines.
 * PS3_PC_PHYS_STATS=1: what was done and what was left out, a [phys-pc] line every ~10 s. */
#pragma once
#include <stdlib.h>

#include "math3d.h"
#include "ps3emu/pc_phys_host.h"

namespace game {
namespace phys {

/* ---- a growing array of plain values ---- */
template <class T> struct Array {
    T* at;
    uint32_t n, room;
    void reserve(uint32_t want)
    {
        if (want <= room) return;
        uint32_t r = room ? room : 64;
        while (r < want) r *= 2;
        T* p = (T*)realloc((void*)at, (size_t)r * sizeof(T));
        if (!p) abort();
        at = p; room = r;
    }
    T& push() { reserve(n + 1); return at[n++]; }
    void push(const T& v) { const T copy = v; push() = copy; }
    void clear() { n = 0; }
    T& operator[](uint32_t i) { return at[i]; }
    const T& operator[](uint32_t i) const { return at[i]; }
};

/* ---- a table of host values by game address (open addressing; entries never move but when it grows) ---- */
template <class T> struct Table {       /* T has a member `Addr key` (0 = empty) and is plain memory */
    T* at;
    uint32_t used, size;                /* size: a power of two */
    static uint32_t slotOf(Addr key, uint32_t mask) { return ((key >> 4) * 2654435761u >> 7) & mask; }
    T* find(Addr key)
    {
        if (!size) return 0;
        for (uint32_t h = slotOf(key, size - 1);; h = (h + 1) & (size - 1)) {
            if (at[h].key == key) return &at[h];
            if (!at[h].key) return 0;
        }
    }
    T* add(Addr key)                    /* the entry of key; a new one is all zero but its key */
    {
        if (T* had = find(key)) return had;
        if (2 * (used + 1) > size) grow();
        uint32_t h = slotOf(key, size - 1);
        while (at[h].key) h = (h + 1) & (size - 1);
        used++;
        at[h].key = key;
        return &at[h];
    }
    void reserveMore(uint32_t more) { while (2 * (used + more + 1) > size) grow(); }   /* add() moves nothing for `more` new ones */
    /* before reserveMore: when a big table is about to double and half of it is of things that are gone (every load and every part
     * of the map leaves its own behind), they go instead. Every pointer into the table is void then */
    template <class Keep, class Gone> bool sweep(uint32_t more, Keep keep, Gone gone)
    {
        if (size < 8192 || 2 * (used + more + 1) <= size) return false;
        uint32_t kept = 0;
        for (uint32_t i = 0; i < size; i++) kept += at[i].key && keep(at[i]);
        if (2 * kept > used) return false;
        T* p = (T*)calloc(size, sizeof(T));
        if (!p) return false;
        for (uint32_t i = 0; i < size; i++) {
            if (!at[i].key) continue;
            if (!keep(at[i])) { gone(at[i]); continue; }
            uint32_t h = slotOf(at[i].key, size - 1);
            while (p[h].key) h = (h + 1) & (size - 1);
            p[h] = at[i];
        }
        free((void*)at);
        at = p; used = kept;
        return true;
    }
    void grow()
    {
        const uint32_t bigger = size ? 2 * size : 1024;
        T* p = (T*)calloc(bigger, sizeof(T));
        if (!p) abort();
        for (uint32_t i = 0; i < size; i++) {
            if (!at[i].key) continue;
            uint32_t h = slotOf(at[i].key, bigger - 1);
            while (p[h].key) h = (h + 1) & (bigger - 1);
            p[h] = at[i];
        }
        free((void*)at);
        at = p; size = bigger;
    }
};

/* ---- the engine's side ---- */
extern const pc_phys_host* g_host;      /* 0: this engine has none: every path below is off */
struct Switches { bool step, tree, sleep, solver, queries, clock, stats, piles, check, share, seconds, floor; };
extern Switches g_on;
/* main_thread.cpp's install(), once. check: the PS3 versions are being compared, all off; the others: whether the rows of
 * kGroups that call in here are on (1, 10, 70, 72) */
void pc_physics_install(bool check, bool boxes, bool step, bool queries, bool solver);

/* ---- numbers for the [phys-pc] line ---- */
struct Counts {
    uint64_t steps, bodies, looked, kept, contactsNew, changedStamps, missedWakes, sweeps, neighbours;
    uint64_t builds, dirty, inside, moved, treesOpened, treesLeft;
    uint64_t solves, islands, islandsStill, islandsSolved, bodiesInPiles, bodiesCalm, bodiesSolved, contactsSolved, solverRepairs;
    uint64_t missedPiles, givenUp, placed, unstuck, asleep, woken, wokenAlone, debris, together, shared, hung;
    uint64_t queries, queryBatches, queriesDeclined;
    uint64_t large, largeSweeps, largeOpen;                /* piles of more than 76 contacts; their sweeps; not still when those ran out */
    uint64_t warm, late;                                   /* their contacts that began with what they pushed the last time; for which that was too old */
    uint64_t smallSteps;                                   /* the direct solver's, of all smaller ones */
    uint64_t speedsAnew;                                   /* contacts whose speeds were from before their bodies' last push */
    uint32_t contactsMost;                                 /* of a pile */
    uint64_t gameCalls;
    uint64_t checked, checkWrong, checkIn; float checkWorst;   /* PS3_PC_PHYS_CHECK: piles, numbers that are none, piles a contact still goes in (> 5), the worst */
};
extern Counts g_counts;
void count_frame();                     /* once per world tick: prints when it is time */

/* ---- the boxes (pc_physics_boxes.cpp) ---- */
struct ChangedBox { Vec lo, hi; };      /* where a part was and is now (x, y, z) */
extern Array<ChangedBox> g_changed;     /* since the last call of the physics step, which empties it */
extern bool g_changedAll;               /* more than the list tells: look at every body */
/* 0x29C23C after the query drain; false: nothing done, the full build has to run */
bool boxes_build(ppu_context* c, Addr physics);
/* a part's own box (x, y, z), without the margin; false: not known (the leaf's box is then the one to use) */
bool boxes_exact(Addr part, Vec& lo, Vec& hi);
void boxes_part_removed(Addr part);     /* 0x292178, before the game takes it off its tree */

/* ---- the physics step (pc_physics_step.cpp) ---- */
bool step_run(ppu_context* c);          /* 0x4B902C; false: not this time (nothing changed) */
void step_forget();                     /* every body is looked at again */

/* ---- the piles (pc_physics_islands.cpp) ---- */
bool islands_run(ppu_context* c);       /* 0x4BB070; false: not this time (nothing changed) */
void islands_touched(Addr body);        /* its contacts changed, or something moved it: its pile is looked at again */

/* ---- the queries (pc_physics_queries.cpp) ---- */
/* 1: taken into the batch (no job has to be made). record..: as 0x298FF4 made them */
bool queries_take(Addr record, Addr segments, uint32_t segmentBytes, Addr program, uint32_t programBytes);
void queries_finish();                  /* every query taken so far has its answer when this returns */

/* ---- the steps (pc_physics_clock.cpp) ---- */
uint32_t clock_serial(Addr object);     /* the count of its updates; 0: not known (it may have been updated) */
void clock_together(const Addr* objects, uint32_t n, bool loose);      /* these touch: they get the same steps from here on. loose: all are loose things */
void clock_frame();                     /* once a frame, after its updates; what Cole touches is updated with him */

/* ---- waits by the game's clock (g_on.seconds) ---- */
/* 0x89610 counts the world's time in 1440ths of a second and carries what is left over: no step is too small for it. It stands
 * in a pause. due 0 = now; a due time further off than `most` is from before the clock was set back: it is over, too */
static const uint32_t kTicks = 1440;
PC_INLINE uint32_t ticksNow() { return load32(0x00A2C504); }
PC_INLINE bool waitsStill(uint32_t due, uint32_t now, uint32_t most) { return due - now - 1u < most; }
/* a quiet body's turn: after 1 to 1.35 s, each at its own time */
static const uint32_t kTurnMost = 2 * kTicks;
PC_INLINE uint32_t turnOf(Addr body, uint32_t now) { return now + kTicks + 8u * ((body >> 4) & 63u); }

/* ---- small ones ---- */
PC_INLINE uint16_t half(Addr a) { uint16_t v; memcpy(&v, vm_base + a, 2); return __builtin_bswap16(v); }
PC_INLINE uint64_t mix(uint64_t h, uint64_t v) { h = (h ^ v) * 0x9E3779B97F4A7C15ull; return h ^ (h >> 29); }
/* x, y, z of two boxes meet (touching counts) */
PC_INLINE bool boxesMeet(Vec lo1, Vec hi1, Vec lo2, Vec hi2)
{
    return (_mm_movemask_ps(_mm_or_ps(_mm_cmpgt_ps(lo1, hi2), _mm_cmpgt_ps(lo2, hi1))) & 7) == 0;
}
PC_INLINE bool finite3(Vec v)
{
    return (_mm_movemask_ps(_mm_cmplt_ps(absolute(v), _mm_set1_ps(3.0e38f))) & 7) == 7;   /* (a NaN compares false) */
}

}   /* namespace phys */
}   /* namespace game */
