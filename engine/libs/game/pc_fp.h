/* pc_fp.h -- first person: the picture is taken from Cole's own eyes (PS3_PC_FP, pc_fp.c). Title knowledge for the v1.04 EBOOT.
 *
 * One camera object draws the play view, and the game's own camera goes on working behind Cole, unseen: at the end of its step the eye's
 * place and the player's own yaw and pitch go into it for the drawing, and before the game's next camera step its own numbers are put back.
 * So everything that asks "what does the player see" (the reticle, the shots, the sound, the detail of things) sees what he does.
 *
 *   turn    the player's alone: no yaw, pitch or roll ever comes from a joint
 *   place   the top of his neck, smoothed against his root, plus the way from there to the eyes
 *   body    a second copy of his joints' matrices for the picture only: the head drawn to a point, and his upper body moved by what the
 *           smoothing changed, so that it always hangs under the eye. His shadow and what the game reads keep the true ones
 */
#ifndef PC_FP_H
#define PC_FP_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
struct ppu_context;
struct pcr_pose;

int  pc_fp_on(void);                      /* 0 = PS3_PC_FP=0: no part of it runs */
void pc_fp_set(int want);                 /* any thread: the player's choice; 2 = the other one */
int  pc_fp_wanted(void);
void pc_fp_settings(int* on, int* fov, int* move, int* speed);      /* the values in effect: PS3_FIRST_PERSON, _FOV (degrees across at 16:9), _MOVE and _SPEED (percent) */
/* how fast he goes, for whoever shows it (any thread; pc_fp_rush.h). go: the eye's way in the world, cm/s; fast: 0 nothing .. 1, 1.3 in the thunder drop, times the
 * player's choice; side: -1 the air comes .. from his left or right; alive goes up while the world moves. -> 0: there is nothing to show */
typedef struct pc_fp_rush { float go[3], fast, side; uint32_t alive; } pc_fp_rush;
int  pc_fp_rushes(pc_fp_rush* o);
float pc_fp_near(void);                   /* the near plane of the picture, cm (any thread): the game's 10, nearer from his eyes */
int  pc_fp_amp(uint32_t cole);            /* where the game has the Amp: 0 nowhere, 1 on his back, 2 in his hand (the game's thread) */
int  pc_fp_inside(void);                  /* 1 = the picture is from his eyes (any thread) */
/* the pad (cellPad.c): what the title is about to read; returns the buttons to take away */
void pc_fp_button(int from, int down, int own);               /* the "First person" control: from = 0 the keys, 1.. a controller; own: that controller has a button for it */
uint16_t pc_fp_pad(uint16_t buttons);

/* ---- the game's thread, from cheats.cpp's hooks */
void pc_fp_frame(struct ppu_context* ctx, uint32_t cole);     /* after Cole's own update: what he is doing */
void pc_fp_turn(uint32_t camera, int aim, int after);         /* round the free (aim 0) or the aim camera's own step: r3 of it */
void pc_fp_free_frame(uint32_t camera, int after);            /* round the free camera's whole frame 0x82964 (in a blow it runs the move camera) */
void pc_fp_put_back(struct ppu_context* ctx, uint32_t cam);   /* before a camera mode's frame or start */
void pc_fp_eye(struct ppu_context* ctx, uint32_t cam, int after);     /* round the camera's update 0x480750 */
void pc_fp_walk(void);                    /* the scene walk begins (pc_skin.c): the second pose is made */

int pc_fp_ribbon(uint32_t emitter, uint32_t from, uint32_t node);      /* the walk: a ribbon (or a flat piece of light; from: who draws it) the game draws behind what moves; 1 = it hangs on him, where this picture has nothing: do not draw it */

/* ---- the draw thread: the pose to draw this piece with instead of ps; NULL = ps itself */
void pc_fp_hit(uint32_t damage);                            /* the game's bus, 29: he was hit; the record says from where */
void pc_fp_power(uint32_t event, uint32_t power);           /* the game's bus: 81 a power of his begins, 80 it leaves his hand, 82 it is over */
void pc_fp_arc_lead(float (*row)[4], uint32_t arcs, uint32_t rows);      /* the walk: lightning that leaves the hand of the game's pose leaves the one in the picture */
void pc_fp_arc_box(float lo[3], float hi[3]);      /* the walk: the box of its lightning where it goes to his own hands */
int pc_fp_arc(uint32_t emitter, uint32_t node);      /* the walk: the same for the game's lightning on him: it crackles round the arms of his other pose, right before the eye */
extern volatile int g_pc_fp_body;         /* 1 = ask */
const struct pcr_pose* pc_fp_pose(const struct pcr_pose* ps, uint32_t key);
const float* pc_fp_palette(const float* pal, uint32_t n);      /* (draw thread) a piece with matrices of its own: ours for them when they are his; NULL = they are not */
struct pcr_mesh; float pc_fp_over(const struct pcr_pose* ps, const struct pcr_mesh* m);      /* (draw thread) that pose's piece: its depth is taken so many times nearer; 1 = as it is */
void pc_fp_seen_from(const struct pcr_pose* ps, const float eye[3]);      /* (draw thread) the eye that pose is about to be drawn for */
extern float g_pc_fp_moved[3];             /* (draw thread) what that pose was moved by when it was drawn */
extern volatile uint32_t g_pc_fp_drawn;   /* the place of the pose his body was last drawn from */
int pc_fp_mine(uint32_t row);             /* that place holds a pose made here: 1 = his own, 2 .. = of something he carries; 0 = no */

int pc_fp_own(uint32_t cur, uint32_t bones, const float** rows);      /* (any thread) the pose in ordinary memory that is drawn instead of the one at `cur`; 0 = that one itself */
int pc_fp_gun_at(uint32_t row);           /* where the gun is in that pose (PC_GUN_AT_*); 0 = not made here, or as the game's pose has it */

/* ---- pc_skin.c, for the walk: the model's pose of this walk in ordinary memory (row-major 3x4, in the world), 0 = none; and one of 16
 * places of its own in the same buffer */
const float* pc_skin_now(uint32_t model, uint32_t* row, uint32_t* bones);
extern volatile uint32_t g_pc_fp_shell;       /* goes up with every frame in which the game wanted his electric shell drawn (the draw thread) */
void pc_skin_follow(uint32_t model);       /* a model none of the lists has (what somebody carries): its pose too, from this walk on */
const float* pc_skin_ram(uint32_t row);
uint32_t pc_skin_row_ea(uint32_t row);
float* pc_skin_place(uint32_t k, uint32_t ea, uint32_t* row, uint8_t** gpu);
enum { PC_SKIN_PLACES = 16, PC_SKIN_PLACE_BONES = 341 };
#ifdef __cplusplus
}
#endif
#endif
