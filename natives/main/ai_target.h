/* The AI characters' choice of a point of interest, 0x36D168, as PC code (ai_target.cpp, group PS3_PC_AITARGET).
 * fnmap calls it render_batch_flush: it renders nothing (work/maps/ai-target-pc.md). */
#pragma once
#include "game_memory.h"
#include "ps3emu/ppu_hooks.h"

namespace game {

/* its switch in main_thread.cpp's kGroups. (19: native/main3's PARTICLES has 17 and native/main4's SUBMIT 18, so main5's group was renumbered 17 -> 19 at the merge, here and in kGroups.) */
enum { kAiTargetGroup = 19 };

bool ai_choose_targets(ppu_context*);                      /* 0036D168: false = the game's version runs (nothing changed) */
void ai_target_check(ppu_context*, ppu_hook_body);         /* the check: the game's version runs, the PC logic replays it */
/* the check's recorders on the seven functions it calls (PS3_PC_MAIN1_CHECK, or PS3_PC_AITARGET_CHECK=1 alone) */
void ai_target_install(bool mainCheck);

}   /* namespace game */
