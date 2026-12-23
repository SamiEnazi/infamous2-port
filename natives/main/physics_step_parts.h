/* What the two versions of the physics step (0x4B902C) share: physics_step.cpp, the PS3's way with a job a body, and
 * pc_physics_step.cpp. The gather, the sorts, a body's box and shapes, the shape hash, the contact lists. (Moved here
 * from physics_step.cpp as it was, 2026-12-22; its comments hold.) */
#pragma once
#include <stdio.h>

#include "math3d.h"
#include "nan_check.h"
#include "game_sort.h"

namespace game {

enum : uint32_t {
    kPushBlock = 0x004CF5A4, kPopBlock = 0x004CF884, kFreeArray = 0x006E4230, kRingAlloc = 0x0038ACAC, kKick = 0x004BB2D0,
    kAfterKicks = 0x004B7AC4, kWait = 0x0038B43C, kResize80 = 0x006E4A28, kSweep = 0x004BCE44, kApplyPair = 0x004B863C,
    kFreePair = 0x004B8410, kGrowPool = 0x004E8198, kRelease = 0x00292934, kResize12 = 0x006E4270, kQsort = 0x00629138,
    kBodyOrder = 0x004B75A0, kShapeOrder = 0x0001DF74,
};
static const uint32_t kPartRoom = 0x500, kFlaggedRoom = 0x40;
static const uint32_t kShapeRoom = 0x4000;                    /* one body's shapes kept here (the game's own list has room for 0x400) */

static uint32_t s_gameCalls;                                  /* calls into translated code (PS3_PC_MAIN3_STATS) */
PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { s_gameCalls++; call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress); }
PC_INLINE void callMethod(ppu_context* c, Method m, uint32_t returnAddress) { s_gameCalls++; call(c, m, returnAddress); }
PC_INLINE uint16_t load16(Addr a) { uint16_t v; memcpy(&v, vm_base + a, 2); return __builtin_bswap16(v); }
PC_INLINE uint64_t load64(Addr a) { return ((uint64_t)load32(a) << 32) | load32(a + 4); }
PC_INLINE void storeHalf(Addr a, uint16_t v)
{
    if (__builtin_expect(g_ppu_st_pmap[a >> 12] == 1, 1)) {
        const uint16_t b = __builtin_bswap16(v);
        memcpy(vm_base + a, &b, 2);
        __atomic_signal_fence(__ATOMIC_SEQ_CST);
        if (__builtin_expect(__atomic_load_n(&g_ppu_st_pmap[a >> 12], __ATOMIC_RELAXED) != 1, 0)) ppu_store_pm_recheck(a, 2);
        return;
    }
    ppu_lean_st16(a, v);
}
/* any number of words: a page at a time for storeWords */
static void storeMany(Addr a, const uint32_t* w, uint32_t n)
{
    while (n) {
        const uint32_t m = n < 1024 ? n : 1024;
        storeWords(a, w, m);
        a += 4 * m; w += m; n -= m;
    }
}
PC_INLINE void storeVecWords(Addr a, Vec v)
{
    alignas(16) uint32_t w[4];
    _mm_store_ps((float*)w, v);
    storeWords(a & ~15u, w, 4);
}
static const int kGroup = 10;                                  /* PS3_PC_PHYSSTEP: main_thread.cpp's kGroups index */
static const char kFn[] = "physics_step";
/* the kind of a body (and of the body a part belongs to): 6 signed bits of the doubleword at +8 (bits 15..10 of +8) */
PC_INLINE int32_t kindOf(Addr x) { return (int32_t)(load32(x + 8) << 16) >> 26; }

/* the bodies' order (0x4B75A0): kind, then the word at +0 */
struct BodyKey { Addr body; int32_t kind; uint32_t word; };
struct BodyOrder { int32_t operator()(const BodyKey& a, const BodyKey& b) const { const int32_t d = a.kind - b.kind; return d ? d : (int32_t)(a.word - b.word); } };
/* the shapes' order (0x1DF74): `*(int*)a - *(int*)b` on the list's elements, i.e. the shape's own ADDRESS (not its
 * definition at +0: the comparator reads the element, once). Addresses are unique, so every correct sort gives the
 * game's order: no need for the game's qsort here. (Until 2026-12-21 this sorted by load32(shape), the definition:
 * another order, so another hash at the job record's +0x60 on every kick: the PHYSSTEP check failure.) */
struct ShapeKey { Addr shape; uint32_t definition; };      /* (the check's leftover field; unused) */

/* one body's shapes; n counts on beyond the room (over: the game's list in memory is the one to use) */
struct Shapes {
    uint32_t n;
    bool over;
    uint32_t s[kShapeRoom];
    void clear() { n = 0; over = false; }
    void push(uint32_t v) { if (n < kShapeRoom) s[n] = v; else over = true; n++; }
};
/* The game's comparator is a signed 32-bit difference: the same as the unsigned order while all addresses lie within
 * 2 GB of each other (always, for heap objects). A part's shapes are one array (ascending), parts are usually laid out
 * ascending too: one pass finds a list already sorted (the common case, O(n)); otherwise an insertion sort for the
 * few shapes a body has, a heap sort past 64. */
static uint32_t s_shapesSorted, s_shapesResorted;
static void sortShapes(ShapeKey*, Shapes& shapes)
{
    const uint32_t n = shapes.n;
    uint32_t* const a = shapes.s;
    uint32_t lo = n ? a[0] : 0, hi = lo;
    bool sorted = true;
    for (uint32_t i = 1; i < n; i++) {
        sorted &= (int32_t)(a[i] - a[i - 1]) > 0;
        lo = a[i] < lo ? a[i] : lo; hi = a[i] > hi ? a[i] : hi;
    }
    if (sorted) { s_shapesSorted++; return; }
    s_shapesResorted++;
    if (hi - lo >= 0x80000000u) {                               /* (never met: the game's own signed order, its own sort) */
        struct Signed { int32_t operator()(const uint32_t& x, const uint32_t& y) const { return (int32_t)(x - y); } };
        GameSort<uint32_t, Signed> g{a, Signed{}};
        g.sort(0, n, n);
        return;
    }
    if (n <= 64) {
        for (uint32_t i = 1; i < n; i++) {
            const uint32_t v = a[i];
            uint32_t j = i;
            for (; j && a[j - 1] > v; j--) a[j] = a[j - 1];
            a[j] = v;
        }
        return;
    }
    auto sift = [&](uint32_t root, uint32_t end) {
        for (uint32_t child; (child = 2 * root + 1) < end; root = child) {
            if (child + 1 < end && a[child + 1] > a[child]) child++;
            if (a[root] >= a[child]) return;
            const uint32_t t = a[root]; a[root] = a[child]; a[child] = t;
        }
    };
    for (uint32_t i = n / 2; i--;) sift(i, n);
    for (uint32_t end = n; --end;) { const uint32_t t = a[0]; a[0] = a[end]; a[end] = t; sift(0, end); }
}

/* 0x291698: whether a part's state changed since the last step */
static bool partChanged(Addr part)
{
    const int8_t how = (int8_t)load8(part + 0x29);
    const uint32_t now = load32(part + 0x14), last = load32(part + 0x18);
    if (how == 0) return now != last;
    if (how == 1) return now != last && kindOf(load32(part + 8)) > 3;
    return how != 2;
}

/* 0x4B80D8: the hash of a body's sorted shape list (seed: the body): every byte of the list (the shapes' addresses,
 * big-endian) as h = h * 997 + byte, then per run of shapes of one group (the shape's +8, NOT its definition's +8:
 * the second half of the +0x60 failure) h = h * 997 + group's +0x14. Four bytes at once here: h * 997^4 + the bytes'
 * own sum (exact modulo 2^32), one multiply on the chain per word instead of four. */
static uint32_t shapeHash(const uint32_t* shapes, uint32_t n, Addr body)
{
    const uint32_t k1 = 997u, k2 = k1 * k1, k3 = k2 * k1, k4 = k3 * k1;
    uint32_t h = body;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t w = shapes[i];
        h = h * k4 + ((w >> 24) * k3 + ((w >> 16) & 255u) * k2 + ((w >> 8) & 255u) * k1 + (w & 255u));
    }
    uint32_t last = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t group = load32(shapes[i] + 8);
        if (group != last) h = h * k1 + load32(group + 0x14);
        last = group;
    }
    return h;
}

/* ---- one body's parts: its box, its shapes, the flags of both ---- */
struct Walk {
    uint32_t parts, flagged;          /* how many entries the part list (all bodies) and the flagged-shape list have */
    bool changed;                     /* a part with a state block changed (kept from body to body, as in the game) */
};
struct BodyOut { Vec lo, hi; uint32_t shapeFlags, partFlags; };

/* real: as the game does it (indices into the parts, the lists on the stack); otherwise reads only */
template <bool kReal>
static void walkBody(Addr body, int32_t index, Vec lo, Vec hi, Addr sp, Walk& w, BodyOut& o, Shapes& shapes)
{
    o.shapeFlags = 0; o.partFlags = 0;
    for (Addr part = load32(body + 0x50); part; part = load32(part + 0x54)) {
        if (w.parts >= kPartRoom) break;
        const uint32_t count = load32(part + 0x44);
        if (kReal) {
            store32(sp + 0xF4, w.parts + 1);
            store32(part + 0xC, (uint32_t)index);
            store32(part + 0x1C, load32(part + 0x14));
            store32(load32(sp + 0xF0) + 4 * w.parts, part);
        }
        w.parts++;
        const uint32_t flags = load32(part + 0x10);
        Addr bounds;
        if ((int32_t)count > 0 && (bounds = load32(load32(part + 4))) != 0) {
            /* vminfp / vmaxfp (vA = the box so far), VSCR NJ: denormal bounds count as zero */
            lo = ps3Min(lo, ps3Flush(loadVec(bounds)));
            hi = ps3Max(hi, ps3Flush(loadVec(bounds + 16)));
            for (int32_t j = 0; j < (int32_t)load32(part + 0x44); j++) {
                const Addr s = load32(part + 0x40) + 32u * (uint32_t)j;
                if (load8(s + 0x11)) continue;
                const Addr def = load32(s);
                const uint8_t bits = load8(def + 0x49);
                if ((bits & 0x20) && w.flagged < kFlaggedRoom) {
                    if (kReal) { store32(sp + 0x98, w.flagged + 1); store32(load32(sp + 0x94) + 4 * w.flagged, s); }
                    w.flagged++;
                }
                o.shapeFlags |= load32(def + 0x3C);
                if ((bits & 0x1F) && !w.changed && partChanged(part)) w.changed = true;
                if (kReal) { store32(sp + 0xE4, shapes.n + 1); store32(load32(sp + 0xE0) + 4 * shapes.n, s); }
                shapes.push(s);
            }
        }
        o.partFlags |= flags;
    }
    o.lo = lo; o.hi = hi;
}

/* the job record's words 0x00..0x73 (the byte at 0x58 apart; 0x74 is the output slot) */
static void makeRecord(Addr physics, Addr body, int32_t index, const BodyOut& o, uint32_t shapes, uint32_t hash, uint32_t w[29])
{
    _mm_storeu_ps((float*)w, o.lo);
    _mm_storeu_ps((float*)(w + 4), o.hi);
    for (int k = 0; k < 8; k++) w[8 + k] = load32(physics + 0x70 + 4 * k);   /* (copied as they are; not checked: not made here, and their layout is not known) */
    w[16] = body;
    w[17] = (uint32_t)(int32_t)(int8_t)load8(load32(body) + 0x28);
    w[18] = o.shapeFlags;
    w[19] = o.partFlags;
    w[20] = load32(body + 0x6C);
    w[21] = (uint32_t)index;
    w[22] = 0;
    w[23] = load32(body + 0x60);
    w[24] = hash;
    w[25] = shapes;
    w[26] = load32(body + 8) & 0x3FF;
    w[27] = physics + 0x40158;
    w[28] = load32(physics + 0x4015C);
}

/* the bodies to step, sorted as the game sorts them. false: the comparators are not the expected ones */
static bool gatherBodies(Addr physics, Addr data, BodyKey* bodies, uint32_t& n)
{
    n = 0;
    for (uint32_t k = 5; k <= 7; k++)
        for (Addr b = load32(physics + 0x90 + 8 * k); b; b = load32(b + 0x58)) {
            if (n >= kPartRoom) goto full;
            bodies[n++] = BodyKey{b, kindOf(b), load32(b)};
        }
full:
    if (load32(load32(data - 0x7FD0)) != kBodyOrder || load32(load32(data - 0x7FC0)) != kShapeOrder) return false;
    GameSort<BodyKey, BodyOrder> s{bodies, BodyOrder{}};
    s.sort(0, n, n);
    return true;
}

/* ---- the contact lists (nodes of 0xF0+ bytes linked by +0xF0) ---- */

/* 0x676ECC's list of iterators: the ones at `from` now point to `to` */
static void moveIterators(ppu_context* c, Addr from, Addr to)
{
    const Addr list = load32(load32((Addr)c->gpr[2] - 0x7D28) - 0x7FCC);
    for (Addr e = load32(list); e;) {
        const Addr next = load32(e + 4);
        if (load32(e) == from) store32(e, to);
        e = next;
    }
}
/* 0x676F20: unlink every node of the list */
static void clearList(ppu_context* c, Addr list)
{
    for (Addr h; (h = load32(list)) != 0;) {
        moveIterators(c, h + 0xF0, list);
        const Addr node = load32(list);
        store32(list, load32(node + 0xF0));
        store32(node + 0xF0, 0);
    }
}
/* 0x4B0FF8: the nodes of the list at `list` back to the physics object's pool */
static void freeContacts(Addr physics, Addr list)
{
    Addr node = load32(list);
    if (!node) return;
    uint32_t count = load32(physics + 0x3C);
    do {
        const Addr top = load32(physics + 0x20);
        store32(physics + 0x20, node);
        count--;
        store32(node, top);
        const Addr next = load32(node + 0xF0);
        store32(node + 0xF0, 0);
        node = next;
    } while (node);
    store32(physics + 0x3C, count);
    store32(list, 0);
}
/* 0x4B7EF4: a pair's contacts hashed; when that changed, its bodies' state blocks are told (0x292934) */
static void rehashPair(ppu_context* c, Addr pair)
{
    uint32_t h = 0;
    for (Addr n = load32(pair); n; n = load32(n + 0xF0)) h = (h * 0x3CDu) ^ load32(n + 0xE8);
    if (load32(pair + 0x20) == h) return;
    const Addr a = load32(pair + 8), b = load32(pair + 0x14);
    store32(pair + 0x20, h);
    const int32_t ka = (int8_t)load8(load32(a) + 0x28), kb = (int8_t)load8(load32(b) + 0x28);
    if (kb >= ka) { c->gpr[3] = b; callGame(c, kRelease, 0x004B7FA8); }
    if (kb <= ka) { c->gpr[3] = a; callGame(c, kRelease, 0x004B7F84); }
}

}   /* namespace game */
