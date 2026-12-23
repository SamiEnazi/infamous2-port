/* The effects' and lights' job kicks as PC code, with one flush a batch (effect_kicks.h says what and why).
 *
 * Each function is the game's, word for word: the same ring allocation (0x38ACAC), the same description, the same
 * queue push (0x38B644, the job ring's: S0's), the same stack frame (its padding words are copied into the jobs as
 * the game copies them), and the same result; only the flush may wait for the end of its batch. Not a single
 * float: nothing here can make a NaN. The job ring's own functions stay the game's (game calls); 0x54D598 (the code's
 * size in KB, a read of two words) is done here.
 *
 * The light jobs count themselves into a 16-bit word of their manager (+0x118 / +0x120) that the jobs count down:
 * an lwarx / stwcx pair on the PS3 because the SPUs write that line too. That stays the lift's protocol here
 * (ppu_resv_line_note + ppu_stwcx32, the engine's coherence with the SPU side): the shared runtime's to change. */
#include <stdio.h>
#include <stdlib.h>

#include "effect_kicks.h"
#include "../../engine/libs/game/pc_light_kicks.h"
#include "main3_stats.h"

namespace game {
namespace {

PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress); }
PC_INLINE Addr tocWord(const ppu_context* c, int32_t offset) { return load32((Addr)c->gpr[2] + (uint32_t)offset); }
PC_INLINE uint64_t load64(Addr a) { return (uint64_t)load32(a) << 32 | load32(a + 4); }
PC_INLINE void put(Addr a, uint64_t v) { const uint32_t w[2] = {(uint32_t)(v >> 32), (uint32_t)v}; storeWords(a, w, 2); }
PC_INLINE void store16(Addr a, uint16_t v)
{
    const uint32_t word = load32(a & ~3u), shift = (a & 2) ? 0 : 16;
    if (g_ppu_st_pmap[a >> 12] == 1) {
        const uint16_t b = __builtin_bswap16(v);
        memcpy(vm_base + a, &b, 2);
        __atomic_signal_fence(__ATOMIC_SEQ_CST);
        if (__builtin_expect(__atomic_load_n(&g_ppu_st_pmap[a >> 12], __ATOMIC_RELAXED) != 1, 0)) ppu_store_pm_recheck(a, 2);
        return;
    }
    store32(a & ~3u, (word & ~(0xFFFFu << shift)) | (uint32_t)v << shift);
}

enum : uint32_t {
    kRingAlloc = 0x0038ACAC, kQueuePush = 0x0038B644, kFlush = 0x0038AC78,
    kActorStep = 0x002C0020, kLightRecords = 0x002EE4F0, kLightList = 0x002ECF74,
};

/* ---- the batch: managers whose flush waits for its end (per thread; the walk may run on a render thread) ---- */
static int envInt(const char* name, int fallback) { const char* e = getenv(name); return e && *e ? atoi(e) : fallback; }
static const bool s_batchOn = envInt("PS3_PC_FXKICKS_BATCH", 1) != 0 && envInt("PS3_NATIVE_JOBS", 1) != 0;
struct Batch { int depth, count; Addr manager[8]; };
static __thread Batch t_batch;
static Main3Stat s_statKicks = {"fx/light kicks: jobs built (items), flushes made (game)"};
static Main3Stat s_statBatches = {"fx/light kick batches: flushes left to the end (items), made (game)"};

/* the manager's flush now, or at the end of the batch this thread is in */
static void flushOrDefer(ppu_context* c, Addr manager, uint32_t returnAddress)
{
    Batch& b = t_batch;
    if (b.depth > 0) {
        for (int i = 0; i < b.count; i++)
            if (b.manager[i] == manager) { main3Count(s_statBatches, 1, 0); return; }
        if (b.count < 8) { b.manager[b.count++] = manager; main3Count(s_statBatches, 1, 0); return; }
    }
    c->gpr[3] = manager;
    callGame(c, kFlush, returnAddress);
    main3Count(s_statKicks, 0, 1);
}
/* runs the game's function (r3, f1, v2 and the link register come back as it left them) and then the batch's flushes */
static void batched(ppu_context* c, ppu_hook_body body, uint32_t returnAddress)
{
    Batch& b = t_batch;
    if (!s_batchOn) { runBody(c, body); return; }
    const int outer = b.count;
    b.depth++;
    runBody(c, body);
    b.depth--;
    if (b.depth > 0 || b.count == outer) return;            /* an outer batch flushes them */
    const uint64_t r3 = c->gpr[3], r4 = c->gpr[4], lr = c->lr;
    const double f1 = c->fpr[1];
    const ppu_vr v2 = c->vr[2];
    const uint32_t cr = c->cr;
    for (int i = 0; i < b.count; i++) {
        c->gpr[3] = b.manager[i];
        callGame(c, kFlush, returnAddress);
    }
    main3Count(s_statBatches, 0, (uint64_t)b.count);
    b.count = 0;
    c->gpr[3] = r3; c->gpr[4] = r4; c->lr = lr; c->fpr[1] = f1; c->vr[2] = v2; c->cr = cr;
}
static void actorStepBatch(ppu_context* c, ppu_hook_body body) { batched(c, body, 0x002C04D0); }
static void lightRecordsBatch(ppu_context* c, ppu_hook_body body) { batched(c, body, 0x002EE5A4); }
static void lightListBatch(ppu_context* c, ppu_hook_body body) { batched(c, body, 0x002ED240); }

/* ---- the description's common words ---- */
/* the job's code (a {code, high bits} pair whose first word points at {.., +0x14 text bytes, +0x18 data bytes}):
 * 0x54D598's size in KB, rounded up */
struct Code { uint32_t code, high, kb; };
PC_INLINE Code jobCode(Addr pair)
{
    const uint32_t code = load32(pair), high = load32(pair + 4);
    return Code{code, high, (load32(code + 0x14) + 0x3FFu + load32(code + 0x18)) >> 10};
}
/* where the job's local store parts go: {0x200, size}, then three {where, how} pairs that start past the code */
PC_INLINE uint64_t place(uint32_t kb, uint32_t after, uint64_t low) { return (((uint64_t)(kb + after) << 24) & 0xFFFFFFFFFF000000ull) | low; }
PC_INLINE uint64_t codeWord(const Code& k) { return (uint64_t)k.code | 0x200000000000ull | (((uint64_t)k.high << 46) & 0xFFFFC00000000000ull) | 0x840000000000ull; }

/* lwarx / stwcx + 1 on a 16-bit word, as the lift does it (a word reserved, its half changed, the stack slot +0x70
 * holding the word as the game's frame does) */
static void countUp(ppu_context* c, Addr half, Addr stackWord)
{
    const Addr word = half & ~3u;
    const uint32_t shift = (half & 2) ? 0 : 16;
    for (;;) {
        const uint32_t old = load32(word);
        c->reserve_addr = word; c->reserve_value = old;
        ppu_resv_line_note(word);
        const uint32_t now = (old & ~(0xFFFFu << shift)) | ((((old >> shift) & 0xFFFFu) + 1u) & 0xFFFFu) << shift;
        store32(stackWord, now);
        const int ok = c->reserve_addr == word && ppu_stwcx32(word, old, now);
        c->reserve_addr = 0;
        if (ok) return;
    }
}

/* ---- the check's dry builds: the words a function would write into job J (its input as at the call) ---- */
struct Words { enum { kRoom = 1024 }; uint32_t n; uint32_t at[kRoom]; uint32_t w[kRoom]; };
struct Out {
    Words* dry;                                                  /* the check: words go here, nothing is written */
    void put(Addr a, uint64_t v)
    {
        if (!dry) { game::put(a, v); return; }
        add(a, (uint32_t)(v >> 32)); add(a + 4, (uint32_t)v);
    }
    void put32(Addr a, uint32_t v) { if (!dry) store32(a, v); else add(a, v); }
    void add(Addr a, uint32_t v) { if (dry->n < Words::kRoom) { dry->at[dry->n] = a; dry->w[dry->n++] = v; } }
};

/* ================================================================================================================
 * 0x2C7C8C (r3 -> the token out, r4..r10 and the caller's stack words +0x74 .. +0x9C: 13 inputs a2..a14)
 * An emitter's job 201: a list of {bytes, address} input blocks at J+0x80 (the emitter a2 0x140, its definition a3
 * 0xA0, a4 0x100, the effect a5 0x120; a6 0x2400 when set; a7 twice by a5's byte +0x101 when set; a8 0x100 when
 * set, then a9 / a10 by a3's +0x8C / +0x8E counts when a3 has some; the chain a11 (+0x2C links) 0x30 each; a13 by a5's
 * +0xD0 count; an even count), the code and its parts, a5 / a14 / two padding words at +0x40, queued with 0xD;
 * the manager started; the token to r3.
 * ================================================================================================================ */
static uint32_t fxList(Out& o, Addr list, const uint32_t* a, bool ribbon)
{
    uint32_t n = 0;
    auto entry = [&](uint32_t bytes, uint32_t at) { o.put32(list + 8 * n, bytes); o.put32(list + 8 * n + 4, at); n++; };
    if (!ribbon) {
        entry(0x140, a[2]); entry(0xA0, a[3]); entry(0x100, a[4]); entry(0x120, a[5]);
        if (a[6]) entry(0x2400, a[6]);
        if (a[7]) { const uint32_t b = (uint32_t)load8(a[5] + 0x101) << 6; entry(b, a[7]); entry(b, a[7]); }
        if (a[8]) {
            entry(0x100, a[8]);
            const uint32_t pieces = (uint16_t)(load32(a[3] + 0x8C) >> 16);
            if (pieces) {
                const uint32_t m = (uint16_t)load32(a[3] + 0x8C);
                entry(pieces << 4, a[9]);
                entry(((m << 4) - (m << 2) + 0xFu) & ~0xFu, a[10]);
            }
        }
        for (uint32_t p = a[11]; p; p = load32(p + 0x2C)) entry(0x30, p);
        if (a[13]) entry(load32(a[5] + 0xD0) << 5, a[13]);
    } else {
        /* 0x2D523C: the ribbon a2 0x140, its definition a3 0xA0, a4 0x80, a5 0x130; a4's points (+0x70, +0x74 x 16)
         * when it has some; a6 0x100, then a7 / a8 by a3's counts; the chain a9 (+0xEC links) 0xF0 each; a11 0x20 when
         * a5's byte +0x101; a5's +0x108 by its +0x104 count x 80 */
        entry(0x140, a[2]); entry(0xA0, a[3]); entry(0x80, a[4]); entry(0x130, a[5]);
        const int32_t points = (int32_t)load32(a[4] + 0x74);
        if (points > 0) entry((uint32_t)points << 4, load32(a[4] + 0x70));
        if (a[6]) {
            entry(0x100, a[6]);
            const uint32_t pieces = (uint16_t)(load32(a[3] + 0x8C) >> 16);
            if (pieces) {
                const uint32_t m = (uint16_t)load32(a[3] + 0x8C);
                entry(pieces << 4, a[7]);
                entry(((m << 4) - (m << 2) + 0xFu) & ~0xFu, a[8]);
            }
        }
        for (uint32_t p = a[9]; p; p = load32(p + 0xEC)) entry(0xF0, p);
        if (load8(a[5] + 0x101)) entry(0x20, a[11]);
        if (const uint32_t more = load32(a[5] + 0x108)) {
            const uint32_t k = load32(a[5] + 0x104);
            entry((k << 6) + (k << 4), more);
        }
    }
    if (n & 1) entry(0, 0);
    return n;
}
/* the header both write; padding = the two stack words at +0x70 / +0x78 of the game's frame */
static void fxHeader(Out& o, Addr job, const Code& k, uint32_t n, uint64_t second, uint64_t third, Addr sp, const uint32_t* a, bool ribbon)
{
    o.put(job + 0x00, ((uint64_t)k.kb << 16) | 0x20010000100ull);
    o.put(job + 0x08, place(k.kb, 0x10, second));
    o.put(job + 0x10, third);
    o.put(job + 0x18, codeWord(k));
    o.put(job + 0x30, 0x60000000007ull);
    o.put(job + 0x38, 0xA0000000000ull);
    o.put(job + 0x20, (uint64_t)(job + 0x80) | (((uint64_t)n << 49) & 0xFFFE000000000000ull) | 0xC42000000000ull);
    o.put(job + 0x28, 0x44000000000ull);
    if (!o.dry) { o.put(job + 0x40, load64(sp + 0x70)); o.put(job + 0x48, load64(sp + 0x78)); }
    else {                                                       /* the words it stores there first: a5 (and the emitter's a14) */
        o.put32(job + 0x40, a[5]);                               /* (the ribbon's +0x44, +0x48..: stack words, padding) */
        if (!ribbon) o.put32(job + 0x44, a[14]);
    }
}
struct FxIn { uint32_t a[15]; };
static FxIn fxInputs(const ppu_context* c)
{
    FxIn in;
    const Addr caller = (Addr)c->gpr[1];
    for (int k = 2; k <= 8; k++) in.a[k] = argInt(c, k + 2);
    for (int k = 9; k <= 14; k++) in.a[k] = load32(caller + 0x74 + 8u * (uint32_t)(k - 9));
    in.a[0] = in.a[1] = 0;
    return in;
}
static void fxBuild(ppu_context* c, Out& o, bool ribbon, Addr given)
{
    const FxIn in = fxInputs(c);
    const uint32_t* a = in.a;
    const Addr out = argInt(c, 3);
    const Addr consts = tocWord(c, ribbon ? -0x7B90 : -0x7BA8);
    const Addr manager = load32(load32(consts + (uint32_t)(ribbon ? -0x7FB8 : -0x7FE8)));
    const uint32_t count = ribbon ? a[10] : a[12];
    const uint32_t bytes = ((((count + (ribbon ? 0xBu : 0xCu)) << 3) & ~0xFu) + 0x80u) & ~0xFu;
    StackFrame f(c, (ribbon ? 0x100 : 0x110) - 0x70);
    const Addr sp = (Addr)c->gpr[1];
    Addr job = given;
    if (!o.dry) {
        if (!ribbon) store32(sp + 0x74, a[14]);
        store32(sp + 0x70, a[5]);
        c->gpr[3] = manager; c->gpr[4] = bytes; c->gpr[5] = 0x80;
        callGame(c, kRingAlloc, ribbon ? 0x002D52D4 : 0x002C7D34);
        job = (Addr)c->gpr[3];
    }
    const uint32_t n = fxList(o, job + 0x80, a, ribbon);
    const Code k = jobCode(load32(consts + (uint32_t)(ribbon ? -0x7FF8 : -0x7FFC)));
    if (ribbon) fxHeader(o, job, k, n, 0x220001B0200ull, place(k.kb, 0x46, 0x24000040200ull), sp, a, true);
    else fxHeader(o, job, k, n, 0x22000210200ull, place(k.kb, 0x52, 0x24000100200ull), sp, a, false);
    if (o.dry) return;
    c->gpr[3] = sp + 0x80; c->gpr[4] = manager; c->gpr[5] = ribbon ? 0xE : 0xD; c->gpr[6] = job | 0x0050000100000000ull;
    callGame(c, kQueuePush, ribbon ? 0x002D5570 : 0x002C7FD4);
    const uint32_t token = load32(sp + 0x80);
    flushOrDefer(c, manager, ribbon ? 0x002D5588 : 0x002C7FEC);
    store32(out, token);
    c->gpr[3] = out;
    main3Count(s_statKicks, 1, 0);
}

/* ================================================================================================================
 * The light draw jobs: r3 the source A (and where the token goes), r4 / r5 two blocks, r6 the manager (0x483450,
 * 0x4830CC); r3 the token's place, r4 the manager, r5 the source, r6 / r7 two blocks (0x12026C). A 0xA0-byte job:
 * four input blocks (A or A+0x10 and its two counted arrays, an empty pair), the code and its parts, the manager's
 * 16-bit job count (+0x118 / +0x120, counted up here) at +0x48, and 0x483450 / 0x4830CC copy 16 bytes of their stack
 * (a zero word and padding) to +0x60; queued; 0x483450 also starts the manager.
 * ================================================================================================================ */
enum LightKind { kRecords, kShadow, kShadow2 };
struct LightShape { int32_t toc, codeAt; uint32_t frame, first, sizeA, mulA, mulB, after2; uint64_t low2; uint32_t after3; uint64_t low3; uint32_t after4; uint64_t low4; uint32_t counter, module, push; };
static const LightShape kLight[3] = {
    /* 0x483450 */ {-0x798C, -0x7FFC, 0x100, 0xA0, 0x74, 32, 1, 0x70, 0x240000A0200ull, 0x84, 0x26000180100ull, 0x10, 0x22000300200ull, 0x118, 0x12, 0x70},
    /* 0x4830CC */ {-0x7990, -0x7FFC, 0x100, 0x90, 0x30, 32, 1, 0x70, 0x240000F0200ull, 0x8E, 0x260001C0100ull, 0x10, 0x22000300200ull, 0x120, 0x15, 0x70},
    /* 0x12026C */ {-0x7DC0, -0x7FFC, 0xF0, 0x50, 0x10, 32, 28, 0x56, 0x240000F0200ull, 0x74, 0x260003D0100ull, 0x10, 0x22000230200ull, 0x120, 0x16, 0x60},
};
static const uint32_t kLightReturns[3][4] = {        /* the game's return addresses: alloc, push, flush */
    {0x004834BC, 0x004836D0, 0x004836E8, 0}, {0x00483138, 0x0048334C, 0, 0}, {0x001202D0, 0x001204D4, 0, 0}};

static void lightBuild(ppu_context* c, Out& o, LightKind kind, Addr given)
{
    const LightShape& s = kLight[kind];
    const bool third = kind == kShadow2;
    const Addr token = argInt(c, 3);
    const Addr manager = third ? argInt(c, 4) : argInt(c, 6);
    const Addr source = third ? argInt(c, 5) : argInt(c, 3) + 0x10;
    const uint32_t blockA = third ? argInt(c, 6) : argInt(c, 4), blockB = third ? argInt(c, 7) : argInt(c, 5);
    const Addr consts = tocWord(c, s.toc);
    StackFrame f(c, s.frame - 0x70);
    const Addr sp = (Addr)c->gpr[1];
    Addr job = given;
    if (!o.dry) {
        if (!third) store32(sp + 0x80, 0);
        c->gpr[3] = manager; c->gpr[4] = 0xA0; c->gpr[5] = 0x80;
        callGame(c, kRingAlloc, kLightReturns[kind][0]);
        job = (Addr)c->gpr[3];
    }
    const Addr list = job + 0x80;
    const uint32_t countA = load32(source + s.sizeA), countB = load32(source + s.sizeA + 4);
    o.put32(list + 4, source); o.put32(list, s.first);
    o.put32(list + 12, blockA); o.put32(list + 8, countA * s.mulA);
    o.put32(list + 20, blockB); o.put32(list + 16, (countB * s.mulB + 0xFu) & ~0xFu);
    o.put32(list + 28, 0); o.put32(list + 24, 0);
    const Code k = jobCode(load32(consts + (uint32_t)s.codeAt));
    o.put(job + 0x00, ((uint64_t)k.kb << 16) | 0x20010000100ull);
    o.put(job + 0x08, place(k.kb, s.after4, s.low4));
    o.put(job + 0x10, place(k.kb, s.after2, s.low2));
    o.put(job + 0x18, place(k.kb, s.after3, s.low3));
    o.put(job + 0x20, codeWord(k));
    o.put(job + 0x28, (uint64_t)list | 0x8C42000000000ull);
    o.put(job + 0x30, 0x44000000000ull);
    o.put(job + 0x38, 0x46000000000ull);
    o.put(job + 0x40, 0x6000000000Full);
    const Addr counter = manager + s.counter;
    if (!o.dry) countUp(c, counter, sp + 0x70);
    o.put(job + 0x48, (uint64_t)counter | 0x80000000000ull);
    o.put(job + 0x50, 0xA0000000000ull);
    o.put(job + 0x58, 0);
    if (o.dry) { if (!third) o.put32(job + 0x60, 0); return; }   /* (+0x64..+0x6F: padding off the stack) */
    if (!third) { put(job + 0x60, load64(sp + 0x80)); put(job + 0x68, load64(sp + 0x88)); }
    const Addr at = sp + (third ? 0x80u : 0x90u);
    c->gpr[3] = at; c->gpr[4] = manager; c->gpr[5] = s.module; c->gpr[6] = job | (uint64_t)(s.push << 16 | 1) << 32;
    callGame(c, kQueuePush, kLightReturns[kind][1]);
    const uint64_t pushed = c->gpr[3];
    const uint32_t word = load32(at);
    if (kind == kRecords) {
        flushOrDefer(c, manager, kLightReturns[kind][2]);
        store32(token, word);
        c->gpr[3] = 0;                                           /* (the flush's CELL_OK, as the game leaves it) */
    } else {
        store32(token, word);
        c->gpr[3] = third ? (uint64_t)token : pushed;
    }
    main3Count(s_statKicks, 1, 0);
}

/* ================================================================================================================
 * 0x1205D8 (r3 the token's place, r4 the manager, r5 the light list L, r6 a block): a 0x90-byte job with two input
 * blocks (L 0x60, r6 by L's +0x4C count x 28), the code and its parts, the manager's job count (+0x11C, counted up
 * here) at +0x38; queued with 0x14; the manager started (in a batch: at its end). 9 a frame from 0x2ECF74.
 * ================================================================================================================ */
static void lightListBuild(ppu_context* c, Out& o, Addr given)
{
    const Addr token = argInt(c, 3), manager = argInt(c, 4), source = argInt(c, 5), block = argInt(c, 6);
    const Addr consts = tocWord(c, -0x7DBC);
    StackFrame f(c, 0xE0 - 0x70);
    const Addr sp = (Addr)c->gpr[1];
    Addr job = given;
    if (!o.dry) {
        c->gpr[3] = manager; c->gpr[4] = 0x90; c->gpr[5] = 0x80;
        callGame(c, kRingAlloc, 0x00120634);
        job = (Addr)c->gpr[3];
    }
    const Addr list = job + 0x80;
    o.put32(list + 4, source); o.put32(list, 0x60);
    o.put32(list + 12, block); o.put32(list + 8, (load32(source + 0x4C) * 28u + 0xFu) & ~0xFu);
    const Code k = jobCode(load32(consts - 0x7FFCu));
    o.put(job + 0x00, ((uint64_t)k.kb << 16) | 0x20010000100ull);
    o.put(job + 0x08, place(k.kb, 0x10, 0x22000130100ull));
    o.put(job + 0x10, place(k.kb, 0x23, 0x24000460100ull));
    o.put(job + 0x18, codeWord(k));
    o.put(job + 0x20, (uint64_t)list | 0x4C42000000000ull);
    o.put(job + 0x28, 0x44000000000ull);
    o.put(job + 0x30, 0x60000000007ull);
    const Addr counter = manager + 0x11C;
    if (!o.dry) countUp(c, counter, sp + 0x70);
    o.put(job + 0x48, 0);
    o.put(job + 0x38, (uint64_t)counter | 0x80000000000ull);
    o.put(job + 0x40, 0xA0000000000ull);
    if (o.dry) return;
    c->gpr[3] = sp + 0x80; c->gpr[4] = manager; c->gpr[5] = 0x14; c->gpr[6] = job | 0x0050000100000000ull;
    callGame(c, kQueuePush, 0x001207E0);
    const uint32_t word = load32(sp + 0x80);
    flushOrDefer(c, manager, 0x001207F8);
    store32(token, word);
    c->gpr[3] = token;
    main3Count(s_statKicks, 1, 0);
}

/* ---- the check ---- */
struct KickCheck { uint64_t calls, words, wrong, skipped, shown; };
static KickCheck s_check[6];
static const char* const kKickName[6] = {"fx_emitter_kick", "fx_ribbon_kick", "light_job_records", "light_job_shadow", "light_job_shadow2", "light_job_list"};

}   /* namespace */

void fx_emitter_kick(ppu_context* c)  { const uint64_t lr = c->lr; Out o{0}; fxBuild(c, o, false, 0); c->lr = lr; }
void fx_ribbon_kick(ppu_context* c)   { const uint64_t lr = c->lr; Out o{0}; fxBuild(c, o, true, 0); c->lr = lr; }
void light_job_records(ppu_context* c)
{
    if (!pc_light_gather_wanted(argInt(c, 3) + 0x10, argInt(c, 4), argInt(c, 5))) { c->gpr[3] = 0; return; }   /* it would find nothing: no job */
    const uint64_t lr = c->lr; Out o{0}; lightBuild(c, o, kRecords, 0); c->lr = lr;
}
void light_job_shadow(ppu_context* c)  { const uint64_t lr = c->lr; Out o{0}; lightBuild(c, o, kShadow, 0); c->lr = lr; }
void light_job_shadow2(ppu_context* c) { const uint64_t lr = c->lr; Out o{0}; lightBuild(c, o, kShadow2, 0); c->lr = lr; }
void light_job_list(ppu_context* c)    { const uint64_t lr = c->lr; Out o{0}; lightListBuild(c, o, 0); c->lr = lr; }

/* The PC version builds its words BEFORE the game's call, from the input as it is then (memory, registers, stack), at
 * two made-up job addresses: a word that moves with the job's address by the same amount holds the address (the list
 * pointers), any other word is the job's own. Then the game's version runs (its job goes; its flush may start the job
 * at once, which then changes its emitter: so the words are not rebuilt afterwards). Where it put the job comes from
 * the ring's head after the call (the allocation is the last one of the ring in it: head - bytes, within the lap of
 * the origin); the words are compared there. */
static void dryBuild(int which, ppu_context* c, const ppu_context& entry, Words& w, Addr job)
{
    w.n = 0;
    Out o{&w};                                                   /* (on the real context, put back after: game_memory.h, "check passes") */
    if (which <= 1) fxBuild(c, o, which == 1, job);
    else if (which == 5) lightListBuild(c, o, job);
    else lightBuild(c, o, which == 2 ? kRecords : which == 3 ? kShadow : kShadow2, job);
    *c = entry;
}
static void kickCheck(int which, ppu_context* c, ppu_hook_body body)
{
    KickCheck& k = s_check[which];
    const ppu_context entry = *c;
    static Words dry[2];
    const Addr kShift = 0x10000000u;
    dryBuild(which, c, entry, dry[0], 0);
    dryBuild(which, c, entry, dry[1], kShift);
    /* the manager and the job's size, as the function will have them */
    Addr manager; uint32_t bytes;
    {
        const FxIn in = fxInputs(&entry);
        if (which <= 1) {
            const Addr consts = tocWord(&entry, which ? -0x7B90 : -0x7BA8);
            manager = load32(load32(consts + (uint32_t)(which ? -0x7FB8 : -0x7FE8)));
            bytes = (((((which ? in.a[10] : in.a[12]) + (which ? 0xBu : 0xCu)) << 3) & ~0xFu) + 0x80u) & ~0xFu;
        } else {
            manager = which >= 4 ? argInt(&entry, 4) : argInt(&entry, 6);
            bytes = which == 5 ? 0x90 : 0xA0;
        }
    }
    runBody(c, body);
    const uint32_t base = load32(manager + 0xE4), size = load32(manager + 0xE8), head = load32(manager + 0xEC), origin = load32(manager + 0xF4);
    k.calls++;
    if (!size || head - bytes - origin >= size || dry[0].n != dry[1].n) { k.skipped++; return; }
    const Addr job = base + (head - bytes - origin) % size;
    const Words& w = dry[0];
    k.words += w.n;
    uint32_t bad = w.n, want = 0;
    for (uint32_t i = 0; i < w.n && bad == w.n; i++) {
        const uint32_t off = w.at[i];
        if (dry[1].at[i] != off + kShift) { bad = i; break; }
        want = dry[1].w[i] - w.w[i] == kShift ? w.w[i] + job : w.w[i];
        if (load32(job + off) != want) bad = i;
    }
    if (bad != w.n || w.n == Words::kRoom) {
        k.wrong++;
        if (k.shown++ < 8)
            fprintf(stderr, "[main1-check] %s(%08X) from %08X: job %08X word +%X game %08X pc %08X (%u words)\n", kKickName[which], argInt(&entry, 3), (uint32_t)entry.lr,
                    job, bad < w.n ? w.at[bad] : 0, bad < w.n ? load32(job + w.at[bad]) : 0, bad < w.n ? want : 0, w.n);
    }
}

void fx_emitter_kick_check(ppu_context* c, ppu_hook_body body)   { kickCheck(0, c, body); }
void fx_ribbon_kick_check(ppu_context* c, ppu_hook_body body)    { kickCheck(1, c, body); }
void light_job_records_check(ppu_context* c, ppu_hook_body body) { kickCheck(2, c, body); }
void light_job_shadow_check(ppu_context* c, ppu_hook_body body)  { kickCheck(3, c, body); }
void light_job_shadow2_check(ppu_context* c, ppu_hook_body body) { kickCheck(4, c, body); }
void light_job_list_check(ppu_context* c, ppu_hook_body body)    { kickCheck(5, c, body); }

void fx_kicks_check_report()
{
    for (int i = 0; i < 6; i++)
        if (s_check[i].calls)
            fprintf(stderr, "[main1-check] %s: %llu calls, %llu words compared, %llu not the same, %llu not found in the ring\n", kKickName[i],
                    (unsigned long long)s_check[i].calls, (unsigned long long)s_check[i].words, (unsigned long long)s_check[i].wrong, (unsigned long long)s_check[i].skipped);
}

void fx_kicks_install(bool check, bool on)
{
    if (check || !on) return;                                    /* (the check runs the game's kicks, which flush themselves) */
    if (!s_batchOn) { fprintf(stderr, "[fxkicks] one flush a job (PS3_PC_FXKICKS_BATCH=0 or the PS3's SPURS)\n"); return; }
    ppu_hook_set(kActorStep, actorStepBatch);
    ppu_hook_set(kLightRecords, lightRecordsBatch);
    ppu_hook_set(kLightList, lightListBatch);
    fprintf(stderr, "[fxkicks] the effects' and lights' job kicks as PC code; one flush a manager for each actor step, light record and light list batch\n");
}

}   /* namespace game */
