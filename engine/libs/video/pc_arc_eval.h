/* pc_arc_eval.h -- the maths of an arc, ONE source for the GPU and the CPU (pc_arcs.h: the record).
 *
 * PC_ARC_SRC(...) is set by the includer: GLSL text (vulkan/rsx_vk_arcs_glsl.h) or C++ (pc_arcs.cpp, inside a struct with
 * GLSL's vector types). So: only what both languages read the same way -- no swizzles, no out parameters, no directives,
 * floats with an f. The includer supplies  vec4 R(uint row)  (a row of the record), arc_walk() (arc_walk_make or a copy
 * kept from before) and arc_put() (a joint's two vertices).
 *
 * What it computes is job 217's (native_jobs/job217.c): 0x6740 the zigzag, 0x5E58 the path, 0x46D0 the ribbon. Changed:
 *  - the random numbers come from a hash of (seed, counter) instead of a generator run from the start: any joint of any arc
 *    can be made on its own, on any thread
 *  - the jitter is a function of the game's 1/30 s tick, where the original rolled it once per run of the job
 *  - a branch finds its start by making its parent's joint again, so arcs and branches need no order between them */

PC_ARC_SRC(
uint arc_hash(uint a, uint b) {
    uint h = a + b * 0x9E3779B9u;
    h = (h ^ (h >> 16)) * 0x85EBCA6Bu;
    h = (h ^ (h >> 13)) * 0xC2B2AE35u;
    return h ^ (h >> 16);
}
float arc_rnd(uint seed, uint k) { return float(arc_hash(seed, k) >> 8) * (1.0f / 16777216.0f); }
uint arc_jseed(uint seed, uint tick) { return arc_hash(seed ^ 0x5BD1E995u, tick); }
float arc_01(float x) { return min(max(x, 0.0f), 1.0f); }
float arc_inv(float x) { return abs(x) > 1e-20f ? 1.0f / x : 0.0f; }
vec3 arc_unit(vec3 v, vec3 other) {
    float d = dot(v, v);
    return d > 1e-30f ? v * inversesqrt(d) : other;
}
vec3 arc_square(vec3 v) {
    float ax = abs(v.x); float ay = abs(v.y); float az = abs(v.z);
    vec3 o = vec3(0.0f, v.z, -v.y);
    if (ax > ay) { if (ay > az) o = vec3(v.y, -v.x, 0.0f); else o = vec3(v.z, 0.0f, -v.x); }
    else if (ax > az) o = vec3(v.y, -v.x, 0.0f);
    return arc_unit(cross(v, o), vec3(0.0f, 0.0f, 1.0f));
}
vec3 arc_near(vec3 a, vec3 b, float c) {
    float d = dot(a, b);
    float t = arc_01((c - d) / max(1.0f - d, 1e-4f));
    return arc_unit(a + (b - a) * t, b);
}
float arc_walk_make(uint seed, uint n, bool whole, float cone, float lo, float span) {
    vec3 sum = vec3(0.0f, 0.0f, 0.0f);
    vec3 prev = vec3(1.0f, 0.0f, 0.0f);
    g_pos[0] = sum;
    for (uint i = 0u; i < n; i++) {
        float left = 1.0f / float(n - i);
        vec3 st = whole ? vec3((100.0f - sum.x) * left, -sum.y * left, -sum.z * left) : vec3(100.0f / float(n), 0.0f, 0.0f);
        float len2 = dot(st, st);
        float len = len2 > 1e-30f ? sqrt(len2) : 0.0f;
        vec3 d = vec3(arc_rnd(seed, i * 4u) + 1e-4f, arc_rnd(seed, i * 4u + 1u) * 2.0f - 1.0f, arc_rnd(seed, i * 4u + 2u) * 2.0f - 1.0f);
        d = arc_near(arc_unit(d, prev), arc_unit(st, prev), cone);
        prev = arc_near(d, prev, cone);
        sum = sum + prev * (len * (lo + span * arc_rnd(seed, i * 4u + 3u)));
        g_pos[i + 1u] = sum;
    }
    return sum.x;
}
)

PC_ARC_SRC(
vec3 arc_along(vec3 p0, vec3 span, vec3 d0, vec3 d1, float t) {
    float u = 1.0f - t;
    return p0 + span * (t * t * (3.0f * u + t)) + d0 * (t * u * u) - d1 * (t * t * u);
}
vec3 arc_slope(vec3 span, vec3 d0, vec3 d1, float t) {
    float t2 = t * t;
    return span * ((t - t2) * 6.0f) + d0 * (1.0f - 4.0f * t + 3.0f * t2) + d1 * (3.0f * t2 - 2.0f * t);
}
vec4 arc_colour(uint k) {
    uint c = floatBitsToUint(R(g_base + 6u + (k >> 2))[k & 3u]);
    return vec4(float(c & 255u), float((c >> 8) & 255u), float((c >> 16) & 255u), float(c >> 24)) * (1.0f / 255.0f);
}
vec3 arc_ribbon(uint at, vec3 p0, uint stop, bool put) {
    vec4 h0 = R(g_base); vec4 h1 = R(g_base + 1u); vec4 h2 = R(g_base + 2u); vec4 h3 = R(g_base + 3u); vec4 h4 = R(g_base + 4u);
    vec4 a0 = R(at); vec4 a1 = R(at + 1u); vec4 a2 = R(at + 2u); vec4 a3 = R(at + 3u); vec4 a4 = R(at + 4u);
    uint seed = floatBitsToUint(a0.w);
    uint bits = floatBitsToUint(a1.w);
    uint n = min(bits & 255u, 21u);
    bool whole = (bits & 256u) != 0u;
    vec3 p1 = vec3(a1.x, a1.y, a1.z);
    vec3 d0 = vec3(a2.x, a2.y, a2.z);
    vec3 d1 = vec3(a3.x, a3.y, a3.z);
    vec3 span = p1 - p0;
    float total = arc_walk(seed, n, whole, h1.w, h2.x, h2.y);
    float per = arc_inv(total);
    vec3 dir = arc_unit(span, vec3(1.0f, 0.0f, 0.0f));
    float length_ = sqrt(max(dot(span, span), 0.0f));
    if (whole) {
        dir = arc_unit(d0, dir);
        vec3 last = p0;
        float s = 0.0f;
        g_tab[0] = 0.0f;
        for (uint i = 1u; i < 32u; i++) {
            vec3 q = arc_along(p0, span, d0, d1, float(i) * (1.0f / 31.0f));
            vec3 e = q - last;
            s += sqrt(max(dot(e, e), 0.0f));
            g_tab[i] = s;
            last = q;
        }
        length_ = s;
    }
    vec3 up = arc_square(dir);
    vec3 side = cross(up, dir);
    float tmul = h4.z > 0.0f ? arc_inv(total * h4.z) * length_ : per;
    uint jseed = arc_jseed(seed, floatBitsToUint(h0.w));
    uint ncol = uint(h4.w);
    float zig = length_ * 0.01f;
    uint seen = 0u;
    vec3 pt = p0;
    for (uint i = 0u; i <= stop; i++) {
        vec3 w = g_pos[i];
        float t = arc_01(w.x * tmul);
        float u = arc_01(w.x * per);
        float env = min(u * h3.y + h3.z, 1.0f) * zig;
        if (whole) env = env * min(u * h3.w + h4.x, 1.0f);
        if (whole) {
            float d = u * length_;
            while (seen > 0u && g_tab[seen] > d) seen--;
            while (seen < 30u && d > g_tab[seen + 1u]) seen++;
            float s = (arc_inv(g_tab[seen + 1u] - g_tab[seen]) * (d - g_tab[seen]) + float(seen)) * (1.0f / 31.0f);
            pt = arc_along(p0, span, d0, d1, s);
            dir = arc_unit(arc_slope(span, d0, d1, s), dir);
            side = arc_unit(cross(up, dir), vec3(0.0f, 1.0f, 0.0f));
            up = cross(dir, side);
            g_param = s;
        } else pt = p0 + span * u;
        pt = pt + (side * w.y + up * w.z) * env;
        if (put || i == stop) {
            float jit = h2.z + u * h2.w + u * u * h3.x;
            pt = pt + vec3(arc_rnd(jseed, i * 3u) * 2.0f - 1.0f, arc_rnd(jseed, i * 3u + 1u) * 2.0f - 1.0f, arc_rnd(jseed, i * 3u + 2u) * 2.0f - 1.0f) * jit;
        }
        if (put) {
            float hw = (whole ? h1.x + t * h1.y + t * t * h1.z : 1.0f - t) * a2.w;
            float from = (1.0f - a4.z) * t + a4.z;
            vec4 col = arc_colour((bits >> 9) & 7u);
            if (ncol > 0u) {
                float g = from * float(ncol);
                uint k0 = min(uint(g), ncol - 1u);
                uint k1 = min(uint(ceil(g)), ncol - 1u);
                vec4 c0 = arc_colour(k0);
                col = c0 + (arc_colour(k1) - c0) * arc_01(g - float(k0));
            }
            float a = col.w * a3.w;
            arc_put(i, vec4(pt.x, pt.y, pt.z, hw), vec4(dir.x, dir.y, dir.z, h4.y * (1.0f - a4.z) * u + a4.y), vec4(col.x * a, col.y * a, col.z * a, a4.x * a));
        }
    }
    return pt;
}
void arc_run(uint base, uint idx) {
    g_base = base;
    uint at = base + 8u + idx * 5u;
    vec4 a0 = R(at);
    uint bits = floatBitsToUint(R(at + 1u).w);
    vec3 p0 = vec3(a0.x, a0.y, a0.z);
    if ((bits & 256u) == 0u) {
        uint pat = base + 8u + (bits >> 20) * 5u;
        vec4 q = R(pat);
        p0 = arc_ribbon(pat, vec3(q.x, q.y, q.z), min((bits >> 12) & 255u, 21u), false);
    }
    arc_ribbon(at, p0, min(bits & 255u, 21u), true);
}
)
