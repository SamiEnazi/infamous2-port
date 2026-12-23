/* jrec218.h -- one recorded animation job (native/recordings/.../ovl218_*.jrec, spu_jobrec.c) as host memory for the tests here:
 * the recording's inputs lie at their addresses in a 4 GB reservation, buffers and parameters come out of its local store. */
#ifndef JREC218_H
#define JREC218_H
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "wws_njob.h"

typedef struct { uint8_t type, st; uint16_t ch; uint32_t a, b, c, d, len, off; } jr_ev;
static uint8_t* vm;                                 /* the reservation: guest address = offset */
static struct { uint32_t lo, hi; } s_have[4096]; static uint32_t n_have;
static uint32_t be(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void wbe(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static void prime(uint32_t ea, const uint8_t* s, uint32_t n)
{
    if (!n || n_have == 4096 || (uint64_t)ea + n + 4096 > 0x100000000ull || !VirtualAlloc(vm + ea, n + 64, MEM_COMMIT, PAGE_READWRITE)) return;
    memcpy(vm + ea, s, n);
    s_have[n_have].lo = ea; s_have[n_have++].hi = ea + n;
}
static int have(uint32_t ea, uint32_t n)
{
    uint32_t a = ea; const uint32_t end = ea + n;
    while (a < end) {
        uint32_t m = a;
        for (uint32_t i = 0; i < n_have; i++) if (s_have[i].lo <= a && s_have[i].hi > m) m = s_have[i].hi;
        if (m == a) return 0;
        a = m;
    }
    return 1;
}
static const uint8_t* jr_read(wws_njob* nj, uint32_t ea, uint32_t n) { (void)nj; return (uint64_t)ea + n < 0x100000000ull && have(ea, n) ? vm + ea : NULL; }

/* loads recording `path`: 1 = nj is ready (its put is the caller's) */
static uint8_t* s_jb; static uint8_t s_jpar[256 + 64];
static int jr_load(const char* path, wws_njob* nj)
{
    FILE* f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END); const size_t sz = (size_t)ftell(f); rewind(f);
    free(s_jb); s_jb = malloc(sz);
    const int ok = fread(s_jb, 1, sz, f) == sz; fclose(f);
    if (!ok || sz < 0x41000) return 0;
    const uint32_t* h = (const uint32_t*)s_jb; const uint32_t hs = h[3], ss = h[4], es = h[5], N = h[11];
    const uint8_t* ls = s_jb + hs + ss + 2048; const uint8_t* D = ls + 0x40000 + (size_t)N * es;
    if ((size_t)(D - s_jb) > sz) return 0;
    n_have = 0;
    for (uint32_t k = N; k-- > 0;) {
        jr_ev e; memcpy(&e, ls + 0x40000 + (size_t)k * es, sizeof e);
        if ((size_t)(D - s_jb) + e.off + e.len > sz) continue;
        if (e.type == 4 && (e.ch & 0xF0) == 0x40 && e.len) prime(e.b, D + e.off, e.len);
    }
    memset(nj, 0, sizeof *nj);
    nj->module = 218; nj->read = jr_read; nj->spu = ~0u;
    const uint32_t L = be(ls + 0x12E0), pp = be(ls + 0x1350) & 0x3FFFF;
    if (pp < 0xC00 || pp >= 0x1000 || L > 8) return 0;
    memcpy(s_jpar, ls + pp, 256); nj->params = s_jpar; nj->params_len = 256;
    for (uint32_t s = 1; s < 16; s++) {
        const uint32_t S = be(ls + 0xDF0 + L * 64 + s * 4);
        if (!S) continue;
        const uint32_t fst = S >> 24, ppb = (S >> 16) & 255, fb = S & 255, p = ls[0x11B0 + fb];
        if (p == 255) continue;
        const uint32_t e0 = be(ls + 0xEB0 + (fb + p) * 8), e1 = be(ls + 0xEB0 + (fb + p) * 8 + 4), pg = (fst + ppb * p) & 255;
        if (!(e0 & 0x08000000)) continue;
        wws_nbuf* u = &nj->buf[s];
        u->used = 1; u->ea = e1 & ~15u; u->size = ((e0 >> 8) & 0x3FFF) << 4; u->load = u->ea && u->size; u->list = u->load && s == 2;
        if (!u->load) continue;
        if (!u->list) { prime(u->ea, ls + (pg << 10), u->size); continue; }
        const uint32_t ll = ((pg + ppb) << 10) - u->size; uint32_t dst = pg << 10;
        prime(u->ea, ls + ll, u->size);
        for (uint32_t o = 0; o < u->size; o += 8) {
            const uint32_t z = be(ls + ll + o) & 0x7FFF, ea = be(ls + ll + o + 4);
            if (z) { prime(ea, ls + dst, z); dst = (dst + z + 15) & ~15u; }
        }
    }
    return 1;
}
#endif
