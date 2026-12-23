/* (city) The city's shader texts (pc_city_hlsl.h) through glslang, offline: every program pair the shipped recipes name,
 * made from the player's own shader file as the backend gets it (test_vk_bindless_all.c does the same for the bindless
 * twins). No game run, no GPU; nothing of the game is kept.
 *
 *   test_pc_city_hlsl <all_shaders.xpps of the player's own copy> <shaders.xrc> [<dump dir>]
 *
 * The class of a program (which register holds what) is the game's data and not in these files: the registers get their
 * sources by a rule here: the four of the position's chain are the MVP rows, the others take the kinds in turn, so that each
 * kind of source and each vertex format is compiled in many programs. Checked in the SPIR-V: the inputs' locations and
 * types, that nothing of set 0 is read, and the push constants' size. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ps3emu/ps3types.h"
#include "rsx_draw_engine.h"
#include "rsx_shader_spirv.h"
#include "../pc_city_hlsl.h"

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
static unsigned s_spv[1 << 18], s_nspv;
static int compiles(const char* hlsl, int stage)
{
    char log[2048] = { 0 }; static unsigned said;
    s_nspv = 0;
    const int r = rsx_hlsl_to_spirv(hlsl, stage, s_spv, (unsigned)(sizeof s_spv / sizeof s_spv[0]), &s_nspv, log, sizeof log);
    if (!r && s_nspv) return 1;
    if (said++ < 4) printf("glslang: %s\n", log);
    return 0;
}

/* ---- the SPIR-V: what the pipeline's own layout and vertex input have to match ---------------------------------------------- */
#define IDS 65536u
static struct { unsigned op, a, b, c; int loc, set, bind, builtin; } s_id[IDS];
static const char* check_vs(const struct city_vs_info* v)
{
    memset(s_id, 0, sizeof s_id);
    for (unsigned i = 0; i < IDS; i++) s_id[i].loc = s_id[i].set = s_id[i].bind = s_id[i].builtin = -1;
    unsigned push = 0;
    if (s_nspv < 5 || s_spv[3] > IDS) return "ids";
    for (unsigned at = 5; at < s_nspv; at += s_spv[at] >> 16) {
        const unsigned op = s_spv[at] & 0xFFFFu, n = s_spv[at] >> 16, *w = s_spv + at;
        if (!n) return "words";
        if (op == 71 && n >= 4) {           /* OpDecorate */
            if (w[2] == 30) s_id[w[1]].loc = (int)w[3]; if (w[2] == 34) s_id[w[1]].set = (int)w[3];
            if (w[2] == 33) s_id[w[1]].bind = (int)w[3]; if (w[2] == 11) s_id[w[1]].builtin = (int)w[3];
        } else if (op == 21 || op == 22 || op == 23 || op == 32) {      /* int, float, vector, pointer */
            s_id[w[1]].op = op; s_id[w[1]].a = w[2]; s_id[w[1]].b = n > 3 ? w[3] : 0;
        } else if (op == 59) { s_id[w[2]].op = op; s_id[w[2]].a = w[1]; s_id[w[2]].b = w[3]; }      /* variable: type, class */
        else if (op == 72 && n >= 5 && w[3] == 35) { if (w[4] + 16u > push) push = w[4] + 16u; }  /* a member's offset */
    }
    unsigned seen = 0;
    for (unsigned i = 0; i < IDS; i++) {
        if (s_id[i].op != 59) continue;
        if (s_id[i].b == 1u) {              /* Input */
            if (s_id[i].builtin >= 0) continue;
            if (s_id[i].loc < 0 || (unsigned)s_id[i].loc >= v->n) return "an input at no known location";
            const unsigned t = s_id[s_id[i].a].b, vec = s_id[t].op == 23, base = vec ? s_id[t].a : t, wide = vec ? s_id[t].b : 1u;
            const unsigned f = v->in[s_id[i].loc].fmt, pos = v->in[s_id[i].loc].attr == 0;
            const int want_uint = f == CITY_F_CMP, want_int = pos && f == CITY_F_SNORM16X4;
            if (want_uint ? (s_id[base].op != 21 || s_id[base].b || wide != 1) : want_int ? (s_id[base].op != 21 || !s_id[base].b || wide != 4)
                          : (s_id[base].op != 22 || wide != 4)) return "an input of another type";
            seen |= 1u << s_id[i].loc;
        } else if (s_id[i].set >= 0 || s_id[i].bind >= 0) {
            if (s_id[i].set != 1 || s_id[i].bind > 5) return "a binding outside set 1";
        }
    }
    (void)seen;
    if (push > CITY_PUSH_BYTES && push > 128u) return "push constants";
    return NULL;
}
#define CAP (1024u * 1024u)
static int cmp_u(const void* a, const void* b) { return *(const int*)a - *(const int*)b; }
int main(int argc, char** argv)
{
    if (argc < 3) { printf("usage: test_pc_city_hlsl <all_shaders.xpps> <shaders.xrc> [dump dir]\n"); return 2; }
    size_t nf = 0, nx = 0;
    unsigned char *f = slurp(argv[1], &nf), *x = slurp(argv[2], &nx);
    if (!f || !x || nx < 40 || memcmp(x, "PS3RVKXR", 8)) { printf("cannot read the two files\n"); return 2; }
    unsigned bsz, cnt; memcpy(&bsz, x + 12, 4); memcpy(&cnt, x + 16, 4);
    unsigned nfp = 0, nvp = 0;
    rsx_eng_harvest* hv = rsx_eng_harvest_open(f, (unsigned)nf, &nfp, &nvp);
    if (!hv || bsz != rsx_eng_xlate_size()) { printf("the recipes are another build's\n"); return 2; }
    char *vs = malloc(CAP), *ps = malloc(CAP), *tmp = malloc(CAP);
    unsigned made = 0, vsok = 0, std = 0, both = 0, bl = 0, alpha = 0, bad = 0;
    const size_t rec = 40 + bsz;
    if (!compiles(k_city_depth_vs, RSX_SHADER_STAGE_VERTEX)) { printf("the depth-only program does not compile\n"); bad++; }
    else { struct city_vs_info none = { 0 }; const char* w = check_vs(&none); if (w) { printf("the depth-only program: %s\n", w); bad++; } }
    for (unsigned i = 0; i < cnt && 40 + (i + 1) * rec <= nx; i++) {
        rsx_be_render_state rs;
        if (rsx_eng_harvest_text(hv, x + 40 + i * rec + 40, bsz, 0, vs, CAP, ps, CAP, tmp, &rs) != 1) continue;
        made++;
        /* a class for it */
        struct city_shader S; memset(&S, 0, sizeof S);
        struct city_layout L; memset(&L, 0, sizeof L);
        S.pass = i & 1u; S.flags = i >> 1 & 1u;
        int slot[512], ns = 0;
        for (const char* q = strstr(vs, "VSOutput main("); q && (q = strstr(q, "vp_c[")); q++) {
            const int c = atoi(q + 5); int k; for (k = 0; k < ns; k++) if (slot[k] == c) break;
            if (k == ns && ns < 512) slot[ns++] = c;
        }
        qsort(slot, (size_t)ns, sizeof slot[0], cmp_u);
        int m0 = -1;                                    /* c[m0 .. m0 + 3]: x, y, z, 1 */
        for (int k = 0; k < ns && m0 < 0; k++) {
            char t[3][64]; int all = 1;
            for (int c = 0; c < 3; c++) { snprintf(t[c], sizeof t[c], "vp_mul(((v[0]).%c%c%c%c),((vp_c[%d]).xyzw))", "xyz"[c], "xyz"[c], "xyz"[c], "xyz"[c], slot[k] + c); all &= strstr(vs, t[c]) != NULL; }
            snprintf(t[0], sizeof t[0], "(vp_c[%d]).xyzw)", slot[k] + 3);
            if (all && strstr(vs, t[0])) m0 = slot[k];
        }
        static const struct { uint8_t kind, rows; } K[] = { { CITY_C_WORLD, 4 }, { CITY_C_NORMAL, 3 }, { CITY_C_INVTRANS, 3 }, { CITY_C_VIEWPROJ, 4 }, { CITY_C_MATERIAL, 9 }, { CITY_C_CELL, 9 } };
        unsigned turn = i;
        if (ns > 64) { count("vertex", "more than 64 constants"); continue; }
        for (int k = 0; k < ns; k++) {
            S.slot[S.ncon] = (uint16_t)slot[k];
            if (m0 >= 0 && slot[k] >= m0 && slot[k] < m0 + 4) S.con[S.ncon] = (struct city_const){ CITY_C_MVP, (uint8_t)(slot[k] - m0) };
            else { const unsigned q = turn++ % 6u; S.con[S.ncon] = (struct city_const){ K[q].kind, (uint8_t)(turn / 6u % K[q].rows) }; }
            S.ncon++;
        }
        static const uint8_t F[] = { CITY_F_FLOAT16X2, CITY_F_CMP, CITY_F_UNORM8X4, CITY_F_FLOAT16X4, CITY_F_SNORM16X4, CITY_F_FLOAT32X2, CITY_F_FLOAT32X4, CITY_F_FLOAT32X3 };
        for (int a = 0; a < 16; a++) {
            char t[24]; snprintf(t, sizeof t, " a%d:ATTR%d;", a, a);
            if (!strstr(vs, t) || L.nattr == PC_CITY_ATTRS) continue;
            L.a[L.nattr] = (struct city_attr){ (uint8_t)a, a ? F[(i + (unsigned)a) & 7u] : i % 3u ? CITY_F_SNORM16X4 : CITY_F_FLOAT32X3, (uint8_t)(L.nattr * 16u), 0 }; L.nattr++;
        }
        L.stride = L.nattr * 16u;
        struct city_vs_info info; const char* why = NULL; uint32_t fl = 0;
        char* cv = city_vs_hlsl(vs, &S, &L, &info, &why);
        if (!cv) count("vertex", why);
        else {
            if (argc > 3) dump(argv[3], i, "cityvs", cv);
            if (!compiles(cv, RSX_SHADER_STAGE_VERTEX)) { bad++; count("glslang", "vertex"); if (argc <= 3) printf("(pair %u)\n", i); }
            else if ((why = check_vs(&info)) != NULL) { bad++; count("vertex SPIR-V", why); }
            else vsok++;
            if (m0 >= 0 && !info.pos) count("position", "MVP rows, but not the plain chain: no depth-first pass");
            std += info.pos;
        }
        const char* rf = city_fs_refused(ps, &fl);
        if (rf) count("fragment", rf);
        else {
            alpha += fl != 0;
            char* tf = vk_bl_fs_hlsl_why(ps, 4096, 256, &why);
            if (tf) bl++; else count("fragment, bindless", why);
            if (cv && tf) both++;
            free(tf);
        }
        free(cv);
    }
    printf("pairs %u; the city's vertex program: %u right (%u with the shared position); pairs with both, bindless: %u; fragment programs fit bindless %u, may drop pixels %u; failures %u\n",
           made, vsok, std, both, bl, alpha, bad);
    for (unsigned i = 0; i < s_nwhy; i++) printf("  %5u  %s\n", s_why[i].n, s_why[i].why);
    rsx_eng_harvest_close(hv);
    if (!made || !vsok) bad++;
    return bad ? 1 : 0;
}
