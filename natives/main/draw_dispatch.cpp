/* S1, the draw dispatch, as PC code (native/sys1, 2026-12-22; work/maps/main-thread-systems-plan.md section 3.3).
 *
 * PS3_PC_FPCONST (group 50): a draw's standard fragment program constants. Before most material draws the game runs
 * 0x2FFB1C (often through 0x2FFE04): for each of seven constant slots the program names (halfwords +0x42 .. +0x58,
 * -1 = unused) it builds one vector on its stack (the eye, or eye minus the view's origin; the viewport as scale and
 * offset, three ways; a global colour; the frame time since the last reset 0xCD200; a blend of two values) and patches
 * it into the program's microcode copy (0x2FEDB0 / 0x2FA518: every instruction slot that reads the constant, when any
 * of them holds something else; a copy not fetched yet is fetched first). Then 0x2FD088 hands the copy's address to
 * the GPU (0x08E4) when it was re-fetched. Here: the vectors are computed on the PC from the same inputs and go to
 * the patcher as host words (model_draws.cpp fragmentConstantsHost): no stack temporaries, no viewport call twice, no
 * translated call per constant; the bind goes to the renderer as an op (gfx_ops.h) instead of the setter call.
 * 0x2FFE04's extra normalised constant (+0x78 >= 0; a refined 1/sqrt estimate) stays the game's: that call declines.
 *
 * PS3_PC_AUDIOQ (group 51): the sound engine's parameter command. A skinned entity's state machine sets ~220 sound
 * parameters a frame through 0x33AC54 -> 0x572338 (a 20-byte command 2 on the stack) -> 0x575148 (the queue's light
 * mutex, through the import stubs) -> 0x574F44 (the size into the command, the 2 KB block ring 0x5D5948, a wait on
 * the sound thread when full). Here: the mutex is taken inline (the same protocol as the engine's light mutex: the
 * owner word, by compare-and-swap; anything else -> the import call), the command is written straight into the
 * ring's block from host words. A full block, or a mutex another thread holds: the game's own path (its wait).
 *
 * PS3_PC_SURFACE (group 52): the render target's viewport / scissor stack ([TOC-0x7C78]-0x7FF8: entries of 20 bytes
 * {surface, x0, y0, x1, y1}). Push 0x21EDD8 / pop 0x21EDB8 / re-apply the top 0x21ED6C all end in 0x21EBA4, which
 * clips the rectangle to the surface, resolves its handle (0x21E904), sets the surface block 0x54B9E0, the viewport
 * 0x549630, the scissor 0x549790 (two register words written inline at the GCM head), the colour target mask 0x548D90
 * and the colour mask 0x5491D0. Here: the stack and the clip on the PC, the handle through S0's PC version, the
 * scissor as one op (gfx_ops.h) instead of command words, the other setters as before (their [gfx] hooks record ops).
 *
 * Checks (PS3_PC_S1_CHECK=1 or PS3_PC_MAIN1_CHECK=1): the PC version computes what it would write without writing,
 * the game's version runs, the results are compared where the game put them: the microcode words of every constant
 * (FPCONST), the program address handed to 0x54B010 (a recorder on that slot while the game's call runs), the
 * command bytes in the ring (AUDIOQ). The game's results are kept. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

#include "draw_dispatch.h"
#include "model_draws.h"
#include "runtime_s0.h"
#include "gfx_ops.h"
#include "nan_check.h"

namespace game {
namespace {

PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress); }
PC_INLINE Addr tocWord(const ppu_context* c, int32_t at) { return load32((Addr)c->gpr[2] + (uint32_t)at); }
PC_INLINE uint32_t load16(Addr a) { uint16_t v; memcpy(&v, vm_base + a, 2); return __builtin_bswap16(v); }
PC_INLINE uint32_t bitsOf(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }
PC_INLINE float floatOf(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
struct KeepLink {
    ppu_context* c;
    uint64_t lr;
    explicit KeepLink(ppu_context* ctx) : c(ctx), lr(ctx->lr) {}
    ~KeepLink() { c->lr = lr; }
};

/* ---- counts (machine-independent) ---- */
struct Counts {
    uint64_t fpCalls, fpDeclined, fpConsts, fpFetch, binds, bindOps, bindCalls;
    uint64_t audioCalls, audioGame, pushes, pushGame, lockSlow, unlockSlow;
    uint64_t surfaces, scissorOps, scissorCalls, surfacePush, surfacePushGame, surfacePop;
};
Counts s_n;
#define COUNT(x) __atomic_fetch_add(&s_n.x, 1, __ATOMIC_RELAXED)

/* ---- the PPU FPU's single-precision arithmetic, NaNs as the PS3 makes them (nan_check.h) ---- */
PC_INLINE float fadds(float a, float b) { return ps3NanPick(a + b, a, b, b); }
PC_INLINE float fsubs(float a, float b) { return ps3NanPick(a - b, a, b, b); }
PC_INLINE float fmuls(float a, float c) { return ps3NanPick(a * c, a, c, c); }
PC_INLINE float fdivs(float a, float b) { return ps3NanPick(a / b, a, b, b); }
/* fmadds a*c + b: the lift's (ppu_fmadd_core): fused in double, then single */
PC_INLINE float fmadds(float a, float c, float b) { return ps3NanPick((float)__builtin_fma((double)a, (double)c, (double)b), a, b, c); }
/* the lift's stfs of a double (engine/tools/ppu_lifter.py ppu_stfs_bits) */
PC_INLINE uint32_t stfsBits(double v)
{
    uint64_t b; memcpy(&b, &v, 8);
    const uint32_t e = (uint32_t)(b >> 52) & 0x7FFu;
    uint32_t w;
    if (e > 1150u && e != 2047u) w = ((uint32_t)(b >> 32) & 0x80000000u) | 0x7F800000u;
    else if (e > 896u || (b << 1) == 0) w = (uint32_t)((b >> 32) & 0xC0000000u) | (uint32_t)((b >> 29) & 0x3FFFFFFFu);
    else {
        w = (uint32_t)(b >> 32) & 0x80000000u;
        if (e >= 874u) { uint64_t f = (b & 0x000FFFFFFFFFFFFFull) | (1ull << 52); f >>= (897u - e); w |= (uint32_t)(f >> 29) & 0x007FFFFFu; }
    }
    return w;
}
PC_INLINE uint32_t vecBits(Vec v, int i) { alignas(16) float f[4]; _mm_store_ps(f, v); return bitsOf(f[i]); }
/* 16 bytes at a 16-aligned guest address as four words (lvx: the address' low bits dropped) */
PC_INLINE void loadWords4(Addr a, uint32_t* w) { a &= ~15u; for (int i = 0; i < 4; i++) w[i] = load32(a + 4u * i); }

/* ================================================================================================================
 * PS3_PC_FPCONST */
struct Constant { int32_t slot; uint32_t w[4]; };
struct Constants { Constant k[8]; int n; bool timeReset; uint32_t now; Addr timeAt; };

/* 0x21FD14 (a PC copy of the read-only leaf; small_leaves.cpp has the hooked one): the top of the viewport stack as
 * x / W, y / H, w / W, h / H; an empty stack: 0, 0, 1, 1. 0 / 0 is the PS3's NaN 0x7FC00000. */
PC_INLINE void viewport(const ppu_context* c, float out[4])
{
    const Addr stack = load32(tocWord(c, -0x7C78) - 0x7FF8);
    const int32_t n = (int32_t)load32(stack + 4);
    if (n <= 0) { out[0] = 0; out[1] = 0; out[2] = 1; out[3] = 1; return; }
    const Addr e = load32(stack) + 20u * (uint32_t)n - 20u, size = load32(e);
    const float W = (float)(int32_t)load32(size), H = (float)(int32_t)load32(size + 4);
    out[0] = fdivs((float)(int32_t)load32(e + 4), W);
    out[1] = fdivs((float)(int32_t)load32(e + 8), H);
    out[2] = fdivs((float)(int32_t)load32(e + 12), W);
    out[3] = fdivs((float)(int32_t)load32(e + 16), H);
}
/* 0xCD200's value (seconds since the timer's start, reset to the low bound outside [low, high]); the reset itself
 * (the start := now) is left to the caller (k.timeReset) so the check can compute without writing */
PC_INLINE float frameTime(const ppu_context* c, Constants& k)
{
    const Addr base = tocWord(c, -0x7E58), at = load32(base - 0x7FFC);
    const uint32_t now = load32(load32(base - 0x8000) + 4);
    const float t = fmuls((float)(int32_t)(now - load32(at)), loadFloat(base - 0x7FF8));
    const float high = loadFloat(base - 0x7FF0), low = loadFloat(base - 0x7FE8);
    k.timeAt = at; k.now = now;
    if (t > high || t < low) { k.timeReset = true; return low; }
    return t;
}
PC_INLINE void add(Constants& k, int32_t slot, const uint32_t* w) { Constant& e = k.k[k.n++]; e.slot = slot; memcpy(e.w, w, 16); }
PC_INLINE int32_t half(Addr a) { return (int32_t)(int16_t)load16(a); }

/* 0x2FFB1C's seven constants, in its order (program r3, view block r4). false: a call this version leaves to the game
 * (slot +0x4C used but its pair +0x4E is not: the game passes the -1 on) */
static bool standardConstants(const ppu_context* c, Addr prog, Addr view, Constants& k)
{
    k.n = 0; k.timeReset = false;
    if (half(prog + 0x4C) >= 0 && half(prog + 0x4E) < 0) return false;
    const Addr base = tocWord(c, -0x7B3C);
    const float A = loadFloat(base - 0x7F30), B = loadFloat(base - 0x7F38), C = loadFloat(base - 0x7F28);
    uint32_t w[4];
    if (half(prog + 0x42) >= 0) {                                /* the eye (relative to the view's origin where the program asks) */
        Vec eye = loadVec(view + 0xA0);
        if (load8(load32(prog + 0x38) + 0x178)) eye = ps3Sub(eye, loadVec(view + 0x170));
        for (int i = 0; i < 4; i++) w[i] = vecBits(eye, i);
        add(k, half(prog + 0x42), w);
    }
    float vp[4];
    const bool needViewport = half(prog + 0x4A) >= 0 || half(prog + 0x4C) >= 0;
    if (needViewport) viewport(c, vp);
    const float x = vp[0], y = vp[1], wd = vp[2], ht = vp[3];
    if (half(prog + 0x4A) >= 0) {                                /* the viewport: half extents and centre */
        w[0] = bitsOf(fmuls(fsubs(wd, x), B)); w[1] = bitsOf(fmuls(fsubs(ht, y), A));
        w[2] = bitsOf(fmuls(fadds(wd, x), B)); w[3] = bitsOf(fmadds(fadds(ht, y), A, C));
        add(k, half(prog + 0x4A), w);
    }
    if (half(prog + 0x4C) >= 0) {                                /* the same as two constants, B in the last two lanes */
        const float b = B;
        w[0] = bitsOf(fmuls(fsubs(wd, x), B)); w[1] = bitsOf(fmuls(fsubs(ht, y), A)); w[2] = bitsOf(b); w[3] = bitsOf(b);
        add(k, half(prog + 0x4C), w);
        w[0] = bitsOf(fmuls(fadds(wd, x), B)); w[1] = bitsOf(fmadds(fadds(ht, y), A, C)); w[2] = bitsOf(b); w[3] = bitsOf(b);
        add(k, half(prog + 0x4E), w);
    }
    if (half(prog + 0x50) >= 0) {                                /* a global colour */
        loadWords4(load32(base - 0x7ED8) + 0x26D0, w);
        add(k, half(prog + 0x50), w);
    }
    if (half(prog + 0x52) >= 0) {                                /* the frame time (0xCD200), D, D, C (0x2FA518) */
        const float t = frameTime(c, k), D = loadFloat(base - 0x7F20);
        w[0] = stfsBits(t); w[1] = bitsOf(D); w[2] = bitsOf(D); w[3] = bitsOf(C);
        add(k, half(prog + 0x52), w);
    }
    if (half(prog + 0x58) >= 0) {                                /* a blend of two records' values at +0x250 / +0x254 by +0x38 */
        const Addr blend = load32(base - 0x7ED4), to = load32(blend + 0x34), from = load32(blend + 0x30);
        const float f = loadFloat(blend + 0x38);
        const float f0 = loadFloat(from + 0x254), f13 = loadFloat(from + 0x250);
        const float v2 = fmadds(f, fsubs(loadFloat(to + 0x254), f0), f0);
        const float v1 = fmadds(f, fsubs(loadFloat(to + 0x250), f13), f13);
        w[0] = bitsOf(v1); w[1] = bitsOf(v2); w[2] = bitsOf(loadFloat(base - 0x7ED0)); w[3] = bitsOf(C);
        add(k, half(prog + 0x58), w);
    }
    return true;
}
static void applyConstants(ppu_context* c, Addr prog, const Constants& k)
{
    KeepLink keep(c);
    for (int i = 0; i < k.n; i++) {
        if (!load8(prog + 0x14)) COUNT(fpFetch);
        fragmentConstantsHost(c, prog, k.k[i].slot, 1, k.k[i].w, kFpConstGroup, "fp_standard_constants");
    }
    if (k.timeReset) store32(k.timeAt, k.now);
    s_n.fpConsts += (uint64_t)k.n;
}

/* 0x2FD088's value: the program copy's address as the GPU names it (local memory: offset | 1; main memory through the
 * I/O map: (io MB << 20) | offset in the MB | 2; not mapped: -1) */
PC_INLINE uint32_t programAddress(const ppu_context* c, Addr code)
{
    const Addr mem = load32(tocWord(c, -0x7B3C) - 0x7FD0), local = load32(mem);
    if (!(local > code)) return (code - local) | 1u;
    const uint32_t io = load16(load32(mem + 0x34) + ((code >> 19) & 0x1FFEu));
    return io <= 0xFFu ? (io << 20) | (code & 0xFFFFFu) | 2u : 0xFFFFFFFFu;
}

/* ---- the check's recorder on 0x54B010 (the fragment program address setter; the [gfx] hook stays behind it) ----
 * (native/left1) A retry is not a second bind: with no room for its two words the setter calls the context's callback
 * (0x54B03C -> 0x536634) and jumps back to its own start, which in the lifted code goes through the hook again, inside
 * the first call. sys1's check counted both: "2 calls, the same value", 5 of ~17M binds. One command is written. */
ppu_hook_fn s_prev54B010;
PPU_THREAD_LOCAL int s_rec54B010;                                /* 1 = recording on this thread */
PPU_THREAD_LOCAL uint32_t s_recValue, s_recCalls, s_recRetries;
PPU_THREAD_LOCAL int s_in54B010;
void rec54B010(ppu_context* c, ppu_hook_body body)
{
    if (s_rec54B010) {
        if (s_in54B010 && (uint32_t)c->lr == 0x002FD0E8u && (uint32_t)c->gpr[4] == s_recValue) s_recRetries++;
        else { s_recValue = (uint32_t)c->gpr[4]; s_recCalls++; }
    }
    s_in54B010++;
    if (s_prev54B010) s_prev54B010(c, body); else runBody(c, body);
    s_in54B010--;
}
/* ---- (native/left1) the check's recorders on the two patchers: the constants the game's 0x2FFB1C hands over ----
 * 0x2FEDB0 (r3 program, r4 first slot, r5 count, r6 -> count x 16 bytes) and 0x2FA518 (r3 program, r4 slot, f1-f4).
 * sys1's check compared only the program copy's microcode after the game's run: 45 of 6.9M slots held instruction-like
 * words. Why is NOT known from the code (both sides end in the same patch loop). So the check compares both: the values
 * handed over, and the copy. A copy that differs is a difference like any other; its line says whether the copy was
 * right when the patcher returned, whether the program has another copy now, and which later fetch (0x2FA488, by which
 * thread) took a piece over it. */
ppu_hook_fn s_prev2FEDB0, s_prev2FA518;
struct Handed { int32_t slot; uint32_t w[4]; };
PPU_THREAD_LOCAL int s_recPatch;
PPU_THREAD_LOCAL int s_handedN;
PPU_THREAD_LOCAL Handed s_handed[16];
PPU_THREAD_LOCAL bool s_handedOver;
PPU_THREAD_LOCAL uint32_t s_patchBad;                            /* slots not holding the value when the patcher returned */
PPU_THREAD_LOCAL Addr s_patchCode;                               /* the copy the last patch went to */
PPU_THREAD_LOCAL uint64_t s_patchSeq;                            /* fetches (all threads) when it returned */
void afterPatch(Addr prog, int from)
{
    const Addr code = load32(prog + 0x10);
    s_patchCode = code; s_patchSeq = arenaTraceSeq();
    if (!code) return;
    const Addr table = load32(load32(prog + 8) + 0x24);
    for (int i = from; i < s_handedN; i++) {
        const Addr list = table + load32(table + (uint32_t)s_handed[i].slot * 4u + 0x18);
        const uint32_t n = load16(list);
        for (uint32_t s = 0; s < n; s++)
            for (int j = 0; j < 4; j++)
                if (load32(code + ((load16(list + 2 + 2 * s) << 4) & 0xFF0u) + 4u * j) != ((s_handed[i].w[j] << 16) | (s_handed[i].w[j] >> 16))) { s_patchBad++; break; }
    }
}
PC_INLINE void handed(int32_t slot, const uint32_t* w)
{
    if (s_handedN >= 16) { s_handedOver = true; return; }
    Handed& h = s_handed[s_handedN++];
    h.slot = slot; memcpy(h.w, w, 16);
}
void rec2FEDB0(ppu_context* c, ppu_hook_body body)
{
    const Addr prog = argInt(c, 3);
    const int from = s_handedN;
    if (s_recPatch) {
        const int32_t first = (int32_t)argInt(c, 4), n = (int32_t)argInt(c, 5);
        const Addr v = argInt(c, 6);
        for (int32_t i = 0; i < n && i < 16; i++) {
            uint32_t w[4];
            for (int j = 0; j < 4; j++) w[j] = load32(v + 16u * (uint32_t)i + 4u * j);
            handed(first + i, w);
        }
    }
    if (s_prev2FEDB0) s_prev2FEDB0(c, body); else runBody(c, body);
    if (s_recPatch) afterPatch(prog, from);
}
void rec2FA518(ppu_context* c, ppu_hook_body body)
{
    const Addr prog = argInt(c, 3);
    const int from = s_handedN;
    if (s_recPatch) {
        const uint32_t w[4] = {stfsBits(c->fpr[1]), stfsBits(c->fpr[2]), stfsBits(c->fpr[3]), stfsBits(c->fpr[4])};
        handed((int32_t)argInt(c, 4), w);
    }
    if (s_prev2FA518) s_prev2FA518(c, body); else runBody(c, body);
    if (s_recPatch) afterPatch(prog, from);
}

/* ================================================================================================================
 * PS3_PC_AUDIOQ: the light mutex (+0 owner thread, -1 free; +4 waiting threads; +8 attribute, 0x10 recursive; +0xC
 * the recursion count), its fast paths as the engine's (libs/system/pc_lwmutex.c) and S0's heap (runtime_heap.cpp) */
int s_inlineLocks = 1;                                           /* PS3_PC_LOCKS=0: the game's library alone */
enum : uint32_t { kFree = 0xFFFFFFFFu, kRecursive = 0x10u };
PC_INLINE uint32_t threadOf(const ppu_context* c) { return load32((Addr)c->gpr[13] - 0x7030u + 4u); }
PC_INLINE void afterHostStore(Addr ea, uint32_t n)
{
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    if (__builtin_expect(__atomic_load_n(&g_ppu_st_pmap[ea >> 12], __ATOMIC_RELAXED) != 1, 0)) ppu_store_pm_recheck(ea, n);
}
bool lockFast(const ppu_context* c, Addr mutex)
{
    if (!s_inlineLocks || g_ppu_st_pmap[mutex >> 12] != 1) return false;
    const uint32_t me = threadOf(c);
    uint32_t e = __builtin_bswap32(kFree);
    if (__atomic_compare_exchange_n((uint32_t*)(vm_base + mutex), &e, __builtin_bswap32(me), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
        afterHostStore(mutex, 4);
        return true;
    }
    if (load32(mutex) == me && (load32(mutex + 8) & kRecursive)) {
        const uint32_t again = load32(mutex + 0xC);
        if (again == 0xFFFFFFFFu) return false;
        store32(mutex + 0xC, again + 1);
        return true;
    }
    return false;
}
bool unlockFast(const ppu_context* c, Addr mutex)
{
    if (!s_inlineLocks) return false;
    const uint32_t me = threadOf(c);
    if (load32(mutex) != me) return false;
    const uint32_t again = load32(mutex + 0xC);
    if (again) { store32(mutex + 0xC, again - 1); return true; }
    if (load32(mutex + 4) != 0 || g_ppu_st_pmap[mutex >> 12] != 1 || (mutex & 7)) return false;
    uint64_t e = __builtin_bswap64((uint64_t)me << 32);         /* owner me, no waiters -> free, no waiters */
    const bool ok = __atomic_compare_exchange_n((uint64_t*)(vm_base + mutex), &e, __builtin_bswap64((uint64_t)kFree << 32), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    if (ok) afterHostStore(mutex, 8);
    return ok;
}
void unlockGame(ppu_context* c, Addr mutex, uint32_t returnAddress)   /* sys_lwmutex_unlock's import stub */
{
    KeepLink keep(c);
    StackFrame f(c, 0x10);
    c->gpr[3] = mutex;
    callGame(c, 0x00742918, returnAddress);
}
/* bytes (big-endian, as the ring keeps them) into the queue's 2 KB block ring at q + 0x18, where 0x5D5948 puts them
 * when they fit in the current block (+0 the blocks {address, filled}, +0x18 the current one, +0x1C its fill).
 * false: they do not fit (a new block: the game's). */
PC_INLINE Addr ringPlace(Addr ring, uint32_t n)
{
    const uint32_t used = load32(ring + 0x1C);
    if (0x800u - used < n) return 0;
    return load32(load32(ring) + 8u * load32(ring + 0x18)) + used;
}
PC_INLINE void ringCommit(Addr ring, uint32_t n)
{
    const uint32_t fill = n + load32(ring + 0x1C);
    store32(ring + 0x1C, fill);
    store32(load32(ring) + 8u * load32(ring + 0x18) + 4, fill);
}
/* the 20-byte parameter command 0x572338 builds: {u16 bytes (the push writes it), u16 2, 4 bytes of stack (not
 * written: 0 here), id, value (stfs of f1), extra} */
PC_INLINE void paramCommand(const ppu_context* c, uint32_t w[5])
{
    w[0] = (20u << 16) | 2u;
    w[1] = 0;
    w[2] = (uint32_t)c->gpr[4];
    w[3] = stfsBits(c->fpr[1]);
    w[4] = (uint32_t)c->gpr[6];
}
PC_INLINE Addr paramQueue(const ppu_context* c) { return load32(tocWord(c, -0x70E0) + 0x1C); }

/* ================================================================================================================
 * PS3_PC_SURFACE: 0x21EBA4's clip (surface +0 width, +4 height; entry +4 x0, +8 y0, +0xC x1, +0x10 y1; signed): the
 * scissor rectangle (x, y from the bottom, w, h), all 0 when empty */
struct Scissor { int32_t x, bottom, w, h; };
PC_INLINE Scissor clipToSurface(Addr surface, Addr e)
{
    const int32_t W = (int32_t)load32(surface), H = (int32_t)load32(surface + 4);
    const int32_t x0 = (int32_t)load32(e + 4), y0 = (int32_t)load32(e + 8), x1 = (int32_t)load32(e + 0xC), y1 = (int32_t)load32(e + 0x10);
    const int32_t cx = x0 < 0 ? 0 : x0, cy = y0 < 0 ? 0 : y0, right = W > x1 ? x1 : W;
    Scissor s{0, 0, 0, 0};
    if (!(cx < right)) return s;
    const int32_t bottom = H > y1 ? y1 : H;
    if (!(cy < bottom)) return s;
    s.x = cx; s.bottom = bottom; s.w = right - cx; s.h = bottom - cy;
    return s;
}
static void applySurface(ppu_context* c, Addr surface, Addr e)
{
    KeepLink keep(c);
    COUNT(surfaces);
    const Addr base = tocWord(c, -0x7C78), gcmAt = load32(base - 0x7FF0);
    const Scissor s = clipToSurface(surface, e);
    c->gpr[3] = surface;                                         /* 0x21E904: the surface's handle (S0's PC version when its group is on) */
    if (groupOn(kLeavesGroup)) resolve_pointer_handle(c);
    else callGame(c, 0x0021E904, 0x0021EC6C);
    c->gpr[3] = load32(gcmAt); c->gpr[4] = surface + 0xC;
    callGame(c, 0x0054B9E0, 0x0021EC80);
    {                                                            /* 0x549630: the viewport (the unclipped rectangle) and the depth range */
        const uint32_t x0 = load32(e + 4), y0 = load32(e + 8), x1 = load32(e + 0xC), y1 = load32(e + 0x10);
        c->gpr[3] = load32(gcmAt); c->gpr[4] = x0; c->gpr[5] = load32(surface + 4) - y1; c->gpr[6] = x1 - x0; c->gpr[7] = y1 - y0;
        c->fpr[1] = (double)loadFloat(base - 0x7FEC); c->fpr[2] = (double)loadFloat(base - 0x7FE4);
        callGame(c, 0x00549630, 0x0021ECC8);
    }
    {                                                            /* 0x549790: the scissor, 0x08C0 / 0x08C4 */
        const uint32_t y = load32(surface + 4) - (uint32_t)s.bottom, gcm = load32(gcmAt);
        const uint32_t pairs[4] = {0x08C0u, ((uint32_t)s.w << 16) | ((uint32_t)s.x & 0xFFFFu), 0x08C4u, ((uint32_t)s.h << 16) | (y & 0xFFFFu)};
        if (opsRegs(gcm, pairs, 2)) COUNT(scissorOps);
        else {
            COUNT(scissorCalls);
            c->gpr[3] = gcm; c->gpr[4] = (uint32_t)s.x; c->gpr[5] = y; c->gpr[6] = (uint32_t)s.w; c->gpr[7] = (uint32_t)s.h;
            callGame(c, 0x00549790, 0x0021ECEC);
        }
    }
    {                                                            /* 0x548D90: (1 << targets) - 1 */
        const uint32_t n = load32(surface + 0x160);
        c->gpr[3] = load32(gcmAt); c->gpr[4] = (uint32_t)(((n & 0x20) ? 0u : (1u << (n & 0x1F))) - 1u);
        callGame(c, 0x00548D90, 0x0021ED0C);
    }
    c->gpr[3] = load32(gcmAt); c->gpr[4] = load16(surface + 8);  /* 0x5491D0: the colour mask */
    callGame(c, 0x005491D0, 0x0021ED1C);
}
PC_INLINE Addr surfaceStack(const ppu_context* c) { return load32(tocWord(c, -0x7C78) - 0x7FF8); }

}   /* namespace */

/* ================================================================================================================
 * PS3_PC_SURFACE */
bool surface_apply(ppu_context* c)
{
    applySurface(c, argInt(c, 3), argInt(c, 4));
    return true;
}
bool surface_top(ppu_context* c)
{
    const Addr stack = surfaceStack(c);
    const int32_t n = (int32_t)load32(stack + 4);
    /* (r30 untouched: the game's 0x21ED6C keeps it below the stack pointer and puts it back; a first version here set it
     * to the stack's base and the first frame never ended, 2026-12-22) */
    if (n > 0) {
        const Addr e = load32(stack) + 20u * (uint32_t)n - 20u;
        applySurface(c, load32(e), e);
    }
    return true;
}
bool surface_pop(ppu_context* c)
{
    COUNT(surfacePop);
    const Addr stack = surfaceStack(c);
    store32(stack + 4, load32(stack + 4) - 1u);
    return surface_top(c);
}
bool surface_push(ppu_context* c)
{
    const Addr stack = surfaceStack(c), surface = argInt(c, 3);
    const uint32_t n = load32(stack + 4);
    if ((int32_t)load32(stack + 0xC) < (int32_t)(n + 1)) { COUNT(surfacePushGame); return false; }   /* (it grows: the game's) */
    COUNT(surfacePush);
    store32(stack + 4, n + 1);
    const Addr e = load32(stack) + 20u * n;
    const uint32_t w[5] = {surface, 0, 0, load32(surface), load32(surface + 4)};
    storeWords(e, w, 5);
    applySurface(c, surface, e);
    return true;
}

/* ================================================================================================================
 * PS3_PC_FPCONST */
bool fp_standard_constants(ppu_context* c)
{
    Constants k;
    if (!standardConstants(c, argInt(c, 3), argInt(c, 4), k)) { COUNT(fpDeclined); return false; }
    COUNT(fpCalls);
    applyConstants(c, argInt(c, 3), k);
    return true;
}
bool fp_standard_constants_n(ppu_context* c)
{
    const Addr prog = argInt(c, 3);
    Constants k;
    if (half(prog + 0x78) >= 0 || !standardConstants(c, prog, argInt(c, 4), k)) { COUNT(fpDeclined); return false; }
    COUNT(fpCalls);
    applyConstants(c, prog, k);
    c->gpr[3] = (uint32_t)(c->gpr[1] - 0x130u + 0x80u);           /* (r3 as the game leaves it on this path) */
    return true;
}
void fpBindProgram(ppu_context* c, Addr prog, uint32_t returnAddress)
{
    COUNT(binds);
    if (!load8(prog + 0x14)) return;
    const Addr code = load32(prog + 0x10);
    if (code) {
        const uint32_t pair[2] = {0x08E4u, programAddress(c, code)};
        const Addr gcm = load32(load32(tocWord(c, -0x7B3C) - 0x7FC0));
        if (opsRegs(gcm, pair, 1)) COUNT(bindOps);
        else {
            COUNT(bindCalls);
            KeepLink keep(c);
            c->gpr[3] = gcm; c->gpr[4] = pair[1];
            callGame(c, 0x0054B010, returnAddress);
        }
    }
    store8(prog + 0x14, 0);
}
bool fp_bind_program(ppu_context* c)
{
    fpBindProgram(c, argInt(c, 3), 0x002FD0E8);
    return true;
}

/* ================================================================================================================
 * PS3_PC_AUDIOQ */
bool audio_param_command(ppu_context* c)
{
    COUNT(audioCalls);
    const Addr q = paramQueue(c), ring = q + 0x18;
    if (!lockFast(c, q)) { COUNT(audioGame); return false; }        /* (another thread has it: the game's, which waits) */
    const Addr to = ringPlace(ring, 20);
    if (!to) {                                                   /* a new block, or full: the game's (it waits for the sound thread) */
        if (!unlockFast(c, q)) { COUNT(unlockSlow); unlockGame(c, q, 0x00575184); }
        COUNT(audioGame);
        return false;
    }
    uint32_t w[5];
    paramCommand(c, w);
    if (g_nanCheck) nanWords(kAudioQGroup, "audio_param_command", "parameter value", &w[3], 1);
    storeWords(to, w, 5);                                        /* (the ring's blocks are word-aligned: 20-byte commands) */
    ringCommit(ring, 20);
    if (!unlockFast(c, q)) { COUNT(unlockSlow); unlockGame(c, q, 0x00575184); }
    returnInt(c, 1);
    return true;
}
bool audio_queue_push(ppu_context* c)
{
    COUNT(pushes);
    const Addr q = argInt(c, 3), msg = argInt(c, 4), ring = q + 0x18;
    const uint32_t n = (uint32_t)c->gpr[5] & 0xFFFFu;
    if (!lockFast(c, q)) { COUNT(pushGame); return false; }
    const Addr to = ringPlace(ring, n);
    if (!to) {
        if (!unlockFast(c, q)) { COUNT(unlockSlow); unlockGame(c, q, 0x00575184); }
        COUNT(pushGame);
        return false;
    }
    const uint8_t hdr[2] = {(uint8_t)(n >> 8), (uint8_t)n};      /* *(u16*)msg = bytes (0x574F44), then the copy */
    if (g_ppu_st_pmap[msg >> 12] == 1 && g_ppu_st_pmap[(msg + 1) >> 12] == 1) { memcpy(vm_base + msg, hdr, 2); afterHostStore(msg, 2); }
    else { store8(msg, hdr[0]); store8(msg + 1, hdr[1]); }
    if (!copyGuest(to, msg, n)) {
        KeepLink keep(c);
        StackFrame f(c, 0x60);
        c->gpr[3] = to; c->gpr[4] = msg; c->gpr[5] = n;
        callGame(c, 0x00626900, 0x005D5AC8);
    }
    ringCommit(ring, n);
    if (!unlockFast(c, q)) { COUNT(unlockSlow); unlockGame(c, q, 0x00575184); }
    returnInt(c, 1);
    return true;
}

/* ================================================================================================================
 * The checks: the PC version's results computed (nothing written), the game's version runs, compared */
struct CheckTally { uint64_t calls, compared, wrong, skipped, shown, copyDiffer, copyShown, otherCalls; };
enum { kChecks = 6 };
static CheckTally s_ck[kChecks];
static const char* const kCheckName[kChecks] = {"fp_standard_constants", "fp_bind_program", "audio_param_command", "audio_queue_push", "surface_apply", "surface_push"};

/* after the game's run: every constant's microcode words as the PC version would have patched them (the last
 * constant of a slot wins, as in the game) */
static void compareConstants(CheckTally& t, Addr prog, const Constants& k, const ppu_context& entry)
{
    const Addr code = load32(prog + 0x10);
    if (!code) return;
    const Addr table = load32(load32(prog + 8) + 0x24);
    for (int i = 0; i < k.n; i++) {
        bool later = false;
        for (int j = i + 1; j < k.n; j++) later |= k.k[j].slot == k.k[i].slot;
        if (later) continue;
        const Addr list = table + load32(table + (uint32_t)k.k[i].slot * 4u + 0x18);
        const uint32_t n = load16(list);
        for (uint32_t s = 0; s < n; s++) {
            const Addr at = code + ((load16(list + 2 + 2 * s) << 4) & 0xFF0u);
            t.compared++;
            for (int j = 0; j < 4; j++) {
                const uint32_t want = (k.k[i].w[j] << 16) | (k.k[i].w[j] >> 16);
                if (load32(at + 4u * j) != want) {
                    t.copyDiffer++;
                    if (t.copyShown++ < 32) {
                        const Addr arena = load32(0x009AA768u);
                        fprintf(stderr, "[main1-check] fp_standard_constants(%08X) from %08X: the copy %08X +%03X constant %d lane %d holds %08X, the patch wrote %08X; "
                                        "slots wrong when the patchers returned %u, copy then %08X; arena cursor %08X limit %08X\n", prog, (uint32_t)entry.lr, code, at - code,
                                k.k[i].slot, j, load32(at + 4u * j), want, s_patchBad, s_patchCode, load32(arena + 0x203C), load32(arena + 0x2040));
                        arenaTraceShow(at, s_patchSeq);
                    }
                    break;
                }
            }
        }
    }
}
static void constantsCheck(ppu_context* c, ppu_hook_body body, bool normalised)
{
    CheckTally& t = s_ck[0];
    const ppu_context entry = *c;
    const Addr prog = argInt(c, 3);
    Constants k;
    t.calls++;
    if (s_recPatch) { runBody(c, body); t.skipped++; return; }  /* (0x2FFB1C inside 0x2FFE04's check: the outer one compares) */
    if (!s_prev2FEDB0 && !s_prev2FA518) {                        /* (the main1 / [gfx] hooks are set by now: the recorders go in front) */
        arenaTraceOn();
        s_prev2FEDB0 = ppu_hook_get(0x002FEDB0);
        ppu_hook_set(0x002FEDB0, rec2FEDB0);
        s_prev2FA518 = ppu_hook_get(0x002FA518);
        ppu_hook_set(0x002FA518, rec2FA518);
    }
    const bool mine = !(normalised && half(prog + 0x78) >= 0) && standardConstants(c, prog, argInt(c, 4), k);
    s_handedN = 0; s_handedOver = false; s_patchBad = 0; s_recPatch = 1;
    runBody(c, body);
    s_recPatch = 0;
    if (!mine) { t.skipped++; return; }
    /* the values: the game's calls to the patchers, in order, against the PC's list (the same slots, the same order,
     * the same words; 0x2FFE04's extra normalised constant declines above, so the lists have the same length) */
    t.compared++;
    bool same = !s_handedOver && s_handedN == k.n;
    for (int i = 0; same && i < k.n; i++) same = s_handed[i].slot == k.k[i].slot && !memcmp(s_handed[i].w, k.k[i].w, 16);
    if (!same) {
        t.wrong++;
        if (t.shown++ < 8) {
            fprintf(stderr, "[main1-check] fp_standard_constants(%08X) from %08X: the game handed %d constants, the PC %d:", prog, (uint32_t)entry.lr, s_handedN, k.n);
            for (int i = 0; i < s_handedN && i < 16; i++)
                fprintf(stderr, " g%d=%08X,%08X,%08X,%08X", s_handed[i].slot, s_handed[i].w[0], s_handed[i].w[1], s_handed[i].w[2], s_handed[i].w[3]);
            for (int i = 0; i < k.n; i++) fprintf(stderr, " p%d=%08X,%08X,%08X,%08X", k.k[i].slot, k.k[i].w[0], k.k[i].w[1], k.k[i].w[2], k.k[i].w[3]);
            fprintf(stderr, "\n");
        }
    }
    compareConstants(t, prog, k, entry);
}
void fp_standard_constants_check(ppu_context* c, ppu_hook_body body) { constantsCheck(c, body, false); }
void fp_standard_constants_n_check(ppu_context* c, ppu_hook_body body) { constantsCheck(c, body, true); }
void fp_bind_program_check(ppu_context* c, ppu_hook_body body)
{
    CheckTally& t = s_ck[1];
    const ppu_context entry = *c;
    const Addr prog = argInt(c, 3);
    t.calls++;
    if (!s_prev54B010) {                                         /* (the [gfx] hook is set by now: the recorder goes in front of it) */
        s_prev54B010 = ppu_hook_get(0x0054B010);
        ppu_hook_set(0x0054B010, rec54B010);
    }
    const bool sets = load8(prog + 0x14) && load32(prog + 0x10);
    const uint32_t want = sets ? programAddress(c, load32(prog + 0x10)) : 0;
    s_recCalls = 0; s_recRetries = 0; s_rec54B010 = 1;
    runBody(c, body);
    s_rec54B010 = 0;
    t.compared++;
    t.otherCalls += s_recRetries;
    if (s_recCalls != (sets ? 1u : 0u) || (sets && s_recValue != want) || load8(prog + 0x14)) {
        t.wrong++;
        if (t.shown++ < 8)
            fprintf(stderr, "[main1-check] fp_bind_program(%08X) from %08X: game %u calls value %08X flag %u, pc %u calls value %08X\n", prog, (uint32_t)entry.lr,
                    s_recCalls, s_recValue, load8(prog + 0x14), sets ? 1u : 0u, want);
    }
}
/* where the game's push put its bytes: the same block after the fill it had, or the start of the next one */
static void compareRing(CheckTally& t, const char* fn, Addr ring, uint32_t blockBefore, uint32_t usedBefore, const uint32_t* w, const bool* care, uint32_t words, uint32_t lr)
{
    const uint32_t bytes = 4 * words, block = load32(ring + 0x18), used = load32(ring + 0x1C);
    Addr at;
    if (block == blockBefore && used == usedBefore + bytes) at = load32(load32(ring) + 8u * block) + usedBefore;
    else if (block != blockBefore && used == bytes) at = load32(load32(ring) + 8u * block);
    else { t.skipped++; return; }                                /* (the sound thread took the queue in between) */
    t.compared++;
    for (uint32_t i = 0; i < words; i++)
        if (care[i] && load32(at + 4 * i) != w[i]) {
            t.wrong++;
            if (t.shown++ < 8) fprintf(stderr, "[main1-check] %s from %08X: word %u game %08X pc %08X\n", fn, lr, i, load32(at + 4 * i), w[i]);
            return;
        }
}
void audio_param_command_check(ppu_context* c, ppu_hook_body body)
{
    CheckTally& t = s_ck[2];
    const ppu_context entry = *c;
    t.calls++;
    const Addr ring = paramQueue(c) + 0x18;
    uint32_t w[5];
    paramCommand(c, w);
    const bool care[5] = {true, false, true, true, true};
    const uint32_t block = load32(ring + 0x18), used = load32(ring + 0x1C);
    runBody(c, body);
    compareRing(t, "audio_param_command", ring, block, used, w, care, 5, (uint32_t)entry.lr);
}
void audio_queue_push_check(ppu_context* c, ppu_hook_body body)
{
    CheckTally& t = s_ck[3];
    const ppu_context entry = *c;
    t.calls++;
    const Addr ring = argInt(c, 3) + 0x18, msg = argInt(c, 4);
    const uint32_t n = (uint32_t)c->gpr[5] & 0xFFFFu;
    if (n > 256 || (n & 3)) { runBody(c, body); t.skipped++; return; }
    uint32_t w[64]; bool care[64];
    for (uint32_t i = 0; i < n / 4; i++) { w[i] = load32(msg + 4 * i); care[i] = true; }
    w[0] = (n << 16) | (w[0] & 0xFFFFu);
    const uint32_t block = load32(ring + 0x18), used = load32(ring + 0x1C);
    runBody(c, body);
    compareRing(t, "audio_queue_push", ring, block, used, w, care, n / 4, (uint32_t)entry.lr);
}

/* (the check reads the scissor packet the game's 0x21EBA4 writes inline at the GCM head (0x549790's words; that setter
 * is only called when the buffer is full). The words from the head before the call to the head after are walked packet
 * by packet (count = header bits 18-28; the host-block markers are packets too); a jump, a call or a walk that does not
 * end at the head is not compared. Two earlier versions searched words (forward, then back) and met stale words or a
 * marker's id word as a header, 2026-12-22.) */
void surface_apply_check(ppu_context* c, ppu_hook_body body)
{
    CheckTally& t = s_ck[4];
    const ppu_context entry = *c;
    t.calls++;
    const Addr surface = argInt(c, 3), e = argInt(c, 4), gcmAt = load32(tocWord(c, -0x7C78) - 0x7FF0);
    const Scissor sc = clipToSurface(surface, e);
    const uint32_t want[2] = {((uint32_t)sc.w << 16) | ((uint32_t)sc.x & 0xFFFFu), ((uint32_t)sc.h << 16) | ((load32(surface + 4) - (uint32_t)sc.bottom) & 0xFFFFu)};
    const Addr gcm = load32(gcmAt), before = load32(gcm + 8);
    runBody(c, body);
    const Addr after = load32(load32(gcmAt) + 8);
    if (load32(gcmAt) != gcm || after < before || after - before > 0x4000) { t.skipped++; return; }
    {                                                            /* (the entry as the game's run left it: the same clip, else not compared) */
        const Scissor again = clipToSurface(surface, e);
        if (again.x != sc.x || again.bottom != sc.bottom || again.w != sc.w || again.h != sc.h) { t.skipped++; return; }
    }
    Addr found = 0, a = before;
    while (a < after) {
        const uint32_t h = load32(a);
        if (h == 0) { a += 4; continue; }
        if ((h & 0xE0000003u) == 0x20000000u || (h & 3u) != 0 || (h & 0xE0000000u) != 0) break;   /* (jump / call / not a method header) */
        const uint32_t n = (h >> 18) & 0x7FFu;
        if ((h & 0xFFFCu) == 0x08C0u && n >= 2) found = a;
        a += 4u * (n + 1u);
    }
    if (a != after || !found) { t.skipped++; return; }
    t.compared++;
    if (load32(found + 4) != want[0] || load32(found + 8) != want[1]) {
        t.wrong++;
        if (t.shown++ < 8) fprintf(stderr, "[main1-check] surface_apply(%08X, %08X) from %08X: scissor game %08X %08X pc %08X %08X\n", surface, e, (uint32_t)entry.lr,
                                   load32(found + 4), load32(found + 8), want[0], want[1]);
    }
}
/* surface_push: the entry the game made and the count (its 0x21EBA4 runs as PC code inside the check: checked alone above) */
void surface_push_check(ppu_context* c, ppu_hook_body body)
{
    CheckTally& t = s_ck[5];
    const ppu_context entry = *c;
    t.calls++;
    const Addr stack = surfaceStack(c), surface = argInt(c, 3);
    const uint32_t n = load32(stack + 4), w[5] = {surface, 0, 0, load32(surface), load32(surface + 4)};
    runBody(c, body);
    t.compared++;
    const Addr e = load32(stack) + 20u * n;
    bool same = load32(stack + 4) == n + 1;
    for (int i = 0; i < 5 && same; i++) same = load32(e + 4u * i) == w[i];
    if (!same) {
        t.wrong++;
        if (t.shown++ < 8) fprintf(stderr, "[main1-check] surface_push(%08X) from %08X: count %u -> %u, entry %08X %08X %08X %08X %08X\n", surface, (uint32_t)entry.lr,
                                   n, load32(stack + 4), load32(e), load32(e + 4), load32(e + 8), load32(e + 12), load32(e + 16));
    }
}

void draw_dispatch_check_report()
{
    for (int i = 0; i < kChecks; i++)
        if (s_ck[i].calls)
            fprintf(stderr, "[main1-check] %s: %llu calls, %llu compared, %llu not the same, %llu not compared (the game's path / queue taken)\n", kCheckName[i],
                    (unsigned long long)s_ck[i].calls, (unsigned long long)s_ck[i].compared, (unsigned long long)s_ck[i].wrong, (unsigned long long)s_ck[i].skipped);
    if (s_ck[0].calls)
        fprintf(stderr, "[main1-check] fp_standard_constants: %llu slots of the program copies held other words after the game's patch "
                        "(0 is the pass mark; the line above counts the values handed over)\n", (unsigned long long)s_ck[0].copyDiffer);
    if (s_ck[1].calls)
        fprintf(stderr, "[main1-check] fp_bind_program: %llu setter retries (no room: the setter starts again; one command)\n",
                (unsigned long long)s_ck[1].otherCalls);
    const Counts& n = s_n;
    fprintf(stderr, "[sys1] fp constants %llu calls (%llu the game's), %llu constants, %llu fetches; binds %llu (%llu ops, %llu setter calls); "
                    "sound commands %llu (%llu the game's), pushes %llu (%llu the game's), %llu slow unlocks\n",
            (unsigned long long)n.fpCalls, (unsigned long long)n.fpDeclined, (unsigned long long)n.fpConsts, (unsigned long long)n.fpFetch,
            (unsigned long long)n.binds, (unsigned long long)n.bindOps, (unsigned long long)n.bindCalls, (unsigned long long)n.audioCalls,
            (unsigned long long)n.audioGame, (unsigned long long)n.pushes, (unsigned long long)n.pushGame, (unsigned long long)n.unlockSlow);
    fprintf(stderr, "[sys1] surfaces %llu (scissor %llu ops, %llu setter calls), pushes %llu (%llu the game's: the stack grows), pops %llu\n",
            (unsigned long long)n.surfaces, (unsigned long long)n.scissorOps, (unsigned long long)n.scissorCalls, (unsigned long long)n.surfacePush,
            (unsigned long long)n.surfacePushGame, (unsigned long long)n.surfacePop);
}

void draw_dispatch_install()
{
    const char* l = getenv("PS3_PC_LOCKS");
    if (l && l[0] == '0' && !l[1]) s_inlineLocks = 0;
}

}   /* namespace game */
