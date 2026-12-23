/* The run times the job pool remembers for a physics body (wws_runner.c, PS3_CRIT_PHYS: the longest 213 job first), over 50 loads
 * with 300 bodies each at other addresses.
 *   clang -std=gnu17 -O1 -msse4.1 -w -I engine/include -I engine -Wl,-Xlink=/force:unresolved engine/libs/spurs/tests/test_phys_cost.c -o t.exe && t.exe
 * (the rest of wws_runner.c calls much of the engine, none of it from here: hence /force) */
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 2
#define constructor unused                          /* its start-up hooks the engine */
#include "../wws_runner.c"
uint8_t* vm_base;
static void w32(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v); memcpy(vm_base + ea, &v, 4); }

int main(void)
{
    enum { DESC = 0x10000, PARAM = 0x20000, LOADS = 50, BODIES = 300 };
    vm_base = (uint8_t*)calloc(1, 0x100000);
    w32(DESC + 132, PARAM); w32(PARAM + 100, 1);
    uint32_t known = 0, asked = 0, last = 0, seed = 1;
    for (uint32_t load = 0; load < LOADS; load++) {
        uint32_t body[BODIES], k = 0;
        for (uint32_t i = 0; i < BODIES; i++) { seed = seed * 1664525u + 1013904223u; body[i] = 0x20000000u + (seed >> 8) * 16u; }
        for (int frame = 0; frame < 3; frame++) for (uint32_t i = 0; i < BODIES; i++) { w32(PARAM + 64, body[i]); phys_cost_note(DESC, 900000u + 2u * i); }
        for (uint32_t i = 0; i < BODIES; i++) { w32(PARAM + 64, body[i]); k += phys_cost(DESC) == ((900000u + 2u * i) | 1u); }
        known += k; asked += BODIES; last = k;
    }
    const int ok = known * 100u >= asked * 95u && last * 100u >= BODIES * 95u;
    printf("50 loads of 300 bodies: %u of %u run times known, in the last load %u of 300: %s\n", known, asked, last, ok ? "all right" : "FAILED");
    return !ok;
}
