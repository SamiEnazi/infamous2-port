/* The scene's transforms on the PC side: every node's last inputs, its local and its world matrix in arrays of host floats
 * (structure of arrays, one row per node). No game memory in here: transforms.cpp feeds it, tools/host/xform_store_host.py
 * tests it alone.
 *
 * A row remembers what its matrices were made from, as the raw bytes of the game's memory. The same bytes again = the node
 * did not move: nothing is computed. Other bytes in the parent's matrix only = the local matrix is kept, one product. */
#pragma once
#include <stdlib.h>
#include "trig.h"

namespace game {
namespace xf {

enum Field { kScale, kRotation, kOffset, kPivot, kPlace, kFields };      /* node +0x70 / +0x80 / +0x90, its pivot data +0x70 / +0x80 */
struct Raw { __m128i v[kFields]; };                                      /* as they lie in game memory (big-endian) */
struct RawMat { __m128i v[4]; };

PC_INLINE bool sameBytes(__m128i a, __m128i b) { return _mm_testz_si128(_mm_xor_si128(a, b), _mm_set1_epi32(-1)); }
PC_INLINE bool same(const Raw& a, const Raw& b)
{
    __m128i d = _mm_xor_si128(a.v[0], b.v[0]);
    for (int k = 1; k < kFields; k++) d = _mm_or_si128(d, _mm_xor_si128(a.v[k], b.v[k]));
    return _mm_testz_si128(d, d);
}
PC_INLINE bool same(const RawMat& a, const RawMat& b)
{
    __m128i d = _mm_xor_si128(a.v[0], b.v[0]);
    for (int k = 1; k < 4; k++) d = _mm_or_si128(d, _mm_xor_si128(a.v[k], b.v[k]));
    return _mm_testz_si128(d, d);
}
PC_INLINE Vec host(__m128i raw) { return _mm_castsi128_ps(swapWords(raw)); }
PC_INLINE __m128i raw(Vec v) { return swapWords(_mm_castps_si128(v)); }
PC_INLINE Mat4 host(const RawMat& m) { return Mat4{host(m.v[0]), host(m.v[1]), host(m.v[2]), host(m.v[3])}; }
PC_INLINE RawMat raw(const Mat4& m) { return RawMat{{raw(m.x), raw(m.y), raw(m.z), raw(m.pos)}}; }

/* the plain node's own matrix (0x4ABB84): turned and scaled about its pivot, then put in its place */
PC_INLINE Mat4 localOf(const Raw& in)
{
    Mat4 m = rotationScale(host(in.v[kRotation]), host(in.v[kScale]));
    const Vec turned = rotate(m, negate(host(in.v[kPivot])));
    m.pos = w1(add(add(turned, host(in.v[kPlace])), host(in.v[kOffset])));
    return m;
}
PC_INLINE bool finite(const Mat4& m)
{
    /* x - x is 0 for a number, NaN for NaN and infinity */
    const Vec d = _mm_add_ps(_mm_add_ps(_mm_sub_ps(m.x, m.x), _mm_sub_ps(m.y, m.y)), _mm_add_ps(_mm_sub_ps(m.z, m.z), _mm_sub_ps(m.pos, m.pos)));
    return _mm_movemask_ps(_mm_cmpord_ps(d, d)) == 15;
}

enum Outcome { kStill, kFollowed, kMoved, kRefused };                     /* refused: the new matrix is not a number, the last good one stays */

struct Store {
    enum : uint32_t { kFirstRows = 16384, kOld = 60000 };                 /* a row not used for this many ticks of the game's clock may go when the table is full */
    uint32_t rows, used, now, hashMask;
    uint32_t *node, *frame;
    uint8_t *hung, *known;                                                /* hangs on a parent's joint; has matrices */
    int32_t* hash;                                                        /* node -> row, -1 = free */
    Raw* in;
    RawMat *joint, *out;                                                  /* the parent's joint and the world matrix, as bytes */
    Mat4 *local, *world;

    template <class T> static T* room(uint32_t n)
    {
#ifdef _WIN32
        T* p = (T*)_aligned_malloc((size_t)n * sizeof(T), 64);
#else
        T* p = (T*)aligned_alloc(64, ((size_t)n * sizeof(T) + 63) & ~(size_t)63);
#endif
        return p;
    }
    template <class T> static void release(T* p)
    {
#ifdef _WIN32
        _aligned_free(p);
#else
        free(p);
#endif
    }
    bool make(uint32_t n)
    {
        rows = n; used = 0; hashMask = n * 4 - 1;
        node = room<uint32_t>(n); frame = room<uint32_t>(n); hung = room<uint8_t>(n); known = room<uint8_t>(n); hash = room<int32_t>(n * 4);
        in = room<Raw>(n); joint = room<RawMat>(n); out = room<RawMat>(n); local = room<Mat4>(n); world = room<Mat4>(n);
        if (!(node && frame && hung && known && hash && in && joint && out && local && world)) return false;
        memset(hash, 0xFF, (size_t)n * 4 * sizeof *hash);
        return true;
    }
    void drop()
    {
        release(node); release(frame); release(hung); release(known); release(hash); release(in); release(joint); release(out); release(local); release(world);
    }
    uint32_t slotOf(uint32_t at) const
    {
        uint32_t h = ((at >> 4) * 2654435761u >> 8) & hashMask;
        while (hash[h] >= 0 && node[hash[h]] != at) h = (h + 1) & hashMask;
        return h;
    }
    int32_t find(uint32_t at) const { return hash[slotOf(at)]; }
    /* the row of a node, a new one for a new node; -1: no memory */
    int32_t rowOf(uint32_t at)
    {
        uint32_t h = slotOf(at);
        if (hash[h] >= 0) return hash[h];
        if (used == rows) { if (!renew()) return -1; h = slotOf(at); }
        const uint32_t r = used++;
        hash[h] = (int32_t)r;
        node[r] = at; frame[r] = now; hung[r] = 0; known[r] = 0;
        return (int32_t)r;
    }
    /* full: the rows nobody used for a while go; twice the size when that is not enough */
    bool renew()
    {
        uint32_t live = 0;
        for (uint32_t r = 0; r < used; r++) live += now - frame[r] <= kOld;
        Store b;
        b.now = now;
        if (!b.make(live > rows / 2 ? rows * 2 : rows)) { b.drop(); return false; }
        for (uint32_t r = 0; r < used; r++) {
            if (now - frame[r] > kOld) continue;
            const uint32_t t = b.used++;
            b.node[t] = node[r]; b.frame[t] = frame[r]; b.hung[t] = hung[r]; b.known[t] = known[r];
            b.in[t] = in[r]; b.joint[t] = joint[r]; b.out[t] = out[r]; b.local[t] = local[r]; b.world[t] = world[r];
            b.hash[b.slotOf(b.node[t])] = (int32_t)t;
        }
        drop();
        *this = b;
        return true;
    }

    /* The node's inputs as they are now, its parent's joint matrix (0 = it hangs on nothing) -> did it move?
     * After kFollowed / kMoved world[r] and out[r] are new. */
    Outcome update(uint32_t r, const Raw& inputs, const RawMat* parent)
    {
        frame[r] = now;
        const bool hangs = parent != 0, ownSame = known[r] && same(inputs, in[r]);
        if (ownSame && hung[r] == (uint8_t)hangs && (!hangs || same(*parent, joint[r]))) return kStill;
        const Mat4 l = ownSame ? local[r] : localOf(inputs), w = hangs ? compose(host(*parent), l) : l;
        if (__builtin_expect(!finite(w), 0) && known[r] && finite(world[r])) return kRefused;     /* (the inputs are not kept: looked at again) */
        if (!ownSame) { in[r] = inputs; local[r] = l; }
        hung[r] = hangs;
        if (hangs) joint[r] = *parent;
        world[r] = w; out[r] = raw(w); known[r] = 1;
        return ownSame ? kFollowed : kMoved;
    }
};

/* ---- which items of a tick list are done when ----
 * passive[k]: its whole tick is its transform. due[k] (raised for what hangs on something due).
 * when[k]: kNow before the ticks, kAfter after them, kInTurn = between two that tick: in the tick loop, kActive = ticks,
 * kNot = not due. scratch: n bytes. */
enum When : uint8_t { kNot, kActive, kNow, kAfter, kInTurn };
inline void plan(int32_t n, const int32_t* parents, const uint8_t* passive, uint8_t* due, uint8_t* when, uint8_t* scratch)
{
    uint8_t* below = scratch;                                             /* something that ticks hangs under it */
    for (int32_t k = 0; k < n; k++) {
        const int32_t p = parents[k];
        if (p >= 0 && p < k && due[p]) due[k] = 1;
        below[k] = 0;
    }
    for (int32_t k = n; k-- > 0;) {
        const int32_t p = parents[k];
        if (p >= 0 && p < k && (below[k] || (due[k] && !passive[k]))) below[p] = 1;
    }
    for (int32_t k = 0; k < n; k++) {
        if (!due[k]) { when[k] = kNot; continue; }
        if (!passive[k]) { when[k] = kActive; continue; }
        const int32_t p = parents[k];
        const bool under = p >= 0 && (p >= k || when[p] == kActive || when[p] == kAfter || when[p] == kInTurn);
        when[k] = !under ? kNow : below[k] ? kInTurn : kAfter;
    }
}

}   /* namespace xf */
}   /* namespace game */
