/* pc_bench.h -- the benchmark: a fixed tour of the city that draws the same frames on every PC.
 *
 * Five places, each with a camera on a fixed path. While it runs the game's clock moves exactly 1/60 s a frame, so every PC
 * works through the same frames and a slow one just takes longer. The result says how much work a frame was (pc_stats.h) and
 * how fast this PC did it.
 *
 * Who calls what:
 *   the F2 menu, PS3_BENCH=1   pc_bench_ask, pc_bench_stop, then pc_bench_ready + pc_bench_take (libs/video/vk_overlay_bench.inc)
 *   the game's thread          pc_bench_tick once a world frame from Cole's update, pc_bench_camera after a camera's frame
 *                              (cheats/cheats.cpp: it does what pc_bench_out says), pc_bench_clock once a main loop pass,
 *                              pc_bench_frame_start right before the clock's tick (libs/game/inf2_rthread.c)
 *   the draw thread            a frame function of pc_stats (times, counts), pc_bench_gpu_ms
 * During a station nothing here allocates, waits or writes a file.
 *
 * What stays the PC's own: how fast the city is read from the disk, and the settings the player picked (they are in the result).
 */
#ifndef PC_BENCH_H
#define PC_BENCH_H
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { PCB_STATIONS = 5, PCB_STATIONS_MAX = 24, PCB_KEYS = 12, PCB_WORK_MAX = 48, PCB_INFO_MAX = 40, PCB_RUNS = 5 };
enum { PCB_LIMIT_CPU, PCB_LIMIT_GPU, PCB_LIMIT_SCREEN, PCB_LIMIT_UNKNOWN };

/* ---- the tour (the table is at the top of pc_bench.c) ---- */
typedef struct pcb_key { float t, eye[3], at[3]; } pcb_key;     /* seconds into the station; world units are about 1 cm, z is up */
typedef struct pcb_station {
    char  name[28], says[64];
    float settle, length;                                       /* seconds of game time: before the measuring, and measured */
    float cole[3], face;                                        /* where Cole stands and which way he looks (radians) */
    int   carry;                                                /* Cole goes with the camera (the city loads around him) */
    int   pad;                                                  /* PCB_PAD_*: what he does */
    float ahead;                                                /* > 0: the camera looks along its own path, this many seconds ahead */
    int   nkeys;
    pcb_key key[PCB_KEYS];
} pcb_station;
enum { PCB_PAD_NONE, PCB_PAD_FIGHT, PCB_PAD_CARS };
const pcb_station* pc_bench_tour(int i);                        /* NULL past the last */
int pc_bench_count(void);                                       /* stations of the tour: PCB_STATIONS, or a picture tour's own */
uint32_t pc_bench_tour_id(void);                                /* the same number = the same tour */
int  pc_bench_tour_text(char* out, size_t cap);                 /* the table as a file (tour.ini) */
int  pc_bench_tour_parse(const char* text, const char** why);   /* 1 = taken; 0 = left as it was, *why says what is wrong */
void pc_bench_path(const pcb_station* s, float t, float eye[3], float at[3]);

/* ---- asking ---- */
void        pc_bench_ask(int script);                           /* script: wait for the game to be ready instead of refusing */
void        pc_bench_stop(const char* why);                     /* `why`: a string that stays (a literal) */
int         pc_bench_active(void);                              /* 1 from the first station until Cole is back, and while a guest plays */
int         pc_bench_clock_held(void);                          /* 1 = a frame is 1/60 s of game time, however long it takes (the game's thread) */
int         pc_bench_waiting(void);                             /* asked for, not started */
void        pc_bench_shots(int on);                             /* pictures: the tour stands still at every 2.5 s of a station ... */
int         pc_bench_shot_due(int* station, int* n);            /* ... and this says once that a picture is to be taken there */
int         pc_bench_shot_flip(void);                           /* pc_bench_shots(2): 1 = the second half of the moment, a live switch is the other way round */
int         pc_bench_station(int* measuring, float* part);      /* 0.., -1 = none; how far through the whole tour, 0..1 */
const char* pc_bench_message(void);                             /* the last refusal or stop, "" = none */

/* ---- the game's thread ---- */
typedef struct pc_bench_in {                                    /* what the game says this world frame */
    int   scripted, gameplay, mission, held, down, saving;      /* Cole switched off; a player's camera; ...; on a pole, in a car; dead */
    int   camera_ok;                                            /* the camera can be driven in this build */
    int   streaming;                                            /* the city loader still has requests */
    float pos[3];                                               /* Cole's place */
    float dt;                                                   /* the clock's step, seconds */
    float day;                                                  /* the game's time of day (0 = not known): only written down */
} pc_bench_in;
typedef struct pc_bench_out {                                   /* what to do now, in this order */
    int   keep;                                                 /* remember Cole's place, health, energy, karma, XP, the cheats */
    int   seed;                                                 /* set the random numbers to `seed_value` */
    uint32_t seed_value;
    int   place;                                                /* put Cole at pos, facing yaw */
    int   turn;                                                 /* ... and the player's camera the same way */
    float pos[3], yaw;
    int   restore;                                              /* put back everything `keep` took; once, always last */
} pc_bench_out;
const char* pc_bench_refusal(const pc_bench_in* in);            /* why it cannot start now, NULL = it can */
void     pc_bench_tick(const pc_bench_in* in, pc_bench_out* out);
int      pc_bench_camera(float eye[3], float at[3], float* fov, int* cut);     /* 0 = the camera is the game's */
void     pc_bench_clock(void);                                  /* once a main loop pass: the next frame is 1/60 s, or the game's own */
int      pc_bench_frame_start(unsigned long long now);          /* right before the game's clock tick, with the timebase: 1 = the frame's length is the benchmark's */
uint32_t pc_bench_pad(void);                                    /* buttons (cellPad's bits) | right stick x << 16 */
uint32_t pc_bench_sticks(void);                                 /* left x | left y << 8 | right x << 16 | right y << 24, 128 = middle */
/* a guest (pc_fpslab.h) holds the clock, the pad and the saves instead of the tour: once a world frame, the next frame's length and
 * what is pressed in it. The answer: why it has to stop (pc_bench_stop was called), NULL = go on. Without a call: over in 20 s. */
const char* pc_bench_guest(int on, float step, uint32_t buttons, uint32_t sticks);
void     pc_bench_guest_real(int on);                           /* 1 = its frames take as long as they say: one of 1/60 s, 1/60 s by the wall clock */
double   pc_bench_beat(void);                                   /* that length in seconds; 0 = nothing is waited for (libs/game/inf2_rthread.c asks before each frame) */
void     pc_bench_guest_saves(int held);                        /* 1 = no save reaches the disk, also before and after */

/* ---- the draw thread, the saves ---- */
void pc_bench_gpu_ms(double ms);
int  pc_bench_save_blocked(void);                               /* 1 = this save must not reach the disk (and is counted) */

/* ---- the result (any thread once ready) ---- */
typedef struct pcb_part {                                       /* one station, or all of them */
    char  name[28];
    int   frames, limit;
    float seconds, fps, low1, freeze_ms, cpu_ms, gpu_ms, wait_ms;    /* gpu_ms < 0: this card gives no times */
    float loading;                                              /* percent of the frames with city loads still waiting: high = the disk was behind */
    float work[PCB_WORK_MAX];                                   /* a frame; the rows of pc_bench_work; < 0 = not counted */
} pcb_part;
typedef struct pcb_info { char key[32], value[64]; } pcb_info;
typedef struct pcb_run {
    char     when[20];                                          /* 2026-12-22 14:03 */
    uint32_t tour;
    int      fixed_step, saves_held, nparts, ninfo;
    pcb_part part[PCB_STATIONS + 1];                            /* the last one is the total */
    pcb_info info[PCB_INFO_MAX];                                /* the port, the PC, the settings */
} pcb_run;
int  pc_bench_ready(void);                                      /* a finished tour waits to be taken */
void pc_bench_take(pcb_run* out);
const char* pc_bench_work(int i, const char** key, int* main);  /* the label of a row of work, NULL past the last; main: on the page */
const char* pc_bench_limit_name(int limit);
void pc_bench_info(pcb_run* r, const char* key, const char* value);
const char* pc_bench_info_get(const pcb_run* r, const char* key);
int  pc_bench_json(const pcb_run* r, char* out, size_t cap);    /* the length, 0 = it does not fit */
int  pc_bench_json_read(const char* text, pcb_run* out);        /* 1 = a result of ours */
int  pc_bench_text(const pcb_run* r, char* out, size_t cap);
/* what differs from `was` to `now`, one per line: counts first, then settings, then speeds */
int  pc_bench_changes(const pcb_run* was, const pcb_run* now, int part, char* out, size_t cap);

/* the sums, for the tests */
float pcb_low1(const float* ms, int n);                         /* the slowest 1% of the frames, as fps */
int   pcb_limit(float frame_ms, float cpu_ms, float gpu_ms, float wait_ms, float target_ms);

#ifdef __cplusplus
}
#endif
#endif
