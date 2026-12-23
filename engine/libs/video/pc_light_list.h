/* pc_light_list.h -- the light list the clustered light pass reads, made on the CPU once per light pass (pc/gpu, R2b).
 *
 * From the game's list (rsx_gpu_light_params: camera-relative positions, the eye at 0) it makes:
 *   - the light block with each light's true reach: where its share of the 8-bit light buffer falls below `cut` steps.
 *     The buffer holds square roots, and in that space the game's falloff ((outer - d) / (outer - inner))^2 is a
 *     straight line, so the distance is exact. With cut > 0 the falloff is moved to end there (no edge at the cut);
 *     cut 0 leaves the light as it is.
 *   - a light whose reach covers fewer than 2 x min_px pixels (radius) on screen fades with its size and is gone at
 *     min_px: it leaves the list without a jump.
 *   - the slices: 64 distances from the camera, one list of lights each, and each light's own slices.
 * Lights with a value that is not finite, and lights that cannot change one step anywhere, are left out.
 *
 * Plain C, no Vulkan: tests/test_vk_light_cluster.c uses the same functions.
 */
#ifndef PC_LIGHT_LIST_H
#define PC_LIGHT_LIST_H
#include <math.h>
#include <stdint.h>
#include <string.h>
#include "rsx_draw_engine.h"

#define PC_LL_SLICES 64u
#define PC_LL_WORDS  32u
/* the shaders' `Host` block (std430) */
typedef struct {
    uint32_t sm[PC_LL_SLICES * PC_LL_WORDS];    /* per slice: the lights that reach it, one bit each */
    uint32_t ls[RSX_GPU_LIGHT_MAX][2];          /* per light: the slices it reaches */
    uint32_t flags;                             /* 1 = count the numbers below */
    uint32_t n_geo, n_lit, n_sum, n_max;        /* tiles with geometry, with a light; lights over tiles, the most */
} pc_ll_host;

typedef struct { uint32_t given, kept, dim, tiny, fading, bad; } pc_ll_stats;

/* must match lcl_slice() in rsx_vk_light_cluster_glsl.h */
static inline int pc_ll_slice(float d)
{
    const float d2 = d * d;
    if (!(d2 > 1.0f)) return 0;
    const float s = log2f(d2) * 2.2857142f;
    return s >= 63.0f ? 63 : (int)s;
}
/* the angle of one pixel at the picture's middle; 0 = the matrix gives none */
static inline float pc_ll_pixel_angle(const float m[16], float w, float h)
{
    float p[2][3];
    if (!(w >= 1.0f) || !(h >= 1.0f)) return 0.0f;
    for (int k = 0; k < 2; k++) {
        const float u = 0.5f + (float)k / w, v = 0.5f, z = 0.5f;
        float r[4];
        for (int i = 0; i < 4; i++) r[i] = u * m[i] + v * m[4 + i] + z * m[8 + i] + m[12 + i];
        const float l = sqrtf(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
        if (!(l > 1e-20f) || !(l < 1e30f)) return 0.0f;
        const float s = r[3] < 0.0f ? -1.0f : 1.0f;
        for (int i = 0; i < 3; i++) p[k][i] = s * r[i] / l;
    }
    const float dx = p[1][0] - p[0][0], dy = p[1][1] - p[0][1], dz = p[1][2] - p[0][2];
    const float a = sqrtf(dx * dx + dy * dy + dz * dz);
    return (a > 1e-7f && a < 1.0f) ? a : 0.0f;
}

/* max_lights: what the device's uniform range holds. w, h: the pass's pixels. Returns the lights kept. */
static inline uint32_t pc_ll_build(rsx_gpu_light_params* out, pc_ll_host* host, const rsx_gpu_light_params* in,
                                   uint32_t max_lights, float w, float h, float cut, float min_px, pc_ll_stats* st)
{
    pc_ll_stats s;
    memset(&s, 0, sizeof s);
    memcpy(out->m, in->m, sizeof out->m);
    out->scale = in->scale; out->width = w; out->height = h; out->count = 0.0f;
    float cnt = in->count;
    if (!(cnt > 0.0f)) cnt = 0.0f;
    if (cnt > (float)RSX_GPU_LIGHT_MAX) cnt = (float)RSX_GPU_LIGHT_MAX;
    s.given = (uint32_t)cnt;
    if (max_lights > RSX_GPU_LIGHT_MAX) max_lights = RSX_GPU_LIGHT_MAX;
    memset(host->sm, 0, sizeof host->sm);
    int mok = isfinite(in->scale) != 0;
    for (int i = 0; i < 16; i++) mok = mok && isfinite(in->m[i]);
    if (!mok) { if (st) { s.bad = s.given; *st = s; } return 0; }        /* no picture to light: every pixel is unlit */
    const float ang = min_px > 0.0f ? pc_ll_pixel_angle(in->m, w, h) : 0.0f;
    uint32_t n = 0;
    for (uint32_t i = 0; i < s.given && n < max_lights; i++) {
        float f[16];
        memcpy(f, &in->light[i], sizeof f);
        int ok = 1;
        for (int k = 0; k < 15; k++) ok = ok && isfinite(f[k]);
        if (!ok) { s.bad++; continue; }
        /* f: pos 0-2, type 3, col 4-6, inner 7, outer 8, cone_a 9, cone_b 10, near 11, dir 12-14, pad 15 */
        const float dist = sqrtf(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
        const int ranged = f[8] > f[7] && f[8] > 0.0f;      /* else the game's formula has no end: it reaches everything */
        float reach = f[8];
        if (ranged) {
            float c = f[4] > f[5] ? f[4] : f[5];
            if (f[6] > c) c = f[6];
            c *= in->scale;
            if (!(c > 0.0f)) { s.dim++; continue; }         /* adds nothing (a negative one has no square root) */
            if (cut > 0.0f) {
                const float t = cut / (255.4f * sqrtf(c));  /* the falloff's value at `cut` steps */
                if (t >= 1.0f) { s.dim++; continue; }       /* below it even at its centre */
                f[8] -= (t < 0.25f ? t : 0.25f) * (f[8] - f[7]);
                reach = f[8];
            }
            if (ang > 0.0f && dist > reach) {
                const float r_px = reach / (dist * ang);
                float k = r_px / min_px - 1.0f;             /* 0 at min_px, 1 at twice that */
                if (!(k > 0.0f)) { s.tiny++; continue; }
                if (k < 1.0f) { k = k * k * (3.0f - 2.0f * k); f[4] *= k; f[5] *= k; f[6] *= k; s.fading++; }
            }
        }
        float cd = dist, cr = reach;                        /* the sphere its slices come from */
        if (f[3] > 1.5f && ranged) {
            const float dl = f[12] * f[12] + f[13] * f[13] + f[14] * f[14], ca = f[10];
            if (f[9] < 0.0f && ca > 0.05f && ca <= 1.0f && dl > 0.98f && dl < 1.02f) {
                f[3] = 2.5f;                                /* the shaders may test the cone (still a spot: > 1.5) */
                const float cw = ca > 0.06f ? ca - 0.01f : 0.05f;
                float at, r;
                if (cw > 0.7072f) { at = reach / (2.0f * cw); r = at; }
                else { at = reach * cw; r = reach * sqrtf(1.0f - cw * cw); }
                const float x = f[0] + f[12] * at, y = f[1] + f[13] * at, z = f[2] + f[14] * at;
                cd = sqrtf(x * x + y * y + z * z); cr = r * 1.02f;
            }
        }
        uint32_t lo = 0xFFFFFFFFu, hi = 0xFFFFFFFFu;
        if (ranged) {
            const int s0 = pc_ll_slice((cd - cr) * 0.999f - 0.001f > 0.0f ? (cd - cr) * 0.999f - 0.001f : 0.0f);
            const int s1 = pc_ll_slice((cd + cr) * 1.001f + 0.001f);
            const uint64_t m = (~0ull << s0) & (~0ull >> (63 - s1));
            lo = (uint32_t)m; hi = (uint32_t)(m >> 32);
            const float r2 = reach * reach;
            f[15] = r2 < 3.0e38f ? r2 : 3.0e38f;
        } else f[15] = 3.0e38f;
        host->ls[n][0] = lo; host->ls[n][1] = hi;
        const uint32_t word = n >> 5, bit = 1u << (n & 31u);
        for (uint64_t m = ((uint64_t)hi << 32) | lo; m; m &= m - 1u)
            host->sm[(uint32_t)__builtin_ctzll(m) * PC_LL_WORDS + word] |= bit;
        memcpy(&out->light[n], f, sizeof f);
        n++;
    }
    out->count = (float)n;
    s.kept = n;
    if (st) *st = s;
    return n;
}
#endif
