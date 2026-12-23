/*
 * (2026-12-23) A swapchain the driver cannot make while the game runs (video memory full, another program full screen):
 * the window stays, the picture comes back as soon as one can be made. No GPU, no window: the few Vulkan calls are the
 * test's own. Built and run by test_vk_swapchain_win.py. Exit 0 = ok.
 */
#define PC_TEST_REAL_BACKEND
#include "../rsx_vulkan_backend.c"
#include "ps3emu/pc_skin.h"

u8* vm_base;
u32 ppu_vm_size;
volatile u32 g_gcm_xlate_gen = 1;
u32 cellGcmResolveLocated(int local, u32 offset) { (void)local; (void)offset; return 0; }
u32 cellGcmResolveIO(u32 offset) { (void)offset; return 0; }
u64 g_po_test_fp, g_po_test_vp; int g_po_test_mode = -1, g_po_test_cls = -1;
uint32_t pc_skin_pool_bytes(void) { return 0; }
void pc_skin_pool(void* mapped, uint32_t first_row, uint32_t bytes) { (void)mapped; (void)first_row; (void)bytes; }
void pc_skin_frame_done(void) { }
int pc_skin_on(void) { return 0; }

static VkResult t_answer; static u32 t_w, t_h; static int t_made, t_live, t_sem, t_bad;
#define CHECK(c, ...) do { if (!(c)) { t_bad++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static VkResult VKAPI_PTR t_idle(VkDevice d) { (void)d; return VK_SUCCESS; }
static VkResult VKAPI_PTR t_caps(VkPhysicalDevice p, VkSurfaceKHR s, VkSurfaceCapabilitiesKHR* c)
{
    (void)p; (void)s; memset(c, 0, sizeof *c);
    c->minImageCount = 2; c->currentExtent.width = t_w; c->currentExtent.height = t_h;
    c->supportedUsageFlags = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    c->supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    return VK_SUCCESS;
}
static VkResult VKAPI_PTR t_formats(VkPhysicalDevice p, VkSurfaceKHR s, uint32_t* n, VkSurfaceFormatKHR* f)
{
    (void)p; (void)s; *n = 1;
    if (f) { f->format = VK_FORMAT_B8G8R8A8_UNORM; f->colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR; }
    return VK_SUCCESS;
}
static void VKAPI_PTR t_fp(VkPhysicalDevice p, VkFormat f, VkFormatProperties* o) { (void)p; (void)f; memset(o, 0, sizeof *o); o->optimalTilingFeatures = VK_FORMAT_FEATURE_BLIT_DST_BIT; }
static VkResult VKAPI_PTR t_make(VkDevice d, const VkSwapchainCreateInfoKHR* i, const VkAllocationCallbacks* a, VkSwapchainKHR* o)
{
    (void)d; (void)i; (void)a;
    if (t_answer != VK_SUCCESS) return t_answer;
    *o = (VkSwapchainKHR)(uintptr_t)(0x1000 + ++t_made); t_live++;
    return VK_SUCCESS;
}
static void VKAPI_PTR t_drop(VkDevice d, VkSwapchainKHR s, const VkAllocationCallbacks* a) { (void)d; (void)a; if (s) t_live--; }
static VkResult VKAPI_PTR t_images(VkDevice d, VkSwapchainKHR s, uint32_t* n, VkImage* o)
{
    (void)d; (void)s; *n = 3;
    for (u32 k = 0; o && k < 3u; k++) o[k] = (VkImage)(uintptr_t)(0x2000 + k);
    return VK_SUCCESS;
}
static VkResult VKAPI_PTR t_sem_make(VkDevice d, const VkSemaphoreCreateInfo* i, const VkAllocationCallbacks* a, VkSemaphore* o) { (void)d; (void)i; (void)a; *o = (VkSemaphore)(uintptr_t)(0x3000 + ++t_sem); return VK_SUCCESS; }
static void VKAPI_PTR t_sem_drop(VkDevice d, VkSemaphore s, const VkAllocationCallbacks* a) { (void)d; (void)s; (void)a; }

static int frames_until_shown(int most) { for (int i = 1; i <= most; i++) if (vk_window_ready()) return i; return 0; }

int main(void)
{
    pvkDeviceWaitIdle = t_idle;
    pvkGetPhysicalDeviceSurfaceCapabilitiesKHR = t_caps;
    pvkGetPhysicalDeviceSurfaceFormatsKHR = t_formats;
    pvkGetPhysicalDeviceFormatProperties = t_fp;
    pvkGetPhysicalDeviceSurfacePresentModesKHR = NULL;
    pvkCreateSwapchainKHR = t_make; pvkDestroySwapchainKHR = t_drop; pvkGetSwapchainImagesKHR = t_images;
    pvkCreateSemaphore = t_sem_make; pvkDestroySemaphore = t_sem_drop;
    s_vk.device = (VkDevice)(uintptr_t)16; s_vk.windowed = 1; s_vk.sem_acquire = (VkSemaphore)(uintptr_t)7;
    t_w = 640; t_h = 360;
    CHECK(vk_create_swapchain() == 0 && vk_window_ready(), "the first swapchain");
    /* the window is resized, the driver has no memory for the new images; some seconds later it has */
    t_answer = VK_ERROR_OUT_OF_DEVICE_MEMORY; t_w = 1920; t_h = 1080;
    vk_swapchain_lost();
    CHECK(s_vk.windowed, "the window was given up at the first failure");
    CHECK(s_vk.sem_acquire, "the acquire semaphore was destroyed under the frame being recorded");
    CHECK(!s_vk.swapchain && !vk_window_ready(), "nothing to show in, but it says it is ready");
    CHECK(!frames_until_shown(2000), "shown without a swapchain");
    CHECK(s_vk.windowed, "the window was given up later");
    t_answer = VK_SUCCESS;
    { const int f = frames_until_shown(400); CHECK(f > 0, "the picture never came back"); if (f) printf("back after %d frames\n", f); }
    CHECK(s_vk.swapchain && s_vk.sc_extent.width == 1920u && t_live == 1, "extent %u, %d swapchains live", s_vk.sc_extent.width, t_live);
    /* minimized and back, and a failure while it comes back */
    t_w = t_h = 0; vk_swapchain_lost();
    CHECK(s_vk.windowed && !vk_window_ready() && !frames_until_shown(100), "minimized");
    t_w = 800; t_h = 600; t_answer = VK_ERROR_INITIALIZATION_FAILED;
    CHECK(!frames_until_shown(100) && s_vk.windowed, "a failure on the way back");
    t_answer = VK_SUCCESS;
    CHECK(frames_until_shown(100) && s_vk.sc_extent.width == 800u && t_live == 1, "back from minimized");
    /* a driver that says "suboptimal" at every present: one new swapchain, not one per frame; a real resize is followed */
    { const int m = t_made; for (int i = 0; i < 1000; i++) vk_swapchain_suboptimal();
      CHECK(t_made == m + 1, "suboptimal 1000 times: %d swapchains made", t_made - m);
      t_w = 1280; t_h = 720; for (int i = 0; i < 60; i++) vk_swapchain_suboptimal();
      CHECK(t_made == m + 2 && s_vk.sc_extent.width == 1280u && t_live == 1, "resize while suboptimal: %d made, width %u", t_made - m, s_vk.sc_extent.width); }
    printf("%s\n", t_bad ? "FAILED" : "ok");
    fflush(stdout);
    _exit(t_bad ? 1 : 0);
}
