/* pc_debug.h -- the debug tool (F4): what it keeps for itself. The counters and switches are pc_stats.h's; the window is
 * libs/video/vk_overlay_debug.inc; the objects of the world are libs/game/inf2_debug_world.c's.
 *
 * Closed, the tool is one test of g_pc_debug_on a frame. Nothing here allocates or waits; the presenting thread writes one
 * record a frame into a ring, the window reads it (the last PC_DBG_WINDOW are always whole: the ring is twice as long). */
#ifndef PC_DEBUG_H
#define PC_DEBUG_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

extern volatile int g_pc_debug_on;                      /* 0 closed; bit 0: the window is open, bit 1: frames are watched while it is closed */

/* ---- one drawn frame ------------------------------------------------------------------------------------------------ */
typedef struct {
    double   t;                                         /* seconds, when it was shown */
    float    ms;                                        /* since the frame before */
    float    main_ms;                                   /* the game's own work on its main thread */
    float    draw_ms;                                   /* the draw thread at work (0 = not known) */
    float    gpu_ms;                                    /* the graphics card at work (0 = not measured) */
    float    gpu_wait_ms, cap_ms, screen_ms;            /* the draw thread waited for: the graphics card, the frame cap, the screen */
    float    pipe_ms, shader_ms, pipe_wait_ms, tex_ms, read_ms, slice_ms;     /* slice: the game's loader on the main thread */
    float    tex_mb, read_mb;
    uint32_t draws, pipes, shaders, pipe_waits, tex, reads, allocs;
} pc_dbg_frame;
enum { PC_DBG_WINDOW = 128, PC_DBG_RING = 256 };

void pc_dbg_reset(void);                                /* the tool opens: what was before is not a frame time */
void pc_dbg_frame_done(const pc_dbg_frame* f);          /* once a presented frame, after pc_stats_frame, on its thread */
int  pc_dbg_frames(pc_dbg_frame* out, int cap);         /* any thread: the last ones, oldest first */

/* ---- what limits the frame ------------------------------------------------------------------------------------------- */
enum { PC_LIM_UNKNOWN, PC_LIM_MAIN, PC_LIM_DRAW, PC_LIM_GPU, PC_LIM_SCREEN, PC_LIM_CAP, PC_LIM_NONE };
typedef struct { int what; float ms, main_ms, draw_ms, gpu_ms, gpu_wait_ms, cap_ms, screen_ms; } pc_dbg_limit;      /* averages */
void        pc_dbg_limits(const pc_dbg_frame* f, int n, pc_dbg_limit* out);
const char* pc_dbg_limit_name(int what);                /* "The main thread" ... */
const char* pc_dbg_limit_help(int what);                /* a sentence */

/* ---- the freezes ------------------------------------------------------------------------------------------------------ */
enum { PC_DBG_FREEZES = 32, PC_DBG_JUMPS = 6 };
#define PC_DBG_FREEZE_MS 50.0f                          /* longer than this, and than PC_DBG_FREEZE_X times the running median */
#define PC_DBG_FREEZE_X  2.5f
typedef struct {
    uint32_t number;                                    /* 1 = the first since the start */
    float    usual_ms;                                  /* the running median before it */
    int64_t  clock;                                     /* time() */
    pc_dbg_frame f;
    int      njumps;
    struct { int row; float now, usual; } jump[PC_DBG_JUMPS];       /* pc_stats rows far above their average in that frame */
} pc_dbg_freeze;
int  pc_dbg_freezes(pc_dbg_freeze* out, int cap);       /* any thread: newest first */
void pc_dbg_freezes_clear(void);
/* what was going on, in words; 0-based lines until it returns 0 */
int  pc_dbg_freeze_line(const pc_dbg_freeze* z, int line, char* out, size_t cap);

/* ---- a point and a box on the screen ---------------------------------------------------------------------------------
 * The camera as the game keeps it: where it is, three axes of length 1 (right, up, ahead), the tangents of half the view.
 * Out: 0..1 from the top left corner; depth in the world's unit. */
typedef struct { float eye[3], right[3], up[3], ahead[3], tan_x, tan_y; int ok; } pc_dbg_camera;
int pc_dbg_camera_ok(const pc_dbg_camera* c);           /* every number is one, the axes have length 1 */
int pc_dbg_point(const pc_dbg_camera* c, const float p[3], float* x, float* y, float* depth);  /* 0 = behind the camera or no number */
/* the box around a sphere; 0 = nothing of it is on the screen. The rectangle is cut to -0.5..1.5 */
int pc_dbg_box(const pc_dbg_camera* c, const float p[3], float half_width, float below, float above, float rect[4], float* depth);

/* ---- the game's time (libs/game/inf2_debug_time.c) --------------------------------------------------------------------
 * The window asks, the main thread does it at the end of its frame. Closing the tool asks for NORMAL. */
enum { PC_TIME_NORMAL, PC_TIME_QUARTER, PC_TIME_STOP, PC_TIME_NOT_KNOWN };
extern volatile int g_pc_debug_time;                    /* asked for */
extern volatile int g_pc_debug_time_steps;              /* single frames still to run while it stands */
extern volatile int g_pc_debug_time_now;                /* what the main thread did; NOT_KNOWN: the clock is not as expected, nothing was done */
void inf2_debug_time_frame(void);                       /* main thread, only while asked != now or asked != NORMAL */

/* ---- the report ---------------------------------------------------------------------------------------------------------
 * Text into a buffer that is always closed. Afterwards pc_dbg_scrub takes out what names the player or the PC. */
typedef struct { char* p; size_t cap, n; } pc_dbg_text;
void pc_dbg_put(pc_dbg_text* t, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
void pc_dbg_report_limits(pc_dbg_text* t);
void pc_dbg_report_stats(pc_dbg_text* t);
void pc_dbg_report_switches(pc_dbg_text* t);
void pc_dbg_report_freezes(pc_dbg_text* t);
/* every `what` (whatever its case; \\ and / are the same) becomes `with`, whole; shorter than 3 letters is left alone. Returns how many */
int  pc_dbg_scrub(char* text, const char* what, const char* with);

#ifdef __cplusplus
}
#endif
#endif
