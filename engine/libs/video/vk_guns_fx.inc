/*
 * ps3recomp - (guns) the lightning of Cole's guns on the GPU (libs/game/pc_guns_fx.h; rsx_guns_fx.inc asks for it). Included by
 * rsx_vulkan_backend.c after vk_post.inc, whose render pass and framebuffer table it uses.
 *
 * vk_eng_gfx_caps  once, at the engine's start and only with PS3_PC_GUNS=1: the pipeline, the buffers and the descriptor sets. Nothing
 *                  is made at the first shot. 0 = it cannot run here; the guns are then only heard.
 * vk_eng_gfx_run   one pass, one draw, into the lit picture (or, for the reticle's tick, the finished one). It only records, so it goes
 *                  through the recording worker's ring in order with the draws, without waiting for it. A frame that has no room left
 *                  leaves it out; it never waits for the GPU.
 */
#include "vulkan/pc_guns_fx_glsl.h"
#include "../game/pc_guns_fx.h"

#define VK_GFX_SETS 5u
#define VK_GFX_PIC_W 1280u
#define VK_GFX_PIC_H 720u
#define VK_GFX_UBO  (16u * 4u + PC_GFX_MARKS * (u32)sizeof(pc_gfx_mark))
_Static_assert(sizeof(pc_gfx_mark) == 64, "the shader's Mark");
_Static_assert(sizeof(pc_gfx_vert) == 48, "the vertex layout below");
static struct {
    int tried, ok;
    VkRenderPass rp; VkShaderModule vs, fs; VkDescriptorSetLayout dsl; VkPipelineLayout lay; VkPipeline pipe, calm; VkDescriptorPool pool;
    VkRenderPass mrp; VkPipeline mpipe;                             /* the same into the upscalers' mask (R8) */
    struct { VkDescriptorSet set; u32 f, gen, ni, i0, w, h; int32_t v0; u64 fl; } last;     /* the last draw into the scene */
    u64 masks;
    struct { VkDescriptorSet set[VK_GFX_SETS]; vk_buffer ubo, vb, ib; u32 n, nv, ni, gen; u64 fl; } r[VK_FIF_MAX];
    vk_image pic;                                                   /* the lit picture before our own light, for the rings on water (PIC_W x PIC_H) */
    vk_image cells; vk_buffer look;                                 /* 4 x 4 cells of 16 x 16 points: the walls that were hit (rsx_hits_fx.inc), below them the whole picture; and a copy for the CPU */
    VkDeviceSize step;
    u64 ran, left;
} s_gfxv;

static int vk_gfx_init(void)
{
    if (s_gfxv.tried) return s_gfxv.ok ? 0 : -1;
    s_gfxv.tried = 1;
    if (!rsx_hlsl_to_spirv_available()) return -1;
    const VkDevice d = s_vk.device;
    if (!(s_gfxv.rp = vk_post_render_pass(0, 1)) ||
        !(s_gfxv.vs = vk_pass_module(kVkGunsFxVS, RSX_SHADER_STAGE_VERTEX, "[guns] effects vertex")) ||
        !(s_gfxv.fs = vk_pass_module(kVkGunsFxFS, RSX_SHADER_STAGE_FRAGMENT, "[guns] effects"))) return -1;
    {   const u32 w = RSX_BE_GFX_LOOK_W, h = RSX_BE_GFX_LOOK_H;
        if (vk_create_image_levels(&s_gfxv.cells, VK_FORMAT_R8G8B8A8_UNORM, w, h, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT) || vk_begin()) return -1;
        vk_barrier_image(s_gfxv.cells.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED);
        if (vk_submit_and_wait()) return -1;
        if (vk_create_host_buffer(&s_gfxv.look, w * h * 4u, VK_BUFFER_USAGE_TRANSFER_DST_BIT) || !s_gfxv.look.coherent || !s_gfxv.look.ptr) memset(&s_gfxv.look, 0, sizeof s_gfxv.look);      /* (then nobody knows what a wall is made of) */
        else for (u32 k = 0; k < w * h; k++) ((u32*)s_gfxv.look.ptr)[k] = RSX_BE_GFX_LOOK_NONE;
    }
    { void* none = calloc(VK_GFX_PIC_W * VK_GFX_PIC_H, 4); const int bad = !none || vk_upload_texture(&s_gfxv.pic, none, VK_GFX_PIC_W, VK_GFX_PIC_H); free(none); if (bad) return -1; }
    const VkDescriptorSetLayoutBinding b[4] = {
        { 3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
        { 2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
        { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, NULL },
        { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL } };
    const VkDescriptorSetLayoutCreateInfo lci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 4, .pBindings = b };
    if (pvkCreateDescriptorSetLayout(d, &lci, NULL, &s_gfxv.dsl) != VK_SUCCESS) return -1;
    const VkPipelineLayoutCreateInfo plci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &s_gfxv.dsl };
    if (pvkCreatePipelineLayout(d, &plci, NULL, &s_gfxv.lay) != VK_SUCCESS) return -1;

    const VkPipelineShaderStageCreateInfo st[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = s_gfxv.vs, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = s_gfxv.fs, .pName = "main" } };
    const VkVertexInputBindingDescription vb = { 0, sizeof(pc_gfx_vert), VK_VERTEX_INPUT_RATE_VERTEX };
    const VkVertexInputAttributeDescription va[4] = {
        { 0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(pc_gfx_vert, x) }, { 1, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(pc_gfx_vert, u) },
        { 2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(pc_gfx_vert, r) }, { 3, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(pc_gfx_vert, kind) } };
    const VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = 1, .pVertexBindingDescriptions = &vb, .vertexAttributeDescriptionCount = 4, .pVertexAttributeDescriptions = va };
    const VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    const VkPipelineViewportStateCreateInfo vps = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1 };
    const VkPipelineRasterizationStateCreateInfo ras = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = VK_CULL_MODE_NONE, .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1.0f };
    const VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    /* light is added over a little less of what is behind; the picture's alpha is how much of a point the game's glow takes: the hot
     * middles raise it (a * a), so they glow as the game's own lights do */
    const VkPipelineColorBlendAttachmentState cba = { .blendEnable = VK_TRUE,
        .srcColorBlendFactor = VK_BLEND_FACTOR_ONE, .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .colorBlendOp = VK_BLEND_OP_ADD,
        .srcAlphaBlendFactor = VK_BLEND_FACTOR_CONSTANT_ALPHA, .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .alphaBlendOp = VK_BLEND_OP_ADD, .colorWriteMask = 0xFu };
    /* the picture's alpha is how much the game's glow takes of a point: with all of it a shot is one white cloud, so never more than this */
    const VkPipelineColorBlendStateCreateInfo cb = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &cba, .blendConstants = { 0, 0, 0, 0.30f } };
    const VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    const VkPipelineDynamicStateCreateInfo dy = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn };
    VkGraphicsPipelineCreateInfo gci = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 2, .pStages = st, .pVertexInputState = &vi,
        .pInputAssemblyState = &ia, .pViewportState = &vps, .pRasterizationState = &ras, .pMultisampleState = &ms, .pColorBlendState = &cb, .pDynamicState = &dy,
        .layout = s_gfxv.lay, .renderPass = s_gfxv.rp };
    if (vk_sc_create_pipeline(&gci, &s_gfxv.pipe, 3) != VK_SUCCESS) { s_gfxv.pipe = VK_NULL_HANDLE; return -1; }
    {   VkPipelineColorBlendAttachmentState nb = cba; nb.colorWriteMask = 0x7u; VkPipelineColorBlendStateCreateInfo nc = cb; nc.pAttachments = &nb;
        gci.pColorBlendState = &nc; if (vk_sc_create_pipeline(&gci, &s_gfxv.calm, 3) != VK_SUCCESS) s_gfxv.calm = VK_NULL_HANDLE;
        gci.pColorBlendState = &cb; }
    {   /* the mask: only where a temporal upscaler could be chosen; without it the guns look a little softer there */
        const VkAttachmentDescription att = { .format = VK_FORMAT_R8_UNORM, .samples = VK_SAMPLE_COUNT_1_BIT, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .initialLayout = VK_IMAGE_LAYOUT_GENERAL, .finalLayout = VK_IMAGE_LAYOUT_GENERAL };
        const VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_GENERAL };
        const VkSubpassDescription sub = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1, .pColorAttachments = &ref };
        const VkRenderPassCreateInfo rci = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1, .pAttachments = &att, .subpassCount = 1, .pSubpasses = &sub };
        const int32_t one = 1; const VkSpecializationMapEntry me = { 0, 0, 4 }; const VkSpecializationInfo sp = { 1, &me, 4, &one };
        VkPipelineShaderStageCreateInfo ms_[2] = { st[0], st[1] }; ms_[1].pSpecializationInfo = &sp;
        VkPipelineColorBlendAttachmentState mb = cba; mb.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR; mb.colorWriteMask = VK_COLOR_COMPONENT_R_BIT;
        VkPipelineColorBlendStateCreateInfo mc = cb; mc.pAttachments = &mb;
        if (pvkCreateRenderPass(d, &rci, NULL, &s_gfxv.mrp) == VK_SUCCESS) {
            gci.pStages = ms_; gci.pColorBlendState = &mc; gci.renderPass = s_gfxv.mrp;
            if (vk_sc_create_pipeline(&gci, &s_gfxv.mpipe, 1) != VK_SUCCESS) s_gfxv.mpipe = VK_NULL_HANDLE;
        }
    }

    const u32 n = VK_GFX_SETS * VK_FIF_MAX;
    const VkDescriptorPoolSize ps[2] = { { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, n }, { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, n * 3u } };
    const VkDescriptorPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = n, .poolSizeCount = 2, .pPoolSizes = ps };
    if (pvkCreateDescriptorPool(d, &pci, NULL, &s_gfxv.pool) != VK_SUCCESS) return -1;
    VkPhysicalDeviceProperties pp;
    pvkGetPhysicalDeviceProperties(s_vk.phys, &pp);
    const VkDeviceSize al = pp.limits.minUniformBufferOffsetAlignment ? pp.limits.minUniformBufferOffsetAlignment : 1u;
    s_gfxv.step = (VK_GFX_UBO + al - 1u) / al * al;
    VkDescriptorSetLayout lay[VK_GFX_SETS];
    for (u32 i = 0; i < VK_GFX_SETS; i++) lay[i] = s_gfxv.dsl;
    for (u32 f = 0; f < VK_FIF_MAX; f++) {
        const VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = s_gfxv.pool, .descriptorSetCount = VK_GFX_SETS, .pSetLayouts = lay };
        if (pvkAllocateDescriptorSets(d, &ai, s_gfxv.r[f].set) != VK_SUCCESS) return -1;
        if (vk_create_host_buffer(&s_gfxv.r[f].ubo, s_gfxv.step * VK_GFX_SETS, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT) || !s_gfxv.r[f].ubo.coherent || !s_gfxv.r[f].ubo.ptr ||
            vk_create_host_buffer(&s_gfxv.r[f].vb, PC_GFX_VERTS * sizeof(pc_gfx_vert), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT) || !s_gfxv.r[f].vb.coherent || !s_gfxv.r[f].vb.ptr ||
            vk_create_host_buffer(&s_gfxv.r[f].ib, PC_GFX_IDX * sizeof(u16), VK_BUFFER_USAGE_INDEX_BUFFER_BIT) || !s_gfxv.r[f].ib.coherent || !s_gfxv.r[f].ib.ptr) return -1;
    }
    s_gfxv.ok = 1;
    return 0;
}
/* rsx_draw_backend.gfx_caps */
static int vk_eng_gfx_caps(void* user)
{
    (void)user;
    const int ok = !vk_gfx_init();
    VK_LOG("[guns] own effects: %s%s\n", !ok ? "not available" : s_ropt.zdirect ? "ready" : "ready (the depth cannot be read here: they are not hidden behind walls)",
           ok && !s_gfxv.mpipe ? "; no mask for the temporal upscalers" : "");
    return ok;
}
/* rsx_draw_backend.gfx_run */
static void vk_eng_gfx_run(void* user, const rsx_be_gfx* p)
{
    (void)user;
    if (!s_gfxv.ok || ((!p->nv || !p->ni) && !p->grabs)) return;
    vk_eng_obj* o = vk_eng_get(p->out, VK_ENG_COLOR);
    u32 out = p->out;
    if (o && !p->depth && s_up.on)              /* the finished picture: where the HUD goes from here on */
        for (u32 k = 0; k < 4u; k++) if (s_up.tw[k].src == p->out && s_up.src == p->out && s_up.tw[k].hi) { out = s_up.tw[k].hi; o = vk_eng_get(out, VK_ENG_COLOR); break; }
    if (!o || !o->im.view || o->fmt != VK_FORMAT_R8G8B8A8_UNORM) return;
    u32 w = vk_res_obj_px_x(o, p->out_w), h = vk_res_obj_px(o, p->out_h);
    if (w > o->w) w = o->w;
    if (h > o->h) h = o->h;
    if (!w || !h) return;
    const vk_eng_obj* z = p->depth && s_ropt.zdirect ? vk_eng_get(p->depth, VK_ENG_DEPTH) : NULL;
    const int hidden = z && z->zv.view && z->w >= w && z->h >= h;
    if (hidden) vk_drs_touch(p->depth, 0);      /* [drs] */
    vk_drs_touch(out, 0);
    if (vk_begin()) return;
    if (p->grabs) {                             /* what the wall looks like where a bolt will hit */
        vk_barrier_all();
        for (u32 k = 0; k < 16u; k++) if (p->grabs >> k & 1u) {
            const int32_t e = (int32_t)(h / 90u > 4u ? h / 90u : 4u);     /* 12 points of 1080 to each side */
            int32_t x = (int32_t)(p->grab[k][0] * (float)w), y = (int32_t)(p->grab[k][1] * (float)h);
            x = x < e ? e : x > (int32_t)w - e ? (int32_t)w - e : x; y = y < e ? e : y > (int32_t)h - e ? (int32_t)h - e : y;
            const VkImageBlit bl = { .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .srcOffsets = { { x - e, y - e, 0 }, { x + e, y + e, 1 } },
                .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .dstOffsets = { { (int32_t)(k & 3u) * 16, (int32_t)(k >> 2) * 16, 0 }, { (int32_t)(k & 3u) * 16 + 16, (int32_t)(k >> 2) * 16 + 16, 1 } } };
            pvkCmdBlitImage(s_vk.cmd, o->im.img, VK_IMAGE_LAYOUT_GENERAL, s_gfxv.cells.img, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_LINEAR);
        }
        if (p->grabs >> 16 & 1u) {
            const VkImageBlit bl = { .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .srcOffsets = { { 0, 0, 0 }, { (int32_t)w, (int32_t)h, 1 } },
                .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .dstOffsets = { { 0, 0, 0 }, { (int32_t)VK_GFX_PIC_W, (int32_t)VK_GFX_PIC_H, 1 } } };
            pvkCmdBlitImage(s_vk.cmd, o->im.img, VK_IMAGE_LAYOUT_GENERAL, s_gfxv.pic.img, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_LINEAR);
        }
        vk_barrier_all();
        if (p->look && s_gfxv.look.ptr && (p->grabs & 0xFFFFu)) {     /* the same for the CPU, and the whole picture's light with it: it tells wood from stone by them */
            const VkImageBlit bl = { .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .srcOffsets = { { 0, 0, 0 }, { (int32_t)w, (int32_t)h, 1 } },
                .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .dstOffsets = { { 0, 64, 0 }, { 16, 80, 1 } } };
            pvkCmdBlitImage(s_vk.cmd, o->im.img, VK_IMAGE_LAYOUT_GENERAL, s_gfxv.cells.img, VK_IMAGE_LAYOUT_GENERAL, 1, &bl, VK_FILTER_LINEAR);
            vk_barrier_all();
            VkBufferImageCopy c[17]; u32 n = 0;
            for (u32 k = 0; k < 17u; k++) if (k == 16u || p->grabs >> k & 1u)
                c[n++] = (VkBufferImageCopy){ .bufferOffset = ((k >> 2) * 16u * RSX_BE_GFX_LOOK_W + (k & 3u) * 16u) * 4u, .bufferRowLength = RSX_BE_GFX_LOOK_W, .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                    .imageOffset = { (int32_t)(k & 3u) * 16, (int32_t)(k >> 2) * 16, 0 }, .imageExtent = { 16, 16, 1 } };
            pvkCmdCopyImageToBuffer(s_vk.cmd, s_gfxv.cells.img, VK_IMAGE_LAYOUT_GENERAL, s_gfxv.look.buf, n, c);
            const VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
            pvkCmdPipelineBarrier(s_vk.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
            __atomic_store_n(p->look, (const u32*)s_gfxv.look.ptr, __ATOMIC_RELEASE);
        }
        if (!p->nv || !p->ni) { if (!s_batch.recording) vk_submit_and_wait(); return; }
    }
    const u32 f = s_fif_cur;
    if (s_gfxv.r[f].gen != s_hz_gen || s_gfxv.r[f].fl != (u64)s_batch.flushes || !s_batch.recording) {
        s_gfxv.r[f].gen = s_hz_gen; s_gfxv.r[f].fl = (u64)s_batch.flushes; s_gfxv.r[f].n = s_gfxv.r[f].nv = s_gfxv.r[f].ni = 0;
    }
    if (s_gfxv.r[f].n >= VK_GFX_SETS || s_gfxv.r[f].nv + p->nv > PC_GFX_VERTS || s_gfxv.r[f].ni + p->ni > PC_GFX_IDX) { s_gfxv.left++; return; }
    const VkFramebuffer fb = vk_post_fb(s_gfxv.rp, out, p->out_w, p->out_h, w, h);
    if (!fb) return;
    const u32 at = s_gfxv.r[f].n++, v0 = s_gfxv.r[f].nv, i0 = s_gfxv.r[f].ni;
    s_gfxv.r[f].nv += p->nv; s_gfxv.r[f].ni += p->ni;
    memcpy((pc_gfx_vert*)s_gfxv.r[f].vb.ptr + v0, p->v, p->nv * sizeof(pc_gfx_vert));
    memcpy((u16*)s_gfxv.r[f].ib.ptr + i0, p->ix, p->ni * sizeof(u16));
    float u[4][4] = { { p->view[0], p->view[1], p->view[2], p->view[3] }, { (float)w, (float)h, 1.0f / (float)w, 1.0f / (float)h }, { hidden ? 1.0f : 0.0f, p->time, p->near_ > 0.0f ? p->near_ : 10.0f, 0 } };
    u8* const b = (u8*)s_gfxv.r[f].ubo.ptr + s_gfxv.step * at;
    memcpy(b, u, sizeof u);
    if (p->n_mark) memcpy(b + sizeof u, p->marks, (p->n_mark < PC_GFX_MARKS ? p->n_mark : PC_GFX_MARKS) * sizeof(pc_gfx_mark));
    const VkDescriptorSet set = s_gfxv.r[f].set[at];
    const VkDescriptorBufferInfo bi = { s_gfxv.r[f].ubo.buf, s_gfxv.step * at, VK_GFX_UBO };
    const VkDescriptorImageInfo ii = { s_vk.sampler, hidden ? z->zv.view : s_vk.dummy.view, VK_IMAGE_LAYOUT_GENERAL };
    const VkDescriptorImageInfo ci = { s_vk.sampler, s_gfxv.cells.view, VK_IMAGE_LAYOUT_GENERAL };
    const VkDescriptorImageInfo pi = { s_vk.sampler, s_gfxv.pic.view, VK_IMAGE_LAYOUT_GENERAL };
    const VkWriteDescriptorSet wr[4] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 3, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &pi },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 2, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ci },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &bi },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii } };
    pvkUpdateDescriptorSets(s_vk.device, 4, wr, 0, NULL);
    vk_barrier_all();
    const VkRect2D sc = { { 0, 0 }, { w, h } };
    const VkRenderPassBeginInfo rbi = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = s_gfxv.rp, .framebuffer = fb, .renderArea = sc };
    vk_gprof_stamp(GP_BGAP, w, h);
    pvkCmdBeginRenderPass(s_vk.cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    pvkCmdBindPipeline(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p->calm && s_gfxv.calm ? s_gfxv.calm : s_gfxv.pipe);
    const VkViewport vp = { 0.0f, 0.0f, (float)w, (float)h, 0.0f, 1.0f };
    pvkCmdSetViewport(s_vk.cmd, 0, 1, &vp);
    pvkCmdSetScissor(s_vk.cmd, 0, 1, &sc);
    pvkCmdBindDescriptorSets(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_gfxv.lay, 0, 1, &set, 0, NULL);
    const VkDeviceSize zero = 0;
    pvkCmdBindVertexBuffers(s_vk.cmd, 0, 1, &s_gfxv.r[f].vb.buf, &zero);
    pvkCmdBindIndexBuffer(s_vk.cmd, s_gfxv.r[f].ib.buf, 0, VK_INDEX_TYPE_UINT16);
    pvkCmdDrawIndexed(s_vk.cmd, p->ni, 1, i0, (int32_t)v0 - (int32_t)p->base, 0);
    pvkCmdEndRenderPass(s_vk.cmd);
    vk_gprof_stamp(GP_BPASS, s_gp.on == 2 ? 990u * 4u : w, h);
    s_gfxv.ran++;
    if (p->depth) { s_gfxv.last.set = set; s_gfxv.last.f = f; s_gfxv.last.gen = s_hz_gen; s_gfxv.last.fl = (u64)s_batch.flushes; s_gfxv.last.ni = p->ni; s_gfxv.last.i0 = i0; s_gfxv.last.v0 = (int32_t)v0 - (int32_t)p->base; s_gfxv.last.w = w; s_gfxv.last.h = h; }
    vk_barrier_all();                           /* what reads the picture next is a pass of the engine's own */
    if (o->ms.img) { o->ms_ok = 0; vk_ms_dirty(o, w, h); }       /* [aa] its multisampled twin is copied anew */
    if (!s_batch.recording) vk_submit_and_wait();
}
/* The lightning has no vectors of its own and is new in every picture: a temporal upscaler has to be told, or it takes thin bolts for
 * noise and smears them. Called (vk_upscale.inc, inside vk_up_direct) when this picture's mask has just been made. */
static void vk_gfx_mask(VkImageView view, u32 w, u32 h)
{
    if (!s_gfxv.ok || !s_gfxv.mpipe || !s_gfxv.last.ni) return;
    const u32 ni = s_gfxv.last.ni; s_gfxv.last.ni = 0;
    if (s_gfxv.last.f != s_fif_cur || s_gfxv.last.gen != s_hz_gen || s_gfxv.last.fl != (u64)s_batch.flushes || s_gfxv.last.w != w || s_gfxv.last.h != h) return;
    const VkFramebuffer fb = vk_pass_framebuffer(s_gfxv.mrp, &view, 1, w, h);
    if (!fb) return;
    vk_barrier_all();
    const VkRect2D sc = { { 0, 0 }, { w, h } }; const VkViewport vp = { 0.0f, 0.0f, (float)w, (float)h, 0.0f, 1.0f }; const VkDeviceSize zero = 0;
    const VkRenderPassBeginInfo rbi = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = s_gfxv.mrp, .framebuffer = fb, .renderArea = sc };
    pvkCmdBeginRenderPass(s_vk.cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    pvkCmdBindPipeline(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_gfxv.mpipe);
    pvkCmdSetViewport(s_vk.cmd, 0, 1, &vp);
    pvkCmdSetScissor(s_vk.cmd, 0, 1, &sc);
    pvkCmdBindDescriptorSets(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_gfxv.lay, 0, 1, &s_gfxv.last.set, 0, NULL);
    pvkCmdBindVertexBuffers(s_vk.cmd, 0, 1, &s_gfxv.r[s_gfxv.last.f].vb.buf, &zero);
    pvkCmdBindIndexBuffer(s_vk.cmd, s_gfxv.r[s_gfxv.last.f].ib.buf, 0, VK_INDEX_TYPE_UINT16);
    pvkCmdDrawIndexed(s_vk.cmd, ni, 1, s_gfxv.last.i0, s_gfxv.last.v0, 0);
    pvkCmdEndRenderPass(s_vk.cmd);
    vk_batch_retire_fb(fb);
    if (s_gfxv.masks++ == 0u) VK_LOG("[guns] own effects are in the temporal upscaler's mask (%ux%u)\n", w, h);
}
static void vk_gfx_shutdown(void)
{
    const VkDevice d = s_vk.device;
    if (d) {
        for (u32 f = 0; f < VK_FIF_MAX; f++) { vk_destroy_buffer(&s_gfxv.r[f].ubo); vk_destroy_buffer(&s_gfxv.r[f].vb); vk_destroy_buffer(&s_gfxv.r[f].ib); }
        if (s_gfxv.pipe) pvkDestroyPipeline(d, s_gfxv.pipe, NULL);
        if (s_gfxv.calm) pvkDestroyPipeline(d, s_gfxv.calm, NULL);
        if (s_gfxv.mpipe) pvkDestroyPipeline(d, s_gfxv.mpipe, NULL);
        if (s_gfxv.mrp) pvkDestroyRenderPass(d, s_gfxv.mrp, NULL);
        if (s_gfxv.vs) pvkDestroyShaderModule(d, s_gfxv.vs, NULL);
        if (s_gfxv.fs) pvkDestroyShaderModule(d, s_gfxv.fs, NULL);
        if (s_gfxv.pool) pvkDestroyDescriptorPool(d, s_gfxv.pool, NULL);
        if (s_gfxv.lay) pvkDestroyPipelineLayout(d, s_gfxv.lay, NULL);
        if (s_gfxv.dsl) pvkDestroyDescriptorSetLayout(d, s_gfxv.dsl, NULL);
        if (s_gfxv.rp) pvkDestroyRenderPass(d, s_gfxv.rp, NULL);
    }
    memset(&s_gfxv, 0, sizeof s_gfxv);
}
