/* pc_city.h -- the city registry (work/maps/pc-game-blueprint.md, P3): the renderer owns the static city. Shared
 * interface: implemented by pc_city.c (track R1a), read by the culling (R1b, pc_city_cull.*) and by the scene walk
 * (R1c, what the game's walk and job 204 leave out).
 *
 * A static mesh, its material and its textures are registered ONCE, when streaming brings them in; an instance is one
 * placed copy. After that they cost the CPU nothing per frame: the compute pass reads the two arrays below, writes
 * indirect draws, and the draws find everything by index.
 *
 * WHO CALLS WHAT, FROM WHERE
 *   any thread          pc_city_on, pc_city_generation, pc_city_owns_at, the counters
 *   streaming / jobs    register, remove, material_get (they take the registry's lock; never call them per draw)
 *   render thread       pc_city_frame once per drawn frame, before the culling; pc_city_view_get; the Vulkan part
 *
 * IDS are indexes into the arrays. A removed id keeps its record until nobody draws it any more (GENERATIONS below) and is
 * not reused before every frame that may still read it has left the GPU. Holes stay in the arrays: a record without its
 * LIVE flag must be skipped.
 *
 * GENERATIONS. The game's walk decides one or two drawn frames before the GPU draws. Both sides must mean the same set of
 * objects, so a view is built for one generation, from its first question to its draws:
 *   the walk      g = pc_city_generation() once per pass and frame; 0 = no city yet, no mark; it leaves out the entries
 *                 with pc_city_owns_at(entry, pass, g), and the view's mark carries g (city_cull_view.generation). The
 *                 culling hands g out (pc_city_cull_take), because it keeps the draw list of each g it handed out
 *   the culling   at the mark: draws the instances whose life in the pass holds g, no others (city_life_has)
 * What pc_city_owns_at says for a generation never changes while a frame built with it is on its way. New objects, a
 * pipeline that became ready, an object or a texture that went: each takes effect with a new generation. What was withdrawn
 * stays whole in the records, tables and buckets, with its life closed, until every view built before that is over on the
 * GPU too (city_set_settled). The one exception is an entry whose object left the scene: it answers 0 at once, because its
 * memory may be another object's in the same frame; older draw lists still draw the old object.
 */
#ifndef PC_CITY_H
#define PC_CITY_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define PC_CITY_NONE 0xFFFFFFFFu

/* ---- the two GPU records (std430, 64 bytes each; the same layout in the shaders) ------------------------------- */
struct city_mesh     { uint32_t first_index, index_count; int32_t vertex_offset; uint32_t material; float sphere[4]; float box_min[3]; uint32_t lod_group; float box_max[3]; uint32_t flags; };
struct city_instance { float world[3][4]; uint32_t mesh, flags; float fade_near, fade_far; };
/* mesh: sphere (centre xyz, radius) and box are in the mesh's own space, which is the space the vertex buffer decodes to.
 *       lod_group: 0 = none; meshes with the same number are the detail levels of one object (never drawn together).
 * instance: world is row-major, p' = world * (p, 1), in WORLD space (the culling and the shaders subtract the camera).
 *       fade_near <= distance < fade_far: the range it is drawn in (0, 3.4e38 = always). The distance is measured to
 *       world * mesh.sphere's centre: the centre of the game's own detail switch, the same for every level of one object
 *       (the radius covers the box from there). The radii are the game's seven base radii (0x9AA4E0's table); the view's
 *       factor on them (its header's radius / the base) is the culling's fade_scale. */
#ifdef __cplusplus
static_assert(sizeof(struct city_mesh) == 64 && sizeof(struct city_instance) == 64, "city records are 64 bytes");
#else
_Static_assert(sizeof(struct city_mesh) == 64 && sizeof(struct city_instance) == 64, "city records are 64 bytes");
#endif

enum {                                  /* city_mesh.flags */
    CITY_MESH_LIVE      = 1u << 0,      /* without it: a hole, skip */
    CITY_MESH_TWOSIDED  = 1u << 1,      /* no back-face culling (cone / facing tests must not reject it) */
    CITY_MESH_ALPHATEST = 1u << 2,      /* discards pixels: a poor occluder, needs its material in depth-only passes */
    CITY_MESH_NOSHADOW  = 1u << 3,      /* the game never draws it into a shadow map */
    /* for the programs that fetch the position themselves (the depth-only pass) */
    CITY_MESH_STRIDE_SHIFT = 8,         /* bits 8-15: the vertex's size / 4 */
    CITY_MESH_POSFMT_SHIFT = 16,        /* bits 16-19: CITY_F_* of its position, at the vertex's start */
    CITY_MESH_RELATIVE  = 1u << 20      /* its main pass takes positions relative to the view's camera first */
};
enum {                                  /* city_instance.flags */
    CITY_INST_LIVE      = 1u << 0,      /* without it: a hole, skip */
    CITY_INST_HIDDEN    = 1u << 1,      /* the game hid the object: not drawn, still registered */
    CITY_INST_MIRRORED  = 1u << 2,      /* world has a negative determinant: front faces are turned around */
    CITY_INST_PASS_SHIFT = 8,           /* bits 8-14: the passes it is drawn in, 1 << CITY_PASS_* */
    CITY_INST_BACKING   = 1u << 15,     /* a flat wall with a part of its object right in front of it (pc_backing.h): the main
                                         * picture draws it a few depth steps farther away */
    CITY_INST_STENCIL_SHIFT = 16,       /* bits 16-23: the game's entry flag byte: the stencil reference (0x00 .. 0xE0) and
                                         * bit 2 of it (0x04): drawn into shadow maps with a polygon offset */
    CITY_INST_VARIANT_SHIFT = 24        /* bits 24-31: the object's variation (which cell of a texture sheet it shows) */
};
enum { CITY_PASS_MAIN = 0, CITY_PASS_SHADOW = 1, CITY_PASS_COUNT = 2 };

/* the generations in which the city draws an instance in a pass: from <= g < until; until ~0 = still, 0, 0 = never yet */
struct city_life { uint32_t from, until; };
#define CITY_GENERATION_TRIAL 0x7FFFFFFFu   /* a mark that is drawn on top of the old path's draws: owns nothing */
static inline int city_life_has(const struct city_life* l, uint32_t g) { return g >= l->from && g < l->until; }

/* ---- buckets ---------------------------------------------------------------------------------------------------- *
 * A bucket is a set of draws that one bind serves (a pipeline; without bindless textures also the texture set). The
 * culling writes each pass's draws grouped by bucket and submits one indirect draw per bucket.
 *   first_draw, max_draws   the bucket's range in the pass's draw list: max_draws = its live instances, so the ranges
 *                           never overlap and never overflow
 * A number means the same pipeline, kind and texture set for as long as a draw list that names it may still be drawn; an
 * empty bucket keeps its place with max_draws 0.
 * bucket_of[material] (pc_city_view) gives a mesh's bucket in a pass, PC_CITY_NONE = not drawn in that pass. */
struct city_bucket { uint32_t pipeline, texture_set, first_draw, max_draws; };

/* ---- materials --------------------------------------------------------------------------------------------------- *
 * Keyed by the structure of the shader pair (its program without the constants patched into it), the textures and the
 * render state; what the programs carried as constants lies in the constant table. */
#define PC_CITY_MAT_TEX 16
struct city_material {                  /* std430, 80 bytes */
    uint32_t tex[PC_CITY_MAT_TEX];      /* index into the texture table per texture unit, PC_CITY_NONE = unused */
    uint32_t const_first, const_count;  /* its rows (float4) in the constant table */
    uint32_t shader, flags;
};

/* ---- one drawn frame's view of the registry (render thread, valid until the next pc_city_frame) ------------------- */
struct pc_city_view {
    uint32_t generation;                /* changes whenever a record, a life, a bucket or a material changed. Lives are
                                         * counted in the same numbers; pc_city_generation() is the last one that changed a life */
    uint32_t buffers_generation;        /* changes when a buffer handle below changed: descriptor sets must be rewritten */
    uint32_t mesh_count, instance_count, material_count;            /* array lengths, holes included */
    uint32_t live_meshes, live_instances;
    const struct city_mesh*     meshes;                             /* the CPU copies (read only) */
    const struct city_instance* instances;
    const struct city_material* materials;
    const struct city_life (*life)[CITY_PASS_COUNT];                /* [instance][pass] */
    uint32_t bucket_count[CITY_PASS_COUNT], draw_capacity[CITY_PASS_COUNT];     /* draw_capacity: the sum of max_draws */
    const struct city_bucket*   buckets[CITY_PASS_COUNT];
    const uint32_t*             bucket_of[CITY_PASS_COUNT];         /* material_count entries */
    /* (pc_city_lists) the instances whose place in a pass's draw list may be another one than at generation moved_from, each
     * once, in no order; NULL = not known: look at all of them */
    const uint32_t* moved; uint32_t nmoved, moved_from;
};
/* PS3_PC_CITY_LISTS: a new generation touches only what changed. 0 (default until measured) = every change goes over all
 * instances; 1 = the draw lists are made from the ones before and the instances that moved, and lives that could not open
 * yet are kept in a list; 2 = the same, and each list is compared with one made from scratch (a test) */
int pc_city_lists(void);

int  pc_city_on(void);                  /* PS3_PC_CITY (default 1); 0 = nothing is registered, the old path draws all */
int  pc_city_keep(void);                /* PS3_PC_CITY_KEEP (default 0 for now): what was made for a piece of the city stays, by what is in its file, when the
                                         * game unloads it (KEEPING below). 0 = as before: made again each time */
int  pc_city_live(void);                /* any thread: on, and not switched off in the game (the debug tool) */
void pc_city_set_live(int on);          /* any thread: 0 = the old path draws everything from the next frame on, 1 = as before */
void pc_city_drew(uint32_t draws, uint32_t shadow);     /* draw thread, once a frame: the old path's draws, those into shadow maps */
void pc_city_drew_get(uint32_t out[2]);
void pc_city_frame(uint32_t frame);     /* render thread, once per drawn frame: publishes what finished uploading, frees */
const struct pc_city_view* pc_city_view_get(void);      /* never NULL; all counts 0 while there is nothing */
uint32_t pc_city_generation(void);      /* any thread: the newest state of who draws what; 0 = none yet */

const struct city_material* pc_city_material(uint32_t material);    /* NULL = no such material */

/* ---- the source side (pc_city_src.c: reads the game's own data, libs/game/pc_city_game.c: the hooks that call this) ----------- *
 * STATIC = an instance the game itself calls static (its +0x58 byte is 1: placed once, the scene's cell node holds it in
 * its static list and never moves it), drawn with a material class whose constants depend on the object's matrix, its
 * variation and its material only. Everything else stays with the old path.
 *   pc_city_src_attach    the instance was linked into the scene (any thread; it is read later, on the worker)
 *   pc_city_src_detach    it leaves the scene or is destroyed: returns when nothing reads its memory any more
 *   pc_city_src_touch     the game changed something of it (hidden, another material, a flag): thrown out, read again
 *   pc_city_src_bytes     [ea, ea + n) of the game's memory holds other bytes now, written there on purpose (a mod switched on
 *                         or off: ppu_fs_mods_place.h); with n = 0: that was all of it, look now. What was made of them is
 *                         made again, the game's own drawing shows it meanwhile. Nothing else may write over a mesh in place
 * The worker also compares every registered source with what it read, a few each step (the guard for a writer nobody
 * hooked): a difference throws the entry out, and it is registered again from what is there now. */
void pc_city_src_attach(uint32_t instance_ea);
void pc_city_src_detach(uint32_t instance_ea);
void pc_city_src_touch(uint32_t instance_ea);
void pc_city_src_moves(uint32_t n[2]);                  /* the play log: how many the game has put in / taken out so far */
void pc_city_src_bytes(uint32_t ea, uint32_t n);
/* (KEEPING) the game wrote to a material block (a streamed texture's descriptor came in) / a texture's memory shows another
 * picture than it did, or (all) a draw had another one than its material was read with: the worker looks. Any thread, cheap */
void pc_city_src_material(uint32_t block_ea);
void pc_city_src_textures(int all);
void pc_city_src_step(uint32_t max_us);                 /* one slice of the worker's work (the unit test calls it directly) */
int  pc_city_src_start(void);                           /* the worker thread; 1 = running */

/* ---- KEEPING (PS3_PC_CITY_KEEP) ---------------------------------------------------------------------------------------------- *
 * The PS3 has room for the blocks round the player only: flying over the city, the game drops and loads the same ones all the
 * time. A PC keeps them. What is made of a block is known by what is in its file, never by its address: a geometry by the bytes
 * of its vertices and indices, a material by its block's words with, for each texture, the hash of the picture's bytes in place
 * of its address (rsx_draw_engine_tex_identity). When its last user leaves, it stays: geometry in the city's buffers, a material
 * with its pipeline, textures and constants. The same block at any address finds all of it and is the city's as soon as it is
 * read. Other bytes at the same address (another block, a mod switched on in play) are something else by their hash.
 * Thrown out oldest first: geometry when its buffers are full, materials by number and by the memory of the textures only they
 * hold (the card's size decides: vk_vram.inc). */

/* where the geometry goes (the Vulkan part, or the unit test's memory). write: worker thread, 0 = no room to stage now,
 * try again later; *ticket is done once the bytes can be drawn. Offsets and sizes are multiples of 4. */
struct pc_city_memory {
    uint64_t vertex_bytes, index_bytes;                 /* the two buffers' sizes: the budget (from the card's memory) */
    int (*write)(void* user, int index, uint64_t offset, const void* src, uint32_t bytes, uint64_t* ticket);
    int (*done)(void* user, uint64_t ticket);
    void* user;
};
void pc_city_set_memory(const struct pc_city_memory* m);

/* ---- learning a material -------------------------------------------------------------------------------------------- *
 * What the class's programs and the material's textures are on the GPU is known the first time the old path draws it. The
 * list builder asks pc_city_wants(material) for each object it draws and, on 1, names the material in its list right
 * before the draw (PCR_OP_CITY); the backend then hands over what it bound. Until then pc_city_owns stays 0. */
uint32_t pc_city_wants(uint32_t entry_ea, uint32_t pass, uint32_t job_ea);     /* the material to learn from this entry's draw + 1;
                                                         * 0 = none. job_ea: the pass block (its IN1) of the job that draws it */
void     pc_city_learned(uint32_t material, uint32_t pass, uint32_t pipeline, const uint32_t tex[PC_CITY_MAT_TEX],
                         const void* rows, uint32_t nrow);              /* render thread; pipeline: the backend's id, ~0 = never */
void     pc_city_unlearn(uint32_t material);                            /* its textures went: learn it again */

/* AHEAD (PS3_PC_CITY_KEEP=2; not the default yet): a material's kind (its class in a pass, and how its textures are read) needs one
 * draw of the old path, ever: that gives the pipeline. Everything else is in the material's file: its fragment constants are
 * worked out by the worker the way job 204 does (pc_city_ahead.inc), checked against the ones of the draw, and its textures
 * are named by their descriptors. So the other materials of a kind are learned as soon as they are loaded, without a draw.
 * Only the textures' handles are the draw thread's to give (its cache makes them): it takes a few of these a frame, for a
 * fixed time (rsx_city_tex.inc). */
struct pc_city_ahead {
    uint32_t mat, pass, pipeline, mask, nrow;           /* mask: the units the program reads */
    uint64_t key, unit[PC_CITY_MAT_TEX];                /* the material's content; per unit the picture it is read with */
    uint32_t d[PC_CITY_MAT_TEX][11];                    /* per unit the texture's descriptor, as numbers */
    float row[64][4];
};
const struct pc_city_ahead* pc_city_ahead_next(void);   /* draw thread: the oldest one, NULL = none (now); .. */
void pc_city_ahead_done(void);                          /* .. it is taken */
void pc_city_ahead_allow(int on);                       /* render thread: is there room for the textures of more materials? */
/* render thread: as pc_city_learned, for what was learned ahead: only while the material is still that content */
void pc_city_learned_ahead(uint32_t material, uint32_t pass, uint64_t key, uint32_t pipeline, const uint32_t tex[PC_CITY_MAT_TEX],
                           const void* rows, uint32_t nrow);

/* where a vertex program's constant comes from: one per constant register it reads */
enum { CITY_C_NONE = 0, CITY_C_MVP, CITY_C_WORLD, CITY_C_NORMAL, CITY_C_INVTRANS, CITY_C_VIEWPROJ, CITY_C_CAMERA,
       CITY_C_MATERIAL, CITY_C_CELL };
struct city_const { uint8_t kind, row; };               /* row of the matrix / of the material's rows */
struct city_attr  { uint8_t attr, fmt, offset, pad; };  /* fmt: CITY_F_* */
enum { CITY_F_SNORM16X4 = 1, CITY_F_FLOAT16X2, CITY_F_FLOAT16X4, CITY_F_FLOAT32X2, CITY_F_FLOAT32X3, CITY_F_FLOAT32X4,
       CITY_F_UNORM8X4, CITY_F_CMP };       /* CMP: 11:11:10 signed in one uint, x lowest; / 1023, 1023, 511 */
#define PC_CITY_ATTRS 12u
struct city_layout { uint32_t nattr, stride; struct city_attr a[PC_CITY_ATTRS]; };
/* a drawing kind: one material class in one pass with one vertex layout */
struct city_shader {
    uint32_t class_ea, pass, layout, nconst_rows;       /* nconst_rows: rows of its material constants */
    uint32_t job_ea;                                    /* the pass block job 204 draws this class with */
    uint32_t flags;                                     /* bit 0: object positions are taken relative to the view's camera first */
    uint16_t slot[64]; struct city_const con[64]; uint32_t ncon;        /* constant register -> source */
};
const struct city_shader* pc_city_shader(uint32_t shader);              /* NULL = no such */
const struct city_layout* pc_city_layout(uint32_t layout);

/* ---- what the walk leaves out (R1c) ------------------------------------------------------------------------------- *
 * entry_ea: the 16-byte draw entry {flags, drawable record, transform and sector index, material} the game's lists name
 * (first word of a list item). 1 = the city draws this entry in this pass at marks of this generation, so the walk, job
 * 204 and the draw registry leave it out of views built for it. Lock-free, any thread; always 0 for generation 0 and for
 * CITY_GENERATION_TRIAL. */
#define PC_CITY_OWNS_AT 1
int  pc_city_owns_at(uint32_t entry_ea, uint32_t pass, uint32_t generation);
int  pc_city_owns(uint32_t entry_ea, uint32_t pass);    /* the same for the newest generation: for logs and tests */
void pc_city_set_drawing(uint32_t pass, int on);        /* the culling's word that it draws a pass, or no longer: for the log */

/* ---- numbers for the log ------------------------------------------------------------------------------------------ */
struct pc_city_stats {
    uint32_t meshes, instances, materials, textures, buckets;
    uint32_t refused_dynamic, refused_format, refused_material, refused_memory, thrown_out;
    uint64_t vertex_bytes, index_bytes, texture_bytes, budget_bytes;
    uint32_t sources, entries, refused_distance;        /* refused_distance: several distance conditions round different centres */
    uint32_t guard_checked, guard_changed, unlearned, owned[CITY_PASS_COUNT];
    uint32_t frames_late;                               /* frames that put the changes off: another thread was at the records */
    /* KEEPING: held without a user now; found again; made for the first time (all but the first two: since the start) */
    uint32_t mats_kept, geoms_kept, mats_back, geoms_back, mats_new, geoms_new, mats_dropped, geoms_dropped, mats_moved;
    uint32_t mats_ahead, kinds, kinds_off;              /* AHEAD: learned without a draw; kinds known; those it does not work for */
};
void pc_city_stats_get(struct pc_city_stats* out);

/* ---- the Vulkan part (only where vulkan.h is included first) ------------------------------------------------------- */
#ifdef VK_VERSION_1_0
struct pc_city_vk_buffers {
    VkBuffer     mesh, instance;                /* city_mesh[], city_instance[]: storage buffers */
    VkDeviceSize mesh_bytes, instance_bytes;
    VkBuffer     material, constants;           /* city_material[], float4 rows */
    VkDeviceSize material_bytes, constants_bytes;
    VkBuffer     vertex, index;                 /* the city's geometry; index type is VK_INDEX_TYPE_UINT16 */
    VkDeviceSize vertex_bytes, index_bytes;
    int          bindless;                      /* 1: one texture table for all buckets; 0: a texture set per bucket */
};
int  pc_city_vk_buffers_get(struct pc_city_vk_buffers* out);        /* 0 = nothing on the GPU yet */
/* Nothing to do here: the frame's copies of changed records and the finished geometry are recorded in front of its first
 * command (pc_city_vk.inc cv_upload), before any culling. Kept as the place in the culling where they must be done by. */
void pc_city_vk_sync(VkCommandBuffer cmd);
/* Before the first bucket of a pass (index + vertex buffers, view constants, the visible list), then per bucket.
 * visible: the culling's buffer of instance ids: a draw's firstInstance is its place in it, so the vertex shader reads
 * instance = visible[gl_InstanceIndex] and copies of one mesh can share one draw (instanceCount > 1).
 * pc_city_vk_bind_bucket: 0 = its pipeline is not ready yet, leave the bucket out. */
int  pc_city_vk_bind_pass(VkCommandBuffer cmd, uint32_t pass, VkBuffer visible, VkDeviceSize visible_offset, VkDeviceSize visible_bytes);
int  pc_city_vk_bind_bucket(VkCommandBuffer cmd, uint32_t pass, uint32_t bucket);
#endif

#ifdef __cplusplus
}
#endif
#endif
