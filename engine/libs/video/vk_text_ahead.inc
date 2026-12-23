/* (hitch20) The title's shader texts, kept. Included by rsx_vulkan_backend.c before vk_eng_translate.
 *
 * The first frame of the world asks for 50-110 engine pipelines it has not drawn with before. Their Vulkan pipelines and
 * their SPIR-V are ready since the title (the prewarm), but each still had its text made on the drawing thread -- the two
 * decompilers, the passes over the text, vk_hlsl_unarray, a hash over all of it -- only to look the SPIR-V up by that
 * hash: 0.2-0.5 ms each, 20-35 ms of the one long frame after the loading screen (2026-12-22), and the same again in
 * small pieces wherever play brings something new. The title-screen harvest makes exactly these texts, for every recipe,
 * on the workers, and threw them away.
 *
 * Now it keeps them, each once, with the keys of their SPIR-V: eng_pipeline_get takes the text
 * (g_rsx_eng_ready), vk_eng_pipeline_create_body the modules by key. A text is found by what it is made from and the
 * settings of the moment (rsx_eng_text_key), so a changed setting finds none and the draw makes its own, as before; so
 * does anything the harvest did not have. Written by the workers under a lock, published whole when the harvest ends,
 * read only from then on: the drawing thread takes no lock.
 *
 * PS3_VK_TEXT_AHEAD=0: nothing kept. =2: a check, every text taken is made on the spot as well and compared. */
#define VK_TA_MAX_BYTES (96u << 20)
typedef struct { u64 a, b; char* s; u32 n; } vk_ta_text;
typedef struct { u64 k[2]; u32 vs, ps, nconst, fbf, sbl; int form; vk_sc_key kv, kf, kn; } vk_ta_ent;   /* vs, ps: text number + 1; form: the skinning twin's text kv is of, -1 = not said */
static struct {
    int on;                                         /* 0 not asked yet, 1, -1 */
    volatile int ready;
    vk_ta_text* t; u32 nt, capt;  u32* tmap; u32 tmapcap;       /* under the lock until ready */
    vk_ta_ent* e; u32 ne, cape;   u32* emap; u32 emapcap;
    u64 bytes; u32 full;
    const vk_ta_ent* cur;                           /* the drawing thread: the entry of the text it was just given */
    unsigned long long taken, modules, none;
} s_ta;
#ifdef _WIN32
static SRWLOCK s_ta_mx = SRWLOCK_INIT;
static void vk_ta_lock(void)   { AcquireSRWLockExclusive(&s_ta_mx); }
static void vk_ta_unlock(void) { ReleaseSRWLockExclusive(&s_ta_mx); }
#else
static pthread_mutex_t s_ta_mx = PTHREAD_MUTEX_INITIALIZER;
static void vk_ta_lock(void)   { pthread_mutex_lock(&s_ta_mx); }
static void vk_ta_unlock(void) { pthread_mutex_unlock(&s_ta_mx); }
#endif
static int vk_ta_on(void)
{
    if (__builtin_expect(!s_ta.on, 0)) { const char* e = getenv("PS3_VK_TEXT_AHEAD"); s_ta.on = e && *e == '0' ? -1 : 1; }
    return s_ta.on > 0;
}
/* an open-addressed map of indices + 1; grows to stay under half full. 0 = no memory */
static int vk_ta_grow(u32** map, u32* cap, u32 n, u64 (*hash)(u32 i))
{
    if (*map && (n + 1u) * 2u <= *cap) return 1;
    const u32 nc = *cap ? *cap * 2u : 4096u;
    u32* m = (u32*)calloc(nc, sizeof *m);
    if (!m) return 0;
    for (u32 i = 0; i < n; i++) {
        u32 j = (u32)hash(i) & (nc - 1u);
        while (m[j]) j = (j + 1u) & (nc - 1u);
        m[j] = i + 1u;
    }
    free(*map);
    *map = m; *cap = nc;
    return 1;
}
static u64 vk_ta_mix(u64 h) { return h ^ (h >> 32); }
static u64 vk_ta_thash(u32 i) { return vk_ta_mix(s_ta.t[i].a); }
static u64 vk_ta_ehash(u32 i) { return vk_ta_mix(s_ta.e[i].k[0]); }
/* locked: the text's number + 1, copied when it is new; 0 = no room */
static u32 vk_ta_text_of(const char* s)
{
    const u32 n = (u32)strlen(s);
    const u64 a = vk_fnv1a64(s, n, VK_SC_SEED_A), b = vk_fnv1a64(s, n, 0x6C62272E07BB0142ull);
    if (!vk_ta_grow(&s_ta.tmap, &s_ta.tmapcap, s_ta.nt, vk_ta_thash)) return 0;
    u32 j = (u32)vk_ta_mix(a) & (s_ta.tmapcap - 1u);
    for (; s_ta.tmap[j]; j = (j + 1u) & (s_ta.tmapcap - 1u)) {
        const vk_ta_text* t = &s_ta.t[s_ta.tmap[j] - 1u];
        if (t->a == a && t->b == b && t->n == n) return s_ta.tmap[j];
    }
    if (s_ta.bytes + n + 1u > VK_TA_MAX_BYTES) return 0;
    if (s_ta.nt == s_ta.capt) {
        const u32 nc = s_ta.capt ? s_ta.capt * 2u : 1024u;
        vk_ta_text* nt = (vk_ta_text*)realloc(s_ta.t, (size_t)nc * sizeof *nt);
        if (!nt) return 0;
        s_ta.t = nt; s_ta.capt = nc;
    }
    char* c = (char*)malloc((size_t)n + 1u);
    if (!c) return 0;
    memcpy(c, s, (size_t)n + 1u);
    s_ta.t[s_ta.nt] = (vk_ta_text){ a, b, c, n };
    s_ta.bytes += n + 1u;
    s_ta.tmap[j] = ++s_ta.nt;
    return s_ta.nt;
}
static const vk_ta_ent* vk_ta_find(const u64 k[2])
{
    if (!s_ta.emapcap) return NULL;
    for (u32 j = (u32)vk_ta_mix(k[0]) & (s_ta.emapcap - 1u); s_ta.emap[j]; j = (j + 1u) & (s_ta.emapcap - 1u)) {
        const vk_ta_ent* e = &s_ta.e[s_ta.emap[j] - 1u];
        if (e->k[0] == k[0] && e->k[1] == k[1]) return e;
    }
    return NULL;
}
/* a worker: the engine's two texts of one recipe, and the keys of what this backend makes of them; its number + 1, 0 = not kept */
static u32 vk_ta_add(const u64 k[2], const char* vs, const char* ps, const u32 info[2], u32 sbl, int form, vk_sc_key kv, vk_sc_key kf, vk_sc_key kn)
{
    u32 at = 0;
    vk_ta_lock();
    const vk_ta_ent* const old = s_ta.ready ? NULL : vk_ta_find(k);
    if (old) at = (u32)(old - s_ta.e) + 1u;
    else if (!s_ta.ready) {
        if (s_ta.ne == s_ta.cape) {
            const u32 nc = s_ta.cape ? s_ta.cape * 2u : 1024u;
            vk_ta_ent* n = (vk_ta_ent*)realloc(s_ta.e, (size_t)nc * sizeof *n);
            if (n) { s_ta.e = n; s_ta.cape = nc; }
        }
        const int room = s_ta.ne < s_ta.cape && vk_ta_grow(&s_ta.emap, &s_ta.emapcap, s_ta.ne, vk_ta_ehash);
        const u32 a = room ? vk_ta_text_of(vs) : 0, b = a ? vk_ta_text_of(ps) : 0;
        if (!b) s_ta.full++;
        else {
            s_ta.e[s_ta.ne] = (vk_ta_ent){ { k[0], k[1] }, a, b, info[0], info[1], sbl, form, kv, kf, kn };
            u32 j = (u32)vk_ta_mix(k[0]) & (s_ta.emapcap - 1u);
            while (s_ta.emap[j]) j = (j + 1u) & (s_ta.emapcap - 1u);
            s_ta.emap[j] = at = ++s_ta.ne;
        }
    }
    vk_ta_unlock();
    return at;
}
/* g_rsx_eng_ready, the drawing thread */
static int vk_ta_ready(const void* blob, u32 size, rsx_eng_ready_text* out)
{
    u64 k[2];
    s_ta.cur = NULL;
    if (!__atomic_load_n(&s_ta.ready, __ATOMIC_ACQUIRE) || !rsx_eng_text_key(blob, size, k)) return 0;
    const vk_ta_ent* e = vk_ta_find(k);
    if (!e) { s_ta.none++; return 0; }
    out->vs = s_ta.t[e->vs - 1u].s; out->ps = s_ta.t[e->ps - 1u].s;
    out->nconst = e->nconst; out->fbf = e->fbf;
    s_ta.cur = e;
    s_ta.taken++;
    return 1;
}
/* the worker that ended the harvest: the table is whole */
static void vk_ta_publish(void)
{
    if (!vk_ta_on() || !s_ta.ne) return;
    vk_ta_lock();
    __atomic_store_n(&s_ta.ready, 1, __ATOMIC_RELEASE);
    vk_ta_unlock();
    { const char* e = getenv("PS3_VK_TEXT_AHEAD"); g_rsx_eng_ready_check = e && *e == '2'; }
    __atomic_store_n(&g_rsx_eng_ready, vk_ta_ready, __ATOMIC_RELEASE);
    VK_LOG("[ahead] %u shader texts (%.1f MB) of %u kinds of pipeline kept for play%s (PS3_VK_TEXT_AHEAD)\n", s_ta.nt,
           (double)s_ta.bytes / 1048576.0, s_ta.ne, s_ta.full ? ", NOT all: no room" : "");
}
/* the module of a key whose words are in memory; 0 = made */
static int vk_ta_module(vk_sc_key k, VkShaderModule* out)
{
    u32 n = 0;
    const u32* w = NULL;
    const vk_scp_ent* e = vk_scp_get(k);
    const vk_sc_mem_ent* m;
    if (e && e->n) { w = e->w; n = e->n; }
    else if ((m = vk_sc_mem_get(k)) != NULL) { w = m->w; n = m->n; }
    else if (vk_pw_spv_get(k, s_g.spv, VK_SPV_WORDS, &n) && n) {   /* (shader-once) handed over once: kept for the next pipeline with this shader */
        w = s_g.spv;
        if (vk_sc_async_on()) vk_sc_mem_put(k, w, n);
    }
    if (!w) return -1;
    VkShaderModuleCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = (size_t)n * 4u, .pCode = w };
    if (pvkCreateShaderModule(s_vk.device, &ci, NULL, out) != VK_SUCCESS) { *out = VK_NULL_HANDLE; return -1; }
    s_sc.hits++;
    return 0;
}
/* vk_eng_pipeline_create_body: the pipeline's modules without its text. 0 = made (P->key as vk_eng_translate leaves them) */
static int vk_ta_modules(const vk_ta_ent* e, vk_eng_pipe* P)
{
    const uint64_t t0 = PS3_FT_ON() ? ps3_ft_now() : 0;
    if (!vk_ta_module(e->kv, &P->vs) && !vk_ta_module(e->kf, &P->fs) && (!e->sbl || !vk_ta_module(e->kn, &P->fs_neg))) {
        P->key[0] = e->kv; P->key[1] = e->kf; P->key_ok |= 3u;
        if (e->sbl) { P->key[2] = e->kn; P->key_ok |= 4u; }
        s_ta.modules++;
        if (t0) ps3_ft_span(PS3_FT_COMPILE, 1u, 1u, 1u, t0, ps3_ft_now());
        return 0;
    }
    if (P->vs) { pvkDestroyShaderModule(s_vk.device, P->vs, NULL); P->vs = VK_NULL_HANDLE; }
    if (P->fs) { pvkDestroyShaderModule(s_vk.device, P->fs, NULL); P->fs = VK_NULL_HANDLE; }
    return -1;
}
static void vk_ta_stats(void)
{
    if (s_ta.ready)
        VK_LOG("[ahead] shader texts: %llu pipelines took the title's, %llu of them their modules by key; %llu made their own\n",
               s_ta.taken, s_ta.modules, s_ta.none);
}
