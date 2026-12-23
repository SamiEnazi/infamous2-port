/*
 * ps3recomp - HLSL -> SPIR-V for the Vulkan backend
 *
 * The RSX decompilers emit HLSL. The Metal backend lowers it HLSL -> SPIR-V ->
 * MSL (rsx_shader_msl.cpp); Vulkan consumes SPIR-V directly, so this stops
 * one step earlier and needs glslang only, not spirv-cross. Without glslang
 * the module compiles to a stub that reports itself unavailable, and the
 * Vulkan backend stays on its fixed-function path.
 *
 * Binding contract, which the Vulkan backend relies on (all in set 0). Vulkan
 * has one binding namespace per set where MSL has three, so the register
 * classes are moved apart:
 *   register(bN)  ->  binding N                          (VPConst 0, PSConstants 1)
 *   register(tN)  ->  binding RSX_SPIRV_TEXTURE_BINDING + N
 *   register(sN)  ->  binding RSX_SPIRV_SAMPLER_BINDING + N
 * The fragment decompiler's `Texture2D rsx_tex[16] : register(t0)` is one
 * binding holding an array of 16, and `SamplerState rsx_samp[16]` likewise.
 * Vertex-texture units (t16..t19) land on TEXTURE_BINDING + 16..19.
 *
 * Locations are numbered in declaration order (TProgram::mapIO). The vertex
 * decompiler always declares ATTR0..ATTR15 in order, so vertex input
 * location n is RSX attribute n; both decompilers declare the varyings in the
 * same order, so the stages link.
 *
 * The vertex stage's position is flipped in Y: the decompiled HLSL writes
 * D3D clip space (+y up), and Vulkan's framebuffer has +y down. Depth needs
 * nothing -- the viewport epilogue already maps GL clip z to [0, 1].
 */

#ifndef PS3RECOMP_RSX_SHADER_SPIRV_H
#define PS3RECOMP_RSX_SHADER_SPIRV_H

#include "ps3emu/ps3types.h"
#include "rsx_shader_msl.h"   /* RSX_SHADER_STAGE_VERTEX / _FRAGMENT */

#ifdef __cplusplus
extern "C" {
#endif

#define RSX_SPIRV_VPCONST_BINDING  0u
#define RSX_SPIRV_PSCONST_BINDING  1u
#define RSX_SPIRV_TEXTURE_BINDING  16u
#define RSX_SPIRV_SAMPLER_BINDING  48u

/* 1 when built with glslang, 0 when the stub is in. */
int rsx_hlsl_to_spirv_available(void);

/* 1: every module rsx_hlsl_to_spirv writes from now on declares
 * SignedZeroInfNanPreserve for 32-bit floats (SPV_KHR_float_controls), so
 * the driver may not assume the guest programs never see a NaN or an
 * infinity -- their `x == x` guards and NaN-flushing clamps then stay in.
 * Only for a device that enabled VK_KHR_shader_float_controls and reports
 * shaderSignedZeroInfNanPreserveFloat32. Set before the first translation
 * (the shader cache's fingerprint canaries go through the same path, so
 * the setting is part of every cache key). The GLSL passes are untouched. */
void rsx_spirv_set_nan_preserve(int on);

/* 1: every module rsx_hlsl_to_spirv writes from now on also declares
 * DenormPreserve for 32-bit floats, 2: DenormFlushToZero, 0: neither (the
 * driver's own choice). Same rules as rsx_spirv_set_nan_preserve: only for a
 * device that enabled VK_KHR_shader_float_controls and reports the matching
 * shaderDenorm*Float32 property; set before the first translation (part of
 * every cache key through the fingerprint canaries). GitHub #27 test switch
 * PS3RECOMP_VK_DENORM. */
void rsx_spirv_set_denorm(int mode);

/* Translate one HLSL shader whose entry point is `main` into SPIR-V 1.0 for a
 * Vulkan 1.0 client.
 *   hlsl      : NUL-terminated HLSL, as the decompilers emit it.
 *   stage     : RSX_SHADER_STAGE_VERTEX or RSX_SHADER_STAGE_FRAGMENT.
 *   words     : receives the SPIR-V, max_words 32-bit words at most.
 *   out_words : receives the word count.
 *   log       : receives a diagnostic on failure (may be NULL).
 * Returns 0 on success, -1 on failure (bad input, a front-end error, an
 * output buffer too small, or the stub). */
int rsx_hlsl_to_spirv(const char* hlsl, int stage,
                      u32* words, u32 max_words, u32* out_words,
                      char* log, u32 log_size);

/* (city-ahead) How many programs of either language were translated in this process, whoever asked: what the summary of a
 * session checks the shader lists with. Any thread. */
unsigned rsx_spirv_translated(void);

/* Compile one GLSL shader (`#version 450`, entry point `main`) into SPIR-V
 * 1.0 for a Vulkan 1.0 client: the backend's own full-screen passes (the GPU
 * light pass, SSAO, depth decode), which are written in GLSL rather than run
 * through the decompilers. None of the HLSL contract above applies: the
 * source names its own sets, bindings and locations, nothing is shifted and
 * nothing is flipped. Same arguments and return value as rsx_hlsl_to_spirv;
 * the stub (no glslang) fails. */
#define RSX_SHADER_STAGE_COMPUTE 2   /* [up] rsx_glsl_to_spirv only: FSR 2's passes (vk_fsr2.inc) */
int rsx_glsl_to_spirv(const char* glsl, int stage,
                      u32* words, u32 max_words, u32* out_words,
                      char* log, u32 log_size);

/* (hitch20) The backend's own programs compiled ahead. Each used to be compiled by the draw call that first needed it:
 * the anti-aliasing, the sharpening and the ambient shading alone held the first picture of the world for 30-45 ms.
 *   rsx_glsl_ahead        puts one source (copied) on the list; the same source again: nothing
 *   rsx_glsl_ahead_start  compiles the list on one background thread, in the order it was made
 *   rsx_glsl_ahead_ready  1 = rsx_glsl_to_spirv of it does not wait or compile now (or nobody will: not on the list)
 * rsx_glsl_to_spirv takes what is ready, waits for the rest of what is being compiled, and compiles itself what the
 * thread has not begun or could not do. Any thread. */
void rsx_glsl_ahead(const char* glsl, int stage);
int  rsx_glsl_ahead_start(void);
int  rsx_glsl_ahead_ready(const char* glsl, int stage);
void rsx_glsl_ahead_stats(unsigned* n, unsigned* ready, unsigned long long* hits, unsigned long long* waited,
                          unsigned long long* own);

#ifdef __cplusplus
}
#endif

#endif /* PS3RECOMP_RSX_SHADER_SPIRV_H */
