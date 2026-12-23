/* pc_gun_model.h -- (guns) the gun Cole holds, an object of our own: its pack, its place, who reads it (pc_gun_model.c).
 * The pose (native_jobs/job218_gun.h) says where it is and which palettes are Cole's; the draw thread (video/pc_gun_draw.inc) draws it as
 * one more piece of his. */
#ifndef PC_GUN_MODEL_H
#define PC_GUN_MODEL_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
enum { PC_GUN_FIST_MAX = 20, PC_GUN_WAY_MAX = 40, PC_GUN_HAND = 46, PC_GUN_BELT = 12 };        /* Cole's left hand joint, his pelvis */
/* The rigs he has (tools: every cole_*.xpps of the game): one for all his outfits, and the hooded robe's (cole_kessler), which is the same
 * 198 joints, with the same numbers, names, parents and bind, and 15 of its cloth after them. So a joint's number is good in both. Known by
 * their joints, the animated ones and the hash (FNV-1a) of the parent table; any other rig: no gun and no pose of ours */
typedef struct pc_gun_rig { uint16_t joints, animated; uint32_t parents; } pc_gun_rig;
static const pc_gun_rig pc_gun_rigs[2] = { { 286, 198, 0x03727786u }, { 301, 213, 0x3F30CC34u } };
static inline const pc_gun_rig* pc_gun_rig_of(uint32_t joints, uint32_t animated)
{
    for (int i = 0; i < 2; i++) if (pc_gun_rigs[i].joints == joints && pc_gun_rigs[i].animated == animated) return &pc_gun_rigs[i];
    return 0;
}
enum { PC_GUN_AT_NONE = 0, PC_GUN_AT_HAND = 1, PC_GUN_AT_BELT = 2 };

/* the pack's numbers for the pose. Places in centimetres; 3x4: rows, the last column the shift */
typedef struct pc_gun_grip {
    float hand[12], belt[12];               /* gun space (x to the muzzle, y left, z up, 0 = the grip) -> the hand joint's / the pelvis' space */
    float muzzle[3];                        /* gun space */
    int nfist, fist_j[PC_GUN_FIST_MAX];
    float fist_q[PC_GUN_FIST_MAX][4];       /* the closed fist: the finger joints' local turns, x y z w */
    int nway;                               /* the way to the holster, first to last: the gun's turn (x y z w) and place against the hips */
    float way_q[PC_GUN_WAY_MAX][4], way_t[PC_GUN_WAY_MAX][3];   /* (x forward, y left, z up, 0 = the joint above the pelvis) */
} pc_gun_grip;

void pc_gun_model_install(void);
/* the draw says whether his outfit has a piece the gun can be drawn with (1 / 0); -1 only asks. While it is 0 the pose has no gun either */
int pc_gun_model_can(int say);                                  /* boot: reads the pack (nothing opens a file later) */
const pc_gun_grip* pc_gun_model_grip(void);                       /* NULL: no pack: no gun */

/* the pose's side, on whatever thread makes it. `ib`: the rig's inverse bind matrices, big-endian 3x4 a joint */
void pc_gun_model_rig(const uint8_t* ib);
void pc_gun_model_his(uint32_t bones);                            /* Cole himself was posed with a gun chosen: his palette has so many joints */
uint32_t pc_gun_model_times(void);                                /* how often that was */
void pc_gun_model_posed(uint32_t palette_ea, int where);          /* this palette is Cole's; where the gun is in it (PC_GUN_AT_*) */

/* the draw thread's side */
extern volatile uint32_t g_pc_gun_bones;                          /* the joints of his palette; 0 = not posed yet */
int pc_gun_model_mine(uint32_t palette_ea);                       /* one of his palettes? (only while a piece is looked for) */
enum { PC_GUN_DOT_FLAT = 0, PC_GUN_DOT_WHITE = 1, PC_GUN_DOT_BLACK = 2 };
uint32_t pc_gun_model_dot(int which);                             /* a picture of one dot: its RSX local offset */
struct pcr_mesh;
typedef struct pc_gun_look { uint32_t uv, colour, picture, size, format; } pc_gun_look;     /* RSX local offsets; the texture registers' words */
const struct pcr_mesh* pc_gun_model_mesh(uint32_t palette_ea, pc_gun_look* look);            /* NULL: not his, or no gun in this pose */
#ifdef __cplusplus
}
#endif
#endif
