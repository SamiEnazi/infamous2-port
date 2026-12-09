/* (gp2, 2026-12-01) GP2_PSTATS builds only (a diag: a normal build has none of this).
 * PS3RECOMP_VK_PSTATS=<dir>: every engine pipeline variant is built with
 * VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR | CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR
 * (VK_KHR_pipeline_executable_properties, enabled at device creation) and the driver's
 * statistics (instructions, SGPRs / VGPRs, spills, scratch, waves a SIMD, ...) and its
 * internal representations (NIR, ACO, the ISA) are written to <dir>/p<handle>_t<topo>_v<vk_idx><n>.txt with
 * the pipeline state from the create info (targets, blend, write masks, depth / stencil, cull).
 * <handle> is the backend handle PS3RECOMP_ENG_SHADER_DUMP's manifest.txt maps to the program hashes.
 * PS3RECOMP_VK_PSTATS_IR=0: the statistics only. */
static PFN_vkGetPipelineExecutablePropertiesKHR s_ps_gep;
static PFN_vkGetPipelineExecutableStatisticsKHR s_ps_ges;
static PFN_vkGetPipelineExecutableInternalRepresentationsKHR s_ps_gir;
static int s_ps_state = -1;   /* -1 not read, 0 off, 1 on (dir), 2 on but the device has no extension */
static const char* s_ps_dir;
static int s_ps_ir = 1;
static VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR s_ps_feat;

static int vk_ps_on(void)
{
    if (s_ps_state < 0) {
        s_ps_dir = getenv("PS3RECOMP_VK_PSTATS");
        const char* e = getenv("PS3RECOMP_VK_PSTATS_IR");
        s_ps_ir = !(e && *e == '0');
        s_ps_state = (s_ps_dir && *s_ps_dir) ? 1 : 0;
    }
    return s_ps_state == 1;
}

/* At device creation: the extension and its feature (chained into dci). */
static void vk_ps_device(VkPhysicalDevice pd, const char** exts, u32* n, VkDeviceCreateInfo* dci)
{
    if (!vk_ps_on()) return;
    if (!vk_has_device_extension(pd, VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME)) {
        fprintf(stderr, "[pstats] the device has no VK_KHR_pipeline_executable_properties: off\n");
        s_ps_state = 2; return;
    }
    exts[(*n)++] = VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME;
    s_ps_feat.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR;
    s_ps_feat.pNext = (void*)dci->pNext;
    s_ps_feat.pipelineExecutableInfo = VK_TRUE;
    dci->pNext = &s_ps_feat;
    dci->enabledExtensionCount = *n;
    dci->ppEnabledExtensionNames = exts;
}

static void vk_ps_load(void)
{
    if (s_ps_state != 1) return;
    s_ps_gep = (PFN_vkGetPipelineExecutablePropertiesKHR)pvkGetDeviceProcAddr(s_vk.device, "vkGetPipelineExecutablePropertiesKHR");
    s_ps_ges = (PFN_vkGetPipelineExecutableStatisticsKHR)pvkGetDeviceProcAddr(s_vk.device, "vkGetPipelineExecutableStatisticsKHR");
    s_ps_gir = (PFN_vkGetPipelineExecutableInternalRepresentationsKHR)pvkGetDeviceProcAddr(s_vk.device, "vkGetPipelineExecutableInternalRepresentationsKHR");
    if (!s_ps_gep || !s_ps_ges) { fprintf(stderr, "[pstats] no entry points: off\n"); s_ps_state = 2; return; }
    fprintf(stderr, "[pstats] on: %s (IR %s)\n", s_ps_dir, s_ps_ir ? "on" : "off");
}

static VkPipelineCreateFlags vk_ps_flags(void)
{
    if (s_ps_state != 1) return 0;
    return VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR | (s_ps_ir ? VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR : 0);
}

static void vk_ps_dump(const VkGraphicsPipelineCreateInfo* gci, VkPipeline p, VkShaderModule fs, u32 topo, u32 vk_idx, u32 neg)
{
    if (s_ps_state != 1 || p == VK_NULL_HANDLE) return;
    u32 h = 0;
    for (u32 i = 0; i < VK_ENG_MAX_PIPE; i++)
        if (s_epipe[i].used && (s_epipe[i].fs == fs || s_epipe[i].fs_neg == fs)) { h = i + 1; break; }
    static u32 seq;
    const u32 sq = __atomic_fetch_add(&seq, 1, __ATOMIC_RELAXED);
    char path[600];
    snprintf(path, sizeof path, "%s/p%u_t%u_v%u%s_%u.txt", s_ps_dir, h, topo, vk_idx, neg ? "n" : "", sq);
    FILE* f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "handle %u topo %u vk_idx %u neg %u seq %u\n", h, topo, vk_idx, neg, sq);
    const VkPipelineColorBlendStateCreateInfo* cb = gci->pColorBlendState;
    if (cb) {
        fprintf(f, "targets %u\n", cb->attachmentCount);
        for (u32 r = 0; r < cb->attachmentCount; r++) {
            const VkPipelineColorBlendAttachmentState* a = &cb->pAttachments[r];
            fprintf(f, "  rt%u blend %u src %d dst %d op %d asrc %d adst %d aop %d mask 0x%X\n", r, a->blendEnable,
                    a->srcColorBlendFactor, a->dstColorBlendFactor, a->colorBlendOp,
                    a->srcAlphaBlendFactor, a->dstAlphaBlendFactor, a->alphaBlendOp, a->colorWriteMask);
        }
    }
    const VkPipelineDepthStencilStateCreateInfo* ds = gci->pDepthStencilState;
    if (ds) fprintf(f, "depth test %u write %u cmp %d bounds %u stencil %u (front fail %d pass %d zfail %d cmp %d wmask 0x%X)\n",
                    ds->depthTestEnable, ds->depthWriteEnable, ds->depthCompareOp, ds->depthBoundsTestEnable,
                    ds->stencilTestEnable, ds->front.failOp, ds->front.passOp, ds->front.depthFailOp,
                    ds->front.compareOp, ds->front.writeMask);
    const VkPipelineRasterizationStateCreateInfo* ra = gci->pRasterizationState;
    if (ra) fprintf(f, "cull %d front %d depth_clamp %u bias %u\n", ra->cullMode, ra->frontFace, ra->depthClampEnable, ra->depthBiasEnable);
    const VkPipelineMultisampleStateCreateInfo* ms = gci->pMultisampleState;
    if (ms) fprintf(f, "samples %d a2c %u\n", ms->rasterizationSamples, ms->alphaToCoverageEnable);
    VkPipelineInfoKHR pi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR, .pipeline = p };
    u32 ne = 0;
    if (s_ps_gep(s_vk.device, &pi, &ne, NULL) != VK_SUCCESS || !ne) { fprintf(f, "no executables\n"); fclose(f); return; }
    VkPipelineExecutablePropertiesKHR ep[8];
    if (ne > 8) ne = 8;
    for (u32 i = 0; i < ne; i++) { memset(&ep[i], 0, sizeof ep[i]); ep[i].sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR; }
    s_ps_gep(s_vk.device, &pi, &ne, ep);
    for (u32 i = 0; i < ne; i++) {
        fprintf(f, "== executable %u: %s (%s) stages 0x%X subgroup %u\n", i, ep[i].name, ep[i].description, ep[i].stages, ep[i].subgroupSize);
        VkPipelineExecutableInfoKHR ei = { .sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR, .pipeline = p, .executableIndex = i };
        u32 ns = 0;
        if (s_ps_ges(s_vk.device, &ei, &ns, NULL) == VK_SUCCESS && ns) {
            if (ns > 64) ns = 64;
            VkPipelineExecutableStatisticKHR st[64];
            for (u32 k = 0; k < ns; k++) { memset(&st[k], 0, sizeof st[k]); st[k].sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR; }
            s_ps_ges(s_vk.device, &ei, &ns, st);
            for (u32 k = 0; k < ns; k++) {
                fprintf(f, "stat %s = ", st[k].name);
                switch (st[k].format) {
                case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR: fprintf(f, "%u\n", st[k].value.b32); break;
                case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR: fprintf(f, "%lld\n", (long long)st[k].value.i64); break;
                case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR: fprintf(f, "%llu\n", (unsigned long long)st[k].value.u64); break;
                default: fprintf(f, "%g\n", st[k].value.f64); break;
                }
            }
        }
        if (!s_ps_ir || !s_ps_gir) continue;
        u32 nr = 0;
        if (s_ps_gir(s_vk.device, &ei, &nr, NULL) != VK_SUCCESS || !nr) continue;
        if (nr > 8) nr = 8;
        VkPipelineExecutableInternalRepresentationKHR ir[8];
        for (u32 k = 0; k < nr; k++) { memset(&ir[k], 0, sizeof ir[k]); ir[k].sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INTERNAL_REPRESENTATION_KHR; }
        s_ps_gir(s_vk.device, &ei, &nr, ir);
        for (u32 k = 0; k < nr; k++) { ir[k].pData = calloc(1, ir[k].dataSize + 1); }
        s_ps_gir(s_vk.device, &ei, &nr, ir);
        for (u32 k = 0; k < nr; k++) {
            fprintf(f, "-- IR %s (%s) --\n", ir[k].name, ir[k].description);
            if (ir[k].pData && ir[k].isText) fputs((const char*)ir[k].pData, f);
            fputc('\n', f);
            free(ir[k].pData);
        }
    }
    fclose(f);
}
