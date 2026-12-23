/* [up] NVIDIA DLSS through NGX on Vulkan (vk_dlss.cpp): the C side. Without NVIDIA's SDK
 * in deps/dlss the functions are stubs that do nothing (vk_dlss_wanted() is then 0). */
#ifndef PS3RECOMP_VK_DLSS_H
#define PS3RECOMP_VK_DLSS_H
#include <vulkan/vulkan.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    VkImage image;
    VkImageView view;
    VkFormat format;
    VkImageAspectFlags aspect;          /* the view's (depth: DEPTH) */
    VkImageAspectFlags layout_aspect;   /* the layout change's (a depth-stencil image: DEPTH | STENCIL) */
    unsigned w, h;
} vk_dlss_image;

/* [drs] the ladder's render sizes: a feature for each, made together (n = 0: the input's size alone) */
void vk_dlss_set_steps(int n, const uint32_t* w, const uint32_t* h);
int  vk_dlss_active(void);                                   /* [live] DLSS chosen now and NGX ready */
int  vk_dlss_ready(void);                                    /* NGX ready (DLSS can run on this GPU), chosen or not */
int  vk_dlss_wanted(void);                                   /* PS3RECOMP_UP_DLSS=1 and built with the SDK */
int  vk_dlss_instance_exts(const char** out, int max);      /* before vkCreateInstance: NGX's extensions */
int  vk_dlss_device_exts(VkInstance inst, VkPhysicalDevice phys, const char** out, int max);   /* before vkCreateDevice */
int  vk_dlss_init(VkInstance inst, VkPhysicalDevice phys, VkDevice dev,
                  PFN_vkGetInstanceProcAddr gipa, PFN_vkGetDeviceProcAddr gdpa);               /* after it: 1 = DLSS ready */
/* One frame: colour/depth/vectors/mask (mask may be NULL) at the render size, out (a storage image,
 * GENERAL) at the display size; jitter in render pixels; 1 when DLSS wrote out. */
int  vk_dlss_evaluate(VkCommandBuffer cmd, PFN_vkCmdPipelineBarrier bar,
                      const vk_dlss_image* color, const vk_dlss_image* depth, const vk_dlss_image* mv,
                      const vk_dlss_image* mask, const vk_dlss_image* out,
                      float jx, float jy, int reset, float frame_ms);
void vk_dlss_shutdown(void);
int  vk_dlss_state(void);   /* 0 not built (no SDK), 1 not chosen, 2 running, 3 chosen but unavailable */

#ifdef __cplusplus
}
#endif
#endif
