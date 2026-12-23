/*
 * (gfx2, 2026-12-19) PS3_VK_BINDLESS: the program texts of a BINDLESS DRAW TWIN (vk_bindless.inc). Text only (no
 * Vulkan): the backend includes it, and so does tests/test_vk_bindless.c, which puts both rewrites through glslang.
 *
 * A draw twin (vk_dmerge.inc, PS3_PC_DMERGE bit 1) reads its vertex constants from the uniform arena as a storage
 * buffer by instance index; its fragment program still read its constants and textures through set 0, so every draw
 * whose textures or fragment window differed from the one before bound set 0 again (~750 binds a frame on the crowd
 * route, each ending the open indirect-count run). The bindless twin reads everything through the instance index:
 *
 *   firstInstance = the draw's ROW 0 in the arena: (vertex window row, fragment window row, slots row, viewport tail row)
 *                   as uint4 ((pc_draws) the tail by its own row, with the constant rows from VK_BL_VSC_HI up below it
 *                   -- c[n] at tail - (512 - n), where they stand in a whole window too: the draws of a batch share
 *                   one such block, and a draw's own window is only the object rows its program reads);
 *   slots row: 4 rows, unit u's word at [u / 4][u % 4] = texture slot | sampler slot << 16;
 *   set 1 binding 0: the arena as StructuredBuffer<uint4> (vertex and fragment stages);
 *   set 2: Texture2D[nt] at VK_BL_VIEW_BINDING, SamplerState[ns] at VK_BL_SMP_BINDING, by slot (vk_bindless.inc).
 *
 * The vertex twin passes its instance index to the fragment program as a flat varying (dm_t, the location after
 * TEXCOORD9: the fragment program declares TEXCOORD8 / 9 too so the locations match). Texture and sampler indexes are
 * dynamically uniform (one draw's instances -- PS3_PC_DRAWS draws one mesh and material many times -- all name the
 * same slots row), so no NonUniform decoration is needed
 * (glslang's HLSL front end has no NonUniformResourceIndex). Constants are read as uint and asfloat()ed: the bits as
 * stored, NaN and denormal patterns included (the PS3 values, as the uniform buffer gave them).
 *
 * (pc_draws, 2026-12-22) Cube and volume units too: a TextureCube[nt] / Texture3D[nt] array at the SAME set and
 * binding as the 2D one (one descriptor array, three views of it by type: only the slots a unit names are read, and
 * the set 0 rules already give a cube unit a cube view). Until then a program with any cube unit was refused, and
 * 88% of the game's fragment programs have one: 0 of 94 twins in the fight, 15 of 262 in the crowd.
 *
 * SKINNED PIECES (pc_draws, 2026-12-22). A skinning twin (rsx_vp_apply_skin, then vk_skin_inst_hlsl.h) already reads its
 * offsets from a row its instance index names, in set 1. As a bindless twin it reads everything through row 0 like the
 * rest, and the draws of a character's pieces, or of thirty people wearing one jacket, go into the same runs:
 *   - its buffers are set 3 (VK_BL_SKIN_SET: the skinning buffer three times, as set 1 was);
 *   - constant row 255 (VK_BL_SKIN_C; the game's programs read no constant below 256) of the instance's own rows =
 *     (the row set_skin / set_skin_pose wrote for this draw, the vertex offset of its command x 4, 0, 0): the runs put a
 *     mesh's place in its buffer block into the vertex index, and the skinning rows count from the piece's first vertex.
 *
 * Programs this does not know (vertex textures, framebuffer fetch, another constant block, a texture or sampler
 * indexed by anything but a literal) give NULL: that pipeline keeps the plain twin. The _why forms say what it was
 * (tests/test_vk_bindless_all_win.py counts the refusals of all program pairs by reason).
 */
#pragma once
#include "rsx_shader_spirv.h"   /* RSX_SPIRV_TEXTURE_BINDING / _SAMPLER_BINDING: glslang's shifts */
#include <ctype.h>
/* glslang shifts texture and sampler bindings (rsx_hlsl_to_spirv: setShiftBinding) even where [[vk::binding]] names
 * them: set 2's views are at binding 0 + the texture shift, its samplers at 1 + the sampler shift (the test checks) */
#define VK_BL_VIEW_BINDING (RSX_SPIRV_TEXTURE_BINDING + 0u)
#define VK_BL_SMP_BINDING  (RSX_SPIRV_SAMPLER_BINDING + 1u)
#define VK_BL_VSC_HI 440u   /* rsx_draw_engine.h RSX_BE_VSC_HI (rsx_vulkan_backend.c checks they agree) */
#define VK_BL_SKIN_SET 3u
#define VK_BL_SKIN_C   255u /* the constant row that holds a skinned instance's own two words */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { char* p; size_t n, cap; int bad; } vk_blb;
static void vk_blb_put(vk_blb* b, const char* s, size_t n)
{
    if (b->bad) return;
    if (b->n + n + 1 > b->cap) {
        size_t c = b->cap ? b->cap : 4096;
        while (b->n + n + 1 > c) c *= 2;
        char* q = (char*)realloc(b->p, c);
        if (!q) { b->bad = 1; return; }
        b->p = q; b->cap = c;
    }
    memcpy(b->p + b->n, s, n); b->n += n; b->p[b->n] = 0;
}
static void vk_blb_puts(vk_blb* b, const char* s) { vk_blb_put(b, s, strlen(s)); }
static char* vk_blb_done(vk_blb* b) { if (b->bad || !b->p) { free(b->p); return NULL; } return b->p; }
static int vk_bl_word_at(const char* base, const char* q, const char* w)
{
    const size_t n = strlen(w);
    if (strncmp(q, w, n)) return 0;
    if (q > base && (isalnum((unsigned char)q[-1]) || q[-1] == '_')) return 0;
    return 1;
}
/* q points at "name[": the index expression between the brackets (balanced) -> [*s, *e); 0: unbalanced */
static int vk_bl_index(const char* q, size_t nl, const char** s, const char** e)
{
    const char* a = q + nl;
    int d = 1;
    const char* x = a;
    for (; *x && d; x++) { if (*x == '[') d++; else if (*x == ']') d--; }
    if (d) return 0;
    *s = a; *e = x - 1;                                   /* x points past the closing bracket */
    return 1;
}

static int vk_bl_count(const char* s, const char* w)
{
    int n = 0;
    for (const char* p = s; (p = strstr(p, w)) != NULL; p += strlen(w)) n++;
    return n;
}
/* A skinning twin's text (vk_si_vs_hlsl's) with its buffers in set 3 and its row and vertex offset from sk_dm, which
 * vk_bl_vs_hlsl declares. NULL: another form. */
static char* vk_bl_skin_text(const char* vs)
{
    static const char* const map[7][2] = {
        { "[[vk::binding(0, 1)]] StructuredBuffer<float4> sk_pal;", "[[vk::binding(0, 3)]] StructuredBuffer<float4> sk_pal;" },
        { "[[vk::binding(1, 1)]] StructuredBuffer<float4> sk_vtx;", "[[vk::binding(1, 3)]] StructuredBuffer<float4> sk_vtx;" },
        { "[[vk::binding(2, 1)]] StructuredBuffer<uint4> sk_row;", "[[vk::binding(2, 3)]] StructuredBuffer<uint4> sk_row;" },
        { "    uint sk_iid:SV_InstanceID;\n", "" },
        { "sk_row[input.sk_iid]", "sk_row[sk_dm.x]" },
        { "sk_row[input.sk_iid + 1u]", "sk_row[sk_dm.x + 1u]" },
        { "      uint sk_b = sk_io.y + ", "      uint sk_b = sk_io.y - sk_dm.y + " } };
    typedef char set_check[VK_BL_SKIN_SET == 3u ? 1 : -1];
    (void)sizeof(set_check);
    for (int i = 0; i < 7; i++) if (i != 5 && vk_bl_count(vs, map[i][0]) != 1) return NULL;
    if (vk_bl_count(vs, map[5][0]) > 1 || strstr(vs, "sk_dm")) return NULL;
    vk_blb b = { 0 };
    for (const char* q = vs; *q; ) {
        int k = 0;
        while (k < 7 && strncmp(q, map[k][0], strlen(map[k][0]))) k++;
        if (k < 7) { vk_blb_puts(&b, map[k][1]); q += strlen(map[k][0]); }
        else { vk_blb_put(&b, q, 1); q++; }
    }
    char* r = vk_blb_done(&b);
    if (r && strstr(r, "sk_iid")) { free(r); return NULL; }   /* another use of the instance index */
    return r;
}
/* The vertex twin: VPConst -> the arena by the row in row 0, the instance index out as dm_t. */
static char* vk_bl_vs_plain(const char* vs, int skin, const char** why);
static char* vk_bl_vs_hlsl_why(const char* vs, const char** why)
{
    if (!vs || !strstr(vs, "sk_pal")) return vk_bl_vs_plain(vs, 0, why);
    char* s = vk_bl_skin_text(vs);
    *why = "skinning text of another form";
    char* r = s ? vk_bl_vs_plain(s, 1, why) : NULL;
    free(s);
    return r;
}
static inline char* vk_bl_vs_hlsl(const char* vs) { const char* why; return vk_bl_vs_hlsl_why(vs, &why); }
static char* vk_bl_vs_plain(const char* vs, int skin, const char** why)
{
    static const char cb[] = "cbuffer VPConst : register(b0) {\n    float4 vp_c[512];\n    float4 vp_posscale;\n"
                             "    float4 vp_posoffset;\n};\n";
    static const char in_at[] = "struct VSInput {\n";
    static const char out_at[] = "    float4 t8:TEXCOORD8; float4 t9:TEXCOORD9;\n";
    static const char main_at[] = "VSOutput main(VSInput input) {\n";
    static const char ret_at[] = "    return Out;\n";
    *why = !vs ? "no text" : strstr(vs, "rsx_vtex") ? "vertex texture" : !strstr(vs, cb) ? "constant block of another form" :
           !strstr(vs, in_at) || !strstr(vs, out_at) || !strstr(vs, main_at) ? "text of another form" :
           !skin && strstr(vs, "sk_pal") ? "skinned on the GPU" :
           strstr(vs, "SV_InstanceID") || strstr(vs, "dm_") ? "already a twin" : NULL;
    if (*why) return NULL;
    *why = "vertex constants used in another form";
    const char* last_ret = NULL;
    for (const char* r = strstr(vs, ret_at); r; r = strstr(r + 1, ret_at)) last_ret = r;
    const char* c2 = strstr(vs, "cbuffer");
    if (!last_ret || (c2 && strstr(c2 + 1, "cbuffer"))) return NULL;   /* one constant block, the VPConst one */
    vk_blb b = { 0 };
    int in_main = 0;
    for (const char* q = vs; *q; ) {
        if (!strncmp(q, cb, sizeof cb - 1)) {
            vk_blb_puts(&b, "[[vk::binding(0, 1)]] StructuredBuffer<uint4> dm_u;\n");
            q += sizeof cb - 1; continue;
        }
        if (!strncmp(q, in_at, sizeof in_at - 1)) {
            vk_blb_puts(&b, in_at); vk_blb_puts(&b, "    uint dm_iid:SV_InstanceID;\n");
            q += sizeof in_at - 1; continue;
        }
        if (!strncmp(q, out_at, sizeof out_at - 1)) {
            vk_blb_puts(&b, out_at); vk_blb_puts(&b, "    nointerpolation uint dm_t:TEXCOORD10;\n");
            q += sizeof out_at - 1; continue;
        }
        if (!strncmp(q, main_at, sizeof main_at - 1)) {
            vk_blb_puts(&b, main_at); vk_blb_puts(&b, "    uint dm_t = input.dm_iid; uint dm_b = dm_u[dm_t].x; uint dm_l = dm_u[dm_t].w;\n");
            if (skin) vk_blb_puts(&b, "    uint4 sk_dm = dm_u[dm_b + 255u];\n");   /* VK_BL_SKIN_C */
            q += sizeof main_at - 1; in_main = 1; continue;
        }
        if (q == last_ret) {
            vk_blb_puts(&b, "    Out.dm_t = dm_t;\n"); vk_blb_puts(&b, ret_at);
            q += sizeof ret_at - 1; continue;
        }
        if (vk_bl_word_at(vs, q, "vp_posscale")) { if (!in_main) goto fail; vk_blb_puts(&b, "asfloat(dm_u[dm_l])"); q += 11; continue; }
        if (vk_bl_word_at(vs, q, "vp_posoffset")) { if (!in_main) goto fail; vk_blb_puts(&b, "asfloat(dm_u[dm_l + 1u])"); q += 12; continue; }
        if (vk_bl_word_at(vs, q, "vp_c")) {
            const char *s, *e;
            if (!in_main || q[4] != '[' || !vk_bl_index(q, 5, &s, &e)) goto fail;
            {   /* a program's literals (the top rows) stand below the viewport tail, wherever that is */
                char* z = NULL;
                const unsigned long k = strtoul(s, &z, 10);
                if (z == e && z != s && k >= VK_BL_VSC_HI && k < 512u) {
                    char t[48];
                    snprintf(t, sizeof t, "asfloat(dm_u[dm_l - %uu])", (unsigned)(512u - k));
                    vk_blb_puts(&b, t); q = e + 1; continue;
                }
            }
            vk_blb_puts(&b, "asfloat(dm_u[dm_b + ("); vk_blb_put(&b, s, (size_t)(e - s)); vk_blb_puts(&b, ")])");
            q = e + 1; continue;
        }
        vk_blb_put(&b, q, 1); q++;
    }
    return vk_blb_done(&b);
fail:
    free(b.p);
    return NULL;
}

/* The fragment twin: textures / samplers by slot, constants from the arena, the instance index in from the twin. */
static char* vk_bl_fs_hlsl_why(const char* fs, unsigned nt, unsigned ns, const char** why)
{
    static const char tarr[] = "Texture2D    rsx_tex[16] : register(t0);\n";
    static const char sarr[] = "SamplerState rsx_samp[16] : register(s0);\n";
    static const char cbh[] = "cbuffer PSConstants : register(b1) {\n    float4 fp_constants[";
    static const char in_at[] = "struct PSInput {\n";
    *why = !fs || !nt || !ns || nt > 65536u || ns > 65536u ? "no text or no table" :
           strstr(fs, "SubpassInput") ? "framebuffer fetch" : !strstr(fs, sarr) ? "no sampler array" :
           !strstr(fs, in_at) || !strstr(fs, " main(PSInput input") ? "text of another form" :
           strstr(fs, "dm_") || strstr(fs, "rsx_btex") || strstr(fs, "rsx_bcub") || strstr(fs, "rsx_bvol") || strstr(fs, "DM_") ? "already a twin" : NULL;
    if (*why) return NULL;
    *why = "a texture unit declared in another form";
    /* the units: one array, or one declaration per unit (the separate form); dim: 0 = 2D, 1 = cube, 2 = volume */
    const int arr = strstr(fs, tarr) != NULL;
    static const char* const tdecl[3] = { "Texture2D   rsx_tex", "TextureCube rsx_tex", "Texture3D   rsx_tex" };
    unsigned char dim[16] = { 0 };
    unsigned kinds = 1u;
    for (int k = 1; !arr && k < 3; k++)
        for (const char* q = strstr(fs, tdecl[k]); q; q = strstr(q + 1, tdecl[k])) {
            const unsigned u = (unsigned)strtoul(q + 19, NULL, 10);
            if (!isdigit((unsigned char)q[19]) || u > 15u) return NULL;
            dim[u] = (unsigned char)k; kinds |= 1u << k;
        }
    if (arr && (strstr(fs, "TextureCube") || strstr(fs, "Texture3D"))) return NULL;
    *why = "constant block of another form";
    /* the constant block: the decompiler's form, or none */
    unsigned nc = 0;
    size_t cb_len = 0;
    const char* cbp = strstr(fs, cbh);
    if (cbp) {
        char tail[96];
        if (sscanf(cbp + sizeof cbh - 1, "%u", &nc) != 1 || !nc || nc > 4096u) return NULL;
        const int tl = snprintf(tail, sizeof tail, "%s%u];\n    float4 fp_alpha;\n};\n", cbh, nc);
        if (strncmp(cbp, tail, (size_t)tl)) return NULL;
        cb_len = (size_t)tl;
        if (strstr(cbp + cb_len, "cbuffer") || strstr(fs, "cbuffer") != cbp) return NULL;
    } else if (strstr(fs, "cbuffer") || strstr(fs, "fp_constants") || strstr(fs, "fp_alpha")) return NULL;
    const char* in_end = strstr(strstr(fs, in_at), "};\n");
    const char* main_at = strstr(fs, " main(PSInput input");
    const char* main_open = main_at ? strstr(main_at, "{\n") : NULL;
    if (!in_end || !main_open || main_at < in_end) { *why = "text of another form"; return NULL; }
    *why = "a texture, sampler or constant used by an open index";
    const int has_tc8 = (const char*)strstr(strstr(fs, in_at), "TEXCOORD8") != NULL &&
                        strstr(strstr(fs, in_at), "TEXCOORD8") < in_end;
    char decl[1536], more[2][160] = { "", "" };
    if (kinds & 2u)
        snprintf(more[0], sizeof more[0], "[[vk::binding(0, 2)]] TextureCube rsx_bcub[%u];\n"
                 "#define DM_C(k) rsx_bcub[dm_u[dm_s + (k) / 4u][(k) %% 4u] & 0xFFFFu]\n", nt);
    if (kinds & 4u)
        snprintf(more[1], sizeof more[1], "[[vk::binding(0, 2)]] Texture3D rsx_bvol[%u];\n"
                 "#define DM_V(k) rsx_bvol[dm_u[dm_s + (k) / 4u][(k) %% 4u] & 0xFFFFu]\n", nt);
    snprintf(decl, sizeof decl,
             "[[vk::binding(0, 1)]] StructuredBuffer<uint4> dm_u;\n"
             "[[vk::binding(0, 2)]] Texture2D rsx_btex[%u];\n"
             "[[vk::binding(1, 2)]] SamplerState rsx_bsmp[%u];\n"
             "static uint dm_t0; static uint dm_p; static uint dm_s;\n"
             "#define DM_T(k) rsx_btex[dm_u[dm_s + (k) / 4u][(k) %% 4u] & 0xFFFFu]\n"
             "#define DM_S(k) rsx_bsmp[dm_u[dm_s + (k) / 4u][(k) %% 4u] >> 16]\n%s%s", nt, ns, more[0], more[1]);
    vk_blb b = { 0 };
    int declared = 0;
    for (const char* q = fs; *q; ) {
        /* the declarations: the bindless ones where the units were */
        if (arr && !strncmp(q, tarr, sizeof tarr - 1)) { if (!declared) vk_blb_puts(&b, decl); declared = 1; q += sizeof tarr - 1; continue; }
        if (!arr && (!strncmp(q, tdecl[0], 19) || !strncmp(q, tdecl[1], 19) || !strncmp(q, tdecl[2], 19)) &&
            isdigit((unsigned char)q[19])) {
            const char* nl = strchr(q, '\n');
            if (!nl || !strstr(q, " : register(t") || strstr(q, " : register(t") > nl) goto fail;
            if (!declared) vk_blb_puts(&b, decl);
            declared = 1; q = nl + 1; continue;
        }
        if (!strncmp(q, sarr, sizeof sarr - 1)) { if (!declared) goto fail; q += sizeof sarr - 1; continue; }
        if (cbp && q == cbp) { q += cb_len; continue; }
        /* the interpolants: TEXCOORD8 / 9 (if the program had none) and the twin's instance index, last */
        if (q == in_end) {
            if (!has_tc8) vk_blb_puts(&b, "    float4 tc8:TEXCOORD8; float4 tc9:TEXCOORD9;\n");
            vk_blb_puts(&b, "    nointerpolation uint dm_t:TEXCOORD10;\n");
            vk_blb_put(&b, q, 3); q += 3; continue;
        }
        if (q == main_open) {
            vk_blb_puts(&b, "{\n    dm_t0 = input.dm_t; dm_p = dm_u[dm_t0].y; dm_s = dm_u[dm_t0].z;\n");
            q += 2; continue;
        }
        /* the uses */
        if (vk_bl_word_at(fs, q, "rsx_tex") && (q[7] == '[' || isdigit((unsigned char)q[7]))) {
            unsigned u = 0; const char* d;
            if (q[7] == '[') {
                d = q + 8;
                if (!isdigit((unsigned char)*d)) goto fail;
                while (isdigit((unsigned char)*d)) u = u * 10u + (unsigned)(*d++ - '0');
                if (*d != ']' || u > 15u) goto fail;
                d++;
            } else {
                if (arr) goto fail;
                d = q + 7;
                while (isdigit((unsigned char)*d)) u = u * 10u + (unsigned)(*d++ - '0');
                if (u > 15u || isalnum((unsigned char)*d) || *d == '_') goto fail;
            }
            char t[32]; snprintf(t, sizeof t, "DM_%c(%uu)", "TCV"[dim[u]], u); vk_blb_puts(&b, t);
            q = d; continue;
        }
        if (vk_bl_word_at(fs, q, "rsx_samp")) {
            if (q[8] != '[') goto fail;
            const char* d = q + 9; unsigned u = 0;
            if (!isdigit((unsigned char)*d)) goto fail;
            while (isdigit((unsigned char)*d)) u = u * 10u + (unsigned)(*d++ - '0');
            if (*d != ']' || u > 15u) goto fail;
            char t[32]; snprintf(t, sizeof t, "DM_S(%uu)", u); vk_blb_puts(&b, t);
            q = d + 1; continue;
        }
        if (cbp && vk_bl_word_at(fs, q, "fp_constants")) {
            const char *s, *e;
            if (q[12] != '[' || !vk_bl_index(q, 13, &s, &e)) goto fail;
            vk_blb_puts(&b, "asfloat(dm_u[dm_p + ("); vk_blb_put(&b, s, (size_t)(e - s)); vk_blb_puts(&b, ")])");
            q = e + 1; continue;
        }
        if (cbp && vk_bl_word_at(fs, q, "fp_alpha") && !(isalnum((unsigned char)q[8]) || q[8] == '_')) {
            char t[48]; snprintf(t, sizeof t, "asfloat(dm_u[dm_p + %uu])", nc); vk_blb_puts(&b, t);
            q += 8; continue;
        }
        if (!strncmp(q, "register(", 9) && !declared) goto fail;
        vk_blb_put(&b, q, 1); q++;
    }
    if (!declared) goto fail;
    {   /* nothing of the old bindings may be left */
        char* r = vk_blb_done(&b);
        if (!r || strstr(r, "register(") || strstr(r, "rsx_tex") || strstr(r, "rsx_samp")) { free(r); return NULL; }
        return r;
    }
fail:
    free(b.p);
    return NULL;
}
static inline char* vk_bl_fs_hlsl(const char* fs, unsigned nt, unsigned ns) { const char* why; return vk_bl_fs_hlsl_why(fs, nt, ns, &why); }
