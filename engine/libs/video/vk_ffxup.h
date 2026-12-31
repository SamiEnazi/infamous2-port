/* [up] AMD FSR 3.1 / 4 upscaling through AMD's FSR API (vk_ffxup.cpp): the C side. Without the FidelityFX
 * SDK in deps/ (CMake: PS3RECOMP_FFXUP), or without a provider library at run time, vk_ffxup_wanted() is 0
 * and the calls are stubs (the built-in FSR 2.2.1 path runs instead). */
#ifndef PS3RECOMP_VK_FFXUP_H
#define PS3RECOMP_VK_FFXUP_H
#include "vk_dlss.h"   /* vk_dlss_image: the same image description */
#ifdef __cplusplus
extern "C" {
#endif

int  vk_ffxup_wanted(void);           /* AMD's DLLs beside the exe (before vkCreateDevice: fp16/wave64 features) */
int  vk_ffxup_init(VkPhysicalDevice phys, VkDevice dev, PFN_vkGetDeviceProcAddr gdpa);   /* after it: 1 = loaded */
int  vk_ffxup_ready(void);            /* loaded and not failed */
const char* vk_ffxup_version(void);   /* the provider in use ("FSR 3.1.6", ...) once a frame ran, else NULL */
/* One frame: colour/depth/vectors/reactive/exposure (the last three may be NULL) at the render size, out
 * (storage, GENERAL) at the display size; jitter in render pixels; camera near/far and vertical fov (radians).
 * 1 when out was written. */
int  vk_ffxup_evaluate(VkCommandBuffer cmd, const vk_dlss_image* color, const vk_dlss_image* depth,
                       const vk_dlss_image* mv, const vk_dlss_image* react, const vk_dlss_image* exposure,
                       const vk_dlss_image* out,
                       float jx, float jy, int reset, float frame_ms, float cam_near, float cam_far, float fov_y);
void vk_ffxup_shutdown(void);
/* [drs] the largest render size of the session: the context is made for it, smaller inputs cost nothing */
void vk_ffxup_set_max(uint32_t w, uint32_t h);

#ifdef __cplusplus
}
#endif
#endif
