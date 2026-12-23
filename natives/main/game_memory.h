/* The game's own data, as the PC code in this folder reads and writes it.
 *
 * The game keeps its objects in the PS3's format: big-endian, pointers of 32 bits ("guest addresses"), at
 * vm_base + address. The PC code works on plain host values (uint32_t, float, __m128) and converts where it
 * loads and stores, nowhere else.
 *
 * A store of a word to a page the engine watches (SPU reservations, the table of contents, the null page) has
 * to go through the engine: g_ppu_st_pmap holds 1 for every page that needs nothing. */
#pragma once
#include <stdint.h>
#include <string.h>
#include <immintrin.h>

#include "ppu_recomp.h"             /* the registers (ppu_context) and the engine's side of game memory, as the translated code sees them */
#include "ps3emu/ppu_hooks.h"

extern "C" uint64_t g_ppu_icall_tbl[8192];
extern "C" void ps3_indirect_call(ppu_context* ctx);      /* (a macro in the module build: one declaration a line, no block) */

#define PC_INLINE static inline __attribute__((always_inline))

extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);      /* a translated function that ends with a jump leaves the target here */

namespace game {

typedef uint32_t Addr;
typedef __m128 Vec;                 /* x, y, z, w in lanes 0..3, host floats */

/* ---- scalars ---- */
PC_INLINE uint8_t load8(Addr a) { return *(volatile const uint8_t*)(vm_base + a); }
PC_INLINE uint32_t load32(Addr a) { uint32_t v; memcpy(&v, vm_base + a, 4); return __builtin_bswap32(v); }
PC_INLINE float loadFloat(Addr a) { const uint32_t v = load32(a); float f; memcpy(&f, &v, 4); return f; }
PC_INLINE void store32(Addr a, uint32_t v)
{
    if (__builtin_expect(g_ppu_st_pmap[a >> 12] == 1, 1)) {
        v = __builtin_bswap32(v);
        memcpy(vm_base + a, &v, 4);
        __atomic_signal_fence(__ATOMIC_SEQ_CST);
        if (__builtin_expect(__atomic_load_n(&g_ppu_st_pmap[a >> 12], __ATOMIC_RELAXED) != 1, 0)) ppu_store_pm_recheck(a, 4);
        return;
    }
    ppu_lean_st32(a, v);
}
PC_INLINE void store8(Addr a, uint8_t v)
{
    if (__builtin_expect(g_ppu_st_pmap[a >> 12] == 1, 1)) {
        __atomic_store_n(vm_base + a, v, __ATOMIC_RELAXED);
        __atomic_signal_fence(__ATOMIC_SEQ_CST);
        if (__builtin_expect(__atomic_load_n(&g_ppu_st_pmap[a >> 12], __ATOMIC_RELAXED) != 1, 0)) ppu_store_pm_recheck(a, 1);
        return;
    }
    ppu_lean_st8(a, v);
}
PC_INLINE void storeFloat(Addr a, float f) { uint32_t v; memcpy(&v, &f, 4); store32(a, v); }

/* a block of words (at most a page of 4 KB) */
PC_INLINE void storeWords(Addr a, const uint32_t* w, uint32_t n)
{
    const uint32_t first = a >> 12, last = (a + 4 * n - 1) >> 12;
    if (__builtin_expect(g_ppu_st_pmap[first] == 1 && g_ppu_st_pmap[last] == 1, 1)) {
        for (uint32_t k = 0; k < n; k++) { const uint32_t v = __builtin_bswap32(w[k]); memcpy(vm_base + a + 4 * k, &v, 4); }
        __atomic_signal_fence(__ATOMIC_SEQ_CST);
        if (__builtin_expect(__atomic_load_n(&g_ppu_st_pmap[first], __ATOMIC_RELAXED) != 1 || __atomic_load_n(&g_ppu_st_pmap[last], __ATOMIC_RELAXED) != 1, 0))
            ppu_store_pm_recheck(a, 4 * n);
        return;
    }
    for (uint32_t k = 0; k < n; k++) ppu_lean_st32(a + 4 * k, w[k]);
}
/* this data is needed soon */
PC_INLINE void prefetch(Addr a) { _mm_prefetch((const char*)(vm_base + a), _MM_HINT_T0); }

/* ---- vectors (16-byte aligned in the game's data) ---- */
PC_INLINE __m128i swapWords(__m128i v)
{
    return _mm_shuffle_epi8(v, _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12));
}
PC_INLINE Vec loadVec(Addr a)
{
    return _mm_castsi128_ps(swapWords(_mm_loadu_si128((const __m128i*)(vm_base + (a & ~15u)))));
}
PC_INLINE void storeVec(Addr a, Vec v)
{
    _mm_storeu_si128((__m128i*)(vm_base + (a & ~15u)), swapWords(_mm_castps_si128(v)));
}

/* ---- the registers a function gets its arguments in and gives its result in ---- */
PC_INLINE uint32_t argInt(const ppu_context* c, int r) { return (uint32_t)c->gpr[r]; }
PC_INLINE Vec argVec(const ppu_context* c, int v)
{
    return _mm_castsi128_ps(swapWords(_mm_loadu_si128((const __m128i*)&c->vr[v])));
}
PC_INLINE void returnInt(ppu_context* c, int32_t v) { c->gpr[3] = (uint64_t)(int64_t)v; }
PC_INLINE void returnAddr(ppu_context* c, Addr v) { c->gpr[3] = v; }
PC_INLINE void returnVec(ppu_context* c, Vec v)
{
    _mm_storeu_si128((__m128i*)&c->vr[2], swapWords(_mm_castps_si128(v)));
}

/* ---- calling a method the game still runs itself ---- */

/* Room on the game's stack for the out parameters of such calls (their addresses are guest addresses). */
struct StackFrame {
    ppu_context* c;
    uint64_t old;
    StackFrame(ppu_context* ctx, uint32_t bytes) : c(ctx), old(ctx->gpr[1])
    {
        c->gpr[1] = old - (0x70 + bytes);
        store32((Addr)c->gpr[1], 0);                      /* the back chain, for stack dumps */
        store32((Addr)c->gpr[1] + 4, (uint32_t)old);
    }
    ~StackFrame() { c->gpr[1] = old; }
    Addr room() const { return (Addr)c->gpr[1] + 0x70; }  /* above the area the callee may use */
};

/* A C++ virtual method of a game object: vtable slot -> descriptor {code, the module's table of contents} */
struct Method { uint32_t code, toc; };
PC_INLINE Method method(Addr object, uint32_t slot)
{
    const Addr desc = load32(load32(object) + slot);
    return Method{load32(desc), load32(desc + 4)};
}
/* the translated function a hook stands for, and the functions it jumps on to at its end */
PC_INLINE void runBody(ppu_context* c, ppu_hook_body body)
{
    body(c);
    while (__builtin_expect(g_trampoline_fn != 0, 0)) {
        void (*next)(void*) = g_trampoline_fn;
        g_trampoline_fn = 0;
        next(c);
    }
}
/* Check passes (PS3_PC_MAIN1_CHECK) run on the real context and put it back after (*c = entry), never on a copy. The
 * engine's indirect call (ps3_indirect_call) makes the context it runs on the thread's active one (g_active_ctx) and does
 * not put the old one back, and stwcx. (ppu_stwcx32) checks the reservation of the ACTIVE context, not of the one the
 * code runs on. So a pass on a copy that made an indirect call left the active context pointing at the dead copy, and
 * the next lwarx / stwcx. loop on the real one failed forever before any indirect call set it right (2026-12-22: the
 * whole-table check runs' freeze, the frame allocator 0x49D448 under 0x4A1E30, after the dry passes of
 * entity_draw_children, object_cull and shadow_casters); a lwarx loop on a copy while the real one is active fails the
 * same way. Outside check mode no code runs on a copy. */
/* runs it: the arguments are in gpr[3..] already. returnAddress = where the game's own call site returns to
 * (diagnostics and a few engine hooks look at it). */
void call(ppu_context* c, Method m, uint32_t returnAddress);

}   /* namespace game */
