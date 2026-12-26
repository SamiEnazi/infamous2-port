/* pc_guns_game.h -- Cole's guns, between their own parts: pc_guns.c (what is published, the files, the pad), pc_guns_game.c (the
 * game), pc_guns_test.c (plays by itself, for the test runs) and the places that call them (cheats.cpp, cellPad.c, vk_overlay.cpp).
 * Everybody else reads pc_guns.h. */
#ifndef PC_GUNS_GAME_H
#define PC_GUNS_GAME_H
#include "pc_guns.h"
#ifdef __cplusplus
extern "C" {
#endif
struct ppu_context;

/* ---- the game's thread: cheats.cpp's hooks on Cole's update, the aim camera and the event bus */
void pc_guns_game_frame(struct ppu_context* ctx, uint32_t cole);        /* after Cole's own update */
void pc_guns_game_view(struct ppu_context* ctx, int place);             /* the camera has moved: 0 the aim camera's frame, 1 the camera's update */
void pc_guns_game_event(struct ppu_context* ctx, uint32_t event, uint32_t a0, uint32_t a1);
void pc_guns_game_new_world(void);                                      /* any thread: the game empties its world (a load, a respawn) */
void pc_guns_game_damage(uint32_t victim, uint32_t damage);             /* PS3_PC_GUNS_PROBE: writes down the game's own hits */
void pc_guns_eye(struct ppu_context* ctx, uint32_t cam);                /* before the camera's update: in the scope the picture is taken from the glass */
void pc_guns_eye_back(struct ppu_context* ctx, uint32_t cam);           /* before a camera mode's frame or start: the game's own place again */
float pc_guns_zoom(void);                               /* the aim camera, once in each of its frames: how many times nearer (the scope); 1 = none */
float pc_guns_zoom_now(void);                           /* the same, only read (his own eyes: pc_fp.c) */
int  pc_guns_test_aim(uint32_t aim_camera, float* yaw, float* pitch);    /* 1 = the test turns the aim camera to these (rad) */

/* ---- the pad (cellPad.c): what the title is about to read. Returns the buttons to take away, *add = to press (the test's) */
enum { PC_GUNS_L1 = 0x0400, PC_GUNS_R1 = 0x0800 };       /* DIGITAL1 | DIGITAL2 << 8 */
uint16_t pc_guns_pad(uint16_t buttons, uint16_t* add);
/* the keyboard (vk_overlay.cpp), until there is a Weapons page: 0 = the next gun, 1 = the next bullet. Text for a notice */
void pc_guns_key(int which, char* text, int n);

/* ---- between the parts */
#ifdef PC_GUNS_CORE_H
const pcg_rules* pc_guns_rules(void);                    /* main thread: the files' numbers, the newest that are read */
#endif
void pc_guns_publish(const pc_guns_state* s, const pc_shot* shots, int n);
void pc_guns_clock(int (*stands)(void));                 /* who says whether the game's clock stands (a pause) */
void pc_guns_beat(void);                                 /* the game's camera has moved on */
void pc_guns_forget(void);                               /* what is published is of a world that is gone: nothing until the next one */
int  pc_guns_old(void);                                  /* 1 = Cole's update no longer comes (a film), or that world is gone: pc_guns_read says no gun */
int  pc_guns_muzzle(float pos[3], float dir[3], uint32_t* frame);       /* 1 = the pose has given one */
void pc_guns_chosen(int* weapon, int* bullet);
int  pc_guns_trigger(int* pulls);                        /* main thread: 1 = held now; pulls since the last call */
void pc_guns_live(int out, int in_air);                  /* main thread, once a frame: the trigger is ours */
/* the test: what it presses, and where it aims */
extern int g_pc_guns_test_old;                           /* 1: shots as before the camera counted, to compare */
extern volatile int g_pc_guns_way;                      /* what a shot would do now (PS3_PC_GUNS_RING): 0 straight, 1 round an edge, 2 into his cover */
typedef struct { const pc_guns_state* s; const float* foe; int foes; uint32_t (*nearest)(float at[3]); } pc_guns_test_in;
void pc_guns_test_press(uint16_t buttons);                /* lets go by itself after 0.3 s */
void pc_guns_test_hold(uint16_t buttons);                 /* down until the next call; 0 lets go */
#ifdef __cplusplus
}
#endif
#endif
