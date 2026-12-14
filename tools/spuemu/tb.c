#include <stdio.h>
#include <stdlib.h>
#include <x86intrin.h>
#include "spu_trace_c.h"
#include GEN_H
static uint8_t* rd(const char* p) { FILE* f = fopen(p, "rb"); if (!f) return 0; uint8_t* b = malloc(0x40000); fread(b, 1, 0x40000, f); fclose(f); return b; }
int main(int argc, char** argv)
{
    _mm_setcsr((_mm_getcsr() & ~0xE07Fu) | 0xE040u | 0x1F80u);
    static uint8_t* ls[400]; static uint32_t in[400][9][4]; int n;
    for (n = 0; n < 400; n++) {
        char p[512]; snprintf(p, sizeof p, "%s/%d.txt", argv[1], n);
        FILE* f = fopen(p, "r"); if (!f) break;
        unsigned r1, rr; char nm[200], sn[64]; fscanf(f, "%X %X %199s %63s", &r1, &rr, nm, sn);
        for (int i = 0; i < 9; i++) for (int j = 0; j < 4; j++) fscanf(f, "%X", &in[n][i][j]);
        fclose(f); snprintf(p, sizeof p, "%s/%d_in.bin", argv[1], n); ls[n] = rd(p);
    }
    uint8_t* w = malloc(0x40000);
    unsigned long long best[3] = { ~0ull, ~0ull, ~0ull }; long cnt[3] = {0};
    unsigned long long tot[3] = {0};
    for (int k = 0; k < n; k++) {
        unsigned long long b = ~0ull; uint32_t e = 0;
        for (int r = 0; r < 20; r++) { memcpy(w, ls[k], 0x40000); unsigned long long t0 = __rdtsc(); e = GEN_FN(w, (const uint32_t(*)[4])in[k]); unsigned long long d = __rdtsc() - t0; if (d < b) b = d; }
        int c = e == 0 ? 0 : 1; (void)c;
        int cls = 0;
        tot[cls] += b; cnt[cls]++;
    }
    for (int c = 0; c < 3; c++) if (cnt[c]) printf("ret class %d: %ld calls, mean best %llu ticks\n", c, cnt[c], tot[c] / cnt[c]);
    return 0;
}
