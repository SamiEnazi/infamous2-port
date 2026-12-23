/*
 * (gfx2, 2026-12-19) PS3_VK_BINDLESS (default 1; 0 = off): BINDLESS DRAW TWINS. Included by rsx_vulkan_backend.c
 * before vk_dmerge.inc (which builds the twins, vk_dmg_build_bg, and calls vk_bl_init with its set 1 layout). The program texts: vk_bindless_hlsl.h (their layout of the per-draw rows is described there).
 *
 * Why: the draw twins (PS3_PC_DMERGE bit 1) read their vertex constants by instance index, so between two draws of
 * one pipeline nothing needed binding -- unless the textures or the fragment constants differed: set 0 was bound
 * again (crowd route, 2026-12-19: ~860 twin set binds a frame, ~750 of them for a texture change), and every bind
 * also ended the open indirect-count run. A bindless twin reads all of it through the instance index: no set is
 * bound between its draws, and draws of one pipeline with any textures and constants stay in one run.
 *
 * Set 2 holds every view and sampler a bindless draw may name, by slot: a view gets a slot the first time it is
 * named (keyed by the view handle and its image's serial -- vk_image.r5ser, the R5 rule: a dead view's handle given
 * to a new view never matches), a sampler likewise (samplers live until shutdown). A slot is rewritten only when no
 * frame of the last VK_FIF_MAX + 1 used it (UPDATE_AFTER_BIND + UPDATE_UNUSED_WHILE_PENDING + PARTIALLY_BOUND).
 * Per draw: row 0 (vertex window row, fragment window row, slots row, viewport tail row) in the uniform arena; the slots rows (4) once
 * per texture combination, memoised by its set 0 (s_fdt.set: a set is written once from exactly these views and
 * samplers) for the arena epoch.
 *
 * Needs Vulkan 1.2 (instance and device) and the device's descriptorBindingPartiallyBound,
 * descriptorBindingSampledImageUpdateAfterBind, descriptorBindingUpdateUnusedWhilePending,
 * shaderSampledImageArrayDynamicIndexing, update-after-bind limits of at least 1024 views and 256 samplers.
 * Without them (or without draw twins): the plain twins, as before. A program the rewrite does not know: that
 * pipeline's plain twin. No slot free / no arena room for a draw: that draw the token pipeline's way.
 * PS3_PC_GFX2_NANCHECK=1: each bindless draw's rows and slots are checked against the arena and the tables.
 * [bindless] line every 600 frames.
 */
#include "vk_bindless_hlsl.h"

#define VK_BL_NT_MAX 16384u
#define VK_BL_NS_MAX 2048u
#define VK_BL_MEMO 1024u
static struct {
    int on;                      /* -1 unread; 0 off; 1 wanted */
    int dev;                     /* the device has the features (set at device creation) */
    int ready;                   /* 0 untried, 1 ok, -1 failed */
    u32 nt, ns;                  /* the tables' sizes (the device's limits, at most the _MAX) */
    VkDescriptorSetLayout sl;
    VkPipelineLayout pl;         /* set 0: the guest layout, set 1: the draw twins' arena, set 2: sl */
    VkDescriptorPool pool;
    VkDescriptorSet set;
    /* views: slot -> (view, serial, last frame used); hash (view, serial) -> slot + 1, 0 empty, ~0 deleted */
    VkImageView tv[VK_BL_NT_MAX]; u32 tser[VK_BL_NT_MAX], tused[VK_BL_NT_MAX], tn, thand, tdel;
    u16 tpin[VK_BL_NT_MAX];      /* (city) the learned city materials that name the slot: not given away meanwhile */
    u32 th[2u * VK_BL_NT_MAX];
    /* samplers: slot -> sampler; hash sampler -> slot + 1 */
    VkSampler sv[VK_BL_NS_MAX]; u32 sn; int said_full;
    u32 sh[2u * VK_BL_NS_MAX];
    /* the slots rows by set 0, for the arena epoch */
    struct { VkDescriptorSet set; u32 dgen, r5g, aser, sgen; VkBuffer buf; u32 row, frame; u16 view[RSX_MAX_TEXTURES]; } memo[VK_BL_MEMO];
    u32 sgen;                    /* slots given away so far: a memoised slots row from before may name a given-away slot */
    /* the last row 0 written (the same draw rows again: the same row) */
    u32 r0_vs, r0_ps, r0_sl, r0_row, r0_dgen, r0_aser; VkBuffer r0_buf;
    /* what was bound last: sets 0..2 with pl into this command buffer */
    VkCommandBuffer b_cmd; u32 b_dsb; VkDescriptorSet b_set1;
    /* the run's slots row (vk_drawrun.inc appends): the set it was made for */
    VkDescriptorSet last_set; u32 last_row, last_dgen, last_aser; VkBuffer last_buf;
    u64 n_draw, n_bind, n_memo_hit, n_memo_miss, n_tnew, n_tevict, n_snew, n_full, n_noroom, n_row_same, n_app;
    volatile u64 n_built, n_fail;
    struct { const char* volatile why; volatile u32 n; } refused[12];   /* (pc-city) n_fail by reason (string literals) */
    u64 n_nck;
} s_bl = { .on = -1 };

static int vk_bl_want(void)
{
    if (__builtin_expect(s_bl.on < 0, 0)) {
        const char* e = getenv("PS3_VK_BINDLESS");
        s_bl.on = !(e && *e == '0');
    }
    return s_bl.on;
}
/* (pc-city) why a pipeline got no bindless twin, counted for the [bindless] line (pipeline workers) */
static void vk_bl_refused(const char* why)
{
    if (!why) why = "module";
    for (u32 i = 0; i < 12u; i++) {
        const char* have = __atomic_load_n(&s_bl.refused[i].why, __ATOMIC_ACQUIRE);
        if (!have && __atomic_compare_exchange_n(&s_bl.refused[i].why, &have, why, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) have = why;
        if (have && !strcmp(have, why)) { __atomic_add_fetch(&s_bl.refused[i].n, 1u, __ATOMIC_RELAXED); return; }
    }
}
static VkPipelineLayout vk_bl_layout(void) { return s_bl.pl; }

/* (device creation) the update-after-bind limits: the tables' sizes; 0 = too small */
static int vk_bl_limits(const VkPhysicalDeviceDescriptorIndexingProperties* p)
{
    u32 nt = VK_BL_NT_MAX, ns = VK_BL_NS_MAX;
    if (p->maxPerStageDescriptorUpdateAfterBindSampledImages < nt) nt = p->maxPerStageDescriptorUpdateAfterBindSampledImages;
    if (p->maxDescriptorSetUpdateAfterBindSampledImages < nt) nt = p->maxDescriptorSetUpdateAfterBindSampledImages;
    if (p->maxPerStageDescriptorUpdateAfterBindSamplers < ns) ns = p->maxPerStageDescriptorUpdateAfterBindSamplers;
    if (p->maxDescriptorSetUpdateAfterBindSamplers < ns) ns = p->maxDescriptorSetUpdateAfterBindSamplers;
    if (p->maxPerStageUpdateAfterBindResources < nt + ns + 64u) {
        const u32 r = p->maxPerStageUpdateAfterBindResources > 64u ? p->maxPerStageUpdateAfterBindResources - 64u : 0u;
        if (nt + ns > r) { ns = ns < r / 8u ? ns : r / 8u; nt = r > ns ? r - ns : 0u; }
    }
    if (p->maxUpdateAfterBindDescriptorsInAllPools < nt + ns) return 0;
    if (nt < 1024u || ns < 256u) return 0;
    if (nt > VK_BL_NT_MAX) nt = VK_BL_NT_MAX;
    if (ns > VK_BL_NS_MAX) ns = VK_BL_NS_MAX;
    s_bl.nt = nt; s_bl.ns = ns;
    return 1;
}

/* After the draw twins' layout (vk_dmg_init, its set 1 layout): set 2, its pool and set, the bindless pipeline layout. */
static int vk_bl_init(VkDescriptorSetLayout set1)
{
    if (s_bl.ready) return s_bl.ready > 0;
    s_bl.ready = -1;
    if (!vk_bl_want() || !s_bl.dev || !s_g.set_layout || !set1) return 0;
    const VkShaderStageFlags fs = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutBinding b[2] = {
        { VK_BL_VIEW_BINDING, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, s_bl.nt, fs, NULL },
        { VK_BL_SMP_BINDING, VK_DESCRIPTOR_TYPE_SAMPLER, s_bl.ns, fs, NULL },
    };
    const VkDescriptorBindingFlags bf = VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |
                                        VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
    const VkDescriptorBindingFlags bfs[2] = { bf, bf };
    VkDescriptorSetLayoutBindingFlagsCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
                                                        .bindingCount = 2, .pBindingFlags = bfs };
    VkDescriptorSetLayoutCreateInfo lci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .pNext = &fci,
                                            .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT,
                                            .bindingCount = 2, .pBindings = b };
    if (pvkCreateDescriptorSetLayout(s_vk.device, &lci, NULL, &s_bl.sl) != VK_SUCCESS) { VK_LOG("[bindless] set layout refused: off\n"); return 0; }
    const VkDescriptorSetLayout sets[3] = { s_g.set_layout, set1, s_bl.sl };
    VkPipelineLayoutCreateInfo plci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 3, .pSetLayouts = sets };
    if (pvkCreatePipelineLayout(s_vk.device, &plci, NULL, &s_bl.pl) != VK_SUCCESS) { VK_LOG("[bindless] pipeline layout refused: off\n"); return 0; }
    VkDescriptorPoolSize ps[2] = { { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, s_bl.nt }, { VK_DESCRIPTOR_TYPE_SAMPLER, s_bl.ns } };
    VkDescriptorPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                       .flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT,
                                       .maxSets = 1, .poolSizeCount = 2, .pPoolSizes = ps };
    if (pvkCreateDescriptorPool(s_vk.device, &pci, NULL, &s_bl.pool) != VK_SUCCESS) { VK_LOG("[bindless] pool refused: off\n"); return 0; }
    VkDescriptorSetAllocateInfo dai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = s_bl.pool,
                                        .descriptorSetCount = 1, .pSetLayouts = &s_bl.sl };
    if (pvkAllocateDescriptorSets(s_vk.device, &dai, &s_bl.set) != VK_SUCCESS) { VK_LOG("[bindless] set refused: off\n"); return 0; }
    s_bl.ready = 1;
    VK_LOG("[bindless] draw twins read textures, samplers and constants by instance (PS3_VK_BINDLESS): %u views, %u samplers\n",
           s_bl.nt, s_bl.ns);
    return 1;
}
/* the bindless twins may be built (a worker asks before it builds one) */
static int vk_bl_usable(void) { return __atomic_load_n(&s_bl.ready, __ATOMIC_ACQUIRE) > 0; }

/* (pc_draws) PS3_PC_DRAWS_SKIN: a SKINNED piece's bindless twin (vk_bindless_hlsl.h): the same three sets, and set 3 = the
 * skinning buffer (s_skb.set, which a skinning twin has as set 1). The layouts agree in sets 0 .. 2, so what is bound
 * there serves both kinds. Made on the backend's thread before a worker needs it. */
static struct { int on, ready; VkPipelineLayout pl; VkCommandBuffer b_cmd; u32 b_dsb; u64 n_bind; } s_bls = { .on = -1 };
static int vk_bls_want(void)
{
    if (__builtin_expect(s_bls.on < 0, 0)) { const char* e = getenv("PS3_PC_DRAWS_SKIN"); s_bls.on = !(e && *e == '0'); }
    return s_bls.on;
}
static VkPipelineLayout vk_bls_layout(void) { return s_bls.pl; }
static int vk_bls_init(void)
{
    if (s_bls.ready) return s_bls.ready > 0;
    if (!vk_bls_want() || s_skb.state <= 0 || !s_skb.inst || !vk_bl_usable()) return 0;
    s_bls.ready = -1;
    const VkDescriptorSetLayout sets[4] = { s_g.set_layout, vk_dmg_sl(), s_bl.sl, s_skb.sl };
    VkPipelineLayoutCreateInfo plci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 4, .pSetLayouts = sets };
    if (pvkCreatePipelineLayout(s_vk.device, &plci, NULL, &s_bls.pl) != VK_SUCCESS) { VK_LOG("[bindless] skinned pieces: pipeline layout refused: off\n"); return 0; }
    s_bls.ready = 1;
    VK_LOG("[bindless] skinned pieces too: the skinning buffer as set 3 (PS3_PC_DRAWS_SKIN)\n");
    return 1;
}
/* set 3 for a skinned run, after sets 0 .. 2 (which it leaves alone) */
static void vk_bls_bind(void)
{
    if (s_bls.b_cmd == s_vk.cmd && s_bls.b_dsb == s_vk_dsb_seq) return;
    const int held = s_bl.b_cmd == s_vk.cmd && s_bl.b_dsb == s_vk_dsb_seq;
    pvkCmdBindDescriptorSets(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_bls.pl, VK_BL_SKIN_SET, 1, &s_skb.set, 0, NULL);
    if (held) s_bl.b_dsb = s_vk_dsb_seq;
    s_bls.b_cmd = s_vk.cmd; s_bls.b_dsb = s_vk_dsb_seq;
    s_bls.n_bind++;
}

static inline u32 vk_bl_hash(u64 a, u32 b, u32 mask)
{
    u64 h = (a ^ ((u64)b << 32 | b)) * 0x9E3779B97F4A7C15ull;
    return (u32)(h >> 40) & mask;
}
/* a view's slot (new: written into set 2); ~0u: the table is full of slots still in use */
static u32 vk_bl_view_slot(VkImageView v, u32 ser, VkWriteDescriptorSet* w, VkDescriptorImageInfo* ii, u32* nw)
{
    const u32 mask = 2u * VK_BL_NT_MAX - 1u, now = g_vk_frame_serial;
    u32 i = vk_bl_hash((u64)(uintptr_t)v, ser, mask), del = ~0u;
    for (u32 probe = 0; probe <= mask; probe++, i = (i + 1u) & mask) {
        const u32 e = s_bl.th[i];
        if (!e) break;
        if (e == ~0u) { if (del == ~0u) del = i; continue; }
        if (s_bl.tv[e - 1u] == v && s_bl.tser[e - 1u] == ser) { s_bl.tused[e - 1u] = now; return e - 1u; }
    }
    if (del == ~0u) del = i;
    u32 slot;
    if (s_bl.tn < s_bl.nt) slot = s_bl.tn++;
    else {   /* the clock: a slot no frame of the last VK_FIF_MAX + 1 used */
        slot = ~0u;
        for (u32 k = 0; k < 512u; k++) {
            const u32 c = s_bl.thand; s_bl.thand = (s_bl.thand + 1u) % s_bl.nt;
            if (!s_bl.tpin[c] && s_bl.tused[c] + VK_FIF_MAX + 1u < now) { slot = c; break; }
        }
        if (slot == ~0u) { s_bl.n_full++; return ~0u; }
        /* its old key out of the hash */
        u32 j = vk_bl_hash((u64)(uintptr_t)s_bl.tv[slot], s_bl.tser[slot], mask);
        for (u32 probe = 0; probe <= mask && s_bl.th[j]; probe++, j = (j + 1u) & mask)
            if (s_bl.th[j] == slot + 1u) { s_bl.th[j] = ~0u; s_bl.tdel++; break; }
        s_bl.n_tevict++; s_bl.sgen++;
        if (s_bl.tdel > VK_BL_NT_MAX / 2u) {   /* too many deleted marks: the hash again from the slots */
            memset(s_bl.th, 0, sizeof s_bl.th); s_bl.tdel = 0;
            for (u32 t = 0; t < s_bl.tn; t++) {
                if (t == slot) continue;
                u32 q = vk_bl_hash((u64)(uintptr_t)s_bl.tv[t], s_bl.tser[t], mask);
                while (s_bl.th[q]) q = (q + 1u) & mask;
                s_bl.th[q] = t + 1u;
            }
            del = vk_bl_hash((u64)(uintptr_t)v, ser, mask);
            while (s_bl.th[del]) del = (del + 1u) & mask;
        }
    }
    s_bl.tv[slot] = v; s_bl.tser[slot] = ser; s_bl.tused[slot] = now;
    if (s_bl.th[del] == ~0u) s_bl.tdel--;
    s_bl.th[del] = slot + 1u;
    ii[*nw] = (VkDescriptorImageInfo){ VK_NULL_HANDLE, v, VK_IMAGE_LAYOUT_GENERAL };
    w[*nw] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s_bl.set,
                                     .dstBinding = VK_BL_VIEW_BINDING, .dstArrayElement = slot, .descriptorCount = 1,
                                     .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = &ii[*nw] };
    (*nw)++;
    s_bl.n_tnew++;
    return slot;
}
/* a sampler's slot (samplers live until shutdown: never given back); ~0u: full */
static u32 vk_bl_smp_slot(VkSampler smp, VkWriteDescriptorSet* w, VkDescriptorImageInfo* ii, u32* nw)
{
    const u32 mask = 2u * VK_BL_NS_MAX - 1u;
    u32 i = vk_bl_hash((u64)(uintptr_t)smp, 0u, mask);
    for (u32 probe = 0; probe <= mask; probe++, i = (i + 1u) & mask) {
        const u32 e = s_bl.sh[i];
        if (!e) break;
        if (s_bl.sv[e - 1u] == smp) return e - 1u;
    }
    if (s_bl.sn >= s_bl.ns || s_bl.sh[i]) {
        if (s_bl.sn >= s_bl.ns && !s_bl.said_full) { s_bl.said_full = 1; VK_LOG("[bindless] all %u places for samplers are taken: draws with a new one go one by one from here on\n", s_bl.ns); }
        s_bl.n_full++; return ~0u;
    }
    const u32 slot = s_bl.sn++;
    s_bl.sv[slot] = smp; s_bl.sh[i] = slot + 1u;
    ii[*nw] = (VkDescriptorImageInfo){ smp, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED };
    w[*nw] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s_bl.set,
                                     .dstBinding = VK_BL_SMP_BINDING, .dstArrayElement = slot, .descriptorCount = 1,
                                     .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER, .pImageInfo = &ii[*nw] };
    (*nw)++;
    s_bl.n_snew++;
    return slot;
}

/* 16-byte rows at the uniform arena's head (no flush); 0 = no room */
static int vk_bl_take(VkDeviceSize bytes, VkDeviceSize* off)
{
    const VkDeviceSize u = (s_batch.ucur + 15u) & ~(VkDeviceSize)15u;
    if (!s_batch.uarena.buf || !s_batch.uarena.ptr || u + bytes > s_batch.uarena.size || ((u + bytes) >> 4) > 0xFFFFFFFFull) return 0;
    s_batch.ucur = u + bytes; *off = u;
    return 1;
}
static void vk_eng_image_infos(VkDescriptorImageInfo ii[RSX_MAX_TEXTURES], VkDescriptorImageInfo si[RSX_MAX_TEXTURES]);
static VkImageView vk_eng_sample_view(u32 handle);
/* The slots rows of the current units (set 0 = `set`, just found from them): memoised for the arena epoch; ~0u = none */
static u32 vk_bl_slots_row(VkDescriptorSet set)
{
    const u32 r5g = s_r5_mode > 0 ? s_r5s[s_fif_cur].gen : 0u;
    const u32 mi = (u32)(((u64)(uintptr_t)set * 0x9E3779B97F4A7C15ull) >> 54) & (VK_BL_MEMO - 1u);
    if (s_bl.memo[mi].set == set && s_bl.memo[mi].dgen == s_dset_gen && s_bl.memo[mi].r5g == r5g &&
        s_bl.memo[mi].buf == s_batch.uarena.buf && s_bl.memo[mi].aser == s_arena_ser && s_bl.memo[mi].sgen == s_bl.sgen) {
        s_bl.n_memo_hit++;
        if (s_bl.memo[mi].frame != g_vk_frame_serial) {   /* its views are in use this frame: not given away meanwhile */
            s_bl.memo[mi].frame = g_vk_frame_serial;
            for (u32 u = 0; u < RSX_MAX_TEXTURES; u++) s_bl.tused[s_bl.memo[mi].view[u]] = g_vk_frame_serial;   /* (a CPU copy: the arena is write-combined) */
        }
        return s_bl.memo[mi].row;
    }
    s_bl.n_memo_miss++;
    VkDescriptorImageInfo ii[RSX_MAX_TEXTURES], si[RSX_MAX_TEXTURES];
    vk_eng_image_infos(ii, si);
    VkWriteDescriptorSet w[2 * RSX_MAX_TEXTURES];
    VkDescriptorImageInfo wi[2 * RSX_MAX_TEXTURES];
    u32 nw = 0, word[RSX_MAX_TEXTURES];
    for (u32 u = 0; u < RSX_MAX_TEXTURES; u++) {
        /* the view's image serial (the R5 rule): 0 for a stand-in view, which is never destroyed */
        const u32 hh = ((s_e2.tex_mask >> u) & 1u) ? s_e2.tex[u] : 0u;
        vk_image* const im = (hh && hh < VK_ENG_MAX_OBJ && ii[u].imageView && ii[u].imageView == vk_eng_sample_view(hh))
                           ? &s_eobj[hh].im : NULL;
        if (im && !im->r5ser) { im->r5ser = s_r5ser_next++; if (!s_r5ser_next) s_r5ser_next = 1u; }
        const u32 t = vk_bl_view_slot(ii[u].imageView, im ? im->r5ser : 0u, w, wi, &nw);
        const u32 s = t == ~0u ? ~0u : vk_bl_smp_slot(si[u].sampler, w, wi, &nw);
        if (t == ~0u || s == ~0u) { if (nw) pvkUpdateDescriptorSets(s_vk.device, nw, w, 0, NULL); return ~0u; }
        word[u] = t | s << 16;
    }
    if (nw) pvkUpdateDescriptorSets(s_vk.device, nw, w, 0, NULL);
    VkDeviceSize off;
    if (!vk_bl_take(16u * 4u, &off)) { s_bl.n_noroom++; return ~0u; }
    memcpy((u8*)s_batch.uarena.ptr + off, word, sizeof word);
    s_bl.memo[mi].set = set; s_bl.memo[mi].dgen = s_dset_gen; s_bl.memo[mi].r5g = r5g;
    s_bl.memo[mi].buf = s_batch.uarena.buf; s_bl.memo[mi].aser = s_arena_ser; s_bl.memo[mi].row = (u32)(off >> 4);
    s_bl.memo[mi].frame = g_vk_frame_serial; s_bl.memo[mi].sgen = s_bl.sgen;
    for (u32 u = 0; u < RSX_MAX_TEXTURES; u++) s_bl.memo[mi].view[u] = (u16)(word[u] & 0xFFFFu);
    return (u32)(off >> 4);
}
static int s_bl_nck = -1;
static void vk_bl_nancheck(u32 r0, u32 vs_row, u32 ps_row, u32 sl_row)
{
    const VkDeviceSize rows = s_batch.uarena.size >> 4;
    const u32* wd = (const u32*)((const u8*)s_batch.uarena.ptr + (VkDeviceSize)sl_row * 16u);
    int bad = (VkDeviceSize)r0 >= rows || (VkDeviceSize)vs_row * 16u + s_e2.vs_bytes > s_batch.uarena.size ||
              (VkDeviceSize)ps_row * 16u + s_e2.ps_bytes > s_batch.uarena.size || (VkDeviceSize)sl_row + 4u > rows;
    for (u32 u = 0; u < RSX_MAX_TEXTURES && !bad; u++) bad = (wd[u] & 0xFFFFu) >= s_bl.nt || (wd[u] >> 16) >= s_bl.ns;
    if (bad && s_bl.n_nck++ < 16u)
        VK_LOG("[nancheck] bindless draw: row 0 %u, vertex row %u, fragment row %u, slots row %u outside the arena (%llu rows)"
               " or a slot past the tables\n", r0, vs_row, ps_row, sl_row, (unsigned long long)rows);
}
/* A bindless twin draw's row 0 (vertex window, fragment window, slots); ~0u = none (the draw goes another way) */
static u32 vk_bl_row0(VkDescriptorSet set0, VkDeviceSize ubase, VkDeviceSize ps_dyn)
{
    if ((ubase & 15u) || (ps_dyn & 15u)) return ~0u;
    const u32 sl = vk_bl_slots_row(set0);
    if (sl == ~0u) return ~0u;
    const u32 vs_row = (u32)(ubase >> 4), ps_row = (u32)(ps_dyn >> 4);
    s_bl.last_set = set0; s_bl.last_row = sl; s_bl.last_dgen = s_dset_gen; s_bl.last_buf = s_batch.uarena.buf; s_bl.last_aser = s_arena_ser;
    if (s_bl.r0_vs == vs_row && s_bl.r0_ps == ps_row && s_bl.r0_sl == sl && s_bl.r0_dgen == s_dset_gen &&
        s_bl.r0_buf == s_batch.uarena.buf && s_bl.r0_aser == s_arena_ser) { s_bl.n_row_same++; return s_bl.r0_row; }
    VkDeviceSize off;
    if (!vk_bl_take(16u, &off)) { s_bl.n_noroom++; return ~0u; }
    u32* r = (u32*)((u8*)s_batch.uarena.ptr + off);
    r[0] = vs_row; r[1] = ps_row; r[2] = sl; r[3] = vs_row + 512u;   /* (pc_draws) the viewport tail's row (vk_draws.inc: one for a batch) */
    s_bl.r0_vs = vs_row; s_bl.r0_ps = ps_row; s_bl.r0_sl = sl; s_bl.r0_row = (u32)(off >> 4);
    s_bl.r0_dgen = s_dset_gen; s_bl.r0_buf = s_batch.uarena.buf; s_bl.r0_aser = s_arena_ser;
    if (__builtin_expect(s_bl_nck < 0, 0)) { const char* e = getenv("PS3_PC_GFX2_NANCHECK"); s_bl_nck = e && *e == '1'; }
    if (s_bl_nck) vk_bl_nancheck(s_bl.r0_row, vs_row, ps_row, sl);
    return s_bl.r0_row;
}
/* Sets 0..2 for a bindless twin draw: only when this command buffer has had another bind since ours (set 0's
 * offsets do not matter to a bindless twin: it reads no uniform buffer) */
static void vk_bl_bind(VkDescriptorSet set0, VkDescriptorSet set1, VkDeviceSize ubase, VkDeviceSize ps_dyn)
{
    if (s_bl.b_cmd == s_vk.cmd && s_bl.b_dsb == s_vk_dsb_seq && s_bl.b_set1 == set1) return;
    const VkDescriptorSet three[3] = { set0, set1, s_bl.set };
    const u32 dyn[2] = { (u32)ubase, (u32)ps_dyn };
    pvkCmdBindDescriptorSets(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_bl.pl, 0, 3, three, 2, dyn);
    s_bl.b_cmd = s_vk.cmd; s_bl.b_dsb = s_vk_dsb_seq; s_bl.b_set1 = set1;
    s_bl.n_bind++;
}
static void vk_bl_frame(u32 frames)
{
    if (s_bl.ready <= 0 || frames % 600u) return;
    const double f = 600.0;
    VK_LOG("[bindless] 600 frames: draws %.0f/frame (appended %.0f), set binds %.0f/frame, row 0 again %.0f | slots rows"
           " %.0f new / %.0f memo | views: %u slots used, %llu new, %llu given again; samplers %u; full %llu, no arena room"
           " %llu | twins built %llu, refused %llu\n",
           (double)s_bl.n_draw / f, (double)s_bl.n_app / f, (double)s_bl.n_bind / f, (double)s_bl.n_row_same / f,
           (double)s_bl.n_memo_miss / f, (double)s_bl.n_memo_hit / f, s_bl.tn, (unsigned long long)s_bl.n_tnew,
           (unsigned long long)s_bl.n_tevict, s_bl.sn, (unsigned long long)s_bl.n_full, (unsigned long long)s_bl.n_noroom,
           (unsigned long long)__atomic_load_n(&s_bl.n_built, __ATOMIC_RELAXED),
           (unsigned long long)__atomic_load_n(&s_bl.n_fail, __ATOMIC_RELAXED));
    char why[512]; int k = 0;
    for (u32 i = 0; i < 12u && s_bl.refused[i].why && k < (int)sizeof why - 96; i++)
        k += snprintf(why + k, sizeof why - (size_t)k, "%s%s %u", k ? ", " : "", s_bl.refused[i].why, s_bl.refused[i].n);
    if (k) VK_LOG("[bindless] refused because: %s\n", why);
    s_bl.n_draw = s_bl.n_app = s_bl.n_bind = s_bl.n_row_same = s_bl.n_memo_miss = s_bl.n_memo_hit = 0;
}
