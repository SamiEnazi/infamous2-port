/*
 * ps3recomp - (post) the backend's side of the port's own passes for transparent effects and post processing
 * (rsx_post.inc asks for them, rsx_post_table.h holds the knobs and says why). Included by rsx_vulkan_backend.c
 * after the light and SSAO passes, whose vertex stage, set layout and barriers it uses.
 *
 * vk_eng_post_caps  once, at the engine's start: every pipeline is made then, never in play. 0 = the passes cannot
 *                   run here (no shader compiler, the depth buffer cannot be read in place): the game's own passes.
 * vk_eng_post_run   one pass into the frame's command buffer. It only records, so it goes through the recording
 *                   worker's ring in order with the draws (vk_threaded_be.h), without waiting for it.
 *
 * Each pass takes a uniform block and a descriptor set of its own from a ring per frame in flight; the ring starts
 * over when the batch's other rings do (a new frame, or a flush).
 *
 * [drs] The targets are the engine's own (color_target_create / depth_target_create), so vk_drs.inc makes their
 * images for every resolution step when the target is made. The framebuffers here follow: the first pass into a
 * target makes those of every step, and a step change picks another one.
 */
#include "vulkan/rsx_vk_post_glsl.h"

#define VK_POST_RING 160u
#define VK_POST_UBO  256u       /* io[4], c[12] */
#define VK_POST_FBS  128u       /* targets x steps */
static struct {
    int tried, ok;
    VkRenderPass     rp_c, rp_cl, rp_z;         /* colour: whole picture new / kept; depth */
    VkShaderModule   fs[RSX_BE_POST_COUNT];
    VkPipeline       pipe[RSX_BE_POST_COUNT];
    VkSampler        linear;
    VkDescriptorPool pool;
    struct { VkDescriptorSet set[VK_POST_RING]; vk_buffer ubo; u32 n, gen; u64 fl; } r[VK_FIF_MAX];
    VkDeviceSize     step;
    struct { u32 obj, serial, w, h; VkRenderPass rp; VkFramebuffer fb; } fb[VK_POST_FBS];
    u32 fb_n;
    u64 ran[RSX_BE_POST_COUNT], full;
} s_vp;

static VkRenderPass vk_post_render_pass(int depth, int load)
{
    const int st = depth && (VK_DS_ASPECT & VK_IMAGE_ASPECT_STENCIL_BIT) != 0;
    VkAttachmentDescription att = {
        .format = depth ? s_vk.depth_format : VK_FORMAT_R8G8B8A8_UNORM, .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = load ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = st ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .stencilStoreOp = st ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_GENERAL, .finalLayout = VK_IMAGE_LAYOUT_GENERAL };
    VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_GENERAL };
    VkSubpassDescription sub = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS };
    if (depth) sub.pDepthStencilAttachment = &ref;
    else { sub.colorAttachmentCount = 1; sub.pColorAttachments = &ref; }
    VkRenderPassCreateInfo rci = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
                                   .attachmentCount = 1, .pAttachments = &att, .subpassCount = 1, .pSubpasses = &sub };
    VkRenderPass rp = VK_NULL_HANDLE;
    return pvkCreateRenderPass(s_vk.device, &rci, NULL, &rp) == VK_SUCCESS ? rp : VK_NULL_HANDLE;
}
static int vk_post_pipeline(u32 prog, const char* glsl, const char* what)
{
    const int depth = prog == RSX_BE_POST_ZDOWN, over = prog == RSX_BE_POST_LAYER_UP;
    if (!(s_vp.fs[prog] = vk_pass_module(glsl, RSX_SHADER_STAGE_FRAGMENT, what))) return -1;
    VkPipelineShaderStageCreateInfo st[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = s_lp.vs, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = s_vp.fs[prog], .pName = "main" } };
    VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                  .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkPipelineViewportStateCreateInfo vps = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                              .viewportCount = 1, .scissorCount = 1 };
    VkPipelineRasterizationStateCreateInfo ras = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                   .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE,
                                                   .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1.0f };
    VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
    VkPipelineDepthStencilStateCreateInfo ds = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
                                                 .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_TRUE,
                                                 .depthCompareOp = VK_COMPARE_OP_ALWAYS };
    VkPipelineColorBlendAttachmentState cba = {
        .blendEnable = over, .srcColorBlendFactor = VK_BLEND_FACTOR_ONE,
        .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, .colorBlendOp = VK_BLEND_OP_ADD,
        .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE, .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        .alphaBlendOp = VK_BLEND_OP_ADD, .colorWriteMask = 0xFu };
    VkPipelineColorBlendStateCreateInfo cb = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                               .attachmentCount = depth ? 0u : 1u, .pAttachments = depth ? NULL : &cba };
    VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dy = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                            .dynamicStateCount = 2, .pDynamicStates = dyn };
    VkGraphicsPipelineCreateInfo gci = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = 2, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
        .pViewportState = &vps, .pRasterizationState = &ras, .pMultisampleState = &ms,
        .pDepthStencilState = depth ? &ds : NULL, .pColorBlendState = &cb, .pDynamicState = &dy,
        .layout = s_lp.pipe_layout, .renderPass = depth ? s_vp.rp_z : over ? s_vp.rp_cl : s_vp.rp_c, .subpass = 0 };
    if (vk_sc_create_pipeline(&gci, &s_vp.pipe[prog], 3) != VK_SUCCESS) { s_vp.pipe[prog] = VK_NULL_HANDLE; return -1; }
    return 0;
}
static int vk_post_init(void)
{
    if (s_vp.tried) return s_vp.ok ? 0 : -1;
    s_vp.tried = 1;
    if (!s_ropt.zdirect || s_loop.on || s_loop.ro) {
        VK_LOG("[post] the depth buffer is not read in place here: the game's own passes stay\n");
        return -1;
    }
    if (vk_pass_init()) return -1;
    if (!(s_vp.rp_c = vk_post_render_pass(0, 0)) || !(s_vp.rp_cl = vk_post_render_pass(0, 1)) ||
        !(s_vp.rp_z = vk_post_render_pass(1, 0))) return -1;
    static const struct { const char* glsl; const char* what; } k[RSX_BE_POST_COUNT] = {
        [RSX_BE_POST_ZDOWN]    = { kVkPostZDownFS,   "[post] effects depth, smaller" },
        [RSX_BE_POST_LAYER_UP] = { kVkPostLayerUpFS, "[post] soft layer over the effects" },
        [RSX_BE_POST_BLOOM]    = { kVkPostBloomFS,   "[post] glow source" },
        [RSX_BE_POST_BLUR]     = { kVkPostBlurFS,    "[post] glow blur" },
        [RSX_BE_POST_DOF]      = { kVkPostDofFS,     "[post] depth of field source" },
        [RSX_BE_POST_RUSH]     = { kVkPostRushFS,    "[post] rushing by (first person)" } };
    for (u32 i = 0; i < RSX_BE_POST_COUNT; i++) if (vk_post_pipeline(i, k[i].glsl, k[i].what)) return -1;
    VkSamplerCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                                .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR,
                                .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
                                .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE };
    if (pvkCreateSampler(s_vk.device, &sci, NULL, &s_vp.linear) != VK_SUCCESS) return -1;
    const u32 n = VK_POST_RING * VK_FIF_MAX;
    VkDescriptorPoolSize ps[2] = { { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, n },
                                   { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, n * VK_PASS_TEXTURES } };
    VkDescriptorPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                       .maxSets = n, .poolSizeCount = 2, .pPoolSizes = ps };
    if (pvkCreateDescriptorPool(s_vk.device, &pci, NULL, &s_vp.pool) != VK_SUCCESS) return -1;
    VkPhysicalDeviceProperties pp;
    pvkGetPhysicalDeviceProperties(s_vk.phys, &pp);
    const VkDeviceSize al = pp.limits.minUniformBufferOffsetAlignment ? pp.limits.minUniformBufferOffsetAlignment : 1u;
    s_vp.step = (VK_POST_UBO + al - 1u) / al * al;
    VkDescriptorSetLayout lay[VK_POST_RING];
    for (u32 i = 0; i < VK_POST_RING; i++) lay[i] = s_lp.set_layout;
    for (u32 f = 0; f < VK_FIF_MAX; f++) {
        VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                           .descriptorPool = s_vp.pool, .descriptorSetCount = VK_POST_RING, .pSetLayouts = lay };
        if (pvkAllocateDescriptorSets(s_vk.device, &ai, s_vp.r[f].set) != VK_SUCCESS) return -1;
        if (vk_create_host_buffer(&s_vp.r[f].ubo, s_vp.step * VK_POST_RING, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT) ||
            !s_vp.r[f].ubo.coherent || !s_vp.r[f].ubo.ptr) return -1;
    }
    s_vp.ok = 1;
    return 0;
}
/* rsx_draw_backend.post_caps */
static int vk_eng_post_caps(void* user, rsx_be_post_caps* c)
{
    (void)user;
    VkPhysicalDeviceProperties pp;
    pvkGetPhysicalDeviceProperties(s_vk.phys, &pp);
    c->vram_mb = vk_vram_device_local_mb();
    c->integrated = pp.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    c->scale = &s_res.s; c->scale_x = &s_res.sx;
    const int ok = !vk_post_init();
    VK_LOG("[post] own passes for effects and post processing: %s\n", ok ? "ready" : "not available");
    return ok;
}
/* The framebuffer over a target's picture of w x h; the target's other steps' ([drs]) are made with it. A target's
 * images are named by their serials, so a released one's framebuffer is never found again. */
static VkFramebuffer vk_post_fb(VkRenderPass rp, u32 obj, u32 gw, u32 gh, u32 w, u32 h)
{
    const vk_eng_obj* o = &s_eobj[obj];
    for (u32 i = 0; i < s_vp.fb_n; i++)
        if (s_vp.fb[i].obj == obj && s_vp.fb[i].serial == o->serial && s_vp.fb[i].w == w && s_vp.fb[i].h == h && s_vp.fb[i].rp == rp)
            return s_vp.fb[i].fb;
    if (s_vp.fb_n + VK_DRS_STEPS > VK_POST_FBS) {
        for (u32 i = 0; i < s_vp.fb_n; i++) vk_batch_retire_fb(s_vp.fb[i].fb);
        s_vp.fb_n = 0;
    }
    const vk_drs_bank* b = s_drs.on ? s_dbank[obj] : NULL;
    VkFramebuffer ret = VK_NULL_HANDLE;
    for (int k = 0; k < (b ? s_drs.d.n : 1); k++) {
        u32 wk = w, hk = h, ser = o->serial;
        VkImageView v = o->im.view;
        if (b) {
            v = b->im[k].view; ser = b->serial[k];
            if (k != s_drs.cur) {
                wk = vk_drs_px(gw, (u32)s_drs.d.q[k]); hk = vk_drs_px(gh, (u32)s_drs.d.q[k]);
                if (wk > b->w[k]) wk = b->w[k];
                if (hk > b->h[k]) hk = b->h[k];
            }
        }
        const VkFramebuffer fb = v && wk && hk ? vk_pass_framebuffer(rp, &v, 1, wk, hk) : VK_NULL_HANDLE;
        if (!fb) continue;
        s_vp.fb[s_vp.fb_n].obj = obj; s_vp.fb[s_vp.fb_n].serial = ser;
        s_vp.fb[s_vp.fb_n].w = wk; s_vp.fb[s_vp.fb_n].h = hk; s_vp.fb[s_vp.fb_n].rp = rp;
        s_vp.fb[s_vp.fb_n++].fb = fb;
        if (!b || k == s_drs.cur) ret = fb;
    }
    return ret;
}
/* rsx_draw_backend.post_run */
static void vk_eng_post_run(void* user, const rsx_be_post* p)
{
    (void)user;
    if (!s_vp.ok || p->prog >= RSX_BE_POST_COUNT) return;
    const int depth = p->prog == RSX_BE_POST_ZDOWN;
    vk_eng_obj* o = vk_eng_get(p->out, depth ? VK_ENG_DEPTH : VK_ENG_COLOR);
    if (!o || !o->im.view || (!depth && o->fmt != VK_FORMAT_R8G8B8A8_UNORM)) return;
    u32 w = vk_res_obj_px_x(o, p->out_w), h = vk_res_obj_px(o, p->out_h);
    if (w > o->w) w = o->w;
    if (h > o->h) h = o->h;
    if (!w || !h) return;
    float u[4 + 12][4];
    memset(u, 0, sizeof u);
    u[0][0] = (float)w; u[0][1] = (float)h; u[0][2] = 1.0f / (float)w; u[0][3] = 1.0f / (float)h;
    VkImageView v[VK_PASS_TEXTURES] = { VK_NULL_HANDLE };
    for (u32 i = 0; i < VK_PASS_TEXTURES; i++) {
        if (!p->in[i]) continue;
        const int z = (p->zin >> i) & 1u;
        const vk_eng_obj* s = vk_eng_get(p->in[i], z ? VK_ENG_DEPTH : VK_ENG_COLOR);
        if (!s || !s->w || !s->h || p->in[i] == p->out) return;
        v[i] = z ? s->zv.view : s->im.view;
        if (!v[i]) return;
        u32 iw = vk_res_obj_px_x(s, p->in_w[i]), ih = vk_res_obj_px(s, p->in_h[i]);
        if (iw > s->w) iw = s->w;
        if (ih > s->h) ih = s->h;
        if (!iw || !ih) return;
        u[1 + i][0] = (float)iw; u[1 + i][1] = (float)ih;
        u[1 + i][2] = 1.0f / (float)s->w; u[1 + i][3] = 1.0f / (float)s->h;
    }
    memcpy(u[4], p->c, sizeof p->c);
    VkRect2D sc = { { 0, 0 }, { w, h } };
    if (p->x1 > p->x0 && p->y1 > p->y0) {           /* the part it touches, grown to whole pixels and one more */
        u32 x0 = vk_res_obj_px_x(o, p->x0), y0 = vk_res_obj_px(o, p->y0), x1 = vk_res_obj_px_x(o, p->x1) + 1u, y1 = vk_res_obj_px(o, p->y1) + 1u;
        x0 = x0 ? x0 - 1u : 0u; y0 = y0 ? y0 - 1u : 0u;
        if (x1 > w) x1 = w;
        if (y1 > h) y1 = h;
        if (x0 >= x1 || y0 >= y1) return;
        sc.offset.x = (int32_t)x0; sc.offset.y = (int32_t)y0; sc.extent.width = x1 - x0; sc.extent.height = y1 - y0;
    }
    const VkRenderPass rp = depth ? s_vp.rp_z : p->prog == RSX_BE_POST_LAYER_UP ? s_vp.rp_cl : s_vp.rp_c;
    for (u32 i = 0; i < VK_PASS_TEXTURES; i++) if (p->in[i]) vk_drs_touch(p->in[i], 0);     /* [drs] */
    vk_drs_touch(p->out, p->prog != RSX_BE_POST_LAYER_UP);                                  /* [drs] its picture whole, or over it */
    if (vk_begin()) return;
#define VK_POST_SLOT() do { const u32 f_ = s_fif_cur; \
        if (s_vp.r[f_].gen != s_hz_gen || s_vp.r[f_].fl != (u64)s_batch.flushes || !s_batch.recording) { \
            s_vp.r[f_].gen = s_hz_gen; s_vp.r[f_].fl = (u64)s_batch.flushes; s_vp.r[f_].n = 0; } } while (0)
    VK_POST_SLOT();
    if (s_vp.r[s_fif_cur].n >= VK_POST_RING) {      /* never in a sane frame: wait and start over */
        s_vp.full++;
        vk_batch_flush();
        if (vk_begin()) return;
        s_vp.r[s_fif_cur].n = 0;
        VK_POST_SLOT();
    }
#undef VK_POST_SLOT
    const VkFramebuffer fb = vk_post_fb(rp, p->out, p->out_w, p->out_h, w, h);
    if (!fb) return;
    const u32 f = s_fif_cur, at = s_vp.r[f].n++;
    const VkDescriptorSet set = s_vp.r[f].set[at];
    memcpy((u8*)s_vp.r[f].ubo.ptr + s_vp.step * at, u, sizeof u);
    VkDescriptorBufferInfo bi = { s_vp.r[f].ubo.buf, s_vp.step * at, VK_POST_UBO };
    VkDescriptorImageInfo ii[VK_PASS_TEXTURES];
    VkWriteDescriptorSet wr[1 + VK_PASS_TEXTURES];
    wr[0] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0,
                                    .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &bi };
    for (u32 i = 0; i < VK_PASS_TEXTURES; i++) {
        ii[i] = (VkDescriptorImageInfo){ (p->zin >> i) & 1u ? s_vk.sampler : s_vp.linear, v[i] ? v[i] : s_vk.dummy.view, VK_IMAGE_LAYOUT_GENERAL };
        wr[1 + i] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1 + i,
                                            .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                            .pImageInfo = &ii[i] };
    }
    pvkUpdateDescriptorSets(s_vk.device, 1 + VK_PASS_TEXTURES, wr, 0, NULL);
    if (vk_test_nowait(w, h) != 2) vk_barrier_all();   /* (#194) the test switch */
    VkRenderPassBeginInfo rbi = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = rp, .framebuffer = fb, .renderArea = sc };
    vk_gprof_stamp(GP_BGAP, w, h);
    pvkCmdBeginRenderPass(s_vk.cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    pvkCmdBindPipeline(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_vp.pipe[p->prog]);
    VkViewport vp = { 0.0f, 0.0f, (float)w, (float)h, 0.0f, 1.0f };
    pvkCmdSetViewport(s_vk.cmd, 0, 1, &vp);
    pvkCmdSetScissor(s_vk.cmd, 0, 1, &sc);
    pvkCmdBindDescriptorSets(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_lp.pipe_layout, 0, 1, &set, 0, NULL);
    pvkCmdDraw(s_vk.cmd, 3, 1, 0, 0);
    pvkCmdEndRenderPass(s_vk.cmd);
    vk_gprof_stamp(GP_BPASS, s_gp.on == 2 ? (900u + p->prog) * 4u : w, h);
    s_vp.ran[p->prog]++;
    if (p->prog == RSX_BE_POST_RUSH) vk_barrier_all();           /* what reads it next may be a draw of the game */
    if (o->ms.img) { o->ms_ok = 0; vk_ms_dirty(o, w, h); }       /* [aa] its multisampled twin is copied anew */
    if (!s_batch.recording) vk_submit_and_wait();
}

/* ---- the ambient occlusion at half size (PS3_POST_SSAO_HALF) ----
 * The Lighting page's chain (PS3RECOMP_SSAO=1|2) for one pixel in four and one pass back to full size. Its pictures are
 * made with the first one, for every resolution step ([drs]). */
static struct {
    u32 fw, fh, n; int scaled, dead;
    u32 w[VK_DRS_STEPS], h[VK_DRS_STEPS];
    vk_image im[VK_DRS_STEPS][3];                       /* depth, two of occlusion */
    VkFramebuffer fb[VK_DRS_STEPS][3];
    u64 ran;
} s_vpa;
static void vk_post_ssao_drop(void)
{
    for (u32 k = 0; k < VK_DRS_STEPS; k++) for (u32 j = 0; j < 3; j++) {
        vk_batch_retire_fb(s_vpa.fb[k][j]); s_vpa.fb[k][j] = VK_NULL_HANDLE;
        if (s_vpa.im[k][j].img) vk_destroy_image(&s_vpa.im[k][j]);
    }
    s_vpa.n = 0;
}
/* the pictures for this size; the step in use, or -1 */
static int vk_post_ssao_make(VkRenderPass rp_hd, VkRenderPass rp_ao, u32 fw, u32 fh, u32 ow, u32 oh, int scaled)
{
    const u32 n = s_drs.on && !s_drs.dead && scaled ? (u32)s_drs.d.n : 1u;
    const int cur = n > 1u ? s_drs.cur : 0;
    if (s_vpa.dead || cur < 0 || (u32)cur >= n || n > VK_DRS_STEPS) return -1;
    if (s_vpa.n == n && s_vpa.fw == fw && s_vpa.fh == fh && s_vpa.scaled == scaled &&
        s_vpa.w[cur] == (ow + 1u) / 2u && s_vpa.h[cur] == (oh + 1u) / 2u) return cur;
    vk_post_ssao_drop();
    for (u32 k = 0; k < n; k++) {
        const u32 w = ((int)k == cur ? ow : vk_drs_px(fw, (u32)s_drs.d.q[k])), h = ((int)k == cur ? oh : vk_drs_px(fh, (u32)s_drs.d.q[k]));
        s_vpa.w[k] = (w + 1u) / 2u; s_vpa.h[k] = (h + 1u) / 2u;
        for (u32 j = 0; j < 3; j++) {
            if (vk_pass_image(&s_vpa.im[k][j], j ? VK_FORMAT_R8_UNORM : VK_FORMAT_R32_SFLOAT, s_vpa.w[k], s_vpa.h[k]) ||
                !(s_vpa.fb[k][j] = vk_pass_framebuffer(j ? rp_ao : rp_hd, &s_vpa.im[k][j].view, 1, s_vpa.w[k], s_vpa.h[k]))) {
                vk_post_ssao_drop(); s_vpa.dead = 1;
                VK_LOG("[post] no room for the half-size occlusion: full size\n");
                return -1;
            }
        }
    }
    s_vpa.n = n; s_vpa.fw = fw; s_vpa.fh = fh; s_vpa.scaled = scaled;
    VK_LOG("[post] ambient occlusion at %ux%u for %ux%u (%u size%s)\n", s_vpa.w[cur], s_vpa.h[cur], ow, oh, n, n == 1u ? "" : "s");
    return cur;
}
/* vk_eng_ssao_pass, once its block is written: 1 = recorded, 0 = the full-size chain does it */
static int vk_post_ssao(int q, const vk_buffer* ubo, VkDescriptorSet* sset, u32 fw, u32 fh, u32 ow, u32 oh, int scaled,
                        VkImageView zv, VkImageView nv, VkRenderPass rp_hd, VkRenderPass rp_ao, VkRenderPass rp_out,
                        VkPipeline p_hd, u32 hw, u32 hh)
{
    const VkPipeline a_hd = vk_pass_pipeline(VK_PASS_POST_AO_HD, kVkPostAoHdFS, "[post] SSAO half: depth", rp_hd, 1);
    const VkPipeline a_ao = q >= 2 ? vk_pass_pipeline(VK_PASS_POST_AO2, kVkPostAo2FS, "[post] SSAO half (24)", rp_ao, 1)
                                   : vk_pass_pipeline(VK_PASS_POST_AO1, kVkPostAo1FS, "[post] SSAO half (12)", rp_ao, 1);
    const VkPipeline a_bh = vk_pass_pipeline(VK_PASS_POST_AO_BH, kVkPostAoBlurHFS, "[post] SSAO half: blur h", rp_ao, 1);
    const VkPipeline a_bv = vk_pass_pipeline(VK_PASS_POST_AO_BV, kVkPostAoBlurVFS, "[post] SSAO half: blur v", rp_ao, 1);
    const VkPipeline a_up = vk_pass_pipeline(VK_PASS_POST_AO_UP, kVkPostAoUpFS, "[post] SSAO half: to full size", rp_out, 1);
    if (!a_hd || !a_ao || !a_bh || !a_bv || !a_up) return 0;
    const int k = vk_post_ssao_make(rp_hd, rp_ao, fw, fh, ow, oh, scaled);
    if (k < 0) return 0;
    const u32 w = s_vpa.w[k], h = s_vpa.h[k];
    const VkImageView d = s_vpa.im[k][0].view, a = s_vpa.im[k][1].view, b = s_vpa.im[k][2].view;
    const struct { u32 set; VkPipeline pipe; VkRenderPass rp; VkFramebuffer fb; u32 w, h; VkImageView t0, t1, t2; } st[5] = {
        { VK_PASS_SSAO_HD,     a_hd, rp_hd,  s_vpa.fb[k][0],  w,  h,  zv, VK_NULL_HANDLE, VK_NULL_HANDLE },
        { VK_PASS_SSAO_AO,     a_ao, rp_ao,  s_vpa.fb[k][1],  w,  h,  d,  nv, VK_NULL_HANDLE },
        { VK_PASS_SSAO_BLUR_H, a_bh, rp_ao,  s_vpa.fb[k][2],  w,  h,  a,  d,  VK_NULL_HANDLE },
        { VK_PASS_SSAO_BLUR_V, a_bv, rp_ao,  s_vpa.fb[k][1],  w,  h,  b,  d,  VK_NULL_HANDLE },
        { VK_PASS_SSAO_UP,     a_up, rp_out, s_lp.ssao_fb[3], ow, oh, a,  d,  zv } };
    for (u32 i = 0; i < 5; i++) vk_pass_write_set(sset[st[i].set], ubo, st[i].t0, st[i].t1, st[i].t2);
    if (vk_begin()) return 0;
    if (s_lp.ssao_hd_want) vk_pass_record(rp_hd, s_lp.ssao_fb[0], p_hd, sset[VK_PASS_SSAO_HD], hw, hh);     /* (ripples) the game's own half depth */
    for (u32 i = 0; i < 5; i++) vk_pass_record(st[i].rp, st[i].fb, st[i].pipe, sset[st[i].set], st[i].w, st[i].h);
    s_vpa.ran++;
    return 1;
}
static void vk_post_shutdown(void)      /* before the light passes' shared objects go */
{
    if (s_vk.device) {
        const VkDevice d = s_vk.device;
        vk_post_ssao_drop();
        for (u32 i = 0; i < RSX_BE_POST_COUNT; i++) {
            if (s_vp.pipe[i]) pvkDestroyPipeline(d, s_vp.pipe[i], NULL);
            if (s_vp.fs[i]) pvkDestroyShaderModule(d, s_vp.fs[i], NULL);
        }
        for (u32 i = 0; i < s_vp.fb_n; i++) pvkDestroyFramebuffer(d, s_vp.fb[i].fb, NULL);
        if (s_vp.rp_c) pvkDestroyRenderPass(d, s_vp.rp_c, NULL);
        if (s_vp.rp_cl) pvkDestroyRenderPass(d, s_vp.rp_cl, NULL);
        if (s_vp.rp_z) pvkDestroyRenderPass(d, s_vp.rp_z, NULL);
        if (s_vp.linear) pvkDestroySampler(d, s_vp.linear, NULL);
        if (s_vp.pool) pvkDestroyDescriptorPool(d, s_vp.pool, NULL);
        for (u32 f = 0; f < VK_FIF_MAX; f++) vk_destroy_buffer(&s_vp.r[f].ubo);
        if (s_vp.ran[0] | s_vp.ran[1] | s_vp.ran[2] | s_vp.ran[3] | s_vp.ran[4])
            VK_LOG("[post] passes run: depth %llu, layer %llu, glow source %llu, blur %llu, depth of field %llu; ring full %llu\n",
                   (unsigned long long)s_vp.ran[RSX_BE_POST_ZDOWN], (unsigned long long)s_vp.ran[RSX_BE_POST_LAYER_UP],
                   (unsigned long long)s_vp.ran[RSX_BE_POST_BLOOM], (unsigned long long)s_vp.ran[RSX_BE_POST_BLUR],
                   (unsigned long long)s_vp.ran[RSX_BE_POST_DOF], (unsigned long long)s_vp.full);
    }
    memset(&s_vp, 0, sizeof s_vp);
    memset(&s_vpa, 0, sizeof s_vpa);
}
