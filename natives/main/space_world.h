/* The world's spatial service, the game's side (track C1b; space_grid.h has the grids themselves). What the game's
 * characters ask the world, answered from host grids instead of a walk over everything per question.
 *
 *   The ground        every ground mesh the game has loaded and the lists of the nav layers, each list in a BoxGrid that is
 *                     KEPT: made when its list changes (streaming), a mesh that moves is told by its own update and put
 *                     aside. 0x27C6D8 (the ground under / over a point: 13 calls a frame in the crowd, 50 meshes each) and
 *                     ground_query.cpp (where a character stands) look at the meshes of one cell.
 *   The cover part    of the characters' update 0x1DDFA4: 0x1DD7F0 (who gets which place around a target) with 0x1DC6B4
 *                     (each one's state) and 0x1DC330 (has he reached his goal, and is it on his level), as PC code. The
 *                     last is asked twice a frame for each character: the second time is the first one's answer.
 *   What moves        space_things(): the AI's targets in a MovingGrid (ai_target.cpp puts them in, once a frame, only what
 *                     changed). Others may ask it.
 *   Where to stand    space_contact.cpp: 0x280F18 (a point put on the ground of its region and out of the things there: 12 calls a
 *                     frame in the crowd), 0x269774 (who asks: 64), 0x266898 (the nearest point of a path: 22), 0x1DBA0C.
 *   What is in sight  space_sight.cpp: 0x285CC4 (the free parts of a straight way: 5), 0x278800 (the same as the characters ask it;
 *                     the answer stands while neither has moved, until the asker's next update).
 *   Kept answers      an answer whose asker the world clock updates less often than every frame stands until his next update
 *                     (inf2_worldclock.h); an AI character chooses its target as often as on the PS3 (ai_target.cpp). A
 *                     fighting or near character is in the every-frame tier: never kept.
 *
 * Switches (all on; 0 = the code that was there before, whole): PS3_PC_SPACE (everything here), PS3_PC_SPACE_GROUND,
 * PS3_PC_SPACE_COVER, PS3_PC_SPACE_TARGETS, PS3_PC_SPACE_FILTER (0x29A1E0's filter without a game call), PS3_PC_SPACE_KEEP
 * (kept answers), PS3_PC_SPACE_CONTACT (where to stand), PS3_PC_SPACE_SIGHT (what is in sight), PS3_PC_SPACE_CROWD (the walking
 * people's job: native_jobs/job200.c). PS3_PC_SPACE_CHECK=1: 0x27C6D8, 0x1DC330, 0x280F18, 0x266898 and 0x285CC4 also run as
 * the game's, results compared, the game's stay (kept answers off). PS3_PC_SPACE_STATS=1: the counts, every 2048 frames ([space] lines). */
#pragma once
#include "game_memory.h"
#include "space_grid.h"

namespace game {

enum SpaceSwitch { kSpaceGround, kSpaceCover, kSpaceTargets, kSpaceFilter, kSpaceKeep, kSpaceContact, kSpaceSight, kSpaceSwitches };
bool space_on(SpaceSwitch s);
void space_install();                                   /* main_thread.cpp, after the table's own hooks */

/* A list of ground meshes in a grid on two of the hex axes (lanes 0 and 2 of ground::onHexAxes). handles: the list's words
 * are handles of the mesh pool (the nav layers); else they are records (the world's list). 0 = no grid (not the main
 * thread, a short list, no memory): ask each one. Good until the next call of anything here. */
const BoxGrid* space_ground(const ppu_context* c, Addr array, int32_t n, bool handles);

/* the AI's targets where they are now: ids are the game's target objects */
MovingGrid& space_things();

/* may the answer that `asker` (a character's entity) got at `tick`, with this serial, stand? (kept answers) */
struct SpaceStamp { uint32_t tick, serial; };
bool space_still_holds(Addr asker, const SpaceStamp& s, uint32_t now);
SpaceStamp space_stamp(Addr asker, uint32_t now);
/* may `asker`, who asked last at tick `asked`, leave it at that for now? (less than `ticks` ago; never a character of the
 * every-frame tier, never without the world clock) */
bool space_rests(Addr asker, uint32_t asked, uint32_t now, uint32_t ticks);

}   /* namespace game */
