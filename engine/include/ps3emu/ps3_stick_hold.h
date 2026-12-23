/*
 * ps3_stick_hold -- a released stick that springs back past its centre, at any frame rate (pure;
 * libs/input/tests/test_stick_hold.c).
 *
 * The game's stick filter (inFAMOUS 2: 0x198808, once a frame for each stick) remembers how far the stick was
 * out ("held") and takes 0.2 off that each FRAME. While the stick is nearer the centre than what is left, the
 * old direction stays: a stick let go that swings a little to the other side does not turn Cole round or jerk
 * the camera back. That is 83 ms after a full push at 60 fps, but 17 ms at 300: and a stick takes longer than
 * that to come back, so above ~100 fps the guard never closes.
 *
 * Here the 0.2 is per 1/60 s when frames are shorter than that. At 60 fps and below nothing changes (the caller
 * runs the game's own code). While the old direction is held the length only falls: the game scales the last
 * output by (new length / held) each frame, which at many short frames would fall faster than the stick does.
 */
#ifndef PS3EMU_PS3_STICK_HOLD_H
#define PS3EMU_PS3_STICK_HOLD_H
#include <math.h>

#define PS3_STICK_HOLD_STEP 0.2f

/* 1: frames of this length (seconds) need the filter below; 0: the game's own, also for a length that is none */
static inline int ps3_stick_hold_wanted(float dt) { return dt > 0.0f && dt < 1.0f / 60.5f; }

/* px, py, held: the last frame's output and memory. f: this frame's length (0..1) after the dead zone.
 * 1 = the old direction is kept: *x, *y and *held are the new ones. 0 = this frame's stick as it is. */
static inline int ps3_stick_hold(float px, float py, float held, float f, float dt, float* x, float* y, float* new_held)
{
    if (!(held > 0.0f && held <= 1.5f) || !(f >= 0.0f) || !ps3_stick_hold_wanted(dt)) return 0;
    const float left = held - PS3_STICK_HOLD_STEP * 60.0f * dt;
    if (!(left > f)) return 0;
    const float len = sqrtf(px * px + py * py);
    if (!(len <= 1.5f)) return 0;                       /* not a stick's: NaN too */
    const float k = len > f ? f / len : 1.0f;
    *x = px * k;
    *y = py * k;
    *new_held = left;
    return 1;
}
#endif
