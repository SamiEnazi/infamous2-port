/*
 * The port's own passes for transparent effects and post processing
 * (vk_post.inc runs them, rsx_post.inc asks for them). One uniform block:
 *   io[0]    the target: its picture's w, h in pixels, 1/w, 1/h
 *   io[1+i]  input i:    its picture's w, h in pixels, 1/w, 1/h of the whole image (the picture is its top-left)
 *   c[]      the pass's own numbers
 * Depth is D32 as the game's projection makes it: d = 1.00001 - 10 / distance, so 1.00001 - d falls with distance
 * and a ratio of it is a ratio of distances.
 */
#ifndef RSX_VK_POST_GLSL_H
#define RSX_VK_POST_GLSL_H

#define VK_POST_HEAD \
"#version 450\n" \
"layout(set = 0, binding = 0, std140) uniform B { vec4 io[4]; vec4 c[12]; };\n" \
"layout(set = 0, binding = 1) uniform sampler2D t0;\n" \
"layout(set = 0, binding = 2) uniform sampler2D t1;\n" \
"layout(set = 0, binding = 3) uniform sampler2D t2;\n"
#define VK_POST_OUT "layout(location = 0) out vec4 o;\n"

/* the effects depth at the soft layer's size. t0 = depth. c[0].x: 0 = the farthest of the pixels under this one
 * (nothing the full-size test would show is lost), 1 = farthest and nearest in a checkerboard (thin things keep
 * texels of their own depth for the upscale to find). At most 4 x 4 pixels a texel. */
static const char kVkPostZDownFS[] = VK_POST_HEAD
"void main() {\n"
"    ivec2 p = ivec2(gl_FragCoord.xy), m = ivec2(io[1].xy) - 1;\n"
"    vec2 k = io[1].xy * io[0].zw;\n"
"    ivec2 a = ivec2(floor(vec2(p) * k + 0.01));\n"
"    ivec2 b = max(ivec2(ceil(vec2(p + 1) * k - 0.01)) - 1, a);\n"
"    b = min(b, a + 3);\n"
"    float lo = 1.0, hi = 0.0;\n"
"    for (int y = a.y; y <= b.y; y++) for (int x = a.x; x <= b.x; x++) {\n"
"        float d = texelFetch(t0, clamp(ivec2(x, y), ivec2(0), m), 0).r;\n"
"        lo = min(lo, d); hi = max(hi, d);\n"
"    }\n"
"    float d = (c[0].x > 0.5 && ((p.x + p.y) & 1) == 1) ? lo : hi;\n"
"    gl_FragDepth = d >= 0.0 ? min(d, 1.0) : 1.0;\n"
"}\n";

/* the soft layer over the effects. t0 = the layer (its colours already times their opacity), t1 = its depth, t2 = the
 * effects depth. The four texels around the pixel, each weighed by how near its depth is to the pixel's: next to an
 * edge only the texels on the pixel's side count, on a plain surface it is the bilinear picture.
 * c[0].x = how sharply. Blended ONE, 1 - alpha on all four channels. */
static const char kVkPostLayerUpFS[] = VK_POST_HEAD VK_POST_OUT
"void main() {\n"
"    ivec2 p = ivec2(gl_FragCoord.xy), m = ivec2(io[1].xy) - 1;\n"
"    vec2 u = gl_FragCoord.xy * io[0].zw * io[1].xy - 0.5;\n"
"    vec2 b = floor(u), f = u - b;\n"
"    float q = max(1.00001 - texelFetch(t2, p, 0).r, 1e-7);\n"
"    vec4 s = vec4(0.0);\n"
"    float n = 0.0;\n"
"    for (int k = 0; k < 4; k++) {\n"
"        ivec2 e = ivec2(k & 1, k >> 1);\n"
"        ivec2 t = clamp(ivec2(b) + e, ivec2(0), m);\n"
"        vec2 g = mix(1.0 - f, f, vec2(e));\n"
"        float z = max(1.00001 - texelFetch(t1, t, 0).r, 1e-7);\n"
"        float r = abs(q - z) / max(q, z) * c[0].x;\n"
"        float w = (g.x * g.y + 1e-3) / (1.0 + r * r);\n"
"        s += w * texelFetch(t0, t, 0);\n"
"        n += w;\n"
"    }\n"
"    o = s / max(n, 1e-9);\n"
"}\n";

/* the glow's source at a quarter of the size, in one pass. t0 = the lit picture, t1 = the effects.
 * Was: the picture times c1 plus c0, times its own alpha, into the display buffer at full size; that averaged down;
 * the effects over it (rgb = (e + c2.x) * 2 + c3, clamped, over by the effects' alpha). The average is over every
 * pixel under this one, after the multiplication, so a thin bright line keeps its weight. */
static const char kVkPostBloomFS[] = VK_POST_HEAD VK_POST_OUT
"void main() {\n"
"    ivec2 p = ivec2(gl_FragCoord.xy), m = ivec2(io[1].xy) - 1;\n"
"    vec2 k = io[1].xy * io[0].zw;\n"
"    ivec2 a = ivec2(floor(vec2(p) * k + 0.01)), b = max(ivec2(ceil(vec2(p + 1) * k - 0.01)) - 1, a);\n"
"    b = min(b, a + 23);\n"
"    vec4 s = vec4(0.0);\n"
"    for (int y = a.y; y <= b.y; y++) for (int x = a.x; x <= b.x; x++) {\n"
"        vec4 v = clamp(texelFetch(t0, min(ivec2(x, y), m), 0) * c[1] + c[0], 0.0, 1.0);\n"
"        s += v * v.a;\n"
"    }\n"
"    s /= float((b.x - a.x + 1) * (b.y - a.y + 1));\n"
"    vec2 e0 = floor(gl_FragCoord.xy) * io[0].zw * io[2].xy, ek = io[2].xy * io[0].zw * 0.25;\n"
"    vec4 e = vec4(0.0);\n"
"    for (int y = 0; y < 4; y++) for (int x = 0; x < 4; x++)\n"
"        e += textureLod(t1, clamp(e0 + (vec2(x, y) + 0.5) * ek, vec2(0.5), io[2].xy - 0.5) * io[2].zw, 0.0);\n"
"    e *= 1.0 / 16.0;\n"
"    vec3 g = clamp((e.rgb + c[2].x) * 2.0 + c[3].rgb, 0.0, 1.0);\n"
"    o = clamp(vec4(g + s.rgb * (1.0 - clamp(e.a, 0.0, 1.0)), s.a), 0.0, 1.0);\n"
"}\n";

/* a glow level's two blur passes as one: the 5 taps across times the 5 taps down. t0 = the level.
 * c[0..4] = across (dx, dy, weight), c[5..9] = down. */
static const char kVkPostBlurFS[] = VK_POST_HEAD VK_POST_OUT
"void main() {\n"
"    vec2 u = gl_FragCoord.xy * io[0].zw;\n"
"    vec2 k = io[1].xy * io[1].zw, h = 0.5 * io[1].zw;\n"
"    vec4 s = vec4(0.0);\n"
"    for (int j = 0; j < 5; j++) {\n"
"        vec4 r = vec4(0.0);\n"
"        for (int i = 0; i < 5; i++)\n"
"            r += textureLod(t0, clamp((u + c[i].xy + c[5 + j].xy) * k, h, k - h), 0.0) * c[i].z;\n"
"        s += clamp(r, 0.0, 1.0) * c[5 + j].z;\n"
"    }\n"
"    o = clamp(s, 0.0, 1.0);\n"
"}\n";

/* the depth of field's quarter picture in one pass. t0 = the lit picture, t1 = the scene depth.
 * Was: a full-size "not sky" mask into a spare alpha, two steps to 1280 x 180 (mask, colour), one to 320 x 180.
 * Together: two places across (a quarter of this pixel's width either side), rows weighed 1/8 3/4 1/8 a pixel apart,
 * and at each place the 2 x 2 game pixels around it. */
static const char kVkPostDofFS[] = VK_POST_HEAD VK_POST_OUT
"void main() {\n"
"    const vec2 g = vec2(1280.0, 720.0);\n"                      /* the game's pixels */
"    vec2 at = gl_FragCoord.xy * io[0].zw * g;\n"
"    vec2 kc = io[1].xy / g, kz = io[2].xy / g;\n"
"    vec4 s = vec4(0.0);\n"
"    for (int j = -1; j <= 1; j++) {\n"
"        float w = j == 0 ? 0.75 : 0.125;\n"
"        for (int i = 0; i < 8; i++) {\n"
"            vec2 q = at + vec2((i & 1) == 0 ? -1.0 : 1.0, 4.0 * float(j))\n"
"                        + vec2((i & 2) == 0 ? -0.5 : 0.5, (i & 4) == 0 ? -0.5 : 0.5);\n"
"            q = clamp(q, vec2(0.5), g - 0.5);\n"
"            vec3 v = textureLod(t0, clamp(q * kc, vec2(0.5), io[1].xy - 0.5) * io[1].zw, 0.0).rgb;\n"
"            float d = texelFetch(t1, min(ivec2(q * kz), ivec2(io[2].xy) - 1), 0).r;\n"
"            s += w * vec4(v, d < 1.0 ? 1.0 : 0.0);\n"
"        }\n"
"    }\n"
"    o = s * 0.125;\n"
"}\n";
/* (first person) What goes by close while he rushes is soft along its own way, as an eye sees it: each pixel is the mean of the places its
 * piece of the world passed in a hundred-and-twentieth of a second. From where he goes (the depth and his way), never from a turn of the
 * view: what he looks at, everything far away and his own hands stay sharp. t0 = the picture, t1 = its depth.
 * c[0]: how far the eye went in that time, cm to the right, up, ahead; w 1 = only bring the picture t0 back
 * c[1]: the tangents of half the view across and up, the longest way (of the picture's height), the near plane in cm
 * c[2]: nearer than this (cm) is himself */
static const char kVkPostRushFS[] = VK_POST_HEAD VK_POST_OUT
"float far_(vec2 uv) {\n"
"    float d = texelFetch(t1, clamp(ivec2(uv * io[2].xy), ivec2(0), ivec2(io[2].xy) - 1), 0).r;\n"
"    float n = c[1].w, e = 1.0e-6 * n;\n"
"    return n * (1.0 + e) / max(1.0 + e - d, 1.0e-5);\n"
"}\n"
"void main() {\n"
"    vec4 here = texelFetch(t0, ivec2(gl_FragCoord.xy), 0);\n"
"    o = here;\n"
"    if (c[0].w > 0.5) return;\n"
"    vec2 uv = gl_FragCoord.xy * io[0].zw;\n"
"    float z = far_(uv);\n"
"    if (z < c[2].x) return;\n"
"    vec2 s = vec2((uv.x * 2.0 - 1.0) * c[1].x, (1.0 - uv.y * 2.0) * c[1].y);\n"
"    float az = max(z - c[0].z, 0.25 * z);\n"
"    vec2 q = vec2(s.x * z - c[0].x, s.y * z - c[0].y) / az - s;\n"
"    vec2 d = vec2(0.5 * q.x / c[1].x, -0.5 * q.y / c[1].y);\n"        /* of the picture */
"    float l = length(d * io[0].xy);\n"
"    if (!(l > 0.8)) return;\n"
"    float m = c[1].z * io[0].y;\n"
"    d = d * (m / (m + l));\n"                                          /* never longer than m, however near: no edge where the limit begins */
"    vec4 sum = here * 0.5; float w = 0.5;\n"
"    for (int i = 0; i < 8; i++) {\n"
"        vec2 p = clamp(uv + d * ((float(i) + 0.5) * 0.125 - 0.5), 0.5 * io[0].zw, 1.0 - 0.5 * io[0].zw);\n"
"        float k = far_(p) < c[2].x ? 0.0 : 1.0;\n"                     /* his hands do not smear into the street */
"        sum += k * textureLod(t0, p * io[1].xy * io[1].zw, 0.0); w += k;\n"
"    }\n"
"    o = sum / w;\n"
"}\n";
/* ---- the ambient occlusion at half size (PS3_POST_SSAO_HALF) ---------------
 * The Lighting page's chain (kVkLfx*FS in rsx_vk_passes_glsl.h: PS3RECOMP_SSAO=1|2) worked out for one pixel in four:
 * each half-size pixel stands for the full one at twice its place (its depth and its normal, so the two belong
 * together), the same samples at the same distances, the blur narrowed to stay as wide on the screen, and one more
 * pass that brings it back to full size, each pixel from the neighbours at its own depth. The block and its bindings
 * are that header's (VK_SSAO_GLSL_COMMON). */
static const char kVkPostAoHdFS[] = VK_SSAO_GLSL_COMMON
"layout(location = 0) out float o;\n"
"void main() {\n"
"    ivec2 fm = ivec2(floor(vec2(c.dims.xy) * rs + 0.5)) - 1;\n"
"    ivec2 p = min(ivec2(gl_FragCoord.xy) * 2, fm);\n"
"    o = ssao_lin(ssao_z24(texelFetch(t0, p, 0).r), c.depth_ab.x, c.depth_ab.y);\n"
"}\n";
#define VK_POST_AO(SETS) VK_SSAO_GLSL_COMMON \
"layout(location = 0) out float o;\n" \
"const float bayer4[16] = float[16](0.0, 8.0, 2.0, 10.0, 12.0, 4.0, 14.0, 6.0, 3.0, 11.0, 1.0, 9.0, 15.0, 7.0, 13.0, 5.0);\n" \
"void main() {\n" \
"    ivec2 p = ivec2(gl_FragCoord.xy);\n" \
"    ivec2 hm = textureSize(t0, 0) - 1;\n" \
"    ivec2 fm = ivec2(floor(vec2(c.dims.xy) * rs + 0.5)) - 1;\n" \
"    float d = texelFetch(t0, p, 0).r;\n" \
"    float dc = clamp(d, c.E0.z, c.E0.w);\n" \
"    float rcp = 1.0 / dc;\n" \
"    float q = d * rcp;\n" \
"    vec3 n = roundEven(texelFetch(t1, min(p * 2, fm), 0).rgb * 255.0) * (1.0 / 127.5) - 1.0;\n" \
"    vec3 n2 = n.x * c.M[0].xyz + n.y * c.M[1].xyz + n.z * c.M[2].xyz;\n" \
"    float dref = d + n2.z * q;\n" \
"    vec2 b = rs * n2.xy * rcp + 0.5;\n" /* half of the full chain's: these pixels are twice as large */ \
"    vec2 sc = rs * c.D0.yz * rcp;\n" \
"    float hz = c.D0.w * q;\n" \
"    float e0 = c.E0.x / q, e1 = c.E0.y * q;\n" \
"    float a0 = (bayer4[(p.y & 3) * 4 + (p.x & 3)] + 0.5) * (6.2831853 / 16.0);\n" \
"    float acc = 0.0;\n" \
"    for (int r = 0; r < " #SETS "; r++) {\n" \
"        float a = a0 + float(r) * 1.1999816;\n" \
"        vec2 cs = vec2(cos(a), sin(a));\n" \
"        for (int k = 0; k < 12; k++) {\n" \
"            vec2 xy = vec2(cX(k) * cs.x - cY(k) * cs.y, cX(k) * cs.y + cY(k) * cs.x);\n" \
"            ivec2 t = clamp(p + ivec2(floor(xy * sc + b)), ivec2(0), hm);\n" \
"            float ds = texelFetch(t0, t, 0).r;\n" \
"            float h = cZ(k) * hz;\n" \
"            float tt = (ds - (dref - h)) * 0.5;\n" \
"            acc += clamp(tt, 0.0, h) + h * clamp(tt * e0 + e1, 0.0, 1.0);\n" \
"        }\n" \
"    }\n" \
"    acc /= c.D0.x * q * float(" #SETS ");\n" \
"    o = clamp(acc * c.F0.x + c.F0.y, 0.0, 1.0);\n" \
"}\n"
static const char kVkPostAo1FS[] = VK_POST_AO(1);
static const char kVkPostAo2FS[] = VK_POST_AO(2);
#define VK_POST_AO_BLUR(DIR) VK_SSAO_GLSL_COMMON \
"layout(location = 0) out float o;\n" \
"void main() {\n" \
"    ivec2 p = ivec2(gl_FragCoord.xy);\n" \
"    ivec2 hm = textureSize(t1, 0) - 1;\n" \
"    float d0 = texelFetch(t1, p, 0).r;\n" \
"    float kk = c.blur.x / d0;\n" \
"    float num = 0.0, den = 0.0;\n" \
"    for (int k = -3; k <= 3; k++) {\n" \
"        ivec2 s = clamp(p + k * " DIR ", ivec2(0), hm);\n" \
"        float w = exp2(-0.3 * float(k * k)) * max(0.0, 1.0 - abs(texelFetch(t1, s, 0).r - d0) * kk);\n" \
"        num += w * texelFetch(t0, s, 0).r;\n" \
"        den += w;\n" \
"    }\n" \
"    o = num / den;\n" \
"}\n"
static const char kVkPostAoBlurHFS[] = VK_POST_AO_BLUR("ivec2(1, 0)");
static const char kVkPostAoBlurVFS[] = VK_POST_AO_BLUR("ivec2(0, 1)");
/* t0 = the half-size occlusion, t1 = its depth, t2 = the full-size depth; writes what kVkLfxBlurVFS does */
static const char kVkPostAoUpFS[] = VK_SSAO_GLSL_COMMON
"layout(location = 0) out vec4 o;\n"
"void main() {\n"
"    ivec2 P = ivec2(gl_FragCoord.xy);\n"
"    ivec2 hm = textureSize(t1, 0) - 1;\n"
"    ivec2 b = P / 2, f = P - b * 2;\n"                     /* an even pixel is its half-size one; an odd one lies between two */
"    float Z = ssao_lin(ssao_z24(texelFetch(t2, P, 0).r), c.depth_ab.x, c.depth_ab.y);\n"
"    float kk = c.blur.x / Z;\n"
"    float num = 0.0, den = 0.0, best = 3.0e38, near = 1.0;\n"
"    for (int k = 0; k < 4; k++) {\n"
"        ivec2 t = clamp(b + f * ivec2(k & 1, k >> 1), ivec2(0), hm);\n"
"        float dz = abs(texelFetch(t1, t, 0).r - Z);\n"
"        float w = max(0.0, 1.0 - dz * kk), v = texelFetch(t0, t, 0).r;\n"
"        num += w * v;\n"
"        den += w;\n"
"        if (dz < best) { best = dz; near = v; }\n"
"    }\n"
"    float v = den > 0.01 ? num / den : near;\n"            /* none at its depth: the closest one */
"    o = vec4(clamp(1.0 - (1.0 - v) * c.lfx.x, 0.0, 1.0) * (254.0 / 255.0));\n"
"}\n";
#endif
