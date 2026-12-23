/*
 * inf2_trails.c (pc/arcs) on fake guest memory: nodes made and given back as the game's own functions do it, drawn in several
 * passes, paused, taken away, their addresses used again; bones, planes, garbage. No game.
 *     python -I ../../video/tests/test_pc_arcs_win.py
 */
#include "../inf2_trails.c"
#include "fx_fake_guest.h"

static uint32_t s_calls[8], s_wrong, s_draws, s_dead_draws, s_last_id;
int inf2_arcs_draw(ppu_context* c, uint32_t id)
{
    uint32_t a = 0, b = 0;
    (void)c; s_draws++; s_last_id = id;
    const int k = pc_arcs_counts(id, &a, &b);
    static float rec[PC_REC_ROWS][4], v[PC_PIECE_MAX * 2 * 260][16]; static const int8_t slot[4] = { 0, 1, 2, 3 };
    const uint32_t rows = pc_arcs_take(id, rec, PC_REC_ROWS), nv = pc_rec_verts(k, a, b);
    if (!k || !a || !rows || nv > PC_PIECE_MAX * 520 || pc_arcs_eval((const float (*)[4])rec, rows, slot, 4, v[0], PC_PIECE_MAX * 520) != nv) s_dead_draws++;
    for (uint32_t i = 0; i < nv; i++) for (int q = 0; q < 16; q++) if (!(fabsf(v[i][q]) < 1e30f)) { s_dead_draws++; return 1; }
    return 1;
}
static void f_iter(ppu_context* c) { const uint32_t e = (uint32_t)c->gpr[3], n = (uint32_t)c->gpr[4]; s_calls[0]++; s_wrong += e < 0x100060u || e >= 0x110000u || n < 0x120000u || n >= 0x200000u; c->gpr[3] = 0; }
static void f_wait(ppu_context* c) { const uint32_t n = (uint32_t)c->gpr[3]; s_calls[1]++; s_wrong += vm_base[n + 0x40] != 0xFF && vm_base[n + 0xB0] != 0xFF; for (int i = 4; i < 13; i++) c->gpr[i] = 0xDEADu; }
static void f_plane(ppu_context* c) { s_calls[2]++; W32((uint32_t)c->gpr[4], 1); WF4((uint32_t)c->gpr[5], 0, 1, 0, -2.0f); }
static void f_place(ppu_context* c) { const uint32_t o = (uint32_t)c->gpr[3]; s_calls[3]++; WF4(o, 1, 0, 0, 0); WF4(o + 16, 0, 1, 0, 0); WF4(o + 32, 0, 0, 1, 0); WF4(o + 48, 5, 0, 0, 1); }
static void f_what(ppu_context* c) { s_calls[4]++; s_wrong += c->gpr[2] != 0x777u; c->gpr[3] = R32((uint32_t)c->gpr[3] + 8u); }
void* ps3_module_ppu_fn(uint32_t a)
{
    switch (a) { case 0x69F12Cu: case 0x69FA34u: return (void*)f_iter; case 0x2CC8F4u: case 0x2D5CF8u: return (void*)f_wait;
                 case 0x2BFE5Cu: return (void*)f_plane; case 0x4AB55Cu: return (void*)f_place; case 0x500000u: return (void*)f_what; }
    printf("  the game has no function %08X here\n", a); s_wrong++; return NULL;
}

/* the game's side of the pools and lists (0x2CCF2C, 0x2D637C) */
static uint32_t pool_of(const layout* l) { return l->pool; }
static uint32_t s_birth;
static void pools(void)
{
    const layout* L[2] = { &s_streak, &s_trail };
    for (uint32_t k = 0; k < 2; k++) {
        const uint32_t at = k ? 0x160000u : 0x120000u;
        for (uint32_t i = 0; i < 200; i++) W32(at + i * 0x100u, i < 199 ? at + (i + 1) * 0x100u : 0);
        W32(pool_of(L[k]) + L[k]->pool_free, at); W32(pool_of(L[k]) + L[k]->pool_n, 0);
    }
}
static uint32_t node_make(const layout* l, uint32_t e)
{
    const uint32_t p = l->pool, n = R32(p + l->pool_free), tail = R32(e + 0x64u);
    W32(p + l->pool_free, R32(n)); W32(p + l->pool_n, R32(p + l->pool_n) + 1u);
    memset(vm_base + n + 4, 0xEE, 0xF0);                                        /* what the last one left behind */
    W32(n + l->have, 0); W32(n + l->fresh, 0); W32(n + l->births, 0); W32(n + l->some, 0);
    if (l == &s_streak) { W32(n + 0x2C, 0); W32(n + 0x40, 0xFF000000u); } else W32(n + 0xB0, 0xFF000000u);
    W32(n + l->next, 0); W32(n + l->next + 4u, tail);
    if (tail) W32(tail + l->next, n); else W32(e + 0x60u, n);
    W32(e + 0x64u, n);
    return n;
}
static void ask(const layout* l, uint32_t n, uint32_t count)
{
    const uint32_t b = 0x200000u + (s_birth++ % 512u) * 0x100u;
    memset(vm_base + b, 0, 0x100);
    for (uint32_t k = 0; k < 3; k++) WF(b + 20 * k, 1.0f);
    WF4(b + 0x30, frnd(-5, 5), frnd(0, 3), 0, 1);
    if (l == &s_streak) { W32(b + 0x40, count); WF4(b + 0x60, 0.1f, 0, 0, 0); W32(b + 0x80, R32(n + l->births)); W32(n + 0x2C, R32(n + 0x2C) + 144u); }
    else { ppu_lean_st8(b + 0xF8, 1); ppu_lean_st8(b + 0xF9, 255); WF(b + 0xF4, 0.7f); }
    W32(n + l->births, b); W32(n + l->fresh, R32(n + l->fresh) + count);
}
static void definition(uint32_t d, int trail)
{
    const uint32_t A = d + 0x10u - 0x140u, B = d + 0x130u - 0x1E0u;
    memset(vm_base + d, 0, 0x300);
    WF(A + 0x17C, 50); WF(A + 0x180, 100); WF(A + 0x19C, 0.2f); WF(A + 0x1A0, 0.6f);
    if (!trail) { WF(A + 0x164, 1); WF(A + 0x170, 1); WF(A + 0x174, -1); WF(A + 0x1A4, 1); WF(A + 0x1A8, 2); WF(A + 0x1AC, 0.1f); WF(A + 0x1B0, 3); WF(B + 0x1E0, 1); return; }
    WF(A + 0x15C, 1); WF(A + 0x184, 2); WF(A + 0x188, 5); WF(A + 0x194, 0.5f); WF(A + 0x198, 1.2f); W32(A + 0x1BC, 1); WF(A + 0x1C0, 1); WF(A + 0x1C4, 1);
    WF(B + 0x1F0, 0.1f); WF(B + 0x1FC, 0.4f); WF(B + 0x200, 0.6f); WF(B + 0x210, 0.1f);
    ppu_lean_st8(B + 0x214, 5); ppu_lean_st8(B + 0x215, 2); W32(B + 0x1E0, 0xFFFFFFFFu); W32(B + 0x1E4, 0xFF800080u);
    WF4(d + 0xB8, 0, -9.8f, 0, 0);
}
static uint32_t living(const layout* l, uint32_t e, uint32_t* nodes)            /* and the list is whole */
{
    uint32_t n = 0, prev = 0, sum = 0;
    for (uint32_t p = R32(e + 0x60u); p; prev = p, p = R32(p + l->next)) { if (R32(p + l->next + 4u) != prev || ++n > 300) { s_wrong++; break; } sum += R32(p + l->have); }
    s_wrong += R32(e + 0x64u) != prev;
    *nodes = n;
    return sum;
}

static void run(const layout* l, const char* what, int hang, int planes)
{
    const int trail = l == &s_trail;
    const uint32_t e = 0x100000u + (uint32_t)trail * 0x1000u, d = e + 0x400u, actor = e + 0x800u, step = trail ? FN_T_STEP : FN_S_STEP, dr = trail ? FN_T_DRAW : FN_S_DRAW, keep = trail ? FN_T_KEEP : FN_S_KEEP;
    printf("%s\n", what);
    memset(vm_base + e, 0, 0x1000); definition(d, trail); W32(e + 0x14, d); W32(e + 0x34, actor);
    if (planes) ppu_lean_st8(d + 0x17C, 1);
    if (hang) {                                                                 /* 1: a bone, 2: an object */
        const uint32_t o = e + 0xA00u;
        W32(actor + 0x180, o); W32(actor + 0x184, 1); W32(o, o + 0x40); W32(o + 8, o + 0x80); W32(o + 0x50, o + 0x60); W32(o + 0x60, 0x500000u); W32(o + 0x64, 0x777u);
        W32(o + 0x84, hang == 1 ? 10 : 2); W32(o + 0xF8, e + 0xB00u);
        const uint32_t b = e + 0xB00u + 128u; WF4(b, 0, 1, 0, 0); WF4(b + 16, -1, 0, 0, 0); WF4(b + 32, 0, 0, 1, 0); WF4(b + 48, 3, 2, 1, 1);
    }
    s_wrong = s_draws = s_dead_draws = 0; memset(s_calls, 0, sizeof s_calls); s_broken = 0;
    uint32_t now = 50000, most = 0, asked = 0, other = 0, same = 0, over = 0, nodes, paused_changed = 0;
    for (uint32_t f = 0; f < 600; f++) {
        const int pause = f % 100 > 90;
        if (!pause) now += 6 + rnd() % 40;
        camera(now, (float)(f % 7), f & 1);
        if (f < 400 && !(rnd() % 4u)) { uint32_t n = R32(e + 0x64u); if (!n || !(rnd() % 3u)) n = node_make(l, e); const uint32_t k = 1 + rnd() % 9u; ask(l, n, k); asked += k; }
        uint32_t before = 0, r = 0;
        if (pause) { before = living(l, e, &nodes); for (uint32_t p = R32(e + 0x60u); p; p = R32(p + l->next)) before += R32(p + l->fresh); call(keep, e, 0); }
        else { r = call(step, e, 0); if (r != (R32(e + 0x60u) != 0)) s_wrong++; }
        const uint32_t sum = living(l, e, &nodes);
        if (pause && sum != before) paused_changed++;
        if (nodes > most) most = nodes;
        for (uint32_t p = R32(e + 0x60u); p; p = R32(p + l->next)) {
            const node_t* h = (const node_t*)fx_find(&s_nodes, p);
            if (!h || h->t.n != R32(p + l->have) || R32(p + l->fresh) || R32(p + l->births)) { other++; continue; }
            if (!h->t.n) continue;
            const uint32_t n0 = s_draws; call(dr, p, 0x4444u);
            if (s_draws != n0 + 1u) { over++; continue; }                        /* (all in it over or not begun) */
            const uint32_t id = s_last_id; call(dr, p, 0x4444u); same += s_last_id == id;
            for (int q = 0; q < 3; q++) if (!(RF(p + 4u * q) <= RF(p + 0xCu + 4u * q)) || fabsf(RF(p + 4u * q)) > 1e4f) other++;
        }
    }
    living(l, e, &nodes);
    CHECK(!s_wrong && !s_broken && !other, "%u pieces in up to %u nodes: lists, counts and calls as the game wants them (%u, %u, %u wrong)", asked, most, s_wrong, s_broken, other);
    CHECK(!nodes && !R32(l->pool + l->pool_n), "all given back: %u nodes left, the pool counts %u", nodes, R32(l->pool + l->pool_n));
    CHECK(s_draws > 500 && !s_dead_draws && same * 2u + over * 0u == s_draws, "%u draws, every second pass takes the record of the first; %u without a sound record", s_draws, s_dead_draws);
    CHECK(!paused_changed, "a paused frame keeps the pieces and takes in new ones (%u did not)", paused_changed);
    if (trail) CHECK(!planes == !s_calls[2] && (hang == 2) == (s_calls[3] > 0) && !hang == !s_calls[4], "the game was asked for the plane %u, a place %u, what it hangs on %u times", s_calls[2], s_calls[3], s_calls[4]);
}
static void reuse(void)
{
    printf("an address used again\n");
    const uint32_t e = 0x108000u, d = e + 0x400u;
    memset(vm_base + e, 0, 0x1000); definition(d, 0); W32(e + 0x14, d);
    camera(1000, 0, 0);
    const uint32_t n = node_make(&s_streak, e); ask(&s_streak, n, 20); call(FN_S_STEP, e, 0);
    const uint32_t had = R32(n + 0x1C);
    W32(e + 0x60, 0); W32(e + 0x64, 0);                                         /* the emitter is taken away without a word */
    W32(n, R32(0xA80020u + 0x34)); W32(0xA80020u + 0x34, n); W32(0xA80020u + 0x50, R32(0xA80020u + 0x50) - 1u);
    const uint32_t m = node_make(&s_streak, e); ask(&s_streak, m, 3); call(FN_S_STEP, e, 0);
    CHECK(m == n && had == 20 && R32(m + 0x1C) == 3, "20 pieces, taken away, 3 new ones at the same address: %u", R32(m + 0x1C));
    uint32_t left = 0;
    for (uint32_t f = 0; f < 400; f++) { camera(2000 + f * 24, 0, 0); (void)call(FN_S_STEP, 0x109000u, 0); }
    for (uint32_t i = 0; i < NTAB; i++) left += s_nodes.tab[i].ea != 0;
    CHECK(!left && !s_nodes.nused, "what nobody asks for is forgotten: %u left", left);
}
static void garbage(void)
{
    printf("garbage in the definitions, the births and the camera\n");
    s_dead_draws = s_draws = 0; s_broken = 0;
    static const uint32_t odd[6] = { 0x7FC00000u, 0x7F800000u, 0xFF800000u, 0x7F7FFFFFu, 0x00000001u, 0xFFFFFFFFu };
    uint32_t boxes = 0;
    for (uint32_t round = 0; round < 600; round++) {
        pools(); s_nodes.frame += 1000; for (int k = 0; k < 256; k++) fx_sweep(&s_nodes);
        const layout* l = round & 1 ? &s_trail : &s_streak; const int trail = round & 1;
        const uint32_t e = 0x10A000u, d = e + 0x400u;
        memset(vm_base + e, 0, 0x1000); definition(d, trail); W32(e + 0x14, d); W32(e + 0x34, e + 0x800u);
        for (int k = 0; k < 8; k++) { const uint32_t at = rnd() % (trail ? 0x160u : 0x130u) & ~3u; if (at < 0xD0u || at > 0xD8u) W32(d + 0x10u + at, rnd() & 1 ? odd[rnd() % 6u] : rnd() << 8 ^ rnd()); }
        if (trail) W32(d + 0xD0, 0);
        const uint32_t n = node_make(l, e);
        for (uint32_t f = 0; f < 12; f++) {
            camera(9000 + round * 100 + f * 30, 0, 1);
            if (f < 4 && R32(e + 0x60u) == n) { ask(l, n, 5); const uint32_t b = R32(n + l->births); for (int k = 0; k < 3; k++) { const uint32_t at = rnd() % 0x100u & ~3u; if (trail || (at != 0x80u && at != 0x40u)) W32(b + at, odd[rnd() % 6u]); } }
            if (!(rnd() % 4u)) W32(FX_FRAME + (rnd() % 0x11Cu & ~3u), odd[rnd() % 6u]);
            call(trail ? FN_T_STEP : FN_S_STEP, e, 0);
            if (R32(e + 0x60u) == n && R32(n + l->have)) { for (int q = 0; q < 6; q++) boxes += !(fabsf(RF(n + 4u * q)) < 1e31f) || (R32(n + 4u * q) & 0x7F800000u) == 0x7F800000u; call(trail ? FN_T_DRAW : FN_S_DRAW, n, 0); }
        }
    }
    CHECK(s_draws > 1000 && !s_dead_draws && !boxes && !s_broken, "%u draws: %u without a sound record, %u boxes that are none", s_draws, s_dead_draws, boxes);
}
int main(void)
{
    vm_base = (uint8_t*)calloc(1, GUEST); memset(g_ppu_st_pmap, 1, sizeof g_ppu_st_pmap);
    s_nohook = FN_T_KEEP; inf2_trails_install();
    CHECK(!s_nhooks, "a slot is missing: no hook at all");
    s_nohook = 0; inf2_trails_install();
    CHECK(s_nhooks == 6, "six hooks");
    pools();
    run(&s_streak, "streaks", 0, 0);
    run(&s_trail, "trails in the world", 0, 0);
    run(&s_trail, "trails on a bone, a plane below", 1, 1);
    run(&s_trail, "trails on an object", 2, 0);
    pools(); reuse();
    garbage();
    printf("%s: %d failed\n", s_bad ? "FAILED" : "PASSED", s_bad);
    return s_bad != 0;
}
