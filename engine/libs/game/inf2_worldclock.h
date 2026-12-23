/* inf2_worldclock.h -- the world clock (work/maps/pc-game-blueprint.md, P1): every object of the world is updated at its
 * own rate, the screen is drawn at the screen's rate. Shared interface: implemented by inf2_worldclock.c (track W1),
 * called by the schedulers, the native systems and the renderer's blending (track W2).
 *
 * The PS3 ran every update 30 times a second. Here an object belongs to a tier; when it is due it runs with the game time
 * since ITS last run as the frame length, and drawing blends its last two states.
 *
 * The key of an object is its entity's guest address (a tick list's item is entity + 0xA0), everywhere.
 *
 * Within one drawn frame wc_due gives the same answer and the same dt however often, and by whomever, it is asked; the turn is
 * used up when the next frame begins. So whoever asks and is told 1 updates the object in that frame. To only know, use
 * wc_peek. A skipped update must not lose an event: something that happens to an object calls wc_promote.
 * While the game's world clock stands (a pause) everything is due with dt 0, as in the game, and no turn is used.
 *
 * What hangs together is updated together: the scheduler names one object of a tree its lead (wc_lead) when its trees change.
 * Every question about a member and every promotion of one is then about its lead: wc_due, wc_peek, wc_tier, wc_alpha, wc_promote.
 * wc_serial of a member goes up with its lead's updates and is its own number: it never goes back when the member changes trees.
 *
 * wc_enter replaces the frame length of the game's three clocks (0xA2C500 +8, +0x18, +0x28); the ticks (+4, +0x14, +0x24: "now"),
 * the real length +0 and the scales stay. Lengths copied for many objects at once (the effects manager, the controllers' and
 * the traffic's job descriptors) are the caller's to set. Inside another object's time it puts its own on and wc_leave gives
 * the outer one back, 8 deep; deeper ones keep the outer's (logged once). dt 0 or not a number = the frame's own length.
 *
 * Threads: wc_frame, wc_due, wc_peek, wc_enter, wc_leave, wc_promote, wc_lead and wc_forget belong to the main thread. wc_alpha,
 * wc_serial and wc_tier may be called from any: elsewhere they read a table that is published once per drawn frame, no locks.
 */
#ifndef INF2_WORLDCLOCK_H
#define INF2_WORLDCLOCK_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    WC_EVERY_FRAME = 0,     /* Cole, camera, projectiles, fighting / targeted / carried / scripted, near; all in a cutscene */
    WC_WORLD       = 1,     /* in view: 30 Hz, the PS3's own rate */
    WC_FAR         = 2,     /* in view but small on screen: 15 Hz */
    WC_HIDDEN      = 3      /* out of view and not near: 7.5 Hz. (Rates: the nearest whole number of drawn frames) */
} wc_tier_t;

int   wc_on(void);                              /* PS3_PC_WORLDCLOCK (default 1); 0: wc_due is always 1, wc_alpha 1 */
void  wc_frame(void);                           /* a new drawn frame, after the game's clock moved (0x89610). Optional: the
                                                 * other calls see the clock move by themselves; twice in a frame does nothing */

int   wc_tier(uint32_t obj);                    /* the object's tier in this frame (obj = its guest address) */
int   wc_due(uint32_t obj, float* dt);          /* 1 = update it now; *dt = game seconds since its last update (0..0.25) */
int   wc_peek(uint32_t obj);                    /* the same answer, without taking the turn */
int   wc_turn(uint32_t obj);                    /* as wc_peek, from the clock's own tables alone: nothing of the object is read. For a scheduler
                                                 * that sees by itself when an address is used again. A no holds all frame, as wc_due's */
void  wc_enter(float dt);                       /* until wc_leave the game clock's frame length reads dt; may nest */
void  wc_leave(void);
int   wc_active(void);                          /* 1 = between the two (main thread) */

void  wc_promote(uint32_t obj, float seconds);  /* every frame for this long: it was hit, is aimed at, has a script event */
void  wc_steady(uint32_t obj, float seconds);   /* not below WC_WORLD for this long. 30 Hz is the PS3's rate for everything, so it is
                                                 * enough for whatever cannot be told calm: a script's, a state nobody knows */
void  wc_lead(uint32_t obj, uint32_t lead);     /* from now on obj is updated with lead (whose own lead does not count); 0 = by itself */
/* Who draws objects between their last two updates: 1 = it does so now. Asked once a drawn frame, on the main thread, where the
 * tiers are decided. rigid: any object (pc_blend.c); skinned: one with a skin and joints (pc_skin.c). Without the first every
 * object stays at every frame, without the second every tree with a skinned object in it: they would be seen to step.
 * NULL, or never told = 0. */
void  wc_blending(int (*rigid)(void), int (*skinned)(void));
/* Main thread: the objects on the clock (and who is updated with them) at this moment, at most cap; returns how many. held = 1: only
 * those below every frame. The drawing goes through them at the start of the scene walk: most of the crowd is drawn by the
 * jobs from lists, no function on the main thread sees them one by one. */
uint32_t wc_objects(uint32_t* keys, uint32_t cap, int held);
void  wc_forget(uint32_t obj);                  /* the object died or its address is reused */
int   wc_class(uint32_t vtable);                /* main thread: the game's class id behind a vtable, -1 = not known */

/* [debug] Why is it at its tier? For the debug tool (F4), main thread, only reads the clock's own tables: no turn is taken and
 * nobody is put on the clock. */
enum { WC_WHY_OFF, WC_WHY_NOT_ON_IT, WC_WHY_PAUSED,     /* no world clock; the clock does not know it: every frame; the game's clock stands */
       WC_WHY_SCENE, WC_WHY_EVENT, WC_WHY_RIDDEN,       /* a scene or a menu; something happened to it (by, left); Cole is on it */
       WC_WHY_STORY, WC_WHY_NO_PLACE, WC_WHY_KIND,      /* a story character; its place is no number; its kind always runs every frame */
       WC_WHY_NO_BLEND, WC_WHY_NO_SKIN_BLEND,           /* nothing is drawn between two updates now; nothing with a skin is */
       WC_WHY_DRIVING, WC_WHY_TARGET, WC_WHY_FIGHT,     /* a car that is not the traffic's and drives; it fights Cole; a fighter within 60 m */
       WC_WHY_NEAR, WC_WHY_ON_PARENT, WC_WHY_PARENT_UNKNOWN,    /* near, big on the screen or aimed at; as what it hangs on; that is not on the clock */
       WC_WHY_GOING_DOWN, WC_WHY_STEADY,                /* on its way to a slower tier (left); somebody wants it at 30 Hz at least (left) */
       WC_WHY_KEPT_WORLD, WC_WHY_IN_VIEW, WC_WHY_FAR, WC_WHY_OUT_OF_VIEW };   /* its kind is never slower than the PS3; by its place */
enum { WC_BY_NOBODY = -1, WC_BY_CALL = -2, WC_BY_HEALTH = -3 };         /* else the number of the game's event */
typedef struct {
    int why, tier;
    int by;                                     /* WC_WHY_EVENT: who asked */
    const void* caller;                         /* WC_BY_CALL: the code that called wc_promote */
    float left;                                 /* seconds the reason still holds, 0 = nothing runs out */
    float since;                                /* seconds since its last update */
    uint32_t every;                             /* drawn frames from one update to the next */
    uint32_t lead;                              /* updated together with this one, 0 = by itself */
    uint32_t vtable;
    float at[3], radius, speed;                 /* cm, cm/s */
} wc_why_t;
int   wc_explain(uint32_t obj, wc_why_t* out);  /* 1 = the clock knows it */

float wc_alpha(uint32_t obj);                   /* 0..1: where this drawn frame lies between its last two updates */
uint32_t wc_serial(uint32_t obj);               /* counts its updates: a new number = a new state to blend towards; 0 = not on the clock */

void  inf2_worldclock_install(void);            /* the event hook and the start-up line (called by inf2_farwork.c's install) */

#ifdef __cplusplus
}
#endif
#endif
