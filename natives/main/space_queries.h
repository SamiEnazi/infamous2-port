/* What a character asks the world on his way and about what he sees, as PC code (track C1b). space_contact.cpp and
 * space_sight.cpp; the hooks and the switches are space_world.cpp's (space_world.h says what each is for).
 *
 *   Filter            the game's question object: who asks, in which region, which layers count (made by 0x269774)
 *   ground_under()    0x280F18 / 0x2807E0: the place a character can really stand at near a point: on a ground mesh or in his
 *                     region's outline, and outside the things that stand about
 *   way_to()          0x1DBA0C with 0x266898: the point of a character's path that is nearest to a place, and how far
 *   sweep()           0x285CC4 / 0x690CF4: the free parts of the straight way from a to b (region's floor plan minus things)
 *   sees()            0x278800: the same with the usual settings; the answers the world clock keeps
 *
 * All of it works on the PC's stack: no scratch memory of the game, any thread. Only a question object, or a leaf object, of
 * a kind this code doesn't know is asked by a call of its method. */
#pragma once
#include "game_memory.h"
#include "ground_mesh.h"

namespace game {
namespace space {

/* the original leaves with its caller's link register */
struct KeepLink {
    ppu_context* c;
    uint64_t lr;
    explicit KeepLink(ppu_context* ctx) : c(ctx), lr(ctx->lr) {}
    ~KeepLink() { c->lr = lr; }
};
PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress); }

/* ---- space_world.cpp ---- */
struct GroundHit { bool asked; Addr polygon; float z; };     /* asked: polygon and z (its height there) are known */
Addr ground_at(const ppu_context* c, Addr world, Vec p, int32_t region, uint32_t mask, GroundHit* hit);
uint32_t ground_changes();                                   /* another number = a ground mesh came, went or moved */

/* ---- the question object ---- */
enum : Addr {
    kUsualFilter = 0x00942788,                               /* +4 region (-1 any), +8 himself, +0xC byte: nothing counts, +0x10 Reach */
    kNothingFilter = 0x0093DF80,                             /* no thing counts; +4 Reach */
    kUsualReach = 0x00A7EE50,                                /* [0x9A851C]: the Reach without a question object */
    kMeshes = 0x00A78550,                                    /* the ground meshes' record pool */
    kNav = 0x00A3C8F0,                                       /* [0x9A8504]: +0 the first floor plan, +0x4C / +0x50 them by region, +0x5C the outlines (64 bytes) */
};
struct Reach { float down, up; int32_t kind; Addr extra; };  /* how far a body reaches below and above its place, its size class */

PC_INLINE uint32_t layerBit(int32_t kind) { return (uint32_t)kind <= 3 ? 1u << kind : 0; }
/* how wide a thing's edge is for a body of this class (0x9D8790: 0, 30, 150, 300, 1000 by class + 1) */
PC_INLINE float marginOf(int32_t kind)
{
    static const float margin[5] = {0.0f, 30.0f, 150.0f, 300.0f, 1000.0f};
    return kind >= -1 && kind <= 3 ? margin[kind + 1] : 0.0f;
}

struct Filter {
    Addr at, methods;                                        /* 0 = no question object: every thing counts */
    explicit Filter(Addr object) : at(object), methods(object ? load32(object) : 0) {}
    Reach reach(ppu_context* c) const;
    bool things(ppu_context* c) const;                       /* do things stand in the way at all? */
    bool counts(ppu_context* c, Addr thing) const;           /* does this one? */
};

/* a thing that stands about (a car, a character standing, a bin): +0 / +0x10 its box, +0x24 not -1: in use, +0x28 how many corners,
 * +0x2C them (x, y), +0x30 its region, +0x3C its owner (+4 who it is, his +0x130 the size classes he is in the way of), +0x40 its outlines by class, +0x50 which of them are made */
enum : uint32_t { kThingUsed = 0x24, kThingCorners = 0x28, kThingCornersAt = 0x2C, kThingRegion = 0x30, kThingOwner = 0x3C, kThingOutlines = 0x40, kThingMade = 0x50 };

/* the things of one cell (1000 units; the world's table has 64 x 64 and repeats) and one size class: blocks of three, the first one's
 * first places may be empty. each(thing) -> true: go on */
PC_INLINE int32_t cellOf(float v)                            /* (the game keeps 16 bits of it) */
{
    const float k = v * 0.001f;
    if (!(k > -32768.0f)) return -32768;
    if (!(k < 32767.0f)) return 32767;
    const int32_t i = (int32_t)k;
    return i - (k < (float)i);
}
template <class F> static inline void thingsOf(Addr grid, int32_t x, int32_t y, int32_t kind, F&& each)
{
    Addr block = load32(load32(grid + 8) + (uint32_t)((y & 63) + (x & 63) * 64) * 12u + 4u * (uint32_t)kind);
    uint32_t at = 0;
    if (block && !load32(block)) at = load32(block + 4) ? 1 : 2;
    for (uint32_t bound = 0; block && bound < 4096; bound++) {
        const Addr thing = load32(block + 4 * at);
        if (++at == 3) { block = load32(block + 0xC); at = 0; }
        if (!thing || !each(thing)) return;
    }
}

/* ---- space_contact.cpp ---- */
struct Standing { Vec place; Addr mesh, polygon; };
void make_filter(ppu_context* c, Addr filter, Addr entity);                                   /* 0x269774 */
Standing ground_under(ppu_context* c, Addr world, Vec p, int32_t region, Addr filter, Addr hint);
void way_to(ppu_context* c, Addr mover, Vec place, Vec* point, float* distance);
struct PathPoint { Vec at; float distance; int32_t stretch, onArc; };
PathPoint nearest_on_path(Addr path, Vec p);
Addr asker_of(Addr filter);                                                                   /* the entity make_filter made it for; 0 unknown */

/* ---- space_sight.cpp ---- */
/* one end of a free part: t (0..1 of the way), what is there: the kind (0 a line of the floor plan, 1 a thing, -1 nothing: the way's own end)
 * << 16 | the leaf there, the line's node or the thing, and the region << 16 | the piece, or for a thing the edge + how far along */
struct End { float t; uint32_t what; Addr thing; uint32_t where; };
struct Stretch { End from, to; };
/* the leaf object: which leaves of a floor plan are ground (its method is told the region's leaves first), and may the way go on
 * into the next piece */
struct Leaves {
    Addr at;                                                 /* 0: the usual one, not in the game's memory */
    int kind;                                                /* 0 the usual ones, 1 the same but not into the next piece, 2 asked by calls */
    Addr told;                                               /* who keeps the numbers (the object, or the one it hands on to) */
    int32_t from, to;
    explicit Leaves(Addr object);
};
enum { kMostStretches = 32 };
/* start: the piece the way starts in, -1: any. pieces: 0, or the piece at the end of each part -> how many parts (<= limit) */
int sweep(ppu_context* c, Addr grid, Vec from, Vec to, int32_t region, int32_t start, Leaves& leaves, const Filter& filter, const Reach& reach, int32_t limit, Stretch* out, int32_t* pieces);
int sees(ppu_context* c, Addr world, Vec from, Vec to, int32_t region, Addr filter, int32_t limit, Stretch* out);

struct Counts { uint64_t under, underThings, snapped, edges, edgesSkipped, ways, bends, bendsSkipped, sweeps, walks, nodes, things, clipped, sights, sightsAgain, sightsKept, filters; };
extern Counts g_n;

}   /* namespace space */
}   /* namespace game */
