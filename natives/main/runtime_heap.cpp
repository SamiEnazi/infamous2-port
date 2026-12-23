/* S0 shared runtime, part 1 (runtime_s0.h): the game's heap, the frame allocators and the arena of the draw instances.
 *
 * THE HEAP. The game allocates through dlmalloc 2.8.3 (mspaces, 32-bit sizes, 16-byte alignment, no footers, the
 * debug asserts compiled in), its state at the mspace: +0 smallmap, +4 treemap, +8 dvsize, +12 topsize, +16 least_addr,
 * +20 dv, +24 top, +28 trim_check, +36 small bins (8 bytes each), +300 tree bins (4 each), +436 bytes in use and +440
 * their peak (the game's own counters), +0x1C0 a light mutex (sys_lwmutex_t), +472 the first segment. Every call went
 * through 0x630FCC -> 0x630FD0 (the lock: an import call into the PS3 library) and 0x631010 (the unlock, and a debug
 * trace when a tracker is attached: never in the shipped game), each a translated frame plus an import call.
 *   Here: the same algorithm on the same data, the mutex taken and given back inline (one compare-and-swap on the
 *   mutex's owner word, as the light mutex's own fast path does; held by another thread or watched by an SPU: the
 *   game's lock call, which waits in the kernel's queue), the top-chunk check whose result nobody reads left out.
 *   What a PC version does not do itself it leaves to the game's version before it changes anything (false):
 *   growing the heap (sys_alloc: the top chunk is too small) and trimming it (a free that would make the top chunk
 *   larger than trim_check). memalign / realloc / calloc stay translated, on the same heap and the same mutex.
 * In front of it the game has a chain of small functions per call (0x4CF4A0 -> 0x4CF35C -> 0x4CF2FC -> 0x6346BC ->
 * mspace_malloc; free_ptr -> 0x4CF080 -> 0x634690 -> mspace_free): each of them is the whole chain here.
 *
 * THE FRAME ALLOCATORS (0x4CF5A4 push / 0x4CF884 pop / 0x4CF6DC alloc): an allocator {+0xC blocks {data, count, -,
 * capacity} of 12 bytes {start, end, cursor}, +0x1C the current block, +0x20 the smallest block, +0x24 marks {data,
 * count, -, capacity} of 8 bytes {block, cursor}}. A push takes the one light mutex of all allocators ([0x9B0830] + 8)
 * and keeps it until its pop; the pop puts the cursors back and FREES every block after the mark's: a scope that
 * needs more than its block mallocs one and frees it at its end, every frame (most of the heap's ~240 malloc + free a
 * frame in the crowd).
 *   Here: push and pop, but a pop keeps up to 8 of those blocks (none larger than 256 KB), their cursors back at their
 *   start, so the next scope finds them (the game's alloc 0x4CF6DC walks the blocks after the current one first, as it
 *   always did): the heap traffic goes away. PS3_PC_FRAMEALLOC_KEEP=0: they are freed, as the game did. (0x4CF6DC
 *   itself, 0x4CF2FC and 0x4CECA0 are on no system's list of the plan: they stay translated.)
 *
 * THE ARENA (0x2FA488 -> 0x473CEC -> 0x473C10): 128-byte pieces of a per-frame buffer for draw instances, the cursor
 * moved with lwarx / stwcx (imitated: a reservation, the line locks, the reservation set). Here: one host
 * compare-and-swap on the same word, and the copy that follows as a host copy.
 *
 * Checks (PS3_PC_MAIN1_CHECK=1): malloc / free run the PC version dry (its stores into a side table, not the game's
 * memory), then the game's version for real: the same result, and every word the PC version would have written holds
 * that value now. The frame pop: the same for a pop that frees nothing. No floats anywhere: nothing for the NaN check. */
#include <stdio.h>
#include <stdlib.h>

#include "runtime_s0.h"

namespace game {
namespace {

PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress); }
PC_INLINE Addr tocWord(const ppu_context* c, int32_t at) { return load32((Addr)c->gpr[2] + (uint32_t)at); }
struct KeepLink {
    ppu_context* c;
    uint64_t lr;
    explicit KeepLink(ppu_context* ctx) : c(ctx), lr(ctx->lr) {}
    ~KeepLink() { c->lr = lr; }
};

/* ---- counts (machine-independent: calls, the ones left to the game, and why) ---- */
struct Counts {
    uint64_t malloc, mallocGame, free, freeGame, slowLock, slowUnlock, trace, sys, trim;
    uint64_t push, pushGame, pop, kept, freed, arena, buffers;
    uint64_t chkMalloc, chkMallocOff, chkFree, chkFreeOff, chkPop, chkPopOff, chkSkip;
};
Counts s_n;
#define COUNT(x) __atomic_fetch_add(&s_n.x, 1, __ATOMIC_RELAXED)

/* ---- the game's light mutex: +0 owner thread (-1 free), +4 waiting threads, +8 attribute (0x10 recursive), +0xC
 * recursion count. The same protocol as the engine's (libs/system/pc_lwmutex.c), its fast paths only. ---- */
enum : uint32_t { kFree = 0xFFFFFFFFu, kRecursive = 0x10u };
int s_inlineLocks = 1;                                           /* PS3_PC_LOCKS=0: the game's library alone */
PC_INLINE uint32_t threadOf(const ppu_context* c) { return load32((Addr)c->gpr[13] - 0x7030u + 4u); }
/* a compare-and-swap on a plain page (one the engine watches: false, the game's call does it) */
PC_INLINE void afterHostStore(Addr ea, uint32_t n)
{
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    if (__builtin_expect(__atomic_load_n(&g_ppu_st_pmap[ea >> 12], __ATOMIC_RELAXED) != 1, 0)) ppu_store_pm_recheck(ea, n);
}
PC_INLINE bool casWord(Addr ea, uint32_t expected, uint32_t value)
{
    if (g_ppu_st_pmap[ea >> 12] != 1) return false;
    uint32_t e = __builtin_bswap32(expected);
    const bool ok = __atomic_compare_exchange_n((uint32_t*)(vm_base + ea), &e, __builtin_bswap32(value), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    if (ok) afterHostStore(ea, 4);
    return ok;
}
/* true: taken here. false: the game's lock call has to (another thread has it, or it is not this simple) */
bool lockFast(const ppu_context* c, Addr mutex)
{
    if (!s_inlineLocks) return false;
    const uint32_t me = threadOf(c);
    if (casWord(mutex, kFree, me)) return true;
    if (load32(mutex) == me && (load32(mutex + 8) & kRecursive)) {
        const uint32_t again = load32(mutex + 0xC);
        if (again == 0xFFFFFFFFu) return false;
        store32(mutex + 0xC, again + 1);
        return true;
    }
    return false;
}
/* true: given back here. false: the game's unlock call has to (a thread waits, or ...) */
bool unlockFast(const ppu_context* c, Addr mutex)
{
    if (!s_inlineLocks) return false;
    const uint32_t me = threadOf(c);
    if (load32(mutex) != me) return false;
    const uint32_t again = load32(mutex + 0xC);
    if (again) { store32(mutex + 0xC, again - 1); return true; }
    if (load32(mutex + 4) != 0 || g_ppu_st_pmap[mutex >> 12] != 1 || (mutex & 7)) return false;
    uint64_t e = __builtin_bswap64((uint64_t)me << 32);         /* owner me, no waiters -> free, no waiters */
    const bool ok = __atomic_compare_exchange_n((uint64_t*)(vm_base + mutex), &e, __builtin_bswap64((uint64_t)kFree << 32), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    if (ok) afterHostStore(mutex, 8);
    return ok;
}
/* the light mutex's import calls (sys_lwmutex_lock(mutex, timeout 0) / sys_lwmutex_unlock), from a frame of ours */
uint32_t lockGame(ppu_context* c, Addr mutex, uint32_t returnAddress)
{
    KeepLink keep(c);
    StackFrame f(c, 0x10);
    c->gpr[3] = mutex;
    c->gpr[4] = 0;
    callGame(c, 0x007428F8, returnAddress);
    return (uint32_t)c->gpr[3];
}
void unlockGame(ppu_context* c, Addr mutex, uint32_t returnAddress)
{
    KeepLink keep(c);
    StackFrame f(c, 0x10);
    c->gpr[3] = mutex;
    callGame(c, 0x00742918, returnAddress);
}

/* ---- the heap ---- */
enum : uint32_t {
    kSmallmap = 0, kTreemap = 4, kDvsize = 8, kTopsize = 12, kLeast = 16, kDv = 20, kTop = 24, kTrimCheck = 28,
    kSmallbins = 36, kTreebins = 300, kUsed = 436, kUsedPeak = 440, kMutex = 0x1C0,
};
enum : uint32_t { kNeedsGame = 1, kCorrupt = 3 };               /* results that are no address (memory is 16-aligned) */
const Addr kGlobalHeap = 0x00BA3650;

/* the memory a heap step works on: the game's (Live), or a side table over it (Dry, the check) */
struct Live {
    inline __attribute__((always_inline)) uint32_t ld(Addr a) const { return load32(a); }
    inline __attribute__((always_inline)) void st(Addr a, uint32_t v) { store32(a, v); }
};
struct Dry {
    enum { kRoom = 512 };
    Addr at[kRoom];
    uint32_t v[kRoom];
    int n;                                                       /* (no initializers: a static of it needs no guard) */
    bool full;
    uint32_t ld(Addr a) const
    {
        for (int i = n - 1; i >= 0; i--) if (at[i] == a) return v[i];
        return load32(a);
    }
    void st(Addr a, uint32_t x)
    {
        for (int i = 0; i < n; i++) if (at[i] == a) { v[i] = x; return; }
        if (n < kRoom) { at[n] = a; v[n] = x; n++; } else full = true;
    }
};

PC_INLINE Addr smallbin(Addr m, uint32_t i) { return m + kSmallbins + 8u * i; }   /* a chunk whose fd / bk are the bin's */
PC_INLINE Addr treebin(Addr m, uint32_t i) { return m + kTreebins + 4u * i; }
PC_INLINE uint32_t treeIndex(uint32_t s)
{
    const uint32_t x = s >> 8;
    if (x == 0) return 0;
    if (x > 0xFFFF) return 31;
    const uint32_t k = 31u - (uint32_t)__builtin_clz(x);
    return (k << 1) + ((s >> (k + 7)) & 1u);
}
PC_INLINE uint32_t treeShift(uint32_t i) { return i == 31 ? 0 : 25u - (i >> 1); }
PC_INLINE uint32_t leftBits(uint32_t x) { return (x << 1) | (0u - (x << 1)); }

/* the steps below return false on a broken heap (a check of the game's that calls its abort) */
template <class H> bool unlinkFirstSmall(H& h, Addr m, Addr b, Addr p, uint32_t i)
{
    const Addr f = h.ld(p + 8);
    if (b == p || p == f || (h.ld(p + 4) & ~3u) != (i << 3)) return false;      /* asserts */
    if (b == f) h.st(m + kSmallmap, h.ld(m + kSmallmap) & ~(1u << i));
    else {
        if (h.ld(m + kLeast) > f) return false;
        h.st(b + 8, f);
        h.st(f + 0xC, b);
    }
    return true;
}
template <class H> bool insertSmall(H& h, Addr m, Addr p, uint32_t s)
{
    const uint32_t i = s >> 3;
    const Addr b = smallbin(m, i);
    Addr f = b;
    if (s < 16) return false;                                    /* assert */
    const uint32_t map = h.ld(m + kSmallmap);
    if (!(map & (1u << i))) h.st(m + kSmallmap, map | (1u << i));
    else {
        f = h.ld(b + 8);
        if (h.ld(m + kLeast) > f) return false;
    }
    h.st(b + 8, p);
    h.st(f + 0xC, p);
    h.st(p + 8, f);
    h.st(p + 0xC, b);
    return true;
}
template <class H> bool insertLarge(H& h, Addr m, Addr x, uint32_t s)
{
    const uint32_t i = treeIndex(s);
    const Addr head = treebin(m, i);
    h.st(x + 0x1C, i);
    h.st(x + 0x10, 0);
    h.st(x + 0x14, 0);
    const uint32_t map = h.ld(m + kTreemap);
    if (!(map & (1u << i))) {
        h.st(m + kTreemap, map | (1u << i));
        h.st(head, x);
        h.st(x + 8, x);
        h.st(x + 0x18, head);
        h.st(x + 0xC, x);
        return true;
    }
    const uint32_t least = h.ld(m + kLeast);
    Addr t = h.ld(head);
    uint32_t k = s << treeShift(i);
    for (;;) {
        if ((h.ld(t + 4) & ~3u) != s) {
            const Addr child = t + 0x10 + ((k >> 29) & 4u);
            k <<= 1;
            const Addr next = h.ld(child);
            if (next) { t = next; continue; }
            if (least > child) return false;
            h.st(child, x);
            h.st(x + 8, x);
            h.st(x + 0x18, t);
            h.st(x + 0xC, x);
            return true;
        }
        const Addr f = h.ld(t + 8);
        if (least > t || least > f) return false;
        h.st(t + 8, x);
        h.st(x + 0x18, 0);
        h.st(x + 8, f);
        h.st(f + 0xC, x);
        h.st(x + 0xC, t);
        return true;
    }
}
template <class H> bool insertChunk(H& h, Addr m, Addr p, uint32_t s)
{
    return (s >> 3) < 32 ? insertSmall(h, m, p, s) : insertLarge(h, m, p, s);
}
template <class H> bool unlinkLarge(H& h, Addr m, Addr x)
{
    const uint32_t least = h.ld(m + kLeast);
    const Addr xp = h.ld(x + 0x18);
    Addr r;
    if (h.ld(x + 0xC) != x) {
        const Addr f = h.ld(x + 8);
        r = h.ld(x + 0xC);
        if (least > f) return false;
        h.st(f + 0xC, r);
        h.st(r + 8, f);
    } else {
        Addr rp = x + 0x14;
        r = h.ld(rp);
        if (!r) { rp = x + 0x10; r = h.ld(rp); }
        if (r) {
            for (;;) {
                Addr cp = r + 0x14;
                if (!h.ld(cp)) { cp = r + 0x10; if (!h.ld(cp)) break; }
                rp = cp;
                r = h.ld(cp);
            }
            if (least > rp) return false;
            h.st(rp, 0);
        }
    }
    if (!xp) return true;
    const uint32_t index = h.ld(x + 0x1C);
    const Addr head = treebin(m, index);
    if (h.ld(head) == x) {
        h.st(head, r);
        if (!r) { h.st(m + kTreemap, h.ld(m + kTreemap) & ~(1u << index)); return true; }
    } else {
        if (least > xp) return false;
        if (h.ld(xp + 0x10) == x) h.st(xp + 0x10, r); else h.st(xp + 0x14, r);
        if (!r) return true;
    }
    if (least > r) return false;
    h.st(r + 0x18, xp);
    const Addr c0 = h.ld(x + 0x10);
    if (c0) {
        if (least > c0) return false;
        h.st(r + 0x10, c0);
        h.st(c0 + 0x18, r);
    }
    const Addr c1 = h.ld(x + 0x14);
    if (c1) {
        if (least > c1) return false;
        h.st(r + 0x14, c1);
        h.st(c1 + 0x18, r);
    }
    return true;
}
template <class H> bool unlinkSmall(H& h, Addr m, Addr p, uint32_t s)
{
    const Addr f = h.ld(p + 8), b = h.ld(p + 0xC);
    const uint32_t i = s >> 3;
    if (p == b || p == f || (h.ld(p + 4) & ~3u) != (i << 3)) return false;      /* asserts */
    if (f == b) { h.st(m + kSmallmap, h.ld(m + kSmallmap) & ~(1u << i)); return true; }
    const Addr bin = smallbin(m, i);
    const uint32_t least = h.ld(m + kLeast);
    if ((f != bin && least > f) || (b != bin && least > b)) return false;
    h.st(f + 0xC, b);
    h.st(b + 8, f);
    return true;
}
template <class H> bool unlinkChunk(H& h, Addr m, Addr p, uint32_t s)
{
    return (s >> 3) < 32 ? unlinkSmall(h, m, p, s) : unlinkLarge(h, m, p);
}
/* the dv chunk (the last split's rest) goes to its bin, r becomes dv */
template <class H> bool replaceDv(H& h, Addr m, Addr r, uint32_t rsize)
{
    const uint32_t dvs = h.ld(m + kDvsize);
    if (dvs) {
        if ((dvs >> 3) > 31 || dvs <= 15) return false;          /* asserts */
        if (!insertSmall(h, m, h.ld(m + kDv), dvs)) return false;
    }
    h.st(m + kDvsize, rsize);
    h.st(m + kDv, r);
    return true;
}
/* the chunk v (rsize left over after nb) out of its tree, split. dv: the rest becomes dv (tmalloc_small), else it goes
 * to its bin (tmalloc_large) */
template <class H> Addr takeFromTree(H& h, Addr m, Addr v, uint32_t nb, uint32_t rsize, bool dv)
{
    if (h.ld(m + kLeast) > v) return kCorrupt;
    const Addr r = v + nb;
    if ((h.ld(v + 4) & ~3u) != rsize + nb) return kCorrupt;     /* assert */
    if (v >= r) return kCorrupt;
    if (!unlinkLarge(h, m, v)) return kCorrupt;
    if (rsize < 16) {
        h.st(v + 4, (rsize + nb) | 3u);
        h.st(v + rsize + nb + 4, h.ld(v + rsize + nb + 4) | 1u);
    } else {
        h.st(v + 4, nb | 3u);
        h.st(r + 4, rsize | 1u);
        h.st(r + rsize, rsize);
        if (dv ? !replaceDv(h, m, r, rsize) : !insertChunk(h, m, r, rsize)) return kCorrupt;
    }
    return v + 8;
}
PC_INLINE uint32_t leftmostChild(uint32_t c0, uint32_t c1) { return c0 ? c0 : c1; }
template <class H> Addr tmallocSmall(H& h, Addr m, uint32_t nb)
{
    const uint32_t map = h.ld(m + kTreemap);
    const uint32_t i = (uint32_t)__builtin_ctz(map);
    Addr v = h.ld(treebin(m, i)), t = v;
    uint32_t rsize = (h.ld(t + 4) & ~3u) - nb;
    while ((t = leftmostChild(h.ld(t + 0x10), h.ld(t + 0x14))) != 0) {
        const uint32_t trem = (h.ld(t + 4) & ~3u) - nb;
        if (trem < rsize) { rsize = trem; v = t; }
    }
    return takeFromTree(h, m, v, nb, rsize, true);
}
/* 0: no fit in the trees */
template <class H> Addr tmallocLarge(H& h, Addr m, uint32_t nb)
{
    Addr v = 0;
    uint32_t rsize = 0u - nb;
    const uint32_t idx = treeIndex(nb);
    Addr t = h.ld(treebin(m, idx));
    if (t) {
        uint32_t sizebits = nb << treeShift(idx);
        Addr rst = 0;
        for (;;) {
            const uint32_t trem = (h.ld(t + 4) & ~3u) - nb;
            if (trem < rsize) {
                v = t;
                if ((rsize = trem) == 0) break;
            }
            const Addr rt = h.ld(t + 0x14);
            t = h.ld(t + 0x10 + ((sizebits >> 29) & 4u));
            if (rt != 0 && rt != t) rst = rt;
            if (t == 0) { t = rst; break; }
            sizebits <<= 1;
        }
    }
    if (t == 0 && v == 0) {
        const uint32_t left = leftBits(1u << idx) & h.ld(m + kTreemap);
        if (left) t = h.ld(treebin(m, (uint32_t)__builtin_ctz(left)));
    }
    while (t != 0) {
        const uint32_t trem = (h.ld(t + 4) & ~3u) - nb;
        if (trem < rsize) { rsize = trem; v = t; }
        t = leftmostChild(h.ld(t + 0x10), h.ld(t + 0x14));
    }
    if (v != 0 && rsize < h.ld(m + kDvsize) - nb) return takeFromTree(h, m, v, nb, rsize, false);
    return 0;
}

/* mspace_malloc's work under the lock: the memory, kNeedsGame (the heap has to grow: nothing changed) or kCorrupt */
template <class H> Addr mallocCore(H& h, Addr m, uint32_t bytes)
{
    uint32_t nb;
    Addr mem = 0;
    if (bytes <= 236) {
        nb = bytes < 11 ? 16u : (bytes + 19u) & ~15u;
        uint32_t idx = nb >> 3;
        const uint32_t smallbits = h.ld(m + kSmallmap) >> idx;
        if (smallbits & 3u) {                                    /* an exact fit, or one size up */
            idx += ~smallbits & 1u;
            const Addr b = smallbin(m, idx), p = h.ld(b + 8);
            if (!unlinkFirstSmall(h, m, b, p, idx)) return kCorrupt;
            const uint32_t size = idx << 3;
            h.st(p + 4, size | 3u);
            h.st(p + size + 4, h.ld(p + size + 4) | 1u);
            mem = p + 8;
        } else if (nb > h.ld(m + kDvsize)) {
            if (smallbits) {                                     /* the next non-empty small bin */
                const uint32_t left = (smallbits << idx) & leftBits(1u << idx);
                const uint32_t i = (uint32_t)__builtin_ctz(left);
                const Addr b = smallbin(m, i), p = h.ld(b + 8);
                if ((h.ld(p + 4) & ~3u) != (i << 3)) return kCorrupt;
                if (!unlinkFirstSmall(h, m, b, p, i)) return kCorrupt;
                const uint32_t rsize = (i << 3) - nb;
                h.st(p + 4, nb | 3u);
                const Addr r = p + nb;
                h.st(r + 4, rsize | 1u);
                h.st(r + rsize, rsize);
                if (!replaceDv(h, m, r, rsize)) return kCorrupt;
                mem = p + 8;
            } else if (h.ld(m + kTreemap) != 0) {
                mem = tmallocSmall(h, m, nb);
                if (mem == kCorrupt) return kCorrupt;
            }
        }
    } else if (bytes >= 0xFFFFFFC0u) {
        nb = 0xFFFFFFFFu;                                        /* no chunk is that large: the heap would have to grow */
    } else {
        nb = (bytes + 19u) & ~15u;
        if (h.ld(m + kTreemap) != 0) {
            mem = tmallocLarge(h, m, nb);
            if (mem == kCorrupt) return kCorrupt;
        }
    }
    if (!mem) {
        const uint32_t dvs = h.ld(m + kDvsize), tops = h.ld(m + kTopsize);
        if (nb <= dvs) {                                         /* from the dv chunk */
            const uint32_t rsize = dvs - nb;
            const Addr p = h.ld(m + kDv);
            if (rsize <= 15) {
                h.st(m + kDvsize, 0);
                h.st(p + 4, dvs | 3u);
                h.st(p + dvs + 4, h.ld(p + dvs + 4) | 1u);
                h.st(m + kDv, 0);
            } else {
                h.st(m + kDvsize, rsize);
                h.st(m + kDv, p + nb);
                h.st(p + nb + 4, rsize | 1u);
                h.st(p + dvs, rsize);
                h.st(p + 4, nb | 3u);
            }
            mem = p + 8;
        } else if (tops > nb) {                                  /* from the top chunk */
            const Addr p = h.ld(m + kTop);
            const uint32_t rsize = tops - nb;
            h.st(m + kTopsize, rsize);
            h.st(m + kTop, p + nb);
            h.st(p + nb + 4, rsize | 1u);
            h.st(p + 4, nb | 3u);
            mem = p + 8;
        } else
            return kNeedsGame;
    }
    const uint32_t used = h.ld(m + kUsed) + (h.ld(mem - 4) & ~3u);
    h.st(m + kUsed, used);
    if (h.ld(m + kUsedPeak) < used) h.st(m + kUsedPeak, used);
    return mem;
}

enum FreeResult { kFreed, kFreeNeedsGame, kFreeCorrupt };
/* mspace_free's work under the lock (mem != 0) */
template <class H> FreeResult freeCore(H& h, Addr m, Addr mem)
{
    Addr p = mem - 8;
    const uint32_t least = h.ld(m + kLeast);
    if (least > p) return kFreeCorrupt;
    const uint32_t head = h.ld(p + 4);
    if (!(head & 2u)) return kFreeCorrupt;
    uint32_t psize = head & ~3u;
    const Addr next = p + psize;
    {   /* a free that ends in the top chunk past trim_check trims the heap: the game's version does that one */
        uint32_t merged = psize;
        if (!(head & 1u)) { const uint32_t prev = h.ld(p); if (!(prev & 1u)) merged += prev; }
        if (next == h.ld(m + kTop) && h.ld(m + kTopsize) + merged > h.ld(m + kTrimCheck)) return kFreeNeedsGame;
    }
    h.st(m + kUsed, h.ld(m + kUsed) - psize);
    if (!(head & 1u)) {
        const uint32_t prevsize = h.ld(p);
        if (prevsize & 1u) return kFreed;                        /* a mapped chunk: the game never unmaps it */
        const Addr prev = p - prevsize;
        if (least > prev) return kFreeCorrupt;
        psize += prevsize;
        p = prev;
        if (p != h.ld(m + kDv)) {
            if (!unlinkChunk(h, m, p, prevsize)) return kFreeCorrupt;
        } else if ((h.ld(next + 4) & 3u) == 3u) {
            h.st(m + kDvsize, psize);
            h.st(next + 4, h.ld(next + 4) & ~1u);
            h.st(p + psize, psize);
            h.st(p + 4, psize | 1u);
            return kFreed;
        }
    }
    if (next <= p) return kFreeCorrupt;
    const uint32_t nhead = h.ld(next + 4);
    if (!(nhead & 1u)) return kFreeCorrupt;
    if (nhead & 2u) {                                            /* the next chunk is in use */
        h.st(next + 4, nhead & ~1u);
        h.st(p + 4, psize | 1u);
        h.st(p + psize, psize);
        return insertChunk(h, m, p, psize) ? kFreed : kFreeCorrupt;
    }
    if (next == h.ld(m + kTop)) {
        const Addr dv = h.ld(m + kDv);
        const uint32_t tsize = h.ld(m + kTopsize) + psize;
        h.st(m + kTopsize, tsize);
        h.st(m + kTop, p);
        h.st(p + 4, tsize | 1u);
        if (dv == p) { h.st(m + kDvsize, 0); h.st(m + kDv, 0); }
        return kFreed;
    }
    const Addr dv = h.ld(m + kDv);
    if (next == dv) {
        h.st(m + kDv, p);
        const uint32_t dsize = h.ld(m + kDvsize) + psize;
        h.st(m + kDvsize, dsize);
        h.st(p + 4, dsize | 1u);
        h.st(p + dsize, dsize);
        return kFreed;
    }
    const uint32_t nsize = nhead & ~3u;
    if (!unlinkChunk(h, m, next, nsize)) return kFreeCorrupt;
    psize += nsize;
    h.st(p + 4, psize | 1u);
    h.st(p + psize, psize);
    if (p == dv) { h.st(m + kDvsize, psize); return kFreed; }
    return insertChunk(h, m, p, psize) ? kFreed : kFreeCorrupt;
}

/* a tracker attached to the heap (0x631010 records every call): the game's unlock does the record */
PC_INLINE bool heapTraced()
{
    const Addr t = load32(0x00BA43F8);
    if (!t || !load32(0x00BA43FC)) return false;
    return (load32(t + 0x10) | load32(t + 0x14)) != 0;
}
/* 0x631010(ms, bytes, mem, 1 = malloc / 0 = free, mem of a free): the unlock, and the record when traced */
void heapUnlock(ppu_context* c, Addr m, uint32_t r4, uint32_t r5, uint32_t r6, uint32_t r7, uint32_t returnAddress)
{
    if (!heapTraced() && unlockFast(c, m + kMutex)) return;
    COUNT(slowUnlock);
    if (heapTraced()) COUNT(trace);
    KeepLink keep(c);
    StackFrame f(c, 0x10);
    c->gpr[3] = m; c->gpr[4] = r4; c->gpr[5] = r5; c->gpr[6] = r6; c->gpr[7] = r7;
    callGame(c, 0x00631010, returnAddress);
}
void heapBroken(ppu_context* c, const char* what, Addr at)
{
    static int said;
    if (said++ < 8) fprintf(stderr, "[heap] the game's heap is broken (%s, %08X): its abort, as the game's version would\n", what, at);
    KeepLink keep(c);
    StackFrame f(c, 0x10);
    callGame(c, 0x004DE7C4, 0x00632170);
}

/* malloc on m: 0 = the game's version has to run (nothing changed, the lock given back); else the memory (or 0 from a
 * failed lock, as the game's: *done) */
Addr mallocOn(ppu_context* c, Addr m, uint32_t bytes, bool* done)
{
    *done = false;
    if (!lockFast(c, m + kMutex)) return 0;                      /* (the game's version waits for it) */
    Live h;
    const Addr mem = mallocCore(h, m, bytes);
    if (mem == kNeedsGame) {
        if (!unlockFast(c, m + kMutex)) unlockGame(c, m + kMutex, 0x00632170);
        COUNT(sys);
        return 0;
    }
    *done = true;
    if (mem == kCorrupt) { heapBroken(c, "malloc", m); return 0; }
    heapUnlock(c, m, bytes, mem, 1, 0, 0x00633CC8);
    COUNT(malloc);
    return mem;
}
/* free on m: false = the game's version has to run (nothing changed) */
bool freeOn(ppu_context* c, Addr m, Addr mem)
{
    if (!mem) return true;
    if (!lockFast(c, m + kMutex)) return false;
    Live h;
    const FreeResult r = freeCore(h, m, mem);
    if (r == kFreeNeedsGame) {
        if (!unlockFast(c, m + kMutex)) unlockGame(c, m + kMutex, 0x00631374);
        COUNT(trim);
        return false;
    }
    if (r == kFreeCorrupt) { heapBroken(c, "free", mem); return true; }
    heapUnlock(c, m, 0, 0xFFFFFFFFu, 0, mem, 0x00632154);
    COUNT(free);
    return true;
}

/* the game's mspace_malloc / mspace_free, from our frame (their hooks run our versions again first) */
Addr mallocGame(ppu_context* c, Addr m, uint32_t bytes, uint32_t returnAddress)
{
    COUNT(mallocGame);
    KeepLink keep(c);
    StackFrame f(c, 0x10);
    c->gpr[3] = m;
    c->gpr[4] = bytes;
    callGame(c, 0x00632160, returnAddress);
    return (Addr)c->gpr[3];
}
void freeGame(ppu_context* c, Addr m, Addr mem, uint32_t returnAddress)
{
    COUNT(freeGame);
    KeepLink keep(c);
    StackFrame f(c, 0x10);
    c->gpr[3] = m;
    c->gpr[4] = mem;
    callGame(c, 0x0063132C, returnAddress);
}
int s_check;                                                     /* PS3_PC_MAIN1_CHECK: every call through the hooks (checked there) */
Addr mallocAny(ppu_context* c, Addr m, uint32_t bytes, uint32_t returnAddress)
{
    if (s_check) return mallocGame(c, m, bytes, returnAddress);
    bool done;
    const Addr mem = mallocOn(c, m, bytes, &done);
    return done ? mem : mallocGame(c, m, bytes, returnAddress);
}

/* the check: the PC version dry, then the game's version; the same r3 and every word the PC version wrote */
void compareDry(const Dry& d, bool sameResult, Addr a, Addr b, uint64_t& off, const char* what, uint32_t arg)
{
    int bad = -1;
    for (int i = 0; i < d.n && bad < 0; i++) if (load32(d.at[i]) != d.v[i]) bad = i;
    if (sameResult && bad < 0 && !d.full) return;
    static int shown;
    __atomic_fetch_add(&off, 1, __ATOMIC_RELAXED);
    if (shown++ < 16) {
        if (!sameResult) fprintf(stderr, "[heap-check] %s(%08X): the PC version gives %08X, the game's %08X\n", what, arg, a, b);
        else if (d.full) fprintf(stderr, "[heap-check] %s(%08X): more than %d words written (not all compared)\n", what, arg, (int)Dry::kRoom);
        else fprintf(stderr, "[heap-check] %s(%08X): the word at %08X is %08X, the PC version would have written %08X\n", what, arg, d.at[bad], load32(d.at[bad]), d.v[bad]);
    }
}

Dry s_dry;                                                       /* the checks' side table (one check at a time: s_busy) */

/* ---- the frame allocators ---- */
int s_keepBlocks = 1;                                            /* PS3_PC_FRAMEALLOC_KEEP */
enum : uint32_t { kKeepBlocks = 8, kKeepBytes = 256u << 10 };
PC_INLINE Addr frameMutex(const ppu_context* c) { return load32(tocWord(c, -0x78FC) - 0x7FE4) + 8; }   /* [0x9B0830] + 8 */

}   /* namespace */

/* ==== the heap's entries ==== */

bool heap_malloc(ppu_context* c)
{
    bool done;
    const Addr mem = mallocOn(c, argInt(c, 3), argInt(c, 4), &done);
    if (!done) return false;
    returnAddr(c, mem);
    return true;
}
bool heap_free(ppu_context* c)
{
    if (!argInt(c, 4)) return true;                              /* (r3 stays the mspace, as the game's leaves it) */
    if (!freeOn(c, argInt(c, 3), argInt(c, 4))) return false;
    returnInt(c, 0);
    return true;
}
/* (a recursive mutex: held across the game's version too, so no other thread changes the heap in between) */
void heap_malloc_check(ppu_context* c, ppu_hook_body body)
{
    const Addr m = argInt(c, 3);
    const uint32_t bytes = argInt(c, 4);
    Dry& d = s_dry;
    if (!lockFast(c, m + kMutex)) { COUNT(chkSkip); runBody(c, body); return; }
    const bool hold = load32(m + kMutex + 8) & kRecursive;
    d.n = 0; d.full = false;
    const Addr mine = mallocCore(d, m, bytes);
    if (!hold && !unlockFast(c, m + kMutex)) unlockGame(c, m + kMutex, 0x00632170);
    runBody(c, body);
    const Addr theirs = (Addr)c->gpr[3];
    if (mine != kNeedsGame) {
        COUNT(chkMalloc);
        compareDry(d, mine == theirs, mine, theirs, s_n.chkMallocOff, "mspace_malloc", bytes);
    } else
        COUNT(sys);
    if (hold && !unlockFast(c, m + kMutex)) unlockGame(c, m + kMutex, 0x00632170);
    c->gpr[3] = theirs;
}
void heap_free_check(ppu_context* c, ppu_hook_body body)
{
    const Addr m = argInt(c, 3), mem = argInt(c, 4);
    Dry& d = s_dry;
    if (!mem || !lockFast(c, m + kMutex)) { COUNT(chkSkip); runBody(c, body); return; }
    const bool hold = load32(m + kMutex + 8) & kRecursive;
    d.n = 0; d.full = false;
    const FreeResult r = freeCore(d, m, mem);
    if (!hold && !unlockFast(c, m + kMutex)) unlockGame(c, m + kMutex, 0x00631374);
    runBody(c, body);
    const uint64_t theirs = c->gpr[3];
    if (r != kFreeNeedsGame) {
        COUNT(chkFree);
        compareDry(d, r == kFreed, 0, 0, s_n.chkFreeOff, "mspace_free", mem);
    } else
        COUNT(trim);
    if (hold && !unlockFast(c, m + kMutex)) unlockGame(c, m + kMutex, 0x00631374);
    c->gpr[3] = theirs;
}

/* 0x6346BC (bytes) -> mspace_malloc(0xBA3650, bytes) */
void gheap_malloc(ppu_context* c) { returnAddr(c, mallocAny(c, kGlobalHeap, argInt(c, 3), 0x006346D4)); }
/* 0x634690 (mem) -> mspace_free(0xBA3650, mem): r3 as mspace_free left it */
void gheap_free(ppu_context* c) { heapFreeGlobal(c, argInt(c, 3)); }
/* 0x4CF080 (mem) -> 0x634690 */
void free_slow(ppu_context* c) { heapFreeGlobal(c, argInt(c, 3)); }
void heapFreeGlobal(ppu_context* c, Addr mem)
{
    if (!s_check && freeOn(c, kGlobalHeap, mem)) { returnInt(c, 0); return; }
    freeGame(c, kGlobalHeap, mem, 0x006346A8);
}
/* 0x4CF2FC (bytes, alignment): up to 16 -> the global heap's malloc, else its memalign 0x6345E8(alignment, bytes) */
Addr heapAllocGlobal(ppu_context* c, uint32_t bytes, uint32_t alignment)
{
    if (alignment <= 0x10) return mallocAny(c, kGlobalHeap, bytes, 0x006346D4);
    KeepLink keep(c);
    StackFrame f(c, 0x10);
    c->gpr[3] = alignment;
    c->gpr[4] = bytes;
    callGame(c, 0x006345E8, 0x004CF324);
    return (Addr)c->gpr[3];
}
/* 0x4CF35C (&{bytes, alignment}) -> 0 for 0 bytes */
void alloc_desc(ppu_context* c)
{
    const Addr desc = argInt(c, 3);
    const uint32_t bytes = load32(desc);
    returnAddr(c, bytes ? heapAllocGlobal(c, bytes, load32(desc + 4)) : 0);
}
/* 0x4CF4A0 (bytes): at least 4, alignment 16 */
void alloc_min4(ppu_context* c)
{
    const uint32_t bytes = argInt(c, 3);
    returnAddr(c, heapAllocGlobal(c, bytes < 4 ? 4 : bytes, 16));
}

/* 0x4CEDF0 / 0x4CECA0 (allocator, desc): the allocator's own alloc (vtable +0x14) for a desc, else r3 = the allocator.
 * 0x4CEDEC / 0x4CEB5C (allocator, &{mem, bytes}): its free (vtable +0xC) (allocator, mem, bytes) for a mem, else 0.
 * Two translated frames each in front of every allocation and free of the game's containers; here one call. */
void alloc_dispatch(ppu_context* c)
{
    const Addr a = argInt(c, 3), desc = argInt(c, 4);
    c->gpr[3] = a;
    if ((int32_t)desc == 0) return;
    KeepLink keep(c);
    StackFrame f(c, 0x10);
    c->gpr[4] = desc;
    call(c, method(a, 0x14), 0x004CECE0);
}
void free_dispatch(ppu_context* c)
{
    const Addr a = argInt(c, 3), block = argInt(c, 4);
    const Addr mem = load32(block);
    if ((int32_t)mem == 0) { c->gpr[3] = 0; return; }
    KeepLink keep(c);
    StackFrame f(c, 0x10);
    c->gpr[3] = a;
    c->gpr[4] = mem;
    c->gpr[5] = load32(block + 4);
    call(c, method(a, 0xC), 0x004CEBA8);
    c->gpr[3] = (uint32_t)c->gpr[3];
}

/* ==== the frame allocators ==== */

/* 0x4CF5A4 (allocator) -> the current block's cursor (0 without blocks): the allocators' mutex (until the pop), then a
 * mark {current block, its cursor} */
void frame_push(ppu_context* c)
{
    const Addr a = argInt(c, 3), marks = a + 0x24;
    const Addr g = load32(tocWord(c, -0x78FC) - 0x7FE4);
    KeepLink keep(c);
    if (!load8(g + 0x20)) {                                      /* (not made yet: the game's 0x4E3DA4 makes it) */
        StackFrame f(c, 0x20);
        c->gpr[3] = g + 8;
        callGame(c, 0x004E3DA4, 0x004CF694);
        lockGame(c, g + 8, 0x004CF6A4);
        COUNT(pushGame);
    } else if (!lockFast(c, g + 8)) {
        lockGame(c, g + 8, 0x004CF5EC);
        COUNT(pushGame);
    }
    uint32_t n = load32(marks + 4);
    if ((int32_t)load32(marks + 0xC) < (int32_t)(n + 1)) {
        StackFrame f(c, 0x20);
        c->gpr[3] = marks;
        c->gpr[4] = (uint64_t)(int64_t)(int32_t)(n + 1);
        callGame(c, 0x006E7F70, 0x004CF6D0);
        n = load32(marks + 4);
    }
    const Addr slot = load32(marks) + 8u * n;
    store32(marks + 4, n + 1);
    const uint32_t current = load32(a + 0x1C);
    store32(slot, current);
    const uint32_t cursor = (int32_t)load32(a + 0x10) > 0 ? load32(load32(a + 0xC) + 12u * current + 8) : 0;
    store32(slot + 4, cursor);
    COUNT(push);
    returnAddr(c, cursor);
}
/* 0x4CF884 (allocator): back to the last mark: the blocks after the mark's get their cursors back, the mark's its
 * cursor (0: its start); the game then freed every block after the mark's (here: kept, see the top); the mark off,
 * the mutex given back */
void frame_pop(ppu_context* c)
{
    const Addr a = argInt(c, 3), blocks = a + 0xC, marks = a + 0x24;
    KeepLink keep(c);
    if ((int32_t)load32(blocks + 4) > 0) {
        const Addr data = load32(blocks);
        const Addr mark = load32(marks) + 8u * load32(marks + 4) - 8u;
        const uint32_t at = load32(mark);
        const Addr markBlock = data + 12u * at;
        Addr b = data + 12u * load32(a + 0x1C);
        for (; b > markBlock; b -= 12) store32(b + 8, load32(b));
        uint32_t cursor = load32(mark + 4);
        store32(a + 0x1C, at);
        if (!cursor) cursor = load32(b);
        uint32_t count = load32(blocks + 4);
        store32(b + 8, cursor);
        /* the blocks after the mark's: kept while few and small, from the last one down the rest freed */
        uint32_t kept = 0;
        if (s_keepBlocks)
            for (uint32_t i = at + 1; i < count; i++) {
                const Addr k = data + 12u * i;
                if (kept >= kKeepBlocks || load32(k + 4) - load32(k) > kKeepBytes) break;
                kept++;
            }
        while ((int32_t)(at + 1 + kept) < (int32_t)count) {
            store32(blocks + 4, count - 1);
            const Addr p = load32(load32(blocks) + 12u * count - 12u);
            COUNT(freed);
            if (p) {                                             /* free_ptr: nothing inside the fixed arena [range) */
                const Addr range = load32(tocWord(c, -0x78FC) - 0x7FE4);
                if (p < load32(range) || p >= load32(range + 4)) heapFreeGlobal(c, p);
            }
            count = load32(blocks + 4);
        }
        if (kept) __atomic_fetch_add(&s_n.kept, kept, __ATOMIC_RELAXED);
    }
    store32(marks + 4, load32(marks + 4) - 1);
    const Addr mutex = frameMutex(c);
    if (!unlockFast(c, mutex)) unlockGame(c, mutex, 0x004CF9A8);
    COUNT(pop);
    returnInt(c, 0);
}
/* the check: a pop that frees nothing (kept or none to free) against the game's, on a copy of what it writes */
void frame_pop_check(ppu_context* c, ppu_hook_body body)
{
    const Addr a = argInt(c, 3), blocks = a + 0xC, marks = a + 0x24;
    const int32_t count = (int32_t)load32(blocks + 4);
    if (count > 0 && (int32_t)load32(load32(marks) + 8u * load32(marks + 4) - 8u) + 1 < count) {
        COUNT(chkSkip);                                          /* it frees blocks: the game's pop runs */
        runBody(c, body);
        return;
    }
    /* what the PC pop writes: the cursors of the blocks from the current one down to the mark's, the current index,
     * the marks' count. Kept before, the game's version run, then compared with what the PC pop computes. */
    const uint32_t current = load32(a + 0x1C), marksCount = load32(marks + 4);
    const Addr data = load32(blocks), mark = load32(marks) + 8u * marksCount - 8u;
    uint32_t want[64], n = 0;
    Addr where[64];
    if (count > 0) {
        const uint32_t at = load32(mark);
        const Addr markBlock = data + 12u * at;
        Addr b = data + 12u * current;
        for (; b > markBlock && n < 62; b -= 12) { where[n] = b + 8; want[n++] = load32(b); }
        const uint32_t cursor = load32(mark + 4);
        where[n] = b + 8; want[n++] = cursor ? cursor : load32(b);
        where[n] = a + 0x1C; want[n++] = at;
    }
    where[n] = marks + 4; want[n++] = marksCount - 1;
    runBody(c, body);
    COUNT(chkPop);
    for (uint32_t i = 0; i < n; i++)
        if (load32(where[i]) != want[i]) {
            static int shown;
            __atomic_fetch_add(&s_n.chkPopOff, 1, __ATOMIC_RELAXED);
            if (shown++ < 16) fprintf(stderr, "[heap-check] allocator_pop_block(%08X): %08X is %08X, the PC pop writes %08X\n", a, where[i], load32(where[i]), want[i]);
            break;
        }
}
/* ==== the arena ==== */

/* 0x473C10 (out, -, bytes, from, &cursor, limit, alignment): out = the place, 0 for 0 bytes or past the limit (the
 * cursor moves on anyway, as the game's does), from copied there when given -> out */
static Addr arenaTake(ppu_context* c, Addr cursorAt, uint32_t limit, uint32_t bytes, uint32_t alignment)
{
    const uint32_t step = (bytes + alignment - 1u) & (0u - alignment);
    uint32_t old, after;
    for (;;) {
        old = load32(cursorAt);
        after = old + step;
        if (__builtin_expect(g_ppu_st_pmap[cursorAt >> 12] != 1, 0)) {   /* a page the engine watches: its lwarx / stwcx */
            c->reserve_addr = cursorAt;
            c->reserve_value = old;
            ppu_resv_line_note(cursorAt);
            const int ok = c->reserve_addr == cursorAt && ppu_stwcx32(cursorAt, old, after);
            c->reserve_addr = 0;
            if (ok) break;
            continue;
        }
        uint32_t e = __builtin_bswap32(old);
        if (__atomic_compare_exchange_n((uint32_t*)(vm_base + cursorAt), &e, __builtin_bswap32(after), false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
            afterHostStore(cursorAt, 4);
            break;
        }
    }
    COUNT(arena);
    if ((int32_t)bytes == 0 || after > limit) return 0;
    return old;
}
void arena_alloc_atomic(ppu_context* c)
{
    const Addr out = argInt(c, 3), from = argInt(c, 6);
    const uint32_t bytes = argInt(c, 5);
    store32(out, 0);
    const Addr place = arenaTake(c, argInt(c, 7), argInt(c, 8), bytes, argInt(c, 9));
    store32(out, place);
    if ((int32_t)from != 0 && (int32_t)place != 0 && !copyGuest(place, from, bytes)) {
        KeepLink keep(c);
        StackFrame f(c, 0x40);
        c->gpr[3] = place; c->gpr[4] = from; c->gpr[5] = bytes;
        callGame(c, 0x00626900, 0x00473CB4);
    }
    returnAddr(c, out);
}
/* 0x473CEC (out, arena, bytes, from): the arena's cursor at +0x203C, its limit at +0x2040, alignment 128 */
static Addr arenaAlloc(ppu_context* c, Addr arena, uint32_t bytes, Addr from)
{
    const Addr place = arenaTake(c, arena + 0x203C, load32(arena + 0x2040), bytes, 128);
    if ((int32_t)from != 0 && (int32_t)place != 0 && !copyGuest(place, from, bytes)) {
        KeepLink keep(c);
        StackFrame f(c, 0x40);
        c->gpr[3] = place; c->gpr[4] = from; c->gpr[5] = bytes;
        callGame(c, 0x00626900, 0x00473CB4);
    }
    return place;
}
void arena_alloc_128(ppu_context* c)
{
    const Addr out = argInt(c, 3);
    store32(out, arenaAlloc(c, argInt(c, 4), argInt(c, 5), argInt(c, 6)));
    returnAddr(c, out);
}
/* the S1 check's record of the fetches (draw_dispatch.cpp): off outside PS3_PC_S1_CHECK / MAIN1_CHECK */
struct Fetch { uint64_t seq; Addr place; uint32_t bytes; Addr holder; uint32_t thread; };
static Fetch s_trace[4096];
static uint64_t s_traceSeq;
static bool s_traceOn;
void arenaTraceOn() { s_traceOn = true; }
uint64_t arenaTraceSeq() { return __atomic_load_n(&s_traceSeq, __ATOMIC_ACQUIRE); }
void arenaTraceShow(Addr at, uint64_t since)
{
    const uint64_t now = arenaTraceSeq();
    int shown = 0;
    for (uint64_t n = 0; n < 4096 && n < now && shown < 4; n++) {
        const Fetch f = s_trace[(now - 1 - n) & 4095];
        if (f.place && at - f.place < f.bytes) {
            fprintf(stderr, "[main1-check]   fetch %llu (%s the patch) by thread %08X for program %08X: %08X + %X\n", (unsigned long long)f.seq,
                    f.seq >= since ? "after" : "before", f.thread, f.holder, f.place, f.bytes);
            shown++;
        }
    }
    if (!shown) fprintf(stderr, "[main1-check]   no fetch of the last 4096 took a piece there\n");
}
/* 0x2FA488 (holder): holder+0x10 = a piece of the frame's arena ([0x9AA768]) with the holder's data in it (from
 * holder+0x10 when set, else its source's own: source = [[holder+8]+0x24], bytes = [source], data = source +
 * [source+0x10]); holder+0x14 = 1. r3 as the game's leaves it (the place of its out word on its stack). */
void acquire_buffer(ppu_context* c)
{
    const Addr holder = argInt(c, 3);
    const Addr source = load32(load32(holder + 8) + 0x24);
    Addr from = load32(holder + 0x10);
    if ((int32_t)from == 0) from = source + load32(source + 0x10);
    const Addr arena = load32(tocWord(c, -0x7B3C) - 0x7FBC);
    const Addr place = arenaAlloc(c, arena, load32(source), from);
    store32(holder + 0x10, place);
    store8(holder + 0x14, 1);
    if (__builtin_expect(s_traceOn, 0)) {
        const uint64_t i = __atomic_fetch_add(&s_traceSeq, 1, __ATOMIC_ACQ_REL);
        s_trace[i & 4095] = {i, place, load32(source), holder, load32((Addr)c->gpr[13] - 0x7030u + 4u)};
    }
    COUNT(buffers);
    returnAddr(c, (Addr)c->gpr[1] - 0x90 + 0x70);
}

void runtime_heap_install()
{
    const char* all = getenv("PS3_PC_MAIN1");
    const char* locks = getenv("PS3_PC_LOCKS");
    s_inlineLocks = !((all && all[0] == '0' && !all[1]) || (locks && locks[0] == '0' && !locks[1]));
    const char* keep = getenv("PS3_PC_FRAMEALLOC_KEEP");
    s_keepBlocks = !(keep && keep[0] == '0' && !keep[1]);
    const char* ck = getenv("PS3_PC_MAIN1_CHECK");
    const char* s0 = getenv("PS3_PC_S0_CHECK");
    s_check = (ck && *ck && *ck != '0') || (s0 && *s0 && *s0 != '0');
}

void runtime_heap_report()
{
    const Counts& n = s_n;
    fprintf(stderr, "[heap] malloc %llu (+%llu the game's: %llu grow the heap), free %llu (+%llu the game's: %llu trim), lock waits %llu, unlocks"
                    " with a waiter %llu, traced %llu | frame allocators: push %llu (%llu took the game's lock), pop %llu, blocks kept %llu, freed %llu"
                    " | arena %llu (buffers %llu)\n",
            (unsigned long long)n.malloc, (unsigned long long)n.mallocGame, (unsigned long long)n.sys, (unsigned long long)n.free,
            (unsigned long long)n.freeGame, (unsigned long long)n.trim, (unsigned long long)n.slowLock, (unsigned long long)n.slowUnlock,
            (unsigned long long)n.trace, (unsigned long long)n.push, (unsigned long long)n.pushGame, (unsigned long long)n.pop,
            (unsigned long long)n.kept, (unsigned long long)n.freed, (unsigned long long)n.arena, (unsigned long long)n.buffers);
    if (n.chkMalloc || n.chkFree || n.chkPop)
        fprintf(stderr, "[heap-check] mspace_malloc %llu checked, %llu not the same; mspace_free %llu, %llu not the same; allocator_pop_block %llu, %llu not"
                        " the same; %llu not checked (held by another thread / frees blocks)\n",
                (unsigned long long)n.chkMalloc, (unsigned long long)n.chkMallocOff, (unsigned long long)n.chkFree, (unsigned long long)n.chkFreeOff,
                (unsigned long long)n.chkPop, (unsigned long long)n.chkPopOff, (unsigned long long)n.chkSkip);
}

}   /* namespace game */
