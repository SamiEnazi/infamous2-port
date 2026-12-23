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
 *
 * (drawpath, 2026-12-09) Default now 3 (twins + indirect-count runs), with what kept it off fixed:
 *  - Twins are prepared ahead, never built on the draw thread: the first fast-record draw that wants one asks a
 *    pipeline worker (vk_pipe_async.inc, pa_want4: the twin's vertex program through glslang, then its pipeline) and
 *    is drawn the plain way until the twin is there. The old way (on the draw thread, PS3_PC_DMERGE_BUILDS a frame:
 *    10-50 ms each for a pipeline the driver has never seen = a stutter) only with bit 8.
 *  - Set 1 (the uniform arena as a storage buffer) is never rewritten while a recorded command may still read it:
 *    the uniform arena may be replaced mid-frame (render spoons 2, vk_arena_chain), and the old code rewrote the slot's
 *    one set in place -- the draws recorded before it in the same command buffer would then read the new block.
 *    Now a ring of VK_DMG_SETS sets: one naming the current block is reused, else a set no frame of the last
 *    VK_FIF_MAX + 1 used is rewritten; none free = no twin for that draw (the plain way).
 *  - bit 4: twins only for pipelines that write no colour (depth / shadow passes), the place where draws are many and
 *    small; the main pass then keeps its uniform-buffer reads (measured 2026-12-04: twins cost +0.09 ms of GPU there).
 * The native executor appends its draws to the open run directly (PS3_PC_DRAWRUN, vk_drawrun.inc).
 * PS3_PC_DMERGE=0: everything as before 2026-12-04 (plain draws, one set bind each).
 */
#include <ctype.h>
#include "vk_bindless_hlsl.h"   /* (gfx2) the bindless twins' texts */
#define VK_DMG_SETS 32u
static struct {
    int on;                               /* -1 unread; bits as above */
    int ready;                            /* 0 untried, 1 ok, -1 failed (layout / device) */
    VkDescriptorSetLayout sl;
    VkPipelineLayout pl;
    VkDescriptorPool pool;
    /* (drawpath) set 1's ring: the arena block each set names (buffer, size, s_arena_ser when written), the frame it
     * was last handed out (g_vk_frame_serial), the one handed out last */
    VkDescriptorSet set[VK_DMG_SETS];
    VkBuffer set_buf[VK_DMG_SETS];
    VkDeviceSize set_size[VK_DMG_SETS], max_range;
    u32 set_ser[VK_DMG_SETS], set_used[VK_DMG_SETS], set_cur;
    u64 n_setw, n_noset;                  /* sets written, draws with no free set */
    volatile u64 n_asked, n_bg_built, n_bg_fail, n_bg_ns, n_bg_pw;   /* twins asked of the workers; built / failed there (workers) */
    u64 n_noworker;
    u32 builds, budget, build_frame;
    /* what the fast record bound last into this command buffer */
    VkCommandBuffer b_cmd; VkDescriptorSet b_set; u32 b_d1, b_dsb, b_dgen; int b_valid;
    VkDescriptorSet b_set1; u32 b_set1_dsb;
    u64 n_draw, n_skip, n_bind, n_built, n_fail, n_nostate, n_range, frames;
    /* bit 2: the open indirect-count run (its commands and count live in the uniform arena) */
    VkCommandBuffer r_cmd; VkPipeline r_pipe; VkBuffer r_buf; u64 r_ep; u32 r_n, r_max; u8* r_ptr; int r_open;
    u8* r_cnt; u32 r_linst;               /* (pc_draws) where the run's count is; its last command's firstInstance */
    u64 n_runs, n_app, n_noroom;
    /* (drawpath) PS3_PC_DRAWRUN: the native executor's draws appended to the open run (vk_drawrun.inc), and why not */
    u64 n_xa, n_xr[8];
} s_dmg = { .on = -1 };
static VkDescriptorSetLayout vk_dmg_sl(void) { return s_dmg.sl; }   /* (pc_draws) vk_bindless.inc */
/* (drawpath) a pipeline that writes no colour: a depth / shadow pass's (PS3_PC_DMERGE bit 4) */
static inline int vk_dmg_depth_only(const vk_eng_pipe* P)
{
    return P->rt_count == 0u || (P->rs.color_mask == 0u && P->rs.color_mask_mrt == 0u);
}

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
        s_dmg.r_n++; s_dmg.r_linst = inst;
        *(volatile u32*)s_dmg.r_cnt = s_dmg.r_n;   /* the count the GPU reads */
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
    s_dmg.r_cnt = ptr + VK_DMG_RUN * sizeof(dmg_cmd); s_dmg.r_linst = inst;
    s_dmg.n_runs++;
}
/* (pc_draws) An empty run of up to `max` commands with what is bound now (vk_draws.inc fills it): its room in the uniform
 * arena is taken; 0 = no room, nothing recorded. */
static int vk_dmg_open_run(VkPipeline tw, u32 max)
{
    const VkDeviceSize bytes = (VkDeviceSize)max * 20u + 16u;
    const VkDeviceSize u = s_batch.ualign ? (s_batch.ucur + s_batch.ualign - 1u) / s_batch.ualign * s_batch.ualign : s_batch.ucur;
    s_dmg.r_open = 0;
    if (!max || !s_batch.uarena.buf || !s_batch.uarena.ptr || u + bytes > s_batch.uarena.size) { s_dmg.n_noroom++; return 0; }
    s_batch.ucur = u + bytes;
    u8* ptr = (u8*)s_batch.uarena.ptr + u;
    *(volatile u32*)(ptr + (size_t)max * 20u) = 0u;
    t_vk_cmd_seq++; s_gp_ops[7]++;
    vk_cmd_diic(s_vk.cmd, s_batch.uarena.buf, u, s_batch.uarena.buf, u + (VkDeviceSize)max * 20u, max, 20u);
    s_dmg.r_open = 1; s_dmg.r_cmd = s_vk.cmd; s_dmg.r_pipe = tw; s_dmg.r_buf = s_batch.uarena.buf;
    s_dmg.r_n = 0; s_dmg.r_max = max; s_dmg.r_ptr = ptr; s_dmg.r_cnt = ptr + (size_t)max * 20u; s_dmg.r_linst = ~0u;
    s_dmg.r_ep = vk_dmg_epoch();
    s_dmg.n_runs++;
    return 1;
}

static int vk_dmg_on(void)
{
    if (__builtin_expect(s_dmg.on < 0, 0)) {
        const char* e = getenv("PS3_PC_DMERGE");
        s_dmg.on = e && *e ? atoi(e) : 3;   /* (drawpath) default 3: twins + indirect-count runs */
        const char* b = getenv("PS3_PC_DMERGE_BUILDS");
        s_dmg.budget = b && *b ? (u32)atoi(b) : 2u;
        fprintf(stderr, "[dmerge] PS3_PC_DMERGE=%d (1: vertex constants by instance, no bind between draws; 2: runs as one"
                        " indirect-count draw; 4: depth / shadow pipelines only; 8: twins built on the draw thread, not ahead)\n",
                s_dmg.on);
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
    /* (gfx2) the fragment stage too when bindless twins may be made (they read their constants and slots here) */
    VkDescriptorSetLayoutBinding b = { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                                       VK_SHADER_STAGE_VERTEX_BIT | (vk_bl_want() ? VK_SHADER_STAGE_FRAGMENT_BIT : 0u), NULL };
    VkDescriptorSetLayoutCreateInfo lci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                            .bindingCount = 1, .pBindings = &b };
    if (pvkCreateDescriptorSetLayout(s_vk.device, &lci, NULL, &s_dmg.sl) != VK_SUCCESS) return 0;
    const VkDescriptorSetLayout sets[2] = { s_g.set_layout, s_dmg.sl };
    VkPipelineLayoutCreateInfo plci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                        .setLayoutCount = 2, .pSetLayouts = sets };
    if (pvkCreatePipelineLayout(s_vk.device, &plci, NULL, &s_dmg.pl) != VK_SUCCESS) return 0;
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DMG_SETS };
    VkDescriptorPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                       .maxSets = VK_DMG_SETS, .poolSizeCount = 1, .pPoolSizes = &ps };
    if (pvkCreateDescriptorPool(s_vk.device, &pci, NULL, &s_dmg.pool) != VK_SUCCESS) return 0;
    s_dmg.set_cur = ~0u;
    for (u32 i = 0; i < VK_DMG_SETS; i++) {
        VkDescriptorSetAllocateInfo dai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                            .descriptorPool = s_dmg.pool, .descriptorSetCount = 1, .pSetLayouts = &s_dmg.sl };
        if (pvkAllocateDescriptorSets(s_vk.device, &dai, &s_dmg.set[i]) != VK_SUCCESS) return 0;
    }
    s_dmg.ready = 1;
    (void)vk_bl_init(s_dmg.sl);   /* (gfx2) PS3_VK_BINDLESS: set 2 and the bindless layout, when the device has them */
    VK_LOG("[dmerge] draw twins ready: set 1 = the uniform arena as a storage buffer (max range %llu MB)\n",
           (unsigned long long)(s_dmg.max_range >> 20));
    return 1;
}

/* Set 1, naming the current uniform arena block. (drawpath) The block changes at each frame slot swap and, mid-frame,
 * whenever a full arena is chained (vk_arena_chain: no idle), so a set is never rewritten in place while it may be
 * bound: a set already naming this block (same buffer, size and arena serial -- a destroyed block's handle may come
 * back for a new one, and every arena creation moves s_arena_ser) is taken again; else one handed out last more than
 * VK_FIF_MAX + 1 frames ago (its frames are done: vk_fif_advance waited for them) is rewritten. NULL: none free, or
 * the arena is larger than a storage buffer may be -- the draw goes the plain way. */
static VkDescriptorSet vk_dmg_set1(void)
{
    const VkBuffer buf = s_batch.uarena.buf;
    const VkDeviceSize size = s_batch.uarena.size;
    const u32 now = g_vk_frame_serial;
    u32 c = s_dmg.set_cur;
    if (c < VK_DMG_SETS && s_dmg.set_buf[c] == buf && s_dmg.set_size[c] == size && s_dmg.set_ser[c] == s_arena_ser) {
        s_dmg.set_used[c] = now;
        return s_dmg.set[c];
    }
    if (!buf || size > s_dmg.max_range) { s_dmg.n_range++; return VK_NULL_HANDLE; }
    u32 pick = ~0u;
    for (u32 i = 0; i < VK_DMG_SETS; i++) {
        if (s_dmg.set_buf[i] == buf && s_dmg.set_size[i] == size && s_dmg.set_ser[i] == s_arena_ser) { pick = i; break; }
        if (pick == ~0u && (!s_dmg.set_buf[i] || s_dmg.set_used[i] + VK_FIF_MAX + 1u < now)) pick = i | 0x80000000u;
    }
    if (pick == ~0u) { s_dmg.n_noset++; return VK_NULL_HANDLE; }
    c = pick & 0x7FFFFFFFu;
    if (pick & 0x80000000u) {   /* a free set: written for this block */
        VkDescriptorBufferInfo bi = { buf, 0, size };
        VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s_dmg.set[c], .dstBinding = 0,
                                   .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi };
        pvkUpdateDescriptorSets(s_vk.device, 1, &w, 0, NULL);
        s_dmg.set_buf[c] = buf; s_dmg.set_size[c] = size; s_dmg.set_ser[c] = s_arena_ser;
        s_dmg.n_setw++;
    }
    s_dmg.set_cur = c; s_dmg.set_used[c] = now;
    s_dmg.b_set1 = VK_NULL_HANDLE;
    return s_dmg.set[c];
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

/* (drawpath) On a pipeline worker (vk_pa_run, pa_want4): the twin's vertex module once (glslang), then the twin
 * pipeline of (P, t, k). The draw thread meanwhile draws P's draws the plain way. P stays alive while its job runs
 * (vk_eng_pipeline_release waits for it, vk_pa_forget); dm_text is written before P is used and freed only after. */
static int vk_pa_dm_async(vk_eng_pipe* P, u32 t, u32 k);   /* vk_pipe_async.inc */
/* (pc_draws) PS3_VK_TWIN_AHEAD: a twin's program to a module, on a worker: the SPIR-V from the shader cache (the table
 * read at the start, else its file), else from glslang and into the cache (the backend's thread writes it). */
static int vk_dm_key(const char* text, int stage, vk_sc_key* key)
{
    if (!vk_twin_ahead() || !s_sc.on || !s_sc.fp_done) return 0;
    *key = vk_sc_spv_key(VK_SC_VERSION, s_sc.fp, s_sc.frag_rcp, stage, text);
    return 1;
}
static volatile u64 s_dm_spv[2];                 /* twin programs: from the cache, translated (workers) */
static VkShaderModule vk_dm_module(const char* text, int stage, const vk_sc_key* key, u32* spv, char* log, u32 log_size)
{
    u32 n = 0;
    if (key) {
        const vk_scp_ent* e = vk_scp_get(*key);
        char path[VK_SC_PATH];
        size_t got = 0;
        if (e && e->n <= VK_SPV_WORDS) { memcpy(spv, e->w, (size_t)e->n * 4u); n = e->n; }
        else if (vk_pw_spv_copy(*key, spv, VK_SPV_WORDS, &n, 0)) { }   /* (shader-once) made at the title */
        else if (vk_sc_spv_path(path, sizeof path, s_sc.dir, *key) == 0 && vk_sc_read_into(path, spv, (size_t)VK_SPV_WORDS * 4u, &got) == 0 &&
                 vk_sc_spirv_ok(spv, got)) n = (u32)(got / 4u);
    }
    __atomic_add_fetch(&s_dm_spv[n ? 0 : 1], 1ull, __ATOMIC_RELAXED);
    if (!n) {
        if (rsx_hlsl_to_spirv(text, stage, spv, VK_SPV_WORDS, &n, log, log_size) != 0 || !n) return VK_NULL_HANDLE;
        if (key) vk_pa_commit_push(*key, spv, n);
    }
    VkShaderModuleCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = (size_t)n * 4u, .pCode = spv };
    VkShaderModule m = VK_NULL_HANDLE;
    return pvkCreateShaderModule(s_vk.device, &ci, NULL, &m) == VK_SUCCESS ? m : VK_NULL_HANDLE;
}
static void vk_dmg_build_bg(vk_eng_pipe* P, u32 t, u32 k, u32* spv, char* log, u32 log_size)
{
    VkPipeline* slotp = &P->variant_dm[t][k];
    if (__atomic_load_n(slotp, __ATOMIC_ACQUIRE) || __atomic_load_n(&P->dm_state, __ATOMIC_ACQUIRE) < 0 || !P->dm_text) return;
    const u64 t0 = ps3_ft_now();
    VkShaderModule vs = __atomic_load_n(&P->dm_vs, __ATOMIC_ACQUIRE);
    const s8 bl0 = __atomic_load_n(&P->dm_bl, __ATOMIC_ACQUIRE);
    if (bl0 >= 0 && vk_bl_usable() && P->dm_fs_text) {
        /* (gfx2) PS3_VK_BINDLESS: both programs read through the instance index; refused or failed: the plain twin.
         * (pc_draws) the prewarm's twin when it has it: no module is needed then (dm_vs stays empty) */
        char *tv = NULL, *tf = NULL;
        const char* why = NULL;             /* the [bindless] line's count of the refused ones, by reason */
        int ok = 1;
        if (!vs) {
            tv = vk_bl_vs_hlsl_why(P->dm_text, &why);
            tf = tv ? vk_bl_fs_hlsl_why(P->dm_fs_text, s_bl.nt, s_bl.ns, &why) : NULL;
            ok = tf != NULL;
            if (ok && !P->dm_kok) P->dm_kok = (u8)(vk_dm_key(tv, RSX_SHADER_STAGE_VERTEX, &P->dm_key[0]) &&
                                                   vk_dm_key(tf, RSX_SHADER_STAGE_FRAGMENT, &P->dm_key[1]));
        }
        VkPipeline pw = VK_NULL_HANDLE;
        if (ok && vk_pw_take_dm(P, t, k, &pw)) {
            free(tv); free(tf);
            __atomic_store_n(&P->dm_bl, (s8)1, __ATOMIC_RELEASE);
            __atomic_store_n(slotp, pw, __ATOMIC_RELEASE);          /* last: who sees the twin sees dm_bl */
            __atomic_add_fetch(&s_dmg.n_bg_pw, 1ull, __ATOMIC_RELAXED);
            return;
        }
        if (!vs) {
            VkShaderModule bv = ok ? vk_dm_module(tv, RSX_SHADER_STAGE_VERTEX, P->dm_kok ? &P->dm_key[0] : NULL, spv, log, log_size) : VK_NULL_HANDLE;
            VkShaderModule bf = bv ? vk_dm_module(tf, RSX_SHADER_STAGE_FRAGMENT, P->dm_kok ? &P->dm_key[1] : NULL, spv, log, log_size) : VK_NULL_HANDLE;
            free(tv); free(tf);
            if (bv && bf) {
                __atomic_store_n(&P->dm_fs, bf, __ATOMIC_RELEASE);
                __atomic_store_n(&P->dm_bl, (s8)1, __ATOMIC_RELEASE);
                __atomic_store_n(&P->dm_vs, bv, __ATOMIC_RELEASE);   /* last: who sees dm_vs sees dm_bl and dm_fs */
                vs = bv;
                __atomic_add_fetch(&s_bl.n_built, 1ull, __ATOMIC_RELAXED);
            } else {
                if (bv) pvkDestroyShaderModule(s_vk.device, bv, NULL);
                if (bf) pvkDestroyShaderModule(s_vk.device, bf, NULL);
                __atomic_add_fetch(&s_bl.n_fail, 1ull, __ATOMIC_RELAXED);
                if (bl0 == 1) {                                      /* its other twins are bindless ones: none for this variant */
                    __atomic_fetch_or(&P->dm_fail[t], (u8)(1u << k), __ATOMIC_ACQ_REL);
                    __atomic_add_fetch(&s_dmg.n_bg_fail, 1ull, __ATOMIC_RELAXED);
                    return;
                }
                __atomic_store_n(&P->dm_bl, (s8)-1, __ATOMIC_RELEASE);
                vk_bl_refused(ok ? "glslang or the module" : why);
            }
        }
    }
    if (!vs) {
        __atomic_store_n(&P->dm_bl, (s8)-1, __ATOMIC_RELEASE);
        char* tw = vk_dmg_twin_hlsl(P->dm_text);
        char* un = tw ? vk_hlsl_unarray(tw) : NULL;   /* as vk_eng_translate hands a program to glslang */
        u32 n = 0;
        int ok = tw && rsx_hlsl_to_spirv(un ? un : tw, RSX_SHADER_STAGE_VERTEX, spv, VK_SPV_WORDS, &n, log, log_size) == 0 && n;
        if (ok) {
            VkShaderModuleCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                            .codeSize = (size_t)n * 4u, .pCode = spv };
            ok = pvkCreateShaderModule(s_vk.device, &ci, NULL, &vs) == VK_SUCCESS;
        }
        free(un); free(tw);
        if (!ok) {   /* a program this rewrite does not know (or glslang refused it): no twin for this pipeline */
            __atomic_store_n(&P->dm_state, (s8)-1, __ATOMIC_RELEASE);
            __atomic_add_fetch(&s_dmg.n_bg_fail, 1ull, __ATOMIC_RELAXED);
            return;
        }
        __atomic_store_n(&P->dm_vs, vs, __ATOMIC_RELEASE);
    }
    vk_ev_in in;
    vk_ev_from(P, t, k, 0, &in);
    VkPipeline p = VK_NULL_HANDLE;
    if (in.fs) {
        in.vs = vs;
        in.dm = 1;
        if (__atomic_load_n(&P->dm_bl, __ATOMIC_ACQUIRE) == 1) { in.fs = __atomic_load_n(&P->dm_fs, __ATOMIC_ACQUIRE); in.dm = 2; }
        if (vk_eng_variant_build(&in, &p, 1) != VK_SUCCESS) p = VK_NULL_HANDLE;
    }
    if (p) { __atomic_store_n(slotp, p, __ATOMIC_RELEASE); __atomic_add_fetch(&s_dmg.n_bg_built, 1ull, __ATOMIC_RELAXED);
             if (in.dm == 2u) vk_pw_note_dm(P, t, k); }   /* (pc_draws) prewarmed from the next start on */
    else { __atomic_fetch_or(&P->dm_fail[t], (u8)(1u << k), __ATOMIC_ACQ_REL); __atomic_add_fetch(&s_dmg.n_bg_fail, 1ull, __ATOMIC_RELAXED); }
    __atomic_add_fetch(&s_dmg.n_bg_ns, ps3_ft_now() - t0, __ATOMIC_RELAXED);
}

/* The twin pipeline of (P, topology, variant); NULL: none (yet) -- the draw goes the plain way. (drawpath) Asked of a
 * pipeline worker the first time (prepared ahead); bit 8: built here within the frame's budget, as before. */
static VkPipeline vk_dmg_twin(vk_eng_pipe* P, u32 topo_idx, u32 vk_idx)
{
    if (topo_idx >= VK_ENG_TOPOLOGIES || vk_idx > 7u || __atomic_load_n(&P->dm_state, __ATOMIC_ACQUIRE) < 0) return VK_NULL_HANDLE;
    VkPipeline* slotp = &P->variant_dm[topo_idx][vk_idx];
    const VkPipeline have = __atomic_load_n(slotp, __ATOMIC_ACQUIRE);
    if (have) return have;
    if (__atomic_load_n(&P->dm_fail[topo_idx], __ATOMIC_ACQUIRE) & (1u << vk_idx)) return VK_NULL_HANDLE;
    if (P->sblend || P->fbf_in || P->fbf_mask || (P->rs.depth_bounds && s_vk_dbounds_ok) || !P->dm_text ||
        ((s_dmg.on & 4) && !vk_dmg_depth_only(P)))
        { __atomic_store_n(&P->dm_state, (s8)-1, __ATOMIC_RELEASE); return VK_NULL_HANDLE; }
    if (!vk_dmg_init()) return VK_NULL_HANDLE;
    if (P->skin && ((s_dmg.on & 8) || !P->dm_fs_text || !vk_bls_init()))   /* (pc_draws) a skinned piece: only as a bindless twin */
        { __atomic_store_n(&P->dm_state, (s8)-1, __ATOMIC_RELEASE); return VK_NULL_HANDLE; }
    if (!(s_dmg.on & 8)) {   /* (drawpath) prepared ahead: a worker makes it; never here */
        const int a = vk_pa_dm_async(P, topo_idx, vk_idx);   /* 2 asked now, 1 asked before, 0 no workers */
        if (!a) s_dmg.n_noworker++; else if (a == 2) s_dmg.n_asked++;
        return VK_NULL_HANDLE;
    }
    if (s_dmg.build_frame != g_vk_frame_serial) { s_dmg.build_frame = g_vk_frame_serial; s_dmg.builds = 0; }
    if (s_dmg.builds >= s_dmg.budget) return VK_NULL_HANDLE;
    s_dmg.builds++;
    if (!P->dm_vs) P->dm_bl = -1;   /* (gfx2) built here (bit 8): plain twins */
    if (P->dm_bl == 1) return VK_NULL_HANDLE;   /* (a worker made bindless ones; this pipeline's other variants wait for it) */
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

/* (pc_draws) PS3_VK_TWIN_AHEAD: P's plain variant was just asked for the first time: its twin is asked for with it. Not
 * for passes without a depth test (one triangle over the screen: nothing to merge). Backend thread. */
static void vk_dmg_want(vk_eng_pipe* P, u32 t, u32 k)
{
    if (!vk_twin_ahead() || (vk_dmg_on() & 3) != 3 || (vk_dmg_on() & 8) || !P->rs.depth_test || P->skin || P->sblend || P->fbf_in || P->fbf_mask) return;
    (void)vk_dmg_twin(P, t, k);
}

static void vk_dmg_release(vk_eng_pipe* P)
{
    for (u32 t = 0; t < VK_ENG_TOPOLOGIES; t++)
        for (u32 k = 0; k < 8; k++)
            if (P->variant_dm[t][k] && !(P->pw_shared4 & (1ull << (t * 8u + k))))   /* (pc_draws) the prewarm's are its own */
                pvkDestroyPipeline(s_vk.device, P->variant_dm[t][k], NULL);
    if (P->dm_vs) pvkDestroyShaderModule(s_vk.device, P->dm_vs, NULL);
    if (P->dm_fs) pvkDestroyShaderModule(s_vk.device, P->dm_fs, NULL);   /* (gfx2) */
    free(P->dm_text);
    free(P->dm_fs_text);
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
    vk_bl_frame(s_dmg.frames + 1u);   /* (gfx2) [bindless] */
    if (++s_dmg.frames % 600u) return;
    if (s_dmg.on & 2)
        VK_LOG("[dmerge] 600 frames: indirect runs %.0f/frame holding %.0f appended draws/frame (%.2f draws a run),"
               " no room %llu\n", (double)s_dmg.n_runs / 600.0, (double)s_dmg.n_app / 600.0,
               s_dmg.n_runs ? (double)(s_dmg.n_runs + s_dmg.n_app) / (double)s_dmg.n_runs : 0.0,
               (unsigned long long)s_dmg.n_noroom);
    s_dmg.n_runs = s_dmg.n_app = 0;
    VK_LOG("[dmerge] 600 frames: twin draws %.0f/frame, set binds left out %.0f/frame (bound %.0f), twins built %llu,"
           " failed %llu, arena over a storage buffer's range %llu | prepared ahead (PS3_VK_TWIN_AHEAD): %llu from the prewarm,"
           " twin programs %llu from the shader cache, %llu translated\n",
           (double)s_dmg.n_draw / 600.0, (double)s_dmg.n_skip / 600.0, (double)s_dmg.n_bind / 600.0,
           (unsigned long long)s_dmg.n_built, (unsigned long long)s_dmg.n_fail, (unsigned long long)s_dmg.n_range,
           (unsigned long long)__atomic_load_n(&s_dmg.n_bg_pw, __ATOMIC_RELAXED), (unsigned long long)__atomic_load_n(&s_dm_spv[0], __ATOMIC_RELAXED),
           (unsigned long long)__atomic_load_n(&s_dm_spv[1], __ATOMIC_RELAXED));
    {   /* (drawpath) twins prepared ahead, set 1's ring, the executor's appends */
        const unsigned long long bn = __atomic_load_n(&s_dmg.n_bg_built, __ATOMIC_RELAXED),
                                 bf = __atomic_load_n(&s_dmg.n_bg_fail, __ATOMIC_RELAXED),
                                 bt = __atomic_load_n(&s_dmg.n_bg_ns, __ATOMIC_RELAXED);
        VK_LOG("[dmerge] twins asked of the pipeline workers %llu: built %llu, failed %llu (%.1f ms on the workers),"
               " no workers %llu | set 1 written %llu, no free set %llu | native executor (PS3_PC_DRAWRUN): appended"
               " %.0f/frame; not: no open run %.0f, state moved %.0f, other buffer %.0f, run full %.0f, constants %.0f,"
               " no room %.0f, no buffer %.0f\n",
               (unsigned long long)s_dmg.n_asked, bn, bf, (double)bt / 1e6, (unsigned long long)s_dmg.n_noworker,
               (unsigned long long)s_dmg.n_setw, (unsigned long long)s_dmg.n_noset, (double)s_dmg.n_xa / 600.0,
               (double)s_dmg.n_xr[0] / 600.0, (double)s_dmg.n_xr[1] / 600.0, (double)s_dmg.n_xr[2] / 600.0,
               (double)s_dmg.n_xr[3] / 600.0, (double)s_dmg.n_xr[4] / 600.0, (double)s_dmg.n_xr[5] / 600.0,
               (double)s_dmg.n_xr[6] / 600.0);
        s_dmg.n_xa = 0; memset(s_dmg.n_xr, 0, sizeof s_dmg.n_xr);
    }
    s_dmg.n_draw = s_dmg.n_skip = s_dmg.n_bind = 0;
}
