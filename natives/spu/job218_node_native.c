/* inFAMOUS 2: the node program of the character-animation job 218 (jobmod_ab654d30fd90_efe70), node kernels natively
 * (agent an1, 2026-11-25; docs/JOB218_NATIVE.md).
 *
 * The node program (main's dispatch loop 0x56A8) runs one handler per node; a handler is an ABI function
 * (r3 = node, r4 = the job context C, r5 = the stream iterator in main's frame) that returns the next node in r3.
 * Each native here is exact to its lifted function: the same local-store writes that outlive it (pose records,
 * the iterator's words, the caller's link slot sp+0x10), the same return register (all four lanes). Its own frame
 * and its callees' lie below the caller's stack pointer: dead when it returns (declared so to the job replay).
 *
 *   0x6CE0  node type 9 (0x5B68), the pose overrides: two record groups from the stream (0x66F8 / 0x6778), each record
 *           (16 bytes: x, y, z floats, an op byte at +12, a bone index s16 at +14; index >= 1000 = 1000 + C+0x134's
 *           word) writes one field of the bone's record in the pose at C+0x170: op 0 scale = (x, y, z, 1.0), op 1
 *           rotation = the quaternion of the angles (0x13958), op 2 translation = (x, y, z, z), op 3 scale *= (x, y, z)
 *           (exact SPU fm) with w = 1.0. J218_NODE9=0: the lifted function.
 *
 * Declines (returns 0: the lifted function runs) before any write: an event mask (interrupts could be delivered),
 * a stack pointer out of shape. J218NODE_CHECK=1: the native on a copy of the local store, the lifted handler on the
 * real one, compared outside the dead frames (the lifted result is kept). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "spu_context.h"
#include "spu_helpers.h"
#include "spu_jobrec.h"

int spu_native_register(int image_id, uint32_t addr, int (*fn)(spu_context*));
int spu_native_entry(spu_context* ctx, uint32_t addr);
void jobmod_ab654d30fd90_efe70_spu_func_00006CE0(spu_context* ctx);
void jobmod_ab654d30fd90_efe70_spu_func_00013958(spu_context* ctx);

#define J218N_IMAGE 218
#define LQM(a) ((a) & 0x3FFF0u)

static int s_init = -1, s_n9 = 1, s_check, s_stats;
static unsigned long long s_calls9, s_chk, s_bad;
static _Thread_local int t_bypass;

static __attribute__((noinline, cold)) void node_init(void)
{
    { const char* v = getenv("J218_NODE9"); s_n9 = !(v && v[0] == '0'); }
    s_check = getenv("J218NODE_CHECK") != 0;
    s_stats = getenv("J218NODE_STATS") != 0;
    fprintf(stderr, "[j218node] node kernels: type 9 (0x6CE0) %s%s\n", s_n9 ? "on" : "off (J218_NODE9=0)",
            s_check ? ", CHECK mode (the lifted result is kept)" : "");
    __atomic_store_n(&s_init, 1, __ATOMIC_RELEASE);
}
static inline void node_once(void) { if (__builtin_expect(__atomic_load_n(&s_init, __ATOMIC_ACQUIRE) < 0, 0)) node_init(); }

/* ---- local store, as the SPU code reads and writes it ---- */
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
static inline u128 QW(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { u128 v; v._u32[0] = a; v._u32[1] = b; v._u32[2] = c; v._u32[3] = d; return v; }
/* rotqby(lqd(e), e): the quad of e rotated so that the byte at e comes first (it wraps inside the quad) */
static inline u128 RQ(const uint8_t* ls, uint32_t e)
{
    const uint8_t* q = ls + LQM(e); const uint32_t o = e & 15u;
    u128 v;
    if (__builtin_expect(o == 0, 1)) {   /* aligned: the quad itself */
        for (int k = 0; k < 4; k++) { uint32_t w; memcpy(&w, q + 4 * k, 4); v._u32[k] = __builtin_bswap32(w); }
        return v;
    }
    for (int k = 0; k < 4; k++)
        v._u32[k] = (uint32_t)q[(o + 4u * k) & 15u] << 24 | (uint32_t)q[(o + 4u * k + 1u) & 15u] << 16 |
                    (uint32_t)q[(o + 4u * k + 2u) & 15u] << 8 | q[(o + 4u * k + 3u) & 15u];
    return v;
}
static inline uint32_t RW(const uint8_t* ls, uint32_t e)
{
    const uint32_t o = e & 15u;
    if (__builtin_expect(o <= 12u, 1)) { uint32_t w; memcpy(&w, ls + LQM(e) + o, 4); return __builtin_bswap32(w); }   /* no wrap */
    return RQ(ls, e)._u32[0];
}
/* rotqby by e + 14 (+ 0xFFFF mask): the halfword at e within its quad */
static inline uint32_t RH(const uint8_t* ls, uint32_t e)
{
    const uint8_t* q = ls + LQM(e); const uint32_t o = e & 15u;
    return (uint32_t)q[o] << 8 | q[(o + 1u) & 15u];
}
/* cwd(e, 0) + shufb + stqd: the word at e & ~3 within its quad */
static inline void WW(uint8_t* ls, uint32_t e, uint32_t v)
{
    uint8_t* q = ls + LQM(e) + 4u * ((e >> 2) & 3u);
    q[0] = (uint8_t)(v >> 24); q[1] = (uint8_t)(v >> 16); q[2] = (uint8_t)(v >> 8); q[3] = (uint8_t)v;
}

/* 0x66F8: the iterator's counter (it+4) += 1; p = it+8's word; p == 0 -> 0; the halfword at p == the counter ->
 * it+8 = p + 2, 1; else 0 */
static inline int it_next(uint8_t* ls, uint32_t it)
{
    const uint32_t n = RW(ls, it + 4u) + 1u;
    WW(ls, it + 4u, n);
    const uint32_t p = RW(ls, it + 8u);
    if (p == 0) return 0;
    if (RH(ls, p) != n) return 0;
    WW(ls, it + 8u, p + 2u);
    return 1;
}
/* 0x6778: off = the halfword at it+8's word; it+8 += 2; the records at it+12's word + off */
static inline uint32_t it_recs(uint8_t* ls, uint32_t it)
{
    const uint32_t p = RW(ls, it + 8u), off = RH(ls, p);   /* the halfword is read before the store (lqd at 0x67A4) */
    WW(ls, it + 8u, p + 2u);
    return RW(ls, it + 12u) + off;
}

/* ---- 0x6CE0: node type 9 ---- */
static void run6CE0(spu_context* ctx, uint8_t* ls)
{
    const u128 node = ctx->gpr[3], r0 = ctx->gpr[0], r1 = ctx->gpr[1];
    const uint32_t C = ctx->gpr[4]._u32[0], it = ctx->gpr[5]._u32[0], sp = r1._u32[0] & SPU_LS_MASK;
    const uint32_t sp2 = sp - 208u;
    SQ(ls, sp + 0x10u, r0);                                         /* the caller's link slot */
    if (it_next(ls, it)) {
        for (int k = 1; k < 3; k++) {
            const uint32_t p = RW(ls, it + 8u);
            const uint32_t count = RH(ls, p);
            WW(ls, it + 8u, p + 2u);
            if (!count) continue;
            uint32_t rec = it_recs(ls, it);
            const uint32_t pose = LQ(ls, C + 0x170u)._u32[0];
            for (uint32_t i = 0; i < count; i++, rec += 16u) {
                const uint32_t bone_hw = RH(ls, rec + 14u);
                const int32_t bone = (int32_t)(int16_t)bone_hw;
                const int32_t opb = (int32_t)(int8_t)(RW(ls, rec + 12u) >> 24);
                uint32_t b = (uint32_t)bone;
                if (bone - 1000 >= 0) b = (uint32_t)(bone - 1000) + LQ(ls, C + 0x130u)._u32[1];
                const uint32_t R = pose + 48u * b;
                if ((uint32_t)opb > 3u) continue;
                const uint32_t x = RW(ls, rec), y = RW(ls, rec + 4u), z = RW(ls, rec + 8u);
                switch (opb) {
                case 0: SQ(ls, R + 0x20u, QW(x, y, z, 0x3F800000u)); break;
                case 2: SQ(ls, R + 0x10u, QW(x, y, z, z)); break;
                case 3: {
                    const u128 s = LQ(ls, R + 0x20u);
                    const u128 m = spu_fm(QW(s._u32[0], s._u32[1], s._u32[2], 0), QW(x, y, z, 0));
                    SQ(ls, R + 0x20u, QW(m._u32[0], m._u32[1], m._u32[2], 0x3F800000u));
                    break;
                }
                case 1: {   /* 0x13958(r3 = sp2 + 32, r4 / r5 / r6 = the three angles' quads, r7 = 0), then that quad */
                    u128 sv[12];
                    memcpy(sv, ctx->gpr, sizeof sv);
                    for (int w = 0; w < 4; w++) ctx->gpr[3]._u32[w] = r1._u32[w] - 208u + 32u;   /* ai r3, r1, 32 */
                    ctx->gpr[4] = RQ(ls, rec); ctx->gpr[5] = RQ(ls, rec + 4u); ctx->gpr[6] = RQ(ls, rec + 8u);
                    ctx->gpr[7] = QW(0, 0, 0, 0);
                    for (int w = 0; w < 4; w++) ctx->gpr[1]._u32[w] = r1._u32[w] - 208u;
                    ctx->gpr[0] = QW(0x6F20u, 0, 0, 0);
                    if (!spu_native_entry(ctx, 0x13958u)) {
                        const int32_t si = (int32_t)ctx->image_id; ctx->host_depth++;
                        jobmod_ab654d30fd90_efe70_spu_func_00013958(ctx); spu_drain_call(ctx, 0x6F20u); ctx->host_depth--;
                        spu_img_restore(ctx, si);
                    }
                    memcpy(ctx->gpr, sv, sizeof sv);
                    SQ(ls, R, LQ(ls, sp2 + 32u));
                    break;
                }
                }
            }
        }
    }
    for (int w = 0; w < 4; w++) ctx->gpr[3]._u32[w] = node._u32[w] + 4u;   /* ai r3, r89, 4 */
    ctx->gpr[0] = r0; ctx->gpr[1] = r1;
}
static int n6CE0(spu_context* ctx)
{
    node_once();
    if (!s_n9 || t_bypass || (g_spu_jobrec_mode & SPU_JOBREC_RECORD) || ctx->event_mask) return 0;
    const uint32_t sp = ctx->gpr[1]._u32[0] & SPU_LS_MASK;
    if ((sp & 15u) || sp < 0x1000u || sp + 0x20u > SPU_LS_SIZE) return 0;
    if (__builtin_expect(s_check, 0)) {
        /* the native on the real local store (lifted callees write through ctx->ls_store, not ctx->ls), its result
         * kept aside, the local store put back, then the lifted handler */
        static _Thread_local uint8_t *cp, *snap;
        if (!cp && !(cp = (uint8_t*)malloc(SPU_LS_SIZE + 64))) return 0;
        if (!snap && !(snap = (uint8_t*)malloc(SPU_LS_SIZE + 64))) return 0;
        u128 gs[128];
        memcpy(gs, ctx->gpr, sizeof gs);
        const uint32_t ie = ctx->int_enable;
        uint8_t* real = ctx->ls;
        memcpy(snap, real, SPU_LS_SIZE);
        t_bypass = 1;
        run6CE0(ctx, real);
        const u128 r3n = ctx->gpr[3];
        t_bypass = 0;
        memcpy(cp, real, SPU_LS_SIZE);
        memcpy(real, snap, SPU_LS_SIZE);
        memcpy(ctx->gpr, gs, sizeof gs); ctx->int_enable = ie;
        const u128 r0 = ctx->gpr[0];
        t_bypass = 1;
        { const int32_t si = (int32_t)ctx->image_id; ctx->host_depth++;
          jobmod_ab654d30fd90_efe70_spu_func_00006CE0(ctx); spu_drain_call(ctx, r0._u32[0]); ctx->host_depth--; spu_img_restore(ctx, si); }
        t_bypass = 0;
        ctx->gpr[0] = r0;
        const uint32_t lo = sp - 0x1000u;
        const int bad = memcmp(cp, real, lo) || memcmp(cp + sp, real + sp, SPU_LS_SIZE - sp) ? 1 : memcmp(&r3n, &ctx->gpr[3], 16) ? 2 : 0;
        const unsigned long long n = __atomic_add_fetch(&s_chk, 1, __ATOMIC_RELAXED);
        if (bad && __atomic_add_fetch(&s_bad, 1, __ATOMIC_RELAXED) <= 8) {
            uint32_t f = 0; while (f < SPU_LS_SIZE && (cp[f] == real[f] || (f >= lo && f < sp))) f++;
            fprintf(stderr, "[j218node] CHECK 0x6CE0 differs (%s): first LS byte 0x%05X native %02X lifted %02X (sp %05X)\n",
                    bad == 1 ? "local store" : "r3", f, cp[f], real[f], sp);
        }
        if (s_stats && n % 100000ull == 0) fprintf(stderr, "[j218node] 0x6CE0 checks %llu, %llu differ\n", n, s_bad);
        ctx->pc = ctx->gpr[0]._u32[0];
        return 1;
    }
    run6CE0(ctx, ctx->ls);
    spu_native_dead_ls(sp - 0x1000u, sp);
    if (s_stats) {
        const unsigned long long n = __atomic_add_fetch(&s_calls9, 1, __ATOMIC_RELAXED);
        if (n % 100000ull == 0) fprintf(stderr, "[j218node] 0x6CE0 %llu calls\n", n);
    }
    return 1;
}

__attribute__((constructor)) static void j218node_register(void)
{
    spu_native_register(J218N_IMAGE, 0x6CE0u, n6CE0);
}
