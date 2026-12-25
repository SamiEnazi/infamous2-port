/* pc_city_cull.h -- culling and indirect draws for the city registry (pc_city.h; work/maps/pc-game-blueprint.md, P3,
 * track R1b). The static city is drawn with a fixed number of CPU calls per view: a compute pass tests every registered
 * instance and writes the indirect draws, the GPU draws what can be seen.
 *
 * ONE VIEW (a camera, one shadow map, the reflection)
 *   1. cull: frustum and extra planes, the distance range, too small to touch a sample point, (main camera) hidden
 *   2. compaction: the visible instances of each draw group side by side, near ones first, in a fixed order
 *   3. one vkCmdDrawIndexedIndirectCount per draw group
 * THE MAIN CAMERA takes two rounds: what was visible last frame is drawn, a depth pyramid is made from the depth buffer
 * as it then stands, everything else is tested against it and what became visible is drawn. The pyramid is always this
 * frame's own depth from this frame's own camera: nothing pops, however fast the camera moves.
 *
 * GENERATIONS. A frame is built and drawn at different times. What the walk left out of it and what the city draws in it is
 * the registry of ONE generation: pc_city_cull_take gives it to the decision, the view carries it, and its draw list is
 * kept until the mark has been drawn (pc_city_cull_gen.inc). A pass is handed to the city only after a trial.
 *
 * A DRAW GROUP is a bucket of the registry (one bind) plus the per-object state a draw cannot take from a buffer: the
 * stencil reference and the polygon offset (city_instance.flags bits 16-23, the low byte of the game's entry flags).
 *
 * WHAT THE REGISTRY MUST HOLD FOR THIS TO BE RIGHT (R1a)
 *   - the distance of fade_near / fade_far is measured to world * mesh.sphere's centre, its height scaled by the view's
 *     hscale, as the game does. The game switches the detail levels of an object at ONE centre, so the levels of one
 *     lod_group carry the same sphere centre (with a radius that covers the box); otherwise both or neither show in
 *     a thin range. Frustum, size and occlusion use the box, never the sphere.
 *   - the box holds every decoded vertex (a rounding step outward on each side).
 *   - an entry whose bucket has no pipeline yet is not "owned" (pc_city_owns = 0): the culling leaves it out.
 */
#ifndef PC_CITY_CULL_H
#define PC_CITY_CULL_H
#include "pc_city.h"
#ifdef __cplusplus
extern "C" {
#endif

/* city_instance.flags bit 18 (bit 2 of the entry's flag byte): the shadow pass draws it with the pass's polygon offset. In a
 * draw group of the main picture the same bit says CITY_INST_BACKING: PC_BACKING_STEPS depth steps farther away */
#define CITY_INST_OFFSET     (1u << 18)
#define CITY_INST_STATE_MASK 0x00E40000u    /* what splits a bucket into draw groups: stencil reference, polygon offset */

/* city_instance.flags bits 3-7: how large the object is that this draw is a part of (the world box the game's culling
 * tests), in steps of a quarter power of two: class c = smaller than 12.5 * 2^(c / 4). 0 = not known: the mesh's own box */
#define CITY_INST_SIZE_SHIFT 3
#define CITY_INST_SIZE_MASK  0x1Fu
static inline float pc_city_size_bound(uint32_t c)      /* c: 0 .. 31 */
{
    static const float q[4] = { 12.5f, 14.86508895f, 17.67766953f, 21.02241045f };
    return q[c & 3u] * (float)(1u << (c >> 2));         /* 200, the far shadow map's smallest size, is exactly class 16's */
}
static inline uint32_t pc_city_inst_size_class(float diagonal)      /* 1 .. 31; 31 = large, never too small (a NaN too) */
{
    for (uint32_t c = 1; c < CITY_INST_SIZE_MASK; c++) if (diagonal < pc_city_size_bound(c)) return c;
    return CITY_INST_SIZE_MASK;
}

#define CITY_VIEW_GENERATION                    /* city_cull_view.generation */
#define CITY_VIEW_LIMITS                        /* city_cull_view.min_size, .fade_zero */
#define PC_CITY_CULL_TAKE                       /* pc_city_cull_take, pc_city_cull_settled */
#define CITY_VIEW_PLANES 5u
enum {                              /* city_cull_view.flags */
    CITY_VIEW_OCCLUSION = 1u << 0,  /* the main camera: two rounds with the depth pyramid. Never for a shadow map */
    CITY_VIEW_STENCIL   = 1u << 1,  /* the pass writes each object's stencil reference (else the pass's own stays) */
    CITY_VIEW_NODEPTHCUT = 1u << 2, /* no near / far plane test (the pass clamps depth: casters in front of a shadow map) */
    CITY_VIEW_NOTARGET = 1u << 3    /* set by the draw engine: the pass had no picture or no depth buffer at the mark */
};
/* What the caller (R1c, at the pass's place in the stream) knows about a view. All positions in world units. */
struct city_cull_view {
    float    vp[16];                /* the pass's matrix as job 204 has it (IN+0x80): clip = x*vp[0..3] + y*vp[4..7] + z*vp[8..11] + vp[12..15] */
    float    cam[3];                /* what the pass subtracts from object positions before vp (IN+0xC0); 0,0,0 if nothing */
    float    eye[3];                /* the point distances are measured from (the culling job's header +0x00) */
    float    hscale, fade_scale;    /* height factor of a distance (header +0x70); factor on fade_near / fade_far (1 = as registered) */
    float    min_px;                /* 0 = drop only what touches no sample point (same picture); more = drop below that many pixels */
    uint32_t pass, flags;           /* CITY_PASS_*, CITY_VIEW_* */
    uint32_t nplane;                /* extra planes: outside when n.p + d < 0 for the whole box (the reflection's clip height, ...) */
    float    plane[CITY_VIEW_PLANES][4];
    float    offset_factor, offset_units;   /* the polygon offset of CITY_INST_OFFSET objects in a shadow map (the game: 1.0, 2000.0) */
    uint32_t generation;            /* what pc_city_cull_take gave this frame's decision; 0 = nothing is drawn */
    float    min_size;              /* objects whose world box has a smaller diagonal are hidden (the far shadow map: 200); 0 = none */
    float    fade_zero;             /* a fade_near / fade_far below this counts as 0 (the far shadow map ignores the five nearest
                                     * distance bands: 15000, the first radius it keeps); 0 = none */
    /* filled on the way by the draw engine: the vertex programs' viewport epilogue (scale xyz, -, offset xyz, -) */
    float    xf[8];
};

/* PS3_PC_CITY_CULL: 2 (default) = the GPU culls; 1 = the CPU culls (what a GPU without the needed features gets);
 * 0 = this module draws nothing, so pc_city_owns stays 0 and the old path draws everything. */
int pc_city_cull_mode(void);

/* ---- the parts without Vulkan (pc_city_cull.c; the unit test runs these) -------------------------------------------- */
struct city_cull_slot  { uint32_t instance, group; };
struct city_cull_group { uint32_t first, cap, bucket, state; };     /* 16 B, first / cap read by the shaders; state: flags & CITY_INST_STATE_MASK, | below */
enum { CITY_GROUP_ALPHATEST = 1u << 0, CITY_GROUP_TWOSIDED = 1u << 1 };
struct city_cull_table {                                            /* one pass's draw list, sorted by group */
    uint32_t nslot, ngroup, cap_slot, cap_group, cap_inst, stamp;   /* stamp: changes when the content does */
    struct city_cull_slot*  slot;
    struct city_cull_group* group;
    uint32_t *key, *map;                                            /* scratch */
    uint32_t cap_map;
};
/* 1 = the content changed, 0 = the same as before, -1 = no memory (the old content stays) */
int  city_cull_table_build(struct city_cull_table* t, const struct pc_city_view* reg, uint32_t pass);
int  city_cull_table_copy(struct city_cull_table* to, const struct city_cull_table* t);     /* content and stamp; -1 = no memory */
void city_cull_table_free(struct city_cull_table* t);

/* (PS3_PC_CITY_LISTS) The same lists, made from what moved. keys: what each instance and group is at the view's generation;
 * from the view's `moved` when it goes on from the generation looked at last, else from all instances. 0 = nothing the list
 * holds changed, 1 = make a new one, -1 = no memory (everything is looked at next time). make: the list, into `to`; from:
 * the one made last (NULL = none; not `to`). It is word for word what city_cull_table_build gives. */
struct city_cull_move { uint32_t id, was, now; };
struct city_cull_inc {
    uint32_t *key, cap_key; uint8_t* fl; uint32_t cap_fl;           /* per instance: its key, PC_CITY_NONE = not in the list; CITY_GROUP_* of its mesh */
    uint32_t *cnt, cap_cnt;                                         /* per key: instances, those with an alpha test, two-sided ones */
    struct city_cull_move* mv; uint32_t nmv, cap_mv;
    uint64_t* sort; uint32_t cap_sort;
    uint32_t ninst, nkey, nslot, gen, stamp; int ok, all;           /* all: made from all instances; ok: key and cnt are generation gen's */
    uint64_t n_all, n_some, n_moved;                                /* (the log) */
};
int  city_cull_inc_keys(struct city_cull_inc* q, const struct pc_city_view* reg, uint32_t pass);
int  city_cull_inc_make(struct city_cull_inc* q, const struct city_cull_table* from, struct city_cull_table* to);
void city_cull_inc_free(struct city_cull_inc* q);

#define CITY_CULL_BANDS  4u         /* coarse distance steps, near first */
#define CITY_CULL_NPLANE 12u
#define CITY_CULL_LEVELS 16u
struct city_cull_params {           /* the shaders' uniform block (std140) */
    float    row[4][4];             /* host clip space = row . (p - cam, 1): x right, y down, z 0..1 */
    float    plane[CITY_CULL_NPLANE][4];                            /* camera-relative */
    float    cam[4], eye[4];        /* .w: hscale; fade_scale */
    float    port[4];               /* the viewport in the target's pixels */
    float    misc[4];               /* min_px, extra pixels around a rectangle (MSAA), sample lines per pixel, min_size squared */
    float    band[4];               /* where bands 1..3 begin; fade_zero */
    uint32_t a[4];                  /* first slot, slots, first group, groups */
    uint32_t b[4];                  /* planes, 1 = orthographic, meshes, instances */
    uint32_t c[4];                  /* bit words per band, words in all, -, pyramid levels */
    uint32_t p[4];                  /* level 0 width and height, target width and height */
    uint32_t lvl[4][4];             /* each level's place in the pyramid buffer */
    uint32_t o[4];                  /* work buffer: word ranks, block ranks, group bases; the size classes below min_size: 1 .. this */
};
/* The view as the shaders and the CPU path use it. port: x, y, w, h in pixels; samples: of the target. */
void city_cull_params_make(struct city_cull_params* P, const struct city_cull_view* v, const float port[4],
                           uint32_t tw, uint32_t th, uint32_t samples, const struct pc_city_view* reg,
                           const struct city_cull_table* t, uint32_t slot_first, uint32_t group_first);
uint32_t city_cull_pyramid_floats(uint32_t tw, uint32_t th);        /* the pyramid's size for a target */
uint32_t city_cull_work_words(uint32_t nslot, uint32_t ngroup);
/* one instance of the table: its distance band, -1 = not drawn (no occlusion: the shaders do that) */
int  city_cull_one(const struct city_cull_params* P, const struct city_mesh* m, const struct city_instance* i);
/* The CPU culler (SSE4.1): the whole table in one pass. cmd: 5 words per draw, vis: instance ids, both nslot long;
 * count: per group all draws, then per group the near bands' draws. Returns the draws. */
struct city_cull_soa { uint32_t cap, stamp; float* f; };             /* the instances' world boxes, 4 side by side */
int      city_cull_soa_build(struct city_cull_soa* s, const struct city_cull_table* t, const struct pc_city_view* reg);
void     city_cull_soa_free(struct city_cull_soa* s);
uint32_t city_cull_cpu(const struct city_cull_params* P, const struct city_cull_table* t, const struct city_cull_soa* s,
                       const struct pc_city_view* reg, uint32_t* cmd, uint32_t* vis, uint32_t* count);

/* PS3_PC_CITY_LISTS=2: lists compared with ones made whole so far, and how many were not the same */
uint64_t city_cull_checked(uint64_t* differ);

/* ---- generations (pc_city_cull_gen.inc has the whole story) ----------------------------------------------------------- *
 * The decision (the game's main thread, once per pass and round of views): the generation this frame's views are built
 * for. 0 = the city has no part in this pass: the view is the game's, no mark. CITY_GENERATION_TRIAL = nothing is owned
 * (pc_city_owns_at = 0), send the mark. Else pc_city_owns_at(entry, pass, generation) says what to leave out, and that
 * very set is drawn at the mark, however late it is met. */
uint32_t pc_city_cull_take(uint32_t pass);
/* Any thread: a pc_city_frame number F. Every view still to be drawn or on the GPU was built from what was published at
 * frame F or later: what was gone at F is read by nobody. */
uint32_t pc_city_cull_settled(void);
/* any thread: the old path draws this pass from the next decision on; marks on their way are still drawn. why: the log */
void pc_city_cull_refuse(uint32_t pass, const char* why);
int  pc_city_cull_refused(uint32_t pass);       /* 1 = refused, and the last owned mark is through */

/* the same without Vulkan, for the backend below and the unit test; all on the thread that records */
extern int64_t (*city_cull_gen_clock)(void);    /* seconds: how long a pass that failed too often rests */
void city_cull_gen_start(int soa);              /* soa: the lists carry their boxes (city_cull_soa), the CPU culls */
void city_cull_gen_stop(void);
void city_cull_gen_frame(const struct pc_city_view* reg, uint32_t frame);       /* right behind pc_city_frame(frame) */
const struct city_cull_table* city_cull_gen_mark(uint32_t pass, uint32_t generation);   /* a mark: its list, NULL = nothing to draw */
void city_cull_gen_result(uint32_t pass, int ok, const char* why);              /* what became of it */

/* ---- the draw engine's side (rsx_city_mark.inc) ---------------------------------------------------------------------- *
 * On the draw engine's thread, in stream order, where the pass has its surface, bound and cleared: the pass's city is
 * drawn at once with the targets, viewport, scissor, stencil reference and polygon offset the registers hold. No draw
 * of the game has to follow. */
void rsx_draw_engine_city_mark(const struct city_cull_view* v);

/* ---- the Vulkan part (only where vulkan.h is included first) --------------------------------------------------------- */
#ifdef VK_VERSION_1_0
struct pc_city_cull_vk_dev {
    VkInstance inst; VkPhysicalDevice phys; VkDevice dev;
    PFN_vkGetInstanceProcAddr gipa; PFN_vkGetDeviceProcAddr gdpa; VkPipelineCache cache;
    int multi_draw;                 /* multiDrawIndirect and drawIndirectFirstInstance are on */
    int draw_count;                 /* VK_KHR_draw_indirect_count is on */
};
int  pc_city_cull_vk_init(const struct pc_city_cull_vk_dev* d);     /* makes every object and pipeline now, none in play */
void pc_city_cull_vk_shutdown(void);
int  pc_city_cull_vk_ready(void);

struct pc_city_cull_rec {           /* where the backend records (all calls of one view with the same values) */
    VkCommandBuffer cmd;
    uint32_t slot, serial;          /* frame-in-flight slot (its last use is complete), frames presented */
    uint32_t w, h, samples;         /* the pass's target */
    float    port[4];               /* the viewport in the target's pixels */
    VkImageView depth;              /* the depth target, sampleable, in VK_IMAGE_LAYOUT_GENERAL; 0 = no occlusion */
    uint32_t stencil;               /* the pass's own stencil reference */
    float    bias_const, bias_slope;/* the pass's own polygon offset, host units (the main picture: + pc_city_push()) */
    float    obj_const, obj_slope;  /* the one of CITY_INST_OFFSET objects, host units */
};
/* A mark, before anything is recorded for it: 1 = it has something to draw (its list is chosen for the calls below). Then
 * either the calls below, or pc_city_cull_not_drawn. */
int  pc_city_cull_begin(const struct city_cull_view* v);
void pc_city_cull_not_drawn(uint32_t pass, const char* why);
/* Outside a render pass, after a full barrier. round 0: a view without occlusion; 1 / 2: the main camera's rounds (2
 * makes the pyramid first). Leaves the draws visible to the indirect and vertex stages. 0 = nothing to draw. */
int  pc_city_cull_vk_cull(const struct pc_city_cull_rec* r, const struct city_cull_view* v, uint32_t round);
/* 1 = this view gets rounds 1 and 2 */
int  pc_city_cull_vk_two_rounds(const struct pc_city_cull_rec* r, const struct city_cull_view* v);
/* Inside the pass: the draws of the last cull. Changes pipeline, descriptor sets, buffers, stencil reference, bias. */
void pc_city_cull_vk_draw(const struct pc_city_cull_rec* r, const struct city_cull_view* v, uint32_t round);
/* What the city takes from the game and what it makes of it, averages over the frames since the last line in the log (30 s; a
 * shadow map that is drawn every third frame counts as a third). A frame every 2 s is counted on its way: what the culls let
 * through is copied out of their own results and read when that frame has long left the GPU, so nobody waits. 0 = none yet */
struct pc_city_counted {
    uint32_t serial, frames, samples, missed;           /* missed: culls that found no room in the copy */
    uint32_t old[2], alone[2], alone_frames;            /* a frame's draws by the old path, those into shadow maps; the same while it drew alone, last */
    uint32_t objects[CITY_PASS_COUNT];                  /* the city's own, of the picture and of the shadow maps */
    double   calls, views, drawn[CITY_PASS_COUNT];      /* a frame's draw calls; views (each shadow map is one); objects drawn, over all views */
    double   tris[CITY_PASS_COUNT], tris_drawn[CITY_PASS_COUNT];        /* a frame's triangles before culling (every object in every view) and after */
};
float pc_city_push(void);       /* PS3_PC_CITY_PUSH, a test: depth steps the city's main picture lies farther away */
int  pc_city_cull_counted(struct pc_city_counted* out);
void pc_city_cull_frame(uint32_t serial);                           /* per present, right behind pc_city_frame(serial): the lists, the log line */

/* Depth first (optional): position-only pipelines for the nearest opaque draws, before the colour draws of a round. Their
 * positions must be the colour programs' to the last bit. bind: index + position buffers, pipeline, view, visible list
 * as in pc_city_vk_bind_pass; 0 = not ready. NULL (default) = no depth-first draws. PS3_PC_CITY_ZFIRST=0 = never. */
struct pc_city_depth_ops {
    int (*bind)(VkCommandBuffer cmd, uint32_t twosided, VkBuffer visible, VkDeviceSize visible_offset, VkDeviceSize visible_bytes);
};
void pc_city_cull_depth_ops(const struct pc_city_depth_ops* ops);
#endif
/* the view being drawn, for the registry's pipelines (matrix, camera, epilogue); valid inside pc_city_vk_bind_* */
const struct city_cull_view* pc_city_cull_view_now(void);

#ifdef __cplusplus
}
#endif
#endif
