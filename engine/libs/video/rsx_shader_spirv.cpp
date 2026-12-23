/*
 * ps3recomp - HLSL -> SPIR-V through glslang, for the Vulkan backend
 *
 * See rsx_shader_spirv.h for the binding contract. The front end is driven
 * exactly as rsx_shader_msl.cpp drives it (C++ API for setEntryPoint, Vulkan
 * rules, auto-mapped bindings and locations, then mapIO, legalized SPIR-V),
 * with three differences, all because the output goes to a Vulkan driver
 * rather than to spirv-cross:
 *
 *   - Vulkan 1.0 client, SPIR-V 1.0: the backend creates a 1.0 instance and
 *     promises to run on 1.0-level drivers. (The MSL path targets 1.3 because
 *     that is spirv-cross's floor, not a driver's.)
 *   - Texture and sampler registers are shifted apart (setShiftBinding),
 *     because Vulkan has one binding namespace per set.
 *   - The vertex stage flips Y (setInvertY): D3D clip space is +y up.
 */

#include <cstdlib>
#include "rsx_shader_spirv.h"

#include <stdio.h>
#include <string.h>

#if defined(PS3RECOMP_HAVE_SPIRV_TRANSLATION)

#include <glslang/Public/ShaderLang.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/SPIRV/GlslangToSpv.h>

#include <vector>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

namespace {

void put_log(char* log, u32 log_size, const char* what, const char* detail)
{
    if (!log || log_size == 0) return;
    snprintf(log, log_size, "%s%s%s", what ? what : "",
             (what && detail && *detail) ? ": " : "", detail ? detail : "");
}

bool glslang_ready()
{
    static const bool inited = glslang::InitializeProcess();   /* once, whichever thread comes first */
    return inited;
}

/* rsx_spirv_set_nan_preserve / rsx_spirv_set_denorm: see rsx_shader_spirv.h. */
int g_nan_preserve = 0;
int g_denorm = 0;      /* 0 none, 1 DenormPreserve, 2 DenormFlushToZero (fp32) */

/* Declare the fp32 float-controls execution modes asked for --
 * SignedZeroInfNanPreserve (g_nan_preserve) and DenormPreserve or
 * DenormFlushToZero (g_denorm) -- on every entry point (SPV_KHR_float_controls;
 * SPIR-V 1.0 needs the extension named). In the module's section order: the
 * capabilities after the last OpCapability, the extension after them
 * (OpExtension comes before OpExtInstImport), the execution modes after the
 * last OpEntryPoint (before any existing OpExecutionMode, which is also
 * allowed). A mode whose capability the module already has is left alone.
 * False on a module this does not understand (left as it was). */
bool add_float_controls(std::vector<unsigned int>& m)
{
    enum { OpExtension = 10, OpCapability = 17, OpEntryPoint = 15, OpExecutionMode = 16 };
    /* capability, execution mode */
    enum { CapSZINP = 4466, ModeSZINP = 4461, CapDenormPreserve = 4464, ModeDenormPreserve = 4459,
           CapDenormFTZ = 4465, ModeDenormFTZ = 4460 };
    unsigned want[2][2]; int nwant = 0;
    if (g_nan_preserve) { want[nwant][0] = CapSZINP; want[nwant][1] = ModeSZINP; nwant++; }
    if (g_denorm == 1)  { want[nwant][0] = CapDenormPreserve; want[nwant][1] = ModeDenormPreserve; nwant++; }
    if (g_denorm == 2)  { want[nwant][0] = CapDenormFTZ; want[nwant][1] = ModeDenormFTZ; nwant++; }
    if (!nwant) return true;
    if (m.size() < 5 || m[0] != 0x07230203u) return false;
    size_t cap_end = 0, ep_end = 0;
    std::vector<unsigned int> entries;
    for (size_t i = 5; i < m.size();) {
        const unsigned op = m[i] & 0xFFFFu, n = m[i] >> 16;
        if (n == 0 || i + n > m.size()) return false;
        if (op == OpCapability) {
            for (int k = 0; k < nwant; k++)
                if (n >= 2 && m[i + 1] == want[k][0]) want[k][0] = 0;   /* already there */
            cap_end = i + n;
        } else if (op == OpEntryPoint) {
            if (n < 3) return false;
            entries.push_back(m[i + 2]);
            ep_end = i + n;
        } else if (op != OpExtension && op != 11 /* OpExtInstImport */ && op != 14 /* OpMemoryModel */ &&
                   op != OpExecutionMode) {
            break;   /* past the module's head */
        }
        i += n;
    }
    int nadd = 0;
    for (int k = 0; k < nwant; k++) {
        if (!want[k][0]) continue;
        want[nadd][0] = want[k][0]; want[nadd][1] = want[k][1]; nadd++;
    }
    if (!nadd) return true;
    if (!cap_end || !ep_end || entries.empty() || cap_end > ep_end) return false;
    static const char ext[] = "SPV_KHR_float_controls";          /* 22 chars + NUL: 6 words */
    std::vector<unsigned int> ext_ins(1 + (sizeof ext + 3) / 4, 0u);
    ext_ins[0] = ((unsigned)ext_ins.size() << 16) | OpExtension;
    memcpy(&ext_ins[1], ext, sizeof ext);
    std::vector<unsigned int> out;
    out.reserve(m.size() + 2u * (unsigned)nadd + ext_ins.size() + 4u * (unsigned)nadd * entries.size());
    out.insert(out.end(), m.begin(), m.begin() + (long)cap_end);
    for (int k = 0; k < nadd; k++) { out.push_back((2u << 16) | OpCapability); out.push_back(want[k][0]); }
    out.insert(out.end(), ext_ins.begin(), ext_ins.end());
    out.insert(out.end(), m.begin() + (long)cap_end, m.begin() + (long)ep_end);
    for (unsigned id : entries)
        for (int k = 0; k < nadd; k++) {
            out.push_back((4u << 16) | OpExecutionMode); out.push_back(id);
            out.push_back(want[k][1]); out.push_back(32u);
        }
    out.insert(out.end(), m.begin() + (long)ep_end, m.end());
    m.swap(out);
    return true;
}

} // namespace

extern "C" void rsx_spirv_set_nan_preserve(int on) { g_nan_preserve = on ? 1 : 0; }
extern "C" void rsx_spirv_set_denorm(int mode) { g_denorm = (mode == 1 || mode == 2) ? mode : 0; }

extern "C" int rsx_hlsl_to_spirv_available(void) { return 1; }

/* (city-ahead) every program this process has had translated, whoever asked and in whatever language */
static std::atomic<unsigned> g_translated{0};
extern "C" unsigned rsx_spirv_translated(void) { return g_translated.load(std::memory_order_relaxed); }

extern "C" int rsx_hlsl_to_spirv(const char* hlsl, int stage,
                                 u32* words, u32 max_words, u32* out_words,
                                 char* log, u32 log_size)
{
    if (out_words) *out_words = 0;
    if (!hlsl || !words || !out_words || max_words == 0) {
        put_log(log, log_size, "bad arguments", nullptr);
        return -1;
    }
    if (stage != RSX_SHADER_STAGE_VERTEX && stage != RSX_SHADER_STAGE_FRAGMENT) {
        put_log(log, log_size, "unknown shader stage", nullptr);
        return -1;
    }
    if (!glslang_ready()) {
        put_log(log, log_size, "glslang::InitializeProcess failed", nullptr);
        return -1;
    }
    g_translated++;

    const EShLanguage lang = (stage == RSX_SHADER_STAGE_VERTEX) ? EShLangVertex
                                                                : EShLangFragment;
    const EShMessages msgs =
        (EShMessages)(EShMsgSpvRules | EShMsgVulkanRules | EShMsgReadHlsl);

    glslang::TShader shader(lang);
    const char* strings[1] = { hlsl };
    shader.setStrings(strings, 1);
    shader.setEnvInput(glslang::EShSourceHlsl, lang, glslang::EShClientVulkan, 100);
    shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_0);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
    /* SPIR-V FragCoord.w is 1/w (FXC's SV_POSITION.w is w): tells the FP
     * decompiler's _rsx_inv_w helper which one it gets. */
    /* PS3RECOMP_FRAGCOORD_W=w: treat the fragment position's w as the clip w
     * (the decompiler then emits 1/w) instead of its reciprocal -- a switch
     * to settle which one this stage's position carries, by looking. */
    { static int rcp = -1; if (rcp < 0) { const char* e = getenv("PS3RECOMP_FRAGCOORD_W"); rcp = (e && *e == 'w') ? 0 : 1; }
      if (rcp) shader.setPreamble("#define RSX_FRAGCOORD_W_IS_RCP 1\n"); }
    shader.setEntryPoint("main");
    shader.setAutoMapBindings(true);
    shader.setAutoMapLocations(true);
    shader.setShiftBinding(glslang::EResTexture, RSX_SPIRV_TEXTURE_BINDING);
    shader.setShiftBinding(glslang::EResSampler, RSX_SPIRV_SAMPLER_BINDING);
    if (lang == EShLangVertex) shader.setInvertY(true);

    if (!shader.parse(GetDefaultResources(), 100, false, msgs)) {
        put_log(log, log_size, "HLSL parse", shader.getInfoLog());
        return -1;
    }
    glslang::TProgram program;
    program.addShader(&shader);
    if (!program.link(msgs)) {
        put_log(log, log_size, "HLSL link", program.getInfoLog());
        return -1;
    }
    if (!program.mapIO()) {
        put_log(log, log_size, "HLSL io map", program.getInfoLog());
        return -1;
    }

    std::vector<unsigned int> spirv;
    spv::SpvBuildLogger logger;
    glslang::SpvOptions opts;
    opts.disableOptimizer = false;     /* run the HLSL legalization passes */
    glslang::GlslangToSpv(*program.getIntermediate(lang), spirv, &logger, &opts);
    if (spirv.empty()) {
        put_log(log, log_size, "SPIR-V generation", logger.getAllMessages().c_str());
        return -1;
    }
    if ((g_nan_preserve || g_denorm) && !add_float_controls(spirv)) {
        put_log(log, log_size, "SPIR-V float controls", "unexpected module head");
        return -1;
    }
    if (spirv.size() > max_words) {
        char n[64];
        snprintf(n, sizeof n, "%zu words, room for %u", spirv.size(), max_words);
        put_log(log, log_size, "SPIR-V output too large", n);
        return -1;
    }
    memcpy(words, spirv.data(), spirv.size() * sizeof(u32));
    *out_words = (u32)spirv.size();
    return 0;
}

/* The backend's own GLSL passes. Same front end and targets as above, without
 * the HLSL-only parts: no binding shifts or auto-mapping (the source is
 * explicit), no Y flip (the passes are full-screen triangles that only read
 * gl_FragCoord), no fragcoord preamble. The legalisation passes are an HLSL
 * matter, so the SPIR-V goes to the driver as glslang wrote it -- which also
 * keeps every NoContraction (`precise`) decoration exactly where the source
 * put it. */
static int glsl_compile(const char* glsl, int stage, std::vector<unsigned int>& spirv, char* log, u32 log_size)
{
    if (!glslang_ready()) {
        put_log(log, log_size, "glslang::InitializeProcess failed", nullptr);
        return -1;
    }
    g_translated++;

    const EShLanguage lang = (stage == RSX_SHADER_STAGE_VERTEX) ? EShLangVertex
                           : (stage == RSX_SHADER_STAGE_COMPUTE) ? EShLangCompute   /* [up] FSR 2's passes */
                                                                 : EShLangFragment;
    const EShMessages msgs = (EShMessages)(EShMsgSpvRules | EShMsgVulkanRules);

    glslang::TShader shader(lang);
    const char* strings[1] = { glsl };
    shader.setStrings(strings, 1);
    shader.setEnvInput(glslang::EShSourceGlsl, lang, glslang::EShClientVulkan, 100);
    shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_0);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
    shader.setEntryPoint("main");

    if (!shader.parse(GetDefaultResources(), 450, false, msgs)) {
        put_log(log, log_size, "GLSL parse", shader.getInfoLog());
        return -1;
    }
    glslang::TProgram program;
    program.addShader(&shader);
    if (!program.link(msgs)) {
        put_log(log, log_size, "GLSL link", program.getInfoLog());
        return -1;
    }

    spv::SpvBuildLogger logger;
    glslang::SpvOptions opts;
    opts.disableOptimizer = true;
    spirv.clear();
    glslang::GlslangToSpv(*program.getIntermediate(lang), spirv, &logger, &opts);
    if (spirv.empty()) {
        put_log(log, log_size, "SPIR-V generation", logger.getAllMessages().c_str());
        return -1;
    }
    return 0;
}

/* (hitch20) The backend's own programs compiled ahead (rsx_shader_spirv.h). Everything here is made once and never
 * destroyed: the thread may still be inside a compile when the process ends. */
namespace {
struct glsl_ahead {
    std::string src;
    int stage;
    int st;                                  /* 0 waits, 1 being compiled, 2 ready, 3 failed (the caller compiles, for the log) */
    std::vector<unsigned int> words;
};
struct glsl_ahead_table {
    std::mutex mx;
    std::condition_variable cv;
    std::vector<glsl_ahead*> e;
    size_t next = 0;
    bool running = false;
    unsigned long long hits = 0, waited = 0, own = 0;
};
glsl_ahead_table& glsl_ahead_tab()
{
    static glsl_ahead_table* const t = new glsl_ahead_table;
    return *t;
}
glsl_ahead* glsl_ahead_find(glsl_ahead_table& t, const char* src, int stage)      /* t.mx held */
{
    const size_t n = strlen(src);
    for (glsl_ahead* a : t.e)
        if (a->stage == stage && a->src.size() == n && !memcmp(a->src.data(), src, n)) return a;
    return nullptr;
}
void glsl_ahead_run()
{
    glsl_ahead_table& t = glsl_ahead_tab();
    unsigned done = 0;
    unsigned long long us_sum = 0;
    std::unique_lock<std::mutex> lk(t.mx);
    for (;;) {
        while (t.next < t.e.size() && t.e[t.next]->st != 0) t.next++;
        if (t.next >= t.e.size()) break;
        glsl_ahead* const a = t.e[t.next++];
        a->st = 1;
        lk.unlock();
        const auto t0 = std::chrono::steady_clock::now();
        const int rc = glsl_compile(a->src.c_str(), a->stage, a->words, nullptr, 0);
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
        lk.lock();
        done++;
        us_sum += (unsigned long long)us;
        a->st = rc == 0 ? 2 : 3;
        t.cv.notify_all();
    }
    t.running = false;
    fprintf(stderr, "[ahead] %u of the port's own shader programs compiled on a background thread (%llu ms of its time), %u on the list\n",
            done, us_sum / 1000ull, (unsigned)t.e.size());
}
/* a stack as the pipeline workers have: the front end recurses deeply */
#ifdef _WIN32
DWORD WINAPI glsl_ahead_thread(LPVOID) { glsl_ahead_run(); return 0; }
bool glsl_ahead_spawn()
{
    HANDLE h = CreateThread(NULL, 4u << 20, glsl_ahead_thread, NULL, CREATE_SUSPENDED, NULL);
    if (!h) return false;
    SetThreadPriority(h, THREAD_PRIORITY_BELOW_NORMAL);
    ResumeThread(h);
    CloseHandle(h);
    return true;
}
#else
void* glsl_ahead_thread(void*) { glsl_ahead_run(); return nullptr; }
bool glsl_ahead_spawn()
{
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 4u << 20);
    const int rc = pthread_create(&t, &at, glsl_ahead_thread, nullptr);
    pthread_attr_destroy(&at);
    if (rc) return false;
    pthread_detach(t);
    return true;
}
#endif
} /* namespace */

extern "C" void rsx_glsl_ahead(const char* glsl, int stage)
{
    if (!glsl || !*glsl) return;
    glsl_ahead_table& t = glsl_ahead_tab();
    std::lock_guard<std::mutex> lk(t.mx);
    if (t.e.size() >= 512u || glsl_ahead_find(t, glsl, stage)) return;
    glsl_ahead* a = new glsl_ahead{ std::string(glsl), stage, 0, {} };
    t.e.push_back(a);
}
extern "C" int rsx_glsl_ahead_start(void)
{
    glsl_ahead_table& t = glsl_ahead_tab();
    std::lock_guard<std::mutex> lk(t.mx);
    if (t.running || t.next >= t.e.size()) return 0;
    t.running = glsl_ahead_spawn();
    return t.running ? 0 : -1;
}
extern "C" int rsx_glsl_ahead_ready(const char* glsl, int stage)
{
    if (!glsl) return 1;
    glsl_ahead_table& t = glsl_ahead_tab();
    std::lock_guard<std::mutex> lk(t.mx);
    const glsl_ahead* const a = glsl_ahead_find(t, glsl, stage);
    return !a || a->st >= 2 || !t.running;
}
extern "C" void rsx_glsl_ahead_stats(unsigned* n, unsigned* ready, unsigned long long* hits, unsigned long long* waited,
                                     unsigned long long* own)
{
    glsl_ahead_table& t = glsl_ahead_tab();
    std::lock_guard<std::mutex> lk(t.mx);
    unsigned r = 0;
    for (const glsl_ahead* a : t.e) r += a->st == 2;
    if (n) *n = (unsigned)t.e.size();
    if (ready) *ready = r;
    if (hits) *hits = t.hits;
    if (waited) *waited = t.waited;
    if (own) *own = t.own;
}

extern "C" int rsx_glsl_to_spirv(const char* glsl, int stage,
                                 u32* words, u32 max_words, u32* out_words,
                                 char* log, u32 log_size)
{
    if (out_words) *out_words = 0;
    if (!glsl || !words || !out_words || max_words == 0) {
        put_log(log, log_size, "bad arguments", nullptr);
        return -1;
    }
    if (stage != RSX_SHADER_STAGE_VERTEX && stage != RSX_SHADER_STAGE_FRAGMENT &&
        stage != RSX_SHADER_STAGE_COMPUTE) {
        put_log(log, log_size, "unknown shader stage", nullptr);
        return -1;
    }
    /* (hitch20) compiled ahead: its words; being compiled right now: the rest of that; not begun: here, now (and kept) */
    glsl_ahead* mine = nullptr;
    {
        glsl_ahead_table& t = glsl_ahead_tab();
        std::unique_lock<std::mutex> lk(t.mx);
        glsl_ahead* const a = t.e.empty() ? nullptr : glsl_ahead_find(t, glsl, stage);
        if (a && a->st == 1) { t.waited++; t.cv.wait(lk, [a] { return a->st != 1; }); }
        if (a && a->st == 2 && a->words.size() <= max_words) {
            memcpy(words, a->words.data(), a->words.size() * sizeof(u32));
            *out_words = (u32)a->words.size();
            t.hits++;
            return 0;
        }
        if (a && a->st == 0) { a->st = 1; mine = a; }        /* the thread leaves it out */
        t.own++;
    }
    std::vector<unsigned int> spirv;
    const int rc = glsl_compile(glsl, stage, spirv, log, log_size);
    if (mine) {
        glsl_ahead_table& t = glsl_ahead_tab();
        std::lock_guard<std::mutex> lk(t.mx);
        if (!rc) mine->words = spirv;
        mine->st = rc ? 3 : 2;
        t.cv.notify_all();
    }
    if (rc) return -1;
    if (spirv.size() > max_words) {
        char n[64];
        snprintf(n, sizeof n, "%zu words, room for %u", spirv.size(), max_words);
        put_log(log, log_size, "SPIR-V output too large", n);
        return -1;
    }
    memcpy(words, spirv.data(), spirv.size() * sizeof(u32));
    *out_words = (u32)spirv.size();
    return 0;
}

#else /* !PS3RECOMP_HAVE_SPIRV_TRANSLATION */

extern "C" void rsx_spirv_set_nan_preserve(int on) { (void)on; }
extern "C" void rsx_spirv_set_denorm(int mode) { (void)mode; }

extern "C" int rsx_hlsl_to_spirv_available(void) { return 0; }
extern "C" unsigned rsx_spirv_translated(void) { return 0; }

extern "C" int rsx_hlsl_to_spirv(const char* hlsl, int stage,
                                 u32* words, u32 max_words, u32* out_words,
                                 char* log, u32 log_size)
{
    (void)hlsl; (void)stage; (void)words; (void)max_words;
    if (out_words) *out_words = 0;
    if (log && log_size)
        snprintf(log, log_size, "HLSL -> SPIR-V translation not built (glslang not found)");
    return -1;
}

extern "C" int rsx_glsl_to_spirv(const char* glsl, int stage,
                                 u32* words, u32 max_words, u32* out_words,
                                 char* log, u32 log_size)
{
    (void)glsl; (void)stage; (void)words; (void)max_words;
    if (out_words) *out_words = 0;
    if (log && log_size)
        snprintf(log, log_size, "GLSL -> SPIR-V compilation not built (glslang not found)");
    return -1;
}

extern "C" void rsx_glsl_ahead(const char* glsl, int stage) { (void)glsl; (void)stage; }
extern "C" int rsx_glsl_ahead_start(void) { return 0; }
extern "C" int rsx_glsl_ahead_ready(const char* glsl, int stage) { (void)glsl; (void)stage; return 1; }
extern "C" void rsx_glsl_ahead_stats(unsigned* n, unsigned* ready, unsigned long long* hits, unsigned long long* waited,
                                     unsigned long long* own)
{
    if (n) *n = 0;
    if (ready) *ready = 0;
    if (hits) *hits = 0;
    if (waited) *waited = 0;
    if (own) *own = 0;
}

#endif
