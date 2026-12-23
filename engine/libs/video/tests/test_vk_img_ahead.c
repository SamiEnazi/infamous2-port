/* (hitch20) vk_img_ahead.inc without a game or a GPU.
 *
 * Sessions against a made-up driver and a fast clock: the first has no list and writes one; the second makes the list's
 * images at its title, hands them out by exact kind, creates nothing in the world's first frame, gives back what nobody
 * took and leaks nothing.
 *
 * The list worked out from the settings: at 1280x720 it is what a real first session wrote down (kCrowd), and at every
 * other size what the game's targets come to through the backend's and the engine's own rounding (img_ahead_px.h: those
 * functions, cut out of the sources by the .py). */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
#include "../rsx_draw_engine.h"
#include "../vk_postfx.h"
typedef struct vk_image { VkImage img; VkDeviceMemory mem; VkImageView view; VkFormat fmt; u32 w, h, levels;
                          VkImageUsageFlags usage; VkImageAspectFlags aspect; u8 alias, ia; } vk_image;
static struct { VkDevice device; u32 width, height; VkFormat depth_format; } s_vk = { (VkDevice)1, 1280, 720, VK_FORMAT_D32_SFLOAT_S8_UINT };
static struct { int on; u32 xn, xd, q; float s, sx; u32 gw, gh; } s_res = { 0, 12, 12, 12, 1, 1, 1280, 720 };
static struct { int on; u32 w, h; int dblit, hudz; } s_up;
static struct { int on, dead; struct { int n, q[6]; } d; } s_drs;
static struct { int on; } s_loop, s_aat;
static struct { int zdirect, fbf_in; } s_ropt = { 1, 1 };
static struct { u32 n; } s_ms = { 1 };
#define VK_DS_ASPECT 6
#include "img_ahead_px.h"
/* the engine's side and the other settings */
static rsx_eng_target_facts g_facts = { 8, 4, 0, 1, 0, 1, 1 };
static int g_ssao, g_half, g_aa = VK_POSTFX_AA_SMAA, g_upscaler; static float g_sharp = 0.1f;
void rsx_draw_engine_target_facts(rsx_eng_target_facts* f) { *f = g_facts; }
int vk_postfx_aa(void) { return g_aa; }
int vk_postfx_upscaler(void) { return g_upscaler; }
float vk_postfx_sharpen(void) { return g_sharp; }
static int vk_ip_wanted(void) { return 1; }
#define PS3_LFX_SSAO 0
static int ps3_lightfx_get(int k) { return g_ssao; }
#define RSX_PK_SSAO_HALF 0
static int rsx_post_knob(int k) { return g_half; }
static struct { int on; char dir[260]; } s_sc = { 1, "." };
static volatile long g_live, g_made, g_draws, g_full;
static DWORD g_drawthread; static volatile long g_made_here;
static u64 ps3_ft_now(void) { return (u64)GetTickCount64() * 1000000ull * 40ull + 1; }      /* 40 x as fast */
static u32 rsx_vulkan_backend_guest_draws(void) { return (u32)g_draws; }
static int vk_vram_budget(VkDeviceSize* u, VkDeviceSize* b) { *b = 1000; *u = g_full ? 900 : 100; return 1; }
static int vk_sc_join(char* o, size_t c, const char* d, const char* n) { return snprintf(o, c, "%s/%s", d, n) >= (int)c ? -1 : 0; }
static u8* vk_sc_read_all(const char* p, size_t* n)
{ FILE* f = fopen(p, "rb"); if (!f) return NULL; u8* b = malloc(65536); *n = fread(b, 1, 65535, f); fclose(f); return b; }
#define pvkDestroyImageView(d, v, a) ((void)(v))
#define pvkDestroyImage(d, v, a) ((void)(v))
static void fake_free(VkDeviceMemory m) { if (m) InterlockedDecrement(&g_live); }
#define pvkFreeMemory(d, m, a) fake_free(m)
static int vk_image_make(vk_image* im, VkFormat fmt, u32 w, u32 h, u32 levels, VkImageUsageFlags usage, VkImageAspectFlags aspect)
{
    const long n = InterlockedIncrement(&g_made);
    InterlockedIncrement(&g_live);
    if (GetCurrentThreadId() == g_drawthread) g_made_here++;
    memset(im, 0, sizeof *im);
    im->img = (VkImage)(uintptr_t)n; im->mem = (VkDeviceMemory)(uintptr_t)n; im->view = (VkImageView)(uintptr_t)n;
    im->fmt = fmt; im->w = w; im->h = h; im->levels = levels; im->usage = usage; im->aspect = aspect;
    return 0;
}
/* the ladder's side (vk_drs.inc) */
typedef struct { u32 gw, gh; VkFormat fmt; VkImageUsageFlags usage; VkImageAspectFlags aspect; int depth, separate, n; u32 q[4]; } vk_drs_spec;
typedef struct vk_drs_bank { vk_drs_spec sp; } vk_drs_bank;
static volatile long g_banks;
static int vk_drs_is_separate(u32 w, u32 h, VkFormat f) { return 1; }
static vk_drs_bank* vk_drs_build(const vk_drs_spec* sp)
{
    vk_drs_bank* b = calloc(1, sizeof *b); b->sp = *sp; InterlockedIncrement(&g_banks);
    if (GetCurrentThreadId() == g_drawthread) g_made_here++;
    return b;
}
static void vk_drs_bank_discard(vk_drs_bank* b) { free(b); InterlockedDecrement(&g_banks); }
#define VK_IMG_AHEAD_STORE
#include "../vk_img_ahead.inc"
#undef VK_IMG_AHEAD_STORE
#include "../vk_img_ahead.inc"
static int bad;
#define CHECK(c, ...) do { if (!(c)) { bad++; printf("  FAILED: " __VA_ARGS__); printf("\n"); } } while (0)
static vk_image g_im[160]; static int g_n;
static void create(VkFormat f, u32 w, u32 h, u32 usage, u32 aspect)       /* as vk_create_image_levels */
{
    vk_image* im = &g_im[g_n++];
    if (s_ia.on > 0 && vk_ia_take(im, f, w, h, usage, aspect)) { CHECK(im->fmt == f && im->w == w && im->h == h && im->usage == usage && im->ia, "the wrong kind"); return; }
    vk_image_make(im, f, w, h, 1, usage, aspect);
    if (s_ia.on > 0) { im->ia = 1; vk_ia_note(f, w, h, usage, aspect, 1); }
}
static void drop(int i) { vk_image* im = &g_im[i]; if (im->ia) vk_ia_note(im->fmt, im->w, im->h, im->usage, im->aspect, -1); fake_free(im->mem); memset(im, 0, sizeof *im); }
static u32 g_use = 0x1F;
static void title(int frames) { g_draws = 15; for (int i = 0; i < frames; i++) { vk_ia_tick(); if (i == 0) create(VK_FORMAT_R8G8B8A8_UNORM, 1280, 720, g_use, 1); Sleep(1); } }
/* the title until the list is made; a busy PC gets more frames */
static void title_until(u32 want) { title(200); for (int i = 0; i < 5000 && s_ia.made < want; i++) { vk_ia_tick(); Sleep(1); } }
static long world(int less)
{
    const long was = g_made_here;
    for (int i = 0; i < 6; i++) create(VK_FORMAT_R8G8B8A8_UNORM, 1280, 720, 0x1F, 1);
    for (int i = 0; i < 3; i++) create(VK_FORMAT_D32_SFLOAT_S8_UINT, 2048, 2048, 0x27, 6);
    if (!less) for (int i = 0; i < 4; i++) create(VK_FORMAT_R32_SFLOAT, 640, 360, 0x15, 1);
    VkImage a; VkDeviceMemory b; VkImageView c;
    if (vk_image_ahead_take(VK_FORMAT_R8G8_UNORM, 1280, 720, 0x14, &a, &b, &c)) fake_free(b);
    else { g_made_here++; vk_image_ahead_note(VK_FORMAT_R8G8_UNORM, 1280, 720, 0x14, 1); }
    g_draws = 6500;
    vk_ia_tick();
    return g_made_here - was;
}
/* ---- the list worked out from the settings ---- */
typedef struct { int bank, fmt; u32 w, h, usage, aspect, count; } kind;
typedef struct { kind k[96]; u32 n; } list;
static void add(list* l, int bank, int fmt, u32 w, u32 h, u32 usage, u32 aspect, u32 count)
{
    if (!count) return;
    for (u32 i = 0; i < l->n; i++) {
        kind* k = &l->k[i];
        if (k->bank == bank && k->fmt == fmt && k->w == w && k->h == h && k->usage == usage && k->aspect == aspect) { k->count += count; return; }
    }
    l->k[l->n++] = (kind){ bank, fmt, w, h, usage, aspect, count };
}
static void got(void* u, int bank, u32 count, VkFormat fmt, u32 w, u32 h, VkImageUsageFlags usage, VkImageAspectFlags aspect)
{ add((list*)u, bank, fmt, w, h, usage, aspect, count); }
static u32 total(const list* l) { u32 n = 0; for (u32 i = 0; i < l->n; i++) n += l->k[i].count; return n; }
static u32 count_of(const list* l, int bank, int fmt, u32 w, u32 h, u32 usage)
{ for (u32 i = 0; i < l->n; i++) if (l->k[i].bank == bank && l->k[i].fmt == fmt && l->k[i].w == w && l->k[i].h == h && l->k[i].usage == usage) return l->k[i].count; return 0; }
static int same(const list* a, const list* b, const char* what)
{
    int ok = 1;
    for (int side = 0; side < 2; side++) {
        const list *x = side ? b : a, *y = side ? a : b;
        for (u32 i = 0; i < x->n; i++) {
            const kind* k = &x->k[i];
            const u32 c = count_of(y, k->bank, k->fmt, k->w, k->h, k->usage);
            if (c != k->count && !(side && c)) { printf("  %s: %d %ux%u use %x bank %d: %s %u, the other %u\n", what, k->fmt, k->w, k->h, k->usage, k->bank, side ? "asked" : "listed", k->count, c); ok = 0; }
        }
    }
    return ok;
}
static void listed(list* l) { vk_ia_set c; vk_ia_settings(&c); l->n = 0; vk_ia_builtin(&c, got, l); }
/* pc-next, 2026-12-22, a new player's first ten seconds in a crowd at the defaults */
static const kind kCrowd[] = {
    { 0, 37, 1280, 720, 0x97, 1, 12 }, { 0, 130, 1280, 720, 0x27, 6, 15 }, { 0, 16, 160, 560, 6, 1, 1 }, { 0, 9, 64, 16, 6, 1, 1 },
    { 0, 100, 1280, 720, 0x16, 1, 3 }, { 0, 37, 2048, 2048, 0x97, 1, 1 }, { 0, 130, 2048, 2048, 0x27, 6, 1 }, { 0, 100, 2048, 2048, 0x16, 1, 8 },
    { 0, 100, 640, 360, 0x15, 1, 1 }, { 0, 9, 640, 360, 0x15, 1, 2 }, { 0, 37, 320, 180, 0x97, 1, 3 }, { 0, 37, 256, 256, 0x97, 1, 6 },
    { 0, 37, 1280, 180, 0x97, 1, 1 }, { 0, 37, 512, 288, 0x97, 1, 5 }, { 0, 37, 160, 90, 0x97, 1, 2 }, { 0, 37, 80, 45, 0x97, 1, 2 },
    { 0, 37, 40, 22, 0x97, 1, 2 }, { 0, 37, 20, 11, 0x97, 1, 2 }, { 0, 37, 1280, 720, 7, 1, 1 }, { 0, 16, 1280, 720, 0x14, 1, 1 },
    { 0, 37, 1280, 720, 0x14, 1, 1 }, { 0, 37, 1280, 720, 0x15, 1, 1 }, { 0, 37, 1280, 720, 0x11, 1, 1 } };
/* the creations themselves, as the backend's two functions do them, for the settings in the stand-ins above */
static void ask_color(list* l, u32 n, u32 w, u32 h, int keep)
{
    const int sc = !keep && vk_res_fits(w, h);
    add(l, sc && s_drs.on, 37, sc && !s_drs.on ? vk_res_px_x(w) : w, sc && !s_drs.on ? vk_res_px(h) : h, s_ropt.fbf_in ? 0x97 : 0x17, 1, n);
}
static void ask_depth(list* l, u32 n, u32 w, u32 h)
{
    const int sc = vk_res_fits(w, h);
    add(l, sc && s_drs.on, 130, sc && !s_drs.on ? vk_res_px_x(w) : w, sc && !s_drs.on ? vk_res_px(h) : h, s_ropt.zdirect ? 0x27 : 0x23, 6, n);
}
static void asked(list* l)
{
    const u32 fx = g_facts.fx_kq, sm = 256u * g_facts.shadow_kq, sn = s_ropt.zdirect && !s_loop.on ? 0x16 : 6;
    const u32 fw = eng_fxres_px(512, fx), fh = eng_fxres_px(288, fx), steps = s_drs.on ? (u32)s_drs.d.n : 1u;
    l->n = 0;
    ask_depth(l, fw > 1280 ? 14 : 15, 1280, 720);
    ask_depth(l, 1, sm > 1280 ? sm : 1280, sm > 720 ? sm : 720);
    ask_color(l, 1, sm, sm, 0);
    ask_color(l, 12, 1280, 720, 0);
    add(l, 0, 100, sm, sm, sn, 1, 8);
    ask_color(l, 1, 1280, 180, g_facts.glow); ask_color(l, 2, 320, 180, g_facts.glow); ask_color(l, 2, 160, 90, g_facts.glow);
    ask_color(l, 2, 80, 45, g_facts.glow); ask_color(l, 2, 40, 22, g_facts.glow); ask_color(l, 2, 20, 11, g_facts.glow);
    if (g_facts.dof && g_facts.glow && s_res.on) ask_color(l, 2, 320, 180, 0);
    ask_color(l, 6, 256, 256, 0);
    ask_color(l, fx == 4 ? 5 : 2, fw, fh, 0);
    if (g_facts.layer_kq) { const u32 w = eng_fxres_px(512, g_facts.layer_kq), h = eng_fxres_px(288, g_facts.layer_kq); ask_color(l, 1, w, h, 0); ask_depth(l, 1, w, h); }
    add(l, 0, 100, 640, 360, 0x15, 1, 1); add(l, 0, 9, 640, 360, 0x15, 1, 2);
    for (u32 k = 0; k < steps; k++) {
        const u32 w = s_drs.on ? vk_drs_px(1280, s_drs.d.q[k]) : vk_res_px_x(1280), h = s_drs.on ? vk_drs_px(720, s_drs.d.q[k]) : vk_res_px(720);
        add(l, 0, 100, w, h, sn, 1, k ? 1 : 3);
        if (g_ssao) { const u32 aw = g_half ? (w + 1) / 2 : w, ah = g_half ? (h + 1) / 2 : h; add(l, 0, 100, aw, ah, 0x15, 1, 1); add(l, 0, 9, aw, ah, 0x15, 1, 2); }
    }
    const u32 w = vk_res_px_x(1280), h = vk_res_px(720);
    if (s_up.on) { add(l, 0, 37, s_up.w, s_up.h, s_ropt.fbf_in ? 0x97 : 0x17, 1, 2); add(l, 0, 130, s_up.w, s_up.h, 0x22, 6, 1); }
    if (!s_drs.on) add(l, 0, 37, w, h, 7, 1, 1);
    if (!s_drs.on && !(s_up.on && g_upscaler)) {
        add(l, 0, 16, w, h, 0x14, 1, 1); add(l, 0, 37, w, h, 0x14, 1, 1); add(l, 0, 37, w, h, 0x15, 1, 1);
        if (!s_up.on) add(l, 0, 37, w, h, 0x11, 1, 1);
    }
    if (s_drs.on || !(s_up.on && g_upscaler)) { add(l, 0, 16, 160, 560, 6, 1, 1); add(l, 0, 9, 64, 16, 6, 1, 1); }
}
static void scale(u32 q) { s_res.on = q != 12; s_res.q = q; s_res.xn = q; s_res.xd = 12; }
static void split(u32 w, u32 h) { s_up.on = w != 0; s_up.w = w; s_up.h = h; s_up.dblit = 1; }
static void against(const char* what) { list a, b; listed(&a); asked(&b); printf("  %s: %u images of %u kinds\n", what, total(&a), a.n); CHECK(same(&a, &b, what), "%s", what); }
static void lists(void)
{
    list l, c = { .n = 0 };
    printf("the list worked out from the settings\n");
    for (u32 i = 0; i < sizeof kCrowd / sizeof kCrowd[0]; i++) c.k[c.n++] = kCrowd[i];
    listed(&l);
    CHECK(total(&c) == 73 && total(&l) == 72, "%u images, the run held %u", total(&l), total(&c));
    CHECK(count_of(&l, 0, 37, 320, 180, 0x97) == 2, "the fight's number of 320x180");
    for (u32 i = 0; i < c.n; i++) if (c.k[i].w == 320) c.k[i].count = 2;
    CHECK(same(&l, &c, "the run"), "1280x720 is not what the run held");
    against("1280x720");
    s_ropt.zdirect = 0; against("1280x720, no read-in-place"); s_ropt.zdirect = 1;
    s_loop.on = 1; against("1280x720, copies"); s_loop.on = 0;
    s_ropt.fbf_in = 0; against("1280x720, no input attachments"); s_ropt.fbf_in = 1;
    s_ms.n = 4; against("1280x720, 4 samples"); s_ms.n = 1;
    scale(18); against("1920x1080"); listed(&l);
    CHECK(count_of(&l, 0, 130, 1920, 1080, 0x27) == 15 && count_of(&l, 0, 37, 1920, 1080, 0x97) == 12 && !count_of(&l, 0, 130, 1280, 720, 0x27) &&
          count_of(&l, 0, 130, 2048, 2048, 0x27) == 1 && count_of(&l, 0, 37, 384, 384, 0x97) == 6 && count_of(&l, 0, 37, 768, 432, 0x97) == 5 &&
          count_of(&l, 0, 37, 320, 180, 0x97) == 2 && count_of(&l, 0, 100, 640, 360, 0x15) == 1, "1920x1080 by hand");
    scale(24); against("2560x1440");
    scale(36); against("3840x2160"); listed(&l);
    CHECK(count_of(&l, 0, 130, 3840, 2160, 0x27) == 15 && count_of(&l, 0, 37, 40, 22, 0x97) == 2, "3840x2160 by hand");
    s_res.xn = 45; s_res.xd = 16; against("3440x1440's width"); 
    /* what a player with everything up has: shadows x4, effects at the display's size with the soft layer, both occlusions */
    scale(18); g_facts = (rsx_eng_target_facts){ 16, 10, 5, 0, 1, 1, 1 };
    g_ssao = 2; g_half = 0; against("1920x1080, all up"); listed(&l);
    CHECK(count_of(&l, 0, 37, 1920, 1080, 0x97) == 14 && count_of(&l, 0, 37, 960, 540, 0x97) == 1 && count_of(&l, 0, 130, 960, 540, 0x27) == 1 &&
          count_of(&l, 0, 37, 60, 33, 0x97) == 2 && count_of(&l, 0, 130, 4096, 4096, 0x27) == 1 && count_of(&l, 0, 9, 1920, 1080, 0x15) == 2, "all up by hand");
    g_half = 1; g_facts.glow = 1; against("1920x1080, all up, half occlusion, glow at the PS3's size");
    g_facts = (rsx_eng_target_facts){ 4, 12, 6, 1, 0, 1, 1 }; g_ssao = 0; against("effects larger than the screen, shadows x1");
    g_facts = (rsx_eng_target_facts){ 8, 4, 0, 1, 0, 1, 1 };
    /* the split: a share of the window */
    scale(6); split(1280, 720); against("scale 1/2 of 1280x720");
    split(2560, 1440); scale(12); s_res.on = 1; against("scale 1/2 of 2560x1440");
    scale(8); split(1280, 720); against("scale 2/3 of 1280x720");
    scale(24); split(3840, 2160); against("scale 2/3 of 3840x2160");
    g_upscaler = 2; against("a temporal upscaler"); g_upscaler = 0;
    /* the Auto preset: 1920x1080 on a ladder of four */
    scale(18); split(1920, 1080); s_drs.on = 1; s_drs.d.n = 4; { const int q[4] = { 18, 16, 14, 12 }; memcpy(s_drs.d.q, q, sizeof q); }
    against("dynamic resolution"); listed(&l);
    CHECK(count_of(&l, 1, 130, 1280, 720, 0x27) == 15 && count_of(&l, 1, 37, 1280, 720, 0x97) == 12 && count_of(&l, 0, 100, 1493, 840, 0x16) == 1, "the ladder by hand");
    s_res.q = s_res.xn = 14; listed(&c); CHECK(same(&l, &c, "a step down"), "the step in use changes the list");
    memset(&s_drs, 0, sizeof s_drs); scale(12); split(0, 0);
    /* what the engine cannot say is left out, not guessed */
    g_facts = (rsx_eng_target_facts){ 8, 0, 0, -1, 0, 0, 0 }; listed(&l);
    CHECK(!count_of(&l, 0, 37, 512, 288, 0x97) && !count_of(&l, 0, 37, 20, 11, 0x97) && !count_of(&l, 0, 100, 640, 360, 0x15) &&
          count_of(&l, 0, 37, 1280, 720, 0x97) == 6 && count_of(&l, 0, 130, 1280, 720, 0x27) == 14, "own lists of targets, no passes");
    g_facts = (rsx_eng_target_facts){ 8, 4, 0, 1, 0, 1, 1 };
    g_aa = VK_POSTFX_AA_OFF; g_sharp = 0; listed(&l); CHECK(total(&l) == 72 - 7, "no chain: %u", total(&l));
    g_aa = VK_POSTFX_AA_SMAAT; s_aat.on = 1; listed(&l);
    CHECK(count_of(&l, 0, 97, 1280, 720, 0x14) == 2 && count_of(&l, 0, 37, 1280, 720, 0x14) == 3 && !count_of(&l, 0, 37, 1280, 720, 7), "SMAA with time, no sharpening");
    g_aa = VK_POSTFX_AA_SMAA; g_sharp = 0.1f; s_aat.on = 0;
}
/* the run's targets in play order: what a world of kCrowd creates */
static long crowd(void)
{
    const long was = g_made_here;
    for (u32 i = 0; i < sizeof kCrowd / sizeof kCrowd[0]; i++)
        for (u32 n = i ? 0 : 1; n < kCrowd[i].count; n++)            /* (the title holds one of the first kind) */
            create((VkFormat)kCrowd[i].fmt, kCrowd[i].w, kCrowd[i].h, kCrowd[i].usage, kCrowd[i].aspect);
    g_draws = 6500; vk_ia_tick();
    return g_made_here - was;
}
static void end(void) { while (g_n) drop(--g_n); vk_ia_stop(); memset(&s_ia, 0, sizeof s_ia); g_draws = 0; }
static void settle(void) { for (int i = 0; i < 300 && s_ia.alive; i++) Sleep(10); }
int main(void)
{
    g_drawthread = GetCurrentThreadId();
    remove("targets.lst");
    lists();
    _putenv("PS3_VK_TARGETS_BUILTIN=0");
    printf("session 1: no list\n");
    vk_ia_begin(); title(120);
    CHECK(s_ia.made == 0, "made %u without a list", s_ia.made);
    CHECK(world(0) == 14, "every image is the drawing thread's own");
    settle(); CHECK(!s_ia.alive, "the thread did not end"); end();
    CHECK(g_live == 0, "%ld images left", g_live);
    printf("session 2: the list\n");
    vk_ia_begin(); title_until(14);
    CHECK(s_ia.made == 14, "made %u, want 14 (the title holds one of the 15)", s_ia.made);
    { const long n = world(0); CHECK(n == 0, "%ld created in the world's first frame", n); }
    settle(); CHECK(s_ia.freed == 0, "%u given back", s_ia.freed); end();
    CHECK(g_live == 0, "%ld images left", g_live);
    printf("session 3: the world wants four fewer\n");
    vk_ia_begin(); title_until(14); CHECK(world(1) == 0, "created some");
    settle(); CHECK(s_ia.freed == 4, "%u given back, want 4", s_ia.freed); end();
    CHECK(g_live == 0, "%ld images left", g_live);
    printf("session 4: its list has one fewer, and the size changes in the game\n");
    vk_ia_begin(); title_until(13); CHECK(s_ia.made == 13, "made %u, want 13", s_ia.made);
    s_ia.drop = 1; settle(); CHECK(s_ia.freed == 13 && !s_ia.ne, "%u given back", s_ia.freed); end();
    CHECK(g_live == 0, "%ld images left", g_live);
    printf("session 5: other settings\n");
    s_vk.width = 1920; vk_ia_begin(); title(100); CHECK(s_ia.made == 0, "made %u", s_ia.made); end(); s_vk.width = 1280;
    printf("session 6: the card is full\n");
    g_full = 1; vk_ia_begin(); title(100); CHECK(s_ia.made == 0, "made %u", s_ia.made); end(); g_full = 0;
    printf("session 7: a broken file\n");
    { FILE* f = fopen("targets.lst", "wb"); char sig[400]; vk_ia_set c; vk_ia_settings(&c); vk_ia_sig(sig, sizeof sig, &c);
      fprintf(f, "%s\n%s\n9999 1 1 1f 1 1\n37 0 720 1f 1 1\n37 99999 720 1f 1 1\n37 1280 720 fffff 1 1\n37 1280 720 1f 1 4000000000\nnonsense\n37 1280 720 1f 1 2", VK_IA_MAGIC, sig); fclose(f); }
    vk_ia_begin(); title(100); CHECK(s_ia.made == 1, "made %u, want 1", s_ia.made); end();
    CHECK(g_live == 0, "%ld images left", g_live);
    printf("session 8: a new player: no list, the one worked out from the settings\n");
    remove("targets.lst"); _putenv("PS3_VK_TARGETS_BUILTIN="); g_use = 0x97;
    vk_ia_begin(); title_until(71); CHECK(s_ia.builtin && s_ia.made == 71, "made %u, want 71 (72, the title holds one)", s_ia.made);
    { const long n = crowd(); CHECK(n == 1, "%ld created in the world's first frame, want the third 320x180 only", n); }
    settle(); CHECK(s_ia.freed == 0, "%u given back", s_ia.freed); end();
    CHECK(g_live == 0, "%ld images left", g_live);
    printf("session 9: their own list: all of it\n");
    vk_ia_begin(); title_until(72); CHECK(!s_ia.builtin && s_ia.made == 72, "made %u, want 72", s_ia.made);
    { const long n = crowd(); CHECK(n == 0, "%ld created in the world's first frame", n); }
    settle(); end();
    printf("session 10: another setting: worked out again, and its own numbers written down\n");
    scale(18); g_use = 0x1F;
    vk_ia_begin(); title_until(72); CHECK(s_ia.builtin && s_ia.made == 72, "made %u, want 72", s_ia.made);
    world(0); settle(); CHECK(s_ia.freed > 50, "%u given back", s_ia.freed); end(); scale(12);
    { size_t n; u8* t = vk_sc_read_all("targets.lst", &n); t[n] = 0;
      CHECK(strstr((char*)t, "scale 1 18/12") && !strstr((char*)t, "1920 1080"), "what nobody took is on the list:\n%s", t); free(t); }
    CHECK(g_live == 0, "%ld images left", g_live);
    printf("session 11: dynamic resolution\n");
    remove("targets.lst"); scale(18); split(1920, 1080); s_drs.on = 1; s_drs.d.n = 3; s_drs.d.q[0] = 18; s_drs.d.q[1] = 15; s_drs.d.q[2] = 12;
    for (int round = 0; round < 3; round++) {
        struct vk_drs_bank* b[40]; int nb = 0;
        vk_ia_begin(); title(200); for (int i = 0; i < 5000 && s_ia.nb < (round ? 27u : 38u); i++) { vk_ia_tick(); Sleep(1); }
        CHECK(s_ia.nb == (round ? 27u : 38u) && s_ia.builtin == !round, "round %d: %u banks", round, s_ia.nb);
        for (int i = 0; i < 27; i++) {
            const int z = i < 15;
            b[nb] = vk_ia_bank_take(z ? 130 : 37, 1280, 720, z ? 0x27 : 0x97, z ? 6 : 1, 3, s_drs.d.q);
            CHECK(b[nb] && b[nb]->sp.depth == z && b[nb]->sp.n == 3 && b[nb]->sp.q[1] == 15 && b[nb]->sp.gw == 1280, "bank %d", i);
            vk_ia_bank_note(z ? 130 : 37, 1280, 720, z ? 0x27 : 0x97, z ? 6 : 1, 1, 0); nb++;
            if (round == 2 && i == 9) { s_drs.d.n = 2; CHECK(!vk_ia_bank_take(130, 1280, 720, 0x27, 6, 2, s_drs.d.q), "a bank of another ladder"); s_drs.d.n = 3; break; }
        }
        CHECK(!vk_ia_bank_take(37, 640, 360, 0x97, 1, 3, s_drs.d.q), "a bank nobody made");
        if (round == 2) { for (int i = 0; i < 500 && s_ia.nb; i++) Sleep(5); CHECK(!s_ia.nb && !s_ia.world_ns, "the other ladder's banks are kept"); }
        g_draws = 6500; vk_ia_tick(); settle();
        while (nb) vk_drs_bank_discard(b[--nb]);
        end();
        CHECK(g_banks == 0 && g_live == 0, "%ld banks, %ld images left", g_banks, g_live);
    }
    memset(&s_drs, 0, sizeof s_drs); scale(12); split(0, 0);
    _putenv("PS3_VK_TARGETS_AHEAD=0");
    vk_ia_begin(); title(80); CHECK(s_ia.on < 0 && !s_ia.alive && world(0) == 14, "the switch"); 
    remove("targets.lst");
    printf(bad ? "FAILED: %d\n" : "ok\n", bad);
    return bad != 0;
}
