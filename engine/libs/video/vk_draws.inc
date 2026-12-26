/*
 * (pc_draws, 2026-12-22) rsx_draw_backend.draw_batch: every draw of ONE material and dynamic state the executor
 * collected in a pass (pc_draws_exec.inc), recorded together. Included by rsx_vulkan_backend.c after vk_drawrun.inc.
 *
 * AS DATA (vk_dr_data): inside a pass that is open with these targets and this viewport, scissor, stencil reference and
 * polygon offset, a draw is bytes in the uniform arena -- nothing is bound, checked or recorded for it:
 *   - per batch the program's literals (its rows from RSX_BE_VSC_HI up), the viewport tail, the fragment constants
 *     (kept while they are the same) and the texture slots (kept per texture combination, vk_dr_slots);
 *   - per instance its object rows (~8 of 16 bytes; before, the whole range c[256] .. c[467] was copied for each draw,
 *     ~180 rows of which ~13 are read) and its 16-byte row 0 (vertex rows, fragment window, slots, viewport tail);
 *   - per mesh one 20-byte indirect command with instanceCount = its instances: their row 0s stand next to each other,
 *     so the instance index names them (vk_bindless_hlsl.h).
 * The commands go into an open indirect-count run. A run ends -- one more recorded command -- when the pipeline changes,
 * a mesh lies in another 64 MB buffer block, or something else was recorded since. The pipeline is the material's
 * bindless twin (vk_bindless.inc); no set is bound for a batch: sets 0 .. 2 stay from the run before.
 *
 * THE WHOLE WAY (bind_vs_constants_range + draw_vbuf_ib_again): the first draw of a pass or after a state change (it
 * begins the pass, computes viewport and scissor, takes barriers), and every draw of a material whose twin is not there
 * (no descriptor indexing, still being built, PS3_PC_DMERGE off): the same picture.
 * PS3_PC_DRAWS_DIRECT=0: no draw as data. [draws] line every 600 frames.
 *
 * SKINNED PIECES (PS3_PC_DRAWS_SKIN, default 1; 0 = one by one, as before). What was: per piece the vertex data copied into
 * the arena again (UVs and colours that never change), the vertex layout set, two sets and up to 16 buffers bound, one
 * command. What is: the same data path. The executor asks (vk_eng_skin_take) whether the skinning pipeline's bindless twin
 * is there, has the draw's row put into the skinning buffer as ever (32 bytes for a character with poses, vk_skin_pose.inc)
 * and hands over the row's number; its vertices are a buffer made once. An instance's rows then start with the constant row
 * VK_BL_SKIN_C = (its row there, its command's vertex offset x 4), so pieces that differ in their character only are
 * instances of one command. The whole way for such a piece is what drew it before: draw_raw_ib.
 */
#define VK_DR_MEMO 4096u
static struct { u64 n_batch, n_inst, n_cmd, n_ran, n_first, n_plain, n_runs, n_cont, n_ps, n_sl[3], n_stop[6], n_skin, n_skcmd, n_skfirst, frames; } s_vdr;
typedef char vk_dr_hi_check[VK_BL_VSC_HI == RSX_BE_VSC_HI ? 1 : -1];
static int s_vdr_on = -1;
static const u8* s_vdr_run;             /* the last run opened here (its commands) */

/* What the last draw recorded the whole way left recorded, and the inputs it came from: the same inputs in the same open
 * pass need nothing sent. */
static struct {
    int ok, have_vp, have_sc, clamp, pin;
    VkCommandBuffer cmd; VkFramebuffer fb; VkRenderPass rp;
    u32 nrt, rt[RSX_BE_MAX_COLOR_TARGETS], depth, idx;
    float vp[4], bc, bs; u32 sc[4], sref;
    VkViewport rvp; VkRect2D rsc; u32 rsref;
} s_vdt;
static void vk_dr_note(void)
{
    s_vdt.ok = 0;
    if (!(s_fdt.valid || s_vds.valid) || !s_batch.rp_open || !s_ecs.valid || s_eng_bound.nrt > RSX_BE_MAX_COLOR_TARGETS) return;
    s_vdt.cmd = s_vk.cmd; s_vdt.fb = s_batch.rp_fb; s_vdt.rp = s_batch.rp_rp;
    s_vdt.nrt = s_eng_bound.nrt; memcpy(s_vdt.rt, s_eng_bound.rt, sizeof(u32) * s_eng_bound.nrt); s_vdt.depth = s_eng_bound.depth;
    s_vdt.idx = s_fdt.valid ? s_fdt.vidx : s_vds.vidx;
    s_vdt.have_vp = s_e2.have_vp; s_vdt.have_sc = s_e2.have_sc; s_vdt.clamp = s_e2.depth_clamp; s_vdt.pin = s_wide.pin;
    memcpy(s_vdt.vp, s_e2.vp, sizeof s_vdt.vp); memcpy(s_vdt.sc, s_e2.sc, sizeof s_vdt.sc);
    s_vdt.sref = s_e2.stencil_ref; s_vdt.bc = s_e2.bias_const; s_vdt.bs = s_e2.bias_slope;
    s_vdt.rvp = s_ecs.vp; s_vdt.rsc = s_ecs.sc; s_vdt.rsref = s_ecs.sref;
    s_vdt.ok = 1;
}
static inline int vk_dr_state_held(void)
{
    return s_vdt.ok && s_batch.recording && s_batch.rp_open && s_ecs.valid && s_vdt.cmd == s_vk.cmd && s_vdt.fb == s_batch.rp_fb &&
           s_vdt.rp == s_batch.rp_rp && s_vdt.nrt == s_eng_bound.nrt && s_vdt.depth == s_eng_bound.depth &&
           !memcmp(s_vdt.rt, s_eng_bound.rt, sizeof(u32) * s_vdt.nrt) && s_vdt.have_vp == s_e2.have_vp && s_vdt.have_sc == s_e2.have_sc &&
           s_vdt.clamp == s_e2.depth_clamp && s_vdt.pin == s_wide.pin && !memcmp(s_vdt.vp, s_e2.vp, sizeof s_vdt.vp) &&
           !memcmp(s_vdt.sc, s_e2.sc, sizeof s_vdt.sc) && s_vdt.sref == s_e2.stencil_ref && s_vdt.bc == s_e2.bias_const &&
           s_vdt.bs == s_e2.bias_slope && !memcmp(&s_vdt.rvp, &s_ecs.vp, sizeof s_ecs.vp) && !memcmp(&s_vdt.rsc, &s_ecs.sc, sizeof s_ecs.sc) &&
           s_vdt.rsref == s_ecs.sref && (!(s_vdt.idx & 2u) || (s_ecs.bias_set && s_ecs.bc == s_e2.bias_const && s_ecs.bs == s_e2.bias_slope));
}

/* The slots row of the bound units: kept per texture combination (the executor's signature of handles and samplers, and
 * which units the program reads as cube / volume) with the slots themselves, so a new arena block costs one 64-byte copy.
 * It holds while none of its textures was released (s_eobj_sg) or has another view (its serial: a target remade at another
 * size keeps its handle) and no slot was given away. ~0u = none. */
typedef struct { u64 key; u32 obj_gen, sgen, aniso, frame, mask, surf; u32 sg[RSX_MAX_TEXTURES], ser[RSX_MAX_TEXTURES], word[RSX_MAX_TEXTURES];
                 VkImageView view[RSX_MAX_TEXTURES]; VkBuffer buf; u32 aser, dgen, row; } vk_dr_sl;
static vk_dr_sl* s_vdr_sl;
static u32 vk_dr_slots(u64 sig, const vk_eng_pipe* P, u32* surf)
{
    if (!s_vdr_sl && !(s_vdr_sl = (vk_dr_sl*)calloc(VK_DR_MEMO, sizeof *s_vdr_sl))) return ~0u;
    const u64 key = (sig ^ ((u64)P->cube_mask << 32 | P->vol_mask) * 0x9E3779B97F4A7C15ull) | 1u;
    vk_dr_sl* e = &s_vdr_sl[(key * 0xBF58476D1CE4E5B9ull) >> 52];
    const u32 aniso = (u32)vk_postfx_aniso();
    int ok = e->key == key && e->sgen == s_bl.sgen && e->aniso == aniso && e->mask == s_e2.tex_mask;
    if (ok && e->obj_gen != s_eobj_gen) {
        for (u32 m = e->mask; m && ok; m &= m - 1u) {
            const u32 u = (u32)__builtin_ctz(m), h = s_e2.tex[u] < VK_ENG_MAX_OBJ ? s_e2.tex[u] : 0u;
            ok = __atomic_load_n(&s_eobj_sg[h], __ATOMIC_ACQUIRE) == e->sg[u] &&
                 (!h || (vk_eng_sample_view(h) == e->view[u] && s_eobj[h].im.r5ser == e->ser[u]));
        }
        if (ok) e->obj_gen = s_eobj_gen;
    }
    if (!ok) {
        VkDescriptorImageInfo ii[RSX_MAX_TEXTURES], si[RSX_MAX_TEXTURES];
        VkWriteDescriptorSet w[2 * RSX_MAX_TEXTURES]; VkDescriptorImageInfo wi[2 * RSX_MAX_TEXTURES];
        u32 nw = 0, sf = 0, full = 0;
        e->key = 0;
        vk_eng_image_infos(ii, si);
        for (u32 u = 0; u < RSX_MAX_TEXTURES && !full; u++) {
            const u32 h = ((s_e2.tex_mask >> u) & 1u) && s_e2.tex[u] < VK_ENG_MAX_OBJ ? s_e2.tex[u] : 0u;
            vk_image* const im = (h && ii[u].imageView && ii[u].imageView == vk_eng_sample_view(h)) ? &s_eobj[h].im : NULL;
            if (im && !im->r5ser) { im->r5ser = s_r5ser_next++; if (!s_r5ser_next) s_r5ser_next = 1u; }
            if (h && s_eobj[h].kind != VK_ENG_TEXTURE) sf |= 1u << u;
            e->sg[u] = __atomic_load_n(&s_eobj_sg[h], __ATOMIC_ACQUIRE);
            e->view[u] = h ? vk_eng_sample_view(h) : VK_NULL_HANDLE; e->ser[u] = h ? s_eobj[h].im.r5ser : 0u;
            const u32 t = vk_bl_view_slot(ii[u].imageView, im ? im->r5ser : 0u, w, wi, &nw);
            const u32 s = t == ~0u ? ~0u : vk_bl_smp_slot(si[u].sampler, w, wi, &nw);
            full = t == ~0u || s == ~0u;
            e->word[u] = t | s << 16;
        }
        if (nw) pvkUpdateDescriptorSets(s_vk.device, nw, w, 0, NULL);
        if (full) return ~0u;
        e->key = key; e->obj_gen = s_eobj_gen; e->sgen = s_bl.sgen; e->aniso = aniso; e->mask = s_e2.tex_mask; e->surf = sf;
        e->frame = g_vk_frame_serial; e->buf = VK_NULL_HANDLE;
        s_vdr.n_sl[0]++;
    } else if (e->frame != g_vk_frame_serial) {            /* its views are in use this frame: not given away meanwhile */
        e->frame = g_vk_frame_serial;
        for (u32 u = 0; u < RSX_MAX_TEXTURES; u++) s_bl.tused[e->word[u] & 0xFFFFu] = g_vk_frame_serial;
    }
    if (e->buf != s_batch.uarena.buf || e->aser != s_arena_ser || e->dgen != s_dset_gen) {
        VkDeviceSize off;
        if (!vk_bl_take(16u * 4u, &off)) return ~0u;
        memcpy((u8*)s_batch.uarena.ptr + off, e->word, sizeof e->word);
        e->buf = s_batch.uarena.buf; e->aser = s_arena_ser; e->dgen = s_dset_gen; e->row = (u32)(off >> 4);
        s_vdr.n_sl[1]++;
    } else s_vdr.n_sl[2]++;
    *surf = e->surf;
    return e->row;
}

/* The draws of `b` from command *kp, instance *ip on, as data. 1 = done (all of them); 0 = nothing recorded: *why = 1 when
 * this material cannot go this way (no twin), 2 when a draw the whole way must set the state first. */
static int vk_dr_data(const rsx_be_batch* b, u32 k, u32 i, int* why)
{
    *why = 1;
    if (__builtin_expect(s_vdr_on < 0, 0)) {
        const char* e = getenv("PS3_PC_DRAWS_DIRECT"); s_vdr_on = !(e && *e == '0');
        fprintf(stderr, "[draws] a material's draws recorded as data, no bind between materials of one pipeline (PS3_PC_DRAWS_DIRECT): %s\n",
                s_vdr_on ? "on" : "off");
    }
    if (!s_vdr_on || !(vk_dmg_on() & 2) || !s_vk_diic || s_fdb.on <= 0 || s_fdb.verify || s_mg.on > 0 || s_nck_on > 0 || s_rtd.phase == 1 ||
        s_zeq.units != 0.0f || b->tail_bytes != 32u || b->total_bytes != 514u * 16u || !vk_drawoff_on() ||
        !s_e2.pipeline || s_e2.pipeline > VK_ENG_MAX_PIPE) { s_vdr.n_stop[0]++; return 0; }
    vk_eng_pipe* const P = &s_epipe[s_e2.pipeline - 1u];
    const u32 stride = b->cmd[k].stride;
    const rsx_be_skin* const sk = b->skin;
    if (!P->used || !stride || stride != P->stride || P->rt_count != s_eng_bound.nrt || !P->skin != !sk ||
        (sk && b->count && b->first <= VK_BL_SKIN_C)) { s_vdr.n_stop[0]++; return 0; }
    if (!vk_dr_state_held()) { *why = 2; s_vdr.n_stop[1]++; return 0; }
    const VkPipeline tw = vk_dmg_twin(P, (u32)RSX_TOPOLOGY_TRIANGLES - 1u, s_vdt.idx);
    if (!tw || __atomic_load_n(&P->dm_bl, __ATOMIC_ACQUIRE) != 1) { s_vdr.n_stop[2]++; return 0; }
    const u32 nrt = s_eng_bound.nrt;
    vk_eng_obj *zfit = NULL, *rt0 = NULL;
    const int mv = sk && s_pmv.on && P->rs.depth_write;     /* (pc/skin) these pieces go into the motion vectors as well */
    if (s_ms.n > 1u || mv) {                                /* [aa] as the body picks the pass */
        rt0 = vk_eng_get(s_eng_bound.rt[0], VK_ENG_COLOR);
        if (!rt0) { s_vdr.n_stop[0]++; return 0; }
        vk_eng_obj* const zo = vk_eng_get(s_eng_bound.depth, VK_ENG_DEPTH);
        zfit = (zo && zo->w >= rt0->w && zo->h >= rt0->h) ? zo : NULL;
        if (s_ms.n > 1u && (vk_ms_pass(P->fbf_in, nrt, zfit, rt0->w, rt0->h) > 1u) != ((s_vdt.idx & 4u) != 0)) { *why = 2; s_vdr.n_stop[1]++; return 0; }
    }
    const VkDescriptorSet s1 = vk_dmg_set1();
    if (!s1) { s_vdr.n_stop[3]++; return 0; }
    const int bound = s_bl.b_cmd == s_vk.cmd && s_bl.b_dsb == s_vk_dsb_seq && s_bl.b_set1 == s1;
    /* set 0: any of this generation (a bindless twin reads nothing of it) */
    const VkDescriptorSet s0 = s_fdt.set && s_fdt.dset_gen == s_dset_gen ? s_fdt.set : s_vds.set && s_vds.dset_gen == s_dset_gen ? s_vds.set : VK_NULL_HANDLE;
    if (!bound && !s0) { *why = 2; s_vdr.n_stop[1]++; return 0; }
    /* room for everything first: no flush in between */
    u32 left = 0;
    for (u32 q = k; q < b->ncmd; q++) left += b->cmd[q].ninst;
    left -= i;
    const u32 ncmd = b->ncmd - k, up = b->hi_count ? 512u - b->hi_first : 0u;
    /* a new run's room: the commands this pipeline still has, at most as many as runs lately took (doubled when one fills
     * up, halved when one ends mostly empty: the room is arena the frame does not get back) */
    static u32 cap = 64u;
    const u32 want = b->same_pipe > ncmd ? b->same_pipe : ncmd;
    /* an instance's own rows: the object's; before them, for a skinned piece, the row of its two words, at VK_BL_SKIN_C */
    const u32 lead = sk ? (b->count ? b->first - VK_BL_SKIN_C : 1u) : 0u, base0 = sk ? VK_BL_SKIN_C : b->first;
    const size_t ob = (size_t)b->count * 16u, rb = ob + (size_t)lead * 16u;
    if (s_batch.ucur + (VkDeviceSize)ncmd * (20u + 16u + 256u) + (VkDeviceSize)(up + 2u) * 16u + s_e2.ps_bytes + (VkDeviceSize)left * (rb + 16u) + 22528u >
        s_batch.uarena.size || !s_batch.uarena.ptr || (s_batch.uarena.size >> 4) > 0xFFFFFFFFull) { *why = 2; s_vdr.n_stop[4]++; return 0; }
    /* the textures: a unit that names a target of this pass, or one written before it without a barrier, needs a new pass */
    u32 surf = 0;
    const u32 sl_row = vk_dr_slots(b->tex_sig, P, &surf);
    if (sl_row == ~0u) { s_vdr.n_stop[5]++; return 0; }
    if (!s_batch.rp_open) { *why = 2; s_vdr.n_stop[1]++; return 0; }   /* a stand-in cube / volume was just made for a unit (vk_eng_dummy_view, once a session): its clear ended the pass */
    if (surf) {
        for (u32 m = surf; m; m &= m - 1u) {
            const u32 t = hz_surf(s_e2.tex[__builtin_ctz(m)]);
            int self = t == s_eng_bound.depth;
            for (u32 r = 0; r < nrt; r++) self |= t == s_eng_bound.rt[r];
            if (self) { s_vdr.n_stop[0]++; return 0; }
        }
        if (vk_hz_late(0)) { *why = 2; s_vdr.n_stop[1]++; return 0; }
    }

    vk_drs_touch_draw();                                    /* [drs] what the batch samples and draws into */
    u8* const base = (u8*)s_batch.uarena.ptr;
    /* the fragment constants: the window made from these bytes, while the arena block is the same */
    static struct { u32 ver, bytes, dgen, aser, row; VkBuffer buf; } ps;
    VkDeviceSize cur = (s_batch.ucur + 15u) & ~(VkDeviceSize)15u;
    if (!s_e2.ps_ver || ps.ver != s_e2.ps_ver || ps.bytes != s_e2.ps_bytes || ps.dgen != s_dset_gen || ps.aser != s_arena_ser || ps.buf != s_batch.uarena.buf) {
        memcpy(base + cur, s_batch.shadow + s_g.ps_off, s_e2.ps_bytes);
        ps.ver = s_e2.ps_ver; ps.bytes = s_e2.ps_bytes; ps.dgen = s_dset_gen; ps.aser = s_arena_ser; ps.buf = s_batch.uarena.buf; ps.row = (u32)(cur >> 4);
        cur = (cur + s_e2.ps_bytes + 15u) & ~(VkDeviceSize)15u;
        s_vdr.n_ps++;
    }
    /* the literals and the viewport tail, once: c[n] at tail - (512 - n), as in a whole block */
    if (b->hi_count) memcpy(base + cur, b->hi, (size_t)b->hi_count * 16u);
    cur += (VkDeviceSize)up * 16u;
    memcpy(base + cur, b->tail, 32u);
    const u32 tail_row = (u32)(cur >> 4);
    cur += 32u;
    s_batch.ucur = cur;

    if (!bound) { vk_bl_bind(s0, s1, 0, 0); s_dmg.b_valid = 0; }
    if (sk) { vk_bls_bind(); s_dmg.b_valid = 0; }
    s_dm.valid = 0;
    if (s_ecs.pipe != tw) {
        pvkCmdBindPipeline(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, tw); s_ecs.pipe = tw; s_ecs.vik = 0;
        /* (GitHub #216) PS3RECOMP_VK_BIAS_RESET holds here as well: a pipeline without polygon offset makes the depth bias
         * set before it invalid. Not noted, the next piece of a character drawn into the shadow map the body's way (one
         * picture in 64 each, NPS_RECHECK, and its first ones) got the batch pipeline's 0, met its own depth and had
         * stripes of shadow over face and clothes for that picture. */
        s_ecs.bias_set &= -(int)(((s_vdt.idx >> 1) & 1u) | (u32)(s_bias_reset == 0));   /* (no branch: one more here and the function loses its speed profile) */
    }
    if (s_dmg.r_open && s_dmg.r_cmd == s_vk.cmd && s_dmg.r_pipe == tw && s_dmg.r_buf == s_batch.uarena.buf && s_dmg.r_n < s_dmg.r_max &&
        s_dmg.r_ep == vk_dmg_epoch()) s_vdr.n_cont++;
    const u32 k0 = k;
    u32 drawn = 0;
    for (; k < b->ncmd; k++, i = 0) {
        const rsx_be_batch_cmd* const c = &b->cmd[k];
        const u32 ni = c->ninst - i;
        VkBuffer vb, ibb; VkDeviceSize o, io;
        if (!ni || !c->index_count || !vk_vb_get(c->vbuf, (VkDeviceSize)c->vertex_count * stride, &vb, &o) ||
            !vk_vb_get(c->ibuf, (VkDeviceSize)c->index_count * 4u, &ibb, &io)) continue;   /* as draw_vbuf_ib: not drawn */
        const u32 seq = (u32)(s_vcs[2] + s_vcs[3]);
        const int32_t vofs = vk_bind_vb_at(vb, o, stride, 1);
        const u32 first = vk_bind_ib_at(ibb, io, 1);
        if ((u32)(s_vcs[2] + s_vcs[3]) != seq || !(s_dmg.r_open && s_dmg.r_cmd == s_vk.cmd && s_dmg.r_pipe == tw &&
            s_dmg.r_buf == s_batch.uarena.buf && s_dmg.r_n < s_dmg.r_max && s_dmg.r_ep == vk_dmg_epoch())) {
            /* its commands: this batch's rest and the later batches of the pipeline; less when the arena is nearly full */
            if (s_vdr_run && s_vdr_run == s_dmg.r_ptr) {                                /* the one before, ours: how full it got */
                if (s_dmg.r_n >= s_dmg.r_max) { if (cap < 1024u && s_dmg.r_max == cap) cap *= 2u; }
                else if (s_dmg.r_n * 4u < s_dmg.r_max && cap > 16u) cap /= 2u;
            }
            const u32 rest = want - (k - k0);
            const u32 w = rest < cap ? rest : cap;
            const VkDeviceSize need = (VkDeviceSize)(b->ncmd - k) * (20u + 16u + 256u) + (VkDeviceSize)(left - drawn) * (rb + 16u) + 1024u;
            if (!vk_dmg_open_run(tw, s_batch.ucur + (VkDeviceSize)w * 20u + need < s_batch.uarena.size ? w : 1u)) break;   /* (cannot: room was checked) */
            s_vdr_run = s_dmg.r_ptr;
            s_vdr.n_runs++;
        }
        cur = (s_batch.ucur + 15u) & ~(VkDeviceSize)15u;
        if (cur + (VkDeviceSize)ni * (rb + 16u) > s_batch.uarena.size) { s_vdr.n_stop[4]++; break; }
        const u32 r0 = (u32)(cur >> 4);
        u32* w0 = (u32*)(base + cur);
        cur += (VkDeviceSize)ni * 16u;
        for (u32 q = 0; q < ni; q++, w0 += 4) {
            memcpy(base + cur + (rb - ob), b->pool + (size_t)b->row[c->inst0 + i + q] * 16u, ob);
            if (sk) { u32* const k2 = (u32*)(base + cur); k2[0] = sk[c->inst0 + i + q].row; k2[1] = (u32)vofs * 4u; k2[2] = 0u; k2[3] = 0u; }
            /* the program reads row dm_b + r for r in [first, first + count): modulo 2^32 the base may lie below 0 */
            w0[0] = (u32)(cur >> 4) - base0; w0[1] = ps.row; w0[2] = sl_row; w0[3] = tail_row;
            cur += rb;
        }
        if (mv && zfit) {
            const u32 keep = s_skb.row;
            for (u32 q = 0; q < ni; q++) {
                const rsx_be_skin* const s = &sk[c->inst0 + i + q];
                if (!s->id) continue;
                s_skb.row = s_pmv.row = s->row; s_pmv.id = s->id; memcpy(s_pmv.org, s->org, sizeof s_pmv.org);
                vk_pmv_note(ibb, io, c->index_count, s_eng_bound.depth, rt0->w, rt0->h);
            }
            s_skb.row = keep;
        }
        if (sk) { s_vdr.n_skin += ni; s_vdr.n_skcmd++; }
        s_batch.ucur = cur;
        u32* const cm = (u32*)(s_dmg.r_ptr + (size_t)s_dmg.r_n * 20u);
        cm[0] = c->index_count; cm[1] = ni; cm[2] = first; cm[3] = (u32)vofs; cm[4] = r0;
        s_dmg.r_n++; s_dmg.n_app++; s_vdr.n_cmd++;
        *(volatile u32*)s_dmg.r_cnt = s_dmg.r_n;            /* the count the GPU reads */
        s_gp_verts += (u64)c->index_count * ni;
        drawn += ni;
    }
    vk_hz_stamp_samples();
    s_batch.merged += drawn; s_batch.draws += drawn;
    s_dmg.n_draw += drawn; s_bl.n_draw += drawn; s_bl.n_app += drawn; s_vdr.n_ran += drawn;
    if (s_ms.n > 1u) { if (s_vdt.idx & 4u) s_ms.draw_ms += drawn; else { s_ms.draw_1x += drawn; vk_ms_note_1x(&P->rs, nrt, zfit, rt0->w, rt0->h); } }
    return 1;
}

/* one instance's rows at their places in a whole block, for the whole way: *first / *count the range they span (what lies
 * between the object's rows and the literals is not read by the program) */
static float s_vdr_rows[512][4];
static const u8* vk_dr_rows(const rsx_be_batch* b, u32 inst, u32* first, u32* count)
{
    memcpy(s_vdr_rows[b->first], b->pool + (size_t)b->row[inst] * 16u, (size_t)b->count * 16u);
    if (b->hi_count) memcpy(s_vdr_rows[b->hi_first], b->hi, (size_t)b->hi_count * 16u);
    const u32 f = b->count ? b->first : b->hi_first, e = b->hi_count ? b->hi_first + b->hi_count : b->first + b->count;
    *first = f; *count = e - f;
    return (const u8*)s_vdr_rows;
}
/* (pc_draws) rsx_draw_backend.skin_take */
static int vk_eng_skin_take(void* user, u32 pipeline, rsx_be_skin* out)
{
    (void)user;
    if (!out) {
        if (!pipeline || pipeline > VK_ENG_MAX_PIPE || s_bls.ready <= 0 || s_vdr_on == 0) return 0;
        const vk_eng_pipe* const P = &s_epipe[pipeline - 1u];
        if (!P->used || !P->skin || __atomic_load_n(&P->dm_state, __ATOMIC_ACQUIRE) < 0) return 0;
        for (u32 k = 0; k < 8u; k++) if (__atomic_load_n(&P->variant_dm[RSX_TOPOLOGY_TRIANGLES - 1u][k], __ATOMIC_ACQUIRE)) return 1;
        return 0;
    }
    memset(out, 0, sizeof *out);
    if (!s_skb.pending || !s_skb.inst) return 0;
    out->row = s_skb.row;
    if (s_pmv.cur && s_pmv.row == s_skb.row) { out->id = s_pmv.id; memcpy(out->org, s_pmv.org, sizeof out->org); }
    s_skb.pending = 0; s_pmv.cur = 0;
    s_skb.r_pal = ~0u;                                      /* a row of its own: not one a later set_skin may use again */
    return 1;
}
/* ... and back: what a skinned draw the whole way finds prepared */
static void vk_dr_skin_put(const rsx_be_skin* s)
{
    s_skb.row = s->row; s_skb.r_pal = ~0u; s_skb.pending = 1;
    s_pmv.cur = 0;
    if (s->id) { s_pmv.cur = 1; s_pmv.row = s->row; s_pmv.id = s->id; memcpy(s_pmv.org, s->org, sizeof s_pmv.org); }
}
static void vk_eng_draw_batch(void* user, const rsx_be_batch* b)
{
    int tries = 0, why = 0, drawn = 0;                      /* tries: as data again after a draw the whole way, twice at most */
    s_vdr.n_batch++;
    for (u32 k = 0; k < b->ncmd; k++) {
        const rsx_be_batch_cmd* c = &b->cmd[k];
        for (u32 i = 0; i < c->ninst; i++) {
            if (tries < 3) {
                const u64 ran = s_vdr.n_ran;
                if (vk_dr_data(b, k, i, &why)) { s_vdr.n_inst += s_vdr.n_ran - ran; return; }
                tries = why == 1 ? 3 : tries + 1;
            }
            u32 first, count;
            const u8* rows = vk_dr_rows(b, c->inst0 + i, &first, &count);
            s_vdr.n_inst++;
            if (b->skin) {
                const rsx_be_batch_raw* const r = &b->raw[k];
                s_e2.vs_gen_ok = 0;
                vk_eng_bind_vs_constants_range(user, rows, first, count, b->tail, b->tail_bytes, b->total_bytes);
                vk_dr_skin_put(&b->skin[c->inst0 + i]);
                vk_eng_draw_raw_ib(user, RSX_TOPOLOGY_TRIANGLES, r->attrs, r->nattr, r->data, r->bytes, c->vertex_count, c->ibuf, c->index_count);
                if (s_raw_ib_fail) {                        /* (no raw twin of this variant yet) its vertices as float4 */
                    vk_dr_skin_put(&b->skin[c->inst0 + i]);
                    vk_eng_draw_vbuf_ib(user, RSX_TOPOLOGY_TRIANGLES, c->vbuf, c->vertex_count, c->stride, c->ibuf, c->index_count);
                }
                vk_dr_note();
                s_vdr.n_skfirst++; s_vdr.n_first++; drawn = 1;
                continue;
            }
            /* no bindless twin: the plain twin's open run takes it as before (vk_drawrun.inc) */
            if (drawn && !s_fdt.dm_bl && vk_eng_draw_run_append(user, rows, first, count, b->tail, b->tail_bytes, b->total_bytes, 0u,
                                                                c->vbuf, c->vertex_count, c->stride, c->ibuf, c->index_count)) {
                s_e2.vs_ranged = 1;                         /* these rows are no generation's */
                s_vdr.n_plain++;
                continue;
            }
            s_e2.vs_gen_ok = 0;
            vk_eng_bind_vs_constants_range(user, rows, first, count, b->tail, b->tail_bytes, b->total_bytes);
            vk_eng_draw_vbuf_ib_again(user, RSX_TOPOLOGY_TRIANGLES, c->vbuf, c->vertex_count, c->stride, c->ibuf, c->index_count);
            vk_dr_note();
            s_vdr.n_first++; drawn = 1;
        }
    }
}
static void vk_dr_frame(void)
{
    if (++s_vdr.frames % 600u || !s_vdr.n_batch) return;
    const double f = 600.0;
    VK_LOG("[draws] 600 frames: %.0f batches/frame of one material holding %.0f draws: %.0f as data (%.0f commands in %.0f new runs, %.0f"
           " batches went on in the open one), %.0f recorded the whole way, %.0f appended to a plain twin's run | texture slots: %.1f found,"
           " %.0f copied, %.0f kept; fragment constants %.0f | not as data: off or not this pipeline %.0f, state first %.0f, no bindless twin"
           " %.0f, no set %.0f, no arena room %.0f, no slot %.0f\n",
           (double)s_vdr.n_batch / f, (double)s_vdr.n_inst / f, (double)s_vdr.n_ran / f, (double)s_vdr.n_cmd / f, (double)s_vdr.n_runs / f,
           (double)s_vdr.n_cont / f, (double)s_vdr.n_first / f, (double)s_vdr.n_plain / f, (double)s_vdr.n_sl[0] / f, (double)s_vdr.n_sl[1] / f,
           (double)s_vdr.n_sl[2] / f, (double)s_vdr.n_ps / f, (double)s_vdr.n_stop[0] / f, (double)s_vdr.n_stop[1] / f, (double)s_vdr.n_stop[2] / f,
           (double)s_vdr.n_stop[3] / f, (double)s_vdr.n_stop[4] / f, (double)s_vdr.n_stop[5] / f);
    if (s_bls.ready > 0)
        VK_LOG("[draws] characters' pieces, a frame (PS3_PC_DRAWS_SKIN): %.0f as data in %.0f commands, %.0f of a batch the whole way; set 3"
               " bound %.1f times\n", (double)s_vdr.n_skin / f, (double)s_vdr.n_skcmd / f, (double)s_vdr.n_skfirst / f, (double)s_bls.n_bind / f);
    s_bls.n_bind = 0;
    const u64 fr = s_vdr.frames; memset(&s_vdr, 0, sizeof s_vdr); s_vdr.frames = fr;
}
