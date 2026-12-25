/* pc_guns_own.h -- which guns and bullets Cole has, which he has chosen, and what the Weapons page says about them. Plain C, no game
 * knowledge (the page: inf2_guns_page.c; the shooting: pc_guns.h).
 *
 * The words are in the weapon files (assets/guns/<name>.txt, beside the numbers of the shooting), in lines that begin with "#:", which
 * the shooting's reader takes for a remark. Saved while the game runs = seen the next time the page is built, within a second:
 *
 *   #: name   = Short Fuse
 *   #: line   = One short line of what it does.
 *   #: order  = 1            its place in the list, smallest first; no "order" line at all = not in the list
 *   #: ready  = 1            0: it is not built yet: always locked, whatever is owned
 *   #: locked = How to get it. (under the game's own "To unlock this power:")
 *
 * The files are English. With the game in Arabic the words come from the port's list (assets/lang/ar/menu.txt); one that is not in it stays.
 *
 * What he has and has chosen is one small file for each save slot, <gamedata>/guns/<slot>.txt: read when the game loads that slot,
 * written when something changes and when the game saves to another slot. The PS3 save is not touched. A thread of its own does all
 * the reading and writing; a file is written whole beside the old one and then takes its place, so there is never half of one.
 *
 *   PS3_PC_GUNS_OWN_ALL=0   only what the slot's file says is owned (default: everything that is ready) */
#ifndef PC_GUNS_OWN_H
#define PC_GUNS_OWN_H
#include "pc_guns.h"
#ifdef __cplusplus
extern "C" {
#endif
enum { PC_OWN_GUNS, PC_OWN_BULLETS };
enum { PC_OWN_MAX = 16 };                                /* of each, at most */
typedef struct { char name[64], line[240], locked[240]; int order /* -1: not listed */, ready; } pc_guns_words;

void pc_guns_own_start(void);                            /* the thread; does nothing the second time, or with PS3_PC_GUNS off */
/* Any thread. The words are copies; 0 = nothing known of it */
int  pc_guns_own_words(int kind, int i, pc_guns_words* out);
int  pc_guns_own_list(int kind, int out[PC_OWN_MAX]);    /* the listed ones in their order; returns how many */
int  pc_guns_own_used(void);                             /* he has had a gun in this save slot */
int  pc_guns_own_has(int kind, int i);                   /* 1 = owned and ready */
int  pc_guns_own_bullet_of(int gun);                     /* every gun keeps its own */
void pc_guns_own_chosen(int* gun, int* bullet);
void pc_guns_own_choose(int gun, int bullet);            /* -1 = leave (another gun: with the bullet it had). What he has not is not chosen */
int  pc_guns_own_next(int kind, int step);               /* the next owned one in the list becomes the chosen one; returns it, -1: there is no other */
void pc_guns_own_give(int kind, int i);                  /* he has it from now on (with PS3_PC_GUNS_OWN_ALL=0 the only way) */
/* cellSaveData.c: the game has loaded this slot / is saving to it (root = the "gamedata" folder's savedata) */
void pc_guns_own_slot(const char* save_root, const char* dir, int is_save);
#ifdef __cplusplus
}
#endif
#endif
