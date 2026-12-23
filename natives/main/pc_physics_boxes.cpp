/* The broadphase that stays (pc_physics.h; 0x29C23C).
 *
 * The game keeps a list of the parts whose transform changed (physics+0xD0: 0x294BB8 puts them there) and, twice a
 * frame, took each of them out of its box tree and put it back in; it also opened and closed all eight trees, whether
 * anything was in the list or not.
 *
 * Here a part that moves is in its tree with a margin around its box: 8 units (the world's unit is about a centimetre)
 * and four times what it moved since the last time, at most 150. While its box stays inside that, the tree is not
 * touched at all. A tree is opened only when a part goes in, and the trees of moving parts also now and then to drop
 * the entries of parts that left. A part that is put in for the first time gets no margin: most of the world never moves.
 *
 * Who reads the boxes in the trees: the body jobs, the queries and the game's own walks, all of which test the
 * shapes' own boxes next, so a wider box costs them a look and changes nothing. The physics step, which wants a part's
 * own box, asks boxes_exact().
 *
 * Every change also goes into g_changed (the box before and after): pc_physics_step.cpp looks again at the bodies
 * these meet. */
#include "pc_physics.h"
#include "box_tree.h"
#include "game_functions.h"

namespace game {
namespace phys {
namespace {

enum : uint32_t {
    kPushBlock = 0x004CF5A4, kAllocate4 = 0x004CF538, kPopBlock = 0x004CF884, kRandom = 0x004F2BC4, kNodePosition = 0x004AAF28,
    kListClear = 0x00697880, kCategoryCode = 0x00299558, kGone = 3,
};
static const uint32_t kTreeBytes = 0x11070;
static const float kMargin = 8.0f, kAhead = 4.0f, kMarginMost = 150.0f;
static const uint32_t kSweepEvery = 32;                    /* calls between two openings of a moving tree nobody goes into */

PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { g_counts.gameCalls++; call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress); }

/* What the PC side knows of a part in a tree */
struct Entry {
    Addr key;                                              /* the part */
    Addr link;                                             /* its link object: link+0 = its place in the tree */
    uint32_t tag;                                          /* the word next to the box's minimum */
    int32_t tree;                                          /* -1: in none */
    Vec lo, hi;                                            /* its own box */
    Vec wideLo, wideHi;                                    /* the one in the tree */
    uint32_t moves;                                        /* times it came with another box */
};
static Table<Entry> s_table;
static Addr s_physics;
static uint32_t s_sinceOpened[8];

/* The box around a part's shapes: false = not finite */
static bool partBox(Addr part, bool moving, Vec loStart, Vec hiStart, Vec& loOut, Vec& hiOut)
{
    Vec lo = loStart, hi = hiStart, bad = zero();
    const Addr shapes = load32(part + 0x40);
    const bool two = moving && load32(part + 0x14) != load32(part + 0x18);
    auto around = [&](Addr m, Vec centre, Vec halfSize) {
        const Vec x = loadVec(m), y = loadVec(m + 16), z = loadVec(m + 32), pos = loadVec(m + 48);
        const Vec at = add(mulAdd(z, lane<2>(centre), mulAdd(y, lane<1>(centre), mul(x, lane<0>(centre)))), pos);
        const Vec e = mulAdd(lane<2>(halfSize), absolute(z), mulAdd(lane<0>(halfSize), absolute(x), mul(lane<1>(halfSize), absolute(y))));
        const Vec l = sub(at, e), h = add(at, e);
        bad = _mm_or_ps(bad, _mm_or_ps(_mm_cmpunord_ps(l, l), _mm_cmpunord_ps(h, h)));
        lo = _mm_min_ps(lo, l); hi = _mm_max_ps(hi, h);
    };
    for (uint32_t i = 0, n = load32(part + 0x44); (int32_t)i < (int32_t)n; i++) {
        const Addr s = shapes + 32 * i;
        if (load8(s + 0x11)) continue;                     /* switched off */
        const Addr bounds = load32(load32(s) + 0x54), m = load32(s + 0xC);
        const Vec b0 = loadVec(bounds), b1 = loadVec(bounds + 16);
        const Vec centre = mul(add(b0, b1), splat(0.5f)), halfSize = sub(b1, centre);
        around(m, centre, halfSize);
        if (two) around(m + 64u * load8(s + 0x10), centre, halfSize);
    }
    loOut = lo; hiOut = hi;
    if (_mm_movemask_ps(bad) & 7) return false;
    const Vec most = splat(3.0e38f);                       /* (loStart / hiStart, a part with nothing on, are finite) */
    return (_mm_movemask_ps(_mm_or_ps(_mm_cmpgt_ps(absolute(lo), most), _mm_cmpgt_ps(absolute(hi), most))) & 7) == 0;
}

PC_INLINE void changed(Vec lo, Vec hi) { g_changed.push(ChangedBox{lo, hi}); }
PC_INLINE bool inside(const Entry& e, Vec lo, Vec hi)
{
    return (_mm_movemask_ps(_mm_or_ps(_mm_cmplt_ps(lo, e.wideLo), _mm_cmpgt_ps(hi, e.wideHi))) & 7) == 0;
}
/* the entry still is what the tree holds: its place exists and points back */
static bool alive(const Entry& e, Addr leaf)
{
    return leaf && load32(leaf + 0x1C) == e.link && load32(leaf + 0xC) == e.tag;
}

struct Going { Addr part; Addr link; int32_t tree; uint32_t w[8]; };
static Array<Going> s_going;

}   /* namespace */

Array<ChangedBox> g_changed;
bool g_changedAll = true;

bool boxes_exact(Addr part, Vec& lo, Vec& hi)
{
    const Entry* e = s_table.find(part);
    if (!e || e->tree < 0 || !alive(*e, load32(load32(part + 4)))) return false;
    lo = e->lo; hi = e->hi;
    return true;
}

void boxes_part_removed(Addr part)
{
    if (Entry* e = s_table.find(part)) {
        if (e->tree >= 0) changed(e->lo, e->hi);
        e->tree = -1; e->link = 0;
        return;
    }
    const Addr link = load32(part + 4), leaf = link ? load32(link) : 0;
    if (leaf) changed(loadVec(leaf), loadVec(leaf + 16));
}

bool boxes_build(ppu_context* c, Addr physics)
{
    const Addr list = physics + 0xD0;
    const Addr data = load32((Addr)c->gpr[2] - 0x7BEC);
    if (physics != s_physics) { s_physics = physics; s_table.used = 0; if (s_table.size) memset((void*)s_table.at, 0, s_table.size * sizeof(Entry)); g_changedAll = true; }
    const int32_t n = (int32_t)load32(list + 4);
    auto giveUp = [&]() {                                  /* (a part this code does not take: the full build; all is new after it) */
        for (int32_t i = 0; i < n; i++)
            if (Entry* e = s_table.find(load32(load32(list) + 4u * (uint32_t)i))) { e->tree = -1; e->link = 0; }
        g_changedAll = true;
        return false;
    };
    if (n < 0) return giveUp();
    if (!n) return true;
    s_table.sweep((uint32_t)n, [](const Entry& e) { return e.tree >= 0; }, [](Entry&) {});       /* (in no tree: as good as new) */
    const Addr keyAt = load32(data - 0x7F68);
    if (load32(keyAt) != kCategoryCode) return giveUp();
    const Vec loStart = loadVec(load32(data - 0x7F60)), hiStart = loadVec(load32(data - 0x7F5C));
    const Addr parts = load32(list);

    /* 1. every part in the list: does its tree have to change? */
    s_going.clear();
    uint32_t into[8] = {0};
    for (int32_t i = 0; i < n; i++) {
        const Addr part = load32(parts + 4u * (uint32_t)i);
        if (i + 1 < n) { const Addr next = load32(parts + 4u * (uint32_t)(i + 1)); prefetch(next); prefetch(next + 0x40); prefetch(load32(next + 0x40)); }
        const Addr body = load32(part + 0x44) ? load32(part + 8) : 0;
        const int32_t tree = body ? (int32_t)load32(body + 4) : -1;
        if (tree < -1 || tree > 7) return giveUp();
        const bool moving = tree == 4 || tree == 5 || tree == 7;
        Going g;
        g.part = part; g.link = load32(part + 4); g.tree = tree;
        Vec lo = zero(), hi = zero();
        if (tree >= 0) {
            if (!partBox(part, moving, loStart, hiStart, lo, hi)) return giveUp();
            const Vec lo3 = _mm_shuffle_ps(lo, lo, _MM_SHUFFLE(2, 2, 1, 0)), hi3 = _mm_shuffle_ps(hi, hi, _MM_SHUFFLE(2, 2, 1, 0));
            if (_mm_movemask_ps(_mm_cmpgt_ps(lo3, hi3)) == 15) {          /* every shape switched off: the node's place */
                const uint64_t lr = c->lr;
                c->gpr[3] = load32(part + 0x24);
                callGame(c, kNodePosition, 0x0029CB38);
                c->lr = lr;
                lo = hi = argVec(c, 2);
                if (!finite3(lo)) return giveUp();
            }
        }
        const uint32_t tag = 0x02FF0000u | ((((((load32(g.link + 8) & 0xFFFFu) << 2) + load32(g.link + 0xC)) << 5) + 0x10u) & 0xFFFFu);
        const Addr leaf = load32(g.link);
        Entry* e = s_table.add(part);
        const bool known = e->link == g.link && e->tree >= 0 && alive(*e, leaf);
        if (known) changed(_mm_min_ps(e->lo, tree >= 0 ? lo : e->lo), _mm_max_ps(e->hi, tree >= 0 ? hi : e->hi));
        else {
            if (leaf) changed(loadVec(leaf), loadVec(leaf + 16));
            if (tree >= 0) changed(lo, hi);
        }
        if (known && e->tree == tree && e->tag == tag && inside(*e, lo, hi)) {
            e->lo = lo; e->hi = hi;
            g_counts.inside++;
            continue;
        }
        /* how far it went since the last time: its margin */
        Vec wideLo = lo, wideHi = hi;
        if (tree >= 0 && moving && known && e->tree == tree) {
            const Vec went = _mm_max_ps(absolute(sub(lo, e->lo)), absolute(sub(hi, e->hi)));
            const Vec m = _mm_min_ps(mulAdd(went, splat(kAhead), splat(kMargin)), splat(kMarginMost));
            wideLo = sub(lo, m); wideHi = add(hi, m);
        } else if (tree >= 0 && moving && e->moves) {
            wideLo = sub(lo, splat(kMargin)); wideHi = add(hi, splat(kMargin));
        }
        e->link = tree >= 0 ? g.link : 0; e->tag = tag; e->tree = tree; e->moves++;
        e->lo = lo; e->hi = hi;
        if (tree >= 0) {
            alignas(16) float l[4], h[4];
            _mm_store_ps(l, wideLo); _mm_store_ps(h, wideHi);
            memcpy(g.w, l, 12); g.w[3] = tag; memcpy(g.w + 4, h, 12); g.w[7] = g.link;
            e->wideLo = wideLo; e->wideHi = wideHi;
            into[tree]++;
        }
        s_going.push(g);
        g_counts.moved++;
    }
    g_counts.builds++; g_counts.dirty += (uint64_t)n;

    /* 2. those parts leave their old places */
    for (uint32_t i = 0; i < s_going.n; i++) {
        const Addr link = s_going[i].link;
        if (const Addr leaf = load32(link)) { store8(leaf + 0xC, kGone); store32(link, 0); }
    }

    /* 3. the trees something goes into; a moving tree that nothing went into for a while is opened to drop the entries
     * of parts that left */
    const Addr allocator = load32(data - 0x8000), balances = load32(data - 0x7F84) + 0x10, random = load32(data - 0x7F64), nodeHeap = load32(data - 0x7FD4);
    const uint64_t lr = c->lr, ctr = c->ctr;
    for (int32_t t = 0; t < 8; t++) {
        const bool moving = t == 4 || t == 5 || t == 7;
        if (!into[t] && !(++s_sinceOpened[t] >= kSweepEvery)) { g_counts.treesLeft++; continue; }
        s_sinceOpened[t] = 0;
        g_counts.treesOpened++;
        c->gpr[3] = allocator;
        callGame(c, kPushBlock, 0x0029C49C);
        c->gpr[3] = random;
        callGame(c, kRandom, 0x0029C4A8);
        const uint32_t seed = (uint32_t)c->gpr[3];
        c->gpr[3] = kTreeBytes; c->gpr[4] = allocator;
        callGame(c, kAllocate4, 0x0029C4C0);
        const Addr tree = (Addr)c->gpr[3];
        box_tree::init(c, tree, seed);
        box_tree::openRoot(c, tree, load32(physics + 0x8C) + 32u * (uint32_t)t, nodeHeap);
        if (moving) { box_tree::openAll(c, tree); box_tree::compact(c, tree); }
        for (uint32_t i = 0; into[t] && i < s_going.n; i++) {
            const Going& g = s_going[i];
            if (g.tree != t) continue;
            store32(g.part + 0x4C, (uint32_t)t);
            box_tree::insertWords(c, tree, g.w);
        }
        if (!moving) {
            for (int32_t k = (int32_t)load32(balances + 4u * (uint32_t)t); k > 0; k--) box_tree::rebalance(c, tree);
            box_tree::compact(c, tree);
        }
        box_tree::finish(c, tree);
        c->gpr[3] = allocator;
        callGame(c, kPopBlock, 0x0029C840);
    }

    /* 4. the list is empty again */
    for (int32_t i = 0; i < n; i++) store32(load32(parts + 4u * (uint32_t)i) + 0x50, 0xFFFFFFFFu);
    c->gpr[3] = list; c->gpr[4] = 0;
    callGame(c, kListClear, 0x0029CA28);
    c->lr = lr; c->ctr = ctr;
    return true;
}

}   /* namespace phys */
}   /* namespace game */
