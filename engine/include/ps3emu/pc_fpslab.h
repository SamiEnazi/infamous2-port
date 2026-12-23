/* pc_fpslab.h -- the frame-rate lab: the same short scenes played at a given frame rate, and what came out written down.
 *
 *   PS3_FPSLAB=<30|60|120|300|1000>   every frame is exactly 1/<n> s of game time and takes 1/<n> s; the scenes run once and the game
 *                                     quits. It keeps its beat itself, a frame limit is put aside. A PC that cannot draw <n> frames a
 *                                     second: the file says how long each scene took, and the comparer does not take it
 *   PS3_FPSLAB_FAST=1                 without the beat, as fast as the PC draws: only to find what goes by real time or by frames
 *                                     (what differs from the same rate in real time). 1000 fps always runs like this
 *   PS3_FPSLAB_TAG=<word>             another file name: fpslab-<n>-<word>.tsv (a second run of the same rate shows the noise)
 *   PS3_FPSLAB_SCENES=jump,climb      only these
 *   <benchmark folder>/fpslab.ini     other places, "scene = x y z facing"
 *
 * It is a guest of the benchmark (pc_bench.h): the benchmark's hold on the clock, the pad, the saves and Cole's things is used.
 * tools/fpslab_compare.py puts the files of several rates next to each other.
 *
 * Who calls what:
 *   the window's thread    pc_fpslab_ask, pc_fpslab_over, pc_fpslab_text (libs/video/vk_overlay_bench.inc)
 *   the game's thread      pc_fpslab_tick once a world frame from Cole's update; it does what pc_fpslab_out says (cheats/cheats.cpp);
 *                          pc_fpslab_bus for the game's own events; fpl_world_* read the game (libs/game/pc_fpslab_world.c)
 *
 * It takes about 105 s at every rate (70.3 of them the scenes'); the file is written after every scene, so a run that is ended from
 * outside leaves what it has.
 *
 * A scene in which Cole did not do the thing explains itself: "own_step" and "pad_*" in the rows, "# pad" and "# frames" behind it.
 *
 * Time: a scene's time is its frame's number divided by the rate, never a sum. Presses are on multiples of 1/30 s, so they are on a
 * frame's edge at every rate: a press at T acts in the frame that begins at T, and the game's code has it one frame after: 33 ms later at
 * 30 frames a second, 3 at 300. In the air that alone is a difference (he falls until the thrusters light), and it is the shorter delay's, no
 * fault: the gliding scenes press later at a higher rate (`heard`), so that what is left is the game's.
 */
#ifndef PC_FPSLAB_H
#define PC_FPSLAB_H
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { FPL_SCENES = 16, FPL_THINGS = 8, FPL_PRESSES = 6 };

/* what a scene needs besides Cole */
enum { FPL_NEED_NOTHING, FPL_NEED_SHOTS, FPL_NEED_CAR, FPL_NEED_PERSON, FPL_NEED_TRAFFIC };

typedef struct fpl_press {                      /* times in 1/30 s; on = 0: held, else `on` pressed, `off` let go, again and again */
    int      from, to, on, off;
    uint32_t buttons;                           /* cellPad's bits: DIGITAL1 | DIGITAL2 << 8 */
    int      lx, ly, rx, ry;                    /* sticks, -127 .. 127 */
    int      air;                               /* 1: held until he is in the air (let go at the next 1/30 s), `to` at the latest */
} fpl_press;

typedef struct fpl_scene {
    const char *name, *says;
    int   length;                               /* in 1/30 s */
    float settle;                               /* seconds before it, at 60 a second */
    float at[3], face;                          /* where Cole waits */
    int   air;                                  /* 1: at time 0 he is put at `from`, in the air */
    float from[3];
    float pitch;                                /* the camera, down is positive */
    int   need;
    int   low;                                  /* health and energy begin low (their coming back is measured) */
    int   heard;                                /* 1: pressed that much later that the GAME has it at the same moment at every rate */
    fpl_press press[FPL_PRESSES];
} fpl_scene;

typedef struct fpl_thing {
    uint32_t key;                               /* the object's address: its name in the file */
    int      cls;                               /* the game's class number */
    int      body;                              /* 5 moved by the game, 6 asleep, 7 awake, 0 not known */
    float    at[3];
} fpl_thing;

typedef struct pc_fpslab_in {                   /* what the game says after this frame of Cole's */
    const char* refusal;                        /* why it cannot start (pc_bench_refusal), NULL = it can */
    uint32_t cole;                              /* his address: who an event of the game is about */
    int   scripted, gameplay, mission, held, down, streaming;
    float pos[3], own_speed[3];                 /* own_speed: the game's own copy of his velocity */
    float yaw, cam_yaw, cam_pitch;              /* the camera is the last frame's: one frame older than the rest */
    float hp, hp_max, energy, energy_max;
    int   ground, jump, fall, state, climb;     /* on the ground; JumpSkill +0x118, +0x120; the gun skill's +0x724; on a climbing object */
    float dt, scale;                            /* the clock's step and the world's time scale */
    int   slow_by;                              /* the smallest of the clock's 19 factors: who slows the world down */
    float fall_scale;                           /* the 17th alone: the game's own slow motion of a fast fall (0x19BAB8: 1 at 700 cm/s, 0.7 at 2000) */
    float own_step;                             /* the length Cole's own update was given: dt * scale, or the world clock is wrong */
    uint32_t pad;                               /* the pad as the game's own code sees it: held buttons (its own bits: 0x20 Cross, 0x80 Circle) */
    float stick[4];                             /* ... and the sticks behind its dead zone: left x y, right x y, -1 .. 1 */
    uint32_t world_ticks;                       /* the world's clock, 1/1440 s */
    float day;
    int   shots;                                /* thrown things in the world now: thing[0..], FPL_NEED_SHOTS only */
    int   driving;                              /* FPL_NEED_CAR only: the traffic's cars on the 25 m before Cole */
    int   things;
    fpl_thing thing[FPL_THINGS];                /* the scene's objects, or the shots */
} pc_fpslab_in;

typedef struct pc_fpslab_out {                  /* what to do now, in this order */
    int   keep;                                 /* the first scene: remember everything of Cole's, take the pad and the clock */
    int   seed; uint32_t seed_value;
    int   full, low;                            /* health and energy to the top; to 40% and 10% */
    int   place, turn; float pos[3], yaw, pitch;/* put Cole there; and the player's camera the same way */
    int   pick;                                 /* FPL_NEED_*: find the scene's things around pos, tell pc_fpslab_picked */
    int   lift;                                 /* put the picked person or car at pos ... */
    int   kill;                                 /* ... and end their life, in the same frame: alive they would walk on */
    int   push; float speed[2];                 /* the picked person flies on with this, level; up and down as they were */
    int   restore;                              /* everything back; always last */
    int   on;                                   /* the lab holds the clock and the pad */
    float step;                                 /* the next frames' length */
    uint32_t buttons, sticks;                   /* lx | ly << 8 | rx << 16 | ry << 24, 128 = middle */
} pc_fpslab_out;

/* ---- asking (the window's thread) ---- */
void        pc_fpslab_fast(int on);             /* before asking: the file says which way it ran */
int         pc_fpslab_ask(int fps, const char* scenes, const char** why);  /* 1 = asked; before the first world frame */
int         pc_fpslab_places(const char* ini, const char** why);           /* 1 = taken; 0 = nothing changed */
int         pc_fpslab_asked(void);              /* the rate, 0 = no lab in this run (stays set to the end: no save is written) */
void        pc_fpslab_stop(const char* why);    /* `why`: a literal */
int         pc_fpslab_over(const char** said);  /* 1 = finished or stopped, the text can be taken; also watches for a game that stopped */
size_t      pc_fpslab_text(char* out, size_t cap);      /* the length needed; the file's text when it fits */
size_t      pc_fpslab_so_far(int* scenes, char* out, size_t cap);     /* the same up to the last scene that is over, how many they are: a run ended from outside leaves them */

/* ---- the game's thread ---- */
void pc_fpslab_tick(const pc_fpslab_in* in, pc_fpslab_out* out);
void pc_fpslab_picked(int found, const float at[3]);    /* how many there are, and the first one's place */
void pc_fpslab_bus(int event, int n, const uint32_t kind[], const uint32_t value[]);
int  pc_fpslab_need(void);                      /* what `thing` must hold in the next pc_fpslab_in */
void pc_fpslab_note(const char* fmt, ...) __attribute__((format(printf, 1, 2)));    /* a line in the file */

/* ---- the game's world, read only (pc_fpslab_world.c) ---- */
int  fpl_world_pick(int need, const float from[3], fpl_thing* first);                   /* keeps what it found; how many */
int  fpl_world_things(int need, const float from[3], fpl_thing out[FPL_THINGS]);        /* where they are now */
int  fpl_world_driving(const float at[3], float yaw, float ahead, float side);          /* how many of the traffic's cars are in that strip */
void fpl_world_cole(uint32_t cole, uint32_t jump_skill, uint32_t gun_skill, pc_fpslab_in* in);

/* ---- for the tests ---- */
const fpl_scene* pc_fpslab_scene(int i);
void pc_fpslab_script(const fpl_scene* s, int tick, int fps, uint32_t* buttons, uint32_t* sticks);

#ifdef __cplusplus
}
#endif
#endif
