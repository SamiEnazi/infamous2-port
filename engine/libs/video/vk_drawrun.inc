/*
 * (drawpath, 2026-12-09) PS3_PC_DRAWRUN: rsx_draw_backend.draw_run_append -- the native executor's next draw of the
 * same material, appended to the open draw-merge run (PS3_PC_DMERGE bits 1+2, vk_dmerge.inc). Included by
 * rsx_vulkan_backend.c after vk_eng_draw_vbuf_ib_again.
 *
 * The frame's draws are ~9-15k of ~60-100 triangles (far shadow cascade 5-7k), and the draw thread pays each one the
 * same way: the executor's binds (constants range, fragment block compare, dynamic state), then the fast record
 * (vk_fd_check, arena reservation, constant windows, twin and set lookups, buffer binds) and two to three recorded
 * Vulkan commands (each a copy into the recording ring, then a driver call on the recording worker). On a PS3 the
 * same draw was ~10 FIFO words. With PS3_PC_DMERGE a run of draws that differ only by their vertex constants and
 * buffer offsets is already ONE indirect-count draw on the GPU: the run's commands sit in the uniform arena and its
 * count is a word the GPU reads when it executes. This entry takes such a draw in one step: the transform rows and
 * the viewport tail copied into a fresh window, one 20-byte command written, the count bumped. Nothing is recorded,
 * nothing goes through the recording ring, the driver never sees the draw.
 *
 * It draws exactly what vk_fd_record's twin path would: the same checks first (the fast-record token holds -- no
 * bind since the last recorded draw, same pass, same set table and arena; the run is that token's twin, open in this
 * command buffer with nothing recorded after it; set 0 and set 1 bound as the run wants; the fragment window the run
 * binds holds this draw's bytes; the vertex block has the token's shape; the buffers are the bound ones at offsets
 * a draw can name), then the window the fast record would reserve, the rows it would copy, and the command
 * vk_dmg_draw would append. Any check that fails returns 0 before anything is changed and the caller draws the
 * normal way (which may start the next run). Order is kept: an appended draw executes right after the run's earlier
 * draws and before anything recorded later, the same place it had in the stream.
 * Returns 1 when drawn.
 */
static int vk_eng_draw_run_append(void* user, const void* rows, u32 first, u32 count, const void* tail, u32 tail_bytes,
                                  u32 total_bytes, u32 gen, u32 vb, u32 vertex_count, u32 stride, u32 ib, u32 index_count)
{
    (void)user;
    if (s_dmg.on <= 0 || !(s_dmg.on & 2) || !s_vk_diic || s_fdb.on <= 0 || s_fdb.verify || s_mg.on > 0 || !rows || !index_count)
        { s_dmg.n_xr[0]++; return 0; }
    /* the run: open in this command buffer, nothing recorded since its last draw, room for one more */
    if (!s_dmg.r_open || s_dmg.r_cmd != s_vk.cmd || s_dmg.r_buf != s_batch.uarena.buf || s_dmg.r_ep != vk_dmg_epoch())
        { s_dmg.n_xr[0]++; return 0; }
    if (s_dmg.r_n >= s_dmg.r_max) { s_dmg.n_xr[3]++; return 0; }
    /* the fast-record token holds (no bind of any kind since the last recorded draw) and the run is its twin, bound
     * with its set and the current set 1 */
    VkDeviceSize ub = 0, lead = 0;
    int tex = 0;
    if (vk_fd_check(RSX_TOPOLOGY_TRIANGLES, stride, &ub, &lead, &tex) || tex) { s_dmg.n_xr[1]++; return 0; }
    const u32 sc = s_dmg.set_cur;
    if (!s_fdt.dm_pipe || s_ecs.pipe != s_fdt.dm_pipe || s_dmg.r_pipe != s_fdt.dm_pipe ||
        !s_dmg.b_valid || s_dmg.b_cmd != s_vk.cmd || s_dmg.b_set != s_fdt.set || s_dmg.b_dsb != s_vk_dsb_seq ||
        s_dmg.b_dgen != s_dset_gen || sc >= VK_DMG_SETS || s_dmg.b_set1 != s_dmg.set[sc] ||
        s_dmg.set_buf[sc] != s_batch.uarena.buf || s_dmg.set_ser[sc] != s_arena_ser)
        { s_dmg.n_xr[1]++; return 0; }
    /* the fragment window the run binds holds this draw's bytes: no fragment bind since that window was made (the same
     * version), and it is the run's dynamic offset */
    if (!vk_creuse_on() || !s_cm.ps_ok || !s_e2.ps_ver || s_cm.ps_ver != s_e2.ps_ver || s_cm.epoch != s_dset_gen ||
        s_cm.ubuf != s_batch.uarena.buf || (u32)s_cm.ps_abs != s_dmg.b_d1 || ub < s_g.ps_off ||
        s_cm.ps_len != (u32)(ub - s_g.ps_off))
        { s_dmg.n_xr[4]++; return 0; }
    /* the vertex block: the shape the token's draws bound (the same material's rows and tail) */
    if (!s_e2.vs_ranged || first != s_e2.vs_first || count != s_e2.vs_count || tail_bytes != s_e2.vs_tail_bytes ||
        tail_bytes > sizeof s_e2.vs_tail || total_bytes != s_e2.vs_bytes || total_bytes < tail_bytes ||
        total_bytes - tail_bytes != s_e2.vs_tail_off || (first + count) * 16u > total_bytes - tail_bytes)
        { s_dmg.n_xr[4]++; return 0; }
    /* the buffers: the bound ones, this draw's start a whole number of vertices / indices past them */
    VkBuffer b, ibb; VkDeviceSize o, io;
    if (!vk_vb_get(vb, (VkDeviceSize)vertex_count * stride, &b, &o) || !vk_vb_get(ib, (VkDeviceSize)index_count * 4u, &ibb, &io))
        { s_dmg.n_xr[6]++; return 0; }
    if (!vk_drawoff_on() || !stride || s_ecs.vb != b || o < s_ecs.vo || s_ecs.ib != ibb || io < s_ecs.io)
        { s_dmg.n_xr[2]++; return 0; }
    const VkDeviceSize dv = o - s_ecs.vo, di = io - s_ecs.io;
    if (dv % stride || dv / stride > 0x7FFFFFFFull || (di & 3u) || di / 4u > 0x7FFFFFFFull) { s_dmg.n_xr[2]++; return 0; }
    /* the window the fast record would reserve (vk_batch_reserve of ub - lead, vk_eng_cwin's base); vk_fd_check
     * found the room without a flush */
    const VkDeviceSize uc = (s_batch.ucur + s_batch.ualign - 1u) / s_batch.ualign * s_batch.ualign;
    VkDeviceSize base = uc - lead;
    if (uc < lead) { base = uc; if (base + ub > s_batch.uarena.size) { s_dmg.n_xr[5]++; return 0; } }
    if (uc + (ub - lead) > s_batch.uarena.size || (base & 15u) || !s_batch.uarena.ptr) { s_dmg.n_xr[5]++; return 0; }
    /* -- drawn from here -- */
    s_batch.ucur = uc + (ub - lead);
    if (uc < lead && s_batch.ucur < base + ub) s_batch.ucur = base + ub;
    u8* u = (u8*)s_batch.uarena.ptr + base;
    if (count) memcpy(u + (size_t)first * 16u, (const u8*)rows + (size_t)first * 16u, (size_t)count * 16u);
    if (tail_bytes) memcpy(u + (total_bytes - tail_bytes), tail, tail_bytes);
    /* what vs_constants_gen + bind_vs_constants_range leave for the next draw */
    s_e2.vs_gen = gen; s_e2.vs_gen_ok = 0; s_e2.vs_ranged = 2; s_e2.vs_rows = (const u8*)rows;
    if (tail_bytes) memcpy(s_e2.vs_tail, tail, tail_bytes);
    vk_hz_stamp_samples();                                    /* (small spoons 6), as the fast record */
    s_batch.merged++;
    /* vk_dmg_draw's append: VkDrawIndexedIndirectCommand { indexCount, instanceCount, firstIndex, vertexOffset,
     * firstInstance = the window's row (the twin reads its constants by instance index) } */
    u32* c = (u32*)(s_dmg.r_ptr + (size_t)s_dmg.r_n * 20u);
    c[0] = index_count; c[1] = 1u; c[2] = (u32)(di / 4u); c[3] = (u32)(int32_t)(dv / stride); c[4] = (u32)(base >> 4);
    s_dmg.r_n++;
    *(volatile u32*)(s_dmg.r_ptr + VK_DMG_RUN * 20u) = s_dmg.r_n;   /* the count the GPU reads */
    s_gp_verts += index_count;
    s_dmg.n_app++; s_dmg.n_draw++; s_dmg.n_xa++;
    s_dm.valid = 0;                                           /* the set-reuse memo, as the twin path leaves it */
    s_batch.draws++;
    return 1;
}
