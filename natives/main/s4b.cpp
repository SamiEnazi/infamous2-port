/* S4b, the player + camera + input system, as PC code (native/s4b, 2026-12-22; work/maps/main-thread-systems-plan.md §6).
 *
 * Group 90 PS3_PC_S4BSPLINE (the splines under the camera / aim code: 95 / 18 / 91 calls of the parameter clamp a frame,
 * 50 / 9 / 48 of the segment search and of the value on crowd / flight / fight):
 *   0x4DD0F4 spline_clamp_param(S, f1 t): a spline's header H = [S] has a byte +4 (0: clamp the parameter to the first and
 *     last knot, the knots at [S+8], their count at [H+8]; else: a loop, t in [0, last knot] stays, outside it the game
 *     wraps it with 0x4F4190). Here: the clamp and the "in range" answer on the PC; a wrap is the game's.
 *   0x4DD188 spline_find_segment(S, f1 t, r5, r6): the clamped t, the segment (a cached index [S+0x3C], searched from there
 *     up or down: the game's walk step by step, kept so every answer is the same), t - knot at [r5], the knot's length at
 *     [r6], the index stored. Here: one PC function, the clamp inline (a wrap: a game call), no stack frame.
 *   0x4DE02C spline_value(S, f1 t): the linear kind: (1-u) v[i] + u v[i+1]; another kind: the game's.
 *   0x4ECA60 polar_vector(f1 angle, f2 a, f3 b) -> v2 {a cos, a sin, b, b}: the scalar sine and cosine of 0x4F3B5C direct.
 * Group 92 PS3_PC_S4BRAY 0x67A1A4 bvh_ray_intersect_recursive(tree, query, node): the player's aim rays (29 / 1 / 7 calls a frame)
 *   against a BSP tree of planes ({u16 plane, s16 front, s16 back} nodes, 16-byte planes): each plane is turned by the query's
 *   matrix, normalised, and its distance to the query's point against +- the radius sends the ray to one side or both;
 *   0 outside / 1 inside / 2 crossing, and for a crossing a record {plane, front, back} in the hit list [query+0]
 *   (count +0xA, room +0x14). Here: the walk with the constants and the query's rows read once for the whole recursion.
 * Group 93 PS3_PC_S4BTICK the per-entity ticks that mostly have nothing to do (52 / 10 / 37 calls a frame each): 0x360F90
 *   update_script_timers (nothing is running when [entity+0x1380] = -14400: the game's body only saves and restores registers)
 *   and 0x367554 update_emitter_slots (nothing when the byte +0xC and the word +4 are 0). Here: those calls end at once;
 *   any other is the game's.
 * Group 91 PS3_PC_S4BANIM 0x220B8 set_anim_time_all(owner, f1 time, f2 rate): for every clip node of the owner's list, the
 *   time stamps, the due time and the changed-bit in the owner's mask.
 *
 * Check (PS3_PC_MAIN1_CHECK=1 or PS3_PC_S4B_CHECK=1), lines "[s4b-check]": the PC version runs first and every word it
 * writes is logged (addresses, old and new value) and taken back; then the game's runs on the same input and the
 * result registers and every logged word are compared (floats within 2e-4). Calls the PC version leaves to the game are
 * counted. Same output, not same bytes: a fused multiply-add may differ in the last bit. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

#include "s4b.h"
#include "math_leaves.h"
#include "nan_check.h"
#include "math3d.h"

namespace game {
bool groupOn(int group);                                         /* main_thread.cpp */
namespace {

const int kNanGroup = kS4bSplineGroup;
const uint32_t kConstBase = 0x009B8AD0;                          /* the splines' constant table (the lift's r30 = [TOC - 0x78CC]) */
PC_INLINE float fma1(float a, float b, float c)
{
#if defined(__FMA__)
    return _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(c)));
#else
    return a * b + c;
#endif
}
PC_INLINE int32_t truncated(float x)                             /* fctiwz: toward zero, saturating, NaN -> INT_MIN */
{
    if (!(x < 2147483648.0f)) return x != x ? INT32_MIN : INT32_MAX;
    return _mm_cvttss_si32(_mm_set_ss(x));
}
PC_INLINE float argF(const ppu_context* c, int f) { return (float)c->fpr[f]; }
PC_INLINE void retF(ppu_context* c, float f) { c->fpr[1] = (double)f; }

/* the stores of a PC pass in check mode: logged and taken back */
struct WriteLog {
    enum { kRoom = 8192 };
    bool on, overflow;
    uint32_t n;
    Addr at[kRoom];
    uint32_t before[kRoom], after[kRoom];
    uint8_t isFloat[kRoom];
};
WriteLog s_log;
PC_INLINE void put32(Addr a, uint32_t v, bool isFloat)
{
    if (__builtin_expect(s_log.on, 0)) {
        if (s_log.n < WriteLog::kRoom) { const uint32_t i = s_log.n++; s_log.at[i] = a; s_log.before[i] = load32(a); s_log.after[i] = v; s_log.isFloat[i] = isFloat; }
        else s_log.overflow = true;
    }
    store32(a, v);
}
PC_INLINE void putF(Addr a, float f) { uint32_t v; memcpy(&v, &f, 4); put32(a, v, true); }
PC_INLINE void putW(Addr a, uint32_t v) { put32(a, v, false); }
PC_INLINE void put8(Addr a, uint8_t v)                           /* (logged as the word around it) */
{
    if (__builtin_expect(s_log.on, 0)) {
        const Addr w = a & ~3u;
        if (s_log.n < WriteLog::kRoom) {
            const uint32_t i = s_log.n++;
            s_log.at[i] = w; s_log.before[i] = load32(w); s_log.isFloat[i] = 0;
            const uint32_t shift = 8 * (3 - (a & 3));
            s_log.after[i] = (s_log.before[i] & ~(0xFFu << shift)) | ((uint32_t)v << shift);
        } else s_log.overflow = true;
    }
    store8(a, v);
}

PC_INLINE void put16(Addr a, uint16_t v)                         /* (logged as the word around it) */
{
    if (__builtin_expect(s_log.on, 0)) {
        const Addr w = a & ~3u;
        if (s_log.n < WriteLog::kRoom) {
            const uint32_t i = s_log.n++;
            s_log.at[i] = w; s_log.before[i] = load32(w); s_log.isFloat[i] = 0;
            const uint32_t shift = (a & 2) ? 0 : 16;
            s_log.after[i] = (s_log.before[i] & ~(0xFFFFu << shift)) | ((uint32_t)v << shift);
        } else s_log.overflow = true;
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
PC_INLINE uint16_t get16(Addr a) { uint16_t v; memcpy(&v, vm_base + a, 2); return __builtin_bswap16(v); }

struct Counts { uint64_t timersIdle, timersBusy, emittersIdle, emittersBusy, rays, rayNodes, rayRecords, rayDeep, clamp, clampWrap, find, findLeft, value, valueLeft, polar, anim, animNodes, animMarked; };
Counts s_n;
#define COUNT(x, n) __atomic_fetch_add(&s_n.x, (uint64_t)(n), __ATOMIC_RELAXED)

/* ==== group 90: splines ======================================================================================= */
/* the parameter of 0x4DD0F4 inline: 1 = done (*t clamped), 0 = a wrap (the game's) */
PC_INLINE bool clampInline(Addr S, float* t)
{
    const Addr H = load32(S);
    const float x = *t;
    const Addr data = load32(S + 8);
    const int32_t count = (int32_t)load32(H + 8);
    const float last = loadFloat(data + 4u * (uint32_t)count - 4u);
    if (load8(H + 4) == 0) {
        const float first = loadFloat(data);
        const float d = last - x;
        *t = first > x ? first : (d >= 0.0f ? x : last);
        return true;
    }
    if (x < loadFloat(kConstBase - 0x7FF0) || last < x) return false;
    return true;
}
bool clampPc(ppu_context* c, Addr S)
{
    float t = argF(c, 1);
    if (!clampInline(S, &t)) return false;
    retF(c, t);
    return true;
}
}   /* namespace */

bool spline_clamp_param(ppu_context* c)
{
    COUNT(clamp, 1);
    if (!clampPc(c, argInt(c, 3))) { COUNT(clampWrap, 1); return false; }
    nanValue(kNanGroup, "spline_clamp_param", "t", argF(c, 1));
    return true;
}

namespace {
/* 0x4DD188's search: the segment, or -1 when the game should do it (a cached index outside the knots) */
struct Segment { int32_t index; float offset, length, t; };
bool findSegment(ppu_context* c, Addr S, float t, Segment* out)
{
    if (!clampInline(S, &t)) {                                   /* a wrap: the game's 0x4DD0F4 (its callee 0x4F4190) */
        const uint64_t lr = c->lr;
        StackFrame frame(c, 0x100);
        c->gpr[3] = S;
        retF(c, t);
        call(c, Method{0x004DD0F4, (uint32_t)c->gpr[2]}, 0x004DD1B0);
        t = argF(c, 1);
        c->lr = lr;
    }
    const Addr H = load32(S);
    const int32_t count = (int32_t)load32(H + 8);
    const Addr knots = load32(S + 8);
    int32_t i = (int32_t)load32(S + 0x3C);
    if (i < 0 || i >= count || count < 2) return false;
    const float here = loadFloat(knots + 4u * (uint32_t)i);
    if (t > here) {
        if (i < count - 1) {
            int32_t n = count - 1 - i;
            for (;;) {
                i++; n--;
                if (n == 0) break;
                if (t < loadFloat(knots + 4u * (uint32_t)i)) break;
            }
        }
        i--;
    } else if (i > 0 && t < here) {
        int32_t n = i;
        for (;;) {
            i--; n--;
            if (n == 0) break;
            if (!(t < loadFloat(knots + 4u * (uint32_t)i))) break;
        }
    }
    if (i < 0 || i + 1 >= count) return false;                   /* (the game would read past the knots; leave it to it) */
    out->index = i;
    out->t = t;
    out->offset = t - loadFloat(knots + 4u * (uint32_t)i);
    out->length = loadFloat(knots + 4u * (uint32_t)i + 4) - loadFloat(knots + 4u * (uint32_t)i);
    return true;
}
}   /* namespace */

bool spline_find_segment(ppu_context* c)
{
    COUNT(find, 1);
    const Addr S = argInt(c, 3), outOffset = argInt(c, 5), outLength = argInt(c, 6);
    const uint64_t lr = c->lr;
    Segment s;
    if (!findSegment(c, S, argF(c, 1), &s)) { c->lr = lr; COUNT(findLeft, 1); return false; }
    if (outOffset) putF(outOffset, s.offset);
    if (outLength) putF(outLength, s.length);
    putW(S + 0x3C, (uint32_t)s.index);
    c->lr = lr;
    retF(c, s.t);
    returnInt(c, s.index);
    nanValue(kNanGroup, "spline_find_segment", "offset", s.offset);
    nanValue(kNanGroup, "spline_find_segment", "length", s.length);
    return true;
}

bool spline_value(ppu_context* c)
{
    COUNT(value, 1);
    const Addr S = argInt(c, 3);
    const Addr H = load32(S);
    if (load32(H) != 0) { COUNT(valueLeft, 1); return false; }   /* another kind of curve: the game's (0x4DDC90) */
    const uint64_t lr = c->lr;
    Segment s;
    if (!findSegment(c, S, argF(c, 1), &s)) { c->lr = lr; COUNT(valueLeft, 1); return false; }
    putW(S + 0x3C, (uint32_t)s.index);
    c->lr = lr;
    const Addr values = H + load32(H + 0x18);
    const float u = s.offset / s.length;
    const float v0 = loadFloat(values + 4u * (uint32_t)s.index), v1 = loadFloat(values + 4u * (uint32_t)s.index + 4);
    const float one = loadFloat(kConstBase - 0x7FDC);
    const float r = fma1(one - u, v0, u * v1);
    retF(c, r);
    nanValue(kNanGroup, "spline_value", "value", r);
    return true;
}

void polar_vector(ppu_context* c)
{
    COUNT(polar, 1);
    float s, k;
    sin_cos_scalar(argF(c, 1), &s, &k);
    const float a = argF(c, 2), b = argF(c, 3);
    const Vec v = _mm_setr_ps(k * a, a * s, b, b);
    returnVec(c, v);
    nanVec(kNanGroup, "polar_vector", "vector", v);
}


/* ==== group 92: the aim rays' BSP walk =========================================================================== */
namespace {
struct RayCtx {
    Addr nodes, planes, hit;
    Vec r0, r1, r2, trans, point, radius, negRadius, eps, xyz;
    float zero;
    uint32_t steps;
};
PC_INLINE Vec rot1(Vec v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(0, 3, 2, 1)); }     /* vsldoi v, v, 4 */
PC_INLINE Vec rot2(Vec v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(1, 0, 3, 2)); }     /* vsldoi v, v, 8 */
PC_INLINE Vec sum3(Vec v) { return lane<0>(ps3Add(ps3Add(v, rot1(v)), rot2(v))); }       /* x + y + z in every lane */
/* the signed distance of the query's point to the node's plane after it is turned by the query's matrix and made unit */
PC_INLINE float planeDistance(const RayCtx& R, Addr plane)
{
    const Vec p = loadVec(plane);
    const Vec n = _mm_and_ps(p, R.xyz), w = lane<3>(p);
    const Vec z0 = zero();
    const Vec a0 = ps3Madd(R.r0, lane<0>(n), z0);
    const Vec a1 = ps3Madd(R.r1, lane<1>(n), a0);
    const Vec turned = ps3Madd(R.r2, lane<2>(n), a1);
    const Vec shift = sum3(ps3Madd(R.trans, _mm_and_ps(turned, R.xyz), z0));
    Vec P = _mm_blend_ps(turned, ps3Add(w, shift), 8);
    const Vec l2 = sum3(ps3Madd(P, P, z0));
    const Vec unit = ps3Madd(P, inverseSqrt(l2), z0);
    P = _mm_blendv_ps(P, unit, _mm_cmpgt_ps(l2, R.eps));
    const Vec dot = sum3(ps3Madd(P, R.point, z0));
    return first(ps3Sub(dot, lane<3>(P)));
}
int rayWalk(RayCtx& R, int32_t at, int depth)
{
    const float radius = first(R.radius), negRadius = first(R.negRadius);
    for (;;) {
        const Addr node = R.nodes + (uint32_t)(6 * at);
        if (++R.steps > 400000u || depth > 400) { COUNT(rayDeep, 1); return 2; }          /* (a tree that loops: bounded) */
        COUNT(rayNodes, 1);
        const float d = planeDistance(R, R.planes + 16u * get16(node));
        int32_t next;
        if (d > radius) next = (int16_t)get16(node + 4);
        else if (negRadius > d) next = (int16_t)get16(node + 2);
        else {
            int left = 0, right = 1;
            uint32_t afterLeft = 0;
            const int32_t l = (int16_t)get16(node + 2), r = (int16_t)get16(node + 4);
            if (l >= 0) {
                left = rayWalk(R, l, depth + 1);
                if (R.hit) afterLeft = get16(R.hit + 0xA);
            }
            if (r >= 0) right = rayWalk(R, r, depth + 1);
            if (left == right && left != 2) return left;
            if (!R.hit) return 2;
            const int32_t count = get16(R.hit + 0xA), room = (int32_t)load32(R.hit + 0x14);
            if (!(count < room)) return 1;
            const Addr entry = load32(R.hit) + 6u * (uint32_t)count;
            put16(R.hit + 0xA, (uint16_t)(count + 1));
            put16(entry, get16(node));
            if (left == 1) put16(entry + 2, 1);
            else if (left == 2) put16(entry + 2, (uint16_t)(afterLeft - 1));
            else if (left == 0) put16(entry + 2, 0xFFFF);
            if (right == 1) put16(entry + 4, 0xFFFF);
            else if (right == 2) put16(entry + 4, (uint16_t)(get16(R.hit + 0xA) - 2));
            else if (right == 0) put16(entry + 4, 0);
            COUNT(rayRecords, 1);
            return 2;
        }
        if (next < 0) return d > R.zero ? 1 : 0;
        at = next;
    }
}
}   /* namespace */

void bvh_ray_intersect(ppu_context* c)
{
    COUNT(rays, 1);
    const Addr tree = argInt(c, 3), q = argInt(c, 4);
    RayCtx R;
    R.nodes = load32(tree);
    R.planes = load32(tree + 4);
    R.hit = load32(q);
    R.point = loadVec(q + 0x10);
    R.radius = lane<3>(R.point);
    R.negRadius = ps3Sub(zero(), R.radius);
    R.r0 = loadVec(q + 0x20); R.r1 = loadVec(q + 0x30); R.r2 = loadVec(q + 0x40);
    const Vec constant16 = loadVec(load32(0x009A5AA4));
    R.trans = _mm_blend_ps(loadVec(q + 0x50), constant16, 8);
    R.eps = loadVec(load32(0x009A5AAC));
    R.zero = loadFloat(0x009A5AB0);
    R.xyz = _mm_castsi128_ps(_mm_setr_epi32(-1, -1, -1, 0));
    R.steps = 0;
    returnInt(c, rayWalk(R, (int32_t)argInt(c, 5), 0));
}

/* ==== group 91: the clips' time stamps ========================================================================== */
void set_anim_time_all(ppu_context* c)
{
    COUNT(anim, 1);
    const Addr owner = argInt(c, 3);
    const float time = argF(c, 1), rate = argF(c, 2);
    if (loadFloat(owner + 0x80) == time) return;
    const uint32_t K = 0x009A7344;                               /* the lift's r30 = [TOC - 0x7F90] */
    const float scale = loadFloat(K - 0x7FA0), half = loadFloat(K - 0x7FC4), zero = loadFloat(K - 0x7FF0);
    const uint32_t now = load32(load32(K - 0x7FE8) + 4);
    const uint32_t due = now + (uint32_t)truncated(fma1(rate, scale, half));
    const bool backwards = rate < zero;
    const Addr state = load32(load32(owner + 0x1C) + 0x190);
    const uint64_t lr = c->lr;
    StackFrame frame(c, 0x100);
    Addr link = state + 0x61C;
    for (Addr node = load32(link); node; node = load32(link)) {
        link = node + 8;
        if (load32(node) != owner || (int64_t)(((uint64_t)load32(node + 0x10) << 32) | load32(node + 0x14)) >= 0) continue;
        c->gpr[3] = node;
        c->gpr[4] = now;
        call(c, Method{0x0002C9B8, (uint32_t)c->gpr[2]}, 0x000221A8);      /* sample_fade_curve -> f1 */
        const float weight = argF(c, 1);
        putF(node + 0x24, time);
        putF(node + 0x20, weight);
        putW(node + 0x18, now);
        if (backwards) {
            const float step = fabsf(weight - time);
            putW(node + 0x1C, now + (uint32_t)truncated(fma1(step, loadFloat(load32(node + 4) + 0x30) * scale, half)));
        } else {
            putW(node + 0x1C, due);
        }
        int32_t band = (int32_t)load32(node + 0x14);
        band = band > 63 ? 63 : band < -64 ? -64 : band;
        const Addr byte = load32(state + 0x674) + (uint32_t)((band + 64) >> 3);
        put8(byte, (uint8_t)(load8(byte) | (1u << ((band + 64) & 7))));
        COUNT(animMarked, 1);
    }
    COUNT(animNodes, 1);
    putF(owner + 0x80, time);
    c->lr = lr;
}

/* ==== group 93: ticks with nothing to do ======================================================================== */
bool script_timers_idle(ppu_context* c)
{
    if ((int32_t)load32(argInt(c, 3) + 0x1380) != -14400) { COUNT(timersBusy, 1); return false; }
    COUNT(timersIdle, 1);
    return true;
}
bool emitter_slots_idle(ppu_context* c)
{
    const Addr e = argInt(c, 3);
    if (load8(e + 0xC) != 0 || load32(e + 4) != 0) { COUNT(emittersBusy, 1); return false; }
    COUNT(emittersIdle, 1);
    return true;
}

/* ==== the check ================================================================================================= */
namespace {
enum { kRetInt = 1, kRetFloat = 2, kRetVec = 4 };
struct Stat { const char* name; uint64_t calls, compared, off, left, words; int shown; };
Stat s_stat[8] = {{"spline_clamp_param"}, {"spline_find_segment"}, {"spline_value"}, {"polar_vector"}, {"set_anim_time_all"}, {"bvh_ray_intersect"}, {"update_script_timers"}, {"update_emitter_slots"}};
PC_INLINE bool nearF(float a, float b)
{
    if (a != a || b != b) return a != a && b != b;
    const float d = fabsf(a - b), m = fmaxf(1.0f, fmaxf(fabsf(a), fabsf(b)));
    return d <= 2e-4f * m;
}
void runChecked(int k, bool (*pcBool)(ppu_context*), void (*pcVoid)(ppu_context*), uint32_t kind, ppu_context* c, ppu_hook_body body)
{
    Stat& t = s_stat[k];
    t.calls++;
    const ppu_context entry = *c;
    s_log.n = 0; s_log.overflow = false; s_log.on = true;
    const bool taken = pcBool ? pcBool(c) : (pcVoid(c), true);
    s_log.on = false;
    if (!taken) { *c = entry; t.left++; runBody(c, body); return; }
    const uint64_t r3 = c->gpr[3];
    const double f1 = c->fpr[1];
    const Vec v2 = argVec(c, 2);
    for (uint32_t i = s_log.n; i-- > 0;) store32(s_log.at[i], s_log.before[i]);          /* taken back (last first) */
    *c = entry;
    runBody(c, body);
    t.compared++;
    bool same = true;
    if ((kind & kRetInt) && (int32_t)r3 != (int32_t)c->gpr[3]) same = false;
    if ((kind & kRetFloat) && !nearF((float)f1, (float)c->fpr[1])) same = false;
    if (kind & kRetVec) {
        float a[4], b[4];
        _mm_storeu_ps(a, v2); _mm_storeu_ps(b, argVec(c, 2));
        for (int i = 0; i < 4; i++) if (!nearF(a[i], b[i])) same = false;
    }
    int shownHere = 0;
    for (uint32_t i = 0; i < s_log.n && !s_log.overflow; i++) {
        bool later = false;
        for (uint32_t j = i + 1; j < s_log.n && !later; j++) later = s_log.at[j] == s_log.at[i];
        if (later) continue;
        t.words++;
        const uint32_t g = load32(s_log.at[i]), p = s_log.after[i];
        bool ok = g == p;
        if (!ok && s_log.isFloat[i]) { float gf, pf; memcpy(&gf, &g, 4); memcpy(&pf, &p, 4); ok = nearF(gf, pf); }
        if (!ok) { same = false; if (shownHere++ < 2 && t.shown < 12) fprintf(stderr, "[s4b-check] %s(%08X): word %08X game %08X, pc %08X\n", t.name, (uint32_t)entry.gpr[3], s_log.at[i], g, p); }
    }
    if (s_log.overflow) same = true;                             /* (more words than the log holds: not compared) */
    if (!same) {
        t.off++;
        if (t.shown++ < 12) fprintf(stderr, "[s4b-check] %s(%08X): r3 game %d pc %d, f1 game %g pc %g\n", t.name, (uint32_t)entry.gpr[3], (int32_t)c->gpr[3], (int32_t)r3, c->fpr[1], f1);
    }
}
}   /* namespace */

void s4b_check_clamp(ppu_context* c, ppu_hook_body b) { runChecked(0, spline_clamp_param, 0, kRetFloat, c, b); }
void s4b_check_find(ppu_context* c, ppu_hook_body b) { runChecked(1, spline_find_segment, 0, kRetInt | kRetFloat, c, b); }
void s4b_check_value(ppu_context* c, ppu_hook_body b) { runChecked(2, spline_value, 0, kRetFloat, c, b); }
void s4b_check_polar(ppu_context* c, ppu_hook_body b) { runChecked(3, 0, polar_vector, kRetVec, c, b); }
void s4b_check_anim(ppu_context* c, ppu_hook_body b) { runChecked(4, 0, set_anim_time_all, 0, c, b); }
void s4b_check_timers(ppu_context* c, ppu_hook_body b) { runChecked(6, script_timers_idle, 0, kRetInt, c, b); }
void s4b_check_emitters(ppu_context* c, ppu_hook_body b) { runChecked(7, emitter_slots_idle, 0, kRetInt, c, b); }
void s4b_check_ray(ppu_context* c, ppu_hook_body b) { runChecked(5, 0, bvh_ray_intersect, kRetInt, c, b); }

void s4b_check_report()
{
    for (const Stat& t : s_stat)
        if (t.name) fprintf(stderr, "[s4b-check] %-22s %llu calls, %llu compared (%llu words), %llu left to the game, %llu not the same\n", t.name, (unsigned long long)t.calls,
                            (unsigned long long)t.compared, (unsigned long long)t.words, (unsigned long long)t.left, (unsigned long long)t.off);
}
void s4b_report()
{
    fprintf(stderr, "[s4b] script timers %llu idle + %llu busy (the game's), emitter slots %llu idle + %llu busy\n", (unsigned long long)s_n.timersIdle, (unsigned long long)s_n.timersBusy, (unsigned long long)s_n.emittersIdle, (unsigned long long)s_n.emittersBusy);
    fprintf(stderr, "[s4b] bvh rays %llu (%llu nodes, %llu records, %llu cut short)\n", (unsigned long long)s_n.rays, (unsigned long long)s_n.rayNodes, (unsigned long long)s_n.rayRecords, (unsigned long long)s_n.rayDeep);
    fprintf(stderr, "[s4b] spline clamp %llu (%llu wraps left to the game), find %llu (%llu left), value %llu (%llu left), polar %llu, anim %llu (%llu nodes marked)\n", (unsigned long long)s_n.clamp,
            (unsigned long long)s_n.clampWrap, (unsigned long long)s_n.find, (unsigned long long)s_n.findLeft, (unsigned long long)s_n.value, (unsigned long long)s_n.valueLeft,
            (unsigned long long)s_n.polar, (unsigned long long)s_n.anim, (unsigned long long)s_n.animMarked);
}

}   /* namespace game */
