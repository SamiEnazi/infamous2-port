/* [smaat] PS3RECOMP_AA=smaat: SMAA plus four sub-pixel camera positions over
 * four frames and a reprojected resolve -- after Jimenez et al. 2012, "SMAA:
 * Enhanced Subpixel Morphological Antialiasing" (their T2x, with the four
 * positions of 4x MSAA and an exponential history instead of two frames).
 * Included at the end of vk_postfx.c; the backend's side (jitter, camera, the
 * composite) is in vk_upscale.inc, "[smaat]".
 *
 * Why not MSAA here: the game is a deferred renderer, every display-size target
 * of it needs a multisampled twin (vk_msaa.inc). This draws nothing twice: one
 * sample per pixel a frame, at another place in the pixel each frame.
 *
 * Order: SMAA first, on the frame as the game drew it, then the resolve. The
 * game has no motion vectors for what moves by itself, so the history is often
 * refused (people, Cole, particles, whatever has just come into view): what is
 * shown there is then an SMAA frame, never a bare one. The other way round
 * SMAA blurs edges the history has already smoothed. PS3RECOMP_SMAAT_ORDER=1
 * runs the other order (a test switch).
 *
 * The resolve, per pixel (kTaaFS):
 *   - the nearest of the 3x3 depths gives the motion, so an edge moves with
 *     the thing in front; motion = the depth through the two cameras;
 *   - the history (RGBA16F: colour, log2 of the distance) is read there with a
 *     Catmull-Rom filter, which keeps it from going soft while the camera moves;
 *   - refused where its distances match neither the near nor the far side of
 *     the 3x3 here (something came into view). Near OR far: a wire thinner
 *     than a pixel is in one frame's samples and not in the next's, and must
 *     not count as a change;
 *   - clipped to the mean and deviation of the 3x3 colours (YCoCg), but only
 *     where its brightness is also outside what this place showed in the last
 *     few frames (a second history, RGBA8: the darkest and the brightest of the
 *     3x3, fading to this frame's). A wire thinner than a pixel is dashes in
 *     each frame, at other places with each jitter: clipped to one frame's
 *     colours it stays dashes, with the range of the last four it fills in.
 *     Not while the view moves, and not where a character is or was a frame ago
 *     within a pixel: what its edge leaves in the history would be kept as
 *     well, one thin outline a frame behind everyone who walks;
 *   - characters drawn from their poses (pc_skin.h): their own motion
 *     (vk_skin_motion.h), limb by limb;
 *   - the other characters (stencil bit 7): two guesses, "stands in the world" and
 *     "stands on the screen" (Cole, whom the camera follows); the one whose
 *     history looks like this frame wins; then a shorter history;
 *   - the particle layer (smoke, fire, lightning): this frame, by how much the
 *     layer CHANGED here since the last one (its strength is kept beside the
 *     range). By its alpha alone, as the upscalers' mask does it, everything
 *     behind the city's standing haze would lose its history;
 *   - where this frame is what is shown, it is read back at the pixel's centre
 *     (the jitter taken out), or it would tremble.
 * Colours are the composite's: 8 bit, after the game's tone mapping -- so a
 * lamp cannot outweigh its neighbours, and the history's 16 bits let a small
 * weight still move it.
 *
 * Test switches: PS3RECOMP_SMAAT_K=<name>=<v>,... (kTaaKnob), PS3RECOMP_SMAAT_GLSL
 * =<file> (the resolve's shader from a file), PS3RECOMP_SMAAT_DEBUG=<n>,
 * PS3RECOMP_SMAAT_SEQ (consecutive frames as files), PS3RECOMP_POSTFX_PROF=1
 * (GPU times every 5 s). */
#define TAA_SETS 8u        /* a frame's descriptor sets: more than the frames in flight can hold */
enum { TK_ALPHA, TK_GSTILL, TK_GMOVE, TK_KEEP, TK_CHR, TK_FX, TK_ZTOL, TK_BOX, TK_SHARP, TK_AMOVE, TK_COUNT };
static const struct { const char* name; float def; } kTaaKnob[TK_COUNT] = {
    [TK_ALPHA]  = { "alpha", 0.10f },   /* this frame's weight in the history */
    [TK_GSTILL] = { "gstill", 1.5f },   /* the clip box in deviations, camera still */
    [TK_GMOVE]  = { "gmove", 1.0f },    /* ... moving */
    [TK_KEEP]   = { "keep", 1.0f },     /* inside the last frames' range: how much of the history the clip leaves alone */
    [TK_SHARP]  = { "sharp", 1.0f },    /* the shown picture only, never the history: what reading last frame between its pixels
                                         * softens, while the view moves (a quarter of this while it stands still) */
    [TK_AMOVE]  = { "amove", 0.2f },   /* "alpha" while the view moves */
    [TK_BOX]    = { "box", 0.8f },      /* how much of that range is left a frame later */
    [TK_CHR]    = { "chr", 0.25f },     /* this frame's weight on characters */
    [TK_FX]     = { "fx", 5.0f },       /* ... where the particle layer changes, x the change, at most 0.9 */
    [TK_ZTOL]   = { "ztol", 0.08f },    /* distances as the same, in log2 */
};
typedef struct { float a[3][4], sz[4], zc[4], k[4], k2[4]; uint32_t f[4]; } taa_pc;   /* 128 bytes */

static const char kTaaFS[] =
    "#version 450\n"
    "layout(push_constant) uniform PC { vec4 a0, a1, a2; vec4 sz; vec4 zc; vec4 k; vec4 k2; uvec4 f; } pc;\n"
    "layout(set = 0, binding = 0) uniform sampler2D curTex;\n"
    "layout(set = 0, binding = 1) uniform sampler2D depthTex;\n"
    "layout(set = 0, binding = 2) uniform usampler2D stTex;\n"
    "layout(set = 0, binding = 3) uniform sampler2D fxTex;\n"
    "layout(set = 0, binding = 4) uniform sampler2D histTex;\n"
    "layout(location = 0) out vec4 oHist;\n"
    "layout(location = 1) out vec4 oCol;\n"
    "layout(location = 2) out vec4 oBox;\n"
    "layout(set = 0, binding = 5) uniform sampler2D boxTex;\n"
    "layout(set = 0, binding = 6) uniform sampler2D ownTex;\n"   /* (pc/skin) */
    "vec3 toY(vec3 c) { return vec3(dot(c, vec3(0.25, 0.5, 0.25)), 0.5 * (c.r - c.b), dot(c, vec3(-0.25, 0.5, -0.25))); }\n"
    "vec3 toRGB(vec3 y) { float t = y.x - y.z; return vec3(t + y.y, y.x + y.z, t - y.y); }\n"
    "float dist(float d) { return log2(pc.zc.x / max(pc.zc.y - d, 1e-9)); }\n"
    /* Catmull-Rom, 5 bilinear reads (the four corners' small weights dropped) */
    "vec3 histCR(vec2 pos) {\n"
    "    vec2 c = floor(pos - 0.5) + 0.5, f = pos - c;\n"
    "    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f);\n"
    "    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);\n"
    "    vec2 w12 = w1 + w2, t0 = (c - 1.0) * pc.sz.zw, t3 = (c + 2.0) * pc.sz.zw, t12 = (c + w2 / w12) * pc.sz.zw;\n"
    "    vec4 r = vec4(textureLod(histTex, vec2(t12.x, t0.y), 0.0).rgb, 1.0) * (w12.x * w0.y)\n"
    "           + vec4(textureLod(histTex, vec2(t0.x, t12.y), 0.0).rgb, 1.0) * (w0.x * w12.y)\n"
    "           + vec4(textureLod(histTex, t12, 0.0).rgb, 1.0) * (w12.x * w12.y)\n"
    "           + vec4(textureLod(histTex, vec2(t3.x, t12.y), 0.0).rgb, 1.0) * (w3.x * w12.y)\n"
    "           + vec4(textureLod(histTex, vec2(t12.x, t3.y), 0.0).rgb, 1.0) * (w12.x * w3.y);\n"
    "    return max(r.rgb / r.a, vec3(0.0));\n"
    "}\n"
    "void main() {\n"
    "    vec2 px = gl_FragCoord.xy, uv = px * pc.sz.zw;\n"
    "    vec2 J = pc.zc.zw;\n"
    /* the 3x3 depths (two gathers: seven of the nine) */
    "    vec4 g0 = textureGather(depthTex, (px - 0.5) * pc.sz.zw), g1 = textureGather(depthTex, (px + 0.5) * pc.sz.zw);\n"
    "    float dc = g0.y, dn = dc; vec2 off = vec2(0.0);\n"
    "    if (g0.x < dn) { dn = g0.x; off = vec2(-1.0, 0.0); }\n"
    "    if (g0.z < dn) { dn = g0.z; off = vec2(0.0, -1.0); }\n"
    "    if (g0.w < dn) { dn = g0.w; off = vec2(-1.0, -1.0); }\n"
    "    if (g1.x < dn) { dn = g1.x; off = vec2(0.0, 1.0); }\n"
    "    if (g1.y < dn) { dn = g1.y; off = vec2(1.0, 1.0); }\n"
    "    if (g1.z < dn) { dn = g1.z; off = vec2(1.0, 0.0); }\n"
    "    float df = max(max(max(g0.x, g0.y), max(g0.z, g0.w)), max(max(g1.x, g1.y), g1.z));\n"
    "    vec2 q = px + off;\n"
    "    vec4 v = vec4(q, dn, 1.0);\n"
    "    float W = dot(pc.a2, v);\n"
    "    vec2 mv = W > 1e-6 ? vec2(dot(pc.a0, v), dot(pc.a1, v)) / W - (q - J) : vec2(1e6);\n"
    "    if (max(abs(mv.x), abs(mv.y)) < 0.02) mv = vec2(0.0);\n"
    "    float zn = dist(dn), zf = dist(df), zk = W > 1e-6 ? log2(W) : 0.0;\n"   /* (W: last distance / this one) */
    "    bool chr = (texelFetch(stTex, ivec2(q), 0).r & pc.f.x) != 0u;\n"
    "    bool own = false;\n"                                    /* (pc/skin) */
    "    if ((pc.f.x & 0x80000000u) != 0u) {\n"
    "        vec4 m = texelFetch(ownTex, clamp(ivec2(q), ivec2(0), ivec2(pc.sz.xy) - 1), 0);\n"
    "        if (m.w > 0.5) { own = true; mv = m.xy; zk = m.z; if (max(abs(mv.x), abs(mv.y)) < 0.02) mv = vec2(0.0); }\n"
    "    }\n"
    "    uvec4 s0 = textureGather(stTex, (px - 0.5) * pc.sz.zw) | textureGather(stTex, (px + 0.5) * pc.sz.zw);\n"
    "    bool beside = ((s0.x | s0.y | s0.z | s0.w) & pc.f.x) != 0u;\n"
    "    float fx = 0.0;\n"
    "    if (pc.f.y != 0u) { vec4 l = textureLod(fxTex, uv, 0.0); fx = clamp(max(l.a, max(l.r, max(l.g, l.b))), 0.0, 1.0); }\n"
    "    float layer = fx;\n"
    /* this frame's 3x3 colours */
    "    vec3 c[9]; vec3 m1 = vec3(0.0), m2 = vec3(0.0), mn = vec3(1e3), mx = vec3(-1e3);\n"
    "    for (int i = 0; i < 9; i++) {\n"
    "        vec2 o = vec2(float(i % 3 - 1), float(i / 3 - 1));\n"
    "        vec3 s = toY(textureLod(curTex, (px + o) * pc.sz.zw, 0.0).rgb);\n"
    "        c[i] = s; m1 += s; m2 += s * s; mn = min(mn, s); mx = max(mx, s);\n"
    "    }\n"
    "    m1 /= 9.0; vec3 sd = sqrt(max(m2 / 9.0 - m1 * m1, vec3(0.0)));\n"
    /* a character: the world's motion or the screen's? */
    "    if (chr && !own && mv != vec2(0.0)) {\n"
    "        float eW = 0.0, eS = 0.0;\n"
    "        for (int i = 1; i < 9; i += 2) {\n"
    "            vec2 o = vec2(float(i % 3 - 1), float(i / 3 - 1));\n"
    "            eW += abs(dot(textureLod(histTex, (px + mv + o) * pc.sz.zw, 0.0).rgb, vec3(0.25, 0.5, 0.25)) - c[i].x);\n"
    "            eS += abs(dot(textureLod(histTex, (px + o) * pc.sz.zw, 0.0).rgb, vec3(0.25, 0.5, 0.25)) - c[i].x);\n"
    "        }\n"
    "        if (eS < eW) { mv = vec2(0.0); zk = 0.0; }\n"
    "    }\n"
    "    vec2 hp = px + mv;\n"
    "    bool inside = all(greaterThan(hp, vec2(0.0))) && all(lessThan(hp, pc.sz.xy)) && (pc.f.z & 1u) == 0u;\n"
    "    float a = 1.0, lost = 1.0; vec3 h = c[4];\n"
    "    float speed = length(mv);\n"
    "    vec2 range = vec2(mn.x, mx.x);\n"
    "    if (inside) {\n"
    "        vec4 hz = textureGather(histTex, hp * pc.sz.zw, 3), ha = abs(hz);\n"
    "        float hn = min(min(ha.x, ha.y), min(ha.z, ha.w)), hf = max(max(ha.x, ha.y), max(ha.z, ha.w));\n"
    "        float e = min(abs(zn + zk - hn), abs(zf + zk - hf));\n"
    "        float tol = pc.k2.z + 0.5 * min(zf - zn, 0.3);\n"
    "        lost = smoothstep(tol, 2.5 * tol, e);\n"
    "        bool young = min(min(hz.x, hz.y), min(hz.z, hz.w)) < 0.0;\n"
    "        h = toY(speed == 0.0 ? texelFetch(histTex, ivec2(px), 0).rgb : histCR(hp));\n"
    "        float still = clamp(1.0 - speed * 2.0, 0.0, 1.0);\n"
    "        float gm = chr ? pc.k.z : mix(pc.k.z, pc.k.y, still);\n"
    "        vec3 lo = max(mn, m1 - gm * sd), hi = min(mx, m1 + gm * sd);\n"
    "        vec3 ce = 0.5 * (lo + hi), ex = 0.5 * (hi - lo) + 1e-4, d = h - ce, r = abs(d / ex);\n"
    "        float rm = max(r.x, max(r.y, r.z));\n"
    "        vec3 hc = rm > 1.0 ? ce + d / rm : h;\n"
    "        vec4 b = textureLod(boxTex, hp * pc.sz.zw, 0.0);\n"
    /* a bolt of lightning lives for a few frames and is not in the particle layer: where the 3x3 as a whole got brighter
     * or darker than the history's, one came or went, and this frame is shown. By the mean, not pixel by pixel: that
     * broke a bolt over last frame's bolts into dots; and an edge that only the jitter moves changes the mean little. */
    "        const vec3 lw = vec3(0.25, 0.5, 0.25);\n"
    "        float hm = 0.25 * (dot(textureLod(histTex, (hp + vec2(-0.8, -0.8)) * pc.sz.zw, 0.0).rgb, lw) + dot(textureLod(histTex, (hp + vec2(0.8, -0.8)) * pc.sz.zw, 0.0).rgb, lw)\n"
    "                         + dot(textureLod(histTex, (hp + vec2(-0.8, 0.8)) * pc.sz.zw, 0.0).rgb, lw) + dot(textureLod(histTex, (hp + vec2(0.8, 0.8)) * pc.sz.zw, 0.0).rgb, lw));\n"
    /* Near a strong glow of the particle layer (Cole's hands: above 0.35; the city's haze stays under 0.16) a much
     * smaller change counts: the thin bolts. Read only where something changed at all. */
    "        float dm = abs(m1.x - hm), zone = layer;\n"
    "        if (pc.f.y != 0u && dm > 0.01) for (int i = 0; i < 12; i++) {\n"
    "            float an = float(i) * 1.0472 + (i < 6 ? 0.0 : 0.5236), ra = (i < 6 ? 0.04 : 0.085) * pc.sz.y;\n"
    "            vec4 l = textureLod(fxTex, (px + ra * vec2(cos(an), sin(an))) * pc.sz.zw, 0.0);\n"
    "            zone = max(zone, max(l.a, max(l.r, max(l.g, l.b))));\n"
    "        }\n"
    "        zone = smoothstep(0.20, 0.40, zone);\n"
    "        float flash = smoothstep(mix(0.06, 0.01, zone), mix(0.20, 0.05, zone), dm);\n"
    "        float wide = beside || b.a < 0.99 ? 0.0 : (1.0 - smoothstep(0.25, 2.0, speed)) * (1.0 - lost) * (1.0 - flash);\n"
    "        fx = clamp((abs(layer - b.z) - 0.02) * pc.k2.y, 0.0, 0.9);\n"
    "        vec2 was = mix(range, b.xy, pc.k2.w * wide);\n"
    "        range = vec2(min(range.x, was.x), max(range.y, was.y));\n"
    "        float outside = max(range.x - h.x, h.x - range.y);\n"
    "        h = mix(hc, h, pc.k.w * wide * (1.0 - smoothstep(0.0, 0.04, outside)) * (1.0 - fx));\n"
    "        a = chr ? pc.k2.x : mix(pc.k.x, float(pc.f.z >> 16) / 1024.0, smoothstep(0.25, 2.0, speed));\n"
    "        if (young) a = max(a, 0.5);\n"
    "        a = max(a, max(fx, 0.85 * flash));\n"
    "        a = mix(a, 1.0, lost);\n"
    "    }\n"
    "    vec3 now = c[4];\n"
    "    float un = smoothstep(0.2, 0.8, a);\n"
    "    if (un > 0.0) now = mix(now, toY(textureLod(curTex, (px + J) * pc.sz.zw, 0.0).rgb), un);\n"
    "    vec3 y = mix(h, now, a), o = clamp(toRGB(y), 0.0, 1.0);\n"
    "    float z = dist(dc);\n"
    "    oHist = vec4(o, a > 0.9 ? -z : z);\n"
    "    float sh = float((pc.f.z >> 1) & 0x7FFFu) / 1024.0 * mix(0.25, 1.0, smoothstep(0.25, 2.0, speed)) * (1.0 - lost) * (beside ? 0.5 : 1.0);\n"   /* (not the one jagged frame) */
    "    float yl = clamp(y.x + sh * (y.x - m1.x), min(mn.x, y.x), max(mx.x, y.x));\n"
    "    o = clamp(o + (yl - y.x), 0.0, 1.0);\n"
    "    if (pc.f.w == 1u) o = vec3(a);\n"
    "    else if (pc.f.w == 2u) o = vec3(clamp(0.5 + mv / 32.0, 0.0, 1.0), chr ? 1.0 : 0.0);\n"
    "    else if (pc.f.w == 3u) o = vec3(lost, fx, chr ? 1.0 : 0.0);\n"
    "    else if (pc.f.w == 4u) o = vec3(fract(zn), 0.0, 0.0);\n"
    "    oCol = vec4(o, 1.0);\n"
    "    oBox = vec4(range, layer, beside ? 0.0 : 1.0);\n"
    "}\n";

static struct {
    int           tried, ok, order, debug, hist_ok;
    float         knob[TK_COUNT];
    unsigned      chr_bits;
    VkRenderPass  rp;                       /* colour 0 = RGBA16F, 1 = RGBA8, 2 = RGBA8 */
    VkDescriptorSetLayout dsl;
    VkPipelineLayout pl;
    VkPipeline    pipe;
    VkDescriptorPool pool;
    VkDescriptorSet ds[TAA_SETS], ds_edge[TAA_SETS], ds_blend[TAA_SETS], ds_weight[TAA_SETS];
    uint32_t      w, h, n;
    pfx_image     hist[2], box[2], edges, weights, aa, out;
    VkFramebuffer fb[2];
    /* timestamps: start, after the first stage, after the second, after the copy */
    VkQueryPool   qp;
    unsigned char qused[TAA_SETS];
    double        sum[3], t0;
    uint32_t      nsum;
    /* PS3RECOMP_SMAAT_SEQ */
    int           sq_state;                 /* 0 unread, -1 none, 1 waiting, 2 recording, 3 to write */
    double        sq_at[8], sq_t0;
    int           sq_nat, sq_i, sq_n, sq_frame, sq_x, sq_y, sq_w, sq_h, sq_hold;
    char          sq_prefix[400];
    VkBuffer      sq_buf; VkDeviceMemory sq_mem; unsigned char* sq_map;
} T;

static void taa_free_images(void)
{
    for (int i = 0; i < 2; i++) { if (T.fb[i]) qvkDestroyFramebuffer(P.dev, T.fb[i], NULL); T.fb[i] = VK_NULL_HANDLE; }
    pfx_image_destroy(&T.hist[0]); pfx_image_destroy(&T.hist[1]);
    pfx_image_destroy(&T.box[0]); pfx_image_destroy(&T.box[1]);
    pfx_image_destroy(&T.edges); pfx_image_destroy(&T.weights); pfx_image_destroy(&T.aa); pfx_image_destroy(&T.out);
    T.w = T.h = 0; T.hist_ok = 0;
}

static VkPipeline taa_pipeline(void)
{
    char* file = NULL;
    const char* src = kTaaFS;
    const char* e = getenv("PS3RECOMP_SMAAT_GLSL");
    if (e && *e) {
        FILE* f = fopen(e, "rb");
        if (f) {
            fseek(f, 0, SEEK_END); const long n = ftell(f); fseek(f, 0, SEEK_SET);
            file = n > 0 ? (char*)malloc((size_t)n + 1u) : NULL;
            if (file) { const size_t got = fread(file, 1, (size_t)n, f); file[got] = 0; src = file; PFX_LOG("[smaat] the resolve's shader from %s\n", e); }
            fclose(f);
        }
    }
    const char* vsp[1] = { kPfxPlainVS };
    const char* fsp[1] = { src };
    VkShaderModule vs = pfx_module(vsp, 1, RSX_SHADER_STAGE_VERTEX, "smaat resolve");
    VkShaderModule fs = vs ? pfx_module(fsp, 1, RSX_SHADER_STAGE_FRAGMENT, "smaat resolve") : VK_NULL_HANDLE;
    free(file);
    VkPipeline pipe = VK_NULL_HANDLE;
    if (vs && fs) {
        VkPipelineShaderStageCreateInfo st[2] = {
            { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main" },
            { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main" } };
        VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
        VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
        VkPipelineViewportStateCreateInfo vps = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                                  .viewportCount = 1, .scissorCount = 1 };
        VkPipelineRasterizationStateCreateInfo ras = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                       .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE,
                                                       .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE, .lineWidth = 1.0f };
        VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                    .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
        VkPipelineColorBlendAttachmentState cba[3] = { { .colorWriteMask = 0xFu }, { .colorWriteMask = 0xFu }, { .colorWriteMask = 0xFu } };
        VkPipelineColorBlendStateCreateInfo cb = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                                   .attachmentCount = 3, .pAttachments = cba };
        VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
        VkPipelineDynamicStateCreateInfo dy = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                                .dynamicStateCount = 2, .pDynamicStates = dyn };
        VkGraphicsPipelineCreateInfo gci = {
            .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 2, .pStages = st,
            .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vps,
            .pRasterizationState = &ras, .pMultisampleState = &ms, .pColorBlendState = &cb,
            .pDynamicState = &dy, .layout = T.pl, .renderPass = T.rp, .subpass = 0 };
        if (qvkCreateGraphicsPipelines(P.dev, P.cache, 1, &gci, NULL, &pipe) != VK_SUCCESS) pipe = VK_NULL_HANDLE;
    }
    if (vs) qvkDestroyShaderModule(P.dev, vs, NULL);
    if (fs) qvkDestroyShaderModule(P.dev, fs, NULL);
    if (!pipe) PFX_LOG("[smaat] the resolve's pipeline failed\n");
    return pipe;
}

static void taa_knobs(void)
{
    for (int i = 0; i < TK_COUNT; i++) T.knob[i] = kTaaKnob[i].def;
    T.chr_bits = 0x80u;
    const char* e = getenv("PS3RECOMP_SMAAT_K");
    while (e && *e) {
        const size_t n = strcspn(e, "=,");
        if (e[n] == '=') {
            for (int i = 0; i < TK_COUNT; i++)
                if (strlen(kTaaKnob[i].name) == n && !memcmp(kTaaKnob[i].name, e, n)) {
                    T.knob[i] = strtof(e + n + 1, NULL);
                    PFX_LOG("[smaat] %s = %g\n", kTaaKnob[i].name, (double)T.knob[i]);
                }
            if (n == 4 && !memcmp(e, "bits", 4)) T.chr_bits = (unsigned)strtoul(e + 5, NULL, 0);
        }
        e += strcspn(e, ",");
        if (*e) e++;
    }
    e = getenv("PS3RECOMP_SMAAT_ORDER"); T.order = e && *e == '1';
    e = getenv("PS3RECOMP_SMAAT_DEBUG"); T.debug = e && *e ? atoi(e) : 0;
}

static int taa_init(VkCommandBuffer cmd)
{
    if (T.tried) return T.ok;
    T.tried = 1;
    if (!P.ok) return 0;
    VkFormatProperties fp;
    qvkGetPhysicalDeviceFormatProperties(P.phys, VK_FORMAT_R16G16B16A16_SFLOAT, &fp);
    const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
                                      VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
    if ((fp.optimalTilingFeatures & need) != need) { PFX_LOG("[smaat] no RGBA16F targets on this GPU\n"); return 0; }
    taa_knobs();
    if (!pfx_pipeline(PS_SMAA_EDGE) || !pfx_pipeline(PS_SMAA_WEIGHT) || !pfx_pipeline(PS_SMAA_BLEND) || pfx_luts(cmd)) return 0;
    VkAttachmentDescription att[3];
    for (int i = 0; i < 3; i++)
        att[i] = (VkAttachmentDescription){ .format = i ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_R16G16B16A16_SFLOAT,
            .samples = VK_SAMPLE_COUNT_1_BIT, .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = VK_IMAGE_LAYOUT_GENERAL, .finalLayout = VK_IMAGE_LAYOUT_GENERAL };
    VkAttachmentReference ref[3] = { { 0, VK_IMAGE_LAYOUT_GENERAL }, { 1, VK_IMAGE_LAYOUT_GENERAL }, { 2, VK_IMAGE_LAYOUT_GENERAL } };
    VkSubpassDescription sub = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 3, .pColorAttachments = ref };
    VkRenderPassCreateInfo rci = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 3, .pAttachments = att,
                                   .subpassCount = 1, .pSubpasses = &sub };
    if (qvkCreateRenderPass(P.dev, &rci, NULL, &T.rp) != VK_SUCCESS) return 0;
    VkDescriptorSetLayoutBinding b[7];
    for (uint32_t k = 0; k < 7; k++)
        b[k] = (VkDescriptorSetLayoutBinding){ k, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo lci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 7, .pBindings = b };
    if (qvkCreateDescriptorSetLayout(P.dev, &lci, NULL, &T.dsl) != VK_SUCCESS) return 0;
    VkPushConstantRange pcr = { VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(taa_pc) };
    VkPipelineLayoutCreateInfo plci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                        .pSetLayouts = &T.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pcr };
    if (qvkCreatePipelineLayout(P.dev, &plci, NULL, &T.pl) != VK_SUCCESS) return 0;
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, TAA_SETS * (7u + 9u) };
    VkDescriptorPoolCreateInfo dpci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = TAA_SETS * 4u,
                                        .poolSizeCount = 1, .pPoolSizes = &ps };
    if (qvkCreateDescriptorPool(P.dev, &dpci, NULL, &T.pool) != VK_SUCCESS) return 0;
    VkDescriptorSetLayout l[TAA_SETS];
    VkDescriptorSet* const into[4] = { T.ds, T.ds_edge, T.ds_blend, T.ds_weight };
    for (int s = 0; s < 4; s++) {
        for (uint32_t k = 0; k < TAA_SETS; k++) l[k] = s ? P.dsl : T.dsl;
        VkDescriptorSetAllocateInfo dai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = T.pool,
                                            .descriptorSetCount = TAA_SETS, .pSetLayouts = l };
        if (qvkAllocateDescriptorSets(P.dev, &dai, into[s]) != VK_SUCCESS) return 0;
    }
    if (!(T.pipe = taa_pipeline())) return 0;
    if (P.prof) {
        VkQueryPoolCreateInfo qci = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP,
                                      .queryCount = 4u * TAA_SETS };
        if (qvkCreateQueryPool(P.dev, &qci, NULL, &T.qp) != VK_SUCCESS) T.qp = VK_NULL_HANDLE;
    }
    T.ok = 1;
    PFX_LOG("[smaat] ready: %s, this frame's weight %.2f (characters %.2f)\n",
            T.order ? "the resolve, then SMAA" : "SMAA, then the resolve", (double)T.knob[TK_ALPHA], (double)T.knob[TK_CHR]);
    return 1;
}

/* [drs] the targets per step (vk_postfx_steps) and one slot for any other size; the history starts again at
 * a change */
#define TAA_OTHER PFX_STEPS
static struct { uint32_t w, h; pfx_image hist[2], box[2], edges, weights, aa, out; VkFramebuffer fb[2]; }
    s_taa_step[PFX_STEPS + 1];
static int s_taa_at = TAA_OTHER;                  /* the slot T holds */
static int taa_images_make(VkCommandBuffer cmd, uint32_t w, uint32_t h);
static void taa_slot(int k)
{
    if (s_taa_at == k) return;
    const int a = s_taa_at;
    for (int i = 0; i < 2; i++) {
        s_taa_step[a].hist[i] = T.hist[i]; s_taa_step[a].box[i] = T.box[i]; s_taa_step[a].fb[i] = T.fb[i];
        T.hist[i] = s_taa_step[k].hist[i]; T.box[i] = s_taa_step[k].box[i]; T.fb[i] = s_taa_step[k].fb[i];
    }
    s_taa_step[a].edges = T.edges; s_taa_step[a].weights = T.weights; s_taa_step[a].aa = T.aa; s_taa_step[a].out = T.out;
    s_taa_step[a].w = T.w; s_taa_step[a].h = T.h;
    T.edges = s_taa_step[k].edges; T.weights = s_taa_step[k].weights; T.aa = s_taa_step[k].aa; T.out = s_taa_step[k].out;
    T.w = s_taa_step[k].w; T.h = s_taa_step[k].h;
    T.hist_ok = 0;
    s_taa_at = k;
}
static void taa_steps_make(VkCommandBuffer cmd)
{
    const int was = s_taa_at;
    for (int k = 0; k < s_steps.n; k++) {
        if (s_taa_step[k].w && s_taa_at != k) continue;
        taa_slot(k);
        if (!T.w && taa_images_make(cmd, s_steps.w[k], s_steps.h[k])) break;
    }
    taa_slot(was);
}
static void taa_steps_free(void)
{
    for (int k = 0; k < PFX_STEPS; k++) {
        taa_slot(k);
        if (T.w) taa_free_images();
        T.w = T.h = 0;
    }
    taa_slot(TAA_OTHER);
}
static int taa_images(VkCommandBuffer cmd, uint32_t w, uint32_t h)
{
    int at = TAA_OTHER;
    for (int k = 0; k < s_steps.n; k++) if (s_steps.w[k] == w && s_steps.h[k] == h) at = k;
    if (s_steps.n) { taa_steps_make(cmd); taa_slot(at); }
    if (T.w == w && T.h == h) return 0;
    return at == TAA_OTHER ? taa_images_make(cmd, w, h) : -1;
}
static int taa_images_make(VkCommandBuffer cmd, uint32_t w, uint32_t h)
{
    if (T.w) qvkDeviceWaitIdle(P.dev);
    taa_free_images();
    const VkImageUsageFlags u = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    const VkImageUsageFlags ut = u | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (pfx_image_make(&T.hist[0], VK_FORMAT_R16G16B16A16_SFLOAT, w, h, u, VK_NULL_HANDLE) ||
        pfx_image_make(&T.hist[1], VK_FORMAT_R16G16B16A16_SFLOAT, w, h, u, VK_NULL_HANDLE) ||
        pfx_image_make(&T.box[0], VK_FORMAT_R8G8B8A8_UNORM, w, h, u, VK_NULL_HANDLE) ||
        pfx_image_make(&T.box[1], VK_FORMAT_R8G8B8A8_UNORM, w, h, u, VK_NULL_HANDLE) ||
        pfx_image_make(&T.edges, VK_FORMAT_R8G8_UNORM, w, h, u, P.rp_rg8) ||
        pfx_image_make(&T.weights, VK_FORMAT_R8G8B8A8_UNORM, w, h, u, P.rp_rgba8) ||
        pfx_image_make(&T.aa, VK_FORMAT_R8G8B8A8_UNORM, w, h, ut, P.rp_rgba8) ||
        pfx_image_make(&T.out, VK_FORMAT_R8G8B8A8_UNORM, w, h, ut, VK_NULL_HANDLE)) { taa_free_images(); return -1; }
    for (int i = 0; i < 2; i++) {
        const VkImageView at[3] = { T.hist[i].view, T.out.view, T.box[i].view };
        VkFramebufferCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = T.rp,
                                        .attachmentCount = 3, .pAttachments = at, .width = w, .height = h, .layers = 1 };
        if (qvkCreateFramebuffer(P.dev, &fci, NULL, &T.fb[i]) != VK_SUCCESS) { taa_free_images(); return -1; }
    }
    pfx_image* const all[8] = { &T.hist[0], &T.hist[1], &T.box[0], &T.box[1], &T.edges, &T.weights, &T.aa, &T.out };
    for (int i = 0; i < 8; i++) pfx_to_general(cmd, all[i]->img);
    T.w = w; T.h = h; T.hist_ok = 0;
    PFX_LOG("[smaat] %ux%u: %.0f MB of video memory\n", w, h, (double)w * h * (16 + 8 + 2 + 12) / 1048576.0);
    return 0;
}

static void taa_collect(uint32_t q)
{
    if (!T.qp || !T.qused[q]) return;
    uint64_t ts[4];
    T.qused[q] = 0;
    if (qvkGetQueryPoolResults(P.dev, T.qp, 4u * q, 4, sizeof ts, ts, sizeof ts[0], VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) return;
    for (int i = 0; i < 3; i++) T.sum[i] += (double)(ts[i + 1] - ts[i]) * (double)P.ts_period * 1e-6;
    T.nsum++;
    const double now = pfx_now_s();
    if (now - T.t0 >= 5.0) {
        const double n = T.nsum;
        P.last_ms = (float)((T.sum[0] + T.sum[1] + T.sum[2]) / n);
        PFX_LOG("[smaat] GPU %.3f ms/frame over %u frames: %s %.3f, %s %.3f, copy %.3f\n", (double)P.last_ms, T.nsum,
                T.order ? "resolve" : "SMAA", T.sum[0] / n, T.order ? "SMAA" : "resolve", T.sum[1] / n, T.sum[2] / n);
        memset(T.sum, 0, sizeof T.sum); T.nsum = 0; T.t0 = now;
    }
}

/* PS3RECOMP_SMAAT_SEQ=<sec>[+<sec>...],<frames>,<prefix>[,x,y,w,h] (a test): <sec> seconds after the test run's
 * anchor (else the first resolve), <frames> consecutive frames: the SMAA picture and the resolve's, as <prefix>_<k>_{s,t}<nn>.ppm. */
static void taa_seq_read(void)
{
    T.sq_state = -1;
    const char* e = getenv("PS3RECOMP_SMAAT_SEQ");
    if (!e || !*e) return;
    char* q = (char*)e;
    while (T.sq_nat < 8) { T.sq_at[T.sq_nat++] = strtod(q, &q); if (*q != '+') break; q++; }
    if (*q != ',') return;
    T.sq_n = (int)strtol(q + 1, &q, 10);
    if (*q != ',' || T.sq_n < 1) return;
    const char* s = q + 1;
    const size_t n = strcspn(s, ",");
    if (!n || n >= sizeof T.sq_prefix) return;
    memcpy(T.sq_prefix, s, n); T.sq_prefix[n] = 0;
    if (s[n] != ',' || sscanf(s + n + 1, "%d,%d,%d,%d", &T.sq_x, &T.sq_y, &T.sq_w, &T.sq_h) != 4) T.sq_w = 0;
    T.sq_state = 1;
}
static void taa_seq_copy(VkCommandBuffer cmd, VkImage img, VkDeviceSize at)
{
    VkBufferImageCopy c = { .bufferOffset = at, .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                            .imageOffset = { T.sq_x, T.sq_y, 0 }, .imageExtent = { (uint32_t)T.sq_w, (uint32_t)T.sq_h, 1 } };
    qvkCmdCopyImageToBuffer(cmd, img, VK_IMAGE_LAYOUT_GENERAL, T.sq_buf, 1, &c);
}
static void taa_seq(VkCommandBuffer cmd, VkImage smaa, VkImage res)
{
    if (T.sq_state == 0) taa_seq_read();
    if (T.sq_state < 0) return;
    const double now = pfx_now_s();
    if (T.sq_t0 == 0.0) {                                 /* the test run's clock: its anchor file (tools/fast.ps1) */
        const char* w = getenv("PAD_SCRIPT_WAIT");
        FILE* f = w && *w ? ((T.n & 7u) ? NULL : fopen(w, "rb")) : NULL;
        if (w && *w && !f) return;
        if (f) fclose(f);
        T.sq_t0 = now;
    }
    if (T.sq_state == 1 && T.sq_i < T.sq_nat && now - T.sq_t0 >= T.sq_at[T.sq_i]) {
        if (!T.sq_w || T.sq_x + T.sq_w > (int)T.w || T.sq_y + T.sq_h > (int)T.h) { T.sq_x = T.sq_y = 0; T.sq_w = (int)T.w; T.sq_h = (int)T.h; }
        if (!T.sq_buf) {
            const VkDeviceSize sz = (VkDeviceSize)T.sq_w * T.sq_h * 8u * (unsigned)T.sq_n;
            if (fsr2_buffer(&T.sq_buf, &T.sq_mem, sz, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT) ||
                qvkMapMemory(P.dev, T.sq_mem, 0, VK_WHOLE_SIZE, 0, (void**)&T.sq_map) != VK_SUCCESS) { T.sq_state = -1; return; }
        }
        T.sq_frame = 0; T.sq_state = 2;
    }
    const VkDeviceSize one = (VkDeviceSize)T.sq_w * T.sq_h * 4u;
    if (T.sq_state == 2) {
        pfx_barrier(cmd);
        taa_seq_copy(cmd, smaa, one * 2u * (unsigned)T.sq_frame);
        taa_seq_copy(cmd, res, one * (2u * (unsigned)T.sq_frame + 1u));
        if (++T.sq_frame >= T.sq_n) { T.sq_state = 3; T.sq_hold = 6; }
        return;
    }
    if (T.sq_state != 3 || --T.sq_hold > 0) return;       /* (a few frames later: the copies are done) */
    unsigned char* row = (unsigned char*)malloc((size_t)T.sq_w * 3u);
    for (int k = 0; row && k < 2 * T.sq_n; k++) {
        char path[512];
        snprintf(path, sizeof path, "%s_%d_%c%02d.ppm", T.sq_prefix, T.sq_i, k & 1 ? 't' : 's', k / 2);
        FILE* f = fopen(path, "wb");
        if (!f) continue;
        fprintf(f, "P6\n%d %d\n255\n", T.sq_w, T.sq_h);
        const unsigned char* s = T.sq_map + one * (unsigned)k;
        for (int y = 0; y < T.sq_h; y++) {
            for (int x = 0; x < T.sq_w; x++, s += 4) { row[3 * x] = s[0]; row[3 * x + 1] = s[1]; row[3 * x + 2] = s[2]; }
            fwrite(row, 3, (size_t)T.sq_w, f);
        }
        fclose(f);
    }
    free(row);
    PFX_LOG("[smaat] %d frames written: %s_%d_*.ppm\n", T.sq_n, T.sq_prefix, T.sq_i);
    T.sq_i++;
    T.sq_state = T.sq_i < T.sq_nat ? 1 : -1;
}

static void taa_smaa(VkCommandBuffer cmd, uint32_t q, VkImageView src)
{
    const pfx_pc pc = { { 1.0f / (float)T.w, 1.0f / (float)T.h, (float)T.w, (float)T.h }, { 0.0f, 0.0f, 0.0f, 0.0f } };
    pfx_write_set(T.ds_edge[q], src, P.linear, NULL, P.linear, NULL, P.linear);
    pfx_write_set(T.ds_weight[q], T.edges.view, P.linear, P.area.view, P.linear, P.search.view, P.point);
    pfx_write_set(T.ds_blend[q], src, P.linear, T.weights.view, P.linear, NULL, P.linear);
    pfx_pass(cmd, PS_SMAA_EDGE, P.rp_rg8, &T.edges, T.ds_edge[q], &pc);
    pfx_pass(cmd, PS_SMAA_WEIGHT, P.rp_rgba8_clear, &T.weights, T.ds_weight[q], &pc);
    pfx_pass(cmd, PS_SMAA_BLEND, P.rp_rgba8, &T.aa, T.ds_blend[q], &pc);
}

static void taa_resolve(VkCommandBuffer cmd, uint32_t q, const vk_smaat_in* in, VkImageView src, int reset)
{
    const uint32_t cur = T.n & 1u;
    const VkImageView v[7] = { src, in->depth, in->stencil, in->particles ? in->particles : src, T.hist[cur ^ 1u].view,
                               T.box[cur ^ 1u].view, in->own ? in->own : src };
    const VkSampler sm[7] = { P.linear, P.point, P.point, P.linear, P.linear, P.linear, P.point };
    VkDescriptorImageInfo ii[7];
    VkWriteDescriptorSet w[7];
    for (uint32_t k = 0; k < 7; k++) {
        ii[k] = (VkDescriptorImageInfo){ sm[k], v[k], VK_IMAGE_LAYOUT_GENERAL };
        w[k] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = T.ds[q], .dstBinding = k,
                                       .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                       .pImageInfo = &ii[k] };
    }
    qvkUpdateDescriptorSets(P.dev, 7, w, 0, NULL);
    taa_pc pc;
    memset(&pc, 0, sizeof pc);
    memcpy(pc.a, in->a, sizeof pc.a);
    pc.sz[0] = (float)T.w; pc.sz[1] = (float)T.h; pc.sz[2] = 1.0f / (float)T.w; pc.sz[3] = 1.0f / (float)T.h;
    pc.zc[0] = in->zc[0]; pc.zc[1] = in->zc[1]; pc.zc[2] = in->jitter[0]; pc.zc[3] = in->jitter[1];
    pc.k[0] = T.knob[TK_ALPHA]; pc.k[1] = T.knob[TK_GSTILL]; pc.k[2] = T.knob[TK_GMOVE]; pc.k[3] = T.knob[TK_KEEP];
    pc.k2[0] = T.knob[TK_CHR]; pc.k2[1] = T.knob[TK_FX]; pc.k2[2] = T.knob[TK_ZTOL]; pc.k2[3] = T.knob[TK_BOX];
    pc.f[0] = (T.chr_bits & 0xFFu) | (in->own ? 0x80000000u : 0u); pc.f[1] = in->particles && T.knob[TK_FX] > 0.0f; pc.f[2] = (reset ? 1u : 0u) | (uint32_t)(T.knob[TK_SHARP] * 1024.0f) << 1 | (uint32_t)(T.knob[TK_AMOVE] * 1024.0f) << 16; pc.f[3] = (uint32_t)T.debug;
    pfx_barrier(cmd);
    VkRenderPassBeginInfo rbi = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = T.rp,
                                  .framebuffer = T.fb[cur], .renderArea = { { 0, 0 }, { T.w, T.h } } };
    qvkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    qvkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, T.pipe);
    const VkViewport vp = { 0.0f, 0.0f, (float)T.w, (float)T.h, 0.0f, 1.0f };
    const VkRect2D sc = { { 0, 0 }, { T.w, T.h } };
    qvkCmdSetViewport(cmd, 0, 1, &vp);
    qvkCmdSetScissor(cmd, 0, 1, &sc);
    qvkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, T.pl, 0, 1, &T.ds[q], 0, NULL);
    qvkCmdPushConstants(cmd, T.pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
    qvkCmdDraw(cmd, 3, 1, 0, 0);
    qvkCmdEndRenderPass(cmd);
}

int vk_postfx_smaat(VkCommandBuffer cmd, const vk_smaat_in* in)
{
    if (!taa_init(cmd) || !in->color_view || !in->depth || !in->stencil) return 0;
    if (taa_images(cmd, in->w, in->h)) { T.ok = 0; PFX_LOG("[smaat] no video memory for it: SMAA\n"); return 0; }
    const uint32_t q = T.n % TAA_SETS;
    if (T.qp) {
        taa_collect(q);
        qvkCmdResetQueryPool(cmd, T.qp, 4u * q, 4);
        pfx_barrier(cmd);
        qvkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, T.qp, 4u * q);
    }
    const int reset = in->reset || !T.hist_ok;
    VkImage out;
    if (T.order) taa_resolve(cmd, q, in, in->color_view, reset); else taa_smaa(cmd, q, in->color_view);
    if (T.qp) qvkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, T.qp, 4u * q + 1u);
    if (T.order) { taa_smaa(cmd, q, T.out.view); out = T.aa.img; }
    else         { taa_resolve(cmd, q, in, T.aa.view, reset); out = T.out.img; }
    if (T.qp) qvkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, T.qp, 4u * q + 2u);
    mv_copy(cmd, out, in->color, T.w, T.h);               /* back into the game's buffer: its HUD is drawn on it */
    pfx_barrier(cmd);
    if (T.qp) { qvkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, T.qp, 4u * q + 3u); T.qused[q] = 1; }
    taa_seq(cmd, T.order ? T.out.img : T.aa.img, out);
    if (T.n == 0u) PFX_LOG("[smaat] first frame %ux%u%s\n", T.w, T.h, in->particles ? " with the particle layer" : "");
    T.n++; T.hist_ok = 1;
    return 1;
}

static void taa_shutdown(void)
{
    if (!P.dev || !T.tried) return;
    taa_free_images();
    if (T.sq_buf) qvkDestroyBuffer(P.dev, T.sq_buf, NULL);
    if (T.sq_mem) qvkFreeMemory(P.dev, T.sq_mem, NULL);
    if (T.qp)   qvkDestroyQueryPool(P.dev, T.qp, NULL);
    if (T.pipe) qvkDestroyPipeline(P.dev, T.pipe, NULL);
    if (T.pool) qvkDestroyDescriptorPool(P.dev, T.pool, NULL);
    if (T.pl)   qvkDestroyPipelineLayout(P.dev, T.pl, NULL);
    if (T.dsl)  qvkDestroyDescriptorSetLayout(P.dev, T.dsl, NULL);
    if (T.rp)   qvkDestroyRenderPass(P.dev, T.rp, NULL);
    memset(&T, 0, sizeof T);
}
