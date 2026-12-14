/*
 * ps3recomp - guest memory accesses with the Cell's single-copy atomicity.
 *
 * On Cell an aligned load or store of up to 8 bytes is single-copy atomic:
 * another PPU thread or an SPU's DMA sees all of it or none of it. Guest code
 * depends on that -- a spin flag read with a plain lwz while another thread
 * stores it, a lock-free fast path reading a word a peer updates -- and does
 * not wrap those accesses in anything. Emulated with memcpy they are C data
 * races: undefined behaviour the compiler may tear, merge or cache, and what
 * ThreadSanitizer reports on every SPURS suite.
 *
 * These helpers do aligned 1/2/4/8-byte guest accesses as relaxed atomics
 * (the same single instruction on x86-64 and ARM64, so no cost) and fall back
 * to memcpy only when the address is misaligned, where the guest access was
 * not atomic either. Bulk copies (DMA, a 128-byte reservation line) move whole
 * aligned doublewords atomically, which is at least as strong as the MFC.
 * Values stay in guest (big-endian) byte order; callers byte-swap.
 */
#ifndef PS3RECOMP_GUEST_MEM_ATOMIC_H
#define PS3RECOMP_GUEST_MEM_ATOMIC_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#if (defined(__x86_64__) || defined(_M_X64)) && defined(__SSE2__)
#  include <emmintrin.h>   /* (jw3) gm_copy_to_desc16 */
#endif

#define GM_RELAXED __ATOMIC_RELAXED

static inline uint8_t gm_load8(const uint8_t* p)
{
    return __atomic_load_n(p, GM_RELAXED);
}
static inline uint16_t gm_load16(const uint8_t* p)
{
    if (((uintptr_t)p & 1u) == 0) return __atomic_load_n((const uint16_t*)p, GM_RELAXED);
    uint16_t v; memcpy(&v, p, 2); return v;
}
static inline uint32_t gm_load32(const uint8_t* p)
{
    if (((uintptr_t)p & 3u) == 0) return __atomic_load_n((const uint32_t*)p, GM_RELAXED);
    uint32_t v; memcpy(&v, p, 4); return v;
}
static inline uint64_t gm_load64(const uint8_t* p)
{
    if (((uintptr_t)p & 7u) == 0) return __atomic_load_n((const uint64_t*)p, GM_RELAXED);
    uint64_t v; memcpy(&v, p, 8); return v;
}

static inline void gm_store8(uint8_t* p, uint8_t v)
{
    __atomic_store_n(p, v, GM_RELAXED);
}
static inline void gm_store16(uint8_t* p, uint16_t v)
{
    if (((uintptr_t)p & 1u) == 0) { __atomic_store_n((uint16_t*)p, v, GM_RELAXED); return; }
    memcpy(p, &v, 2);
}
static inline void gm_store32(uint8_t* p, uint32_t v)
{
    if (((uintptr_t)p & 3u) == 0) { __atomic_store_n((uint32_t*)p, v, GM_RELAXED); return; }
    memcpy(p, &v, 4);
}
static inline void gm_store64(uint8_t* p, uint64_t v)
{
    if (((uintptr_t)p & 7u) == 0) { __atomic_store_n((uint64_t*)p, v, GM_RELAXED); return; }
    memcpy(p, &v, 8);
}

/* guest -> host */
static inline void gm_copy_from(void* dst, const uint8_t* g, size_t n)
{
    uint8_t* d = (uint8_t*)dst;
    size_t i = 0;
    for (; i < n && (((uintptr_t)(g + i)) & 7u); i++) d[i] = gm_load8(g + i);
    for (; i + 8 <= n; i += 8) { uint64_t v = gm_load64(g + i); memcpy(d + i, &v, 8); }
    for (; i < n; i++) d[i] = gm_load8(g + i);
}

/* host -> guest */
static inline void gm_copy_to(uint8_t* g, const void* src, size_t n)
{
    const uint8_t* s = (const uint8_t*)src;
    size_t i = 0;
    for (; i < n && (((uintptr_t)(g + i)) & 7u); i++) gm_store8(g + i, s[i]);
    for (; i + 8 <= n; i += 8) { uint64_t v; memcpy(&v, s + i, 8); gm_store64(g + i, v); }
    for (; i < n; i++) gm_store8(g + i, s[i]);
}

/* host -> guest, highest address first, each store a release (critic2,
 * 2026-11-10). On Cell an SPU's DMA lands in whole 128-byte lines: the RSX
 * never sees a line half written. gm_copy_to writes ascending doublewords, so
 * the FIFO walker -- which waits on a word (a self-JUMP park at the write head
 * an SPU appends to) and then reads UPWARD from it -- could see that word
 * already new and the words after it still old, and decode stale ring words
 * (the m16 Kuo-cutscene freezes). Written top-down with release stores, a
 * reader that sees any new word sees every word above it new (x86 TSO keeps
 * the store order, release keeps the compiler from reordering). */
static inline void gm_copy_to_desc(uint8_t* g, const void* src, size_t n)
{
    const uint8_t* s = (const uint8_t*)src;
    size_t i = n;
    for (; i > 0 && (((uintptr_t)(g + i)) & 7u); i--) __atomic_store_n(g + i - 1, s[i - 1], __ATOMIC_RELEASE);
    for (; i >= 8; i -= 8) {
        uint64_t v; memcpy(&v, s + i - 8, 8);
        __atomic_store_n((uint64_t*)(void*)(g + i - 8), v, __ATOMIC_RELEASE);
    }
    for (; i > 0; i--) __atomic_store_n(g + i - 1, s[i - 1], __ATOMIC_RELEASE);
}

/* (jw3, 2026-12-01) gm_copy_to_desc with the body in aligned 16-byte stores, still from the top down (one doubleword first
 * where the top is only 8-aligned; the byte and doubleword tails as there). An aligned 16-byte store lies in one cache line
 * and is single-copy atomic on processors with AVX (PS3_SPU_PUT_WIDE relies on the same), so the guarantee above holds at
 * least as strongly: a reader that sees any new word sees every word above it new, and an aligned doubleword is never seen
 * half written. The same bytes. spu_dma.h's spu_put_copy picks it (PS3_SPU_PUT_DESC16, default 1). A cold 4 KB block
 * 0.69-0.83 -> 0.50-0.52 us, a warm one 0.22 -> 0.17 us (Deck, clang -O2 -march=znver2). */
static inline void gm_copy_to_desc16(uint8_t* g, const void* src, size_t n)
{
#if (defined(__x86_64__) || defined(_M_X64)) && defined(__SSE2__)
    const uint8_t* s = (const uint8_t*)src;
    size_t i = n;
    for (; i > 0 && (((uintptr_t)(g + i)) & 7u); i--) __atomic_store_n(g + i - 1, s[i - 1], __ATOMIC_RELEASE);
    if (i >= 8 && (((uintptr_t)(g + i)) & 8u)) {
        uint64_t v; memcpy(&v, s + i - 8, 8);
        __atomic_store_n((uint64_t*)(void*)(g + i - 8), v, __ATOMIC_RELEASE);
        i -= 8;
    }
    for (; i >= 16; i -= 16) {
        const __m128i v = _mm_loadu_si128((const __m128i*)(const void*)(s + i - 16));
        __atomic_signal_fence(__ATOMIC_RELEASE);        /* the stores stay in this order (x86 keeps it in memory) */
        _mm_store_si128((__m128i*)(void*)(g + i - 16), v);
    }
    for (; i >= 8; i -= 8) {
        uint64_t v; memcpy(&v, s + i - 8, 8);
        __atomic_store_n((uint64_t*)(void*)(g + i - 8), v, __ATOMIC_RELEASE);
    }
    for (; i > 0; i--) __atomic_store_n(g + i - 1, s[i - 1], __ATOMIC_RELEASE);
#else
    gm_copy_to_desc(g, src, n);
#endif
}

/* A guest store of n bytes from a host buffer: one atomic access for the
 * natural sizes, a word-wise copy otherwise. */
static inline void gm_store_bytes(uint8_t* g, const void* src, size_t n)
{
    switch (n) {
    case 1: gm_store8(g, *(const uint8_t*)src); return;
    case 2: { uint16_t v; memcpy(&v, src, 2); gm_store16(g, v); return; }
    case 4: { uint32_t v; memcpy(&v, src, 4); gm_store32(g, v); return; }
    case 8: { uint64_t v; memcpy(&v, src, 8); gm_store64(g, v); return; }
    default: gm_copy_to(g, src, n); return;
    }
}

/* Compare n guest bytes against a host snapshot (a reservation line). */
static inline int gm_equal(const uint8_t* g, const void* snap, size_t n)
{
    uint8_t buf[256];
    while (n) {
        size_t k = n < sizeof buf ? n : sizeof buf;
        gm_copy_from(buf, g, k);
        if (memcmp(buf, snap, k)) return 0;
        g += k; snap = (const uint8_t*)snap + k; n -= k;
    }
    return 1;
}

#endif
