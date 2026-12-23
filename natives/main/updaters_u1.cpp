/* U1: the updaters no system owned (updaters_u1.h says which and why).
 *
 * Same output, not same bytes: a fused multiply-add may differ in the last bit. Where the game divides by a zero length or a
 * zero frame time and stores the NaN, the PC version stores 0 (the check counts those calls apart). */
#include <stdio.h>
#include <math.h>

#include "updaters_u1.h"
#include "scene_nodes.h"
#include "math_leaves.h"
#include "entity_tick.h"
#include "nan_check.h"

namespace game {
Mat4 node_parent_rotation(ppu_context* c, Addr node);            /* scene_nodes.cpp: 0x4ACFE4 without guest memory */
Vec quat_of_rows(Vec x, Vec y, Vec z);                           /* math_leaves.cpp: 0x547D00 */
Vec quat_of_euler(float x, float y, float z, uint32_t order);    /* math_leaves.cpp: 0x548068 */
namespace {

const uint32_t kToc = 0x009DB730;
const Addr kClock = 0x00A2C500;                                  /* +4 the frame's ticks, +8 its length in seconds */
const Addr kRefPool = 0x009DB730 - 0x7870;                       /* -> the table that has the weak references' chunk pool */
bool s_check, s_count;

/* ---- counts ([u1] lines; only in the check, the NaN check and PS3_PC_MAIN3_STATS) ---- */
struct Counts { uint64_t probes, records, cleared, refsKept, refsSwapped, ticks, rest, stepBody, stepAi, handlers, handlersEmpty,
                freeSpace, inSpace, poseArgs, poseSame, poseLeft, arrays, ids, states, statesRun, statesLeft, windows, reserves, reservesLeft; };
Counts s_n;
#define COUNT(x) do { if (__builtin_expect(s_count, 0)) __atomic_fetch_add(&s_n.x, 1, __ATOMIC_RELAXED); } while (0)

/* ---- stores: in a check pass logged, so that they can be taken back ---- */
struct WriteLog {
    enum { kRoom = 1024 };
    uint32_t n;
    bool overflow;
    Addr at[kRoom];
    uint32_t before[kRoom], after[kRoom];
    uint8_t isFloat[kRoom];
};
WriteLog s_log;                                                  /* (the table's check runs one call at a time) */
__thread bool t_logOn;
void logWord(Addr a, uint32_t v, bool isFloat)
{
    if (s_log.n >= WriteLog::kRoom) { s_log.overflow = true; return; }
    const uint32_t i = s_log.n++;
    s_log.at[i] = a; s_log.before[i] = load32(a); s_log.after[i] = v; s_log.isFloat[i] = isFloat;
}
PC_INLINE void put32(Addr a, uint32_t v) { if (__builtin_expect(t_logOn, 0)) logWord(a, v, false); store32(a, v); }
PC_INLINE void putF(Addr a, float f)
{
    if (__builtin_expect(t_logOn, 0)) { uint32_t v; memcpy(&v, &f, 4); logWord(a, v, true); }
    storeFloat(a, f);
}
PC_INLINE void putVec(Addr a, Vec v)
{
    if (__builtin_expect(t_logOn, 0)) {
        alignas(16) uint32_t w[4];
        _mm_store_si128((__m128i*)w, _mm_castps_si128(v));
        for (uint32_t k = 0; k < 4; k++) logWord((a & ~15u) + 4 * k, w[k], true);
    }
    storeVec(a, v);
}
PC_INLINE void putMat4(Addr a, const Mat4& m) { putVec(a, m.x); putVec(a + 16, m.y); putVec(a + 32, m.z); putVec(a + 48, m.pos); }
PC_INLINE uint16_t load16(Addr a) { uint16_t v; memcpy(&v, vm_base + a, 2); return __builtin_bswap16(v); }
PC_INLINE void put16(Addr a, uint32_t value)
{
    const uint16_t v = (uint16_t)value;
    if (__builtin_expect(t_logOn, 0)) {                          /* (as the word around it) */
        const uint32_t old = load32(a & ~3u);
        logWord(a & ~3u, a & 2 ? (old & 0xFFFF0000u) | v : (old & 0xFFFFu) | ((uint32_t)v << 16), false);
    }
    if (__builtin_expect(g_ppu_st_pmap[a >> 12] == 1, 1)) {
        const uint16_t b = __builtin_bswap16(v);
        memcpy(vm_base + a, &b, 2);
        __atomic_signal_fence(__ATOMIC_SEQ_CST);
        if (__builtin_expect(__atomic_load_n(&g_ppu_st_pmap[a >> 12], __ATOMIC_RELAXED) != 1, 0)) ppu_store_pm_recheck(a, 2);
        return;
    }
    ppu_lean_st16(a, v);
}

/* ---- registers and calls ---- */
PC_INLINE float argF(const ppu_context* c, int f) { return (float)c->fpr[f]; }
PC_INLINE void returnF(ppu_context* c, float f) { c->fpr[1] = (double)f; }
PC_INLINE uint64_t wide(int32_t v) { return (uint64_t)(int64_t)v; }
PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { call(c, Method{code, kToc}, returnAddress); }
struct KeepLr { ppu_context* c; uint64_t lr; explicit KeepLr(ppu_context* x) : c(x), lr(x->lr) {} ~KeepLr() { c->lr = lr; } };

/* ---- math ---- */
PC_INLINE float frameTime() { return loadFloat(kClock + 8); }
/* v / f; 0 for a zero f, where the game makes a NaN */
PC_INLINE Vec over(Vec v, float f) { return f != 0.0f ? mul(v, splat(1.0f / f)) : zero(); }
/* v made unit length; 0 for a zero v, where the game makes a NaN */
PC_INLINE Vec unitOrZero(Vec v)
{
    const Vec l2 = dot3(v, v);
    return _mm_and_ps(mul(v, inverseSqrt(l2)), _mm_cmpgt_ps(l2, zero()));
}
PC_INLINE float largest3(Vec v)
{
    const Vec a = absolute(v);
    return first(_mm_max_ps(_mm_max_ps(a, lane<1>(a)), lane<2>(a)));
}
PC_INLINE Mat4 transposed3(const Mat4& m)                        /* the axes' transpose, no position */
{
    Vec x = w0(m.x), y = w0(m.y), z = w0(m.z), w = zero();
    _MM_TRANSPOSE4_PS(x, y, z, w);
    return Mat4{x, y, z, _mm_setr_ps(0, 0, 0, 1)};
}
PC_INLINE bool nothing3(Vec v) { return (_mm_movemask_ps(_mm_cmpeq_ps(v, zero())) & 7) == 7; }
/* 0x4F4190: x into [0, range) */
PC_INLINE float wrapped(float x, float range)
{
    const float r = exact_fmodf(x, range);
    return r >= 0.0f ? r : r + range;
}
PC_INLINE float wrapSigned(float a)                              /* 0x4F41C8: an angle into -pi .. pi */
{
    const float pi = 3.14159274f;
    if (!(fabsf(a) > pi) || !__builtin_isfinite(a)) return a;
    return wrapped(a + pi, 6.28318548f) - pi;
}
/* the axis and the angle (-pi .. pi) of a quaternion; the x axis when it turns nothing */
struct AxisAngle { Vec axis; float angle; };
AxisAngle axisAngle(ppu_context* c, Vec q)
{
    const Vec l2 = dot3(q, q);
    c->fpr[1] = (double)first(safeLength3(q));
    c->fpr[2] = (double)first(lane<3>(q));
    atan2_float(c);
    const float half = (float)c->fpr[1];
    const Vec x = _mm_setr_ps(1, 0, 0, 0);
    return AxisAngle{_mm_blendv_ps(x, mul(q, inverseSqrt(l2)), _mm_cmpgt_ps(l2, splat(1e-30f))), wrapSigned(half + half)};
}

/* ==== group 110: the contact records ============================================================================ */
/* The game's weak references: an object lists the places that point to it (its set at +8), so that they become 0 when it goes.
 * 0x4E73F8 / 0x4E7568 written in place (containers.cpp has the same as hooks). */
PC_INLINE Addr refPool() { return load32(load32(kRefPool) - 0x8000); }
PC_INLINE bool refRoom() { return load32(refPool() + 0x20) != 0; }
void refAdd(ppu_context* c, Addr set, Addr place)
{
    if (!load32(set)) { put32(set, place); return; }
    const Addr chunk = load32(set + 4);
    if (chunk) {
        if (!load32(chunk + 4)) { put32(chunk + 4, place); return; }
        if (!load32(chunk)) { put32(chunk, place); return; }
    }
    const Addr pool = refPool(), fresh = load32(pool + 0x20);
    if (!fresh) {                                                /* (the game fills the pool up; no check pass gets here: refRoom) */
        c->gpr[3] = set; c->gpr[4] = place;
        callGame(c, 0x004E73F8, 0x0014A750);
        return;
    }
    put32(pool + 0x3C, load32(pool + 0x3C) + 1);
    put32(pool + 0x20, load32(fresh));
    put32(fresh + 4, 0);
    put32(fresh, 0);
    put32(fresh + 8, place);
    put32(fresh + 0xC, chunk);
    put32(set + 4, fresh);
}
void refRemove(Addr set, Addr place)
{
    const Addr front = load32(set + 4);
    uint32_t last = 0;
    if (front)
        for (uint32_t k = 0; k < 12 && !last; k += 4) { last = load32(front + k); put32(front + k, 0); }
    if (load32(set) == place) put32(set, last);
    else if (last != place) {
        if (!front) return;
        for (Addr k = front; k; k = load32(k + 0xC)) {
            const int at = load32(k) == place ? 0 : load32(k + 4) == place ? 4 : load32(k + 8) == place ? 8 : -1;
            if (at >= 0) { put32(k + (uint32_t)at, last); break; }
        }
    }
    if (!front || load32(front + 8)) return;
    const Addr pool = refPool();
    put32(set + 4, load32(front + 0xC));
    const uint32_t used = load32(pool + 0x3C) - 1;
    const Addr freeChunks = load32(pool + 0x20);
    put32(pool + 0x20, front);
    put32(pool + 0x3C, used);
    put32(front, freeChunks);
}
PC_INLINE void refSet(ppu_context* c, Addr place, Addr object)
{
    const Addr old = load32(place);
    if (old == object) { COUNT(refsKept); return; }
    COUNT(refsSwapped);
    if (old) refRemove(old + 8, place);
    put32(place, object);
    if (object) refAdd(c, object + 8, place);
}

/* 0x14A6A0: a record {entity (a reference), body, part, +0x10 point, +0x20 normal, +0x30 the point in the body's space} from
 * a hit {point, normal, +0x20 distance, +0x24 body, +0x28 part, +0x5C next}; no hit (or a zero one with none after): emptied */
void recordSet(ppu_context* c, Addr record, Addr hit)
{
    COUNT(records);
    if (hit && loadFloat(hit + 0x20) == 0.0f) hit = load32(hit + 0x5C);
    if (!hit) {                                                  /* 0x1499F8 */
        COUNT(cleared);
        if (load32(record)) refSet(c, record, 0);
        put32(record + 4, 0);
        put16(record + 8, 0xFFFF);
        for (uint32_t k = 0x10; k <= 0x30; k += 0x10) putVec(record + k, zero());
        return;
    }
    const Addr body = load32(hit + 0x24);
    refSet(c, record, load32(load32(body + 8) + 0x24));
    put32(record + 4, body);
    put16(record + 8, load16(hit + 0x28));
    const Vec point = loadVec(hit);
    const Mat4 space = loadMat4(load32(body + 0xC));
    putVec(record + 0x10, point);
    putVec(record + 0x20, loadVec(hit + 0x10));
    putVec(record + 0x30, w1(rotate(inverseAxes(space), sub(point, space.pos))));
    nanVecs(kU1ProbesGroup, "contact_record_set", "point, normal, local point", record + 0x10, 3);
}
/* 0x14A9D8: the record at +0x10 for this frame, kept at +0x50 while there is one; else the time it was lost at +0x90 */
void contactUpdate(ppu_context* c, Addr self, int32_t frame, Addr hits)
{
    if ((int32_t)load32(self + 0x94) > frame) return;
    put32(self + 0x94, (uint32_t)frame);
    const Addr record = self + 0x10, kept = self + 0x50, before = load32(record);
    recordSet(c, record, hits ? load32(hits) : 0);
    const Addr now = load32(record);
    if (!now) {
        if (before) {
            const int32_t ticks = (int32_t)load32(kClock + 4), lost = (int32_t)load32(self + 0x90);
            put32(self + 0x90, (uint32_t)(ticks >= lost ? ticks : lost));
        }
        return;
    }
    refSet(c, kept, now);
    put32(kept + 4, load32(record + 4));
    put16(kept + 8, load16(record + 8));
    for (uint32_t k = 0x10; k <= 0x30; k += 0x10) putVec(kept + k, loadVec(record + k));
}
/* 0x1481FC: hits in the order of their entry (+0x20) that overlap (the exit +0x50) become one */
void hitsMerge(Addr hits)
{
    if (!hits) return;
    Addr a = load32(hits);
    if (!a) return;
    for (Addr b = load32(a + 0x5C); b;) {
        const Addr next = load32(b + 0x5C);
        const float end = loadFloat(a + 0x50);
        if (loadFloat(b + 0x20) > end) { a = b; b = next; continue; }
        if (loadFloat(b + 0x50) > end)
            for (uint32_t k = 0x30; k <= 0x50; k += 0x10) putVec(a + k, loadVec(b + k));
        put32(a + 0x5C, next);
        b = next;
    }
}
}   /* namespace */

bool contact_record_set(ppu_context* c)                          /* 0014A6A0 (r3 record, r4 hit or 0) */
{
    if (!refRoom()) return false;
    recordSet(c, argInt(c, 3), argInt(c, 4));
    return true;
}
bool contact_update(ppu_context* c)                              /* 0014A9D8 (r3, r4 frame, r7 hits or 0) */
{
    if (!refRoom()) return false;
    contactUpdate(c, argInt(c, 3), (int32_t)argInt(c, 4), argInt(c, 7));
    return true;
}
bool contact_records(ppu_context* c)                             /* 0014A918 (r3, r4 frame, r7 the hits of the used records or 0) */
{
    const Addr self = argInt(c, 3);
    const int32_t frame = (int32_t)argInt(c, 4);
    Addr hits = argInt(c, 7);
    if (!refRoom()) return false;
    if ((int32_t)load32(self + 0x10) > frame) return true;
    put32(self + 0x10, (uint32_t)frame);
    for (uint32_t i = 0; i < 8; i++) {
        const Addr slot = self + 0x20 + 160 * i;
        if (!load32(slot + 4)) continue;
        recordSet(c, slot + 0x60, hits ? load32(hits) : 0);
        if (hits) hits += 4;
    }
    return true;
}
bool hits_merge(ppu_context* c) { hitsMerge(argInt(c, 3)); return true; }   /* 001481FC (r3 -> the first hit) */
bool attached_item(ppu_context* c)                               /* 0035C614 (r3 entity) -> the item (+0xA0) of its mount, else of its parent */
{
    const Addr e = argInt(c, 3);
    Addr on = load32(e + 0x1E10);
    if (!on || load32(on + 0xA8) == 0xFFFFFFFFu) on = load32(e + 0x1C);
    returnAddr(c, on && load32(on + 0xA8) != 0xFFFFFFFFu ? on + 0xA0 : 0);
    return true;
}
/* 0014AB48 (r3 probe, r4 frame, r5, r6 the query's points, r7 hits or 0, r8, r9): the query's answer is in. Its last part that
 * matters is asked for again (0x48D3F0), the hits merged, the record set; on a change of entity the old one is kept at +0xD0 */
bool contact_probe(ppu_context* c)
{
    const Addr self = argInt(c, 3), points = argInt(c, 6), hits = argInt(c, 7);
    const int32_t frame = (int32_t)argInt(c, 4);
    COUNT(probes);
    if ((int32_t)load32(self + 0x94) > frame) return true;
    const uint64_t r5 = c->gpr[5], r8 = c->gpr[8], r9 = c->gpr[9];
    const Addr record = self + 0x10, before = load32(record);
    KeepLr keep(c);
    StackFrame frameRoom(c, 0x70);
    if (hits && load32(load32(self + 0xC) + 0x1E70) == 2) {
        c->gpr[3] = hits; c->gpr[4] = 0x009B8C38; c->gpr[5] = 0;
        callGame(c, 0x00148140, 0x0014AD88);
    }
    const Vec range = loadVec(self + 0xA0);
    const float from = first(range), to = first(lane<1>(range)), length = to - from;
    c->gpr[3] = load32(self + 0xC) + 0x490;
    c->gpr[4] = points;
    c->gpr[5] = hits;
    returnF(c, length != 0.0f ? to / length : 0.0f);
    nanValue(kU1ProbesGroup, "contact_probe", "the query's length", argF(c, 1));
    callGame(c, 0x0048D3F0, 0x0014AC30);
    if (__builtin_expect(s_check, 0)) {                          /* through the hooks: their checks run */
        c->gpr[3] = hits;
        callGame(c, 0x001481FC, 0x0014AC3C);
        c->gpr[3] = self; c->gpr[4] = wide(frame); c->gpr[5] = (uint32_t)r5; c->gpr[6] = points; c->gpr[7] = hits; c->gpr[8] = wide((int32_t)r8); c->gpr[9] = (uint32_t)r9;
        callGame(c, 0x0014A9D8, 0x0014AC5C);
    } else {
        hitsMerge(hits);
        contactUpdate(c, self, frame, hits);
    }
    const Addr now = load32(record);
    if (now == before) return true;
    refSet(c, self + 0xD0, before);
    c->gpr[3] = self;
    callGame(c, 0x001486F0, 0x0014ACC0);
    const Addr entity = load32(record);
    put32(self + 0xC8, entity ? (uint32_t)(int32_t)(int16_t)load16(load32(load32(entity + 0x14) + 8) + 0x52) : 0xFFFFFFFFu);
    if (load8(self + 0xC1)) { c->gpr[3] = self; callGame(c, 0x0014862C, (uint32_t)keep.lr); }
    return true;
}

/* ==== group 111: bodies ========================================================================================= */
/* A body moves a node: +4 the node, +0x10 / +0x20 its velocity and spin, +0x40 / +0x50 the next ones, +0x60 / +0x70 the next
 * place and rotation (all in the space of the joint the node hangs on). */
namespace {
/* 0x4A6B28: the next velocity, and the place the mean of both leads to */
PC_INLINE void takeVelocity(Addr body, Vec v)
{
    const Node n = Node{load32(body + 4)};
    const Vec both = add(loadVec(body + 0x10), v);
    putVec(body + 0x40, v);
    putVec(body + 0x60, add(n.placeInParent(), mul(both, splat(frameTime() * 0.5f))));
    nanVecs(kU1BodiesGroup, "body_take_velocity", "next place", body + 0x60, 1);
}
/* 0x4A6568: the next spin, and the rotation the mean of both leads to */
PC_INLINE void takeSpin(Addr body, Vec v)
{
    const Node n = Node{load32(body + 4)};
    const Vec both = add(loadVec(body + 0x20), v);
    putVec(body + 0x50, v);
    const Vec turned = nothing3(both) ? n.rotation() : quatMul(quatFromRotationVector(mul(both, splat(frameTime() * 0.5f))), n.rotation());
    putVec(body + 0x70, normalize4(turned));
    nanVecs(kU1BodiesGroup, "body_take_spin", "next rotation", body + 0x70, 1);
}
/* 0x4A66C0: the rotation q (parent space) as the next one, and the spin that gets there in this frame */
void aimRotation(ppu_context* c, Addr body, Vec q)
{
    putVec(body + 0x70, q);
    const Vec conjugate = _mm_xor_ps(Node{load32(body + 4)}.rotation(), _mm_setr_ps(-0.0f, -0.0f, -0.0f, 0.0f));
    const AxisAngle a = axisAngle(c, quatMul(q, conjugate));
    const Vec spin = over(mul(a.axis, splat(a.angle)), frameTime());
    putVec(body + 0x50, largest3(spin) < 1e-4f ? zero() : spin);
    nanVecs(kU1BodiesGroup, "body_aim_rotation", "spin, rotation", body + 0x50, 1);
}
/* a world rotation in the space of the node's joint */
PC_INLINE Vec rotationInParent(const Mat4& intoParent, Vec q) { return _mm_blend_ps(rotate(intoParent, q), q, 8); }
/* 0x4A73F0 */
void aimWorldRotation(ppu_context* c, Addr body, Vec q)
{
    const Addr node = load32(body + 4);
    if (Node{node}.parentJointMatrix()) { COUNT(inSpace); q = rotationInParent(inverseAxes(node_parent_rotation(c, node)), q); }
    else COUNT(freeSpace);
    aimRotation(c, body, q);
}
/* 0x4A6E7C */
void setWorldRotation(ppu_context* c, Addr body, Vec q, Vec spin)
{
    const Addr node = load32(body + 4);
    spin = w0(spin);
    if (Node{node}.parentJointMatrix()) {
        COUNT(inSpace);
        const Mat4 into = transposed3(node_parent_rotation(c, node));
        q = rotationInParent(into, q);
        spin = rotate(into, spin);
    } else COUNT(freeSpace);
    putVec(body + 0x70, q);
    putVec(body + 0x50, spin);
    nanVecs(kU1BodiesGroup, "body_set_rotation", "spin", body + 0x50, 1);
    nanVecs(kU1BodiesGroup, "body_set_rotation", "rotation", body + 0x70, 1);
}
PC_INLINE Vec quatOfMatrixAt(Addr m) { return quat_of_rows(loadVec(m), loadVec(m + 16), loadVec(m + 32)); }

/* 0x35A854: the order an AI target step gets: {entity, 0, 0, 2250, two zero vectors, the entity's +0x350} */
PC_INLINE void stepOrder(Addr at, Addr entity)
{
    store32(at, entity); store32(at + 4, 0); store32(at + 8, 0); storeFloat(at + 0xC, 2250.0f);
    storeVec(at + 0x10, zero()); storeVec(at + 0x20, zero()); storeVec(at + 0x30, loadVec(entity + 0x350));
}
/* 0x30D5B8 with 0x203E18 in place: the handlers of a character (list +0x34, next +0x24), while each lets the next one (1) */
int32_t runHandlers(ppu_context* c, Addr owner, Addr body)
{
    int32_t r = 1;
    for (Addr h = load32(owner + 0x34); h;) {
        COUNT(handlers);
        Method m = method(h, 0x48);
        Addr self = h;
        uint32_t from = 0x0030D618;
        if (m.code == 0x00203E18) {
            const Addr x = load32(h + 0x350);
            self = x ? load32(x + 0xD4) : 0;
            if (!self) { COUNT(handlersEmpty); r = 1; h = load32(h + 0x24); continue; }
            m = method(self, 0x50);
            from = 0x00203E6C;
        }
        c->gpr[3] = self; c->gpr[4] = body;
        call(c, m, from);
        r = (int32_t)c->gpr[3];
        if (r != 1) return r;
        h = load32(h + 0x24);
    }
    return r;
}
void characterStep(ppu_context* c, Addr e, Addr body)
{
    if (load8(e + 0x375) || load32(e + 0x1C)) {                  /* carried, or it hangs on something: it stands still in it */
        COUNT(stepBody);
        if (__builtin_expect(s_check, 0)) {                      /* through the hooks: their checks run */
            c->gpr[3] = body; returnVec(c, zero()); callGame(c, 0x004A6B28, 0x00368858);
            c->gpr[3] = body; returnVec(c, zero()); callGame(c, 0x004A6568, 0x00368868);
        } else {
            takeVelocity(body, zero());
            takeSpin(body, zero());
        }
    } else {
        COUNT(stepAi);
        StackFrame room(c, 0x80);
        if (runHandlers(c, load32(e + 0x378), body) == 1) {
            const Addr order = room.room();
            stepOrder(order, e);
            c->gpr[3] = order; c->gpr[4] = 1; c->gpr[5] = body;
            callGame(c, 0x00367810, 0x003688CC);
        }
    }
    store8(e + 0x338, 0);
}
__thread bool t_around;                                          /* the check runs the game's version of a function that cannot run twice */
struct After { const char* name; uint64_t calls, off; int shown; };
After s_afterTick = {"body_tick (what it leaves)"}, s_afterMove = {"node_move_to (what it leaves)"}, s_afterOrder = {"step order (0x35A854)"};
bool nearF(float a, float b)
{
    if (a != a || b != b) return a != a && b != b;
    return fabsf(a - b) <= 2e-4f * fmaxf(1.0f, fmaxf(fabsf(a), fabsf(b)));
}
void sameVec(After& t, bool* same, Addr at, Vec pc)
{
    alignas(16) float p[4], g[4];
    _mm_store_ps(p, pc); _mm_store_ps(g, loadVec(at));
    for (int k = 0; k < 4; k++)
        if (!nearF(p[k], g[k])) {
            *same = false;
            if (t.shown++ < 12) fprintf(stderr, "[u1-check] %s: %08X game %g, pc %g\n", t.name, at + 4u * (uint32_t)k, g[k], p[k]);
        }
}
}   /* namespace */

bool body_take_velocity(ppu_context* c) { takeVelocity(argInt(c, 3), argVec(c, 2)); return true; }     /* 004A6B28 (r3 body, v2) */
bool body_take_spin(ppu_context* c) { takeSpin(argInt(c, 3), argVec(c, 2)); return true; }             /* 004A6568 (r3 body, v2) */
bool body_at_rest(ppu_context* c)                                /* 004A64AC (r3 body) -> no velocity and no spin worth a tick */
{
    const Addr b = argInt(c, 3);
    bool rest = false;
    if (!load8(b + 0x30)) {
        const Vec v = loadVec(b + 0x10);
        if (first(dot3(v, v)) < 0.000625000044f) { const Vec s = loadVec(b + 0x20); rest = first(dot3(s, s)) < 6.24999941e-10f; }
    }
    if (rest) COUNT(rest);
    returnInt(c, rest);
    return true;
}
bool body_aim_place(ppu_context* c)                              /* 004A6C64 (r3 body, v2 the next place, parent space) */
{
    const Addr b = argInt(c, 3);
    const Vec to = argVec(c, 2);
    const Vec v = over(sub(to, Node{load32(b + 4)}.placeInParent()), frameTime());
    putVec(b + 0x60, to);
    putVec(b + 0x40, largest3(v) < 1e-4f ? zero() : v);
    nanVecs(kU1BodiesGroup, "body_aim_place", "velocity", b + 0x40, 1);
    return true;
}
bool body_set_world(ppu_context* c)                              /* 004A8590 (r3 body, v2 place, v3 velocity, both in the world) */
{
    const Addr b = argInt(c, 3);
    Vec place = argVec(c, 2), velocity = argVec(c, 3);
    if (const Addr joint = Node{load32(b + 4)}.parentJointMatrix()) {
        COUNT(inSpace);
        const Mat4 parent = loadMat4(joint), into = inverseAxes(parent);
        place = rotate(into, sub(place, parent.pos));
        velocity = rotate(into, velocity);
    } else COUNT(freeSpace);
    putVec(b + 0x60, w1(place));
    putVec(b + 0x40, w0(velocity));
    nanVecs(kU1BodiesGroup, "body_set_world", "place", b + 0x60, 1);
    nanVecs(kU1BodiesGroup, "body_set_world", "velocity", b + 0x40, 1);
    return true;
}
bool body_set_rotation(ppu_context* c)                           /* 004A6E7C (r3 body, v2 rotation, v3 spin, both in the world) */
{
    KeepLr keep(c);
    setWorldRotation(c, argInt(c, 3), argVec(c, 2), argVec(c, 3));
    return true;
}
bool body_set_matrix(ppu_context* c)                             /* 004A6FE8 (r3 body, r4 matrix, v2 spin) */
{
    KeepLr keep(c);
    setWorldRotation(c, argInt(c, 3), quatOfMatrixAt(argInt(c, 4)), argVec(c, 2));
    return true;
}
bool body_aim_rotation(ppu_context* c)                           /* 004A73F0 (r3 body, v2 the next rotation in the world) */
{
    KeepLr keep(c);
    aimWorldRotation(c, argInt(c, 3), argVec(c, 2));
    return true;
}
bool body_aim_matrix(ppu_context* c)                             /* 004A757C (r3 body, r4 matrix) */
{
    KeepLr keep(c);
    aimWorldRotation(c, argInt(c, 3), quatOfMatrixAt(argInt(c, 4)));
    return true;
}
bool character_step(ppu_context* c)                              /* 00368804 (r3 character, r4 body): a body's step (vt+0x88) */
{
    KeepLr keep(c);
    characterStep(c, argInt(c, 3), argInt(c, 4));
    return true;
}
bool pose_submit(ppu_context* c)                                 /* 001DA560 (r3, r4 body): the AI's step with its own goal */
{
    const Addr self = argInt(c, 3), body = argInt(c, 4);
    KeepLr keep(c);
    StackFrame room(c, 0x80);
    const Addr order = room.room(), entity = load32(self + 0x74);
    if (__builtin_expect(s_check, 0)) {
        c->gpr[3] = order; c->gpr[4] = entity;
        callGame(c, 0x0035A854, 0x001DA598);
        uint8_t game[64];
        memcpy(game, vm_base + order, 64);
        stepOrder(order, entity);
        s_afterOrder.calls++;
        if (memcmp(game, vm_base + order, 64)) s_afterOrder.off++;
    } else stepOrder(order, entity);
    if (load32(self + 0x78C) - 2 <= 2) storeVec(order + 0x10, loadVec(self + 0x750));
    c->gpr[3] = order;
    c->gpr[4] = load8(load32(self + 0x784) + 0x97);
    c->gpr[5] = body;
    callGame(c, 0x00367810, 0x001DA5D0);
    return true;
}
/* 004A63A0 (r3 body): its frame: the node says how it moves (vt+0x88), then the next velocity, spin, place and rotation are
 * taken over */
bool body_tick(ppu_context* c)
{
    const Addr b = argInt(c, 3);
    KeepLr keep(c);
    if (__builtin_expect(s_check, 0)) {
        if (t_around) { t_around = false; return false; }
        t_around = true;
        callGame(c, 0x004A63A0, (uint32_t)keep.lr);
        t_around = false;
        const Node n = Node{load32(b + 4)};
        bool same = true;
        s_afterTick.calls++;
        sameVec(s_afterTick, &same, b + 0x10, loadVec(b + 0x40));
        sameVec(s_afterTick, &same, b + 0x20, loadVec(b + 0x50));
        sameVec(s_afterTick, &same, n.at + 0x90, sub(loadVec(b + 0x60), loadVec(n.pivotData() + 0x80)));
        sameVec(s_afterTick, &same, n.at + 0x80, loadVec(b + 0x70));
        if (!same) s_afterTick.off++;
        return true;
    }
    COUNT(ticks);
    const Addr node = load32(b + 4);
    const Method step = method(node, 0x88);
    if (step.code == 0x00368804) characterStep(c, node, b);
    else {
        c->gpr[3] = node; c->gpr[4] = b;
        /* an entity's and a free body's step are PC code (scene_nodes.cpp, group 0): called as functions */
        if (step.code == 0x00325804 && groupOn(0)) entity_step_body(c);
        else if (step.code == 0x004A9494 && groupOn(0)) body_step_free(c);
        else call(c, step, 0x004A63DC);
    }
    const Node n = Node{load32(b + 4)};
    storeVec(b + 0x10, loadVec(b + 0x40));
    storeVec(b + 0x20, loadVec(b + 0x50));
    storeVec(n.at + 0x90, sub(loadVec(b + 0x60), loadVec(n.pivotData() + 0x80)));
    storeVec(n.at + 0x80, loadVec(b + 0x70));
    nanVecs(kU1BodiesGroup, "body_tick", "velocity", b + 0x10, 1);
    nanVecs(kU1BodiesGroup, "body_tick", "spin", b + 0x20, 1);
    nanVecs(kU1BodiesGroup, "body_tick", "node rotation, place", n.at + 0x80, 2);
    return true;
}

/* ==== group 112: math =========================================================================================== */
/* 004EDA14 (v2 from, v3 to, v4 center + radius, r9 -> the two fractions): does the segment cross the sphere? */
bool ray_sphere(ppu_context* c)
{
    const Vec from = argVec(c, 2), way = sub(argVec(c, 3), from), sphere = argVec(c, 4), off = sub(from, sphere);
    const Addr out = argInt(c, 9);
    const float radius = first(lane<3>(sphere)), a = first(dot3(way, way)), b = first(dot3(way, off)), k = first(dot3(off, off)) - radius * radius;
    if (a < 1e-4f) { putF(out, 0.0f); putF(out + 4, 1.0f); returnInt(c, k < 0.0f); return true; }
    const float d = b * b - a * k, root = d > 1.17549435e-38f ? sqrtf(d) : 0.0f, inv = 1.0f / a;
    const Vec t = _mm_max_ps(_mm_min_ps(mul(_mm_setr_ps(-root - b, root - b, 0, 0), splat(inv)), one()), zero());
    const float t0 = first(t), t1 = first(lane<1>(t));
    putF(out, t0);
    putF(out + 4, t1);
    returnInt(c, d >= 0.0f && t0 != t1);
    return true;
}
namespace {
struct Arc { int32_t i; float t, offset, length; };
/* 0x4DD31C + 0x4DD3C0's search (knots at [S] + [[S]+0x18], their count [[S]+8], the last segment used S+0x3C) */
bool arcFind(Addr S, float t, Arc* o)
{
    const Addr H = load32(S), knots = H + load32(H + 0x18);
    const int32_t count = (int32_t)load32(H + 8);
    int32_t i = (int32_t)load32(S + 0x3C);
    if (count < 2 || i < 0 || i >= count || !__builtin_isfinite(t)) return false;      /* (left to the game) */
    const float lo = loadFloat(knots), hi = loadFloat(knots + 4u * (uint32_t)count - 4);
    if (load8(H + 4)) {                                          /* closed: around */
        if (lo > t || !(hi >= t)) {
            if (!(hi > lo)) return false;
            t = lo + wrapped(t - lo, hi - lo);
        }
    } else if (lo > t) t = lo;
    else if (!(hi - t >= 0.0f)) t = hi;
    const float here = loadFloat(knots + 4u * (uint32_t)i);
    if (t > here) {
        if (i < count - 1) for (int32_t n = count - 1 - i;;) { i++; if (--n == 0 || t < loadFloat(knots + 4u * (uint32_t)i)) break; }
        i--;
    } else if (i > 0 && t < here)
        for (int32_t n = i;;) { i--; if (--n == 0 || loadFloat(knots + 4u * (uint32_t)i) <= t) break; }
    if (i < 0) return false;
    const float knot = loadFloat(knots + 4u * (uint32_t)i);
    o->i = i; o->t = t; o->offset = t - knot; o->length = loadFloat(knots + 4u * (uint32_t)i + 4) - knot;
    return true;
}
}   /* namespace */
bool arc_segment(ppu_context* c)                                 /* 004DD3C0 (r3 spline, f1 t, r5 -> t - knot, r6 -> length) -> the segment */
{
    const Addr S = argInt(c, 3), offset = argInt(c, 5), length = argInt(c, 6);
    Arc a;
    if (!arcFind(S, argF(c, 1), &a)) return false;
    if (offset) putF(offset, a.offset);
    if (length) putF(length, a.length);
    put32(S + 0x3C, (uint32_t)a.i);
    returnF(c, a.t);
    returnInt(c, a.i);
    return true;
}
bool arc_point(ppu_context* c)                                   /* 004DD94C (r3 spline, f1 t, r5 -> point or 0, r6 -> tangent or 0): lines; curves are the game's */
{
    const Addr S = argInt(c, 3), point = argInt(c, 5), tangent = argInt(c, 6), H = load32(S);
    Arc a;
    if (load32(H) != 0 || !arcFind(S, argF(c, 1), &a)) return false;
    put32(S + 0x3C, (uint32_t)a.i);
    const Mat4 m = loadMat4(load32(S + 4));
    const Addr points = load32(S) + load32(H + 0xC) + 16u * (uint32_t)a.i;
    const Vec p0 = loadVec(points), p1 = loadVec(points + 16);
    if (point) {
        const float u = a.length != 0.0f ? a.offset / a.length : 0.0f;
        putVec(point, transform(m, mulAdd(p1, splat(u), mul(p0, splat(1.0f - u)))));
        nanVecs(kU1MathGroup, "arc_point", "point", point, 1);
    }
    if (tangent) {
        putVec(tangent, unitOrZero(rotate(m, sub(p1, p0))));
        nanVecs(kU1MathGroup, "arc_point", "tangent", tangent, 1);
    }
    returnInt(c, a.i);
    return true;
}
namespace {
/* 0x295760: a world vector through a rigid body's inverse inertia (its node's axes; +0 -> the tensor at +0x60, +0x2C the mass) */
Vec forceResponse(Addr self, Vec v)
{
    const Mat4 m = loadMat4(load32(self + 0x24) + 0xB0), r = orthonormalize(m), into = transposed3(r);
    const float lx = first(safeLength3(m.x)), ly = first(safeLength3(m.y)), lz = first(safeLength3(m.z));
    const float big = fmaxf(lx, fmaxf(ly, lz)), scale = big * big * lx * ly * lz, mass = loadFloat(self + 0x2C);
    if (!(scale != 0.0f) || mass == 0.0f) return zero();         /* (the game makes a NaN) */
    const Addr tensor = load32(self) + 0x60;
    const Mat4 t = Mat4{loadVec(tensor), loadVec(tensor + 16), loadVec(tensor + 32), zero()};
    const Vec local = w0(mul(rotate(t, rotate(into, w0(v))), splat(1.0f / mass)));
    return mul(rotate(r, local), splat(1.0f / scale));
}
}   /* namespace */
bool force_response(ppu_context* c)                              /* 00295760 (r3, v2) -> v2 */
{
    const Vec r = forceResponse(argInt(c, 3), argVec(c, 2));
    returnVec(c, r);
    nanVec(kU1MathGroup, "force_response", "spin", r);
    return true;
}
bool force_at_point(ppu_context* c)                              /* 00295A5C (r3, v2 point, v3 force) -> v2: the spin it gives */
{
    const Addr self = argInt(c, 3);
    Vec r = zero();
    if (!load8(self + 0x22)) {
        const Node n = Node{load32(self + 0x24)};
        const Addr joint = n.parentJointMatrix();
        const Vec place = n.placeInParent(), at = joint ? transform(loadMat4(joint), place) : place;
        r = forceResponse(self, cross(sub(argVec(c, 2), at), argVec(c, 3)));
    }
    returnVec(c, r);
    nanVec(kU1MathGroup, "force_at_point", "spin", r);
    return true;
}
bool matrix_axis_angle(ppu_context* c)                           /* 004EA234 (r3 matrix, r4 -> angle, r5 -> axis) */
{
    const Addr m = argInt(c, 3), angle = argInt(c, 4), axis = argInt(c, 5);
    const AxisAngle a = axisAngle(c, quat_of_rows(w0(loadVec(m)), w0(loadVec(m + 16)), w0(loadVec(m + 32))));
    putVec(axis, a.axis);
    putF(angle, a.angle);
    nanVecs(kU1MathGroup, "matrix_axis_angle", "axis", axis, 1);
    nanFloats(kU1MathGroup, "matrix_axis_angle", "angle", angle, 1);
    return true;
}
bool matrix_from_euler(ppu_context* c)                           /* 004EA860 (r3 -> matrix, v2 angles about x, y, z) */
{
    const Addr out = argInt(c, 3);
    const Vec a = argVec(c, 2);
    putMat4(out, rotationScale(quat_of_euler(first(a), first(lane<1>(a)), first(lane<2>(a)), 0), one()));
    nanVecs(kU1MathGroup, "matrix_from_euler", "matrix", out, 4);
    returnAddr(c, out);
    return true;
}
bool matrix_delta(ppu_context* c)                                /* 004EAB00 (r3 ->, r4 from, r5 to): the rotation that turns from into to */
{
    const Addr out = argInt(c, 3);
    const Mat4 back = transposed3(loadMat4(argInt(c, 4))), to = loadMat4(argInt(c, 5));
    putMat4(out, Mat4{rotate(to, back.x), rotate(to, back.y), rotate(to, back.z), to.pos});
    nanVecs(kU1MathGroup, "matrix_delta", "matrix", out, 4);
    returnAddr(c, out);
    return true;
}
bool vector_between(ppu_context* c)                              /* 004ABCC0 (r3 from or 0, r4 to or 0, v2) -> v2 */
{
    const Addr from = argInt(c, 3), to = argInt(c, 4);
    Vec v = argVec(c, 2);
    if (from) v = rotate(loadMat4(from), v);
    if (to) v = rotate(inverseAxes(loadMat4(to)), v);
    returnVec(c, v);
    nanVec(kU1MathGroup, "vector_between", "vector", v);
    return true;
}
bool node_move_to(ppu_context* c)                                /* 004ABDFC (r3 node, v2 its place in the world), then the node's vt+0x5C */
{
    const Node n = Node{argInt(c, 3)};
    const Vec to = argVec(c, 2);
    const Addr joint = n.parentJointMatrix();
    KeepLr keep(c);
    if (__builtin_expect(s_check, 0) && t_around) { t_around = false; return false; }
    Vec move;
    if (joint) {
        const Mat4 parent = loadMat4(joint);
        move = rotate(inverseAxes(parent), sub(to, transform(parent, n.placeInParent())));
    } else move = w0(sub(to, n.placeInParent()));
    const Vec offset = add(n.offset(), move);
    nanVec(kU1MathGroup, "node_move_to", "offset", offset);
    if (__builtin_expect(s_check, 0)) {
        t_around = true;
        callGame(c, 0x004ABDFC, (uint32_t)keep.lr);
        t_around = false;
        bool same = true;
        s_afterMove.calls++;
        sameVec(s_afterMove, &same, n.at + 0x90, offset);
        if (!same) s_afterMove.off++;
        return true;
    }
    storeVec(n.at + 0x90, offset);
    c->gpr[3] = n.at;
    call(c, method(n.at, 0x5C), 0x004ABF30);
    return true;
}

/* ==== group 113: job arguments ================================================================================== */
/* A job's argument list L: +0 halfwords (+4 their count), +0x10 pieces {bytes, address} (+0x14 their count, +0x1C their room),
 * +0x20 where the next piece goes in the job's memory; +0x24 / +0x34 the pieces it writes. */
namespace {
PC_INLINE void half(Addr L, uint32_t v)
{
    const uint32_t n = load32(L + 4);
    put16(load32(L) + 2 * n, v);
    put32(L + 4, n + 1);
}
PC_INLINE bool pieceRoom(Addr pieces, uint32_t n) { return (int32_t)(load32(pieces + 4) + n) <= (int32_t)load32(pieces + 0xC); }
PC_INLINE void piece(Addr L, Addr pieces, uint32_t bytes, Addr at)
{
    half(L, load32(pieces + 0x10));                              /* where it will be */
    put32(pieces + 0x10, load32(pieces + 0x10) + bytes);
    const uint32_t n = load32(pieces + 4);
    const Addr e = load32(pieces) + 8 * n;
    put32(e, bytes);
    put32(e + 4, at);
    put32(pieces + 4, n + 1);
}
}   /* namespace */
bool pose_job_args(ppu_context* c)                               /* 0003686C (r3 cloth, r4 list) -> 1 */
{
    const Addr self = argInt(c, 3), L = argInt(c, 4), in = L + 0x10, out = L + 0x24;
    if (!pieceRoom(in, 4) || !pieceRoom(out, 1)) return false;
    /* 0x36580: the node's matrix is kept; a jump of more than 1800 a second (or no frame yet) carries the particles: the game's */
    const Addr world = load32(self + 0x80) + 0xB0, kept = self + 0x90;
    const float dt = frameTime();
    if ((int32_t)load32(kClock + 4) <= (int32_t)load32(0x00A2A100)) { COUNT(poseLeft); return false; }
    const Vec moved = sub(loadVec(world + 0x30), loadVec(kept + 0x30));
    if (!(dt * dt * 3240000.0f > first(dot3(moved, moved)))) { COUNT(poseLeft); return false; }
    COUNT(poseArgs);
    if (memcmp(vm_base + kept, vm_base + world, 64)) putMat4(kept, loadMat4(world));
    else COUNT(poseSame);
    putF(self + 0x64, dt);
    const Addr shape = load32(self + 0x14);
    piece(L, in, load32(shape + 0x54), load32(shape + 0x58));
    piece(L, in, 0x40, self + 0x30);
    piece(L, in, load32(self + 0x74) * 80, load32(self + 0x70));
    const uint32_t bytes = load32(self + 0x84);
    const Addr particles = load32(self + 0x88);
    piece(L, in, bytes, particles);
    piece(L, out, bytes, particles);
    returnInt(c, 1);
    return true;
}
bool array_job_args(ppu_context* c)                              /* 00033FF0 (r3, r4 list) -> 1: two arrays of vectors */
{
    const Addr self = argInt(c, 3), L = argInt(c, 4), in = L + 0x10;
    if (!pieceRoom(in, 2)) return false;
    COUNT(arrays);
    const Addr array[2] = {load32(self + 0x14) + 0x18, self + 0x24};
    for (Addr a : array) {
        const uint32_t n = load32(a + 4);
        half(L, n);
        if (n) piece(L, in, n * 16, load32(a));
    }
    returnInt(c, 1);
    return true;
}
bool id_job_args(ppu_context* c)                                 /* 00035648 (r3, r4 list) -> 1: a character's two ids, or zeros */
{
    const Addr self = argInt(c, 3), L = argInt(c, 4), object = load32(self + 0x1C);
    uint32_t a = 0, b = 0;
    COUNT(ids);
    if (object) {
        KeepLr keep(c);
        const int32_t kind = (int32_t)load32(object_type(c, object, 0x00035694) + 4);
        if (kind > 7 && kind <= 12) {
            const Addr p = object + 0x750;
            if ((int32_t)load32(p + 0x88) >= (int32_t)load32(kClock + 4)) a = load32(p + 0x80);     /* 0x2C0C4: still valid */
            b = load32(p + 0x7C);
        }
    }
    half(L, a >> 16); half(L, a); half(L, b >> 16); half(L, b);
    returnInt(c, 1);
    return true;
}

/* ==== group 114: script objects ================================================================================= */
namespace { const Addr kScript = 0x009AA958; }
/* 001081B8 (r3 script, r4 its new state): from idle (0, 1, 7 and up) to run now (1), wait for the next pass (2, 3) or a plain
 * state; the rest (it leaves a list, it ends) is the game's */
bool script_state(ppu_context* c)
{
    const Addr S = argInt(c, 3);
    const uint32_t to = argInt(c, 4), from = load32(S + 0x6C);
    COUNT(states);
    if (from == to) return true;
    if ((from >= 2 && from <= 6) || to == 7) { COUNT(statesLeft); return false; }
    const int32_t users = (int32_t)load32(S);
    if (to == 1) {
        COUNT(statesRun);
        KeepLr keep(c);
        store32(S, (uint32_t)(users + 1));
        store32(S + 0x6C, 1);
        c->gpr[3] = S;
        { StackFrame room(c, 0x40); callGame(c, 0x00104718, 0x00108584); }
        const uint32_t left = load32(S) - 1;
        store32(S, left);
        if (left == 0) {                                         /* nobody holds it any more: destroyed, its memory to the free list */
            c->gpr[3] = S;
            { StackFrame room(c, 0x40); callGame(c, 0x00102B50, 0x001082E8); }
            const Addr pool = load32(kScript - 0x7FB4), next = load32(pool + 0x20), used = load32(pool + 0x3C);
            store32(pool + 0x20, S);
            store32(S, next);
            store32(pool + 0x3C, used - 1);
        }
        return true;
    }
    if (users == 0) { COUNT(statesLeft); return false; }
    if (to == 2 || to == 3) {
        const Addr lists = load32(kScript - 0x7FFC), head = load32(lists + 0x24);
        if (!head) { COUNT(statesLeft); return false; }
        put32(head + 0x90, S);
        put32(S + 0x94, head);
        put32(lists + 0x24, S);
    }
    if (to >= 2 && to <= 6) put32(S, (uint32_t)(users + 1));     /* (waiting counts as a user) */
    put32(S + 0x6C, to);
    return true;
}
/* 00109010 (r3 script, r4 wait): 0x1081B8 to run now (1) or wait (2); once it has ended, its stream starts over */
bool script_state_from_bool(ppu_context* c)
{
    const Addr S = argInt(c, 3);
    KeepLr keep(c);
    c->gpr[4] = argInt(c, 4) ? 2 : 1;
    callGame(c, 0x001081B8, 0x00109048);
    if (load32(S + 0x6C) != 7) return true;
    c->gpr[3] = S + 0x14; c->gpr[4] = 0; c->gpr[5] = 0; c->gpr[6] = 0;
    callGame(c, 0x00101C60, (uint32_t)keep.lr);
    return true;
}
/* 00101C60 (r3 stream {data, +4 length, +0xC room, +0x10 .. +0x18 its places}, r4 read place, r5 what stays, r6 end) */
bool stream_window(ppu_context* c)
{
    const Addr S = argInt(c, 3);
    const uint32_t data = load32(S), end = data + argInt(c, 6);
    const int32_t cut = (int32_t)(load32(S + 0x14) - data - argInt(c, 5)), length = (int32_t)(end - data);
    if (cut > 0 && t_logOn) return false;                        /* (0x33B614 takes list entries out: not twice) */
    if (cut <= 0 && (int32_t)load32(S + 4) < length && (int32_t)load32(S + 0xC) < length) return false;     /* it grows */
    COUNT(windows);
    put32(S + 0x18, end);
    put32(S + 0x10, data + argInt(c, 4));
    if (cut > 0) {
        KeepLr keep(c);
        StackFrame room(c, 0x40);
        c->gpr[3] = S; c->gpr[4] = wide(cut);
        callGame(c, 0x00101C1C, 0x00101CB8);
        c->gpr[3] = S; c->gpr[4] = wide((int32_t)(load32(S + 0x18) - load32(S)));
        callGame(c, 0x00665DE0, 0x00101CD0);
        return true;
    }
    put32(S + 4, (uint32_t)length);
    return true;
}
bool stream_reserve(ppu_context* c)                              /* 00101D48 (r3 stream, r4 bytes, r5 alignment) */
{
    const Addr S = argInt(c, 3);
    const uint32_t bytes = argInt(c, 4), align = argInt(c, 5), data = load32(S);
    if (!bytes) return true;
    const uint32_t at = (align + (load32(S + 0x14) - data) - 1) & (0u - align), length = at + bytes;
    if ((int32_t)load32(S + 0xC) < (int32_t)length || load32(S + 0x1C) != data) { COUNT(reservesLeft); return false; }   /* it moves */
    COUNT(reserves);
    put32(S + 4, length);
    put32(S + 0x14, data + at);
    put32(S + 0x18, data + at + bytes);
    put32(S + 0x10, data + at);
    return true;
}
bool stream_deltas(ppu_context* c)                               /* 00100D7C (r3 stream, r4 / r5 / r6 -> its three places from the start) */
{
    const Addr S = argInt(c, 3);
    const uint32_t data = load32(S), end = load32(S + 0x18), read = load32(S + 0x10), top = load32(S + 0x14);
    put32(argInt(c, 4), read - data);
    put32(argInt(c, 5), top - data);
    put32(argInt(c, 6), end - data);
    return true;
}
bool timer_action(ppu_context* c)                                /* 0003748C (r3 timer): the callable kept at +0x24 */
{
    const Addr callable = argInt(c, 3) + 0x24, code = load32(load32(callable) + 8);
    KeepLr keep(c);
    c->gpr[3] = callable;
    call(c, Method{load32(code), load32(code + 4)}, 0x000374C0);
    return true;
}

/* ==== the check ================================================================================================= */
namespace {
enum { kInt = 1, kFloat = 2, kVec = 4 };
struct Stat { const char* name; uint32_t kind; uint64_t calls, compared, words, left, gameNan, off; int shown; };
void runChecked(Stat& t, bool (*pc)(ppu_context*), ppu_context* c, ppu_hook_body body)
{
    t.calls++;
    const ppu_context entry = *c;
    s_log.n = 0; s_log.overflow = false;
    t_logOn = true;
    const bool taken = pc(c);
    t_logOn = false;
    const uint64_t r3 = c->gpr[3];
    const float f1 = (float)c->fpr[1];
    const Vec v2 = argVec(c, 2);
    for (uint32_t i = s_log.n; i-- > 0;) store32(s_log.at[i], s_log.before[i]);
    *c = entry;
    runBody(c, body);
    if (!taken || s_log.overflow) { t.left++; return; }
    t.compared++;
    bool same = true, gameNan = false;
    if ((t.kind & kInt) && (int32_t)r3 != (int32_t)c->gpr[3]) same = false;
    if ((t.kind & kFloat) && !nearF(f1, (float)c->fpr[1])) same = false;
    if (t.kind & kVec) {
        float p[4], g[4];
        _mm_storeu_ps(p, v2); _mm_storeu_ps(g, argVec(c, 2));
        for (int k = 0; k < 4; k++) if (!nearF(p[k], g[k])) { if (g[k] != g[k]) gameNan = true; else same = false; }
        if (!same && t.shown < 12) fprintf(stderr, "[u1-check] %s: v2 game %g %g %g %g, pc %g %g %g %g\n", t.name, g[0], g[1], g[2], g[3], p[0], p[1], p[2], p[3]);
    }
    for (uint32_t i = 0; i < s_log.n; i++) {
        bool later = false;
        for (uint32_t j = i + 1; j < s_log.n && !later; j++) later = s_log.at[j] == s_log.at[i];
        if (later) continue;
        t.words++;
        const uint32_t g = load32(s_log.at[i]), p = s_log.after[i];
        if (g == p) continue;
        float gf, pf;
        memcpy(&gf, &g, 4); memcpy(&pf, &p, 4);
        if (s_log.isFloat[i] && nearF(gf, pf)) continue;
        if (s_log.isFloat[i] && gf != gf && __builtin_isfinite(pf)) { gameNan = true; continue; }
        same = false;
        if (t.shown < 12) { t.shown++; fprintf(stderr, "[u1-check] %s(%08X, %08X): word %08X game %08X (%g), pc %08X (%g)\n", t.name, (uint32_t)entry.gpr[3], (uint32_t)entry.gpr[4], s_log.at[i], g, gf, p, pf); }
    }
    if (gameNan) t.gameNan++;
    if (!same) {
        t.off++;
        if (t.shown++ < 12) fprintf(stderr, "[u1-check] %s(%08X, %08X): r3 game %d pc %d, f1 game %g pc %g\n", t.name, (uint32_t)entry.gpr[3], (uint32_t)entry.gpr[4], (int32_t)c->gpr[3], (int32_t)r3, c->fpr[1], f1);
    }
}
enum {
#define X(f) k_##f,
    U1_FUNCTIONS(X)
#undef X
    kStats
};
Stat s_stat[kStats] = {
#define X(f) {#f},
    U1_FUNCTIONS(X)
#undef X
};
}   /* namespace */
#define X(f) void f##_check(ppu_context* c, ppu_hook_body b) { \
    if (k_##f == k_script_state && argInt(c, 4) == 1) { s_stat[k_##f].calls++; s_stat[k_##f].left++; if (!script_state(c)) runBody(c, b); return; }   /* (it runs the script: not twice) */ \
    runChecked(s_stat[k_##f], f, c, b); }
U1_FUNCTIONS(X)
#undef X

bool u1_checked() { return s_check; }
void u1_install(bool check, bool count)
{
    s_check = check;
    s_count = check || count;
    static const uint8_t ints[] = {k_attached_item, k_body_at_rest, k_ray_sphere, k_arc_segment, k_arc_point, k_matrix_from_euler, k_matrix_delta, k_pose_job_args, k_array_job_args, k_id_job_args};
    for (uint8_t k : ints) s_stat[k].kind |= kInt;
    s_stat[k_arc_segment].kind |= kFloat;
    s_stat[k_force_response].kind = s_stat[k_force_at_point].kind = s_stat[k_vector_between].kind = kVec;
}
void u1_check_report()
{
    if (!s_check) return;
    for (const Stat& t : s_stat)
        if (t.calls) fprintf(stderr, "[u1-check] %-20s %llu calls, %llu compared (%llu words), %llu left to the game, %llu with the game's NaN, %llu not the same\n", t.name, (unsigned long long)t.calls,
                             (unsigned long long)t.compared, (unsigned long long)t.words, (unsigned long long)t.left, (unsigned long long)t.gameNan, (unsigned long long)t.off);
    const After* const after[] = {&s_afterTick, &s_afterMove, &s_afterOrder};      /* (no std::initializer_list in the module) */
    for (const After* t : after)
        fprintf(stderr, "[u1-check] %-30s %llu calls, %llu not the same\n", t->name, (unsigned long long)t->calls, (unsigned long long)t->off);
    u1_report();
}
void u1_report()
{
    if (!s_count) return;
#define N(x) (unsigned long long)s_n.x
    fprintf(stderr, "[u1] probes %llu, records %llu (%llu emptied), references %llu kept %llu swapped\n", N(probes), N(records), N(cleared), N(refsKept), N(refsSwapped));
    fprintf(stderr, "[u1] body ticks %llu, at rest %llu, character steps %llu still + %llu AI, handlers %llu (%llu empty); aims without a joint %llu, with %llu\n", N(ticks), N(rest), N(stepBody), N(stepAi), N(handlers),
            N(handlersEmpty), N(freeSpace), N(inSpace));
    fprintf(stderr, "[u1] job arguments: cloth %llu (%llu with an unmoved matrix, %llu left), arrays %llu, ids %llu; script states %llu (%llu run, %llu left), windows %llu, reserves %llu (%llu left)\n", N(poseArgs), N(poseSame),
            N(poseLeft), N(arrays), N(ids), N(states), N(statesRun), N(statesLeft), N(windows), N(reserves), N(reservesLeft));
#undef N
}

}   /* namespace game */
