/* S6: an entity's connection codes, 0x4A385C (update_entity_connections), as PC code (group 74 PS3_PC_LINKS).
 * Called per connection list by 0x4A3ABC every frame; per entry (20 bytes) three neighbour ids (u16 at +0xC/+0xE/+0x10)
 * index the frame's id table {id, state} (8 bytes each); a 3-bit code (which neighbours have the given id, masked by
 * their state) picks a value of a fixed table; the entry's byte 3 of the entity's code array (+0xF0) is compared with it,
 * and only a change calls the game's spawn/update 0x4A2EB4. Integer only; the game's order and calls, the array grown
 * by the game's 0x6E160C as before. The check (PS3_PC_S6_CHECK) predicts every entry's code, runs the game's body and
 * checks that no entry without a predicted call changed its byte, and counts what the predicted calls left there. */
#include <stdio.h>
#include <stdlib.h>

#include "physics_s6.h"

namespace game {
namespace {

enum : uint32_t { kGrowCodes = 0x006E160C, kSpawn = 0x004A2EB4 };
static const Addr kCodeTableAt = 0x009AFE38;   /* -> the code table (0x4A385C: [0x9B7CC8 - 0x7E90], 0x9B7CC8 its TOC word [r2 - 0x7958]) */

PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress); }
PC_INLINE uint16_t load16(Addr a) { uint16_t v; memcpy(&v, vm_base + a, 2); return __builtin_bswap16(v); }

/* the value for entry e (Addr of 20 bytes), the ids' table t, the asked id: -1 when the entry is not live */
PC_INLINE int32_t linkCode(Addr e, Addr t, Addr codes, uint32_t id, bool any)
{
    const Addr a = t + 8u * load16(e + 0xC), b = t + 8u * load16(e + 0xE), d = t + 8u * load16(e + 0x10);
    const uint32_t aState = load32(a + 4), bState = load32(b + 4), dState = load32(d + 4);
    uint32_t bits = (load32(d) == id ? 1u : 0u) | (load32(b) == id ? 2u : 0u) | (load32(a) == id ? 4u : 0u);
    if (aState != 1) bits &= ~4u;
    if (bState != 1) bits &= ~2u;
    if (dState != 1) bits &= ~1u;
    if (!(any || (aState == 1 && bState == 1 && dState == 1))) return -1;
    return (int32_t)load32(codes + 0xC + 4u * bits);
}

struct LinkCheck { uint64_t calls, entries, predicted, stored, kept, bad; } s_lc;
}   /* namespace */

void entity_links(ppu_context* c)
{
    const Addr self = argInt(c, 3), list = argInt(c, 4), ids = argInt(c, 5);
    const uint32_t id = argInt(c, 6);
    const int32_t n = (int32_t)load32(list + 4);
    StackFrame f(c, 0xE0 - 0x70);
    c->gpr[3] = self + 0xF0; c->gpr[4] = (uint64_t)(int64_t)n;
    callGame(c, kGrowCodes, 0x004A38D0);
    if (n <= 0) return;
    const Addr t = load32(ids), codes = load32(kCodeTableAt);
    const bool any = id == 1;
    for (int32_t i = 0; i < n; i++) {
        const Addr e = load32(list) + 20u * (uint32_t)i;
        const Addr slot = load32(self + 0xF0) + 4u * (uint32_t)i;
        const int32_t code = linkCode(e, t, codes, id, any);
        c->gpr[3] = self;
        if ((int32_t)(int8_t)load8(slot + 3) == code) continue;
        c->gpr[4] = e; c->gpr[5] = slot; c->gpr[6] = (uint64_t)(int64_t)code;
        callGame(c, kSpawn, 0x004A3A58);
    }
}

void entity_links_check(ppu_context* c, ppu_hook_body body)
{
    const Addr self = argInt(c, 3), list = argInt(c, 4), ids = argInt(c, 5);
    const uint32_t id = argInt(c, 6);
    const int32_t n = (int32_t)load32(list + 4), had = (int32_t)load32(self + 0xF4);
    enum { kMax = 1024 };
    int8_t before[kMax];
    int32_t code[kMax];
    const bool checked = n > 0 && n <= kMax && n <= had;   /* the codes' array already holds n entries: no growth to predict */
    if (checked) {
        const Addr t = load32(ids), codes = load32(kCodeTableAt);
        for (int32_t i = 0; i < n; i++) {
            before[i] = (int8_t)load8(load32(self + 0xF0) + 4u * (uint32_t)i + 3);
            code[i] = linkCode(load32(list) + 20u * (uint32_t)i, t, codes, id, id == 1);
        }
    }
    runBody(c, body);
    s_lc.calls++;
    if (!checked) return;
    s_lc.entries += (uint64_t)n;
    for (int32_t i = 0; i < n; i++) {
        const int8_t after = (int8_t)load8(load32(self + 0xF0) + 4u * (uint32_t)i + 3);
        if ((int32_t)before[i] == code[i]) {             /* no call predicted: the game's byte must not move */
            if (after != before[i] && s_lc.bad++ < 8)
                fprintf(stderr, "[s6-check] links: entity %08X entry %d byte %d -> %d, no call predicted (code %d)\n", self, i, before[i], after, code[i]);
            continue;
        }
        s_lc.predicted++;                                 /* a call predicted: did the game's 0x4A2EB4 store the code? */
        if ((int32_t)after == code[i]) s_lc.stored++;
        else if (after == before[i]) s_lc.kept++;
    }
}

void s6_links_check_report()
{
    if (!s_lc.calls) return;
    fprintf(stderr, "[s6-check] links: %llu calls, %llu entries checked, %llu calls of 0x4A2EB4 predicted (%llu stored the code, %llu left the byte), %llu changed without one\n",
            (unsigned long long)s_lc.calls, (unsigned long long)s_lc.entries, (unsigned long long)s_lc.predicted, (unsigned long long)s_lc.stored, (unsigned long long)s_lc.kept,
            (unsigned long long)s_lc.bad);
}

}   /* namespace game */
