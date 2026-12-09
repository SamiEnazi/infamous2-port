/* (gp2, 2026-12-01) PS3RECOMP_VK_PS_WAVE32 (default on): the guest fragment programs the draw engine marks
 * (rsx_draw_engine.c eng_w32_mark: by default f384f111ad5956ba, the forward pass's full-screen composite) run as
 * 32-wide waves where the driver offers it (VK_EXT_subgroup_size_control with the fragment stage in
 * requiredSubgroupSizeStages: Mesa RADV on RDNA). RADV compiles fragment shaders as 64-wide waves on RDNA2; an RDNA2 SIMD
 * is 32 lanes wide, so a 64-wide wave issues every vector instruction twice. Each pixel runs the same instructions
 * either way (the same compiled code per lane; derivatives come from the same 2x2 quads): the same bytes (the dual
 * check's pso kind, GPU_PASSES.md section 10). The time is not the same: f384 (ALU-bound) 0.796 -> 0.708 ms at a fixed
 * 1000 MHz; texture-heavy full-screen programs (blur, DOF, the sun mask) and the backend's own passes got SLOWER as
 * 32-wide waves (RADV_PERFTEST=pswave32: +0.6 ms in all), so only marked programs change; every other pipeline is built
 * exactly as before. The mark travels with the program's SPIR-V (vk_w32_words), so the pipeline prewarm, which only
 * has the cached words, builds the same pipeline the draw would.
 * Needs a Vulkan 1.1 instance (the extension requires it): the instance asks for 1.1 only while this is on and the
 * loader offers 1.1. =0: a 1.0 instance, no extension, no program marked: every pipeline as before. */
static struct {
    int want;                     /* -1 unread, 0 off, 1 on */
    int api11;                    /* the instance was created for 1.1 */
    int on;                       /* the device took the extension: engine fragment stages get req */
    int shared;                   /* (mg64) FSR's VK_EXT_subgroup_size_control was on already: not named twice */
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfoEXT req;
    VkPhysicalDeviceSubgroupSizeControlFeaturesEXT feat;
} s_w32 = { .want = -1 };

static int vk_w32_wanted(void)
{
    if (s_w32.want < 0) {
        const char* e = getenv("PS3RECOMP_VK_PS_WAVE32");
        s_w32.want = !(e && *e == '0' && !e[1]);
    }
    return s_w32.want;
}

/* The instance's apiVersion: 1.1 when wanted and the loader has 1.1 (vkEnumerateInstanceVersion), else 1.0 as before. */
static uint32_t vk_w32_instance_api(void)
{
    s_w32.api11 = 0;
    if (!vk_w32_wanted()) return VK_API_VERSION_1_0;
    PFN_vkEnumerateInstanceVersion ev = (PFN_vkEnumerateInstanceVersion)pvkGetInstanceProcAddr(NULL, "vkEnumerateInstanceVersion");
    uint32_t v = 0;
    if (!ev || ev(&v) != VK_SUCCESS || v < VK_API_VERSION_1_1) return VK_API_VERSION_1_0;
    s_w32.api11 = 1;
    return VK_API_VERSION_1_1;
}

/* At device creation, after every other extension (the first one a failed creation drops: vk_w32_drop). */
static void vk_w32_device(VkPhysicalDevice pd, const char** exts, u32* n, VkDeviceCreateInfo* dci, int shared)
{
    s_w32.on = 0; s_w32.shared = 0;
    if (!vk_w32_wanted()) return;
    const char* why = NULL;
    VkPhysicalDeviceProperties dp;
    pvkGetPhysicalDeviceProperties(pd, &dp);
    PFN_vkGetPhysicalDeviceProperties2 gp = (PFN_vkGetPhysicalDeviceProperties2)pvkGetInstanceProcAddr(s_vk.instance, "vkGetPhysicalDeviceProperties2");
    PFN_vkGetPhysicalDeviceFeatures2 gf = (PFN_vkGetPhysicalDeviceFeatures2)pvkGetInstanceProcAddr(s_vk.instance, "vkGetPhysicalDeviceFeatures2");
    VkPhysicalDeviceSubgroupSizeControlPropertiesEXT sp = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES_EXT };
    VkPhysicalDeviceSubgroupSizeControlFeaturesEXT sf = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES_EXT };
    if (!s_w32.api11) why = "the loader has no Vulkan 1.1";
    else if (dp.apiVersion < VK_API_VERSION_1_1) why = "the device has no Vulkan 1.1";
    else if (!vk_has_device_extension(pd, VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME)) why = "no VK_EXT_subgroup_size_control";
    else if (!gp || !gf) why = "no vkGetPhysicalDeviceProperties2 / Features2";
    else {
        VkPhysicalDeviceProperties2 p2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &sp };
        VkPhysicalDeviceFeatures2 f2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &sf };
        gp(pd, &p2); gf(pd, &f2);
        if (!sf.subgroupSizeControl) why = "subgroupSizeControl not supported";
        else if (!(sp.requiredSubgroupSizeStages & VK_SHADER_STAGE_FRAGMENT_BIT)) why = "the fragment stage's wave size is the driver's";
        else if (sp.minSubgroupSize > 32u || sp.maxSubgroupSize < 32u) why = "32 is not a wave size of this GPU";
    }
    if (why) { VK_LOG("PS3RECOMP_VK_PS_WAVE32: off (%s)\n", why); return; }
    s_w32.req = (VkPipelineShaderStageRequiredSubgroupSizeCreateInfoEXT){
        .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO_EXT, .requiredSubgroupSize = 32u };
    if (shared) {   /* (mg64) the [fsr3] group enabled the extension and its feature: nothing more to name */
        s_w32.shared = 1; s_w32.on = 1;
        VK_LOG("PS3RECOMP_VK_PS_WAVE32: the guest programs' fragment shaders run as 32-wide waves (sizes %u-%u; FSR's extension)\n",
               sp.minSubgroupSize, sp.maxSubgroupSize);
        return;
    }
    exts[(*n)++] = VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME;
    s_w32.feat = (VkPhysicalDeviceSubgroupSizeControlFeaturesEXT){
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES_EXT,
        .pNext = (void*)dci->pNext, .subgroupSizeControl = VK_TRUE };
    dci->pNext = &s_w32.feat;
    dci->enabledExtensionCount = *n;
    dci->ppEnabledExtensionNames = exts;
    s_w32.req = (VkPipelineShaderStageRequiredSubgroupSizeCreateInfoEXT){
        .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO_EXT, .requiredSubgroupSize = 32u };
    s_w32.on = 1;
    VK_LOG("PS3RECOMP_VK_PS_WAVE32: the guest programs' fragment shaders run as 32-wide waves (sizes %u-%u; =0: the driver's choice)\n",
           sp.minSubgroupSize, sp.maxSubgroupSize);
}

/* A failed vkCreateDevice: drop this extension first (it is the last one) and its feature. */
static int vk_w32_drop(u32* n, VkDeviceCreateInfo* dci)
{
    if (!s_w32.on || s_w32.shared) return 0;
    s_w32.on = 0;
    (*n)--;
    dci->enabledExtensionCount = *n;
    dci->ppEnabledExtensionNames = *n ? dci->ppEnabledExtensionNames : NULL;
    dci->pNext = s_w32.feat.pNext;
    VK_LOG("PS3RECOMP_VK_PS_WAVE32: off (the device would not take VK_EXT_subgroup_size_control)\n");
    return 1;
}

/* SPIR-V words carrying the mark rsx_hlsl_to_spirv adds to a marked program: OpSourceExtension RSX_SPIRV_WAVE32_MARK */
static int vk_w32_words(const u32* w, u32 n)
{
    static const char mk[] = RSX_SPIRV_WAVE32_MARK;
    if (!w || n < 5 || w[0] != 0x07230203u) return 0;
    for (u32 i = 5; i < n;) {
        const u32 op = w[i] & 0xFFFFu, c = w[i] >> 16;
        if (!c || i + c > n) return 0;
        if (op == 4u && (c - 1u) * 4u >= sizeof mk && !memcmp(&w[i + 1], mk, sizeof mk)) return 1;
        if (op == 54u) return 0;   /* OpFunction: past the debug section */
        i += c;
    }
    return 0;
}

#ifdef RX1_DUAL
/* (gp2) The dual check's pso kinds (vk_dual.inc; check builds only): during a checked draw's second run the RSX
 * thread asks for the OTHER pipeline of the same engine pipeline -- 1 (pso): every gp2 pipeline piece the other way
 * (the wave size the driver picks when the frame runs 32-wide); 2 (psot): the frame's own pipeline but colour target 0's
 * red not written (a deliberately changed pipeline the check must catch). Thread-local: the pipeline workers build
 * the frame's variants meanwhile. Those variants are kept apart (s_w32_altv), built here and now. */
static __thread int s_w32_alt;
static VkPipeline s_w32_altv[VK_ENG_MAX_PIPE][VK_ENG_TOPOLOGIES][8][2];
void vk_dual_pso_alt(int v) { s_w32_alt = v; }
#define VK_W32_ALT (s_w32_alt == 1)
#else
#define VK_W32_ALT 0
#endif
