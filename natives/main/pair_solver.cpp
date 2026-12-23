/* The contact solver's driver 0x4BB070 as PC code (physics_s6.h, group 72 PS3_PC_PAIRSOLVE).
 *
 * 0x4BB070 (r3 physics P, r4 flags), twice a frame from the world tick:
 *   1. the bodies of P's lists +0xC0 and +0xC8 (linked by +0x58) into an array (the game's {pointer, count, 5, room}
 *      on its stack, grown by 0x6E49C0; here grown once to the count);
 *   2. 0x4B8A74, the pending pairs (the game's);
 *   3. islands (0x4B7924): every body's +0x68 = itself; per contact node of a body whose other body is of type 6 / 7
 *      and of the same kind (6 signed bits of +8), the two roots (0x2920AC: find with path compression) are joined, the
 *      lower address under the higher; then every body's root is found once more;
 *   4. the array sorted by (kind, root) with the game's qsort (0x629138 with the comparator 0x4B7650: it was called
 *      30-805 times a frame as translated code; here the keys are read once and the same algorithm compares them);
 *   5. 0x4BAC94: per island (a run of equal +0x68) its contacts are gathered (0x4B7690, at most 512) and, past 76,
 *      the game's partition 0x4B8D80 / qsort split the island; the filter 0x4BAB04 drops the flags no contact needs
 *      and the game's solver 0x4B9FCC runs on what is left; the island's bodies are marked done (+0x70: 2 waiting,
 *      1 this island, 0 done, -1 at the end); then P's +0x54 list of woken bodies is emptied (0x4E73F8 / 0x4E7568 /
 *      0x1BF4C4, the game's);
 *   6. every body's +0x68 back to 0, the array freed.
 * The guest stack frames of 0x4BB070 (0xB0) and 0x4BAC94 (0x8F0: +0x74 / +0x78 the island's first / end, +0x80 the
 * contacts' {pointer, count}, +0x90 room for 512) are kept: the game's functions get the same pointers.
 * The one float computed: the filter's dot product of a contact's +0xB0 and +0xA0 (three lanes, each product rounded,
 * added (0 + 1) + 2 as the game's vector unit adds them) for a compare with -5. */
#include <stdio.h>
#include <stdlib.h>

#include "physics_s6.h"
#include "game_sort.h"
#include "pc_physics.h"
#include "main3_stats.h"

namespace game {
namespace {

enum : uint32_t {
    kReserve = 0x006E49C0, kPendingPairs = 0x004B8A74, kIslands = 0x004B7924, kGroups = 0x004BAC94, kGather = 0x004B7690,
    kPartition = 0x004B8D80, kQsort = 0x00629138, kFilter = 0x004BAB04, kSolve = 0x004B9FCC, kSlotAdd = 0x004E73F8,
    kSlotRemove = 0x004E7568, kWake = 0x001BF4C4, kFreePtr = 0x004CF0A4, kIslandOrder = 0x004B7650,
};
static const Addr kConsts = 0x009B8194;              /* r30 of 0x4BB070 / 0x4BAC94 / 0x4BAB04 (TOC -0x7944) */
static const uint32_t kRoom = 0x10000;               /* bodies a call (the game's array has no limit; never near) */

PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress); }
PC_INLINE int32_t kindOf(Addr body) { return (int32_t)(load32(body + 8) << 16) >> 26; }

static Main3Stat s_statSteps = {"s6 pair solver: bodies (items), game calls (game)"};
static Main3Stat s_statIslands = {"s6 pair solver islands: contacts gathered (items), solver calls (game)"};

/* +0x68 as islands() reads and writes it: guest memory, or (the check) a table in front of it */
struct Links {
    enum { kSize = 1 << 14 };
    bool dry;
    struct E { Addr at; uint32_t v; } e[kSize];
    uint32_t used;
    uint32_t get(Addr b)
    {
        if (dry) for (uint32_t h = (b * 2654435761u) >> 18;; h = (h + 1) & (kSize - 1)) { if (e[h].at == b) return e[h].v; if (!e[h].at) break; }
        return load32(b + 0x68);
    }
    void set(Addr b, uint32_t v)
    {
        if (!dry) { store32(b + 0x68, v); return; }
        for (uint32_t h = (b * 2654435761u) >> 18;; h = (h + 1) & (kSize - 1))
            if (e[h].at == b || !e[h].at) { if (!e[h].at) { if (used >= kSize / 2) return; used++; } e[h].at = b; e[h].v = v; return; }
    }
    void clear() { if (used) memset(e, 0, sizeof e); used = 0; }
};
static Links s_real{false}, s_dry{true};

/* 0x2920AC: the root of x (+0x68 chains end at a body that points at itself); every body on the way then points at it */
static Addr findRoot(Links& m, Addr x)
{
    Addr r = x;
    for (uint32_t guard = 0; r != m.get(r) && guard < kRoom; guard++) r = m.get(r);
    Addr next = m.get(x);
    if (r != next) {
        Addr at = x;
        for (uint32_t guard = 0; guard < kRoom; guard++) { m.set(at, r); at = next; next = m.get(next); if (r == next) break; }
    }
    return r;
}
/* 0x4B7924 on the bodies A[0..n) */
static void islands(Links& m, const Addr* A, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) m.set(A[i], A[i]);
    for (uint32_t i = 0; i < n; i++) {
        const Addr b = A[i];
        const int32_t kind = kindOf(b);
        uint32_t guard = 0;
        for (Addr node = load32(b + 0x7C); node && guard < 0x100000u; node = load32(node + 8), guard++) {
            if (!load32(load32(node))) continue;
            const Addr other = load32(node + 4);
            if (load32(other + 4) - 6u > 1u || kindOf(other) != kind) continue;
            const Addr rb = findRoot(m, b), ro = findRoot(m, other);
            if (rb > ro) m.set(ro, rb);
            else if (rb < ro) m.set(rb, ro);
        }
    }
    for (uint32_t i = 0; i < n; i++) findRoot(m, A[i]);
}
/* 0x4B7650 on keys read once */
struct IslandKey { Addr body; int32_t kind; uint32_t root; };
struct IslandOrder { int32_t operator()(const IslandKey& a, const IslandKey& b) const { const int32_t d = a.kind - b.kind; return d ? d : (int32_t)(a.root - b.root); } };
static void sortIslands(Links& m, Addr* A, uint32_t n)
{
    static IslandKey keys[kRoom];
    for (uint32_t i = 0; i < n; i++) keys[i] = IslandKey{A[i], kindOf(A[i]), m.get(A[i])};
    GameSort<IslandKey, IslandOrder> s{keys, IslandOrder{}};
    s.sort(0, n, n);
    for (uint32_t i = 0; i < n; i++) A[i] = keys[i].body;
}
/* 0x4B7690: the contacts of bodies[0..n) with the bodies not yet done, appended to the list {pointer at +0, count +4}
 * (stops at 512); returns the count. out = 0: into `into` only (the check) */
static uint32_t gather(uint32_t flags, int32_t n, Addr bodies, Addr list, uint32_t count, Addr* into)
{
    const Addr to = list ? load32(list) : 0;
    for (int32_t i = 0; i < n; i++) {
        const Addr b = load32(bodies + 4 * (uint32_t)i);
        for (Addr node = load32(b + 0x7C); node; node = load32(node + 8)) {
            const Addr other = load32(node + 4);
            const int32_t state = (int32_t)load32(other + 0x70);
            if (state > 1 || (state == 1 && b > other)) continue;
            for (Addr k = load32(load32(node)); k; k = load32(k + 0xF0)) {
                const Addr b1 = load32(load32(k) + 4), b2 = load32(load32(k + 0x50) + 4);
                if (!b1 || !b2) continue;
                if (load32(load32(b1) + 0x24) != load32(k + 0xC) || load32(load32(b2) + 0x24) != load32(k + 0x5C)) continue;
                if (!((b == b1 && other == b2) || (other == b1 && b == b2))) continue;
                if (load32(k + 0xD0) == 0x15 || !(flags & load32(k + 0xC0))) continue;
                if ((int32_t)count > 0x1FF) return count;
                if (list) store32(to + 4 * count, k);
                if (into) into[count] = k;
                count++;
                if (list) store32(list + 4, count);
            }
        }
    }
    return count;
}
/* 0x4BAB04: the flags the solver still needs (0 = it is not called) */
static uint32_t filter(uint32_t flags, int32_t n, Addr bodies, int32_t count, Addr contacts)
{
    if (flags & 1) {
        if (!count || n <= 0) return 0;
        for (int32_t i = 0; i < n; i++)
            if (load32(load32(bodies + 4 * (uint32_t)i) + 4) != 6) return flags;
        return 0;
    }
    if (flags & 4) {
        const float limit = loadFloat(kConsts - 0x7F48);   /* (0x9B024C) */
        bool keep = false;
        for (int32_t i = 0; i < count && !keep; i++) {
            const Addr k = load32(contacts + 4 * (uint32_t)i);
            keep = (load32(k + 0xC0) & 4) && loadFloat(k + 0xC4) < limit;
        }
        if (!keep) flags &= ~4u;
    }
    if (flags & 2) {
        bool keep = false;
        for (int32_t i = 0; i < count && !keep; i++) {
            const Addr k = load32(contacts + 4 * (uint32_t)i);
            if (!(load32(k + 0xC0) & 2)) continue;
            float x[3];                                         /* vmaddfp(+0xB0, +0xA0, 0): the lanes' products, then (0 + 1) + 2 */
            for (int j = 0; j < 3; j++) x[j] = loadFloat(k + 0xB0 + 4 * j) * loadFloat(k + 0xA0 + 4 * j);
            const volatile float sum = (x[0] + x[1]) + x[2];
            keep = sum < -5.0f;
        }
        if (!keep) flags &= ~2u;
    }
    return flags;
}

}   /* namespace */

void pair_solve_step(ppu_context* c)
{
    if (phys::g_on.solver && phys::islands_run(c)) return;     /* (pc_physics.h) */
    const uint64_t lr = c->lr;
    const Addr phys = argInt(c, 3);
    const uint32_t flags = argInt(c, 4);
    StackFrame outer(c, 0xB0 - 0x70);
    const Addr arr = (Addr)c->gpr[1] + 0x70;
    store32(arr + 0, 0); store32(arr + 4, 0); store32(arr + 8, 5); store32(arr + 0xC, 0);
    /* 1. the bodies */
    static Addr A[kRoom];
    uint32_t n = 0;
    for (uint32_t list = 0xC0; list <= 0xC8; list += 8)
        for (Addr b = load32(phys + list); b && n < kRoom; b = load32(b + 0x58)) A[n++] = b;
    uint64_t gameCalls = 0;
    if (n) { c->gpr[3] = arr; c->gpr[4] = n; callGame(c, kReserve, 0x004B78F0); gameCalls++; }
    /* 2. the pending pairs (the game's) */
    c->gpr[3] = phys;
    callGame(c, kPendingPairs, 0x004BB0E4); gameCalls++;
    /* 3, 4. islands, their order */
    islands(s_real, A, n);
    sortIslands(s_real, A, n);
    const Addr bodies = load32(arr);
    for (uint32_t i = 0; i < n; i++) store32(bodies + 4 * i, A[i]);
    store32(arr + 4, n);
    /* 5. per island: contacts, filter, the solver (0x4BAC94's frame) */
    {
        StackFrame inner(c, 0x8F0 - 0x70);
        const Addr sp = (Addr)c->gpr[1], list = sp + 0x80;
        for (uint32_t i = 0; i < n; i++) store32(load32(bodies + 4 * i) + 0x70, 2);
        store32(sp + 0x74, 0); store32(list, sp + 0x90); store32(list + 4, 0);
        uint64_t gathered = 0, solves = 0;
        for (uint32_t start = 0; start < n;) {
            const uint32_t key = load32(load32(bodies + 4 * start) + 0x68);
            uint32_t end = start;
            store32(sp + 0x78, end);
            for (uint32_t left = start + 1 > n ? 1 : n - start; left; left--) {
                const Addr b = load32(bodies + 4 * end);
                if (load32(b + 0x68) != key) break;
                end++;
                store32(b + 0x70, 1);
                store32(sp + 0x78, end);
            }
            uint32_t first = load32(sp + 0x74), count;
            for (;;) {
                store32(list + 4, 0);
                count = gather(flags, (int32_t)(end - first), bodies + 4 * first, list, 0, 0);
                if ((int32_t)count <= 0x4C) break;
                /* past 76 contacts: the game splits the island (and may reorder the array) */
                c->gpr[3] = phys; c->gpr[4] = bodies; c->gpr[5] = sp + 0x74; c->gpr[6] = sp + 0x78;
                callGame(c, kPartition, 0x004BAE00); gameCalls++;
                const bool split = (uint8_t)c->gpr[3] != 0;
                if (!split) {
                    c->gpr[3] = load32(list); c->gpr[4] = load32(list + 4); c->gpr[5] = 4; c->gpr[6] = load32(kConsts - 0x7F40);
                    callGame(c, kQsort, 0x004BB018); gameCalls++;
                    store32(list + 4, 0x4C);
                    count = 0x4C;
                    end = load32(sp + 0x78); first = load32(sp + 0x74);
                    break;
                }
                store32(list + 4, 0);
                count = 0;
                end = load32(sp + 0x78); first = load32(sp + 0x74);
                if (end == first) break;
            }
            gathered += count;
            const uint32_t need = filter(flags, (int32_t)(end - first), bodies + 4 * first, (int32_t)count, load32(list));
            if (need) {
                c->gpr[3] = phys; c->gpr[4] = (uint64_t)(int64_t)(int32_t)need; c->gpr[5] = (uint64_t)(int64_t)(int32_t)(end - first);
                c->gpr[6] = bodies + 4 * first; c->gpr[7] = (uint64_t)(int64_t)(int32_t)count; c->gpr[8] = load32(list);
                callGame(c, kSolve, 0x004BAE54); gameCalls++; solves++;
            }
            end = load32(sp + 0x78); first = load32(sp + 0x74);
            for (uint32_t k = first; (int32_t)k < (int32_t)end; k++) {
                const Addr b = load32(bodies + 4 * k);
                if (load32(b + 0x70) == 1) store32(b + 0x70, 0);
            }
            store32(sp + 0x74, end);
            start = end;
        }
        for (uint32_t i = 0; i < n; i++) store32(load32(bodies + 4 * i) + 0x70, 0xFFFFFFFFu);
        /* the woken bodies' list P+0x54 {pointer, count} */
        const Addr woken = phys + 0x54;
        for (uint32_t left = load32(woken + 4), guard = 0; left && guard < 0x100000u; left = load32(woken + 4), guard++) {
            Addr top = load32(woken) + 4 * left - 4;
            const Addr e = load32(top);
            store32(sp + 0x70, e);
            if (e) { c->gpr[3] = e + 8; c->gpr[4] = sp + 0x70; callGame(c, kSlotAdd, 0x004BAF20); gameCalls++; left = load32(woken + 4); }
            top = load32(woken) + 4 * left - 4;
            if (const Addr f = load32(top)) { c->gpr[3] = f + 8; c->gpr[4] = top; callGame(c, kSlotRemove, 0x004BAF58); gameCalls++; left = load32(woken + 4); }
            const Addr x = load32(sp + 0x70);
            store32(woken + 4, left - 1);
            if (x) { c->gpr[3] = x + 8; c->gpr[4] = sp + 0x70; callGame(c, kSlotRemove, 0x004BAF84); gameCalls++; }
            c->gpr[3] = x;
            callGame(c, kWake, 0x004BAF90); gameCalls++;
        }
        main3Count(s_statIslands, gathered, solves);
    }
    /* 6. +0x68 back to 0, the array freed (0x4B761C, 0x6E4998) */
    for (uint32_t i = 0; i < n; i++) store32(load32(bodies + 4 * i) + 0x68, 0);
    c->gpr[3] = bodies;
    callGame(c, kFreePtr, 0x004BB12C); gameCalls++;
    c->lr = lr;
    main3Count(s_statSteps, n, gameCalls);
}

/* ---- the check: the game's 0x4BB070 runs; its steps are compared with the PC ones on the same state ----
 * islands (0x4B7924): the PC union-find on a table in front of memory, then every body's +0x68 the game wrote;
 * the order (at 0x4BAC94's entry): the PC sort of the array as 0x4B7924 left it; the islands (each 0x4B7690 call: its
 * bodies are the next run of equal roots, until an island is split); the contacts each 0x4B7690 call gathers; the
 * flags 0x4BAB04 hands to 0x4B9FCC (or that it does not call it). */
namespace {
struct SolveCheck { uint64_t steps, bodies, links, linksBad, orders, orderBad, islands, islandBad, split, gathers, contacts, gatherBad, filters, filterBad, filterMoved; uint32_t shown; };
static SolveCheck s_sc;
static Addr s_pre[kRoom];
static uint32_t s_preN;
static uint32_t s_planFirst, s_planEnd, s_planN;
static bool s_planOn;
static Addr s_planArr;
static int32_t s_expect = -1, s_seen = -1;
static bool s_inFilter;
static ppu_hook_fn s_before[5];
static const uint32_t kNoted[5] = {kIslands, kGroups, kGather, kFilter, kSolve};

static void shown(const char* what, uint32_t a, uint32_t b, uint32_t x)
{
    if (s_sc.shown++ < 12) fprintf(stderr, "[s6-check] pair_solve: %s (%08X game %08X pc %08X)\n", what, a, b, x);
}
static void noteIslands(ppu_context* c, ppu_hook_body body)
{
    const Addr arr = argInt(c, 3), at = load32(arr);
    const uint32_t n = load32(arr + 4) < kRoom ? load32(arr + 4) : kRoom;
    static Addr A[kRoom];
    for (uint32_t i = 0; i < n; i++) A[i] = load32(at + 4 * i);
    s_dry.clear();
    islands(s_dry, A, n);
    runBody(c, body);
    s_sc.links += n;
    for (uint32_t i = 0; i < n; i++)
        if (load32(A[i] + 0x68) != s_dry.get(A[i])) { s_sc.linksBad++; shown("island root", A[i], load32(A[i] + 0x68), s_dry.get(A[i])); }
    for (uint32_t i = 0; i < n; i++) s_pre[i] = A[i];      /* (the order before the game's sort) */
    s_preN = n;
}
static void noteGroups(ppu_context* c, ppu_hook_body body)
{
    const uint32_t n = argInt(c, 5);
    const Addr arr = argInt(c, 6);
    if (n == s_preN) {
        s_dry.dry = false;
        sortIslands(s_dry, s_pre, n);
        s_dry.dry = true;
        s_sc.orders++;
        for (uint32_t i = 0; i < n; i++) if (load32(arr + 4 * i) != s_pre[i]) { s_sc.orderBad++; shown("island order", i, load32(arr + 4 * i), s_pre[i]); break; }
    }
    s_planOn = true; s_planArr = arr; s_planN = n; s_planFirst = 0; s_planEnd = 0;
    runBody(c, body);
    s_planOn = false;
}
static void noteGather(ppu_context* c, ppu_hook_body body)
{
    const uint32_t flags = argInt(c, 4);
    const int32_t n = (int32_t)argInt(c, 5);
    const Addr bodies = argInt(c, 6), list = argInt(c, 7);
    if (s_planOn && s_planFirst == s_planEnd) {                 /* the next island: the run of equal roots */
        uint32_t first = s_planFirst, end = first;
        if (first < s_planN) { const uint32_t key = load32(load32(s_planArr + 4 * first) + 0x68); while (end < s_planN && load32(load32(s_planArr + 4 * end) + 0x68) == key) end++; }
        s_sc.islands++;
        if (bodies != s_planArr + 4 * first || (uint32_t)n != end - first) { s_sc.islandBad++; shown("island", first, (bodies - s_planArr) / 4, end - first); s_planOn = false; }
        s_planFirst = s_planEnd = end;
    }
    static Addr mine[600];
    const uint32_t count0 = load32(list + 4);
    const uint32_t count = gather(flags, n, bodies, 0, count0, mine);
    runBody(c, body);
    s_sc.gathers++;
    s_sc.contacts += count - count0;
    const Addr at = load32(list);
    bool bad = load32(list + 4) != count;
    for (uint32_t i = count0; !bad && i < count && i < 600; i++) bad = load32(at + 4 * i) != mine[i];
    if (bad) { s_sc.gatherBad++; shown("contacts", bodies, load32(list + 4), count); }
    if ((int32_t)load32(list + 4) > 0x4C) { s_sc.split++; s_planOn = false; }   /* (split: the islands are the game's from here) */
}
static uint32_t s_fArgs[5];
static int32_t s_late = -1;
static void noteFilter(ppu_context* c, ppu_hook_body body)
{
    for (int r = 0; r < 5; r++) s_fArgs[r] = argInt(c, 4 + r);
    s_expect = (int32_t)filter(s_fArgs[0], (int32_t)s_fArgs[1], s_fArgs[2], (int32_t)s_fArgs[3], s_fArgs[4]);
    s_seen = 0; s_late = s_expect; s_inFilter = true;
    runBody(c, body);
    s_inFilter = false;
    s_sc.filters++;
    if (s_seen == s_expect) return;
    if (s_late == s_seen) { s_sc.filterMoved++; return; }   /* the contacts changed while the game's filter ran (job outputs) */
    s_sc.filterBad++; shown("solver flags", s_fArgs[0], (uint32_t)s_seen, (uint32_t)s_expect);
    if (s_sc.filterBad <= 4)                              /* the flag-2 contacts' words, for the report */
        for (int32_t i = 0; i < (int32_t)s_fArgs[3] && i < 8; i++) {
            const Addr k = load32(s_fArgs[4] + 4 * (uint32_t)i);
            fprintf(stderr, "[s6-check]   contact %08X flags %08X A0 %08X %08X %08X %08X B0 %08X %08X %08X %08X\n", k, load32(k + 0xC0), load32(k + 0xA0), load32(k + 0xA4),
                    load32(k + 0xA8), load32(k + 0xAC), load32(k + 0xB0), load32(k + 0xB4), load32(k + 0xB8), load32(k + 0xBC));
        }
}
static void noteSolve(ppu_context* c, ppu_hook_body body)
{
    if (s_inFilter) {   /* the filter's answer, and the PC filter again on the contacts as they are now */
        s_seen = (int32_t)argInt(c, 4); s_inFilter = false;
        s_late = (int32_t)filter(s_fArgs[0], (int32_t)s_fArgs[1], s_fArgs[2], (int32_t)s_fArgs[3], s_fArgs[4]);
    }
    runBody(c, body);
}
}   /* namespace */

void pair_solve_check(ppu_context* c, ppu_hook_body body)
{
    static const ppu_hook_fn notes[5] = {noteIslands, noteGroups, noteGather, noteFilter, noteSolve};
    for (int i = 0; i < 5; i++) { s_before[i] = ppu_hook_get(kNoted[i]); ppu_hook_set(kNoted[i], notes[i]); }
    s_sc.steps++;
    runBody(c, body);
    for (int i = 0; i < 5; i++) ppu_hook_set(kNoted[i], s_before[i]);
    s_sc.bodies += s_preN;
}
void s6_check_report()
{
    s6_kicks_check_report();
    s6_links_check_report();
    s6_mesh_cache_check_report();
    const SolveCheck& s = s_sc;
    if (!s.steps) return;
    fprintf(stderr, "[s6-check] pair_solve: %llu steps, %llu bodies; roots %llu (%llu not the same), orders %llu (%llu), islands %llu (%llu; %llu split by the game),"
            " gathers %llu with %llu contacts (%llu), filters %llu (%llu; %llu with contacts that changed meanwhile)\n", (unsigned long long)s.steps, (unsigned long long)s.bodies, (unsigned long long)s.links,
            (unsigned long long)s.linksBad, (unsigned long long)s.orders, (unsigned long long)s.orderBad, (unsigned long long)s.islands, (unsigned long long)s.islandBad,
            (unsigned long long)s.split, (unsigned long long)s.gathers, (unsigned long long)s.contacts, (unsigned long long)s.gatherBad, (unsigned long long)s.filters,
            (unsigned long long)s.filterBad, (unsigned long long)s.filterMoved);
}

}   /* namespace game */
