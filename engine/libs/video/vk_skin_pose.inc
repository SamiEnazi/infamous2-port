/* vk_skin_pose.inc -- (pc/skin) a skinned draw from its character's poses (rsx_draw_backend.set_skin_pose; pc_skin.h has
 * the design). Included by rsx_vulkan_backend.c after vk_eng_set_skin.
 *
 * The matrices are in the skinning buffer already (pc_skin.c put them there once, when the game made the pose), so a draw
 * is 32 bytes: two rows the vertex shader finds by the instance index (vk_skin_inst_hlsl.h):
 *     { the pose, the vertex rows, the pose before, 1 = one pose / 2 = blend }
 *     { what the translations are relative to (less what is added to every place): x, y, z (floats), the blend (float) }
 * and two more for the motion vectors' pass, only while there is one:
 *     { the poses and the blend of the frame drawn before this one, 0 }
 *     { what its translations are relative to, 0 }
 *
 * MOTION VECTORS. The temporal methods (the upscalers, SMAA + camera positions) had the camera's motion only: whoever
 * walks left the picture of a frame ago behind. While one is on, every draw from poses that writes the scene's depth is
 * remembered here (which buffers, not their contents) and vk_skin_motion.inc draws it once more at the composite, both
 * where it is and where it was, into the vectors. */
#define VK_PMV_MAX 4096u
typedef struct { VkBuffer ib; VkDeviceSize io; u32 count, row, depth, w, h; float org[3]; u64 id; } vk_pmv_draw;
static struct {
    int  on;                           /* a temporal method wants vectors: from the frame's camera to its composite */
    u32  fno, waits;                   /* s_skb_fno and s_batch_waits at that camera */
    u32  n, seen[8192], stamp;         /* this game frame's draws; seen: the draws' ids, +1, of this stamp */
    u32  seen_at[8192];
    vk_pmv_draw d[VK_PMV_MAX];
    float org[3]; u64 id; int cur; u32 row;   /* the draw set_skin_pose prepared: has a frame before it */
    u64  n_draws, n_same, n_none, n_full, n_frames;
} s_pmv;

static void vk_eng_set_skin_pose(void* user, const void* pose, const float* vtx, u32 vtx_rows)
{
    (void)user;
    const pcr_pose* p = (const pcr_pose*)pose;
    s_skb.pending = 0; s_pmv.cur = 0;
    if (!vk_skb_init() || !s_skb.pose || !p || !vtx) return;
    const u32 lo = (u32)(s_skb.ring_end >> 4), hi = (u32)(VK_SKB_RING >> 4), len = p->bones * 3u;
    if (p->cur < lo || p->prev < lo || p->cur + len > hi || p->prev + len > hi) {   /* never: the draw is left out, not garbage */
        if (s_skb.n_nck++ < 16u) VK_LOG("[pc-skin] poses %u / %u (%u bones) are outside their part of the buffer\n", p->cur, p->prev, p->bones);
        return;
    }
    const VkDeviceSize b = skb_vtx(vtx, vtx_rows);
    if (b == ~0ull) return;
    const float w = p->w >= 0.0f && p->w <= 1.0f ? p->w : 1.0f;
    const int blend = p->prev != p->cur && w < 1.0f;
    const int had = p->lcur >= lo && p->lcur + len <= hi && p->lprev >= lo && p->lprev + len <= hi;
    const float lw = p->lw >= 0.0f && p->lw <= 1.0f ? p->lw : 1.0f;
    u32 row[16] = { p->cur, (u32)(b >> 4), blend ? p->prev : p->cur, blend ? 2u : 1u, 0u, 0u, 0u, 0u,
                    had ? p->lcur : 0u, had ? p->lprev : 0u, 0u, 0u, 0u, 0u, 0u, 0u };
    float rel[3], was[3];
    for (int i = 0; i < 3; i++) { rel[i] = p->org[i] - p->move[i]; was[i] = p->org[i] - p->lmove[i]; }
    memcpy(&row[4], rel, 12); memcpy(&row[7], &w, 4); memcpy(&row[10], &lw, 4); memcpy(&row[12], was, 12);
    const u32 rb = s_pmv.on && had ? 64u : 32u;
    const VkDeviceSize ro = vk_skb_put_at(row, rb, rb, 16u);
    if (ro == ~0ull) return;
    s_skb.row = (u32)(ro >> 4); s_skb.r_pal = ~0u;   /* (not a row vk_eng_set_skin may use again) */
    s_skb.pending = 1;
    s_skb.n_set++;
    if (s_pmv.on) {
        if (had) {
            s_pmv.cur = 1; s_pmv.row = s_skb.row; memcpy(s_pmv.org, p->org, 12);
            s_pmv.id = ((u64)p->cur << 32 | (u32)(b >> 4)) * 0x9E3779B97F4A7C15ull | 1u;
        } else s_pmv.n_none++;
    }
    if (__builtin_expect(skc_on(), 0)) {
        const float* c = pc_skin_ram(p->cur); const float* q = pc_skin_ram(p->prev);
        s_skb.off[1] = (u32)b;
        if (c) skc_note(p->cur * 16u, c, len);
        if (blend && q) skc_note(p->prev * 16u, q, len);
        skc_note((u32)b, vtx, vtx_rows);
    }
}
/* the prepared draw was recorded: count indices at io of ib; depth = the depth target it writes */
static void vk_pmv_note(VkBuffer ib, VkDeviceSize io, u32 count, u32 depth, u32 w, u32 h)
{
    s_pmv.cur = 0;
    if (s_pmv.row != s_skb.row || (io & 3u)) return;   /* (its own draw was left out: this is another) */
    u32 i = (u32)(s_pmv.id >> 40) & 8191u;   /* the same piece into the same depth again (another pass over it): once */
    for (u32 k = 0; k < 64u && s_pmv.seen_at[i] == s_pmv.stamp + 1u; k++, i = (i + 1u) & 8191u) {
        const vk_pmv_draw* o = &s_pmv.d[s_pmv.seen[i]];
        if (o->id == s_pmv.id && o->depth == depth && o->count == count) { s_pmv.n_same++; return; }
    }
    if (s_pmv.n >= VK_PMV_MAX) { s_pmv.n_full++; return; }
    if (s_pmv.seen_at[i] != s_pmv.stamp + 1u) { s_pmv.seen_at[i] = s_pmv.stamp + 1u; s_pmv.seen[i] = s_pmv.n; }
    vk_pmv_draw* d = &s_pmv.d[s_pmv.n++];
    *d = (vk_pmv_draw){ .ib = ib, .io = io, .count = count, .row = s_skb.row, .depth = depth, .w = w, .h = h, .id = s_pmv.id };
    memcpy(d->org, s_pmv.org, 12);
    s_pmv.n_draws++;
}
/* what is drawn from here on is the next picture's. want: a temporal method is on */
static void vk_pmv_end(int want)
{
    s_pmv.n = 0; s_pmv.stamp++; s_pmv.cur = 0;
    s_pmv.on = want && s_skb.pose;
    s_pmv.fno = s_skb_fno; s_pmv.waits = s_batch_waits;
    s_pmv.n_frames++;
    if (s_pmv.on && s_pmv.n_frames % 600u == 0u) {
        VK_LOG("[pc-skin] motion vectors, a frame: %.1f pieces of characters drawn into them, %.1f drawn before, %.1f without a frame before | too many %llu\n",
               (double)s_pmv.n_draws / 600.0, (double)s_pmv.n_same / 600.0, (double)s_pmv.n_none / 600.0, (unsigned long long)s_pmv.n_full);
        s_pmv.n_draws = s_pmv.n_same = s_pmv.n_none = 0;
    }
}
