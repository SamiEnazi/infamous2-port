/* The straight way between two places: which parts of it are free (track C1b; space_queries.h says what is here).
 *
 *   0x690CF4  the floor plan of a region (pieces, each a 2D line tree whose leaves are ground or not) gives the parts of the way that are on
 *             ground; the things that stand about, found by the cells of 1000 units the way passes, are cut out of them. With a piece to start
 *             in, the way is followed from piece to piece over the lines they share. The PS3 takes 4 KB of scratch, copies of every thing
 *             and three passes of the frame allocator for it; here it is all on the stack, a thing met in several cells is cut once, and a way
 *             without any ground asks no thing.
 *   0x278800  what characters ask before they shoot, call out or take a place. An answer is the asker's until he or the other has moved, his
 *             ground changed, or the world clock has him do his next update (a character of the every-frame tier: the same frame only).
 *
 * The part's ends (which line, which thing, which piece) are the game's: who asks reads them. */
#include <stdio.h>

#include "space_queries.h"
#include "space_world.h"
#include "trail.h"

namespace game {
namespace space {

using namespace ground;

namespace {

const Addr kTicks = 0x00A2C504;
enum : Addr { kUsualLeaves = 0x00941B70, kAlsoUsual1 = 0x009427E0, kAlsoUsual2 = 0x00942808, kHandsOn = 0x00941B58 };
const uint32_t kNoWhat = 0xFFFFFFFFu;
const End kWayStart = {0.0f, kNoWhat, 0, 0}, kWayEnd = {1.0f, kNoWhat, 0, 0};
const float kNear = 1.0f;                                    /* a unit to either side of a line is on it; parts this close are one */

PC_INLINE int32_t kindOf(const End& e) { return (int32_t)e.what >> 16; }
PC_INLINE bool usualLeaves(uint32_t methods) { return methods == kUsualLeaves || methods == kAlsoUsual1 || methods == kAlsoUsual2; }

struct Ray { float x, y, dx, dy; };

/* ---- lists of parts ---- */
void sortParts(Stretch* a, int n)                            /* by where they begin (short lists, nearly in order) */
{
    for (int i = 1; i < n; i++) {
        const Stretch s = a[i];
        int k = i;
        for (; k > 0 && a[k - 1].from.t > s.from.t; k--) a[k] = a[k - 1];
        a[k] = s;
    }
}
int joinParts(Stretch* a, int n, float length)               /* 0x4D8DDC: those that touch (a unit apart at most) become one */
{
    if (n <= 0) return 0;
    const float gap = length > 0.0f ? kNear / length : 0.0f;
    int last = 0;
    for (int k = 1; k < n; k++) {
        if (a[k].from.t > a[last].to.t + gap) a[++last] = a[k];
        else if (a[k].to.t > a[last].to.t) a[last].to = a[k].to;
    }
    return last + 1;
}
int between(const Stretch* a, int n, Stretch* out, int most) /* 0x4D8BAC: what of the way is in none of them */
{
    int k = 0;
    if (most <= 0) return 0;
    if (n <= 0) { out[0] = Stretch{kWayStart, kWayEnd}; return 1; }
    if (a[0].from.t > 0.0f) out[k++] = Stretch{kWayStart, a[0].from};
    for (int i = 0; i + 1 < n; i++) { if (k >= most) return k; out[k++] = Stretch{a[i].to, a[i + 1].from}; }
    if (a[n - 1].to.t < 1.0f && k < most) out[k++] = Stretch{a[n - 1].to, kWayEnd};
    return k;
}

/* ---- the floor plan ---- */
struct Region { Addr record, pieces; int32_t count; };
bool regionOf(Addr grid, int32_t region, int32_t kind, Region* r)      /* 0x2837B8: each region has two, by the layers they are for */
{
    if (region < 0 || (int32_t)load32(grid) <= region) return false;
    const Addr first = load32(load32(grid + 4) + 4u * (uint32_t)region);
    if (!first) return false;
    const uint32_t bit = layerBit(kind);
    for (Addr record = first; record <= first + 0x20; record += 0x20) {
        if (!((uint32_t)(int32_t)(int8_t)load8(record + 0x10) & bit)) continue;
        *r = Region{record, load32(record + 0x18), (int32_t)load8(record + 0x11)};
        return true;
    }
    return false;
}

bool isGround(ppu_context* c, const Leaves& leaves, int32_t leaf)
{
    if (leaves.kind < 2) { const int32_t k = leaf & 0x7FFF; return k >= leaves.from && k < leaves.to; }
    StackFrame f(c, 0);
    c->gpr[3] = leaves.at; c->gpr[4] = (uint64_t)(int64_t)leaf;
    call(c, method(leaves.at, 0), 0x006EDAD0);
    return (c->gpr[3] & 0xFF) != 0;
}
bool joins(ppu_context* c, const Leaves& leaves, Stretch* last, int32_t leaf)      /* does a leaf that begins where the last part ends go on with it? */
{
    if (leaves.kind < 2) return true;
    StackFrame f(c, 0x20);
    uint32_t w[8];
    memcpy(w, last, 32);
    storeWords(f.room(), w, 8);
    c->gpr[3] = leaves.at; c->gpr[4] = f.room(); c->gpr[5] = (uint64_t)(int64_t)leaf;
    call(c, method(leaves.at, 8), 0x006EDDE8);
    return (c->gpr[3] & 0xFF) != 0;
}

/* 0x6ED854: the parts of the way from t0 on ground leaves of one piece's tree, behind the n there are (at most `most` in all). near: this
 * close to a line is on it. (Rounded as the PS3 does: the walk below looks at a line again from where it crossed it) */
int onGround(ppu_context* c, const Ray& ray, float t0, float near, Addr tree, int32_t region, int32_t piece, const Leaves& leaves, Stretch* list, int n, int most, float length)
{
    struct Part { float lo, hi; Addr from, to, node; int32_t next; };
    enum { kParts = 32 };
    Part parts[kParts];
    int waiting = 0;
    bool twice = false;                                      /* the way ran along a line: both its sides were looked at */
    Addr node = tree, from = 0, to = 0;
    int32_t next = 0;
    float lo = t0, hi = 1.0f;
    Vec x = _mm_setr_ps(fusedMulAdd(ray.dx, lo, ray.x), fusedMulAdd(ray.dx, hi, ray.x), 0.0f, 0.0f), y = _mm_setr_ps(fusedMulAdd(ray.dy, lo, ray.y), fusedMulAdd(ray.dy, hi, ray.y), 0.0f, 0.0f);
    const uint32_t where = (uint32_t)region << 16 | ((uint32_t)piece & 0xFFFFu);
    const Vec above1 = splat(near), below1 = splat(-near);
    uint32_t steps = 0;
    for (; steps < 65536; steps++) {                         /* (a tree is a few hundred lines) */
        if (next >= 0) {
            node += (uint32_t)next << 4;
            const Vec line = loadVec(node);                  /* nx, ny, d, the two children */
            const uint32_t sides = (uint32_t)_mm_extract_epi32(_mm_castps_si128(line), 3);
            const int32_t below = (int16_t)(sides >> 16), above = (int16_t)sides;
            const Vec d = sub(add(mul(lane<0>(line), x), mul(lane<1>(line), y)), lane<2>(line));
            const int notAbove = _mm_movemask_ps(_mm_cmplt_ps(d, above1)) & 3, notBelow = _mm_movemask_ps(_mm_cmpgt_ps(d, below1)) & 3;
            const float d0 = first(d), d1 = first(lane<1>(d));
            if ((notAbove == 3) == (notBelow == 3) && (notAbove == 3 || d0 == d1)) {      /* along the line (near 0: on it, to the letter) */
                if (waiting < kParts) parts[waiting++] = Part{lo, hi, from, to, node, below};
                twice = true;
                next = above;
            } else if (notAbove == 3) next = below;
            else if (notBelow == 3) next = above;
            else {                                           /* over it: the near part now, the far one waits */
                const bool up = d0 < 0.0f;                   /* from below to above */
                if (waiting == kParts) { next = up ? below : above; continue; }
                const float at = d0 * (1.0f / (d0 - d1)), t = at > 0.0f ? at < 1.0f ? at : 1.0f : 0.0f, mid = fusedMulAdd(hi - lo, t, lo);
                parts[waiting++] = Part{mid, hi, node, to, node, up ? above : below};
                hi = mid; to = node;
                x = _mm_setr_ps(first(x), fusedMulAdd(first(lane<1>(x)) - first(x), t, first(x)), 0.0f, 0.0f);
                y = _mm_setr_ps(first(y), fusedMulAdd(first(lane<1>(y)) - first(y), t, first(y)), 0.0f, 0.0f);
                next = up ? below : above;
            }
            continue;
        }
        if (next != -1 && isGround(c, leaves, next)) {
            const End end = {hi, (to ? 0u : 0xFFFF0000u) | ((uint32_t)next & 0xFFFFu), to, to ? where : 0};
            if (n > 0 && lo <= list[n - 1].to.t && joins(c, leaves, &list[n - 1], next)) list[n - 1].to = end;
            else {
                if (n >= most) break;
                list[n++] = Stretch{End{lo, (from ? 0u : 0xFFFF0000u) | ((uint32_t)next & 0xFFFFu), from, from ? where : 0}, end};
            }
        }
        if (!waiting) break;
        const Part& p = parts[--waiting];
        lo = p.lo; hi = p.hi; from = p.from; to = p.to; node = p.node; next = p.next;
        x = _mm_setr_ps(fusedMulAdd(ray.dx, lo, ray.x), fusedMulAdd(ray.dx, hi, ray.x), 0.0f, 0.0f);
        y = _mm_setr_ps(fusedMulAdd(ray.dy, lo, ray.y), fusedMulAdd(ray.dy, hi, ray.y), 0.0f, 0.0f);
    }
    g_n.nodes += steps;
    if (twice && n > 1) { sortParts(list, n); n = joinParts(list, n, length); }
    return n;
}

/* the piece on the other side of a line of a piece (-1 none): a table beside the tree, by the line's number */
PC_INLINE int32_t beyond(Addr piece, Addr line)
{
    const Addr table = load32(piece + 4);
    return table ? (int32_t)load32(table + (uint32_t)((int32_t)(line - load32(piece)) >> 4) * 4u) : -1;
}

struct Seen { float t; int32_t piece; };                     /* where a part found on the walk ended, and the piece it was found in */

/* the walk from piece to piece (0x691398). It keeps the list the way the game does: up to 15 parts are gathered in a second list that every
 * look goes on with, whatever was changed in the first */
int walk(ppu_context* c, const Ray& ray, const Region& r, int32_t region, int32_t start, const Leaves& leaves, Stretch* list, int most, float length, Seen* seen, int* seens)
{
    Stretch second[16 + 1];
    memset((void*)second, 0, sizeof second);
    auto look = [&](int32_t piece, float t0, int n, float near) {
        const Addr tree = load32(r.pieces + 16u * (uint32_t)piece);
        if (most > 15) return onGround(c, ray, t0, near, tree, region, piece, leaves, list, n, most, length);
        int k = onGround(c, ray, t0, near, tree, region, piece, leaves, second, n, 16, length);
        if (k > most) k = most;
        if (k > 0) memcpy((void*)list, second, (size_t)k * sizeof(Stretch));
        return k;
    };
    int n = 0;
    int32_t piece = start;
    float t0 = 0.0f;
    Addr over = 0;                                           /* the line the way came in by */
    bool begin = true;
    for (int bound = 0; bound < 4096 && piece >= 0 && piece < r.count; bound++) {
        const Addr at = r.pieces + 16u * (uint32_t)piece;
        int got = look(piece, t0, n, kNear);
        if (over && n > 0 && kindOf(list[n - 1].to) == 0 && list[n - 1].to.thing == over) {
            /* the last part ended on that line: is it still so when it is looked at from its beginning? */
            const End began = list[n - 1].from;
            const int32_t before = (int16_t)list[n - 1].to.where;
            if (before < 0 || before >= r.count) break;
            const int again = look(before, began.t, n - 1, 0.0f);         /* (to the letter this time) */
            if (n > again) { n = again; break; }
            const End end = list[n - 1].to;
            if (kindOf(end) != 0) break;
            if (beyond(r.pieces + 16u * (uint32_t)before, end.thing) == -1) { list[n - 1].from = began; break; }
            const int more = look(piece, t0, n, 0.0f);
            if (list[n - 1].to.thing == over) {
                if (more == n || kindOf(list[n].from) != 0 || beyond(at, list[n].from.thing) != before) break;
                list[n - 1].to = list[n].to;                 /* on both sides of the line: one part */
                for (int k = n + 1; k < more; k++) list[k - 1] = list[k];
                got = more - 1;
            }
        }
        int32_t next = -1;
        if (begin && !(got && kindOf(list[0].from) != 0)) {  /* he isn't in this piece but on its edge (1 unit): begin in the neighbour */
            const Addr edges = load32(at + 8);
            const int32_t count = (int32_t)load32(at + 0xC);
            float best = kNear;
            for (int32_t k = 0; k < count; k++) {
                const Addr e = edges + 32u * (uint32_t)k;
                const float ax = loadFloat(e), ay = loadFloat(e + 4), dx = loadFloat(e + 8) - ax, dy = loadFloat(e + 12) - ay, l2 = dx * dx + dy * dy;
                float t = l2 >= 9.99999975e-05f ? ((ray.x - ax) * dx + (ray.y - ay) * dy) / l2 : 0.0f;
                t = t > 0.0f ? t < 1.0f ? t : 1.0f : 0.0f;
                const float ex = ray.x - (ax + dx * t), ey = ray.y - (ay + dy * t), d2 = ex * ex + ey * ey, d = d2 > 1.17549435e-38f ? __builtin_sqrtf(d2) : 0.0f;
                if (d < best) { best = d; next = (int32_t)load32(e + 0x10); }
            }
            if (next != -1) got = 0;
        }
        if (next == -1 && load32(at + 4)) {
            for (int k = n; k < got; k++) {
                if (kindOf(list[k].to) != 0) continue;
                const int32_t to = beyond(at, list[k].to.thing);
                if (to == -1) continue;
                if (leaves.kind == 1) continue;
                if (leaves.kind == 2) {
                    StackFrame f(c, 0);
                    c->gpr[3] = leaves.at; c->gpr[4] = (uint64_t)(int64_t)to;
                    call(c, method(leaves.at, 4), 0x00691800);
                    if (!(c->gpr[3] & 0xFF)) continue;
                }
                t0 = list[k].to.t; over = list[k].to.thing; next = to; got = k + 1;
                break;
            }
        }
        for (int k = n; k < got && *seens < 2 * kMostStretches; k++) seen[(*seens)++] = Seen{list[k].to.t, piece};
        n = got;
        if (next == -1) break;
        piece = next;
        begin = false;
    }
    return n;
}

/* ---- the things ---- */
/* 0x4ED1D4: does the way pass over the box, in x and y? */
bool overBox(Addr thing, const Ray& ray, Vec from, Vec to)
{
    const Vec lo = loadVec(thing), hi = loadVec(thing + 0x10);
    if ((_mm_movemask_ps(_mm_and_ps(_mm_cmpgt_ps(hi, _mm_min_ps(from, to)), _mm_cmpgt_ps(_mm_max_ps(from, to), lo))) & 3) != 3) return false;
    float t0 = 0.0f, t1 = 1.0f;
    const float d[2] = {ray.dx, ray.dy}, at[2] = {ray.x, ray.y}, l[2] = {first(lo), first(lane<1>(lo))}, h[2] = {first(hi), first(lane<1>(hi))};
    for (int k = 0; k < 2; k++) {
        if (!(__builtin_fabsf(d[k]) > 9.99999975e-05f)) continue;
        const float one = 1.0f / d[k], a = (l[k] - at[k]) * one, b = (h[k] - at[k]) * one, in = a < b ? a : b, out = a < b ? b : a;
        t0 = in > t0 ? in : t0;
        t1 = out < t1 ? out : t1;
    }
    return t1 > t0;
}
/* 0x285374: the part of the way inside the thing, made wider by the body's margin and as high as the body */
bool cutBy(Addr thing, const Ray& ray, Vec from, Vec to, const Reach& body, Stretch* s)
{
    int32_t n = (int32_t)load32(thing + kThingCorners);
    if (n > 32) n = 32;                                      /* (the game's; its things have 4 to 12) */
    const Addr corners = load32(thing + kThingCornersAt);
    const float wider = marginOf(body.kind) - 30.0f;
    const float ex = first(to), ey = first(lane<1>(to));
    float in = 0.0f, out = 1.0f, inAlong = 0.0f, outAlong = 0.0f;
    float side0[32], side1[32];                              /* how far outside each edge the way begins, and what it gains until its end */
    int32_t inEdge = 0, outEdge = 0, sides = 0;
    if (n > 0) {
        float ax = loadFloat(corners + 8u * (uint32_t)(n - 1)), ay = loadFloat(corners + 8u * (uint32_t)(n - 1) + 4);
        int32_t edge = n - 1;                                /* an edge is known by the corner it begins at */
        for (int32_t k = 0; k < n; k++) {
            const float cx = loadFloat(corners + 8u * (uint32_t)k), cy = loadFloat(corners + 8u * (uint32_t)k + 4);
            const float dx = cx - ax, dy = cy - ay, l2 = dx * dx + dy * dy;
            if (l2 > 1.17549435e-38f) {                      /* (two corners in one place: no edge) */
                const float length = __builtin_sqrtf(l2), nx = dy / length, ny = -dx / length, side = ax * nx + ay * ny + wider;
                const float d0 = ray.x * nx + ray.y * ny - side, d1 = ex * nx + ey * ny - side;
                if (d0 > -kNear && d1 > -kNear) return false;
                side0[sides] = d0; side1[sides++] = d1 - d0;
                if (!(d0 < kNear && d1 < kNear)) {
                    const float t = d0 / (d0 - d1);
                    const float along = ((ray.x + ray.dx * t - ax) * dx + (ray.y + ray.dy * t - ay) * dy) / l2;
                    if (d0 < 0.0f) { if (out > t) { out = t; outAlong = along; outEdge = edge; } }
                    else if (t > in) { in = t; inAlong = along; inEdge = edge; }
                }
            }
            ax = cx; ay = cy; edge = k;
        }
        if (in >= out) return false;
        /* no deeper in it than a unit on one of its sides: it only touches him */
        for (int k = 0; k < sides; k++) if (side0[k] + side1[k] * in > -kNear && side0[k] + side1[k] * out > -kNear) return false;
    }
    /* over it or under it all the way? */
    const float z = first(lane<2>(from)), dz = first(lane<2>(to)) - z, zIn = z + dz * in, zOut = z + dz * out;
    const float top = loadFloat(thing + 0x18) - body.down, bottom = loadFloat(thing + 8) - body.up;
    if (zIn - top > -kNear && zOut - top > -kNear) return false;
    if (bottom - zIn > -kNear && bottom - zOut > -kNear) return false;
    float edgeIn = (float)inEdge + inAlong, edgeOut = (float)outEdge + outAlong;
    if (!__builtin_isfinite(edgeIn)) edgeIn = 0.0f;
    if (!__builtin_isfinite(edgeOut)) edgeOut = 0.0f;
    s->from = End{in, 0x0001FFFFu, thing, 0};
    s->to = End{out, 0x0001FFFFu, thing, 0};
    memcpy(&s->from.where, &edgeIn, 4);
    memcpy(&s->to.where, &edgeOut, 4);
    return true;
}

/* 0x283BBC: the cells the way passes, each(x, y); at most 256 of them */
template <class F> void cellsOnTheWay(Vec from, Vec to, const Ray& ray, F&& each)
{
    int32_t x = cellOf(first(from)), y = cellOf(first(lane<1>(from)));
    const int32_t x1 = cellOf(first(to)), y1 = cellOf(first(lane<1>(to)));
    const int32_t sx = x < x1 ? 1 : -1, sy = y < y1 ? 1 : -1;
    float tx = 0.0f, ty = 0.0f, stepX = 0.0f, stepY = 0.0f;
    if (x != x1 && y != y1) {                                /* (two cells apart in both: neither is 0) */
        const float ix = 1.0f / ray.dx, iy = 1.0f / ray.dy;
        tx = ((float)(sx > 0 ? x + 1 : x) * 1000.0f - ray.x) * ix;
        ty = ((float)(sy > 0 ? y + 1 : y) * 1000.0f - ray.y) * iy;
        stepX = __builtin_fabsf(1000.0f * ix);
        stepY = __builtin_fabsf(1000.0f * iy);
    }
    each(x, y);
    for (int k = 1; k < 256 && (x != x1 || y != y1); k++) {
        if (y == y1 || (x != x1 && ty > tx)) { x += sx; tx += stepX; }
        else { y += sy; ty += stepY; }
        each(x, y);
    }
}

int cutOut(ppu_context* c, Addr grid, const Ray& ray, Vec from, Vec to, const Filter& filter, const Reach& reach, int32_t kind, Stretch* cut, int most)
{
    enum { kSeen = 128 };
    Addr met[kSeen];
    uint32_t mets = 0;
    int n = 0;
    cellsOnTheWay(from, to, ray, [&](int32_t x, int32_t y) {
        thingsOf(grid, x, y, kind, [&](Addr thing) {
            for (uint32_t k = 0; k < mets; k++) if (met[k] == thing) return true;
            if (mets < kSeen) met[mets++] = thing;           /* (one more often than that: cut twice, the same) */
            g_n.things++;
            if (load32(thing + kThingUsed) == 0xFFFFFFFFu || !overBox(thing, ray, from, to) || !filter.counts(c, thing)) return true;
            if (n < most && cutBy(thing, ray, from, to, reach, &cut[n])) { n++; g_n.clipped++; }
            return true;
        });
    });
    return n;
}

/* ---- the answers that stand ---- */
enum { kKeptParts = 4, kWays = 4, kSets = 64 };
struct Sight {
    Addr asker;
    SpaceStamp stamp;
    uint32_t changes;
    int32_t region, limit, n;
    uint32_t question[7];
    float from[3], to[3];
    Stretch part[kKeptParts];
};
Sight s_sights[kSets][kWays];
uint8_t s_nextWay[kSets];

PC_INLINE float apart2(const float a[3], Vec b)
{
    const Vec d = sub(_mm_setr_ps(a[0], a[1], a[2], 0.0f), w0(b));
    return first(dot3(d, d));
}
const float kStill2 = 25.0f * 25.0f;                         /* he has not moved: within 25 units (a step is 60) */

}   /* namespace */

Leaves::Leaves(Addr object) : at(object), kind(0), told(0), from(0), to(0x7FFFFFFF)
{
    if (!object) return;
    const uint32_t methods = load32(object);
    if (usualLeaves(methods)) told = object;
    else if (methods == kHandsOn && usualLeaves(load32(load32(object + 0xC)))) { kind = 1; told = load32(object + 0xC); }
    else { kind = 2; return; }
    from = (int32_t)load32(told + 4); to = (int32_t)load32(told + 8);
}

int sweep(ppu_context* c, Addr grid, Vec from, Vec to, int32_t region, int32_t start, Leaves& leaves, const Filter& filter, const Reach& reach, int32_t limit, Stretch* out, int32_t* pieces)
{
    g_n.sweeps++;
    if (limit <= 0 || !finite(w0(from)) || !finite(w0(to))) return 0;
    const Ray ray = {first(from), first(lane<1>(from)), first(to) - first(from), first(lane<1>(to)) - first(lane<1>(from))};
    const float l2 = ray.dx * ray.dx + ray.dy * ray.dy, length = l2 > 1.17549435e-38f ? __builtin_sqrtf(l2) : 0.0f;
    if (!__builtin_isfinite(length)) return 0;
    const int32_t kind = (uint32_t)reach.kind <= 3 ? reach.kind : 0;

    Stretch ground[2 * kMostStretches], cut[4 * kMostStretches + 2 * kMostStretches];
    Seen seen[2 * kMostStretches];
    int n = 1, seens = 0;
    Region r;
    if (!regionOf(grid, region, kind, &r)) {                 /* no floor plan: all of it is ground */
        ground[0] = Stretch{kWayStart, kWayEnd};
        seen[seens++] = Seen{1.0f, -1};
    } else {
        const uint32_t range = load32(r.record + 0x14);
        leaves.from = (int32_t)(range >> 16); leaves.to = (int32_t)(range & 0xFFFFu);
        if (leaves.told) { store32(leaves.told + 4, (uint32_t)leaves.from); store32(leaves.told + 8, (uint32_t)leaves.to); }
        else if (leaves.at) {
            StackFrame f(c, 0);
            c->gpr[3] = leaves.at; c->gpr[4] = (uint32_t)leaves.from; c->gpr[5] = (uint32_t)leaves.to;
            call(c, method(leaves.at, 0xC), 0x0069137C);
        }
        n = 0;
        if (start != -1) {
            g_n.walks++;
            n = walk(c, ray, r, region, start, leaves, ground, limit < kMostStretches ? limit : kMostStretches, length, seen, &seens);
        } else {
            bool several = false;
            for (int32_t piece = 0; piece < r.count && n < kMostStretches; piece++) {
                const int k = onGround(c, ray, 0.0f, kNear, load32(r.pieces + 16u * (uint32_t)piece), region, piece, leaves, ground + n, 0, kMostStretches - n, length);
                several |= k && n;
                n += k;
            }
            if (several) { sortParts(ground, n); n = joinParts(ground, n, length); }
            for (int k = 0; k < n; k++) seen[seens++] = Seen{ground[k].to.t, kindOf(ground[k].to) == 0 ? (int32_t)(int16_t)ground[k].to.where : -1};
        }
    }

    int cuts = 0;
    if (n > 0 && kind <= 2 && filter.things(c)) cuts = cutOut(c, grid, ray, from, to, filter, reach, kind, cut, 4 * kMostStretches);
    if (cuts) {                                              /* the way without what is no ground and without the things */
        cuts += between(ground, n, cut + cuts, 2 * kMostStretches);
        sortParts(cut, cuts);
        cuts = joinParts(cut, cuts, length);
        n = between(cut, cuts, out, limit);
    } else {
        if (n > limit) n = limit;
        for (int k = 0; k < n; k++) out[k] = ground[k];
    }
    if (pieces) {
        int at = 0;
        for (int k = 0; k < n; k++) {
            while (at < seens && seen[at].t < out[k].from.t) at++;
            pieces[k] = at < seens ? seen[at].piece : -1;
        }
    }
    return n;
}

int sees(ppu_context* c, Addr world, Vec from, Vec to, int32_t region, Addr filterAt, int32_t limit, Stretch* out)
{
    g_n.sights++;
    const Addr asker = mainThread(c) ? asker_of(filterAt) : 0;
    const uint32_t now = load32(kTicks), changes = ground_changes();
    uint32_t question[7];
    Sight* set = 0;
    if (asker) {
        for (uint32_t k = 0; k < 7; k++) question[k] = k == 2 ? load8(filterAt + 0xC) : load32(filterAt + 4 + 4 * k);
        set = s_sights[(asker >> 4) * 2654435761u >> 26];
        for (int k = 0; k < kWays; k++) {
            const Sight& s = set[k];
            if (s.asker != asker || s.region != region || s.limit != limit || s.changes != changes || memcmp(s.question, question, sizeof question)) continue;
            const float a = apart2(s.from, from), b = apart2(s.to, to);
            const bool again = s.stamp.tick == now && a == 0.0f && b == 0.0f;
            if (!again && !(a <= kStill2 && b <= kStill2 && space_still_holds(asker, s.stamp, now))) continue;
            (again ? g_n.sightsAgain : g_n.sightsKept)++;
            for (int32_t i = 0; i < s.n; i++) out[i] = s.part[i];
            return s.n;
        }
    }
    const Filter filter(filterAt);
    const Reach reach = filter.reach(c);
    Leaves leaves(0);
    const int n = sweep(c, world + 0x10, from, to, region, -1, leaves, filter, reach, limit, out, 0);
    if (set && n <= kKeptParts) {
        const uint32_t at = (uint32_t)(set - s_sights[0]) / kWays;
        int way = s_nextWay[at]++ % kWays;
        for (int k = 0; k < kWays; k++) if (!set[k].asker || (set[k].asker == asker && now - set[k].stamp.tick > 192)) { way = k; break; }   /* an old one of his first */
        Sight& s = set[way];
        s.asker = asker; s.stamp = space_stamp(asker, now); s.changes = changes; s.region = region; s.limit = limit; s.n = n;
        memcpy(s.question, question, sizeof question);
        float v[4];
        _mm_storeu_ps(v, from); memcpy(s.from, v, 12);
        _mm_storeu_ps(v, to); memcpy(s.to, v, 12);
        for (int i = 0; i < n; i++) s.part[i] = out[i];
    }
    return n;
}

}   /* namespace space */
}   /* namespace game */
