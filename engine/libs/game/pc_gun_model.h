/* pc_gun_model.h -- (guns) the gun Cole holds, an object of our own: its pack, its place, who reads it (pc_gun_model.c).
 * The pose (native_jobs/job218_gun.h) says where it is and which palettes are Cole's; the draw thread (video/pc_gun_draw.inc) draws it as
 * one more piece of his. */
#ifndef PC_GUN_MODEL_H
#define PC_GUN_MODEL_H
#include <stdint.h>
#include "pc_gun_parts.h"
#ifdef __cplusplus
extern "C" {
#endif
enum { PC_GUN_FIST_MAX = 20, PC_GUN_WAY_MAX = 40, PC_GUN_HAND = 46, PC_GUN_BELT = 12, PC_GUN_BACK = 38, PC_GUN_BAG = 34 };        /* Cole's left hand joint, his pelvis, his chest, the pack on his back */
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
    float hand[12];                         /* gun space (x to the muzzle, y left, z up, 0 = the grip) -> the hand joint's space */
    float belt[12];                         /* gun space -> his rest pose (x forward, y left, z up, 0 = the ground), put away: that joint's own numbers are his rig's (pc_gun_model_belt) */
    int hang;                               /* the joint it hangs on, put away: PC_GUN_BELT, a long gun PC_GUN_BAG */
    float muzzle[3];                        /* gun space */
    pc_gun_pins pins;                       /* gun space: where its drum, hammer and trigger turn, and the ring his finger is in */
    int two;                                /* 1: his other hand holds it too, the same fist on the same handle, standing at `fore` */
    float fore[3], butt[3], eye[3], knob[3];   /* gun space: that handle's middle, where the stock meets his shoulder, where he looks from, what he works after a shot (his other hand; it goes where part A goes) */
    int nfist, fist_j[PC_GUN_FIST_MAX];
    float fist_q[PC_GUN_FIST_MAX][4];       /* the closed fist: the finger joints' local turns, x y z w */
    int nway;                               /* the way to the holster, first to last: the gun's turn (x y z w) and place against the hips */
    float way_q[PC_GUN_WAY_MAX][4], way_t[PC_GUN_WAY_MAX][3];   /* (x forward, y left, z up, 0 = the joint above the pelvis; of a gun on his back: the chest) */
} pc_gun_grip;

void pc_gun_model_install(void);
/* the draw says whether his outfit has a piece the gun can be drawn with (1 / 0); -1 only asks. While it is 0 the pose has no gun either */
int pc_gun_model_can(int say);                                  /* boot: reads the pack (nothing opens a file later) */
/* `gun`: PC_GUN_* of pc_guns.h. Each has a pack of its own; NULL: no pack, no gun */
const pc_gun_grip* pc_gun_model_grip(int gun);

/* the pose's side, on whatever thread makes it. `ib`: the rig's inverse bind matrices, big-endian 3x4 a joint */
void pc_gun_model_rig(int gun, const uint8_t* ib);
int pc_gun_model_belt(const uint8_t* ib, const pc_gun_grip* g, float out[12]);   /* gun space -> the space of the joint it hangs on, for this rig */
void pc_gun_model_his(uint32_t bones);                            /* Cole himself was posed with a gun chosen: his palette has so many joints */
/* the rows of the palette its parts hang on (kGunJoint), from the hand's own row: how far each has moved. rows[k] for part k, but the holster's; at: gun
 * space -> the world, with the whole gun's own turn. 0 = no gun yet */
int pc_gun_model_rows(int gun, const float hand[12], const pc_gun_move* m, float rows[PC_GUN_PARTS][12], float at[12]);
void pc_gun_model_shot(uint32_t palette_ea, float* palette, uint32_t bones);           /* his pose for the picture, in floats: the parts as the last shot has them (pc_skin.c) */
uint32_t pc_gun_model_times(void);                                /* how often that was */
void pc_gun_model_posed(uint32_t palette_ea, int gun, int where);          /* this palette is Cole's; which gun he has in it, and where (PC_GUN_AT_*) */
int pc_gun_model_which(uint32_t palette_ea);                      /* which gun that was; 0 = none */

/* the draw thread's side */
/* the gun and his arm exactly as they are drawn: from the drawn pose itself (two poses, how far from the first to the second, and what he has moved since).
 * What belongs to the gun (its light) is put there and nowhere else */
struct pcr_mesh;
typedef struct pc_gun_drawn { int gun /* which one, 0 = none */, arm; float at[12]; float turned; float joint[3][3]; } pc_gun_drawn;     /* at: gun space -> the world; turned: its part A, degrees about x; joint: upper arm, forearm, hand */
void pc_gun_model_draws(const float* cur, const float* prev, float w, const float move[3], uint32_t bones, const struct pcr_mesh* m);     /* m: what pc_gun_model_mesh gave for it */
int pc_gun_model_belted(const struct pcr_mesh* m);                 /* that is the gun as it hangs on his belt */
int pc_gun_model_drawn(pc_gun_drawn* o);                          /* since the last time it was asked; 0 = not drawn since */
extern volatile uint32_t g_pc_gun_bones;                          /* the joints of his palette; 0 = not posed yet */
int pc_gun_model_mine(uint32_t palette_ea);                       /* one of his palettes? (only while a piece is looked for) */
enum { PC_GUN_DOT_FLAT = 0, PC_GUN_DOT_WHITE = 1, PC_GUN_DOT_BLACK = 2 };
uint32_t pc_gun_model_dot(int which);                             /* a picture of one dot: its RSX local offset */
struct pcr_mesh;
typedef struct pc_gun_look { uint32_t uv, colour, picture, size, format; } pc_gun_look;     /* RSX local offsets; the texture registers' words */
const struct pcr_mesh* pc_gun_model_mesh(uint32_t palette_ea, int where, pc_gun_look* look); /* where: 0 = as his pose says; first person: PC_GUN_AT_HAND | the gun he still has in his hand << 8. NULL: not his, or no gun in this pose */
#ifdef __cplusplus
}
#endif
#endif
