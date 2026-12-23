/* wws_njob.h -- native job modules (Track B2): a C function on guest memory in place of a lifted SPU job.
 *
 * The native job runner (wws_runner.c, Track B1) claims a job, stages it into a host SPU context and runs the
 * lifted job module there (wws_native_run). A NATIVE job module skips all of that: the runner decodes the
 * job's descriptor (its UseBuffer commands name the inputs in main memory, ReqDepDec its dependency cells,
 * RunJob its parameters) and calls the module's C function, which reads its inputs straight from guest memory
 * (big-endian), computes, and writes its outputs straight to guest memory through the services below (the
 * same PUT / atomic semantics the MFC gives the lifted job). No local store, no DMA, no SPU channels.
 *
 * Contract of run(): return 1 = the job is done, every output written; 0 = declined, NOTHING written (the
 * runner then runs the lifted job, which is always correct). A module therefore computes first and writes last.
 *
 * The same run() is checked bit for bit against the job recordings (spu_jobrec.c, PS3_JOBREPLAY: the "native
 * pass" builds the wws_njob from a recording's start state and serves read/put/atomic_add from the recording),
 * and live against the lifted job (PS3_NATIVE_CULL=2: capture, run lifted, verify()).
 *
 * Switches (wws_njob.c): PS3_NATIVE_CULL=0|1|2|<modules>  (default 1 = every registered native module;
 *   "210,208" = only those; 2 = verify mode: the native runs in capture mode, then the lifted job runs and its
 *   outputs are compared with the capture; every job's outputs are the lifted ones). Only with the runner
 *   (PS3_NATIVE_JOBS=1): SPURS-run jobs are never replaced.
 *   PS3_NATIVE_CULL_STATS=0|1 (default 1): a line per 10 s per module: jobs/s, us per job, fallbacks by reason.
 */
#ifndef WWS_NJOB_H
#define WWS_NJOB_H

#include <stdint.h>
#include "wws_native.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One UseBuffer of the descriptor, by buffer set (the job's getbuf(set) names the same buffer). */
typedef struct wws_nbuf {
    uint32_t ea;           /* the command's EA: the data (plain load) or the DMA list (list load); 0 = none */
    uint32_t size;         /* bytes (the command's size16 << 4): the load or the list */
    uint8_t  used, load, list, share;
    uint8_t  pages, nbufs;     /* the set's ReserveBufSet: pages (1 KB) per buffer, buffers */
    uint32_t ls;           /* the replay only: where the buffer was on the SPU (job 217 seeds random numbers with it); 0 in the game */
} wws_nbuf;

#define WWS_NJOB_SETS 16

#define WWS_DC_HALF 2

typedef struct wws_njob wws_njob;
struct wws_njob {
    int module;
    const wws_job* job;                  /* the entry (NULL in the replay) */
    wws_nbuf buf[WWS_NJOB_SETS];
    const uint8_t* params;               /* the RunJob parameters (host pointer, big-endian), params_len bytes */
    uint32_t params_len;
    uint32_t n_deps, dep_ea[4];          /* the descriptor's ReqDepDec cells (the runner decrements them) */
    uint32_t spu;                        /* the SPU number the job would read (module 223: the vertex ring that is its own while it runs); ~0 = none */
    /* services: guest memory in the game, the recording in the replay */
    const uint8_t* (*read)(wws_njob* nj, uint32_t ea, uint32_t size);   /* host pointer of [ea, ea+size), NULL = not readable */
    /* a PUT as the MFC does it (rules, coherence, put hook). dontcare: NULL, or `size` bytes, nonzero = a byte the
     * lifted job leaves as stale local store (undefined on the PS3): the checks do not compare it; WWS_DC_HALF on both
     * bytes = a half float: with PS3_JOBREPLAY_FTOL it may be off by one in its last place */
    void (*put)(wws_njob* nj, uint32_t ea, const uint8_t* src, uint32_t size, const uint8_t* dontcare);
    uint32_t (*atomic_add)(wws_njob* nj, uint32_t ea, uint32_t v);     /* big-endian u32 at ea += v (a lock-line update); old */
    /* fn on the 128-byte lock line of ea, as one GETLLAR .. PUTLLC that succeeds (the jobs' shared counters) */
    void (*line_update)(wws_njob* nj, uint32_t ea, void (*fn)(uint8_t* line, void* arg), void* arg);
    /* (native/j204) a read-modify-write of the 128-byte line at ea; NULL (the game) = wws_line_update */
    void (*line)(wws_njob* nj, uint32_t ea, void (*fn)(uint8_t* line, void* arg), void* arg);
    /* module 223: the job's own copy of a mesh camera (Edge's viewport, 0x80 bytes) made to fit the size the port draws
     * at (spu_dma.h spu_edge_viewport_scale: else meshes are culled for 720p). NULL = as it is (the replays) */
    void (*fit_view)(uint8_t view[0x80]);
    void* svc;
    int capture;                         /* verify mode: put / atomic_add only note (nothing is written) */
    /* why a run declined (set by the module) */
    uint32_t fallback;                   /* the module's reason bits */
    uint32_t bad_ea, bad_size, bad_op;
};

/* A native job module. */
typedef struct wws_nmod {
    int module;                          /* 200..226 */
    const char* name;
    int (*run)(wws_njob* nj);
    /* verify mode, after the lifted job ran on `ls` (the worker's local store; buf_ls[set] = each set's buffer
     * address there): 0 = the lifted job left what the native captured, else a module code (>0) */
    int (*verify)(wws_njob* nj, const uint8_t* ls, const uint32_t buf_ls[WWS_NJOB_SETS]);
    const char* const* reasons;          /* names of the fallback bits, NULL-terminated */
    uint32_t list_sets;                  /* bit s = buffer set s is a DMA-list load (the replay rebuilds its inputs by it) */
    int shared;                          /* 1 = several jobs share one piece of work by a counter; the native does it whole in
                                          * the first of them, where the SPU jobs took turns (the replay allows for it) */
    uint32_t flags;                      /* WWS_NMOD_ANY_ORDER: its PUTs come in an order of its own (the replay pairs them by address) */
} wws_nmod;
#define WWS_NMOD_ANY_ORDER 1u
#define WWS_NMOD_FPCODE    2u   /* it PUTs fragment program code: floats with their halves swapped (the replay's float tolerance) */

const wws_nmod* wws_nmod_find(int module);          /* a registered module, NULL = none */
int  wws_nmod_enabled(int module);                   /* PS3_NATIVE_CULL lets this module run natively */
int  wws_nmod_mode(void);                            /* 0 off, 1 on, 2 verify */

/* (pc/phys) the game's services into nj (read, put, atomic_add, line_update), for a core called without a job */
void wws_njob_services(wws_njob* nj);
/* (pc/phys) job213.c: while t_wws_touch is set on this thread, every object its walk meets (before any filter) is
 * noted: n counts on past the room */
typedef struct wws_touch { uint32_t* at; uint32_t n, room; } wws_touch;
#if defined(_WIN32)
extern __declspec(thread) wws_touch* t_wws_touch;
#else
extern __thread wws_touch* t_wws_touch;
#endif

/* Decode a descriptor in guest memory into nj (buffers, parameters). 0 = a form the natives do not take. */
int  wws_njob_decode(wws_njob* nj, const wws_job* j);

/* wws_runner.c's run_one: try the native module of `module` for this job. 1 = done natively (out->n_deps /
 * dep_ea filled from the descriptor, out->ok = 1); 0 = run the lifted job (in verify mode: the lifted job was
 * run here already when the return is 2: out is its result). */
int  wws_njob_try(wws_worker* w, const wws_job* j, int module, wws_result* out);

/* (critcuts) PS3_CRIT_E204: a render-list builder (module 204) that has nothing to draw, finished here: 1 = done (its
 * record written as the job writes it, out filled like wws_njob_try's), 0 = run the job (nothing written). */
int  wws_njob_204_empty(const wws_job* j, wws_result* out);

/* (native/lists, 2026-12-14) PS3_J204_PROF=1: where job 204's time goes, a [j4p] line per 5 s: the runner's part, the empty
 * test, the native's decode + range selection / draw loop / list conversion / publish, the SPU-form runs by job type. */
typedef struct j4p_t {
    uint64_t all_n, all_cyc;                       /* run_one whole, 204 entries */
    uint64_t empty_n, empty_cyc, miss_cyc;         /* the empty test: finished there / not empty */
    uint64_t nat_n, nat_cyc, nat_draws, nat_zero;  /* native jobs: n, cycles in run204, draws, jobs with 0 draws */
    uint64_t ph[6];                                /* decode, range, loop, convert, submit, publish */
    uint64_t dec_cyc;                              /* run204 attempts that declined */
    uint64_t ty_n[8], ty_draws[8], ty_cyc[8];      /* native by job type */
    uint64_t sp_n[8], sp_cyc[8], sp_none[8], sp_draws[8];   /* SPU-form runs by type: n, cycles, no block made, draws */
    uint64_t items, words, blocks, redo;
    uint64_t bat_n, bat_ent, bat_prep, bat_help, bat_cyc;   /* (native/lists) batches: n, entries, cycles in the prepare step, helper tickets, whole */
} j4p_t;
extern j4p_t g_j4p;
extern int g_j4p_on;
#define J4P_ADD(f, v) __atomic_add_fetch(&g_j4p.f, (uint64_t)(v), __ATOMIC_RELAXED)
static inline uint64_t j4p_tsc(void) { return g_j4p_on > 0 ? __builtin_ia32_rdtsc() : 0; }
void wws_j4p_lifted(const wws_job* j, uint64_t cyc);   /* a SPU-form 204 finished: its type and record */
void wws_j4p_report(void);
/* (native/lists) a 204 entry whose inputs the caller read (wws_runner.c's batch); as a module's run() */
int wws_204_run_at(wws_njob* nj, uint32_t in, uint32_t in1, uint32_t in2, uint32_t rec_ea, const uint32_t ext[4]);
/* the tables behind IN, IN1, IN2 in the descriptor's list: the fog, the small lights, a fragment program's header and code
 * (0 = not there) */
static inline void wws_204_tables(const uint8_t* l, uint32_t bytes, uint32_t ext[4])
{
    static const uint32_t sz[4] = { 9216, 3072, 256, 3072 };
    for (uint32_t k = 0; k < 4; k++) {
        const uint8_t* e = l + 24 + 8 * k;
        ext[k] = 32 + 8 * k <= bytes && (((uint32_t)e[2] << 8 | e[3]) & 0x7FFFu) == sz[k] ? (uint32_t)e[4] << 24 | (uint32_t)e[5] << 16 | (uint32_t)e[6] << 8 | e[7] : 0u;
    }
}

/* ---- (native/lists, 2026-12-14) PS3_PC_J204 bit 1: a render pass's list builders as one batch ------------------------
 * The game kicks ~100-130 job-204 entries a pass (one or more per material, at least one even when the material drew
 * nothing) because an SPU holds one material's lists in its local store. The runner (wws_runner.c, "the batch") queues a
 * pass's run of entries as ONE item. wws_204_scan reads every entry's inputs from its descriptor and decides from the
 * pass's batch headers, read once, which have anything to draw; the empty ones need nothing but their zero record. */
typedef struct wws_204_ent { uint32_t hi, lo, in, in1, in2, rec, weight, ext[4]; uint32_t st; } wws_204_ent;
enum { W204_EMPTY = 0, W204_LIVE = 1, W204_OTHER = 2 };   /* st; OTHER: not the descriptor 0x34B948 writes (the runner's old way) */
uint32_t wws_204_scan(wws_204_ent* e, uint32_t n);         /* fills in .. st; returns the live ones; the empty ones are finished */
/* the check: the scan's verdicts against wws_njob_204_empty's */
void wws_204_scan_check(const wws_204_ent* e, uint32_t n, uint32_t mgr, uint32_t slot, uint32_t first);
int wws_204_exec(const wws_204_ent* e, const wws_job* j);  /* a live entry natively: 1 done, 0 declined (nothing written) */
#define W204_DEFAULT 3                                     /* PS3_PC_J204 unset: batches, native lists */
int wws_204_batch_on(void);                                /* PS3_PC_J204 bit 1, the native on, no verify / recorder */

/* The stats line (wws_runner.c calls it from its pool; it prints itself every 10 s). */
void wws_njob_stats_tick(void);

/* The culling jobs' output buffers (native_jobs/cull_core.h cull_publish): the least room left, in bytes, behind
 * a batch since a reader last put 0xFFFFFFFF back: [0] the 512-byte batch headers (cursor 1), [1] the item lists
 * (cursor 2); 0 = a batch or a list was refused (objects not drawn). A title's code that asks the walk for more
 * objects reads it to stay inside them (inFAMOUS 2's Detail distance). */
extern volatile uint32_t g_wws_cull_room[2];
static inline void wws_cull_room_note(int which, uint32_t room)
{
    uint32_t cur = __atomic_load_n(&g_wws_cull_room[which], __ATOMIC_RELAXED);
    while (room < cur && !__atomic_compare_exchange_n(&g_wws_cull_room[which], &cur, room, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) { }
}
/* (native/caps) The same room for the caps counter (libs/game/inf2_caps.c), which reads and resets it on its own
 * clock (the LOD governor resets g_wws_cull_room every frame): [0] headers, [1] lists, the least room seen;
 * g_caps_cull_drop: batches / lists refused. g_caps_q210: job 210's walk queue, [0] the deepest it got, [1] pushes
 * refused (the PS3's 384 entries when PS3_J210_QGROW=0, or no memory). */
extern volatile uint32_t g_caps_cull_room[2], g_caps_cull_drop[2], g_caps_q210[2];
static inline void caps_room_note(int which, uint32_t room)
{
    uint32_t cur = __atomic_load_n(&g_caps_cull_room[which], __ATOMIC_RELAXED);
    while (room < cur && !__atomic_compare_exchange_n(&g_caps_cull_room[which], &cur, room, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) { }
}
/* (GitHub #165) A title's Detail distance above 1.0 also widens its sun shadow's LOD radii: the shadow views draw
 * several times the casters. The title stores here (float bits) the part of its LOD multiplier the sun-shadow views
 * should NOT get (> 1.0; 0 = none); the scene walker (native_jobs/job210.c) divides those views' radii by it. */
extern volatile uint32_t g_wws_lod_shadow_div;

/* (the PC scene walk, libs/game/pc_walk.c) The culling jobs' services for title code on a guest thread: guest bytes (NULL =
 * not there), a job's PUT (16-aligned, at most 16 KB), a cursor's atomic add (returns the old value). */
const uint8_t* wws_pc_read(uint32_t ea, uint32_t size);
void wws_pc_put(uint32_t ea, const uint8_t* src, uint32_t size);
uint32_t wws_pc_add(uint32_t ea, uint32_t v);
/* What the renderer draws by itself, the culling jobs 210 / 208 leave out. of_view: this frame's key of a view object, 0 =
 * the view keeps all its draws; owned: 1 = under this key the renderer draws this draw entry. The key is decided once per
 * view and frame, before the view's jobs are kicked, and the renderer is told the same one: so a draw is made by exactly one
 * of the two. NULL (default) = everything passes. */
typedef uint32_t (*wws_owned_view_fn)(uint32_t view_ea);
typedef int (*wws_owned_fn)(uint32_t entry_ea, uint32_t key);
extern wws_owned_view_fn volatile g_wws_cull_owned_view;
extern wws_owned_fn volatile g_wws_cull_owned;
/* (city) what the renderer wants to learn from the old path's draws: the number + 1 of the material of this draw entry in a
 * pass (0 the picture, 1 a shadow map) drawn with this pass block (job 204's IN1), 0 = nothing. NULL (default) = nobody asks */
typedef uint32_t (*wws_learn_fn)(uint32_t entry_ea, uint32_t pass, uint32_t in1_ea);
extern wws_learn_fn volatile g_wws_draw_learn;
extern volatile uint32_t g_wws_draw_learn_scale;  /* the scale (a float's bits) a pass must draw its objects with for the city to be the same: the one it made its matrices with */

/* wws_native.c: the local-store address of set `set`'s buffer after the last run on this worker (0 = none) */
uint32_t wws_worker_buffer_ls(wws_worker* w, uint32_t set);

#ifdef __cplusplus
}
#endif

#endif /* WWS_NJOB_H */
