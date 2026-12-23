/* The physics' box trees (the broadphase's): the whole library, as PC code.
 *
 * What it keeps: eight trees of boxes (one per body category), each a tree of blocks of eight 32-byte entries
 *   +0x00 min x y z, +0x0C kind, +0x0D group, +0x0E count (closed node) or tag (body), +0x10 max x y z, +0x1C link
 * kind 0 = a closed node (link = its block, count = its entries), 2 = a body (link = the body's link object, whose
 * first word points back at this entry), 3 = a body that left, 4 = an open node (link = a node of the work area),
 * 0xFF = empty. The blocks come from a block heap (+0x20 free list, +0x3C blocks out, +0x0C: it may grow, 0x4E8198)
 * and are what the collision queries walk (SPU job 220 and the PPU's), from each tree's root entry (physics+0x8C +
 * 32 * tree).
 *
 * A build works in a tree object (0x11070 bytes from the frame allocator): +0 the root's home, +4 the block heap, +8
 * "the root entry changed", +0x10 the root entry, +0x30 the spare entry (the box being inserted), +0x50 a random
 * number generator (Bob Jenkins' small fast one), +0x60 the node pool {used, next, end, free list}, +0x70 room for 256
 * nodes of 0x110 bytes: +0 the block it came from, +4 its count, +6 flags (bit 0 kept, bit 1 changed, bits 2..: the
 * first entry whose bodies' back pointers are out of date, 8 = none), +8 its parent node (0: the root), +0xC the
 * entry that points at it, +0x10 its eight entries.
 * Opening a closed node copies its block into a node (bodies that left drop out); closing writes it back, fits the
 * parent entry's box around it (only when it moved by more than 1, squared), and points its new bodies back at it.
 * An insert walks down, at each full node taking the two of the nine boxes (eight entries and the new one) whose
 * common box is smallest (same group first) and putting them together one level down. When the 256 nodes run out,
 * everything but the path being worked on is closed (eviction).
 *
 * Exact: every word written, in the same places, and every decision. The decisions on floats are bit for bit the
 * PS3's on v2 and v3 alike: the box costs are (dx*dx + dy*dy) + dz*dz of one rounding each (the game's vmaddfp has a
 * zero addend, so fusing changes nothing); min and max keep the PS3's NaN and signed zeros, and its VMX's flush of
 * denormal results to 0 (non-Java mode) is done where it can change a byte or a decision.
 *
 * The one call into the game: the block heap's growth (0x4E8198), with its own return address. */
#include <stdio.h>
#include <stdlib.h>

#include "math3d.h"
#include "box_tree.h"
#include "nan_check.h"

extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);      /* a translated function that ends with a jump leaves the target here */

namespace game {
namespace {

enum : uint32_t {
    /* the tree object */
    kHome = 0x00, kHeap = 0x04, kRootChanged = 0x08, kRoot = 0x10, kSpare = 0x30, kRandom = 0x50,
    kPoolUsed = 0x60, kPoolNext = 0x64, kPoolEnd = 0x68, kPoolFree = 0x6C, kNodes = 0x70, kNodeRoom = 0x11000, kTreeBytes = 0x11070,
    /* a node */
    kNodeBytes = 0x110, kBlock = 0x00, kCount = 0x04, kFlags = 0x06, kFlagsLow = 0x07, kParent = 0x08, kParentEntry = 0x0C, kEntries = 0x10,
    kBlockBytes = 0x100,
    /* an entry */
    kEntryBytes = 32, kKind = 0x0C, kGroup = 0x0D, kChildren = 0x0E, kLink = 0x1C,
    /* the block heap */
    kHeapMayGrow = 0x0C, kHeapFree = 0x20, kHeapOut = 0x3C,
    /* the game */
    kToc = 0x009DB730, kHeapGrow = 0x004E8198, kHeapGrowReturn = 0x004E716C,
};
enum : int { kGroup8 = 8 };                                     /* PS3_PC_BOXTREE, for the NaN check */
enum : int { kClosed = 0, kBody = 2, kGone = 3, kOpen = 4 };
enum : uint8_t { kKept = 1, kChanged = 2 };
static const float kFltMax = 3.40282347e+38f, kFltMin = 1.17549435e-38f;

PC_INLINE uint32_t rotateLeft(uint32_t v, int k) { return (v << k) | (v >> (32 - k)); }
PC_INLINE uint32_t be32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

/* The PS3's VMX runs in non-Java mode (VSCR[NJ], the engine's default too): a denormal result is a zero of its sign */
PC_INLINE Vec flushDenormals(Vec v)
{
    const __m128i x = _mm_castps_si128(v);
    const __m128i tiny = _mm_cmpeq_epi32(_mm_and_si128(x, _mm_set1_epi32(0x7F800000)), _mm_setzero_si128());
    return _mm_castsi128_ps(_mm_andnot_si128(_mm_and_si128(tiny, _mm_set1_epi32(0x7FFFFFFF)), x));
}
/* a NaN of a, else a NaN of b (quieted, sign and payload kept), else r (an add would do it, but the compiler may
 * swap an add's operands, and with two NaNs that picks the other one) */
PC_INLINE Vec nanOf(Vec r, Vec a, Vec b)
{
    const Vec quiet = _mm_castsi128_ps(_mm_set1_epi32(0x00400000));
    r = _mm_blendv_ps(r, _mm_or_ps(b, quiet), _mm_cmpunord_ps(b, b));
    return _mm_blendv_ps(r, _mm_or_ps(a, quiet), _mm_cmpunord_ps(a, a));
}
/* vmaxfp / vminfp: NaN if either is NaN (the first one's), +0 above -0, flushed */
PC_INLINE Vec maxOf(Vec a, Vec b)
{
    const Vec m = _mm_blendv_ps(_mm_max_ps(a, b), _mm_and_ps(a, b), _mm_cmpeq_ps(a, b));
    return flushDenormals(nanOf(m, a, b));
}
PC_INLINE Vec minOf(Vec a, Vec b)
{
    const Vec m = _mm_blendv_ps(_mm_min_ps(a, b), _mm_or_ps(a, b), _mm_cmpeq_ps(a, b));
    return flushDenormals(nanOf(m, a, b));
}
/* (Its NaN bits are never stored: the costs and distances are only compared, where any NaN is "no".)
 * x*x + y*y + z*z as the PS3 adds it, squares below the smallest normal float as 0 (flushed; the sums of these are
 * 0 or normal, and a denormal difference squares to 0 anyway) */
PC_INLINE float squaredLength(Vec v)
{
    Vec s = mul(v, v);
    s = _mm_andnot_ps(_mm_cmplt_ps(s, splat(kFltMin)), s);
    return first(add(add(s, lane<1>(s)), lane<2>(s)));
}

/* ---- the game's memory, as the library reads and writes it ---- */

/* the real one */
struct GameMemory {
    ppu_context* c;
    uint8_t u8(Addr a) const { return load8(a); }
    uint16_t u16(Addr a) const { uint16_t v; memcpy(&v, vm_base + a, 2); return __builtin_bswap16(v); }
    uint32_t u32(Addr a) const { return load32(a); }
    Vec vec(Addr a) const { return loadVec(a); }
    void readRaw(Addr a, uint8_t* to, uint32_t n) const { memcpy(to, vm_base + a, n); }
    void put8(Addr a, uint8_t v) { store8(a, v); }
    void put16(Addr a, uint16_t v)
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
    void put32(Addr a, uint32_t v) { store32(a, v); }
    void putVec(Addr a, Vec v)                                    /* stvx: the 16 bytes the address is in */
    {
        uint32_t w[4];
        _mm_storeu_ps((float*)w, v);
        storeWords(a & ~15u, w, 4);
    }
    /* bytes as they are in the game's memory (big-endian), n a multiple of 4 */
    void writeRaw(Addr a, const uint8_t* from, uint32_t n)
    {
        while (n) {
            const uint32_t k = n < 256 ? n : 256, first = a >> 12, last = (a + k - 1) >> 12;
            if (__builtin_expect(g_ppu_st_pmap[first] == 1 && g_ppu_st_pmap[last] == 1, 1)) {
                memcpy(vm_base + a, from, k);
                __atomic_signal_fence(__ATOMIC_SEQ_CST);
                if (__builtin_expect(__atomic_load_n(&g_ppu_st_pmap[first], __ATOMIC_RELAXED) != 1 || __atomic_load_n(&g_ppu_st_pmap[last], __ATOMIC_RELAXED) != 1, 0))
                    ppu_store_pm_recheck(a, k);
            } else {
                for (uint32_t i = 0; i < k; i += 4) ppu_lean_st32(a + i, be32(from + i));
            }
            a += k; from += k; n -= k;
        }
    }
    void copy(Addr to, Addr from, uint32_t n)
    {
        uint8_t b[256];
        for (uint32_t k; n; to += k, from += k, n -= k) { k = n < 256 ? n : 256; readRaw(from, b, k); writeRaw(to, b, k); }
    }
    void clear(Addr to, uint32_t n)
    {
        static const uint8_t zeros[256] = {0};
        for (uint32_t k; n; to += k, n -= k) { k = n < 256 ? n : 256; writeRaw(to, zeros, k); }
    }
    /* 0x4E8198 (heap): more blocks */
    void growHeap(Addr heap)
    {
        const uint64_t lr = c->lr;
        c->gpr[3] = heap;
        call(c, Method{kHeapGrow, kToc}, kHeapGrowReturn);
        c->lr = lr;
    }
    /* PS3_PC_MAIN2_NANCHECK: the box of the entry at e (min x y z, max x y z; +0xC and +0x1C are integers) */
    void nanBox(const char* fn, const char* field, Addr e) const
    {
        if (__builtin_expect(!g_nanCheck, 1)) return;
        nanVecLanes(kGroup8, fn, field, e, 7);
        nanVecLanes(kGroup8, fn, field, e + 16, 7);
    }
    void nanEntries(const char* fn, const char* field, Addr first, int32_t n) const
    {
        if (__builtin_expect(!g_nanCheck, 1)) return;
        for (int32_t i = 0; i < n && i < 8; i++) nanBox(fn, field, first + 32u * (uint32_t)i);
    }
    void lost()
    {
        static bool said;
        if (!said) { said = true; fprintf(stderr, "[main1] box_tree: no node free even after closing all others (the game would write through address 0 here); the insert stops\n"); }
    }
};

/* The check's: the game's memory with this version's writes kept apart, by lines of 16 bytes (the line as the game
 * had it, the bytes written over it and which). Nothing of the game's is changed. */
class Shadow {
public:
    bool stopped = false;                                         /* it needed the game (heap growth) or ran out of room */
    bool begin()
    {
        if (!line_) line_ = (Line*)calloc(kLines, sizeof(Line));
        if (!line_) return false;
        if (++stamp_ == 0) { memset(line_, 0, (size_t)kLines * sizeof(Line)); stamp_ = 1; }
        used_ = 0; stopped = false;
        return true;
    }
    uint8_t u8(Addr a) const { const Line* l = find(a >> 4); return l ? l->b[a & 15] : vm_base[a]; }
    uint16_t u16(Addr a) const { return (uint16_t)((u8(a) << 8) | u8(a + 1)); }
    uint32_t u32(Addr a) const { return ((uint32_t)u16(a) << 16) | u16(a + 2); }
    Vec vec(Addr a) const
    {
        uint8_t r[16];
        readRaw(a & ~15u, r, 16);
        return _mm_castsi128_ps(swapWords(_mm_loadu_si128((const __m128i*)r)));
    }
    void readRaw(Addr a, uint8_t* to, uint32_t n) const { for (uint32_t i = 0; i < n; i++) to[i] = u8(a + i); }
    void put8(Addr a, uint8_t v)
    {
        Line* l = make(a >> 4);
        if (!l) return;
        l->b[a & 15] = v;
        l->written |= (uint16_t)(1u << (a & 15));
    }
    void put16(Addr a, uint16_t v) { put8(a, (uint8_t)(v >> 8)); put8(a + 1, (uint8_t)v); }
    void put32(Addr a, uint32_t v) { put16(a, (uint16_t)(v >> 16)); put16(a + 2, (uint16_t)v); }
    void putVec(Addr a, Vec v)
    {
        uint8_t r[16];
        _mm_storeu_si128((__m128i*)r, swapWords(_mm_castps_si128(v)));
        writeRaw(a & ~15u, r, 16);
    }
    void writeRaw(Addr a, const uint8_t* from, uint32_t n) { for (uint32_t i = 0; i < n; i++) put8(a + i, from[i]); }
    void copy(Addr to, Addr from, uint32_t n)
    {
        uint8_t b[256];
        for (uint32_t k; n; to += k, from += k, n -= k) { k = n < 256 ? n : 256; readRaw(from, b, k); writeRaw(to, b, k); }
    }
    void clear(Addr to, uint32_t n) { for (uint32_t i = 0; i < n; i++) put8(to + i, 0); }
    void growHeap(Addr) { stopped = true; }
    void nanBox(const char*, const char*, Addr) const {}           /* the check's dry run reports nothing: the game's own run follows */
    void nanEntries(const char*, const char*, Addr, int32_t) const {}
    void lost() { stopped = true; }
    bool wrote(Addr a) const { const Line* l = find(a >> 4); return l && (l->written >> (a & 15) & 1); }
    /* every byte written: f(address, value) */
    template <class F> void eachWritten(F f) const
    {
        for (uint32_t i = 0; i < kLines; i++) {
            const Line& l = line_[i];
            if (l.stamp != stamp_) continue;
            for (uint32_t k = 0; k < 16; k++)
                if (l.written >> k & 1) f((l.tag << 4) + k, l.b[k]);
        }
    }

private:
    enum : uint32_t { kLines = 1u << 15 };
    struct Line { uint32_t tag, stamp; uint16_t written; uint8_t b[16]; };
    Line* line_ = 0;
    uint32_t stamp_ = 0, used_ = 0;
    static uint32_t slotOf(uint32_t tag) { return (tag * 2654435761u) >> 17; }
    const Line* find(uint32_t tag) const
    {
        for (uint32_t h = slotOf(tag);; h = (h + 1) & (kLines - 1)) {
            const Line& l = line_[h];
            if (l.stamp != stamp_) return 0;
            if (l.tag == tag) return &l;
        }
    }
    Line* make(uint32_t tag)
    {
        for (uint32_t h = slotOf(tag);; h = (h + 1) & (kLines - 1)) {
            Line& l = line_[h];
            if (l.stamp == stamp_) { if (l.tag == tag) return &l; continue; }
            if (used_ >= kLines / 4 * 3) { stopped = true; return 0; }
            used_++;
            l.stamp = stamp_; l.tag = tag; l.written = 0;
            memcpy(l.b, vm_base + (tag << 4), 16);
            return &l;
        }
    }
};

/* ---- the library ---- */
template <class M> struct Builder {
    M& m;
    const Addr t;
    const char* fn;                                               /* the slot's name, for the NaN check */

    int32_t count(Addr node) const { return (int16_t)m.u16(node + kCount); }
    static Addr slot(Addr node, int32_t i) { return node + kEntries + (uint32_t)i * kEntryBytes; }
    int kind(Addr e) const { return (int8_t)m.u8(e + kKind); }
    Addr rootNode() const { return m.u32(t + kRoot + kLink); }

    /* 0x4E5BD4 (tree, node, i): the node changed from entry i on (no node: the root entry changed) */
    void touched(Addr node, int32_t from)
    {
        if (!node) { m.put8(t + kRootChanged, 1); return; }
        const uint16_t flags = m.u16(node + kFlags) | kChanged;
        int32_t first = (int16_t)flags >> 2;
        if (first > from) first = from;
        m.put16(node + kFlags, (uint16_t)((flags & 3) | ((uint32_t)(first & 0x3FFF) << 2)));
    }
    /* 0x4E5C2C (tree, node, i, entry): the entry into place i; an open node it leads to learns where it now hangs */
    void place(Addr node, int32_t i, Addr from)
    {
        const Addr to = slot(node, i);
        m.copy(to, from, kEntryBytes);
        if (m.u8(from + kKind) == kOpen) {
            const Addr child = m.u32(from + kLink);
            m.put32(child + kParent, node);
            m.put32(child + kParentEntry, to);
        }
        touched(node, i);
    }
    /* 0x4E6310: a node of the pool, cleared (0: none left) */
    Addr newNode()
    {
        Addr node = m.u32(t + kPoolFree);
        if (node) {
            m.put32(t + kPoolFree, m.u32(node));
            m.put32(t + kPoolUsed, m.u32(t + kPoolUsed) + 1);
        } else {
            node = m.u32(t + kPoolNext);
            if (m.u32(t + kPoolEnd) <= node) return 0;
            m.put32(t + kPoolNext, node + kNodeBytes);
            m.put32(t + kPoolUsed, m.u32(t + kPoolUsed) + 1);
            if (!node) return 0;
        }
        m.clear(node, kNodeBytes);
        m.put16(node + kFlags, 8 << 2);
        return node;
    }
    void freeNode(Addr node)
    {
        const uint32_t used = m.u32(t + kPoolUsed) - 1, next = m.u32(t + kPoolFree);
        m.put32(node, next);
        m.put32(t + kPoolUsed, used);
        m.put32(t + kPoolFree, node);
    }
    /* a block from the heap (0: none) */
    Addr takeBlock()
    {
        const Addr heap = m.u32(t + kHeap);
        Addr block = m.u32(heap + kHeapFree);
        if (!block) {
            if (!m.u32(heap + kHeapMayGrow)) return 0;
            m.growHeap(heap);
            block = m.u32(heap + kHeapFree);
            if (!block) return 0;
        }
        m.put32(heap + kHeapOut, m.u32(heap + kHeapOut) + 1);
        m.put32(heap + kHeapFree, m.u32(block));
        return block;
    }

    /* 0x4E63D8 (tree, may evict, parent node, entry): the closed node of the entry opened (its bodies that left
     * dropped, the last one taking the place); 0: no node free (with mayEvict, the others are closed first) */
    Addr open(bool mayEvict, Addr parent, Addr e)
    {
        Addr node = newNode();
        if (!node) {
            if (!mayEvict) return 0;
            evict(parent);
            node = newNode();
            if (!node) { m.lost(); return 0; }
        }
        const Addr block = m.u32(e + kLink);
        m.put32(node + kBlock, block);
        m.put16(node + kCount, m.u16(e + kChildren));
        m.copy(node + kEntries, block, kBlockBytes);
        m.put32(e + kLink, node);
        m.put8(e + kKind, kOpen);
        m.put32(node + kParent, parent);
        m.put32(node + kParentEntry, e);
        for (int32_t i = 0; i < count(node);) {
            if (kind(slot(node, i)) != kGone) { i++; continue; }
            const int32_t last = (int16_t)(uint16_t)(m.u16(node + kCount) - 1);
            m.put16(node + kCount, (uint16_t)last);
            if (i < last) place(node, i, slot(node, last));
            touched(node, i);
        }
        return node;
    }
    /* 0x4E5B48 (tree, node, bit): "kept" on the node, the ones above it and its open children */
    void setKept(Addr node, uint8_t bit) { m.put8(node + kFlagsLow, (uint8_t)((m.u8(node + kFlagsLow) & ~1u) | bit)); }
    void keep(Addr node, uint8_t bit)
    {
        for (Addr n = node; n; n = m.u32(n + kParent)) setKept(n, bit);
        for (int32_t i = 0; i < count(node); i++) {
            const Addr e = slot(node, i);
            if (m.u8(e + kKind) == kOpen) setKept(m.u32(e + kLink), bit);
        }
    }
    /* 0x4E6234 (tree, node): room in the pool: every open node is closed but this one's path and children */
    void evict(Addr node)
    {
        keep(node, 1);
        closeAll(t + kRoot);
        closeAll(t + kSpare);
        keep(node, 0);
    }
    /* 0x4E6158 (tree, entry): the open nodes under the entry closed, deepest first (kept ones stay open) */
    void closeAll(Addr e)
    {
        if (m.u8(e + kKind) != kOpen) return;
        const Addr node = m.u32(e + kLink);
        for (int32_t i = 0, n = count(node); i < n; i++) closeAll(slot(node, i));
        if (m.u8(node + kFlagsLow) & kKept) return;
        close(node);
    }
    /* does the box corner a lie more than 1 (squared) from b? (NaN: no) */
    static bool moved(Vec a, Vec b) { return squaredLength(sub(a, b)) > 1.0f; }
    /* 0x4E5D64 (tree, node): back into its block; when it changed, its count and box up into the entry above,
     * its bodies from the first changed place on pointed at their new places */
    void close(Addr node)
    {
        const Addr up = m.u32(node + kParentEntry);
        m.put8(up + kKind, kClosed);
        m.put32(up + kLink, m.u32(node + kBlock));
        if (!(m.u8(node + kFlagsLow) & kChanged)) { freeNode(node); return; }
        const int32_t n = count(node);
        if ((int32_t)m.u16(up + kChildren) != n) {
            m.put16(up + kChildren, (uint16_t)n);
            touched(m.u32(node + kParent), 8);
        }
        /* the box around the entries, and their group (-1 and the whole world when they differ) */
        Vec lo, hi;
        int group;
        if (n == 0) {
            lo = hi = zero();
            group = -1;
        } else {
            lo = splat(kFltMax); hi = splat(-kFltMax);
            group = (int8_t)m.u8(slot(node, 0) + kGroup);
            for (int32_t i = 0; i < n; i++) {
                const Addr e = slot(node, i);
                if ((int8_t)m.u8(e + kGroup) != group) { lo = splat(-kFltMax); hi = splat(kFltMax); group = -1; break; }
                lo = minOf(lo, m.vec(e));
                hi = maxOf(hi, m.vec(e + 16));
            }
        }
        if ((int8_t)m.u8(up + kGroup) != group || moved(m.vec(up), lo) || moved(m.vec(up + 16), hi)) {
            alignas(16) uint32_t l[4], h[4];
            _mm_store_ps((float*)l, lo); _mm_store_ps((float*)h, hi);
            m.put8(up + kGroup, (uint8_t)group);
            m.put32(up, l[0]); m.put32(up + 4, l[1]); m.put32(up + 8, l[2]);
            m.put32(up + 16, h[0]); m.put32(up + 20, h[1]); m.put32(up + 24, h[2]);
            m.nanBox(fn, "box tree node box (refit)", up);
            touched(m.u32(node + kParent), 8);
        }
        const Addr block = m.u32(node + kBlock);
        for (int32_t i = (int16_t)m.u16(node + kFlags) >> 2; i < n; i++) {
            const Addr e = slot(node, i);
            if (m.u8(e + kKind) == kBody) m.put32(m.u32(e + kLink), block + (uint32_t)i * kEntryBytes);
        }
        m.copy(block, node + kEntries, kBlockBytes);
        m.nanEntries(fn, "box tree block entry box", block, n);
        freeNode(node);
    }

    /* 0x4E6CB8 (tree, node): the spare entry into the node or below it */
    void insertInto(Addr node)
    {
        const Addr spare = t + kSpare;
        const int32_t n = count(node);
        if (n <= 7) {
            m.put16(node + kCount, (uint16_t)(m.u16(node + kCount) + 1));
            place(node, n, spare);
            return;
        }
        /* full: of the nine boxes (entries 0..7, the spare 8) the two whose common box is smallest, those of the same
         * group first; the first pair found wins a tie (i up from 1, j down from i - 1) */
        Vec lo[9], hi[9];
        int group[9];
        for (int k = 0; k < 8; k++) {
            const Addr e = slot(node, k);
            lo[k] = m.vec(e); hi[k] = m.vec(e + 16); group[k] = (int8_t)m.u8(e + kGroup);
        }
        lo[8] = m.vec(spare); hi[8] = m.vec(spare + 16); group[8] = (int8_t)m.u8(spare + kGroup);
        float best = kFltMax;
        int bestSame = 0, bi = -1, bj = -1;
        for (int i = 1; i <= 8; i++)
            for (int j = i - 1; j >= 0; j--) {
                const float cost = squaredLength(sub(maxOf(hi[i], hi[j]), minOf(lo[i], lo[j])));
                const int same = group[i] == group[j];
                if (same > bestSame || (same == bestSame && best > cost)) { best = cost; bestSame = same; bi = i; bj = j; }
            }
        /* (no pair at all, bi = bj = -1, only when no groups match and every cost is NaN or infinite: the game then
         * works on "entry -1", the 32 bytes before the entries; so does this) */
        if (bi <= 7) {                                            /* two entries: the spare takes the place of i, i goes down to j */
            uint8_t was[kEntryBytes];
            m.readRaw(slot(node, bi), was, kEntryBytes);
            place(node, bi, spare);
            m.writeRaw(spare, was, kEntryBytes);
            if (was[kKind] == kOpen) {
                const Addr child = be32(was + kLink);
                m.put32(child + kParentEntry, spare);
                m.put32(child + kParent, 0);
            }
        }
        const Addr e = slot(node, bj);
        const int k = kind(e);
        if (k == kClosed) {
            if (!open(true, node, e)) return;
            insertInto(m.u32(e + kLink));
            return;
        }
        if (k == kOpen) { insertInto(m.u32(e + kLink)); return; }
        /* a body (or an empty place): a new node with it and the spare in its place */
        Addr fresh = newNode();
        if (!fresh) {
            evict(node);
            fresh = newNode();
            if (!fresh) { m.lost(); return; }
        }
        const Addr block = takeBlock();
        m.put16(fresh + kCount, 2);
        m.put32(fresh + kBlock, block);
        place(fresh, 0, e);
        place(fresh, 1, spare);
        m.nanEntries(fn, "box tree split node entry box", fresh + kEntries, 2);
        m.put32(fresh + kParent, node);
        m.put32(fresh + kParentEntry, e);
        touched(fresh, 0);
        m.put32(e + kLink, fresh);
        m.put8(e + kKind, kOpen);
    }
    /* 0x4E6AA8 (entry): empty */
    void clearEntry(Addr e)
    {
        m.putVec(e + 16, zero());
        m.putVec(e, zero());
        m.put8(e + kKind, 0xFF);
        m.put8(e + kGroup, 0xFF);
    }
    /* 0x4E71AC (tree, record) */
    void insert(Addr record)
    {
        m.copy(t + kSpare, record, kEntryBytes);
        m.nanBox(fn, "box tree inserted box", t + kSpare);
        insertInto(rootNode());
        clearEntry(t + kSpare);
    }
    void insertWords(const uint32_t w[8])
    {
        for (int i = 0; i < 8; i++) m.put32(t + kSpare + 4 * i, w[i]);
        m.nanBox(fn, "box tree inserted box", t + kSpare);
        insertInto(rootNode());
        clearEntry(t + kSpare);
    }

    /* 0x4F2C28: the next random number */
    uint32_t random()
    {
        const Addr s = t + kRandom;
        const uint32_t a = m.u32(s), b = m.u32(s + 4), c = m.u32(s + 8), d = m.u32(s + 12);
        const uint32_t e = a - rotateLeft(b, 27), na = b ^ rotateLeft(c, 17), nd = e + na;
        m.put32(s + 4, c + d); m.put32(s + 8, e + d); m.put32(s + 12, nd); m.put32(s, na);
        return nd;
    }
    /* 0x4E6C08 (tree, seed) */
    void init(uint32_t seed)
    {
        m.putVec(t + 0x40, zero()); m.putVec(t + 0x10, zero()); m.putVec(t + 0x20, zero());
        m.put8(t + kRootChanged, 0); m.put32(t + kHome, 0); m.put32(t + kHeap, 0);
        m.putVec(t + 0x30, zero());
        uint32_t s[4] = {0xF1EA5EEDu, seed, seed, seed};                /* 0x4F2C6C: the seed, then ten numbers drawn */
        for (int i = 0; i < 10; i++) {
            const uint32_t e = s[0] - rotateLeft(s[1], 27), na = s[1] ^ rotateLeft(s[2], 17);
            s[1] = s[2] + s[3]; s[2] = e + s[3]; s[3] = e + na; s[0] = na;
        }
        for (int i = 0; i < 4; i++) m.put32(t + kRandom + 4 * i, s[i]);
        m.put32(t + kPoolFree, 0); m.put32(t + kPoolUsed, 0);
        m.put32(t + kPoolEnd, t + kNodes + kNodeRoom); m.put32(t + kPoolNext, t + kNodes);
        clearEntry(t + kRoot);
        clearEntry(t + kSpare);
    }
    /* 0x4E6A3C (tree, home, heap): the root entry from its home, opened */
    Addr openRoot(Addr home, Addr heap)
    {
        m.put32(t + kHeap, heap);
        m.put32(t + kHome, home);
        m.copy(t + kRoot, home, kEntryBytes);
        return open(false, 0, t + kRoot);
    }
    /* 0x4E6944 (tree, entry): every closed node under an open entry opened (until the pool runs out) */
    void openAll(Addr e)
    {
        if (m.u8(e + kKind) != kOpen) return;
        const Addr node = m.u32(e + kLink);
        for (int32_t i = 0; i < count(node); i++) {
            const Addr x = slot(node, i);
            if (m.u8(x + kKind) == kClosed && !open(false, node, x)) return;
            openAll(x);
        }
    }
    /* 0x4E655C (tree, entry): deepest first, a node whose children's entries (and its own bodies) number 8 or fewer
     * takes them all in place of its children; its bodies that left drop out */
    void compact(Addr e)
    {
        if (m.u8(e + kKind) != kOpen) return;
        const Addr node = m.u32(e + kLink);
        if (count(node) > 0) {
            for (int32_t i = 0; i < count(node); i++) compact(slot(node, i));
            int32_t total = 0;
            for (int32_t i = 0, n = count(node); i < n; i++) {
                const Addr x = slot(node, i);
                const int k = kind(x);
                if (k == kClosed) total += m.u16(x + kChildren);
                else if (k == 1 || k == kBody) total += 1;
                else if (k == kOpen) total += count(m.u32(x + kLink));
            }
            if (total > 8) return;
        }
        for (int32_t i = 0; i < count(node); i++) {
            const Addr x = slot(node, i);
            if (m.u8(x + kKind) == kClosed) open(false, node, x);
        }
        /* the new entries (the game's 256 bytes on its stack; more only when a closed node with a count of 0 could
         * not be opened (no node free), where the game writes over its own stack: here they are cut at 16) */
        enum { kRoom = 16 * kEntryBytes };
        uint8_t now[kRoom];
        memset(now, 0, kBlockBytes);
        int32_t out = 0;
        if (count(node) > 0) {
            for (int32_t i = 0; i < count(node); i++) {
                const Addr x = slot(node, i);
                const int k = kind(x);
                if (k < 0) continue;
                if (k <= 2) {
                    if ((uint32_t)(out + 1) * kEntryBytes <= kRoom) m.readRaw(x, now + (uint32_t)out * kEntryBytes, kEntryBytes);
                    out++;
                    continue;
                }
                if (k != kOpen) continue;
                const Addr child = m.u32(x + kLink);
                const int32_t n = count(child);
                if (n > 0 && out >= 0 && (uint32_t)(out + n) * kEntryBytes <= kRoom) m.readRaw(child + kEntries, now + (uint32_t)out * kEntryBytes, (uint32_t)n * kEntryBytes);
                const Addr block = m.u32(child + kBlock);
                out += n;
                if (block) {                                      /* its block back to the heap */
                    const Addr heap = m.u32(t + kHeap);
                    const uint32_t blocksOut = m.u32(heap + kHeapOut) - 1, next = m.u32(heap + kHeapFree);
                    m.put32(heap + kHeapFree, block);
                    m.put32(heap + kHeapOut, blocksOut);
                    m.put32(block, next);
                }
                freeNode(child);
            }
        }
        m.put16(node + kCount, (uint16_t)out);
        m.writeRaw(node + kEntries, now, kBlockBytes);
        m.nanEntries(fn, "box tree merged entry box", node + kEntries, out);
        for (int32_t i = 0; i < out; i++) {
            const Addr x = slot(node, i);
            if (m.u8(x + kKind) == kOpen) {
                const Addr child = m.u32(x + kLink);
                m.put32(child + kParentEntry, x);
                m.put32(child + kParent, node);
            }
        }
        touched(node, 0);
    }
    /* 0x4E6AC8: from the root down, each time into one of the node's nodes picked at random (opening it) */
    void rebalance()
    {
        for (Addr node = rootNode(); node;) {
            if (count(node) <= 0) return;
            uint32_t seen = 0;
            Addr pick = 0;
            for (int32_t i = 0; i < count(node); i++) {
                const Addr x = slot(node, i);
                const int k = kind(x);
                if (k != kClosed && k != kOpen) continue;
                seen++;
                if (random() % seen == 0) pick = x;
            }
            if (!pick) return;
            if (m.u8(pick + kKind) == kClosed && !open(false, node, pick)) return;
            node = m.u32(pick + kLink);
        }
    }
    /* 0x4E62AC: every open node closed; the root entry home when it changed */
    void finish()
    {
        closeAll(t + kRoot);
        if (m.u8(t + kRootChanged)) m.copy(m.u32(t + kHome), t + kRoot, kEntryBytes);
    }
};

/* the game's own version, from its hook */
void runGame(ppu_context* c, ppu_hook_body body)
{
    body(c);
    while (__builtin_expect(g_trampoline_fn != 0, 0)) {
        void (*next)(void*) = g_trampoline_fn;
        g_trampoline_fn = 0;
        next(c);
    }
}

static const char* slotName(uint32_t address)
{
    switch (address) {
    case 0x004E6C08: return "box_tree_init"; case 0x004E6A3C: return "box_tree_open_root"; case 0x004E71AC: return "box_tree_insert";
    case 0x004E6A2C: return "box_tree_open_all"; case 0x004E6934: return "box_tree_compact"; case 0x004E6AC8: return "box_tree_rebalance";
    }
    return "box_tree_finish";
}
/* one call of one of the seven, on memory m; r3 as the game leaves it (gives: there is one to compare) */
template <class M> uint32_t runSlot(uint32_t address, const ppu_context* c, M& m, bool& gives)
{
    const Addr t = argInt(c, 3);
    Builder<M> b{m, t, slotName(address)};
    gives = true;
    switch (address) {
    case 0x004E6C08: b.init(argInt(c, 4)); return t + kSpare;
    case 0x004E6A3C: return b.openRoot(argInt(c, 4), argInt(c, 5));
    case 0x004E71AC: b.insert(argInt(c, 4)); return t + kSpare;
    case 0x004E6A2C: b.openAll(t + kRoot); break;
    case 0x004E6934: b.compact(t + kRoot); break;
    case 0x004E6AC8: b.rebalance(); break;
    case 0x004E62AC: b.finish(); break;
    }
    gives = false;
    return 0;
}

}   /* namespace */

/* ---- the hook slots ---- */
void box_tree_init(ppu_context* c) { const Addr t = argInt(c, 3); box_tree::init(c, t, argInt(c, 4)); c->gpr[3] = t + kSpare; }
void box_tree_open_root(ppu_context* c) { c->gpr[3] = box_tree::openRoot(c, argInt(c, 3), argInt(c, 4), argInt(c, 5)); }
void box_tree_open_all(ppu_context* c) { box_tree::openAll(c, argInt(c, 3)); }
void box_tree_compact(ppu_context* c) { box_tree::compact(c, argInt(c, 3)); }
void box_tree_insert(ppu_context* c) { const Addr t = argInt(c, 3); box_tree::insert(c, t, argInt(c, 4)); c->gpr[3] = t + kSpare; }
void box_tree_rebalance(ppu_context* c) { box_tree::rebalance(c, argInt(c, 3)); }
void box_tree_finish(ppu_context* c) { box_tree::finish(c, argInt(c, 3)); }

namespace box_tree {
void init(ppu_context* c, Addr tree, uint32_t seed) { GameMemory m{c}; Builder<GameMemory>{m, tree, "box_tree_init"}.init(seed); }
Addr openRoot(ppu_context* c, Addr tree, Addr home, Addr heap) { GameMemory m{c}; return Builder<GameMemory>{m, tree, "box_tree_open_root"}.openRoot(home, heap); }
void openAll(ppu_context* c, Addr tree) { GameMemory m{c}; Builder<GameMemory>{m, tree, "box_tree_open_all"}.openAll(tree + kRoot); }
void compact(ppu_context* c, Addr tree) { GameMemory m{c}; Builder<GameMemory>{m, tree, "box_tree_compact"}.compact(tree + kRoot); }
void insert(ppu_context* c, Addr tree, Addr record) { GameMemory m{c}; Builder<GameMemory>{m, tree, "box_tree_insert"}.insert(record); }
void insertWords(ppu_context* c, Addr tree, const uint32_t record[8]) { GameMemory m{c}; Builder<GameMemory>{m, tree, "box_tree_insert"}.insertWords(record); }
void rebalance(ppu_context* c, Addr tree) { GameMemory m{c}; Builder<GameMemory>{m, tree, "box_tree_rebalance"}.rebalance(); }
void finish(ppu_context* c, Addr tree) { GameMemory m{c}; Builder<GameMemory>{m, tree, "box_tree_finish"}.finish(); }
}

/* ---- the check ---- */
static Shadow s_shadow;
BoxTreeCheck g_boxTreeCheck = {{{0x004E6C08}, {0x004E6A3C}, {0x004E6A2C}, {0x004E6934}, {0x004E71AC}, {0x004E6AC8}, {0x004E62AC}}, 0};

void box_tree_check(ppu_context* c, ppu_hook_body body, uint32_t address)
{
    BoxTreeCheck& k = g_boxTreeCheck;
    BoxTreeCheck::Per* per = 0;
    for (BoxTreeCheck::Per& p : k.per) if (p.address == address) per = &p;
    static uint8_t* before;
    static int busy;
    Shadow& shadow = s_shadow;
    if (!per || __atomic_exchange_n(&busy, 1, __ATOMIC_ACQUIRE)) { runGame(c, body); return; }
    per->calls++;
    if (!before) before = (uint8_t*)malloc(kTreeBytes);
    if (!before || !shadow.begin()) { per->skipped++; runGame(c, body); __atomic_store_n(&busy, 0, __ATOMIC_RELEASE); return; }

    /* this version, on the shadow */
    const ppu_context entry = *c;
    const Addr t = argInt(c, 3);
    bool gives = false;
    const uint32_t mine = runSlot(address, &entry, shadow, gives);
    /* the tree object's used part, as it is before the game's own run */
    uint32_t span = 0x70;
    if (address != 0x004E6C08) {
        const uint32_t a = load32(t + kPoolNext) - t, b = shadow.u32(t + kPoolNext) - t;
        span = a > b ? a : b;
        if (span < 0x70 || span > kTreeBytes) span = kTreeBytes;
    }
    memcpy(before, vm_base + t, span);

    runGame(c, body);
    if (shadow.stopped) { per->skipped++; __atomic_store_n(&busy, 0, __ATOMIC_RELEASE); return; }
    per->compared++;
    uint64_t bad = 0;
    auto show = [&](Addr a, int game, int pc) {                  /* pc < 0: this version did not write it, it was -1 - pc */
        if (k.shown++ >= 12) return;
        char where[32] = "";
        if (a - t < kTreeBytes) snprintf(where, sizeof where, " (tree+%X)", a - t);
        if (pc < 0) fprintf(stderr, "[main1-check] box_tree %08X (tree %08X): byte %08X%s: game wrote %02X, pc nothing (was %02X)\n", address, t, a, where, game, -1 - pc);
        else fprintf(stderr, "[main1-check] box_tree %08X (tree %08X): byte %08X%s: game %02X, pc %02X\n", address, t, a, where, game, pc);
    };
    shadow.eachWritten([&](Addr a, uint8_t v) { if (vm_base[a] != v) { bad++; show(a, vm_base[a], v); } });
    for (uint32_t i = 0; i < span; i++)
        if (before[i] != vm_base[t + i] && !shadow.wrote(t + i)) { bad++; show(t + i, vm_base[t + i], -1 - (int)before[i]); }
    if (gives && (uint32_t)c->gpr[3] != mine) {
        bad++;
        if (k.shown++ < 12) fprintf(stderr, "[main1-check] box_tree %08X (tree %08X): r3 game %08X, pc %08X\n", address, t, (uint32_t)c->gpr[3], mine);
    }
    if (bad) { per->wrong++; per->bytes += bad; }
    __atomic_store_n(&busy, 0, __ATOMIC_RELEASE);
}

void box_tree_check_report()
{
    for (const BoxTreeCheck::Per& p : g_boxTreeCheck.per)
        if (p.calls)
            fprintf(stderr, "[main1-check] box_tree %08X: %llu calls, %llu compared, %llu not the same (%llu bytes), %llu skipped\n", p.address,
                    (unsigned long long)p.calls, (unsigned long long)p.compared, (unsigned long long)p.wrong, (unsigned long long)p.bytes,
                    (unsigned long long)p.skipped);
}

}   /* namespace game */
