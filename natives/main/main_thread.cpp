/* The game's main-thread functions that are PC code, and how they get into the game.
 *
 * The translated game has a slot at the entry of every function listed in cheats/hooks.txt ([main1]); the table
 * below fills them when the module is loaded. Off: PS3_PC_MAIN1=0 (the translated functions run).
 * One at a time: PS3_PC_MAIN1_OFF=<address>[,<address>...] keeps those translated (to find a fault).
 * PS3_PC_MAIN1_CHECK=1 runs both versions of every call on the same input, compares what they return and write,
 * PS3_PC_MAIN1_AB=<address>/<address>...: measures what each of these is worth, in one run (engine/libs/game/inf2_ab.h).
 * INTS: the memory it writes is not floats (compared byte by byte, not looked at by the NaN check).
 * MATERIAL, PATCH: model_draws.cpp's checks; VERTEXK: vertex_constants.cpp's; PHYSSTEP: physics_step.cpp's; TREE: box_tree.cpp's; POSE: pose_commands.cpp's; BITREE: small_leaves.cpp's boxes_in_tree_check.
 * LIGHTS: the light tree walk's check, light_tree_check (the entries it would append against the game's).
 * BOXES: the broadphase's check, broadphase_check (the boxes it would insert against the game's inserts).
 * PS3_PC_MAIN1_CHECK times them, too, and prints a table every 10 seconds (2 = made-up input with special values first). The game then goes on with the PC version's results. */
#include "ps3emu/pc_stats.h"
#include <stdio.h>
#include <stdlib.h>

#include "math3d.h"
#include "scene_nodes.h"
#include "game_functions.h"
#include "math_leaves.h"
#include "light_tree.h"
#include "containers.h"
#include "model_draws.h"
#include "pose_commands.h"
#include "box_tree.h"
#include "small_leaves.h"
#include "vertex_constants.h"
#include "physics_step.h"
#include "anim_clips.h"
#include "effects_splines.h"
#include "render_work.h"
#include "script_vm.h"
#include "ai_target.h"
#include "space_world.h"
#include "runtime_s0.h"
#include "effect_kicks.h"
#include "entity_tick.h"
#include "draw_dispatch.h"
#include "frame_house.h"
#include "s4b.h"
#include "physics_s6.h"
#include "characters_s4a.h"
#include "s4c.h"
#include "updaters_u1.h"
#include "transforms.h"
#include "aim_reticle.h"
#include "nan_check.h"
#include "pc_physics.h"
#include "world_rates.h"
#include "main3_stats.h"
#include "trail.h"
#include "pc_house.h"
#include "fight_rates.h"
#include "../../engine/libs/game/inf2_ab.h"

extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);      /* a translated function that ends with a jump leaves the target here */

namespace game {

PC_INLINE void finishJumps(ppu_context* c)
{
    while (__builtin_expect(g_trampoline_fn != 0, 0)) {
        void (*next)(void*) = g_trampoline_fn;
        g_trampoline_fn = 0;
        next(c);
    }
}
void call(ppu_context* c, Method m, uint32_t returnAddress)
{
    const uint64_t toc = c->gpr[2];
    c->gpr[2] = m.toc;
    c->ctr = m.code;
    c->lr = returnAddress;
    const uint64_t e = __atomic_load_n(&g_ppu_icall_tbl[(m.code >> 2) & 8191u], __ATOMIC_RELAXED);
    if (__builtin_expect((uint32_t)(e >> 32) == m.code, 1))
        ((void (*)(ppu_context*))(void*)((const char*)(const void*)function_table + (int32_t)(uint32_t)e))(c);
    else
        ps3_indirect_call(c);
    finishJumps(c);
    c->gpr[2] = toc;
}
/* the game's own version, from its hook */
static void runGame(ppu_context* c, ppu_hook_body body)
{
    body(c);
    finishJumps(c);
}

/* What a function gives back, for the check: r3, v2, f1, and memory at (argument register + offset). */
enum : uint32_t { RET_INT = 1, RET_VEC = 2, RET_FLOAT = 4, KICKS = 8, BLOCK = 16, GLOW = 32, RUNS = 64, BOXES = 128, INTS = 256, LIGHTS = 512,
                  MATERIAL = 1024, PATCH = 2048, TREE = 4096, POSE = 8192, BITREE = 16384, VERTEXK = 32768, PHYSSTEP = 65536, IF_NONZERO = 131072,
                  NAN_OWN = 262144, XYZ = 524288 };
/* IF_NONZERO: the memory outputs are written only when r3 comes back nonzero (a 0 leaves the caller's buffer as it was: the
 * NaN check must not look at it, 2026-12-21: triangle_plane's 'NaN' was the caller's stale all-ones word).
 * NAN_OWN: the NaN check leaves the memory outputs to the function's own code (nan_check.h): the rows hold integers too
 * (2026-12-22: model_move_palette's 'NaN' was a palette's serial, -1 = never filled; the check mode still compares them).
 * XYZ: v2 is a point or a move (x, y, z): the NaN check leaves its w alone (2026-12-22: move_toward_point's w at 0x46D0B8
 * is the caller's own all-ones word carried through; the game's code makes that w a NaN too (7FC00000) and the caller
 * drops it: tools/host/nan_leaves_host).
 * KICKS, BLOCK and GLOW have a check of their own: checkJobs, checkCopy, checkGlow. RUNS: the function mostly runs other
 * ones and changes the game's state through them, so it cannot run twice: the check only counts its calls */
struct Output { uint8_t reg; uint16_t offset, bytes; };          /* bytes 0 = none */
struct PcFunction {
    uint32_t address;
    void (*pc)(ppu_context*);
    const char* name;
    uint32_t returns;
    Output out[3];
    bool (*attempt)(ppu_context*);                               /* instead of pc: false = this call is the game's own */
    uint8_t group;                                               /* its switch: kGroups */
    void (*check)(ppu_context*, ppu_hook_body);                  /* a check of its own (PS3_PC_MAIN1_CHECK): runs the game's version */
};
/* The groups, each with a switch of its own (0 = its functions run translated, 1 = PC code); PS3_PC_MAIN1=0 turns off
 * all of them. A group is on by default once it is proven in the game (the check and long runs); until then it is off. */
struct Group { const char* name; bool on; };
static constexpr Group kGroups[] = {
    {"PS3_PC_MAIN1", true},                                      /* 0: groups 1-4 of 2026-12-16/17 (main1) */
    {"PS3_PC_BROADPHASE", true},                                 /* 1: the physics' broadphase trees (broadphase.cpp) */
    {"PS3_PC_MATH2", true},                                      /* 2: small math functions (math_leaves.cpp); on 2026-12-21: check crowd + flight 0 off */
    {"PS3_PC_LIGHTTREE", true},                                  /* 3: (on 2026-12-21: 172k walks checked, 0 not the same) the walk that finds the lights touching a sphere (light_tree.cpp) */
    {"PS3_PC_LOOKUPS", true},                                    /* 4: (on 2026-12-21: check 0 off) lookups that change nothing (containers.cpp) */
    {"PS3_PC_LISTS", true},                                      /* 5: (on 2026-12-21: check 0 off but the ring reader word another thread moves) lists, rings and handles that change memory (containers.cpp) */
    {"PS3_PC_MODELDRAW", true},                                  /* 6: (on 2026-12-21: check 0 off; gfx2's captures of 0x34E97C / 0x34C278 yield to it) the model draws' submission: lists, binds, constants (model_draws.cpp) */
    {"PS3_PC_POSE", true},                                       /* 7: (on 2026-12-21, main3: r4 for the attachments' method was missing; check 351k + 280k calls, 7.0M weights 0 off; the 234 "track value" lines are slots the game's pass freed and reused) the characters' pose commands for job 218 (pose_commands.cpp) */
    {"PS3_PC_BOXTREE", true},                                    /* 8: (on 2026-12-21: 595k inserts checked, 0 not the same) the broadphase's box tree library (box_tree.cpp) */
    {"PS3_PC_LEAVES2", true},                                    /* 9: (on 2026-12-21: check 0 off; boxes_in_tree moved to 16) small math, entity getters, plane / point / box tree walks (small_leaves.cpp) */
    {"PS3_PC_PHYSSTEP", true},                                   /* 10: (on 2026-12-21, main3: shape order, group hash and body index as the lift; check 731k + 526k kicks 0 off) the physics step's body gather, kicks, waits and results (physics_step.cpp) */
    {"PS3_PC_ANIMCLIPS", true},                                  /* 11: (on 2026-12-21, main3: r5 = -1 for the parent matrix; check 1.75M + 0.92M transforms 0 off) clip times, scene queries, attachments' bones and places (anim_clips.cpp) */
    {"PS3_PC_EFFECTS", true},                                    /* 12: (on 2026-12-21: check 0 off; clip_polygon moved to 15) path points and moves, area bounds, polygon clips (effects_splines.cpp) */
    {"PS3_PC_RENDERWORK", true},                                 /* 13: (on 2026-12-21, main3: casters test x, y, z; box light from the light's place; check fly 225k culls, 9k caster walks, 364k lights 0 off; particles moved to 17) object culls, shadow casters, light falloff (render_work.cpp) */
    {"PS3_PC_SCRIPTVM", true},                                   /* 14: the script VM's loop, all 171 opcodes (script_vm.cpp); on 2026-12-21: 346k calls checked, 0 off */
    {"PS3_PC_CLIPPOLY", false},                                  /* 15: clip_polygon, out of group 12 (2026-12-21: 117k of 1.17M clips not as the game made them) */
    {"PS3_PC_BOXFILTER", true},                                 /* 16: boxes_in_tree, out of group 9 (ON 2026-12-22: S4b check 0 differences in 41113 crowd calls, NaN + black clean) */
    {"PS3_PC_PARTICLES", true},                                  /* 17: particle_batch, out of group 13 (on 2026-12-22 after native/ckfix: the stop was the check passes' copied context; S2 check crowd+flight 0 not the same, whole-table check reaches the end, NaN runs clean) */
    {"PS3_PC_SUBMIT", true},                                     /* 18: (on 2026-12-21: check 0 off, NaN 0, suite = off) the view submission's deferred flush 0x2FE058 and the entity's part / child walk 0x4661EC (render_submit.cpp) */
    {"PS3_PC_AITARGET", true},                                   /* 19 (kAiTargetGroup; main3 has 17, main4 18): the AI characters' choice of a point of interest 0x36D168 through a grid (ai_target.cpp). ON 2026-12-21: check mode crowd + fight 639k choices, 0 differ; NaN crowd/fight/fly/melee v3 + v2 clean, melee no restart */
    /* 20-29: S0, the shared runtime (native/sys0, runtime_s0.h; S2 has 30-39, S3 40-49) */
    /* S0 groups 20-25 ON (2026-12-21): PS3_PC_S0_CHECK=1 on crowd + flight, 0 not the same in every compared call
       (mspace_malloc 8.5M, mspace_free 8.4M, frame pops 5.8M, memcpy 72M, memmove 7.9M, handles 2.6M; the RUNS rows counted);
       NaN check on crowd / flight / melee at v3 and v2: no hit in 20-25, black.py ok, no melee restart. */
    {"PS3_PC_HEAP", true},                                       /* 20 (kHeapGroup): mspace_malloc / mspace_free, the mutex inline, and the chain in front (runtime_heap.cpp) */
    {"PS3_PC_FRAMEALLOC", true},                                 /* 21 (kFrameAllocGroup): the frame allocators' push / pop; a pop keeps up to 8 blocks (PS3_PC_FRAMEALLOC_KEEP) */
    {"PS3_PC_ARENA", false},                                     /* 22 (kArenaGroup): the frame's arena of patched fragment programs, one host compare-and-swap. OFF 2026-12-22: with it draws read
                                                                    programs that are none (210 garbage programs a minute of flight, 0 without it, all else on; work\garbage_ab.ps1), why is not found yet */
    {"PS3_PC_JOBRING", true},                                    /* 23 (kJobRingGroup): job_push's queue word (0x54D348) inline, the job buffer's size */
    {"PS3_PC_COPIES", true},                                     /* 24 (kCopiesGroup): memcpy of any size and watched pages, memmove (runtime_leaves.cpp) */
    {"PS3_PC_RTLEAVES", true},                                   /* 25 (kLeavesGroup): handles, list nodes, the stream ring's write, array insert / find (runtime_leaves.cpp) */
    {0, false}, {0, false}, {0, false}, {0, false},              /* 26-29: spare (S0 has 20-25) */
    {"PS3_PC_FXKICKS", true},                                    /* 30 (kFxKicksGroup, S2 has 30-39): the effects' and lights' job kicks 0x2C7C8C 0x2D523C 0x483450 0x4830CC 0x12026C 0x1205D8, one flush a batch (effect_kicks.cpp). ON 2026-12-22: check (built before the call) crowd + fly 3.8M kicks, 0 words differ; NaN crowd/fly/melee v3 + v2 clean (no floats written), melee no restart, job health 0 stalls */
    {0, false}, {0, false}, {0, false}, {0, false}, {0, false},  /* 31-35: spare (S2 has 30-39) */
    {0, false}, {0, false}, {0, false}, {0, false},              /* 36-39: spare */
    /* S3 groups 40-42 ON (2026-12-22): PS3_PC_S3_CHECK=1 per group on crowd + flight, 0 not the same in every compared call
       (visibility state 20.5M, parent / type getters 20.5M, chain visible 10.7M, fades done 3.1M, command lists 2.2M,
       char frames 1.6M with SetHealth and the colour byte); NaN check crowd / flight / melee at v3 and v2: no hit in 40-42,
       black.py ok, no melee restart. */
    {"PS3_PC_ENTITYTICK", true},                                 /* 40 (native/sys3, S3 has 40-49): the world tick's items 0x4A9EB0 / 0x323D8C and what they run (0x4A9CFC, 0x32F24, 0x2CC34, 0x2BB630) as one PC function per kind (entity_tick.cpp); the engine's tick calls past their thunks */
    {"PS3_PC_ANIMLISTS", true},                                  /* 41 (native/sys3): the pose job's per-frame lists 0xF35E0 / 0xF3540 / 0xF38B8 / 0x33B04 and 0x323C8's leaves (entity_tick.cpp, phase_lists.cpp) */
    {"PS3_PC_CHARFRAME", true},                                  /* 42 (native/sys3): a character's frame 0x1F4298 (thunk 0x67F484) with 0x367674, 0x1F1764, 0x1F0790, 0x1EFD44, 0x1EFECC, 0x1EFE88, 0x6AFC5C (entity_tick.cpp) */
    {0, false}, {0, false}, {0, false}, {0, false},              /* 43-46: spare (S3 has 40-49) */
    {0, false}, {0, false}, {0, false},                          /* 47-49: spare */
    /* 50-59: S1, the draw dispatch (native/sys1, draw_dispatch.cpp) */
    /* S1 group 51 ON (2026-12-22): PS3_PC_S1_CHECK=1 crowd + fly: 9.7M parameter commands + 2.7M queue pushes compared, 0 not the same;
       NaN check crowd / flight / melee at v3 and v2 (4C/8T): no hit in 50-52, black.py ok (0 of 15 both), no melee restart.
       S1 group 52 ON (2026-12-22): check crowd + fly: 334k scissors + 3.1M pushes compared, 0 not the same; NaN check crowd /
       flight / melee v3 + v2 clean, black.py ok (a first version set r30 in 0x21ED6C's place and the first frame never ended).
       50 stays off: 45 of 6.9M compared constant slots held other words after the game's run (cause open: draw_dispatch.cpp). */
    {"PS3_PC_FPCONST", false},                                   /* 50 (kFpConstGroup): a draw's standard fragment program constants 0x2FFB1C / 0x2FFE04 computed on the PC, patched from host words; the program bind 0x2FD088 as an op. OFF: sys1's check found 45 of 6.9M constant slots of the program copy holding instruction-like words after the game's own run, cause unknown (hunt dropped 2026-12-22); its 5 double binds were the check's: the setter 0x54B010 with no room starts again through the hook */
    {"PS3_PC_AUDIOQ", true},                                     /* 51 (kAudioQGroup): the sound engine's parameter command 0x33AC54 and the queue push 0x575148: light mutex inline, the command straight into the ring */
    {"PS3_PC_SURFACE", true},                                    /* 52 (kSurfaceGroup): the viewport / scissor stack 0x21EBA4 / 0x21EDD8 / 0x21EDB8 / 0x21ED6C: stack and clip on the PC, the scissor as an op */
    {0, false}, {0, false}, {0, false},                          /* 53-55: spare (S1 has 50-59) */
    {0, false}, {0, false}, {0, false}, {0, false},              /* 56-59: spare */
    /* 60-69: S5, the frame housekeeping (native/sys5, frame_house.h) */
    {"PS3_PC_FRAMEWAIT", true},                                  /* 60 (kFrameWaitGroup): end_frame's wait for the RSX 0x13ACE8 without the lv2 usleep loop: the engine's hook (engine/libs/game/inf2_sys5.c reads the same switch) */
    {"PS3_PC_PARAMTREE", true},                                  /* 61 (kParamTreeGroup): the emitters' parameter tree walk 0x38E684 with 0x38E478 / 0x38BD30 inline (frame_house.cpp) */
    {"PS3_PC_TIMERS", true},                                     /* 62 (kTimersGroup): a timer's start 0x79D34 (its sorted insert and comparator inline) and the timer lists' walk 0x7A1AC (frame_house.cpp) */
    {"PS3_PC_S5LEAVES", true},                                   /* 63 (kS5LeavesGroup): the type sizes 0x4CE310, the script queue's flush 0x324388, an entity's release 0x35BE50 (frame_house.cpp) */
    {"PS3_PC_PARAMKEEP", true},                                  /* 64 (kParamKeepGroup, native/left1): inside 61, the walk's read words and stores kept; unchanged words: the kept stores, no node visited (frame_house.cpp) */
    {"PS3_PC_TIMERTAIL", true},                                  /* 65 (kTimerTailGroup, native/left1): inside 62, the sorted insert's place searched from the list's tail (frame_house.cpp) */
    {0, false}, {0, false}, {0, false}, {0, false},              /* 66-69: spare (S5 has 60-69) */
    /* 70-79: S6, physics + collision (native/sys6, physics_s6.h) */
    {"PS3_PC_QUERIES", true},                                    /* 70 (kS6QueriesGroup): the collision-query kick 0x298FF4 (no flush: the drain's one; PS3_PC_S6_FLUSHN=n every n-th too) and the drain 0x29A8EC (waits in kick order, no restart passes) (collision_queries.cpp) */
    {"PS3_PC_BODYKICKS", true},                                  /* 71 (kS6BodyKicksGroup): the physics body-job kick 0x4BB2D0; in 0x4B902C's kick loop a flush every PS3_PC_S6_BODY_FLUSHN (8) jobs and one after it (collision_queries.cpp) */
    {"PS3_PC_PAIRSOLVE", true},                                  /* 72 (kS6PairSolveGroup): the contact solver's driver 0x4BB070: islands, their order (keys read once), contacts, filter; the solver 0x4B9FCC is the game's (pair_solver.cpp) */
    {"PS3_PC_STREAMPOLL", true},                                 /* 73 (kS6StreamPollGroup): 0x1E2810 a stream request finished, read without the stream manager's lwmutex (collision_queries.cpp) */
    {"PS3_PC_LINKS", true},                                      /* 74 (kS6LinksGroup): 0x4A385C an entity's connection codes, 0x4A2EB4 only for a changed one (entity_links.cpp) */
    {"PS3_PC_MESHCACHE", true},                                  /* 75 (kS6MeshCacheGroup, native/left1): 0x27632C the queued obstacles' collision meshes, kept while their source is unchanged; 0xD3E7C / 0xD40C8 / 0xD3844 / 0xD312C counted (nav_mesh_cache.cpp) */
    {0, false}, {0, false}, {0, false}, {0, false},              /* 76-79: spare (S6 has 70-79) */
    /* 80-89: S4a, characters + AI + cover (native/s4a, characters_s4a.h; S4b has 90-99, S4c 100-109) */
    {"PS3_PC_GROUNDQUERY", true},                                /* 80 (kS4aGroundGroup): where a character stands, 0x28859C with 0x288B40 / 0x288EA8 / 0x288BD4: a grid of each layer's meshes, the game's test on the point's cell (ground_query.cpp) */
    {"PS3_PC_CHARRATE", true},                                   /* 81 (kS4aRateGroup, a logic change): a character's behaviour 0x314E04 on the world clock, its own time step (character_brain.cpp) */
    {"PS3_PC_MOVECHOICE", true},                                 /* 82 (kS4aMovesGroup, native/s4a2): a character's choice of its next move 0x389E28: idle updates left out, the tests' cheap part answered in place (move_choice.cpp) */
    {"PS3_PC_BLENDWEIGHTS", true},                               /* 83 (kS4aBlendGroup, native/s4a2): a blended animation's weights 0x1FD5C with its clips: one walk of the playing clips (blend_weights.cpp) */
    {"PS3_PC_PATHMEMO", true},                                   /* 84 (kS4aPathGroup, native/s4a2): the smoothed walking path 0x266E5C is not built again from the same points and speeds (path_memo.cpp) */
    {"PS3_PC_CHARMOVE", true},                                   /* 85 (kS4aMoveGroup, a logic change): the controllers 0x1DDFA4 / 0x1DFE78 on the world clock, a time step per job (locomotion.cpp) */
    {"PS3_PC_WALKCONTROL", true},                                /* 86 (kS4aWalkGroup, called by 85): walk states, walk and lean clips of a finished controller 0x1DF860 (walk_control.cpp, walk_clips.cpp) */
    {"PS3_PC_WALKPREPARE", true},                                /* 87 (kS4aPrepareGroup, called by 85 and 86): a controller's input for the walkers' job 0x1DBFA0, new settings 0x1D9F90, walk states 0x1DB1CC, obstacles' outlines kept 0x277F3C, the jobs 0x352758 with one wake-up (walk_prepare.cpp, walk_jobs.cpp) */
    {0, false}, {0, false},                                      /* 88-89: spare (S4a has 80-89) */
    /* 90-99: S4b, player + camera + input (native/s4b, s4b.h; BOXFILTER, row 16, is S4b's too) */
    {"PS3_PC_S4BSPLINE", true},                                 /* 90 (kS4bSplineGroup): the splines' parameter clamp 0x4DD0F4, segment search 0x4DD188, value 0x4DE02C, and the polar vector 0x4ECA60 (s4b.cpp) */
    {"PS3_PC_S4BANIM", true},                                   /* 91 (kS4bAnimGroup): set_anim_time_all 0x220B8: the clips' time stamps (s4b.cpp) */
    {"PS3_PC_S4BRAY", true},                                    /* 92 (kS4bRayGroup): the aim rays' BSP walk 0x67A1A4 (s4b.cpp) */
    {"PS3_PC_S4BTICK", true},                                   /* 93 (kS4bTickGroup): the per-entity script timer 0x360F90 and emitter slot 0x367554 ticks, ended at once when idle (s4b.cpp) */
    {0, false}, {0, false}, {0, false}, {0, false}, {0, false}, {0, false},   /* 94-99: spare (S4b has 90-99) */
    /* 100-109: S4c, the world managers (native/s4c, s4c.h, world_managers.cpp) */
    {"PS3_PC_S4C_SKIN", false},                                  /* 100 (kS4cSkinGroup): 0x32D444 update_skinning_dirty: OFF: the stamp is never clean in play (0 of ~140 calls a frame), nothing to skip */
    {"PS3_PC_S4C_ATTACH", true},                                 /* 101 (kS4cAttachGroup): 0x32771C character_update_attach_children, 0x325514 entity_post_destroy: the thunks, the chain, the type test inline */
    {"PS3_PC_S4C_GRID", true},                                   /* 102 (kS4cGridGroup): 0x278C04 gather_visible_objects: the cells' lists without the guest iterator */
    {"PS3_PC_S4C_TRAFFIC", true},                                /* 103 (kS4cTrafficGroup): the road traffic 0x3BA7F8 and its cars 0x3B790C at 30 Hz of game time, the way between shown (world_traffic.cpp) */
    {"PS3_PC_S4C_ROADPC", true},                                 /* 104 (kS4cRoadPcGroup, needs 103): both as PC code; off: the game's code at that rate */
    {"PS3_PC_S4C_CARRATE", true},                                /* 105 (kS4cCarRateGroup, needs 104): a car's ray, wheels and steering by its tier */
    {"PS3_PC_S4C_ZONES", true},                                  /* 106 (kS4cZonesGroup): the zones around Cole 0x16B674 at 30 Hz, 7.5 while all is settled (world_zones.cpp) */
    {0, false}, {0, false}, {0, false},                          /* 107-109: spare (S4c has 100-109) */
    /* 110-119: U1 / track C3, transforms (native/u1; updaters_u1.h, transforms.h) */
    {"PS3_PC_U1PROBES", true},                                   /* 110 (kU1ProbesGroup): the characters' contact records 0x14AB48 / 0x14A9D8 / 0x14A6A0 / 0x14A918 / 0x1481FC, 0x35C614 */
    {"PS3_PC_U1BODIES", true},                                   /* 111 (kU1BodiesGroup): a moving node's body: its tick 0x4A63A0, a character's step 0x368804, aiming it at a place / an orientation */
    {"PS3_PC_U1MATH", true},                                     /* 112 (kU1MathGroup): ray / sphere, arc splines, a force's spin, axis-angle, vectors between spaces, 0x4ABDFC */
    {"PS3_PC_U1JOBARGS", true},                                  /* 113 (kU1JobArgsGroup): the cloth / array / id job arguments 0x3686C, 0x33FF0, 0x35648 */
    {"PS3_PC_U1SCRIPT", true},                                   /* 114 (kU1ScriptGroup): a script object's state 0x1081B8 / 0x109010, its stream, the timers' action 0x3748C */
    {"PS3_PC_TRANSFORMS", true},                                 /* 115 (kTransformsGroup): world matrices only for nodes that moved, 0x4AB698 over host arrays; the pass over the tick lists (engine/libs/game/inf2_transforms.h) */
    {0, false}, {0, false}, {0, false}, {0, false},              /* 116-119: spare */
};
enum { kGroupCount = (int)(sizeof kGroups / sizeof kGroups[0]) };
static constexpr bool groupNamed(const char* a, const char* b) { return a && *a == *b && (*a == 0 || groupNamed(a + 1, b + 1)); }
static_assert(kGroupCount > kFxKicksGroup && groupNamed(kGroups[kFxKicksGroup].name, "PS3_PC_FXKICKS"), "PS3_PC_FXKICKS is row 30 of kGroups (rows 20-29: S0's; S3's 40-42 come after)");
static_assert(groupNamed(kGroups[kHeapGroup].name, "PS3_PC_HEAP") && groupNamed(kGroups[kLeavesGroup].name, "PS3_PC_RTLEAVES") && groupNamed(kGroups[kEntityTickGroup].name, "PS3_PC_ENTITYTICK") && groupNamed(kGroups[kCharFrameGroup].name, "PS3_PC_CHARFRAME"), "S0 rows 20-25, S3 rows 40-42 sit at their own indices");
static_assert(groupNamed(kGroups[kFpConstGroup].name, "PS3_PC_FPCONST") && groupNamed(kGroups[kAudioQGroup].name, "PS3_PC_AUDIOQ") && groupNamed(kGroups[kSurfaceGroup].name, "PS3_PC_SURFACE"), "S1 rows 50-52 sit at their own indices");
static_assert(groupNamed(kGroups[kFrameWaitGroup].name, "PS3_PC_FRAMEWAIT") && groupNamed(kGroups[kParamTreeGroup].name, "PS3_PC_PARAMTREE") && groupNamed(kGroups[kTimersGroup].name, "PS3_PC_TIMERS") && groupNamed(kGroups[kS5LeavesGroup].name, "PS3_PC_S5LEAVES") && groupNamed(kGroups[kParamKeepGroup].name, "PS3_PC_PARAMKEEP") && groupNamed(kGroups[kTimerTailGroup].name, "PS3_PC_TIMERTAIL"), "S5 rows 60-65 sit at their own indices");
static_assert(groupNamed(kGroups[kS6QueriesGroup].name, "PS3_PC_QUERIES") && groupNamed(kGroups[kS6BodyKicksGroup].name, "PS3_PC_BODYKICKS") && groupNamed(kGroups[kS6PairSolveGroup].name, "PS3_PC_PAIRSOLVE") && groupNamed(kGroups[kS6StreamPollGroup].name, "PS3_PC_STREAMPOLL") && groupNamed(kGroups[kS6LinksGroup].name, "PS3_PC_LINKS") && groupNamed(kGroups[kS6MeshCacheGroup].name, "PS3_PC_MESHCACHE"), "S6 rows 70-74 sit at their own indices (70-79 are S6's)");
static_assert(groupNamed(kGroups[kS4aGroundGroup].name, "PS3_PC_GROUNDQUERY") && groupNamed(kGroups[kS4aRateGroup].name, "PS3_PC_CHARRATE") && groupNamed(kGroups[kS4aMoveGroup].name, "PS3_PC_CHARMOVE") && groupNamed(kGroups[kS4aMovesGroup].name, "PS3_PC_MOVECHOICE") && groupNamed(kGroups[kS4aBlendGroup].name, "PS3_PC_BLENDWEIGHTS") && groupNamed(kGroups[kS4aPathGroup].name, "PS3_PC_PATHMEMO") && groupNamed(kGroups[kS4aWalkGroup].name, "PS3_PC_WALKCONTROL") && groupNamed(kGroups[kS4aPrepareGroup].name, "PS3_PC_WALKPREPARE"), "S4a rows 80-87 sit at their own indices (80-89 are S4a's)");
static_assert(groupNamed(kGroups[kS4bSplineGroup].name, "PS3_PC_S4BSPLINE") && groupNamed(kGroups[kS4bAnimGroup].name, "PS3_PC_S4BANIM") && groupNamed(kGroups[kS4bRayGroup].name, "PS3_PC_S4BRAY") && groupNamed(kGroups[kS4bTickGroup].name, "PS3_PC_S4BTICK"), "S4b rows 90-91 sit at their own indices (90-99 are S4b's; S4a has 80-89, S4c 100-109)");
static_assert(groupNamed(kGroups[kS4cTrafficGroup].name, "PS3_PC_S4C_TRAFFIC") && groupNamed(kGroups[kS4cRoadPcGroup].name, "PS3_PC_S4C_ROADPC") && groupNamed(kGroups[kS4cCarRateGroup].name, "PS3_PC_S4C_CARRATE") && groupNamed(kGroups[kS4cZonesGroup].name, "PS3_PC_S4C_ZONES"), "S4c rows 103-106 sit at their own indices");
static_assert(groupNamed(kGroups[kS4cSkinGroup].name, "PS3_PC_S4C_SKIN") && groupNamed(kGroups[kS4cAttachGroup].name, "PS3_PC_S4C_ATTACH") && groupNamed(kGroups[kS4cGridGroup].name, "PS3_PC_S4C_GRID"), "S4c rows 100-102 sit at their own indices (100-109 are S4c's)");
static_assert(kGroupCount > kTransformsGroup && groupNamed(kGroups[kU1ProbesGroup].name, "PS3_PC_U1PROBES") && groupNamed(kGroups[kU1BodiesGroup].name, "PS3_PC_U1BODIES") && groupNamed(kGroups[kU1MathGroup].name, "PS3_PC_U1MATH") && groupNamed(kGroups[kU1JobArgsGroup].name, "PS3_PC_U1JOBARGS") && groupNamed(kGroups[kU1ScriptGroup].name, "PS3_PC_U1SCRIPT") && groupNamed(kGroups[kTransformsGroup].name, "PS3_PC_TRANSFORMS"), "U1 rows 110-115 sit at their own indices (110-119 are U1's)");
static_assert(kGroupCount <= 128, "s_nanGroupHits has room for 128 groups");
static bool s_groupOff[kGroupCount];
static bool s_main1On;
bool groupOn(int group) { return s_main1On && group >= 0 && group < kGroupCount && !s_groupOff[group]; }
static bool s_s2Only;                                            /* PS3_PC_S2_CHECK=1: the check of S2's rows only (17, 30) */

static const PcFunction kFunctions[] = {
#define M(reg, offset, bytes) {reg, offset, bytes}
    {0x004ABB84, node_get_local_matrix,       "node_get_local_matrix",       0,       {M(3, 0, 64)}},
    {0x004AB55C, node_get_world_matrix,       "node_get_world_matrix",       0,       {M(3, 0, 64)}},
    {0x004AB698, node_update_world_matrix,    "node_update_world_matrix",    0,       {M(3, 0xB0, 64)}},
    {0x004AAF28, node_get_position,           "node_get_position",           RET_VEC, {}},
    {0x004AED48, node_change_space,           "node_change_space",           RET_VEC, {}},
    {0x004A7088, body_get_motion,             "body_get_motion",             0,       {M(3, 0, 64)}},
    {0x004ABA38, node_get_motion,             "node_get_motion",             0,       {M(3, 0, 64)}},
    {0x004ADD44, node_spin_of_motion,         "node_spin_of_motion",         RET_VEC, {}},
    {0x004ACB98, node_get_spin,               "node_get_spin",               RET_VEC, {}},
    {0x004AB0E8, node_get_velocity,           "node_get_velocity",           RET_VEC, {}},
    {0x004ACFE4, node_get_parent_rotation,    "node_get_parent_rotation",    0,       {M(3, 0, 64)}},
    {0x004A7B7C, body_move,                   "body_move",                   0,       {M(3, 0x40, 16), M(3, 0x60, 16)}},
    {0x004A7604, body_turn,                   "body_turn",                   0,       {M(3, 0x50, 16), M(3, 0x70, 16)}},
    {0x004A9494, body_step_free,              "body_step_free",              0,       {M(4, 0x40, 64)}},
    {0x00325804, entity_step_body,            "entity_step_body",            0,       {M(4, 0x40, 64)}},
    {0x004EA0F8, matrix_orthonormalize,       "matrix_orthonormalize",       0,       {M(3, 0, 64)}},
    {0x004E9ED4, matrix_is_rotation,          "matrix_is_rotation",          RET_INT, {}},
    {0x004EB51C, matrix_decompose,            "matrix_decompose",            0,       {M(4, 0, 16), M(5, 0, 64), M(6, 0, 16)}},
    {0x004EFB24, quat_from_rotation_vector,   "quat_from_rotation_vector",   RET_VEC, {}},
    {0x004EA6D4, matrix_from_rotation_vector, "matrix_from_rotation_vector", 0,       {M(3, 0, 64)}},
    {0x004EA460, matrix_from_axis_angle,      "matrix_from_axis_angle",      0,       {M(3, 0, 64)}},
    {0x0032D84C, model_get_motion,            "model_get_motion",            0,       {M(3, 0, 64)}},
    {0x0032BF14, model_move_palette,          "model_move_palette",          NAN_OWN, {M(3, 0x110, 16), M(3, 0x1F0, 192)}},
    {0x00662EF0, mesh_part_matrix,            "mesh_part_matrix",            0,       {M(3, 0, 64)}},
    {0x000CD6BC, 0,                           "pass_build_jobs",             KICKS,   {}, pass_build_jobs},
    {0x000D7B08, lamps_draw_glow,             "lamps_draw_glow",             GLOW,    {}},
    {0x0046B7EC, world_run_first_phases,      "world_run_first_phases",      RUNS,    {}},
    {0x0046B9E4, world_run_last_phases,       "world_run_last_phases",       RUNS,    {}},
    {0x000323C8, 0,                           "fades_update",                RUNS,    {}, fades_update},
    {0x00100F04, script_find_object,          "script_find_object",          RET_INT, {}},
    {0x004661EC, 0,                           "entity_draw_children (ahead)", RUNS,   {}, entity_draw_children_ahead},
    {0x00389E28, 0,                           "character_moves (ahead)",     RUNS,    {}, character_moves_ahead},
    {0x00030158, 0,                           "pose_commands (ahead)",       RUNS,    {}, pose_commands_ahead},
    {0x00626900, 0,                           "memory_copy",                 BLOCK,   {}, memory_copy},
    {0x0029C23C, 0,                           "physics_build_broadphase",    BOXES,   {}, physics_build_broadphase, 1},
    {0x00622830, 0,                           "fmod_float",                  RET_FLOAT, {}, fmod_float, 2},
    {0x006222A0, atan2_float,                 "atan2_float",                 RET_FLOAT, {}, 0, 2},
    {0x006227B0, floor_float,                 "floor_float",                 RET_FLOAT, {}, 0, 2},
    {0x0062400C, float_drop_fraction,         "float_drop_fraction",         RET_INT,   {M(3, 0, 4)}, 0, 2},
    {0x004F2D34, float_to_half,               "float_to_half",               RET_INT,   {}, 0, 2},
    {0x004F3B5C, sin_cos_clamped,             "sin_cos_clamped",             RET_FLOAT, {M(4, 0, 4), M(5, 0, 4)}, 0, 2},
    {0x004F3C68, quadratic_roots,             "quadratic_roots",             RET_INT | IF_NONZERO,   {M(6, 0, 8)}, 0, 2},
    {0x004F3D08, 0,                           "travel_with_accel",           RET_FLOAT, {M(9, 0, 4)}, travel_with_accel, 2},
    {0x004EFEAC, 0,                           "move_toward_point",           RET_VEC | XYZ, {}, move_toward_point, 2},
    {0x004E50DC, triangle_plane,              "triangle_plane",              RET_INT | IF_NONZERO,   {M(3, 0, 16)}, 0, 2},
    {0x004E52A0, plane_through_points,        "plane_through_points",        RET_INT | IF_NONZERO,   {M(9, 0, 16)}, 0, 2},
    {0x00547D00, 0,                           "quat_from_matrix_rows",       0,         {M(3, 0, 16)}, quat_from_matrix_rows, 2},
    {0x00548068, quat_from_euler,             "quat_from_euler",             0,         {M(3, 0, 16)}, 0, 2},
    {0x004F15C0, closest_point_on_line_xy,    "closest_point_on_line_xy",    0,         {M(10, 0, 4), M(9, 0, 16)}, 0, 2},
    {0x004F004C, closest_point_on_segment_xy, "closest_point_on_segment_xy", 0,         {M(10, 0, 4), M(9, 0, 16)}, 0, 2},
    {0x004F02C0, circle_tangent_point_xy,     "circle_tangent_point_xy",     RET_INT | IF_NONZERO,   {M(9, 0, 16)}, 0, 2},
    {0x002952B8, divide_by_axis_lengths,      "divide_by_axis_lengths",      RET_VEC,   {}, 0, 2},
    {0x004E0A60, 0,                           "hex_corners",                 0,         {M(4, 0, 192)}, hex_corners, 2},
    {0x004E0F64, hex_bounds,                  "hex_bounds",                  RET_INT,   {M(3, 0, 32)}, 0, 2},
    {0x004E13E8, hex_cell_of_point,           "hex_cell_of_point",           RET_INT | INTS, {M(3, 0, 6)}, 0, 2},
    {0x00678898, compare_by_camera_distance,  "compare_by_camera_distance",  RET_INT,   {}, 0, 2},
    {0x006A4078, light_tree_query,            "light_tree_query",            LIGHTS,    {}, 0, 3},
    {0x004F0F60, box_through_matrix,          "box_through_matrix",          0,         {M(3, 0, 32)}, 0, 3},
    {0x004ECBF8, sphere_touches_box,          "sphere_touches_box",          RET_INT,   {}, 0, 3},
    {0x0065EF90, hashmap_lookup_quad,         "hashmap_lookup_quad",         RET_INT,   {}, 0, 4},
    {0x00625868, 0,                           "binary_search_callback",      RET_INT,   {}, binary_search_callback, 4},
    {0x00484AD4, get_alloc_block_info,        "get_alloc_block_info",        RET_INT | INTS, {M(4, 0, 4), M(5, 0, 4)}, 0, 4},
    {0x0030EFF0, find_child_by_type_id,       "find_child_by_type_id",       RET_INT,   {}, 0, 4},
    {0x00671A34, hashmap_find,                "hashmap_find",                RET_INT,   {}, 0, 4},
    {0x0038BED4, get_child_range,             "get_child_range",             RET_INT | INTS, {M(5, 0, 2), M(6, 0, 2)}, 0, 4},
    {0x0002C91C, get_adjacency_link,          "get_adjacency_link",          RET_INT,   {}, 0, 4},
    {0x00324310, bone_index_remap,            "bone_index_remap",            RET_INT,   {}, 0, 4},
    {0x00630538, 0,                           "memset",                      RET_INT | INTS, {}, memset_impl, 4},
    {0x000CDC40, 0,                           "insert_bucket_item",          RUNS,      {}, insert_bucket_item, 5},
    {0x0038ACAC, 0,                           "ring_buffer_alloc",           RET_INT | INTS, {M(3, 0xE4, 20)}, ring_buffer_alloc, 5},
    {0x0065F0A8, list_remove_node,            "list_remove_node",            RUNS,      {}, 0, 5},
    {0x0033B85C, handle_binary_search_insert, "handle_binary_search_insert", RUNS,      {}, 0, 5},
    {0x0033B614, render_list_remove_range,    "render_list_remove_range",    RUNS,      {}, 0, 5},
    {0x004E73F8, 0,                           "heap_alloc_slot",             RUNS,      {}, heap_alloc_slot, 5},
    {0x004E7568, heap_remove_slot,            "heap_remove_slot",            RUNS,      {}, 0, 5},
    {0x004CF0A4, free_ptr,                    "free_ptr",                    RUNS,      {}, 0, 5},
    {0x0038B644, gcm_command_alloc,           "job_push",                    RUNS,      {}, 0, 5},
    {0x00351D88, 0,                           "spu_job2_alloc_entry",        RUNS,      {}, spu_job2_alloc_entry, 5},
    {0x000CE464, draw_lists_grouped,          "draw_lists_grouped",          RUNS,      {}, 0, 6},
    {0x000CE35C, draw_list,                   "draw_list",                   RUNS,      {}, 0, 6},
    {0x002FDE18, bind_and_draw,               "bind_and_draw",               RUNS,      {}, 0, 6},
    {0x002FDAC4, material_bind,               "material_bind",               RUNS,      {}, 0, 6},
    {0x00301094, render_draw_mesh,            "render_draw_mesh",            RUNS,      {}, 0, 6},
    {0x00300ED8, bone_matrix_constants,       "bone_matrix_constants",       RUNS,      {}, 0, 6},
    {0x000DE9A4, 0,                           "noise_texture",               RET_INT,   {}, noise_texture, 6},
    {0x002FB8F0, texture_units_and_constants, "texture_units_and_constants", RUNS,      {}, 0, 6},
    {0x0034E97C, material_constants,          "material_constants",          MATERIAL,  {}, 0, 6},
    {0x002FEDB0, fragment_constants,          "fragment_constants",          PATCH,     {}, 0, 6},
    {0x0034C278, vertex_constants,            "vertex_constants",            VERTEXK,   {}, 0, 6},
    {0x00032C04, render_submit_geometry_batch, "render_submit_geometry_batch", RUNS,    {}, 0, 7},
    {0x00030158, build_anim_pose_commands,    "build_anim_pose_commands",    POSE,      {}, 0, 7},
    {0x0002D288, 0,                           "build_anim_blend_set",        RUNS,      {}, build_anim_blend_set, 7},
    {0x0002D8E4, 0,                           "clip_weighted_poses",         RUNS,      {}, build_light_contribution_list, 7},
    {0x0002DC84, 0,                           "clip_phase_matched_poses",    RUNS,      {}, build_light_contribution_list_multi, 7},
    {0x0002C9B8, 0,                           "sample_fade_curve",           RET_FLOAT, {}, sample_fade_curve, 7},
    {0x004E6C08, box_tree_init,               "box_tree_init",               TREE,      {}, 0, 8},
    {0x004E6A3C, box_tree_open_root,          "box_tree_open_root",          TREE,      {}, 0, 8},
    {0x004E6A2C, box_tree_open_all,           "box_tree_open_all",           TREE,      {}, 0, 8},
    {0x004E6934, box_tree_compact,            "box_tree_compact",            TREE,      {}, 0, 8},
    {0x004E71AC, box_tree_insert,             "box_tree_insert",             TREE,      {}, 0, 8},
    {0x004E6AC8, box_tree_rebalance,          "box_tree_rebalance",          TREE,      {}, 0, 8},
    {0x004E62AC, box_tree_finish,             "box_tree_finish",             TREE,      {}, 0, 8},
    {0x005D6138, log10_fast,                  "log10_fast",                  RET_FLOAT, {}, 0, 9},
    {0x00033014, matrix_inverse_from_columns, "matrix_inverse_from_columns", RET_INT,   {M(3, 0, 64)}, 0, 9},
    {0x0057F8EC, curve_table_sample,          "curve_table_sample",          RET_FLOAT, {}, 0, 9},
    {0x004F34C4, remap_clamped,               "remap_clamped",               RET_FLOAT, {}, 0, 9},
    {0x004E9AC0, matrix_longest_axis,         "matrix_longest_axis",         RET_FLOAT, {}, 0, 9},
    {0x004EE174, closest_point_on_segment,    "closest_point_on_segment",    0,         {M(10, 0, 4), M(9, 0, 16)}, 0, 9},
    {0x004EE674, closest_point_on_line,       "closest_point_on_line",       0,         {M(10, 0, 4), M(9, 0, 16)}, 0, 9},
    {0x0062423C, 0,                           "float_exp_scaled",            RET_INT | RET_FLOAT, {M(3, 0, 4)}, float_exp_scaled, 9},
    {0x006AB288, matrix_multiply,             "matrix_multiply",             RET_INT,   {M(3, 0, 64)}, 0, 9},
    {0x00461BC0, analog_to_step,              "analog_to_step",              RET_INT,   {}, 0, 9},
    {0x0012D0F4, time_range_index,            "time_range_index",            RET_INT,   {}, 0, 9},
    {0x004E9C38, matrices_close,              "matrices_close",              RET_INT,   {}, 0, 9},
    {0x00465404, entity_light_attenuation,    "hud_widget_alpha",            RET_FLOAT, {}, 0, 9},
    {0x00139350, entity_visibility_update,    "entity_visibility_update",    INTS,      {M(3, 0x59, 1)}, 0, 9},
    {0x002EC588, copy_light_transforms,       "copy_light_transforms",       RUNS,      {}, 0, 9},
    {0x002C11AC, actor_get_world_matrix,      "actor_get_world_matrix",      RET_INT,   {M(3, 0, 64)}, 0, 9},
    {0x0001F5C4, get_entity_transform,        "get_entity_transform",        RET_VEC,   {}, 0, 9},
    {0x0036576C, anim_get_bone_matrix,        "anim_get_bone_matrix",        RET_INT,   {M(3, 0, 64)}, 0, 9},
    {0x002BF708, effect_build_matrix,         "effect_build_matrix",         RET_INT,   {M(3, 0, 64)}, 0, 9},
    {0x0013810C, check_light_affects_object,  "check_light_affects_object",  RET_INT,   {}, 0, 9},
    {0x0021FD14, gcm_get_viewport,            "gcm_get_viewport",            RET_INT | INTS, {M(3, 0, 16)}, 0, 9},
    {0x00482D74, 0,                           "box_in_plane_tree",           RET_INT,   {}, box_in_plane_tree, 9},
    {0x006ECE10, point_tree_leaf,             "point_tree_leaf",             RET_INT,   {}, 0, 9},
    {0x004D8F60, point_tree_leaf_of,          "point_tree_leaf_of",          RET_INT,   {}, 0, 9},
    {0x0029A1E0, boxes_in_tree,               "boxes_in_tree",               BITREE,    {}, 0, 16},
    {0x004B902C, 0,                           "physics_step",                PHYSSTEP,  {}, physics_step, 10},
    {0x0002E644, update_anim_clip_weights,    "update_anim_clip_weights",    0,         {}, 0, 11, anim_clip_weights_check},
    {0x0010EF44, anim_query_by_type,          "anim_query_by_type",          RET_INT | INTS, {M(9, 0, 64)}, 0, 11},
    {0x0010F2D8, anim_query_by_type_one,      "anim_query_by_type_one",      RET_INT,   {}, 0, 11},
    {0x00294BB8, refresh_and_copy_bones,      "refresh_and_copy_bones",      0,         {}, 0, 11, refresh_bones_check},
    {0x0032557C, entity_transform_update,     "entity_transform_update",     0,         {}, 0, 11, entity_transform_check},
    {0x0035C8D4, update_attached_objects,     "update_attached_objects",     RUNS,      {}, 0, 11},
    {0x004DC700, spline_closest_point,        "spline_closest_point",        0,         {M(8, 0, 16), M(9, 0, 16), M(10, 0, 4)}, 0, 12},
    {0x002559BC, path_move_along,             "path_move_along",             RET_INT,   {M(3, 0, 16)}, 0, 12},
    {0x00289990, area_update_bounds,          "area_update_bounds",          0,         {M(3, 0x110, 0x50)}, 0, 12},
    {0x00076448, 0,                           "clip_polygon",                0,         {}, clip_polygon, 15, clip_polygon_check},
    {0x004A1E30, particle_batch,              "particle_batch",              0,         {}, 0, 17, particle_batch_check},
    {0x00183ABC, dispatch_entity_components,  "dispatch_entity_components",  RUNS,      {}, 0, 13},
    {0x002601FC, shadow_casters_in_box,       "shadow_casters_in_box",       0,         {}, 0, 13, shadow_casters_check},
    {0x00139460, object_cull_and_submit,      "object_cull_and_submit",      0,         {}, 0, 13, object_cull_check},
    {0x001B8BEC, light_contribution,          "light_contribution",          0,         {M(9, 0, 16), M(10, 0, 16)}, 0, 13},
    {0x00104718, 0,                           "script_vm_dispatch",          RUNS,      {}, script_vm_dispatch, 14},
    {0x002FE058, deferred_flush,              "deferred_flush",              0,         {}, 0, 18, deferred_flush_check},
    {0x004661EC, entity_draw_children,        "entity_draw_children",        0,         {}, 0, 18, entity_draw_children_check},
    {0x0036D168, 0,                           "ai_choose_targets",           0,         {}, ai_choose_targets, kAiTargetGroup, ai_target_check},
    /* S0 (runtime_s0.h) */
    {0x00632160, 0,                           "mspace_malloc",               0,         {}, heap_malloc, kHeapGroup, heap_malloc_check},
    {0x0063132C, 0,                           "mspace_free",                 0,         {}, heap_free, kHeapGroup, heap_free_check},
    {0x006346BC, gheap_malloc,                "gheap_malloc",                RUNS,      {}, 0, kHeapGroup},
    {0x00634690, gheap_free,                  "gheap_free",                  RUNS,      {}, 0, kHeapGroup},
    {0x004CF080, free_slow,                   "free_slow",                   RUNS,      {}, 0, kHeapGroup},
    {0x004CF35C, alloc_desc,                  "alloc_desc",                  RUNS,      {}, 0, kHeapGroup},
    {0x004CF4A0, alloc_min4,                  "alloc_min4",                  RUNS,      {}, 0, kHeapGroup},
    {0x004CEDF0, alloc_dispatch,              "thunk_alloc",                 RUNS,      {}, 0, kHeapGroup},
    {0x004CEDEC, free_dispatch,               "thunk_alloc_free",            RUNS,      {}, 0, kHeapGroup},
    {0x004CEB5C, free_dispatch,               "allocator_dispatch_free",     RUNS,      {}, 0, kHeapGroup},
    {0x004CF5A4, frame_push,                  "allocator_push_block",        RUNS,      {}, 0, kFrameAllocGroup},
    {0x004CF884, frame_pop,                   "allocator_pop_block",         0,         {}, 0, kFrameAllocGroup, frame_pop_check},
    {0x00473C10, arena_alloc_atomic,          "arena_alloc_atomic",          RUNS,      {}, 0, kArenaGroup},
    {0x00473CEC, arena_alloc_128,             "arena_alloc_128",             RUNS,      {}, 0, kArenaGroup},
    {0x002FA488, acquire_buffer,              "acquire_buffer",              RUNS,      {}, 0, kArenaGroup},
    {0x0054D598, job_array_size_kb,           "job_array_get_size_kb",       RET_INT,   {}, 0, kJobRingGroup},   /* (small_leaves.cpp) */
    {0x00626900, 0,                           "memcpy",                      0,         {}, memory_copy_any, kCopiesGroup, memcpy_check},
    {0x00626EC4, 0,                           "memmove",                     0,         {}, memory_move, kCopiesGroup, memmove_check},
    {0x004E84D4, heap_ptr_to_index_fast,      "heap_ptr_to_index_fast",      RET_INT,   {}, 0, kLeavesGroup},
    {0x00100E48, nth_linked_node,             "nth_linked_node",             RET_INT,   {}, 0, kLeavesGroup},
    {0x0021E904, resolve_pointer_handle,      "resolve_pointer_handle",      0,         {}, 0, kLeavesGroup, resolve_pointer_handle_check},
    {0x006AD358, array_insert_at,             "array_insert_at",             RUNS,      {}, 0, kLeavesGroup},
    {0x006460F8, array_find_dword,            "array_find_dword",            RET_INT,   {}, 0, kLeavesGroup},
    {0x005D5948, 0,                           "ringbuf_write",               RUNS,      {}, ringbuf_write, kLeavesGroup},
    {0x002C7C8C, fx_emitter_kick,             "fx_emitter_kick",             INTS,      {}, 0, kFxKicksGroup, fx_emitter_kick_check},
    {0x002D523C, fx_ribbon_kick,              "fx_ribbon_kick",              INTS,      {}, 0, kFxKicksGroup, fx_ribbon_kick_check},
    {0x00483450, light_job_records,           "light_job_records",           INTS,      {}, 0, kFxKicksGroup, light_job_records_check},
    {0x004830CC, light_job_shadow,            "light_job_shadow",            INTS,      {}, 0, kFxKicksGroup, light_job_shadow_check},
    {0x0012026C, light_job_shadow2,           "light_job_shadow2",           INTS,      {}, 0, kFxKicksGroup, light_job_shadow2_check},
    {0x001205D8, light_job_list,              "light_job_list",              INTS,      {}, 0, kFxKicksGroup, light_job_list_check},
    /* native/sys3 (S3): the world tick's items (group 40) and the pose job's lists (group 41), entity_tick.cpp */
    {0x004A9EB0, tick_visibility,             "tick_visibility",             RUNS,      {}, 0, kEntityTickGroup},
    {0x00323D8C, entity_update,               "entity_update",               RUNS,      {}, 0, kEntityTickGroup},
    {0x004A9CFC, visibility_state,            "visibility_state",            INTS,      {}, 0, kEntityTickGroup, visibility_state_check},
    {0x00032F24, anim_poll_or_update,         "anim_poll_or_update",         RUNS,      {}, 0, kEntityTickGroup},
    {0x0002CC34, anim_fades_done,             "anim_fades_done",             INTS,      {}, 0, kEntityTickGroup, anim_fades_done_check},
    {0x002BB630, node_update_world_indexed,   "node_update_world_indexed",   RUNS,      {}, 0, kEntityTickGroup},
    {0x000F3540, visibility_node_reset,       "visibility_node_reset",       RET_INT | INTS, {M(3, 0, 0x54)}, 0, kAnimListsGroup},
    {0x000F35E0, visibility_node_free,        "visibility_node_free",        RUNS,      {}, 0, kAnimListsGroup},
    {0x00033B04, 0,                           "command_list_reset",          INTS,      {}, command_list_reset_attempt, kAnimListsGroup, command_list_reset_check},
    {0x000F38B8, command_list_release,        "command_list_release",        RUNS,      {}, 0, kAnimListsGroup},
    {0x000323C8, 0,                           "fades_update (sys3 lists)",   RUNS,      {}, fades_update_lists, kAnimListsGroup},
    {0x0067F484, char_frame_thunk,            "char_frame (thunk 0x67F484)", RUNS,      {}, 0, kCharFrameGroup},
    {0x001F4298, char_frame,                  "char_frame",                  RUNS,      {}, 0, kCharFrameGroup},
    {0x00367674, actor_frame,                 "actor_frame",                 RUNS,      {}, 0, kCharFrameGroup},
    {0x001F1764, char_state_pick,             "char_state_pick",             RUNS,      {}, 0, kCharFrameGroup},
    {0x001F0790, health_timer,                "health_timer",                INTS,      {}, 0, kCharFrameGroup, health_timer_check},
    {0x001EFD44, colour_byte,                 "colour_byte",                 INTS,      {}, 0, kCharFrameGroup, colour_byte_check},
    {0x001EFECC, timer_up,                    "timer_up",                    RET_INT | INTS, {}, 0, kCharFrameGroup},
    {0x001EFE88, flag_set,                    "flag_set",                    RET_INT | INTS, {}, 0, kCharFrameGroup},
    /* S1 (native/sys1, draw_dispatch.cpp) */
    {0x002FFB1C, 0,                           "fp_standard_constants",       INTS,      {}, fp_standard_constants, kFpConstGroup, fp_standard_constants_check},
    {0x002FFE04, 0,                           "fp_standard_constants_n",     INTS,      {}, fp_standard_constants_n, kFpConstGroup, fp_standard_constants_n_check},
    {0x002FD088, 0,                           "fp_bind_program",             INTS,      {}, fp_bind_program, kFpConstGroup, fp_bind_program_check},
    {0x0033AC54, 0,                           "audio_param_command",         INTS,      {}, audio_param_command, kAudioQGroup, audio_param_command_check},
    {0x00575148, 0,                           "audio_queue_push",            INTS,      {}, audio_queue_push, kAudioQGroup, audio_queue_push_check},
    {0x0021EBA4, 0,                           "surface_apply",               INTS,      {}, surface_apply, kSurfaceGroup, surface_apply_check},
    {0x0021EDD8, 0,                           "surface_push",                INTS,      {}, surface_push, kSurfaceGroup, surface_push_check},
    {0x0021EDB8, 0,                           "surface_pop",                 RUNS,      {}, surface_pop, kSurfaceGroup},
    {0x0021ED6C, 0,                           "surface_top",                 RUNS,      {}, surface_top, kSurfaceGroup},
    {0x006AFC5C, guard_pop,                   "guard_pop",                   RUNS,      {}, 0, kCharFrameGroup},
    /* native/sys5 (S5): the parameter tree (group 61), the timers (group 62), frame_house.cpp */
    {0x0038E684, 0,                           "param_tree_apply",            0,         {}, param_tree_apply, kParamTreeGroup, param_tree_apply_check},
    {0x00079D34, 0,                           "timer_start",                 0,         {}, timer_start, kTimersGroup, timer_start_check},
    {0x0007A1AC, timer_lists_run,             "timer_lists_run",             RUNS,      {}, 0, kTimersGroup},
    {0x004CE310, 0,                           "type_size",                   RET_INT,   {}, type_size, kS5LeavesGroup},
    {0x00324388, script_queue_flush,          "script_queue_flush",          RUNS,      {}, 0, kS5LeavesGroup},
    {0x0035BE50, entity_release,              "entity_release",              RUNS,      {}, 0, kS5LeavesGroup},
    /* native/s4b (S4b): the splines (group 90) and the clips' time stamps (group 91), s4b.cpp */
    {0x004DD0F4, 0,                           "spline_clamp_param",          RET_FLOAT, {}, spline_clamp_param, kS4bSplineGroup, s4b_check_clamp},
    {0x004DD188, 0,                           "spline_find_segment",         RET_INT | RET_FLOAT, {}, spline_find_segment, kS4bSplineGroup, s4b_check_find},
    {0x004DE02C, 0,                           "spline_value",                RET_FLOAT, {}, spline_value, kS4bSplineGroup, s4b_check_value},
    {0x004ECA60, polar_vector,                "polar_vector",                RET_VEC,   {}, 0, kS4bSplineGroup, s4b_check_polar},
    {0x0067A1A4, bvh_ray_intersect,           "bvh_ray_intersect_recursive", RET_INT,   {}, 0, kS4bRayGroup, s4b_check_ray},
    {0x00360F90, 0,                           "update_script_timers",        RET_INT,   {}, script_timers_idle, kS4bTickGroup, s4b_check_timers},
    {0x00367554, 0,                           "update_emitter_slots",        RET_INT,   {}, emitter_slots_idle, kS4bTickGroup, s4b_check_emitters},
    {0x000220B8, set_anim_time_all,           "set_anim_time_all",           0,         {}, 0, kS4bAnimGroup, s4b_check_anim},
    /* native/sys6 (S6): physics + collision, groups 70-73 (physics_s6.h) */
    {0x00298FF4, query_kick,                  "query_kick",                  INTS,      {}, 0, kS6QueriesGroup, query_kick_check},
    {0x0029A8EC, query_drain,                 "query_drain",                 RUNS,      {}, 0, kS6QueriesGroup},
    {0x004BB2D0, body_job_kick,               "body_job_kick",               INTS,      {}, 0, kS6BodyKicksGroup, body_job_kick_check},
    {0x004BB070, pair_solve_step,             "pair_solve_step",             INTS,      {}, 0, kS6PairSolveGroup, pair_solve_check},
    {0x001E2810, stream_request_done,         "stream_request_done",         RET_INT | INTS, {}, 0, kS6StreamPollGroup},
    {0x004A385C, entity_links,                "entity_links",                INTS,      {}, 0, kS6LinksGroup, entity_links_check},
    /* native/left1: S6's obstacle collision meshes kept (group 75, nav_mesh_cache.cpp) */
    {0x0027632C, 0,                           "nav_mesh_rebuild",            RUNS | INTS, {}, nav_mesh_rebuild, kS6MeshCacheGroup},
    {0x000D3E7C, 0,                           "nav_tri_remove",              RUNS | INTS, {}, nav_tri_remove, kS6MeshCacheGroup},
    {0x000D40C8, 0,                           "nav_tri_add",                 RUNS | INTS, {}, nav_tri_add, kS6MeshCacheGroup},
    {0x000D3844, 0,                           "nav_tri_remap",               RUNS | INTS, {}, nav_tri_remap, kS6MeshCacheGroup},
    {0x000D312C, 0,                           "nav_tri_triangulate",         RUNS | INTS, {}, nav_tri_triangulate, kS6MeshCacheGroup},
    /* native/s4a (S4a): characters + AI + cover, groups 80-81 (characters_s4a.h) */
    {0x0028859C, 0,                           "ground_sphere_cast",          INTS,      {}, ground_sphere_cast, kS4aGroundGroup, ground_sphere_cast_check},
    {0x00288B40, ground_query_dispatch,       "ground_query_dispatch",       RUNS,      {}, 0, kS4aGroundGroup},
    {0x00288EA8, ground_query_layer,          "ground_query_layer",          RUNS,      {}, 0, kS4aGroundGroup},
    {0x00288BD4, ground_query_leaf,           "ground_query_leaf",           RUNS,      {}, 0, kS4aGroundGroup},
    {0x00314E04, 0,                           "character_behaviour",         RUNS,      {}, character_behaviour, kS4aRateGroup},
    {0x001DDFA4, 0,                           "controllers_kick",            RUNS,      {}, controllers_kick, kS4aMoveGroup},
    {0x001DFE78, 0,                           "controllers_finish",          RUNS,      {}, controllers_finish, kS4aMoveGroup},
    {0x00389E28, 0,                           "character_choose_move",       RUNS,      {}, character_choose_move, kS4aMovesGroup, character_choose_move_check},   /* (takes the place of "character_moves (ahead)", which it runs itself) */
    {0x0001FD5C, 0,                           "blend_weights",               RUNS,      {}, blend_weights, kS4aBlendGroup, blend_weights_check},
    {0x00266E5C, 0,                           "path_build",                  RUNS,      {}, path_build, kS4aPathGroup, path_build_check},
    /* native/s4c (S4c): world managers, groups 100-102 (s4c.h) */
    {0x0032D444, 0,                           "skin_dirty",                  INTS,      {}, skin_dirty, kS4cSkinGroup, skin_dirty_check},
    {0x0032771C, attach_children,             "attach_children",             RUNS,      {}, 0, kS4cAttachGroup},
    {0x00325514, post_destroy,                "post_destroy",                INTS,      {}, 0, kS4cAttachGroup, post_destroy_check},
    {0x00278C04, gather_objects,              "gather_objects",              RET_INT | INTS, {}, 0, kS4cGridGroup, gather_objects_check},
    /* native/u1 (U1, track C3): groups 110-115 (updaters_u1.h, transforms.h) */
    {0x0014A6A0, 0, "contact_record_set",         INTS,                      {}, contact_record_set, kU1ProbesGroup, contact_record_set_check},
    {0x0014A9D8, 0, "contact_update",             INTS,                      {}, contact_update, kU1ProbesGroup, contact_update_check},
    {0x0014A918, 0, "contact_records",            INTS,                      {}, contact_records, kU1ProbesGroup, contact_records_check},
    {0x001481FC, 0, "hits_merge",                 INTS,                      {}, hits_merge, kU1ProbesGroup, hits_merge_check},
    {0x0035C614, 0, "attached_item",              RET_INT | INTS,            {}, attached_item, kU1ProbesGroup, attached_item_check},
    {0x0014AB48, 0, "contact_probe",              RUNS,                      {}, contact_probe, kU1ProbesGroup},
    {0x004A64AC, 0, "body_at_rest",               RET_INT | INTS,            {}, body_at_rest, kU1BodiesGroup, body_at_rest_check},
    {0x004A6B28, 0, "body_take_velocity",         INTS,                      {}, body_take_velocity, kU1BodiesGroup, body_take_velocity_check},
    {0x004A6568, 0, "body_take_spin",             INTS,                      {}, body_take_spin, kU1BodiesGroup, body_take_spin_check},
    {0x004A6C64, 0, "body_aim_place",             INTS,                      {}, body_aim_place, kU1BodiesGroup, body_aim_place_check},
    {0x004A8590, 0, "body_set_world",             INTS,                      {}, body_set_world, kU1BodiesGroup, body_set_world_check},
    {0x004A6E7C, 0, "body_set_rotation",          INTS,                      {}, body_set_rotation, kU1BodiesGroup, body_set_rotation_check},
    {0x004A6FE8, 0, "body_set_matrix",            INTS,                      {}, body_set_matrix, kU1BodiesGroup, body_set_matrix_check},
    {0x004A73F0, 0, "body_aim_rotation",          INTS,                      {}, body_aim_rotation, kU1BodiesGroup, body_aim_rotation_check},
    {0x004A757C, 0, "body_aim_matrix",            INTS,                      {}, body_aim_matrix, kU1BodiesGroup, body_aim_matrix_check},
    {0x004A63A0, 0, "body_tick",                  RUNS,                      {}, body_tick, kU1BodiesGroup},
    {0x00368804, 0, "character_step",             RUNS,                      {}, character_step, kU1BodiesGroup},
    {0x001DA560, 0, "pose_submit",                RUNS,                      {}, pose_submit, kU1BodiesGroup},
    {0x004EDA14, 0, "ray_sphere",                 RET_INT | INTS,            {}, ray_sphere, kU1MathGroup, ray_sphere_check},
    {0x004DD3C0, 0, "arc_segment",                RET_INT | RET_FLOAT | INTS,{}, arc_segment, kU1MathGroup, arc_segment_check},
    {0x004DD94C, 0, "arc_point",                  RET_INT | INTS,            {}, arc_point, kU1MathGroup, arc_point_check},
    {0x00295760, 0, "force_response",             RET_VEC | INTS,            {}, force_response, kU1MathGroup, force_response_check},
    {0x00295A5C, 0, "force_at_point",             RET_VEC | INTS,            {}, force_at_point, kU1MathGroup, force_at_point_check},
    {0x004ABCC0, 0, "vector_between",             RET_VEC | INTS,            {}, vector_between, kU1MathGroup, vector_between_check},
    {0x004EA234, 0, "matrix_axis_angle",          INTS,                      {}, matrix_axis_angle, kU1MathGroup, matrix_axis_angle_check},
    {0x004EA860, 0, "matrix_from_euler",          INTS,                      {}, matrix_from_euler, kU1MathGroup, matrix_from_euler_check},
    {0x004EAB00, 0, "matrix_delta",               INTS,                      {}, matrix_delta, kU1MathGroup, matrix_delta_check},
    {0x004ABDFC, 0, "node_move_to",               RUNS,                      {}, node_move_to, kU1MathGroup},
    {0x0003686C, 0, "pose_job_args",              RET_INT | INTS,            {}, pose_job_args, kU1JobArgsGroup, pose_job_args_check},
    {0x00033FF0, 0, "array_job_args",             RET_INT | INTS,            {}, array_job_args, kU1JobArgsGroup, array_job_args_check},
    {0x00035648, 0, "id_job_args",                RET_INT | INTS,            {}, id_job_args, kU1JobArgsGroup, id_job_args_check},
    {0x001081B8, 0, "script_state",               INTS,                      {}, script_state, kU1ScriptGroup, script_state_check},
    {0x00101C60, 0, "stream_window",              INTS,                      {}, stream_window, kU1ScriptGroup, stream_window_check},
    {0x00101D48, 0, "stream_reserve",             INTS,                      {}, stream_reserve, kU1ScriptGroup, stream_reserve_check},
    {0x00100D7C, 0, "stream_deltas",              INTS,                      {}, stream_deltas, kU1ScriptGroup, stream_deltas_check},
    {0x00109010, 0, "script_state_from_bool",     RUNS,                      {}, script_state_from_bool, kU1ScriptGroup},
    {0x0003748C, 0, "timer_action",               RUNS,                      {}, timer_action, kU1ScriptGroup},
    {0x004AB698, transform_update, "transform_update",          0,                         {M(3, 0xB0, 64)}, 0, kTransformsGroup},
#undef M
};
enum { kCount = (int)(sizeof kFunctions / sizeof kFunctions[0]) };

/* ---- the check ------------------------------------------------------------------------------------------- */
struct Tally {
    uint64_t calls, off, beyond, nans, ticksGame, ticksPc;
    double worst;
    int shown;
};
static Tally s_tally[kCount];
static uint64_t s_ringWaits;                                     /* ring_buffer_alloc calls that waited for room: run once, not compared */
static uint64_t s_nextReport;
static __thread int s_inside;      /* 1 / 2 = inside the check of a call, its translated / its PC pass: calls made there follow */

static uint32_t s_random = 2463534242u;
static uint32_t rnd() { s_random ^= s_random << 13; s_random ^= s_random >> 17; s_random ^= s_random << 5; return s_random; }

/* the memory a call writes: the table's, and what hangs on a pointer */
struct Region { Addr at; uint32_t bytes; };
struct Results { uint32_t bytes; uint64_t r3; uint8_t v2[16]; double f1; uint8_t mem[65536]; };
static Results s_before, s_game, s_pc;                          /* one check at a time (s_busy) */
static int s_busy;

static int regions(const PcFunction& f, const ppu_context* at, Region* r)
{
    int n = 0;
    for (const Output& o : f.out)
        if (const Addr base = o.bytes ? (Addr)at->gpr[o.reg] : 0) r[n++] = Region{base + o.offset, o.bytes};
    if (f.address == 0x00630538 && at->gpr[5] && at->gpr[5] <= 4096) r[n++] = Region{(Addr)at->gpr[3], (uint32_t)at->gpr[5]};   /* memset: the whole block */
    if (f.address == 0x0032BF14) {                               /* both palettes and the skin's pointer to the one in use */
        const Addr model = (Addr)at->gpr[3], skeleton = load32(load32(model + 0x14) + 0x110);
        const uint32_t bytes = skeleton ? (load32(skeleton) & 0x1FFu) * 48u : 0u;
        r[n++] = Region{(load32(model + 0x128) + 4) & ~15u, 16};
        if (bytes) { r[n++] = Region{load32(model + 0x238), bytes}; r[n++] = Region{load32(model + 0x298), bytes}; }
    }
    return n;
}
static void keep(const Region* r, int n, const ppu_context* after, Results* k)
{
    k->bytes = 0;
    for (int i = 0; i < n; i++)
        if (k->bytes + r[i].bytes <= sizeof k->mem) { memcpy(k->mem + k->bytes, vm_base + r[i].at, r[i].bytes); k->bytes += r[i].bytes; }
    k->r3 = after->gpr[3];
    memcpy(k->v2, &after->vr[2], 16);
    k->f1 = after->fpr[1];
}
static void putBack(const Region* r, int n, const Results& k)
{
    uint32_t p = 0;
    for (int i = 0; i < n; i++)
        if (p + r[i].bytes <= sizeof k.mem) { memcpy(vm_base + r[i].at, k.mem + p, r[i].bytes); p += r[i].bytes; }
}
static float hostFloat(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); v = __builtin_bswap32(v); float x; memcpy(&x, &v, 4); return x; }

/* one vector: the largest difference against the vector's own size (at least 0.01) */
static void compareVec(const uint8_t* a, const uint8_t* b, double* worst, int* nan, int lanes = 4)
{
    double size = 0.01, diff = 0;
    for (int i = 0; i < lanes; i++) {
        const float x = hostFloat(a + 4 * i), y = hostFloat(b + 4 * i);
        const bool nx = __builtin_isnan(x) || __builtin_isinf(x), ny = __builtin_isnan(y) || __builtin_isinf(y);
        if (nx || ny) { if (nx != ny) *nan = 1; continue; }
        const double ax = __builtin_fabs((double)x), d = __builtin_fabs((double)x - (double)y);
        if (ax > size) size = ax;
        if (d > diff) diff = d;
    }
    if (diff / size > *worst) *worst = diff / size;
}

/* How far does the translated function itself move when its input changes in the last bit? Speeds come out of the
 * small difference of large numbers (places far from the origin, two palettes 1/60 s apart), so both versions round
 * a different way there. A difference well above this one would be a mistake ("beyond"). */
static void wobble(Addr a, uint32_t bytes)
{
    for (uint32_t p = 0; p < bytes; p += 4) {
        const uint32_t v = load32(a + p), e = (v >> 23) & 0xFFu;
        if (e && e != 0xFFu) store32(a + p, v + (rnd() % 3u) - 1u);
    }
}
static int inputs(const PcFunction& f, const ppu_context* at, Region* r)
{
    int n = 0;
    const bool fourth = f.address == 0x004ABA38 || f.address == 0x0032D84C || f.address == 0x004ABB84 || f.address == 0x004AB55C || f.address == 0x004ACFE4;
    const Addr nodes[2] = {(Addr)at->gpr[fourth ? 4 : 3], f.address == 0x004AED48 ? (Addr)at->gpr[4] : 0};
    for (Addr node : nodes) {
        int32_t bone = f.address == 0x0032D84C || f.address == 0x004ABA38 ? (int32_t)at->gpr[5] : -1;
        for (int up = 0; node && up < 3; up++, bone = Node{node}.parentJoint(), node = load32(node + 0x1C)) {
            r[n++] = Region{node + 0x70, 128};
            if (const Addr body = load32(node + 0xF4)) r[n++] = Region{body + 0x10, 32};
            if (const Addr joint = Node{node}.parentJointMatrix()) r[n++] = Region{joint, 64};
            if (bone >= 0 && method(node, kGetMotion).code == kSkinnedMotionCode)
                for (Addr palette = node + 0x1F0; palette <= node + 0x250; palette += 0x60) {
                    r[n++] = Region{palette, 64};
                    r[n++] = Region{load32(palette + 0x48) + (uint32_t)bone * 48u, 48};
                }
        }
    }
    return n;
}
static double sensitivity(const PcFunction& f, const ppu_context& entry, ppu_context* at, ppu_hook_body body, const Region* where, int n, const Results& before, const Results& game)
{
    static Results kept, moved;
    Region in[48];
    double most = 0;
    const bool node = f.address == 0x004AED48 || (f.address >= 0x004AA000 && f.address < 0x004AE000) || f.address == 0x0032D84C;
    if (!node) return 0;                                         /* the others have no such differences */
    for (int go = 0; go < 12; go++) {
        ppu_context& c = *at;                                    /* the real context, not a copy: game_memory.h, "check passes" */
        c = entry;
        putBack(where, n, before);
        const int m = inputs(f, &entry, in);
        keep(in, m, &entry, &kept);
        for (int k = 0; k < m; k++) wobble(in[k].at, in[k].bytes);
        if (f.address == 0x004AED48) {                           /* the place it takes is in v2 */
            const Addr spare = ((Addr)entry.gpr[1] - 0x4000u) & ~15u;
            storeVec(spare, argVec(&entry, 2));
            wobble(spare, 12);
            returnVec(&c, loadVec(spare));
        }
        s_inside = 1;
        body(&c);
        s_inside = 0;
        keep(where, n, &c, &moved);
        putBack(in, m, kept);
        int nan = 0;
        for (uint32_t w = 0; w + 16 <= game.bytes; w += 16) compareVec(game.mem + w, moved.mem + w, &most, &nan);
        if (f.returns & RET_VEC) compareVec(game.v2, moved.v2, &most, &nan);
    }
    return most;
}

static void report()
{
    fprintf(stderr, "[main1-check] %-28s %10s %8s %8s %8s %10s %9s %9s\n", "function", "calls", "off", "beyond", "nan", "worst", "game ns", "pc ns");
    for (int i = 0; i < kCount; i++) {
        const Tally& t = s_tally[i];
        if (!t.calls) continue;
        const double n = (double)t.calls * 3.5;                 /* about: ticks of a 3.5 GHz clock */
        fprintf(stderr, "[main1-check] %-28s %10llu %8llu %8llu %8llu %10.2e %9.1f %9.1f\n", kFunctions[i].name, (unsigned long long)t.calls,
                (unsigned long long)t.off, (unsigned long long)t.beyond, (unsigned long long)t.nans, t.worst, (double)t.ticksGame / n, (double)t.ticksPc / n);
    }
    if (g_boxCheck.calls)
        fprintf(stderr, "[main1-check] broadphase: %llu builds, %llu boxes inserted by the game, %llu not the same, %llu missing or extra, worst %.2e\n",
                (unsigned long long)g_boxCheck.calls, (unsigned long long)g_boxCheck.seen, (unsigned long long)g_boxCheck.wrong, (unsigned long long)g_boxCheck.missing, g_boxCheck.worst);
    if (g_lightTreeCheck.calls) light_tree_check_report();
    model_draws_check_report();
    vertex_constants_check_report();
    physics_step_check_report();
    anim_clips_check_report();
    clip_polygon_check_report();
    render_work_check_report();
    render_submit_check_report();
    script_vm_report();
    fx_kicks_check_report();
    draw_dispatch_check_report();
    pose_commands_check_report();
    box_tree_check_report();
    boxes_in_tree_check_report();
    runtime_heap_report();
    runtime_leaves_report();
    entity_tick_check_report();
    frame_house_check_report();
    s4b_check_report();
    s6_check_report();
    s4c_check_report();
    u1_check_report();
    transforms_report();
    if (s_ringWaits) fprintf(stderr, "[main1-check] ring_buffer_alloc: %llu calls waited for room (run once, not compared)\n", (unsigned long long)s_ringWaits);
    fprintf(stderr, "[main1-check] pass_build_jobs left to the game, by reason:");
    for (uint32_t n : g_passLeft) fprintf(stderr, " %u", n);
    fprintf(stderr, "\n");
    fflush(stderr);
}

static void run(const PcFunction& f, ppu_context* c, ppu_hook_body body);
/* Runs the translated and the PC version on the same input and compares; c ends up as the PC version leaves it */
static void runBoth(int i, ppu_context* c, ppu_hook_body body, Tally& t, bool print)
{
    const PcFunction& f = kFunctions[i];
    const ppu_context entry = *c;
    const uint32_t serial = load32(kTransformSerial);
    Region where[8];
    const int n = regions(f, &entry, where);
    Results &before = s_before, &game = s_game, &pc = s_pc;
    keep(where, n, c, &before);
    const bool pcFirst = t.calls & 1;                            /* the second one finds the data in the cache: take turns */
    uint64_t t0, t1;
    for (int pass = 0; pass < 2; pass++) {
        const bool runPc = pcFirst ? pass == 0 : pass == 1;
        if (pass) { *c = entry; putBack(where, n, before); store32(kTransformSerial, serial); }
        s_inside = runPc ? 2 : 1;
        t0 = __rdtsc();
        if (runPc) run(f, c, body); else runGame(c, body);
        t1 = __rdtsc();
        s_inside = 0;
        keep(where, n, c, runPc ? &pc : &game);
        if (runPc) t.ticksPc += t1 - t0; else t.ticksGame += t1 - t0;
    }
    double worst = 0;
    int nan = 0;
    if (f.returns & INTS) { if (memcmp(game.mem, pc.mem, game.bytes)) worst = 1; }
    else for (uint32_t w = 0; w + 4 <= game.bytes; w += 16) compareVec(game.mem + w, pc.mem + w, &worst, &nan, game.bytes - w >= 16 ? 4 : (int)(game.bytes - w) / 4);
    if (f.returns & RET_VEC) compareVec(game.v2, pc.v2, &worst, &nan);
    const uint32_t serialAfter = load32(kTransformSerial);
    double own = 0;
    if (worst > 1e-4) { const ppu_context last = *c; own = sensitivity(f, entry, c, body, where, n, before, game); *c = last; }
    const bool off = worst > 1e-4;
    store32(kTransformSerial, serialAfter);
    if (pcFirst || off) {                                        /* go on with the PC version's results */
        putBack(where, n, pc);
        c->gpr[3] = pc.r3; memcpy(&c->vr[2], pc.v2, 16); c->fpr[1] = pc.f1;
    }
    if ((f.returns & RET_INT) && (uint32_t)game.r3 != (uint32_t)pc.r3) worst = 1;
    if ((f.returns & RET_FLOAT)) {
        const double d = __builtin_fabs(game.f1 - pc.f1), x = __builtin_fabs(game.f1);
        if (d / (x > 0.01 ? x : 0.01) > worst) worst = d / (x > 0.01 ? x : 0.01);
    }
    t.calls++;
    if (nan) t.nans++;
    const bool beyond = worst > 1e-4 && worst > 6 * own;
    if (worst > 1e-4) t.off++;
    if (beyond) t.beyond++;
    if (worst > t.worst) t.worst = worst;
    if (!print || !(nan || beyond) || t.shown >= 6) return;
    t.shown++;
    fprintf(stderr, "[main1-check] %s(%08X, %08X, %08X) from %08X: off by %.2e (its own last-bit noise %.2e)%s\n", f.name, (uint32_t)entry.gpr[3], (uint32_t)entry.gpr[4],
            (uint32_t)entry.gpr[5], (uint32_t)entry.lr, worst, own, nan ? ", NaN on one side" : "");
    for (uint32_t w = 0; w + 16 <= game.bytes; w += 16) {
        double d = 0;
        int x = 0;
        compareVec(game.mem + w, pc.mem + w, &d, &x);
        if (d > 1e-4 || x || game.bytes <= 64)
            fprintf(stderr, "    +%04X game %12.5g %12.5g %12.5g %12.5g   pc %12.5g %12.5g %12.5g %12.5g\n", w, hostFloat(game.mem + w), hostFloat(game.mem + w + 4),
                    hostFloat(game.mem + w + 8), hostFloat(game.mem + w + 12), hostFloat(pc.mem + w), hostFloat(pc.mem + w + 4), hostFloat(pc.mem + w + 8), hostFloat(pc.mem + w + 12));
    }
    if (f.returns & RET_VEC)
        fprintf(stderr, "    game v2 %12.5g %12.5g %12.5g %12.5g   pc %12.5g %12.5g %12.5g %12.5g\n", hostFloat(game.v2), hostFloat(game.v2 + 4),
                hostFloat(game.v2 + 8), hostFloat(game.v2 + 12), hostFloat(pc.v2), hostFloat(pc.v2 + 4), hostFloat(pc.v2 + 8), hostFloat(pc.v2 + 12));
}

/* ---- made-up input (PS3_PC_MAIN1_CHECK=2): a node with a parent, a pivot and a body, filled at random and with
 * the values that break math: 0, -0, denormals, NaN, infinity, huge and tiny numbers; output = input where a
 * function takes both. Runs for all functions at the first call of one, below the caller's stack. */
static float between(float lo, float hi) { return lo + (hi - lo) * (float)(rnd() & 0xFFFFFFu) / 16777215.0f; }
static Vec randomVec(float size) { return _mm_setr_ps(between(-size, size), between(-size, size), between(-size, size), between(-1, 1)); }
static void breakVec(Addr a)                                     /* one number of the vector becomes a special one */
{
    static const uint32_t special[] = {0, 0x80000000u, 1, 0x00400000u, 0x807FFFFFu, 0x7FC00000u, 0x7F800000u, 0xFF800000u, 0x7F000000u, 0x00800000u, 0x1E3CE508u};
    store32(a + 4 * (rnd() & 3), special[rnd() % (sizeof special / 4)]);
    if (!(rnd() & 3)) storeVec(a, zero());
}
static void selfTest(int i, ppu_context* real, ppu_hook_body body)
{
    const PcFunction& f = kFunctions[i];
    if (f.group || f.check || (f.returns & (KICKS | BLOCK | GLOW | RUNS | BOXES | LIGHTS | MATERIAL | PATCH | TREE | POSE | BITREE | VERTEXK | PHYSSTEP)) || f.address == 0x0032BF14 || f.address == 0x0032D84C || f.address == 0x00662EF0 || f.address == 0x00325804 || f.address == 0x004AED48) return;   /* these need a whole model */
    const ppu_context saved = *real, *from = &saved;
    ppu_context& c = *real;                                      /* the real context, put back at the end: game_memory.h, "check passes" */
    const Addr base = ((Addr)from->gpr[1] - 0x3000u) & ~0xFFu;
    const Addr node = base, pivot = base + 0x200, parent = base + 0x300, joints = base + 0x500, body1 = base + 0x700, out = base + 0x800,
               table = base + 0x900, codes = base + 0xA00, in = base + 0xB00;
    for (int special = 0; special < 2; special++) {
        Tally t = Tally();
        for (int n = 0; n < 20000; n++) {
            for (Addr a = base; a < base + 0xC00; a += 16) storeVec(a, zero());
            store32(codes, 0x004ABB84); store32(codes + 4, (uint32_t)from->gpr[2]);
            store32(codes + 8, 0x004ABA38); store32(codes + 12, (uint32_t)from->gpr[2]);
            store32(table + 0x54, codes); store32(table + 0x64, codes + 8);
            for (int which = 0; which < 2; which++) {
                const Addr a = which ? parent : node;
                const Vec q = normalize4(randomVec(1));
                store32(a, table);
                store32(a + 0x14, pivot);
                storeVec(a + 0x70, _mm_setr_ps(between(0.2f, 3), between(0.2f, 3), between(0.2f, 3), 0));
                storeVec(a + 0x80, q);
                storeVec(a + 0x90, randomVec(2000));
            }
            storeVec(pivot + 0x70, randomVec(50)); storeVec(pivot + 0x80, randomVec(50));
            for (int j = 0; j < 4; j++) {
                Mat4 m = rotationScale(normalize4(randomVec(1)), _mm_set1_ps(between(0.5f, 2)));
                if (rnd() & 1) m = orthonormalize(m);
                m.pos = w1(randomVec(20000));
                storeMat4(joints + 64u * (uint32_t)j, m);
            }
            storeMat4(in, loadMat4(joints + 64));
            if (rnd() & 1) storeVec(in + 16, add(loadVec(in + 16), mul(loadVec(in), splat(between(-1, 1)))));   /* a skewed one */
            store32(parent + 0xF8, joints);
            if (rnd() & 3) { store32(node + 0x1C, parent); vm_base[node + 0x64] = (rnd() & 3) != 0; }
            store32(node + 0x60, (rnd() % 4u) - 1u);
            store32(node + 0xF4, rnd() & 1 ? body1 : 0);
            store32(body1 + 4, node);
            for (Addr a = body1 + 0x10; a <= body1 + 0x20; a += 16) storeVec(a, randomVec(30));
            c = *from;
            c.gpr[1] = base - 0x100;
            Vec v = rnd() & 7 ? randomVec(rnd() & 1 ? 3 : 0.001f) : zero();
            if (f.address == 0x004EA460) v = normalize3(v);
            returnVec(&c, v);                                    /* v2 is the argument, too */
            c.fpr[1] = between(-7, 7);
            if (special) {
                static const uint16_t at[] = {0x70, 0x80, 0x90, 0x270, 0x280, 0x500, 0x510, 0x520, 0x530, 0x540, 0x550, 0x560, 0x570, 0x710, 0x720, 0xB00, 0xB10, 0xB20, 0xB30};
                for (uint32_t k = rnd() % 3u; k < 3; k++) breakVec(base + at[rnd() % (sizeof at / 2)]);
                const Addr tmp = base + 0xB80;
                storeVec(tmp, v);
                if (rnd() & 1) breakVec(tmp);
                returnVec(&c, loadVec(tmp));
            }
            c.gpr[3] = out; c.gpr[4] = node; c.gpr[5] = 0; c.gpr[6] = 0;
            switch (f.address) {
            case 0x004AB698: case 0x004AAF28: case 0x004ACB98: case 0x004AB0E8: c.gpr[3] = node; break;
            case 0x004A7088: c.gpr[4] = body1; break;
            case 0x004ADD44: c.gpr[3] = node; c.gpr[4] = in; break;
            case 0x004A7B7C: case 0x004A7604: c.gpr[3] = body1; break;
            case 0x004A9494: c.gpr[4] = body1; break;
            case 0x004EA0F8: c.gpr[3] = rnd() & 1 ? in : out; c.gpr[4] = in; break;
            case 0x004E9ED4: c.gpr[3] = rnd() & 1 ? in : joints; break;
            case 0x004EB51C: c.gpr[3] = in; c.gpr[4] = rnd() & 1 ? out : 0; c.gpr[5] = rnd() & 3 ? out + 0x10 : 0; c.gpr[6] = rnd() & 1 ? out + 0x50 : 0; break;
            default: break;
            }
            runBoth(i, &c, body, t, true);
        }
        fprintf(stderr, "[main1-test] %-28s %-15s %6llu cases, off %llu, beyond its last-bit noise %llu, NaN on one side %llu, worst %.2e\n", f.name, special ? "special values" : "random", (unsigned long long)t.calls,
                (unsigned long long)t.off, (unsigned long long)t.beyond, (unsigned long long)t.nans, t.worst);
    }
    *real = saved;
}

static void run(const PcFunction& f, ppu_context* c, ppu_hook_body body)
{
    if (__builtin_expect(g_main3Stats, 0) && f.address == 0x0046B7EC && mainThread(c)) main3_stats_frame();
    if (f.attempt) { if (!f.attempt(c)) runGame(c, body); } else f.pc(c);
}

/* ---- functions that start jobs --------------------------------------------------------------------------------
 * The PC version runs first and starts nothing (g_holdKicks); what it wrote is kept and taken back, then the
 * game's version runs on the same input and its jobs go. Every word has to be the same, but for what "same" names. */
struct JobRegions { Region r[600]; int n; uint32_t bytes; };
static JobRegions s_jr;
static uint8_t s_jobBefore[1 << 19], s_jobPc[1 << 19];
static uint64_t s_jobWords;

static void region(Addr at, uint32_t bytes)
{
    if (s_jr.n < 600 && s_jr.bytes + bytes <= sizeof s_jobBefore) { s_jr.r[s_jr.n++] = Region{at, bytes}; s_jr.bytes += bytes; }
}
static void copyRegions(uint8_t* to)
{
    for (int i = 0; i < s_jr.n; i++) { memcpy(to, vm_base + s_jr.r[i].at, s_jr.r[i].bytes); to += s_jr.r[i].bytes; }
}
/* what pass_build_jobs can write: its parts, the queue, the next 64 KB of the ring, the counters, the registry */
static Addr s_jobRing, s_jobCountAt; static uint32_t s_jobRingAt, s_jobRingSize;
static void passRegions(const ppu_context* c)
{
    const Addr pass = (Addr)c->gpr[3], queue = load32(load32(pass) + 0x8830), list = 0x00A8F120 + (uint32_t)c->gpr[5] * 0xBD0u;
    s_jr.n = 0; s_jr.bytes = 0;
    region(pass + 0x400, 16);
    region(load32(pass + 0x400), load32(pass + 0x40C) < 400 ? load32(pass + 0x40C) * 64 : 400 * 64);
    region(pass + 0x210, 0xA0);
    region(0x00A93E80, 16);
    region(load32(0x00A93E80) + 4 * load32(0x00A93E84), 4 * 256);
    for (uint32_t i = 0, n = load32(list + 0x7E4); i < n && i < 248; i++) {
        const Addr material = load32(load32(list) + 4 * i);
        region(material + 0x10, 8);
        const uint32_t size = load32(pass + 0x14);
        for (Addr e = size ? load32(load32(pass + 0x18) + material % size * 4) : 0; e; e = load32(e + 0x10))
            if (load32(e + 4) == material && !load32(e + 8)) { region(load32(e + 12) + 0x10, 8); break; }
    }
    if (!queue) return;
    const Addr entries = queue + 0xA4 + load32(queue + 0x100) * 28;
    s_jobCountAt = entries + 8;                                  /* (the PC pass keeps its count in g_heldCount) */
    region(entries, 12);
    region(queue + 0xE4, 0x34);                                 /* (from +0x118 on the running jobs write) */
    region(load32(entries) + 8 * load32(entries + 8), 8 * 256);
    region(load32(queue + 0x108) + 8 * load32(queue + 0x10C), 64);
    s_jobRing = load32(queue + 0xE4); s_jobRingSize = load32(queue + 0xE8);
    s_jobRingAt = ((load32(queue + 0xEC) + 127) & ~127u) - load32(queue + 0xF4);
    s_jobRingAt %= s_jobRingSize;
    const uint32_t upTo = s_jobRingSize - s_jobRingAt, want = 256 * 256;
    region(s_jobRing + s_jobRingAt, want < upTo ? want : upTo);
    if (want > upTo) region(s_jobRing, want - upTo < s_jobRingAt ? want - upTo : s_jobRingAt);
}
static void checkJobs(int i, ppu_context* c, ppu_hook_body body)
{
    const PcFunction& f = kFunctions[i];
    Tally& t = s_tally[i];
    const ppu_context entry = *c;
    pass_take_queue(load32((Addr)c->gpr[3]));
    g_onlyMakeRoom = true;
    const bool room = f.attempt(c);
    g_onlyMakeRoom = false;
    *c = entry;
    passRegions(c);
    copyRegions(s_jobBefore);
    g_holdKicks = true;
    s_inside = 2;
    uint64_t t0 = __rdtsc();
    const bool taken = room && f.attempt(c);
    uint64_t t1 = __rdtsc();
    s_inside = 0;
    g_holdKicks = false;
    t.calls++;
    if (taken) {
        t.ticksPc += t1 - t0;
        copyRegions(s_jobPc);
        uint8_t* q = s_jobPc;                                    /* the count the PC pass kept to itself (g_heldCount) */
        for (int k = 0; k < s_jr.n; q += s_jr.r[k].bytes, k++)
            if (s_jobCountAt >= s_jr.r[k].at && s_jobCountAt + 4 <= s_jr.r[k].at + s_jr.r[k].bytes) {
                const uint32_t v = __builtin_bswap32(g_heldCount);
                memcpy(q + (s_jobCountAt - s_jr.r[k].at), &v, 4);
                break;
            }
    } else {
        t.nans++;                                                /* (the table's "nan" column: calls left to the game) */
    }
    if (room) {                                                  /* what the PC pass wrote, taken back (also when it left the call midway) */
        const uint8_t* p = s_jobBefore;
        for (int k = 0; k < s_jr.n; k++) { memcpy(vm_base + s_jr.r[k].at, p, s_jr.r[k].bytes); p += s_jr.r[k].bytes; }
    }
    *c = entry;
    s_inside = 1;
    t0 = __rdtsc();
    runGame(c, body);
    t1 = __rdtsc();
    s_inside = 0;
    if (!taken) return;
    t.ticksGame += t1 - t0;
    const uint8_t* p = s_jobPc;
    uint32_t wrong = 0;
    for (int k = 0; k < s_jr.n; k++) {
        const Region& r = s_jr.r[k];
        for (uint32_t w = 0; w < r.bytes; w += 4, p += 4) {
            uint32_t pc;
            memcpy(&pc, p, 4);
            pc = __builtin_bswap32(pc);
            const uint32_t game = load32(r.at + w);
            s_jobWords++;
            if (pc == game) continue;
            if (r.at + w >= s_jobRing && r.at + w < s_jobRing + s_jobRingSize) {
                const uint32_t in = w & 255;                     /* not used by the job, or a pixel program written anew by each version */
                if ((in >= 0x54 && in < 0x60) || in == 0xB4) continue;
            }
            /* a part's result (+0x10..+0x2F): the game's pass has started the jobs, the first ones are done already */
            if (k == 1 && (w & 63) >= 0x10 && (w & 63) < 0x30) continue;
            wrong++;
            if (t.shown < 24) { t.shown++; fprintf(stderr, "[main1-check] %s(%08X): region %d (%08X) +%X: game %08X, pc %08X\n", f.name, (uint32_t)entry.gpr[3], k, r.at, w, game, pc); }
        }
    }
    if (wrong) { t.off++; t.beyond++; }
}

/* the lamps' glow: the PC version only lists what it would draw, then the game draws; its pictures are noted on the way */
static GlowList s_glowPc, s_glowGame;
static void noteGlowPicture(ppu_context* c, ppu_hook_body body)
{
    if (g_glowList == &s_glowGame && s_glowGame.count < GlowList::kRoom) {
        Glow& g = s_glowGame.glow[s_glowGame.count++];
        g.size = (float)c->fpr[1]; g.screen = argVec(c, 2); g.color = argVec(c, 3);
    }
    runGame(c, body);
}
static bool near4(Vec a, Vec b, int lanes)
{
    const Vec off = absolute(sub(a, b)), room = add(splat(0.0005f), mul(absolute(a), splat(0.001f)));
    return (_mm_movemask_ps(_mm_cmple_ps(off, room)) & lanes) == lanes;
}
static void noteBoxInsert(ppu_context* c, ppu_hook_body body)
{
    broadphase_insert_seen(c);
    if (!s_groupOff[8]) box_tree_check(c, body, 0x004E71AC); else runGame(c, body);
}
static ppu_hook_fn s_kickBefore;                                 /* 0x4BB2D0's hook before the check's (inf2_physics.c) */
static void noteKick(ppu_context* c, ppu_hook_body body)
{
    physics_step_kick_seen(c);
    if (s_kickBefore) s_kickBefore(c, body); else runGame(c, body);
}
static void checkGlow(int i, ppu_context* c, ppu_hook_body body)
{
    const PcFunction& f = kFunctions[i];
    Tally& t = s_tally[i];
    const ppu_context entry = *c;
    t.calls++;
    s_glowPc.count = s_glowGame.count = 0;
    g_glowList = &s_glowPc;
    uint64_t t0 = __rdtsc();
    f.pc(c);
    uint64_t t1 = __rdtsc();
    t.ticksPc += t1 - t0;
    *c = entry;
    g_glowList = &s_glowGame;
    t0 = __rdtsc();
    runGame(c, body);
    t1 = __rdtsc();
    g_glowList = 0;
    t.ticksGame += t1 - t0;
    bool same = s_glowPc.count == s_glowGame.count;
    for (int k = 0; same && k < s_glowPc.count; k++) {
        const Glow &p = s_glowPc.glow[k], &g = s_glowGame.glow[k];
        same = near4(g.screen, p.screen, 15) && near4(g.color, p.color, 7) && near4(splat(g.size), splat(p.size), 1);
    }
    t.nans += (uint64_t)s_glowGame.count;                        /* (the table's "nan" column: pictures compared) */
    if (!same) {
        t.off++; t.beyond++;
        if (t.shown < 8) {
            t.shown++;
            const Glow &p = s_glowPc.glow[0], &g = s_glowGame.glow[0];
            fprintf(stderr, "[main1-check] %s: %d pictures, game %d; the first: size %g, game %g; place %g %g, game %g %g; color %g, game %g\n", f.name, s_glowPc.count, s_glowGame.count,
                    p.size, g.size, first(p.screen), first(lane<1>(p.screen)), first(g.screen), first(lane<1>(g.screen)), first(p.color), first(g.color));
        }
    }
}

/* a copy: the block and 16 bytes on both sides of it, byte by byte */
static void checkCopy(int i, ppu_context* c, ppu_hook_body body)
{
    const PcFunction& f = kFunctions[i];
    Tally& t = s_tally[i];
    static uint8_t before[4096 + 32], pc[4096 + 32];
    const Addr to = (Addr)c->gpr[3];
    const uint32_t n = (uint32_t)c->gpr[5] + 32;
    const ppu_context entry = *c;
    t.calls++;
    if (c->gpr[5] > 4096 || to < 0x10010) { t.nans++; run(f, c, body); return; }
    memcpy(before, vm_base + to - 16, n);
    static uint8_t source[4096];
    memcpy(source, vm_base + entry.gpr[4], n - 32);
    uint64_t t0 = __rdtsc();
    const bool taken = f.attempt(c);
    uint64_t t1 = __rdtsc();
    if (!taken) { t.nans++; runGame(c, body); return; }
    t.ticksPc += t1 - t0;
    const uint64_t r3 = c->gpr[3];
    memcpy(pc, vm_base + to - 16, n);
    memcpy(vm_base + to, before + 16, n - 32);
    *c = entry;
    t0 = __rdtsc();
    runGame(c, body);
    t1 = __rdtsc();
    t.ticksGame += t1 - t0;
    if (r3 != c->gpr[3] || memcmp(pc + 16, vm_base + to, n - 32) || memcmp(pc, before, 16) || memcmp(pc + n - 16, before + n - 16, 16)) {
        /* another thread may write there, too; the PC version is right if it gave what it read */
        const bool right = !memcmp(pc + 16, source, n - 32);
        t.off++; if (!right) t.beyond++;
        uint32_t at = 0;
        while (at < n && pc[at] == vm_base[to - 16 + at]) at++;
        if (t.shown < 12) { t.shown++; fprintf(stderr, "[main1-check] %s(%08X, %08X, %u): not the same bytes from %d on; the PC version %s\n", f.name, to, (uint32_t)entry.gpr[4], n - 32, (int)at - 16, right ? "copied what was there" : "did NOT copy what was there"); }
    }
}

static int s_mode;                                               /* PS3_PC_MAIN1_CHECK */
static __thread ppu_hook_body* s_fetch;                          /* set: a hook only says which translated function it stands for */
static void selfTestAll(ppu_context* c)
{
    for (int i = 0; i < kCount; i++) {
        ppu_hook_body body = 0;
        const ppu_context at = *c;
        s_fetch = &body;
        call(c, Method{kFunctions[i].address, (uint32_t)at.gpr[2]}, (uint32_t)at.lr);
        s_fetch = 0;
        *c = at;
        if (body) selfTest(i, c, body);
    }
}
static void checked(int i, ppu_context* c, ppu_hook_body body)
{
    const PcFunction& f = kFunctions[i];
    if (s_fetch) { *s_fetch = body; return; }
    if (s_inside) { if (s_inside == 2) run(f, c, body); else runGame(c, body); return; }
    if (f.returns & RUNS) { s_tally[i].calls++; run(f, c, body); return; }
    if (f.address == 0x0038ACAC && !ring_buffer_fits(c)) { s_ringWaits++; run(f, c, body); return; }   /* (its wait for the reader cannot run twice) */
    if ((f.address == 0x0032BF14 && (c->gpr[4] & 2)) || __atomic_exchange_n(&s_busy, 1, __ATOMIC_ACQUIRE)) { run(f, c, body); return; }   /* (attached models: their palettes are not kept) */
    static bool tested;
    if (s_mode == 2 && !tested) { tested = true; selfTestAll(c); }
    if (f.check) { s_tally[i].calls++; f.check(c, body); }
    else if (f.returns & MATERIAL) { s_tally[i].calls++; s_inside = 1; material_constants_check(c, body); s_inside = 0; }
    else if (f.returns & VERTEXK) { s_tally[i].calls++; s_inside = 1; vertex_constants_check(c, body); s_inside = 0; }
    else if (f.returns & PHYSSTEP) { s_tally[i].calls++; physics_step_check(c, body); }
    else if (f.returns & PATCH) { s_tally[i].calls++; fragment_constants_check(c, body); }
    else if (f.returns & TREE) { s_tally[i].calls++; box_tree_check(c, body, f.address); }
    else if (f.returns & POSE) { s_tally[i].calls++; pose_commands_check(c, body); }
    else if (f.returns & BITREE) { s_tally[i].calls++; boxes_in_tree_check(c, body); }
    else if (f.returns & LIGHTS) { s_tally[i].calls++; light_tree_check(c, body); } else if (f.returns & BOXES) { s_tally[i].calls++; broadphase_check(c, body); } else if (f.returns & GLOW) checkGlow(i, c, body); else if (f.returns & KICKS) checkJobs(i, c, body); else if (f.returns & BLOCK) checkCopy(i, c, body); else runBoth(i, c, body, s_tally[i], true);
    const uint64_t now = __rdtsc();
    if (now > s_nextReport) {
        if (s_nextReport) report();
        s_nextReport = now + 35000000000ull;
    }
    __atomic_store_n(&s_busy, 0, __ATOMIC_RELEASE);
}

/* ---- the hooks: one small function per entry of the table --------------------------------------------------- */
template <int I> static void hookPc(ppu_context* c, ppu_hook_body body) { run(kFunctions[I], c, body); }
template <int I> static void hookCheck(ppu_context* c, ppu_hook_body body) { checked(I, c, body); }

/* PS3_PC_MAIN1_AB: which functions run is drawn anew for every block of time; a line per block goes to the log */
static int8_t s_abBit[kCount];
static uint32_t s_abMask = 0xFFFFFFFFu;
static void abFrame()
{
    static uint64_t last, sum, block;
    static uint32_t frames;
    const uint64_t now = __rdtsc(), b = now >> INF2_AB_SHIFT;
    if (b == block) { sum += now - last; frames++; }            /* (the frame in which a block ends counts for none) */
    else {
        if (frames) fprintf(stderr, "[main1-ab] %llu %08X %u %.0f\n", (unsigned long long)block, s_abMask, frames, (double)sum / frames);
        block = b; sum = 0; frames = 0;
        s_abMask = inf2_ab_mask(now);
    }
    last = now;
}
template <int I> static void hookAb(ppu_context* c, ppu_hook_body body)
{
    if (kFunctions[I].address == 0x0046B7EC && mainThread(c)) abFrame();
    if (s_abBit[I] >= 0 && !(s_abMask >> s_abBit[I] & 1u)) runGame(c, body); else run(kFunctions[I], c, body);
}
static int abBit(uint32_t address, const char* list)
{
    int bit = 0;
    for (const char* p = list; p && *p;) {
        if (strtoul(p, 0, 16) == address) return bit < 28 ? bit : -1;
        while (*p && *p != ',' && *p != '/') p++;
        if (*p) p++;
        bit++;
    }
    return -1;
}

/* PS3_PC_MAIN2_NANCHECK=1: every call's float results (v2, f1, the memory the table names) are looked at for NaN and
 * infinity here, and each group's own code looks at the floats it writes (nan_check.h: nanFloats, nanVec ...). A hit
 * goes to the log once per (function, field), with its group; counts per function and per group every ~10 seconds */
struct NanTally { uint64_t calls, hits; };
static NanTally s_nan[kCount];
static int s_nanCheck;
bool g_nanCheck;
static uint64_t s_nanBoxes, s_nanBoxHits;
static uint64_t s_nanGroupHits[128];                             /* (by group: kGroupCount <= 128) */
static __thread uint64_t t_nanHits;                              /* this thread's hits (for PS3_PC_MAIN2_NANCHECK=2) */
static bool notFinite(const uint8_t* bigEndian) { const float x = hostFloat(bigEndian); return !__builtin_isfinite(x); }
/* true the first time (fn, field) is met (fn and field: string literals, compared by address) */
static bool nanFirst(const char* fn, const char* field)
{
    struct Seen { const char* fn; const char* field; };
    static Seen seen[2048];
    static int lock, full;
    while (__atomic_exchange_n(&lock, 1, __ATOMIC_ACQUIRE)) _mm_pause();
    uint32_t h = (uint32_t)((((uintptr_t)fn * 31u) ^ (uintptr_t)field) * 2654435761u) >> 21;
    bool first = false;
    for (int k = 0; k < 2048; k++, h = (h + 1) & 2047) {
        if (!seen[h].fn) { seen[h].fn = fn; seen[h].field = field; first = true; break; }
        if (seen[h].fn == fn && seen[h].field == field) break;
        if (k == 2047 && !full++) first = true;                  /* (the table is full: say so once) */
    }
    __atomic_store_n(&lock, 0, __ATOMIC_RELEASE);
    return first;
}
static const char* groupName(int g) { return g >= 0 && g < kGroupCount && kGroups[g].name ? kGroups[g].name : "?"; }
void nanHitAt(int group, const char* fn, const char* field, Addr at, uint32_t bits)
{
    __atomic_fetch_add(&s_nanGroupHits[group & 127], 1, __ATOMIC_RELAXED);
    t_nanHits++;
    if (!nanFirst(fn, field)) return;
    float x; memcpy(&x, &bits, 4);
    fprintf(stderr, "[main2-nan] group %d %s, %s: %s = %g (%08X)%s", group, groupName(group), fn, field, x, bits, at ? "" : "\n");
    if (at) fprintf(stderr, " at %08X\n", at);
}
static void nanHit(int i, const ppu_context* c, const uint64_t* in, const char* field, int at, const uint8_t* value)
{
    NanTally& t = s_nan[i];
    t.hits++;
    t_nanHits++;
    __atomic_fetch_add(&s_nanGroupHits[kFunctions[i].group & 127], 1, __ATOMIC_RELAXED);
    if (!nanFirst(kFunctions[i].name, field)) return;
    uint32_t bits;
    memcpy(&bits, value, 4);
    fprintf(stderr, "[main2-nan] group %d %s, %s(%08X, %08X, %08X) from %08X: %s +%d = %g (%08X)\n", kFunctions[i].group, groupName(kFunctions[i].group),
            kFunctions[i].name, (uint32_t)in[0], (uint32_t)in[1], (uint32_t)in[2], (uint32_t)c->lr, field, at, hostFloat(value), __builtin_bswap32(bits));
}
/* PS3_PC_MAIN2_NANCHECK=2 (2026-12-22): also who called. A table row's call with a hit (its own code's or the table's) is
 * kept by (row, caller); the first of each prints the registers it came with and 64 bytes at r6 (fragment_constants'
 * values); the counts come with the report */
static bool s_nanWhere;
struct NanWhere { uint32_t lr; int32_t row; uint64_t count; };
static NanWhere s_where[1024];
static int s_whereLock;
static void nanWhere(int i, const ppu_context& in)
{
    const uint32_t lr = (uint32_t)in.lr;
    while (__atomic_exchange_n(&s_whereLock, 1, __ATOMIC_ACQUIRE)) _mm_pause();
    bool first = false;
    for (uint32_t k = 0, h = ((lr >> 2) * 2654435761u ^ (uint32_t)i) & 1023; k < 1024; k++, h = (h + 1) & 1023) {
        NanWhere& w = s_where[h];
        if (!w.count) { w.lr = lr; w.row = i; w.count = 1; first = true; break; }
        if (w.lr == lr && w.row == i) { w.count++; break; }
    }
    __atomic_store_n(&s_whereLock, 0, __ATOMIC_RELEASE);
    if (!first) return;
    auto f32 = [](double d) { const float x = (float)d; uint32_t b; memcpy(&b, &x, 4); return b; };
    auto vec = [](const ppu_vr& v, char* o) { uint32_t w[4]; memcpy(w, &v, 16); snprintf(o, 40, "%08X %08X %08X %08X", __builtin_bswap32(w[0]), __builtin_bswap32(w[1]), __builtin_bswap32(w[2]), __builtin_bswap32(w[3])); };
    char v2[40], v3[40], v4[40];
    vec(in.vr[2], v2); vec(in.vr[3], v3); vec(in.vr[4], v4);
    fprintf(stderr, "[main2-nan-where] %s from %08X: r3-r10 %08X %08X %08X %08X %08X %08X %08X %08X; f1-f3 %08X %08X %08X; v2 %s v3 %s v4 %s; r27-r31 %08X %08X %08X %08X %08X\n",
            kFunctions[i].name, lr, (uint32_t)in.gpr[3], (uint32_t)in.gpr[4], (uint32_t)in.gpr[5], (uint32_t)in.gpr[6], (uint32_t)in.gpr[7], (uint32_t)in.gpr[8],
            (uint32_t)in.gpr[9], (uint32_t)in.gpr[10], f32(in.fpr[1]), f32(in.fpr[2]), f32(in.fpr[3]), v2, v3, v4,
            (uint32_t)in.gpr[27], (uint32_t)in.gpr[28], (uint32_t)in.gpr[29], (uint32_t)in.gpr[30], (uint32_t)in.gpr[31]);
    const Addr r6 = (Addr)in.gpr[6];
    if (r6 >= 0x10000u && r6 < 0x60000000u) {
        fprintf(stderr, "[main2-nan-where]   at r6:");
        for (int k = 0; k < 16; k++) fprintf(stderr, " %08X", load32(r6 + 4 * k));
        fprintf(stderr, "\n");
    }
    const Addr object = (Addr)in.gpr[28];                        /* move_toward_point's caller 0x46CF7C: the mover, its vectors at +0x140 .. +0x17F */
    if (kFunctions[i].address == 0x004EFEAC && object >= 0x10000u && object < 0x60000000u) {
        fprintf(stderr, "[main2-nan-where]   w only; object %08X, first word %08X, +0x140:", object, load32(object));
        for (int k = 0; k < 16; k++) fprintf(stderr, " %08X", load32(object + 0x140 + 4 * k));
        fprintf(stderr, "\n");
    }
}
static void nanReport()
{
    static uint64_t next;
    const uint64_t now = __rdtsc();
    if (now < next) return;
    if (next) {
        uint64_t calls = 0;
        for (int i = 0; i < kCount; i++) {
            calls += s_nan[i].calls;
            if (s_nan[i].hits) fprintf(stderr, "[main2-nan] %-28s %10llu calls, %llu with NaN/inf\n", kFunctions[i].name, (unsigned long long)s_nan[i].calls, (unsigned long long)s_nan[i].hits);
        }
        uint64_t inGroups = 0;
        for (int g = 0; g < kGroupCount; g++) {
            inGroups += s_nanGroupHits[g];
            if (s_nanGroupHits[g]) fprintf(stderr, "[main2-nan] group %d %s: %llu NaN/inf\n", g, kGroups[g].name, (unsigned long long)s_nanGroupHits[g]);
        }
        if (s_nanWhere)
            for (const NanWhere& w : s_where)
                if (w.count) fprintf(stderr, "[main2-nan-where] %s from %08X: %llu calls with NaN/inf\n", kFunctions[w.row].name, w.lr, (unsigned long long)w.count);
        fprintf(stderr, "[main2-nan] total: %llu calls looked at, %llu NaN/inf in all groups; broadphase boxes %llu, %llu with NaN/inf\n", (unsigned long long)calls,
                (unsigned long long)inGroups, (unsigned long long)s_nanBoxes, (unsigned long long)s_nanBoxHits);
        runtime_heap_report();                                   /* (S0's counts: what ran as PC code, what was left to the game) */
        runtime_leaves_report();
        frame_house_report();                                    /* (S5's counts) */
        s4a_report();                                            /* (S4a's counts) */
        s4b_report();                                            /* (S4b's counts) */
        u1_report();                                             /* (U1's counts) */
        transforms_report();
        fflush(stderr);
    }
    next = now + 35000000000ull;
}
template <int I> static void hookNan(ppu_context* c, ppu_hook_body body)
{
    const PcFunction& f = kFunctions[I];
    if (f.address == 0x0046B7EC && mainThread(c)) nanReport();
    uint64_t in[8];
    for (int k = 0; k < 8; k++) in[k] = c->gpr[3 + k];
    Region where[8];
    int n = (f.returns & (INTS | NAN_OWN)) ? 0 : regions(f, c, where);
    ppu_context entry;                                           /* (copied only for =2) */
    if (s_nanWhere) entry = *c;
    const uint64_t hits0 = t_nanHits;
    run(f, c, body);
    if ((f.returns & IF_NONZERO) && (int32_t)c->gpr[3] == 0) n = 0;     /* nothing written: the memory is the caller's own */
    if (f.address == 0x004F3C68 && n && (int32_t)c->gpr[3] == 1) where[0].bytes = 4;   /* quadratic_roots: one root, one float written */
    NanTally& t = s_nan[I];
    t.calls++;
    const uint64_t before = t.hits;
    if (f.returns & RET_VEC) {
        uint8_t v[16];
        memcpy(v, &c->vr[2], 16);
        for (int k = 0; k < ((f.returns & XYZ) ? 3 : 4) && t.hits == before; k++)   /* (the register keeps its words as memory does) */
            if (notFinite(v + 4 * k)) nanHit(I, c, in, "v2 lane", k, v + 4 * k);
    }
    if ((f.returns & RET_FLOAT) && t.hits == before && !__builtin_isfinite(c->fpr[1])) {
        const float x = (float)c->fpr[1];
        uint32_t b; memcpy(&b, &x, 4); b = __builtin_bswap32(b);
        nanHit(I, c, in, "f1", 0, (const uint8_t*)&b);
    }
    for (int r = 0; r < n && t.hits == before; r++)
        for (uint32_t w = 0; w + 4 <= where[r].bytes; w += 4)
            if (notFinite(vm_base + where[r].at + w)) { nanHit(I, c, in, r == 0 ? "memory (1st output)" : r == 1 ? "memory (2nd output)" : "memory (3rd output)", (int)w, vm_base + where[r].at + w); break; }
    if (t.hits != before) t.hits = before + 1;
    if (s_nanWhere && (t_nanHits != hits0 || ((f.returns & XYZ) && notFinite((const uint8_t*)&c->vr[2] + 12)))) nanWhere(I, entry);   /* (=2 names an XYZ row's bad w, too) */
}
/* the broadphase's boxes as the tree gets them */
static void nanBoxInsert(ppu_context* c, ppu_hook_body body)
{
    const Addr record = (Addr)c->gpr[4];
    s_nanBoxes++;
    for (int k = 0; k < 8; k++)
        if (k != 3 && k != 7 && notFinite(vm_base + record + 4 * k)) {
            s_nanBoxHits++;
            nanHitAt(1, "physics_build_broadphase", "box record (min xyz, max xyz)", record + 4 * k, load32(record + 4 * k));
            break;
        }
    if (!s_groupOff[8]) box_tree_insert(c); else runGame(c, body);
}

static bool s_drawThread;
static bool s_s0Check;                                           /* PS3_PC_S0_CHECK=1: the check for S0's groups (20-29) only */
static bool s_s3Check;                                           /* PS3_PC_S3_CHECK=1: the check for S3's groups (40-49) only (native/sys3) */
static bool s_s1Check;                                           /* PS3_PC_S1_CHECK=1: the check for S1's groups (50-59) only (native/sys1) */
static bool s_s5Check;                                           /* PS3_PC_S5_CHECK=1: the check for S5's groups (60-69) only (native/sys5) */
static bool s_s6Check;                                           /* PS3_PC_S6_CHECK=1: the check for S6's groups (70-79) only (native/sys6) */
static bool s_s4aCheck;                                          /* PS3_PC_S4A_CHECK=1: the check for S4a's groups (80-89) only (native/s4a) */
static bool s_s4bCheck;                                          /* PS3_PC_S4B_CHECK=1: the check for S4b's groups (90-99, and BOXFILTER 16) only (native/s4b) */
static bool s_s4cCheck;                                          /* PS3_PC_S4C_CHECK=1: the check for S4c's groups (100-109) only (native/s4c) */
static bool s_u1Check;                                           /* PS3_PC_U1_CHECK=1: the check for U1's groups (110-119) only (native/u1) */
static const char* s_ab;
template <int I> struct Install {
    static void run(const char* off, bool check)
    {
        bool skip = false;
        for (const char* p = off; p && *p;) {                    /* addresses without leading zeros count too */
            const unsigned long v = strtoul(p, 0, 16);
            if (v == kFunctions[I].address) skip = true;
            while (*p && *p != ',' && *p != '/') p++;
            if (*p) p++;
        }
        /* with the game's drawing on a thread of its own (not the default) its hooks take these two */
        if (s_drawThread && (kFunctions[I].address == 0x0046B7EC || kFunctions[I].address == 0x000CD6BC)) skip = true;
        if (s_groupOff[kFunctions[I].group]) skip = true;
        for (int j = I + 1; j < kCount; j++)                     /* a later entry of the same function, in a group that is on, takes its place */
            if (kFunctions[j].address == kFunctions[I].address && !s_groupOff[kFunctions[j].group]) skip = true;
        if (s_drawThread && kFunctions[I].group == 5) skip = true;      /* inf2_rthread.c has hooks of its own on the job rings and handles */
        const bool checked = check && (!s_s2Only || kFunctions[I].group == 17 || kFunctions[I].group == kFxKicksGroup);   /* PS3_PC_S2_CHECK: S2's rows alone */
        const bool rowCheck = checked || (s_s0Check && kFunctions[I].group >= 20 && kFunctions[I].group <= 29)   /* PS3_PC_S0_CHECK: S0's rows alone */
                              || (s_s3Check && kFunctions[I].group >= 40 && kFunctions[I].group <= 49)    /* PS3_PC_S3_CHECK: S3's rows alone */
                              || (s_s1Check && kFunctions[I].group >= 50 && kFunctions[I].group <= 59)    /* PS3_PC_S1_CHECK: S1's rows alone */
                              || (s_s5Check && kFunctions[I].group >= 60 && kFunctions[I].group <= 69)   /* PS3_PC_S5_CHECK: S5's rows alone */
                              || (s_s6Check && kFunctions[I].group >= 70 && kFunctions[I].group <= 79)    /* PS3_PC_S6_CHECK: S6's rows alone */
                              || (s_s4aCheck && kFunctions[I].group >= 80 && kFunctions[I].group <= 89)   /* PS3_PC_S4A_CHECK: S4a's rows alone */
                              || (s_s4bCheck && ((kFunctions[I].group >= 90 && kFunctions[I].group <= 99) || kFunctions[I].group == 16))   /* PS3_PC_S4B_CHECK: S4b's rows alone (BOXFILTER too) */
                              || (s_s4cCheck && kFunctions[I].group >= 100 && kFunctions[I].group <= 109)   /* PS3_PC_S4C_CHECK: S4c's rows alone */
                              || (s_u1Check && kFunctions[I].group >= 110 && kFunctions[I].group <= 119);   /* PS3_PC_U1_CHECK: U1's rows alone */
        if (!skip) ppu_hook_set(kFunctions[I].address, rowCheck ? hookCheck<I> : s_ab ? hookAb<I> : s_nanCheck ? hookNan<I> : hookPc<I>);
        s_abBit[I] = (int8_t)abBit(kFunctions[I].address, s_ab);
        Install<I + 1>::run(off, check);
    }
};
template <> struct Install<kCount> { static void run(const char*, bool) {} };

static int install()
{
    const char* on = getenv("PS3_PC_MAIN1");
    if (on && on[0] == '0' && !on[1]) { fprintf(stderr, "[main1] off (PS3_PC_MAIN1=0): the main thread's functions run translated\n"); return 0; }
    const char* ck = getenv("PS3_PC_MAIN1_CHECK");
    const char* s2 = getenv("PS3_PC_S2_CHECK");
    s_s2Only = s2 && *s2 && *s2 != '0' && !(ck && *ck && *ck != '0');
    const bool check = (ck && *ck && *ck != '0') || s_s2Only;
    s_mode = check ? (s_s2Only ? 1 : atoi(ck)) : 0;
    if (s_s2Only) fprintf(stderr, "[main1] PS3_PC_S2_CHECK: only S2's rows (groups 17 PARTICLES, 30 FXKICKS) are checked; the others run as PC code\n");
    const char* dt = getenv("PS3_PC_RTHREAD");
    s_drawThread = dt && *dt && *dt != '0';
    const char* nc = getenv("PS3_PC_MAIN2_NANCHECK");
    s_nanCheck = nc && *nc && *nc != '0';
    g_nanCheck = s_nanCheck;
    s_nanWhere = s_nanCheck && nc[0] == '2';
    const char* s0c = getenv("PS3_PC_S0_CHECK");
    s_s0Check = s0c && *s0c && *s0c != '0';
    const char* s3c = getenv("PS3_PC_S3_CHECK");
    s_s3Check = s3c && *s3c && *s3c != '0';
    const char* s1c = getenv("PS3_PC_S1_CHECK");
    s_s1Check = s1c && *s1c && *s1c != '0';
    if (s_s1Check) fprintf(stderr, "[main1] PS3_PC_S1_CHECK: S1's rows (groups 50-59) are checked\n");
    const char* s5c = getenv("PS3_PC_S5_CHECK");
    s_s5Check = s5c && *s5c && *s5c != '0';
    if (s_s5Check) fprintf(stderr, "[main1] PS3_PC_S5_CHECK: S5's rows (groups 60-69) are checked; the others run as PC code\n");
    const char* s6c = getenv("PS3_PC_S6_CHECK");
    s_s6Check = s6c && *s6c && *s6c != '0';
    if (s_s6Check) fprintf(stderr, "[main1] PS3_PC_S6_CHECK: S6's rows (groups 70-79) are checked against the game's; the others run as PC code\n");
    s6_mesh_cache_check_mode(s_s6Check || (check && !s_s2Only));
    const char* s4ac = getenv("PS3_PC_S4A_CHECK");
    s_s4aCheck = s4ac && *s4ac && *s4ac != '0';
    if (s_s4aCheck) fprintf(stderr, "[main1] PS3_PC_S4A_CHECK: S4a's rows (groups 80-89) are checked against the game's; the others run as PC code\n");
    const char* s4bc = getenv("PS3_PC_S4B_CHECK");
    s_s4bCheck = s4bc && *s4bc && *s4bc != '0';
    if (s_s4bCheck) fprintf(stderr, "[main1] PS3_PC_S4B_CHECK: S4b's rows (groups 90-99 and 16 BOXFILTER) are checked against the game's; the others run as PC code\n");
    const char* s4cc = getenv("PS3_PC_S4C_CHECK");
    s_s4cCheck = s4cc && *s4cc && *s4cc != '0';
    if (s_s4cCheck) fprintf(stderr, "[main1] PS3_PC_S4C_CHECK: S4c's rows (groups 100-109) are checked against the game's; the others run as PC code\n");
    const char* u1c = getenv("PS3_PC_U1_CHECK");
    s_u1Check = u1c && *u1c && *u1c != '0';
    if (s_u1Check) fprintf(stderr, "[main1] PS3_PC_U1_CHECK: U1's rows (groups 110-119) are checked against the game's; the others run as PC code\n");
    s_ab = getenv("PS3_PC_MAIN1_AB");
    if (s_ab && !*s_ab) s_ab = 0;
    for (int g = 0; g < kGroupCount; g++) {
        if (!kGroups[g].name) { s_groupOff[g] = true; continue; }   /* (a number kept for another helper's group) */
        const char* e = getenv(kGroups[g].name);
        s_groupOff[g] = e && *e ? (e[0] == '0' && !e[1]) : !kGroups[g].on;
        if (s_groupOff[g]) fprintf(stderr, "[main1] %s=0%s: that group's functions run translated\n", kGroups[g].name, e && *e ? "" : " (its default until proven)");
    }
    s_main1On = true;
    runtime_heap_install();
    draw_dispatch_install();
    pc_switch_add("PS3_PC_CHARRATE", "People", "calm characters think less often", !s_groupOff[kS4aRateGroup], nullptr);
    pc_house_install();                                          /* track C5 (pc_house.h) */
    fight_rates_install();                                       /* the fight at any frame rate (fight_rates.h) */
    if (!entity_tick_install((check && !s_s2Only) || s_s3Check, !s_groupOff[kEntityTickGroup], !s_groupOff[kAnimListsGroup], !s_groupOff[kCharFrameGroup]))
        s_groupOff[kEntityTickGroup] = s_groupOff[kAnimListsGroup] = s_groupOff[kCharFrameGroup] = true;
    s4a_ground_check_mode(((check && !s_s2Only) || s_s4aCheck) && !s_groupOff[kS4aGroundGroup]);   /* (the wrappers ask the game's 0x28859C, whose hook checks) */
    s4c_install((check && !s_s2Only) || s_s4cCheck);
    world_rates_install((check && !s_s2Only) || s_s4aCheck);     /* broken pieces, walkers, clouds at any frame rate (world_rates.h) */
    phys::pc_physics_install(check || s_s6Check || s_ab, !s_groupOff[1], !s_groupOff[10], !s_groupOff[70], !s_groupOff[72]);   /* (pc_physics.h: what runs in place of these rows' code) */
    {
        const char* st = getenv("PS3_PC_MAIN3_STATS");
        const bool u1Checked = (check && !s_s2Only) || s_u1Check, counting = u1Checked || s_nanCheck || (st && *st && *st != '0');
        u1_install(u1Checked, counting);
        transforms_install(!s_groupOff[kTransformsGroup], counting);
    }
    Install<0>::run(getenv("PS3_PC_MAIN1_OFF"), check);
    const bool all = check && !s_s2Only;                         /* (the whole table's check-only hooks) */
    pose_commands_install(!check && !s_ab && !s_groupOff[7] && ppu_hook_get(0x00032C04) && ppu_hook_get(0x00030158));   /* PS3_PC_POSE_HOST */
    ai_target_install(all);
    aim_reticle_install();                                       /* a mission's aiming mark at any frame rate (aim_reticle.h) */
    space_install();                                             /* the world's spatial service: after the table's hooks (it goes round 0x289990's) */
    fx_kicks_install(check, !s_groupOff[kFxKicksGroup]);
    if (all) ppu_hook_set(0x000ECF10, noteGlowPicture);
    if (all) ppu_hook_set(0x004E71AC, noteBoxInsert);
    else if (s_nanCheck && !s_groupOff[1]) ppu_hook_set(0x004E71AC, nanBoxInsert);
    if (all && !s_groupOff[10]) { s_kickBefore = ppu_hook_get(0x004BB2D0); ppu_hook_set(0x004BB2D0, noteKick); }
    if (s_nanCheck && !check) fprintf(stderr, "[main1] PS3_PC_MAIN2_NANCHECK: the float results of every call are looked at for NaN and infinity%s\n", s_nanWhere ? "; =2: and who called" : "");
    fprintf(stderr, "[main1] %d of the game's main-thread functions run as PC code%s\n", (int)kCount, check ? ", checked against the translated ones" : "");
    return 1;
}
static const int s_installed = install();

}   /* namespace game */
