/* The arithmetic of world_rates.cpp and of walk_control.cpp's start, without the game (host test: tools/host/world_rates_host.cpp).
 * Ticks are the game clock's, 1440 a second; one frame of the PS3 is 48 of them. */
#pragma once
#include <math.h>
#include <stdint.h>

namespace game {
namespace worldrate {

const uint32_t kPs3Ticks = 48, kAlmostPs3 = 43;             /* 43: a PS3 frame that came a little early still counts as one */
const float kPs3Seconds = 1.0f / 30.0f;

/* a frame shorter than the PS3's, and no nonsense: only then is there anything to put right (false for a NaN) */
static inline bool shortFrame(float dt) { return dt > 1e-5f && dt < 0.0299f; }

/* ---- something the game does once a frame: asked every frame, yes 30 times a second, never more than once a frame ---- */
struct PerPs3Frame {
    uint32_t last, saved;
    bool begun;
    bool due(uint32_t now)
    {
        const uint32_t passed = now - last;
        last = now;
        if (!begun || passed > 0x7FFFFFFFu) { begun = true; saved = 0; return true; }      /* (the first, or the clock went back: a load) */
        if (passed >= 2 * kPs3Ticks) { saved = 0; return true; }
        saved += passed;
        if (saved < kPs3Ticks) return false;
        saved -= kPs3Ticks;
        if (saved > kPs3Ticks) saved = kPs3Ticks;
        return true;
    }
};

/* ---- a mark that holds "in the frame it was made in": how long that frame was on the PS3 ---- */
static inline bool stillThatFrame(uint32_t now, uint32_t made) { return now - made < kAlmostPs3; }         /* (made later than now: a huge number, no) */

/* ---- does he want to walk? ----
 * The walkers' job lets the wish differ from the velocity he has by push * step at most. The game starts him when the wish is
 * longer than a fixed least speed (5 cm/s; push 1000 cm/s2): below 1/200 s a step he never gets there from rest.
 * Here: how long the wish would be after a PS3 frame. Only where that limit held it back (0.9: a job's step is up to 3% off his own; else it
 * is what he wants), and only where
 * it makes him faster; never past the velocity he would like (`freely`, before stepping aside) */
struct Flat { float x, y; };
static inline float lengthOf(float x, float y) { return sqrtf(x * x + y * y); }
static inline float wishAfterPs3Frame(Flat going, Flat wish, Flat freely, float push, float step)
{
    const float now = lengthOf(wish.x, wish.y);
    if (!shortFrame(step) || !(push > 0.0f) || !(push < 1e7f)) return now;
    const float dx = wish.x - going.x, dy = wish.y - going.y, change = lengthOf(dx, dy);
    if (!(change >= 0.9f * push * step) || !(change > 1e-6f)) return now;
    if (!(now >= lengthOf(going.x, going.y))) return now;
    const float room = lengthOf(freely.x - going.x, freely.y - going.y) / change, frames = kPs3Seconds / step;
    if (!(room > 1.0f)) return now;                         /* (nor for a NaN) */
    const float more = room < frames ? room : frames;
    const float then = lengthOf(going.x + dx * more, going.y + dy * more);
    return then > now && then < 1e7f ? then : now;
}

/* ---- a place between 0 and 1 that goes on by a tiny bit a frame ----
 * As a float it cannot take the step of a short frame (a day's 1/86400 a second at 300 frames: 4e-8, a float's own step near 1:
 * 6e-8). The game's float is written from a double; a value the game put there itself counts anew */
struct Drift {
    double at;
    float shown;
    float next(float was, double step)                      /* was: what the game's memory holds now */
    {
        if (was != shown || !(at > -1.0 && at < 1.0)) at = was;
        const double to = at + step;
        if (!(to > -1e6 && to < 1e6)) { at = shown = 0.0f; return 0.0f; }
        at = to - (double)(int64_t)to;                      /* (fmod 1, the sign kept, as the game's) */
        shown = (float)at;
        return shown;
    }
};

/* ---- a PS3 frame in the world's time ----
 * `real`: this frame's length, `scale`: how fast the world goes (a fast fall is in slow motion). 0 = this frame is as long as the PS3's:
 * then nothing is to be done, whatever the world's own time says */
static inline float ps3Frame(float real, float scale)
{
    if (!shortFrame(real)) return 0.0f;
    return (scale > 0.01f && scale < 4.0f ? scale : 1.0f) * kPs3Seconds;
}
static inline bool partOfPs3Frame(float dt, float ps3) { return ps3 > 0.0f && ps3 < 0.2f && dt > 1e-5f && dt < ps3 * 0.99f; }    /* (false for a NaN) */

/* ---- the fall of people ----
 * In the air the game adds gravity to the velocity and moves a person by the NEW velocity for the whole step: over a fall that is
 * gravity * step / 2 a second more than the sum's limit, 25 cm/s at 30 frames, 2.5 at 300. A knock upwards ended lower at 30.
 * The game keeps "velocity now" and "velocity next" and moves by their mean. Here "now" is put where that mean has the PS3 frame's
 * share in it whatever the step: the same places at the same times. `next`: along gravity, after this step */
static inline bool fallStep(float gravity, float dt, float ps3)         /* a step to put right */
{
    return gravity < -1.0f && gravity > -1e5f && partOfPs3Frame(dt, ps3);
}
static inline bool isGravityStep(float now, float next, float gravity, float dt)       /* (false for a NaN) */
{
    const float by = next - now - gravity * dt;
    return by > -0.05f && by < 0.05f && next > -1e5f && next < 1e5f;
}
static inline float fallNow(float next, float gravity, float dt, float ps3) { return next + gravity * (ps3 - dt); }

/* ---- a damped spring ----
 * The game: push = pull * (target - place) - brake * speed; speed' = speed + push * dt; place += (speed + speed') / 2 * dt.
 * One step is a 2x2 matrix M on (place - target, speed). M for a PS3 frame to the power dt / ps3 is the step whose results, put
 * together, are the PS3's: x *= pow(0.9, dt * 30) for a spring. `false`: too stiff for that (at 30 it swings from frame to frame) or
 * a frame as long as the PS3's: the game's own step */
struct SpringStep { float pp, ps, sp, ss; };                            /* place' = pp place + ps speed; speed' = sp place + ss speed */
static inline bool springStep(float pull, float brake, float dt, float ps3, SpringStep* out)
{
    if (!partOfPs3Frame(dt, ps3) || !(pull >= 0.0f && pull < 1e5f) || !(brake >= 0.0f && brake < 1e4f)) return false;
    const double h = ps3, k = pull, c = brake;
    double a = 1.0 - k * h * h * 0.5, b = h - c * h * h * 0.5, d = -k * h, e = 1.0 - c * h;     /* M */
    double det = a * e - b * d, left = (double)dt / h;                                           /* (left: 0 .. 0.99) */
    const double mean = (a + e) * 0.5;
    if (!(det > 1e-6) || (mean <= 0.0 && mean * mean >= det)) return false;                      /* it has no such power */
    double pp = 1.0, ps = 0.0, sp = 0.0, ss = 1.0;
    for (int i = 0; i < 10; i++) {                                      /* the exponent in halves: root after root of M */
        const double s = sqrt(det), t2 = a + e + 2.0 * s;
        if (!(t2 > 1e-9)) return false;
        const double t = 1.0 / sqrt(t2);
        a = (a + s) * t; b *= t; d *= t; e = (e + s) * t; det = s;
        left *= 2.0;
        if (left >= 1.0) {
            left -= 1.0;
            const double x = pp * a + ps * d, y = pp * b + ps * e, z = sp * a + ss * d, w = sp * b + ss * e;
            pp = x; ps = y; sp = z; ss = w;
        }
    }
    a = 1.0 + left * (a - 1.0); b *= left; d *= left; e = 1.0 + left * (e - 1.0);                /* the last bit, less than a thousandth of the frame */
    out->pp = (float)(pp * a + ps * d); out->ps = (float)(pp * b + ps * e);
    out->sp = (float)(sp * a + ss * d); out->ss = (float)(sp * b + ss * e);
    return __builtin_isfinite(out->pp) && __builtin_isfinite(out->ps) && __builtin_isfinite(out->sp) && __builtin_isfinite(out->ss);
}

/* ---- the slow motion of a fast fall ----
 * The game sets the world's pace once a frame from Cole's speed as the frame begins, for the whole next frame: on average the pace is
 * 1.5 frames behind the speed. Here what it set is kept with its time, and what it set 1.5 * (a PS3 frame - this frame) ago is given.
 * The pace the game holds before the first one (1, on the ground) counts as set long ago. */
struct PaceOfPs3 {
    static const uint32_t kKept = 256;                      /* 50 ms at 5000 frames a second; with more the oldest one is given */
    double at[kKept], now;
    float pace[kKept], given;
    uint32_t count, tick;
    bool begun;

    void keep(double when, float value) { at[count % kKept] = when; pace[count % kKept] = value; count++; }
    /* set: what the game made of the speed now; before: what the clock held until then; real: this frame's seconds; ticks: the world's clock */
    float next(float set, float before, float real, uint32_t ticks)
    {
        if (!(set > 0.1f && set <= 1.0f) || !(real >= 0.0f && real < 0.2f)) { begun = false; return set; }       /* (also a NaN) */
        if (!begun || before != given || ticks - tick > 288u) {                        /* a new fall, or somebody else set it */
            begun = true; count = 0; now = 0.0;
            keep(-1.0, before > 0.1f && before <= 1.0f ? before : set);
        } else {
            if (real <= 1e-5f) return given;                /* no time went by */
            now += real;
        }
        tick = ticks;
        keep(now, set);
        given = set;
        if (!shortFrame(real)) return given;
        const double then = now - 1.5 * ((double)kPs3Seconds - real);
        uint32_t i = count - 1;                             /* the newest one that is not after `then` */
        const uint32_t oldest = count > kKept ? count - kKept : 0;
        while (i > oldest && at[i % kKept] > then) i--;
        const uint32_t a = i % kKept, b = (i + 1) % kKept;
        if (at[a] >= then || i + 1 >= count || i == 0) given = pace[a];        /* (i == 0: the pace before the fall holds until the first one) */
        else given = pace[a] + (pace[b] - pace[a]) * (float)((then - at[a]) / (at[b] - at[a]));
        return given;
    }
};

}   /* namespace worldrate */
}   /* namespace game */
