/* inFAMOUS 2: control code of the character-animation job 218 (jobmod_ab654d30fd90_efe70) natively (agent an1,
 * 2026-11-25; docs/JOB218_NATIVE.md).
 *
 * The blend tree's hot control functions, one native each, exact to the lifted function: the same local-store writes
 * (stack slots included) in the same order, the same channel operations in the same order with the same values (so the
 * job replay, which compares every channel write, sees no difference), the same return register. What the native
 * saves is the lifted code's per-instruction register traffic and the interrupt-window trampolines (`bid` / `bihz`
 * through spu_indirect_branch) around the channel operations.
 *
 *   0x14450  the pose-slot lookup (32 calls a street job): from the job context's slot table and a slot id, the slot's
 *            four local-store addresses into the caller's two quads, then a wait on the slot's DMA tag (2 + slot)
 *            inside an interrupt window; returns the tag. J218_SLOT=0: the lifted function.
 *
 * Every native declines (returns 0: the lifted function runs) where the lifted code would take a path the native
 * does not reproduce: its asserts (a slot id past the table, the stack below its limit), interrupts that could be
 * delivered (an event mask: only under the SPURS policy module, never with the native job runner), a stack or
 * argument layout the native's write order does not cover.
 * J218CTL_CHECK=1: the native predicts its writes and return value, the lifted function runs (with its channel
 * operations), and the two are compared (the lifted result is kept). J218CTL_STATS=1: counters every 10^6 calls. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "spu_context.h"
#include "spu_helpers.h"
#include "spu_jobrec.h"

int spu_native_register(int image_id, uint32_t addr, int (*fn)(spu_context*));
void jobmod_ab654d30fd90_efe70_spu_func_00014450(spu_context* ctx);

#define J218C_IMAGE 218
#define LQM(a) ((a) & 0x3FFF0u)

static int s_init = -1, s_slot = 1, s_check, s_stats;
static unsigned long long s_n14450, s_d14450, s_chk, s_bad;
static _Thread_local int t_bypass;

static __attribute__((noinline, cold)) void ctl_init(void)
{
    { const char* v = getenv("J218_SLOT"); s_slot = !(v && v[0] == '0'); }
    s_check = getenv("J218CTL_CHECK") != 0;
    s_stats = getenv("J218CTL_STATS") != 0;
    fprintf(stderr, "[j218ctl] control-code natives: slot lookup 0x14450 %s%s\n", s_slot ? "on" : "off (J218_SLOT=0)",
            s_check ? ", CHECK mode (the lifted result is kept)" : "");
    __atomic_store_n(&s_init, 1, __ATOMIC_RELEASE);
}
static inline void ctl_once(void) { if (__builtin_expect(__atomic_load_n(&s_init, __ATOMIC_ACQUIRE) < 0, 0)) ctl_init(); }

static inline u128 LQ(const uint8_t* ls, uint32_t a)
{
    u128 v; const uint8_t* p = ls + LQM(a);
    for (int k = 0; k < 4; k++) v._u32[k] = (uint32_t)p[4 * k] << 24 | (uint32_t)p[4 * k + 1] << 16 | (uint32_t)p[4 * k + 2] << 8 | p[4 * k + 3];
    return v;
}
static inline void SQ(uint8_t* ls, uint32_t a, u128 v)
{
    uint8_t* p = ls + LQM(a);
    for (int k = 0; k < 4; k++) { const uint32_t w = v._u32[k]; p[4 * k] = (uint8_t)(w >> 24); p[4 * k + 1] = (uint8_t)(w >> 16); p[4 * k + 2] = (uint8_t)(w >> 8); p[4 * k + 3] = (uint8_t)w; }
}
static inline u128 ROT(u128 v, int k) { u128 r; for (int i = 0; i < 4; i++) r._u32[i] = v._u32[(i + k) & 3]; return r; }   /* rotqbyi by 4k */

/* ---- 0x14450 (L44913..; fragments 0x14450, 0x14468, 0x14564, 0x1456C .. 0x145A4) ----
 * r3 = the job context C, r4 = OUT (two quads), r5 = the slot id. With q10 = C+0x10, q20, q30, q40 (quads):
 *   slot = id <= q40.w1 ? q40.w1 - id : q40.w1 + q10.w3 - id   (lane-wise on the rotated quads; lane 0 is the slot)
 *   a = slot * q20.w2 + q10.w2;  c = a + q20.w3;  e = c + q30.w0;  b = e + q30.w3;  d = b + q30.w1
 *   OUT+0 = {a, b, c, d};  OUT+0x10 word 0 = e (words 1-3 kept)
 *   tag = (slot & 15) + 2: RdMachStat; interrupts off; WrTagMask 1 << tag; WrTagUpdate 2; RdTagStat; interrupts back on
 *   if they were (MachStat bit 0); r3 = tag (all four lanes, as the lifted lanes compute them).
 * Stack (sp = r1 at entry, not moved for the caller): sp-0x20 r81, sp-0x40 r126, sp-0x10 r80, sp-0x30 r82, sp+0x10 r0,
 * sp-0x60 r1, written before anything is read but q(C+0x10) (as the lifted order). Asserts: q10.w3 <= id (lane 0) ->
 * 0x145C0 (the module's assert), r1.w1 - 96 < 0 -> halt: declined. */
typedef struct { u128 out0, out10, r3; uint32_t tag; } P14450;
static int p14450(const uint8_t* ls, const spu_context* ctx, P14450* o)
{
    const u128 r1 = ctx->gpr[1], id = ctx->gpr[5];
    const uint32_t sp = r1._u32[0] & SPU_LS_MASK, C = ctx->gpr[3]._u32[0], OUT = ctx->gpr[4]._u32[0];
    if ((sp & 15u) || sp < 0x80u || sp + 0x20u > SPU_LS_SIZE) return 0;
    if ((int32_t)(r1._u32[1] - 96u) < 0) return 0;                       /* the stack check (heqi): halt */
    /* the stack slots [sp-0x60, sp+0x20) are written first: an argument quad inside them would read them back */
    const uint32_t lo = sp - 0x60u, hi = sp + 0x20u;
    for (uint32_t q = 0x10; q <= 0x40; q += 0x10) { const uint32_t a = LQM(C + q); if (a + 16u > lo && a < hi) return 0; }
    for (uint32_t q = 0; q <= 0x10; q += 0x10) { const uint32_t a = LQM(OUT + q); if (a + 16u > lo && a < hi) return 0; }
    const u128 q10 = LQ(ls, C + 0x10u), q20 = LQ(ls, C + 0x20u), q30 = LQ(ls, C + 0x30u), q40 = LQ(ls, C + 0x40u);
    if (!(q10._u32[3] > id._u32[0])) return 0;                           /* clgt r5, r81 == 0: the assert at 0x145C0 */
    const u128 r52 = ROT(q10, 3), r51 = ROT(q40, 1), r44 = ROT(q20, 2), r37 = ROT(q10, 2), r35 = ROT(q20, 3);
    const u128 r31 = ROT(q30, 3), r27 = ROT(q30, 1);
    u128 r43, r18;
    for (int i = 0; i < 4; i++) {
        const uint32_t gt = id._u32[i] > r51._u32[i];
        r43._u32[i] = gt ? r51._u32[i] + r52._u32[i] - id._u32[i] : r51._u32[i] - id._u32[i];
        r18._u32[i] = (r43._u32[i] & 15u) + 2u;
    }
    const uint32_t a = r43._u32[0] * r44._u32[0] + r37._u32[0];
    const uint32_t c = a + r35._u32[0], e = c + q30._u32[0], b = e + r31._u32[0], d = b + r27._u32[0];
    const u128 old10 = LQ(ls, OUT + 0x10u);
    o->out0._u32[0] = a; o->out0._u32[1] = b; o->out0._u32[2] = c; o->out0._u32[3] = d;
    o->out10 = old10; o->out10._u32[0] = e;
    o->r3 = r18; o->tag = r18._u32[0];
    return 1;
}
static inline void w14450_stack(uint8_t* ls, const spu_context* ctx)
{
    const uint32_t sp = ctx->gpr[1]._u32[0] & SPU_LS_MASK;
    SQ(ls, sp - 0x20u, ctx->gpr[81]); SQ(ls, sp - 0x40u, ctx->gpr[126]); SQ(ls, sp - 0x10u, ctx->gpr[80]);
    SQ(ls, sp - 0x30u, ctx->gpr[82]); SQ(ls, sp + 0x10u, ctx->gpr[0]); SQ(ls, sp - 0x60u, ctx->gpr[1]);
}
static int n14450(spu_context* ctx)
{
    ctl_once();
    if (!s_slot || t_bypass || (g_spu_jobrec_mode & SPU_JOBREC_RECORD) || ctx->event_mask) return 0;
    uint8_t* ls = ctx->ls;
    P14450 p;
    if (__builtin_expect(s_check, 0)) {
        /* the prediction on a copy of the stack slots and the two output quads, then the lifted function */
        static _Thread_local uint8_t* cp;
        if (!cp && !(cp = (uint8_t*)malloc(SPU_LS_SIZE + 64))) return 0;
        memcpy(cp, ls, SPU_LS_SIZE);
        w14450_stack(cp, ctx);
        const int ok = p14450(cp, ctx, &p);
        const uint32_t OUT = ctx->gpr[4]._u32[0];
        if (ok) { SQ(cp, OUT + 0x10u, p.out10); SQ(cp, OUT, p.out0); }
        const u128 r0 = ctx->gpr[0];
        t_bypass = 1;
        { const int32_t si = (int32_t)ctx->image_id; ctx->host_depth++;
          jobmod_ab654d30fd90_efe70_spu_func_00014450(ctx); spu_drain_call(ctx, r0._u32[0]); ctx->host_depth--; spu_img_restore(ctx, si); }
        t_bypass = 0;
        ctx->gpr[0] = r0;
        if (ok) {
            const unsigned long long n = __atomic_add_fetch(&s_chk, 1, __ATOMIC_RELAXED);
            const int bad = memcmp(cp, ls, SPU_LS_SIZE) ? 1 : memcmp(&p.r3, &ctx->gpr[3], 16) ? 2 : 0;
            if (bad && __atomic_add_fetch(&s_bad, 1, __ATOMIC_RELAXED) <= 8) {
                uint32_t f = 0; while (f < SPU_LS_SIZE && cp[f] == ls[f]) f++;
                fprintf(stderr, "[j218ctl] CHECK 0x14450 differs (%s): first LS byte 0x%05X, r3 native %08X lifted %08X\n",
                        bad == 1 ? "local store" : "r3", f, p.r3._u32[0], ctx->gpr[3]._u32[0]);
            }
            if (s_stats && n % 1000000ull == 0) fprintf(stderr, "[j218ctl] 0x14450 checks %llu, %llu differ\n", n, s_bad);
        }
        ctx->pc = ctx->gpr[0]._u32[0];
        return 1;
    }
    if (!p14450(ls, ctx, &p)) { if (s_stats) __atomic_add_fetch(&s_d14450, 1, __ATOMIC_RELAXED); return 0; }
    w14450_stack(ls, ctx);
    const uint32_t OUT = ctx->gpr[4]._u32[0];
    const u128 ms = spu_rdch(ctx, SPU_RdMachStat);
    SQ(ls, OUT + 0x10u, p.out10);
    SQ(ls, OUT, p.out0);
    {   /* the interrupt window: bid, the tag wait, bihz back on when MachStat said they were on */
        u128 m, u;
        memset(&m, 0, sizeof m); memset(&u, 0, sizeof u);
        m._u32[0] = p.tag < 32u ? 1u << p.tag : 0u; u._u32[0] = 2u;
        ctx->int_enable = 0;
        spu_wrch(ctx, MFC_WrTagMask, m);
        spu_wrch(ctx, MFC_WrTagUpdate, u);
        (void)spu_rdch(ctx, MFC_RdTagStat);
        if (ms._u32[0] & 1u) ctx->int_enable = 1;
    }
    ctx->gpr[3] = p.r3;
    if (s_stats) {
        const unsigned long long n = __atomic_add_fetch(&s_n14450, 1, __ATOMIC_RELAXED);
        if (n % 1000000ull == 0) fprintf(stderr, "[j218ctl] 0x14450 %llu calls, %llu declined\n", n, s_d14450);
    }
    return 1;
}

__attribute__((constructor)) static void j218ctl_register(void)
{
    spu_native_register(J218C_IMAGE, 0x14450u, n14450);
}
