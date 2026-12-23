/* The segments of a phase-matched clip (a walk: foot down, foot up, ...) that went by since it was looked at last (track C1c, item 5;
 * work/maps/pc-game-blueprint.md "a skipped update must not lose an event"). The game looked 30 times a second and told the
 * footsteps about the segment it found (0x25D1C -> 0x25B64 -> 0x365FCC); a character looked at 7.5 times a second jumps over some.
 *
 * Which ones went by cannot be told from the two segments alone: from 3 to 2 of 4 is a step back (the weights of a blend moved
 * a little) or three steps on, and 0 to 0 may have been round once. So the place inside the segments is taken too: that gives the
 * way but for whole laps, and the clip's own position (it moved on by `moved` seconds, below 0 = backwards) says which it was:
 * the nearest. No game memory and no library in here: tests/pose_rate/steps_test.cpp runs it as it is. */
#pragma once
#include <stdint.h>

namespace game {

enum { kMostSteps = 16 };

/* how far the clip moved from `was` to `is` (both in 0..length) when it plays in the direction of `rate` */
static inline float clipMoved(float was, float is, float length, float rate)
{
    float d = is - was;
    if (rate > 0.0f && d < 0.0f) d += length;
    if (rate < 0.0f && d > 0.0f) d -= length;
    return d > -1.0e6f && d < 1.0e6f ? d : 0.0f;                 /* (NaN: it did not move) */
}

/* The segments to tell, in order, the last one always `is`: into out[], returns how many; 0 = it stayed in its segment.
 * wasIn, isIn: how far into them, 0..1. lasts(j): how long segment j takes, in the unit of `moved`. */
template <class Lasts>
static inline int32_t stepsPassed(int32_t was, float wasIn, int32_t is, float isIn, int32_t count, float moved, Lasts lasts, int32_t out[kMostSteps])
{
    out[0] = is;
    const int32_t plain = was == is ? 0 : 1;                     /* what the game does: the new segment, if it is one */
    if (count < 2 || count > kMostSteps || was < 0 || was >= count || is < 0 || is >= count || !(moved > 0.0f || moved < 0.0f) ||
        !(wasIn >= 0.0f && wasIn <= 1.0f && isIn >= 0.0f && isIn <= 1.0f)) return plain;
    float lap = 0.0f, a = 0.0f, b = 0.0f;                        /* the two places in the lap */
    for (int32_t j = 0; j < count; j++) {
        const float t = lasts(j);
        if (!(t >= 0.0f && t < 1.0e6f)) return plain;            /* (NaN too) */
        if (j == was) a = lap + wasIn * t;
        if (j == is) b = lap + isIn * t;
        lap += t;
    }
    if (!(lap > 1.0e-4f)) return plain;
    const float laps = (moved - (b - a)) / lap;
    if (!(laps > -2.0f && laps < 2.0f)) return plain;            /* (nobody waits that long: the lengths are of another clip) */
    const int32_t whole = (int32_t)(laps + 8.5f) - 8;            /* the nearest whole number */
    const float way = b - a + (float)whole * lap;
    if (!((moved > 0.0f && way > 0.0f) || (moved < 0.0f && way < 0.0f))) return plain;      /* a blend moved it back a little */
    const int32_t dir = moved > 0.0f ? 1 : count - 1;
    /* on from `was` to `is`: past the lap's end so often that the way comes out */
    int32_t n = 0, ends = moved > 0.0f ? whole : -whole;
    for (int32_t j = was; !(j == is && ends <= 0);) {
        const int32_t next = (j + dir) % count;
        if (moved > 0.0f ? next < j : next > j) ends--;
        if (n == kMostSteps) { out[0] = is; return plain; }
        out[n++] = j = next;
    }
    return n;
}

}   /* namespace game */
