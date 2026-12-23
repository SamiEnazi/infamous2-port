/*
 * The clustered light pass (vk_light_cluster.inc, PS3_PC_LIGHT_CLUSTER) against the original full-screen light pass,
 * on the GPU, headless, no game: a made-up city (ground, blocks, sky) with point and spot lights. With the knobs at 0
 * both must write the same bytes wherever there is geometry; with the default knobs the difference is reported in
 * steps. Counts: tiles shaded, lights looked at per pixel, today's tile lists against the clusters.
 *     python -I test_vk_light_cluster_win.py
 */
#define VK_NO_PROTOTYPES
#define VK_LCL_TEST
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include "rsx_draw_engine.h"
#include "rsx_shader_spirv.h"
#include "../vulkan/rsx_vk_passes_glsl.h"

#define VK_FIF_MAX 2u
#define VK_PASS_RING 4u
#define VK_LOG(...) printf("[vk] " __VA_ARGS__)
#define VK_LCL_PCACHE VK_NULL_HANDLE
#define FNS(X) X(vkGetDeviceQueue) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) \
    X(vkAllocateMemory) X(vkFreeMemory) X(vkMapMemory) X(vkCreateImage) X(vkGetImageMemoryRequirements) X(vkBindImageMemory) X(vkCreateImageView) \
    X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkResetCommandBuffer) \
    X(vkQueueSubmit) X(vkQueueWaitIdle) X(vkCreateRenderPass) X(vkCreateFramebuffer) X(vkCreateShaderModule) X(vkDestroyShaderModule) \
    X(vkCreateDescriptorSetLayout) X(vkCreateDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkCreatePipelineLayout) \
    X(vkCreateGraphicsPipelines) X(vkCreateSampler) X(vkCmdPipelineBarrier) X(vkCmdCopyImageToBuffer) X(vkCmdCopyBufferToImage) \
    X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdDraw)
#define D(n) static PFN_##n p##n;
FNS(D)
static PFN_vkGetDeviceProcAddr pvkGetDeviceProcAddr;
#define vk_made_fn(d, n) pvkGetDeviceProcAddr(d, n)     /* (rsx_vulkan_backend.c: counted) */
static struct { VkInstance inst; VkPhysicalDevice phys; VkDevice device; VkQueue q; VkPhysicalDeviceMemoryProperties mp; VkSampler sampler; VkCommandBuffer cmd; } s_vk;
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
        .memoryTypeIndex = mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) };
    CK(pvkAllocateMemory(s_vk.device, &ai, NULL, &b->mem)); CK(pvkBindBufferMemory(s_vk.device, b->buf, b->mem, 0));
    CK(pvkMapMemory(s_vk.device, b->mem, 0, VK_WHOLE_SIZE, 0, &b->ptr));
    b->size = size; b->coherent = 1;
    return 0;
}
/* host memory here, so the test can read the lists */
static int vk_create_device_buffer(vk_buffer* b, VkDeviceSize size, VkBufferUsageFlags usage) { return vk_create_host_buffer(b, size, usage); }
static void vk_destroy_buffer(vk_buffer* b)
{
    if (b->buf) { pvkDestroyBuffer(s_vk.device, b->buf, NULL); pvkFreeMemory(s_vk.device, b->mem, NULL); }
    memset(b, 0, sizeof *b);
}
static VkShaderModule vk_pass_module(const char* glsl, int stage, const char* what)
{
    static u32 spv[1 << 16]; char log[4096] = { 0 }; u32 n = 0;
    if (rsx_glsl_to_spirv(glsl, stage, spv, 16384u, &n, log, sizeof log) || !n) { printf("%s: %s\n", what, log); die("shader"); }
    printf("  %s: %u words\n", what, n);
    VkShaderModuleCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = (size_t)n * 4u, .pCode = spv };
    VkShaderModule m; CK(pvkCreateShaderModule(s_vk.device, &ci, NULL, &m));
    return m;
}
static VkResult vk_sc_create_pipeline(const VkGraphicsPipelineCreateInfo* g, VkPipeline* o, u32 site) { (void)site; return pvkCreateGraphicsPipelines(s_vk.device, VK_NULL_HANDLE, 1, g, NULL, o); }

#include "../vk_light_cluster.inc"

/* ---- device ---- */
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
    VkSamplerCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    CK(pvkCreateSampler(s_vk.device, &sci, NULL, &s_vk.sampler));
}
static void begin(void)
{
    CK(pvkResetCommandBuffer(s_vk.cmd, 0));
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    CK(pvkBeginCommandBuffer(s_vk.cmd, &bi));
}
static void finish(void)
{
    CK(pvkEndCommandBuffer(s_vk.cmd));
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &s_vk.cmd };
    CK(pvkQueueSubmit(s_vk.q, 1, &si, VK_NULL_HANDLE)); CK(pvkQueueWaitIdle(s_vk.q));
}
typedef struct { VkImage img; VkImageView view; } image;
static image make_image(VkFormat f, u32 w, u32 h)
{
    image m; VkDeviceMemory mem;
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = f, .extent = { w, h, 1 }, .mipLevels = 1,
        .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT };
    CK(pvkCreateImage(s_vk.device, &ci, NULL, &m.img));
    VkMemoryRequirements r; pvkGetImageMemoryRequirements(s_vk.device, m.img, &r);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    CK(pvkAllocateMemory(s_vk.device, &ai, NULL, &mem)); CK(pvkBindImageMemory(s_vk.device, m.img, mem, 0));
    VkImageViewCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = m.img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = f, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    CK(pvkCreateImageView(s_vk.device, &vi, NULL, &m.view));
    begin();
    VkImageMemoryBarrier b = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .newLayout = VK_IMAGE_LAYOUT_GENERAL, .image = m.img, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    pvkCmdPipelineBarrier(s_vk.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    finish();
    return m;
}
static void copy_image(image m, vk_buffer* b, VkDeviceSize off, u32 w, u32 h, int up)
{
    begin();
    VkBufferImageCopy r = { .bufferOffset = off, .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { w, h, 1 } };
    if (up) pvkCmdCopyBufferToImage(s_vk.cmd, b->buf, m.img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    else pvkCmdCopyImageToBuffer(s_vk.cmd, m.img, VK_IMAGE_LAYOUT_GENERAL, b->buf, 1, &r);
    VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_HOST_READ_BIT };
    pvkCmdPipelineBarrier(s_vk.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    finish();
}

/* ---- the scene ---- */
static u32 s_rng;
static float rnd(float a, float b) { s_rng = s_rng * 1664525u + 1013904223u; return a + (b - a) * (float)(s_rng >> 8) / 16777216.0f; }
static float s_z[4096 * 2304], s_pos[4096 * 2304][3];
static unsigned char s_n[4096 * 2304][4];
static float s_box[64][6];
static void scene(rsx_gpu_light_params* p, u32 w, u32 h, u32 seed, u32 nl, float alt)
{
    s_rng = seed * 7919u + 17u;
    memset(p, 0, sizeof *p);
    const float yaw = rnd(0, 6.28f), pit = alt > 100 ? -0.5f : -0.05f, tx = 0.95f, ty = tx * (float)h / (float)w, zn = 0.3f, zf = 4000.0f;
    const float A = zf / (zf - zn), B = -zf * zn / (zf - zn);
    const float cy = cosf(yaw), sy = sinf(yaw), cp = cosf(pit), sp = sinf(pit);
    const float R[3] = { cy, 0, -sy }, F[3] = { sy * cp, sp, cy * cp }, U[3] = { -sy * sp, cp, -cy * sp };
    for (int i = 0; i < 3; i++) {
        p->m[i] = 2.0f * tx * R[i]; p->m[4 + i] = -2.0f * ty * U[i]; p->m[8 + i] = 0; p->m[12 + i] = F[i] - tx * R[i] + ty * U[i];
    }
    p->m[8 + 3] = 1.0f / B; p->m[12 + 3] = -A / B;
    p->scale = 1.6f; p->width = (float)w; p->height = (float)h;
    for (int b = 0; b < 64; b++) {
        const float x = rnd(-500, 500), z = rnd(-500, 500), sx = rnd(6, 25), sz = rnd(6, 25), top = -alt + rnd(8, 90);
        const float q[6] = { x - sx, -alt, z - sz, x + sx, top, z + sz };
        memcpy(s_box[b], q, sizeof q);
        if (x - sx < 3 && x + sx > -3 && z - sz < 3 && z + sz > -3) s_box[b][4] = -alt - 1.0f;   /* not around the eye */
    }
    for (u32 y = 0; y < h; y++)
        for (u32 x = 0; x < w; x++) {
            const float u = (float)x / (float)w, v = (float)y / (float)h;
            float d[3]; for (int i = 0; i < 3; i++) d[i] = u * p->m[i] + v * p->m[4 + i] + p->m[12 + i];
            float t = 1e9f; float nn[3] = { 0, 1, 0 };
            if (d[1] < -1e-6f) t = -alt / d[1];
            for (int b = 0; b < 64; b++) {
                float t0 = 0, t1 = 1e9f; int ax = 0;
                for (int i = 0; i < 3 && t0 <= t1; i++) {
                    const float iv = 1.0f / (fabsf(d[i]) < 1e-9f ? 1e-9f : d[i]);
                    float a = s_box[b][i] * iv, c = s_box[b][3 + i] * iv; if (a > c) { float q = a; a = c; c = q; }
                    if (a > t0) { t0 = a; ax = i; } if (c < t1) t1 = c;
                }
                if (t0 <= t1 && t0 > 0.5f && t0 < t) { t = t0; nn[0] = nn[1] = nn[2] = 0; nn[ax] = d[ax] > 0 ? -1.0f : 1.0f; }
            }
            const u32 k = y * w + x;
            if (t > 3500.0f) { s_z[k] = 1.0f; s_n[k][0] = s_n[k][1] = s_n[k][2] = 128; s_n[k][3] = 0; continue; }
            const float z01 = A + B / t; s_z[k] = floorf(z01 * 16777215.0f) / 16777215.0f;
            for (int i = 0; i < 3; i++) { const float j = nn[i] * 0.95f + 0.04f * sinf((float)(x * (3 + i) + y)); s_n[k][i] = (unsigned char)((j * 0.5f + 0.5f) * 255.0f); }
            s_n[k][3] = (unsigned char)((x / 64 * 37 + y / 64 * 91) & 255);
        }
    for (u32 i = 0; i < nl; i++) {
        float* f = (float*)&p->light[i];
        f[0] = rnd(-600, 600); f[2] = rnd(-600, 600); f[1] = -alt + rnd(0.5f, 30);
        if (i % 16 == 0) { f[0] = rnd(-20, 20); f[1] = rnd(-10, 10); f[2] = rnd(-20, 20); }
        f[3] = i % 3 == 0 ? 2.0f : 1.0f;
        const float c = i % 5 == 0 ? rnd(0.0001f, 0.02f) : rnd(0.1f, 6.0f);
        f[4] = c * rnd(0.3f, 1); f[5] = c * rnd(0.3f, 1); f[6] = c * rnd(0.3f, 1);
        f[8] = rnd(4, 60); f[7] = f[8] * rnd(0, 0.6f);
        if (i == 37 && seed == 3) f[7] = f[8] + 1.0f;                         /* no range: the game's formula then has no end */
        const float ca = rnd(0.2f, 0.95f); f[10] = ca; f[9] = -1.0f / (rnd(0.3f, 1.0f) * (1.0f - ca)); f[11] = 0.2f;
        float x = rnd(-1, 1), y = -1.0f, z = rnd(-1, 1), l = sqrtf(x * x + y * y + z * z); f[12] = x / l; f[13] = y / l; f[14] = z / l;
    }
    p->count = (float)nl;
}

/* ---- the original pass ---- */
static VkDescriptorSetLayout o_dsl; static VkPipelineLayout o_lay; static VkDescriptorSet o_set; static VkPipeline o_pipe, o_pipe_d; static VkRenderPass o_rp; static vk_buffer o_ubo;
static void original_init(void)
{
    VkDescriptorSetLayoutBinding b[4] = { { 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL } };
    for (u32 k = 1; k < 4; k++) b[k] = (VkDescriptorSetLayoutBinding){ k, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo lci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 4, .pBindings = b };
    CK(pvkCreateDescriptorSetLayout(s_vk.device, &lci, NULL, &o_dsl));
    VkPipelineLayoutCreateInfo pl = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &o_dsl };
    CK(pvkCreatePipelineLayout(s_vk.device, &pl, NULL, &o_lay));
    const VkDescriptorPoolSize ps[2] = { { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1 }, { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3 } };
    VkDescriptorPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 2, .pPoolSizes = ps };
    VkDescriptorPool pool; CK(pvkCreateDescriptorPool(s_vk.device, &pci, NULL, &pool));
    VkDescriptorSetAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = pool, .descriptorSetCount = 1, .pSetLayouts = &o_dsl };
    CK(pvkAllocateDescriptorSets(s_vk.device, &ai, &o_set));
    vk_create_host_buffer(&o_ubo, sizeof(rsx_gpu_light_params), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    VkAttachmentDescription att[2]; VkAttachmentReference ref[2];
    for (u32 i = 0; i < 2; i++) {
        att[i] = (VkAttachmentDescription){ .format = VK_FORMAT_R8G8B8A8_UNORM, .samples = VK_SAMPLE_COUNT_1_BIT, .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
            .initialLayout = VK_IMAGE_LAYOUT_GENERAL, .finalLayout = VK_IMAGE_LAYOUT_GENERAL };
        ref[i] = (VkAttachmentReference){ i, VK_IMAGE_LAYOUT_GENERAL };
    }
    VkSubpassDescription sub = { .colorAttachmentCount = 2, .pColorAttachments = ref };
    VkRenderPassCreateInfo rci = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 2, .pAttachments = att, .subpassCount = 1, .pSubpasses = &sub };
    CK(pvkCreateRenderPass(s_vk.device, &rci, NULL, &o_rp));
    const VkShaderModule vm = vk_pass_module(kVkPassVS, RSX_SHADER_STAGE_VERTEX, "original vertex");
    for (int d = 0; d < 2; d++) {
        const VkShaderModule fm = vk_pass_module(d ? kVkLightDitherFS : kVkLightFS, RSX_SHADER_STAGE_FRAGMENT, "original light");
        const VkPipelineShaderStageCreateInfo st[2] = {
            { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vm, .pName = "main" },
            { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fm, .pName = "main" } };
        const VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
        const VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
        const VkPipelineViewportStateCreateInfo vps = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1 };
        const VkPipelineRasterizationStateCreateInfo ras = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1.0f };
        const VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT };
        const VkPipelineColorBlendAttachmentState cba[2] = { { .colorWriteMask = 0xFu }, { .colorWriteMask = 0xFu } };
        const VkPipelineColorBlendStateCreateInfo cb = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 2, .pAttachments = cba };
        const VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
        const VkPipelineDynamicStateCreateInfo dy = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn };
        const VkGraphicsPipelineCreateInfo gci = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 2, .pStages = st, .pVertexInputState = &vi,
            .pInputAssemblyState = &ia, .pViewportState = &vps, .pRasterizationState = &ras, .pMultisampleState = &ms, .pColorBlendState = &cb, .pDynamicState = &dy, .layout = o_lay, .renderPass = o_rp };
        CK(vk_sc_create_pipeline(&gci, d ? &o_pipe_d : &o_pipe, 0));
    }
}
static void original_run(const rsx_gpu_light_params* p, image nt, image zt, VkFramebuffer fb, u32 w, u32 h, int dith)
{
    memcpy(o_ubo.ptr, p, sizeof *p);
    VkDescriptorBufferInfo bi = { o_ubo.buf, 0, VK_WHOLE_SIZE }; VkDescriptorImageInfo ii[3] = { { s_vk.sampler, nt.view, VK_IMAGE_LAYOUT_GENERAL }, { s_vk.sampler, zt.view, VK_IMAGE_LAYOUT_GENERAL }, { s_vk.sampler, zt.view, VK_IMAGE_LAYOUT_GENERAL } };
    VkWriteDescriptorSet ws[2] = { { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = o_set, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &bi },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = o_set, .dstBinding = 1, .descriptorCount = 3, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = ii } };
    /* bindings 1..3 one by one: an array write may not cross bindings of other shapes on every driver */
    pvkUpdateDescriptorSets(s_vk.device, 1, ws, 0, NULL);
    for (u32 k = 0; k < 3; k++) { ws[1].dstBinding = 1 + k; ws[1].descriptorCount = 1; ws[1].pImageInfo = &ii[k]; pvkUpdateDescriptorSets(s_vk.device, 1, &ws[1], 0, NULL); }
    begin();
    VkRenderPassBeginInfo rbi = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = o_rp, .framebuffer = fb, .renderArea = { { 0, 0 }, { w, h } } };
    pvkCmdBeginRenderPass(s_vk.cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    const VkViewport vp = { 0, 0, (float)w, (float)h, 0, 1 }; const VkRect2D sc = { { 0, 0 }, { w, h } };
    pvkCmdBindPipeline(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, dith ? o_pipe_d : o_pipe);
    pvkCmdSetViewport(s_vk.cmd, 0, 1, &vp); pvkCmdSetScissor(s_vk.cmd, 0, 1, &sc);
    pvkCmdBindDescriptorSets(s_vk.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, o_lay, 0, 1, &o_set, 0, NULL);
    pvkCmdDraw(s_vk.cmd, 3, 1, 0, 0);
    pvkCmdEndRenderPass(s_vk.cmd);
    finish();
}
static VkFramebuffer make_fb(image a, image b, u32 w, u32 h)
{
    const VkImageView v[2] = { a.view, b.view };
    VkFramebufferCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = o_rp, .attachmentCount = 2, .pAttachments = v, .width = w, .height = h, .layers = 1 };
    VkFramebuffer fb; CK(pvkCreateFramebuffer(s_vk.device, &ci, NULL, &fb)); return fb;
}

static int s_fail;
/* what: 0 = exact (knobs 0), 1 = the default knobs, 2 = Low's */
static void run(u32 w, u32 h, u32 seed, u32 nl, float alt, int what, int dith, int poison)
{
    static rsx_gpu_light_params p, lp; static pc_ll_host host;
    scene(&p, w, h, seed, nl, alt);
    if (poison) { p.light[1].pos[0] = NAN; p.light[2].col[1] = INFINITY; p.light[4].outer = NAN; p.light[5].dir[2] = -INFINITY; }
    image nt = make_image(VK_FORMAT_R8G8B8A8_UNORM, w, h), zt = make_image(VK_FORMAT_R32_SFLOAT, w, h), oi[4];
    for (int k = 0; k < 4; k++) oi[k] = make_image(VK_FORMAT_R8G8B8A8_UNORM, w, h);
    const VkFramebuffer f0 = make_fb(oi[0], oi[1], w, h), f1 = make_fb(oi[2], oi[3], w, h);
    vk_buffer st = { 0 }; vk_create_host_buffer(&st, (VkDeviceSize)w * h * 4u, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    memcpy(st.ptr, s_n, (size_t)w * h * 4u); copy_image(nt, &st, 0, w, h, 1);
    memcpy(st.ptr, s_z, (size_t)w * h * 4u); copy_image(zt, &st, 0, w, h, 1);
    static rsx_gpu_light_params po; po = p;
    if (poison) for (int k = 1; k <= 5; k++) if (k != 3) { memset(&po.light[k], 0, sizeof po.light[k]); po.light[k].outer = 1e-3f; po.light[k].type = 1; }
    original_run(&po, nt, zt, f0, w, h, dith);

    pc_ll_stats ls;
    const float cut = what == 0 ? 0.0f : what == 1 ? 1.0f : 6.0f, mpx = what == 0 ? 0.0f : what == 1 ? 1.0f : 6.0f;
    const u32 n = pc_ll_build(&lp, &host, &p, RSX_GPU_LIGHT_MAX, (float)w, (float)h, cut, mpx, &ls);
    host.flags = 1; host.n_geo = host.n_lit = host.n_sum = host.n_max = 0;
    const u32 tx = (w + 15u) / 16u, ty = (h + 15u) / 16u;
    if (vk_lcl_room(tx * ty)) die("room");
    vk_buffer* in = &s_lcl.in[0][0];
    memcpy(in->ptr, &lp, sizeof lp); memcpy((u8*)in->ptr + VK_LCL_HOST_OFF, &host, sizeof host);
    vk_lcl_write_set(s_lcl.set[0][0], in, sizeof lp, nt.view, zt.view, s_vk.sampler);
    begin();
    const vk_lcl_args a = { .cb = s_vk.cmd, .bounds = s_lcl.bounds, .cells = s_lcl.cells, .light = s_lcl.light[dith], .lay = s_lcl.lay, .set = s_lcl.set[0][0], .rp = s_lcl.rp,
                            .fb = f1, .draw = s_lcl.draw.buf, .w = w, .h = h, .tx = tx, .ty = ty, .lights = n, .log = 1 };
    vk_lcl_run((const u8*)&a);
    finish();
    static unsigned char out[4][4096 * 2304 * 4];
    for (int k = 0; k < 4; k++) { copy_image(oi[k], &st, 0, w, h, 0); memcpy(out[k], st.ptr, (size_t)w * h * 4u); }

    /* the picture: geometry pixels byte for byte (sky keeps the clear's scale byte: rgb is 0 in both) */
    unsigned long long geo = 0, dd = 0, ds = 0, sky = 0, lit = 0; int md = 0, msp = 0;
    double me = 0;
    for (size_t i = 0; i < (size_t)w * h; i++) {
        const unsigned char* q[4] = { out[0] + i * 4, out[1] + i * 4, out[2] + i * 4, out[3] + i * 4 };
        if (s_z[i] >= 1.0f) { sky += q[2][0] || q[2][1] || q[2][2] || q[3][3]; continue; }
        geo++; lit += q[0][0] || q[0][1] || q[0][2];
        dd += memcmp(q[0], q[2], 4) != 0; ds += memcmp(q[1], q[3], 4) != 0;
        for (int c = 0; c < 3; c++) {          /* what the composite gets: rgb x scale, in steps of the buffer at scale 255 */
            const double x = q[0][c] * (double)q[0][3] / 255.0, y = q[2][c] * (double)q[2][3] / 255.0;
            const int e = abs((int)q[0][c] - (int)q[2][c]); if (q[0][3] == q[2][3] && e > md) md = e;
            if (fabs(x - y) > me) me = fabs(x - y);
        }
        const int e = abs((int)q[1][3] - (int)q[3][3]); if (e > msp) msp = e;
    }
    /* counts: lights looked at per pixel, today's tiles (box against sphere, every light against every tile) and the clusters */
    const pc_ll_host* hr = (const pc_ll_host*)(void*)((u8*)in->ptr + VK_LCL_HOST_OFF);
    const u32* bits = (const u32*)s_lcl.bits.ptr; const u32 stride = (n + 31u) / 32u;
    const u32* draw = (const u32*)s_lcl.draw.ptr;
    unsigned long long old_px = 0, new_px = 0, shaded = 0, tests_old = 0; u32 old_lit = 0;
    for (u32 t = 0; t < tx * ty; t++) {
        const u32 x0 = t % tx * 16u, y0 = t / tx * 16u; float mn[3] = { 1e30f, 1e30f, 1e30f }, mx[3] = { -1e30f, -1e30f, -1e30f }; u32 g = 0;
        for (u32 y = y0; y < y0 + 16u && y < h; y++) for (u32 x = x0; x < x0 + 16u && x < w; x++) {
            const u32 k = y * w + x; if (s_z[k] >= 1.0f) continue;
            const float zf = (float)(u32)(s_z[k] * 16777215.0f) / 16777216.0f, u = (float)x / (float)w, v = (float)y / (float)h;
            float r[4]; for (int i = 0; i < 4; i++) r[i] = u * p.m[i] + v * p.m[4 + i] + zf * p.m[8 + i] + p.m[12 + i];
            for (int i = 0; i < 3; i++) { s_pos[k][i] = r[i] / r[3]; if (s_pos[k][i] < mn[i]) mn[i] = s_pos[k][i]; if (s_pos[k][i] > mx[i]) mx[i] = s_pos[k][i]; }
            g++;
        }
        if (g) tests_old += nl;
        u32 kept = 0;
        if (g) for (u32 i = 0; i < nl; i++) {
            float d2 = 0; for (int c = 0; c < 3; c++) { const float q = p.light[i].pos[c], e = q < mn[c] ? mn[c] - q : q > mx[c] ? q - mx[c] : 0; d2 += e * e; }
            kept += !(d2 > p.light[i].outer * p.light[i].outer * 1.001f) || p.light[i].outer <= p.light[i].inner;
        }
        old_px += (unsigned long long)kept * g; old_lit += kept != 0;
        if (n && bits[t]) for (u32 y = y0; y < y0 + 16u && y < h; y++) for (u32 x = x0; x < x0 + 16u && x < w; x++) {
            const u32 k = y * w + x; shaded++; if (s_z[k] >= 1.0f) continue;
            const float* P = s_pos[k]; const int sl = pc_ll_slice(sqrtf(P[0] * P[0] + P[1] * P[1] + P[2] * P[2]));
            for (u32 q = 0; q < stride; q++) if (bits[t] >> q & 1u) new_px += (u32)__builtin_popcount(bits[tx * ty + t * stride + q] & hr->sm[(u32)sl * PC_LL_WORDS + q]);
        }
    }
    const int bad = what == 0 ? (ds > geo / 200000u + 8u || dd > geo / 200000u + 8u || md > 1 || msp > 1 || sky) : (sky != 0 || me > (what == 1 ? 3.0 : 12.0));
    s_fail += bad;
    printf("[%s] %ux%u seed %u alt %.0f %s%s%s: lights %u -> %u (%u below a step, %u too small, %u fading, %u not finite)\n", bad ? "FAIL" : "PASS", w, h, seed, (double)alt,
           what == 0 ? "exact" : what == 1 ? "default knobs" : "Low knobs", dith ? ", dither" : "", poison ? ", NaN lights" : "", nl, n, ls.dim, ls.tiny, ls.fading, ls.bad);
    printf("       pixels: %llu with geometry, %llu lit; differ: diffuse %llu (at most %d of 255, %.2f after the scale), specular %llu (at most %d); sky not clear %llu\n", geo, lit, dd, md, me, ds, msp, sky);
    printf("       shaded pixels %u -> %llu (%.0f%%); lights looked at per geometry pixel %.2f -> %.2f; tiles %u, lit %u -> %u (draw %u); light/tile tests %llu -> cells %llu + the kept ones\n",
           w * h, shaded, 100.0 * (double)shaded / (w * h), (double)old_px / (double)(geo ? geo : 1), (double)new_px / (double)(geo ? geo : 1), tx * ty, old_lit, hr->n_lit, n ? draw[0] / 6u : 0u,
           tests_old, (unsigned long long)((tx + 7u) / 8u) * ((ty + 7u) / 8u) * n);
    vk_destroy_buffer(&st);
}

int main(int argc, char** argv)
{
    (void)argc; (void)argv;
    device(); original_init();
    if (vk_lcl_init()) die("vk_lcl_init");
    for (u32 s = 1; s <= 3; s++) { run(1280, 720, s, 400, 30, 0, 0, 0); run(1920, 1080, s, 400, 250, 0, 0, 0); }
    run(1920, 1080, 4, 1020, 120, 0, 0, 0);
    run(1920, 1080, 5, 1, 30, 0, 0, 0);
    run(1920, 1080, 5, 0, 30, 0, 0, 0);
    run(1366, 768, 6, 300, 60, 0, 1, 0);
    run(1280, 720, 7, 200, 40, 0, 0, 1);
    run(1920, 1080, 1, 400, 30, 1, 0, 0);
    run(1920, 1080, 2, 400, 250, 1, 0, 0);
    run(1920, 1080, 2, 400, 250, 2, 0, 0);
    printf("%s\n", s_fail ? "FAILED" : "all passed");
    return s_fail != 0;
}
