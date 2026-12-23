/*
 * The clustered light pass (pc/gpu, track R2b): PS3_PC_LIGHT_CLUSTER, default 1. vk_light_cluster.inc records it,
 * pc_light_list.h fills its buffer, tests/test_vk_light_cluster.c runs both against the original pass on the GPU.
 *
 * A cluster is a 16x16 pixel tile x one of 64 distance slices (by distance from the camera, ~16% deep each). A pixel's
 * lights are the tile's list AND its slice's list, so the full 3D table never has to exist.
 *
 *   kVkLclBoundsCS   one group per tile: reads each depth texel once; the box of the tile's real positions and the
 *                    slices they lie in. Tiles without geometry get no slice and cost nothing after this.
 *   kVkLclCellsCS    one group per 8x8 tiles: the box of the whole cell against every light, then each tile against the
 *                    cell's lights only. Writes the tiles' light bits and one instance-free indirect draw of the tiles
 *                    that have a light.
 *   kVkLclVS + FS    the light pass's own arithmetic (rsx_vk_passes_glsl.h) for the lit tiles only. Everything else
 *                    keeps the render pass's clear value, which is what the original writes for an unlit pixel.
 *
 * A test may only drop a light that adds nothing to any pixel of the tile: the boxes are widened by 1e-5 of their
 * coordinates, the reach by 0.1%, the slices by the CPU side, the cone by 0.01 of its cosine.
 *
 * NaN: a pixel whose position is not finite is unlit and does not enter the boxes; pc_light_list.h drops lights with
 * a value that is not finite.
 */
#ifndef PS3RECOMP_RSX_VK_LIGHT_CLUSTER_GLSL_H
#define PS3RECOMP_RSX_VK_LIGHT_CLUSTER_GLSL_H

/* set 0: 0 the light block (GLParams, as the original's; dir.w = the reach squared), 1 normals, 2 depth,
 * 3 work (GPU memory), 4 the tiles' bits, 5 the indirect draw + its tile list, 6 host (slice lists, numbers) */
#define VK_LCL_COMMON \
"#version 450\n" \
"struct GLight { vec4 pos_type; vec4 col_inner; vec4 oacbn; vec4 dir; };\n" \
"layout(std140, set = 0, binding = 0) uniform GLParams { vec4 m[4]; vec4 misc; GLight l[1020]; } p;\n" \
"#define TX ((int(p.misc.z) + 15) >> 4)\n" \
"#define TY ((int(p.misc.w) + 15) >> 4)\n" \
"#define NL min(int(p.misc.y), 1020)\n" \
"#define STRIDE ((NL + 31) >> 5)\n" \
"int lcl_slice(vec3 P) { return clamp(int(floor(log2(max(dot(P, P), 1.0)) * 2.2857142)), 0, 63); }\n" \
"bool lcl_pos(ivec2 px, float zraw, out vec3 P) {\n"          /* the light pass's own formula; false = no geometry */ \
"    uint z24 = uint(clamp(zraw, 0.0, 1.0) * 16777215.0);\n" \
"    P = vec3(0.0);\n" \
"    if (z24 >= 0xFFFFFFu) return false;\n" \
"    float zf = float(z24) / 16777216.0;\n" \
"    float u = float(px.x) / p.misc.z, v = float(px.y) / p.misc.w;\n" \
"    vec4 h = u * p.m[0] + v * p.m[1] + zf * p.m[2] + p.m[3];\n" \
"    P = h.xyz / h.w;\n" \
"    return true;\n" \
"}\n" \
"bool lcl_finite(vec3 P) { return dot(P, P) < 1.0e30; }\n"
#define VK_LCL_WORK(Q) \
"struct TileB { vec4 mn; vec4 mx; };\n"                       /* .w: the slices' bits 0-31 / 32-63 */ \
"layout(std430, set = 0, binding = 3) " Q " buffer Work { uint sm[2048]; TileB t[]; } wk;\n"
#define VK_LCL_BITS(Q) "layout(std430, set = 0, binding = 4) " Q " buffer Bits { uint b[]; } bt;\n"
#define VK_LCL_DRAW(Q) "layout(std430, set = 0, binding = 5) " Q " buffer Draw { uint vc, ic, fv, fi; uint t[]; } dr;\n"
#define VK_LCL_HOST(Q) "layout(std430, set = 0, binding = 6) " Q " buffer Host { uint sm[2048]; uvec2 ls[1020]; uint flags; uint n_geo, n_lit, n_sum, n_max; } hs;\n"

/* floats ordered as signed integers, for the atomic min / max (the mapping is its own inverse) */
#define VK_LCL_ORD \
"int f2o(float f) { int i = floatBitsToInt(f); return i ^ int(uint(i >> 31) >> 1); }\n" \
"float o2f(int i) { return intBitsToFloat(i ^ int(uint(i >> 31) >> 1)); }\n"

static const char kVkLclBoundsCS[] =
VK_LCL_COMMON VK_LCL_WORK("") VK_LCL_DRAW("writeonly") VK_LCL_HOST("readonly") VK_LCL_ORD
"layout(local_size_x = 8, local_size_y = 8) in;\n"
"layout(set = 0, binding = 2) uniform sampler2D zt;\n"
"shared int gmn[3]; shared int gmx[3]; shared uint gsl[2];\n"
"void main() {\n"
"    uint idx = gl_LocalInvocationIndex;\n"
"    if (idx == 0u) {\n"
"        for (int k = 0; k < 3; k++) { gmn[k] = 0x7FFFFFFF; gmx[k] = int(0x80000000u); }\n"
"        gsl[0] = 0u; gsl[1] = 0u;\n"
"    }\n"
"    memoryBarrierShared(); barrier();\n"
"    ivec2 lim = ivec2(p.misc.zw);\n"
"    ivec2 b = ivec2(gl_WorkGroupID.xy) * 16 + ivec2(gl_LocalInvocationID.xy) * 2;\n"
"    vec3 mn = vec3(3.0e38), mx = vec3(-3.0e38); uint s0 = 0u, s1 = 0u;\n"
"    for (int k = 0; k < 4; k++) {\n"
"        ivec2 px = b + ivec2(k & 1, k >> 1);\n"
"        if (px.x >= lim.x || px.y >= lim.y) continue;\n"
"        vec3 P;\n"
"        if (!lcl_pos(px, texelFetch(zt, px, 0).x, P) || !lcl_finite(P)) continue;\n"
"        mn = min(mn, P); mx = max(mx, P);\n"
"        int s = lcl_slice(P);\n"
"        if (s < 32) s0 |= 1u << uint(s); else s1 |= 1u << uint(s - 32);\n"
"    }\n"
"    if ((s0 | s1) != 0u) {\n"
"        for (int k = 0; k < 3; k++) { atomicMin(gmn[k], f2o(mn[k])); atomicMax(gmx[k], f2o(mx[k])); }\n"
"        if (s0 != 0u) atomicOr(gsl[0], s0);\n"
"        if (s1 != 0u) atomicOr(gsl[1], s1);\n"
"    }\n"
"    memoryBarrierShared(); barrier();\n"
"    uint tile = gl_WorkGroupID.y * uint(TX) + gl_WorkGroupID.x;\n"
"    if (idx == 0u) {\n"
"        vec3 a = vec3(0.0), c = vec3(0.0);\n"
"        if ((gsl[0] | gsl[1]) != 0u) {\n"
"            a = vec3(o2f(gmn[0]), o2f(gmn[1]), o2f(gmn[2])); c = vec3(o2f(gmx[0]), o2f(gmx[1]), o2f(gmx[2]));\n"
"            vec3 am = max(abs(a), abs(c));\n"
"            float e = 1.0e-5 * (max(am.x, max(am.y, am.z)) + 1.0);\n"
"            a -= vec3(e); c += vec3(e);\n"
"        }\n"
"        wk.t[tile].mn = vec4(a, uintBitsToFloat(gsl[0]));\n"
"        wk.t[tile].mx = vec4(c, uintBitsToFloat(gsl[1]));\n"
"        if (tile == 0u) { dr.vc = 0u; dr.ic = 1u; dr.fv = 0u; dr.fi = 0u; }\n"
"    }\n"
"    if (tile < 32u) wk.sm[tile * 64u + idx] = hs.sm[tile * 64u + idx];\n"   /* the slice lists into GPU memory */
"}\n";

static const char kVkLclCellsCS[] =
VK_LCL_COMMON VK_LCL_WORK("readonly") VK_LCL_BITS("writeonly") VK_LCL_DRAW("") VK_LCL_HOST("") VK_LCL_ORD
"layout(local_size_x = 8, local_size_y = 8) in;\n"
"shared int gmn[3]; shared int gmx[3]; shared uint gsl[2]; shared uint gm[32];\n"
"bool reaches(int k, vec3 mn, vec3 mx, uvec2 sl) {\n"
"    uvec2 ls = hs.ls[k] & sl;\n"
"    if ((ls.x | ls.y) == 0u) return false;\n"
"    vec4 pt = p.l[k].pos_type; vec4 dr2 = p.l[k].dir;\n"
"    vec3 dv = pt.xyz - clamp(pt.xyz, mn, mx);\n"
"    if (dot(dv, dv) > dr2.w * 1.001) return false;\n"
"    if (pt.w > 2.25) {\n"                                    /* a spot light whose cone can be tested */
"        float ca = p.l[k].oacbn.z - 0.01, sa = sqrt(max(1.0 - ca * ca, 0.0));\n"
"        vec3 v = 0.5 * (mn + mx) - pt.xyz; float r = 0.505 * length(mx - mn) + 1.0e-3;\n"
"        float v1 = dot(v, dr2.xyz);\n"
"        if (ca * sqrt(max(dot(v, v) - v1 * v1, 0.0)) - v1 * sa > r) return false;\n"
"    }\n"
"    return true;\n"
"}\n"
"void main() {\n"
"    uint idx = gl_LocalInvocationIndex;\n"
"    if (idx < 32u) gm[idx] = 0u;\n"
"    if (idx == 0u) {\n"
"        for (int k = 0; k < 3; k++) { gmn[k] = 0x7FFFFFFF; gmx[k] = int(0x80000000u); }\n"
"        gsl[0] = 0u; gsl[1] = 0u;\n"
"    }\n"
"    memoryBarrierShared(); barrier();\n"
"    ivec2 tl = ivec2(gl_GlobalInvocationID.xy);\n"
"    int tx = TX, ty = TY, n = NL, stride = STRIDE;\n"
"    bool in_grid = tl.x < tx && tl.y < ty;\n"
"    int tile = tl.y * tx + tl.x;\n"
"    vec4 a = vec4(0.0), c = vec4(0.0); uvec2 sl = uvec2(0u);\n"
"    if (in_grid) { a = wk.t[tile].mn; c = wk.t[tile].mx; sl = uvec2(floatBitsToUint(a.w), floatBitsToUint(c.w)); }\n"
"    bool geo = (sl.x | sl.y) != 0u;\n"
"    if (geo) {\n"
"        for (int k = 0; k < 3; k++) { atomicMin(gmn[k], f2o(a[k])); atomicMax(gmx[k], f2o(c[k])); }\n"
"        atomicOr(gsl[0], sl.x); atomicOr(gsl[1], sl.y);\n"
"    }\n"
"    memoryBarrierShared(); barrier();\n"
"    uvec2 cs = uvec2(gsl[0], gsl[1]);\n"
"    if ((cs.x | cs.y) != 0u) {\n"
"        vec3 cmn = vec3(o2f(gmn[0]), o2f(gmn[1]), o2f(gmn[2])), cmx = vec3(o2f(gmx[0]), o2f(gmx[1]), o2f(gmx[2]));\n"
"        for (int k = int(idx); k < n; k += 64)\n"
"            if (reaches(k, cmn, cmx, cs)) atomicOr(gm[k >> 5], 1u << uint(k & 31));\n"
"    }\n"
"    memoryBarrierShared(); barrier();\n"
"    if (!in_grid) return;\n"
"    uint sum = 0u, kept = 0u;\n"
"    if (geo) {\n"
"        for (int w = 0; w < stride; w++) {\n"
"            uint bits = gm[w], o = 0u;\n"
"            while (bits != 0u) {\n"
"                int j = findLSB(bits); bits &= bits - 1u;\n"
"                if (reaches(w * 32 + j, a.xyz, c.xyz, sl)) o |= 1u << uint(j);\n"
"            }\n"
"            if (o != 0u) { bt.b[tx * ty + tile * stride + w] = o; sum |= 1u << uint(w); kept += uint(bitCount(o)); }\n"
"        }\n"
"    }\n"
"    bt.b[tile] = sum;\n"
"    if (sum != 0u) {\n"
"        uint at = atomicAdd(dr.vc, 6u) / 6u;\n"
"        dr.t[at] = uint(tl.x) | (uint(tl.y) << 16);\n"
"    }\n"
"    if (hs.flags != 0u) {\n"                                 /* PS3_PC_LIGHT_LOG: numbers for the log */
"        if (geo) atomicAdd(hs.n_geo, 1u);\n"
"        if (sum != 0u) { atomicAdd(hs.n_lit, 1u); atomicAdd(hs.n_sum, kept); atomicMax(hs.n_max, kept); }\n"
"    }\n"
"}\n";

static const char kVkLclVS[] =
VK_LCL_COMMON VK_LCL_DRAW("readonly")
"void main() {\n"
"    uint t = dr.t[gl_VertexIndex / 6];\n"
"    int c = gl_VertexIndex % 6;\n"
"    vec2 k = vec2((c == 1 || c == 2 || c == 4) ? 1.0 : 0.0, (c == 2 || c == 4 || c == 5) ? 1.0 : 0.0);\n"
"    vec2 px = (vec2(float(t & 0xFFFFu), float(t >> 16)) + k) * 16.0;\n"
"    gl_Position = vec4(px / p.misc.zw * 2.0 - 1.0, 0.0, 1.0);\n"
"}\n";

/* The original's arithmetic, statement for statement (VK_LIGHT_GLSL_X), behind the list walk. A pixel no listed light
 * can reach leaves before the normals are read, with the value the original's empty sum gives. */
#define VK_LCL_FS(QDEF) \
VK_LCL_COMMON VK_LCL_WORK("readonly") VK_LCL_BITS("readonly") \
QDEF \
"float ign(vec2 q) { return fract(52.9829189 * fract(dot(q, vec2(0.06711056, 0.00583715)))); }\n" \
"layout(set = 0, binding = 1) uniform sampler2D nt;\n" \
"layout(set = 0, binding = 2) uniform sampler2D zt;\n" \
"layout(location = 0) out vec4 o_diff;\n" \
"layout(location = 1) out vec4 o_spec;\n" \
"void main() {\n" \
"    ivec2 px = ivec2(gl_FragCoord.xy);\n" \
"    o_diff = vec4(0.0); o_spec = vec4(0.0);\n" \
"    vec3 P;\n" \
"    if (!lcl_pos(px, texelFetch(zt, px, 0).x, P)) return;\n" \
"    o_diff = vec4(0.0, 0.0, 0.0, 90.0 / 255.0);\n" \
"    if (!lcl_finite(P)) return;\n" \
"    ivec2 tl = px >> 4;\n" \
"    int tx = TX, tile = tl.y * tx + tl.x, row = tx * TY + tile * STRIDE, sl = lcl_slice(P) * 32;\n" \
"    uint sum = bt.b[tile], live = 0u;\n" \
"    for (uint s = sum; s != 0u; s &= s - 1u) { int w = findLSB(s); if ((bt.b[row + w] & wk.sm[sl + w]) != 0u) live |= 1u << uint(w); }\n" \
"    if (live == 0u) return;\n" \
"    vec4 nr = floor(texelFetch(nt, px, 0) * 255.0 + 0.5);\n" \
"    vec3 N = normalize(nr.rgb * (2.0 / 255.0) - 1.0);\n" \
"    float s = exp2(nr.a * (8.0 / 255.0) - 0.88896);\n" \
"    vec3 V = -normalize(P);\n" \
"    vec3 acc = vec3(0.0); float sp = 0.0;\n" \
"    while (live != 0u) {\n" \
"        int wi = findLSB(live); live &= live - 1u;\n" \
"        uint bits = bt.b[row + wi] & wk.sm[sl + wi];\n" \
"        while (bits != 0u) {\n" \
"            int k = wi * 32 + findLSB(bits); bits &= bits - 1u;\n" \
"            vec4 pt = p.l[k].pos_type, dirr = p.l[k].dir;\n" \
"            vec3 Lv = pt.xyz - P;\n" \
"            if (dot(Lv, Lv) > dirr.w) continue;\n" \
"            GLight L = p.l[k];\n" \
"            float d = length(Lv); vec3 l = Lv / d;\n" \
"            float ndl = max(dot(N, l), 0.0);\n" \
"            float att = clamp((L.oacbn.x - d) / (L.oacbn.x - L.col_inner.w), 0.0, 1.0); att *= att;\n" \
"            if (pt.w > 1.5) {\n" \
"                float c = clamp((dot(-l, L.dir.xyz) - L.oacbn.z) * -L.oacbn.y, 0.0, 1.0);\n" \
"                att *= c * c * (d > L.oacbn.w ? 1.0 : 0.0);\n" \
"            }\n" \
"            float w = att * ndl;\n" \
"            if (!(w > 0.0)) continue;\n" \
"            vec3 C = L.col_inner.xyz * p.misc.x;\n" \
"            float ndh = max(dot(N, normalize(l + V)), 0.0);\n" \
"            acc += w * C;\n" \
"            sp += w * length(C) * (1.0 + 25.0 / 27.0 * s) * pow(1.0 + s * (1.0 - ndh), -8.0);\n" \
"        }\n" \
"    }\n" \
"    const float K = 0.35355339 * 255.0;\n" \
"    vec3 q = sqrt(max(acc, vec3(0.0)));\n" \
"    float a = min(255.0, floor(max(1.0, max(q.r, max(q.g, q.b))) * K));\n" \
"    float dn = ign(gl_FragCoord.xy);\n" \
"    o_diff = vec4(min(vec3(255.0), LQ(q * K * 255.0 / a, dn)), a) / 255.0;\n" \
"    o_spec = vec4(0.0, 0.0, 0.0, min(255.0, LQ(sqrt(sp) * K, fract(dn + 0.5))) / 255.0);\n" \
"}\n"
static const char kVkLclFS[] = VK_LCL_FS("#define LQ(x, n) floor(x)\n");
static const char kVkLclDitherFS[] = VK_LCL_FS("#define LQ(x, n) max(floor((x) + (n) - 0.5), 0.0)\n");

#endif
