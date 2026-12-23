/* pc_debug_world.h -- the debug tool's look at the world (F4 > World): what the world clock knows about each object, copied on
 * the main thread at the start of the scene walk, read by the window and the report from a finished copy.
 *
 * Main thread: libs/game/inf2_debug_world.c. Text, colours and the choice of what is shown: libs/video/pc_debug_things.c (no
 * game in it: the host test and the host picture run it). Nobody waits for anybody: a copy that was overwritten while it was
 * read is read again, and after three times there is none in this frame. */
#ifndef PC_DEBUG_WORLD_H
#define PC_DEBUG_WORLD_H
#include "pc_debug.h"
#ifdef __cplusplus
extern "C" {
#endif

extern volatile int g_pc_debug_world;                   /* 0 = nobody looks. bit 0: the page or the boxes are shown; bit 1: one copy for the report;
                                                         * bit 2: only the picture's camera is wanted (vk_overlay_guns.inc) */

/* why an object is at its rate (inf2_worldclock.h WC_WHY_*, the same numbers: inf2_debug_world.c checks that when it is built) */
enum { PCW_WHY_N = 23, PCW_SAY_N = 10 };                /* and how it is drawn between its updates (pc_blend.h PCB_SAY_*) */
enum { PCW_PERSON, PCW_CAR, PCW_THING, PCW_KINDS };
enum { PCW_BODY_UNKNOWN, PCW_BODY_GAME, PCW_BODY_ASLEEP, PCW_BODY_AWAKE };     /* its body in the physics */
enum { PCW_BY_NOBODY = -1, PCW_BY_CALL = -2, PCW_BY_HEALTH = -3, PCW_BYS = 131 };       /* pc_dbg_world.by: [0] a call, [1] health, [2 + n] event n */

typedef struct {
    uint32_t key, vtable, lead;                         /* its address; its class; what it is updated with (0 = by itself) */
    int16_t  cls, by;
    uint8_t  kind, tier, why, drawn, body, known;       /* known 0: the clock had let go of it when it was asked */
    float    at[3], half, below, above;                 /* where it is drawn; a rough size (its class's, no exact box), cm */
    float    dist, speed;                               /* cm from the camera, cm/s */
    float    left, since, share;                        /* seconds the reason holds; since the last update; how far between its last two */
    uint32_t every, live;                               /* drawn frames from update to update; frames something else still moves it */
    const void* caller;
    char     name[28];
} pc_dbg_thing;

enum { PC_DBG_THINGS = 200 };
typedef struct {
    uint32_t serial;                                    /* 1.. a new one each time */
    int      clock;                                     /* 1 = the world clock is on */
    int      total, n;                                  /* objects on the clock; how many of them are below */
    float    cost_us;                                   /* what this copy cost the main thread */
    pc_dbg_camera cam;                                  /* the game's camera at that moment */
    uint32_t tiers[PCW_KINDS][4], whys[PCW_KINDS][PCW_WHY_N], by[PCW_BYS];        /* of all of them; by: who made them run every frame */
    pc_dbg_thing t[PC_DBG_THINGS];                      /* those on the screen first, the nearest of them first */
} pc_dbg_world;

/* ---- the copies (any thread may read) */
pc_dbg_world* pc_dbg_world_next(void);                  /* the main thread: a place to write the next one into */
void pc_dbg_world_done(void);
int  pc_dbg_world_get(pc_dbg_world* out, int back);     /* back 0 = the newest, 1 = the one before; 0 = there is none (or it is over 1 s old) */
/* the camera of the picture on the screen, when the renderer knows it (vp: row vectors, clip = v * vp) */
void pc_dbg_world_shown(const float vp[16], float tan_x, float tan_y);
int  pc_dbg_camera_from(const float vp[16], float tan_x, float tan_y, pc_dbg_camera* out);
/* the copy that belongs to the picture on the screen, with the camera to draw it by */
int  pc_dbg_world_for_picture(pc_dbg_world* out);

/* ---- choosing (the main thread, while it copies) */
typedef struct { float score; int index; } pc_dbg_pick;
/* keeps the `cap` lowest scores (a heap; n so far): returns the new n. A score that is no number is left out */
int  pc_dbg_keep(pc_dbg_pick* heap, int n, int cap, float score, int index);
void pc_dbg_keep_sort(pc_dbg_pick* heap, int n);        /* the lowest first */
float pc_dbg_score(const pc_dbg_camera* c, const float at[3], float size);     /* cm; what is not on the screen comes after everything that is */

/* ---- words */
const char* pc_dbg_tier_name(int tier);                 /* "every frame", "30 a second" ... */
const char* pc_dbg_kind_name(int kind, int many);
const char* pc_dbg_why_short(int why);
void pc_dbg_why_text(const pc_dbg_thing* t, char* out, size_t cap);     /* a sentence with the numbers in it */
void pc_dbg_drawn_text(const pc_dbg_thing* t, char* out, size_t cap);
const char* pc_dbg_body_text(int body);
void pc_dbg_by_text(int by, const void* caller, char* out, size_t cap);
extern void (*pc_dbg_code_name)(const void* code, char* out, size_t cap);       /* the window's: "the program+1A2B" for an address of code; may be NULL */
/* what is shown: a filter, and the one in the middle of the screen (index, -1 = none) */
enum { PCW_SHOW_ALL, PCW_SHOW_PEOPLE, PCW_SHOW_THINGS, PCW_SHOW_EVERY, PCW_SHOW_N };
int  pc_dbg_shown(const pc_dbg_thing* t, int filter);
int  pc_dbg_middle(const pc_dbg_world* w, int filter);
/* the largest reason of a kind's objects at every frame: index into whys, -1 = none; *n = how many */
int  pc_dbg_top_why(const pc_dbg_world* w, int kind, int skip, uint32_t* n);
void pc_dbg_report_world(pc_dbg_text* t, const pc_dbg_world* w);

#ifdef __cplusplus
}
#endif
#endif
