/* (hitch20) The kept shader texts (vk_text_ahead.inc, rsx_eng_text_key) over every recipe the port ships, offline.
 *
 *   test_vk_text_ahead <all_shaders.xpps of the player's own copy> <shaders.xrc>
 *
 * 1. Two recipes with the same key have the same two texts, constants and framebuffer-fetch units: the key leaves
 *    nothing out that a text is made from. 2. Every recipe is found again after the harvest, with its own texts and the
 *    keys that were put in, also when its render state differs in what no text reads. 3. A changed setting finds nothing. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "ps3emu/ps3types.h"
#include "rsx_draw_engine.h"
#include "rsx_fp_decompiler.h"
typedef struct { u64 a, b; } vk_sc_key;
typedef struct { vk_sc_key k; u32 n; u32* w; } vk_scp_ent;
typedef struct { VkShaderModule vs, fs, fs_neg; vk_sc_key key[3]; u8 key_ok; } vk_eng_pipe;
#define VK_SPV_WORDS 16u
#define VK_SC_SEED_A 1469598103934665603ull
#define VK_LOG(...) printf(__VA_ARGS__)
#define PS3_FT_ON() 0
#define PS3_FT_COMPILE 0
#define ps3_ft_span(...) ((void)0)
static u64 now_ns(void) { LARGE_INTEGER c, f; QueryPerformanceCounter(&c); QueryPerformanceFrequency(&f); return (u64)((double)c.QuadPart * 1e9 / (double)f.QuadPart); }
#define ps3_ft_now() now_ns()
static struct { u32 spv[VK_SPV_WORDS]; } s_g;
static struct { unsigned long long hits; } s_sc;
static struct { VkDevice device; } s_vk;
static u64 vk_fnv1a64(const void* d, size_t n, u64 h) { const u8* p = d; for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ull; return h; }
static u32 g_words[4] = { 0x07230203u, 1, 2, 3 };
static vk_sc_key g_lost; static int g_live;
static const vk_scp_ent* vk_scp_get(vk_sc_key k) { static vk_scp_ent e; if (k.a == g_lost.a) return NULL; e.k = k; e.n = 4; e.w = g_words; return &e; }
typedef struct { vk_sc_key k; u32 n; u32* w; } vk_sc_mem_ent;   /* the session's own memory: nothing in it here */
static const vk_sc_mem_ent* vk_sc_mem_get(vk_sc_key k) { (void)k; return NULL; }
static int vk_sc_async_on(void) { return 0; }
static void vk_sc_mem_put(vk_sc_key k, const u32* w, u32 n) { (void)k; (void)w; (void)n; }
static int vk_pw_spv_get(vk_sc_key k, u32* w, u32 max, u32* n) { (void)k; (void)w; (void)max; (void)n; return 0; }
static VkResult fake_mod(const VkShaderModuleCreateInfo* ci, VkShaderModule* m) { g_live++; *m = (VkShaderModule)(uintptr_t)(ci->codeSize); return VK_SUCCESS; }
#define pvkCreateShaderModule(d, ci, a, m) fake_mod(ci, m)
#define pvkDestroyShaderModule(d, m, a) (g_live--)
#include "../vk_text_ahead.inc"

static unsigned char* slurp(const char* p, size_t* n)
{
    FILE* f = fopen(p, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long l = ftell(f); fseek(f, 0, SEEK_SET);
    unsigned char* b = (unsigned char*)malloc((size_t)l + 1);
    *n = b ? fread(b, 1, (size_t)l, f) : 0;
    fclose(f);
    return b;
}
#define CAP (256u * 1024u)
static int bad;
#define CHECK(c, ...) do { if (!(c) && bad++ < 12) { printf("  FAILED: " __VA_ARGS__); printf("\n"); } } while (0)
int main(int argc, char** argv)
{
    if (argc < 3) return 2;
    size_t nf = 0, nx = 0;
    unsigned char *f = slurp(argv[1], &nf), *x = slurp(argv[2], &nx);
    if (!f || !x || nx < 40 || memcmp(x, "PS3RVKXR", 8)) { printf("cannot read the two files\n"); return 2; }
    unsigned bsz, cnt, nfp, nvp; memcpy(&bsz, x + 12, 4); memcpy(&cnt, x + 16, 4);
    rsx_eng_harvest* hv = rsx_eng_harvest_open(f, (unsigned)nf, &nfp, &nvp);
    printf("recipes %u (blob %u, this build %u), programs in the file: %u fragment, %u vertex\n", cnt, bsz, rsx_eng_xlate_size(), nfp, nvp);
    if (!hv || bsz != rsx_eng_xlate_size()) return 2;
    char *vs = malloc(CAP), *ps = malloc(CAP), *tmp = malloc(CAP);
    const size_t rec = 40 + bsz;
    unsigned made = 0, none = 0, shared = 0;
    u64 t_make = 0, t_find = 0, t_worst = 0;
    for (int pass = 0; pass < 2; pass++) {
        if (pass) vk_ta_publish();
        for (unsigned i = 0; i < cnt && 40 + (i + 1) * rec <= nx; i++) {
            const u8* b = x + 40 + i * rec + 40;
            rsx_be_render_state rs; u32 info[2]; u64 k[2];
            const u64 t0 = now_ns();
            if (rsx_eng_harvest_text_info(hv, b, bsz, 0, vs, CAP, ps, CAP, tmp, &rs, info) != 1) { none += !pass; continue; }
            const u64 t1 = now_ns();
            CHECK(rsx_eng_text_key(b, bsz, k) == 1, "recipe %u has no key", i);
            if (!pass) {
                made++; t_make += t1 - t0; if (t1 - t0 > t_worst) t_worst = t1 - t0;
                const vk_ta_ent* e = vk_ta_find(k);
                if (e) { shared++; CHECK(!strcmp(s_ta.t[e->vs - 1].s, vs) && !strcmp(s_ta.t[e->ps - 1].s, ps) && e->nconst == info[0] && e->fbf == info[1],
                                         "recipe %u: the same key, another text", i); }
                const vk_sc_key kv = { vk_fnv1a64(vs, strlen(vs), 1), 1 }, kf = { vk_fnv1a64(ps, strlen(ps), 2), 2 }, kn = { 3, 3 };
                vk_ta_add(k, vs, ps, info, i % 7u == 0, -1, kv, kf, kn);
            } else {
                rsx_eng_ready_text o;
                const u64 t2 = now_ns();
                const int r = vk_ta_ready(b, bsz, &o);
                t_find += now_ns() - t2;
                CHECK(r && !strcmp(o.vs, vs) && !strcmp(o.ps, ps) && o.nconst == info[0] && o.fbf == info[1], "recipe %u is not found as it was", i);
                CHECK(r && s_ta.cur->kv.a == vk_fnv1a64(vs, strlen(vs), 1) && s_ta.cur->kf.a == vk_fnv1a64(ps, strlen(ps), 2), "recipe %u: other keys", i);
            }
        }
    }
    printf("texts made %u (%.3f ms each, worst %.1f ms), not in the file %u; keys shared %u; found again in %.2f us each\n", made,
           (double)t_make / 1e6 / made, (double)t_worst / 1e6, none, shared, (double)t_find / 1e3 / made);
    {   /* the modules, and one whose words are not in memory */
        const u8* b = x + 40 + 40; rsx_eng_ready_text o; vk_eng_pipe P; memset(&P, 0, sizeof P);
        CHECK(vk_ta_ready(b, bsz, &o) && !vk_ta_modules(s_ta.cur, &P) && P.key_ok == (s_ta.cur->sbl ? 7u : 3u) && P.fs, "modules");
        g_live = 0; memset(&P, 0, sizeof P); g_lost = s_ta.cur->kf;
        CHECK(vk_ta_modules(s_ta.cur, &P) == -1 && !g_live && !P.vs && !P.fs && !P.key_ok, "a missing module: %d left", g_live);
        rsx_fp_alpha_aa_set(1, 0);
        CHECK(!vk_ta_ready(b, bsz, &o) && !s_ta.cur, "a text of another setting was given out");
        rsx_fp_alpha_aa_set(0, 0);
        CHECK(vk_ta_ready(b, bsz, &o), "not found with the setting back");
        rsx_fp_set_shadow_soft(2); CHECK(!vk_ta_ready(b, bsz, &o), "soft shadows"); rsx_fp_set_shadow_soft(0);
        CHECK(!vk_ta_ready(b, bsz - 8u, &o), "a blob of another size");
    }
    printf(bad ? "FAILED: %d\n" : "ok\n", bad);
    rsx_eng_harvest_close(hv);
    return bad != 0;
}
