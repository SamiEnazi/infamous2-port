"""(pc/skin) The skinning part of the pose twin (vk_skin_inst_hlsl.h, pose = 1) run on the CPU and checked with numbers:
no game, no GPU. The HLSL text itself is turned into C++ (clang's vector type has HLSL's swizzles) and compared with
skinning written out in double precision:
  way 1 (one pose) = way 0 (a palette of the draw's own) = skinning; way 2 (two poses) = the blend of the two skinned
  positions; the point two bones share at a joint stays one point; world positions 30 km from the origin.

    python -I test_pc_skin_shader_win.py [--out <dir>]        (PORT_GLSLANG=<dir> in a worktree without deps/)
"""
import argparse, os, re, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_rsx_draw_delta_win as dw  # noqa: E402  (the compiler and its environment)
CLANG = os.path.join(os.path.dirname(dw.CLANG), "clang++.exe")

SHIM = r"""
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
typedef uint32_t uint;
typedef float float3 __attribute__((ext_vector_type(3)));
typedef float float4 __attribute__((ext_vector_type(4)));
typedef uint32_t uint4 __attribute__((ext_vector_type(4)));
static inline float4 mk4(float x, float y, float z, float w) { float4 r; r.x = x; r.y = y; r.z = z; r.w = w; return r; }
static inline float3 mk3(float x, float y, float z) { float3 r; r.x = x; r.y = y; r.z = z; return r; }
static inline uint asuint(float f) { uint u; memcpy(&u, &f, 4); return u; }
static inline float4 asfloat(uint4 u) { float4 f; memcpy(&f, &u, 16); return f; }
static inline float dot(float3 a, float3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline float3 cross(float3 a, float3 b) { return mk3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
static inline float rsqrt(float x) { return 1.0f / sqrtf(x); }
static inline float max(float a, float b) { return a > b ? a : b; }
static float4 sk_pal[4096], sk_vtx[4096]; static uint4 sk_row[64];
struct VSInput { uint sk_iid, sk_vid; };
static void twin(VSInput input, float4* v)
{
"""
MAIN = r"""
}
static uint32_t s_rng = 7;
static double rnd(double lo, double hi) { s_rng = s_rng * 1664525u + 1013904223u; return lo + (hi - lo) * ((s_rng >> 8) / 16777216.0); }
static void rot(double m[12], double ax, double ay, double az, double a, const double t[3])
{
    const double l = sqrt(ax * ax + ay * ay + az * az), x = ax / l, y = ay / l, z = az / l, c = cos(a), s = sin(a), k = 1 - c;
    const double r[9] = { c + x*x*k, x*y*k - z*s, x*z*k + y*s, y*x*k + z*s, c + y*y*k, y*z*k - x*s, z*x*k - y*s, z*y*k + x*s, c + z*z*k };
    for (int i = 0; i < 3; i++) { for (int j = 0; j < 3; j++) m[4 * i + j] = r[3 * i + j]; m[4 * i + 3] = t[i]; }
}
static void put(uint row, const double m[12]) { for (int i = 0; i < 3; i++) sk_pal[row + i] = mk4((float)m[4*i], (float)m[4*i+1], (float)m[4*i+2], (float)m[4*i+3]); }
static void apply(const double m[12], const double p[3], double o[3]) { for (int i = 0; i < 3; i++) o[i] = m[4*i]*p[0] + m[4*i+1]*p[1] + m[4*i+2]*p[2] + m[4*i+3]; }
static double worst[4]; static int bad;
static void near_(int k, const char* what, const float4& got, const double want[3], double tol)
{
    for (int i = 0; i < 3; i++) {
        const double d = fabs((double)got[i] - want[i]);
        if (d > worst[k]) worst[k] = d;
        if (!(d <= tol)) { if (bad++ < 10) printf("[FAIL] %s: %g, not %g\n", what, (double)got[i], want[i]); }
    }
}
int main()
{
    const uint CUR = 0, PREV = 1000, LOCAL = 2000, NB = 200;
    static double C[200][12], P[200][12];
    float4 v[16];
    for (int run = 0; run < 2000; run++) {
        const double org[3] = { rnd(-300000, 300000), rnd(-5000, 5000), rnd(-300000, 300000) };
        const float forg[3] = { (float)org[0], (float)org[1], (float)org[2] };
        const double w = run % 10 == 0 ? 0.0 : run % 10 == 1 ? 1.0 : rnd(0, 1);
        const float fw = (float)w;
        /* four bones of the character, their numbers anywhere in the pose */
        uint g[4]; for (int j = 0; j < 4; j++) g[j] = (uint)rnd(0, NB - 1) / 4u * 4u + (uint)j;
        for (int j = 0; j < 4; j++) {
            double t[3]; for (int i = 0; i < 3; i++) t[i] = forg[i] + rnd(-2000, 2000);
            const double ax = rnd(-1, 1), ay = rnd(-1, 1), az = rnd(0.1, 1), a = rnd(-3, 3);
            rot(P[g[j]], ax, ay, az, a, t);
            for (int i = 0; i < 3; i++) t[i] += rnd(-20, 20);
            rot(C[g[j]], ax, ay, az, a + rnd(-0.5, 0.5), t);
        }
        const int joint = run % 3 == 0;   /* bones 0 and 1 share a point: make bone 1 pass through it in both poses */
        double sh0[3] = { rnd(-40, 40), rnd(-40, 40), rnd(-40, 40) };
        if (joint) for (int q = 0; q < 2; q++) {
            double (*M)[12] = q ? C : P; double a[3], b[3];
            apply(M[g[0]], sh0, a); apply(M[g[1]], sh0, b);
            for (int i = 0; i < 3; i++) M[g[1]][4 * i + 3] += a[i] - b[i];
        }
        for (int j = 0; j < 4; j++) {
            put(CUR + 3 * g[j], C[g[j]]); put(PREV + 3 * g[j], P[g[j]]);
            double L[12]; memcpy(L, C[g[j]], sizeof L); for (int i = 0; i < 3; i++) L[4 * i + 3] = (double)((float)L[4 * i + 3] - forg[i]);
            put(LOCAL + 3 * j, L);
        }
        uint wt[4] = { (uint)rnd(1, 120), (uint)rnd(0, 60), (uint)rnd(0, 60), 0 }; wt[0] = 255 - wt[1] - wt[2];
        if (joint) { wt[0] = (uint)rnd(0, 255); wt[1] = 255 - wt[0]; wt[2] = 0; }
        const uint vid = (uint)rnd(0, 500), vb = 16;
        double pos[3]; for (int i = 0; i < 3; i++) pos[i] = joint ? sh0[i] : rnd(-60, 60);
        double n[3] = { rnd(-1, 1), rnd(-1, 1), rnd(0.2, 1) }; { const double l = sqrt(n[0]*n[0] + n[1]*n[1] + n[2]*n[2]); for (double& q : n) q /= l; }
        const uint b = vb + vid * 4;
        sk_vtx[b] = mk4((float)pos[0], (float)pos[1], (float)pos[2], 1);
        sk_vtx[b + 1] = mk4((float)n[0], (float)n[1], (float)n[2], 0);
        sk_vtx[b + 2] = sk_vtx[b + 1];
        const uint bi = 0u | 1u << 8 | 2u << 16 | 3u << 24, bw = wt[0] | wt[1] << 8 | wt[2] << 16 | wt[3] << 24;
        const uint16_t bn[4] = { (uint16_t)g[0], (uint16_t)g[1], (uint16_t)g[2], (uint16_t)g[3] };
        float4 r3; memcpy(&r3, &bi, 4); memcpy((char*)&r3 + 4, &bw, 4); memcpy((char*)&r3 + 8, bn, 8);
        sk_vtx[b + 3] = r3;
        const uint rows[3][4] = { { LOCAL, vb, 0, 0 }, { CUR, vb, CUR, 1 }, { CUR, vb, PREV, 2 } };
        double wantC[3] = { 0, 0, 0 }, wantB[3] = { 0, 0, 0 };
        for (int j = 0; j < 4; j++) {
            double pc[3], pp[3]; apply(C[g[j]], pos, pc); apply(P[g[j]], pos, pp);
            for (int i = 0; i < 3; i++) { wantC[i] += wt[j] / 255.0 * (pc[i] - forg[i]); wantB[i] += wt[j] / 255.0 * (pp[i] + (pc[i] - pp[i]) * fw - forg[i]); }
        }
        for (int way = 0; way < 3; way++) {
            uint4 q; memcpy(&q, rows[way], 16); sk_row[8] = q;
            uint ow[4]; memcpy(ow, forg, 12); memcpy(&ow[3], &fw, 4); memcpy(&q, ow, 16); sk_row[9] = q;
            VSInput in = { 8, vid };
            twin(in, v);
            near_(way, way == 2 ? "two poses" : way ? "one pose" : "its own palette", v[0], way == 2 ? wantB : wantC, 0.06);
            for (int s = 1; s <= SN; s++) if (!(fabsf(dot(v[s].xyz, v[s].xyz) - 1.0f) < 1e-3f)) { if (bad++ < 10) printf("[FAIL] a normal of length^2 %g\n", (double)dot(v[s].xyz, v[s].xyz)); }
        }
        if (joint) {   /* all of bone 0 against all of bone 1: the same point, blended */
            float4 one[2];
            for (int k = 0; k < 2; k++) {
                const uint only = k ? 255u << 8 : 255u; memcpy((char*)&r3 + 4, &only, 4); sk_vtx[b + 3] = r3;
                VSInput in = { 8, vid }; twin(in, v); one[k] = v[0];
            }
            const double w1[3] = { one[1].x, one[1].y, one[1].z };
            near_(3, "the joint is open", one[0], w1, 0.1);
        }
    }
    printf("largest difference (cm): its own palette %.4f, one pose %.4f, two poses %.4f, a joint's two bones %.4f; %d failed\n", worst[0], worst[1], worst[2], worst[3], bad);
    return bad != 0;
}
"""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(os.environ.get("TEMP", "."), "rsx_vk_bindless_test"))
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    pre = os.path.join(a.out, "twin")
    p = subprocess.run([sys.executable, "-I", os.path.join(HERE, "test_vk_bindless_win.py"), "--out", a.out],
                       env=dict(os.environ, SK_TWIN_OUT=pre), capture_output=True, text=True)
    if p.returncode:
        sys.exit("test_vk_bindless failed:\n" + p.stdout[-2000:] + p.stderr[-2000:])
    bad = 0
    for i, streams in enumerate((0, 0, 2)):
        t = open("%s%d.hlsl" % (pre, i)).read()   # (streams: whose length is checked; twin 1 does not renormalise)
        body = t[t.index("      uint4 sk_io = "):t.index("    float4 r[32];")]
        body = body[:body.rstrip().rindex("}")]          # the block's own closing brace
        body = body.replace("[unroll] ", "").replace("precise ", "")
        body = re.sub(r"\bfloat4\(", "mk4(", body)
        body = re.sub(r"\bfloat3\(", "mk3(", body)
        src = os.path.join(a.out, "skin%d.cpp" % i)
        open(src, "w").write(SHIM + body + MAIN)
        exe = os.path.join(a.out, "skin%d.exe" % i)
        c = subprocess.run([CLANG, "-O1", "-ffp-contract=off", "-w", "-DSN=%d" % streams, src, "-o", exe], env=dw.ENV, capture_output=True, text=True)
        if c.returncode:
            sys.exit("twin %d as C++:\n%s" % (i, (c.stdout + c.stderr)[-3000:]))
        r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
        print("twin %d: %s" % (i, r.stdout.strip()))
        bad |= r.returncode
    sys.exit(bad)


if __name__ == "__main__":
    main()
