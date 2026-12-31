/* vk_pc_fx.inc -- the particle emitters' compute pass and its draws (pc/fx, track E1a; pc_fx.h).
 *
 * One packet = one record: copy the parameters to GPU memory, one dispatch (a workgroup an emitter), barriers. The state
 * of the particles stays in one device buffer; the vertices, the scratch records and the indirect draws are written new
 * in every packet. The results (box, count, distances) are read when the frame slot comes round again: nothing waits.
 *
 * Included by rsx_vulkan_backend.c, and by tests/test_vk_pc_fx.c (VK_PC_FX_TEST) with its own small device. */
#include "pc_fx.h"
#include "../game/pc_hits.h"

#define VK_FX_RING 4u
#define VK_FX_EM_BYTES ((VkDeviceSize)PC_FX_SLOTS * sizeof(fxg_em))
#define VK_FX_G_BYTES 2048u                       /* fxg_globals, on a multiple of every device's offset step */
_Static_assert(sizeof(fxg_globals) <= VK_FX_G_BYTES, "the globals' place");

static PFN_vkCreateComputePipelines   s_fx_ccp;
static PFN_vkCmdDispatch              s_fx_dispatch;
static PFN_vkCmdDrawIndexedIndirect   s_fx_drawind;
static PFN_vkCmdCopyBuffer            s_fx_copy;

typedef struct { vk_buffer in, dev, rb; VkDescriptorSet set; u32 n_rb; } vk_fx_slot;
static struct {
    int                   tried, ok;
    VkDescriptorSetLayout dsl;
    VkPipelineLayout      lay;
    VkDescriptorPool      pool;
    VkPipeline            pipe, air;
    vk_buffer             state, vtx, cmd, quads, fluid;
    struct { int on, org[3], was[3]; int32_t at, smoke; float h; } fl;    /* the air (pc_fx_fluid.h): its box now and a step before, its last step, when smoke was last there */
    vk_fx_slot            slot[VK_FIF_MAX][VK_FX_RING];
    u32                   used[VK_FIF_MAX];
    u32                   serial;                 /* the packet whose vertices are in vtx */
    u16                   where[PC_FX_SLOTS];     /* its emitters */
    u64                   runs, emitters, draws, lost;
} s_fx;
/* the draw being recorded takes its count from the GPU (vk_eng_draw_ex_body): the first command and how many */
#ifdef VK_PC_FX_TEST
static struct vk_fx_ind { VkBuffer buf; VkDeviceSize off; u32 n; } s_fxd;
#endif

typedef struct { VkCommandBuffer cb; VkPipeline pipe; VkPipelineLayout lay; VkDescriptorSet set; VkBuffer in, dev; VkDeviceSize bytes; u32 n; int z; VkPipeline air; } vk_fx_args;
static void vk_fx_run(const u8* p)
{
    vk_fx_args a;
    memcpy(&a, p, sizeof a);
    const VkPipelineStageFlags use = VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                           .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT };
    if (a.z) {                                    /* the scene's depth so far is read */
        const VkMemoryBarrier zb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, .dstAccessMask = VK_ACCESS_SHADER_READ_BIT };
        (pvkCmdPipelineBarrier)(a.cb, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &zb, 0, NULL, 0, NULL);
    }
    /* behind the last packet: its moves are read, its vertices, draws and parameters are written over */
    (pvkCmdPipelineBarrier)(a.cb, use, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    const VkBufferCopy c = { VK_FX_G_BYTES, 0, a.bytes };
    s_fx_copy(a.cb, a.in, a.dev, 1, &c);
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    (pvkCmdPipelineBarrier)(a.cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    (pvkCmdBindDescriptorSets)(a.cb, VK_PIPELINE_BIND_POINT_COMPUTE, a.lay, 0, 1, &a.set, 0, NULL);
    if (a.air) {                                  /* the air's step, from what the last packet's particles left in it */
        mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT; mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        (pvkCmdBindPipeline)(a.cb, VK_PIPELINE_BIND_POINT_COMPUTE, a.air);
        for (u32 k = 0; k < 5u + 2u * FXL_ROUNDS; k++) {
            const u32 pc[2] = { k < 4u ? k : k < 4u + 2u * FXL_ROUNDS ? 4u : 5u, k & 1u };
            (pvkCmdPushConstants)(a.cb, a.lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
            s_fx_dispatch(a.cb, pc[0] == 4u ? FXL_X / 8 : FXL_X / 4, FXL_Y / 4, FXL_Z / 4);
            (pvkCmdPipelineBarrier)(a.cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        }
    }
    (pvkCmdBindPipeline)(a.cb, VK_PIPELINE_BIND_POINT_COMPUTE, a.pipe);
    s_fx_dispatch(a.cb, a.n, 1, 1);
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_HOST_READ_BIT;
    (pvkCmdPipelineBarrier)(a.cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, use | VK_PIPELINE_STAGE_HOST_BIT | (a.z ? VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT : 0), 0, 1, &mb, 0, NULL, 0, NULL);
}
typedef struct { VkCommandBuffer cb; VkBuffer buf; VkDeviceSize off; u32 n; } vk_fx_dargs;
static void vk_fx_draw_run(const u8* p)
{
    vk_fx_dargs a;
    memcpy(&a, p, sizeof a);
    for (u32 k = 0; k < a.n; k++) s_fx_drawind(a.cb, a.buf, a.off + 20u * k, 1, 20);   /* (one a call: no device feature needed) */
}

static int vk_fx_init(void)
{
    if (s_fx.tried) return s_fx.ok ? 0 : -1;
    s_fx.tried = 1;
    s_fx_ccp = (PFN_vkCreateComputePipelines)vk_made_fn(s_vk.device, "vkCreateComputePipelines");
    s_fx_dispatch = (PFN_vkCmdDispatch)pvkGetDeviceProcAddr(s_vk.device, "vkCmdDispatch");
    s_fx_drawind = (PFN_vkCmdDrawIndexedIndirect)pvkGetDeviceProcAddr(s_vk.device, "vkCmdDrawIndexedIndirect");
    s_fx_copy = (PFN_vkCmdCopyBuffer)pvkGetDeviceProcAddr(s_vk.device, "vkCmdCopyBuffer");
    if (!s_fx_ccp || !s_fx_dispatch || !s_fx_drawind || !s_fx_copy) return -1;
    const VkDescriptorType ub = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, sb = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    VkDescriptorSetLayoutBinding b[9];
    for (u32 k = 0; k < 9u; k++) b[k] = (VkDescriptorSetLayoutBinding){ k, k == 7u ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : k ? sb : ub, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL };   /* 7: the depth, 8: the air */
    VkDescriptorSetLayoutCreateInfo lci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 9, .pBindings = b };
    if (pvkCreateDescriptorSetLayout(s_vk.device, &lci, NULL, &s_fx.dsl) != VK_SUCCESS) return -1;
    const VkPushConstantRange pcr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 8 };
    VkPipelineLayoutCreateInfo pl = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &s_fx.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pcr };
    if (pvkCreatePipelineLayout(s_vk.device, &pl, NULL, &s_fx.lay) != VK_SUCCESS) return -1;
    const u32 nset = VK_FIF_MAX * VK_FX_RING;
    const VkDescriptorPoolSize ps[3] = { { ub, nset }, { sb, nset * 7u }, { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, nset } };
    VkDescriptorPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = nset, .poolSizeCount = 3, .pPoolSizes = ps };
    if (pvkCreateDescriptorPool(s_vk.device, &pci, NULL, &s_fx.pool) != VK_SUCCESS) return -1;
    const VkBufferUsageFlags su = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    if (vk_create_device_buffer(&s_fx.fluid, FXL_BYTES, su) || vk_create_device_buffer(&s_fx.state, (VkDeviceSize)PC_FX_SLOTS * FXG_SLOT * FXG_STATE_WORDS * 4u, su) ||
        vk_create_device_buffer(&s_fx.vtx, (VkDeviceSize)PC_FX_ROWS * 16u, su | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT) ||
        vk_create_device_buffer(&s_fx.cmd, (VkDeviceSize)PC_FX_SLOTS * FXG_CMDS * 20u, su | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT)) return -1;
    /* 0 1 2, 0 2 3 for every quad an emitter can have */
    const u32 nq = FXG_SLOT * (FXG_MAX_PER / 4u);
    if (vk_create_host_buffer(&s_fx.quads, (VkDeviceSize)nq * 24u, VK_BUFFER_USAGE_INDEX_BUFFER_BIT) || !s_fx.quads.coherent) return -1;
    for (u32 q = 0; q < nq; q++) {
        const u32 v[6] = { 4u * q, 4u * q + 1u, 4u * q + 2u, 4u * q, 4u * q + 2u, 4u * q + 3u };
        memcpy((u8*)s_fx.quads.ptr + 24u * q, v, 24);
    }
    for (u32 f = 0; f < VK_FIF_MAX; f++)
        for (u32 r = 0; r < VK_FX_RING; r++) {
            VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = s_fx.pool, .descriptorSetCount = 1, .pSetLayouts = &s_fx.dsl };
            if (pvkAllocateDescriptorSets(s_vk.device, &ai, &s_fx.slot[f][r].set) != VK_SUCCESS) return -1;
        }
    for (u32 k = 0; k < 2u; k++) {
    const VkShaderModule m = vk_pass_module(k ? kPcFluidCS : kPcFxCS, RSX_SHADER_STAGE_COMPUTE, k ? "particles' air" : "particle emitters");
    if (!m) return -1;
    VkComputePipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main" },
        .layout = s_fx.lay };
    const VkResult r = s_fx_ccp(s_vk.device, VK_FX_PCACHE, 1, &ci, NULL, k ? &s_fx.air : &s_fx.pipe);
    pvkDestroyShaderModule(s_vk.device, m, NULL);
    if (r != VK_SUCCESS) { VK_LOG("particles: the compute pipeline failed (%d)\n", (int)r); return -1; }
    }
#ifndef VK_PC_FX_TEST
    vk_ci_name((u64)s_fx.pipe, "particles"); vk_ci_name((u64)s_fx.air, "particles' air");
#endif
    s_fx.ok = 1;
    return 0;
}

/* The results' memory: the CPU reads it, so cached if there is such a type. */
static int vk_fx_result_buffer(vk_buffer* b, VkDeviceSize size)
{
#ifndef VK_PC_FX_TEST
    const VkMemoryPropertyFlags f = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                               .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VkMemoryRequirements req;
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    if (pvkCreateBuffer(s_vk.device, &bci, NULL, &b->buf) == VK_SUCCESS) {
        pvkGetBufferMemoryRequirements(s_vk.device, b->buf, &req);
        mai.allocationSize = req.size;
        if (vk_find_memory_type(req.memoryTypeBits, f, &mai.memoryTypeIndex) == 0 && pvkAllocateMemory(s_vk.device, &mai, NULL, &b->mem) == VK_SUCCESS) {
            if (pvkBindBufferMemory(s_vk.device, b->buf, b->mem, 0) == VK_SUCCESS &&
                pvkMapMemory(s_vk.device, b->mem, 0, VK_WHOLE_SIZE, 0, &b->ptr) == VK_SUCCESS) { b->size = size; b->coherent = 1; return 0; }
            pvkFreeMemory(s_vk.device, b->mem, NULL);
        }
        pvkDestroyBuffer(s_vk.device, b->buf, NULL);
    }
    memset(b, 0, sizeof *b);
#endif
    return vk_create_host_buffer(b, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
}
/* A slot's buffers, with room for `bytes` behind the globals. Its last use is complete (the slot's fence was waited for).
 * The engine asks for a full packet's size at the start (vk_fx_start), so in play this only looks. */
#define VK_FX_ALL ((((VkDeviceSize)PC_FX_SLOTS * sizeof(fxg_em) + 255u) & ~(VkDeviceSize)255u) + (VkDeviceSize)PC_FX_WORDS * 4u)
static int vk_fx_room(vk_fx_slot* s, VkDeviceSize bytes)
{
    if (!s->rb.buf) {
        if (vk_fx_result_buffer(&s->rb, (VkDeviceSize)PC_FX_SLOTS * FXG_RB_WORDS * 4u)) return -1;
        if (!s->rb.coherent) return -1;
    }
    if (s->in.buf && s->in.size >= VK_FX_G_BYTES + bytes) return 0;
    const VkDeviceSize n = bytes > VK_FX_ALL ? bytes : VK_FX_ALL;
    vk_destroy_buffer(&s->in); vk_destroy_buffer(&s->dev);
    if (vk_create_host_buffer(&s->in, VK_FX_G_BYTES + n, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT) || !s->in.coherent ||
        vk_create_device_buffer(&s->dev, n, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT)) {
        vk_destroy_buffer(&s->in); vk_destroy_buffer(&s->dev);
        return -1;
    }
    return 0;
}
/* what the slot's packets measured, once their frame is complete */
static void vk_fx_harvest(u32 fif)
{
    for (u32 k = 0; k < s_fx.used[fif]; k++) {
        vk_fx_slot* const s = &s_fx.slot[fif][k];
        if (s->n_rb) pc_fx_results((const uint32_t*)s->rb.ptr, s->n_rb);
        s->n_rb = 0;
    }
    s_fx.used[fif] = 0;
}
/* The air (PS3_PC_FX_FLUID) for a packet drawn from `eye` towards `ahead`: where its box is and how long this step takes, into the slot's globals.
 * -> its pipeline, or none: the packet is of the same moment as the last, or there has been no smoke for 8 s (then the air rests and costs nothing). */
static VkPipeline vk_fx_air(u8* d, const pc_fx_packet* p, const float eye[3], const float ahead[3], int walls)
{
    const int32_t now = p->g.misc[0], dt = (int32_t)((u32)now - (u32)s_fx.fl.at);
    int smoke = 0;
    for (u32 k = 0; k < p->n_em && !smoke; k++) smoke = (p->em[k].a[2] >> 8 & FXG_SMOKE) != 0;
    if (smoke) s_fx.fl.smoke = now;
    const int32_t idle = (int32_t)((u32)now - (u32)s_fx.fl.smoke);
    if (!smoke && (!s_fx.fl.on || idle < 0 || idle > 8 * 1440)) { s_fx.fl.on = 0; return VK_NULL_HANDLE; }
    const int fresh = !s_fx.fl.on || dt < 0 || dt > 1440;
    VkPipeline run = VK_NULL_HANDLE;
    if (fresh || dt > 0) {
        const float l = sqrtf(ahead[0] * ahead[0] + ahead[1] * ahead[1]), f = l > 0.01f ? 800.0f / l : 0.0f;    /* 8 m before the eye, more above it than below */
        const float mid[3] = { eye[0] + ahead[0] * f, eye[1] + ahead[1] * f, eye[2] + 300.0f };
        const int half[3] = { FXL_X / 2, FXL_Y / 2, FXL_Z / 2 };
        for (int k = 0; k < 3; k++) if (!(fabsf(mid[k]) < 1.0e7f)) { s_fx.fl.on = 0; return VK_NULL_HANDLE; }
        for (int k = 0; k < 3; k++) {
            const int o = (int)floorf(mid[k] / FXL_CELL) - half[k];
            s_fx.fl.was[k] = fresh ? o + 4096 : s_fx.fl.org[k];              /* (all cells are new: whatever is in the buffer is not read) */
            s_fx.fl.org[k] = o;
        }
        s_fx.fl.h = fresh ? 1.0f / 60.0f : dt > 72 ? 0.05f : (float)dt / 1440.0f;
        s_fx.fl.at = now; s_fx.fl.on = 1;
        run = s_fx.air;
    }
    const float r[2][4] = { { (float)s_fx.fl.org[0], (float)s_fx.fl.org[1], (float)s_fx.fl.org[2], FXL_CELL }, { (float)s_fx.fl.was[0], (float)s_fx.fl.was[1], (float)s_fx.fl.was[2], s_fx.fl.h } };
    int32_t fl;
    memcpy(d + offsetof(fxg_globals, fluid), r, sizeof r);
    memcpy(&fl, d + offsetof(fxg_globals, misc) + 8u, 4);
    fl |= (int32_t)(FXG_FLUID | (walls ? FXL_WALLS : 0u));
    memcpy(d + offsetof(fxg_globals, misc) + 8u, &fl, 4);
    return run;
}
/* a packet into the slot's buffers and its descriptor set: the arguments of the record */
static int vk_fx_fill(vk_fx_slot* s, const pc_fx_packet* p, vk_fx_args* a)
{
    const VkDeviceSize eb = ((VkDeviceSize)p->n_em * sizeof(fxg_em) + 255u) & ~(VkDeviceSize)255u, db = (VkDeviceSize)(p->n_words ? p->n_words : 1u) * 4u;
    if (vk_fx_room(s, eb + db)) return -1;
    u8* const d = (u8*)s->in.ptr;
    memcpy(d, &p->g, sizeof p->g);
    memcpy(d + VK_FX_G_BYTES, p->em, p->n_em * sizeof(fxg_em));
    memcpy(d + VK_FX_G_BYTES + eb, p->data, (size_t)p->n_words * 4u);
    const VkDescriptorBufferInfo bi[8] = { { s->in.buf, 0, sizeof(fxg_globals) }, { s->dev.buf, 0, eb }, { s->dev.buf, eb, db }, { s_fx.state.buf, 0, VK_WHOLE_SIZE },
                                           { s_fx.vtx.buf, 0, VK_WHOLE_SIZE }, { s_fx.cmd.buf, 0, VK_WHOLE_SIZE }, { s->rb.buf, 0, VK_WHOLE_SIZE }, { s_fx.fluid.buf, 0, VK_WHOLE_SIZE } };
    VkWriteDescriptorSet w[8];
    for (u32 k = 0; k < 8u; k++)
        w[k] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s->set, .dstBinding = k < 7u ? k : 8u, .descriptorCount = 1,
            .descriptorType = k ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &bi[k] };
    pvkUpdateDescriptorSets(s_vk.device, 8, w, 0, NULL);
    *a = (vk_fx_args){ .cb = s_vk.cmd, .pipe = s_fx.pipe, .lay = s_fx.lay, .set = s->set, .in = s->in.buf, .dev = s->dev.buf, .bytes = eb + db, .n = p->n_em };
#ifndef VK_PC_FX_TEST
    {   /* (PS3_PC_FX_HIT, _FLUID) the depth of the picture this packet is drawn into, and its camera */
        const pc_fx_scene* c = &g_pc_fx_scene;
        const vk_eng_obj* z = c->ok && s_ropt.zdirect ? vk_eng_get(c->depth, VK_ENG_DEPTH) : NULL;
        const int on = z && z->zv.view;
        if (on) {
            u32 zw = vk_res_obj_px_x(z, c->w), zh = vk_res_obj_px(z, c->h);
            if (zw > z->w) zw = z->w;
            if (zh > z->h) zh = z->h;
            float hit[5][4] = { { c->eye[0], c->eye[1], c->eye[2], c->near_ }, { c->right[0], c->right[1], c->right[2], c->tan[0] }, { c->up[0], c->up[1], c->up[2], c->tan[1] },
                                      { c->ahead[0], c->ahead[1], c->ahead[2], 0.0f }, { (float)zw, (float)zh, 0.0f, 0.0f } };
            const int32_t fl = p->g.misc[2] | (pc_fx_hit_on() ? (int32_t)FXG_HIT : 0);
            memcpy(d + offsetof(fxg_globals, hit), hit, sizeof hit);
            memcpy(d + offsetof(fxg_globals, misc) + 8u, &fl, 4);
            vk_drs_touch(c->depth, 0);            /* [drs] */
        }
        if (on && pc_fx_fluid_on()) a->air = vk_fx_air(d, p, c->eye, c->ahead, 1);
        else s_fx.fl.on = 0;
        if (pc_fx_wake_on() || s_fx.fl.on) {                    /* (PS3_PC_FX_WAKE) who moves near the smoke */
            pc_mover m[PC_MOVERS]; const int n = pc_movers_get(m); float row[2 * PC_MOVERS][4]; const float many = (float)n;
            for (int k = 0; k < n; k++) for (int q = 0; q < 3; q++) { row[2 * k][q] = m[k].at[q]; row[2 * k][3] = m[k].r; row[2 * k + 1][q] = m[k].v[q]; row[2 * k + 1][3] = m[k].half; }
            memcpy(d + offsetof(fxg_globals, mover), row, (size_t)n * 32u);
            memcpy(d + offsetof(fxg_globals, hit) + 4u * 16u + 8u, &many, 4);
        }
        const VkDescriptorImageInfo ii = { s_vk.sampler, on ? z->zv.view : s_vk.dummy.view, VK_IMAGE_LAYOUT_GENERAL };
        const VkWriteDescriptorSet wz = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s->set, .dstBinding = 7, .descriptorCount = 1,
                                          .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii };
        pvkUpdateDescriptorSets(s_vk.device, 1, &wz, 0, NULL);
        a->z = on;
    }
#else
    if (s_test_air) { static const float eye[3], ahead[3] = { 1, 0, 0 }; a->air = vk_fx_air(d, p, eye, ahead, 0); }
#endif
    s->n_rb = p->n_em;
    memcpy(s_fx.where, p->where, sizeof s_fx.where);
    s_fx.serial = p->serial; s_fx.runs++; s_fx.emitters += p->n_em;
    return 0;
}

#ifndef VK_PC_FX_TEST
/* ---- the engine's side (rsx_vulkan_backend.c) -------------------------------------------------------------------------------
 * Everything is made here, at the backend's start: 63 MB for the particles and their vertices, 21 MB for the packets, the
 * pipeline. Any of it missing: pc_fx_gpu_ready stays 0 and the emitters stay on the CPU. */
static void vk_fx_shutdown(void)
{
    pc_fx_gpu_set(0);
    const VkDevice d = s_vk.device;
    if (d) {
        vk_destroy_buffer(&s_fx.state); vk_destroy_buffer(&s_fx.vtx); vk_destroy_buffer(&s_fx.cmd); vk_destroy_buffer(&s_fx.quads); vk_destroy_buffer(&s_fx.fluid);
        for (u32 f = 0; f < VK_FIF_MAX; f++) for (u32 r = 0; r < VK_FX_RING; r++) {
            vk_destroy_buffer(&s_fx.slot[f][r].in); vk_destroy_buffer(&s_fx.slot[f][r].dev); vk_destroy_buffer(&s_fx.slot[f][r].rb);
        }
        if (s_fx.pipe) pvkDestroyPipeline(d, s_fx.pipe, NULL);
        if (s_fx.air)  pvkDestroyPipeline(d, s_fx.air, NULL);
        if (s_fx.pool) pvkDestroyDescriptorPool(d, s_fx.pool, NULL);
        if (s_fx.lay)  pvkDestroyPipelineLayout(d, s_fx.lay, NULL);
        if (s_fx.dsl)  pvkDestroyDescriptorSetLayout(d, s_fx.dsl, NULL);
    }
    memset(&s_fx, 0, sizeof s_fx);
}
static void vk_fx_start(void)
{
    const char* e = getenv("PS3_PC_FXGPU");
    if (e && *e == '0') { VK_LOG("particles: on the CPU (PS3_PC_FXGPU=0)\n"); return; }
    if (s_fx.tried) return;
    const char* why = NULL;
    VkPhysicalDeviceProperties p;
    memset(&p, 0, sizeof p);
    pvkGetPhysicalDeviceProperties(s_vk.phys, &p);
    u32 nq = 0;
    VkQueueFamilyProperties qf[16];
    pvkGetPhysicalDeviceQueueFamilyProperties(s_vk.phys, &nq, NULL);
    if (nq > 16u) nq = 16u;
    pvkGetPhysicalDeviceQueueFamilyProperties(s_vk.phys, &nq, qf);
    const uint64_t t0 = ps3_ft_now();
    if (!rsx_hlsl_to_spirv_available()) why = "built without glslang";
    else if (s_vk.queue_family >= nq || !(qf[s_vk.queue_family].queueFlags & VK_QUEUE_COMPUTE_BIT)) why = "the drawing queue does no compute";
    else if (p.limits.maxPerStageDescriptorStorageBuffers < 7u || p.limits.maxDescriptorSetStorageBuffers < 7u) why = "too few storage buffers a shader";
    else if (p.limits.maxComputeSharedMemorySize < 16384u || p.limits.maxComputeWorkGroupInvocations < 64u || p.limits.maxComputeWorkGroupSize[0] < 64u ||
             p.limits.maxComputeWorkGroupCount[0] < PC_FX_SLOTS) why = "the compute limits";
    else if (p.limits.minStorageBufferOffsetAlignment > 256u) why = "the storage buffers' alignment";
    else if (vk_fx_init()) why = "its objects could not be made";
    for (u32 f = 0; f < VK_FIF_MAX && !why; f++) for (u32 r = 0; r < VK_FX_RING && !why; r++) if (vk_fx_room(&s_fx.slot[f][r], VK_FX_ALL)) why = "no memory for the packets";
    if (why) { VK_LOG("particles: on the CPU: %s\n", why); vk_fx_shutdown(); s_fx.tried = 1; return; }
    pc_fx_gpu_set(1);
    VK_LOG("particles: moved, ordered and drawn by the GPU (PS3_PC_FXGPU), ready in %.0f ms\n", (double)(ps3_ft_now() - t0) * 1e-6);
}

static int vk_fx_packet(const pc_fx_packet* p)
{
    const u32 f = s_fif_cur;
    if (!s_fx.ok || !p->n_em) return -1;
    if (s_fx.used[f] >= VK_FX_RING) { s_fx.lost++; return -1; }      /* (a frame with more than four packets: main ran ahead) */
    if (vk_begin()) return -1;
    vk_fx_args a;
    vk_fx_slot* const s = &s_fx.slot[f][s_fx.used[f]];
    if (vk_fx_fill(s, p, &a)) { s_fx.lost++; return -1; }
    s_fx.used[f]++;
    tq_bcall* r = (tq_bcall*)(void*)tq_alloc(TQ_BCALL, (u32)(sizeof(tq_bcall) + sizeof a), s_vk.cmd);
    if (r) { r->run = vk_fx_run; memcpy(r + 1, &a, sizeof a); tq_commit((const u8*)r); }
    else vk_fx_run((const u8*)&a);
    t_vk_cmd_seq++; t_vk_other++; t_vk_other_line = __LINE__;
    if (!s_batch.recording) vk_submit_and_wait();                    /* (batching off: every operation on its own) */
    return 0;
}
/* rsx_draw_backend.fx_run: a packet, before the first draw that needs it. Outside any render pass. 0 = recorded */
static int vk_eng_fx_run(void* user, const void* packet)
{
    (void)user;
    const int r = vk_fx_packet((const pc_fx_packet*)packet);
    pc_fx_note(r ? PC_FX_LOST : PC_FX_RAN);
    return r;
}
/* the draw's own commands, in place of its vkCmdDrawIndexed (vk_eng_draw_ex_body) */
static void vk_fx_draw_record(void)
{
    vk_fx_dargs a = { .cb = s_vk.cmd, .buf = s_fxd.buf, .off = s_fxd.off, .n = s_fxd.n };
    tq_bcall* r = (tq_bcall*)(void*)tq_alloc(TQ_BCALL, (u32)(sizeof(tq_bcall) + sizeof a), s_vk.cmd);
    if (r) { r->run = vk_fx_draw_run; memcpy(r + 1, &a, sizeof a); tq_commit((const u8*)r); }
    else vk_fx_draw_run((const u8*)&a);
    t_vk_cmd_seq++;
    s_fx.draws += a.n;
}
/* rsx_draw_backend.fx_draw: the parts start .. end of the emitter with this handle, with the state bound now */
static void vk_eng_fx_draw(void* user, u32 handle, u32 start, u32 end, u32 stride)
{
    (void)user;
    const u32 at = s_fx.where[handle & (PC_FX_SLOTS - 1u)];
    if (!s_fx.ok || at >= PC_FX_SLOTS || (s_fx.serial & 0xFFFFu) != (handle >> 10 & 0xFFFFu) || start >= end || end > PC_FX_WHOLE || stride != FXG_VTX_ROWS * 16u) { pc_fx_note(PC_FX_MISSED); return; }
    pc_fx_note(PC_FX_DREW);
    const int whole = !start && end == PC_FX_WHOLE;                  /* one command holds all of it */
    s_fxd.buf = s_fx.cmd.buf;
    s_fxd.off = (VkDeviceSize)(at * FXG_CMDS + (whole ? PC_FX_WHOLE : start)) * 20u;
    s_fxd.n = whole ? 1u : end - start;
    vk_eng_draw_ex(RSX_TOPOLOGY_TRIANGLES, NULL, s_fx.vtx.buf, 0, FXG_SLOT * FXG_MAX_PER, stride, NULL, s_fx.quads.buf, 0, 6u);
    s_fxd.n = 0;
    s_fdt.valid = 0;                                                 /* (fastdraw) no draw repeats this one's token */
}
#endif
