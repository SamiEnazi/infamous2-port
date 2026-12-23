/* The world at any frame rate (bug pass 2026-12-22, helper fr-world4): broken pieces, people on foot, clouds. Each is something
 * the game does or decides once per drawn frame that was meant for its 30 frames a second. At 30 frames a second they do nothing.
 *
 *   PS3_PC_WORLDRATE       all of them (default 1; also a live switch of the settings page)
 *   PS3_PC_WORLDRATE_OFF   a list of the ones to leave out: debris, siblings, walk, clouds, fall, springs, slowmo
 *   PS3_PC_WORLDRATE_LOG   1: a line every ten seconds of play with what they met, also when they are off
 *
 * debris    0x621D8: while more than 20 broken pieces lie about, the farthest one goes, one a frame. Here 30 a second at most:
 *           at 300 frames a wall's pieces were gone ten times sooner
 * siblings  0x63DFC: pieces of the same thing do not push each other apart in the frame they are made in. Here for 1/30 s
 * walk      walk_control.cpp: somebody near Cole who stands starts to walk when his wish is longer than 5 cm/s, but the wish grows by
 *           1000 cm/s2 * the frame from rest: above 200 frames a second he stood for ever
 * clouds    0x31F83C: the clouds' places go on by less than a float can hold when frames are short: kept as doubles
 * fall      0x4A8778 from 0x367810: whoever has no ground under him moves by the velocity AFTER the step's gravity: 25 cm/s too fast at 30
 *           frames, 2.5 at 300, so a fall is slower and a knock upwards higher the more frames are drawn. Here as at 30, at any rate.
 *           (Cole's jump 0x19B53C, people who are knocked over 0x36ECC4, thrown things: exact in the game itself, not touched.)
 * springs   0x2A657C the camera's and 0x4A108 a walker's lean: a coarse sum, up to a tenth of the way off between 30 and 300 frames in
 *           the middle of a swing. Here the step is the PS3 frame's to the power of this frame's share: the same swing at any rate.
 *           (Both: a PS3 frame is shorter by the world's own pace in slow motion, as in a fast fall.)
 * slowmo    0x19BAB8: while Cole falls faster than 700 cm/s the world goes slower, down to 0.7 at 2000. It is set once a frame from the speed he
 *           had when the frame began and holds for the whole next frame, so it is a frame and a half behind him: 50 ms at 30 frames a second,
 *           5 ms at 300. The slow motion took hold earlier and a long fall, or a glide, was up to 1.8% behind. Here it is 50 ms at any rate */
#pragma once
#include "game_memory.h"

namespace game {
enum WorldRate { kWorldDebris, kWorldSiblings, kWorldWalk, kWorldClouds, kWorldFall, kWorldSprings, kWorldSlowmo, kWorldRateCount };
bool world_rate_on(WorldRate which);
void world_rate_walk_met(float least, float push);          /* walk_control.cpp: one who would have stood without `walk` */
float world_rate_lean();                                    /* walk_control.cpp, `springs` for the lean: a PS3 frame's length in the world's time, 0 = the game's own step */
void world_rates_install(bool walkIsChecked);               /* main_thread.cpp's install(): switches read, hooks set. walkIsChecked: row 86 is
                                                             * compared with the game's own code, so `walk` stays out of it */
}
