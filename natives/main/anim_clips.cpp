/* The rest of the characters' animation bookkeeping on the main thread.
 *
 * 0x2E644: once a frame (from fades_update, 0x323C8) every clip of a character (its list at +0x61C) moves on in time:
 *   by its rate (+0x38) times the frame's seconds, times the clip's weight in the record the caller made (0x2CA48:
 *   +0 the character, +4 the clip at work, +8 the first clip of a synced group, +0xC "stop this clip" (set by the
 *   game's callbacks), +0x10 how far past a marker or the end, +0x20 {list, count} of {clip, weight}). A clip that
 *   reads its time from an object of its player (+0xA8) takes that instead. Markers it passes (its definition's +0x28,
 *   12 bytes each, the first a time in 0..1) are handed to the state machine (0x26C40), as is its end (0x26A44); a
 *   looping clip (+0x70 bit 0x80) goes round, another stops (rate 0). A character with a speed curve (+0x658 == 1)
 *   scales the rates by it (0x2E400: the curve of its model in the global list, a trapezoid in ticks).
 * 0x10EF44 (and 0x10F2D8, the first only): the scene's objects of one key (hash buckets in the world) that belong
 *   under a target (their parents' chain), by kind (the flags' low byte: chain positions, the nearest, ...) -> an array.
 * 0x294BB8, 0x294C88: a skeleton's bone matrices (64 bytes each) copied into a proxy, by the proxy's bone indices.
 * 0x32557C: an attached object: its bones, its place on its parent (a point through the parent's matrix), its state
 *   machine's tick. 0x35C8D4: a character's attachments, once a frame: the look record into its main attachment, the
 *   fade lists (in or out of the character's sorted list at +0x648), the transform above, the node trees.
 *
 * Same output, not the same bytes: floats may differ in the last bits (the PS3 fuses multiply-adds); every decision
 * (NaN compares as on the PS3), every word written, every call into the game (its arguments, its return address) is
 * the original's. The game's callbacks may change what these read, so the PC code reads memory again where the
 * original does, after every call. */
#include <stdio.h>
#include <stdlib.h>

#include "anim_clips.h"
#include "math3d.h"
#include "nan_check.h"
#include "main3_stats.h"
#include "game_functions.h"
#include "trail.h"

namespace game {
namespace {

/* the game's own functions these use */
enum : uint32_t {
    kClipEnd = 0x00026A44, kMarker = 0x00026C40, kDirtyList = 0x00292564,
    kNodePosition = 0x004AAF28, kNodeSpin = 0x004ADD44, kTransform = 0x0032557C, kUpdateNode = 0x001AE140,
    kBinarySearch = 0x00625868, kEraseWords = 0x00646208, kInsertSorted = 0x006474DC,
};
const Addr kClockAt = 0x0099F610;          /* -> the clock: +4 ticks (1440 a second), +8 seconds of this frame, +0x28 the other clock's */
const Addr kWeightsAt = 0x0099F61C;        /* -> the global that points at the weights record at work; +0x10 {list, count} of speed curves */
const Addr kCompareAt = 0x0099F634;        /* -> the compare function of the characters' sorted lists */
const Addr kOtherClockAt = 0x0099F6E0;     /* -> a clock: +4 ticks (is_time_elapsed) */
const Addr kOneAt = 0x009AB13C;            /* -> 1.0 (the w of a point) */
const float kSecondsPerTick = __builtin_bit_cast(float, 0x3A360B61u);   /* 1/1440, the game's constant */
const float kDegrees = __builtin_bit_cast(float, 0x3C8EFA36u);          /* pi/180 */

PC_INLINE uint16_t load16(Addr a) { uint16_t v; memcpy(&v, vm_base + a, 2); return __builtin_bswap16(v); }
PC_INLINE float fromBits(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }
PC_INLINE uint64_t wide(int32_t v) { return (uint64_t)(int64_t)v; }               /* extsw */
/* A NaN made here (0/0, inf - inf, 0 * inf) is x86's default one, 0xFFC00000; the PS3's (and the lift's) is 0x7FC00000 */
PC_INLINE float ppcNaN(float f)
{
    uint32_t v; memcpy(&v, &f, 4);
    if (__builtin_expect(v == 0xFFC00000u, 0)) { v = 0x7FC00000u; memcpy(&f, &v, 4); }
    return f;
}
PC_INLINE void storeF(Addr a, float f) { storeFloat(a, ppcNaN(f)); }
/* The rule: no NaN or infinity out of here (PS3_PC_MAIN2_NANCHECK reports one; group 11).
 * NaN bits: scalar results go through ppcNaN (x86's 0xFFC00000 -> the PS3's 0x7FC00000) and fmadd keeps the FPU's
 * order of NaN operands; a sub/div with a NaN operand gives the first one as the FPU does (SSE's dest operand). Only a
 * product of two NaNs may come out with the other operand's bits (the compiler may swap a commutative multiply):
 * a NaN time is a fault either way, which the check reports. */
enum { kGroup = 11 };
const char* const kFnClocks = "update_anim_clip_weights";
/* a clip's time (+0x28) written, then looked at */
PC_INLINE void storeTime(Addr node, float t)
{
    storeF(node + 0x28, t);
    nanFloats(kGroup, kFnClocks, "clip time", node + 0x28, 1);
}
/* a*b + c, fused where the processor can (fmadds). NaNs as the PS3: an input NaN comes out in the order a, c, b */
PC_INLINE float quiet(float x) { uint32_t v; memcpy(&v, &x, 4); v |= 0x00400000u; memcpy(&x, &v, 4); return x; }
PC_INLINE float fmadd(float a, float b, float c)
{
#if defined(__FMA__)
    const float r = _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(c)));
#else
    const float r = a * b + c;
#endif
    if (__builtin_expect(r != r, 0)) return a != a ? quiet(a) : c != c ? quiet(c) : b != b ? quiet(b) : fromBits(0x7FC00000u);
    return r;
}

/* 16-byte blocks of guest memory copied as they are (lvx / stvx: both addresses rounded down to 16) */
PC_INLINE void copyBlocks(Addr to, Addr from, uint32_t blocks)
{
    to &= ~15u; from &= ~15u;
    for (uint32_t k = 0; k < blocks; k++, to += 16, from += 16) {
        if (__builtin_expect(g_ppu_st_pmap[to >> 12] == 1, 1)) {
            memmove(vm_base + to, vm_base + from, 16);
            __atomic_signal_fence(__ATOMIC_SEQ_CST);
            if (__builtin_expect(__atomic_load_n(&g_ppu_st_pmap[to >> 12], __ATOMIC_RELAXED) != 1, 0)) ppu_store_pm_recheck(to, 16);
        } else
            for (uint32_t w = 0; w < 16; w += 4) ppu_lean_st32(to + w, load32(from + w));
    }
}

__thread uint32_t s_gameCalls;                                /* calls into translated code (PS3_PC_MAIN3_STATS) */
PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { s_gameCalls++; call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress); }
PC_INLINE void callMethod(ppu_context* c, Method m, uint32_t returnAddress) { s_gameCalls++; call(c, m, returnAddress); }

/* ---- the checks hold some calls back ---- */
__thread bool s_dry;            /* 0x2E644's dry pass: no call into the game */
__thread bool s_wouldCall;      /* ... and it would have made one */
__thread bool s_holdTick;       /* 0x32557C's PC pass in the check (before the game's): no state machine tick */
__thread uint32_t s_bonesCopied; /* (PS3_PC_MAIN3_STATS) */

/* ======================================== 0x2E644: the clips' clocks ======================================== */
struct Record {                                                  /* the weights record (0x2CA48) */
    Addr at;
    Addr owner() const { return load32(at); }
    int32_t index() const { return (int32_t)load32(at + 4); }
    bool stop() const { return load8(at + 0xC) != 0; }
    Addr entry(int32_t i) const { return load32(at + 0x20) + 8u * (uint32_t)i; }   /* {clip node, weight} */
    int32_t count() const { return (int32_t)load32(at + 0x24); }
};
struct Node {                                                    /* a clip of the character's list (as pose_commands.cpp) */
    Addr at;
    Addr player() const { return load32(at); }
    Addr def() const { return load32(load32(at + 4) + 0x14); }
    bool markers() const { return load8(at + 0x10) & 0x80; }     /* its markers and end go to the state machine */
    float time() const { return loadFloat(at + 0x28); }
    float length() const { return loadFloat(at + 0x2C); }
    float rate() const { return loadFloat(at + 0x38); }
    bool loops() const { return load16(def() + 0x70) & 0x80; }
};

/* 0x2E450: the markers between two times (from -> to, both in the clip's time) handed to the state machine, in the
 * direction of travel; +0x3C is the next one. Stops early when a callback says stop (the record's +0xC). */
void markers(ppu_context* c, Record r, Addr entry, Node k, float from, float to)
{
    const Addr def = k.def();
    if (!load32(def + 0x2C)) return;
    const float length = k.length(), t = ppcNaN(to / length), f = ppcNaN(from / length);
    if (f < t || f > t) {
        const bool ahead = f < t;
        const float scale = ppcNaN(1.0f / (t - f));
        for (;;) {
            const int32_t next = (int32_t)load32(k.at + 0x3C);
            if (ahead ? !((int32_t)load32(def + 0x2C) > next) : next <= 0) break;
            const Addr m = load32(def + 0x28) + 12u * (uint32_t)(ahead ? next : next - 1);
            const float at = loadFloat(m);
            if (ahead ? at > t : at < t) break;
            store32(k.at + 0x3C, (uint32_t)(ahead ? next + 1 : next - 1));
            storeF(r.at + 0x10, ppcNaN(ppcNaN(t - at) * loadFloat(entry + 4)) * scale);
            nanFloats(kGroup, kFnClocks, "clip time past a marker (weights record +0x10)", r.at + 0x10, 1);
            if (s_dry) s_wouldCall = true;
            else {
                c->gpr[3] = k.player(); c->gpr[4] = ahead ? 0 : 1; c->gpr[5] = m; c->gpr[6] = 1;
                callGame(c, kMarker, ahead ? 0x0002E528 : 0x0002E5D0);
            }
            if (r.stop()) return;
        }
    }
    store32(r.at + 0x10, 0);
}

/* 0x2E400 (the list of speed curves, the character's model): the model's curve at the clock's tick, 1 if it has none.
 * The list: {count at +0x14, first at +0x10}, 24 bytes each: +0 the model, +4 the curve {+0 the top, +4 +8 +0xC +0x10
 * ticks: up from +4 to +8, flat to +0xC, down to +0x10} */
float speedCurve(Addr list, Addr model)
{
    Addr e = 0;
    if (load32(load32(model + 0x190) + 0x658) == 1) {
        const int32_t n = (int32_t)load32(list + 0x14);
        Addr p = load32(list + 0x10);
        for (int32_t i = 0; i < n; i++, p += 0x18) if (load32(p) == model) { e = p; break; }
    }
    if (!e) return 1.0f;
    const Addr curve = e + 4;
    const int32_t t = (int32_t)load32(load32(kClockAt) + 4);
    float v;                                                     /* 0x8939C */
    if (t >= (int32_t)load32(curve + 0x10)) v = 0.0f;
    else if (t < (int32_t)load32(curve + 8)) {
        const int32_t t0 = (int32_t)load32(curve + 4);
        v = ppcNaN(((float)(int32_t)((uint32_t)t - (uint32_t)t0) * kSecondsPerTick) / ((float)(int32_t)(load32(curve + 8) - (uint32_t)t0) * kSecondsPerTick));
    } else {
        const int32_t t2 = (int32_t)load32(curve + 0xC);
        if (t < t2) v = 1.0f;
        else v = ppcNaN(1.0f - ppcNaN(((float)(int32_t)((uint32_t)t - (uint32_t)t2) * kSecondsPerTick) / ((float)(int32_t)(load32(curve + 0x10) - (uint32_t)t2) * kSecondsPerTick)));
    }
    return fmadd(v, ppcNaN(loadFloat(curve) - 1.0f), 1.0f);     /* 0x8946C */
}

/* the end of a clip passed (forward or back) with its markers on: how far past it, then the state machine */
PC_INLINE void clipEnd(ppu_context* c, Record r, Addr entry, Node k, float from, float to, uint32_t returnAddress)
{
    storeF(r.at + 0x10, ppcNaN(ppcNaN(ppcNaN(to - k.time()) * loadFloat(entry + 4)) / ppcNaN(to - from)));
    nanFloats(kGroup, kFnClocks, "clip time past its end (weights record +0x10)", r.at + 0x10, 1);
    if (s_dry) { s_wouldCall = true; return; }
    c->gpr[3] = k.player(); c->gpr[4] = 0;
    callGame(c, kClipEnd, returnAddress);
}

void clipClocks(ppu_context* c, Record r)
{
    const Addr current = load32(kWeightsAt);
    store32(current, r.at);
    if (Addr n = load32(r.owner() + 0x61C)) {                   /* the list: every clip, weight 1 */
        const Addr list = load32(r.at + 0x20);
        do {
            const uint32_t i = load32(r.at + 0x24);
            store32(r.at + 0x24, i + 1);
            store32(list + 8 * i, n);
            store32(list + 8 * i + 4, 0x3F800000u);
            n = load32(n + 8);
        } while (n);
    }
    const Addr lod = load32(r.owner() + 0x614);
    const float seconds = loadFloat(load32(kClockAt) + (lod && load8(lod + 0x10) ? 0x28 : 8));
    store32(r.at + 4, 0);
    if (r.count() <= 0) { store32(current, 0); return; }
    float shared = 0.0f;                                         /* the synced group's rate (f27) */
    bool haveShared = false;
    int32_t i = 0;
    for (;;) {
        const Addr entry = r.entry(i);
        const Node k{load32(entry)};
        enum { NEXT, STOP, STOP_CLEAR, END } how = NEXT;
        do {
            if (k.length() == 0.0f) break;
            float rate = k.rate();
            if (load32(r.owner() + 0x658) == 1) rate = ppcNaN(rate * speedCurve(current + 0x10, load32(r.owner() + 0x618)));
            /* the new time: its player's object's, or the time moved on */
            float to = 0.0f;
            bool own = false;
            const Addr object = load32(k.player() + 0xA8);
            if (object && !s_dry) {
                c->gpr[3] = object;
                callMethod(c, method(object, 8), 0x0002E7AC);
                to = (float)c->fpr[1];
                own = true;
                if (to < 0.0f) {                                 /* done with it: it lets go */
                    own = false;
                    const Addr slot = k.player() + 0xA8;
                    if (const Addr o = load32(slot)) {
                        const uint32_t refs = load32(o + 4) - 1;
                        store32(o + 4, refs);
                        if (!refs) { c->gpr[3] = o; callMethod(c, method(o, 4), 0x0002E954); }
                    }
                    store32(slot, 0);
                }
            } else if (object) s_wouldCall = true;
            if (!own) {
                float step = ppcNaN(rate * seconds);
                if (load16(k.def() + 0x70) & 0x10) {             /* synced: the group's first clip sets the pace in 0..1 */
                    if (haveShared) step = ppcNaN(shared * k.length());
                    else { haveShared = true; store32(r.at + 8, load32(r.at + 4)); shared = ppcNaN(step / k.length()); }
                }
                to = ppcNaN(fmadd(step, loadFloat(entry + 4), k.time()));
            }
            const float from = k.time();
            if (to == from) break;
            const float length = k.length();
            if (to > length && k.rate() > 0.0f) {                /* past the end, going forward */
                storeTime(k.at, length);
                if (k.markers()) {
                    markers(c, r, entry, k, from, to);
                    if (r.stop()) { how = STOP; break; }
                    if (k.markers()) {
                        clipEnd(c, r, entry, k, from, to, 0x0002EB94);
                        if (r.stop()) { how = STOP_CLEAR; break; }
                    }
                }
                if (!k.loops()) { storeFloat(k.at + 0x38, 0.0f); break; }
                if (!(to < 64.0f * k.length())) to = 1.5f * k.length();      /* (no step is that long: a fault must not turn round for ever) */
                bool stop = r.stop();
                for (;;) {
                    if (to < k.length()) { if (stop) how = STOP; else storeTime(k.at, to); break; }
                    if (stop) { how = STOP; break; }
                    to = ppcNaN(to - k.length());
                    if (k.markers()) {
                        store32(k.at + 0x3C, 0);
                        markers(c, r, entry, k, 0.0f, to);
                        stop = r.stop();
                        /* (track C1c) a long step went round once more: that lap ended too (the game told only the first) */
                        if (!stop && to > k.length() && k.markers()) { clipEnd(c, r, entry, k, 0.0f, to, 0x0002EB94); stop = r.stop(); }
                    }
                }
                break;
            }
            if (to < 0.0f && k.rate() < 0.0f) {                  /* before the start, going back */
                storeFloat(k.at + 0x28, 0.0f);
                if (k.markers()) {
                    markers(c, r, entry, k, from, to);
                    if (r.stop()) { how = STOP; break; }
                    if (k.markers()) {
                        clipEnd(c, r, entry, k, from, to, 0x0002EC38);
                        if (r.stop()) { how = STOP_CLEAR; break; }
                    }
                }
                if (!k.loops()) { storeFloat(k.at + 0x38, 0.0f); break; }
                if (!(to > -64.0f * k.length())) to = -0.5f * k.length();
                bool stop = r.stop();
                for (;;) {
                    if (stop) { how = STOP; break; }
                    const float length = k.length();
                    to = ppcNaN(to + length);
                    if (k.markers()) {
                        store32(k.at + 0x3C, load32(k.def() + 0x2C));
                        markers(c, r, entry, k, length, to);
                        stop = r.stop();
                        if (!stop && to < 0.0f && k.markers()) { clipEnd(c, r, entry, k, length, to, 0x0002EC38); stop = r.stop(); }
                    }
                    if (!(to < 0.0f)) { if (stop) how = STOP; else storeTime(k.at, to); break; }
                }
                break;
            }
            storeTime(k.at, to);                             /* inside the clip */
            if (k.markers()) markers(c, r, entry, k, from, to);
            if (r.stop()) how = STOP;
        } while (false);
        if (how != NEXT && !r.owner()) break;                    /* the callbacks took the character away */
        if (how != NEXT) store8(r.at + 0xC, 0);
        i = r.index() + 1;
        store32(r.at + 4, (uint32_t)i);
        if (!(r.count() > i)) break;
    }
    store32(current, 0);
}

/* ===================================== 0x10EF44: the scene's objects of a key ===================================== */
struct Query {                                                   /* the original keeps it on its stack; nothing else sees it */
    uint32_t flags;                                              /* the low byte: the kind; 0x100 visible ones only, 0x200 no cap, 0x400 any parent, 0x800 this parent */
    Addr head;                                                   /* a chain of objects (+0x1C), numbered from 1 in +0x54 while the query runs */
    int32_t best;
    Addr first;                                                  /* the chain numbered (reset at the end) */
    Addr out;
    int32_t count, max;
};
/* 0x10E3BC */
PC_INLINE void begin(Query& q, uint32_t flags, Addr head, Addr out, int32_t max)
{
    q = Query{flags, head, 0x7FFFFFFF, 0, out, 0, max};
    const uint32_t kind = flags & 0xFF;
    if (kind > 4 || !((1u << kind) & 0x1A)) return;
    q.first = head;
    uint32_t n = 1;
    for (Addr a = head; a; a = load32(a + 0x1C)) store32(a + 0x54, n++);
}
/* 0x10E880: one candidate, by the query's kind */
void visit(Query& q, Addr node)
{
    if (q.flags & 0x100) {                                       /* 0x1BDB68: none of its chain hidden (+0x58) */
        for (Addr a = node; a; a = load32(a + 0x1C)) if (load8(a + 0x58)) return;
    }
    bool take = false;
    switch (q.flags & 0xFF) {
    case 1:                                                      /* the first numbered one along its chain is the first of the query's */
        for (Addr a = node; a; a = load32(a + 0x1C)) {
            const uint32_t v = load32(a + 0x54);
            if (v == 1) { take = true; break; }
            if (v) break;
        }
        break;
    case 2: take = load32(node + 0x1C) == q.head; break;
    case 3: take = (int32_t)load32(node + 0x54) > 1; break;
    case 4: {                                                    /* the nearest to the chain's start: a nearer one starts the list again */
        const int32_t best = q.best;
        bool found = false;
        for (Addr a = node; a; a = load32(a + 0x1C)) {
            const int32_t v = (int32_t)load32(a + 0x54);
            if (v && v <= best) {
                if (v < best) { q.best = v; q.count = 0; }
                found = true;
                break;
            }
        }
        take = found || best == 0x7FFFFFFF;
        break;
    }
    case 5: take = true; break;
    case 6: take = (int32_t)load32(node + 0x54) > 0; break;
    default: break;
    }
    if (!take) return;
    if (q.max > q.count) store32(q.out + 4u * (uint32_t)q.count, node);
    q.count++;
}
/* 0x10EAB8: a candidate whose parent (the first one up its chain without +0x30) is the target or one of the target's */
void visitUnder(Query& q, Addr node, Addr parent, Addr target)
{
    if ((q.flags & 0x400) || !target) { visit(q, node); return; }
    if (q.flags & 0x800) { if (target == parent) visit(q, node); return; }
    Addr a = parent;
    if (a) {
        if (!load8(a + 0x30)) { if (target == a) { visit(q, node); return; } }
        else
            for (;;) {
                a = load32(a + 0x18);
                if (!a) break;
                if (!load8(a + 0x30)) { if (target == a) { visit(q, node); return; } break; }
            }
    }
    for (Addr s = load32(target + 0x18); s; s = load32(s + 0x18)) if (a == s) { visit(q, node); return; }
    if (!a) visit(q, node);
}
/* 0x2B5B8C: the first value of an object's int array (0 if it has none) */
PC_INLINE Addr firstValue(Addr e)
{
    const Addr owner = load32(e + 0x1C);
    const Addr range = load32(load32(owner + 0xC) + 8) + 20u * load32(e + 0x20);
    const int32_t lo = (int16_t)load16(range + 0xA), hi = (int16_t)load16(range + 0xC);
    return hi > lo ? load32(load32(owner + 0x24) + 4u * (uint32_t)lo) : 0;
}

int32_t query(Addr world, uint32_t flags, int32_t key, Addr head, Addr target, int32_t max, Addr out)
{
    if (key == -1) return 0;
    if (!head && (flags & 0xFF) != 5) return 0;
    Query q;
    bool tree = true;
    if (!target) {
        target = head ? load32(head + 0x18) : load32(world + 0xC408);
        begin(q, flags, head, out, max);
        tree = target != 0;
    } else
        begin(q, flags, head, out, max);
    const uint32_t bucket = (uint32_t)key * 0x75u & 0x1FF;
    if (tree && !(flags & 0x400)) {                              /* the objects under the target, from its own parent up */
        const uint32_t keyed = (uint32_t)key * 0x95675u;
        Addr t = target;
        do {
            while (load8(t + 0x30)) t = load32(t + 0x18);
            for (Addr n = load32(world + 0x106C + (((keyed + t * 0x7D8B5u) & 0xFFF) << 3)); n; n = load32(n + 0x30)) {
                if ((int32_t)load32(load32(n + 0x14) + 0x10) != key) continue;
                const Addr p = load32(n + 0x18);
                if (!p) continue;
                Addr a = p;
                while (a && load8(a + 0x30)) a = load32(a + 0x18);
                if (!a || a != t) continue;
                if ((flags & 0x800) && target != p) continue;
                visit(q, n);
            }
            if (flags & 0x800) break;
            t = load32(t + 0x18);
        } while (t);
    } else                                                       /* every object of the key */
        for (Addr e = load32(world + 0x6C + (bucket << 3)); e; e = load32(e + 0x28))
            if ((int32_t)load32(load32(e + 0x14) + 0x10) == key) visitUnder(q, e, load32(e + 0x18), target);
    /* the objects the key's records point at (once each) */
    for (Addr e = load32(world + 0x906C + (bucket << 3)); e; e = load32(e + 0x28)) {
        if ((int32_t)load32(e + 0x24) != key || !load8(e + 0x32)) continue;
        const Addr x = firstValue(e);
        if (!x) continue;
        if ((int32_t)load32(load32(x + 0x14) + 0x10) == key && q.count > 0) {
            bool seen = false;
            for (int32_t i = 0; i < q.count && !seen; i++) seen = load32(out + 4u * (uint32_t)i) == x;
            if (seen) continue;
        }
        visitUnder(q, x, load32(e + 0x18), target);
    }
    int32_t n = q.count;
    if (!(flags & 0x200) && n > max) n = max;
    for (Addr a = q.first; a; ) { const Addr next = load32(a + 0x1C); store32(a + 0x54, 0); a = next; }   /* 0x10E3F0 */
    return n;
}

/* ======================================== bones and attachments ======================================== */
/* 0x294BB8 / 0x294C88: a proxy {+0 its owner (+0xBC the bone indices), +4 its matrices (+0xA the count, +0x10 the
 * matrices), +0x24 the skeleton (+0xF0 a stamp, +0xF8 the bones; bone i is at +64*(i+1))}; the second set of matrices
 * (0x294C88) follows the first */
PC_INLINE void copyBones(Addr proxy, uint32_t second, const char* fn)
{
    const Addr set = load32(proxy + 4);
    if (!set) return;
    const uint32_t n = load16(set + 0xA);
    const Addr index = load32(load32(proxy) + 0xBC), bones = load32(load32(proxy + 0x24) + 0xF8);
    const Addr first = (set + 0x10 + (second ? 64u * n : 0u)) & ~15u;
    /* the destination is one run of n * 64 bytes: its pages are looked at once, not per 16 bytes */
    bool plain = n != 0;
    for (uint32_t page = first >> 12, last = (first + 64u * n - 1u) >> 12; plain && page <= last; page++) plain = g_ppu_st_pmap[page] == 1;
    if (plain) {
        for (uint32_t i = 0; i < n; i++) memmove(vm_base + first + 64u * i, vm_base + ((bones + ((load32(index + 4 * i) + 1u) << 6)) & ~15u), 64);
        __atomic_signal_fence(__ATOMIC_SEQ_CST);
        const Addr end = first + 64u * n;
        for (uint32_t page = first >> 12, last = (end - 1u) >> 12; page <= last; page++)
            if (__builtin_expect(__atomic_load_n(&g_ppu_st_pmap[page], __ATOMIC_RELAXED) != 1, 0)) {
                const Addr lo = page << 12 > first ? page << 12 : first, hi = (page + 1u) << 12 < end ? (page + 1u) << 12 : end;
                ppu_store_pm_recheck(lo, hi - lo);
            }
    } else
        for (uint32_t i = 0; i < n; i++) copyBlocks(first + 64u * i, bones + ((load32(index + 4 * i) + 1u) << 6), 4);
    s_bonesCopied += n;
    /* (copies: the skeleton's bits as they are; a NaN there came from the skeleton, the check says where it went) */
    nanVecs(kGroup, fn, second ? "bone matrix (second set)" : "bone matrix", first, 4 * n);
}

void refreshBones(ppu_context* c, Addr proxy, bool dirtyList)
{
    store32(proxy + 0x14, load32(load32(proxy + 0x24) + 0xF0));
    if (dirtyList && load32(proxy + 0x44) && (int32_t)load32(proxy + 0x50) < 0) {    /* 0x292564: onto the dirty list once */
        StackFrame f(c, 0x10);
        c->gpr[3] = proxy;
        callGame(c, kDirtyList, 0x00294BDC);
    }
    copyBones(proxy, 0, "refresh_and_copy_bones");
}

/* 0x32557C (an attached object e) -> 2 */
void transform(ppu_context* c, Addr e)
{
    const Addr proxy = e + 0x130, place = load32(e + 0x138);
    StackFrame f(c, 0x90);
    if (place) {                                                 /* 0x294C88 */
        store32(proxy + 0x18, load32(load32(proxy + 0x24) + 0xF0));
        copyBones(proxy, 1, "entity_transform_update");
    }
    if (load32(place) == proxy) {                                /* its place on the parent: a point through the parent's matrix */
        const Addr m = f.room();
        c->gpr[3] = m; c->gpr[4] = e; c->gpr[5] = ~0ull;           /* r5 = -1 (the lift's 0x3255E4): "no bone", the node's own; without it the
                                                                     method read a bone index left in r5 (NaN places at +0x10 / +0x20) */
        callMethod(c, method(e, 0x64), 0x00325660);
        /* 0x4AAF28 and 0x4ADD44 are PC code already (main_thread.cpp group 0): called here directly, not through
         * the PPU call layer (its table lookup and jump drain) */
        c->gpr[3] = e; c->lr = 0x0032566C;
        node_get_position(c);
        const Vec p = _mm_blend_ps(argVec(c, 2), splat(loadFloat(load32(kOneAt) & ~15u)), 8);
        const Mat4 parent = loadMat4(m);
        /* vmaddfp x3, vaddfp: the PS3's NaN choice (ps3Madd: vA * vC + vB) */
        const Vec at = ps3Add(ps3Madd(parent.z, lane<2>(p), ps3Madd(parent.y, lane<1>(p), ps3Madd(parent.x, lane<0>(p), zero()))), parent.pos);
        c->gpr[3] = e; c->gpr[4] = m; c->lr = 0x003256D4;
        node_spin_of_motion(c);
        storeVec(place + 0x20, argVec(c, 2));
        storeVec(place + 0x10, at);
        nanVecs(kGroup, "entity_transform_update", "attachment place on its parent (+0x10)", place + 0x10, 1);
        nanVecs(kGroup, "entity_transform_update", "attachment spin on its parent (+0x20)", place + 0x20, 1);
    }
    if (s_holdTick) return;
    /* 0x4A95A4: the state machine's tick (its controller first when it has one in state 1) */
    StackFrame g(c, 0x20);
    const Addr controller = load32(e + 0xF4);
    if (controller && load32(e + 0xA8) == 1) {
        c->gpr[3] = controller;
        callMethod(c, method(controller, 0xC), 0x004A963C);
        c->gpr[3] = e;
        callMethod(c, method(e, 0xA8), 0x004A9660);
    } else {
        c->gpr[3] = e;
        callMethod(c, method(e, 0xA8), 0x004A9600);
    }
}

/* the character's sorted list (+0x648 {first, count}) of its faded objects: 0x2D0BC puts one in, 0x2F310 takes it out.
 * The object's +0x20 says whether it is in; its key: +0x14 -> +0x10 */
void listIn(ppu_context* c, Addr character, Addr x)
{
    if (load8(x + 0x20)) return;
    StackFrame f(c, 0x20);
    const Addr key = f.room();
    c->gpr[3] = character + 0x648; c->gpr[4] = key; c->gpr[5] = load32(kCompareAt);
    store8(x + 0x20, 1);
    store32(key, load32(load32(x + 0x14) + 0x10));
    callGame(c, kInsertSorted, 0x0002D108);
}
void listOut(ppu_context* c, Addr character, Addr x)
{
    if (!load8(x + 0x20)) return;
    StackFrame f(c, 0x30);
    const Addr key = f.room(), list = character + 0x648;
    c->gpr[5] = load32(list + 4); c->gpr[7] = load32(kCompareAt); c->gpr[4] = load32(list); c->gpr[6] = 4; c->gpr[3] = key;
    store8(x + 0x20, 0);
    store32(key, load32(load32(x + 0x14) + 0x10));
    callGame(c, kBinarySearch, 0x0002F390);
    const uint32_t found = (uint32_t)c->gpr[3];
    if (!found) return;
    c->gpr[3] = list; c->gpr[4] = wide((int32_t)(found - load32(list)) >> 2); c->gpr[5] = 1;
    callGame(c, kEraseWords, 0x0002F3BC);
}

/* 0x35C8D4 (a character) -> 0x32557C's result */
int32_t attachments(ppu_context* c, Addr e)
{
    StackFrame f(c, 0x50);
    /* 0x1C0970: its look (+0x690): a colour, a scale, a mask byte, an angle in degrees */
    const Vec look = loadVec(e + 0x710);
    const float scale = loadFloat(e + 0x704), degrees = loadFloat(e + 0x738);
    const uint8_t mask = load8(e + 0x730);
    if (const Addr main = load32(e + 0x814)) {                   /* 0x352D0: into the main attachment; its matrices' w = 0 */
        storeFloat(main + 0x1E4, scale);
        store8(main + 0x1F6, mask);
        storeVec(main + 0x1C0, look);
        for (Addr a = main + 0x170; a < main + 0x1B0; a += 16) storeVec(a, _mm_blend_ps(loadVec(a), zero(), 8));
        const Addr now = load32(e + 0x814);
        storeF(now + 0x258, degrees * kDegrees);
        if (__builtin_expect(g_nanCheck, 0)) {
            const char* fn = "update_attached_objects";
            nanFloats(kGroup, fn, "look scale", main + 0x1E4, 1);
            nanVecs(kGroup, fn, "look colour", main + 0x1C0, 1);
            nanVecs(kGroup, fn, "attachment matrix rows (w = 0)", main + 0x170, 4);
            if (now) nanFloats(kGroup, fn, "look angle (radians)", now + 0x258, 1);
        }
        if (now) {
            if (scale != 0.0f) listIn(c, load32(e + 0x190), now);
            else listOut(c, load32(e + 0x190), now);
        }
    }
    if (const Addr second = load32(e + 0x810)) {                 /* 0x34318: its time is not up yet */
        if ((int32_t)load32(load32(kOtherClockAt) + 4) < (int32_t)load32(second + 0x284)) listIn(c, load32(e + 0x190), load32(e + 0x810));
        else listOut(c, load32(e + 0x190), load32(e + 0x810));
    }
    for (int32_t i = 0; i < (int32_t)load32(e + 0x824); i++) {
        const Addr x = load32(load32(e + 0x820) + 4u * (uint32_t)i);
        const Addr flags = load32(x + 0x28) + (uint32_t)(int32_t)(int8_t)load8(load32(x + 0x14) + 0x15) + 0xA19;
        if (load8(flags)) listIn(c, load32(e + 0x190), x);
        else listOut(c, load32(e + 0x190), x);
    }
    c->gpr[3] = e;
    callGame(c, kTransform, 0x0035CA68);
    const int32_t result = (int32_t)c->gpr[3];
    for (Addr n = load32(e + 0x1EC4); n; n = load32(n + 0x64)) {   /* 0x1AE4B4: every node of the tree */
        for (int32_t i = 0; i < (int32_t)load32(n + 0x70); i++) {
            c->gpr[3] = load32(n + 0x6C) + 0xE0u * (uint32_t)i;
            callGame(c, kUpdateNode, 0x001AE4FC);
        }
    }
    return result;
}

}   /* namespace */

/* ---- the hooks ---- (PS3_PC_MAIN3_STATS: "game" counts every call into translated code made under the hook, a nested
 * hook's included) */
namespace {
struct Counting {
    Main3Stat& stat;
    uint32_t game, bones;
    Counting(Main3Stat& s) : stat(s), game(s_gameCalls), bones(s_bonesCopied) {}
    void done(uint64_t items) { main3Count(stat, items, s_gameCalls - game, 64ull * (s_bonesCopied - bones)); }
};
Main3Stat s_statClocks = {"update_anim_clip_weights: clips"}, s_statQuery = {"anim_query_by_type: objects found"},
          s_statQueryOne = {"anim_query_by_type_one: found (0/1)"}, s_statBones = {"refresh_and_copy_bones: bones"},
          s_statTransform = {"entity_transform_update: bones"}, s_statAttached = {"update_attached_objects: fade objects"};
}
void update_anim_clip_weights(ppu_context* c)
{
    Counting k(s_statClocks);
    const uint64_t lr = c->lr;
    const Addr record = argInt(c, 3);
    {
        StackFrame f(c, 0x70);
        clipClocks(c, Record{record});
    }
    c->lr = lr;
    k.done(g_main3Stats ? load32(record + 0x24) : 0);
}
void anim_query_by_type(ppu_context* c)
{
    Counting k(s_statQuery);
    const uint64_t lr = c->lr;
    const int32_t n = query(argInt(c, 3), argInt(c, 4), (int32_t)argInt(c, 5), argInt(c, 6), argInt(c, 7), (int32_t)argInt(c, 8), argInt(c, 9));
    c->lr = lr;
    returnInt(c, n);
    k.done(n > 0 ? (uint64_t)n : 0);
}
void anim_query_by_type_one(ppu_context* c)
{
    Counting k(s_statQueryOne);
    const uint64_t lr = c->lr;
    Addr first = 0;
    {
        StackFrame f(c, 0x20);
        const Addr out = f.room();
        if (query(argInt(c, 3), argInt(c, 4) | 0x200u, (int32_t)argInt(c, 5), argInt(c, 6), argInt(c, 7), 1, out)) first = load32(out);
    }
    c->lr = lr;
    returnAddr(c, first);
    k.done(first != 0);
}
void refresh_and_copy_bones(ppu_context* c)
{
    Counting k(s_statBones);
    const uint64_t lr = c->lr;
    refreshBones(c, argInt(c, 3), true);
    c->lr = lr;
    k.done(s_bonesCopied - k.bones);
}
void entity_transform_update(ppu_context* c)
{
    Counting k(s_statTransform);
    const uint64_t lr = c->lr;
    transform(c, argInt(c, 3));
    c->lr = lr;
    returnInt(c, 2);
    k.done(s_bonesCopied - k.bones);
}
void update_attached_objects(ppu_context* c)
{
    Counting k(s_statAttached);
    const uint64_t lr = c->lr;
    const Addr e = argInt(c, 3);
    const int32_t r = attachments(c, e);
    c->lr = lr;
    returnInt(c, r);
    k.done(g_main3Stats ? load32(e + 0x824) : 0);
}

bool anim_clips_crit_probe_on()
{
    const char* e = getenv("PS3_CRIT_PROBE");
    return e && *e && atoi(e) != 0;
}

/* ---- the checks ---- */
namespace {
struct Tally { uint64_t calls, compared, wrong, skipped, shown; double worst; };
Tally s_weights, s_bones, s_transform;
struct Saved { Addr at; uint32_t bytes; bool floats; };
struct Snap {
    enum { kAreas = 600, kBytes = 1 << 16 };
    Saved a[kAreas];
    int n;
    uint32_t bytes;
    bool over;
    uint8_t before[kBytes], first[kBytes], tick[kBytes];
    void clear() { n = 0; bytes = 0; over = false; }
    void add(Addr at, uint32_t size, bool floats = false)
    {
        if (n < kAreas && bytes + size <= kBytes && at >= 0x10000u) { a[n++] = Saved{at, size, floats}; bytes += size; }
        else over = true;
    }
    void copy(uint8_t* to) const { for (int i = 0; i < n; i++) { memcpy(to, vm_base + a[i].at, a[i].bytes); to += a[i].bytes; } }
    void restore(const uint8_t* from) const { for (int i = 0; i < n; i++) { memcpy(vm_base + a[i].at, from, a[i].bytes); from += a[i].bytes; } }
};
Snap s_snap;
PC_INLINE uint32_t word(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
bool nearFloat(uint32_t a, uint32_t b, double* worst)
{
    if (a == b) return true;
    const float x = fromBits(a), y = fromBits(b);
    if (x != x || y != y || __builtin_isinf(x) || __builtin_isinf(y)) return false;
    const double size = __builtin_fabs((double)x) > 1.0 ? __builtin_fabs((double)x) : 1.0, d = __builtin_fabs((double)x - (double)y) / size;
    if (d > *worst) *worst = d;
    return d <= 1e-4;
}
/* the game's words (now in memory) against the PC version's (saved); an area of floats: near is the same */
void compare(Tally& t, const char* what, Addr arg, const uint8_t* pc, const uint8_t* game = 0)
{
    const uint8_t* gameAt = game;
    bool same = true;
    for (int i = 0; i < s_snap.n; i++) {
        const Saved& a = s_snap.a[i];
        for (uint32_t w = 0; w + 4 <= a.bytes; w += 4) {
            const uint32_t g = gameAt ? word(gameAt + w) : load32(a.at + w), q = word(pc + w);
            const bool ok = a.floats ? nearFloat(g, q, &t.worst) : g == q;
            if (!ok) {
                same = false;
                if (t.shown < 16) {
                    t.shown++;
                    fprintf(stderr, "[main1-check] anim_clips %s(%08X): %08X: game %08X, pc %08X\n", what, arg, a.at + w, g, q);
                }
            }
        }
        pc += a.bytes;
        if (gameAt) gameAt += a.bytes;
    }
    t.compared++;
    if (!same) t.wrong++;
}
}   /* namespace */

void anim_clip_weights_check(ppu_context* c, ppu_hook_body body)
{
    static bool busy;
    if (busy || !mainThread(c)) { update_anim_clip_weights(c); return; }
    busy = true;
    Tally& t = s_weights;
    t.calls++;
    const ppu_context atEntry = *c;
    const Addr record = argInt(c, 3), owner = load32(record);
    Snap& s = s_snap;
    s.clear();
    s.add(record, 0x30);
    s.add(load32(kWeightsAt), 4);
    int clips = 0;
    for (Addr n = load32(owner + 0x61C); n && clips < 200; n = load32(n + 8)) { s.add(n + 0x28, 0x18); clips++; }
    const uint32_t had = load32(record + 0x24);
    if (clips) s.add(load32(record + 0x20) + 8 * had, 8 * clips);
    if (s.over || clips >= 200 || had > 64) { t.skipped++; busy = false; update_anim_clip_weights(c); return; }
    s.copy(s.before);
    s_dry = true; s_wouldCall = false;
    update_anim_clip_weights(c);
    s_dry = false;
    const bool comparable = !s_wouldCall;
    s.copy(s.first);
    s.restore(s.before);
    *c = atEntry;
    runBody(c, body);
    if (!comparable) { t.skipped++; busy = false; return; }
    /* floats: the record's +0x10, a clip's +0x28 (time) and +0x38 (rate) */
    bool same = true;
    const uint8_t* pc = s.first;
    for (int i = 0; i < s.n; i++) {
        const Saved& a = s.a[i];
        for (uint32_t w = 0; w + 4 <= a.bytes; w += 4) {
            const uint32_t g = load32(a.at + w), q = word(pc + w);
            const bool isFloat = (i == 0 && w == 0x10) || (a.bytes == 0x18 && (w == 0 || w == 0x10));
            if (isFloat ? nearFloat(g, q, &t.worst) : g == q) continue;
            same = false;
            if (t.shown < 16) { t.shown++; fprintf(stderr, "[main1-check] anim_clips clip_clocks(%08X): %08X: game %08X, pc %08X\n", record, a.at + w, g, q); }
        }
        pc += a.bytes;
    }
    t.compared++;
    if (!same) t.wrong++;
    busy = false;
}

void refresh_bones_check(ppu_context* c, ppu_hook_body body)
{
    static bool busy;
    if (busy || !mainThread(c)) { refresh_and_copy_bones(c); return; }
    busy = true;
    Tally& t = s_bones;
    t.calls++;
    const ppu_context atEntry = *c;
    const Addr proxy = argInt(c, 3), set = load32(proxy + 4);
    Snap& s = s_snap;
    s.clear();
    s.add(proxy + 0x14, 4);
    if (set) s.add(set + 0x10, 64 * load16(set + 0xA));
    if (s.over) { t.skipped++; busy = false; runBody(c, body); return; }
    s.copy(s.before);
    runBody(c, body);                                      /* the game's: it stays */
    s.copy(s.first);
    const ppu_context after = *c;
    s.restore(s.before);
    *c = atEntry;
    refreshBones(c, proxy, false);
    *c = after;
    uint8_t* pc = s.before;                                      /* (reused: the PC version's words) */
    s.copy(pc);
    s.restore(s.first);
    compare(t, "refresh_and_copy_bones", proxy, pc);
    busy = false;
}

/* The PC pass goes FIRST, without the state machine's tick (s_holdTick), on the state as the call found it; then the
 * game's version runs for real and stays; what it had written when its tick (0x4A95A4, from 0x325600) began is read
 * there (its hook slot, check mode only) and compared. Until 2026-12-21 the game's went first and was read after its
 * tick: the tick moves the skeleton on (a new stamp at +0xF0, new bones) and rewrites the attachment's place (+0x1C
 * w = 1, +0x28 ...), so every call differed (the ANIMCLIPS check failure: +0x148 game 5ED pc 61A3, 1.0 vs 0) while the
 * PC code itself was right. */
namespace {
__thread Addr s_tickOf;                                          /* the entity whose tick is watched */
__thread bool s_tickSeen;
ppu_hook_fn s_tickBefore;
void tickSeen(ppu_context* c, ppu_hook_body body)
{
    if (s_tickOf && (Addr)c->gpr[3] == s_tickOf && (uint32_t)c->lr == 0x00325600u) { s_snap.copy(s_snap.tick); s_tickSeen = true; s_tickOf = 0; }
    if (s_tickBefore) s_tickBefore(c, body); else runBody(c, body);
}
}
void entity_transform_check(ppu_context* c, ppu_hook_body body)
{
    static bool busy, hooked;
    if (busy || !mainThread(c)) { entity_transform_update(c); return; }
    if (!hooked) {
        hooked = true;
        const ppu_hook_fn h = ppu_hook_get(0x004A95A4);
        s_tickBefore = h == tickSeen ? 0 : h;
        ppu_hook_set(0x004A95A4, tickSeen);
    }
    busy = true;
    Tally& t = s_transform;
    t.calls++;
    const ppu_context atEntry = *c;
    const Addr e = argInt(c, 3), place = load32(e + 0x138), set = load32(e + 0x130 + 4);
    Snap& s = s_snap;
    s.clear();
    s.add(e + 0x130 + 0x18, 4);
    if (place) {
        if (set) s.add(set + 0x10 + 64 * load16(set + 0xA), 64 * load16(set + 0xA));
        s.add(place + 0x10, 0x20, true);
    }
    if (s.over) { t.skipped++; busy = false; runBody(c, body); return; }
    s.copy(s.before);
    s_holdTick = true;
    transform(c, e);
    s_holdTick = false;
    s.copy(s.first);                                             /* the PC version's words */
    s.restore(s.before);
    *c = atEntry;
    s_tickOf = e; s_tickSeen = false;
    runBody(c, body);                                            /* the game's: it stays */
    s_tickOf = 0;
    if (!s_tickSeen) { t.skipped++; busy = false; return; }      /* (its tick not seen: not comparable) */
    compare(t, "entity_transform_update", e, s.first, s.tick);
    busy = false;
}

void anim_clips_check_report()
{
    const struct { const char* name; const Tally* t; } all[] = {{"clip_clocks", &s_weights}, {"refresh_and_copy_bones", &s_bones}, {"entity_transform_update", &s_transform}};
    for (const auto& a : all)
        fprintf(stderr, "[main1-check] anim_clips %s: %llu calls, %llu compared, %llu not the same, %llu not comparable (calls into the game, too big), worst %.2e\n", a.name,
                (unsigned long long)a.t->calls, (unsigned long long)a.t->compared, (unsigned long long)a.t->wrong, (unsigned long long)a.t->skipped, a.t->worst);
}

}   /* namespace game */
