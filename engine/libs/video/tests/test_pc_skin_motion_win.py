"""(pc/skin) The characters' motion vectors (vk_skin_motion.h) without a game or a GPU:
  1. its shaders and the two that read its image (vk_motion.inc's kMvFS, vk_smaat.inc's kTaaFS) go through glslang the
     way the Vulkan backend compiles them;
  2. their text is run as C++ (clang's vector type has GLSL's swizzles): characters skinned from two poses, a number and
     an offset, now and a frame ago, seen by two cameras, against the same in double precision: where the vertex lands (the frame's
     own pixel, jitter included), the vector, the distance; a fragment behind the picture, a cleared depth and a pose
     full of NaN are dropped; for somebody who stands still the vector is the camera's (kMvFS on the same depth).

    python -I test_pc_skin_motion_win.py [--out <dir>]        (PORT_GLSLANG=<dir> in a worktree without deps/)
"""
import argparse, os, re, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_rsx_draw_delta_win as dw  # noqa: E402
CLANGXX = os.path.join(os.path.dirname(dw.CLANG), "clang++.exe")
VID = os.path.normpath(os.path.join(HERE, ".."))


def text(name):
    return open(os.path.join(VID, name), encoding="utf-8").read()


def grab(src, start):
    """a static const char k[] = "..." ... ; definition, verbatim"""
    i = src.index(start)
    return src[i:src.index('"}\\n";', i) + 6] + "\n"


GLSL_C = r"""
#include <stdio.h>
#include <string.h>
#include "vk_skin_motion.h"
#include "rsx_shader_spirv.h"
#include "readers.h"
int main(void)
{
    static uint32_t spv[1 << 16];
    static const struct { const char* what; const char* t; int stage; } k[] = {
        { "characters' motion, vertex", kPmvVS, RSX_SHADER_STAGE_VERTEX }, { "characters' motion, fragment", kPmvFS, RSX_SHADER_STAGE_FRAGMENT },
        { "camera vectors", kMvFS, RSX_SHADER_STAGE_FRAGMENT }, { "smaat resolve", kTaaFS, RSX_SHADER_STAGE_FRAGMENT } };
    int bad = 0;
    for (int i = 0; i < 4; i++) {
        char log[4096]; uint32_t n = 0; log[0] = 0;
        const int rc = rsx_glsl_to_spirv(k[i].t, k[i].stage, spv, 1u << 16, &n, log, sizeof log);
        printf("%s: %s (%u words%s)\n", k[i].what, rc || !n ? "FAILED" : "ok", n, i < 2 && n > 16384u ? ", too long for vk_pass_module" : "");
        if (rc || !n || (i < 2 && n > 16384u)) { bad = 1; printf("%s\n", log); }
    }
    return bad;
}
"""

SHIM = r"""
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "VID/vk_skin_motion.h"
typedef uint32_t uint;
typedef float vec2 __attribute__((ext_vector_type(2)));
typedef float vec3 __attribute__((ext_vector_type(3)));
typedef float vec4 __attribute__((ext_vector_type(4)));
typedef uint32_t uvec3 __attribute__((ext_vector_type(3)));
typedef uint32_t uvec4 __attribute__((ext_vector_type(4)));
struct ivec2 { int x, y; ivec2(vec2 v) : x((int)v.x), y((int)v.y) {} };
static inline vec2 mk2(float x) { vec2 r; r.x = r.y = x; return r; }
static inline vec3 mk3(float x) { vec3 r; r.x = r.y = r.z = x; return r; }
static inline vec3 mk3(float x, float y, float z) { vec3 r; r.x = x; r.y = y; r.z = z; return r; }
static inline vec3 mk3(vec2 a, float z) { return mk3(a.x, a.y, z); }
static inline vec4 mk4(float x, float y, float z, float w) { vec4 r; r.x = x; r.y = y; r.z = z; r.w = w; return r; }
static inline vec4 mk4(vec3 v, float w) { return mk4(v.x, v.y, v.z, w); }
static inline vec4 mk4(vec2 v, float z, float w) { return mk4(v.x, v.y, z, w); }
static inline uint floatBitsToUint(float f) { uint u; memcpy(&u, &f, 4); return u; }
static inline vec3 uintBitsToFloat(uvec3 u) { vec3 f; for (int i = 0; i < 3; i++) { uint q = u[i]; float g; memcpy(&g, &q, 4); f[i] = g; } return f; }
static inline float uintBitsToFloat(uint u) { float g; memcpy(&g, &u, 4); return g; }
static inline float dot(vec3 a, vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline float dot(vec4 a, vec4 b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }
static inline float max(float a, float b) { return a > b ? a : b; }
static inline float clamp(float x, float a, float b) { return x < a ? a : x > b ? b : x; }
static inline vec2 clamp(vec2 x, vec2 a, vec2 b) { vec2 r; for (int i = 0; i < 2; i++) r[i] = clamp((float)x[i], (float)a[i], (float)b[i]); return r; }
static inline float fract(float x) { return x - floorf(x); }
struct mat4 { vec4 c[4]; };
static inline vec4 operator*(const mat4& m, vec4 v) { return m.c[0] * v.x + m.c[1] * v.y + m.c[2] * v.z + m.c[3] * v.w; }
struct sampler { float r; vec4 v; };
static sampler depthTex, ownTex;
struct texel { float r, w; vec4 xyzw; vec2 xy; operator vec4() const { return xyzw; } };
static inline texel texelFetch(const sampler& s, ivec2, int) { texel t; t.xyzw = s.v; t.r = s.v.x; t.w = s.v.w; t.xy = s.v.xy; return t; }
static vec4 sk_pal[4096], sk_vtx[4096]; static uvec4 sk_row[64];
static vec4 gl_FragCoord;
namespace pass {
struct { mat4 M; vec4 L0, L1, L2, Z; } pc;
static vec3 vP; static vec4 gl_Position; static int gl_InstanceIndex, gl_VertexIndex;
#define main vs_main
VS_TEXT
#undef main
static vec4 o; static bool dropped;
#define discard { dropped = true; return; }
#define main fs_main
FS_TEXT
#undef main
#undef discard
}
namespace cam {
struct { mat4 R; vec4 S, O, J, sz; } pc;
static vec4 o;
#define main fs_main
MV_TEXT
#undef main
}
INV_TEXT
"""
MAIN = r"""
static uint32_t s_rng = 11;
static double rnd(double lo, double hi) { s_rng = s_rng * 1664525u + 1013904223u; return lo + (hi - lo) * ((s_rng >> 8) / 16777216.0); }
static void rot(double m[12], double ax, double ay, double az, double a, const double t[3])
{
    const double l = sqrt(ax * ax + ay * ay + az * az), x = ax / l, y = ay / l, z = az / l, c = cos(a), s = sin(a), k = 1 - c;
    const double r[9] = { c + x*x*k, x*y*k - z*s, x*z*k + y*s, y*x*k + z*s, c + y*y*k, y*z*k - x*s, z*x*k - y*s, z*y*k + x*s, c + z*z*k };
    for (int i = 0; i < 3; i++) { for (int j = 0; j < 3; j++) m[4 * i + j] = r[3 * i + j]; m[4 * i + 3] = t[i]; }
}
static void rnd_rot(double m[12], double most, const double at[3], double by)
{
    double t[3]; for (int i = 0; i < 3; i++) t[i] = at[i] + rnd(-by, by);
    rot(m, rnd(-1, 1), rnd(-1, 1), rnd(0.1, 1), rnd(-most, most), t);
}
static void put(uint row, double m[12]) { for (int i = 0; i < 3; i++) { sk_pal[row + i] = mk4((float)m[4*i], (float)m[4*i+1], (float)m[4*i+2], (float)m[4*i+3]); for (int k = 0; k < 4; k++) m[4*i+k] = (float)m[4*i+k]; } }
static void apply(const double m[12], const double p[3], double o[3]) { for (int i = 0; i < 3; i++) o[i] = m[4*i]*p[0] + m[4*i+1]*p[1] + m[4*i+2]*p[2] + m[4*i+3]; }
/* rsx_draw_engine.c eng_camera_send: a rigid pose (rows X forward, Y, Z, place) to its 32 numbers */
static void camera(float d[32], const double M[4][3], double n, double f, double tx, double ty, const double jit[2])
{
    double V[4][4] = { { 0 } }, Pm[4][4] = { { 0 } };
    for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) V[r][c] = M[c][r];
    for (int c = 0; c < 3; c++) V[3][c] = -(M[3][0] * M[c][0] + M[3][1] * M[c][1] + M[3][2] * M[c][2]);
    V[3][3] = 1.0;
    Pm[1][0] = -1.0 / tx; Pm[2][1] = 1.0 / ty; Pm[0][2] = (f + n) / (f - n); Pm[3][2] = -2.0 * f * n / (f - n); Pm[0][3] = 1.0;
    memset(d, 0, 128);
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) { double a = 0; for (int k = 0; k < 4; k++) a += V[r][k] * Pm[k][c]; d[4 * r + c] = (float)a; }
    d[16] = 1.0f; d[17] = 1.0f; d[18] = 0.5f; d[19] = 0.5f; d[20] = 0.0007f; d[21] = -0.0004f;
    d[24] = (float)jit[0]; d[25] = (float)jit[1]; d[27] = (float)n; d[28] = (float)f; d[29] = (float)tx; d[30] = (float)ty;
}
/* a world point through a camera's 32 numbers: the pixel (jitter: 1 = as drawn), depth, distance */
static void project(const float d[32], const double p[3], double w, double h, int jit, double out[4])
{
    double c[4]; for (int k = 0; k < 4; k++) c[k] = p[0] * d[k] + p[1] * d[4 + k] + p[2] * d[8 + k] + d[12 + k];
    const double nx = c[0] / c[3] * d[16] + d[20] + jit * d[24], ny = c[1] / c[3] * d[17] + d[21] + jit * d[25];
    out[0] = 0.5 * w * (nx + 1); out[1] = 0.5 * h * (1 - ny); out[2] = c[2] / c[3] * d[18] + d[19]; out[3] = c[3];
}
static int bad; static double worst[5];
static void near_(int k, const char* what, double got, double want, double tol)
{
    const double e = fabs(got - want);
    if (e > worst[k]) worst[k] = e;
    if (!(e <= tol) && bad++ < 12) printf("[FAIL] %s: %g, not %g\n", what, got, want);
}
int main()
{
    enum { CUR = 0, PREV = 700, LCUR = 1400, LPREV = 2100, NB = 200 };
    static double pose[4][NB][12]; static const uint at[4] = { CUR, PREV, LCUR, LPREV };
    const double W = 1920, H = 1080;
    int seen = 0, still_n = 0;
    for (int run = 0; run < 4000; run++) {
        const double root[3] = { rnd(-200000, 200000), rnd(-3000, 20000), rnd(-200000, 200000) };
        const int still = run % 4 == 0, kind = run % 3;    /* kind: 0 one pose (every frame), 1 blended, 2 blended and moved */
        /* the cameras: 1.5 to 30 m away, looking at it */
        double M[2][4][3]; float cam_[2][32];
        const double dist = rnd(150, 3000), a0 = rnd(-3, 3), el = rnd(-0.4, 0.5);
        for (int q = 0; q < 2; q++) {
            const double a = a0 + q * rnd(-0.05, 0.05), e = el + q * rnd(-0.03, 0.03), y = rnd(-0.1, 0.1);
            const double X[3] = { cos(a + y) * cos(e), sin(e), sin(a + y) * cos(e) };
            const double up[3] = { 0, 1, 0 };
            double Y[3] = { X[1]*up[2] - X[2]*up[1], X[2]*up[0] - X[0]*up[2], X[0]*up[1] - X[1]*up[0] };
            const double l = sqrt(Y[0]*Y[0] + Y[1]*Y[1] + Y[2]*Y[2]); for (double& v : Y) v /= l;
            const double Z[3] = { Y[1]*X[2] - Y[2]*X[1], Y[2]*X[0] - Y[0]*X[2], Y[0]*X[1] - Y[1]*X[0] };
            for (int i = 0; i < 3; i++) { M[q][0][i] = X[i]; M[q][1][i] = Y[i]; M[q][2][i] = Z[i]; }
            M[q][3][0] = root[0] - cos(a) * cos(e) * dist + q * rnd(-20, 20); M[q][3][1] = root[1] - sin(e) * dist + q * rnd(-5, 5); M[q][3][2] = root[2] - sin(a) * cos(e) * dist + q * rnd(-20, 20);
            const double jit[2] = { rnd(-1, 1) / W, rnd(-1, 1) / H };
            camera(cam_[q], M[q], 10.0, 600000.0, 0.8, 0.45, jit);   /* [0] now, [1] a frame ago */
        }
        uint g[4]; for (int j = 0; j < 4; j++) g[j] = (uint)rnd(0, NB - 1) / 4u * 4u + (uint)j;
        for (int j = 0; j < 4; j++) for (int s = 0; s < 4; s++) {
            if (still && s) memcpy(pose[s][g[j]], pose[0][g[j]], sizeof pose[0][0]); else rnd_rot(pose[s][g[j]], 3, root, 60);
            put(at[s] + 3 * g[j], pose[s][g[j]]);
        }
        float t[2], mv[2][3];
        for (int q = 0; q < 2; q++) { t[q] = kind ? (float)rnd(0, 0.999) : 1.0f; for (int i = 0; i < 3; i++) mv[q][i] = kind == 2 ? (float)rnd(-80, 80) : 0.0f; }
        if (still) memcpy(mv[1], mv[0], sizeof mv[0]);
        const uint wa = (uint)rnd(1, 120), wb = (uint)rnd(0, 60), wc = (uint)rnd(0, 60), wt[4] = { 255 - wa - wb - wc, wa, wb, wc };
        const uint vid = (uint)rnd(0, 500), vb = 16;
        double p[3]; for (int i = 0; i < 3; i++) p[i] = (float)rnd(-30, 30);
        const uint b = vb + vid * 4, bw = wt[0] | wt[1] << 8 | wt[2] << 16 | wt[3] << 24;
        const uint16_t bn[4] = { (uint16_t)g[0], (uint16_t)g[1], (uint16_t)g[2], (uint16_t)g[3] };
        sk_vtx[b] = mk4((float)p[0], (float)p[1], (float)p[2], 1);
        vec4 r3 = mk4(0, 0, 0, 0); memcpy((char*)&r3 + 4, &bw, 4); memcpy((char*)&r3 + 8, bn, 8); sk_vtx[b + 3] = r3;
        const float org[3] = { (float)(root[0] + rnd(-300, 300)), (float)(root[1] + rnd(-300, 300)), (float)(root[2] + rnd(-300, 300)) };
        float rel[2][3]; for (int q = 0; q < 2; q++) for (int i = 0; i < 3; i++) rel[q][i] = org[i] - mv[q][i];
        /* the vertex in the world, now and a frame ago (the offset as a float place holds it: 0.01 cm steps 2 km out) */
        double want[2][3] = { { 0 } };
        for (int q = 0; q < 2; q++) for (int j = 0; j < 4; j++) {
            double c[3], l[3];
            apply(pose[2 * q][g[j]], p, c); apply(pose[2 * q + 1][g[j]], p, l);
            for (int i = 0; i < 3; i++) want[q][i] += wt[j] / 255.0 * ((kind ? l[i] + (c[i] - l[i]) * t[q] : c[i]) + ((double)org[i] - rel[q][i]));
        }
        uint row[16] = { CUR, vb, (uint)(kind ? PREV : CUR), kind ? 2u : 1u, 0, 0, 0, 0, LCUR, (uint)(kind ? LPREV : LCUR), 0, 0, 0, 0, 0, 0 };
        memcpy(&row[4], rel[0], 12); memcpy(&row[7], &t[0], 4); memcpy(&row[10], &t[1], 4); memcpy(&row[12], rel[1], 12); memcpy(&sk_row[8], row, sizeof row);
        float k[32];
        if (!vk_pmv_consts(cam_[0], cam_[1], org, W, H, k)) { bad++; printf("[FAIL] the constants\n"); continue; }
        memcpy(&pass::pc, k, 128);
        pass::gl_InstanceIndex = 8; pass::gl_VertexIndex = (int)vid;
        pass::vs_main();
        double now[4], nowu[4], was[4];
        project(cam_[0], want[0], W, H, 1, now); project(cam_[0], want[0], W, H, 0, nowu); project(cam_[1], want[1], W, H, 0, was);
        if (now[3] < 40 || was[3] < 40 || fabs(now[0]) > 4000 || fabs(now[1]) > 4000 || fabs(was[0]) > 4000 || fabs(was[1]) > 4000) continue;
        seen++;
        const vec4 gp = pass::gl_Position;
        near_(0, "x on the screen", 0.5 * W * (gp.x / gp.w + 1), now[0], 0.12);
        near_(0, "y on the screen", 0.5 * H * (gp.y / gp.w + 1), now[1], 0.12);
        near_(1, "depth", gp.z / gp.w, now[2], 1e-5);
        /* the fragment there */
        gl_FragCoord = mk4((float)(0.5 * W * (gp.x / gp.w + 1)), (float)(0.5 * H * (gp.y / gp.w + 1)), gp.z / gp.w, 1.0f / gp.w);
        depthTex.v = mk4((float)now[2], 0, 0, 0);
        pass::dropped = false; pass::fs_main();
        if (pass::dropped) { if (bad++ < 12) printf("[FAIL] a visible fragment was dropped (%g cm away)\n", now[3]); continue; }
        near_(2, "vector x", pass::o.x, was[0] - nowu[0], 0.25); near_(2, "vector y", pass::o.y, was[1] - nowu[1], 0.25);
        near_(3, "log2 of the distances", pass::o.z, log2(was[3] / now[3]), 1e-3);
        if (!(pass::o.w == 1.0f)) bad++;
        const vec4 mine = pass::o;
        /* something 3 cm + 1% in front of it; the sky */
        double e = now[3] * 0.99 - 3; const double n = 10, f = 600000;
        depthTex.v = mk4((float)(((f + n) - 2 * f * n / e) / (f - n) * 0.5 + 0.5), 0, 0, 0); pass::dropped = false; pass::fs_main();
        if (!pass::dropped && bad++ < 12) printf("[FAIL] a hidden fragment was kept\n");
        depthTex.v = mk4(1, 0, 0, 0); pass::dropped = false; pass::fs_main();
        if (!pass::dropped && bad++ < 12) printf("[FAIL] a fragment against the cleared depth was kept\n");
        if (still) {   /* the camera's own vector there (vk_upscale.inc vk_up_motion's constants) */
            double c[16], ic[16]; for (int i = 0; i < 16; i++) c[i] = cam_[0][i];
            if (vk_up_inv4(c, ic)) { bad++; continue; }
            float m[32]; memset(m, 0, sizeof m);
            for (int r = 0; r < 4; r++) for (int q = 0; q < 4; q++) { double a = 0; for (int j = 0; j < 4; j++) a += ic[r * 4 + j] * cam_[1][j * 4 + q]; m[r * 4 + q] = (float)a; }
            m[16] = cam_[0][16]; m[17] = -cam_[0][17]; m[18] = cam_[0][18]; m[19] = cam_[0][19];
            m[20] = cam_[0][20]; m[21] = -cam_[0][21]; m[22] = cam_[1][20]; m[23] = -cam_[1][21]; m[24] = cam_[0][24]; m[25] = -cam_[0][25];
            m[28] = (float)W; m[29] = (float)H; m[30] = (float)(1 / W); m[31] = (float)(1 / H);
            memcpy(&cam::pc, m, 128);
            depthTex.v = mk4((float)now[2], 0, 0, 0); cam::fs_main(); still_n++;
            near_(4, "standing still: the camera's vector x", mine.x, cam::o.x, 0.6); near_(4, "standing still: the camera's vector y", mine.y, cam::o.y, 0.6);
            /* and the reader takes the character's own when it is there */
            cam::pc.J.w = 0.25f; ownTex.v = mk4(3, -4, 0, 1); cam::fs_main(); if (!(cam::o.x == 3 && cam::o.y == -4)) { bad++; printf("[FAIL] kMvFS does not take the character's own\n"); }
            const vec4 q = cam::o; ownTex.v = mk4(3, -4, 0, 0); cam::fs_main(); if (cam::o.x == q.x) { bad++; printf("[FAIL] kMvFS takes what is not there\n"); }
        }
        if (run % 50 == 0) {   /* a pose that is not a number */
            sk_pal[LCUR + 3 * g[0]] = mk4(NAN, NAN, NAN, NAN); sk_pal[LCUR + 3 * g[0] + 2] = mk4(NAN, NAN, NAN, NAN);
            pass::vs_main(); depthTex.v = mk4((float)now[2], 0, 0, 0); pass::dropped = false; pass::fs_main();
            if (!pass::dropped && bad++ < 12) printf("[FAIL] NaN in the picture\n");
        }
    }
    printf("%d vertices (%d of someone standing still); largest difference: on the screen %.3f px, depth %.1e, vector %.3f px, log2 distance %.1e, "
           "against the camera's %.3f px; %d failed\n", seen, still_n, worst[0], worst[1], worst[2], worst[3], worst[4], bad);
    return bad != 0 || seen < 2000;
}
"""


def cstr(src, name):
    """the text of a C string constant (its literals joined, comments and VK_PMV_PC / VK_MV_PC left out)"""
    i = src.index("static const char %s[] =" % name)
    body = src[src.index("\n", i):src.index('"}\\n";', i) + 5]
    body = re.sub(r'/\*.*?\*/(?=\s*\n|\s*")', "", body, flags=re.S)
    return "".join(m.encode().decode("unicode_escape") for m in re.findall(r'"((?:[^"\\]|\\.)*)"', body))


def as_cpp(t):
    t = re.sub(r"(?m)^(#version|layout\().*$", "", t).replace("precise ", "")
    for n in "234":
        t = re.sub(r"\bvec%s\(" % n, "mk%s(" % n, t)
    return t


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(os.environ.get("TEMP", "."), "pc_skin_motion_test"))
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    motion, smaat = text("vk_motion.inc"), text("vk_smaat.inc")
    pc = re.search(r"#define VK_MV_PC \\\n.*\n", motion).group(0)
    with open(os.path.join(a.out, "readers.h"), "w") as f:
        f.write(pc + grab(motion, "static const char kMvFS[] =") + grab(smaat, "static const char kTaaFS[] ="))
    # 1. glslang
    tk = dw.TK
    gl = os.environ.get("PORT_GLSLANG") or os.path.join(os.path.normpath(os.path.join(tk, "..")), "deps", "glslang-install")
    src = os.path.join(a.out, "glsl.c")
    open(src, "w").write(GLSL_C)
    inc = ["-I" + os.path.join(tk, i) for i in dw.INC] + ["-I" + VID, "-I" + a.out, "-imsvc" + os.path.join(gl, "include")]
    base = ["/nologo", "/DWIN32", "/D_WINDOWS", "/O2", "/DNDEBUG", "-MD", "-w"]
    objs = []
    for s, extra in ((src, ["/std:c17"]), (os.path.join(VID, "rsx_shader_spirv.cpp"), ["-std:c++20", "/EHsc", "-DPS3RECOMP_HAVE_SPIRV_TRANSLATION"])):
        o = os.path.join(a.out, os.path.basename(s) + ".obj")
        p = subprocess.run([dw.CLANG] + base + extra + inc + ["/Fo" + o, "-c", "--", s], env=dw.ENV, capture_output=True, text=True)
        if p.returncode:
            sys.exit("compile failed: %s\n%s" % (s, (p.stdout + p.stderr)[-3000:]))
        objs.append(o)
    libs = [os.path.join(gl, "lib", n) for n in ("glslang.lib", "MachineIndependent.lib", "GenericCodeGen.lib", "OSDependent.lib", "SPIRV.lib",
                                                 "glslang-default-resource-limits.lib")]
    exe = os.path.join(a.out, "glsl.exe")
    p = subprocess.run([dw.LLD, "/nologo", "/OUT:" + exe] + objs + libs + ["kernel32.lib"], env=dw.ENV, capture_output=True, text=True)
    if p.returncode:
        sys.exit("link failed:\n" + (p.stdout + p.stderr)[-3000:])
    r = subprocess.run([exe], capture_output=True, text=True, timeout=120)
    print(r.stdout.strip())
    bad = r.returncode
    # 2. the numbers
    own = text("vk_skin_motion.h")
    up = text("vk_upscale.inc")
    i = up.index("static int vk_up_inv4(")
    cpp = SHIM.replace("VID/", VID.replace("\\", "/") + "/")
    for k, v in (("VS_TEXT", as_cpp(cstr(own, "kPmvVS"))), ("FS_TEXT", as_cpp(cstr(own, "kPmvFS"))), ("MV_TEXT", as_cpp(cstr(motion, "kMvFS"))),
                 ("INV_TEXT", up[i:up.index("\n}\n", i) + 3])):
        cpp = cpp.replace(k, v)
    src = os.path.join(a.out, "motion.cpp")
    open(src, "w").write(cpp + MAIN)
    exe = os.path.join(a.out, "motion.exe")
    c = subprocess.run([CLANGXX, "-O1", "-ffp-contract=off", "-w", src, "-o", exe], env=dw.ENV, capture_output=True, text=True)
    if c.returncode:
        sys.exit("the shaders as C++:\n" + (c.stdout + c.stderr)[-4000:])
    r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
    print(r.stdout.strip())
    sys.exit(bad or r.returncode)


if __name__ == "__main__":
    main()
