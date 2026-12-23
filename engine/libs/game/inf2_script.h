/*
 * inf2_script.h -- the script API for mods, the part that does not know the script language (docs/SCRIPTING.md).
 *
 * Three sides meet here, each behind a plain C table:
 *   the game      (cheats/cheats.cpp)   inf2_script_game: reads and changes Cole through the game's own functions, and reports
 *                                       what its hooks see (inf2_script_on_*)
 *   the host      (inf2_script.c)       the event queue, the API's functions with their argument checks and limits, loading,
 *                                       switching one bad script off
 *   the language  (inf2_script_lua.c)   inf2_script_lang: Lua 5.4, when its source is in engine/third_party/lua; the
 *                                       self-test (inf2_script_test.c) is a second one, in C
 *
 * Everything a script does happens in inf2_script_tick(), on the guest's main thread right after the game's own update of
 * Cole: no game function is half way through there, so the API may call the game. A hook never runs a script: it queues
 * an event, and the script gets it at the next tick.
 *
 * No script on: g_inf2_script_mask is 0, the extra hooks are not set, and a frame costs one call and two compares.
 */
#ifndef INF2_SCRIPT_H
#define INF2_SCRIPT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define INF2_SCRIPT_API 1             /* the number scripts read as api_version */

/* ---- events ------------------------------------------------------------------------------------------- */
enum {
    INF2_EV_TICK, INF2_EV_SPAWNED, INF2_EV_DIED, INF2_EV_DAMAGED, INF2_EV_HEALED, INF2_EV_HIT, INF2_EV_DEFEATED,
    INF2_EV_JUMPED, INF2_EV_LANDED, INF2_EV_POWER_USED, INF2_EV_KARMA, INF2_EV_XP, INF2_EV_POWER,
    INF2_EV_ENERGY, INF2_EV_MISSION_STARTED, INF2_EV_MISSION_FINISHED, INF2_EV_MISSION_FAILED, INF2_EV_CHECKPOINT,
    INF2_EV_PICKUP,
    INF2_EV_COUNT
};
#define INF2_EVM(e) (1u << (e))
#define INF2_EV_FIELDS 6
typedef struct { const char* name; char kind; } inf2_ev_field;                /* kind: 'n' number, 'b' true/false */
typedef struct { const char* name; inf2_ev_field f[INF2_EV_FIELDS]; } inf2_ev_desc;
extern const inf2_ev_desc inf2_ev_descs[INF2_EV_COUNT];
typedef struct { int type; double v[INF2_EV_FIELDS]; } inf2_event;

extern volatile uint32_t g_inf2_script_mask;                                  /* the events some script listens to */

/* ---- values and functions ------------------------------------------------------------------------------ */
typedef struct { char t; double n; const char* s; } inf2_val;                 /* t: 'n' number, 'b' true/false (n), 's' text, 0 nil */
#define INF2_MAX_ARGS 6
#define INF2_MAX_RESULTS 4
typedef struct inf2_script inf2_script;                                       /* one running script file */
typedef struct {
    const char* table;                /* "player", "game", "pad" */
    const char* name;
    const char* args;                 /* n number, i whole number, b true/false, s text; after ? optional */
    int heavy;                        /* runs a game function: at most INF2_HEAVY_PER_FRAME of these a frame and script */
    int (*fn)(inf2_script* s, const inf2_val* a, int na, inf2_val* r, char* err, size_t cap);
} inf2_fn_desc;
#define INF2_HEAVY_PER_FRAME 32
int inf2_script_fn_count(void);
const inf2_fn_desc* inf2_script_fn(int i);
int inf2_script_fn_find(const char* table, const char* name);                 /* -1 = none */
/* Check the arguments and run function i: the number of results in r, or -1 with the reason in err (the script's mistake:
 * the language raises it as an error at the script's line). A call the game refuses is no error: false and the reason. */
int inf2_script_call(inf2_script* s, int i, const inf2_val* a, int na, inf2_val* r, char* err, size_t cap);

/* ---- the game's side (cheats.cpp) ---------------------------------------------------------------------- */
typedef struct {
    uint32_t (*player)(void);                                /* Cole's character, 0 = none */
    void (*health)(float* cur, float* max);
    void (*energy)(float* cur, float* max);
    void (*set_health)(float v);
    void (*set_energy)(float v);
    int  (*position)(float p[3], float* facing);             /* 1 = free, 0 = holding on to something (p is valid) */
    void (*velocity)(float v[3]);
    int  (*grounded)(void);                                  /* Cole stands on something */
    int  (*in_mission)(void);
    const char* (*place)(const float p[3], const float* facing);   /* NULL = done, else why not */
    float (*karma)(void);
    const char* (*karma_rank)(void);
    void (*add_karma)(float d);
    void (*xp)(uint32_t* available, uint32_t* earned);
    void (*add_xp)(int n);
    int  (*power)(int id);                                   /* 1 owned, 0 not, -1 no such power */
    const char* (*set_power)(int id, int on);                /* NULL = done, else why not */
    uint32_t (*pad)(void);                                   /* the held buttons, INF2_PAD_* */
    void (*message)(const char* text, double secs);
    void (*want)(uint32_t mask);                             /* the mask changed: set the hooks it needs */
} inf2_script_game;
void inf2_script_set_game(const inf2_script_game* g);

enum { INF2_PAD_UP = 1, INF2_PAD_DOWN = 2, INF2_PAD_LEFT = 4, INF2_PAD_RIGHT = 8, INF2_PAD_CROSS = 16, INF2_PAD_CIRCLE = 32,
       INF2_PAD_SQUARE = 64, INF2_PAD_TRIANGLE = 128, INF2_PAD_L1 = 256, INF2_PAD_R1 = 512, INF2_PAD_L2 = 1024,
       INF2_PAD_R2 = 2048, INF2_PAD_L3 = 4096, INF2_PAD_R3 = 8192 };

int  inf2_script_wanted(void);                               /* once a frame: 1 = call inf2_script_tick */
void inf2_script_tick(void);                                 /* the safe point: after Cole's own update */
void inf2_script_hold(void);                                 /* instead of the tick, while Cole is not the player's (the benchmark): what happens is forgotten */
/* from the hooks (they only queue or note; any guest thread) */
void inf2_script_on_health(float before, float after);       /* Cole's */
void inf2_script_post(const inf2_event* e);                  /* any other event; dropped when no script listens */
void inf2_script_on_died(void);                              /* the game says Cole died */

/* ---- the language's side ------------------------------------------------------------------------------- */
typedef struct {
    const char* name;
    void* (*compile)(inf2_script* s, const char* file, const char* text, size_t n, char* err, size_t cap);  /* the loader's thread: no game calls */
    int   (*start)(void* inst, char* err, size_t cap);       /* main thread: run the file; 0 = failed */
    int   (*event)(void* inst, const inf2_event* e, char* err, size_t cap);   /* 0 = failed */
    void  (*close)(void* inst);
} inf2_script_lang;
const inf2_script_lang* inf2_script_lua(void);               /* NULL: built without Lua's source */
void inf2_script_listen(inf2_script* s, int ev);             /* the script has a handler for ev (compile/start/event) */
const char* inf2_script_mod(const inf2_script* s);
void inf2_script_log(inf2_script* s, const char* text);      /* one line in the game's log, at most 20 a second */

/* ---- built-in scripts (the self-test) ------------------------------------------------------------------- */
int  inf2_script_add_builtin(const inf2_script_lang* lang, const char* mod, const char* file);   /* before the first tick */
int  inf2_script_running(const char* mod);                   /* how many scripts of that mod run now */
void inf2_script_selftest_init(void);                        /* PS3_SCRIPT_SELFTEST */

#ifdef __cplusplus
}
#endif
#endif
