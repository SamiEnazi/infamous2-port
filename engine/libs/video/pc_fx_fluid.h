/* pc_fx_fluid.h -- (not the PS3's) the air round the camera as a fluid, for smoke and sparks (PS3_PC_FX_FLUID).
 *
 * A box of 64 x 64 x 32 cells of 50 cm goes with the camera. Every cell holds the air's speed and how much smoke is there. A step:
 *   0  the air carries itself along; what the particles left in the cells pushes it, fire's smoke is hot: it rises and swells; people, cars and
 *      things push it (pc_hits.h); a cell is a wall where the picture's depth shows one, and stays one while it is out of sight
 *   1  the curl of the speed   2  the small eddies a grid this coarse loses are given back (vorticity confinement)
 *   3  how much flows out of each cell   4  the pressure that stops that (red-black, FXL_ROUNDS times)   5  the pressure's push: the air flows round
 *      walls and things and closes again behind them
 * The particles then read the air's speed and leave their own (breathe() in pc_fx_gpu.h). One storage buffer holds everything; a cell's place in it is
 * its place in the world modulo the box, so nothing is moved when the box does. No vendor's library or extension: any Vulkan 1.0 device runs it. */
#ifndef PC_FX_FLUID_H
#define PC_FX_FLUID_H
#define FXL_X 64
#define FXL_Y 64
#define FXL_Z 32
#define FXL_CELL   50.0f         /* cm */
#define FXL_ROUNDS 8u
#define FXL_WORDS  (20u * FXL_X * FXL_Y * FXL_Z)     /* speed twice, curl (4 each), pressure, outflow, what the particles leave (5), walls */
#define FXL_BYTES  (4u * FXL_WORDS)                  /* 10 MB */
#define FXL_WALLS  32u           /* fxg_globals.misc[2]: the depth picture is there for the walls */

/* both shaders: the buffer and where things are in it */
#define FXL_GLSL \
"const ivec3 FL_S = ivec3(64, 64, 32);\n" \
"const uint FL_N = 131072u, FL_A = 0u, FL_B = FL_N * 4u, FL_C = FL_N * 8u, FL_P = FL_N * 12u, FL_D = FL_N * 13u, FL_SP = FL_N * 14u, FL_W = FL_N * 19u;\n" \
"layout(std430, set = 0, binding = 8) buffer FB { uint fb_[]; };\n" \
"uint fl_ix(ivec3 c) { return uint(c.x & 63) | uint(c.y & 63) << 6 | uint(c.z & 31) << 12; }\n" \
"bool fl_box(ivec3 c, vec3 o) { ivec3 d = c - ivec3(o); return all(greaterThanEqual(d, ivec3(0))) && all(lessThan(d, FL_S)); }\n" \
"bool fl_in(ivec3 c) { return fl_box(c, g.fluid[0].xyz); }\n" \
"vec4 fl_v(uint at, uint i) { uint o = at + i * 4u; return uintBitsToFloat(uvec4(fb_[o], fb_[o + 1u], fb_[o + 2u], fb_[o + 3u])); }\n" \
"float fl_f(uint at, uint i) { return uintBitsToFloat(fb_[at + i]); }\n"

static const char kPcFluidCS[] =
"#version 450\n" FXG_DEPTH_GLSL
FXG_G_GLSL
FXL_GLSL
"layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;\n"
"layout(push_constant) uniform PC { uint pass_, odd; } pc;\n"
"void put(uint at, uint i, vec4 v) { uint o = at + i * 4u; uvec4 u = floatBitsToUint(v); fb_[o] = u.x; fb_[o + 1u] = u.y; fb_[o + 2u] = u.z; fb_[o + 3u] = u.w; }\n"
"bool wall(ivec3 c) { return fl_in(c) && fl_f(FL_W, fl_ix(c)) > 0.5; }\n"
"vec4 at_(uint b, ivec3 c) { return fl_in(c) ? fl_v(b, fl_ix(c)) : vec4(0.0); }\n"
"vec4 before(vec3 w) {\n"
"  vec3 q = w / g.fluid[0].w - 0.5; ivec3 b = ivec3(floor(q)); vec3 f = q - vec3(b); vec4 r = vec4(0.0);\n"
"  for (int i = 0; i < 8; i++) { ivec3 d = ivec3(i & 1, i >> 1 & 1, i >> 2), c = b + d; if (!fl_box(c, g.fluid[1].xyz)) continue;\n"
"    vec3 k = mix(1.0 - f, f, vec3(d)); r += fl_v(FL_A, fl_ix(c)) * (k.x * k.y * k.z); }\n"
"  return r; }\n"
"#ifdef DEPTH\n"
"layout(set = 0, binding = 7) uniform sampler2D t_z;\n"
"float zat(ivec2 p) { float n = g.hit[0].w, e = 1.0e-6 * n; return n * (1.0 + e) / max(1.0 + e - texelFetch(t_z, clamp(p, ivec2(0), ivec2(g.hit[4].xy) - 1), 0).r, 1.0e-5); }\n"
"vec3 wat(ivec2 p) { vec2 q = (vec2(p) + 0.5) / g.hit[4].xy * 2.0 - 1.0;\n"
"  return zat(p) * (g.hit[3].xyz + g.hit[1].xyz * (g.hit[1].w * q.x) - g.hit[2].xyz * (g.hit[2].w * q.y)); }\n"
"float seen(vec3 w, float old) {\n"
"  vec3 q = w - g.hit[0].xyz; float z = dot(q, g.hit[3].xyz); if (z < 2.0 * g.hit[0].w) return old;\n"
"  vec2 s = vec2(dot(q, g.hit[1].xyz) / (g.hit[1].w * z), -dot(q, g.hit[2].xyz) / (g.hit[2].w * z)); if (any(greaterThan(abs(s), vec2(0.995)))) return old;\n"
"  ivec2 px = ivec2((s * 0.5 + 0.5) * g.hit[4].xy); float sz = zat(px);\n"
"  if (z <= sz) return old * 0.6;\n"
"  vec3 c = wat(px), r = wat(px + ivec2(1, 0)) - c, l = c - wat(px - ivec2(1, 0)), u = wat(px - ivec2(0, 1)) - c, d = c - wat(px + ivec2(0, 1));\n"
"  if (abs(dot(l, g.hit[3].xyz)) < abs(dot(r, g.hit[3].xyz))) r = l;\n"
"  if (abs(dot(d, g.hit[3].xyz)) < abs(dot(u, g.hit[3].xyz))) u = d;\n"
"  vec3 n = cross(r, u); float nl = length(n); if (!(nl > 0.0)) return old;\n"
"  float deep = abs(dot(q - c, n / nl));\n"
"  return deep < 1.2 * g.fluid[0].w ? mix(old, 1.0, 0.4) : old; }\n"
"#endif\n"
"void step_(ivec3 c, uint i) {\n"
"  float h = g.fluid[1].w, cell = g.fluid[0].w; vec3 w = (vec3(c) + 0.5) * cell; bool old = fl_box(c, g.fluid[1].xyz);\n"
"  float so = old ? fl_f(FL_W, i) : 0.0;\n"
"#ifdef DEPTH\n"
"  if ((g.misc.z & 32) != 0) so = seen(w, so);\n"
"#endif\n"
"  uint o = FL_SP + i * 5u; vec4 v = vec4(0.0); float grow = 0.0;\n"
"  if (old) {\n"
"    v = before(w - fl_v(FL_A, i).xyz * h);\n"
"    float m = float(fb_[o + 3u]) / 256.0, hot = float(fb_[o + 4u]) / 256.0;\n"
"    if (m > 0.0) { vec3 p = vec3(ivec3(fb_[o], fb_[o + 1u], fb_[o + 2u])) / (16.0 * m); v.xyz += (clamp(p, -4000.0, 4000.0) - v.xyz) * (1.0 - exp(-h * min(m * 3.0, 12.0))); }\n"
"    v.w = m > v.w ? mix(v.w, min(m, 12.0), 1.0 - exp(-8.0 * h)) : v.w * exp(-1.5 * h);\n"
"    v.z += 300.0 * min(hot, 1.5) * h;\n"
"    grow = min(2.5 * min(hot, 1.5) + 0.8 * max(v.w - 2.5, 0.0), 6.0);\n"
"    v.xyz *= exp(-0.35 * h);\n"
"  }\n"
"  int n = min(int(g.hit[4].z), 16);\n"
"  for (int k = 0; k < n; k++) { vec4 a = g.mv[k * 2], b = g.mv[k * 2 + 1]; vec3 q = a.xyz; q.z += clamp(w.z - q.z, -b.w, b.w);\n"
"    float l = distance(w, q), r = a.w + 0.5 * cell; if (l > 1.5 * r) continue;\n"
"    so = 0.0; if (dot(b.xyz, b.xyz) > 400.0) v.xyz += (b.xyz - v.xyz) * (min(h * 16.0, 1.0) * (1.0 - smoothstep(0.7 * r, 1.5 * r, l))); }\n"
"  float sp = length(v.xyz); if (sp > 3000.0) v.xyz *= 3000.0 / sp;\n"
"  if (so > 0.5 || any(isnan(v)) || any(isinf(v))) v = vec4(0.0);\n"
"  put(FL_B, i, v); fb_[FL_W + i] = floatBitsToUint(so); fb_[FL_D + i] = floatBitsToUint(grow);\n"
"  fb_[FL_P + i] = old ? floatBitsToUint(uintBitsToFloat(fb_[FL_P + i]) * 0.9) : 0u;\n"
"  for (uint k = 0u; k < 5u; k++) fb_[o + k] = 0u; }\n"
"const ivec3 X = ivec3(1, 0, 0), Y = ivec3(0, 1, 0), Z = ivec3(0, 0, 1);\n"
"void main() {\n"
"  ivec3 id = ivec3(gl_GlobalInvocationID), o = ivec3(g.fluid[0].xyz);\n"
"  if (pc.pass_ == 4u) id.x = 2 * id.x + ((o.x + o.y + o.z + id.y + id.z + int(pc.odd)) & 1);\n"      /* every other cell: half the box */
"  ivec3 c = o + id; uint i = fl_ix(c); float cell = g.fluid[0].w;\n"
"  if (pc.pass_ == 0u) step_(c, i);\n"
"  else if (pc.pass_ == 1u) {\n"
"    vec3 dx = at_(FL_B, c + X).xyz - at_(FL_B, c - X).xyz, dy = at_(FL_B, c + Y).xyz - at_(FL_B, c - Y).xyz, dz = at_(FL_B, c + Z).xyz - at_(FL_B, c - Z).xyz;\n"
"    vec3 r = vec3(dy.z - dz.y, dz.x - dx.z, dx.y - dy.x) * (0.5 / cell); put(FL_C, i, vec4(r, length(r))); }\n"
"  else if (pc.pass_ == 2u) {\n"
"    vec4 v = fl_v(FL_B, i), r = fl_v(FL_C, i);\n"
"    vec3 n = vec3(at_(FL_C, c + X).w - at_(FL_C, c - X).w, at_(FL_C, c + Y).w - at_(FL_C, c - Y).w, at_(FL_C, c + Z).w - at_(FL_C, c - Z).w); float l = length(n);\n"
"    if (l > 1e-4 && !wall(c)) v.xyz += cross(n / l, r.xyz) * (0.35 * cell * g.fluid[1].w * smoothstep(0.0, 0.05, l));\n"
"    put(FL_A, i, v); }\n"
"  else if (pc.pass_ == 3u) {\n"
"    vec3 v = fl_v(FL_A, i).xyz;\n"
"    float d = (fl_in(c + X) ? at_(FL_A, c + X).x : v.x) - (fl_in(c - X) ? at_(FL_A, c - X).x : v.x)\n"
"            + (fl_in(c + Y) ? at_(FL_A, c + Y).y : v.y) - (fl_in(c - Y) ? at_(FL_A, c - Y).y : v.y)\n"
"            + (fl_in(c + Z) ? at_(FL_A, c + Z).z : v.z) - (fl_in(c - Z) ? at_(FL_A, c - Z).z : v.z);\n"
"    fb_[FL_D + i] = floatBitsToUint(0.5 * d - cell * uintBitsToFloat(fb_[FL_D + i])); }\n"
"  else if (pc.pass_ == 4u) {\n"
"    if (wall(c)) return;\n"
"    float s = 0.0, n = 0.0; ivec3 q[6] = ivec3[6](c + X, c - X, c + Y, c - Y, c + Z, c - Z);\n"
"    for (int k = 0; k < 6; k++) { if (!fl_in(q[k])) { n += 1.0; continue; } uint j = fl_ix(q[k]); if (fl_f(FL_W, j) > 0.5) continue; s += fl_f(FL_P, j); n += 1.0; }\n"
"    fb_[FL_P + i] = floatBitsToUint(n > 0.0 ? (s - fl_f(FL_D, i)) / n : 0.0); }\n"
"  else {\n"
"    vec4 v = fl_v(FL_A, i); if (wall(c)) { put(FL_A, i, vec4(0.0, 0.0, 0.0, v.w)); return; }\n"
"    float me = fl_f(FL_P, i), p[6]; bool b[6]; ivec3 q[6] = ivec3[6](c + X, c - X, c + Y, c - Y, c + Z, c - Z);\n"
"    for (int k = 0; k < 6; k++) { b[k] = wall(q[k]); p[k] = b[k] ? me : fl_in(q[k]) ? fl_f(FL_P, fl_ix(q[k])) : 0.0; }\n"
"    v.xyz -= 0.5 * vec3(p[0] - p[1], p[2] - p[3], p[4] - p[5]);\n"
"    for (int k = 0; k < 3; k++) { if (b[k * 2]) v[k] = min(v[k], 0.0); if (b[k * 2 + 1]) v[k] = max(v[k], 0.0); }\n"
"    put(FL_A, i, v); }\n"
"}\n";
#endif
