/* pc_fp_fx_eval.h -- the light of the current on Cole's hands, a pixel at a time: the same text is the shader's (vulkan/pc_guns_fx_glsl.h) and, for a look
 * at it without the game, C. Only floats, so that it is both. What comes back is heat: 0 nothing, 0.5 the tint, above 1 white. */
FPX_SRC(
float fp_h(float n) { return fract(sin(n * 12.9898 + 4.137) * 43758.5453); }
float fp_n1(float x, float s) { float i = floor(x); return mix(fp_h(i + s * 17.0), fp_h(i + 1.0 + s * 17.0), x - i); }
float fp_jag(float x, float s) { return (fp_n1(x, s) - 0.5) * 1.1 + (fp_n1(x * 2.37 + 3.1, s + 1.0) - 0.5) * 0.62 + (fp_n1(x * 5.3 + 1.7, s + 2.0) - 0.5) * 0.36; }
float fp_line(float d, float r) { float a = r / (r + d); return a * a; }
)
FPX_SRC(
/* a ribbon with a strand in it, and hairs that leave it and come back. x: cm along, v: -1 .. 1 across, w: cm half across, px: cm of a point of the picture, hair 0 .. 1 */
float fp_live(float x, float v, float w, float px, float s, float t, float hair) {
    float win = max(1.0 - v * v, 0.0); win = win * win;
    float o = 0.42 * fp_jag(x * 0.85, s) + 0.10 * fp_jag(x * 2.6 - t * 9.0, s + 5.0);
    float r = max(0.026, 0.55 * px);
    float beads = 0.55 + 0.95 * fp_n1(x * 0.9 - t * 17.0, s + 7.0);
    float h = 2.1 * beads * fp_line(abs(v - o) * w, r) * min(1.0, 0.055 / r);
    float o1 = 0.86 * fp_jag(x * 0.62 + 11.0, s + 9.0); float g1 = smoothstep(0.42, 0.78, fp_n1(x * 0.55 - t * 4.0, s + 13.0));
    float o2 = o + 0.60 * fp_jag(x * 1.35 + 5.0, s + 15.0); float g2 = smoothstep(0.50, 0.85, fp_n1(x * 0.8 + t * 5.0, s + 19.0));
    float q = max(0.011, 0.42 * px);
    h += hair * min(1.0, 0.032 / q) * (0.95 * g1 * fp_line(abs(v - o1) * w, q) + 0.80 * g2 * fp_line(abs(v - o2) * w, q));
    h += 0.13 * exp(-(v - o) * (v - o) * 5.0);
    return h * win;
}
)
FPX_SRC(
float fp_h3(float x, float y, float z) { return fract(sin(x * 12.9898 + y * 78.233 + z * 37.719) * 43758.5453); }
float fp_n3(float x, float y, float z) {
    float i = floor(x); float j = floor(y); float k = floor(z); float a = x - i; float b = y - j; float c = z - k;
    a = a * a * (3.0 - 2.0 * a); b = b * b * (3.0 - 2.0 * b); c = c * c * (3.0 - 2.0 * c);
    return mix(mix(mix(fp_h3(i, j, k), fp_h3(i + 1.0, j, k), a), mix(fp_h3(i, j + 1.0, k), fp_h3(i + 1.0, j + 1.0, k), a), b),
               mix(mix(fp_h3(i, j, k + 1.0), fp_h3(i + 1.0, j, k + 1.0), a), mix(fp_h3(i, j + 1.0, k + 1.0), fp_h3(i + 1.0, j + 1.0, k + 1.0), a), b), c);
}
float fp_ridge(float n, float p) { return pow(max(1.0 - abs(2.0 * n - 1.0), 0.0), p); }
/* strands on a ball that turns and boils */
float fp_skin(float x, float y, float z, float t, float turn) {
    float ca = cos(turn); float sa = sin(turn); float x1 = ca * x + sa * z; float z1 = ca * z - sa * x;
    float cb = 0.86; float sb = 0.51; float y1 = cb * y - sb * z1; z1 = cb * z1 + sb * y;
    float wx = fp_n3(x1 * 1.7 + 3.0, y1 * 1.7, z1 * 1.7 + t * 0.9) - 0.5; float wy = fp_n3(x1 * 1.7, y1 * 1.7 + 9.0, z1 * 1.7 - t * 0.8) - 0.5;
    float a = fp_n3((x1 + wx * 1.1) * 2.1, (y1 + wy * 1.1) * 2.1, z1 * 2.1 + t * 1.3);
    float b = fp_n3((x1 + wy * 0.7) * 5.2 + 4.0, (y1 + wx * 0.7) * 5.2, z1 * 5.2 - t * 2.4);
    return 1.25 * fp_ridge(a, 13.0) + 0.55 * fp_ridge(b, 9.0) * (0.25 + 0.75 * a);
}
)
FPX_SRC(
/* the ball: x, y in its own radius (the picture of it goes to 2) */
float fp_ball(float x, float y, float t, float wild) {
    float r0 = sqrt(x * x + y * y); float ix = x / max(r0, 0.001); float iy = y / max(r0, 0.001);
    float edge = fp_n3(ix * 1.6 + 2.0, iy * 1.6, t * 1.9) - 0.5 + 0.5 * (fp_n3(ix * 4.0, iy * 4.0 + 6.0, t * 3.7) - 0.5);
    float k = 1.0 + (0.10 + 0.13 * wild) * edge; x = x * k; y = y * k;      /* no circle: it heaves */
    float rr = x * x + y * y; float r = sqrt(rr); float h = 0.0;
    float hum = 0.9 + 0.1 * sin(t * 39.0) + 0.12 * wild * sin(t * 61.0);
    if (r < 1.0) {
        float z = sqrt(1.0 - rr);
        h = fp_skin(x, y, z, t, t * 1.5) * (0.65 + 0.35 * z) + 0.40 * fp_skin(x, y, -z, t + 7.0, t * 1.5);
        h += 0.95 * hum * exp(-rr * (8.0 - 2.5 * wild)) + 0.06 + 0.30 * pow(1.0 - z, 2.0) * clamp(0.35 + 2.0 * edge, 0.0, 1.0);
    }
    float d = max(r - 1.0, 0.0);
    float arm = fp_ridge(fp_n3(ix * 1.9 + 5.0, iy * 1.9 + d * 1.1, t * 3.1), 16.0) + 0.5 * fp_ridge(fp_n3(ix * 4.3, iy * 4.3 - d * 2.0, t * 5.0 + 3.0), 12.0);
    float out_ = (0.12 + 0.55 * clamp(0.3 + 2.0 * edge, 0.0, 1.0)) * exp(-d * 9.0) + (0.55 + 0.9 * wild) * arm * exp(-d * (4.6 - 1.8 * wild));
    h += out_ * smoothstep(0.90, 1.02, r);
    return h * (1.0 - smoothstep(1.55, 1.98, r));
}
/* the current under his skin: a along the arm, b across it, both in the mark's own radius; it runs towards the fingers */
float fp_vein(float a, float b, float t, float s) {
    float w = fp_n3(a * 2.2 + s, b * 2.2, 1.5) - 0.5;
    float v = fp_ridge(fp_n3(a * 0.95 + s, b * 4.6 + w * 2.6, 3.0 + s), 17.0) + 0.5 * fp_ridge(fp_n3(a * 1.9, b * 8.5 + w * 3.4 + s, 7.0), 13.0);
    float p = 0.5 + 0.5 * sin(6.2831853 * (a * 0.62 - t * 1.35 + 0.5 * w)); p = p * p * p;
    return v * (0.18 + 1.6 * p);
}
float fp_flesh(float a, float b, float t, float s) {
    float w = fp_n3(a * 2.2 + s, b * 2.2, 1.5) - 0.5; float p = 0.5 + 0.5 * sin(6.2831853 * (a * 0.62 - t * 1.35 + 0.5 * w));
    return fp_ridge(fp_n3(a * 0.95 + s, b * 4.6 + w * 2.6, 3.0 + s), 3.0) * (0.10 + 0.55 * p * p);
}
)
