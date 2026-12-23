/* Mid-sized render-side functions of the game's main thread, written as PC code (render_work.h names them;
 * main_thread.cpp lists them with their addresses):
 *   0x183ABC  a mesh part's components handed to the view: which of the part's component slots run (all, the near
 *             ones, the far one) and, per component, its draw data (its method +0x10) given to the view's
 *             submit method (+0x68);
 *   0x139460  an object's visibility (the camera distance against its level-of-detail bands, then its sphere or box
 *             against the view's plane tree) and the submission of each visible part (through 0x183ABC / 0x1833E0);
 *   0x2601FC  the shadow casters a swept box touches: each object of a list, its parts' boxes in the part's own
 *             space, the caster records appended to a list;
 *   0x4A1E30  a particle set's billboard records, sorted into its buckets;
 *   0x1B8BEC  one light's colour at an object (ball, cone or box falloff).
 *
 * Same output, not the same bytes: rounding may differ in the last bits (the PS3 fuses multiply-adds; a v2 build
 * without FMA3 rounds twice; a length here is an exact square root where the PS3 refined an estimate), but every
 * branch, every compare (NaN = unordered, as fcmpu and vcmp: each test is written in the PS3's own sense, so a NaN
 * goes the way it went there; the vector unit's flush of tiny numbers where it feeds a decision), every integer,
 * every list entry in its order, and every call into the game that is left (same arguments, the original frame
 * size and return address, lr as it came) is the original's.
 *
 * Fewer game calls than the PS3 code (2026-12-21, native/main3). The small leaves these called are done here:
 *   0x13810C  a part's light bands (per visible part of 0x139460),
 *   0x4F5FB8 / 0x4F2DEC  the halves of an object's bounding sphere (per object of 0x139460),
 *   0x4F0F60  a box through a matrix (per part of 0x2601FC, per near test of 0x183ABC),
 *   0x622830  fmodf of the particle cycles (twice per particle of 0x4A1E30; its error cases still go to the game),
 *   0x09DBB0  the light's mask bit (per call of 0x1B8BEC);
 * and 0x2601FC turns the swept box into a bone's space once per bone, not once per part.
 * PS3_PC_MAIN3_STATS=1 counts per call the items each one handled and the calls it still made into the game. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

#include "render_work.h"
#include "math3d.h"
#include "nan_check.h"
#include "math_leaves.h"
#include "main3_stats.h"

namespace game {
namespace rw {

/* ---- the vector unit's way with tiny numbers (VMX non-Java mode): a denormal input counts as 0, a denormal
 * result becomes 0 ---- */
static const float kFltMin = 1.17549435e-38f;
PC_INLINE Vec ftz(Vec v)
{
    const Vec tiny = _mm_cmplt_ps(absolute(v), splat(kFltMin));                 /* false for NaN */
    return _mm_andnot_ps(_mm_and_ps(tiny, _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF))), v);
}
/* the vector unit's ops with its NaN choice (nan_check.h: the first NaN operand, 0x7FC00000 for one made from numbers)
 * and its flushes; vmul is vmaddfp a, b, +0 (so a zero product is +0, as there) */
PC_INLINE Vec vadd(Vec a, Vec b) { return ps3Add(a, b); }
PC_INLINE Vec vsub(Vec a, Vec b) { return ps3Sub(a, b); }
PC_INLINE Vec vmul(Vec a, Vec b) { return ps3Madd(a, b, zero()); }
PC_INLINE Vec vmadd(Vec a, Vec c, Vec b) { return ps3Madd(a, c, b); }   /* vmaddfp vD = vA * vC + vB */
/* vmaxfp / vminfp: the NaN operand wins (vA's first), +0 above -0 */
PC_INLINE Vec maxNaN(Vec a, Vec b) { return ps3Max(a, b); }
PC_INLINE Vec minNaN(Vec a, Vec b) { return ps3Min(a, b); }
/* x*x + y*y + z*z as the game adds it ((x + y) + z), every step through the vector unit */
PC_INLINE float squaredLength3(Vec v)
{
    const Vec p = vmul(v, v);
    return first(vadd(vadd(p, lane<1>(p)), lane<2>(p)));
}
template <int I> PC_INLINE float laneOf(Vec v) { return first(lane<I>(v)); }
/* vcmpgtfp. on (x, y, z, z) (the game copies z into w first): a > b in x, y and z (NaN: false) */
PC_INLINE bool greater3(Vec a, Vec b) { return (_mm_movemask_ps(_mm_cmpgt_ps(ftz(a), ftz(b))) & 7) == 7; }
/* 16 bytes from any address (lvlx + lvrx) */
PC_INLINE Vec loadVecAnywhere(Addr a)
{
    alignas(16) uint32_t w[4] = {load32(a), load32(a + 4), load32(a + 8), load32(a + 12)};
    return _mm_castsi128_ps(_mm_load_si128((const __m128i*)w));
}
PC_INLINE uint32_t load16(Addr a) { return ((uint32_t)load8(a) << 8) | load8(a + 1); }
PC_INLINE void store16(Addr a, uint16_t v)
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
PC_INLINE uint32_t bitsOf(float f) { uint32_t v; memcpy(&v, &f, 4); return v; }
PC_INLINE float floatOf(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
/* a*b + c rounded once (fmadds); without FMA3 in double: the product of two floats is exact there */
PC_INLINE float fmadds(float a, float b, float c)
{
#if defined(__FMA__)
    return _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(c)));
#else
    return (float)((double)a * (double)b + (double)c);
#endif
}
/* fctidz: toward zero, saturating; NaN -> INT64_MIN */
PC_INLINE int64_t toInt64Truncated(double x)
{
    if (!(x < 9223372036854775808.0)) return x != x ? INT64_MIN : INT64_MAX;
    return _mm_cvttsd_si64(_mm_set_sd(x));                      /* below -2^63: INT64_MIN, as fctidz */
}
/* 1/x as the game's refined estimate gives it, with the vector unit's flushes (1/0 and 1/inf: NaN, as there) */
PC_INLINE Vec recipVmx(Vec x)
{
    x = ftz(x);
    const Vec e = ftz(_mm_div_ps(one(), x));
    return ps3Madd(ps3Nmsub(e, x, one()), e, e);                /* vnmsubfp then vmaddfp, as the game refines vrefp */
}
/* 0x4F2D34 float_to_half (the game's own rounding: truncated mantissa, exponent clamped to 1..31) */
PC_INLINE uint16_t toHalf(float f)
{
    const uint32_t w = bitsOf(f), e = (w >> 23) & 0xFFu;
    int32_t ex = (int32_t)e - 112;
    ex = e == 0 ? 0 : ex < 1 ? 1 : ex > 31 ? 31 : ex;
    return (uint16_t)(((w >> 31) << 15) | ((uint32_t)ex << 10) | ((w & 0x7FFFFFu) >> 13));
}
/* 0x4F2DEC half_to_float (and 0x4F5FB8's three lanes): sign, exponent + 112 (0 stays 0: a denormal, which the vector
 * unit reads as 0), mantissa; exponent 31 is a number there, not infinity */
PC_INLINE uint32_t halfBits(uint32_t h)
{
    const uint32_t e = (h >> 10) & 0x1Fu;
    return ((h & 0x8000u) << 16) | (e ? (e + 112u) << 23 : 0u) | ((h & 0x3FFu) << 13);
}
PC_INLINE Vec splatLane0(Addr vectorAt) { return lane<0>(loadVec(vectorAt)); }
/* the vector unit (non-Java mode) reads a denormal as a zero of its sign, and writes one so */
PC_INLINE uint32_t flushBits(uint32_t b) { return (b & 0x7F800000u) ? b : (b & 0x80000000u); }
/* the length of v's x y z as the game takes it: the square root of the squared length, 0 below the smallest normal
 * (and for a NaN, as the vector unit's select) */
PC_INLINE float length3(Vec v)
{
    const float d2 = squaredLength3(v);
    return d2 > kFltMin ? __builtin_sqrtf(d2) : 0.0f;
}
/* fsel-made clamp to 0..1 (a NaN gives 0) */
PC_INLINE float clamp01(float x, float oneF, float zeroF)
{
    float f = x - oneF >= 0.0f ? oneF : x;
    return f >= 0.0f ? f : zeroF;
}
/* 0x4F0F60: the box (min, max) in m's space -> the box around it, op by op as the PS3 makes it (its NaN choice) */
struct Box { Vec lo, hi; };
PC_INLINE Box boxThrough(const Mat4& m, Vec lo, Vec hi)
{
    const Vec z = zero();
    const Vec centre = ps3Madd(ps3Add(lo, hi), splat(0.5f), z), half = ps3Sub(hi, centre);
    const Vec c = ps3Add(ps3Madd(m.z, lane<2>(centre), ps3Madd(m.y, lane<1>(centre), ps3Madd(m.x, lane<0>(centre), z))), m.pos);
    const Vec e = ps3Add(ps3Add(ps3Madd(lane<0>(half), absolute(m.x), z), ps3Madd(lane<1>(half), absolute(m.y), z)),
                         ps3Madd(lane<2>(half), absolute(m.z), z));
    return Box{ps3Sub(c, e), ps3Add(c, e)};
}
PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress); }
PC_INLINE void setVec(ppu_context* c, int v, Vec x) { _mm_storeu_si128((__m128i*)&c->vr[v], swapWords(_mm_castps_si128(x))); }
PC_INLINE Addr tocWord(const ppu_context* c, int32_t offset) { return load32((Addr)c->gpr[2] + (uint32_t)offset); }

/* the game's functions these call */
enum : uint32_t {
    kFindBestEntity = 0x00323260, kMatchesType = 0x002F76BC, kPartMatrix = 0x00662EF0, kNodePosition = 0x004AAF28,
    kSphereThrough = 0x004F1038, kWaitPlanes = 0x00482594, kSphereInPlanes = 0x0048271C, kObjectBox = 0x00138B00,
    kBoxInPlanes = 0x00482D74, kDispatch = 0x00183ABC, kDispatchOther = 0x001833E0, kNodeVelocity = 0x004AB0E8,
    kHandleAdd = 0x004E73F8, kFmod = 0x00622830,
};

/* ---- PS3_PC_MAIN1_CHECK only: one line at the first call of each function and of each of its check's steps, so a
 * run that stops in one of them shows which (the check report only comes every ~10 s) ---- */
enum { kFnParticles, kFnDispatch, kFnCasters, kFnCull, kFnLight, kFnCount };
enum { kAtPcIn, kAtPcOut, kAtDryDone, kAtGameDone, kAtCount };
static const char* const kFnName[kFnCount] = {"particle_batch", "dispatch_entity_components", "shadow_casters_in_box",
                                             "object_cull_and_submit", "light_contribution"};
static const char* const kAtName[kAtCount] = {"PC code entered", "PC code left", "check: PC pass done (nothing written)",
                                             "check: translated pass done"};
static bool checkModeOn()
{
    const char* e = getenv("PS3_PC_MAIN1_CHECK");
    const char* s2 = getenv("PS3_PC_S2_CHECK");                  /* (S2's rows only: the particle check's steps) */
    return (e && *e && *e != '0') || (s2 && *s2 && *s2 != '0');
}
static const bool s_traceOn = checkModeOn();                     /* (at load: the module has no thread-safe local statics) */
static bool traceOn() { return s_traceOn; }
static uint8_t s_traced[kFnCount][kAtCount];
static void trace(int fn, int at, const ppu_context* c)
{
    if (__builtin_expect(__atomic_load_n(&s_traced[fn][at], __ATOMIC_RELAXED), 1) || !traceOn()) return;
    if (__atomic_exchange_n(&s_traced[fn][at], 1, __ATOMIC_RELAXED)) return;
    fprintf(stderr, "[render-work] %s: first call, %s (guest thread %llu, r3 %08X)\n", kFnName[fn], kAtName[at],
            (unsigned long long)c->thread_id, (uint32_t)c->gpr[3]);
    fflush(stderr);
}

/* ================================================================================================================
 * 0x183ABC (r3 object, r4 its part record, r5 view, r6 the draw data for components without their own)
 *
 * The part's level record ([part+0xC]+4: +0x18 its model, +0x1C its level) picks a row of 21 slot bytes in the
 * model's table (+0x4C); a slot byte (0xFF = none) indexes the model's components (+0x5C). A component's draw data
 * is its method +0x10 (view, object, part), or r6 when that gives 0; the view's method +0x68 takes (component, draw
 * data, [part+0xC]+4 or 0, 0, object, part).
 * The view's flags (+0x288): without bit 1 only slot 0x10 goes, to the view with r6, and only with bit 2. Else
 * slots 0..3 (a model callback at +0x64 first, which then stands for them), and slot 0x11 when the part's byte
 * +0 has 0x10 or the object is "near". An object whose node (+0x50) is of a type 6..0xAA (its method +0x10, +4) is
 * a character: the best entity of its record (0x323260) decides: none = as above; a flag +0x3D = slots 4..6 and no
 * slot 0x11; else, when |+0x30| is below a limit, slots 4..6 that are not of type 0x440 (0x2F76BC), then slots
 * 0..3, else slots 0..6. With the node's bit (+0x11C & 1), "near" = the camera within a distance of the part's box.
 *
 * Per call, the PS3 code: up to 21 slot bytes, per component 2 calls (draw data, submit), a character 1-3 more
 * (node type, best entity, type tests) and for a near test 2 (part matrix, 0x4F0F60). Here: the same calls but
 * 0x4F0F60 (done here). O(slots), at most 21.
 * ================================================================================================================ */
struct DispatchSeen { enum { kRoom = 512 }; uint32_t count; Addr part[kRoom]; };
static __thread DispatchSeen* s_dispatchSeen;                   /* the check of 0x139460 notes the calls here */
static Main3Stat s_statDispatch = {"dispatch_entity_components: component slots looked at"};

/* NaN bits: none stored (its floats only decide "near"); the vector steps use the ps3 ops all the same. */
static void dispatchComponents(ppu_context* c)
{
    const Addr object = argInt(c, 3), part = argInt(c, 4), view = argInt(c, 5), fallback = argInt(c, 6);
    if (DispatchSeen* s = s_dispatchSeen)
        if (s->count < DispatchSeen::kRoom) s->part[s->count++] = part;
    const uint64_t lr = c->lr;
    StackFrame frame(c, 0x180 - 0x70);
    const Addr sp = (Addr)c->gpr[1];
    const Addr consts = tocWord(c, -0x7D48);
    const Addr instance = load32(part + 0xC);
    const Addr level = instance ? load32(instance + 4) : 0;
    const uint32_t viewFlags = load32(view + 0x288);
    const Addr model = load32(level + 0x18);
    const Addr slots = load32(level + 0x1C) * 0x15u + load32(model + 0x4C);
    uint32_t looked = 0, games = 0;
    auto component = [&](uint32_t slot) { return load32(load32(model + 0x5C) + 4u * slot); };
    auto levelArg = [&]() { const Addr i = load32(part + 0xC); return i ? load32(i + 4) : 0u; };
    auto submit = [&](Addr comp, Addr data, uint32_t ret) {
        c->gpr[3] = view; c->gpr[4] = comp; c->gpr[5] = data; c->gpr[6] = levelArg(); c->gpr[7] = 0; c->gpr[8] = object; c->gpr[9] = part;
        call(c, method(view, 0x68), ret);
        games++;
    };
    auto drawData = [&](Addr comp, uint32_t ret) {
        c->gpr[3] = comp; c->gpr[4] = view; c->gpr[5] = object; c->gpr[6] = part;
        call(c, method(comp, 0x10), ret);
        games++;
        const Addr d = (Addr)c->gpr[3];
        return d ? d : fallback;
    };

    if (!(viewFlags & 1)) {
        if (viewFlags & 2) {
            looked++;
            const uint32_t b = load8(slots + 0x10);
            if (b != 0xFF) {
                const Addr comp = component(b);
                c->gpr[3] = view; c->gpr[4] = comp; c->gpr[5] = fallback; c->gpr[6] = instance ? load32(instance + 4) : 0;
                c->gpr[7] = 0; c->gpr[8] = object; c->gpr[9] = part;
                call(c, method(view, 0x68), 0x00183DC4);
                games++;
            }
        }
        c->lr = lr;
        main3Count(s_statDispatch, looked, games);
        return;
    }

    uint32_t first = 0, end = 4;
    bool noFar = false, near = false;
    if (const Addr node = load32(object + 0x50)) {
        c->gpr[3] = node;                                         /* r4..r6 are still the entry's */
        call(c, method(node, 0x10), 0x00183B94);
        games++;
        const int32_t type = (int32_t)load32((Addr)c->gpr[3] + 4);
        if (type > 5 && type <= 0xAA) {
            c->gpr[3] = node;
            c->gpr[4] = (uint64_t)(int64_t)(int32_t)load32(load32(part + 4) & ~15u);
            callGame(c, kFindBestEntity, 0x00183EC0);
            games++;
            const Addr best = (Addr)c->gpr[3];
            if (best) {
                first = 4; end = 7; noFar = true;
                if (!load8(best + 0x3D)) {
                    first = 0; noFar = false;
                    /* the game: fcmpu |+0x30|, limit; blt = slots 4..6 first (a NaN: all of 0..6) */
                    if (__builtin_fabsf(loadFloat(best + 0x30)) < loadFloat(consts - 0x7FDC)) {
                        for (uint32_t s = 4; s <= 6; s++) {
                            looked++;
                            const uint32_t b = load8(slots + s);
                            if (b == 0xFF) continue;
                            const Addr comp = component(b);
                            c->gpr[3] = comp; c->gpr[4] = 0x440;
                            callGame(c, kMatchesType, 0x00183F48);
                            games++;
                            if ((c->gpr[3] & 0xFF) == 0) {
                                const Addr data = drawData(comp, 0x001840F8);
                                submit(comp, data, 0x00184160);
                            }
                        }
                        first = 0; end = 4;
                    }
                }
            }
            if (load8(node + 0x11C) & 1) {                        /* the camera's distance to the part's box */
                const Addr record = load32(part + 4) & ~15u;
                c->gpr[3] = sp + 0xC0; c->gpr[4] = object; c->gpr[5] = part;
                callGame(c, kPartMatrix, 0x00184008);
                games++;
                const Box box = boxThrough(loadMat4(sp + 0xC0), loadVecAnywhere(record + 0x10), loadVecAnywhere(record + 0x1C));
                const Vec camera = loadVec(view + 0x89F0);
                const Vec nearest = maxNaN(minNaN(ftz(camera), ftz(box.hi)), ftz(box.lo));
                nanVec(13, "dispatch_entity_components", "part box in the world (min)", box.lo);
                nanVec(13, "dispatch_entity_components", "part box in the world (max)", box.hi);
                const float d2 = squaredLength3(vsub(camera, nearest));
                nanValue(13, "dispatch_entity_components", "camera distance squared to the part", d2);
                const float distance = d2 > kFltMin ? __builtin_sqrtf(d2) : 0.0f;    /* NaN: 0, as the vector unit's select */
                near = distance < loadFloat(consts - 0x7FCC);
            }
        }
    }
    if ((load8(part) & 0x10) || near) {
        if (!noFar) {
            looked++;
            const uint32_t b = load8(slots + 0x11);
            if (b != 0xFF) {
                const Addr comp = component(b);
                const Addr data = drawData(comp, 0x00183E30);
                submit(comp, data, 0x00183E94);
            }
        }
    }
    uint32_t s = first;
    if (s == 0) {
        if (const Addr callback = load32(model + 0x64)) {
            c->gpr[3] = view; c->gpr[4] = object; c->gpr[5] = part;
            call(c, Method{load32(callback), load32(callback + 4)}, 0x00183C14);
            games++;
            s = 4;
        }
    }
    for (; s < end; s++) {
        looked++;
        const uint32_t b = load8(slots + s);
        if (b == 0xFF) continue;
        const Addr comp = component(b);
        const Addr data = drawData(comp, 0x00183C8C);
        submit(comp, data, 0x00183CF4);
    }
    c->lr = lr;
    main3Count(s_statDispatch, looked, games);
}

/* ================================================================================================================
 * 0x139460 (r3 object, r4 view, r5 passed on, r6 how: 0 = 0x183ABC, 1 = 0x1833E0, else none) -> r3 1 when a part
 * was let through, else 0
 *
 * Nothing when the mesh's view mask (+0x6A) and the view's (+0x288) share none of the low 4 bits. The squared
 * camera distance of the node's place (z scaled) is checked against the level-of-detail bands (the mesh's two
 * nibbles at +0x6C, clamped by the object's at +0x5A unless that is 0xF; bands table [r30-0x8000] times the
 * camera's factor), then the object's sphere (four halves at mesh+0x58, through its bone matrix) or, without a
 * radius, its box (0x138B00) against the view's plane tree; both skipped for an object always drawn (view +0x2C8,
 * or the object's flag 0x10 at +0x59). Then each part (+0x54, 16 bytes): not hidden (bit 8), of the right kind
 * (the two top bits of its mesh entry's +4), its record's mask (+6) shared with the view's, within its light's
 * bands (0x13810C, done here: the record's bytes +0xD / +0xE pick a near and a far band, unless always drawn), is
 * handed on.
 *
 * Per call, the PS3 code: node place 1, halves 2, sphere through the bone 1 (or the object's box 1), the planes'
 * wait 0-1, the plane tree 1, then per part its light bands 1 and the dispatch 1. Here: node place 1, sphere 1 (or
 * box 1), wait 0-1, plane tree 1, per handed-on part the dispatch 1: O(parts), two calls less per object and one
 * less per part.
 * ================================================================================================================ */
struct CullPlan { enum { kRoom = 512 }; uint32_t count; Addr part[kRoom]; };
static Main3Stat s_statCull = {"object_cull_and_submit: parts looked at"};

/* NaN bits: none stored; the distance and the sphere it hands on only feed compares (NaN: unordered, as there); the
 * vector steps use the ps3 ops. */
static int32_t cullAndSubmit(ppu_context* c, CullPlan* plan)
{
    const Addr object = argInt(c, 3), view = argInt(c, 4), passOn = argInt(c, 5);
    const uint32_t how = argInt(c, 6);
    const Addr consts = tocWord(c, -0x7DA0);
    const Addr mesh = load32(object + 0x30);
    const uint32_t viewMask = load32(view + 0x288);
    if (((load16(mesh + 0x6A) & viewMask) & 0xF) == 0) { if (!plan) main3Count(s_statCull, 0, 0); return 0; }
    const bool always = load8(view + 0x2C8) ? true : ((load8(object + 0x59) >> 4) & 1) != 0;
    const Addr camera = load32(view + 0x2F0);
    const Vec eye = loadVec(camera + 0x89F0);
    StackFrame frame(c, 0x1C0 - 0x70);
    const Addr sp = (Addr)c->gpr[1];
    uint32_t games = 1, looked = 0;
    c->gpr[3] = load32(object + 0x50);
    callGame(c, kNodePosition, 0x00139524);
    Vec d = vsub(argVec(c, 2), eye);
    d = _mm_blend_ps(d, vmul(lane<2>(d), splat(loadFloat(load32(consts - 0x7FBC)))), 4);
    const float distance2 = squaredLength3(d);
    nanValue(13, "object_cull_and_submit", "camera distance squared", distance2);
    const Addr bands = load32(consts - 0x8000);
    const float lod = loadFloat(camera + 0x2B0);

    if (!always) {
        int32_t lo = (int32_t)load32(mesh + 0x6C) >> 28, hi = (int32_t)(load32(mesh + 0x6C) << 4) >> 28;
        const uint32_t clamp = load8(object + 0x5A);
        if ((clamp & 0xF) != 0xF) {
            const int32_t atLeast = (int32_t)(int8_t)clamp >> 4, atMost = (int32_t)(clamp << 28) >> 28;
            if (lo <= atLeast) lo = atLeast;
            if (hi >= atMost) hi = atMost;
        }
        const float nearBand = loadFloat(bands + (((uint32_t)lo << 2) & 0x3FC)) * lod;
        const float farBand = loadFloat(bands + (((uint32_t)hi << 2) & 0x3FC) + 4) * lod;
        nanValue(13, "object_cull_and_submit", "near band", nearBand);
        nanValue(13, "object_cull_and_submit", "far band", farBand);
        if (first(vmul(splat(nearBand), splat(nearBand))) > distance2) { if (!plan) main3Count(s_statCull, 0, games); return 0; }   /* (a NaN goes on) */
        if (first(vmul(splat(farBand), splat(farBand))) < distance2) { if (!plan) main3Count(s_statCull, 0, games); return 0; }

        /* the bounding sphere: three halves at mesh+0x58 (0x4F5FB8) and the radius at +0x5E (0x4F2DEC) */
        const Vec centre = _mm_castsi128_ps(_mm_setr_epi32((int)halfBits(load16(mesh + 0x58)), (int)halfBits(load16(mesh + 0x5A)),
                                                           (int)halfBits(load16(mesh + 0x5C)), 0));
        const float radius = floatOf(halfBits(load16(mesh + 0x5E)));
        nanVec(13, "object_cull_and_submit", "bounding sphere (centre, radius)", _mm_blend_ps(centre, splat(radius), 8));
        const Addr planes = view + 0x800;
        bool seen;
        if (radius >= kFltMin) {                                  /* > 0 as the vector unit sees it */
            const Addr bone = (uint32_t)((int32_t)(int16_t)load16(object + 0x5C) + 1) * 64u + load32(load32(object + 0x50) + 0xF8);
            for (uint32_t k = 0; k < 64; k += 16) storeVec(sp + 0xC0 + k, loadVec(bone + k));
            c->gpr[5] = sp + 0xC0;
            c->fpr[1] = (double)radius;                          /* (as 0x4F2DEC left it) */
            setVec(c, 2, _mm_blend_ps(centre, splat(radius), 8));
            callGame(c, kSphereThrough, 0x0013997C);
            games++;
            const Vec sphere = argVec(c, 2);
            nanVec(13, "object_cull_and_submit", "bounding sphere in the world", sphere);
            if (load8(planes + 0x3F88)) { c->gpr[3] = planes; callGame(c, kWaitPlanes, 0x00139A04); games++; }
            setVec(c, 2, sphere);
            c->gpr[3] = view + 0x890; c->gpr[7] = load32(planes + 0x8C);
            callGame(c, kSphereInPlanes, 0x001399A8);
            games++;
            seen = (c->gpr[3] & 0xFF) != 0;
        } else {
            storeVec(sp + 0xA0, zero()); storeVec(sp + 0xB0, zero());
            c->gpr[3] = object; c->gpr[4] = sp + 0xA0;
            callGame(c, kObjectBox, 0x001396F0);
            games++;
            nanVecs(13, "object_cull_and_submit", "object box", sp + 0xA0, 2);
            if (load8(planes + 0x3F88)) { c->gpr[3] = planes; callGame(c, kWaitPlanes, 0x00139A10); games++; }
            c->gpr[3] = view + 0x890; c->gpr[4] = sp + 0xA0; c->gpr[5] = load32(planes + 0x8C);
            callGame(c, kBoxInPlanes, 0x00139714);
            games++;
            seen = (c->gpr[3] & 0xFF) != 0;
        }
        if (!seen) { if (!plan) main3Count(s_statCull, 0, games); return 0; }
    }

    bool kindOne = false;                                         /* r23: only parts of kind 0 */
    if (load8(object + 0x59) & 1)
        if (!(load32(object) >> 31)) kindOne = load8(view + 0x28D) == 0;
    int32_t submitted = 0;
    const int32_t parts = (int32_t)load32(mesh + 4);
    for (int32_t i = 0; i < parts; i++) {
        looked++;
        const Addr p = load32(object + 0x54) + 16u * (uint32_t)i;
        if (load8(p) & 8) continue;
        const uint32_t kind = load16(load32(mesh) + 8u * (uint32_t)i + 4) >> 14;
        if (kindOne ? kind != 0 : kind == 2) continue;
        const Addr record = load32(p + 4) & ~15u;
        if (((load16(record + 6) & viewMask) & 0xF) == 0) continue;
        if (!always) {                                            /* 0x13810C: its light's bands (fmuls, squares by vmaddfp) */
            const float nearF = loadFloat(bands + ((load8(record + 0xD) << 2) & 0x3FCu)) * lod;
            const float farF = loadFloat(bands + (load8(record + 0xE) << 2) + 4u) * lod;
            if (first(vmul(splat(nearF), splat(nearF))) > distance2) continue;
            if (distance2 > first(vmul(splat(farF), splat(farF)))) continue;
        }
        submitted = 1;
        if (how > 1) continue;
        if (plan) {
            if (how == 0 && plan->count < CullPlan::kRoom) plan->part[plan->count++] = p;
            continue;
        }
        c->gpr[3] = object; c->gpr[4] = p; c->gpr[5] = view; c->gpr[6] = passOn;
        callGame(c, how == 0 ? kDispatch : kDispatchOther, how == 0 ? 0x00139884 : 0x0013981C);
        games++;
    }
    if (!plan) main3Count(s_statCull, looked, games);
    return submitted;
}

/* ================================================================================================================
 * 0x2601FC (r3 the list's head (next at +0x38), r4 a box (min, max), v2 a sweep, r7 the caster list {elements,
 * count, -, room}): a new array of 0x100 records (0xC00 bytes from the allocator [r30-0x7FE0]); for each object with
 * +0x2C set whose node is not a far one (byte +0x158 > 3 with +0xA8 set), the box swept by -sweep * the node's
 * velocity (0x4AB0E8), then, for each of its shape's (+4) parts (32 bytes: bone, end of its elements, box min at +8,
 * max at +0x14), that box in the bone's space (the inverse of the node's bone matrix, through 0x4F0F60): parts it
 * meets (x, y and z) have their elements (40 bytes, box at +0x10 / +0x1C) not yet taken (the object's flag word at
 * +0x34) tested too, and each one met gets a record {node (a handle: 0x4E73F8), object, its flag word}. A full list
 * ends it all.
 *
 * Per call, the PS3 code: the allocation 1, per object the velocity 1, per part an inverse and 0x4F0F60 1, per record
 * the handle 1 (~2000 parts a call in a city). Here: the allocation 1, per object 1, per record 1; the box goes into
 * a bone's space once per bone (parts in a row on the same bone share it) and the part / element tests are three
 * compares each: O(objects + parts + elements), no game call per part.
 * ================================================================================================================ */
struct CasterPlan { enum { kRoom = 0x100 }; uint32_t count; bool full; uint32_t rec[kRoom][3]; };
static Main3Stat s_statCasters = {"shadow_casters_in_box: parts and elements looked at"};

/* NaN bits: the swept box and the bone-space box use the ps3 ops (0x4F0F60's own order); the bone's inverse is
 * math3d's (its NaN bits only reach compares, which are false with any NaN as on the PS3); the records it appends
 * are integers. */
static void castersWalk(ppu_context* c, CasterPlan* plan)
{
    const Addr head = argInt(c, 3), box = argInt(c, 4), list = argInt(c, 7);
    const Vec back = vsub(zero(), argVec(c, 2));
    const Addr consts = tocWord(c, -0x7C40);
    StackFrame frame(c, 0x2A0 - 0x70);
    const Addr sp = (Addr)c->gpr[1];
    uint32_t planned = load32(list + 4), looked = 0, games = 0;
    const Vec boxLo = loadVec(box), boxHi = loadVec(box + 16);
    if (!plan) {
        store32(list + 0xC, 0x100);
        const Addr allocator = load32(consts - 0x7FE0);
        store32(sp + 0x74, 0); store32(sp + 0x70, 1); store32(sp + 0x78, allocator); store32(sp + 0x7C, 0xC00); store32(sp + 0x80, 0x10);
        c->gpr[3] = allocator; c->gpr[4] = sp + 0x7C;
        call(c, method(allocator, 0), 0x00260340);
        games++;
        store32(list, (uint32_t)c->gpr[3]);
    }
    for (Addr link = head;;) {
        const Addr object = load32(link);
        if (!object) break;
        link = object + 0x38;
        if (!load8(object + 0x2C)) continue;
        const Addr node = load32(object);
        if ((int8_t)load8(node + 0x158) > 3 && load32(node + 0xA8) != 0xFFFFFFFFu) continue;
        c->gpr[3] = node;
        callGame(c, kNodeVelocity, 0x002603A4);
        games++;
        const Vec sweep = vmul(back, argVec(c, 2));
        const Vec sweptHi = vadd(boxHi, maxNaN(ftz(sweep), zero())), sweptLo = vadd(boxLo, minNaN(ftz(sweep), zero()));
        nanVec(13, "shadow_casters_in_box", "swept box (min)", sweptLo);
        nanVec(13, "shadow_casters_in_box", "swept box (max)", sweptHi);
        const Addr shape = load32(object + 4), parts = shape + 0x10;
        const int32_t partCount = (int32_t)load32(parts + 4);
        if (partCount <= 0) continue;
        const Addr partBase = load32(parts), bones = load32(node + 0xF8), elements = load32(shape), flags = load32(object + 0x34);
        Addr lastBone = 0;
        Vec lo = zero(), hi = zero();
        int32_t from = 0;
        for (int32_t i = 0; i < partCount; i++) {
            looked++;
            const Addr part = partBase + 32u * (uint32_t)i;
            const int32_t to = (int32_t)load32(part + 4);
            const int32_t start = from;
            from = to;                                            /* the next part's elements start here */
            const Addr bone = (load32(part) + 1) * 64u + bones;
            if (bone != lastBone || i == 0) {                     /* the swept box in this bone's space */
                const Box b = boxThrough(inverse(loadMat4(bone)), sweptLo, sweptHi);
                lo = b.lo; hi = b.hi; lastBone = bone;
                nanVec(13, "shadow_casters_in_box", "box in the bone's space (min)", lo);
                nanVec(13, "shadow_casters_in_box", "box in the bone's space (max)", hi);
            }
            if (!greater3(hi, loadVecAnywhere(part + 8))) continue;
            if (!greater3(loadVecAnywhere(part + 0x14), lo)) continue;
            for (int32_t j = start; j < to; j++) {
                looked++;
                const Addr flag = flags + 4u * (uint32_t)j;
                if (load8(flag)) continue;
                const Addr element = elements + 40u * (uint32_t)j;
                if (!greater3(hi, loadVecAnywhere(element + 0x10))) continue;
                if (!greater3(loadVecAnywhere(element + 0x1C), lo)) continue;
                if (plan) {
                    if (planned == 0x100 || plan->count == CasterPlan::kRoom) { plan->full = true; return; }
                    planned++;
                    uint32_t* r = plan->rec[plan->count++];
                    r[0] = node; r[1] = object; r[2] = flag;
                    continue;
                }
                const uint32_t count = load32(list + 4);
                if (load32(list + 0xC) == count) { if (!plan) main3Count(s_statCasters, looked, games); return; }
                store32(list + 4, count + 1);
                const Addr rec = load32(list) + 12u * count;
                store32(rec + 8, 0); store32(rec, 0); store32(rec + 4, 0);
                if (node) {
                    store32(rec, node);
                    c->gpr[3] = node + 8; c->gpr[4] = rec;
                    callGame(c, kHandleAdd, 0x00260710);
                    games++;
                }
                store32(rec + 4, object);
                store32(rec + 8, flag);
            }
        }
    }
    if (!plan) main3Count(s_statCasters, looked, games);
}

/* ================================================================================================================
 * 0x4A1E30 (r3 a particle set E, r4 passed to the geometry builder): E's particles (+0xA0: 72 bytes each) made
 * into billboard records and sorted into E's buckets (+0xC0: 24 bytes each), then each bucket's geometry built
 * (0x49E458), all in frame memory (the allocator's block [r30-0x7FD8] pushed and popped around it).
 *
 * The world's owner ([[r30-0x7FE4]+0x1A74], may be none) gives a place (+0x320), a radius (+0x348 * +0x330), a
 * rate (0x49D664), a yaw (0x4A1DCC) and a layer (+0x34C: its bit picks the descriptors that go; layer 1 = "near"
 * mode, else the particle's own state 0/1/2, updated here from its height against the owner's, picks its bucket).
 * A particle (+0x44 flags: 8 dead, 4 attached, 2 own angle; +0x45 its descriptor, 96 bytes at [E+0x14]+0x100):
 * its colour (bytes +0x2C) times E's (+0xD8), its alpha and size eased over its life (descriptor +0 / +0xC curves;
 * an attached one past its life is released, 0x4A0E74), range-tested and pulled within the owner's radius
 * horizontally when asked, its alpha and size waved by the descriptor's two cycles (+0x18 / +0x28: value, period,
 * speed, kind 0 triangle / 1 ramp), then a 12-byte record {x y angle size as halves, RGBA bytes} with its index in
 * its bucket's list (at most 1000 a bucket). The set's count drops to the last particle still going; +0xD0 =
 * the lowest index released or past the end.
 *
 * Per call, the PS3 code: 10 calls a set (owner's rate and yaw, frame memory, two allocations, list setup, resize,
 * free, pop), one per bucket, one per released particle, and per particle 4 float_to_half calls and up to 2 fmodf
 * calls. Here: the same per set and per release, one per bucket that has records (an empty one returns at once in
 * 0x49E458: sys2, PS3_PC_PART_SKIPEMPTY=0 calls it for all); per particle none (the halves and fmodf here; fmodf's
 * error cases, an infinite time or a zero speed, still go to the game's). O(particles + buckets).
 * ================================================================================================================ */
struct ParticlePlan {
    enum { kRoom = 4096, kBuckets = 1024, kStates = 4096 };
    uint32_t emitted, states, newCount, lowest;
    bool skipped;                                                 /* too many buckets or records for the plan */
    uint16_t half[kRoom][4];
    uint8_t colour[kRoom][4];
    uint32_t bucketCount[kBuckets];
    struct { Addr particle; uint32_t state; } state[kStates];
};
static Main3Stat s_statParticles = {"particle_batch: particles looked at"};
static bool partSkipEmpty() { const char* e = getenv("PS3_PC_PART_SKIPEMPTY"); return !(e && e[0] == '0' && !e[1]); }
static const bool s_partSkipEmpty = partSkipEmpty();     /* (=0: every bucket goes to 0x49E458, as the game's pass) */

/* NaN bits: the vector steps use the ps3 ops (a NaN's bits reach the halves as 0x4F2D34 makes them); the FPU's age
 * and cycle phase start from integers and fmodf, so a NaN there can only come from a NaN constant or speed. */
static void particleBatch(ppu_context* c, ParticlePlan* plan)
{
    const Addr set = argInt(c, 3);
    const uint32_t passOn = argInt(c, 4);
    const Addr consts = tocWord(c, -0x7958);
    StackFrame frame(c, 0x330 - 0x70);
    const Addr sp = (Addr)c->gpr[1];
    uint32_t looked = 0, games = 0;

    /* the owner */
    uint32_t layerMask = 3;
    bool nearMode = false;
    int32_t layerState = -1;
    float yaw;
    Vec ownerPlace, radius = splatLane0(load32(consts - 0x7EF8)), rate = splatLane0(load32(consts - 0x7EF4));
    if (const Addr owner = load32(load32(consts - 0x7FE4) + 0x1A74)) {
        const uint32_t layer = load32(owner + 0x34C);
        if (layer != 0xFFFFFFFFu) layerMask = (layer & 63) < 32 ? 1u << (layer & 63) : 0u;
        const float r = loadFloat(owner + 0x348) * loadFloat(owner + 0x330);
        ownerPlace = loadVec(owner + 0x320);
        c->gpr[3] = owner;
        callGame(c, 0x0049D664, 0x004A1F84);
        const float rateNow = (float)c->fpr[1];
        c->gpr[3] = owner;
        callGame(c, 0x004A1DCC, 0x004A1F98);
        games += 2;
        yaw = (float)c->fpr[1];
        nearMode = load32(owner + 0x34C) == 1;
        layerState = nearMode ? -1 : 0;
        radius = splat(r);
        rate = splat(rateNow);
    } else {
        yaw = loadFloat(consts - 0x7FEC);
        ownerPlace = zero();
    }

    const uint32_t now = load32(load32(consts - 0x8000) + 0x24);
    const Vec full = splatLane0(load32(consts - 0x7EEC)), kOne = loadVec(load32(consts - 0x7EE8));
    const float ticks = loadFloat(consts - 0x7EE4), lifeStart = loadFloat(consts - 0x7EDC), zeroF = loadFloat(consts - 0x7FEC);
    const float since = (float)(int32_t)(now - load32(set + 0xDC)) * ticks;
    const Vec perByte = recipVmx(full);
    const Vec setColour = vmul(perByte, _mm_setr_ps((float)load8(set + 0xD8), (float)load8(set + 0xD9), (float)load8(set + 0xDA), (float)load8(set + 0xDB)));
    const bool radiusSet = _mm_movemask_ps(_mm_cmpge_ps(ftz(radius), zero())) == 15;
    const Addr descriptors = load32(set + 0x14);
    const Vec limits = loadVec(load32(consts - 0x7EBC)), lo = lane<0>(limits), hi = lane<1>(limits);
    const Vec half = splatLane0(load32(consts - 0x7EB4)), twice = splatLane0(load32(consts - 0x7EB8));
    const Vec pullFloor = splatLane0(load32(consts - 0x7ED0)), fixedRate = splatLane0(load32(consts - 0x7EF4));
    const float cycleOn = loadFloat(consts - 0x7ECC), cycleScale = loadFloat(consts - 0x7EC4);
    const float worldScale = loadFloat(load32(consts - 0x7FE4) + 0x1A70);
    const float belowA = loadFloat(consts - 0x7EB0), aboveB = loadFloat(consts - 0x7EA8), aboveC = loadFloat(consts - 0x7EA0), aboveD = loadFloat(consts - 0x7E98);

    /* frame memory: the records (12 bytes a particle) and a 0x7E0-byte index list a bucket */
    if (!plan) {
        const Addr allocator = load32(consts - 0x7FD8);
        c->gpr[3] = allocator;
        callGame(c, 0x004CF5A4, 0x004A20E0);
        const Addr frameMemory = load32(consts - 0x7FD8);
        store32(sp + 0x114, 0); store32(sp + 0x12C, 0xFFFFFFFFu); store32(sp + 0x11C, 0xFFFFFFFFu); store32(sp + 0x124, 0);
        const uint32_t particles = load32(set + 0xA4);
        store32(sp + 0x128, 5); store32(sp + 0x174, 0); store32(sp + 0x170, 1); store32(sp + 0x118, 5); store32(sp + 0x12C, particles);
        store32(sp + 0x17C, particles * 12u); store32(sp + 0x110, 0); store32(sp + 0x120, 0); store32(sp + 0x178, frameMemory); store32(sp + 0x180, 0x10);
        c->gpr[3] = frameMemory; c->gpr[4] = sp + 0x17C;
        call(c, method(frameMemory, 0), 0x004A2160);
        const uint32_t buckets = load32(set + 0xC4);
        store32(sp + 0x11C, buckets); store32(sp + 0x120, (uint32_t)c->gpr[3]);
        store32(sp + 0x188, 0); store32(sp + 0x184, 1); store32(sp + 0x18C, frameMemory); store32(sp + 0x194, 0x10); store32(sp + 0x190, buckets * 0x7E0u);
        c->gpr[3] = frameMemory; c->gpr[4] = sp + 0x190;
        call(c, method(frameMemory, 0), 0x004A21B4);
        store32(sp + 0x110, (uint32_t)c->gpr[3]);
        c->gpr[3] = sp + 0x110; c->gpr[4] = (uint64_t)(int64_t)(int32_t)load32(set + 0xC4);
        callGame(c, 0x006E1760, 0x004A21CC);
        games += 4;
    } else {
        plan->emitted = plan->states = 0; plan->skipped = false;
        plan->lowest = load32(set + 0xD0);
        const uint32_t buckets = load32(set + 0xC4);
        if (buckets > ParticlePlan::kBuckets) { plan->skipped = true; return; }
        memset(plan->bucketCount, 0, sizeof plan->bucketCount);
    }

    /* fmodf (0x622830): exact here; an infinite x or a zero y is the game's (its error), a NaN operand comes back */
    auto fmodGame = [&](float x, float y, uint32_t ret) {
        if (x != x) return x;
        if (y != y) return y;
        if (__builtin_isinf(x) || y == 0.0f) {
            c->fpr[1] = (double)x; c->fpr[2] = (double)y;
            callGame(c, kFmod, ret);
            games++;
            return (float)c->fpr[1];
        }
        return exact_fmodf(x, y);                                 /* x = 0 or y infinite: x */
    };
    /* a cycle's wave at this moment: 0..1 */
    auto cycleWave = [&](Addr cycle, float period, Addr particle, uint32_t ret) {
        const float speed = loadFloat(cycle + 8);
        const float phase = fmodGame(fmadds((float)load8(particle + 0x46), speed * cycleScale, since), speed, ret);
        const Vec t = maxNaN(minNaN(splat(phase / period), hi), lo);
        const uint32_t kind = load32(cycle + 0xC);
        if (kind == 0) return vmul(vsub(half, absolute(vsub(half, t))), twice);
        return kind == 1 ? t : zero();
    };

    int32_t last = -1;
    for (int32_t i = 0; i < (int32_t)load32(set + 0xA4); i++) {
        looked++;
        const Addr p = load32(set + 0xA0) + 0x48u * (uint32_t)i;
        const uint32_t flags = load8(p + 0x44);
        if (flags & 8) continue;
        const Addr d = load32(descriptors + 0x100) + 96u * load8(p + 0x45);
        const Vec own = _mm_setr_ps((float)load8(p + 0x2C), (float)load8(p + 0x2D), (float)load8(p + 0x2E), (float)load8(p + 0x2F));
        Vec size = splat(loadFloat(p + 0x20));
        const Vec colour = vmul(vmul(perByte, own), setColour);
        Vec alpha = lane<3>(colour);
        const bool attached = (flags >> 2) & 1;
        const Addr ease = attached ? d + 0xC : d;
        const float age = fmadds((float)(int32_t)(now - load32(p + 0x34)), ticks, lifeStart), life = loadFloat(ease + 8);
        if (first(ftz(splat(life))) > first(ftz(splat(age)))) {
            const Vec t = minNaN(vmul(recipVmx(splat(life)), splat(age)), kOne);
            const Vec k = attached ? t : vsub(kOne, t);
            alpha = vmadd(vsub(splat(loadFloat(ease)), alpha), k, alpha);
            size = vmadd(vsub(splat(loadFloat(ease + 4)), size), k, size);
        } else if (attached) {
            if (plan) {
                if ((int32_t)i <= (int32_t)plan->lowest) plan->lowest = (uint32_t)i;
            } else {
                c->gpr[3] = set; c->gpr[4] = p;
                callGame(c, 0x004A0E74, 0x004A2844);
                games++;
            }
            continue;
        }
        last = i;
        if ((layerMask & load32(d + 0x40)) == 0) continue;
        int32_t state = layerState;
        if (state == -1) {                                        /* the particle's height state against the owner's */
            const float dz = loadFloat(p + 8) - laneOf<2>(ownerPlace);
            if (!plan) nanValue(17, "particle_batch", "particle height over the owner (its state)", dz);
            const int32_t was = (int32_t)load32(p + 0x38);
            state = was;
            /* each test in the game's sense (fcmpu: a NaN height keeps or takes the state as there) */
            if (was == 1) state = dz < belowA ? 2 : !(dz < aboveC) ? 1 : 0;
            else if (was == 2) state = dz > aboveB ? 1 : dz > aboveD ? 0 : 2;
            else if (was == 0) state = dz < belowA ? 2 : dz > aboveB ? 1 : 0;
            if (state != was) {
                if (plan) {
                    if (plan->states < ParticlePlan::kStates) { plan->state[plan->states].particle = p; plan->state[plan->states++].state = (uint32_t)state; }
                } else store32(p + 0x38, (uint32_t)state);
            }
        }
        const Addr bucket = load32(load32(set + 0xB0) + 12u * load8(p + 0x45) + 4u * (uint32_t)state);
        if (!bucket) continue;
        Vec place = loadVecAnywhere(p);
        const float nearest = loadFloat(p + 0x24);
        bool ranged = false;
        if (load8(p + 0x47) && nearMode) ranged = !(nearest < zeroF) || !(loadFloat(d + 0x44) < zeroF);
        const bool pull = radiusSet && load8(d + 0x58) != 0;
        if (ranged || pull) {                                     /* across, to the owner at the particle's height */
            const Vec centre = _mm_blend_ps(ownerPlace, place, 4);
            const Vec across = vsub(place, centre);
            const float d2 = squaredLength3(across);
            const float distance = d2 > kFltMin ? __builtin_sqrtf(d2) : 0.0f;
            if (ranged) {
                const float farthest = loadFloat(d + 0x44);
                if (!(farthest < zeroF) && distance > farthest) continue;
                if (!(nearest < zeroF) && distance < nearest) continue;
            }
            if (pull) {
                const Vec ratio = vmul(recipVmx(maxNaN(splat(distance), pullFloor)), minNaN(splat(distance), radius));
                place = vmadd(ratio, across, centre);
            }
        }
        Vec sizeNow = size;
        if (!(loadFloat(d + 0x1C) < cycleOn)) {
            const Vec w = cycleWave(d + 0x18, loadFloat(d + 0x1C), p, 0x004A2A94);
            alpha = vmadd(vsub(splat(loadFloat(d + 0x18)), alpha), w, alpha);
        }
        if (!(loadFloat(d + 0x2C) < cycleOn)) {
            const Vec w = cycleWave(d + 0x28, loadFloat(d + 0x2C), p, 0x004A2B58);
            sizeNow = vmadd(vsub(splat(loadFloat(d + 0x28)), size), w, size);
        }
        const Vec rgba = _mm_blend_ps(colour, maxNaN(minNaN(alpha, hi), lo), 8);
        const Vec scaleRate = load8(d + 0x59) ? fixedRate : rate;
        const float angle = (load8(p + 0x44) & 2) ? loadFloat(p + 0x28) : yaw;
        const float drawSize = first(vmul(sizeNow, scaleRate));
        const Vec world = vmul(place, splat(worldScale));
        const uint32_t index = (uint32_t)((int32_t)(bucket - load32(set + 0xC0)) >> 3) * 0xAAAAAAABu, offset = index * 0x7E0u;
        if (plan) {
            if (index >= ParticlePlan::kBuckets) { plan->skipped = true; return; }
            if ((int32_t)plan->bucketCount[index] > 999) continue;
        } else if ((int32_t)load32(load32(sp + 0x110) + offset + 4) > 999) continue;

        alignas(16) float bytes[4];
        _mm_store_ps(bytes, vadd(vmul(rgba, full), half));          /* +0.5, then truncated (fctidz): rounded */
        const uint16_t h[4] = {toHalf(laneOf<0>(world)), toHalf(laneOf<1>(world)), toHalf(angle), toHalf(drawSize)};
        if (plan) {
            if (plan->emitted == ParticlePlan::kRoom) { plan->skipped = true; return; }
            for (int k = 0; k < 4; k++) { plan->half[plan->emitted][k] = h[k]; plan->colour[plan->emitted][k] = (uint8_t)toInt64Truncated((double)bytes[k]); }
            plan->emitted++;
            plan->bucketCount[index]++;
            continue;
        }
        if (g_nanCheck) {                                         /* the floats before they become halves and bytes */
            nanValue(17, "particle_batch", "particle x (half)", laneOf<0>(world));
            nanValue(17, "particle_batch", "particle y (half)", laneOf<1>(world));
            nanValue(17, "particle_batch", "particle angle (half)", angle);
            nanValue(17, "particle_batch", "particle size (half)", drawSize);
            nanVec(17, "particle_batch", "particle colour (bytes)", _mm_load_ps(bytes));
        }
        const uint32_t n = load32(sp + 0x124);
        const Addr record = load32(sp + 0x120) + 12u * n;
        store32(sp + 0x124, n + 1);
        for (int k = 0; k < 4; k++) store16(record + 2 * k, h[k]);
        for (int k = 0; k < 4; k++) store8(record + 8 + k, (uint8_t)toInt64Truncated((double)bytes[k]));
        const Addr list = load32(sp + 0x110) + offset;
        const uint32_t count = load32(list + 4);
        const Addr at = load32(list);
        store32(list + 4, count + 1);
        store16(at + 2 * count, (uint16_t)n);
    }

    if (plan) {
        const int32_t count = (int32_t)load32(set + 0xA4);
        plan->newCount = (uint32_t)(last + 1 < count ? last + 1 : count);
        if ((int32_t)plan->newCount < (int32_t)plan->lowest) plan->lowest = plan->newCount;
        return;
    }
    c->gpr[3] = set + 0xA0; c->gpr[4] = (uint64_t)(int64_t)(last + 1);
    callGame(c, 0x006E2E24, 0x004A266C);
    {
        const uint32_t n = load32(set + 0xA4), m = load32(set + 0xD0);
        store32(set + 0xD0, (int32_t)m <= (int32_t)n ? m : n);
    }
    /* each bucket's geometry (0x49E458); one without records returns at once there (its list's count, +4, is 0), so
     * it is not called: the game calls it for every bucket, most of them empty */
    int32_t built = 0;
    for (int32_t j = 0; j < (int32_t)load32(set + 0xC4); j++) {
        const Addr list = load32(sp + 0x110) + 0x7E0u * (uint32_t)j;
        if (s_partSkipEmpty && load32(list + 4) == 0) continue;
        c->gpr[3] = load32(set + 0xC0) + 0x18u * (uint32_t)j; c->gpr[4] = passOn; c->gpr[5] = sp + 0x120;
        c->gpr[6] = list;
        callGame(c, 0x0049E458, 0x004A26D0);
        built++;
    }
    c->gpr[3] = sp + 0x120;
    callGame(c, 0x006E2408, 0x004A26EC);
    c->gpr[3] = sp + 0x110;
    callGame(c, 0x006E1858, 0x004A26F8);
    c->gpr[3] = load32(consts - 0x7FD8);
    callGame(c, 0x004CF884, 0x004A2704);
    games += 4 + (uint32_t)built;
    main3Count(s_statParticles, looked, games);
}

/* ================================================================================================================
 * 0x1B8BEC (r3 object, r4 light handle, v2 / v3 two points (the light's place and the lit point), r9 -> the point
 * the light is measured to, r10 -> the light's colour there)
 *
 * The light's record ([r4+4] & ~15): its colour (+0x58, or +0x64 when 0x12D53C says so) made linear (the SDK's
 * powf4, inlined: x <= thr ? x*c : pow(x*a + b, y)), times the handle's byte +2 over a scale; or, for an object
 * whose node's type (method +0x10, +4) is 0xAB, that type's own colour (+0x190) made linear. Below a floor in
 * x, y and z, or masked off (0x9DBB0 with +0xA4, done here), the colour is 0. Else the object part's matrix
 * (0x662EF0) and the light's kind (+0x50): 1 a ball (the distance falls off between two radii: the matrix's z length
 * times +0x88 times +0x80 / +0x84), 2 a cone (0x1B655C), 3 a box (the point of a box of half sizes +0x90 in the
 * matrix's space nearest to the light's place, its distance to that place falling off over +0x8C); the colour is
 * scaled by the square of 1 - the falloff. Other kinds write nothing more. *r9 is v3, or the box's nearest point.
 *
 * Per call, the PS3 code: 0x12D53C, the node's type, 0x9DBB0, 0x662EF0 (and 0x1B655C for a cone). Here: the same
 * but 0x9DBB0 (its mask bit read here). O(1).
 * ================================================================================================================ */
/* sRGB -> linear of one lane, as the game's inlined powf4 (model_draws.cpp's decode of the same code): x <= thr ?
 * x*c : pow(x*a + b, y), with that function's edges: the power of a NaN is the NaN itself, an exponent of 0 gives 1,
 * results from 2^-126 down are 0 and from 2^128 on infinity, a negative base gives |base|^y (negative when y is an
 * odd whole number). The PS3 used polynomials for log2 and exp2; these are the exact ones (the last bit may differ). */
static inline uint32_t linearOf(uint32_t xBits, float y, float c, float a, float b, float thr)
{
    const float x = floatOf(flushBits(xBits));
    if (thr >= x) return flushBits(bitsOf(x * c + 0.0f));
    if (y == 0.0f) return 0x3F800000u;
    const float t = floatOf(flushBits(bitsOf((float)((double)x * a + b))));
    if (t != t) return bitsOf(t);
    const double l = log2(fabs((double)t)), power = l == 0 && t > 0 ? 0.0 : (double)y * l;
    uint32_t out = power != power ? 0x7FC00000u : power >= 128 ? 0x7F800000u : power <= -126 ? 0u : bitsOf((float)exp2(power));
    const float ay = fabsf(y);
    const uint32_t whole = ay != ay ? 0u : ay >= 4294967296.0f ? 0xFFFFFFFFu : (uint32_t)ay;
    if ((bitsOf(t) & 0x80000000u) && (whole & 1u)) out ^= 0x80000000u;
    return out;
}
struct Linear { alignas(16) float y[4], c[4], a[4], b[4], thr[4]; };
static Vec linearColour(Vec x, const Linear& k)
{
    alignas(16) uint32_t in[4], out[4];
    _mm_store_si128((__m128i*)in, _mm_castps_si128(x));
    for (int i = 0; i < 4; i++) out[i] = linearOf(in[i], k.y[i], k.c[i], k.a[i], k.b[i], k.thr[i]);
    return _mm_castsi128_ps(_mm_load_si128((const __m128i*)out));
}
static Main3Stat s_statLight = {"light_contribution: lights"};

/* NaN bits: the colour's powf keeps the game's NaN choice (linearOf), the scaling uses the ps3 ops; the box's nearest
 * point goes through math3d's SSE transform / inverse, whose NaN bits differ only where the point is a fault anyway
 * (the check reports it). Returns whether *r10 was written. */
static bool lightContribution(ppu_context* c)
{
    const Addr object = argInt(c, 3), handle = argInt(c, 4), pointOut = argInt(c, 9), out = argInt(c, 10);
    const Vec from = argVec(c, 2), to = argVec(c, 3);
    StackFrame frame(c, 0x270 - 0x70);
    const Addr sp = (Addr)c->gpr[1];
    const Addr light = load32(handle + 4) & ~15u;
    const Addr consts = tocWord(c, -0x7D00);
    uint32_t games = 1;
    storeVec(sp + 0x2C0, to);                                     /* (the caller's parameter area, as the original) */
    storeVec(sp + 0x2B0, from);
    storeVec(pointOut, to);
    c->gpr[3] = load32(consts - 0x7CB4);
    callGame(c, 0x0012D53C, 0x001B8CC4);
    const Addr colourAt = (uint32_t)c->gpr[3] ? light + 0x58 : light + 0x64;
    Linear k;
    _mm_store_ps(k.y, loadVec(load32(consts - 0x7D6C)));
    _mm_store_ps(k.c, loadVec(load32(consts - 0x7D78)));
    _mm_store_ps(k.a, loadVec(load32(consts - 0x7D74)));
    _mm_store_ps(k.b, loadVec(load32(consts - 0x7D70)));
    _mm_store_ps(k.thr, loadVec(load32(consts - 0x7D00)));
    const Vec oneV = loadVec(load32(consts - 0x7C9C));
    Vec colour;
    bool own = false;
    if (const Addr node = load32(object + 0x50)) {
        c->gpr[3] = node;
        call(c, method(node, 0x10), 0x001B8FE8);
        games++;
        const Addr type = (Addr)c->gpr[3];
        if (load32(type + 4) == 0xAB) { colour = linearColour(loadVec(type + 0x190), k); own = true; }
    }
    if (!own)
        colour = vmul(recipVmx(splatLane0(load32(consts - 0x7C44))), vmul(linearColour(loadVecAnywhere(colourAt), k), splat((float)load8(handle + 2))));
    nanVec(13, "light_contribution", "light colour (linear)", colour);
    const Vec size = absolute(ftz(colour));
    const float most = first(maxNaN(maxNaN(lane<0>(size), lane<1>(size)), lane<2>(size)));
    if (first(ftz(splatLane0(load32(consts - 0x7C40)))) > most) { storeVec(out, zero()); main3Count(s_statLight, 1, games); return true; }
    /* 0x9DBB0: the light's mask word (+0xA4) has the bit the world's state names (a shift of 32..63: none) */
    {
        const uint32_t shift = load32(load32(tocWord(c, -0x7ECC) - 0x7FF8) + 0x58);
        const uint32_t bit = (shift & 0x20) ? 0u : 1u << (shift & 31);
        if (bit & load32(light + 0xA4)) { storeVec(out, zero()); main3Count(s_statLight, 1, games); return true; }
    }
    c->gpr[3] = sp + 0xB0; c->gpr[4] = object; c->gpr[5] = handle;
    callGame(c, 0x00662EF0, 0x001B9324);
    games++;
    const Mat4 m = loadMat4(sp + 0xB0);
    const float oneF = loadFloat(consts - 0x7FCC), zeroF = loadFloat(consts - 0x7FE0);
    float falloff;
    switch (load32(light + 0x50)) {
    case 1: {                                                     /* a ball */
        const Vec bands = vmul(vmul(splat(length3(m.z)), splat(loadFloat(light + 0x88))), loadVecAnywhere(light + 0x80));
        const float inner = laneOf<0>(bands), range = first(vsub(lane<1>(bands), lane<0>(bands)));
        const float distance = length3(vsub(to, from));
        float r;
        if (!(range < loadFloat(consts - 0x7DC8))) r = first(vmul(recipVmx(splat(range)), vsub(splat(distance), splat(inner))));   /* (a NaN range: as there) */
        else r = inner >= distance ? 0.0f : laneOf<0>(oneV);
        falloff = oneF - clamp01(r, oneF, zeroF);
        break;
    }
    case 2: {                                                     /* a cone: the game's 0x1B655C */
        setVec(c, 2, from); setVec(c, 3, to); setVec(c, 4, vsub(zero(), m.z));
        setVec(c, 5, vmul(vmul(splat(length3(m.z)), splat(loadFloat(light + 0x88))), loadVecAnywhere(light + 0x80)));
        setVec(c, 6, loadVecAnywhere(light + 0x70));
        nanVec(13, "light_contribution", "cone radii", argVec(c, 5));
        callGame(c, 0x001B655C, 0x001B9784);
        games++;
        storeVec(out, vmul(colour, argVec(c, 2)));
        main3Count(s_statLight, 1, games);
        return true;
    }
    case 3: {                                                     /* a box: its point nearest to the light's place */
        const Vec half = loadVecAnywhere(light + 0x90);
        Vec local = ftz(transform(inverse(m), from));
        local = _mm_blend_ps(maxNaN(minNaN(local, ftz(half)), vsub(zero(), half)), oneV, 8);
        const Vec nearest = ftz(transform(m, local));
        storeVec(pointOut, nearest);
        const float r = first(vmul(recipVmx(splat(loadFloat(light + 0x8C))), splat(length3(vsub(nearest, from)))));
        falloff = oneF - clamp01(r, oneF, zeroF);
        break;
    }
    default:
        main3Count(s_statLight, 1, games);
        return false;
    }
    storeVec(out, vmul(colour, vmul(splat(falloff), splat(falloff))));
    main3Count(s_statLight, 1, games);
    return true;
}

}   /* namespace rw */

/* ================================================================================================================
 * the entries
 * ================================================================================================================ */
void dispatch_entity_components(ppu_context* c)
{
    rw::trace(rw::kFnDispatch, rw::kAtPcIn, c);
    rw::dispatchComponents(c);
    rw::trace(rw::kFnDispatch, rw::kAtPcOut, c);
}

void object_cull_and_submit(ppu_context* c)
{
    rw::trace(rw::kFnCull, rw::kAtPcIn, c);
    const uint64_t lr = c->lr;
    const int32_t r = rw::cullAndSubmit(c, 0);
    returnInt(c, r);
    c->lr = lr;
    rw::trace(rw::kFnCull, rw::kAtPcOut, c);
}

void shadow_casters_in_box(ppu_context* c)
{
    rw::trace(rw::kFnCasters, rw::kAtPcIn, c);
    const uint64_t lr = c->lr;
    rw::castersWalk(c, 0);
    c->lr = lr;
    rw::trace(rw::kFnCasters, rw::kAtPcOut, c);
}

void light_contribution(ppu_context* c)
{
    rw::trace(rw::kFnLight, rw::kAtPcIn, c);
    const uint64_t lr = c->lr;
    const Addr point = argInt(c, 9), out = argInt(c, 10);
    if (rw::lightContribution(c)) nanVecs(13, "light_contribution", "light colour at the object (*r10)", out, 1);
    nanVecs(13, "light_contribution", "nearest point to the light (*r9)", point, 1);
    c->lr = lr;
    rw::trace(rw::kFnLight, rw::kAtPcOut, c);
}

void particle_batch(ppu_context* c)
{
    rw::trace(rw::kFnParticles, rw::kAtPcIn, c);
    const uint64_t lr = c->lr;
    rw::particleBatch(c, 0);
    c->lr = lr;
    rw::trace(rw::kFnParticles, rw::kAtPcOut, c);
}

/* ================================================================================================================
 * the checks (PS3_PC_MAIN1_CHECK). Each runs the PC version first on a copy of the registers, writing nothing the
 * game reads (it keeps what it would write), then the game's own version, whose results are the ones kept; no PC
 * pass runs inside another (main_thread.cpp's s_busy), and none calls itself.
 * ================================================================================================================ */
RenderWorkCheck g_renderWorkCheck;

void object_cull_check(ppu_context* c, ppu_hook_body body)
{
    RenderWorkCheck& k = g_renderWorkCheck;
    static __thread rw::CullPlan plan;
    static __thread rw::DispatchSeen seen;
    const ppu_context entry = *c;
    k.cullCalls++;
    plan.count = 0;
    rw::trace(rw::kFnCull, rw::kAtPcIn, c);
    const int32_t r = rw::cullAndSubmit(c, &plan);              /* (it may wait for the plane job, as the game's would) */
    *c = entry;                                                  /* (on c, not a copy: game_memory.h, "check passes") */
    rw::trace(rw::kFnCull, rw::kAtDryDone, c);
    seen.count = 0;
    rw::s_dispatchSeen = argInt(&entry, 6) == 0 ? &seen : 0;
    runBody(c, body);
    rw::s_dispatchSeen = 0;
    rw::trace(rw::kFnCull, rw::kAtGameDone, c);
    const int32_t game = (int32_t)(uint32_t)c->gpr[3];
    bool wrong = game != r;
    if (seen.count) {
        k.cullPartsSeen += seen.count;
        bool parts = seen.count != plan.count;
        for (uint32_t i = 0; !parts && i < plan.count; i++) parts = seen.part[i] != plan.part[i];
        if (parts) { k.cullPartsWrong++; wrong = true; }
    }
    if (wrong) {
        k.cullWrong++;
        if (k.cullShown++ < 8)
            fprintf(stderr, "[main1-check] object_cull(%08X view %08X how %u): game r3 %d parts %u, pc r3 %d parts %u\n", argInt(&entry, 3),
                    argInt(&entry, 4), argInt(&entry, 6), game, seen.count, r, plan.count);
    }
}

void shadow_casters_check(ppu_context* c, ppu_hook_body body)
{
    RenderWorkCheck& k = g_renderWorkCheck;
    static __thread rw::CasterPlan plan;
    const ppu_context entry = *c;
    const Addr list = argInt(c, 7);
    k.castCalls++;
    plan.count = 0; plan.full = false;
    rw::trace(rw::kFnCasters, rw::kAtPcIn, c);
    rw::castersWalk(c, &plan);
    *c = entry;                                                  /* (on c, not a copy: game_memory.h, "check passes") */
    rw::trace(rw::kFnCasters, rw::kAtDryDone, c);
    const uint32_t before = load32(list + 4);
    runBody(c, body);
    rw::trace(rw::kFnCasters, rw::kAtGameDone, c);
    const uint32_t after = load32(list + 4), made = after - before;
    k.castEntries += made;
    bool wrong = made != plan.count;
    const Addr records = load32(list);
    for (uint32_t i = 0; !wrong && i < made; i++)
        for (uint32_t w = 0; w < 3; w++)
            if (load32(records + 12u * (before + i) + 4 * w) != plan.rec[i][w]) wrong = true;
    if (wrong) {
        k.castWrong++;
        if (k.castShown++ < 8)
            fprintf(stderr, "[main1-check] shadow_casters(head %08X list %08X): game appended %u, pc %u%s\n", argInt(&entry, 3), list, made,
                    plan.count, plan.full ? " (pc: full)" : "");
    }
}

/* the halves the game's 0x4A1E30 makes, as 0x4F2D34 gets them (its hook slot, for the time of one call) */
namespace rw {
struct HalvesSeen { enum { kRoom = 4 * ParticlePlan::kRoom }; uint32_t count; uint16_t half[kRoom]; };
static __thread HalvesSeen* s_halvesSeen;
static ppu_hook_fn s_halfHookBefore;
static void noteHalf(ppu_context* c, ppu_hook_body body)
{
    const uint32_t from = (uint32_t)c->lr;                      /* only the four calls of 0x4A1E30's own */
    if (HalvesSeen* s = s_halvesSeen)
        if (s->count < HalvesSeen::kRoom && (from == 0x004A28D8 || from == 0x004A28F4 || from == 0x004A2904 || from == 0x004A291C))
            s->half[s->count++] = toHalf((float)c->fpr[1]);
    const ppu_hook_fn before = s_halfHookBefore;
    if (before && before != noteHalf) before(c, body); else runBody(c, body);
}
}   /* namespace rw */

/* (2026-12-21, main3: the check runs stopped inside the game's pass of the first call, with or without the halves' hook,
 * when the PC pass ran first; cause open.) So the check now runs the game's pass FIRST, as the game would without a
 * check, with the set (+0 .. +0xE0) and its particles (72 bytes each) kept from before: then the PC pass runs on that
 * input put back (writing nothing), and the game's results are put back again before they are compared. Nothing of
 * the PC pass reaches the game. PS3_PC_RW_PARTORDER=1: the old order (the PC pass first).
 * Where a stop is: in check mode the first call of each of the game pass's callees 0x6E1760 / 0x6E2E24 / 0x49E458 /
 * 0x6E2408 / 0x6E1858 inside the check prints a line (render-work "steps"). PS3_PC_RW_HALVES=0 compares without the
 * hook on 0x4F2D34, PS3_PC_RW_PARTCHECK=0 runs the PC code unchecked. */
static int envSwitch(const char* name, int fallback) { const char* e = getenv(name); return e && *e ? atoi(e) : fallback; }
static const int s_rwHalves = envSwitch("PS3_PC_RW_HALVES", 1), s_rwPartCheck = envSwitch("PS3_PC_RW_PARTCHECK", 1), s_rwPartOrder = envSwitch("PS3_PC_RW_PARTORDER", 0);
namespace rw {
/* the game pass's steps, first call each (check mode only; the slots chain to what was there) */
enum { kStepCount = 5 };
static const uint32_t kStep[kStepCount] = {0x006E1760, 0x006E2E24, 0x0049E458, 0x006E2408, 0x006E1858};
static const char* const kStepName[kStepCount] = {"bucket lists set up (0x6E1760)", "count cut (0x6E2E24)", "a bucket's geometry (0x49E458)",
                                                  "records freed (0x6E2408)", "bucket lists freed (0x6E1858)"};
static ppu_hook_fn s_stepBefore[kStepCount];
static uint8_t s_stepSeen[kStepCount];
static __thread int t_inPartCheck;
template <int K> static void noteStep(ppu_context* c, ppu_hook_body body)
{
    uint8_t none = 0;
    if (t_inPartCheck && __atomic_compare_exchange_n(&s_stepSeen[K], &none, 1, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
        fprintf(stderr, "[render-work] particle_batch check, the game's pass: first %s, in\n", kStepName[K]);
        fflush(stderr);
    }
    if (s_stepBefore[K]) s_stepBefore[K](c, body); else runBody(c, body);
    if (t_inPartCheck && s_stepSeen[K] == 1) {
        s_stepSeen[K] = 2;
        fprintf(stderr, "[render-work] particle_batch check, the game's pass: first %s, out\n", kStepName[K]);
        fflush(stderr);
    }
}
static void stepsInstall()
{
    static bool done;
    if (done) return;
    done = true;
    const ppu_hook_fn hooks[kStepCount] = {noteStep<0>, noteStep<1>, noteStep<2>, noteStep<3>, noteStep<4>};
    for (int k = 0; k < kStepCount; k++) { s_stepBefore[k] = ppu_hook_get(kStep[k]); ppu_hook_set(kStep[k], hooks[k]); }
}
/* the set and its particles as they were before the game's pass */
struct PartKeep { enum { kParticles = 4096 }; Addr set, particles; uint32_t count; uint8_t head[0xE0]; uint8_t body[kParticles * 0x48]; };
static bool keepSet(PartKeep& k, Addr set)
{
    k.set = set; k.particles = load32(set + 0xA0); k.count = load32(set + 0xA4);
    if (k.count > PartKeep::kParticles || !k.particles) return false;
    memcpy(k.head, vm_base + set, sizeof k.head);
    memcpy(k.body, vm_base + k.particles, k.count * 0x48u);
    return true;
}
static void putSet(const PartKeep& k)
{
    memcpy(vm_base + k.set, k.head, sizeof k.head);
    memcpy(vm_base + k.particles, k.body, k.count * 0x48u);
}
}   /* namespace rw */

void particle_batch_check(ppu_context* c, ppu_hook_body body)
{
    if (!s_rwPartCheck) { particle_batch(c); return; }
    RenderWorkCheck& k = g_renderWorkCheck;
    static rw::ParticlePlan plan;
    static rw::HalvesSeen seen;
    static rw::PartKeep before, after;
    const ppu_context entry = *c;
    const Addr set = argInt(c, 3);
    k.partCalls++;
    rw::stepsInstall();
    rw::trace(rw::kFnParticles, rw::kAtPcIn, c);
    const bool pcFirst = s_rwPartOrder == 1;
    if (pcFirst) {
        rw::particleBatch(c, &plan);
        *c = entry;                                              /* (on c, not a copy: game_memory.h, "check passes") */
        rw::trace(rw::kFnParticles, rw::kAtDryDone, c);
    }
    const bool kept = pcFirst || rw::keepSet(before, set);
    seen.count = 0;
    const ppu_hook_fn hookBefore = s_rwHalves ? ppu_hook_get(0x004F2D34) : 0;
    rw::s_halfHookBefore = hookBefore == rw::noteHalf ? 0 : hookBefore;
    const bool watched = s_rwHalves && ppu_hook_set(0x004F2D34, rw::noteHalf) != 0;
    rw::s_halvesSeen = &seen;
    rw::t_inPartCheck = 1;
    runBody(c, body);
    rw::t_inPartCheck = 0;
    rw::s_halvesSeen = 0;
    if (watched) ppu_hook_set(0x004F2D34, rw::s_halfHookBefore);
    rw::trace(rw::kFnParticles, rw::kAtGameDone, c);
    if (!kept) { k.partSkipped++; return; }
    if (!pcFirst) {                                              /* the PC pass on the input the game had, then the game's results back */
        if (!rw::keepSet(after, set) || after.particles != before.particles) { k.partSkipped++; return; }
        rw::putSet(before);
        const ppu_context game = *c;                             /* (the game's result context must survive) */
        *c = entry;
        rw::particleBatch(c, &plan);
        *c = game;
        rw::putSet(after);
        rw::trace(rw::kFnParticles, rw::kAtDryDone, c);
    }
    if (plan.skipped) { k.partSkipped++; return; }
    k.partRecords += plan.emitted;
    const char* what = 0;
    if (load32(set + 0xA4) != plan.newCount) what = "count";
    else if (load32(set + 0xD0) != plan.lowest) what = "lowest released";
    for (uint32_t i = 0; !what && i < plan.states; i++)
        if (load32(plan.state[i].particle + 0x38) != plan.state[i].state) what = "a particle's state";
    if (!what && watched) {
        if (seen.count != 4 * plan.emitted) what = "records";
        for (uint32_t i = 0; !what && i < seen.count; i++) {
            const int32_t a = seen.half[i], b = plan.half[i / 4][i % 4];
            if (a != b && a != b + 1 && a != b - 1) what = "a record's halves";
        }
    }
    if (what) {
        k.partWrong++;
        if (k.partShown++ < 8)
            fprintf(stderr, "[main1-check] particle_batch(%08X): %s differs (game: count %u lowest %u halves %u; pc: count %u lowest %u records %u)\n", set, what,
                    load32(set + 0xA4), load32(set + 0xD0), seen.count, plan.newCount, plan.lowest, plan.emitted);
    }
}

void render_work_check_report()
{
    const RenderWorkCheck& k = g_renderWorkCheck;
    if (k.cullCalls)
        fprintf(stderr, "[main1-check] object_cull: %llu calls, %llu not the same (%llu parts seen, %llu calls with other parts)\n",
                (unsigned long long)k.cullCalls, (unsigned long long)k.cullWrong, (unsigned long long)k.cullPartsSeen, (unsigned long long)k.cullPartsWrong);
    if (k.partCalls)
        fprintf(stderr, "[main1-check] particle_batch: %llu calls, %llu records, %llu not the same, %llu too big to check\n", (unsigned long long)k.partCalls,
                (unsigned long long)k.partRecords, (unsigned long long)k.partWrong, (unsigned long long)k.partSkipped);
    if (k.castCalls)
        fprintf(stderr, "[main1-check] shadow_casters: %llu calls, %llu records, %llu not the same\n", (unsigned long long)k.castCalls,
                (unsigned long long)k.castEntries, (unsigned long long)k.castWrong);
}

}   /* namespace game */
