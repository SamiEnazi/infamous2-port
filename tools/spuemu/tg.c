#include <stdio.h>
#include <stdlib.h>
#include "spu_trace_c.h"
#include GEN_H
static uint8_t* rd(const char* p) { FILE* f = fopen(p, "rb"); if (!f) return 0; uint8_t* b = malloc(0x40000); fread(b, 1, 0x40000, f); fclose(f); return b; }
int main(int argc, char** argv)
{
    _mm_setcsr((_mm_getcsr() & ~0xE07Fu) | 0xE040u | 0x1F80u);   /* the SPU threads' MXCSR: RZ, FTZ, DAZ */
    int ok = 0, dec = 0, badn = 0, exact = 0; long long gmu = 0;
    for (int n = 0; n < 100000; n++) {
        char p[512]; snprintf(p, sizeof p, "%s/%d.txt", argv[1], n);
        FILE* f = fopen(p, "r"); if (!f) break;
        unsigned r1, rr; char nm[200]; uint32_t in[9][4];
        { char sn[64]; fscanf(f, "%X %X %199s %63s", &r1, &rr, nm, sn); }
        for (int i = 0; i < 9; i++) for (int j = 0; j < 4; j++) fscanf(f, "%X", &in[i][j]);
        fclose(f);
        snprintf(p, sizeof p, "%s/%d_in.bin", argv[1], n); uint8_t* a = rd(p);
        snprintf(p, sizeof p, "%s/%d_out.bin", argv[1], n); uint8_t* b = rd(p);
        uint32_t e = GEN_FN(a, (const uint32_t(*)[4])in);
        if (G_DECLINED(e)) { dec++; if (argc > 2) printf("decline at %X (call %d)\n", e & 0x3FFFF, n); free(a); free(b); continue; }
        int bad = (e != rr), nd = 0; long long mu = 0;
        for (uint32_t o = 0; o < 0x40000; o += 4) {
            if (o >= r1 - 0x4000 && o < r1 + 32) continue;
            if (!memcmp(a + o, b + o, 4)) continue;
            nd++;
            uint32_t x = (uint32_t)a[o] << 24 | a[o + 1] << 16 | a[o + 2] << 8 | a[o + 3];
            uint32_t y = (uint32_t)b[o] << 24 | b[o + 1] << 16 | b[o + 2] << 8 | b[o + 3];
            float fx = g_F(x), fy = g_F(y);
            long long ix = (x >> 31) ? -(long long)(x & 0x7FFFFFFF) : x, iy = (y >> 31) ? -(long long)(y & 0x7FFFFFFF) : y;
            long long u = llabs(ix - iy);
            if (u > 64 && fabs(fx - fy) > 1e-6) { if (bad++ < 6) printf("  %d %05X C %08X %g  SPU %08X %g\n", n, o, x, fx, y, fy); }
            else if (fabs(fx - fy) > 1e-6 && u > mu) mu = u;
        }
        if (bad) { badn++; printf("%d %s: ret %X (SPU %X) bad %d\n", n, nm, e, rr, bad); } else ok++;
        if (mu > gmu) gmu = mu;
        if (!nd && !bad) exact++;
        free(a); free(b);
    }
    printf("ok %d (exact %d) declined %d bad %d maxulp %lld\n", ok, exact, dec, badn, gmu);
    return 0;
}
