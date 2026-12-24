/* rsx_vk_arcs_glsl.h -- the arcs' compute pass (pc/arcs; vk_arcs.inc runs it): one invocation per arc or branch, from the
 * record (pc_arcs.h) to the ribbon's vertices in the pipelines' own float4 layout. The maths is pc_arc_eval.h, the same
 * text the CPU fallback compiles.
 *   binding 0  records and jobs, rows of 4 floats. A job: bits: the record's first row | the arc's place in it |
 *              (a streak's or a trail's: its place | PC_REC_.. << 24) | the first float4 of its vertices | slots: position, colour, direction, corner (5 bits each, 31 = none), nslots << 20
 *   binding 1  the vertices
 *   push       the row of the counts (written until the submission) | the first job's row | float4s in binding 1 | the last
 *              row of binding 0: whatever a record says, nothing outside the two buffers is touched
 * No arrays in private memory (pc_arc_eval.h says why): joints and lengths are made in the order they are asked for. */
#ifndef RSX_VK_ARCS_GLSL_H
#define RSX_VK_ARCS_GLSL_H
#define VK_ARC_GROUP 8u              /* arcs per workgroup */

static const char kArcsHead[] =
"#version 450\n"
"layout(local_size_x = 8) in;\n"
"layout(set = 0, binding = 0, std430) readonly buffer Rec { vec4 rec[]; };\n"
"layout(set = 0, binding = 1, std430) writeonly buffer Out { vec4 outv[]; };\n"
"layout(push_constant) uniform PC { uvec4 pc; };\n"
"vec3 g_sum;\n"            /* the zigzag: where joint g_at lies, the last direction */
"vec3 g_prev;\n"
"uint g_at;\n"
"uint g_seen;\n"           /* the path in 31 pieces: the piece, the lengths where it begins and ends, its end */
"float g_l0;\n"
"float g_l1;\n"
"vec3 g_end;\n"
"float g_param;\n"
"uint g_base;\n"
"uint g_out;\n"
"uint g_slots;\n"
"uint g_fade;\n"
"vec4 R(uint i) { return rec[min(i, pc.w)]; }\n"
"vec4 F(uint i) { return rec[min(g_fade + i, pc.w)]; }\n"
"void fx_vert(uint i, vec4 pos, vec4 col, vec4 dv, vec4 corner) {\n"
"    uint ns = g_slots >> 20;\n"
"    uint sp = g_slots & 31u, sc = (g_slots >> 5) & 31u, sd = (g_slots >> 10) & 31u, sk = (g_slots >> 15) & 31u;\n"
"    uint o = g_out + i * ns;\n"
"    if (o > pc.z - ns) return;\n"
"    for (uint s = 0u; s < ns; s++)\n"
"        outv[o + s] = s == sp ? pos : s == sc ? col : s == sd ? dv : s == sk ? corner : vec4(0.0, 0.0, 0.0, 1.0);\n"
"}\n";

/* the text as it stands (# keeps the names from being expanded: windows.h has a min and a max) */
#define PC_ARC_SRC(...) #__VA_ARGS__ "\n",
static const char* const kArcsEval[] = {
#include "../pc_arc_eval.h"
#include "../pc_trail_eval.h"
};
#undef PC_ARC_SRC

static const char kArcsGlue[] =
"float arc_walk(uint seed, uint n, bool whole, float cone, float lo, float span) {\n"
"    arc_walk_start();\n"
"    for (uint i = 0u; i < n; i++) arc_walk_step(seed, n, whole, cone, lo, span, i);\n"
"    float total = g_sum.x;\n"
"    arc_walk_start();\n"
"    g_at = 0u;\n"
"    return total;\n"
"}\n"
"vec3 arc_joint(uint seed, uint n, bool whole, float cone, float lo, float span, uint i) {\n"     /* i only goes up */
"    for (; g_at < min(i, n); g_at++) arc_walk_step(seed, n, whole, cone, lo, span, g_at);\n"
"    return g_sum;\n"
"}\n"
"void path_next(vec3 p0, vec3 span, vec3 d0, vec3 d1) {\n"                                       /* the piece g_seen .. g_seen + 1 */
"    vec3 q = arc_along(p0, span, d0, d1, float(g_seen + 1u) * (1.0 / 31.0));\n"
"    vec3 e = q - g_end;\n"
"    g_l0 = g_l1; g_l1 += sqrt(max(dot(e, e), 0.0)); g_end = q;\n"
"}\n"
"void path_first(vec3 p0, vec3 span, vec3 d0, vec3 d1) { g_seen = 0u; g_l1 = 0.0; g_end = p0; path_next(p0, span, d0, d1); }\n"
"float arc_path(vec3 p0, vec3 span, vec3 d0, vec3 d1) {\n"
"    path_first(p0, span, d0, d1);\n"
"    while (g_seen < 30u) { g_seen++; path_next(p0, span, d0, d1); }\n"
"    float s = g_l1;\n"
"    path_first(p0, span, d0, d1);\n"
"    return s;\n"
"}\n"
"float arc_seek(vec3 p0, vec3 span, vec3 d0, vec3 d1, float d) {\n"                              /* d mostly goes up: back means from the start again */
"    if (g_seen > 0u && g_l0 > d) path_first(p0, span, d0, d1);\n"
"    while (g_seen < 30u && d > g_l1) { g_seen++; path_next(p0, span, d0, d1); }\n"
"    return (arc_inv(g_l1 - g_l0) * (d - g_l0) + float(g_seen)) * (1.0 / 31.0);\n"
"}\n"
"void arc_put(uint i, vec4 pos, vec4 dv, vec4 col) {\n"
"    uint ns = g_slots >> 20;\n"
"    uint sp = g_slots & 31u, sc = (g_slots >> 5) & 31u, sd = (g_slots >> 10) & 31u, sk = (g_slots >> 15) & 31u;\n"
"    vec4 k = R(g_base + 5u);\n"
"    for (uint c = 0u; c < 2u; c++) {\n"
"        uint o = g_out + (i * 2u + c) * ns;\n"
"        if (o > pc.z - ns) return;\n"
"        for (uint s = 0u; s < ns; s++)\n"
"            outv[o + s] = s == sp ? pos : s == sc ? col : s == sd ? dv : vec4(s == sk ? (c == 0u ? k.x : k.y) : 0.0, 0.0, 0.0, 1.0);\n"
"    }\n"
"}\n";
static const char kArcsMain[] =
"void main() {\n"
"    uint i = gl_GlobalInvocationID.x;\n"
"    if (i >= floatBitsToUint(R(pc.x).w)) return;\n"        /* the count beside the indirect group counts */
"    uvec4 job = floatBitsToUint(R(pc.y + i));\n"
"    g_out = job.z; g_slots = job.w;\n"
"    uint kind = job.y >> 24;\n"
"    if (kind == 0u) { arc_run(job.x, job.y); return; }\n"
"    g_base = job.x;\n"
"    g_fade = floatBitsToUint(R(job.x).z);\n"
"    if (kind == 2u) streak_run(job.y & 0xFFFFFFu); else trail_run(job.y & 0xFFFFFFu);\n"
"}\n";
#endif
