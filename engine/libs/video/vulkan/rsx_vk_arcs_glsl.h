/* rsx_vk_arcs_glsl.h -- the arcs' compute pass (pc/arcs; vk_arcs.inc runs it): one invocation per arc or branch, from the
 * record (pc_arcs.h) to the ribbon's vertices in the pipelines' own float4 layout. The maths is pc_arc_eval.h, the same
 * text the CPU fallback compiles.
 *   binding 0  records and jobs, rows of 4 floats. A job: bits: the record's first row | the arc's place in it |
 *              (a streak's or a trail's: its place | PC_REC_.. << 24) | the first float4 of its vertices | slots: position, colour, direction, corner (5 bits each, 31 = none), nslots << 20
 *   binding 1  the vertices
 *   push       the first job's row, how many: rows of the buffer that hold the counts (written until the submission) */
#ifndef RSX_VK_ARCS_GLSL_H
#define RSX_VK_ARCS_GLSL_H
#define VK_ARC_GROUP 8u              /* arcs per workgroup */

static const char kArcsHead[] =
"#version 450\n"
"layout(local_size_x = 8) in;\n"
"layout(set = 0, binding = 0, std430) readonly buffer Rec { vec4 rec[]; };\n"
"layout(set = 0, binding = 1, std430) writeonly buffer Out { vec4 outv[]; };\n"
"layout(push_constant) uniform PC { uvec4 pc; };\n"
"vec3 g_pos[22];\n"
"float g_tab[32];\n"
"float g_param;\n"
"uint g_base;\n"
"uint g_out;\n"
"uint g_slots;\n"
"uint g_fade;\n"
"vec4 R(uint i) { return rec[i]; }\n"
"vec4 F(uint i) { return rec[g_fade + i]; }\n"
"void fx_vert(uint i, vec4 pos, vec4 col, vec4 dv, vec4 corner) {\n"
"    uint ns = g_slots >> 20;\n"
"    uint sp = g_slots & 31u, sc = (g_slots >> 5) & 31u, sd = (g_slots >> 10) & 31u, sk = (g_slots >> 15) & 31u;\n"
"    uint o = g_out + i * ns;\n"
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
"float arc_walk(uint seed, uint n, bool whole, float cone, float lo, float span) { return arc_walk_make(seed, n, whole, cone, lo, span); }\n"
"void arc_put(uint i, vec4 pos, vec4 dv, vec4 col) {\n"
"    uint ns = g_slots >> 20;\n"
"    uint sp = g_slots & 31u, sc = (g_slots >> 5) & 31u, sd = (g_slots >> 10) & 31u, sk = (g_slots >> 15) & 31u;\n"
"    vec4 k = rec[g_base + 5u];\n"
"    for (uint c = 0u; c < 2u; c++) {\n"
"        uint o = g_out + (i * 2u + c) * ns;\n"
"        for (uint s = 0u; s < ns; s++)\n"
"            outv[o + s] = s == sp ? pos : s == sc ? col : s == sd ? dv : vec4(s == sk ? (c == 0u ? k.x : k.y) : 0.0, 0.0, 0.0, 1.0);\n"
"    }\n"
"}\n";
static const char kArcsMain[] =
"void main() {\n"
"    uint i = gl_GlobalInvocationID.x;\n"
"    if (i >= floatBitsToUint(rec[pc.x].w)) return;\n"        /* the count beside the indirect group counts */
"    uvec4 job = floatBitsToUint(rec[pc.y + i]);\n"
"    g_out = job.z; g_slots = job.w;\n"
"    uint kind = job.y >> 24;\n"
"    if (kind == 0u) { arc_run(job.x, job.y); return; }\n"
"    g_base = job.x;\n"
"    g_fade = floatBitsToUint(rec[job.x].z);\n"
"    if (kind == 2u) streak_run(job.y & 0xFFFFFFu); else trail_run(job.y & 0xFFFFFFu);\n"
"}\n";
#endif
