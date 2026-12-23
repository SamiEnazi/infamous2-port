/* (pc-city) Every real program pair through the bindless rewrites (vk_bindless_hlsl.h) and glslang, offline.
 *
 *   test_vk_bindless_all <all_shaders.xpps of the player's own copy> <shaders.xrc> [<dump dir>]
 *
 * The recipes the port ships (assets/pipelines/shaders.xrc) name the program pairs the game draws with; their
 * microcode is in the game's shader file; the draw engine makes the same HLSL the backend gets from the two
 * (rsx_eng_harvest_text). Both texts then go through vk_bl_vs_hlsl_why / vk_bl_fs_hlsl_why and the twin through
 * glslang; the refusals are counted by reason. No game run, no GPU; nothing of the game is kept. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ps3emu/ps3types.h"
#include "rsx_draw_engine.h"
#include "rsx_shader_spirv.h"
#include "../vk_bindless_hlsl.h"

static unsigned char* slurp(const char* p, size_t* n)
{
    FILE* f = fopen(p, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long l = ftell(f); fseek(f, 0, SEEK_SET);
    unsigned char* b = (unsigned char*)malloc((size_t)l + 1);
    *n = b ? fread(b, 1, (size_t)l, f) : 0;
    fclose(f);
    if (b) b[*n] = 0;
    return b;
}
static struct { char why[96]; unsigned n; } s_why[128];
static unsigned s_nwhy;
static void count(const char* stage, const char* why)
{
    char k[96]; snprintf(k, sizeof k, "%s: %s", stage, why);
    for (unsigned i = 0; i < s_nwhy; i++) if (!strcmp(s_why[i].why, k)) { s_why[i].n++; return; }
    if (s_nwhy < 128) { snprintf(s_why[s_nwhy].why, sizeof s_why[0].why, "%s", k); s_why[s_nwhy++].n = 1; }
}
static void dump(const char* dir, unsigned i, const char* tag, const char* text)
{
    char p[1024]; snprintf(p, sizeof p, "%s/%04u_%s.hlsl", dir, i, tag);
    FILE* f = fopen(p, "wb"); if (f) { fputs(text, f); fclose(f); }
}
static unsigned s_spv[1 << 18];
static int compiles(const char* hlsl, int stage)
{
    unsigned n = 0; char log[2048] = { 0 }; static unsigned said;
    const int r = rsx_hlsl_to_spirv(hlsl, stage, s_spv, (unsigned)(sizeof s_spv / sizeof s_spv[0]), &n, log, sizeof log);
    if (!r && n) return 1;
    if (said++ < 4) printf("glslang: %s\n", log);
    return 0;
}
#define CAP (1024u * 1024u)
int main(int argc, char** argv)
{
    if (argc < 3) { printf("usage: test_vk_bindless_all <all_shaders.xpps> <shaders.xrc> [dump dir]\n"); return 2; }
    size_t nf = 0, nx = 0;
    unsigned char *f = slurp(argv[1], &nf), *x = slurp(argv[2], &nx);
    if (!f || !x || nx < 40 || memcmp(x, "PS3RVKXR", 8)) { printf("cannot read the two files\n"); return 2; }
    unsigned bsz, cnt; memcpy(&bsz, x + 12, 4); memcpy(&cnt, x + 16, 4);
    unsigned nfp = 0, nvp = 0;
    rsx_eng_harvest* hv = rsx_eng_harvest_open(f, (unsigned)nf, &nfp, &nvp);
    printf("recipes %u (blob %u, this build %u), programs in the file: %u fragment, %u vertex\n", cnt, bsz, rsx_eng_xlate_size(), nfp, nvp);
    if (!hv || bsz != rsx_eng_xlate_size()) return 2;
    char *vs = malloc(CAP), *ps = malloc(CAP), *tmp = malloc(CAP);
    unsigned made = 0, twin = 0, no_text = 0, spv_fail = 0;
    const size_t rec = 40 + bsz;
    for (unsigned i = 0; i < cnt && 40 + (i + 1) * rec <= nx; i++) {
        rsx_be_render_state rs;
        if (rsx_eng_harvest_text(hv, x + 40 + i * rec + 40, bsz, 0, vs, CAP, ps, CAP, tmp, &rs) != 1) { no_text++; continue; }
        const char *wv = NULL, *wf = NULL;
        char* tv = vk_bl_vs_hlsl_why(vs, &wv);
        char* tf = vk_bl_fs_hlsl_why(ps, 4096, 256, &wf);
        made++;
        if (!tv) count("vertex", wv);
        if (!tf) count("fragment", wf);
        if (argc > 3) { dump(argv[3], i, "vs", vs); dump(argv[3], i, "fs", ps); if (tf) dump(argv[3], i, "fsbl", tf); }
        if (tv && tf) {
                    const int okv = compiles(tv, RSX_SHADER_STAGE_VERTEX), okf = okv && compiles(tf, RSX_SHADER_STAGE_FRAGMENT);
                    if (okv && okf) twin++; else { spv_fail++; count("glslang", okv ? "fragment twin" : "vertex twin"); }
        }
        free(tv); free(tf);
    }
    printf("texts made %u, not in the file %u; bindless twins %u of %u, glslang failures %u\n", made, no_text, twin, made, spv_fail);
    for (unsigned i = 0; i < s_nwhy; i++) printf("  refused  %5u  %s\n", s_why[i].n, s_why[i].why);
    rsx_eng_harvest_close(hv);
    return spv_fail ? 1 : 0;
}
