/*
 * (drawmerge) PS3_PC_DMERGE: fewer GPU state changes between the game's small draws.
 *
 * The GPU frame of the far views is per-draw cost: ~9-15k draws of ~60-100 triangles, the far shadow cascade
 * alone 5-7k at ~90 ns each. Between two fast-record draws (vk_fd_record: same pipeline, pass, set, buffers) the
 * only change is usually the vertex constant window: a vkCmdBindDescriptorSets with a new dynamic offset.
 *
 * bit 1 (constants by instance): a pipeline's DRAW TWIN reads its vertex constants from the uniform arena bound
 * as a storage buffer (set 1, binding 0) at the row the draw names through its instance index: the draw's
 * window (the dynamic offset it would have bound, / 16) goes in as firstInstance (gl_InstanceIndex includes it;
 * the program reads no other instance input). The fragment window and the textures stay in set 0. A fast-record
 * draw then records only the draw while set 0's (set, fragment window) is the one bound: no bind between draws.
 * Same constants, same bytes, same order: the picture is the same.
 *
 * Twins: the vertex program's text is kept at pipeline creation (only with the switch on); the twin's module
 * and pipeline are built at the first fast-record draw that wants them, at most PS3_PC_DMERGE_BUILDS (2) a
 * frame (shader and pipeline caches make later runs quick). No twin yet / a program this rewrite does not know:
 * the draw as before. Not for skinning, signed-blend, framebuffer-fetch or depth-bounds pipelines.
 * [dmerge] line every 600 frames: twin draws, binds left out, twins built / failed.
 */
#include <ctype.h>
static struct {
    int on;                               /* -1 unread; bits as above */
    int ready;                            /* 0 untried, 1 ok, -1 failed (layout / device) */
    VkDescriptorSetLayout sl;
    VkPipelineLayout pl;
    VkDescriptorPool pool;
    VkDescriptorSet set[VK_FIF_MAX];
    VkBuffer set_buf[VK_FIF_MAX];
    VkDeviceSize set_size[VK_FIF_MAX], max_range;
    u32 builds, budget, build_frame;
    /* what the fast record bound last into this command buffer */
    VkCommandBuffer b_cmd; VkDescriptorSet b_set; u32 b_d1, b_dsb, b_dgen; int b_valid;
    VkDescriptorSet b_set1; u32 b_set1_dsb;
    u64 n_draw, n_skip, n_bind, n_built, n_fail, n_nostate, n_range, frames;
    /* bit 2: the open indirect-count run (its commands and count live in the uniform arena) */
    VkCommandBuffer r_cmd; VkPipeline r_pipe; VkBuffer r_buf; u64 r_ep; u32 r_n, r_max; u8* r_ptr; int r_open;
    u64 n_runs, n_app, n_noroom;
} s_dmg = { .on = -1 };

/* Everything recorded since: draws, copies, barriers, pass begins (t_vk_cmd_seq), set binds and command-buffer
 * begins (s_vk_dsb_seq), pipeline / buffer binds, push constants and dynamic state (s_vcs). Unchanged = the
 * command stream ends with the open run's indirect draw, so a draw appended to that run is drawn right here. */
static inline u64 vk_dmg_epoch(void)
{
    u64 e = (u64)t_vk_cmd_seq * 0x9E3779B97F4A7C15ull ^ (u64)s_vk_dsb_seq << 32;
    for (int i = 0; i < 10; i++) e += s_vcs[i] * (u64)(2u * i + 3u);
    return e;
}
#define VK_DMG_RUN 64u   /* commands one indirect draw may take */
/* The twin draw itself (bit 2: appended to the open run when nothing was recorded since it, else a new run). */
static void vk_dmg_draw(VkPipeline tw, u32 icount, u32 ifirst, int32_t vofs, u32 inst, int rebound)
{
    typedef struct { u32 n, inst_n, first, vofs, first_inst; } dmg_cmd;   /* VkDrawIndexedIndirectCommand */
    if (!(s_dmg.on & 2) || !s_vk_diic) {
        pvkCmdDrawIndexed(s_vk.cmd, icount, 1, ifirst, vofs, inst);
        return;
    }
    if (s_dmg.r_open && !rebound && s_dmg.r_cmd == s_vk.cmd && s_dmg.r_pipe == tw && s_dmg.r_buf == s_batch.uarena.buf &&
        s_dmg.r_n < s_dmg.r_max && s_dmg.r_ep == vk_dmg_epoch()) {
        dmg_cmd* c = (dmg_cmd*)(s_dmg.r_ptr + (size_t)s_dmg.r_n * sizeof(dmg_cmd));
        c->n = icount; c->inst_n = 1; c->first = ifirst; c->vofs = (u32)vofs; c->first_inst = inst;
        s_dmg.r_n++;
        *(volatile u32*)(s_dmg.r_ptr + VK_DMG_RUN * sizeof(dmg_cmd)) = s_dmg.r_n;   /* the count the GPU reads */
        s_gp_verts += icount;
        s_dmg.n_app++;
        return;
    }
    s_dmg.r_open = 0;
    /* a new run: room in the uniform arena without a flush (a flush here would end the pass mid-record) */
    const VkDeviceSize bytes = VK_DMG_RUN * sizeof(dmg_cmd) + 16u;
    const VkDeviceSize u = s_batch.ualign ? (s_batch.ucur + s_batch.ualign - 1u) / s_batch.ualign * s_batch.ualign : s_batch.ucur;
    if (!s_batch.uarena.buf || !s_batch.uarena.ptr || u + bytes > s_batch.uarena.size) {
        s_dmg.n_noroom++;
        pvkCmdDrawIndexed(s_vk.cmd, icount, 1, ifirst, vofs, inst);
        return;
    }
    s_batch.ucur = u + bytes;
    u8* ptr = (u8*)s_batch.uarena.ptr + u;
    dmg_cmd* c = (dmg_cmd*)ptr;
    c->n = icount; c->inst_n = 1; c->first = ifirst; c->vofs = (u32)vofs; c->first_inst = inst;
    *(volatile u32*)(ptr + VK_DMG_RUN * sizeof(dmg_cmd)) = 1u;
    t_vk_cmd_seq++; s_gp_ops[7]++; s_gp_verts += icount;   /* as pvkCmdDrawIndexed counts */
    vk_cmd_diic(s_vk.cmd, s_batch.uarena.buf, u, s_batch.uarena.buf, u + VK_DMG_RUN * sizeof(dmg_cmd), VK_DMG_RUN,
                (u32)sizeof(dmg_cmd));
    s_dmg.r_open = 1; s_dmg.r_cmd = s_vk.cmd; s_dmg.r_pipe = tw; s_dmg.r_buf = s_batch.uarena.buf;
    s_dmg.r_n = 1; s_dmg.r_max = VK_DMG_RUN; s_dmg.r_ptr = ptr; s_dmg.r_ep = vk_dmg_epoch();
    s_dmg.n_runs++;
}

static int vk_dmg_on(void)
{
    if (__builtin_expect(s_dmg.on < 0, 0)) {
        const char* e = getenv("PS3_PC_DMERGE");
        s_dmg.on = e && *e ? atoi(e) : 0;
        const char* b = getenv("PS3_PC_DMERGE_BUILDS");
        s_dmg.budget = b && *b ? (u32)atoi(b) : 2u;
        fprintf(stderr, "[dmerge] PS3_PC_DMERGE=%d (bit 1: vertex constants by instance, no bind between draws)\n", s_dmg.on);
    }
    return s_dmg.on;
}

static int vk_dmg_init(void)
{
    if (s_dmg.ready) return s_dmg.ready > 0;
    s_dmg.ready = -1;
    if (!s_g.set_layout) return 0;
    VkPhysicalDeviceProperties p;
    pvkGetPhysicalDeviceProperties(s_vk.phys, &p);
    s_dmg.max_range = p.limits.maxStorageBufferRange;
    VkDescriptorSetLayoutBinding b = { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo lci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                            .bindingCount = 1, .pBindings = &b };
    if (pvkCreateDescriptorSetLayout(s_vk.device, &lci, NULL, &s_dmg.sl) != VK_SUCCESS) return 0;
    const VkDescriptorSetLayout sets[2] = { s_g.set_layout, s_dmg.sl };
    VkPipelineLayoutCreateInfo plci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                        .setLayoutCount = 2, .pSetLayouts = sets };
    if (pvkCreatePipelineLayout(s_vk.device, &plci, NULL, &s_dmg.pl) != VK_SUCCESS) return 0;
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_FIF_MAX };
    VkDescriptorPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                       .maxSets = VK_FIF_MAX, .poolSizeCount = 1, .pPoolSizes = &ps };
    if (pvkCreateDescriptorPool(s_vk.device, &pci, NULL, &s_dmg.pool) != VK_SUCCESS) return 0;
    for (u32 i = 0; i < VK_FIF_MAX; i++) {
        VkDescriptorSetAllocateInfo dai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                            .descriptorPool = s_dmg.pool, .descriptorSetCount = 1, .pSetLayouts = &s_dmg.sl };
        if (pvkAllocateDescriptorSets(s_vk.device, &dai, &s_dmg.set[i]) != VK_SUCCESS) return 0;
    }
    s_dmg.ready = 1;
    VK_LOG("[dmerge] draw twins ready: set 1 = the uniform arena as a storage buffer (max range %llu MB)\n",
           (unsigned long long)(s_dmg.max_range >> 20));
    return 1;
}

/* The frame slot's set 1, naming the slot's current uniform arena. The arena changes only after an idle
 * (vk_batch_reserve flushes and waits before it grows), and each slot has its own set, so the rewrite never
 * touches a set the GPU may still read. NULL: the arena is larger than a storage buffer may be. */
static VkDescriptorSet vk_dmg_set1(void)
{
    const u32 f = s_fif_cur;
    if (s_dmg.set_buf[f] == s_batch.uarena.buf && s_dmg.set_size[f] == s_batch.uarena.size) return s_dmg.set[f];
    if (s_batch.uarena.size > s_dmg.max_range) { s_dmg.n_range++; return VK_NULL_HANDLE; }
    VkDescriptorBufferInfo bi = { s_batch.uarena.buf, 0, s_batch.uarena.size };
    VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s_dmg.set[f], .dstBinding = 0,
                               .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi };
    pvkUpdateDescriptorSets(s_vk.device, 1, &w, 0, NULL);
    s_dmg.set_buf[f] = s_batch.uarena.buf; s_dmg.set_size[f] = s_batch.uarena.size;
    s_dmg.b_set1 = VK_NULL_HANDLE;
    return s_dmg.set[f];
}

/* The twin's program text: every vp_c[x] -> dm_c[dm_b + (x)], vp_posscale / vp_posoffset -> rows 512 / 513,
 * the constant buffer -> the storage buffer, dm_b = the instance index. NULL: not the decompiler's form. */
static char* vk_dmg_twin_hlsl(const char* vs)
{
    static const char cb[] = "cbuffer VPConst : register(b0) {\n    float4 vp_c[512];\n    float4 vp_posscale;\n"
                             "    float4 vp_posoffset;\n};\n";
    static const char sb[] = "[[vk::binding(0, 1)]] StructuredBuffer<float4> dm_c;\n";
    static const char in_at[] = "struct VSInput {\n";
    static const char in_decl[] = "    uint dm_iid:SV_InstanceID;\n";
    static const char main_at[] = "VSOutput main(VSInput input) {\n";
    static const char main_decl[] = "    uint dm_b = input.dm_iid;\n";
    if (!vs || !strstr(vs, cb) || !strstr(vs, in_at) || !strstr(vs, main_at) || strstr(vs, "SV_InstanceID") ||
        strstr(vs, "sk_pal"))
        return NULL;
    const size_t len = strlen(vs);
    size_t cap = len * 2u + 4096u;
    char* o = (char*)malloc(cap);
    if (!o) return NULL;
    size_t k = 0;
    const char* q = vs;
    int depth_main = 0;   /* inside main: vp_c may be read */
#define DM_PUT(s_, n_) do { if (k + (n_) + 1 > cap) goto fail; memcpy(o + k, (s_), (n_)); k += (n_); } while (0)
    while (*q) {
        if (!strncmp(q, cb, sizeof cb - 1)) { DM_PUT(sb, sizeof sb - 1); q += sizeof cb - 1; continue; }
        if (!strncmp(q, in_at, sizeof in_at - 1)) { DM_PUT(in_at, sizeof in_at - 1); DM_PUT(in_decl, sizeof in_decl - 1);
                                                    q += sizeof in_at - 1; continue; }
        if (!strncmp(q, main_at, sizeof main_at - 1)) { DM_PUT(main_at, sizeof main_at - 1); DM_PUT(main_decl, sizeof main_decl - 1);
                                                        q += sizeof main_at - 1; depth_main = 1; continue; }
        if (!strncmp(q, "vp_posscale", 11)) { if (!depth_main) goto fail; DM_PUT("dm_c[dm_b + 512u]", 17); q += 11; continue; }
        if (!strncmp(q, "vp_posoffset", 12)) { if (!depth_main) goto fail; DM_PUT("dm_c[dm_b + 513u]", 17); q += 12; continue; }
        if (!strncmp(q, "vp_c[", 5)) {
            if (!depth_main) goto fail;
            const char* e = q + 5;
            int d = 1;
            for (; *e && d; e++) { if (*e == '[') d++; else if (*e == ']') d--; }
            if (d) goto fail;
            /* q+5 .. e-1 is the index expression (e points past the closing bracket) */
            DM_PUT("dm_c[dm_b + (", 13);
            DM_PUT(q + 5, (size_t)(e - 1 - (q + 5)));
            DM_PUT(")]", 2);
            q = e;
            continue;
        }
        if ((q == vs || !(isalnum((unsigned char)q[-1]) || q[-1] == '_')) && !strncmp(q, "vp_c", 4) &&
            !(isalnum((unsigned char)q[4]) || q[4] == '_'))
            goto fail;   /* vp_c used other than indexed: not a form this knows */
        DM_PUT(q, 1); q++;
    }
#undef DM_PUT
    o[k] = 0;
    return o;
fail:
    free(o);
    return NULL;
}

/* The twin pipeline of (P, topology, variant), built here within the frame's budget; NULL: none (yet). */
static VkPipeline vk_dmg_twin(vk_eng_pipe* P, u32 topo_idx, u32 vk_idx)
{
    if (topo_idx >= VK_ENG_TOPOLOGIES || vk_idx > 7u || P->dm_state < 0) return VK_NULL_HANDLE;
    VkPipeline* slotp = &P->variant_dm[topo_idx][vk_idx];
    if (*slotp) return *slotp;
    if (P->dm_fail[topo_idx] & (1u << vk_idx)) return VK_NULL_HANDLE;
    if (P->skin || P->sblend || P->fbf_in || P->fbf_mask || (P->rs.depth_bounds && s_vk_dbounds_ok) || !P->dm_text)
        { P->dm_state = -1; return VK_NULL_HANDLE; }
    if (!vk_dmg_init()) return VK_NULL_HANDLE;
    if (s_dmg.build_frame != g_vk_frame_serial) { s_dmg.build_frame = g_vk_frame_serial; s_dmg.builds = 0; }
    if (s_dmg.builds >= s_dmg.budget) return VK_NULL_HANDLE;
    s_dmg.builds++;
    if (!P->dm_vs) {
        char* t = vk_dmg_twin_hlsl(P->dm_text);
        vk_sc_key key; u8 kok = 0;
        if (!t || vk_eng_translate(t, RSX_SHADER_STAGE_VERTEX, &P->dm_vs, &key, &kok, 1u, NULL) || !P->dm_vs) {
            free(t); P->dm_state = -1; s_dmg.n_fail++;
            free(P->dm_text); P->dm_text = NULL;
            return VK_NULL_HANDLE;
        }
        free(t);
    }
    vk_ev_in in;
    vk_ev_from(P, topo_idx, vk_idx, 0, &in);
    if (!in.vs || !in.fs) return VK_NULL_HANDLE;   /* the pipeline's own translation still pending */
    in.vs = P->dm_vs;
    in.dm = 1;
    VkPipeline p = VK_NULL_HANDLE;
    if (vk_eng_variant_build(&in, &p, 0) != VK_SUCCESS || !p) { P->dm_fail[topo_idx] |= (u8)(1u << vk_idx); s_dmg.n_fail++; return VK_NULL_HANDLE; }
    s_dmg.n_built++;
    *slotp = p;
    return p;
}

static void vk_dmg_release(vk_eng_pipe* P)
{
    for (u32 t = 0; t < VK_ENG_TOPOLOGIES; t++)
        for (u32 k = 0; k < 8; k++)
            if (P->variant_dm[t][k]) pvkDestroyPipeline(s_vk.device, P->variant_dm[t][k], NULL);
    if (P->dm_vs) pvkDestroyShaderModule(s_vk.device, P->dm_vs, NULL);
    free(P->dm_text);
}

static void vk_dmg_frame(void)
{
    s_dmg.b_valid = 0; s_dmg.b_set1 = VK_NULL_HANDLE; s_dmg.r_open = 0;
    {   /* PS3_PC_BARMEM: the mesh uploads (both ways, for the A/B) */
        static u32 fr;
        if (s_barmem_log && ++fr % 600u == 0u) {
            VK_LOG("[barmem] 600 frames: mesh uploads %.0f/frame, %.2f MB/frame, copy %.3f ms/frame (TSC/3.6 GHz)\n",
                   (double)s_barmem_up[0] / 600.0, (double)s_barmem_up[1] / 600.0 / 1048576.0,
                   (double)s_barmem_up[2] / 600.0 / 3.6e6);
            s_barmem_up[0] = s_barmem_up[1] = s_barmem_up[2] = 0;
        }
    }
    if (s_dmg.on <= 0) return;
    if (++s_dmg.frames % 600u) return;
    if (s_dmg.on & 2)
        VK_LOG("[dmerge] 600 frames: indirect runs %.0f/frame holding %.0f appended draws/frame (%.2f draws a run),"
               " no room %llu\n", (double)s_dmg.n_runs / 600.0, (double)s_dmg.n_app / 600.0,
               s_dmg.n_runs ? (double)(s_dmg.n_runs + s_dmg.n_app) / (double)s_dmg.n_runs : 0.0,
               (unsigned long long)s_dmg.n_noroom);
    s_dmg.n_runs = s_dmg.n_app = 0;
    VK_LOG("[dmerge] 600 frames: twin draws %.0f/frame, set binds left out %.0f/frame (bound %.0f), twins built %llu,"
           " failed %llu, arena over a storage buffer's range %llu\n",
           (double)s_dmg.n_draw / 600.0, (double)s_dmg.n_skip / 600.0, (double)s_dmg.n_bind / 600.0,
           (unsigned long long)s_dmg.n_built, (unsigned long long)s_dmg.n_fail, (unsigned long long)s_dmg.n_range);
    s_dmg.n_draw = s_dmg.n_skip = s_dmg.n_bind = 0;
}
