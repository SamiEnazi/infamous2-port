/* S4a group 80 PS3_PC_GROUNDQUERY: where a character stands, 0x28859C and its three callers, as PC code with a grid
 * (characters_s4a.h says what the game does and what is different here).
 *
 * With PS3_PC_SPACE_GROUND (the default) the layers' cells are the world service's, kept until the layer changes
 * (space_world.cpp), and the polygon and its height are PC code too (ground_mesh.h): no game call is left here. The grid
 * below, made every tick, and the two game calls are what runs without it.
 *
 * The game's arithmetic, kept: the point in hex axes is two fused multiply-adds per lane, as the game's vmaddfp
 * (fusedMulAdd: FMA3, or the product exact in double), the boxes' test is the vector unit's compare with tiny numbers
 * as 0 (VSCR NJ, the PS3's mode; the game's own form without it), the trees' leaf is the walk of small_leaves.cpp's
 * 0x4D8F60 (a copy: a read-only leaf of S0's list), the handle lookup the one of runtime_leaves.cpp's 0x4E84D4 (a
 * copy). The tracker 0x285E10 (keep the smallest point.z - surface.z above -1, else the largest) and the height
 * difference (vsubfp, NJ) as the game computes them. Only ints leave here (layer, leaf, mesh, triangle list).
 *
 * The grid is a filter and nothing else: a mesh is in every cell its box (lanes 0 and 2, NJ applied) reaches, the
 * cells come from one monotonic map of a number to a cell (clamped at both ends, so unbounded boxes are in the edge
 * cells), and the point's cell uses the same map. A box that holds the point is in the point's cell, so the meshes
 * the grid leaves out are ones whose test fails; the ones it gives are tested by the game's test in the layer's order.
 * A box with a NaN, or min > max, can hold no point and is in no cell. A point with a NaN fails every test. */
#include <stdio.h>
#include <stdlib.h>

#include "characters_s4a.h"
#include "ground_mesh.h"
#include "space_world.h"
#include "trail.h"

namespace game {
namespace {

using namespace ground;             /* ground_mesh.h: a mesh's box, polygon and height, the tree's leaf, the handles */

/* the game's addresses (v1.04; the function's TOC word r30 = [r2 - 0x7C1C] = 0x9B0798, fixed for the main module) */
const Addr kR30 = 0x009B0798;
const Addr kPoolAt = 0x009A87A8;          /* [r30 - 0x7FF0] -> the meshes' record pool (0x4E84D4's r3) */
const Addr kAboveAt = 0x009A8798;         /* [r30 - 0x8000] float -1: 0x285E10's split, above / below */
const Addr kNearestAt = 0x009A8808;       /* [r30 - 0x7F90] float FLT_MAX: the "above" tracker's start */
const Addr kFarthestAt = 0x009A8814;      /* [r30 - 0x7F84] float -FLT_MAX: the "below" tracker's start */
const Addr kHexAt = 0x009A87D0;           /* [r30 - 0x7FC8] float 0.866 (sqrt 3 / 2) */
const Addr kRadiusAt = 0x009A87F8;        /* [r30 - 0x7FA0] -> float 1: 0x288EA8's tree radius */
const Addr kTicksAt = 0x00A2C504;         /* the game clock's ticks (1440 a second) */
enum : uint32_t {
    kSphereCast = 0x0028859C, kTriList = 0x00287B5C, kHeight = 0x002881C4,
    kRetTriList = 0x0028897C, kRetHeight = 0x0028899C, kRetCast = 0x00288B8C,
};
const uint32_t kNJ = 0x00010000u;          /* VSCR NJ */

int s_ready;                               /* 1 the v1.04 code it was written for, -1 another */
bool ready(const ppu_context* c)
{
    if (__builtin_expect(s_ready > 0, 1)) return true;
    if (s_ready < 0) return false;
    const bool same = load32((Addr)c->gpr[2] - 0x7C1C) == kR30 && load32(kSphereCast) == 0x38000120u && load32(0x002887E4) == 0x4825FCF1u
                      && load32(0x00288978) == 0x4BFFF1E5u && load32(0x00288998) == 0x4BFFF82Du && load32(0x00288790) == 0x482507D1u
                      && load32(0x002889C8) == 0x4BFFD449u && load32(0x00288B40) == 0xF821FF71u && load32(0x00288EA8) == 0xF821FF61u
                      && load32(0x00288BD4) == 0xF821FF71u && load32(kAboveAt) == 0xBF800000u && load32(kHexAt) == 0x3F5DB3D7u;
    s_ready = same ? 1 : -1;
    if (!same) fprintf(stderr, "[s4a] PS3_PC_GROUNDQUERY: not the v1.04 code it was written for, the game's functions run\n");
    return same;
}

PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress); }

/* ---- the counts (machine-independent: they say how much of the PS3's work is left out); PS3_PC_S4A_STATS=1 prints
 * them every 131072 queries ---- */
const bool s_stats = [] { const char* e = getenv("PS3_PC_S4A_STATS"); return e && *e && *e != '0'; }();
struct Counts {
    uint64_t queries, layers, meshesInLayers, meshesTested, boxesHeld, hits, grids, gridLayers, linearLayers, toGame, oneLayer;
} s_n;

/* ---- the grid of a layer ---- */
enum { kMaxMeshes = 1024, kMaxSide = 32, kMaxItems = 8192, kSlots = 32, kGridFrom = 8 };
struct Grid {
    Addr layer, list;
    int32_t n;
    uint32_t tick;
    bool linear;                               /* no grid for this layer: every mesh is asked */
    int side0, side2;
    float lo0, hi0, lo2, hi2, scale0, scale2;
    uint8_t handles[4 * kMaxMeshes];           /* the guest's handle words as they were (raw) */
    uint16_t start[kMaxSide * kMaxSide + 1];
    uint16_t items[kMaxItems];
};
Grid* s_grids;                                 /* kSlots of them, main thread only */

PC_INLINE int cellOf(float v, float lo, float hi, float scale, int side)
{
    if (!(v > lo)) return 0;                   /* (NaN never gets here: the caller drops it) */
    if (!(v < hi)) return side - 1;
    const int k = (int)((v - lo) * scale);
    return k < side - 1 ? k : side - 1;
}

void build(Grid& g, Addr layer, Addr list, int32_t n, uint32_t tick, Addr pool, bool njOn)
{
    g.layer = layer; g.list = load32(list); g.n = n; g.tick = tick; g.linear = true;
    memcpy(g.handles, vm_base + g.list, 4u * (uint32_t)n);
    s_n.grids++;
    struct Box { uint16_t j; float lo0, hi0, lo2, hi2; };
    static Box boxes[kMaxMeshes];
    int m = 0;
    float lo0 = 0, hi0 = 0, lo2 = 0, hi2 = 0;
    bool any = false;
    for (int32_t j = 0; j < n; j++) {
        const uint32_t h = load32(g.list + 4u * (uint32_t)j);
        if (h == 0xFFFFFFFFu) continue;
        const Addr mesh = load32(recordOf(pool, h) + 4);
        if (!mesh) continue;
        Vec bl, bh;
        boxOf(mesh, njOn, &bl, &bh);
        if (_mm_movemask_ps(_mm_or_ps(_mm_cmpunord_ps(bl, bl), _mm_cmpunord_ps(bh, bh)))) continue;   /* holds no point */
        float l[4], u[4];
        _mm_storeu_ps(l, bl); _mm_storeu_ps(u, bh);
        if (l[0] > u[0] || l[1] > u[1] || l[2] > u[2] || l[3] > u[3]) continue;                       /* holds no point */
        boxes[m++] = Box{(uint16_t)j, l[0], u[0], l[2], u[2]};
        const float f[4] = {l[0], u[0], l[2], u[2]};
        for (int k = 0; k < 4; k++) if (!__builtin_isfinite(f[k])) goto unbounded;
        if (!any) { lo0 = l[0]; hi0 = u[0]; lo2 = l[2]; hi2 = u[2]; any = true; }
        else { lo0 = l[0] < lo0 ? l[0] : lo0; hi0 = u[0] > hi0 ? u[0] : hi0; lo2 = l[2] < lo2 ? l[2] : lo2; hi2 = u[2] > hi2 ? u[2] : hi2; }
    unbounded:;
    }
    int side = 1;
    while ((side + 1) * (side + 1) <= m && side < kMaxSide) side++;
    g.side0 = (any && hi0 > lo0) ? side : 1;
    g.side2 = (any && hi2 > lo2) ? side : 1;
    g.lo0 = lo0; g.hi0 = hi0; g.lo2 = lo2; g.hi2 = hi2;
    g.scale0 = g.side0 > 1 ? (float)g.side0 / (hi0 - lo0) : 0.0f;
    g.scale2 = g.side2 > 1 ? (float)g.side2 / (hi2 - lo2) : 0.0f;
    if (!(g.scale0 == g.scale0) || !(g.scale2 == g.scale2) || g.scale0 > 3.0e38f || g.scale2 > 3.0e38f) return;   /* (a span too small or too large: no grid) */
    /* the cells each box reaches; two passes: count, then place (in the layer's order) */
    const int cells = g.side0 * g.side2;
    uint32_t count[kMaxSide * kMaxSide + 1] = {};
    uint32_t total = 0;
    for (int b = 0; b < m; b++) {
        const int a0 = cellOf(boxes[b].lo0, lo0, hi0, g.scale0, g.side0), a1 = cellOf(boxes[b].hi0, lo0, hi0, g.scale0, g.side0);
        const int c0 = cellOf(boxes[b].lo2, lo2, hi2, g.scale2, g.side2), c1 = cellOf(boxes[b].hi2, lo2, hi2, g.scale2, g.side2);
        for (int y = c0; y <= c1; y++)
            for (int x = a0; x <= a1; x++) count[y * g.side0 + x]++;
        total += (uint32_t)(a1 - a0 + 1) * (uint32_t)(c1 - c0 + 1);
        if (total > kMaxItems) return;
    }
    uint32_t at = 0;
    for (int k = 0; k < cells; k++) { g.start[k] = (uint16_t)at; at += count[k]; count[k] = g.start[k]; }
    g.start[cells] = (uint16_t)at;
    for (int b = 0; b < m; b++) {
        const int a0 = cellOf(boxes[b].lo0, lo0, hi0, g.scale0, g.side0), a1 = cellOf(boxes[b].hi0, lo0, hi0, g.scale0, g.side0);
        const int c0 = cellOf(boxes[b].lo2, lo2, hi2, g.scale2, g.side2), c1 = cellOf(boxes[b].hi2, lo2, hi2, g.scale2, g.side2);
        for (int y = c0; y <= c1; y++)
            for (int x = a0; x <= a1; x++) g.items[count[y * g.side0 + x]++] = boxes[b].j;
    }
    g.linear = false;
    s_n.gridLayers++;
}

/* the grid of this layer as it is now (main thread), or 0: ask every mesh */
Grid* gridOf(const ppu_context* c, Addr layer, Addr list, int32_t n, Addr pool, bool njOn)
{
    if (n < kGridFrom || n > kMaxMeshes || !mainThread(c)) return 0;
    if (!s_grids && !(s_grids = (Grid*)calloc(kSlots, sizeof(Grid)))) return 0;
    Grid& g = s_grids[(layer >> 3) * 2654435761u >> 27];
    const uint32_t tick = load32(kTicksAt);
    const Addr array = load32(list);
    if (g.layer != layer || g.tick != tick || g.list != array || g.n != n || memcmp(g.handles, vm_base + array, 4u * (uint32_t)n))
        build(g, layer, list, n, tick, pool, njOn);
    return g.linear ? 0 : &g;
}

struct Track { float d; int32_t layer, leaf; uint32_t mesh, tri; };
struct Result { int32_t layer, leaf; uint32_t mesh, tri; };

/* 0x285E10: (point.z - surface.z) above -1: the smallest; else the largest. NaN: neither. */
PC_INLINE void track(Track* above, Track* below, float split, float d, int32_t layer, int32_t leaf, uint32_t mesh, uint32_t tri)
{
    if (d > split) { if (above->d > d) *above = Track{d, layer, leaf, mesh, tri}; }
    else if (below->d < d) *below = Track{d, layer, leaf, mesh, tri};
}

/* The query. c: the real context (r1 the caller's stack, r2 the TOC) for the calls of 0x287B5C / 0x2881C4.
 * point: the vector register's 16 bytes (v3 of 0x28859C; a copy: 0x287B5C leaves its own point in v3). false: a layer
 * needs the game's fallback (nothing written). */
struct Raw16 { uint8_t b[16]; };            /* a vector register's bytes as the context keeps them */
PC_INLINE Raw16 rawOf(const ppu_context* c, int v) { Raw16 r; memcpy(&r, &c->vr[v], 16); return r; }

bool cast(ppu_context* c, Addr obj, float radius, const Raw16 point, Result* out)
{
    const bool njOn = (c->vscr & kNJ) != 0;
    Vec p;
    memcpy(&p, point.b, 16);
    p = _mm_castsi128_ps(swapWords(_mm_castps_si128(p)));
    const float px = first(p), py = first(lane<1>(p)), pz = first(lane<2>(p));
    const bool kept = space_on(kSpaceGround);                                /* off: the grid made each tick, the game's polygon and height */
    const Vec at = onHexAxes(p, loadFloat(kHexAt), njOn);                    /* the point on the boxes' axes, lane 3: z */
    const bool noPoint = _mm_movemask_ps(_mm_cmpunord_ps(at, at)) != 0;     /* a NaN lane: no box holds it */
    const float a0 = first(at), a2 = first(lane<2>(at));
    /* the height difference 0x28859C computes: vsubfp(point, surface), lane 2 */
    const float split = loadFloat(kAboveAt);
    Track above{loadFloat(kNearestAt), -1, -1, 0, 0}, below{loadFloat(kFarthestAt), -1, -1, 0, 0};
    const Addr pool = load32(kPoolAt);
    const int32_t none = (int32_t)((load32(obj + 0x34) - load32(obj + 0x30)) | 0xFFFF8000u);
    if (++s_n.queries && s_stats && (s_n.queries & 0x1FFFF) == 0) s4a_report();
    for (int32_t i = 0; (int32_t)load32(obj + 4) > i; i++) {
        const Addr layer = load32(obj) + 0x38u * (uint32_t)i;
        const int32_t leaf = leafOfPoint(load32(layer), radius, px, py);
        const Addr list = layer + 0x28;
        const int32_t n = (int32_t)load32(list + 4);
        s_n.layers++;
        bool hit = false;
        if (n > 0) {
            s_n.meshesInLayers += (uint64_t)n;
            const Addr array = load32(list);
            if (kept) {                                                      /* the layer's kept cells, the polygon and height as PC code */
                auto ask = [&](uint32_t j) {
                    const uint32_t handle = load32(array + 4u * j);
                    if (handle == 0xFFFFFFFFu) return;
                    const Addr mesh = load32(recordOf(pool, handle) + 4);
                    if (!mesh) return;
                    s_n.meshesTested++;
                    if (!boxHolds(mesh, at, njOn)) return;
                    s_n.boxesHeld++;
                    const Addr tri = polygonAt(mesh, p);
                    if (!tri) return;
                    hit = true;
                    s_n.hits++;
                    float z;
                    if (heightAt(mesh, tri, p, &z)) track(&above, &below, split, pz - z, i, leaf, mesh, tri);
                };
                const BoxGrid* cells = noPoint ? 0 : space_ground(c, array, n, true);
                if (cells) cells->at(a0, a2, ask);
                else if (!noPoint) { s_n.linearLayers++; for (uint32_t j = 0; j < (uint32_t)n; j++) ask(j); }
            }
            const Grid* g = noPoint || kept ? 0 : gridOf(c, layer, list, n, pool, njOn);
            const uint16_t* item = 0;
            uint32_t k = 0, end = noPoint || kept ? 0 : (uint32_t)n;
            if (g) {
                const int cell = cellOf(a2, g->lo2, g->hi2, g->scale2, g->side2) * g->side0 + cellOf(a0, g->lo0, g->hi0, g->scale0, g->side0);
                item = g->items; k = g->start[cell]; end = g->start[cell + 1];
            } else if (!noPoint && !kept) s_n.linearLayers++;
            for (; k < end; k++) {
                const uint32_t j = item ? item[k] : k;
                const uint32_t handle = load32(array + 4u * j);
                if (handle == 0xFFFFFFFFu) continue;
                const Addr mesh = load32(recordOf(pool, handle) + 4);
                if (!mesh) continue;
                s_n.meshesTested++;
                Vec lo, hi;
                boxOf(mesh, njOn, &lo, &hi);
                if (!allGE(at, lo) || !allGE(hi, at)) continue;
                s_n.boxesHeld++;
                c->gpr[3] = mesh;
                memcpy(&c->vr[2], point.b, 16);
                callGame(c, kTriList, kRetTriList);
                const Addr tri = (uint32_t)c->gpr[3];
                if (!tri) continue;
                c->gpr[3] = mesh; c->gpr[7] = tri;
                memcpy(&c->vr[2], point.b, 16);
                callGame(c, kHeight, kRetHeight);
                const Vec surface = argVec(c, 2);
                const float d = first(lane<2>(nj(sub(nj(p, njOn), nj(surface, njOn)), njOn)));
                hit = true;
                s_n.hits++;
                track(&above, &below, split, d, i, leaf, mesh, tri);
            }
        }
        if (hit || leaf == none) continue;
        if (n > 0) { s_n.toGame++; return false; }                          /* the nearest-point fallback: the game's */
        const float d = first(lane<2>(nj(nj(p, njOn), njOn)));               /* point - 0 */
        track(&above, &below, split, d, i, leaf, 0, 0);
    }
    const Track& s = above.layer == -1 ? below : above;
    *out = Result{s.layer, s.leaf, s.mesh, s.tri};
    return true;
}

__thread int s_gameOnly;                       /* > 0: 0x28859C's hook steps aside (the game's version is wanted) */
bool s_checkMode;                              /* the check: the wrappers ask the game's 0x28859C, whose hook checks */

/* 0x28859C as the game runs it, from a wrapper: r3 obj, v2 radius, v3 point already in c */
void castByGame(ppu_context* c, Addr obj, Result* out)
{
    StackFrame f(c, 0x20);
    const Addr room = f.room();
    const uint32_t zeros[8] = {};
    storeWords(room, zeros, 8);
    store32(room + 4, room + 0x18);            /* the 9th and 10th argument words (the caller's r1 + 0x74 / + 0x7C) */
    store32(room + 0xC, room + 0x1C);
    c->gpr[3] = obj; c->gpr[7] = 0; c->gpr[8] = room + 0x10; c->gpr[9] = room + 0x10; c->gpr[10] = room + 0x14;
    if (!s_checkMode) s_gameOnly++;            /* (in check mode the hook is the check: it runs both) */
    callGame(c, kSphereCast, kRetCast);
    if (!s_checkMode) s_gameOnly--;
    *out = Result{(int32_t)load32(room + 0x10), (int32_t)load32(room + 0x14), load32(room + 0x18), load32(room + 0x1C)};
}
/* a wrapper's query: r3 obj, v2 radius, v3 point in c */
void query(ppu_context* c, Addr obj, Result* out)
{
    if (!s_checkMode && ready(c)) {
        const ppu_context entry = *c;
        if (cast(c, obj, first(argVec(c, 2)), rawOf(c, 3), out)) return;
        *c = entry;
    }
    castByGame(c, obj, out);
}

}   /* namespace */

/* 0x28859C (r3 obj, v2 radius, v3 point, r9 / r10 -> the layer / leaf, the caller's r1 + 0x74 / + 0x7C -> mesh /
 * triangle list; each written when not 0) */
namespace {
bool sphereCast(ppu_context* c)
{
    const Addr outLayer = argInt(c, 9), outLeaf = argInt(c, 10), outMesh = load32((Addr)c->gpr[1] + 0x74), outTri = load32((Addr)c->gpr[1] + 0x7C);
    const ppu_context entry = *c;
    Result r;
    if (!cast(c, argInt(c, 3), first(argVec(c, 2)), rawOf(c, 3), &r)) { *c = entry; return false; }
    if (outLayer) store32(outLayer, (uint32_t)r.layer);
    if (outLeaf) store32(outLeaf, (uint32_t)r.leaf);
    if (outMesh) store32(outMesh, r.mesh);
    if (outTri) store32(outTri, r.tri);
    return true;
}
}   /* namespace */
bool ground_sphere_cast(ppu_context* c) { return !s_gameOnly && ready(c) && sphereCast(c); }

/* 0x288B40 (r3 obj, v2 radius, v3 point, r9 -> layer, r10 -> leaf): one layer = the tree's leaf only (layer -1) */
void ground_query_dispatch(ppu_context* c)
{
    const Addr obj = argInt(c, 3), outLayer = argInt(c, 9), outLeaf = argInt(c, 10);
    if ((int32_t)load32(obj + 4) == 1) {
        s_n.oneLayer++;
        if (outLayer) store32(outLayer, 0xFFFFFFFFu);
        if (outLeaf) {
            const int32_t leaf = leafOfPoint(load32(load32(obj)), first(argVec(c, 2)), first(argVec(c, 3)), first(lane<1>(argVec(c, 3))));
            store32(outLeaf, (uint32_t)leaf);
            returnInt(c, leaf);
        }
        return;
    }
    Result r;
    query(c, obj, &r);
    if (outLayer) store32(outLayer, (uint32_t)r.layer);
    if (outLeaf) store32(outLeaf, (uint32_t)r.leaf);
}

/* 0x288EA8 (r3 obj, v2 point) -> r3 the layer (-1 none); the radius is [[r30 - 0x7FA0]] */
void ground_query_layer(ppu_context* c)
{
    const Addr obj = argInt(c, 3);
    memcpy(&c->vr[3], &c->vr[2], 16);
    returnVec(c, splat(loadFloat(load32(kRadiusAt))));
    int32_t layer = -1;
    if ((int32_t)load32(obj + 4) == 1) s_n.oneLayer++;
    else { Result r; query(c, obj, &r); layer = r.layer; }
    returnInt(c, layer);
}

/* 0x288BD4 (r3 obj, v2 radius, v3 point) -> r3 the leaf */
void ground_query_leaf(ppu_context* c)
{
    const Addr obj = argInt(c, 3);
    int32_t leaf;
    if ((int32_t)load32(obj + 4) == 1) {
        s_n.oneLayer++;
        leaf = leafOfPoint(load32(load32(obj)), first(argVec(c, 2)), first(argVec(c, 3)), first(lane<1>(argVec(c, 3))));
    } else { Result r; query(c, obj, &r); leaf = r.leaf; }
    returnInt(c, leaf);
}

void s4a_ground_check_mode(bool on) { s_checkMode = on; }

/* ---- the check: the game's 0x28859C, then the PC version on the same input; their four words compared ---- */
namespace {
struct CheckCounts { uint64_t calls, compared, differ, toGame; } s_ck;
}
void ground_sphere_cast_check(ppu_context* c, ppu_hook_body body)
{
    const Addr out[4] = {argInt(c, 9), argInt(c, 10), load32((Addr)c->gpr[1] + 0x74), load32((Addr)c->gpr[1] + 0x7C)};
    uint32_t before[4] = {}, game[4] = {};
    for (int k = 0; k < 4; k++) if (out[k]) before[k] = load32(out[k]);
    const ppu_context entry = *c;
    runBody(c, body);
    for (int k = 0; k < 4; k++) if (out[k]) { game[k] = load32(out[k]); store32(out[k], before[k]); }
    s_ck.calls++;
    *c = entry;                                 /* the real context, as it was (game_memory.h: check passes) */
    if (!ready(c) || !sphereCast(c)) {         /* left to the game (the fallback): its result again */
        s_ck.toGame++;
        *c = entry;
        s_gameOnly++;
        runBody(c, body);
        s_gameOnly--;
        return;
    }
    s_ck.compared++;
    bool same = true;
    for (int k = 0; k < 4; k++) if (out[k] && load32(out[k]) != game[k]) same = false;
    if (!same && s_ck.differ++ < 12)
        fprintf(stderr, "[s4a-check] ground query obj %08X point (%g %g %g): game layer %d leaf %d mesh %08X tri %08X, PC %d %d %08X %08X\n",
                argInt(&entry, 3), first(argVec(&entry, 3)), first(lane<1>(argVec(&entry, 3))), first(lane<2>(argVec(&entry, 3))),
                (int32_t)game[0], (int32_t)game[1], game[2], game[3], out[0] ? (int32_t)load32(out[0]) : 0, out[1] ? (int32_t)load32(out[1]) : 0,
                out[2] ? load32(out[2]) : 0, out[3] ? load32(out[3]) : 0);
    if ((s_ck.calls & 0x3FFF) == 0) s4a_report();
}

void s4a_ground_report()
{
    if (s_ck.calls)
        fprintf(stderr, "[s4a-check] ground query: %llu calls, %llu compared, %llu not the same, %llu left to the game\n", (unsigned long long)s_ck.calls,
                (unsigned long long)s_ck.compared, (unsigned long long)s_ck.differ, (unsigned long long)s_ck.toGame);
    if (s_n.queries)
        fprintf(stderr, "[s4a] ground query: %llu queries, %llu layers (%llu one-layer objects), meshes in them %llu (the PS3 asks each), asked here %llu,"
                        " boxes held %llu, hits %llu; grids made %llu (%llu with cells), layers asked whole %llu, left to the game %llu\n",
                (unsigned long long)s_n.queries, (unsigned long long)s_n.layers, (unsigned long long)s_n.oneLayer, (unsigned long long)s_n.meshesInLayers,
                (unsigned long long)s_n.meshesTested, (unsigned long long)s_n.boxesHeld, (unsigned long long)s_n.hits, (unsigned long long)s_n.grids,
                (unsigned long long)s_n.gridLayers, (unsigned long long)s_n.linearLayers, (unsigned long long)s_n.toGame);
}

}   /* namespace game */
