/* PS3_PC_ARRIVE_AHEAD through the whole draw engine (test_rsx_arrive.c tests the thread alone): blocks arrive, are drawn in two
 * passes for five pictures, leave, and other ones come to the same address. The backend here writes down what every draw draws:
 * each index's vertex, resolved. With the switch and without it that must be the same; with it the very first picture of a block
 * must come from kept buffers. test_rsx_arrive_engine_win.py runs both and compares. Usage: <log file> */
#define main delta_main
#include "test_rsx_draw_delta.c"
#undef main

enum { POOL = 0x00A780C8, TBL = 0x00B00000, CLS = 0x00B10000, MAINC = 0x00200000, MAINSZ = 0x40000, GPUOFF = 0x00400000, GPUSZ = 0x200000, NM = 48 };
static void w32(u32 ea, u32 v) { put_be32(vm_base + ea, v); }
static void w16(u32 ea, u32 v) { vm_base[ea] = (u8)(v >> 8); vm_base[ea + 1] = (u8)v; }

/* ---- the backend: buffers kept with their bytes ---- */
static struct { u8* p; u32 n; } s_b[1u << 16];
static u32 s_nb = 1, s_kept, s_staged;
static u32 k_create(void* u, const void* d, u32 n) { (void)u; if (s_nb == 1u << 16) return 0; s_b[s_nb].p = (u8*)malloc(n); s_b[s_nb].n = n; memcpy(s_b[s_nb].p, d, n); return s_nb++; }
static void k_release(void* u, u32 h) { (void)u; free(s_b[h].p); s_b[h].p = NULL; }
static void k_note(rsx_topology t, const u8* v, u32 nv, u32 stride, const u32* idx, u32 ni)
{
    u64 h = 1469598103934665603ull; int bad = !v || !idx;
    for (u32 i = 0; i < ni && !bad; i++) { if (idx[i] >= nv) { bad = 1; break; } h = (h ^ h64(v + (size_t)idx[i] * stride, stride)) * 1099511628211ull; }
    logf_("draw %d stride %u indices %u %016llX%s\n", (int)t, stride, ni, (unsigned long long)h, bad ? " BAD" : "");
}
static void k_draw(void* u, rsx_topology t, const void* v, u32 nv, u32 st, const u32* idx, u32 ni) { (void)u; s_staged++; k_note(t, v, nv, st, idx, ni); }
static void k_draw_vbuf(void* u, rsx_topology t, u32 vb, u32 nv, u32 st, const u32* idx, u32 ni) { (void)u; s_staged++; k_note(t, (u64)nv * st <= s_b[vb].n ? s_b[vb].p : NULL, nv, st, idx, ni); }
static void k_draw_ib(void* u, rsx_topology t, u32 vb, u32 nv, u32 st, u32 ib, u32 ni)
{ (void)u; s_kept++; k_note(t, (u64)nv * st <= s_b[vb].n ? s_b[vb].p : NULL, nv, st, ni * 4u <= s_b[ib].n ? (const u32*)s_b[ib].p : NULL, ni); }
static u32 k_quiet_create(void* u, const char* a, const char* b, const rsx_be_render_state* r, const rsx_vertex_layout_plan* l, u32 s, rsx_be_format f, u32 c)
{ (void)u; (void)a; (void)b; (void)r; (void)l; (void)s; (void)f; (void)c; return s_next++; }

typedef struct { u32 rec, count, ix, pos, col; } mesh;
static mesh M[NM];
static void state(u32 v) { w32(TBL + 0x1000 + 0x80, v); }
static void game(const u8* vpa, const u8* vpb)
{
    w32(POOL, 1); w32(POOL + 0x14, 0x98); w32(POOL + 0x20, TBL); w32(TBL, TBL + 0x1000); w32(TBL + 4, 0);
    const u32 e = TBL + 0x1000, T = TBL + 0x2000, c = T + 0x40;
    w32(e, 0x5041434B); w32(e + 0x84, TBL + 0x3000); w32(e + 0x88, T); w32(T + 0x18, c); w32(T + 0x1C, 2);
    w32(c, 0); w32(c + 4, MAINSZ); w32(c + 12, MAINC); w32(c + 0x1C, 0x101); w32(c + 0x20, GPUSZ); w32(c + 0x28, GUEST_LOCAL_EA + GPUOFF);
    const u32 S = CLS, sets = CLS + 0x100, ptrs = CLS + 0x200;
    memset(vm_base + sets, 0xFF, 21); vm_base[sets] = 0; vm_base[sets + 16] = 1;
    w32(S + 76, sets); w32(S + 92, ptrs);
    for (u32 p = 0; p < 2; p++) {
        const u32 co = CLS + 0x1000 + 0x1000 * p, I = co + 0x100, V = co + 0x300, vp = co + 0x400, sl = co + 0x500, t0 = co + 0x520, t1 = co + 0x540, n = p ? 1 : 2;
        w32(ptrs + 4 * p, co); w32(co + 8, V); w32(co + 0x38, I); w32(V + 32, vp); w32(V + 0x58, sl); w32(V + 0x5C, n);
        w32(sl, t0); w32(sl + 4, t1);
        vm_base[t0] = 1; vm_base[t1] = 1; vm_base[t1 + 1] = 4; vm_base[t1 + 9] = 4; vm_base[t1 + 10] = 4; vm_base[t1 + 12] = 4; vm_base[t1 + 13] = 3;
        const u32 L = I + 0xD8; vm_base[L] = (u8)n; vm_base[L + 2] = 3; vm_base[L + 18] = 1;
        w16(vp, n); w32(vp + 16, 32);
        for (u32 i = 0; i < 4 * n; i++) { u32 w; memcpy(&w, (p ? vpb : vpa) + 4 * i, 4); w32(vp + 32 + 4 * i, w); }
    }
}
static void block(void)
{
    memset(vm_base + MAINC, 0, MAINSZ);
    u32 q = 64 * rnd(9);
    for (u32 i = 0; i < NM; i++) {
        mesh* x = &M[i];
        const u32 mat = MAINC + 0x100 * i, nv = 3 + rnd(300), lo = rnd(3), g8 = GUEST_LOCAL_EA + GPUOFF;
        x->rec = mat + 0x40; x->count = 3 * (nv / 2 + 1 + rnd(60));
        w32(mat, 0x1E06); w32(mat + 4, mat + 0x10); w32(mat + 0x28, CLS); w32(mat + 0x2C, 0);
        x->pos = GPUOFF + q; for (u32 k = 0; k < 3 * nv; k++) w32(g8 + q + 4 * k, f2u((float)rnd(4000) / 1000.0f - 2.0f)); q += 12 * nv;
        x->col = GPUOFF + q; for (u32 k = 0; k < 4 * nv; k++) vm_base[g8 + q + k] = (u8)rnd(256); q += 4 * nv;
        x->ix = GPUOFF + q; for (u32 k = 0; k < x->count; k++) w16(g8 + q + 2 * k, k ? lo + rnd(nv - lo) : nv - 1); q = (q + 2 * x->count + 15) & ~15u;
        w16(x->rec + 4, x->count / 3); w32(x->rec + 8, mat); w32(x->rec + 0x38, x->pos); w32(x->rec + 0x3C, x->col); w32(x->rec + 0x44, x->ix); w32(x->rec + 0x48, nv);
    }
}
static void picture(void)
{
    for (u32 p = 0; p < 2; p++) {
        m(0x1EA0, p ? 16u : 0u);
        for (u32 i = 0; i < NM; i++) {                    /* as job 204 writes it */
            const mesh* x = &M[i];
            m(0x1740, 0x0C32); m(0x1740 + 12, 0x0444); m(0x1680, x->pos); m(0x1680 + 12, x->col);
            m(0x181C, x->ix); m(0x1820, 0x10); m(0x1808, 5);
            u32 k = 0;
            for (; k < x->count >> 8; k++) m(0x1824, 0xFF000000u + 256u * k);
            if (x->count & 255u) m(0x1824, ((x->count & 255u) - 1u) << 24 | 256u * k);
            m(0x1808, 0);
        }
    }
    rsx_draw_engine_present();
}
int main(int argc, char** argv)
{
    if (argc < 2) return 2;
    vm_base = (u8*)VirtualAlloc((void*)(uintptr_t)0x300000000ull, GUEST_BYTES, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!vm_base) return 2;
    ppu_vm_size = GUEST_BYTES;
    rsx_draw_backend be = g_rec;
    be.vbuf_create = k_create; be.vbuf_release = k_release; be.draw = k_draw; be.draw_vbuf = k_draw_vbuf; be.draw_vbuf_ib = k_draw_ib; be.draw_vbuf_ib_again = k_draw_ib;
    be.pipeline_create = k_quiet_create;
    rsx_draw_engine_set_backend(&be);
    if (rsx_draw_engine_init(1280, 720)) return 2;
    u8 vpa[32], vpb[16];
    rsx_test_vp_mov_out(vpa + 0, 0, RSX_TEST_VP_SWZ_IDENT, 0, 0); rsx_test_vp_mov_out(vpa + 16, 3, RSX_TEST_VP_SWZ_IDENT, 1, 1); rsx_test_vp_mov_out(vpb, 0, RSX_TEST_VP_SWZ_IDENT, 0, 1);
    upload_vp(0, vpa, 2); upload_vp(16, vpb, 1);
    rsx_test_fp_mov_r0_col0(vm_base + GUEST_LOCAL_EA + FP_A_LOCAL, RSX_TEST_FP_SWZ_IDENT);
    surface(RT_A_LOCAL); material(0);
    game(vpa, vpb); block(); picture();                   /* (the first draw starts the thread) */
    s_len = 0;
    u32 first = 0, all = 0, seed = s_rng;
    for (u32 r = 0; r < 24; r++) {
        state(1); for (u32 i = 0; i < 20; i++) rsx_draw_engine_present();
        Sleep(60); for (u32 i = 0; i < 20; i++) rsx_draw_engine_present();
        const int again = r % 3 == 2 && r % 6 != 5;            /* the same block once more: its buffers may still be there */
        if (again) s_rng = seed; else seed = s_rng;
        block(); state(3);
        Sleep(r % 6 == 5 ? rnd(30) : 120);                 /* sometimes shown before it is ready */
        for (u32 f = 0; f < 5; f++) {
            s_kept = s_staged = 0;
            logf_("round %u picture %u\n", r, f);
            if (f == 3 && r % 4 == 1) w32(GUEST_LOCAL_EA + M[r].pos, f2u(0.25f)), w16(GUEST_LOCAL_EA + M[r + 1].ix + 2, 2);   /* written over while it is shown */
            picture();
            if (!f && r % 6 != 5 && !again) { first += s_kept; all += s_kept + s_staged; }
        }
    }
    FILE* f = fopen(argv[1], "wb"); if (!f) return 2;
    fwrite(s_log, 1, s_len, f); fclose(f);
    for (u32 i = 0; i < 200; i++) rsx_draw_engine_present();
    Sleep(60);
    printf("first pictures: %u of %u draws from kept buffers\n", first, all);
    return 0;
}
