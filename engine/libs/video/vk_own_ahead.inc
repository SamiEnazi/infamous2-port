/* (hitch20) The port's own passes made before play. Included by rsx_vulkan_backend.c after the passes it names.
 *
 * Ambient shading, anti-aliasing, sharpening, the depth decodes: each program was compiled (glslang, 1-8 ms) and its
 * pipeline made by the first draw that wanted it, and they are all first wanted by the same picture: the first one of
 * the world, right after the loading screen. 25-45 ms of a frame of 150-217 ms were this (hitches.tsv, 2026-12-22).
 *
 * Now: every program the settings in effect (or a change of them) can ask for goes on one list at the start
 * (rsx_glsl_ahead), a background thread compiles the list, and the backend's thread makes one pipeline a frame from
 * what is ready, while the title and the menus run. The passes themselves are untouched: they find their pipeline
 * made, or make it themselves as before when a player is in the world sooner than that.
 *
 * PS3_VK_OWN_AHEAD=0: made at first use, as before. */

enum { OWN_ALWAYS, OWN_SCALED, OWN_SCALED_STR, OWN_STR, OWN_HALF, OWN_HALF_12, OWN_HALF_24, OWN_FULL, OWN_FULL_12, OWN_FULL_24,
       OWN_ZD, OWN_ZDN, OWN_ZCOPY, OWN_ZR32, OWN_TONE, OWN_LIGHT, OWN_LIGHT_D, OWN_LIGHT_TILED, OWN_LIGHT_TILED_D, OWN_LIGHT_BIN };
static const struct { u8 which, use, rp, n; const char* glsl; const char* what; } kVkOwn[] = {
    { VK_PASS_SSAO_HD,      OWN_ALWAYS,        0, 1, kVkSsaoHdFS,          "SSAO half depth" },
    { VK_PASS_SSAO_AO,      OWN_ALWAYS,        1, 1, kVkSsaoAoFS,          "SSAO occlusion" },
    { VK_PASS_SSAO_BLUR_H,  OWN_ALWAYS,        1, 1, kVkSsaoBlurHFS,       "SSAO blur h" },
    { VK_PASS_SSAO_BLUR_V,  OWN_ALWAYS,        1, 1, kVkSsaoBlurVFS,       "SSAO blur v" },
    { VK_PASS_SSAO_UP,      OWN_ALWAYS,        2, 1, kVkSsaoUp4FS,         "SSAO upsample" },
    { VK_PASS_SSAO_UPSC,    OWN_SCALED,        2, 1, kVkSsaoUpScFS,        "SSAO upsample (scaled)" },
    { VK_PASS_SSAO_UPSCS,   OWN_SCALED_STR,    2, 1, kVkSsaoUpScsFS,       "SSAO upsample (scaled, strength)" },
    { VK_PASS_SSAO_UPS,     OWN_STR,           2, 1, kVkSsaoUp4sFS,        "SSAO upsample (strength)" },
    { VK_PASS_POST_AO_HD,   OWN_HALF,          0, 1, kVkPostAoHdFS,        "[post] SSAO half: depth" },
    { VK_PASS_POST_AO1,     OWN_HALF_12,       1, 1, kVkPostAo1FS,         "[post] SSAO half (12)" },
    { VK_PASS_POST_AO2,     OWN_HALF_24,       1, 1, kVkPostAo2FS,         "[post] SSAO half (24)" },
    { VK_PASS_POST_AO_BH,   OWN_HALF,          1, 1, kVkPostAoBlurHFS,     "[post] SSAO half: blur h" },
    { VK_PASS_POST_AO_BV,   OWN_HALF,          1, 1, kVkPostAoBlurVFS,     "[post] SSAO half: blur v" },
    { VK_PASS_POST_AO_UP,   OWN_HALF,          2, 1, kVkPostAoUpFS,        "[post] SSAO half: to full size" },
    { VK_PASS_LFX_HD,       OWN_FULL,          0, 1, kVkLfxHdFS,           "SSAO full-res depth" },
    { VK_PASS_LFX_AO1,      OWN_FULL_12,       1, 1, kVkLfxAo1FS,          "SSAO full-res (12)" },
    { VK_PASS_LFX_AO2,      OWN_FULL_24,       1, 1, kVkLfxAo2FS,          "SSAO full-res (24)" },
    { VK_PASS_LFX_BLUR_H,   OWN_FULL,          1, 1, kVkLfxBlurHFS,        "SSAO full-res blur h" },
    { VK_PASS_LFX_BLUR_V,   OWN_FULL,          2, 1, kVkLfxBlurVFS,        "SSAO full-res blur v" },
    { VK_PASS_ZRGBA_D,      OWN_ZD,            2, 1, kVkDepthRgba8DFS,     "depth-as-RGBA8 (in place)" },
    { VK_PASS_ZRGBA_DN,     OWN_ZDN,           2, 1, kVkDepthRgba8DnFS,    "depth-as-RGBA8 (in place, no stencil)" },
    { VK_PASS_ZRGBA,        OWN_ZCOPY,         2, 1, kVkDepthRgba8FS,      "depth-as-RGBA8" },
    { VK_PASS_ZR32,         OWN_ZR32,          0, 1, kVkDepthR32FS,        "depth snapshot (in place)" },
    { VK_PASS_TONE,         OWN_TONE,          2, 1, kVkToneFS,            "tone" },
    { VK_PASS_LIGHT,        OWN_LIGHT,         3, 2, kVkLightFS,           "GPU light" },
    { VK_PASS_LIGHT_DITHER, OWN_LIGHT_D,       3, 2, kVkLightDitherFS,     "GPU light (dither)" },
    { VK_PASS_LIGHT_CULL,   OWN_LIGHT_TILED,   3, 2, kVkLightCullFS,       "GPU light (tiled)" },
    { VK_PASS_LIGHT_DITHER_CULL, OWN_LIGHT_TILED_D, 3, 2, kVkLightDitherCullFS, "GPU light (dither, tiled)" },
    { VK_PASS_LIGHT_TILE,   OWN_LIGHT_BIN,     4, 1, kVkLightTileFS,       "GPU light tiles" },
    { VK_PASS_LIGHT_BOX,    OWN_LIGHT_BIN,     5, 2, kVkLightBoxFS,        "GPU light boxes" },
};
#define VK_OWN_N (sizeof kVkOwn / sizeof kVkOwn[0])
static struct { int on, state; u32 at, frames; u64 ns; } s_own;   /* on: -1 off, 1 on; state: 0 before the first frame, 1 under way, 2 done */

/* 1 = the settings in effect draw with it. The same conditions as the passes' own (vk_eng_ssao_pass, vk_eng_light_pass,
 * vk_eng_depth_snapshot_rgba8, vk_lfx_tone); a wrong answer costs a pipeline nobody uses, or one made at first use. */
static int vk_own_wanted(int use)
{
    const int q = ps3_lightfx_get(PS3_LFX_SSAO), strength = ps3_lightfx_get(PS3_LFX_SSAO_STRENGTH) != 100;
    const int half = q >= 1 && rsx_post_knob(RSX_PK_SSAO_HALF), full = q >= 1 && !half;
    const int zd = !s_loop.on && s_ropt.zdirect, st = (VK_DS_ASPECT & VK_IMAGE_ASPECT_STENCIL_BIT) != 0;
    const int dither = ps3_lightfx_get(PS3_LFX_LIGHT_DITHER) != 0, old_light = !s_lcl.ok, tiled = old_light && vk_light_cull_mode();
    switch (use) {
    case OWN_ALWAYS:        return 1;
    case OWN_SCALED:        return s_res.on;
    case OWN_SCALED_STR:    return s_res.on && strength;
    case OWN_STR:           return !s_res.on && strength && !q;
    case OWN_HALF:          return half;
    case OWN_HALF_12:       return half && q < 2;
    case OWN_HALF_24:       return half && q >= 2;
    case OWN_FULL:          return full;
    case OWN_FULL_12:       return full && q < 2;
    case OWN_FULL_24:       return full && q >= 2;
    case OWN_ZD:            return zd && st;
    case OWN_ZDN:           return zd && !st;
    case OWN_ZCOPY:         return !zd;
    case OWN_ZR32:          return zd;
    case OWN_TONE:          return ps3_lightfx_get(PS3_LFX_TONE_SHADOWS) || ps3_lightfx_get(PS3_LFX_TONE_MIDTONES) ||
                                   ps3_lightfx_get(PS3_LFX_TONE_HIGHLIGHTS) || ps3_lightfx_get(PS3_LFX_CLARITY);
    case OWN_LIGHT:         return old_light;
    case OWN_LIGHT_D:       return old_light && dither;
    case OWN_LIGHT_TILED:   return tiled && !dither;
    case OWN_LIGHT_TILED_D: return tiled && dither;
    case OWN_LIGHT_BIN:     return tiled;
    default:                return 0;
    }
}
static VkRenderPass vk_own_rp(int rp)
{
    switch (rp) {
    case 0:  return vk_pass_render_pass(&s_lp.rp_r32f, VK_FORMAT_R32_SFLOAT, 1);
    case 1:  return vk_pass_render_pass(&s_lp.rp_r8, VK_FORMAT_R8_UNORM, 1);
    case 2:  return vk_pass_render_pass(&s_lp.rp_rgba8, VK_FORMAT_R8G8B8A8_UNORM, 1);
    case 3:  return vk_pass_render_pass(&s_lp.rp_light, VK_FORMAT_R8G8B8A8_UNORM, 2);
    case 4:  return vk_pass_render_pass(&s_lp.rp_mask, VK_FORMAT_R32G32_UINT, 1);
    default: return vk_pass_render_pass(&s_lp.rp_box, VK_FORMAT_R32G32B32A32_SFLOAT, 2);
    }
}

/* At the engine's start (vk_eng_init), before the first frame: the list, what the settings draw with first */
static void vk_own_begin(void)
{
    if (s_own.on) return;
    const char* e = getenv("PS3_VK_OWN_AHEAD");
    s_own.on = (e && *e == '0') || !rsx_hlsl_to_spirv_available() ? -1 : 1;
    fprintf(stderr, "[ahead] the port's own passes are made %s (PS3_VK_OWN_AHEAD)\n",
            s_own.on > 0 ? "before play, one a frame" : "at their first use");
    if (s_own.on < 0) return;
    rsx_glsl_ahead(kVkPassVS, RSX_SHADER_STAGE_VERTEX);          /* the first frame asks for it */
    rsx_glsl_ahead(kVkDepthWriteFS, RSX_SHADER_STAGE_FRAGMENT);
    for (int round = 0; round < 2; round++) {
        for (u32 k = 0; k < VK_OWN_N; k++) {
            if (kVkOwn[k].use >= OWN_LIGHT) { if (!round) continue; }   /* (which light pass draws is not known yet) */
            else if ((vk_own_wanted(kVkOwn[k].use) != 0) == (round != 0)) continue;
            rsx_glsl_ahead(kVkOwn[k].glsl, RSX_SHADER_STAGE_FRAGMENT);
        }
        vk_postfx_ahead_sources(round);
    }
    rsx_glsl_ahead(kPmvVS, RSX_SHADER_STAGE_VERTEX);             /* (pc/skin) made when a setting reads the vectors */
    rsx_glsl_ahead(kPmvFS, RSX_SHADER_STAGE_FRAGMENT);
    if (s_ms.n > 1u) {
        rsx_glsl_ahead(kVkMsCopyFS, RSX_SHADER_STAGE_FRAGMENT);
        rsx_glsl_ahead(kVkMsZCopyFS, RSX_SHADER_STAGE_FRAGMENT);
        rsx_glsl_ahead(kVkMsSCopyFS, RSX_SHADER_STAGE_FRAGMENT);
    }
    rsx_glsl_ahead_start();
}

static int vk_own_left(void) { return s_own.on > 0 && s_own.state != 2; }

/* one pipeline of the backend's passes: 1 = made one or its program is still being compiled, 0 = none is left */
static int vk_own_pass_step(void)
{
    for (; s_own.at < VK_OWN_N; s_own.at++) {
        const u32 w = kVkOwn[s_own.at].which;
        if (s_lp.pipe[w] || s_lp.failed[w] || !vk_own_wanted(kVkOwn[s_own.at].use)) continue;
        if (!rsx_glsl_ahead_ready(kVkOwn[s_own.at].glsl, RSX_SHADER_STAGE_FRAGMENT)) return 1;
        vk_pass_pipeline(w, kVkOwn[s_own.at].glsl, kVkOwn[s_own.at].what, vk_own_rp(kVkOwn[s_own.at].rp), kVkOwn[s_own.at].n);
        s_own.at++;
        return 1;
    }
    if (!s_zrs.pipe[0] && !s_zrs.failed[0] && vk_eng_depth_copyable()) {
        if (!rsx_glsl_ahead_ready(kVkDepthWriteFS, RSX_SHADER_STAGE_FRAGMENT)) return 1;
        vk_zrs_pipeline(0);
        return 1;
    }
    return 0;
}
static void vk_own_postfx_step(void)
{
    int r = vk_postfx_ahead_step(VK_NULL_HANDLE);
    if (r == 2) r = vk_begin() ? 0 : vk_postfx_ahead_step(s_vk.cmd);   /* the lookup textures' upload: into the next frame's commands */
    if (!r) s_own.state = 2;
}

/* At each present, on the backend's thread, between two frames */
static __attribute__((noinline)) void vk_own_tick(void)
{
    if (__builtin_expect(s_own.on <= 0 || s_own.state == 2, 1)) return;
    if (!s_vk.eng_active || !s_vk.device) return;
    if (!s_own.state) { s_own.state = 1; return; }               /* the first frame has its own work */
    const u64 t0 = ps3_ft_now();
    s_own.frames++;
    if (vk_pass_init()) { s_own.state = 2; return; }
    if (!vk_own_pass_step()) vk_up_direct(vk_own_postfx_step);   /* (the recorder reads the post chain's objects) */
    s_own.ns += ps3_ft_now() - t0;
    if (s_own.state == 2) {
        unsigned n = 0, ready = 0;
        unsigned long long hits = 0, waited = 0, own = 0;
        rsx_glsl_ahead_stats(&n, &ready, &hits, &waited, &own);
        fprintf(stderr, "[ahead] the port's own passes: ready after %u frames, %.1f ms of the draw thread in all; "
                "programs %u of %u compiled ahead, %llu taken, %llu waited for, %llu compiled at first use\n",
                s_own.frames, (double)s_own.ns / 1e6, ready, n, hits, waited, own);
    }
}
