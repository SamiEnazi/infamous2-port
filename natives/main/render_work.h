/* Mid-sized render-side functions of the game's main thread as PC code (render_work.cpp): the per-mesh-part
 * component dispatch, the per-object visibility test and part submission, the list of shadow casters a box touches,
 * the per-object light contribution and the particle batch of an effect. main_thread.cpp lists them with their
 * addresses. A bool function may leave a call to the game's own version (false: it has touched nothing). */
#pragma once
#include "game_memory.h"
#include "ps3emu/ppu_hooks.h"

namespace game {

void dispatch_entity_components(ppu_context*);    /* 00183ABC dispatch_entity_components */
void object_cull_and_submit(ppu_context*);        /* 00139460 cull_and_submit_object_lights (really: an object's visibility, then its parts) */
void shadow_casters_in_box(ppu_context*);         /* 002601FC build_shadow_caster_list */
void light_contribution(ppu_context*);            /* 001B8BEC compute_light_contribution */
void particle_batch(ppu_context*);                /* 004A1E30 render_entity_batch (really: a particle set's billboards) */

/* PS3_PC_MAIN1_CHECK for 00139460 (RUNS: it submits draws): the PC version first, deciding everything but calling
 * neither part dispatcher (it keeps the parts it would hand to 0x183ABC / 0x1833E0), then the game's own version;
 * compares r3 and, when 0x183ABC runs as PC code (it notes its calls for the check), the parts the game handed it.
 * The game's results are the ones kept.
 * For 002601FC: the PC version first, appending nothing (it keeps the entries it would append and where it would
 * stop), then the game's own version; compares the entries the game appended, in order. The game's results are kept.
 * For 004A1E30: the PC version first, writing nothing (it keeps the records it would make, the particles' state
 * changes, the count it would leave and the lowest index released), then the game's own version with 0x4F2D34's hook
 * slot noting the halves it makes; compares the halves (to 1 in the last bit), the count, +0xD0 and the states.
 * The colour bytes and bucket lists live in frame memory and are not compared. The game's results are kept. */
struct RenderWorkCheck {
    uint64_t cullCalls, cullWrong, cullPartsSeen, cullPartsWrong, cullShown;
    uint64_t castCalls, castEntries, castWrong, castShown;
    uint64_t partCalls, partRecords, partWrong, partSkipped, partShown;
};
extern RenderWorkCheck g_renderWorkCheck;
void object_cull_check(ppu_context*, ppu_hook_body);
void shadow_casters_check(ppu_context*, ppu_hook_body);
void particle_batch_check(ppu_context*, ppu_hook_body);
void render_work_check_report();                  /* stderr lines: [main1-check] object_cull / shadow_casters */

}   /* namespace game */
