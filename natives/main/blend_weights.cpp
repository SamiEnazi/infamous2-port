/* 0x1FD5C (row 83 PS3_PC_BLENDWEIGHTS): a blended animation's weights move toward the wanted ones, and its playing clips
 * follow.
 *
 * r3 the blend (+0x1C its character's animation holder, +0x98 the weights' array, +0x9C their count), r7 the count of the
 * wanted weights, r8 the wanted weights, v2 (rise, fall, slope) of the change.
 * The PS3 walks the character's whole list of playing clips twice (0x1F6E0: how much of this blend is faded in; then for
 * every clip that is this blend's 0x1F7BC: the weighted mean of the clip's lengths, its place scaled to it), with calls
 * for the clock, the fade curve, the "nearly 0" test: ~9 calls a time, ~1.6 times a character a frame.
 * Here: one walk notes the blend's own clips; the weights move four at a time; everything is worked out before the first
 * store, so a call with a number that is not finite is the game's own from the start. */
#include <math.h>
#include <stdio.h>

#include "characters_s4a.h"
#include "math3d.h"
#include "math_leaves.h"
#include "nan_check.h"
#include "trail.h"
#include "walk_clips.h"

namespace game {
namespace {

const Addr kClockAt = 0x0099F35C;                               /* -> the clocks: +4 ticks, +8 the frame's length; +0x24, +0x28 the other clock's */
const Addr kPerTickAt = 0x0099F5F8;
enum : uint32_t { kMostWeights = 64, kMostClips = 32 };
const float kTiny = 9.99999975e-05f;

struct Clip { Addr at, lengths; uint32_t count; };              /* a playing clip, its data's lengths (+4 of 48 bytes each) and their count */
struct Counts { uint64_t calls, noCount, still, moved, clips, walked, toGame; } s_n;
struct Checked { uint64_t calls, floats, differ, toGame; double worst; int shown; } s_ck;

/* 0x2C9B8: how far a clip is faded in at a tick (+0x18, +0x1C the ticks it goes from +0x20 to +0x24) */
float faded(Addr clip, int32_t now, float perTick)
{
    const int32_t from = (int32_t)load32(clip + 0x18), to = (int32_t)load32(clip + 0x1C);
    if (from > now) return loadFloat(clip + 0x20);
    if (!(to > now)) return loadFloat(clip + 0x24);
    const float a = loadFloat(clip + 0x20), b = loadFloat(clip + 0x24);
    const float t = ((float)(int32_t)((uint32_t)now - (uint32_t)from) * perTick) / ((float)(int32_t)((uint32_t)to - (uint32_t)from) * perTick);
    return (float)((double)t * (double)(b - a) + (double)a);
}

struct Blend {
    Addr blend, weightsAt;
    uint32_t count, clipCount;
    float weights[kMostWeights + 4];
    Clip clips[kMostClips];
    float scale[kMostClips], place[kMostClips];                 /* +0x2C and +0x28 as they will be */
    bool one[kMostClips];                                       /* the clip's scale changes at all */
};
Blend s_b;                                                       /* main thread only */

enum Outcome { kNothing, kStore, kGame };
/* given: the wanted weights as host floats, or 0: they are at wantedAt */
Outcome workOut(Addr blend, uint32_t wantedCount, Addr wantedAt, const float* given, Vec v, Blend* b)
{
    b->blend = blend;
    b->weightsAt = load32(b->blend + 0x98);
    b->count = load32(b->blend + 0x9C);
    if (!b->count || b->count != wantedCount) { s_n.noCount++; return kNothing; }
    if (b->count > kMostWeights) return kGame;                   /* (a negative count too) */
    const Addr holder = load32(load32(b->blend + 0x1C) + 0x190), other = load32(holder + 0x614);
    const Addr clock = load32(kClockAt) + (other && load8(other + 0x10) ? 0x20u : 0u);
    const int32_t now = (int32_t)load32(clock + 4);
    const float perTick = loadFloat(kPerTickAt);

    float in = 0.0f;                                             /* 0x1F6E0 */
    b->clipCount = 0;
    for (Addr p = load32(holder + 0x61C); p; p = load32(p + 8)) {
        s_n.walked++;
        if (load32(p) != b->blend) continue;
        if (b->clipCount == kMostClips) return kGame;
        const Addr data = load32(load32(p + 4) + 0x14);
        const Clip k = {p, load32(data + 0x40), load32(data + 0x44)};
        if ((int32_t)k.count > 1) in += faded(p, now, perTick);
        b->clips[b->clipCount++] = k;
    }
    if (in - 1.0f >= 0.0f) in = 1.0f;
    if (!(in >= kTiny) || !__builtin_isfinite(in)) return kGame;          /* not faded in: the weights are set at once (0x1FCB0) */

    float wanted[kMostWeights + 4];
    const uint32_t n = b->count;
    uint32_t w = 0;
    Vec most = zero();
    for (; w < n; w += 4) {                                      /* (the last four: words past the end count as 0 apart) */
        Vec have = zero(), want = zero();
        if (w + 4 <= n) {
            have = _mm_castsi128_ps(swapWords(_mm_loadu_si128((const __m128i*)(vm_base + b->weightsAt + 4 * w))));
            want = given ? _mm_loadu_ps(given + w) : _mm_castsi128_ps(swapWords(_mm_loadu_si128((const __m128i*)(vm_base + wantedAt + 4 * w))));
        } else {
            float h[4] = {}, t[4] = {};
            for (uint32_t k = w; k < n; k++) { h[k - w] = loadFloat(b->weightsAt + 4 * k); t[k - w] = given ? given[k] : loadFloat(wantedAt + 4 * k); }
            have = _mm_loadu_ps(h); want = _mm_loadu_ps(t);
        }
        _mm_storeu_ps(b->weights + w, have);
        _mm_storeu_ps(wanted + w, want);
        const Vec far = absolute(sub(want, have));
        if (_mm_movemask_ps(_mm_cmplt_ps(far, splat(INFINITY))) != 15) return kGame;            /* a NaN or infinity came in */
        most = _mm_max_ps(most, far);
    }
    most = _mm_max_ps(most, _mm_movehl_ps(most, most));
    const float farthest = first(_mm_max_ss(most, _mm_shuffle_ps(most, most, 1)));
    if (farthest == 0.0f) return kNothing;

    const float faster = 1.0f / in;
    const Vec profile = mul(v, _mm_setr_ps(faster, faster, 1.0f, 1.0f));
    float step = 0.0f;                                           /* (a profile with no rise: it stays) */
    if (!travel_step(profile, 0.0f, farthest, loadFloat(clock + 8), &step)) return kGame;
    const float part = step / farthest;
    if (!__builtin_isfinite(part)) return kGame;
    for (w = 0; w < n; w += 4)
        _mm_storeu_ps(b->weights + w, mulAdd(splat(part), sub(_mm_loadu_ps(wanted + w), _mm_loadu_ps(b->weights + w)), _mm_loadu_ps(b->weights + w)));

    for (uint32_t k = 0; k < b->clipCount; k++) {                /* 0x1F7BC */
        const Clip& p = b->clips[k];
        b->one[k] = p.count != 0;
        if (!p.count) continue;
        float length;
        if (p.count == 1) length = loadFloat(p.lengths + 4);
        else {
            float sum = 0.0f, all = 0.0f;
            for (uint32_t i = 0; i < n; i++) {
                const float x = b->weights[i];
                if (!(x > 0.0f)) continue;
                sum = (float)((double)loadFloat(p.lengths + 48 * i + 4) * (double)x + (double)sum);
                all += x;
            }
            if (__builtin_fabsf(all) < kTiny) { all = 1.0f; b->weights[0] = 1.0f; sum = loadFloat(p.lengths + 4); }
            length = sum / all;
        }
        b->scale[k] = length;
        b->place[k] = length * (loadFloat(p.at + 0x28) / loadFloat(p.at + 0x2C));
        if (!__builtin_isfinite(b->place[k]) || !__builtin_isfinite(length)) return kGame;
    }
    return kStore;
}

void store(const Blend& b)
{
    uint32_t w[kMostWeights];
    memcpy(w, b.weights, 4 * b.count);
    storeWords(b.weightsAt, w, b.count);
    for (uint32_t k = 0; k < b.clipCount; k++)
        if (b.one[k]) { storeFloat(b.clips[k].at + 0x2C, b.scale[k]); storeFloat(b.clips[k].at + 0x28, b.place[k]); }
    nanFloats(kS4aBlendGroup, "blend_weights", "weights", b.weightsAt, b.count);
    for (uint32_t k = 0; k < b.clipCount; k++) nanFloats(kS4aBlendGroup, "blend_weights", "clip place and scale", b.clips[k].at + 0x28, 2);
}

}   /* namespace */

bool moveBlendWeights(Addr blend, const float* wanted, uint32_t count, Vec profile)
{
    s_n.calls++;
    switch (workOut(blend, count, 0, wanted, profile, &s_b)) {
    case kGame: s_n.toGame++; return false;
    case kNothing: s_n.still++; return true;
    default: store(s_b); s_n.moved++; s_n.clips += s_b.clipCount; return true;
    }
}

bool blend_weights(ppu_context* c)
{
    if (!mainThread(c)) return false;
    s_n.calls++;
    switch (workOut(argInt(c, 3), argInt(c, 7), argInt(c, 8), 0, argVec(c, 2), &s_b)) {
    case kGame: s_n.toGame++; return false;
    case kNothing: s_n.still++; return true;
    default: store(s_b); s_n.moved++; s_n.clips += s_b.clipCount; return true;
    }
}

/* the check: worked out first (no store), then the game's version runs and every float it left is compared */
void blend_weights_check(ppu_context* c, ppu_hook_body body)
{
    if (!mainThread(c)) { runBody(c, body); return; }
    s_n.calls++; s_ck.calls++;
    static float before[kMostWeights];
    const Outcome o = workOut(argInt(c, 3), argInt(c, 7), argInt(c, 8), 0, argVec(c, 2), &s_b);
    Blend& b = s_b;
    const uint32_t n = b.count <= kMostWeights ? b.count : 0;
    if (o == kNothing) for (uint32_t k = 0; k < n; k++) before[k] = loadFloat(b.weightsAt + 4 * k);
    runBody(c, body);
    if (o == kGame) { s_n.toGame++; s_ck.toGame++; return; }
    const auto compare = [&](const char* what, Addr at, float pc) {
        const float game = loadFloat(at);
        const double size = __builtin_fabs((double)game) > 0.01 ? __builtin_fabs((double)game) : 0.01, off = __builtin_fabs((double)game - (double)pc) / size;
        s_ck.floats++;
        if (off > s_ck.worst) s_ck.worst = off;
        if (!(off <= 1e-4) && (s_ck.differ++, s_ck.shown++ < 24))
            fprintf(stderr, "[s4a-check] blend %08X (%u weights, %u clips) %s: game %.9g, PC %.9g\n", b.blend, b.count, b.clipCount, what, game, pc);
    };
    if (o == kNothing) { s_n.still++; for (uint32_t k = 0; k < n; k++) compare("weight (none moves)", b.weightsAt + 4 * k, before[k]); return; }
    s_n.moved++; s_n.clips += b.clipCount;
    for (uint32_t k = 0; k < n; k++) compare("weight", b.weightsAt + 4 * k, b.weights[k]);
    for (uint32_t k = 0; k < b.clipCount; k++)
        if (b.one[k]) { compare("clip scale", b.clips[k].at + 0x2C, b.scale[k]); compare("clip place", b.clips[k].at + 0x28, b.place[k]); }
}

void s4a_blend_report()
{
    typedef unsigned long long U;
    if (s_n.calls)
        fprintf(stderr, "[s4a] blend weights: %llu calls, %llu nothing to do (%llu another count), %llu moved with %llu clips, %llu playing clips looked at (once; the PS3 twice), %llu left to the game\n",
                (U)s_n.calls, (U)s_n.still, (U)s_n.noCount, (U)s_n.moved, (U)s_n.clips, (U)s_n.walked, (U)s_n.toGame);
    if (s_ck.calls)
        fprintf(stderr, "[s4a-check] blend weights: %llu calls, %llu floats compared, %llu not the same (worst %.2e), %llu left to the game\n", (U)s_ck.calls, (U)s_ck.floats,
                (U)s_ck.differ, s_ck.worst, (U)s_ck.toGame);
}

}   /* namespace game */
