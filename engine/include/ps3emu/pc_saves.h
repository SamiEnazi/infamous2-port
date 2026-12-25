/* pc_saves.h -- the PC save system: what a save holds, its picture, its own notes, quick save and quick load.
 *
 * The game's save stays the game's own (PARAM.SFO, STATE, ICON0.PNG: it can go back to a PS3 or RPCS3 as it is). What the
 * port adds lies beside it in the same folder, in two files the game never sees:
 *   PC.INI     name, note, favourite, lock, play time, playthrough, how it was made
 *   PC.JPG     a picture of the world at that moment
 * Every part works without the others: a save made before this has no PC.* files and shows what its STATE says.
 */
#ifndef PS3EMU_PC_SAVES_H
#define PS3EMU_PC_SAVES_H
#ifdef __cplusplus
extern "C" {
#endif

/* ---- what STATE says (libs/game/inf2_savestate.c) ---------------------------------------------------------------- */
enum { PC_SAVE_STATS_MAX = 24 };
typedef struct pc_save_stat { const char* label; double value; int kind; } pc_save_stat;   /* kind 0 = a count, 1 = metres */
typedef struct pc_save_info {
    int   ok;                           /* 1 = STATE was read to its end; everything else is 0 / -1 when not */
    float karma;                        /* now: below 0 = evil */
    float karma_max;                    /* the scale's end on that side (for a bar) */
    int   karma_rank;                   /* -3 .. 3: Infamous, Outlaw, Thug, 0, Guardian, Champion, Hero */
    int   xp, xp_total;                 /* to spend / earned in all */
    int   difficulty;                   /* 0 easy, 1 medium, 2 hard, -1 = not known */
    int   story_done, story_all;        /* -1 = not known, as below */
    int   side_done, side_all;
    int   drops, drops_all;             /* dead drops */
    int   shards, shards_all;           /* blast shards */
    int   powers, powers_all;
    float played;                       /* seconds, as the game counts them: only once a difficulty was set, so "at least"; 0 = none */
    int   n_stats;
    pc_save_stat stat[PC_SAVE_STATS_MAX];   /* the game's own counters, only those whose meaning is certain */
} pc_save_info;
/* Any thread. `state` is the file's bytes. Reads the game's own tables in guest memory when they are there. */
int pc_save_parse(const void* state, unsigned size, pc_save_info* out);
/* The running game's own values now (the same fields); 0 = no game world yet. */
int pc_save_now(pc_save_info* out);

/* ---- the picture (libs/video/vk_saveshot.inc) -------------------------------------------------------------------- */
enum { PC_SAVESHOT_W = 640, PC_SAVESHOT_H = 360 };
/* The last good picture of the world, as a JPEG: no menu, no pause screen, not black. malloc'd, the caller frees it.
 * 0 = there is none. Any thread but the draw thread; may take some milliseconds. */
int pc_saveshot_get(unsigned char** jpg, unsigned* size);
/* Another world comes (a save was loaded): from here on there is none until the new world gave one. Any thread. */
void pc_saveshot_forget(void);

/* ---- quick save / quick load (libs/game/inf2_quicksave.c) --------------------------------------------------------- */
enum { PC_QS_OK = 0, PC_QS_BUSY = 1, PC_QS_NOT_NOW = 2, PC_QS_NONE = 3, PC_QS_OFF = 4 };
/* Any thread. Asks the main thread to make the game save or load at its next safe point; the answer says whether the game
 * would allow it now (PC_QS_NOT_NOW: a cutscene, a mission that forbids it, no world). */
int  pc_quicksave(void);
int  pc_quickload(const char* dir);     /* a save folder's real name, NULL = the quick save */
int  pc_quicksave_there(void);          /* 1 = there is a quick save to go back to */
void inf2_quicksave_install(void);

/* The save layer (libs/system/cellSaveData.c): the next save / load call of the game goes to this folder and asks nothing.
 * One use, or until 10 s have passed. dir NULL = take the order back. */
void ps3_savedata_direct(int is_save, const char* dir);
/* The game begins a new game: the saves from here on are of a new playthrough, played from 0. */
void ps3_savedata_new_game(void);
/* What the next save will say about the time: 1 = of a playthrough that is known; part = 1: at least so long */
int  ps3_savedata_played(double* seconds, int* part);
/* Seconds played since the program started (libs/game/pc_playtime.c): no title, no loading, no pause */
double pc_playtime(void);
void pc_playtime_frame(void);
/* Quick saves on the disk since the program started: it has grown = the last one is done */
int  ps3_savedata_quick_count(void);
/* 1 = there is a save folder of that name with a STATE in it */
int  ps3_savedata_exists(const char* dir);
#define PC_QUICK_DIR_NUMBER 90000       /* <ID>_INFAMOUS2_90000 */

#ifdef __cplusplus
}
#endif
#endif
