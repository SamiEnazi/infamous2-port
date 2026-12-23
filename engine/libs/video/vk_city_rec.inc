/* vk_city_rec.inc -- the static city's commands on the way to the recording worker (PS3_PC_CITY; included by
 * rsx_vulkan_backend.c).
 *
 * With threaded recording (vk_threaded_rec.h, the default) the frame's command buffer belongs to its worker: a vkCmd* goes
 * into the worker's ring, in order. The city uses five the ring has no record of. Calling them here would mean waiting until
 * the worker has caught up, at every mark, several times a frame; instead each is a small call the worker makes itself.
 * Without the worker, or on it, they go straight to the driver. */
static struct {
    PFN_vkCmdCopyBuffer copy; PFN_vkCmdUpdateBuffer update; PFN_vkCmdFillBuffer fill; PFN_vkCmdDispatch dispatch;
    PFN_vkCmdDrawIndexedIndirect dii; PFN_vkCmdDrawIndexedIndirectCountKHR diic;
} s_cr;
typedef struct { VkCommandBuffer cb; VkBuffer a, b; VkDeviceSize o, n; u32 x, y, z, w; } cr_args;       /* what follows it: regions, bytes */
#ifdef TQ_RING_BYTES
static cr_args* cr_rec(void (*run)(const u8*), VkCommandBuffer cb, u32 more)        /* NULL = record it here and now */
{
    if (!s_tq.on) return NULL;
    tq_bcall* r = (tq_bcall*)(void*)tq_alloc(TQ_BCALL, (u32)(sizeof(tq_bcall) + sizeof(cr_args)) + more, VK_NULL_HANDLE);
    if (!r) return NULL;
    r->run = run;
    cr_args* a = (cr_args*)(void*)(r + 1);
    memset(a, 0, sizeof *a); a->cb = cb;
    return a;
}
static void cr_send(cr_args* a) { tq_commit((const u8*)a - sizeof(tq_bcall)); }
#else
static cr_args* cr_rec(void (*run)(const u8*), VkCommandBuffer cb, u32 more) { (void)run; (void)cb; (void)more; return NULL; }
static void cr_send(cr_args* a) { (void)a; }
#endif
#define CR_A const cr_args* a = (const cr_args*)(const void*)p
static void cr_x_copy(const u8* p)     { CR_A; s_cr.copy(a->cb, a->a, a->b, a->x, (const VkBufferCopy*)(const void*)(a + 1)); }
static void cr_x_update(const u8* p)   { CR_A; s_cr.update(a->cb, a->a, a->o, a->n, a + 1); }
static void cr_x_fill(const u8* p)     { CR_A; s_cr.fill(a->cb, a->a, a->o, a->n, a->x); }
static void cr_x_dispatch(const u8* p) { CR_A; s_cr.dispatch(a->cb, a->x, a->y, a->z); }
static void cr_x_dii(const u8* p)      { CR_A; s_cr.dii(a->cb, a->a, a->o, a->x, a->y); }
static void cr_x_diic(const u8* p)     { CR_A; s_cr.diic(a->cb, a->a, a->o, a->b, a->n, a->x, a->y); }

static VKAPI_ATTR void VKAPI_CALL cr_copy(VkCommandBuffer cb, VkBuffer s, VkBuffer d, uint32_t n, const VkBufferCopy* r)
{
    cr_args* a = cr_rec(cr_x_copy, cb, n * (u32)sizeof *r);
    if (!a) { s_cr.copy(cb, s, d, n, r); return; }
    a->a = s; a->b = d; a->x = n; memcpy(a + 1, r, n * sizeof *r); cr_send(a);
}
static VKAPI_ATTR void VKAPI_CALL cr_update(VkCommandBuffer cb, VkBuffer d, VkDeviceSize o, VkDeviceSize n, const void* src)      /* n <= 65536 */
{
    cr_args* a = cr_rec(cr_x_update, cb, (u32)n);
    if (!a) { s_cr.update(cb, d, o, n, src); return; }
    a->a = d; a->o = o; a->n = n; memcpy(a + 1, src, (size_t)n); cr_send(a);
}
static VKAPI_ATTR void VKAPI_CALL cr_fill(VkCommandBuffer cb, VkBuffer d, VkDeviceSize o, VkDeviceSize n, uint32_t v)
{
    cr_args* a = cr_rec(cr_x_fill, cb, 0);
    if (!a) { s_cr.fill(cb, d, o, n, v); return; }
    a->a = d; a->o = o; a->n = n; a->x = v; cr_send(a);
}
static VKAPI_ATTR void VKAPI_CALL cr_dispatch(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z)
{
    cr_args* a = cr_rec(cr_x_dispatch, cb, 0);
    if (!a) { s_cr.dispatch(cb, x, y, z); return; }
    a->x = x; a->y = y; a->z = z; cr_send(a);
}
static VKAPI_ATTR void VKAPI_CALL cr_dii(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t stride)
{
    cr_args* a = cr_rec(cr_x_dii, cb, 0);
    if (!a) { s_cr.dii(cb, b, o, n, stride); return; }
    a->a = b; a->o = o; a->x = n; a->y = stride; cr_send(a);
}
static VKAPI_ATTR void VKAPI_CALL cr_diic(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkBuffer c, VkDeviceSize co, uint32_t max, uint32_t stride)
{
    cr_args* a = cr_rec(cr_x_diic, cb, 0);
    if (!a) { s_cr.diic(cb, b, o, c, co, max, stride); return; }
    a->a = b; a->o = o; a->b = c; a->n = co; a->x = max; a->y = stride; cr_send(a);
}
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_vram_gdpa(VkDevice d, const char* name);      /* vk_vram.inc */
/* the entry points the city records with (pc_city_cull.c, pc_city_vk.inc); everything else is the driver's */
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_city_gdpa(VkDevice d, const char* name)
{
    if (!strncmp(name, "vkCmd", 5) || !strcmp(name, "vkUpdateDescriptorSets") || !strcmp(name, "vkDestroyBuffer") || !strcmp(name, "vkFreeMemory")) {
#define CR_OWN(n, field, fn) if (!strcmp(name, #n)) { if (!s_cr.field) s_cr.field = (PFN_##n)pvkGetDeviceProcAddr(d, #n); return s_cr.field ? (PFN_vkVoidFunction)fn : NULL; }
        CR_OWN(vkCmdCopyBuffer, copy, cr_copy) CR_OWN(vkCmdUpdateBuffer, update, cr_update) CR_OWN(vkCmdFillBuffer, fill, cr_fill)
        CR_OWN(vkCmdDispatch, dispatch, cr_dispatch) CR_OWN(vkCmdDrawIndexedIndirect, dii, cr_dii)
        CR_OWN(vkCmdDrawIndexedIndirectCountKHR, diic, cr_diic)
#undef CR_OWN
#define CR_RING(n) if (!strcmp(name, #n)) return (PFN_vkVoidFunction)p##n;          /* (the ring's own thunks, or the driver's) */
        CR_RING(vkCmdBindPipeline) CR_RING(vkCmdBindDescriptorSets) CR_RING(vkCmdPushConstants) CR_RING(vkCmdPipelineBarrier)
        CR_RING(vkCmdDrawIndexed) CR_RING(vkCmdSetStencilReference) CR_RING(vkCmdSetDepthBias) CR_RING(vkUpdateDescriptorSets)
        CR_RING(vkDestroyBuffer)
#undef CR_RING
        if (!strncmp(name, "vkCmd", 5)) return NULL;    /* one more command: it needs a record here */
    }
    return vk_vram_gdpa(d, name);
}
