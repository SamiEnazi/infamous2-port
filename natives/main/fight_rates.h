/* The fight at any frame rate (bug pass 2026-12-22, helper fr-fight): places where the game's code does something once per
 * drawn frame that was meant for its 30 frames a second. All by the game's own clock (slow motion included); at 30 frames a
 * second each does nothing.
 *
 *   PS3_PC_FIGHTRATE       all of them (default 1; also a live switch of the settings page)
 *   PS3_PC_FIGHTRATE_OFF   a list of the ones to leave out: choice, shake, impact, wander, turret
 *
 * choice   0x36D168: an enemy or passer-by in a fight or near Cole chooses what to react to ten times a second, as on the
 *          PS3, not three times less often than drawn: his reaction to something new is a roll of the dice each time
 * shake    0x175280: "the controller was shaken" compares the motion sensor with the last frame's; here with 1/30 s ago
 * impact   0x48A494 / 0x48A2FC: sparks, dust and sounds of things that hit or scrape: a short contact at a high frame rate
 *          counts for less than one birth, and one whose bodies are stepped 30 times a second is forgotten between two steps
 * wander   0x1D3E84: a rocket that strays off its path is given a new random direction 30 times a second, not every frame
 * turret   0x3C1EBC: a turret looks at a target it would refuse and takes it anyway one time in twenty, each time it is asked: here the
 *          answer stands for 1/30 s */
#pragma once
#include "game_memory.h"

namespace game {
enum FightRate { kRateChoice, kRateShake, kRateImpact, kRateWander, kRateTurret, kRateCount };
bool fight_rate_on(FightRate which);
void fight_rates_install();                                 /* main_thread.cpp's install(): switches read, hooks set */
}
