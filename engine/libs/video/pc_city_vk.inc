/* pc_city_vk.inc -- the city registry's Vulkan part (pc_city.h), included once by rsx_vulkan_backend.c, behind vk_city.inc.
 *
 * BUFFERS. Vertices, indices, mesh and instance records, materials and rows each have one device-local buffer, made once at
 * the first frame that can. Everything goes there through one ring of host memory: the registry's worker copies geometry
 * into the ring at any time (cv_write), and once per present, in front of the frame's first command, the copies are
 * recorded with the records that changed (cv_frame). Nothing is uploaded while a pass is drawn. A record a frame still
 * reads is never written with another meaning (pc_city.h, GENERATIONS), so no frame needs a copy of its own.
 *
 * PIPELINES. A city pipeline is one of the backend's (its programs' texts, its render state) with one drawing kind of the
 * registry: the vertex program rewritten to find its object by itself, the fragment program with bindless textures or, on
 * a device without them, as it is with a texture set per material. They are built on a thread of their own; until one is
 * there its materials count as not drawable and the old path draws them.
 *
 * LEARNING. The old path's draw of an object the registry knows is followed by city_learn (PCR_OP_CITY): what is bound then
 * is the material: pipeline, textures, samplers, fragment constants. Only draws into the same number of targets as the
 * pass's last mark count. A learned material holds its textures: one the engine lets go or replaces makes the material
 * unlearned, and the texture itself goes when no draw list names the material any more.
 *
 * THREADS. cv_write / cv_done: the registry's worker. cv_worker: the pipelines. city_holds: any. The rest: the
 * backend's thread, or the presenting one while the backend's is idle. */
#include "pc_city_core.h"
#include "pc_city_hlsl.h"
#include "../../include/ps3emu/pc_stats.h"
extern uint32_t (* volatile g_wws_draw_learn)(uint32_t entry_ea, uint32_t pass, uint32_t in1_ea);    /* libs/spurs/wws_njob.h */

#define CV_PIPES   2048u
#define CV_JOBS    (2u * CV_PIPES)
#define CV_KEEP    (2u << 20)       /* of the ring, for the records: geometry never takes it */
#define CV_SETS    16u              /* visible lists named in one frame (a list that grew takes a new one) */
#define CV_RING    4u               /* frames a set or a piece of the ring waits: VK_FIF_MAX + 2 */
#define CV_TRIES   2000u            /* draws of a material that could not be learned before it is given up */
#define CV_OWN     3072u            /* textures only the city has at most: the backend's table holds the engine's 4096 + 6144 too */
#define CV_OTHERS  200u             /* draws of one whose pictures are not the ones it was read with, before it is learned without being kept */
#define CV_VARIANTS 4u              /* of a pipeline: depth clamp (bit 0), into the multisampled twins (bit 1) */
enum { CV_VTX, CV_IDX, CV_MESH, CV_INST, CV_MAT, CV_ROWS, CV_BUFS };

typedef struct {
    u32 be;                         /* the backend's pipeline it was seen as last, 0 = that one is gone */
    u32 shader, rt_count, tex_mask, mflags;
    rsx_be_render_state rs;
    u64 hv, hf;                     /* the texts' hashes */
    char *vs, *fs;                  /* the worker's, freed once translated; depth-only: both NULL */
    int depth_only;
    VkShaderModule mvs, mfs; vk_sc_key kvs, kfs;
    struct city_vs_info info;
    u32 want;                       /* bit c: the variant c was asked for (under s_cvj.lk): depth clamp | 2 multisampled */
    volatile u32 done;              /* bit c: it is there */
    volatile int failed;
    const char* volatile why;
    int known;                      /* its materials know what it does to their meshes (mflags): it may be drawn */
    VkPipeline p[CV_VARIANTS];
    u32 ca;                         /* its entry in the table of pc_city_recipes.inc + 1: p[] are that one's */
    rsx_be_render_state id;         /* rs, without what makes no difference */
} cv_pipe;
extern void (*g_pc_city_say_pipe)(uint32_t pipeline, char* out, size_t n);       /* pc_city_cull.c, PS3_PC_CITY_AT */
static void cv_say_pipe(uint32_t i, char* out, size_t n);
typedef struct { u16 h[RSX_MAX_TEXTURES], slot[RSX_MAX_TEXTURES]; u32 pipe; u8 on; u16 own; VkDescriptorSet set; } cv_hold;      /* own: units whose picture is the material's by content */
typedef struct { u8 buf; u64 src, dst, n; } cv_copy;

static struct {
    int state;                      /* 0 not yet, 1 up, -1 off */
    int bindless;
    struct pc_city_vk_buffers b;
    vk_buffer buf[CV_BUFS], ring;
    /* the ring: positions only grow; [tail, head) is in use */
    city_lock lk;
    u64 head, tail, busy, first;    /* busy: where the worker writes just now, ~0 = nowhere; first: where the oldest of in[] lies */
    cv_copy *in, *out; u32 nin, capin, capout;
    u64 seq; volatile u64 done_seq;
    struct { u64 head; u32 serial; } mark[CV_RING * 2u]; u32 m0, m1;
    struct city_material* mats; u32 mats_gen;       /* what the GPU has */
    /* sets */
    VkDescriptorSetLayout sl; VkPipelineLayout pl; VkDescriptorPool pool;
    struct { u32 serial, n; VkDescriptorSet set[CV_SETS]; VkBuffer buf[CV_SETS]; VkDeviceSize bytes[CV_SETS]; } s[CV_RING];
    VkDeviceSize sb_align, ub_align, sb_max;
    VkDescriptorPool mpool; u32 mpool_left;         /* without bindless: a set 0 per material and pass */
    VkDescriptorSet* mfree; u32* mfree_at; u32 nmfree, capmfree;
    /* pipelines */
    cv_pipe* pipe; u32 npipe, nknown, z[2];         /* z: the depth-only ones, + 1 (z[1] two-sided) */
    int zcull, zface, zfront;       /* the one culling the depth-only pipelines have */
    struct { u32 n, clamps; } seen[CITY_PASS_COUNT];        /* the pass's marks: targets + 1, variants */
    /* materials */
    cv_hold* hold[CITY_PASS_COUNT]; u16* tries;
    u32 *wait, nwait, capwait;      /* materials whose pipeline has no mflags yet: material | pass << 31 */
    volatile int stale;
    u32 *drop, ndrop, capdrop;      /* textures nobody holds any more */
    rsx_be_sampler_desc probe; VkSampler probe_s;
    u64 n_copy, n_bytes, n_inline, n_learn, n_never, n_later, n_unlearn, n_ahead, n_noahead[3];      /* left to a draw: its pipeline, another picture there, a picture not to be had */
    /* PS3_PC_CITY_KEEP (pc_city.h, KEEPING) */
    u64 n_piece, n_other;           /* ranges in the copies; draws whose picture was not the one the material was read with */
    u32 own_n; u64 own_kb;          /* textures only the city still has: the engine let them go */
    u64 t_sum, t_max; u32 t_n;      /* what the city costs the presenting thread, ns */
    const char* last_never;
    PFN_vkCmdCopyBuffer copy; PFN_vkCmdUpdateBuffer update;
} s_cv;
static u16 s_cv_cnt[VK_ENG_MAX_OBJ];                /* per texture: the learned materials that name it */
static u8  s_cv_flag[VK_ENG_MAX_OBJ];               /* 1: it holds another picture now or left the engine's table; 2: its release waits;
                                                     * 4: (KEEPING) the picture for its bytes is another now (a texture pack, HD textures) */
static u16 s_cv_alien[VK_ENG_MAX_OBJ];              /* (KEEPING) per texture: the holds where it is not the material's own by content */
extern volatile u64 g_vk_city_tex_kb;               /* vk_vram.inc: how much of them the card has room for */

/* the pipelines' thread */
static struct { city_lock lk; u32 q[CV_JOBS], n; volatile int quit, run; } s_cvj;

#include "pc_city_ring.inc"

/* the frame's copies, gathered: one command per buffer in the end, neighbours as one range (PS3_PC_CITY_KEEP) */
static struct { VkBufferCopy* r; u32 n, cap; } s_cvg[CV_BUFS];
static int cv_region_by_dst(const void* a, const void* b)
{
    const VkBufferCopy *x = (const VkBufferCopy*)a, *y = (const VkBufferCopy*)b;
    return (x->dstOffset > y->dstOffset) - (x->dstOffset < y->dstOffset);
}
static int cv_gather(u32 buf, u64 src, u64 dst, u64 n)
{
    if (s_cvg[buf].n) {
        VkBufferCopy* q = &s_cvg[buf].r[s_cvg[buf].n - 1u];
        if (q->srcOffset + q->size == src && q->dstOffset + q->size == dst) { q->size += n; return 1; }
    }
    if (s_cvg[buf].n == s_cvg[buf].cap) {
        const u32 nc = s_cvg[buf].cap ? 2u * s_cvg[buf].cap : 1024u;
        VkBufferCopy* q = (VkBufferCopy*)realloc(s_cvg[buf].r, nc * sizeof *q);
        if (!q) return 0;
        s_cvg[buf].r = q; s_cvg[buf].cap = nc;
    }
    s_cvg[buf].r[s_cvg[buf].n++] = (VkBufferCopy){ src, dst, n };
    return 1;
}
static void cv_gather_flush(u32 buf)
{
    enum { MOST = 1024 };                               /* (a command is one record of the recording worker's ring) */
    for (u32 i = 0; i < s_cvg[buf].n; i += MOST) {
        const u32 n = s_cvg[buf].n - i < MOST ? s_cvg[buf].n - i : MOST;
        s_cv.copy(s_vk.cmd, s_cv.ring.buf, s_cv.buf[buf].buf, n, s_cvg[buf].r + i);
        s_cv.n_copy++; s_cv.n_piece += n;
    }
    s_cvg[buf].n = 0;
}
/* copies of one buffer, gathered into as few commands as they fit */
static struct { u32 buf, n; VkBufferCopy r[256]; } s_cvb;
static void cv_flush(void)
{
    if (s_cvb.n) { s_cv.copy(s_vk.cmd, s_cv.ring.buf, s_cv.buf[s_cvb.buf].buf, s_cvb.n, s_cvb.r); s_cv.n_copy++; }
    s_cvb.n = 0;
}
static void cv_region(u32 buf, u64 src, u64 dst, u64 n)
{
    if (pc_city_keep() && cv_gather(buf, src, dst, n)) return;
    if (s_cvb.n && s_cvb.buf == buf) {
        VkBufferCopy* q = &s_cvb.r[s_cvb.n - 1u];
        if (q->srcOffset + q->size == src && q->dstOffset + q->size == dst) { q->size += n; return; }
    }
    if (s_cvb.n == 256u || s_cvb.buf != buf) cv_flush();
    s_cvb.buf = buf;
    s_cvb.r[s_cvb.n++] = (VkBufferCopy){ src, dst, n };
}
/* n bytes of a record buffer: through the ring, or inside the command buffer while the ring is full (never left out: the
 * registry counts them as there) */
static void cv_put(u32 buf, u64 dst, const void* src, u64 n)
{
    s_cv.n_bytes += n;
    while (n) {
        u64 part = n < (1u << 20) ? n : (1u << 20);
        city_lock_take(&s_cv.lk);
        const u64 at = cv_ring_take(part, 0);
        city_lock_give(&s_cv.lk);
        if (at != ~0ull) {
            memcpy((u8*)s_cv.ring.ptr + at % s_cv.ring.size, src, part);
            cv_region(buf, at % s_cv.ring.size, dst, part);
        } else {
            if (part > 65536u) part = 65536u;
            cv_flush(); cv_gather_flush(buf);
            s_cv.update(s_vk.cmd, s_cv.buf[buf].buf, dst, part, src);
            s_cv.n_inline++;
        }
        src = (const u8*)src + part; dst += part; n -= part;
    }
}
/* ids whose 64-byte records changed, runs of neighbours together */
static void cv_records(u32 buf, const void* rec, const u32* id, u32 n)
{
    if (pc_city_keep()) {                               /* in order; up to 8 unchanged ones between are the same bytes again */
        for (u32 i = 0; i < n; ) {
            u32 k = 1;
            while (i + k < n && id[i + k] - id[i + k - 1u] <= 9u && id[i + k] - id[i] < 8192u) k++;
            cv_put(buf, 64ull * id[i], (const u8*)rec + 64ull * id[i], 64ull * (id[i + k - 1u] - id[i] + 1u));
            i += k;
        }
        return;
    }
    for (u32 i = 0; i < n; ) {
        u32 k = 1;
        while (i + k < n && k < 4096u && id[i + k] == id[i] + k) k++;
        cv_put(buf, 64ull * id[i], (const u8*)rec + 64ull * id[i], 64ull * k);
        i += k;
    }
}
/* (in the backend's own command order) everything that is new, in front of the frame's first command */
static void cv_upload(void)
{
    if (vk_begin()) return;                             /* (it all stays marked: again at the next present) */
    vk_barrier_all();                                   /* frames before this one still read these buffers */
    s_cvb.n = 0;
    /* the geometry the worker brought */
    u32 n; u64 seq; const cv_copy* const q = cv_in_swap(&n, &seq);
    for (u32 i = 0; i < n; i++) { cv_region(q[i].buf, q[i].src, q[i].dst, q[i].n); s_cv.n_bytes += q[i].n; }
    /* the records */
    const struct pc_city_view* v = pc_city_view_get();
    struct city_changed ch; city_changed_get(&ch);
    cv_records(CV_MESH, v->meshes, ch.mesh, ch.nmesh);
    cv_records(CV_INST, v->instances, ch.inst, ch.ninst);
    for (u32 i = 0; i < ch.nmat; i++) cv_put(CV_MAT, (u64)ch.mat[i] * sizeof v->materials[0], &v->materials[ch.mat[i]], sizeof v->materials[0]);
    city_changed_clear();
    struct city_rows rw; city_rows_take(&rw);
    for (u32 i = 0; i < rw.nrun; i++) cv_put(CV_ROWS, 16ull * rw.run[i][0], rw.row[rw.run[i][0]], 16ull * (rw.run[i][1] - rw.run[i][0]));
    if (pc_city_keep()) s_cv.mats_gen = v->generation;
    else if (v->generation != s_cv.mats_gen) {
        s_cv.mats_gen = v->generation;
        for (u32 i = 1; i < v->material_count; i++)
            if (memcmp(&s_cv.mats[i], &v->materials[i], sizeof s_cv.mats[i])) {
                s_cv.mats[i] = v->materials[i];
                cv_put(CV_MAT, (u64)i * sizeof s_cv.mats[i], &s_cv.mats[i], sizeof s_cv.mats[i]);
            }
    }
    cv_flush();
    for (u32 b = 0; b < CV_BUFS; b++) {
        if (s_cvg[b].n > 1u && b <= CV_IDX) qsort(s_cvg[b].r, s_cvg[b].n, sizeof *s_cvg[b].r, cv_region_by_dst);
        cv_gather_flush(b);
    }
    t_vk_cmd_seq++; t_vk_other++;                       /* (copies vk_barrier_all does not know of) */
    vk_barrier_all();
    cv_ring_mark(g_vk_frame_serial);
    __atomic_store_n(&s_cv.done_seq, seq, __ATOMIC_RELEASE);
}

/* ---- pipelines --------------------------------------------------------------------------------------------------------------- */
static u64 cv_hash(const char* s)
{
    u64 h = 0xCBF29CE484222325ull;
    for (; *s; s++) h = (h ^ (u8)*s) * 0x100000001B3ull;
    return h;
}
static void cv_job(u32 i, u32 clamp)                    /* variant `clamp` of pipeline i, once */
{
    city_lock_take(&s_cvj.lk);
    cv_pipe* e = &s_cv.pipe[i];
    if (!(e->want >> clamp & 1u) && s_cvj.n < CV_JOBS) { e->want |= 1u << clamp; s_cvj.q[s_cvj.n++] = i << 2 | clamp; }
    city_lock_give(&s_cvj.lk);
}
#include "pc_city_pipes.inc"
static VkFormat cv_format(u32 attr, u32 fmt)
{
    switch (fmt) {
    case CITY_F_SNORM16X4: return attr ? VK_FORMAT_R16G16B16A16_SNORM : VK_FORMAT_R16G16B16A16_SINT;     /* (positions: / 32767 in the program) */
    case CITY_F_FLOAT16X2: return VK_FORMAT_R16G16_SFLOAT;
    case CITY_F_FLOAT16X4: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case CITY_F_FLOAT32X2: return VK_FORMAT_R32G32_SFLOAT;
    case CITY_F_FLOAT32X3: return VK_FORMAT_R32G32B32_SFLOAT;
    case CITY_F_FLOAT32X4: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case CITY_F_UNORM8X4:  return VK_FORMAT_R8G8B8A8_UNORM;
    case CITY_F_CMP:       return VK_FORMAT_R32_UINT;
    }
    return VK_FORMAT_UNDEFINED;
}
#include "pc_city_recipes.inc"
static const char* cv_translate(cv_pipe* e, u32* spv, char* log, u32 log_size)      /* NULL = its modules are there */
{
    const char* why = NULL;
    if (e->depth_only) return (e->mvs = cp_module(k_city_depth_vs, RSX_SHADER_STAGE_VERTEX, spv, log, log_size, &e->kvs)) != VK_NULL_HANDLE ? NULL : "the depth-only program";
    const struct city_shader* S = pc_city_shader(e->shader);
    const struct city_layout* L = S ? pc_city_layout(S->layout) : NULL;
    if (!L) return "no such kind";
    char* tv = city_vs_hlsl(e->vs, S, L, &e->info, &why);
    char* tf = !tv ? NULL : s_cv.bindless ? vk_bl_fs_hlsl_why(e->fs, s_bl.nt, s_bl.ns, &why) : vk_hlsl_unarray(e->fs);
    if (tf) why = NULL;                                 /* (it names the step it is at, also when none failed) */
    if (tv && !why && !(e->mvs = cp_module(tv, RSX_SHADER_STAGE_VERTEX, spv, log, log_size, &e->kvs))) why = "vertex translation";
    const char* const fs = tf ? tf : s_cv.bindless ? NULL : e->fs;
    if (tv && !why && !(fs && (e->mfs = cp_module(fs, RSX_SHADER_STAGE_FRAGMENT, spv, log, log_size, &e->kfs)) != VK_NULL_HANDLE)) why = "fragment translation";
    free(tv); free(tf);
    if (!tv && !why) why = "no memory";
    return why;
}
static int cv_build(cv_pipe* e, u32 clamp)
{
    cp_pipe d; memset(&d, 0, sizeof d);
    d.vs = e->kvs; d.fs = e->kfs; d.rs = e->rs; d.rt_count = e->rt_count; d.clamp = clamp; d.bindless = (u32)s_cv.bindless;
    if (!e->depth_only) {
        d.stride = pc_city_layout(pc_city_shader(e->shader)->layout)->stride; d.nattr = e->info.n;
        for (u32 i = 0; i < e->info.n; i++) { d.at[i].format = (u32)cv_format(e->info.in[i].attr, e->info.in[i].fmt); d.at[i].offset = e->info.in[i].offset; }
    }
    const VkPipeline p = cp_pipeline(&d, e->mvs, e->mfs);
    if (!p) return 0;
    e->p[clamp] = p;
    return 1;
}
static void cv_work(u32 job, u32* spv, char* log, u32 log_size)
{
    cv_pipe* e = &s_cv.pipe[job >> 2]; const u32 clamp = job & 3u;
    if (e->failed) return;
    if (e->ca) { ca_work(e, clamp, spv, log, log_size); return; }
    if (!e->mvs) {
        log[0] = 0;
        const char* why = cv_translate(e, spv, log, log_size);
        free(e->vs); free(e->fs); e->vs = e->fs = NULL;
        if (why) { e->why = why; __atomic_store_n(&e->failed, 1, __ATOMIC_RELEASE); return; }
    }
    if (!cv_build(e, clamp)) { e->why = "the driver refused the pipeline"; __atomic_store_n(&e->failed, 1, __ATOMIC_RELEASE); return; }
    __atomic_or_fetch(&e->done, 1u << clamp, __ATOMIC_ACQ_REL);
}
#ifdef _WIN32
static DWORD WINAPI cv_worker(LPVOID a)
#else
static void* cv_worker(void* a)
#endif
{
    (void)a;
    city_thread_is_low();
    u32* spv = (u32*)malloc((size_t)VK_SPV_WORDS * 4u);
    char log[2048];
    const int ahead = s_ca.on > 0;                      /* (the title makes them: pc_city_recipes.inc) */
    if (spv && ahead) { char path[VK_SC_PATH]; if (vk_sc_join(path, sizeof path, s_sc.dir, "city_pipes.bin") == 0) (void)remove(path); }
    else if (spv) cp_open();
    while (spv && !__atomic_load_n(&s_cvj.quit, __ATOMIC_ACQUIRE)) {
        u32 job = ~0u;
        city_lock_take(&s_cvj.lk);
        if (s_cvj.n) { job = s_cvj.q[0]; memmove(s_cvj.q, s_cvj.q + 1, --s_cvj.n * sizeof s_cvj.q[0]); }
        city_lock_give(&s_cvj.lk);
        if (job != ~0u) { cv_work(job, spv, log, sizeof log); continue; }
        if (ahead) ca_save(0); else if (cp_ahead()) continue;
#ifdef _WIN32
        Sleep(10);
#else
        { struct timespec t = { 0, 10000000 }; nanosleep(&t, NULL); }
#endif
    }
    ca_save(1);
    free(spv);
    __atomic_store_n(&s_cvj.run, 0, __ATOMIC_RELEASE);
    return 0;
}
static int cv_worker_start(void)
{
    __atomic_store_n(&s_cvj.run, 1, __ATOMIC_RELEASE);
#ifdef _WIN32
    HANDLE h = CreateThread(NULL, 4u << 20, cv_worker, NULL, 0, NULL);
    if (h) { CloseHandle(h); return 1; }
#else
    pthread_t t; pthread_attr_t at;
    pthread_attr_init(&at); pthread_attr_setstacksize(&at, 4u << 20);
    const int rc = pthread_create(&t, &at, cv_worker, NULL);
    pthread_attr_destroy(&at);
    if (rc == 0) { pthread_detach(t); return 1; }
#endif
    __atomic_store_n(&s_cvj.run, 0, __ATOMIC_RELEASE);
    return 0;
}
/* the registry asks (its lock held): can this pipeline draw? */
static int cv_pipe_ready(uint32_t i, uint32_t shader)
{
    if (i >= s_cv.npipe) return 0;
    const cv_pipe* e = &s_cv.pipe[i];
    const struct city_shader* S = pc_city_shader(shader);
    const u32 need = S && S->pass < CITY_PASS_COUNT ? s_cv.seen[S->pass].clamps : 0u;
    return e->known && need && (__atomic_load_n(&e->done, __ATOMIC_ACQUIRE) & need) == need;
}
/* the city pipeline of the backend's pipeline id in a drawing kind; ~0 = none, *why says why (NULL: not now) */
/* the texture units a fragment program reads. Its declarations say nothing: all 16 at once, as an array or one by one */
static u32 cv_tex_used(const char* fs)
{
    u32 m = 0;
    for (const char* q = fs; (q = strstr(q, "rsx_tex")) != NULL; ) {
        q += 7;
        const int arr = *q == '[';
        const char* d = q + arr;
        if (*d < '0' || *d > '9') { if (arr) return (1u << RSX_MAX_TEXTURES) - 1u; continue; }
        char* e; const unsigned long u = strtoul(d, &e, 10);
        if (!strncmp(e + (arr && *e == ']'), " : register", 11)) continue;
        if (u < RSX_MAX_TEXTURES) m |= 1u << u;
    }
    return m;
}
static void cv_state_id(rsx_be_render_state* o, const rsx_be_render_state* rs, u32 rt_count)
{
    *o = *rs;
    if (s_ca.on <= 0) return;                           /* (before pc_city_recipes.inc every register counted) */
    o->alpha_test_enable = o->alpha_test_enable != 0u; o->alpha_func = o->alpha_ref_raw = o->alpha_ref_format = o->rt_fp16 = 0u;
    if (vk_pw_canon_on()) vk_pw_canon(o, rt_count);
}
static u32 cv_pipe_get(u32 id, u32 shader, const char** why)
{
    const vk_eng_pipe* P = &s_epipe[id - 1u];
    *why = NULL;
    for (u32 i = 0; i < s_cv.npipe; i++) if (s_cv.pipe[i].be == id && s_cv.pipe[i].shader == shader) return i;
    if (!P->dm_text || !P->dm_fs_text) { *why = "no program text"; return ~0u; }
    if (P->skin || P->sblend || P->fbf_mask || P->fbf_in) { *why = "skinned, signed blend or framebuffer fetch"; return ~0u; }
    if (P->rs.blend_enable || P->rs.blend_mrt) { *why = "blended"; return ~0u; }
    if (P->rs.depth_bounds) { *why = "depth bounds"; return ~0u; }
    if (!P->rs.depth_test) { *why = "no depth test"; return ~0u; }
    u32 mf = 0;
    if ((*why = city_fs_refused(P->dm_fs_text, &mf)) != NULL) return ~0u;
    const u64 hv = cv_hash(P->dm_text), hf = cv_hash(P->dm_fs_text);
    rsx_be_render_state rid; cv_state_id(&rid, &P->rs, P->rt_count);
    for (u32 i = 0; i < s_cv.npipe; i++) {
        cv_pipe* e = &s_cv.pipe[i];
        if (!e->depth_only && e->shader == shader && e->hv == hv && e->hf == hf && e->rt_count == P->rt_count && !memcmp(&e->id, &rid, sizeof rid)) { e->be = id; return i; }
    }
    if (s_cv.npipe >= CV_PIPES) { *why = "the pipeline table is full"; return ~0u; }
    cv_pipe* e = &s_cv.pipe[s_cv.npipe];
    memset(e, 0, sizeof *e);
    const size_t nv = strlen(P->dm_text) + 1u, nf = strlen(P->dm_fs_text) + 1u;
    e->vs = (char*)malloc(nv); e->fs = (char*)malloc(nf);
    if (!e->vs || !e->fs) { free(e->vs); free(e->fs); return ~0u; }
    memcpy(e->vs, P->dm_text, nv); memcpy(e->fs, P->dm_fs_text, nf);
    e->be = id; e->shader = shader; e->rt_count = P->rt_count; e->rs = P->rs; e->id = rid; e->hv = hv; e->hf = hf;
    ca_ask(e, P);
    e->tex_mask = cv_tex_used(e->fs);
    e->mflags = mf | (P->rs.cull_enable ? 0u : CITY_MESH_TWOSIDED);
    return s_cv.npipe++;
}
/* the two depth-only pipelines, once the main picture's marks and the first pipeline that can use them are known */
static void cv_depth_pipes(const cv_pipe* like)
{
    if (s_cv.z[0] || s_cv.npipe + 2u > CV_PIPES) return;
    for (u32 two = 0; two < 2u; two++) {
        cv_pipe* e = &s_cv.pipe[s_cv.npipe];
        memset(e, 0, sizeof *e);
        e->depth_only = 1; e->shader = PC_CITY_NONE; e->rt_count = like->rt_count;
        e->rs.depth_test = e->rs.depth_write = 1; e->rs.depth_func = 0x0203u;    /* LEQUAL */
        e->rs.cull_enable = !two; e->rs.cull_face = like->rs.cull_face; e->rs.front_face = like->rs.front_face;
        ca_ask(e, NULL);
        s_cv.z[two] = ++s_cv.npipe;
        for (u32 c = 0; c < CV_VARIANTS; c++) if (s_cv.seen[CITY_PASS_MAIN].clamps >> c & 1u) cv_job(s_cv.z[two] - 1u, c);
    }
    s_cv.zcull = 1; s_cv.zface = (int)like->rs.cull_face; s_cv.zfront = (int)like->rs.front_face;
}
/* a pipeline is translated: what the depth-first draws need to know of its materials. Its position must be the depth-only
 * program's to the last bit, and its own depth test must let an equal depth pass. */
static void cv_know(cv_pipe* e)
{
    const struct city_shader* S = pc_city_shader(e->shader);
    if (!e->depth_only && S && S->pass == CITY_PASS_MAIN && !(e->mflags & CITY_MESH_ALPHATEST)) {
        int fit = e->info.pos && e->rs.depth_write && e->rs.depth_func == 0x0203u && !e->rs.alpha_test_enable;
        if (fit && e->rs.cull_enable) {
            if (!s_cv.zcull) cv_depth_pipes(e);
            fit = s_cv.zcull && s_cv.zface == (int)e->rs.cull_face && s_cv.zfront == (int)e->rs.front_face;
        }
        if (!fit) e->mflags |= CITY_MESH_ALPHATEST;
    }
    e->known = 1;
}
/* per present: pipelines the thread has finished */
static void cv_pipes_frame(void)
{
    if (s_cv.nknown == s_cv.npipe && !s_cv.nwait) return;
    u32 all = 1;
    for (u32 i = s_cv.nknown; i < s_cv.npipe; i++) {
        cv_pipe* e = &s_cv.pipe[i];
        if (__atomic_load_n(&e->failed, __ATOMIC_ACQUIRE) && !e->known) {
            e->known = -1;
            const struct city_shader* S = pc_city_shader(e->shader);
            VK_LOG("[city] a pipeline cannot be the city's (class %08X, %s): its objects stay with the old path\n", S ? S->class_ea : 0u, e->why);
            city_pipeline_failed(i);
        } else if (!e->known && __atomic_load_n(&e->done, __ATOMIC_ACQUIRE)) cv_know(e);     /* (e->info is there behind it) */
        if (e->known && all) s_cv.nknown = i + 1u; else all = 0;
    }
    u32 w = 0;
    for (u32 k = 0; k < s_cv.nwait; k++) {
        const u32 m = s_cv.wait[k] & 0x7FFFFFFFu, p = s_cv.wait[k] >> 31;
        const cv_hold* h = &s_cv.hold[p][m];
        if (!h->on) continue;
        if (s_cv.pipe[h->pipe].known == 0) { s_cv.wait[w++] = s_cv.wait[k]; continue; }
        if (s_cv.pipe[h->pipe].known > 0 && s_cv.pipe[h->pipe].mflags) city_mat_flags(m, s_cv.pipe[h->pipe].mflags);
    }
    s_cv.nwait = w;
}
/* the backend lets a pipeline go: its id may be another's now */
static void cv_pipeline_gone(u32 id)
{
    for (u32 i = 0; i < s_cv.npipe; i++) if (s_cv.pipe[i].be == id) s_cv.pipe[i].be = 0;
}

/* ---- the start --------------------------------------------------------------------------------------------------------------- */
/* What a city pipeline is made with besides its programs, once: from vk_ca_start, before a title worker makes the first, or
 * from cv_start. 0 = the city is off here. The backend's thread. */
static int cv_layouts(void)
{
    if (s_cv.pl) return 1;
    if (s_cv.state < 0 || !pc_city_on() || !s_city_on || !pc_city_cull_mode() || !vk_city_ms_ok() || !s_g.set_layout) return 0;
    VkPhysicalDeviceProperties p; pvkGetPhysicalDeviceProperties(s_vk.phys, &p);
    if (p.limits.maxPerStageDescriptorStorageBuffers < 6u || p.limits.maxPushConstantsSize < CITY_PUSH_BYTES) {
        VK_LOG("[city] this GPU has too few storage buffers per stage (%u): the old path draws everything\n", p.limits.maxPerStageDescriptorStorageBuffers);
        return 0;
    }
    (void)vk_dmg_init();                                /* (makes the bindless table with it) */
    s_cv.bindless = vk_bl_usable();
    static const VkShaderStageFlags vs = VK_SHADER_STAGE_VERTEX_BIT;
    VkDescriptorSetLayoutBinding b[6];
    for (u32 i = 0; i < 6u; i++)
        b[i] = (VkDescriptorSetLayoutBinding){ i, i == 2u ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                                               vs | (i ? 0u : VK_SHADER_STAGE_FRAGMENT_BIT), NULL };
    const VkDescriptorSetLayoutCreateInfo lci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 6, .pBindings = b };
    if (pvkCreateDescriptorSetLayout(s_vk.device, &lci, NULL, &s_cv.sl) != VK_SUCCESS) return 0;
    const VkDescriptorSetLayout sets[3] = { s_g.set_layout, s_cv.sl, s_bl.sl };
    const VkPushConstantRange pc = { VK_SHADER_STAGE_VERTEX_BIT, 0, CITY_PUSH_BYTES };
    const VkPipelineLayoutCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = s_cv.bindless ? 3u : 2u,
                                             .pSetLayouts = sets, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc };
    return pvkCreatePipelineLayout(s_vk.device, &pci, NULL, &s_cv.pl) == VK_SUCCESS;
}
static int cv_sets_make(void)
{
    const VkDescriptorPoolSize ps[2] = { { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 5u * CV_RING * CV_SETS }, { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, CV_RING * CV_SETS } };
    const VkDescriptorPoolCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = CV_RING * CV_SETS, .poolSizeCount = 2, .pPoolSizes = ps };
    if (pvkCreateDescriptorPool(s_vk.device, &dci, NULL, &s_cv.pool) != VK_SUCCESS) return 0;
    for (u32 f = 0; f < CV_RING; f++) for (u32 i = 0; i < CV_SETS; i++) {
        const VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = s_cv.pool, .descriptorSetCount = 1, .pSetLayouts = &s_cv.sl };
        if (pvkAllocateDescriptorSets(s_vk.device, &ai, &s_cv.s[f].set[i]) != VK_SUCCESS) return 0;
    }
    return 1;
}
static void cv_forgotten(uint32_t material, uint32_t passes);
static void cv_stop(void);
static int cv_bind_depth(VkCommandBuffer cmd, uint32_t two, VkBuffer visible, VkDeviceSize offset, VkDeviceSize bytes);
static void cv_start(void)
{
    if (!pc_city_on() || !s_city_on || !pc_city_cull_mode() || !vk_city_ms_ok()) { s_cv.state = -1; return; }
    if (!s_g.on || !s_g.set_layout || !s_vk.eng_active || !vk_batch_on() || !vk_batch_shadow()) return;     /* not yet */
    s_cv.state = -1;
    VkPhysicalDeviceProperties p; pvkGetPhysicalDeviceProperties(s_vk.phys, &p);
    s_cv.sb_align = p.limits.minStorageBufferOffsetAlignment; s_cv.ub_align = p.limits.minUniformBufferOffsetAlignment; s_cv.sb_max = p.limits.maxStorageBufferRange;
    s_cv.copy = (PFN_vkCmdCopyBuffer)vk_city_gdpa(s_vk.device, "vkCmdCopyBuffer");
    s_cv.update = (PFN_vkCmdUpdateBuffer)vk_city_gdpa(s_vk.device, "vkCmdUpdateBuffer");
    s_cv.state = 0;
    if (!cv_layouts() || !s_cv.copy || !s_cv.update) { s_cv.state = -1; return; }
    s_cv.state = -1;
    s_cv.busy = ~0ull;
    /* the budget: 1/128 of the card's memory for the vertices. The whole loaded city takes 1 to 3 MB of them (the four cells
     * measured from memory images), so even the smallest is room to spare; what does not fit stays with the old path */
    const u32 vram = vk_vram_device_local_mb();
    u32 vmb = vram / 128u < 16u ? 16u : vram / 128u > 64u ? 64u : vram / 128u;
    if (pc_city_keep()) {                               /* and what the game has dropped: 1/64, so 32 MB on a 2 GB card, 128 on 8 */
        vmb = vram / 64u < 16u ? 16u : vram / 64u > 192u ? 192u : vram / 64u;
        while (vmb > 16u && ((VkDeviceSize)vmb << 20) > s_cv.sb_max) vmb /= 2u;
        city_keep_limit(s_cv.bindless ? CITY_CAP_MAT / 4u * 3u : 3072u);       /* (without bindless textures: a set each, of 4096) */
    }
    const VkDeviceSize size[CV_BUFS] = { (VkDeviceSize)vmb << 20, (VkDeviceSize)(vmb / 4u) << 20, (VkDeviceSize)CITY_CAP_MESH * 64u, (VkDeviceSize)CITY_CAP_INST * 64u,
                                         (VkDeviceSize)CITY_CAP_MAT * sizeof(struct city_material), ((VkDeviceSize)CITY_CAP_ROWS + CITY_FS_ROWS) * 16u };
    const VkBufferUsageFlags sb = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkDeviceSize sum = 0;
    for (u32 i = 0; i < CV_BUFS; i++) {
        const VkBufferUsageFlags use = i == CV_IDX ? VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT
                                     : sb | (i == CV_VTX ? VK_BUFFER_USAGE_VERTEX_BUFFER_BIT : 0u) | (i == CV_ROWS ? VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT : 0u);
        if (size[i] > s_cv.sb_max || vk_create_device_buffer(&s_cv.buf[i], size[i], use)) goto fail;
        sum += size[i];
    }
    if (vk_create_host_buffer(&s_cv.ring, 16u << 20, VK_BUFFER_USAGE_TRANSFER_SRC_BIT) || !s_cv.ring.coherent) goto fail;
    s_cv.mats = (struct city_material*)calloc(CITY_CAP_MAT, sizeof *s_cv.mats);
    s_cv.pipe = (cv_pipe*)calloc(CV_PIPES, sizeof *s_cv.pipe);
    s_cv.tries = (u16*)calloc((size_t)CITY_CAP_MAT * CITY_PASS_COUNT, sizeof *s_cv.tries);
    /* what the pipelines' thread needs and may not make: the passes; the translator's fingerprint (the programs' keys) */
    for (u32 k = 1; k <= RSX_BE_MAX_COLOR_TARGETS; k++) (void)vk_eng_render_pass(k);
    if (s_sc.on && !s_sc.fp_done && s_g.spv) vk_sc_fingerprint(s_g.spv, VK_SPV_WORDS);
    for (u32 k = 0; k < CITY_PASS_COUNT; k++) if (!(s_cv.hold[k] = (cv_hold*)calloc(CITY_CAP_MAT, sizeof(cv_hold)))) goto fail;
    if (!s_cv.mats || !s_cv.pipe || !s_cv.tries || !cv_sets_make() || !cv_worker_start()) goto fail;
    s_cv.b = (struct pc_city_vk_buffers){ s_cv.buf[CV_MESH].buf, s_cv.buf[CV_INST].buf, size[CV_MESH], size[CV_INST], s_cv.buf[CV_MAT].buf, s_cv.buf[CV_ROWS].buf,
                                          size[CV_MAT], size[CV_ROWS], s_cv.buf[CV_VTX].buf, s_cv.buf[CV_IDX].buf, size[CV_VTX], size[CV_IDX], s_cv.bindless };
    __atomic_store_n(&s_cv.state, 1, __ATOMIC_RELEASE);
    city_set_bindless(s_cv.bindless);
    city_set_pipeline_ready(cv_pipe_ready);
    city_set_forgotten(cv_forgotten);
    { static const struct pc_city_depth_ops z = { cv_bind_depth }; pc_city_cull_depth_ops(&z); }
    { const struct pc_city_memory m = { size[CV_VTX], size[CV_IDX], cv_write, cv_done, NULL }; pc_city_set_memory(&m); }
    pc_city_src_start();
    g_wws_draw_learn = pc_city_wants;
    g_pc_city_say_pipe = cv_say_pipe;
    VK_LOG("[city] the static city's buffers: %u MB vertices, %u MB indices, %.0f MB in all; materials %s\n", vmb, vmb / 4u, (double)sum / 1048576.0,
           s_cv.bindless ? "read their textures by number (bindless)" : "have a texture set each (no bindless textures here)");
    return;
fail:
    VK_LOG("[city] no memory for the static city's buffers: the old path draws everything\n");
    cv_stop();
}
/* the device is idle */
static void cv_stop(void)
{
    g_wws_draw_learn = NULL;
    city_set_forgotten(NULL); city_set_pipeline_ready(NULL); pc_city_cull_depth_ops(NULL);
    __atomic_store_n(&s_cvj.quit, 1, __ATOMIC_RELEASE);
    while (__atomic_load_n(&s_cvj.run, __ATOMIC_ACQUIRE)) {
#ifdef _WIN32
        Sleep(1);
#else
        struct timespec t = { 0, 1000000 }; nanosleep(&t, NULL);
#endif
    }
    while (cv_ring_close()) {                           /* the registry's worker out of the ring, and no longer in */
#ifdef _WIN32
        Sleep(1);
#else
        struct timespec t = { 0, 1000000 }; nanosleep(&t, NULL);
#endif
    }
    for (u32 i = 0; i < s_cv.npipe; i++) {
        cv_pipe* e = &s_cv.pipe[i];
        for (u32 c = 0; c < CV_VARIANTS; c++) if (e->p[c] && !e->ca) pvkDestroyPipeline(s_vk.device, e->p[c], NULL);
        if (e->mvs) pvkDestroyShaderModule(s_vk.device, e->mvs, NULL);
        if (e->mfs) pvkDestroyShaderModule(s_vk.device, e->mfs, NULL);
        free(e->vs); free(e->fs);
    }
    s_cv.npipe = 0;
    ca_close();
    cp_close();
    if (s_cv.mpool) pvkDestroyDescriptorPool(s_vk.device, s_cv.mpool, NULL);
    if (s_cv.pool) pvkDestroyDescriptorPool(s_vk.device, s_cv.pool, NULL);
    if (s_cv.pl) pvkDestroyPipelineLayout(s_vk.device, s_cv.pl, NULL);
    if (s_cv.sl) pvkDestroyDescriptorSetLayout(s_vk.device, s_cv.sl, NULL);
    s_cv.mpool = s_cv.pool = VK_NULL_HANDLE; s_cv.pl = VK_NULL_HANDLE; s_cv.sl = VK_NULL_HANDLE;
    for (u32 i = 0; i < CV_BUFS; i++) vk_buffer_free_idle(&s_cv.buf[i]);
    vk_buffer_free_idle(&s_cv.ring);
    memset(&s_cv.b, 0, sizeof s_cv.b);
}

/* ---- drawing ----------------------------------------------------------------------------------------------------------------- */
int pc_city_vk_buffers_get(struct pc_city_vk_buffers* out)
{
    if (s_cv.state <= 0) return 0;
    *out = s_cv.b;
    return 1;
}
void pc_city_vk_sync(VkCommandBuffer cmd) { (void)cmd; }        /* (the records went up in front of the frame: cv_upload) */

static VkDescriptorSet cv_set1(VkBuffer visible, VkDeviceSize bytes)
{
    const u32 now = g_vk_frame_serial, f = now % CV_RING;
    if (s_cv.s[f].serial != now) { s_cv.s[f].serial = now; s_cv.s[f].n = 0; }
    for (u32 i = 0; i < s_cv.s[f].n; i++) if (s_cv.s[f].buf[i] == visible && s_cv.s[f].bytes[i] == bytes) return s_cv.s[f].set[i];
    if (s_cv.s[f].n == CV_SETS || !bytes || bytes > s_cv.sb_max) return VK_NULL_HANDLE;
    const u32 i = s_cv.s[f].n++;
    s_cv.s[f].buf[i] = visible; s_cv.s[f].bytes[i] = bytes;
    const VkDescriptorBufferInfo bi[6] = { { s_cv.buf[CV_ROWS].buf, 0, VK_WHOLE_SIZE }, { s_cv.buf[CV_INST].buf, 0, VK_WHOLE_SIZE }, { visible, 0, bytes },
                                           { s_cv.buf[CV_MESH].buf, 0, VK_WHOLE_SIZE }, { s_cv.buf[CV_MAT].buf, 0, VK_WHOLE_SIZE }, { s_cv.buf[CV_VTX].buf, 0, VK_WHOLE_SIZE } };
    VkWriteDescriptorSet w[6];
    for (u32 k = 0; k < 6u; k++)
        w[k] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s_cv.s[f].set[i], .dstBinding = k, .descriptorCount = 1,
                                       .descriptorType = k == 2u ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi[k] };
    pvkUpdateDescriptorSets(s_vk.device, 6, w, 0, NULL);
    return s_cv.s[f].set[i];
}
int pc_city_vk_bind_pass(VkCommandBuffer cmd, uint32_t pass, VkBuffer visible, VkDeviceSize offset, VkDeviceSize bytes)
{
    (void)pass;
    const struct city_cull_view* v = pc_city_cull_view_now();
    if (s_cv.state <= 0 || !v || (s_cv.sb_align && offset % s_cv.sb_align) || offset > 0xFFFFFFFFull) return 0;
    const VkDescriptorSet set = cv_set1(visible, bytes);
    if (!set) return 0;
    const VkDescriptorSet two[2] = { set, s_bl.set };
    const u32 dyn = (u32)offset;
    pvkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_cv.pl, 1, s_cv.bindless ? 2u : 1u, two, 1, &dyn);
    const VkDeviceSize zero = 0;
    pvkCmdBindVertexBuffers(cmd, 0, 1, &s_cv.buf[CV_VTX].buf, &zero);
    pvkCmdBindIndexBuffer(cmd, s_cv.buf[CV_IDX].buf, 0, VK_INDEX_TYPE_UINT16);
    float pc[CITY_PUSH_BYTES / 4u];
    memcpy(pc, v->vp, 64); memcpy(pc + 16, v->cam, 12); pc[19] = 0.0f; memcpy(pc + 20, v->xf, 32);
    pvkCmdPushConstants(cmd, s_cv.pl, VK_SHADER_STAGE_VERTEX_BIT, 0, CITY_PUSH_BYTES, pc);
    return 1;
}
static void cv_say_pipe(uint32_t i, char* out, size_t n)
{
    if (i >= s_cv.npipe) { snprintf(out, n, "pipeline %u?", i); return; }
    const cv_pipe* e = &s_cv.pipe[i];
    snprintf(out, n, "pipeline %u%s%s targets %u cull %u face %04X front %04X depth %u/%u %04X alpha test %u blend %u vs %016llX fs %016llX", i, e->failed ? " FAILED" : "", e->known > 0 ? "" : " not known",
             e->rt_count, (u32)e->rs.cull_enable, (u32)e->rs.cull_face, (u32)e->rs.front_face, (u32)e->rs.depth_test, (u32)e->rs.depth_write, (u32)e->rs.depth_func,
             (u32)e->rs.alpha_test_enable, (u32)e->rs.blend_enable, (unsigned long long)e->hv, (unsigned long long)e->hf);
}
static u32 cv_variant_now(u32 ms) { return (s_e2.depth_clamp && s_vk_depth_clamp_ok ? 1u : 0u) | (ms ? 2u : 0u); }
static VkPipeline cv_variant(u32 i)                     /* of the pass that is drawn; NULL = not there (asked for) */
{
    const u32 c = cv_variant_now(s_ct.ms);
    if (i >= s_cv.npipe || s_cv.pipe[i].rt_count != s_ct.n) return VK_NULL_HANDLE;
    if (__atomic_load_n(&s_cv.pipe[i].done, __ATOMIC_ACQUIRE) >> c & 1u) return s_cv.pipe[i].p[c];
    cv_job(i, c);
    return VK_NULL_HANDLE;
}
int pc_city_vk_bind_bucket(VkCommandBuffer cmd, uint32_t pass, uint32_t bucket)
{
    const struct pc_city_view* v = pc_city_view_get();
    if (s_cv.state <= 0 || pass >= CITY_PASS_COUNT || bucket >= v->bucket_count[pass]) return 0;
    const struct city_bucket* B = &v->buckets[pass][bucket];
    const VkPipeline p = cv_variant(B->pipeline);
    if (!p) return 0;
    if (!s_cv.bindless) {                               /* the material's own textures and constants */
        const u32 m = B->texture_set;
        if (m >= CITY_CAP_MAT || !s_cv.hold[pass][m].on || !s_cv.hold[pass][m].set) return 0;
        const struct city_material* M = pc_city_material(m);
        if (!M) return 0;
        const u32 dyn[2] = { 0u, 16u * city_mat_fs_row(m, pass) };
        pvkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_cv.pl, 0, 1, &s_cv.hold[pass][m].set, 2, dyn);
    }
    pvkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    return 1;
}
/* the depth-only draws in front of the main picture's: the pass's own offset, as its draws have it */
static int cv_bind_depth(VkCommandBuffer cmd, uint32_t two, VkBuffer visible, VkDeviceSize offset, VkDeviceSize bytes)
{
    const u32 z = s_cv.state > 0 ? s_cv.z[two != 0] : 0u;
    const VkPipeline p = z ? cv_variant(z - 1u) : VK_NULL_HANDLE;
    if (!p || !pc_city_vk_bind_pass(cmd, CITY_PASS_MAIN, visible, offset, bytes)) return 0;
    pvkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    pvkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 0);
    pvkCmdSetDepthBias(cmd, s_e2.bias_const + pc_city_push(), 0.0f, s_e2.bias_slope);
    return 1;
}

/* a mark came: what its pass draws into. The pipelines are made for that, before anything is learned */
static void cv_unlearn_all(u32 pass, u32 keep_n)        /* the pass's materials; keep_n: not those drawn into so many targets */
{
    const u32 n = pc_city_view_get()->material_count;
    for (u32 m = 1; m < n; m++) {
        const cv_hold* h = &s_cv.hold[pass][m];
        if (h->on && s_cv.pipe[h->pipe].rt_count != keep_n) { pc_city_unlearn(m); s_cv.n_unlearn++; }
    }
}
static void cv_mark(u32 pass)
{
    if (s_cv.state <= 0 || pass >= CITY_PASS_COUNT) return;
    const u32 n = s_eng_bound.nrt, c = cv_variant_now(vk_city_ms_now());
    if (s_cv.seen[pass].n == n + 1u && (s_cv.seen[pass].clamps >> c & 1u)) return;
    if (!n || !vk_eng_render_pass(n) || (c & 2u && !vk_ms_render_pass(n))) return;
    if (s_cv.seen[pass].n != n + 1u) {
        s_cv.seen[pass].n = n + 1u;
        cv_unlearn_all(pass, n);
        for (u32 k = 0; k < 2u && pass == CITY_PASS_MAIN; k++) s_cv.z[k] = 0;       /* (made again with the next pipeline that fits) */
        if (pass == CITY_PASS_MAIN) s_cv.zcull = 0;
    }
    s_cv.seen[pass].clamps |= 1u << c;
    for (u32 i = 0; i < s_cv.npipe; i++) {
        const cv_pipe* e = &s_cv.pipe[i];
        const struct city_shader* S = pc_city_shader(e->shader);
        if (e->rt_count == n && (e->depth_only ? pass == CITY_PASS_MAIN : S && S->pass == pass)) cv_job(i, c);
    }
}

/* ---- learning ---------------------------------------------------------------------------------------------------------------- */
static int cv_holds(u32 texture) { return texture < VK_ENG_MAX_OBJ && __atomic_load_n(&s_cv_cnt[texture], __ATOMIC_ACQUIRE) != 0; }
/* (KEEPING: the engine follows the game's memory for the textures that are not a material's by content only; the others stay
 * what they are, and the registry's worker follows their memory) */
static int vk_eng_city_holds(void* user, u32 texture) { (void)user; return cv_holds(texture) && (!pc_city_keep() || __atomic_load_n(&s_cv_alien[texture], __ATOMIC_RELAXED)); }
/* cv_frame has to look: 1 = at the flags, 2 = every picture is another one now. Never lowered here: the 2 may still wait */
static void cv_stale(int v)
{
    int was = __atomic_load_n(&s_cv.stale, __ATOMIC_RELAXED);
    while (was < v && !__atomic_compare_exchange_n(&s_cv.stale, &was, v, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) { }
}
static void vk_eng_city_stale(void* user, u32 texture)
{
    (void)user;
    if (pc_city_keep() && (texture >> 31)) {            /* the engine makes other pictures of the same bytes now: this one's, or (~0) all */
        const u32 t = texture & 0x7FFFFFFFu;
        if (texture == ~0u) cv_stale(2);
        else if (cv_holds(t)) { __atomic_or_fetch(&s_cv_flag[t], (u8)4, __ATOMIC_ACQ_REL); cv_stale(1); }
        return;
    }
    if (!cv_holds(texture)) return;
    __atomic_or_fetch(&s_cv_flag[texture], (u8)1, __ATOMIC_ACQ_REL);
    if (pc_city_keep()) {                               /* (a texture's picture never changes: the materials that have it by content still do; */
        pc_city_src_textures(0);                        /* the worker looks whether their blocks' memory shows something else now) */
        if (!s_cv_alien[texture]) return;
    }
    cv_stale(1);
}
static u32 cv_tex_kb(u32 h)
{
    const vk_eng_obj* o = &s_eobj[h];
    if (o->im.tkb) return o->im.tkb;
    const u64 n = o->block ? (u64)((o->w + 3u) / 4u) * ((o->h + 3u) / 4u) * o->block : (u64)o->w * o->h * (o->bpp ? o->bpp : 4u);
    return (u32)(n * (o->faces ? o->faces : 1u) * 4u / 3u >> 10) + 1u;
}
/* the engine releases a texture: 1 = not now, a learned material still draws with it */
static int cv_release_later(u32 h)
{
    if (!cv_holds(h)) return 0;
    if (!(__atomic_fetch_or(&s_cv_flag[h], (u8)3, __ATOMIC_ACQ_REL) & 2u)) { s_cv.own_n++; s_cv.own_kb += cv_tex_kb(h); }
    if (pc_city_keep() && !s_cv_alien[h]) return 1;     /* the city has it alone from now on */
    cv_stale(1);
    return 1;
}
static int cv_push(u32** p, u32* n, u32* cap, u32 v)
{
    if (*n == *cap) { const u32 nc = *cap ? 2u * *cap : 256u; u32* q = (u32*)realloc(*p, 4u * nc); if (!q) return 0; *p = q; *cap = nc; }
    (*p)[(*n)++] = v;
    return 1;
}
static void cv_set_back(VkDescriptorSet set) { if (set && s_cv.nmfree < s_cv.capmfree) { s_cv.mfree[s_cv.nmfree] = set; s_cv.mfree_at[s_cv.nmfree++] = g_vk_frame_serial; } }
/* no draw from now on names what was learned of these passes (the registry's lock is held) */
static void cv_forgotten(uint32_t m, uint32_t passes)
{
    if (m >= CITY_CAP_MAT) return;
    for (u32 p = 0; p < CITY_PASS_COUNT; p++) {
        cv_hold* h = &s_cv.hold[p][m];
        if (!(passes >> p & 1u)) continue;
        s_cv.tries[m * CITY_PASS_COUNT + p] = 0;        /* (the next material in this place starts from nothing) */
        if (!h->on) continue;
        for (u32 u = 0; u < RSX_MAX_TEXTURES; u++) {
            const u32 t = h->h[u];
            if (!t) continue;
            if (s_cv.bindless) { if (s_bl.tpin[h->slot[u]]) s_bl.tpin[h->slot[u]]--; s_bl.tused[h->slot[u]] = g_vk_frame_serial; }
            if (!(h->own >> u & 1u) && s_cv_alien[t]) s_cv_alien[t]--;
            if (__atomic_sub_fetch(&s_cv_cnt[t], (u16)1, __ATOMIC_ACQ_REL) == 0 && (__atomic_exchange_n(&s_cv_flag[t], (u8)0, __ATOMIC_ACQ_REL) & 2u)) {
                const u32 kb = cv_tex_kb(t);
                if (s_cv.own_n) s_cv.own_n--;
                s_cv.own_kb -= kb < s_cv.own_kb ? kb : s_cv.own_kb;
                (void)cv_push(&s_cv.drop, &s_cv.ndrop, &s_cv.capdrop, t);
            }
        }
        cv_set_back(h->set);
        memset(h, 0, sizeof *h);
    }
}
/* without bindless textures: the material's set 0, in the guest programs' layout */
static VkDescriptorSet cv_mat_set(const VkDescriptorImageInfo* ii, const VkDescriptorImageInfo* si, u32 use, u32 nrow)
{
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (s_cv.nmfree && g_vk_frame_serial - s_cv.mfree_at[0] > CV_RING) {
        set = s_cv.mfree[0]; s_cv.nmfree--;
        memmove(s_cv.mfree, s_cv.mfree + 1, s_cv.nmfree * sizeof *s_cv.mfree); memmove(s_cv.mfree_at, s_cv.mfree_at + 1, s_cv.nmfree * sizeof *s_cv.mfree_at);
    } else {
        enum { N = 4096 };                              /* one pool for the session: its sets go round */
        if (!s_cv.mpool) {
            const VkDescriptorPoolSize ps[3] = { { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2u * N }, { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, RSX_MAX_TEXTURES * N },
                                                 { VK_DESCRIPTOR_TYPE_SAMPLER, RSX_MAX_TEXTURES * N } };
            const VkDescriptorPoolCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = N, .poolSizeCount = 3, .pPoolSizes = ps };
            if (!s_cv.mfree) s_cv.mfree = (VkDescriptorSet*)calloc(N, sizeof *s_cv.mfree);
            if (!s_cv.mfree_at) s_cv.mfree_at = (u32*)calloc(N, sizeof *s_cv.mfree_at);
            if (!s_cv.mfree || !s_cv.mfree_at || pvkCreateDescriptorPool(s_vk.device, &ci, NULL, &s_cv.mpool) != VK_SUCCESS) return VK_NULL_HANDLE;
            s_cv.capmfree = N; s_cv.mpool_left = N;
        }
        if (!s_cv.mpool_left) return VK_NULL_HANDLE;
        const VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = s_cv.mpool, .descriptorSetCount = 1, .pSetLayouts = &s_g.set_layout };
        if (pvkAllocateDescriptorSets(s_vk.device, &ai, &set) != VK_SUCCESS) { s_cv.mpool_left = 0; return VK_NULL_HANDLE; }
        s_cv.mpool_left--;
    }
    VkDescriptorImageInfo iv[RSX_MAX_TEXTURES], is[RSX_MAX_TEXTURES];
    for (u32 u = 0; u < RSX_MAX_TEXTURES; u++) {
        iv[u] = use >> u & 1u ? ii[u] : (VkDescriptorImageInfo){ VK_NULL_HANDLE, s_vk.dummy.view, VK_IMAGE_LAYOUT_GENERAL };
        is[u] = use >> u & 1u ? si[u] : (VkDescriptorImageInfo){ s_vk.sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED };
    }
    const VkDescriptorBufferInfo bi[2] = { { s_cv.buf[CV_ROWS].buf, 0, 16u }, { s_cv.buf[CV_ROWS].buf, 0, 16u * (nrow ? nrow : 1u) } };
    const VkWriteDescriptorSet w[4] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = RSX_SPIRV_VPCONST_BINDING, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, .pBufferInfo = &bi[0] },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = RSX_SPIRV_PSCONST_BINDING, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, .pBufferInfo = &bi[1] },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = RSX_SPIRV_TEXTURE_BINDING, .descriptorCount = RSX_MAX_TEXTURES,
          .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = iv },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = RSX_SPIRV_SAMPLER_BINDING, .descriptorCount = RSX_MAX_TEXTURES,
          .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER, .pImageInfo = is } };
    pvkUpdateDescriptorSets(s_vk.device, 4, w, 0, NULL);
    return set;
}
static void cv_never(u32 m, u32 pass, const char* why)
{
    static const u32 none[PC_CITY_MAT_TEX];
    s_cv.n_never++; s_cv.last_never = why;
    pc_city_learned(m, pass, PC_CITY_NONE, none, NULL, 0);
}
/* with PS3_PC_CITY_AT: the stencil reference the old path had at its draws of the city's classes (the city takes the object's
 * own bits, 0 for a class that writes none), each pair once */
static void cv_say_stencil(u32 shader, const rsx_be_render_state* rs)
{
    static int on = -1; static u32 had[256], n;
    if (on < 0) on = getenv("PS3_PC_CITY_AT") != NULL;
    const struct city_shader* S = on ? pc_city_shader(shader) : NULL;
    if (!S || n >= 256u) return;
    const u32 k = S->class_ea << 8 ^ (s_e2.stencil_ref & 0xFFu);
    for (u32 i = 0; i < n; i++) if (had[i] == k) return;
    had[n++] = k;
    VK_LOG("[city-ref] class %08X: reference 0x%02X, stencil %u func %04X write %02X\n", S->class_ea, s_e2.stencil_ref & 0xFFu, rs->stencil_enable, rs->s_func, rs->s_write_mask);
}
/* what one material draws with in a pass, from here on: these pictures, samplers, constants. key: learned without a draw (AHEAD) */
static void cv_take(u32 m, u32 pass, u32 pi, const VkDescriptorImageInfo* ii, const VkDescriptorImageInfo* si, u16 own, u32 mask,
                    const u32* tex, const rsx_be_sampler_desc* samp, const void* rows, u32 nrow, const uint64_t* key)
{
    cv_pipe* e = &s_cv.pipe[pi];
    const u32 use = e->tex_mask;
    for (u32 u = 0; u < RSX_MAX_TEXTURES; u++) {
        if (!(use >> u & 1u)) continue;
        const u32 h = mask >> u & 1u ? tex[u] : 0u;
        if (!h || h >= VK_ENG_MAX_OBJ || s_eobj[h].kind != VK_ENG_TEXTURE || !s_eobj[h].im.view || ii[u].imageView != s_eobj[h].im.view || (s_cv_flag[h] & (own >> u & 1u ? 4u : 1u))) {
            if (key) { s_cv.n_noahead[2]++; return; }
            s_cv.n_later++;
            u16* t = &s_cv.tries[m * CITY_PASS_COUNT + pass];
            if (++*t >= CV_TRIES) { *t = 0; cv_never(m, pass, "a texture the frame draws itself, or none"); }
            return;
        }
    }
    cv_hold* H = &s_cv.hold[pass][m];
    u32 word[PC_CITY_MAT_TEX] = { 0 };
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (s_cv.bindless) {
        VkWriteDescriptorSet w[2 * RSX_MAX_TEXTURES]; VkDescriptorImageInfo wi[2 * RSX_MAX_TEXTURES];
        u32 nw = 0, full = 0;
        for (u32 u = 0; u < RSX_MAX_TEXTURES && !full; u++) {
            if (!(use >> u & 1u)) continue;
            vk_image* const im = &s_eobj[tex[u]].im;
            if (!im->r5ser) { im->r5ser = s_r5ser_next++; if (!s_r5ser_next) s_r5ser_next = 1u; }
            const u32 t = vk_bl_view_slot(ii[u].imageView, im->r5ser, w, wi, &nw);
            const u32 s = t == ~0u ? ~0u : vk_bl_smp_slot(si[u].sampler, w, wi, &nw);
            if (t == ~0u || s == ~0u) full = 1; else word[u] = t | s << 16;
        }
        if (nw) pvkUpdateDescriptorSets(s_vk.device, nw, w, 0, NULL);
        if (full) { s_cv.n_later++; return; }
    } else if (!(set = cv_mat_set(ii, si, use, nrow))) { s_cv.n_later++; return; }
    if (!e->known && !cv_push(&s_cv.wait, &s_cv.nwait, &s_cv.capwait, m | pass << 31)) { cv_set_back(set); return; }
    H->on = 1; H->pipe = pi; H->set = set; H->own = own;
    for (u32 u = 0; u < RSX_MAX_TEXTURES; u++) {
        if (!(use >> u & 1u)) continue;
        H->h[u] = (u16)tex[u]; H->slot[u] = (u16)(word[u] & 0xFFFFu);
        __atomic_add_fetch(&s_cv_cnt[tex[u]], (u16)1, __ATOMIC_ACQ_REL);
        if (!(own >> u & 1u)) s_cv_alien[tex[u]]++;
        if (s_cv.bindless) s_bl.tpin[H->slot[u]]++;
        if (!s_cv.probe_s && samp[u].mip_present && !samp[u].guest_only) { s_cv.probe = samp[u]; s_cv.probe_s = vk_eng_sampler(&s_cv.probe); }
    }
    if (e->known > 0 && e->mflags) city_mat_flags(m, e->mflags);
    s_cv.tries[m * CITY_PASS_COUNT + pass] = 0;
    if (key) { s_cv.n_ahead++; pc_city_learned_ahead(m, pass, *key, pi, word, rows, nrow); }
    else { s_cv.n_learn++; pc_city_learned(m, pass, pi, word, rows, nrow); }
    if (city_learned_get(m, pass)->state != 1) cv_forgotten(m, 1u << pass);     /* (no room for its rows, or it just left) */
}
/* rsx_draw_backend.city_learn: the draw just made was the old path's of an object with this material */
static void vk_eng_city_learn(void* user, u32 m, u32 pass)
{
    (void)user;
    if (s_cv.state <= 0 || !m || m >= CITY_CAP_MAT || pass >= CITY_PASS_COUNT) return;
    CITY_WAY(CW_ARRIVED);
    const struct city_learned* l = city_learned_get(m, pass);
    if (!l || l->state || s_cv.hold[pass][m].on) { CITY_WAY(CW_L_KNOWN); return; }
    if (!s_cv.seen[pass].n) { CITY_WAY(CW_L_NOMARK); return; }
    if (s_eng_bound.nrt + 1u != s_cv.seen[pass].n) { CITY_WAY(CW_L_TARGETS); return; }    /* another picture than the one marks come in */
    const u32 id = s_e2.pipeline, shader = city_mat_shader(m, pass);
    if (!id || id > VK_ENG_MAX_PIPE || !s_epipe[id - 1u].used || shader == PC_CITY_NONE || s_epipe[id - 1u].rt_count != s_eng_bound.nrt) { CITY_WAY(CW_L_PIPE); return; }
    const char* why;
    const u32 pi = cv_pipe_get(id, shader, &why);
    if (pi == ~0u) { CITY_WAY(CW_L_WAIT); if (why) cv_never(m, pass, why); return; }
    cv_pipe* e = &s_cv.pipe[pi];
    if (e->failed) { cv_never(m, pass, e->why); return; }
    const u32 nrow = s_e2.ps_bytes / 16u;
    if (nrow > CITY_FS_ROWS) { cv_never(m, pass, "too many fragment constants"); return; }
    for (u32 c = 0; c < CV_VARIANTS; c++) if (s_cv.seen[pass].clamps >> c & 1u) cv_job(pi, c);
    /* the textures: all there, each a plain texture (nothing the frame itself draws) */
    VkDescriptorImageInfo ii[RSX_MAX_TEXTURES], si[RSX_MAX_TEXTURES];
    rsx_be_sampler_desc samp[RSX_BE_MAX_TEXTURES];
    memcpy(samp, s_e2.samp, sizeof samp);
    if (pc_city_keep()) {                               /* (a texture being faded in is learned as it is in the end: pc_city_src.c, fade_off) */
        rsx_be_sampler_desc was[RSX_BE_MAX_TEXTURES]; memcpy(was, samp, sizeof was);
        for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++) if (samp[u].min_lod > 0.0f && samp[u].min_lod <= 1.0f) samp[u].min_lod = 0.0f;
        memcpy(s_e2.samp, samp, sizeof samp);
        vk_eng_image_infos(ii, si);
        memcpy(s_e2.samp, was, sizeof was);
    } else vk_eng_image_infos(ii, si);
    const u32 use = e->tex_mask;
    const uint64_t* const unit = pc_city_keep() ? city_mat_units(m, pass) : NULL;
    u16 own = 0;
    for (u32 u = 0; unit && u < RSX_MAX_TEXTURES; u++) {        /* is each picture the one the material was read with? */
        if (!(use >> u & 1u) || !unit[u]) continue;
        const u32 h = s_e2.tex_mask >> u & 1u ? s_e2.tex[u] : 0u;
        if (h && h < VK_ENG_MAX_OBJ && g_eng_tex_ident[h] == unit[u]) { own |= (u16)(1u << u); continue; }
        s_cv.n_other++;                                 /* no: the block changed since, the worker reads it again. Or never, or it */
        u16* t = &s_cv.tries[m * CITY_PASS_COUNT + pass];               /* is no picture of the game's memory: learned as before, not kept */
        if (h && h < VK_ENG_MAX_OBJ && g_eng_tex_ident[h] && ++*t < CV_OTHERS) { if ((*t & 15u) == 1u) pc_city_src_textures(1); return; }
        city_mat_keep_not(m);
        break;
    }
    cv_take(m, pass, pi, ii, si, own, s_e2.tex_mask, s_e2.tex, samp,
            vk_batch_on() && vk_batch_shadow() ? s_batch.shadow + s_g.ps_off : (const u8*)s_g.ubo.ptr + s_g.ps_off, nrow, NULL);
    if (pass == CITY_PASS_MAIN) cv_say_stencil(shader, &e->rs);
}
/* rsx_draw_backend.city_ahead: a material nobody has drawn: the pipeline of its kind, its own textures and constants */
static void vk_eng_city_ahead(void* user, const struct pc_city_ahead* a, const u32 tex[RSX_BE_MAX_TEXTURES], const rsx_be_sampler_desc samp[RSX_BE_MAX_TEXTURES])
{
    (void)user;
    const u32 m = a->mat, pass = a->pass;
    if (s_cv.state <= 0 || !m || m >= CITY_CAP_MAT || pass >= CITY_PASS_COUNT || a->pipeline >= s_cv.npipe) return;
    const struct city_learned* l = city_learned_get(m, pass);
    if (!l || l->state || s_cv.hold[pass][m].on) return;
    cv_pipe* e = &s_cv.pipe[a->pipeline];
    const u32 id = e->be, use = e->tex_mask;
    if (e->failed || !id || id > VK_ENG_MAX_PIPE || !s_epipe[id - 1u].used || e->shader != city_mat_shader(m, pass) || (use & ~a->mask) ||
        e->rt_count + 1u != s_cv.seen[pass].n || a->nrow > CITY_FS_ROWS) { s_cv.n_noahead[0]++; return; }
    for (u32 u = 0; u < RSX_MAX_TEXTURES; u++)
        if ((use >> u & 1u) && (!a->unit[u] || !tex[u] || tex[u] >= VK_ENG_MAX_OBJ || g_eng_tex_ident[tex[u]] != a->unit[u])) { s_cv.n_noahead[tex[u] ? 1 : 2]++; return; }
    static struct { u32 tex[RSX_BE_MAX_TEXTURES], mask, pipe; rsx_be_sampler_desc samp[RSX_BE_MAX_TEXTURES]; } was;
    VkDescriptorImageInfo ii[RSX_MAX_TEXTURES], si[RSX_MAX_TEXTURES];
    memcpy(was.tex, s_e2.tex, sizeof was.tex); memcpy(was.samp, s_e2.samp, sizeof was.samp); was.mask = s_e2.tex_mask; was.pipe = s_e2.pipeline;
    memcpy(s_e2.tex, tex, sizeof was.tex); memcpy(s_e2.samp, samp, sizeof was.samp); s_e2.tex_mask = a->mask; s_e2.pipeline = id;
    vk_eng_image_infos(ii, si);                         /* (as a draw of it would have them) */
    memcpy(s_e2.tex, was.tex, sizeof was.tex); memcpy(s_e2.samp, was.samp, sizeof was.samp); s_e2.tex_mask = was.mask; s_e2.pipeline = was.pipe;
    for (u32 c = 0; c < CV_VARIANTS; c++) if (s_cv.seen[pass].clamps >> c & 1u) cv_job(a->pipeline, c);
    cv_take(m, pass, a->pipeline, ii, si, (u16)use, a->mask, tex, samp, a->row, a->nrow, &a->key);
}

/* ---- once per present, right behind pc_city_frame ---------------------------------------------------------------------------- */
static void cv_frame(void)
{
    if (s_cv.state == 0) cv_start();
    if (s_cv.state <= 0) return;
    const u32 now = g_vk_frame_serial;
    const u32 nin = cv_ring_age(now);
    /* textures: let go for good, or no longer the picture that was learned */
    for (u32 i = 0; i < s_cv.ndrop; i++) if (!cv_holds(s_cv.drop[i])) vk_eng_release(NULL, s_cv.drop[i]);
    s_cv.ndrop = 0;
    const int stale = __atomic_exchange_n(&s_cv.stale, 0, __ATOMIC_ACQ_REL);
    if (stale && pc_city_keep()) {
        const u32 n = pc_city_view_get()->material_count;
        for (u32 p = 0; p < CITY_PASS_COUNT; p++) for (u32 m = 1; m < n; m++) {
            const cv_hold* h = &s_cv.hold[p][m];
            u32 bad = h->on && stale > 1;
            for (u32 u = 0; u < RSX_MAX_TEXTURES && h->on && !bad; u++) bad = h->h[u] && (__atomic_load_n(&s_cv_flag[h->h[u]], __ATOMIC_ACQUIRE) & (h->own >> u & 1u ? 4u : 7u));
            if (bad) { pc_city_unlearn(m); s_cv.n_unlearn++; }
        }
    } else if (stale) {
        const u32 n = pc_city_view_get()->material_count;
        for (u32 p = 0; p < CITY_PASS_COUNT; p++) for (u32 m = 1; m < n; m++) {
            const cv_hold* h = &s_cv.hold[p][m];
            u32 bad = 0;
            for (u32 u = 0; u < RSX_MAX_TEXTURES && h->on; u++) bad |= h->h[u] && __atomic_load_n(&s_cv_flag[h->h[u]], __ATOMIC_ACQUIRE);
            if (bad) { pc_city_unlearn(m); s_cv.n_unlearn++; }
        }
    }
    if (s_cv.probe_s) {                                 /* a setting changed what samplers are made of */
        const VkSampler s = vk_eng_sampler(&s_cv.probe);
        if (s != s_cv.probe_s) { s_cv.probe_s = s; for (u32 p = 0; p < CITY_PASS_COUNT; p++) cv_unlearn_all(p, ~0u); }
    }
    if (pc_city_keep()) {                               /* textures nobody but the city has: no more than the card has room for */
        const u64 most = g_vk_city_tex_kb;
        if (s_cv.own_kb > most || s_cv.own_n > CV_OWN) (void)city_keep_drop(s_cv.own_kb > most + most / 4u ? 32u : 8u);     /* (they go in a few frames) */
        pc_city_ahead_allow(s_cv.own_kb <= most / 4u * 3u && s_cv.own_n <= CV_OWN / 4u * 3u);
    }
    cv_pipes_frame();
    const struct pc_city_view* v = pc_city_view_get();
    struct city_changed ch; city_changed_get(&ch);
    if (nin || ch.nmesh || ch.ninst || v->generation != s_cv.mats_gen || city_rows_dirty()) cv_upload();
    if (now % 30u == 0u) {                              /* the debug tool's rows (pc_stats.h) */
        static uint64_t* st[11];
        if (!st[0]) {
            st[0] = pc_stat_slot("City", "pieces on the graphics card", "city pieces registered with the graphics card", PC_STAT_LEVEL);
            st[1] = pc_stat_slot("City", "materials", "materials those pieces are made of", PC_STAT_LEVEL);
            st[2] = pc_stat_slot("City", "materials ready", "materials the graphics card draws by itself (picture and shadows)", PC_STAT_LEVEL);
            st[3] = pc_stat_slot("City", "shape data (KB)", "vertices and indices of the city in video memory", PC_STAT_LEVEL);
            st[4] = pc_stat_slot("City", "pieces taken from the game", "city pieces the game no longer looks at (picture and shadows)", PC_STAT_LEVEL);
            st[5] = pc_stat_slot("City", "city pieces drawn", "what the graphics card's own culling let through, in one frame", PC_STAT_LEVEL);
            st[6] = pc_stat_slot("City", "city draw calls", "calls it took to draw them", PC_STAT_LEVEL);
            st[7] = pc_stat_slot("City", "city triangles", "triangles of the city before culling, over all its views", PC_STAT_LEVEL);
            st[8] = pc_stat_slot("City", "city triangles drawn", "of those, what was left after culling", PC_STAT_LEVEL);
            st[9] = pc_stat_slot("City", "draws left to the game", "draws a frame the game's path still makes", PC_STAT_LEVEL);
            st[10] = pc_stat_slot("City", "draws before the city", "draws a frame the game's path made while it drew the city itself", PC_STAT_LEVEL);
        }
        struct pc_city_stats q; pc_city_stats_get(&q);
        u32 on = 0;
        for (u32 p = 0; p < CITY_PASS_COUNT; p++) for (u32 m = 1; m < v->material_count; m++) on += s_cv.hold[p][m].on != 0;
        pc_stat_set(st[0], q.instances); pc_stat_set(st[1], q.materials); pc_stat_set(st[2], on); pc_stat_set(st[3], (q.vertex_bytes + q.index_bytes) >> 10);
        struct pc_city_counted c;
        if (pc_city_cull_counted(&c)) {
            pc_stat_set(st[4], (u64)c.objects[0] + c.objects[1]); pc_stat_set(st[5], (u64)(c.drawn[0] + c.drawn[1])); pc_stat_set(st[6], (u64)c.calls);
            pc_stat_set(st[7], (u64)(c.tris[0] + c.tris[1])); pc_stat_set(st[8], (u64)(c.tris_drawn[0] + c.tris_drawn[1]));
            pc_stat_set(st[9], c.old[0]); pc_stat_set(st[10], c.alone[0]);
        }
    }
    { static int said;                                  /* what the last sessions left, once */
      if (!said && s_ca.on <= 0 && __atomic_load_n(&s_cp.ready, __ATOMIC_ACQUIRE)) { said = 1;
          VK_LOG("[city] %u pipelines of the last sessions made ahead in %.1f s, on the pipelines' thread\n", s_cp.ahead, (double)s_cp.ready_ns / 1e9); } }
    if (now % 600u == 0u && (s_cv.n_learn || s_cv.n_never || s_cv.n_ahead)) {
        VK_LOG("[city] %u pipelines (%u at work; %u were made ahead, %u new; %u programs translated); materials learned %llu + %llu ahead (left to a draw: %llu by the pipeline, %llu by another picture, %llu without one), never %llu (last: %s), waited for a texture %llu, unlearned %llu | "
               "uploads: %.2f MB in %llu copies, %llu inside the command buffer (ring full)", s_cv.npipe, s_cv.npipe - s_cv.nknown, s_cp.used, s_cp.built, s_cp.translated,
               (unsigned long long)s_cv.n_learn, (unsigned long long)s_cv.n_ahead, (unsigned long long)s_cv.n_noahead[0], (unsigned long long)s_cv.n_noahead[1], (unsigned long long)s_cv.n_noahead[2], (unsigned long long)s_cv.n_never, s_cv.last_never ? s_cv.last_never : "-", (unsigned long long)s_cv.n_later,
               (unsigned long long)s_cv.n_unlearn, (double)s_cv.n_bytes / 1048576.0, (unsigned long long)s_cv.n_copy, (unsigned long long)s_cv.n_inline);
        if (!pc_city_keep()) fputc('\n', stderr);
        else fprintf(stderr, ", %llu ranges | the city's own textures: %u, %llu of %llu MB; drawn with another picture than it was read with: %llu | on the presenting thread %.0f us a frame, at most %.0f\n",
                     (unsigned long long)s_cv.n_piece, s_cv.own_n, (unsigned long long)(s_cv.own_kb >> 10), (unsigned long long)(g_vk_city_tex_kb >> 10), (unsigned long long)s_cv.n_other,
                     s_cv.t_n ? (double)s_cv.t_sum / 1e3 / s_cv.t_n : 0.0, (double)s_cv.t_max / 1e3);
        s_cv.n_piece = s_cv.n_other = s_cv.t_sum = s_cv.t_max = 0; s_cv.t_n = 0;
        s_cv.n_noahead[0] = s_cv.n_noahead[1] = s_cv.n_noahead[2] = s_cv.n_learn = s_cv.n_ahead = s_cv.n_never = s_cv.n_later = s_cv.n_unlearn = s_cv.n_bytes = s_cv.n_copy = s_cv.n_inline = 0;
    }
}
