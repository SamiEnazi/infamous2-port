/* vk_skin_motion.h -- (pc/skin) where a character's pixel was a frame ago: the shaders and the numbers of
 * vk_skin_motion.inc's pass, without Vulkan, so that tests/test_pc_skin_motion_win.py can run them on the CPU.
 *
 * The camera's vectors (vk_motion.inc, vk_smaat.inc) take a pixel's depth back through the two cameras: right for what
 * stands still in the world, wrong for whoever walks. The pass draws the characters' pieces once more: the vertex shader
 * skins each vertex twice, with this frame's poses and with last frame's (both are in the skinning buffer;
 * vk_skin_pose.inc's row), and projects the second through last frame's camera. Out (RGBA16F), where the piece is what
 * the depth buffer shows there:
 *     x, y   the pixel a frame ago - the pixel now, both without the jitter (vk_motion.inc's convention)
 *     z      log2(its distance then / now) (vk_smaat.inc's zk)
 *     w      1
 * No depth attachment: the depth buffer stays the scene's, a fragment whose distance is not the picture's is dropped. */
#pragma once
#include <math.h>
#include <string.h>

/* push constants, 128 bytes: M = this frame's camera to the Vulkan clip space with the jitter, as it was drawn (row-vector
 * form as C writes it: GLSL's M * v is v x M); L0..L2 = last frame's camera to (pixel x w, pixel y w, w) + this frame's
 * jitter x w; Z = distance from depth (Z.x / (Z.y - d)), and how far a fragment may be from it: Z.z + Z.w x distance */
#define VK_PMV_PC "layout(push_constant) uniform PC { mat4 M; vec4 L0; vec4 L1; vec4 L2; vec4 Z; } pc;\n"
static const char kPmvVS[] =
    "#version 450\n" VK_PMV_PC
    "layout(std430, set = 1, binding = 0) readonly buffer SkP { vec4 sk_pal[]; };\n"
    "layout(std430, set = 1, binding = 1) readonly buffer SkV { vec4 sk_vtx[]; };\n"
    "layout(std430, set = 1, binding = 2) readonly buffer SkR { uvec4 sk_row[]; };\n"
    "layout(location = 0) out vec3 vP;\n"
    /* one bone of a pose, relative to o */
    "vec3 bone(uint r, vec4 p, vec3 o) {\n"
    "    vec4 a = sk_pal[r], b = sk_pal[r + 1u], c = sk_pal[r + 2u];\n"
    "    precise vec3 q = vec3(dot(a.xyz, p.xyz) + (a.w - o.x), dot(b.xyz, p.xyz) + (b.w - o.y), dot(c.xyz, p.xyz) + (c.w - o.z));\n"
    "    return q;\n"
    "}\n"
    /* the vertex in a frame: blended between its two poses */
    "vec3 place(uint cur, uint prev, float t, uint vb, vec3 org) {\n"
    "    vec4 v = sk_vtx[vb], n = sk_vtx[vb + 3u];\n"
    "    bool two = t < 1.0 && prev != cur;\n"
    "    uint bw = floatBitsToUint(n.y), g0 = floatBitsToUint(n.z), g1 = floatBitsToUint(n.w);\n"
    "    precise vec3 q = vec3(0.0), p = vec3(0.0);\n"
    "    for (uint j = 0u; j < 4u; j++) {\n"
    "        float w = float((bw >> (8u * j)) & 255u) * (1.0 / 255.0);\n"
    "        uint g = (((j < 2u ? g0 : g1) >> (16u * (j & 1u))) & 65535u) * 3u;\n"
    "        if (w != 0.0) {\n"
    "            q += w * bone(cur + g, v, org);\n"
    "            if (two) p += w * bone(prev + g, v, org);\n"
    "        }\n"
    "    }\n"
    "    if (two) q = p + (q - p) * t;\n"
    "    return q;\n"
    "}\n"
    "void main() {\n"
    "    uint at = uint(gl_InstanceIndex);\n"
    "    uvec4 a = sk_row[at], b = sk_row[at + 1u], c = sk_row[at + 2u], d = sk_row[at + 3u];\n"
    "    uint vb = a.y + uint(gl_VertexIndex) * 4u;\n"
    "    vec4 now = vec4(place(a.x, a.z, uintBitsToFloat(b.w), vb, uintBitsToFloat(b.xyz)), 1.0);\n"
    "    vec4 was = vec4(place(c.x, c.y, uintBitsToFloat(c.z), vb, uintBitsToFloat(d.xyz)), 1.0);\n"
    "    gl_Position = pc.M * now;\n"
    "    vP = vec3(dot(pc.L0, was), dot(pc.L1, was), dot(pc.L2, was));\n"
    "}\n";
static const char kPmvFS[] =
    "#version 450\n" VK_PMV_PC
    "layout(set = 0, binding = 0) uniform sampler2D depthTex;\n"
    "layout(location = 0) in vec3 vP;\n"
    "layout(location = 0) out vec4 o;\n"
    "void main() {\n"
    "    float D = pc.Z.x / max(pc.Z.y - texelFetch(depthTex, ivec2(gl_FragCoord.xy), 0).r, 1e-9), w = 1.0 / gl_FragCoord.w;\n"
    "    if (!(abs(w - D) <= pc.Z.z + pc.Z.w * D) || !(vP.z > 1e-2)) discard;\n"   /* (a NaN is dropped as well) */
    "    o = vec4(clamp(vP.xy / vP.z - gl_FragCoord.xy, vec2(-8192.0), vec2(8192.0)), clamp(log2(vP.z / w), -16.0, 16.0), 1.0);\n"
    "}\n";

/* cur, prev: vk_eng_set_camera's 32 numbers; org: what the draw's places are relative to. 0 = not finite. */
static int vk_pmv_consts(const float cur[32], const float prev[32], const float org[3], double w, double h, float out[32])
{
    double c[4][4], l[4][4];
    for (int k = 0; k < 4; k++) {
        double a = cur[12 + k], b = prev[12 + k];
        for (int r = 0; r < 3; r++) {
            c[r][k] = cur[4 * r + k]; l[r][k] = prev[4 * r + k];
            a += (double)org[r] * c[r][k]; b += (double)org[r] * l[r][k];
        }
        c[3][k] = a; l[3][k] = b;
    }
    /* (down the picture is +y in Vulkan's clip space and -y in the epilogue's: vk_upscale.inc, PS3RECOMP_UP_MV_YFIX) */
    const double Sx = cur[16], Sy = -(double)cur[17], Sz = cur[18], Oz = cur[19];
    const double Ox = (double)cur[20] + cur[24], Oy = -((double)cur[21] + cur[25]);
    const double Px = 0.5 * w * ((double)prev[20] + 1.0 + cur[24]), Py = 0.5 * h * (1.0 - (double)prev[21] - cur[25]);
    for (int r = 0; r < 4; r++) {
        out[4 * r + 0] = (float)(c[r][0] * Sx + c[r][3] * Ox);
        out[4 * r + 1] = (float)(c[r][1] * Sy + c[r][3] * Oy);
        out[4 * r + 2] = (float)(c[r][2] * Sz + c[r][3] * Oz);
        out[4 * r + 3] = (float)c[r][3];
        out[16 + r] = (float)(0.5 * w * l[r][0] * Sx + l[r][3] * Px);
        out[20 + r] = (float)(0.5 * h * l[r][1] * Sy + l[r][3] * Py);
        out[24 + r] = (float)l[r][3];
    }
    const double n = cur[27], f = cur[28];
    if (!(f > n && n > 0.0)) return 0;
    out[28] = (float)(2.0 * f * n * Sz / (f - n)); out[29] = (float)((f + n) * Sz / (f - n) + Oz);
    out[30] = 0.5f; out[31] = 0.002f;
    for (int i = 0; i < 32; i++) { unsigned u; memcpy(&u, &out[i], 4); if ((u & 0x7F800000u) == 0x7F800000u) return 0; }
    return 1;
}
