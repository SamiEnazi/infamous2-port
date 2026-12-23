/* The world's shared spatial service: who and what is near a place (track C1b; space_world.cpp feeds it from the game).
 *
 * The PS3 answers "who is near me, what is under my feet, what does this ray hit" by looking at everything, once per
 * question: characters x things a frame. Here the things are kept in cells in host memory and a question looks at the
 * cells it touches: characters x neighbours. Two kinds of thing:
 *
 *   BoxGrid     what stands still (ground meshes, collision boxes, places to stand): flat boxes in cells, made when they
 *               stream in and kept. A box that moves later is taken out of the cells and asked every time ("loose")
 *               until enough of them moved to make the cells anew. Answers come in the things' own order, as a walk over
 *               all of them would give them, so "the first / the last best one" stays the same one.
 *   MovingGrid  what moves (characters, vehicles, props, points of interest): spheres in cells of one size, each in the
 *               one cell its centre is in; a thing that moves inside its cell only has its numbers changed. Four things
 *               are tested at a time.
 *
 * Both only leave out what cannot be in reach; the exact test is made on what is left (by the caller for a BoxGrid, here
 * for a MovingGrid). Numbers from the game may be anything: a NaN or infinite place or size never gets into a cell
 * number (it holds nothing, or is asked every time), no division here can be by zero.
 *
 * Memory: the arrays grow by doubling when things are added (streaming) and are never given back; no question allocates.
 * One thread at a time per grid (the game's main thread). No game types: tools/host/space_grid_host.cpp tests it alone. */
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <smmintrin.h>

namespace game {

#define SPACE_INLINE inline __attribute__((always_inline))

/* an array that grows (never shrinks, never moves its content on a question) */
template <class T> struct Grown {
    T* at;
    uint32_t room;
    bool reserve(uint32_t want)
    {
        if (want <= room) return true;
        uint32_t r = room ? room : 64;
        while (r < want) { if (r > 0x7FFFFFFFu / 2) return false; r *= 2; }
        T* p = (T*)realloc(at, (size_t)r * sizeof(T));
        if (!p) return false;
        at = p; room = r;
        return true;
    }
    T& operator[](uint32_t i) { return at[i]; }
    const T& operator[](uint32_t i) const { return at[i]; }
};

SPACE_INLINE bool spaceFinite(float x) { return __builtin_isfinite(x); }

/* ==== what stands still =========================================================================================== */

struct FlatBox { float lo0, hi0, lo1, hi1; };           /* on the two axes of the cells */

class BoxGrid {
public:
    enum : uint32_t { kMaxSide = 256, kMostCells = 64 };         /* a box over more cells than this is asked every time */

    uint32_t size() const { return n_; }
    uint32_t looseCount() const { return looseCount_; }
    bool isLoose(uint32_t j) const { return j < n_ && flag_[j]; }
    /* made anew when this many moved: what the loose ones cost a question grows with them */
    bool worthMakingAnew() const { return movedCount_ > 16 + n_ / 16; }
    void clear() { n_ = 0; looseCount_ = 0; movedCount_ = 0; side0_ = side1_ = 1; if (start_.reserve(2)) start_[0] = start_[1] = 0; }

    /* the things 0..n-1 have these boxes. false = no memory: the grid is empty, ask every thing yourself */
    bool make(const FlatBox* box, uint32_t n)
    {
        clear();
        if (!start_.reserve(2) || !loose_.reserve(n + 1) || !flag_.reserve(n + 1)) return false;
        if (n) memset(flag_.at, 0, n);
        /* the span of the boxes with ends */
        bool any = false;
        float lo0 = 0, hi0 = 0, lo1 = 0, hi1 = 0;
        uint32_t held = 0;
        for (uint32_t j = 0; j < n; j++) {
            const FlatBox& b = box[j];
            if (!holdsAnything(b)) continue;
            held++;
            if (!spaceFinite(b.lo0) || !spaceFinite(b.hi0) || !spaceFinite(b.lo1) || !spaceFinite(b.hi1)) continue;
            if (!any) { lo0 = b.lo0; hi0 = b.hi0; lo1 = b.lo1; hi1 = b.hi1; any = true; continue; }
            if (b.lo0 < lo0) lo0 = b.lo0;
            if (b.hi0 > hi0) hi0 = b.hi0;
            if (b.lo1 < lo1) lo1 = b.lo1;
            if (b.hi1 > hi1) hi1 = b.hi1;
        }
        uint32_t side = 1;
        while (side * side < 4 * held && side < kMaxSide) side++;       /* about four cells a thing */
        setAxis(lo0, hi0, side, &lo0_, &hi0_, &scale0_, &side0_);
        setAxis(lo1, hi1, side, &lo1_, &hi1_, &scale1_, &side1_);
        const uint32_t cells = side0_ * side1_;
        if (!start_.reserve(cells + 2)) { clear(); return false; }
        memset(start_.at, 0, (cells + 2) * sizeof(uint32_t));
        /* count, then place: in the things' order inside each cell */
        uint32_t total = 0;
        for (uint32_t j = 0; j < n; j++) {
            Range r;
            if (!holdsAnything(box[j])) continue;
            if (!rangeOf(box[j], &r)) { flag_[j] = 1; loose_[looseCount_++] = j; continue; }
            for (uint32_t y = r.y0; y <= r.y1; y++) for (uint32_t x = r.x0; x <= r.x1; x++) start_[y * side0_ + x + 2]++;
            total += (r.x1 - r.x0 + 1) * (r.y1 - r.y0 + 1);
        }
        if (!items_.reserve(total + 1)) { clear(); return false; }
        for (uint32_t k = 2; k < cells + 2; k++) start_[k] += start_[k - 1];
        for (uint32_t j = 0; j < n; j++) {
            Range r;
            if (flag_[j] || !holdsAnything(box[j]) || !rangeOf(box[j], &r)) continue;
            for (uint32_t y = r.y0; y <= r.y1; y++) for (uint32_t x = r.x0; x <= r.x1; x++) items_[start_[y * side0_ + x + 1]++] = j;
        }
        n_ = n;
        return true;
    }

    /* thing j's box is another one now: from here on it is asked every time */
    void moved(uint32_t j)
    {
        if (j >= n_ || flag_[j]) return;
        flag_[j] = 1;
        movedCount_++;
        uint32_t k = looseCount_++;                              /* (room for n: a thing gets in once) */
        while (k > 0 && loose_[k - 1] > j) { loose_[k] = loose_[k - 1]; k--; }
        loose_[k] = j;
    }

    /* the things first..end-1 whose box may hold the point (a, b), in rising order: visit(j). A NaN holds nothing. */
    template <class Visit> SPACE_INLINE void at(float a, float b, uint32_t first, uint32_t end, Visit&& visit) const
    {
        if (a != a || b != b || n_ == 0) return;
        const uint32_t cell = cellOf(b, lo1_, hi1_, scale1_, side1_) * side0_ + cellOf(a, lo0_, hi0_, scale0_, side0_);
        merge(start_[cell], start_[cell + 1], first, end, visit);
    }
    template <class Visit> SPACE_INLINE void at(float a, float b, Visit&& visit) const { at(a, b, 0, n_, visit); }

    /* the things whose box may touch the box q (each once, in no order). stamp() of this grid is used: not nested */
    template <class Visit> void touching(const FlatBox& q, Visit&& visit)
    {
        if (n_ == 0 || !holdsAnything(q) || !newStamp()) return;
        const uint32_t x0 = cellOf(q.lo0, lo0_, hi0_, scale0_, side0_), x1 = cellOf(q.hi0, lo0_, hi0_, scale0_, side0_);
        const uint32_t y0 = cellOf(q.lo1, lo1_, hi1_, scale1_, side1_), y1 = cellOf(q.hi1, lo1_, hi1_, scale1_, side1_);
        for (uint32_t y = y0; y <= y1; y++) for (uint32_t x = x0; x <= x1; x++) cellOnce(y * side0_ + x, visit);
        for (uint32_t k = 0; k < looseCount_; k++) visit(loose_[k]);
    }
    /* the things whose box may touch the segment (a0, b0) - (a1, b1), each once, in no order */
    template <class Visit> void along(float a0, float b0, float a1, float b1, Visit&& visit)
    {
        if (n_ == 0 || !spaceFinite(a0) || !spaceFinite(b0) || !spaceFinite(a1) || !spaceFinite(b1) || !newStamp()) return;
        if (a0 > a1) { float t = a0; a0 = a1; a1 = t; t = b0; b0 = b1; b1 = t; }
        const uint32_t x0 = cellOf(a0, lo0_, hi0_, scale0_, side0_), x1 = cellOf(a1, lo0_, hi0_, scale0_, side0_);
        for (uint32_t x = x0; x <= x1; x++) {
            /* the part of the segment in this column (the first and last column reach to its ends) */
            double from = 0.0, to = 1.0;
            const double da = (double)a1 - a0;
            if (da > 0.0 && scale0_ > 0.0f) {
                const double w = 1.0 / (double)scale0_, slack = 1e-4 * w + 1e-6 * (__builtin_fabs((double)a0) + __builtin_fabs((double)a1));
                if (x > x0) from = ((double)lo0_ + x * w - slack - a0) / da;
                if (x < x1) to = ((double)lo0_ + (x + 1) * w + slack - a0) / da;
                if (!(from > 0.0)) from = 0.0;
                if (!(to < 1.0)) to = 1.0;
                if (!(from <= to)) { from = 0.0; to = 1.0; }
            }
            double p = b0 + ((double)b1 - b0) * from, q = b0 + ((double)b1 - b0) * to;
            if (p > q) { const double t = p; p = q; q = t; }
            const double s = 1e-6 * (__builtin_fabs(p) + __builtin_fabs(q)) + 1e-6;
            const uint32_t y0 = cellOf((float)(p - s), lo1_, hi1_, scale1_, side1_), y1 = cellOf((float)(q + s), lo1_, hi1_, scale1_, side1_);
            for (uint32_t y = y0; y <= y1; y++) cellOnce(y * side0_ + x, visit);
        }
        for (uint32_t k = 0; k < looseCount_; k++) visit(loose_[k]);
    }

    static SPACE_INLINE bool holdsAnything(const FlatBox& b) { return b.lo0 <= b.hi0 && b.lo1 <= b.hi1; }   /* (a NaN: no) */

private:
    struct Range { uint32_t x0, x1, y0, y1; };
    Grown<uint32_t> start_, items_, loose_, stamp_;
    Grown<uint8_t> flag_;                                        /* 1 = in loose_ (what the cells say of it is old) */
    uint32_t n_, looseCount_, movedCount_, side0_, side1_, now_;
    float lo0_, hi0_, scale0_, lo1_, hi1_, scale1_;

    /* one rising map of a number to a cell, clamped at both ends: a box that holds a point is in the point's cell */
    static SPACE_INLINE uint32_t cellOf(float v, float lo, float hi, float scale, uint32_t side)
    {
        if (!(v > lo)) return 0;
        if (!(v < hi)) return side - 1;
        const uint32_t k = (uint32_t)(int32_t)((v - lo) * scale);
        return k < side - 1 ? k : side - 1;
    }
    static void setAxis(float lo, float hi, uint32_t side, float* outLo, float* outHi, float* scale, uint32_t* outSide)
    {
        *outLo = lo; *outHi = hi; *scale = 0.0f; *outSide = 1;
        const float span = hi - lo;
        if (side < 2 || !(span > 1e-6f) || !spaceFinite(span)) return;
        *scale = (float)side / span;
        *outSide = side;
    }
    bool rangeOf(const FlatBox& b, Range* r) const
    {
        r->x0 = cellOf(b.lo0, lo0_, hi0_, scale0_, side0_); r->x1 = cellOf(b.hi0, lo0_, hi0_, scale0_, side0_);
        r->y0 = cellOf(b.lo1, lo1_, hi1_, scale1_, side1_); r->y1 = cellOf(b.hi1, lo1_, hi1_, scale1_, side1_);
        return (r->x1 - r->x0 + 1) * (r->y1 - r->y0 + 1) <= kMostCells;
    }
    template <class Visit> SPACE_INLINE void merge(uint32_t i, uint32_t iEnd, uint32_t first, uint32_t end, Visit&& visit) const
    {
        uint32_t w = 0;
        for (;;) {
            while (i < iEnd && flag_[items_[i]]) i++;
            uint32_t j;
            if (i < iEnd && (w == looseCount_ || items_[i] < loose_[w])) j = items_[i++];
            else if (w < looseCount_) j = loose_[w++];
            else return;
            if (j >= end) return;
            if (j >= first) visit(j);
        }
    }
    bool newStamp()
    {
        if (stamp_.room < n_) { if (!stamp_.reserve(n_)) return false; memset(stamp_.at, 0, (size_t)stamp_.room * 4); now_ = 0; }
        if (++now_ == 0) { memset(stamp_.at, 0, (size_t)stamp_.room * 4); now_ = 1; }
        return true;
    }
    template <class Visit> SPACE_INLINE void cellOnce(uint32_t cell, Visit&& visit)
    {
        for (uint32_t i = start_[cell]; i < start_[cell + 1]; i++) {
            const uint32_t j = items_[i];
            if (flag_[j] || stamp_[j] == now_) continue;
            stamp_[j] = now_;
            visit(j);
        }
    }
};

/* ==== what moves ================================================================================================== */

/* the kinds of thing, as bits (a question says which it wants; 0 is no thing) */
enum SpaceKind : uint32_t { kSpaceCharacter = 1, kSpaceVehicle = 2, kSpaceProp = 4, kSpacePoint = 8, kSpaceAll = 0xFFFFFFFFu };

class MovingGrid {
public:
    enum : uint32_t { kNone = 0xFFFFFFFFu };
    struct Near { uint32_t slot; float d2; };

    /* cell: about twice the size of the usual thing or question. Everything goes; things have to be put again */
    bool begin(float cell)
    {
        if (!(cell > 1e-3f) || !spaceFinite(cell)) cell = 1.0f;
        cell_ = cell; inverse_ = 1.0 / cell; half_ = 0.5f * cell; edge_ = half_ * 1.0001;
        count_ = 0; slots_ = 0; freeSlot_ = kNone; blocks_ = 0; freeBlock_ = kNone; started_ = false;
        if (!buckets_) { if (!head_.reserve(kFirstBuckets + 1)) return false; buckets_ = kFirstBuckets; }
        for (uint32_t b = 0; b <= buckets_; b++) head_[b] = kNone;
        if (!ids_) { if (!idSlot_.reserve(kFirstBuckets * 2)) return false; ids_ = kFirstBuckets * 2; }
        for (uint32_t k = 0; k < ids_; k++) idSlot_[k] = kNone;
        started_ = true;
        return true;
    }
    bool started() const { return started_; }
    float cell() const { return cell_; }
    uint32_t count() const { return count_; }
    uint32_t slots() const { return slots_; }                    /* slot numbers are below this (some may be empty) */
    uint64_t changedCell() const { return changes_; }            /* how often a thing was put into another cell */

    uint32_t find(uint32_t id) const
    {
        if (!started_) return kNone;
        for (uint32_t k = hashId(id);; k = (k + 1) & (ids_ - 1)) {
            const uint32_t s = idSlot_[k];
            if (s == kNone) return kNone;
            if (id_[s] == id) return s;
        }
    }
    /* thing id is here now, this big (new or known) -> its slot, kNone = no memory */
    uint32_t put(uint32_t id, uint32_t kinds, float x, float y, float z, float r)
    {
        uint32_t s = find(id);
        if (s == kNone) {
            if (!started_ || !roomForOne()) return kNone;
            s = freeSlot_ != kNone ? freeSlot_ : slots_;
            if (s == slots_) slots_++; else freeSlot_ = where_[s];
            id_[s] = id;
            uint32_t k = hashId(id);
            while (idSlot_[k] != kNone) k = (k + 1) & (ids_ - 1);
            idSlot_[k] = s;
            count_++;
            enter(s, kinds, x, y, z, r);
            return s;
        }
        Block& b = block_[where_[s] >> 2];
        const uint32_t l = where_[s] & 3;
        int32_t cx, cy;
        const uint32_t bucket = bucketOf(x, y, z, r, &cx, &cy);
        if (bucket == bucket_[s] && cx == b.cx[l] && cy == b.cy[l]) {
            b.x[l] = x; b.y[l] = y; b.z[l] = z; b.r[l] = r; b.kinds[l] = kinds ? kinds : (uint32_t)kNoKind;
            return s;
        }
        leave(s);
        enter(s, kinds, x, y, z, r);
        changes_++;
        return s;
    }
    bool drop(uint32_t id)
    {
        const uint32_t s = find(id);
        if (s == kNone) return false;
        leave(s);
        /* out of the id table: the ones after it move up (no tombstones) */
        uint32_t k = hashId(id);
        while (idSlot_[k] != s) k = (k + 1) & (ids_ - 1);
        for (uint32_t q = (k + 1) & (ids_ - 1); idSlot_[q] != kNone; q = (q + 1) & (ids_ - 1)) {
            const uint32_t home = hashId(id_[idSlot_[q]]);
            if (((q - home) & (ids_ - 1)) >= ((q - k) & (ids_ - 1))) { idSlot_[k] = idSlot_[q]; k = q; }
        }
        idSlot_[k] = kNone;
        where_[s] = freeSlot_; bucket_[s] = kNone; freeSlot_ = s;
        count_--;
        return true;
    }
    /* a pass over all things of some owner: mark(), put each one, dropUnseen() drops those not put since */
    void mark() { if (++pass_ == 0) { for (uint32_t s = 0; s < slots_; s++) seen_[s] = 0; pass_ = 1; } }
    void dropUnseen()
    {
        for (uint32_t s = 0; s < slots_; s++) if (bucket_[s] != kNone && seen_[s] != pass_) drop(id_[s]);
    }
    void see(uint32_t slot) { if (slot < slots_) seen_[slot] = pass_; }

    uint32_t idOf(uint32_t s) const { return id_[s]; }
    void placeOf(uint32_t s, float out[4]) const
    {
        const Block& b = block_[where_[s] >> 2];
        const uint32_t l = where_[s] & 3;
        out[0] = b.x[l]; out[1] = b.y[l]; out[2] = b.z[l]; out[3] = b.r[l];
    }

    /* the things of these kinds whose sphere touches the sphere (x y z, radius), in no order: visit(slot, squared distance
     * of the centres). Returns how many were tested. */
    template <class Visit> uint32_t sphere(float x, float y, float z, float radius, uint32_t kinds, Visit&& visit) const
    {
        if (!count_ || !spaceFinite(x) || !spaceFinite(y) || !spaceFinite(z) || !(radius >= 0.0f)) return 0;
        const __m128 px = _mm_set1_ps(x), py = _mm_set1_ps(y), pz = _mm_set1_ps(z), pr = _mm_set1_ps(radius);
        const __m128i want = _mm_set1_epi32((int32_t)kinds);
        const double reach = radius * 1.000001;
        return overCells(x - reach, x + reach, y - reach, y + reach, [&](const Block& b, __m128i inCell) {
            const __m128 dx = _mm_sub_ps(_mm_loadu_ps(b.x), px), dy = _mm_sub_ps(_mm_loadu_ps(b.y), py), dz = _mm_sub_ps(_mm_loadu_ps(b.z), pz);
            const __m128 d2 = _mm_add_ps(_mm_add_ps(_mm_mul_ps(dx, dx), _mm_mul_ps(dy, dy)), _mm_mul_ps(dz, dz));
            const __m128 both = _mm_add_ps(_mm_loadu_ps(b.r), pr);
            const int hit = _mm_movemask_ps(_mm_cmple_ps(d2, _mm_mul_ps(both, both))) & lanesOf(b, want, inCell);
            if (!hit) return;
            float d[4];
            _mm_storeu_ps(d, d2);
            for (int m = hit; m; m &= m - 1) { const int l = __builtin_ctz((unsigned)m); visit(b.slot[l], d[l]); }
        });
    }
    /* the things whose sphere touches the box lo..hi */
    template <class Visit> uint32_t box(const float lo[3], const float hi[3], uint32_t kinds, Visit&& visit) const
    {
        if (!count_ || !(lo[0] <= hi[0]) || !(lo[1] <= hi[1]) || !(lo[2] <= hi[2])) return 0;
        const __m128i want = _mm_set1_epi32((int32_t)kinds);
        const float* const low = lo; const float* const high = hi;
        return overCells(lo[0], hi[0], lo[1], hi[1], [&](const Block& b, __m128i inCell) {
            const float* const c[3] = {b.x, b.y, b.z};
            __m128 d2 = _mm_setzero_ps();
            for (int a = 0; a < 3; a++) {
                const __m128 v = _mm_loadu_ps(c[a]);
                const __m128 out = _mm_max_ps(_mm_max_ps(_mm_sub_ps(_mm_set1_ps(low[a]), v), _mm_sub_ps(v, _mm_set1_ps(high[a]))), _mm_setzero_ps());
                d2 = _mm_add_ps(d2, _mm_mul_ps(out, out));
            }
            const __m128 r = _mm_loadu_ps(b.r);
            const __m128 whole = _mm_and_ps(_mm_cmpord_ps(_mm_loadu_ps(b.x), _mm_loadu_ps(b.y)), _mm_cmpord_ps(_mm_loadu_ps(b.z), r));   /* (max drops a NaN) */
            const int hit = _mm_movemask_ps(_mm_and_ps(whole, _mm_cmple_ps(d2, _mm_mul_ps(r, r)))) & lanesOf(b, want, inCell);
            for (int m = hit; m; m &= m - 1) visit(b.slot[__builtin_ctz((unsigned)m)]);
        });
    }
    /* the nearest `most` things (by their centres) within radius that keep(slot) says yes to, nearest first; two at the
     * same distance: the lower slot first -> how many */
    template <class Keep> uint32_t nearest(float x, float y, float z, float radius, uint32_t kinds, uint32_t most, Near* out, Keep&& keep) const
    {
        uint32_t n = 0;
        if (!most) return 0;
        const float r2 = radius * radius;
        sphere(x, y, z, radius, kinds, [&](uint32_t s, float d2) {
            if (!(d2 <= r2)) return;                             /* its edge only */
            if (n == most && !before(d2, s, out[n - 1])) return;
            if (!keep(s)) return;
            uint32_t k = n < most ? n++ : n - 1;
            while (k > 0 && before(d2, s, out[k - 1])) { out[k] = out[k - 1]; k--; }
            out[k] = Near{s, d2};
        });
        return n;
    }
    /* the things whose sphere the segment from..to touches (thickness added to their size): visit(slot, t 0..1 of the
     * nearest place on it) */
    template <class Visit> uint32_t ray(const float from[3], const float to[3], float thickness, uint32_t kinds, Visit&& visit) const
    {
        for (int a = 0; a < 3; a++) if (!spaceFinite(from[a]) || !spaceFinite(to[a])) return 0;
        if (!count_ || !(thickness >= 0.0f)) return 0;
        const float dx = to[0] - from[0], dy = to[1] - from[1], dz = to[2] - from[2], dd = dx * dx + dy * dy + dz * dz;
        const __m128 perLength = _mm_set1_ps(dd > 1e-12f && spaceFinite(dd) ? 1.0f / dd : 0.0f);      /* a point: t = 0 */
        const __m128i want = _mm_set1_epi32((int32_t)kinds);
        auto test = [&](const Block& b, __m128i inCell) {
            const __m128 ex = _mm_sub_ps(_mm_loadu_ps(b.x), _mm_set1_ps(from[0])), ey = _mm_sub_ps(_mm_loadu_ps(b.y), _mm_set1_ps(from[1]));
            const __m128 ez = _mm_sub_ps(_mm_loadu_ps(b.z), _mm_set1_ps(from[2]));
            __m128 t = _mm_add_ps(_mm_add_ps(_mm_mul_ps(ex, _mm_set1_ps(dx)), _mm_mul_ps(ey, _mm_set1_ps(dy))), _mm_mul_ps(ez, _mm_set1_ps(dz)));
            t = _mm_min_ps(_mm_max_ps(_mm_mul_ps(t, perLength), _mm_setzero_ps()), _mm_set1_ps(1.0f));
            const __m128 gx = _mm_sub_ps(ex, _mm_mul_ps(t, _mm_set1_ps(dx))), gy = _mm_sub_ps(ey, _mm_mul_ps(t, _mm_set1_ps(dy)));
            const __m128 gz = _mm_sub_ps(ez, _mm_mul_ps(t, _mm_set1_ps(dz)));
            const __m128 d2 = _mm_add_ps(_mm_add_ps(_mm_mul_ps(gx, gx), _mm_mul_ps(gy, gy)), _mm_mul_ps(gz, gz));
            const __m128 both = _mm_add_ps(_mm_loadu_ps(b.r), _mm_set1_ps(thickness));
            const int hit = _mm_movemask_ps(_mm_cmple_ps(d2, _mm_mul_ps(both, both))) & lanesOf(b, want, inCell);
            if (!hit) return;
            float at[4];
            _mm_storeu_ps(at, t);
            for (int m = hit; m; m &= m - 1) { const int l = __builtin_ctz((unsigned)m); visit(b.slot[l], at[l]); }
        };
        /* column by column of the longer way (short segments: the cells of their box) */
        const double w = cell_, reach = thickness + 1e-6 * (__builtin_fabs((double)dx) + __builtin_fabs((double)dy) + __builtin_fabs((double)dz) + thickness);
        const bool xLong = __builtin_fabsf(dx) >= __builtin_fabsf(dy);
        const double p0 = xLong ? from[0] : from[1], p1 = xLong ? to[0] : to[1], q0 = xLong ? from[1] : from[0], q1 = xLong ? to[1] : to[0];
        const double lo = p0 < p1 ? p0 : p1, hi = p0 < p1 ? p1 : p0;
        if (hi - lo <= 2.0 * w || !(hi - lo < 4096.0 * w)) {
            const double ql = q0 < q1 ? q0 : q1, qh = q0 < q1 ? q1 : q0;
            return xLong ? overCells(lo - reach, hi + reach, ql - reach, qh + reach, test) : overCells(ql - reach, qh + reach, lo - reach, hi + reach, test);
        }
        uint32_t tested = chain(head_[buckets_], [&](const Block& b) { test(b, _mm_set1_epi32(-1)); });      /* the big ones once */
        const double margin = reach + edge_;
        const int32_t c0 = cellNumber(lo - margin), c1 = cellNumber(hi + margin);
        for (int32_t c = c0; c <= c1; c++) {
            /* where the segment is while its long axis is within margin of this column */
            double s0 = (c * w - margin - p0) / (p1 - p0), s1 = ((c + 1) * w + margin - p0) / (p1 - p0);
            if (s0 > s1) { const double t = s0; s0 = s1; s1 = t; }
            s0 = s0 > 0.0 ? s0 : 0.0; s1 = s1 < 1.0 ? s1 : 1.0;
            if (s0 > s1) { s0 = s0 > 1.0 ? 1.0 : s0; s1 = s0; }
            double a = q0 + (q1 - q0) * s0, b = q0 + (q1 - q0) * s1;
            if (a > b) { const double t = a; a = b; b = t; }
            const int32_t e0 = cellNumber(a - margin), e1 = cellNumber(b + margin);
            for (int32_t e = e0; e <= e1; e++) tested += xLong ? cellAt(c, e, test) : cellAt(e, c, test);
        }
        return tested;
    }

private:
    enum : uint32_t { kFirstBuckets = 256, kNoKind = 0x80000000u };
    struct Block { float x[4], y[4], z[4], r[4]; uint32_t kinds[4], slot[4]; int32_t cx[4], cy[4]; uint32_t next, pad[3]; };   /* kinds 0 = an empty lane */
    Grown<uint32_t> head_;                                       /* buckets_ chains of blocks, and one of the things too big for a cell */
    Grown<Block> block_;
    Grown<uint32_t> idSlot_;                                     /* id -> slot, open addressing, at most half full */
    Grown<uint32_t> id_, where_, bucket_, seen_;                 /* by slot; where_ = block * 4 + lane, or the next free slot */
    uint32_t buckets_, ids_, count_, slots_, freeSlot_, blocks_, freeBlock_, pass_;
    uint64_t changes_;
    double inverse_, edge_;                                      /* edge_: half_ and room for the float tests' rounding */
    float cell_, half_;
    bool started_;

    static SPACE_INLINE bool before(float d2, uint32_t s, const Near& o) { return d2 < o.d2 || (d2 == o.d2 && s < o.slot); }
    static SPACE_INLINE uint32_t mix(uint32_t h) { h ^= h >> 16; h *= 0x85EBCA6Bu; h ^= h >> 13; h *= 0xC2B2AE35u; return h ^ (h >> 16); }
    uint32_t hashId(uint32_t id) const { return mix(id) & (ids_ - 1); }
    uint32_t hashCell(int32_t cx, int32_t cy) const { return mix((uint32_t)cx * 0x9E3779B1u ^ ((uint32_t)cy * 0x85EBCA77u + 0x27D4EB2Fu)) & (buckets_ - 1); }
    /* the cell of a number; far away ones share the last cells (they are kept apart by the exact test) */
    int32_t cellNumber(double v) const
    {
        const double c = __builtin_floor(v * inverse_);
        return c > 1073741823.0 ? 1073741823 : c > -1073741824.0 ? (int32_t)c : -1073741824;
    }
    uint32_t bucketOf(float x, float y, float z, float r, int32_t* cx, int32_t* cy) const
    {
        *cx = *cy = 0;
        if (!spaceFinite(x) || !spaceFinite(y) || !spaceFinite(z) || !(r <= half_)) return buckets_;      /* asked every time */
        *cx = cellNumber(x); *cy = cellNumber(y);
        return hashCell(*cx, *cy);
    }
    static SPACE_INLINE int lanesOf(const Block& b, __m128i want, __m128i inCell)
    {
        const __m128i none = _mm_cmpeq_epi32(_mm_and_si128(_mm_loadu_si128((const __m128i*)(const void*)b.kinds), want), _mm_setzero_si128());
        return _mm_movemask_ps(_mm_castsi128_ps(_mm_andnot_si128(none, inCell)));
    }
    template <class Test> SPACE_INLINE uint32_t chain(uint32_t k, Test&& test) const
    {
        uint32_t lanes = 0;
        for (; k != kNone; k = block_[k].next) { test(block_[k]); lanes += 4; }
        return lanes;
    }
    template <class Test> SPACE_INLINE uint32_t cellAt(int32_t cx, int32_t cy, Test&& test) const
    {
        const __m128i vx = _mm_set1_epi32(cx), vy = _mm_set1_epi32(cy);
        return chain(head_[hashCell(cx, cy)], [&](const Block& b) {      /* a bucket may hold things of other cells: theirs is another turn */
            test(b, _mm_and_si128(_mm_cmpeq_epi32(_mm_loadu_si128((const __m128i*)(const void*)b.cx), vx), _mm_cmpeq_epi32(_mm_loadu_si128((const __m128i*)(const void*)b.cy), vy)));
        });
    }
    /* every block that can have a thing touching x0..x1, y0..y1: test(block, the lanes that count now) -> lanes tested */
    template <class Test> uint32_t overCells(double x0, double x1, double y0, double y1, Test&& test) const
    {
        const int32_t cx0 = cellNumber(x0 - edge_), cx1 = cellNumber(x1 + edge_), cy0 = cellNumber(y0 - edge_), cy1 = cellNumber(y1 + edge_);
        uint32_t lanes = 0;
        if (((double)cx1 - cx0 + 1) * ((double)cy1 - cy0 + 1) > (double)blocks_ + 8) {       /* more cells than things: all of them */
            for (uint32_t b = 0; b < blocks_; b++) { test(block_[b], _mm_set1_epi32(-1)); lanes += 4; }
            return lanes;
        }
        lanes += chain(head_[buckets_], [&](const Block& b) { test(b, _mm_set1_epi32(-1)); });
        for (int32_t cy = cy0; cy <= cy1; cy++) for (int32_t cx = cx0; cx <= cx1; cx++) lanes += cellAt(cx, cy, test);
        return lanes;
    }

    bool roomForOne()
    {
        if (!id_.reserve(slots_ + 1) || !where_.reserve(slots_ + 1) || !bucket_.reserve(slots_ + 1) || !seen_.reserve(slots_ + 1) ||
            !block_.reserve(slots_ + 2)) return false;           /* (every block holds a thing or is free to use again: never more than things) */
        if (freeSlot_ == kNone) { seen_[slots_] = 0; bucket_[slots_] = kNone; }
        if (count_ * 2 + 2 > ids_) {                             /* the id table twice as big */
            if (!idSlot_.reserve(ids_ * 2)) return false;
            ids_ *= 2;
            for (uint32_t k = 0; k < ids_; k++) idSlot_[k] = kNone;
            for (uint32_t s = 0; s < slots_; s++) {
                if (bucket_[s] == kNone) continue;
                uint32_t k = hashId(id_[s]);
                while (idSlot_[k] != kNone) k = (k + 1) & (ids_ - 1);
                idSlot_[k] = s;
            }
        }
        if (count_ > buckets_ && !moreBuckets()) return false;
        return true;
    }
    bool moreBuckets()
    {
        if (!head_.reserve(buckets_ * 4 + 1) || !again_.reserve(slots_ + 1)) return false;
        for (uint32_t s = 0; s < slots_; s++) if (bucket_[s] != kNone) { placeOf(s, again_[s].f); again_[s].kinds = block_[where_[s] >> 2].kinds[where_[s] & 3]; }
        buckets_ *= 4;
        for (uint32_t b = 0; b <= buckets_; b++) head_[b] = kNone;
        blocks_ = 0; freeBlock_ = kNone;
        for (uint32_t s = 0; s < slots_; s++) if (bucket_[s] != kNone) { const Again& a = again_[s]; enter(s, a.kinds, a.f[0], a.f[1], a.f[2], a.f[3]); }
        return true;
    }
    struct Again { float f[4]; uint32_t kinds; };
    Grown<Again> again_;

    void enter(uint32_t s, uint32_t kinds, float x, float y, float z, float r)       /* (roomForOne: a block is there) */
    {
        int32_t cx, cy;
        const uint32_t bucket = bucketOf(x, y, z, r, &cx, &cy);
        uint32_t k = head_[bucket];
        int l = 4;
        if (k != kNone) for (l = 0; l < 4 && block_[k].kinds[l]; l++) {}
        if (l == 4) {                                            /* the first block of a chain is the one with room */
            uint32_t fresh = freeBlock_;
            if (fresh != kNone) freeBlock_ = block_[fresh].next; else fresh = blocks_++;
            memset((void*)&block_[fresh], 0, sizeof(Block));
            block_[fresh].next = k;
            head_[bucket] = k = fresh;
            l = 0;
        }
        Block& b = block_[k];
        b.x[l] = x; b.y[l] = y; b.z[l] = z; b.r[l] = r; b.kinds[l] = kinds ? kinds : (uint32_t)kNoKind; b.slot[l] = s; b.cx[l] = cx; b.cy[l] = cy;
        where_[s] = k * 4 + (uint32_t)l;
        bucket_[s] = bucket;
    }
    void leave(uint32_t s)
    {
        const uint32_t k = where_[s] >> 2, l = where_[s] & 3, bucket = bucket_[s], h = head_[bucket];
        Block& top = block_[h];
        uint32_t last = 3;
        while (last > 0 && !top.kinds[last]) last--;
        if (h != k || last != l) {                               /* the last one of the first block takes its place */
            Block& b = block_[k];
            b.x[l] = top.x[last]; b.y[l] = top.y[last]; b.z[l] = top.z[last]; b.r[l] = top.r[last];
            b.kinds[l] = top.kinds[last]; b.slot[l] = top.slot[last]; b.cx[l] = top.cx[last]; b.cy[l] = top.cy[last];
            where_[b.slot[l]] = where_[s];
        }
        top.kinds[last] = 0;
        if (last == 0) { head_[bucket] = top.next; top.next = freeBlock_; freeBlock_ = h; }
    }
};

/* ==== a segment against boxes, four at a time ===================================================================== */

struct Boxes4 { __m128 lo[3], hi[3]; };
/* which of the four boxes the segment from + t (to - from), t 0..1 touches: bits 0-3; *enter = the t it goes in at */
SPACE_INLINE int segmentHits4(const Boxes4& b, const float from[3], const float to[3], __m128* enter)
{
    __m128 t0 = _mm_setzero_ps(), t1 = _mm_set1_ps(1.0f), ok = _mm_castsi128_ps(_mm_set1_epi32(-1));
    for (int a = 0; a < 3; a++) {
        const float d = to[a] - from[a];
        const __m128 p = _mm_set1_ps(from[a]);
        if (__builtin_fabsf(d) > 1e-20f && spaceFinite(d)) {
            const __m128 k = _mm_set1_ps(1.0f / d), u = _mm_mul_ps(_mm_sub_ps(b.lo[a], p), k), v = _mm_mul_ps(_mm_sub_ps(b.hi[a], p), k);
            t0 = _mm_max_ps(t0, _mm_min_ps(u, v));
            t1 = _mm_min_ps(t1, _mm_max_ps(u, v));
        } else ok = _mm_and_ps(ok, _mm_and_ps(_mm_cmple_ps(b.lo[a], p), _mm_cmpge_ps(b.hi[a], p)));       /* along the faces: between them or not */
        ok = _mm_and_ps(ok, _mm_cmple_ps(b.lo[a], b.hi[a]));     /* an empty box or a NaN: no */
    }
    *enter = t0;
    return _mm_movemask_ps(_mm_and_ps(ok, _mm_cmple_ps(t0, t1)));
}

}   /* namespace game */
