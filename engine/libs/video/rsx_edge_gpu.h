/*
 * ps3recomp - Edge Geometry segments made on the GPU (PS3RECOMP_EDGE_GPU)
 *
 * Edge Geometry is the PS3 SDK's SPU geometry library: an SPU job takes mesh
 * segments, decompresses, skins and packs their vertices into an output ring
 * in RSX local memory, and writes each segment's draw into a hole the PPU left
 * in the command buffer. A title's port can hand the per-vertex part of that
 * work to the GPU: the job keeps its control flow (claims, ring allocation,
 * labels, the hole's commands) and, per segment it supports,
 *   - snapshots the segment's inputs into the upload ring (rsx_edge_api.alloc),
 *   - skips the per-vertex work and the vertex PUT,
 *   - publishes a record keyed by the ring offset of the segment's vertices
 *     (rsx_edge_api.publish) before the hole's commands go out;
 * every other segment clears that key (rsx_edge_api.clear) and runs as before.
 * The draw engine finds the record at the draw whose vertex arrays point at
 * the key, binds the attributes the record makes from a second vertex binding
 * (a GPU arena the backend's compute pass fills), and fetches the others as
 * usual. The compute pass repeats the SPU's float rules exactly
 * (vulkan/rsx_vk_edge_glsl.h).
 *
 * PS3RECOMP_EDGE_GPU: 0 (default) = off, nothing of this runs; 1 = the GPU
 * path; 2 = check: the CPU path draws, the GPU path runs on the same inputs and
 * the results are compared word by word ([edge-gpu] check lines). A backend
 * without the capability (edge_init NULL or failing) leaves the mode 0.
 *
 * (edge3) Parts B and C, PS3RECOMP_EDGE_GPU_CACHE (default 1 in modes 1 and 2;
 * 0 = part A exactly; PS3_LIVEAB can flip it): the static inputs of a segment
 * live in caches keyed by guest EA + size, validated by rsx_wtrack (the pages
 * are write-protected when an entry is filled; an entry is used only while
 * every page is still protected with the versions seen at the fill, anything
 * else refills it). Streams (vertex streams A / B, skin weights) are copied
 * once into a region of the buffer the compute pass reads (rsx_edge_api.stream);
 * index lists are kept as the job's decompressed big-endian u16 words in host
 * memory (ilookup / ifill) and the draw engine builds its index buffer from
 * them instead of the ring (where the job no longer PUTs them). Mode 1 then
 * skips the job's DMA of those streams; mode 2 keeps the DMA and checks the
 * cached bytes against it.
 *
 * Title-neutral: the segment layouts are Edge's (the SDK's formats), the job
 * addresses and its ABI stay in the title's native rewrite.
 */
#ifndef PS3RECOMP_RSX_EDGE_GPU_H
#define PS3RECOMP_RSX_EDGE_GPU_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RSX_EDGE_API_VERSION 2u

/* Output formats the GPU path makes (Edge's built-in compression ids). */
enum {
    RSX_EDGE_OUT_F3 = 0,        /* position float x3: 12 bytes a vertex           */
    RSX_EDGE_OUT_F3_2CMP = 1,   /* position float x3 + two X11Y11Z10: 20 bytes    */
    RSX_EDGE_OUT_F3_CMP = 2     /* (fe1) position float x3 + one X11Y11Z10 (a normal): 16 bytes; a custom descriptor
                                 * the job packs with its generic packer 0x8458. Its arena vertex is format 1's
                                 * (three 16-byte slots, the third unused), so the draw engine's key needs no new bit */
};
/* Segment flags. */
#define RSX_EDGE_F_TANGENT  0x001u  /* stream B (a second unit vector) present       */
#define RSX_EDGE_F_SKIN     0x002u  /* skinned (else the decompressed values as is)  */
#define RSX_EDGE_F_MULTI    0x004u  /* four bones a vertex (else one)                */
#define RSX_EDGE_F_RENORM   0x008u  /* unit vectors renormalised after the skinning  */
#define RSX_EDGE_F_COFACTOR 0x010u  /* the normals through the cofactor matrix       */
#define RSX_EDGE_F_XFNORM   0x020u  /* the normals through the 3x3 (uniform types)   */
#define RSX_EDGE_F_XFTAN    0x040u  /* the tangents through the 3x3                  */
#define RSX_EDGE_F_NOFF     0x080u  /* positions moved along the normal (noff)       */
#define RSX_EDGE_F_WORDS    0x100u  /* debug: the inputs are the RSX words already   */
#define RSX_EDGE_F_CHECK    0x200u  /* mode 2: the CPU's words follow the inputs     */

/* One segment, 128 bytes. Offsets o_* are from up_off; all input words are the
 * SPU's (big-endian streams as the job read them, matrices converted to host
 * order floats by the snapshot). */
typedef struct rsx_edge_seg {
    uint32_t key;        /* RSX local-memory offset of the segment's vertices        */
    uint32_t nverts;
    uint32_t outfmt;     /* RSX_EDGE_OUT_*                                           */
    uint32_t flags;      /* RSX_EDGE_F_*                                             */
    uint32_t up_off;     /* byte offset of the inputs in the upload ring (16-aligned) */
    uint32_t up_len;
    uint64_t up_end;     /* the allocation's end as a running position (not wrapped)  */
    uint32_t o_a;        /* stream A: 9 bytes a vertex (u16 x 3 position, 24-bit unit vector) */
    uint32_t o_b;        /* stream B: 3 bytes a vertex (24-bit unit vector)           */
    uint32_t o_w;        /* weights: 8 bytes a vertex (weight, bone) x 4, or 1 (bone) */
    uint32_t o_m;        /* matrices: 12 floats each (the job's 48-byte layout)       */
    uint32_t o_cpu;      /* mode 2: the engine's copy of the CPU's words (its heap)    */
    uint32_t nmat;
    uint32_t bits;       /* position bit count                                        */
    uint32_t noff;       /* normal-offset weight (float bits)                          */
    int32_t  X[4];       /* position offsets                                           */
    uint32_t serial;     /* set by publish / check                                     */
    uint32_t bk[2];      /* the backend's: the job's arena vec4 base, its words base   */
    /* (edge3) part B: the stream-cache entries the record reads (~0 = none): A, B, weights. With any of them
     * up_off is 0 and o_a / o_b / o_w / o_m are byte offsets in the whole buffer. */
    uint32_t sent[3];
    /* (edge3) part C: the segment's index area in the ring (its RSX local offset), the count, and the
     * index-cache entry with its fill id: nidx = 0 = the ring holds the indexes (the job PUT them). */
    uint32_t ikey, nidx, ient, iid_lo, iid_hi;
    uint32_t cflags;     /* RSX_EDGE_CF_* */
} rsx_edge_seg;
#define RSX_EDGE_CF_B 0x1u    /* (edge3) the streams come from the stream cache, not the upload ring */
#define RSX_EDGE_NOENT 0xFFFFFFFFu

/* What a draw takes from a record (rsx_edge_gpu_draw_find). */
typedef struct rsx_edge_draw {
    rsx_edge_seg seg;    /* a copy                                                   */
    uint32_t b1mask;     /* vertex attributes from the arena                          */
    uint8_t  b1slot[16]; /* their 16-byte slot in an arena vertex                     */
} rsx_edge_draw;

/* (edge3) A stream the cache holds (rsx_edge_api.stream). */
typedef struct rsx_edge_sref {
    uint32_t off;        /* byte offset of the copy in the buffer the compute pass reads */
    uint32_t ent;        /* the entry (the draw marks it in use)                          */
    uint32_t meta;       /* kind 0: the largest selector nibble of the 9-byte records; 1: of the 3-byte ones;
                          * 2 (weights): the largest bone of the (weight, bone) pairs with a weight, | the
                          * largest byte << 16 (the one-bone form)                                          */
    uint32_t pad;
    const uint8_t* host; /* mode 2: the cache's host copy of the bytes (the module checks it), else NULL */
} rsx_edge_sref;
enum { RSX_EDGE_K_A = 0, RSX_EDGE_K_B, RSX_EDGE_K_W, RSX_EDGE_K_IDX };
/* (edge3) An index list the cache holds (ilookup / ifill). */
typedef struct rsx_edge_iref {
    const uint8_t* list; /* nidx big-endian u16: what the job's index PUT would have written */
    uint64_t id;         /* unique per fill */
    uint32_t ent, nidx;
} rsx_edge_iref;
/* (edge3) the module's counters (rsx_edge_api.cnote) */
enum { RSX_EDGE_N_PLAN_B = 0, RSX_EDGE_N_LATE, RSX_EDGE_N_SKIPPED_BYTES, RSX_EDGE_N_AUDIT_S, RSX_EDGE_N_AUDIT_S_BAD,
       RSX_EDGE_N_AUDIT_I, RSX_EDGE_N_AUDIT_I_BAD, RSX_EDGE_N_IDX_SKIP, RSX_EDGE_N_IDX_FILL, RSX_EDGE_N_NOPLAN,
       /* (fe1) part D, the native loop (PS3RECOMP_EDGE_GPU_NATIVE): segments it made, loop passes it left to the job's
        * lifted loop, segments it claimed and handed to the job's path after all, its checks (2 / 3) and what they found */
       RSX_EDGE_N_NAT_SEG, RSX_EDGE_N_NAT_DECL, RSX_EDGE_N_NAT_REST, RSX_EDGE_N_NAT_JOBS, RSX_EDGE_N_NAT_CHK,
       RSX_EDGE_N_NAT_BAD, RSX_EDGE_N_NAT_RACE, RSX_EDGE_N_NAT_LABEL, RSX_EDGE_N_NAT_FREE_CHK, RSX_EDGE_N_NAT_FREE_BAD,
       RSX_EDGE_N_NAT_TSC,   /* (fe1) PS3RECOMP_EDGE_NATIVE_TSC=1: TSC cycles inside the native loop (its passes) */
       RSX_EDGE_N_N };

/* The module's interface (rsx_edge_gpu_api()). Every function may be called
 * from any SPU thread. */
typedef struct rsx_edge_api {
    uint32_t version;    /* RSX_EDGE_API_VERSION */
    uint32_t size;       /* sizeof(rsx_edge_api) */
    /* 0 off, 1 GPU, 2 check: the effective mode (0 until a capable backend is up). */
    int   (*mode)(void);
    /* `bytes` of the upload ring for one segment's inputs: a host pointer and the
     * record's up_off / up_end filled in, or NULL (ring full: the segment runs on
     * the CPU). */
    void* (*alloc)(uint32_t bytes, rsx_edge_seg* seg);
    /* Mode 1: the segment is the GPU's; the record (copied) answers draws at seg->key. */
    void  (*publish)(const rsx_edge_seg* seg);
    /* Mode 1: the CPU made the segment at `key` (its draws read the ring). */
    void  (*clear)(uint32_t key);
    /* Mode 2: compare the GPU's result with the CPU's packed words (big-endian, stride x nverts bytes; copied). */
    void  (*check)(const rsx_edge_seg* seg, const void* cpu_words, uint32_t bytes);
    /* The window of RSX local offsets the keys live in (the job's output rings). */
    void  (*window)(uint32_t lo, uint32_t hi);
    /* Counters for the module's report: a reason why a segment ran on the CPU. */
    void  (*note)(uint32_t reason);
    /* ---- version 2 (edge3): parts B and C ---- */
    /* 1 = new segments use the caches (PS3RECOMP_EDGE_GPU_CACHE, PS3_LIVEAB; write tracking on). */
    int   (*cache_on)(void);
    /* Mode 2: 1 = a record made now is checked (the sampled frames), 0 = make none. Mode 1: 1. */
    int   (*sampled)(void);
    /* The guest bytes [ea, ea+bytes) resident: 1 and *r, or 0 (no room, not trackable: the caller copies as before). */
    int   (*stream)(uint32_t ea, uint32_t bytes, uint32_t kind, rsx_edge_sref* r);
    /* The decompressed list of the index stream [ea, ea+bytes) (nidx indexes, flavor = the job's index format):
     * 1 = cached (*r); 2 = not yet: the stream's pages are armed, the caller lets the job make the list and
     * hands it to ifill (or iabandon) with r->ent; 0 = not cacheable now. */
    int   (*ilookup)(uint32_t ea, uint32_t bytes, uint32_t nidx, uint32_t flavor, rsx_edge_iref* r);
    /* r as ilookup returned it (2): the list made (nidx big-endian u16) -> 1 and r is the cached list, or 0. */
    int   (*ifill)(rsx_edge_iref* r, const uint8_t* be16, uint32_t nidx);
    void  (*iabandon)(const rsx_edge_iref* r);
    /* Counters for the report (RSX_EDGE_N_*). */
    void  (*cnote)(uint32_t what, uint64_t n);
    /* ---- (st1) the odd draws' parity, PS3RECOMP_EDGE_GPU_ODD: added at the end with the version unchanged (a module
     * built before has a smaller table and never calls them; a module built with them checks the engine's size) ---- */
    /* 1 = an odd draw read a GPU segment of the mesh whose stream A is at `ea`: keep its segments on the SPU path */
    int   (*odd)(uint32_t ea);
    /* a kept segment's PUT: its first `n` (<= 256) packed bytes, about to land in the ring at `key` (the check) */
    void  (*oddput)(uint32_t key, const void* words, uint32_t n);
    /* ---- (fe1) part D: job 223's loop as native code, PS3RECOMP_EDGE_GPU_NATIVE (PS3_LIVEAB can flip it); appended
     * with the version unchanged like st1's two (a module checks the table's size before it calls it) ---- */
    /* 0 = the job's lifted loop with the hooks above (edge3's path), 1 = native, 2 = check (the lifted loop does the work
     * and the native predicts each segment's ring allocation, hole and record, compared), 3 = native and checked
     * segments mixed (the lifted path then also runs after native segments) */
    int   (*native)(void);
} rsx_edge_api;
/* NULL when the engine has no Edge GPU support compiled in. */
const rsx_edge_api* rsx_edge_gpu_api(void);

/* ---- engine side (rsx_edge_gpu.c, the draw engine, the backend) ---------- */

/* What the backend's edge_init hands back. */
typedef struct rsx_edge_mem {
    void*    upload;      /* mapped, host-coherent upload ring                       */
    uint32_t upload_size;
    uint32_t cache_size;  /* (edge3) bytes past the ring in the same buffer: the stream cache (0 = none) */
} rsx_edge_mem;

/* Effective mode (cheap: one load). */
extern int g_rsx_edge_mode;
/* Called once by the draw engine after the backend is up: reads the switch and
 * asks the backend (edge_init) for its capability. */
void rsx_edge_gpu_setup(int (*edge_init)(void* user, rsx_edge_mem* mem), void* user);
/* The draw engine at a draw: is attribute 0's array a GPU segment? key = its
 * local offset. Fills *d and returns 1 when a valid record answers. */
int  rsx_edge_gpu_find(uint32_t key, rsx_edge_seg* out);
/* Is `key` inside the window (a candidate at all)? */
int  rsx_edge_gpu_in_window(uint32_t key);
/* Backend: the running upload position as of now (for the slot's retire mark),
 * and a slot's completion with the mark taken at its submit. */
uint64_t rsx_edge_gpu_upload_head(void);
void rsx_edge_gpu_retire(uint64_t upto);
/* (edge3) Backend: a submission of the frame's command buffer is about to go (returns its sequence number), and
 * the completion of the one with sequence `seq` (every earlier one is complete too). */
uint64_t rsx_edge_gpu_submitting(void);
void rsx_edge_gpu_completed_seq(uint64_t seq);
/* (edge3) Backend / draw engine: the record's cache entries are read by the submission after the current one
 * (a draw bound now, or a check queued now). */
void rsx_edge_gpu_use(const rsx_edge_seg* seg);
/* (edge3) The draw engine: the index list a record names (NULL when gone: never while the record is drawable). */
const uint8_t* rsx_edge_gpu_ilist(const rsx_edge_seg* seg);
/* Backend: up to `max` queued check records (mode 2), copied out. */
uint32_t rsx_edge_gpu_take_checks(rsx_edge_seg* out, uint32_t max);
/* Backend: a check's result (words = the GPU's pass-1 words, host order). */
void rsx_edge_gpu_check_result(const rsx_edge_seg* seg, const uint32_t* words);
/* The upload ring's host base (the backend's mapping). */
const uint8_t* rsx_edge_gpu_upload_base(void);
/* Counters (draw engine / backend), printed with the 5 s report. */
enum { RSX_EDGE_C_DRAW = 0, RSX_EDGE_C_DRAW_VERTS, RSX_EDGE_C_MISS_FMT, RSX_EDGE_C_MISS_RANGE,
       RSX_EDGE_C_MISS_SHAPE, RSX_EDGE_C_STALE, RSX_EDGE_C_DISPATCH_SEGS, RSX_EDGE_C_DISPATCH_VERTS,
       RSX_EDGE_C_ARENA_FULL, RSX_EDGE_C_DBG_WORDS, RSX_EDGE_C_RING_CPU, RSX_EDGE_C_NO_B1, RSX_EDGE_C_FOREIGN,
       RSX_EDGE_C_IDX_DRAW, RSX_EDGE_C_IDX_IDX, RSX_EDGE_C_IDX_MISS, RSX_EDGE_C_IDX_GONE, RSX_EDGE_C_N };
void rsx_edge_gpu_count(int which, uint64_t n);
/* The 5 s report (draw engine, once a frame). */
void rsx_edge_gpu_frame(void);
/* (st1) the caches' fills since the start (count, ns on every thread): the HITCH line's eg= */
void rsx_edge_gpu_fill_totals(unsigned long long* n, unsigned long long* ns);
/* PS3RECOMP_EDGE_GPU_DBG=words:<lo>-<hi>: the draw engine makes a record of the job's own output words for every
 * ring draw (the module's hooks not needed): tests the binding, the arena and the decode against mode 0's picture. */
int rsx_edge_gpu_dbg_words(void);
/* ... and its upload allocation (any thread). */
void* rsx_edge_gpu_alloc(uint32_t bytes, rsx_edge_seg* seg);
/* The CMP (X11Y11Z10) decode the engine's vertex fetch makes, for the arena:
 * x[0..2047] (the 11-bit field), y = x, z[0..1023]. */
void rsx_edge_gpu_cmp_table(float* x2048, float* z1024);

#ifdef __cplusplus
}
#endif
#endif /* PS3RECOMP_RSX_EDGE_GPU_H */
