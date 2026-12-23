/* The AI characters' choice of a point of interest, 0x36D168, as PC code (group PS3_PC_AITARGET; map:
 * work/maps/ai-target-pc.md).
 *
 * The game keeps a manager (one object; this is slot 2 of its table 0x947B98) of the world's points of interest
 * (scene nodes; +8 an array of them, +0xC their count) and of the AI characters that choose among them (a list:
 * +0x18 head, +0x1C tail, a character's links at +0x1FA4 next / +0x1FA8 back, +0x20 the count). Once a frame it
 * takes (count + 2) / 3 characters off the head of the list, puts each at the tail and, for one with the component
 * type 420, picks the point it wants now:
 *   - every point's sphere: its place (the node's world place) and reach (+0xD0); a point with a volume (+0xD4) the
 *     place +0xE0 through the volume's world matrix and the matrix's longest axis as the reach (0x4F1038);
 *   - the points whose sphere holds the character's place (0x4AAF28), in the order of the array;
 *   - of those: visible from the character's place (0x483738, a point with a volume), not taken lately (0x3696CC:
 *     a roll of the game's random numbers), not given up more than 2 time units ago (+0x118), room for one more user
 *     (0x368CC4) or the character a user already (0x369188), then the score (0x36C8DC): the largest |score| wins,
 *     a tie (within 0.001) draws a random number (reservoir: the k-th tie replaces with chance 1/k);
 *   - 0x1F2294 makes it the character's point (+0x1FA0) and tells its components.
 * The game tests every chosen character against every point (four at a time): characters / 3 x points a frame.
 *
 * The PC version picks the same points (the same calls of the game in the same order, so the same random numbers
 * and the same writes) but finds the points in reach through a grid of the frame's spheres (two axes, the two with
 * the largest spread): a character looks at one cell (+ the few spheres too large for the grid), then the exact test
 * of the game's arithmetic (its rounding, its fused multiply-adds, VSCR NJ). The grid is the world's (space_things(),
 * space_world.h: kept from frame to frame, only a point that moved, came or went is put anew); with PS3_PC_SPACE_TARGETS=0
 * one of its own, made anew every frame. Data in host order; the guest list,
 * the iterators' fix-up 0x6B0FF0, 0x3696CC / 0x368CC4 / 0x369188, the random numbers 0x4F2BC4 and the sphere
 * 0x4F1038 as PC code; the type getter (vtable +0x10) read from its code when it is the usual 5-instruction leaf.
 * Still the game's: the allocator's block push / pop (2 a frame), the visibility test, the score, the target's set
 * (each at most once per point in reach of a chosen character), the random table's refill (once per 256 numbers).
 *
 * PS3_PC_AITARGET=0: the translated function. PS3_PC_AITARGET_CHECK=1 (or PS3_PC_MAIN1_CHECK=1): the game's version
 * runs, its calls of the seven functions above are recorded, and the PC logic replays the frame on them: the same
 * characters, the same points in reach (also against all pairs), the same calls with the same arguments, the same
 * picks ([aitarget-check] lines). PS3_PC_AITARGET_STATS=1: counts of the work ([aitarget] lines, every 900 calls; they do not
 * depend on the PC). */
#include <stdio.h>
#include <stdlib.h>

#include "ai_target.h"
#include "math3d.h"
#include "scene_nodes.h"
#include "small_leaves.h"
#include "nan_check.h"
#include "trail.h"
#include "space_world.h"
#include "fight_rates.h"
#include "fight_rates_math.h"

namespace game {

namespace {

/* ---- the game's data ---------------------------------------------------------------------------------------- */
const Addr kR30 = 0x009B3FD0;            /* the function's r30 (its TOC word -0x7AB4): its constants lie around it */
enum : uint32_t {
    kMgrPoints = 0x08, kMgrPointCount = 0x0C, kMgrHead = 0x18, kMgrTail = 0x1C, kMgrCount = 0x20,
    kChrUserNext = 0x1F00, kChrPoint = 0x1FA0, kChrNext = 0x1FA4, kChrBack = 0x1FA8, kChrParts = 0x378,
    kPtDesc = 0x14, kPtReach = 0xD0, kPtVolume = 0xD4, kPtPlace = 0xE0, kPtStamp = 0x118, kPtUsers = 0x11C, kPtUserList = 0x120,
    kDescMostUsers = 0xA0, kDescAges = 0xB1,
    kRngIndex = 0x40C, kRngTable = 0x410,
    kChoosing = 0x1A4,                   /* the component type (420) of the characters that choose */
    kVolumeMatrix = 0xB0,                /* a node's world matrix */
};
/* the functions of the game it calls, and the return addresses the game's calls leave in lr */
enum : uint32_t {
    kPush = 0x004CF5A4, kPop = 0x004CF884, kVisible = 0x00483738, kFresh = 0x003696CC, kRoom = 0x00368CC4, kUser = 0x00369188,
    kScore = 0x0036C8DC, kRand = 0x004F2BC4, kRefill = 0x004F2A58, kSetPoint = 0x001F2294, kSphere = 0x004F1038,
    kRetPush = 0x0036D1F4, kRetFindType = 0x0030F04C, kRetGetType = 0x0036D554, kRetWorld = 0x004AB59C, kRetSphere = 0x0036D3E8,
    kRetVisible = 0x0036D7E8, kRetFresh = 0x0036D80C, kRetRoom = 0x0036D874, kRetUser = 0x0036D88C, kRetScore = 0x0036D8A4,
    kRetRand = 0x0036DD64, kRetSetPoint = 0x0036D8C8, kRetPop = 0x0036D8F8, kRetRefill = 0x004F2BF0,
};
const uint32_t kNJ = 0x00010000u;        /* VSCR NJ (engine/runtime/ppu/ppu_vmx.h VMX_NJ) */

struct Consts {
    float minusOne, nearEqual, noScore, perTick, oldest, young, rollScale;
    Addr clockHolder, rngHolder, allocHolder, iteratorHolder;
};
Consts K;
int s_ready;                              /* 0 not yet looked, 1 the 1.04 code it was written for, -1 another */

bool ready(const ppu_context* c)
{
    if (__builtin_expect(s_ready > 0, 1)) return true;
    if (s_ready < 0) return false;
    if (load32((Addr)c->gpr[2] - 0x7AB4) != kR30 || load32(0x0036D168) != 0x380002E0u || load32(0x0036D1F0) != 0x481623B5u || load32(0x0036D8C4) != 0x4BE849D1u) {
        s_ready = -1;
        fprintf(stderr, "[aitarget] not the code it was written for: the translated 0x36D168 runs\n");
        return false;
    }
    K.minusOne = loadFloat(kR30 - 0x7F08);    /* -1: the best score before the first */
    K.nearEqual = loadFloat(kR30 - 0x7F18);   /* 0.001: two scores this close tie */
    K.noScore = loadFloat(kR30 - 0x7F20);     /* -FLT_MAX: 0x36C8DC found nothing */
    K.perTick = loadFloat(kR30 - 0x7FC8);     /* 1/1440: the clock's ticks to time units */
    K.oldest = loadFloat(kR30 - 0x7F00);      /* 2: a point given up longer ago than this is not taken */
    K.young = loadFloat(kR30 - 0x7FB4);       /* 0.75: 0x3696CC rolls below this age */
    K.rollScale = loadFloat(kR30 - 0x7FBC);   /* 9.333: 0x3696CC's age to the roll's size */
    K.clockHolder = kR30 - 0x8000;            /* -> the clock (+4 its ticks) */
    K.rngHolder = kR30 - 0x7FC0;              /* -> the random numbers */
    K.allocHolder = kR30 - 0x7FE4;            /* -> the allocator whose block the function holds */
    K.iteratorHolder = kR30 - 0x7FDC;         /* -> -> the live list iterators (0x6B0FF0) */
    s_ready = 1;
    return true;
}

/* the original leaves with its caller's link register: so does the PC version, after its calls into the game */
struct KeepLink {
    ppu_context* c;
    uint64_t lr;
    explicit KeepLink(ppu_context* ctx) : c(ctx), lr(ctx->lr) {}
    ~KeepLink() { c->lr = lr; }
};
PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress); }

/* ---- the work, counted (machine-independent) ---------------------------------------------------------------- */
struct Stats {
    uint64_t calls, characters, choosing, builds, points, volumes, typesRead, typesCalled, worlds, worldsByGame;
    uint64_t pairsGame, pairsPc, inReach, wide, cellEntries, putAnew, rested, outside, gameCalls, ties, rolls;
    enum { kBuckets = 41 };
    uint64_t byChoosing[kBuckets][4];      /* calls, points, the game's pairs, the PC's tests; by choosing characters */
};
Stats s_stats;
Stats s_shown;

/* ---- the game's float arithmetic, as the lift does it ------------------------------------------------------- */
PC_INLINE float flushed(float x, bool nj)        /* VSCR NJ: a denormal is zero (its sign kept) */
{
    if (nj && __builtin_fabsf(x) < 1.17549435e-38f) return __builtin_copysignf(0.0f, x);
    return x;
}
/* vmaddfp a * c + b on one lane: one rounding (FMA3), or the lift's v2 form (exact in double, then to float) */
PC_INLINE float liftFma(float a, float c, float b)
{
#if defined(__FMA__)
    return __builtin_fmaf(a, c, b);
#else
    return (float)((double)a * (double)c + (double)b);
#endif
}
PC_INLINE float vMadd(float a, float c, float b, bool nj) { return flushed(liftFma(flushed(a, nj), flushed(c, nj), flushed(b, nj)), nj); }
PC_INLINE float vSub(float a, float b, bool nj) { return flushed(flushed(a, nj) - flushed(b, nj), nj); }
PC_INLINE float vAdd(float a, float b, bool nj) { return flushed(flushed(a, nj) + flushed(b, nj), nj); }
/* fctiwz: toward zero, saturating; NaN -> INT_MIN */
PC_INLINE int32_t toIntTruncated(float x)
{
    if (!(x < 2147483648.0f)) return x != x ? INT32_MIN : INT32_MAX;
    return _mm_cvttss_si32(_mm_set_ss(x));                      /* below -2^31: INT_MIN, as fctiwz */
}
PC_INLINE float laneOf(Vec v, int i) { alignas(16) float f[4]; _mm_store_ps(f, v); return f[i]; }

/* ---- the game's small functions it calls, as PC code ------------------------------------------------------- */

/* A node's type (its method +0x10). Every node class's is the same leaf:
 *   std r30,-16(r1); lwz r30,A(r2); lwz r3,B(r30); ld r30,-16(r1); blr   -> [[toc + A] + B]
 * (the store below the stack pointer is dead); another one is called. */
struct TypeLeaf { uint32_t code; int16_t a, b; bool leaf; };
TypeLeaf s_typeLeaf[64];
Addr typeOf(ppu_context* c, Addr object, uint32_t returnAddress, Stats& st)
{
    const Method m = method(object, 0x10);
    TypeLeaf& t = s_typeLeaf[(m.code >> 2) & 63];
    if (t.code != m.code) {
        const uint32_t w1 = load32(m.code + 4), w2 = load32(m.code + 8);
        t.leaf = load32(m.code) == 0xFBC1FFF0u && (w1 >> 16) == 0x83C2u && (w2 >> 16) == 0x807Eu && load32(m.code + 12) == 0xEBC1FFF0u &&
                 load32(m.code + 16) == 0x4E800020u;
        t.a = (int16_t)(w1 & 0xFFFF); t.b = (int16_t)(w2 & 0xFFFF);
        t.code = m.code;
    }
    if (__builtin_expect(t.leaf, 1)) { st.typesRead++; return load32(load32(m.toc + (uint32_t)(int32_t)t.a) + (uint32_t)(int32_t)t.b); }
    st.typesCalled++;
    st.gameCalls++;
    c->gpr[3] = object;
    call(c, m, returnAddress);
    return (Addr)c->gpr[3];
}
/* 0x30EFF0 (object, id): the first child (list +0x34, next +0x24) whose type has the id at +4 */
Addr findChild(ppu_context* c, Addr object, uint32_t id, Stats& st)
{
    for (Addr child = load32(object + 0x34); child; child = load32(child + 0x24))
        if (load32(typeOf(c, child, kRetFindType, st) + 4) == id) return child;
    return 0;
}
/* 0x4AAF28: the node's place in the world (natives/main/scene_nodes.cpp's, through the registers it takes) */
Vec placeOf(ppu_context* c, Addr node)
{
    const uint64_t r3 = c->gpr[3];
    uint8_t v2[16];
    memcpy(v2, &c->vr[2], 16);
    c->gpr[3] = node;
    node_get_position(c);
    const Vec p = argVec(c, 2);
    c->gpr[3] = r3;
    memcpy(&c->vr[2], v2, 16);
    return p;
}
/* 0x4E9AC0 (natives/main/small_leaves.cpp's): the longest of the matrix's first three rows */
float longestAxis(ppu_context* c, Addr m)
{
    const uint64_t r3 = c->gpr[3];
    const double f1 = c->fpr[1];
    c->gpr[3] = m;
    matrix_longest_axis(c);
    const float s = (float)c->fpr[1];
    c->gpr[3] = r3;
    c->fpr[1] = f1;
    return s;
}
/* 0x4F1038 (v2 a sphere, r5 a matrix): the centre through the matrix, the reach times its longest axis.
 * Its ops in its order: rows 0, 1, 2 multiply-added, row 3 added; w = longest x w (a multiply-add of 0). */
Vec sphereThrough(ppu_context* c, Vec sphere, Addr m, bool nj)
{
    const float s = longestAxis(c, m);
    alignas(16) float in[4], r0[4], r1[4], r2[4], r3[4], out[4];
    _mm_store_ps(in, sphere);
    _mm_store_ps(r0, loadVec(m)); _mm_store_ps(r1, loadVec(m + 16)); _mm_store_ps(r2, loadVec(m + 32)); _mm_store_ps(r3, loadVec(m + 48));
    for (int i = 0; i < 3; i++) {
        float t = vMadd(r0[i], in[0], 0.0f, nj);
        t = vMadd(r1[i], in[1], t, nj);
        t = vMadd(r2[i], in[2], t, nj);
        out[i] = vAdd(t, r3[i], nj);
    }
    out[3] = vMadd(s, in[3], 0.0f, nj);
    return _mm_load_ps(out);
}
/* 0x6B0FF0 (list, item): the live iterators standing on the item step back to the one before it (or the list) */
void iteratorsStepBack(Addr list, Addr item)
{
    const Addr link = item + kChrNext;
    for (Addr it = load32(load32(K.iteratorHolder)); it; it = load32(it + 4))
        if (load32(it) == link) {
            const Addr back = load32(link + 4);
            store32(it, back ? back + kChrNext : list);
        }
}
/* 0x4F2BC4: the next of the game's random numbers (a table of 256, refilled by the game's 0x4F2A58) */
uint32_t nextRandom(ppu_context* c, Addr rng, Stats& st)
{
    uint32_t i = load32(rng + kRngIndex);
    if (i > 0xFF) {
        c->gpr[3] = rng;
        callGame(c, kRefill, kRetRefill);
        st.gameCalls++;
        i = load32(rng + kRngIndex);
    }
    store32(rng + kRngIndex, i + 1);
    return load32(rng + (uint32_t)(int32_t)(i * 4u + kRngTable));
}
/* the clock's ticks since the point's stamp, in time units (fcfid, frsp, fmuls) */
PC_INLINE float ageOf(uint32_t now, uint32_t stamp) { return (float)(int32_t)(now - stamp) * K.perTick; }
PC_INLINE uint32_t clockNow() { return load32(load32(K.clockHolder) + 4); }
/* 0x3696CC (point): not taken lately, or the roll says yes: below the age 0.75 one in 7 - (int)(age x 9.33) */
PC_INLINE bool freshAfterRoll(float age, uint32_t roll)
{
    const uint32_t n = 7u - (uint32_t)toIntTruncated(age * K.rollScale);
    const uint32_t q = n ? roll / n : 0u;                       /* (divwu by 0: 0, as the lift) */
    return ((roll - q * n + 1u) ^ 1u) == 0u;
}
bool fresh(ppu_context* c, Addr point, Stats& st)
{
    const float age = ageOf(clockNow(), load32(point + kPtStamp));
    if (!(age < K.young)) return true;
    st.rolls++;
    return freshAfterRoll(age, nextRandom(c, load32(K.rngHolder), st));
}
/* 0x368CC4 (point): room for one more user (no limit when the limit is not above 0) */
PC_INLINE bool room(Addr point)
{
    const int32_t most = (int32_t)load32(load32(point + kPtDesc) + kDescMostUsers);
    return most <= 0 || most > (int32_t)load32(point + kPtUsers);
}
/* 0x369188 (point, character): the character is one of the point's users (their list: next at +0x1F00) */
PC_INLINE bool isUser(Addr point, Addr character)
{
    for (Addr u = load32(point + kPtUserList); u; u = load32(u + kChrUserNext))
        if (u == character) return true;
    return false;
}

/* ---- the frame's spheres and the grid ------------------------------------------------------------------------ */
enum { kMaxPoints = 4096, kMaxCells = 9, kSlots = 1 << 16, kMaxEntries = kMaxPoints * kMaxCells, kNone = 0xFFFFFFFFu };
struct Sphere { float x, y, z, reach2; };
Sphere s_sphere[kMaxPoints];
uint32_t s_points;
/* the grid: cells of the two axes with the largest spread, a hash of the cells in use, each cell's points in order */
int s_axis0, s_axis1;
double s_inverseCell;
uint64_t s_slotKey[kSlots];
uint32_t s_slotStamp[kSlots], s_slotHead[kSlots], s_slotTail[kSlots], s_stamp;
uint32_t s_entryPoint[kMaxEntries], s_entryNext[kMaxEntries], s_entries;
uint32_t s_wide[kMaxPoints], s_wideCount;
double s_scratch[kMaxPoints];
const double kCellLimit = 1073741824.0;  /* cell coordinates beyond +-2^30: the point is "wide", a character there looks at all */

PC_INLINE bool finite(float x) { return __builtin_isfinite(x); }
PC_INLINE float axisOf(const Sphere& s, int a) { return a == 0 ? s.x : a == 1 ? s.y : s.z; }
PC_INLINE uint64_t cellKey(int64_t i, int64_t j) { return ((uint64_t)(uint32_t)(int32_t)i << 32) | (uint32_t)(int32_t)j; }
PC_INLINE uint32_t slotOf(uint64_t key)
{
    uint32_t h = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 48) & (kSlots - 1);
    while (s_slotStamp[h] == s_stamp && s_slotKey[h] != key) h = (h + 1) & (kSlots - 1);
    return h;
}
/* the k-th smallest of n values (quickselect, in place; k < n) */
double smallest(double* v, uint32_t n, uint32_t nth)
{
    int32_t lo = 0, hi = (int32_t)n - 1;
    const int32_t k = (int32_t)nth;
    while (lo < hi) {
        const double pivot = v[lo + (hi - lo) / 2];
        int32_t i = lo, j = hi;
        while (i <= j) {
            while (v[i] < pivot) i++;
            while (v[j] > pivot) j--;
            if (i <= j) { const double t = v[i]; v[i] = v[j]; v[j] = t; i++; j--; }
        }
        if (k <= j) hi = j; else if (k >= i) lo = i; else break;
    }
    return v[k];
}
/* the reach of the exact test below as a distance, with room for its rounding (its d is within 1e-6 of the true
 * squared distance; a point in reach is inside this box on every axis) */
PC_INLINE double boxReach(float reach2) { return __builtin_sqrt((double)reach2) * (1.0 + 1e-4) + 1e-3; }
/* a sphere no test can pass: reach2 not above 0 (or NaN), or a place that is not finite (d is then NaN or infinite) */
PC_INLINE bool never(const Sphere& s, bool nj)
{
    return !(flushed(s.reach2, nj) > 0.0f) || !finite(s.x) || !finite(s.y) || !finite(s.z);
}

void buildGrid(bool nj, Stats& st)
{
    if (++s_stamp == 0) { for (uint32_t& s : s_slotStamp) s = 0; s_stamp = 1; }
    s_entries = 0; s_wideCount = 0;
    float lo[3] = {3.4e38f, 3.4e38f, 3.4e38f}, hi[3] = {-3.4e38f, -3.4e38f, -3.4e38f};
    uint32_t n = 0;
    for (uint32_t i = 0; i < s_points; i++) {
        const Sphere& s = s_sphere[i];
        if (never(s, nj)) continue;
        const double r = boxReach(flushed(s.reach2, nj));
        if (!__builtin_isfinite(r)) continue;
        for (int a = 0; a < 3; a++) { const float v = axisOf(s, a); if (v < lo[a]) lo[a] = v; if (v > hi[a]) hi[a] = v; }
        s_scratch[n++] = 2.0 * r;
    }
    const float ex = hi[0] - lo[0], ey = hi[1] - lo[1], ez = hi[2] - lo[2];
    if (ex <= ey && ex <= ez) { s_axis0 = 1; s_axis1 = 2; } else if (ey <= ex && ey <= ez) { s_axis0 = 0; s_axis1 = 2; } else { s_axis0 = 0; s_axis1 = 1; }
    double cell = n ? smallest(s_scratch, n, n / 2) : 1.0;
    if (!(cell > 1e-3)) cell = 1e-3;
    s_inverseCell = 1.0 / cell;
    for (uint32_t i = 0; i < s_points; i++) {
        const Sphere& s = s_sphere[i];
        if (never(s, nj)) continue;
        const double r = boxReach(flushed(s.reach2, nj));
        const double a0 = axisOf(s, s_axis0), a1 = axisOf(s, s_axis1);
        const double l0 = __builtin_floor((a0 - r) * s_inverseCell), h0 = __builtin_floor((a0 + r) * s_inverseCell);
        const double l1 = __builtin_floor((a1 - r) * s_inverseCell), h1 = __builtin_floor((a1 + r) * s_inverseCell);
        const bool inside = __builtin_isfinite(r) && l0 > -kCellLimit && h0 < kCellLimit && l1 > -kCellLimit && h1 < kCellLimit;
        if (!inside || (h0 - l0 + 1) * (h1 - l1 + 1) > kMaxCells) { s_wide[s_wideCount++] = i; continue; }
        for (int64_t c0 = (int64_t)l0; c0 <= (int64_t)h0; c0++)
            for (int64_t c1 = (int64_t)l1; c1 <= (int64_t)h1; c1++) {
                const uint64_t key = cellKey(c0, c1);
                const uint32_t h = slotOf(key), e = s_entries++;
                s_entryPoint[e] = i; s_entryNext[e] = kNone;
                if (s_slotStamp[h] != s_stamp) { s_slotStamp[h] = s_stamp; s_slotKey[h] = key; s_slotHead[h] = e; }
                else s_entryNext[s_slotTail[h]] = e;
                s_slotTail[h] = e;
            }
    }
    st.wide += s_wideCount;
    st.cellEntries += s_entries;
}

/* the game's test of one sphere (0x36DB84..0x36DC6C, one lane): d = dy*dy + 0, + dx*dx, + dz*dz (fused, flushed), in
 * reach when reach2 - d > 0 */
PC_INLINE bool inReach(const Sphere& s, float ax, float ay, float az, bool nj)
{
    const float dx = vSub(ax, s.x, nj), dy = vSub(ay, s.y, nj), dz = vSub(az, s.z, nj);
    float d = vMadd(dy, dy, 0.0f, nj);
    d = vMadd(dx, dx, d, nj);
    d = vMadd(dz, dz, d, nj);
    return vSub(s.reach2, d, nj) > 0.0f;
}
/* every sphere (the game's way), for the check and for a character whose place is off the grid */
uint32_t allInReach(Vec place, bool nj, uint32_t* out)
{
    const float ax = laneOf(place, 0), ay = laneOf(place, 1), az = laneOf(place, 2);
    uint32_t n = 0;
    for (uint32_t i = 0; i < s_points; i++)
        if (inReach(s_sphere[i], ax, ay, az, nj)) out[n++] = i;
    return n;
}

/* ---- the points in the world's grid of moving things (space_things()) ---- */
struct Placed { Addr point; uint32_t slot, large; Sphere sphere; };      /* large = above the grid's cell: every question tests it */
Placed s_placed[kMaxPoints];             /* by place in the array: what the last frame put, slot kNone = left out */
uint32_t s_placedCount;
bool s_placedNj, s_shared;               /* s_shared: this frame's points are in it (else in the grid above) */
Grown<uint32_t> s_indexOf, s_passOf;     /* by slot: the point's place in the array, and the frame it was there (0 = not ours) */
uint32_t s_ourSlots, s_pass, s_large;
enum { kLargeLeft = 8, kLargeMost = 16 };

/* the cell: twice the reach that all but eight points stay below (a larger one is tested by everybody: a fixed few, however
 * many points there are) */
float cellForPoints(bool nj)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < s_points; i++) {
        if (never(s_sphere[i], nj)) continue;
        const double r = boxReach(flushed(s_sphere[i].reach2, nj));
        if (__builtin_isfinite(r)) s_scratch[n++] = 2.0 * r;
    }
    return n ? (float)(smallest(s_scratch, n, n - 1 - (n / 10 < (uint32_t)kLargeLeft ? n / 10 : (uint32_t)kLargeLeft)) * 1.001) : 1.0f;
}
/* false = no memory, or a point twice in the array: the grid above does it */
bool putPoints(Addr array, bool nj, Stats& st)
{
    MovingGrid& things = space_things();
    if (nj != s_placedNj) { s_placedCount = 0; s_placedNj = nj; }
    uint32_t anew = 0;
    for (uint32_t i = 0; i < s_points; i++)
        anew += i >= s_placedCount || s_placed[i].point != load32(array + 4 * i) || memcmp(&s_placed[i].sphere, &s_sphere[i], sizeof(Sphere)) != 0;
    if (!things.started() || s_large > (uint32_t)kLargeMost || anew > 16 + s_points / 4) {     /* other points (another part of the city): does the cell still suit them? */
        const float cell = cellForPoints(nj);
        if (!things.started() || s_large > (uint32_t)kLargeMost || cell < 0.5f * things.cell()) {
            s_placedCount = 0; s_ourSlots = 0;
            if (!things.begin(cell)) return false;
        }
    }
    if (++s_pass == 0) { for (uint32_t k = 0; k < s_ourSlots; k++) if (s_passOf[k]) s_passOf[k] = 0xFFFFFFFFu; s_pass = 1; }
    bool fine = true;
    s_large = 0;
    for (uint32_t i = 0; i < s_points; i++) {
        const Addr point = load32(array + 4 * i);
        const Sphere& s = s_sphere[i];
        Placed& p = s_placed[i];
        if (i >= s_placedCount || p.point != point || memcmp(&p.sphere, &s, sizeof(Sphere)) != 0) {
            p = Placed{point, MovingGrid::kNone, 0, s};
            if (!never(s, nj)) {
                const float reach = (float)boxReach(flushed(s.reach2, nj));
                p.large = finite(reach) && reach > 0.5f * things.cell();
                p.slot = things.put(point, kSpacePoint, s.x, s.y, s.z, reach);
                if (p.slot == MovingGrid::kNone) { fine = false; continue; }
            }
            st.putAnew++;
        }
        if (p.slot == MovingGrid::kNone) continue;
        s_large += p.large;
        if (p.slot >= s_ourSlots) {
            if (!s_indexOf.reserve(p.slot + 1) || !s_passOf.reserve(p.slot + 1)) { fine = false; continue; }
            while (s_ourSlots <= p.slot) s_passOf[s_ourSlots++] = 0;
        }
        if (s_passOf[p.slot] == s_pass) { fine = false; continue; }
        s_passOf[p.slot] = s_pass;
        s_indexOf[p.slot] = i;
    }
    for (uint32_t k = 0; k < s_ourSlots; k++)                                 /* the ones that are gone */
        if (s_passOf[k] && s_passOf[k] != s_pass) { things.drop(things.idOf(k)); s_passOf[k] = 0; }
    s_placedCount = fine ? s_points : 0;
    return fine;
}
/* the points holding the place, in the array's order */
uint32_t sharedInReach(Vec place, bool nj, uint32_t* out, Stats& st)
{
    const float ax = laneOf(place, 0), ay = laneOf(place, 1), az = laneOf(place, 2);
    enum { kFew = 64 };
    uint32_t near[kFew], found = 0, n = 0;
    st.pairsPc += space_things().sphere(ax, ay, az, 0.0f, kSpacePoint, [&](uint32_t slot, float) {
        const uint32_t i = s_indexOf[slot];
        if (found++ >= (uint32_t)kFew) return;
        uint32_t k = found - 1;
        while (k > 0 && near[k - 1] > i) { near[k] = near[k - 1]; k--; }
        near[k] = i;
    });
    if (found > (uint32_t)kFew) { st.outside++; st.pairsPc += s_points; return allInReach(place, nj, out); }
    for (uint32_t k = 0; k < found; k++)
        if (inReach(s_sphere[near[k]], ax, ay, az, nj)) out[n++] = near[k];
    return n;
}

/* the spheres holding the place, in the array's order: the place's cell and the wide ones, merged */
uint32_t gridInReach(Vec place, bool nj, uint32_t* out, Stats& st)
{
    if (s_shared) return sharedInReach(place, nj, out, st);
    const float ax = laneOf(place, 0), ay = laneOf(place, 1), az = laneOf(place, 2);
    const float p[3] = {ax, ay, az};
    const double c0 = __builtin_floor((double)p[s_axis0] * s_inverseCell), c1 = __builtin_floor((double)p[s_axis1] * s_inverseCell);
    if (!finite(ax) || !finite(ay) || !finite(az) || !(c0 > -kCellLimit && c0 < kCellLimit && c1 > -kCellLimit && c1 < kCellLimit)) {
        st.outside++;
        st.pairsPc += s_points;
        return allInReach(place, nj, out);
    }
    const uint32_t h = slotOf(cellKey((int64_t)c0, (int64_t)c1));
    uint32_t e = s_slotStamp[h] == s_stamp ? s_slotHead[h] : kNone, w = 0, n = 0, tests = 0;
    while (e != kNone || w < s_wideCount) {
        uint32_t i;
        if (e != kNone && (w == s_wideCount || s_entryPoint[e] < s_wide[w])) { i = s_entryPoint[e]; e = s_entryNext[e]; }
        else i = s_wide[w++];
        tests++;
        if (inReach(s_sphere[i], ax, ay, az, nj)) out[n++] = i;
    }
    st.pairsPc += tests;
    return n;
}

/* the frame's spheres, as the game makes them for its first choosing character (0x36D300..0x36DAF4) */
Vec sphereOf(ppu_context* c, Addr point, bool nj, Stats& st)
{
    if (const Addr volume = load32(point + kPtVolume)) {
        st.volumes++;
        const Vec s = sphereThrough(c, loadVec(point + kPtPlace), volume + kVolumeMatrix, nj);
        nanVec(kAiTargetGroup, "ai_choose_targets", "point's sphere through its volume (0x4F1038)", s);
        return s;
    }
    const int32_t kind = (int32_t)load32(typeOf(c, point, kRetGetType, st) + 4);
    Vec place;
    if (kind > 4 && kind <= 0xD9) place = loadVec(point + kPtPlace);       /* kinds that keep their world matrix */
    else {
        st.worlds++;
        if (method(point, kGetLocalMatrix).code != kLocalMatrixCode) { st.worldsByGame++; st.gameCalls++; }   /* (worldMatrix calls the game's) */
        place = worldMatrix(c, Node{point}, kRetWorld).pos;                   /* 0x4AB55C: the others compute it */
        nanVec(kAiTargetGroup, "ai_choose_targets", "point's world place (0x4AB55C)", place);
    }
    return _mm_blend_ps(place, _mm_set1_ps(loadFloat(point + kPtReach)), 8);
}
void buildSpheres(ppu_context* c, Addr manager, bool nj, Stats& st)
{
    const int32_t count = (int32_t)load32(manager + kMgrPointCount);
    s_points = count < 0 ? 0u : count > kMaxPoints ? (uint32_t)kMaxPoints : (uint32_t)count;
    for (uint32_t i = 0; i < s_points; i++) {
        const Vec s = sphereOf(c, load32(load32(manager + kMgrPoints) + 4 * i), nj, st);
        const float w = laneOf(s, 3);
        s_sphere[i] = Sphere{laneOf(s, 0), laneOf(s, 1), laneOf(s, 2), vMadd(w, w, 0.0f, nj)};
    }
    st.builds++;
    st.points += s_points;
    s_shared = space_on(kSpaceTargets) && putPoints(load32(manager + kMgrPoints), nj, st);
    if (!s_shared) buildGrid(nj, st);
}

/* ---- the choice ------------------------------------------------------------------------------------------------ */
/* one character's pick among the points in reach (0x36D788..0x36D8B8 with 0x36DC74.. and 0x36DD58..): Env gives the
 * game's state and calls (the live game, or the check's record of the game's own run) */
template <class Env> Addr choose(Env& e, Addr character, Vec place, const uint32_t* inReach, uint32_t n)
{
    Addr pick = 0;
    uint32_t ties = 0;
    double best = K.minusOne;
    for (uint32_t h = 0; h < n && e.ok(); h++) {
        const uint32_t index = inReach[h];
        const Addr point = e.point(index);
        if (const Addr volume = e.volume(index, point))
            if (!e.visible(volume, place)) continue;
        if (e.current(character) != point && !e.fresh(point)) continue;
        if (e.current(character) != point && e.ages(index, point) && e.age(index, point) > K.oldest) continue;
        if (!e.room(point) && !e.user(point, character)) continue;
        const double score = e.score(point, character);
        if (score == (double)K.noScore) continue;
        const double a = __builtin_fabs(score);
        if (__builtin_fabsf((float)(a - best)) < K.nearEqual) {      /* 0x4DED0: fsubs, fabs, < 0.001 */
            ties++;
            const uint32_t roll = e.random();
            if (roll == roll / ties * ties) pick = point;
        } else if (best < a) {
            best = a;
            pick = point;
            ties = 1;
        }
    }
    return pick;
}

/* the live game */
struct Live {
    ppu_context* c;
    Addr manager;
    Stats& st;
    bool ok() const { return true; }
    Addr point(uint32_t index) const { return load32(load32(manager + kMgrPoints) + 4 * index); }
    Addr volume(uint32_t, Addr point) const { return load32(point + kPtVolume); }
    uint32_t current(Addr character) const { return load32(character + kChrPoint); }
    bool visible(Addr volume, Vec place)
    {
        c->gpr[3] = volume;
        returnVec(c, place);
        callGame(c, kVisible, kRetVisible);
        st.gameCalls++;
        return (uint8_t)c->gpr[3] != 0;
    }
    bool fresh(Addr point) { return game::fresh(c, point, st); }
    bool ages(uint32_t, Addr point) const { return load8(load32(point + kPtDesc) + kDescAges) != 0; }
    float age(uint32_t, Addr point) const { return ageOf(clockNow(), load32(point + kPtStamp)); }
    bool room(Addr point) const { return game::room(point); }
    bool user(Addr point, Addr character) const { return isUser(point, character); }
    double score(Addr point, Addr character)
    {
        c->gpr[3] = point;
        c->gpr[4] = character;
        callGame(c, kScore, kRetScore);
        st.gameCalls++;
        return c->fpr[1];
    }
    uint32_t random() { st.ties++; return nextRandom(c, load32(K.rngHolder), st); }
    void setPoint(Addr character, Addr pick)
    {
        c->gpr[3] = character;
        c->gpr[4] = pick;
        callGame(c, kSetPoint, kRetSetPoint);
        st.gameCalls++;
    }
};

/* the head of the list to its tail (0x36D25C..0x36D2D4 with 0x36DD20..0x36DD54); the character, 0 = an empty list */
Addr rotate(Addr manager)
{
    const Addr list = manager + kMgrHead, character = load32(list);
    if (!character) return 0;
    iteratorsStepBack(list, character);
    const Addr link = character + kChrNext;
    if (const Addr back = load32(link + 4)) store32(back + kChrNext, load32(link)); else store32(list, load32(link));
    if (const Addr next = load32(link)) store32(next + kChrBack, load32(link + 4)); else store32(list + 4, load32(link + 4));
    store32(link + 4, 0);
    store32(link, 0);
    if (const Addr tail = load32(list + 4)) {
        store32(tail + kChrNext, character);
        store32(link + 4, load32(list + 4));
        store32(list + 4, character);
    } else {
        store32(list, character);
        store32(list + 4, character);
    }
    return character;
}

uint32_t s_inReach[kMaxPoints];

/* How often a character chooses. The game gives a third of them a turn in each of its 30 frames a second: every 144 ticks
 * (0.1 s) each. Here the turns come with the drawn frames, so at 120 of them a character would choose four times as often
 * (and roll the dice as often: 0x3696CC). A turn is let pass, and its last choice stands, when the next turn (as far off
 * as the last one was) still comes in the game's time: never slower than the game. That goes for the ones in a fight or near
 * Cole too (fight_rates.h, "choice": at every turn of 300 frames a second they all noticed something new within 0.07 s, on the
 * PS3 0.4 s on average and one after the other); without that switch they choose at every turn (space_rests()). 4 ms more than
 * the 144, for frames that are not quite even. */
const uint32_t kChoiceTicks = 150;
struct Chose { Addr who; uint32_t tick, turn; };
enum { kChoseSlots = 2048 };
Chose s_chose[kChoseSlots];              /* by address; two on one slot: they choose more often than they had to */
PC_INLINE Chose& choseOf(Addr who) { return s_chose[(who >> 4) * 2654435761u >> 21]; }
/* true = he leaves it at his last choice; false = he chooses now */
bool letsPass(Addr who, uint32_t now)
{
    Chose& k = choseOf(who);
    const uint32_t apart = now - k.turn;
    if (k.who == who && rates::nextTurnInTime(now - k.tick, apart, kChoiceTicks) &&
        (fight_rate_on(kRateChoice) || space_rests(who, k.tick, now, kChoiceTicks + 1 - apart))) { k.turn = now; return true; }
    k = Chose{who, now, now};
    return false;
}
int s_busy;
int s_statsOn = -1;

void report(const Stats& s, Stats& shown)
{
    const double calls = (double)(s.calls - shown.calls), chars = (double)(s.choosing - shown.choosing);
    if (calls <= 0) return;
    const double builds = (double)(s.builds - shown.builds);
    fprintf(stderr, "[aitarget] %.0f calls: %.2f characters a call, %.2f of them choosing, %.2f left at their last choice; %.1f points a frame's table (%.2f with a volume, "
            "types %.0f read from their code, %.0f called; world places %.1f, %.2f of them through the game's own local matrix); pairs a call: the game's %.1f (%.1f a choosing character), the PC's %.2f (%.2f); "
            "in reach %.2f a choosing character; points put anew %.1f (the shared grid), %.1f cell entries, %.2f wide points (the frame's own), %.0f characters off it; ties %.0f, rolls %.0f; "
            "calls into the game a call %.2f (2 of them the allocator's push / pop)\n",
            calls, (double)(s.characters - shown.characters) / calls, chars / calls, (double)(s.rested - shown.rested) / calls,
            builds > 0 ? (double)(s.points - shown.points) / builds : 0.0, builds > 0 ? (double)(s.volumes - shown.volumes) / builds : 0.0,
            (double)(s.typesRead - shown.typesRead), (double)(s.typesCalled - shown.typesCalled),
            builds > 0 ? (double)(s.worlds - shown.worlds) / builds : 0.0, builds > 0 ? (double)(s.worldsByGame - shown.worldsByGame) / builds : 0.0,
            (double)(s.pairsGame - shown.pairsGame) / calls, chars > 0 ? (double)(s.pairsGame - shown.pairsGame) / chars : 0.0,
            (double)(s.pairsPc - shown.pairsPc) / calls, chars > 0 ? (double)(s.pairsPc - shown.pairsPc) / chars : 0.0,
            chars > 0 ? (double)(s.inReach - shown.inReach) / chars : 0.0,
            builds > 0 ? (double)(s.putAnew - shown.putAnew) / builds : 0.0, builds > 0 ? (double)(s.cellEntries - shown.cellEntries) / builds : 0.0, builds > 0 ? (double)(s.wide - shown.wide) / builds : 0.0,
            (double)(s.outside - shown.outside), (double)(s.ties - shown.ties), (double)(s.rolls - shown.rolls),
            (double)(s.gameCalls - shown.gameCalls) / calls);
    fprintf(stderr, "[aitarget] growth (all calls so far), by choosing characters in the call: k: calls, points, the game's pairs / call, the PC's tests / call\n");
    for (int k = 0; k < Stats::kBuckets; k++) {
        const uint64_t* b = s.byChoosing[k];
        if (b[0]) fprintf(stderr, "[aitarget]   %s%2d: %8llu  %7.1f  %9.1f  %7.2f\n", k == Stats::kBuckets - 1 ? ">=" : "  ", k, (unsigned long long)b[0],
                          (double)b[1] / (double)b[0], (double)b[2] / (double)b[0], (double)b[3] / (double)b[0]);
    }
    fflush(stderr);
    shown = s;
}

}   /* namespace */

/* 0x36D168 (manager) */
bool ai_choose_targets(ppu_context* c)
{
    if (!ready(c) || s_busy) return false;
    const Addr manager = argInt(c, 3);
    const int32_t count = (int32_t)load32(manager + kMgrCount);
    const int32_t turns = (int32_t)((uint32_t)count + 2u) / 3;                /* mulhw by 0x55555556: toward zero */
    const int32_t points = (int32_t)load32(manager + kMgrPointCount);
    if (points > kMaxPoints || (turns > 0 && !load32(manager + kMgrHead))) return false;
    s_busy = 1;
    Stats& st = s_stats;
    const bool nj = (c->vscr & kNJ) != 0;
    {
        KeepLink keep(c);
        StackFrame frame(c, 0x100);
        const Addr allocator = load32(K.allocHolder);
        c->gpr[3] = allocator;
        callGame(c, kPush, kRetPush);
        st.gameCalls += 2;
        st.calls++;
        Live live{c, manager, st};
        bool built = false;
        uint32_t choosing = 0;
        uint64_t pairsGame = 0, pairsPc = st.pairsPc;
        const uint32_t now = clockNow();
        for (int32_t turn = 0; turn < turns; turn++) {
            const Addr character = rotate(manager);
            if (!character) break;                                           /* (the game's list emptied under it) */
            st.characters++;
            if (!findChild(c, load32(character + kChrParts), kChoosing, st)) continue;
            if (letsPass(character, now)) { st.rested++; continue; }
            if (!built) { buildSpheres(c, manager, nj, st); built = true; }
            choosing++;
            const Vec place = placeOf(c, character);
            nanVec(kAiTargetGroup, "ai_choose_targets", "character's place (0x4AAF28)", place);
            const uint32_t n = gridInReach(place, nj, s_inReach, st);
            pairsGame += 4u * ((s_points + 3u) / 4u);                         /* the game's lanes: four points at a time */
            st.inReach += n;
            live.setPoint(character, choose(live, character, place, s_inReach, n));
        }
        st.choosing += choosing;
        st.pairsGame += pairsGame;
        uint64_t* b = st.byChoosing[choosing < (uint32_t)Stats::kBuckets ? choosing : Stats::kBuckets - 1];
        b[0]++; b[1] += built ? s_points : 0; b[2] += pairsGame; b[3] += st.pairsPc - pairsPc;
        c->gpr[3] = allocator;
        callGame(c, kPop, kRetPop);                                          /* r3: its result, as the game's function leaves it */
    }
    if (s_statsOn < 0) { const char* e = getenv("PS3_PC_AITARGET_STATS"); s_statsOn = e && *e && *e != '0'; }
    if (s_statsOn && st.calls % 900 == 0) report(st, s_shown);
    s_busy = 0;
    return true;
}

/* ---- the check ----------------------------------------------------------------------------------------------------
 * Before the game's run: its characters (the list's order), their component, places and points, the frame's spheres,
 * each choosing character's points in reach by the grid and by all pairs (they must be the same), the PC sphere
 * against the game's 0x4F1038. During it: the calls of the seven functions from 0x36D168 (by their return address),
 * with what they return; the PC versions of 0x368CC4 / 0x369188 / 0x3696CC / 0x4F2BC4 against each on the spot.
 * After it: the PC choice replays the frame on that record: every call it would make must be the next one recorded,
 * with the same arguments, and its picks the game's. The game goes on with its own run. */
namespace {

enum Fn : uint8_t { kFnVisible, kFnFresh, kFnRoom, kFnUser, kFnScore, kFnRand, kFnSet, kFnCount };
const uint32_t kFnAddress[kFnCount] = {kVisible, kFresh, kRoom, kUser, kScore, kRand, kSetPoint};
const uint32_t kFnReturn[kFnCount] = {kRetVisible, kRetFresh, kRetRoom, kRetUser, kRetScore, kRetRand, kRetSetPoint};
const char* const kFnName[kFnCount] = {"visible 0x483738", "fresh 0x3696CC", "room 0x368CC4", "user 0x369188", "score 0x36C8DC", "random 0x4F2BC4", "set 0x1F2294"};
struct Rec { uint8_t fn; uint32_t a, b, r; double f; float v[4]; };
enum { kRecRoom = 8192, kPlanChars = 1024, kPlanHits = 65536 };
Rec s_rec[kRecRoom];
uint32_t s_recCount;
bool s_recFull;
volatile bool s_recording;
ppu_hook_fn s_before[kFnCount];

struct Check {
    uint64_t calls, skipped, characters, choosing, picksSame, picksDiffer, callsDiffer, extra, gridDiffer, rotationDiffer;
    uint64_t sphereChecked, sphereOff, placeChecked, placeOff, nativeChecked[kFnCount], nativeDiffer[kFnCount], recorded[kFnCount];
    double sphereWorst, placeWorst;
    int shown;
};
Check s_check;

/* the plan of a frame (before the game's run) */
Addr s_planChar[kPlanChars];
uint8_t s_planChoosing[kPlanChars];
Vec s_planPlace[kPlanChars];
uint32_t s_planPoint[kPlanChars], s_planHitAt[kPlanChars], s_planHitCount[kPlanChars], s_planHits[kPlanHits], s_planTurns;
Addr s_planPts[kMaxPoints], s_planVolume[kMaxPoints];
uint8_t s_planAges[kMaxPoints];
float s_planAge[kMaxPoints];
uint32_t s_allHits[kMaxPoints];

PC_INLINE double relativeOff(Vec a, Vec b, int lanes)
{
    double worst = 0;
    for (int i = 0; i < lanes; i++) {
        const double x = laneOf(a, i), y = laneOf(b, i), size = __builtin_fabs(x) > 1.0 ? __builtin_fabs(x) : 1.0;
        if (x != x || y != y) { if ((x != x) != (y != y)) return 1e30; continue; }
        const double d = __builtin_fabs(x - y) / size;
        if (d > worst) worst = d;
    }
    return worst;
}

/* the game's state the choice reads, from before the game's run */
struct Replay {
    uint32_t at = 0;
    bool bad = false;
    char why[256] = {0};
    uint32_t setChars = 0;
    Addr setChar[kPlanChars], setPick[kPlanChars];
    bool ok() const { return !bad; }
    Addr point(uint32_t index) const { return s_planPts[index]; }
    Addr volume(uint32_t index, Addr) const { return s_planVolume[index]; }
    uint32_t current(Addr character) const
    {
        for (uint32_t i = setChars; i-- > 0;) if (setChar[i] == character) return setPick[i];
        for (uint32_t i = 0; i < s_planTurns; i++) if (s_planChar[i] == character) return s_planPoint[i];
        return load32(character + kChrPoint);
    }
    const Rec* take(Fn fn, uint32_t a, uint32_t b, bool useB)
    {
        if (bad) return 0;
        if (at >= s_recCount || s_rec[at].fn != fn || s_rec[at].a != a || (useB && s_rec[at].b != b)) {
            bad = true;
            if (at >= s_recCount) snprintf(why, sizeof why, "the PC calls %s(%08X, %08X), the game made no more calls", kFnName[fn], a, b);
            else snprintf(why, sizeof why, "the PC calls %s(%08X, %08X), the game's next call is %s(%08X, %08X) (call %u of %u)", kFnName[fn], a, b,
                          kFnName[s_rec[at].fn], s_rec[at].a, s_rec[at].b, at, s_recCount);
            return 0;
        }
        return &s_rec[at++];
    }
    bool visible(Addr volume, Vec place)
    {
        const Rec* r = take(kFnVisible, volume, 0, false);
        if (!r) return false;
        const double off = relativeOff(place, _mm_loadu_ps(r->v), 3);
        s_check.placeChecked++;
        if (off > 1e-5) s_check.placeOff++;
        if (off > s_check.placeWorst) s_check.placeWorst = off;
        return (uint8_t)r->r != 0;
    }
    bool fresh(Addr point) { const Rec* r = take(kFnFresh, point, 0, false); return r && (uint8_t)r->r != 0; }
    bool ages(uint32_t index, Addr) const { return s_planAges[index] != 0; }
    float age(uint32_t index, Addr) const { return s_planAge[index]; }
    bool room(Addr point) { const Rec* r = take(kFnRoom, point, 0, false); return r && (uint8_t)r->r != 0; }
    bool user(Addr point, Addr character) { const Rec* r = take(kFnUser, point, character, true); return r && (uint8_t)r->r != 0; }
    double score(Addr point, Addr character) { const Rec* r = take(kFnScore, point, character, true); return r ? r->f : 0.0; }
    uint32_t random() { const Rec* r = take(kFnRand, load32(K.rngHolder), 0, false); return r ? r->r : 0u; }
};

/* the plan: pure reads and calls (types, matrices, the sphere) */
bool plan(ppu_context* c, Addr manager, bool nj, Replay& rp)
{
    Stats scratch = Stats();
    const int32_t count = (int32_t)load32(manager + kMgrCount);
    const int32_t turns = (int32_t)((uint32_t)count + 2u) / 3;
    const int32_t points = (int32_t)load32(manager + kMgrPointCount);
    if (turns > kPlanChars || points > kMaxPoints) return false;
    /* the list's order: turn t takes the t-th character (t modulo the list's length) */
    Addr order[kPlanChars];
    uint32_t length = 0;
    for (Addr a = load32(manager + kMgrHead); a && length < (uint32_t)kPlanChars; a = load32(a + kChrNext)) order[length++] = a;
    if (turns > 0 && !length) return false;
    s_planTurns = turns > 0 ? (uint32_t)turns : 0u;
    bool built = false;
    uint32_t hits = 0;
    for (uint32_t t = 0; t < s_planTurns; t++) {
        const Addr ch = order[t % length];
        s_planChar[t] = ch;
        s_planPoint[t] = load32(ch + kChrPoint);
        s_planChoosing[t] = findChild(c, load32(ch + kChrParts), kChoosing, scratch) != 0;
        s_planHitCount[t] = 0;
        if (!s_planChoosing[t]) continue;
        if (!built) {
            buildSpheres(c, manager, nj, scratch);
            built = true;
            const uint32_t now = clockNow();
            for (uint32_t i = 0; i < s_points; i++) {
                const Addr pt = load32(load32(manager + kMgrPoints) + 4 * i);
                s_planPts[i] = pt;
                s_planVolume[i] = load32(pt + kPtVolume);
                s_planAges[i] = load8(load32(pt + kPtDesc) + kDescAges);
                s_planAge[i] = ageOf(now, load32(pt + kPtStamp));
                if (s_planVolume[i]) {                               /* the PC sphere against the game's 0x4F1038 */
                    const Vec mine = sphereThrough(c, loadVec(pt + kPtPlace), s_planVolume[i] + kVolumeMatrix, nj);
                    c->gpr[5] = s_planVolume[i] + kVolumeMatrix;
                    returnVec(c, loadVec(pt + kPtPlace));
                    callGame(c, kSphere, kRetSphere);
                    const double off = relativeOff(mine, argVec(c, 2), 4);
                    s_check.sphereChecked++;
                    if (off > 1e-5) s_check.sphereOff++;
                    if (off > s_check.sphereWorst) s_check.sphereWorst = off;
                }
            }
        }
        s_planPlace[t] = placeOf(c, ch);
        if (hits + s_points > (uint32_t)kPlanHits) return false;
        s_planHitAt[t] = hits;
        const uint32_t n = gridInReach(s_planPlace[t], nj, s_planHits + hits, scratch);
        const uint32_t all = allInReach(s_planPlace[t], nj, s_allHits);
        bool same = n == all;
        for (uint32_t k = 0; same && k < n; k++) same = s_planHits[hits + k] == s_allHits[k];
        if (!same) {
            s_check.gridDiffer++;
            if (s_check.shown < 12) {
                s_check.shown++;
                fprintf(stderr, "[aitarget-check] character %08X: the grid finds %u points in reach, all pairs %u\n", ch, n, all);
            }
        }
        s_planHitCount[t] = n;
        hits += n;
    }
    return true;
}

template <int F> void recorder(ppu_context* c, ppu_hook_body body)
{
    if (!s_recording || (uint32_t)c->lr != kFnReturn[F]) { if (s_before[F]) s_before[F](c, body); else runBody(c, body); return; }
    Rec r = Rec();
    r.fn = (uint8_t)F; r.a = (uint32_t)c->gpr[3]; r.b = (uint32_t)c->gpr[4];
    if (F == kFnVisible) _mm_storeu_ps(r.v, argVec(c, 2));
    /* the PC versions on the same state, before the game's runs */
    int predicted = -1;
    if (F == kFnRoom) predicted = room(r.a);
    if (F == kFnUser) predicted = isUser(r.a, r.b);
    const Addr rng = load32(K.rngHolder);
    const uint32_t index = load32(rng + kRngIndex);
    if (F == kFnRand && index <= 0xFF) predicted = 0, r.f = (double)load32(rng + kRngTable + 4 * index);
    if (F == kFnFresh) {
        const float age = ageOf(clockNow(), load32(r.a + kPtStamp));
        if (!(age < K.young)) predicted = 1;
        else if (index <= 0xFF) predicted = freshAfterRoll(age, load32(rng + kRngTable + 4 * index));
    }
    if (s_before[F]) s_before[F](c, body); else runBody(c, body);
    r.r = (uint32_t)c->gpr[3];
    if (F != kFnRand) r.f = c->fpr[1];
    if (predicted >= 0) {
        s_check.nativeChecked[F]++;
        const bool differ = F == kFnRand ? (double)r.r != r.f : (uint32_t)predicted != (uint8_t)r.r;
        if (differ) s_check.nativeDiffer[F]++;
    }
    s_check.recorded[F]++;
    if (s_recCount < (uint32_t)kRecRoom) s_rec[s_recCount++] = r; else s_recFull = true;
}

void checkReport()
{
    const Check& k = s_check;
    fprintf(stderr, "[aitarget-check] %llu calls checked (%llu not), %llu characters, %llu choosing: picks the same %llu, not %llu; replay off the game's calls %llu, "
            "extra game calls %llu; grid vs all pairs differ %llu; list order after differs %llu; PC sphere vs 0x4F1038 %llu checked, %llu off (worst %.2e); "
            "character's place vs the game's %llu checked, %llu off (worst %.2e)\n",
            (unsigned long long)k.calls, (unsigned long long)k.skipped, (unsigned long long)k.characters, (unsigned long long)k.choosing,
            (unsigned long long)k.picksSame, (unsigned long long)k.picksDiffer, (unsigned long long)k.callsDiffer, (unsigned long long)k.extra,
            (unsigned long long)k.gridDiffer, (unsigned long long)k.rotationDiffer, (unsigned long long)k.sphereChecked, (unsigned long long)k.sphereOff,
            k.sphereWorst, (unsigned long long)k.placeChecked, (unsigned long long)k.placeOff, k.placeWorst);
    fprintf(stderr, "[aitarget-check] the game's calls recorded / PC version checked on the spot / differ:");
    for (int f = 0; f < kFnCount; f++)
        fprintf(stderr, " %s %llu/%llu/%llu;", kFnName[f], (unsigned long long)k.recorded[f], (unsigned long long)k.nativeChecked[f], (unsigned long long)k.nativeDiffer[f]);
    fprintf(stderr, "\n");
    fflush(stderr);
}

void checkHook(ppu_context* c, ppu_hook_body body) { ai_target_check(c, body); }
Replay s_replay;

}   /* namespace */

void ai_target_check(ppu_context* c, ppu_hook_body body)
{
    if (!ready(c) || s_busy || s_recording) { runBody(c, body); return; }
    s_busy = 1;
    const ppu_context entry = *c;
    const Addr manager = argInt(c, 3);
    const bool nj = (c->vscr & kNJ) != 0;
    Replay& rp = s_replay;
    rp.at = 0; rp.bad = false; rp.why[0] = 0; rp.setChars = 0;
    bool planned;
    {
        KeepLink keep(c);
        StackFrame frame(c, 0x100);
        planned = plan(c, manager, nj, rp);
    }
    *c = entry;
    Addr order[kPlanChars];
    uint32_t length = 0;
    for (Addr a = load32(manager + kMgrHead); a && length < (uint32_t)kPlanChars; a = load32(a + kChrNext)) order[length++] = a;
    s_recCount = 0; s_recFull = false;
    s_recording = true;
    runBody(c, body);
    s_recording = false;
    Check& k = s_check;
    k.calls++;
    if (!planned || s_recFull) { k.skipped++; s_busy = 0; return; }
    /* the list after: rotated by the turns */
    if (s_planTurns && length) {
        const Addr head = load32(manager + kMgrHead), tail = load32(manager + kMgrTail);
        if (head != order[s_planTurns % length] || tail != order[(s_planTurns - 1) % length]) k.rotationDiffer++;
    }
    for (uint32_t t = 0; t < s_planTurns && rp.ok(); t++) {
        k.characters++;
        if (!s_planChoosing[t]) continue;
        k.choosing++;
        const Addr ch = s_planChar[t];
        const Addr pick = choose(rp, ch, s_planPlace[t], s_planHits + s_planHitAt[t], s_planHitCount[t]);
        if (!rp.ok()) break;
        const Rec* r = rp.at < s_recCount && s_rec[rp.at].fn == kFnSet ? &s_rec[rp.at] : 0;
        if (!r || r->a != ch) {
            rp.bad = true;
            snprintf(rp.why, sizeof rp.why, "the PC sets character %08X's point, the game's next call is %s", ch, r ? "a set of another character" : "not a set");
            break;
        }
        rp.at++;
        if (r->b == pick) k.picksSame++;
        else {
            k.picksDiffer++;
            if (k.shown < 12) {
                k.shown++;
                fprintf(stderr, "[aitarget-check] character %08X: the PC picks %08X, the game %08X (%u points in reach)\n", ch, pick, r->b, s_planHitCount[t]);
            }
        }
        if (rp.setChars < (uint32_t)kPlanChars) { rp.setChar[rp.setChars] = ch; rp.setPick[rp.setChars] = r->b; rp.setChars++; }
    }
    if (rp.bad) {
        k.callsDiffer++;
        if (k.shown < 12) { k.shown++; fprintf(stderr, "[aitarget-check] replay: %s\n", rp.why); }
    } else if (rp.at != s_recCount) {
        k.extra++;
        if (k.shown < 12) { k.shown++; fprintf(stderr, "[aitarget-check] the game made %u calls more than the PC would (the first: %s(%08X))\n", s_recCount - rp.at, kFnName[s_rec[rp.at].fn], s_rec[rp.at].a); }
    }
    if (k.calls % 600 == 0) checkReport();
    s_busy = 0;
}

void ai_target_install(bool mainCheck)
{
    const char* e = getenv("PS3_PC_AITARGET_CHECK");
    const bool own = e && *e && *e != '0';
    if (!mainCheck && !own) return;
    for (int f = 0; f < kFnCount; f++) s_before[f] = ppu_hook_get(kFnAddress[f]);
    const ppu_hook_fn hooks[kFnCount] = {recorder<kFnVisible>, recorder<kFnFresh>, recorder<kFnRoom>, recorder<kFnUser>, recorder<kFnScore>,
                                         recorder<kFnRand>, recorder<kFnSet>};
    for (int f = 0; f < kFnCount; f++) ppu_hook_set(kFnAddress[f], hooks[f]);   /* (before main: kept until the module's slots register) */
    if (own) ppu_hook_set(0x0036D168, checkHook);
    fprintf(stderr, "[aitarget] check: the game's 0x36D168 runs, the PC choice replays each call on its record\n");
}

}   /* namespace game */
