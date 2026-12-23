#include "jrec218.h"
static uint32_t u16(const uint8_t* p) { return p[0] << 8 | p[1]; }
int main(int c, char** v)
{
    setvbuf(stdout, NULL, _IONBF, 0); vm = VirtualAlloc(0, 0x100000000ull, MEM_RESERVE, PAGE_READWRITE);
    FILE* f = fopen(v[1], "r"); char line[600]; int shown = 0; uint32_t seen[4096], ns = 0, h[40] = {0}, big = 0;
    while (fgets(line, sizeof line, f)) {
        char* t = strchr(line, '\t'); if (t) *t = 0;
        wws_njob nj; if (!jr_load(line, &nj)) continue;
        const uint8_t* q = vm + nj.buf[2].ea; const uint8_t* cl = vm + be(q + 4); const uint32_t nl = u16(nj.params + 0x8E); if (!nj.buf[2].load || !have(nj.buf[2].ea, 8) || !have(be(q + 4), 16 * nl)) { printf("list?\n"); continue; }
        for (uint32_t k = 0; k < nl; k++) {
            const uint32_t ea = be(cl + 16 * k); const uint8_t* H = vm + ea; uint32_t i = 0;
            if (!have(ea, 0x60)) continue;
            while (i < ns && seen[i] != ea) i++;
            if (i < ns || ns == 4096) continue;
            seen[ns++] = ea;
            const uint32_t hs = u16(H + 0xC), sets = u16(H + 0x12), od = 0x38 + be(H + 0x38), oi = 0x3C + be(H + 0x3C); float fps; uint32_t w = be(H + 8); memcpy(&fps, &w, 4);
            if (hs < 0x60 || !have(ea, hs) || od + 8 * sets > hs || oi + 4 * sets > hs) { printf("odd %X hs %u sets %u od %X oi %X have %d\n", ea, hs, sets, od, oi, have(ea, hs)); continue; }
            h[sets < 39 ? sets : 39]++;
            if (sets > 2 && shown++ < 12) { printf("%X fps %.1f hs %u joints %u frames? %u sets %u flags %X:", ea, fps, hs, u16(H + 0xE), u16(H + 0x10), sets, be(H + 4)); for (uint32_t s = 0; s < sets; s++) printf(" {%u n%u, %X %X}", u16(H + oi + 4 * s), u16(H + oi + 4 * s + 2), be(H + od + 8 * s), be(H + od + 8 * s + 4)); printf("\n"); }
            else if (big++ < 6) { printf("one: %X fps %.1f hs %u f %u {%u n%u %X %X} c", ea, fps, hs, u16(H+0x10), u16(H + oi), u16(H + oi + 2), be(H + od), be(H + od + 4)); for (int z = 0; z < 8; z++) printf(" %u", u16(H + 0x16 + 2 * z)); printf(" ws %u\n", be(H + 0x28)); }
        }
    }
    printf("clips %u; by sets:", ns); for (int i = 0; i < 40; i++) if (h[i]) printf(" %d:%u", i, h[i]); printf("\n");
    return 0;
}
