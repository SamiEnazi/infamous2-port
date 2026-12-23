/* Part of row 86 PS3_PC_WALKCONTROL (walk_control.cpp): the clips of a walk and of a lean (walk_clips.h).
 *
 * 0x2498C lean:  the row pair for the speed (0x1E424), each row's 11 shares (0x223E4C) added into the wanted weights (0x223888).
 * 0x2521C walk:  the same pair; the middle clip and two neighbours round the wanted velocity (0x24B68: 0x1F2FC for each clip's velocity
 *                and length at this speed), their shares, split between the pair's rows.
 * Then the weights move toward the wanted ones (0x1FD5C, blend_weights.cpp).
 * The PS3 builds these in arrays on the game's stack through 6 to 9 calls each; here host arrays, no calls. A blend with more clips
 * than the PS3's own array holds (32), no rows, or numbers that are not finite is the game's from the start. */
#include "characters_s4a.h"
#include "nan_check.h"
#include "walk_clips.h"

namespace game {
bool groupOn(int group);                                         /* main_thread.cpp: the group's switch */
namespace {

struct Rows { Addr a, b; float toB; };                           /* two rows of clips and how far the speed is from the first to the second */
/* 0x1E424 */
bool rowsFor(Addr clips, float speed, Rows* r)
{
    const Addr rows = load32(clips + 0x7C);
    const int32_t count = (int32_t)load32(clips + 0x80);
    if (count < 1) return false;
    if (count == 1) { *r = Rows{rows, rows, 0.0f}; return true; }
    int32_t k = 0;
    while (k < count - 2 && !(speed < loadFloat(rows + 80 * (k + 1) + 0x20))) k++;
    r->a = rows + 80 * k;
    r->b = r->a + 80;
    const float from = loadFloat(r->a + 0x20), t = (speed - from) / (loadFloat(r->b + 0x20) - from);
    r->toB = t >= 1.0f ? 1.0f : t >= 0.0f ? t : 0.0f;            /* (two rows of one speed: NaN is 0) */
    return true;
}
PC_INLINE int32_t clipOf(Addr row, int direction) { return (int32_t)load32(row + 0x24 + 4 * direction); }

/* a direction's clips in both rows, and the velocity and length they have together (0x1F2FC) */
struct Step { int32_t a, b; float length; Vec velocity; };
bool stepOf(Addr table, uint32_t count, const Rows& r, int direction, Step* s)
{
    s->a = clipOf(r.a, direction);
    s->b = clipOf(r.b, direction);
    if ((uint32_t)s->a >= count || (uint32_t)s->b >= count) return false;
    const Addr a = table + 48 * s->a, b = table + 48 * s->b;
    const float la = loadFloat(a + 4), lb = loadFloat(b + 4);
    s->length = r.toB * (lb - la) + la;
    if (!(s->length > 0.0f)) return false;
    const Vec wayA = mul(loadVec(a + 0x10), splat(la)), wayB = mul(loadVec(b + 0x10), splat(lb));
    s->velocity = mul(mulAdd(sub(wayB, wayA), splat(r.toB), wayA), splat(1.0f / s->length));
    return true;
}
PC_INLINE bool positive(Vec v, Vec w) { return first(dot3(v, w)) > 0.0f; }

bool leanWeights(Addr clips, uint32_t count, Vec lean, float speed, float* wanted)
{
    Rows r;
    if (!rowsFor(clips, speed, &r)) return false;
    const float x = first(lean), y = first(lane<1>(lean));
    for (int side = 0; side < 2; side++) {
        const float part = side ? 1.0f - (1.0f - r.toB) : 1.0f - r.toB;
        if (!(part > 9.99999975e-05f)) continue;
        int32_t clip[kDirections];
        float share[kDirections];
        for (int k = 0; k < kDirections; k++) clip[k] = clipOf(side ? r.b : r.a, k);
        if (!side) leanShares(clip, x, y, share);
        else {
            int32_t firstRow[kDirections];                       /* (the shares are laid out by the first row for both, as the game does) */
            for (int k = 0; k < kDirections; k++) firstRow[k] = clipOf(r.a, k);
            leanShares(firstRow, x, y, share);
        }
        for (int k = 0; k < kDirections; k++) {
            if (clip[k] < 0) continue;
            if ((uint32_t)clip[k] >= count) return false;
            wanted[clip[k]] += part * share[k];
        }
    }
    return true;
}

bool walkWeights(Addr clips, Addr entity, uint32_t count, Vec velocity, float speed, float* wanted)
{
    Rows r;
    const Addr holder = load32(load32(clips + 0x34));
    if (!holder || !rowsFor(clips, speed, &r)) return false;
    const Addr table = load32(load32(holder) + 0x40);
    const Vec scale = entityScale(clips, entity);
    Step middle, a, b, other;
    if (!stepOf(table, count, r, 0, &middle) || !stepOf(table, count, r, 1, &a) || !stepOf(table, count, r, 2, &other)) return false;
    const Vec from = sub(velocity, middle.velocity);
    const bool ahead = positive(from, sub(a.velocity, other.velocity));
    if (!ahead) a = other;
    const int one = clipOf(r.a, 5) >= 0 ? 5 : ahead ? 6 : 7, two = clipOf(r.a, 8) >= 0 ? 8 : ahead ? 9 : 10;
    if (!stepOf(table, count, r, one, &b) || !stepOf(table, count, r, two, &other)) return false;
    if (!positive(from, sub(b.velocity, other.velocity))) b = other;
    const auto away = [&](const Step& s) { return mul(sub(velocity, mul(scale, s.velocity)), splat(s.length)); };
    float shareA, shareB, shareMiddle;
    triangleShares(away(middle), away(a), away(b), &shareB, &shareA, &shareMiddle);
    const auto put = [&](const Step& s, float share) {
        wanted[s.a] += share - share * r.toB;
        wanted[s.b] += share * r.toB;
    };
    put(b, shareB); put(a, shareA); put(middle, shareMiddle);
    return true;
}

void setClips(ppu_context* c, Addr blend, Vec profile, Vec value, float speed, bool walk)
{
    const Addr clips = load32(blend + 0x14);
    const uint32_t count = load32(clips + 0x64);
    float wanted[kMostBlendClips + 4] = {};
    const Vec side = load8(blend + 0xAE) ? mul(value, _mm_setr_ps(1, -1, 1, 0)) : value;            /* the mirrored animation */
    if (groupOn(kS4aBlendGroup) && count - 1u < (uint32_t)kMostBlendClips &&
        (walk ? walkWeights(clips, load32(blend + 0x1C), count, side, speed, wanted) : leanWeights(clips, count, side, speed, wanted)) &&
        moveBlendWeights(blend, wanted, count, profile)) return;
    c->gpr[3] = blend;
    c->fpr[1] = speed;
    returnVec(c, profile);                                       /* v2 */
    _mm_storeu_si128((__m128i*)&c->vr[3], swapWords(_mm_castps_si128(value)));
    call(c, Method{walk ? 0x0002521Cu : 0x0002498Cu, (uint32_t)c->gpr[2]}, walk ? 0x001DD0EC : 0x001DD1A8);
}

}   /* namespace */

void leanClips(ppu_context* c, Addr blend, Vec profile, Vec lean, float speed) { setClips(c, blend, profile, lean, speed, false); }
void walkClips(ppu_context* c, Addr blend, Vec profile, Vec velocity, float speed) { setClips(c, blend, profile, velocity, speed, true); }

}   /* namespace game */
