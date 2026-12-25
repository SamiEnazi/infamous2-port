/* pc_guns_fx_glsl.h -- the two programs that draw the lightning of Cole's guns (libs/game/pc_guns_fx.h says what the triangles are).
 *
 * The scene's depth is read, not bound: so a glow goes soft where it meets a wall instead of being cut off, and a mark can lie on
 * whatever shape is there. Light is added (1 - e^-x: many bolts over each other burn out to white, never wrap around); `a` first takes a
 * little of what is behind away, so that a bolt can still be seen against a bright sky. */
#ifndef PC_GUNS_FX_GLSL_H
#define PC_GUNS_FX_GLSL_H
#define GFX_GLSL_BLOCK \
    "#version 450\n" \
    "struct Mark { vec4 at; vec4 n; vec4 col; vec4 t; };\n" \
    "layout(std140, set = 0, binding = 0) uniform U { vec4 view; vec4 size; vec4 misc; vec4 spare; Mark m[16]; } u;\n"

static const char kVkGunsFxVS[] = GFX_GLSL_BLOCK
"layout(location = 0) in vec3 i_p; layout(location = 1) in vec2 i_uv; layout(location = 2) in vec4 i_c; layout(location = 3) in vec3 i_k;\n"
"layout(location = 0) out vec2 o_uv; layout(location = 1) out vec4 o_c; layout(location = 2) flat out vec3 o_k; layout(location = 3) out float o_p;\n"
"void main()\n"
"{\n"
"    o_uv = i_uv; o_c = i_c; o_k = i_k; o_p = i_k.y;\n"
"    if (i_k.x > 4.5 && i_k.x < 5.5) gl_Position = vec4(i_p.x, -i_p.y, 0.5, 1.0);\n"
"    else gl_Position = vec4(i_p.x * u.view.x + u.view.z * i_p.z, -(i_p.y * u.view.y + u.view.w * i_p.z), 0.5 * i_p.z, i_p.z);\n"
"}\n";

#define FPX_SRC(...) #__VA_ARGS__ "\n"      /* (# keeps the names from being expanded: windows.h has a min and a max) */
static const char kVkGunsFxFS[] = GFX_GLSL_BLOCK
#include "../pc_fp_fx_eval.h"
"layout(set = 0, binding = 1) uniform sampler2D t_z;\n"
"layout(location = 0) in vec2 uv; layout(location = 1) in vec4 c; layout(location = 2) flat in vec3 k; layout(location = 3) in float share;\n"
"layout(location = 0) out vec4 o;\n"
"layout(constant_id = 0) const int MASK = 0;\n"          /* 1: into the temporal upscalers' mask: how much of a point is ours and new in every picture */
"float h1(float x) { return fract(sin(x * 91.3458) * 47453.5453); }\n"
"float h2(vec2 p) { vec3 q = fract(vec3(p.xyx) * 0.1031); q += dot(q, q.yzx + 33.33); return fract((q.x + q.y) * q.z); }\n"
"float n2(vec2 p) { vec2 i = floor(p), f = p - i; f = f * f * (3.0 - 2.0 * f);\n"
"    return mix(mix(h2(i), h2(i + vec2(1, 0)), f.x), mix(h2(i + vec2(0, 1)), h2(i + vec2(1, 1)), f.x), f.y); }\n"
/* a wreath of n values around the circle, straight between them */
"float wreath(float a, float n, float s) { float x = (a / 6.2831853 + 0.5) * n, i = floor(x), f = x - i;\n"
"    return mix(h1(mod(i, n) + s * 7.31), h1(mod(i + 1.0, n) + s * 7.31), f); }\n"
"float scene_z(vec2 at) { if (u.misc.x < 0.5) return 1.0e6; float d = texelFetch(t_z, ivec2(at), 0).r; float n = u.misc.z, e = 1.0e-6 * n; return n * (1.0 + e) / max(1.0 + e - d, 1.0e-5); }\n"
"vec3 heat(float h, vec3 tint) { return mix(tint * tint, tint, clamp(h * 1.7, 0.0, 1.0)) * h * 1.25 + vec3(0.75 * h * h); }\n"      /* deep at the edge, white where it is hot */
"void main()\n"
"{\n"
"    int kind = int(k.x + 0.5);\n"
"    vec3 add = vec3(0.0); float a = 0.0;\n"
"    float top = max(c.r, max(c.g, c.b));\n"
"    if (kind == 5) {\n"                                     /* the reticle's strokes: 1080ths of the height */
"        float d = max(abs(uv.y) - share, abs(uv.x) - k.z), px = max(u.size.y / 1080.0, 0.5);\n"
"        float s = clamp(0.5 - d * px, 0.0, 1.0), e = clamp(0.5 - (d - 1.0) * px, 0.0, 1.0) * 0.5;\n"
"        o = vec4(c.rgb * s * c.a, max(s, e) * c.a); return;\n"
"    }\n"
"    float sz = scene_z(gl_FragCoord.xy), z = 1.0 / gl_FragCoord.w;\n"
"    if (kind == 4) {\n"                                     /* on a surface */
"        Mark m = u.m[int(share + 0.5)];\n"
"        vec2 nd = gl_FragCoord.xy * u.size.zw * 2.0 - 1.0;\n"
"        vec3 p = vec3((nd.x - u.view.z) / u.view.x, (-nd.y - u.view.w) / u.view.y, 1.0) * sz - m.at.xyz;\n"
"        float h = dot(p, m.n.xyz); vec3 q = p - m.n.xyz * h; float r = length(q) / m.at.w;\n"
"        float on = 1.0 - smoothstep(0.18, 0.45, abs(h) / m.at.w);\n"
"        if (m.t.w > 0.0) on *= smoothstep(m.t.w * 0.88, m.t.w, sz);\n"
"        if (r >= 1.0 || on <= 0.0 || u.misc.x < 0.5) discard;\n"
"        vec3 s = normalize(abs(m.n.y) < 0.8 ? cross(m.n.xyz, vec3(0, 1, 0)) : cross(m.n.xyz, vec3(1, 0, 0))), w = cross(s, m.n.xyz);\n"
"        vec2 g = vec2(dot(q, s), dot(q, w)) / m.at.w; float an = atan(g.y, g.x);\n"
"        float big = max(m.col.r, max(m.col.g, m.col.b));\n"
"        if (m.col.w > 1.5) {\n"                              /* current under the skin; the flesh around it lets a little red through */
"            float ca = cos(m.t.z), sa = sin(m.t.z); vec2 y = vec2(dot(g, vec2(ca, sa)), dot(g, vec2(-sa, ca)));\n"
"            float fade = 1.0 - smoothstep(0.45, 1.0, r), v = fp_vein(y.x, y.y, u.misc.y, fract(m.n.w * 0.137) * 9.0);\n"
"            add = (m.col.rgb * v * 0.95 + big * vec3(0.55, 0.13, 0.10) * fp_flesh(y.x, y.y, u.misc.y, fract(m.n.w * 0.137) * 9.0)) * fade;\n"
"        } else if (m.col.w < 0.5) {\n"                              /* a scorch: soot, and sparks that creep in its cracks */
"            float t = m.t.x, rag = r + 0.28 * (n2(g * 5.0 + m.n.w) - 0.5) + 0.12 * (n2(g * 14.0 + m.n.w) - 0.5);\n"
"            float soot = 1.0 - smoothstep(0.18, 0.72, rag);\n"
"            float cr = abs(n2(g * 6.5 + m.n.w * 1.7) - 0.5), cr2 = abs(n2(g * 13.0 - m.n.w) - 0.5);\n"
"            float vein = exp(-cr * 42.0) + 0.6 * exp(-cr2 * 34.0);\n"
"            float live = 0.35 + 0.65 * n2(vec2(an * 2.0 + m.n.w, u.misc.y * 9.0));\n"
"            float hot = exp(-r * r * 14.0) * exp(-t * 7.0) * 1.6;\n"
"            add = m.col.rgb * (vein * live * (1.0 - smoothstep(0.35, 0.95, rag + t * 0.5)) * 1.5 + hot) + big * (hot * 0.6 + vein * live * soot * 0.35);\n"
"            a = 0.62 * soot * (1.0 - t * t);\n"
"        } else {\n"                                         /* a wave going out */
"            float wd = m.t.y, x = (r - (1.0 - wd)) / (0.42 * wd);\n"
"            float f = exp(-x * x) * (0.55 + 0.45 * wreath(an, 19.0, m.n.w)) + 0.10 * r * r * step(r, 1.0 - wd);\n"
"            add = m.col.rgb * f * 1.3 + big * f * f * 0.5;\n"
"        }\n"
"        add *= on; a *= on;\n"
"    } else if (kind == 0) {\n"                              /* a line of light */
"        float v = abs(uv.y), f = 1.0 - v;\n"
"        float halo = 0.55 * exp(-v * v * 9.0) + 0.45 * f * f * f, core = share > 0.0 ? 1.0 - smoothstep(share * 0.55, share * 1.45, v) : 0.0;\n"
"        halo *= smoothstep(0.0, 0.25, f);\n"
"        add = c.rgb * halo * 0.8 + mix(c.rgb, vec3(top), 0.9 * smoothstep(0.25, 1.5, top)) * core * 1.6;\n"
"        a = c.a * max(core, 0.45 * halo);\n"
"        float b = 4.0 + 0.0015 * z; float s = smoothstep(-2.0 * b, 0.5 * b, sz - z); add *= s; a *= s;\n"
"    } else if (kind == 6) {\n"                              /* strands */
"        float h = fp_live(uv.x, uv.y, share, fwidth(uv.y) * share, 1.0, u.misc.y, k.z) * top; add = heat(h, c.rgb / max(top, 1.0e-3)); a = c.a * min(h, 1.0);\n"
"        float s = smoothstep(-1.6, 0.3, sz - z); add *= s; a *= s;\n"
"    } else if (kind == 7) {\n"                              /* the ball */
"        float h = fp_ball(uv.x * 2.0, uv.y * 2.0, u.misc.y, share) * top; add = heat(h, c.rgb / max(top, 1.0e-3)); a = c.a * min(h * 0.8, 1.0);\n"
"        float s = smoothstep(-0.55, 0.15, (sz - z) / max(k.z, 1.0)); add *= s; a *= s;\n"
"    } else {\n"
"        float r = length(uv); if (r >= 1.0) discard;\n"
"        float f, hot = 0.0;\n"
"        if (kind == 1) { f = pow(1.0 - r, share) / (1.0 + 3.0 * r * r); hot = f * f * f; }\n"
"        else if (kind == 2) {\n"                             /* a flash: uneven rays, sharp ones among them */
"            float an = atan(uv.y, uv.x);\n"
"            float w1 = wreath(an, 11.0, share), w2 = wreath(an, 29.0, share + 3.0);\n"
"            float l = 0.22 + 0.78 * w1 * w1 * (0.55 + 0.45 * w2);\n"
"            float ray = pow(max(1.0 - r / l, 0.0), 1.5);\n"
"            f = ray * (0.55 + 0.6 * w2) + 0.9 * exp(-r * r * 26.0); hot = ray * ray + exp(-r * r * 40.0); a = c.a * exp(-r * r * 20.0);\n"
"        } else {\n"                                          /* a ring in the air */
"            float x = (r - (1.0 - 1.6 * share)) / (0.55 * share), an = atan(uv.y, uv.x);\n"
"            f = exp(-x * x) * (0.6 + 0.4 * wreath(an, 17.0, floor(share * 97.0))) * smoothstep(1.0, 0.97, r); hot = f * f * 0.5;\n"
"        }\n"
"        add = c.rgb * f + top * hot * 0.55;\n"
"        float s = smoothstep(-0.55, 0.35, (sz - z) / max(k.z, 1.0)); add *= s; a *= s;\n"
"    }\n"
"    vec3 l = 1.0 - exp(-1.15 * add);\n"
"    float g = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) - 0.5;\n"        /* wide faint light without steps */
"    l = max(l + step(0.002, max(l.r, max(l.g, l.b))) * g / 255.0, 0.0);\n"
"    a = max(a, 0.62 * max(l.r, max(l.g, l.b)));\n"                                                        /* light over light goes to its own colour, not to white */
"    if (!(l.r + l.g + l.b + a > 0.0009)) discard;\n"                                                         /* (a not-a-number goes too) */
"    o = MASK == 1 ? vec4(clamp(1.3 * max(a, max(l.r, max(l.g, l.b))), 0.0, 0.9)) : vec4(l, clamp(a, 0.0, 1.0));\n"
"}\n";
#undef FPX_SRC
#endif
