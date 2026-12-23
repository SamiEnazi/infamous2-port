/* The vertex program constants of a draw, as PC code (vertex_constants.cpp): 0x34C278, the function map's
 * "dispatch_vertex_shader_table" (really 0x34C278..0x34DFB4, 7.5 KB; its only caller is the wrapper 0x34DFB4).
 * main_thread.cpp lists it with its address. It writes its command words itself, as the game did; the game
 * functions it uses (the curve 0x34B450, sin 0x6245A8, find_slot 0x34B0C8, fmod 0x622830, the fragment constant
 * patcher 0x2FEDB0 / 0x34E774, the context's no-room callback 0x536634) are called through game::call. */
#pragma once
#include "game_memory.h"

namespace game {

void vertex_constants(ppu_context*);              /* 0034C278 dispatch_vertex_shader_table */

/* PS3_PC_MAIN1_CHECK for 0034C278: the PC walk first, writing nothing and calling only the pure game functions it
 * needs (curve, sin, find_slot, fmod): it keeps the command words, the cache stores and the fragment constants it
 * would make. Then the game's own function runs; the words the game wrote at the context's write head are compared
 * (byte for byte; kinds 3 and 6, the rotation and the 3x3 product, to 1e-5), then the cache words and the fragment
 * program words the game patched. The game's results are the ones kept. A call that needs the context's callback
 * (no room) is only counted. Nested hooked functions should run the game's version while it runs (as MATERIAL). */
struct VertexConstantsCheck {
    uint64_t tables, words, wrong, skipped, shown;
    uint64_t kinds[16];                           /* how often each kind was met (the PC walk's count) */
    double worst;                                 /* the approximate words: largest relative difference */
};
extern VertexConstantsCheck g_vertexConstantsCheck;
void vertex_constants_check(ppu_context*, ppu_hook_body);
void vertex_constants_check_report();             /* stderr line: [main1-check] vertex_constants */

}   /* namespace game */
