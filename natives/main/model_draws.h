/* The PPU side of the model draws, as PC code (model_draws.cpp): the loop over a view's draw lists, the per-object
 * bind + draw, the material bind, the mesh draw, and the two shader-constant writers (the material's constants table
 * and the fragment program constant patcher). main_thread.cpp lists them with their addresses.
 * The GCM setters (0x548xxx-0x54Cxxx, hooked by inf2_gfx.c) are called, never written here: same calls, same
 * arguments, same order, same return addresses. A bool function may leave a call to the game's own version
 * (false: it has touched nothing). */
#pragma once
#include "game_memory.h"

namespace game {

void draw_lists_grouped(ppu_context*);            /* 000CE464 dispatch_list_callbacks_grouped */
void draw_list(ppu_context*);                     /* 000CE35C dispatch_list_callbacks */
void bind_and_draw(ppu_context*);                 /* 002FDE18 reset_and_vcall */
void material_bind(ppu_context*);                 /* 002FDAC4 gcm_bind_material_state ([gfx] hooks it too: see model_draws.cpp) */
void render_draw_mesh(ppu_context*);              /* 00301094 */
void bone_matrix_constants(ppu_context*);         /* 00300ED8 gcm_set_bone_matrix_constant */
bool noise_texture(ppu_context*);                 /* 000DE9A4 get_noise_texture (the first call makes it: the game's) */
void texture_units_and_constants(ppu_context*);   /* 002FB8F0 dispatch_vertex_uploads (with 0x2FB7B8 upload_vertex_streams) */
void material_constants(ppu_context*);            /* 0034E97C dispatch_material_shader_table */
void fragment_constants(ppu_context*);            /* 002FEDB0 gcm_upload_bone_palette (really: fragment program constants) */
/* (native/sys1) 0x2FEDB0's work with the values in host words (count x 4, as load32 gives them); NaN hits go to `group` */
void fragmentConstantsHost(ppu_context*, Addr program, int32_t first, int32_t count, const uint32_t* values, int group, const char* fn);

/* PS3_PC_MAIN1_CHECK for 0034E97C: the PC walk first, writing and calling nothing (it keeps the command words, the
 * scratch stores and the fragment constants it would make), then the game's own function; compares the words the
 * game wrote at the context's write head (the sRGB-to-linear ones to 1e-5), the scratch words, and the fragment
 * program words the game patched. The game's results are the ones kept. A call that needs the context's callback
 * (no room) is only counted.
 * For 002FEDB0: both versions on the same input (the patched words kept and put back between), compared byte for
 * byte; a program the game still has to fetch (byte +0x14 = 0) is only counted. The PC version's results are kept. */
struct ModelDrawsCheck {
    uint64_t tables, tableWords, tableWrong, tableSkipped, tableShown;
    uint64_t patches, patchWrong, patchSkipped, patchShown;
    double worst;                                 /* the sRGB-to-linear words: largest relative difference */
};
extern ModelDrawsCheck g_modelDrawsCheck;
void material_constants_check(ppu_context*, ppu_hook_body);
void fragment_constants_check(ppu_context*, ppu_hook_body);
void model_draws_check_report();                  /* stderr lines: [main1-check] material_constants / fragment_constants */

}   /* namespace game */
