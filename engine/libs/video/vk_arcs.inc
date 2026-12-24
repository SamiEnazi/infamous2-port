/* vk_arcs.inc -- lightning arcs made by the GPU (pc/arcs; PS3_PC_ARCS, default 1; records: pc_arcs.h).
 *
 * The CPU copies an arc node's record (80 bytes per arc) into the frame's buffer and draws from vertices that do not exist
 * yet; a compute pass at the FRONT of the same command buffer writes them. That pass is recorded when the command buffer
 * is begun, as one indirect dispatch whose counts and jobs live in host memory and are filled in while the frame's draws
 * are recorded: a submission sees every host write made before it. So arcs cost no pass break, no extra submission and one
 * barrier per command buffer, whatever their number.
 *
 *   in[slot]   rows of 4 floats: VK_ARC_CHUNKS rows of counts (VkDispatchIndirectCommand, arcs), the jobs, the records
 *   out[slot]  the vertices, float4 per pipeline slot: what the pipelines read from any other vertex buffer
 *   idx        the triangle lists of VK_ARC_MAX arcs / branches, made once
 *
 * The pass is only in command buffers while there are arcs (VK_ARC_LINGER frames after the last): a frame without them has
 * nothing of this. The first frame's arcs, and what does not fit the buffers, are made by the CPU from the same records
 * (pc_arcs_eval); a buffer that was too small grows when its frame is complete.
 *
 * Included by rsx_vulkan_backend.c in front of the engine backend's table, and by tests/test_pc_arcs.c (VK_ARC_TEST). */
#include "pc_arcs.h"
#include "vulkan/rsx_vk_arcs_glsl.h"

#define VK_ARC_CHUNKS 64u                    /* command buffers of one frame that can carry the pass */
#define VK_ARC_LINGER 600u                   /* frames */
#define VK_ARC_RECENT 16u
#define VK_ARC_STRIP  8192u                  /* points of trails in one draw */

static PFN_vkCreateComputePipelines s_arc_ccp;
static PFN_vkCmdDispatchIndirect    s_arc_dispatch;

static struct {
    int                   state;             /* 0 not tried, 1 ready, -1 not here */
    VkDescriptorSetLayout dsl;
    VkPipelineLayout      lay;
    VkDescriptorPool      pool;
    VkPipeline            pipe;
    VkDescriptorSet       set[VK_FIF_MAX];
    vk_buffer             in[VK_FIF_MAX], out[VK_FIF_MAX], idx;
    u32                   jobs[VK_FIF_MAX], rows[VK_FIF_MAX], verts[VK_FIF_MAX];     /* room: jobs, record rows, float4s of vertices */
    u32                   want_jobs, want_rows, want_verts;                          /* what the last frames would have needed */
    u32                   n_chunk, n_job, n_row, n_vert;                             /* used by the open frame */
    int                   chunk;             /* the open command buffer's counts row, -1 = it has no pass */
    u32                   chunk_job;
    u32                   armed;             /* frames the pass is still put in for */
    int                   rewind;            /* the open slot's work so far is complete: start its buffers again */
    int                   hold;              /* ... not now: a draw is being recorded from them */
    struct { u32 id, slots, at; } recent[VK_ARC_RECENT];                             /* records already made in this frame */
    u32                   n_recent;
    u32                   fade_id, fade_at;  /* the fade picture that lies in the frame's rows already */
    u64                   st_nodes, st_arcs, st_cpu_nodes, st_cpu_arcs, st_gone;
} s_arc = { .chunk = -1 };

/* ---- buffers of a frame slot (nothing pending reads them) ---- */
static u32 vk_arc_grow(u32 have, u32 want, u32 first) { u32 n = have ? have : first; while (n < want && n < 0x04000000u) n *= 2u; return n; }
static int vk_arc_slot_make(u32 f)
{
    const u32 jobs = vk_arc_grow(s_arc.jobs[f], s_arc.want_jobs, 1024u), rows = vk_arc_grow(s_arc.rows[f], s_arc.want_rows, 8192u),
              verts = vk_arc_grow(s_arc.verts[f], s_arc.want_verts, 262144u);              /* 160 KB of records, 4 MB of vertices */
    if (jobs == s_arc.jobs[f] && rows == s_arc.rows[f] && verts == s_arc.verts[f]) return 0;
    vk_buffer in, out;
    memset(&in, 0, sizeof in); memset(&out, 0, sizeof out);
    if (vk_create_host_buffer(&in, (VkDeviceSize)(VK_ARC_CHUNKS + jobs + rows) * 16u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT) ||
        !in.ptr || !in.coherent ||
        vk_create_device_buffer(&out, (VkDeviceSize)verts * 16u, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT)) {
        vk_buffer_free_idle(&in); vk_buffer_free_idle(&out);
        return -1;                                                                         /* the old ones stay */
    }
    vk_buffer_free_idle(&s_arc.in[f]); vk_buffer_free_idle(&s_arc.out[f]);
    s_arc.in[f] = in; s_arc.out[f] = out;
    s_arc.jobs[f] = jobs; s_arc.rows[f] = rows; s_arc.verts[f] = verts;
    const VkDescriptorBufferInfo bi[2] = { { in.buf, 0, VK_WHOLE_SIZE }, { out.buf, 0, VK_WHOLE_SIZE } };
    VkWriteDescriptorSet w[2];
    for (u32 k = 0; k < 2u; k++)
        w[k] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s_arc.set[f], .dstBinding = k, .descriptorCount = 1,
                                       .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi[k] };
    pvkUpdateDescriptorSets(s_vk.device, 2, w, 0, NULL);
    return 0;
}

/* where the lists start in idx: whole arcs, branches, streaks' quads, trails' strip */
#define VK_ARC_IDX_BRANCH (PC_ARC_MAX * PC_ARC_WIDX)
#define VK_ARC_IDX_QUAD   (VK_ARC_IDX_BRANCH + PC_ARC_MAX * PC_ARC_BIDX)
#define VK_ARC_IDX_STRIP  (VK_ARC_IDX_QUAD + PC_PIECE_MAX * 6u)
static int vk_arc_init(void)
{
    if (s_arc.state) return s_arc.state > 0;
    s_arc.state = -1;
    s_arc_ccp = (PFN_vkCreateComputePipelines)vk_made_fn(s_vk.device, "vkCreateComputePipelines");
    s_arc_dispatch = (PFN_vkCmdDispatchIndirect)pvkGetDeviceProcAddr(s_vk.device, "vkCmdDispatchIndirect");
    if (!s_arc_ccp || !s_arc_dispatch) return 0;
    size_t len = sizeof kArcsHead + sizeof kArcsGlue + sizeof kArcsMain;
    const u32 np = (u32)(sizeof kArcsEval / sizeof kArcsEval[0]);
    for (u32 k = 0; k < np; k++) len += strlen(kArcsEval[k]);
    char* src = (char*)malloc(len);
    if (!src) return 0;
    strcpy(src, kArcsHead); strcat(src, kArcsEval[0]); strcat(src, kArcsGlue);             /* the helpers, what the includer adds, the ribbon */
    for (u32 k = 1; k < np; k++) strcat(src, kArcsEval[k]);
    strcat(src, kArcsMain);
    const VkShaderModule m = vk_pass_module(src, RSX_SHADER_STAGE_COMPUTE, "lightning arcs");
    free(src);
    if (!m) return 0;
    const VkDescriptorSetLayoutBinding b[2] = { { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
                                                { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL } };
    const VkDescriptorSetLayoutCreateInfo lci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = b };
    const VkPushConstantRange pcr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 16 };
    const VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2u * VK_FIF_MAX };
    const VkDescriptorPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = VK_FIF_MAX, .poolSizeCount = 1, .pPoolSizes = &ps };
    int bad = pvkCreateDescriptorSetLayout(s_vk.device, &lci, NULL, &s_arc.dsl) != VK_SUCCESS;
    if (!bad) {
        const VkPipelineLayoutCreateInfo pl = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &s_arc.dsl,
                                                .pushConstantRangeCount = 1, .pPushConstantRanges = &pcr };
        bad = pvkCreatePipelineLayout(s_vk.device, &pl, NULL, &s_arc.lay) != VK_SUCCESS ||
              pvkCreateDescriptorPool(s_vk.device, &pci, NULL, &s_arc.pool) != VK_SUCCESS;
    }
    if (!bad) {
        const VkComputePipelineCreateInfo cci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main" },
            .layout = s_arc.lay };
        bad = s_arc_ccp(s_vk.device, VK_ARC_PIPE_CACHE, 1, &cci, NULL, &s_arc.pipe) != VK_SUCCESS;
    }
    pvkDestroyShaderModule(s_vk.device, m, NULL);
#ifndef VK_ARC_TEST
    if (!bad) vk_ci_name((u64)s_arc.pipe, "lightning arcs");
#endif
    for (u32 f = 0; f < VK_FIF_MAX && !bad; f++) {
        const VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = s_arc.pool,
                                                 .descriptorSetCount = 1, .pSetLayouts = &s_arc.dsl };
        bad = pvkAllocateDescriptorSets(s_vk.device, &ai, &s_arc.set[f]) != VK_SUCCESS || vk_arc_slot_make(f);
    }
    if (!bad) bad = vk_create_host_buffer(&s_arc.idx, (VkDeviceSize)(VK_ARC_IDX_STRIP + 6u * VK_ARC_STRIP) * 4u, VK_BUFFER_USAGE_INDEX_BUFFER_BIT) || !s_arc.idx.ptr || !s_arc.idx.coherent;
    if (bad) return 0;
    pc_arcs_indices(PC_ARC_MAX, 0, (u32*)s_arc.idx.ptr);
    pc_arcs_indices(0, PC_ARC_MAX, (u32*)s_arc.idx.ptr + VK_ARC_IDX_BRANCH);
    pc_rec_indices(PC_REC_STREAKS, PC_PIECE_MAX, 0, (u32*)s_arc.idx.ptr + VK_ARC_IDX_QUAD);
    pc_rec_indices(PC_REC_TRAILS, 1, VK_ARC_STRIP - 3u, (u32*)s_arc.idx.ptr + VK_ARC_IDX_STRIP);
    s_arc.state = 1;
    return 1;
}

/* ---- the pass at the front of a command buffer ---- */
typedef struct { VkCommandBuffer cb; VkPipeline pipe; VkPipelineLayout lay; VkDescriptorSet set; VkBuffer in; u32 pc[4]; } vk_arc_args;
static void vk_arc_pass_run(const u8* p)
{
    vk_arc_args a;
    memcpy(&a, p, sizeof a);
    (pvkCmdBindPipeline)(a.cb, VK_PIPELINE_BIND_POINT_COMPUTE, a.pipe);
    (pvkCmdBindDescriptorSets)(a.cb, VK_PIPELINE_BIND_POINT_COMPUTE, a.lay, 0, 1, &a.set, 0, NULL);
    (pvkCmdPushConstants)(a.cb, a.lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof a.pc, a.pc);
    s_arc_dispatch(a.cb, a.in, (VkDeviceSize)a.pc[0] * 16u);
    const VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT };
    (pvkCmdPipelineBarrier)(a.cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
}
#ifndef VK_ARC_TEST
/* one record for the recording worker, or here when it cannot be queued */
static void vk_arc_record(const vk_arc_args* a)
{
#if defined(_WIN32) || defined(__linux__)
    tq_bcall* r = (tq_bcall*)(void*)tq_alloc(TQ_BCALL, (u32)(sizeof(tq_bcall) + sizeof *a), a->cb);
    if (r) { r->run = vk_arc_pass_run; memcpy(r + 1, a, sizeof *a); tq_commit((const u8*)r); return; }
#endif
    vk_arc_pass_run((const u8*)a);
}
#endif
/* the open slot's work so far is complete (vk_batch_completed), or another slot is open now (vk_fif_advance): its buffers
 * start again at the next command buffer */
static void vk_arc_done(void) { s_arc.rewind = 1; s_arc.chunk = -1; s_arc.n_recent = 0; s_arc.fade_id = 0; }
/* a command buffer of the frame was begun (vk_begin, vk_ms_split); outside a pass */
static void vk_arc_open(VkCommandBuffer cb)
{
    s_arc.chunk = -1;
    if (s_arc.rewind && s_arc.hold) s_arc.rewind = 0;         /* the draws of a record go on: not later in this frame either, what is submitted by then still reads the buffers */
    if (s_arc.rewind) {
        s_arc.rewind = 0;
        s_arc.n_chunk = s_arc.n_job = s_arc.n_row = s_arc.n_vert = s_arc.n_recent = s_arc.fade_id = 0;
        if (s_arc.state > 0 && s_arc.armed) (void)vk_arc_slot_make(s_fif_cur);             /* larger, when a frame lacked room */
    }
    if (__builtin_expect(!s_arc.armed || s_arc.state <= 0, 1)) return;
    const u32 f = s_fif_cur;
    if (s_arc.n_chunk >= VK_ARC_CHUNKS || !s_arc.in[f].ptr) return;
    const u32 c = s_arc.n_chunk++;
    u32* const row = (u32*)s_arc.in[f].ptr + (size_t)c * 4u;
    row[0] = 0; row[1] = 1; row[2] = 1; row[3] = 0;
    s_arc.chunk = (int)c;
    s_arc.chunk_job = s_arc.n_job;
    const vk_arc_args a = { cb, s_arc.pipe, s_arc.lay, s_arc.set[f], s_arc.in[f].buf,
                            { c, VK_ARC_CHUNKS + s_arc.n_job, s_arc.verts[f], VK_ARC_CHUNKS + s_arc.jobs[f] + s_arc.rows[f] - 1u } };
    vk_arc_record(&a);
}
/* once a frame */
static void vk_arc_frame(void)
{
    if (s_arc.armed) s_arc.armed--;
    static u32 n;
    if (++n % 3000u || !(s_arc.st_nodes + s_arc.st_cpu_nodes)) return;
    fprintf(stderr, "[arcs] last 3000 frames: %llu records drawn from the GPU's vertices (%llu arcs made), %llu from the CPU's (%llu arcs), %llu gone;"
                    " room %u arcs, %u KB records, %u KB vertices a frame\n",
            (unsigned long long)s_arc.st_nodes, (unsigned long long)s_arc.st_arcs, (unsigned long long)s_arc.st_cpu_nodes, (unsigned long long)s_arc.st_cpu_arcs,
            (unsigned long long)s_arc.st_gone, s_arc.jobs[0], s_arc.rows[0] / 64u, s_arc.verts[0] / 64u);
    s_arc.st_nodes = s_arc.st_arcs = s_arc.st_cpu_nodes = s_arc.st_cpu_arcs = s_arc.st_gone = 0;
}

static void vk_arc_note_want(u32* w, u32 v) { if (v > *w) *w = v; }
/* Record `id` into the open command buffer's pass: *at = the first float4 of its vertices. 0 = the CPU makes them. */
static int vk_arc_emit(u32 id, int kind, u32 nw, u32 nb, u32 slots, u32 nslots, u32* at)
{
    s_arc.armed = VK_ARC_LINGER;
    if (s_arc.state <= 0) return 0;
    for (u32 i = 0; i < s_arc.n_recent; i++)                                               /* another pass drew it before in this frame */
        if (s_arc.recent[i].id == id && s_arc.recent[i].slots == slots) { *at = s_arc.recent[i].at; return 1; }
    if (s_arc.chunk < 0) return 0;
    const u32 f = s_fif_cur, n = kind == PC_REC_ARCS ? nw + nb : nw, nv = pc_rec_verts(kind, nw, nb) * nslots, unit = pc_rec_unit(kind, nb), most = PC_REC_ROWS + PC_FADE_RECROWS;
    vk_arc_note_want(&s_arc.want_jobs, s_arc.n_job + n);
    vk_arc_note_want(&s_arc.want_rows, s_arc.n_row + most);
    vk_arc_note_want(&s_arc.want_verts, s_arc.n_vert + nv);
    if (s_arc.n_job + n > s_arc.jobs[f] || s_arc.n_row + most > s_arc.rows[f] || s_arc.n_vert + nv > s_arc.verts[f]) return 0;
    u8* const mem = (u8*)s_arc.in[f].ptr;
    static float rec[PC_REC_ROWS][4];                                                      /* the buffer may be write-combined: checked here, then copied */
    const u32 first = VK_ARC_CHUNKS + s_arc.jobs[f];
    const u32 rows = pc_arcs_take(id, rec, PC_REC_ROWS);
    u32 cn[4]; memcpy(cn, rec[0], 16);
    if (!rows || (kind == PC_REC_ARCS ? cn[1] != nw || cn[2] != nb : cn[0] != (nw | (u32)kind << 24) || cn[1] != nb)) return 0;
    if (kind != PC_REC_ARCS && cn[2]) {                                                    /* the picture its fades look at: once a frame */
        if (s_arc.fade_id != cn[2]) {
            static float fade[PC_FADE_RECROWS][4];
            const u32 fr = pc_arcs_take(cn[2], fade, PC_FADE_RECROWS);
            s_arc.fade_id = 0;
            if (fr) {
                s_arc.fade_id = cn[2]; s_arc.fade_at = first + s_arc.n_row + 1u;
                memcpy(mem + (size_t)(first + s_arc.n_row) * 16u, fade, (size_t)fr * 16u);
                s_arc.n_row += fr;
            }
        }
        cn[2] = s_arc.fade_id ? s_arc.fade_at : 0u;                                        /* its row in place of its name */
        memcpy(rec[0], cn, 16);
    }
    const u32 base = first + s_arc.n_row;
    memcpy(mem + (size_t)base * 16u, rec, (size_t)rows * 16u);
    u32* job = (u32*)(void*)(mem + (size_t)(VK_ARC_CHUNKS + s_arc.n_job) * 16u);
    for (u32 i = 0; i < n; i++, job += 4) {
        job[0] = base; job[3] = slots;
        if (kind != PC_REC_ARCS) { job[1] = i | (u32)kind << 24; job[2] = s_arc.n_vert + i * unit * nslots; continue; }
        job[1] = i;
        job[2] = s_arc.n_vert + (i < nw ? i * PC_ARC_WVERTS : nw * PC_ARC_WVERTS + (i - nw) * PC_ARC_BVERTS) * nslots;
    }
    *at = s_arc.n_vert;
    s_arc.n_job += n; s_arc.n_row += rows; s_arc.n_vert += nv;
    const u32 made = s_arc.n_job - s_arc.chunk_job;
    u32* const row = (u32*)(void*)(mem + (size_t)s_arc.chunk * 16u);
    row[0] = (made + VK_ARC_GROUP - 1u) / VK_ARC_GROUP; row[3] = made;
    if (s_arc.n_recent == VK_ARC_RECENT) s_arc.n_recent = 0;
    s_arc.recent[s_arc.n_recent].id = id; s_arc.recent[s_arc.n_recent].slots = slots; s_arc.recent[s_arc.n_recent++].at = *at;
    s_arc.st_arcs += n;
    return 1;
}

/* rsx_draw_backend.draw_arcs: record `id` with the state bound as for draw() */
static void vk_eng_draw_arcs(void* user, u32 id, const s8 slot[4], u32 nslots)
{
    (void)user;
    u32 nw, nb;
    const int kind = nslots && nslots <= 16u ? pc_arcs_counts(id, &nw, &nb) : 0;
    if (!kind || kind == PC_REC_FADE) { s_arc.st_gone++; return; }
    if (!(kind == PC_REC_ARCS ? nw + nb : nw)) return;
    const u32 stride = nslots * 16u;
    u32 slots = nslots << 20, at = 0;
    for (u32 k = 0; k < 4u; k++) slots |= (slot[k] >= 0 && (u32)slot[k] < nslots ? (u32)slot[k] : 31u) << (5u * k);
    if (vk_arc_emit(id, kind, nw, nb, slots, nslots, &at)) {
        const VkBuffer vb = s_arc.out[s_fif_cur].buf, ib = s_arc.idx.buf;
        const VkDeviceSize vo = (VkDeviceSize)at * 16u;
        s_arc.st_nodes++;
        s_arc.hold = 1;                      /* these draws may flush the batch themselves: their vertices stay */
        if (kind == PC_REC_STREAKS)
            vk_eng_draw_ex(RSX_TOPOLOGY_TRIANGLES, NULL, vb, vo, nw * 4u, stride, NULL, ib, (VkDeviceSize)VK_ARC_IDX_QUAD * 4u, nw * 6u);
        else if (kind == PC_REC_TRAILS) {
            const u32 pts = nb + 3u, per = VK_ARC_STRIP / pts;
            for (u32 i = 0; i < nw; i += per) {
                const u32 k = nw - i < per ? nw - i : per;
                vk_eng_draw_ex(RSX_TOPOLOGY_TRIANGLES, NULL, vb, vo + (VkDeviceSize)i * pts * 2u * stride, k * pts * 2u, stride, NULL, ib,
                               (VkDeviceSize)VK_ARC_IDX_STRIP * 4u, 6u * (k * pts - 1u));
            }
        } else {
        if (nw) vk_eng_draw_ex(RSX_TOPOLOGY_TRIANGLES, NULL, vb, vo, nw * PC_ARC_WVERTS, stride, NULL, ib, 0, nw * PC_ARC_WIDX);
        if (nb) vk_eng_draw_ex(RSX_TOPOLOGY_TRIANGLES, NULL, vb, vo + (VkDeviceSize)nw * PC_ARC_WVERTS * stride, nb * PC_ARC_BVERTS, stride,
                               NULL, ib, (VkDeviceSize)VK_ARC_IDX_BRANCH * 4u, nb * PC_ARC_BIDX);
        }
        s_arc.hold = 0;
        return;
    }
    static float rec[PC_REC_ROWS][4];
    static float* v; static u32* ix; static u32 vroom, iroom;                              /* they grow to the largest record met */
    const u32 needv = pc_rec_verts(kind, nw, nb), needi = pc_rec_index_count(kind, nw, nb);
    if (needv > vroom) { free(v); vroom = needv > PC_ARC_MAX * PC_ARC_WVERTS ? needv : PC_ARC_MAX * PC_ARC_WVERTS; v = (float*)malloc((size_t)vroom * 256u); if (!v) vroom = 0; }
    if (needi > iroom) { free(ix); iroom = needi > PC_ARC_MAX * PC_ARC_WIDX ? needi : PC_ARC_MAX * PC_ARC_WIDX; ix = (u32*)malloc((size_t)iroom * 4u); if (!ix) iroom = 0; }
    const u32 rows = pc_arcs_take(id, rec, PC_REC_ROWS);
    const u32 nv = v && ix && rows ? pc_arcs_eval((const float (*)[4])rec, rows, (const int8_t*)slot, nslots, v, vroom) : 0u;
    if (!nv) { s_arc.st_gone++; return; }
    s_arc.st_cpu_nodes++; s_arc.st_cpu_arcs += kind == PC_REC_ARCS ? nw + nb : nw;
    vk_eng_draw_ex(RSX_TOPOLOGY_TRIANGLES, v, VK_NULL_HANDLE, 0, nv, stride, ix, VK_NULL_HANDLE, 0, pc_rec_indices(kind, nw, nb, ix));
}

/* the pipeline, once, at the first frame (nothing on screen that could stutter), not at the first arc */
static void vk_arc_prepare(void)
{
    static int done;
    if (done) return;
    done = 1;
    if (!(pc_arcs_on() || pc_trails_on()) || !rsx_hlsl_to_spirv_available()) return;
    fprintf(stderr, "[arcs] lightning arcs: %s (PS3_PC_ARCS; 0 = the old job)\n", vk_arc_init() ? "made by the GPU" : "no compute pass here, made by the CPU from the same records");
}
static void vk_arc_shutdown(void)                                                          /* the device is idle */
{
    const VkDevice d = s_vk.device;
    for (u32 f = 0; f < VK_FIF_MAX; f++) { vk_buffer_free_idle(&s_arc.in[f]); vk_buffer_free_idle(&s_arc.out[f]); }
    vk_buffer_free_idle(&s_arc.idx);
    if (s_arc.pipe) pvkDestroyPipeline(d, s_arc.pipe, NULL);
    if (s_arc.pool) pvkDestroyDescriptorPool(d, s_arc.pool, NULL);
    if (s_arc.lay) pvkDestroyPipelineLayout(d, s_arc.lay, NULL);
    if (s_arc.dsl) pvkDestroyDescriptorSetLayout(d, s_arc.dsl, NULL);
    memset(&s_arc, 0, sizeof s_arc);
    s_arc.state = -1; s_arc.chunk = -1;
}
