/* The characters on the world clock (engine/libs/game/inf2_worldclock.h; work/maps/pc-game-blueprint.md P1): which of them think
 * and move in this frame, and how long their own step is. Shared by character_brain.cpp (the behaviour) and locomotion.cpp (the
 * controllers); main thread only. The key of a character on the clock is its entity (the scene node: brain +0x30, controller +0x74).
 *
 * A character left out of a frame loses nothing:
 *   time     each half (thinking, moving) knows when it ran last and gets the game time since then as its step. The behaviour's
 *            own timers compare the clock's ticks with a stamp ("now >= then"), so a later look sees them all.
 *   events   the words other systems change when something happens to the character (its health, who hit it, its flags, what it
 *            hangs on, its target and point of interest; its state and restart request; its controller's path, settings and on /
 *            off) are compared every frame, also when it is not due. A change runs it in that same frame and promotes it for a while.
 *   fights   whoever does anything but the calm walking about (character_brain.cpp calm()) never runs below 30 Hz (wc_steady),
 *            the PS3's own rate; near Cole, aimed at, hit or fighting it is every frame by the clock's own rules. */
#pragma once
#include "game_memory.h"
#include "../../engine/libs/game/inf2_worldclock.h"

namespace game {

enum { kEventWords = 13 };

struct Person {
    Addr entity;
    uint32_t frame;                      /* the last frame it was asked about */
    struct Half { uint32_t asked, ran; double at; } move, think;  /* the frame it was asked about / ran in last, the clock's time then */
    uint32_t orders, mind;               /* the words above, folded */
    uint32_t seen[kEventWords];          /* what others do to it, word by word (char_clock.cpp readEvents) */
    uint32_t ticks;                      /* the clock's ticks when its behaviour ran last */
    bool due, calm, eventful;            /* eventful: an event in this frame */
};

/* the character's record, with this frame's answer in it (due) */
Person& person(Addr entity);
bool dueToMove(Person& p, Addr controller);        /* its controller, also when its orders changed */
bool dueToThink(Person& p, uint32_t mind, bool waiting);     /* its behaviour, also when its state was changed from outside (mind: those words, folded); waiting: not by its tier, else after 1/7.5 s */
float stepToMove(Person& p);                      /* the game time since it moved last; it counts as moved now */
float stepToThink(Person& p);
void ordersSeen(Person& p, Addr controller);     /* what its own update changed is no new order */
uint32_t ordersOf(Addr controller);
bool isCalm(Addr entity);                        /* another character: what its behaviour said last (false: none has) */

/* around its own update: what that changes of the event words is no event. (Something that had happened before it, later in the
 * frame than person() looked, stays one: found in the next frame.) */
struct OwnDoing {
    Person& p;
    bool clean;
    explicit OwnDoing(Person& who);
    ~OwnDoing();
    OwnDoing(const OwnDoing&) = delete;
    OwnDoing& operator=(const OwnDoing&) = delete;
};

inline uint32_t fold(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }

/* while it lives, the game clock's frame length reads `step`. Does nothing when that is the frame's own length, or when a
 * scheduler above has entered an object's time already (wc_enter does not nest). */
struct OwnTime {
    bool entered;
    explicit OwnTime(float step);
    ~OwnTime() { if (entered) wc_leave(); }
    OwnTime(const OwnTime&) = delete;
    OwnTime& operator=(const OwnTime&) = delete;
};

struct ClockCounts { uint64_t asked, due, byEvent, byOrder, byMind, starved, word[kEventWords]; };
extern ClockCounts g_clockCounts;

}   /* namespace game */
