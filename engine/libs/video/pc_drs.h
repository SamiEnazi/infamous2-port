/*
 * pc_drs -- the decision half of "resolution that follows the load": which rung of the internal-size ladder
 * the next frames are drawn at. Pure C (no Vulkan, no clock): the backend (vk_drs.inc) feeds it GPU frame
 * times and applies the rung it names. Host test: tests/test_pc_drs.c.
 *
 * Sizes are the backend's "q", twelfths of the guest's 720p (12 = 720p, 18 = 1080p, 24 = 1440p).
 */
#ifndef PC_DRS_H
#define PC_DRS_H

#ifdef __cplusplus
extern "C" {
#endif

#define PC_DRS_MAX_RUNGS 6
#define PC_DRS_DOWN_N    6       /* samples a decision to go down looks at */

typedef struct pc_drs {
    int    n;                        /* rungs */
    int    q[PC_DRS_MAX_RUNGS];      /* q[0] = the player's setting, then smaller */
    int    at;                       /* the rung wanted now */
    double win[PC_DRS_DOWN_N];       /* the last GPU times at this rung, ms */
    int    n_win, i_win;
    double up_peak;                  /* the largest GPU time since up_since */
    double up_since;                 /* when the current quiet stretch began, ms; < 0 none */
    int    up_count;                 /* samples in it */
    double changed_at;               /* when `at` last changed, ms */
    double up_wait;                  /* how long a quiet stretch must be before a step up, ms */
    int    last_dir;                 /* the last change: +1 up, -1 down, 0 none */
    int    panic;                    /* consecutive frames far over the target */
    int    over;                     /* consecutive spikes ignored */
    /* counts for the log */
    unsigned downs, ups;
} pc_drs;

/* The ladder from max_q down to floor_q in `rungs` even steps (duplicates dropped). Resets the state. */
void pc_drs_init(pc_drs* d, int max_q, int floor_q, int rungs);
/* One drawn 3D frame: its GPU time, the rung it was drawn at, the frame target's period, the last frame
 * interval (0 unknown; used only when `honest_interval`: no v-sync blocking) and the time now.
 * Returns the rung to draw at from now on (also d->at). Bad numbers are ignored. */
int pc_drs_sample(pc_drs* d, double gpu_ms, int rung, double target_ms, double interval_ms, int honest_interval,
                  double now_ms);

/* The Auto quality preset's level (0 Low, 1 Medium, 2 High, 3 Ultra) from what the machine is, never from a
 * measurement: the card's own memory (MB, 0 unknown), integrated or not, physical processor cores (0
 * unknown), the display's height in pixels (0 unknown). */
int pc_auto_level(unsigned vram_mb, int integrated, int cores, int display_h);

/* ---- the screen targets' layout ----
 * A target either has its own memory per ladder step (its picture is blitted over at a change) or shares one
 * allocation with the other steps (cleared at a change: only for targets redrawn before they are read). */
#define PC_DRS_SEPARATE_MB 5632u     /* "6 GB": from this much on every target is separate */
typedef struct pc_drs_shape { unsigned gw, gh, fmt, usage; } pc_drs_shape;   /* guest pixels, so any setting */
/* the same shape as the display (guest_w x guest_h) */
int pc_drs_screen(unsigned gw, unsigned gh, unsigned guest_w, unsigned guest_h);
/* the sizes the game is expected to carry from frame to frame (work/maps/render-frame.md, 1.3) */
int pc_drs_builtin(unsigned gw, unsigned gh, int rgba8_colour);
/* `known`: found (or listed) to carry its picture; vram 0 = unknown, treated as short */
int pc_drs_separate(unsigned vram_mb, int screen, int known);
/* the rung to show: held while a shared target is still waiting for its own memory; the setting's when no 3D
 * frame is drawn (`still`), else the controller's */
int pc_drs_want(int cur, int at, int still, unsigned pending);
/* video memory all steps of the screen targets may take, and whether a step has to go */
unsigned pc_drs_budget_mb(unsigned vram_mb);
int pc_drs_over(unsigned total_mb, unsigned budget_mb, int steps);
/* the remembered marks' file. parse: the shapes read, 0 for anything that is not this version's file.
 * print: the text's length, 0 when it does not fit. */
int pc_drs_marks_parse(const char* text, pc_drs_shape* out, int max);
int pc_drs_marks_print(char* out, int cap, const pc_drs_shape* list, int n);

#ifdef __cplusplus
}
#endif

#endif
