/* pc_trail_eval.h -- trails and streaks from their record (pc_arcs.h), ONE source for the GPU and the CPU like pc_arc_eval.h
 * (its rules hold here; its helpers are used). The includer supplies  vec4 F(uint i)  (a row of the fade picture's record
 * behind its header) with g_fade != 0 when there is one, and  fx_vert(vertex, position, colour, direction, corner).
 *
 * A piece's path and looks are functions of its age alone, so a drawn frame needs nothing from the frame before:
 *   trail    job 205's particle: p0 + v0 t + a t^2 / 2, drawn as the last `trail` seconds of that path
 *   streak   job 207's flat piece: it stays where it began, grows, fades and turns
 * Different from the jobs: a piece that is not born yet is not drawn (they drew it at a negative age), the colours between
 * two keys are not rounded to bytes. */

PC_ARC_SRC(
vec4 fx_bytes(uint c) { return vec4(float(c & 255u), float((c >> 8) & 255u), float((c >> 16) & 255u), float(c >> 24)) * (1.0f / 255.0f); }
float fx_curve(float t, vec4 k) { return k.x + t * k.y + t * t * k.z; }
float fx_part(float c, float depth, float sub, float mul) { return c * arc_01((depth - sub) * mul); }
float fx_veil(vec3 v) {
    vec4 fw = R(g_base + 5u);
    float depth = dot(v, vec3(fw.x, fw.y, fw.z));
    float a = 1.0f;
    if (g_fade != 0u) {
        vec4 p = F(0u) * v.x + F(1u) * v.y + F(2u) * v.z;
        float w = arc_inv(p.w);
        float x = min(max(p.x * w * 0.5f + 0.5f, 0.0078125f), 0.9921875f);
        float y = min(max(p.y * w * -0.5f + 0.5f, 0.01388889f), 0.9861111f);
        uint i = uint(y * 36.0f) * 64u + uint(x * 64.0f);
        vec4 c = fx_bytes(floatBitsToUint(F(6u + (i >> 2))[i & 3u]));
        vec4 s = F(3u);
        vec4 m = F(4u);
        float f = arc_01(fx_part(c.x, depth, s.x, m.x) + fx_part(c.y, depth, s.y, m.y) + fx_part(c.z, depth, s.z, m.z) + fx_part(c.w, depth, s.w, m.w));
        a = 1.0f - arc_01(fx_curve(f, F(5u)));
    }
    if ((floatBitsToUint(R(g_base).w) & 1u) != 0u) {
        vec4 m = R(g_base + 6u);
        a = a * (1.0f - arc_01(fx_curve(arc_01(depth * m.x + m.y) * m.z, R(g_base + 7u))));
    }
    return a;
}
float fx_far(float dist) {
    vec4 h = R(g_base + 4u);
    return arc_01((h.x - dist) * h.y);
}
)

PC_ARC_SRC(
void streak_run(uint idx) {
    vec4 h1 = R(g_base + 1u); vec4 h2 = R(g_base + 2u); vec4 h3 = R(g_base + 3u);
    uint at = g_base + 12u + idx * 3u;
    vec4 a = R(at); vec4 b = R(at + 1u); vec4 c = R(at + 2u);
    float age = float(int(floatBitsToUint(h1.w) - floatBitsToUint(a.w))) * (1.0f / 1440.0f);
    float t = arc_01(age * arc_inv(b.w));
    float size = max(min(fx_curve(t, h2), h3.w), h2.w);
    vec3 v = vec3(a.x, a.y, a.z) - vec3(h1.x, h1.y, h1.z);
    float strength = arc_01(fx_curve(t, h3)) * fx_far(sqrt(max(dot(v, v), 0.0f)));
    if (age < 0.0f || !(b.w > age)) strength = 0.0f;
    if (strength > 0.0f) strength = strength * fx_veil(v); else size = 0.0f;
    float turn = R(g_base + 4u).z * age + c.w;
    if ((floatBitsToUint(R(g_base).w) & 4u) == 0u) turn = max(min(turn, c.w + 0.9999f), c.w - 0.9999f);
    turn = abs(turn) < 1048576.0f ? turn - float(int(turn)) : 0.0f;
    for (uint k = 0u; k < 4u; k++)
        fx_vert(k, vec4(a.x, a.y, a.z, 1.0f), vec4(c.x * size, c.y * size, c.z * size, turn), vec4(b.x * size, b.y * size, b.z * size, strength), R(g_base + 8u + k));
}
)

PC_ARC_SRC(
vec4 trail_key(int k) { uint i = uint(k + 1); return fx_bytes(floatBitsToUint(R(g_base + 9u + (i >> 2))[i & 3u])); }
vec4 trail_colour(float f, uint flags, uint own) {
    if ((flags & 2u) != 0u) return trail_key(int(own));
    int last = int((flags >> 8) & 255u) - 1;
    float at = f * float(last + 1);
    int k0 = min(int(at), last);
    int k1 = min(at > float(int(at)) ? int(at) + 1 : int(at), last);
    vec4 c0 = trail_key(k0);
    return c0 + (trail_key(k1) - c0) * arc_01(at - float(k0));
}
void trail_run(uint idx) {
    vec4 h0 = R(g_base); vec4 h1 = R(g_base + 1u); vec4 h2 = R(g_base + 2u); vec4 h3 = R(g_base + 3u); vec4 h8 = R(g_base + 8u);
    uint at = g_base + 24u + idx * 2u;
    vec4 a = R(at); vec4 b = R(at + 1u);
    uint bits = floatBitsToUint(a.w);
    uint flags = floatBitsToUint(h0.w);
    uint steps = min(floatBitsToUint(h0.y), 255u);
    float age = -float(int(bits << 8) >> 8) * (1.0f / 1440.0f);
    float life = b.w;
    float trail = max(h2.w, 0.0f);
    bool seen = age >= 0.0f && life + trail > age;
    vec3 p0 = vec3(a.x, a.y, a.z); vec3 v0 = vec3(b.x, b.y, b.z); vec3 pull = vec3(h3.x, h3.y, h3.z);
    float from = max(age - trail, 0.0f);
    float end = max(min(age, life), from);
    float dt = (end - from) * 0.99999994f * arc_inv(float(steps));
    float per = arc_inv(trail);
    float old = arc_01(per * (age - from));
    float alpha = 0.0f;
    if (seen) {
        vec3 lo = p0; vec3 hi = p0;
        for (uint k = 0u; k <= steps; k++) {
            float t = from + float(k) * dt;
            vec3 p = p0 + v0 * t + pull * (t * t * 0.5f);
            float r = fx_curve(old - float(k) * dt * per, h2);
            if (k == 0u) { lo = p - vec3(r, r, r); hi = p + vec3(r, r, r); }
            lo = vec3(min(lo.x, p.x - r), min(lo.y, p.y - r), min(lo.z, p.z - r));
            hi = vec3(max(hi.x, p.x + r), max(hi.y, p.y + r), max(hi.z, p.z + r));
        }
        vec3 v = (lo + hi) * 0.5f - vec3(h1.x, h1.y, h1.z);
        alpha = fx_far(sqrt(max(dot(v, v), 0.0f)));
        if (alpha > 0.0f) alpha = alpha * fx_veil(v);
    }
    for (uint j = 0u; j < steps + 3u; j++) {
        uint k = min(max(j, 1u) - 1u, steps);
        float t = from + float(k) * dt;
        float f = arc_01(old - float(k) * dt * per);
        vec3 p = p0 + v0 * t + pull * (t * t * 0.5f);
        vec3 way = arc_unit(v0 + pull * t, vec3(1.0f, 0.0f, 0.0f));
        vec4 col = trail_colour(f, flags, bits >> 24);
        float size = (j == 0u || j == steps + 2u || alpha < 0.00392157f) ? 0.0f : fx_curve(f, h2);
        fx_vert(j * 2u, vec4(p.x, p.y, p.z, size), vec4(col.x, col.y, col.z, col.w * alpha), vec4(way.x, way.y, way.z, 1.0f - f), vec4(h8.x, 0.0f, 0.0f, 1.0f));
        fx_vert(j * 2u + 1u, vec4(p.x, p.y, p.z, size), vec4(col.x, col.y, col.z, col.w * alpha), vec4(way.x, way.y, way.z, 1.0f - f), vec4(h8.y, 0.0f, 0.0f, 1.0f));
    }
}
)
