/* test_pc_occluder_need.c -- pc_occluder_need.h against job 212 itself (native_jobs/job212.c is compiled in): whenever the
 * look says "nothing there", the job must not find a single mesh. Random scenes (every item code, nested lists, plane
 * trees, mirrored views, spheres, numbers that are not finite), then, with a folder given, the job recordings in it
 * (ovl212_*.jrec, runtime/spu/spu_jobrec.c). Exit 0 = no skip was wrong. */
#include <stdio.h>
#include "../../spurs/native_jobs/job212.c"
#include "../../game/pc_occluder_need.h"

enum { ARENA = 1 << 20, BASE = 0x40000000, OBJ = 0x50000000, EA_LIST = 0x1000, EA_H = 0x2000, EA_P = 0x3000, EA_I = 0x5000 };
static uint8_t s_mem[ARENA], s_zero[0x20000];
static uint32_t s_top;
static uint8_t s_list[32], s_h[0xA0], s_p[64 * 32], s_i[0x4000];
static uint32_t s_items;
static int s_found, s_puts;
/* a recording's memory */
typedef struct { uint8_t type, stream; uint16_t ch; uint32_t a, b, c, d, len, off; } ev;
static const ev* s_ev; static uint32_t s_nev; static const uint8_t* s_data;
static uint8_t s_ring[64][0x10000]; static int s_ringi;

static const uint8_t* rd_mem(uint32_t ea, uint32_t size)
{
    if (ea >= BASE && ea - BASE + (uint64_t)size <= ARENA) return s_mem + (ea - BASE);
    if (!s_ev || size > 0x10000u) return NULL;
    uint8_t* o = s_ring[s_ringi++ & 63]; uint32_t have = 0;
    static uint8_t got[0x10000]; memset(got, 0, size);
    for (uint32_t k = 0; k < s_nev && have < size; k++) {
        const ev* e = &s_ev[k];
        if (e->type != 4 || !(e->ch & 0x40) || !e->len || e->b >= ea + size || e->b + e->len <= ea) continue;
        for (uint32_t x = 0; x < e->len; x++) { const uint32_t at = e->b + x - ea; if (e->b + x >= ea && at < size && !got[at]) { got[at] = 1; o[at] = s_data[e->off + x]; have++; } }
    }
    return have == size ? o : NULL;
}
static const uint8_t* rd_job(wws_njob* nj, uint32_t ea, uint32_t size)
{
    (void)nj;
    if (ea == EA_LIST) return s_list;
    if (ea == EA_H) return s_h;
    if (ea == EA_P) return s_p;
    if (ea == EA_I) return s_i;
    if (!s_ev && (ea < 0x100u || (ea >= OBJ && ea < OBJ + 0x1000000u))) { s_found = 1; return size <= sizeof s_zero ? s_zero : NULL; }
    if (s_ev && ea == R32(s_h + 0x8C)) return s_zero;                    /* the output's cursor: an atomic, not a GET */
    return rd_mem(ea, size);
}
static const uint8_t* rd_need(void* u, uint32_t ea, uint32_t size) { (void)u; return rd_mem(ea, size); }
static void put_job(wws_njob* nj, uint32_t ea, const uint8_t* s, uint32_t n, const uint8_t* d) { (void)nj; (void)ea; (void)s; (void)n; (void)d; s_puts++; }
static uint32_t add_job(wws_njob* nj, uint32_t ea, uint32_t v) { (void)nj; (void)ea; (void)v; return R32(s_h + 0x90) - 64u; }      /* always the last free place */

static uint32_t rnd(void) { static uint64_t s = 88172645463325252ull; s ^= s << 13; s ^= s >> 7; s ^= s << 17; return (uint32_t)(s >> 16); }
static float rf(float a, float b) { return a + (b - a) * (float)(rnd() & 0xFFFFFF) / 16777216.0f; }
static void w16(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void wf(uint8_t* p, float f) { uint32_t v; memcpy(&v, &f, 4); P32(p, v); }
static float odd(float f) { static const uint32_t b[4] = { 0x7FC00000u, 0x7F800000u, 0xFF800000u, 0x7F7FFFFFu }; if (rnd() % 400) return f; memcpy(&f, &b[rnd() & 3], 4); return f; }

static uint32_t list_new(int depth, uint32_t* size, int broken);
static void box(uint8_t* p) { p[0] = (uint8_t)(rnd() % 7); p[4] = (uint8_t)(rnd() % 5); for (int k = 0; k < 3; k++) { p[1 + k] = (uint8_t)rnd(); p[5 + k] = (uint8_t)(rnd() % 64); } }
static uint32_t items(uint8_t* p, uint32_t cap, int depth, int broken)
{
    uint32_t o = 0; const int n = 1 + (int)(rnd() % 6);
    for (int i = 0; i < n && o + 90u < cap; i++) {
        static const uint8_t ops[] = { 1, 2, 2, 2, 11, 11, 11, 8, 16, 18, 15, 19, 20, 3, 7, 12, 0 };
        const uint32_t op = broken && !(rnd() % 60) ? rnd() & 255u : ops[rnd() % sizeof ops];
        uint8_t* c = p + o; uint32_t ea, sz;
        memset(c, 0, 72); c[0] = (uint8_t)op;
        if (op > 20) { o += 4; continue; }
        switch (op) {
        case 0: w16(c + 2, 4u + 4u * (rnd() % 3)); o += R16(c + 2); continue;
        case 1: box(c + 4); w16(c + 2, 8); o += 12; memset(p + o, 0, 8); p[o] = 8; P32(p + o + 4, OBJ + 64u * (rnd() % 99)); o += 8; continue;
        case 2: box(c + 4); if (depth > 0 && (ea = list_new(depth - 1, &sz, broken))) { w16(c + 2, sz); P32(c + 12, ea); } break;
        case 8: if (rnd() % 3) { c[0] = 7; break; } P32(c + 4, OBJ + 64u * (rnd() % 99)); break;
        case 11: {
            float a = rf(-3.2f, 3.2f), s = sinf(a) * rf(.5f, 2), k = cosf(a) * rf(.5f, 2);
            const float m[12] = { k, 0, s, 0, 1, 0, -s, 0, k, rf(-900, 900), rf(-90, 90), rf(-900, 900) };
            for (int q = 0; q < 12; q++) wf(c + 16 + 4 * q, broken ? odd(m[q]) : m[q]);
            c[1] = rnd() % 8 != 0; box(c + 64); P32(c + 12, OBJ + 64u * (rnd() % 99));
            if (depth > 0 && (ea = list_new(depth - 1, &sz, broken))) { w16(c + 2, sz); P32(c + 4, ea); }
            break; }
        case 15: if (rnd() % 4 == 0) P32(c + 8, BASE + ((rnd() % (ARENA - 512)) & ~15u)); break;       /* whatever is there */
        case 16: case 20: if (depth > 0 && (ea = list_new(depth - 1, &sz, broken))) { w16(c + 2, sz); P32(c + 4, ea); } break;
        case 18: if (depth > 0 && (ea = list_new(depth - 1, &sz, broken))) { c[1] = 1; c[3] = (uint8_t)(sz > 8u ? sz - 8u : 0u); P32(c + 4, ea); } break;
        case 19: if (rnd() % 6) { c[0] = 7; break; } for (int q = 0; q < 2; q++) if (depth > 0 && (ea = list_new(depth - 1, &sz, broken))) { P32(c + 12 + 4 * q, ea); w16(c + 20 + 2 * q, sz); } wf(c + 8, rf(0, 900)); break;
        default: break;
        }
        o += s_len[c[0]];
    }
    return o;
}
static uint32_t list_new(int depth, uint32_t* size, int broken)
{
    uint8_t t[1024]; memset(t, 0, sizeof t);
    const uint32_t n = items(t, sizeof t, depth, broken);
    if (s_top + n + 16u > ARENA) return 0;
    const uint32_t at = s_top; memcpy(s_mem + at, t, n); s_top = (s_top + n + 15u) & ~15u; *size = n;
    return BASE + at;
}
static int job(uint32_t np, int* declined)
{
    wws_njob nj; memset(&nj, 0, sizeof nj);
    P32(s_list, 0xA0); P32(s_list + 4, EA_H); P32(s_list + 8, np * 32u); P32(s_list + 12, EA_P); P32(s_list + 16, s_items); P32(s_list + 20, EA_I);
    nj.buf[1].ea = EA_LIST; nj.buf[1].size = 24; nj.buf[1].used = nj.buf[1].load = nj.buf[1].list = 1;
    nj.read = rd_job; nj.put = put_job; nj.atomic_add = add_job;
    s_found = s_puts = 0;
    *declined = !run212(&nj);
    return s_found || s_puts;
}
static int fuzz(void)
{
    int bad = 0;
    for (int mode = 0; mode < 5; mode++) {
        int skipped = 0, none = 0, some = 0, off = 0; enum { N = 60000 };
        for (int t = 0; t < N; t++) {
            const int broken = mode == 4;
            const uint32_t kind = mode == 4 ? rnd() & 3u : (uint32_t)mode, np = kind == 3 ? 0 : 3 + rnd() % 6;
            s_top = 0; memset(s_h, 0, sizeof s_h); memset(s_p, 0, sizeof s_p); memset(s_i, 0, sizeof s_i);
            for (int k = 0; k < 3; k++) { wf(s_h + 4 * k, broken ? odd(rf(-700, 700)) : rf(-700, 700)); wf(s_h + 0x60 + 4 * k, k == 2); }
            const float a = rf(-3, 3);
            const float m2[16] = { cosf(a), 0, sinf(a), 0, 0, -1, 0, 0, -sinf(a), 0, cosf(a), 0, rf(-300, 300), rf(-50, 50), rf(-300, 300), 1 };
            for (int k = 0; k < 16; k++) wf(s_h + 0x20 + 4 * k, broken ? odd(m2[k]) : m2[k]);
            P32(s_h + 0x70, kind); P32(s_h + 0x74, np); wf(s_h + 0x7C, 1); wf(s_h + 0x84, 0); wf(s_h + 0x88, broken ? odd(rf(0, 300)) : rf(0, 300));
            P32(s_h + 0x8C, BASE); P32(s_h + 0x90, 0x70000000u); wf(s_h + 0x80, 1);
            for (uint32_t k = 0; k < np; k++) {
                float x = rf(-1, 1), y = rf(-1, 1), z = rf(-1, 1), l = sqrtf(x * x + y * y + z * z) + 1e-6f;
                const float pl[4] = { x / l, y / l, z / l, rf(-900, 300) };
                for (int q = 0; q < 4; q++) wf(s_p + 32 * k + 4 * q, broken ? odd(pl[q]) : pl[q]);
                P32(s_p + 32 * k + 16, k > 3 && k + 1 < np && rnd() & 1 ? 1 + rnd() % (np - 1 - k) : 0);
                P32(s_p + 32 * k + 20, k + 1 < np);
            }
            s_items = items(s_i, 1024, (int)(rnd() % 4), broken); P32(s_h + 0x78, s_items);
            int no; const int found = job(np, &no), need = pc_occluder_need(s_h, s_p, s_i, s_items, rd_need, NULL);
            off += no; none += !found; some += found; skipped += !need;
            if (!need && (found || no)) { if (bad++ < 10) printf("FAIL mode %d scene %d: skipped, but the job %s\n", mode, t, no ? "declined" : "found a mesh"); }
        }
        printf("%-14s %d scenes: the job finds something in %d, nothing in %d (%d handed back); skipped %d of those\n",
               mode == 4 ? "broken numbers" : mode == 3 ? "sphere" : mode == 2 ? "mirrored" : mode ? "kind 1" : "kind 0", N, some, none, off, skipped);
    }
    return bad;
}
static uint32_t le(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
static int recording(const char* path, int* n)
{
    FILE* f = fopen(path, "rb"); if (!f) return 1;
    fseek(f, 0, SEEK_END); const long sz = ftell(f); rewind(f);
    uint8_t* b = (uint8_t*)malloc((size_t)sz); const size_t got = fread(b, 1, (size_t)sz, f); fclose(f);
    int bad = 0;
    if (got == (size_t)sz && !memcmp(b, "PS3JREC1", 8) && le(b + 20) == sizeof(ev)) {
        const uint32_t hs = le(b + 12), ss = le(b + 16);
        const uint8_t* ls = b + hs + ss + 2048;
        s_ev = (const ev*)(ls + 0x40000); s_nev = le(b + 44); s_data = (const uint8_t*)(s_ev + s_nev);
        int wrote = 0, usable = 0;
        for (uint32_t k = 0; k < s_nev; k++) wrote += s_ev[k].type == 4 && (s_ev[k].ch & 0x20) && s_ev[k].len == 64;
        for (uint32_t h = 0x3000; h + 0x5000 < 0x40000 && !usable; h += 16) {       /* the job's input, still in its buffer */
            const uint8_t* H = ls + h; const uint32_t k = R32(H + 0x70), p = R32(H + 0x74), it = R32(H + 0x78), cur = R32(H + 0x8C), end = R32(H + 0x90);
            if (k > 3 || p > 64 || (!p && k != 3) || it > 0x4000 || cur < 0x10000 || end < 0x10000 || (cur & 3)) continue;
            int unit = 1;
            for (uint32_t q = 0; q < p; q++) { const uint8_t* P = H + 0xA0 + 32 * q; const float x = RF(P), y = RF(P + 4), z = RF(P + 8), l = x * x + y * y + z * z; if (!(l > .9f && l < 1.1f) || R32(P + 20) >= p) unit = 0; }
            if (!unit) continue;
            memcpy(s_h, H, 0xA0); memcpy(s_p, H + 0xA0, p * 32); s_items = it; memcpy(s_i, H + 0xA0 + p * 32, it);
            int no; job(p, &no);
            if (no || s_puts != wrote) continue;                    /* not this job's (the buffer beside it holds the last one's) */
            usable = 1;
            const int need = pc_occluder_need(s_h, s_p, s_i, s_items, rd_need, NULL);
            n[0]++; n[1] += !wrote; n[2] += !need;
            if (!need && wrote) { bad = 1; printf("FAIL %s: skipped, but the job wrote %d records\n", path, wrote); }
        }
        n[5] += !usable;
    } else n[5]++;
    s_ev = NULL; free(b);
    return bad;
}
int main(int argc, char** argv)
{
    int bad = fuzz(), n[6] = { 0 };
    for (int i = 1; i < argc; i++) bad += recording(argv[i], n);
    if (argc > 1) printf("recordings: %d where the job here writes what it wrote then (%d others left out); %d wrote nothing, %d of those skipped\n", n[0], n[5], n[1], n[2]);
    printf(bad ? "%d FAILED\n" : "all held\n", bad);
    return bad != 0;
}
