/* S5, the frame housekeeping of the main thread, as PC code (native/sys5, 2026-12-22; work/maps/main-thread-systems-plan.md §3.4).
 *
 * Group 61 PS3_PC_PARAMTREE: the emitters' parameter tree, 0x38E684 (from emitter_apply_curves 0x1ED3A4, once a frame on every
 * route: 147 nodes with children, 986 validations a frame). The game walks the tree recursively: get_child_range 0x38BED4,
 * then for every child its validation 0x38E478 (which walks the child's parent chain through 0x38BD30, copies the chain's
 * ids into a stack buffer, reverses the buffer to get the chain's root id, then calls an empty function 0x64467C) and the
 * copy of its float (kind 16) / int (kind 17) entries into the emitter's two vectors; then the child's own subtree.
 * Here: the same walk in one PC function, the root id read off the end of the chain (no buffer, no reversal, no call), and
 * no translated call at all (1,280 a frame before). Same stores in the same order (floats copied as bits, as lfs / stfs do).
 * Limits (bounded input): 64 levels, a chain of 4 (the game's own buffer holds 4 ids: a longer one overwrote its saved
 * registers), 4,096 entries a node; past one the call is the game's own (the walk only writes values the tree gives, so the
 * game's run after a partial one ends the same).
 *
 * Group 62 PS3_PC_TIMERS: the timer lists (frame-atlas §3.3).
 *   0x79D34 a timer's start (r3 timer, r4 due time, r5 list: 0 = the clock +4 list, 1 = the clock +0x24 list, other =
 *   none): the fields, an id from the counter 0x79A20, then either the end of the current list (already due: 0x79A70) or
 *   the sorted insert 0x64ECB4 (its only caller) into a deadline-ordered list, which calls the comparator 0x79B40 through a
 *   descriptor for every node it passes: 556 / 357 / 453 translated calls a frame (crowd / fly / fight), 25 timers.
 *   Here: one PC function, the comparator inline (when the descriptor is the game's 0x79B40; another one: the game's
 *   insert); the insert's place is found first and nothing is written before (a list longer than 2^20: the game's).
 *   0x7A1AC the walk of the three lists (9 calls a frame): every item's level (its id against the counter) and, for the
 *   two deadline lists, its time against the clock; due items get vt+0 and vt+4, a released one vt+0xC. The lists stop at
 *   the first item not yet due (they are sorted), so only list 1 is walked whole. Here: the same walk; the callbacks stay
 *   the game's calls; the iterator guard (0xBA3F5C's list) is pushed here as the game does and popped by its own 0x64EBE8.
 *
 * Group 63 PS3_PC_S5LEAVES: small functions under S5's roots with many translated calls a frame (crowd / fly / fight):
 *   0x4CE310 a value type's size (315 / 118 / 233): a jump table of 26 cases that each load a constant; here the table is
 *   read and its target's constant answered (a target not one of the six: the game's).
 *   0x324388 an entity's script queue (133 / 123 / 134): its list flushed (0x292934, the game's) only when the entity owns it.
 *   0x35BE50 an entity's release (51 / 6 / 36): 0x325298 (bit 25 of +0x118 cleared, 0x293B8C told, when it was set) and
 *   0x30C94C (the children of +0x378, vt+0x74 each until one answers other than 1) in one PC function; the calls into
 *   the game stay (0x293B8C, the children's methods).
 *
 * Check (PS3_PC_MAIN1_CHECK=1 or PS3_PC_S5_CHECK=1), lines "[sys5-check]":
 *   0x38E684: both run on the same input, the two vectors compared word by word (the PC run's are kept).
 *   0x79D34: the PC version's plan (id, list, the neighbours, r3) is made first, then the game's runs; every link and
 *   field compared. 0x7A1AC: counted (it runs the game's callbacks: it cannot run twice). 0x4CE310 both ways, r3 compared
 *   (main_thread.cpp's table); 0x324388, 0x35BE50: counted. */
#include <stdio.h>
#include <stdlib.h>

#include "frame_house.h"
#include "nan_check.h"
#include "pc_house.h"

namespace game {
bool groupOn(int group);                                         /* main_thread.cpp */
namespace {

const uint32_t kToc = 0x009DB730;
PC_INLINE uint16_t load16(Addr a) { uint16_t v; memcpy(&v, vm_base + a, 2); return __builtin_bswap16(v); }
PC_INLINE uint64_t wide(int32_t v) { return (uint64_t)(int64_t)v; }

__thread int t_gamePass;                                         /* inside a check's run of the game's version: decline */

struct Counts {
    uint64_t treeCalls, treeNodes, treeStores, treeDeclined, treeKept, treeKeptWords;
    uint64_t starts, startsSorted, startsDue, startsOther, startsSteps, startsGameInsert, startsDeclined, startsFromTail;
    uint64_t walks, walkItems, walkDue, walkReleased;
    uint64_t chkTree, chkTreeOff, chkStart, chkStartOff;
    uint64_t sizes, sizesDeclined, queues, queueFlushes, releases, releaseNotified, releaseChildren;
};
Counts s_n;
#define COUNT(x, n) __atomic_fetch_add(&s_n.x, (uint64_t)(n), __ATOMIC_RELAXED)

/* ==== group 61: the parameter tree ============================================================================== */
const Addr kTreeTables = 0x009AC97C;      /* -> +0 the child ranges (16-bit, by node +0x12), +0x18 the nodes (by 16-bit link) */
enum { kMaxDepth = 64, kMaxChain = 4, kMaxEntries = 4096 };

struct Walk {
    Addr tree, floats, ints;               /* r3 the tree, r5 / r6 -> the two vectors {data, count} */
    uint32_t nodes, stores;
};

/* PS3_PC_PARAMKEEP (row 64, native/left1): the walk is a function of the guest words it reads and nothing else (no call,
 * no clock, no host state): a walk that reads the same words takes the same path and makes the same stores. So the
 * last full walk's read words (each aligned word once, with the value it had) and its stores are kept; the next call
 * with the same arguments compares those words first, and when every one still holds its value it makes the kept stores
 * (the caller 0x1ED23C rebuilt the two vectors from the defaults just before) and gives the kept r3, without visiting a
 * node. One word different: the full walk, which records again. Limits: 16,384 words, 4,096 stores (past them: not kept). */
struct Kept {
    enum { kWords = 16384, kStores = 4096, kHash = 32768 };
    bool valid, recording, overflow;
    Addr tree, node, floats, ints;
    uint64_t r3;
    uint32_t nWords, nStores;
    Addr at[kWords]; uint32_t value[kWords];
    Addr storeAt[kStores]; uint32_t storeValue[kStores]; uint8_t storeFloat[kStores];
    int32_t slot[kHash];                   /* the recording's set of word addresses: index + 1, 0 = empty */
};
Kept s_keep;
PC_INLINE void noteRead(Addr a)
{
    Kept& k = s_keep;
    if (__builtin_expect(!k.recording, 1)) return;
    a &= ~3u;
    uint32_t h = (a * 2654435761u) >> 17;                         /* (kHash = 2^15) */
    for (;;) {
        const int32_t i = k.slot[h];
        if (!i) break;
        if (k.at[i - 1] == a) {
            if (load32(a) != k.value[i - 1]) k.overflow = true;    /* (changed while the walk read it: not kept) */
            return;
        }
        h = (h + 1) & (Kept::kHash - 1);
    }
    if (k.nWords >= Kept::kWords) { k.overflow = true; return; }
    k.at[k.nWords] = a; k.value[k.nWords] = load32(a);
    k.slot[h] = (int32_t)++k.nWords;
}
PC_INLINE void noteStore(Addr a, uint32_t v, bool isFloat)
{
    Kept& k = s_keep;
    if (__builtin_expect(!k.recording, 1)) return;
    if (k.nStores >= Kept::kStores) { k.overflow = true; return; }
    k.storeAt[k.nStores] = a; k.storeValue[k.nStores] = v; k.storeFloat[k.nStores++] = isFloat;
}
PC_INLINE uint8_t rd8(Addr a) { noteRead(a); return load8(a); }
PC_INLINE uint16_t rd16(Addr a) { noteRead(a); if ((a & 3) == 3) noteRead(a + 1); return load16(a); }
PC_INLINE uint32_t rd32(Addr a) { noteRead(a); if (a & 3) noteRead(a + 3); return load32(a); }

/* 0x38BD30: the node's parent through its 16-bit link (-1: none) */
PC_INLINE Addr parentOf(Addr node)
{
    const int16_t link = (int16_t)rd16(node + 6);
    if (link == -1) return 0;
    return rd32(rd32(rd32(kTreeTables) + 0x18) + 4u * (uint32_t)(int32_t)link);
}
/* 0x38E478 (tree, node) -> 0 / 1; -1 = past the limits (the game's call) */
int validate(const Walk& w, Addr node)
{
    if (!node) return -1;                                        /* (the game would read page 0) */
    if ((rd32(node + 4) & 0xFF00FFFFu) == 0x0100FFFFu) return rd8(node + 8) == 1;   /* a kind-1 node without a parent */
    const Addr state = rd32(w.tree + 0x7C);
    if (!state) return 0;
    uint32_t root = 0;
    int n = 0;
    for (Addr p = node; p; p = parentOf(p)) {
        if (++n > kMaxChain) return -1;
        root = rd32(p);                                          /* the chain's ids; the game reverses them and takes the first */
    }
    if ((int32_t)rd32(rd32(state + 0x14) + 0x10) != (int32_t)root) return 0;
    const int8_t kind = (int8_t)rd8(node + 4), v = (int8_t)rd8(node + 8);
    if (kind == 5) return v > 1;
    if (kind == 1 || kind == 3 || kind == 4) return v > 0;
    return 0;
}
/* 0x38E684 (tree, node) -> r3 as the game leaves it; false = past the limits */
bool walk(Walk& w, Addr node, int depth, uint64_t* r3)
{
    if (depth > kMaxDepth) return false;
    const Addr owner = rd32(w.tree);                             /* 0x38BED4's range */
    if (!owner) { *r3 = 0; return true; }
    *r3 = owner;
    const Addr n0 = node ? node : rd32(owner + 0x10);
    const int16_t count = (int16_t)rd16(n0 + 8);
    if (!count) return true;
    const int16_t first = (int16_t)rd16(rd32(rd32(kTreeTables)) + 2u * rd16(n0 + 0x12));
    const int16_t end = (int16_t)(uint16_t)(count + first);
    for (int16_t i = first; i < end; i++) {
        const Addr child = rd32(rd32(w.tree + 8) + 4u * (uint32_t)(int32_t)i);
        w.nodes++;
        const int ok = validate(w, child);
        if (ok < 0) return false;
        *r3 = (uint32_t)ok;
        if (ok && (rd32(child + 0x20) & 0x30000u)) {
            uint32_t k = 0;
            for (Addr p = rd32(child + 0x18); p;) {
                if (++k > kMaxEntries) return false;
                const int8_t kind = (int8_t)rd8(p + 4);
                if (kind == 16) {
                    const Addr next = rd32(p), to = rd32(w.floats) + 4u * rd32(p + 8);
                    const uint32_t bits = rd32(p + 0xC);
                    store32(to, bits);
                    noteStore(to, bits, true);
                    if (__builtin_expect(g_nanCheck, 0) && nanBits(bits)) nanHitAt(kParamTreeGroup, "param_tree_apply", "float entry", to, bits);
                    w.stores++;
                    p = next;
                } else {
                    if (kind == 17) {
                        const Addr to = rd32(w.ints) + 4u * rd32(p + 8);
                        const uint32_t v = rd32(p + 0xC);
                        store32(to, v);
                        noteStore(to, v, false);
                        w.stores++;
                    }
                    p = rd32(p);
                }
            }
        }
        if (const Addr sub = rd32(child + 0x1C))
            if (!walk(w, sub, depth + 1, r3)) return false;
    }
    return true;
}

/* ==== group 62: the timers ===================================================================================== */
/* globals (0x9A86F4 is the TOC's base for these functions: lwz rX,-0x7EF4(r2)) */
const Addr kCounterAt = 0x009A06F4;       /* -> {+0 the next id, +4 the current due list or 0} */
const Addr kDefaultDueAt = 0x009A06F8;    /* -> the due list when +4 above is 0 */
const Addr kGuardHeadAt = 0x009A06FC;     /* -> the iterator guards' head (0xBA3F5C) */
const Addr kScaleAt = 0x009A0700;         /* float: ticks -> the deadline's unit (1/1440) */
const Addr kZeroAt = 0x009A0708;          /* float: the threshold (0.0) */
const Addr kVtableAt = 0x009A0710;        /* -> the timer's vtable */
const Addr kClockAt = 0x009A0714;         /* -> the clocks: +4, +0x24 */
const Addr kList2OwnerAt = 0x009A0718, kList2At = 0x009A071C, kCompareAt = 0x009A0720, kList3OwnerAt = 0x009A0724, kList3At = 0x009A0728;
const uint32_t kCompareCode = 0x00079B40, kGuardPop = 0x0064EBE8, kSortedInsert = 0x0064ECB4;

/* 0x79B40 (the new timer as {time, id}, a listed one) -> < 0: before it */
PC_INLINE int32_t compareTimer(uint32_t time, uint32_t id, Addr other, float scale, float zero)
{
    const float d = (float)(int32_t)(time - load32(other + 0x10)) * scale;
    if (d < zero) return -1;
    if (d > zero) return 1;
    return (int32_t)(id - load32(other + 0x14));
}

struct Plan {
    int kind;                    /* 0 = no list, 1 = sorted insert, 2 = due list, 3 = the game's insert (another comparator) */
    Addr owner, list, before;    /* before: the node it goes in front of (0 = the end) */
    uint32_t id;
    uint64_t r3;
    uint32_t steps;
    bool fromTail;
};
/* what 0x79D34 will do, from the current state, nothing written; false = the game's (a list past 2^20 nodes) */
bool planStart(Addr timer, uint32_t time, int32_t which, Plan* p)
{
    const Addr counter = load32(kCounterAt);
    p->id = load32(counter);
    p->r3 = wide((int32_t)p->id);
    p->kind = 0; p->owner = 0; p->list = 0; p->before = 0; p->steps = 0; p->fromTail = false;
    (void)timer;
    if (which != 0 && which != 1) return true;
    const uint32_t now = load32(load32(kClockAt) + (which ? 0x24u : 4u));
    if ((int32_t)now < (int32_t)time) {                          /* in the future: by deadline, then by id */
        p->owner = load32(which ? kList3OwnerAt : kList2OwnerAt);
        p->list = load32(which ? kList3At : kList2At);
        const Addr cmp = load32(kCompareAt);
        if (load32(cmp) != kCompareCode) { p->kind = 3; return true; }
        p->kind = 1;
        p->r3 = p->list;
        const float scale = loadFloat(kScaleAt), zero = loadFloat(kZeroAt);
        if (groupOn(kTimerTailGroup) && load32(p->list + 4)) {
            /* PS3_PC_TIMERTAIL (row 65, native/left1): from the tail. The list is in the comparator's order (only this
             * insert puts timers in it; 0x7A75C / the walk take them out; a listed timer's +0x10 / +0x14 are written only
             * here, before it is linked; the game's own walk 0x7A1AC stops at the first one not due on that order), so
             * "goes in front of the first n with compare < 0" is "goes after the last n with compare >= 0", and a new
             * timer (its id the newest) mostly belongs at or near the end. r3 = the compare the game's forward scan made
             * last: with the node it goes in front of, or with the tail. */
            Addr before = 0;
            int32_t rBefore = 0;
            for (Addr n = load32(p->list + 4); n; n = load32(n + 0x1C)) {
                if (++p->steps > (1u << 20)) return false;
                const int32_t r = compareTimer(time, p->id, n, scale, zero);
                if (r >= 0) { if (!before) p->r3 = wide(r); break; }
                before = n; rBefore = r;
            }
            p->before = before;
            if (before) p->r3 = wide(rBefore);
            p->fromTail = true;
            return true;
        }
        for (Addr n = load32(p->list); n; n = load32(n + 0x18)) {
            if (++p->steps > (1u << 20)) return false;
            const int32_t r = compareTimer(time, p->id, n, scale, zero);
            p->r3 = wide(r);
            if (r < 0) { p->before = n; break; }
        }
        return true;
    }
    p->kind = 2;                                                 /* due already: the end of the current due list */
    const Addr cur = load32(counter + 4);
    p->list = p->owner = cur ? cur : load32(kDefaultDueAt);
    p->r3 = p->list;
    return true;
}
void applyStart(ppu_context* c, Addr timer, uint32_t time, const Plan& p)
{
    store32(timer + 4, 0);
    store32(timer + 0xC, 0);
    store32(timer + 8, 0);
    store32(timer + 0x10, time);
    store32(timer, load32(kVtableAt));
    const Addr counter = load32(kCounterAt);
    store32(counter, p.id + 1);                                  /* 0x79A20 */
    store32(timer + 0x14, p.id);
    store32(timer + 0x20, 0);
    store32(timer + 0x1C, 0);
    store32(timer + 0x18, 0);
    uint64_t r3 = p.r3;
    if (p.kind == 1 || p.kind == 3) {
        store32(timer + 0x20, p.owner);
        if (p.kind == 3) {                                       /* another comparator: the game's insert */
            c->gpr[3] = p.list; c->gpr[4] = 0x18; c->gpr[5] = timer; c->gpr[6] = load32(kCompareAt);
            call(c, Method{kSortedInsert, kToc}, 0x00079E8C);
            r3 = c->gpr[3];
            COUNT(startsGameInsert, 1);
        } else if (p.before) {                                   /* 0x64ECB4: in front of the first one it sorts before */
            if (load32(p.list) == p.before) {
                store32(p.before + 0x1C, timer);
                store32(timer + 0x18, p.before);
                store32(p.list, timer);
            } else {
                const Addr prev = load32(p.before + 0x1C);
                store32(timer + 0x18, p.before);
                store32(timer + 0x1C, prev);
                store32(p.before + 0x1C, timer);
                store32(prev + 0x18, timer);
            }
        } else {                                                 /* at the end */
            const Addr tail = load32(p.list + 4);
            if (!tail) store32(p.list, timer);
            else { store32(timer + 0x1C, tail); store32(tail + 0x18, timer); }
            store32(p.list + 4, timer);
        }
    } else if (p.kind == 2) {                                    /* 0x79A70's list, at its end */
        const Addr tail = load32(p.list + 4);
        store32(timer + 0x20, p.list);
        if (!tail) { store32(p.list, timer); store32(p.list + 4, timer); }
        else {
            store32(tail + 0x18, timer);
            store32(timer + 0x1C, load32(p.list + 4));
            store32(p.list + 4, timer);
        }
    }
    store32(timer + 4, load32(timer + 4) + 1);                   /* the list's reference */
    c->gpr[3] = r3;
}

/* one of the three lists under the guard record rec (rec+0 = the cursor: the address of the next link) */
struct Sites { uint32_t slot0, slot4, releaseDue, releaseOther; };   /* the game's return addresses of its calls (lr names the site) */
/* press: a button went down in this frame, so held script waits may be due before what stands in front of them (pc_house.h) */
void walkList(ppu_context* c, Addr rec, int32_t level, Addr clock, uint32_t clockOff, float zero, float scale, const Sites& at, bool press)
{
    for (;;) {
        const Addr item = load32(load32(rec));
        if (!item) return;
        store32(rec, item + 0x18);
        COUNT(walkItems, 1);
        const Addr refs = item + 4;
        const uint32_t was = load32(refs);
        store32(refs, was + 1);
        if (clock) {
            const float d = (float)(int32_t)(load32(item + 0x10) - load32(clock + clockOff)) * scale;
            if (d > zero && !(press && held_wait_over(item))) {  /* not due yet: the rest of the list is later */
                store32(refs, was);
                if (!was) { COUNT(walkReleased, 1); c->gpr[3] = item; call(c, method(item, 0xC), at.releaseOther); }
                if (press && d <= (float)kHeldTicks * scale) continue;       /* (a held wait may follow) */
                return;
            }
        }
        if ((int32_t)load32(item + 0x14) <= level) {             /* started before this walk: due */
            COUNT(walkDue, 1);
            const bool held = held_wait_enter(item);             /* (C5: a script's held wait sees its own time step) */
            c->gpr[3] = item;
            call(c, method(item, 0), at.slot0);
            c->gpr[3] = item;
            call(c, method(item, 4), at.slot4);
            if (held) held_wait_leave();
            const uint32_t left = load32(refs) - 1;
            store32(refs, left);
            if (!left) { COUNT(walkReleased, 1); c->gpr[3] = item; call(c, method(item, 0xC), at.releaseDue); }
        } else {
            store32(refs, was);
            if (!was) { COUNT(walkReleased, 1); c->gpr[3] = item; call(c, method(item, 0xC), at.releaseOther); }
        }
    }
}

/* ==== group 63 =================================================================================================== */
const Addr kSizeTableAt = 0x009B07FC;     /* -> 0x4CE310's jump table: 26 offsets from its own address */

}   /* namespace */

/* ---- group 63 ---- */
bool type_size(ppu_context* c)
{
    const uint32_t type = argInt(c, 3);
    COUNT(sizes, 1);
    if (type > 0x19) { returnInt(c, 0); return true; }
    const Addr table = load32(kSizeTableAt);
    int32_t v;
    switch (table + (uint32_t)(int32_t)load32(table + 4u * type)) {
    case 0x004CE3A4: v = 0; break;
    case 0x004CE3B4: v = 1; break;
    case 0x004CE3BC: v = 4; break;
    case 0x004CE3C4: v = 0x10; break;
    case 0x004CE3CC: v = 8; break;
    case 0x004CE3D4: v = 0x40; break;
    default: COUNT(sizesDeclined, 1); return false;
    }
    returnInt(c, v);
    return true;
}
void script_queue_flush(ppu_context* c)
{
    const Addr e = argInt(c, 3), list = load32(e + 0x138);
    COUNT(queues, 1);
    c->gpr[3] = list;
    if (!list || load32(list) != e + 0x130) return;
    COUNT(queueFlushes, 1);
    StackFrame f(c, 0);
    call(c, Method{0x00292934, kToc}, 0x003243C8);
}
void entity_release(ppu_context* c)
{
    const Addr e = argInt(c, 3);
    COUNT(releases, 1);
    StackFrame f(c, 0);
    const uint32_t flags = load32(e + 0x11C);                    /* 0x325298: bit 25 of the double word +0x118 */
    if (flags & (1u << 25)) {
        COUNT(releaseNotified, 1);
        store32(e + 0x11C, flags & ~(1u << 25));
        c->gpr[3] = load32(e + 0x138);
        call(c, Method{0x00293B8C, kToc}, 0x003252CC);
    }
    const Addr o = load32(e + 0x378);                            /* 0x30C94C: the children until one answers other than 1 */
    uint64_t r = 1;
    for (Addr ch = load32(o + 0x38); ch; ch = load32(ch + 0x28)) {
        COUNT(releaseChildren, 1);
        c->gpr[3] = ch;
        call(c, method(ch, 0x74), 0x0030C98C);
        r = (uint64_t)(int64_t)(int32_t)c->gpr[3];
        if ((int32_t)r != 1) break;
    }
    c->gpr[3] = r;
}

/* ---- group 61 ---- */
bool param_tree_apply(ppu_context* c)
{
    if (t_gamePass) return false;
    Walk w{argInt(c, 3), argInt(c, 5), argInt(c, 6), 0, 0};
    uint64_t r3 = 0;
    COUNT(treeCalls, 1);
    Kept& k = s_keep;
    const bool keep = groupOn(kParamKeepGroup);
    if (keep && k.valid && k.tree == w.tree && k.node == argInt(c, 4) && k.floats == w.floats && k.ints == w.ints) {
        uint32_t i = 0;
        while (i < k.nWords && load32(k.at[i]) == k.value[i]) i++;
        COUNT(treeKeptWords, i < k.nWords ? i + 1 : i);
        if (i == k.nWords) {                                     /* every word the walk read is as it was: its stores, its r3 */
            for (uint32_t s = 0; s < k.nStores; s++) {
                store32(k.storeAt[s], k.storeValue[s]);
                if (__builtin_expect(g_nanCheck, 0) && k.storeFloat[s] && nanBits(k.storeValue[s]))
                    nanHitAt(kParamTreeGroup, "param_tree_apply", "float entry (kept)", k.storeAt[s], k.storeValue[s]);
            }
            COUNT(treeKept, 1);
            COUNT(treeStores, k.nStores);
            c->gpr[3] = k.r3;
            return true;
        }
    }
    if (keep) {
        k.valid = false; k.recording = true; k.overflow = false; k.nWords = 0; k.nStores = 0;
        memset(k.slot, 0, sizeof k.slot);
    }
    const bool ok = walk(w, argInt(c, 4), 0, &r3);
    if (keep) {
        k.recording = false;
        k.valid = ok && !k.overflow;
        k.tree = w.tree; k.node = argInt(c, 4); k.floats = w.floats; k.ints = w.ints; k.r3 = r3;
    }
    COUNT(treeNodes, w.nodes);
    COUNT(treeStores, w.stores);
    if (!ok) { COUNT(treeDeclined, 1); return false; }
    c->gpr[3] = r3;
    return true;
}

/* ---- group 62 ---- */
bool timer_start(ppu_context* c)
{
    if (t_gamePass) return false;
    const Addr timer = argInt(c, 3);
    const int32_t which = (int32_t)argInt(c, 5);
    const uint32_t time = script_wait_due(c, argInt(c, 4), which, load32(load32(kCounterAt)));   /* (C5) */
    Plan p;
    if (!planStart(timer, time, which, &p)) { COUNT(startsDeclined, 1); return false; }
    applyStart(c, timer, time, p);
    COUNT(starts, 1);
    if (p.kind == 1) { COUNT(startsSorted, 1); COUNT(startsSteps, p.steps); if (p.fromTail) COUNT(startsFromTail, 1); }
    else if (p.kind == 2) COUNT(startsDue, 1);
    else if (p.kind == 0) COUNT(startsOther, 1);
    return true;
}

void timer_lists_run(ppu_context* c)
{
    const Addr owner = argInt(c, 3);
    COUNT(walks, 1);
    const uint32_t next = load32(load32(kCounterAt));
    const int32_t level = next ? (int32_t)(next - 1) : -1;       /* ids below the counter: started before this walk */
    const Addr head = load32(kGuardHeadAt);
    StackFrame f(c, 0x10);
    const Addr rec = f.room();                                   /* the iterator guard: {cursor, next guard} */
    const bool press = held_waits_press();
    static const uint32_t kOff[3] = {0x20, 0x28, 0x30};
    static const Sites kAt[3] = {{0x0007A5C8, 0x0007A5EC, 0x0007A63C, 0x0007A288}, {0x0007A564, 0x0007A588, 0x0007A37C, 0x0007A37C},
                                 {0x0007A500, 0x0007A524, 0x0007A470, 0x0007A470}};
    for (int k = 0; k < 3; k++) {
        float zero = 0, scale = 0;
        Addr clock = 0;
        if (k) { zero = loadFloat(kZeroAt); scale = loadFloat(kScaleAt); clock = load32(kClockAt); }
        if (timer_skip_on()) {                                   /* (C5) nothing to run or release: no guard, no walk */
            const Addr first = load32(owner + kOff[k]);
            if (!first) continue;
            if (clock && load32(first + 4) && (float)(int32_t)(load32(first + 0x10) - load32(clock + (k == 1 ? 4u : 0x24u))) * scale > (press ? (float)kHeldTicks * scale : zero)) continue;
        }
        store32(rec + 4, load32(head));
        store32(rec, owner + kOff[k]);
        store32(head, rec);
        walkList(c, rec, level, clock, k == 1 ? 4u : 0x24u, zero, scale, kAt[k], press);
        c->gpr[3] = rec;
        call(c, Method{kGuardPop, kToc}, k == 0 ? 0x0007A2C4 : k == 1 ? 0x0007A3B8 : 0x0007A4A8);
    }
}

/* ---- checks ---- */
void param_tree_apply_check(ppu_context* c, ppu_hook_body body)
{
    const ppu_context entry = *c;
    const Addr fv = load32(argInt(c, 5)), iv = load32(argInt(c, 6));
    uint32_t nf = load32(argInt(c, 5) + 4), ni = load32(argInt(c, 6) + 4);
    if (nf > 256 || fv < 0x10000u) nf = fv < 0x10000u ? 0 : 256;          /* (a vector not set: nothing to compare) */
    if (ni > 256 || iv < 0x10000u) ni = iv < 0x10000u ? 0 : 256;
    static uint8_t before[2][1024], game[2][1024];
    memcpy(before[0], vm_base + fv, 4 * nf); memcpy(before[1], vm_base + iv, 4 * ni);
    t_gamePass = 1;                                              /* (its own calls of itself: the game's too) */
    runBody(c, body);
    t_gamePass = 0;
    const uint64_t gameR3 = c->gpr[3];
    memcpy(game[0], vm_base + fv, 4 * nf); memcpy(game[1], vm_base + iv, 4 * ni);
    *c = entry;                                                  /* the real context, put back (game_memory.h "check passes") */
    memcpy(vm_base + fv, before[0], 4 * nf); memcpy(vm_base + iv, before[1], 4 * ni);
    if (!param_tree_apply(c)) runBody(c, body);
    COUNT(chkTree, 1);
    const bool off = memcmp(game[0], vm_base + fv, 4 * nf) || memcmp(game[1], vm_base + iv, 4 * ni) || (uint32_t)gameR3 != (uint32_t)c->gpr[3];
    if (off) {
        static int shown;
        COUNT(chkTreeOff, 1);
        if (shown++ < 6) {
            fprintf(stderr, "[sys5-check] param_tree_apply(%08X, %08X): not the same (r3 game %08X pc %08X)\n", argInt(&entry, 3), argInt(&entry, 4),
                    (uint32_t)gameR3, (uint32_t)c->gpr[3]);
            for (uint32_t k = 0; k < nf + ni; k++) {
                const uint8_t* g = k < nf ? game[0] + 4 * k : game[1] + 4 * (k - nf);
                const Addr at = k < nf ? fv + 4 * k : iv + 4 * (k - nf);
                if (memcmp(g, vm_base + at, 4)) fprintf(stderr, "    %s[%u] game %08X pc %08X\n", k < nf ? "float" : "int", k < nf ? k : k - nf, __builtin_bswap32(*(const uint32_t*)g), load32(at));
            }
        }
    }
}

void timer_start_check(ppu_context* c, ppu_hook_body body)
{
    const Addr timer = argInt(c, 3);
    const uint32_t time = argInt(c, 4);
    const int32_t which = (int32_t)argInt(c, 5);
    Plan p;
    const bool planned = planStart(timer, time, which, &p);
    const Addr prevBefore = p.before ? load32(p.before + 0x1C) : (p.list ? load32(p.list + 4) : 0);
    t_gamePass = 1;
    runBody(c, body);
    t_gamePass = 0;
    if (!planned || p.kind == 3) return;
    COUNT(chkStart, 1);
    const Addr next = load32(timer + 0x18), prev = load32(timer + 0x1C);
    bool off = load32(timer + 0x14) != p.id || load32(timer + 0x10) != time || load32(timer + 4) != 1 || load32(timer) != load32(kVtableAt)
               || (uint32_t)c->gpr[3] != (uint32_t)p.r3 || load32(load32(kCounterAt)) != p.id + 1;
    if (p.kind == 0) off = off || load32(timer + 0x20) || next || prev;
    else {
        off = off || load32(timer + 0x20) != p.owner || next != p.before;
        if (p.kind == 1) off = off || prev != prevBefore || (prev ? load32(prev + 0x18) != timer : load32(p.list) != timer)
                              || (p.before ? load32(p.before + 0x1C) != timer : load32(p.list + 4) != timer);
        else off = off || prev != prevBefore || load32(p.list + 4) != timer || (prev ? load32(prev + 0x18) != timer : load32(p.list) != timer);
    }
    if (off) {
        static int shown;
        COUNT(chkStartOff, 1);
        if (shown++ < 6)
            fprintf(stderr, "[sys5-check] timer_start(%08X, %08X, %d): game id %08X list %08X next %08X prev %08X r3 %08X; pc id %08X list %08X next %08X prev %08X r3 %08X (kind %d)\n",
                    timer, time, which, load32(timer + 0x14), load32(timer + 0x20), next, prev, (uint32_t)c->gpr[3], p.id, p.owner, p.before, prevBefore,
                    (uint32_t)p.r3, p.kind);
    }
}

void frame_house_check_report()
{
    if (s_n.chkTree || s_n.chkStart)
        fprintf(stderr, "[sys5-check] param_tree_apply %llu calls, %llu not the same; timer_start %llu, %llu not the same; timer walks %llu (counted)\n",
                (unsigned long long)s_n.chkTree, (unsigned long long)s_n.chkTreeOff, (unsigned long long)s_n.chkStart, (unsigned long long)s_n.chkStartOff,
                (unsigned long long)s_n.walks);
    frame_house_report();
}
void frame_house_report()
{
    fprintf(stderr, "[sys5] param tree: %llu walks (%llu kept: %llu words compared), %llu nodes, %llu stores, %llu left to the game; timers: %llu starts (%llu sorted, %.1f nodes passed each, %llu from the tail; "
            "%llu due; %llu none; %llu game inserts; %llu left to the game), %llu list walks, %llu items, %llu due, %llu released\n",
            (unsigned long long)s_n.treeCalls, (unsigned long long)s_n.treeKept, (unsigned long long)s_n.treeKeptWords, (unsigned long long)s_n.treeNodes,
            (unsigned long long)s_n.treeStores, (unsigned long long)s_n.treeDeclined,
            (unsigned long long)s_n.starts, (unsigned long long)s_n.startsSorted, s_n.startsSorted ? (double)s_n.startsSteps / (double)s_n.startsSorted : 0.0,
            (unsigned long long)s_n.startsFromTail,
            (unsigned long long)s_n.startsDue, (unsigned long long)s_n.startsOther, (unsigned long long)s_n.startsGameInsert, (unsigned long long)s_n.startsDeclined,
            (unsigned long long)s_n.walks, (unsigned long long)s_n.walkItems, (unsigned long long)s_n.walkDue, (unsigned long long)s_n.walkReleased);
    fprintf(stderr, "[sys5] leaves: %llu type sizes (%llu left to the game), %llu script queues (%llu flushed), %llu entity releases (%llu told 0x293B8C, %llu children)\n",
            (unsigned long long)s_n.sizes, (unsigned long long)s_n.sizesDeclined, (unsigned long long)s_n.queues, (unsigned long long)s_n.queueFlushes,
            (unsigned long long)s_n.releases, (unsigned long long)s_n.releaseNotified, (unsigned long long)s_n.releaseChildren);
    pc_house_report();
    fflush(stderr);
}

}   /* namespace game */
