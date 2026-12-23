/*
 * ps3_menu_rows.h -- the settings menu's rows for another menu to show: the game's own.
 *
 * libs/video/vk_overlay_menu.inc owns every PC setting as a row (name, choices, the one in use, how to change
 * it). This is a copy of those rows in plain C, made on the overlay's thread, so a title's code can put the same
 * settings into the game's own menu (libs/game/inf2_menu.c) without knowing any of them. A new row in the F2
 * menu is in the game's menu too, with nothing to do.
 *
 * Every row is one of three things here: a choice (switches are Off / On, sliders their steps), a button, or a
 * heading. Rows the player cannot use now are left out.
 *
 * Threads: ps3_mrows_* are for any one thread; the rows are built and changed on the thread that presents.
 */
#ifndef PS3EMU_PS3_MENU_ROWS_H
#define PS3EMU_PS3_MENU_ROWS_H

#ifdef __cplusplus
extern "C" {
#endif

enum { PS3_MROW_CHOICE = 1, PS3_MROW_BUTTON = 2, PS3_MROW_HEAD = 3 };
enum { PS3_MROW_MAX_OPTS = 60 };          /* at most this many choices a row (a finer slider takes bigger steps) */

typedef struct ps3_mrow {
    char   id[64];                        /* stable: "fps", "cheat:godmode" */
    char   label[128];                    /* UTF-8 */
    int    kind;                          /* PS3_MROW_* */
    int    restart;                       /* a change applies at the next start */
    int    cur, n_opts;
    char** opts;                          /* n_opts texts */
} ps3_mrow;
typedef struct ps3_mgroup { char key[24]; char name[64]; int n; ps3_mrow* rows; } ps3_mgroup;
typedef struct ps3_mmenu {
    unsigned gen;                         /* another number for every new copy, never 0 */
    unsigned applied;                     /* the last change (ps3_mrows_set's number) it has in it */
    int n;
    ps3_mgroup* groups;
} ps3_mmenu;

void       ps3_mrows_want(void);          /* call it every frame the rows are shown: keeps the copy fresh */
unsigned   ps3_mrows_gen(void);           /* the newest copy's number; 0 = none yet (or no overlay) */
ps3_mmenu* ps3_mrows_copy(void);          /* the newest copy, the caller's own; NULL = none */
void       ps3_mrows_free(ps3_mmenu* m);

/* Change a row: a choice's number, or press a button (opt -1). Applied on the presenting thread within a
 * frame or two and saved like a change in the F2 menu. Returns the change's number.
 * An empty group and row: the F2 menu itself opens. */
unsigned   ps3_mrows_set(const char* group, const char* row, int opt);

#ifdef __cplusplus
}
#endif

#endif
