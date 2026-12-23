/* The arithmetic of fight_rates.cpp, without the game (host test: tools/host/fight_rates_host.cpp).
 * Times are the game clock's ticks, 1440 a second; one frame of the PS3 is 48 of them. */
#pragma once
#include <stdint.h>
#include <string.h>

namespace game {
namespace rates {

const uint32_t kPs3Ticks = 48, kAlmostPs3 = 43;             /* 43: a PS3 frame that came a little early still counts as one */
const float kPs3Seconds = 1.0f / 30.0f, kPerTick = 1.0f / 1440.0f;

static inline bool finite(float x) { return __builtin_isfinite(x); }
/* a frame shorter than the PS3's, and no nonsense: only then is there anything to put right */
static inline bool shortFrame(float dt) { return dt > 1e-5f && dt < 0.0299f; }     /* (false for a NaN) */

/* ---- how often a character chooses (ai_target.cpp) ---- */
/* turns come every `apart` ticks, the last choice was `since` ago: true = the next turn still comes within `most` */
static inline bool nextTurnInTime(uint32_t since, uint32_t apart, uint32_t most) { return apart <= most && since <= most && since + apart <= most; }

/* ---- the controller's motion sensor, a PS3 frame ago ---- */
struct Tilt { float x, y, z; };
struct TiltPast {
    enum { kKept = 64 };
    struct { uint32_t tick; Tilt v; } s[kKept];
    uint32_t n, head;                                       /* head: the newest */
    void clear() { n = 0; head = 0; }
    void add(uint32_t tick, Tilt v)
    {
        head = (head + 1) % kKept;
        s[head].tick = tick; s[head].v = v;
        if (n < kKept) n++;
    }
    /* the newest sample at least a PS3 frame old; false = there is none, or it is too old to mean anything */
    bool before(uint32_t now, Tilt& v, uint32_t& age) const
    {
        for (uint32_t k = 0, i = head; k < n; k++, i = (i + kKept - 1) % kKept) {
            v = s[i].v; age = now - s[i].tick;
            if (age >= kAlmostPs3) return age <= 4 * kPs3Ticks;
        }
        return false;
    }
};
/* what "the last frame's sample" has to be for (v - it) / dt to be the change a second over `age` ticks */
static inline float asLastSample(float v, float old, float dt, uint32_t age) { return v - (v - old) * (dt / ((float)age * kPerTick)); }

/* ---- effects born at a rate from a contact ---- */
/* The game adds rate * dt per call and lets one be born when the sum reaches 1. `age`: ticks since the contact was last
 * looked at, 0 = it is new. What to add beforehand, so that a new contact counts for a PS3 frame, and one looked at less often
 * than drawn for the time that passed (a PS3 frame at most). 0 at 30 frames a second */
static inline float birthsMissed(float rate, float dt, uint32_t age)
{
    if (!(rate >= 0.0f) || !(rate < 1e6f) || !shortFrame(dt)) return 0.0f;
    float t = age && age < kPs3Ticks ? (float)age * kPerTick : kPs3Seconds;
    t -= dt;
    return t > 0.0005f ? rate * t : 0.0f;                   /* (a tick is 0.0007 s: the frame's own length, not something missed) */
}
/* The same without a contact to add up in (a shot's impact, once): the PS3 let it be born when rate / 30 reached 1.
 * The rate for which the game's rate * dt says the same */
static inline float rateOfOnce(float rate, float dt)
{
    if (!(rate >= 30.0f) || !(rate < 1e6f) || !shortFrame(dt) || rate * dt >= 1.0f) return rate;
    return 1.01f / dt;
}

/* ---- a roll of the dice that was made once a frame ----
 * Who asked, and with which numbers: within the PS3 frame the same question gets the same numbers, so the same answer */
struct HeldRoll {
    uint32_t who, whom, tick;
    /* true = a new roll is due (30 a second on the average, at whatever frame rate) */
    bool due(uint32_t a, uint32_t b, uint32_t now)
    {
        const uint32_t since = now - tick;
        if (who == a && whom == b && since < kPs3Ticks) return false;
        tick = who == a && whom == b && since < 2 * kPs3Ticks ? tick + kPs3Ticks : now;
        who = a; whom = b;
        return true;
    }
};

}   /* namespace rates */
}   /* namespace game */
