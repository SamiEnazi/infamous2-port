/* pc_city_core.h -- what the parts of the city registry share (pc_city.c the records, pc_city_src.c the game's data,
 * pc_city_vk.inc the GPU side). Everyone else includes pc_city.h only. */
#ifndef PC_CITY_CORE_H
#define PC_CITY_CORE_H
#include "pc_city.h"
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

#define CITY_CAP_MESH   (1u << 17)      /* 8 MB of records each, reserved once: a record array never moves */
#define CITY_CAP_INST   (1u << 17)
#define CITY_CAP_MAT    (1u << 14)
#define CITY_CAP_SHADER 512u
#define CITY_CAP_LAYOUT 64u
#define CITY_CAP_ROWS   (1u << 19)      /* 8 MB of 16-byte rows: ~25,000 material kinds of 20 rows */
#define CITY_RETIRE     5u              /* frames more a removed id / range waits: changes are held for up to 4 */

/* A lock that sleeps when it has to wait: whoever holds it needs a core, and on a full PC the waiter's may be the only one.
 * The city's own threads run below the game's; while one of them holds a lock it runs above them (city_thread_is_low), so
 * the main or the render thread never waits for a thread that gets no time. try: gives up after some 50 us. */
#ifdef _WIN32
typedef struct { void* v; } city_lock;                  /* (an SRWLOCK; zero = free) */
#else
#include <pthread.h>
typedef struct { pthread_mutex_t v; } city_lock;
#endif
/* The tests' (CITY_TEST): something else happens just here (CITY_AT); memory runs out. Nothing in the game */
#ifdef CITY_TEST
extern void (*g_city_test_at)(int where);
void* city_test_realloc(void* p, size_t n);
#define CITY_AT(where)  do { if (g_city_test_at) g_city_test_at(where); } while (0)
#define CITY_REALLOC    city_test_realloc
#else
#define CITY_AT(where)  ((void)0)
#define CITY_REALLOC    realloc
#endif
void city_lock_take(city_lock* l);
int  city_lock_try(city_lock* l);
void city_lock_give(city_lock* l);
void city_thread_is_low(void);                          /* the calling thread is one of the city's own: below normal from now on */

/* ---- ranges of a buffer: first fit over a sorted free list, neighbours joined on free. Not locked by itself. ------- */
struct city_free { uint64_t at, size; };
struct city_alloc { struct city_free* f; uint32_t n, cap; uint64_t size, used, peak; };
int      city_alloc_init(struct city_alloc* a, uint64_t size);
void     city_alloc_done(struct city_alloc* a);
/* offset a multiple of align (any number, not only powers of two: a vertex range starts on a whole vertex); ~0 = full */
uint64_t city_alloc_take(struct city_alloc* a, uint64_t size, uint32_t align);
void     city_alloc_free(struct city_alloc* a, uint64_t at, uint64_t size);

/* ---- records. add / del / set: the worker (any thread but the render thread), under the registry's own lock; the
 * render thread publishes them at its next pc_city_frame. */
uint32_t city_mesh_add(const struct city_mesh* m);
uint32_t city_mesh_del(uint32_t id);    /* the number of this removal; 0 = no memory, the record stays */
int      city_mesh_free(uint32_t nr);   /* 1 = no frame reads the record of that removal any more */
uint32_t city_mesh_dels(void);          /* the last removal's number */
uint32_t city_inst_add(const struct city_instance* i, uint32_t entry_ea, uint32_t material);
uint32_t city_inst_add_of(const struct city_instance* i, uint32_t entry_ea, uint32_t material, volatile int* gone, uint32_t* at);    /* not when *gone; *at = its id + 1 */
/* (PS3_PC_CITY_KEEP) an entry's instances at[p] (+ 1) make place for in[p] (NULL = none) in one generation: it is the city's all the time, when
 * the new material can be drawn already. at[] = the new ones. 0 = not that simple (other passes, no room, *gone): nothing was done */
int      city_inst_swap(const struct city_instance* const in[CITY_PASS_COUNT], uint32_t entry_ea, uint32_t material, volatile int* gone, uint32_t at[CITY_PASS_COUNT]);
void     city_added(void);                              /* whoever set *gone: every *at there will be is written now */
/* its object is still there: the old path has it from the next generation on. 0 = no memory to hand it in: it is drawn no
 * more either, but nobody will say when its last frame is over: its mesh and its material may not be let go */
int      city_inst_del(uint32_t id);
/* the objects are gone and their entries' memory may be used again: those entries answer 0 at once (city_inst_del follows) */
void     city_inst_gone(const uint32_t* id, uint32_t n);
void     city_entry_gone(uint32_t ea, uint32_t step, uint32_t n);       /* the same for n entries at ea, ea + step, .. */

/* a material = its content's hash + its drawing kind per pass (~0 = not drawn there) + its constant rows per pass */
struct city_mat_desc {
    uint64_t content;
    uint32_t shader[CITY_PASS_COUNT];
    uint32_t nrow[CITY_PASS_COUNT];
    const float (*row[CITY_PASS_COUNT])[4];
    const uint64_t* unit[CITY_PASS_COUNT];      /* per texture unit: the picture the material has there, by its content; 0 = not
                                                 * the material's own. NULL = not known */
    int keep;                                   /* 1 = content says all of it, wherever it lies: it may stay without a user */
    uint64_t sig[CITY_PASS_COUNT];              /* (AHEAD) how its textures are read: with the drawing kind, what the pipeline follows from */
};
uint32_t city_mat_ref(const struct city_mat_desc* d);           /* the id, one more user; PC_CITY_NONE = full */
void     city_mat_unref(uint32_t id);
void     city_mat_flags(uint32_t id, uint32_t mesh_flags);
/* materials without a user (pc_city.h, KEEPING): so many ids in all at most; the oldest n let go; one whose picture did not
 * match its content is not kept when its last user leaves */
void     city_keep_limit(uint32_t max_materials);
uint32_t city_keep_drop(uint32_t n);
void     city_mat_keep_not(uint32_t id);
const uint64_t* city_mat_units(uint32_t id, uint32_t pass);     /* city_mat_desc.unit, 16 of them; NULL = not known */
/* AHEAD (pc_city.h): what is there to do for a material in a pass? 0 nothing (any more), 1 its kind is not known yet, 2 its kind
 * was just learned from it: are these the fragment constants its file gives?, 3 its kind is known and it is not learned yet */
struct city_kind { uint64_t sig, key; uint32_t shader, pipeline, nrow; uint8_t pass, state, fresh; float row[64][4]; };     /* state: 1 good, 2 not to be had */
int      city_ahead_ask(uint32_t id, uint32_t pass, struct city_kind* k);
void     city_ahead_checked(const struct city_kind* k, int ok);
uint32_t city_ahead_serial(void);                               /* another number: ask again for all of them */
uint32_t city_shader_id(const struct city_shader* s);           /* the same kind: the same id */
uint32_t city_layout_id(const struct city_layout* l);

/* one material in one pass, as the shaders read it: rows of uint4 / float4 at const_first + pass * const_count
 *   row 0      0, first row of the fragment constants, first row of the texture slots, the material's first constant row
 *   rows 1-4   the 16 units' slots (view | sampler << 16)
 *   rows 5..   its constants */
#define CITY_ROW_TEX   1u
#define CITY_ROW_CONST 5u
#define CITY_FS_ROWS   64u              /* fragment constants per learned program at most */
/* the CPU copy; [lo, hi) changed, and in it only the runs [run[i][0], run[i][1]) */
struct city_rows { const uint32_t (*row)[4]; uint32_t n, dirty_lo, dirty_hi; const uint32_t (*run)[2]; uint32_t nrun; };
void city_rows_take(struct city_rows* out);                     /* render thread: the changed ranges, then clean */
int  city_rows_dirty(void);                                     /* 1 = there is one */

/* render thread: ids whose records changed in the last pc_city_frame (the GPU copies' upload) */
struct city_changed { const uint32_t *mesh, *inst, *mat; uint32_t nmesh, ninst, nmat; };      /* (mat: with pc_city_keep only) */
void city_changed_get(struct city_changed* out);
void city_changed_clear(void);

/* what was learned of a material in a pass (0 = not yet) */
struct city_learned { uint32_t pipeline, tex[PC_CITY_MAT_TEX]; uint8_t state; };  /* state: 0 no, 1 yes, 2 never */
const struct city_learned* city_learned_get(uint32_t material, uint32_t pass);
uint32_t city_mat_shader(uint32_t material, uint32_t pass);     /* its drawing kind in a pass, PC_CITY_NONE = not drawn there */
uint32_t city_mat_fs_row(uint32_t material, uint32_t pass);     /* the first row of its fragment constants */
/* render thread: a pipeline handed to pc_city_learned can never draw: its materials stay with the old path in that pass */
void city_pipeline_failed(uint32_t pipeline);
void city_set_bindless(int on);         /* 1: buckets split by pipeline only; 0: by material too (a texture set each) */
/* the backend's word on a pipeline it is building for the city: 1 = it can draw */
void city_set_pipeline_ready(int (*ready)(uint32_t pipeline, uint32_t shader));
/* the frame number of pc_city_frame before which nothing counts any more: every view still to be drawn or on the GPU was built
 * from what was published at that frame or later (pc_city_cull_settled) */
void city_set_settled(uint32_t (*settled)(void));
/* render thread, the registry's lock held (no calls back): no draw recorded from now on uses what was learned of the material
 * in these passes (bit p: unlearned, dead, or its pipeline failed); frames on the GPU still may. A place given back is
 * reported for every pass, whether anything was learned there or not: what is kept per material id starts anew */
void city_set_forgotten(void (*forgotten)(uint32_t material, uint32_t passes));
uint32_t city_bucket_shader(uint32_t pass, uint32_t bucket);    /* render thread */
uint32_t city_bucket_material(uint32_t pass, uint32_t bucket);  /* one material of it (the only one without bindless) */

uint32_t city_frame_now(void);
void city_urgent(void);                 /* what was handed in goes live at the next frame, not with the next batch */

void city_count(uint32_t* counter, uint32_t n);
/* where a material's way from the old path's draw to the registry ends, for the log (a city that learns nothing says why) */
enum { CW_ASKED, CW_ENTRY, CW_PASS, CW_KNOWN, CW_BLOCK, CW_NAMED, CW_ARRIVED, CW_L_KNOWN, CW_L_NOMARK, CW_L_TARGETS, CW_L_PIPE, CW_L_WAIT, CW_COUNT };
extern uint32_t g_city_way[CW_COUNT];
#define CITY_WAY(k) city_count(&g_city_way[k], 1)
void city_src_say(void);              /* the log line when nothing is registered: why */
extern struct pc_city_stats g_city_stats;
uint32_t city_inst_entry(uint32_t id);   /* the game's entry an instance stands for */
#ifdef __cplusplus
}
#endif
#endif
