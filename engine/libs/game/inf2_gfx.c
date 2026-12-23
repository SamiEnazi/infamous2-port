/*
 * inf2_gfx.c -- native/gfx stage A (2026-12-09: write it in PC language, all PS3-related things out):
 * the game's PPU-side draw submission records the PC renderer's ops directly instead of RSX/GCM command words.
 * Title knowledge for the v1.04 EBOOT (PPU-41a7d047...); hook slots: cheats/hooks.txt "[gfx]".
 * Plan and log: work/maps/native-port-plan.md (row 1, "native/gfx stage A").
 *
 * What it replaces. The game's view submission 0x47D664 -> the render-object registry 0xCE464 -> per object 0x2FDE18
 * (material bind 0x2FDAC4, mesh submit 0x301094, palettes 0x2FFE04, effects, light grid ...) writes its GPU work as
 * PS3 command words through libgcm's out-of-line setters (0x548xxx-0x54Cxxx: each one reserves room in the current
 * context {begin, end, current, callback} at [[0x9AA764]], writes header + data words big-endian, moves current) and
 * through a few inline writers (the entity mesh draw 0x34BD2C). The walker then decoded every one of those words
 * back into registers and draw events on the draw thread.
 *
 * Now each hooked setter / draw writer, called on the game's current context, appends the ops its words stand for
 * (ps3_pcr.h: REGS (method, value) pairs, CONST rows, DRAW index array + count) to an INLINE NATIVE BLOCK in the
 * command buffer -- one NO_OPERATION payload the walker hands to the draw thread whole (rsx_pcr_lists.c
 * rsx_pcr_inline_run), where the native executor takes the draws its objects cover and the engine the rest. Calls
 * that follow each other with nothing written between them share one block: the last block is extended in place
 * (ps3_pcr.h protocol: nothing after it in the buffer, the FIFO put unchanged since it began, a compare-and-swap on
 * its committed count that the walker's seal makes fail). Anything else the game writes between two calls (an
 * unhooked setter, an inline write, a CALL into a job's buffer, a hole for job 204, a park) simply ends the block:
 * the order of everything in the buffer stays the game's own.
 *
 * Each setter's ops are its words, value for value (transliterated from the lifted function, including the
 * registers it leaves for its caller). A call this file cannot take (another context, no room before the buffer's
 * end -- the game's own callback then wraps it --, a page the store protocol must see, a method the walker acts on)
 * runs the game's function as before. Big-endian ends at the setter's arguments: the ops are host-order.
 *
 * Switch PS3_PC_PPU_NATIVE (bitmask, default 1023; needs PS3_PC_RENDER bit 4, the native lists):
 *    1  state setters: generic one-register 0x54BB60, stencil 0x5492D0 / 0x549360 / 0x549410, vertex arrays
 *       0x549CF0 / 0x549D90 / 0x549EA0, surface 0x548D90, colour masks 0x549120 / 0x5491D0, 0x549260, 0x548F10
 *    2  transform constants 0x54AA20 / 0x54AB60 / 0x54AC30 (1, 3, 4 rows)
 *    4  texture units 0x54B080, fragment program 0x54AF30
 *    8  viewport + depth range 0x549630
 *   16  the entity mesh draw 0x34BD2C (vertex arrays + index draw: the native executor's PCR_OP_DRAW)
 *   32  (stage B) transform programs as prepared records 0x54A770 (PCR_OP_VPROG; converted once, checked per bind)
 *       and their bind words 0x54A650 (start, attribute masks, the program's constants)
 *   64  (stage B) the mesh's vertex formats 0x2FA220 as one op run, cellGcmSetDrawArrays 0x54A220 and
 *       SetDrawIndexArray 0x54A340 (triangles: PCR_OP_DRAW; other primitives: PCR_OP_DRAWX)
 *  128  (stage B) the surface block 0x54B9E0
 *  512  (stage D) the transport: ops go to host blocks of the renderer's pool, the command buffer keeps a 3-word
 *       ordering marker per block (off: the ops ride inside the command buffer, stage A's inline blocks)
 *  256  (stage C) immediate-mode draws (BEGIN .. attribute setters .. END at the light grid / effect / ribbon / pass
 *       sites) as one PCR_OP_IMM each, the draw's words prepared in PC order in a ring
 *       (bit 2 also takes the four-float constant 0x54A980, bit 4 the fragment program address 0x54B010 and the
 *       texture unit off 0x54B1B0)
 * 1024  (opt-in) whole bind functions as one native each: the material bind 0x2FDAC4 (with bits 4 and 32)
 *    0  everything as before (PS3 command words)
 * PS3_PC_PPU_NATIVE_S=<s>: the [gfx] counters line every <s> seconds of hook traffic (default 10; 0 = never).
 */
#include "../../runtime/ppu/ppu_context.h"
#include "inf2_ab.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../../include/ps3emu/ps3_pcr.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef uint32_t u32;
typedef uint64_t u64;

extern uint8_t* vm_base;
extern unsigned char g_ppu_st_pmap[1u << 20];
void ppu_store_pm_recheck(uint32_t ea, uint32_t n);
void ppu_lean_st32(uint32_t ea, uint32_t v);
void* ps3_module_ppu_fn(uint32_t guest_addr);
u32 gcm_fifo_put_now(void);   /* cellGcmSys.c: the put the game last published */

#define TOC          0x009DB730u
#define GCM_CUR_PTR  0x009AA764u   /* -> &gCellGcmCurrentContext */

/* ---- guest memory --------------------------------------------------------------------------------------------- */
typedef uint32_t __attribute__((aligned(1))) gx_u32u;
typedef uint16_t __attribute__((aligned(1))) gx_u16u;
static inline u32 R32(u32 ea) { return __builtin_bswap32(*(volatile const gx_u32u*)(vm_base + ea)); }
static inline u32 R16(u32 ea) { return __builtin_bswap16(*(volatile const gx_u16u*)(vm_base + ea)); }
static inline u32 R8(u32 ea) { return *(volatile const uint8_t*)(vm_base + ea); }
static inline int pm_fast(u32 ea) { return __atomic_load_n(&g_ppu_st_pmap[ea >> 12], __ATOMIC_RELAXED) == 1u; }
static inline void W32(u32 ea, u32 v)   /* a guest store as the lean lift makes it */
{
    if (__builtin_expect(pm_fast(ea), 1)) {
        *(volatile gx_u32u*)(vm_base + ea) = __builtin_bswap32(v);
        __atomic_signal_fence(__ATOMIC_SEQ_CST);
        if (__builtin_expect(!pm_fast(ea), 0)) ppu_store_pm_recheck(ea, 4);
        return;
    }
    ppu_lean_st32(ea, v);
}
/* every page of [ea, ea + n) takes plain stores (the command buffer: it should; else the setter runs as before) */
static inline int range_fast(u32 ea, u32 n)
{
    for (u32 p = ea >> 12, q = (ea + n - 1u) >> 12; p <= q; p++)
        if (__atomic_load_n(&g_ppu_st_pmap[p], __ATOMIC_RELAXED) != 1u) return 0;
    return 1;
}
static inline void range_recheck(u32 ea, u32 n)
{
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    if (!range_fast(ea, n)) ppu_store_pm_recheck(ea, n);
}

/* the lift's rlwinm / rlwimi in 64-bit mode (engine/tools/ppu_lifter.py ppc_rlw64), for the registers left behind */
static inline u64 rlw(u64 rs, int sh, int mb, int me, u64 ra, int insert)
{
    u32 w = (u32)rs; sh &= 31;
    const u32 rw = sh ? ((w << sh) | (w >> (32 - sh))) : w;
    const u64 r = ((u64)rw << 32) | rw;
    const int x = mb + 32, y = me + 32;
    const u64 m = (x <= y) ? ((~0ull >> x) & (~0ull << (63 - y))) : ((~0ull >> x) | (~0ull << (63 - y)));
    return insert ? ((r & m) | (ra & ~m)) : (r & m);
}

/* ---- configuration and counters -------------------------------------------------------------------------------- */
static int s_mask;           /* PS3_PC_PPU_NATIVE (0 until install) */
static int s_stats_s = 10;
enum { D_CTX, D_ROOM, D_PAGE, D_METHOD, D_OFF, D_SHAPE, D_N };
static u64 s_rec_calls, s_rec_words, s_blocks, s_ext, s_sealed, s_dec[D_N], s_draws;
static u64 s_t_last;

/* (2026-12-09 fix) per-call costs of the recorder kept to loads: the lists switch read once (PS3_PC_RENDER is read once
 * by the engine too), the published put read straight from the control page (cellGcmSys.c gcm_fifo_put_now) */
static int s_lists_on = -1;
static inline int lists_on(void) { int v = s_lists_on; if (__builtin_expect(v < 0, 0)) s_lists_on = v = rsx_pcr_lists_on(); return v; }
static u32 s_put_ea;
static inline u32 put_now(void)
{
    if (__builtin_expect(!s_put_ea, 0)) { extern u32 gcm_fifo_control_ea(void); s_put_ea = gcm_fifo_control_ea(); if (!s_put_ea) return gcm_fifo_put_now(); }
    return R32(s_put_ea);
}

/* ---- the recorder -------------------------------------------------------------------------------------------- */
/* the last block of the current context: where it starts, its committed op words, the put when it began */
static struct { u32 ctx, blk, n, put0; } s_r;
/* (stage D) the last HOST block: its marker's end in the command buffer, its committed op words */
static struct { u32 ctx, mk_end, n, put0; pcr_hblk* b; } s_h;
static u64 s_hblocks, s_hext, s_hnone;

static inline u32 cur_ctx(void) { return R32(R32(GCM_CUR_PTR)); }
static inline u32 blk_hdr(u32 n) { return 0x40000000u | ((2u + n) << 18) | 0x0100u; }
/* a JUMP to its own address at the write head: the game's "park" (cellGcmSys.c); never extended over */
static inline int park_at(u32 ea)
{
    const u32 w = R32(ea);
    if ((w & 0xE0000003u) == 0x20000000u) return (w & 0x000FFFFCu) == (ea & 0x000FFFFCu);
    if ((w & 3u) == 1u) return (w & 0x000FFFFCu) == (ea & 0x000FFFFCu);
    return 0;
}

static void stats_line(void);
static inline void imm_guard(void);   /* stage C */

/* ---- (2026-12-09) PS3_PC_GFX_PROF=1: who calls the recorder, and what plain PS3 words break its blocks --------------
 * Research only. Per hooked call: (hook, caller lr, caller's caller lr) counted. Per new host block whose predecessor
 * ended because other words were written after its marker: those words decoded (method headers) and counted by
 * method, and the (last hooked caller -> next hooked caller) pair counted. Printed and reset every 4M calls ([gfxprof]). */
static int s_prof = -1;
static u32 s_prof_lr, s_prof_lr2, s_prof_hook, s_prof_plr;
#define PT_N 4096u
static struct { u32 hook, lr, lr2, n; } s_pt[PT_N];
static struct { u32 m, hdrs, words; } s_pm[PT_N];
static struct { u32 a, b, n, w; } s_pb[PT_N];
static u64 s_prof_calls, s_prof_breaks, s_prof_bwords, s_prof_one[6];   /* 1-word breaks: jump, call, return, nop, header, other */
static void prof_dump(void)
{
    char line[200];
    fprintf(stderr, "[gfxprof] %llu hooked calls, %llu block breaks by %llu foreign words; top callers (hook lr lr2 calls):" "\n",
            (unsigned long long)s_prof_calls, (unsigned long long)s_prof_breaks, (unsigned long long)s_prof_bwords);
    for (int k = 0; k < 40; k++) {
        u32 bi = ~0u, bn = 0; for (u32 i = 0; i < PT_N; i++) if (s_pt[i].n > bn) { bn = s_pt[i].n; bi = i; }
        if (bi == ~0u) break;
        snprintf(line, sizeof line, "[gfxprof] call %06X lr %08X lr2 %08X %u", s_pt[bi].hook, s_pt[bi].lr, s_pt[bi].lr2, bn);
        fprintf(stderr, "%s" "\n", line); s_pt[bi].n = 0;
    }
    for (int k = 0; k < 30; k++) {
        u32 bi = ~0u, bn = 0; for (u32 i = 0; i < PT_N; i++) if (s_pm[i].words > bn) { bn = s_pm[i].words; bi = i; }
        if (bi == ~0u) break;
        fprintf(stderr, "[gfxprof] foreign method %04X headers %u words %u" "\n", s_pm[bi].m, s_pm[bi].hdrs, bn); s_pm[bi].words = 0;
    }
    for (int k = 0; k < 30; k++) {
        u32 bi = ~0u, bn = 0; for (u32 i = 0; i < PT_N; i++) if (s_pb[i].n > bn) { bn = s_pb[i].n; bi = i; }
        if (bi == ~0u) break;
        fprintf(stderr, "[gfxprof] break after lr %08X before lr %08X: %u (%u words)" "\n", s_pb[bi].a, s_pb[bi].b, bn, s_pb[bi].w); s_pb[bi].n = 0;
    }
    fprintf(stderr, "[gfxprof] one-word breaks: jump %llu, call %llu, return %llu, nop %llu, header %llu, other %llu\n",
            (unsigned long long)s_prof_one[0], (unsigned long long)s_prof_one[1], (unsigned long long)s_prof_one[2],
            (unsigned long long)s_prof_one[3], (unsigned long long)s_prof_one[4], (unsigned long long)s_prof_one[5]);
    memset(s_prof_one, 0, sizeof s_prof_one);
    memset(s_pt, 0, sizeof s_pt); memset(s_pm, 0, sizeof s_pm); memset(s_pb, 0, sizeof s_pb);
    s_prof_breaks = s_prof_bwords = 0;
}
static void prof_call(u32 hook, ppu_context* c)
{
    const u32 lr = (u32)c->lr, r1 = (u32)c->gpr[1];
    u32 lr2 = 0;
    if (r1 >= 0x10000u && r1 < 0xF0000000u) { const u32 bc = R32(r1 + 4u); if (bc > r1 && bc < 0xF0000000u) lr2 = R32(bc + 20u); }
    s_prof_plr = s_prof_lr; s_prof_lr = lr; s_prof_lr2 = lr2; s_prof_hook = hook;
    u32 h = ((hook * 0x9E3779B1u) ^ (lr * 0x85EBCA6Bu) ^ (lr2 * 0xC2B2AE35u)) >> 20;
    for (u32 k = 0; k < 64u; k++, h = (h + 1u) & (PT_N - 1u)) {
        if (s_pt[h].n && (s_pt[h].hook != hook || s_pt[h].lr != lr || s_pt[h].lr2 != lr2)) continue;
        s_pt[h].hook = hook; s_pt[h].lr = lr; s_pt[h].lr2 = lr2; s_pt[h].n++; break;
    }
    if ((++s_prof_calls & ((1u << 22) - 1u)) == 0u) prof_dump();
}
/* the words other code wrote between a block's marker end and cur (a new block starts at cur) */
static void prof_break(u32 from, u32 to)
{
    if (to <= from || to - from > (256u << 10)) return;
    s_prof_breaks++;
    u32 nw = 0;
    for (u32 a = from; a < to; ) {
        const u32 w = R32(a);
        if ((w & 0xE0000003u) == 0x20000000u || (w & 3u) == 1u || (w & 3u) == 2u || w == 0u) { a += 4u; nw++; continue; }
        const u32 m = w & 0xFFFCu, n = (w >> 18) & 0x7FFu;
        u32 h = (m * 0x9E3779B1u) >> 20;
        for (u32 k = 0; k < 64u; k++, h = (h + 1u) & (PT_N - 1u)) {
            if (s_pm[h].hdrs && s_pm[h].m != m) continue;
            s_pm[h].m = m; s_pm[h].hdrs++; s_pm[h].words += 1u + n; break;
        }
        nw += 1u + n; a += 4u * (1u + n);
    }
    s_prof_bwords += nw;
    if (to - from == 4u) {
        const u32 w = R32(from);
        s_prof_one[(w & 0xE0000003u) == 0x20000000u ? 0 : (w & 3u) == 2u ? 1 : w == 0x00020000u ? 2 : w == 0u ? 3 : (w & 3u) == 0u ? 4 : 5]++;
    }
    u32 h = ((s_prof_plr * 0x9E3779B1u) ^ (s_prof_lr * 0x85EBCA6Bu)) >> 20;
    for (u32 k = 0; k < 64u; k++, h = (h + 1u) & (PT_N - 1u)) {
        if (s_pb[h].n && (s_pb[h].a != s_prof_plr || s_pb[h].b != s_prof_lr)) continue;
        s_pb[h].a = s_prof_plr; s_pb[h].b = s_prof_lr; s_pb[h].n++; s_pb[h].w += nw; break;
    }
}
#define PROF_ENTER(a) do { if (__builtin_expect(s_prof != 0, 0)) { if (s_prof < 0) { const char* pe = getenv("PS3_PC_GFX_PROF"); s_prof = pe && *pe == '1'; } if (s_prof > 0) prof_call((a), c); } } while (0)

/* Append k op words for context ctx; 1 = recorded (the command buffer holds them, current moved), 0 = not (the
 * caller runs the game's function). */
static u32 s_rec_head, s_rec_head_ctx;   /* (gfx2) the write head right after the last recorded ops (captures start there) */
static int rec_put0(u32 ctx, const u32* ops, u32 k);
static int rec_put(u32 ctx, const u32* ops, u32 k)
{
    const int r = rec_put0(ctx, ops, k);
    if (r) { s_rec_head = R32(ctx + 8u); s_rec_head_ctx = ctx; }
    return r;
}
static int rec_put0(u32 ctx, const u32* ops, u32 k)
{
    imm_guard();
    if (!k || k > PCR_INLINE_MAXOPS) { s_dec[D_SHAPE]++; return 0; }
    if (ctx != cur_ctx() || !lists_on()) { s_dec[D_CTX]++; return 0; }
    const u32 cur = R32(ctx + 8), end = R32(ctx + 4);
    /* (stage D, bit 512) the ops go to a host block; the command buffer gets a 3-word ordering marker per block */
    if (s_mask & 512) {
        if (s_h.b && s_h.ctx == ctx && cur == s_h.mk_end && s_h.n + k <= PCR_HBLK_WORDS) {
            memcpy(s_h.b->w + s_h.n, ops, 4u * (size_t)k);
            u32 exp = s_h.n;
            /* (2026-12-09 fix) no put published since the marker (this thread publishes it): the walker cannot have met
             * the marker, so a plain release store extends the block; otherwise the CAS against its seal */
            if (put_now() == s_h.put0 ? (__atomic_store_n(&s_h.b->S, s_h.n + k, __ATOMIC_RELEASE), 1)
                : __atomic_compare_exchange_n(&s_h.b->S, &exp, s_h.n + k, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                s_h.n += k;
                s_hext++; s_rec_calls++; s_rec_words += k;
                if (__builtin_expect((s_rec_calls & 0xFFFFu) == 0u, 0)) stats_line();
                return 1;
            }
            s_sealed++;
        }
        if (k <= PCR_HBLK_WORDS && cur + 12u <= end && cur >= R32(ctx) && range_fast(cur, 12u)) {
            if (__builtin_expect(s_prof > 0, 0) && s_h.b && s_h.ctx == ctx && cur != s_h.mk_end) prof_break(s_h.mk_end, cur);
            u32 id = 0;
            pcr_hblk* hb = rsx_pcr_hblk_get(&id);
            if (hb) {
                memcpy(hb->w, ops, 4u * (size_t)k);
                __atomic_store_n(&hb->S, k, __ATOMIC_RELEASE);
                u32* p = (u32*)(vm_base + cur);
                /* (2026-12-09) a 16-byte marker (count 3; the walker takes both) did not remove the one-NOP breaks
                 * (~470 a frame): they are not alignment padding; 12 bytes kept */
                p[0] = __builtin_bswap32(0x00080100u);
                p[1] = __builtin_bswap32(PCR_HBLK_MAGIC);
                p[2] = __builtin_bswap32(id);
                range_recheck(cur, 12u);
                W32(ctx + 8u, cur + 12u);
                s_h.ctx = ctx; s_h.mk_end = cur + 12u; s_h.n = k; s_h.b = hb; s_h.put0 = put_now();
                s_hblocks++; s_rec_calls++; s_rec_words += k;
                if (__builtin_expect((s_rec_calls & 0xFFFFu) == 0u, 0)) stats_line();
                return 1;
            }
            s_hnone++;
        }
    }
    if (s_r.blk && s_r.ctx == ctx && cur == s_r.blk + 12u + 4u * s_r.n && s_r.n + k <= PCR_INLINE_MAXOPS &&
        cur + 4u * k <= end && put_now() == s_r.put0 && R32(s_r.blk + 4u) == PCR_INLINE_MAGIC &&
        !park_at(cur) && range_fast(cur, 4u * k)) {
        memcpy(vm_base + cur, ops, 4u * (size_t)k);
        range_recheck(cur, 4u * k);
        u32 exp = s_r.n;
        if (__atomic_compare_exchange_n((u32*)(vm_base + s_r.blk + 8u), &exp, s_r.n + k, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            s_r.n += k;
            *(volatile u32*)(vm_base + s_r.blk) = __builtin_bswap32(blk_hdr(s_r.n));   /* advisory count */
            W32(ctx + 8u, cur + 4u * k);
            s_ext++; s_rec_calls++; s_rec_words += k;
            if (__builtin_expect((s_rec_calls & 0xFFFFu) == 0u, 0)) stats_line();
            return 1;
        }
        s_sealed++;   /* the walker took the block: a new one starts where it ends (= cur) */
    }
    const u32 bytes = 12u + 4u * k;
    if (cur + bytes > end || cur < R32(ctx)) { s_dec[D_ROOM]++; return 0; }
    if (!range_fast(cur, bytes)) { s_dec[D_PAGE]++; return 0; }
    u32* p = (u32*)(vm_base + cur);
    p[0] = __builtin_bswap32(blk_hdr(k));
    p[1] = __builtin_bswap32(PCR_INLINE_MAGIC);
    p[2] = k;
    memcpy(p + 3, ops, 4u * (size_t)k);
    range_recheck(cur, bytes);
    W32(ctx + 8u, cur + bytes);
    s_r.ctx = ctx; s_r.blk = cur; s_r.n = k; s_r.put0 = put_now();
    s_blocks++; s_rec_calls++; s_rec_words += k;
    if (__builtin_expect((s_rec_calls & 0xFFFFu) == 0u, 0)) stats_line();
    return 1;
}

/* ops builders (host-order) */
typedef struct { u32 w[96]; u32 n; } ob;
static inline void ob_regs(ob* b, const u32* mv, u32 c)   /* c (method, value) pairs */
{
    b->w[b->n++] = ((u32)PCR_OP_REGS << 24) | (1u + 2u * c);
    b->w[b->n++] = c;
    for (u32 i = 0; i < 2u * c; i++) b->w[b->n++] = mv[i];
}
static inline void ob_const(ob* b, u32 slot, const u32* words, u32 nvec)
{
    b->w[b->n++] = ((u32)PCR_OP_CONST << 24) | (2u + 4u * nvec);
    b->w[b->n++] = slot;
    b->w[b->n++] = nvec;
    for (u32 i = 0; i < 4u * nvec; i++) b->w[b->n++] = words[i];
}

/* A method a block may carry: subchannel 0, no method the walker acts on itself (references, semaphores, reports,
 * labels), no draw / clear / upload window (those come as their own ops or not at all). */
static inline int method_ok(u32 m)
{
    if (m & ~0x1FFCu) return 0;
    if (m <= 0x006Cu || (m >= 0x0100u && m <= 0x010Cu)) return 0;
    if (m >= 0x0B80u && m < 0x0C00u) return 0;
    if (m == 0x1800u || m == 0x1808u || m == 0x1814u || m == 0x1818u || m == 0x1824u || m == 0x1D94u) return 0;
    if (m >= 0x1D6Cu && m <= 0x1D74u) return 0;
    if (m >= 0x1EFCu && m < 0x1F80u) return 0;
    if (m >= 0x1FFCu) return 0;
    return 1;
}

#define ARG(i) ((u32)c->gpr[i])
#define DECLINE() do { ppu_hook_call(c, body); return; } while (0)

/* ---- 1: state setters -------------------------------------------------------------------------------------------- */
static void hk_54BB60(ppu_context* c, ppu_hook_body body)   /* (ctx, method, value): one register */
{
    PROF_ENTER(0x54BB60u);
    const u32 ctx = ARG(3), m = ARG(4), v = ARG(5);
    if (!(s_mask & 1) || !method_ok(m)) { if (s_mask & 1) s_dec[D_METHOD]++; DECLINE(); }
    const u32 cur = R32(ctx + 8u), end = R32(ctx + 4u);
    ob b; b.n = 0; const u32 mv[2] = { m, v }; ob_regs(&b, mv, 1);
    if (!rec_put(ctx, b.w, b.n)) DECLINE();
    c->gpr[4] = c->gpr[4] | 0x40000u; c->gpr[9] = cur; c->gpr[12] = end;
}
static void hk_5492D0(ppu_context* c, ppu_hook_body body)   /* 0x032C, 0x034C = r4 */
{
    PROF_ENTER(0x5492D0u);
    if (!(s_mask & 1)) DECLINE();
    const u32 ctx = ARG(3), v = ARG(4), cur = R32(ctx + 8u);
    ob b; b.n = 0; const u32 mv[4] = { 0x032Cu, v, 0x034Cu, v }; ob_regs(&b, mv, 2);
    if (!rec_put(ctx, b.w, b.n)) DECLINE();
    c->gpr[10] = (u64)(cur + 0x10u);
}
static void hk_549360(ppu_context* c, ppu_hook_body body)   /* 0x0330.. = r4 r5 r6, 0x0350.. = r4 r5 r6 */
{
    PROF_ENTER(0x549360u);
    if (!(s_mask & 1)) DECLINE();
    const u32 ctx = ARG(3), a = ARG(4), d = ARG(5), e = ARG(6);
    ob b; b.n = 0; const u32 mv[12] = { 0x0330u, a, 0x0334u, d, 0x0338u, e, 0x0350u, a, 0x0354u, d, 0x0358u, e }; ob_regs(&b, mv, 6);
    if (!rec_put(ctx, b.w, b.n)) DECLINE();
    c->gpr[10] = 0xC0350u;
}
static void hk_549410(ppu_context* c, ppu_hook_body body)   /* 0x033C.. = r4 r5 r6, 0x035C.. = r4 r5 r6 */
{
    PROF_ENTER(0x549410u);
    if (!(s_mask & 1)) DECLINE();
    const u32 ctx = ARG(3), a = ARG(4), d = ARG(5), e = ARG(6);
    ob b; b.n = 0; const u32 mv[12] = { 0x033Cu, a, 0x0340u, d, 0x0344u, e, 0x035Cu, a, 0x0360u, d, 0x0364u, e }; ob_regs(&b, mv, 6);
    if (!rec_put(ctx, b.w, b.n)) DECLINE();
    c->gpr[10] = 0xC035Cu;
}
static void hk_549CF0(ppu_context* c, ppu_hook_body body)   /* vertex array offset: 0x1680 + 4 * r4 = r5 | r6 */
{
    PROF_ENTER(0x549CF0u);
    if (!(s_mask & 1)) DECLINE();
    const u32 ctx = ARG(3), m7 = (u32)rlw(c->gpr[4], 2, 0, 29, 0, 0) + 0x1680u, v = (u32)(c->gpr[5] | c->gpr[6]);
    if (!method_ok(m7)) { s_dec[D_METHOD]++; DECLINE(); }
    const u32 end = R32(ctx + 4u);
    ob b; b.n = 0; const u32 mv[2] = { m7, v }; ob_regs(&b, mv, 1);
    if (!rec_put(ctx, b.w, b.n)) DECLINE();
    c->gpr[6] = c->gpr[5] | c->gpr[6]; c->gpr[7] = (rlw(c->gpr[4], 2, 0, 29, 0, 0) + 0x1680u) | 0x40000u; c->gpr[12] = end;
}
static void hk_549D90(ppu_context* c, ppu_hook_body body)   /* vertex array format: 0x1740 + 4 * r4 = packed r5..r8 */
{
    PROF_ENTER(0x549D90u);
    if (!(s_mask & 1)) DECLINE();
    const u32 ctx = ARG(3);
    u64 r5 = rlw(c->gpr[6], 4, 0, 27, c->gpr[5], 1);
    r5 = rlw(c->gpr[7], 8, 0, 23, r5, 1);
    r5 = rlw(c->gpr[8], 16, 0, 15, r5, 1);
    const u64 r10 = rlw(c->gpr[4], 2, 0, 29, 0, 0) + 0x1740u;
    if (!method_ok((u32)r10)) { s_dec[D_METHOD]++; DECLINE(); }
    ob b; b.n = 0; const u32 mv[2] = { (u32)r10, (u32)r5 }; ob_regs(&b, mv, 1);
    if (!rec_put(ctx, b.w, b.n)) DECLINE();
    c->gpr[5] = r5; c->gpr[10] = r10 | 0x40000u;
}
static void hk_549EA0(ppu_context* c, ppu_hook_body body)   /* vertex array off: 0x1740 + 4 * r4 = 2 */
{
    PROF_ENTER(0x549EA0u);
    if (!(s_mask & 1)) DECLINE();
    const u32 ctx = ARG(3);
    const u64 r6 = rlw(c->gpr[4], 2, 0, 29, 0, 0) + 0x1740u;
    if (!method_ok((u32)r6)) { s_dec[D_METHOD]++; DECLINE(); }
    ob b; b.n = 0; const u32 mv[2] = { (u32)r6, 2u }; ob_regs(&b, mv, 1);
    if (!rec_put(ctx, b.w, b.n)) DECLINE();
    c->gpr[5] = 2; c->gpr[6] = r6 | 0x40000u;
}
static void hk_548D90(ppu_context* c, ppu_hook_body body)   /* 0x0220 = r4 | (r4 not a power of two ? 0x10 : 0) */
{
    PROF_ENTER(0x548D90u);
    if (!(s_mask & 1)) DECLINE();
    const u32 ctx = ARG(3), end = R32(ctx + 4u);
    u64 r4 = c->gpr[4];
    if ((u32)(r4 & (r4 - 1u)) != 0u) r4 |= 0x10u;
    ob b; b.n = 0; const u32 mv[2] = { 0x0220u, (u32)r4 }; ob_regs(&b, mv, 1);
    if (!rec_put(ctx, b.w, b.n)) DECLINE();
    c->gpr[4] = r4; c->gpr[10] = end;
}
static void hk_549120(ppu_context* c, ppu_hook_body body)   /* colour masks 0x0324 / 0x0370 from four flags */
{
    PROF_ENTER(0x549120u);
    if (!(s_mask & 1)) DECLINE();
    const u32 ctx = ARG(3), cur = R32(ctx + 8u), end = R32(ctx + 4u);
    const u64 r4 = c->gpr[4], r5 = c->gpr[5], r7 = c->gpr[7];
    u64 r0 = rlw(r7, 4, 27, 27, 0, 0);
    r0 = rlw(r4, 5, 26, 26, r0, 1);
    r0 = rlw(r5, 6, 25, 25, r0, 1);
    r0 = rlw(c->gpr[6], 7, 24, 24, r0, 1);
    r0 = rlw(r0, 4, 20, 23, r0, 1);
    u64 r6 = rlw(r5, 8, 0, 23, c->gpr[6], 1);
    r0 = rlw(r0, 4, 16, 19, r0, 1);
    r6 = rlw(r4, 16, 0, 15, r6, 1);
    r6 = rlw(r7, 24, 0, 7, r6, 1);
    ob b; b.n = 0; const u32 mv[4] = { 0x0324u, (u32)r6, 0x0370u, (u32)r0 }; ob_regs(&b, mv, 2);
    if (!rec_put(ctx, b.w, b.n)) DECLINE();
    c->gpr[6] = r6; c->gpr[8] = (u64)(cur + 0x10u); c->gpr[9] = 0x40324u; c->gpr[10] = 0x40370u; c->gpr[12] = end;
}
static void hk_5491D0(ppu_context* c, ppu_hook_body body)   /* colour masks 0x0324 / 0x0370 from one word */
{
    PROF_ENTER(0x5491D0u);
    if (!(s_mask & 1)) DECLINE();
    const u32 ctx = ARG(3), cur = R32(ctx + 8u), end = R32(ctx + 4u);
    const u64 r4 = c->gpr[4];
    u64 r0 = rlw(r4, 29, 31, 31, 0, 0);
    r0 = rlw(r4, 6, 23, 23, r0, 1);
    r0 = rlw(r4, 15, 15, 15, r0, 1);
    r0 = rlw(r4, 24, 7, 7, r0, 1);
    const u64 r4n = rlw(r4, 0, 16, 27, 0, 0);
    ob b; b.n = 0; const u32 mv[4] = { 0x0324u, (u32)r0, 0x0370u, (u32)r4n }; ob_regs(&b, mv, 2);
    if (!rec_put(ctx, b.w, b.n)) DECLINE();
    c->gpr[4] = r4n; c->gpr[8] = cur; c->gpr[9] = 0x40324u; c->gpr[10] = 0x40370u; c->gpr[12] = end;
}
static void hk_549260(ppu_context* c, ppu_hook_body body)   /* 0x0A70 = r4 */
{
    PROF_ENTER(0x549260u);
    if (!(s_mask & 1)) DECLINE();
    const u32 ctx = ARG(3), cur = R32(ctx + 8u), end = R32(ctx + 4u);
    ob b; b.n = 0; const u32 mv[2] = { 0x0A70u, ARG(4) }; ob_regs(&b, mv, 1);
    if (!rec_put(ctx, b.w, b.n)) DECLINE();
    c->gpr[9] = cur; c->gpr[10] = end;
}
static void hk_548F10(ppu_context* c, ppu_hook_body body)   /* 0x0314 / 0x0318 = the low halves doubled */
{
    PROF_ENTER(0x548F10u);
    if (!(s_mask & 1)) DECLINE();
    const u32 ctx = ARG(3), end = R32(ctx + 4u);
    const u64 r4 = rlw(c->gpr[4], 16, 0, 15, c->gpr[4], 1), r5 = rlw(c->gpr[5], 16, 0, 15, c->gpr[5], 1);
    ob b; b.n = 0; const u32 mv[4] = { 0x0314u, (u32)r4, 0x0318u, (u32)r5 }; ob_regs(&b, mv, 2);
    if (!rec_put(ctx, b.w, b.n)) DECLINE();
    c->gpr[4] = r4; c->gpr[5] = r5; c->gpr[12] = end;
}

/* ---- 2: transform constants (slot r4, rows at r5) ---------------------------------------------------------------- */
static inline int const_hook(ppu_context* c, u32 nvec)
{
    const u32 ctx = ARG(3), slot = ARG(4), src = ARG(5);
    u32 w[16];
    for (u32 i = 0; i < 4u * nvec; i++) w[i] = R32(src + 4u * i);
    ob b; b.n = 0; ob_const(&b, slot, w, nvec);
    if (!rec_put(ctx, b.w, b.n)) return 0;
    const u32 l = 4u * (nvec - 1u);
    c->gpr[6] = w[l]; c->gpr[7] = w[l + 1u]; c->gpr[8] = w[l + 2u]; c->gpr[10] = w[l + 3u];
    return 1;
}
static void hk_54AA20(ppu_context* c, ppu_hook_body body)
{
    PROF_ENTER(0x54AA20u);
    if (!(s_mask & 2)) DECLINE();
    const u32 end = R32(ARG(3) + 4u);
    if (!const_hook(c, 1)) DECLINE();
    c->gpr[12] = end;
}
static void hk_54AB60(ppu_context* c, ppu_hook_body body)
{
    PROF_ENTER(0x54AB60u);
    if (!(s_mask & 2) || !const_hook(c, 3)) DECLINE();
}
static void hk_54AC30(ppu_context* c, ppu_hook_body body)
{
    PROF_ENTER(0x54AC30u);
    if (!(s_mask & 2)) DECLINE();
    const u32 end = R32(ARG(3) + 4u);
    if (!const_hook(c, 4)) DECLINE();
    c->gpr[12] = end;
}

/* ---- 4: texture unit, fragment program --------------------------------------------------------------------------- */
/* (native/gfx textures, probe) PS3_VRAMWATCH=all: the first 64 distinct bound descriptors are logged ([texsrc]: the
 * descriptor, its offset / format words, the binder's guest return addresses) and their pages protected, so the
 * write tracker names whoever writes them next (rsx_wtrack.c) */
void rsx_wt_probe_page(const void* p);
static void texsrc_note(ppu_context* c, u32 u, u32 d)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("PS3_VRAMWATCH"); on = e && !strcmp(e, "all"); }
    if (!on) return;
    static u32 seen[64]; static u32 nseen;
    for (u32 i = 0; i < nseen; i++) if (seen[i] == d) return;
    if (nseen >= 64u) return;
    seen[nseen++] = d;
    const u32 w0 = R32(d), w1 = R32(d + 4u);
    char ch[160]; int o = 0; u32 r = (u32)c->gpr[1];
    for (int i = 0; i < 5 && r >= 0x10000u && r < 0xF0000000u; i++) {
        const u32 bc = R32(r + 4u);
        if (bc <= r || bc >= 0xF0000000u) break;
        o += snprintf(ch + o, sizeof ch - (size_t)o, " <- 0x%08X", R32(bc + 20u));
        r = bc;
    }
    ch[o] = 0;
    fprintf(stderr, "[texsrc] bind unit %u descriptor 0x%08X: offset 0x%08X format 0x%08X (location %u)%s texel guest 0x%08X |"
                    " binder lr 0x%08X%s\n", u, d, w0, w1, w1 & 3u, (w1 & 3u) == 1u ? "" : " (not local)",
            (w1 & 3u) == 1u ? 0xC0000000u + w0 : 0u, (u32)c->lr, ch);
    rsx_wt_probe_page(vm_base + d);
}
static void hk_54B080(ppu_context* c, ppu_hook_body body)   /* unit r4 from the 11-word descriptor at r5 */
{
    PROF_ENTER(0x54B080u);
    texsrc_note(c, ARG(4), ARG(5));
    if (!(s_mask & 4)) DECLINE();
    const u32 ctx = ARG(3), u = ARG(4), d = ARG(5), cur = R32(ctx + 8u), end = R32(ctx + 4u);
    const u32 r7 = (u32)(((u64)u << 2) & 0xFFFFFFFFu);
    const u32 t0 = (u32)rlw(c->gpr[4], 5, 0, 26, 0, 0) + 0x1A00u;
    if (!method_ok(t0) || !method_ok(t0 + 0x1Cu) || !method_ok(r7 + 0x1840u) || !method_ok(r7 + 0x0B00u) || !method_ok(r7 + 0x1D00u)) {
        s_dec[D_METHOD]++; DECLINE();
    }
    u32 mv[22];
    for (u32 i = 0; i < 8u; i++) { mv[2 * i] = t0 + 4u * i; mv[2 * i + 1] = R32(d + 4u * i); }
    mv[16] = r7 + 0x1840u; mv[17] = R32(d + 0x20u);
    mv[18] = r7 + 0x0B00u; mv[19] = R32(d + 0x24u);
    mv[20] = r7 + 0x1D00u; mv[21] = R32(d + 0x28u);
    ob b; b.n = 0; ob_regs(&b, mv, 11);
    if (!rec_put(ctx, b.w, b.n)) DECLINE();
    c->gpr[6] = (u64)((r7 + 0x0B00u) | 0x40000u); c->gpr[7] = (u64)(t0 | 0x200000u); c->gpr[8] = (u64)(cur + 0x3Cu);
    c->gpr[9] = cur; c->gpr[10] = mv[21]; c->gpr[12] = end;
}
static void hk_54AF30(ppu_context* c, ppu_hook_body body)   /* fragment program 0x08E4, 0x1D60, texcoord controls 0x0B40 x10 */
{
    PROF_ENTER(0x54AF30u);
    if (!(s_mask & 4)) DECLINE();
    const u32 ctx = ARG(3), d = ARG(4), cur = R32(ctx + 8u), end = R32(ctx + 4u);
    const u32 r6 = R16(d + 4u), r7 = R32(d + 8u), r8 = R32(d + 0xCu), r10 = R16(d + 6u);
    u32 mv[24];
    mv[0] = 0x08E4u; mv[1] = r8; mv[2] = 0x1D60u; mv[3] = r7;
    for (u32 i = 0; i < 10u; i++) { mv[4 + 2 * i] = 0x0B40u + 4u * i; mv[5 + 2 * i] = (((r6 >> i) & 1u) << 4) | ((r10 >> i) & 1u); }
    ob b; b.n = 0; ob_regs(&b, mv, 12);
    if (!rec_put(ctx, b.w, b.n)) DECLINE();
    c->gpr[5] = (u64)(cur + 0x3Cu); c->gpr[6] = (u64)(((u64)r6 << 4) >> 10); c->gpr[7] = r7; c->gpr[8] = r8;
    c->gpr[10] = (u64)(r10 >> 10); c->gpr[12] = end;
}

/* ---- 8: viewport and depth range (ctx, x r4, y r5, w r6, h r7, zmin f1, zmax f2) ---------------------------------- */
static inline u32 fbits(float f) { u32 u; memcpy(&u, &f, 4); return u; }
static void hk_549630(ppu_context* c, ppu_hook_body body)
{
    PROF_ENTER(0x549630u);
    if (!(s_mask & 8)) DECLINE();
    const u32 ctx = ARG(3);
    const u64 r4 = c->gpr[4], r5 = c->gpr[5], r6 = c->gpr[6], r7 = c->gpr[7];
    const double f1 = c->fpr[1], f2 = c->fpr[2];
    u32 hw; { const u32 lw = R32(TOC - 0x77CCu); hw = lw; }
    float half; memcpy(&half, &hw, 4);                               /* the TOC's 0.5f */
    const float s8 = (float)(f2 - f1) * half;                        /* (zmax - zmin) / 2 */
    const float s10 = (float)(f1 + f2) * half;                       /* (zmin + zmax) / 2 */
    const float s9 = (float)(double)(int64_t)r6 * half;              /* w / 2 */
    const float s13 = (float)(double)(int64_t)r7 * half;             /* h / 2 */
    const float s12 = s9 + (float)(double)(int64_t)r4;               /* x + w / 2 */
    const float s11 = s13 + (float)(double)(int64_t)r5;              /* y + h / 2 */
    const u64 r4n = rlw(r6, 16, 0, 15, r4, 1), r5n = rlw(r7, 16, 0, 15, r5, 1);
    const u32 mv[24] = {
        0x0A00u, (u32)r4n, 0x0A04u, (u32)r5n,
        0x0394u, fbits((float)f1), 0x0398u, fbits((float)f2),
        0x0A20u, fbits(s12), 0x0A24u, fbits(s11), 0x0A28u, fbits(s10), 0x0A2Cu, 0u,
        0x0A30u, fbits(s9), 0x0A34u, fbits(-s13), 0x0A38u, fbits(s8), 0x0A3Cu, 0u };
    ob b; b.n = 0; ob_regs(&b, mv, 12);
    if (!rec_put(ctx, b.w, b.n)) DECLINE();
    c->gpr[4] = r4n; c->gpr[8] = 0x80A00u; c->gpr[10] = 0x200A20u;
    c->fpr[7] = (double)(int64_t)r5; c->fpr[8] = (double)s8; c->fpr[9] = (double)s9; c->fpr[10] = (double)s10;
    c->fpr[11] = (double)s11; c->fpr[12] = (double)s12; c->fpr[13] = -(double)s13;
}

/* ---- 16: the entity mesh draw 0x34BD2C(r3 instance, r4 mesh record, r5 context) ------------------------------------
 * The game: if the record's vertex format id (+0x4C) is not the current one ([[0x9AB804]]), 0x34BC18(id, ctx) sets the
 * formats and the id is kept; then per stream of the instance's layout (byte table at [r3+0x38]+0xD8: n, attr[16],
 * stream[16], byte offset[16]) 0x1680 + 4 * attr = [r4 + 0x38 + 4 * stream] + offset; then, for 3 * [r4+4].u16
 * indices, the index array [r4 + 0x44] (bit 31 the location) and BEGIN TRIANGLES / DRAW_INDEX_ARRAY / END. */
typedef void (*gfn)(ppu_context*);
static gfn s_f34BC18;
static void hk_34BD2C(ppu_context* c, ppu_hook_body body)
{
    PROF_ENTER(0x34BD2Cu);
    if (!(s_mask & 16)) DECLINE();
    if (__builtin_expect(!s_f34BC18, 0) && !(s_f34BC18 = (gfn)ps3_module_ppu_fn(0x0034BC18u))) DECLINE();
    const u32 inst = ARG(3), rec = ARG(4), ctx = ARG(5);
    if (ctx != cur_ctx() || !lists_on()) { s_dec[D_CTX]++; DECLINE(); }
    const u32 lay = R32(inst + 0x38u) + 0xD8u, n = R8(lay);
    if (n > 16u) { s_dec[D_SHAPE]++; DECLINE(); }
    for (u32 i = 0; i < n; i++) if (R8(lay + 1u + i) >= 16u) { s_dec[D_SHAPE]++; DECLINE(); }
    const u32 vid = R32(rec + 0x4Cu), vptr = R32(0x009AB804u);
    if (vid != R32(vptr)) {   /* the game's own format setter (its words, or its hooked setters' ops) */
        const u64 lr0 = c->lr;
        c->gpr[3] = vid; c->gpr[4] = ctx; c->gpr[2] = TOC; c->lr = 0x0034BD8Cu;
        ppu_hook_call(c, (ppu_hook_body)s_f34BC18);
        c->gpr[2] = TOC; c->lr = lr0;
        W32(vptr, R32(rec + 0x4Cu));
    }
    u32 mv[32];
    for (u32 i = 0; i < n; i++) {
        mv[2 * i] = 0x1680u + 4u * R8(lay + 1u + i);
        mv[2 * i + 1] = R32(rec + 0x38u + 4u * R8(lay + 0x11u + i)) + R8(lay + 0x21u + i);
    }
    ob b; b.n = 0;
    if (n) ob_regs(&b, mv, n);
    const u32 nidx = 3u * R16(rec + 4u), ix = R32(rec + 0x44u);
    if (nidx) {
        b.w[b.n++] = ((u32)PCR_OP_DRAW << 24) | 3u;
        b.w[b.n++] = ix & 0x7FFFFFFFu;
        b.w[b.n++] = (ix >> 31) | 0x10u;
        b.w[b.n++] = nidx;
    }
    if (!b.n) { c->gpr[3] = vid; return; }
    /* not recorded: the game's function writes them (the format id is current now, so it does not set them again) */
    c->gpr[3] = inst; c->gpr[4] = rec; c->gpr[5] = ctx;
    if (!rec_put(ctx, b.w, b.n)) DECLINE();
    if (nidx) s_draws++;
    c->gpr[3] = vid;
}

/* ==== native/gfx stage B ============================================================================================ */
/* the lift's stfs (engine/tools/ppu_lifter.py ppu_stfs_bits): a double's single-precision store bits */
static inline u32 stfs_bits(double v)
{
    u64 b; memcpy(&b, &v, 8);
    const u32 e = (u32)(b >> 52) & 0x7FFu;
    u32 w;
    if (e > 1150u && e != 2047u) w = ((u32)(b >> 32) & 0x80000000u) | 0x7F800000u;
    else if (e > 896u || (b << 1) == 0) w = (u32)((b >> 32) & 0xC0000000u) | (u32)((b >> 29) & 0x3FFFFFFFu);
    else {
        w = (u32)(b >> 32) & 0x80000000u;
        if (e >= 874u) { u64 f = (b & 0x000FFFFFFFFFFFFFull) | (1ull << 52); f >>= (897u - e); w |= (u32)(f >> 29) & 0x007FFFFFu; }
    }
    return w;
}
static inline void set_cr0(ppu_context* c, u32 cr0) { c->cr = (c->cr & ~0xF0000000u) | (cr0 << 28); }
static inline u32 cmpu(u32 a, u32 b) { return a < b ? 8u : a > b ? 4u : 2u; }
static u64 s_vprogs, s_vpc_new, s_vpc_redo, s_vpc_full, s_vpc_bytes, s_drawx, s_fmts, s_surfs;

/* ---- 32: transform programs ----------------------------------------------------------------------------------------
 * The material bind 0x2FDAC4 (and the text pass 0x533064) bind the shader's vertex program every time through
 * 0x53668C -> 0x54A770 (ctx, load slot, ninst, microcode): 0x1E9C = load, then the microcode through the upload
 * window, 32 words a header -- ~100-500 words a bind the walker decoded and compared word by word. Now the program is
 * a PREPARED RECORD (ps3_pcr.h pcr_vprog): its words converted to host order ONCE, kept, and checked against the
 * guest's microcode at each bind (a compare, no conversion); the bind hands over the record (PCR_OP_VPROG, 3 words).
 * A program whose guest words changed gets a new record (the old one stays valid: a block may still name it).
 * 0x54A650 (the same program object): start slot 0x1EA0, the attribute masks 0x1FF0 / 0x1FF4, 0x1EF8 and the
 * program's own constants, as REGS + CONST ops. */
/* (2026-12-09 fix) No per-bind compare: a record found is trusted while its check stamp holds -- checked in full
 * (memcmp of the guest words) again only after a package finished loading (s_load_gen, the 0x2F902C hook: the game's
 * own "loaded" point, where new shader objects land); in between a bind costs a lookup and a look at the first and
 * last 16 bytes. (Was: 505 binds x ~1.6 KB memcmp a frame on main.) */
static volatile u32 s_load_gen;
static u64 s_vpc_checked;
typedef struct { u32 ucode, ninst, load, stamp; pcr_vprog* rec; } vpc_ent;
#define VPC_N 4096u
#define VPC_CAP ((u64)256 << 20)     /* bytes of records at most (spend RAM, but not without end) */
static vpc_ent s_vpc[VPC_N];
static int s_vpc_lock;
static inline u32 vpc_hash(u32 a, u32 n, u32 l) { u32 h = (a ^ (n << 20) ^ (l << 9)) * 0x9E3779B1u; return h ^ (h >> 16); }
static const pcr_vprog* vpc_get(u32 ucode, u32 ninst, u32 load)
{
    const size_t nb = 16u * (size_t)ninst;
    const uint8_t* g = vm_base + ucode;
    u32 stamp = __atomic_load_n(&s_load_gen, __ATOMIC_RELAXED) + 1u;
    if (!stamp) stamp = 1u;
    while (__atomic_exchange_n(&s_vpc_lock, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause();
    const u32 h0 = vpc_hash(ucode, ninst, load) & (VPC_N - 1u);
    u32 slot = ~0u;
    for (u32 i = 0, h = h0; i < 16u; i++, h = (h + 1u) & (VPC_N - 1u)) {
        vpc_ent* e = &s_vpc[h];
        if (!e->rec) { slot = h; break; }
        if (e->ucode == ucode && e->ninst == ninst && e->load == load) {
            const uint8_t* be = (const uint8_t*)(PCR_VPROG_WORDS(e->rec) + 4u * ninst);
            if (e->stamp == stamp && memcmp(be, g, 16u) == 0 && memcmp(be + nb - 16u, g + nb - 16u, 16u) == 0) { pcr_vprog* r = e->rec; __atomic_store_n(&s_vpc_lock, 0, __ATOMIC_RELEASE); return r; }
            s_vpc_checked++;
            if (memcmp(be, g, nb) == 0) { pcr_vprog* r = e->rec; e->stamp = stamp; __atomic_store_n(&s_vpc_lock, 0, __ATOMIC_RELEASE); return r; }
            slot = h; s_vpc_redo++;
            break;
        }
    }
    if (slot == ~0u) { slot = h0; s_vpc_full++; }   /* 16 ways taken: the first one takes the new program */
    pcr_vprog* r = NULL;
    if (s_vpc_bytes + sizeof(pcr_vprog) + 2u * nb <= VPC_CAP) r = (pcr_vprog*)malloc(sizeof(pcr_vprog) + 2u * nb);
    if (r) {
        u32* hw = (u32*)(void*)(r + 1);
        u32* be = hw + 4u * ninst;
        memcpy(be, g, nb);                                            /* the guest's words as they were */
        for (u32 i = 0; i < 4u * ninst; i++) hw[i] = __builtin_bswap32(be[i]);   /* host order, once */
        r->magic = PCR_VPROG_MAGIC; r->load = load; r->ninst = ninst; r->pad = 0;
        __atomic_thread_fence(__ATOMIC_RELEASE);
        s_vpc[slot].ucode = ucode; s_vpc[slot].ninst = ninst; s_vpc[slot].load = load; s_vpc[slot].rec = r; s_vpc[slot].stamp = stamp;
        s_vpc_bytes += sizeof(pcr_vprog) + 2u * nb; s_vpc_new++;
    } else {
        static int said;
        if (!said) { said = 1; fprintf(stderr, "[gfx] %llu MB of prepared vertex programs: new ones go the game's own way from here on\n", (unsigned long long)(s_vpc_bytes >> 20)); }
    }
    __atomic_store_n(&s_vpc_lock, 0, __ATOMIC_RELEASE);
    return r;
}
/* (native/main1) What the next draws will read, from the order of the draws before (it hardly changes between frames):
 * for a key, the one that came two calls later last time. A wrong one costs a useless prefetch, nothing else. */
typedef struct { u32 later[2048], last[2], n; } ahead2;
static inline u32 ahead2_visit(ahead2* t, u32 key)
{
    u32* o = &t->last[t->n++ & 1u];
    t->later[(*o * 2654435761u) >> 21] = key;
    *o = key;
    return t->later[(key * 2654435761u) >> 21];
}
static void hk_54A770(ppu_context* c, ppu_hook_body body)   /* (ctx, load r4, ninst r5, microcode r6) */
{
    PROF_ENTER(0x54A770u);
    if (!(s_mask & 32)) DECLINE();
    const u32 ctx = ARG(3), load = ARG(4), uc = ARG(6);
    const u64 ninst = c->gpr[5];
    if (!ninst || ninst > 544u || load >= 544u || load + ninst > 544u || uc < 0x10000u || uc > 0xF0000000u) { s_dec[D_SHAPE]++; DECLINE(); }
    if (ctx != cur_ctx() || !lists_on()) { s_dec[D_CTX]++; DECLINE(); }
    const pcr_vprog* r = vpc_get(uc, (u32)ninst, load);
    if (r && c->thread_id == 1 && INF2_AB_ON("gfx", 30)) {   /* the program after the next one: its entry, its record's and its microcode's ends */
        static ahead2 tu;
        static struct { u32 uc, nb, h; const void* be; } kept[256];
        const u32 row = (uc * 2654435761u) >> 24, soon = ahead2_visit(&tu, uc), at = (soon * 2654435761u) >> 24;
        kept[row].uc = uc; kept[row].nb = 16u * (u32)ninst; kept[row].be = PCR_VPROG_WORDS(r) + 4u * (u32)ninst;
        kept[row].h = vpc_hash(uc, (u32)ninst, load) & (VPC_N - 1u);
        if (kept[at].uc == soon && soon) {
            const char* be = (const char*)kept[at].be;
            __builtin_prefetch(&s_vpc[kept[at].h]);
            __builtin_prefetch(be); __builtin_prefetch(be + kept[at].nb - 16);
            __builtin_prefetch(vm_base + soon); __builtin_prefetch(vm_base + soon + kept[at].nb - 16u);
        }
    }
    if (!r) { s_dec[D_SHAPE]++; DECLINE(); }
    const u64 pa = (u64)(uintptr_t)r;
    const u32 ops[3] = { ((u32)PCR_OP_VPROG << 24) | 2u, (u32)pa, (u32)(pa >> 32) };
    if (!rec_put(ctx, ops, 3)) DECLINE();
    s_vprogs++;
    c->gpr[4] = ninst & 7u;
}
/* the program object's bind words (0x1EA0, 0x1FF0/4, 0x1EF8, its constants) as ops into buf; returns the words */
static u32 build_54A650(u32 p, u32 n, u32* buf, u32* l0o, u32* l1o, u32* l2o)
{
    u32 k = 0;
    buf[k++] = ((u32)PCR_OP_REGS << 24) | 9u; buf[k++] = 4u;
    buf[k++] = 0x1EA0u; buf[k++] = R16(p + 2u);
    buf[k++] = 0x1FF0u; buf[k++] = R32(p + 4u);
    buf[k++] = 0x1FF4u; buf[k++] = R32(p + 8u);
    buf[k++] = 0x1EF8u; buf[k++] = R32(p + 0xCu);
    const u32 vb = (((((4u * n) & 0x1FFFCu) + 0x27u) & ~0xFu) + p);
    u32 hdr = 0, l0 = 0, l1 = 0, l2 = 0;
    for (u32 i = 0; i < n; i++) {
        const u32 slot = R32(p + 0x18u + 4u * i), v = vb + 16u * i;
        if (hdr && buf[hdr + 1u] + buf[hdr + 2u] == slot && buf[hdr + 2u] < 32u) { buf[hdr + 2u]++; buf[hdr] += 4u; }
        else { hdr = k; buf[k++] = ((u32)PCR_OP_CONST << 24) | 6u; buf[k++] = slot; buf[k++] = 1u; }
        l0 = R32(v); l1 = R32(v + 4u); l2 = R32(v + 8u);
        buf[k++] = l0; buf[k++] = l1; buf[k++] = l2; buf[k++] = R32(v + 12u);
    }
    *l0o = l0; *l1o = l1; *l2o = l2;
    return k;
}
static void hk_54A650(ppu_context* c, ppu_hook_body body)   /* (ctx, program object r4) */
{
    PROF_ENTER(0x54A650u);
    if (!(s_mask & 32)) DECLINE();
    const u32 ctx = ARG(3), p = ARG(4), cur = R32(ctx + 8u), end = R32(ctx + 4u);
    const u32 n = R16(p + 0x16u);
    if (n > 256u) { s_dec[D_SHAPE]++; DECLINE(); }
    u32 buf[10u + 7u * 256u];
    u32 l0 = 0, l1 = 0, l2 = 0;
    const u32 k = build_54A650(p, n, buf, &l0, &l1, &l2);
    const u32 vb = (((((4u * n) & 0x1FFFCu) + 0x27u) & ~0xFu) + p);
    if (!rec_put(ctx, buf, k)) DECLINE();
    const u32 r7i = cur + 0x1Cu + 24u * n;
    c->gpr[5] = r7i; c->gpr[9] = cur;
    if (n) {
        c->gpr[4] = (u64)(p + 4u * n); c->gpr[6] = 0x141EFCu; c->gpr[7] = l0; c->gpr[8] = l1; c->gpr[10] = l2;
        c->gpr[12] = (u64)(vb + 16u * n);
    } else {
        c->gpr[6] = 0x140000u; c->gpr[7] = R32(p + 8u); c->gpr[8] = R32(p + 0xCu); c->gpr[10] = 0x41EA0u; c->gpr[12] = 0x27u;
    }
    set_cr0(c, cmpu(r7i, end));
}

/* ---- 2 (more): one constant row from four floats 0x54A980 (ctx, slot r4, f1..f4) ------------------------------------ */
static void hk_54A980(ppu_context* c, ppu_hook_body body)
{
    PROF_ENTER(0x54A980u);
    if (!(s_mask & 2)) DECLINE();
    const u32 ctx = ARG(3), cur = R32(ctx + 8u), end = R32(ctx + 4u);
    const u32 w[4] = { stfs_bits(c->fpr[1]), stfs_bits(c->fpr[2]), stfs_bits(c->fpr[3]), stfs_bits(c->fpr[4]) };
    ob b; b.n = 0; ob_const(&b, ARG(4), w, 1);
    if (!rec_put(ctx, b.w, b.n)) DECLINE();
    c->gpr[9] = cur; c->gpr[12] = end;
}

/* ---- 4 (more): fragment program address 0x54B010, texture unit off 0x54B1B0 ---------------------------------------- */
static void hk_54B010(ppu_context* c, ppu_hook_body body)   /* 0x08E4 = r4 */
{
    PROF_ENTER(0x54B010u);
    if (!(s_mask & 4)) DECLINE();
    const u32 ctx = ARG(3), cur = R32(ctx + 8u), end = R32(ctx + 4u);
    ob b; b.n = 0; const u32 mv[2] = { 0x08E4u, ARG(4) }; ob_regs(&b, mv, 1);
    if (!rec_put(ctx, b.w, b.n)) DECLINE();
    c->gpr[9] = cur; c->gpr[10] = end;
}
static void hk_54B1B0(ppu_context* c, ppu_hook_body body)   /* texture unit r4's control 0 (0x1A0C + 32 * unit) = 0 */
{
    PROF_ENTER(0x54B1B0u);
    if (!(s_mask & 4)) DECLINE();
    const u32 ctx = ARG(3), cur = R32(ctx + 8u), end = R32(ctx + 4u);
    const u64 r5 = rlw(c->gpr[4], 5, 0, 26, 0, 0) + 0x1A0Cu;
    if (!method_ok((u32)r5)) { s_dec[D_METHOD]++; DECLINE(); }
    ob b; b.n = 0; const u32 mv[2] = { (u32)r5, 0u }; ob_regs(&b, mv, 1);
    if (!rec_put(ctx, b.w, b.n)) DECLINE();
    c->gpr[5] = r5 | 0x40000u; c->gpr[9] = cur; c->gpr[12] = end;
}

/* ---- 64: the mesh's vertex formats 0x2FA220 and the libgcm draws 0x54A220 / 0x54A340 --------------------------------
 * 0x2FA220 (render_draw_mesh's vertex format setup, r3 the draw): per stream of the format object [r3+8] (+0x58: list,
 * count) and per attribute of the stream, 0x1740 + 4 * attr = type | size << 4 | stride << 8 (0x549D90); then every
 * attribute neither set nor named by the second list (+0x54) is switched off (0x549EA0: 2); a pending frequency
 * reset (global [0x9AA73C] + 0x3C60) writes 0x1FC0 = 0; +0x3C64 is cleared. Up to 16 + 16 setter calls a draw become
 * one op run. */
static void hk_2FA220(ppu_context* c, ppu_hook_body body)
{
    PROF_ENTER(0x2FA220u);
    if (!(s_mask & 64)) DECLINE();
    const u32 ctx = cur_ctx();
    if (!lists_on()) { s_dec[D_CTX]++; DECLINE(); }
    const u32 v2 = R32(ARG(3) + 8u), lst = v2 + 0x58u, arr = R32(lst), cnt = R32(lst + 4u);
    if (c->thread_id == 1 && INF2_AB_ON("gfx", 30)) {
        static ahead2 ta, td;
        const u32 a = ahead2_visit(&ta, arr), d = (int32_t)cnt > 0 ? ahead2_visit(&td, R32(arr)) : 0;
        __builtin_prefetch(vm_base + a); __builtin_prefetch(vm_base + d); __builtin_prefetch(vm_base + (u32)(d + 0x40u));
    }
    u32 mv[2u * 72u], np = 0, mask = 0;
    u64 r3 = c->gpr[3], r10 = c->gpr[10];
    if ((int32_t)cnt > 0) {
        if (cnt > 16u) { s_dec[D_SHAPE]++; DECLINE(); }
        for (u32 i = 0; i < cnt; i++) {
            const u32 d = R32(arr + 4u * i), nd = R8(d);
            for (u32 j = 0; j < nd; j++) {
                const u32 e = d + 8u + 8u * j, a = R8(e + 5u);
                if (a >= 16u || np >= 48u) { s_dec[D_SHAPE]++; DECLINE(); }
                u64 f = rlw(R8(e + 2u), 4, 0, 27, R8(e + 1u), 1);   /* 0x549D90's packing: type, size, stride, frequency 0 */
                f = rlw(R8(d + 1u), 8, 0, 23, f, 1);
                f = rlw(0u, 16, 0, 15, f, 1);
                mv[2u * np] = 0x1740u + 4u * a; mv[2u * np + 1u] = (u32)f; np++;
                mask |= 1u << a;
                r3 = ctx; r10 = (0x1740u + 4u * a) | 0x40000u;
            }
        }
    }
    const u32 p54 = R32(v2 + 0x54u);
    if (p54 && R8(p54)) {
        const u32 n2 = R8(p54);
        for (u32 k = 0; k < n2; k++) { const u32 b = R8(p54 + 8u * k + 0xDu); if (!(b & 0x20u)) mask |= 1u << (b & 31u); }
        r10 = 1u;
    }
    for (u32 a = 0; a < 16u; a++) if (!(mask & (1u << a))) { mv[2u * np] = 0x1740u + 4u * a; mv[2u * np + 1u] = 2u; np++; r3 = ctx; }
    const u32 g = R32(0x009AA73Cu);
    const int ff = R32(g + 0x3C60u) != 0;
    if (ff) { mv[2u * np] = 0x1FC0u; mv[2u * np + 1u] = 0u; np++; r3 = ctx; }
    if (!np) { s_dec[D_SHAPE]++; DECLINE(); }
    u32 ops[2u + 2u * 72u];
    ops[0] = ((u32)PCR_OP_REGS << 24) | (1u + 2u * np); ops[1] = np;
    memcpy(ops + 2, mv, 8u * np);
    if (!rec_put(ctx, ops, 2u + 2u * np)) DECLINE();
    if (ff) W32(g + 0x3C60u, 0u);
    W32(g + 0x3C64u, 0u);
    s_fmts++;
    c->gpr[3] = r3; c->gpr[4] = ff ? 0u : 15u; c->gpr[10] = r10;
}
/* cellGcmSetDrawArrays 0x54A220 (ctx, prim r4, first r5, count r6): 0x1714 x3 (vertex cache), BEGIN prim, DRAW_ARRAYS
 * batches of 256, END -- one PCR_OP_DRAWX (the engine draws it). */
static void hk_54A220(ppu_context* c, ppu_hook_body body)
{
    PROF_ENTER(0x54A220u);
    if (!(s_mask & 64)) DECLINE();
    const u64 cnt = c->gpr[6];
    if ((int64_t)cnt <= 0 || cnt > 0xFFFFFu) DECLINE();   /* none: the game's function writes nothing either */
    const u32 ctx = ARG(3), cur = R32(ctx + 8u);
    const u32 ops[6] = { ((u32)PCR_OP_DRAWX << 24) | 5u, ARG(4), ARG(5), (u32)cnt, 0u, ~0u };
    if (!rec_put(ctx, ops, 6)) DECLINE();
    s_drawx++;
    const u64 full = cnt >> 8, rem = cnt & 0xFFu;
    const u64 r12 = rem - 1u;
    const u64 r5 = rlw(r12, 24, 0, 7, (c->gpr[5] | 0xFF000000u) + 0x100u * full, 1);
    c->gpr[4] = 0; c->gpr[5] = r5; c->gpr[6] = full; c->gpr[7] = rem ? 1u : 0u; c->gpr[8] = (u64)(cur + 0x24u);
    c->gpr[10] = (u64)cur + 4u * full; c->gpr[12] = r12;
    set_cr0(c, 4u);
}
/* cellGcmSetDrawIndexArray 0x54A340 (ctx, prim r4, first r5, count r6, type r7, offset r8, location r9): triangles go
 * to the native executor as PCR_OP_DRAW (a first element moves the index offset by that many indexes: the same
 * indexes drawn), any other primitive as PCR_OP_DRAWX. Called by the mesh draw callback 0x2FCD78. */
static void hk_54A340(ppu_context* c, ppu_hook_body body)
{
    PROF_ENTER(0x54A340u);
    if (!(s_mask & 64)) DECLINE();
    const u64 cnt = c->gpr[6];
    if ((int64_t)cnt <= 0 || cnt > 0xFFFFFu) DECLINE();
    const u32 ctx = ARG(3), cur = R32(ctx + 8u), prim = ARG(4), first = ARG(5), fmt = (u32)(c->gpr[7] | c->gpr[9]), off = ARG(8);
    u32 ops[6], k;
    const u64 off2 = (u64)off + (u64)first * ((fmt & 0xF0u) == 0x10u ? 2u : 4u);
    if (prim == 5u && (fmt & ~0x11u) == 0u && first < 0x01000000u && off2 < 0x80000000ull) {
        ops[0] = ((u32)PCR_OP_DRAW << 24) | 3u; ops[1] = (u32)off2; ops[2] = fmt; ops[3] = (u32)cnt; k = 4;
    } else {
        ops[0] = ((u32)PCR_OP_DRAWX << 24) | 5u; ops[1] = prim; ops[2] = first; ops[3] = (u32)cnt; ops[4] = off; ops[5] = fmt; k = 6;
    }
    if (!rec_put(ctx, ops, k)) DECLINE();
    if (k == 4) s_draws++; else s_drawx++;
    const u64 full = cnt >> 8;
    c->gpr[4] = 0x8181Cu; c->gpr[6] = full; c->gpr[7] = (cnt & 0xFFu) ? 1u : 0u; c->gpr[8] = (u64)(cur + 0x20u);
    c->gpr[9] = 0x41808u; c->gpr[10] = (u64)cur + 4u * full;
}

/* ---- 128: the surface block 0x54B9E0 (ctx, surface description r4: 21 words) ---------------------------------------
 * colour / depth targets, pitches, offsets, DMA contexts, clip, window offset, shader window, the 0x1D7C control:
 * the 30 words the game wrote as REGS (the same values, the same order). */
static void hk_54B9E0(ppu_context* c, ppu_hook_body body)
{
    PROF_ENTER(0x54B9E0u);
    if (!(s_mask & 128)) DECLINE();
    const u32 ctx = ARG(3), p = ARG(4), cur = R32(ctx + 8u);
    u32 a[21];
    a[0] = 0;
    for (u32 i = 1; i < 21u; i++) a[i] = R32(p + 4u * i);
    const u32 mv[42] = {
        0x0200u, a[1], 0x0204u, a[2], 0x0208u, a[3], 0x020Cu, a[4], 0x0210u, a[8], 0x0214u, a[16], 0x0218u, a[9], 0x021Cu, a[5],
        0x022Cu, a[17], 0x0280u, a[6], 0x0284u, a[7], 0x0288u, a[10], 0x028Cu, a[11], 0x02B8u, a[19], 0x1D88u, a[20],
        0x1D7Cu, (((a[3] >> 12) & 0xFu) ? 1u : 0u) | 0xFFFF0000u, 0x0194u, a[12], 0x0198u, a[18], 0x018Cu, a[13],
        0x01B4u, a[15], 0x01B8u, a[14] };
    ob b; b.n = 0; ob_regs(&b, mv, 21);
    if (!rec_put(ctx, b.w, b.n)) DECLINE();
    s_surfs++;
    c->gpr[3] = a[20]; c->gpr[5] = a[7]; c->gpr[6] = 0x801B4u; c->gpr[7] = a[3]; c->gpr[8] = a[13]; c->gpr[9] = a[14];
    c->gpr[10] = a[19]; c->gpr[12] = cur;
}

/* ---- 1024: the material bind 0x2FDAC4 as one native (2026-12-09) ----------------------------------------------------
 * gcm_bind_material_state (r3 the bind object, r4 the pass index or -1): ~450 binds a frame on the flight, each the
 * game's three setters (0x53668C -> 0x54A770 the vertex program, 0x54A650 its bind words, 0x54AF30 the fragment program
 * and texcoord controls) = three hooked calls and three recorder appends. Now one: the vertex program's prepared record
 * (by pointer), the program object's words and the fragment words go out as one op run, and the two guest stores the
 * function makes (the fragment descriptor's pass byte at +8, the bind object's dirty byte at +20) are made here. The
 * rare paths (viewport / scissor / clip-plane indices at +68 / +70 / +84 set, the +16 range reset) run the game's
 * function as before. Returns r3 = the context, as the game's function leaves it on this path. */
static u64 s_matb, s_matb_dec;
static void hk_2FDAC4(ppu_context* c, ppu_hook_body body)
{
    PROF_ENTER(0x2FDAC4u);
    if (!(s_mask & 1024) || !(s_mask & 32) || !(s_mask & 4)) DECLINE();
    const u32 a1 = ARG(3);
    if ((int16_t)R16(a1 + 68u) >= 0 || (int16_t)R16(a1 + 70u) >= 0 || (int16_t)R16(a1 + 84u) >= 0) { s_matb_dec++; DECLINE(); }
    const u32 v11 = R32(a1 + 16u), v12 = R32(R32(0x009AA768u) + 0x2030u);   /* the frame's arena */
    if (v11 >= v12 && v12 + 0x480000u > v11) { s_matb_dec++; DECLINE(); }
    const u32 ctx = cur_ctx();
    if (!lists_on()) { s_dec[D_CTX]++; DECLINE(); }
    const u32 sh = R32(a1 + 8u), vp = R32(sh + 0x20u), d = R32(sh + 0x24u);
    if (vp < 0x10000u || vp > 0xF0000000u || d < 0x10000u || d > 0xF0000000u) { s_dec[D_SHAPE]++; DECLINE(); }
    /* 0x53668C: 0x54A770(ctx, load = u16 at +2, ninst = u16 at +0, microcode = vp + u16 at +18) */
    const u32 ninst = R16(vp), load = R16(vp + 2u), uc = vp + R16(vp + 18u), n = R16(vp + 0x16u);
    if (!ninst || ninst > 544u || load >= 544u || load + ninst > 544u || n > 256u) { s_dec[D_SHAPE]++; DECLINE(); }
    if (!pm_fast(a1 + 20u) || !pm_fast(d + 8u)) { s_dec[D_PAGE]++; DECLINE(); }
    const pcr_vprog* r = vpc_get(uc, ninst, load);
    if (!r) { s_dec[D_SHAPE]++; DECLINE(); }
    int32_t a2 = (int32_t)ARG(4);
    if (a2 == -1) a2 = (int32_t)R32(sh + 0x10u);
    const int32_t v14 = a2 + (int32_t)R32(a1 + 52u);
    const u32 v13 = v14 <= 47 ? (u32)v14 << 24 : 0x30000000u;
    const u32 w8 = (R32(d + 8u) & 0x00FFFFFFu) | v13;            /* the descriptor word 0x54AF30 then reads */
    u32 buf[3u + 10u + 7u * 256u + 26u];
    const u64 pa = (u64)(uintptr_t)r;
    u32 k = 0;
    buf[k++] = ((u32)PCR_OP_VPROG << 24) | 2u; buf[k++] = (u32)pa; buf[k++] = (u32)(pa >> 32);
    u32 l0, l1, l2;
    k += build_54A650(vp, n, buf + k, &l0, &l1, &l2);
    const u32 r6 = R16(d + 4u), r8 = R32(d + 0xCu), r10 = R16(d + 6u);
    buf[k++] = ((u32)PCR_OP_REGS << 24) | 25u; buf[k++] = 12u;
    buf[k++] = 0x08E4u; buf[k++] = r8; buf[k++] = 0x1D60u; buf[k++] = w8;
    for (u32 i = 0; i < 10u; i++) { buf[k++] = 0x0B40u + 4u * i; buf[k++] = (((r6 >> i) & 1u) << 4) | ((r10 >> i) & 1u); }
    if (!rec_put(ctx, buf, k)) DECLINE();
    W32(d + 8u, w8);
    *(volatile uint8_t*)(vm_base + a1 + 20u) = 0;
    range_recheck(a1 + 20u, 1u);
    s_vprogs++; s_matb++;
    c->gpr[3] = ctx;
}

/* ==== native/gfx stage C: immediate-mode draws ====================================================================
 * 256: the game's immediate-mode draws -- 0x54A470 BEGIN (0x1714 x3, BEGIN prim), per vertex the attribute setters
 * 0x549FA0 (2 floats, 0x1880), 0x54A020 (3 floats, 0x1500), 0x549F10 (1 float, 0x1E40), 0x54A0B0 (3 words from
 * memory, 0x1500), 0x54A170 (4 bytes, 0x1940), then 0x54A500 END -- in the light grid 0x13A710, the effects
 * 0xEAFBC / 0xEB138, the ribbon trails 0x473D8 (two), draw_material_instanced_skinned 0xE0BAC and the passes
 * 0x2E76F0 / 0x2E785C (their BEGIN call sites, by return address: nothing else is written between BEGIN and END
 * there). BEGIN starts a capture instead of writing; each attribute setter adds its command to it; END writes the
 * whole draw ONCE, in PC order, into a ring (ps3_pcr.h pcr_imm: (method, value) pairs) and puts one PCR_OP_IMM
 * (4 words) in the block. Anything unexpected inside a capture (another context, the write head moved, another
 * hooked setter, too many words, no room for the op) writes what was captured as the PS3 words it stood for, in
 * order, and the game's own setters go on from there. */
#define IMM_MAXW 16384u
#define RING_BYTES ((u64)32 << 20)
static struct { int on; u32 ctx, cur0, prim, n; ppu_context* c; } s_imm;
static u32 s_immw[IMM_MAXW];        /* the captured commands, host order: header, its data words, ... */
static u64 s_imm_draws, s_imm_pairs, s_imm_abort, s_imm_moved, s_imm_lost;
static gfn s_f536634;               /* the context's overflow callback (ctx, words needed): 0 = room made */
static uint8_t* s_ring;
static u64 s_ring_pos;
static u32 s_ring_seq;
static const u32 k_imm_lr[] = { 0x00047548u, 0x00047998u, 0x000E0FD4u, 0x000EB034u, 0x000EB194u, 0x0013A8ACu,
                                0x002E7764u, 0x002E78B8u };

/* n PS3 words at the write head, as a setter writes them (the callback when there is no room; 0 = it gave none) */
static int raw_put(ppu_context* c, u32 ctx, const u32* w, u32 n)
{
    for (int t = 0; t < 4; t++) {
        const u32 cur = R32(ctx + 8u), end = R32(ctx + 4u);
        if (cur + 4u * n <= end) {
            for (u32 i = 0; i < n; i++) W32(cur + 4u * i, w[i]);
            W32(ctx + 8u, cur + 4u * n);
            return 1;
        }
        if (!s_f536634 && !(s_f536634 = (gfn)ps3_module_ppu_fn(0x00536634u))) return 0;
        u64 g[13]; double f[14]; const u32 cr = c->cr; const u64 lr = c->lr;
        memcpy(g, c->gpr, sizeof g); memcpy(f, c->fpr, sizeof f);
        c->gpr[3] = ctx; c->gpr[4] = n; c->gpr[2] = TOC; c->lr = 0x0054A1D8u;
        ppu_hook_call(c, (ppu_hook_body)s_f536634);
        const u32 r = (u32)c->gpr[3];
        memcpy(c->gpr, g, sizeof g); memcpy(c->fpr, f, sizeof f); c->cr = cr; c->lr = lr;
        if (r) return 0;
    }
    return 0;
}
/* (pc_walk.c) words of its own at the current write head: whatever is recorded next starts a new block behind them */
int inf2_gfx_words(ppu_context* c, const u32* w, u32 n) { imm_guard(); return raw_put(c, cur_ctx(), w, n); }
/* the capture as PS3 words after all: BEGIN, then each attribute command, in order */
static void imm_abort(ppu_context* c)
{
    if (!s_imm.on) return;
    s_imm.on = 0; s_imm_abort++;
    const u32 b[6] = { 0x400C1714u, 0u, 0u, 0u, 0x00041808u, s_imm.prim };
    if (!raw_put(c, s_imm.ctx, b, 6)) { s_imm_lost++; return; }
    for (u32 i = 0; i < s_imm.n; ) {
        const u32 k = 1u + ((s_immw[i] >> 18) & 0x7FFu);
        if (!raw_put(c, s_imm.ctx, s_immw + i, k)) { s_imm_lost++; return; }
        i += k;
    }
}
/* an attribute setter's command into the capture; 0 = not capturing (the setter runs as the game's) */
static int imm_take(ppu_context* c, const u32* cmd, u32 k)
{
    if (!s_imm.on) return 0;
    const u32 ctx = ARG(3);
    if (ctx != s_imm.ctx || R32(ctx + 8u) != s_imm.cur0 || s_imm.n + k > IMM_MAXW) {
        if (R32(ctx + 8u) != s_imm.cur0) s_imm_moved++;
        imm_abort(c); return 0;
    }
    memcpy(s_immw + s_imm.n, cmd, 4u * k); s_imm.n += k;
    return 1;
}
static void hk_54A470(ppu_context* c, ppu_hook_body body)   /* BEGIN (ctx, prim r4) */
{
    PROF_ENTER(0x54A470u);
    if (!(s_mask & 256)) DECLINE();
    if (s_imm.on) imm_abort(c);
    const u32 lr = (u32)c->lr;
    int site = 0;
    for (size_t i = 0; i < sizeof k_imm_lr / sizeof k_imm_lr[0]; i++) if (k_imm_lr[i] == lr) site = 1;
    if (!site) DECLINE();
    const u32 ctx = ARG(3);
    if (ctx != cur_ctx() || !lists_on()) { s_dec[D_CTX]++; DECLINE(); }
    if (!s_ring && !(s_ring = (uint8_t*)malloc((size_t)RING_BYTES))) DECLINE();
    s_imm.on = 1; s_imm.ctx = ctx; s_imm.cur0 = R32(ctx + 8u); s_imm.prim = ARG(4); s_imm.n = 0; s_imm.c = c;
    c->gpr[8] = 0; c->gpr[10] = R32(ctx + 4u);
}
static void hk_54A500(ppu_context* c, ppu_hook_body body)   /* END (ctx) */
{
    PROF_ENTER(0x54A500u);
    if (!(s_mask & 256) || !s_imm.on) DECLINE();
    const u32 ctx = ARG(3);
    if (ctx != s_imm.ctx || R32(ctx + 8u) != s_imm.cur0) { if (ctx == s_imm.ctx) s_imm_moved++; imm_abort(c); DECLINE(); }
    u32 np = 5u;                                             /* 0x1714 x3, BEGIN, END */
    for (u32 i = 0; i < s_imm.n; ) { const u32 k = (s_immw[i] >> 18) & 0x7FFu; np += k; i += 1u + k; }
    const u64 bytes = (16u + 8u * (u64)np + 15u) & ~15ull;
    if (s_ring_pos + bytes > RING_BYTES) s_ring_pos = 0;
    pcr_imm* r = (pcr_imm*)(void*)(s_ring + s_ring_pos);
    s_ring_pos += bytes;
    __atomic_store_n(&r->magic, 0u, __ATOMIC_RELAXED);
    if (++s_ring_seq == 0) s_ring_seq = 1;
    u32* pp = (u32*)(void*)(r + 1);
    u32 q = 0;
    for (int i = 0; i < 3; i++) { pp[q++] = 0x1714u; pp[q++] = 0u; }
    pp[q++] = 0x1808u; pp[q++] = s_imm.prim;
    for (u32 i = 0; i < s_imm.n; ) {
        const u32 h = s_immw[i], k = (h >> 18) & 0x7FFu, m = h & 0x1FFCu, inc = !(h & 0x40000000u);
        for (u32 j = 0; j < k; j++) { pp[q++] = inc ? m + 4u * j : m; pp[q++] = s_immw[i + 1u + j]; }
        i += 1u + k;
    }
    pp[q++] = 0x1808u; pp[q++] = 0u;
    r->seq = s_ring_seq; r->npairs = np; r->pad = 0;
    __atomic_store_n(&r->magic, PCR_IMM_MAGIC, __ATOMIC_RELEASE);
    const u64 pa = (u64)(uintptr_t)r;
    const u32 ops[4] = { ((u32)PCR_OP_IMM << 24) | 3u, (u32)pa, (u32)(pa >> 32), s_ring_seq };
    const u32 cur = R32(ctx + 8u);
    s_imm.on = 0;
    if (!rec_put(ctx, ops, 4)) { s_imm.on = 1; imm_abort(c); DECLINE(); }
    s_imm_draws++; s_imm_pairs += np;
    c->gpr[4] = 0; c->gpr[9] = cur; c->gpr[10] = R32(ctx + 4u);
}
static void hk_549FA0(ppu_context* c, ppu_hook_body body)   /* attribute r4 = (f1, f2) */
{
    PROF_ENTER(0x549FA0u);
    if (!(s_mask & 256) || !s_imm.on || ARG(4) >= 16u) { if (s_imm.on && ARG(4) >= 16u) imm_abort(c); DECLINE(); }
    const u32 cmd[3] = { (0x1880u + 8u * ARG(4)) | 0x80000u, stfs_bits(c->fpr[1]), stfs_bits(c->fpr[2]) };
    const u32 end = R32(ARG(3) + 4u);
    if (!imm_take(c, cmd, 3)) DECLINE();
    c->gpr[5] = cmd[0]; c->gpr[12] = end;
}
static void hk_54A020(ppu_context* c, ppu_hook_body body)   /* attribute r4 = (f1, f2, f3) */
{
    PROF_ENTER(0x54A020u);
    if (!(s_mask & 256) || !s_imm.on || ARG(4) >= 16u) { if (s_imm.on && ARG(4) >= 16u) imm_abort(c); DECLINE(); }
    const u32 cmd[4] = { (0x1500u + 16u * ARG(4)) | 0xC0000u, stfs_bits(c->fpr[1]), stfs_bits(c->fpr[2]), stfs_bits(c->fpr[3]) };
    if (!imm_take(c, cmd, 4)) DECLINE();
    c->gpr[5] = cmd[0];
}
static void hk_549F10(ppu_context* c, ppu_hook_body body)   /* attribute r4 = f1 */
{
    PROF_ENTER(0x549F10u);
    if (!(s_mask & 256) || !s_imm.on || ARG(4) >= 16u) { if (s_imm.on && ARG(4) >= 16u) imm_abort(c); DECLINE(); }
    const u32 cmd[2] = { (0x1E40u + 4u * ARG(4)) | 0x40000u, stfs_bits(c->fpr[1]) };
    if (!imm_take(c, cmd, 2)) DECLINE();
}
static void hk_54A0B0(ppu_context* c, ppu_hook_body body)   /* attribute r4 = three words at r5 */
{
    PROF_ENTER(0x54A0B0u);
    if (!(s_mask & 256) || !s_imm.on || ARG(4) >= 16u) { if (s_imm.on && ARG(4) >= 16u) imm_abort(c); DECLINE(); }
    const u32 p = ARG(5);
    const u32 cmd[4] = { (0x1500u + 16u * ARG(4)) | 0xC0000u, R32(p), R32(p + 4u), R32(p + 8u) };
    if (!imm_take(c, cmd, 4)) DECLINE();
    c->gpr[6] = cmd[1]; c->gpr[7] = cmd[2]; c->gpr[8] = cmd[3];
}
static void hk_54A170(ppu_context* c, ppu_hook_body body)   /* attribute r4 = bytes r5, r6, r7, r8 */
{
    PROF_ENTER(0x54A170u);
    if (!(s_mask & 256) || !s_imm.on || ARG(4) >= 16u) { if (s_imm.on && ARG(4) >= 16u) imm_abort(c); DECLINE(); }
    u64 v = rlw(c->gpr[6], 8, 16, 23, c->gpr[5], 1);
    v = rlw(c->gpr[7], 16, 8, 15, v, 1);
    v = rlw(c->gpr[8], 24, 0, 7, v, 1);
    const u32 cmd[2] = { (0x1940u + 4u * ARG(4)) | 0x40000u, (u32)v };
    if (!imm_take(c, cmd, 2)) DECLINE();
    c->gpr[10] = cmd[0];
}
/* a hooked setter other than the attribute ones inside a capture: the capture goes out as PS3 words first */
static inline void imm_guard(void) { if (__builtin_expect(s_imm.on && s_imm.c, 0)) imm_abort(s_imm.c); }


/* ---- (gfx2, 2026-12-19) bit 2048: CAPTURE -- code that writes PS3 words itself, turned into ops after it ran -----------
 * Some of the submission writes its command words inline, not through a hooked setter: the material switch 0x34E97C
 * (dispatch_material_shader_table, the hottest PPU function: 12 kinds of shader parameter, a transform constant row
 * each) and the vertex-shader table 0x34C278 (17 inline constant writers) -- most of the ~270 constant rows a frame
 * that still reached the walker as words. A capture runs the game's own code (lifted, or a native of it), then reads
 * back what it wrote at the write head and records the same thing as ops (rec_put), at the same place in the buffer.
 * Exact by construction: the words are the game's; the ops say the same methods in the same order (registers as
 * PCR_OP_REGS pairs, 0x1EFC bursts as PCR_OP_CONST rows). Taken only when it is safe to move the write head back:
 * the same context and buffer segment (no wrap, the callback did not run), no put published meanwhile (the walker
 * cannot have read the words), nothing but plain register writes / constant bursts / draws in them (no jump, call,
 * marker or block of a hooked setter, method_ok; draws: cap_decode), only the words after the last ops a hooked
 * setter recorded meanwhile (cap_end), at most PCR_HBLK_WORDS ops. Anything else: the words stay.
 * Usable by natives too: inf2_gfx_cap_begin() before the code, inf2_gfx_cap_end(token) after it. */
static u64 s_cap_n[5];   /* captures, converted, words kept (not convertible / moved), nothing written, words converted */
typedef struct { u32 ctx, beg, cur, put, ok; u64 rec; } gcap;
static inline gcap cap_begin(void)
{
    gcap t; t.ok = 0;
    if (!(s_mask & 2048) || s_imm.on || !lists_on()) return t;
    t.ctx = cur_ctx(); t.beg = R32(t.ctx); t.cur = R32(t.ctx + 8u); t.put = put_now(); t.rec = s_rec_calls; t.ok = 1;
    return t;
}
/* the words [a, b) as ops into o (at most cap words); 0 = not all of them can be */
static u64 s_cap_draws[3];   /* (gfx2) draws taken in captures: PCR_OP_DRAW, PCR_OP_DRAWX, as their (method, value) pairs */
/* one (method, value) pair onto the open PCR_OP_REGS (a new one when none is open); 0 = no room */
static inline int cap_pair(u32* o, u32* n, u32* regs_at, u32 cap, u32 r, u32 v)
{
    if (*regs_at == ~0u) {
        if (*n + 2u > cap) return 0;
        o[(*n)++] = 0; o[(*n)++] = 0; *regs_at = *n - 1u;
    }
    if (*n + 2u > cap) return 0;
    o[(*n)++] = r; o[(*n)++] = v;
    o[*regs_at]++;
    o[*regs_at - 1u] = ((u32)PCR_OP_REGS << 24) | (1u + 2u * o[*regs_at]);
    return 1;
}
static u32 cap_decode(u32 a, u32 b, u32* o, u32 cap)
{
    u32 n = 0, regs_at = ~0u;
    /* (gfx2, 2026-12-19) draws too (the PPU's own mesh draw 0x18358C writes its arrays, index array, BEGIN, batches and
     * END inline). A plain draw -- BEGIN prim, DRAW_INDEX_ARRAY / DRAW_ARRAYS batches consecutive from one first, END;
     * inside it only the vertex base offset / index (0x1738 / 0x173C) set before the first batch and, after it, set
     * again to the value the batches saw, and the vertex cache invalidates (0x1714 / 0x1718: dropped, as the setter
     * hooks drop them) -- becomes one PCR_OP_DRAW (indexed triangles, base 0: as cellGcmSetDrawIndexArray's hook makes
     * it) or PCR_OP_DRAWX, after the base registers as they were at the batches. Any other draw of those methods (an
     * instanced one: 0x18358C sets the base index per instance between the batches of one BEGIN / END) goes as its
     * own (method, value) pairs in order, through the block's register path (the dispatcher draws it, base per
     * packet, as from the words). The index array is the one the captured words set. */
    u32 ixo = 0, ixf = 0, ixk = 0, inb = 0, prim = 0, bm = 0, first = 0, total = 0, bv[2] = { 0, 0 }, bk = 0, simple = 0;
    u32 st_n = 0, st_ra = ~0u, st_cnt = 0, dn[3] = { 0, 0, 0 };
    while (a < b) {
        const u32 w = R32(a); a += 4u;
        if (!w) continue;                                                     /* NOP word */
        const u32 type = w >> 29, cnt = (w >> 18) & 0x7FFu, m = w & 0x1FFCu;
        if ((type != 0u && type != 2u) || (w & 3u) || ((w >> 13) & 7u) || !cnt || a + 4u * cnt > b) return 0;
        if (m == 0x1EFCu && type == 0u) {                                     /* constant burst: slot, rows */
            if (inb || cnt < 5u || cnt > 33u || (cnt - 1u) & 3u) return 0;
            const u32 nvec = (cnt - 1u) / 4u;
            if (n + 3u + 4u * nvec > cap) return 0;
            regs_at = ~0u;
            o[n++] = ((u32)PCR_OP_CONST << 24) | (2u + 4u * nvec);
            o[n++] = R32(a); o[n++] = nvec;
            for (u32 i = 0; i < 4u * nvec; i++) o[n++] = R32(a + 4u + 4u * i);
            a += 4u * cnt;
            continue;
        }
        for (u32 i = 0; i < cnt; i++) {
            const u32 r = type == 0u ? m + 4u * i : m, v = R32(a + 4u * i);
            if (r == 0x1808u && v) {                                          /* BEGIN: the draw's pairs from here */
                if (inb) return 0;
                inb = 1; prim = v; bm = 0; total = 0; bk = 0; simple = 1;
                st_n = n; st_ra = regs_at; st_cnt = regs_at != ~0u ? o[regs_at] : 0u;
            } else if (r == 0x1808u) {                                        /* END */
                if (!inb || !bm) return 0;
                inb = 0;
                if (simple && total) {                                        /* the pairs out again: one draw op */
                    n = st_n; regs_at = st_ra;
                    if (regs_at != ~0u) { o[regs_at] = st_cnt; o[regs_at - 1u] = ((u32)PCR_OP_REGS << 24) | (1u + 2u * st_cnt); }
                    for (u32 q = 0; q < 2u; q++)
                        if ((bk >> q & 1u) && !cap_pair(o, &n, &regs_at, cap, q ? 0x173Cu : 0x1738u, bv[q])) return 0;
                    if (n + 6u > cap) return 0;
                    regs_at = ~0u;
                    const u64 off2 = (u64)ixo + (u64)first * ((ixf & 0xF0u) == 0x10u ? 2u : 4u);
                    if (bm == 0x1824u && (ixk & 3u) == 3u && prim == 5u && (ixf & ~0x11u) == 0u && first < 0x01000000u &&
                        off2 < 0x80000000ull && !bv[0] && !bv[1]) {
                        o[n++] = ((u32)PCR_OP_DRAW << 24) | 3u; o[n++] = (u32)off2; o[n++] = ixf; o[n++] = total;
                        dn[0]++;
                        continue;
                    }
                    if (bm == 0x1824u && (ixk & 3u) != 3u) return 0;
                    o[n++] = ((u32)PCR_OP_DRAWX << 24) | 5u; o[n++] = prim; o[n++] = first; o[n++] = total;
                    o[n++] = bm == 0x1824u ? ixo : 0u; o[n++] = bm == 0x1824u ? ixf : ~0u;
                    dn[1]++;
                    continue;
                }
                dn[2]++;
            } else if (r == 0x1824u || r == 0x1814u) {                        /* batches: first | (count - 1) << 24 */
                if (!inb) return 0;
                const u32 f = v & 0x00FFFFFFu, c = (v >> 24) + 1u;
                if (!bm) { bm = r; first = f; total = 0; }
                if (bm != r || f != first + total) simple = 0;
                total += c;
                if (total > 0x00FFFFFFu) simple = 0;
            } else if (inb) {
                if (r == 0x1738u || r == 0x173Cu) {
                    const u32 q = r == 0x173Cu;
                    if (!total) { bv[q] = v; bk |= 1u << q; }
                    else if (!(bk >> q & 1u) || bv[q] != v) simple = 0;       /* another base after a batch: instanced */
                } else if (r != 0x1714u && r != 0x1718u) return 0;
            } else {
                if (r == 0x181Cu) { ixo = v; ixk |= 1u; }
                if (r == 0x1820u) { ixf = v; ixk |= 2u; }
                if (!method_ok(r)) return 0;
            }
            if (!cap_pair(o, &n, &regs_at, cap, r, v)) return 0;
        }
        a += 4u * cnt;
    }
    if (inb) return 0;                                                        /* (gfx2) no draw left open */
    for (int q = 0; q < 3; q++) s_cap_draws[q] += dn[q];
    return n;
}
static u32 s_capw[PCR_HBLK_WORDS];
static void cap_end(gcap t)
{
    if (!t.ok) return;
    s_cap_n[0]++;
    if (cur_ctx() != t.ctx) return;
    const u32 cur1 = R32(t.ctx + 8u);
    if (cur1 == t.cur) { s_cap_n[3]++; return; }
    const u32 lim = PCR_HBLK_WORDS < PCR_INLINE_MAXOPS ? PCR_HBLK_WORDS : PCR_INLINE_MAXOPS;
    /* (gfx2, 2026-12-19) a hooked setter recorded ops meanwhile (the mesh draw 0x18358C binds its material through
     * one): the words after the last recorded ops are taken (they follow those ops in the buffer and now in the
     * block); the words before stay as they are. Before: the whole capture kept its words. */
    u32 from = t.cur;
    if (s_rec_calls != t.rec) {
        if (s_rec_head_ctx != t.ctx || s_rec_head < t.cur || s_rec_head > cur1) { s_cap_n[2] += (cur1 - t.cur) / 4u; return; }
        from = s_rec_head;
        if (from == cur1) { s_cap_n[3]++; return; }
    }
    if (s_imm.on || R32(t.ctx) != t.beg || cur1 < from || cur1 - from > 4u * lim || put_now() != t.put) { s_cap_n[2] += (cur1 - from) / 4u; return; }
    const u32 k = cap_decode(from, cur1, s_capw, lim);
    if (!k) { s_cap_n[2] += (cur1 - from) / 4u; return; }
    W32(t.ctx + 8u, from);                                                    /* the write head back where the words began */
    if (!rec_put(t.ctx, s_capw, k)) { W32(t.ctx + 8u, cur1); s_cap_n[2] += (cur1 - from) / 4u; return; }   /* the words stand */
    s_cap_n[1]++; s_cap_n[4] += (cur1 - from) / 4u;
}
/* for natives that write PS3 words: the token is opaque (0 = no capture) */
static gcap s_cap_tok[8]; static u32 s_cap_depth;
u32 inf2_gfx_cap_begin(void)
{
    if (s_cap_depth >= 8u) return 0;
    s_cap_tok[s_cap_depth] = cap_begin();
    return ++s_cap_depth;
}
void inf2_gfx_cap_end(u32 tok)
{
    if (!tok || tok != s_cap_depth) return;
    cap_end(s_cap_tok[--s_cap_depth]);
}
static void hk_cap(ppu_context* c, ppu_hook_body body)
{
    const gcap t = cap_begin();
    ppu_hook_call(c, body);
    cap_end(t);
}

/* ---- (main4, 2026-12-21) ops from the game module's PC code (natives/main, PS3_PC_SUBMIT_OPS) ----------------------
 * The model draws' PC code (model_draws.cpp, vertex_constants.cpp) computes its constants and register values itself;
 * it hands them here as ops (ps3_pcr.h, host order) instead of writing TRANSFORM_CONSTANT_LOAD packets / calling the
 * setters through the PPU call layer. need: the PS3_PC_PPU_NATIVE bits the ops stand for (1 registers, 2 constants);
 * 1 = recorded where the words would have gone, 0 = not (the caller writes the PS3 words as before). ps3_words: how many
 * command words the caller did not write (counted, per frame in the [gfx] line). Same thread as the setters' hooks. */
static u64 s_mod_calls, s_mod_ops, s_mod_ps3w, s_mod_dec;
int inf2_gfx_ops(uint32_t ctx, const uint32_t* ops, uint32_t k, uint32_t need, uint32_t ps3_words)
{
    if (!s_mask || (s_mask & (int)need) != (int)need || !rec_put(ctx, ops, k)) { s_mod_dec++; return 0; }
    s_mod_calls++; s_mod_ops += k; s_mod_ps3w += ps3_words;
    return 1;
}

/* ---- counters --------------------------------------------------------------------------------------------------- */
static void stats_line(void)
{
    if (s_stats_s <= 0) return;
    const u64 now = (u64)time(NULL);
    if (now - s_t_last < (u64)s_stats_s) return;
    s_t_last = now;
    fprintf(stderr, "[gfx] PPU submission as native ops (PS3_PC_PPU_NATIVE=%d): %llu calls recorded (%llu op words) in %llu blocks"
                    " + %llu extensions (%llu found sealed), %llu mesh draws | game's own way: other context %llu, buffer end %llu,"
                    " page %llu, method %llu, shape %llu\n", s_mask,
            (unsigned long long)s_rec_calls, (unsigned long long)s_rec_words, (unsigned long long)s_blocks,
            (unsigned long long)s_ext, (unsigned long long)s_sealed, (unsigned long long)s_draws,
            (unsigned long long)s_dec[D_CTX], (unsigned long long)s_dec[D_ROOM], (unsigned long long)s_dec[D_PAGE],
            (unsigned long long)s_dec[D_METHOD], (unsigned long long)s_dec[D_SHAPE]);
    fprintf(stderr, "[gfx] stage B: %llu prepared program binds (%llu records made, %.1f MB; %llu full checks; %llu remade after the guest's words"
                    " changed, %llu table ways full), %llu vertex format runs, %llu other draws (DRAWX), %llu surface blocks\n",
            (unsigned long long)s_vprogs, (unsigned long long)s_vpc_new, (double)s_vpc_bytes / 1048576.0,
            (unsigned long long)s_vpc_checked, (unsigned long long)s_vpc_redo, (unsigned long long)s_vpc_full, (unsigned long long)s_fmts,
            (unsigned long long)s_drawx, (unsigned long long)s_surfs);
    fprintf(stderr, "[gfx] whole binds: %llu material binds 0x2FDAC4 as one native (%llu took the game's way)\n",
            (unsigned long long)s_matb, (unsigned long long)s_matb_dec);
    fprintf(stderr, "[gfx] stage D: %llu host op blocks + %llu extensions (no free block %llu: the command-buffer block then)\n",
            (unsigned long long)s_hblocks, (unsigned long long)s_hext, (unsigned long long)s_hnone);
    fprintf(stderr, "[gfx] stage C: %llu immediate draws as one op (%llu words in the ring) | captures written back as PS3 words %llu"
                    " (write head moved %llu, no room %llu)\n", (unsigned long long)s_imm_draws, (unsigned long long)s_imm_pairs,
            (unsigned long long)s_imm_abort, (unsigned long long)s_imm_moved, (unsigned long long)s_imm_lost);
    fprintf(stderr, "[gfx] captures (bit 2048): %llu runs of code that writes PS3 words, %llu turned into ops (%llu words), %llu wrote"
                    " nothing, %llu words kept as PS3 words; draws taken: %llu native, %llu the engine's, %llu as their pairs\n", (unsigned long long)s_cap_n[0], (unsigned long long)s_cap_n[1],
            (unsigned long long)s_cap_n[4], (unsigned long long)s_cap_n[3], (unsigned long long)s_cap_n[2],
            (unsigned long long)s_cap_draws[0], (unsigned long long)s_cap_draws[1], (unsigned long long)s_cap_draws[2]);
    {   /* (main4) per frame since the last line: the flips the game asked for */
        extern u32 cellGcm_flip_request_count(void);
        static u32 f0; static u64 c0, o0, w0, d0;
        const u32 f = cellGcm_flip_request_count(), df = f - f0 ? f - f0 : 1u;
        fprintf(stderr, "[gfx] natives/main ops (PS3_PC_SUBMIT_OPS): %llu hand-overs, %llu op words, %llu PS3 command words not written, %llu refused"
                        " | per frame (%u frames): %.1f hand-overs, %.1f op words, %.1f PS3 words not written, %.1f refused\n",
                (unsigned long long)s_mod_calls, (unsigned long long)s_mod_ops, (unsigned long long)s_mod_ps3w, (unsigned long long)s_mod_dec, df,
                (double)(s_mod_calls - c0) / df, (double)(s_mod_ops - o0) / df, (double)(s_mod_ps3w - w0) / df, (double)(s_mod_dec - d0) / df);
        f0 = f; c0 = s_mod_calls; o0 = s_mod_ops; w0 = s_mod_ps3w; d0 = s_mod_dec;
    }
}

/* ---- (native/gfx textures) 0x2F902C: a texture descriptor copied into a material slot ---------------------------
 * (r3 the material, r4 the slot, r5 the texture object or 0): run as the material's package finishes loading (the
 * handle's init callbacks, 0x2FAFB8). The object's 11 descriptor words (at +16) go to the draw engine's background
 * converter (rsx_draw_engine_texprep_note, PS3_PC_TEXPREP), so the texture is ready before its first bind. */
void rsx_draw_engine_texprep_note(const uint32_t* d);
void pc_city_src_material(uint32_t block_ea);              /* pc_city.h */
static int s_texprep;
static void hk_2F902C(ppu_context* c, ppu_hook_body body)
{
    PROF_ENTER(0x2F902Cu);
    const u32 t = ARG(5), m = ARG(3);
    ppu_hook_call(c, body);
    __atomic_fetch_add(&s_load_gen, 1u, __ATOMIC_RELAXED);   /* a package's objects are in: programs checked again */
    if (m && m < 0xF0000000u) pc_city_src_material(R32(m + 0x20u));      /* the block the texture went into */
    if (!t || t >= 0xF0000000u || !s_texprep) return;
    uint32_t d[11];
    for (u32 i = 0; i < 11u; i++) d[i] = R32(t + 16u + 4u * i);
    rsx_draw_engine_texprep_note(d);
}

/* ---- (2026-12-09) PS3_PC_GFX_TIME=1: inclusive time of the submission subtree's game functions ([gfxtime], every ~10 s
 * of calls): which of them is worth a native. Research only; each is a hook slot (cheats/hooks.txt) that runs the
 * game's function between two rdtsc reads. */
u32 cellGcm_flip_request_count(void);
#define GT_N 6
static const u32 s_gt_addr[GT_N] = { 0x002FE058u, 0x00301094u, 0x00300ED8u, 0x00184170u, 0x0021EBA4u, 0x002F31ACu };
static const char* const s_gt_name[GT_N] = { "gcm_flush_deferred_commands", "render_draw_mesh", "gcm_set_bone_matrix_constant",
                                              "render_entity_instances", "set_scissor_and_viewport", "update_character_bone_transforms" };
static u64 s_gt_tsc[GT_N], s_gt_n[GT_N];
static u64 s_gt_t0, s_gt_q0; static u32 s_gt_f0;
static void gt_report(void)
{
    extern unsigned long long ps3_ms_now(void);
    const u64 qms = ps3_ms_now();
    const u64 t = __builtin_ia32_rdtsc();
    const u32 f = cellGcm_flip_request_count();
    if (!s_gt_t0) { s_gt_t0 = t; s_gt_q0 = qms; s_gt_f0 = f; return; }
    const double secs = (double)(qms - s_gt_q0) / 1000.0;
    if (secs < 10.0) return;
    const double tsc_per_us = (double)(t - s_gt_t0) / (secs * 1e6), frames = (double)(f - s_gt_f0);
    if (frames < 1.0) return;
    for (int i = 0; i < GT_N; i++) {
        const u64 a = __atomic_exchange_n(&s_gt_tsc[i], 0, __ATOMIC_RELAXED), n = __atomic_exchange_n(&s_gt_n[i], 0, __ATOMIC_RELAXED);
        fprintf(stderr, "[gfxtime] %08X %-34s %8.1f calls/frame %8.1f us/frame (inclusive) over %.0f frames" "\n", s_gt_addr[i], s_gt_name[i],
                (double)n / frames, (double)a / tsc_per_us / frames, frames);
    }
    s_gt_t0 = t; s_gt_q0 = qms; s_gt_f0 = f;
}
static inline void gt_run(int i, ppu_context* c, ppu_hook_body body)
{
    const u64 t0 = __builtin_ia32_rdtsc();
    ppu_hook_call(c, body);
    __atomic_fetch_add(&s_gt_tsc[i], __builtin_ia32_rdtsc() - t0, __ATOMIC_RELAXED);
    if ((__atomic_fetch_add(&s_gt_n[i], 1, __ATOMIC_RELAXED) & 1023u) == 0u && i == 1) gt_report();
}
static void gt0(ppu_context* c, ppu_hook_body body) { gt_run(0, c, body); }
static void gt1(ppu_context* c, ppu_hook_body body) { gt_run(1, c, body); }
static void gt2(ppu_context* c, ppu_hook_body body) { gt_run(2, c, body); }
static void gt3(ppu_context* c, ppu_hook_body body) { gt_run(3, c, body); }
static void gt4(ppu_context* c, ppu_hook_body body) { gt_run(4, c, body); }
static void gt5(ppu_context* c, ppu_hook_body body) { gt_run(5, c, body); }

void inf2_gfx_install(void)
{
    static int done;
    if (done) return;
    done = 1;
    const char* e = getenv("PS3_PC_PPU_NATIVE");
    s_mask = (e && *e) ? atoi(e) : 1023 | 2048;   /* (gfx2) + 2048 captures */   /* on: ops applied by the walker (ffa5c593) cost less than the PS3 words, flight 5.27 vs 5.35-5.51 ms; 1024 (whole binds) opt-in: measured no gain yet */
    { const char* t = getenv("PS3_PC_PPU_NATIVE_S"); if (t && *t) s_stats_s = atoi(t); }
    if (!ppu_hook_exists(0x0054BB60u)) {
        fprintf(stderr, "[gfx] no hook slots for the PPU submission yet (cheats/hooks.txt [gfx]; a lift without them runs none of this)\n");
    }
    { const char* gt = getenv("PS3_PC_GFX_TIME");
      if (gt && *gt == '1') { static const ppu_hook_fn F[GT_N] = { gt0, gt1, gt2, gt3, gt4, gt5 };
          for (int i = 0; i < GT_N; i++) ppu_hook_set(s_gt_addr[i], F[i]);
          fprintf(stderr, "[gfxtime] timing %d submission functions (PS3_PC_GFX_TIME)\n", GT_N); } }
    { const char* tp = getenv("PS3_PC_TEXPREP"); s_texprep = !(tp && *tp == '0'); ppu_hook_set(0x002F902Cu, hk_2F902C); }   /* textures ahead; the load point */
    if (!s_mask) { fprintf(stderr, "[gfx] PPU submission as native ops (PS3_PC_PPU_NATIVE): off (PS3 command words)\n"); return; }
    static const struct { u32 a; ppu_hook_fn f; } H[] = {
        { 0x0054BB60u, hk_54BB60 }, { 0x005492D0u, hk_5492D0 }, { 0x00549360u, hk_549360 }, { 0x00549410u, hk_549410 },
        { 0x00549CF0u, hk_549CF0 }, { 0x00549D90u, hk_549D90 }, { 0x00549EA0u, hk_549EA0 }, { 0x00548D90u, hk_548D90 },
        { 0x00549120u, hk_549120 }, { 0x005491D0u, hk_5491D0 }, { 0x00549260u, hk_549260 }, { 0x00548F10u, hk_548F10 },
        { 0x0054AA20u, hk_54AA20 }, { 0x0054AB60u, hk_54AB60 }, { 0x0054AC30u, hk_54AC30 },
        { 0x0054B080u, hk_54B080 }, { 0x0054AF30u, hk_54AF30 }, { 0x00549630u, hk_549630 }, { 0x0034BD2Cu, hk_34BD2C },
        /* stage B */
        { 0x0054A770u, hk_54A770 }, { 0x0054A650u, hk_54A650 }, { 0x0054A980u, hk_54A980 }, { 0x0054B010u, hk_54B010 },
        { 0x0054B1B0u, hk_54B1B0 }, { 0x002FA220u, hk_2FA220 }, { 0x0054A220u, hk_54A220 }, { 0x0054A340u, hk_54A340 },
        { 0x0054B9E0u, hk_54B9E0 },
        /* stage C */
        { 0x0054A470u, hk_54A470 }, { 0x0054A500u, hk_54A500 }, { 0x00549FA0u, hk_549FA0 }, { 0x0054A020u, hk_54A020 },
        { 0x00549F10u, hk_549F10 }, { 0x0054A0B0u, hk_54A0B0 }, { 0x0054A170u, hk_54A170 },
        /* whole bind functions */
        { 0x002FDAC4u, hk_2FDAC4 },
        /* (gfx2) captures: inline writers of PS3 words */
        { 0x0034E97Cu, hk_cap }, { 0x0034C278u, hk_cap }, { 0x0018358Cu, hk_cap },
    };
    for (size_t i = 0; i < sizeof H / sizeof H[0]; i++)
        if (H[i].f == hk_cap && H[i].a != 0x0018358Cu && ppu_hook_get(H[i].a) && ppu_hook_get(H[i].a) != hk_cap)
            fprintf(stderr, "[gfx] capture 0x%X left to natives/main (PS3_PC_MODELDRAW has its PC code there)\n", (unsigned)H[i].a);
        else if (H[i].f != hk_2FDAC4 || (s_mask & 1024)) ppu_hook_set(H[i].a, H[i].f);   /* (without bit 1024 it only declines: the slot stays free for natives/main's material_bind) */
    fprintf(stderr, "[gfx] PPU submission as native ops (PS3_PC_PPU_NATIVE=%d: %s%s%s%s%s%s%s%s%s%s), needs the native lists (PS3_PC_RENDER bit 4)\n",
            s_mask, (s_mask & 1) ? "state " : "", (s_mask & 2) ? "constants " : "", (s_mask & 4) ? "textures+fp " : "",
            (s_mask & 8) ? "viewport " : "", (s_mask & 16) ? "mesh-draws " : "", (s_mask & 32) ? "prepared-programs " : "",
            (s_mask & 64) ? "formats+draws " : "", (s_mask & 128) ? "surfaces " : "", (s_mask & 256) ? "immediate-draws " : "", (s_mask & 512) ? "host-blocks" : "");
    if (s_mask & 2048) fprintf(stderr, "[gfx] + captures (bit 2048): 0x34E97C, 0x34C278 %s; the mesh draw 0x18358C (draws too) %s\n",
                               ppu_hook_exists(0x0034E97Cu) ? "hooked" : "have no hook slot in this lift (cheats/hooks.txt [gfx]: lift again)",
                               ppu_hook_exists(0x0018358Cu) ? "hooked" : "has no hook slot in this lift (lift again)");
}
