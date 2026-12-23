/* vk_light_cluster.inc -- the clustered light pass (pc/gpu, track R2b; PS3_PC_LIGHT_CLUSTER, default 1).
 *
 * Today's pass (G2 / G3) draws the whole screen: every pixel reads depth and normals and rebuilds its position, lit or
 * not, after a full-screen pass that writes two RGBA32F box targets and one that tests every light against every 16x16
 * tile. Here:
 *   1. compute, one group per tile: the box of the tile's geometry and the distance slices it fills
 *   2. compute, one group per 8x8 tiles: the lights that reach the cell, from those the ones that reach each tile, and
 *      the list of the tiles that have one, straight into an indirect draw
 *   3. one draw of those tiles. The render pass CLEARS to what the original writes for a pixel without light, so sky
 *      and unlit tiles are never shaded. A pixel walks (its tile's lights) AND (its distance slice's lights).
 * No light in the frame: the clear alone.
 *
 * The commands of a pass go to the recording worker as one record (TQ_BCALL): no new recorder operations.
 * Shaders: vulkan/rsx_vk_light_cluster_glsl.h; the light list: pc_light_list.h; the knobs: pc_light_shadow.h.
 *
 * Included by rsx_vulkan_backend.c in front of vk_eng_light_pass, and by tests/test_vk_light_cluster.c (VK_LCL_TEST)
 * with its own small device, so what is tested is this code. */
#include "vulkan/rsx_vk_light_cluster_glsl.h"
#include "pc_light_list.h"
#include "pc_light_shadow.h"

#define VK_LCL_BINDINGS 7u
#define VK_LCL_HOST_OFF ((sizeof(rsx_gpu_light_params) + 255u) & ~(size_t)255u)     /* the Host block behind the lights */
#define VK_LCL_WORK_BYTES(t) ((VkDeviceSize)PC_LL_SLICES * PC_LL_WORDS * 4u + (VkDeviceSize)(t) * 32u)
#define VK_LCL_BITS_BYTES(t) ((VkDeviceSize)(t) * 4u * (1u + PC_LL_WORDS))
#define VK_LCL_DRAW_BYTES(t) (16u + (VkDeviceSize)(t) * 4u)

static PFN_vkCreateComputePipelines s_lcl_ccp;
static PFN_vkCmdDispatch            s_lcl_dispatch;
static PFN_vkCmdDrawIndirect        s_lcl_drawind;

static struct {
    int                   tried, ok;
    VkDescriptorSetLayout dsl;
    VkPipelineLayout      lay;
    VkDescriptorPool      pool;
    VkDescriptorSet       set[VK_FIF_MAX][VK_PASS_RING];
    vk_buffer             in[VK_FIF_MAX][VK_PASS_RING];     /* the light block + Host, written by the CPU */
    vk_buffer             work, bits, draw;                 /* GPU memory, shared by the frames (ordered by barriers) */
    u32                   tiles;                            /* what those three hold */
    VkPipeline            bounds, cells, light[2];          /* light: [1] with PS3RECOMP_LIGHT_DITHER */
    VkRenderPass          rp;                               /* rp_light's with loadOp CLEAR: the same framebuffer fits */
} s_lcl;

typedef struct {
    VkCommandBuffer  cb;
    VkPipeline       bounds, cells, light;
    VkPipelineLayout lay;
    VkDescriptorSet  set;
    VkRenderPass     rp;
    VkFramebuffer    fb;
    VkBuffer         draw;
    u32              w, h, tx, ty, lights, log;
} vk_lcl_args;

/* Everything one pass records, in one go (the recording worker's thread, or the caller's when nothing is queued). */
static void vk_lcl_run(const u8* p)
{
    vk_lcl_args a;
    memcpy(&a, p, sizeof a);
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                           .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT };
    /* behind everything before it: the normals copy and the depth snapshot, the last frame's use of the lists */
    (pvkCmdPipelineBarrier)(a.cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    if (a.lights) {
        (pvkCmdBindDescriptorSets)(a.cb, VK_PIPELINE_BIND_POINT_COMPUTE, a.lay, 0, 1, &a.set, 0, NULL);
        (pvkCmdBindPipeline)(a.cb, VK_PIPELINE_BIND_POINT_COMPUTE, a.bounds);
        s_lcl_dispatch(a.cb, a.tx, a.ty, 1);
        mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        (pvkCmdPipelineBarrier)(a.cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        (pvkCmdBindPipeline)(a.cb, VK_PIPELINE_BIND_POINT_COMPUTE, a.cells);
        s_lcl_dispatch(a.cb, (a.tx + 7u) / 8u, (a.ty + 7u) / 8u, 1);
        mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT | (a.log ? VK_ACCESS_HOST_READ_BIT : 0u);
        (pvkCmdPipelineBarrier)(a.cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | (a.log ? VK_PIPELINE_STAGE_HOST_BIT : 0u), 0, 1, &mb, 0, NULL, 0, NULL);
    }
    /* what the original writes where no light reaches: rgb 0 and the scale byte of an empty sum (90); specular 0 */
    const VkClearValue cv[2] = { { .color = { .float32 = { 0.0f, 0.0f, 0.0f, 90.0f / 255.0f } } }, { .color = { .float32 = { 0.0f, 0.0f, 0.0f, 0.0f } } } };
    VkRenderPassBeginInfo rbi = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = a.rp, .framebuffer = a.fb,
                                  .renderArea = { { 0, 0 }, { a.w, a.h } }, .clearValueCount = 2, .pClearValues = cv };
    (pvkCmdBeginRenderPass)(a.cb, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    if (a.lights) {
        const VkViewport vp = { 0.0f, 0.0f, (float)a.w, (float)a.h, 0.0f, 1.0f };
        const VkRect2D sc = { { 0, 0 }, { a.w, a.h } };
        (pvkCmdBindPipeline)(a.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, a.light);
        (pvkCmdSetViewport)(a.cb, 0, 1, &vp);
        (pvkCmdSetScissor)(a.cb, 0, 1, &sc);
        (pvkCmdBindDescriptorSets)(a.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, a.lay, 0, 1, &a.set, 0, NULL);
        s_lcl_drawind(a.cb, a.draw, 0, 1, 16);
    }
    (pvkCmdEndRenderPass)(a.cb);
}

/* The objects that do not depend on a size. Made once, at the first frame (vk_fif_advance), not at the first light. */
static int vk_lcl_init(void)
{
    if (s_lcl.tried) return s_lcl.ok ? 0 : -1;
    s_lcl.tried = 1;
    s_lcl_ccp = (PFN_vkCreateComputePipelines)vk_made_fn(s_vk.device, "vkCreateComputePipelines");
    s_lcl_dispatch = (PFN_vkCmdDispatch)pvkGetDeviceProcAddr(s_vk.device, "vkCmdDispatch");
    s_lcl_drawind = (PFN_vkCmdDrawIndirect)pvkGetDeviceProcAddr(s_vk.device, "vkCmdDrawIndirect");
    if (!s_lcl_ccp || !s_lcl_dispatch || !s_lcl_drawind) { VK_LOG("light clusters: no compute entry points\n"); return -1; }
    const VkShaderStageFlags cs = VK_SHADER_STAGE_COMPUTE_BIT, vs = VK_SHADER_STAGE_VERTEX_BIT, fs = VK_SHADER_STAGE_FRAGMENT_BIT;
    const VkDescriptorType ub = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, sm = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, sb = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    const VkDescriptorSetLayoutBinding b[VK_LCL_BINDINGS] = {
        { 0, ub, 1, cs | vs | fs, NULL }, { 1, sm, 1, fs, NULL }, { 2, sm, 1, cs | fs, NULL }, { 3, sb, 1, cs | fs, NULL },
        { 4, sb, 1, cs | fs, NULL }, { 5, sb, 1, cs | vs, NULL }, { 6, sb, 1, cs, NULL } };
    VkDescriptorSetLayoutCreateInfo lci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = VK_LCL_BINDINGS, .pBindings = b };
    if (pvkCreateDescriptorSetLayout(s_vk.device, &lci, NULL, &s_lcl.dsl) != VK_SUCCESS) return -1;
    VkPipelineLayoutCreateInfo pl = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &s_lcl.dsl };
    if (pvkCreatePipelineLayout(s_vk.device, &pl, NULL, &s_lcl.lay) != VK_SUCCESS) return -1;
    const u32 nset = VK_FIF_MAX * VK_PASS_RING;
    const VkDescriptorPoolSize ps[3] = { { ub, nset }, { sm, nset * 2u }, { sb, nset * 4u } };
    VkDescriptorPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = nset, .poolSizeCount = 3, .pPoolSizes = ps };
    if (pvkCreateDescriptorPool(s_vk.device, &pci, NULL, &s_lcl.pool) != VK_SUCCESS) return -1;
    for (u32 f = 0; f < VK_FIF_MAX; f++)
        for (u32 r = 0; r < VK_PASS_RING; r++) {
            VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = s_lcl.pool,
                                               .descriptorSetCount = 1, .pSetLayouts = &s_lcl.dsl };
            if (pvkAllocateDescriptorSets(s_vk.device, &ai, &s_lcl.set[f][r]) != VK_SUCCESS) return -1;
            if (vk_create_host_buffer(&s_lcl.in[f][r], VK_LCL_HOST_OFF + sizeof(pc_ll_host),
                                      VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) || !s_lcl.in[f][r].coherent) return -1;
        }
    const char* const src[2] = { kVkLclBoundsCS, kVkLclCellsCS };
    VkPipeline* const dst[2] = { &s_lcl.bounds, &s_lcl.cells };
    for (u32 k = 0; k < 2; k++) {
        const VkShaderModule m = vk_pass_module(src[k], RSX_SHADER_STAGE_COMPUTE, k ? "light cells" : "light tile bounds");
        if (!m) return -1;
        VkComputePipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main" },
            .layout = s_lcl.lay };
        const VkResult r = s_lcl_ccp(s_vk.device, VK_LCL_PCACHE, 1, &ci, NULL, dst[k]);
        pvkDestroyShaderModule(s_vk.device, m, NULL);
        if (r != VK_SUCCESS) { VK_LOG("light clusters: compute pipeline %u failed (%d)\n", k, (int)r); return -1; }
    }
    VkAttachmentDescription att[2]; VkAttachmentReference ref[2];
    for (u32 i = 0; i < 2; i++) {
        att[i] = (VkAttachmentDescription){ .format = VK_FORMAT_R8G8B8A8_UNORM, .samples = VK_SAMPLE_COUNT_1_BIT,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = VK_IMAGE_LAYOUT_GENERAL, .finalLayout = VK_IMAGE_LAYOUT_GENERAL };
        ref[i] = (VkAttachmentReference){ i, VK_IMAGE_LAYOUT_GENERAL };
    }
    VkSubpassDescription sub = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 2, .pColorAttachments = ref };
    VkRenderPassCreateInfo rci = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 2, .pAttachments = att, .subpassCount = 1, .pSubpasses = &sub };
    if (pvkCreateRenderPass(s_vk.device, &rci, NULL, &s_lcl.rp) != VK_SUCCESS) return -1;
    const VkShaderModule vm = vk_pass_module(kVkLclVS, RSX_SHADER_STAGE_VERTEX, "light tiles vertex");
    if (!vm) return -1;
    int bad = 0;
    for (u32 d = 0; d < 2 && !bad; d++) {
        const VkShaderModule fm = vk_pass_module(d ? kVkLclDitherFS : kVkLclFS, RSX_SHADER_STAGE_FRAGMENT, "clustered light");
        if (!fm) { bad = 1; break; }
        const VkPipelineShaderStageCreateInfo st[2] = {
            { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vm, .pName = "main" },
            { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fm, .pName = "main" } };
        const VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
        const VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
        const VkPipelineViewportStateCreateInfo vps = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1 };
        const VkPipelineRasterizationStateCreateInfo ras = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1.0f };
        const VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
        const VkPipelineColorBlendAttachmentState cba[2] = { { .colorWriteMask = 0xFu }, { .colorWriteMask = 0xFu } };
        const VkPipelineColorBlendStateCreateInfo cb = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 2, .pAttachments = cba };
        const VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
        const VkPipelineDynamicStateCreateInfo dy = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn };
        const VkGraphicsPipelineCreateInfo gci = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 2, .pStages = st,
            .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vps, .pRasterizationState = &ras, .pMultisampleState = &ms,
            .pColorBlendState = &cb, .pDynamicState = &dy, .layout = s_lcl.lay, .renderPass = s_lcl.rp, .subpass = 0 };
        bad = vk_sc_create_pipeline(&gci, &s_lcl.light[d], 3) != VK_SUCCESS;
        pvkDestroyShaderModule(s_vk.device, fm, NULL);
    }
    pvkDestroyShaderModule(s_vk.device, vm, NULL);
    if (bad) return -1;
    s_lcl.ok = 1;
    return 0;
}

/* The lists for `tiles` tiles: they only grow (a picture that changes its size between frames keeps them). */
static int vk_lcl_room(u32 tiles)
{
    if (tiles <= s_lcl.tiles) return 0;
    s_lcl.tiles = 0;
    vk_destroy_buffer(&s_lcl.work); vk_destroy_buffer(&s_lcl.bits); vk_destroy_buffer(&s_lcl.draw);
    const VkBufferUsageFlags sb = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    if (vk_create_device_buffer(&s_lcl.work, VK_LCL_WORK_BYTES(tiles), sb) || vk_create_device_buffer(&s_lcl.bits, VK_LCL_BITS_BYTES(tiles), sb) ||
        vk_create_device_buffer(&s_lcl.draw, VK_LCL_DRAW_BYTES(tiles), sb | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT)) {
        vk_destroy_buffer(&s_lcl.work); vk_destroy_buffer(&s_lcl.bits); vk_destroy_buffer(&s_lcl.draw);
        return -1;
    }
    s_lcl.tiles = tiles;
    return 0;
}

static void vk_lcl_write_set(VkDescriptorSet set, const vk_buffer* in, VkDeviceSize light_bytes, VkImageView normals, VkImageView depth, VkSampler samp)
{
    const VkDescriptorBufferInfo bi[5] = { { in->buf, 0, light_bytes }, { s_lcl.work.buf, 0, VK_WHOLE_SIZE }, { s_lcl.bits.buf, 0, VK_WHOLE_SIZE },
                                           { s_lcl.draw.buf, 0, VK_WHOLE_SIZE }, { in->buf, VK_LCL_HOST_OFF, sizeof(pc_ll_host) } };
    const VkDescriptorImageInfo ii[2] = { { samp, normals, VK_IMAGE_LAYOUT_GENERAL }, { samp, depth, VK_IMAGE_LAYOUT_GENERAL } };
    VkWriteDescriptorSet w[VK_LCL_BINDINGS];
    for (u32 k = 0; k < VK_LCL_BINDINGS; k++) {
        w[k] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = k, .descriptorCount = 1,
            .descriptorType = k == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : k <= 2 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER };
        if (k == 1 || k == 2) w[k].pImageInfo = &ii[k - 1u]; else w[k].pBufferInfo = &bi[k ? k - 2u : 0u];
    }
    pvkUpdateDescriptorSets(s_vk.device, VK_LCL_BINDINGS, w, 0, NULL);
}

#ifndef VK_LCL_TEST
/* one record for the worker, or here when it cannot be queued */
static void vk_lcl_record(const vk_lcl_args* a)
{
    t_vk_cmd_seq++; t_vk_other++; t_vk_other_line = __LINE__;      /* the barrier helpers: something was recorded */
#if defined(_WIN32) || defined(__linux__)
    tq_bcall* r = (tq_bcall*)(void*)tq_alloc(TQ_BCALL, (u32)(sizeof(tq_bcall) + sizeof *a), a->cb);
    if (r) { r->run = vk_lcl_run; memcpy(r + 1, a, sizeof *a); tq_commit((const u8*)r); return; }
#endif
    vk_lcl_run((const u8*)a);
}

/* PS3_PC_LIGHT_LOG=<n>: every n-th light pass, the numbers of the pass that used this buffer before */
static void vk_lcl_log(const pc_ll_host* h, const pc_ll_stats* st, u32 tiles)
{
    static int every = -1; static u32 n;
    static struct { u64 passes, given, kept, dim, tiny, fading, bad; } sum;
    if (every < 0) { const char* e = getenv("PS3_PC_LIGHT_LOG"); every = (e && *e) ? atoi(e) : 0; if (every < 0) every = 0; }
    sum.passes++; sum.given += st->given; sum.kept += st->kept; sum.dim += st->dim; sum.tiny += st->tiny; sum.fading += st->fading; sum.bad += st->bad;
    if (!every || ++n % (u32)every) return;
    const double p = (double)sum.passes;
    fprintf(stderr, "[lights] lists: %.1f given, %.1f kept (%.1f below a step, %.1f too small, %.1f fading, %.1f not finite) a pass over %llu; "
                    "last measured: %u tiles, %u with geometry, %u lit, %.2f lights a lit tile, most %u\n",
            (double)sum.given / p, (double)sum.kept / p, (double)sum.dim / p, (double)sum.tiny / p, (double)sum.fading / p, (double)sum.bad / p,
            (unsigned long long)sum.passes, tiles, h->n_geo, h->n_lit, h->n_lit ? (double)h->n_sum / h->n_lit : 0.0, h->n_max);
    memset(&sum, 0, sizeof sum);
}

/* vk_eng_light_pass's body for this path: 0 = recorded, -1 = not here (the caller goes the old way). fb: the light
 * outputs' framebuffer (made with rp_light, compatible with s_lcl.rp); most: the tiles of the largest picture size to come
 * (dynamic resolution: a step makes nothing); lk: the pass's place in the batch's ring. */
static int vk_lcl_pass(const rsx_gpu_light_params* in, VkImageView nv, VkImageView zv, VkFramebuffer fb, u32 lw, u32 lh, u32 most, u32 lk, int dither, int check)
{
    if (vk_lcl_init() || lk >= VK_PASS_RING) return -1;
    const u32 tx = (lw + 15u) / 16u, ty = (lh + 15u) / 16u;
    if (tx * ty < 32u || vk_lcl_room(most > tx * ty ? most : tx * ty)) return -1;
    static int log = -1;
    if (log < 0) { const char* e = getenv("PS3_PC_LIGHT_LOG"); log = e && atoi(e) > 0; }
    vk_buffer* const b = &s_lcl.in[s_fif_cur][lk];
    pc_ll_host* const host = (pc_ll_host*)(void*)((u8*)b->ptr + VK_LCL_HOST_OFF);
    VkDeviceSize lbytes = vk_light_ubo_bytes();                 /* the struct, or the device's uniform range */
    const u32 fit = (u32)((lbytes - offsetof(rsx_gpu_light_params, light)) / sizeof in->light[0]);
    /* built in ordinary memory, then copied: the slice lists are read-modify-write, the buffer may be write-combined */
    static rsx_gpu_light_params lp; static pc_ll_host lh_;
    pc_ll_stats st;
    const u32 n = pc_ll_build(&lp, &lh_, in, fit, (float)lw, (float)lh, check ? 0.0f : pc_ls(PC_LS_LIGHT_CUT), check ? 0.0f : pc_ls(PC_LS_LIGHT_MIN_PX), &st);
    {   /* pc_stats.h: once a light pass */
        static uint64_t *given, *kept, *tiles;
        if (!given) {
            given = pc_stat_slot("Lights and shadows", "lights", "lights the game asked for", PC_STAT_COUNT);
            kept = pc_stat_slot("Lights and shadows", "lights drawn", "lights that are big and bright enough to draw", PC_STAT_COUNT);
            tiles = pc_stat_slot("Lights and shadows", "screen tiles for lights", "16x16 screen squares the lights are sorted into", PC_STAT_COUNT);
        }
        pc_stat_add(given, st.given); pc_stat_add(kept, st.kept); pc_stat_add(tiles, tx * ty);
    }
    if (log) { pc_ll_host seen; seen.n_geo = host->n_geo; seen.n_lit = host->n_lit; seen.n_sum = host->n_sum; seen.n_max = host->n_max; vk_lcl_log(&seen, &st, tx * ty); }
    memcpy(b->ptr, &lp, offsetof(rsx_gpu_light_params, light) + (size_t)n * sizeof lp.light[0]);
    lh_.flags = (u32)log; lh_.n_geo = lh_.n_lit = lh_.n_sum = lh_.n_max = 0;
    memcpy(host->sm, lh_.sm, sizeof lh_.sm);
    memcpy(host->ls, lh_.ls, (size_t)n * sizeof lh_.ls[0]);
    memcpy(&host->flags, &lh_.flags, sizeof lh_ - offsetof(pc_ll_host, flags));
    vk_lcl_write_set(s_lcl.set[s_fif_cur][lk], b, lbytes, nv, zv, s_vk.sampler);
    if (vk_begin()) return -1;
    const vk_lcl_args a = { .cb = s_vk.cmd, .bounds = s_lcl.bounds, .cells = s_lcl.cells, .light = s_lcl.light[dither ? 1 : 0], .lay = s_lcl.lay,
                            .set = s_lcl.set[s_fif_cur][lk], .rp = s_lcl.rp, .fb = fb, .draw = s_lcl.draw.buf, .w = lw, .h = lh, .tx = tx, .ty = ty,
                            .lights = n, .log = (u32)log };
    if (s_bsite_on > 0) vk_bsite_note("light_clusters", __LINE__);
    vk_gprof_stamp(GP_BGAP, lw, lh);
    vk_lcl_record(&a);
    vk_gprof_stamp(GP_BPASS, s_gp.on == 2 ? __LINE__ * 4u : lw, lh);
    return 0;
}
/* vk_eng_light_pass's way in: the diffuse output's handle, 0 = not here, the caller goes the old way.
 * PS3RECOMP_VK_LIGHT_CULL keeps its meaning: 0 = the original shader, 2 = every 60th pass also the original, both read
 * back and compared (the lists are then exact: cut and fade at 0). */
static u32 vk_lcl_light_pass(void* user, u32 normals, u32 depth, u32 w, u32 h, const void* params, u32 param_bytes, u32* spec_out)
{
    if (!pc_lsi(PC_LS_CLUSTER) || param_bytes < sizeof(rsx_gpu_light_params)) return 0;
    const int mode = vk_light_cull_mode();
    if (!mode || vk_lcl_init()) return 0;
    const VkImageView nv = vk_eng_sample_view(normals), zv = vk_eng_sample_view(depth);
    const VkRenderPass rp = vk_pass_render_pass(&s_lp.rp_light, VK_FORMAT_R8G8B8A8_UNORM, 2);
    if (!nv || !zv || !rp) return 0;
    u32 lw, lh;
    if (vk_light_out_make(user, normals, w, h, rp, &lw, &lh)) return 0;
    u32 lk = 0;                                     /* the pass's place in the batch, as the old path counts it */
    if (s_batch.recording) {
        lk = (u32)s_batch.light_pending;
        if (lk >= vk_pass_ring()) { vk_batch_flush(); lk = 0; }
    }
    const int dither = ps3_lightfx_get(PS3_LFX_LIGHT_DITHER) != 0, check = mode == 2;
    u32 aw = lw, ah = lh;                           /* [drs] the lists: the largest step's */
    if (s_eobj[normals].scaled) vk_drs_full_guest(w, h, &aw, &ah);
    if (vk_lcl_pass((const rsx_gpu_light_params*)params, nv, zv, s_lp.light_fb, lw, lh, ((aw + 15u) / 16u) * ((ah + 15u) / 16u), lk, dither, check)) return 0;
    if (check) {
        const VkPipeline po = dither ? vk_pass_pipeline(VK_PASS_LIGHT_DITHER, kVkLightDitherFS, "GPU light (dither)", rp, 2)
                                     : vk_pass_pipeline(VK_PASS_LIGHT, kVkLightFS, "GPU light", rp, 2);
        const VkDescriptorSet lset = lk ? s_lp.xset[lk - 1u][VK_PASS_LIGHT] : s_lp.set[VK_PASS_LIGHT];
        vk_buffer u = s_lcl.in[s_fif_cur][lk];
        const int n = (int)((const rsx_gpu_light_params*)u.ptr)->count;
        u.size = vk_light_ubo_bytes();
        vk_pass_write_set(lset, &u, nv, zv, VK_NULL_HANDLE);
        if (po) vk_light_cull_check(rp, po, lset, lw, lh, n);
    }
    if (s_batch.recording) s_batch.light_pending = (int)lk + 1;
    else if (vk_submit_and_wait()) return 0;
    *spec_out = s_lp.light_out[1];
    return s_lp.light_out[0];
}
/* the device goes (vk_eng_passes_shutdown) */
static void vk_lcl_shutdown(void)
{
    const VkDevice d = s_vk.device;
    for (u32 f = 0; f < VK_FIF_MAX; f++) for (u32 r = 0; r < VK_PASS_RING; r++) vk_destroy_buffer(&s_lcl.in[f][r]);
    vk_destroy_buffer(&s_lcl.work); vk_destroy_buffer(&s_lcl.bits); vk_destroy_buffer(&s_lcl.draw);
    if (s_lcl.bounds) pvkDestroyPipeline(d, s_lcl.bounds, NULL);
    if (s_lcl.cells) pvkDestroyPipeline(d, s_lcl.cells, NULL);
    for (u32 k = 0; k < 2; k++) if (s_lcl.light[k]) pvkDestroyPipeline(d, s_lcl.light[k], NULL);
    if (s_lcl.rp) pvkDestroyRenderPass(d, s_lcl.rp, NULL);
    if (s_lcl.pool) pvkDestroyDescriptorPool(d, s_lcl.pool, NULL);
    if (s_lcl.lay) pvkDestroyPipelineLayout(d, s_lcl.lay, NULL);
    if (s_lcl.dsl) pvkDestroyDescriptorSetLayout(d, s_lcl.dsl, NULL);
    memset(&s_lcl, 0, sizeof s_lcl);
}
static void vk_lcl_set_switch(int on) { ps3_setting_apply("PS3_PC_LIGHT_CLUSTER", on ? "1" : "0"); }   /* read at every pass */
/* the pipelines, once, while nothing is on screen that could stutter (the first frame) */
static void vk_lcl_prepare(void)
{
    static int done;
    if (done) return;
    done = 1;
    pc_switch_add("PS3_PC_LIGHT_CLUSTER", "Lights and shadows", "lights are drawn only on the pixels they reach",
                  pc_lsi(PC_LS_CLUSTER), vk_lcl_set_switch);
    if (!pc_lsi(PC_LS_CLUSTER) || !rsx_hlsl_to_spirv_available()) return;
    if (!s_lp.tried && vk_pass_init()) return;
    const int bad = vk_lcl_init();
    fprintf(stderr, "[lights] clustered light pass: %s (PS3_PC_LIGHT_CLUSTER; 0 = the old pass)\n",
            bad ? "NOT available here, the old pass draws" : "on, 16x16 tiles x 64 distance slices, lit tiles only");
}
#endif
