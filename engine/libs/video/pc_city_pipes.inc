/* pc_city_pipes.inc -- the city's translated programs and pipelines, kept between sessions in city_pipes.bin beside the
 * shader cache (PS3_PC_CITY; included by pc_city_vk.inc).
 *
 * A material is the city's once its pipeline is there; until then the old path draws it, so nobody ever waits for one. But
 * translating a program takes a core tens of milliseconds, and a session needs a few hundred: work a small PC should not do
 * while it plays, twice. So each program (its SPIR-V) and each pipeline (which programs, render state, vertex format) is
 * added to the file when it is made, and the next session makes all of them while the game loads, before anything asks.
 *
 * ONLY THE PIPELINES' THREAD opens, reads and writes the file; the main and the draw thread never do. It only grows, a
 * record at a time: nothing is written twice, a torn end is cut off at the next start, and a file that is not this
 * version's or has become too big is begun again. A program's key is the shader cache's (its text and the translator).
 * PS3RECOMP_VK_SHADER_CACHE=0 (no cache) = no file either. */
#ifdef _WIN32
#include <io.h>
#include <share.h>
#endif
#define CP_MAGIC   "PS3CITY1"
#define CP_REC     0x43495459u
#define CP_MAX     (64u << 20)
enum { CP_MODULE = 1, CP_PIPE = 2 };
typedef struct { u32 rec, type, bytes, zero; vk_sc_key key; u64 hash; } cp_head;        /* its payload behind it, whole words */
typedef struct {
    vk_sc_key vs, fs;               /* fs 0: depth only */
    rsx_be_render_state rs;
    u32 rt_count, clamp, bindless, stride, nattr;       /* clamp: the variant (CV_VARIANTS) */
    struct { u32 format, offset; } at[PC_CITY_ATTRS];
} cp_pipe;
typedef struct { vk_sc_key key; u32 type, bytes; const u32* data; int own, taken; VkPipeline p; } cp_ent;      /* own: data is an allocation, not the file's image */
static struct {
    FILE* f; u8* mem;
    cp_ent* e; u32 n, cap, nfile, at;   /* nfile: those the file had; at: the next of them to make ahead */
    u32 ahead, used, translated, built;     /* made ahead; of them taken; programs glslang had to do; pipelines not in the file */
    u64 t0, ready_ns; int ready;
} s_cp;

static cp_ent* cp_find(u32 type, vk_sc_key k)
{
    for (u32 i = 0; i < s_cp.n; i++) if (s_cp.e[i].key.a == k.a && s_cp.e[i].key.b == k.b && s_cp.e[i].type == type) return &s_cp.e[i];
    return NULL;
}
static cp_ent* cp_push(u32 type, vk_sc_key k, const u32* data, u32 bytes, int own)
{
    if (s_cp.n == s_cp.cap) {
        const u32 nc = s_cp.cap ? 2u * s_cp.cap : 512u;
        cp_ent* q = (cp_ent*)realloc(s_cp.e, nc * sizeof *q);
        if (!q) return NULL;
        s_cp.e = q; s_cp.cap = nc;
    }
    cp_ent* e = &s_cp.e[s_cp.n++];
    *e = (cp_ent){ k, type, bytes, data, own, 0, VK_NULL_HANDLE };
    return e;
}
/* one more record: for this session, and at the end of the file */
static void cp_add(u32 type, vk_sc_key k, const void* data, u32 bytes)
{
    u32* m = (u32*)malloc(bytes);
    if (!m) return;
    memcpy(m, data, bytes);
    if (!cp_push(type, k, m, bytes, 1)) { free(m); return; }
    if (!s_cp.f) return;
    const cp_head h = { CP_REC, type, bytes, 0u, k, vk_sc_blob_hash((const u8*)m, bytes) };
    if (fwrite(&h, sizeof h, 1, s_cp.f) != 1 || fwrite(m, 1, bytes, s_cp.f) != bytes || fflush(s_cp.f) != 0) { fclose(s_cp.f); s_cp.f = NULL; }
}
static void cp_open(void)
{
    s_cp.t0 = ps3_ft_now();
    char path[VK_SC_PATH];
    if (!s_sc.on || vk_sc_join(path, sizeof path, s_sc.dir, "city_pipes.bin") != 0) return;
    size_t size = 0, at = 16;
    u8* mem = vk_sc_read_all(path, &size);
    const u32 ver[2] = { 1u, (u32)sizeof(cp_pipe) };
    const int good = mem && size >= 16u && size < CP_MAX && !memcmp(mem, CP_MAGIC, 8) && !memcmp(mem + 8, ver, 8);
    if (good) {
        for (cp_head h; at + sizeof h <= size; at += sizeof h + h.bytes) {
            memcpy(&h, mem + at, sizeof h);
            if (h.rec != CP_REC || (h.bytes & 3u) || h.bytes > size - at - sizeof h || h.hash != vk_sc_blob_hash(mem + at + sizeof h, h.bytes)) break;
            const u32* d = (const u32*)(const void*)(mem + at + sizeof h);
            if (h.type == CP_MODULE ? vk_sc_spirv_ok(d, h.bytes) : h.type == CP_PIPE && h.bytes == sizeof(cp_pipe)) (void)cp_push(h.type, h.key, d, h.bytes, 0);
        }
        s_cp.mem = mem; s_cp.nfile = s_cp.n;
    } else free(mem);
#ifdef _WIN32
    s_cp.f = _fsopen(path, good ? "r+b" : "wb", _SH_DENYWR);        /* (a second game beside this one only reads) */
    if (s_cp.f && good && (_chsize_s(_fileno(s_cp.f), (long long)at) != 0 || fseek(s_cp.f, 0, SEEK_END) != 0)) { fclose(s_cp.f); s_cp.f = NULL; }
#else
    s_cp.f = fopen(path, good ? "r+b" : "wb");
    if (s_cp.f && good && (ftruncate(fileno(s_cp.f), (off_t)at) != 0 || fseek(s_cp.f, 0, SEEK_END) != 0)) { fclose(s_cp.f); s_cp.f = NULL; }
#endif
    if (s_cp.f && !good && (fwrite(CP_MAGIC, 8, 1, s_cp.f) != 1 || fwrite(ver, 8, 1, s_cp.f) != 1 || fflush(s_cp.f) != 0)) { fclose(s_cp.f); s_cp.f = NULL; }
}
static VkShaderModule cp_shader(const u32* w, u32 bytes)
{
    const VkShaderModuleCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = bytes, .pCode = w };
    VkShaderModule m = VK_NULL_HANDLE;
    return pvkCreateShaderModule(s_vk.device, &ci, NULL, &m) == VK_SUCCESS ? m : VK_NULL_HANDLE;
}
/* a program's text as a module: from the file, else translated and added to it. *key: what a pipeline names it by */
static VkShaderModule cp_module(const char* text, int stage, u32* spv, char* log, u32 log_size, vk_sc_key* key)
{
    *key = vk_sc_spv_key(VK_SC_VERSION, s_sc.fp, s_sc.frag_rcp, stage, text);
    const cp_ent* e = cp_find(CP_MODULE, *key);
    if (e) return cp_shader(e->data, e->bytes);
    u32 n = 0;
    if (rsx_hlsl_to_spirv(text, stage, spv, VK_SPV_WORDS, &n, log, log_size) != 0 || !n) return VK_NULL_HANDLE;
    s_cp.translated++;
    if (vk_sc_spirv_ok(spv, (size_t)n * 4u)) cp_add(CP_MODULE, *key, spv, 4u * n);
    return cp_shader(spv, 4u * n);
}
static VkPipeline cp_create(const cp_pipe* d, VkShaderModule vs, VkShaderModule fs)
{
    VkVertexInputBindingDescription vb = { 0, d->stride, VK_VERTEX_INPUT_RATE_VERTEX };
    VkVertexInputAttributeDescription va[PC_CITY_ATTRS];
    VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    for (u32 i = 0; i < d->nattr; i++) va[i] = (VkVertexInputAttributeDescription){ i, 0, (VkFormat)d->at[i].format, d->at[i].offset };
    if (d->stride) { vi.vertexBindingDescriptionCount = 1; vi.pVertexBindingDescriptions = &vb; vi.vertexAttributeDescriptionCount = d->nattr; vi.pVertexAttributeDescriptions = va; }
    vk_ev_in in = { .vs = vs, .fs = fs, .rs = &d->rs, .rt_count = d->rt_count, .topo_idx = 3u /* triangle list */,
                    .vk_idx = (d->clamp & 1u) | 2u /* the bias is dynamic */ | (d->clamp & 2u) << 1, .vi = &vi, .pl = s_cv.pl };
    VkPipeline p = VK_NULL_HANDLE;
    return vk_eng_variant_build(&in, &p, 1) == VK_SUCCESS ? p : VK_NULL_HANDLE;
}
static vk_sc_key cp_key(const cp_pipe* d)
{
    vk_sc_key k = { VK_SC_SEED_A, VK_SC_SEED_B };
    vk_sc_key_add(&k, d, sizeof *d);
    return k;
}
/* the pipeline itself: made ahead, or now (and written down for the next session) */
static VkPipeline cp_pipeline(const cp_pipe* d, VkShaderModule vs, VkShaderModule fs)
{
    const vk_sc_key k = cp_key(d);
    cp_ent* e = cp_find(CP_PIPE, k);
    if (e) e->taken = 1;
    if (e && e->p) { const VkPipeline p = e->p; e->p = VK_NULL_HANDLE; s_cp.used++; return p; }
    const VkPipeline p = cp_create(d, vs, fs);
    if (p && !e) { s_cp.built++; cp_add(CP_PIPE, k, d, sizeof *d); }
    return p;
}
/* nothing is asked for just now: one pipeline of the last sessions. 0 = there is none left */
static int cp_ahead(void)
{
    while (s_cp.at < s_cp.nfile) {
        const u32 i = s_cp.at++;
        if (s_cp.e[i].type != CP_PIPE || s_cp.e[i].taken) continue;
        cp_pipe d; memcpy(&d, s_cp.e[i].data, sizeof d);
        if (d.bindless != (u32)s_cv.bindless || d.nattr > PC_CITY_ATTRS || d.clamp >= CV_VARIANTS || (d.clamp & 1u && !s_vk_depth_clamp_ok) || (d.clamp & 2u && s_ms.n < 2u)) continue;
        const cp_ent *v = cp_find(CP_MODULE, d.vs), *f = d.fs.a | d.fs.b ? cp_find(CP_MODULE, d.fs) : NULL;
        if (!v || (!f && (d.fs.a | d.fs.b))) continue;
        const VkShaderModule mv = cp_shader(v->data, v->bytes), mf = f ? cp_shader(f->data, f->bytes) : VK_NULL_HANDLE;
        if (mv && (mf || !f) && (s_cp.e[i].p = cp_create(&d, mv, mf)) != VK_NULL_HANDLE) s_cp.ahead++;
        if (mv) pvkDestroyShaderModule(s_vk.device, mv, NULL);
        if (mf) pvkDestroyShaderModule(s_vk.device, mf, NULL);
        return 1;
    }
    if (!s_cp.ready) { s_cp.ready_ns = ps3_ft_now() - s_cp.t0; __atomic_store_n(&s_cp.ready, 1, __ATOMIC_RELEASE); }
    return 0;
}
/* the thread is over and the device idle */
static void cp_close(void)
{
    if (s_cp.f) fclose(s_cp.f);
    for (u32 i = 0; i < s_cp.n; i++) {
        if (s_cp.e[i].p) pvkDestroyPipeline(s_vk.device, s_cp.e[i].p, NULL);
        if (s_cp.e[i].own) free((void*)(uintptr_t)s_cp.e[i].data);
    }
    free(s_cp.e); free(s_cp.mem);
    memset(&s_cp, 0, sizeof s_cp);
}
