/* The physics' box trees (the broadphase's), as PC code: box_tree.cpp.
 *
 * Eight trees of boxes, one per body category, kept from frame to frame. Their lasting form is blocks of eight
 * 32-byte entries (min xyz, kind, group, count or tag, max xyz, link) from a block heap; the collision queries (SPU
 * job 220 and the PPU's) walk them from each tree's root entry at physics+0x8C + 32 * tree. A build (0x29C23C,
 * broadphase.cpp) opens the paths it needs into nodes of a work area (the tree object, 0x11070 bytes from the frame
 * allocator), inserts the boxes that changed, reshapes, and closes everything back into blocks.
 * All of the library is here; the hook slots are its seven entries that 0x29C23C calls. */
#pragma once
#include "game_memory.h"
#include "ps3emu/ppu_hooks.h"

namespace game {

/* the hook slots ([main1]); r3 = the tree object */
void box_tree_init(ppu_context*);                 /* 004E6C08 (tree, seed): empty tree, random numbers seeded; r3 = tree+0x30 */
void box_tree_open_root(ppu_context*);            /* 004E6A3C (tree, root's home, block heap): the root opened; r3 = its node (0: none free) */
void box_tree_open_all(ppu_context*);             /* 004E6A2C: every closed node opened */
void box_tree_compact(ppu_context*);              /* 004E6934: nodes whose children fit in them take their children's places */
void box_tree_insert(ppu_context*);               /* 004E71AC (tree, record of 32 bytes): one box in; r3 = tree+0x30 */
void box_tree_rebalance(ppu_context*);            /* 004E6AC8: opens one random path from the root down */
void box_tree_finish(ppu_context*);               /* 004E62AC: every open node closed into its block, the root home */

/* The same, called straight from PC code (no hook slot; c is for the one call into the game there is, the block
 * heap's growth 0x4E8198, and keeps its lr). */
namespace box_tree {
void init(ppu_context* c, Addr tree, uint32_t seed);
Addr openRoot(ppu_context* c, Addr tree, Addr home, Addr heap);
void openAll(ppu_context* c, Addr tree);
void compact(ppu_context* c, Addr tree);
void insert(ppu_context* c, Addr tree, Addr record);
void insertWords(ppu_context* c, Addr tree, const uint32_t record[8]);   /* the record as host words */
void rebalance(ppu_context* c, Addr tree);
void finish(ppu_context* c, Addr tree);
}

/* PS3_PC_MAIN1_CHECK for the seven slots: this version runs first on a shadow of the game's memory (its writes kept
 * apart, nothing of the game's changed), then the game's own; then every byte this version wrote must be what the
 * game wrote there, and every byte of the tree object's used part that the game changed must be one this version
 * wrote with that value (r3 too, where it is given back). The game's results are the ones kept. A call that would
 * grow the block heap (a call into the game) is not compared (skipped). */
struct BoxTreeCheck {
    struct Per { uint32_t address; uint64_t calls, compared, wrong, skipped, bytes; };
    Per per[7];
    uint64_t shown;
};
extern BoxTreeCheck g_boxTreeCheck;
void box_tree_check(ppu_context* c, ppu_hook_body body, uint32_t address);
void box_tree_check_report();                     /* one stderr line per slot that ran: [main1-check] box_tree ... */

}   /* namespace game */
