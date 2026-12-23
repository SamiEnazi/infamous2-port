/* The physics' broadphase: the trees of boxes the collision queries walk, built anew twice a frame.
 *
 * 0x29C23C (physics): after the pending queries are done, every body of the list at physics+0xD0 gets a category
 * (0 = none, 1..8 = tree 0..7), and each tree is built from scratch out of the boxes of its bodies: a box around all
 * the body's shapes, each shape's own box (local bounds, +0x54 of its definition) turned into the world by its
 * transform (+0xC; a second transform at +0x10 * 64 further on for bodies that move between two, in trees 4, 5 and 7).
 * The tree itself is the game's (0x4E71AC inserts a box, 0x4E6AC8 balances); the boxes are made here.
 * A body whose box is not finite goes into a list and is sent a message (0x1B0884) at the end, as in the game. */
#include <stdio.h>

#include "math3d.h"
#include "game_functions.h"
#include "pc_physics.h"

namespace game {

/* the game's own functions this one uses */
enum : uint32_t {
    kQueryDrain = 0x0029A8EC, kPushBlock = 0x004CF5A4, kAllocate = 0x004CF4E4, kAllocate4 = 0x004CF538, kPopBlock = 0x004CF884,
    kRandom = 0x004F2BC4, kTreeInit = 0x004E6C08, kTreeRoot = 0x004E6A3C, kTreeCollect = 0x004E6A2C, kTreeCompact = 0x004E6934,
    kTreeInsert = 0x004E71AC, kTreeBalance = 0x004E6AC8, kTreeFinish = 0x004E62AC, kHandleAdd = 0x004E73F8, kHandleRemove = 0x004E7568,
    kNodePosition = 0x004AAF28, kListClear = 0x00697880, kBodyMessage = 0x001B0884, kListFree = 0x00697B40, kCategoryCode = 0x00299558,
};
static const uint32_t kTreeBytes = 0x11070;

PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress); }

/* a body's category: the one of its first shape group's definition + 1, 0 = no shapes */
static int32_t category(ppu_context* c, Method key, Addr body)
{
    if (key.code == kCategoryCode) {
        if (!load32(body + 0x44)) return 0;
        const Addr d = load32(body + 8);
        return d ? (int32_t)load32(d + 4) + 1 : 0;
    }
    c->gpr[3] = body;
    call(c, key, 0x00299A50);
    return (int32_t)(uint32_t)c->gpr[3];
}

/* the box of one shape (min, max), turned into the world by the matrix m */
PC_INLINE void shapeBox(Addr m, Vec centre, Vec half, Vec& lo, Vec& hi)
{
    const Vec x = loadVec(m), y = loadVec(m + 16), z = loadVec(m + 32), pos = loadVec(m + 48);
    const Vec c = add(mulAdd(z, lane<2>(centre), mulAdd(y, lane<1>(centre), mul(x, lane<0>(centre)))), pos);
    const Vec e = mulAdd(lane<2>(half), absolute(z), mulAdd(lane<0>(half), absolute(x), mul(lane<1>(half), absolute(y))));
    hi = _mm_max_ps(hi, add(c, e));
    lo = _mm_min_ps(lo, sub(c, e));
}

/* The box around all of a body's shapes. false: not finite (a NaN or an infinity in x, y or z) */
struct BodyBox { Vec lo, hi; };
static bool bodyBox(Addr body, bool second, Vec loStart, Vec hiStart, BodyBox& b)
{
    Vec lo = loStart, hi = hiStart, bad = zero();
    const Addr shapes = load32(body + 0x40);
    const bool two = second && load32(body + 0x14) != load32(body + 0x18);
    for (uint32_t i = 0, n = load32(body + 0x44); (int32_t)i < (int32_t)n; i++) {
        const Addr s = shapes + 32 * i;
        if (load8(s + 0x11)) continue;
        const Addr bounds = load32(load32(s) + 0x54), m = load32(s + 0xC);
        const Vec b0 = loadVec(bounds), b1 = loadVec(bounds + 16);
        const Vec centre = mul(add(b0, b1), splat(0.5f)), half = sub(b1, centre);
        Vec l = lo, h = hi;
        shapeBox(m, centre, half, l, h);
        if (two) shapeBox(m + 64u * load8(s + 0x10), centre, half, l, h);
        /* the PS3's min and max keep a NaN; SSE's drop it on one side: note them apart */
        bad = _mm_or_ps(bad, _mm_or_ps(_mm_cmpunord_ps(l, l), _mm_cmpunord_ps(h, h)));
        lo = l; hi = h;
    }
    b.lo = lo; b.hi = hi;
    const Vec inf = splat(__builtin_inff());
    bad = _mm_or_ps(bad, _mm_or_ps(_mm_cmpeq_ps(absolute(lo), inf), _mm_cmpeq_ps(absolute(hi), inf)));
    return (_mm_movemask_ps(bad) & 7) == 0;
}

/* The record a body goes into its tree with (min xyz, 2, 0xFF, its tag, max xyz, its link). false: a bad box */
static bool boxRecord(ppu_context* c, Addr body, bool moving, Vec loStart, Vec hiStart, uint32_t w[8])
{
    BodyBox b;
    if (!bodyBox(body, moving, loStart, hiStart, b)) return false;
    const Vec lo3 = _mm_shuffle_ps(b.lo, b.lo, _MM_SHUFFLE(2, 2, 1, 0)), hi3 = _mm_shuffle_ps(b.hi, b.hi, _MM_SHUFFLE(2, 2, 1, 0));
    if (_mm_movemask_ps(_mm_cmpgt_ps(lo3, hi3)) == 15) {          /* no shape: the node's place */
        c->gpr[3] = load32(body + 0x24);
        callGame(c, kNodePosition, 0x0029CB38);
        b.lo = b.hi = argVec(c, 2);
    }
    const Addr link = load32(body + 4);
    const uint32_t tag = ((((uint32_t)(load32(link + 8) & 0xFFFF) << 2) + load32(link + 0xC)) << 5) + 0x10;
    alignas(16) float lo[4], hi[4];
    _mm_store_ps(lo, b.lo); _mm_store_ps(hi, b.hi);
    memcpy(w, lo, 12);
    w[3] = 0x02FF0000u | (tag & 0xFFFF);
    memcpy(w + 4, hi, 12);
    w[7] = link;
    return true;
}

/* 0x29C23C. false (nothing changed but the query drain, which the game's version then finds empty): a category
 * beyond the game's 9, or more bodies than this version has room for */
bool physics_build_broadphase(ppu_context* c)
{
    const Addr physics = argInt(c, 3), list = physics + 0xD0;
    const Addr data = load32((Addr)c->gpr[2] - 0x7BEC);
    const uint64_t lr = c->lr, ctr = c->ctr;
    auto toGame = [&]() { c->gpr[3] = physics; c->lr = lr; c->ctr = ctr; return false; };
    c->gpr[3] = physics;
    callGame(c, kQueryDrain, 0x0029C2E8);
    if (phys::g_on.tree) {                                         /* (pc/phys) the trees stay; only what left its margin moves */
        if (phys::boxes_build(c, physics)) { c->lr = lr; c->ctr = ctr; return true; }
        c->lr = lr; c->ctr = ctr;
    }
    const int32_t n = (int32_t)load32(list + 4);
    if (n == 0) return true;

    const Addr keyAt = load32(data - 0x7F68);
    const Method key = Method{load32(keyAt), load32(keyAt + 4)};
    int8_t keys[2048];
    if (n < 0 || n > 2048) return toGame();
    {
        const Addr bodies = load32(list);
        for (int32_t i = 0; i < n; i++) {
            const int32_t k = category(c, key, load32(bodies + 4u * (uint32_t)i));
            if (k < 0 || k > 8) return toGame();
            keys[i] = (int8_t)k;
        }
    }
    StackFrame f(c, 0x2E0 - 0x70);                                /* the game's own frame: its callees get the same places */
    const Addr sp = (Addr)c->gpr[1];

    /* the bodies leave their old trees */
    for (int32_t i = 0; i < n; i++) {
        const Addr link = load32(load32(load32(list) + 4u * (uint32_t)i) + 4);
        if (const Addr leaf = load32(link)) { store8(leaf + 0xC, 3); store32(link, 0); }
    }
    const Addr allocator = load32(data - 0x8000);
    c->gpr[3] = allocator;
    callGame(c, kPushBlock, 0x0029C35C);
    c->gpr[3] = ((uint32_t)n * 4) & ~3u; c->gpr[4] = allocator;
    callGame(c, kAllocate, 0x0029C378);
    const Addr sorted = (Addr)c->gpr[3];
    /* the list of bodies with a bad box: {elements, count} at sp+0xC0, its allocation's {allocator, bytes, alignment} at +0x58 */
    store32(sp + 0x110, 1); store32(sp + 0xC8, 5); store32(sp + 0x120, 16); store32(sp + 0x114, 0); store32(sp + 0xC0, 0);
    store32(sp + 0x118, allocator); store32(sp + 0x11C, (uint32_t)n * 4); store32(sp + 0xC4, 0); store32(sp + 0xCC, (uint32_t)n);
    c->gpr[3] = allocator; c->gpr[4] = sp + 0x11C;
    call(c, method(allocator, 0), 0x0029C3E4);
    store32(sp + 0xC0, (uint32_t)c->gpr[3]);

    /* by category (the game's counting sort 0x2999A8): ends[k] = where category k ends */
    int32_t ends[9] = {0};
    {
        const Addr bodies = load32(list);
        for (int32_t i = 0; i < n; i++) ends[keys[i]]++;
        int32_t at = 0;
        for (int k = 0; k < 9; k++) { const int32_t m = ends[k]; ends[k] = at; at += m; }
        for (int32_t i = 0; i < n; i++) store32(sorted + 4u * (uint32_t)ends[keys[i]]++, load32(bodies + 4u * (uint32_t)i));
    }

    const Addr balances = load32(data - 0x7F84) + 0x10, random = load32(data - 0x7F64), nodeHeap = load32(data - 0x7FD4);
    const Vec loStart = loadVec(load32(data - 0x7F60)), hiStart = loadVec(load32(data - 0x7F5C));
    const Addr badList = sp + 0xC0, handle = sp + 0x70, record = sp + 0x130;
    for (uint32_t tree = 0; tree < 8; tree++) {
        const int32_t from = ends[tree], to = ends[tree + 1];
        c->gpr[3] = allocator;
        callGame(c, kPushBlock, 0x0029C49C);
        c->gpr[3] = random;
        callGame(c, kRandom, 0x0029C4A8);
        const uint32_t seed = (uint32_t)c->gpr[3];
        c->gpr[3] = kTreeBytes; c->gpr[4] = allocator;
        callGame(c, kAllocate4, 0x0029C4C0);
        const Addr t = (Addr)c->gpr[3];
        c->gpr[3] = t; c->gpr[4] = seed;
        callGame(c, kTreeInit, 0x0029C4D4);
        c->gpr[3] = t; c->gpr[4] = load32(physics + 0x8C) + 32 * tree; c->gpr[5] = nodeHeap;
        callGame(c, kTreeRoot, 0x0029C4F8);
        const bool moving = tree == 4 || tree == 5 || tree == 7;          /* bodies between two transforms; no balancing */
        if (moving) {
            c->gpr[3] = t; callGame(c, kTreeCollect, 0x0029C524);
            c->gpr[3] = t; callGame(c, kTreeCompact, 0x0029C530);
        }
        for (int32_t j = from; j < to; j++) {
            const Addr body = load32(sorted + 4u * (uint32_t)j);
            if (j + 1 < to) { const Addr next = load32(sorted + 4u * (uint32_t)(j + 1)); prefetch(next + 0x40); prefetch(load32(next + 0x40)); }
            store32(body + 0x4C, tree);
            uint32_t w[8];
            if (!boxRecord(c, body, moving, loStart, hiStart, w)) {
                /* into the list of bad ones, by a handle that the node clears when it goes */
                const Addr node = load32(body + 0x24);
                store32(handle, node);
                if (node) { c->gpr[3] = node + 8; c->gpr[4] = handle; callGame(c, kHandleAdd, 0x0029C760); }
                const uint32_t count = load32(badList + 4);
                const Addr slot = load32(badList) + 4 * count, kept = load32(handle);
                store32(badList + 4, count + 1);
                store32(slot, kept);
                if (kept) { c->gpr[3] = kept + 8; c->gpr[4] = slot; callGame(c, kHandleAdd, 0x0029C79C); }
                if (const Addr h = load32(handle)) { c->gpr[3] = h + 8; c->gpr[4] = handle; callGame(c, kHandleRemove, 0x0029C7BC); }
                continue;
            }
            storeWords(record, w, 8);
            c->gpr[3] = t; c->gpr[4] = record;
            callGame(c, kTreeInsert, 0x0029C9E4);
        }
        if (!moving) {
            for (int32_t k = (int32_t)load32(balances + 4 * tree), i = 0; i < k; i++) { c->gpr[3] = t; callGame(c, kTreeBalance, 0x0029C810); }
            c->gpr[3] = t; callGame(c, kTreeCompact, 0x0029C824);
        }
        c->gpr[3] = t; callGame(c, kTreeFinish, 0x0029C834);
        c->gpr[3] = allocator; callGame(c, kPopBlock, 0x0029C840);
    }
    for (int32_t i = 0; i < n; i++) store32(load32(sorted + 4u * (uint32_t)i) + 0x50, 0xFFFFFFFFu);
    c->gpr[3] = list; c->gpr[4] = 0;
    callGame(c, kListClear, 0x0029CA28);
    for (uint32_t i = 0; i < load32(badList + 4); i++)
        if (const Addr node = load32(load32(badList) + 4 * i)) { c->gpr[3] = node; c->gpr[4] = node; c->gpr[5] = 1; callGame(c, kBodyMessage, 0x0029CA6C); }
    c->gpr[3] = badList;
    callGame(c, kListFree, 0x0029CA84);
    c->gpr[3] = allocator;
    callGame(c, kPopBlock, 0x0029CA90);
    return true;
}

/* ---- the check (PS3_PC_MAIN1_CHECK): the records this version would insert, in order, against the game's ---- */
BoxCheck g_boxCheck;
static __thread BoxCheck* t_boxCheck;

void broadphase_check(ppu_context* c, ppu_hook_body body)
{
    BoxCheck& k = g_boxCheck;
    const Addr physics = argInt(c, 3), list = physics + 0xD0;
    const uint64_t lr = c->lr, ctr = c->ctr;
    c->gpr[3] = physics;
    callGame(c, kQueryDrain, 0x0029C2E8);                          /* the game's version finds it done */
    const int32_t n = (int32_t)load32(list + 4);
    k.count = 0; k.at = 0;
    if (n > 0 && n <= 2048) {
        const Addr data = load32((Addr)c->gpr[2] - 0x7BEC), keyAt = load32(data - 0x7F68), bodies = load32(list);
        const Method key = Method{load32(keyAt), load32(keyAt + 4)};
        const Vec loStart = loadVec(load32(data - 0x7F60)), hiStart = loadVec(load32(data - 0x7F5C));
        int8_t keys[2048];
        for (int32_t i = 0; i < n; i++) keys[i] = (int8_t)category(c, key, load32(bodies + 4u * (uint32_t)i));
        for (int32_t tree = 0; tree < 8; tree++)
            for (int32_t i = 0; i < n; i++) {
                if (keys[i] != tree + 1 || k.count >= BoxCheck::kRoom) continue;
                BoxCheck::Rec& r = k.rec[k.count];
                if (boxRecord(c, load32(bodies + 4u * (uint32_t)i), tree == 4 || tree == 5 || tree == 7, loStart, hiStart, r.w)) k.count++;
            }
    }
    c->gpr[3] = physics; c->lr = lr; c->ctr = ctr;
    t_boxCheck = &k;
    runBody(c, body);
    t_boxCheck = 0;
    k.calls++;
    if (k.at != k.count) { k.missing += (uint64_t)(k.count > k.at ? k.count - k.at : k.at - k.count); }
}
static float fl(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }
/* 0x4E71AC (tree, record): one insert of the game's, while the check above runs */
void broadphase_insert_seen(ppu_context* c)
{
    BoxCheck* k = t_boxCheck;
    if (!k) return;
    const Addr record = argInt(c, 4);
    k->seen++;
    if (k->at >= k->count) { k->at++; return; }
    const BoxCheck::Rec& r = k->rec[k->at++];
    double worst = 0;
    bool same = true;
    for (int i = 0; i < 8; i++) {
        const uint32_t g = load32(record + 4 * i);
        if (i == 3 || i == 7) { same &= g == r.w[i]; continue; }
        const double x = fl(g), y = fl(r.w[i]), d = __builtin_fabs(x - y) / (__builtin_fabs(x) > 1 ? __builtin_fabs(x) : 1);
        if (!(d <= 1e30)) same = false;
        if (d > worst) worst = d;
    }
    if (worst > k->worst) k->worst = worst;
    if (!same || worst > 1e-5) {
        k->wrong++;
        if (k->shown++ < 8)
            fprintf(stderr, "[main1-check] broadphase insert %u: game %g %g %g %08X / %g %g %g %08X, pc %g %g %g %08X / %g %g %g %08X\n", k->at - 1,
                    fl(load32(record)), fl(load32(record + 4)), fl(load32(record + 8)), load32(record + 12), fl(load32(record + 16)), fl(load32(record + 20)),
                    fl(load32(record + 24)), load32(record + 28), fl(r.w[0]), fl(r.w[1]), fl(r.w[2]), r.w[3], fl(r.w[4]), fl(r.w[5]), fl(r.w[6]), r.w[7]);
    }
}

}   /* namespace game */
