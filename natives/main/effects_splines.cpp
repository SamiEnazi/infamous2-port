/* Curves, paths and effects of the game's main thread as PC code (effects_splines.cpp; main_thread.cpp lists
 * them with their addresses).
 *
 * 0x4DC700  the point of a path (a polyline in its own space, a matrix to the world) closest to a point, with
 *           the path's parameter there; an optional constraint keeps only the part of every vector along or
 *           across a direction (paths walked on the ground ignore height). Curved paths (type 1) are finished
 *           by the game's own exact search, started from the polyline's answer.
 * 0x2559BC  a position on a path (a segment index + fraction) moved along it by a distance, forward or back,
 *           over the segment's straight lines, or over a curve whose distances the game tabulates (its own table
 *           builders are called; the table is read here). Loops wrap around.
 * 0x289990  an area outlined by points on the hex grid, after its node moved: the boxes of its inner part and of
 *           all its points in the grid's axes, its height range, and the upright plane of every edge.
 * 0x76448   a convex polygon split by a plane, for a tree of planes: whole into the list of its side, or two new
 *           polygons (the game allocates them and copies the vertices) with the two crossing points between.
 *
 * Same output, not the same bytes: the PS3 fuses multiply-adds and refines estimates of 1/x and 1/sqrt(x) once;
 * here divisions and square roots are exact. Every branch, compare (NaN = unordered: false), word written and
 * call into the game (same arguments, the original return address) is the original's. */
#include "effects_splines.h"
#include "math3d.h"
#include "nan_check.h"
#include <stdint.h>
#include <stdio.h>

namespace game {
namespace {

const int kGroup = 12;                           /* PS3_PC_EFFECTS */
const float kFloatMax = 3.40282347e+38f, kFloatMin = 1.17549435e-38f;        /* FLT_MAX, FLT_MIN */

PC_INLINE float argFloat(const ppu_context* c, int f) { return (float)c->fpr[f]; }
PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress); }
struct KeepLink {
    ppu_context* c;
    uint64_t lr;
    explicit KeepLink(ppu_context* ctx) : c(ctx), lr(ctx->lr) {}
    ~KeepLink() { c->lr = lr; }
};
/* fctiwz: toward zero, saturating; NaN -> INT_MIN */
PC_INLINE int32_t toIntTruncated(float x)
{
    if (!(x < 2147483648.0f)) return x != x ? INT32_MIN : INT32_MAX;
    return _mm_cvttss_si32(_mm_set_ss(x));                      /* below -2^31: INT_MIN, as fctiwz */
}
/* a length as the game takes it: 0 at or below the smallest normal number (and for a NaN), NaN for an infinity
 * (its 1/sqrt estimate refined: inf * 0) */
PC_INLINE float lengthOf(Vec v)
{
    const float d2 = first(dot3(v, v));
    return d2 > kFloatMin ? (d2 == __builtin_inff() ? __builtin_nanf("") : __builtin_sqrtf(d2)) : 0.0f;
}
/* a float as a whole vector (vspltw of one loaded word) */
PC_INLINE Vec all(float f) { return _mm_set1_ps(f); }

/* ======================================================================================================== */
/* 0x4DC700: the closest point of a path                                                                    */
/* ======================================================================================================== */
enum : uint32_t { kArcDistance = 0x004DE1B4, kCurveClosest = 0x004DC298 };

/* 0x4DBB9C (a leaf): v limited by a constraint {direction n (its w is ignored), mode at +0x10}:
 * 1 = the part across n, 2 = the part along n, 3 = nothing, any other = v itself */
PC_INLINE Vec constrain(Addr k, Vec v)
{
    const int32_t mode = (int32_t)load32(k + 0x10);
    if (mode == 2 || mode == 1) {
        const Vec n = loadVec(k), along = mul(dot3(v, n), w0(n));
        return mode == 2 ? along : sub(v, along);
    }
    return mode == 3 ? zero() : v;
}

}   /* namespace */

/* r3 = the path {header, matrix}, v2 = the point, r7 = a constraint or 0; out (each may be 0): r8 = the closest
 * point, r9 = the direction of its segment (length 1), r10 = the parameter there, 9th argument (stack +0x74) = the
 * distance along the path there. Header: +0 type (0 polyline, 1 curve), +8 points, +0xC offset of the points
 * (16 bytes each), +0x18 offset of their parameters (floats). */
void spline_closest_point(ppu_context* c)
{
    const Addr path = argInt(c, 3), limit = argInt(c, 7), outPoint = argInt(c, 8), outDir = argInt(c, 9), outParam = argInt(c, 10);
    const Addr outDistance = load32((Addr)c->gpr[1] + 0x74);
    const Vec p = argVec(c, 2);
    const Addr head = load32(path);
    const Mat4 m = loadMat4(load32(path + 4));
    const int32_t count = (int32_t)load32(head + 8), type = (int32_t)load32(head);
    const Addr points = head + load32(head + 0xC);

    if (count == 1) {                                            /* one point: that one, no direction, at 0 */
        if (outPoint) { storeVec(outPoint, transform(m, loadVec(points))); nanVecs(kGroup, "spline_closest_point", "closest point", outPoint, 1); }
        if (outDir) storeVec(outDir, zero());
        if (outParam) store32(outParam, 0);
        if (outDistance) store32(outDistance, 0);
        return;
    }
    const Addr toPoint = type == 0 ? outPoint : 0, toDir = type == 0 ? outDir : 0;   /* a curve writes them later */
    float param = -1.0f;
    if (count > 1) {
        const Addr params = head + load32(head + 0x18);
        Vec prev = transform(m, loadVec(points));
        float best = kFloatMax;
        for (int32_t i = 1; i < count; i++) {
            const Vec cur = transform(m, loadVec(points + 16u * (uint32_t)i)), seg = sub(cur, prev);
            Vec along = seg, toP = sub(p, prev);
            if (limit) { along = constrain(limit, seg); toP = constrain(limit, toP); }
            const Vec len2 = dot3(along, along);
            if (first(len2) > 0.0f) {
                float t = first(mul(reciprocal(len2), dot3(toP, along)));
                t = t >= 1.0f ? 1.0f : t;                        /* fsel: a NaN stays, then becomes 0 */
                t = t >= 0.0f ? t : 0.0f;
                const float u = 1.0f - t;
                const Vec q = mulAdd(prev, all(u), mul(cur, all(t)));
                Vec d = sub(p, q);
                if (limit) d = constrain(limit, d);
                const float dist = lengthOf(d);
                if (dist < best) {
                    param = u * loadFloat(params + 4u * (uint32_t)(i - 1)) + t * loadFloat(params + 4u * (uint32_t)i);
                    if (toPoint) storeVec(toPoint, q);
                    best = dist;
                    if (toDir) storeVec(toDir, normalize3(seg));
                }
            }
            prev = cur;
        }
        /* (the closest point and the direction are made with plain SSE: a NaN there comes from a NaN path or point,
         * a fault either way, which the check reports; nobody reads its bits) */
        if (toPoint) nanVecs(kGroup, "spline_closest_point", "closest point", toPoint, 1);
        if (toDir) nanVecs(kGroup, "spline_closest_point", "closest segment direction", toDir, 1);
    }
    nanValue(kGroup, "spline_closest_point", "path parameter", param);
    if (type == 0) {
        if (outParam) storeFloat(outParam, param);
        if (outDistance) {
            KeepLink keep(c);
            c->gpr[3] = path;
            c->fpr[1] = (double)param;
            callGame(c, kArcDistance, 0x004DCB54);
            storeFloat(outDistance, argFloat(c, 1));
            nanFloats(kGroup, "spline_closest_point", "distance along path", outDistance, 1);
        }
    } else if (type == 1) {                                      /* the game's exact search on the curve, from param */
        KeepLink keep(c);
        StackFrame f(c, 16);
        const Addr sp = (Addr)c->gpr[1];
        store32(sp + 0x70, 0); store32(sp + 0x74, outParam);
        store32(sp + 0x78, 0); store32(sp + 0x7C, outDistance);
        c->gpr[3] = path;
        c->fpr[1] = (double)param;
        returnVec(c, p);
        c->gpr[7] = points;                                      /* (not read: as the original leaves it) */
        c->gpr[8] = limit;
        c->gpr[9] = outPoint;
        c->gpr[10] = outDir;
        callGame(c, kCurveClosest, 0x004DCCFC);
    }
}

/* ======================================================================================================== */
/* 0x2559BC: a position on a path moved along it by a distance                                              */
/* ======================================================================================================== */
namespace {
enum : uint32_t { kCurveTableFrom = 0x0025167C, kCurveTableTo = 0x00251304 };
const Addr kCurveTable = 0x00A782F0;            /* the game's distances along the current curve segment at t = 0, 1/8 .. 1 */

/* 0x24DDD0 (a leaf): the distance at t on the table (t*8 between two of its nine points) */
PC_INLINE float curveDistance(float t)
{
    const float s = t * 8.0f;
    int32_t i = toIntTruncated(s);
    float f;
    if (i > 6) { i = 7; f = s - 7.0f; } else f = s - (float)i;
    const float a = loadFloat(kCurveTable + 4u * (uint32_t)i), b = loadFloat(kCurveTable + 4u * (uint32_t)(i + 1));
    return f * (b - a) + a;
}
/* 0x24DD40 (a leaf): the t at a distance (on the first of the 8 steps whose end lies beyond it, else the last) */
PC_INLINE float curveParameter(float d)
{
    uint32_t i = 0;
    while (i < 7 && !(loadFloat(kCurveTable + 4 * (i + 1)) > d)) i++;
    const float a = loadFloat(kCurveTable + 4 * i), b = loadFloat(kCurveTable + 4 * (i + 1));
    return ((float)(int32_t)i + (d - a) / (b - a)) * 0.125f;
}
}   /* namespace */

/* r3 = out (16 bytes), r4 = the path's user {owner, definition, current segment}, r5 = the position (16 bytes:
 * the parameter, then 3 words kept as they are), f1 = the distance (forward > 0, backward < 0); returns r3.
 * The segment (+0xE kind: 1 straight lines, 2 a curve, else no move) has its points in a list (+4) whose matrix
 * goes through the owner's bone (+8) into the world; the list's +0x58 says it is a loop. */
/* (the parameter is plain float math: a NaN in it comes from a NaN path, position or distance, a fault either way that
 * the check reports; the game only reads it as a float) */
void path_move_along(ppu_context* c)
{
    const Addr out = argInt(c, 3), user = argInt(c, 4), in = argInt(c, 5);
    float dist = argFloat(c, 1);
    uint32_t w[4] = {load32(in), load32(in + 4), load32(in + 8), load32(in + 12)};
    auto finish = [&]() {
        store32(out + 4, w[1]); store32(out, w[0]); store32(out + 8, w[2]); store32(out + 12, w[3]);
        returnAddr(c, out);
        nanFloats(kGroup, "path_move_along", "path position parameter", out, 1);   /* words 1-3: copied as they came */
    };
    auto setParam = [&](float f) { memcpy(&w[0], &f, 4); };
    const Addr owner = load32(user);
    if (!owner) { finish(); return; }                            /* (the game copies the 16 bytes with its memmove) */
    const Addr def = load32(user + 4), table = load32(def + 8);
    const uint32_t index = (uint32_t)((int32_t)(load32(user + 8) - load32(def + 0x34)) >> 2);
    const Addr seg = table ? load32(load32(table) + 4 * index) : load32(load32(def + 4)) + 40 * index;
    const int8_t kind = (int8_t)load8(seg + 0xE);
    if ((kind != 1 && kind != 2) || dist == 0.0f) { finish(); return; }

    const int32_t boneIndex = (int16_t)(load32(seg + 8) >> 16);
    const Addr list = load32(seg + 4), bone = load32(owner + 0xF8) + 64u * (uint32_t)(boneIndex + 1);
    const Mat4 m = compose(loadMat4(bone), loadMat4(list));      /* the list's matrix in the world */
    const Addr points = load32(list + 0x64);
    const bool loop = load8(list + 0x58) != 0;
    auto count = [&]() { return (int32_t)load32(list + 0x68); };
    auto point = [&](int32_t k) { return transform(m, loadVec(points + 16u * (uint32_t)k)); };
    const float param = loadFloat(in);
    int32_t i = toIntTruncated(param);
    if (i > count() - 2) i = count() - 2;

    if (kind == 1) {                                             /* straight lines */
        float frac = param - (float)i;
        if (dist > 0.0f) {
            Vec prev = point(i);
            for (;;) {
                int32_t next = i + 1;
                if (count() - 1 <= i) {
                    if (!loop) { setParam((float)i); break; }
                    i = 0; next = 1;                             /* (the last point is the first one again) */
                }
                const Vec cur = point(next);
                const float len = lengthOf(sub(cur, prev));
                prev = cur;
                const float step = first(mul(reciprocal(all(len)), all(dist)));
                if (frac + step < 1.0f) { setParam(((float)i + frac) + step); break; }
                dist -= (1.0f - frac) * len;
                i = next;
                frac = 0.0f;
            }
        } else {                                                 /* backward (a NaN distance too) */
            Vec prev = point(i + 1);
            for (;;) {
                if (i < 0) {
                    if (!loop) { setParam(0.0f); break; }
                    i = count() - 2;
                }
                const Vec cur = point(i);
                const float len = lengthOf(sub(cur, prev));
                prev = cur;
                const float step = first(mul(reciprocal(all(len)), all(dist)));
                if (frac + step >= 0.0f) { setParam(((float)i + frac) + step); break; }
                dist += frac * len;
                i--;
                frac = 1.0f;
            }
        }
        finish();
        return;
    }

    /* a curve: the game builds the table of distances along one segment (0x25167C going forward, 0x251304 back;
     * both keep the table of the last list and segment and take the distance the segment starts / ends at) */
    KeepLink keep(c);
    StackFrame f(c, 64);
    const Addr matrix = f.room();
    storeMat4(matrix, m);
    nanVecs(kGroup, "path_move_along", "path list world matrix", matrix, 4);
    float base = (float)i;
    auto build = [&](uint32_t code, int32_t k, float at, uint32_t returnAddress) {
        nanValue(kGroup, "path_move_along", "curve segment start distance", at);
        c->gpr[3] = list; c->gpr[4] = matrix; c->gpr[5] = (uint64_t)(int64_t)k; c->fpr[1] = (double)at;
        callGame(c, code, returnAddress);
    };
    const bool forward = dist > 0.0f;
    build(kCurveTableFrom, i, 0.0f, 0x00255F68);
    dist += curveDistance(param - base);
    bool done = false;
    if (forward) {
        float end = loadFloat(kCurveTable + 0x20);
        if (dist > end) {
            for (;;) {
                i++;
                if (!(count() - 1 > i)) {
                    if (!loop) { setParam((float)i); done = true; break; }
                    i = 0;
                }
                build(kCurveTableFrom, i, end, 0x00255FC8);
                end = loadFloat(kCurveTable + 0x20);
                if (!(dist > end)) break;
            }
            base = (float)i;
        }
    } else {
        float start = loadFloat(kCurveTable);
        if (dist < start) {
            for (;;) {
                i--;
                if (i < 0) {
                    if (!loop) { setParam(0.0f); done = true; break; }
                    i = count() - 2;
                }
                build(kCurveTableTo, i, start, 0x00256234);
                start = loadFloat(kCurveTable);
                if (dist >= start) break;
            }
            base = (float)i;
        }
    }
    if (!done) setParam(curveParameter(dist) + base);
    finish();
}

/* ======================================================================================================== */
/* 0x289990: an area outlined by points (on a hex grid): its node moved, its boxes and its edges' planes      */
/* ======================================================================================================== */
namespace {
enum : uint32_t { kNodeUpdate = 0x004AB698, kAddUnique = 0x00278224 };
const Addr kChangedAreas = 0x00A784F0;           /* the game's list the area goes into when it asks to be told */
const float kHexX = 0.866025388f;                /* sqrt(3)/2 */

/* a point of 12 bytes (x y z), w = 1 */
PC_INLINE Vec loadPoint(Addr a) { return _mm_setr_ps(loadFloat(a), loadFloat(a + 4), loadFloat(a + 8), 1.0f); }
/* 0x4E0DB0 (a leaf): a box {min, max} stored, grown by 1 in x, y and z */
PC_INLINE void storeGrownBox(Addr box, Vec lo, Vec hi)
{
    const Vec m = _mm_setr_ps(1.0f, 1.0f, 1.0f, 0.0f);
    storeVec(box, ps3Sub(lo, m));                                /* vsubfp / vaddfp: the PS3's NaN */
    storeVec(box + 16, ps3Add(hi, m));
}
}   /* namespace */

/* r3 = the area. Its definition (+0x14) has the points (+0x90 {12-byte points, count}), how many of them outline
 * the inner part (+0xB4, 16 bits) and the pairs of points that make the edges (+0xD0, 16-bit indices). Out: the
 * boxes of the inner part (+0x110) and of all points (+0x130), each {min, max} in the grid's axes (the three hex
 * directions and height), grown by 1; the height range of the inner part (+0x150 {low, high, high, high}); for
 * each edge (array at +0x108 {records of 16 bytes, count}) the plane through it upright: {nx, ny, distance}. */
void area_update_bounds(ppu_context* c)
{
    const Addr area = argInt(c, 3);
    {
        KeepLink keep(c);
        callGame(c, kNodeUpdate, 0x00289A60);
    }
    const Addr def = load32(area + 0x14), points = def + 0x90;
    const Mat4 m = loadMat4(area + 0xB0);
    const int32_t count = (int32_t)load32(points + 4);
    const Vec big = splat(3.40282347e+38f), small = splat(-3.40282347e+38f);
    Vec zLow = big, zHigh = small;                               /* v23, v22 */
    const uint32_t inner = load32(def + 0xB4) >> 16;
    if (count == 0) {
        storeVec(area + 0x110, zero()); storeVec(area + 0x120, zero());
        storeVec(area + 0x130, zero()); storeVec(area + 0x140, zero());
    } else {
        Vec lo = _mm_blend_ps(big, small, 8), hi = _mm_blend_ps(small, big, 8);
        uint32_t at = 0;
        for (int32_t i = 0;; i++) {
            if ((uint32_t)i == inner) storeGrownBox(area + 0x110, lo, hi);   /* the inner part (not started anew) */
            if (i == count) break;
            const Vec w = transform(m, loadPoint(load32(points) + at));
            at += 12;
            const Vec x = lane<0>(w), y = lane<1>(w), z = lane<2>(w);
            /* x*sqrt(3)/2 + y/2, x*sqrt(3)/2 - y/2, y, height */
            const Vec g = _mm_blend_ps(mulAdd(_mm_setr_ps(kHexX, kHexX, 0, 0), x, mul(_mm_setr_ps(0.5f, -0.5f, 1.0f, 0), y)), z, 8);
            if (i < (int32_t)inner) { zLow = ps3Min(z, zLow); zHigh = ps3Max(z, zHigh); }
            lo = ps3Min(lo, g); hi = ps3Max(hi, g);
        }
        storeGrownBox(area + 0x130, lo, hi);
        if (inner == 0) { storeVec(area + 0x110, zero()); storeVec(area + 0x120, zero()); }
    }
    const float low = first(ps3Min(zLow, zHigh)), high = first(ps3Max(zLow, zHigh));
    storeVec(area + 0x150, _mm_setr_ps(low, high, high, high));
    nanVecs(kGroup, "area_update_bounds", "inner part box", area + 0x110, 2);
    nanVecs(kGroup, "area_update_bounds", "area box", area + 0x130, 2);
    nanVecs(kGroup, "area_update_bounds", "height range", area + 0x150, 1);

    const Addr pairs = load32(def + 0xD0), edges = pairs ? load32(area + 0x108) : 0;
    const int32_t edgeCount = pairs ? (int32_t)load32(edges + 4) : 0;
    if (edgeCount > 0) {
        const Addr out = load32(edges);
        const Vec up = _mm_setr_ps(0, 0, 1.0f, 0), keep = _mm_castsi128_ps(_mm_setr_epi32(-1, -1, -1, 0));
        for (uint32_t k = 0; k < (uint32_t)edgeCount; k++) {
            const uint32_t ab = load32(pairs + 4 * k);
            const Addr base = load32(points);
            const Vec a = transform(m, loadPoint(base + 12 * (ab >> 16))), b = transform(m, loadPoint(base + 12 * (ab & 0xFFFF)));
            const Vec across = cross(sub(b, a), up), len2 = dot3(across, across);
            const Vec n = _mm_and_ps(mul(across, inverseSqrt(len2)), _mm_cmpgt_ps(len2, splat(1e-30f)));
            const float d = first(dot3(a, _mm_and_ps(n, keep)));
            const Addr r = out + 16 * k;
            storeFloat(r, first(n)); storeFloat(r + 4, first(lane<1>(n))); storeFloat(r + 8, d);
        }
        /* (the planes are plain SSE: a NaN comes from a NaN point or matrix, a fault either way; read as floats only) */
        if (g_nanCheck)
            for (uint32_t k = 0; k < (uint32_t)edgeCount; k++) nanFloats(kGroup, "area_update_bounds", "edge plane", out + 16 * k, 3);
    }
    if (load8(area + 0x100)) {
        KeepLink keep(c);
        c->gpr[3] = kChangedAreas;
        c->gpr[4] = area;
        callGame(c, kAddUnique, 0x00289E80);
    }
}

/* ======================================================================================================== */
/* 0x76448: a convex polygon split by a plane (building a tree of planes)                                   */
/* ======================================================================================================== */
namespace {
enum : uint32_t { kNewPolygon = 0x00075CC8, kMemoryCopy = 0x00626900 };

/* A polygon: +4 its vertex count, +0x10 its vertices of 32 bytes {position, plane, key, id, 0}. */
PC_INLINE Addr vertexAt(Addr polygon, int32_t k) { return polygon + 0x10 + 32u * (uint32_t)k; }

/* 0x75C74 (a leaf): what two vertices have in common, for the vertex made between them */
PC_INLINE uint32_t sharedKey(Addr a, Addr b)
{
    const uint32_t aPlane = load32(a + 0x10), bPlane = load32(b + 0x10), bKey = load32(b + 0x14), aKey = load32(a + 0x14);
    if (aPlane == bPlane || aPlane == bKey) return aPlane;
    if (bPlane == aKey) return aKey;
    return aKey == bKey ? aKey : 0;
}
PC_INLINE void copyVertex(Addr to, Addr from)
{
    uint32_t w[8];
    for (int k = 0; k < 8; k++) w[k] = load32(from + 4 * k);
    storeWords(to, w, 8);
}
}   /* namespace */

namespace {
/* What 0x76448 does with one polygon, worked out without changing anything */
struct Clip {
    Addr builder, poly, front, behind, plane;
    float dLast;                                             /* the last vertex's distance: the side of a whole polygon */
    int32_t up, down;                                        /* the last edges crossing to the front, to the back (-1 none) */
    uint32_t upKey, downKey;
    Vec upPoint, downPoint;
};
PC_INLINE void planClip(const ppu_context* c, Clip& s)
{
    s.builder = argInt(c, 3); s.poly = argInt(c, 4); s.front = argInt(c, 6); s.behind = argInt(c, 7);
    s.plane = load32(load32(s.builder) + 4) + 16u * (load32(argInt(c, 5)) >> 16);
    const Vec p = loadVec(s.plane);
    const float w = first(lane<3>(p));
    const int32_t n = (int32_t)load32(s.poly + 4);
    auto distance = [&](Vec v) { return first(dot3(p, v)) - w; };
    Vec prev = loadVec(vertexAt(s.poly, n - 1));
    float dPrev = distance(prev);
    s.up = s.down = -1;
    s.upKey = s.downKey = 0;
    s.upPoint = s.downPoint = zero();
    for (int32_t i = 0; i < n; i++) {
        const Vec cur = loadVec(vertexAt(s.poly, i));
        const float d = distance(cur);
        const bool toFront = d >= 0.0f && 0.0f > dPrev, toBack = 0.0f > d && dPrev >= 0.0f;
        if (toFront || toBack) {
            const float t = first(mul(reciprocal(all(dPrev - d)), all(dPrev)));
            const Vec x = mulAdd(sub(cur, prev), all(t), prev);
            const uint32_t key = sharedKey(vertexAt(s.poly, i - 1 < 0 ? n - 1 : i - 1), vertexAt(s.poly, i));
            if (toFront) { s.up = i; s.upPoint = x; s.upKey = key; } else { s.down = i; s.downPoint = x; s.downKey = key; }
        }
        prev = cur;
        dPrev = d;
    }
    s.dLast = dPrev;
}
/* the two new polygons: inside = the vertices a..b-1 and the two new ones; around = 0..a-1, the two new ones,
 * b..n-1. The new vertices are made in the polygon behind (the one crossing to the front first) and copied into
 * the other one, in the other order. */
struct ClipShape {
    bool upFirst;
    int32_t a, b, k, at, copyAt;
};
PC_INLINE ClipShape shapeOf(const Clip& s)
{
    ClipShape h;
    h.upFirst = s.up < s.down;
    h.a = h.upFirst ? s.up : s.down;
    h.b = h.upFirst ? s.down : s.up;
    h.k = h.b - h.a;
    h.at = h.upFirst ? h.a : h.k;
    h.copyAt = h.upFirst ? h.k : h.a;
    return h;
}

struct ClipCheck { uint64_t calls, compared, wrong, shown; };
ClipCheck s_clipCheck;
}   /* namespace */

/* r3 = the builder {planes (+0 -> +4: 16 bytes each), id counter (+4)}, r4 = the polygon, r5 = the plane's index
 * (16 bits), r6 = the list of polygons in front, r7 = the list of those behind (each a pointer to the first; a
 * polygon's +0 links to the next). A polygon on one side goes whole into its list (by its last vertex); one across
 * becomes two new ones, each with the two new vertices where its edges cross the plane. false (nothing changed: the
 * crossing test changes nothing): a crossing to the front without one to the back, which the original copies with
 * a negative count (NaN distances only). */
bool clip_polygon(ppu_context* c)
{
    Clip s;
    planClip(c, s);
    if (s.up < 0) {                                              /* all on one side */
        const Addr list = 0.0f > s.dLast ? s.behind : s.front;
        store32(s.poly, load32(list));
        store32(list, s.poly);
        return true;
    }
    if (s.down < 0) return false;

    KeepLink keep(c);
    const ClipShape h = shapeOf(s);
    auto newPolygon = [&](int32_t count, uint32_t returnAddress) {
        c->gpr[3] = s.builder; c->gpr[4] = (uint64_t)(int64_t)count;
        callGame(c, kNewPolygon, returnAddress);
        return (Addr)c->gpr[3];
    };
    auto copy = [&](Addr to, Addr from, uint32_t bytes, uint32_t returnAddress) {
        c->gpr[3] = to; c->gpr[4] = from; c->gpr[5] = bytes;
        callGame(c, kMemoryCopy, returnAddress);
    };
    const Addr inside = newPolygon(h.k + 2, h.upFirst ? 0x00076678 : 0x000768D4);
    const Addr around = newPolygon((int32_t)load32(s.poly + 4) - h.k + 2, h.upFirst ? 0x0007669C : 0x000768F8);
    copy(around + 0x10, s.poly + 0x10, (32u * (uint32_t)h.a) & ~31u, h.upFirst ? 0x000766B8 : 0x00076918);
    copy(inside + 0x10, vertexAt(s.poly, h.a), (32u * (uint32_t)h.k) & ~31u, h.upFirst ? 0x000766D8 : 0x00076938);
    copy(vertexAt(around, h.a + 2), vertexAt(s.poly, h.b), 32u * (load32(s.poly + 4) - (uint32_t)h.b), h.upFirst ? 0x0007670C : 0x0007696C);
    const Addr back = h.upFirst ? around : inside, ahead = h.upFirst ? inside : around;
    const uint32_t id = load32(s.builder + 4);
    store32(s.builder + 4, id + 1);
    store32(s.builder + 4, id + 2);
    const Addr v0 = vertexAt(back, h.at), v1 = vertexAt(back, h.at + 1);
    storeVec(v0, s.upPoint);
    store32(v0 + 0x10, s.plane); store32(v0 + 0x14, s.upKey); store32(v0 + 0x18, id);
    storeVec(v1, s.downPoint);
    store32(v1 + 0x10, s.plane); store32(v1 + 0x14, s.downKey); store32(v1 + 0x18, id + 1);
    nanVecs(kGroup, "clip_polygon", "split vertex position", v0, 1);   /* (plain SSE: a NaN is a fault either way) */
    nanVecs(kGroup, "clip_polygon", "split vertex position", v1, 1);
    copyVertex(vertexAt(ahead, h.copyAt), v1);
    copyVertex(vertexAt(ahead, h.copyAt + 1), v0);
    store32(back, load32(s.behind));
    store32(s.behind, back);
    store32(ahead, load32(s.front));
    store32(s.front, ahead);
    return true;
}

/* PS3_PC_MAIN1_CHECK for 0x76448 (RUNS: it allocates): the PC version's plan worked out first, the game's version run,
 * its result compared with the plan: the list a whole polygon went into, or the two new polygons word for word (the
 * new vertices' positions within 1e-4 of their size) */
void clip_polygon_check(ppu_context* c, ppu_hook_body body)
{
    ClipCheck& k = s_clipCheck;
    k.calls++;
    const uint32_t from = (uint32_t)c->lr;
    Clip s;
    planClip(c, s);
    if (s.up >= 0 && s.down < 0) { body(c); return; }
    const uint32_t id = load32(s.builder + 4);
    const int32_t n = (int32_t)load32(s.poly + 4);
    body(c);
    k.compared++;
    bool same = true;
    if (s.up < 0) {
        same = load32(0.0f > s.dLast ? s.behind : s.front) == s.poly;
    } else {
        const ClipShape h = shapeOf(s);
        const Addr back = load32(s.behind), ahead = load32(s.front);
        const Addr inside = h.upFirst ? ahead : back, around = h.upFirst ? back : ahead;
        same = (int32_t)load32(inside + 4) == h.k + 2 && (int32_t)load32(around + 4) == n - h.k + 2 && load32(s.builder + 4) == id + 2;
        /* the old vertices, word for word */
        for (int32_t v = 0; same && v < n; v++) {
            const bool in = v >= h.a && v < h.b;
            const Addr was = vertexAt(s.poly, v), now = in ? vertexAt(inside, v - h.a) : vertexAt(around, v < h.a ? v : v + 2);
            for (uint32_t w = 0; same && w < 32; w += 4) same = load32(was + w) == load32(now + w);
        }
        /* the new ones, in both */
        auto within = [](Vec x, Vec y) {
            const Vec d = absolute(sub(x, y)), size = _mm_max_ps(absolute(y), one());
            return (_mm_movemask_ps(_mm_cmple_ps(d, mul(size, splat(1e-4f)))) & 7) == 7;
        };
        const uint32_t want[2][3] = {{s.plane, s.upKey, id}, {s.plane, s.downKey, id + 1}};
        const Addr made[2][2] = {{vertexAt(back, h.at), vertexAt(ahead, h.copyAt + 1)}, {vertexAt(back, h.at + 1), vertexAt(ahead, h.copyAt)}};
        for (int e = 0; same && e < 2; e++)
            for (int m = 0; same && m < 2; m++) {
                same = within(loadVec(made[e][m]), e ? s.downPoint : s.upPoint);
                for (int w = 0; same && w < 3; w++) same = load32(made[e][m] + 0x10 + 4 * w) == want[e][w];
            }
    }
    if (same) return;
    k.wrong++;
    if (k.shown++ < 8)
        fprintf(stderr, "[main1-check] clip_polygon(%08X, %08X) from %08X: up %d down %d, not as the game made it\n", s.builder, s.poly, from, s.up, s.down);
}
void clip_polygon_check_report()
{
    const ClipCheck& k = s_clipCheck;
    fprintf(stderr, "[main1-check] clip_polygon: %llu calls, %llu compared, %llu not the same\n", (unsigned long long)k.calls, (unsigned long long)k.compared,
            (unsigned long long)k.wrong);
}

}   /* namespace game */
