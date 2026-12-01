/* (gp1) The in-run dual-render picture check: PS3RECOMP_VK_DUAL=<kind>[:<every n frames>]. Check builds only
 * (-DRX1_DUAL; a normal build has none of this). docs/GPU_PASSES.md sections 5 (the design) and 6 (as built).
 *
 * The same piece of GPU work is recorded twice inside one run, from the same inputs: the frame's own way and the
 * other (or a test) way. The frame always goes on from the frame's own result, exactly as without the check (the
 * backend passes: the other way goes into scratch images, the real one last; the draw level: the frame's way
 * first, its result kept aside and put back after the other run). A compute shader compares the two outputs on
 * the GPU; its counts land in a host-visible buffer slot that is read when the frame's slot has completed
 * (vk_batch_completed: no extra wait). Every 5 s one [dual] line per kind and attachment class: instances,
 * attachments, pixels compared (counted BY THE SHADER, so a compare that did not run shows as incomplete), pixels
 * that differ, the largest difference per channel; the first differing colour instance is dumped once as PPMs
 * (PS3RECOMP_VK_DUAL_DIR, default ".").
 *
 * Kinds (one per run):
 *   fbf   a draw that samples one of its own colour targets (a superset of the engine's framebuffer-fetch
 *         candidates: rsx_draw_engine.c eng_dual_fbf_maybe), recorded the frame's way and then the OTHER way --
 *         the engine's per-draw target copies when the frame fetches (PS3_RSX_FBF1X / PS3RECOMP_ENG_FBFETCH), the
 *         fetch when it copies. Unit: one draw. Before the first run every attachment (colour targets and depth /
 *         stencil) is copied aside (S); after it the result is copied out (R) and S copied back ("restore" lines:
 *         the copies checked); after the second run the two are compared and R is copied back. Compared: each
 *         colour target, depth and stencil. Each run's first backend draw leaves a digest of what it recorded
 *         (pipeline, textures, samplers, dynamic state, PS / VS constant bytes, vertex / index counts); an instance
 *         whose runs differ where the kind must not (fbf: counts, VS constants, dynamic state) is excluded and
 *         counted, not compared.
 *   fbf0  the same, both runs the frame's way (old vs old: must be 0; every digest field must agree).
 *   fbft  the same, the second run with the viewport moved one pixel right (a deliberately changed pass: must be
 *         caught wherever the draw is not flat).
 *   zd    the depth decodes (zrgba, the depth as RGBA8) and the R32F depth snapshots (zr32): is the new result
 *         identical to the previous one of the same depth target (the decode a "skip unchanged" would have
 *         served)? zrgba: the decode recorded into a scratch target and compared with the persistent target
 *         before it is overwritten; zr32: compared with a scratch copy of the previous snapshot of that depth.
 *   zd0   each decode / snapshot recorded twice (zrgba: scratch, then the real one; zr32: the real one, then the
 *         scratch: the depth is not written in between): old vs old, must be 0.
 *   zdt   the scratch run with a test shader that flips one bit (zrgba: bit 0 of green in every 256th
 *         column; zr32: the float's lowest mantissa bit there): must be caught.
 *   (post / post0 / postt, the present's AA / CAS: reserved, not built -- the fused pass they were for was not built either.)
 *   pso   (gp2) any engine draw (the same selection as fbf*, without the "samples its own target" test), recorded the
 *         frame's way and then with the OTHER pipeline of the same engine pipeline: every gp2 pipeline piece the
 *         other way (PS3RECOMP_VK_PS_WAVE32: the driver's wave size when the frame runs 32-wide; vk_wave32.inc
 *         vk_dual_pso_alt). The same attachments, restores and digest as fbf; every digest field must agree.
 *   pso0  the same, both runs with the frame's pipeline (old vs old: must be 0).
 *   psot  the same, the second run with the frame's pipeline but colour target 0's red channel not written (a
 *         deliberately changed pipeline: must be caught wherever the draw changes red).
 * Selection (fbf*, pso*): every <n>-th frame (default 1), at most PS3RECOMP_VK_DUAL_CAP draws a frame (default 48), one
 * candidate in PS3RECOMP_VK_DUAL_STRIDE on average (default 16; a hash of the candidate's index and the frame, so the
 * picks spread over the frame and move from frame to frame); PS3RECOMP_VK_DUAL_NRT=<n>: only passes of n targets;
 * PS3RECOMP_VK_DUAL_FP=<hex>: only that fragment program (gp2: the draw's own program now -- sink_end takes a new draw
 * serial first; before, it saw the previous draw's). (gp2) Run 2 starts from the draw collection's counts as the guest's
 * draw left them (eng_dual_draw): gp1's "the second run records more indices" artefact is gone (0 excluded since). Cost: three full copies of the pass's attachments per checked draw, a compare per attachment.
 * What a "0" sees: the bytes of every attachment of the checked unit, at full size; not: draws that were not
 * selected, and anything outside the unit (later passes read the frame's own result, as without the check). */

#if defined(_WIN32) || defined(__linux__)
#define DQ(fn) (s_tq.running ? r##fn : p##fn)    /* the real entry point: the recording worker is drained first */
#else
#define DQ(fn) p##fn
#endif

enum { DK_NONE, DK_FBF, DK_FBF0, DK_FBFT, DK_ZD, DK_ZD0, DK_ZDT, DK_POST, DK_POST0, DK_POSTT, DK_PSO, DK_PSO0, DK_PSOT,
       DK_RESTORE, DK_N };
static const char* const s_dk_name[DK_N] = { "none", "fbf", "fbf0", "fbft", "zd", "zd0", "zdt", "post", "post0", "postt",
                                            "pso", "pso0", "psot",
                                            "restore" };   /* restore: fbf*'s / pso*'s attachments put back vs S (must be 0) */
/* the draw-level kinds (one draw recorded twice): fbf*, and (gp2) pso* */
#define DUAL_DRAWK(k) (((k) >= DK_FBF && (k) <= DK_FBFT) || ((k) >= DK_PSO && (k) <= DK_PSOT))
enum { DC_COLOR, DC_FLOAT, DC_STENCIL, DC_N };   /* RGBA8 (diff in 1/255), one float (diff in 2^-24), uint */
static const char* const s_dc_name[DC_N] = { "colour", "depth/R32F", "stencil" };
#define DUAL_E 512u                               /* compare entries per frame slot */
#define DUAL_W 8u                                 /* uints per entry: px, differ, max r g b a, first, - */
typedef struct { u8 kind, cls, att, dump; u32 w, h, inst; u64 fp; u32 tgt, info; } dual_meta;
typedef struct { unsigned long long inst, inst_diff, ent, ent_diff, px, pxd, incomplete; u32 maxd[4]; } dual_acc;

static struct {
    int on, kind;                                 /* on: -1 unread, 0 off, 1 on */
    u32 every, cap, stride;
    VkDescriptorSetLayout lay; VkPipelineLayout pl; VkPipeline pipe[DC_N]; VkSampler samp;
    VkDescriptorPool pool[VK_FIF_MAX];
    VkBuffer buf; VkDeviceMemory mem; u32* map;
    dual_meta meta[VK_FIF_MAX][DUAL_E]; u32 n[VK_FIF_MAX];
    u32 inst_seq, last_inst[DK_N]; int last_inst_diff[DK_N];
    /* the draw-level check (fbf*) */
    vk_image S[RSX_BE_MAX_COLOR_TARGETS], R[RSX_BE_MAX_COLOR_TARGETS], Sz, Rz;
    vk_image Rzs;                                 /* Rz's stencil view (a view only: destroyed when unused) */
    u32 sw, sh;
    int phase, saved; u32 nrt, rt[RSX_BE_MAX_COLOR_TARGETS], depth, w, h;
    u64 dg[2][7]; int dgn[2]; u32 dtex[2][RSX_BE_MAX_TEXTURES], dtm[2], dvc[2][2];   /* each run's first draw: its state */
    unsigned long long dgdiff[7], dgdn;
    u32 last_frame, frame_taken, frame_idx; int nrt_only; u64 fp_only;
    u64 lab_fp; u32 lab_tgt, lab_info;              /* the engine's label of the instance being recorded */
    struct { u64 fp; u32 tgt, info; unsigned long long n, nd, fetch; } fpt[256]; u32 nfpt;   /* fbf*: by program */
    /* zd*: the zrgba scratch target and the zr32 snapshots' previous copies */
    vk_image zR; VkFramebuffer zfb; u32 zw, zh;
    vk_image z32R; VkFramebuffer z32fb; u32 z32w, z32h;
    struct { u32 depth, w, h, valid; vk_image im; VkFramebuffer fb; } zp[8];
    /* counters */
    dual_acc tot[DK_N][DC_N], win[DK_N][DC_N];
    unsigned long long fetch[2], skipped, nodesc, full, first, wfetch[2], zdw[2][2];
    u64 t_print;
    /* the PPM dump of the first differing colour instance */
    VkBuffer dbuf; VkDeviceMemory dmem; u8* dmap; int darm, ddone; u32 dpl[VK_FIF_MAX];
    char dir[256];
} s_dual = { .on = -1 };

static const char kDualCmpCS[] =
"#version 450\n"
"layout(local_size_x = 8, local_size_y = 8) in;\n"
"#if MODE == 2\n"
"layout(set = 0, binding = 0) uniform usampler2D A;\n"
"layout(set = 0, binding = 1) uniform usampler2D B;\n"
"#else\n"
"layout(set = 0, binding = 0) uniform sampler2D A;\n"
"layout(set = 0, binding = 1) uniform sampler2D B;\n"
"#endif\n"
"layout(set = 0, binding = 2, std430) buffer Res { uint v[]; } res;\n"
"layout(push_constant) uniform PC { uvec4 p; } pc;\n"   /* w, h, entry base, - */
"void main() {\n"
"    uvec2 g = gl_GlobalInvocationID.xy;\n"
"    uint base = pc.p.z;\n"
"    if (gl_LocalInvocationIndex == 0u) {\n"
"        uvec2 o = gl_WorkGroupID.xy * 8u;\n"
"        atomicAdd(res.v[base], min(8u, pc.p.x - o.x) * min(8u, pc.p.y - o.y));\n"
"    }\n"
"    if (g.x >= pc.p.x || g.y >= pc.p.y) return;\n"
"    ivec2 q = ivec2(g);\n"
"#if MODE == 2\n"
"    uint a = texelFetch(A, q, 0).x & 255u, b = texelFetch(B, q, 0).x & 255u;\n"
"    bool dif = a != b;\n"
"    uvec4 d = uvec4(dif ? uint(abs(int(a) - int(b))) : 0u, 0u, 0u, 0u);\n"
"#elif MODE == 1\n"
"    float a = texelFetch(A, q, 0).r, b = texelFetch(B, q, 0).r;\n"
"    bool dif = floatBitsToUint(a) != floatBitsToUint(b);\n"
"    uvec4 d = uvec4(dif ? max(1u, uint(min(abs(a - b) * 16777216.0, 2.0e9))) : 0u, 0u, 0u, 0u);\n"
"#else\n"
"    vec4 a = texelFetch(A, q, 0), b = texelFetch(B, q, 0);\n"
"    bool dif = any(notEqual(floatBitsToUint(a), floatBitsToUint(b)));\n"
"    uvec4 d = uvec4(round(abs(a - b) * 255.0));\n"
"#endif\n"
"    if (dif) {\n"
"        atomicAdd(res.v[base + 1u], 1u);\n"
"        atomicMax(res.v[base + 2u], d.x); atomicMax(res.v[base + 3u], d.y);\n"
"        atomicMax(res.v[base + 4u], d.z); atomicMax(res.v[base + 5u], d.w);\n"
"        atomicMin(res.v[base + 6u], g.y * pc.p.x + g.x);\n"
"    }\n"
"}\n";

/* a full memory barrier, recorded directly (the worker is drained) */
static void dual_bar(void)
{
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                           .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                           .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT };
    DQ(vkCmdPipelineBarrier)(s_vk.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             0, 1, &mb, 0, NULL, 0, NULL);
    t_vk_cmd_seq++;
}
/* a scratch image's one-time move UNDEFINED -> GENERAL (direct) */
static void dual_to_general(VkImage img, VkImageAspectFlags aspect)
{
    VkImageMemoryBarrier b = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = 0, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = img, .subresourceRange = { aspect, 0, 1, 0, 1 } };
    DQ(vkCmdPipelineBarrier)(s_vk.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             0, 0, NULL, 0, NULL, 1, &b);
    t_vk_cmd_seq++;
}
static void dual_copy(VkImage src, VkImage dst, VkImageAspectFlags aspect, u32 w, u32 h)
{
    VkImageCopy c[2]; u32 n = 0;   /* depth and stencil as two regions */
    for (u32 bit = 1; bit <= 4u; bit <<= 1)
        if (aspect & bit)
            c[n++] = (VkImageCopy){ .srcSubresource = { bit, 0, 0, 1 }, .dstSubresource = { bit, 0, 0, 1 }, .extent = { w, h, 1 } };
    DQ(vkCmdCopyImage)(s_vk.cmd, src, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_GENERAL, n, c);
    t_vk_cmd_seq++;
}
static void dual_direct(void)                     /* from here, record directly */
{
    vk_batch_end_pass();
    vk_tq_sync();
}

static void dual_init(void)
{
    if (s_dual.on >= 0) return;
    s_dual.on = 0;
    const char* e = getenv("PS3RECOMP_VK_DUAL");
    if (!e || !*e || !s_vk.device) return;
    char k[16]; size_t n = strcspn(e, ":");
    if (n >= sizeof k) n = sizeof k - 1;
    memcpy(k, e, n); k[n] = 0;
    for (int i = 1; i < DK_RESTORE; i++)   /* (post*: not built) */
        if ((i < DK_POST || i > DK_POSTT) && !strcmp(k, s_dk_name[i])) s_dual.kind = i;
    if (!s_dual.kind) { VK_LOG("[dual] PS3RECOMP_VK_DUAL=%s: unknown kind (fbf fbf0 fbft zd zd0 zdt pso pso0 psot)\n", e); return; }
    s_dual.every = e[n] == ':' ? (u32)atoi(e + n + 1) : 1u;
    if (!s_dual.every) s_dual.every = 1;
    { const char* c = getenv("PS3RECOMP_VK_DUAL_CAP"); s_dual.cap = c ? (u32)atoi(c) : 48u; }
    { const char* c = getenv("PS3RECOMP_VK_DUAL_STRIDE"); s_dual.stride = c ? (u32)atoi(c) : 16u; if (!s_dual.stride) s_dual.stride = 1; }
    { const char* c = getenv("PS3RECOMP_VK_DUAL_NRT"); s_dual.nrt_only = c ? atoi(c) : 0; }
    { const char* c = getenv("PS3RECOMP_VK_DUAL_FP"); s_dual.fp_only = c ? strtoull(c, NULL, 16) : 0; }
    { const char* c = getenv("PS3RECOMP_VK_DUAL_DIR"); snprintf(s_dual.dir, sizeof s_dual.dir, "%s", c && *c ? c : "."); }
    /* the compare: a sampler, a set layout { A, B, the result buffer }, three pipelines */
    VkSamplerCreateInfo si = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_NEAREST,
        .minFilter = VK_FILTER_NEAREST, .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.0f };
    VkDescriptorSetLayoutBinding b[3] = {
        { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL } };
    VkDescriptorSetLayoutCreateInfo lci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                            .bindingCount = 3, .pBindings = b };
    VkPushConstantRange pr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 16 };
    if (pvkCreateSampler(s_vk.device, &si, NULL, &s_dual.samp) != VK_SUCCESS ||
        pvkCreateDescriptorSetLayout(s_vk.device, &lci, NULL, &s_dual.lay) != VK_SUCCESS) { VK_LOG("[dual] setup failed\n"); return; }
    VkPipelineLayoutCreateInfo plci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                        .pSetLayouts = &s_dual.lay, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr };
    if (pvkCreatePipelineLayout(s_vk.device, &plci, NULL, &s_dual.pl) != VK_SUCCESS) { VK_LOG("[dual] setup failed\n"); return; }
    for (int m = 0; m < DC_N; m++) {
        static char src[sizeof kDualCmpCS + 64];
        static u32 spv[16384];
        char log[1024]; u32 nw = 0;
        snprintf(src, sizeof src, "%.*s#define MODE %d\n%s", 13, kDualCmpCS, m, kDualCmpCS + 13);   /* after "#version 450\n" */
        if (rsx_glsl_to_spirv(src, RSX_SHADER_STAGE_COMPUTE, spv, 16384u, &nw, log, sizeof log) || !nw) {
            VK_LOG("[dual] compare shader %d failed: %s\n", m, log); return;
        }
        VkShaderModuleCreateInfo mci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = (size_t)nw * 4u, .pCode = spv };
        VkShaderModule mod;
        if (pvkCreateShaderModule(s_vk.device, &mci, NULL, &mod) != VK_SUCCESS) { VK_LOG("[dual] module failed\n"); return; }
        VkComputePipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                       .module = mod, .pName = "main" }, .layout = s_dual.pl };
        const VkResult r = pvkCreateComputePipelines(s_vk.device, VK_NULL_HANDLE, 1, &ci, NULL, &s_dual.pipe[m]);
        pvkDestroyShaderModule(s_vk.device, mod, NULL);
        if (r != VK_SUCCESS) { VK_LOG("[dual] compare pipeline %d failed (%d)\n", m, (int)r); return; }
    }
    VkDescriptorPoolSize ps[2] = { { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2u * DUAL_E }, { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, DUAL_E } };
    VkDescriptorPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = DUAL_E,
                                       .poolSizeCount = 2, .pPoolSizes = ps };
    for (u32 s = 0; s < VK_FIF_MAX; s++)
        if (pvkCreateDescriptorPool(s_vk.device, &pci, NULL, &s_dual.pool[s]) != VK_SUCCESS) { VK_LOG("[dual] pool failed\n"); return; }
    /* the results: one region per frame slot, host-visible and coherent */
    const VkDeviceSize bytes = (VkDeviceSize)VK_FIF_MAX * DUAL_E * DUAL_W * 4u;
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = bytes,
                               .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VkMemoryRequirements req; u32 type;
    const VkMemoryPropertyFlags hv = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    if (pvkCreateBuffer(s_vk.device, &bci, NULL, &s_dual.buf) != VK_SUCCESS) { VK_LOG("[dual] buffer failed\n"); return; }
    pvkGetBufferMemoryRequirements(s_vk.device, s_dual.buf, &req);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size };
    void* p = NULL;
    if (vk_find_memory_type(req.memoryTypeBits, hv, &type) ||
        (mai.memoryTypeIndex = type, pvkAllocateMemory(s_vk.device, &mai, NULL, &s_dual.mem)) != VK_SUCCESS ||
        pvkBindBufferMemory(s_vk.device, s_dual.buf, s_dual.mem, 0) != VK_SUCCESS ||
        pvkMapMemory(s_vk.device, s_dual.mem, 0, VK_WHOLE_SIZE, 0, &p) != VK_SUCCESS) { VK_LOG("[dual] buffer memory failed\n"); return; }
    s_dual.map = (u32*)p;
    s_dual.on = 1;
    VK_LOG("[dual] PS3RECOMP_VK_DUAL=%s: kind %s, every %u frame(s), draws: cap %u a frame, every %u-th candidate; "
           "dumps to %s\n", e, s_dk_name[s_dual.kind], s_dual.every, s_dual.cap, s_dual.stride, s_dual.dir);
}

#define DUAL_DREG 3u                              /* dump regions per frame slot */
#define DUAL_DREG_BYTES (12ull << 20)             /* a, b and the attachments before (S), RGBA8 */
/* the PPM dump buffer (first use) */
static int dual_dump_buf(void)
{
    if (s_dual.dmap) return 0;
    const VkDeviceSize bytes = (VkDeviceSize)DUAL_DREG * VK_FIF_MAX * DUAL_DREG_BYTES;
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = bytes,
                               .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VkMemoryRequirements req; u32 type;
    const VkMemoryPropertyFlags hv = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    if (pvkCreateBuffer(s_vk.device, &bci, NULL, &s_dual.dbuf) != VK_SUCCESS) return -1;
    pvkGetBufferMemoryRequirements(s_vk.device, s_dual.dbuf, &req);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size };
    void* p = NULL;
    if ((vk_find_memory_type(req.memoryTypeBits, hv | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, &type) &&
         vk_find_memory_type(req.memoryTypeBits, hv, &type)) ||
        (mai.memoryTypeIndex = type, pvkAllocateMemory(s_vk.device, &mai, NULL, &s_dual.dmem)) != VK_SUCCESS ||
        pvkBindBufferMemory(s_vk.device, s_dual.dbuf, s_dual.dmem, 0) != VK_SUCCESS ||
        pvkMapMemory(s_vk.device, s_dual.dmem, 0, VK_WHOLE_SIZE, 0, &p) != VK_SUCCESS) { s_dual.ddone = 1; return -1; }
    s_dual.dmap = (u8*)p;
    return 0;
}

/* Record one compare of a and b (w x h, GENERAL, sampleable views) -- directly: call dual_direct() first.
 * ia / ib: the images, for the dump (0: not dumpable). */
static void dual_cmp_s(VkImageView a, VkImageView b, u32 w, u32 h, int cls, int kind, u32 att, VkImage ia, VkImage ib, VkImage is);
static void dual_cmp(VkImageView a, VkImageView b, u32 w, u32 h, int cls, int kind, u32 att, VkImage ia, VkImage ib)
{
    dual_cmp_s(a, b, w, h, cls, kind, att, ia, ib, VK_NULL_HANDLE);
}
static void dual_cmp_s(VkImageView a, VkImageView b, u32 w, u32 h, int cls, int kind, u32 att, VkImage ia, VkImage ib, VkImage is)
{
    const u32 sl = s_fif_cur;
    if (!a || !b || !w || !h) return;
    if (s_dual.n[sl] >= DUAL_E) { s_dual.full++; return; }
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                       .descriptorPool = s_dual.pool[sl], .descriptorSetCount = 1, .pSetLayouts = &s_dual.lay };
    if (pvkAllocateDescriptorSets(s_vk.device, &ai, &set) != VK_SUCCESS) { s_dual.nodesc++; return; }
    const u32 e = s_dual.n[sl]++;
    const u32 base = (sl * DUAL_E + e) * DUAL_W;
    u32* m = s_dual.map + base;
    m[0] = m[1] = m[2] = m[3] = m[4] = m[5] = 0; m[6] = 0xFFFFFFFFu; m[7] = 0;
    dual_meta* md = &s_dual.meta[sl][e];
    md->kind = (u8)kind; md->cls = (u8)cls; md->att = (u8)att; md->dump = 0; md->w = w; md->h = h; md->inst = s_dual.inst_seq;
    md->fp = s_dual.lab_fp; md->tgt = s_dual.lab_tgt; md->info = s_dual.lab_info;
    VkDescriptorImageInfo ii[2] = { { s_dual.samp, a, VK_IMAGE_LAYOUT_GENERAL }, { s_dual.samp, b, VK_IMAGE_LAYOUT_GENERAL } };
    VkDescriptorBufferInfo bi = { s_dual.buf, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet wr[3] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[0] },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii[1] },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 2, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi } };
    DQ(vkUpdateDescriptorSets)(s_vk.device, 3, wr, 0, NULL);
    dual_bar();
    DQ(vkCmdBindPipeline)(s_vk.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s_dual.pipe[cls]);
    DQ(vkCmdBindDescriptorSets)(s_vk.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s_dual.pl, 0, 1, &set, 0, NULL);
    const u32 pc[4] = { w, h, base, 0 };
    DQ(vkCmdPushConstants)(s_vk.cmd, s_dual.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
    pvkCmdDispatch(s_vk.cmd, (w + 7u) / 8u, (h + 7u) / 8u, 1);
    t_vk_cmd_seq++;
    dual_bar();
    /* the dump: armed after a differing colour entry was seen; the next dumpable ones (up to DUAL_DREG a frame
     * slot) are copied out -- a, b and, for the draw level, the attachment before both runs (S) */
    if (cls == DC_COLOR && ia && ib && s_dual.darm && s_dual.dpl[sl] < DUAL_DREG && !s_dual.ddone &&
        (VkDeviceSize)w * h * 12u <= DUAL_DREG_BYTES && !dual_dump_buf()) {
        const VkDeviceSize r0 = ((VkDeviceSize)sl * DUAL_DREG + s_dual.dpl[sl]) * DUAL_DREG_BYTES;
        VkBufferImageCopy bc = { .bufferOffset = r0, .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                 .imageExtent = { w, h, 1 } };
        DQ(vkCmdCopyImageToBuffer)(s_vk.cmd, ia, VK_IMAGE_LAYOUT_GENERAL, s_dual.dbuf, 1, &bc);
        bc.bufferOffset = r0 + (VkDeviceSize)w * h * 4u;
        DQ(vkCmdCopyImageToBuffer)(s_vk.cmd, ib, VK_IMAGE_LAYOUT_GENERAL, s_dual.dbuf, 1, &bc);
        if (is) { bc.bufferOffset = r0 + (VkDeviceSize)w * h * 8u; DQ(vkCmdCopyImageToBuffer)(s_vk.cmd, is, VK_IMAGE_LAYOUT_GENERAL, s_dual.dbuf, 1, &bc); }
        t_vk_cmd_seq += 3;
        dual_bar();
        md->dump = (u8)(1u + s_dual.dpl[sl]) | (is ? 0x80u : 0u); s_dual.dpl[sl]++;
    }
}

static void dual_write_dump(const dual_meta* md, const u32* m, u32 sl)
{
    static int seq;
    const u32 w = md->w, h = md->h;
    const u8* a = s_dual.dmap + ((size_t)sl * DUAL_DREG + ((md->dump & 0x7Fu) - 1u)) * DUAL_DREG_BYTES;
    const u8* b = a + (size_t)w * h * 4u;
    const u8* sv = (md->dump & 0x80u) ? a + (size_t)w * h * 8u : NULL;
    const char* nm[4] = { "a", "b", "d", "s" };
    for (int f = 0; f < (sv ? 4 : 3); f++) {
        char path[400];
        snprintf(path, sizeof path, "%s/dual-%s-%d-att%u-%s.ppm", s_dual.dir, s_dk_name[md->kind], seq, md->att, nm[f]);
        FILE* fp = fopen(path, "wb");
        if (!fp) { VK_LOG("[dual] cannot write %s\n", path); return; }
        fprintf(fp, "P6\n%u %u\n255\n", w, h);
        for (size_t i = 0; i < (size_t)w * h; i++) {
            u8 px[3];
            if (f != 2) { const u8* s = (f == 3 ? sv : f ? b : a) + i * 4u; px[0] = s[0]; px[1] = s[1]; px[2] = s[2]; }
            else {   /* the difference: rgb = |a - b| x 32, saturated; alpha differences in all three */
                for (int c = 0; c < 3; c++) { int d = abs((int)a[i * 4u + c] - (int)b[i * 4u + c]) * 32; px[c] = (u8)(d > 255 ? 255 : d); }
                if (a[i * 4u + 3] != b[i * 4u + 3]) px[0] = px[1] = px[2] = 255;
            }
            fwrite(px, 1, 3, fp);
        }
        fclose(fp);
    }
    VK_LOG("[dual] dumped %s instance %u attachment %u (%ux%u, %u px differ, first at %u,%u): %s/dual-%s-%d-att%u-{a,b,d}.ppm"
           " (a = the frame's run, b = the other run, s = before both)\n", s_dk_name[md->kind], md->inst, md->att, w, h, m[1],
           m[6] % w, m[6] / w, s_dual.dir, s_dk_name[md->kind], seq, md->att);
    seq++;
}

static void dual_print(void)
{
    for (int k = 1; k < DK_N; k++)
        for (int c = 0; c < DC_N; c++) {
            const dual_acc* t = &s_dual.tot[k][c]; const dual_acc* w = &s_dual.win[k][c];
            if (!t->ent) continue;
            fprintf(stderr, "[dual] %s %s: 5 s: %llu inst (%llu differ), %llu att, %.1f Mpx, %llu px differ, max %u/%u/%u/%u"
                            " | total: %llu inst (%llu differ), %llu att (%llu differ), %.1f Mpx compared, %llu px differ,"
                            " max %u/%u/%u/%u, incomplete %llu\n",
                    s_dk_name[k], s_dc_name[c], w->inst, w->inst_diff, w->ent, w->px / 1e6, w->pxd,
                    w->maxd[0], w->maxd[1], w->maxd[2], w->maxd[3],
                    t->inst, t->inst_diff, t->ent, t->ent_diff, t->px / 1e6, t->pxd, t->maxd[0], t->maxd[1], t->maxd[2], t->maxd[3],
                    t->incomplete);
        }
    if (DUAL_DRAWK(s_dual.kind))
        fprintf(stderr, "[dual] %s draws: the frame's run used framebuffer fetch in %llu / %llu (5 s: %llu / %llu); "
                        "skipped (the first run drew nothing) %llu\n", s_dk_name[s_dual.kind],
                s_dual.fetch[1], s_dual.fetch[0] + s_dual.fetch[1], s_dual.wfetch[1], s_dual.wfetch[0] + s_dual.wfetch[1],
                s_dual.skipped);
    if (DUAL_DRAWK(s_dual.kind))
        fprintf(stderr, "[dual] %s draws excluded (the two runs recorded different work where they must not): %llu; fields that"
                        " differed in any instance: pipeline %llu, textures %llu, samplers %llu, dynamic %llu, PS constants %llu,"
                        " VS constants %llu, counts %llu\n", s_dk_name[s_dual.kind], s_dual.dgdn,
                s_dual.dgdiff[0], s_dual.dgdiff[1], s_dual.dgdiff[2], s_dual.dgdiff[3], s_dual.dgdiff[4], s_dual.dgdiff[5], s_dual.dgdiff[6]);
    if (DUAL_DRAWK(s_dual.kind)) {   /* by program: the ones that differed, then the most checked */
        static u32 nprint;
        if (++nprint % 6u == 0u)
            for (int pass = 0; pass < 2; pass++)
                for (u32 k = 0; k < s_dual.nfpt; k++)
                    if (pass ? (!s_dual.fpt[k].nd && s_dual.fpt[k].n >= 50) : s_dual.fpt[k].nd > 0)
                        fprintf(stderr, "[dual] %s fp %016llx target 0x%08X n%u blend %u zwrite %u: %llu inst, %llu differ, fetch %llu\n",
                                s_dk_name[s_dual.kind], (unsigned long long)s_dual.fpt[k].fp, s_dual.fpt[k].tgt,
                                s_dual.fpt[k].info & 7u, (s_dual.fpt[k].info >> 4) & 1u, (s_dual.fpt[k].info >> 5) & 1u,
                                s_dual.fpt[k].n, s_dual.fpt[k].nd, s_dual.fpt[k].fetch);
    }
    if (s_dual.kind >= DK_ZD && s_dual.kind <= DK_ZDT)
        fprintf(stderr, "[dual] %s: first decodes of a target (nothing to compare) %llu; zrgba decodes vs the target's previous decode, by"
                        " the change test (a pipeline that can change depth / stencil values bound with the target, or a clear, since that"
                        " slot's last decode): unchanged %llu identical / %llu differ (must be 0), changed %llu identical / %llu differ\n",
                s_dk_name[s_dual.kind], s_dual.first,
                s_dual.zdw[0][0], s_dual.zdw[0][1], s_dual.zdw[1][0], s_dual.zdw[1][1]);
    if (s_dual.full || s_dual.nodesc) fprintf(stderr, "[dual] entries dropped: slot full %llu, no set %llu\n", s_dual.full, s_dual.nodesc);
    memset(s_dual.win, 0, sizeof s_dual.win);
    s_dual.wfetch[0] = s_dual.wfetch[1] = 0;
}

/* vk_batch_completed: the slot's work is done -- read its entries */
static void vk_dual_completed(void)
{
    if (s_dual.on <= 0) return;
    const u32 sl = s_fif_cur;
    for (u32 e = 0; e < s_dual.n[sl]; e++) {
        const u32* m = s_dual.map + (sl * DUAL_E + e) * DUAL_W;
        const dual_meta* md = &s_dual.meta[sl][e];
        for (int pass = 0; pass < 2; pass++) {
            dual_acc* a = pass ? &s_dual.win[md->kind][md->cls] : &s_dual.tot[md->kind][md->cls];
            a->ent++; a->px += m[0]; a->pxd += m[1];
            if (m[0] != md->w * md->h) a->incomplete++;
            if (m[1]) a->ent_diff++;
            for (int c = 0; c < 4; c++) if (m[2 + c] > a->maxd[c]) a->maxd[c] = m[2 + c];
            if (md->inst != s_dual.last_inst[md->kind] || e == 0) a->inst++;   /* (an instance's first entry) */
        }
        u32 fk = 0;                                         /* fbf*: the program's row */
        if (DUAL_DRAWK(md->kind)) {
            while (fk < s_dual.nfpt && (s_dual.fpt[fk].fp != md->fp || s_dual.fpt[fk].tgt != md->tgt)) fk++;
            if (fk == s_dual.nfpt && fk < 256) { s_dual.fpt[fk].fp = md->fp; s_dual.fpt[fk].tgt = md->tgt; s_dual.fpt[fk].info = md->info; s_dual.nfpt++; }
        } else fk = 256;
        if (md->inst != s_dual.last_inst[md->kind] || e == 0) {
            s_dual.last_inst[md->kind] = md->inst; s_dual.last_inst_diff[md->kind] = 0;
            if (fk < 256) { s_dual.fpt[fk].n++; if ((md->info >> 6) & 1u) s_dual.fpt[fk].fetch++; }
        }
        if (m[1] && !s_dual.last_inst_diff[md->kind]) {   /* the instance's first differing entry */
            s_dual.last_inst_diff[md->kind] = 1;
            s_dual.tot[md->kind][md->cls].inst_diff++; s_dual.win[md->kind][md->cls].inst_diff++;
            if (fk < 256) s_dual.fpt[fk].nd++;
        }
        if (md->dump) {
            if (m[1] && !s_dual.ddone) { dual_write_dump(md, m, sl); s_dual.ddone = 1; s_dual.darm = 0; }
        } else if (m[1] && md->cls == DC_COLOR && !s_dual.ddone) s_dual.darm = 1;
        if (md->kind == DK_ZD && md->cls == DC_COLOR) s_dual.zdw[md->info & 1u][m[1] ? 1 : 0]++;   /* written since x differs */
        if (m[1]) {
            static int said;
            if (said++ < 20)
                fprintf(stderr, "[dual] %s instance %u: %s attachment %u (%ux%u): %u px differ, max %u/%u/%u/%u, first at %u,%u"
                                " (fp %016llx, target 0x%08X, n%u blend %u zwrite %u fetch %u)\n",
                        s_dk_name[md->kind], md->inst, s_dc_name[md->cls], md->att, md->w, md->h, m[1], m[2], m[3], m[4], m[5],
                        m[6] % (md->w ? md->w : 1u), m[6] / (md->w ? md->w : 1u), (unsigned long long)md->fp, md->tgt,
                        md->info & 7u, (md->info >> 4) & 1u, (md->info >> 5) & 1u, (md->info >> 6) & 1u);
        }
    }
    if (s_dual.n[sl]) { pvkResetDescriptorPool(s_vk.device, s_dual.pool[sl], 0); s_dual.n[sl] = 0; }
    s_dual.dpl[sl] = 0;
    const u64 now = ps3_ft_now();
    if (!s_dual.t_print) s_dual.t_print = now;
    if (now - s_dual.t_print >= 5000000000ull) { dual_print(); s_dual.t_print = now; }
}

/* ---- the draw-level check (fbf, fbf0, fbft): called by the engine (rsx_draw_engine.c sink_end) ---- */
int vk_dual_draw_kind(u32 frame);
int vk_dual_draw_begin(u32 nrt, u64 fp);
void vk_dual_draw_mid(void);
void vk_dual_draw_label(u64 fp, u32 tgt, u32 info);
void vk_dual_draw_end(int fetch_applied);
int vk_dual_draw_kind(u32 frame)
{
    if (__builtin_expect(s_dual.on < 0, 0)) dual_init();
    if (s_dual.on <= 0 || !DUAL_DRAWK(s_dual.kind)) return 0;
    if (frame != s_dual.last_frame) { s_dual.last_frame = frame; s_dual.frame_taken = 0; s_dual.frame_idx = 0; }
    if (s_dual.every > 1 && frame % s_dual.every) return 0;
    return s_dual.kind <= DK_FBFT ? s_dual.kind - DK_FBF + 1 : s_dual.kind - DK_PSO + 4;   /* fbf* 1..3, pso* 4..6 */
}
int vk_dual_draw_begin(u32 nrt, u64 fp)
{
    if ((s_dual.nrt_only && nrt != (u32)s_dual.nrt_only) || (s_dual.fp_only && fp != s_dual.fp_only)) return 0;
    const u32 i = s_dual.frame_idx++;
    u32 hsh = (i * 0x9E3779B1u) ^ (s_dual.last_frame * 0x85EBCA77u);   /* a spread pick: every stride-th on average */
    hsh ^= hsh >> 15; hsh *= 0x2C1B3C6Du; hsh ^= hsh >> 12;
    if (s_dual.frame_taken >= s_dual.cap || hsh % s_dual.stride) return 0;
    s_dual.frame_taken++;
    s_dual.phase = 1; s_dual.saved = 0; s_dual.dgn[0] = s_dual.dgn[1] = 0;
    return 1;
}
static int dual_scratch(vk_image* im, VkFormat fmt, u32 w, u32 h, VkImageUsageFlags usage, VkImageAspectFlags aspect)
{
    if (im->img && im->w == w && im->h == h) return 0;
    if (im->img) vk_destroy_image(im);
    if (vk_create_image(im, fmt, w, h, usage, aspect)) { memset(im, 0, sizeof *im); return -1; }
    dual_to_general(im->img, fmt == s_vk.depth_format ? VK_DS_ASPECT : VK_IMAGE_ASPECT_COLOR_BIT);
    return 0;
}
static u64 dual_fnv(u64 h, const void* p, size_t n) { const u8* b = (const u8*)p; while (n--) { h ^= *b++; h *= 1099511628211ull; } return h; }
/* each run's first backend draw: a digest of what it records with (pipeline, textures, samplers, dynamic state, the
 * PS / VS constant bytes, the counts) -- the two runs of a draw must agree in all of it */
static void dual_digest(int run, u32 vertex_count, u32 index_count)
{
    if (s_dual.dgn[run]) return;
    s_dual.dgn[run] = 1;
    u64* d = s_dual.dg[run]; const u64 o = 1469598103934665603ull;
    d[0] = dual_fnv(dual_fnv(o, &s_e2.pipeline, 4), &s_e2.ps_bytes, 4);
    d[1] = dual_fnv(dual_fnv(o, &s_e2.tex_mask, 4), s_e2.tex, sizeof s_e2.tex);
    d[2] = dual_fnv(o, s_e2.samp, sizeof s_e2.samp);
    d[3] = dual_fnv(dual_fnv(dual_fnv(dual_fnv(o, s_e2.vp, sizeof s_e2.vp), s_e2.sc, sizeof s_e2.sc), &s_e2.stencil_ref, 4), &s_e2.bias_const, 8);
    d[4] = (s_batch.shadow && s_e2.ps_bytes) ? dual_fnv(o, s_batch.shadow + s_g.ps_off, s_e2.ps_bytes) : 0;
    d[5] = (s_e2.vs_ranged && s_e2.vs_rows) ? dual_fnv(dual_fnv(o, s_e2.vs_rows, (size_t)s_e2.vs_count * 16u), s_e2.vs_tail, s_e2.vs_tail_bytes) : 0;
    d[6] = dual_fnv(dual_fnv(o, &vertex_count, 4), &index_count, 4);
    memcpy(s_dual.dtex[run], s_e2.tex, sizeof s_e2.tex); s_dual.dtm[run] = s_e2.tex_mask;
    s_dual.dvc[run][0] = vertex_count; s_dual.dvc[run][1] = index_count;
}
/* the two runs' digests: 1 = the runs recorded the same work in every field this kind must keep (fbf: the counts, VS
 * constants, dynamic state -- the pipeline, textures, samplers and PS constants may change with the way; fbft: all but
 * the VS constants and dynamic state, which carry the one-pixel move; fbf0: all) */
static int dual_digest_cmp(void)
{
    if (!s_dual.dgn[0] || !s_dual.dgn[1]) return 0;
    static const char* const nm[7] = { "pipeline", "textures", "samplers", "dynamic", "PS constants", "VS constants", "counts" };
    const u32 must = s_dual.kind == DK_FBF ? 0x68u : s_dual.kind == DK_FBFT ? 0x57u : 0x7Fu;
    int any = 0, bad = 0;
    for (int i = 0; i < 7; i++) if (s_dual.dg[0][i] != s_dual.dg[1][i]) { s_dual.dgdiff[i]++; any = 1; if ((must >> i) & 1u) bad = 1; }
    if (bad) {
        static int said;
        if (said++ < 12) {
            fprintf(stderr, "[dual] instance %u excluded: the two runs recorded different work:", s_dual.inst_seq);
            for (int i = 0; i < 7; i++) if (s_dual.dg[0][i] != s_dual.dg[1][i]) fprintf(stderr, " %s", nm[i]);
            fprintf(stderr, " (fp %016llx, target 0x%08X)", (unsigned long long)s_dual.lab_fp, s_dual.lab_tgt);
            if (s_dual.dg[0][1] != s_dual.dg[1][1])
                for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++)
                    if (s_dual.dtex[0][u] != s_dual.dtex[1][u] || ((s_dual.dtm[0] ^ s_dual.dtm[1]) >> u & 1u)) {
                        const u32 a = s_dual.dtex[0][u], b = s_dual.dtex[1][u];
                        fprintf(stderr, " | unit %u: h%u (kind %d of h%u) / h%u (kind %d of h%u)", u, a, a < VK_ENG_MAX_OBJ ? s_eobj[a].kind : -1,
                                a < VK_ENG_MAX_OBJ ? s_eobj[a].surface : 0u, b, b < VK_ENG_MAX_OBJ ? s_eobj[b].kind : -1,
                                b < VK_ENG_MAX_OBJ ? s_eobj[b].surface : 0u);
                    }
            if (s_dual.dg[0][6] != s_dual.dg[1][6])
                fprintf(stderr, " | vertices / indices %u/%u (the frame's run) vs %u/%u", s_dual.dvc[0][0], s_dual.dvc[0][1], s_dual.dvc[1][0], s_dual.dvc[1][1]);
            fprintf(stderr, "\n");
        }
        s_dual.dgdn++;
    }
    (void)any;
    return !bad;
}
/* the first run's first backend draw (vk_eng_draw_ex_inner): the attachments as they are, copied aside */
static void vk_dual_draw_hook_at(u32 vertex_count, u32 index_count)
{
    if (s_dual.phase == 2) dual_digest(1, vertex_count, index_count);
    if (s_dual.phase != 1) return;
    dual_digest(0, vertex_count, index_count);
    if (s_dual.saved) return;
    s_dual.phase = 9;                              /* (not taken, unless all is well below) */
    const u32 nrt = s_eng_bound.nrt;
    if (!nrt || nrt > RSX_BE_MAX_COLOR_TARGETS) return;
    const vk_eng_obj* c0 = vk_eng_get(s_eng_bound.rt[0], VK_ENG_COLOR);
    if (!c0 || !c0->im.img) return;
    const u32 w = c0->w, h = c0->h;
    for (u32 k = 0; k < nrt; k++) {
        const vk_eng_obj* c = vk_eng_get(s_eng_bound.rt[k], VK_ENG_COLOR);
        if (!c || !c->im.img || c->w != w || c->h != h || c->fmt != VK_FORMAT_R8G8B8A8_UNORM) return;
    }
    const vk_eng_obj* z = s_eng_bound.depth ? vk_eng_get(s_eng_bound.depth, VK_ENG_DEPTH) : NULL;
    if (z && (z->w < w || z->h < h || !z->im.img)) z = NULL;
    dual_direct();
    const VkImageUsageFlags cu = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    for (u32 k = 0; k < nrt; k++)
        if (dual_scratch(&s_dual.S[k], VK_FORMAT_R8G8B8A8_UNORM, w, h, cu, VK_IMAGE_ASPECT_COLOR_BIT) ||
            dual_scratch(&s_dual.R[k], VK_FORMAT_R8G8B8A8_UNORM, w, h, cu, VK_IMAGE_ASPECT_COLOR_BIT)) return;
    if (z) {
        const int had = s_dual.Rz.img && s_dual.Rz.w == z->w && s_dual.Rz.h == z->h;
        if (!had && s_dual.Rzs.view) vk_destroy_image(&s_dual.Rzs);   /* deferred: a compare in flight may name it */
        if (dual_scratch(&s_dual.Sz, s_vk.depth_format, z->w, z->h, cu, VK_IMAGE_ASPECT_DEPTH_BIT) ||
            dual_scratch(&s_dual.Rz, s_vk.depth_format, z->w, z->h, cu, VK_IMAGE_ASPECT_DEPTH_BIT)) return;
        if (!s_dual.Rzs.view && (VK_DS_ASPECT & VK_IMAGE_ASPECT_STENCIL_BIT)) {
            VkImageViewCreateInfo vci = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = s_dual.Rz.img,
                .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = s_vk.depth_format,
                .subresourceRange = { VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1 } };
            memset(&s_dual.Rzs, 0, sizeof s_dual.Rzs);
            if (pvkCreateImageView(s_vk.device, &vci, NULL, &s_dual.Rzs.view) != VK_SUCCESS) s_dual.Rzs.view = VK_NULL_HANDLE;
        }
    }
    dual_bar();
    for (u32 k = 0; k < nrt; k++) dual_copy(vk_eng_get(s_eng_bound.rt[k], VK_ENG_COLOR)->im.img, s_dual.S[k].img, VK_IMAGE_ASPECT_COLOR_BIT, w, h);
    if (z) dual_copy(z->im.img, s_dual.Sz.img, VK_DS_ASPECT, z->w, z->h);
    dual_bar();
    s_dual.nrt = nrt; memcpy(s_dual.rt, s_eng_bound.rt, sizeof s_dual.rt); s_dual.depth = z ? s_eng_bound.depth : 0u;
    s_dual.w = w; s_dual.h = h;
    s_dual.saved = 1; s_dual.phase = 1;
}
/* after the frame's run: its result aside (R), the attachments as before (S) for the other run */
void vk_dual_draw_mid(void)
{
    if (s_dual.phase != 1 || !s_dual.saved) { if (s_dual.phase == 1) s_dual.skipped++; s_dual.phase = 0; return; }
    dual_direct();
    const vk_eng_obj* z = s_dual.depth ? vk_eng_get(s_dual.depth, VK_ENG_DEPTH) : NULL;
    dual_bar();
    for (u32 k = 0; k < s_dual.nrt; k++) {
        const vk_eng_obj* c = vk_eng_get(s_dual.rt[k], VK_ENG_COLOR);
        if (!c) { s_dual.phase = 0; return; }
        dual_copy(c->im.img, s_dual.R[k].img, VK_IMAGE_ASPECT_COLOR_BIT, s_dual.w, s_dual.h);
    }
    if (z) dual_copy(z->im.img, s_dual.Rz.img, VK_DS_ASPECT, z->w, z->h);
    dual_bar();
    for (u32 k = 0; k < s_dual.nrt; k++)
        dual_copy(s_dual.S[k].img, vk_eng_get(s_dual.rt[k], VK_ENG_COLOR)->im.img, VK_IMAGE_ASPECT_COLOR_BIT, s_dual.w, s_dual.h);
    if (z) dual_copy(s_dual.Sz.img, z->im.img, VK_DS_ASPECT, z->w, z->h);
    dual_bar();
    for (u32 k = 0; k < s_dual.nrt; k++) {   /* the restore itself checked: the attachments vs S */
        const vk_eng_obj* c = vk_eng_get(s_dual.rt[k], VK_ENG_COLOR);
        dual_cmp(s_dual.S[k].view, c->im.view, s_dual.w, s_dual.h, DC_COLOR, DK_RESTORE, k, 0, 0);
    }
    if (z && z->zv.view) dual_cmp(s_dual.Sz.view, z->zv.view, z->w, z->h, DC_FLOAT, DK_RESTORE, 4, 0, 0);
    s_dual.phase = 2;
}
void vk_dual_draw_label(u64 fp, u32 tgt, u32 info) { s_dual.lab_fp = fp; s_dual.lab_tgt = tgt; s_dual.lab_info = info; }
/* after the other run: compare it (the attachments) with the frame's (R), then put the frame's result back */
void vk_dual_draw_end(int fetch_applied)
{
    if (s_dual.phase != 2) { s_dual.phase = 0; return; }
    s_dual.phase = 0;
    dual_direct();
    s_dual.inst_seq++;
    const vk_eng_obj* z = s_dual.depth ? vk_eng_get(s_dual.depth, VK_ENG_DEPTH) : NULL;
    if (dual_digest_cmp()) {
        for (u32 k = 0; k < s_dual.nrt; k++) {
            const vk_eng_obj* c = vk_eng_get(s_dual.rt[k], VK_ENG_COLOR);
            if (c) dual_cmp_s(s_dual.R[k].view, c->im.view, s_dual.w, s_dual.h, DC_COLOR, s_dual.kind, k, s_dual.R[k].img, c->im.img, s_dual.S[k].img);
        }
        if (z && z->zv.view) dual_cmp(s_dual.Rz.view, z->zv.view, z->w, z->h, DC_FLOAT, s_dual.kind, 4, 0, 0);
        if (z && z->sv.view && s_dual.Rzs.view) dual_cmp(s_dual.Rzs.view, z->sv.view, z->w, z->h, DC_STENCIL, s_dual.kind, 5, 0, 0);
        s_dual.fetch[fetch_applied ? 1 : 0]++; s_dual.wfetch[fetch_applied ? 1 : 0]++;
    }
    dual_bar();                                       /* the frame's result back: the frame goes on from it */
    for (u32 k = 0; k < s_dual.nrt; k++) {
        const vk_eng_obj* c = vk_eng_get(s_dual.rt[k], VK_ENG_COLOR);
        if (c) dual_copy(s_dual.R[k].img, c->im.img, VK_IMAGE_ASPECT_COLOR_BIT, s_dual.w, s_dual.h);
    }
    if (z) dual_copy(s_dual.Rz.img, z->im.img, VK_DS_ASPECT, z->w, z->h);
    dual_bar();
    for (u32 k = 0; k < s_dual.nrt; k++) {   /* checked too */
        const vk_eng_obj* c = vk_eng_get(s_dual.rt[k], VK_ENG_COLOR);
        if (c) dual_cmp(s_dual.R[k].view, c->im.view, s_dual.w, s_dual.h, DC_COLOR, DK_RESTORE, k, 0, 0);
    }
    if (z && z->zv.view) dual_cmp(s_dual.Rz.view, z->zv.view, z->w, z->h, DC_FLOAT, DK_RESTORE, 4, 0, 0);
}

/* ---- zd, zd0, zdt: the depth decodes and the R32F snapshots (vk_eng_depth_snapshot_rgba8 / _pass) ---- */
static const char kDualZrgbaTestFS[] =   /* kVkDepthRgba8DFS with bit 0 of green flipped in every 256th column */
"#version 450\n"
"layout(set = 0, binding = 1) uniform sampler2D zt;\n"
"layout(set = 0, binding = 2) uniform usampler2D st;\n"
"layout(location = 0) out vec4 o;\n"
"void main() {\n"
"    ivec2 px = ivec2(gl_FragCoord.xy);\n"
"    uint v = uint(clamp(texelFetch(zt, px, 0).r, 0.0, 1.0) * 16777215.0);\n"
"    uint sv = texelFetch(st, px, 0).r & 255u;\n"
"    uint t = (px.x & 255) == 0 ? 1u : 0u;\n"
"    o = vec4(float((v >> 8) & 255u), float((v & 255u) ^ t), float(sv), float((v >> 16) & 255u)) / 255.0;\n"
"}\n";
static const char kDualZr32TestFS[] =    /* kVkDepthR32FS with the lowest mantissa bit flipped there */
"#version 450\n"
"layout(set = 0, binding = 1) uniform sampler2D zt;\n"
"layout(location = 0) out float o;\n"
"void main() { ivec2 px = ivec2(gl_FragCoord.xy); float v = texelFetch(zt, px, 0).r;\n"
"    o = (px.x & 255) == 0 ? uintBitsToFloat(floatBitsToUint(v) ^ 1u) : v; }\n";
static int vk_dual_zd(void) { if (__builtin_expect(s_dual.on < 0, 0)) dual_init(); return s_dual.on > 0 && s_dual.kind >= DK_ZD && s_dual.kind <= DK_ZDT; }
/* a decode about to be recorded into dst (fresh: dst was just made, no earlier decode in it) */
/* the change test an exact skip would use (s_dual_zw: pipelines that can change depth / stencil values bound with the target,
 * clears) -- 1 = written since this slot's last decode */
static u32 s_dual_zw_at[VK_ZRGBA_MAX];
static void vk_dual_zrgba_before(VkRenderPass rp, VkPipeline pipe, VkDescriptorSet zset, u32 w, u32 h, u32 dst, int fresh, int with_stencil,
                                 u32 depth, u32 slot)
{
    const vk_eng_obj* d = vk_eng_get(dst, VK_ENG_COLOR);
    const u32 zw = s_dual_zw[depth & 8191u];
    const int written = slot >= VK_ZRGBA_MAX || s_dual_zw_at[slot] != zw;
    if (slot < VK_ZRGBA_MAX) s_dual_zw_at[slot] = zw;
    s_dual.lab_info = written ? 1u : 0u; s_dual.lab_fp = 0; s_dual.lab_tgt = depth;
    if (!d || !d->im.view) return;
    if (s_dual.kind == DK_ZD && fresh) { s_dual.first++; return; }
    VkPipeline p = pipe;
    if (s_dual.kind == DK_ZDT) {
        if (!with_stencil) return;
        p = vk_pass_pipeline(VK_PASS_DUALT_Z, kDualZrgbaTestFS, "dual test: depth-as-RGBA8 one bit flipped", rp, 1);
        if (!p) return;
    }
    if (!s_dual.zR.img || s_dual.zw != w || s_dual.zh != h) {
        vk_tq_sync();
        if (s_dual.zfb) { vk_batch_retire_fb(s_dual.zfb); s_dual.zfb = VK_NULL_HANDLE; }
        if (s_dual.zR.img) vk_destroy_image(&s_dual.zR);
        memset(&s_dual.zR, 0, sizeof s_dual.zR);
        if (vk_create_image(&s_dual.zR, VK_FORMAT_R8G8B8A8_UNORM, w, h, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT)) return;
        vk_barrier_image(s_dual.zR.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED);
        s_dual.zfb = vk_pass_framebuffer(rp, &s_dual.zR.view, 1, w, h);
        s_dual.zw = w; s_dual.zh = h;
        if (!s_dual.zfb) { s_dual.zw = 0; return; }
    }
    vk_pass_record(rp, s_dual.zfb, p, zset, w, h);        /* the scratch run (ring order, as the real one) */
    if (s_dual.kind == DK_ZD) {                             /* dst still holds the previous decode */
        dual_direct();
        s_dual.inst_seq++;
        dual_cmp(s_dual.zR.view, d->im.view, w, h, DC_COLOR, s_dual.kind, 0, 0, 0);
    }
}
static void vk_dual_zrgba_after(u32 w, u32 h, u32 dst)
{
    if (s_dual.kind == DK_ZD) return;                      /* compared before the real decode */
    const vk_eng_obj* d = vk_eng_get(dst, VK_ENG_COLOR);
    if (!d || !d->im.view || !s_dual.zR.img || s_dual.zw != w || s_dual.zh != h) return;
    dual_direct();
    s_dual.inst_seq++;
    dual_cmp(s_dual.zR.view, d->im.view, w, h, DC_COLOR, s_dual.kind, 0, 0, 0);
}
/* a snapshot pass into t just recorded (rp, pipe, zset as it used) */
static void vk_dual_zr32_after(VkRenderPass rp, VkPipeline pipe, VkDescriptorSet zset, u32 w, u32 h, u32 zh, const vk_eng_obj* t)
{
    if (!t || !t->im.view) return;
    if (s_dual.kind == DK_ZD) {
        u32 k = 0;
        while (k < 8 && !(s_dual.zp[k].depth == zh && s_dual.zp[k].w == w && s_dual.zp[k].h == h)) k++;
        if (k == 8) {                                      /* a new entry (round robin) */
            static u32 rr; k = rr++ % 8u;
            vk_tq_sync();
            if (s_dual.zp[k].fb) vk_batch_retire_fb(s_dual.zp[k].fb);
            if (s_dual.zp[k].im.img) vk_destroy_image(&s_dual.zp[k].im);
            memset(&s_dual.zp[k], 0, sizeof s_dual.zp[k]);
            if (vk_create_image(&s_dual.zp[k].im, VK_FORMAT_R32_SFLOAT, w, h, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT)) { memset(&s_dual.zp[k], 0, sizeof s_dual.zp[k]); return; }
            vk_barrier_image(s_dual.zp[k].im.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED);
            s_dual.zp[k].fb = vk_pass_framebuffer(rp, &s_dual.zp[k].im.view, 1, w, h);
            if (!s_dual.zp[k].fb) { vk_destroy_image(&s_dual.zp[k].im); memset(&s_dual.zp[k], 0, sizeof s_dual.zp[k]); return; }
            s_dual.zp[k].depth = zh; s_dual.zp[k].w = w; s_dual.zp[k].h = h;
        }
        if (s_dual.zp[k].valid) {
            dual_direct();
            s_dual.inst_seq++;
            dual_cmp(t->im.view, s_dual.zp[k].im.view, w, h, DC_FLOAT, s_dual.kind, 1, 0, 0);
        } else s_dual.first++;
        vk_pass_record(rp, s_dual.zp[k].fb, pipe, zset, w, h);   /* the previous one for the next time */
        s_dual.zp[k].valid = 1;
        return;
    }
    VkPipeline p = pipe;
    if (s_dual.kind == DK_ZDT && !(p = vk_pass_pipeline(VK_PASS_DUALT_Z32, kDualZr32TestFS, "dual test: R32F one bit flipped", rp, 1))) return;
    if (!s_dual.z32R.img || s_dual.z32w != w || s_dual.z32h != h) {
        vk_tq_sync();
        if (s_dual.z32fb) { vk_batch_retire_fb(s_dual.z32fb); s_dual.z32fb = VK_NULL_HANDLE; }
        if (s_dual.z32R.img) vk_destroy_image(&s_dual.z32R);
        memset(&s_dual.z32R, 0, sizeof s_dual.z32R);
        if (vk_create_image(&s_dual.z32R, VK_FORMAT_R32_SFLOAT, w, h, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                            VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT)) return;
        vk_barrier_image(s_dual.z32R.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED);
        s_dual.z32fb = vk_pass_framebuffer(rp, &s_dual.z32R.view, 1, w, h);
        s_dual.z32w = w; s_dual.z32h = h;
        if (!s_dual.z32fb) { s_dual.z32w = 0; return; }
    }
    vk_pass_record(rp, s_dual.z32fb, p, zset, w, h);
    dual_direct();
    s_dual.inst_seq++;
    dual_cmp(s_dual.z32R.view, t->im.view, w, h, DC_FLOAT, s_dual.kind, 1, 0, 0);
}
