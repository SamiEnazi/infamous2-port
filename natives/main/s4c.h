/* S4c, the world managers (road traffic, entity slots, scoring, missions) as PC code (native/s4c, 2026-12-22;
 * work/maps/main-thread-systems-plan.md 6.4). Groups of main_thread.cpp's kGroups (S4c has 100-109).
 *
 * Group 100 PS3_PC_S4C_SKIN   0x32D444 update_skinning_dirty (vt+0x94 of every entity class, 120-150 calls a frame): the game's own
 *                             stamp (+0x1D4 against +0xF0) says whether anything changed; clean = nothing to do (the game ran
 *                             its whole prologue and two loads to find out), dirty = the game's re-skin.
 * Group 101 PS3_PC_S4C_ATTACH 0x32771C character_update_attach_children (vt+8, 114-135 calls a frame) with its three virtual
 *                             thunks (0x4A8E0C, 0x4A8DCC called directly), the visibility chain and the children's type test
 *                             (the one-line type getters read, as S3 does) as one PC function; 0x325514 entity_post_destroy
 *                             (vt+0x98's caller, same count): vt+0x98, the second set of bone matrices, then 0x324388.
 * Group 102 PS3_PC_S4C_GRID   0x278C04 gather_visible_objects: the cells' object lists (0x283850 / 0x4D9024 / 0x4D9070 inline),
 *                             the +0x54 marks, no iterator in guest memory.
 * The city at the world's rate (track C2, world_traffic.cpp, world_zones.cpp; roots only, each owned from its entry):
 * Group 103 PS3_PC_S4C_TRAFFIC the road traffic 0x3BA7F8 (its job, its rays, its spawns) and what it gives the cars 0x3B790C run
 *                             30 times a second of game time, not once per drawn frame; the frames between show the cars' way.
 * Group 104 PS3_PC_S4C_ROADPC (needs 103) the PC code of both; off: the game's own code, at the same rate.
 * Group 105 PS3_PC_S4C_CARRATE (needs 104) a car's ray, wheels and steering by its tier: near every frame, hidden none.
 * Group 106 PS3_PC_S4C_ZONES  the zones around Cole 0x16B674: 30 times a second, 7.5 while nothing loads, waits or fades.
 * Rows 107-109 are spare. These four keep state from one run to the next, so the check below leaves them alone.
 *
 * Check (PS3_PC_S4C_CHECK=1 or the whole table's PS3_PC_MAIN1_CHECK=1): lines "[s4c-check]". Counts (PS3_PC_MAIN3_STATS=1):
 * per function, the items it handled and the calls it still made into translated code. */
#pragma once
#include "game_memory.h"
#include "ps3emu/ppu_hooks.h"

namespace game {

enum { kS4cSkinGroup = 100, kS4cAttachGroup = 101, kS4cGridGroup = 102, kS4cTrafficGroup = 103, kS4cRoadPcGroup = 104,
       kS4cCarRateGroup = 105, kS4cZonesGroup = 106 };

bool skin_dirty(ppu_context*);                       /* 0032D444 (r3 = the entity); false: dirty, the game's re-skin runs */
void skin_dirty_check(ppu_context*, ppu_hook_body);
void attach_children(ppu_context*);                  /* 0032771C (r3 = the entity) */
void post_destroy(ppu_context*);                     /* 00325514 (r3 = the entity) */
void post_destroy_check(ppu_context*, ppu_hook_body);
void gather_objects(ppu_context*);                   /* 00278C04 (r3 grid, r4 n, r5 -> cells, r6 layer, r7 max, r8 -> out) -> count */
void gather_objects_check(ppu_context*, ppu_hook_body);

/* main_thread.cpp's install (before the game is loaded: no guest memory) */
bool s4c_install(bool check);
void s4c_check_report();
void world_traffic_install();                        /* (s4c_install calls both) */
void world_zones_install();

}   /* namespace game */
