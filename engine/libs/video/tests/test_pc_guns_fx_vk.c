/* (guns) What the lightning of Cole's guns looks like, without the game: this backend (headless, on the PC's own GPU), a made-up street
 * by day and by night with somebody in it, the made-up shots of pc_guns_fx_test.c, and the very code that draws them in the game
 * (pc_guns_fx.c, vk_guns_fx.inc). Built and run by test_pc_guns_fx_vk_win.py, which puts the pictures together.
 *
 *   test_pc_guns_fx_vk <dir> <steps> <night 0|1> <w> <h> <fps> <time,time,...>     times: seconds inside each step */
#include "../rsx_vulkan_backend.c"
#include <math.h>
u8* vm_base;
int pc_guns_on(void) { return 1; }
float (*g_pc_fx_hand_hook)(float hand[3]);        /* pc_fx_emitters.c's */
int pc_guns_read(pc_guns_state* o) { memset(o, 0, sizeof *o); return 0; }
int pc_guns_shots_read(pc_shot* o, int m, uint32_t* f) { (void)o; (void)m; if (f) *f = 0; return 0; }
int pc_guns_muzzle(float p[3], float d[3], uint32_t* f) { (void)p; (void)d; (void)f; return 0; }
void pc_city_set_memory(const struct pc_city_memory* m) { (void)m; }
int  pc_city_src_start(void) { return 0; }

static const char kSceneFS[] =
"#version 450\n"
"layout(std140, set = 0, binding = 0) uniform U { vec4 eye, x, y, z, tn, foe, cole, muz; vec4 lp[8]; vec4 lc[8]; vec4 f2, f3; } u;\n"
"layout(location = 0) out vec4 o;\n"
"float cap(vec3 p, vec3 a, vec3 b, float r) { vec3 q = p - a, d = b - a; return length(q - d * clamp(dot(q, d) / dot(d, d), 0.0, 1.0)) - r; }\n"
"float box(vec3 p, vec3 c, vec3 h) { vec3 q = abs(p - c) - h; return length(max(q, 0.0)) + min(max(q.x, max(q.y, q.z)), 0.0); }\n"
"float man(vec3 p, vec3 f) { p -= f; float d = cap(p, vec3(0, 9, 8), vec3(0, 8, 85), 9.0); d = min(d, cap(p, vec3(0, -9, 8), vec3(0, -8, 85), 9.0));\n"
"    d = min(d, cap(p, vec3(0, 0, 95), vec3(0, 0, 138), 17.0)); return min(d, cap(p, vec3(0, 0, 164), vec3(0, 0, 169), 11.0)); }\n"
"int id;\n"
"float map(vec3 p) { float d = p.z, e; id = 0;\n"
"    e = 600.0 - abs(p.y); if (e < d) { d = e; id = 1; } e = u.tn.w - p.x; if (e < d) { d = e; id = 2; }\n"
"    e = box(p, vec3(800, 300, 55), vec3(190, 80, 55)); if (e < d) { d = e; id = 3; } e = box(p, vec3(820, 300, 120), vec3(100, 70, 30)); if (e < d) { d = e; id = 3; }\n"
"    e = cap(p, vec3(720, -205, 0), vec3(720, -205, 420), 11.0); if (e < d) { d = e; id = 4; }\n"
"    e = man(p, u.cole.xyz); vec3 sh = u.cole.xyz + vec3(0, -18, 140), ha = u.muz.xyz - vec3(20, 0, 5); e = min(e, cap(p, sh, 0.5 * (sh + ha) + vec3(0, -4, -8), 6.0)); e = min(e, cap(p, 0.5 * (sh + ha) + vec3(0, -4, -8), ha, 5.0));\n"
"    if (e < d) { d = e; id = 5; } e = box(p, u.muz.xyz - vec3(9, 0, 1.5), vec3(9, 1.4, 2.2)); if (e < d) { d = e; id = 6; }\n"
"    e = man(p, u.foe.xyz); if (u.f2.w > 0.5) e = min(e, min(man(p, u.f2.xyz), man(p, u.f3.xyz))); if (e < d) { d = e; id = 7; } return d; }\n"
"float hash(vec2 p) { return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453); }\n"
"void main() {\n"
"    vec2 nd = gl_FragCoord.xy * u.tn.z * vec2(u.tn.y / u.tn.x, 1.0); nd = vec2(gl_FragCoord.x / u.foe.w, gl_FragCoord.y / u.cole.w) * 2.0 - 1.0;\n"
"    vec3 r = normalize(u.x.xyz + u.y.xyz * nd.x * u.tn.x - u.z.xyz * nd.y * u.tn.y); float t = 5.0; bool hit = false;\n"
"    for (int i = 0; i < 220 && t < 9000.0; i++) { float d = map(u.eye.xyz + r * t); if (d < 0.02 + t * 0.0002) { hit = true; break; } t += d * 0.95; }\n"
"    bool night = u.eye.w > 0.5; vec3 p = u.eye.xyz + r * t;\n"
"    if (!hit || (id >= 1 && id <= 2 && p.z > 900.0)) { o = vec4(night ? vec3(0.02, 0.03, 0.06) : mix(vec3(0.62, 0.72, 0.82), vec3(0.30, 0.48, 0.75), clamp(r.z * 2.0, 0.0, 1.0)), 0.0); gl_FragDepth = 1.0; return; }\n"
"    int m = id; vec2 e = vec2(0.3, 0); vec3 n = normalize(vec3(map(p + e.xyy) - map(p - e.xyy), map(p + e.yxy) - map(p - e.yxy), map(p + e.yyx) - map(p - e.yyx)));\n"
"    vec3 al = vec3(0.34, 0.33, 0.32); vec2 q = m == 1 ? p.xz : p.yz;\n"
"    if (m == 0) al = vec3(0.24, 0.24, 0.25) * (0.85 + 0.3 * hash(floor(p.xy / 6.0)));\n"
"    if (m == 1 || m == 2) { vec2 w = fract(q / vec2(260, 300)); al = vec3(0.45, 0.34, 0.27) * (0.85 + 0.2 * hash(floor(q / vec2(22, 9)))); if (w.x > 0.25 && w.x < 0.7 && w.y > 0.35 && w.y < 0.8) al = vec3(0.10, 0.12, 0.15); }\n"
"    if (m == 3) al = vec3(0.35, 0.08, 0.06); if (m == 5) al = p.z > 90.0 ? vec3(0.55, 0.5, 0.3) : vec3(0.12, 0.13, 0.17); if (m == 6) al = vec3(0.05); if (m == 7) al = vec3(0.16, 0.18, 0.14);\n"
"    vec3 s = normalize(vec3(-0.5, 0.45, 0.8)), l;\n"
"    if (night) { vec3 a = vec3(720, -205, 420) - p; l = vec3(0.07, 0.09, 0.14) * (0.7 + 0.3 * n.z) + vec3(1.0, 0.75, 0.45) * max(dot(n, normalize(a)), 0.0) * pow(max(1.0 - length(a) / 900.0, 0.0), 2.0) * 1.6; }\n"
"    else { float sh = 1.0, k = 8.0; for (int i = 0; i < 40; i++) { float d = map(p + n * 2.0 + s * k); if (d < 0.5) { sh = 0.0; break; } k += d; if (k > 1200.0) break; } l = vec3(0.50, 0.56, 0.66) * (0.6 + 0.4 * n.z) + vec3(1.7, 1.55, 1.3) * max(dot(n, s), 0.0) * sh; }\n"
"    for (int i = 0; i < 8; i++) { vec3 a = u.lp[i].xyz - p; float d = length(a), out_ = u.lp[i].w; if (out_ > 0.0 && d < out_) { float f = clamp((out_ - d) / (out_ * 0.96), 0.0, 1.0); l += 1.6 * u.lc[i].rgb * f * f * max(dot(n, a / max(d, 0.01)), 0.0); } }\n"
"    o = vec4(min(al * l, vec3(1.0)), 0.0); float z = dot(p - u.eye.xyz, u.x.xyz); gl_FragDepth = clamp(1.00001 - 10.0001 / z, 0.0, 1.0);\n"
"}\n";
typedef struct { float eye[4], x[4], y[4], z[4], tn[4], foe[4], cole[4], muz[4], lp[8][4], lc[8][4], f2[4], f3[4]; } scene_u;
static struct { VkRenderPass rp; VkPipeline pipe; VkFramebuffer fb; VkShaderModule fs; VkDescriptorPool pool; VkDescriptorSet set[4]; vk_buffer u[4]; u32 at, col, dep; } S;

static int scene_init(u32 w, u32 h)
{
    S.col = vk_eng_color_target_create(NULL, RSX_BE_FMT_R8G8B8A8, w, h, NULL, 0); S.dep = vk_eng_depth_target_create(NULL, w, h);
    if (!S.col || !S.dep || vk_pass_init()) return -1;
    const VkAttachmentDescription a[2] = {
        { .format = VK_FORMAT_R8G8B8A8_UNORM, .samples = 1, .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .stencilLoadOp = 2, .stencilStoreOp = 1, .initialLayout = VK_IMAGE_LAYOUT_GENERAL, .finalLayout = VK_IMAGE_LAYOUT_GENERAL },
        { .format = s_vk.depth_format, .samples = 1, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .stencilLoadOp = 2, .stencilStoreOp = 1, .initialLayout = VK_IMAGE_LAYOUT_GENERAL, .finalLayout = VK_IMAGE_LAYOUT_GENERAL } };
    const VkAttachmentReference c = { 0, VK_IMAGE_LAYOUT_GENERAL }, z = { 1, VK_IMAGE_LAYOUT_GENERAL };
    const VkSubpassDescription sp = { .colorAttachmentCount = 1, .pColorAttachments = &c, .pDepthStencilAttachment = &z };
    const VkRenderPassCreateInfo rci = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 2, .pAttachments = a, .subpassCount = 1, .pSubpasses = &sp };
    if (pvkCreateRenderPass(s_vk.device, &rci, NULL, &S.rp)) return -1;
    if (!(S.fs = vk_pass_module(kSceneFS, RSX_SHADER_STAGE_FRAGMENT, "street"))) return -1;
    const VkPipelineShaderStageCreateInfo st[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = s_lp.vs, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = S.fs, .pName = "main" } };
    const VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    const VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    const VkViewport vp = { 0, 0, (float)w, (float)h, 0, 1 }; const VkRect2D sc = { { 0, 0 }, { w, h } };
    const VkPipelineViewportStateCreateInfo vps = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1, .pViewports = &vp, .pScissors = &sc };
    const VkPipelineRasterizationStateCreateInfo ras = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1.0f };
    const VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = 1 };
    const VkPipelineDepthStencilStateCreateInfo ds = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = 1, .depthWriteEnable = 1, .depthCompareOp = VK_COMPARE_OP_ALWAYS };
    const VkPipelineColorBlendAttachmentState cba = { .colorWriteMask = 0xF };
    const VkPipelineColorBlendStateCreateInfo cb = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &cba };
    const VkGraphicsPipelineCreateInfo gci = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 2, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
        .pViewportState = &vps, .pRasterizationState = &ras, .pMultisampleState = &ms, .pDepthStencilState = &ds, .pColorBlendState = &cb, .layout = s_lp.pipe_layout, .renderPass = S.rp };
    if (pvkCreateGraphicsPipelines(s_vk.device, VK_NULL_HANDLE, 1, &gci, NULL, &S.pipe)) return -1;
    const VkImageView v[2] = { s_eobj[S.col].im.view, s_eobj[S.dep].im.view };
    if (!(S.fb = vk_pass_framebuffer(S.rp, v, 2, w, h))) return -1;
    const VkDescriptorPoolSize ps[2] = { { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4 }, { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 12 } };
    const VkDescriptorPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 4, .poolSizeCount = 2, .pPoolSizes = ps };
    if (pvkCreateDescriptorPool(s_vk.device, &pci, NULL, &S.pool)) return -1;
    for (int i = 0; i < 4; i++) {
        const VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = S.pool, .descriptorSetCount = 1, .pSetLayouts = &s_lp.set_layout };
        if (pvkAllocateDescriptorSets(s_vk.device, &ai, &S.set[i]) || vk_create_host_buffer(&S.u[i], sizeof(scene_u), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT)) return -1;
        vk_pass_write_set(S.set[i], &S.u[i], s_vk.dummy.view, s_vk.dummy.view, s_vk.dummy.view);
    }
    return 0;
}
static void scene_draw(const scene_u* u, u32 w, u32 h)
{
    if (vk_begin()) return;
    const u32 k = S.at++ & 3u;
    memcpy(S.u[k].ptr, u, sizeof *u);
    vk_barrier_all();
    VkClearValue cv[2]; memset(cv, 0, sizeof cv); cv[1].depthStencil.depth = 1;
    const VkRenderPassBeginInfo rbi = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = S.rp, .framebuffer = S.fb, .renderArea = { { 0, 0 }, { w, h } }, .clearValueCount = 2, .pClearValues = cv };
    pvkCmdBeginRenderPass(s_vk.cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    pvkCmdBindPipeline(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, S.pipe);
    pvkCmdBindDescriptorSets(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_lp.pipe_layout, 0, 1, &S.set[k], 0, NULL);
    pvkCmdDraw(s_vk.cmd, 3, 1, 0, 0);
    pvkCmdEndRenderPass(s_vk.cmd);
    vk_barrier_all();
    if (!s_batch.recording) vk_submit_and_wait();
}
int main(int argc, char** argv)
{
    if (argc < 8) return 2;
    const char* const dir = argv[1]; const char* const steps = argv[2]; const int night = atoi(argv[3]);
    const u32 W = (u32)atoi(argv[4]), H = (u32)atoi(argv[5]); const double dt = 1.0 / atof(argv[6]);
    double want[64]; int nw = 0; for (char* p = argv[7]; *p && nw < 64;) { want[nw++] = strtod(p, &p); if (*p == ',') p++; }
    vm_base = (u8*)VirtualAlloc(NULL, 16 << 20, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    extern u32 ppu_vm_size; ppu_vm_size = 16 << 20;
    if (rsx_vulkan_backend_init(W, H, "guns test") != 0) { printf("no Vulkan device: skipped\n"); return 0; }
    if (scene_init(W, H)) { printf("[FAIL] no street\n"); return 1; }
    if (!vk_eng_gfx_caps(NULL)) { printf("[FAIL] the pass is not available\n"); return 1; }
    static pc_gfx_vert v[2][PC_GFX_VERTS]; static u16 ix[2][PC_GFX_IDX]; static pc_gfx_mark mk[2][PC_GFX_MARKS]; static pc_gfx_scene s; static pc_guns_fx_play t;
    pc_gfx_keep* const keep = (pc_gfx_keep*)calloc(1, pc_guns_fx_keep_bytes());
    u8* const pic = (u8*)malloc((size_t)W * H * 4);
    /* the camera: behind his shoulder, a little to the side, as the game's when he aims */
    pc_gfx_view cam = { { 5000, 3000, 1175 }, { 1, 0, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0.72f, 0.72f * (float)H / (float)W }, (float)H };
    { const float yaw = 0.35f, c = cosf(yaw), sn = sinf(yaw); cam.ahead[0] = c; cam.ahead[1] = sn; cam.right[0] = sn; cam.right[1] = -c; }
    pc_gfx_view level = cam; const float wide[2] = { cam.tan[0], cam.tan[1] };
    { const float pt = -0.02f; for (int k = 0; k < 3; k++) { cam.ahead[k] = level.ahead[k] * cosf(pt) + level.up[k] * sinf(pt); cam.up[k] = level.up[k] * cosf(pt) - level.ahead[k] * sinf(pt); } }
    const int nstep = (int)strlen(steps);
    double now = 100.0, ms = 0; int frames = 0, bad = 0, lost = 0; u32 most = 0, most_i = 0, most_l = 0; double slow = 0;
    for (int st = 0; st < nstep; st++) {
        int k = 0;
        for (double in = 0; in < 3.0 - 0.5 * dt; in += dt, now += dt, frames++) {
            const int b = frames & 1;
            cam.tan[0] = wide[0]; cam.tan[1] = wide[1];
            pc_guns_fx_test_play(&cam, now, steps, &t);
            if (t.st.scoped) { cam.tan[0] /= t.st.zoom; cam.tan[1] /= t.st.zoom; }       /* the game's camera is nearer then */
            s.v = v[b]; s.ix = ix[b];
            LARGE_INTEGER a0, a1, fq; QueryPerformanceFrequency(&fq); QueryPerformanceCounter(&a0);
            pc_guns_fx_test_keep(keep, &t);
            pc_guns_fx_make(&cam, &t.st, t.shot, t.n, keep, &s);
            QueryPerformanceCounter(&a1);
            const double one = (double)(a1.QuadPart - a0.QuadPart) * 1e3 / (double)fq.QuadPart; ms += one; if (one > slow) slow = one;
            if ((u32)s.nv > most) most = (u32)s.nv;
            if ((u32)s.ni > most_i) most_i = (u32)s.ni;
            if ((u32)s.n_light > most_l) most_l = (u32)s.n_light;
            lost += s.lost;
            for (int i = 0; i < s.nv; i++) { const float* f = &v[b][i].x; for (int j = 0; j < 12; j++) if (!(fabsf(f[j]) < 1e7f)) bad++; }
            for (int i = 0; i < s.ni; i++) if (ix[b][i] >= s.nv) bad++;
            if (k >= nw || in + 0.5 * dt < want[k]) continue;
            scene_u u; memset(&u, 0, sizeof u);
            /* the street's own places: as the test's (its corner is under the camera, its x is where the camera looks) */
            const float o3[3] = { cam.eye[0], cam.eye[1], cam.eye[2] - 175.0f };
            float X[3] = { level.ahead[0], level.ahead[1], 0 }, Y[3] = { -X[1], X[0], 0 };
#define LOC(d, p) do { const float q_[3] = { (p)[0] - o3[0], (p)[1] - o3[1], (p)[2] - o3[2] }; (d)[0] = q_[0] * X[0] + q_[1] * X[1]; (d)[1] = q_[0] * Y[0] + q_[1] * Y[1]; (d)[2] = q_[2]; } while (0)
#define DIR(d, p) do { (d)[0] = (p)[0] * X[0] + (p)[1] * X[1]; (d)[1] = (p)[0] * Y[0] + (p)[1] * Y[1]; (d)[2] = (p)[2]; } while (0)
            LOC(u.eye, cam.eye); u.eye[3] = (float)night; DIR(u.x, cam.ahead); DIR(u.y, cam.right); DIR(u.z, cam.up);
            u.tn[0] = cam.tan[0]; u.tn[1] = cam.tan[1]; u.tn[3] = t.back; LOC(u.foe, t.foe); u.foe[3] = (float)W; LOC(u.cole, t.cole); u.cole[3] = (float)H; LOC(u.muz, t.muzzle);
            if (t.more) { LOC(u.f2, t.foes[0]); LOC(u.f3, t.foes[1]); u.f2[3] = 1; }
            for (int i = 0; i < s.n_light && i < 8; i++) { LOC(u.lp[i], s.light[i].at); u.lp[i][3] = s.light[i].out; memcpy(u.lc[i], s.light[i].col, 12); }
            scene_draw(&u, W, H);
            memcpy(mk[b], s.mark, sizeof s.mark);
            rsx_be_gfx p; memset(&p, 0, sizeof p);
            p.out = S.col; p.out_w = W; p.out_h = H; p.depth = S.dep; p.v = v[b]; p.ix = ix[b]; p.nv = (u32)s.nv; p.ni = (u32)(s.ni - s.tick_n);
            p.view[0] = 1.0f / cam.tan[0]; p.view[1] = 1.0f / cam.tan[1]; p.time = s.time; p.marks = mk[b]; p.n_mark = (u32)s.n_mark;
            vk_eng_gfx_run(NULL, &p);
            if (s.tick_n) { p.depth = 0; p.ix = ix[b] + s.tick_i; p.ni = (u32)s.tick_n; p.base = p.ix[0]; p.v = v[b] + p.base; p.nv = (u32)s.nv - p.base; vk_eng_gfx_run(NULL, &p); }
            vk_eng_readback(NULL, S.col, 0, 0, W, H, pic, W * 4u);
            char name[600]; snprintf(name, sizeof name, "%s/%c_%d_%02d.rgba", dir, steps[st], night, k); FILE* f = fopen(name, "wb"); if (f) { fwrite(pic, 4, (size_t)W * H, f); fclose(f); }
            k++;
        }
    }
    printf("%s %d frames: %.1f us a frame to make the shapes (most %.0f), most %u corners, %u indexes, %u lights; %d bad numbers, %d left out; passes run %llu, left out %llu\n",
           bad ? "[FAIL]" : "[PASS]", frames, 1e3 * ms / frames, 1e3 * slow, most, most_i, most_l, bad, lost, (unsigned long long)s_gfxv.ran, (unsigned long long)s_gfxv.left);
    fflush(stdout);
    ExitProcess(bad != 0);
}
