/* vk_crashinfo.inc -- what the graphics card was doing when its driver stopped (included by rsx_vulkan_backend.c before
 * vk_lost.inc). A lost device used to leave one line in the log, "device lost", and no way to tell which of our passes
 * did it on a card we do not have.
 *
 * PS3_VK_CRASHINFO (default 1; 0 = nothing of this is asked of the driver):
 *   1: VK_EXT_device_fault (every maker): the driver's own words and the addresses it faulted at;
 *      VK_NV_device_diagnostic_checkpoints (NVIDIA): a mark at each pass, compute dispatch, indirect draw and copy. After
 *      the loss the card says which mark it last began and last finished; the log prints the marks around them.
 *   2: for one run that is meant to be sent in: a mark at every pipeline too, and VK_EXT_device_address_binding_report:
 *      every address range given to or taken from a buffer or an image, so that a faulting address names its owner, even
 *      one that was freed before.
 * The marks are 32 bytes of our own memory each: the card stores only their address.
 *
 * The hooks sit in vkGetDeviceProcAddr (vk_ci_install, right after the device is made): every loader of the backend, the
 * recording worker's saved entry points and the city's own go through it. */
enum { CI_PASS = 1, CI_DISPATCH, CI_DRAWS, CI_COPY, CI_PIPE };
typedef struct { u32 seq; u16 kind, w, h, pad; u32 a, b; u64 obj; } vk_ci_rec;
typedef struct { u64 at, size, obj; u32 seq; u16 type, off; } vk_ci_bind;
typedef struct { u64 obj, size; u32 what, use; } vk_ci_made;           /* what: 0 a buffer, else an image's format + 1 */
#define CI_BINDS (1u << 17)
#define CI_MADE  (1u << 16)
static struct {
    int   mode, fault, nv, bind, ndev;
    u32   mask, on_bind, on_made;
    volatile u32 n, nbind, nmade;
    vk_ci_rec*  rec;
    vk_ci_bind* binds;
    vk_ci_made* made;
    struct { u64 obj; const char* name; } names[24];
    volatile u32 nnames;
    VkDebugUtilsMessengerEXT msg;
    VkPhysicalDeviceFaultFeaturesEXT ff;
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR pf;   /* PS3_VK_PIPESTATS' */
    VkPhysicalDeviceAddressBindingReportFeaturesEXT bf;
    PFN_vkGetDeviceProcAddr gdpa;
    PFN_vkCmdSetCheckpointNV cp;
    PFN_vkGetQueueCheckpointDataNV cpget;
    PFN_vkGetDeviceFaultInfoEXT fi;
    PFN_vkCmdBeginRenderPass brp; PFN_vkCmdDispatch disp; PFN_vkCmdDispatchIndirect dispi; PFN_vkCmdBindPipeline bp;
    PFN_vkCmdDrawIndexedIndirect dii; PFN_vkCmdDrawIndexedIndirectCountKHR diic;
    PFN_vkCmdCopyBuffer cb; PFN_vkCmdCopyImage ci; PFN_vkCmdCopyBufferToImage cbi; PFN_vkCmdCopyImageToBuffer cib;
    PFN_vkCreateBuffer mkb; PFN_vkCreateImage mki;
} s_ci;
static __thread u64 t_ci_comp;                    /* the compute pipeline bound last on this thread (they are few) */

static int vk_ci_mode(void)
{
    static int m = -1;
    if (m < 0) { const char* e = getenv("PS3_VK_CRASHINFO"); m = e && *e ? atoi(e) : 1; if (m < 0 || m > 2) m = 1; }
    return m;
}
/* a pipeline's name for the log */
static void vk_ci_name(u64 obj, const char* name)
{
    if (!s_ci.cp || !obj) return;
    const u32 k = __atomic_fetch_add(&s_ci.nnames, 1u, __ATOMIC_RELAXED);
    if (k < sizeof s_ci.names / sizeof s_ci.names[0]) { s_ci.names[k].name = name; __atomic_store_n(&s_ci.names[k].obj, obj, __ATOMIC_RELEASE); }
}
static void vk_ci_mark(VkCommandBuffer cb, u32 kind, u32 w, u32 h, u32 a, u32 b, u64 obj)
{
    const u32 n = __atomic_add_fetch(&s_ci.n, 1u, __ATOMIC_RELAXED);
    vk_ci_rec* const r = &s_ci.rec[n & s_ci.mask];
    *r = (vk_ci_rec){ n, (u16)kind, (u16)w, (u16)h, 0, a, b, obj };
    s_ci.cp(cb, r);
}
static VKAPI_ATTR void VKAPI_CALL vk_ci_brp(VkCommandBuffer cb, const VkRenderPassBeginInfo* i, VkSubpassContents c)
{ vk_ci_mark(cb, CI_PASS, i->renderArea.extent.width, i->renderArea.extent.height, i->clearValueCount, 0, (u64)i->framebuffer); s_ci.brp(cb, i, c); }
static VKAPI_ATTR void VKAPI_CALL vk_ci_disp(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z)
{ vk_ci_mark(cb, CI_DISPATCH, y, z, x, 0, t_ci_comp); s_ci.disp(cb, x, y, z); }
static VKAPI_ATTR void VKAPI_CALL vk_ci_dispi(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o)
{ vk_ci_mark(cb, CI_DISPATCH, 0, 0, 0, (u32)(o >> 2), t_ci_comp); s_ci.dispi(cb, b, o); }
static VKAPI_ATTR void VKAPI_CALL vk_ci_bp(VkCommandBuffer cb, VkPipelineBindPoint p, VkPipeline v)
{
    if (p == VK_PIPELINE_BIND_POINT_COMPUTE) t_ci_comp = (u64)v;
    else if (s_ci.mode == 2) vk_ci_mark(cb, CI_PIPE, 0, 0, 0, 0, (u64)v);
    s_ci.bp(cb, p, v);
}
static VKAPI_ATTR void VKAPI_CALL vk_ci_dii(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t s)
{ vk_ci_mark(cb, CI_DRAWS, 0, 0, n, (u32)(o >> 2), (u64)b); s_ci.dii(cb, b, o, n, s); }
static VKAPI_ATTR void VKAPI_CALL vk_ci_diic(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkBuffer cbuf, VkDeviceSize co, uint32_t n, uint32_t s)
{ vk_ci_mark(cb, CI_DRAWS, 1, 0, n, (u32)(o >> 2), (u64)b); s_ci.diic(cb, b, o, cbuf, co, n, s); }
static VKAPI_ATTR void VKAPI_CALL vk_ci_cb(VkCommandBuffer cb, VkBuffer s, VkBuffer d, uint32_t n, const VkBufferCopy* r)
{ vk_ci_mark(cb, CI_COPY, 0, 0, n, n ? (u32)r[0].size : 0u, (u64)d); s_ci.cb(cb, s, d, n, r); }
static VKAPI_ATTR void VKAPI_CALL vk_ci_ci(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageCopy* r)
{ vk_ci_mark(cb, CI_COPY, n ? r[0].extent.width : 0u, n ? r[0].extent.height : 0u, n, 1, (u64)d); s_ci.ci(cb, s, sl, d, dl, n, r); }
static VKAPI_ATTR void VKAPI_CALL vk_ci_cbi(VkCommandBuffer cb, VkBuffer s, VkImage d, VkImageLayout l, uint32_t n, const VkBufferImageCopy* r)
{ vk_ci_mark(cb, CI_COPY, n ? r[0].imageExtent.width : 0u, n ? r[0].imageExtent.height : 0u, n, 2, (u64)d); s_ci.cbi(cb, s, d, l, n, r); }
static VKAPI_ATTR void VKAPI_CALL vk_ci_cib(VkCommandBuffer cb, VkImage s, VkImageLayout l, VkBuffer d, uint32_t n, const VkBufferImageCopy* r)
{ vk_ci_mark(cb, CI_COPY, n ? r[0].imageExtent.width : 0u, n ? r[0].imageExtent.height : 0u, n, 3, (u64)s); s_ci.cib(cb, s, l, d, n, r); }
static VKAPI_ATTR VkResult VKAPI_CALL vk_ci_mkb(VkDevice d, const VkBufferCreateInfo* i, const VkAllocationCallbacks* a, VkBuffer* b)
{
    const VkResult r = s_ci.mkb(d, i, a, b);
    if (r == VK_SUCCESS) s_ci.made[(__atomic_add_fetch(&s_ci.nmade, 1u, __ATOMIC_RELAXED) - 1u) & (CI_MADE - 1u)] = (vk_ci_made){ (u64)*b, i->size, 0, (u32)i->usage };
    return r;
}
static VKAPI_ATTR VkResult VKAPI_CALL vk_ci_mki(VkDevice d, const VkImageCreateInfo* i, const VkAllocationCallbacks* a, VkImage* m)
{
    const VkResult r = s_ci.mki(d, i, a, m);
    if (r == VK_SUCCESS) s_ci.made[(__atomic_add_fetch(&s_ci.nmade, 1u, __ATOMIC_RELAXED) - 1u) & (CI_MADE - 1u)] =
        (vk_ci_made){ (u64)*m, (u64)i->extent.width << 32 | i->extent.height, (u32)i->format + 1u, (u32)i->usage };
    return r;
}
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_ci_gdpa(VkDevice d, const char* n)
{
    const PFN_vkVoidFunction f = s_ci.gdpa(d, n);
    if (!f || !n) return f;
#define CI_HOOK(NAME, SAVE, FN) if (!strcmp(n, #NAME)) { s_ci.SAVE = (PFN_##NAME)f; return (PFN_vkVoidFunction)FN; }
    if (s_ci.cp) {
        CI_HOOK(vkCmdBeginRenderPass, brp, vk_ci_brp) CI_HOOK(vkCmdDispatch, disp, vk_ci_disp) CI_HOOK(vkCmdDispatchIndirect, dispi, vk_ci_dispi) CI_HOOK(vkCmdBindPipeline, bp, vk_ci_bp)
        CI_HOOK(vkCmdDrawIndexedIndirect, dii, vk_ci_dii) CI_HOOK(vkCmdDrawIndexedIndirectCountKHR, diic, vk_ci_diic)
        CI_HOOK(vkCmdCopyBuffer, cb, vk_ci_cb) CI_HOOK(vkCmdCopyImage, ci, vk_ci_ci)
        CI_HOOK(vkCmdCopyBufferToImage, cbi, vk_ci_cbi) CI_HOOK(vkCmdCopyImageToBuffer, cib, vk_ci_cib)
    }
    if (s_ci.made) { CI_HOOK(vkCreateBuffer, mkb, vk_ci_mkb) CI_HOOK(vkCreateImage, mki, vk_ci_mki) }
#undef CI_HOOK
    return f;
}

/* ---- mode 2: which object has, or had, an address ---- */
static VKAPI_ATTR VkBool32 VKAPI_CALL vk_ci_say(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT ty,
                                                const VkDebugUtilsMessengerCallbackDataEXT* m, void* user)
{
    (void)sev; (void)user;
    if (!(ty & VK_DEBUG_UTILS_MESSAGE_TYPE_DEVICE_ADDRESS_BINDING_BIT_EXT) || !s_ci.binds) return VK_FALSE;
    const VkBaseInStructure* p = (const VkBaseInStructure*)m->pNext;
    while (p && p->sType != VK_STRUCTURE_TYPE_DEVICE_ADDRESS_BINDING_CALLBACK_DATA_EXT) p = p->pNext;
    if (!p) return VK_FALSE;
    const VkDeviceAddressBindingCallbackDataEXT* const b = (const VkDeviceAddressBindingCallbackDataEXT*)p;
    const u32 k = (__atomic_add_fetch(&s_ci.nbind, 1u, __ATOMIC_RELAXED) - 1u) & (CI_BINDS - 1u);
    s_ci.binds[k] = (vk_ci_bind){ b->baseAddress, b->size, m->objectCount ? m->pObjects[0].objectHandle : 0, s_ci.n,
                                  (u16)(m->objectCount ? m->pObjects[0].objectType : 0), (u16)(b->bindingType == VK_DEVICE_ADDRESS_BINDING_TYPE_UNBIND_EXT) };
    return VK_FALSE;
}
/* the instance extension mode 2 needs; NULL: none */
static const char* vk_ci_inst_ext(void) { return vk_ci_mode() == 2 ? VK_EXT_DEBUG_UTILS_EXTENSION_NAME : NULL; }

/* ---- the device: what it has of this, at the END of the extension list; returns how many were added ---- */
static u32 vk_ci_want(const char** ext, u32 n, int props2, int debug_utils)
{
    memset(&s_ci, 0, sizeof s_ci);
    s_ci.mode = vk_ci_mode();
    const char* const ps = getenv("PS3_VK_PIPESTATS");
    s_vk_ps = 0;
    if (!s_ci.mode && !(ps && ps[0] == '1')) return 0;
    const u32 n0 = n;
    PFN_vkGetPhysicalDeviceFeatures2 gf2 = props2 ? (PFN_vkGetPhysicalDeviceFeatures2)pvkGetInstanceProcAddr(s_vk.instance, "vkGetPhysicalDeviceFeatures2") : NULL;
    if (props2 && !gf2) gf2 = (PFN_vkGetPhysicalDeviceFeatures2)pvkGetInstanceProcAddr(s_vk.instance, "vkGetPhysicalDeviceFeatures2KHR");
    if (gf2 && ps && ps[0] == '1' && vk_has_device_extension(s_vk.phys, VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME)) {
        VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR q = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR };
        VkPhysicalDeviceFeatures2 f2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &q };
        gf2(s_vk.phys, &f2);
        if (q.pipelineExecutableInfo) { ext[n++] = VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME; s_vk_ps = 1;
            s_ci.pf = (VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR){ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR, .pipelineExecutableInfo = VK_TRUE }; }
    }
    if (!s_ci.mode) { s_ci.ndev = (int)(n - n0); return n - n0; }
    if (gf2 && vk_has_device_extension(s_vk.phys, VK_EXT_DEVICE_FAULT_EXTENSION_NAME)) {
        VkPhysicalDeviceFaultFeaturesEXT q = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT };
        VkPhysicalDeviceFeatures2 f2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &q };
        gf2(s_vk.phys, &f2);
        if (q.deviceFault) { ext[n++] = VK_EXT_DEVICE_FAULT_EXTENSION_NAME; s_ci.fault = 1;
                             s_ci.ff = (VkPhysicalDeviceFaultFeaturesEXT){ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT, .deviceFault = VK_TRUE }; }
    }
    if (props2 && vk_has_device_extension(s_vk.phys, VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME)) { ext[n++] = VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME; s_ci.nv = 1; }
    if (s_ci.mode == 2 && gf2 && debug_utils && vk_has_device_extension(s_vk.phys, VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME)) {
        VkPhysicalDeviceAddressBindingReportFeaturesEXT q = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ADDRESS_BINDING_REPORT_FEATURES_EXT };
        VkPhysicalDeviceFeatures2 f2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &q };
        gf2(s_vk.phys, &f2);
        if (q.reportAddressBinding) { ext[n++] = VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME; s_ci.bind = 1;
            s_ci.bf = (VkPhysicalDeviceAddressBindingReportFeaturesEXT){ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ADDRESS_BINDING_REPORT_FEATURES_EXT, .reportAddressBinding = VK_TRUE }; }
    }
    s_ci.ndev = (int)(n - n0);
    return n - n0;
}
static void vk_ci_chain_one(VkDeviceCreateInfo* dci, VkBaseOutStructure* s)
{
    const VkBaseInStructure* b = (const VkBaseInStructure*)dci->pNext;
    while (b && b != (const VkBaseInStructure*)s) b = b->pNext;
    if (!b) { s->pNext = (VkBaseOutStructure*)dci->pNext; dci->pNext = s; }
}
/* before every try at the device (vk_create_device_with) */
static void vk_ci_chain(VkDeviceCreateInfo* dci)
{
    if (s_ci.fault) vk_ci_chain_one(dci, (VkBaseOutStructure*)&s_ci.ff);
    if (s_ci.bind)  vk_ci_chain_one(dci, (VkBaseOutStructure*)&s_ci.bf);
    if (s_vk_ps)    vk_ci_chain_one(dci, (VkBaseOutStructure*)&s_ci.pf);
}
/* the device would not take them: without */
static void vk_ci_drop(VkDeviceCreateInfo* dci)
{
    VkBaseOutStructure* const s[3] = { (VkBaseOutStructure*)&s_ci.ff, (VkBaseOutStructure*)&s_ci.bf, (VkBaseOutStructure*)&s_ci.pf };
    for (u32 k = 0; k < 3u; k++) {
        VkBaseOutStructure** at = (VkBaseOutStructure**)&dci->pNext;
        while (*at && *at != s[k]) at = &(*at)->pNext;
        if (*at) *at = s[k]->pNext;
    }
    s_ci.fault = s_ci.nv = s_ci.bind = s_ci.ndev = 0; s_vk_ps = 0;
}
/* right after the device is made, before its functions are loaded */
static void vk_ci_install(void)
{
    if (!s_ci.mode) return;
    if (s_ci.fault) s_ci.fi = (PFN_vkGetDeviceFaultInfoEXT)pvkGetDeviceProcAddr(s_vk.device, "vkGetDeviceFaultInfoEXT");
    if (s_ci.nv) {
        s_ci.cpget = (PFN_vkGetQueueCheckpointDataNV)pvkGetDeviceProcAddr(s_vk.device, "vkGetQueueCheckpointDataNV");
        s_ci.mask = (s_ci.mode == 2 ? 65536u : 4096u) - 1u;
        s_ci.rec = (vk_ci_rec*)calloc(s_ci.mask + 1u, sizeof(vk_ci_rec));
        if (s_ci.cpget && s_ci.rec) s_ci.cp = (PFN_vkCmdSetCheckpointNV)pvkGetDeviceProcAddr(s_vk.device, "vkCmdSetCheckpointNV");
    }
    if (s_ci.bind) {
        const PFN_vkCreateDebugUtilsMessengerEXT mk = (PFN_vkCreateDebugUtilsMessengerEXT)pvkGetInstanceProcAddr(s_vk.instance, "vkCreateDebugUtilsMessengerEXT");
        s_ci.binds = (vk_ci_bind*)calloc(CI_BINDS, sizeof(vk_ci_bind));
        s_ci.made = (vk_ci_made*)calloc(CI_MADE, sizeof(vk_ci_made));
        const VkDebugUtilsMessengerCreateInfoEXT ci = { .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
            .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT, .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_DEVICE_ADDRESS_BINDING_BIT_EXT,
            .pfnUserCallback = vk_ci_say };
        if (!mk || !s_ci.binds || !s_ci.made || mk(s_vk.instance, &ci, NULL, &s_ci.msg) != VK_SUCCESS) { free(s_ci.binds); free(s_ci.made); s_ci.binds = NULL; s_ci.made = NULL; }
    }
    if (s_ci.cp || s_ci.made) { s_ci.gdpa = pvkGetDeviceProcAddr; pvkGetDeviceProcAddr = vk_ci_gdpa; }
    fprintf(stderr, "[RSX vulkan] [crashinfo] if the graphics driver stops: its own report %s, the last steps %s%s (PS3_VK_CRASHINFO)\n",
            s_ci.fi ? "yes" : "no", s_ci.cp ? "yes" : "no", s_ci.binds ? ", whose memory it was yes" : "");
}

/* ---- after the loss ---- */
static const char* vk_ci_what(const vk_ci_rec* r, char* out, size_t n)
{
    const char* nm = NULL;
    for (u32 k = 0; k < sizeof s_ci.names / sizeof s_ci.names[0]; k++) if (s_ci.names[k].obj && s_ci.names[k].obj == r->obj) nm = s_ci.names[k].name;
    switch (r->kind) {
    case CI_PASS:     snprintf(out, n, "pass %ux%u (%u clears) fb %llx", r->w, r->h, r->a, (unsigned long long)r->obj); break;
    case CI_DISPATCH: snprintf(out, n, "compute %ux%ux%u %s %llx", r->a, r->w, r->h, nm ? nm : "?", (unsigned long long)r->obj); break;
    case CI_DRAWS:    snprintf(out, n, "indirect draws, %s %u, at word %u of buffer %llx", r->w ? "at most" : "just", r->a, r->b, (unsigned long long)r->obj); break;
    case CI_COPY:     snprintf(out, n, "copy of %u: %s %ux%u, %u, to %llx", r->a, !r->b ? "a buffer" : r->b == 1u ? "image to image" : r->b == 2u ? "buffer to image" : r->b == 3u ? "image to buffer" : "a buffer",
                               r->w, r->h, r->b, (unsigned long long)r->obj); break;
    case CI_PIPE:     snprintf(out, n, "pipeline %llx", (unsigned long long)r->obj); break;
    default:          snprintf(out, n, "?"); }
    return out;
}
static void vk_ci_owner(u64 at, u64 room)
{
    if (!s_ci.binds) return;
    const u32 n = s_ci.nbind, all = n < CI_BINDS ? n : CI_BINDS;
    u32 said = 0;
    for (u32 k = 0; k < all && said < 8u; k++) {
        const vk_ci_bind* const b = &s_ci.binds[(n - 1u - k) & (CI_BINDS - 1u)];
        if (at + room < b->at || at >= b->at + b->size + 65536u) continue;       /* (or just behind it: a read past its end) */
        const vk_ci_made* m = NULL;
        const u32 mn = s_ci.nmade, ma = mn < CI_MADE ? mn : CI_MADE;
        for (u32 q = 0; q < ma && !m; q++) { const vk_ci_made* const x = &s_ci.made[(mn - 1u - q) & (CI_MADE - 1u)]; if (x->obj == b->obj) m = x; }
        char d[96] = "";
        if (m && !m->what) snprintf(d, sizeof d, "a buffer of %llu bytes, use 0x%x", (unsigned long long)m->size, m->use);
        else if (m) snprintf(d, sizeof d, "an image %ux%u, format %u, use 0x%x", (u32)(m->size >> 32), (u32)m->size, m->what - 1u, m->use);
        fprintf(stderr, "[RSX vulkan] [crashinfo]     %s %llx+%llx (%s) %s at mark %u; object type %u %llx %s\n", at >= b->at + b->size ? "just behind" : "in",
                (unsigned long long)b->at, (unsigned long long)b->size, at >= b->at ? "the address is inside or behind" : "near", b->off ? "FREED" : "given", b->seq, b->type,
                (unsigned long long)b->obj, d);
        said++;
    }
    if (!said) fprintf(stderr, "[RSX vulkan] [crashinfo]     no buffer or image of ours was ever there\n");
}
static void vk_ci_marks(void)                    /* only after a loss: the card may not be asked before */
{
    if (!s_ci.cp) return;
    VkCheckpointDataNV d[32];
    for (u32 k = 0; k < 32u; k++) d[k] = (VkCheckpointDataNV){ .sType = VK_STRUCTURE_TYPE_CHECKPOINT_DATA_NV };
    u32 n = 0;
    s_ci.cpget(s_vk.queue, &n, NULL);
    const u32 all = n;
    if (n > 32u) n = 32u;
    s_ci.cpget(s_vk.queue, &n, d);
    u32 lo = 0xFFFFFFFFu, hi = 0;
    char t[160];
    fprintf(stderr, "[RSX vulkan] [crashinfo] %u marks from the card (ours so far %u)\n", all, s_ci.n);
    for (u32 k = 0; k < n; k++) {
        const vk_ci_rec* const r = (const vk_ci_rec*)d[k].pCheckpointMarker;
        const int ok = r >= s_ci.rec && r <= s_ci.rec + s_ci.mask;
        fprintf(stderr, "[RSX vulkan] [crashinfo]   stage 0x%x reached mark %u: %s\n", (u32)d[k].stage, ok ? r->seq : 0u, ok ? vk_ci_what(r, t, sizeof t) : "?");
        if (ok) { if (r->seq < lo) lo = r->seq; if (r->seq > hi) hi = r->seq; }
    }
    if (!hi) return;
    lo = lo > 12u ? lo - 12u : 1u; hi += 12u;
    if (hi > s_ci.n) hi = s_ci.n;
    if (hi - lo > 160u) lo = hi - 160u;
    for (u32 q = lo; q <= hi; q++) { const vk_ci_rec* const r = &s_ci.rec[q & s_ci.mask]; if (r->seq == q) fprintf(stderr, "[RSX vulkan] [crashinfo]     %u %s\n", q, vk_ci_what(r, t, sizeof t)); }
}
/* a normal end in mode 2: how much was noted */
static void vk_ci_exit(void)
{
    if (s_ci.mode == 2) fprintf(stderr, "[RSX vulkan] [crashinfo] a normal end: %u marks, %u address ranges, %u buffers and images noted\n", s_ci.n, s_ci.nbind, s_ci.nmade);
}
static void vk_ci_report(void)
{
    if (s_ci.fi) {
        VkDeviceFaultCountsEXT c = { .sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT };
        VkDeviceFaultAddressInfoEXT ad[16];
        VkDeviceFaultVendorInfoEXT ve[16];
        VkDeviceFaultInfoEXT in = { .sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT, .pAddressInfos = ad, .pVendorInfos = ve };
        memset(ad, 0, sizeof ad); memset(ve, 0, sizeof ve);
        VkResult r = s_ci.fi(s_vk.device, &c, NULL);
        if (r == VK_SUCCESS || r == VK_INCOMPLETE) {
            const u32 na = c.addressInfoCount, nv = c.vendorInfoCount;
            c.addressInfoCount = na < 16u ? na : 16u; c.vendorInfoCount = nv < 16u ? nv : 16u; c.vendorBinarySize = 0;
            r = s_ci.fi(s_vk.device, &c, &in);
            fprintf(stderr, "[RSX vulkan] [crashinfo] the driver says (%d): \"%s\"; %u addresses, %u notes\n", (int)r, r >= 0 ? in.description : "", na, nv);
            if (r >= 0) {
                static const char* const what[7] = { "no access", "a READ of memory that is not there", "a WRITE to memory that is not there", "an EXECUTE of memory that is not there",
                                                     "a shader was at", "a shader jumped to", "a shader failed at" };
                for (u32 k = 0; k < c.addressInfoCount; k++) {
                    fprintf(stderr, "[RSX vulkan] [crashinfo]   %s: 0x%llx (to %llu bytes)\n", (u32)ad[k].addressType < 7u ? what[ad[k].addressType] : "?",
                            (unsigned long long)ad[k].reportedAddress, (unsigned long long)ad[k].addressPrecision);
                    if ((u32)ad[k].addressType - 1u < 2u) vk_ci_owner(ad[k].reportedAddress, ad[k].addressPrecision);
                }
                for (u32 k = 0; k < c.vendorInfoCount; k++)
                    fprintf(stderr, "[RSX vulkan] [crashinfo]   note: \"%s\" code 0x%llx data 0x%llx\n", ve[k].description, (unsigned long long)ve[k].vendorFaultCode, (unsigned long long)ve[k].vendorFaultData);
            }
        } else fprintf(stderr, "[RSX vulkan] [crashinfo] the driver has no report (%d)\n", (int)r);
    }
    vk_ci_marks();
    fflush(stderr);
}
