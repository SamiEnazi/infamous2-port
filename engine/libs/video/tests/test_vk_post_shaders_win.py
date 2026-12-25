"""(post) The port's own effects / post passes (vulkan/rsx_vk_post_glsl.h) without a game or a GPU:
  1. every text through glslang, as the Vulkan backend compiles it;
  2. the same texts turned into C++ and run on made-up pictures next to the game's own pass sequences they replace:
     the blur pair, the depth of field's four steps, the glow source's three, the depth reduction and the upscale.

    python -I test_vk_post_shaders_win.py [--out <dir>]        (PORT_GLSLANG=<dir> in a worktree without deps/)
"""
import argparse, os, re, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_rsx_draw_delta_win as dw  # noqa: E402  (the compiler and its environment)

PASSES = ["ZDown", "LayerUp", "Bloom", "Blur", "Dof", "Rush"]

COMPILE = r"""
#include <cstdio>
#include <cstdlib>
#include "../rsx_shader_spirv.h"
#include "../vulkan/rsx_vk_passes_glsl.h"
#include "../vulkan/rsx_vk_post_glsl.h"
int post_compile(void)
{
    const char* const t[12] = { kVkPostZDownFS, kVkPostLayerUpFS, kVkPostBloomFS, kVkPostBlurFS, kVkPostDofFS, kVkPostAoHdFS, kVkPostAo1FS, kVkPostAo2FS,
                                kVkPostAoBlurHFS, kVkPostAoBlurVFS, kVkPostAoUpFS, kVkPostRushFS };
    const char* const n[12] = { "depth, smaller", "soft layer over the effects", "glow source", "glow blur", "depth of field source", "occlusion depth", "occlusion (12)",
                                "occlusion (24)", "occlusion blur h", "occlusion blur v", "occlusion, full size", "rushing by" };
    int bad = 0;
    for (int i = 0; i < 12; i++) {
        static u32 w[65536]; u32 c = 0; char log[4096] = "";
        const int r = rsx_glsl_to_spirv(t[i], RSX_SHADER_STAGE_FRAGMENT, w, 65536, &c, log, sizeof log);
        printf("%-28s %s, %u words\n", n[i], r ? "FAILED" : "ok", c);
        if (r) { printf("%s\n", log); bad++; }
    }
    return bad;
}
"""

SHIM = r"""
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>
int post_compile(void);
typedef float vec2 __attribute__((ext_vector_type(2)));
typedef float vec3 __attribute__((ext_vector_type(3)));
typedef float vec4 __attribute__((ext_vector_type(4)));
typedef int ivec2 __attribute__((ext_vector_type(2)));
static vec2 mk2(float a, float b) { vec2 r; r.x = a; r.y = b; return r; }
static vec2 mk2(float a) { return mk2(a, a); }
static vec2 mk2(ivec2 a) { return mk2((float)a.x, (float)a.y); }
static vec4 mk4(float a, float b, float c, float d) { vec4 r; r.x = a; r.y = b; r.z = c; r.w = d; return r; }
static vec4 mk4(float a) { return mk4(a, a, a, a); }
static vec4 mk4(vec3 a, float d) { return mk4(a.x, a.y, a.z, d); }
static ivec2 mki(int a, int b) { ivec2 r; r.x = a; r.y = b; return r; }
static ivec2 mki(int a) { return mki(a, a); }
static ivec2 mki(vec2 a) { return mki((int)a.x, (int)a.y); }
static vec2 floor(vec2 a) { return mk2(floorf(a.x), floorf(a.y)); }
static vec2 ceil(vec2 a) { return mk2(ceilf(a.x), ceilf(a.y)); }
static float min(float a, float b) { return a < b ? a : b; }
static float max(float a, float b) { return a > b ? a : b; }
static float clamp(float a, float l, float h) { return min(max(a, l), h); }
static ivec2 min(ivec2 a, ivec2 b) { return mki(std::min(a.x, b.x), std::min(a.y, b.y)); }
static ivec2 min(ivec2 a, int b) { return min(a, mki(b)); }
static ivec2 max(ivec2 a, ivec2 b) { return mki(std::max(a.x, b.x), std::max(a.y, b.y)); }
static ivec2 clamp(ivec2 a, ivec2 l, ivec2 h) { return min(max(a, l), h); }
static vec2 clamp(vec2 a, vec2 l, vec2 h) { return mk2(clamp(a.x, l.x, h.x), clamp(a.y, l.y, h.y)); }
static vec3 clamp(vec3 a, float l, float h) { a.x = clamp(a.x, l, h); a.y = clamp(a.y, l, h); a.z = clamp(a.z, l, h); return a; }
static vec4 clamp(vec4 a, float l, float h) { return mk4(clamp(a.x, l, h), clamp(a.y, l, h), clamp(a.z, l, h), clamp(a.w, l, h)); }
static float length(vec2 a) { return sqrtf(a.x * a.x + a.y * a.y); }
static vec2 mix(vec2 a, vec2 b, vec2 t) { return a + (b - a) * t; }
struct sampler2D { int w, h; std::vector<vec4> p; void make(int W, int H) { w = W; h = H; p.assign((size_t)W * H, mk4(0.f)); } vec4& at(int x, int y) { return p[(size_t)y * w + x]; } };
static int s_outside;
static vec4 texelFetch(sampler2D& s, ivec2 t, int) { if (t.x < 0 || t.y < 0 || t.x >= s.w || t.y >= s.h) { s_outside++; return mk4(0.f); } return s.at(t.x, t.y); }
static vec4 textureLod(sampler2D& s, vec2 u, float)
{
    const float x = u.x * s.w - 0.5f, y = u.y * s.h - 0.5f;
    const int a = (int)floorf(x), b = (int)floorf(y);
    const float fx = x - a, fy = y - b;
    auto g = [&](int i, int j) { return s.at(std::clamp(i, 0, s.w - 1), std::clamp(j, 0, s.h - 1)); };
    return (g(a, b) * (1 - fx) + g(a + 1, b) * fx) * (1 - fy) + (g(a, b + 1) * (1 - fx) + g(a + 1, b + 1) * fx) * fy;
}
static vec4 io[4], c[12], gl_FragCoord, o; static float gl_FragDepth;
static sampler2D t0, t1, t2;
"""

MAIN = r"""
static uint32_t s_rng = 7; static int bad;
static float rnd() { s_rng = s_rng * 1664525u + 1013904223u; return (float)(s_rng >> 8) / 16777216.0f; }
static float q8(float v) { return floorf(clamp(v, 0, 1) * 255.f + 0.5f) / 255.f; }
static vec4 q8(vec4 v) { return mk4(q8(v.x), q8(v.y), q8(v.z), q8(v.w)); }
static void sizes(int ow, int oh, int w0, int h0, int w1 = 1, int h1 = 1)
{
    io[0] = mk4(ow, oh, 1.f / ow, 1.f / oh);
    io[1] = mk4(w0, h0, 1.f / t0.w, 1.f / t0.h); io[2] = mk4(w1, h1, 1.f / std::max(t1.w, 1), 1.f / std::max(t1.h, 1));
}
template <class F> static void run(F f, int w, int h, sampler2D& out) { out.make(w, h); for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { gl_FragCoord = mk4(x + .5f, y + .5f, 0, 1); f(); out.at(x, y) = q8(o); } }
static void say(const char* what, double worst, double limit) { printf("%-58s worst %.5f (limit %.5f)%s\n", what, worst, limit, worst <= limit ? "" : "   [FAIL]"); if (!(worst <= limit)) bad++; }
static double diff(sampler2D& a, sampler2D& b, int from = 0, int to = 4)
{ double m = 0; for (size_t i = 0; i < a.p.size(); i++) for (int k = from; k < to; k++) m = std::max(m, (double)fabsf(a.p[i][k] - b.p[i][k])); return m; }
static double mean(sampler2D& a, int k) { double s = 0; for (auto& v : a.p) s += v[k]; return s / a.p.size(); }
/* a picture with soft shapes, thin bright lines and a little noise */
static void picture(sampler2D& s, int w, int h, int iw, int ih, float noise, int lines)
{
    s.make(iw, ih);
    for (int y = 0; y < ih; y++) for (int x = 0; x < iw; x++) {
        const float u = (x + .5f) / w, v = (y + .5f) / h;
        vec4 p = mk4(.4f + .3f * sinf(9 * u) * cosf(7 * v), .35f + .3f * sinf(5 * u + 2), .3f + .25f * cosf(11 * v), .5f + .4f * sinf(3 * u + 4 * v));
        if (lines && fabsf(u - .3f - .2f * v) < .0016f) p = mk4(1.f);
        s.at(x, y) = q8(clamp(p + (rnd() - .5f) * noise, 0, 1));
    }
}
static float bigger(float scale, float v) { return floorf(v * scale + .5f); }
int main()
{
    bad = post_compile();
    /* --- the blur pair: across into a second picture (8 bit), then down back into the first --- */
    static const float off[5] = { 4.f, 2.375f, .475f, -1.424f, -3.324f }, wt[5] = { .036f, .2f, .358f, .295f, .111f };
    for (int pass = 0; pass < 2; pass++) {
        const int w = pass ? 40 : 320, h = pass ? 22 : 180;
        sampler2D mid, want, got;
        picture(t0, w, h, w, h, .1f, 1);
        for (int i = 0; i < 5; i++) { c[i] = mk4(off[i] / w, 0, wt[i], 1); c[5 + i] = mk4(0, off[i] / h, wt[i] * 2, 1); }
        mid.make(w, h); want.make(w, h);
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { vec4 s = mk4(0.f); for (int i = 0; i < 5; i++) s += textureLod(t0, mk2((x + .5f) / w + c[i].x, (y + .5f) / h), 0) * c[i].z; mid.at(x, y) = q8(s); }
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { vec4 s = mk4(0.f); for (int i = 0; i < 5; i++) s += textureLod(mid, mk2((x + .5f) / w, (y + .5f) / h + c[5 + i].y), 0) * c[5 + i].z; want.at(x, y) = q8(s); }
        sizes(w, h, w, h);
        run(fs_Blur, w, h, got);
        say(pass ? "blur 40x22: one pass against across + down" : "blur 320x180: one pass against across + down", diff(got, want), 2.6 / 255);
    }
    /* --- the depth of field's source: mask, 1280x180 twice, 320x180 --- */
    for (int sc = 2; sc <= 3; sc++) {          /* 720p and 1080p pictures */
        const float k = sc * .5f;
        const int W = (int)bigger(k, 1280), H = (int)bigger(k, 720);
        sampler2D scene1, mask, strip, want, got;
        t1.make(W, H);
        s_rng = 7; picture(scene1, 1280, 720, 1280, 720, 0, 0);
        picture(t0, W, H, W, H, 0, 0);
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) t1.at(x, y) = mk4((y + .5f) / H < .37f + .1f * sinf(6.f * x / W) ? 1.f : .999f);
        mask.make(1280, 720); strip.make(1280, 180); want.make(320, 180);
        for (int y = 0; y < 720; y++) for (int x = 0; x < 1280; x++) mask.at(x, y) = mk4(t1.at((int)((x + .5f) * k), (int)((y + .5f) * k)).x < 1.f ? 1.f : 0.f);
        for (int y = 0; y < 180; y++) for (int x = 0; x < 1280; x++) { const vec2 u = mk2((x + .5f) / 1280, (y + .5f) / 180); vec4 p = textureLod(scene1, u, 0); p.w = textureLod(mask, u, 0).x; strip.at(x, y) = q8(p); }
        for (int y = 0; y < 180; y++) for (int x = 0; x < 320; x++) { vec4 s = mk4(0.f); for (int i = 0; i < 4; i++) s += .25f * textureLod(strip, mk2((x + .5f) / 320 + (i & 1 ? 1.f : -1.f) / 1280, (y + .5f) / 180 + (i & 2 ? 1.f : -1.f) / 720), 0); want.at(x, y) = q8(s); }
        sizes(320, 180, W, H, W, H);
        run(fs_Dof, 320, 180, got);
        say(sc == 2 ? "depth of field source 720p: colour" : "depth of field source 1080p: colour", diff(got, want, 0, 3), 2.0 / 255);
        say(sc == 2 ? "depth of field source 720p: the sky mask" : "depth of field source 1080p: the sky mask", diff(got, want, 3, 4), 2.0 / 255);
    }
    /* --- rushing by: 18 cm on in a picture that is one wall, 8 m away; the sky over it, his hand in the middle --- */
    for (int sc = 2; sc <= 3; sc++) {
        const float k = sc * .5f; const int W = (int)bigger(k, 1280), H = (int)bigger(k, 720);
        sampler2D got; char n[96];
        auto dep = [](float cm) { return cm > 1e6f ? 1.f : 1.000004f - 4.f * 1.000001f / cm; };
        s_rng = 7; picture(t0, W, H, W, H, 0.3f, 1); t1.make(W, H);
        auto hand = [&](int x, int y) { return fabsf((float)x / W - .3f) < .05f && y > H / 2; };
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) t1.at(x, y) = mk4(y < H / 4 ? 1.f : hand(x, y) ? dep(25) : dep(800));
        c[0] = mk4(0, 0, 18, 0); c[1] = mk4(1.03f, .58f, .016f, 4); c[2] = mk4(75, 0, 0, 0);
        sizes(W, H, W, H, W, H); run(fs_Rush, W, H, got);
        double sky = 0, mine = 0, mid = 0, edge = 0, wrong = 0; int m = 0, e = 0;
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            double q = 0; for (int j = 0; j < 4; j++) { q = std::max(q, (double)fabsf(got.at(x, y)[j] - t0.at(x, y)[j])); if (!(got.at(x, y)[j] >= 0 && got.at(x, y)[j] <= 1.0001f)) wrong++; }
            if (y < H / 4) sky = std::max(sky, q); else if (hand(x, y)) mine = std::max(mine, q);
            else if (hypotf(x - W * .5f, y - H * .5f) < H * .03f) { mid += q; m++; } else if (x < W / 20 || x > W - W / 20) { edge += q; e++; }
        }
        snprintf(n, sizeof n, "rushing by %dp: the sky and his hands stay", H); say(n, std::max(sky, mine), 0);
        snprintf(n, sizeof n, "rushing by %dp: what he goes to stays sharp", H); say(n, mid / m, 0.002);
        snprintf(n, sizeof n, "rushing by %dp: the walls beside him are soft", H); say(n, edge / e > 0.03 ? 0 : 1, 0);
        snprintf(n, sizeof n, "rushing by %dp: numbers out of 0 .. 1", H); say(n, wrong, 0);
        /* a flat colour stays that colour, whatever the depth says and however fast he is */
        for (auto& v : t0.p) v = q8(mk4(.3f, .6f, .1f, .5f));
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { const float a[6] = { 0, 1, 2, -1, NAN, dep(90) }; t1.at(x, y) = mk4(a[(x + 3 * y) % 6]); }
        c[0] = mk4(400, -900, 2000, 0); run(fs_Rush, W, H, got);
        snprintf(n, sizeof n, "rushing by %dp: a flat colour, mad depths", H); say(n, diff(got, t0), 1e-5);
        s_rng = 9; picture(t0, W, H, W, H, 0.3f, 0); c[0] = mk4(0, 0, 0, 1); run(fs_Rush, W, H, got);
        snprintf(n, sizeof n, "rushing by %dp: brought back as it was", H); say(n, diff(got, t0), 0);
    }
    /* --- the glow's source: copy into the display (x c1 + c0, x alpha), four point taps down, the effects over it --- */
    for (int lines = 0; lines < 2; lines++) for (int sc = 2; sc <= 3; sc++) {
        const float k = sc * .5f;
        const int W = (int)bigger(k, 1280), H = (int)bigger(k, 720), EW = (int)bigger(k, 1280), EH = (int)bigger(k, 720);
        sampler2D disp, src, e, want, got;
        picture(t0, W, H, W, H, 0, lines);
        picture(t1, EW, EH, EW, EH, 0, 0);
        c[0] = mk4(0.f); c[1] = mk4(1.f); c[2] = mk4(-.5f, 0, 0, 0); c[3] = mk4(0.f);
        disp.make(1280, 720); src.make(320, 180); e.make(512, 288); want.make(320, 180);
        auto box = [](sampler2D& s, float x0, float y0, float x1, float y1) { vec4 t = mk4(0.f); int n = 0; for (float y = y0 + .125f; y < y1; y += .25f) for (float x = x0 + .125f; x < x1; x += .25f) { t += s.at(std::min((int)x, s.w - 1), std::min((int)y, s.h - 1)); n++; } return t * (1.f / n); };
        for (int y = 0; y < 720; y++) for (int x = 0; x < 1280; x++) { vec4 p = box(t0, x * k, y * k, (x + 1) * k, (y + 1) * k); disp.at(x, y) = q8(p * p.w); }
        for (int y = 0; y < 180; y++) for (int x = 0; x < 320; x++) { vec4 s = mk4(0.f); for (int i = 0; i < 4; i++) s += .25f * disp.at(4 * x + 1 + (i & 1) * 2, 4 * y + 1 + (i & 2)); src.at(x, y) = q8(s); }
        for (int y = 0; y < 288; y++) for (int x = 0; x < 512; x++) e.at(x, y) = q8(box(t1, x * 2.5f * k, y * 2.5f * k, (x + 1) * 2.5f * k, (y + 1) * 2.5f * k));
        for (int y = 0; y < 180; y++) for (int x = 0; x < 320; x++) {
            const vec4 h = textureLod(e, mk2((x + .5f) / 320, (y + .5f) / 180), 0); vec4 r = src.at(x, y);
            for (int j = 0; j < 3; j++) r[j] = clamp(clamp((h[j] - .5f) * 2, 0, 1) + r[j] * (1 - clamp(h.w, 0, 1)), 0, 1);
            want.at(x, y) = q8(r);
        }
        sizes(320, 180, W, H, EW, EH);
        run(fs_Bloom, 320, 180, got);
        char n[80];
        if (!lines) { snprintf(n, sizeof n, "glow source %dp, soft picture", H); say(n, diff(got, want), 5.0 / 255); }
        double m = 0; for (int j = 0; j < 4; j++) m = std::max(m, fabs(mean(got, j) - mean(want, j)));
        snprintf(n, sizeof n, "glow source %dp, %s: mean brightness", H, lines ? "a thin bright line" : "soft picture"); say(n, m, 1.0 / 255);
    }
    /* --- depth: the farthest pixel under each texel; the checkerboard; a number that is none --- */
    for (int r = 0; r < 3; r++) {
        const int W = r == 1 ? 240 : 192, H = r == 1 ? 135 : 108, w = r == 0 ? 96 : 128, h = r == 0 ? 54 : 72;
        double worst = 0;
        t0.make(W + 7, H + 5);
        for (auto& v : t0.p) v = mk4(rnd());
        if (r == 2) t0.at(3, 3) = mk4(NAN);
        sizes(w, h, W, H); c[0] = mk4(0.f);
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            const float kx = (float)W / w, ky = (float)H / h; float hi = 0;
            for (int j = (int)floorf(y * ky + .01f); j < (y + 1) * ky - .01f; j++) for (int i = (int)floorf(x * kx + .01f); i < (x + 1) * kx - .01f; i++) if (i < W && j < H && t0.at(i, j).x > hi) hi = t0.at(i, j).x;
            gl_FragCoord = mk4(x + .5f, y + .5f, 0, 1); fs_ZDown();
            if (!(gl_FragDepth >= 0 && gl_FragDepth <= 1)) worst = 9;
            if (r != 2 || x > 4 || y > 4) worst = std::max(worst, (double)fabsf(gl_FragDepth - hi));
        }
        say(r == 0 ? "depth, half: the farthest" : r == 1 ? "depth, 15/8: the farthest" : "depth, 2/3, one value not a number", worst, 1e-6);
    }
    /* --- the upscale: a near object (left part) in front of smoke that lies behind it --- */
    {
        const int W = 192, H = 108, w = 96, h = 54;
        sampler2D full; full.make(W, H);
        auto is_near = [](int x, int y) { return x < 61 + (y % 7) || (x > 120 && x < 123); };     /* a ragged edge and a thin post */
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) full.at(x, y) = mk4(is_near(x, y) ? 1.00001f - 10.f / 300 : 1.00001f - 10.f / 3000);
        t0 = full; sizes(w, h, W, H); c[0] = mk4(0.f);
        sampler2D ld, lc; ld.make(w, h); lc.make(w, h);
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { gl_FragCoord = mk4(x + .5f, y + .5f, 0, 1); fs_ZDown(); ld.at(x, y) = mk4(gl_FragDepth);
            if (gl_FragDepth > 1.00001f - 10.f / 1000) lc.at(x, y) = mk4(.4f, .3f, .2f, .5f); }        /* the smoke, depth tested at the small size */
        t0 = lc; t1 = ld; t2 = full;
        sizes(W, H, w, h, w, h); c[0] = mk4(48.f);
        double on_near = 0, on_far = 0, thin = 0;
        for (int y = 2; y < H - 2; y++) for (int x = 2; x < W - 2; x++) {
            gl_FragCoord = mk4(x + .5f, y + .5f, 0, 1); fs_LayerUp();
            if (x > 118 && x < 125) { if (is_near(x, y)) thin = std::max(thin, (double)o.w); else on_far = std::max(on_far, (double)fabsf(o.w - .5f)); }
            else if (is_near(x, y)) { int in = 1; for (int d = -2; d <= 2; d++) in &= is_near(x + d < 0 ? 0 : x + d, y); if (in) on_near = std::max(on_near, (double)o.w); }
            else on_far = std::max(on_far, (double)fabsf(o.w - .5f));
        }
        say("upscale: smoke behind an object, on the object", on_near, .02);
        say("upscale: smoke behind an object, right beside it", on_far, .02);
        printf("%-58s %.3f of 0.500 (thinner than a texel: max depth cannot keep it)\n", "upscale: smoke over a two-pixel post in front of it", thin);
        /* flat depth: it must be the bilinear picture */
        for (auto& v : t1.p) v = mk4(.99f);
        for (auto& v : t2.p) v = mk4(.99f);
        picture(t0, w, h, w, h, 0, 0);
        double flat = 0;
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { gl_FragCoord = mk4(x + .5f, y + .5f, 0, 1); fs_LayerUp(); const vec4 b = textureLod(t0, mk2((x + .5f) / W, (y + .5f) / H), 0); for (int k = 0; k < 4; k++) flat = std::max(flat, (double)fabsf(o[k] - b[k])); }
        say("upscale: flat depth is the bilinear picture", flat, .002);
    }
    say("reads outside a picture", s_outside, 0);
    printf(bad ? "vk_post shaders: %d FAILED\n" : "vk_post shaders: every check passed\n", bad);
    return bad != 0;
}
"""


# the occlusion chains, full (the port's own today) and half: their common block in plain float math
AO_SHIM = r"""
typedef unsigned uint;
struct SsaoC { vec4 depth_ab, X4[3], Y4[3], Z4[3], M[3], C0, D0, E0, F0, blur, up; ivec2 dimsxy; vec4 lfx, res; } sc_;
static vec2 rs_() { return mk2(sc_.res.x, sc_.res.y); }
static vec3 roundEven(vec3 a) { a.x = nearbyintf(a.x); a.y = nearbyintf(a.y); a.z = nearbyintf(a.z); return a; }
static ivec2 textureSize(sampler2D& s, int) { return mki(s.w, s.h); }
static float ssao_z24(float d) { return clamp(d, 0, 1) * 16777215.0f; }
static float ssao_lin(float z, float A, float B) { return 1.0f / (z / 16777215.0f * A + B); }
#define rs rs_()
#define cX(k) sc_.X4[(k) >> 2][(k) & 3]
#define cY(k) sc_.Y4[(k) >> 2][(k) & 3]
#define cZ(k) sc_.Z4[(k) >> 2][(k) & 3]
#define exp2 exp2f
"""
AO_MAIN = r"""
#undef rs
static float hash(int x, int y) { unsigned h = x * 374761393u + y * 668265263u; h = (h ^ h >> 13) * 1274126177u; return (h >> 8) / 16777216.f; }
/* a street: ground, a wall, boxes, posts a pixel or two wide, sky */
static void ao_scene(int W, int H, sampler2D& z, sampler2D& nrm, float scale)
{
    z.make(W, H); nrm.make(W, H);
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        const float u = ((x + .5f) / W * 2 - 1) * 1.7778f, v = 1 - (y + .5f) / H * 2;
        float d = 4000.f; vec3 n; n.x = 0; n.y = 0; n.z = -1;
        const float g = v < -.02f ? 150.f / -v : 1e9f;                          /* the ground, 150 below the eye */
        if (g < d) { d = g; n.x = 0; n.y = 1; n.z = 0; }
        if (1400.f < d && v < .5f && u > -1.2f) { d = 1400.f; n.x = 0; n.y = 0; n.z = -1; }
        for (int i = 0; i < 9; i++) {
            const float cx = -1.3f + .33f * i, w = .05f + .02f * (i % 3), bd = 350.f + 90.f * ((i * 5) % 7), top = -150.f / bd + (60.f + 25.f * (i % 4)) / bd;
            if (fabsf(u - cx) < w && v < top && v > -150.f / bd && bd < d) { d = bd; n.x = 0; n.y = 0; n.z = -1; }
        }
        for (int i = 0; i < 12; i++) { const float cx = -1.6f + .29f * i; if (fabsf(u - cx) < .0035f && v < .3f && v > -150.f / 500.f && 500.f < d) { d = 500.f; n.x = 0; n.y = 0; n.z = -1; } }
        z.at(x, y) = mk4((1.f / d - sc_.depth_ab.y) / sc_.depth_ab.x);
        nrm.at(x, y) = mk4(q8(n.x * .5f + .5f), q8(n.y * .5f + .5f), q8(n.z * .5f + .5f), 1);
    }
}
static void r8(sampler2D& s) { for (auto& v : s.p) v = q8(v); }
template <class F> static void ao_run(F f, int w, int h, sampler2D& out, sampler2D& a, sampler2D& b, sampler2D& c_, int eight)
{   /* depth is kept whole (R32F), the rest is 8 bit */
    t0 = a; t1 = b; t2 = c_; sampler2D r; r.make(w, h);
    for (int i = 0; i < h; i++) for (int j = 0; j < w; j++) { gl_FragCoord = mk4(j + .5f, i + .5f, 0, 1); f(); r.at(j, i) = o; }
    if (eight) r8(r);
    out = r;
}
static void ao_err(const char* what, sampler2D& a, sampler2D& b, double lim_rms, double lim99)
{
    std::vector<float> e; double s = 0;
    for (size_t i = 0; i < a.p.size(); i++) { const float d = fabsf(a.p[i].x - b.p[i].x); e.push_back(d); s += d * d; }
    std::sort(e.begin(), e.end());
    const double rms = sqrt(s / e.size()), p99 = e[e.size() * 99 / 100];
    const int ok = rms <= lim_rms && p99 <= lim99;
    printf("%-58s rms %.4f, 99%% under %.4f, worst %.4f; mean %.4f / %.4f%s\n", what, rms, p99, e.back(), mean(a, 0), mean(b, 0), ok ? "" : "   [FAIL]");
    if (!ok) bad++;
}
static void ao_test(int W, int H, float s)
{
    sampler2D z, n, hd, x, y, full12, full24, half12, half24, none; none.make(1, 1);
    memset((void*)&sc_, 0, sizeof sc_);
    const float N = 10.f, F = 20000.f;
    sc_.depth_ab = mk4(1.f / F - 1.f / N, 1.f / N, 0, 0);
    float sum = 0;
    for (int k = 0; k < 12; k++) {              /* 12 places in the unit disc and the half sphere's height over each */
        const float a = k * 2.39996f, r = sqrtf((k + .5f) / 12.f);
        sc_.X4[k >> 2][k & 3] = r * cosf(a); sc_.Y4[k >> 2][k & 3] = r * sinf(a); sc_.Z4[k >> 2][k & 3] = sqrtf(1 - r * r); sum += 2 * sqrtf(1 - r * r);
    }
    const float R = 30.f, fx = 640 / 1.7778f / 2 * (W / s / 1280.f), fy = 360 / 2 * (H / s / 720.f);    /* the pattern's radius, at the game's half size */
    sc_.D0 = mk4(sum * R, R * fx, R * fy, R);
    sc_.M[0] = mk4(R * fx, 0, 0, 0); sc_.M[1] = mk4(0, -R * fy, 0, 0); sc_.M[2] = mk4(0, 0, R, 0);
    sc_.E0 = mk4(1 / (3 * R), 1, 40, 3000); sc_.F0 = mk4(1.25f, -.1f, 0, 0); sc_.blur = mk4(20, 0, 0, 0);
    sc_.dimsxy = mki((int)(W / s + .5f), (int)(H / s + .5f)); sc_.lfx = mk4(1, 0, 0, 0); sc_.res = mk4(s, s, 0, 0);
    ao_scene(W, H, z, n, s);
    const int w = (W + 1) / 2, h = (H + 1) / 2;
    s_outside = 0;
    for (int q = 1; q <= 2; q++) {
        sampler2D& f = q == 1 ? full12 : full24; sampler2D& g = q == 1 ? half12 : half24;
        ao_run(fs_LfxHd, W, H, hd, z, none, none, 0);
        if (q == 1) ao_run(fs_LfxAo1, W, H, x, hd, n, none, 1); else ao_run(fs_LfxAo2, W, H, x, hd, n, none, 1);
        ao_run(fs_LfxBlurH, W, H, y, x, hd, none, 1); ao_run(fs_LfxBlurV, W, H, f, y, hd, none, 1);
        ao_run(fs_PostAoHd, w, h, hd, z, none, none, 0);
        if (q == 1) ao_run(fs_PostAo1, w, h, x, hd, n, none, 1); else ao_run(fs_PostAo2, w, h, x, hd, n, none, 1);
        ao_run(fs_PostAoBlurH, w, h, y, x, hd, none, 1); ao_run(fs_PostAoBlurV, w, h, x, y, hd, none, 1);
        ao_run(fs_PostAoUp, W, H, g, x, hd, z, 1);
    }
    char t[96];
    sprintf(t, "occlusion %dx%d, 12 samples against 24 (both today's)", W, H); ao_err(t, full12, full24, 1, 1);
    sprintf(t, "occlusion %dx%d, half size against full, 24 samples", W, H); ao_err(t, half24, full24, AO_RMS, AO_P99);
    sprintf(t, "occlusion %dx%d, half size against full, 12 samples", W, H); ao_err(t, half12, full12, AO_RMS, AO_P99);
    say("occlusion: reads outside a picture", s_outside, 0);
    int nan_ = 0; for (auto& v : half24.p) nan_ += !(v.x >= 0 && v.x <= 1);
    say("occlusion: values that are none", nan_, 0);
    if (getenv("AO_PGM")) { const char* nm[2] = { "ao_full.pgm", "ao_half.pgm" }; sampler2D* q[2] = { &full24, &half24 };
        for (int i = 0; i < 2; i++) { FILE* f = fopen(nm[i], "wb"); fprintf(f, "P5 %d %d 255\n", W, H); for (auto& v : q[i]->p) fputc((int)(v.x * 255), f); fclose(f); } }
}
"""


def ao_to_cpp(passes, post):
    """The occlusion shaders' own text: the macros expanded by hand, the common block left to AO_SHIM."""
    out = []
    def text(src):
        return "".join(eval('"' + q + '"') for q in re.findall(r'"((?:[^"\\]|\\.)*)"', re.sub(r"/\*.*?\*/", "", src, flags=re.S)))
    def macro(hdr, name):
        m = re.search(r"#define %s(?:\(\w+\))?(.*?[^\\])\n(?!.*\\\n\Z)" % name, hdr, re.S)
        return m.group(1)
    def body_of(hdr, name):
        return re.search(r"static const char %s\[\] = (.*?);\n(?=static|#|/\*|\n|$)" % name, hdr, re.S).group(1)
    ao_f, blur_f = macro(passes, "VK_LFX_AO"), macro(passes, "VK_LFX_BLUR")
    ao_h, blur_h = macro(post, "VK_POST_AO"), macro(post, "VK_POST_AO_BLUR")
    src = [("LfxHd", text(body_of(passes, "kVkLfxHdFS"))), ("LfxBlurFn", text(blur_f))]
    for n in (1, 2):
        src.append(("LfxAo%d" % n, text(ao_f.replace("#SETS", '"%d"' % n))))
        src.append(("PostAo%d" % n, text(ao_h.replace("#SETS", '"%d"' % n))))
    src += [("LfxBlurH", text(body_of(passes, "kVkLfxBlurHFS"))), ("LfxBlurV", text(body_of(passes, "kVkLfxBlurVFS"))),
            ("PostAoHd", text(body_of(post, "kVkPostAoHdFS"))), ("PostAoBlurH", text(blur_h.replace(" DIR ", ' "ivec2(1, 0)" '))),
            ("PostAoBlurV", text(blur_h.replace(" DIR ", ' "ivec2(0, 1)" '))), ("PostAoUp", text(body_of(post, "kVkPostAoUpFS")))]
    for n, b in src:
        vec4out = "out vec4 o" in b
        b = re.sub(r"layout\([^)]*\)[^;]*;\n", "", b)
        b = re.sub(r"(const float bayer4\[16\] = )float\[16\]\((.*?)\);", r"static \1{\2};", b)
        b = b.replace("bayer4", "bayer4_" + n).replace("void main()", "static void fs_%s()" % n).replace("float lfx_blur(", "static float lfx_blur(")
        b = b.replace("vec2(c.dims.xy)", "mk2(sc_.dimsxy)").replace("c.", "sc_.") if "c.dims.xy" in b else re.sub(r"(?<![\w.])c\.", "sc_.", b)
        b = re.sub(r"(?<![\w.])(\d+\.\d*(?:e-?\d+)?|\d+e-?\d+)(?![\w.])", r"\1f", b)
        b = re.sub(r"\bivec2\(", "mki(", b); b = re.sub(r"\bvec2\(", "mk2(", b); b = re.sub(r"\bvec4\(", "mk4(", b); b = re.sub(r"\babs\(", "fabsf(", b)
        b = re.sub(r"\bcos\(", "cosf(", b); b = re.sub(r"\bsin\(", "sinf(", b)
        if not vec4out:
            b = re.sub(r"(?m)^(void|static void fs_\w+\(\) \{ |\s+)o = (.*?);", r"\1o = mk4(\2);", b)
        out.append(b)
    return "".join(out)


def glsl_to_cpp(hdr):
    out = []
    for n in PASSES:
        m = re.search(r"kVkPost%sFS\[\] =(.*?)\"\}\\n\";" % n, hdr, re.S)
        body = "".join(eval('"' + s + '"') for s in re.findall(r'"((?:[^"\\]|\\.)*)"', re.sub(r"/\*.*?\*/", "", m.group(1), flags=re.S)))
        body = body.replace("void main()", "static void fs_%s()" % n) + "}\n"
        body = re.sub(r"(?<![\w.])(\d+\.\d*(?:e-?\d+)?|\d+e-?\d+)(?![\w.])", r"\1f", body)
        body = re.sub(r"\bivec2\(", "mki(", body)
        body = re.sub(r"\bvec2\(", "mk2(", body)
        body = re.sub(r"\bvec4\(", "mk4(", body)
        body = re.sub(r"\babs\(", "fabsf(", body)
        out.append(body)
    return "".join(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(os.environ.get("TEMP", "."), "rsx_vk_post_test"))
    a = ap.parse_args()
    a.out = os.path.abspath(a.out)
    os.makedirs(a.out, exist_ok=True)
    tk = dw.TK
    gl = os.environ.get("PORT_GLSLANG") or os.path.join(os.path.normpath(os.path.join(tk, "..")), "deps", "glslang-install")
    hdr = open(os.path.join(tk, "libs", "video", "vulkan", "rsx_vk_post_glsl.h"), encoding="utf-8").read()
    passes = open(os.path.join(tk, "libs", "video", "vulkan", "rsx_vk_passes_glsl.h"), encoding="utf-8").read()
    comp, cpu = os.path.join(a.out, "post_compile.cpp"), os.path.join(a.out, "post_cpu.cpp")
    vd = os.path.join(tk, "libs", "video").replace("\\", "/")
    open(comp, "w", encoding="utf-8").write(COMPILE.replace('"../', '"%s/' % vd))
    open(cpu, "w", encoding="utf-8").write(SHIM.replace("#include <vector>", "#include <vector>\n#include <cstring>\n#include <cstdlib>") + glsl_to_cpp(hdr) + AO_SHIM + ao_to_cpp(passes, hdr) +
                                             MAIN.replace("int main()\n", AO_MAIN.replace("AO_RMS", "0.012").replace("AO_P99", "0.06") + "int main()\n").replace("bad = post_compile();", "bad = post_compile();\n    ao_test(960, 540, .75f); ao_test(641, 361, .5f);"))
    inc = ["-I" + os.path.join(tk, i) for i in dw.INC] + ["-imsvc" + os.path.join(gl, "include")]
    base = ["/nologo", "/DWIN32", "/D_WINDOWS", "/O2", "/DNDEBUG", "-MD", "-w", "/Z7", "-std:c++20", "/EHsc", "/DNOMINMAX"]
    objs = []
    for src, extra in ((comp, []), (cpu, []), (os.path.join(tk, r"libs\video\rsx_shader_spirv.cpp"), ["-DPS3RECOMP_HAVE_SPIRV_TRANSLATION"])):
        ob = os.path.join(a.out, os.path.basename(src) + ".obj")
        p = subprocess.run([dw.CLANG] + base + extra + inc + ["/Fo" + ob, "-c", "--", src], env=dw.ENV, capture_output=True, text=True)
        if p.returncode:
            sys.exit("compile failed: %s\n%s" % (src, (p.stdout + p.stderr)[-5000:]))
        objs.append(ob)
    libs = [os.path.join(gl, "lib", n) for n in ("glslang.lib", "MachineIndependent.lib", "GenericCodeGen.lib",
                                                 "OSDependent.lib", "SPIRV.lib", "glslang-default-resource-limits.lib")]
    exe = os.path.join(a.out, "test_vk_post_shaders.exe")
    p = subprocess.run([dw.LLD, "/nologo", "/DEBUG", "/OUT:" + exe] + objs + libs + ["kernel32.lib"], env=dw.ENV, capture_output=True, text=True)
    if p.returncode:
        sys.exit("link failed:\n" + (p.stdout + p.stderr)[-3000:])
    p = subprocess.run([exe], capture_output=True, text=True, timeout=300)
    print((p.stdout + p.stderr)[-20000:])
    sys.exit(p.returncode)


if __name__ == "__main__":
    main()
