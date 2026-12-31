/*
 * The particle emitters on the GPU (pc_fx_gpu.h, vk_pc_fx.inc, job201_fx.c) against job 201's PC form (job201.c), headless,
 * no game: made-up emitters of every kind.
 *   1. one step from the same particles and the same births (FXG_EXACT): the same particles drawn, in the same order, with
 *      the same position, axis, width, colour, frame and fade, the same box; the mirror share of a bounce at 1 (the random
 *      turn is not the job's)
 *   2. two seconds: the job at 30 Hz against the GPU at 30, 144 and 7.5 Hz with births at the CPU's rate
 *      (births follow each other without a gap), and the same with the frame length in the manager's copy (S + 0x124) wrong:
 *      only the emitter's own step may count
 *   3. extremes: NaN, infinity, huge and zero words in the particles, the emitter and the globals: no bad vertex comes out
 *   5. effects of one particle at a time (a mission's sign): its turns and the frames of differing length, one alive in every frame
 *   4. the cuts: the 17 parts of a draw are the whole, in order, at the right distances
 *   7. the air as a fluid: what flows into a cell flows out, a mover takes smoke along through the air, nothing goes through a wall, and no bad
 *      number stays in it (3. runs half of its emitters in it, too)
 *     python -I test_vk_pc_fx_win.py
 */
#define VK_NO_PROTOTYPES
#define VK_PC_FX_TEST
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include "rsx_draw_engine.h"
#include "rsx_shader_spirv.h"
#include "../../spurs/wws_njob.h"

#define VK_FIF_MAX 2u
#define VK_LOG(...) printf("[vk] " __VA_ARGS__)
#define VK_FX_PCACHE VK_NULL_HANDLE
#define FNS(X) X(vkGetDeviceQueue) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) \
    X(vkAllocateMemory) X(vkFreeMemory) X(vkMapMemory) X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) \
    X(vkResetCommandBuffer) X(vkQueueSubmit) X(vkQueueWaitIdle) X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreateDescriptorSetLayout) \
    X(vkCreateDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkCreatePipelineLayout) X(vkCmdPipelineBarrier) \
    X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdPushConstants)
#define D(n) static PFN_##n p##n;
FNS(D)
static PFN_vkGetDeviceProcAddr pvkGetDeviceProcAddr;
#define vk_made_fn(d, n) pvkGetDeviceProcAddr(d, n)     /* (rsx_vulkan_backend.c: counted) */
static struct { VkInstance inst; VkPhysicalDevice phys; VkDevice device; VkQueue q; VkPhysicalDeviceMemoryProperties mp; VkCommandBuffer cmd; } s_vk;
typedef struct { VkBuffer buf; VkDeviceMemory mem; void* ptr; VkDeviceSize size; int coherent; } vk_buffer;

static void die(const char* w) { printf("[FAIL] %s\n", w); exit(1); }
#define CK(x) do { if ((x) != VK_SUCCESS) die(#x); } while (0)
static u32 mem_type(u32 bits, VkMemoryPropertyFlags want)
{
    for (u32 i = 0; i < s_vk.mp.memoryTypeCount; i++) if ((bits >> i & 1u) && (s_vk.mp.memoryTypes[i].propertyFlags & want) == want) return i;
    die("no memory type"); return 0;
}
static int vk_create_host_buffer(vk_buffer* b, VkDeviceSize size, VkBufferUsageFlags usage)
{
    VkBufferCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage };
    CK(pvkCreateBuffer(s_vk.device, &ci, NULL, &b->buf));
    VkMemoryRequirements r; pvkGetBufferMemoryRequirements(s_vk.device, b->buf, &r);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size,
        .memoryTypeIndex = mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT) };
    CK(pvkAllocateMemory(s_vk.device, &ai, NULL, &b->mem)); CK(pvkBindBufferMemory(s_vk.device, b->buf, b->mem, 0));
    CK(pvkMapMemory(s_vk.device, b->mem, 0, VK_WHOLE_SIZE, 0, &b->ptr));
    b->size = size; b->coherent = 1;
    return 0;
}
static int vk_create_device_buffer(vk_buffer* b, VkDeviceSize size, VkBufferUsageFlags usage) { return vk_create_host_buffer(b, size, usage); }   /* host memory here: read below */
static void vk_destroy_buffer(vk_buffer* b)
{
    if (b->buf) { pvkDestroyBuffer(s_vk.device, b->buf, NULL); pvkFreeMemory(s_vk.device, b->mem, NULL); }
    memset(b, 0, sizeof *b);
}
static VkShaderModule vk_pass_module(const char* glsl, int stage, const char* what)
{
    static u32 spv[1 << 16]; static char log[8192]; u32 n = 0;
    if (rsx_glsl_to_spirv(glsl, stage, spv, 1u << 16, &n, log, sizeof log) || !n) { printf("%s: %s\n", what, log); die("shader"); }
    printf("  %s: %u words\n", what, n);
    VkShaderModuleCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = (size_t)n * 4u, .pCode = spv };
    VkShaderModule m; CK(pvkCreateShaderModule(s_vk.device, &ci, NULL, &m));
    return m;
}
void pc_fx_results(const uint32_t* rb, uint32_t n) { (void)rb; (void)n; }
static int s_test_air;                                             /* 7. the air is a fluid (pc_fx_fluid.h) */
#include "../vk_pc_fx.inc"
#include "../pc_fx_build.h"

static void device(void)
{
    HMODULE dll = LoadLibraryA("vulkan-1.dll");
    if (!dll) { printf("[SKIP] no Vulkan loader\n"); exit(0); }
    PFN_vkGetInstanceProcAddr gip = (PFN_vkGetInstanceProcAddr)(void*)GetProcAddress(dll, "vkGetInstanceProcAddr");
    PFN_vkCreateInstance ci = (PFN_vkCreateInstance)gip(NULL, "vkCreateInstance");
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_0 };
    VkInstanceCreateInfo ii = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    CK(ci(&ii, NULL, &s_vk.inst));
#define I(n) PFN_##n n = (PFN_##n)gip(s_vk.inst, #n)
    I(vkEnumeratePhysicalDevices); I(vkGetPhysicalDeviceMemoryProperties); I(vkCreateDevice); I(vkGetPhysicalDeviceProperties);
    pvkGetDeviceProcAddr = (PFN_vkGetDeviceProcAddr)gip(s_vk.inst, "vkGetDeviceProcAddr");
    VkPhysicalDevice pd[8]; u32 n = 8; vkEnumeratePhysicalDevices(s_vk.inst, &n, pd);
    if (!n) { printf("[SKIP] no Vulkan device\n"); exit(0); }
    s_vk.phys = pd[0];
    VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(s_vk.phys, &pp);
    printf("device: %s\n", pp.deviceName);
    vkGetPhysicalDeviceMemoryProperties(s_vk.phys, &s_vk.mp);
    const float pr = 1.0f;
    VkDeviceQueueCreateInfo qi = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &pr };
    VkDeviceCreateInfo di = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi };
    CK(vkCreateDevice(s_vk.phys, &di, NULL, &s_vk.device));
#define L(n) if (!(p##n = (PFN_##n)pvkGetDeviceProcAddr(s_vk.device, #n))) die(#n);
    FNS(L)
    pvkGetDeviceQueue(s_vk.device, 0, 0, &s_vk.q);
    VkCommandPool cp; VkCommandPoolCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT };
    CK(pvkCreateCommandPool(s_vk.device, &cpi, NULL, &cp));
    VkCommandBufferAllocateInfo ca = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp, .commandBufferCount = 1 };
    CK(pvkAllocateCommandBuffers(s_vk.device, &ca, &s_vk.cmd));
}

/* ---- the game's memory, and the job on it ---- */
#define GM (4u << 20)
static uint8_t G[GM + 64], S[0x400] __attribute__((aligned(16)));
static u32 s_rng;
static float rnd(float a, float b) { s_rng = s_rng * 1664525u + 1013904223u; return a + (b - a) * (float)(s_rng >> 8) / 16777216.0f; }
static u32 ri(u32 n) { return (u32)rnd(0, (float)n) % n; }
static void w32(uint8_t* p, u32 v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static u32 r32(const uint8_t* p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static void wf(uint8_t* p, float f) { u32 v; memcpy(&v, &f, 4); w32(p, v); }
static float rf(const uint8_t* p) { u32 v = r32(p); float f; memcpy(&f, &v, 4); return f; }
static void w16(uint8_t* p, u32 v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static u32 f2h(float x) { u32 b; memcpy(&b, &x, 4); const u32 m = b >> 16 & 0x7FFF; if (m < 0x3800) return 0; return (m > 0x477F ? 0x7BFF : (b - 0x38000000u) >> 13 & 0x7FFF) | (b >> 16 & 0x8000); }
static float h2f(u32 h) { const u32 m = h & 0x7FFF; u32 v = (h & 0x8000) << 16 | (m ? (m << 13) + 0x38000000u : 0); float f; memcpy(&f, &v, 4); return f; }
static const uint8_t* g_read(wws_njob* j, uint32_t ea, uint32_t n) { (void)j; return ea + n <= GM ? G + ea : NULL; }
static void g_put(wws_njob* j, uint32_t ea, const uint8_t* s, uint32_t n, const uint8_t* dc) { (void)j; (void)dc; if (ea + n <= GM) memcpy(G + ea, s, n); }
static uint32_t g_add(wws_njob* j, uint32_t ea, uint32_t v) { (void)j; const u32 o = r32(G + ea); w32(G + ea, o + v); return o; }
extern const wws_nmod wws_nmod_201;

typedef struct { uint8_t part[512][32]; u32 had; uint8_t pic[0x2400], coll[32 * 64], blk[256], pts[16 * 8], tri[12 * 4 + 16], trail[48 * 4]; u32 ntri, npts, trail_bytes; } World;
static World W;
#define EA_LIST 0x100u
#define EA_CUR  0x80u
#define EA_IN   0x1000u
#define EA_HDR  0x40000u
#define EA_PART 0x50000u
#define EA_VTX  0x80000u
/* the job: S and the particles are updated as the game's memory would be; the records stay at EA_VTX */
static u32 job(void)
{
    uint8_t* d = G + EA_IN;
    const u32 ncol = S[0x3E1], nb = (u32)S[0x3B4] << 8 | S[0x3B5];
#define PUT(p, n) do { memcpy(d, (p), (n)); d += ((n) + 15u) & ~15u; } while (0)
    w32(S + 0x128, EA_CUR); w32(S + 0x12C, EA_VTX + 0x80000u); w32(S + 0x3B0, W.had);
    PUT(S, 0x400);
    if (S[0x7C]) PUT(W.pic, 0x2400u);
    if (ncol) { PUT(W.coll, 64u * ncol); PUT(W.coll, 64u * ncol); }
    if (nb) { PUT(W.blk, 256u); PUT(W.pts, 16u * W.npts); if (W.ntri) PUT(W.tri, 12u * W.ntri); }
    PUT(W.trail, W.trail_bytes);
    PUT(W.part, 32u * W.had);
    const u32 total = (u32)(d - (G + EA_IN)); u32 n = 0;
    for (u32 o = 0; o < total; o += 0x4000u) { w32(G + EA_LIST + 8 * n, total - o > 0x4000u ? 0x4000u : total - o); w32(G + EA_LIST + 8 * n + 4, EA_IN + o); n++; }
    w32(G + EA_CUR, EA_VTX);
    uint8_t prm[8]; w32(prm, EA_HDR); w32(prm + 4, EA_PART);
    wws_njob j; memset(&j, 0, sizeof j);
    j.job = (const wws_job*)&j; j.buf[1].used = j.buf[1].load = j.buf[1].list = 1; j.buf[1].ea = EA_LIST; j.buf[1].size = 8 * n;
    j.params = prm; j.params_len = 8; j.read = g_read; j.put = g_put; j.atomic_add = g_add;
    if (!wws_nmod_201.run(&j)) { printf("declined %X\n", j.fallback); die("job 201"); }
    memcpy(S + 0x2E0, G + EA_HDR, 0x120);
    W.had = r32(S + 0x3B0);
    if (W.had > 512) die("too many particles");
    memcpy(W.part, G + EA_PART, 32u * W.had);
    return r32(S + 0x3E4);
}

/* ---- made-up emitters ---- */
enum { K_WIND = 1, K_NOISE = 2, K_COLL = 4, K_PLANE = 8, K_PIC = 16, K_RAMP = 32, K_TRAIL = 64, K_MESH = 128, K_MOVE = 256, K_TURN = 512, K_FAR = 1024, K_BOX = 2048, K_SHIFT = 4096 };
static void rowsf(uint8_t* p, const float m[3][4]) { for (int r = 0; r < 3; r++) for (int k = 0; k < 4; k++) wf(p + 16 * r + 4 * k, m[r][k]); }
static void rotation(float m[3][3])
{
    float q[4], l = 0; for (int k = 0; k < 4; k++) { q[k] = rnd(-1, 1); l += q[k] * q[k]; } l = 1.0f / sqrtf(l + 1e-9f); for (int k = 0; k < 4; k++) q[k] *= l;
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float r[3][3] = { { 1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w) }, { 2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w) }, { 2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y) } };
    memcpy(m, r, sizeof r);
}
static void unit(uint8_t* p, float w) { float v[3], l = 0; for (int k = 0; k < 3; k++) { v[k] = rnd(-1, 1); l += v[k] * v[k]; } l = 1.0f / sqrtf(l + 1e-9f); for (int k = 0; k < 3; k++) wf(p + 4 * k, v[k] * l); wf(p + 12, w); }
/* job 201's trail entry: from, to, the place on that line (halves: first, step), an angle, how many, how long they live */
static void trail_entry(uint8_t* e, u32 n, int now)
{
    (void)now;
    w16(e + 32, f2h(0.1f)); w16(e + 34, f2h(0.8f / (float)n)); w16(e + 36, f2h(rnd(-3, 3))); w16(e + 38, n); w16(e + 40, f2h(rnd(0.3f, 1.0f))); w16(e + 42, 0);
}
static double s_org[3], s_off[3]; static float s_at[3];
#define PF(o, v) wf(S + (o), (v))
#define P3(o, a, b, c) do { PF(o, a); PF((o) + 4, b); PF((o) + 8, c); } while (0)
static void make(u32 type, u32 spin, u32 kind, u32 n, u32 nborn)
{
    memset(S, 0, sizeof S); memset(&W, 0, sizeof W);
    const float reach = kind & K_FAR ? 20000.0f : 100.0f;
    for (int k = 0; k < 3; k++) s_at[k] = rnd(-reach, reach);          /* the emitter, world */
    const int now = 1000000 + (int)ri(100000);
    const float dt = 1.0f / 30.0f;
    unit(S, 0);
    const float pr[16] = { 0.7f, 0, 0, 0.1f, 0, 1.2f, 0, 0.2f, 0, 0, 1, 0.97f, 0, 0, 0, 0 };
    for (int k = 0; k < 16; k++) PF(0x10 + 4 * k, pr[k]);
    for (int k = 0; k < 4; k++) { PF(0x50 + 4 * k, 5.0f * k); PF(0x60 + 4 * k, 0.05f); }
    P3(0x70, 0.0f, 1.0f, 0.0f);
    S[0x7C] = (kind & K_PIC) != 0; S[0x7D] = (kind & K_RAMP) != 0;
    PF(0x80, -0.2f); PF(0x84, 0.02f); PF(0x88, 1.0f); P3(0x8C, 0.0f, 0.5f, 0.3f);
    float eye[3]; for (int k = 0; k < 3; k++) eye[k] = s_at[k] + rnd(-15, 15);
    for (int p = 0; p < 4; p++) {
        unit(S + 0xA0 + 16 * p, 0);
        float dd = 0; for (int k = 0; k < 3; k++) dd += rf(S + 0xA0 + 16 * p + 4 * k) * s_at[k];
        PF(0xAC + 16 * p, dd - rnd(1, 20));
    }
    unit(S + 0xE0, 0); unit(S + 0xF0, 0);
    for (int k = 0; k < 3; k++) PF(0x110 + 4 * k, eye[k]);
    w32(S + 0x120, (u32)now); PF(0x124, dt); PF(0x138, 0.7f);
    /* the definition */
    P3(0x140, -1, -1, -1); P3(0x14C, 1, 1, 1); P3(0x158, 0, 1, 0);
    P3(0x164, rnd(0.1f, 1), rnd(0, 2), rnd(-1, 0.5f)); P3(0x170, 1.0f, rnd(-0.5f, 0), rnd(-0.4f, 0)); PF(0x17C, 30.0f); PF(0x180, 60.0f);
    PF(0x184, 1.0f); PF(0x188, 4.0f); PF(0x18C, 0.0f); PF(0x190, 0.3f); PF(0x194, -0.4f); PF(0x198, 0.6f);
    PF(0x1AC, 0.05f); PF(0x1B0, 3.0f);
    w32(S + 0x1B4, kind & K_MESH ? 2 : kind & K_BOX ? 1 : 0); w32(S + 0x1B8, kind & K_MESH ? 2 : ri(2)); w32(S + 0x1BC, ri(3));
    PF(0x1C0, 1.0f); PF(0x1C4, 1.0f);
    P3(0x1E0, type == 1 ? 2.0f : 0.8f, type == 2 ? 3.0f : 0.5f, 0.2f);
    if (type == 2) w32(S + 0x1E8, spin);
    w32(S + 0x1EC, 1);
    for (int s = 0; s < 4; s++) for (int k = 0; k < 4; k++) { PF(0x1F0 + 32 * s + 8 * k, k == 3 ? 1.0f : 0.33f * k); w32(S + 0x1F4 + 32 * s + 8 * k, (ri(65536) << 16) | ri(256) << 8 | (100 + ri(156))); }
    PF(0x270, rnd(0, 2)); w32(S + 0x274, type); S[0x27C] = 4; S[0x27D] = 0x80;
    P3(0x280, rnd(0, 1), 1, 0.5f); P3(0x28C, 0.2f, 0.6f, 0); PF(0x298, 1.0f); PF(0x29C, 1.0f);
    P3(0x2A0, rnd(-1.5f, -0.1f), rnd(-1, 0), 0); P3(0x2AC, 0.9f, -0.5f, 0); P3(0x2B8, -0.1f, 0.3f, 0); PF(0x2C4, -0.2f); PF(0x2C8, 0.2f); P3(0x2CC, 0.2f, 0.5f, 0);
    if (kind & K_SHIFT) P3(0x2CC, 0, 0, 0);
    /* the emitter */
    float R[3][3], lm[3][4];
    rotation(R);
    const float sc = kind & K_MOVE ? 1.0f : rnd(0.5f, 2.0f);
    for (int r = 0; r < 3; r++) { for (int k = 0; k < 3; k++) lm[r][k] = R[r][k] * sc; lm[r][3] = s_at[r]; }
    if (kind & K_FAR) for (int r = 0; r < 3; r++) for (int k = 0; k < 4; k++) lm[r][k] = r == k ? 1.0f : 0.0f;    /* free particles live in the world */
    rowsf(S + 0x300, lm);
    w32(S + 0x2F8, 12345u + ri(1000000));
    float V[3][4] = { { 1, 0, 0, 0 }, { 0, 1, 0, dt * -9.8f }, { 0, 0, 1, 0 } };
    if (kind & K_TURN) { const float a = 2.0f * dt; V[0][0] = cosf(a); V[0][1] = -sinf(a); V[1][0] = sinf(a); V[1][1] = cosf(a); }
    for (int r = 0; r < 3; r++) for (int k = 0; k < 3; k++) V[r][k] *= 1.0f - 0.5f * dt;
    rowsf(S + 0x330, V);
    float M[3][4] = { { 0 } };
    if (kind & K_MOVE) { M[0][3] = 3.0f; M[1][3] = -1.0f; M[0][1] = 0.0f; }
    rowsf(S + 0x360, M);
    if (kind & (K_WIND | K_NOISE)) { S[0x3BA] = 1; PF(0x390, 3); PF(0x394, 0.5f); PF(0x398, -2); PF(0x39C, 2.5f); PF(0x3A0, 0.7f); PF(0x3A4, kind & K_NOISE ? 2.0f : 0.0f); }
    PF(0x3A8, 1.0f); PF(0x3AC, 4.0f);
    S[0x3E2] = 1;
    /* what follows is in the particles' space */
    float at[3] = { 0, 0, 0 };
    if (kind & K_FAR) memcpy(at, s_at, sizeof at);
    for (int k = 0; k < 3; k++) s_org[k] = kind & K_FAR ? floor(at[k]) : 0.0;
    if (kind & K_PLANE) { S[0x3E0] = 2; unit(S + 0x3C0, 0); unit(S + 0x3D0, 0);
        for (int p = 0; p < 2; p++) { float q = 0; for (int k = 0; k < 3; k++) q += rf(S + 0x3C0 + 16 * p + 4 * k) * at[k]; PF(0x3CC + 16 * p, q - rnd(0.2f, 1.5f)); } }
    if (kind & K_COLL) {
        S[0x3E1] = 2;
        for (int c = 0; c < 2; c++) {
            float Q[3][3]; rotation(Q);
            for (int k = 0; k < 3; k++) for (int r = 0; r < 3; r++) wf(W.coll + 64 * c + 16 * k + 4 * r, Q[r][k] * 1.2f);
            for (int r = 0; r < 3; r++) wf(W.coll + 64 * c + 48 + 4 * r, s_at[r] + rnd(-1.5f, 1.5f)); wf(W.coll + 64 * c + 60, 1.0f);
        }
    }
    for (u32 k = 0; k < sizeof W.pic; k++) W.pic[k] = (uint8_t)ri(60);
    /* the births: the emitter's matrix in the particles' space, both motions the same */
    w16(S + 0x3B4, nborn);
    for (int k = 0; k < 4; k++) wf(W.blk + 20 * k, 1.0f);
    for (int k = 0; k < 3; k++) wf(W.blk + 48 + 4 * k, at[k]);
    memcpy(W.blk + 0x40, G, 0);
    for (int k = 0; k < 4; k++) { wf(W.blk + 0x40 + 20 * k, 1.0f); wf(W.blk + 0x80 + 20 * k, 1.0f); }
    if (nborn) { wf(W.blk + 0xD0, 0.02f); wf(W.blk + 0xE0, -0.3f * dt / (float)nborn); wf(W.blk + 0xE4, -dt / (float)nborn);   /* (negative: the moments lie in the step that has passed) */ }
    wf(W.blk + 0xF4, 1.1f);
    PF(0x178 + 0x20, 0.6f); PF(0x19C, 0.4f); PF(0x1A0, 1.5f); PF(0x1A4, 0.4f); PF(0x1A8, 1.2f);
    if (kind & K_MESH) {
        W.npts = 4; W.ntri = 2; w16(S + 0x1CC, 4); w16(S + 0x1CE, 2); PF(0x1C8, 2.0f);
        const float pt[4][3] = { { -1, 0, -1 }, { 1, 0, -1 }, { 1, 0, 1 }, { -1, 0, 1 } };
        for (int p = 0; p < 4; p++) for (int k = 0; k < 3; k++) wf(W.pts + 16 * p + 4 * k, pt[p][k]);
        for (int t = 0; t < 2; t++) { wf(W.tri + 12 * t, 1.0f); w16(W.tri + 12 * t + 4, 0); w16(W.tri + 12 * t + 6, 1 + (u32)t); w16(W.tri + 12 * t + 8, 2 + (u32)t); }
    }
    if (kind & K_TRAIL) {                                             /* another effect's particles leave some of ours */
        W.trail_bytes = 96; u32 all = 0;
        for (u32 t = 0; t < 2; t++) for (int k = 0; k < 12; k++) wf(W.trail + 48 * t + 4 * k, rnd(-2, 2));
        for (u32 t = 0; t < 2; t++) { const u32 m = 1 + ri(9); trail_entry(W.trail + 48 * t, m, now); all += m; }
        w16(S + 0x3B6, all); w16(S + 0x3B8, 96);
    }
    /* particles that live already */
    W.had = n;
    for (u32 i = 0; i < n; i++) {
        uint8_t* p = W.part[i];
        for (int k = 0; k < 3; k++) wf(p + 4 * k, at[k] + rnd(-3, 3));
        const float life = rnd(0.5f, 3.0f);
        w32(p + 12, (u32)(now - (int)(rnd(0.0f, 1.05f) * life * 1440.0f)));
        w16(p + 16, f2h(life)); for (int k = 0; k < 3; k++) w16(p + 18 + 2 * k, f2h(rnd(-3, 3)));
        w16(p + 24, f2h(rnd(0.3f, 1.5f)));
        w16(p + 26, type == 4 ? ri(65536) : f2h(rnd(-3.1f, 3.1f)));
        p[28] = (uint8_t)ri(256); p[29] = (uint8_t)ri(256); p[30] = (uint8_t)ri(4); p[31] = 0;
        if (type == 3 || type == 5) w16(p + 26, f2h(rnd(0.2f, 1.0f)));
    }
}

/* ---- the GPU's side ---- */
static pc_fx_packet P;
static const uint32_t* s_vtx; static const uint32_t* s_cmd; static const uint32_t* s_rb; static const uint32_t* s_st;
static void corners(void)
{
    static const float c[4][4] = { { -1, -1, 0, 1 }, { 1, -1, 1, 1 }, { 1, 1, 1, 0 }, { -1, 1, 0, 0 } };   /* the game's counts: 4 and 12 */
    memset(P.g.corner, 0, sizeof P.g.corner); memcpy(P.g.corner[0], c, sizeof c);
    for (u32 k = 0; k < 12u; k++) for (u32 q = 0; q < 4; q++) P.g.corner[1][k][q] = c[k & 3u][q] * (float)(2u + k / 4u) + 0.125f * (float)k;
}
static void packet(int exact)
{
    if (!P.data) P.data = (uint32_t*)malloc(PC_FX_WORDS * 4u);
    P.n_em = 0; P.n_words = 0; P.n_rows = 0; P.serial++;
    memset(P.where, 0xFF, sizeof P.where);
    pc_fx_build_globals(S, &P.g); corners();
    P.g.misc[3] = 0; P.n_words = 0x2400u / 4u;
    for (u32 k = 0; k < 0x2400u / 4u; k++) P.data[k] = (u32)W.pic[4 * k] | (u32)W.pic[4 * k + 1] << 8 | (u32)W.pic[4 * k + 2] << 16 | (u32)W.pic[4 * k + 3] << 24;
    if (exact) P.g.misc[2] |= FXG_EXACT;
}
static pc_fx_src source(void)
{
    const u32 nb = (u32)S[0x3B4] << 8 | S[0x3B5];
    pc_fx_src q; memset(&q, 0, sizeof q);
    q.S = S; q.coll = W.coll; if (nb) { q.blk = W.blk; q.pts = W.pts; q.tri = W.tri; }
    if (W.trail_bytes) { q.trail = W.trail; q.trail_bytes = W.trail_bytes; }
    memcpy(q.org, s_org, sizeof q.org);
    return q;
}
/* S's emitter into the packet; `extra`: particles that live already, as the job left them at `prev`, behind the births. -> how many in all */
static u32 emitter(u32 slot, u32 first, u32 extra, u32 per, int prev)
{
    fxg_em* e = &P.em[P.n_em]; pc_fx_src q = source();
    if (extra) { q.old = W.part[0]; q.n_old = extra; q.old_at = prev; }
    uint32_t* const coll = P.data + P.n_words; const u32 ncol = S[0x3E1], wc = P.n_words;
    P.n_words += ncol * FXG_COLL_WORDS;
    uint32_t* const b = P.data + P.n_words;
    const int nb = pc_fx_build(&q, e, (float*)coll, b);
    if (nb < 0) return ~0u;
    const u32 all = (u32)nb;
    for (u32 i = 0; i < all; i++) b[FXG_BIRTH_WORDS * i + 8] = (first + i) & 511u;
    e->a[0] = slot; e->a[1] = 512; e->a[3] = per | (per == 12u) << 8;
    e->b[0] = all; e->b[1] = P.n_words; e->b[3] = wc; P.n_words += all * FXG_BIRTH_WORDS;
    e->c[0] = 0; e->c[1] = (PC_FX_ROWS - 512u * 3u * (P.n_em + 1u)); e->c[2] = (u32)prev; e->c[3] = slot | 0x10000u;
    if (P.n_em) e->c[0] = P.n_em * 512u * 12u;
    memset(e->mask, 0, sizeof e->mask);
    for (u32 i = 0; i < all; i++) { const u32 x = (first + i) & 511u; e->mask[x >> 7][x >> 5 & 3u] |= 1u << (x & 31u); }
    P.where[slot] = (uint16_t)P.n_em++;
    return (u32)nb;
}
static void go(void)
{
    static u32 fif, used;
    if (vk_fx_init()) die("vk_fx_init");
    vk_fx_args a;
    if (vk_fx_fill(&s_fx.slot[fif][used], &P, &a)) die("vk_fx_fill");
    CK(pvkResetCommandBuffer(s_vk.cmd, 0));
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    CK(pvkBeginCommandBuffer(s_vk.cmd, &bi));
    vk_fx_run((const u8*)&a);
    CK(pvkEndCommandBuffer(s_vk.cmd));
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &s_vk.cmd };
    CK(pvkQueueSubmit(s_vk.q, 1, &si, VK_NULL_HANDLE)); CK(pvkQueueWaitIdle(s_vk.q));
    s_vtx = (const uint32_t*)s_fx.vtx.ptr; s_cmd = (const uint32_t*)s_fx.cmd.ptr; s_rb = (const uint32_t*)s_fx.slot[fif][used].rb.ptr; s_st = (const uint32_t*)s_fx.state.ptr;
    if (++used == VK_FX_RING) { used = 0; fif ^= 1u; }
}
static float vf(u32 v, u32 row, u32 k) { float f; memcpy(&f, s_vtx + (v * 5u + row) * 4u + k, 4); return f; }

static int s_talk;
typedef struct { double pos, axis, width, frame, fade, box; int colour; } Worst;
static void up(double* w, double v) { if (!(v <= *w)) *w = v; }
/* the GPU's sprites of the emitter in the packet against the job's records; -> how many do not match within tol */
static u32 compare(u32 n, u32 per, double tol, Worst* w)
{
    static uint8_t used[1024]; memset(used, 0, sizeof used);
    const u32 m = s_rb[1]; u32 bad = m > n ? m - n : n - m;
    for (u32 i = 0; i < n; i++) {
        const uint8_t* r = G + EA_VTX + 36u * i;
        double best = 1e30; u32 at = ~0u;
        for (u32 q = i > 6 ? i - 6 : 0; q < i + 7 && q < m; q++) {       /* (equal distances may come in another order) */
            if (used[q]) continue;
            double d = 0; for (u32 k = 0; k < 3; k++) d += fabs(vf(q * per, 0, k) - s_off[k] - rf(r + 4 * k));
            for (u32 k = 0; k < 4; k++) d += 0.2 * fabs(vf(q * per, 2, k) - h2f((u32)r[16 + 2 * k] << 8 | r[17 + 2 * k]));
            if (d < best) { best = d; at = q; }
        }
        if (at == ~0u || best > 20.0 * tol + 0.02) { bad++; if (s_talk) printf("    %u of %u: nothing within %.4f\n", i, n, best); continue; }   /* (one at a plane's edge must not take its neighbour's partner) */
        used[at] = 1;
        double dp = 0, da = 0, dw, df, dx = 0; int dc = 0;
        for (u32 k = 0; k < 3; k++) { const double e = fabs(vf(at * per, 0, k) - s_off[k] - rf(r + 4 * k)); if (!(e <= dp)) dp = e; }
        for (u32 k = 0; k < 3; k++) { const double v = h2f((u32)r[16 + 2 * k] << 8 | r[17 + 2 * k]), e = fabs(vf(at * per, 2, k) - v) - fabs(v) * 1e-3; if (!(e <= da)) da = e; }
        { const double v = h2f((u32)r[22] << 8 | r[23]); dw = fabs(vf(at * per, 2, 3) - v) - fabs(v) * 1e-3; }
        df = fabs(vf(at * per, 0, 3) - rf(r + 12)); if (df > 0.5) df = 1.0 - df;
        for (u32 k = 0; k < 4; k++) { const int e = abs((int)(vf(at * per, 1, k) * 255.0f + 0.5f) - (int)r[24 + k]); if (e > dc) dc = e; }
        for (u32 k = 0; k < 3; k++) { const double v = h2f((u32)r[28 + 2 * k] << 8 | r[29 + 2 * k]), e = fabs(vf(at * per, 4, k) - v) - fabs(v) * 1e-3; if (!(e <= dx)) dx = e; }
        for (u32 c = 1; c < per; c++) for (u32 row = 0; row < 5; row++) if (row != 3 && memcmp(s_vtx + (at * per * 5 + row) * 4, s_vtx + ((at * per + c) * 5 + row) * 4, 16)) dc = 999;
        for (u32 c = 0; c < per; c++) if (memcmp(s_vtx + ((at * per + c) * 5 + 3) * 4, P.g.corner[per == 12u][c], 16)) dc = 998;
        const int ok = dp <= tol && da <= tol && dw <= tol && df <= 1e-3 && dx <= 2e-3 && dc <= 2;
        if (!ok && s_talk) printf("    %u of %u (gpu %u of %u): pos %.4f axis %.4f width %.4f frame %.4f fade %.4f colour %d | job %.3f %.3f %.3f gpu %.3f %.3f %.3f\n", i, n, at, m, dp, da, dw, df, dx, dc,
            rf(r), rf(r + 4), rf(r + 8), vf(at * per, 0, 0), vf(at * per, 0, 1), vf(at * per, 0, 2));
        if (!ok) { bad++; if (bad > n / 50 + 1) continue; }
        up(&w->pos, dp); up(&w->axis, da); up(&w->width, dw); up(&w->frame, df); up(&w->fade, dx); if (dc > w->colour) w->colour = dc;
    }
    if (n) for (u32 k = 0; k < 6; k++) { float f; memcpy(&f, s_rb + 2 + k, 4); const double g = (double)f + s_org[k % 3], v = rf(S + 0x2E0 + 4 * k); up(&w->box, k < 3 ? g - v : v - g); }   /* it holds the job's: every live particle is in it, not only the drawn */
    return bad;
}
/* the whole scene 20 to 60 thousand units away and back: for the GPU's side only, the job then runs where it was made (its own
 * rounding at such a distance is metres a second with colliders, tools/spuemu/j201/README.txt). The noise is not the same there. */
static void shift(int dir)
{
    static uint8_t S0[0x400], C0[sizeof W.coll], P0[sizeof W.part], B0[256]; static double o0[3];
    if (dir > 0) { memcpy(S, S0, sizeof S0); memcpy(W.coll, C0, sizeof C0); memcpy(W.part, P0, sizeof P0); memcpy(W.blk, B0, 256); return; }
    memcpy(S0, S, sizeof S0); memcpy(C0, W.coll, sizeof C0); memcpy(P0, W.part, sizeof P0); memcpy(B0, W.blk, 256); (void)o0;
    static const float by[3] = { 32768.0f, -16384.0f, 49152.0f };
    for (int k = 0; k < 3; k++) { s_off[k] = by[k]; PF(0x110 + 4 * k, rf(S + 0x110 + 4 * k) + by[k]); PF(0x30C + 16 * k, rf(S + 0x30C + 16 * k) + by[k]); }
    for (int p = 0; p < 4; p++) { double d = rf(S + 0xAC + 16 * p); for (int k = 0; k < 3; k++) d += rf(S + 0xA0 + 16 * p + 4 * k) * (double)by[k]; PF(0xAC + 16 * p, (float)d); }
    for (int c = 0; c < 2; c++) for (int k = 0; k < 3; k++) wf(W.coll + 64 * c + 48 + 4 * k, rf(W.coll + 64 * c + 48 + 4 * k) + by[k]);
}
/* ---- 2. running: births every `step` ticks of the CPU's side, pictures every `frame` ticks ---- */
typedef struct { double mean[3], spread, n, gap; } Cloud;
static int s_last; static u32 s_seed0;
static int s_smoke, s_split; static float s_mover[2][4]; static int s_movers;      /* 6. smoke, and somebody in it */
static Cloud run(u32 type, u32 kind, int step, int frame, int poison, int by_job, int jitter)
{
    make(type, 0, kind, 0, 0); memset(s_off, 0, sizeof s_off);
    for (int k = 0; k < 3; k++) PF(0x19C + 4 * k, 0);
    PF(0x19C, 0.9f); PF(0x1A0, 0.1f);                                 /* lives: under 1.1 s */
    P3(0x2CC, 0, 0, 0);
    uint8_t S0[0x400]; memcpy(S0, S, sizeof S0);
    const int t0 = (int)r32(S + 0x120), end = t0 + 2 * 1440; u32 head = 0; int prev = t0, next = t0, now = t0;
    static int births[4096]; u32 nbirths = 0; u32 seed = s_seed0; static uint8_t ring[512]; memset(ring, 0, sizeof ring);
    u32 drawn = 0; int first = 0, took = step, wait = step; int32_t until = 0; double owed = 0; const float drag = -0.5f, grav = -9.8f;
    for (; now <= end; now += frame) {
        const int due = now >= next;
        if (due && first) { took = now - s_last; } if (due) s_last = now;
        if (due && !first) first = took;
        u32 nb = 0;
        if (due) { owed += took / 6.0; nb = (u32)(owed + 1e-6); owed -= nb; }              /* 240 a second */
        w32(S + 0x120, (u32)now); w16(S + 0x3B4, nb); w32(S + 0x2F8, seed);
        const float own = (float)took / 1440.0f;
        const float V[3][4] = { { 1 + drag * own, 0, 0, 0 }, { 0, 1 + drag * own, 0, grav * own }, { 0, 0, 1 + drag * own, 0 } }, motion[8] = { 0, grav, 0, drag, 0, 1, 0, 0 };
        rowsf(S + 0x330, V);
        PF(0x124, poison ? 7.7f : own);
        wf(W.blk + 0xE0, -(float)(owed / 240.0)); wf(W.blk + 0xE4, nb ? -1.0f / 240.0f : 0.0f); wf(W.blk + 0xD0, 0.0f);   /* as the game gives them */
        if (by_job) { if (due) { seed++; next = now + step; } drawn = job(); continue; }
        packet(0);
        fxg_em* e = &P.em[P.n_em]; pc_fx_src q = source(); q.dt = own; q.motion = motion; if (due) { static const int w3[4] = { 48, 96, 192, 20 }; wait = jitter ? w3[ri(4)] : step; pc_fx_births(&q, &until, now, took, wait, frame); }
        uint32_t* const b = P.data + P.n_words;
        if (s_split) { q.real = 1; q.split = 3.0f; q.max_all = 400; wf(S + 0x2AC, 120.0f); }
        const int got = pc_fx_build(&q, e, NULL, b);
        if (got < 0) die("run: not built");
        if (s_split) for (int i = 0; i < got; i++) b[9 * i + 7] = (b[9 * i + 7] & ~2u) | (s_split > 1 ? 2u : 0u);
        for (int i = 0; i < got; i++) { b[9 * i + 8] = (head + (u32)i) & 511u; if (nbirths < 4096) births[nbirths++] = (int)b[9 * i + 3]; }
        if (s_smoke) {
            static int told; if (!told++) printf("     (the smoke's emitter had: drag %g %g %g, acc %g %g %g %g, carry %g %g %g, wind %g; now: a drag of 0.5 a second, no weight, no wind)\n", e->grav[0], e->grav[1], e->grav[2], e->acc[0], e->acc[1], e->acc[2], e->acc[3], e->carry[0], e->carry[1], e->carry[2], e->wind[3]);

            memset(e->grav, 0, 12); memset(e->acc, 0, 16); e->acc[3] = -0.5f; memset(e->carry, 0, 12); memset(e->wind, 0, 16);
            memset(P.g.plane, 0, sizeof P.g.plane); P.g.misc[2] &= ~3;      /* seen wherever it goes (no edge of the picture, no far end, no fading): who is not seen is not in the mean */
            e->alpha[0] = 1; e->alpha[1] = e->alpha[2] = 0; e->alpha[3] = 1.0e6f; e->fade[0] = e->fade[1] = 1; e->fade[2] = 1.0e6f;
            e->a[2] |= FXG_SMOKE << 8; memcpy(P.g.mover, s_mover, sizeof s_mover); P.g.hit[4][2] = (float)s_movers; }
        head += (u32)got;
        e->a[0] = 900; e->a[1] = 512; e->a[3] = 4; e->b[0] = (u32)got; e->b[1] = P.n_words; P.n_words += 9u * (u32)got;
        e->c[0] = 0; e->c[1] = PC_FX_ROWS - 1536u; e->c[2] = (u32)prev; e->c[3] = 1;
        memset(e->mask, 0, sizeof e->mask);
        for (u32 i = head > 500 ? head - 500 : 0; i < head; i++) { const u32 x = i & 511u; e->mask[x >> 7][x >> 5 & 3u] |= 1u << (x & 31u); }
        P.where[900] = 0; P.n_em = 1;
        go(); drawn = s_rb[1]; prev = now;
        if (due) { seed++; next = now + wait; }
    }
    Cloud c; memset(&c, 0, sizeof c); c.n = drawn;
    for (u32 i = 0; i < drawn; i++) for (u32 k = 0; k < 3; k++) c.mean[k] += (by_job ? rf(G + EA_VTX + 36u * i + 4 * k) : vf(i * 4, 0, k)) / (double)drawn;
    for (u32 i = 0; i < drawn; i++) { double d = 0; for (u32 k = 0; k < 3; k++) { const double v = (by_job ? rf(G + EA_VTX + 36u * i + 4 * k) : vf(i * 4, 0, k)) - c.mean[k]; d += v * v; } c.spread += sqrt(d) / drawn; }
    for (u32 i = 1; i < nbirths; i++) for (u32 k = i; k && births[k] < births[k - 1]; k--) { const int x = births[k]; births[k] = births[k - 1]; births[k - 1] = x; }   /* (a step's youngest is its first) */
    for (u32 i = 1; i < nbirths; i++) up(&c.gap, abs(births[i] - births[i - 1]));
    return c;
}
/* the same over 24 starts of the random numbers: one picture holds about 115 particles, too few to compare */
static Cloud runs(u32 rng, u32 type, int step, int frame, int poison, int by_job, int jitter)
{
    Cloud a; memset(&a, 0, sizeof a);
    for (u32 k = 0; k < 24; k++) {
        s_rng = rng; s_seed0 = 777u + k * 0x9E3779B1u;
        const Cloud c = run(type, 0, step, frame, poison, by_job, jitter);
        for (int q = 0; q < 3; q++) a.mean[q] += c.mean[q] / 24; a.spread += c.spread / 24; a.n += c.n / 24; if (c.gap > a.gap) a.gap = c.gap;
    }
    return a;
}
/* ---- 5. one at a time: `rate` a second that live for the time between two; how many are alive in the frames ---- */
static void singles(double rate, int period, int even, double share[4])
{
    make(0, 0, 0, 0, 0); memset(s_off, 0, sizeof s_off);
    static int b[100000], known[100000]; u32 n = 0; memset(share, 0, 4 * sizeof *share);
    const int life = (int)(1440.0 / rate + 0.5), t0 = (int)r32(S + 0x120);
    int now = t0, last = t0, frame = 12, wait = period; int32_t until = 0; float frac = 0; u32 frames = 0, lo = 0;
    PF(0x19C, 1.0f / (float)rate); PF(0x1A0, 0.0f);
    while (now < t0 + 60 * 1440) {
        frame = 9 + (int)ri(7); now += frame;                                                  /* 95 to 160 frames a second */
        const int el = now - last;
        if (el + frame / 2 >= period) {
            float acc = frac + (float)rate * ((float)el / 1440.0f); const u32 nb = (u32)acc; frac = acc - (float)nb;
            last = now; wait = period > frame ? (period - frame / 2 + frame - 1) / frame * frame : frame;
            w32(S + 0x120, (u32)now); w16(S + 0x3B4, nb);
            wf(W.blk + 0xE0, -frac / (float)rate); wf(W.blk + 0xE4, -1.0f / (float)rate);
            packet(0);
            fxg_em* e = &P.em[0]; pc_fx_src q = source(); q.dt = (float)el / 1440.0f;
            pc_fx_births(&q, &until, now, el, wait, frame); if (!even) { int l = wait - (int)q.birth_at; if (l < el / 4 + 1) l = el / 4 + 1; q.birth_scale = (float)l / (float)el; q.birth_step = 0.0f; until = now + (int)q.birth_at + l; }   /* v0.7.0's */
            const int got = pc_fx_build(&q, e, NULL, P.data);
            if (got != (int)nb) die("singles: not built");
            for (int i = got; i-- > 0 && n < 100000;) { known[n] = now; b[n++] = (int)P.data[9 * i + 3]; }
        }
        if (now < t0 + 1440) continue;
        u32 alive = 0;
        while (lo < n && b[lo] + life < now - 1440) lo++;
        for (u32 i = lo; i < n; i++) alive += known[i] <= now && b[i] <= now && b[i] + life > now;
        share[alive < 3 ? alive : 3] += 1; frames++;
    }
    for (int k = 0; k < 4; k++) share[k] *= 100.0 / (frames ? frames : 1);
}
static u32 bits(void) { const u32 r = ri(12); return r == 0 ? 0x7FC00000u : r == 1 ? 0xFF800000u : r == 2 ? 0x7F800000u : r == 3 ? 0xFFFFFFFFu : r == 4 ? 0x7F7FFFFFu : r == 5 ? 0x00000001u : r == 6 ? 0u : r == 7 ? 0x80000000u : r == 8 ? 0x60000000u : (ri(65536) << 16 | ri(65536)); }
int main(int argc, char** argv)
{
    int fails = 0;
    for (int k = 1; k < argc; k++) if (!strcmp(argv[k], "talk")) s_talk = 1;
    printf("sizeof fxg_em %u, fxg_globals %u\n", (u32)sizeof(fxg_em), (u32)sizeof(fxg_globals));
    device();
    /* ---- 1. one step ---- */
    static const struct { const char* n; u32 kind; double tol; } C[] = {
        { "plain", 0, 2e-3 }, { "box", K_BOX, 2e-3 }, { "mesh", K_MESH, 2e-3 }, { "moving", K_MOVE | K_BOX, 2e-3 }, { "turn", K_TURN, 3e-3 }, { "wind", K_WIND, 2e-3 }, { "noise", K_NOISE, 2e-2 },
        { "colliders", K_COLL, 4e-3 }, { "planes", K_PLANE, 4e-3 }, { "picture", K_PIC, 2e-3 }, { "ramp", K_RAMP, 2e-3 }, { "both fades", K_PIC | K_RAMP, 2e-3 }, { "far", K_FAR, 1.6e-2 },
        { "far, more", K_FAR | K_WIND | K_PLANE | K_PIC, 2e-2 },
        { "far, moving", K_FAR | K_MOVE | K_BOX, 2e-2 },
        { "shifted", K_SHIFT | K_WIND | K_PLANE | K_COLL | K_PIC, 3e-2 },     /* (no carry: the job puts the inverse's translation into that speed) */ { "trail", K_TRAIL, 2e-3 }, { "all", K_BOX | K_MOVE | K_TURN | K_NOISE | K_PLANE | K_COLL | K_PIC | K_RAMP, 3e-2 } };
    for (u32 c = 0; c < sizeof C / sizeof C[0]; c++) {
        Worst w; memset(&w, 0, sizeof w); u32 drawn = 0, bad = 0, jobs = 0, alive = 0;
        for (u32 type = 0; type < 6; type++) for (u32 spin = 0; spin < (type == 2 ? 3u : 1u); spin++) for (u32 seed = 0; seed < 6; seed++) {
            s_rng = seed * 7919u + type * 131u + spin * 17u + c * 100003u + 1u;
            const u32 n = seed == 0 ? 5 : 40 + ri(400), nb = seed == 1 ? 0 : 1 + ri(60);
            make(type, spin, C[c].kind, n, nb); memset(s_off, 0, sizeof s_off);
            if (C[c].kind & K_SHIFT) shift(-1);
            packet(1);
            const u32 per = seed & 1u ? 12 : 4;
            if (emitter(seed + 10 * type, 0, n, per, 0) == ~0u) { printf("  not built: %s type %u\n", C[c].n, type); fails++; continue; }
            go();
            if (C[c].kind & K_SHIFT) shift(+1);
            const u32 d = job();
            const u32 b = compare(d, per, C[c].tol, &w);
            if (s_talk && b) printf("    type %u spin %u seed %u: %u + %u births, trail %u; job drew %u, gpu %u\n", type, spin, seed, n, nb, (u32)S[0x3B6] << 8 | S[0x3B7], d, s_rb[1]);
            if (s_rb[10] != W.had) { bad += 1000; if (jobs < 1000) printf("  %s type %u seed %u: alive %u, job %u\n", C[c].n, type, seed, s_rb[10], W.had); }
            drawn += d; bad += b; jobs++; alive += W.had;
        }
        const int fail = bad > drawn / 200u + 2u || w.box > C[c].tol * 4;
        fails += fail;
        printf("%-4s %-10s %2u jobs, %5u alive, %5u drawn, %3u off | worst: position %.5f axis %.5f width %.5f frame %.5f fade %.5f colour %d box %.4f\n",
               fail ? "FAIL" : "ok", C[c].n, jobs, alive, drawn, bad, w.pos, w.axis, w.width, w.frame, w.fade, w.colour, w.box);
    }
    /* ---- 2. running ---- */
    for (u32 type = 0; type < 6; type++) {
        static const struct { const char* n; int step, frame, poison, jitter; } R[] = { { "120 Hz, 120 pictures", 12, 12, 0, 0 }, { "30 Hz, 30 pictures", 48, 48, 0, 0 },
            { "30 Hz, 144 pictures", 48, 10, 0, 0 }, { "15 Hz, 144 pictures", 96, 10, 0, 0 }, { "7.5 Hz, 144 pictures", 192, 10, 0, 0 }, { "7.5 Hz, the shared length wrong", 192, 10, 1, 0 },
            { "7.5 Hz, moved at 7.5 Hz", 192, 192, 0, 0 }, { "72 to 7.5 Hz by turns", 48, 10, 0, 1 } };
        const Cloud j = runs(4242 + type, type, 12, 12, 0, 1, 0);        /* the job at 120 Hz: the PS3's own step moves a newborn a whole frame before its birth */
        for (u32 r = 0; r < sizeof R / sizeof R[0]; r++) {
            const Cloud g = runs(4242 + type, type, R[r].step, R[r].frame, R[r].poison, 0, R[r].jitter);
            double d = 0; for (int k = 0; k < 3; k++) d += (g.mean[k] - j.mean[k]) * (g.mean[k] - j.mean[k]); d = sqrt(d);
            /* a step of 1/30 s is itself off by gravity x step x life / 2 = 0.16, the PS3's own job too. The last row changes its
             * rate at every turn, as no emitter does: only bounded (3 births of a 20-tick turn laid over the next 192: 64 ticks) */
            const int w = R[r].jitter, fail = d > (w ? 0.5 : 0.18) || fabs(g.spread / j.spread - 1) > (w ? 0.08 : 0.05) || fabs(g.n / j.n - 1) > (w ? 0.1 : 0.06) || g.gap > (w ? 65 : 9);
            fails += fail;
            if (fail || type == 0) printf("%-4s running, type %u, %-32s drawn %3.0f (job %3.0f), middle off by %.3f, spread %.3f (job %.3f), longest gap between births %.0f ticks\n",
                                          fail ? "FAIL" : "ok", type, R[r].n, g.n, j.n, d, g.spread, j.spread, g.gap);
        }
    }
    /* ---- 5. one at a time ---- */
    {
        static const double rate[] = { 60, 45, 30, 20, 15, 10, 5, 2, 1 }; static const int period[] = { 0, 48, 96, 192 };
        for (u32 p = 0; p < 4; p++) {
            double worst = 0, was = 0; char t[300]; int at = 0; t[0] = 0;
            for (u32 k = 0; k < sizeof rate / sizeof rate[0]; k++) {
                double a[4], o[4]; s_rng = 99; singles(rate[k], period[p], 1, a); s_rng = 99; singles(rate[k], period[p], 0, o);
                up(&worst, 100 - a[1]); up(&was, 100 - o[1]);
                at += snprintf(t + at, sizeof t - (size_t)at, " %g:%.0f(%.0f)", rate[k], 100 - a[1], 100 - o[1]);
            }
            const int fail = worst > 6.0; fails += fail;
            printf("%-4s one at a time, a turn every %3d ticks: frames with none or two %.1f %% at the worst (as v0.7.0 had it %.0f %%);%s\n", fail ? "FAIL" : "ok", period[p], worst, was, t);
        }
    }
    /* ---- 3. extremes ---- */
    {
        u32 ran = 0, refused = 0, bad = 0, drawn = 0;
        for (u32 seed = 0; seed < 3000; seed++) {
            s_rng = seed * 6007u + 5u;
            make(ri(6), ri(3), ri(4096), ri(400), ri(60));
            const u32 hits = 1 + ri(12), where = seed % 3;
            for (u32 h = 0; h < hits; h++) {
                if (where == 0 || h % 3 == 0) w32(W.part[ri(400)] + 4 * ri(8), bits());
                if (where == 1) { static const u32 at[] = { 0x158, 0x164, 0x170, 0x17C, 0x184, 0x18C, 0x194, 0x19C, 0x1A4, 0x1AC, 0x1C0, 0x1E0, 0x1F0, 0x270, 0x280, 0x298, 0x2A0, 0x2AC, 0x2B8, 0x2C4, 0x2CC, 0x300, 0x310, 0x330, 0x340, 0x360, 0x390, 0x39C, 0x3A8, 0x3C0, 0x3D0 };
                                  w32(S + at[ri(sizeof at / 4)] + 4 * ri(3), bits()); }
                if (where == 2) { static const u32 at[] = { 0, 0x10, 0x20, 0x50, 0x60, 0x70, 0x80, 0x8C, 0xA0, 0xB0, 0xE0, 0xF0, 0x110, 0x138 }; w32(S + at[ri(sizeof at / 4)] + 4 * ri(3), bits());
                                  w32(W.coll + 4 * ri(32), bits()); w32(W.blk + 4 * ri(62), bits()); }
            }
            packet(0);
            if (emitter(700 + seed % 50, 0, W.had, 4, (int)r32(S + 0x120) - (int)(seed % 5 ? ri(400) : ri(1u << 30))) == ~0u) { refused++; continue; }
            s_test_air = seed & 1u; if (s_test_air) P.em[0].a[2] |= FXG_SMOKE << 8;
            go(); ran++;
            if (s_test_air) { const float* f = (const float*)s_fx.fluid.ptr; for (u32 k = 0; k < 4u * FXL_X * FXL_Y * FXL_Z; k += 1u + (seed & 6u)) if (!(f[k] - f[k] == 0.0f)) { bad++; break; } }
            s_test_air = 0;
            const u32 m = s_rb[1];
            if (m > 512) { bad++; continue; }
            drawn += m;
            for (u32 v = 0; v < m * 4; v++) for (u32 row = 0; row < 5; row++) for (u32 k = 0; k < 4; k++) { const float f = vf(v, row, k); if (!(f - f == 0.0f)) { bad++; if (bad < 8) printf("  seed %u: vertex %u row %u word %u = %08X\n", seed, v, row, k, s_vtx[(v * 5 + row) * 4 + k]); v = row = 1000000; break; } }
            for (u32 k = 0; k < FXG_CMDS; k++) if (s_cmd[5 * k] > 512 * 6 || s_cmd[5 * k + 2] > 512 * 6 || s_cmd[5 * k + 1] != 1) bad++;
        }
        fails += bad != 0;
        printf("%-4s extremes: %u emitters run, %u refused on the CPU, %u particles drawn, %u with a bad vertex or draw\n", bad ? "FAIL" : "ok", ran, refused, drawn, bad);
    }
    /* ---- 4. the cuts, and several emitters in one dispatch ---- */
    {
        u32 bad = 0, cuts = 0;
        static u32 count[64]; static float edge[64][16];
        for (u32 seed = 0; seed < 20; seed++) {
            const u32 ne = 1 + seed * 3;
            for (u32 q = 0; q < ne; q++) {
                s_rng = seed * 1000u + q + 3u;
                make(q % 6, 0, 0, 10 + ri(400), ri(20)); memset(S + 0xA0, 0, 64);       /* no culling */
                static float at0[3]; if (!q) { memcpy(at0, s_at, sizeof at0); PF(0x180, 1000.0f); PF(0x3AC, 1000.0f); }
                for (int k = 0; k < 3; k++) PF(0x30C + 16 * k, at0[k] + (q ? rnd(-9, 9) : 0));   /* all about the first one's eye */
                PF(0x180, 1000.0f);
                if (!q) packet(0);
                if (emitter(q, 0, W.had, q & 1 ? 12 : 4, 0) == ~0u) die("cuts: not built");
                fxg_em* e = &P.em[q];
                for (u32 k = 0; k < 16; k++) edge[q][k] = k < 1 + q % 16 ? 640.0f - 40.0f * (float)k : 0.0f;
                memcpy(e->edge, edge[q], sizeof e->edge);
                e->c[2] = P.g.misc[0]; (void)count;
            }
            go();
            for (u32 q = 0; q < ne; q++) {
                const u32 m = s_rb[12 * q + 1], per = q & 1 ? 12 : 4, ix = per / 4 * 6, v0 = P.em[q].c[0]; const u32* c = s_cmd + 5 * 18 * q;
                u32 at = 0;
                if (s_rb[12 * q] != (q | 0x10000u) || c[5 * 17] != m * ix || c[5 * 17 + 2] || c[5 * 17 + 3] != v0) bad++;
                double last = 1e30;
                for (u32 k = 0; k < 17; k++) {
                    if (c[5 * k + 3] != v0 || (c[5 * k] && c[5 * k + 2] != at * ix)) bad++;
                    const u32 n = c[5 * k] / ix; cuts += n != 0;
                    for (u32 i = at; i < at + n; i++) {
                        double d = 0; for (u32 r = 0; r < 3; r++) { const double x = vf(v0 + i * per, 0, r) - P.g.eye[r]; d += x * x; }
                        if (d > last + 0.05) bad++;
                        last = d;
                        if (k < 16 && d < edge[q][k] - 0.05) bad++;
                        if (k > 0 && d > edge[q][k - 1] + 0.05) bad++;
                    }
                    at += n;
                }
                if (at != m) bad++;
            }
        }
        fails += bad != 0;
        printf("%-4s cuts: up to 58 emitters in one dispatch, %u parts with particles, %u wrong\n", bad ? "FAIL" : "ok", cuts, bad);
    }
    /* ---- 6. somebody goes through smoke (pc_hits.h, PS3_PC_FX_WAKE): it goes along; far away or standing nobody moves it ---- */
    {
        s_smoke = 1; s_movers = 0; const Cloud still = runs(4242, 0, 48, 24, 0, 0, 0);
        double d[4][3], len[4], n[4], wide = 0;
        for (int k = 0; k < 4; k++) {     /* 0: something that holds the whole cloud, 5 m/s along x; 1: the same 50 m away; 2: none, again (the test's own noise); 3: a person, who touches the middle only */
            const float m[2][4] = { { (float)still.mean[0] + (k == 1 ? 5000.0f : 0.0f), (float)still.mean[1], (float)still.mean[2], k == 3 ? 45.0f : 400.0f }, { 500.0f, 0, 0, 50.0f } };
            memcpy(s_mover, m, sizeof m); s_movers = k != 2;
            const Cloud c = runs(4242, 0, 48, 24, 0, 0, 0); if (k == 3) wide = c.spread; n[k] = c.n;
            len[k] = 0; for (int q = 0; q < 3; q++) { d[k][q] = c.mean[q] - still.mean[q]; len[k] += d[k][q] * d[k][q]; } len[k] = sqrt(len[k]);
        }
        /* held: the speed goes to 0.95 of 5 m/s (more aside of the middle) at 16 a second; a puff lives 0.9 to 1 s, so the cloud's mean age is about 0.5 s: 475 (0.5 - 1/16) = 208 cm, the drag and
         * the spread of ages take or give some: half to twice that */
        const int bad = n[0] < still.n - 0.5 || n[3] < still.n - 0.5 || !(d[0][0] > 104.0 && d[0][0] < 416.0) || !(d[0][0] > 0.8 * len[0]) || !(d[3][0] > 0.0 && d[3][0] > 0.7 * len[3] && d[3][0] < d[0][0]) || !(len[1] < 0.01) || !(len[2] < 0.01); fails += bad;
        printf("%-4s smoke: a big thing at 5 m/s takes the cloud %.0f cm along (%.0f %.0f aside); a person %.0f (%.0f %.0f; the cloud is %.0f cm wide, %.0f before); 50 m away %.3f, nobody %.3f cm; seen %.0f, %.0f %.0f %.0f %.0f\n", bad ? "FAIL" : "ok", d[0][0], d[0][1], d[0][2], d[3][0], d[3][1], d[3][2], wide, still.spread, len[1], len[2], still.n, n[0], n[1], n[2], n[3]);
        s_smoke = 0; s_movers = 0;
    }
    /* ---- 7. the air as a fluid ---- */
    {
        s_smoke = 1; s_test_air = 1; s_movers = 0; memset(&s_fx.fl, 0, sizeof s_fx.fl); const Cloud still = runs(4242, 0, 48, 24, 0, 0, 0);
        double dx[2], in = 0, out = 0, fast = 0, leak = 0; u32 cells = 0;
        for (int k = 0; k < 2; k++) {     /* 5 m/s along x: through the cloud; 50 m away */
            const float m[2][4] = { { (float)still.mean[0] + (k ? 5000.0f : 0.0f), (float)still.mean[1], (float)still.mean[2], 150.0f }, { 500.0f, 0, 0, 50.0f } };
            memcpy(s_mover, m, sizeof m); s_movers = 1; s_fx.fl.on = 0;
            const Cloud c = runs(4242, 0, 48, 24, 0, 0, 0); dx[k] = c.mean[0] - still.mean[0];
            if (k) continue;
            const float* const f = (const float*)s_fx.fluid.ptr; const u32 N = FXL_X * FXL_Y * FXL_Z;
#define AT(b, x, y, z, q) f[(b) * N + 4u * (((u32)(x) & 63u) | ((u32)(y) & 63u) << 6 | ((u32)(z) & 31u) << 12) + (q)]
            const int* const o = s_fx.fl.org;
            for (int z = 1; z < FXL_Z - 1; z++) for (int y = 1; y < FXL_Y - 1; y++) for (int x = 1; x < FXL_X - 1; x++) {     /* before the pressure (B, as good as) and after it (A) */
                const int X = o[0] + x, Y = o[1] + y, Z = o[2] + z;
                const double b = AT(4, X + 1, Y, Z, 0) - AT(4, X - 1, Y, Z, 0) + AT(4, X, Y + 1, Z, 1) - AT(4, X, Y - 1, Z, 1) + AT(4, X, Y, Z + 1, 2) - AT(4, X, Y, Z - 1, 2);
                const double a = AT(0, X + 1, Y, Z, 0) - AT(0, X - 1, Y, Z, 0) + AT(0, X, Y + 1, Z, 1) - AT(0, X, Y - 1, Z, 1) + AT(0, X, Y, Z + 1, 2) - AT(0, X, Y, Z - 1, 2);
                in += b * b; out += a * a; up(&fast, fabs(AT(0, X, Y, Z, 0))); cells++;
            }
        }
        /* a wall across x (the walls stay as they are without a depth picture), the mover before it: the air behind stands almost still */
        {
            s_fx.fl.on = 0; float* const f = (float*)s_fx.fluid.ptr; const u32 N = FXL_X * FXL_Y * FXL_Z;
            const int wx = (int)floor(still.mean[0] / 50.0) + 6; double behind[2] = { 0, 0 };
            for (int pass = 0; pass < 2; pass++) {
                s_fx.fl.on = 0;
                for (int q = 0; q < 40; q++) {
                    make(0, 0, 0, 20, 0); packet(0); if (emitter(901, 0, 0, 4, 0) == ~0u) die("air: not built");
                    P.em[0].a[2] |= FXG_SMOKE << 8; P.g.misc[0] = 5000000 + pass * 100000 + q * 24;
                    memcpy(P.g.mover, s_mover, sizeof s_mover); P.g.mover[0][0] = (float)still.mean[0]; P.g.hit[4][2] = 1.0f;
                    if (pass) for (int z = 0; z < 32; z++) for (int y = 0; y < 64; y++) f[19u * N + ((u32)wx & 63u) + 64u * (u32)y + 4096u * (u32)z] = 1.0f;
                    go();
                }
                for (int z = 0; z < 32; z++) for (int y = 0; y < 64; y++) for (int x = wx + 1; x < wx + 6; x++) for (int c = 0; c < 3; c++) { const double v = AT(0, x, y, z, c); behind[pass] += v * v; }
            }
            leak = sqrt(behind[1] / (behind[0] + 1e-9));
        }
        const double rest = sqrt(out / (in + 1e-9));
        const int bad = still.n < 1 || !(rest < 0.6) || !(dx[0] > 50.0) || !(fabs(dx[1]) < 2.0) || !(leak < 0.05) || !(fast > 100.0 && fast < 1500.0); fails += bad;
        printf("%-4s air: %u cells; %.0f %% of the outflow is left; a thing at 5 m/s takes the cloud %.0f cm along, 50 m away %.2f; the fastest air %.0f cm/s; behind a wall %.1f %% of the speed\n",
               bad ? "FAIL" : "ok", cells, 100.0 * rest, dx[0], dx[1], fast, 100.0 * leak);
        s_smoke = 0; s_test_air = 0; s_movers = 0;
    }
    /* ---- 8. a person (45 cm wide) walks through at 4 m/s, the air a fluid, each card of smoke four small ones ---- */
    {
        s_smoke = 1; s_test_air = 1; s_split = 2; s_movers = 0; memset(&s_fx.fl, 0, sizeof s_fx.fl); const Cloud still = runs(4242, 2, 48, 24, 0, 0, 0);
        const float m[2][4] = { { (float)still.mean[0], (float)still.mean[1], (float)still.mean[2], 45.0f }, { 400.0f, 0, 0, 60.0f } };
        memcpy(s_mover, m, sizeof m); s_movers = 1; s_fx.fl.on = 0; const Cloud c = runs(4242, 2, 48, 24, 0, 0, 0);
        const double dx = c.mean[0] - still.mean[0]; const int bad = still.n < 1 || !(dx > 40.0) || !(dx < 600.0) || !(c.spread > still.spread * 1.05); fails += bad;
        printf("%-4s a person at 4 m/s in smoke of small pieces: it goes %.0f cm along, %.0f cm wide (%.0f before), %.0f drawn (%.0f)\n", bad ? "FAIL" : "ok", dx, c.spread, still.spread, c.n, still.n);
        s_smoke = s_test_air = s_split = s_movers = 0;
    }
    printf("%s\n", fails ? "FAILED" : "all checks passed");
    return fails != 0;
}
