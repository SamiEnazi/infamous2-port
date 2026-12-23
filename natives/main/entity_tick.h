/* S3, the entity + animation update of the world tick (native/sys3, 2026-12-21), as PC code: entity_tick.cpp.
 * Groups of main_thread.cpp's kGroups (S3 has 40-49): 40 PS3_PC_ENTITYTICK, 41 PS3_PC_ANIMLISTS, 42 PS3_PC_CHARFRAME. */
#pragma once
#include "game_memory.h"
#include "ps3emu/ppu_hooks.h"

namespace game {

enum { kEntityTickGroup = 40, kAnimListsGroup = 41, kCharFrameGroup = 42 };

/* group 40: the world tick's two kinds of items and what they run (0x32E030's waves, frame-atlas §3.2) */
void tick_visibility(ppu_context*);                 /* 004A9EB0 (an entity's visibility item; r3 = the entity) -> r3 */
void entity_update(ppu_context*);                   /* 00323D8C (an animated entity; r3 = the entity) -> r3 */
void visibility_state(ppu_context*);                /* 004A9CFC (r3 = the entity) */
void visibility_state_check(ppu_context*, ppu_hook_body);
void anim_poll_or_update(ppu_context*);             /* 00032F24 (r3 = the animation) -> r3 */
void anim_fades_done(ppu_context*);                 /* 0002CC34 (r3 = the animation) */
void anim_fades_done_check(ppu_context*, ppu_hook_body);
void node_update_world_indexed(ppu_context*);       /* 002BB630 (r3 = the node) */

/* group 41: the pose job's per-frame bookkeeping lists, the fades' weights record */
void visibility_node_reset(ppu_context*);           /* 000F3540 (r3 = the node) */
void visibility_node_free(ppu_context*);            /* 000F35E0 (r3 = the owner) -> its node */
bool command_list_reset_attempt(ppu_context*);      /* 00033B04 (r3 = the list); false: it grows (the game's) */
void command_list_reset_check(ppu_context*, ppu_hook_body);
void command_list_release(ppu_context*);            /* 000F38B8 (r3 = the owner) -> its list */
bool fades_update_lists(ppu_context*);              /* 000323C8 (phase_lists.cpp's fades_update, without its leaf calls) */

/* group 42: a character's frame (0x1F4298, through the phase lists' thunk 0x67F484) */
void char_frame(ppu_context*);                      /* 001F4298 (r3 = the character) -> 0x1F2088's result */
void char_frame_thunk(ppu_context*);                /* 0067F484 (r3 = the character + 0x314) */
void actor_frame(ppu_context*);                     /* 00367674 (r3 = the actor) */
void char_state_pick(ppu_context*);                 /* 001F1764 */
void health_timer(ppu_context*);                    /* 001F0790 */
void health_timer_check(ppu_context*, ppu_hook_body);
void colour_byte(ppu_context*);                     /* 001EFD44 */
void colour_byte_check(ppu_context*, ppu_hook_body);
void timer_up(ppu_context*);                        /* 001EFECC -> r3 */
void flag_set(ppu_context*);                        /* 001EFE88 -> r3 */
void guard_pop(ppu_context*);                       /* 006AFC5C (r3 = the guard record) */

/* a model's type record (vt+0x10): the game's one-line getters are read here, any other is called */
Addr object_type(ppu_context*, Addr object, uint32_t returnAddress);
/* 0x323C8's leaves (phase_lists.cpp, with group 41 on): 0x2CA48 the weights record, 0x2C234 the LOD timer; counts */
void fades_weights_record(Addr record, Addr owner);
void fades_lod_timer(ppu_context*, Addr model, uint32_t returnAddress);
uint32_t fades_game_calls();
void fades_count(uint32_t gameCallsBefore);

/* main_thread.cpp's install (a static initializer: before the game is loaded, so it reads no guest memory): check mode
 * (PS3_PC_MAIN1_CHECK) and which groups are on. true */
bool entity_tick_install(bool check, bool tickOn, bool listsOn, bool charOn);
void entity_tick_check_report();

}   /* namespace game */
