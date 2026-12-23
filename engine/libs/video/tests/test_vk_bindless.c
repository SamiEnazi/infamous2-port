/*
 * (gfx2) PS3_VK_BINDLESS: the bindless draw twin's program texts (vk_bindless_hlsl.h) compile through glslang as the
 * Vulkan backend compiles them, and their interfaces meet: the vertex twin's dm_t output and the fragment twin's dm_t
 * input are flat at the same location; the arena is set 1 binding 0 in both; the views and samplers are set 2 at
 * VK_BL_VIEW_BINDING / VK_BL_SMP_BINDING (glslang's shifts). Programs it must refuse give NULL. No GPU, no game.
 *     python -I test_vk_bindless_win.py
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rsx_fp_decompiler.h"
#include "rsx_vp_decompiler.h"
#include "rsx_shader_spirv.h"
#include "../vk_bindless_hlsl.h"
#include "../vk_skin_inst_hlsl.h"

static int s_fail, s_pass;
static void ok(const char* what, int cond, const char* text)
{
    if (cond) { s_pass++; printf("[PASS] %s\n", what); return; }
    s_fail++;
    printf("[FAIL] %s\n", what);
    if (text) printf("---- HLSL ----\n%s\n--------------\n", text);
}

static u32 s_spv[1 << 18];
static u32 compile(const char* hlsl, int stage, const char* what)
{
    u32 n = 0;
    char log[4096] = { 0 };
    const int r = rsx_hlsl_to_spirv(hlsl, stage, s_spv, (u32)(sizeof s_spv / sizeof s_spv[0]), &n, log, sizeof log);
    if (r || !n) { printf("  %s: glslang: %s\n", what, log); return 0; }
    return n;
}

/* SPIR-V: the decorations of the variable whose OpName contains `name` (-1: none) */
typedef struct { int loc, flat, set, binding; } decos;
static decos find(const u32* w, u32 n, const char* name)
{
    decos d = { -1, 0, -1, -1 };
    u32 ids[16]; int nid = 0;
    for (u32 i = 5; i < n; ) {
        const u32 op = w[i] & 0xFFFFu, len = w[i] >> 16;
        if (!len) break;
        if (op == 5 && nid < 16) {   /* OpName id "str" */
            const char* s = (const char*)&w[i + 2];
            if (strstr(s, name)) ids[nid++] = w[i + 1];
        }
        i += len;
    }
    for (u32 i = 5; i < n; ) {
        const u32 op = w[i] & 0xFFFFu, len = w[i] >> 16;
        if (!len) break;
        if (op == 71 && len >= 3) {   /* OpDecorate id deco [value] */
            for (int k = 0; k < nid; k++) if (w[i + 1] == ids[k]) {
                const u32 dc = w[i + 2];
                if (dc == 30 && len >= 4) d.loc = (int)w[i + 3];
                if (dc == 14) d.flat = 1;
                if (dc == 34 && len >= 4) d.set = (int)w[i + 3];
                if (dc == 33 && len >= 4) d.binding = (int)w[i + 3];
            }
        }
        i += len;
    }
    return d;
}
static int location_of(const u32* w, u32 n, const char* name) { return find(w, n, name).loc; }

static const char kHead[] =
    "struct PSInput {\n"
    "    float4 position : SV_POSITION; float4 col0 : COLOR0; float4 col1 : COLOR1;\n"
    "    float4 fog : FOG;\n"
    "    float4 tc0:TEXCOORD0; float4 tc1:TEXCOORD1; float4 tc2:TEXCOORD2; float4 tc3:TEXCOORD3;\n"
    "    float4 tc4:TEXCOORD4; float4 tc5:TEXCOORD5; float4 tc6:TEXCOORD6; float4 tc7:TEXCOORD7;\n";
static const char kArr[] = "Texture2D    rsx_tex[16] : register(t0);\n";
static const char kSamp[] = "SamplerState rsx_samp[16] : register(s0);\n";
static const char kCb[] =
    "cbuffer PSConstants : register(b1) {\n"
    "    float4 fp_constants[3];\n"
    "    float4 fp_alpha;\n"
    "};\n"
    "#define _rsx_wpos(p) float4((p).x * fp_alpha.w, ((p).y * fp_alpha.w) * fp_alpha.y + fp_alpha.z, (p).zw)\n";

/* shape 0: array, one target, a helper outside main; 1: separate 2D units, tc8 read, MRT; 2: no constants;
 * 3: a cube unit beside 2D ones; 4: a volume unit; 5: a texture by a variable index (refused) */
static void build_fs(char* out, size_t cap, int shape)
{
    char units[2048] = { 0 };
    if (shape == 1 || shape == 3 || shape == 4) {
        for (int u = 0; u < 16; u++) {
            char d[80];
            snprintf(d, sizeof d, "%s rsx_tex%d : register(t%d);\n", (shape == 3 && u == 2) ? "TextureCube" : (shape == 4 && u == 2) ? "Texture3D  " : "Texture2D  ", u, u);
            strcat(units, d);
        }
    } else strcpy(units, kArr);
    snprintf(out, cap, "%s%s%s};\n%s%s%s", kHead,
             shape == 1 ? "    float4 tc8:TEXCOORD8; float4 tc9:TEXCOORD9;\n    bool _rsx_front : SV_IsFrontFace;\n" : "",
             "", units, kSamp, shape == 2 ? "" : kCb);
    const char* body =
        shape == 0 ?
        "float4 _rsx_ls3(float2 uv) { return rsx_tex[3].Sample(rsx_samp[3], uv); }\n"
        "float4 main(PSInput input) : SV_TARGET {\n"
        "    float4 r[4];\n"
        "    r[0] = rsx_tex[0].Sample(rsx_samp[0], (input.tc0).xy) * fp_constants[1];\n"
        "    r[1] = _rsx_ls3((input.tc1).xy) + fp_constants[int(r[0].x) & 1];\n"
        "    uint w, h; rsx_tex[5].GetDimensions(w, h);\n"
        "    r[2] = rsx_tex[12].SampleLevel(rsx_samp[12], (input.tc2).xy, 0.0) + _rsx_wpos(input.position) * float(w);\n"
        "    float4 _o = r[0] + r[1] + r[2] + fp_alpha;\n"
        "    return (_o == _o) ? _o : (float4)0;\n}\n"
        : shape == 1 ?
        "struct PSOutput {\n    float4 t0 : SV_TARGET0;\n    float4 t1 : SV_TARGET1;\n};\n"
        "PSOutput main(PSInput input) {\n"
        "    float4 r[4];\n"
        "    r[0] = rsx_tex0.Sample(rsx_samp[0], (input.tc8).xy) + fp_constants[2];\n"
        "    r[1] = rsx_tex15.Sample(rsx_samp[15], (input.tc9).xy) * (input._rsx_front ? 1.0 : 0.5);\n"
        "    PSOutput _out;\n"
        "    _out.t0 = r[0];\n"
        "    _out.t1 = r[1];\n"
        "    return _out;\n}\n"
        : shape == 2 ?
        "float4 main(PSInput input) : SV_TARGET {\n"
        "    float4 _o = rsx_tex[7].Sample(rsx_samp[7], (input.tc0).xy);\n"
        "    return _o;\n}\n"
        : shape == 3 || shape == 4 ?
        "float4 main(PSInput input) : SV_TARGET {\n"
        "    return rsx_tex2.Sample(rsx_samp[2], (input.tc0).xyz) * rsx_tex0.Sample(rsx_samp[0], (input.tc1).xy);\n}\n"
        :
        "float4 main(PSInput input) : SV_TARGET {\n"
        "    int k = int(input.tc0.x);\n"
        "    return rsx_tex[k].Sample(rsx_samp[0], (input.tc0).xy);\n}\n";
    strncat(out, body, cap - strlen(out) - 1);
}

int main(void)
{
    static char fs[65536];
    /* the vertex twin from a real decompiled program, with and without user clip planes */
    static unsigned char uc[64];
    static char vs[200000], vsc[200000];
    memset(uc, 0, sizeof uc);
    uc[15] = 1;                                         /* one instruction, the end bit */
    const int vr = rsx_vp_decompile(uc, 16, vs, sizeof vs);
    ok("vertex program decompiles", vr > 0, NULL);
    memcpy(vsc, vs, sizeof vs);
    ok("user clip planes applied", rsx_vp_apply_user_clip(vsc, sizeof vsc, 0x12u) >= 0, vsc);
    int vs_loc = -2;
    for (int c = 0; c < 2; c++) {
        char* tv = vk_bl_vs_hlsl(c ? vsc : vs);
        char t[96];
        snprintf(t, sizeof t, "vertex twin%s: rewritten", c ? " (clip planes)" : "");
        ok(t, tv != NULL, c ? vsc : vs);
        if (!tv) continue;
        const u32 n = compile(tv, RSX_SHADER_STAGE_VERTEX, t);
        snprintf(t, sizeof t, "vertex twin%s: compiles", c ? " (clip planes)" : "");
        ok(t, n > 0, tv);
        if (n) {
            const decos o = find(s_spv, n, "dm_t");
            const decos a = find(s_spv, n, "dm_u");
            printf("  vertex twin%s: dm_t location %d flat %d; dm_u set %d binding %d; t9 location %d\n",
                   c ? " (clip)" : "", o.loc, o.flat, a.set, a.binding, location_of(s_spv, n, "t9"));
            snprintf(t, sizeof t, "vertex twin%s: arena at set 1 binding 0", c ? " (clip planes)" : "");
            ok(t, a.set == 1 && a.binding == 0, NULL);
            snprintf(t, sizeof t, "vertex twin%s: dm_t after t9", c ? " (clip planes)" : "");
            ok(t, o.loc >= 0 && o.loc == location_of(s_spv, n, "t9") + 1, NULL);
            if (!c) vs_loc = o.loc;
            else ok("clip planes do not move dm_t", o.loc == vs_loc, NULL);
        }
        /* (pc_draws) the viewport tail by row 0's own word: one copy serves a batch, a window is only its rows */
        snprintf(t, sizeof t, "vertex twin%s: viewport tail by row 0's w", c ? " (clip planes)" : "");
        ok(t, strstr(tv, "dm_l = dm_u[dm_t].w") && strstr(tv, "asfloat(dm_u[dm_l])") && strstr(tv, "asfloat(dm_u[dm_l + 1u])") &&
              !strstr(tv, "512u"), tv);
        if (!c) {   /* ... and the literals' rows (c[440] up) below it, the object's rows by the draw's own window */
            char* v2 = (char*)malloc(strlen(vs) + 256u);
            const char* at = strstr(vs, "    VSOutput Out;");
            sprintf(v2, "%.*s    o[1] = vp_c[467] + vp_c[440]; o[2] = vp_c[439] + vp_c[256];\n%s", (int)(at - vs), vs, at);
            char* w2 = vk_bl_vs_hlsl(v2);
            ok("vertex twin: literal rows below the tail, object rows in the window", w2 && strstr(w2, "o[1] = asfloat(dm_u[dm_l - 45u]) + asfloat(dm_u[dm_l - 72u])") &&
               strstr(w2, "o[2] = asfloat(dm_u[dm_b + (439)]) + asfloat(dm_u[dm_b + (256)])"), w2 ? w2 : v2);
            ok("vertex twin: ... compiles", w2 && compile(w2, RSX_SHADER_STAGE_VERTEX, "rows") > 0, w2);
            free(w2); free(v2);
        }
        if (!c) printf("---- vertex twin ----\n%s\n", tv);
        free(tv);
    }
    { char* r = vk_bl_vs_hlsl("struct VSInput {\n};\nVSOutput main(VSInput input) {\n}\n");
      ok("vertex program of another form: refused", r == NULL, r); free(r); }
    static const char* const names[6] = { "array", "separate + MRT + tc8 + face", "no constants", "cube + 2D", "volume + 2D",
                                          "variable index (refused)" };
    for (int shape = 0; shape < 6; shape++) {
        build_fs(fs, sizeof fs, shape);
        char t[128];
        snprintf(t, sizeof t, "fragment %s: the original compiles", names[shape]);
        ok(t, compile(fs, RSX_SHADER_STAGE_FRAGMENT, t) > 0, fs);
        char* tf = vk_bl_fs_hlsl(fs, 16384u, 2048u);
        if (shape >= 5) { snprintf(t, sizeof t, "fragment %s: no twin", names[shape]); ok(t, tf == NULL, tf); free(tf); continue; }
        snprintf(t, sizeof t, "fragment %s: rewritten", names[shape]);
        ok(t, tf != NULL, fs);
        if (!tf) continue;
        const u32 n = compile(tf, RSX_SHADER_STAGE_FRAGMENT, t);
        snprintf(t, sizeof t, "fragment %s: compiles", names[shape]);
        ok(t, n > 0, tf);
        if (n) {
            const decos i = find(s_spv, n, "dm_t"), a = find(s_spv, n, "dm_u"), tx = find(s_spv, n, "rsx_btex"),
                        sm = find(s_spv, n, "rsx_bsmp");
            printf("  fragment %s: dm_t location %d flat %d; dm_u %d/%d; views %d/%d; samplers %d/%d\n", names[shape],
                   i.loc, i.flat, a.set, a.binding, tx.set, tx.binding, sm.set, sm.binding);
            snprintf(t, sizeof t, "fragment %s: dm_t flat at the vertex twin's location", names[shape]);
            ok(t, i.loc == vs_loc && i.flat, NULL);
            snprintf(t, sizeof t, "fragment %s: bindings", names[shape]);
            ok(t, a.set == 1 && a.binding == 0 && tx.set == 2 && tx.binding == (int)VK_BL_VIEW_BINDING && sm.set == 2 && sm.binding == (int)VK_BL_SMP_BINDING, NULL);
            if (shape == 3 || shape == 4) {
                const decos cv = find(s_spv, n, shape == 3 ? "rsx_bcub" : "rsx_bvol");
                snprintf(t, sizeof t, "fragment %s: the %s views share the 2D views' binding", names[shape], shape == 3 ? "cube" : "volume");
                ok(t, cv.set == 2 && cv.binding == (int)VK_BL_VIEW_BINDING, tf);
            }
        }
        if (shape == 0) printf("---- fragment twin (array) ----\n%s\n", tf);
        free(tf);
    }
    /* PS3_VK_SKIN_INST: the skinning twin (rsx_vp_apply_skin) with its offsets by instance; position only, with a
     * normal, with a normal and a tangent (cofactor + renormalise) */
    static const u32 keys[3] = { 0x80000000u | (15u << 4) | (15u << 8), 0x80000000u | (1u << 4) | (15u << 8),
                                 0x80000000u | (1u << 4) | (2u << 8) | (1u << 12) | (1u << 14) };
    for (int c = 0; c < 3; c++) {
        static char sv[200000];
        memcpy(sv, vs, sizeof sv);
        char t[96];
        snprintf(t, sizeof t, "skin twin %d: rsx_vp_apply_skin", c);
        ok(t, rsx_vp_apply_skin(sv, sizeof sv, keys[c]) > 0, sv);
        snprintf(t, sizeof t, "skin twin %d: the original compiles", c);
        ok(t, compile(sv, RSX_SHADER_STAGE_VERTEX, t) > 0, sv);
        for (int pose = 0; pose < 2; pose++) {   /* (pc/skin) 1: the twin that also draws from a character's poses */
        char* si = vk_si_vs_hlsl(sv, pose);
        printf("  skin twin %d%s:\n", c, pose ? ", poses" : "");
        snprintf(t, sizeof t, "skin twin %d: rewritten", c);
        ok(t, si != NULL, sv);
        if (!si) continue;
        const u32 n = compile(si, RSX_SHADER_STAGE_VERTEX, t);
        snprintf(t, sizeof t, "skin twin %d: compiles", c);
        ok(t, n > 0, si);
        if (n) {
            const decos p = find(s_spv, n, "sk_pal"), v = find(s_spv, n, "sk_vtx"), r = find(s_spv, n, "sk_row");
            printf("  skin twin %d: sk_pal %d/%d, sk_vtx %d/%d, sk_row %d/%d\n", c, p.set, p.binding, v.set, v.binding, r.set, r.binding);
            snprintf(t, sizeof t, "skin twin %d: set 1 bindings 0, 1, 2", c);
            ok(t, p.set == 1 && p.binding == 0 && v.set == 1 && v.binding == 1 && r.set == 1 && r.binding == 2, NULL);
        }
        if (pose) {
            snprintf(t, sizeof t, "skin twin %d: reads both poses, the origin and the bones' numbers", c);
            ok(t, strstr(si, "sk_pal[sk_io.z + sk_g") && strstr(si, "sk_row[input.sk_iid + 1u]") && strstr(si, "asuint(sk_bn.w)"), si);
            const char* dump = getenv("SK_TWIN_OUT");
            if (dump && *dump) { char fn[600]; snprintf(fn, sizeof fn, "%s%d.hlsl", dump, c); FILE* f = fopen(fn, "wb"); if (f) { fputs(si, f); fclose(f); } }
        } else ok("skin twin without poses: does not read them", !strstr(si, "sk_io.z"), si);
        {   /* (pc_draws) the same as a bindless draw twin: its buffers in set 3, its row and vertex offset by row 0 */
            char* bt = vk_bl_vs_hlsl(si);
            snprintf(t, sizeof t, "skin twin %d%s: a bindless twin", c, pose ? ", poses" : "");
            ok(t, bt != NULL, si);
            const u32 bn = bt ? compile(bt, RSX_SHADER_STAGE_VERTEX, t) : 0;
            snprintf(t, sizeof t, "skin twin %d%s: the bindless twin compiles", c, pose ? ", poses" : "");
            ok(t, bn > 0, bt);
            if (bn) {
                const decos p = find(s_spv, bn, "sk_pal"), v = find(s_spv, bn, "sk_vtx"), r = find(s_spv, bn, "sk_row"), a = find(s_spv, bn, "dm_u");
                snprintf(t, sizeof t, "skin twin %d%s: bindless: skinning buffers at set 3, the arena at set 1", c, pose ? ", poses" : "");
                ok(t, p.set == 3 && p.binding == 0 && v.set == 3 && v.binding == 1 && r.set == 3 && r.binding == 2 && a.set == 1 && a.binding == 0, bt);
                snprintf(t, sizeof t, "skin twin %d%s: bindless: dm_t where the fragment twin reads it", c, pose ? ", poses" : "");
                ok(t, find(s_spv, bn, "dm_t").loc == vs_loc, bt);
                snprintf(t, sizeof t, "skin twin %d%s: bindless: every offset from the instance's row", c, pose ? ", poses" : "");
                ok(t, strstr(bt, "uint4 sk_dm = dm_u[dm_b + 255u];") && strstr(bt, "sk_row[sk_dm.x]") && strstr(bt, "sk_b = sk_io.y - sk_dm.y + ") &&
                      !strstr(bt, "sk_iid") && (!pose || strstr(bt, "sk_row[sk_dm.x + 1u]")) && vk_bl_count(bt, "SV_InstanceID") == 1, bt);
            }
            if (c == 2 && pose) printf("---- skin twin, bindless ----\n%s\n", bt ? bt : "");
            free(bt);
            char* un = vk_bl_vs_hlsl(sv);
            snprintf(t, sizeof t, "skin twin %d: without its row form (PS3_VK_SKIN_INST=0): no bindless twin", c);
            ok(t, un == NULL, un); free(un);
        }
        if (c == 2) printf("---- skin twin (normal + tangent) ----\n%s\n", si);
        char* again = vk_si_vs_hlsl(si, pose);
        snprintf(t, sizeof t, "skin twin %d: not rewritten twice", c);
        ok(t, again == NULL, again);
        free(again); free(si);
        }
    }
    { char* r = vk_si_vs_hlsl(vs, 1); ok("skin rewrite of a program without skinning: refused", r == NULL, r); free(r); }
    printf("\n%d passed, %d failed\n", s_pass, s_fail);
    return s_fail ? 1 : 0;
}
