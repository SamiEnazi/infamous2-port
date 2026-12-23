/*
 * (2026-12-23) Draws as data (vk_draws.inc) stay inside the pass: the first material of a session that reads a cube with
 * none bound has the stand-in cube made while its slots are looked up, and that clear ends the open pass. No GPU: the few
 * Vulkan calls are the test's own. Built and run by test_vk_draws_pass_win.py. Exit 0 = ok.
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


static int t_pass, t_draws, t_outside, t_clears, t_bad; static uintptr_t t_next = 0x5000;
#define CHECK(c, ...) do { if (!(c)) { t_bad++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static VkResult VKAPI_PTR t_image(VkDevice d, const VkImageCreateInfo* i, const VkAllocationCallbacks* a, VkImage* o) { (void)d; (void)i; (void)a; *o = (VkImage)++t_next; return VK_SUCCESS; }
static void VKAPI_PTR t_req(VkDevice d, VkImage i, VkMemoryRequirements* r) { (void)d; (void)i; r->size = 256; r->alignment = 256; r->memoryTypeBits = 1; }
static VkResult VKAPI_PTR t_alloc(VkDevice d, const VkMemoryAllocateInfo* i, const VkAllocationCallbacks* a, VkDeviceMemory* o) { (void)d; (void)i; (void)a; *o = (VkDeviceMemory)++t_next; return VK_SUCCESS; }
static VkResult VKAPI_PTR t_bind(VkDevice d, VkImage i, VkDeviceMemory m, VkDeviceSize o) { (void)d; (void)i; (void)m; (void)o; return VK_SUCCESS; }
static VkResult VKAPI_PTR t_view(VkDevice d, const VkImageViewCreateInfo* i, const VkAllocationCallbacks* a, VkImageView* o) { (void)d; (void)i; (void)a; *o = (VkImageView)++t_next; return VK_SUCCESS; }
static VkResult VKAPI_PTR t_sampler(VkDevice d, const VkSamplerCreateInfo* i, const VkAllocationCallbacks* a, VkSampler* o) { (void)d; (void)i; (void)a; *o = (VkSampler)++t_next; return VK_SUCCESS; }
static void VKAPI_PTR t_props(VkPhysicalDevice p, VkPhysicalDeviceProperties* o) { (void)p; memset(o, 0, sizeof *o); o->limits.maxSamplerLodBias = 4.0f; o->limits.maxSamplerAnisotropy = 1.0f; }
static void VKAPI_PTR t_sets(VkDevice d, uint32_t n, const VkWriteDescriptorSet* w, uint32_t c, const VkCopyDescriptorSet* p) { (void)d; (void)n; (void)w; (void)c; (void)p; }
static void VKAPI_PTR t_barrier(VkCommandBuffer c, VkPipelineStageFlags a, VkPipelineStageFlags b, VkDependencyFlags f, uint32_t n, const VkMemoryBarrier* m, uint32_t bn, const VkBufferMemoryBarrier* bm, uint32_t in, const VkImageMemoryBarrier* im)
{ (void)c; (void)a; (void)b; (void)f; (void)n; (void)m; (void)bn; (void)bm; (void)in; (void)im; }
static void VKAPI_PTR t_clear(VkCommandBuffer c, VkImage i, VkImageLayout l, const VkClearColorValue* v, uint32_t n, const VkImageSubresourceRange* r)
{ (void)c; (void)i; (void)l; (void)v; (void)n; (void)r; t_clears++; CHECK(!t_pass, "a clear inside the pass"); }
static void VKAPI_PTR t_end(VkCommandBuffer c) { (void)c; t_pass = 0; }
static void VKAPI_PTR t_bpipe(VkCommandBuffer c, VkPipelineBindPoint p, VkPipeline q) { (void)c; (void)p; (void)q; }
static void VKAPI_PTR t_bset(VkCommandBuffer c, VkPipelineBindPoint p, VkPipelineLayout l, uint32_t f, uint32_t n, const VkDescriptorSet* s, uint32_t dn, const uint32_t* d) { (void)c; (void)p; (void)l; (void)f; (void)n; (void)s; (void)dn; (void)d; }
static void VKAPI_PTR t_bvb(VkCommandBuffer c, uint32_t f, uint32_t n, const VkBuffer* b, const VkDeviceSize* o) { (void)c; (void)f; (void)n; (void)b; (void)o; }
static void VKAPI_PTR t_bib(VkCommandBuffer c, VkBuffer b, VkDeviceSize o, VkIndexType t) { (void)c; (void)b; (void)o; (void)t; }
static void VKAPI_PTR t_diic(VkCommandBuffer c, VkBuffer b, VkDeviceSize o, VkBuffer cb, VkDeviceSize co, uint32_t m, uint32_t s)
{ (void)c; (void)b; (void)o; (void)cb; (void)co; (void)m; (void)s; t_draws++; if (!t_pass) t_outside++; }

/* a pass open with one colour target, and a draw the whole way behind us (its state held) */
static void open_pass(void)
{
    t_pass = 1; s_batch.recording = 1; s_batch.rp_open = 1;
    s_ecs.valid = 1; s_fdt.valid = 1; s_fdt.vidx = 0;
    vk_dr_note(); s_fdt.valid = 0;
}

int main(void)
{
    static u8 arena[1u << 20]; static float pool[16][4], hi[4][4]; float tail[8] = { 1, 1, 1 };
    pvkGetPhysicalDeviceProperties = t_props;
    pvkCreateImage = t_image; pvkGetImageMemoryRequirements = t_req; pvkAllocateMemory = t_alloc; pvkBindImageMemory = t_bind;
    pvkCreateImageView = t_view; pvkCreateSampler = t_sampler; pvkUpdateDescriptorSets = t_sets; pvkCmdPipelineBarrier = t_barrier;
    pvkCmdClearColorImage = t_clear; pvkCmdEndRenderPass = t_end; pvkCmdBindPipeline = t_bpipe; pvkCmdBindDescriptorSets = t_bset;
    pvkCmdBindVertexBuffers = t_bvb; pvkCmdBindIndexBuffer = t_bib; s_vk_diic = t_diic;
    s_vk.device = (VkDevice)(uintptr_t)16; s_vk.cmd = (VkCommandBuffer)(uintptr_t)17;
    s_vk.memprops.memoryTypeCount = 1; s_vk.memprops.memoryHeapCount = 1; s_vk.memprops.memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    s_vk.dummy.view = (VkImageView)(uintptr_t)18; s_vk.sampler = (VkSampler)(uintptr_t)19;
    g_vk_frame_serial = 100;
    s_batch.on = 1; s_batch.ualign = 256; s_batch.uarena.buf = (VkBuffer)(uintptr_t)20; s_batch.uarena.ptr = arena; s_batch.uarena.size = sizeof arena;
    s_batch.shadow = (u8*)calloc(1, 1u << 16);
    s_dmg.max_range = 1u << 30; s_dmg.ready = 1; for (u32 i = 0; i < VK_DMG_SETS; i++) s_dmg.set[i] = (VkDescriptorSet)(uintptr_t)(0x100 + i);
    s_bl.ready = 1; s_bl.nt = 256; s_bl.ns = 64; s_bl.set = (VkDescriptorSet)(uintptr_t)21; s_bl.pl = (VkPipelineLayout)(uintptr_t)22;
    s_fdb.on = 1; s_fdt.set = (VkDescriptorSet)(uintptr_t)23; s_fdt.dset_gen = s_dset_gen;
    s_vb.ent = (vk_vb_ent*)calloc(VK_VB_HANDLES, sizeof *s_vb.ent); s_vb.chunk[0].buf = (VkBuffer)(uintptr_t)24;
    s_vb.ent[1].live = 1; s_vb.ent[1].cls = 40; s_vb.ent[2].live = 1; s_vb.ent[2].cls = 40; s_vb.ent[2].off = 1u << 20;
    vk_eng_pipe* const P = &s_epipe[0];
    P->used = 1; P->stride = 32; P->rt_count = 1; P->dm_bl = 1; P->variant_dm[RSX_TOPOLOGY_TRIANGLES - 1u][0] = (VkPipeline)(uintptr_t)25;
    s_e2.pipeline = 1; s_e2.ps_bytes = 64; s_e2.vs_bytes = 514u * 16u; s_e2.ps_ver = 1;
    s_eng_bound.nrt = 1; s_eng_bound.rt[0] = 5; s_eng_bound.depth = 6;
    const rsx_be_batch_cmd c = { 1, 24, 32, 2, 36, 0, 2 }; const u32 row[2] = { 0, 4 };
    const rsx_be_batch b = { .cmd = &c, .ncmd = 1, .pool = (const u8*)pool, .row = row, .first = 256, .count = 4, .hi = (const u8*)hi, .hi_first = 508, .hi_count = 4,
                             .tail = tail, .tail_bytes = 32, .total_bytes = 514u * 16u, .tex_sig = 7, .same_pipe = 1 };
    int why = 0;
    open_pass();
    CHECK(vk_dr_data(&b, 0, 0, &why) == 1 && t_draws == 1 && !t_outside, "a plain material: why %d, %d draws, stops %llu %llu %llu %llu %llu %llu", why, t_draws,
          s_vdr.n_stop[0], s_vdr.n_stop[1], s_vdr.n_stop[2], s_vdr.n_stop[3], s_vdr.n_stop[4], s_vdr.n_stop[5]);
    /* the same with a program that reads a cube in unit 3, where nothing is bound: the first of the session */
    P->cube_mask = 8u; s_dmg.r_open = 0; why = 0;
    const int r = vk_dr_data(&b, 0, 0, &why);
    CHECK(t_clears == 1, "the stand-in cube was not made (%d)", t_clears);
    CHECK(!t_outside, "%d draws recorded outside a pass", t_outside);
    CHECK(r == 0 && why == 2, "it must ask for a draw the whole way (it opens the pass): %d, why %d", r, why);
    /* that draw opened the pass again: now as data */
    open_pass();
    s_dmg.r_open = 0;
    CHECK(vk_dr_data(&b, 0, 0, &why) == 1 && t_draws >= 2 && !t_outside && t_clears == 1, "the draws after it: why %d, %d draws, %d outside", why, t_draws, t_outside);
    printf("%s\n", t_bad ? "FAILED" : "ok");
    fflush(stdout);
    _exit(t_bad ? 1 : 0);
}
