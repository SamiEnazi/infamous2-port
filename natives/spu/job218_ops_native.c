/* inFAMOUS 2: natives of the graph-op handlers of image 218 (jobmod_ab654d30fd90_efe70, the per-object skeletal
 * animation job; the program VM's dispatch 0x56A8 calls one handler per step). Game-derived: natives/spu of the port,
 * never the engine. (native/spu, job 218 stage 2 step 1, 2026-12-10; work/maps/native-port-plan.md)
 *
 * Two handlers have a plain-C rewrite (job218_ops_c.h): op 8 0x11330 and op 9 0x6CE0. Every other op (4, 6, 7,
 * 10-17) runs the handler the player's own PC translated from the player's own game; its row in s_nf is there for
 * J218OPS_STATS only. Until 2026-12-15 those ops had machine-made C forms here too (made from the game's own code):
 * taken out, the port's source holds no such code for this job, and the crowd ran as fast without them (m07 crowd, v2
 * module, 4C/8T: 144.5 fps against 144.2 and 148.9).
 *
 * The plain-C rewrites give the same output within a few ulps, not bit for bit, so the whole-job replay's exact
 * compare fails with them on; their gate is the per-call check below with the float tolerance (op 8: every call in
 * spu3-p2 / ck-rec2 / ck-rec3, 0 differ, worst 29 ulps; ~2,500 TSC ticks a call vs ~16,000-18,000 lifted) or, for op 9
 * (its lifted body cannot run alone), the same compare offline against the SPU interpreter (68 / 68 calls, all within
 * 1e-6; ~950 ticks a call). Ops 8 + 9 on, the rest lifted: best us/job spu3-p2 31.4 -> 27.6, ck-rec2 46.3 -> 40.4,
 * ck-rec3 77.9 -> 68.0 (2 rounds of 7 repeats each, same build).
 *
 * Switches (read at the first call): PS3_NATIVE_J218_OPS = a mask of op numbers (bit n = op n; 0x... hex): default
 * 0x300 = ops 8 and 9; 0 = none (the lifted handlers). PS3_NATIVE_J218_OP<n>=0 one off; PS3_NATIVE_J218_GEN=1 both
 * lifted too. PS3_SPU_NATIVE=0 turns off every SPU native. Diagnostics (any routes the calls through the diag path):
 *   J218OPS_CHECK=<n>   every n-th call runs the native on the real local store, keeps its LS and registers, puts the
 *                       LS and registers back, runs the lifted handler and compares the whole LS and the registers
 *                       that outlive a call (r0, r1, r3, r4, r80..r127)
 *                       ("[j218ops] CHECK: op N: C compared, D differ" every 50 compares). A plain-C op: r0, r1,
 *                       r3's word 0, r80..r127; the SPU frames below r1 skipped; float words within J218OPS_FTOL
 *                       ulps (64) or J218OPS_FABS_NANO x 1e-9 (1000) pass (every 10 compares, with the worst seen)
 *   J218OPS_STATS=<n>   a line per handler every n calls: mean TSC ticks a call of whichever path ran */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <immintrin.h>

#include "spu_context.h"
#include "spu_helpers.h"

#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#endif

#define J218_IMAGE 218
#define NOINL      __attribute__((noinline))

#include "job218_ops_c.h"

void spu_native_dead_ls(uint32_t lo, uint32_t hi);
/* the plain-C ops (job218_ops_c.h) on the real local store: the handler's step in r3, the job state S in r4, the next
 * step back in r3's word 0. The SPU frames below r1 are dead after the handler (declared so to the job replay); the
 * link save slot of the caller's frame is written as the handler's prologue does. */
#define J218_PC_FRAME 0x2000u  /* below the deepest SPU frame chain of a rewritten handler (op 8: 0x3F0 + 0x140 + 0x50) */
static inline int j218_pc_done(spu_context* ctx, uint32_t next)
{
    if (!next) return 0;
    const uint32_t sp = ctx->gpr[1]._u32[0] & (SPU_LS_MASK & ~15u);
    spu_ls_write128(ctx, sp + 16u, ctx->gpr[0]);
    spu_native_dead_ls(sp - J218_PC_FRAME, sp);
    ctx->gpr[3]._u32[0] = next;
    return 1;
}
static NOINL int j218op8_pc(spu_context* ctx)
{
    return j218_pc_done(ctx, j2c_op8(ctx->ls, ctx->gpr[3]._u32[0] & SPU_LS_MASK, ctx->gpr[4]._u32[0] & SPU_LS_MASK));
}
static NOINL int j218op9_pc(spu_context* ctx)   /* r5 = the VM's stream state */
{
    return j218_pc_done(ctx, j2c_op9(ctx->ls, ctx->gpr[3]._u32[0] & SPU_LS_MASK, ctx->gpr[4]._u32[0] & SPU_LS_MASK,
                                     ctx->gpr[5]._u32[0] & SPU_LS_MASK));
}

int spu_native_register(int image_id, uint32_t addr, int (*fn)(spu_context*));
#define LIFTED(a) void jobmod_ab654d30fd90_efe70_spu_func_##a(spu_context* ctx)
LIFTED(0000A420); LIFTED(0000A828); LIFTED(0000BE58); LIFTED(00011330); LIFTED(00004160); LIFTED(0000F328);
LIFTED(0000F758); LIFTED(00007220); LIFTED(0000B258); LIFTED(00006810); LIFTED(0000B2D0); LIFTED(00006CE0);
LIFTED(0000EFD0);
#define LF(a) jobmod_ab654d30fd90_efe70_spu_func_##a

typedef struct {
    uint32_t addr;
    int op;
    int (*nat)(spu_context*);      /* the plain-C rewrite (ops 8, 9), else 0 */
    void (*lifted)(spu_context*);
    int on;
    int (*gen)(spu_context*);      /* 0 (PS3_NATIVE_J218_GEN=1: the lifted handler) */
    int pc;                        /* nat is a plain-C rewrite (job218_ops_c.h): checked within the float tolerance */
    int nochk;                     /* the lifted handler cannot run alone (op 9: its jump table's bi leaves the C
                                    * function for the dispatcher): no per-call check; checked offline instead
                                    * (work/j218py/spuemu/t_dump8.py + the emulator, every call of the 3 sets) */
    volatile long long calls, tsc, chk_n, chk_bad, fw, fulp;
    double fmaxd;
} NF;
static NF s_nf[] = {
    { 0xA420u, 15, 0, LF(0000A420), 0, 0, 0 },
    { 0xA828u, 16, 0, LF(0000A828), 0, 0, 0 },
    { 0xBE58u, 17, 0, LF(0000BE58), 0, 0, 0 },
    { 0x11330u, 8, j218op8_pc, LF(00011330), 1, 0, 1 },
    { 0x4160u, 4, 0, LF(00004160), 0, 0, 0 },
    { 0xF328u, 6, 0, LF(0000F328), 0, 0, 0 },
    { 0xF758u, 7, 0, LF(0000F758), 0, 0, 0 },
    { 0x7220u, 10, 0, LF(00007220), 0, 0, 0 },
    { 0xB258u, 13, 0, LF(0000B258), 0, 0, 0 },
    { 0x6810u, 12, 0, LF(00006810), 0, 0, 0 },
    { 0xB2D0u, 11, 0, LF(0000B2D0), 0, 0, 0 },
    { 0x6CE0u, 9, j218op9_pc, LF(00006CE0), 1, 0, 1, 1 },
    { 0xEFD0u, 14, 0, LF(0000EFD0), 0, 0, 0 },
};
#define NNF ((int)(sizeof s_nf / sizeof s_nf[0]))
#define J218_OPS_DEFAULT 0x300u     /* ops 8, 9: the two with a plain-C rewrite; the other rows run the lifted handler */
static volatile int s_init = -1;             /* -1 not read, 0 all off, 1 on */
static int s_diag, s_check, s_stats, s_ftol;
static double s_fabs;
static SPU_THREAD_LOCAL int t_inlift;        /* the diag path runs the lifted body: decline */
static SPU_THREAD_LOCAL uint8_t* t_ls_nat;
static SPU_THREAD_LOCAL uint8_t* t_ls_in;

static void j218ops_init(void)
{
    static volatile long once;
    if (__atomic_exchange_n(&once, 1, __ATOMIC_ACQ_REL)) { while (__atomic_load_n(&s_init, __ATOMIC_ACQUIRE) < 0) _mm_pause(); return; }
    const char* e = getenv("PS3_NATIVE_J218_OPS");
    /* a mask of op numbers (bit n = op n): unset or 1 = ops 8 and 9 (plain C, within float ulps); 0 = none;
     * 0x... = that mask */
    unsigned mask = J218_OPS_DEFAULT;
    if (e) mask = (e[0] == '0' && (e[1] == 'x' || e[1] == 'X')) ? (unsigned)strtoul(e + 2, 0, 16) : e[0] == '1' && !e[1] ? ~0u
                  : (unsigned)strtoul(e, 0, 0);
    const int all = mask != 0;
    for (int i = 0; i < NNF; i++) {
        char nm[64]; snprintf(nm, sizeof nm, "PS3_NATIVE_J218_OP%d", s_nf[i].op);
        const char* v = getenv(nm);
        s_nf[i].on = ((mask & J218_OPS_DEFAULT) >> s_nf[i].op & 1u) && !(v && v[0] == '0');   /* the others have no native */
    }
    e = getenv("PS3_NATIVE_J218_GEN");
    if (e && e[0] == '1')
        for (int i = 0; i < NNF; i++)
            if (s_nf[i].gen) { s_nf[i].nat = s_nf[i].gen; s_nf[i].gen = 0; s_nf[i].pc = 0; }
            else if (s_nf[i].pc) s_nf[i].on = 0;          /* no generated version: the lifted handler */
    e = getenv("J218OPS_FTOL"); s_ftol = e ? atoi(e) : 64;
    e = getenv("J218OPS_FABS_NANO"); s_fabs = e ? atoi(e) * 1e-9 : 1e-6;   /* in units of 1e-9 (the shim CRT has no atof) */
    e = getenv("J218OPS_CHECK"); s_check = e ? (atoi(e) > 0 ? atoi(e) : 1) : 0;
    e = getenv("J218OPS_STATS"); s_stats = e ? atoi(e) : 0;
    s_diag = s_check || s_stats > 0;
    fprintf(stderr, "[j218ops] natives of the animation job's op handlers (PS3_NATIVE_J218_OPS):");
    for (int i = 0; i < NNF; i++) fprintf(stderr, " %d %s", s_nf[i].op, s_nf[i].on ? "on" : "off");
    fprintf(stderr, "%s\n", s_check ? " (CHECK on)" : "");
    __atomic_store_n(&s_init, all, __ATOMIC_RELEASE);
}

/* a plain-C op's local store against the lifted one's: [dlo, dhi) skipped (the dead SPU frames); a differing word
 * passes when both are floats (exponent 1..254, or a zero) within J218OPS_FTOL ulps (default 64) or J218OPS_FABS_NANO
 * x 1e-9 apart (default 1000 = 1e-6: values near zero, e.g. a quaternion part made by a difference); 1 = something else differs */
static int j218ops_lscmp(const uint8_t* a, const uint8_t* b, uint32_t dlo, uint32_t dhi, NF* f)
{
    if (!memcmp(a, b, SPU_LS_SIZE)) return 0;
    int bad = 0;
    for (uint32_t o = 0; o < SPU_LS_SIZE; o += 4) {
        if (o >= dlo && o < dhi) continue;
        if (!memcmp(a + o, b + o, 4)) continue;
        const uint32_t x = (uint32_t)a[o] << 24 | (uint32_t)a[o + 1] << 16 | (uint32_t)a[o + 2] << 8 | a[o + 3];
        const uint32_t y = (uint32_t)b[o] << 24 | (uint32_t)b[o + 1] << 16 | (uint32_t)b[o + 2] << 8 | b[o + 3];
        const uint32_t ex = (x >> 23) & 255u, ey = (y >> 23) & 255u;
        float fx, fy; memcpy(&fx, &x, 4); memcpy(&fy, &y, 4);
        const double d = fabs((double)fx - (double)fy);
        const long long ix = (x >> 31) ? -(long long)(x & 0x7FFFFFFFu) : (long long)x;
        const long long iy = (y >> 31) ? -(long long)(y & 0x7FFFFFFFu) : (long long)y;
        const long long u = ix > iy ? ix - iy : iy - ix;
        if (!(((x << 1) == 0 || (ex && ex != 255u)) && ((y << 1) == 0 || (ey && ey != 255u))) || (u > s_ftol && d > s_fabs)) {
            if (bad++ < 4 && __atomic_load_n(&f->chk_bad, __ATOMIC_RELAXED) < 8)
                fprintf(stderr, "[j218ops]   op %d: LS 0x%05X plain C %08X (%g), lifted %08X (%g)\n", f->op, o, x, fx, y, fy);
            continue;
        }
        __atomic_add_fetch(&f->fw, 1, __ATOMIC_RELAXED);
        if (d > s_fabs && u > f->fulp) f->fulp = u;
        if (d > f->fmaxd) f->fmaxd = d;
    }
    return bad != 0;
}

static NOINL int j218ops_diag(spu_context* ctx, NF* f)
{
    const long long i = __atomic_fetch_add(&f->calls, 1, __ATOMIC_RELAXED);
    const int chk = s_check && f->on && !f->nochk && i % s_check == 0;
    unsigned long long dt;
    int r = 1;
    if (chk && (t_ls_nat || (t_ls_nat = (uint8_t*)malloc(SPU_LS_SIZE))) && (t_ls_in || (t_ls_in = (uint8_t*)malloc(SPU_LS_SIZE)))) {
        u128 g0[128], gn[128];
        memcpy(g0, ctx->gpr, sizeof g0);
        memcpy(t_ls_in, ctx->ls, SPU_LS_SIZE);
        const int rn = f->nat(ctx);
        memcpy(gn, ctx->gpr, sizeof gn);
        memcpy(t_ls_nat, ctx->ls, SPU_LS_SIZE);
        memcpy(ctx->ls, t_ls_in, SPU_LS_SIZE);
        memcpy(ctx->gpr, g0, sizeof g0);
        t_inlift = 1;
        const unsigned long long t0 = __rdtsc();
        f->lifted(ctx);
        dt = __rdtsc() - t0;
        t_inlift = 0;
        const long long n = __atomic_add_fetch(&f->chk_n, 1, __ATOMIC_RELAXED);
        int rb = -1, lsbad;
        if (f->pc) {
            /* a plain-C rewrite: the caller reads only r3's word 0 (the next step); r1, r80..r127 as they came in;
             * the SPU frames below r1 are dead; the rest of the local store the same within the float tolerance */
            for (int k = 0; k < 128; k++)
                if ((k == 1 || k >= 80) && memcmp(&gn[k], &ctx->gpr[k], 16)) { rb = k; break; }   /* r0: the link, dead */
            if (rb < 0 && gn[3]._u32[0] != ctx->gpr[3]._u32[0]) rb = 3;
            const uint32_t sp = g0[1]._u32[0] & (SPU_LS_MASK & ~15u);
            lsbad = j218ops_lscmp(t_ls_nat, ctx->ls, sp - J218_PC_FRAME, sp, f);
        } else {
            /* r2 and r5..r79 are the ABI's scratch registers: a callee that stays a call leaves its own values in them
             * on the lifted side and the caller's locals here; nothing reads them after the handler returns */
            for (int k = 0; k < 128; k++)
                if ((k < 2 || k == 3 || k == 4 || k >= 80) && memcmp(&gn[k], &ctx->gpr[k], 16)) { rb = k; break; }
            lsbad = memcmp(t_ls_nat, ctx->ls, SPU_LS_SIZE) != 0;
        }
        if (!rn || rb >= 0 || lsbad) {
            uint32_t a = 0, z = SPU_LS_SIZE, nd = 0;
            while (a < SPU_LS_SIZE && t_ls_nat[a] == ctx->ls[a]) a++;
            while (z > a && t_ls_nat[z - 1] == ctx->ls[z - 1]) z--;
            for (uint32_t b = a; b < z; b++) nd += t_ls_nat[b] != ctx->ls[b];
            if (__atomic_add_fetch(&f->chk_bad, 1, __ATOMIC_RELAXED) <= 8)
                fprintf(stderr, "[j218ops] CHECK op %d: call %lld differs: LS %u bytes in 0x%05X..0x%05X (r1 0x%05X), first register r%d "
                        "(native %08X lifted %08X)%s\n", f->op, i, nd, a, z, g0[1]._u32[0], rb, rb >= 0 ? gn[rb]._u32[0] : 0,
                        rb >= 0 ? ctx->gpr[rb]._u32[0] : 0, rn ? "" : " (the native declined)");
        }
        if (n % (f->pc ? 10 : 50) == 0) {
            if (f->pc)
                fprintf(stderr, "[j218ops] CHECK: op %d (plain C): %lld compared, %lld differ; float words not exact %lld, "
                        "largest %lld ulps (past %g apart) / %g apart\n", f->op, n, f->chk_bad, f->fw, f->fulp, s_fabs, f->fmaxd);
            else fprintf(stderr, "[j218ops] CHECK: op %d: %lld compared, %lld differ\n", f->op, n, f->chk_bad);
        }
    } else if (f->on) {
        const unsigned long long t0 = __rdtsc();
        r = f->nat(ctx);
        dt = __rdtsc() - t0;
    } else {
        t_inlift = 1;
        const unsigned long long t0 = __rdtsc();
        f->lifted(ctx);
        dt = __rdtsc() - t0;
        t_inlift = 0;
    }
    __atomic_add_fetch(&f->tsc, (long long)dt, __ATOMIC_RELAXED);
    if (s_stats && (i + 1) % s_stats == 0)
        fprintf(stderr, "[j218ops] op %d: %lld calls, mean %.0f TSC ticks a call (%s)\n", f->op, i + 1, (double)f->tsc / (double)(i + 1),
                s_check && f->on ? "CHECK: the lifted time" : f->on ? "native" : "lifted");
    return r;
}

static inline int j218ops_entry(spu_context* ctx, NF* f)
{
    if (__builtin_expect(s_init < 0, 0)) j218ops_init();
    if (__builtin_expect(t_inlift, 0)) return 0;
    if (__builtin_expect(s_diag, 0)) return j218ops_diag(ctx, f);
    if (!f->on) return 0;
    return f->nat(ctx);
}
#define ENT(k) static int e218op_##k(spu_context* ctx) { return j218ops_entry(ctx, &s_nf[k]); }
ENT(0) ENT(1) ENT(2) ENT(3) ENT(4) ENT(5) ENT(6) ENT(7) ENT(8) ENT(9) ENT(10) ENT(11) ENT(12)
__attribute__((constructor)) static void j218ops_register(void)
{
    static int (*const ent[])(spu_context*) = { e218op_0, e218op_1, e218op_2, e218op_3, e218op_4, e218op_5, e218op_6, e218op_7,
                                                e218op_8, e218op_9, e218op_10, e218op_11, e218op_12 };
    _Static_assert(sizeof ent / sizeof ent[0] == NNF, "one entry per s_nf row");
    for (int i = 0; i < NNF; i++) spu_native_register(J218_IMAGE, s_nf[i].addr, ent[i]);
}
