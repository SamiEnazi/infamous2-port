/* pc_hits.h -- (not the PS3's) what Cole's bolts hit, and who walks through the smoke.
 *   the game's thread   pc_hits_game.inc: a power is fired -> the game's own ray along the reticle -> where it hits, what is there (stone, a thing,
 *                       water) and the floor below; and everybody and everything that moves near the camera, with its speed
 *   the draw thread     rsx_hits_fx.inc: chips and dust in the colour the wall has on the picture, or rings on the water; vk_pc_fx.inc: the movers for the smoke
 * PS3_PC_FX_IMPACT=1 the chips and rings, PS3_PC_FX_WAKE=1 the smoke (both: pc_fx.c); PS3_PC_FX_HIT_LOG=1 writes both down */
#ifndef PC_HITS_H
#define PC_HITS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { PC_HIT_STONE, PC_HIT_THING, PC_HIT_WATER };
typedef struct { float at[3], n[3], from[3], floor, big, delay; int kind, cls, shock, wet, lit; uint32_t id; float spot[6][3]; } pc_hit;      /* floor: z, spot: x, y, z of it at six places before the wall; lit: our own light is on the wall already; wet: that is water; cls: the class of what was hit (docs/GAME_MAP.md); shock: by a bolt of his, current runs over it; delay: s until the bolt is there */
#define PC_HITS 32u
extern pc_hit g_pc_hit[PC_HITS];
extern volatile uint32_t g_pc_hit_n;                     /* so many until now: the newest is g_pc_hit[(n - 1) % PC_HITS] */
#define PC_MOVERS 16
typedef struct { float at[3], r, v[3], half; } pc_mover; /* an upright capsule: its middle, radius, speed (cm/s), half the height of its axis */
int  pc_movers_get(pc_mover out[PC_MOVERS]);             /* any thread */
int  pc_fx_impact_on(void);
int  pc_fx_wake_on(void);
int  pc_fx_movers_on(void);                              /* it, or the air as a fluid (PS3_PC_FX_FLUID): who moves is wanted */
int  pc_hits_wanted(void);                               /* either, at the start or since: the hooks are needed */
int32_t pc_fx_now(void);                                 /* the effects' clock, 1440 a second; it stands in a pause */
#ifdef __cplusplus
}
#endif
#endif
