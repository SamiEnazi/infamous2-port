/* [up] AMD FSR upscaling through AMD's FSR API (FidelityFX SDK 2.4.0, deps/fidelityfx-sdk-2.4.0), Vulkan.
 *
 * The temporal FSR choice ("FSR 3.1" in F2 > Graphics > Upscaler, PS3RECOMP_UPSCALER=fsr3). On Windows AMD's
 * signed amd_fidelityfx_loader_vk.dll + amd_fidelityfx_upscaler_vk.dll (beside the exe; rebuild_win.py copies
 * them, licence: deps/fidelityfx-sdk-2.4.0/docs/license.md) give the newest provider for this GPU: FSR 3.1.6
 * on any GPU, FSR 4.1 (machine-learned) on the AMD cards that have it. On Linux there is no AMD loader: a
 * Vulkan FSR provider (amd_fidelityfx_upscaler_vk.so, such as fsr4up-vk) is dlopen'd from beside the exe or
 * PS3RECOMP_FFX_DIR and asked for its newest FSR 4 version explicitly. Without a provider, or off, the port's
 * own FSR 2.2.1 dispatcher (vk_fsr2.inc) runs instead, then FSR 1.
 *
 * Inputs are FSR 2's and DLSS's (vk_upscale.inc): the composite's colour at the internal size (RGBA8, the
 * game's gamma-encoded LDR colour: FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE), the scene depth (D32S8 or D32,
 * not inverted, finite), camera motion vectors in render pixels without jitter (motionVectorScale 1, 1), the
 * reactive mask (characters + particles), the jitter in render pixels, the camera's near/far/vertical fov.
 * On Linux the 1x1 R32F exposure image (1.0; the LDR colour has no auto exposure) is passed too, as the Linux
 * Vulkan providers require it.
 *
 * AMD's Vulkan backend uses fp16 and wave64 shader variants whenever the GPU offers them, so the device is
 * made with shaderFloat16/shaderInt8 and subgroupSizeControl on when FSR may run (vk_ffxup_device_features,
 * the backend). */
#define VK_NO_PROTOTYPES
#include "vk_ffxup.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
extern "C" int vk_postfx_upscaler(void);   /* vk_postfx.c */

#if defined(PS3RECOMP_FFXUP)

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
typedef HMODULE ffx_lib_t;
#define FFX_SEP '\\'
#define FFX_LIB "amd_fidelityfx_loader_vk.dll"
#define FFX_UPSCALER "amd_fidelityfx_upscaler_vk.dll"
#else
#include <dlfcn.h>
#include <unistd.h>
#include <sys/stat.h>
typedef void* ffx_lib_t;
#define FFX_SEP '/'
#define FFX_LIB "amd_fidelityfx_upscaler_vk.so"
#endif

#include <ffx_api.h>
#include <ffx_api_types.h>
#include <vk/ffx_api_vk.h>
#include <ffx_upscale.h>

#define FFX_LOG(...) do { fprintf(stderr, "[RSX vulkan] [fsr3] " __VA_ARGS__); } while (0)

static struct {
    int tried, ok, failed;
    ffx_lib_t dll;
    PfnFfxCreateContext create;
    PfnFfxDestroyContext destroy;
    PfnFfxQuery query;
    PfnFfxDispatch dispatch;
    PfnFfxConfigure configure;
    VkDevice dev;
    VkPhysicalDevice phys;
    PFN_vkGetDeviceProcAddr gdpa;
    ffxContext ctx;
    uint32_t rw, rh, dw, dh;
    uint64_t version_id;
    unsigned n, nmsg;
    char path[1200];
    char version[64];
} F;

static char s_exe_dir[1024];

static int ffx_abspath(const char* in, char* out, size_t cap)
{
    if (!in || !*in || !cap) return 0;
#ifdef _WIN32
    const DWORD n = GetFullPathNameA(in, (DWORD)cap, out, NULL);
    return n > 0 && n < cap;
#else
    char full[4096];
    if (!realpath(in, full)) return 0;
    snprintf(out, cap, "%s", full);
    return 1;
#endif
}

static const char* ffx_exe_dir(void)
{
    if (!s_exe_dir[0]) {
#ifdef _WIN32
        DWORD n = GetModuleFileNameA(NULL, s_exe_dir, (DWORD)sizeof s_exe_dir);
        if (n == 0 || n >= sizeof s_exe_dir) { s_exe_dir[0] = 0; return s_exe_dir; }
#else
        ssize_t n = readlink("/proc/self/exe", s_exe_dir, sizeof s_exe_dir - 1);
        if (n <= 0 || (size_t)n >= sizeof s_exe_dir) { s_exe_dir[0] = 0; return s_exe_dir; }
        s_exe_dir[n] = 0;
#endif
        for (char* p = s_exe_dir + strlen(s_exe_dir); p > s_exe_dir; p--)
            if (p[-1] == '/' || p[-1] == '\\') { p[-1] = 0; break; }
    }
    return s_exe_dir;
}

static int ffx_env_dir(char* out, size_t cap)
{
    const char* e = getenv("PS3RECOMP_FFX_DIR");
    if (!e || !*e) { if (cap) out[0] = 0; return 0; }
    if (ffx_abspath(e, out, cap)) return 1;
    if (cap) out[0] = 0;
    return 0;
}

static int ffx_file_abs(const char* path)
{
#ifdef _WIN32
    const DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && access(path, R_OK) == 0;
#endif
}

/* Full absolute path of `name` in `dir`, or 0 if it is not a readable file there. */
static int ffx_file_in(const char* dir, const char* name, char* out, size_t cap)
{
    char joined[1200];
    if (!dir || !*dir) return 0;
    snprintf(joined, sizeof joined, "%s%c%s", dir, FFX_SEP, name);
    if (!ffx_file_abs(joined)) return 0;
    return ffx_abspath(joined, out, cap);
}

/* Only these two places: the folder in PS3RECOMP_FFX_DIR, then beside the executable. */
static int ffx_find(const char* name, char* out, size_t cap)
{
    char dir[1200];
    if (ffx_env_dir(dir, sizeof dir) && ffx_file_in(dir, name, out, cap)) return 1;
    return ffx_file_in(ffx_exe_dir(), name, out, cap);
}

static ffx_lib_t ffx_open_path(const char* path)
{
#ifdef _WIN32
    return LoadLibraryExA(path, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
#else
    return dlopen(path, RTLD_NOW | RTLD_LOCAL);
#endif
}

static void* ffx_sym(ffx_lib_t lib, const char* name)
{
#ifdef _WIN32
    return (void*)GetProcAddress(lib, name);
#else
    return dlsym(lib, name);
#endif
}

static void ffx_close(ffx_lib_t lib)
{
#ifdef _WIN32
    FreeLibrary(lib);
#else
    dlclose(lib);
#endif
}

/* AMD's library and the provider it offers for this GPU, asked before the device is made */
extern "C" int vk_ffxup_wanted(void)
{
    static int w = -1;
    if (w < 0) {
        const char* e = getenv("PS3RECOMP_FFX");
        char path[1200];
        int have = !(e && *e == '0') && ffx_find(FFX_LIB, path, sizeof path);
#ifdef _WIN32
        if (have) {
            char up[1200];
            const char* sep = strrchr(path, '\\');
            if (!sep) sep = strrchr(path, '/');
            if (sep) {
                const size_t dn = (size_t)(sep - path + 1);
                snprintf(up, sizeof up, "%.*s%s", (int)dn, path, FFX_UPSCALER);
                have = ffx_file_abs(up);
            } else have = 0;
        }
#endif
        w = have;
        if (!w && !(e && *e == '0')) {
            const char* ev = getenv("PS3RECOMP_FFX_DIR");
            const char* ex = ffx_exe_dir();
            FFX_LOG("%s not found beside the executable (%s) or in PS3RECOMP_FFX_DIR (%s): FSR 3.1/4 off, FSR 2.2 instead\n",
                    FFX_LIB, ex && *ex ? ex : "?", ev && *ev ? ev : "unset");
        }
    }
    return w;
}

static void ffx_wide_to_utf8(const wchar_t* w, char* out, size_t cap)
{
    size_t j = 0;
    if (!cap) return;
    if (!w) { out[0] = 0; return; }
    for (; *w && j + 4 < cap; w++) {
        const uint32_t c = (uint32_t)*w;
        if (c < 0x80u) out[j++] = (char)c;
        else if (c < 0x800u) {
            out[j++] = (char)(0xC0u | (c >> 6));
            out[j++] = (char)(0x80u | (c & 0x3Fu));
        } else if (c < 0x10000u) {
            out[j++] = (char)(0xE0u | (c >> 12));
            out[j++] = (char)(0x80u | ((c >> 6) & 0x3Fu));
            out[j++] = (char)(0x80u | (c & 0x3Fu));
        } else {
            out[j++] = (char)(0xF0u | (c >> 18));
            out[j++] = (char)(0x80u | ((c >> 12) & 0x3Fu));
            out[j++] = (char)(0x80u | ((c >> 6) & 0x3Fu));
            out[j++] = (char)(0x80u | (c & 0x3Fu));
        }
    }
    out[j] = 0;
}

static void ffx_msg(uint32_t type, const wchar_t* msg)
{
    if (!msg || F.nmsg >= 40u) return;
    F.nmsg++;
#ifdef _WIN32
    fprintf(stderr, "[RSX vulkan] [fsr3] amd %s: %ls\n", type == FFX_API_MESSAGE_TYPE_ERROR ? "error" : "warning", msg);
#else
    char text[1024];
    ffx_wide_to_utf8(msg, text, sizeof text);
    fprintf(stderr, "[RSX vulkan] [fsr3] amd %s: %s\n", type == FFX_API_MESSAGE_TYPE_ERROR ? "error" : "warning", text);
#endif
}

static int ffx_ver_triple(const char* name, uint32_t v[3])
{
    if (!name) return 0;
    const char* p = name;
    while (*p && (*p < '0' || *p > '9')) p++;
    return sscanf(p, "%u.%u.%u", &v[0], &v[1], &v[2]) == 3;
}

extern "C" int vk_ffxup_init(VkPhysicalDevice phys, VkDevice dev, PFN_vkGetDeviceProcAddr gdpa)
{
    if (F.tried) return F.ok;
    F.tried = 1;
    if (!vk_ffxup_wanted()) return 0;
    if (!ffx_find(FFX_LIB, F.path, sizeof F.path)) {
        FFX_LOG("%s not found beside the executable or in PS3RECOMP_FFX_DIR: FSR 2.2 instead\n", FFX_LIB);
        return 0;
    }
    F.dll = ffx_open_path(F.path);
    if (!F.dll) {
#ifdef _WIN32
        FFX_LOG("could not load %s (error %lu): FSR 2.2 instead\n", F.path, (unsigned long)GetLastError());
#else
        FFX_LOG("could not load %s (%s): FSR 2.2 instead\n", F.path, dlerror());
#endif
        return 0;
    }
    F.create = (PfnFfxCreateContext)ffx_sym(F.dll, "ffxCreateContext");
    F.destroy = (PfnFfxDestroyContext)ffx_sym(F.dll, "ffxDestroyContext");
    F.query = (PfnFfxQuery)ffx_sym(F.dll, "ffxQuery");
    F.dispatch = (PfnFfxDispatch)ffx_sym(F.dll, "ffxDispatch");
    F.configure = (PfnFfxConfigure)ffx_sym(F.dll, "ffxConfigure");
    if (!F.create || !F.destroy || !F.query || !F.dispatch) {
        FFX_LOG("%s lacks the FSR API entry points: FSR 2.2 instead\n", F.path);
        ffx_close(F.dll); F.dll = NULL;
        return 0;
    }
    F.phys = phys; F.dev = dev; F.gdpa = gdpa;
    /* the versions this GPU + driver + library offer (newest first), and the newest for the context */
    {
        VkDeviceContext dc = { dev, phys, gdpa };
        uint64_t count = 0;
        ffxQueryDescGetVersions q;
        memset(&q, 0, sizeof q);
        q.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
        q.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
        q.device = &dc;
        q.outputCount = &count;
        ffxReturnCode_t r = F.query(NULL, &q.header);
        uint64_t ids[16]; const char* names[16];
        const uint64_t n = count < 16u ? count : 16u;
        if (r == FFX_API_RETURN_OK && n) {
            memset(ids, 0, sizeof ids); memset(names, 0, sizeof names);
            uint64_t cap = n;
            q.outputCount = &cap; q.versionIds = ids; q.versionNames = names;
            r = F.query(NULL, &q.header);
        }
        if (r != FFX_API_RETURN_OK || !n) {
            FFX_LOG("%s: ffxQuery could not list upscalers (result %u, count %llu): FSR 2.2 instead\n",
                    F.path, (unsigned)r, (unsigned long long)count);
            return 0;
        }
        char list[512] = "";
        uint32_t best[3] = { 0, 0, 0 }, got = 0;
        uint64_t best_id = 0;
        const char* best_name = NULL;
        for (uint64_t i = 0; i < n; i++) {
            const char* nm = names[i] ? names[i] : "?";
            const size_t l = strlen(list);
            if (l + 1 < sizeof list) snprintf(list + l, sizeof list - l, "%s%s", l ? ", " : "", nm);
            uint32_t v[3];
            if (ffx_ver_triple(nm, v) &&
                (!got || v[0] > best[0] || (v[0] == best[0] && (v[1] > best[1] || (v[1] == best[1] && v[2] > best[2]))))) {
                best[0] = v[0]; best[1] = v[1]; best[2] = v[2]; best_id = ids[i]; best_name = nm; got = 1;
            }
        }
        if (!got) { best_id = ids[0]; best_name = names[0] ? names[0] : "?"; }
        F.version_id = best_id;
        snprintf(F.version, sizeof F.version, "%s", best_name ? best_name : "?");
        FFX_LOG("AMD FSR API loaded from %s; upscalers here: %s; using %s (query %u, id 0x%llX)\n",
                F.path, list[0] ? list : "none listed", F.version, (unsigned)r, (unsigned long long)F.version_id);
    }
    F.ok = 1;
    return 1;
}

extern "C" const char* vk_ffxup_version(void) { return F.version[0] ? F.version : NULL; }
extern "C" int vk_ffxup_ready(void) { return F.ok && !F.failed; }

static FfxApiResource ffx_res(const vk_dlss_image* im, uint32_t usage, uint32_t state)
{
    FfxApiResource r;
    memset(&r, 0, sizeof r);
    r.resource = (void*)im->image;
    r.state = state;
    r.description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
    r.description.format = ffxApiGetSurfaceFormatVK(im->format);
    r.description.width = im->w;
    r.description.height = im->h;
    r.description.depth = 1;
    r.description.mipCount = 1;
    r.description.flags = FFX_API_RESOURCE_FLAGS_NONE;
    r.description.usage = usage;
    return r;
}

static uint32_t g_max_w, g_max_h;      /* [drs] the largest render size that will come (0 = the input's) */
extern "C" void vk_ffxup_set_max(uint32_t w, uint32_t h) { g_max_w = w; g_max_h = h; }

static void ffx_release(void)
{
    if (F.ctx) { F.destroy(&F.ctx, NULL); F.ctx = NULL; }
}

extern "C" int vk_ffxup_evaluate(VkCommandBuffer cmd, const vk_dlss_image* color, const vk_dlss_image* depth,
                                 const vk_dlss_image* mv, const vk_dlss_image* react, const vk_dlss_image* exposure,
                                 const vk_dlss_image* out,
                                 float jx, float jy, int reset, float frame_ms, float cam_near, float cam_far, float fov_y)
{
    if (!F.ok || F.failed || !color || !depth || !mv || !out) return 0;
    (void)exposure;
    if (depth->format != VK_FORMAT_D32_SFLOAT && depth->format != VK_FORMAT_D32_SFLOAT_S8_UINT) {
        FFX_LOG("%s: scene depth format %d is not a 32-bit float one: FSR 3.1/4 off, FSR 2.2 instead\n",
                F.path, (int)depth->format);
        F.failed = 1; return 0;
    }
    static int linear = -1;
    if (linear < 0) { const char* e = getenv("PS3RECOMP_FFX_LINEAR"); linear = e && *e == '1'; }
    const uint32_t mw = g_max_w > color->w ? g_max_w : color->w, mh = g_max_h > color->h ? g_max_h : color->h;
    if (!F.ctx || F.rw != mw || F.rh != mh || F.dw != out->w || F.dh != out->h) {
        ffx_release();
        VkDeviceContext dc = { F.dev, F.phys, F.gdpa };
        ffxCreateBackendVKDesc be;
        memset(&be, 0, sizeof be);
        be.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
        be.deviceContext = dc;
#ifdef _WIN32
        ffxCreateContextDescUpscaleVersion ver;
        memset(&ver, 0, sizeof ver);
        ver.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION;
        ver.version = FFX_UPSCALER_VERSION;
        be.header.pNext = &ver.header;
#else
        /* The Linux Vulkan providers (fsr4-vk / fsr4up-vk) enumerate their version ids and read the older
         * backend description; chain both, as Longshot does. */
        ffxOverrideVersion ver;
        memset(&ver, 0, sizeof ver);
        ver.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
        ver.versionId = F.version_id;
        ffxCreateBackendVKDesc_DEPRECATED legacy;
        memset(&legacy, 0, sizeof legacy);
        legacy.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK_DEPRECATED;
        legacy.vkDevice = F.dev;
        legacy.vkPhysicalDevice = F.phys;
        legacy.vkDeviceProcAddr = F.gdpa;
        be.header.pNext = &ver.header;
        ver.header.pNext = &legacy.header;
#endif
        ffxCreateContextDescUpscale cd;
        memset(&cd, 0, sizeof cd);
        cd.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
        cd.header.pNext = &be.header;
        cd.flags = linear ? 0u : (uint32_t)FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE;
#ifndef _WIN32
        cd.flags |= (uint32_t)FFX_UPSCALE_ENABLE_DYNAMIC_RESOLUTION;
#endif
        cd.maxRenderSize.width = mw; cd.maxRenderSize.height = mh;
        cd.maxUpscaleSize.width = out->w; cd.maxUpscaleSize.height = out->h;
        cd.fpMessage = ffx_msg;
        const ffxReturnCode_t r = F.create(&F.ctx, &cd.header, NULL);
        if (r != FFX_API_RETURN_OK || !F.ctx) {
            FFX_LOG("%s: context creation failed (%u): FSR 2.2 instead\n", F.path, (unsigned)r);
            F.ctx = NULL; F.failed = 1; return 0;
        }
        F.rw = mw; F.rh = mh; F.dw = out->w; F.dh = out->h;
        ffxQueryGetProviderVersion pv;
        memset(&pv, 0, sizeof pv);
        pv.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
        if (F.query(&F.ctx, &pv.header) == FFX_API_RETURN_OK && pv.versionName && *pv.versionName)
            snprintf(F.version, sizeof F.version, "%s", pv.versionName);
        FFX_LOG("context %ux%u -> %ux%u, provider %s (id 0x%llX)%s\n", F.rw, F.rh, F.dw, F.dh,
                F.version[0] ? F.version : "?", (unsigned long long)F.version_id,
                linear ? ", colour as linear (PS3RECOMP_FFX_LINEAR=1)" : "");
        reset = 1;
    }
    ffxDispatchDescUpscale d;
    memset(&d, 0, sizeof d);
    d.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
    d.commandList = (void*)cmd;
    d.color = ffx_res(color, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    d.depth = ffx_res(depth, FFX_API_RESOURCE_USAGE_DEPTHTARGET |
                             (depth->format == VK_FORMAT_D32_SFLOAT_S8_UINT ? FFX_API_RESOURCE_USAGE_STENCILTARGET : 0),
                      FFX_API_RESOURCE_STATE_COMPUTE_READ);
    d.motionVectors = ffx_res(mv, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
    if (react) d.reactive = ffx_res(react, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
#ifndef _WIN32
    if (exposure && exposure->image)
        d.exposure = ffx_res(exposure, FFX_API_RESOURCE_USAGE_READ_ONLY, FFX_API_RESOURCE_STATE_COMPUTE_READ);
#endif
    d.output = ffx_res(out, FFX_API_RESOURCE_USAGE_UAV, FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
    d.jitterOffset.x = jx; d.jitterOffset.y = jy;
    d.motionVectorScale.x = 1.0f; d.motionVectorScale.y = 1.0f;   /* render pixels */
    d.renderSize.width = color->w; d.renderSize.height = color->h;
    d.upscaleSize.width = out->w; d.upscaleSize.height = out->h;
    d.enableSharpening = true;
    d.sharpness = 0.6f;
    { const char* e = getenv("PS3RECOMP_FFX_SHARPNESS"); if (e && *e) { d.sharpness = (float)atof(e); d.enableSharpening = d.sharpness > 0.0f; } }
    d.frameTimeDelta = frame_ms > 0.0f ? frame_ms : 16.7f;
    d.preExposure = 1.0f;
    d.reset = reset ? true : false;
    d.cameraNear = cam_near > 0.0f ? cam_near : 0.1f;
    d.cameraFar = cam_far > d.cameraNear ? cam_far : 10000.0f;
    d.cameraFovAngleVertical = fov_y > 0.0f ? fov_y : 1.0f;
    d.viewSpaceToMetersFactor = 1.0f;
    d.flags = linear ? 0u : (uint32_t)FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB;
    const ffxReturnCode_t r = F.dispatch(&F.ctx, &d.header);
    if (r != FFX_API_RETURN_OK) {
        if (F.n++ < 4u) FFX_LOG("%s: dispatch failed (%u)\n", F.path, (unsigned)r);
        return 0;
    }
    if (F.n++ == 0u) FFX_LOG("first frame (%s)\n", F.version[0] ? F.version : "?");
    return 1;
}

extern "C" void vk_ffxup_shutdown(void)
{
    ffx_release();
    if (F.dll) ffx_close(F.dll);
    memset(&F, 0, sizeof F);
}

#else   /* built without the SDK: FSR 2.2.1 (vk_fsr2.inc) is the temporal FSR */
extern "C" int vk_ffxup_wanted(void) { return 0; }
extern "C" int vk_ffxup_init(VkPhysicalDevice p, VkDevice d, PFN_vkGetDeviceProcAddr g) { (void)p; (void)d; (void)g; return 0; }
extern "C" int vk_ffxup_ready(void) { return 0; }
extern "C" const char* vk_ffxup_version(void) { return NULL; }
extern "C" int vk_ffxup_evaluate(VkCommandBuffer c, const vk_dlss_image* a, const vk_dlss_image* z, const vk_dlss_image* m,
                                 const vk_dlss_image* k, const vk_dlss_image* e, const vk_dlss_image* o, float x, float y,
                                 int r, float f, float n, float fa, float fv)
{ (void)c; (void)a; (void)z; (void)m; (void)k; (void)e; (void)o; (void)x; (void)y; (void)r; (void)f; (void)n; (void)fa; (void)fv; return 0; }
extern "C" void vk_ffxup_shutdown(void) {}
extern "C" void vk_ffxup_set_max(uint32_t w, uint32_t h) { (void)w; (void)h; }
#endif
