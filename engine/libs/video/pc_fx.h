/* pc_fx.h -- the particle emitters on the GPU, engine side (pc/fx, track E1a; PS3_PC_FXGPU, default 1).
 *
 *   the game's main thread   libs/game/pc_fx_emitters.c decides which emitters run (the world clock) and hands their
 *                            parameters over; pc_fx.c keeps the emitters' slots and builds one packet a frame:
 *                            parameters and new particles, no particle that already lives
 *   job 203 (the order)      asks pc_fx.c where a batch is cut and writes PCR_OP_FX draws
 *   the draw thread          runs the packets in order (one dispatch each), then draws from the GPU's own counts
 *   vk_pc_fx.inc             the buffers, the dispatch, the results that come back (box, count, distances)
 * The shader and the layouts: pc_fx_gpu.h. */
#ifndef PC_FX_H
#define PC_FX_H
#include "pc_fx_gpu.h"
#ifdef __cplusplus
extern "C" {
#endif

#define PC_FX_SLOTS   1024u                       /* emitter buffers alive at once: 20 MB of state */
#define PC_FX_ROWS    (1u << 21)                  /* float4 rows a frame's vertices and records may take: 32 MB = 33,000 of the 12-corner sprites */
#define PC_FX_WORDS   (1u << 17)                  /* words a packet's data may have: 14,000 new particles */
#define PC_FX_HANDLE  0xF8000000u                 /* a vertex address from here on: packet (16 bits) << 10 | slot */
#define PC_FX_WHOLE   (FXG_EDGES + 1u)            /* a batch's parts are 0 .. here; from 0 to here = the whole emitter */

typedef struct { float at[3], half[3], size; uint32_t live; } pc_fx_box;     /* world: a box round it all, a large particle's side */
typedef struct pc_fx_packet {
    uint32_t serial, n_em, n_words, n_rows;       /* n_rows: vertices, then scratch records */
    uint32_t cap_words;
    fxg_globals g;
    uint16_t where[PC_FX_SLOTS];                  /* slot -> index in em[], 0xFFFF = not in this packet */
    fxg_em em[PC_FX_SLOTS];
    pc_fx_box box[PC_FX_SLOTS];                   /* of em[] */
    uint32_t* data;                               /* births, colliders, the fade picture */
} pc_fx_packet;

/* ---- the game's main thread (one thread; pc_fx.c) ---- */
struct pc_fx_src;
typedef struct {
    uint32_t live;                                /* particles alive */
    int      visible;                             /* in the last frame's view, or near */
    float    lo[3], hi[3];                        /* a box round all of them, in their own space */
    float    near2, far2;                         /* squared distances from the eye */
} pc_fx_view;
int      pc_fx_start(void);                       /* all memory, once, before play. 0 = none: every emitter on the CPU */
/* may a new emitter with this sprite shape go to the GPU? 0 = yes; else the first thing that is in the way */
enum { PC_FX_YES, PC_FX_NO_MEMORY, PC_FX_NO_PASS, PC_FX_NO_CORNERS, PC_FX_NO_VIEW, PC_FX_NO_LISTS };
int      pc_fx_why(uint32_t shape);
uint32_t pc_fx_room(void);                        /* new particles the open packet still has room for */
uint32_t pc_fx_slots_free(void);
/* a sprite shape's corners, 4 floats each. 1 = taken; 0 = not numbers a sprite could have (or not there yet) */
int      pc_fx_corners(uint32_t shape, const float* corner, uint32_t per);
extern float g_pc_fx_near;    /* 0: as the game has it. Up to 1: what glows at arm's length is dimmer by so much (its flashes are made for an eye 5 m away) */
extern int g_pc_fx_reach;     /* 1: with that, nothing of it at all within his arms' reach (his hands are at work there, with their own current) */
int      pc_fx_frame(const uint8_t* S, const uint8_t* picture);   /* a frame begins: job 201's first 0x140 bytes; the fade
                                                   * picture (0x2400 bytes, or NULL). 0 = they are no view: the last stays, the time goes on */
int      pc_fx_slot_new(void);                    /* -1 = all taken */
void     pc_fx_slot_free(int slot);
uint32_t pc_fx_handle(int slot);                  /* what stands for its vertices in this frame */
int      pc_fx_update(int slot, const struct pc_fx_src* in, uint32_t shape);   /* its turn: parameters and new particles.
                                                   * How many were born; -1 = nothing taken over (the last parameters stay) */
int      pc_fx_place(int slot, const float lm[3][4]);   /* its space -> the world alone, for an emitter that is out of turn */
void     pc_fx_look(int slot, pc_fx_view* v);
const double* pc_fx_origin(int slot);             /* where its positions are counted from; set by the first pc_fx_update */
int      pc_fx_publish(void);                     /* the frame's packet to the draw thread. 0 = kept back, it goes on filling */

/* ---- job 203, any worker ---- */
/* the parts of a batch from `start` on, until one lies wholly nearer than `next` (squared): that part, its farthest possible
 * squared distance in *dist. PC_FX_WHOLE = none. *start may be moved to PC_FX_WHOLE: not in the packet, nothing to draw. */
uint32_t pc_fx_cut(uint32_t handle, uint32_t start, float next, float* dist);
int      pc_fx_there(uint32_t handle);            /* it is in its frame's packet */
/* the squared distances it lies between, on the lines all emitters share: what the order goes by. 0 = not in the packet */
int      pc_fx_range(uint32_t handle, float* far2, float* near2);
void     pc_fx_refused(void);                     /* the draw list was not taken: this frame's emitters are missing */

/* ---- the draw thread ---- */
const pc_fx_packet* pc_fx_next(uint32_t handle);  /* the next packet to run for a draw of `handle` (0 = the frame is over: only
                                                   * those nobody will ask for), NULL = none */
/* (PS3_PC_FX_HIT) the picture's camera and depth for the packets to come: the draw thread at the scene's depth clear and before a packet */
typedef struct { float eye[3], right[3], up[3], ahead[3], tan[2], near_; uint32_t depth, w, h; int ok; } pc_fx_scene;
extern pc_fx_scene g_pc_fx_scene;
int      pc_fx_hit_on(void);
int      pc_fx_fluid_on(void);                    /* (PS3_PC_FX_FLUID, with realistic smoke) the air is a fluid: pc_fx_fluid.h */
int      pc_fx_current(uint32_t handle);          /* the last packet run is this handle's: its vertices are the ones there */

/* ---- the backend's side (rsx_vulkan_backend.c, vk_pc_fx.inc) ---- */
int  pc_fx_gpu_ready(void);                       /* 1 = the compute pass is there; 0 = not (yet): every emitter on the CPU */
void pc_fx_gpu_set(int ready);
void pc_fx_packet_done(uint32_t serial);          /* the packet's memory is not read any more */
void pc_fx_results(const uint32_t* rb, uint32_t n);   /* n x FXG_RB_WORDS from the GPU */
/* what became of the packets and the draws, counted where it happens (any thread) */
enum { PC_FX_RAN, PC_FX_LOST, PC_FX_DREW, PC_FX_MISSED, PC_FX_EARLY, PC_FX_NOTES };   /* packets run, packets lost, draws, draws whose
                                                   * vertices were not the last packet's, emitters job 203 asked for with no such packet yet */
void pc_fx_note(int what);

typedef struct {
    uint64_t packets, kept_back, emitters, hidden, updates, births, births_more, births_lost, declined, crowded, results, results_lost, stale;
    uint64_t cleaned, bad_view, bad_results;      /* numbers that were no numbers or out of bounds, put right on the way */
    uint64_t checked, check_bad;                  /* PS3_PC_FXGPU_CHECK */
    uint64_t taken, taken_particles;              /* emitters that came from the CPU with living particles, and those */
    uint64_t note[PC_FX_NOTES];
    uint64_t hits;                                /* PS3_PC_FX_HIT: particles that met something */
} pc_fx_stats;
void pc_fx_stats_get(pc_fx_stats* out);
#ifdef __cplusplus
}
#endif
#endif
