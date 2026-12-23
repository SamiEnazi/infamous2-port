/*
 * (gfx2, 2026-12-19) PS3_VK_SKIN_INST: the skinning twin's text for per-draw offsets by instance. Text only (no Vulkan):
 * tests/test_vk_bindless.c compiles it through glslang.
 *
 * A skinning twin (rsx_vp_apply_skin) reads the palette and the vertex rows through set 1's two dynamic storage buffers:
 * every skinned draw bound set 1 again for its two offsets (~630 binds a frame on the crowd route). Here set 1's
 * buffers are the whole skinning buffer, bound once, and the draw's offsets come from a row of it the instance index
 * names (firstInstance; a skinning draw is one instance):
 *     [[vk::binding(2, 1)]] StructuredBuffer<uint4> sk_row;   row = (palette row, vertex row, 0, 0)
 *     uint4 sk_io = sk_row[input.sk_iid];
 *     sk_pal[sk_io.x + r], sk_vtx[sk_io.y + v * 4 + k]
 * The same reads at the same offsets as the dynamic bindings gave: the same bytes. NULL: a text not in
 * rsx_vp_apply_skin's form (or one that already reads the instance index).
 *
 * (pc/skin, 2026-12-22) PS3_PC_SKINPOSE (pose = 1): the twin can also draw from a character's POSES, which are in the
 * same buffer once for all its draws (pc_skin.h). The row's fourth word is the way:
 *     0   as above: sk_io.x is a palette of the draw's own, the vertex's four index bytes name its matrices
 *     1   sk_io.x is a pose (every bone, 3 rows each, world space); the matrices are named by the bones' numbers in the
 *         vertex rows (row 3, z and w: four u16); the next row's xyz is what the translations are relative to
 *     2   the same with a second pose, sk_io.z, and the next row's w: 0 = all of sk_io.z .. 1 = all of sk_io.x
 *
 * BLENDING MATRICES OR POSITIONS: with a vertex's weights fixed, skinning is linear in the matrices, so the position
 * from the two blended matrices IS the blend of the two skinned positions; blending the matrices needs one transform
 * instead of two and gives the normals their matrix as well. Both keep joints closed: a point that two bones share
 * (the knee, for thigh and shin) is one point in either pose, so it is one point on the straight line between them for
 * both bones. Blending each bone's rotation apart (slerp, dual quaternions) moves the shared point on a different curve
 * for each bone and opens the joint, unless the hierarchy is walked again, which is what this saves. The price of the
 * straight line: a bone that turns by a between two poses is short by 1 - cos(a / 2) half way, 0.4% for 10 degrees.
 */
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int vk_si_count(const char* s, const char* w)
{
    int n = 0;
    for (const char* p = s; (p = strstr(p, w)) != NULL; p += strlen(w)) n++;
    return n;
}
/* replaces each `from` with `to` (n of them, all) */
static char* vk_si_repl(char* s, const char* from, const char* to, int n)
{
    if (!s) return NULL;
    const size_t lf = strlen(from), lt = strlen(to), ls = strlen(s);
    char* o = (char*)malloc(ls + (size_t)n * (lt > lf ? lt - lf : 0) + 1);
    if (!o) { free(s); return NULL; }
    char* d = o;
    const char* p = s;
    for (const char* q; (q = strstr(p, from)) != NULL; p = q + lf) {
        memcpy(d, p, (size_t)(q - p)); d += q - p;
        memcpy(d, to, lt); d += lt;
    }
    strcpy(d, p);
    free(s);
    return o;
}
/* the way 1 / 2 part of the twin: replaces the text from "uint sk_b = " up to the position (sk_p) */
static const char kSiPose[] =
    "%.*s"
    "      float4 sk_bn = sk_vtx[sk_b + 3u];\n"
    "      uint sk_bw = asuint(sk_bn.y);\n"
    "      float4 sk_m0 = (float4)0, sk_m1 = (float4)0, sk_m2 = (float4)0;\n"
    "      if (sk_io.w == 0u) {\n"
    "        uint sk_bi = asuint(sk_bn.x);\n"
    "        [unroll] for (uint sk_j = 0u; sk_j < 4u; sk_j++) {\n"
    "          float sk_w = (float)((sk_bw >> (8u * sk_j)) & 255u) * (1.0 / 255.0);\n"
    "          uint sk_r = sk_io.x + ((sk_bi >> (8u * sk_j)) & 255u) * 3u;\n"
    "          if (sk_w != 0.0) { sk_m0 += sk_w * sk_pal[sk_r]; sk_m1 += sk_w * sk_pal[sk_r + 1u]; sk_m2 += sk_w * sk_pal[sk_r + 2u]; }\n"
    "        }\n"
    "      } else {   /* (pc/skin) the character's pose, or its last two blended */\n"
    "        float4 sk_ow = asfloat(sk_row[input.sk_iid + 1u]);\n"
    "        float4 sk_t0 = float4(0.0, 0.0, 0.0, sk_ow.x), sk_t1 = float4(0.0, 0.0, 0.0, sk_ow.y), sk_t2 = float4(0.0, 0.0, 0.0, sk_ow.z);\n"
    "        uint sk_g0 = asuint(sk_bn.z), sk_g1 = asuint(sk_bn.w);\n"
    "        [unroll] for (uint sk_j = 0u; sk_j < 4u; sk_j++) {\n"
    "          float sk_w = (float)((sk_bw >> (8u * sk_j)) & 255u) * (1.0 / 255.0);\n"
    "          uint sk_g = (((sk_j < 2u ? sk_g0 : sk_g1) >> (16u * (sk_j & 1u))) & 65535u) * 3u;\n"
    "          if (sk_w != 0.0) {\n"
    "            precise float4 sk_a0 = sk_pal[sk_io.x + sk_g] - sk_t0, sk_a1 = sk_pal[sk_io.x + sk_g + 1u] - sk_t1, sk_a2 = sk_pal[sk_io.x + sk_g + 2u] - sk_t2;\n"
    "            if (sk_io.w == 2u) {\n"
    "              precise float4 sk_q0 = sk_pal[sk_io.z + sk_g] - sk_t0, sk_q1 = sk_pal[sk_io.z + sk_g + 1u] - sk_t1, sk_q2 = sk_pal[sk_io.z + sk_g + 2u] - sk_t2;\n"
    "              sk_a0 = sk_q0 + (sk_a0 - sk_q0) * sk_ow.w; sk_a1 = sk_q1 + (sk_a1 - sk_q1) * sk_ow.w; sk_a2 = sk_q2 + (sk_a2 - sk_q2) * sk_ow.w;\n"
    "            }\n"
    "            sk_m0 += sk_w * sk_a0; sk_m1 += sk_w * sk_a1; sk_m2 += sk_w * sk_a2;\n"
    "          }\n"
    "        }\n"
    "      }\n";
static char* vk_si_pose(char* s)
{
    if (!s) return NULL;
    char* a = strstr(s, "      uint sk_b = sk_io.y + ");
    char* e = a ? strchr(a, '\n') : NULL;
    char* p = a ? strstr(a, "      float3 sk_p = sk_vtx[sk_b].xyz;\n") : NULL;
    if (!a || !e || !p || p < e) { free(s); return NULL; }
    const size_t la = (size_t)(a - s), cap = strlen(s) + sizeof kSiPose + 1u;
    char* o = (char*)malloc(cap);
    if (!o) { free(s); return NULL; }
    memcpy(o, s, la);
    size_t n = la + (size_t)snprintf(o + la, cap - la, kSiPose, (int)(e + 1 - a), a);
    strcpy(o + n, p);
    free(s);
    return o;
}
static char* vk_si_vs_hlsl(const char* vs, int pose)
{
    static const char kVtx[] = "[[vk::binding(1, 1)]] StructuredBuffer<float4> sk_vtx;\n";
    static const char kIn[] = "struct VSInput {\n";
    static const char kB[] = "      uint sk_b = ";
    static const char kR[] = "        uint sk_r = ";
    if (!vs || strstr(vs, "SV_InstanceID") || strstr(vs, "sk_row") || strstr(vs, "sk_iid") || strstr(vs, "sk_io")) return NULL;
    if (vk_si_count(vs, kVtx) != 1 || vk_si_count(vs, kIn) != 1 || vk_si_count(vs, kB) != 1 || vk_si_count(vs, kR) != 1)
        return NULL;
    /* every read of the two buffers goes through sk_b / sk_r */
    if (vk_si_count(vs, "sk_pal[") != vk_si_count(vs, "sk_pal[sk_r")) return NULL;
    if (vk_si_count(vs, "sk_vtx[") != vk_si_count(vs, "sk_vtx[sk_b")) return NULL;
    char* s = (char*)malloc(strlen(vs) + 1);
    if (!s) return NULL;
    strcpy(s, vs);
    s = vk_si_repl(s, kVtx, "[[vk::binding(1, 1)]] StructuredBuffer<float4> sk_vtx;\n"
                            "[[vk::binding(2, 1)]] StructuredBuffer<uint4> sk_row;   /* (gfx2) PS3_VK_SKIN_INST */\n", 1);
    s = vk_si_repl(s, kIn, "struct VSInput {\n    uint sk_iid:SV_InstanceID;\n", 1);
    s = vk_si_repl(s, kB, "      uint4 sk_io = sk_row[input.sk_iid];\n      uint sk_b = sk_io.y + ", 1);
    s = vk_si_repl(s, kR, "        uint sk_r = sk_io.x + ", 1);
    return pose ? vk_si_pose(s) : s;
}
