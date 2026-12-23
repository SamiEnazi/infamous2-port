/* Where a character can stand, and how far his path is (track C1b; space_queries.h says what is here).
 *
 *   0x269774  the question object of an entity: his region and himself (two methods of his), his size and which layers count.
 *   0x280F18  a point put where he can stand: the ground mesh under it (else his region's floor plan, else the plan nearest of all: the point
 *             is moved to the nearest edge when it lies off the plan), then out of the thing it lies in, if any, and the ground again.
 *             The PS3 finds the mesh and its polygon, then looks for the polygon and its height a second time for the same point; here the first
 *             answer is used. Off the plan it measures every edge of every outline in turn; here the outline whose box is nearest comes first,
 *             so that the others' boxes rule nearly all of them out.
 *   0x266898  the nearest point of a smoothed path (arcs and the straight ways between them). The PS3 computes two sines, two cosines and an
 *             arc tangent for every bend; here a bend that is too far away by its centres alone is passed over.
 * Same choices, same places to the last digits; a number that isn't finite never leaves. */
#include "space_queries.h"
#include "characters_s4a.h"
#include "math_leaves.h"
#include "city_rates.h"
#include "scene_nodes.h"
#include "trail.h"

namespace game {
namespace space {

using namespace ground;

Counts g_n;

namespace {

enum : uint32_t { kFnOutline = 0x0027EA44, kFnLandNearby = 0x002803F4 };

/* what make_filter made last, by the object's address (main thread) */
struct Asker { Addr filter, entity; uint32_t himself; };
Asker s_askers[32];
PC_INLINE Asker& askerSlot(Addr filter) { return s_askers[(filter >> 4) * 2654435761u >> 27]; }

/* the point of a-b nearest to p, in x and y (a way shorter than 0.01: a), as part of the way */
PC_INLINE float nearestPart(float ax, float ay, float bx, float by, float px, float py)
{
    const float dx = bx - ax, dy = by - ay, l2 = dx * dx + dy * dy;
    if (!(l2 >= 9.99999975e-05f)) return 0.0f;
    const float t = ((px - ax) * dx + (py - ay) * dy) / l2;
    return t > 0.0f ? t < 1.0f ? t : 1.0f : 0.0f;
}
PC_INLINE float square(float a, float b) { return a * a + b * b; }

}   /* namespace */

/* ==== the question object ========================================================================================= */

Reach Filter::reach(ppu_context* c) const
{
    Addr from = kUsualReach;
    if (methods == kUsualFilter) from = at + 0x10;
    else if (methods == kNothingFilter) from = at + 4;
    else if (at) {
        StackFrame f(c, 0x20);
        c->gpr[3] = f.room(); c->gpr[4] = at;
        call(c, method(at, 8), 0x002808B0);
        from = f.room();
        return Reach{loadFloat(from), loadFloat(from + 4), (int32_t)load32(from + 8), load32(from + 12)};
    }
    return Reach{loadFloat(from), loadFloat(from + 4), (int32_t)load32(from + 8), load32(from + 12)};
}
bool Filter::things(ppu_context* c) const
{
    if (!at || methods == kUsualFilter) return true;
    if (methods == kNothingFilter) return false;
    StackFrame f(c, 0);
    c->gpr[3] = at;
    call(c, method(at, 4), 0x002809AC);
    return (uint32_t)c->gpr[3] != 0;
}
bool Filter::counts(ppu_context* c, Addr thing) const
{
    if (!at) return true;
    if (methods == kNothingFilter) return false;
    if (methods != kUsualFilter) {
        StackFrame f(c, 0);
        c->gpr[3] = at; c->gpr[4] = thing;
        call(c, method(at, 0), 0x00280B0C);
        return (c->gpr[3] & 0xFF) != 0;
    }
    /* 0x269690 */
    if (load8(at + 0xC)) return false;
    const uint32_t region = load32(at + 4);
    if (region != 0xFFFFFFFFu && load32(thing + kThingRegion) != region) return false;
    const Addr owner = load32(thing + kThingOwner), who = owner ? load32(owner + 4) : 0;
    if (!who || who == load32(at + 8)) return false;
    if (!(layerBit((int32_t)load32(at + 0x18)) & load32(who + 0x130))) return false;
    const Addr extra = load32(at + 0x1C);
    if (!extra) return true;
    StackFrame f(c, 0);
    c->gpr[3] = extra; c->gpr[4] = who;
    call(c, method(extra, 0), 0x002781C0);
    return (c->gpr[3] & 0xFF) != 0;
}

void make_filter(ppu_context* c, Addr q, Addr entity)
{
    g_n.filters++;
    uint32_t w[8] = {kUsualFilter, 0xFFFFFFFFu, 0, 0, load32(0x00A78430), load32(0x00A78434), 0, 0};
    if (entity) {
        const Addr part = entity + 0x520;
        {
            StackFrame f(c, 0);
            c->gpr[3] = part;
            call(c, method(part, 4), 0x00269808);
            w[1] = (uint32_t)c->gpr[3];
            c->gpr[3] = part;
            call(c, method(part, 0xC), 0x00269830);
            w[2] = (uint32_t)c->gpr[3];
        }
        w[4] = load32(entity + 0x7DC); w[5] = load32(entity + 0x7E0); w[6] = load32(entity + 0x7E4); w[7] = load32(entity + 0x7E8);
    }
    storeWords(q, w, 3);
    store8(q + 0xC, entity ? (uint8_t)(load32(entity + 0x11C) >> 31) : 0);
    storeWords(q + 0x10, w + 4, 4);
    if (mainThread(c)) askerSlot(q) = Asker{q, entity, w[2]};
}
Addr asker_of(Addr filter)
{
    const Asker& a = askerSlot(filter);
    return filter && a.filter == filter && load32(filter) == kUsualFilter && load32(filter + 8) == a.himself ? a.entity : 0;
}

/* ==== where he can stand ========================================================================================== */

namespace {

/* 0xD1900 / 0xD193C: the floor plan of a region for a layer: each region has two */
PC_INLINE Addr planOf(Addr regionPlans, uint32_t bit)
{
    if (load32(regionPlans + 0x78) & bit) return regionPlans + 0x40;
    if (load32(regionPlans + 0xB4) & bit) return regionPlans + 0x7C;
    return 0;
}
Addr planOfRegion(int32_t region, uint32_t bit)
{
    if (region < 0 || (int32_t)load32(kNav + 0x50) <= region) return 0;
    const Addr plans = load32(load32(kNav + 0x4C) + 4u * (uint32_t)region);
    return plans ? planOf(plans, bit) : 0;
}

/* 0x2870D8: the nearest point of the plan's outlines, at p's height */
Vec onOutline(Addr plan, Vec p)
{
    const int32_t from = (int32_t)load32(plan + 0x30), end = (int32_t)load32(plan + 0x34);
    const Addr all = load32(kNav + 0x5C);
    const float px = first(p), py = first(lane<1>(p));
    float best = 3.40282347e+38f, bx = 0.0f, by = 0.0f;
    int32_t bestPiece = INT32_MAX;
    auto toBox = [&](int32_t i) {
        const Addr piece = all + 64u * (uint32_t)i;
        const Vec lo = loadVec(piece + 0x10), hi = loadVec(piece + 0x20), d = sub(p, _mm_max_ps(_mm_min_ps(p, hi), lo));
        return square(first(d), first(lane<1>(d)));
    };
    auto measure = [&](int32_t i) {
        const Addr piece = all + 64u * (uint32_t)i, corners = load32(piece);
        const int32_t n = (int32_t)load32(piece + 4);
        if (n <= 0) return;
        float ax = loadFloat(corners + 16u * (uint32_t)(n - 1)), ay = loadFloat(corners + 16u * (uint32_t)(n - 1) + 4);
        for (int32_t k = 0; k < n; k++) {
            const float cx = loadFloat(corners + 16u * (uint32_t)k), cy = loadFloat(corners + 16u * (uint32_t)k + 4);
            const float t = nearestPart(ax, ay, cx, cy, px, py), qx = ax + (cx - ax) * t, qy = ay + (cy - ay) * t;
            const float d = square(px - qx, py - qy);
            if (d < best || (d == best && i < bestPiece)) { best = d; bx = qx; by = qy; bestPiece = i; }
            ax = cx; ay = cy;
        }
        g_n.edges += (uint64_t)n;
    };
    int32_t nearest = -1;
    float nearestBox = 3.40282347e+38f;
    for (int32_t i = from; i < end; i++) { const float d = toBox(i); if (d < nearestBox) { nearestBox = d; nearest = i; } }
    if (nearest >= 0) measure(nearest);
    for (int32_t i = from; i < end; i++) {
        if (i == nearest) continue;
        if (toBox(i) > best) { g_n.edgesSkipped += load32(all + 64u * (uint32_t)i + 4); continue; }
        measure(i);
    }
    return _mm_setr_ps(bx, by, first(lane<2>(p)), 0.0f);
}

/* 0x288C0C: p if it lies on the plan, else the nearest point of its outline */
Vec onPlan(ppu_context* c, Addr plan, Vec p)
{
    g_n.snapped++;
    c->gpr[3] = plan;
    returnVec(c, one());
    _mm_storeu_si128((__m128i*)&c->vr[3], swapWords(_mm_castps_si128(p)));
    ground_query_leaf(c);
    const uint32_t leaf = (uint32_t)c->gpr[3];
    if (leaf != 0xFFFFFFFFu && (int32_t)(load32(plan + 0x34) - load32(plan + 0x30)) > (int32_t)(leaf & 0x7FFF)) return p;
    return onOutline(plan, p);
}

/* 0xD26F4: no region: the plan nearest to p of all, and the point on it */
Addr nearestPlan(ppu_context* c, uint32_t bit, Vec p, Vec* on)
{
    Addr found = 0;
    float best = 3.40282347e+38f;
    uint32_t bound = 0;
    for (Addr plans = load32(kNav); plans && bound < 4096; plans = load32(plans + 0xC0), bound++) {
        const Addr plan = planOf(plans, bit);
        if (!plan) continue;
        const Vec q = onPlan(c, plan, p), d = sub(q, p);
        const float d2 = square(first(d), first(lane<1>(d))), far = d2 > 1.17549435e-38f ? __builtin_sqrtf(d2) : 0.0f;
        if (far < best) { best = far; found = plan; *on = q; }
    }
    return found;
}

/* 0x284B78 == 1: is b well inside the thing (more than 1 unit from each side, made wider by the body's margin)? */
bool wellInside(Addr thing, Vec b, const Reach& r)
{
    const float x = first(b), y = first(lane<1>(b)), z = first(lane<2>(b));
    if (!(z + r.down - loadFloat(thing + 0x18) <= -1.0f) || !(loadFloat(thing + 8) - (z + r.up) <= -1.0f)) return false;
    const int32_t n = (int32_t)load32(thing + kThingCorners);
    const Addr corners = load32(thing + kThingCornersAt);
    if (n <= 0) return true;
    const float wider = marginOf(r.kind) - 30.0f;
    float ax = loadFloat(corners + 8u * (uint32_t)(n - 1)), ay = loadFloat(corners + 8u * (uint32_t)(n - 1) + 4);
    for (int32_t k = 0; k < n; k++) {
        const float cx = loadFloat(corners + 8u * (uint32_t)k), cy = loadFloat(corners + 8u * (uint32_t)k + 4);
        const float dx = cx - ax, dy = cy - ay, length = __builtin_sqrtf(square(dx, dy));
        if (length > 0.0f) {                                 /* (two corners in one place: no side; the game's is not a number, which no comparison takes) */
            const float nx = dy / length, ny = -dx / length;
            if ((x * nx + y * ny) - ((ax * nx + ay * ny) + wider) > -1.0f) return false;
        }
        ax = cx; ay = cy;
    }
    return true;
}

/* 0x27E4B4: the point of a thing's outline nearest to p, on a side that isn't closed (byte +8); false: none is open */
bool outOf(Addr outline, Vec p, Vec* on)
{
    const int32_t n = (int32_t)load32(outline + 0xC);
    const Addr corners = load32(outline + 0x10);
    if (n <= 0 || n > 4096) return false;
    const float px = first(p), py = first(lane<1>(p));
    float ax = loadFloat(corners + 12u * (uint32_t)(n - 1)), ay = loadFloat(corners + 12u * (uint32_t)(n - 1) + 4);
    float best = 3.40282347e+38f;
    bool found = false;
    for (int32_t k = 0; k < n; k++) {
        const Addr corner = corners + 12u * (uint32_t)k;
        const float cx = loadFloat(corner), cy = loadFloat(corner + 4);
        if (!load8(corner + 8)) {
            const float t = nearestPart(ax, ay, cx, cy, px, py), qx = ax + (cx - ax) * t, qy = ay + (cy - ay) * t, d = square(px - qx, py - qy);
            if (d < best) { best = d; found = true; *on = _mm_setr_ps(qx, qy, 0.0f, 0.0f); }
        }
        ax = cx; ay = cy;
    }
    return found;
}

int32_t regionOfMesh(Addr mesh)                              /* 0x286140 */
{
    const uint32_t handle = load32(mesh + 0x104);
    const Addr record = handle == 0xFFFFFFFFu ? 0 : recordOf(kMeshes, handle);
    return record ? (int32_t)load32(record + 8) : -1;
}
/* b on the mesh: its polygon there, b at its height (0x2881F4: and the mesh's own lift) */
Addr ontoMesh(Addr mesh, Vec* b, const GroundHit* known)
{
    const Addr polygon = known ? known->polygon : polygonAt(mesh, *b);
    float z;
    if (!polygon) return 0;
    if (known) z = known->z;
    else if (!heightAt(mesh, polygon, *b, &z)) return polygon;
    z += loadFloat(load32(mesh + 0x14) + 0xCC);
    if (__builtin_isfinite(z)) *b = _mm_insert_ps(*b, _mm_set_ss(z), 0x20);
    return polygon;
}

}   /* namespace */

Standing ground_under(ppu_context* c, Addr world, Vec p, int32_t region, Addr filterAt, Addr hint)
{
    g_n.under++;
    Standing s{p, hint, 0};
    if (!finite(w0(p))) {                                    /* (no such point: what is a number of it, on nothing) */
        const Vec none = sub(p, p);
        s.place = _mm_and_ps(p, _mm_cmpeq_ps(none, none));
        s.mesh = 0;
        return s;
    }
    const Filter filter(filterAt);
    const Reach reach = filter.reach(c);
    const int32_t kind = (uint32_t)reach.kind <= 3 ? reach.kind : 0;
    const uint32_t bit = layerBit(kind);
    GroundHit hit = {false, 0, 0.0f};
    if (!s.mesh) s.mesh = ground_at(c, world, p, region, bit, &hit);
    if (s.mesh) region = regionOfMesh(s.mesh);
    Addr plan;
    if (region != -1) {
        plan = planOfRegion(region, bit);
        if (plan) s.place = onPlan(c, plan, p);
    } else {
        plan = nearestPlan(c, bit, p, &s.place);
        if (plan) region = (int32_t)load32(load32(kNav + 0x5C) + 64u * load32(plan + 0x30) + 0x30);
    }
    if (s.mesh) {
        const bool same = hit.asked && _mm_movemask_ps(_mm_cmpeq_ps(s.place, p)) == 15;
        s.polygon = ontoMesh(s.mesh, &s.place, same ? &hit : 0);
    }

    if (kind <= 2 && filter.things(c)) {
        const Vec b = s.place;
        const float wide = marginOf(reach.kind) * 1.41421354f;
        const Vec less = _mm_setr_ps(wide, wide, reach.up, 0.0f), more = _mm_setr_ps(wide, wide, -reach.down, 0.0f);
        Vec out = zero();
        Addr outline = 0;
        thingsOf(world + 0x10, cellOf(first(b)), cellOf(first(lane<1>(b))), kind, [&](Addr thing) {
            if (load32(thing + kThingUsed) == 0xFFFFFFFFu || (int32_t)load32(thing + kThingRegion) != region) return true;
            const Vec lo = sub(loadVec(thing), less), hi = add(loadVec(thing + 0x10), more);
            if ((_mm_movemask_ps(_mm_and_ps(_mm_cmpge_ps(b, lo), _mm_cmpge_ps(hi, b))) & 7) != 7) return true;
            if (!filter.counts(c, thing) || !wellInside(thing, b, reach)) return true;
            if (!(load32(thing + kThingMade) & bit)) {       /* its outline for this class, made when it is first needed */
                c->gpr[3] = load32(0x009A84E4) + 0x10; c->gpr[4] = thing; c->gpr[5] = (uint32_t)kind;
                StackFrame f(c, 0);
                callGame(c, kFnOutline, 0x00280B78);
            }
            outline = load32(thing + kThingOutlines + 4u * (uint32_t)kind);
            return outline == 0;
        });
        /* (with every side closed the PS3 puts him at 0, 0 unless 0x2803F4 finds a place; here he stays then) */
        const bool open = outline && outOf(outline, p, &out);
        if (outline && !plan) { if (open) s.place = out; s.mesh = 0; s.polygon = 0; g_n.underThings++; return s; }
        const Standing before = s;
        if (outline) {
            g_n.underThings++;
            s.polygon = 0;
            s.mesh = open ? ground_at(c, world, out, region, bit, 0) : 0;
            if (!s.mesh) {                                   /* no ground there: the nearest point of the outline that has some (rare; the game's) */
                StackFrame f(c, 0x20);
                storeVec(f.room(), out);
                c->gpr[3] = outline; c->gpr[4] = (uint64_t)(int64_t)region; c->gpr[5] = 1; c->gpr[9] = f.room(); c->gpr[10] = 0;
                returnVec(c, p);
                callGame(c, kFnLandNearby, 0x00280E8C);
                const Vec q = loadVec(f.room());
                if (finite(q)) out = q;
                s.mesh = ground_at(c, world, out, region, bit, 0);
            }
            if (open || (_mm_movemask_ps(_mm_cmpneq_ps(out, zero())) & 3)) {
                s.place = _mm_blend_ps(out, b, 4);
                if (s.mesh) s.polygon = ontoMesh(s.mesh, &s.place, 0);
            } else s = before;
        }
    }
    if (!plan) { s.mesh = 0; s.polygon = 0; }
    else if (!s.mesh) {
        s.polygon = 0;
        s.mesh = ground_at(c, world, s.place, region, bit, 0);
        if (s.mesh) s.polygon = ontoMesh(s.mesh, &s.place, 0);
    }
    return s;
}

/* ==== the path ==================================================================================================== */

/* a path: +0 how many places; from +0x10, 80 bytes each: +0xC which way round (1 / -1), +0x10 the bend's centre, +0x1C its radius,
 * +0x30 the angle the way arrives at, +0x40 the one it leaves at. The first place's centre is the start itself. */
PathPoint nearest_on_path(Addr path, Vec p)
{
    g_n.ways++;
    const uint32_t n = load32(path) < 4096 ? load32(path) : 4096;
    const Vec start = _mm_castsi128_ps(swapWords(_mm_loadu_si128((const __m128i*)(vm_base + path + 0x10))));
    PathPoint r = {zero(), 3.40282347e+38f, -1, -1};
    const float px = first(p), py = first(lane<1>(p));
    Vec before = start;                                      /* the last bend: its centre, its radius, the angles it is come to and left at */
    float radiusBefore = 0.0f, came = 0.0f, left = 0.0f;
    for (uint32_t i = 1; i == 1 || i < n; i++) {
        g_n.bends++;
        const Addr at = path + 0x10 + 80u * i;
        const Vec centre = _mm_castsi128_ps(swapWords(_mm_loadu_si128((const __m128i*)(vm_base + at + 0x10))));
        const float radius = loadFloat(at + 0x1C);
        const float x0 = first(before), y0 = first(lane<1>(before)), x1 = first(centre), y1 = first(lane<1>(centre));
        float arrive;
        if (i == 1) {                                        /* from the start straight to the first circle's side (0x4F02C0) */
            float tx = x0, ty = y0;
            const float dx = x1 - x0, dy = y1 - y0, l2 = square(dx, dy), length = l2 > 1.17549435e-38f ? __builtin_sqrtf(l2) : 0.0f;
            const float sine = length > 0.0f ? radius / length : 2.0f;
            if (sine <= 1.0f) {
                const float side = loadFloat(at + 0xC), t2 = l2 - radius * radius, c2 = 1.0f - sine * sine;
                const float along = (t2 > 1.17549435e-38f ? __builtin_sqrtf(t2) : 0.0f) / length, cosine = c2 > 1.17549435e-38f ? __builtin_sqrtf(c2) : 0.0f;
                tx = x0 + along * (cosine * dx + sine * (dy * side));
                ty = y0 + along * (cosine * dy - sine * (dx * side));
            }
            arrive = came = left = atan2_scalar(ty - y0, tx - x0);
        } else {
            arrive = loadFloat(at + 0x30);
            left = loadFloat(at - 80 + 0x40);
        }
        /* the way there runs within the larger radius of the line between the centres, the bend before within its own of its centre */
        const float part = nearestPart(x0, y0, x1, y1, px, py);
        const float far2 = square(px - (x0 + (x1 - x0) * part), py - (y0 + (y1 - y0) * part));
        const float room = (r.distance + (__builtin_fabsf(radius) > __builtin_fabsf(radiusBefore) ? __builtin_fabsf(radius) : __builtin_fabsf(radiusBefore))) * 1.0001f + 0.01f;
        if (far2 > room * room) g_n.bendsSkipped++;
        else {
            float s0, c0, s1, c1;
            sin_cos_scalar(left, &s0, &c0);
            sin_cos_scalar(arrive, &s1, &c1);
            const Vec a = add(before, _mm_setr_ps(c0 * radiusBefore, s0 * radiusBefore, 0.0f, 0.0f)), b = add(centre, _mm_setr_ps(c1 * radius, s1 * radius, 0.0f, 0.0f));
            const float t = nearestPart(first(a), first(lane<1>(a)), first(b), first(lane<1>(b)), px, py);
            const Vec q = _mm_blend_ps(add(a, mul(sub(b, a), splat(t))), a, 12);      /* (at the height of the way's beginning, as in 0x4F004C) */
            const float d2 = square(px - first(q), py - first(lane<1>(q))), d = d2 > 1.17549435e-38f ? __builtin_sqrtf(d2) : 0.0f;
            if (d < r.distance) r = PathPoint{q, d, (int32_t)i, 0};
            if (came != left) {
                const float rx = px - x0, ry = py - y0, o2 = square(rx, ry);
                const float d1 = __builtin_fabsf((o2 > 1.17549435e-38f ? __builtin_sqrtf(o2) : 0.0f) - radiusBefore);
                if (d1 < r.distance) {
                    const float angle = atan2_scalar(ry, rx), whole = wrapAngle(left - came), t1 = wrapAngle(angle - came);
                    const float round = whole != 0.0f ? t1 / whole : 0.5f;   /* (a whole turn: every angle is on it) */
                    if (round >= 0.0f && round <= 1.0f) {
                        float s, k;
                        sin_cos_scalar(angle, &s, &k);
                        /* (the game adds the way round the last bend to THIS one's centre: a slip of its own, kept) */
                        r = PathPoint{add(centre, _mm_setr_ps(k * radiusBefore, s * radiusBefore, 0.0f, 0.0f)), d1, (int32_t)i - 1, 1};
                    }
                }
            }
        }
        before = centre; radiusBefore = radius; came = arrive;
    }
    return r;
}

void way_to(ppu_context* c, Addr mover, Vec place, Vec* point, float* distance)
{
    if (load32(mover + 0x470) == 0xFFFFFFFFu) {              /* he stands: from where he is */
        c->gpr[3] = load32(mover + 0x74);
        node_get_position(c);
        *point = argVec(c, 2);
        const Vec d = sub(*point, place);
        const float d2 = square(first(d), first(lane<1>(d)));
        *distance = d2 > 1.17549435e-38f ? __builtin_sqrtf(d2) : 0.0f;
        return;
    }
    /* the path is in the space of what its goal hangs on. (The game brings the place into it too and then asks with the world's place all
     * the same, a slip of its own that the distances it goes by come from: kept) */
    const Addr goal = load32(mover + 0x7C4), space = goal ? load32(goal + 0x1C) : 0;
    const PathPoint n = nearest_on_path(mover + 0xA0, place);
    *point = n.at; *distance = n.distance;
    if (space) {
        c->gpr[3] = space; c->gpr[4] = 0;
        returnVec(c, n.at);
        node_change_space(c);
        *point = argVec(c, 2);
    }
}

}   /* namespace space */
}   /* namespace game */
