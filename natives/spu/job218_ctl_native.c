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
 *   0x145C8  the blend node (6 calls a street job), mode 0 (the only mode the recordings and the game run): the three
 *            slot lookups (out, B, C) as 0x14450 makes them, the bone blend 0x16320 and, when the rig has float
 *            channels, the channel blend 0x17280 (each through its own native, else the lifted function), then the
 *            out slot's flag word (| 3, | (B's | C's) & 4). Its frame and its callees' frames lie below the caller's
 *            stack pointer: dead when it returns (the job replay is told so); the caller's link slot sp+0x10 is
 *            written as the lifted code does. J218_BLENDNODE=0: the lifted function.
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
void jobmod_ab654d30fd90_efe70_spu_func_000145C8(spu_context* ctx);
void jobmod_ab654d30fd90_efe70_spu_func_00016320(spu_context* ctx);
void jobmod_ab654d30fd90_efe70_spu_func_00017280(spu_context* ctx);
int spu_native_entry(spu_context* ctx, uint32_t addr);

#define J218C_IMAGE 218
#define LQM(a) ((a) & 0x3FFF0u)

static int s_init = -1, s_slot = 1, s_bnode = 1, s_check, s_stats;
static unsigned long long s_n14450, s_d14450, s_chk, s_bad, s_n145C8, s_d145C8, s_chk2, s_bad2;
static _Thread_local int t_bypass;

static __attribute__((noinline, cold)) void ctl_init(void)
{
    { const char* v = getenv("J218_SLOT"); s_slot = !(v && v[0] == '0'); }
    { const char* v = getenv("J218_BLENDNODE"); s_bnode = !(v && v[0] == '0'); }
    s_check = getenv("J218CTL_CHECK") != 0;
    s_stats = getenv("J218CTL_STATS") != 0;
    fprintf(stderr, "[j218ctl] control-code natives: slot lookup 0x14450 %s, blend node 0x145C8 %s%s\n",
            s_slot ? "on" : "off (J218_SLOT=0)", s_bnode ? "on" : "off (J218_BLENDNODE=0)",
            s_check ? ", CHECK mode (the lifted result is kept)" : "");
    __atomic_store_n(&s_init, 1, __ATOMIC_RELEASE);
}
static inline void ctl_once(void) { if (__builtin_expect(__atomic_load_n(&s_init, __ATOMIC_ACQUIRE) < 0, 0)) ctl_init(); }

static inline u128 LQ(const uint8_t* ls, uint32_t a)
{
    u128 v; const uint8_t* p = ls + LQM(a);
    for (int k = 0; k < 4; k++) { uint32_t w; memcpy(&w, p + 4 * k, 4); v._u32[k] = __builtin_bswap32(w); }
    return v;
}
static inline void SQ(uint8_t* ls, uint32_t a, u128 v)
{
    uint8_t* p = ls + LQM(a);
    for (int k = 0; k < 4; k++) { const uint32_t w = __builtin_bswap32(v._u32[k]); memcpy(p + 4 * k, &w, 4); }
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
/* the lookup's values from the context's four quads (no write; 0 = the module's assert would fire) */
static int slot_info(const uint8_t* ls, uint32_t C, u128 id, uint32_t OUT, P14450* o)
{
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
    return slot_info(ls, C, id, OUT, o);
}
/* the lookup's tag wait inside its interrupt window (RdMachStat first, as the lifted order) */
static inline void slot_wait(spu_context* ctx, uint32_t tag, u128 ms)
{
    u128 m, u;
    memset(&m, 0, sizeof m); memset(&u, 0, sizeof u);
    m._u32[0] = tag < 32u ? 1u << tag : 0u; u._u32[0] = 2u;
    ctx->int_enable = 0;
    spu_wrch(ctx, MFC_WrTagMask, m);
    spu_wrch(ctx, MFC_WrTagUpdate, u);
    (void)spu_rdch(ctx, MFC_RdTagStat);
    if (ms._u32[0] & 1u) ctx->int_enable = 1;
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
    slot_wait(ctx, p.tag, ms);    /* the interrupt window: bid, the tag wait, bihz back on when MachStat said they were on */
    ctx->gpr[3] = p.r3;
    if (s_stats) {
        const unsigned long long n = __atomic_add_fetch(&s_n14450, 1, __ATOMIC_RELAXED);
        if (n % 1000000ull == 0) fprintf(stderr, "[j218ctl] 0x14450 %llu calls, %llu declined\n", n, s_d14450);
    }
    return 1;
}

/* ---- 0x145C8, the blend node (L45157-45380), mode 0 ----
 * r3 = C, r4 / r5 / r6 = the slot ids of out / B / C, r7 = mode, r8 = t, r9 = the rig descriptor. Mode 0 = the path at
 * 0x146F8, taken when (r7 - 1) > 5 unsigned (mode 0, or a mode past the jump table). With each slot's lookup quads
 * {a, b, c, d} (bones, bone weights, channels, channel weights) and e (the flag word's address):
 *   fB = W(e_B), fC = W(e_C) (the big-endian word at e, as rotqby reads it from its quad);
 *   0x16320(r3 = out {a,b,c,d}, r4 = rot4 out, r5 = B quad, r6 = fB & 1 ? rot4 B : 0, r7 = C quad, r8 = fC & 1 ? rot4 C : 0,
 *           r9 = t, r10 = h(desc+0x10));
 *   if h(desc+0x12): 0x17280(r3 = rot8 out, r4 = rot12 out, r5 = rot8 B, r6 = fB & 2 ? rot12 B : 0, r7 = rot8 C,
 *           r8 = fC & 2 ? rot12 C : 0, r9 = W(desc+0x2C) ? desc + 44 + W(desc+0x2C) : 0, r10 = t, r11 = h(desc+0x12));
 *   W(e_out) |= 3 (the quad read, the word inserted at (e_out >> 2) & 3, stored); then W(e_B) and W(e_C) read again and
 *   the word stored once more as that | ((W(e_B) | W(e_C)) & 4).
 * The three lookups' tag waits (out, B, C) come first, each inside its interrupt window, as the lifted calls do them. */
static inline u128 QW(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { u128 v; v._u32[0] = a; v._u32[1] = b; v._u32[2] = c; v._u32[3] = d; return v; }
static inline uint32_t RW(const uint8_t* ls, uint32_t e)          /* rotqby(lqd(e), e): the word at e within its quad */
{
    const uint8_t* q = ls + LQM(e); const uint32_t o = e & 15u;
    return (uint32_t)q[o] << 24 | (uint32_t)q[(o + 1u) & 15u] << 16 | (uint32_t)q[(o + 2u) & 15u] << 8 | q[(o + 3u) & 15u];
}
static inline void WW(uint8_t* ls, uint32_t e, uint32_t v)        /* cwd(e, 0) + shufb + stqd: word (e >> 2) & 3 of e's quad */
{
    uint8_t* q = ls + LQM(e) + 4u * ((e >> 2) & 3u);
    q[0] = (uint8_t)(v >> 24); q[1] = (uint8_t)(v >> 16); q[2] = (uint8_t)(v >> 8); q[3] = (uint8_t)v;
}
typedef struct { P14450 s[3]; uint32_t sp2, desc, nc; u128 t, r10b, r11c, r9c; } P145C8;
static inline u128 ROTB(u128 v, int n)   /* rotqbyi by n bytes (big-endian byte order of the quad) */
{
    uint8_t b[16], o[16];
    for (int k = 0; k < 4; k++) { b[4 * k] = (uint8_t)(v._u32[k] >> 24); b[4 * k + 1] = (uint8_t)(v._u32[k] >> 16); b[4 * k + 2] = (uint8_t)(v._u32[k] >> 8); b[4 * k + 3] = (uint8_t)v._u32[k]; }
    for (int i = 0; i < 16; i++) o[i] = b[(i + n) & 15];
    u128 r; for (int k = 0; k < 4; k++) r._u32[k] = (uint32_t)o[4 * k] << 24 | (uint32_t)o[4 * k + 1] << 16 | (uint32_t)o[4 * k + 2] << 8 | o[4 * k + 3];
    return r;
}
static int p145C8(const uint8_t* ls, const spu_context* ctx, P145C8* o)
{
    const u128 r1 = ctx->gpr[1];
    const uint32_t sp = r1._u32[0] & SPU_LS_MASK, C = ctx->gpr[3]._u32[0];
    if ((sp & 15u) || sp < 0x800u || sp + 0x20u > SPU_LS_SIZE) return 0;
    if (!(ctx->gpr[7]._u32[0] - 1u > 5u)) return 0;                      /* modes 1-6: the jump table (never seen) */
    if ((int32_t)(r1._u32[1] - 256u) < 0 || (int32_t)(r1._u32[1] - 256u - 96u) < 0) return 0;   /* the stack checks */
    const uint32_t sp2 = sp - 256u;
    /* the slot table and the descriptor must not lie in the dead frames [sp - 0x800, sp + 0x20) */
    for (uint32_t q = 0x10; q <= 0x40; q += 0x10) { const uint32_t a = LQM(C + q); if (a + 16u > sp - 0x800u && a < sp + 0x20u) return 0; }
    const uint32_t desc = ctx->gpr[9]._u32[0];
    for (uint32_t q = 0x10; q <= 0x20; q += 0x10) { const uint32_t a = LQM(desc + q); if (a + 16u > sp - 0x800u && a < sp + 0x20u) return 0; }
    const u128 ids[3] = { ctx->gpr[4], ctx->gpr[5], ctx->gpr[6] };
    for (int k = 0; k < 3; k++) {
        const uint32_t out = sp2 + 32u + 32u * (uint32_t)k;
        if (!slot_info(ls, C, ids[k], out, &o->s[k])) return 0;
    }
    o->sp2 = sp2; o->desc = desc; o->t = ctx->gpr[8];
    /* lqd r32, 0x10(r84): the aligned quad; r10 = 0xFFFF & rotqbyi(it, 14); r11 = 0xFFFF & it; brhz on its halfword 1 */
    const u128 d10 = LQ(ls, desc + 0x10u), d20 = LQ(ls, desc + 0x20u), r29 = ROTB(d10, 14), r14 = ROT(d20, 3);
    const u128 dq = ctx->gpr[9];
    for (int i = 0; i < 4; i++) {
        o->r10b._u32[i] = r29._u32[i] & 0xFFFFu;
        o->r11c._u32[i] = d10._u32[i] & 0xFFFFu;
        o->r9c._u32[i] = r14._u32[i] ? dq._u32[i] + 44u + r14._u32[i] : 0u;   /* selb(desc + 44 + w, 0, w == 0) */
    }
    o->nc = d10._u32[0] & 0xFFFFu;
    return 1;
}
static inline u128 SROT(u128 v, int k) { return ROT(v, k); }
static int run145C8(spu_context* ctx, uint8_t* ls, const P145C8* p, int live)
{
    /* the caller's link slot */
    SQ(ls, (ctx->gpr[1]._u32[0] & SPU_LS_MASK) + 0x10u, ctx->gpr[0]);
    u128 q[3][2];
    for (int k = 0; k < 3; k++) {
        const uint32_t out = p->sp2 + 32u + 32u * (uint32_t)k;
        u128 ms; memset(&ms, 0, sizeof ms);
        if (live) ms = spu_rdch(ctx, SPU_RdMachStat);
        P14450 s = p->s[k];
        s.out10 = LQ(ls, out + 0x10u); s.out10._u32[0] = p->s[k].out10._u32[0];   /* words 1-3: the frame's bytes now */
        SQ(ls, out + 0x10u, s.out10);
        SQ(ls, out, s.out0);
        if (live) slot_wait(ctx, s.tag, ms);
        q[k][0] = s.out0; q[k][1] = s.out10;
    }
    const u128 O = q[0][0], Bq = q[1][0], Cq = q[2][0];
    const uint32_t eO = q[0][1]._u32[0], eB = q[1][1]._u32[0], eC = q[2][1]._u32[0];
    const uint32_t fB = RW(ls, eB), fC = RW(ls, eC);
    const u128 z = QW(0, 0, 0, 0);
    /* the bone blend */
    const u128 sv1 = ctx->gpr[1], sv0 = ctx->gpr[0];
    u128 r[12];
    memcpy(r, &ctx->gpr[0], sizeof r);
    for (int i = 0; i < 4; i++) ctx->gpr[1]._u32[i] = sv1._u32[i] - 256u;   /* ai r1, r1, -256 */
    ctx->gpr[3] = O; ctx->gpr[4] = SROT(O, 1); ctx->gpr[5] = Bq; ctx->gpr[6] = (fB & 1u) ? SROT(Bq, 1) : z;
    ctx->gpr[7] = Cq; ctx->gpr[8] = (fC & 1u) ? SROT(Cq, 1) : z; ctx->gpr[9] = p->t;
    ctx->gpr[10] = p->r10b;
    ctx->gpr[0] = QW(0x14764u, 0, 0, 0);
    if (!spu_native_entry(ctx, 0x16320u)) {
        const int32_t si = (int32_t)ctx->image_id; ctx->host_depth++;
        jobmod_ab654d30fd90_efe70_spu_func_00016320(ctx); spu_drain_call(ctx, 0x14764u); ctx->host_depth--; spu_img_restore(ctx, si);
    }
    if (p->nc) {   /* the channel blend */
        for (int i = 0; i < 4; i++) ctx->gpr[1]._u32[i] = sv1._u32[i] - 256u;
        ctx->gpr[3] = SROT(O, 2); ctx->gpr[4] = SROT(O, 3); ctx->gpr[5] = SROT(Bq, 2); ctx->gpr[6] = (fB & 2u) ? SROT(Bq, 3) : z;
        ctx->gpr[7] = SROT(Cq, 2); ctx->gpr[8] = (fC & 2u) ? SROT(Cq, 3) : z;
        ctx->gpr[9] = p->r9c; ctx->gpr[10] = p->t; ctx->gpr[11] = p->r11c;
        ctx->gpr[0] = QW(0x147DCu, 0, 0, 0);
        if (!spu_native_entry(ctx, 0x17280u)) {
            const int32_t si = (int32_t)ctx->image_id; ctx->host_depth++;
            jobmod_ab654d30fd90_efe70_spu_func_00017280(ctx); spu_drain_call(ctx, 0x147DCu); ctx->host_depth--; spu_img_restore(ctx, si);
        }
    }
    memcpy(&ctx->gpr[0], r, sizeof r);    /* r0 .. r11 as at the entry: volatile, but r0 / r1 are the caller's */
    ctx->gpr[0] = sv0; ctx->gpr[1] = sv1;
    /* the out slot's flag word */
    const uint32_t f1 = RW(ls, eO) | 3u;
    WW(ls, eO, f1);
    const uint32_t gB = RW(ls, eB), gC = RW(ls, eC);
    WW(ls, eO, f1 | ((gB | gC) & 4u));
    return 1;
}
static int n145C8(spu_context* ctx)
{
    ctl_once();
    if (!s_bnode || t_bypass || (g_spu_jobrec_mode & SPU_JOBREC_RECORD) || ctx->event_mask) return 0;
    P145C8 p;
    if (__builtin_expect(s_check, 0)) {
        static _Thread_local uint8_t *cp, *snap;
        if (!cp && !(cp = (uint8_t*)malloc(SPU_LS_SIZE + 64))) return 0;
        if (!snap && !(snap = (uint8_t*)malloc(SPU_LS_SIZE + 64))) return 0;
        const int ok = p145C8(ctx->ls, ctx, &p);
        u128 gs[128];
        memcpy(gs, ctx->gpr, sizeof gs);
        const uint32_t ie = ctx->int_enable;
        uint8_t* real = ctx->ls;
        if (ok) {   /* the native without its channel operations on the real local store (a lifted callee writes through
                     * ctx->ls_store, not ctx->ls), its result kept aside, the local store put back; then the lifted node */
            memcpy(snap, real, SPU_LS_SIZE);
            t_bypass = 1;
            run145C8(ctx, real, &p, 0);
            t_bypass = 0;
            memcpy(cp, real, SPU_LS_SIZE);
            memcpy(real, snap, SPU_LS_SIZE);
            memcpy(ctx->gpr, gs, sizeof gs); ctx->int_enable = ie;
        }
        const u128 r0 = ctx->gpr[0];
        t_bypass = 1;
        { const int32_t si = (int32_t)ctx->image_id; ctx->host_depth++;
          jobmod_ab654d30fd90_efe70_spu_func_000145C8(ctx); spu_drain_call(ctx, r0._u32[0]); ctx->host_depth--; spu_img_restore(ctx, si); }
        t_bypass = 0;
        ctx->gpr[0] = r0;
        if (ok) {
            const uint32_t sp = gs[1]._u32[0] & SPU_LS_MASK, lo = sp - 0x800u;   /* the dead frames are not compared */
            int bad = memcmp(cp, real, lo) || memcmp(cp + sp, real + sp, SPU_LS_SIZE - sp);
            const unsigned long long n = __atomic_add_fetch(&s_chk2, 1, __ATOMIC_RELAXED);
            if (bad && __atomic_add_fetch(&s_bad2, 1, __ATOMIC_RELAXED) <= 8) {
                uint32_t f = 0; while (f < SPU_LS_SIZE && (cp[f] == real[f] || (f >= lo && f < sp))) f++;
                fprintf(stderr, "[j218ctl] CHECK 0x145C8 differs: first LS byte 0x%05X native %02X lifted %02X (sp %05X)\n",
                        f, cp[f], real[f], sp);
            }
            if (s_stats && n % 100000ull == 0) fprintf(stderr, "[j218ctl] 0x145C8 checks %llu, %llu differ\n", n, s_bad2);
        }
        ctx->pc = ctx->gpr[0]._u32[0];
        return 1;
    }
    if (!p145C8(ctx->ls, ctx, &p)) { if (s_stats) __atomic_add_fetch(&s_d145C8, 1, __ATOMIC_RELAXED); return 0; }
    run145C8(ctx, ctx->ls, &p, 1);
    { const uint32_t sp = ctx->gpr[1]._u32[0] & SPU_LS_MASK; spu_native_dead_ls(sp - 0x800u, sp); }
    if (s_stats) {
        const unsigned long long n = __atomic_add_fetch(&s_n145C8, 1, __ATOMIC_RELAXED);
        if (n % 100000ull == 0) fprintf(stderr, "[j218ctl] 0x145C8 %llu calls, %llu declined\n", n, s_d145C8);
    }
    return 1;
}

__attribute__((constructor)) static void j218ctl_register(void)
{
    spu_native_register(J218C_IMAGE, 0x14450u, n14450);
    spu_native_register(J218C_IMAGE, 0x145C8u, n145C8);
}
