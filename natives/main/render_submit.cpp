/* The view submission's own steps as PC code (native/main4, 2026-12-21; work/maps/render-submit-pc.md).
 *
 * 0x2FE058 (the function map's "gcm_flush_deferred_commands"), once per render group a frame (~470):
 *   1. the pass parts queued since the last call (list +0x10 .. +0x14): for each, ONE word at the GCM write head (the
 *      context at [G+0x634]; the context's callback 0x536634 when it is full), its address into the part's record
 *      (+0x38: 0xCD5EC, where 0xCDE2C later writes the CALL to the job's commands), the job manager's output order
 *      (0x351708: order[slot] = seq++), the word = 0; with the group's byte +0x15 also a stencil function reset
 *      (0x549360: a [gfx] hook, an op) and byte [B+0x3C90] = 0. Then the queue is emptied.
 *   2. the deferred nodes (list +8): a node whose +0x14 is 0 is freed (0xCE0A8), the others drawn (the group's
 *      virtual +0x20 (group, node's +0, node)) and their array reset (0x65EED4, +0x70 = +0x10, +0x60 = 0). The walk
 *      keeps the game's iterator (on the stack, pushed on the iterator list the unlink fixes) because the frees and the
 *      draws may unlink nodes.
 *   0xCD5EC and 0x351708 (19 and 12 instructions, ~515 calls a frame) are done inline.
 * 0x4661EC (the function map's "entity_render_children"; main1's read-ahead row until now), ~40 a frame: with the
 *   view's bit +0x288 and the entity's vt+0x140, each geometry part (+0x128: +0x30 -> count, +0x54 16-byte parts)
 *   without flag bit 3 whose fade 0x465404(entity, part +0xA - 1) is not below K goes to 0x183ABC(geometry, part, view, 0);
 *   then each child (+0x110, next +0x20) of type 0xE7..0xEB (vt+0x10 -> +4) with vt+0x80 true and fade(+0x60) not below
 *   K draws itself (vt+0x84(child, view)). K = [[TOC-0x79C8]-0x7F14].
 * Switch: PS3_PC_SUBMIT (main_thread.cpp group 18). Checks (PS3_PC_MAIN1_CHECK=1): see the check functions below.
 * Also here: PS3_PC_SUBMIT_OPS / PS3_PC_SUBMIT_CHECK of gfx_ops.h. */
#include <stdio.h>
#include <stdlib.h>

#include "game_functions.h"
#include "gfx_ops.h"
#include "draw_dispatch.h"
#include "nan_check.h"

namespace game {

/* ---- PS3_PC_SUBMIT_OPS (gfx_ops.h) ---- */
static int envInt(const char* name, int dflt) { const char* e = getenv(name); return e && *e ? atoi(e) : dflt; }
int g_submitOps = envInt("PS3_PC_SUBMIT_OPS", 1);   /* on 2026-12-21: 0 of 310M (method, value) pairs differ from the PS3 words, NaN 0, pictures = off */
int g_submitCheck = envInt("PS3_PC_SUBMIT_CHECK", 0);

static uint64_t s_ckCalls, s_ckPairs, s_ckBad, s_ckShown, s_ckNext;
/* the ops as the (method, value) pairs the walker would apply: REGS as they are, CONST as 0x1EFC = slot, 0x1F00.. rows */
static uint32_t opPairs(const uint32_t* o, uint32_t n, uint32_t* out, uint32_t cap)
{
    uint32_t k = 0, i = 0;
    while (i < n) {
        const uint32_t op = o[i] >> 24, len = o[i] & 0xFFFFFFu;
        if (i + 1 + len > n) return ~0u;
        if (op == PCR_OP_REGS) {
            for (uint32_t p = 0; p < o[i + 1] && k + 2 <= cap; p++) { out[k++] = o[i + 2 + 2 * p]; out[k++] = o[i + 3 + 2 * p]; }
        } else if (op == PCR_OP_CONST) {
            if (k + 2 > cap) return ~0u;
            out[k++] = 0x1EFCu; out[k++] = o[i + 1];
            for (uint32_t w = 0; w < 4 * o[i + 2] && k + 2 <= cap; w++) { out[k++] = 0x1F00u + 4u * (w & 31u); out[k++] = o[i + 3 + w]; }
        } else return ~0u;
        i += 1 + len;
    }
    return k;
}
/* PS3 command words (host order) as (method, value) pairs: incrementing methods only (what these writers make) */
static uint32_t wordPairs(const uint32_t* p, uint32_t n, uint32_t* out, uint32_t cap)
{
    uint32_t k = 0, i = 0;
    while (i < n) {
        const uint32_t h = p[i], cnt = (h >> 18) & 0x7FFu, m = h & 0x1FFCu;
        if ((h & 0xE0030003u) || i + 1 + cnt > n) return ~0u;
        for (uint32_t w = 0; w < cnt && k + 2 <= cap; w++) {
            uint32_t mm = m + 4u * w;
            if (mm >= 0x1F00u && mm < 0x1F80u) mm = 0x1F00u + ((mm - 0x1F00u) & 0x7Cu);
            out[k++] = mm; out[k++] = p[i + 1 + w];
        }
        i += 1 + cnt;
    }
    return k;
}
void submitCheckOps(const uint32_t* ops, uint32_t nops, const uint32_t* ps3, uint32_t nps3)
{
    s_ckCalls++;
    uint32_t a[80], b[80];
    const uint32_t na = opPairs(ops, nops, a, 80), nb = wordPairs(ps3, nps3, b, 80);
    s_ckPairs += nb / 2;
    if (na != nb || na == ~0u || memcmp(a, b, 4u * na)) {
        s_ckBad++;
        if (s_ckShown++ < 8) fprintf(stderr, "[submit] ops and PS3 words differ: %u pairs vs %u (first op %08X, first word %08X)\n", na, nb, ops[0], ps3[0]);
    }
    const uint64_t now = __rdtsc();
    if (now > s_ckNext) {
        if (s_ckNext) fprintf(stderr, "[submit] check (PS3_PC_SUBMIT_CHECK): %llu hand-overs compared with their PS3 words, %llu (method, value) pairs, %llu differ\n",
                              (unsigned long long)s_ckCalls, (unsigned long long)s_ckPairs, (unsigned long long)s_ckBad);
        s_ckNext = now + 35000000000ull;
    }
}

/* ---- where the game keeps things (v1.04 EBOOT) ---- */
static const Addr kToc = 0x009DB730;
PC_INLINE uint32_t load16(Addr a) { uint16_t v; memcpy(&v, vm_base + a, 2); return __builtin_bswap16(v); }
PC_INLINE Addr tocWord(int32_t off) { return load32(kToc + (uint32_t)off); }
PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { call(c, Method{code, (uint32_t)kToc}, returnAddress); }

/* ================================================================================================================
 * 0x2FE058 */
struct Flush {
    Addr base;              /* [TOC-0x7B3C]: the globals this function reads */
    Addr list, passes, ctxs, mgr;
};
PC_INLINE Flush flushOf()
{
    Flush f;
    f.base = tocWord(-0x7B3C);
    f.list = load32(load32(f.base - 0x7F70));
    f.passes = load32(load32(f.base - 0x7F48)) + 0x380;
    f.ctxs = load32(f.base - 0x7F10);
    f.mgr = load32(tocWord(-0x7E58) - 0x7FD0);
    return f;
}
static uint64_t s_holes, s_nodesDrawn, s_nodesFreed, s_flushCalls;

static void flushParts(ppu_context* c, const Flush& f, Addr self)
{
    c->gpr[3] = self;
    if (groupOn(kFpConstGroup)) fpBindProgram(c, self, 0x002FE1F0);   /* (native/sys1) 0x2FD088 as PC code, no call layer */
    else callGame(c, 0x002FD088, 0x002FE1F0);
    int32_t i = (int32_t)load32(f.list + 0x10);
    if (!((int32_t)load32(f.list + 0x14) > i)) { store32(f.list + 0x14, 0); store32(f.list + 0x10, 0); return; }
    const Addr curCtx = load32(f.base - 0x7FC0), flags = load32(f.base - 0x7FE8);
    do {
        Addr cur = load32(f.ctxs + 0x63C);
        if (cur + 4u > load32(f.ctxs + 0x638)) {        /* full: the context's callback (its answer is not looked at, as there) */
            c->gpr[3] = f.ctxs + 0x634; c->gpr[4] = 1; c->gpr[5] = cur;
            callGame(c, 0x00536634, 0x002FE288);
            cur = load32(f.ctxs + 0x63C);
        }
        const Addr rec = load32(f.passes + 0x400) + ((uint32_t)i << 6);   /* 0xCD5EC */
        store32(rec + 0x38, cur);
        const uint32_t seq = load32(f.mgr + 0x98);       /* 0x351708 */
        store32(load32(f.mgr + 0x80) + (load32(rec + 8) << 2), seq);
        store32(f.mgr + 0x94, 0xFFFFFFFFu);
        store32(f.mgr + 0x98, seq + 1);
        store32(f.mgr + 0x90, 0xFFFFFFFFu);
        i++;
        const Addr hole = load32(f.ctxs + 0x63C);
        store32(f.ctxs + 0x63C, hole + 4);
        store32(hole, 0);
        s_holes++;
        if (load8(self + 0x15)) {
            c->gpr[3] = load32(curCtx); c->gpr[4] = 0x207; c->gpr[5] = 0; c->gpr[6] = 0xFF;
            callGame(c, 0x00549360, 0x002FE29C);
            store8(flags + 0x3C90, 0);
        }
    } while ((int32_t)load32(f.list + 0x14) > i);
    store32(f.list + 0x14, 0);
    store32(f.list + 0x10, 0);
}
static void walkNodes(ppu_context* c, const Flush& f, Addr self, Addr it)
{
    const Addr iters = load32(f.base - 0x7FE4), current = load32(f.base - 0x7F6C);
    store32(it, f.list + 8);                             /* the iterator, pushed on the list the unlink fixes */
    store32(it + 4, load32(iters));
    store32(iters, it);
    const Method draw = method(self, 0x20);
    for (;;) {
        const Addr node = load32(load32(it));
        if (!node) break;
        store32(it, node + 8);
        c->gpr[4] = f.list; c->gpr[5] = node;
        if (!load32(node + 0x14)) {
            c->gpr[3] = f.passes;
            callGame(c, 0x000CE0A8, 0x002FE12C);
            s_nodesFreed++;
            continue;
        }
        store32(current, node);
        c->gpr[3] = self; c->gpr[4] = load32(node);
        call(c, draw, 0x002FE1CC);
        c->gpr[3] = node + 0x10;
        callGame(c, 0x0065EED4, 0x002FE1D8);
        store32(node + 0x70, node + 0x10);
        store32(node + 0x60, 0);
        s_nodesDrawn++;
    }
    c->gpr[3] = it; c->gpr[4] = f.list; c->gpr[5] = 0;
    callGame(c, 0x0065F0A8, 0x002FE164);
}
static void countsLine()
{
    static uint64_t next;
    const uint64_t now = __rdtsc();
    if (now < next) return;
    if (next) render_submit_check_report();
    next = now + 35000000000ull;
}
void deferred_flush(ppu_context* c)
{
    countsLine();
    const uint64_t lr = c->lr;
    const Addr self = argInt(c, 3);
    const Flush f = flushOf();
    StackFrame frame(c, 0xE0 - 0x70);
    s_flushCalls++;
    if ((int32_t)load32(f.list + 0x14) > (int32_t)load32(f.list + 0x10)) flushParts(c, f, self);
    walkNodes(c, f, self, frame.room());
    c->lr = lr;
}

/* The check (PS3_PC_MAIN1_CHECK=1): the game's own version runs; before it, what step 1 will do is foreseen (holes at
 * the write head one after another, each record's +0x38, the job manager's order words and sequence) when nothing else
 * can write between the holes (no stencil reset, no callback); after it, compared. Step 2 is counted (nodes). */
static uint64_t s_fCalls, s_fChecked, s_fHoles, s_fBad, s_fShown;
void deferred_flush_check(ppu_context* c, ppu_hook_body body)
{
    s_fCalls++;
    const Addr self = argInt(c, 3);
    const Flush f = flushOf();
    const int32_t lo = (int32_t)load32(f.list + 0x10), hi = (int32_t)load32(f.list + 0x14);
    const Addr cur0 = load32(f.ctxs + 0x63C);
    const uint32_t n = hi > lo ? (uint32_t)(hi - lo) : 0, seq0 = load32(f.mgr + 0x98);
    const bool foresee = n && n <= 256 && !load8(self + 0x15) && cur0 + 4 * n <= load32(f.ctxs + 0x638);
    runBody(c, body);
    if (!foresee) return;
    s_fChecked++; s_fHoles += n;
    const Addr records = load32(f.passes + 0x400), order = load32(f.mgr + 0x80);
    const char* what = 0;
    if (load32(f.mgr + 0x98) != seq0 + n) what = "sequence";
    else if (load32(f.list + 0x10) || load32(f.list + 0x14)) what = "queue not emptied";
    for (uint32_t k = 0; !what && k < n; k++) {
        const Addr rec = records + ((uint32_t)(lo + (int32_t)k) << 6);
        if (load32(rec + 0x38) != cur0 + 4 * k) what = "a record's hole address";
        else if (load32(order + (load32(rec + 8) << 2)) != seq0 + k) what = "an order word";
        else if (load32(f.ctxs + 0x63C) < cur0 + 4 * n) what = "write head";
    }
    if (what) { s_fBad++; if (s_fShown++ < 8) fprintf(stderr, "[main1-check] deferred_flush(%08X): %s differs (%u parts from %d)\n", self, what, n, lo); }
}

/* ================================================================================================================
 * 0x4661EC */
static uint64_t s_childCalls, s_partsSent, s_childrenDrawn;
PC_INLINE double fadeOf(ppu_context* c, Addr self, int32_t index, uint32_t returnAddress)
{
    c->gpr[3] = self; c->gpr[4] = (uint64_t)(int64_t)index;
    callGame(c, 0x00465404, returnAddress);
    return c->fpr[1];
}
/* sends: 0 = dry (parts only noted in `parts`, children counted, no draws), 1 = for real */
static uint32_t drawChildren(ppu_context* c, Addr self, Addr view, bool sends, Addr* parts, uint32_t cap, uint32_t* children)
{
    uint32_t np = 0;
    if (children) *children = 0;
    if (!(load32(view + 0x288) & 1)) return 0;
    c->gpr[3] = self;
    call(c, method(self, 0x140), 0x00466294);
    if (!(uint8_t)c->gpr[3]) return 0;
    const double k = (double)loadFloat(tocWord(-0x79C8) - 0x7F14);
    const int32_t count = (int32_t)load32(load32(load32(self + 0x128) + 0x30) + 4);
    for (int32_t i = 0; i < count; i++) {
        const Addr part = load32(load32(self + 0x128) + 0x54) + ((uint32_t)i << 4);
        if (load8(part) & 8) continue;
        const double fade = fadeOf(c, self, (int32_t)load16(part + 0xA) - 1, 0x0046630C);
        if (fade < k) continue;                           /* (fcmpu + blt: a NaN fade goes on, as there) */
        if (!sends) { if (np < cap) parts[np] = part; np++; continue; }
        c->gpr[3] = load32(self + 0x128); c->gpr[4] = part; c->gpr[5] = view; c->gpr[6] = 0;
        callGame(c, 0x00183ABC, 0x0046632C);
        np++;
    }
    for (Addr link = self + 0x110;;) {
        const Addr child = load32(link);
        if (!child) break;
        link = child + 0x20;
        c->gpr[3] = child;
        call(c, method(child, 0x10), 0x00466374);
        const int32_t type = (int32_t)load32((Addr)c->gpr[3] + 4);
        if (type <= 0xE6 || type > 0xEB) continue;
        c->gpr[3] = child;
        call(c, method(child, 0x80), 0x004663B0);
        if (!(uint8_t)c->gpr[3]) continue;
        if (fadeOf(c, self, (int32_t)load32(child + 0x60), 0x004663D0) < k) continue;
        if (children) (*children)++;
        if (!sends) continue;
        c->gpr[3] = child; c->gpr[4] = view;
        call(c, method(child, 0x84), 0x004663FC);
    }
    return np;
}
void entity_draw_children(ppu_context* c)
{
    const uint64_t lr = c->lr;
    const Addr self = argInt(c, 3), view = argInt(c, 4);
    StackFrame frame(c, 0xC0 - 0x70);
    uint32_t children = 0;
    s_childCalls++;
    s_partsSent += drawChildren(c, self, view, true, 0, 0, &children);
    s_childrenDrawn += children;
    c->lr = lr;
}

/* The check: the PC version dry (the parts it would send, the children it would draw: it calls only the entity's and
 * the children's queries and the fade, which change nothing), then the game's own version with 0x183ABC's hook slot
 * noting the parts it gets; compared in order. */
static uint64_t s_cCalls, s_cParts, s_cBad, s_cShown;
static Addr s_seen[256];
static uint32_t s_seenN;
static ppu_hook_fn s_dispatchBefore;
static void noteDispatch(ppu_context* c, ppu_hook_body body)
{
    if (s_seenN < 256) s_seen[s_seenN] = argInt(c, 4);
    s_seenN++;
    if (s_dispatchBefore) s_dispatchBefore(c, body); else runBody(c, body);
}
void entity_draw_children_check(ppu_context* c, ppu_hook_body body)
{
    s_cCalls++;
    const ppu_context entry = *c;
    Addr parts[256];
    uint32_t np;
    {
        StackFrame frame(c, 0xC0 - 0x70);
        np = drawChildren(c, argInt(&entry, 3), argInt(&entry, 4), false, parts, 256, 0);
    }
    *c = entry;                                                  /* (on c, not a copy: game_memory.h, "check passes") */
    s_seenN = 0;
    s_dispatchBefore = ppu_hook_get(0x00183ABC);
    const bool watched = ppu_hook_set(0x00183ABC, noteDispatch) != 0;
    runBody(c, body);
    if (watched) ppu_hook_set(0x00183ABC, s_dispatchBefore);
    if (!watched) return;
    s_cParts += np;
    bool bad = s_seenN != np;
    for (uint32_t i = 0; !bad && i < np && i < 256; i++) bad = s_seen[i] != parts[i];
    if (bad) { s_cBad++; if (s_cShown++ < 8) fprintf(stderr, "[main1-check] entity_draw_children(%08X): parts differ (game %u, pc %u)\n", argInt(&entry, 3), s_seenN, np); }
}

void render_submit_check_report()
{
    if (s_fCalls) fprintf(stderr, "[main1-check] deferred_flush: %llu calls, %llu foreseen with %llu holes, %llu not the same\n",
                          (unsigned long long)s_fCalls, (unsigned long long)s_fChecked, (unsigned long long)s_fHoles, (unsigned long long)s_fBad);
    if (s_cCalls) fprintf(stderr, "[main1-check] entity_draw_children: %llu calls, %llu parts compared, %llu not the same\n",
                          (unsigned long long)s_cCalls, (unsigned long long)s_cParts, (unsigned long long)s_cBad);
    if (s_flushCalls || s_childCalls)
        fprintf(stderr, "[submit] PC code: deferred_flush %llu calls (%llu holes, %llu nodes drawn, %llu freed); entity_draw_children %llu calls (%llu parts, %llu children)\n",
                (unsigned long long)s_flushCalls, (unsigned long long)s_holes, (unsigned long long)s_nodesDrawn, (unsigned long long)s_nodesFreed,
                (unsigned long long)s_childCalls, (unsigned long long)s_partsSent, (unsigned long long)s_childrenDrawn);
}

}   /* namespace game */
