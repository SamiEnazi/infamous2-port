/* pc_city_hlsl.h -- the city's shader texts (pc_city.h), text only (no Vulkan): pc_city_vk.inc builds pipelines from them,
 * tests/test_pc_city_hlsl.c puts every shipped program through them and glslang.
 *
 * The game's own vertex program stays as the decompiler wrote it; what it read from the per-draw constant file it now finds
 * by itself from its instance number:
 *   visible[gl_InstanceIndex] -> instance (matrix, variation) -> mesh -> material -> the material's rows of the pass
 * and each constant register the class fills from the object is computed here from the instance's matrix and the view, in
 * job 204's order of operations (object_matrix, f_mvp, f_matrices), so that a position is the one the old path has.
 *
 * Bindings (set 1): 0 the rows, 1 instances, 2 visible, 3 meshes, 4 materials, 5 vertices (depth-only programs, which
 * fetch the position themselves: one bind for all layouts). Push constants: the view.
 * The fragment program: with a bindless texture table vk_bl_fs_hlsl (set 1 binding 0 rows, set 2 textures), else the
 * game's text as it is, with a set 0 of its own per material.
 */
#pragma once
#include "vk_bindless_hlsl.h"
#include "pc_city.h"

#define CITY_PUSH_BYTES 112u        /* vp[4], cam, scale, offset */
#define CITY_HLSL_PUSH \
    "[[vk::push_constant]] cbuffer CtPush { float4 ct_vp[4]; float4 ct_cam; float4 ct_scale; float4 ct_offs; };\n"
/* the position of both programs, colour and depth: the same expressions, not to be contracted or reordered */
#define CITY_HLSL_POS \
    "float4 ct_clip(float3 p, float4 a, float4 b, float4 c, float4 d) {\n" \
    "    precise float4 r = (p.y * b + p.x * a) + p.z * c; r = d + r; return r; }\n" \
    "float4 ct_port(float4 p) { precise float4 r = float4(p.xyz * ct_scale.xyz + p.w * ct_offs.xyz, p.w); return r; }\n" \
    "float3 ct_col(uint i, uint k) { return float3(asfloat(ct_in[i * 4u][k]), asfloat(ct_in[i * 4u + 1u][k]), asfloat(ct_in[i * 4u + 2u][k])); }\n" \
    "float4 ct_row(float3 m) { precise float4 r = m.z * ct_vp[2] + (m.y * ct_vp[1] + m.x * ct_vp[0]); return r; }\n" \
    "float3 ct_s16(int3 v) { precise float3 r = float3(v) / 32767.0; return r; }\n"

struct city_vs_info {
    uint32_t n; struct { uint8_t attr, fmt, offset; } in[PC_CITY_ATTRS];    /* by location */
    int pos;                        /* 1 = the position is ct_clip of the vertex: a depth-only program gives the same */
};

/* ---- the position's chain: o[0] = d + ((y * b + x * a) + z * c), in any order of the three products ------------------------- */
struct ct_stmt { const char *e; size_t n; char kind; int idx; int full; };  /* expression; what it writes; all of xyzw */
/* "{ float4 _v = (float4)(EXPR);\n        r[12].xyzw = _v.xyzw;" -> one statement; *q moves behind it */
static int ct_stmt_next(const char** q, struct ct_stmt* s)
{
    const char* a = strstr(*q, "_v = (float4)(");
    if (!a) return 0;
    memset(s, 0, sizeof *s);
    a = strchr(a, '(') + 9;                             /* behind "(float4)(" */
    const char* e = a; int d = 1;
    for (; *e && d; e++) { if (*e == '(') d++; else if (*e == ')') d--; }
    if (d) return 0;
    s->e = a; s->n = (size_t)(e - 1 - a);
    *q = e;
    s->kind = '?';
    if (*e != ';') return 1;
    const char* w = e + 1; while (*w == ' ' || *w == '\n' || *w == '\r') w++;
    int whole = 1;
    if (!strncmp(w, "_v = saturate(_v);", 18)) { whole = 0; w += 18; while (*w == ' ' || *w == '\n' || *w == '\r') w++; }
    if (!strncmp(w, "if (cc[", 7)) { whole = 0; w = strchr(w, ')'); if (!w) return 1; w++; while (*w == ' ') w++; }
    if (!strncmp(w, "cc[", 3)) { s->kind = 'c'; *q = w; return 1; }
    if ((w[0] != 'r' && w[0] != 'o') || w[1] != '[') return 1;
    s->kind = w[0]; s->idx = atoi(w + 2);
    const char* c = strchr(w, ']');
    s->full = whole && c && !strncmp(c, "].xyzw = _v.xyzw;", 17);
    *q = w;
    return 1;
}
static int ct_same(const struct ct_stmt* s, const char* t) { return s->n == strlen(t) && !strncmp(s->e, t, s->n); }
/* con: the registers of the four MVP rows. 1 = the program's o[0] is that chain over v[0] and nothing else touches it */
static int ct_std_pos(const char* vs, const int con[4])
{
    enum { NS = 512 };
    const char* q = strstr(vs, "VSOutput main(");
    struct ct_stmt* s = (struct ct_stmt*)malloc(NS * sizeof *s);
    int n = 0, ok = 0;
    if (!q || !s) goto out;
    while (n < NS && ct_stmt_next(&q, &s[n])) { if (s[n].kind == '?') goto out; n++; }
    if (n == NS || strstr(vs, "v[0] =")) goto out;
    char t[256];
    /* the last write of o[0], whole, through plain moves */
    int at = -1, reg = -1;
    for (int i = 0; i < n; i++) if (s[i].kind == 'o' && s[i].idx == 0) { if (at >= 0) goto out; at = i; }
    if (at < 0 || !s[at].full) goto out;
    for (int step = 0; step < 4; step++) {              /* o[0] = r[k]: from what r[k] was made */
        int k; char x[8];
        if (s[at].n > 40 || sscanf(s[at].e, "(r[%d]).%4[xyzw]", &k, x) != 2 || strcmp(x, "xyzw")) break;
        snprintf(t, sizeof t, "(r[%d]).xyzw", k);
        if (!ct_same(&s[at], t)) break;
        int j = at - 1; while (j >= 0 && !(s[j].kind == 'r' && s[j].idx == k)) j--;
        if (j < 0 || !s[j].full) goto out;
        at = j;
    }
    /* c[d] + r[k], or r[k] + c[d] */
    { int c, k;
      if (sscanf(s[at].e, "((vp_c[%d]).xyzw)+((r[%d]).xyzw)", &c, &k) == 2) snprintf(t, sizeof t, "((vp_c[%d]).xyzw)+((r[%d]).xyzw)", c, k);
      else if (sscanf(s[at].e, "((r[%d]).xyzw)+((vp_c[%d]).xyzw)", &k, &c) == 2) snprintf(t, sizeof t, "((r[%d]).xyzw)+((vp_c[%d]).xyzw)", k, c);
      else goto out;
      if (!ct_same(&s[at], t) || c != con[3]) goto out;
      reg = k; }
    unsigned seen = 0;
    for (int step = 0; step < 3; step++) {
        int j = at - 1; while (j >= 0 && !(s[j].kind == 'r' && s[j].idx == reg)) j--;
        if (j < 0 || !s[j].full) goto out;
        int a = -1, prev = -1;
        for (int c = 0; c < 3; c++) {
            snprintf(t, sizeof t, "vp_mul(((v[0]).%c%c%c%c),((vp_c[%d]).xyzw))", "xyz"[c], "xyz"[c], "xyz"[c], "xyz"[c], con[c]);
            const size_t l = strlen(t);
            if (s[j].n < l || strncmp(s[j].e, t, l)) continue;
            a = c;
            if (s[j].n > l) { char u[64]; if (sscanf(s[j].e + l, "+((r[%d]).xyzw)", &prev) != 1) goto out;
                              snprintf(u, sizeof u, "+((r[%d]).xyzw)", prev); if (s[j].n != l + strlen(u) || strncmp(s[j].e + l, u, strlen(u))) goto out; }
            break;
        }
        if (a < 0 || (seen >> a & 1u) || (prev >= 0) != (step < 2)) goto out;
        seen |= 1u << a; reg = prev; at = j;
    }
    ok = seen == 7u;
out:
    free(s);
    return ok;
}

/* ---- the vertex program ------------------------------------------------------------------------------------------------------ */
/* What constant register `slot` is in the city's program; 0 = no source */
static int ct_const(char* out, size_t cap, const struct city_shader* S, unsigned slot)
{
    for (uint32_t i = 0; i < S->ncon; i++) if (S->slot[i] == slot) {
        const unsigned r = S->con[i].row;
        switch (S->con[i].kind) {
        case CITY_C_MVP:      if (r > 3u) return 0; snprintf(out, cap, "ct_mvp%u", r); return 1;
        case CITY_C_WORLD:    if (r > 3u) return 0; if (r < 3u) snprintf(out, cap, "float4(ct_m%u, 0.0)", r); else snprintf(out, cap, "float4(ct_m3, 1.0)"); return 1;
        case CITY_C_NORMAL:   if (r > 2u) return 0; snprintf(out, cap, "float4(ct_unit(ct_m%u), 0.0)", r); return 1;
        case CITY_C_INVTRANS: if (r > 2u) return 0; snprintf(out, cap, "ct_inv%u", r); return 1;
        case CITY_C_VIEWPROJ: if (r > 3u) return 0; snprintf(out, cap, "ct_vp[%u]", r); return 1;
        case CITY_C_MATERIAL: snprintf(out, cap, "asfloat(dm_u[ct_k + %uu])", r); return 1;
        case CITY_C_CELL:     snprintf(out, cap, "ct_cell(asfloat(dm_u[ct_k + %uu]), ct_i3.y >> %uu)", r, (unsigned)CITY_INST_VARIANT_SHIFT); return 1;
        default: return 0;
        }
    }
    return 0;
}
static int ct_has(const struct city_shader* S, unsigned kind) { for (uint32_t i = 0; i < S->ncon; i++) if (S->con[i].kind == kind) return 1; return 0; }

static char* city_vs_hlsl(const char* vs, const struct city_shader* S, const struct city_layout* L, struct city_vs_info* info, const char** why)
{
    static const char cb[] = "cbuffer VPConst : register(b0) {\n    float4 vp_c[512];\n    float4 vp_posscale;\n    float4 vp_posoffset;\n};\n";
    static const char in_at[] = "struct VSInput {\n", out_at[] = "    float4 t8:TEXCOORD8; float4 t9:TEXCOORD9;\n";
    static const char main_at[] = "VSOutput main(VSInput input) {\n", ret_at[] = "    return Out;\n";
    static const char pos_at[] = "    float4 _p = o[0];\n    Out.pos = float4(_p.xyz * vp_posscale.xyz + _p.w * vp_posoffset.xyz, _p.w);\n";
    memset(info, 0, sizeof *info);
    *why = !vs || !S || !L ? "no text" : strstr(vs, "sk_pal") ? "skinned on the GPU" : strstr(vs, "rsx_vtex") ? "vertex texture" :
           !strstr(vs, cb) || !strstr(vs, in_at) || !strstr(vs, out_at) || !strstr(vs, main_at) || !strstr(vs, pos_at) || !strstr(vs, ret_at) ?
           "vertex text of another form" : strstr(vs, "ct_") || strstr(vs, "dm_") || strstr(vs, "SV_InstanceID") ? "already a twin" : NULL;
    if (*why) return NULL;
    /* the inputs: the program's attributes, in its order, each with data in the city's vertex */
    char inputs[1024]; size_t ni = 0;
    const char* p = strstr(vs, in_at) + sizeof in_at - 1;
    const char* const in_end = strstr(p, "};\n");
    if (!in_end) { *why = "vertex text of another form"; return NULL; }
    while (p < in_end) {
        unsigned a, b; int used = 0;
        if (sscanf(p, " float4 a%u:ATTR%u;%n", &a, &b, &used) != 2 || !used || a != b || a > 15u) { *why = "an input of another form"; return NULL; }
        const struct city_attr* q = NULL;
        for (uint32_t i = 0; i < L->nattr; i++) if (L->a[i].attr == a) q = &L->a[i];
        if (!q || info->n == PC_CITY_ATTRS) { *why = "an input without data"; return NULL; }
        info->in[info->n].attr = (uint8_t)a; info->in[info->n].fmt = q->fmt; info->in[info->n++].offset = q->offset;
        ni += (size_t)snprintf(inputs + ni, sizeof inputs - ni, "    %s a%u:ATTR%u;\n",
                               q->fmt == CITY_F_CMP ? "uint" : a == 0 && q->fmt == CITY_F_SNORM16X4 ? "int4" : "float4", a, a);
        p += used; while (*p == '\n' || *p == '\r') p++;
    }
    if (!info->n || info->in[0].attr != 0) { *why = "no position"; return NULL; }
    int con[4] = { -1, -1, -1, -1 };
    for (uint32_t i = 0; i < S->ncon; i++) if (S->con[i].kind == CITY_C_MVP && S->con[i].row < 4u) con[S->con[i].row] = S->slot[i];
    const int mvp = con[0] >= 0 && con[1] >= 0 && con[2] >= 0 && con[3] >= 0;
    info->pos = mvp && ct_std_pos(vs, con);

    vk_blb b = { 0 };
    int in_main = 0;
    const char* last_ret = NULL;
    for (const char* r = strstr(vs, ret_at); r; r = strstr(r + 1, ret_at)) last_ret = r;
    *why = "constants used outside main or by an open index";
    for (const char* q = vs; *q; ) {
        if (!strncmp(q, cb, sizeof cb - 1)) {
            vk_blb_puts(&b, "[[vk::binding(0, 1)]] StructuredBuffer<uint4> dm_u;\n"
                            "[[vk::binding(1, 1)]] StructuredBuffer<uint4> ct_in;\n"
                            "[[vk::binding(2, 1)]] StructuredBuffer<uint> ct_vis;\n"
                            "[[vk::binding(3, 1)]] StructuredBuffer<uint4> ct_me;\n"
                            "[[vk::binding(4, 1)]] StructuredBuffer<uint4> ct_ma;\n" CITY_HLSL_PUSH CITY_HLSL_POS
                            "float3 ct_unit(float3 v) { float l = dot(v, v); return l > 1e-30 ? v * (1.0 / sqrt(l)) : float3(0.0, 0.0, 0.0); }\n"
                            "float4 ct_cmp(uint u) { int x = int(u << 21) >> 21, y = int(u << 10) >> 21, z = int(u) >> 22;\n"
                            "    return float4(max(float3(float(x) / 1023.0, float(y) / 1023.0, float(z) / 511.0), -1.0), 1.0); }\n"
                            "float4 ct_cell(float4 g, uint v) { uint a = max(uint(g.x), 1u), h = max(uint(g.y), 1u), f = v % (a * h);\n"
                            "    float y = float(f / a) / float(h); return float4(float(f % a) / float(a), y, y, y); }\n");
            q += sizeof cb - 1; continue;
        }
        if (!strncmp(q, in_at, sizeof in_at - 1)) {
            vk_blb_puts(&b, in_at); vk_blb_puts(&b, "    uint ct_iid:SV_InstanceID;\n"); vk_blb_puts(&b, inputs);
            q = in_end; continue;
        }
        if (!strncmp(q, out_at, sizeof out_at - 1)) {
            vk_blb_puts(&b, out_at); vk_blb_puts(&b, "    nointerpolation uint dm_t:TEXCOORD10;\n");
            q += sizeof out_at - 1; continue;
        }
        if (!strncmp(q, main_at, sizeof main_at - 1)) {
            char t[512];
            vk_blb_puts(&b, main_at);
            vk_blb_puts(&b, "    uint ct_i = ct_vis[input.ct_iid]; uint4 ct_i3 = ct_in[ct_i * 4u + 3u];\n"
                            "    uint4 ct_m = ct_ma[ct_me[ct_i3.x * 4u].w * 5u + 4u];\n");
            snprintf(t, sizeof t, "    uint dm_t = ct_m.x + %uu * ct_m.y; uint ct_k = dm_u[dm_t].w;\n"
                                  "    precise float3 ct_m0 = ct_col(ct_i, 0u), ct_m1 = ct_col(ct_i, 1u), ct_m2 = ct_col(ct_i, 2u), ct_m3 = ct_col(ct_i, 3u)%s;\n",
                     S->pass, S->flags & 1u ? " - ct_cam.xyz" : "");
            vk_blb_puts(&b, t);
            if (mvp || ct_has(S, CITY_C_MVP))
                vk_blb_puts(&b, "    precise float4 ct_mvp0 = ct_row(ct_m0), ct_mvp1 = ct_row(ct_m1), ct_mvp2 = ct_row(ct_m2), ct_mvp3 = ct_row(ct_m3) + ct_vp[3];\n");
            if (ct_has(S, CITY_C_INVTRANS))
                vk_blb_puts(&b, "    float3 ct_ia = cross(ct_m1, ct_m2), ct_ib = cross(ct_m2, ct_m0), ct_ic = cross(ct_m0, ct_m1);\n"
                                "    float ct_dt = dot(ct_ic, ct_m2); ct_dt = abs(ct_dt) > 1e-30 ? 1.0 / ct_dt : 0.0;\n"
                                "    float4 ct_inv0 = float4(ct_ia * ct_dt, 0.0), ct_inv1 = float4(ct_ib * ct_dt, 0.0), ct_inv2 = float4(ct_ic * ct_dt, 0.0);\n");
            if (info->in[0].fmt == CITY_F_SNORM16X4) vk_blb_puts(&b, "    float4 ct_v0 = float4(ct_s16(input.a0.xyz), 1.0);\n");
            else vk_blb_puts(&b, "    float4 ct_v0 = float4(input.a0.xyz, 1.0);\n");
            q += sizeof main_at - 1; in_main = 1; continue;
        }
        if (!strncmp(q, pos_at, sizeof pos_at - 1)) {
            vk_blb_puts(&b, info->pos ? "    precise float4 _p = ct_clip(ct_v0.xyz, ct_mvp0, ct_mvp1, ct_mvp2, ct_mvp3);\n    Out.pos = ct_port(_p);\n"
                                      : "    float4 _p = o[0];\n    Out.pos = ct_port(_p);\n");
            q += sizeof pos_at - 1; continue;
        }
        if (q == last_ret) { vk_blb_puts(&b, "    Out.dm_t = dm_t;\n"); vk_blb_puts(&b, ret_at); q += sizeof ret_at - 1; continue; }
        if (in_main && !strncmp(q, "=input.a", 8)) {
            const unsigned a = (unsigned)strtoul(q + 8, NULL, 10);
            for (uint32_t i = 0; i < info->n; i++) if (info->in[i].attr == a && (a == 0 || info->in[i].fmt == CITY_F_CMP)) {
                char t[48];
                if (a == 0) snprintf(t, sizeof t, "=ct_v0"); else snprintf(t, sizeof t, "=ct_cmp(input.a%u)", a);
                vk_blb_puts(&b, t);
                q += 8; while (isdigit((unsigned char)*q)) q++;
                goto next;
            }
        }
        if (vk_bl_word_at(vs, q, "vp_posscale") || vk_bl_word_at(vs, q, "vp_posoffset")) goto fail;     /* only in the line above */
        if (vk_bl_word_at(vs, q, "vp_c")) {
            const char *s, *e; char* end; char t[96];
            if (!in_main || q[4] != '[' || !vk_bl_index(q, 5, &s, &e)) goto fail;
            const unsigned slot = (unsigned)strtoul(s, &end, 10);
            if (end != e || !isdigit((unsigned char)*s)) goto fail;
            if (!ct_const(t, sizeof t, S, slot)) { *why = "a constant without a source"; goto fail; }
            vk_blb_puts(&b, t);
            q = e + 1; continue;
        }
        vk_blb_put(&b, q, 1); q++;
next:   ;
    }
    { char* r = vk_blb_done(&b); if (r) *why = NULL; else *why = "no memory"; return r; }
fail:
    free(b.p);
    return NULL;
}

/* What the fragment program must not do for the city; NULL = fine. *flags: CITY_MESH_ALPHATEST when it can drop a pixel */
static const char* city_fs_refused(const char* fs, uint32_t* flags)
{
    *flags = 0;
    if (!fs) return "no text";
    if (strstr(fs, "SubpassInput")) return "framebuffer fetch";
    const char* m = strstr(fs, " main(PSInput");
    if (!m) return "fragment text of another form";
    for (const char* q = strstr(m, "input.position"); q; q = strstr(q + 1, "input.position"))
        if (strncmp(q - 11, "_rsx_inv_w(", 11) || q[14] != ')') return "reads the pixel's place";
    if (strstr(m, "discard") || strstr(m, "clip(") || strstr(fs, "SV_Depth") || strstr(fs, "SV_DEPTH")) *flags = CITY_MESH_ALPHATEST;
    return NULL;
}

/* The depth-only program: position alone, fetched from the vertex buffer by the mesh's layout (city_mesh.flags) */
static const char k_city_depth_vs[] =
    "[[vk::binding(1, 1)]] StructuredBuffer<uint4> ct_in;\n"
    "[[vk::binding(2, 1)]] StructuredBuffer<uint> ct_vis;\n"
    "[[vk::binding(3, 1)]] StructuredBuffer<uint4> ct_me;\n"
    "[[vk::binding(5, 1)]] StructuredBuffer<uint> ct_vx;\n" CITY_HLSL_PUSH CITY_HLSL_POS
    "struct VSInput { uint ct_iid:SV_InstanceID; uint ct_vid:SV_VertexID; };\n"
    "float4 main(VSInput input) : SV_Position {\n"
    "    uint ct_i = ct_vis[input.ct_iid]; uint ct_f = ct_me[ct_in[ct_i * 4u + 3u].x * 4u + 3u].w;\n"
    "    precise float3 ct_m0 = ct_col(ct_i, 0u), ct_m1 = ct_col(ct_i, 1u), ct_m2 = ct_col(ct_i, 2u), ct_m3 = ct_col(ct_i, 3u);\n"
    "    if ((ct_f >> 20) & 1u) ct_m3 = ct_m3 - ct_cam.xyz;\n"
    "    precise float4 ct_mvp0 = ct_row(ct_m0), ct_mvp1 = ct_row(ct_m1), ct_mvp2 = ct_row(ct_m2), ct_mvp3 = ct_row(ct_m3) + ct_vp[3];\n"
    "    uint ct_a = input.ct_vid * ((ct_f >> 8) & 255u); uint ct_x = ct_vx[ct_a], ct_y = ct_vx[ct_a + 1u]; float3 ct_v;\n"
    "    if (((ct_f >> 16) & 15u) == 1u) ct_v = ct_s16(int3(int(ct_x << 16) >> 16, int(ct_x) >> 16, int(ct_y << 16) >> 16));\n"
    "    else if (((ct_f >> 16) & 15u) == 3u) ct_v = float3(f16tof32(ct_x & 65535u), f16tof32(ct_x >> 16), f16tof32(ct_y & 65535u));\n"
    "    else ct_v = float3(asfloat(ct_x), asfloat(ct_y), asfloat(ct_vx[ct_a + 2u]));\n"
    "    precise float4 _p = ct_clip(ct_v, ct_mvp0, ct_mvp1, ct_mvp2, ct_mvp3);\n"
    "    return ct_port(_p);\n}\n";
