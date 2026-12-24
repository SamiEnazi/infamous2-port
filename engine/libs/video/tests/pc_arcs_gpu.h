/* pc_arcs_gpu.h -- vk_arcs.inc (the backend's own code) on a Vulkan device without a window, for test_pc_arcs.c and
 * test_pc_trails.c: buffers in host memory, draws kept instead of made. The includer defines VK_NO_PROTOTYPES and VK_ARC_TEST
 * and includes windows.h, vulkan.h, rsx_draw_engine.h, rsx_shader_spirv.h. */
#define VK_FIF_MAX 2u
#define VK_ARC_PIPE_CACHE VK_NULL_HANDLE
#define FNS(X) X(vkGetDeviceQueue) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) \
    X(vkAllocateMemory) X(vkFreeMemory) X(vkMapMemory) X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) \
    X(vkResetCommandBuffer) X(vkQueueSubmit) X(vkQueueWaitIdle) X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreateDescriptorSetLayout) \
    X(vkDestroyDescriptorSetLayout) X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) \
    X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkDestroyPipeline) X(vkCmdPipelineBarrier) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdPushConstants)
#define DECL(n) static PFN_##n p##n;
FNS(DECL)
static PFN_vkGetDeviceProcAddr pvkGetDeviceProcAddr;
/* (rsx_vulkan_backend.c: counted) here: with the driver's numbers about the finished pipeline, when it gives them */
static int s_stats;
static PFN_vkCreateComputePipelines s_ccp_real;
static VKAPI_ATTR VkResult VKAPI_CALL ccp_stats(VkDevice d, VkPipelineCache c, uint32_t n, const VkComputePipelineCreateInfo* ci, const VkAllocationCallbacks* a, VkPipeline* p)
{
    VkComputePipelineCreateInfo x = *ci;                                       /* one at a time here */
    if (s_stats) x.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
    return s_ccp_real(d, c, n, &x, a, p);
}
#define vk_made_fn(d, n) (s_ccp_real = (PFN_vkCreateComputePipelines)pvkGetDeviceProcAddr(d, n), (PFN_vkVoidFunction)ccp_stats)
static struct { VkInstance inst; VkPhysicalDevice phys; VkDevice device; VkQueue q; VkPhysicalDeviceMemoryProperties mp; VkCommandBuffer cmd; } s_vk;
typedef struct { VkBuffer buf; VkDeviceMemory mem; void* ptr; VkDeviceSize size; int coherent; } vk_buffer;
static u32 s_fif_cur;
static void die(const char* w) { printf("  [FAIL] %s\n", w); exit(1); }
#define CK(x) do { if ((x) != VK_SUCCESS) die(#x); } while (0)
static int vk_create_host_buffer(vk_buffer* b, VkDeviceSize size, VkBufferUsageFlags usage)
{
    VkBufferCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage };
    CK(pvkCreateBuffer(s_vk.device, &ci, NULL, &b->buf));
    VkMemoryRequirements r; pvkGetBufferMemoryRequirements(s_vk.device, b->buf, &r);
    const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    u32 t = 0; while (t < s_vk.mp.memoryTypeCount && !((r.memoryTypeBits >> t & 1u) && (s_vk.mp.memoryTypes[t].propertyFlags & want) == want)) t++;
    if (t == s_vk.mp.memoryTypeCount) die("no memory type");
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = t };
    CK(pvkAllocateMemory(s_vk.device, &ai, NULL, &b->mem)); CK(pvkBindBufferMemory(s_vk.device, b->buf, b->mem, 0));
    CK(pvkMapMemory(s_vk.device, b->mem, 0, VK_WHOLE_SIZE, 0, &b->ptr));
    b->size = size; b->coherent = 1;
    return 0;
}
static int vk_create_device_buffer(vk_buffer* b, VkDeviceSize n, VkBufferUsageFlags u) { return vk_create_host_buffer(b, n, u); }   /* so the test can read it */
static void vk_buffer_free_idle(vk_buffer* b)
{
    if (b->buf) { pvkDestroyBuffer(s_vk.device, b->buf, NULL); pvkFreeMemory(s_vk.device, b->mem, NULL); }
    memset(b, 0, sizeof *b);
}
static VkShaderModule vk_pass_module(const char* glsl, int stage, const char* what)
{
    static u32 spv[1 << 16]; char log[8192] = { 0 }; u32 n = 0;
    if (rsx_glsl_to_spirv(glsl, stage, spv, 16384u, &n, log, sizeof log) || !n) { printf("%s: %s\n", what, log); die("shader"); }
    printf("  shader \"%s\": %u words\n", what, n);
    VkShaderModuleCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = (size_t)n * 4u, .pCode = spv };
    VkShaderModule m; CK(pvkCreateShaderModule(s_vk.device, &ci, NULL, &m));
    return m;
}
/* the draws are kept instead of made */
static struct { const float* v; VkBuffer vb; VkDeviceSize vo; u32 nv; VkDeviceSize io; u32 ni; } s_draw[256]; static u32 s_ndraw;
static void vk_eng_draw_ex(rsx_topology t, const void* v, VkBuffer vb, VkDeviceSize vo, u32 nv, u32 stride, const u32* ix, VkBuffer ib, VkDeviceSize io, u32 ni)
{
    (void)t; (void)stride; (void)ix; (void)ib;
    s_draw[s_ndraw].v = (const float*)v; s_draw[s_ndraw].vb = vb; s_draw[s_ndraw].vo = vo; s_draw[s_ndraw].nv = nv; s_draw[s_ndraw].io = io; s_draw[s_ndraw++].ni = ni;
}
static void vk_arc_record(const void* a);
#include "../vk_arcs.inc"
static void vk_arc_record(const void* a) { vk_arc_pass_run((const u8*)a); }

/* the private memory of the pass (bytes a thread), -1 = the driver does not say. It must be 0: pc_arc_eval.h */
static long long pass_private_memory(void)
{
    if (!s_stats) return -1;
    PFN_vkGetPipelineExecutableStatisticsKHR get = (PFN_vkGetPipelineExecutableStatisticsKHR)pvkGetDeviceProcAddr(s_vk.device, "vkGetPipelineExecutableStatisticsKHR");
    if (!get) return -1;
    const VkPipelineExecutableInfoKHR ei = { .sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR, .pipeline = s_arc.pipe };
    VkPipelineExecutableStatisticKHR st[32]; u32 n = 32; long long r = -1;
    memset(st, 0, sizeof st);
    for (u32 i = 0; i < 32u; i++) st[i].sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR;
    if (get(s_vk.device, &ei, &n, st) < 0) return -1;
    for (u32 i = 0; i < n; i++) {
        if (st[i].format != VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR) continue;
        printf("    driver: %s = %llu\n", st[i].name, (unsigned long long)st[i].value.u64);
        if (strstr(st[i].name, "ocal Memory") || strstr(st[i].name, "ocal memory") || strstr(st[i].name, "cratch")) r = (long long)(st[i].value.u64 & 0xFFFFFFFFu);   /* (NVIDIA: another number in the upper half) */
    }
    return r;
}
static int device(void)
{
    HMODULE dll = LoadLibraryA("vulkan-1.dll");
    if (!dll) { printf("  [SKIP] no Vulkan loader\n"); return 0; }
    PFN_vkGetInstanceProcAddr gip = (PFN_vkGetInstanceProcAddr)(void*)GetProcAddress(dll, "vkGetInstanceProcAddr");
    PFN_vkCreateInstance ci = (PFN_vkCreateInstance)gip(NULL, "vkCreateInstance");
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_0 };
    VkInstanceCreateInfo ii = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    CK(ci(&ii, NULL, &s_vk.inst));
#define I(n) PFN_##n n = (PFN_##n)gip(s_vk.inst, #n)
    I(vkEnumeratePhysicalDevices); I(vkGetPhysicalDeviceMemoryProperties); I(vkCreateDevice); I(vkGetPhysicalDeviceProperties);
    pvkGetDeviceProcAddr = (PFN_vkGetDeviceProcAddr)gip(s_vk.inst, "vkGetDeviceProcAddr");
    VkPhysicalDevice pd[8]; u32 n = 8; vkEnumeratePhysicalDevices(s_vk.inst, &n, pd);
    if (!n) { printf("  [SKIP] no Vulkan device\n"); return 0; }
    s_vk.phys = pd[0];
    VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(s_vk.phys, &pp); printf("  device: %s\n", pp.deviceName);
    vkGetPhysicalDeviceMemoryProperties(s_vk.phys, &s_vk.mp);
    const float pr = 1.0f;
    VkDeviceQueueCreateInfo qi = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &pr };
    VkDeviceCreateInfo di = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi };
    static const char* const want[1] = { VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME };
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR pf = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR, .pipelineExecutableInfo = VK_TRUE };
    di.pNext = &pf; di.enabledExtensionCount = 1; di.ppEnabledExtensionNames = want;
    s_stats = vkCreateDevice(s_vk.phys, &di, NULL, &s_vk.device) == VK_SUCCESS;
    if (!s_stats) { di.pNext = NULL; di.enabledExtensionCount = 0; CK(vkCreateDevice(s_vk.phys, &di, NULL, &s_vk.device)); }
#define L_(n) if (!(p##n = (PFN_##n)pvkGetDeviceProcAddr(s_vk.device, #n))) die(#n);
    FNS(L_)
    pvkGetDeviceQueue(s_vk.device, 0, 0, &s_vk.q);
    VkCommandPool cp; VkCommandPoolCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT };
    CK(pvkCreateCommandPool(s_vk.device, &cpi, NULL, &cp));
    VkCommandBufferAllocateInfo ca = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp, .commandBufferCount = 1 };
    CK(pvkAllocateCommandBuffers(s_vk.device, &ca, &s_vk.cmd));
    return 1;
}
