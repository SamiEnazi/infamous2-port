/*
 * inf2_arcs.c (pc/arcs) on fake guest memory: bursts begun, stepped, handed to passes, drawn, paused and given back; garbage as
 * settings. No game.
 *     python -I ../../video/tests/test_pc_arcs_win.py
 */
#include "../inf2_arcs.c"
#include "fx_fake_guest.h"
volatile int g_pc_fp_body;                                /* pc_fp.c: not from his eyes here */
int  pc_fp_arc(uint32_t e, uint32_t node) { (void)e; (void)node; return 0; }
void pc_fp_arc_box(float lo[3], float hi[3]) { (void)lo; (void)hi; }
void pc_fp_arc_lead(float (*row)[4], uint32_t arcs, uint32_t rows) { (void)row; (void)arcs; (void)rows; }

void inf2_trails_install(void) {}
int wc_on(void) { return 0; }
float wc_alpha(uint32_t o) { (void)o; return 1; }
uint32_t wc_serial(uint32_t o) { (void)o; return 0; }
static uint32_t s_freed, s_passed, s_draws, s_bad_draws, s_wrong, s_words;
int inf2_gfx_ops(uint32_t ctx, const uint32_t* ops, uint32_t n, uint32_t need, uint32_t words)
{
    (void)ctx; (void)need; (void)words;
    if (s_words) return 0;                                                      /* no recorder: PS3 words */
    s_draws++;
    uint32_t a = 0, b = 0; static float rec[PC_REC_ROWS][4], v[PC_ARC_MAX * PC_ARC_WVERTS][16]; static const int8_t slot[4] = { 0, 1, 2, 3 };
    const uint32_t id = n > 3 ? ops[3] : 0;
    if (pc_arcs_counts(id, &a, &b) != PC_REC_ARCS || !(a + b)) { s_bad_draws++; return 1; }
    const uint32_t rows = pc_arcs_take(id, rec, PC_REC_ROWS), nv = pc_arcs_eval((const float (*)[4])rec, rows, slot, 4, v[0], PC_ARC_MAX * PC_ARC_WVERTS);
    if (nv != pc_rec_verts(PC_REC_ARCS, a, b)) { s_bad_draws++; return 1; }
    for (uint32_t i = 0; i < nv; i++) for (int q = 0; q < 16; q++) if (!(fabsf(v[i][q]) < 1e30f)) { s_bad_draws++; return 1; }
    return 1;
}
static void f_end(ppu_context* c) { const uint32_t p = (uint32_t)c->gpr[4], d = (uint32_t)c->gpr[5], far = ((uint32_t)c->gpr[3] & 0xFFu) >= 0xD0u; WF(p, far ? 8.0f : 0.0f); WF(p + 4, 1); WF(p + 8, 0); WF(d, 1); WF(d + 4, 0); WF(d + 8, 0); }
static void f_free(ppu_context* c)
{
    const uint32_t e = (uint32_t)c->gpr[3], n = (uint32_t)c->gpr[4]; s_freed++;
    uint32_t at = e + 0x148u; while (R32(at) && R32(at) != n) at = R32(at) + 0x190u;
    if (!R32(at)) { s_wrong++; return; }
    W32(at, R32(n + 0x190u));
}
static void f_world(ppu_context* c) { const uint32_t o = (uint32_t)c->gpr[3]; memset(vm_base + o, 0, 64); for (uint32_t k = 0; k < 4; k++) WF(o + 20 * k, 1); }
static void f_vari(ppu_context* c) { c->gpr[3] = 3; }
static void f_pass(ppu_context* c)
{
    s_passed++; s_wrong += c->lr != LR_PASS || R32((uint32_t)c->gpr[6]) != 3u;
    const uint32_t node = (uint32_t)c->gpr[8], b = (uint32_t)c->gpr[9];
    for (uint32_t k = 0; k < 3; k++) s_wrong += R32(b + 4 * k) != R32(node + 4 * k) || R32(b + 0x10 + 4 * k) != R32(node + 0xC + 4 * k);
    const uint64_t sp = c->gpr[1], lr = c->lr;
    c->gpr[3] = node; hook_draw(c, NULL);
    s_wrong += c->gpr[1] != sp || c->lr != lr;
}
static void f_room(ppu_context* c) { const uint32_t x = (uint32_t)c->gpr[3]; W32(x + 8, R32(x)); }
void* ps3_module_ppu_fn(uint32_t a)
{
    switch (a) { case FN_END: return (void*)f_end; case FN_FREE: return (void*)f_free; case FN_WORLD: return (void*)f_world; case FN_VARI: return (void*)f_vari; case FN_PASS: return (void*)f_pass; case FN_ROOM: return (void*)f_room; }
    s_wrong++; return NULL;
}
enum { EM = 0x100000, DEF = 0x100400, ACT = 0x100800, PASS = 0x100C00, NODES = 0x120000 };
static void definition(void)
{
    const uint32_t A = DEF + 0x10u - 0x140u, B = DEF + 0x130u - 0x1E0u;
    memset(vm_base + EM, 0, 0x1000); W32(EM + 0x14, DEF); W32(EM + 0x34, ACT); W32(PASS + 0x288, 1);
    WF(A + 0x164, 0.2f); WF(A + 0x170, 1); WF(A + 0x17C, 100); WF(A + 0x180, 200); WF(A + 0x19C, 0.1f); WF(A + 0x1A0, 0.4f); WF(A + 0x1B0, 10);
    WF(B + 0x1E0, 1); WF(B + 0x1FC, 0.3f); WF(B + 0x208, 0.2f); WF(B + 0x20C, 0.6f); WF(B + 0x210, 0.5f); WF(B + 0x214, 1); WF(B + 0x218, 0.1f); WF(B + 0x21C, 0.4f); WF(B + 0x220, 0.5f); WF(B + 0x224, 1);
    WF(B + 0x260, 0.5f); WF(B + 0x264, 1); WF(B + 0x268, 0.1f); WF(B + 0x26C, 0.9f); WF(B + 0x270, 0.5f); WF(B + 0x27C, 1); W32(B + 0x2A0, 0xFFFFFFFFu); ppu_lean_st8(B + 0x2C1, 1);
}
static void burst(uint32_t n, uint32_t arcs, uint32_t now)
{
    memset(vm_base + n, 0, 0x1A0); W32(n + 0xA4, now); W32(n + 0xC0, EM); W32(n + 0xBC, arcs << 16); W32(n + 0x198, 0xFF000000u); WF(n + 0x8C, 0.9f); WF(n + 0x90, 0.5f);
    W32(n + 0x190, R32(EM + 0x148)); W32(EM + 0x148, n);
}
int main(void)
{
    vm_base = (uint8_t*)calloc(1, GUEST); memset(g_ppu_st_pmap, 1, sizeof g_ppu_st_pmap);
    s_nohook = FN_KEEP; inf2_arcs_install();
    CHECK(!s_nhooks, "a slot is missing: no hook at all");
    s_nohook = 0; inf2_arcs_install();
    CHECK(s_nhooks == 4, "four hooks");
    W32(P_GCM, 0x500000u); W32(0x500000u, 0x500100u); W32(0x500100u, 0x510000u); W32(0x500104u, 0x511000u); W32(0x500108u, 0x510000u);
    definition();
    uint32_t now = 40000, made = 0, lit = 0, dead = 0, n;
    for (uint32_t f = 0; f < 800; f++) {
        now += 6 + rnd() % 30; camera(now, 0, f & 1);
        if (f < 700 && !(f % 10u)) burst(NODES + (made++ % 64u) * 0x200u, 1 + rnd() % 6u, now);
        s_words = f > 400 && f < 500;
        if (f % 50u == 49u) call(FN_KEEP, EM, 0);
        else { const uint32_t r = call(FN_STEP, EM, 0); s_wrong += r != (R32(EM + 0x148) != 0); }
        for (n = R32(EM + 0x148); n; n = R32(n + 0x190)) { lit += R8(n + 0xBC) != 0; dead += !R8(n + 0xBB); s_wrong += R32(n + 0xBC) >> 16 & 255u; }
        call(FN_HAND, EM, PASS); call(FN_HAND, EM, PASS);
    }
    CHECK(s_freed == made && !R32(EM + 0x148) && !s_wrong && !s_broken, "%u bursts begun, %u given back, %u and %u wrong", made, s_freed, s_wrong, s_broken);
    CHECK(s_draws > 500 && !s_bad_draws && s_passed >= s_draws && lit > 100, "%u handed over, %u drawn from a record, %u without a sound one; lit in %u", s_passed, s_draws, s_bad_draws, lit);
    static const uint32_t odd[6] = { 0x7FC00000u, 0x7F800000u, 0xFF800000u, 0x7F7FFFFFu, 0x00000001u, 0xFFFFFFFFu };
    s_draws = s_bad_draws = 0; s_words = 0; uint32_t boxes = 0;
    for (uint32_t round = 0; round < 600; round++) {
        definition(); burst(NODES + 0x10000u, 4, now);
        for (int k = 0; k < 8; k++) { const uint32_t at = rnd() % 0x200u & ~3u; if (at < 0xC0u || at > 0xD0u) W32(DEF + 0x10u + at, rnd() & 1 ? odd[rnd() % 6u] : rnd() << 8 ^ rnd()); }
        W32(DEF + 0xD0, 0);
        for (int k = 0; k < 3; k++) W32(NODES + 0x10000u + 0x80u + (rnd() % 0x30u & ~3u), odd[rnd() % 6u]);
        for (uint32_t f = 0; f < 8; f++) {
            now += 24; camera(now, 0, 1);
            if (!(rnd() % 4u)) W32(FX_FRAME + (rnd() % 0x11Cu & ~3u), odd[rnd() % 6u]);
            call(FN_STEP, EM, 0);
            if ((n = R32(EM + 0x148)) != 0) for (int q = 0; q < 10; q++) boxes += (R32(n + (q < 6 ? 4u * q : 0x94u + 4u * (q - 6))) & 0x7F800000u) == 0x7F800000u;
            call(FN_HAND, EM, PASS);
        }
        W32(EM + 0x148, 0);
    }
    CHECK(s_draws > 300 && !s_bad_draws && !boxes, "garbage as settings: %u draws, %u without a sound record, %u boxes or lights that are none", s_draws, s_bad_draws, boxes);
    printf("%s: %d failed\n", s_bad ? "FAILED" : "PASSED", s_bad);
    return s_bad != 0;
}
