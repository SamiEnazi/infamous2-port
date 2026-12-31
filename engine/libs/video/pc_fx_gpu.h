/* pc_fx_gpu.h -- the particle emitters on the GPU (pc/fx, track E1a; PS3_PC_FXGPU, default 1): what the CPU writes for
 * a frame, and the one compute shader that moves the particles, orders them and makes their vertices.
 *
 * The motion, the curves and the picture are job 201's (native_jobs/job201.c, the PC form of the PS3's particle job),
 * step for step; the letters 1..11 in the shader are that file's steps. What differs, on purpose:
 *   - every particle is moved from its own birth (or the emitter's last move) to the drawn frame's time, in steps of at
 *     most 1/30 s, so an emitter whose CPU side runs at 30, 15 or 7.5 Hz still moves in every drawn frame, and its new
 *     particles start where they are born in time, with no gaps;
 *   - speed and angle stay floats (the PS3 kept halves, cut towards zero in every frame);
 *   - the curl of the noise wind is the exact derivative, not a difference over 1e-4;
 *   - a bounce takes its random turn from a hash of the particle and the time, not from the frame's sequence;
 *   - positions are counted from a point near the emitter (the matrices carry it): at the city's coordinates (60000 cm) a
 *     float steps by 0.04 mm in the job and the game's fields; from here on it is far below that, at any frame rate.
 * FXG_EXACT puts the PS3's own step back (the whole frame for every particle): the host test compares with job 201.
 *
 * One workgroup = one emitter, FXG_SLOT particles at most (the game's own buffers hold 451). No subgroup operations, no
 * 64-bit types, 4.6 KB of shared memory: Vulkan 1.0 hardware runs it. */
#ifndef PC_FX_GPU_H
#define PC_FX_GPU_H
#include <stdint.h>

#define FXG_SLOT        512u     /* particles a slot of the state buffer holds */
#define FXG_STATE_WORDS 10u      /* words a particle has there */
#define FXG_BIRTH_WORDS 9u       /* words a new particle is sent as: job 201's 32 bytes in the PC's order, its index */
#define FXG_COLL_WORDS  24u      /* a collider: rows of (its space -> the particles'), rows of the inverse */
#define FXG_EDGES       16u      /* distances an emitter may be cut at when others are drawn between its particles */
#define FXG_CMDS        (FXG_EDGES + 2u)          /* indirect draws an emitter has: a bucket each, then the whole */
#define FXG_RB_WORDS    12u      /* read back: id, drawn, box min xyz, box max xyz, nearest d2, farthest d2, alive | hits << 16, the packet */
#define FXG_VTX_ROWS    5u       /* float4 rows a vertex has: attributes 0, 3, 8, 9, 10 */
#define FXG_REC_ROWS    3u       /* rows a drawn particle has in the scratch part */
#define FXG_MAX_PER     12u      /* corners a sprite may have (the game: shape 0 = 4, a quad; shape 1 = 12, three quads) */

/* fxg_globals.misc[2] */
#define FXG_PIC    1u            /* the fade picture is there */
#define FXG_RAMP   2u            /* the fade by depth */
#define FXG_HIT    8u            /* (not the PS3's) hit[] and the scene's depth are there: sparks and smoke meet what is on the picture */
#define FXG_EXACT  4u            /* the PS3's step (tests) */
#define FXG_FLUID  16u           /* (not the PS3's) fluid[] is there: the air is a fluid (pc_fx_fluid.h), smoke and sparks move it and go with it */
/* fxg_em.a[2]: type | spin << 4 | flags << 8 */
#define FXG_WIND   1u            /* drag towards a wind, not a plain factor */
#define FXG_ONE_PLANE 2u         /* collision planes: 2 = one, 4 = two */
#define FXG_TWO_PLANES 4u
#define FXG_NODRAW 8u            /* out of view: moved, measured, not drawn */
#define FXG_SMOKE  16u           /* (not the PS3's) smoke: eddies in the air carry it, each puff has a size, turn, thickness and shade
                                  * of its own, a cloud is darker below, and dark smoke glows for a moment when it is born */

typedef struct {                 /* one a frame: job 201's globals (S + 0x000..0x13F) */
    float eye[4], look[4], axis[4];   /* eye[3]: how much of an effect's light is gone right before the eye (first person; 0 = nothing) */
    float plane[4][4];           /* the view's four side planes, world */
    float depth[4], proj[4][4];  /* proj[r][k] = S + 0x10 + 16 r + 4 k */
    float pic_off[4], pic_scale[4], pic_poly[4];
    float ramp0[4], ramp1[4];    /* (x scale, add, y scale, the frame's seconds: FXG_EXACT only, a particle moves by its own ticks), the ramp's polynomial */
    int32_t misc[4];             /* now (ticks), the packet's serial, flags, the picture's first word in data[] */
    float corner[2][FXG_MAX_PER][4];
    uint32_t perm[16][4];        /* the noise's permutation, 4 a word */
    float mover[32][4];          /* hit[4][2] of them, two rows each: an upright capsule's middle, radius; its speed, half its height (pc_hits.h) */
    float hit[5][4];             /* FXG_HIT, filled in by the backend: the eye, the near plane; right, the view's half width at 1; up, half height; ahead, 0;
                                  * the depth picture's size in points, how many movers */
    float fluid[2][4];           /* FXG_FLUID, by the backend: the first cell of the air's box, a cell's side (cm); the box of the step before, this step in seconds */
} fxg_globals;

typedef struct {                 /* an emitter; rows are (x, y, z, translation) */
    float lm[3][4];              /* the particles' space -> the world */
    float inv[3][4];
    float em[3][4];              /* position -> the speed of the emitter's own motion there */
    float acc[4];                /* acceleration, w: speed change per second (drag < 0) */
    float spin[4];               /* an axis, w: turn per second of the speed about it */
    float wind[4];               /* the wind, w: how much noise */
    float noise[4];              /* 1 / the noise's scale, its time a tick, 0, texture frames a second */
    float org[4];                /* where the particles' positions are counted from, in the noise's cells (0..256) */
    float size[4], grav[4], carry[4], push[4], alpha[4];   /* polynomials of the age; w: min size, max size, min push, max push, far end */
    float sp[4], pa[4], pb[4], pc[4];
    float fade[4];               /* 1 / the far fade's length, 1 / the big fade's, its end, factor of pa */
    float mixb[4];               /* a bounce's mirror share from .. to, the largest scale of lm, how much light the extra sparks lose */
    float cplane[2][4];
    uint32_t a[4];               /* slot, indexes in use, type | spin << 4 | flags << 8, corners | shape << 8 */
    uint32_t b[4];               /* new particles, their first word in data[], colliders, their first word */
    uint32_t c[4];               /* first vertex, first scratch row, the emitter's last tick, its id */
    uint32_t keys[8][4];         /* four colour sets of four (time, colour) */
    float edge[4][4];            /* squared distances, falling */
    uint32_t mask[4][4];         /* which indexes live */
} fxg_em;

#ifdef VK_PC_FX_TEST                 /* (the host test has no depth picture) */
#define FXG_DEPTH_GLSL ""
#else
#define FXG_DEPTH_GLSL "#define DEPTH 1\n"
#endif
/* the globals in GLSL, the air's shader (pc_fx_fluid.h) has them too */
#define FXG_G_GLSL \
"layout(std140, set = 0, binding = 0) uniform G { vec4 eye, look, axis; vec4 plane[4]; vec4 depth; vec4 proj[4]; vec4 pic_off, pic_scale, pic_poly, ramp0, ramp1;\n" \
"  ivec4 misc; vec4 corner[24]; uvec4 perm[16]; vec4 mv[32]; vec4 hit[5]; vec4 fluid[2]; } g;\n"
#include "pc_fx_fluid.h"
static const char kPcFxCS[] =
"#version 450\n" FXG_DEPTH_GLSL
"layout(local_size_x = 64) in;\n"
"struct Em { vec4 lm[3]; vec4 inv[3]; vec4 em[3]; vec4 acc; vec4 spin; vec4 wind; vec4 noise; vec4 org; vec4 size; vec4 grav; vec4 carry; vec4 push; vec4 alpha;\n"
"  vec4 sp; vec4 pa; vec4 pb; vec4 pc; vec4 fade; vec4 mixb; vec4 cplane[2]; uvec4 a; uvec4 b; uvec4 c; uvec4 keys[8]; vec4 edge[4]; uvec4 mask[4]; };\n"
FXG_G_GLSL
"layout(std430, set = 0, binding = 1) readonly buffer EB { Em em[]; };\n"
"layout(std430, set = 0, binding = 2) readonly buffer DB { uint data[]; };\n"
"layout(std430, set = 0, binding = 3) coherent buffer SB { uint st[]; };\n"
"layout(std430, set = 0, binding = 4) coherent buffer VB { uvec4 vtx[]; };\n"
"layout(std430, set = 0, binding = 5) writeonly buffer CB { uint cmd[]; };\n"
"layout(std430, set = 0, binding = 6) writeonly buffer RB { uint rb[]; };\n"
FXL_GLSL
"shared uint s_key[512];\n"
"shared uint s_id[512];\n"
"shared uint s_drawn, s_alive, s_hits;\n"
"shared vec3 s_lo[64], s_hi[64];\n"
"shared uint s_start[18];\n"
"uint E;\n"
"vec3 g_lo, g_hi;\n"
"const float BIG = 3.4e38;\n"
"float rcp(float x) { return x == 0.0 ? BIG : 1.0 / x; }\n"
"float len0(vec3 v) { float d = dot(v, v); return d > 1.17549435e-38 ? sqrt(d) : 0.0; }\n"
"float poly(vec4 c, float t) { return c.x + t * c.y + t * t * c.z; }\n"
"float sat(float x) { return x > 0.0 ? min(x, 1.0) : 0.0; }\n"                                  /* (a NaN is 0) */
"float hup(uint h) { uint m = h & 0x7FFFu; return uintBitsToFloat((h & 0x8000u) << 16 | (m != 0u ? (m << 13) + 0x38000000u : 0u)); }\n"
"vec3 rot(vec4 r0, vec4 r1, vec4 r2, vec3 p) { return vec3(dot(r0.xyz, p), dot(r1.xyz, p), dot(r2.xyz, p)); }\n"
"vec3 pt(vec4 r0, vec4 r1, vec4 r2, vec3 p) { return rot(r0, r1, r2, p) + vec3(r0.w, r1.w, r2.w); }\n"
"vec4 row(uint o) { return uintBitsToFloat(uvec4(data[o], data[o + 1u], data[o + 2u], data[o + 3u])); }\n"
"vec3 turn(vec3 v, vec3 ax, float a) { float c = cos(a), s = sin(a); return v * c + cross(ax, v) * s + ax * (dot(ax, v) * (1.0 - c)); }\n"
"uint hash(uint x) { x = x * 747796405u + 2891336453u; x = ((x >> ((x >> 28) + 4u)) ^ x) * 277803737u; return (x >> 22) ^ x; }\n"
"uint g_seed;\n"
"float rnd() { g_seed = hash(g_seed); return float(g_seed >> 8) * (1.0 / 16777216.0); }\n"
/* ---- the noise wind: the curl of three fields, by the noise's own derivative ---- */
"uint pm(uint k) { k &= 255u; return g.perm[k >> 4][(k >> 2) & 3u] >> ((k & 3u) * 8u) & 255u; }\n"
"vec4 grad(uint h) { vec3 s = vec3((h & 4u) != 0u ? 1.0 : -1.0, (h & 2u) != 0u ? 1.0 : -1.0, (h & 1u) != 0u ? 1.0 : -1.0);\n"
"  if (h < 8u) return vec4(0.0, s.x, s.y, s.z);\n"
"  if (h < 16u) return vec4(s.y, s.z, 0.0, s.x);\n"
"  if (h < 24u) return vec4(s.z, 0.0, s.x, s.y);\n"
"  return vec4(0.0, s.x, s.y, 0.0); }\n"
"vec3 dnoise(vec4 p) {\n"
"  vec4 fl = floor(p), f = p - fl; uvec4 ip = uvec4(ivec4(fl));\n"
"  vec4 w1 = f * f * f * (f * (f * 6.0 - 15.0) + 10.0), w0 = 1.0 - w1, dw = 30.0 * f * f * (f * (f - 2.0) + 1.0);\n"
"  vec3 r = vec3(0.0);\n"
"  for (uint x = 0u; x < 2u; x++) { uint a = pm(ip.x + x);\n"
"    for (uint y = 0u; y < 2u; y++) { uint b = pm(ip.y + y + a);\n"
"      for (uint z = 0u; z < 2u; z++) { uint d = pm(ip.z + z + b);\n"
"        for (uint w = 0u; w < 2u; w++) {\n"
"          vec4 gr = grad((ip.w + w + d) & 31u), o = f - vec4(float(x), float(y), float(z), float(w));\n"
"          vec4 k = vec4(x != 0u ? w1.x : w0.x, y != 0u ? w1.y : w0.y, z != 0u ? w1.z : w0.z, w != 0u ? w1.w : w0.w);\n"
"          vec3 dk = vec3(x != 0u ? dw.x : -dw.x, y != 0u ? dw.y : -dw.y, z != 0u ? dw.z : -dw.z);\n"
"          float v = dot(gr, o);\n"
"          r += k.w * vec3(k.y * k.z * (dk.x * v + k.x * gr.x), k.x * k.z * (dk.y * v + k.y * gr.y), k.x * k.y * (dk.z * v + k.z * gr.z));\n"
"        } } } }\n"
"  return r; }\n"
"vec3 curl(vec4 p) { vec3 a = dnoise(p), b = dnoise(p + 100.0), c = dnoise(p + 200.0); return vec3(c.y - b.z, a.z - c.x, b.x - a.y); }\n"
/* ---- 6. the collision planes ---- */
"void bounce(float rad, inout vec3 x, inout vec3 vel, uint npl, float h) {\n"
"  float len = len0(vel); if (len == 0.0) return;\n"
"  vec3 dir = vel / len; float left = h;\n"
"  for (uint k = 0u; k < npl; k++) {\n"
"    vec4 n = em[E].cplane[k]; float vn = dot(vel, n.xyz), depth = dot(x, n.xyz) - n.w - rad;\n"
"    if (!(vn < 0.0) || !(depth < 0.0)) continue;\n"
"    vec3 vnn = vn * n.xyz; float cs = -dot(dir, n.xyz);\n"
"    float w = (0.95 > cs ? cs * 0.2 : cs) * 3.14159265;\n"
"    float back = min(depth / vn, left); left = back;\n"
"    x -= vel * (back + 1e-4);\n"
"    vec3 tg = vel - vnn; float tq = dot(tg, tg);\n"
"    vec3 slide = tq > 1e-30 ? tg * inversesqrt(tq) : vec3(-n.y, n.z, n.x);\n"
"    vec3 turned = turn(slide, n.xyz, (rnd() * 2.0 - 1.0) * w), mirror = (vel - 2.0 * vnn) / len;\n"
"    float mx = sat(mix(em[E].mixb.x, em[E].mixb.y, rnd()));\n"
"    vec3 m = mix(turned, mirror, mx); float mq = dot(m, m);\n"
"    vel = len * (mq > 1e-30 ? m * inversesqrt(mq) : turned);\n"
"    x += vel * back; dir = vel;\n"
"  } }\n"
/* ---- 2..6: one particle over h seconds; t = its age at the end, as a share of its life ---- */
"void advance(inout vec3 pos, inout vec3 vel, float t, float h, float own, uint fl) {\n"
"  vec4 ac = em[E].acc, sn = em[E].spin;\n"
"  if (sn.w != 0.0) vel = turn(vel, sn.xyz, sn.w * h);\n"
"  vel = vel * max(1.0 + h * ac.w, 0.0) + h * ac.xyz;\n"
"  float gk = poly(em[E].grav, t);\n"
"  if ((fl & 1u) == 0u) vel += vel * max(h * gk, -1.0);\n"
"  else { vec4 w = em[E].wind;\n"
"    if (w.w > 0.0) w.xyz += w.w * curl(vec4(em[E].noise.x * pos + em[E].org.xyz, float(g.misc.x) * em[E].noise.y));\n"
"    vel += (w.xyz - vel) * min(-h * gk, 1.0); }\n"
"  if ((fl & 16u) != 0u) { float cell = clamp(em[E].grav.w, 80.0, 400.0);\n"
"    vel += curl(vec4(pos / cell + float(em[E].c.w & 63u), float(g.misc.x) * (0.3 / 1440.0))) * (min(cell * 1.3, 170.0) * ((g.misc.z & 16) != 0 ? 0.5 : 1.0) * min(t * 4.0, 1.0) * h); }\n"
"  float k = sat(poly(em[E].carry, t));\n"
"  pos += (k * pt(em[E].em[0], em[E].em[1], em[E].em[2], pos) + vel) * h;\n"
"  uint nc = em[E].b.z;\n"
"  if (nc != 0u) { vec3 p0 = pos;\n"
"    for (uint c = 0u; c < nc; c++) { uint o = em[E].b.w + c * 24u;\n"
"      vec3 q = pt(row(o + 12u), row(o + 16u), row(o + 20u), pos); float l = len0(q);\n"
"      if (l < 1.0 && l > 1e-4) pos = pt(row(o), row(o + 4u), row(o + 8u), q / l); }\n"
"    vec3 d = (pos - p0) * rcp(h); float dl = len0(d);\n"
"    if (dl > 0.0) vel += min(dl, 0.5 * len0(vel)) * (d / dl); }\n"
"  uint npl = fl >> 1 & 3u;\n"
"  if (npl != 0u) { float sz = max(min(poly(em[E].size, t), em[E].grav.w), em[E].size.w) * own; bounce(sz * 0.2, pos, vel, npl, h); }\n"
"}\n"
/* ---- (not the PS3's) what is on the picture is in the way. A particle that was before a surface and is behind it now has gone through:
 * the surface's plane comes from the depth of the points around. A spark springs off and loses speed; smoke has no weight: it stops at the
 * wall and spreads along it. What goes behind a thing at a distance (deeper than the step it took) is only out of sight and goes on. ---- */
/* ---- (not the PS3's) somebody walks or something flies through smoke: the air goes along with it, aside before it and in again behind it; the smoke
 * goes with the air. The speed it gets fades by the emitter's own drag ---- */
"void wake(inout vec3 pos, inout vec3 vel, float size, float h) {\n"
"  int n = min(int(g.hit[4].z), 16); if (n == 0) return;\n"
"  vec4 l0 = em[E].lm[0], l1 = em[E].lm[1], l2 = em[E].lm[2]; vec3 w = pt(l0, l1, l2, pos), v = rot(l0, l1, l2, vel); float any_ = 0.0;\n"
"  for (int i = 0; i < n; i++) { vec4 a = g.mv[i * 2], b = g.mv[i * 2 + 1]; if (dot(b.xyz, b.xyz) < 400.0) continue; vec3 c = a.xyz; c.z += clamp(w.z - c.z, -b.w, b.w);\n"
"    vec3 d = w - c; float l = max(len0(d), 1.0), R = a.w * 1.3 + min(size * 0.35, 70.0); if (l > 3.0 * R) continue;\n"
"    float f = 1.0 - smoothstep(0.8 * R, 3.0 * R, l), sp = len0(b.xyz); vec3 way = b.xyz / max(sp, 1.0), o = d / l; float on = dot(o, way); vec3 side = (o - way * on) * min(l / a.w, 1.0);\n"
"    vec3 air = b.xyz * 0.95 + side * (sp * (on > -0.3 ? 1.1 : -0.5)) + cross(way, o) * (sp * 0.6 * min(l / a.w, 1.0));\n"
"    v += (air - v) * min(h * 16.0, 1.0) * f; any_ = 1.0;\n"
"    if (l < a.w) w += o * min((a.w - l) * min(h * 10.0, 1.0), sp * h); }\n"
"  if (any_ == 0.0) return;\n"
"  vec4 i0 = em[E].inv[0], i1 = em[E].inv[1], i2 = em[E].inv[2]; pos = pt(i0, i1, i2, w); vel = rot(i0, i1, i2, v); }\n"
/* ---- (not the PS3's) the air: a particle goes with the air where it is, and pushes it (pc_fx_fluid.h does the rest). Smoke is all but weightless and goes
 * along whole; a spark is heavy: still air leaves it as the game has it, only a strong draught takes it along ---- */
"vec4 air(vec3 w) {\n"
"  vec3 q = w / g.fluid[0].w - 0.5; ivec3 b = ivec3(floor(q)); vec3 f = q - vec3(b); vec4 r = vec4(0.0);\n"
"  for (int i = 0; i < 8; i++) { ivec3 d = ivec3(i & 1, i >> 1 & 1, i >> 2), c = b + d; if (!fl_in(c)) continue;\n"
"    vec3 k = mix(1.0 - f, f, vec3(d)); r += fl_v(FL_A, fl_ix(c)) * (k.x * k.y * k.z); }\n"
"  return r; }\n"
"float air_edge(vec3 w) { vec3 q = w / g.fluid[0].w - g.fluid[0].xyz, m = min(q, vec3(FL_S) - q); return smoothstep(1.0, 5.0, min(m.x, min(m.y, m.z))); }\n"
/* somebody in the smoke: right round him it is thin (0 .. 1), most so when he moves */
"float parted(vec3 w) { float r = 1.0; int n = min(int(g.hit[4].z), 16);\n"
"  for (int i = 0; i < n; i++) { vec4 a = g.mv[i * 2], b = g.mv[i * 2 + 1]; vec3 c = a.xyz; c.z += clamp(w.z - c.z, -b.w, b.w);\n"
"    float on = 0.45 + 0.40 * smoothstep(50.0, 400.0, length(b.xyz)); r = min(r, 1.0 - on * (1.0 - smoothstep(0.7 * a.w, 1.6 * a.w + 40.0, distance(w, c)))); }\n"
"  return r; }\n"
"void breathe(vec3 pos, inout vec3 vel, bool smoke, float size, float share, float t, float age, bool dark, float h) {\n"
"  vec4 l0 = em[E].lm[0], l1 = em[E].lm[1], l2 = em[E].lm[2]; vec3 w = pt(l0, l1, l2, pos), v = rot(l0, l1, l2, vel);\n"
"  if (!(dot(w, w) < 1e14) || !(dot(v, v) < 1e14)) return;\n"
"  float e = air_edge(w); if (e <= 0.0) return;\n"
"  vec3 u = air(w).xyz; float k = smoke ? 6.0 : 1.5 * smoothstep(50.0, 400.0, len0(u));\n"
"  v += (u - v) * ((1.0 - exp(-k * h)) * e);\n"
"  vel = rot(em[E].inv[0], em[E].inv[1], em[E].inv[2], v);\n"
"  float m = (smoke ? clamp(size / 120.0, 0.3, 1.5) * share * (1.0 - t) : 0.12) * e, hot = smoke && dark ? m * exp(-age * 4.0) : 0.0;\n"
"  vec3 s = clamp(v, -4000.0, 4000.0), q = w / g.fluid[0].w - 0.5; ivec3 b = ivec3(floor(q)); vec3 f = q - vec3(b);\n"
"  for (int i = 0; i < 8; i++) { ivec3 d = ivec3(i & 1, i >> 1 & 1, i >> 2), c = b + d; if (!fl_in(c)) continue;\n"
"    vec3 k3 = mix(1.0 - f, f, vec3(d)); float p = m * k3.x * k3.y * k3.z; if (p < 0.004) continue;\n"
"    uint o = FL_SP + fl_ix(c) * 5u; ivec3 n = ivec3(round(s * p * 16.0));\n"
"    atomicAdd(fb_[o], uint(n.x)); atomicAdd(fb_[o + 1u], uint(n.y)); atomicAdd(fb_[o + 2u], uint(n.z));\n"
"    atomicAdd(fb_[o + 3u], uint(p * 256.0 + 0.5)); atomicAdd(fb_[o + 4u], uint(hot * k3.x * k3.y * k3.z * 256.0)); } }\n"
"#ifdef DEPTH\n"
"layout(set = 0, binding = 7) uniform sampler2D t_z;\n"
"float zat(ivec2 p) { float n = g.hit[0].w, e = 1.0e-6 * n; return n * (1.0 + e) / max(1.0 + e - texelFetch(t_z, clamp(p, ivec2(0), ivec2(g.hit[4].xy) - 1), 0).r, 1.0e-5); }\n"
"vec3 wat(ivec2 p) { vec2 q = (vec2(p) + 0.5) / g.hit[4].xy * 2.0 - 1.0;\n"
"  return zat(p) * (g.hit[3].xyz + g.hit[1].xyz * (g.hit[1].w * q.x) - g.hit[2].xyz * (g.hit[2].w * q.y)); }\n"     /* (from the eye) */
"void meet(vec3 p0, inout vec3 pos, inout vec3 vel, bool smoke, float size) {\n"
"  vec4 l0 = em[E].lm[0], l1 = em[E].lm[1], l2 = em[E].lm[2];\n"
"  vec3 v = rot(l0, l1, l2, vel); float sp = len0(v); if (sp < (smoke ? 5.0 : 30.0)) return;\n"
"  vec3 a = pt(l0, l1, l2, p0) - g.hit[0].xyz, b = pt(l0, l1, l2, pos) - g.hit[0].xyz; float ahead = smoke ? min(size * 0.35, 60.0) : 0.0;\n"
"  vec3 q = b + v * (ahead / sp); float z = dot(q, g.hit[3].xyz); if (z < 2.0 * g.hit[0].w) return;\n"
"  vec2 s = vec2(dot(q, g.hit[1].xyz) / (g.hit[1].w * z), -dot(q, g.hit[2].xyz) / (g.hit[2].w * z)); if (any(greaterThan(abs(s), vec2(0.999)))) return;\n"
"  ivec2 px = ivec2((s * 0.5 + 0.5) * g.hit[4].xy); float sz = zat(px);\n"
"  if (z <= sz || z - sz > 8.0 + 1.5 * length(b - a) + ahead) return;\n"
"  vec3 c = wat(px), r = wat(px + ivec2(1, 0)) - c, l = c - wat(px - ivec2(1, 0)), u = wat(px - ivec2(0, 1)) - c, d = c - wat(px + ivec2(0, 1));\n"
"  if (abs(dot(l, g.hit[3].xyz)) < abs(dot(r, g.hit[3].xyz))) r = l;\n"
"  if (abs(dot(d, g.hit[3].xyz)) < abs(dot(u, g.hit[3].xyz))) u = d;\n"
"  vec3 n = cross(r, u); float nl = len0(n); if (nl <= 0.0) return;\n"
"  n /= nl; if (dot(n, c) > 0.0) n = -n;\n"
"  float vn = dot(v, n), in1 = dot(b - c, n);\n"
"  if (!(vn < 0.0) || dot(a - c, n) < -1.0 - 0.002 * z) return;\n"                      /* (going away; was behind it before: inside a thing, or beyond it) */
"  vec3 along = v - vn * n; float al = len0(along);\n"
"  vec3 rd = vec3(rnd(), rnd(), rnd()) * 2.0 - 1.0; rd -= n * dot(rd, n);\n"
"  if (smoke) v = along + rd * (-0.45 * vn) + n * min(-0.08 * vn, 15.0);\n"
"  else { float back = -vn * mix(0.22, 0.5, rnd()); v = along * mix(0.6, 0.85, rnd()) + rd * (-0.22 * vn) + n * (vn > -45.0 ? 0.0 : back); }\n"
"  if (in1 < 1.0) b += n * (1.0 - in1);\n"
"  vec4 i0 = em[E].inv[0], i1 = em[E].inv[1], i2 = em[E].inv[2];\n"
"  pos = pt(i0, i1, i2, b + g.hit[0].xyz); vel = rot(i0, i1, i2, v); atomicAdd(s_hits, 1u); }\n"
"#endif\n"
"uint colour(uint set, float t) {\n"
"  uint q = min(set, 3u) * 2u; uvec4 k0 = em[E].keys[q], k1 = em[E].keys[q + 1u];\n"
"  vec4 tm = uintBitsToFloat(uvec4(k0.x, k0.z, k1.x, k1.z)); uvec4 cl = uvec4(k0.y, k0.w, k1.y, k1.w);\n"
"  if (tm.x > t) return cl.x;\n"
"  if (!(tm.w > t)) return cl.w;\n"
"  uint k = tm.y > t ? 1u : tm.z > t ? 2u : 3u;\n"
"  float f = (t - tm[k - 1u]) * rcp(tm[k] - tm[k - 1u]); uint a = cl[k - 1u], b = cl[k], o = 0u;\n"
"  for (uint sh = 0u; sh < 32u; sh += 8u) { float ca = float(a >> sh & 255u), cb = float(b >> sh & 255u);\n"
"    float c = cb > ca ? ca + floor(f * (cb + 0.999 - ca)) : cb < ca ? cb + floor((1.0 - f) * (ca + 0.999 - cb)) : ca;\n"
"    o |= (uint(clamp(c, 0.0, 255.0)) & 255u) << sh; }\n"
"  return o; }\n"
"float fade_pic(vec3 d, float dz) {\n"
"  vec4 p = g.proj[0] * d.x + g.proj[1] * d.y + g.proj[2] * d.z; float rw = rcp(p.w);\n"
"  float u = clamp(rw * p.x * 0.5 + 0.5, 0.0078125, 0.9921875), v = clamp(rw * p.y * -0.5 + 0.5, 0.013888889, 0.98611110);\n"
"  uint tx = data[uint(g.misc.w) + (uint(v * 36.0) << 6) + uint(u * 64.0)];\n"
"  vec4 on = clamp((vec4(dz) - g.pic_off) * g.pic_scale, 0.0, 1.0) * vec4(uvec4(tx, tx >> 8, tx >> 16, tx >> 24) & 255u) * (1.0 / 255.0);\n"
"  return sat(poly(g.pic_poly, sat(on.x + on.y + on.z + on.w))); }\n"
"float fade_ramp(float dz) { return sat(poly(g.ramp1, sat(dz * g.ramp0.x + g.ramp0.y) * g.ramp0.z)); }\n"
"vec3 dir_or(vec3 v, vec3 d) { float q = dot(v, v); return q > 1e-30 ? v * inversesqrt(q) : d; }\n"
"void particle(uint i) {\n"
"  uint s = (em[E].a.x * 512u + i) * 10u;\n"
"  vec3 pos = uintBitsToFloat(uvec3(st[s], st[s + 1u], st[s + 2u])), vel = uintBitsToFloat(uvec3(st[s + 4u], st[s + 5u], st[s + 6u]));\n"
"  int birth = int(st[s + 3u]), now = g.misc.x; uint ang = st[s + 7u], ls = st[s + 8u], w3 = st[s + 9u];\n"
"  float life = hup(ls >> 16), own = hup(ls);\n"
"  if (birth + int(life * 1440.0 + 0.5) <= now) return;\n"
"  atomicAdd(s_alive, 1u);\n"
"  uint kind = em[E].a.z, type = kind & 15u, spin = kind >> 4 & 15u, fl = kind >> 8;\n"
"  float rl = rcp(life), age = float(now - birth) * (1.0 / 1440.0), t = rl * age, span;\n"
"  g_seed = hash(em[E].c.w ^ i * 7919u) ^ uint(now); vec3 was = pos;\n"
"  if ((g.misc.z & 4) != 0) { span = g.ramp0.w; advance(pos, vel, t, span, own, fl); }\n"
"  else { span = float(now - max(int(em[E].c.z), birth)) * (1.0 / 1440.0);\n"
"    if (span > 0.0) { int n = clamp(int(ceil(span * 30.0 - 0.02)), 1, 30); float h = span / float(n);\n"
"      for (int k = 1; k <= n; k++) advance(pos, vel, rl * (age - h * float(n - k)), h, own, fl); }\n"
"    else span = 0.0; }\n"
"  bool flows = (g.misc.z & 16) != 0;\n"
"  bool smoke = (fl & 16u) != 0u, part = smoke && (w3 & 2u) != 0u; uint q0 = hash(uint(birth) ^ i * 40503u);\n"
"  float whole = max(min(poly(em[E].size, t), em[E].grav.w), em[E].size.w) * own, share = part ? 0.3 : 1.0; vec3 puff = vec3(0.0);\n"
/* (a puff in small pieces: each has its own place in what was one card, and meets the air there) */
"  if (part) { uint q1 = hash(q0 + 77u); puff = (vec3(uvec3(q1, q1 >> 10, q1 >> 20) & 1023u) * (2.0 / 1023.0) - 1.0) * (whole * 0.32); }\n"
"  if (smoke && span > 0.0) { vec3 at = pos + puff; wake(at, vel, whole * (part ? 0.55 : 1.0), min(span, 0.1)); pos = at - puff; }\n"
"#ifdef DEPTH\n"
"  if ((g.misc.z & 8) != 0 && span > 0.0 && ((fl & 16u) != 0u || type == 1u || type == 3u || type == 5u))\n"
"    meet(was, pos, vel, smoke, whole);\n"
"#endif\n"
"  if (flows && span > 0.0 && ((fl & 16u) != 0u || type == 1u || type == 3u || type == 5u)) { uvec3 dk = uvec3(colour(w3 >> 8 & 255u, t)) >> uvec3(24u, 16u, 8u) & 255u;\n"
"    breathe(pos + puff, vel, smoke, whole, share, t, age, max(dk.x, max(dk.y, dk.z)) < 130u, min(span, 0.1)); }\n"
"  if (any(isnan(pos)) || any(isinf(pos)) || any(isnan(vel)) || any(isinf(vel))) { st[s + 8u] = 0u; return; }\n"    /* never seen; gone if so */
"  st[s] = floatBitsToUint(pos.x); st[s + 1u] = floatBitsToUint(pos.y); st[s + 2u] = floatBitsToUint(pos.z);\n"
"  st[s + 4u] = floatBitsToUint(vel.x); st[s + 5u] = floatBitsToUint(vel.y); st[s + 6u] = floatBitsToUint(vel.z);\n"
/* 7. the drawn position */
"  float size = whole * (part ? 0.58 : 1.0);\n"
"  vec4 own4 = vec4(uvec4(q0, q0 >> 8, q0 >> 16, q0 >> 24) & 255u) * (1.0 / 255.0);\n"        /* (this puff's own numbers) */
"  if (smoke) size *= mix(0.8, 1.3, own4.x) * (1.0 + 0.25 * t);\n"
"  vec4 i0 = em[E].inv[0], i1 = em[E].inv[1], i2 = em[E].inv[2], l0 = em[E].lm[0], l1 = em[E].lm[1], l2 = em[E].lm[2];\n"
"  vec3 cam = pt(i0, i1, i2, g.eye.xyz), up = dir_or(rot(i0, i1, i2, g.look.xyz), vec3(0.0, 1.0, 0.0));\n"
"  vec3 rp = pos + puff + max(min(poly(em[E].push, t), em[E].push.w), em[E].carry.w) * dir_or(pos - cam, vec3(0.0));\n"
"  if (birth > now) return;\n"
/* 8. the two axes */
"  float A = size; vec3 B = vec3(0.0);\n"
"  if (type == 0u) B = size * up;\n"
"  else if (type == 1u) { B = vel * (em[E].sp.x * (-1.0 / 60.0)); A = len0(B); }\n"
"  else if (type == 2u) { float h = uintBitsToFloat(ang), d = dot(dir_or(g.look.xyz, vec3(0.0, 1.0, 0.0)), vel);\n"
"    vec3 ax = dir_or(rot(i0, i1, i2, g.axis.xyz), vec3(1.0, 0.0, 0.0));\n"
"    B = turn(size * up, ax, spin == 1u && d > 0.0 ? -h : h);\n"
"    float sp = em[E].sp.x + float(w3 >> 24) * (em[E].sp.y - em[E].sp.x) * (1.0 / 255.0);\n"
"    if (spin == 2u) sp *= -d / max(size, 1.0);\n"
"    if (smoke) sp += (own4.y - 0.5) * 1.1;\n"
"    float na = h + sp * span; if (abs(na) > 3.14159265) na -= 6.2831853 * floor(na / 6.2831853 + 0.5);\n"
"    st[s + 7u] = floatBitsToUint(na); }\n"
"  else if (type == 4u) B = (vec3(float(ang >> 8 & 255u), float(ang & 255u), float(w3 >> 24)) * (2.0 / 255.0) - 1.0) * -size;\n"
"  else if (type == 3u || type == 5u) { vec3 u = vel;\n"
"    if (type == 5u) { vec3 w = dir_or(rp - cam, vec3(0.0)); u = vel - w * dot(vel, w); }\n"
"    A = uintBitsToFloat(ang) * poly(em[E].sp, t); B = dir_or(u, up) * -A; }\n"
"  else A = 0.0;\n"
/* 9. the view's side planes */
"  float rad = A * 0.70710678; vec3 lp = pt(l0, l1, l2, rp);\n"
"  g_lo = min(g_lo, rp - abs(rad)); g_hi = max(g_hi, rp + abs(rad));\n"
"  if ((fl & 8u) != 0u) return;\n"
"  for (uint k = 0u; k < 4u; k++) if (dot(g.plane[k].xyz, lp) - g.plane[k].w + rad * em[E].mixb.z < 0.0) return;\n"
/* 10. alpha and colour */
"  vec3 tc = rp - cam; float dist = len0(tc);\n"
"  float al = sat(poly(em[E].alpha, t)) * sat((em[E].alpha.w - dist) * em[E].fade.x) * sat((em[E].fade.z - dot(B, B) / max(dist, 1.0)) * em[E].fade.y);\n"
"  if ((g.misc.z & 3) != 0) { float dz = dot(tc, g.depth.xyz);\n"
"    if ((g.misc.z & 1) != 0) al *= 1.0 - fade_pic(tc, dz);\n"
"    if ((g.misc.z & 2) != 0) al *= 1.0 - fade_ramp(dz); }\n"
"  float off = length(lp - g.eye.xyz), dim = g.eye.w >= 2.0 ? g.eye.w - 2.0 : g.eye.w;\n"      /* (first person; 2 more: nothing at all within his arms' reach, his hands have their own) */
"  float close = (1.0 - dim * (1.0 - smoothstep(120.0, 620.0, off))) * (g.eye.w >= 2.0 ? smoothstep(80.0, 190.0, off) : 1.0); al *= close;\n"
"  if ((w3 & 3u) == 1u) al *= 1.0 - em[E].mixb.w;\n"
"  if (smoke && int(g.hit[4].z) > 0) al *= parted(lp);\n"
"  if (smoke) al = min(al * mix(0.85, 1.45, own4.z), 1.0);\n"
"  uint col = colour(w3 >> 8 & 255u, t), ab = uint(float(col & 255u) * al * 0.99999994 + 0.5) & 255u;\n"
"  if (ab == 0u || (smoke && ab < 4u)) return;\n"
"  if (smoke) { vec3 c = vec3(uvec3(col >> 24, col >> 16, col >> 8) & 255u); float lum = max(c.x, max(c.y, c.z));\n"
"    if (lum < 130.0) c = mix(c, vec3(255.0, 118.0, 42.0), 0.55 * exp(-age * 7.0));\n"           /* the fire it comes out of */
"    if (flows) { float th = air(lp + vec3(0.0, 0.0, 70.0)).w + air(lp + vec3(0.0, 0.0, 150.0)).w + air(lp + vec3(0.0, 0.0, 260.0)).w; c *= max(exp(-0.12 * th), 0.5); }\n"   /* the smoke above is in the light's way */
"    uvec3 u = uvec3(clamp(c * mix(0.84, 1.1, own4.w), 0.0, 255.0)); col = u.x << 24 | u.y << 16 | u.z << 8; }\n"
/* 11. the record */
"  vec3 la = rot(l0, l1, l2, B), d = lp - g.eye.xyz, cr = dir_or(cross(d, la), vec3(0.0));\n"
"  float width = clamp(size * len0(rot(l0, l1, l2, cr)), -65504.0, 65504.0), d2 = dot(d, d); la = clamp(la, -65504.0, 65504.0);\n"      /* (the range the job's halves had) */
"  if (!(d2 < 1e30)) return;\n"
"  uint r = em[E].c.y + i * 3u;\n"
"  vtx[r] = floatBitsToUint(vec4(lp, fract(age * em[E].noise.w + float(w3 >> 16 & 255u) * 0.00390625)));\n"
"  vtx[r + 1u] = floatBitsToUint(vec4(la, width));\n"
"  vtx[r + 2u] = uvec4(floatBitsToUint(vec3(clamp(poly(em[E].pa, t) * em[E].fade.w * close, 0.0, 65503.0) + (smoke ? 1.0009765625 : 1.0), sat(poly(em[E].pc, t)), sat(poly(em[E].pb, t)))), (col & 0xFFFFFF00u) | ab);\n"
"  s_key[i] = floatBitsToUint(d2) + 1u; atomicAdd(s_drawn, 1u);\n"
"}\n"
"void main() {\n"
"  E = gl_WorkGroupID.x; uint me = gl_LocalInvocationIndex, n = min(em[E].a.y, 512u);\n"
"  g_lo = vec3(BIG); g_hi = vec3(-BIG);\n"
"  if (me == 0u) { s_drawn = 0u; s_alive = 0u; s_hits = 0u; }\n"
"  uint nb = em[E].b.x, sb = em[E].a.x * 512u, kind = em[E].a.z & 15u;\n"
"  for (uint b = me; b < nb; b += 64u) { uint o = em[E].b.y + b * 9u, s = (sb + (data[o + 8u] & 511u)) * 10u, x = data[o + 6u];\n"
"    st[s] = data[o]; st[s + 1u] = data[o + 1u]; st[s + 2u] = data[o + 2u]; st[s + 3u] = data[o + 3u];\n"
"    uint v = data[o + 4u], w = data[o + 5u];\n"
"    st[s + 4u] = floatBitsToUint(hup(v)); st[s + 5u] = floatBitsToUint(hup(w >> 16)); st[s + 6u] = floatBitsToUint(hup(w));\n"
"    st[s + 7u] = kind == 4u ? x & 0xFFFFu : floatBitsToUint(hup(x)); st[s + 8u] = (v & 0xFFFF0000u) | x >> 16; st[s + 9u] = data[o + 7u]; }\n"
"  memoryBarrierBuffer(); memoryBarrierShared(); barrier();\n"
"  uint size = 2u; while (size < n) size <<= 1;\n"
"  for (uint i = me; i < size; i += 64u) { s_key[i] = 0u; s_id[i] = i;\n"
"    if (i < n && (em[E].mask[i >> 7][i >> 5 & 3u] >> (i & 31u) & 1u) != 0u) particle(i); }\n"
"  s_lo[me] = g_lo; s_hi[me] = g_hi;\n"
"  memoryBarrierBuffer(); memoryBarrierShared(); barrier();\n"
/* the order: farthest first (a bitonic sort; the empty ones, key 0, go last) */
"  for (uint k = 2u; k <= size; k <<= 1) for (uint j = k >> 1; j > 0u; j >>= 1) {\n"
"      for (uint q = me; q < size >> 1; q += 64u) { uint a = (q & ~(j - 1u)) << 1 | (q & (j - 1u)), b = a | j;\n"
"        bool down = (a & k) == 0u; uint ka = s_key[a], kb = s_key[b];\n"
"        if (down ? ka < kb : ka > kb) { uint t = s_id[a]; s_key[a] = kb; s_key[b] = ka; s_id[a] = s_id[b]; s_id[b] = t; } }\n"
"      memoryBarrierShared(); barrier(); }\n"
"  uint m = s_drawn, per = em[E].a.w & 255u, shp = min(em[E].a.w >> 8, 1u) * 12u, v0 = em[E].c.x;\n"
"  bool smoke = (em[E].a.z >> 8 & 16u) != 0u; vec3 mid = vec3(0.0); float half1 = 1.0;\n"
"  if (smoke) { vec3 lo = s_lo[0], hi = s_hi[0]; for (uint k = 1u; k < 64u; k++) { lo = min(lo, s_lo[k]); hi = max(hi, s_hi[k]); }\n"
"    mid = pt(em[E].lm[0], em[E].lm[1], em[E].lm[2], (lo + hi) * 0.5); half1 = max(length(hi - lo) * 0.35 * em[E].mixb.z, 1.0); }\n"
"  for (uint r = me; r < m; r += 64u) { uint q = em[E].c.y + s_id[r] * 3u; uvec4 r0 = vtx[q], r1 = vtx[q + 1u], r2 = vtx[q + 2u];\n"
"    uvec4 cl = floatBitsToUint(vec4(uvec4(r2.w >> 24, r2.w >> 16, r2.w >> 8, r2.w) & 255u) * (1.0 / 255.0)); r2.w = 0x3F800000u;\n"
"    if (smoke) { float up = clamp((uintBitsToFloat(r0.z) - mid.z) / half1, -1.0, 1.0); vec4 cf = uintBitsToFloat(cl); cl = floatBitsToUint(vec4(min(cf.xyz * (0.92 + 0.36 * up), 1.0), cf.w)); }\n"
"    for (uint c = 0u; c < per; c++) { uint o = (v0 + r * per + c) * 5u;\n"
"      vtx[o] = r0; vtx[o + 1u] = cl; vtx[o + 2u] = r1; vtx[o + 3u] = floatBitsToUint(g.corner[shp + c]); vtx[o + 4u] = r2; } }\n"
/* where the distances cut the order; the draws */
"  if (me < 18u) { uint a = 0u, b = m;\n"
"    if (me == 0u) b = 0u; else if (me == 17u) a = m; else { uint ek = floatBitsToUint(max(em[E].edge[(me - 1u) >> 2][(me - 1u) & 3u], 0.0)) + 1u;\n"
"      while (a < b) { uint x = (a + b) >> 1; if (s_key[x] > ek) a = x + 1u; else b = x; } }\n"
"    s_start[me] = a; }\n"
"  memoryBarrierShared(); barrier();\n"
"  if (me < 18u) { uint f = me == 17u ? 0u : s_start[me], c = (me == 17u ? m : max(s_start[me + 1u], f)) - f, o = (E * 18u + me) * 5u, ix = (per >> 2) * 6u;\n"
"    cmd[o] = c * ix; cmd[o + 1u] = 1u; cmd[o + 2u] = f * ix; cmd[o + 3u] = v0; cmd[o + 4u] = 0u; }\n"
"  if (me == 0u) { vec3 lo = s_lo[0], hi = s_hi[0]; for (uint k = 1u; k < 64u; k++) { lo = min(lo, s_lo[k]); hi = max(hi, s_hi[k]); }\n"
"    uint o = E * 12u; rb[o + 1u] = m;\n"
"    for (uint k = 0u; k < 3u; k++) { rb[o + 2u + k] = floatBitsToUint(lo[k]); rb[o + 5u + k] = floatBitsToUint(hi[k]); }\n"
"    rb[o + 8u] = m != 0u ? s_key[m - 1u] - 1u : 0u; rb[o + 9u] = m != 0u ? s_key[0] - 1u : 0u; rb[o + 10u] = s_alive | s_hits << 16; rb[o + 11u] = uint(g.misc.y); rb[o] = em[E].c.w; }\n"
"}\n";
#endif
