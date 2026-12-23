/* The aiming mark a mission script puts on the screen (class 442, the scripts' RETICLE_UI: POS_RETICLE, ADD_RETICLE_JOLT, FIRE_POWER)
 * at any frame rate (bug pass 2026-12-22, helper fr-world2). Not Cole's own aiming mark.
 *
 * Its step 0x2EB7CC speeds up by the frame's time, but then moves by its whole speed once per drawn frame: a stick held over
 * carries it twice as far in a second at 60 fps as at the PS3's 30, ten times as far at 300. Here it moves by the part of a
 * PS3 frame that passed; at 30 fps nothing changes, below 30 it is the game's own.
 *
 *   PS3_PC_RETICLERATE   default 1; 0: the game's own step; also a live switch of the settings page */
#pragma once

namespace game {
void aim_reticle_install();                                 /* main_thread.cpp's install(): the switch read, the hook set */
}
