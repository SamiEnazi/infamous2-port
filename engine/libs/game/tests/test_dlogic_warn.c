/* inf2_dlogic.c's "FIRST OCCURRENCE" lines: once an address, also after 50 loads that put the lists at other addresses (the log
 * is written on the main thread: a line a call is a stall).
 *   clang -std=gnu17 -O1 -msse4.1 -w -I engine/include -Wl,-Xlink=/force:unresolved engine/libs/game/tests/test_dlogic_warn.c -o t.exe -lm && t.exe */
#include <stdio.h>
static int s_lines;
static int count_line(FILE* f, const char* s, ...) { (void)f; (void)s; s_lines++; return 0; }
#define fprintf count_line
#include "../inf2_dlogic.c"
#undef fprintf
uint8_t* vm_base; unsigned char g_ppu_st_pmap[1u << 20]; volatile int g_wws_crit_window;

int main(void)
{
    int first = 0;
    for (uint32_t load = 0; load < 50; load++) {
        for (int frame = 0; frame < 100; frame++) for (uint32_t i = 0; i < 4; i++) first_warn("test", 0x20000000u + load * 0x10000u + i * 0x100u, 0);
        if (!load) first = s_lines;
    }
    const int ok = first == 4 && s_lines <= 65;
    printf("50 loads of 4 addresses, 100 calls each: %d lines (the first load: %d): %s\n", s_lines, first, ok ? "all right" : "FAILED");
    return !ok;
}
