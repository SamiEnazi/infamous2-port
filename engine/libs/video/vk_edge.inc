/*
 * ps3recomp - (edge2) PS3RECOMP_EDGE_GPU: Edge Geometry segments made by a
 * compute pass (rsx_edge_gpu.h). Included once by rsx_vulkan_backend.c, before
 * the engine's draw body.
 *
 * Per frame-in-flight slot ((rx1) each of PS3RECOMP_VK_FRAMES' slots): a job table (the records the slot's draws bound,
 * each with its place in the slot's arena), a chunk table (64 vertices a
 * workgroup), the arena (device-local float4 attributes the draws read through
 * vertex binding 1), a word buffer (mode 2: the pass-1 words read back) and a
 * command buffer of its own. edge_bind (a draw's record, on the thread that
 * records the draws, in their order) appends the job and arms binding 1 for
 * the draw that follows. Every submission of the frame's command buffer puts
 * the slot's compute command buffer in front of it (vk_edge_presubmit): one
 * dispatch over every job, then a barrier (compute writes -> vertex attribute
 * and host reads) whose first scope covers it and whose second covers every
 * draw after it on the queue. A slot's completion (vk_batch_completed) runs
 * mode 2's comparisons, hands the upload ring's mark back and empties the slot.
 *
 * The compute command buffers are recorded with the driver's own entry points
 * (not the threaded recorder's thunks): they are only ever recorded by the
 * thread that submits them, right before the submit.
 */
#include "rsx_edge_gpu.h"
#include "vulkan/rsx_vk_edge_glsl.h"

#define VK_EG_UPLOAD (64u << 20)
#define VK_EG_CACHE  (96u << 20)            /* (edge3) part B's stream cache, after the ring in the same buffer */
#define VK_EG_ARENA  (32u << 20)            /* per slot: 2 M float4 slots (~700 k vertices of 3 attributes) */
#define VK_EG_JOBS   8192u                  /* per slot */
#define VK_EG_CHUNKS 65536u
#define VK_EG_WORDS  (24u << 20)            /* per slot, mode 2 */
typedef struct {
    vk_buffer jobs, chunks, arena, words;
    VkCommandPool pool; VkCommandBuffer cb; VkDescriptorSet set;
    u32 njobs, nchunks, acur, wcur;         /* acur: float4 slots; wcur: words */
    u64 mark;                               /* the upload ring's head at the last submit */
    u64 seq;                                /* (edge3) that submission's sequence number (rsx_edge_gpu_submitting) */
    int submitted, marked;
    u32 nchk; rsx_edge_seg* chk;            /* mode 2: the records checked in this slot */
    u32 last_serial, last_abase;
    u32 epoch;                              /* completions of the slot (a flush empties it) */
} vk_eg_slot;
static struct {
    int fc_ok, ok, mode;
    vk_buffer up, tabs;
    VkDescriptorSetLayout dsl; VkPipelineLayout pl; VkPipeline pipe; VkDescriptorPool dp;
    vk_eg_slot sl[VK_FIF_MAX];
    int armed, fail;                        /* the next draw's binding 1 */
    VkBuffer b1; VkDeviceSize b1off;
    rsx_edge_seg pend; u32 pend_first, pend_slot, pend_epoch;   /* ... its record, kept for a flush in between */
    PFN_vkBeginCommandBuffer Begin; PFN_vkEndCommandBuffer End; PFN_vkResetCommandBuffer Reset;
    PFN_vkCmdBindPipeline BindPipe; PFN_vkCmdBindDescriptorSets BindSets; PFN_vkCmdPushConstants Push;
    PFN_vkCmdDispatch Dispatch; PFN_vkCmdPipelineBarrier Barrier; PFN_vkUpdateDescriptorSets UpdateDS;
    u64 n_nob1;
    /* (st1) with PS3RECOMP_VK_GPU_PROF: the dispatch's own GPU time, which the frame's stamps (vk_gprof_*: the frame
     * command buffer only) never saw. Two bottom-of-pipe stamps in the compute command buffer: before the dispatch
     * (= everything submitted earlier has finished) and after it: what the dispatch adds to the queue's timeline
     * beyond the work in front of it. */
    PFN_vkCmdWriteTimestamp Ts; PFN_vkCmdResetQueryPool ResetQ;
    VkQueryPool qp[VK_FIF_MAX]; int qp_on, qp_used[VK_FIF_MAX];
    double ts_ms; u64 ts_n, ts_t0;
} s_eg;

static int vk_edge_wanted(void)
{
    const char* e = getenv("PS3RECOMP_EDGE_GPU");
    const char* d = getenv("PS3RECOMP_EDGE_GPU_DBG");
    return (e && *e && *e != '0') || (d && *d);
}

/* Edge's unit-vector selector table (the job's LS 0xF380; the module checks the
 * LS holds it before it hands a segment over) and the SPU's frsqest fractions. */
static const uint32_t k_vk_eg_dec[64] = {
    0x80010203, 0x10111213, 0x94151617, 0xBF800000, 0x00010203, 0x10111213, 0x14151617, 0xBF800000,
    0x80010203, 0x10111213, 0x94151617, 0x3F800000, 0x00010203, 0x10111213, 0x14151617, 0x3F800000,
    0x90111213, 0x00010203, 0x94151617, 0xBF800000, 0x10111213, 0x00010203, 0x14151617, 0xBF800000,
    0x90111213, 0x00010203, 0x94151617, 0x3F800000, 0x10111213, 0x00010203, 0x14151617, 0x3F800000,
    0x90111213, 0x14151617, 0x80010203, 0xBF800000, 0x10111213, 0x14151617, 0x00010203, 0xBF800000,
    0x90111213, 0x14151617, 0x80010203, 0x3F800000, 0x10111213, 0x14151617, 0x00010203, 0x3F800000,
    0x4552524F, 0x523A2061, 0x7474656D, 0x70742074, 0x6F207573, 0x6520736B, 0x696E6E69, 0x6E672077,
    0x6974686F, 0x75742061, 0x6C6C6F63, 0x6174696E, 0x6720616E, 0x20657874, 0x72612075, 0x6E69666F
};
static const uint32_t k_vk_eg_rsq[64] = {
    0x350160, 0x34E954, 0x2F993D, 0x2F993D, 0x2AA523, 0x2AA523, 0x26190D, 0x26190D,
    0x21E4F9, 0x21E4F9, 0x1E00E9, 0x1E00E9, 0x1A5CD9, 0x1A5CD9, 0x16F8CB, 0x16F8CB,
    0x13CCC0, 0x13CCC0, 0x10CCB3, 0x10CCB3, 0x0E00AA, 0x0E00AA, 0x0B58A1, 0x0B58A1,
    0x08D498, 0x08D498, 0x067491, 0x067491, 0x043089, 0x043089, 0x020C83, 0x020C83,
    0x7FFDF4, 0x7FD1DE, 0x7859C8, 0x783DBA, 0x71559C, 0x71559C, 0x6AE57C, 0x6AE57C,
    0x64F561, 0x64F561, 0x5F7149, 0x5F7149, 0x5A4D33, 0x5A4D33, 0x55811F, 0x55811F,
    0x51050F, 0x51050F, 0x4CC8FE, 0x4CC8FE, 0x48D0F0, 0x48D0F0, 0x4510E4, 0x4510E4,
    0x4180D7, 0x4180D7, 0x3E24CC, 0x3E24CC, 0x3AF4C3, 0x3AF4C3, 0x37E8BA, 0x37E8BA
};

/* A host buffer the CPU reads back (mode 2's words): host-cached memory if the device has it (an uncached read crawls) */
static int vk_eg_host_cached(vk_buffer* b, VkDeviceSize size, VkBufferUsageFlags usage)
{
    VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage,
                               .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    if (pvkCreateBuffer(s_vk.device, &bci, NULL, &b->buf) != VK_SUCCESS) return -1;
    VkMemoryRequirements req;
    pvkGetBufferMemoryRequirements(s_vk.device, b->buf, &req);
    const VkMemoryPropertyFlags vis = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, cac = VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
                                coh = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    u32 type;
    if (vk_find_memory_type(req.memoryTypeBits, vis | cac | coh, &type) == 0) b->coherent = 1;
    else if (vk_find_memory_type(req.memoryTypeBits, vis | cac, &type) == 0) b->coherent = 0;
    else if (vk_find_memory_type(req.memoryTypeBits, vis | coh, &type) == 0) b->coherent = 1;
    else return -1;
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = type };
    if (pvkAllocateMemory(s_vk.device, &mai, NULL, &b->mem) != VK_SUCCESS) return -1;
    if (pvkBindBufferMemory(s_vk.device, b->buf, b->mem, 0) != VK_SUCCESS) return -1;
    if (pvkMapMemory(s_vk.device, b->mem, 0, VK_WHOLE_SIZE, 0, &b->ptr) != VK_SUCCESS) return -1;
    b->size = size;
    return 0;
}
static int vk_eng_edge_init(void* user, rsx_edge_mem* mem)
{
    (void)user;
    if (s_eg.ok) { mem->upload = s_eg.up.ptr; mem->upload_size = VK_EG_UPLOAD; mem->cache_size = VK_EG_CACHE; return 1; }
    if (!s_eg.fc_ok) return 0;
    if (!vk_batch_on()) { VK_LOG("[edge-gpu] needs draw batching (PS3RECOMP_VK_BATCH): off\n"); return 0; }
    const char* d = getenv("PS3RECOMP_EDGE_GPU");
    s_eg.mode = d && *d ? atoi(d) : 1;
    const VkBufferUsageFlags st = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    if (vk_create_host_buffer(&s_eg.up, (VkDeviceSize)VK_EG_UPLOAD + VK_EG_CACHE, st) || !s_eg.up.coherent) { VK_LOG("[edge-gpu] no coherent upload ring: off\n"); return 0; }
    const u32 tab_bytes = (2048u + 1024u + 64u + 64u) * 4u;
    if (vk_create_host_buffer(&s_eg.tabs, tab_bytes, st)) return 0;
    {
        float* f = (float*)s_eg.tabs.ptr;
        rsx_edge_gpu_cmp_table(f, f + 2048);
        memcpy((u8*)s_eg.tabs.ptr + 3072u * 4u, k_vk_eg_dec, sizeof k_vk_eg_dec);
        memcpy((u8*)s_eg.tabs.ptr + 3136u * 4u, k_vk_eg_rsq, sizeof k_vk_eg_rsq);
    }
    const u32 nsl = vk_fif_nslots();        /* (rx1) the slots that exist (was VK_FIF_MAX = 2) */
    for (u32 k = 0; k < nsl; k++) {
        vk_eg_slot* S = &s_eg.sl[k];
        if (vk_create_host_buffer(&S->jobs, (VkDeviceSize)VK_EG_JOBS * sizeof(rsx_edge_seg), st) ||
            vk_create_host_buffer(&S->chunks, (VkDeviceSize)VK_EG_CHUNKS * 8u, st) ||
            vk_create_device_buffer(&S->arena, VK_EG_ARENA, st | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT) ||
            vk_eg_host_cached(&S->words, s_eg.mode == 2 ? VK_EG_WORDS : 65536u, st)) return 0;
        if (s_eg.mode == 2 && !(S->chk = (rsx_edge_seg*)calloc(VK_EG_JOBS, sizeof(rsx_edge_seg)))) return 0;
        VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                        .queueFamilyIndex = s_vk.queue_family };
        if (pvkCreateCommandPool(s_vk.device, &pci, NULL, &S->pool) != VK_SUCCESS) return 0;
        VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = S->pool,
                                            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
        if (pvkAllocateCommandBuffers(s_vk.device, &cai, &S->cb) != VK_SUCCESS) return 0;
    }
    VkDescriptorSetLayoutBinding lb[6];
    for (u32 i = 0; i < 6; i++)
        lb[i] = (VkDescriptorSetLayoutBinding){ i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo dli = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 6, .pBindings = lb };
    if (pvkCreateDescriptorSetLayout(s_vk.device, &dli, NULL, &s_eg.dsl) != VK_SUCCESS) return 0;
    VkPushConstantRange pcr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 8 };
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &s_eg.dsl,
                                       .pushConstantRangeCount = 1, .pPushConstantRanges = &pcr };
    if (pvkCreatePipelineLayout(s_vk.device, &pli, NULL, &s_eg.pl) != VK_SUCCESS) return 0;
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 6u * nsl };
    VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = nsl,
                                       .poolSizeCount = 1, .pPoolSizes = &ps };
    if (pvkCreateDescriptorPool(s_vk.device, &dpi, NULL, &s_eg.dp) != VK_SUCCESS) return 0;
    for (u32 k = 0; k < nsl; k++) {
        vk_eg_slot* S = &s_eg.sl[k];
        VkDescriptorSetAllocateInfo dai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = s_eg.dp,
                                            .descriptorSetCount = 1, .pSetLayouts = &s_eg.dsl };
        if (pvkAllocateDescriptorSets(s_vk.device, &dai, &S->set) != VK_SUCCESS) return 0;
        const VkBuffer bb[6] = { S->jobs.buf, S->chunks.buf, s_eg.up.buf, S->arena.buf, S->words.buf, s_eg.tabs.buf };
        VkDescriptorBufferInfo bi[6]; VkWriteDescriptorSet wr[6];
        for (u32 i = 0; i < 6; i++) {
            bi[i] = (VkDescriptorBufferInfo){ bb[i], 0, VK_WHOLE_SIZE };
            wr[i] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = S->set, .dstBinding = i,
                                            .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi[i] };
        }
        PFN_vkUpdateDescriptorSets upd = (PFN_vkUpdateDescriptorSets)pvkGetDeviceProcAddr(s_vk.device, "vkUpdateDescriptorSets");
        if (!upd) return 0;
        upd(s_vk.device, 6, wr, 0, NULL);   /* the driver's own: the recorder's thunk would queue it */
    }
    static u32 spv[65536];
    char log[2048]; u32 n = 0;
    if (rsx_glsl_to_spirv_fc(kVkEdgeCS, RSX_SHADER_STAGE_COMPUTE, RSX_SPIRV_FC_RTZ | RSX_SPIRV_FC_FTZ | RSX_SPIRV_FC_SZINP,
                             spv, 65536u, &n, log, sizeof log) || !n) {
        VK_LOG("[edge-gpu] compute shader failed: %s\n", log);
        return 0;
    }
    VkShaderModuleCreateInfo smi = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = (size_t)n * 4u, .pCode = spv };
    VkShaderModule sm = VK_NULL_HANDLE;
    if (pvkCreateShaderModule(s_vk.device, &smi, NULL, &sm) != VK_SUCCESS) return 0;
    VkComputePipelineCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = sm, .pName = "main" },
        .layout = s_eg.pl };
    const VkResult pr = pvkCreateComputePipelines(s_vk.device, VK_NULL_HANDLE, 1, &cpi, NULL, &s_eg.pipe);
    pvkDestroyShaderModule(s_vk.device, sm, NULL);
    if (pr != VK_SUCCESS) { VK_LOG("[edge-gpu] vkCreateComputePipelines failed (%d)\n", (int)pr); return 0; }
#define EG_FN(f, n) s_eg.f = (PFN_vk##n)pvkGetDeviceProcAddr(s_vk.device, "vk" #n); if (!s_eg.f) return 0;
    EG_FN(Begin, BeginCommandBuffer) EG_FN(End, EndCommandBuffer) EG_FN(Reset, ResetCommandBuffer)
    EG_FN(BindPipe, CmdBindPipeline) EG_FN(BindSets, CmdBindDescriptorSets) EG_FN(Push, CmdPushConstants)
    EG_FN(Dispatch, CmdDispatch) EG_FN(Barrier, CmdPipelineBarrier)
#undef EG_FN
    if (getenv("PS3RECOMP_VK_GPU_PROF") && strcmp(getenv("PS3RECOMP_VK_GPU_PROF"), "0")) {   /* (st1) the dispatch's GPU time; (rx1) =0 off */
        s_eg.Ts = (PFN_vkCmdWriteTimestamp)pvkGetDeviceProcAddr(s_vk.device, "vkCmdWriteTimestamp");
        s_eg.ResetQ = (PFN_vkCmdResetQueryPool)pvkGetDeviceProcAddr(s_vk.device, "vkCmdResetQueryPool");
        VkQueryPoolCreateInfo qi = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 2 };
        s_eg.qp_on = s_eg.Ts && s_eg.ResetQ;
        for (u32 k = 0; k < nsl && s_eg.qp_on; k++)
            if (pvkCreateQueryPool(s_vk.device, &qi, NULL, &s_eg.qp[k]) != VK_SUCCESS) s_eg.qp_on = 0;
    }
    s_eg.ok = 1;
    mem->upload = s_eg.up.ptr; mem->upload_size = VK_EG_UPLOAD; mem->cache_size = VK_EG_CACHE;
    VK_LOG("[edge-gpu] compute pass ready (fp32 RTZ + FTZ + SZINP); upload %u MB + stream cache %u MB, arena %u MB x %u slots\n",
           VK_EG_UPLOAD >> 20, VK_EG_CACHE >> 20, VK_EG_ARENA >> 20, nsl);
    return 1;
}

static inline vk_eg_slot* vk_eg_cur(void) { return &s_eg.sl[vk_fif_on() ? s_fif_cur : 0u]; }

/* The record's job in the current slot (once per record and slot): binding 1's buffer and offset, or 0. */
static int vk_eg_job(const rsx_edge_seg* seg, u32 first_vertex, VkBuffer* buf, VkDeviceSize* off)
{
    vk_eg_slot* S = vk_eg_cur();
    const u32 ns = seg->outfmt != RSX_EDGE_OUT_F3 ? 3u : 1u;   /* (fe1) format 2 in format 1's arena vertex */
    u32 abase;
    if (S->njobs && seg->serial && S->last_serial == seg->serial) abase = S->last_abase;
    else {
        const u32 need = seg->nverts * ns, nch = (seg->nverts + 63u) / 64u;
        if (S->submitted || S->njobs >= VK_EG_JOBS || S->nchunks + nch > VK_EG_CHUNKS || (u64)S->acur + need > VK_EG_ARENA / 16u) {
            rsx_edge_gpu_count(RSX_EDGE_C_ARENA_FULL, 1);
            return 0;
        }
        abase = S->acur;
        rsx_edge_seg* j = (rsx_edge_seg*)S->jobs.ptr + S->njobs;
        memcpy(j, seg, sizeof *j);
        j->bk[0] = abase; j->bk[1] = 0;
        rsx_edge_gpu_use(seg);   /* (edge3) its cached streams are read by the next submission */
        u32* c = (u32*)S->chunks.ptr + 2u * S->nchunks;
        for (u32 i = 0; i < nch; i++) { c[2 * i] = S->njobs; c[2 * i + 1] = 64u * i; }
        S->acur += need; S->nchunks += nch; S->njobs++;
        S->last_serial = seg->serial; S->last_abase = abase;
    }
    *buf = S->arena.buf;
    *off = ((VkDeviceSize)abase + (VkDeviceSize)first_vertex * ns) * 16u;
    return 1;
}
/* A draw's record: its job and binding 1 for the next draw. */
static void vk_eng_edge_bind(void* user, const rsx_edge_seg* seg, u32 first_vertex)
{
    (void)user;
    s_eg.armed = 1; s_eg.fail = 1;
    if (!s_eg.ok || !seg->nverts) return;
    if (!vk_eg_job(seg, first_vertex, &s_eg.b1, &s_eg.b1off)) return;
    s_eg.pend = *seg; s_eg.pend_first = first_vertex;
    s_eg.pend_slot = vk_fif_on() ? s_fif_cur : 0u; s_eg.pend_epoch = vk_eg_cur()->epoch;
    s_eg.fail = 0;
}
/* The draw body, right before it binds: a submission since edge_bind (a flush inside the draw) completed the
 * job and emptied the slot; the job again, in the open batch. 1 = cannot (the draw is skipped). */
static int vk_edge_rearm(VkBuffer* buf, VkDeviceSize* off)
{
    const u32 slot = vk_fif_on() ? s_fif_cur : 0u;
    if (slot == s_eg.pend_slot && s_eg.sl[slot].epoch == s_eg.pend_epoch) return 0;
    if (!vk_eg_job(&s_eg.pend, s_eg.pend_first, buf, off)) { s_eg.n_nob1++; return 1; }
    return 0;
}

/* Before a submission of the slot's frame command buffer: its compute command buffer, or NULL. */
static __attribute__((noinline)) VkCommandBuffer vk_edge_presubmit(u32 slot)
{
    if (!s_eg.ok) return VK_NULL_HANDLE;
    vk_eg_slot* S = &s_eg.sl[slot];
    S->mark = rsx_edge_gpu_upload_head(); S->marked = 1;   /* retired at the slot's completion, jobs or not */
    S->seq = rsx_edge_gpu_submitting();   /* (edge3) the caches' clock: this submission */
    if (s_eg.mode == 2 && !S->submitted) {   /* the checks queued since the last submit */
        static rsx_edge_seg tmp[256];   /* one submitting thread at a time */
        for (;;) {
            const u32 room = VK_EG_JOBS - S->njobs < 256u ? VK_EG_JOBS - S->njobs : 256u;
            const u32 got = room ? rsx_edge_gpu_take_checks(tmp, room) : 0u;
            if (!got) break;
            for (u32 i = 0; i < got; i++) {
                const rsx_edge_seg* seg = &tmp[i];
                const u32 per = seg->outfmt == RSX_EDGE_OUT_F3_2CMP ? 5u : seg->outfmt == RSX_EDGE_OUT_F3_CMP ? 4u : 3u;
                const u32 ns = seg->outfmt != RSX_EDGE_OUT_F3 ? 3u : 1u;
                const u32 nch = (seg->nverts + 63u) / 64u;
                if (S->nchunks + nch > VK_EG_CHUNKS || (u64)S->wcur + per * seg->nverts > VK_EG_WORDS / 4u ||
                    (u64)S->acur + ns * seg->nverts > VK_EG_ARENA / 16u) { rsx_edge_gpu_count(RSX_EDGE_C_ARENA_FULL, 1); continue; }
                rsx_edge_seg* j = (rsx_edge_seg*)S->jobs.ptr + S->njobs;
                memcpy(j, seg, sizeof *j);
                j->bk[0] = S->acur; j->bk[1] = S->wcur;
                rsx_edge_gpu_use(j);   /* (edge3) */
                S->chk[S->nchk++] = *j;
                u32* c = (u32*)S->chunks.ptr + 2u * S->nchunks;
                for (u32 k = 0; k < nch; k++) { c[2 * k] = S->njobs; c[2 * k + 1] = 64u * k; }
                S->acur += ns * seg->nverts; S->wcur += per * seg->nverts; S->nchunks += nch; S->njobs++;
            }
        }
    }
    if (!S->njobs || S->submitted) return VK_NULL_HANDLE;
    if (s_eg.Reset(S->cb, 0) != VK_SUCCESS) return VK_NULL_HANDLE;
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    if (s_eg.Begin(S->cb, &bi) != VK_SUCCESS) return VK_NULL_HANDLE;
    if (s_eg.qp_on) { s_eg.ResetQ(S->cb, s_eg.qp[slot], 0, 2); s_eg.Ts(S->cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s_eg.qp[slot], 0); }
    s_eg.BindPipe(S->cb, VK_PIPELINE_BIND_POINT_COMPUTE, s_eg.pipe);
    s_eg.BindSets(S->cb, VK_PIPELINE_BIND_POINT_COMPUTE, s_eg.pl, 0, 1, &S->set, 0, NULL);
    const u32 pc[2] = { S->nchunks, 1u | (S->nchk ? 2u : 0u) };
    s_eg.Push(S->cb, s_eg.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
    s_eg.Dispatch(S->cb, S->nchunks, 1, 1);
    if (s_eg.qp_on) { s_eg.Ts(S->cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s_eg.qp[slot], 1); s_eg.qp_used[slot] = 1; }
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                           .dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_HOST_READ_BIT };
    s_eg.Barrier(S->cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                 0, 1, &mb, 0, NULL, 0, NULL);
    if (s_eg.End(S->cb) != VK_SUCCESS) return VK_NULL_HANDLE;
    S->submitted = 1;
    u64 nv = 0;
    for (u32 i = 0; i < S->njobs; i++) nv += ((const rsx_edge_seg*)S->jobs.ptr)[i].nverts;
    rsx_edge_gpu_count(RSX_EDGE_C_DISPATCH_SEGS, S->njobs);
    rsx_edge_gpu_count(RSX_EDGE_C_DISPATCH_VERTS, nv);
    return S->cb;
}
/* The frame command buffer `cb` is about to be submitted: which slot's it is. */
static inline u32 vk_edge_slot_of(VkCommandBuffer cb) { return vk_fif_slot_of(cb); }   /* (rx1) any slot count */

/* The current slot's batch completed (vk_batch_completed). */
static __attribute__((noinline)) void vk_edge_completed(void)
{
    if (!s_eg.ok) return;
    vk_eg_slot* S = vk_eg_cur();
    const u32 cs = vk_fif_on() ? s_fif_cur : 0u;
    if (s_eg.qp_on && S->submitted && s_eg.qp_used[cs]) {   /* (st1) the dispatch's GPU time */
        uint64_t t2[2];
        s_eg.qp_used[cs] = 0;
        if (pvkGetQueryPoolResults(s_vk.device, s_eg.qp[cs], 0, 2, sizeof t2, t2, sizeof(uint64_t),
                                   VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS && t2[1] >= t2[0]) {
            const double ms = (double)(t2[1] - t2[0]) * s_gp.ns_per_tick / 1e6;
            s_eg.ts_ms += ms; s_eg.ts_n++;
            g_ps3_liveab_gpu_ns += (unsigned long long)(ms * 1e6);   /* PS3_LIVEAB's GPU ms: the frame's stamps + this */
        }
        const uint64_t now = ps3_ft_now();
        if (!s_eg.ts_t0) s_eg.ts_t0 = now;
        if (now - s_eg.ts_t0 >= 5000000000ull) {
            fprintf(stderr, "[gpu-prof] edge dispatch (outside the frame stamps): %.3f ms a dispatch, %llu dispatches in %.1f s\n",
                    s_eg.ts_n ? s_eg.ts_ms / (double)s_eg.ts_n : 0.0, (unsigned long long)s_eg.ts_n, (now - s_eg.ts_t0) / 1e9);
            s_eg.ts_ms = 0; s_eg.ts_n = 0; s_eg.ts_t0 = now;
        }
    }
    if (S->submitted && S->nchk) {
        vk_invalidate(&S->words);
        for (u32 i = 0; i < S->nchk; i++)
            rsx_edge_gpu_check_result(&S->chk[i], (const uint32_t*)S->words.ptr + S->chk[i].bk[1]);
    }
    if (S->marked) rsx_edge_gpu_retire(S->mark);   /* after the comparisons: they read the ring */
    if (S->marked) rsx_edge_gpu_completed_seq(S->seq);   /* (edge3) every submission up to it is done */
    S->njobs = S->nchunks = S->acur = S->wcur = S->nchk = 0;
    S->submitted = S->marked = 0; S->last_serial = 0;
    S->epoch++;
}
