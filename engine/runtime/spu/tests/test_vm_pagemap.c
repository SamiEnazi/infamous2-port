/* spu_vm_pages_committed: only whole 64 KB pages inside the range are marked, at the ends of the space too.
 *   clang -std=gnu17 -O1 engine/runtime/spu/tests/test_vm_pagemap.c -o test_vm_pagemap && ./test_vm_pagemap */
#define PS3_MV_DEF(type, name, dim, init) type name dim init;
#include "../spu_vm_pagemap.c"
#include <stdio.h>
#include <string.h>
static int bit(uint32_t p) { return g_vm_page_bitmap[p >> 3] >> (p & 7u) & 1; }
static uint32_t count(void) { uint32_t n = 0; for (uint32_t p = 0; p < 65536u; p++) n += (uint32_t)bit(p); return n; }
int main(void)
{
    static const struct { uint32_t ea, size, first, n; } t[] = {
        { 0x40500000u, 0x07900000u, 0x4050u, 0x790u },   /* the game's streaming block */
        { 0x40090000u, 0x10000u, 0x4009u, 1u },          /* one page */
        { 0x40098000u, 0x10000u, 0u, 0u },               /* two halves: neither is whole */
        { 0x40098000u, 0x18000u, 0x400Au, 1u },          /* a half and a whole */
        { 0xFFFF0000u, 0x10000u, 0xFFFFu, 1u },          /* the last page */
        { 0xFFFF0000u, 0xFFFFFFFFu, 0xFFFFu, 1u },       /* past the end: no more than the last */
        { 0x00000000u, 0x10000u, 0u, 1u }, { 0x50000000u, 0u, 0u, 0u }, { 0x50000001u, 0xFFFFu, 0u, 0u },
    };
    int bad = 0;
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
        memset(g_vm_page_bitmap, 0, sizeof g_vm_page_bitmap);
        spu_vm_pages_committed(t[i].ea, t[i].size);
        int ok = count() == t[i].n;
        for (uint32_t k = 0; k < t[i].n; k++) ok &= bit(t[i].first + k);
        if (!ok) { printf("case %u: %u pages\n", (unsigned)i, count()); bad = 1; }
    }
    puts(bad ? "FAIL" : "OK"); return bad;
}
