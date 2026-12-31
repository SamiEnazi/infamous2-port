/*
 * inFAMOUS 2 cheats for the port's in-game menu (F2 or hold L3+R3 -> Cheats).
 *
 * Title knowledge for v1.04 (PPU-41a7d047c573c78c0307506c9d1b52d15a66e4f5): gitignored,
 * never committed. Lives in work\cheats\ and is copied next to game_patches.cpp in the
 * port tree; the port's CMakeLists compiles it when it is there (0008-cheats-source.patch).
 * Needs an executable lifted with
 *     PPU_HOOK_FILE=work\cheats\hooks.txt  PPU_PATCH_FILE=work\cheats\patches.txt
 * (toolkit agent/cheats: tools/ppu_fastpath.py, include/ps3emu/ppu_hooks.h). Without them
 * every cheat shows "needs the cheats lift" and nothing changes.
 *
 * Off = nothing changes: every hook slot empty and every instruction slot 0 (the game's
 * own code runs, one load and a never-taken branch at each place). Cheats start off at
 * every start and are never saved; XP added is written into the save by the game.
 *
 * What the game does (found 2026-11-09; see NOTES.md for how and the community credits):
 *   [0x00A6E9E4]          Cole's character object (null outside play)
 *   character +0x7EC/+0x7F0   max / current health (float); +0x1F68/+0x1F70 energy / max (float)
 *   0x001578F8            Cole's per-frame character update (r3 = character)
 *   0x00363904            SetHealth(r3 character, f1 new health): every health change
 *   0x00363E54            ApplyHealthDelta(r3 character, f1 delta, r5 damage or 0)
 *   0x00364044            TakeDamage(r3 character, r4 damage: +0x7C amount, +0x64 source)
 *   0x00A64E50            XP: available, earned (u32 pair; the save keeps it in its first record)
 *   0x0019BB20            UpdateGravity(r3 jump/fall controller A): A+0x60 gravity; the glide's -350
 *   0x0007E0A4 / 0x00098A00  the free / aim camera's input step (the mouse camera, NOTES.md "Mouse camera")
 *   0x004AE348            MatchPositionAndRotation(r3 object, r4 -> matrix): the game's own placing of an
 *                         object, with a character's teleport reset (saved spots, NOTES.md "Saved spots")
 *   0x0012F6E0            SetKarma(r3 G, f1 karma, r5 reason): Karma rank (NOTES.md "Karma rank")
 *   0x002BB874 / 0x0019B274 / 0x0019B350  L_'s RPCS3 patches re-made as hooks: Black lightning, Static Thrusters
 *                         flight and speed (NOTES.md "L_'s patches")
 *   0x00A64E60            G+0x40: the powers, one word each (0..95; the save's STATE +0x24): 1 unlocked, 2 its
 *                         requirement met, 4 bought (7 = owned), 8 / 0x10 forced on / off (missions), 0x20 new
 *   0x001307C4            SetPowerState(r3 G, r4 power, r5 word): every change (story, Powers menu, scripts)
 *   0x00A64E58 / Cole+0x2578  ionic charges (G+0x38, saved) / the most he can hold; AddIonicCharges 0x00154CE8
 *                         (r3 Cole, r4 delta, clamped): Infinite ionic charges (NOTES.md "Ionic charges")
 *   0x0012D18C / 0x0012D6C8  the power word as the game reads it (karma powers: the 1 bit only once their rank was
 *                         reached) / "karma allows this power now": Unlock all powers (NOTES.md "Powers")
 *   0x001307C4            SetPowerState: Unlock all powers' marked words stay owned (NOTES.md, GitHub #102)
 *   0x0012D5A8            karmic boost r4 (0..5) active now: All karmic boosts (NOTES.md "Karmic boosts", #85)
 *
 * Test knobs (scripted test runs only, not for players):
 *   PS3_CHEATS="id=value,..."        at the first Cole update
 *   PS3_CHEATS_AT="t:id=value,..."   t seconds after PS3_CHEATS_AT_WAIT=<file> exists (the fast
 *                                    driver's anchor.flag; unset = after the first Cole update);
 *                                    also t:selftest=1 (Invincibility check through the game's own
 *                                    ApplyHealthDelta, logged)
 *   PS3_CHEATS_PROBE=1               log Cole's numbers every second and the first damage events
 *   PS3_CHEATS_PROBE_XP=<n>          once: list guest words pairs (n, n) (the save's XP)
 *   PS3_CHEATS_XP=<hex>              the XP pair's guest address (overrides the built-in one)
 *   PS3_CHEATS_POKE=<hex>:<n>        with t:poke=1: add n to that u32 pair (the XP search);
 *                                    t:drain=<e> sets Cole's energy to e (tests the refill)
 *   t:skin=<n>                       the player's outfit n (0.. in the game's own list), through its SetSkinAndReload
 *   t:die=1                          a deadly hit through ApplyHealthDelta (the respawn)
 *   t:powerdump=1                    one line per power: its word, karma rank, definition (NOTES.md "Powers")
 */
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "ppu_recomp.h"
#include "ps3emu/ppu_hooks.h"
#include "ps3emu/ps3_module.h"

#include "ps3emu/ps3_cheats.h"
#include "ps3emu/ps3_discord.h"    /* [discord] the Discord profile's status (discord_status below) */
#ifndef PS3_CHEATS_HAVE_NO_CASUAL   /* a toolkit without it: every cheat counts for RecompLauncher */
#define PS3_CHEAT_NO_CASUAL 0
#endif
#include "ps3emu/ps3_mouse_camera.h"   /* [mouse] the mouse camera's direct mode (cellPad) */
#include "ps3emu/ps3_stick_hold.h"     /* [cole] a stick let go keeps its old direction, by time */
#include "ps3emu/pc_bench.h"           /* [bench] the benchmark (F2 > Interface); its hands in the game: the end of this file */
#include "ps3emu/pc_fpslab.h"          /* [fpslab] the frame-rate lab (PS3_FPSLAB), the same hands */
#include "ps3emu/ps3_settings.h"       /* [fov] PS3_FOV: the menu's Display page > Camera, live */
#include "../game/inf2_script.h"       /* [script] mods' scripts (engine/libs/game; found from engine/libs/video) */
extern "C" int pc_gun_test_game(float* yaw, float* pitch, float* lift);
#include "../game/pc_fp.h"              /* [first person] (PS3_PC_FP; engine/libs/game) */
extern "C" void pc_triggers_frame(struct ppu_context* ctx, uint32_t cole);   /* [triggers] a DualSense's trigger motors (PS3_TRIGGER_EFFECTS; engine/libs/game/inf2_triggers.c) */
#include "../game/pc_guns_game.h"      /* [guns] Cole's guns (PS3_PC_GUNS; engine/libs/game) */
#include "../game/inf2_guns_page.h"
#if defined(__has_include)
#if __has_include("ps3emu/ps3_title_view.h")
#include "ps3emu/ps3_title_view.h"     /* [fov] gameplay or cutscene camera, for PS3RECOMP_DOF=play */
#define CHEATS_HAVE_TITLE_VIEW 1
#endif
#endif

#include <algorithm>   /* outside the Windows part: std::sort is used on both */
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <utility>
#include <thread>   /* std::this_thread, std::thread; with <vector>: on Linux <mutex> does not bring them in */
#include <vector>   /* (tools/linux_syncheck.py) */
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <emmintrin.h>   /* _mm_cvttsd_si32: the PPU's fctiwz (the ring fix below) */
#include <stdarg.h>
#include <string.h>
#ifndef _WIN32
#include <sys/stat.h>

#endif

/* The game's own functions this file calls (slim split, 2026-11-14): they are the game module's,
 * built on the player's PC, so they are found by guest address in its function table (once per
 * call site) instead of being linked by name. */
static ppu_hook_body cheats_game_fn(uint32_t addr)
{
    ppu_hook_body f = (ppu_hook_body)ps3_module_ppu_fn(addr);
    if (!f) {
        fprintf(stderr, "[cheats] FATAL: the game module has no function at 0x%08X\n", addr);
        fflush(stderr);
        abort();
    }
    return f;
}
#define CHEATS_GAME_FN(addr) ([]() -> ppu_hook_body { static const ppu_hook_body f = cheats_game_fn(addr); return f; }())
#define func_000CFBAC CHEATS_GAME_FN(0x000CFBACu)
#define func_0012F6E0 CHEATS_GAME_FN(0x0012F6E0u)
#define func_0012FC6C CHEATS_GAME_FN(0x0012FC6Cu)
#define func_0012D5A8 CHEATS_GAME_FN(0x0012D5A8u)
#define func_00130228 CHEATS_GAME_FN(0x00130228u)
#define func_001307C4 CHEATS_GAME_FN(0x001307C4u)
#define func_00154CB4 CHEATS_GAME_FN(0x00154CB4u)
#define func_00154DB4 CHEATS_GAME_FN(0x00154DB4u)
#define func_00157424 CHEATS_GAME_FN(0x00157424u)
#define func_00162B0C CHEATS_GAME_FN(0x00162B0Cu)
#define func_002F96AC CHEATS_GAME_FN(0x002F96ACu)
#define func_0030EFF0 CHEATS_GAME_FN(0x0030EFF0u)
#define func_00363E54 CHEATS_GAME_FN(0x00363E54u)
#define func_004AE348 CHEATS_GAME_FN(0x004AE348u)

/* The in-game menu (libs/video/vk_overlay.cpp): 1 while F2's menu is open. The karma rank pick waits for 0. */
extern "C" int vk_overlay_menu_open(void);
extern "C" void ps3_hud_world_ticked(void);   /* engine/libs/video/rsx_draw_engine.c: "the game world runs" (the HUD scale) */
extern "C" unsigned long long ps3_ms_now(void);   /* [fov] libs/video/cellGcmSys.c: the renderer's clock */
extern "C" volatile uint32_t g_inf2_ped_mgr;      /* [crowd] (critcuts) libs/game/inf2_dlogic.c: the pedestrian manager */
extern "C" int inf2_dlogic_half_on(void);         /* [crowd] (critcuts) PS3_CRIT_HALFANIM reads the walker list */
extern "C" volatile uint32_t g_pc_gfx_tint;           /* libs/game/pc_guns_fx.h: the colour of our own electricity */
extern "C" void (*g_pc_fx_def_hook)(uint32_t def); /* [arccol] (pc/fx) libs/game/pc_fx_emitters.c: before it reads an emitter's definition */

namespace {

/* ---- inFAMOUS 2 v1.04 --------------------------------------------------------------- */
constexpr uint32_t kPlayerChar = 0x00A6E9E4;
constexpr uint32_t kHpMax = 0x7EC, kHp = 0x7F0, kEnergy = 0x1F68, kEnergyMax = 0x1F70;
constexpr uint32_t kFnColeUpdate = 0x001578F8;
constexpr uint32_t kFnSetHealth = 0x00363904;
constexpr uint32_t kFnTakeDamage = 0x00364044;
constexpr uint32_t kDmgAmount = 0x7C, kDmgSource = 0x64;
constexpr uint32_t kXpDefault = 0x00A64E50; /* XP: two u32 (available, earned), both incremented. G+0x30 of the
                                                progress struct G = 0x00A64E20; the Powers page shows the first.
                                                (G+0x99C holds a snapshot copy of the same record.) */
enum { SLOT_JUMP = 1, SLOT_NPC_SPEED = 2, SLOT_NO_ATTACK = 3 };   /* patches.txt */
/* Karma: a float at G+0x20 (G = the progress struct 0x00A64E20 the save is made from); + = hero
 * (blue), - = infamous (red); ranks at +-1, +-1000, +-2500. Every gameplay change goes through
 * AddKarma (loads/resets call SetKarma 0x0012F6E0 directly). */
constexpr uint32_t kG = 0x00A64E20, kKarma = kG + 0x20;
constexpr uint32_t kFnAddKarma = 0x0012FC6C;      /* AddKarma(r3 G, f1 delta, r5 reason or -1) */
/* Battery: max energy = base (+0x1F6C) + shard level * energy per level (0x0009B780, only called by
 * the recompute 0x00154DB4) + 15 for each of two upgrade bits (0x20, 0x40) in G+0x944. The recompute
 * runs on pickups/upgrades and sets energy = max when max changes; nothing of it is saved (it is
 * derived from the shards at every load). */
constexpr uint32_t kFnBatteryBonus = 0x0009B780;  /* r3 shard progress: [r3+0x14] data: +0x38 energy/level, +0x40 levels */
constexpr uint32_t kGBatteryBits = kG + 0x944;
/* Ionic charges (2026-11-12, NOTES.md "Ionic charges"; static, not run): the count is an int at G+0x38 (getter
 * 0x001538C4; saved: STATE +0x1C), the most Cole can hold at Cole+0x2578. AddIonicCharges 0x00154CE8(r3 Cole,
 * r4 delta) = clamp(count + delta, 0, max) -> SetIonicCharges 0x00154CB4 -> 0x0012B4A4 (stores G+0x38, marks the
 * save changed). A power's use (0x00154D68) takes its cost table's +8 ints of charges through it; pickups
 * (0x00152920) and the script native 0x00524834 add through it. The max is made by RecomputeMaxEnergy 0x00154DB4:
 * Cole+0x2574 (0 from the constructor) + one per owned power 0x57, 0x5B, 0x5C (0..3); 0x57's requirement bit also
 * lets Cole collect charges (0x00152BB8). */
constexpr uint32_t kIonicCount = kG + 0x38;
constexpr uint32_t kColeIonicMax = 0x2578;      /* the game's own value: Cole+0x2574 + owned 0x57/0x5B/0x5C */
/* Movement (snapshots, runs cheats5-7): position +0x1560, velocity +0x1570 (x, y, z up; ~cm), copies
 * at +0x1C14/+0x1C20; gravity ~-1500/s^2, Static Thrusters ~-350/s^2. Writing the velocity here does
 * nothing (run cheats7): those are copies; the air movement runs in a jump/fall controller A.
 * Gliding (static, 2026-11-10; NOTES.md "Glide"): every character in the air has a controller A
 * ([A+0x1C] = the character) with fall state A+0x120 (0 Normal, 1 Danger, 2 Float = Static Thrusters,
 * 3 Attack, 4 MeteorDrop, 5 Yank) and gravity vector A+0x60 (x, y, z, w; z = +0x68), the acceleration
 * its air integrator 0x0019BE18 applies. UpdateGravity 0x0019BB20 (each air frame and at every fall
 * state change) sets A+0x60 = the character's gravity (+0x160) and, in Float only, z = max(z, -350):
 * -350 is a constant of the game's movement tuning (0x00747488, read nowhere else). The glide has no
 * timer (the script value FLOAT_REMAINING is a constant FLT_MAX); it lasts while R1 is held. */
constexpr uint32_t kFnUpdateGravity = 0x0019BB20;  /* UpdateGravity(r3 A) */
constexpr uint32_t kAOwner = 0x1C, kAGravityZ = 0x68, kAFallState = 0x120;
constexpr uint32_t kFallFloat = 2;
/* Karma ranks (2026-11-11, NOTES.md "Karma rank"): the rank of a karma value is 0x0012D0F4: the first of 7
 * (lo, hi) float ranges at 0x00745EC8 (= tuning 0x00745CF0 + 0x1D8) that holds it, else 3 (Neutral):
 * 0 Infamous [-3200,-2500], 1 Outlaw [-2500,-1000], 2 Thug [-1000,-1], 3 Neutral [-1,1], 4 Guardian [1,1000],
 * 5 Champion [1000,2500], 6 Hero [2500,3200]. SetKarma 0x0012F6E0(r3 G, f1 karma, r5 reason) is the game's
 * setter (loads use it; AddKarma ends in it): it stores G+0x20 and sends the karma-changed event (42) and, when
 * the rank changes, the rank-changed event (43: the rank screen, Cole's karma look). */
constexpr uint32_t kKarmaRanks = 0x00745EC8;   /* SetKarma = func_0012F6E0 (krank_tick) */
/* L_'s RPCS3 patches for this EBOOT (2026-11-11, NOTES.md "L_'s patches"), re-made as hooks:
 *   0x002BB874 SubmitDraws(r3 renderer, r4 pass, r5 n, r6 -> n shader variants, r7 shader reference,
 *              r8 instance, r9 -> its bounds): for each variant, the pass's vtable +0x68 draw. The electric
 *              arc renderer 0x002CF8F0 calls it from 0x002CFA3C (lr 0x002CFA40) with its own single variant
 *              (table[def+0x124]) and reference def+0x120 (def = [renderer+0x14]).
 *   0x002F96AC Resolve(r3 asset reference) -> the asset (cached at ref+0x18); a shader: +0x5C -> its variants,
 *              +0x60 how many.
 *   0x00A80104 the reference the level property EVIL_LIGHTNING_SHADER sets (0x0049A8B8; 0 = not set).
 *   0x0019B274 the glide's forward speed (r3 = jump/fall controller A): A+0x44, but 1350.0 when the
 *              thrusters' first upgrade A+0x114 is on, A+0x118 jump state 2 (Fall), A+0x120 fall state 2
 *              (Float) and the float has lasted > 0.5 s (clock [0x00A2C500]+4 - A+0x124, x 1/1440 s).
 *   0x0019B350 the glide's floor on Cole's vertical speed: 0, but splat(-1000.0) with the top thruster upgrade
 *              A+0x116 in that same state (the air code eases a faster fall back to it).
 *   A+0x114/0x115/0x116 = the thruster upgrades owned: power 0x4A sets 0x114, 0x4B 0x114+0x115, 0x4C all three
 *   (0x001A6F10; power 0x49 = the Static Thrusters themselves). Pad 0 = [0x009A4CC0] = 0x00A73130, +0x1C the
 *   held buttons (the game's own bits: 0x20 Cross, 0x80 Circle, as L_'s patch has them). */
constexpr uint32_t kFnArcDraw = 0x002BB874, kLrArcSite = 0x002CFA40;   /* Resolve = func_002F96AC */
constexpr uint32_t kEvilShaderRef = 0x00A80104;
constexpr uint32_t kDefNoSwap = 0x11C;           /* the arc definition's flag: set = L_'s patch leaves it alone */
constexpr uint32_t kFnThrustSpeed = 0x0019B274, kFnThrustFloor = 0x0019B350;
constexpr uint32_t kAUp1 = 0x114, kAUp2 = 0x115, kAUp3 = 0x116, kAJumpState = 0x118, kAFallSince = 0x124;
constexpr uint32_t kJumpFall = 2;
constexpr uint32_t kPadPtr = 0x009A4CC0, kPadHeld = 0x1C, kBtnCross = 0x20, kBtnCircle = 0x80;
/* Powers (2026-11-12, NOTES.md "Powers"; static, not run). The progress struct G keeps one word per power at
 * G+0x40 + 4p, p = 0..95 (the save writes them as they are: STATE +0x24 + 4p). Bits: 1 unlocked (the story;
 * the power wheel's getter 0x0012D18C hides it for a karma power whose rank Cole never reached, from the
 * karma trackers G+0x24 lowest / G+0x28 highest), 2 its requirement met (the stunts: 0x00058D64), 4 bought
 * (the Powers menu's script native 0x0004FC94 -> 0x00130AEC), 8 forced on / 0x10 forced off (mission scripts:
 * 0x00130A54), 0x20 "new" (SetPowerState sets it when the 1 bit comes on). Owned = (word & 7) == 7 (0x0012D2FC),
 * or forced on; usable also needs 0x0012D6C8 (karma: an evil power at its rank or worse, a hero one at its rank
 * or better). SetPowerState 0x001307C4(r3 G, r4 power, r5 word) is every change: the story's recompute
 * 0x00393E00, the scripts' "give power" 0x0004FBF8 (word | 7), the Powers menu; it re-checks the 16 power
 * slots G+0x1C0 (0x00130228: an empty slot gets a usable power), marks the save changed (0x0012B274) and
 * sends event 78. The definitions: Cole's hero-powers skill (class 406 in his skill list [Cole+0x378],
 * 0x0030EFF0) +0x91C + 4p (0 = no such power). Karma rank each power needs: int table 0x00745CF0 + 4p. */
constexpr uint32_t kPowerWords = kG + 0x40;
constexpr int kNPowers = 96;
constexpr uint32_t kPowerKarmaReq = 0x00745CF0;            /* 0..6 as kRankName below, 3 = none */
constexpr uint32_t kColeSkills = 0x378, kSkillPowerDefs = 0x91C;
constexpr uint32_t kSkillHeroPowers = 406;
constexpr uint32_t kFnPowerWord = 0x0012D18C, kFnPowerKarmaOk = 0x0012D6C8;   /* both-sides hooks */
constexpr uint32_t kFnSetPowerState = 0x001307C4;   /* #102: the cheat's powers kept through the story's recompute */
constexpr uint32_t kPwMark = 0x00008000u;           /* #102: in a power word = Unlock all powers gave it (kept) */
constexpr int kPwPincer = 0x01;                     /* #102: the Pincer Bolt, left to its mission (power_tick) */

/* ---- guest helpers (guest thread: inside a hook) ------------------------------------ */
bool gptr(uint32_t a) { return a >= 0x10000u && a < 0xC0000000u && !(a & 3u); }
float rdf(uint32_t a) { uint32_t u = vm_read32(a); float f; memcpy(&f, &u, 4); return f; }
void wrf(uint32_t a, float f) { uint32_t u; memcpy(&u, &f, 4); vm_write32(a, u); }
uint32_t player() { const uint32_t c = vm_read32(kPlayerChar); return gptr(c) ? c : 0; }
double now_s()
{
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

/* ---- state ------------------------------------------------------------------------- */
std::atomic<int> g_god{0}, g_energy{0}, g_onehit{0}, g_refill{0};
std::atomic<int> g_ionic{0};                     /* Infinite ionic charges */
std::atomic<long long> g_xp_pending{0};
uint32_t s_xp = kXpDefault;
bool s_probe, s_timeline, s_env_done;
long long s_probe_xp = -1;
std::atomic<int> s_blocked{0}, s_boosted{0}, s_dmg_logged{0};
std::atomic<long long> s_ticks{0};
/* karma: side 0 off, +1 hero only, -1 infamous only; multiplier; XP per karma point */
std::atomic<int> g_kside{0}, g_kmult{1}, g_kxp{0};
std::atomic<long long> g_karma_add{0};            /* Add karma: pending amount (guest thread applies) */
bool s_karma_bypass;                              /* our own AddKarma call: no lock/multiplier */
std::atomic<int> s_kblocked{0}, s_kscaled{0};
/* battery */
std::atomic<int> g_maxbat{0}, g_recompute{0};
/* glide: choice index (0 = the game's own glide) */
std::atomic<int> g_glide{0};
std::atomic<long long> s_glided{0};
constexpr float kGlideScale[] = { 1.0f, 0.5f, 0.25f, 0.125f };
/* glide research (tests): snapshots of Cole's character object */
int s_snap_left, s_snap_every = 2;
long long s_snap_n;
/* saved spots (the "Saved spots" section below): a Go waiting for Cole's next update; the fall-through
 * guard after one; the saved camera's turn (the free camera hook); the free camera's last angles */
std::atomic<int> g_tp_pending{0};
std::atomic<bool> s_settle_on{false};
std::atomic<int> s_tpc_on{0};
float s_tpc_yaw, s_tpc_pitch;
double s_tpc_t0;
bool s_tpc_cancel;
std::atomic<uint32_t> s_cam_yaw_bits{0}, s_cam_pitch_bits{0};
std::atomic<double> s_cam_t{-1.0};
/* karma rank: a pick waits for the menu to close (the game rank index wanted, the Cole it was made for) */
std::atomic<int> g_krank_pending{0}, g_krank_want{3};
std::atomic<uint32_t> s_krank_cole{0};
/* L_'s patches: Black lightning (on while Lightning colour is Black), Static Thrusters flight / fast (choice index, 0 = off); what the
 * hooks saw (the page's status lines) */
std::atomic<int> g_black{0}, g_tfly{0}, g_tfast{0};
/* a live mod with "dark_bolts" on (runtime/ppu/ppu_fs_mods.h): the same arc swap as Black lightning */
std::atomic<int> g_mods_dark{0};
std::atomic<long long> s_bl_swaps{0}, s_bl_calls{0}, s_fly_frames{0}, s_fast_frames{0};
std::atomic<int> s_thr_tier{-1};                 /* Cole's thruster upgrades seen by a hook: 0 none .. 3 all */
/* Unlock all powers: the choice (0 off, 1 every upgrade, 2 every power), Karma powers of both sides; requests
 * to Cole's update (scan now, put back, re-check the slots); what the last scan saw (the page's line) */
std::atomic<int> g_pw{0}, g_pw_both{0};
std::atomic<int> s_pw_kick{0}, s_pw_slots{0};
std::atomic<int> s_pw_owned{-1}, s_pw_given{0};

void hooks_update();
extern "C" int pc_hits_wanted(void);   /* pc_hits.h */
void crowd_first();                   /* [crowd] below */
static void mods_dark(int on)
{
    const int v = on ? 1 : 0;
    if (g_mods_dark.exchange(v) != v) hooks_update();
}
extern "C" void (*g_mods_dark_bolts_hook)(int on);   /* ppu_fs_mods.h calls it when its wish changes */
static const bool s_mods_dark_reg = (g_mods_dark_bolts_hook = mods_dark, true);
void spot_tick(struct ppu_context* ctx, uint32_t c);
void krank_tick(struct ppu_context* ctx, uint32_t c);
void arc_tint_tick();                                     /* below, with the lightning colours */
void power_tick(struct ppu_context* ctx, uint32_t c);
void script_tick(struct ppu_context* ctx, uint32_t c);   /* [script] below */
bool script_hit(struct ppu_context* ctx, uint32_t victim, uint32_t dmg);
bool damage_by_cole(struct ppu_context* ctx, uint32_t dmg);
void script_hit_done(uint32_t victim, uint32_t dmg, float amount, float left);

/* ---- the hooks ----------------------------------------------------------------------- */
void timeline_poll(struct ppu_context* ctx, uint32_t c);
void fov_mode_body(struct ppu_context* ctx, ppu_hook_body body, int m, bool enter);   /* [fov] below */
constexpr int kModeAim = 6;                                                            /* [fov] s_modes[] */
uint32_t s_scope_cam; double s_scope_z = 1.0;    /* the camera that is nearer now (0: none), and how many times */
float s_aim_zoom = 1.0f;       /* [guns] the scope: how many times nearer the aim camera is in this frame (pc_guns_zoom); 1 = the game's */
float scope_zoom();            /* [guns] what the guns ask for; 1 where the view cannot be made nearer (PS3_FOV_HOOK=0): then there is no scope either */
void probe_tick(uint32_t c);
void bench_tick(struct ppu_context* ctx, uint32_t c);                                  /* [bench] the end of this file */
void bench_camera(struct ppu_context* ctx, uint32_t cam);
bool s_bench;                          /* [bench] the tour runs (the guest thread) */
bool s_lab, s_lab_hurts;               /* [fpslab] ... or the lab: energy and health are measured, not refilled; its own blow */
void glide_probe(uint32_t c);

/* Add `n` to the XP pair (available, earned), on the guest thread. */
void xp_add(long long n)
{
    if (!gptr(s_xp) || !n) return;
    for (uint32_t k = 0; k < 2; k++) {
        const long long v = (long long)vm_read32(s_xp + 4 * k) + n;
        vm_write32(s_xp + 4 * k, (uint32_t)(v < 0 ? 0 : v > 99999999 ? 99999999 : v));
    }
}

/* Run one of the game's functions from inside a hook (the guest thread, at a call boundary:
 * the stack below r1 is free), with the registers `setup` sets; ctx is put back after. */
template <class F>
void call_game(struct ppu_context* ctx, ppu_hook_body fn, F setup)
{
    static ppu_context saved;          /* one guest thread runs the hooks that call this */
    memcpy(&saved, ctx, sizeof saved);
    setup(ctx);
    ppu_hook_call(ctx, fn);
    memcpy(ctx, &saved, sizeof saved);
}

void snap_write(uint32_t c);

/* Infinite ionic charges (v2 after a test: forced, whatever the game's rules say), from Cole's update every
 * frame: Cole's max (Cole+0x2578) = 3 written directly (the game's RecomputeMaxEnergy would make it 0..3 from the
 * powers 0x57/0x5B/0x5C), and the count (G+0x38) = 3 through the game's own setter 0x00154CB4 (no clamp; it stores
 * and marks the save changed, as a pickup does). Everything that reads them sees 3: the getter 0x001538C4 (the
 * power check 0x001538E0: an ionic power fires while the count is above 0), AddIonicCharges' clamp, the
 * collector. A use takes one (clamped to the 3 here) and the next frame puts it back. */
constexpr int32_t kIonicForced = 3;
void ionic_tick(struct ppu_context* ctx, uint32_t c)
{
    if ((int32_t)vm_read32(c + kColeIonicMax) != kIonicForced) vm_write32(c + kColeIonicMax, (uint32_t)kIonicForced);
    if ((int32_t)vm_read32(kIonicCount) != kIonicForced)
        call_game(ctx, func_00154CB4, [&](struct ppu_context* x) { x->gpr[3] = c; x->gpr[4] = (uint64_t)kIonicForced; });
    if ((int32_t)vm_read32(kIonicCount) != kIonicForced) vm_write32(kIonicCount, (uint32_t)kIonicForced);   /* belt and braces */
}

/* The melee meter while flying (2026-12-14, found by a tester: the blue meter never left the screen in flight).
 * A melee attack draws the Amp (hero-powers skill +0x7B0 = 0) and shows the meter (Cole+0x1F40 = 0); back on his feet
 * the game puts the Amp away and the meter goes 10 s later (0x001570B8: MELEE_COMBO_EXPIRE_TIME, +0x1F4C). The game's
 * own glide always ends on the ground; with Static Thrusters flight or a longer glide Cole stays up for minutes, so the
 * Amp and the meter stayed too. Here: after 2 s of gliding on with the Amp out, the game's own "put it away"
 * 0x00157424(r3 Cole, r4 0 = away). The 2 s count from the draw (an attack out of a long glide draws the Amp while
 * the fall state is still Float) and start again after an attack (it leaves Float). */
constexpr uint32_t kMeleeMeterState = 0x1F40;   /* 0 = the Amp is out, 1 = waiting for the expire time, -1 = hidden */
constexpr double kAmpAwayS = 2.0;
double s_float_last, s_float_since;             /* guest thread only */
void float_seen()                               /* a frame of Cole's glide with one of the two cheats on */
{
    const double t = now_s();
    if (t - s_float_last > 0.25) s_float_since = t;
    s_float_last = t;
}
void amp_away_tick(struct ppu_context* ctx, uint32_t c)
{
    static bool s_out;
    if (vm_read32(c + kMeleeMeterState) != 0) { s_out = false; return; }
    const double t = now_s();
    if (!s_out) { s_out = true; s_float_since = t; return; }     /* drawn just now */
    if (t - s_float_last > 0.25 || t - s_float_since < kAmpAwayS) return;
    call_game(ctx, func_00157424, [&](struct ppu_context* x) { x->gpr[3] = c; x->gpr[4] = 0; });
    s_float_since = t;                          /* should the game say no: again in 2 s, not every frame */
    if (s_probe) fprintf(stderr, "[cheats] flying on after a melee: the Amp put away\n");
}

/* Cole's per-frame update: after the game's own, refill / add what the cheats ask for. */
void hook_cole_update(struct ppu_context* ctx, ppu_hook_body body)
{
    const uint32_t self = (uint32_t)ctx->gpr[3];
    crowd_first();                        /* [crowd] the settings file's value, once the game runs */
    ppu_hook_call(ctx, body);
    const uint32_t c = player();
    if (!c || self != c) {
        static int mis;
        if (s_probe && mis < 5) { mis++; fprintf(stderr, "[cheats] probe: update of %08X, player %08X\n", self, c); }
        return;
    }
    s_ticks.fetch_add(1, std::memory_order_relaxed);
    ps3_hud_world_ticked();   /* the engine's HUD scale: only while the game world runs (not in menus) */
    if (!s_env_done) { s_env_done = true; ps3_cheats_env(); hooks_update(); }
    if (g_energy.load(std::memory_order_relaxed) || (s_bench && !s_lab)) {
        const float mx = rdf(c + kEnergyMax);
        if (mx > 0.0f && rdf(c + kEnergy) < mx) wrf(c + kEnergy, mx);
    }
    if (g_ionic.load(std::memory_order_relaxed)) ionic_tick(ctx, c);
    amp_away_tick(ctx, c);
    if (g_refill.exchange(0)) {
        const float mx = rdf(c + kHpMax);
        if (mx > 0.0f) wrf(c + kHp, mx);
    }
    if (long long add = g_xp_pending.exchange(0)) {
        if (gptr(s_xp)) {
            xp_add(add);
            fprintf(stderr, "[cheats] +%lld XP: now %u / %u\n", add, vm_read32(s_xp), vm_read32(s_xp + 4));
        }
        hooks_update();
    }
    if (long long k = g_karma_add.exchange(0)) {     /* Add karma: through the game's own AddKarma */
        const float before = rdf(kKarma);
        s_karma_bypass = true;
        call_game(ctx, func_0012FC6C, [&](struct ppu_context* x) {
            x->gpr[3] = kG; x->gpr[5] = (uint64_t)(int64_t)-1; x->fpr[1] = (double)k; });
        s_karma_bypass = false;
        fprintf(stderr, "[cheats] %+lld karma: %g -> %g\n", k, before, rdf(kKarma));
        hooks_update();
    }
    if (g_recompute.exchange(0)) {                  /* Max battery on/off: the game's own recompute */
        const float before = rdf(c + kEnergyMax);
        call_game(ctx, func_00154DB4, [&](struct ppu_context* x) { x->gpr[3] = c; });
        fprintf(stderr, "[cheats] battery: max energy %g -> %g\n", before, rdf(c + kEnergyMax));
        hooks_update();
    }
    if (g_tp_pending.load(std::memory_order_relaxed) || s_settle_on.load(std::memory_order_relaxed))
        spot_tick(ctx, c);                          /* Go to saved spot (after the game's own update) */
    if (g_krank_pending.load(std::memory_order_acquire) && !vk_overlay_menu_open())
        krank_tick(ctx, c);                         /* Karma rank: the pick, once the menu is closed */
    if (g_pw.load(std::memory_order_relaxed) || s_pw_slots.load(std::memory_order_relaxed))
        power_tick(ctx, c);                         /* Unlock all powers (after the game's own update) */
    if (s_snap_left > 0) snap_write(c);
    script_tick(ctx, c);                            /* [script] mods' scripts: one call when none is on */
    arc_tint_tick();                                /* our own electricity (hands, guns) in his lightning's colour */
    pc_guns_game_frame(ctx, c);                     /* [guns] Cole's guns (libs/game/pc_guns_game.c): one test when off */
    pc_fp_frame(ctx, c);                            /* [first person] what he is doing (libs/game/pc_fp.c): one test when off */
    pc_triggers_frame(ctx, c);                      /* [triggers] the same for a DualSense's triggers (libs/game/inf2_triggers.c): one test when off */
    pc_guns_page_play(ctx);                         /* [guns] next gun / next bullet (libs/game/inf2_guns_page.c) */
    if (s_timeline) timeline_poll(ctx, c);
    if (s_probe) { probe_tick(c); glide_probe(c); }
    bench_tick(ctx, c);
}

/* AddKarma: the side lock, the multiplier and XP for karma (not for Add karma's own call). */
void hook_add_karma(struct ppu_context* ctx, ppu_hook_body body)
{
    if (s_bench) return;                  /* [bench] nothing he does there counts */
    const int side = g_kside.load(std::memory_order_relaxed);
    double d = ctx->fpr[1];
    if (!s_karma_bypass && d != 0.0) {
        if (side && d * side < 0.0) { s_kblocked.fetch_add(1); return; }   /* the other side: no change */
        const int m = g_kmult.load(std::memory_order_relaxed);
        if (m > 1) { d *= m; ctx->fpr[1] = d; s_kscaled.fetch_add(1); }
        const int per = g_kxp.load(std::memory_order_relaxed);
        if (per > 0) xp_add((long long)(fabs(d) * per + 0.5));
    }
    ppu_hook_call(ctx, body);
}

/* The battery bonus with Max battery: every shard level and both upgrade bits. */
void hook_battery_bonus(struct ppu_context* ctx, ppu_hook_body body)
{
    const uint32_t obj = (uint32_t)ctx->gpr[3];
    ppu_hook_call(ctx, body);
    if (!g_maxbat.load(std::memory_order_relaxed) || !gptr(obj)) return;
    const uint32_t data = vm_read32(obj + 0x14);
    if (!gptr(data)) return;
    const int32_t levels = (int32_t)vm_read32(data + 0x40);
    const float per = rdf(data + 0x38);
    if (levels <= 0 || levels > 1000 || !(per > 0.0f && per < 10000.0f)) return;
    double full = (double)levels * per;
    const uint32_t bits = vm_read32(kGBatteryBits);   /* the recompute adds 15 per set bit itself */
    full += 15.0 * (((bits & 0x20) ? 0 : 1) + ((bits & 0x40) ? 0 : 1));
    if (full > ctx->fpr[1]) ctx->fpr[1] = full;
}

/* UpdateGravity: with Glide fall speed, the gravity the game has just set for Cole's glide (fall
 * state Float only) is scaled: he sinks 2x/4x/8x slower while R1 is held. Other fall states and
 * every other character keep the game's value; UpdateGravity sets it again on every air frame and
 * at every fall state change, so nothing is left over when the glide ends or the cheat goes off. */
uint32_t s_cole_a;   /* PS3_CHEATS_PROBE: Cole's jump/fall controller, seen in UpdateGravity */
void hook_update_gravity(struct ppu_context* ctx, ppu_hook_body body)
{
    const uint32_t a = (uint32_t)ctx->gpr[3];
    ppu_hook_call(ctx, body);
    if (!gptr(a)) return;
    const uint32_t c = player();
    if (!c || vm_read32(a + kAOwner) != c) return;
    s_cole_a = a;
    const int k = g_glide.load(std::memory_order_relaxed);
    if (k <= 0 || k >= (int)(sizeof kGlideScale / sizeof kGlideScale[0])) return;
    if (vm_read32(a + kAFallState) != kFallFloat) return;
    float_seen();
    const float g = rdf(a + kAGravityZ);
    if (g < 0.0f) {
        wrf(a + kAGravityZ, g * kGlideScale[k]);
        if (s_probe && s_glided.fetch_add(1, std::memory_order_relaxed) % 120 == 0)
            fprintf(stderr, "[cheats] glide: gravity %g -> %g\n", g, rdf(a + kAGravityZ));
    }
}

/* PS3_CHEATS_PROBE (tests), from Cole's update every frame: one line per glide -- how long it
 * lasted, how much height he lost (position +0x1568, ~cm) and the gravity it ran with. */
constexpr uint32_t kPosZ = 0x1568;
void glide_probe(uint32_t c)
{
    static bool was;
    static double t0;
    static float z0, g0;
    const uint32_t a = s_cole_a;
    const bool in_float = gptr(a) && vm_read32(a + kAOwner) == c && vm_read32(a + kAFallState) == kFallFloat;
    if (in_float && !was) { t0 = now_s(); z0 = rdf(c + kPosZ); g0 = rdf(a + kAGravityZ); }
    if (!in_float && was) {
        const double dt = now_s() - t0;
        const float dz = z0 - rdf(c + kPosZ);
        fprintf(stderr, "[cheats] glide probe: %.2f s, lost %.0f height (%.0f/s), gravity %g, setting %d\n",
                dt, (double)dz, dt > 0.0 ? dz / dt : 0.0, (double)g0, g_glide.load());
    }
    was = in_float;
}

/* ---- karma rank (2026-11-11; NOTES.md "Karma rank") ------------------------------------------------
 * The rank of a karma value as the game's 0x0012D0F4 finds it: the first of its 7 ranges that holds it,
 * else Neutral. A pick from the menu sets karma to the middle of that rank through the game's own SetKarma
 * once the menu is closed, if Cole's rank is not that one already (krank_tick, from Cole's update). */
constexpr int kRanks = 7, kRankNeutral = 3;
const char* const kRankName[kRanks] = { "Infamous", "Outlaw", "Thug", "Neutral", "Guardian", "Champion", "Hero" };
constexpr float kRankKarma[kRanks] = { -2850.0f, -1750.0f, -500.0f, 0.0f, 500.0f, 1750.0f, 2850.0f };   /* inside each */
int rank_of(float k)
{
    for (int i = 0; i < kRanks; i++)
        if (rdf(kKarmaRanks + 8u * i) <= k && rdf(kKarmaRanks + 8u * i + 4u) >= k) return i;
    return kRankNeutral;
}

void krank_tick(struct ppu_context* ctx, uint32_t c)
{
    g_krank_pending.store(0, std::memory_order_relaxed);
    const int want = g_krank_want.load(std::memory_order_relaxed);
    const float before = rdf(kKarma);
    const int now = rank_of(before);
    char msg[160];
    if (c != s_krank_cole.load(std::memory_order_relaxed)) {
        snprintf(msg, sizeof msg, "Karma rank: not changed (another game was loaded since the pick)");
    } else if (want < 0 || want >= kRanks || want == now) {
        snprintf(msg, sizeof msg, "Karma rank: already %s (karma %.0f)", kRankName[now], (double)before);
    } else {
        call_game(ctx, func_0012F6E0, [&](struct ppu_context* x) {           /* SetKarma(G, karma, reason -1) */
            x->gpr[3] = kG; x->gpr[5] = (uint64_t)(int64_t)-1; x->fpr[1] = (double)kRankKarma[want]; });
        const float after = rdf(kKarma);
        snprintf(msg, sizeof msg, "Karma rank: %s (%.0f) -> %s (%.0f)", kRankName[now], (double)before,
                 kRankName[rank_of(after)], (double)after);
    }
    fprintf(stderr, "[cheats] %s\n", msg);
    ps3_cheats_notice(msg, 4.0);
    hooks_update();
}

/* ---- Unlock all powers (2026-11-12, v2 after a test: on = everything, off = nothing taken; NOT run) ------
 * On: every power word 0..95 is made owned -- bits 1|2|4 set, the missions' forced-off bit 0x10 cleared (the
 * forced-on bit 8 and the "new" mark 0x20 are left) -- through the game's SetPowerState 0x001307C4, so the
 * Powers menu, the power wheel and the slots follow (it re-checks the 16 slots: an empty one takes a usable
 * power). At most kPwPerFrame calls a frame. Every second while on it does it again for any word the story or a
 * mission changed back (the story's recompute 0x00393E00 rebuilds the bits it controls at each story step).
 * The karma checks are bypassed while it is on (hook_power_word / hook_power_karma_ok below, the slots of
 * "Karma powers of both sides"). Off: nothing more is done; nothing is taken away. Not the Pincer Bolt until its
 * mission made it owned (#102, at hook_set_power). */
constexpr int kPwPerFrame = 8;
constexpr double kPwRescanSecs = 1.0;
double s_pw_next;                                   /* guest thread only, from here on */
long long s_pw_regiven;

/* One of Cole's skills by its class (0x0030EFF0 on his skill list), the registers put back after. The hero-powers skill is
 * class 406: its definitions +0x91C + 4p (t:powerdump; run m26 found 45 of the 96 defined there). */
uint32_t find_skill(struct ppu_context* ctx, uint32_t c, uint32_t cls)
{
    const uint32_t mgr = vm_read32(c + kColeSkills);
    if (!gptr(mgr)) return 0;
    const ppu_context saved = *ctx;      /* (in place, never on a copy: the runtime keeps the context of the last indirect call) */
    ctx->gpr[3] = mgr;
    ctx->gpr[4] = cls;
    ppu_hook_call(ctx, func_0030EFF0);
    const uint32_t s = (uint32_t)ctx->gpr[3];
    *ctx = saved;
    return gptr(s) ? s : 0;
}
uint32_t hero_powers(struct ppu_context* ctx, uint32_t c) { return find_skill(ctx, c, kSkillHeroPowers); }

/* One power's word, through the game's SetPowerState (it may add 0x20, "new"). SetPowerState compares with the
 * word as the getter shows it; if that makes it skip the change (the karma getter hid a bit the cheat sets), the
 * stored word is set as asked. */
void set_power(struct ppu_context* ctx, int p, uint32_t word)
{
    const uint32_t a = kPowerWords + 4u * (uint32_t)p;
    call_game(ctx, func_001307C4, [&](struct ppu_context* x) {
        x->gpr[3] = kG; x->gpr[4] = (uint64_t)(int64_t)p; x->gpr[5] = word; });
    if ((vm_read32(a) & ~0x20u) != (word & ~0x20u)) vm_write32(a, word);
}

void power_tick(struct ppu_context* ctx, uint32_t c)
{
    (void)c;
    if (s_pw_slots.exchange(0))                     /* karma bypass switched: the game's slot check once */
        call_game(ctx, func_00130228, [&](struct ppu_context* x) { x->gpr[3] = kG; });
    if (!g_pw.load()) { hooks_update(); return; }   /* off: nothing to do (Cole's update hook off if unused) */
    const double t = now_s();
    if (!s_pw_kick.exchange(0) && t < s_pw_next) return;
    s_pw_next = t + kPwRescanSecs;
    int budget = kPwPerFrame, owned = 0, gave = 0;
    bool more = false;
    for (int p = 0; p < kNPowers; p++) {
        const uint32_t cur = vm_read32(kPowerWords + 4u * (uint32_t)p);
        if (p == kPwPincer && !(cur & kPwMark) && (cur & 7u) != 7u) continue;   /* its mission first (below) */
        const uint32_t nw = ((cur | 7u) & ~0x10u) | kPwMark;       /* #102: the mark keeps it (hook_set_power) */
        if (nw == cur) { owned++; continue; }
        if ((nw & ~kPwMark) == cur) {                                /* owned already: only the mark, no game call */
            vm_write32(kPowerWords + 4u * (uint32_t)p, nw);
            owned++;
            continue;
        }
        if (budget <= 0) { more = true; continue; }
        budget--;
        if (s_pw_given.load() >= kNPowers) s_pw_regiven++;   /* all given once already: the game took it back */
        set_power(ctx, p, nw);
        const uint32_t w = vm_read32(kPowerWords + 4u * (uint32_t)p);
        owned += (w & 7u) == 7u && !(w & 0x10u);
        gave++;
    }
    if (more) s_pw_next = 0.0;                      /* the rest next frame */
    s_pw_owned.store(owned);
    if (gave) {
        s_pw_given.fetch_add(gave);
        fprintf(stderr, "[cheats] powers: %d made owned this frame, %d of %d owned%s (%lld given again since on)\n",
                gave, owned, kNPowers, more ? ", more next frame" : "", s_pw_regiven);
    }
}

/* Karma powers of both sides: the getter and the karma check answer as the game itself does once both endings
 * are done (their bypass: G+0x8F0 > 34 with the trophy flags 5 and 6, [0x00B03BC0]+0x35/+0x36): the stored word
 * as it is / 1. Read-only: nothing is written; off = the karma rules again. On with Unlock all powers too. */
bool karma_bypass()
{
    return g_pw_both.load(std::memory_order_relaxed) || g_pw.load(std::memory_order_relaxed);
}
void hook_power_word(struct ppu_context* ctx, ppu_hook_body body)      /* 0x0012D18C(r3 G, r4 power) */
{
    const uint32_t g = (uint32_t)ctx->gpr[3];
    const int32_t p = (int32_t)ctx->gpr[4];
    ppu_hook_call(ctx, body);
    if (karma_bypass() && g == kG && p >= 0 && p < kNPowers)
        ctx->gpr[3] = (uint64_t)(int64_t)(int32_t)vm_read32(kPowerWords + 4u * (uint32_t)p);
}
void hook_power_karma_ok(struct ppu_context* ctx, ppu_hook_body body)  /* 0x0012D6C8(r3 G, r4 power) */
{
    ppu_hook_call(ctx, body);
    if (karma_bypass()) ctx->gpr[3] = 1;
}

/* Unlock all powers survives saves (GitHub #102, 2026-12-01). The story's recompute 0x00393E00 runs at every story
 * step and when a save loads (0x00394818 from Cole's first update, 0x00378994) and calls SetPowerState(G, p,
 * (word & ~story mask) | story bits) for all 96: it took the 1 bit back from every power the story has not given
 * yet, so the powers locked again (after a reload: the cheat is off then), and with the cheat on its rescan gave
 * them back a second later, through SetPowerState again: "new" marks, and the slot check 0x00130228 swapped the
 * equipped powers out and back. Now each word the cheat gives carries kPwMark (a bit the game never uses; the
 * save keeps the words as they are), and this hook keeps such a word owned whatever a caller asks: bits 1|2|4 and
 * the mark stay; a request that would change nothing else is not run at all (no "new" mark, no slot check, no
 * event), even when the karma getter hides the 1 bit. The 0x20 "new" mark and the missions' 8 / 0x10 bits still
 * follow the caller (the Powers menu clears "new"; while the cheat is on 0x10 is cleared as its rescan does).
 *
 * The Pincer Bolt (power 1, text key e_powerk_burstbolt; GitHub #102, 2026-12-04) is left to its mission. The
 * story mission "Evolution" (msn_trainer_powers_macro; story nodes lock_burst_bolt / unlock_burst_bolt) gives it
 * the 1 bit, then asks for 6 Takedown stunts: the scripts' stunt native 0x00058D64 shows the count only while the
 * requirement bit 2 is off, and sets bit 2 at the count through 0x00130B54 -- with bit 2 there already, that is
 * no change, so SetPowerState sends no event 78 and the mission waits for ever. Its next step is "buy and equip it
 * in the Powers menu", which needs bit 4 to come on by the purchase. So the cheat does not give it until the game
 * has made it owned itself (the player bought it in that mission); then it is marked and kept as any other. A word
 * the cheat marked before that (an older build, or a save from before the mission) is released when the game asks
 * for it without the 1 bit (the story's recompute at a load or a story step: the story has not given it yet): the
 * mark and the cheat's bits 2 and 4 go, so the mission finds it as the game left it. */
std::atomic<long long> s_pw_kept{0}, s_pw_kept_calls{0};
void hook_set_power(struct ppu_context* ctx, ppu_hook_body body)       /* 0x001307C4(r3 G, r4 power, r5 word) */
{
    const uint32_t g = (uint32_t)ctx->gpr[3];
    const int32_t p = (int32_t)ctx->gpr[4];
    if (g != kG || p < 0 || p >= kNPowers) { ppu_hook_call(ctx, body); return; }
    const uint32_t a = kPowerWords + 4u * (uint32_t)p;
    const uint32_t stored = vm_read32(a);
    const bool on = g_pw.load(std::memory_order_relaxed) != 0;
    const uint32_t asked = (uint32_t)ctx->gpr[5];
    if (p == kPwPincer && !(stored & kPwMark)) { ppu_hook_call(ctx, body); return; }   /* the game's own, also on */
    if (p == kPwPincer && !(asked & 1u)) {                          /* the story has not given it: released */
        ctx->gpr[5] = asked & ~(kPwMark | 6u);
        ppu_hook_call(ctx, body);
        if (vm_read32(a) & kPwMark) vm_write32(a, asked & ~(kPwMark | 6u));
        fprintf(stderr, "[cheats] powers: Pincer Bolt released for its mission (word %08X -> %08X)\n", stored,
                vm_read32(a));
        return;
    }
    if (!(stored & kPwMark) && !on) { ppu_hook_call(ctx, body); return; }
    uint32_t nw = asked | 7u | kPwMark;
    if (on) nw &= ~0x10u;
    if (nw != asked) s_pw_kept_calls.fetch_add(1, std::memory_order_relaxed);
    if (nw == stored) { ctx->gpr[3] = stored; return; }              /* nothing changes: the game's call skipped */
    ctx->gpr[5] = nw;
    ppu_hook_call(ctx, body);
    const uint32_t w = vm_read32(a);
    if ((w & ~0x20u) != (nw & ~0x20u)) vm_write32(a, nw | (w & 0x20u));   /* the getter hid a bit: as asked */
    if ((stored & 1u) && !(nw & 0x20u) && (vm_read32(a) & 0x20u))
        vm_write32(a, vm_read32(a) & ~0x20u);                        /* it was owned already: not "new" again */
    if ((stored & 7u) != 7u && (asked & 7u) != 7u) s_pw_kept.fetch_add(1, std::memory_order_relaxed);
}

/* All karmic boosts (GitHub #85, 2026-12-01; bungholio's RPCS3 patch for BCUS98125 1.00 "All 6 Karmic Boosts Are
 * Active At The Same Time": 0x00125000 = li r3,1, the shared return of the same function there, 0x00124F54).
 * 0x0012D5A8(r3 G, r4 boost 0..5) = "this karmic boost is active": none in the game states 5 and 8 ([0x009A337C]
 * +0x58, 0x0009DB38), else by Cole's karma rank (0x0012D4F0, 0 Infamous .. 3 Neutral .. 6 Hero): boost 0 at Thug
 * or worse, 2 at Outlaw or worse, 1 at Infamous, 4 at Guardian or better, 3 at Champion or better, 5 at Hero.
 * Callers: 0x0010A6C8 (boost 0), 0x004707E8 (1), 0x0015C844 (3), 0x0020A618 (4) and the scripts' native 0x0004FA9C
 * (any). On: every boost 0..5 answers 1, as the patch makes it; the game's states 5 / 8 keep their 0 (the patch
 * answers 1 there too). Read-only: nothing is written or saved. */
constexpr uint32_t kFnKarmicBoost = 0x0012D5A8, kGameState = 0x009A337C;
constexpr int kBoosts = 6;
std::atomic<int> g_kboost{0};
std::atomic<long long> s_kb_calls[kBoosts], s_kb_forced[kBoosts];
void hook_karmic_boost(struct ppu_context* ctx, ppu_hook_body body)    /* 0x0012D5A8(r3 G, r4 boost) */
{
    const int32_t k = (int32_t)ctx->gpr[4];
    ppu_hook_call(ctx, body);
    if (k < 0 || k >= kBoosts) return;
    s_kb_calls[k].fetch_add(1, std::memory_order_relaxed);
    if (!g_kboost.load(std::memory_order_relaxed) || (ctx->gpr[3] & 0xFFu)) return;
    const uint32_t st = vm_read32(kGameState);
    if (gptr(st)) { const uint32_t s = vm_read32(st + 0x58); if (s == 5u || s == 8u) return; }
    ctx->gpr[3] = 1;
    s_kb_forced[k].fetch_add(1, std::memory_order_relaxed);
}

/* t:pwstrip=1 (tests, #102): every power's SetPowerState as the story's recompute calls it for a power the story
 * has not given ((getter & ~1), the 0x00393E00 call), with the 16 slots and the words before and after: kept powers
 * stay owned, no new "new" marks, the slots as they were. */
void power_strip_test(struct ppu_context* ctx)
{
    uint32_t w0[kNPowers], s0[16];
    for (int p = 0; p < kNPowers; p++) w0[p] = vm_read32(kPowerWords + 4u * (uint32_t)p);
    for (int i = 0; i < 16; i++) s0[i] = vm_read32(kG + 0x1C0 + 4u * (uint32_t)i);
    int owned0 = 0, owned1 = 0, marked = 0, newmarks = 0, changed = 0, slots = 0, tried = 0;
    for (int p = 0; p < kNPowers; p++) {
        if (!(w0[p] & kPwMark)) continue;                           /* the cheat's powers only */
        tried++;
        call_game(ctx, func_001307C4, [&](struct ppu_context* x) {
            x->gpr[3] = kG; x->gpr[4] = (uint64_t)p; x->gpr[5] = w0[p] & ~kPwMark & ~1u; });
    }
    for (int p = 0; p < kNPowers; p++) {
        const uint32_t w1 = vm_read32(kPowerWords + 4u * (uint32_t)p);
        owned0 += (w0[p] & 7u) == 7u;
        owned1 += (w1 & 7u) == 7u;
        marked += (w1 & kPwMark) != 0;
        newmarks += !(w0[p] & 0x20u) && (w1 & 0x20u);
        changed += w0[p] != w1;
    }
    for (int i = 0; i < 16; i++) slots += vm_read32(kG + 0x1C0 + 4u * (uint32_t)i) != s0[i];
    fprintf(stderr, "[cheats] pwstrip: %d marked powers asked to lose the 1 bit: owned %d -> %d, marked %d, words "
            "changed %d, new marks %d, slots changed %d (Unlock all powers %s)\n", tried, owned0, owned1, marked,
            changed, newmarks, slots, g_pw.load() ? "on" : "off");
}

/* t:powerdump=1 (tests): each power the skill defines, with its word and the karma rank it needs, and the first
 * words of its definition (to tell the powers apart in a run: their names live in the game's data). */
void power_dump(struct ppu_context* ctx, uint32_t c)
{
    const uint32_t skill = hero_powers(ctx, c);
    fprintf(stderr, "[cheats] powerdump: Cole %08X skill %08X\n", c, skill);
    for (int p = 0; skill && p < kNPowers; p++) {
        const uint32_t def = vm_read32(skill + kSkillPowerDefs + 4u * p);
        const int32_t req = (int32_t)vm_read32(kPowerKarmaReq + 4u * p);
        char words[200] = "";
        size_t n = 0;
        for (uint32_t o = 0; gptr(def) && o < 0x30 && n < sizeof words - 10; o += 4)
            n += (size_t)snprintf(words + n, sizeof words - n, " %08X", vm_read32(def + o));
        fprintf(stderr, "[cheats] powerdump %02X: word %08X karma %s def %08X%s\n", p, vm_read32(kPowerWords + 4u * p),
                req >= 0 && req < kRanks ? kRankName[req] : "?", def, words);
    }
}

/* ---- L_'s RPCS3 patches, re-made as hooks (2026-11-11; NOTES.md "L_'s patches") ----------------------
 * Black lightning: L_'s patch turns the `bl SubmitDraws` at 0x002CFA3C (the electric arc renderer
 * 0x002CF8F0) into a call of his code cave, which checks [[r3+0x14]+0x11C] == 0, [0x00A80104] != 0,
 * G = Resolve([0x00A80104]) != 0 and [G+0x60] > 0, and then calls SubmitDraws with r5 = [G+0x60],
 * r6 = [G+0x5C], r7 = [0x00A80104] (r3, r4, r8, r9 as they were), else with every register as it was: the
 * arc is drawn with the variants of the shader the level names as EVIL_LIGHTNING_SHADER instead of its own.
 * Here: the hook on SubmitDraws does the same for that call site only (lr), before the game's body; the
 * Resolve call runs on a copy of the registers (the cave's own call clobbered the volatile ones, which
 * SubmitDraws does not read), so any guest thread may run it. */
/* PS3_ARC_PROBE=1 (research, 2026-11-23: per-karma arc colours): for the first arc definitions drawn at the arc
 * site, one dump each of the definition, the particle object and its variant objects ([arc-probe] lines). */
int s_arc_probe = 0;
uint32_t s_arc_skip = 0;
const char* s_arc_poke_file = nullptr;   /* PS3_ARC_POKE_FILE (research): "<def offset>=<float>" or "=0x<u32>" lines,
                                          * read again every second, written into every arc definition drawn */
extern ps3_cheat s_krank;
void arccol_write(uint32_t ea, const uint8_t* src, uint32_t len);
int apply_krank(ps3_cheat* c);
void arc_poke(struct ppu_context* ctx)
{
    static std::mutex mu; static std::vector<std::pair<uint32_t, uint32_t>> pk; static double next;
    std::unique_lock<std::mutex> lk(mu, std::try_to_lock);
    if (!lk.owns_lock()) return;
    const double now = now_s();
    if (now >= next) {
        next = now + 1.0;
        std::vector<std::pair<uint32_t, uint32_t>> n;
        if (FILE* f = fopen(s_arc_poke_file, "r")) {
            char line[128];
            while (fgets(line, sizeof line, f)) {
                if (!strncmp(line, "krank=", 6)) { n.push_back({ 0xFFFFFFFFu, (uint32_t)atoi(line + 6) }); continue; }
                if (!strncmp(line, "texcol=", 7)) {   /* texcol=<rsx offset>,<bytes>,<rgb565>: every DXT5 block's endpoints */
                    char* y; const uint32_t off = (uint32_t)strtoul(line + 7, &y, 16), len = (uint32_t)strtoul(y + 1, &y, 16);
                    const uint32_t c = (uint32_t)strtoul(y + 1, nullptr, 16);
                    if (vm_base && off < 0x0F000000u && len <= (1u << 20)) {
                        std::vector<uint8_t> b(vm_base + 0xC0000000u + off, vm_base + 0xC0000000u + off + len);
                        for (uint32_t i = 8; i + 4 <= len; i += 16) { b[i] = b[i + 2] = (uint8_t)c; b[i + 1] = b[i + 3] = (uint8_t)(c >> 8); }
                        arccol_write(0xC0000000u + off, b.data(), len);
                    }
                    continue;
                }
                char* x; const uint32_t o = (uint32_t)strtoul(line, &x, 16);
                if (*x != '=' || o >= 0x240) continue;
                uint32_t u;
                if (x[1] == '0' && (x[2] == 'x' || x[2] == 'X')) u = (uint32_t)strtoul(x + 3, nullptr, 16);
                else { const float v = (float)atof(x + 1); memcpy(&u, &v, 4); }
                n.push_back({ o, u });
            }
            fclose(f);
        }
        for (auto& v : n) if (v.first == 0xFFFFFFFFu) {   /* krank=<choice>: the Karma rank cheat, now */
            static int last = -1;
            if ((int)v.second != last) { last = (int)v.second; s_krank.value = last; fprintf(stderr, "[arc-poke] karma rank choice %d: %d\n", last, apply_krank(&s_krank)); }
        }
        if (n != pk) { pk.swap(n); fprintf(stderr, "[arc-poke] %zu value(s) from %s\n", pk.size(), s_arc_poke_file); }
    }
    const uint32_t obj = (uint32_t)ctx->gpr[3], def = gptr(obj) ? vm_read32(obj + 0x14) : 0;
    if (gptr(def)) for (auto& v : pk) if (v.first < 0x240) vm_write32(def + v.first, v.second);
}
void arc_probe_dump(const char* what, uint32_t a, uint32_t bytes)
{
    if (!gptr(a)) { fprintf(stderr, "[arc-probe] %s %08X: not a pointer\n", what, a); return; }
    for (uint32_t o = 0; o < bytes; o += 32) {
        char line[200]; size_t n = 0;
        for (uint32_t w = 0; w < 32; w += 4) n += (size_t)snprintf(line + n, sizeof line - n, " %08X", vm_read32(a + o + w));
        fprintf(stderr, "[arc-probe] %s %08X +%03X:%s\n", what, a, o, line);
    }
}
void arc_probe(struct ppu_context* ctx)
{
    static std::mutex mu;
    static uint64_t seen[40]; static int n_seen;
    std::lock_guard<std::mutex> g(mu);
    const uint32_t obj = (uint32_t)ctx->gpr[3], def = gptr(obj) ? vm_read32(obj + 0x14) : 0, lr = (uint32_t)ctx->lr;
    const uint64_t key = (uint64_t)lr << 32 | def;
    for (int i = 0; i < n_seen; i++) if (seen[i] == key) return;
    if (n_seen >= 40) return;
    seen[n_seen++] = key;
    fprintf(stderr, "[arc-probe] caller lr %08X\n", lr);
    const uint32_t n = (uint32_t)ctx->gpr[5], ids = (uint32_t)ctx->gpr[6], ref = (uint32_t)ctx->gpr[7];
    fprintf(stderr, "[arc-probe] arc #%d: obj %08X def %08X flag %08X ctx %08X n %u ids %08X ref %08X r8 %08X r9 %08X karma %08X evil-ref %08X\n",
            n_seen, obj, def, gptr(def) ? vm_read32(def + kDefNoSwap) : 0xFFFFFFFFu, (uint32_t)ctx->gpr[4], n, ids, ref,
            (uint32_t)ctx->gpr[8], (uint32_t)ctx->gpr[9], vm_read32(0x00A64E40u), vm_read32(kEvilShaderRef));
    arc_probe_dump("def", def, 0x240);
    arc_probe_dump("obj", obj, 0x100);
    arc_probe_dump("ref", ref, 0x80);
    if (gptr(ref)) {   /* the shader's texture (RSX local, DXT): its first level to %TEMP%rc_tex_<offset>.bin */
        const uint32_t off = vm_read32(ref + 0x38), fmt = vm_read32(ref + 0x3C), wh = vm_read32(ref + 0x50);
        const uint32_t w = wh >> 16, h = wh & 0xFFFF, f = (fmt >> 8) & 0x9F;
        const uint32_t bytes = ((w + 3) / 4) * ((h + 3) / 4) * (f == 0x86 ? 8u : 16u);
        static uint32_t done[16]; static int nd; bool had = false;
        for (int i = 0; i < nd; i++) had |= done[i] == off;
        if (!had && nd < 16 && (fmt & 3) == 1 && w && h && bytes <= (1u << 20) && vm_base) {
            done[nd++] = off;
            char path[512]; const char* t = getenv("TEMP");
            snprintf(path, sizeof path, "%s/arc_tex_%08X_%ux%u_%02X.bin", t ? t : ".", off, w, h, f);
            if (FILE* fp = fopen(path, "wb")) { fwrite(vm_base + 0xC0000000u + off, 1, bytes, fp); fclose(fp); }
            fprintf(stderr, "[arc-probe] texture %08X %ux%u format %02X mips %u -> %s\n", off, w, h, f, (fmt >> 16) & 0xFF, path);
        }
    }
    for (uint32_t i = 0; i < n && i < 4 && gptr(ids); i++) {
        const uint32_t id = vm_read32(ids + 4 * i);
        char w[16]; snprintf(w, sizeof w, "id%u", i);
        arc_probe_dump(w, id, 0x80);
    }
}
/* ---- [arccol] Lightning colours (the Cheats page; 2026-11-23) ---------------------------------------------
 * Cole's arcs (the arc renderer's SubmitDraws, lr kLrArcSite) are a texture times a per-vertex colour:
 *   - the texture is the arc shader's: its RSX texture descriptor sits in the shader object (r7) at +0x38
 *     (offset, format, ..., +0x50 width << 16 | height); Cole's bolt is a 256x32 DXT5 in RSX local memory,
 *     blue with a white streak along its middle, the bolt's shape in its alpha;
 *   - the colour is the arc definition's 8 RGBA8 keys at def+0x1F0 (key 0 while it flies; Cole's bolt: a dark
 *     blue 3F3F7CEE, the rest white).
 * Two colours, for every piece of Cole's electricity at once (both karma sides: the game switches the bolt's
 * shader and textures with karma, blue for good, orange-red for evil): the ARC (each texture's white part) and the
 * OUTLINE (its coloured part: the glow around the arc, the electricity on his arms). Every electricity texture
 * (kArcList; the arc site's own) is recoloured in place: each DXT colour endpoint keeps its brightness, its white
 * part becomes the arc colour and its coloured part the outline colour ("the game's own" keeps that part's own
 * colour); the alpha (the shape) is left alone. The arc definitions' keys go grey (the key's brightness) so they
 * no longer tint it blue. The originals are kept and written back for the game's own. Writes are bracketed by
 * g_vm_host_io_hook so the renderer uploads the texture
 * again. Only DXT3/DXT5 textures in RSX local memory are changed. Log: [arccol] lines. */
extern "C" { extern void (*g_vm_host_io_hook)(uint32_t ea, uint32_t len, int end); }
/* (2026-11-24, request: more colours, exact colours) The first twelve keep their places (a saved choice is its index);
 * the new ones follow, the last is Custom (the hue sliders). The colours are pure where their name is: the game
 * draws the arcs additively and very bright, so a red's small green and blue (0.08, 0.04 before) added up to a
 * pink-white core where arcs overlap. */
const char* const kArcColChoices[] = { "The game's own", "White", "Red", "Orange", "Yellow", "Gold", "Green",
                                       "Cyan", "Blue", "Purple", "Pink", "None (invisible)",
                                       "Crimson", "Lime", "Teal", "Sky blue", "Indigo", "Magenta", "Custom (hue below)",
                                       "Black" };
constexpr int kArcColN = (int)(sizeof kArcColChoices / sizeof kArcColChoices[0]);
/* The outline's list: the same colours, its first entry following the lightning colour (arccol_tex) */
const char* const kArcOutChoices[] = { "Same as lightning colour", "White", "Red", "Orange", "Yellow", "Gold", "Green",
                                       "Cyan", "Blue", "Purple", "Pink", "None (invisible)",
                                       "Crimson", "Lime", "Teal", "Sky blue", "Indigo", "Magenta", "Custom (hue below)",
                                       "Black" };
static_assert(sizeof kArcOutChoices / sizeof kArcOutChoices[0] == (size_t)kArcColN, "one outline entry per colour");
/* Black (2026-11-24, after Custom so saved choices keep their index; request: "black lightning shouldn't be there
 * since we did this mod"): as the arc's colour it also draws the arcs with the game's evil-lightning shader
 * (L_'s Black Lightning patch, hook_arc_draw), the only way they come out black: the game adds them as light,
 * where a black colour is no light at all. As the outline's colour it is simply none. */
constexpr int kArcColCustom = 18, kArcColBlack = 19;
static_assert(kArcColBlack == kArcColN - 1, "Black is the last choice, Custom the one before it");
const float kArcCol[kArcColN][3] = { {0, 0, 0}, {1, 1, 1}, {1, 0, 0}, {1, 0.4f, 0}, {1, 0.9f, 0},
                                     {1, 0.7f, 0.12f}, {0, 1, 0.08f}, {0, 1, 1}, {0.04f, 0.22f, 1},
                                     {0.6f, 0, 1}, {1, 0.22f, 0.7f}, {0, 0, 0},
                                     {0.85f, 0, 0.12f}, {0.6f, 1, 0}, {0, 0.85f, 0.6f}, {0.3f, 0.7f, 1}, {0.3f, 0, 1},
                                     {1, 0, 1}, {1, 1, 1}, {0, 0, 0} };
std::atomic<int> g_arccol_hue[2] = { {200}, {200} };   /* Custom: the arc's and the outline's hue (degrees) */
/* A choice's colour; Custom is its part's hue at full saturation. `part`: 0 the arc, 1 the outline. */
const float* arccol_rgb(int idx, int part, float* buf)
{
    if (idx != kArcColCustom) return kArcCol[idx];
    const float h = (float)(g_arccol_hue[part].load(std::memory_order_relaxed) % 360) / 60.0f;
    const float x = 1.0f - std::fabs(std::fmod(h, 2.0f) - 1.0f);
    const int s = (int)h;
    const float t[6][3] = { {1, x, 0}, {x, 1, 0}, {0, 1, x}, {0, x, 1}, {x, 0, 1}, {1, 0, x} };
    for (int k = 0; k < 3; k++) buf[k] = t[s < 0 ? 0 : s > 5 ? 5 : s][k];
    return buf;
}
std::atomic<int> g_arccol[2];             /* the arc (the white part), the outline (choice index; 0 = the game's own) */
std::atomic<int> s_arccol_gen{1};         /* bumped by a change: every texture is looked at again */
/* The electricity the port draws itself (first person's hands, the guns: libs/game/pc_guns_fx.c) goes with it: the outline's colour,
 * else the arc's, else the game's own side: 0x0012D53C, good keeps our blue, infamous is red-orange; neutral: the side he was on last. */
void arc_tint_tick()
{
    const int in = g_arccol[0].load(std::memory_order_relaxed), out = g_arccol[1].load(std::memory_order_relaxed);
    float buf[3]; const float* t = nullptr;
    static const float evil[3] = { 1.0f, 0.26f, 0.07f }, black[3] = { 0.42f, 0.03f, 0.10f };
    const auto seen = [](int k) { return k > 0 && k != 11 && k != kArcColBlack; };
    if (seen(out)) t = arccol_rgb(out, 1, buf);
    else if (seen(in)) t = arccol_rgb(in, 0, buf);
    else if (in == kArcColBlack || out == kArcColBlack) t = black;
    else if (in || out) t = kArcCol[11];                 /* invisible */
    else {
        const uint32_t table = vm_read32(0x009A335Cu); const int r = rank_of(rdf(kKarma));      /* (as 0x0012D4F8 reads it) */
        const uint32_t side = table >= 0x10000u && table < 0x02000000u ? vm_read32(table + 0x210u + 4u * (uint32_t)r) : 2u;
        if (side == 0u || (side == 1u && !vm_read32(kG + 0x2Cu))) t = evil;
    }
    uint32_t v = 0;
    if (t) { v = 0x01000000u; for (int k = 0; k < 3; k++) v |= (uint32_t)(t[k] * 255.0f + 0.5f) << (16 - 8 * k); }
    if (v != g_pc_gfx_tint) { g_pc_gfx_tint = v; fprintf(stderr, "[guns] own electricity: %s %06X\n", v ? "colour" : "blue", v & 0xFFFFFFu); }
}
struct ArcTex { uint32_t ea = 0, len = 0; std::vector<uint8_t> orig, put; int in = 0, out = 0, gen = 0; double when = 0; };
struct ArcDef { uint32_t def = 0; uint32_t keys[8] = {}, put[8] = {}; bool grey = false; uint64_t used = 0; };
/* Cole's power particles (2026-11-24, a memscan hook at 0x2C7C8C in a powers run): the fight-effect emitters (SPU
 * module 201, kicked by 0x2C7C8C with r5 = definition + 0x10) colour each particle from four RGBA8 key tracks of
 * their 3B7 definition, 4 (time, colour) keys 8 bytes apart: +0x144 evil, +0x164 its second colour, +0x184 good
 * (Cole's 6690FF / 7DA9FF), +0x1A4 its second colour (white: the white core). Byte +0x261 = 1 marks the
 * karma-coloured ones: every definition with the orange/blue pair had it, a shop sign's light-blue one did not.
 * These definitions load with the power, so a scan before firing never saw them. Painted green live, the bolt's
 * impact burst came out green, flare, sparks and its light included. The first colours take the outline's
 * colour, the second ones the lightning colour (as the arc: halo and core); alpha stays the game's. */
constexpr uint32_t kFnFxKick = 0x002C7C8C;
struct FxDef { uint32_t def = 0, type = 0; uint32_t orig[16] = {}, put[16] = {}; int gen = 0, tell = 0; bool on = false, plain = false; uint64_t used = 0; };
std::mutex s_arccol_mu;
std::vector<ArcTex> s_arccol_tex;
std::vector<ArcDef> s_arccol_def;
std::vector<FxDef> s_arccol_fx;
/* The three lists are keyed by the game's addresses, and every load brings others. A full one gives the place of the
 * entry nobody drew for the longest time away: first its own bytes go back, where ours still are. */
uint64_t s_arccol_use;
template <class T> T* arccol_place(std::vector<T>& v, size_t most, void (*back)(T&))
{
    if (v.size() < most) { v.emplace_back(); return &v.back(); }
    T* t = &v[0];
    for (T& x : v) if (x.used < t->used) t = &x;
    back(*t);
    *t = T();
    return t;
}
/* Every electricity texture of the game's i2.core.xpps (the "Mixed Electricity" mod's two lists, the blue (good)
 * and the red (evil) set: Cole's arms and hands, the bolt, its beam): file offset, size, levels. They sit in RSX
 * local memory at file offset - kArcListDelta (the main bolt: 06544960 -> 032B2100); the list is used only once an
 * arc shader has named one of them there (another build of the game: the arc site's textures only). */
struct ArcList { uint32_t file, w, h, mips; };
const ArcList kArcList[] = {
    { 0x04EB6560, 256, 256, 9 }, { 0x04EE1060, 256, 256, 9 }, { 0x0505B9E0, 256, 256, 9 }, { 0x061C8B60, 512, 32, 10 },
    { 0x06209460, 256, 64, 9 },  { 0x0653C6E0, 256, 32, 9 },  { 0x0653F260, 256, 32, 9 },  { 0x06544960, 256, 32, 9 },
    { 0x04E8BA60, 256, 256, 9 }, { 0x04ECBAE0, 256, 256, 9 }, { 0x05046460, 256, 256, 9 }, { 0x061CE1E0, 512, 32, 10 },
    { 0x0620EA60, 256, 64, 9 },  { 0x06536FE0, 256, 32, 9 },  { 0x06539B60, 256, 32, 9 } };
constexpr uint32_t kArcListDelta = 0x03292860u;
/* The glow at Cole's fingertips (2026-11-24, request: "it shows a white core, I can change the outline, that's it"):
 * not an arc texture -- another renderer draws it, so the arc site never names it -- but a white 32x32 DXT5 point
 * glow (RSX local 01EEC680, i2.core.xpps 0517EEE0) tinted light blue by the game. Found by elimination: no light
 * of the deferred light list, and of the renderer's texture dump's white glows (PS3RECOMP_ENG_TEXDUMP) only this
 * one, painted magenta, turned the ball purple (01E46C80 is the minimap's marker). It takes the ARC colour
 * whole (its soft edge is the glow itself, not an outline). The second: the orbs in Cole's hands during the
 * shockwave (R2 / L1+R2), another white 32x32 glow (RSX local 01EF7C00), painted yellow in a powers run. */
const uint32_t kArcGlows[] = { 0x0517EEE0u - kArcListDelta, 0x01EF7C00u };
/* The HUD's electricity meter (2026-11-24, request: "the lightning change also changes the HUD"): the zigzag's
 * lightning segments (512x32) and its glowing nodes (256x64), white core and blue halo like an arc, DXT5 in RSX
 * local memory; in a texture dump (PS3RECOMP_ENG_TEXDUMP, m08) the only HUD-shaped blue ones. Changed only while
 * their top level holds the bytes measured there (FNV-1a) or ours -- not another game's texture at that place. */
struct ArcHud { uint32_t off, w, h, mips, fnv; };
const ArcHud kArcHud[] = { { 0x02F3BA00u, 512, 32, 10, 0x1BD62C01u }, { 0x02F7C300u, 256, 64, 9, 0x7A4E38DCu } };
uint32_t fnv1a(const uint8_t* p, uint32_t n);
std::atomic<int> s_arclist_ok{0};

float arccol_bright()   /* PS3_ARCCOL_BRIGHT: the arc colour's brightness against the game's white (default 1: research) */
{
    static float k = -1.0f;
    if (k < 0.0f) { const char* e = getenv("PS3_ARCCOL_BRIGHT"); k = e && *e ? (float)atof(e) : 1.0f; k = k < 0.05f ? 0.05f : k > 1.0f ? 1.0f : k; }
    return k;
}
float arccol_keys()
{
    static float k = -1.0f;
    if (k < 0.0f) { const char* e = getenv("PS3_ARCCOL_KEYS"); k = e && *e ? (float)atof(e) : 1.0f; k = k < 0.05f ? 0.05f : k > 1.0f ? 1.0f : k; }
    return k;
}
bool arccol_any() { for (auto& a : g_arccol) if (a.load(std::memory_order_relaxed)) return true; return false; }

void arccol_write(uint32_t ea, const uint8_t* src, uint32_t len)   /* guest RSX local memory, tracked */
{
    void (*const io)(uint32_t, uint32_t, int) = g_vm_host_io_hook;
    if (io) io(ea, len, 0);
    memcpy(vm_base + ea, src, len);
    if (io) io(ea, len, 1);
}

/* One RGB565 endpoint recoloured (DXT endpoints are little-endian in RSX memory too: a fill test, 2026-11-24). */
uint16_t arccol_565(uint16_t v, const float* in, const float* out)
{
    const float r = ((v >> 11) & 31) / 31.0f, g = ((v >> 5) & 63) / 63.0f, b = (v & 31) / 31.0f;
    const float mx = std::max(r, std::max(g, b)), mn = std::min(r, std::min(g, b));
    if (mx <= 0.0f) return v;
    const float sat = (mx - mn) / mx;
    float t = 1.0f - sat * 1.4f; t = t < 0 ? 0 : t > 1 ? 1 : t;        /* white = 1 (the arc), coloured = ~0 (the outline) */
    const float own[3] = { r / mx, g / mx, b / mx };
    const float* ci = in ? in : own; const float* co = out ? out : own;
    float c[3];
    const float lit = in ? 1.0f - t * (1.0f - arccol_bright()) : 1.0f;
    for (int k = 0; k < 3; k++) { c[k] = (co[k] * (1.0f - t) + ci[k] * t) * mx * lit; c[k] = c[k] < 0 ? 0 : c[k] > 1 ? 1 : c[k]; }
    return (uint16_t)((uint16_t)(c[0] * 31 + 0.5f) << 11 | (uint16_t)(c[1] * 63 + 0.5f) << 5 | (uint16_t)(c[2] * 31 + 0.5f));
}

/* One DXT5 block recoloured texel by texel. The arc and its glow are told apart by the texel's ALPHA (the bolt's
 * shape: the solid middle is the arc, the soft edge the outline -- its colours are all blue, the white the eye sees
 * is a bright blue blown out by the tone map): alpha 0.35..0.8 blends outline -> arc; each texel keeps its
 * brightness. "The game's own" keeps the texel's own colour for that part. The block's colour is then encoded
 * again (DXT5 colour is always 4-colour: the two ends at the highest and the lowest alpha, indices by projection). */
void arccol_block(uint8_t* blk, const float* in, const float* out)
{
    float al[8]; const int a0 = blk[0], a1 = blk[1];
    al[0] = (float)a0; al[1] = (float)a1;
    if (a0 > a1) for (int k = 0; k < 6; k++) al[2 + k] = ((6 - k) * a0 + (k + 1) * a1) / 7.0f;
    else { for (int k = 0; k < 4; k++) al[2 + k] = ((4 - k) * a0 + (k + 1) * a1) / 5.0f; al[6] = 0; al[7] = 255; }
    uint64_t ab = 0; for (int k = 0; k < 6; k++) ab |= (uint64_t)blk[2 + k] << (8 * k);
    uint8_t* c = blk + 8;
    const uint16_t e0 = (uint16_t)(c[0] | c[1] << 8), e1 = (uint16_t)(c[2] | c[3] << 8);
    float pc[4][3];
    for (int i = 0; i < 2; i++) { const uint16_t v = i ? e1 : e0; pc[i][0] = ((v >> 11) & 31) / 31.0f; pc[i][1] = ((v >> 5) & 63) / 63.0f; pc[i][2] = (v & 31) / 31.0f; }
    for (int k = 0; k < 3; k++) { pc[2][k] = (2 * pc[0][k] + pc[1][k]) / 3; pc[3][k] = (pc[0][k] + 2 * pc[1][k]) / 3; }
    const uint32_t idx = (uint32_t)c[4] | (uint32_t)c[5] << 8 | (uint32_t)c[6] << 16 | (uint32_t)c[7] << 24;
    float tg[16][3], ta[16];
    int kmax = 0, kmin = 0;
    for (int k = 0; k < 16; k++) {
        const float a = al[(ab >> (3 * k)) & 7] / 255.0f;
        const float* o = pc[(idx >> (2 * k)) & 3];
        const float mx = std::max(o[0], std::max(o[1], o[2]));
        float sm = (a - 0.35f) / 0.45f; sm = sm < 0 ? 0 : sm > 1 ? 1 : sm; sm = sm * sm * (3 - 2 * sm);
        const float own[3] = { mx > 0 ? o[0] / mx : 0, mx > 0 ? o[1] / mx : 0, mx > 0 ? o[2] / mx : 0 };
        const float* ci = in ? in : own; const float* co = out ? out : own;
        for (int q = 0; q < 3; q++) tg[k][q] = (co[q] * (1 - sm) + ci[q] * sm) * mx;
        ta[k] = a;
        if (a > ta[kmax]) kmax = k;
        if (a < ta[kmin]) kmin = k;
    }
    auto q565 = [](const float* v) {
        auto cl = [](float x) { return x < 0 ? 0.0f : x > 1 ? 1.0f : x; };
        return (uint16_t)((uint16_t)(cl(v[0]) * 31 + 0.5f) << 11 | (uint16_t)(cl(v[1]) * 63 + 0.5f) << 5 | (uint16_t)(cl(v[2]) * 31 + 0.5f));
    };
    const uint16_t n0 = q565(tg[kmax]), n1 = q565(tg[kmin]);
    float E[2][3];
    for (int i = 0; i < 2; i++) { const uint16_t v = i ? n1 : n0; E[i][0] = ((v >> 11) & 31) / 31.0f; E[i][1] = ((v >> 5) & 63) / 63.0f; E[i][2] = (v & 31) / 31.0f; }
    float d[3] = { E[1][0] - E[0][0], E[1][1] - E[0][1], E[1][2] - E[0][2] };
    const float dd = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
    uint32_t ni = 0;
    for (int k = 0; k < 16; k++) {
        float t = dd > 1e-6f ? ((tg[k][0] - E[0][0]) * d[0] + (tg[k][1] - E[0][1]) * d[1] + (tg[k][2] - E[0][2]) * d[2]) / dd : 0;
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        const int s3 = (int)(t * 3 + 0.5f);              /* 0 = E0, 1/3, 2/3, 1 = E1 */
        static const uint32_t kIdx[4] = { 0, 2, 3, 1 };
        ni |= kIdx[s3] << (2 * k);
    }
    c[0] = (uint8_t)n0; c[1] = (uint8_t)(n0 >> 8); c[2] = (uint8_t)n1; c[3] = (uint8_t)(n1 >> 8);
    c[4] = (uint8_t)ni; c[5] = (uint8_t)(ni >> 8); c[6] = (uint8_t)(ni >> 16); c[7] = (uint8_t)(ni >> 24);
}

/* One DXT1 block (2026-11-24: the Black choice's evil-lightning texture 01EE8400, 128x16 DXT1 -- a black core, a red
 * edge -- which the DXT5-only path left red, the maintainer's "black core and gold outline" came out black and red): both ends
 * take the outline colour at their own brightness, so the core stays black. The block's mode (four colours, or
 * three and transparent: e0 > e1 or not) is kept: where the new ends would change it they swap, the indices too. */
void arccol_block1(uint8_t* c, const float* co)
{
    auto tint = [co](uint16_t v) {
        const float r = ((v >> 11) & 31) / 31.0f, g = ((v >> 5) & 63) / 63.0f, b = (v & 31) / 31.0f;
        const float m = std::max(r, std::max(g, b));
        auto cl = [](float x) { return x < 0 ? 0.0f : x > 1 ? 1.0f : x; };
        return (uint16_t)((uint16_t)(cl(co[0] * m) * 31 + 0.5f) << 11 | (uint16_t)(cl(co[1] * m) * 63 + 0.5f) << 5 |
                          (uint16_t)(cl(co[2] * m) * 31 + 0.5f));
    };
    const uint16_t e0 = (uint16_t)(c[0] | c[1] << 8), e1 = (uint16_t)(c[2] | c[3] << 8);
    uint16_t n0 = tint(e0), n1 = tint(e1);
    uint32_t idx = (uint32_t)c[4] | (uint32_t)c[5] << 8 | (uint32_t)c[6] << 16 | (uint32_t)c[7] << 24;
    const bool four = e0 > e1;
    if (four ? n0 < n1 : n0 > n1) {
        std::swap(n0, n1);
        uint32_t ni = 0;
        for (int k = 0; k < 16; k++) {
            uint32_t i = (idx >> (2 * k)) & 3;
            i = four ? i ^ 1 : i < 2 ? i ^ 1 : i;   /* four: 0<->1 and 2<->3; three: 0<->1 (2 the middle, 3 clear) */
            ni |= i << (2 * k);
        }
        idx = ni;
    }
    else if (four && n0 == n1) idx = 0;   /* one colour now: every texel the first end (3 would be clear) */
    c[0] = (uint8_t)n0; c[1] = (uint8_t)(n0 >> 8); c[2] = (uint8_t)n1; c[3] = (uint8_t)(n1 >> 8);
    for (int k = 0; k < 4; k++) c[4 + k] = (uint8_t)(idx >> (8 * k));
}

/* a texture's own bytes, where ours still are */
void arctex_back(ArcTex& t)
{
    if (vm_base && !t.put.empty() && !memcmp(vm_base + t.ea, t.put.data(), t.len)) arccol_write(t.ea, t.orig.data(), t.len);
}
/* room for a new texture: the kept ones that are not there any more go (the memory has other bytes), and the ones not
 * drawn for half a minute, as the game had them. Once a second: it compares them all */
void arctex_sweep(double now)
{
    static double last = -1e9;
    if (now - last < 1.0) return;
    last = now;
    for (size_t i = 0; i < s_arccol_tex.size();) {
        ArcTex& t = s_arccol_tex[i];
        const uint8_t* mem = vm_base + t.ea;
        const bool there = !memcmp(mem, t.orig.data(), t.len) || (!t.put.empty() && !memcmp(mem, t.put.data(), t.len));
        if (there && now - t.when < 30.0) { i++; continue; }
        arctex_back(t);
        s_arccol_tex.erase(s_arccol_tex.begin() + (ptrdiff_t)i);
    }
}

/* One DXT5 (or DXT1) texture in RSX local memory (offset, size, levels): recoloured for the current choices, or put
 * back. Looked at again on a change, else at most every `every` s (the game may load it again). s_arccol_mu held.
 * (flicker, 2026-11-29) `adopt`: only the arc draw (whose shader names this texture now) may take bytes that are
 * neither the original nor ours as the texture's new original. The timed pass (arccol_thread, fixed places) leaves
 * such bytes alone: the game has put something else there (local memory is reused), and recolouring it -- through
 * the write tracker, which makes the renderer take those pages from guest memory again -- flashed whole frames
 * white, black or brown about 7-13 times a minute while walking (the maintainer's "textures turn lighter"). Two places of the
 * lists overlap by 128 / 256 bytes (the red set's 512x32 and 256x64 against the HUD meter's two): each one's write
 * made the other's bytes "new" every second, so they recoloured each other forever. A range that overlaps a
 * texture already kept is now refused. */
void arccol_tex(uint32_t off, uint32_t w, uint32_t h, uint32_t mips, double every, bool whole = false, bool dxt1 = false,
                bool hud = false, bool adopt = false)
{
    const int in = g_arccol[0].load(std::memory_order_relaxed), out = g_arccol[1].load(std::memory_order_relaxed);
    const bool on = in || out;
    const uint32_t bsz = dxt1 ? 8 : 16;
    uint32_t len = 0;
    for (uint32_t m = 0; m < mips; m++) len += ((std::max(1u, w >> m) + 3) / 4) * ((std::max(1u, h >> m) + 3) / 4) * bsz;
    const uint32_t ea = 0xC0000000u + off;
    if (!vm_base || off >= 0x0F000000u || len > (1u << 22)) return;
    const int gen = s_arccol_gen.load(std::memory_order_relaxed);
    ArcTex* t = nullptr;
    for (ArcTex& x : s_arccol_tex) if (x.ea == ea && x.len == len) { t = &x; break; }
    const double now = now_s();
    if (t && t->gen == gen && t->in == in && t->out == out && now - t->when < every) return;
    const uint8_t* mem = vm_base + ea;
    if (!t) {
        if (!on) return;
        bool room = s_arccol_tex.size() < 48;
        for (const ArcTex& o : s_arccol_tex) if (ea < o.ea + o.len && o.ea < ea + len) room = false;
        if (!room) arctex_sweep(now);
        if (s_arccol_tex.size() >= 48) {
            static bool said;
            if (!said) { said = true; fprintf(stderr, "[arccol] 48 lightning textures at once: %08X and other new ones keep their own colour\n", off); }
            return;
        }
        for (const ArcTex& o : s_arccol_tex)
            if (ea < o.ea + o.len && o.ea < ea + len) {   /* overlaps a kept texture: never two writers on one byte */
                static int said;
                if (said++ < 8) fprintf(stderr, "[arccol] %08X (%u bytes) overlaps the kept %08X (%u bytes): left alone\n",
                                        off, len, o.ea - 0xC0000000u, o.len);
                return;
            }
        ArcTex x; x.ea = ea; x.len = len; x.orig.assign(mem, mem + len);
        s_arccol_tex.push_back(std::move(x)); t = &s_arccol_tex.back();
        fprintf(stderr, "[arccol] lightning texture %08X: %ux%u, %u levels, %u bytes\n", off, w, h, mips, len);
    }
    else if (!t->put.empty() ? memcmp(mem, t->put.data(), len) && memcmp(mem, t->orig.data(), len)
                             : memcmp(mem, t->orig.data(), len)) {
        /* neither ours nor the original: the game put something new there */
        if (!adopt) { t->when = now; return; }   /* not known to be this texture: not ours to change (see above) */
        t->orig.assign(mem, mem + len);          /* the arc draw names it: the game loaded this texture again */
        t->put.clear();
    }
    t->gen = gen; t->in = in; t->out = out; t->when = now;
    if (!on) {
        if (!t->put.empty() || memcmp(mem, t->orig.data(), len)) arccol_write(ea, t->orig.data(), len);
        t->put.clear();
        return;
    }
    std::vector<uint8_t> nb(t->orig);
    float bi[3], bo[3], bg[3];
    const float* ci = in ? arccol_rgb(in, 0, bi) : nullptr;
    const float* co = out ? arccol_rgb(out, 1, bo) : nullptr;
    if (!out && ci) {
        /* the outline's first choice is "Same as lightning colour" (request: "it should be all similar coloured
         * electricity"): the arc's colour, a little darker, so the glow reads as the same electricity */
        for (int k = 0; k < 3; k++) bo[k] = ci[k] * 0.7f;
        co = bo;
    }
    float bh[3];
    if (hud && ci && std::max(ci[0], std::max(ci[1], ci[2])) < 0.25f) {
        /* the HUD's meter (request: "make the HUD visible"): a black or invisible core would leave it unseen on a dark
         * sky, so its core is the outline's colour halfway to white (white when the outline is dark too) */
        const bool dark = !co || std::max(co[0], std::max(co[1], co[2])) < 0.25f;
        for (int k = 0; k < 3; k++) bh[k] = dark ? 1.0f : co[k] * 0.5f + 0.5f;
        ci = bh;
    }
    if (whole && ci) {
        /* the fingertip glow: the game tints it light blue (a magenta glow came out at red 0.82 of blue), so its
         * blue is taken down that much for the picked colour to come out as picked; brightest part at 1 again */
        bg[0] = ci[0]; bg[1] = ci[1] * 0.9f; bg[2] = ci[2] * 0.8f;
        const float m = std::max(bg[0], std::max(bg[1], bg[2]));
        if (m > 0.0f) for (int k = 0; k < 3; k++) bg[k] /= m;
        ci = bg;
    }
    if (whole) co = ci;
    if (dxt1) {
        if (co) for (uint32_t b = 0; b + 8 <= len; b += 8) arccol_block1(&nb[b], co);
        if (t->put != nb || memcmp(mem, nb.data(), len)) arccol_write(ea, nb.data(), len);
        t->put.swap(nb);
        return;
    }
    for (uint32_t b = 0; b + 16 <= len; b += 16) {
        /* a glow (whole): only its white blocks -- one end white, the other grey or black (the glow's are
         * FFFF/0000 and FFFF/C658) -- so a byte past its last level (the next texture's) is never changed */
        if (whole) {
            const uint16_t e0 = (uint16_t)(nb[b + 8] | nb[b + 9] << 8), e1 = (uint16_t)(nb[b + 10] | nb[b + 11] << 8);
            auto white = [](uint16_t v) { return (v >> 11) >= 30 && ((v >> 5) & 63) >= 60 && (v & 31) >= 30; };
            auto grey = [](uint16_t v) {
                const int r = (int)(v >> 11) * 2, g = (int)((v >> 5) & 63), bl = (int)(v & 31) * 2;   /* 0..63 each */
                return std::abs(r - g) <= 4 && std::abs(g - bl) <= 4;
            };
            if (!(white(e0) && grey(e1)) && !(white(e1) && grey(e0))) continue;
        }
        arccol_block(&nb[b], ci, co);
    }
    if (t->put != nb || memcmp(mem, nb.data(), len)) arccol_write(ea, nb.data(), len);
    t->put.swap(nb);
}

/* (ice stripes, 2026-11-29) A listed place is the game's electricity texture only while the game draws it as that
 * texture: the renderer bound a DXT5 of the listed size and levels at that place within the last second
 * (rsx_draw_engine_tex_bound_age). Local memory is reused: with a good Cole the red set is not loaded and the ice of
 * the frozen areas sits at two of its places (01DB3C00, 01DC9180: 128x128 DXT1 slots); recolouring those bytes as
 * a bolt was the yellow-white stripes on all the ice. (The file's bytes are no test: the game's loader reorders
 * and flips the blocks on the way into local memory.) */
extern "C" uint32_t rsx_draw_engine_tex_bound_age(uint32_t location, uint32_t offset, uint32_t fmt, uint32_t w, uint32_t h, uint32_t levels);
bool arc_place_ok(uint32_t off, uint32_t w, uint32_t h)
{
    return rsx_draw_engine_tex_bound_age(0, off, 0x88, w, h, 0) <= 60u;
}

/* The listed textures, once a second (a thread of its own, started with the first colour chosen). */
void arccol_thread()
{
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1000));
        if (!vm_base) continue;
        std::lock_guard<std::mutex> lk(s_arccol_mu);
        if (!arccol_any() && s_arccol_tex.empty()) continue;
        for (const ArcHud& a : kArcHud) {   /* the HUD's meter: from the start, no arc needed */
            const uint32_t ea = 0xC0000000u + a.off, top = (a.w / 4) * (a.h / 4) * 16;
            bool ours = false;
            for (const ArcTex& x : s_arccol_tex)
                if (x.ea == ea && !x.put.empty() && !memcmp(vm_base + ea, x.put.data(), std::min<size_t>(top, x.put.size()))) ours = true;
            if (ours || fnv1a(vm_base + ea, top) == a.fnv) arccol_tex(a.off, a.w, a.h, a.mips, 1.0, false, false, true);
        }
        if (!s_arclist_ok.load(std::memory_order_relaxed)) continue;
        for (const ArcList& a : kArcList)
            if (arc_place_ok(a.file - kArcListDelta, a.w, a.h)) arccol_tex(a.file - kArcListDelta, a.w, a.h, a.mips, 1.0);
        for (uint32_t g : kArcGlows) if (arc_place_ok(g, 32, 32)) arccol_tex(g, 32, 32, 6, 1.0, true);
    }
}

void arcdef_back(ArcDef& d)   /* its own keys, where ours still are */
{
    bool ours = d.grey;
    for (int k = 0; k < 8 && ours; k++) ours = vm_read32(d.def + 0x1F0 + 4 * k) == d.put[k];
    if (ours) for (int k = 0; k < 8; k++) vm_write32(d.def + 0x1F0 + 4 * k, d.keys[k]);
    d.grey = false;
}

/* Each arc draw (any guest thread): this arc's texture and colour keys. */
void arccol_draw(struct ppu_context* ctx)
{
    std::unique_lock<std::mutex> lk(s_arccol_mu, std::try_to_lock);
    if (!lk.owns_lock()) return;
    const uint32_t obj = (uint32_t)ctx->gpr[3], def = gptr(obj) ? vm_read32(obj + 0x14) : 0, ref = (uint32_t)ctx->gpr[7];
    const bool on = arccol_any();
    /* the definition's keys: grey while there are colours (they tint the arc blue), as they were otherwise. Neither ours nor
     * the ones we know: a load put another definition there, and those are its own */
    if (gptr(def)) {
        uint32_t has[8];
        for (int k = 0; k < 8; k++) has[k] = vm_read32(def + 0x1F0 + 4 * k);
        ArcDef* d = nullptr;
        for (ArcDef& x : s_arccol_def) if (x.def == def) { d = &x; break; }
        if (!d && on) { d = arccol_place(s_arccol_def, 256, arcdef_back); d->def = def; }
        if (d) {
            d->used = ++s_arccol_use;
            if (d->grey && !on) arcdef_back(*d);
            else if (on && !(d->grey && !memcmp(has, d->put, sizeof has))) {
                for (int k = 0; k < 8; k++) {
                    const uint32_t v = d->keys[k] = has[k];   /* grey of the key's luminance: as bright as the game's blue key */
                    const uint32_t m = (uint32_t)((((v >> 24) * 77 + ((v >> 16) & 0xFF) * 150 + ((v >> 8) & 0xFF) * 29) >> 8) * arccol_keys());
                    d->put[k] = m << 24 | m << 16 | m << 8 | (v & 0xFF);
                    vm_write32(def + 0x1F0 + 4 * k, d->put[k]);
                }
                d->grey = true;
            }
        }
    }
    if (!gptr(ref) || !vm_base) return;
    const uint32_t off = vm_read32(ref + 0x38), fmt = vm_read32(ref + 0x3C), wh = vm_read32(ref + 0x50);
    const uint32_t f = (fmt >> 8) & 0x9F, w = wh >> 16, h = wh & 0xFFFF, mips = std::max(1u, (fmt >> 16) & 0xFF);
    if ((fmt & 3) != 1 || (f != 0x88 && f != 0x86) || !w || !h || w > 2048 || h > 2048) return;   /* DXT5 / DXT1, RSX local */
    if (!s_arclist_ok.load(std::memory_order_relaxed))
        for (const ArcList& a : kArcList)
            if (a.file - kArcListDelta == off && a.w == w && a.h == h) {
                s_arclist_ok.store(1);
                fprintf(stderr, "[arccol] the game's electricity textures found (the bolt %08X): arms, hands and bolts follow\n", off);
            }
    arccol_tex(off, w, h, mips, 0.25, false, f == 0x86, false, true);
}

/* ---- Karma ring: only my rank (2026-11-24, request: "lights up the level of karma ... a lighter colour") --------------
 * The karma ring at the HUD's left is one 128x128 DXT5 (RSX local 03112780: all six rank segments, three orange,
 * three blue) plus two pieces the game draws at the player's rank (03147E80, a light wedge; 03142900, the lit
 * segment). Switched on: the ring is darkened to 15% -- a very dark shade of each segment's own karma colour, the maintainer's
 * "the other levels literally black or very dark (of the karma colour)" -- and the two pieces lightened halfway to
 * white, so only the current rank shows, light. Each texture (8 levels, 21872 bytes) is changed only when its original bytes are
 * the ones measured (FNV-1a, memscan on a held game), and put back when switched off. Checked live (memscan). */
struct KringTex { uint32_t off, fnv; int mode; };   /* mode 0: darken, 1: lighten */
const KringTex kKring[] = { { 0x03112780u, 0xFA6B3C6Du, 0 }, { 0x03147E80u, 0xE49C1CEDu, 1 }, { 0x03142900u, 0x5E4F97CAu, 1 } };
constexpr uint32_t kKringLen = 21872;
std::atomic<int> g_kring{0};
std::mutex s_kring_mu;
std::vector<uint8_t> s_kring_orig[3];
bool s_kring_put[3];
uint32_t fnv1a(const uint8_t* p, uint32_t n) { uint32_t h = 2166136261u; for (uint32_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u; return h; }
void kring_pass()
{
    std::lock_guard<std::mutex> lk(s_kring_mu);
    if (!vm_base) return;
    const bool on = g_kring.load(std::memory_order_relaxed) != 0;
    for (int i = 0; i < 3; i++) {
        const uint32_t ea = 0xC0000000u + kKring[i].off;
        const uint8_t* mem = vm_base + ea;
        if (!on) {
            if (s_kring_put[i] && s_kring_orig[i].size() == kKringLen) arccol_write(ea, s_kring_orig[i].data(), kKringLen);
            s_kring_put[i] = false;
            continue;
        }
        if (fnv1a(mem, kKringLen) == kKring[i].fnv) s_kring_orig[i].assign(mem, mem + kKringLen);   /* the original (again) */
        else if (s_kring_put[i]) continue;                                   /* ours is still there */
        if (s_kring_orig[i].size() != kKringLen) continue;                   /* not seen yet (or another texture there) */
        std::vector<uint8_t> nb(s_kring_orig[i]);
        for (uint32_t b = 0; b + 16 <= kKringLen; b += 16)
            for (int e = 0; e < 2; e++) {
                uint8_t* p = &nb[b + 8 + 2 * e];
                const uint16_t v = (uint16_t)(p[0] | p[1] << 8);
                float c[3] = { ((v >> 11) & 31) / 31.0f, ((v >> 5) & 63) / 63.0f, (v & 31) / 31.0f };
                for (float& x : c) x = kKring[i].mode == 0 ? x * 0.15f : x + (1.0f - x) * 0.5f;
                const uint16_t n = (uint16_t)((uint16_t)(c[0] * 31 + 0.5f) << 11 | (uint16_t)(c[1] * 63 + 0.5f) << 5 | (uint16_t)(c[2] * 31 + 0.5f));
                p[0] = (uint8_t)n; p[1] = (uint8_t)(n >> 8);
            }
        arccol_write(ea, nb.data(), kKringLen);
        if (!s_kring_put[i]) fprintf(stderr, "[kring] %08X %s\n", kKring[i].off, kKring[i].mode == 0 ? "darkened" : "lightened");
        s_kring_put[i] = true;
    }
}
int apply_kring(ps3_cheat* c)
{
    g_kring.store((int)c->value != 0);
    kring_pass();
    static bool started;
    if (!started && c->value != 0) {
        started = true;
        std::thread([] { for (;;) { std::this_thread::sleep_for(std::chrono::seconds(2)); kring_pass(); } }).detach();
    }
    return 1;
}

/* A karma-coloured definition's colour keys: 3B7 (16: four tracks of 4 (time, colour) keys, 8 bytes apart) or 3B9
 * (4 words at +0x130: evil, its second colour, good, its second colour; the sprite emitters drawn at lr 0x2D722C,
 * the shockwave's red-and-blue 9B190F / 4080FF pair, found by a memscan hook on the draw 2026-11-24). */
int fx_keys(uint32_t type) { return type == 0x3B7u ? 16 : type == 0x3B9u ? 4 : 0; }
uint32_t fx_key(uint32_t type, uint32_t def, int i)
{
    return type == 0x3B9u ? def + 0x130 + 4 * (uint32_t)i : def + 0x144 + 0x20 * (uint32_t)(i >> 2) + 8 * (uint32_t)(i & 3);
}
bool fx_core(uint32_t type, int i) { return type == 0x3B9u ? (i & 1) : ((i >> 2) & 1); }   /* the white second colours */
/* A definition Cole's electricity uses: 3B7 marks it (+0x261 = 1); a 3B9 has no such byte found, so its evil key
 * must be reddish and its good key bluish (the warm-white sprites of street lamps have neither). */
bool fx_karma(uint32_t type, uint32_t def)
{
    if (type == 0x3B7u) return ((vm_read32(def + 0x260) >> 16) & 0xFF) == 1;
    const uint32_t ev = vm_read32(def + 0x130), gd = vm_read32(def + 0x138);
    return (ev >> 24) > ((ev >> 8) & 0xFF) + 0x30 && ((gd >> 8) & 0xFF) > (gd >> 24) + 0x30;
}

/* The core (2026-12-23, request: "the colored electricity needs to be also changing its core, not just the outline"). An
 * effect lies in memory as a row: its header (kind 3A5), then its members one behind the other, each as long as its kind.
 * The hot middle of Cole's shots is a member that is the same for a good and an evil Cole, so the game gives it no pair of
 * colours and it kept its own: the star at the hand (one 3B7, FFBE3C four times; hidden, the burst was all one colour) and
 * two white sprites where the bolt hits (3B9). So: in a row with a karma-marked member, every bright colour follows the
 * lightning colour; dark ones (smoke, dust) keep theirs. A street lamp's or a shop sign's row has no such member. */
uint32_t fx_size(uint32_t kind) { return kind == 0x3B7u ? 0x270u : kind == 0x3B8u ? 0x1E0u : kind == 0x3B9u ? 0x180u : kind == 0x3BAu ? 0x240u : 0u; }
uint32_t fx_kind(uint32_t def)   /* 0: no member of an effect there */
{
    if (!gptr(def) || !gptr(def + 0x270u)) return 0;
    const uint32_t k = vm_read32(def);
    return fx_size(k) && !vm_read32(def + 4) && gptr(vm_read32(def + 8)) ? k : 0u;
}
bool fx_in_row(uint32_t def)
{
    auto marked = [](uint32_t d, uint32_t k) { return k == 0x3B7u && ((vm_read32(d + 0x260) >> 16) & 0xFF) == 1; };
    uint32_t d = def, k = fx_kind(def);
    for (int i = 0; i < 16 && k; i++) { if (marked(d, k)) return true; d += fx_size(k); k = fx_kind(d); }
    d = def;
    for (int i = 0; i < 16; i++) {
        uint32_t p = 0;
        for (uint32_t q = 0x3B7u; q <= 0x3BAu && !p; q++) if (fx_kind(d - fx_size(q)) == q) p = d - fx_size(q);
        if (!p) return false;
        d = p;
        if (marked(d, vm_read32(d))) return true;
    }
    return false;
}
bool fx_bright(uint32_t rgba) { return std::max(rgba >> 24, std::max((rgba >> 16) & 0xFF, (rgba >> 8) & 0xFF)) >= 0xB0; }
/* The particles lie many deep and add up: a pale colour (pink, 1 0.22 0.7) reaches white on every channel after a few of
 * them, so its own white is taken out first and what clips is the colour itself. Grey and white stay as they are. */
const float* fx_deep(const float* c, float* b)
{
    const float mx = std::max(c[0], std::max(c[1], c[2])), mn = std::min(c[0], std::min(c[1], c[2])), w = 0.9f * mn;
    if (mx - mn < 0.05f) return c;
    for (int k = 0; k < 3; k++) b[k] = (c[k] - w) * mx / (mx - w);
    return b;
}
int fx_core_mode()   /* PS3_ARCCOL_CORE=0: the hot middle keeps the game's colour */
{
    static const int m = [] { const char* e = getenv("PS3_ARCCOL_CORE"); return e && *e ? atoi(e) : 1; }();
    return m;
}

void fxdef_back(FxDef& d)   /* only where our keys still are (the game may have put another definition there) */
{
    if (d.def && d.on && vm_read32(fx_key(d.type, d.def, d.tell)) == d.put[d.tell])
        for (int i = 0; i < fx_keys(d.type); i++) vm_write32(fx_key(d.type, d.def, i), d.orig[i]);
}

/* Each kick of the fight-effect job (~2000 a second) and each particle draw (any guest thread): the definition's
 * colour keys, once per definition and choice (the game may load another definition at the same place: then its
 * keys are read again). */
void arccol_fx(uint32_t def)
{
    if (!gptr(def)) return;
    const uint32_t type = vm_read32(def);
    const int n = fx_keys(type);
    if (!n) return;
    bool plain = type == 0x3B7u && !fx_karma(type, def);           /* the 3B7 mark stays: no lock for the others */
    if (plain && !(fx_core_mode() && fx_in_row(def))) return;
    std::unique_lock<std::mutex> lk(s_arccol_mu, std::try_to_lock);
    if (!lk.owns_lock()) return;
    const int in = g_arccol[0].load(std::memory_order_relaxed), out = g_arccol[1].load(std::memory_order_relaxed);
    const int gen = s_arccol_gen.load(std::memory_order_relaxed);
    FxDef* d = nullptr;
    for (FxDef& x : s_arccol_fx) if (x.def == def && x.type == type) { d = &x; break; }
    const int tell = d ? d->tell : 0;                              /* the first key we changed says whose these are */
    const uint32_t now = vm_read32(fx_key(type, def, tell));
    if (d) d->used = ++s_arccol_use;
    if (d && d->gen == gen && (d->on ? now == d->put[tell] : now == d->orig[tell])) return;
    if (!d || !(d->on && now == d->put[tell])) {                   /* new, or the game loaded one here again */
        if (type == 0x3B9u && !fx_karma(type, def)) {              /* a sprite without the pair: only in Cole's row */
            if (!(fx_core_mode() && fx_in_row(def))) { if (d) d->def = 0; return; }
            plain = true;
        }
        if (!d) {
            if (!(in || out)) return;
            d = arccol_place(s_arccol_fx, 512, fxdef_back); d->def = def; d->type = type; d->used = ++s_arccol_use;
        }
        for (int i = 0; i < n; i++) d->orig[i] = vm_read32(fx_key(type, def, i));
        d->plain = plain;
    }
    float bi[3], bo[3];
    const float* ci = in ? arccol_rgb(in, 0, bi) : nullptr;
    const float* co = out ? arccol_rgb(out, 1, bo) : nullptr;
    float di[3], dq[3];
    if (fx_core_mode()) { if (ci) ci = fx_deep(ci, di); if (co) co = fx_deep(co, dq); }
    if (!out && ci) { for (int k = 0; k < 3; k++) bo[k] = ci[k] * 0.7f; co = bo; }   /* as the arc's outline */
    auto rgb = [](const float* c) {
        uint32_t v = 0;
        for (int k = 0; k < 3; k++) v = v << 8 | (uint32_t)(std::min(1.0f, std::max(0.0f, c[k])) * 255.0f + 0.5f);
        return v;
    };
    for (int i = 0; i < n; i++) {
        const float* c = d->plain ? (fx_bright(d->orig[i]) ? ci : nullptr)
                       : fx_core(type, i) ? ci : co;       /* the second colours (the white ones) are the core */
        d->put[i] = c ? (rgb(c) << 8 | (d->orig[i] & 0xFF)) : d->orig[i];
        vm_write32(fx_key(type, def, i), d->put[i]);
    }
    d->tell = 0;
    for (int i = n - 1; i >= 0; i--) if (d->put[i] != d->orig[i]) d->tell = i;
    d->on = ci || co;
    d->gen = gen;
}
/* natives/main's PC version of the kick (PS3_PC_FXKICKS), when it had the slot before the first hooks_update: the
 * recolouring goes first, then that version instead of the translated one, and the slot goes back to it when off */
ppu_hook_fn s_fx_kick_native;
void arccol_fx_gpu(uint32_t def) { if (arccol_any()) arccol_fx(def); }   /* (pc/fx) an emitter on the GPU is not kicked: pc_fx_emitters.c asks here */
void hook_fx_kick(struct ppu_context* ctx, ppu_hook_body body)
{
    if (arccol_any()) arccol_fx((uint32_t)ctx->gpr[5] - 0x10u);
    if (s_fx_kick_native) s_fx_kick_native(ctx, body); else ppu_hook_call(ctx, body);
}

/* Everything back as the game had it (the choices went back to the game's own; menu thread). */
void arccol_restore()
{
    std::lock_guard<std::mutex> lk(s_arccol_mu);
    for (ArcTex& t : s_arccol_tex) arctex_back(t);
    s_arccol_tex.clear();
    for (ArcDef& d : s_arccol_def) arcdef_back(d);
    s_arccol_def.clear();
    for (FxDef& d : s_arccol_fx) fxdef_back(d);
    s_arccol_fx.clear();
    fprintf(stderr, "[arccol] the game's own lightning colours again\n");
}
const bool s_fp_say = [] { const char* e = std::getenv("PS3_PC_FP_LOG"); return e && std::atoi(e) > 1; }();
void hook_arc_draw(struct ppu_context* ctx, ppu_hook_body body)
{
    /* [first person] what the game draws behind the Amp in a blow (its ribbons, 0x2D6FEC and 0x2D4D20, and its flat pieces of light, 0x2CD590): it hangs
     * where another player sees the Amp */
    if (g_pc_fp_body && ((uint32_t)ctx->lr == 0x002D722Cu || (uint32_t)ctx->lr == 0x002CD6DCu || (uint32_t)ctx->lr - 0x002D4D20u < 0x444u) && pc_fp_ribbon((uint32_t)ctx->gpr[3], (uint32_t)ctx->lr, (uint32_t)ctx->gpr[8])) return;
    if (g_pc_fp_body && s_fp_say) { static uint32_t had[16]; static int n; const uint32_t lr = (uint32_t)ctx->lr; int k = 0; while (k < n && had[k] != lr) k++; if (k == n && n < 16) { had[n++] = lr; std::fprintf(stderr, "[first-person] an effect drawn from %08X\n", lr); } }
    if (s_arc_probe) arc_probe(ctx);
    if ((g_black.load(std::memory_order_relaxed) || g_mods_dark.load(std::memory_order_relaxed)) &&
        (uint32_t)ctx->lr == kLrArcSite) {
        const long long call = s_bl_calls.fetch_add(1, std::memory_order_relaxed);
        const uint32_t def = vm_read32((uint32_t)ctx->gpr[3] + 0x14);
        const uint32_t ref = vm_read32(kEvilShaderRef);
        const uint32_t flag = gptr(def) ? vm_read32(def + kDefNoSwap) : 0xFFFFFFFFu;
        const uint32_t own5 = (uint32_t)ctx->gpr[5], own6 = (uint32_t)ctx->gpr[6], own7 = (uint32_t)ctx->gpr[7];
        uint32_t g = 0; int32_t n = -1;
        /* every arc: L_'s patch also wanted def+0x11C == 0, but Cole's own bolts have it set (a game 2026-11-20:
         * flag FFFFFFFF, "left as it is"); without that test they turn black too */
        if (gptr(def) && gptr(ref)) {
            const ppu_context saved = *ctx;
            ctx->gpr[3] = ref;
            ppu_hook_call(ctx, func_002F96AC);                              /* Resolve(ref) */
            g = (uint32_t)ctx->gpr[3];
            *ctx = saved;
            if (gptr(g)) {
                n = (int32_t)vm_read32(g + 0x60);
                if (n > 0) {
                    ctx->gpr[5] = (uint32_t)n;
                    ctx->gpr[6] = vm_read32(g + 0x5C);
                    ctx->gpr[7] = ref;
                    s_bl_swaps.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }
        /* One line in the session log for the first arc redrawn and the first one left alone (GitHub/Discord
         * 2026-11-12: "it's on but nothing changes" was a lift that did not pass r3 into the hook). */
        static std::atomic<int> s_logged_swap{0}, s_logged_skip{0};
        const bool swapped = gptr(g) && n > 0;
        std::atomic<int>& once = swapped ? s_logged_swap : s_logged_skip;
        if (!once.exchange(1))
            fprintf(stderr, "[cheats] blacklight: arc %lld %s: def %08X flag %08X ref %08X shader %08X variants %d "
                    "(own: n %u, variants %08X, ref %08X)\n", call, swapped ? "redrawn" : "left as it is", def, flag,
                    ref, g, n, own5, own6, own7);
    }
    if ((uint32_t)ctx->lr == kLrArcSite && arccol_any()) arccol_draw(ctx);   /* [arccol] the shader it draws with now */
    if (arccol_any() && gptr((uint32_t)ctx->gpr[3])) arccol_fx(vm_read32((uint32_t)ctx->gpr[3] + 0x14));   /* its keys */
    if ((uint32_t)ctx->lr == kLrArcSite && s_arc_poke_file) arc_poke(ctx);   /* research: PS3_ARC_POKE_FILE */
    if (s_arc_skip && (uint32_t)ctx->lr == s_arc_skip) return;   /* PS3_ARC_SKIP=<lr> (research): that caller's draws left out */
    ppu_hook_call(ctx, body);
}

/* Cole's thruster upgrades, from his jump/fall controller (the page says whether the save has them). */
void thr_seen(uint32_t a)
{
    const int t = vm_read8(a + kAUp3) ? 3 : vm_read8(a + kAUp2) ? 2 : vm_read8(a + kAUp1) ? 1 : 0;
    s_thr_tier.store(t, std::memory_order_relaxed);
}
bool cole_float(uint32_t a)   /* A is Cole's controller, in the air (Fall) and gliding (Float) */
{
    if (!gptr(a)) return false;
    const uint32_t c = player();
    if (!c || vm_read32(a + kAOwner) != c) return false;
    thr_seen(a);
    return vm_read32(a + kAJumpState) == kJumpFall && vm_read32(a + kAFallState) == kFallFloat;
}

/* Static Thrusters - Fast: L_'s patch replaces the 1350.0 the game returns at 0x0019B2EC (first upgrade,
 * gliding for over 0.5 s) by 2000.0. Here: after the game's body, the same test as the body's (same data,
 * same single-precision arithmetic), and in that case f1 = the chosen speed. Cole only (the patch changed the
 * constant for every character). */
constexpr float kFastSpeed[] = { 0.0f, 2000.0f, 3000.0f };
void hook_thrust_speed(struct ppu_context* ctx, ppu_hook_body body)
{
    const uint32_t a = (uint32_t)ctx->gpr[3];
    const uint32_t kc = vm_read32((uint32_t)ctx->gpr[2] - 0x7D28);   /* the body's r30: its constants */
    ppu_hook_call(ctx, body);
    const int k = g_tfast.load(std::memory_order_relaxed);
    if (k <= 0 || k >= (int)(sizeof kFastSpeed / sizeof kFastSpeed[0]) || !gptr(kc) || !cole_float(a)) return;
    if (!vm_read8(a + kAUp1)) return;
    const uint32_t clk = vm_read32(kc - 0x7FF0);                       /* 0x00A2C500 */
    if (!gptr(clk)) return;
    const float secs = (float)(double)(int32_t)(vm_read32(clk + 4) - vm_read32(a + kAFallSince)) * rdf(kc - 0x7FDC);
    if (!(secs > 0.5f)) return;
    ctx->fpr[1] = (double)kFastSpeed[k];
    s_fast_frames.fetch_add(1, std::memory_order_relaxed);
}

/* Static Thrusters - Flight: L_'s patch replaces the splat(-1000.0) floor at 0x0019B388 (top upgrade,
 * gliding) by a vector from pad 0's held buttons: Cross (0, 600 up) x4, else Circle (-1200 down) x4, else
 * (5.5, 0, 0, 0) (hover). Here: after the game's body, in that same case, the same vector (the speeds by the
 * choice) into v2 -- vector registers hold the guest's big-endian bytes. Cole only. */
struct FlySpeeds { float up, down; };
constexpr FlySpeeds kFly[] = { { 0.0f, 0.0f }, { 600.0f, -1200.0f }, { 1200.0f, -2400.0f } };
constexpr float kHover = 5.5f;
void put_vr(ppu_vr* v, float x, float y, float z, float w)
{
    const float f[4] = { x, y, z, w };
    for (int i = 0; i < 4; i++) { uint32_t u; memcpy(&u, &f[i], 4); v->w[i] = __builtin_bswap32(u); }
}
void hook_thrust_floor(struct ppu_context* ctx, ppu_hook_body body)
{
    const uint32_t a = (uint32_t)ctx->gpr[3];
    ppu_hook_call(ctx, body);
    const int k = g_tfly.load(std::memory_order_relaxed);
    if (k <= 0 || k >= (int)(sizeof kFly / sizeof kFly[0]) || !cole_float(a) || !vm_read8(a + kAUp3)) return;
    float_seen();
    const uint32_t pad = vm_read32(kPadPtr);
    const uint32_t held = gptr(pad) ? vm_read32(pad + kPadHeld) : 0;
    if (held & kBtnCross) { const float u = kFly[k].up; put_vr(&ctx->vr[2], u, u, u, u); }
    else if (held & kBtnCircle) { const float d = kFly[k].down; put_vr(&ctx->vr[2], d, d, d, d); }
    else put_vr(&ctx->vr[2], kHover, 0.0f, 0.0f, 0.0f);
    s_fly_frames.fetch_add(1, std::memory_order_relaxed);
}

/* SetHealth: with Invincibility Cole's health never goes down (healing still works). */
void hook_set_health(struct ppu_context* ctx, ppu_hook_body body)
{
    if (s_bench && !s_lab_hurts) {        /* [bench] nobody gets hurt: the same people in every run */
        const uint32_t ch = (uint32_t)ctx->gpr[3];
        const float cur = gptr(ch) ? rdf(ch + kHp) : 0.0f;
        if (ctx->fpr[1] < (double)cur) ctx->fpr[1] = (double)cur;
    }
    if (g_god.load(std::memory_order_relaxed)) {
        const uint32_t ch = (uint32_t)ctx->gpr[3];
        if (ch && ch == player()) {
            const float cur = rdf(ch + kHp);
            if (ctx->fpr[1] < (double)cur) { ctx->fpr[1] = (double)cur; s_blocked.fetch_add(1, std::memory_order_relaxed); }
        }
    }
    const uint32_t me = (uint32_t)ctx->gpr[3];
    if (!g_inf2_script_mask || !me || me != player()) { ppu_hook_call(ctx, body); return; }
    const float before = rdf(me + kHp);              /* [script] damaged / healed / died */
    ppu_hook_call(ctx, body);
    const float after = rdf(me + kHp);
    if (after != before) inf2_script_on_health(before, after);
}

/* The damage's source is Cole: the character itself, or an object whose +0x1C is it
 * (a pawn/controller -> character link, as at 0x0017AC34). */
bool s_onehit_any;   /* PS3_CHEATS_ONEHIT_ANY=1 (tests): every source counts as Cole */
bool from_player(uint32_t src, uint32_t c)
{
    if (!gptr(src)) return false;
    if (src == c || s_onehit_any) return true;
    return vm_read32(src + 0x1C) == c;
}

/* TakeDamage: with one-hit kills a hit of Cole's on another character is at least that
 * character's health; the damage object is put back afterwards. */
const bool s_guns_probe = getenv("PS3_PC_GUNS_PROBE") != nullptr;   /* [guns] writes the hits of the game's own powers down */
void hook_take_damage(struct ppu_context* ctx, ppu_hook_body body)
{
    const uint32_t victim = (uint32_t)ctx->gpr[3], dmg = (uint32_t)ctx->gpr[4];
    const uint32_t c = player();
    uint32_t old_bits = 0;
    bool boosted = false;
    const bool tell = (g_inf2_script_mask & INF2_EVM(INF2_EV_HIT)) && c && victim != c && script_hit(ctx, victim, dmg);
    const float was = tell ? rdf(victim + kHp) : 0.0f;
    if (c && gptr(dmg) && gptr(victim) && victim != c) {
        const uint32_t src = vm_read32(dmg + kDmgSource);
        const bool mine = from_player(src, c) || damage_by_cole(ctx, dmg);   /* the game's own test: melee too (2026-12-14) */
        if (s_guns_probe && mine) pc_guns_game_damage(victim, dmg);
        if (s_probe && s_dmg_logged.fetch_add(1) < 40) {
            char links[160] = ""; size_t n = 0;
            if (gptr(src))
                for (uint32_t o = 0; o < 0x100 && n < sizeof links - 12; o += 4)
                    if (vm_read32(src + o) == c) n += (size_t)snprintf(links + n, sizeof links - n, " +%X", o);
            fprintf(stderr, "[cheats] damage: victim %08X hp %g amount %g src %08X [src+1C] %08X mine %d (src words == Cole at:%s)\n",
                    victim, rdf(victim + kHp), rdf(dmg + kDmgAmount), src, gptr(src) ? vm_read32(src + 0x1C) : 0, mine ? 1 : 0, links);
        }
        if (g_onehit.load(std::memory_order_relaxed) && mine) {
            old_bits = vm_read32(dmg + kDmgAmount);
            float amt; memcpy(&amt, &old_bits, 4);
            const float need = rdf(victim + kHp) + 1.0f;
            if (amt > 0.0f && amt < need) { wrf(dmg + kDmgAmount, need); boosted = true; s_boosted.fetch_add(1); }
        }
    } else if (s_probe && c && victim == c && gptr(dmg) && s_dmg_logged.fetch_add(1) < 40) {
        fprintf(stderr, "[cheats] damage to Cole: hp %g amount %g src %08X\n", rdf(c + kHp), rdf(dmg + kDmgAmount),
                vm_read32(dmg + kDmgSource));
    }
    ppu_hook_call(ctx, body);
    if (tell) {
        const float now = rdf(victim + kHp);
        if (now < was) script_hit_done(victim, dmg, was - now, now);
    }
    if (boosted) vm_write32(dmg + kDmgAmount, old_bits);
    if (boosted && s_probe)
        fprintf(stderr, "[cheats] one-hit: victim %08X health after the hit %g\n", victim, rdf(victim + kHp));
}

/* ---- fixes (always on) ----------------------------------------------------------------- */
/* func_00196508 (2026-11-11): the largest value in a 30-entry ring of (int time, float value)
 * samples -- obj+0x240 the newest's index, obj+0x244 + 8*i the samples -- among those newer than
 * the newest sample's time minus a window, int(f1 * K1 + K2). It walks back from the newest and
 * stops at the first OLDER sample, with no bound on the walk: when all 30 samples are newer than
 * the cut, it goes round the ring forever. That froze m19-fight for good at 125 s (main thread
 * in here for 55 s, SPUs and RSX idle). The hook runs the game's own body whenever some sample is
 * older than the cut, so the result is the game's, bit for bit; only when none is (where the body
 * would never return) it gives the max over the whole ring, in the body's order and arithmetic
 * (fsubs + fsel), i.e. what one lap of the body computes. The cut is computed as the body does:
 * fmadds then fctiwz, saturating. PS3_FIX_RING_LAP=0 = the game's body always. */
constexpr uint32_t kFnRingMax = 0x00196508;
bool s_fix_ring = true;
bool s_fix_ring_force = false;   /* PS3_FIX_RING_LAP=force (tests): the lap path every call */
std::atomic<int> s_ring_saves{0};
uint32_t fctiwz(double v)   /* the lift's ppu_f2i32(v, 0) */
{
    const int32_t i = _mm_cvttsd_si32(_mm_set_sd(v));
    return (i == INT32_MIN && v > 0.0) ? 0x7FFFFFFFu : (uint32_t)i;
}
void mouse_tally(uint32_t lr, uint32_t arg, float v);   /* [mouse] PS3_MOUSE_PROBE=1 (below) */
void hook_ring_max_body(struct ppu_context* ctx, ppu_hook_body body);
void hook_ring_max(struct ppu_context* ctx, ppu_hook_body body)
{
    const uint32_t lr = (uint32_t)ctx->lr;
    hook_ring_max_body(ctx, body);
    mouse_tally(lr, 0x100, (float)ctx->fpr[1]);   /* who asks for the right stick's recent magnitude */
}
/* (native/frame, 2026-12-10; CENSUS T3) the ring holds 30 samples, one a frame (the right stick's magnitude, pushed
 * by 0x001965A8 from the pad poll 0x001991D8 whenever it is not 0): 1 s at the PS3's 30 fps, 150 ms at 200 fps, so
 * at PC frame rates the game's "largest value within the last <window> seconds" saw only the last 30 frames. The
 * push hook keeps every sample, with its time (the pad tick clock, 1440 a second), in a host ring of 1024 per pad
 * as well; the max reads the host ring when its newest sample is the game's newest (same time, same value bits),
 * walking back exactly as the game's body does (stop at the first sample older than the cut; fsel max from 0.0),
 * so the window is the one asked for at any frame rate. PS3_PAD_RING_HOST=0 = the game's 30 samples (with the
 * lap fix above). Log: "[fix] pad ring" lines (the first ones held more than 30 samples). */
constexpr uint32_t kFnRingPush = 0x001965A8;
bool s_ring_host = true;
struct HostRing { uint32_t obj, n, head; struct { int32_t t; uint32_t v; } s[1024]; };
HostRing s_hring[4];
std::atomic<int> s_ring_wide{0};
HostRing* host_ring(uint32_t obj, bool make)
{
    for (HostRing& r : s_hring) if (r.obj == obj) return &r;
    if (!make) return nullptr;
    for (HostRing& r : s_hring) if (!r.obj) { r.obj = obj; r.n = 0; r.head = 0; return &r; }
    return nullptr;
}
void hook_ring_push(struct ppu_context* ctx, ppu_hook_body body)
{
    const uint32_t obj = (uint32_t)ctx->gpr[3];
    ppu_hook_call(ctx, body);
    const uint32_t head = vm_read32(obj + 0x240);
    if (head > 0x1D) return;
    const int32_t t = (int32_t)vm_read32(obj + 0x244 + head * 8u);
    const uint32_t v = vm_read32(obj + 0x248 + head * 8u);
    HostRing* r = host_ring(obj, true);
    if (!r) return;
    if (r->n && r->s[r->head].t == t && r->s[r->head].v == v) return;   /* nothing pushed (the value was 0) */
    r->head = (r->head + 1u) & 1023u;
    r->s[r->head].t = t; r->s[r->head].v = v;
    if (r->n < 1024u) r->n++;
}

void hook_ring_max_body(struct ppu_context* ctx, ppu_hook_body body)
{
    const uint32_t obj = (uint32_t)ctx->gpr[3];
    const uint32_t head = vm_read32(obj + 0x240);
    if (head > 0x1D) { ppu_hook_call(ctx, body); return; }   /* not the ring we know: the game's code */
    const uint32_t kc = vm_read32((uint32_t)ctx->gpr[2] - 0x7D30);   /* the body's r30: its constants */
    const double w = (double)(float)fma(ctx->fpr[1], (double)rdf(kc - 0x7FE8), (double)rdf(kc - 0x7FE0));
    const uint32_t win = fctiwz(w);
    const uint32_t newest = vm_read32(obj + 0x244 + head * 8u);
    int32_t cut = (int32_t)(newest - win);
    if (cut < 0) cut = 0;
    if (s_ring_host && !s_fix_ring_force) {   /* (native/frame) the host ring, when it is in step with the game's */
        const HostRing* r = host_ring(obj, false);
        if (r && r->n && r->s[r->head].t == (int32_t)newest && r->s[r->head].v == vm_read32(obj + 0x248 + head * 8u)) {
            float m = rdf(kc - 0x7FF8);
            uint32_t k = 0;
            for (uint32_t i = r->head; k < r->n; k++, i = (i - 1u) & 1023u) {
                if (r->s[i].t < cut) break;
                float v; memcpy(&v, &r->s[i].v, 4);
                const float d = (float)((double)m - (double)v);
                m = (d >= 0.0f) ? m : v;
            }
            ctx->fpr[1] = (double)m;
            if (k > 30u && s_ring_wide.fetch_add(1) < 3)
                fprintf(stderr, "[fix] pad ring %08X: a %d-tick window held %u samples (the game's ring keeps 30)%s\n", obj,
                        (int32_t)win, k, k == r->n ? ", all the host ring has" : "");
            return;
        }
    }
    for (uint32_t i = 0; i <= 0x1D && !s_fix_ring_force; i++)
        if ((int32_t)vm_read32(obj + 0x244 + i * 8u) < cut) { ppu_hook_call(ctx, body); return; }
    float m = rdf(kc - 0x7FF8);
    for (uint32_t n = 0, i = head; n <= 0x1D; n++, i = i ? i - 1u : 0x1Du) {
        const float v = rdf(obj + 0x244 + i * 8u + 4u);
        const float d = (float)((double)m - (double)v);
        m = (d >= 0.0f) ? m : v;
    }
    ctx->fpr[1] = (double)m;
    if (s_ring_saves.fetch_add(1) < 5)
        fprintf(stderr, "[fix] ring max %08X: all 30 samples are newer than %d (newest %u, window %d): "
                "the game's loop would never end; max of the whole ring %g\n", obj, cut, newest, (int32_t)win, (double)m);
}

/* [cole] (2026-12-22) the spring-back guard of the sticks (ps3_stick_hold.h has the story): the game's filter func_00198808
 * (r6 -> x, r7 -> y, r8 -> length, r9 -> the length it remembers; called for the left and the right stick of each pad from
 * the pad poll 0x001991D8) fades its memory by 0.2 a FRAME, so above ~100 fps a stick let go turned Cole round or pulled
 * the camera back when it swung past its centre. In frames shorter than 1/60 s the memory fades by time, as at 60 fps;
 * at 60 fps and below the game's own code runs alone. The frame's length is the real one ([0x00A2C500]: menus and slow
 * motion do not change it). A right stick the mouse drives has no spring: the game's code. PS3_STICK_HOLD_TIME=0: the
 * game's code always. */
constexpr uint32_t kFnStickFilter = 0x00198808, kPads = 0x00A73130, kPadSize = 0x690;
bool s_stick_hold = true;
std::atomic<int> s_stick_holds{0};
void hook_stick_filter(struct ppu_context* ctx, ppu_hook_body body)
{
    const uint32_t px = (uint32_t)ctx->gpr[6], py = (uint32_t)ctx->gpr[7], pl = (uint32_t)ctx->gpr[8], ph = (uint32_t)ctx->gpr[9];
    const float dt = rdf(0x00A2C500u);
    const bool right = px >= kPads && px < kPads + 16u * kPadSize && (px - kPads) % kPadSize == 0x10u;
    if (!ps3_stick_hold_wanted(dt) || !gptr(px) || !gptr(py) || !gptr(pl) || !gptr(ph) ||
        (right && cellPad_host_mouse_stick_axes())) {
        ppu_hook_call(ctx, body);
        return;
    }
    const float x0 = rdf(px), y0 = rdf(py), h0 = rdf(ph);
    wrf(ph, 0.0f);                      /* no memory: the game's code gives this frame's stick as it is */
    ppu_hook_call(ctx, body);
    float x, y, h;
    if (!ps3_stick_hold(x0, y0, h0, rdf(pl), dt, &x, &y, &h)) return;
    wrf(px, x);
    wrf(py, y);
    wrf(ph, h);
    if (s_stick_holds.fetch_add(1, std::memory_order_relaxed) == 0)
        fprintf(stderr, "[fix] stick let go: its old direction is held by time, as at 60 fps (PS3_STICK_HOLD_TIME)\n");
}

/* [cole] (2026-12-22) the Ionic Vortex drops what bumps into something. While it carries an object (r3 = its record: +4 since
 * when, +8 the object, +0x30 the velocity of the last frame, +0x40 the pull it gave it) func_003B1514 compares the pull with
 * what the velocity did, (v - last v) / frame length, and lets go when they are more than 10000 units/s2 apart (its only
 * reader of 0x009AD114). A bump changes the velocity in ONE frame, so that is a bump of 333 units/s at the PS3's 30 fps, but
 * of 33 at 300 fps: there the vortex lost people and cars at a touch. In frames shorter than 1/30 s the limit is raised so that
 * it takes the same bump. PS3_VORTEX_BUMP=0: the game's. */
constexpr uint32_t kFnVortexBump = 0x003B1514, kVortexLimit = 0x009AD114;
bool s_vortex_bump = true;
void hook_vortex_bump(struct ppu_context* ctx, ppu_hook_body body)
{
    const float dt = rdf(0x00A2C508u), limit = rdf(kVortexLimit);
    if (!(dt >= 0.0001f && dt < 1.0f / 30.5f) || limit != 10000.0f) { ppu_hook_call(ctx, body); return; }
    wrf(kVortexLimit, limit / (30.0f * dt));    /* 10000 .. 3.4e6 */
    ppu_hook_call(ctx, body);
    wrf(kVortexLimit, limit);
}

/* ---- the mouse camera: direct mode (agent/mouse, 2026-11-11; NOTES.md "Mouse camera") -------------
 * PS3_MOUSE_MODE=direct (cellPad, the default): the camera turns by how far the mouse moved -- no stick
 * in between, so none of the game's stick response (its turn-rate cap: free 3.75 / aim 1.65 rad/s at the
 * default camera speed, and its acceleration: the rate may change by at most 15 rad/s per second). What
 * the game does (D1/D2 runs + the code; all in NOTES.md):
 *   free camera: func_00082964 (the camera driver D, once a frame) -> func_0007E0A4 (its input step).
 *     D+0x1C0 yaw, D+0x1C4 pitch (rad; yaw wraps at +-pi, stick right = yaw down, stick up = pitch down),
 *     D+0x1D0/0x1D4 their rates. The manual branch (taken when the camera stick is off centre and the
 *     camera allows it) sets D+0x1A8 = 1, asks func_0008D7C8 (stick -> target rates, aim assist; called
 *     from 0x7E714 only there) and integrates; pitch is held in [-1.4137, 1.4137] (0x007442B0, read-only
 *     tuning data). The rest of func_00082964 makes the view from D+0x1C0 after the input step returns.
 *   aim camera (L1): func_00098A00 (aim camera A, once a frame while aiming): A+0x254 yaw, A+0x258 pitch
 *     (stick up = pitch up), A+0x274/0x278 rates, pitch limits A+0x150 / A+0x154 (-1.5 / 1.4); its right
 *     stick's manual case calls func_0008D7C8 from 0x993E8 every frame it runs.
 *   the camera stick: pad vtable +0x38 = func_0019609C -> 0x19604C: x|x|, y|y| of the right stick, the
 *     game's own invert options G+0x640 (x) / G+0x641 (y).
 * The hooks, each frame the camera updates: take the mouse's motion (cellPad_host_mouse_direct_take:
 * nothing, and 0 back, in stick mode / controller-only input / a menu) and turn the camera by it only
 * when the game runs its manual path (func_0008D7C8 seen from that camera's own call site; for the free
 * camera also D+0x1A8 == 1): the free camera after its step, onto the target yaw and pitch it has just
 * written, carried over frames so the target never leads the game's view by more than its 0.2 rad clamp
 * (hook_free_cam: the view follows the target only so fast, and its view is made after the step
 * returns: same frame); the aim camera before its step, when its manual
 * path ran in its previous frame (it makes the aim inside the step: same frame). Yaw wrapped as the game
 * keeps it, pitch held in the game's limits. A mouse-only frame must
 * still take the free camera's manual path (with the stick centred the game takes its idle one, which
 * also keeps automatic camera states), so the free camera's stick read gets a 1e-6 long stick pointing
 * where the mouse moved instead of 0, in those frames only (and while a carried turn is still being
 * followed): a turn rate of ~4e-6 rad/s, nothing on screen, but the game's own bookkeeping of
 * "the player turns the camera" runs as for a stick.
 * The rest of the game keeps the mouse as a right stick (GitHub #27, 2026-11-13; cellPad's "tee",
 * provider 2): cellPad turns the mouse into right-stick deflection exactly as in stick mode, for every
 * reader, and these two cameras alone do not see it: where the free and the aim camera read the right
 * stick (func_0019609C from 0x7E538 / 0x98CAC) the axes the mouse drove in that pad packet are zeroed
 * (cellPad_host_mouse_stick_axes) while the hook takes the motion. So whatever waits for the stick to
 * move (the opening's "look up" step; the pad's own "right stick last moved" time pad+0xB0 and its
 * magnitude ring pad+0x240) sees it move, a camera that is not one of these two turns as in stick mode,
 * and these two turn by the mouse alone (no stick speed on top). PS3_MOUSE_TEE=0: the old claim (the
 * mouse moves no stick at all while a camera hook takes it). And a free-camera axis the game switched
 * off for the stick (D+0x270, zeroed by func_0007ACE4 in its manual branch: the opening's tutorial locks
 * the camera so between its "look" steps) does not turn by the mouse either.
 * Exact when the mouse is not used: with no motion the hooks only call the game's code and write
 * nothing, so a controller or the keys see the game as before. PS3_MOUSE_CAM_HOOK=0: no hooks at all;
 * PS3_MOUSE_PROBE=1 (tests): one [mouse] line per camera frame with the angles.
 * GitHub #59 (2026-11-17): the free camera's turn is no longer carried -- all of it goes in in the frame the
 * mouse moved, with the game's view speed limit lifted for that frame (kViewRate below); the carried way
 * described above is what is left without the driver frame's hook or with PS3_MOUSE_VIEW_LIMIT=1.
 * PS3_MOUSE_LOG=1 (for reports): a "[mouse] log" line per camera frame with mouse counts: counts in, the turn
 * given, what is left, the view's yaw and pitch before and after that frame. */
constexpr uint32_t kFnFreeCam = 0x0007E0A4, kFnAimCam = 0x00098A00, kFnCamRate = 0x0008D7C8, kFnCamStick = 0x0019609C;
constexpr uint32_t kLrFreeRate = 0x0007E718, kLrAimRate = 0x000993EC, kLrFreeStick = 0x0007E53C;
constexpr uint32_t kLrAimStick = 0x00098CB0;            /* the aim camera's stick read (both sticks, r4) */
constexpr uint32_t kDYaw = 0x1C0, kDPitch = 0x1C4, kDManual = 0x1A8, kDViewYaw = 0x180, kDViewPitch = 0x184;
constexpr uint32_t kDAxesOff = 0x270;   /* the stick axes the game switched off (bit 0 x, 1 y; func_0007ACE4) */
constexpr uint32_t kAYaw = 0x254, kAPitch = 0x258, kAPitchMin = 0x150, kAPitchMax = 0x154;
constexpr uint32_t kFreePitchLimits = 0x007442B0;          /* (min, max) floats, read-only data */
constexpr uint32_t kGameInvX = kG + 0x640, kGameInvY = kG + 0x641;
/* rad per mouse count at sensitivity 1: 0.0008 (~0.046 deg; 360 deg in ~20 cm at 800 dpi). Aiming:
 * the aim view is 0.5 rad high against the free camera's 0.9 (the render camera's tan(fov/2) 0.2553 vs
 * 0.4831), so aiming turns by 0.2553/0.4831 of that: at the same sensitivity the crosshair crosses the
 * screen as fast as the free view does. */
constexpr float kRadPerCount = 0.0008f, kAimViewRatio = 0.2553f / 0.4831f;
constexpr float kStickEps = 1e-6f;
enum { CAM_NONE, CAM_FREE, CAM_AIM, CAM_MOVE };   /* CAM_MOVE: the move camera (GitHub #98, below) */
bool s_mouse_hook = true;
#ifdef PS3_MOUSE_CAMERA_HAVE_TEE
bool s_mouse_tee = true;         /* the tee (cellPad provider 2): the mouse stays the stick for the rest of the game */
#else
bool s_mouse_tee = false;        /* a toolkit without it: the claim alone */
#endif
int s_mt_mask;                   /* the camera step running now hides the mouse from its stick read (CAM_FREE/AIM) */
int s_mouse_probe;               /* 1: a line per camera frame that moved + a summary every 10 s; 2: the summary only */
int s_mt_cam;                    /* the camera step running now (guest main thread) */
float s_mt_dx, s_mt_dy;          /* its mouse motion, counts (the player's and the game's inverts applied) */
bool s_mt_rate, s_mt_eps;        /* its manual path ran / the epsilon stick was given */
bool s_aim_manual;               /* the aim camera's manual path ran in its previous frame */
float s_owe_yaw, s_owe_pitch;    /* free camera: the mouse turn not yet put into the target (rad) */
float s_eps_dx = 1.0f, s_eps_dy; /* free camera: the direction of the last mouse motion (the epsilon stick's) */
float s_free_hold;               /* free camera: seconds left to keep the manual branch after motion */
constexpr float kFreeHold = 0.75f; /* the view catching up with the last of the turn (it was 45 frames: 1.5 s at 30 fps, 0.15 s at 300) */
constexpr float kLead = 0.19f;   /* the target's lead on the view we allow (the game clamps at 0.2) */
std::atomic<long long> s_mt_frames{0}, s_mt_turns{0}, s_mt_epsn{0};
/* GitHub #59 (2026-11-17): a fast flick outside aiming was "floaty". The free camera's view follows its target
 * at no more than 5 rad/s (yaw and pitch) and 1000 units/s (its distance): the vector at 0x007443B0 of the camera
 * tuning table (0x00744210 + 0x1A0), read by the camera solver func_00081CE0 when it walks the camera from its
 * old place to the new one (0x000820EC). A stick never asks for more (3.75 rad/s at most), a mouse does: a
 * 180 deg flick took 0.6 s at any frame rate, and the hook had to carry the turn over those frames (the camera
 * kept turning after the mouse had stopped). Now, in direct mode: in a frame that turns by the mouse the three
 * speeds read as kViewRateFast for the free camera driver's frame only (hook_free_frame puts the game's
 * values back when the frame is over, so nothing else ever sees them), and the whole turn goes into the target
 * and into the angles the input step hands the solver: its 5th argument (r7 -> the driver's own vector: yaw,
 * pitch, distance; in player control the target the step has just stored, 0x0007E9E4), which the driver gives
 * the solver right after the step. So the view is there in the same frame: the same angle per count for a
 * slow move and a flick, nothing left afterwards, and no frame of delay (the old way wrote the target after
 * the step: the solver saw it a frame later). Needs the driver frame's hook slot (0x00082964, in hooks.txt
 * since the field of view); without it, with PS3_MOUSE_VIEW_LIMIT=1, or where the step's vector is not the
 * target, the old carried turn (the game's own view speed). Aiming never had the limit. */
constexpr uint32_t kViewRate = 0x007443B0;      /* floats: yaw rad/s, pitch rad/s (5, 5), distance units/s (1000) */
constexpr float kViewRateFast = 1.0e6f;
bool s_mouse_fast = true;        /* PS3_MOUSE_VIEW_LIMIT=1 -> false */
bool s_in_free_frame;            /* the free camera driver's frame runs (hook_free_frame) */
bool s_rate_lifted;              /* ... and its view speed limit is lifted until it ends */
uint32_t s_rate_saved[3];
int s_mouse_log;                 /* PS3_MOUSE_LOG=1: a [mouse] log line per camera frame the mouse moved or turned */
struct MouseLog { bool on, fast, manual; float dx, dy, ty, tp, vy0, vp0; };
MouseLog s_ml;                   /* this free camera frame, for hook_free_frame's line */
/* GitHub #98 (2026-12-09): "a stun attack turns the camera very slowly for 1-2 s". During some of Cole's moves on an
 * enemy (a finisher, a stun, a takedown: player_set_state 0x00179CD4 / 0x0016CDCC give the move camera M its target,
 * 0x000980CC) the free camera driver func_00082964 does not run its input step 0x0007E0A4 (hook_free_cam): while the
 * player's camera request names M (request +0xA0, 0x00082AA8) it calls M's frame instead -- M = Cole's object +0x7C0
 * (built by 0x000947FC, vtable 0x00938F20, slot 2 = func_00097A08, the driver's call 0x00082B08). So the mouse was
 * not the camera's: the claim lapsed and the tee's stick share turned M as a stick -- M reads the right stick
 * (0x00097BE4) -> func_0008D7C8 (rates, from 0x00097C7C) -> a critically damped spring (omega 5, 0x00744490 + 0x160,
 * func_004F4128) that takes M's angles M+0x30 (yaw, pitch; the view's D+0x180 when M starts) to the stick's rate:
 * the stick's speed cap and a ~0.3 s ramp on top of the mouse-as-stick curve. M+0x50 is the spring's goal (its yaw
 * is set to M+0x30's yaw each frame, 0x00097BA0); M hands M+0x30 to the solver as the view's angles. Now, in direct
 * mode: M's stick read is taken by the mouse (the axes the mouse drove are hidden from it, as for the free camera)
 * and right after its rates the whole turn goes into M+0x30 and its goal M+0x50 together (ps3_mouse_turn_spring:
 * the spring keeps all of it), pitch in M's limits (0x007445E0), the view speed limit lifted for that driver frame
 * as for the free camera. The same 0.0008 rad a count as the free camera. M's own wind-down after the move (no stick
 * read) is the game's. PS3_MOUSE_MOVE_CAM=0: the old way (the mouse as a stick there). Only the free camera, the
 * aim camera and M read the right stick among the cameras (0x00097B74 is a second read whose values M never uses). */
constexpr uint32_t kLrMoveStick = 0x00097BE8, kLrMoveRate = 0x00097C80;
constexpr uint32_t kMAng = 0x30, kMGoal = 0x50;           /* M+0x30 yaw, +0x34 pitch; M+0x50 / +0x54 the goal's */
constexpr uint32_t kMovePitchLimits = 0x007445E0;         /* (min, max) floats, read-only data (M's 0x00744490 + 0x150) */
bool s_mouse_move = true;        /* PS3_MOUSE_MOVE_CAM=0 -> false */
bool s_mv_on;                    /* the move camera's stick read this frame took the mouse */
float s_mv_sens = 1.0f;
std::atomic<long long> s_mv_turns{0};

float wrap_pi(float a)
{
    const float pi = 3.14159265f, two_pi = 6.28318531f;
    while (a > pi) a -= two_pi;
    while (a < -pi) a += two_pi;
    return a;
}
float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

/* PS3_MOUSE_VIEW_LIMIT (GitHub #59: 1 = the game's view speed) and PS3_MOUSE_LOG: at the start, and once more
 * at the first free camera frame (a settings.ini line is in the environment only after main has started). */
void mouse_env()
{
    if (const char* e = getenv("PS3_MOUSE_VIEW_LIMIT")) s_mouse_fast = e[0] == '0';
    if (const char* e = getenv("PS3_MOUSE_LOG")) s_mouse_log = atoi(e);
    if (const char* e = getenv("PS3_MOUSE_MOVE_CAM")) s_mouse_move = e[0] != '0';   /* GitHub #98 */
}

/* This camera frame's motion; false = the mouse is not the camera's now (nothing taken). */
bool mouse_take(float* sens, float* aim_sens)
{
    float dx, dy;
    s_mt_dx = s_mt_dy = 0.0f;
    if (!cellPad_host_mouse_direct_take(&dx, &dy, sens, aim_sens)) return false;
    if (vm_read8(kGameInvX)) dx = -dx;     /* the game's own invert options, as for its stick */
    if (vm_read8(kGameInvY)) dy = -dy;
    s_mt_dx = dx; s_mt_dy = dy;
    return true;
}

void mouse_probe(const char* cam, uint32_t o, uint32_t fy, uint32_t fp, float y0, float p0, float y1, float p1,
                 float vy = 0.0f, float vp = 0.0f)
{
    static double last;
    const double t = now_s();
    if (t - last >= 10.0) {
        last = t;
        fprintf(stderr, "[mouse] summary t=%.4f: %lld camera frames, %lld turned by the mouse, %lld with the epsilon stick, mode %s\n",
                t, s_mt_frames.load(), s_mt_turns.load(), s_mt_epsn.load(), cellPad_host_mouse_mode() ? "direct" : "stick");
    }
    if (s_mouse_probe != 1) return;
    const float y2 = rdf(o + fy), p2 = rdf(o + fp);
    if (y0 == y2 && p0 == p2 && !s_mt_dx && !s_mt_dy) return;   /* nothing moved: no line */
    fprintf(stderr, "[mouse] t=%.4f %s %08X d=(%g,%g) manual=%d eps=%d yaw %.6f -> %.6f -> %.6f pitch %.6f -> %.6f -> %.6f view %.6f %.6f\n",
            now_s(), cam, o, (double)s_mt_dx, (double)s_mt_dy, s_mt_rate ? 1 : 0, s_mt_eps ? 1 : 0,
            (double)y0, (double)y1, (double)y2, (double)p0, (double)p1, (double)p2, (double)vy, (double)vp);
}

/* PS3_MOUSE_PROBE=1: who reads the camera stick (0x19609C: caller, stick, |x|+|y| it returned), who asks for the
 * right stick's recent magnitude (0x196508, arg 100), how the camera steps ran (7E0A4: bit 1 manual, 2 mouse
 * camera on, 4 epsilon stick, 0x10 D+0x1A8 "the stick turns", 0x20/0x40 the axes the game disabled (D+0x270:
 * x/y, func_0007ACE4), bits 8.. the state byte D+0x1E0; 98A00: 1 manual) -- one "[mouse] reads" line a second. */
struct MouseTally { uint32_t lr, arg; long long n, nz; float mx; };
MouseTally s_tally[24];
int s_tally_n;
double s_tally_t;
std::mutex s_tally_mu;
void mouse_tally(uint32_t lr, uint32_t arg, float v)
{
    if (s_mouse_probe != 1) return;
    std::lock_guard<std::mutex> g(s_tally_mu);
    MouseTally* e = nullptr;
    for (int i = 0; i < s_tally_n && !e; i++)
        if (s_tally[i].lr == lr && s_tally[i].arg == arg) e = &s_tally[i];
    if (!e && s_tally_n < 24) { e = &s_tally[s_tally_n++]; *e = MouseTally{lr, arg, 0, 0, 0.0f}; }
    if (e) { e->n++; if (v != 0.0f) e->nz++; if (v > e->mx) e->mx = v; }
    const double t = now_s();
    if (t - s_tally_t < 1.0) return;
    s_tally_t = t;
    char buf[2048];
    int k = snprintf(buf, sizeof buf, "[mouse] reads t=%.4f:", t);
    for (int i = 0; i < s_tally_n && k < (int)sizeof buf - 80; i++)
        k += snprintf(buf + k, sizeof buf - k, " %06X/%X n=%lld nz=%lld max=%.4g;", s_tally[i].lr, s_tally[i].arg,
                      s_tally[i].n, s_tally[i].nz, (double)s_tally[i].mx);
    fprintf(stderr, "%s\n", buf);
    s_tally_n = 0;
}

/* [spot] Go to saved spot with a saved camera (spot_go sets s_tpc_*): the camera is turned to the saved
 * target yaw/pitch with the mouse turn's own mechanism below, whatever the player plays with. Each free
 * camera frame the turn owed is the saved angle minus the camera's target now (absolute, so nothing is
 * lost on a frame where the game's manual branch does not run), carried into the target within the
 * view's reach as a mouse turn is; the manual branch is kept (the epsilon stick, pointing both ways so the
 * game counts both axes as turned and does not level the pitch) until the view itself has arrived --
 * the idle branch would set the target back to the view. Over when the view is there, after
 * kTpCamSecs, or as soon as the player turns the camera (mouse, stick) or aims. */
constexpr double kTpCamSecs = 3.0;
void tpc_end(const char* why)
{
    s_tpc_on.store(0, std::memory_order_relaxed);
    s_owe_yaw = s_owe_pitch = 0.0f;
    s_free_hold = 0.0f;
    fprintf(stderr, "[cheats] spot: camera turn over (%s) after %.2f s\n", why, now_s() - s_tpc_t0);
}
bool tpc_frame(uint32_t d, float y0, float p0, float vy, float vp, bool moved)   /* true: this frame turns */
{
    if (!s_tpc_on.load(std::memory_order_acquire)) return false;
    if (moved || s_tpc_cancel) { tpc_end("the player turned the camera"); return false; }
    if (now_s() - s_tpc_t0 > kTpCamSecs) { tpc_end("time"); return false; }
    const float gp = clampf(s_tpc_pitch, rdf(kFreePitchLimits), rdf(kFreePitchLimits + 4));
    float oy = wrap_pi(s_tpc_yaw - y0), op = gp - p0;
    if (oy > -1e-4f && oy < 1e-4f) oy = 0.0f;
    if (op > -1e-4f && op < 1e-4f) op = 0.0f;
    const float ey = wrap_pi(s_tpc_yaw - vy), ep = gp - vp;
    if (oy == 0.0f && op == 0.0f && ey > -0.005f && ey < 0.005f && ep > -0.005f && ep < 0.005f) {
        tpc_end("the view is there");
        return false;
    }
    (void)d;
    s_owe_yaw = oy;
    s_owe_pitch = op;
    s_free_hold = kFreeHold;
    s_eps_dx = oy > 0.0f ? -1.0f : 1.0f;   /* as a mouse turn of (dx, dy) owes (-dx, +dy) */
    s_eps_dy = op >= 0.0f ? 1.0f : -1.0f;
    return true;
}

/* func_0007E0A4, the free camera's input step (r3 = camera driver D). */
extern "C" void ilp_camera(void);     /* (input064) PS3_INPUT_PROBE, engine/libs/input/input_probe.inc */
extern "C" void ilp_tick(int enter);
extern "C" int  ilp_on(void);
static void hook_ilp_tick(struct ppu_context* ctx, ppu_hook_body body)   /* 0x0032E030, only while the probe is on */
{
    ilp_tick(1);
    ppu_hook_call(ctx, body);
    ilp_tick(0);
}
void hook_free_cam(struct ppu_context* ctx, ppu_hook_body body)
{
    ilp_camera();   /* (input064) the probe: which frame the camera step runs in */
    struct FpTurn {                       /* [first person] the player's own yaw and pitch go in, what he turned comes out */
        uint32_t cam; int aim;
        FpTurn(uint32_t c, int a) : cam(c), aim(a) { pc_fp_turn(cam, aim, 0); }
        ~FpTurn() { pc_fp_turn(cam, aim, 1); }
    } fp_turn((uint32_t)ctx->gpr[3], 0);
    if (ilp_on()) {   /* (input064) the probe: who runs the camera step (guest back chain, PPC64 ABI: LR at 16(sp)) */
        static int said;
        if (said < 2) {
            said++;
            const uint32_t sp0 = (uint32_t)ctx->gpr[1];
            const uint32_t sp1 = vm_read32(sp0 + 4), sp2 = sp1 ? vm_read32(sp1 + 4) : 0, sp3 = sp2 ? vm_read32(sp2 + 4) : 0;
            fprintf(stderr, "[inprobe] free camera step: return addresses up the guest stack %08X %08X %08X\n",
                    sp1 ? vm_read32(sp1 + 20) : 0, sp2 ? vm_read32(sp2 + 20) : 0, sp3 ? vm_read32(sp3 + 20) : 0);
        }
    }
    const uint32_t d = (uint32_t)ctx->gpr[3];
    float sens = 1.0f, aim = 1.0f;
    const bool on = gptr(d) && mouse_take(&sens, &aim);
    const bool moved = on && (s_mt_dx != 0.0f || s_mt_dy != 0.0f);
    const float y0 = gptr(d) ? rdf(d + kDYaw) : 0.0f, p0 = gptr(d) ? rdf(d + kDPitch) : 0.0f;
    const float vy0 = gptr(d) ? rdf(d + kDViewYaw) : 0.0f, vp0 = gptr(d) ? rdf(d + kDViewPitch) : 0.0f;   /* the probe */
    if (cellPad_host_mouse_direct_ready() != (s_mouse_tee ? 2 : 1)) {   /* the menu's Mouse entry: direct mode works */
        static int said;
        cellPad_host_mouse_direct_provider(s_mouse_tee ? 2 : 1);
        if (said++ < 4)
            fprintf(stderr, "[mouse] direct mouse camera: the free camera hook runs%s\n",
                    s_mouse_tee ? "; the mouse stays the right stick for the rest of the game" : "");
    }
    const bool tp = gptr(d) && tpc_frame(d, y0, p0, vy0, vp0, moved);   /* [spot] (false when no Go is turning it) */
    /* The turn owed: the game's view follows the target (D+0x1C0) only so fast, and after the step
     * func_00082964 keeps the target within +-0.2 rad of the view (0x00082FB8: G2+0x1E0/0x1F0), and once
     * the player stops (the idle branch) the target is set back to the view. A turn put into the target
     * all at once came out only partly (runs mouse-t1/t3: 100 counts 50%, 1600 counts 3%; a slow drag
     * 100%). So the turn is carried: each frame as much of it goes into the target as keeps it within
     * 0.19 rad of the view, and the manual branch is kept (the epsilon stick) while some is still owed
     * and for kFreeHold seconds after, until the view has caught up. Nothing is lost; the view turns as
     * fast as the game lets its camera follow. Dropped when the free camera stops running (aim).
     * (GitHub #59: that was the "floaty" flick. With the view speed limit lifted for the frame the turn is
     * given whole, below; this carried way is the fallback.) */
    if (moved) {
        const float k = kRadPerCount * sens;
        s_owe_yaw += -s_mt_dx * k;
        s_owe_pitch += s_mt_dy * k;
        s_free_hold = kFreeHold;
        s_eps_dx = s_mt_dx; s_eps_dy = s_mt_dy;
    }
    const bool keep = (on || tp) && (s_owe_yaw != 0.0f || s_owe_pitch != 0.0f || s_free_hold > 0.0f);
    if (s_free_hold > 0.0f) { const float dt = rdf(0x00A2C500u); s_free_hold -= dt > 0.001f && dt < 0.1f ? dt : dt >= 0.1f ? 0.1f : 0.001f; }   /* real time; it always ends */
    /* GitHub #59 (above kViewRate): the whole turn at once -- with the driver frame's hook there to end the
     * lift; not a saved spot's camera turn (the carried way, as it was) */
    const bool fast = s_mouse_fast && s_in_free_frame && on && !tp && gptr(d) && rdf(kViewRate) > 0.0f;
    const uint32_t out = (uint32_t)ctx->gpr[7];    /* -> the angles the step hands the solver */
    float ty = 0.0f, tpit = 0.0f;                  /* the turn put into the target this frame (the log) */
    s_mt_cam = keep ? CAM_FREE : CAM_NONE;
    s_mt_mask = on && s_mouse_tee ? CAM_FREE : CAM_NONE;   /* the motion is this camera's: not its stick too */
    s_mt_rate = s_mt_eps = false;
    s_aim_manual = false;            /* the aim camera starts again from its own next frame */
    ppu_hook_call(ctx, body);
    s_mt_cam = CAM_NONE;
    s_mt_mask = CAM_NONE;
    if (!gptr(d)) return;
    const float y1 = rdf(d + kDYaw), p1 = rdf(d + kDPitch);
    const bool manual = keep && s_mt_rate && vm_read32(d + kDManual) == 1;
    if (manual) {
        /* GitHub #27: an axis the game switched off (its manual branch zeroes that stick axis, func_0007ACE4:
         * the opening's tutorial locks the camera this way between and after its "look up/left/right" steps)
         * does not turn by the mouse either -- as for a stick, the turn on it is gone */
        const uint32_t off = vm_read32(d + kDAxesOff);
        if (off & 1u) s_owe_yaw = 0.0f;
        if (off & 2u) s_owe_pitch = 0.0f;
    }
    if (!manual) {
        s_owe_yaw = s_owe_pitch = 0.0f;             /* no player camera control now: as for a stick, nothing */
        s_free_hold = 0.0f;
    } else if ((s_owe_yaw != 0.0f || s_owe_pitch != 0.0f) && fast && gptr(out) &&
               vm_read32(out) == vm_read32(d + kDYaw) && vm_read32(out + 4) == vm_read32(d + kDPitch)) {
        /* all of it, into the target and into the solver's copy of it (the same bits: player control) */
        float y = y1, p = p1;
        ps3_mouse_turn_whole(&s_owe_yaw, &s_owe_pitch, 0, rdf(kFreePitchLimits), rdf(kFreePitchLimits + 4), &y, &p);
        ty = wrap_pi(y - y1); tpit = p - p1;
        wrf(d + kDYaw, y);
        wrf(d + kDPitch, p);
        wrf(out, y);
        wrf(out + 4, p);
        s_free_hold = kFreeHold;                    /* keeps the manual branch: the idle one sets in later, as before */
        s_mt_turns.fetch_add(1, std::memory_order_relaxed);
    } else if (s_owe_yaw != 0.0f || s_owe_pitch != 0.0f) {
        /* the carried way: within kLead of the view of the last frame (the solver sees it in the next frame) */
        float y = y1, p = p1;
        ps3_mouse_turn_lead(&s_owe_yaw, &s_owe_pitch, rdf(d + kDViewYaw), rdf(d + kDViewPitch), kLead,
                            rdf(kFreePitchLimits), rdf(kFreePitchLimits + 4), &y, &p);
        ty += wrap_pi(y - y1); tpit += p - p1;
        wrf(d + kDYaw, y);
        wrf(d + kDPitch, p);
        s_free_hold = kFreeHold;                    /* the view still has the last of it to follow */
        s_mt_turns.fetch_add(1, std::memory_order_relaxed);
    }
    /* the view follows the mouse's turn at once: no view speed limit for the rest of this driver frame (the
     * solver runs after this step returns) -- in the frames that turn by the mouse only, all three speeds
     * (looking up and down moves the camera in and out: with the distance's limit left on, the view fell
     * behind a fast pitch turn and the game took the target back to within 0.2 rad of it) */
    if (fast && manual && (ty != 0.0f || tpit != 0.0f) && !s_rate_lifted) {
        for (int i = 0; i < 3; i++) { s_rate_saved[i] = vm_read32(kViewRate + 4 * i); wrf(kViewRate + 4 * i, kViewRateFast); }
        s_rate_lifted = true;
    }
    s_ml = MouseLog{ on, fast, manual, s_mt_dx, s_mt_dy, ty, tpit, vy0, vp0 };
    s_mt_frames.fetch_add(1, std::memory_order_relaxed);
    if (s_mt_eps) s_mt_epsn.fetch_add(1, std::memory_order_relaxed);
    /* [spot] the camera's angles for Save this spot (host memory only; read on the menu's thread) */
    { const float cy = rdf(d + kDYaw), cp = rdf(d + kDPitch); uint32_t b;
      memcpy(&b, &cy, 4); s_cam_yaw_bits.store(b, std::memory_order_relaxed);
      memcpy(&b, &cp, 4); s_cam_pitch_bits.store(b, std::memory_order_relaxed);
      s_cam_t.store(now_s(), std::memory_order_release); }
    if (s_mouse_probe) mouse_probe("free", d, kDYaw, kDPitch, y0, p0, y1, p1, vy0, vp0);
    if (s_mouse_probe == 1)
        mouse_tally(kFnFreeCam, (manual ? 1u : 0u) | (on ? 2u : 0u) | (s_mt_eps ? 4u : 0u) |
                    (vm_read32(d + kDManual) == 1 ? 0x10u : 0u) | ((vm_read32(d + 0x270) & 3u) << 5) |
                    ((uint32_t)vm_read8(d + 0x1E0) << 8),
                    fabsf(s_mt_dx) + fabsf(s_mt_dy));
}

/* func_00098A00, the aim camera (r3 = aim camera A), once a frame while aiming. It makes the aim (and
 * Cole's aim direction) from A+0x254/0x258 later in the same call, so the turn goes in BEFORE the game's
 * step (same frame): gated on its manual path having run in its previous frame (s_aim_manual, reset by
 * every free camera frame), as a stick's would be; the game then integrates its stick rate on top and
 * keeps the pitch within its limits (the soft limit in func_0008D7C8). */
void hook_aim_cam_step(struct ppu_context* ctx, ppu_hook_body body);
void hook_aim_cam(struct ppu_context* ctx, ppu_hook_body body)
{
    const uint32_t a = (uint32_t)ctx->gpr[3];
    pc_fp_turn(a, 1, 0);
    hook_aim_cam_step(ctx, body);
    pc_fp_turn(a, 1, 1);
    pc_guns_game_view(ctx, 0);            /* [guns] the shots that wait for this frame's camera */
}
void hook_aim_cam_step(struct ppu_context* ctx, ppu_hook_body body)
{
    s_aim_zoom = scope_zoom();
    if (!s_mouse_hook) { fov_mode_body(ctx, body, kModeAim, false); return; }   /* [fov] alone (PS3_MOUSE_CAM_HOOK=0) */
    const uint32_t a = (uint32_t)ctx->gpr[3];
    float sens = 1.0f, aim = 1.0f;
    const bool on = gptr(a) && mouse_take(&sens, &aim);
    aim /= s_aim_zoom;               /* [guns] in the scope the same hand motion crosses the picture as fast */
    const bool moved = on && (s_mt_dx != 0.0f || s_mt_dy != 0.0f);
    s_owe_yaw = s_owe_pitch = 0.0f;  /* the free camera's carried turn ends with it */
    s_free_hold = 0.0f;
    if (s_tpc_on.load(std::memory_order_relaxed)) tpc_end("aiming");   /* [spot] the player aims: his camera */
    if (!gptr(a)) { fov_mode_body(ctx, body, kModeAim, false); return; }   /* [fov] its field of view */
    const float y0 = rdf(a + kAYaw), p0 = rdf(a + kAPitch);
    if (moved && s_aim_manual) {
        const float k = kRadPerCount * kAimViewRatio * aim;
        wrf(a + kAYaw, wrap_pi(y0 - s_mt_dx * k));
        wrf(a + kAPitch, clampf(p0 - s_mt_dy * k, rdf(a + kAPitchMin), rdf(a + kAPitchMax)));
        s_mt_turns.fetch_add(1, std::memory_order_relaxed);
    }
    { float ty = rdf(a + kAYaw), tp = rdf(a + kAPitch); if (pc_guns_test_aim(a, &ty, &tp)) { wrf(a + kAYaw, wrap_pi(ty)); wrf(a + kAPitch, clampf(tp, rdf(a + kAPitchMin), rdf(a + kAPitchMax))); } }   /* [guns] a test run's own aim */
    const float y1 = rdf(a + kAYaw), p1 = rdf(a + kAPitch);
    s_mt_cam = CAM_AIM;              /* watch for its manual path whether or not the mouse moved */
    s_mt_mask = on && s_mouse_tee ? CAM_AIM : CAM_NONE;
    s_mt_rate = s_mt_eps = false;
    fov_mode_body(ctx, body, kModeAim, false);   /* [fov] the game's step, with its field of view */
    s_mt_cam = CAM_NONE;
    s_mt_mask = CAM_NONE;
    s_aim_manual = s_mt_rate;
    s_mt_frames.fetch_add(1, std::memory_order_relaxed);
    if (s_mouse_log && moved)
        fprintf(stderr, "[mouse] log t=%.4f aim  in=(%g,%g) counts, turn (%+.5f,%+.5f) rad, yaw %.5f -> %.5f pitch %.5f -> %.5f, manual=%d\n",
                now_s(), (double)s_mt_dx, (double)s_mt_dy, (double)wrap_pi(y1 - y0), (double)(p1 - p0), (double)y0,
                (double)rdf(a + kAYaw), (double)p0, (double)rdf(a + kAPitch), s_aim_manual ? 1 : 0);
    if (s_mouse_probe) mouse_probe("aim", a, kAYaw, kAPitch, y0, p0, y1, p1);
    mouse_tally(kFnAimCam, (s_aim_manual ? 1u : 0u) | (on ? 2u : 0u), fabsf(s_mt_dx) + fabsf(s_mt_dy));
}

/* GitHub #98: the move camera M (r31 = M in func_00097A08, kept across its call of the rates) turns by the mouse
 * motion its stick read took (hook_cam_stick), right after its rates and before its spring reads M+0x30 / +0x50
 * (0x00097CC4..0x00097CE8): angles and goal together, so the spring keeps the whole turn. */
void move_cam_turn(struct ppu_context* ctx)
{
    const uint32_t m = (uint32_t)ctx->gpr[31];
    if (!s_mv_on || !gptr(m) || (uint32_t)ctx->gpr[28] != m) return;
    if (s_mt_dx == 0.0f && s_mt_dy == 0.0f) return;
    const float k = kRadPerCount * s_mv_sens;
    float y = rdf(m + kMAng), p = rdf(m + kMAng + 4), gy = rdf(m + kMGoal), gp = rdf(m + kMGoal + 4);
    const float y0 = y, p0 = p;
    ps3_mouse_turn_spring(-s_mt_dx * k, s_mt_dy * k, rdf(kMovePitchLimits), rdf(kMovePitchLimits + 4), &y, &p, &gy, &gp);
    wrf(m + kMAng, y);
    wrf(m + kMAng + 4, p);
    wrf(m + kMGoal, gy);
    wrf(m + kMGoal + 4, gp);
    /* the view follows at once, as for the free camera: no view speed limit for the rest of this driver frame */
    if (s_mouse_fast && s_in_free_frame && !s_rate_lifted && rdf(kViewRate) > 0.0f) {
        for (int i = 0; i < 3; i++) { s_rate_saved[i] = vm_read32(kViewRate + 4 * i); wrf(kViewRate + 4 * i, kViewRateFast); }
        s_rate_lifted = true;
    }
    if (s_mv_turns.fetch_add(1, std::memory_order_relaxed) == 0)
        fprintf(stderr, "[mouse] move camera (a finisher / stun on an enemy): the mouse turns it directly (GitHub #98)\n");
    if (s_mouse_log)
        fprintf(stderr, "[mouse] log t=%.4f move in=(%g,%g) counts, yaw %.5f -> %.5f pitch %.5f -> %.5f\n", now_s(),
                (double)s_mt_dx, (double)s_mt_dy, (double)y0, (double)y, (double)p0, (double)p);
}

/* func_0008D7C8 (stick -> target turn rates): called by a camera's manual path only. */
void hook_cam_rate(struct ppu_context* ctx, ppu_hook_body body)
{
    const uint32_t lr = (uint32_t)ctx->lr;
    ppu_hook_call(ctx, body);
    if ((s_mt_cam == CAM_FREE && lr == kLrFreeRate) || (s_mt_cam == CAM_AIM && lr == kLrAimRate)) s_mt_rate = true;
    if (s_aim_zoom > 1.0f && lr == kLrAimRate && gptr((uint32_t)ctx->gpr[1])) {
        /* [guns] the scope: the stick turns as much slower as the picture is nearer. The two rates it wants (rad/s) are in the aim
         * camera's own frame, sp + 0xAC and + 0xB0 (the pointers it passes at 0x000993C4 / C8) */
        for (uint32_t o = 0xACu; o <= 0xB0u; o += 4u) {
            const uint32_t at = (uint32_t)ctx->gpr[1] + o; const float v = rdf(at);
            if (std::isfinite(v)) wrf(at, v / s_aim_zoom);
        }
    }
    if (s_mt_cam == CAM_MOVE && lr == kLrMoveRate) {   /* GitHub #98 */
        s_mt_cam = CAM_NONE;
        move_cam_turn(ctx);
        s_mv_on = false;
    }
}

/* ---- [map] World Map panning (the menu's Controls page; 2026-11-21) ----------------------------------------
 * How the World Map pans (static, EBOOT v1.04): the map is a map display widget (SMapDisplayData; its
 * properties at 0x0095D24C..: VIEW_CENTER +0x320 (vector), VIEW_RADIUS +0x330 (the zoom), VIEW_HEADING
 * +0x334, MAP_DISPLAY_KIND +0x34C, IS_MINIMAP = kind == 1; the World Map is kind 0). Nothing native moves the
 * view: the only writers of VIEW_CENTER / VIEW_RADIUS are their property setters func_0049EA80 (stvx v2 ->
 * +0x320) / func_004A0AAC (f1, held in the game's limits -> +0x330), which native code calls only to frame a
 * mission (0x45C5E0..0x45C830); every other change is the game's own script through the property table (an
 * indirect call). The script reads the stick through the joystick object's properties: X func_00196C08
 * (pad+0x04), Y func_00196C14 (pad+0x08), the left stick's magnitude func_00196C20 (pad+0x0C); the keys
 * (WASD) drive the same left stick in cellPad.
 * With no hook slot (no new lift) the engine's indirect-call registry (ppu_register_function) takes a wrapper
 * for each of the five:
 *   "the big map is up": a display that is not the minimap moved in the last 0.5 s, or moved after the last
 *     free-camera frame and no free-camera frame since (the game stands still under the map);
 *   while it is, the stick reads come back x PS3_MAP_SPEED (a controller) or x PS3_MAP_KEY_SPEED (the keys
 *     moved the left stick: cellPad_host_left_keys), 0.05 .. 4;
 *   PS3_MAP_ALT_MK=1 ("Alternate Mouse & Keyboard Map Panning"): cellPad gives the map the mouse
 *     (cellPad_host_map_claim / _take: no right stick, no wheel buttons while it is up), and the view moves
 *     directly -- no smoothing, no acceleration: VIEW_CENTER is written here from the mouse motion (540 px =
 *     one view radius x PS3_MAP_MOUSE_SPEED) and the keys (one radius a second x PS3_MAP_KEY_SPEED); the
 *     script sees the keys centred, and its own small centre moves are dropped (it keeps its centre near Cole
 *     and sends it again every frame; a jump against its previous value -- a waypoint, the map opening --
 *     still goes through). The wheel zooms: each notch x0.85 (up = in) on the radius the script asked for;
 *     back to the game's own zoom when the map closes.
 *   Shift held with the keys: their speed x2 (both modes); on the map Shift presses nothing else (cellPad).
 * Nothing is installed while all is default. PS3_MAP_SPEED_LOG=1: a [map] line a second. */
typedef void (*map_fn)(struct ppu_context*);
extern "C" void ppu_register_function(uint64_t addr, map_fn fn);   /* runtime/ppu/ppu_loader.cpp */
extern "C" void cellPad_host_map_claim(int on);                     /* libs/input/cellPad.c [map] */
extern "C" int  cellPad_host_map_take(float* dx, float* dy, float* wheel);
extern "C" int  cellPad_host_left_keys(void);
extern "C" void cellPad_host_map_up(int on);                        /* Shift = x2 on the map, and nothing else */
extern "C" int  cellPad_host_map_shift(void);
extern "C" int  cellPad_host_left_keys_dir(float* x, float* y);   /* the keys' left stick, -1..1 (y + = down) */
constexpr uint32_t kFnMapCenterSet = 0x0049EA80, kFnMapRadiusSet = 0x004A0AAC;
constexpr uint32_t kFnJoyX = 0x00196C08, kFnJoyY = 0x00196C14, kFnJoyMag = 0x00196C20;
constexpr uint32_t kMapRadius = 0x330, kMapKind = 0x34C;
std::atomic<float> s_map_k{1.0f}, s_map_kkey{1.0f}, s_map_kmouse{1.0f};
std::atomic<bool> s_map_alt{false};
std::atomic<bool> s_map_game{false};      /* a guest hook has run: the game module is in and registered */
std::atomic<bool> s_map_in{false};        /* the wrappers are in the registry */
std::atomic<double> s_map_seen{-10.0};    /* when a big map last moved (now_s) */
std::atomic<double> s_map_play{-10.0};    /* the last free-camera frame (now_s) */
std::atomic<uint32_t> s_map_disp{0};      /* that big map's display */
map_fn s_map_orig[5];
int s_map_log;
bool s_map_was_up;
float s_map_slx, s_map_sly; uint32_t s_map_sdisp;   /* the script's own last centre (0: none since the map opened) */
float s_map_sg[2] = { 1.0f, 1.0f };       /* the follow stick's sign per screen axis (flipped if the script ran away) */
int s_map_rise[2]; float s_map_elast[2];  /* frames its error grew with no input, the last error */
bool s_map_input;                         /* the direct pan moved the view this frame */
bool s_map_pad_moving;                    /* a controller stick moves the map (alt mode: the script pans) */
float s_map_zoom = 1.0f, s_map_rscript;   /* the wheel's zoom on the script's radius; the script's last radius */
constexpr uint32_t kMapCenter = 0x320, kMapHeading = 0x334;
constexpr float kMapKeyRate = 1.0f;       /* WASD at 100%: the view radius per second */
constexpr float kMapPxRef = 540.0f;       /* mouse at 100%: this many px move the view by its radius */
double s_map_mt;                          /* its last take */
std::atomic<long long> s_map_n_set{0}, s_map_n_read{0}, s_map_n_scaled{0};

bool map_defaults() { return s_map_k.load() == 1.0f && s_map_kkey.load() == 1.0f && !s_map_alt.load(); }

bool map_up()
{
    const double t = now_s(), seen = s_map_seen.load(std::memory_order_relaxed), play = s_map_play.load(std::memory_order_relaxed);
    return t - seen < 0.5 || (seen > play && t - play > 0.25);
}

void map_tick_log()
{
    static double last;
    if (s_map_log != 1) return;
    const double t = now_s();
    if (t - last < 1.0) return;
    last = t;
    fprintf(stderr, "[map] t=%.2f pad x%.2f keys x%.2f mouse x%.2f alt %d zoom %.2f big map %s: %lld view moves, %lld stick reads, %lld scaled\n",
            t, (double)s_map_k.load(), (double)s_map_kkey.load(), (double)s_map_kmouse.load(), s_map_alt.load() ? 1 : 0,
            (double)s_map_zoom, map_up() ? "up" : "not up", s_map_n_set.exchange(0), s_map_n_read.exchange(0), s_map_n_scaled.exchange(0));
}

void map_radius_write(struct ppu_context* live, uint32_t disp, float r)   /* through the game's setter (its limits) */
{
    if (!gptr(disp) || !s_map_orig[1] || !live) return;
    struct ppu_context c = *live;   /* a leaf: r3, f1, and the caller's r1 / r2 */
    c.gpr[3] = disp; c.fpr[1] = (double)r;
    s_map_orig[1](&c);
}

/* Once a frame-ish (the X read; at most every 4 ms): open/close, the mouse, the wheel. */
void map_frame(struct ppu_context* ctx)
{
    const bool up = map_up();
    const bool alt = s_map_alt.load(std::memory_order_relaxed);
    const uint32_t disp = s_map_disp.load(std::memory_order_relaxed);
    if (up != s_map_was_up) {
        s_map_was_up = up;
        fprintf(stderr, "[map] the World Map is %s\n", up ? "up" : "closed");
        if (!up) {
            if (s_map_zoom != 1.0f && s_map_rscript > 0.0f) map_radius_write(ctx, disp, s_map_rscript);
            s_map_zoom = 1.0f;
            cellPad_host_map_claim(0);
            cellPad_host_map_up(0);
            s_map_sdisp = 0;
            s_map_sg[0] = s_map_sg[1] = 1.0f; s_map_rise[0] = s_map_rise[1] = 0;
        }
    }
    if (up) cellPad_host_map_up(1);
    if (!up || !alt) { if (!alt && s_map_zoom != 1.0f) { map_radius_write(ctx, disp, s_map_rscript); s_map_zoom = 1.0f; } return; }
    const double t = now_s();
    if (t - s_map_mt < 0.004) return;
    float dt = (float)((t - s_map_mt) * 1000.0);
    s_map_mt = t;
    if (dt > 100.0f) dt = 100.0f;
    cellPad_host_map_claim(1);
    float dx = 0, dy = 0, w = 0;
    cellPad_host_map_take(&dx, &dy, &w);
    /* the direct pan (Anthony 2026-11-21: no smoothing, no acceleration): the mouse moves the view by
     * how far it moved, the keys at a steady rate; written into VIEW_CENTER ourselves, the script's own stick
     * reads see the keys as centred (map_stick_read) */
    float kx = 0.0f, ky = 0.0f;
    const bool keys = cellPad_host_left_keys_dir(&kx, &ky) != 0;
    s_map_input = false;
    if (gptr(disp) && (dx != 0.0f || dy != 0.0f || keys)) {
        const float r = rdf(disp + kMapRadius);
        if (r > 0.0f) {
            const float um = r / kMapPxRef * s_map_kmouse.load(std::memory_order_relaxed);
            const float uk = r * kMapKeyRate * s_map_kkey.load(std::memory_order_relaxed) * (cellPad_host_map_shift() ? 2.0f : 1.0f) * dt / 1000.0f;
            const float sx = dx * um + kx * uk, sy = -dy * um - ky * uk;   /* screen right / up */
            const float h = rdf(disp + kMapHeading);
            const float c = cosf(h), sn = sinf(h);
            const float wx = sx * sn + sy * c, wy = -sx * c + sy * sn;   /* Anthony's tests 2026-11-21 (heading pi/2): screen right = world +x, up = +y */
            wrf(disp + kMapCenter, rdf(disp + kMapCenter) + wx);
            wrf(disp + kMapCenter + 4, rdf(disp + kMapCenter + 4) + wy);
            s_map_input = true;
            static int said;
            if (said++ < 3)
                fprintf(stderr, "[map] direct pan: centre (%g, %g, %g) radius %g heading %g, moved (%g, %g)\n",
                        (double)rdf(disp + kMapCenter), (double)rdf(disp + kMapCenter + 4), (double)rdf(disp + kMapCenter + 8),
                        (double)r, (double)h, (double)wx, (double)wy);
        }
    }
    if (w != 0.0f && gptr(disp) && s_map_rscript > 0.0f) {
        float z = s_map_zoom * powf(0.85f, w);
        z = z < 0.05f ? 0.05f : z > 20.0f ? 20.0f : z;
        map_radius_write(ctx, disp, s_map_rscript * z);
        const float got = rdf(disp + kMapRadius);           /* the game's limits may have held it */
        if (got > 0.0f) z = got / s_map_rscript;
        s_map_zoom = z;
    }
}

void map_center_set(struct ppu_context* ctx)   /* func_0049EA80: r3 the display, v2 the new centre */
{
    const uint32_t disp = (uint32_t)ctx->gpr[3];
    if (gptr(disp)) {
        const int32_t kind = (int32_t)vm_read32(disp + kMapKind);
        if (kind != 1) {
            s_map_seen.store(now_s(), std::memory_order_relaxed);
            s_map_disp.store(disp, std::memory_order_relaxed);
            if (s_map_rscript <= 0.0f) s_map_rscript = rdf(disp + kMapRadius);
            s_map_n_set.fetch_add(1, std::memory_order_relaxed);
            static int32_t said[4] = { 1, 1, 1, 1 };   /* each display kind once (1, the minimap, never) */
            for (int i = 0; i < 4; i++) {
                if (said[i] == kind) break;
                if (said[i] == 1) { said[i] = kind; fprintf(stderr, "[map] a map view moved: display %08X, kind %d\n", disp, kind); break; }
            }
        }
    }
    if (s_map_alt.load(std::memory_order_relaxed) && s_map_was_up && gptr(disp) && disp == s_map_disp.load(std::memory_order_relaxed) &&
        !s_map_pad_moving) {
        /* the direct pan owns the view: the script's small moves (its momentum, an old target) are dropped;
         * a jump (a waypoint, the map opening on Cole) still goes through */
        uint32_t vb[4]; memcpy(vb, &ctx->vr[2], 16);
        const float r = rdf(disp + kMapRadius);
        float nx, ny; { uint32_t u = __builtin_bswap32(vb[0]); memcpy(&nx, &u, 4); u = __builtin_bswap32(vb[1]); memcpy(&ny, &u, 4); }
        /* against the script's OWN last centre, not the view: it keeps its own (near Cole) and sends it again and
         * again, which once the view had gone far looked like a jump and snapped it back (Anthony 2026-11-21) */
        float& lx = s_map_slx; float& ly = s_map_sly; uint32_t& ldisp = s_map_sdisp;
        const bool first = ldisp != disp;
        const float ddx = nx - lx, ddy = ny - ly;
        lx = nx; ly = ny; ldisp = disp;
        if (!first && r > 0.0f && ddx * ddx + ddy * ddy < 0.25f * r * r) { map_tick_log(); return; }
    }
    s_map_orig[0](ctx);
    map_tick_log();
}

void map_radius_set(struct ppu_context* ctx)   /* func_004A0AAC: r3 the display, f1 the radius the script wants */
{
    const uint32_t disp = (uint32_t)ctx->gpr[3];
    if (gptr(disp) && (int32_t)vm_read32(disp + kMapKind) != 1) {
        s_map_rscript = (float)ctx->fpr[1];
        if (s_map_zoom != 1.0f) ctx->fpr[1] = (double)(float)(s_map_rscript * s_map_zoom);
    }
    s_map_orig[1](ctx);
}

template <int I> void map_stick_read(struct ppu_context* ctx)   /* the joystick's X / Y / magnitude -> f1 */
{
    s_map_orig[I](ctx);
    if (I == 2) map_frame(ctx);
    if (!s_map_was_up) return;
    s_map_n_read.fetch_add(1, std::memory_order_relaxed);
    const bool keys = cellPad_host_left_keys() != 0;
    const float k = (keys ? s_map_kkey : s_map_k).load(std::memory_order_relaxed) * (keys && cellPad_host_map_shift() ? 2.0f : 1.0f) *
                    (s_map_alt.load(std::memory_order_relaxed) ? s_map_zoom : 1.0f);
    const float v = (float)ctx->fpr[1];
    float out = v * k;
    if (s_map_alt.load(std::memory_order_relaxed)) {
        if (I == 2) s_map_pad_moving = !keys && v != 0.0f;
        if (!s_map_pad_moving) {
            /* The follow stick (Anthony 2026-11-21: markers went to Cole). The script keeps its own centre -- its
             * cursor, where a marker goes -- and moves it only by the stick, so it is steered after the view: the
             * stick it reads points from its centre (its last send) to the view's, full past a quarter of the
             * radius, proportional below, nothing within 0.2%. The view stays the direct pan's (no smoothing);
             * the script's cursor catches up a moment after the mouse or the keys stop. */
            out = 0.0f;
            const uint32_t disp = s_map_disp.load(std::memory_order_relaxed);
            const float r = gptr(disp) ? rdf(disp + kMapRadius) : 0.0f;
            if (r > 0.0f && s_map_sdisp == disp) {
                const float ex = rdf(disp + kMapCenter) - s_map_slx, ey = rdf(disp + kMapCenter + 4) - s_map_sly;
                const float h = rdf(disp + kMapHeading), c = cosf(h), sn = sinf(h);
                float sx = (ex * sn - ey * c), sy = (ex * c + ey * sn);   /* world -> screen (the pan's inverse) */
                if (I == 2) {   /* once a frame: a script that runs away from the view has that axis backwards */
                    const float e[2] = { sx, sy };
                    for (int a = 0; a < 2; a++) {
                        const float m = fabsf(e[a]);
                        if (!s_map_input && m > r * 0.01f && m > s_map_elast[a] * 1.01f) {
                            if (++s_map_rise[a] >= 10) {
                                s_map_sg[a] = -s_map_sg[a]; s_map_rise[a] = 0;
                                fprintf(stderr, "[map] follow stick: screen axis %c flipped (the script moved away)\n", a ? 'y' : 'x');
                            }
                        } else if (m < s_map_elast[a]) s_map_rise[a] = 0;
                        s_map_elast[a] = m;
                    }
                }
                const float g = 4.0f / r;
                sx *= g * s_map_sg[0]; sy *= g * s_map_sg[1];
                if (fabsf(ex) < r * 0.002f && fabsf(ey) < r * 0.002f) sx = sy = 0.0f;
                const float m = sqrtf(sx * sx + sy * sy);
                if (m > 1.0f) { sx /= m; sy /= m; }
                out = I == 2 ? sx : I == 3 ? sy : (m > 1.0f ? 1.0f : m);
            }
        }
    }
    if (out == v) return;
    ctx->fpr[1] = (double)out;
    if (s_map_n_scaled.fetch_add(1, std::memory_order_relaxed) == 0) {
        static bool said;
        if (!said) { said = true; fprintf(stderr, "[map] the map's stick reads now scaled (first: %s %g -> %g)\n", I == 2 ? "X" : I == 3 ? "Y" : "magnitude", (double)v, (double)out); }
    }
}

void map_install()   /* once, after a guest hook ran; only when something is not default */
{
    if (s_map_in.load() || !s_map_game.load() || map_defaults()) return;
    static std::mutex mu;
    std::lock_guard<std::mutex> g(mu);
    if (s_map_in.load()) return;
    const uint32_t addr[5] = { kFnMapCenterSet, kFnMapRadiusSet, kFnJoyX, kFnJoyY, kFnJoyMag };
    for (int i = 0; i < 5; i++) {
        s_map_orig[i] = (map_fn)ps3_module_ppu_fn(addr[i]);
        if (!s_map_orig[i]) { fprintf(stderr, "[map] the game has no function at 0x%08X: map panning options off\n", addr[i]); return; }
    }
    ppu_register_function(kFnMapCenterSet, map_center_set);
    ppu_register_function(kFnMapRadiusSet, map_radius_set);
    ppu_register_function(kFnJoyX, map_stick_read<2>);
    ppu_register_function(kFnJoyY, map_stick_read<3>);
    ppu_register_function(kFnJoyMag, map_stick_read<4>);
    s_map_in.store(true);
    fprintf(stderr, "[map] World Map panning options in\n");
}

float map_k_parse(const char* v)
{
    float k = v && v[0] ? (float)atof(v) : 1.0f;
    if (!(k > 0.0f)) k = 1.0f;
    return k < 0.05f ? 0.05f : k > 4.0f ? 4.0f : k;
}
int map_speed_apply(const char* v) { s_map_k.store(map_k_parse(v)); fprintf(stderr, "[map] controller map speed x%.2f\n", (double)s_map_k.load()); map_install(); return 1; }
int map_key_speed_apply(const char* v) { s_map_kkey.store(map_k_parse(v)); fprintf(stderr, "[map] WASD map speed x%.2f\n", (double)s_map_kkey.load()); map_install(); return 1; }
int map_mouse_speed_apply(const char* v) { s_map_kmouse.store(map_k_parse(v)); fprintf(stderr, "[map] mouse map speed x%.2f\n", (double)s_map_kmouse.load()); return 1; }
int map_alt_apply(const char* v)
{
    s_map_alt.store(v && v[0] == '1');
    if (!s_map_alt.load()) cellPad_host_map_claim(0);
    fprintf(stderr, "[map] alternate mouse & keyboard map panning %s\n", s_map_alt.load() ? "on" : "off");
    map_install();
    return 1;
}

void map_game_ran(struct ppu_context* ctx, bool free_frame)   /* from the gameplay hooks: the module is in */
{
    static bool env;
    if (!env) {
        env = true;
        s_map_log = getenv("PS3_MAP_SPEED_LOG") ? atoi(getenv("PS3_MAP_SPEED_LOG")) : 0;
        if (const char* e = getenv("PS3_MAP_SPEED")) s_map_k.store(map_k_parse(e));
        if (const char* e = getenv("PS3_MAP_KEY_SPEED")) s_map_kkey.store(map_k_parse(e));
        if (const char* e = getenv("PS3_MAP_MOUSE_SPEED")) s_map_kmouse.store(map_k_parse(e));
        if (const char* e = getenv("PS3_MAP_ALT_MK")) s_map_alt.store(e[0] == '1');
    }
    if (free_frame) { s_map_play.store(now_s(), std::memory_order_relaxed); if (s_map_was_up && s_map_in.load()) map_frame(ctx); }
    if (!s_map_game.load(std::memory_order_relaxed)) s_map_game.store(true);
    if (!s_map_in.load(std::memory_order_relaxed) && !map_defaults()) map_install();
}

/* func_0019609C, the camera stick (r4 = 1 the right stick; r5, r6 = where x|x|, y|y| go). */
void hook_cam_stick(struct ppu_context* ctx, ppu_hook_body body)
{
    map_game_ran(ctx, false);   /* [map] */
    const uint32_t lr = (uint32_t)ctx->lr, which = (uint32_t)ctx->gpr[4];
    const uint32_t px = (uint32_t)ctx->gpr[5], py = (uint32_t)ctx->gpr[6];
    ppu_hook_call(ctx, body);
    if (s_mouse_probe == 1 && gptr(px) && gptr(py)) mouse_tally(lr, which, fabsf(rdf(px)) + fabsf(rdf(py)));
    if (lr == kLrMoveStick && which == 1 && s_mouse_move) {   /* GitHub #98: the move camera's stick read */
        float aim = 1.0f;
        s_mv_on = mouse_take(&s_mv_sens, &aim);   /* keeps the mouse the camera's while the move camera runs */
        s_mt_cam = CAM_MOVE;                      /* its rates come next: hook_cam_rate turns it */
        s_mt_mask = s_mv_on && s_mouse_tee ? CAM_MOVE : CAM_NONE;
    }
#ifdef PS3_MOUSE_CAMERA_HAVE_TEE
    /* the tee: the camera that turns by the mouse itself does not get it as stick deflection too; the axes
     * the mouse did not drive (a pad, the keys) stay as the game read them */
    if (which == 1 && gptr(px) && gptr(py) &&
        ((s_mt_mask == CAM_FREE && lr == kLrFreeStick) || (s_mt_mask == CAM_AIM && lr == kLrAimStick) ||
         (s_mt_mask == CAM_MOVE && lr == kLrMoveStick))) {
        const int ax = cellPad_host_mouse_stick_axes();
        if (ax & 1) wrf(px, 0.0f);
        if (ax & 2) wrf(py, 0.0f);
    }
#endif
    if (s_mt_mask == CAM_MOVE) s_mt_mask = CAM_NONE;
    if (s_mt_cam == CAM_FREE && lr == kLrFreeStick && which == 1 && gptr(px) && gptr(py) &&
        (rdf(px) != 0.0f || rdf(py) != 0.0f) && s_tpc_on.load(std::memory_order_relaxed))
        s_tpc_cancel = true;                    /* [spot] the player's own stick: the saved camera's turn ends */
    if (s_mt_cam == CAM_FREE && lr == kLrFreeStick && which == 1 && gptr(px) && gptr(py) &&
        rdf(px) == 0.0f && rdf(py) == 0.0f) {   /* the stick is centred */
        /* pointing where the mouse moved: the game's stick axis snap (within 15 deg of an axis = that
         * axis only) then marks the axes the player turned (D+0x1E4 yaw / 0x1E5 pitch) as for a stick;
         * with pitch unmarked it levels the pitch back to its default (run mouse-t4) */
        const float n = sqrtf(s_eps_dx * s_eps_dx + s_eps_dy * s_eps_dy);
        wrf(px, n > 0.0f ? kStickEps * s_eps_dx / n : kStickEps);
        wrf(py, n > 0.0f ? kStickEps * s_eps_dy / n : 0.0f);
        s_mt_eps = true;
    }
}

/* ---- Field of view (PS3_FOV) and gameplay-or-cutscene for the renderer (2026-11-13, agent dofov; NOTES.md
 * "Depth of field and field of view") ---------------------------------------------------------------------
 * How the game sets its field of view (static, EBOOT v1.04; the run evidence is in NOTES.md):
 *   The render camera C (the free camera driver's D+0x108 = the aim camera's A+0x108; every camera mode drives
 *   it): C+0x29C the vertical field of view in use (rad: 0.9 in free play, 0.5 aiming), C+0x2A4 the aspect,
 *   C+0x2A8 / C+0x2AC tan of the half fov across / up, C+0x2CC the fov it moves to, C+0x2D0 how fast,
 *   C+0x2B0 its level-of-detail factor.
 *   SetFov 0x0047D820(C, f1): if f1 != C+0x29C: C+0x29C = f1, C+0x2AC = tan(f1 / 2), C+0x2A8 = that x C+0x2A4,
 *     then its vtable +0x6C and +0x70 (projection and frustum again). Its callers: SetFovNow (a tail jump) and
 *     the camera's update 0x00480750 (a virtual), which moves C+0x29C to C+0x2CC and then, every frame, runs
 *     0x0047D8EC: the LOD factor C+0x2B0 = K / C+0x29C (x the scene's own factors).
 *   SetFovNow 0x0047D8D8(C, f1): C+0x2CC = f1, C+0x2D4 = 0, then SetFov. SetFovTarget 0x0047D018(C, f1 fov,
 *     f2 rate): C+0x2CC, C+0x2D0 (the free camera only, from 0x00082B44).
 *   The camera modes (vtable slot 3 = the frame, r3 = the mode, +0x108 its camera; slot 2 = the start, r4 =
 *     the camera it takes over): the free camera 0x00082964 reads C+0x29C each frame, moves it towards what its
 *     camera volume asks for (FIELD_OF_VIEW, FOV_LIMITS, FOV_SMOOTHING) and asks SetFovTarget (or SetFovNow on
 *     a cut); the aim camera 0x00098A00 keeps its own A+0x25C (taken from C+0x29C by its start 0x00099B68) and
 *     asks SetFovNow every frame; 0x00090188 (start 0x0008BEB4 keeps C+0x29C at +0x124), 0x000926B0 (via
 *     0x000915D8), 0x000931DC (via 0x0009298C) and 0x00093B34 ask SetFovNow; 0x0008DC94 asks nothing.
 *   Readers that follow the camera: the 27 readers of C+0x2A8 / C+0x2AC (projection, the PPU frustum, the
 *     render walk's camera copy 0x0048E980 <- C: fov, aspect, near, far), the render walk's LOD picks
 *     0x002EEC20 (a level by the fov) and 0x002F1C08 (K / fov) on the copy's +0x29C, 0x0047D8EC above.
 * What PS3_FOV = p percent (100 = the game's) changes: every gameplay camera is k times wider in tan(fov / 2),
 * k = tan(p x 0.45) / tan(0.45) -- the free camera's 0.9 rad becomes p% of 0.9, and aiming keeps the game's
 * zoom tan(aim) / tan(free) exactly. The camera then truly holds the wider fov (C+0x29C): projection, frustum
 * culling, the Edge job's culling (its matrix is the PPU's), the LOD factors and the copy all follow, as if
 * the game had asked for that fov. The modes keep working in the game's own units: while a gameplay mode's
 * frame or start runs, C+0x29C reads as the game's value (2 atan(tan(C+0x29C / 2) / k)), and what it asks
 * for its camera from inside (SetFovNow / SetFovTarget) is made k times wider; the true value goes back
 * when it asks (SetFov's own compare sees it), when the camera's update or the copy runs, or at the end. So
 * the modes' smoothing and limits run as at 100% and nothing compounds. Cutscene and scripted cameras (the
 * modes not marked play below, and a cutscene that runs none of these modes) are never changed. A gameplay
 * mode that takes over from one starts from the cutscene's fov and moves to the wider one with its own
 * smoothing (no jump).
 * The mouse (hook_free_cam / hook_aim_cam): the free turn stays 0.0008 rad a count at every setting (the same
 * turn for the same hand motion), and kAimViewRatio = tan(aim) / tan(free) is the same at every setting (both
 * are k times the game's), so aiming still crosses the screen as fast as the free view.
 * Widescreen (PS3RECOMP_ASPECT, game_patches.cpp) widens C+0x2A4; SetFov multiplies tan(fov / 2) by it: the
 * two multiply (hor+ at any fov).
 * Gameplay or cutscene (include/ps3emu/ps3_title_view.h, PS3RECOMP_DOF=play): every frame of a gameplay mode
 * marks "gameplay", every frame of another mode "other"; the renderer turns the game's depth of field off while
 * the marks say gameplay.
 * Exact at 100%: the mode hooks only call the game's code and mark the time; the request hooks are not set.
 * PS3_FOV_HOOK=0: none of these hooks (PS3RECOMP_DOF=play is then off everywhere).
 * Tests: PS3_FOV_PROBE=1 ([fov] lines once a second), PS3_FOV_AT="t:fov=130,t:dof=play" (t seconds after the
 * file PS3_FOV_AT_WAIT, default PAD_SCRIPT_WAIT, exists; set as the menu sets them). */
constexpr uint32_t kFnSetFov = 0x0047D820, kFnFovNow = 0x0047D8D8, kFnFovTarget = 0x0047D018;
constexpr uint32_t kFnCamUpdate = 0x00480750, kFnCamCopy = 0x0048E980;
constexpr uint32_t kCamFov = 0x29C, kCamTanY = 0x2AC, kModeCam = 0x108;
constexpr uint32_t kCamTarget = 0x2CC;   /* the fov the camera's update moves C+0x29C to */
constexpr double kFreeFov = 0.9;                       /* the free camera's vertical fov in play, rad */
constexpr int kFovMinPct = 50, kFovMaxPct = 150;      /* PS3_FOV's range (the menu offers 70..130) */
struct CamMode { uint32_t frame, start; const char* name; bool play; };
/* Which mode is which (run dofov-r1, the opening with PS3_FOV_PROBE=1; NOTES.md): every in-engine cutscene shot
 * of the opening is 0x00093B34's (each frame, SetFovNow from 0x00093FF4 with the shot's fov: 0.40 .. 1.24 rad),
 * the free camera from the first player control (0.70 .. 0.90 by camera volume), the aim camera while L1 is held
 * (0.5); 0x000926B0 ran one frame at the hand-over from the cutscene; 0x00090188's start ran at boot; 0x0008DC94
 * and 0x000931DC never ran there. Only the free and the aim camera count as gameplay. */
const CamMode s_modes[] = {
    { 0x00082964, 0x00000000, "free",  true  },   /* vtable 0x0093836C; its start 0x0007BE18 takes no fov */
    { 0x0008DC94, 0x00000000, "8DC94", false },   /* 0x00938CCC: not seen */
    { 0x00090188, 0x0008BEB4, "90188", false },   /* 0x00938DBC: its start at boot */
    { 0x000926B0, 0x00000000, "926B0", false },   /* 0x00938BCC (0x000915D8 asks): one frame, cutscene -> play */
    { 0x000931DC, 0x00000000, "931DC", false },   /* 0x009389EC (its start 0x0064FA58 is shared code: no hook): not seen */
    { 0x00093B34, 0x00000000, "93B34", false },   /* 0x00938ADC: the cutscene camera */
    { 0x00098A00, 0x00099B68, "aim",   true  },   /* 0x00938FDC: hook_aim_cam (the mouse) runs fov_mode_body */
};
constexpr int kNModes = (int)(sizeof s_modes / sizeof s_modes[0]);
static_assert(kNModes == 7 && kModeAim == 6, "s_modes: the aim camera is the last");
std::atomic<double> s_fov_k{1.0};
std::atomic<int> s_fov_pct{100};
std::atomic<bool> s_fov_read{false};   /* PS3_FOV read (after main: settings.ini is exported then) or set by the menu */
bool s_fov_hook = true;                /* PS3_FOV_HOOK */
int s_fov_probe;                       /* PS3_FOV_PROBE */
float scope_zoom() { return s_fov_hook ? pc_guns_zoom() : 1.0f; }
std::atomic<long long> s_fov_mapped{0}, s_fov_conj{0}, s_fov_tgt_fixed{0};
/* The gameplay mode running now on the guest's main thread, and its camera's true fov (bits) while the mode sees
 * the game's value (temp). */
struct FovConj { bool on, live; uint32_t cam, saved, temp; double k; int mode; };
FovConj s_conj;

double fov_map(double x, double k) { return (x > 0.0 && x < 3.1) ? 2.0 * atan(k * tan(x * 0.5)) : x; }
double fov_unmap(double y, double k) { return (y > 0.0 && y < 3.1) ? 2.0 * atan(tan(y * 0.5) / k) : y; }

void fov_hooks_update();
extern "C" { extern volatile uint32_t g_wws_cull_room[2]; }   /* engine libs/spurs/wws_njob.h: the walkers' least room */
extern "C" { extern volatile uint32_t g_wws_lod_shadow_div; }  /* engine libs/spurs/wws_njob.h: the sun-shadow cap (#165) */

/* ---- Detail distance (PS3RECOMP_DETAIL_DISTANCE; GitHub #42, 2026-11-18; NOTES.md "Detail distance") --------
 * How the game picks a model's level of detail (static, EBOOT v1.04, checked in the code):
 *   The camera's update 0x00480750 ends, every frame, in 0x0047D8EC(r3 camera C), which makes the camera's
 *   level-of-detail factor C+0x2B0:
 *     f = 1.0
 *     if byte [0x009DA7C0] and word [0x00A7F244] == 0:      (the game's own switch for the next two lines)
 *       fov = C+0x29C;  fov > 1.1: f = 0.9 / fov;   fov < 0.5: f = 0.9 / fov - 0.72
 *     f *= +0x14 of every node of the list at [0x00B32F00]  (the scripts' LOD_ADJUST)
 *     f *= 0x000EFFB4([0x00A42C10])                        (one more looked-up factor, 1.0 without one)
 *     f *= the quality table 0x009D7224 [20 x [0x00A6E1F0 + 0x6D0]]   (row 0 = 1.0)
 *   Its readers: the per-view kick of the scene walker (job 210) 0x002ED354 and of the crossfade job (209)
 *   0x002ECF74 -- both put  band[i] = table 0x009DB384[i] x C+0x2B0  (400, 750, 1500, 3500, 6000, 15000, FLT_MAX)
 *   into their job's header (C = [view + 0x2F0], the same camera object), so the two stay in step -- and three
 *   more distances the game scales by the same factor (0x0013810C, 0x003417E4, the getter 0x0047D36C).
 * What the setting does: after the game's own computation (the body of the camera's update, hook slot
 * 0x00480750, the [fov] one: no new slot), C+0x2B0 *= k. Low 0.7, Normal 1.0, High 1.5, Ultra 2.5 (a number
 * is taken as k, for tests; kLodMin..kLodMax). At 1.0 nothing is written and, with the field of view at 100% or
 * less, the hook is not even set: the game's own behaviour, exactly.
 * The field of view fix (PS3_LOD_FOV_FIX=0: off, the old behaviour): with PS3_FOV above 100% the free camera's
 * 0.9 rad becomes more than the game's 1.1 rad threshold from about 122% on, and the game's rule 0.9 / fov
 * shortens every band (23% at 130%). While a gameplay camera (free, aim) drives C and PS3_FOV > 100, the factor
 * is put back to what the game's rule gives at the game's own fov g = 2 atan(tan(fov / 2) / k_fov):
 * x rule(g) / rule(fov), only when that lengthens the bands. Cutscene cameras keep the game's rule.
 * What it cannot do: the far skyline is the streamer's far data (not found); this moves the near and middle
 * bands only.
 * The limits behind it (the PS3's sizes; runs lod-smoke1 / lod-smoke2, a New Marais street): more objects in a band = more
 * items in the walkers' lists and more RSX command words, into three fixed per-frame buffers shared by all views:
 *   - the RSX command ring: two halves of 5 MB (bases [0x00A6E210], [0x00A6E214]; cursor [0x00A6E224], 4 KB a
 *     block, set back to a half's base each frame), ~2 MB a frame at that spot at Normal and at Ultra. Past its end job 204 puts every
 *     further block on the last one (its own clamp): draws lost or garbled.
 *   - the walkers' item lists: 409,600 bytes a frame (51,200 items; ~86 KB there); a list that does not fit is
 *     not written and its objects are not drawn.
 *   - the walkers' batch headers: 100 of 512 bytes a frame (~25 there); 204 reads at most 100.
 * So the multiplier above 1.0 has a governor (PS3_LOD_GOVERNOR=0: off; a number 0.05..0.95 = the ring's mark,
 * for tests): when the ring's fullest recent frame is above 75% (the cursor is sampled every millisecond while
 * the multiplier is above 1) or the walkers report less than 64 KB of list room or 10 headers (engine:
 * g_wws_cull_room), the part above 1.0 shrinks (at most every quarter second, aiming at 65%); it grows back
 * 0.2% a frame once the ring is below 55% and the room above 120 KB / 20 headers. A line in the log says when
 * it holds the setting back and when the setting is whole again. Low and Normal never touch it.
 * The sun-shadow cap (GitHub #165; PS3_LOD_SHADOW_CAP=0: off, the old widening; live): all five views of a frame
 * read the same camera factor, so above 1.0 the three sun-shadow cascades widen too -- the player's log: shadow
 * caster draws ~1,100-2,900 a frame at Normal, 8,450 at High, 12,100 at Ultra, all through the RSX thread. With the
 * cap the shadow views keep what Detail distance 1.0 gives (the factor / the setting's part above 1: the engine's
 * scene walker divides those views' radii, g_wws_lod_shadow_div); the main and the reflection view keep the setting.
 * Below 1.0 nothing changes (all views shorten, as before).
 * Tests: PS3_LOD_LOG=1 ([lod] a line a second: the setting, the fix, the camera's factor before and after, the
 * RSX command ring's cursor (0x00A6E224: lowest and highest seen, sampled every millisecond)); the engine's
 * scene walker prints the views' item counts with the same switch (libs/spurs/native_jobs/job210.c).
 * PS3_FOV_AT="t:lod=ultra" sets it on the test timeline. */
constexpr uint32_t kCamLod = 0x2B0;
constexpr uint32_t kLodRuleOn = 0x009DA7C0, kLodRuleOff = 0x00A7F240 + 4;
constexpr uint32_t kRsxRingCursor = 0x00A6E224;
constexpr float kLodFovHi = 1.1f, kLodFovLo = 0.5f, kLodFovK = 0.9f, kLodFovSub = 0.72f;
constexpr float kLodMin = 0.25f, kLodMax = 2.5f;
constexpr uint32_t kRsxRingBaseA = 0x00A6E210, kRsxRingBaseB = 0x00A6E214;
constexpr double kGovRingHi = 0.75, kGovRingLo = 0.73;   /* the mark; grows back below 0.73 x the mark (55%) */
constexpr uint32_t kGovListLo = 64u * 1024u, kGovListOk = 120u * 1024u, kGovHdrLo = 10u * 512u, kGovHdrOk = 20u * 512u;
struct LodName { const char* key; const char* shown; float k; };
const LodName kLodNames[] = { { "low", "Low", 0.7f }, { "normal", "Normal", 1.0f }, { "high", "High", 1.5f }, { "ultra", "Ultra", 2.5f } };
std::atomic<float> s_lod_k{1.0f};
std::atomic<bool> s_lod_read{false};   /* the variable read (after main: settings.ini is exported then) or set by the menu */
bool s_lod_fovfix = true;              /* PS3_LOD_FOV_FIX */
bool s_lod_log;                        /* PS3_LOD_LOG */
std::atomic<uint32_t> s_lod_play_cam{0};   /* the camera a gameplay mode drove last, and when */
std::atomic<double> s_lod_play_t{0.0};
std::atomic<uint32_t> s_ring_lo{0xFFFFFFFFu}, s_ring_hi{0};
double s_lod_log_t;
bool s_lod_gov = true;                 /* PS3_LOD_GOVERNOR */
std::atomic<bool> s_lod_shcap{true};   /* PS3_LOD_SHADOW_CAP (#165) */
void lod_shadow_div(float d)           /* the engine's sun-shadow divisor: > 1 = the part to take back, else none */
{
    const float v = s_lod_shcap.load(std::memory_order_relaxed) && d > 1.0f ? d : 0.0f;
    uint32_t u; memcpy(&u, &v, 4);
    if (__atomic_load_n(&g_wws_lod_shadow_div, __ATOMIC_RELAXED) != u) __atomic_store_n(&g_wws_lod_shadow_div, u, __ATOMIC_RELEASE);
}
/* PS3_LOD_SHADOW_CAP=0 | 1 (ps3_settings.h: live) */
int lod_shcap_apply(const char* v)
{
    const bool on = !(v && v[0] == '0');
    if (s_lod_shcap.exchange(on) != on)
        fprintf(stderr, "[lod] sun-shadow cap %s (PS3_LOD_SHADOW_CAP)\n", on ?"on: shadows keep Normal's LOD distances" : "off: shadows widen with Detail distance");
    if (!on) lod_shadow_div(0.0f);
    return 1;
}
std::atomic<bool> s_ring_want{false};  /* the sampler's fast rate: while the multiplier is above 1 (or the log is on) */
std::atomic<uint32_t> s_ring_use[2];   /* the ring's fullest frame, bytes: this ~100 ms and the one before */
float s_gov = 1.0f;                    /* how much of the part above 1.0 is let through */
double s_gov_t, s_gov_said, s_gov_down;
std::atomic<double> s_gov_ring_hi{kGovRingHi};
uint32_t s_gov_room[2][2] = { { 0xFFFFFFFFu, 0xFFFFFFFFu }, { 0xFFFFFFFFu, 0xFFFFFFFFu } };

bool lod_wanted()
{
    return s_lod_k.load(std::memory_order_relaxed) != 1.0f || s_lod_log ||
           (s_lod_fovfix && s_fov_hook && s_fov_k.load(std::memory_order_relaxed) > 1.0);
}
void lod_set(const char* v, const char* how)
{
    float k = 1.0f;
    const char* shown = nullptr;
    if (v && *v) {
        for (const LodName& n : kLodNames)
            if (!strcmp(v, n.key)) { k = n.k; shown = n.shown; }
        if (!shown) { k = (float)atof(v); if (!(k > 0.0f)) k = 1.0f; }
    }
    if (k < kLodMin) k = kLodMin;
    if (k > kLodMax) k = kLodMax;
    if (!shown) for (const LodName& n : kLodNames) if (k == n.k) shown = n.shown;
    const float was = s_lod_k.exchange(k);
    if (k <= 1.0f) lod_shadow_div(0.0f);   /* (#165) the camera hook may go: nothing left to take back */
    const bool first = !s_lod_read.exchange(true);
    if (first || was != k)   /* on by default: the session's log says which setting its fps numbers are for */
        fprintf(stderr, "[lod] Detail distance %s: %s (x%.2f of the game's LOD distances)%s%s\n", how, shown ? shown : "custom",
                (double)k, s_lod_fovfix ? "" : "; PS3_LOD_FOV_FIX=0: the field of view shortens them as in the game",
                ppu_hook_exists(kFnCamUpdate) ? "" : "; NOT applied: this build's lift has no camera hook");
    fov_hooks_update();
}
/* PS3RECOMP_DETAIL_DISTANCE, the menu (ps3_settings.h): live. */
int lod_apply(const char* v)
{
    lod_set(v, "set");
    return ppu_hook_exists(kFnCamUpdate) ? 1 : 0;
}
void lod_first()
{
    if (s_lod_read.load(std::memory_order_relaxed)) return;
    lod_set(getenv("PS3RECOMP_DETAIL_DISTANCE"), "at start");
}
float lod_rule(float fov)   /* 0x0047D8EC's field of view term */
{
    if (fov > kLodFovHi) return kLodFovK / fov;
    if (fov < kLodFovLo) return (float)((double)(kLodFovK / fov) - (double)kLodFovSub);
    return 1.0f;
}
/* The ring's two halves: base A, base B, a half's size. false = not the layout this code knows (no governor). */
bool lod_ring_layout(uint32_t* a, uint32_t* b, uint32_t* size)
{
    *a = vm_read32(kRsxRingBaseA); *b = vm_read32(kRsxRingBaseB);
    if (!(*a >= 0x40000000u && *b > *a && *b < 0x50000000u)) return false;
    *size = *b - *a;
    return *size >= 0x100000u && *size <= 0x4000000u;
}
/* The cursor only says how full a frame's half is until the game sets it back: watched from a thread of its own. */
void lod_ring_sampler()
{
    int n = 0;
    for (;;) {
        if (!s_ring_want.load(std::memory_order_relaxed)) { std::this_thread::sleep_for(std::chrono::milliseconds(100)); continue; }
        const uint32_t c = vm_read32(kRsxRingCursor);
        if (c < s_ring_lo.load(std::memory_order_relaxed)) s_ring_lo.store(c, std::memory_order_relaxed);
        if (c > s_ring_hi.load(std::memory_order_relaxed)) s_ring_hi.store(c, std::memory_order_relaxed);
        uint32_t a, b, size;
        if (lod_ring_layout(&a, &b, &size)) {
            const uint32_t use = c >= b ? c - b : c >= a ? c - a : 0u;
            if (use <= size + 0x100000u && use > s_ring_use[0].load(std::memory_order_relaxed)) s_ring_use[0].store(use, std::memory_order_relaxed);
        }
        if (++n >= 100) { n = 0; s_ring_use[1].store(s_ring_use[0].exchange(0u, std::memory_order_relaxed), std::memory_order_relaxed); }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}
/* The governor, once a frame (10 ms apart at least): what the buffers say, and the share of the part above 1.0
 * that goes through. A step down waits a quarter second for the numbers to follow the last one. */
float lod_governor(float m, double t)
{
    static bool started;
    const bool on = m > 1.0f && s_lod_gov;
    const bool want = on || s_lod_log;
    s_ring_want.store(want, std::memory_order_relaxed);
    if (want && !started) { started = true; std::thread(lod_ring_sampler).detach(); }
    if (!want) { s_gov = 1.0f; return m; }
    if (t - s_gov_t >= 0.010) {
        s_gov_t = t;
        uint32_t a, b, size;
        const uint32_t u0 = s_ring_use[0].load(std::memory_order_relaxed), u1 = s_ring_use[1].load(std::memory_order_relaxed);
        const double ring = lod_ring_layout(&a, &b, &size) ? (double)(u0 > u1 ? u0 : u1) / (double)size : 0.0;
        for (int i = 0; i < 2; i++) {       /* the walkers' least room: this frame's and the one before */
            s_gov_room[1][i] = s_gov_room[0][i];
            s_gov_room[0][i] = __atomic_exchange_n(&g_wws_cull_room[i], 0xFFFFFFFFu, __ATOMIC_RELAXED);
        }
        const uint32_t hdr = s_gov_room[0][0] < s_gov_room[1][0] ? s_gov_room[0][0] : s_gov_room[1][0];
        const uint32_t lst = s_gov_room[0][1] < s_gov_room[1][1] ? s_gov_room[0][1] : s_gov_room[1][1];
        const double hi = s_gov_ring_hi.load(std::memory_order_relaxed);
        if (!on) s_gov = 1.0f;
        else if (ring > hi || lst < kGovListLo || hdr < kGovHdrLo) {
            if (t - s_gov_down >= 0.25) {
                s_gov_down = t;
                double f = ring > hi ? 0.87 * hi / ring : 0.7;      /* aim below the mark */
                if (lst < kGovListLo || hdr < kGovHdrLo) f = f < 0.7 ? f : 0.7;
                s_gov *= (float)(f < 0.5 ? 0.5 : f > 0.9 ? 0.9 : f);
                if (t - s_gov_said >= 5.0) {
                    s_gov_said = t;
                    fprintf(stderr, "[lod] Detail distance held back to x%.2f of x%.2f: RSX command ring %.0f%% full, walker lists %u B and "
                            "headers %u B of room left\n", (double)(1.0f + (m - 1.0f) * s_gov), (double)m, ring * 100.0,
                            lst == 0xFFFFFFFFu ? 0u : lst, hdr == 0xFFFFFFFFu ? 0u : hdr);
                }
            }
        } else if (s_gov < 1.0f && ring < hi * kGovRingLo && lst > kGovListOk && hdr > kGovHdrOk) {
            s_gov += 0.002f;
            if (s_gov >= 1.0f) { s_gov = 1.0f; fprintf(stderr, "[lod] Detail distance back at x%.2f\n", (double)m); }
        }
    }
    return on ? 1.0f + (m - 1.0f) * s_gov : m;
}
/* PS3_LOD_GOVERNOR=0 | 1 | <the ring's mark, 0.05..0.95> (ps3_settings.h: live, for tests) */
int lod_gov_apply(const char* v)
{
    const double x = v && *v ? atof(v) : 1.0;
    s_lod_gov = !(v && v[0] == '0' && !v[1]);
    s_gov_ring_hi.store(x >= 0.05 && x <= 0.95 ? x : kGovRingHi, std::memory_order_relaxed);
    fprintf(stderr, "[lod] governor %s, RSX command ring mark %.0f%%\n", s_lod_gov ? "on" : "off", s_gov_ring_hi.load() * 100.0);
    return 1;
}
/* After the body of the camera's update: C+0x2B0 is the game's factor for this frame. */
void lod_after_update(uint32_t cam)
{
    if (!gptr(cam)) return;
    const float k = s_lod_k.load(std::memory_order_relaxed);
    float fix = 1.0f, fov = 0.0f, g = 0.0f;
    const double fk = s_fov_k.load(std::memory_order_relaxed);
    /* [guns] The scope: what is as large in the picture has the same detail, so the bands are as many times longer as it is nearer. The
     * game's own rule for a narrow view gives more than that (x6.4 at x4), and to the shadows too: they stay as they are without it */
    float scope = 1.0f, scope_fix = 1.0f, wide = 0.0f;
    if (cam == s_scope_cam && s_scope_z > 1.0) {
        const float v = rdf(cam + kCamFov);
        if (v > 0.01f && v < 3.0f) {
            scope = scope_fix = (float)s_scope_z; wide = (float)fov_map(v, s_scope_z);
            if (vm_read8(kLodRuleOn) && vm_read32(kLodRuleOff) == 0) { const float rn = lod_rule(v), rw = lod_rule(wide); if (rn > 0.0f && rw > 0.0f) scope_fix = rw * scope / rn; }
        }
    }
    if (s_lod_fovfix && s_fov_hook && fk > 1.0 && cam == s_lod_play_cam.load(std::memory_order_relaxed) &&
        now_s() - s_lod_play_t.load(std::memory_order_relaxed) < 0.5 &&
        vm_read8(kLodRuleOn) && vm_read32(kLodRuleOff) == 0) {
        fov = wide > 0.0f ? wide : rdf(cam + kCamFov);
        if (fov > 0.01f && fov < 3.0f) {
            g = (float)fov_unmap(fov, fk);
            const float rf = lod_rule(fov), rg = lod_rule(g);
            if (rf > 0.0f && rg > rf) fix = rg / rf;
        }
    }
    const float game = rdf(cam + kCamLod);
    const float m0 = k * fix * scope;
    if (m0 == 1.0f && !s_lod_log && !s_ring_want.load(std::memory_order_relaxed)) { lod_shadow_div(0.0f); return; }   /* the game's own, untouched */
    const double t = now_s();
    const float m = lod_governor(m0, t);
    lod_shadow_div(m / fix);   /* (#165) the Detail distance part (the fov fix's part stays: it is the game's own rule), and the scope's */
    const float mul = m / scope * scope_fix;             /* (the governor has seen the whole of it) */
    if (mul != 1.0f && game > 0.0f && game < 1.0e6f) wrf(cam + kCamLod, game * mul);
    if (s_lod_log && t - s_lod_log_t >= 1.0) {
        s_lod_log_t = t;
        uint32_t a = 0, b = 0, size = 0;
        const bool lay = lod_ring_layout(&a, &b, &size);
        const uint32_t u0 = s_ring_use[0].load(std::memory_order_relaxed), u1 = s_ring_use[1].load(std::memory_order_relaxed);
        fprintf(stderr, "[lod] t=%.3f clock %.1f setting x%.2f, fov fix x%.4f (fov %.4f, the game's %.4f), governor %.2f, camera %08X factor "
                "%.4f -> %.4f; RSX ring %u of %u B a frame (layout %s; cursor now %08X, lowest %08X highest %08X this second; "
                "words +18 %08X +1C %08X); walker room: headers %u B, lists %u B\n", t, (double)ps3_ms_now() / 1000.0, (double)k,
                (double)fix, (double)fov, (double)g, (double)s_gov, cam, (double)game, (double)rdf(cam + kCamLod), u0 > u1 ? u0 : u1,
                size, lay ? "ok" : "UNKNOWN", vm_read32(kRsxRingCursor), s_ring_lo.exchange(0xFFFFFFFFu), s_ring_hi.exchange(0),
                vm_read32(0x00A6E218), vm_read32(0x00A6E21C), s_gov_room[0][0], s_gov_room[0][1]);
    }
}
void fov_set_pct(int pct)
{
    if (pct < kFovMinPct) pct = kFovMinPct;
    if (pct > kFovMaxPct) pct = kFovMaxPct;
    const double k = pct == 100 ? 1.0 : tan(kFreeFov * 0.5 * pct / 100.0) / tan(kFreeFov * 0.5);
    const int was = s_fov_pct.exchange(pct);
    s_fov_k.store(k, std::memory_order_relaxed);
    if (was != pct)
        fprintf(stderr, "[fov] field of view %d%% of the game's (free camera %.1f deg high; tan x %.4f)%s\n", pct,
                kFreeFov * pct / 100.0 * 57.2957795, k, s_fov_hook ? "" : ": PS3_FOV_HOOK=0, not applied");
    fov_hooks_update();
}
/* PS3_FOV, the menu (ps3_settings.h): live. */
int fov_apply(const char* v)
{
    s_fov_read.store(true);
    fov_set_pct(v && *v ? atoi(v) : 100);
    return ppu_hook_exists(kFnFovNow) && s_fov_hook ? 1 : 0;
}
struct FovAt { double t; char what[40]; char val[16]; bool done; };
FovAt s_fov_at[16];
int s_n_fov_at;
const char* s_fov_at_wait;
double s_fov_at_t0 = -1.0, s_fov_at_poll;
void fov_first()
{
    if (s_fov_read.exchange(true)) return;
    if (const char* e = getenv("PS3_FOV")) if (*e) fov_set_pct(atoi(e));
    if (const char* e = getenv("PS3_FOV_AT")) {
        char buf[512];
        snprintf(buf, sizeof buf, "%s", e);
        for (char* tok = strtok(buf, ", "); tok && s_n_fov_at < 16; tok = strtok(nullptr, ", ")) {
            char* colon = strchr(tok, ':');
            char* eq = colon ? strchr(colon, '=') : nullptr;
            if (!eq) continue;
            *eq = 0;
            FovAt& a = s_fov_at[s_n_fov_at++];
            a.t = atof(tok);
            snprintf(a.what, sizeof a.what, "%s", colon + 1);
            snprintf(a.val, sizeof a.val, "%s", eq + 1);
            a.done = false;
        }
        s_fov_at_wait = getenv("PS3_FOV_AT_WAIT");
        if (!s_fov_at_wait) s_fov_at_wait = getenv("PAD_SCRIPT_WAIT");
        if (!s_fov_at_wait || !*s_fov_at_wait) s_fov_at_t0 = now_s();
        fprintf(stderr, "[fov] test timeline: %d entries, from %s\n", s_n_fov_at,
                s_fov_at_t0 >= 0.0 ? "now" : s_fov_at_wait);
    }
}
void fov_timeline()
{
    if (!s_n_fov_at) return;
    const double t = now_s();
    if (s_fov_at_t0 < 0.0) {
        if (t - s_fov_at_poll < 0.25) return;
        s_fov_at_poll = t;
        FILE* f = fopen(s_fov_at_wait, "rb");
        if (!f) return;
        fclose(f);
        s_fov_at_t0 = t;
        fprintf(stderr, "[fov] test timeline starts (t=%.3f)\n", t);
    }
    for (int i = 0; i < s_n_fov_at; i++) {
        FovAt& a = s_fov_at[i];
        if (a.done || t - s_fov_at_t0 < a.t) continue;
        a.done = true;
        const char* var = !strcmp(a.what, "fov") ? "PS3_FOV" : !strcmp(a.what, "dof") ? "PS3RECOMP_DOF" :
                          !strcmp(a.what, "lod") ? "PS3RECOMP_DETAIL_DISTANCE" :
                          !strncmp(a.what, "PS3", 3) ? a.what : nullptr;   /* any setting by its variable's name */
        if (var) { const int live = ps3_setting_apply(var, a.val);
                   fprintf(stderr, "[fov] test timeline w%.1f: %s=%s (%s)\n", a.t, var, a.val, live ? "live" : "not live"); }
    }
}

/* PS3_FOV_PROBE=1: once a second, what ran: the modes (frames / starts, their camera), the fov requests by
 * caller, SetFov, the camera update and copy, the render camera's fov and tan now, the view mark. */
struct FovTally { uint32_t key, cam; long long n; float lo, hi; };
FovTally s_ft[40];
int s_ft_n;
double s_ft_t;
uint32_t s_ft_vt[kNModes];
uint32_t s_ft_cam;                    /* the last gameplay mode's camera */
void fov_tally(uint32_t key, uint32_t cam, float v)
{
    FovTally* e = nullptr;
    for (int i = 0; i < s_ft_n && !e; i++) if (s_ft[i].key == key && s_ft[i].cam == cam) e = &s_ft[i];
    if (!e && s_ft_n < 40) { e = &s_ft[s_ft_n++]; *e = FovTally{key, cam, 0, v, v}; }
    if (e) { e->n++; if (v < e->lo) e->lo = v; if (v > e->hi) e->hi = v; }
}
void fov_probe_flush()
{
    const double t = now_s();
    if (t - s_ft_t < 1.0) return;
    s_ft_t = t;
    char buf[3072];
    int k = snprintf(buf, sizeof buf, "[fov] t=%.3f clock %.1f k=%.4f mapped=%lld conj=%lld targets-fixed=%lld", t,
                     (double)ps3_ms_now() / 1000.0, s_fov_k.load(), s_fov_mapped.load(), s_fov_conj.load(), s_fov_tgt_fixed.load());
#ifdef CHEATS_HAVE_TITLE_VIEW
    k += snprintf(buf + k, sizeof buf - k, " view=%d", ps3_title_view_gameplay(ps3_ms_now()));
#endif
    if (gptr(s_ft_cam))
        k += snprintf(buf + k, sizeof buf - k, " C %08X fov %.4f tan %.4f target %.4f", s_ft_cam,
                      (double)rdf(s_ft_cam + kCamFov), (double)rdf(s_ft_cam + kCamTanY), (double)rdf(s_ft_cam + 0x2CC));
    k += snprintf(buf + k, sizeof buf - k, " |");
    for (int i = 0; i < s_ft_n && k < (int)sizeof buf - 96; i++) {
        const FovTally& e = s_ft[i];
        const uint32_t kind = e.key >> 28, a = e.key & 0x0FFFFFFFu;
        static const char* const kKind[] = { "frame", "start", "now", "target", "setfov", "update", "copy" };
        k += snprintf(buf + k, sizeof buf - k, " %s %06X cam %08X n=%lld %.4f..%.4f;", kind < 7 ? kKind[kind] : "?", a,
                      e.cam, e.n, (double)e.lo, (double)e.hi);
    }
    fprintf(stderr, "%s\n", buf);
    s_ft_n = 0;
}

void fov_conj_restore(uint32_t cam)   /* the true value back before the game's own code compares or reads it */
{
    if (s_conj.live && cam == s_conj.cam) {
        if (vm_read32(cam + kCamFov) == s_conj.temp) vm_write32(cam + kCamFov, s_conj.saved);
        s_conj.live = false;
    }
}
/* [guns] The scope: the aim camera is s_aim_zoom times nearer in tan(fov / 2), by the same way as PS3_FOV's factor (k / zoom). Its own
 * field of view (A+0x25C) knows nothing of it. The camera object keeps the narrow one when he stops aiming, and the free camera would open
 * it slowly with its own smoothing: so the first frame or start of any other mode puts back what the aim camera had without the scope. */
void scope_off(struct ppu_context* ctx, uint32_t cam)
{
    const uint32_t c = s_scope_cam; const double z = s_scope_z;
    s_scope_cam = 0; s_scope_z = 1.0;
    if (c != cam || !gptr(cam) || s_conj.on) return;
    const double fov = (double)rdf(cam + kCamFov);
    if (!(fov > 0.01 && fov < 3.0)) return;
    const float wide = (float)fov_map(fov, z);
    if (!(wide > 0.01f && wide < 3.0f)) return;
    const uint32_t frame = ((uint32_t)ctx->gpr[1] & ~0xFu) - 0x100u;
    call_game(ctx, CHEATS_GAME_FN(0x0047D8D8u), [&](struct ppu_context* x) { x->gpr[1] = frame; x->gpr[2] = 0x009DB730u; x->gpr[3] = cam; x->fpr[1] = (double)wide; });
}
/* A camera mode's frame (start = false: r3 the mode, its camera at +0x108) or start (r4 the camera). */
void fov_mode_body(struct ppu_context* ctx, ppu_hook_body body, int m, bool start)
{
    lod_first();                          /* [lod] the settings file's value, once the game runs */
    const CamMode& md = s_modes[m];
    const uint32_t self = (uint32_t)ctx->gpr[3];
    const uint32_t cam = start ? (uint32_t)ctx->gpr[4] : (gptr(self) ? vm_read32(self + kModeCam) : 0u);
    if (gptr(cam)) pc_fp_put_back(ctx, cam);   /* [first person] the game's own camera again, before anything reads it */
    if (gptr(cam)) pc_guns_eye_back(ctx, cam); /* [guns] ... and out of the scope: moved first, so put back last */
    if (!s_fov_hook) { ppu_hook_call(ctx, body); return; }
    struct BenchCamera {                  /* [bench] the tour's camera goes last, whichever way this returns */
        struct ppu_context* x; uint32_t cam;
        ~BenchCamera() { if (cam) bench_camera(x, cam); }
    } bench_last{ ctx, !start && md.play && gptr(cam) ? cam : 0u };
    fov_first();
    const bool aims = m == kModeAim && !start;
    if (s_scope_cam && !aims) scope_off(ctx, cam);
    if (!start && s_fov_k.load(std::memory_order_relaxed) > 1.0) {   /* [lod] the field of view fix: whose camera */
        s_lod_play_cam.store(md.play ? cam : 0u, std::memory_order_relaxed);
        s_lod_play_t.store(now_s(), std::memory_order_relaxed);
    }
#ifdef CHEATS_HAVE_TITLE_VIEW
    if (!start) ps3_title_view_mark(md.play ? 1 : 0, ps3_ms_now());
#endif
    fov_timeline();
    if (s_fov_probe) {
        if (gptr(self) && !s_ft_vt[m]) {
            s_ft_vt[m] = vm_read32(self);
            fprintf(stderr, "[fov] mode %s (%08X): object %08X vtable word %08X, camera %08X\n", md.name,
                    start ? md.start : md.frame, self, s_ft_vt[m], cam);
        }
        fov_tally((start ? 1u << 28 : 0u) | (start ? md.start : md.frame), cam, gptr(cam) ? rdf(cam + kCamFov) : 0.0f);
        if (md.play && gptr(cam)) s_ft_cam = cam;
        fov_probe_flush();
    }
    const double near_ = aims && s_aim_zoom > 1.0f ? (double)s_aim_zoom : 1.0;       /* [guns] the scope */
    if (aims && !s_conj.on) { s_scope_cam = near_ > 1.0 && gptr(cam) ? cam : 0u; s_scope_z = near_; }
    const double k = s_fov_k.load(std::memory_order_relaxed) / near_;
    if (!md.play || k == 1.0 || !gptr(cam) || s_conj.on) { ppu_hook_call(ctx, body); return; }
    const uint32_t saved = vm_read32(cam + kCamFov);
    float cur; memcpy(&cur, &saved, 4);
    if (!(cur > 0.01f && cur < 3.0f)) { ppu_hook_call(ctx, body); return; }   /* not a field of view: not ours */
    const float g = (float)fov_unmap(cur, k);
    uint32_t gb; memcpy(&gb, &g, 4);
    s_conj = FovConj{ true, true, cam, saved, gb, k, m };
    vm_write32(cam + kCamFov, gb);
    s_fov_conj.fetch_add(1, std::memory_order_relaxed);
    /* (fix, 2026-11-28) a target the mode writes straight into C+0x2CC (no SetFovTarget / SetFovNow, so not mapped)
     * was made from the game's value it was shown: the camera's update then moved the true fov to it, the next
     * frame showed the mode a k times narrower value again, and the fov shrank frame by frame to the 0.01 floor --
     * the first tutorial ("Use the right stick to look up") at PS3_FOV=130: fov 0.0092 rad, a featureless picture,
     * the tutorial stuck (the maintainer, 2026-11-28). A target changed in the frame without a mapped request is mapped too. */
    const uint32_t tgt0 = vm_read32(cam + kCamTarget);
    const long long mapped0 = s_fov_mapped.load(std::memory_order_relaxed);
    ppu_hook_call(ctx, body);
    {
        const uint32_t tgt1 = vm_read32(cam + kCamTarget);
        float t; memcpy(&t, &tgt1, 4);
        if (tgt1 != tgt0 && s_fov_mapped.load(std::memory_order_relaxed) == mapped0 && t > 0.01f && t < 3.0f) {
            const float mt = (float)fov_map(t, k);
            uint32_t mb; memcpy(&mb, &mt, 4);
            vm_write32(cam + kCamTarget, mb);
            s_fov_tgt_fixed.fetch_add(1, std::memory_order_relaxed);
        }
    }
    if (s_conj.live && vm_read32(cam + kCamFov) == gb) vm_write32(cam + kCamFov, saved);
    s_conj.on = s_conj.live = false;
}
template <int M> void hook_mode_frame(struct ppu_context* ctx, ppu_hook_body body) { fov_mode_body(ctx, body, M, false); }
template <int M> void hook_mode_start(struct ppu_context* ctx, ppu_hook_body body) { fov_mode_body(ctx, body, M, true); }
/* [mouse] func_00082964, the free camera driver's frame (r3 = driver D): the input step (hook_free_cam), then
 * the solver and the view. Around it: the view speed limit a mouse turn lifted goes back (kViewRate), and
 * PS3_MOUSE_LOG's line with what came in and what the view did -- counts in, yaw out, in the same frame. */
void hook_free_frame(struct ppu_context* ctx, ppu_hook_body body)
{
    map_game_ran(ctx, true);   /* [map] */
    const uint32_t d = (uint32_t)ctx->gpr[3];
    { static bool read; if (!read) { read = true; mouse_env(); } }
    s_in_free_frame = true;
    s_ml.on = false; s_ml.dx = s_ml.dy = s_ml.ty = s_ml.tp = 0.0f;
    pc_fp_free_frame(d, 0);                /* [first person] */
    fov_mode_body(ctx, body, 0, false);
    pc_fp_free_frame(d, 1);
    s_in_free_frame = false;
    if (s_rate_lifted) {
        for (int i = 0; i < 3; i++) vm_write32(kViewRate + 4 * i, s_rate_saved[i]);
        s_rate_lifted = false;
    }
    if (s_mouse_log && gptr(d) && s_ml.on) {
        const float vy = rdf(d + kDViewYaw), vp = rdf(d + kDViewPitch);
        if (s_ml.dx != 0.0f || s_ml.dy != 0.0f || s_ml.ty != 0.0f || s_ml.tp != 0.0f ||
            fabsf(wrap_pi(vy - s_ml.vy0)) > 1e-4f || fabsf(vp - s_ml.vp0) > 1e-4f)
            fprintf(stderr, "[mouse] log t=%.4f free in=(%g,%g) counts, turn (%+.5f,%+.5f) rad, left (%+.5f,%+.5f), view yaw %.5f -> %.5f pitch %.5f -> %.5f, manual=%d limit=%s\n",
                    now_s(), (double)s_ml.dx, (double)s_ml.dy, (double)s_ml.ty, (double)s_ml.tp, (double)s_owe_yaw,
                    (double)s_owe_pitch, (double)s_ml.vy0, (double)vy, (double)s_ml.vp0, (double)vp, s_ml.manual ? 1 : 0,
                    s_ml.fast ? "off" : "game");
    }
}
const ppu_hook_fn kModeFrameHook[kNModes] = { hook_mode_frame<0>, hook_mode_frame<1>, hook_mode_frame<2>, hook_mode_frame<3>,
                                              hook_mode_frame<4>, hook_mode_frame<5>, hook_mode_frame<6> };
const ppu_hook_fn kModeStartHook[kNModes] = { hook_mode_start<0>, hook_mode_start<1>, hook_mode_start<2>, hook_mode_start<3>,
                                              hook_mode_start<4>, hook_mode_start<5>, hook_mode_start<6> };

/* SetFovNow 0x0047D8D8(r3 camera, f1 fov) and SetFovTarget 0x0047D018(r3 camera, f1 fov, f2 rate): from inside a
 * gameplay mode, for its camera, k times wider. */
void fov_request(struct ppu_context* ctx, ppu_hook_body body, bool now)
{
    const uint32_t cam = (uint32_t)ctx->gpr[3];
    const float asked = (float)ctx->fpr[1];
    if (s_conj.on && cam == s_conj.cam) {
        if (now) fov_conj_restore(cam);   /* SetFov compares with the camera's true fov */
        ctx->fpr[1] = (double)(float)fov_map(ctx->fpr[1], s_conj.k);
        s_fov_mapped.fetch_add(1, std::memory_order_relaxed);
    }
    if (s_fov_probe) { fov_tally(((now ? 2u : 3u) << 28) | ((uint32_t)ctx->lr & 0x0FFFFFFFu), cam, asked); fov_probe_flush(); }
    ppu_hook_call(ctx, body);
}
void hook_fov_now(struct ppu_context* ctx, ppu_hook_body body) { fov_request(ctx, body, true); }
void hook_fov_target(struct ppu_context* ctx, ppu_hook_body body) { fov_request(ctx, body, false); }
/* SetFov (probe only): who sets what. */
void hook_set_fov(struct ppu_context* ctx, ppu_hook_body body)
{
    fov_tally((4u << 28) | ((uint32_t)ctx->lr & 0x0FFFFFFFu), (uint32_t)ctx->gpr[3], (float)ctx->fpr[1]);
    ppu_hook_call(ctx, body);
}
/* The camera's own update 0x00480750 (r3 camera) and the render walk's copy 0x0048E980 (r3 the copy, r4 the
 * camera it copies): they read the true fov. */
void hook_cam_update(struct ppu_context* ctx, ppu_hook_body body)
{
    const uint32_t cam = (uint32_t)ctx->gpr[3];
    fov_conj_restore(cam);
    if (s_fov_probe) fov_tally(5u << 28 | kFnCamUpdate, cam, gptr(cam) ? rdf(cam + kCamFov) : 0.0f);
    if (gptr(cam) && cam == s_scope_cam) pc_guns_eye(ctx, cam);     /* [guns] in the scope it is taken from the glass (a film's step ends the scope) */
    pc_fp_eye(ctx, cam, 0);               /* [first person] the picture is taken from his eyes (libs/game/pc_fp.c) */
    ppu_hook_call(ctx, body);
    lod_after_update(cam);                /* [lod] the game's factor is made: Detail distance, the fov fix */
    pc_fp_eye(ctx, cam, 1);               /* [first person] its field of view and near plane */
    pc_guns_game_view(ctx, 1);            /* [guns] the shots that wait for this frame's camera */
}
void hook_cam_copy(struct ppu_context* ctx, ppu_hook_body body)
{
    const uint32_t src = (uint32_t)ctx->gpr[4];
    fov_conj_restore(src);
    if (s_fov_probe) fov_tally(6u << 28 | kFnCamCopy, src, gptr(src) ? rdf(src + kCamFov) : 0.0f);   /* cam = the camera copied */
    ppu_hook_call(ctx, body);
}
void fov_hooks_update()
{
    const bool map = s_fov_hook && (s_fov_k.load(std::memory_order_relaxed) != 1.0 || pc_guns_on());      /* [guns] the scope */
    const bool probe = s_fov_hook && s_fov_probe;
    ppu_hook_set(kFnFovNow, map || probe ? hook_fov_now : nullptr);
    ppu_hook_set(kFnFovTarget, map || probe ? hook_fov_target : nullptr);
    ppu_hook_set(kFnCamUpdate, map || probe || lod_wanted() || pc_guns_on() || pc_fp_on() ? hook_cam_update : nullptr);   /* [lod] also its factor */
    if (!lod_wanted()) s_ring_want.store(false, std::memory_order_relaxed);               /* [lod] its sampler idles */
    ppu_hook_set(kFnCamCopy, map || probe ? hook_cam_copy : nullptr);
    ppu_hook_set(kFnSetFov, probe ? hook_set_fov : nullptr);
}

/* ---- saved spots: "Save this spot" / "Go to saved spot" (2026-11-11; NOTES.md "Saved spots") --------------
 * How the game itself puts a character somewhere (static, EBOOT v1.04; NOTES.md has the trail):
 *   func_004AE348(r3 object, r4 -> 16-byte aligned 4x4 matrix: rows 0-2 rotation, row 3 position) is the native
 *   of the script command MATCH_POSITION_AND_ROTATION (reflection entry 0x00956A18 -> handler 0x00528944):
 *     1. SetWorldPosition 0x004ABDFC: object +0x90 += target - its world position (0x004AAF28), in its
 *        parent's frame; then vtable +0x5C (the world matrix +0xB0 and the attached children made again).
 *     2. SetWorldRotation 0x004AE158: object +0x80 = the matrix's rotation (normalised: scale ignored); +0x5C.
 *     3. when the object is live (0x001BDB68: no +0x58 flag up its parent chain), vtable +0x60 -- for Cole
 *        0x0015520C = 0x00365060, the character's teleport reset (animation history 0x0032C3D8, facing
 *        state +0x2D0/+0x334, the components +0x520 and +0x3B0 (ground probe, which held a position copy),
 *        linear and angular velocity 0 through vtable +0x78/+0x7C into the physics proxy +0xF4) and
 *        0x0035BA80 (the skill manager +0x378 restarts the skill it runs).
 *   The game runs the same three steps on Cole itself (func_004AE434 = position in v2, rotation matrix in r7)
 *   to put him back where he stood when a UGC test play ends (0x003DCF88 keeps [0x00A6E9E4]'s world matrix
 *   +0xB0 when it starts and puts it back after) -- the closest thing to our feature in the game.
 *   Why it sticks: each frame Cole's movement (0x00367810, from the proxy sync 0x004A63A0 through his vtable
 *   +0x88) starts from his world position (0x004AAF28), and the sync then writes +0x90/+0x80 from the result.
 *   Every other copy (+0xB0 matrix, +0x1F0/+0x250 interpolation history, +0x1560 motion block, +0x3D0/
 *   +0x410) is made from +0x90/+0x80 -- why writing those (Stage B) changed nothing.
 * What this code adds around it:
 *   - The call is made from Cole's own per-frame update (hook 0x001578F8, after the game's body: Cole is
 *     not half-updated) on the game's thread; the matrix goes on the guest stack below r1 (free at a call
 *     boundary), the call gets its own frame below that. Cole is put 5 cm above the spot (never inside
 *     the ground he stood on), upright, facing the saved yaw (or as he faces now).
 *   - Refused (nothing written) while Cole is held by a parent (+0x64 with +0x1C: climbing, riding),
 *     switched off (+0x58: cutscenes) or down (health 0).
 *   - Fall-through guard: a far spot's ground may still be streaming in. For 4 s after the jump, if Cole
 *     has dropped 2.5 m below the spot without moving away (within 2 m), he is placed again (the same call).
 *   - The camera: turned to the saved yaw/pitch through the free camera hook (tpc_frame above).
 * Unused = nothing: Cole's update hook is set only while a Go waits or the guard runs; the free camera
 * hook only reads two floats into host memory for Save this spot.
 * Storage: %APPDATA%\inFAMOUS2-port\spots.ini (PS3_CHEATS_SPOTS=<file> instead, "" = this session only;
 * with PS3_OVERLAY_INI set, e.g. test runs, next to that file), seeded with two places in New Marais (the
 * cathedral spire's top, the cathedral roof below it); read again when it changes on disk. */
constexpr uint32_t kToc = 0x009DB730;              /* the EBOOT's TOC: every function descriptor's r2 */
constexpr uint32_t kOOrigin = 0x14, kOParent = 0x1C, kOOff = 0x58, kOAttached = 0x64, kOPos = 0x90, kOWorld = 0xB0;
constexpr uint32_t kOriginPos = 0x80;
constexpr float kSpotLift = 5.0f;
constexpr double kSpotReqSecs = 2.0;               /* a Go Cole's update has not served by then is dropped */
constexpr double kSettleSecs = 4.0;
constexpr float kSettleDrop = 250.0f, kSettleNear = 200.0f;

struct Spot {
    char name[32];                 /* [31] stays 0 */
    float x, y, z;                 /* Cole's world position (game units, ~cm; z up) */
    float facing;                  /* Cole's yaw (rad) */
    float cyaw, cpitch;            /* the free camera's target yaw / pitch (D+0x1C0 / +0x1C4, rad) */
    bool has_facing, has_cam;
};
constexpr int kSpotsMax = 32;
const Spot kSeeds[] = {
    { "Cathedral spire", -43695.0f, -22816.0f, 7786.0f, 0.0f, 0.0f, 0.0f, false, false },     /* the spire's top */
    { "Cathedral roof", -42024.77f, -24236.1f, 6180.76f, 0.0f, 0.0f, 0.0f, false, false },    /* below the spire */
};
/* The list and its file: the menu's thread (page, refresh) and F7's event thread, under s_spots_lock.
 * Names live in fixed buffers that s_spot_names point at for good (the page's combo reads them). */
std::mutex s_spots_lock;
Spot s_spots[kSpotsMax];
const char* s_spot_names[kSpotsMax];
int s_nspots, s_spot_sel;
char s_spots_path[600];
unsigned long long s_spots_mtime;
double s_spots_check_t = -10.0;
char s_spot_help[800], s_go_help[700];
/* A Go waiting for Cole's update, and the last outcome: any thread, never held over I/O. */
std::mutex s_req_lock;
Spot s_req;
uint32_t s_req_cole;
double s_req_t;
char s_spot_status[240] = "";
/* The guard (guest thread). */
uint32_t s_settle_cole;
double s_settle_t0;
float s_settle_p[3], s_settle_yaw;
int s_settle_n;

void spot_status(bool notice, const char* fmt, ...)
{
    char msg[240];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    { std::lock_guard<std::mutex> g(s_req_lock); snprintf(s_spot_status, sizeof s_spot_status, "%s", msg); }
    fprintf(stderr, "[cheats] spot: %s\n", msg);
    if (notice) ps3_cheats_notice(msg, 5.0);
}

void spots_path_init()
{
    char* p = s_spots_path;
    const size_t n = sizeof s_spots_path;
    p[0] = 0;
    if (const char* e = getenv("PS3_CHEATS_SPOTS")) { snprintf(p, n, "%s", e); return; }   /* "" = session only */
    if (const char* ini = getenv("PS3_OVERLAY_INI")) {          /* the menu's file elsewhere (tests): next to it */
        if (!*ini) return;
        snprintf(p, n, "%s", ini);
        char* a = strrchr(p, '\\');
        char* b = strrchr(p, '/');
        char* s = a > b ? a : b;
        if (s) snprintf(s + 1, n - (size_t)(s + 1 - p), "spots.ini");
        else snprintf(p, n, "spots.ini");
        return;
    }
#ifdef _WIN32
    if (const char* base = getenv("APPDATA")) if (*base) snprintf(p, n, "%s\\inFAMOUS2-port\\spots.ini", base);
#else
    if (const char* x = getenv("XDG_CONFIG_HOME")) { if (*x) { snprintf(p, n, "%s/infamous2-port/spots.ini", x); return; } }
    if (const char* h = getenv("HOME")) if (*h) snprintf(p, n, "%s/.config/infamous2-port/spots.ini", h);
#endif
}

unsigned long long file_mtime(const char* p)
{
    if (!p[0]) return 0;
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExA(p, GetFileExInfoStandard, &a)) return 0;
    return ((unsigned long long)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
#else
    struct stat st;
    return stat(p, &st) ? 0 : (unsigned long long)st.st_mtime;
#endif
}

char* trim(char* s)
{
    while (*s == ' ' || *s == '\t') s++;
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) s[--n] = 0;
    return s;
}

/* "name = x y z [facing [camera_yaw camera_pitch]]" */
bool spot_parse(char* line, Spot* s)
{
    char* eq = strchr(line, '=');
    if (!eq) return false;
    *eq = 0;
    const char* nm = trim(line);
    if (!*nm) return false;
    memset(s, 0, sizeof *s);
    snprintf(s->name, sizeof s->name - 1, "%s", nm);
    float v[6];
    int k = 0;
    const char* q = eq + 1;
    while (k < 6) {
        char* e;
        const float f = strtof(q, &e);
        if (e == q || !std::isfinite(f)) break;
        v[k++] = f;
        q = e;
    }
    if (k < 3) return false;
    for (int i = 0; i < 3; i++) if (v[i] < -1e6f || v[i] > 1e6f) return false;   /* the city is within +-1e5 */
    s->x = v[0]; s->y = v[1]; s->z = v[2];
    /* angles from a hand-edited file: into -pi..pi (wrap_pi's loop on the game's thread must stay short) */
    const float two_pi = 6.28318531f;
    if (k >= 4) { s->facing = remainderf(v[3], two_pi); s->has_facing = true; }
    if (k >= 6) { s->cyaw = remainderf(v[4], two_pi); s->cpitch = clampf(v[5], -1.6f, 1.6f); s->has_cam = true; }
    return true;
}

void spots_names_locked() { for (int i = 0; i < kSpotsMax; i++) s_spot_names[i] = s_spots[i].name; }

/* The file, or the seeds when there is none (the file is written at the first change). */
void spots_load_locked()
{
    FILE* f = s_spots_path[0] ? fopen(s_spots_path, "r") : nullptr;
    spots_names_locked();
    if (!f) {
        s_nspots = 0;
        for (const Spot& s : kSeeds) s_spots[s_nspots++] = s;
        s_spot_sel = 0;
        s_spots_mtime = 0;
        return;
    }
    char line[512], sel[32] = "";
    int n = 0;
    while (fgets(line, sizeof line, f)) {
        char* p = trim(line);
        if (!*p || *p == ';' || *p == '#') continue;
        if (!strncmp(p, "selected:", 9)) { snprintf(sel, sizeof sel, "%s", trim(p + 9)); continue; }
        Spot s;
        if (n < kSpotsMax && spot_parse(p, &s)) s_spots[n++] = s;
    }
    fclose(f);
    s_nspots = n;
    s_spot_sel = 0;
    for (int i = 0; i < n; i++) if (!strcmp(s_spots[i].name, sel)) s_spot_sel = i;
    s_spots_mtime = file_mtime(s_spots_path);
}

bool spots_write_locked()
{
    if (!s_spots_path[0]) return true;                        /* this session only */
    char dir[600], tmp[620];
    snprintf(dir, sizeof dir, "%s", s_spots_path);
    char* a = strrchr(dir, '\\');
    char* b = strrchr(dir, '/');
    if (char* s = a > b ? a : b) {
        *s = 0;
#ifdef _WIN32
        CreateDirectoryA(dir, NULL);                          /* there already: fails, fine */
#endif
    }
    snprintf(tmp, sizeof tmp, "%s.tmp", s_spots_path);
    FILE* f = fopen(tmp, "w");
    if (!f) return false;
    fprintf(f, "; inFAMOUS 2 port: saved spots for F2 > Cheats > Saved spots (F7 goes to the selected one).\n"
               "; One spot a line:  name = x y z [facing [camera_yaw camera_pitch]]\n"
               ";   x y z: Cole's position (game units, about 1 cm; z is up). facing: the way Cole looks;\n"
               ";   camera_yaw camera_pitch: the camera's angles (radians). A spot without them leaves Cole's\n"
               ";   facing and the camera as they are. Rename, edit or delete lines freely: the game reads\n"
               ";   the file again when it changes (while the Cheats page is open).\n");
    if (s_nspots) fprintf(f, "selected: %s\n", s_spots[s_spot_sel].name);
    for (int i = 0; i < s_nspots; i++) {
        const Spot& s = s_spots[i];
        fprintf(f, "%s = %.2f %.2f %.2f", s.name, (double)s.x, (double)s.y, (double)s.z);
        if (s.has_facing || s.has_cam) fprintf(f, " %.4f", (double)s.facing);
        if (s.has_cam) fprintf(f, " %.4f %.4f", (double)s.cyaw, (double)s.cpitch);
        fprintf(f, "\n");
    }
    const bool ok = !ferror(f);
    if (fclose(f) != 0 || !ok) { remove(tmp); return false; }
#ifdef _WIN32
    if (!MoveFileExA(tmp, s_spots_path, MOVEFILE_REPLACE_EXISTING)) { remove(tmp); return false; }
#else
    if (rename(tmp, s_spots_path)) { remove(tmp); return false; }
#endif
    s_spots_mtime = file_mtime(s_spots_path);
    return true;
}

/* Cole's world position as the game computes it (0x004AAF28 for an object no parent holds: +0x90 plus its
 * origin's +0x80) and his facing (the yaw of the world matrix +0xB0's first row: (cos, sin) x scale).
 * false: a parent holds him (+0x64 with +0x1C, as 0x004ABDFC tests): climbing, riding -- not a free spot. */
bool cole_world(uint32_t c, float p[3], float* yaw)
{
    if (vm_read8(c + kOAttached) && vm_read32(c + kOParent)) return false;
    const uint32_t org = vm_read32(c + kOOrigin);
    for (uint32_t k = 0; k < 3; k++)
        p[k] = rdf(c + kOPos + 4u * k) + (gptr(org) ? rdf(org + kOriginPos + 4u * k) : 0.0f);
    *yaw = atan2f(rdf(c + kOWorld + 4u), rdf(c + kOWorld));
    return true;
}

/* The game's own placing (func_004AE348): Cole at p (world), upright, facing yaw. Guest thread, from Cole's
 * update after the game's body (a call boundary: the guest stack below r1 is free). Layout below r1:
 * [frame .. +0x30) the call's header (it saves LR at frame+0x10), [+0x30 .. +0x70) the parameter area,
 * [+0x80 .. +0xC0) the matrix (16-byte aligned), up to sp; the call's own frame goes below `frame`. */
void place(struct ppu_context* ctx, uint32_t c, const float p[3], float yaw)
{
    const uint32_t sp = (uint32_t)ctx->gpr[1] & ~0xFu;
    const uint32_t frame = sp - 0x100u, m = frame + 0x80u;
    const float cs = cosf(yaw), sn = sinf(yaw);
    const float rows[16] = { cs, sn, 0.0f, 0.0f,   -sn, cs, 0.0f, 0.0f,   0.0f, 0.0f, 1.0f, 0.0f,
                             p[0], p[1], p[2], 1.0f };   /* w = 1: SetWorldPosition adds target - current to all 4 lanes */
    for (uint32_t i = 0; i < 16; i++) wrf(m + 4u * i, rows[i]);
    call_game(ctx, func_004AE348, [&](struct ppu_context* x) {
        x->gpr[1] = frame; x->gpr[2] = kToc; x->gpr[3] = c; x->gpr[4] = m; });
}

void spot_go(struct ppu_context* ctx, uint32_t c, const Spot& s)
{
    float p0[3], yaw0;
    if (vm_read8(c + kOOff)) { spot_status(true, "Go to %s: not now (Cole is in a scripted moment).", s.name); return; }
    if (!cole_world(c, p0, &yaw0)) { spot_status(true, "Go to %s: Cole is holding on to something; let go first.", s.name); return; }
    if (!(rdf(c + kHp) > 0.0f)) { spot_status(true, "Go to %s: not now (Cole is down).", s.name); return; }
    const float p[3] = { s.x, s.y, s.z + kSpotLift };
    const float yaw = s.has_facing ? s.facing : std::isfinite(yaw0) ? yaw0 : 0.0f;
    place(ctx, c, p, yaw);
    float p1[3] = { 0, 0, 0 }, yaw1 = 0.0f;
    cole_world(c, p1, &yaw1);
    fprintf(stderr, "[cheats] spot: %s: from (%.1f %.1f %.1f) facing %.3f to (%.1f %.1f %.1f) facing %.3f: now (%.1f %.1f %.1f) "
            "facing %.3f, velocity copy (%.1f %.1f %.1f)\n", s.name, (double)p0[0], (double)p0[1], (double)p0[2], (double)yaw0,
            (double)p[0], (double)p[1], (double)p[2], (double)yaw, (double)p1[0], (double)p1[1], (double)p1[2], (double)yaw1,
            (double)rdf(c + 0x1570), (double)rdf(c + 0x1574), (double)rdf(c + 0x1578));
    s_settle_cole = c;
    s_settle_t0 = now_s();
    memcpy(s_settle_p, p, sizeof s_settle_p);
    s_settle_yaw = yaw;
    s_settle_n = 0;
    s_settle_on.store(true);
    if (s.has_cam && s_mouse_hook && ppu_hook_exists(kFnFreeCam)) {   /* the free camera hook turns it (tpc_frame) */
        s_tpc_yaw = s.cyaw;
        s_tpc_pitch = s.cpitch;
        s_tpc_t0 = now_s();
        s_tpc_cancel = false;
        s_tpc_on.store(1, std::memory_order_release);
    }
    spot_status(true, "Went to %s.", s.name);
}

/* The fall-through guard, each of Cole's updates for kSettleSecs after a Go. */
void spot_settle(struct ppu_context* ctx, uint32_t c)
{
    const double t = now_s() - s_settle_t0;
    float p[3], yaw;
    if (c != s_settle_cole || t > kSettleSecs || !cole_world(c, p, &yaw)) {
        s_settle_on.store(false);
        fprintf(stderr, "[cheats] spot: guard over after %.2f s, %d re-placement(s)\n", t, s_settle_n);
        return;
    }
    if (fabsf(p[0] - s_settle_p[0]) < kSettleNear && fabsf(p[1] - s_settle_p[1]) < kSettleNear &&
        p[2] < s_settle_p[2] - kSettleDrop && !vm_read8(c + kOOff) && rdf(c + kHp) > 0.0f) {
        place(ctx, c, s_settle_p, s_settle_yaw);
        s_settle_n++;
        fprintf(stderr, "[cheats] spot: Cole fell to z %.1f (spot %.1f) %.2f s after the jump: placed again (%d)\n",
                (double)p[2], (double)s_settle_p[2], t, s_settle_n);
    }
}

void spot_tick(struct ppu_context* ctx, uint32_t c)
{
    if (g_tp_pending.exchange(0, std::memory_order_acquire)) {
        Spot s;
        uint32_t want;
        double t;
        { std::lock_guard<std::mutex> g(s_req_lock); s = s_req; want = s_req_cole; t = s_req_t; }
        if (c != want || now_s() - t > kSpotReqSecs)
            spot_status(true, "Go to %s: not done (the game was paused or loading); press it again in play.", s.name);
        else
            spot_go(ctx, c, s);
    }
    if (s_settle_on.load()) spot_settle(ctx, c);
    if (!g_tp_pending.load() && !s_settle_on.load()) hooks_update();   /* Cole's update hook off again if unused */
}

/* ---- the Saved spots entries (menu thread; Go also from F7's event thread) ---- */
int apply_spot(ps3_cheat* c)
{
    std::lock_guard<std::mutex> g(s_spots_lock);
    if (!s_nspots) return 0;
    const int i = (int)c->value;
    s_spot_sel = i < 0 ? 0 : i >= s_nspots ? s_nspots - 1 : i;
    spots_write_locked();                                     /* the pick is kept (the file's "selected:") */
    return 1;
}

int apply_spot_go(ps3_cheat*)
{
    const uint32_t c = player();
    if (!c) { spot_status(true, "Go to saved spot: Cole is not in play."); return 0; }
    Spot s;
    bool have = false;
    {
        std::lock_guard<std::mutex> g(s_spots_lock);
        if (s_nspots) { s = s_spots[s_spot_sel]; have = true; }
    }
    if (!have) { spot_status(true, "Go to saved spot: no saved spots (Save this spot adds one)."); return 0; }
    { std::lock_guard<std::mutex> g(s_req_lock); s_req = s; s_req_cole = c; s_req_t = now_s(); }
    g_tp_pending.store(1, std::memory_order_release);
    hooks_update();                                           /* Cole's update hook: it jumps there next frame */
    return 1;
}

int apply_spot_save(ps3_cheat*)
{
    const uint32_t c = player();
    if (!c) { spot_status(true, "Save this spot: Cole is not in play."); return 0; }
    float p[3], yaw;
    if (!cole_world(c, p, &yaw)) { spot_status(true, "Save this spot: Cole is holding on to something; let go first."); return 0; }
    if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) {
        spot_status(true, "Save this spot: Cole's position does not read right now; try again.");
        return 0;
    }
    Spot s;
    memset(&s, 0, sizeof s);
    s.x = p[0]; s.y = p[1]; s.z = p[2];
    s.facing = yaw; s.has_facing = std::isfinite(yaw);
    const double ct = s_cam_t.load(std::memory_order_acquire);
    if (ct >= 0.0 && now_s() - ct < 1.0) {                    /* the free camera ran within the last second */
        uint32_t b = s_cam_yaw_bits.load(std::memory_order_relaxed); memcpy(&s.cyaw, &b, 4);
        b = s_cam_pitch_bits.load(std::memory_order_relaxed); memcpy(&s.cpitch, &b, 4);
        s.has_cam = std::isfinite(s.cyaw) && std::isfinite(s.cpitch);
    }
    bool full = false, wrote = false;
    {
        std::lock_guard<std::mutex> g(s_spots_lock);
        if (s_nspots >= kSpotsMax) full = true;
        else {
            int k = 1;                                        /* "Spot <k> (MM-DD HH:MM)", k not used yet */
            for (;; k++) {
                char pre[16];
                snprintf(pre, sizeof pre, "Spot %d", k);
                const size_t l = strlen(pre);
                bool used = false;
                for (int i = 0; i < s_nspots; i++)
                    if (!strncmp(s_spots[i].name, pre, l) && (s_spots[i].name[l] == 0 || s_spots[i].name[l] == ' ')) used = true;
                if (!used) break;
            }
            const time_t now = time(nullptr);
            struct tm tmv;
#ifdef _WIN32
            localtime_s(&tmv, &now);
#else
            localtime_r(&now, &tmv);
#endif
            snprintf(s.name, sizeof s.name - 1, "Spot %d (%02d-%02d %02d:%02d)", k, tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min);
            s_spots[s_nspots++] = s;
            s_spot_sel = s_nspots - 1;
            wrote = spots_write_locked();
        }
    }
    if (full) { spot_status(true, "Save this spot: the list is full (%d); delete some lines in %s.", kSpotsMax, s_spots_path); return 0; }
    spot_status(true, "Saved %s: x %.0f y %.0f z %.0f%s%s", s.name, (double)s.x, (double)s.y, (double)s.z,
                s.has_cam ? "" : " (without the camera: the free camera was not running -- aiming or paused?)",
                wrote ? "" : " -- the file could not be written, kept for this session");
    return 1;
}

/* Picking a spot or saving one changes neither play nor progress (PS3_CHEAT_NO_CASUAL: RecompLauncher's
 * unlocks stay Ranked); going there (spotgo, F7) does. */
ps3_cheat s_spot = { "spot", "Spot", s_spot_help, "Saved spots", PS3_CHEAT_CHOICE, apply_spot,
    0, 0, 0, NULL, s_spot_names, 0, NULL, PS3_CHEAT_NO_REMEMBER | PS3_CHEAT_NO_CASUAL };
ps3_cheat s_spotgo = { "spotgo", "Go to saved spot (F7)", s_go_help, "Saved spots", PS3_CHEAT_ACTION, apply_spot_go,
    0, 0, 0, NULL, NULL, 0, NULL, PS3_CHEAT_HOTKEY };
ps3_cheat s_spotsave = { "spotsave", "Save this spot",
    "Adds where Cole stands now (and the camera) as a new spot.", "Saved spots", PS3_CHEAT_ACTION, apply_spot_save, 0, 0, 0, NULL, NULL, 0, NULL, PS3_CHEAT_NO_CASUAL };

/* The page's texts and the combo (menu thread; also at start). spots.ini changed on disk: read again. */
void spots_texts_locked()
{
    s_spot.choices = s_spot_names;
    s_spot.n_choices = s_nspots;
    s_spot.value = s_spot_sel;
    const char* where = s_spots_path[0] ? s_spots_path : "this session only (PS3_CHEATS_SPOTS is empty)";
    if (s_nspots) {
        const Spot& s = s_spots[s_spot_sel];
        snprintf(s_spot_help, sizeof s_spot_help, "The spot Go to saved spot (F7) uses. Kept in %s.\nx %.0f  y %.0f  z %.0f, %s, %s.",
                 where, (double)s.x, (double)s.y, (double)s.z, s.has_facing ? "facing as saved" : "facing as Cole is",
                 s.has_cam ? "camera as saved" : "camera as it is");
    } else
        snprintf(s_spot_help, sizeof s_spot_help, "No saved spots yet: Save this spot adds one.\nKept in %s.", where);
    char st[240];
    { std::lock_guard<std::mutex> g(s_req_lock); snprintf(st, sizeof st, "%s", s_spot_status); }
    snprintf(s_go_help, sizeof s_go_help, "Puts Cole at the picked spot (F7 too, menu open or closed).%s%s",
             st[0] ? "\nLast: " : "", st);
}

void spots_refresh()
{
    std::lock_guard<std::mutex> g(s_spots_lock);
    const double t = now_s();
    if (t - s_spots_check_t >= 1.0) {
        s_spots_check_t = t;
        const unsigned long long mt = file_mtime(s_spots_path);
        if (mt && mt != s_spots_mtime) {
            spots_load_locked();
            fprintf(stderr, "[cheats] spot: %s changed: %d spot(s)\n", s_spots_path, s_nspots);
        }
    }
    spots_texts_locked();
}

/* ---- Crowd density (PS3_CROWD_DENSITY, percent: 100 = the game's; 2026-12-04; NOTES.md "Crowd density") -----
 * Two places put ambient characters on the street (EBOOT v1.04, static; checked in runs crowd0, crowd5, crowd-pg*):
 * - The pedestrian manager (PED_SPAWNER, a 7296-byte object, ctor 0x002E1318): its budget update 0x002E46E8
 *   allows new spawn requests up to its data's count for the street's density level (cfg = [r3+0x14]: seven
 *   counts at cfg+0x54; the level-6 count is the hard limit) minus the live walkers; 0x002E3D98 (r3 = the
 *   manager) serves the requests (in free roam with no cap of its own; r3+0x1A44 binds only while a mission
 *   without walkers runs). See hook_ped_spawn for what the setting does there.
 * - The population director (its per-frame update 0x000A8FB4, r3 = the director, through its vtable): the street
 *   events (wounded people to heal, groups the karma moments use; 2-4 characters each) up to MAX_CHARACTERS
 *   (+0xE0, lit districts) or MAX_CHARACTERS_IN_DARKNESS (+0xE4, blacked-out ones), minus the characters its live
 *   groups hold (528-byte array at +0xB0, count +0xB4). The script sets both caps through the class's property
 *   table (records 0x0097AA5C/0x0097AA90).
 * PS3_CROWD_DENSITY (the menu) is the share of walkers (hook_ped_spawn). PS3_CROWD_EVENTS (tests only, percent)
 * scales the director's two caps for its own call (at least 1 when the game's is above 0; put back after the call
 * unless the call changed them): fewer karma moments, a gameplay change, so not in the menu. Neither touches what
 * a mission or the story places itself; fewer new spawns only, the ones already out walk off and despawn as in
 * the game. Each hook is set only below 100% (or with PS3_CROWD_LOG=1: a [crowd] line every 2 s from each). */
constexpr uint32_t kFnCrowdDirector = 0x000A8FB4, kCrowdCap = 0xE0, kCrowdCapDark = 0xE4;
std::atomic<int> s_crowd_pct{100};     /* PS3_CROWD_DENSITY: the pedestrians */
std::atomic<int> s_events_pct{100};    /* PS3_CROWD_EVENTS: the director's groups */
bool s_crowd_log;                      /* PS3_CROWD_LOG=1: [crowd] a line every 2 s from each update */
double s_crowd_said, s_events_said;

int32_t crowd_scale(int32_t cap, int pct)
{
    if (cap <= 0 || pct <= 0) return cap <= 0 ? cap : 0;   /* 0 = none at all: a test value, not in the menu */
    const int32_t s = (int32_t)(((int64_t)cap * pct + 50) / 100);
    return s < 1 ? 1 : s;
}
bool crowd_log_due(double& said)
{
    if (!s_crowd_log) return false;
    const double t = (double)ps3_ms_now() / 1000.0;
    if (t - said < 2.0) return false;
    said = t;
    return true;
}
/* The walkers: the share of the street's own count. The game's numbers (the data's per-level counts, 100 at
 * Lost and Found) sit far above what its spawn points supply (~11 walkers there), so scaling them changes
 * nothing; the street's real count is measured instead. Entries of the manager's list (r3+0x180, count
 * r3+0x184, 48 bytes): +0x20 = the walker it spawned (0 = a request of this frame, its spawn point picked),
 * +0x10 != 0 = skip it; 0x002E3D98 then drops a skipped request without a walker (as it drops any request it
 * could not serve). Live + requests is what the street would hold; its highest value over the last 20 s is
 * kept (requests keep coming each frame while there is room, so it stays measurable while we hold walkers back),
 * and only enough requests to reach pct% of it are served, the newest first as the game serves them. */
constexpr uint32_t kFnPedSpawn = 0x002E3D98, kPedList = 0x180, kPedListN = 0x184, kPedEntry = 48;
int32_t s_ped_ref;                     /* the street's count: highest live + requests of the window */
double s_ped_ref_t;                    /* when it was last raised */
void hook_ped_spawn(struct ppu_context* ctx, ppu_hook_body body)
{
    const uint32_t a = (uint32_t)ctx->gpr[3];
    if (gptr(a)) g_inf2_ped_mgr = a;       /* (critcuts) PS3_CRIT_HALFANIM: only street walkers get the half rate */
    const int pct = s_crowd_pct.load(std::memory_order_relaxed);
    const uint32_t arr = gptr(a) ? vm_read32(a + kPedList) : 0u;
    const int32_t n = gptr(arr) ? (int32_t)vm_read32(a + kPedListN) : 0;
    if (n <= 0 || n > 128) {
        ppu_hook_call(ctx, body);
        return;
    }
    int32_t live = 0, req = 0;
    for (int32_t i = 0; i < n; i++) {
        const uint32_t e = arr + (uint32_t)i * kPedEntry;
        if (vm_read32(e + 0x20)) live++;
        else if (!vm_read32(e + 0x10)) req++;
    }
    const double t = (double)ps3_ms_now() / 1000.0;
    if (live + req >= s_ped_ref || t - s_ped_ref_t > 20.0) {
        s_ped_ref = live + req;
        s_ped_ref_t = t;
    }
    const int32_t target = pct >= 100 ? s_ped_ref : crowd_scale(s_ped_ref, pct);
    int32_t serve = target - live, held = 0;
    if (pct < 100) {
        for (int32_t i = n - 1; i >= 0; i--) {     /* the game's own order: from the end of the list */
            const uint32_t e = arr + (uint32_t)i * kPedEntry;
            if (vm_read32(e + 0x20) || vm_read32(e + 0x10)) continue;
            if (serve > 0) { serve--; continue; }
            vm_write32(e + 0x10, 1u);
            held++;
        }
    }
    ppu_hook_call(ctx, body);
    if (crowd_log_due(s_crowd_said))
        fprintf(stderr, "[crowd] t=%.1f walkers %08X (%d%%): live %d, requests %d, street %d -> %d, held back %d\n", t, a, pct,
                live, req, s_ped_ref, target, held);
}
void hook_crowd_director(struct ppu_context* ctx, ppu_hook_body body)
{
    const uint32_t a = (uint32_t)ctx->gpr[3];
    const int pct = s_events_pct.load(std::memory_order_relaxed);
    if (!gptr(a)) {
        ppu_hook_call(ctx, body);
        return;
    }
    const int32_t c0 = (int32_t)vm_read32(a + kCrowdCap), c1 = (int32_t)vm_read32(a + kCrowdCapDark);
    const int32_t s0 = pct >= 100 ? c0 : crowd_scale(c0, pct), s1 = pct >= 100 ? c1 : crowd_scale(c1, pct);
    if (pct >= 100) {
        ppu_hook_call(ctx, body);                 /* only for PS3_CROWD_LOG at 100% */
    } else {
        vm_write32(a + kCrowdCap, (uint32_t)s0);
        vm_write32(a + kCrowdCapDark, (uint32_t)s1);
        ppu_hook_call(ctx, body);
        if ((int32_t)vm_read32(a + kCrowdCap) == s0) vm_write32(a + kCrowdCap, (uint32_t)c0);
        if ((int32_t)vm_read32(a + kCrowdCapDark) == s1) vm_write32(a + kCrowdCapDark, (uint32_t)c1);
    }
    if (crowd_log_due(s_events_said)) {
        const uint32_t n = vm_read32(a + 0xB4), arr = vm_read32(a + 0xB0);
        char g[512];
        int k = 0;
        g[0] = 0;
        for (uint32_t i = 0; i < n && i < 24 && gptr(arr) && k < (int)sizeof g - 48; i++) {   /* a group: parent, cached, lists */
            const uint32_t e = arr + i * 528;
            k += snprintf(g + k, sizeof g - (size_t)k, " [%d c%d %d/%d]", (int)vm_read32(e + 0x14), (int)vm_read32(e + 0x20),
                          (int)vm_read32(e + 0x44), (int)vm_read32(e + 0xD4));
        }
        fprintf(stderr, "[crowd] t=%.1f director %08X: cap %d / dark %d -> %d / %d (%d%%), live groups %u:%s\n",
                (double)ps3_ms_now() / 1000.0, a, c0, c1, s0, s1, pct, n, g);
    }
}
int crowd_pct_of(const char* v)
{
    int p = (v && *v) ? atoi(v) : 100;
    if (p < 0 || p > 100 || (p == 0 && !(v && v[0] == '0'))) p = 100;
    return p;
}
void crowd_set(const char* v, const char* how)
{
    const int p = crowd_pct_of(v);
    const int was = s_crowd_pct.exchange(p);
    if (was != p || !strcmp(how, "at start"))
        fprintf(stderr, "[crowd] Crowd density %s: %d%%%s\n", how, p,
                ppu_hook_exists(kFnPedSpawn) ? "" : " (NOT applied: this build's lift has no pedestrian hook)");
    ppu_hook_set(kFnPedSpawn, (p < 100 || s_crowd_log || inf2_dlogic_half_on()) ? hook_ped_spawn : nullptr);
}
/* PS3_CROWD_DENSITY, the menu (ps3_settings.h): live (new spawns follow at once; the walking crowd thins out). */
int crowd_apply(const char* v)
{
    crowd_set(v, "set");
    return ppu_hook_exists(kFnPedSpawn) ? 1 : 0;
}
std::atomic<bool> s_crowd_read{false};
void crowd_first()
{
    if (s_crowd_read.load(std::memory_order_relaxed) || s_crowd_read.exchange(true)) return;
    const char* empty = getenv("PS3_BENCH_EMPTY");      /* (benchmark pictures: nobody new on the street) */
    const bool none = empty && !strcmp(empty, "1");
    crowd_set(none ? "0" : getenv("PS3_CROWD_DENSITY"), "at start");
    const int e = none ? 0 : crowd_pct_of(getenv("PS3_CROWD_EVENTS"));
    s_events_pct.store(e);
    if (e < 100) fprintf(stderr, "[crowd] PS3_CROWD_EVENTS: ambient groups at %d%%\n", e);
    ppu_hook_set(kFnCrowdDirector, (e < 100 || s_crowd_log) ? hook_crowd_director : nullptr);
}

/* ---- [script] mods' scripts: the game's side (engine/libs/game/inf2_script.h; docs/SCRIPTING.md) ------------------
 * What the script host may read and change, and the events the hooks report to it. Everything here runs from Cole's
 * update hook after the game's body (hook_cole_update -> inf2_script_tick), where the cheats' own game calls run.
 *
 * The events come from the game's event bus (found by the MAP agent, work/maps/modding/BOARD.md): RaiseEvent
 * 0x0030A038(r3 bus, r4 event number 0..109, r5 -> {entries, count}; an entry = u32 kind, u32 value). The hook only
 * reads the arguments, queues, and runs the game's call unchanged; it is set only while a script listens to one of
 * the bus's events. Cole's health and his hits come from SetHealth and TakeDamage (the hooks Invincibility and
 * One-hit kills use). PS3_SCRIPT_PROBE=1 (tests): every bus event, pad button and ground change is logged. */
constexpr uint32_t kFnRaiseEvent = 0x0030A038;
constexpr uint32_t kColeGround = 0x3C0;            /* what Cole stands on, 0 = in the air */
constexpr uint32_t kMission = 0x00B0328C;          /* the mission that runs, 0 = free roam */
constexpr uint32_t kColePosCopy = 0x1560, kColeVelCopy = 0x1570;
struct ppu_context* s_sc_ctx;                      /* the tick's registers (guest thread) */
bool s_sc_probe;

uint32_t sc_player() { return player(); }
void sc_health(float* cur, float* mx) { const uint32_t c = player(); *cur = rdf(c + kHp); *mx = rdf(c + kHpMax); }
void sc_energy(float* cur, float* mx) { const uint32_t c = player(); *cur = rdf(c + kEnergy); *mx = rdf(c + kEnergyMax); }
void sc_set_health(float v)                        /* the game's ApplyHealthDelta, as its own healing and damage go */
{
    const uint32_t c = player();
    const float d = v - rdf(c + kHp);
    if (d != 0.0f)
        call_game(s_sc_ctx, func_00363E54, [&](struct ppu_context* x) {
            x->gpr[3] = c; x->gpr[4] = 0; x->gpr[5] = 0; x->fpr[1] = (double)d; });
}
void sc_set_energy(float v) { wrf(player() + kEnergy, v); }
int sc_position(float p[3], float* facing)
{
    const uint32_t c = player();
    if (cole_world(c, p, facing)) return 1;
    for (uint32_t k = 0; k < 3; k++) p[k] = rdf(c + kColePosCopy + 4u * k);   /* held by something: the game's own copy */
    *facing = atan2f(rdf(c + kOWorld + 4u), rdf(c + kOWorld));
    return 0;
}
void sc_velocity(float v[3]) { const uint32_t c = player(); for (uint32_t k = 0; k < 3; k++) v[k] = rdf(c + kColeVelCopy + 4u * k); }
int sc_in_mission() { return vm_read32(kMission) != 0; }
int sc_grounded() { return vm_read32(player() + kColeGround) != 0; }
const char* sc_place(const float p[3], const float* facing)   /* as Go to saved spot: the same refusals, the same guard */
{
    const uint32_t c = player();
    float p0[3], yaw = 0.0f;
    if (vm_read8(c + kOOff)) return "Cole is in a scripted moment";
    if (!cole_world(c, p0, &yaw)) return "Cole is holding on to something";
    if (!(rdf(c + kHp) > 0.0f)) return "Cole is down";
    if (facing) yaw = *facing;
    if (!std::isfinite(yaw)) yaw = 0.0f;
    place(s_sc_ctx, c, p, yaw);
    if (fabsf(p[0] - p0[0]) + fabsf(p[1] - p0[1]) > 10000.0f) {   /* over 100 m: the ground there may still be loading */
        s_settle_cole = c; s_settle_t0 = now_s(); memcpy(s_settle_p, p, sizeof s_settle_p); s_settle_yaw = yaw; s_settle_n = 0;
        s_settle_on.store(true);
    }
    return nullptr;
}
float sc_karma() { return rdf(kKarma); }
const char* sc_karma_rank() { return kRankName[rank_of(rdf(kKarma))]; }
void sc_add_karma(float d)
{
    s_karma_bypass = true;
    call_game(s_sc_ctx, func_0012FC6C, [&](struct ppu_context* x) {
        x->gpr[3] = kG; x->gpr[5] = (uint64_t)(int64_t)-1; x->fpr[1] = (double)d; });
    s_karma_bypass = false;
}
void sc_xp(uint32_t* avail, uint32_t* earned) { *avail = gptr(s_xp) ? vm_read32(s_xp) : 0; *earned = gptr(s_xp) ? vm_read32(s_xp + 4) : 0; }
void sc_add_xp(int n) { xp_add(n); }
int sc_power(int id)
{
    if (id < 0 || id >= kNPowers) return -1;
    const uint32_t w = vm_read32(kPowerWords + 4u * (uint32_t)id);
    return ((w & 7u) == 7u && !(w & 0x10u)) || (w & 8u);
}
const char* sc_set_power(int id, int on)           /* the game's SetPowerState, as Unlock all powers gives them */
{
    if (id < 0 || id >= kNPowers) return "there is no such power";
    const uint32_t skill = hero_powers(s_sc_ctx, player());
    if (!skill || !gptr(vm_read32(skill + kSkillPowerDefs + 4u * (uint32_t)id))) return "there is no such power";
    const uint32_t cur = vm_read32(kPowerWords + 4u * (uint32_t)id);
    if (id == kPwPincer && sc_power(id) != 1) return "its mission gives this power";
    if (g_pw.load() || (!on && (cur & kPwMark))) return "the Unlock all powers cheat keeps the powers";
    if ((sc_power(id) == 1) == (on != 0)) return nullptr;
    set_power(s_sc_ctx, id, on ? ((cur | 7u) & ~0x10u) : (cur & ~(7u | 8u)));
    return nullptr;
}
/* The game's held-button bits (pad 0, [kPadPtr] + 0x1C), read off a run that pressed each button (PS3_SCRIPT_PROBE). */
uint32_t sc_pad_word() { const uint32_t p = vm_read32(kPadPtr); return gptr(p) ? vm_read32(p + kPadHeld) : 0; }
uint32_t sc_pad()
{
    static const struct { uint32_t game, api; } k[] = {
        { 0x0001, INF2_PAD_UP }, { 0x0002, INF2_PAD_DOWN }, { 0x0004, INF2_PAD_LEFT }, { 0x0008, INF2_PAD_RIGHT },
        { 0x0010, INF2_PAD_TRIANGLE }, { kBtnCross, INF2_PAD_CROSS }, { 0x0040, INF2_PAD_SQUARE }, { kBtnCircle, INF2_PAD_CIRCLE },
        { 0x0100, INF2_PAD_L1 }, { 0x0200, INF2_PAD_L2 }, { 0x0400, INF2_PAD_R1 }, { 0x0800, INF2_PAD_R2 },
        { 0x4000, INF2_PAD_L3 }, { 0x8000, INF2_PAD_R3 },
    };
    const uint32_t w = sc_pad_word();
    uint32_t r = 0;
    for (const auto& b : k) if (w & b.game) r |= b.api;
    return r;
}
void sc_message(const char* text, double secs) { ps3_cheats_notice(text, secs); fprintf(stderr, "[script] message: %s\n", text); }
void sc_want(uint32_t) { hooks_update(); }
const inf2_script_game kScriptGame = {
    sc_player, sc_health, sc_energy, sc_set_health, sc_set_energy, sc_position, sc_velocity, sc_grounded, sc_in_mission, sc_place,
    sc_karma, sc_karma_rank, sc_add_karma, sc_xp, sc_add_xp, sc_power, sc_set_power, sc_pad, sc_message, sc_want };

constexpr uint32_t kBusEvents = INF2_EVM(INF2_EV_DEFEATED) | INF2_EVM(INF2_EV_JUMPED) |
    INF2_EVM(INF2_EV_POWER_USED) | INF2_EVM(INF2_EV_MISSION_STARTED) | INF2_EVM(INF2_EV_MISSION_FINISHED) |
    INF2_EVM(INF2_EV_MISSION_FAILED) | INF2_EVM(INF2_EV_CHECKPOINT) | INF2_EVM(INF2_EV_PICKUP) | INF2_EVM(INF2_EV_DIED) |
    INF2_EVM(INF2_EV_SPAWNED);

/* An NPC (classes 9 and 10, by its vtable), its side and kind; the game's own "this damage is Cole's" 0x000CFBAC(r3
 * damage): the source's owner chain holds Cole, or the record credits him. In place, with the registers put back: a
 * game call must never get a copy of the context (the runtime keeps the address of the running one). (All from the MAP agent, checked against the game's script tables.) */
constexpr uint32_t kNpcVt = 0x009412F8, kBeastVt = 0x00936788, kNpcFaction = 0x12AC, kNpcKind = 0x12B0, kCivilian = 0x2D4;
constexpr uint32_t kDmgType = 0x78, kDmgMelee = 4;
bool is_npc(uint32_t o) { if (!gptr(o)) return false; const uint32_t v = vm_read32(o); return v == kNpcVt || v == kBeastVt; }
bool damage_by_cole(struct ppu_context* ctx, uint32_t dmg)
{
    if (!gptr(dmg)) return false;
    const ppu_context saved = *ctx;                /* as hero_powers; on the stack: this one runs inside other game calls */
    ctx->gpr[3] = dmg;
    ppu_hook_call(ctx, func_000CFBAC);
    const bool mine = (ctx->gpr[3] & 0xFFu) != 0;
    *ctx = saved;
    return mine;
}
void sc_post(int ev, double a = 0, double b = 0, double c = 0, double d = 0)
{
    const inf2_event e = { ev, { a, b, c, d, 0, 0 } };
    inf2_script_post(&e);
}

bool script_hit(struct ppu_context* ctx, uint32_t victim, uint32_t dmg) { return is_npc(victim) && damage_by_cole(ctx, dmg); }
void script_hit_done(uint32_t victim, uint32_t dmg, float amount, float left)
{
    sc_post(INF2_EV_HIT, (double)amount, left > 0.0f ? (double)left : 0.0, (vm_read32(dmg + kDmgType) & kDmgMelee) != 0,
            vm_read32(victim + kNpcFaction) == kCivilian);
}

/* [guns] 0x00279BFC(r3 world): the world is emptied. Only 0x0037A08C calls it, in each of its modes: a load, a respawn, the way to the title */
constexpr uint32_t kFnWorldEmptied = 0x00279BFC;
std::atomic<ppu_hook_fn> s_world_under{nullptr};
std::atomic<bool> s_bus_ready{false};              /* Cole's first update has come: the module's own hooks are in their slots (see bus_hook_update) */
void hook_world_emptied(struct ppu_context* ctx, ppu_hook_body body)
{
    pc_guns_game_new_world();
    if (const ppu_hook_fn under = s_world_under.load(std::memory_order_acquire)) under(ctx, body);
    else ppu_hook_call(ctx, body);
}
void world_hook_update()
{
    static bool done;                              /* the switch is the start's: put in once, on top of whatever is there */
    if (done || !pc_guns_on() || !s_bus_ready.load(std::memory_order_acquire)) return;   /* (at the start the module is not loaded: no slot yet, and natives/main's own hook would go over this one) */
    done = true;
    s_world_under.store(ppu_hook_get(kFnWorldEmptied), std::memory_order_release);
    if (!ppu_hook_exists(kFnWorldEmptied) || !ppu_hook_set(kFnWorldEmptied, hook_world_emptied))
        fprintf(stderr, "[guns] no slot 00279BFC in this build: a loaded game is known by Cole's address only\n");
}

std::atomic<ppu_hook_fn> s_bus_under{nullptr};     /* the hook that was in the bus's slot before this one */
void hook_raise_event(struct ppu_context* ctx, ppu_hook_body body)   /* 0x0030A038(r3 bus, r4 event, r5 -> arguments) */
{
    const uint32_t ev = (uint32_t)ctx->gpr[4], l = (uint32_t)ctx->gpr[5];
    const uint32_t n = gptr(l) ? vm_read32(l + 4) : 0, e = n && n <= 8 ? vm_read32(l) : 0;
    auto arg = [&](uint32_t i) -> uint32_t { return gptr(e) && i < n ? vm_read32(e + 8u * i + 4u) : 0; };
    if (s_sc_probe) {
        static int seen[110];
        if (ev < 110 && seen[ev]++ < 40) {
            char b[300];
            size_t w = (size_t)snprintf(b, sizeof b, "[script-probe] bus %u:", ev);
            for (uint32_t i = 0; gptr(e) && i < n; i++) {
                const uint32_t k = vm_read32(e + 8u * i), v = vm_read32(e + 8u * i + 4u);
                if (k == 3) { float f; memcpy(&f, &v, 4); w += (size_t)snprintf(b + w, sizeof b - w, " f%g", (double)f); }
                else if (k == 6) w += (size_t)snprintf(b + w, sizeof b - w, " b%u", v >> 24);
                else w += (size_t)snprintf(b + w, sizeof b - w, " %u:%08X", k, v);
            }
            fprintf(stderr, "%s (t=%.2f thread %08X)\n", b, now_s(), (uint32_t)(ctx->gpr[13]));
        }
    }
    if (pc_guns_on() || pc_hits_wanted()) pc_guns_game_event(ctx, ev, arg(0), arg(1));   /* [guns] */
    if (ev >= 80 && ev <= 82) pc_fp_power(ev, arg(0));               /* [first person] what his hands do for it */
    if (ev == 29) pc_fp_hit(arg(0));                                 /* and the side a hit comes from */
    switch (ev) {
    case 12: {                                     /* NPC defeated (once per NPC): the NPC, the damage */
        if (!(g_inf2_script_mask & INF2_EVM(INF2_EV_DEFEATED))) break;
        const uint32_t npc = arg(0);
        const bool ok = is_npc(npc);
        sc_post(INF2_EV_DEFEATED, damage_by_cole(ctx, arg(1)), ok && vm_read32(npc + kNpcFaction) == kCivilian,
                ok ? (double)(int32_t)vm_read32(npc + kNpcKind) : -1.0);
        break;
    }
    case 70: if (arg(0) == 0 && n) sc_post(INF2_EV_JUMPED); break;      /* jump state: 0 = the launch (65 also comes for a fall) */
    case 30: inf2_script_on_died(); break;
    case 80: sc_post(INF2_EV_POWER_USED, (double)(int32_t)arg(0)); break;
    case 58: sc_post(INF2_EV_MISSION_STARTED); break;
    case 59: sc_post(INF2_EV_MISSION_STARTED, 1); break;
    case 54: sc_post(INF2_EV_MISSION_FINISHED); break;
    case 57: sc_post(INF2_EV_MISSION_FAILED); break;
    case 52: sc_post(INF2_EV_MISSION_FAILED, 1); break;
    case 9:  sc_post(INF2_EV_CHECKPOINT); break;
    case 10: sc_post(INF2_EV_PICKUP, (double)(int32_t)arg(1)); break;
    default: break;
    }
    if (const ppu_hook_fn under = s_bus_under.load(std::memory_order_acquire)) under(ctx, body);   /* the world clock's */
    else ppu_hook_call(ctx, body);
}
/* The bus's slot has two users: the world clock (inf2_worldclock.c hook_events; it wakes what an event names) and the
 * scripts. The clock sets its own before the first frame and keeps it, so this one goes on top of whatever is there, calls
 * it, and leaves it in the slot when no script listens. Not before Cole's first update (s_bus_ready): earlier, the clock
 * would take this hook for the one before it, and the two would call each other. */
void hook_lab_events(struct ppu_context* ctx, ppu_hook_body body);   /* [fpslab] the end of this file */
void bus_hook_update(bool want)
{
    if (!s_bus_ready.load(std::memory_order_acquire)) return;
    const ppu_hook_fn now = ppu_hook_get(kFnRaiseEvent);
    if (now == hook_lab_events) return;            /* the lab's is on top of this one while it runs; its end calls hooks_update */
    if (now != hook_raise_event) s_bus_under.store(now, std::memory_order_release);
    if (want != (now == hook_raise_event))
        ppu_hook_set(kFnRaiseEvent, want ? hook_raise_event : s_bus_under.load(std::memory_order_relaxed));
}

void script_probe(uint32_t c)                      /* PS3_SCRIPT_PROBE: the pad word and the ground word when they change */
{
    static uint32_t w0 = ~0u, g0 = ~0u;
    const uint32_t w = sc_pad_word(), g = vm_read32(c + kColeGround) != 0;
    if (w != w0) { fprintf(stderr, "[script-probe] pad %08X (t=%.2f)\n", w, now_s()); w0 = w; }
    if (g != g0) {
        const float z = rdf(c + kColePosCopy + 8), vz = rdf(c + kColeVelCopy + 8);
        fprintf(stderr, "[script-probe] ground %u z %.0f vz %.0f (t=%.2f)\n", g, (double)z, (double)vz, now_s());
        g0 = g;
    }
}
void script_tick(struct ppu_context* ctx, uint32_t c)
{
    if (!s_bus_ready.load(std::memory_order_relaxed)) { s_bus_ready.store(true, std::memory_order_release); hooks_update(); }
    if (s_sc_probe) script_probe(c);
    if (!inf2_script_wanted()) return;
    if (s_bench) { inf2_script_hold(); return; }    /* the benchmark's tour: no script's work in its numbers, no script moves its Cole */
    s_sc_ctx = ctx;
    inf2_script_tick();
    s_sc_ctx = nullptr;
}

/* Which hooks are needed now: each is set only while a cheat (or a test knob) uses it. One caller at a time (the menu's
 * thread and the game's): the last one in reads the newest wishes, so none is lost. */
void hooks_update()
{
    static std::mutex mu;
    std::lock_guard<std::mutex> one(mu);
    const bool tick = g_god || g_energy || g_ionic || g_xp_pending.load() != 0 || g_refill || s_probe || s_timeline ||
                      !s_env_done || g_karma_add.load() != 0 || g_recompute || s_snap_left > 0 ||
                      g_tp_pending.load() != 0 || s_settle_on.load() || g_krank_pending.load() != 0 ||
                      g_pw.load() != 0 || s_pw_slots.load() != 0;
    /* Always set since 2026-11-25: its ps3_hud_world_ticked tells the engine the game world runs (the HUD
     * scale applies then only, not to the pause menu's screens); `tick` = the cheats' own work in it */
    (void)tick;
    ppu_hook_set(kFnColeUpdate, hook_cole_update);
    /* #102: always (cheap: SetPowerState runs at story steps and loads); it only acts on the cheat's marked words */
    ppu_hook_set(kFnSetPowerState, hook_set_power);
    /* #85 All karmic boosts: set while on (or the probe, which counts the game's own answers) */
    ppu_hook_set(kFnKarmicBoost, (g_kboost || s_probe) ? hook_karmic_boost : nullptr);
    /* Unlock all powers: Karma powers of both sides (read-only hooks, set only while on) */
    ppu_hook_set(kFnPowerWord, (g_pw_both || g_pw) ? hook_power_word : nullptr);
    ppu_hook_set(kFnPowerKarmaOk, (g_pw_both || g_pw) ? hook_power_karma_ok : nullptr);
    /* L_'s patches: set only while switched on */
    ppu_hook_set(kFnArcDraw, (pc_fp_on() || g_black || g_mods_dark || s_arc_probe || s_arc_skip || s_arc_poke_file || arccol_any()) ? hook_arc_draw : nullptr);
    if (const ppu_hook_fn h = ppu_hook_get(kFnFxKick)) if (h != hook_fx_kick) s_fx_kick_native = h;   /* (natives/main's: may come after the first update) */
    g_pc_fx_def_hook = arccol_fx_gpu;
    ppu_hook_set(kFnFxKick, arccol_any() ? hook_fx_kick : s_fx_kick_native);   /* [arccol] Cole's power particles (else natives/main's, if any) */
    ppu_hook_set(kFnThrustSpeed, g_tfast ? hook_thrust_speed : nullptr);
    ppu_hook_set(kFnThrustFloor, g_tfly ? hook_thrust_floor : nullptr);
    const uint32_t sm = g_inf2_script_mask;          /* [script] the events some mod's script listens to (0 = none on) */
    bus_hook_update(s_sc_probe || (sm & kBusEvents) || pc_guns_on() || pc_fp_on() || pc_hits_wanted());
    world_hook_update();
    ppu_hook_set(kFnSetHealth, (g_god || s_bench || (sm & (INF2_EVM(INF2_EV_DAMAGED) | INF2_EVM(INF2_EV_HEALED) | INF2_EVM(INF2_EV_DIED)))) ? hook_set_health : nullptr);
    ppu_hook_set(kFnTakeDamage, (g_onehit || s_probe || s_guns_probe || (sm & INF2_EVM(INF2_EV_HIT))) ? hook_take_damage : nullptr);
    ppu_hook_set(kFnAddKarma, (g_kside || g_kmult > 1 || g_kxp > 0 || s_bench) ? hook_add_karma : nullptr);
    ppu_hook_set(kFnBatteryBonus, g_maxbat ? hook_battery_bonus : nullptr);
    ppu_hook_set(kFnUpdateGravity, (g_glide > 0 || s_probe) ? hook_update_gravity : nullptr);
    ppu_hook_set(kFnRingMax, s_fix_ring ? hook_ring_max : nullptr);   /* the fix, always */
    ppu_hook_set(kFnRingPush, (s_fix_ring && s_ring_host) ? hook_ring_push : nullptr);   /* (native/frame) the host ring */
    ppu_hook_set(kFnStickFilter, s_stick_hold ? hook_stick_filter : nullptr);   /* [cole] the sticks' spring-back guard, by time */
    ppu_hook_set(kFnVortexBump, s_vortex_bump ? hook_vortex_bump : nullptr);   /* [cole] the same bump at any frame rate */
    /* [mouse] the mouse camera's direct mode: always (they write nothing while the mouse is still) */
    ppu_hook_set(kFnFreeCam, s_mouse_hook ? hook_free_cam : nullptr);
    if (ilp_on()) ppu_hook_set(0x0032E030u, hook_ilp_tick);   /* (input064) PS3_INPUT_PROBE: the world tick's bounds */
    ppu_hook_set(kFnAimCam, (s_mouse_hook || s_fov_hook) ? hook_aim_cam : nullptr);   /* [fov] also its field of view */
    ppu_hook_set(kFnCamRate, s_mouse_hook ? hook_cam_rate : nullptr);
    ppu_hook_set(kFnCamStick, s_mouse_hook ? hook_cam_stick : nullptr);
    /* [fov] the camera modes: always (each frame marks gameplay / other for the renderer; with PS3_FOV != 100 the
     * gameplay ones see the game's fov), the requests only while PS3_FOV != 100 (fov_hooks_update) */
    for (int m = 0; m < kNModes; m++) {
        if (m == 0 && s_mouse_hook) ppu_hook_set(s_modes[m].frame, hook_free_frame);   /* [mouse] and its [fov] */
        else if (m != kModeAim) ppu_hook_set(s_modes[m].frame, s_fov_hook ? kModeFrameHook[m] : nullptr);
        if (s_modes[m].start) ppu_hook_set(s_modes[m].start, s_fov_hook ? kModeStartHook[m] : nullptr);
    }
    fov_hooks_update();
}

/* ---- the menu's cheats --------------------------------------------------------------- */
int apply_god(ps3_cheat* c)    { g_god = c->value != 0.0; if (g_god) g_refill = 1; hooks_update(); return 1; }
int apply_energy(ps3_cheat* c) { g_energy = c->value != 0.0; hooks_update(); return 1; }
int apply_ionic(ps3_cheat* c)  { g_ionic = c->value != 0.0; hooks_update(); return 1; }
int apply_onehit(ps3_cheat* c) { g_onehit = c->value != 0.0; hooks_update(); return 1; }
int apply_jump(ps3_cheat* c)   { ppu_patch_set(SLOT_JUMP, (int)c->value); return ppu_patch_lifted(SLOT_JUMP); }
int apply_speed(ps3_cheat* c)  { ppu_patch_set(SLOT_NPC_SPEED, (int)c->value); return ppu_patch_lifted(SLOT_NPC_SPEED); }
int apply_noattack(ps3_cheat* c) { ppu_patch_set(SLOT_NO_ATTACK, c->value != 0.0 ? 1 : 0); return ppu_patch_lifted(SLOT_NO_ATTACK); }
int apply_xp(ps3_cheat* c)
{
    if (!gptr(s_xp)) return 0;
    g_xp_pending += (long long)c->value;
    hooks_update();
    return 1;
}

int apply_kside(ps3_cheat* c) { g_kside = (int)c->value == 1 ? 1 : (int)c->value == 2 ? -1 : 0; hooks_update(); return 1; }
int apply_kmult(ps3_cheat* c) { g_kmult = (int)c->value < 1 ? 1 : (int)c->value; hooks_update(); return 1; }
int apply_kxp(ps3_cheat* c)   { g_kxp = (int)c->value < 0 ? 0 : (int)c->value; hooks_update(); return 1; }
int apply_kblue(ps3_cheat* c) { g_karma_add += (long long)c->value; hooks_update(); return 1; }
int apply_kred(ps3_cheat* c)  { g_karma_add -= (long long)c->value; hooks_update(); return 1; }
int apply_kboost(ps3_cheat* c)
{
    g_kboost = c->value != 0.0;
    hooks_update();
    return ppu_hook_exists(kFnKarmicBoost) ? 1 : 0;
}
int apply_glide(ps3_cheat* c)
{
    const int k = (int)c->value;
    g_glide = k > 0 && k < (int)(sizeof kGlideScale / sizeof kGlideScale[0]) ? k : 0;
    hooks_update();
    return ppu_hook_exists(kFnUpdateGravity) ? 1 : 0;
}
int apply_maxbat(ps3_cheat* c)
{
    g_maxbat = c->value != 0.0;
    g_recompute = 1;              /* the game recomputes max energy on Cole's next update */
    hooks_update();
    return 1;
}
/* Karma rank (menu thread): the list runs Hero (top) .. Infamous, i.e. entry i = the game's rank 6 - i.
 * Nothing changes now: Cole's next update after the menu has closed sets it (krank_tick). */
int apply_krank(ps3_cheat* c)
{
    const int rank = kRanks - 1 - (int)c->value;
    const uint32_t cole = player();
    if (!cole || rank < 0 || rank >= kRanks) { g_krank_pending.store(0); hooks_update(); return 0; }
    if (rank == rank_of(rdf(kKarma))) { g_krank_pending.store(0); hooks_update(); return 1; }   /* already there */
    s_krank_cole.store(cole, std::memory_order_relaxed);
    g_krank_want.store(rank, std::memory_order_relaxed);
    g_krank_pending.store(1, std::memory_order_release);
    hooks_update();
    return 1;
}
int apply_tfly(ps3_cheat* c)
{
    const int k = (int)c->value;
    g_tfly = k > 0 && k < (int)(sizeof kFly / sizeof kFly[0]) ? k : 0;
    hooks_update();
    return ppu_hook_exists(kFnThrustFloor) ? 1 : 0;
}
int apply_tfast(ps3_cheat* c)
{
    const int k = (int)c->value;
    g_tfast = k > 0 && k < (int)(sizeof kFastSpeed / sizeof kFastSpeed[0]) ? k : 0;
    hooks_update();
    return ppu_hook_exists(kFnThrustSpeed) ? 1 : 0;
}
/* Unlock all powers (menu thread): Cole's next update does the work (power_tick). Off takes nothing away. */
int apply_pw(ps3_cheat* c)
{
    g_pw = c->value != 0.0;
    s_pw_kick.store(1);
    s_pw_slots.store(1);            /* the karma bypass comes and goes with it: the game's slot check once */
    hooks_update();
    return ppu_hook_exists(kFnColeUpdate) ? 1 : 0;
}
int apply_pwboth(ps3_cheat* c)
{
    g_pw_both = c->value != 0.0;
    s_pw_slots.store(1);            /* the game's slot check once: an empty slot may take a power usable now */
    hooks_update();
    return ppu_hook_exists(kFnPowerWord) && ppu_hook_exists(kFnPowerKarmaOk) ? 1 : 0;
}

const char* const kKarmaSide[] = { "Off", "Hero (blue) only", "Infamous (red) only" };
const char* const kJump[] = { "Normal", "2x higher", "3x higher", "5x higher", "10x higher" };
const char* const kSpeed[] = { "Normal", "Frozen", "Quarter speed", "Half speed", "Double speed" };
const char* const kGlide[] = { "Normal", "Longer", "2x as long", "3x as long" };   /* gravity /2, /4, /8: measured 3.1 s -> 6.4 s / 9.2 s */

ps3_cheat s_god = { "god", "Invincibility",
    "Cole's health never drops. Switch it off if you get stuck in deep water.", "Cole", PS3_CHEAT_TOGGLE, apply_god };
ps3_cheat s_energy = { "energy", "Infinite energy",
    "Electricity refills every frame.", "Cole", PS3_CHEAT_TOGGLE, apply_energy };
char s_ionic_help[600];
ps3_cheat s_ionic = { "ionic", "Infinite ionic charges", s_ionic_help, "Cole", PS3_CHEAT_TOGGLE, apply_ionic };
ps3_cheat s_jump = { "jump", "Super jump", "How high Cole jumps.", "Cole", PS3_CHEAT_CHOICE, apply_jump,
    0, 0, 0, NULL, kJump, 5 };
ps3_cheat s_glide = { "glide", "Longer glide",
    "Cole sinks more slowly while gliding (hold R1 in the air).", "Cole",
    PS3_CHEAT_CHOICE, apply_glide, 0, 0, 0, NULL, kGlide, 4 };
ps3_cheat s_onehit = { "onehit", "One-hit kills",
    "Anyone Cole hurts dies from that hit.", "Enemies", PS3_CHEAT_TOGGLE, apply_onehit };
ps3_cheat s_speed = { "speed", "Enemy speed", "How fast enemies and other people move.", "Enemies",
    PS3_CHEAT_CHOICE, apply_speed, 0, 0, 0, NULL, kSpeed, 5 };
ps3_cheat s_noattack = { "noattack", "Enemies hold fire",
    "Most enemies never attack (turrets and some mission ones still do).", "Enemies", PS3_CHEAT_TOGGLE, apply_noattack };
ps3_cheat s_xpc = { "xp", "Add XP", "Experience to spend on powers (pause menu, Powers).", "Progress",
    PS3_CHEAT_ACTION, apply_xp, 5000, 500, 50000, "%d XP", NULL, 0, "Add XP", PS3_CHEAT_SAVES };
ps3_cheat s_maxbat = { "maxbat", "Max battery",
    "Cole's battery at its full size (not saved by the game).", "Cole", PS3_CHEAT_TOGGLE, apply_maxbat };
ps3_cheat s_kside = { "karmaside", "Karma lock",
    "Karma moves only towards the chosen side.",
    "Karma", PS3_CHEAT_CHOICE, apply_kside, 0, 0, 0, NULL, kKarmaSide, 3, NULL, PS3_CHEAT_SAVES };
ps3_cheat s_kmult = { "karmamult", "Karma multiplier",
    "Karma gains count this many times.",
    "Karma", PS3_CHEAT_INT, apply_kmult, 1, 1, 10, "%dx", NULL, 0, NULL, PS3_CHEAT_SAVES };
ps3_cheat s_kxp = { "karmaxp", "XP for karma",
    "Each karma point gained also gives this much XP.",
    "Karma", PS3_CHEAT_INT, apply_kxp, 0, 0, 20, "%d XP per point", NULL, 0, NULL, PS3_CHEAT_SAVES };
ps3_cheat s_kblue = { "karmablue", "hero karma", "Adds this much hero karma.", "Karma", PS3_CHEAT_ACTION, apply_kblue,
    500, 50, 2500, "%d", NULL, 0, "Add hero karma (blue)", PS3_CHEAT_SAVES };
ps3_cheat s_kred = { "karmared", "infamous karma", "Adds this much infamous karma.", "Karma", PS3_CHEAT_ACTION, apply_kred,
    500, 50, 2500, "%d", NULL, 0, "Add infamous karma (red)", PS3_CHEAT_SAVES };
/* All karmic boosts (#85, bungholio's RPCS3 patch re-made as a hook) */
char s_kboost_help[400];
ps3_cheat s_kboost = { "kboost", "All karmic boosts", s_kboost_help, "Karma", PS3_CHEAT_TOGGLE, apply_kboost };

/* Karma rank: the game's 7 ranks, top hero to top infamous (entry i = game rank 6 - i), with their ranges. */
const char* const kRankChoices[kRanks] = {
    "Hero (karma 2500 to 3200)", "Champion (1000 to 2500)", "Guardian (1 to 1000)", "Neutral (-1 to 1)",
    "Thug (-1 to -1000)", "Outlaw (-1000 to -2500)", "Infamous (-2500 to -3200)" };
char s_krank_help[600];
ps3_cheat s_krank = { "karmarank", "Karma rank", s_krank_help, "Karma", PS3_CHEAT_CHOICE, apply_krank,
    6 - kRankNeutral, 0, 0, NULL, kRankChoices, kRanks, NULL, PS3_CHEAT_SAVES | PS3_CHEAT_NO_REMEMBER };

/* L_'s patches */
const char* const kFlyChoices[] = { "Off", "On (climb 600, dive 1200: L_'s)", "Faster (climb 1200, dive 2400)" };
const char* const kFastChoices[] = { "Off (the game's own)", "2000 (L_'s)", "3000" };
char s_fly_help[900], s_fast_help[700];
ps3_cheat s_tfly = { "thrustfly", "Static Thrusters flight", s_fly_help, "Lightning and Static Thrusters (patches by L_)",
    PS3_CHEAT_CHOICE, apply_tfly, 0, 0, 0, NULL, kFlyChoices, 3 };
/* [arccol] Lightning colours: the arc and its outline, everywhere Cole's electricity shows */
int apply_arccol(ps3_cheat* c);
char s_arccol_help[600];
ps3_cheat s_arc_colour = { "arc_colour", "Lightning colour", s_arccol_help, "Lightning colours",
    PS3_CHEAT_CHOICE, apply_arccol, 0, 0, 0, NULL, kArcColChoices, kArcColN, NULL, PS3_CHEAT_NO_CASUAL };
ps3_cheat s_arc_outline = { "arc_outline", "Lightning outline", NULL, "Lightning colours",
    PS3_CHEAT_CHOICE, apply_arccol, 0, 0, 0, NULL, kArcOutChoices, kArcColN, NULL, PS3_CHEAT_NO_CASUAL };
ps3_cheat s_kring = { "karma_ring", "Karma ring: only my rank", "The karma ring at the HUD's left shows only your "
    "current rank, in a lighter colour; the other segments go dark.", "Karma", PS3_CHEAT_TOGGLE, apply_kring,
    0, 0, 0, NULL, NULL, 0, NULL, PS3_CHEAT_NO_CASUAL };   /* only how the HUD looks: trophies stay as they are */
int apply_archue(ps3_cheat* c);
ps3_cheat s_arc_hue = { "arc_hue", "Custom lightning hue", "The arc's colour when Lightning colour is Custom: "
    "0 red, 60 yellow, 120 green, 180 cyan, 240 blue, 300 magenta.", "Lightning colours",
    PS3_CHEAT_INT, apply_archue, 200, 0, 359, "%d", NULL, 0, NULL, PS3_CHEAT_NO_CASUAL };
ps3_cheat s_arc_ohue = { "outline_hue", "Custom outline hue", "The outline's colour when Lightning outline is Custom.",
    "Lightning colours", PS3_CHEAT_INT, apply_archue, 200, 0, 359, "%d", NULL, 0, NULL, PS3_CHEAT_NO_CASUAL };
int apply_archue(ps3_cheat* c)
{
    const int v = (int)c->value;
    g_arccol_hue[c == &s_arc_ohue ? 1 : 0].store(v < 0 ? 0 : v > 359 ? 359 : v);
    s_arccol_gen.fetch_add(1);   /* every texture again, with the new hue */
    return 1;
}
int apply_arccol(ps3_cheat* c)
{
    const int v = (int)c->value, k = v >= 0 && v < kArcColN ? v : 0;
    g_arccol[c == &s_arc_outline ? 1 : 0].store(k);
    g_black = g_arccol[0].load() == kArcColBlack;   /* Black: the arcs with the evil-lightning shader too */
    s_arccol_gen.fetch_add(1);
    if (!arccol_any()) arccol_restore();
    else { static bool started; if (!started) { started = true; std::thread(arccol_thread).detach(); } }
    hooks_update();
    return ppu_hook_exists(kFnArcDraw) ? 1 : 0;
}
ps3_cheat s_tfast = { "thrustfast", "Static Thrusters speed", s_fast_help, "Lightning and Static Thrusters (patches by L_)",
    PS3_CHEAT_CHOICE, apply_tfast, 0, 0, 0, NULL, kFastChoices, 3 };

/* Unlock all powers: never remembered (it changes the save that is loaded: switched on by hand, in that save) */
char s_pw_help[1200], s_pwboth_help[700];
ps3_cheat s_pw = { "allpowers", "Unlock all powers", s_pw_help, "Powers", PS3_CHEAT_TOGGLE, apply_pw,
    0, 0, 0, NULL, NULL, 0, NULL, PS3_CHEAT_SAVES | PS3_CHEAT_NO_REMEMBER };
ps3_cheat s_pwboth = { "bothkarma", "Karma powers of both sides", s_pwboth_help, "Powers", PS3_CHEAT_TOGGLE,
    apply_pwboth };

const char* thr_tier_text()
{
    switch (s_thr_tier.load(std::memory_order_relaxed)) {
    case 0: return "Seen on the last glide: this save has no Static Thrusters upgrade.";
    case 1: return "Seen on the last glide: this save has the first Static Thrusters upgrade (power 0x4A).";
    case 2: return "Seen on the last glide: this save has the first two Static Thrusters upgrades (powers 0x4A, 0x4B).";
    case 3: return "Seen on the last glide: this save has every Static Thrusters upgrade (powers 0x4A-0x4C).";
    default: return "Upgrades not seen yet: switch this on and glide once, then this line says what the save has.";
    }
}

/* The page's status lines (menu thread, before each draw; guest reads only). */
void l_texts()
{
    if (!vm_base) return;                       /* the window can open before guest memory exists: keep the texts */
    snprintf(s_arccol_help, sizeof s_arccol_help,
             "The colour of Cole's electricity: the arc (its bright white part) and the outline (the glow around it, "
             "the electricity on his arms), on the bolts, his hands and arms, good or evil karma.%s",
             s_arclist_ok.load() ? "" : "\nThe arms follow once an arc has been drawn (aim or fire once).");
    snprintf(s_fly_help, sizeof s_fly_help,
             "Gliding: hold Cross to climb, Circle to dive (needs Improved Static Thrusters; L_'s patch).\n%s", thr_tier_text());
    snprintf(s_fast_help, sizeof s_fast_help,
             "Glide speed instead of the game's 1350 (needs a thrusters upgrade; L_'s patch).\n%s", thr_tier_text());
    /* karma rank: the current one (unless a pick waits), the pick, the values */
    const float k = rdf(kKarma);
    const int now = rank_of(k);
    const bool pend = g_krank_pending.load(std::memory_order_acquire) != 0;
    if (!pend) s_krank.value = kRanks - 1 - now;
    const int want = pend ? g_krank_want.load() : now;
    char pick[200] = "";
    if (pend) snprintf(pick, sizeof pick, "changes to %s (karma %.0f) when you close the menu", kRankName[want],
                       (double)kRankKarma[want]);
    snprintf(s_krank_help, sizeof s_krank_help, "Sets karma to the middle of the rank when you close the menu.\nNow: %s (karma %.0f)%s%s.",
             kRankName[now], (double)k, pick[0] ? "; " : "", pick);
}

/* Unlock all powers: the page's texts (menu thread; guest reads only). */
void pw_texts()
{
    char now[200] = "";
    if (vm_base && player()) {
        int owned = 0;
        for (int p = 0; p < kNPowers; p++) {
            const uint32_t w = vm_read32(kPowerWords + 4u * (uint32_t)p);
            owned += (w & 7u) == 7u && !(w & 0x10u);
        }
        snprintf(now, sizeof now, "\nNow: %d of the game's %d power numbers owned.", owned, kNPowers);
    }
    snprintf(s_pw_help, sizeof s_pw_help, "Every power is Cole's at once, hero and evil. Permanent once the game saves: "
             "they stay after the story moves on and after a reload, also with this switched off. The Pincer Bolt "
             "comes from its own mission (Evolution: get the 6 Takedowns, then buy it in the Powers menu), so that "
             "mission can go on; after it, it is kept like the rest.%s", now);
    snprintf(s_pwboth_help, sizeof s_pwboth_help,
             "Hero and evil karma powers work together. Nothing is saved.%s",
             ppu_hook_exists(kFnPowerWord) ? "" : "\nThis build lacks its two hook slots (a new lift is needed).");
}

/* Infinite ionic charges: the page's text (menu thread; guest reads only). */
void ionic_text()
{
    char now[120] = "";
    if (const uint32_t c = vm_base ? player() : 0)
        snprintf(now, sizeof now, "\nNow: %d of %d.", (int32_t)vm_read32(kIonicCount), (int32_t)vm_read32(c + kColeIonicMax));
    snprintf(s_ionic_help, sizeof s_ionic_help,
             "Always 3 ionic charges (the Ionic powers need Unlock all powers).%s", now);
}

void refresh()
{
    const char* lift = "needs the cheats lift";
    s_god.unavailable    = ppu_hook_exists(kFnSetHealth) && ppu_hook_exists(kFnColeUpdate) ? NULL : lift;
    s_energy.unavailable = ppu_hook_exists(kFnColeUpdate) ? NULL : lift;
    s_ionic.unavailable  = ppu_hook_exists(kFnColeUpdate) ? NULL : lift;
    ionic_text();
    s_onehit.unavailable = ppu_hook_exists(kFnTakeDamage) ? NULL : lift;
    s_jump.unavailable   = ppu_patch_lifted(SLOT_JUMP) ? NULL : lift;
    s_glide.unavailable  = ppu_hook_exists(kFnUpdateGravity) ? NULL : lift;
    s_speed.unavailable  = ppu_patch_lifted(SLOT_NPC_SPEED) ? NULL : lift;
    s_noattack.unavailable = ppu_patch_lifted(SLOT_NO_ATTACK) ? NULL : lift;
    s_xpc.unavailable    = !ppu_hook_exists(kFnColeUpdate) ? lift : gptr(s_xp) ? NULL : "XP not located";
    s_maxbat.unavailable = ppu_hook_exists(kFnBatteryBonus) && ppu_hook_exists(kFnColeUpdate) ? NULL : lift;
    const char* k = ppu_hook_exists(kFnAddKarma) ? NULL : lift;
    s_kside.unavailable = s_kmult.unavailable = s_kxp.unavailable = k;
    s_kblue.unavailable = s_kred.unavailable = ppu_hook_exists(kFnColeUpdate) ? NULL : lift;
    s_kboost.unavailable = ppu_hook_exists(kFnKarmicBoost) ? NULL : lift;
    snprintf(s_kboost_help, sizeof s_kboost_help,
             "All six karmic boosts at once, the hero and the infamous ones, whatever Cole's karma rank. Nothing is "
             "saved. (An RPCS3 patch by bungholio.)");
    s_spotgo.unavailable = ppu_hook_exists(kFnColeUpdate) ? NULL : lift;   /* Save this spot only reads memory */
    s_krank.unavailable = !ppu_hook_exists(kFnColeUpdate) ? lift : (vm_base && player()) ? NULL : "only while playing";
    for (ps3_cheat* c : { &s_arc_colour, &s_arc_outline, &s_arc_hue, &s_arc_ohue })
        c->unavailable = ppu_hook_exists(kFnArcDraw) ? NULL : lift;
    s_tfly.unavailable  = ppu_hook_exists(kFnThrustFloor) ? NULL : lift;
    s_tfast.unavailable = ppu_hook_exists(kFnThrustSpeed) ? NULL : lift;
    /* Unlock all powers: in play only (so it is never switched on at the title for whatever save loads next) */
    const bool playing = vm_base && player();
    s_pw.unavailable = !ppu_hook_exists(kFnColeUpdate) ? lift : (playing || g_pw.load()) ? NULL : "only while playing";
    s_pwboth.unavailable = ppu_hook_exists(kFnPowerWord) && ppu_hook_exists(kFnPowerKarmaOk) ? NULL :
                           "needs a new cheats lift (two hook slots)";
    l_texts();
    pw_texts();
    spots_refresh();
}

/* ---- test knobs -------------------------------------------------------------------- */
struct TimedSet { double t; char id[24]; double v; bool done; };
TimedSet s_at[32];
int s_n_at;
double s_t0 = -1.0, s_poll_t;
const char* s_at_wait;

void selftest(struct ppu_context* ctx, uint32_t c)
{
    static ppu_context saved;
    memcpy(&saved, ctx, sizeof saved);
    const float hp0 = rdf(c + kHp), mx = rdf(c + kHpMax);
    const int god_was = g_god;
    auto hit = [&](float d) {
        ctx->gpr[3] = c; ctx->gpr[4] = 0; ctx->gpr[5] = 0; ctx->fpr[1] = d;
        ppu_hook_call(ctx, func_00363E54);          /* the game's ApplyHealthDelta (and its tail jumps) */
        memcpy(ctx, &saved, sizeof saved);
    };
    ps3_cheat_set(&s_god, 1);
    hit(-0.25f * mx);
    const float hp1 = rdf(c + kHp);
    ps3_cheat_set(&s_god, 0);
    hit(-0.25f * mx);
    const float hp2 = rdf(c + kHp);
    wrf(c + kHp, hp0);
    ps3_cheat_set(&s_god, god_was);
    g_refill = 0;
    fprintf(stderr, "[cheats] selftest: health %g of %g; a hit of %g with Invincibility: %g (%s); without: %g (%s)\n",
            hp0, mx, 0.25f * mx, hp1, hp1 == hp0 ? "PASS" : "FAIL", hp2,
            hp2 < hp0 ? "PASS" : "FAIL");
}

void timeline_poll(struct ppu_context* ctx, uint32_t c)
{
    const double t = now_s();
    if (s_t0 < 0.0) {
        if (t - s_poll_t < 0.2) return;
        s_poll_t = t;
#ifdef _WIN32
        if (s_at_wait && GetFileAttributesA(s_at_wait) == INVALID_FILE_ATTRIBUTES) return;
#endif
        s_t0 = t;
        fprintf(stderr, "[cheats] timeline starts (t=%.4f)\n", t);
    }
    bool left = false;
    for (int i = 0; i < s_n_at; i++) {
        TimedSet& e = s_at[i];
        if (e.done) continue;
        if (t - s_t0 < e.t) { left = true; continue; }
        e.done = true;
        fprintf(stderr, "[cheats] t=%.1f: %s=%g\n", t - s_t0, e.id, e.v);
        if (!strcmp(e.id, "selftest")) selftest(ctx, c);
        else if (!strcmp(e.id, "snap")) {           /* PS3_CHEATS_SNAP=<file>: Cole's object, every 2nd frame */
            s_snap_left = (int)e.v;
            hooks_update();
        }
        else if (!strcmp(e.id, "karmatest")) {      /* a karma change through the hooked AddKarma (lock/multiplier) */
            const float before = rdf(kKarma);
            const long long xp0 = gptr(s_xp) ? vm_read32(s_xp) : 0;
            call_game(ctx, func_0012FC6C, [&](struct ppu_context* x) {
                x->gpr[3] = kG; x->gpr[5] = (uint64_t)(int64_t)-1; x->fpr[1] = e.v; });
            fprintf(stderr, "[cheats] karmatest %+g: karma %g -> %g, xp %lld -> %u\n", e.v, before, rdf(kKarma),
                    xp0, gptr(s_xp) ? vm_read32(s_xp) : 0);
        }
        else if (!strcmp(e.id, "mousetee")) {       /* [mouse] tests: the tee (1) / the old claim (0) */
#ifdef PS3_MOUSE_CAMERA_HAVE_TEE
            s_mouse_tee = e.v != 0.0;
#endif
            cellPad_host_mouse_direct_provider(s_mouse_tee ? 2 : 1);
            fprintf(stderr, "[mouse] tee %s\n", s_mouse_tee ? "on" : "off (the claim)");
        }
        else if (!strcmp(e.id, "mouselimit")) {     /* [mouse] tests: the game's view speed limit (1) / lifted (0) */
            s_mouse_fast = e.v == 0.0;
            fprintf(stderr, "[mouse] view speed limit: %s\n", s_mouse_fast ? "lifted while the mouse turns the camera" : "the game's");
        }
        else if (!strcmp(e.id, "mousemode")) {      /* [mouse] tests: direct (1) / stick (0) mode */
            cellPad_host_set_mouse_mode(e.v != 0.0);
            fprintf(stderr, "[mouse] mode %s (turns so far %lld in %lld camera frames)\n", e.v != 0.0 ? "direct" : "stick",
                    s_mt_turns.load(), s_mt_frames.load());
        }
        else if (!strcmp(e.id, "skin")) {           /* the player skins object: list {name, id, .., ..} at [[+0x14] + 0x98], count +0x9C */
            const uint32_t o = vm_read32(0x00A9574Cu), d = gptr(o) ? vm_read32(o + 0x14) : 0, n = gptr(d) ? vm_read32(d + 0x9C) : 0;
            const uint32_t l = n && n <= 64 ? vm_read32(d + 0x98) : 0, k = (uint32_t)e.v;
            if (!gptr(l) || k >= n) fprintf(stderr, "[cheats] skin: no outfit %u (of %u)\n", k, n);
            else {
                fprintf(stderr, "[cheats] skin: %u -> %u, %.40s\n", vm_read32(o + 0xA8), k, (const char*)vm_base + vm_read32(l + 16 * k) + 2);
                call_game(ctx, func_00162B0C, [&](struct ppu_context* x) { x->gpr[3] = o; x->gpr[4] = vm_read32(l + 16 * k + 4); });
            }
        }
        else if (!strcmp(e.id, "die"))
            call_game(ctx, func_00363E54, [&](struct ppu_context* x) { x->gpr[3] = c; x->gpr[4] = 0; x->gpr[5] = 0; x->fpr[1] = -10.0 * rdf(c + kHpMax); });
        else if (!strcmp(e.id, "powerdump")) power_dump(ctx, c);   /* the powers, one line each */
        else if (!strcmp(e.id, "pwstrip")) power_strip_test(ctx);  /* #102: the story's take-back, simulated */
        else if (!strcmp(e.id, "kbcall")) {         /* #85: the game's own karmic boost check, boosts 0..5, now */
            char b[64];
            size_t n = 0;
            for (int k = 0; k < kBoosts; k++) {
                const ppu_context saved = *ctx;      /* as hero_powers */
                ctx->gpr[3] = kG;
                ctx->gpr[4] = (uint64_t)k;
                ppu_hook_call(ctx, func_0012D5A8);
                const uint32_t r = (uint32_t)ctx->gpr[3];
                *ctx = saved;
                n += (size_t)snprintf(b + n, sizeof b - n, " %d", (int)(r & 0xFF));
            }
            fprintf(stderr, "[cheats] kbcall: karma %.1f (%s), All karmic boosts %s; boosts 0..5 active:%s\n",
                    (double)rdf(kKarma), kRankName[rank_of(rdf(kKarma))], g_kboost.load() ? "on" : "off", b);
        }
        else if (!strcmp(e.id, "kbdump")) {         /* #85: the karmic boost checks since the last dump */
            const uint32_t st = vm_read32(kGameState);
            char b[200];
            size_t n = 0;
            for (int k = 0; k < kBoosts; k++)
                n += (size_t)snprintf(b + n, sizeof b - n, " %d:%lld/%lld", k, s_kb_calls[k].exchange(0),
                                      s_kb_forced[k].exchange(0));
            fprintf(stderr, "[cheats] kbdump: karma %.1f (%s), game state %d, All karmic boosts %s; boost:asked/forced%s\n",
                    (double)rdf(kKarma), kRankName[rank_of(rdf(kKarma))], gptr(st) ? (int)vm_read32(st + 0x58) : -1,
                    g_kboost.load() ? "on" : "off", b);
        }
        else if (!strcmp(e.id, "hurt")) {           /* [wide] tests: a hit of v x max health through the game's own
                                                     * ApplyHealthDelta (not put back): the hurt screen tint shows */
            const float mx = rdf(c + kHpMax), hp0 = rdf(c + kHp);
            call_game(ctx, func_00363E54, [&](struct ppu_context* x) {
                x->gpr[3] = c; x->gpr[4] = 0; x->gpr[5] = 0; x->fpr[1] = -(double)(float)(e.v * mx); });
            fprintf(stderr, "[cheats] hurt: health %g -> %g of %g\n", hp0, rdf(c + kHp), mx);
        }
        else if (!strcmp(e.id, "drain")) {          /* energy as if spent (tests the refill) */
            wrf(c + kEnergy, (float)e.v);
            fprintf(stderr, "[cheats] drain: energy set to %g\n", rdf(c + kEnergy));
        }
        else if (!strcmp(e.id, "dump")) {           /* PS3_CHEATS_DUMP=addr,addr: words around each */
            if (const char* p = getenv("PS3_CHEATS_DUMP")) {
                char buf[128]; snprintf(buf, sizeof buf, "%s", p);
                for (char* tok = strtok(buf, ","); tok; tok = strtok(nullptr, ",")) {
                    const uint32_t a = (uint32_t)strtoul(tok, nullptr, 16) & ~3u;
                    if (!gptr(a) || a < 0x30) continue;
                    char line[400]; size_t n = 0;
                    for (uint32_t o = 0; o < 0x40; o += 4)
                        n += (size_t)snprintf(line + n, sizeof line - n, " %08X", vm_read32(a - 0x18 + o));
                    fprintf(stderr, "[cheats] dump %08X-0x18:%s\n", a, line);
                }
            }
        }
        else if (!strcmp(e.id, "poke")) {           /* PS3_CHEATS_POKE: +delta to a u32 pair (XP search) */
            if (const char* p = getenv("PS3_CHEATS_POKE")) {
                const uint32_t a = (uint32_t)strtoul(p, nullptr, 16);
                const char* d = strchr(p, ':');
                if (gptr(a) && d)
                    for (uint32_t k = 0; k < 2; k++) vm_write32(a + 4 * k, vm_read32(a + 4 * k) + (uint32_t)atoi(d + 1));
                fprintf(stderr, "[cheats] poke: %08X now %u / %u\n", a, vm_read32(a), vm_read32(a + 4));
            }
        }
        else if (ps3_cheat* ch = ps3_cheat_find(e.id)) { refresh(); ps3_cheat_set(ch, e.v); }   /* refresh: "only while playing" */
    }
    if (!left) { s_timeline = false; hooks_update(); }
}

void scan_pair(uint32_t want)
{
#ifdef _WIN32
    const uint32_t be = __builtin_bswap32(want);
    int hits = 0, in_elf = 0;
    uint32_t elf_hit = 0;
    MEMORY_BASIC_INFORMATION mbi;
    uint8_t* lo = vm_base + 0x10000u;
    uint8_t* hi = vm_base + 0xC0000000ull;
    for (uint8_t* p = lo; p < hi && hits < 40; ) {
        if (!VirtualQuery(p, &mbi, sizeof mbi)) break;
        uint8_t* end = (uint8_t*)mbi.BaseAddress + mbi.RegionSize;
        const DWORD pr = mbi.Protect & 0xFF;
        if (mbi.State == MEM_COMMIT && !(mbi.Protect & PAGE_GUARD) &&
            (pr == PAGE_READWRITE || pr == PAGE_READONLY || pr == PAGE_EXECUTE_READWRITE || pr == PAGE_WRITECOPY)) {
            const uint32_t* w = (const uint32_t*)(p > (uint8_t*)mbi.BaseAddress ? p : (uint8_t*)mbi.BaseAddress);
            const uint32_t* we = (const uint32_t*)(end < hi ? end : hi) - 3;
            for (; w < we && hits < 40; w++)
                if (w[0] == be && w[1] == be) {
                    const uint32_t ea = (uint32_t)((const uint8_t*)w - vm_base);
                    fprintf(stderr, "[cheats] probe: (%u, %u) at %08X  (+8: %08X %08X)\n", want, want, ea,
                            __builtin_bswap32(w[2]), __builtin_bswap32(w[3]));
                    hits++;
                    if (ea >= 0x00930000u && ea < 0x00BA4408u) { in_elf++; elf_hit = ea; }   /* the EBOOT's data/bss */
                }
        }
        p = end;
    }
    fprintf(stderr, "[cheats] probe: %d pair(s) of %u, %d in the EBOOT's data\n", hits, want, in_elf);
    if (in_elf == 1 && !gptr(s_xp) && getenv("PS3_CHEATS_PROBE_XP_USE")) {
        s_xp = elf_hit;
        fprintf(stderr, "[cheats] probe: XP pair taken at %08X for this run\n", s_xp);
    }
#else
    (void)want;
#endif
}

void snap_write(uint32_t c)
{
    static FILE* f;
    static long long frame;
    frame++;
    if (frame % s_snap_every) return;
    if (!f) { const char* p = getenv("PS3_CHEATS_SNAP"); if (!p || !(f = fopen(p, "ab"))) { s_snap_left = 0; return; } }
    static uint8_t buf[0x2800];
    for (uint32_t o = 0; o < sizeof buf; o += 4) { const uint32_t w = vm_read32(c + o); memcpy(buf + o, &w, 4); }
    const double t = s_t0 >= 0 ? now_s() - s_t0 : -1.0;
    fwrite(&t, 8, 1, f); fwrite(&c, 4, 1, f); fwrite(buf, 1, sizeof buf, f);
    s_snap_n++;
    if (--s_snap_left == 0) { fflush(f); fprintf(stderr, "[cheats] snap: %lld snapshots written\n", s_snap_n); hooks_update(); }
}

void probe_tick(uint32_t c)
{
    static double last, last_e;
    static float e_was = -1.0f;
    const double t = now_s();
    const float e = rdf(c + kEnergy);
    if (e != e_was && t - last_e >= 0.25) {         /* energy changes, at most 4 lines a second */
        fprintf(stderr, "[cheats] probe: energy %g/%g (t=%.2f)\n", e, rdf(c + kEnergyMax), s_t0 >= 0 ? t - s_t0 : -1.0);
        e_was = e; last_e = t;
    }
    if (t - last < 1.0) return;
    last = t;
    if (s_probe_xp >= 0 && s_ticks.load() > 120) { scan_pair((uint32_t)s_probe_xp); s_probe_xp = -1; }
    fprintf(stderr, "[cheats] probe: Cole %08X health %g/%g energy %g/%g xp %u/%u karma %g ticks %lld blocked %d "
            "boosted %d kblocked %d kscaled %d glided %lld\n",
            c, rdf(c + kHp), rdf(c + kHpMax), rdf(c + kEnergy), rdf(c + kEnergyMax),
            gptr(s_xp) ? vm_read32(s_xp) : 0, gptr(s_xp) ? vm_read32(s_xp + 4) : 0, rdf(kKarma),
            s_ticks.load(), s_blocked.load(), s_boosted.load(), s_kblocked.load(), s_kscaled.load(),
            s_glided.load());
}

/* ---- [discord] what the player's Discord profile says (engine include/ps3emu/ps3_discord.h) ------------
 * The application (discord.com/developers, the maintainer's): its name is the profile's "Playing ..." line. The picture
 * is the PS3 box art (Cole with red and blue lightning), by URL from SteamGridDB (game 34397, grid 5a61ea5f,
 * 1024x1024): Discord fetches it through its media proxy, so the application needs no art assets and the
 * repository holds no game art. Empty ID = the engine never starts the presence.
 * discord_status runs on the presence thread every 2 s: Cole's karma rank (G+0x20 through the game's own
 * ranges, as the Karma rank page reads it), or "In the menus" while there is no Cole (title, loading). */
const ps3_discord_config kDiscord = {
    "1573026775871656046",                     /* the "inFAMOUS 2" application (the maintainer's, created 2026-11-19) */
    "https://cdn2.steamgriddb.com/grid/5a61ea5f1584923d1d34e375281a80f7.jpg", "inFAMOUS 2",
    "Get the port", "https://github.com/SamiEnazi/infamous2-port",
    "https://github.com/SamiEnazi/infamous2-port" };   /* the lines and the picture link to it */

int discord_status(ps3_discord_status* st)
{
    if (!player()) { snprintf(st->details, sizeof st->details, "In the menus"); return 1; }
    const int r = rank_of(rdf(kKarma));
    if (r == kRankNeutral) snprintf(st->details, sizeof st->details, "Neutral karma");
    else snprintf(st->details, sizeof st->details, "%s karma: %s", r > kRankNeutral ? "Good" : "Evil", kRankName[r]);
    return 1;
}

struct Init {
    Init()
    {
        ps3_cheat* all[] = { &s_god, &s_energy, &s_ionic, &s_maxbat, &s_jump, &s_glide, &s_onehit, &s_speed, &s_noattack, &s_xpc,
                             &s_pw, &s_pwboth,
                             &s_krank, &s_kside, &s_kmult, &s_kxp, &s_kblue, &s_kred, &s_kboost,
                             &s_tfly, &s_tfast, &s_arc_colour, &s_arc_outline, &s_arc_hue, &s_arc_ohue, &s_kring,
                             &s_spot, &s_spotgo, &s_spotsave };
        for (ps3_cheat* c : all) ps3_cheat_register(c);
        spots_path_init();                    /* saved spots: the file (or the seeds), read once here */
        {
            std::lock_guard<std::mutex> g(s_spots_lock);
            spots_load_locked();
            spots_texts_locked();
        }
        ps3_cheats_set_note("XP, karma and powers changed here are real: the game writes them into your save the next "
                            "time it saves. Copy your saves first (or play in a New Save Data slot) if you want to "
                            "keep a clean game.");
        ps3_cheats_set_refresh(refresh);
        ps3_discord_configure(&kDiscord);     /* [discord] the profile's "Playing inFAMOUS 2" */
        ps3_discord_set_status_fn(discord_status);
        if (const char* e = getenv("PS3_CHEATS_XP")) s_xp = (uint32_t)strtoul(e, nullptr, 16);
        s_onehit_any = getenv("PS3_CHEATS_ONEHIT_ANY") && atoi(getenv("PS3_CHEATS_ONEHIT_ANY")) != 0;
        s_probe = getenv("PS3_CHEATS_PROBE") && atoi(getenv("PS3_CHEATS_PROBE")) != 0;
        if (const char* e = getenv("PS3_CHEATS_PROBE_XP")) { s_probe_xp = atoll(e); s_probe = true; }
        if (const char* e = getenv("PS3_CHEATS_AT")) {
            char buf[1024];
            snprintf(buf, sizeof buf, "%s", e);
            for (char* tok = strtok(buf, ", "); tok && s_n_at < 32; tok = strtok(nullptr, ", ")) {
                char* colon = strchr(tok, ':');
                char* eq = colon ? strchr(colon, '=') : nullptr;
                if (!eq) continue;
                *eq = 0;
                TimedSet& a = s_at[s_n_at++];
                a.t = atof(tok);
                snprintf(a.id, sizeof a.id, "%s", colon + 1);
                a.v = atof(eq + 1);
            }
            s_at_wait = getenv("PS3_CHEATS_AT_WAIT");
            s_timeline = s_n_at > 0;
        }
        /* The first Cole update applies PS3_CHEATS (the hook slots exist by then); the
         * update hook stays only while something needs it. Plain play: no env, and after
         * that first update every slot is empty again. */
        if (const char* e = getenv("PS3_FIX_RING_LAP")) { s_fix_ring = e[0] != '0'; s_fix_ring_force = !strcmp(e, "force"); }
        if (const char* e = getenv("PS3_PAD_RING_HOST")) s_ring_host = e[0] != '0';   /* (native/frame) */
        if (const char* e = getenv("PS3_STICK_HOLD_TIME")) s_stick_hold = e[0] != '0';   /* [cole] */
        if (const char* e = getenv("PS3_VORTEX_BUMP")) s_vortex_bump = e[0] != '0';       /* [cole] */
        if (const char* e = getenv("PS3_MOUSE_CAM_HOOK")) s_mouse_hook = e[0] != '0';   /* [mouse] */
#ifdef PS3_MOUSE_CAMERA_HAVE_TEE
        if (const char* e = getenv("PS3_MOUSE_TEE")) s_mouse_tee = e[0] != '0';         /* [mouse] GitHub #27 */
#endif
        s_mouse_probe = getenv("PS3_MOUSE_PROBE") ? atoi(getenv("PS3_MOUSE_PROBE")) : 0;
        mouse_env();
        if (const char* e = getenv("PS3_FOV_HOOK")) s_fov_hook = e[0] != '0';             /* [fov] */
        s_fov_probe = getenv("PS3_FOV_PROBE") ? atoi(getenv("PS3_FOV_PROBE")) : 0;
        s_arc_probe = getenv("PS3_ARC_PROBE") ? atoi(getenv("PS3_ARC_PROBE")) : 0;   /* [arc-probe] */
        s_arc_skip = getenv("PS3_ARC_SKIP") ? (uint32_t)strtoul(getenv("PS3_ARC_SKIP"), nullptr, 16) : 0;
        s_arc_poke_file = getenv("PS3_ARC_POKE_FILE");
        ps3_setting_register("PS3_FOV", fov_apply);   /* the menu's Display page > Camera (PS3_FOV is read after main) */
        ps3_setting_register("PS3_MAP_SPEED", map_speed_apply);   /* [map] the menu's Controls page > Map speed */
        ps3_setting_register("PS3_MAP_KEY_SPEED", map_key_speed_apply);
        ps3_setting_register("PS3_MAP_MOUSE_SPEED", map_mouse_speed_apply);
        ps3_setting_register("PS3_MAP_ALT_MK", map_alt_apply);
        if (const char* e = getenv("PS3_LOD_FOV_FIX")) s_lod_fovfix = e[0] != '0';        /* [lod] */
        s_lod_log = getenv("PS3_LOD_LOG") && getenv("PS3_LOD_LOG")[0] == '1';
        if (const char* e = getenv("PS3_LOD_GOVERNOR")) lod_gov_apply(e);
        ps3_setting_register("PS3_LOD_GOVERNOR", lod_gov_apply);
        if (const char* e = getenv("PS3_LOD_SHADOW_CAP")) lod_shcap_apply(e);   /* (#165) */
        ps3_setting_register("PS3_LOD_SHADOW_CAP", lod_shcap_apply);
        ps3_setting_register("PS3RECOMP_DETAIL_DISTANCE", lod_apply);   /* the menu's Graphics page (read after main) */
        s_crowd_log = getenv("PS3_CROWD_LOG") && getenv("PS3_CROWD_LOG")[0] == '1';     /* [crowd] */
        ps3_setting_register("PS3_CROWD_DENSITY", crowd_apply);   /* the menu's Graphics page (read at the first frame) */
        if (!getenv("PS3_CHEATS")) s_env_done = true;
        s_sc_probe = getenv("PS3_SCRIPT_PROBE") && getenv("PS3_SCRIPT_PROBE")[0] == '1';   /* [script] */
        inf2_script_set_game(&kScriptGame);
        hooks_update();
        if (s_probe || s_timeline || !s_env_done)
            fprintf(stderr, "[cheats] test knobs: probe %d, timeline %d entries, PS3_CHEATS %s\n",
                    s_probe ? 1 : 0, s_n_at, s_env_done ? "-" : getenv("PS3_CHEATS"));
    }
};
Init s_init;

/* ==== [bench] the benchmark's hands in the game (libs/game/pc_bench.c decides, this does) ====================
 * From Cole's update: what the game says goes in, and what comes out is done here: Cole's place, the random numbers,
 * and at the end everything back as it was. The camera: after a player's camera mode has made its frame, the tour's
 * view is set into the same camera with the game's own calls. */
constexpr uint32_t kMissionSlot = 0x009AA134u, kMissionOn = 0x7Cu;   /* [slot] + 0x7C != 0: a mission runs (inf2_pop.c) */
constexpr uint32_t kClockStep = 0x00A2C500u;                         /* this frame's length in seconds */
constexpr uint32_t kDaySets = 0x00B33860u + 0x30u;                   /* the light of the day: two sets and how far between them */
constexpr uint32_t kSky = 0x00B33860u;                               /* +0xC f32 the time of day, 0..1; 0x0049A0C8 sets it. More at bench_skies */
constexpr uint32_t kRandom = 0x00B76350u;                            /* a, b, c, 256 words of state, the index (0x100 = make new ones), 256 results */
struct BenchKept { uint32_t cole, hp, energy, karma, xp[2], ionic; float p[3], yaw, cyaw, cpitch, day; uint32_t sky; bool placed, day_set; } s_bench_kept;
double s_bench_home;                            /* > 0: Cole still has to go back (he may hold on to something), until then */
extern "C" int inf2_frame_loader_busy(void);    /* libs/game/inf2_frame.c */
extern "C" int ps3_savedata_busy(void);         /* libs/system/cellSaveData.c */

/* a number, or several: one a station, from the front again when there are more stations. -1: not asked for */
struct BenchList {
    float v[24]; int n;
    BenchList(const char* name, float most) : n(0)
    {
        for (const char* e = getenv(name); e && *e && n < 24;) {
            char* end = nullptr;
            const float f = strtof(e, &end);
            if (end == e || !(f >= 0.0f && f <= most) || (*end && *end != ',')) { n = 0; return; }
            v[n++] = f;
            e = *end ? end + 1 : end;
        }
    }
    float now() const
    {
        if (!n) return -1.0f;
        const int at = n > 1 ? pc_bench_station(nullptr, nullptr) : 0;
        return v[at > 0 ? at % n : 0];
    }
};
/* PS3_BENCH_DAY=<0..1>[,<0..1> ...]: the time of day while the tour runs (a part of a day: 0 and 1 the lamps are lit, 0.5 they are not), by the
 * game's own call. It moves the lamps, not the light of the sky: that is PS3_BENCH_SKY. */
float bench_day_asked() { static const BenchList l("PS3_BENCH_DAY", 24.0f); return l.now(); }

/* PS3_BENCH_SKY=<n>[,<n> ...]: the light of the world while the tour runs. A level has a sky for each part of its story (day, dusk, night), and the
 * game goes to the one whose number is wanted at the start of its next frame (0x49C698). n counts them in the order the log names them.
 * The sky list: [kSky] the sky, +4 the number wanted, +0x10 how many chains, +0x14 the chains; a link: +4 the number, +8 the sky, +0xC the next */
struct BenchSky { uint32_t id, at; };
int bench_skies(BenchSky* out, int most)
{
    const uint32_t chains = vm_read32(kSky + 0x10u), first = vm_read32(kSky + 0x14u);
    int n = 0;
    if (!gptr(first) || chains > 4096u) return 0;
    for (uint32_t i = 0; i < chains; i++) {
        uint32_t k = vm_read32(first + 4u * i);
        for (int guard = 0; gptr(k) && guard < 256 && n < most; guard++, k = vm_read32(k + 0xCu)) {
            const uint32_t at = vm_read32(k + 8u);
            if (gptr(at)) out[n++] = BenchSky{ vm_read32(k + 4u), at };
        }
    }
    std::sort(out, out + n, [](const BenchSky& a, const BenchSky& b) { return a.id < b.id; });
    return n;
}
void hold_sky(const BenchList& l, bool say)
{
    if (!l.n) return;
    BenchSky sky[64];
    const int n = bench_skies(sky, 64), want = (int)l.now();
    const uint32_t now = vm_read32(kSky + 4u);
    for (int i = 0; say && i < n; i++)
        fprintf(stderr, "[bench] sky %d: number %u, its time of day %.3f%s\n", i, sky[i].id, (double)rdf(sky[i].at + 0x300u), sky[i].id == now ? " (the save's)" : "");
    if (want < n && sky[want].id != now) vm_write32(kSky + 4u, sky[want].id);
}
void bench_sky(bool say) { static const BenchList l("PS3_BENCH_SKY", 63.0f); hold_sky(l, say); }

/* PS3_SKY=<n>: the same for a whole session of play, to look at a place by night (New Marais: 2, 3, 5 and 13 are nights, 1, 6 and 17 days).
 * The story's own sky is not touched in a save: the game picks it anew when it loads. */
void play_sky()
{
    static const BenchList l("PS3_SKY", 63.0f);
    static bool said;
    hold_sky(l, !said);
    said = true;
}
void bench_day(struct ppu_context* ctx, float t)
{
    const uint32_t frame = ((uint32_t)ctx->gpr[1] & ~0xFu) - 0x100u;
    call_game(ctx, CHEATS_GAME_FN(0x0049A0C8u), [&](struct ppu_context* x) { x->gpr[1] = frame; x->gpr[2] = kToc; x->gpr[3] = kSky; x->fpr[1] = (double)t; });
}
void bench_seed(uint32_t v)
{
    if (!v) v = 1u;
    for (uint32_t k = 0; k < 3; k++) vm_write32(kRandom + 4u * k, 0u);
    for (uint32_t k = 0; k < 256; k++) { v ^= v << 13; v ^= v >> 17; v ^= v << 5; vm_write32(kRandom + 0x0Cu + 4u * k, v); }
    vm_write32(kRandom + 0x40Cu, 0x100u);
}
void bench_turn(float yaw, float pitch)         /* the player's own camera, as Go to saved spot turns it */
{
    if (!s_mouse_hook || !ppu_hook_exists(kFnFreeCam)) return;
    s_tpc_yaw = yaw; s_tpc_pitch = pitch; s_tpc_t0 = now_s(); s_tpc_cancel = false;
    s_tpc_on.store(1, std::memory_order_release);
}
void bench_go_home(struct ppu_context* ctx, uint32_t c)
{
    const BenchKept& k = s_bench_kept;
    float at[3], yaw;
    if (c != k.cole || now_s() > s_bench_home) { s_bench_home = 0.0; return; }
    if (vm_read8(c + kOOff) || !cole_world(c, at, &yaw)) return;
    s_bench_home = 0.0;
    const float p[3] = { k.p[0], k.p[1], k.p[2] + kSpotLift };
    place(ctx, c, p, k.yaw);
    s_settle_cole = c; s_settle_t0 = now_s(); memcpy(s_settle_p, p, sizeof s_settle_p); s_settle_yaw = k.yaw; s_settle_n = 0;
    s_settle_on.store(true);                    /* the ground there may still have to load: the spots' guard */
    bench_turn(k.cyaw, k.cpitch);
}
float bench_look(uint32_t c, pc_bench_in& in)   /* what the game says; his facing */
{
    float yaw = 0.0f;
    const uint32_t ms = vm_read32(kMissionSlot);
    in = pc_bench_in{};
    in.held = cole_world(c, in.pos, &yaw) ? 0 : 1;
    in.scripted = vm_read8(c + kOOff) != 0;
#ifdef CHEATS_HAVE_TITLE_VIEW
    in.gameplay = ps3_title_view_gameplay(ps3_ms_now()) == 1;
#endif
    in.mission = gptr(ms) && vm_read32(ms + kMissionOn) != 0;
    in.down = !(rdf(c + kHp) > 0.0f);
    in.saving = ps3_savedata_busy() != 0;
    in.camera_ok = s_fov_hook && ppu_hook_exists(s_modes[0].frame);
    in.streaming = inf2_frame_loader_busy();
    in.dt = rdf(kClockStep);
    { const uint32_t a = vm_read32(kDaySets), b = vm_read32(kDaySets + 4u);   /* as 0x006F02B4 reads it: between two sets */
      if (gptr(a) && gptr(b)) in.day = rdf(a + 0x150u) + (rdf(b + 0x150u) - rdf(a + 0x150u)) * rdf(kDaySets + 8u); }
    return yaw;
}
void bench_keep(struct ppu_context* ctx, uint32_t c, const pc_bench_in& in, float yaw, const char* what)
{
    BenchKept& k = s_bench_kept;
    k = BenchKept{};
    k.cole = c; k.hp = vm_read32(c + kHp); k.energy = vm_read32(c + kEnergy);
    k.karma = vm_read32(kKarma); k.ionic = vm_read32(kIonicCount);
    if (gptr(s_xp)) for (uint32_t i = 0; i < 2; i++) k.xp[i] = vm_read32(s_xp + 4u * i);
    memcpy(k.p, in.pos, sizeof k.p); k.yaw = yaw; k.placed = !in.held && std::isfinite(yaw);
    uint32_t b = s_cam_yaw_bits.load(std::memory_order_relaxed); memcpy(&k.cyaw, &b, 4);
    b = s_cam_pitch_bits.load(std::memory_order_relaxed); memcpy(&k.cpitch, &b, 4);
    s_bench = true;
    k.day = rdf(kSky + 0xCu);
    k.sky = vm_read32(kSky + 4u);
    bench_sky(true);
    k.day_set = bench_day_asked() >= 0.0f && gptr(vm_read32(kSky)) && std::isfinite(k.day);
    if (k.day_set) {
        bench_day(ctx, bench_day_asked());
        fprintf(stderr, "[bench] time of day %.2f -> %.2f (light sets said %.2f)\n", (double)k.day, (double)bench_day_asked(), (double)in.day);
    }
    ppu_patch_set(SLOT_NO_ATTACK, 1);
    hooks_update();
    fprintf(stderr, "%s begins; Cole goes back to (%.0f %.0f %.0f) after it\n", what, (double)k.p[0], (double)k.p[1], (double)k.p[2]);
}
void bench_restore(struct ppu_context* ctx, uint32_t c, const pc_bench_in& in, const char* what)
{
    BenchKept& k = s_bench_kept;
    s_bench = false;
    if (vm_read32(kSky + 4u) != k.sky) vm_write32(kSky + 4u, k.sky);
    if (k.day_set) { k.day_set = false; bench_day(ctx, k.day); }
    ppu_patch_set(SLOT_NO_ATTACK, s_noattack.value != 0.0 ? 1 : 0);
    hooks_update();
    vm_write32(kKarma, k.karma); vm_write32(kIonicCount, k.ionic);
    if (gptr(s_xp)) for (uint32_t i = 0; i < 2; i++) vm_write32(s_xp + 4u * i, k.xp[i]);
    if (c == k.cole) {                          /* (a load meanwhile made a new Cole: he is where he should be) */
        if (!in.down) vm_write32(c + kHp, k.hp);
        vm_write32(c + kEnergy, k.energy);
        if (k.placed && !in.mission) { s_bench_home = now_s() + 15.0; bench_go_home(ctx, c); }
    }
    bench_seed((uint32_t)ps3_ms_now() * 2654435761u);
    fprintf(stderr, "%s is over; everything is back as it was%s\n", what, c == k.cole ? "" : " (another Cole: only karma and XP)");
}

/* [fpslab] the frame-rate lab (ps3emu/pc_fpslab.h; libs/game/pc_fpslab.c decides, pc_fpslab_world.c reads): the tour's hands,
 * the Static Thrusters for the glide (put back after it), a person lifted and killed, the game's events written down. */
constexpr uint32_t kSkillJump = 408, kPwThrusters = 0x49;
constexpr uint32_t kColePlaceCopy = 0x1560;
ppu_hook_fn s_lab_before;                       /* the event hook that was there (the world clock's) */
constexpr uint32_t kClockTicks = 0x00A2C504u;   /* the world's clock, 1440 a second */
constexpr uint32_t kComesBack[4] = { 0x1F14u, 0x1F18u, 0x1F20u, 0x1F24u };   /* Cole: his health's coming back (0x156884): state and since when; his energy's (0x155248) */
uint32_t s_lab_thrusters, s_lab_thing, s_lab_back[4];
void hook_lab_events(struct ppu_context* ctx, ppu_hook_body body)   /* RaiseEvent(r3 bus, r4 event, r5 -> {entries, count}; entry {kind, value}) */
{
    const uint32_t at = (uint32_t)ctx->gpr[5];
    if (s_lab && ctx->thread_id == 1 && gptr(at)) {
        const uint32_t list = vm_read32(at), n = vm_read32(at + 4u);
        if (gptr(list) && n <= 16u) {
            uint32_t kind[16], value[16];
            for (uint32_t i = 0; i < n; i++) { kind[i] = vm_read32(list + 8u * i); value[i] = vm_read32(list + 8u * i + 4u); }
            pc_fpslab_bus((int)(uint32_t)ctx->gpr[4], (int)n, kind, value);
        }
    }
    if (s_lab_before) s_lab_before(ctx, body); else ppu_hook_call(ctx, body);
}
void fpslab_tick(struct ppu_context* ctx, uint32_t c)
{
    pc_bench_in b;
    const float yaw = bench_look(c, b);
    pc_fpslab_in in = {};
    in.refusal = pc_bench_refusal(&b);
    in.scripted = b.scripted; in.gameplay = b.gameplay; in.mission = b.mission; in.held = b.held; in.down = b.down; in.streaming = b.streaming;
    in.day = std::isfinite(b.day) ? b.day : 0.0f; in.yaw = std::isfinite(yaw) ? yaw : 0.0f;
    for (uint32_t i = 0; i < 3; i++) { const float p = b.held ? rdf(c + kColePlaceCopy + 4u * i) : b.pos[i]; in.pos[i] = std::isfinite(p) ? p : 0.0f; }
    /* anew every frame: the jump skill is there only while he jumps or falls, and is another object each time */
    fpl_world_cole(c, find_skill(ctx, c, kSkillJump), hero_powers(ctx, c), &in);
    if (in.state == 13 || in.state == 14) {     /* the game's own IsOnClimbObject, in the two states it can say yes in */
        const ppu_context saved = *ctx;
        ctx->gpr[3] = c;
        ppu_hook_call(ctx, CHEATS_GAME_FN(0x00158208u));
        in.climb = (uint32_t)ctx->gpr[3] != 0;
        *ctx = saved;
    }
    if (const int need = pc_fpslab_need()) { in.things = fpl_world_things(need, in.pos, in.thing); if (need == FPL_NEED_CAR) in.driving = fpl_world_driving(in.pos, in.yaw, 2500.0f, 500.0f); }
    pc_fpslab_out o;
    pc_fpslab_tick(&in, &o);
    if (o.keep) {
        s_lab = true;
        bench_keep(ctx, c, b, yaw, "[fpslab] the frame-rate lab");
        for (int i = 0; i < 4; i++) s_lab_back[i] = vm_read32(c + kComesBack[i]);
        s_lab_thrusters = vm_read32(kPowerWords + 4u * kPwThrusters);
        if ((s_lab_thrusters & 7u) != 7u) set_power(ctx, (int)kPwThrusters, (s_lab_thrusters | 7u) & ~0x10u);
        s_lab_before = ppu_hook_get(kFnRaiseEvent);
        if (!ppu_hook_exists(kFnRaiseEvent) || !ppu_hook_set(kFnRaiseEvent, hook_lab_events)) pc_fpslab_note("events off: no slot 0030A038");
        pc_fpslab_note("max health %g, max energy %g", (double)in.hp_max, (double)in.energy_max);
        if (g_god || g_energy || g_glide || g_tfast || g_tfly || g_maxbat || g_ionic) pc_fpslab_note("cheats are on: health, energy or movement are not the game's own");
    }
    if (o.seed) bench_seed(o.seed_value);
    if (o.full) { wrf(c + kHp, in.hp_max); wrf(c + kEnergy, in.energy_max); }
    if (o.low) {        /* and both begin to come back, as after a blow (state 2: 10 s after it, 9 of them are over) and a drained thing (1) */
        wrf(c + kHp, 0.4f * in.hp_max); wrf(c + kEnergy, 0.1f * in.energy_max);
        const uint32_t now = vm_read32(kClockTicks), word[4] = { 2u, now - 9u * 1440u, 1u, now };
        for (int i = 0; i < 4; i++) vm_write32(c + kComesBack[i], word[i]);
    }
    if (o.place && !b.held && !b.scripted) {
        place(ctx, c, o.pos, o.yaw);
        if (o.turn) bench_turn(std::remainder(o.yaw + 3.14159265f, 6.28318531f), o.pitch);    /* the camera's own angle goes from Cole to the eye */
    }
    if (o.pick) {
        fpl_thing t = {};
        const int n = fpl_world_pick(o.pick, o.pos, &t);
        s_lab_thing = n ? t.key : 0;
        if (n) pc_fpslab_note("picked %08x class %d at %.0f %.0f %.0f, %d things", t.key, t.cls, (double)t.at[0], (double)t.at[1], (double)t.at[2], n);
        pc_fpslab_picked(n, t.at);
    }
    if (s_lab_thing && gptr(vm_read32(s_lab_thing))) {
        if (o.lift) place(ctx, s_lab_thing, o.pos, o.yaw);
        if (o.kill) {
            const double blow = -2.0 * (double)rdf(s_lab_thing + kHpMax) - 1000.0;
            s_lab_hurts = true;
            call_game(ctx, func_00363E54, [&](struct ppu_context* x) { x->gpr[3] = s_lab_thing; x->gpr[4] = 0; x->gpr[5] = 0; x->fpr[1] = blow; });
            s_lab_hurts = false;
        }
        if (o.push) {                           /* a person's body +0xF4: velocity now +0x10, next +0x40 */
            const uint32_t body = vm_read32(s_lab_thing + 0xF4u);
            if (gptr(body)) for (uint32_t at : { 0x10u, 0x40u }) for (uint32_t i = 0; i < 2; i++) wrf(body + at + 4u * i, o.speed[i]);
        }
    }
    if (o.restore) {
        if (ppu_hook_get(kFnRaiseEvent) == hook_lab_events) ppu_hook_set(kFnRaiseEvent, s_lab_before);
        if ((s_lab_thrusters & 7u) != 7u) set_power(ctx, (int)kPwThrusters, s_lab_thrusters);
        if (c == s_bench_kept.cole) for (int i = 0; i < 4; i++) vm_write32(c + kComesBack[i], s_lab_back[i]);
        s_lab = false;
        bench_restore(ctx, c, b, "[fpslab] the frame-rate lab");
    }
    if (const char* why = pc_bench_guest(o.on, o.step, o.buttons, o.sticks)) pc_fpslab_stop(why);
}

/* PS3_DAY=<0..1> (research, films): the time of day outside the benchmark, as PS3_BENCH_DAY (0 and 1 night, 0.5 day); set again when the game changes it */
void day_tick(struct ppu_context* ctx)
{
    static const float want = [] { const char* e = getenv("PS3_DAY"); const float v = e && *e ? (float)atof(e) : -1.0f; return v >= 0.0f && v <= 1.0f ? v : -1.0f; }();
    static uint32_t n;
    if (want < 0.0f || s_bench || ++n % 30 || !gptr(vm_read32(kSky))) return;
    const float is = rdf(kSky + 0xCu);
    if (std::isfinite(is) && std::fabs(is - want) > 0.004f) bench_day(ctx, want);
}
void bench_tick(struct ppu_context* ctx, uint32_t c)
{
    day_tick(ctx);
    if (!s_bench) play_sky();
    {   /* [guns] pictures of the gun's pose (libs/game/pc_gun_test.c; tests only) */
        float y = 0, p = 0, up = 0, at[3], facing;
        const int k = pc_gun_test_game(&y, &p, &up);
        if (k && cole_world(c, at, &facing)) {
            if (k & 1) bench_turn(std::remainder(facing + y + 3.14159265f, 6.28318531f), p);
            if (k & 2) { at[2] += up; place(ctx, c, at, facing); }
        }
    }
    if (s_bench_home > 0.0) bench_go_home(ctx, c);
    if (pc_fpslab_asked()) { fpslab_tick(ctx, c); return; }
    if (!s_bench && !pc_bench_waiting() && !pc_bench_active()) return;
    pc_bench_in in;
    const float yaw = bench_look(c, in);
    pc_bench_out o;
    pc_bench_tick(&in, &o);
    if (o.keep) bench_keep(ctx, c, in, yaw, "[bench] the tour");
    if (!o.restore && pc_bench_active()) bench_sky(false);
    if (s_bench_kept.day_set && !o.restore && pc_bench_active() && rdf(kSky + 0xCu) != bench_day_asked()) bench_day(ctx, bench_day_asked());   /* a story step moved it */
    if (o.seed) bench_seed(o.seed_value);
    if (o.place && !in.held && !in.scripted) {
        const float p[3] = { o.pos[0], o.pos[1], o.pos[2] + kSpotLift };
        place(ctx, c, p, o.yaw);
        if (o.turn) bench_turn(o.yaw, 0.2f);
    }
    if (o.restore) bench_restore(ctx, c, in, "[bench] the tour");
}

/* C = a camera: 0x004818FC(C, v2 eye, v3 look-at, f1 f2 f3 = 0) makes its matrix, 0x0047D8D8(C, f1) sets the field of
 * view now, 0x0047D320(C, r4 = 1) says the picture was cut (no motion blur, nothing carried over). */
void bench_camera(struct ppu_context* ctx, uint32_t cam)
{
    static bool was;
    float eye[3], at[3], fov = 0.0f;
    int cut = 0;
    if (!pc_bench_camera(eye, at, &fov, &cut)) {
        if (!was) return;
        was = false;                            /* the first frame of the player's own camera again */
        call_game(ctx, CHEATS_GAME_FN(0x0047D320u), [&](struct ppu_context* x) { x->gpr[3] = cam; x->gpr[4] = 1; x->fpr[1] = x->fpr[2] = 0.0; });
        return;
    }
    for (int i = 0; i < 3; i++) if (!std::isfinite(eye[i]) || !std::isfinite(at[i])) return;
    was = true;
    const uint32_t frame = ((uint32_t)ctx->gpr[1] & ~0xFu) - 0x100u;
    call_game(ctx, CHEATS_GAME_FN(0x004818FCu), [&](struct ppu_context* x) {
        x->gpr[1] = frame; x->gpr[2] = kToc; x->gpr[3] = cam;
        put_vr(&x->vr[2], eye[0], eye[1], eye[2], 1.0f); put_vr(&x->vr[3], at[0], at[1], at[2], 1.0f);
        x->fpr[1] = x->fpr[2] = x->fpr[3] = 0.0; });
    call_game(ctx, CHEATS_GAME_FN(0x0047D8D8u), [&](struct ppu_context* x) { x->gpr[1] = frame; x->gpr[2] = kToc; x->gpr[3] = cam; x->fpr[1] = (double)fov; });
    if (cut) call_game(ctx, CHEATS_GAME_FN(0x0047D320u), [&](struct ppu_context* x) { x->gpr[3] = cam; x->gpr[4] = 1; x->fpr[1] = x->fpr[2] = 0.0; });
}

} // namespace

/* ==== [workers] (perf60; class P2: our own change of the game's behaviour by address) ======================
 * PS3_JOB_WORKERS=<5|6|auto> (default auto): the number of SPU threads that run the game's jobs.
 * The game asks SPURS for 5 SPUs and builds each WwsJob manager for 5 (a PS3 has 6 a game can use; the sixth
 * is left to the light kicker and Bink there). Here the host's cores decide: 6 workers when the PC has
 * PS3_JOB_WORKERS_CORES physical cores or more (default 10), else 5.
 *   measured 2026-11-13, cathedral spire heavy view, same exe (work\brain\perf60\LOG.md):
 *     i5-13600K (14 cores)      5 -> 6 workers: 86.4 -> 89.7 fps
 *     6 cores / 12 threads      5 -> 6 workers: 80.3 -> 76.4 fps (a sixth worker with no core for it)
 *   7 and 8 do not boot (SPURS never starts its kernels), so 6 is the most.
 * How: the three places that hold the 5 are lifted with alternatives (patches.txt slot 40), and each
 * manager's workload carries one priority byte per SPU, 0 for the SPUs the game does not use
 * (func_0054C8B8's r5); the hook gives the sixth SPU the priority of the fifth before the game hands the
 * bytes to SPURS. Read once, before the game starts. A lift without slot 40 = the game's 5. */
extern "C" int ps3_host_cores(void);            /* toolkit runtime/platform/host_place.c: cores this process may use */
namespace {
constexpr int kSlotWorkers = 40;
int s_workers = 5;
void hook_jm_add_workload(struct ppu_context* ctx, ppu_hook_body body)   /* 0x0054C8B8(r3 manager, r4, r5 -> priority[8], ...) */
{
    const uint32_t pr = (uint32_t)ctx->gpr[5];
    if (pr && s_workers > 5) {
        const uint8_t last = vm_read8(pr + 4);
        static int n = 0;
        for (int k = 5; k < s_workers && k < 8; k++)
            if (last && !vm_read8(pr + k)) vm_write8(pr + k, last);
        if (n++ < 12)
            fprintf(stderr, "[workers] job manager %08X: priorities %u %u %u %u %u %u %u %u\n", (uint32_t)ctx->gpr[3],
                    vm_read8(pr), vm_read8(pr + 1), vm_read8(pr + 2), vm_read8(pr + 3), vm_read8(pr + 4),
                    vm_read8(pr + 5), vm_read8(pr + 6), vm_read8(pr + 7));
    }
    ppu_hook_call(ctx, body);
}
struct WorkersInit {
    WorkersInit()
    {
        const char* e = getenv("PS3_JOB_WORKERS");
        int n = 5;
        if (!e || !*e || !strcmp(e, "auto")) {
            const char* c = getenv("PS3_JOB_WORKERS_CORES");
            const int need = (c && atoi(c) > 0) ? atoi(c) : 10;
            n = ps3_host_cores() >= need ? 6 : 5;
        } else {
            n = atoi(e);
            /* 7 and 8 never boot (SPURS starts no kernels: a black screen with 0 draws, seen by a player with
             * PS3_JOB_WORKERS=8), so anything above 6 is 6; PS3_JOB_WORKERS_UNSAFE=1 lets 7 / 8 through for tests. */
            if (n > 6 && n <= 8 && !(getenv("PS3_JOB_WORKERS_UNSAFE") && atoi(getenv("PS3_JOB_WORKERS_UNSAFE")))) {
                fprintf(stderr, "[workers] PS3_JOB_WORKERS=%s: 7 and 8 do not boot, using 6\n", e);
                n = 6;
            }
            if (n < 5 || n > 8) n = 5;
        }
        if (n == 5) return;
        s_workers = n;
        ppu_patch_set(kSlotWorkers, n - 5);
        ppu_hook_set(0x0054C8B8, hook_jm_add_workload);
        fprintf(stderr, "[workers] %d SPU job workers (PS3_JOB_WORKERS=%s, %d cores)\n", n, e && *e ? e : "auto", ps3_host_cores());
    }
};
WorkersInit s_workers_init;
} // namespace
