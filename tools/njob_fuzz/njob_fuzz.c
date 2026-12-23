/* njob_fuzz.c -- the native job modules (engine/libs/spurs/native_jobs) under the address and undefined-behaviour
 * sanitizers: every recording as it is, then damaged copies of it. Built and started by njob_fuzz.py.
 *
 *   njob_fuzz <module> <v3 0|1> <damaged copies of each recording> <first seed> recordings...
 *
 * Every input the job asks for is a fresh block of exactly the size asked for, so that a read past its end is caught; every
 * output is read whole. Damage, by the seed: a few words of the inputs and parameters become 0, 1, -1, a huge or tiny
 * number, NaN, infinity or a neighbour's value; all inputs zero, NaN or noise; a count raised; an input missing; a list cut
 * short; any answer from the shared counters. A run of more than 10 seconds stops the program with its seed (a hang).
 * What the job computes from damaged input is not looked at: only that it ends and stays in its memory. */
#include <windows.h>
#include <immintrin.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "wws_njob.h"

#ifdef NJOB_EDGE          /* 223: with its mesh code (natives/spu/edge223_native.c), a program of its own */
#include "ps3emu/ps3_edge223.h"
#define EDGE(X) X(223)
int edge223_geometry(const edge_seg* s, edge_geo* out);
static const edge223_ops s_edge = { edge223_geometry, NULL, NULL };
volatile uint8_t g_spu_patch[256];
int spu_patch_find(const char* n) { (void)n; return -1; }
int edge_gskin_default(void) { return 0; }
int spu_native_register(int image, uint32_t addr, int (*fn)(void*)) { (void)image; (void)addr; (void)fn; return 0; }
#else
#define EDGE(X)
#endif
#define MODULES(X) X(203) X(205) X(205_v3) X(206) X(206_v3) X(207) X(207_v3) X(212) X(219) X(221) X(224) X(226) EDGE(X)
#define DECL(n) extern const wws_nmod wws_nmod_##n;
MODULES(DECL)
static const struct { const char* name; const wws_nmod* m; } s_all[] = {
#define ROW(n) { #n, &wws_nmod_##n },
    MODULES(ROW)
};

typedef struct { uint8_t type, st; uint16_t ch; uint32_t a, b, c, d, len, off; } ev;
static const ev* E; static uint32_t N; static const uint8_t* D;
static uint8_t* vm;
static struct { uint32_t lo, hi; } s_have[100000]; static uint32_t n_have;
static void* s_block[200000]; static uint32_t n_block;
static uint32_t s_line[64], n_line;
static uint64_t s_rnd; static int s_mode; static uint32_t s_seed;
static volatile LONG64 s_began; static const char* volatile s_file;
static uint32_t s_puts, s_reads, s_sum;

static uint32_t be(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void wbe(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static uint32_t rnd(void) { s_rnd = s_rnd * 6364136223846793005ull + 1442695040888963407ull; return (uint32_t)(s_rnd >> 33); }

static void prime(uint32_t ea, const uint8_t* s, uint32_t n)
{
    if (!n || n_have == 100000) return;
    if (!VirtualAlloc(vm + ea, n, MEM_COMMIT, PAGE_READWRITE)) return;
    memcpy(vm + ea, s, n);
    s_have[n_have].lo = ea; s_have[n_have++].hi = ea + n;
}

static uint32_t odd_word(const uint8_t* p, uint32_t n)
{
    static const uint32_t s_odd[] = { 0, 1, 2, 0xFFFFFFFF, 0x7FFFFFFF, 0x80000000, 0x7FC00000, 0xFFC00000, 0x7F800000, 0xFF800000,
        0x7F7FFFFF, 0x00800000, 0x00000001, 0x3F800000, 0xBF800000, 0x00010001, 0xFFFFFFFE, 0x0000FFFF, 0x00007FFF, 0xFFFF0000 };
    const uint32_t k = rnd() % 32;
    if (k < 20) return s_odd[k];
    if (k < 24) return rnd() % 64;
    if (k < 27) return rnd() % 70000;
    if (k < 29) return be(p + (rnd() % (n / 4)) * 4);
    if (k < 30) return be(p + (rnd() % (n / 4)) * 4) * 2;
    return rnd() << 1 ^ rnd();
}
static void damage(uint8_t* p, uint32_t n)
{
    if (n < 4) return;
    if (s_mode == 1) { if (rnd() % 3) return; for (uint32_t k = 1 + rnd() % 3; k--;) { const uint32_t at = (rnd() % (n / 4)) * 4; wbe(p + at, odd_word(p, n)); } }
    else if (s_mode == 2) { const uint32_t head = n < 0x300 ? n : 0x300; for (uint32_t k = 1 + rnd() % 2; k--;) { const uint32_t at = (rnd() % (head / 4)) * 4; wbe(p + at, odd_word(p, n)); } }
    else if (s_mode == 3) { for (uint32_t o = 0; o + 4 <= n; o += 4) if (rnd() % 64 == 0) wbe(p + o, odd_word(p, n)); }
    else if (s_mode == 4) { if (rnd() % 2) memset(p, 0, n); }
    else if (s_mode == 5) { if (rnd() % 2) for (uint32_t o = 0; o + 4 <= n; o += 4) wbe(p + o, 0x7FC00000); }
    else if (s_mode == 6) { for (uint32_t o = 0; o + 4 <= n; o += 4) if (rnd() % 8 == 0) wbe(p + o, (uint32_t)(be(p + o) + (int32_t)(rnd() % 5) - 2)); }   /* counts, numbers and places a little off */
    else if (s_mode == 7) { if (rnd() % 4 == 0) for (uint32_t o = 0; o < n; o++) p[o] = (uint8_t)rnd(); }
    else if (s_mode == 8) { p[rnd() % n] ^= (uint8_t)(1u << rnd() % 8); }
}

static void* block(uint32_t n)
{
    if (n_block == 200000) { printf("too many reads\n"); exit(4); }
    return s_block[n_block++] = malloc(n ? n : 1);
}
static const uint8_t* rd(wws_njob* nj, uint32_t ea, uint32_t n)
{
    s_reads++;
    if (s_mode && rnd() % 400 == 0) return NULL;
    if (n > 0x1000000u || (uint64_t)ea + n >= 0x100000000ull) return NULL;      /* as the game's: not readable */
    uint32_t a = ea; const uint32_t end = ea + n;
    while (a < end) {
        uint32_t m = a;
        for (uint32_t i = 0; i < n_have; i++) if (s_have[i].lo <= a && s_have[i].hi > m) m = s_have[i].hi;
        if (m == a) break;
        a = m;
    }
    if (a < end && !s_mode) return NULL;
    uint8_t* p = block(n);
    if (a >= end) memcpy(p, vm + ea, n);
    else { const uint32_t k = rnd() % 3; for (uint32_t o = 0; o < n; o++) p[o] = k == 0 ? 0 : k == 1 ? (uint8_t)rnd() : (uint8_t)(o % 4 == 3 ? rnd() % 8 : 0); }
    if (nj->spu == ~0u || n > 0x80 || rnd() % 12 == 0) damage(p, n);      /* (223 refuses a damaged head: mostly the vertices, then) */
    return p;
}
static void put(wws_njob* nj, uint32_t ea, const uint8_t* s, uint32_t n, const uint8_t* dc)
{
    (void)nj; s_puts++;
    if ((ea & 15) || ((n & 15) && n != 4) || n > 0x4000) { printf("BAD PUT ea %X size %X seed %u %s\n", ea, n, s_seed, s_file); exit(5); }
    for (uint32_t i = 0; i < n; i++) s_sum = s_sum * 31 + (dc && dc[i] ? 1u : s[i]);
}
static uint32_t at(wws_njob* nj, uint32_t ea, uint32_t v)
{
    (void)nj; (void)ea; (void)v;
    const uint32_t k = rnd() % 4;
    return k == 0 ? 0 : k == 1 ? 0xFFFFFFF0u : 0x40000000u + (rnd() & 0xFFFFF0u);
}
static void lu(wws_njob* nj, uint32_t ea, void (*fn)(uint8_t*, void*), void* a)
{
    const uint32_t l = ea & ~127u;
    if (nj->spu != ~0u) {                                    /* takes its turns at a line: it stays as fn leaves it */
        uint32_t k = 0;
        while (k < n_line && s_line[k] != l) k++;
        if (!VirtualAlloc(vm + l, 128, MEM_COMMIT, PAGE_READWRITE)) return;
        if (k == n_line && k < 64) { s_line[n_line++] = l; damage(vm + l, 128); }
        if (nj->buf[1].load && l == be(vm + nj->buf[1].ea + 4)) {    /* the queue: on to the next entry that was recorded */
            uint32_t at = (uint32_t)vm[l + 4] << 8 | vm[l + 5];
            const uint32_t n = (uint32_t)vm[l + 2] << 8 | vm[l + 3], base = be(vm + l + 12);
            for (; at < n; at++) { uint32_t i = 0; while (i < n_have && !(s_have[i].lo <= base + 32 * at && s_have[i].hi >= base + 32 * at + 32)) i++; if (i < n_have) break; }
            vm[l + 4] = (uint8_t)(at >> 8); vm[l + 5] = (uint8_t)at;
        }
        uint8_t* q = _mm_malloc(128, 128);
        memcpy(q, vm + l, 128); fn(q, a); memcpy(vm + l, q, 128);
        _mm_free(q);
        return;
    }
    uint8_t* p = _mm_malloc(128, 128);
    memset(p, 0, 128);
    for (uint32_t i = 0; i < n_have; i++) if (s_have[i].lo <= l && s_have[i].hi >= l + 128) { memcpy(p, vm + l, 128); break; }
    damage(p, 128);
    fn(p, a);
    _mm_free(p);
}
/* 223: the camera as at 3840 x 2160 */
static void fit_view(uint8_t v[0x80])
{
    static const uint8_t at[4] = { 80, 84, 96, 100 };
    v[4] = 0x0F; v[5] = 0; v[6] = 0x08; v[7] = 0x70;
    for (int i = 0; i < 4; i++) { float f; uint32_t u = be(v + at[i]); memcpy(&f, &u, 4); f *= 3.0f; memcpy(&u, &f, 4); wbe(v + at[i], u); }
}
static void tap_lights(const void* f, const void* l, uint32_t n) { (void)f; (void)l; s_sum += n; }
static void tap_passes(const uint8_t* t, int n) { (void)t; s_sum += (uint32_t)n; }
/* the draw lists are the engine's: off here, job 203 writes the PS3's words as the recording has them */
int rsx_pcr_lists_on(void) { return 0; }
uint32_t rsx_pcr_list_submit_fin(const uint32_t* o, uint32_t n, uint32_t nd, const uint32_t (*loc)[3], const uint32_t* fin, uint32_t nf) { (void)o; (void)n; (void)nd; (void)loc; (void)fin; (void)nf; return 0; }
extern void (*volatile g_wws_219_lights)(const void*, const void*, uint32_t);
extern void (*volatile g_wws_226_passes)(const uint8_t*, int);

static DWORD WINAPI watch(void* x)
{
    (void)x;
    for (;;) {
        Sleep(500);
        const LONG64 t = s_began;
        if (t && GetTickCount64() - (ULONGLONG)t > 10000) { printf("HANG seed %u mode %d %s\n", s_seed, s_mode, s_file); fflush(stdout); TerminateProcess(GetCurrentProcess(), 3); }
    }
}

int main(int c, char** v)
{
    if (c < 6) return 1;
    vm = VirtualAlloc(0, 0x100000000ull, MEM_RESERVE, PAGE_READWRITE);
    char name[16]; snprintf(name, sizeof name, "%s%s", v[1], atoi(v[2]) ? "_v3" : "");
    if (atoi(v[1]) == 223) snprintf(name, sizeof name, "223");
    const wws_nmod* M = NULL;
    for (size_t i = 0; i < sizeof s_all / sizeof s_all[0]; i++) if (!strcmp(s_all[i].name, name)) M = s_all[i].m;
    if (!M) return 1;
    const uint32_t copies = (uint32_t)atoi(v[3]), first = (uint32_t)atoi(v[4]);
#ifdef NJOB_EDGE
    edge223_register(&s_edge);
#endif
    g_wws_219_lights = tap_lights; g_wws_226_passes = tap_passes;
    _mm_setcsr(0xFFC0);                                      /* as the job threads have it */
    CreateThread(NULL, 0, watch, NULL, 0, NULL);
    uint32_t runs = 0, done = 0, declined = 0, plain = 0, plain_done = 0;
    double longest = 0; uint32_t longest_seed = 0;
    LARGE_INTEGER fq; QueryPerformanceFrequency(&fq);
    for (int i = 5; i < c; i++) {
        FILE* f = fopen(v[i], "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END); const size_t sz = (size_t)ftell(f); rewind(f);
        uint8_t* b = malloc(sz); if (fread(b, 1, sz, f) != sz) return 1; fclose(f);
        const uint32_t* h = (const uint32_t*)b; const uint32_t hs = h[3], ss = h[4], es = h[5]; N = h[11];
        const uint8_t* ls = b + hs + ss + 2048;
        ev* evs = malloc((N + 1) * sizeof(ev)); for (uint32_t k = 0; k < N; k++) memcpy(&evs[k], ls + 0x40000 + (size_t)k * es, sizeof(ev));
        E = evs; D = ls + 0x40000 + (size_t)N * es;
        s_file = v[i];
        uint32_t sum0 = 0;
        for (uint32_t q = 0; q <= copies + 1; q++) {                 /* the last is the first again: what it makes must be the same */
            const int whole = !q || q > copies;
            s_seed = whole ? first : first + q; s_mode = whole ? 0 : 1 + (int)(s_seed % 8); s_sum = 0; s_rnd = s_seed * 7919ull + (uint64_t)i * 104729ull + 1;
            n_have = n_line = 0;
            for (uint32_t k = N; k-- > 0;) {
                const ev* e = &E[k];
                if (e->type == 4 && (e->ch & 0xF0) == 0x40 && e->len) prime(e->b, D + e->off, e->len);
                else if (e->type == 5 && e->ch == 0xD0) prime(e->b, D + e->off + 128, 128);
            }
            if (M->shared) {                                         /* the counter as the job's own SPU found it at last */
                uint32_t l = N;
                for (uint32_t k = 0; k < N; k++) if (E[k].type == 5) { if (E[k].ch == 0xD0) l = k; else if (E[k].c == 0) break; }
                if (l < N) prime(E[l].b, D + E[l].off + 128, 128);
            }
            wws_njob nj; memset(&nj, 0, sizeof nj);
            nj.module = M->module; nj.read = rd; nj.put = put; nj.atomic_add = at; nj.line_update = lu;
            nj.spu = M->module == 223 ? be(ls + (((const uint32_t*)(b + hs + ss))[12] & 0x3FFFC)) : ~0u;
            if (nj.spu != ~0u && s_mode && rnd() % 2) nj.fit_view = fit_view;
            if (nj.spu != ~0u && s_mode && rnd() % 50 == 0) nj.spu = rnd() % 20;
            const uint32_t L = be(ls + 0x12E0), pp = be(ls + 0x1350) & 0x3FFFF;
            if (pp >= 0xC00 && pp < 0x1000) {
                uint8_t* p = block(256); memcpy(p, ls + pp, 256);
                if (s_mode && rnd() % 4 == 0) damage(p, 32);
                nj.params = p; nj.params_len = 256;
            }
            for (uint32_t s = 1; s < 16; s++) {
                const uint32_t S = be(ls + 0xDF0 + L * 64 + s * 4);
                if (!S) continue;
                const uint32_t fst = S >> 24, ppb = (S >> 16) & 255, fb = S & 255, p = ls[0x11B0 + fb];
                if (p == 255) continue;
                const uint32_t e0 = be(ls + 0xEB0 + (fb + p) * 8), e1 = be(ls + 0xEB0 + (fb + p) * 8 + 4);
                if (!(e0 & 0x08000000)) continue;
                const uint32_t pg = (fst + ppb * p) & 255;
                wws_nbuf* u = &nj.buf[s];
                u->used = 1; u->ea = e1 & ~15u; u->size = ((e0 >> 8) & 0x3FFF) << 4; u->load = u->ea && u->size; u->list = u->load && (M->list_sets >> s & 1);
                if (!u->load) continue;
                if (!u->list) { prime(u->ea, ls + (pg << 10), u->size); }
                else {
                    const uint32_t ll = ((pg + ppb) << 10) - u->size; uint32_t dst = pg << 10;
                    prime(u->ea, ls + ll, u->size);
                    for (uint32_t o = 0; o < u->size; o += 8) {
                        const uint32_t z = be(ls + ll + o) & 0x7FFF, ea = be(ls + ll + o + 4);
                        if (!z) continue;
                        prime(ea, ls + dst, z); dst = (dst + z + 15) & ~15u;
                    }
                }
                if (s_mode && rnd() % 40 == 0) u->size = (rnd() % 0x400) << 4;
                if (s_mode && rnd() % 100 == 0) { u->used = u->load = u->list = 0; u->size = u->ea = 0; }
            }
            LARGE_INTEGER t0, t1; QueryPerformanceCounter(&t0);
            s_began = (LONG64)GetTickCount64();
            const int r = M->run(&nj);
            s_began = 0;
            QueryPerformanceCounter(&t1);
            const double ms = (double)(t1.QuadPart - t0.QuadPart) * 1e3 / (double)fq.QuadPart;
            if (ms > longest) { longest = ms; longest_seed = s_seed; }
            while (n_block) free(s_block[--n_block]);
            if (whole) {
                plain++; plain_done += r == 1; if (getenv("SAY") && !q) printf("%s r %d fallback %X bad ea %X size %X op %d puts %u sum %08X\n", s_file + strlen(s_file) - 14, r, nj.fallback, nj.bad_ea, nj.bad_size, nj.bad_op, s_puts, s_sum);
                if (!q) sum0 = s_sum; else if (sum0 != s_sum) { printf("NOT THE SAME AGAIN after %u damaged ones: %s\n", copies, s_file); exit(6); }
            } else { runs++; if (r == 1) done++; else declined++; }
        }
        free(evs); free(b);
    }
    printf("%-7s as recorded %u (%u done), damaged %u (%u done, %u declined), longest %.1f ms (seed %u), %u reads, %u puts\n", name, plain, plain_done, runs, done, declined,
        longest, longest_seed, s_reads, s_puts);
    return 0;
}
