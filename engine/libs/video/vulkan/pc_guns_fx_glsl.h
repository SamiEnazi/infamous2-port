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
"    if ((i_k.x > 4.5 && i_k.x < 5.5) || (i_k.x > 8.5 && i_k.x < 9.5)) gl_Position = vec4(i_p.x, -i_p.y, 0.5, 1.0);\n"
"    else gl_Position = vec4(i_p.x * u.view.x + u.view.z * i_p.z, -(i_p.y * u.view.y + u.view.w * i_p.z), 0.5 * i_p.z, i_p.z);\n"
"}\n";

#define FPX_SRC(...) #__VA_ARGS__ "\n"      /* (# keeps the names from being expanded: windows.h has a min and a max) */
static const char kVkGunsFxFS[] = GFX_GLSL_BLOCK
#include "../pc_fp_fx_eval.h"
"layout(set = 0, binding = 1) uniform sampler2D t_z;\nlayout(set = 0, binding = 2) uniform sampler2D t_c;\nlayout(set = 0, binding = 3) uniform sampler2D t_p;\n"
"layout(location = 0) in vec2 uv; layout(location = 1) in vec4 c; layout(location = 2) flat in vec3 k; layout(location = 3) in float share;\n"
"layout(location = 0) out vec4 o;\n"
"layout(constant_id = 0) const int MASK = 0;\n"          /* 1: into the temporal upscalers' mask: how much of a point is ours and new in every picture */
/* the wall that was hit (cell k.y of 4 x 4), a little beside its middle; not seen: grey */
"vec3 wall(vec2 j) { if (k.y < -0.5) return vec3(0.28); vec2 i = vec2(mod(floor(k.y + 0.5), 4.0), floor((k.y + 0.5) / 4.0)); return textureLod(t_c, (i + 0.5 + 0.8 * clamp(j, -0.5, 0.5)) * vec2(0.25, 0.2), 0.0).rgb; }\n"
"float h1(float x) { return fract(sin(x * 91.3458) * 47453.5453); }\n"
"float h2(vec2 p) { vec3 q = fract(vec3(p.xyx) * 0.1031); q += dot(q, q.yzx + 33.33); return fract((q.x + q.y) * q.z); }\n"
"float n2(vec2 p) { vec2 i = floor(p), f = p - i; f = f * f * (3.0 - 2.0 * f);\n"
"    return mix(mix(h2(i), h2(i + vec2(1, 0)), f.x), mix(h2(i + vec2(0, 1)), h2(i + vec2(1, 1)), f.x), f.y); }\n"
/* a wreath of n values around the circle, straight between them */
"float wreath(float a, float n, float s) { float x = (a / 6.2831853 + 0.5) * n, i = floor(x), f = x - i;\n"
"    return mix(h1(mod(i, n) + s * 7.31), h1(mod(i + 1.0, n) + s * 7.31), f); }\n"
/* how deep a crater of radius R is at p (0 .. 1): a ragged edge, a rough floor */
"float crater(vec2 p, float R) { vec2 q = p / R; float r = length(q) + 0.30 * (n2(q * 2.1 + k.z) - 0.5) + 0.13 * (n2(q * 6.0 - k.z) - 0.5); return (1.0 - smoothstep(0.20, 0.66, r)) * (0.80 + 0.26 * n2(q * 4.0 + k.z * 1.7) + 0.10 * n2(q * 11.0 - k.z)); }\n"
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
"    if (kind == 9) {\n"                                     /* the scope */
"        float r = length(uv), R = mix(2.4, 0.90, share * (2.0 - share)), px = 2.0 / max(u.size.y, 64.0), w = max(px, 0.0019);\n"
"        float outside = smoothstep(R - 1.5 * px, R + 1.5 * px, r), in_ = smoothstep(R * 0.74, R, r);\n"
"        float open = smoothstep(0.55, 1.0, share), hot = exp(-c.a * 7.0);\n"
"        a = max(outside, 0.72 * in_ * in_);\n"
"        add = c.rgb * (0.50 * exp(-pow((r - R + 0.010) / 0.0045, 2.0)) + 0.05 * in_ * in_ + 0.55 * hot * in_) * (1.0 - outside);\n"
"        vec2 sw = uv * 5.0 + vec2(u.misc.y * 0.55, -u.misc.y * 0.40);\n"           /* the glass: threads of light creep in from its edge, and a sheen slides over it; more the fuller the gun is */
"        float th = exp(-46.0 * abs(n2(sw) - 0.5)) + 0.6 * exp(-40.0 * abs(n2(sw * 2.3 + 7.0) - 0.5)), rm = smoothstep(R * 0.60, R * 0.98, r);\n"
"        float sheen = exp(-pow((uv.x + 0.6 * uv.y - 2.6 * (fract(u.misc.y * 0.16) - 0.5) * 1.6) / 0.16, 2.0));\n"
"        add += c.rgb * share * k.z * (0.55 * th * rm * rm * (0.6 + 0.4 * n2(vec2(u.misc.y * 6.0, r * 4.0))) + 0.030 * sheen) * (1.0 - outside);\n"
"        float edge = 1.0 - smoothstep(R * 0.90, R * 0.93, r), ln = 0.0, dk = 0.0;\n"
"        for (int i = 0; i < 2; i++) {\n"
"            vec2 q = i == 0 ? abs(uv) : abs(uv.yx);\n"      /* along, across */
"            float wd = q.x > 0.46 ? max(0.0048, px) : max(0.0012, 0.5 * px), on = smoothstep(0.045, 0.060, q.x) * edge;\n"
"            ln = max(ln, on * (1.0 - smoothstep(wd - 0.5 * px, wd + 0.5 * px, q.y))); dk = max(dk, on * (1.0 - smoothstep(wd, wd + 2.0 * w, q.y)));\n"
"            float s = q.x / 0.08, d = abs(s - floor(s + 0.5)) * 0.08, l = mod(floor(s + 0.5), 2.0) < 0.5 ? 0.016 : 0.009;\n"
"            float tk = step(0.07, q.x) * step(q.x, 0.45) * (1.0 - smoothstep(0.5 * w, 0.5 * w + px, d)) * (1.0 - smoothstep(l, l + px, q.y)); ln = max(ln, tk); dk = max(dk, 0.7 * tk);\n"
"        }\n"
"        float dot_ = 1.0 - smoothstep(0.0030, 0.0030 + 1.5 * px, r);\n"
"        float ang = abs(atan(uv.x, -uv.y)) / 3.14159265, arc = 1.0 - smoothstep(0.0042, 0.0042 + 1.5 * px, abs(r - R * 0.945)), span = 0.30;\n"      /* round the bottom: it closes from the middle out when the gun is ready again */
"        float lit = arc * step(ang, span), full = lit * step(ang, span * k.z);\n"
"        vec3 pale = mix(c.rgb, vec3(1.0), 0.45);\n"
"        add += open * (pale * ln * 0.62 + (c.rgb + 0.35) * dot_ + c.rgb * (0.16 * lit + (k.z > 0.999 ? 1.0 : 0.75) * full) + pale * full * 0.25);\n"
"        a = max(a, open * max(max(0.55 * dk, 0.8 * dot_), 0.5 * lit));\n"
"        o = vec4(clamp(add, 0.0, 1.0), clamp(a, 0.0, 1.0)); return;\n"
"    }\n"
"    float sz = scene_z(gl_FragCoord.xy), z = 1.0 / gl_FragCoord.w;\n"
"    if (kind == 12) {\n"                                   /* rings on water: they bend what is seen in it; a slope away from us has more of the sky, one towards us less */
"        float r = length(uv), t = c.r, px = max(fwidth(r), 0.01); if (r >= share || r < 0.5) discard;\n"
"        vec2 w = uv / r; float wob = 0.75 + 0.5 * n2(uv * 0.018 + k.z), amp = 1.4 * sqrt(c.g) * wob * exp(-0.5 * t) * smoothstep(0.0, 0.08, t) / sqrt(1.0 + r / 140.0) * smoothstep(share, 0.8 * share, r);\n"
"        float k1 = 0.150 / (1.0 + 0.25 * t), k2 = 0.27 / (1.0 + 0.25 * t), x1 = r - 175.0 * t, x2 = r - 95.0 * t, w1 = 30.0 + 26.0 * t, w2 = 24.0 + 18.0 * t;\n"
"        float e1 = exp(-x1 * x1 / (w1 * w1)) / (1.0 + 0.4 * k1 * k1 * px * px), e2 = 0.6 * exp(-x2 * x2 / (w2 * w2)) / (1.0 + 0.4 * k2 * k2 * px * px);\n"
"        vec2 g = w * amp * (e1 * sin(k1 * x1) + e2 * sin(k2 * x2));\n"
"        float al = clamp(amp * (e1 + e2) * 7.0, 0.0, 1.0) * step(z, sz + 6.0 + 0.01 * z); if (!(al > 0.004)) discard;\n"
"        vec2 at = gl_FragCoord.xy * u.size.zw + vec2(g.x, -g.y) * 0.055 * clamp(700.0 / z, 0.2, 1.3);\n"
"        vec3 b = textureLod(t_p, clamp(at, 0.002, 0.998), 0.0).rgb; float l = dot(b, vec3(0.3, 0.6, 0.1)), q = g.x * 0.45 - g.y * 0.9;\n"
"        b = b * (1.0 + 1.3 * clamp(q, -0.6, 0.8)) + vec3(0.85, 0.95, 1.0) * max(q, 0.0) * (0.10 + 0.55 * l);\n"
"        o = MASK == 1 ? vec4(al * 0.6) : vec4(clamp(b, 0.0, 1.0) * al, al); return;\n"
"    }\n"
"    if (kind == 14) {\n"                                   /* a crater: the eye goes down into it (8 steps), so its far side shows; light from above, cracks around */
"        vec3 V = normalize(c.rgb); if (V.z < 0.08) discard;\n"
"        vec2 sl = V.xy / max(V.z, 0.25), q = uv; float R = share, dm = 0.30 * R, h = 0.0;\n"
"        for (int i = 0; i < 10; i++) { float d = crater(q, R) * dm; if (h >= d) break; h += max((d - h) * 0.6, dm * 0.02); q = uv - sl * h; }\n"
"        float d0 = crater(q, R), e = max(R * 0.07, 0.8); vec3 N = normalize(vec3((crater(q + vec2(e, 0.0), R) - d0) * dm / e, (crater(q + vec2(0.0, e), R) - d0) * dm / e, 1.0));\n"
"        float r = length(q) / R, an = atan(q.y, q.x), hole = smoothstep(0.02, 0.16, d0);\n"
"        float line = abs(n2(q / R * 3.6 + k.z * 3.1) - 0.5) + 0.35 * abs(n2(q / R * 8.0 - k.z) - 0.5), reach = 0.85 + 0.75 * wreath(an, 9.0, k.z);\n"
"        float crack = (1.0 - smoothstep(0.02, 0.075, line)) * (1.0 - smoothstep(0.55 * reach, reach, r)) * smoothstep(0.3, 0.6, r);\n"
"        float shade = clamp(dot(N, normalize(vec3(0.35, 0.75, 0.75))) * 1.55, 0.34, 1.8) * mix(1.0, 0.74, d0) * (0.78 + 0.44 * n2(q * 0.55 + k.z));\n"
"        vec2 at = gl_FragCoord.xy * u.size.zw; vec3 b = textureLod(t_p, at, 0.0).rgb; float l = dot(b, vec3(0.3, 0.6, 0.1));\n"
"        vec2 wide = vec2(u.view.x, u.view.y) * 0.5 * R * 0.42 / z; vec3 m = b;\n"                                   /* the light here without the wall's own lines */
"        for (int i = 0; i < 8; i++) { float w = float(i) * 2.399963; m += textureLod(t_p, clamp(at + vec2(cos(w), sin(w)) * wide * sqrt((float(i) + 0.5) / 8.0), 0.002, 0.998), 0.0).rgb; } m /= 9.0; l = dot(m, vec3(0.3, 0.6, 0.1));\n"
"        vec3 stone = mix(m, vec3(l) * vec3(1.05, 1.0, 0.94), 0.55) * 1.45 + 0.02;\n"                        /* broken: no paint, no dirt on it */
"        vec3 col = mix(b, stone * shade, hole) * (1.0 - 0.7 * crack);\n"
"        float al = max(hole, crack) * c.a * (1.0 - smoothstep(6.0 + 0.004 * z, 14.0 + 0.008 * z, abs(sz - z) * V.z)); if (!(al > 0.004)) discard;\n"
"        o = MASK == 1 ? vec4(0.0) : vec4(clamp(col, 0.0, 1.0) * al, al); return;\n"
"    }\n"
"    if (kind >= 10) {\n"                                   /* (rsx_hits_fx.inc) a chip of the wall, its dust, a drop: covered by their colour, no light of their own */
"        float r2 = dot(uv, uv), al = c.a; vec3 col;\n"
"        if (kind == 10) { vec3 b = wall(uv); float l = dot(b, vec3(0.3, 0.6, 0.1)); col = (mix(b, vec3(l), 0.35) * 1.75 + 0.045) * c.rgb; al *= step(z, sz + 2.0); }\n"
"        else if (kind == 11) { float n = 0.55 * n2(uv * 2.3 + k.z) + 0.3 * n2(uv * 5.1 - k.z) + 0.15 * n2(uv * 11.0 + k.z); al *= max(1.0 - r2, 0.0) * smoothstep(0.22, 0.75, n + 0.35 * (1.0 - r2)) * smoothstep(0.0, 30.0, sz - z);\n"
"            col = wall(vec2(0.0)); col = (mix(vec3(dot(col, vec3(0.3, 0.6, 0.1))), col, 0.6) * 1.35 + 0.05) * c.rgb; }\n"
"        else { al *= (1.0 - smoothstep(0.45, 1.0, r2)) * step(z, sz + 2.0); vec3 b = wall(uv * 0.5); float l = dot(b, vec3(0.3, 0.6, 0.1)); col = (mix(b, vec3(l), 0.5) * 1.5 + 0.13 + (0.25 + 0.7 * l) * max(0.0, 1.0 - 3.0 * dot(uv - vec2(-0.2, 0.3), uv - vec2(-0.2, 0.3)))) * c.r; }\n"
"        if (!(al > 0.004)) discard;\n"
"        al = min(al, 1.0); o = MASK == 1 ? vec4(al) : vec4(clamp(col, 0.0, 1.0) * al, al); return;\n"
"    }\n"
"    if (kind == 4) {\n"                                     /* on a surface */
"        Mark m = u.m[int(share + 0.5)];\n"
"        vec2 nd = gl_FragCoord.xy * u.size.zw * 2.0 - 1.0;\n"
"        vec3 p = vec3((nd.x - u.view.z) / u.view.x, (-nd.y - u.view.w) / u.view.y, 1.0) * sz - m.at.xyz;\n"
"        float h = dot(p, m.n.xyz); vec3 q = p - m.n.xyz * h; float r = length(q) / m.at.w;\n"
"        float on = 1.0 - smoothstep(0.18, 0.45, abs(h) / min(m.at.w, 160.0));\n"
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
"        } else if (kind == 8) {\n"                          /* the ball that drinks light */
"            const float R = 0.40; float an = atan(uv.y, uv.x), p = clamp(c.a, 0.0, 1.0), q = r / R;\n"
"            float turn = an + 2.4 * log(max(q, 0.05)) + share * (3.0 + 5.0 * p); turn = mod(turn + 3.14159265, 6.2831853) - 3.14159265;\n"
"            float arms = wreath(turn, 9.0, 2.0), out_ = max(1.0 - (r - R) / (1.0 - R), 0.0);\n"
"            float fall = 0.5 + 0.5 * sin(r * 24.0 + share * 21.0 + 8.0 * arms);\n"
"            float x = (r - R) / (0.040 + 0.02 * p), rim = exp(-x * x) * (0.75 + 0.5 * wreath(turn, 13.0, 5.0));\n"
"            float inside = 1.0 - smoothstep(0.94, 1.02, q), fres = q * q * q * q;\n"
"            float vein = exp(-34.0 * abs(n2(uv * 7.0 + vec2(share * 1.7, -share * 1.3)) - 0.5)) + 0.7 * exp(-30.0 * abs(n2(uv * 13.0 - vec2(share * 2.1, share)) - 0.5));\n"
"            f = 1.25 * rim + (1.0 - inside) * out_ * out_ * (0.30 + 1.1 * arms * arms * fall) + inside * (0.55 * fres + 0.75 * vein * (0.35 + 0.65 * q) + 0.9 * pow(p, 7.0));\n"
"            hot = rim * rim + inside * (0.35 * vein * vein + pow(p, 8.0));\n"
"            a = inside * (0.90 - 0.45 * fres);\n"
"        } else {\n"                                          /* a ring in the air */
"            float an = atan(uv.y, uv.x), w1 = wreath(an, 17.0, 1.0), w2 = wreath(an, 47.0, 2.0);\n"        /* a ragged one: it is lightning, not a drawn circle */
"            float x = (r - (1.0 - 1.6 * share) + 0.030 * (w1 - 0.5) + 0.018 * (w2 - 0.5)) / (0.55 * share);\n"
"            f = exp(-x * x) * (0.20 + 1.0 * w1 * (0.35 + 0.65 * w2)) * smoothstep(1.0, 0.97, r); hot = f * f * 0.8;\n"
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
