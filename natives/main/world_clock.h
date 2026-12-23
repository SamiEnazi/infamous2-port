/* The world clock (engine/libs/game/inf2_worldclock.h: the interface, its meaning and its owner) as the game module sees
 * it: the engine's functions come through PS3_MODULE_IMPORTS, whose build turns the names into macros, so each has a
 * declaration of its own on one line. Only what natives/main uses. */
#pragma once
#include <stdint.h>

extern "C" int wc_on(void);
extern "C" int wc_tier(uint32_t obj);
extern "C" void wc_enter(float dt);
extern "C" void wc_leave(void);
extern "C" void wc_promote(uint32_t obj, float seconds);
extern "C" void wc_steady(uint32_t obj, float seconds);

namespace game { enum { kEveryFrame = 0, kWorld = 1, kFar = 2, kHidden = 3 }; }      /* wc_tier_t */
