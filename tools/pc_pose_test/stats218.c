/* stats218.c -- what the recorded animation jobs hold: rigs, joints, steps, clips, blend kinds. */
#include "jrec218.h"
#define __FMA__ 1
#pragma clang attribute push(__attribute__((target("avx2,fma,sse4.1,bmi,bmi2,popcnt"))), apply_to = function)
#include "native_jobs/job218_clip.h"
int main(int c, char** v)
{
    vm = VirtualAlloc(0, 0x100000000ull, MEM_RESERVE, PAGE_READWRITE);
    FILE* f = fopen(v[1], "r"); char line[600]; int every = c > 2 ? atoi(v[2]) : 1, i = 0;
    while (fgets(line, sizeof line, f)) {
        if (i++ % every) continue;
        char* t = strchr(line, '\t'); if (t) *t = 0;
        wws_njob nj; if (!jr_load(line, &nj)) { printf("LOADFAIL %s\n", line); continue; }
        const wws_nbuf *r = &nj.buf[1], *l = &nj.buf[2]; const uint8_t* kp = nj.params;
        if (r->list || !have(r->ea, r->size)) { printf("RIGLIST\n"); continue; }
        const uint8_t* rig = vm + r->ea; const uint8_t* e = rig + r->size;
        uint32_t h = 2166136261u; for (uint32_t k = 0; k < r->size; k++) h = (h ^ rig[k]) * 16777619u;
        printf("RIG %X %u %08X tot %u N %u NU %u ops", r->ea, r->size, h, RU(rig), RU(rig + 2), RU(rig + 4 + RU(rig + 4) + 0x12));
        const uint8_t* p = rig + 16 + RU(rig + 16);
        while (p < e && p[0]) { const uint32_t n = op_len(p); if (!n) { printf(" ?%u", p[0]); break; } printf(" %u%s", p[0], p[0] == 3 || p[0] == 4 ? "" : ""); if (p[0] == 3 || p[0] == 4) printf("(%u)", 4 * RU(p + 6)); p += n; }
        /* the list */
        uint32_t nn = RU(kp + 0x8C), nl = RU(kp + 0x8E), sp = RU(kp + 0x94), b1 = RU(kp + 0x96);
        printf(" | nn %u nl %u touchidx %u touch %u sp %u b1 %u out %u pairs %u rec %d", nn, nl, RU(kp + 0x90), RU(kp + 0x92), sp, b1, RU(kp + 0x98), RU(kp + 0x9A), RW(kp + 0x88) != 0);
        const uint8_t* q = vm + l->ea; const uint8_t* cl = vm + be(q + 4); uint32_t cn = be(q) & 0x7FFF;
        printf(" cl0 %u", cn);
        if (cn >= 16 * (nl + nn)) {
            for (uint32_t k = 0; k < nl; k++) printf(" L%X:%.2f:%02X:%u%s", RW(cl + 16 * k), RF(cl + 16 * k + 8), cl[16 * k + 12], cl[16 * k + 13], cl[16 * k + 7] & 1 ? "m" : "");
            for (uint32_t k = 0; k < nn; k++) { const uint8_t* z = cl + 16 * (nl + k); printf(" N%u:%.3f:%02X%s", RU(z), RF(z + 8), z[12], z[7] & 1 ? "m" : ""); }
        }
        printf("\n");
    }
    return 0;
}
#pragma clang attribute pop
