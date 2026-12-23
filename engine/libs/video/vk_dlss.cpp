/* [up] NVIDIA DLSS (Super Resolution) through NGX on Vulkan, PS3RECOMP_UP_DLSS=1.
 *
 * Built only when NVIDIA's DLSS SDK is in deps/dlss (CMake: PS3RECOMP_DLSS); the SDK is
 * under NVIDIA's RTX SDKs licence (deps/dlss/LICENSE.txt), not in this repository, and
 * nvngx_dlss.dll is a separate file next to the executable. The rest of the toolkit is
 * C, the NGX headers are C++: this file is the bridge (vk_dlss.h).
 *
 * Inputs are the same as FSR 2's (vk_fsr2.inc, upscale.md section 8): the composite's
 * colour at the internal size, the scene depth, the camera motion vectors (render
 * pixels, previous - current, without jitter: NVSDK_NGX_DLSS_Feature_Flags_MVLowRes, no
 * MVJittered), the frame's jitter in render pixels, depth not inverted, LDR. Guide:
 * DLSS_Programming_Guide_Release.pdf (SDK 310.9.16) sections 2.3.1, 3.4, 5.2-5.4. */
#define VK_NO_PROTOTYPES
#include "vk_dlss.h"
extern "C" int vk_postfx_upscaler(void);   /* vk_postfx.c */
extern "C" int vk_postfx_upscaler_setting(void);

#if defined(PS3RECOMP_DLSS)
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <wchar.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif
#include <nvsdk_ngx_vk.h>
#include <nvsdk_ngx_helpers_vk.h>

#define DLSS_LOG(...) do { fprintf(stderr, "[RSX vulkan] [dlss] " __VA_ARGS__); } while (0)

/* any GUID-like id with the custom engine type (guide 5.2.1) */
static const char kProjectId[] = "6e1f2c8a-3b9d-4e57-a1c4-2f8d9b7e0c35";

/* (2026-11-30) DLSS itself is nvngx_dlss.dll (the "feature DLL"), which NGX loads from the exe's folder or from
 * FeatureCommonInfo.PathListInfo. The build never put it beside the exe, so NGX found no DLSS on an RTX 2070 SUPER
 * and said only "not available". Now: rebuild_win.py copies it beside the exe; NGX is also told the exe's folder
 * and the SDK's lib folder (PS3RECOMP_DLSS_DLL_DIR, CMake); the log says where the DLL is (or that it is missing)
 * and NGX's own result codes (FeatureInitResult, GetFeatureRequirements). NGX's own log lines come out as
 * "[dlss] ngx: ..." while it starts (PS3RECOMP_DLSS_LOG=0 off, 2 verbose). */
#ifdef _WIN32
#define DLSS_DLL_NAME L"nvngx_dlss.dll"
#else
#define DLSS_DLL_NAME L"libnvidia-ngx-dlss.so"
#endif
static wchar_t s_exe_dir[1024];
static wchar_t s_sdk_dir[1024];
static const wchar_t* s_paths[2];
static NVSDK_NGX_FeatureCommonInfo s_common;
static volatile int s_ngx_log_left;
static volatile int s_ngx_log_probes;   /* (#171) NGX's per-feature model-cache probes left out of the log */

static const char* ngx_result_name(NVSDK_NGX_Result r)
{
    switch (r) {
    case NVSDK_NGX_Result_Success: return "Success";
    case NVSDK_NGX_Result_FAIL_FeatureNotSupported: return "FeatureNotSupported";
    case NVSDK_NGX_Result_FAIL_PlatformError: return "PlatformError";
    case NVSDK_NGX_Result_FAIL_FeatureAlreadyExists: return "FeatureAlreadyExists";
    case NVSDK_NGX_Result_FAIL_FeatureNotFound: return "FeatureNotFound (the DLSS DLL was not found or not loadable)";
    case NVSDK_NGX_Result_FAIL_InvalidParameter: return "InvalidParameter";
    case NVSDK_NGX_Result_FAIL_ScratchBufferTooSmall: return "ScratchBufferTooSmall";
    case NVSDK_NGX_Result_FAIL_NotInitialized: return "NotInitialized";
    case NVSDK_NGX_Result_FAIL_UnsupportedInputFormat: return "UnsupportedInputFormat";
    case NVSDK_NGX_Result_FAIL_RWFlagMissing: return "RWFlagMissing";
    case NVSDK_NGX_Result_FAIL_MissingInput: return "MissingInput";
    case NVSDK_NGX_Result_FAIL_UnableToInitializeFeature: return "UnableToInitializeFeature";
    case NVSDK_NGX_Result_FAIL_OutOfDate: return "OutOfDate (driver too old for this DLSS DLL)";
    case NVSDK_NGX_Result_FAIL_OutOfGPUMemory: return "OutOfGPUMemory";
    case NVSDK_NGX_Result_FAIL_UnsupportedFormat: return "UnsupportedFormat";
    case NVSDK_NGX_Result_FAIL_UnableToWriteToAppDataPath: return "UnableToWriteToAppDataPath";
    case NVSDK_NGX_Result_FAIL_UnsupportedParameter: return "UnsupportedParameter";
    case NVSDK_NGX_Result_FAIL_Denied: return "Denied (blocked for this application id)";
    case NVSDK_NGX_Result_FAIL_NotImplemented: return "NotImplemented";
    default: return NVSDK_NGX_FAILED(r) ? "Fail" : "?";
    }
}

static void NVSDK_CONV dlss_ngx_log(const char* msg, NVSDK_NGX_Logging_Level lvl, NVSDK_NGX_Feature src)
{
    (void)lvl; (void)src;
    if (!msg || s_ngx_log_left <= 0) return;
    if (lvl < NVSDK_NGX_LOGGING_LEVEL_VERBOSE && strstr(msg, "[NGXLoadConfig")) return;   /* ~40 lines of other apps' ids */
    /* (#171) at its init NGX looks, for EVERY feature it knows (dlss, dldenoiser, dlinpainting, dlisr, dlssg, ...), for
     * a model update NVIDIA made for this application id ("Feature X failed to load (cmsid N) from cache"), and says
     * whether the feature is denied for it ("IsFeatureDenied ... denial value 0"). A custom project id never has such
     * updates, so every one of those "failed" lines is normal and says nothing about DLSS; NGX then uses the DLSS
     * DLL beside the exe or the driver's own copy (the "snippet" lines). Left out unless PS3RECOMP_DLSS_LOG=2; one
     * line says how many. Whether DLSS works is the "NGX result" / "NGX ready" lines. */
    if (lvl < NVSDK_NGX_LOGGING_LEVEL_VERBOSE &&
        ((strstr(msg, "failed to load") && strstr(msg, "from cache")) || strstr(msg, "IsFeatureDenied"))) {
        s_ngx_log_probes++;
        return;
    }
    s_ngx_log_left--;
    const size_t n = strlen(msg);
    fprintf(stderr, "[RSX vulkan] [dlss] ngx: %s%s", msg, (n && msg[n - 1] == '\n') ? "" : "\n");
}

static int dlss_file_in(const wchar_t* dir)
{
    if (!dir || !dir[0]) return 0;
    wchar_t p[1100];
    swprintf(p, sizeof p / sizeof p[0], L"%ls/%ls", dir, DLSS_DLL_NAME);
#ifdef _WIN32
    const DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
#else
    char u[2200];
    if (wcstombs(u, p, sizeof u) == (size_t)-1) return 0;
    return access(u, R_OK) == 0;
#endif
}

/* the search paths, the logging hook and a log line saying where the DLSS DLL is (once) */
static const NVSDK_NGX_FeatureCommonInfo* dlss_common(void)
{
    static int done;
    if (done) return &s_common;
    done = 1;
#ifdef _WIN32
    DWORD n = GetModuleFileNameW(NULL, s_exe_dir, (DWORD)(sizeof s_exe_dir / sizeof s_exe_dir[0]));
    if (n == 0 || n >= sizeof s_exe_dir / sizeof s_exe_dir[0]) s_exe_dir[0] = 0;
    for (wchar_t* p = s_exe_dir + wcslen(s_exe_dir); p > s_exe_dir; p--)
        if (p[-1] == L'\\' || p[-1] == L'/') { p[-1] = 0; break; }
#else
    char b[1024];
    const ssize_t n = readlink("/proc/self/exe", b, sizeof b - 1);
    if (n > 0) { b[n] = 0; char* s = strrchr(b, '/'); if (s) *s = 0; mbstowcs(s_exe_dir, b, sizeof s_exe_dir / sizeof s_exe_dir[0]); }
#endif
#ifdef PS3RECOMP_DLSS_DLL_DIR
    mbstowcs(s_sdk_dir, PS3RECOMP_DLSS_DLL_DIR, sizeof s_sdk_dir / sizeof s_sdk_dir[0]);
#endif
    unsigned k = 0;
    if (s_exe_dir[0]) s_paths[k++] = s_exe_dir;
    if (s_sdk_dir[0]) s_paths[k++] = s_sdk_dir;
    memset(&s_common, 0, sizeof s_common);
    s_common.PathListInfo.Path = s_paths;
    s_common.PathListInfo.Length = k;
    const char* lv = getenv("PS3RECOMP_DLSS_LOG");
    const int level = lv && *lv ? atoi(lv) : 1;
    if (level > 0) {
        s_ngx_log_left = level > 1 ? 400 : 80;
        s_common.LoggingInfo.LoggingCallback = dlss_ngx_log;
        s_common.LoggingInfo.MinimumLoggingLevel = level > 1 ? NVSDK_NGX_LOGGING_LEVEL_VERBOSE : NVSDK_NGX_LOGGING_LEVEL_ON;
        s_common.LoggingInfo.DisableOtherLoggingSinks = true;   /* no NGX log files in the game folder */
    }
    if (dlss_file_in(s_exe_dir))
        DLSS_LOG("%ls found beside the exe (%ls)\n", DLSS_DLL_NAME, s_exe_dir);
    else if (dlss_file_in(s_sdk_dir))
        DLSS_LOG("%ls not beside the exe (%ls); using the SDK's copy in %ls\n", DLSS_DLL_NAME, s_exe_dir, s_sdk_dir);
    else
        DLSS_LOG("%ls MISSING: not beside the exe (%ls)%s%ls -- NGX cannot load DLSS (copy deps\\dlss\\lib\\win\\nvngx_dlss.dll there)\n",
                 DLSS_DLL_NAME, s_exe_dir, s_sdk_dir[0] ? L" nor in " : L"", s_sdk_dir);
    return &s_common;
}

static struct {
    int wanted, ok;
    VkDevice dev;
    NVSDK_NGX_Parameter* caps;
    NVSDK_NGX_Parameter* params;
    NVSDK_NGX_Handle* feature;
    unsigned rw, rh, dw, dh;
    int quality;
    unsigned n;
} D;

static char s_iext_names[16][VK_MAX_EXTENSION_NAME_SIZE];
static char s_dext_names[32][VK_MAX_EXTENSION_NAME_SIZE];

/* NGX set up this session: DLSS chosen at start, or (live) it may be chosen later from the menu --
 * NGX's Vulkan extensions can only be asked for when the device is made. PS3RECOMP_DLSS_LIVE=0: only
 * when chosen at start (as before). The backend asks for the device extensions on NVIDIA GPUs only. */
extern "C" int vk_dlss_wanted(void)
{
    static int w = -1;
    if (w < 0) { const char* e = getenv("PS3RECOMP_DLSS_LIVE");
                 const int s = vk_postfx_upscaler_setting();   /* DLSS or Auto */
                 w = s == 2 || s == 3 || !(e && *e == '0'); }
    return w;
}
/* DLSS runs now: NGX ready and DLSS the menu's choice */
extern "C" int vk_dlss_active(void) { return D.ok && vk_postfx_upscaler() == 2; }
extern "C" int vk_dlss_ready(void) { return D.ok; }

static NVSDK_NGX_FeatureDiscoveryInfo dlss_discovery(void)
{
    NVSDK_NGX_FeatureDiscoveryInfo info;
    memset(&info, 0, sizeof info);
    info.SDKVersion = NVSDK_NGX_Version_API;
    info.FeatureID = NVSDK_NGX_Feature_SuperSampling;
    info.Identifier.IdentifierType = NVSDK_NGX_Application_Identifier_Type_Project_Id;
    info.Identifier.v.ProjectDesc.ProjectId = kProjectId;
    info.Identifier.v.ProjectDesc.EngineType = NVSDK_NGX_ENGINE_TYPE_CUSTOM;
    info.Identifier.v.ProjectDesc.EngineVersion = "1.0";
    info.ApplicationDataPath = L".";
    info.FeatureInfo = dlss_common();
    return info;
}

extern "C" int vk_dlss_instance_exts(const char** out, int max)
{
    if (!vk_dlss_wanted()) return 0;
    NVSDK_NGX_FeatureDiscoveryInfo info = dlss_discovery();
    uint32_t n = 0;
    VkExtensionProperties* props = NULL;
    if (NVSDK_NGX_FAILED(NVSDK_NGX_VULKAN_GetFeatureInstanceExtensionRequirements(&info, &n, &props)) || !props) {
        DLSS_LOG("no instance extension list from NGX\n"); return 0; }
    int k = 0;
    for (uint32_t i = 0; i < n && k < max && k < 16; i++) {
        strncpy(s_iext_names[k], props[i].extensionName, VK_MAX_EXTENSION_NAME_SIZE - 1);
        out[k] = s_iext_names[k]; k++;
    }
    DLSS_LOG("NGX asks for %u instance extension(s)\n", n);
    return k;
}

extern "C" int vk_dlss_device_exts(VkInstance inst, VkPhysicalDevice phys, const char** out, int max)
{
    if (!vk_dlss_wanted()) return 0;
    NVSDK_NGX_FeatureDiscoveryInfo info = dlss_discovery();
    uint32_t n = 0;
    VkExtensionProperties* props = NULL;
    if (NVSDK_NGX_FAILED(NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements(inst, phys, &info, &n, &props)) || !props) {
        DLSS_LOG("no device extension list from NGX\n"); return 0; }
    int k = 0;
    for (uint32_t i = 0; i < n && k < max && k < 32; i++) {
        strncpy(s_dext_names[k], props[i].extensionName, VK_MAX_EXTENSION_NAME_SIZE - 1);
        out[k] = s_dext_names[k]; k++;
    }
    DLSS_LOG("NGX asks for %u device extension(s)\n", n);
    return k;
}

extern "C" int vk_dlss_init(VkInstance inst, VkPhysicalDevice phys, VkDevice dev,
                            PFN_vkGetInstanceProcAddr gipa, PFN_vkGetDeviceProcAddr gdpa)
{
    if (!vk_dlss_wanted() || D.ok) return D.ok;
    D.dev = dev;
    const NVSDK_NGX_FeatureCommonInfo* common = dlss_common();
    /* NGX's own verdict for this GPU + driver + OS, before init (says why, unlike Available) */
    {
        NVSDK_NGX_FeatureDiscoveryInfo info = dlss_discovery();
        NVSDK_NGX_FeatureRequirement req;
        memset(&req, 0, sizeof req);
        const NVSDK_NGX_Result rq = NVSDK_NGX_VULKAN_GetFeatureRequirements(inst, phys, &info, &req);
        const unsigned s = (unsigned)req.FeatureSupported;
        DLSS_LOG("NGX requirements: result 0x%08X %s, support bits 0x%X%s%s%s%s%s%s, min GPU arch 0x%X, min OS '%s'\n",
                 (unsigned)rq, ngx_result_name(rq), s, s == 0 && NVSDK_NGX_SUCCEED(rq) ? " (supported)" : "",
                 s & NVSDK_NGX_FeatureSupportResult_CheckNotPresent ? " CheckNotPresent" : "",
                 s & NVSDK_NGX_FeatureSupportResult_DriverVersionUnsupported ? " DriverVersionUnsupported" : "",
                 s & NVSDK_NGX_FeatureSupportResult_AdapterUnsupported ? " AdapterUnsupported" : "",
                 s & NVSDK_NGX_FeatureSupportResult_OSVersionBelowMinimumSupported ? " OSVersionBelowMinimum" : "",
                 s & NVSDK_NGX_FeatureSupportResult_NotImplemented ? " NotImplemented" : "",
                 req.MinHWArchitecture, req.MinOSVersion);
    }
    NVSDK_NGX_Result r = NVSDK_NGX_VULKAN_Init_with_ProjectID(kProjectId, NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0", L".",
                                                              inst, phys, dev, gipa, gdpa, common, NVSDK_NGX_Version_API);
    DLSS_LOG("NGX init: 0x%08X %s\n", (unsigned)r, ngx_result_name(r));
    if (NVSDK_NGX_FAILED(r)) { s_ngx_log_left = 0; return 0; }
    if (NVSDK_NGX_FAILED(NVSDK_NGX_VULKAN_GetCapabilityParameters(&D.caps)) || !D.caps) {
        DLSS_LOG("no capability parameters\n"); s_ngx_log_left = 0; return 0; }
    int avail = 0, needs_driver = 0, init_res = 0, drv_major = 0, drv_minor = 0;
    const NVSDK_NGX_Result ra = NVSDK_NGX_Parameter_GetI(D.caps, NVSDK_NGX_Parameter_SuperSampling_Available, &avail);
    NVSDK_NGX_Parameter_GetI(D.caps, NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver, &needs_driver);
    NVSDK_NGX_Parameter_GetI(D.caps, NVSDK_NGX_Parameter_SuperSampling_FeatureInitResult, &init_res);
    NVSDK_NGX_Parameter_GetI(D.caps, NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMajor, &drv_major);
    NVSDK_NGX_Parameter_GetI(D.caps, NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMinor, &drv_minor);
    DLSS_LOG("NGX result: SuperSampling.Available %d (query 0x%08X), FeatureInitResult 0x%08X %s, NeedsUpdatedDriver %d (min driver %d.%d)\n",
             avail, (unsigned)ra, (unsigned)init_res, ngx_result_name((NVSDK_NGX_Result)init_res), needs_driver, drv_major, drv_minor);
    if (!avail) {
        DLSS_LOG("DLSS not available: %s\n",
                 needs_driver ? "NGX says the NVIDIA driver is too old for this DLSS DLL"
                 : ((NVSDK_NGX_Result)init_res == NVSDK_NGX_Result_FAIL_FeatureNotFound || (!dlss_file_in(s_exe_dir) && !dlss_file_in(s_sdk_dir)))
                     ? "NGX could not find/load nvngx_dlss.dll (see the path line above)"
                     : ngx_result_name((NVSDK_NGX_Result)init_res));
        s_ngx_log_left = 0;
        return 0;
    }
    s_ngx_log_left = 0;   /* NGX's own lines only while it starts */
    if (s_ngx_log_probes)
        DLSS_LOG("(%d NGX lines left out: its look for per-app model updates of each feature it knows -- \"failed to load ... "
                 "from cache\" -- normal for this game, not a DLSS failure; PS3RECOMP_DLSS_LOG=2 shows them)\n", s_ngx_log_probes);
    if (NVSDK_NGX_FAILED(NVSDK_NGX_VULKAN_AllocateParameters(&D.params))) { DLSS_LOG("no parameter map\n"); return 0; }
    D.ok = 1;
    DLSS_LOG("NGX ready, DLSS available\n");
    return 1;
}

static NVSDK_NGX_Resource_VK dlss_res(const vk_dlss_image* im, int rw)
{
    VkImageSubresourceRange sr;
    sr.aspectMask = im->aspect; sr.baseMipLevel = 0; sr.levelCount = 1; sr.baseArrayLayer = 0; sr.layerCount = 1;
    return NVSDK_NGX_Create_ImageView_Resource_VK(im->view, im->image, sr, im->format, im->w, im->h, rw != 0);
}

/* the inputs SHADER_READ_ONLY_OPTIMAL for the evaluate (guide 3.4), GENERAL again after
 * (the backend's convention); the output stays GENERAL (a storage image) */
static void dlss_layouts(VkCommandBuffer cmd, PFN_vkCmdPipelineBarrier bar, const vk_dlss_image* const* ims, int n, int to_read)
{
    VkImageMemoryBarrier b[4];
    for (int i = 0; i < n; i++) {
        memset(&b[i], 0, sizeof b[i]);
        b[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b[i].srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT;
        b[i].dstAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT;
        b[i].oldLayout = to_read ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b[i].newLayout = to_read ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
        b[i].srcQueueFamilyIndex = b[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b[i].image = ims[i]->image;
        b[i].subresourceRange.aspectMask = ims[i]->layout_aspect;
        b[i].subresourceRange.levelCount = 1;
        b[i].subresourceRange.layerCount = 1;
    }
    bar(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, (uint32_t)n, b);
}

/* [drs] a feature per ladder step, all made at the first evaluate (never at a step change); D.feature /
 * D.rw / D.rh are the one in use */
#define DLSS_STEPS 4
static struct { int n; uint32_t w[DLSS_STEPS], h[DLSS_STEPS]; NVSDK_NGX_Handle* f[DLSS_STEPS]; unsigned dw, dh; } g_st;
static void dlss_release_all(void)
{
    for (int k = 0; k < DLSS_STEPS; k++) if (g_st.f[k]) { NVSDK_NGX_VULKAN_ReleaseFeature(g_st.f[k]); g_st.f[k] = NULL; }
    if (D.feature && !g_st.dw) NVSDK_NGX_VULKAN_ReleaseFeature(D.feature);
    D.feature = NULL; g_st.dw = g_st.dh = 0;
}
extern "C" void vk_dlss_set_steps(int n, const uint32_t* w, const uint32_t* h)
{
    if (n > DLSS_STEPS) n = DLSS_STEPS;
    int same = n == g_st.n;
    for (int k = 0; k < n && same; k++) same = g_st.w[k] == w[k] && g_st.h[k] == h[k];
    if (same) return;
    if (D.ok) dlss_release_all();          /* (the setting changed: the GPU was idled for it) */
    g_st.n = n;
    for (int k = 0; k < n; k++) { g_st.w[k] = w[k]; g_st.h[k] = h[k]; }
}
static int dlss_make(VkCommandBuffer cmd, unsigned iw, unsigned ih, unsigned ow, unsigned oh, NVSDK_NGX_Handle** f)
{
    NVSDK_NGX_DLSS_Create_Params cp;
    memset(&cp, 0, sizeof cp);
    cp.Feature.InWidth = iw; cp.Feature.InHeight = ih;
    cp.Feature.InTargetWidth = ow; cp.Feature.InTargetHeight = oh;
    /* the quality preset from the scale (DLSS uses it for its tuning; the size is ours) */
    const float k = (float)iw / (float)ow;
    cp.Feature.InPerfQualityValue = k >= 0.99f ? NVSDK_NGX_PerfQuality_Value_DLAA
                                  : k >= 0.64f ? NVSDK_NGX_PerfQuality_Value_MaxQuality
                                  : k >= 0.56f ? NVSDK_NGX_PerfQuality_Value_Balanced
                                  : k >= 0.45f ? NVSDK_NGX_PerfQuality_Value_MaxPerf
                                               : NVSDK_NGX_PerfQuality_Value_UltraPerformance;
    cp.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;   /* not HDR, not jittered MVs, depth not inverted */
    const NVSDK_NGX_Result r = NGX_VULKAN_CREATE_DLSS_EXT1(D.dev, cmd, 1, 1, f, D.params, &cp);
    if (NVSDK_NGX_FAILED(r) || !*f) { DLSS_LOG("feature creation failed (0x%08X)\n", (unsigned)r); *f = NULL; return 0; }
    DLSS_LOG("feature %ux%u -> %ux%u (preset value %d)\n", iw, ih, ow, oh, (int)cp.Feature.InPerfQualityValue);
    return 1;
}

extern "C" int vk_dlss_evaluate(VkCommandBuffer cmd, PFN_vkCmdPipelineBarrier bar,
                                const vk_dlss_image* color, const vk_dlss_image* depth, const vk_dlss_image* mv,
                                const vk_dlss_image* mask, const vk_dlss_image* out,
                                float jx, float jy, int reset, float frame_ms)
{
    if (!D.ok || !color || !depth || !mv || !out) return 0;
    int at = -1;                                     /* [drs] the step this input is */
    for (int k = 0; k < g_st.n; k++) if (g_st.w[k] == color->w && g_st.h[k] == color->h) at = k;
    if (at >= 0) {
        if (g_st.dw != out->w || g_st.dh != out->h) {
            dlss_release_all();
            g_st.dw = out->w; g_st.dh = out->h;
            for (int k = 0; k < g_st.n; k++) if (!dlss_make(cmd, g_st.w[k], g_st.h[k], out->w, out->h, &g_st.f[k])) { D.ok = 0; return 0; }
        }
        if (D.feature != g_st.f[at]) reset = 1;
        D.feature = g_st.f[at]; D.rw = color->w; D.rh = color->h; D.dw = out->w; D.dh = out->h;
    } else if (!D.feature || g_st.dw || D.rw != color->w || D.rh != color->h || D.dw != out->w || D.dh != out->h) {
        dlss_release_all();
        if (!dlss_make(cmd, color->w, color->h, out->w, out->h, &D.feature)) { D.ok = 0; return 0; }
        D.rw = color->w; D.rh = color->h; D.dw = out->w; D.dh = out->h;
        reset = 1;
    }
    const vk_dlss_image* ins[4] = { color, depth, mv, mask };
    const int nin = mask ? 4 : 3;
    dlss_layouts(cmd, bar, ins, nin, 1);
    NVSDK_NGX_Resource_VK rc = dlss_res(color, 0), rd = dlss_res(depth, 0), rm = dlss_res(mv, 0), ro = dlss_res(out, 1);
    NVSDK_NGX_Resource_VK rb;
    if (mask) rb = dlss_res(mask, 0);
    NVSDK_NGX_VK_DLSS_Eval_Params ep;
    memset(&ep, 0, sizeof ep);
    ep.Feature.pInColor = &rc;
    ep.Feature.pInOutput = &ro;
    ep.pInDepth = &rd;
    ep.pInMotionVectors = &rm;
    ep.InJitterOffsetX = jx; ep.InJitterOffsetY = jy;
    ep.InRenderSubrectDimensions.Width = color->w; ep.InRenderSubrectDimensions.Height = color->h;
    ep.InReset = reset ? 1 : 0;
    ep.InMVScaleX = 1.0f; ep.InMVScaleY = 1.0f;
    ep.pInBiasCurrentColorMask = mask ? &rb : NULL;
    ep.InPreExposure = 1.0f; ep.InExposureScale = 1.0f;
    ep.InFrameTimeDeltaInMsec = frame_ms;
    const NVSDK_NGX_Result r = NGX_VULKAN_EVALUATE_DLSS_EXT(cmd, D.feature, D.params, &ep);
    dlss_layouts(cmd, bar, ins, nin, 0);
    if (NVSDK_NGX_FAILED(r)) { if (D.n++ < 4u) DLSS_LOG("evaluate failed (0x%08X)\n", (unsigned)r); return 0; }
    if (D.n++ == 0u) DLSS_LOG("first frame\n");
    return 1;
}

/* for the menu: 0 = built without the SDK, 1 = not chosen, 2 = running, 3 = chosen but not available here */
extern "C" int vk_dlss_state(void) { return vk_postfx_upscaler() != 2 ? 1 : D.ok ? 2 : 3; }

extern "C" void vk_dlss_shutdown(void)
{
    dlss_release_all();
    if (D.params) NVSDK_NGX_VULKAN_DestroyParameters(D.params);
    if (D.ok || D.caps) NVSDK_NGX_VULKAN_Shutdown1(D.dev);
    memset(&D, 0, sizeof D);
}

#else   /* built without the SDK */
extern "C" int vk_dlss_wanted(void) { return 0; }
extern "C" int vk_dlss_active(void) { return 0; }
extern "C" void vk_dlss_set_steps(int n, const uint32_t* w, const uint32_t* h) { (void)n; (void)w; (void)h; }
extern "C" int vk_dlss_ready(void) { return 0; }
extern "C" int vk_dlss_instance_exts(const char** out, int max) { (void)out; (void)max; return 0; }
extern "C" int vk_dlss_device_exts(VkInstance i, VkPhysicalDevice p, const char** out, int max) { (void)i; (void)p; (void)out; (void)max; return 0; }
extern "C" int vk_dlss_init(VkInstance i, VkPhysicalDevice p, VkDevice d, PFN_vkGetInstanceProcAddr g, PFN_vkGetDeviceProcAddr h)
{ (void)i; (void)p; (void)d; (void)g; (void)h; return 0; }
extern "C" int vk_dlss_evaluate(VkCommandBuffer c, PFN_vkCmdPipelineBarrier b, const vk_dlss_image* a, const vk_dlss_image* d,
                                const vk_dlss_image* m, const vk_dlss_image* k, const vk_dlss_image* o, float x, float y, int r, float f)
{ (void)c; (void)b; (void)a; (void)d; (void)m; (void)k; (void)o; (void)x; (void)y; (void)r; (void)f; return 0; }
extern "C" void vk_dlss_shutdown(void) {}
extern "C" int vk_dlss_state(void) { return 0; }
#endif
