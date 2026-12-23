/*
 * (2026-12-23) A resolution change in the F2 menu with too little video memory: the targets that do not fit must not stay at the
 * old size beside the others (the G-buffer's planes are drawn as one size): the whole picture goes back to the size before.
 * No GPU: the few Vulkan calls are the test's own, with a video memory of its own. Built and run by test_vk_live_oom_win.py.
 * Exit 0 = ok.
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

extern float g_t_scale; extern int (*g_t_set_named)(const char*, const char*);
static int set_named(const char* n, const char* v) { if (!strcmp(n, "PS3RECOMP_RENDER_SCALE")) g_t_scale = (float)atof(v); return 0; }

static int t_bad; static uintptr_t t_next = 0x5000;
#define CHECK(c, ...) do { if (!(c)) { t_bad++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
/* the card: an image is 4 bytes a pixel, a memory block's handle its place in t_mem */
static VkDeviceSize t_room, t_used, t_size[1u << 16], t_mem[1u << 16]; static u32 t_nmem = 1, t_refused;
static VkResult VKAPI_PTR t_image(VkDevice d, const VkImageCreateInfo* i, const VkAllocationCallbacks* a, VkImage* o)
{ (void)d; (void)a; *o = (VkImage)++t_next; t_size[(uintptr_t)*o & 0xFFFFu] = (VkDeviceSize)i->extent.width * i->extent.height * 4u; return VK_SUCCESS; }
static void VKAPI_PTR t_req(VkDevice d, VkImage i, VkMemoryRequirements* r) { (void)d; r->size = t_size[(uintptr_t)i & 0xFFFFu]; r->alignment = 256; r->memoryTypeBits = 1; }
static void VKAPI_PTR t_breq(VkDevice d, VkBuffer b, VkMemoryRequirements* r) { (void)d; (void)b; r->size = 256; r->alignment = 256; r->memoryTypeBits = 2; }
static VkResult VKAPI_PTR t_alloc(VkDevice d, const VkMemoryAllocateInfo* i, const VkAllocationCallbacks* a, VkDeviceMemory* o)
{
    (void)d; (void)a;
    if (i->memoryTypeIndex == 0 && t_used + i->allocationSize > t_room) { t_refused++; *o = VK_NULL_HANDLE; return VK_ERROR_OUT_OF_DEVICE_MEMORY; }
    const u32 k = t_nmem++; t_mem[k] = i->memoryTypeIndex == 0 ? i->allocationSize : 0; t_used += t_mem[k]; *o = (VkDeviceMemory)(uintptr_t)k; return VK_SUCCESS;
}
static void VKAPI_PTR t_free(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks* a) { (void)d; (void)a; if (m) { t_used -= t_mem[(uintptr_t)m]; t_mem[(uintptr_t)m] = 0; } }
static VkResult VKAPI_PTR t_map(VkDevice d, VkDeviceMemory m, VkDeviceSize o, VkDeviceSize s, VkMemoryMapFlags f, void** p) { static u8 b[1u << 12]; (void)d; (void)m; (void)o; (void)s; (void)f; *p = b; return VK_SUCCESS; }
static void VKAPI_PTR t_unmap(VkDevice d, VkDeviceMemory m) { (void)d; (void)m; }
static VkResult VKAPI_PTR t_buffer(VkDevice d, const VkBufferCreateInfo* i, const VkAllocationCallbacks* a, VkBuffer* o) { (void)d; (void)i; (void)a; *o = (VkBuffer)++t_next; return VK_SUCCESS; }
static void VKAPI_PTR t_dbuffer(VkDevice d, VkBuffer b, const VkAllocationCallbacks* a) { (void)d; (void)b; (void)a; }
static VkResult VKAPI_PTR t_bbind(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize o) { (void)d; (void)b; (void)m; (void)o; return VK_SUCCESS; }
static VkResult VKAPI_PTR t_bind(VkDevice d, VkImage i, VkDeviceMemory m, VkDeviceSize o) { (void)d; (void)i; (void)m; (void)o; return VK_SUCCESS; }
static VkResult VKAPI_PTR t_view(VkDevice d, const VkImageViewCreateInfo* i, const VkAllocationCallbacks* a, VkImageView* o) { (void)d; (void)i; (void)a; *o = (VkImageView)++t_next; return VK_SUCCESS; }
static void VKAPI_PTR t_dview(VkDevice d, VkImageView v, const VkAllocationCallbacks* a) { (void)d; (void)v; (void)a; }
static void VKAPI_PTR t_dimage(VkDevice d, VkImage v, const VkAllocationCallbacks* a) { (void)d; (void)v; (void)a; }
static VkResult VKAPI_PTR t_idle(VkDevice d) { (void)d; return VK_SUCCESS; }
static void VKAPI_PTR t_props(VkPhysicalDevice p, VkPhysicalDeviceProperties* o) { (void)p; memset(o, 0, sizeof *o); }
static void VKAPI_PTR t_fprops(VkPhysicalDevice p, VkFormat f, VkFormatProperties* o) { (void)p; (void)f; o->optimalTilingFeatures = o->linearTilingFeatures = o->bufferFeatures = ~0u; }
static VkResult VKAPI_PTR t_reset(VkCommandBuffer c, VkCommandBufferResetFlags f) { (void)c; (void)f; return VK_SUCCESS; }
static VkResult VKAPI_PTR t_begin(VkCommandBuffer c, const VkCommandBufferBeginInfo* i) { (void)c; (void)i; return VK_SUCCESS; }
static VkResult VKAPI_PTR t_endcb(VkCommandBuffer c) { (void)c; return VK_SUCCESS; }
static VkResult VKAPI_PTR t_submit(VkQueue q, uint32_t n, const VkSubmitInfo* i, VkFence f) { (void)q; (void)n; (void)i; (void)f; return VK_SUCCESS; }
static VkResult VKAPI_PTR t_rfence(VkDevice d, uint32_t n, const VkFence* f) { (void)d; (void)n; (void)f; return VK_SUCCESS; }
static VkResult VKAPI_PTR t_wfence(VkDevice d, uint32_t n, const VkFence* f, VkBool32 a, uint64_t t) { (void)d; (void)n; (void)f; (void)a; (void)t; return VK_SUCCESS; }
static void VKAPI_PTR t_barrier(VkCommandBuffer c, VkPipelineStageFlags a, VkPipelineStageFlags b, VkDependencyFlags f, uint32_t n, const VkMemoryBarrier* m, uint32_t bn, const VkBufferMemoryBarrier* bm, uint32_t in, const VkImageMemoryBarrier* im)
{ (void)c; (void)a; (void)b; (void)f; (void)n; (void)m; (void)bn; (void)bm; (void)in; (void)im; }
static void VKAPI_PTR t_clear(VkCommandBuffer c, VkImage i, VkImageLayout l, const VkClearColorValue* v, uint32_t n, const VkImageSubresourceRange* r) { (void)c; (void)i; (void)l; (void)v; (void)n; (void)r; }
static void VKAPI_PTR t_clearz(VkCommandBuffer c, VkImage i, VkImageLayout l, const VkClearDepthStencilValue* v, uint32_t n, const VkImageSubresourceRange* r) { (void)c; (void)i; (void)l; (void)v; (void)n; (void)r; }
static void VKAPI_PTR t_blit(VkCommandBuffer c, VkImage a, VkImageLayout al, VkImage b, VkImageLayout bl, uint32_t n, const VkImageBlit* r, VkFilter f) { (void)c; (void)a; (void)al; (void)b; (void)bl; (void)n; (void)r; (void)f; }

/* the menu's change, taken at the frame boundary; the size every target has then, 0 = not all the same */
static u32 change(float scale)
{
    g_t_scale = scale; s_live_req = 1;
    vk_live_tick();
    for (u32 i = 2; i <= 6; i++) if (s_eobj[i].w != s_eobj[1].w || s_eobj[i].h != s_eobj[1].h || !s_eobj[i].im.img || !s_eobj[i].im.view) return 0;
    return s_eobj[1].w;
}

int main(void)
{
    pvkGetPhysicalDeviceProperties = t_props; pvkGetPhysicalDeviceFormatProperties = t_fprops;
    pvkCreateImage = t_image; pvkGetImageMemoryRequirements = t_req; pvkAllocateMemory = t_alloc; pvkBindImageMemory = t_bind; pvkFreeMemory = t_free;
    pvkCreateBuffer = t_buffer; pvkDestroyBuffer = t_dbuffer; pvkGetBufferMemoryRequirements = t_breq; pvkBindBufferMemory = t_bbind; pvkMapMemory = t_map; pvkUnmapMemory = t_unmap;
    pvkCreateImageView = t_view; pvkDestroyImageView = t_dview; pvkDestroyImage = t_dimage; pvkDeviceWaitIdle = t_idle;
    pvkResetCommandBuffer = t_reset; pvkBeginCommandBuffer = t_begin; pvkEndCommandBuffer = t_endcb; pvkQueueSubmit = t_submit; pvkResetFences = t_rfence; pvkWaitForFences = t_wfence;
    pvkCmdPipelineBarrier = t_barrier; pvkCmdClearColorImage = t_clear; pvkCmdClearDepthStencilImage = t_clearz; pvkCmdBlitImage = t_blit;
    g_t_set_named = set_named;
    s_vk.device = (VkDevice)(uintptr_t)16; s_vk.cmd = (VkCommandBuffer)(uintptr_t)17; s_vk.width = 1280; s_vk.height = 720; s_vk.eng_active = 1;
    s_vk.depth_format = VK_FORMAT_D32_SFLOAT_S8_UINT;
    s_vk.memprops.memoryTypeCount = 2; s_vk.memprops.memoryHeapCount = 2; s_vk.memprops.memoryTypes[1].heapIndex = 1;
    s_vk.memprops.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    s_vk.memprops.memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    s_batch.on = 0; s_live_on = 1; s_ms.n = 1; s_ropt.init = 1;
    s_res.on = 1; s_res.q = 18; s_res.s = s_res.sx = 1.5f; s_res.xn = 18; s_res.xd = 12; s_res.gw = 1280; s_res.gh = 720;
    t_room = 1ull << 40;
    /* the scene: four planes, a copy, a depth target, at 1080p */
    for (u32 i = 1; i <= 6; i++) {
        vk_eng_obj* o = &s_eobj[i];
        o->kind = i == 6 ? VK_ENG_DEPTH : VK_ENG_COLOR; o->scaled = 1; o->gw = 1280; o->gh = 720; o->w = 1920; o->h = 1080;
        o->fmt = i == 6 ? s_vk.depth_format : VK_FORMAT_R8G8B8A8_UNORM;
        CHECK(!vk_create_image(&o->im, o->fmt, 1920, 1080, VK_IMAGE_USAGE_SAMPLED_BIT, i == 6 ? VK_DS_ASPECT : VK_IMAGE_ASPECT_COLOR_BIT), "target %u", i);
    }
    u32 w = change(3.0f);
    CHECK(w == 3840 && s_res.q == 36, "with room 1080p -> 4K gave %u", w);
    w = change(1.5f);
    CHECK(w == 1920 && s_res.q == 18, "with room 4K -> 1080p gave %u", w);
    /* the card is nearly full: two 4K targets fit beside what is there (and none of the first change's wait for another use) */
    while (s_imgpool_n) vk_destroy_image_real(&s_imgpool[--s_imgpool_n]);
    t_room = t_used + 2ull * 3840u * 2160u * 4u + 4096u;
    w = change(3.0f);
    CHECK(t_refused > 0, "nothing was refused: the test tests nothing");
    CHECK(w == 1920 && s_res.q == 18, "1080p -> 4K without room gave %u (0 = mixed sizes), scale %u/12", w, s_res.q);
    CHECK(!s_live_nfail, "%u targets missing", s_live_nfail);
    /* room again: the same change goes through */
    t_room = 1ull << 40; w = change(3.0f);
    CHECK(w == 3840, "with room again it gave %u", w);
    printf("%s\n", t_bad ? "FAILED" : "ok");
    fflush(stdout);
    _exit(t_bad ? 1 : 0);
}
