/* The contact solver on host arrays (pc_physics.h; the game's: 0x4B9FCC and what it calls).
 *
 * One pile of bodies and its contacts in, what every body has to move or gain out. No game memory, no game calls, no
 * state between calls: any number of piles may be solved at the same time. Plain SSE4.1.
 *
 * What the game does and this does too: contacts are taken one at a time, the most violated first (of the lowest
 * priority), into a set whose forces are found together so that none of them moves into its contact; a contact that
 * would have to pull leaves the set again; one that makes the set singular is given up. Then every contact that pushes
 * gets a friction contact against its sliding direction, and the same goes on with those.
 * What is done differently: the set's matrix is symmetric, so its factors (L D Lt) grow by a row when a contact joins,
 * where the game factored the whole matrix again for each step (n^3 for each of n steps; here n^2); the random choices
 * come from a generator of the pile's own; and every input is bounded, so nothing here divides by zero. */
#pragma once
#include <stdint.h>
#include <smmintrin.h>

namespace game {
namespace phys {

struct SolveBody {
    __m128 center;                      /* of mass, in the world */
    __m128 turn[3];                     /* the inverse inertia in the world, by columns; zero: it does not turn */
    float push;                         /* 1 / mass; 0: it is not moved by this pile */
    float mass;
};
struct SolveContact {
    __m128 point[2], normal, relative;  /* normal: pushes body 0; relative: point velocity of 0 less that of 1 */
    float separation, friction, restitution;
    float lessMass;                     /* the lighter side's */
    int32_t priority;
    uint32_t flags;                     /* 1 rest, 2 impact, 4 too deep; kSolveLoose */
    int32_t body[2];                    /* in the pile's bodies, -1: not moved */
};
struct SolveResult { __m128 linear, angular; };

enum { kSolveRest = 1, kSolveImpact = 2, kSolveDeep = 4,
       kSolveLoose = 0x100 };           /* of a contact: neither side is the world or something that moves by itself. With a side that this pile does
                                         * not move (a body of a lower rank, solved before it) it yields to the others of its priority */
inline bool yields(const SolveContact& c) { return (c.flags & kSolveLoose) && (c.body[0] < 0 || c.body[1] < 0); }
struct Pile {
    const SolveBody* bodies;
    const SolveContact* contacts;
    SolveResult* places;                /* one a body: how far it moves out of the others (kSolveDeep) */
    SolveResult* speeds;                /* one a body: the velocity it gains (kSolveRest, kSolveImpact) */
    float* left;                        /* one a contact: what is left of it after kSolveDeep (< -5: `stuck`) */
    void* room;                         /* solve_room(contacts) bytes (a multiple of 16), 16-aligned */
    uint32_t bodyCount, contactCount;
    uint32_t flags;                     /* what it needs: kSolveRest, or kSolveImpact and / or kSolveDeep */
    uint32_t seed;
    bool stuck;                         /* out: a contact stays too deep; the speeds are not solved then */
    uint32_t steps, givenUp;            /* out, for the counters */
    __m128* pushes;                     /* 0, or one a contact (solve_large): what it pushed with, x y z along the surface, w along the
                                         * normal. In: where to start from (zero: nothing known). Out: this time's */
    bool accept;                        /* solve_large: a contact that stays too deep is left so, `stuck` is not said */
    float reach;                        /* how far a correction moves a body that nothing but loose things push (cm). 0: as in the game, without a
                                         * limit, and a mass ratio above 100 is a contradiction (stuck) */
};
/* The direct solver: exact, n^2 a step and about a step a contact: the small piles (as many contacts as the game took). */
uint32_t solve_room(uint32_t contacts);
void solve_pile(Pile& p);
/* The iterative one (pc_physics_pile.cpp): any number of contacts together, a bounded number of sweeps over them. The game had
 * none: it cut a large pile into halves by weight and solved them one after the other, each as if the ones before were
 * walls, so what lay under something heavy was pressed into the floor. */
uint32_t solve_large_room(uint32_t contacts, uint32_t bodies);
void solve_large(Pile& p);
/* the check (PS3_PC_PHYS_CHECK): how fast, or how deep, a contact still goes in when these gains are applied; 0: none does.
 * wrong: numbers that are none. places: the gains are p.places, else p.speeds */
float solve_check(const Pile& p, bool places, uint32_t& wrong);

}   /* namespace phys */
}   /* namespace game */
