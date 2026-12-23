/* rsx_arrive.inc (PS3_PC_ARRIVE_AHEAD) against the way it replaces: a made-up game with classes, materials and two places
 * for blocks. A block arrives, is drawn, leaves, and another comes to the same address, 50 times and more; bytes change
 * while the table says nothing; the thread is caught in the middle. Whatever is taken must be, byte for byte, what the draw
 * engine would make of the memory as it is at that draw. The write tracker is the real one (real page faults).
 * Build and run: tests/test_rsx_arrive_win.py */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <process.h>
#include "rsx_vertex_compact.h"
#include "rsx_vp_decompiler.h"
#include "rsx_wtrack.h"
#include "../../runtime/platform/win32_compat.h"

void* g_active_ctx;
uint8_t* vm_base;
u32 ppu_vm_size = 0;
void (*g_vm_host_io_hook)(uint32_t, uint32_t, int);
void ps3_sf_wtfault(uint64_t t) { (void)t; }
__declspec(thread) int ps3_sf_t_main; int g_ps3_sf_on;
uint32_t cellGcmResolveLocated(int l, uint32_t o) { return l ? 0xC0000000u + o : o; }
static struct { volatile u32 frames; } g;
static const u8* eng_guest_ptr(void* user, u32 location, u32 offset, u32 n)
{
    (void)user;
    if (!n || n > (256u << 20)) return NULL;
    const u32 ea = location == RSX_LOCATION_LOCAL ? (offset < 0x10000000u ? 0xC0000000u + offset : 0u) : offset;
    return ea ? vm_base + ea : NULL;
}
static u64 eng_hash_span(const u8* p, u64 n, u64 seed) { u64 h = seed ^ n; for (u64 i = 0; i < n; i++) h = (h ^ p[i]) * 1099511628211ull; return h; }
#include "../rsx_arrive.inc"

static u64 s_rng = 0x9E3779B97F4A7C15ull;
static u32 rnd(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 7; s_rng ^= s_rng << 17; return (u32)(s_rng >> 16); }
static void w32(u32 ea, u32 v) { v = __builtin_bswap32(v); memcpy(vm_base + ea, &v, 4); }
static void w16(u32 ea, u32 v) { u16 x = __builtin_bswap16((u16)v); memcpy(vm_base + ea, &x, 2); }
static int fails; static u64 n_draws, n_ic, n_vc, n_refused;
#define CHECK(c, ...) do { if (!(c)) { fails++; if (fails <= 12) { printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)

/* ---- the made-up game -------------------------------------------------------------------------------------------- */
enum { CLS = 0x32000000, TBL = 0x33000000, NCLS = 6, NPLACE = 2, NREC = 60 };
static const u32 MAIN_EA[NPLACE] = { 0x38000000u, 0x38400000u }, GPU_EA[NPLACE] = { 0xC8000000u, 0xC8800000u };
static const u32 MAIN_SZ = 0x100000u, GPU_SZ = 0x300000u;
typedef struct { u32 a, st, off, type, nc; } att;
typedef struct { att at[2][6]; u32 n[2], stride[3]; } cls;          /* [0] picture, [1] shadow */
static cls C[NCLS];
static u32 esize(u32 t, u32 n) { return t == 2 ? 4 * n : t == 4 || t == 7 ? n : t == 6 ? 4 : 2 * n; }
static void classes(void)
{
    u32 at = CLS + 0x1000;
#define TAKE(n) (at = (at + 15u) & ~15u, at += (n), at - (n))
    const u32 S = CLS, sets = CLS + 0x100, ptrs = CLS + 0x800;
    w32(S + 76, sets); w32(S + 92, ptrs);
    memset(vm_base + sets, 0xFF, 21 * NCLS);
    for (u32 c = 0; c < NCLS; c++) {
        cls* K = &C[c];
        K->stride[0] = 0;
        u32 o1 = 0, o2 = 0, n = 0;
        K->at[0][n++] = (att){ 0, 0, 0, 0, 3 };
        K->at[0][n++] = (att){ 2, 1, o1, 6, 1 }; o1 += 4;
        K->at[0][n++] = (att){ 8, 1, o1, 3, 2 }; o1 += 4;
        if (c & 1) { K->at[0][n++] = (att){ 3, 1, o1, 4, 4 }; o1 += 4; }
        if (c & 2) { K->at[0][n++] = (att){ 9, 2, o2, 1, 4 }; o2 += 8; }
        if (c & 4) { K->at[0][n++] = (att){ 10, 2, o2, 2, 2 }; o2 += 8; }
        K->n[0] = n; K->stride[1] = o1; K->stride[2] = o2;
        K->at[1][0] = K->at[0][0]; K->n[1] = 1;
        if (c & 1) K->at[1][K->n[1]++] = K->at[0][2];
        for (u32 p = 0; p < 2; p++) {
            const u32 co = TAKE(0x40), I = TAKE(0x180), V = TAKE(160), vp = TAKE(32 + 16 * 8), sl = TAKE(16);
            w32(ptrs + 4 * (2 * c + p), co); vm_base[sets + 21 * c + (p ? 16 : 0)] = (u8)(2 * c + p);
            w32(co + 8, V); w32(co + 0x38, I);
            const u32 L = I + 0xD8; vm_base[L] = (u8)K->n[p];
            for (u32 k = 0; k < K->n[p]; k++) { vm_base[L + 1 + k] = (u8)K->at[p][k].a; vm_base[L + 17 + k] = (u8)K->at[p][k].st; vm_base[L + 33 + k] = (u8)K->at[p][k].off; }
            w32(V + 32, vp); w32(V + 0x58, sl); w32(V + 0x5C, 3);
            for (u32 st = 0; st < 3; st++) {
                const u32 t = TAKE(8 + 8 * 6); u32 m = 0;
                w32(sl + 4 * st, t);
                for (u32 k = 0; k < K->n[p]; k++) if (K->at[p][k].st == st) {
                    const att* x = &K->at[p][k]; const u32 e = t + 8 + 8 * m++;
                    vm_base[e] = (u8)x->off; vm_base[e + 1] = (u8)x->type; vm_base[e + 2] = (u8)x->nc; vm_base[e + 4] = (u8)esize(x->type, x->nc); vm_base[e + 5] = (u8)x->a;
                }
                vm_base[t] = (u8)m; vm_base[t + 1] = (u8)K->stride[st];
            }
            w16(vp, K->n[p]); w32(vp + 16, 32);
            for (u32 k = 0; k < K->n[p]; k++) {             /* MOV o[k], v[a] */
                const u32 q = vp + 32 + 16 * k;
                w32(q, 0); w32(q + 4, 1u << 22 | K->at[p][k].a << 8); w32(q + 8, 2u << 23); w32(q + 12, 0xFu << 13 | (k + 1 == K->n[p]));
            }
        }
    }
}
static u32 g8ea(u32 ea) { return ea >= 0xC0000000u ? ea - 0xC0000000u : ea | 0x80000000u; }      /* an offset register's word */
typedef struct { u32 rec, cls, pf, count, nv, ix, st[3]; } rec;
typedef struct { rec r[NREC]; u32 n; int in; } place;
static place P[NPLACE];
static void name_it(u32 p, u32 state) { const u32 e = TBL + 0x1000 + AR_ELEM * (3 + 2 * p); w32(e + 0x80, state); }
static void table(void)
{
    w32(AR_POOL, 16); w32(AR_POOL + 0x14, AR_ELEM); w32(AR_POOL + 0x20, TBL); w32(TBL, TBL + 0x1000); w32(TBL + 4, 0);
    for (u32 p = 0; p < NPLACE; p++) {
        const u32 e = TBL + 0x1000 + AR_ELEM * (3 + 2 * p), T = TBL + 0x4000 + 0x100 * p, c = T + 0x40;
        w32(e, AR_PACK); w32(e + 0x84, TBL + 0x5000 + 32 * p); w32(e + 0x88, T);
        w32(T + 0x18, c); w32(T + 0x1C, 3);
        w32(c, 0); w32(c + 4, MAIN_SZ); w32(c + 12, MAIN_EA[p]);
        w32(c + 0x1C, 0x1234); w32(c + 0x20, 8); w32(c + 0x28, 0x10);
        w32(c + 0x38, 0x101); w32(c + 0x3C, GPU_SZ); w32(c + 0x44, GPU_EA[p]);
    }
}
/* bytes of a block; heavy: big meshes */
static void fill(u32 p, int heavy)
{
    place* X = &P[p];
    memset(vm_base + MAIN_EA[p], 0, MAIN_SZ);
    u32 m = MAIN_EA[p], q = GPU_EA[p] + 256 * (rnd() % 8);
    X->n = heavy ? 8 + rnd() % 4 : 20 + rnd() % (NREC - 20);
    for (u32 i = 0; i < X->n; i++) {
        rec* r = &X->r[i];
        m = (m + 15) & ~15u;
        const u32 mat = m, mm = m + 16, rc = m + 64; m += 0x100 + 16 * (rnd() % 9);
        r->rec = rc; r->cls = rnd() % NCLS; r->pf = (u32[]){ 0, 1, 2, 3, 5 }[rnd() % 5];
        r->nv = heavy ? 2000 + rnd() % 3000 : 3 + rnd() % 200; r->count = 3 * (r->nv / 2 + 1);
        w32(mat, 0x1E06); w32(mat + 4, mm); w32(mm + 0x18, CLS); w32(mm + 0x1C, r->cls);
        w16(rc + 4, r->count / 3); w32(rc + 8, mat); w32(rc + 0x48, r->nv); w32(rc + 0x4C, r->pf);
        const u32 s[3] = { (r->pf & 1) ? 6 : 12, C[r->cls].stride[1], C[r->cls].stride[2] };
        for (u32 k = 0; k < 3; k++) {
            q = (q + 15) & ~15u; r->st[k] = q;
            for (u32 b = 0; b < s[k] * r->nv; b++) vm_base[q + b] = (u8)rnd();
            w32(rc + 0x38 + 4 * k, g8ea(q)); q += s[k] * r->nv;
        }
        const int inmain = rnd() % 4 == 0 && !heavy;                    /* some indices lie in main memory */
        u32* at = inmain ? &m : &q;
        *at = (*at + 15) & ~15u; r->ix = *at;
        const u32 lo = rnd() % 3, hi = r->nv - 1;
        for (u32 k = 0; k < r->count; k++) w16(r->ix + 2 * k, k == 0 ? hi : k == 1 ? lo : lo + rnd() % (hi - lo + 1));
        *at += 2 * r->count;
        w32(rc + 0x44, g8ea(r->ix));
        if (i && rnd() % 5 == 0) {                                       /* two records with the same indices */
            const rec* o = &X->r[i - 1];
            if (o->nv <= r->nv) { r->count = o->count; r->ix = o->ix; w16(rc + 4, r->count / 3); w32(rc + 0x44, g8ea(r->ix)); }
        }
    }
}
/* ---- a draw as the engine makes it, against what is taken ---------------------------------------------------------- */
static rsx_dispatch* D;
static void draw(const rec* r, u32 pass, int must)
{
    static rsx_vertex_ref refs[8192]; static u8 out[8192 * 128];
    const cls* K = &C[r->cls];
    rsx_vertex_layout_plan lay; rsx_vertex_fetch_plan pl;
    u32 mask = 0;
    memset(D->regs, 0, sizeof D->regs);
    for (u32 k = 0; k < K->n[pass]; k++) {
        const att* x = &K->at[pass][k];
        mask |= 1u << x->a;
        D->regs[(0x1680 + 4 * x->a) >> 2] = g8ea(r->st[x->st]) + x->off;
        D->regs[(0x1740 + 4 * x->a) >> 2] = x->a ? K->stride[x->st] << 8 | x->nc << 4 | x->type : (r->pf & 1) ? 0x630 | r->pf : 0xC32;
    }
    u32 lo = ~0u, hi = 0;
    const u8* run = vm_base + r->ix;
    for (u32 i = 0; i < r->count; i++) { const u32 v = ar16(run + 2 * i); lo = v < lo ? v : lo; hi = v > hi ? v : hi; }
    const u32 n = hi - lo + 1;
    for (u32 i = 0; i < n; i++) { refs[i].vertex_id = lo + i; refs[i].base_index = 0; }
    rsx_vertex_layout_plan_init(&lay, mask);
    memset(&pl, 0, sizeof pl);
    rsx_vertex_fetch_plan_init_layout(&pl, D, &lay, eng_guest_ptr, NULL);
    rsx_vertex_fetch_plan_prepare_ex(&pl, refs, n, 1);
    n_draws++;
    u64 st = 0;
    const ar_mesh* m = ar_find_ic(run, r->count, &st);
    if (m) {
        int ok = m->lo == lo && m->hi == hi && m->content == eng_hash_span(run, 2ull * r->count, 0x2B992DDFA23249D6ull);
        for (u32 i = 0; i < r->count && ok; i++) ok = m->map[i] == ar16(run + 2 * i) - lo;
        CHECK(ok, "an index list of other bytes"); n_ic++;
    }
    const ar_vert* v = ar_find_vc(run, r->count, n, &lay, &pl, &st);
    if (v) {
        CHECK(rsx_vertex_fetch_all(&pl, refs, n, out) && !memcmp(out, v->verts, (size_t)n * lay.stride), "vertices of other bytes (pass %u)", pass);
        u64 c = 0x51ED270B27A3F5E1ull, tot = 0;
        for (u32 j = 0; j < v->nm; j++) { c = eng_hash_span(v->ms[j], v->mn[j], c); tot += v->mn[j]; }
        CHECK(c == v->content && tot, "the hash of the vertices"); n_vc++;
    }
    if (!m || !v) n_refused++;
    if (must) CHECK(m && v, "not ready (record of class %u, pass %u: %s)", r->cls, pass, !m ? "indices" : "vertices");
}
static void draws(u32 p, int must) { for (u32 i = 0; i < P[p].n; i++) for (u32 k = 0; k < 2; k++) draw(&P[p].r[i], k, must); }
static void frames(u32 n) { for (u32 i = 0; i < n; i++) rsx_wt_frame(++g.frames); }
static volatile int s_stop;
static volatile u64 s_now = 1000;
static void __cdecl worker(void* a) { (void)a; while (!s_stop) { ar_round(s_now); SwitchToThread(); } s_stop = 2; }

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    vm_base = (uint8_t*)VirtualAlloc(NULL, 1ull << 32, MEM_RESERVE, PAGE_READWRITE);
    if (!vm_base) return 2;
    VirtualAlloc(vm_base + 0xA70000, 0x10000, MEM_COMMIT, PAGE_READWRITE);
    VirtualAlloc(vm_base + CLS, 0x10000, MEM_COMMIT, PAGE_READWRITE);
    VirtualAlloc(vm_base + TBL, 0x10000, MEM_COMMIT, PAGE_READWRITE);
    for (u32 p = 0; p < NPLACE; p++) { VirtualAlloc(vm_base + MAIN_EA[p], MAIN_SZ, MEM_COMMIT, PAGE_READWRITE); VirtualAlloc(vm_base + GPU_EA[p], GPU_SZ, MEM_COMMIT, PAGE_READWRITE); }
    D = (rsx_dispatch*)calloc(1, sizeof *D);
    if (!ar_on() || rsx_wt_mode() != 1 || !ar_init() || !D) { printf("no start\n"); return 2; }
    frames(1);
    ar_round(s_now);                                     /* nothing there yet */
    classes(); table();
    /* 1: arrive, draw, leave, arrive again at the same address with other content */
    for (u32 t = 0; t < 60; t++) {
        const u32 p = t % 3 == 2;
        name_it(p, 1); frames(20); s_now += 20;             /* (20: a page written again within 16 pictures counts as hot, rsx_wtrack.c) */
        if (t % 4) ar_round(s_now);                      /* 0: it leaves and comes back between two looks: the same entry, other bytes */
        if (t % 4) for (u32 i = 0; i < 4 && P[p].n; i++) { u64 st; CHECK(!ar_find_ic(vm_base + P[p].r[i].ix, P[p].r[i].count, &st), "a block that left is still found"); }
        fill(p, 0); frames(30);
        name_it(p, 3);
        if (t % 4 == 0) { frames(1); ar_round(s_now); draws(p, 0); s_now += 20; ar_round(s_now); s_now += 300; frames(5); ar_round(s_now); s_now += 300; frames(5); ar_round(s_now); }
        ar_round(s_now); frames(1); ar_round(s_now);
        draws(p, 1);
        if (t % 5 == 1) {                                /* some of it is written to: refused, then made again */
            const rec* r = &P[p].r[rnd() % P[p].n];
            frames(20); vm_base[r->st[0]] ^= 0x55; w16(r->ix + 2, ar16(vm_base + r->ix));
            draws(p, 0);
            const u64 made = s_ar_st[6];
            s_now += 20; ar_round(s_now); frames(70); s_now += 300; ar_round(s_now);
            CHECK(s_ar_st[6] > made, "a changed block was not made again");
            draws(p, 0);
        }
    }
    printf("(refused by the thread: changed while read %llu, no room %llu, no class %llu, formats %llu)\n", (unsigned long long)s_ar_st[8], (unsigned long long)s_ar_st[9], (unsigned long long)s_ar_st[10], (unsigned long long)s_ar_st[11]);
    printf("one at a time: %llu draws, %llu lists and %llu vertex sets taken, %llu refused\n", (unsigned long long)n_draws, (unsigned long long)n_ic, (unsigned long long)n_vc, (unsigned long long)n_refused);
    /* 2: the thread runs meanwhile, blocks leave and are overwritten while it reads them */
    for (u32 p = 0; p < NPLACE; p++) name_it(p, 1);
    n_draws = n_ic = n_vc = n_refused = 0;
    const u64 cwr = s_ar_st[8];
    _beginthread(worker, 0, NULL);
    for (u32 t = 0; t < 400; t++) {
        const u32 p = rnd() % NPLACE;
        name_it(p, 1); if (rnd() % 2) Sleep(rnd() % 3);
        fill(p, t % 7 == 0); frames(1 + rnd() % 3); s_now += 20;
        name_it(p, 3);
        const u32 k = rnd() % 5;
        for (u32 i = 0; i < k; i++) { Sleep(rnd() % 4); s_now += 100; frames(1); draws(p, 0); }
        if (rnd() % 3 == 0) for (u32 i = 0; i < 50; i++) { vm_base[GPU_EA[p] + rnd() % GPU_SZ] = (u8)rnd(); if (i % 10 == 0) draws(p, 0); }
    }
    s_stop = 1; while (s_stop != 2) Sleep(1);
    printf("with the thread: %llu draws, %llu lists and %llu vertex sets taken, %llu refused; caught while reading %llu\n", (unsigned long long)n_draws, (unsigned long long)n_ic,
           (unsigned long long)n_vc, (unsigned long long)n_refused, (unsigned long long)(s_ar_st[8] - cwr));
    CHECK(n_ic > 1000 && n_vc > 1000, "the thread hardly made anything");
    /* 3: garbage in the records, the materials and the table */
    for (u32 t = 0; t < 300; t++) {
        const u32 p = t & 1;
        name_it(p, 1); frames(5); ar_round(s_now); fill(p, 0);
        for (u32 i = 0; i < 40; i++) { const rec* r = &P[p].r[rnd() % P[p].n]; w32(r->rec + 4 * (rnd() % 20), rnd() % 3 ? rnd() : MAIN_EA[p] + rnd() % MAIN_SZ); }
        for (u32 i = 0; i < 10; i++) { const rec* r = &P[p].r[rnd() % P[p].n]; w32(r->rec - 64 + 4 * (rnd() % 16), rnd() % 2 ? rnd() : CLS + rnd() % 0x4000); }
        if (t % 3 == 0) w32(TBL + 0x4000 + 0x100 * p + 0x40 + 4 * (rnd() % 21), rnd());
        name_it(p, 3); s_now += 1000; frames(1); ar_round(s_now); s_now += 1000; ar_round(s_now);
        table();
    }
    /* 4: hardly any room; then everything leaves and all memory comes back */
    for (u32 p = 0; p < NPLACE; p++) name_it(p, 1);
    ar_round(s_now); frames(8); ar_round(s_now);
    CHECK(!s_ar_bytes && !s_ar_nret, "memory left: %llu bytes, %u lists", (unsigned long long)s_ar_bytes, s_ar_nret);
    s_ar_mb = 18;
    for (u32 t = 0; t < 12; t++) for (u32 p = 0; p < NPLACE; p++) {
        name_it(p, 1); s_now += 30000; ar_round(s_now); frames(5); fill(p, 1); name_it(p, 3);
        for (u32 i = 0; i < 6; i++) { s_now += 100; frames(2); ar_round(s_now); CHECK(s_ar_bytes <= (u64)s_ar_mb << 20, "over the limit"); draws(p, 0); }
    }
    for (u32 p = 0; p < NPLACE; p++) name_it(p, 1);
    ar_round(s_now); frames(8); ar_round(s_now);
    CHECK(!s_ar_bytes && !s_ar_nret, "memory left at the end: %llu bytes", (unsigned long long)s_ar_bytes);
    u32 left = 0; for (u32 i = 0; i < AR_TAB_N; i++) left += s_ar_tab[i] != NULL;
    CHECK(!left, "%u meshes left in the table", left);
    /* 5: what one real-sized block costs the thread */
    s_ar_mb = 96; for (u32 p = 0; p < NPLACE; p++) { fill(p, 1); name_it(p, 3); }
    LARGE_INTEGER a, b, f; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&a); ar_round(s_now); QueryPerformanceCounter(&b);
    printf("one heavy block: %.1f ms of the thread, %.1f MB\n", (double)(b.QuadPart - a.QuadPart) * 1e3 / (double)f.QuadPart, s_ar_bytes / 1048576.0);
    printf(fails ? "FAILED: %d\n" : "ok (%d)\n", fails);
    return fails != 0;
}
