/* The rules of inf2_rtl.c without the game: reads lines of hex codes "J|P|O|B code code ..." and writes the joined / plural
 * picked / ordered / plain (B: the way back, through UTF-8) codes back. work/maps/arabic/scripts/test_rtl_c.py feeds it every translated text and compares with rtl.py. */
#define INF2_RTL_TEST 1
#include "../inf2_rtl.c"
int main(void)
{
    static char line[200000]; static uint16_t c[20000], at[20000]; static uint8_t lv[20000];
    while (fgets(line, sizeof line, stdin)) {
        int n = 0;
        for (char* p = strtok(line + 1, " \r\n"); p; p = strtok(NULL, " \r\n")) c[n++] = (uint16_t)strtoul(p, NULL, 16);
        if (line[0] == 'J') n = rtl_join(c, n);
        else if (line[0] == 'P') n = rtl_pick_plural(c, n);
        else if (line[0] == 'B') {                               /* the first code is the size of the buffer */
            static char u[60000]; size_t w = 0, cap = c[0];
            for (int i = 1; i < n; i++) {
                const uint32_t x = c[i];
                if (x < 0x80u) u[w++] = (char)x;
                else if (x < 0x800u) { u[w++] = (char)(0xC0u | x >> 6); u[w++] = (char)(0x80u | (x & 63u)); }
                else { u[w++] = (char)(0xE0u | x >> 12); u[w++] = (char)(0x80u | (x >> 6 & 63u)); u[w++] = (char)(0x80u | (x & 63u)); }
            }
            u[w] = 0; const size_t had = w;
            if (cap <= had) cap = had + 1;                       /* what the caller has always fits its own buffer */
            memset(u + cap, 0x7E, 64);
            inf2_rtl_plain(u, cap);
            for (int i = 0; i < 64; i++) if (u[cap + (size_t)i] != 0x7E) { puts("PAST THE END"); return 1; }
            for (const char* q = u; *q; q++) printf("%x ", (uint8_t)*q);
            puts(""); continue;
        }
        else {
            rtl_levels(c, n, lv); rtl_order(lv, n, at);
            for (int i = 0; i < n; i++) printf("%x ", lv[at[i]] == 1 ? mirror(c[at[i]]) : c[at[i]]);
            puts(""); continue;
        }
        for (int i = 0; i < n; i++) printf("%x ", c[i]);
        puts("");
    }
    return 0;
}
