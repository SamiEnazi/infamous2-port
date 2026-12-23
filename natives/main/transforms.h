/* The scene's transforms (track C3, 2026-12-22): a node's world matrix is made when the node moved, not when it is ticked.
 * Group 115 PS3_PC_TRANSFORMS of main_thread.cpp's kGroups.
 *
 * The game made ~785 / 445 / 790 world matrices a frame (crowd / flight / fight), one for every ticked node, and gave each a
 * new stamp (node +0xF0 = ++serial). The stamp is the game's own "has it moved?": its readers (0x9F4A0 a bone kept, 0x32A268
 * a facing kept, 0x14EB14 a rail's segments, 0x32D444 the re-skin, 0x9ED70) compare it with the one they saw last, and it
 * was new every time. Here it is new when the matrix is.
 *
 *  - 0x4AB698: the node's inputs and its parent's joint against xform_store.h's row: the same = nothing is computed or written.
 *  - the pass (inf2_transforms.h, called by the world tick): the items whose tick is only this are taken out of the tick.
 *
 * A node whose joints are driven by something else (an animation, a wreck's parts: more joints than its own matrix) keeps the
 * game's behaviour, a new stamp each tick: its joints change without its matrix. */
#pragma once
#include "game_memory.h"

namespace game {

enum { kTransformsGroup = 115 };

void transform_update(ppu_context*);                 /* 004AB698 (r3 = the node) */
void transforms_install(bool on, bool count);        /* no guest memory: before the game is loaded */
void transforms_report();

}   /* namespace game */
