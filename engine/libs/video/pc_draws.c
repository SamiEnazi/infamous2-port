/* (pc_draws, 2026-12-22) See pc_draws.h: the engine-free part of PS3_PC_DRAWS (tests/test_pc_draws.c). */
#include "pc_draws.h"
#include <string.h>

/* the RSX's (OpenGL's) names */
#define F_LESS    0x0201u
#define F_LEQUAL  0x0203u
#define F_GREATER 0x0204u
#define F_GEQUAL  0x0206u
#define F_ALWAYS  0x0207u
#define OP_KEEP    0x1E00u
#define OP_REPLACE 0x1E01u

u32 pcd_free_class(const rsx_be_render_state* rs, int bias)
{
    if (!rs->depth_test || !rs->depth_write || rs->depth_bounds) return 0;
    const u32 f = rs->depth_func;
    if (f != F_LESS && f != F_LEQUAL && f != F_GREATER && f != F_GEQUAL) return 0;
    const int colour = rs->color_mask || rs->color_mask_mrt;
    if (colour && (rs->blend_enable || rs->blend_mrt || bias)) return 0;
    u32 st = 0;
    if (rs->stencil_enable) {
        const int two = rs->stencil_two_sided != 0;
        const int reads = rs->s_fail == OP_KEEP && rs->s_zfail == OP_KEEP && rs->s_zpass == OP_KEEP &&
                          (!two || (rs->bs_fail == OP_KEEP && rs->bs_zfail == OP_KEEP && rs->bs_zpass == OP_KEEP));
        const int nearest = rs->s_func == F_ALWAYS && rs->s_zfail == OP_KEEP && rs->s_zpass == OP_REPLACE &&
                            (!two || (rs->bs_func == F_ALWAYS && rs->bs_zfail == OP_KEEP && rs->bs_zpass == OP_REPLACE));
        if (!reads && !nearest) return 0;
        st = reads ? 1u : 2u | (rs->s_write_mask & 0xFFu) << 2;
    }
    /* a word that differs when any of what the class promises differs (never 0) */
    u32 h = 0x9E3779B9u;
    const u32 w[4] = { f, st, colour ? rs->color_mask : 0u, colour ? rs->color_mask_mrt : 0u };
    for (int i = 0; i < 4; i++) { h ^= w[i]; h *= 0x01000193u; h ^= h >> 15; }
    return h | 1u;
}

void pcd_sort(pcd_ref* a, pcd_ref* tmp, u32 n)
{
    if (n < 2u) return;
    if (n <= 24u) {                                    /* most batches: insertion */
        for (u32 i = 1; i < n; i++) {
            const pcd_ref x = a[i];
            u32 j = i;
            for (; j && a[j - 1u].key > x.key; j--) a[j] = a[j - 1u];
            a[j] = x;
        }
        return;
    }
    u64 all1 = ~0ull, any1 = 0;                        /* radix, only the bytes in which keys differ */
    for (u32 i = 0; i < n; i++) { all1 &= a[i].key; any1 |= a[i].key; }
    const u64 vary = all1 ^ any1;
    pcd_ref *s = a, *d = tmp;
    for (u32 sh = 0; sh < 64u; sh += 8u) {
        if (!((vary >> sh) & 0xFFu)) continue;
        u32 cnt[256] = { 0 };
        for (u32 i = 0; i < n; i++) cnt[(s[i].key >> sh) & 0xFFu]++;
        u32 at = 0;
        for (u32 k = 0; k < 256u; k++) { const u32 c = cnt[k]; cnt[k] = at; at += c; }
        for (u32 i = 0; i < n; i++) d[cnt[(s[i].key >> sh) & 0xFFu]++] = s[i];
        pcd_ref* t = s; s = d; d = t;
    }
    if (s != a) memcpy(a, s, (size_t)n * sizeof *a);
}

/* Vertex data as draw_raw takes it (one array per layout slot, the guest's formats, host byte order) to the float4 per
 * slot a pipeline reads: `stride` bytes a vertex. Was rsx_vulkan_backend.c's vk_raw_expand. */
void pcd_raw_expand(const rsx_be_raw_attr* attrs, u32 nattr, const u8* data, u32 vcount, u32 stride, u8* out)
{
    for (u32 i = 0; i < nattr; i++) {
        const rsx_be_raw_attr* a = &attrs[i];
        const u8* src = data + a->offset;
        float* dst = (float*)(out + (size_t)a->slot * 16u);
        const u32 z = a->size, t = a->type;
        for (u32 v = 0; v < vcount; v++, src += a->stride, dst = (float*)((u8*)dst + stride)) {
            float o[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
            for (u32 k = 0; k < z && k < 4u; k++) {
                switch (t) {
                case 1: { s16 q; memcpy(&q, src + k * 2u, 2); o[k] = (float)q / 32767.0f; break; }
                case 2: memcpy(&o[k], src + k * 4u, 4); break;
                case 3: { u16 h; memcpy(&h, src + k * 2u, 2);
                          const u32 sg = (u32)(h >> 15) << 31, e = (h >> 10) & 0x1Fu, m = h & 0x3FFu;
                          const u32 bits = e == 0 ? sg : e == 31 ? (sg | 0x7F800000u | (m << 13)) : (sg | ((e + 112u) << 23) | (m << 13));
                          memcpy(&o[k], &bits, 4); break; }
                case 4: o[k] = src[k] / 255.0f; break;
                case 5: { s16 q; memcpy(&q, src + k * 2u, 2); o[k] = (float)q; break; }
                case 7: o[k] = (float)src[k]; break;
                default: break;
                }
            }
            memcpy(dst, o, 16);
        }
    }
}
