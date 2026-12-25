/* (city) The city on the real GPU, without the game: this backend and draw engine (headless), a made-up guest memory with
 * three shapes, four textures and hand-made programs, 160 placed objects in the picture and in a shadow map.
 *
 *   1  the old path draws them all, as lists job 204 would write; that picture is what the city's has to be
 *   2  the city is told of them; the old path's draws teach it their materials; it takes them over
 *   3  nothing is left to the old path, and the picture is the same, pixel by pixel (a rounding at an edge aside)
 *   4  a texture's memory changes: the old path has the objects back, the new picture is learned, the city has them again
 *   5  objects leave, others come; again the same picture as the old path's
 *   6  the depths: what the city drew, drawn once more by the old path only where the depth is the very same. One that is a
 *      step off flickers where two surfaces lie close (a freight car's door and the light panel behind it, issue 210)
 *
 * Built and run by test_pc_city_vk_win.py: with one texture table and without (PS3_VK_BINDLESS=0), with the backend on its
 * own thread and without. PS3RECOMP_VK_DEVICE picks the GPU. */
#include "../rsx_vulkan_backend.c"
#include "../rsx_test_programs.h"
#include "ps3emu/ps3_pcr.h"
#include <math.h>

u8* vm_base;
extern void rsx_pcr_exec_list_here(u32 id);
extern uint32_t rsx_pcr_list_submit(const uint32_t* ops, uint32_t nwords, uint32_t ndraws);

static int s_bad, s_ok;
#define CHECK(c, ...) do { if (c) { s_ok++; printf("[PASS] "); } else { s_bad++; printf("[FAIL] "); } printf(__VA_ARGS__); printf("\n"); fflush(stdout); } while (0)

/* ---- pc_city_src.c is not here: its two entry points, and the geometry by hand ---- */
static struct pc_city_memory s_mem; static int s_mem_have;
void pc_city_set_memory(const struct pc_city_memory* m) { s_mem_have = m != NULL; if (m) s_mem = *m; }
int  pc_city_src_start(void) { return 1; }

/* ---- guest memory (main): shapes at VTX, indices at IDX, textures at TEX, the fragment programs at FP ---- */
enum { GUEST = 64 << 20, VTX = 0x100000, IDX = 0x180000, QUAD = 0x1F0000, TEX = 0x200000, FPM = 0x300000, FPS = 0x300100, W = 640, H = 480, SW = 1024 };
static u32 fu(float f) { u32 u; memcpy(&u, &f, 4); return u; }
static void w32be(u32 ea, u32 v) { v = __builtin_bswap32(v); memcpy(vm_base + ea, &v, 4); }
static void w16be(u32 ea, u32 v) { vm_base[ea] = (u8)(v >> 8); vm_base[ea + 1] = (u8)v; }
static void M(u32 m, u32 v) { rsx_draw_engine_method(m, v); }
static void MF(u32 m, float f) { M(m, fu(f)); }

/* one instruction of a vertex program (rsx_vp_decompiler.c's field table). dst: an output, or a temporary with tmp */
static u32 src_c(void) { return 3u | RSX_TEST_VP_SWZ_IDENT; }
static u32 src_t(u32 r) { return rsx_test_vp_src(1u, r, RSX_TEST_VP_SWZ_IDENT); }
static u32 src_v(u32 x, u32 y, u32 z, u32 w) { return rsx_test_vp_src(2u, 0, RSX_TEST_VP_SWZ(x, y, z, w)); }
static void vp_ins(u8* p, u32 op, int tmp, u32 dst, u32 input, u32 con, u32 a, u32 b, u32 c, int end)
{
    const u32 d0 = (tmp ? dst : 0x3Fu) << 15 | (tmp ? 0u : 1u << 30);
    const u32 d1 = a >> 9 | input << 8 | con << 12 | op << 22;
    const u32 d2 = c >> 11 | b << 6 | (a & 0x1FFu) << 23;
    const u32 d3 = (end ? 1u : 0u) | (tmp ? 0x1Fu : dst) << 2 | 0x3Fu << 7 | 0xFu << 13 | (c & 0x7FFu) << 21;
    rsx_test_put_le32(p, d0); rsx_test_put_le32(p + 4, d1); rsx_test_put_le32(p + 8, d2); rsx_test_put_le32(p + 12, tmp ? d3 : d3);
}
static u8 s_vprog[2][8 * 16]; static u32 s_vprogn[2];
static void programs(void)
{
    for (int sh = 0; sh < 2; sh++) {
        u8* p = s_vprog[sh]; u32 n = 0; const u32 id = src_t(0);
        vp_ins(p + 16 * n++, 2u, 1, 0, 0, 1, src_v(1, 1, 1, 1), src_c(), id, 0);         /* MUL r0, v0.y, c1     */
        vp_ins(p + 16 * n++, 4u, 1, 0, 0, 0, src_v(0, 0, 0, 0), src_c(), src_t(0), 0);   /* MAD r0, v0.x, c0, r0 */
        vp_ins(p + 16 * n++, 4u, 1, 0, 0, 2, src_v(2, 2, 2, 2), src_c(), src_t(0), 0);   /* MAD r0, v0.z, c2, r0 */
        vp_ins(p + 16 * n++, 3u, 0, 0, 0, 3, src_t(0), id, src_c(), sh);                 /* ADD o0, r0, c3       */
        if (!sh) {
            vp_ins(p + 16 * n++, 1u, 0, 1, 0, 4, src_c(), id, id, 0);                    /* MOV o1, c4           */
            rsx_test_vp_mov_out(p + 16 * n++, 8, RSX_TEST_VP_SWZ_IDENT, 7, 1);           /* MOV o7, v8           */
        }
        s_vprogn[sh] = n;
    }
    /* TEX r0, TC0, unit 3; TEX r1, TC0, unit 7; MUL r0, r0, COL0; MUL r0, r0, r1; MUL r0, r0, {1, .5, .75, 1} */
    u8* f = vm_base + FPM;
    const u32 all = RSX_TEST_FP_MASK_XYZW, T = RSX_TEST_FP_SWZ_IDENT, mul = RSX_TEST_FP_OPC(2);
    rsx_test_fp_instr(f, RSX_TEST_FP_OPC(RSX_TEST_FP_OP_TEX) | all | RSX_TEST_FP_INSRC_TC0 | RSX_TEST_FP_TEXU(3), 1u | T);
    rsx_test_fp_instr(f + 16, RSX_TEST_FP_OPC(RSX_TEST_FP_OP_TEX) | all | RSX_TEST_FP_INSRC_TC0 | RSX_TEST_FP_TEXU(7) | RSX_TEST_FP_OUTREG(1), 1u | T);
    rsx_test_fp_instr(f + 32, mul | all | RSX_TEST_FP_INSRC_COL0, 0u | T); rsx_test_fp_put_word(f + 40, 1u | T);
    rsx_test_fp_instr(f + 48, mul | all, 0u | T); rsx_test_fp_put_word(f + 56, 0u | 1u << 2 | T);
    rsx_test_fp_instr(f + 64, mul | all | RSX_TEST_FP_END, 0u | T); rsx_test_fp_put_word(f + 72, 2u | T);
    rsx_test_fp_put_word(f + 80, fu(1.0f)); rsx_test_fp_put_word(f + 84, fu(0.5f)); rsx_test_fp_put_word(f + 88, fu(0.75f)); rsx_test_fp_put_word(f + 92, fu(1.0f));
    /* MOV r0, {.25, .5, .75, 1} */
    f = vm_base + FPS;
    rsx_test_fp_instr(f, RSX_TEST_FP_OPC(1) | all | RSX_TEST_FP_END, 2u | T);
    rsx_test_fp_put_word(f + 16, fu(0.25f)); rsx_test_fp_put_word(f + 20, fu(0.5f)); rsx_test_fp_put_word(f + 24, fu(0.75f)); rsx_test_fp_put_word(f + 28, fu(1.0f));
}

/* ---- the shapes: a box, a flat plate, a thin tower ---- */
static struct { u32 nv, ni, vea, iea; float lo[3], hi[3]; struct { u32 vtx, idx; } at; } s_shape[3];
static void box(int k, const float lo[3], const float hi[3], u32* vat, u32* iat)
{
    static const u8 face[6][4] = { { 0, 2, 3, 1 }, { 4, 5, 7, 6 }, { 0, 1, 5, 4 }, { 2, 6, 7, 3 }, { 0, 4, 6, 2 }, { 1, 3, 7, 5 } };
    s_shape[k].vea = VTX + *vat; s_shape[k].iea = IDX + *iat; s_shape[k].nv = 24; s_shape[k].ni = 36;
    memcpy(s_shape[k].lo, lo, 12); memcpy(s_shape[k].hi, hi, 12);
    for (u32 f = 0; f < 6; f++) for (u32 c = 0; c < 4; c++) {
        const u32 v = face[f][c], ea = s_shape[k].vea + 20u * (4u * f + c);
        w32be(ea, fu(v & 1u ? hi[0] : lo[0])); w32be(ea + 4, fu(v & 2u ? hi[1] : lo[1])); w32be(ea + 8, fu(v & 4u ? hi[2] : lo[2]));
        w32be(ea + 12, fu(c == 1 || c == 2 ? 2.0f : 0.0f)); w32be(ea + 16, fu(c >= 2 ? 2.0f : 0.0f));
    }
    for (u32 f = 0; f < 6; f++) {                       /* the front of every face is outside */
        static const u8 q[2][6] = { { 0, 1, 2, 0, 2, 3 }, { 0, 2, 1, 0, 3, 2 } };
        float p[4][3], n[3], c = 0;
        for (u32 j = 0; j < 4; j++) for (u32 x = 0; x < 3; x++) p[j][x] = face[f][j] >> x & 1u ? hi[x] : lo[x];
        for (u32 x = 0; x < 3; x++) { const u32 y = (x + 1u) % 3u, z = (x + 2u) % 3u; n[x] = (p[1][y] - p[0][y]) * (p[2][z] - p[0][z]) - (p[1][z] - p[0][z]) * (p[2][y] - p[0][y]);
                                      c += n[x] * (p[0][x] - 0.5f * (lo[x] + hi[x])); }
        for (u32 i = 0; i < 6; i++) w16be(s_shape[k].iea + 2u * (6u * f + i), 4u * f + q[c < 0][i]);
    }
    *vat += 24u * 20u; *iat += 80u;
}
static u32 s_tex = TEX;                 /* where the game has its textures now */
static void texture(u32 t, u32 seed)
{
    for (u32 y = 0; y < 16; y++) for (u32 x = 0; x < 16; x++)
        w32be(s_tex + 0x1000u * t + 64u * y + 4u * x, 0xFF000000u | ((x * 13u + seed * 37u) & 255u) << 16 | ((y * 14u + 32u) & 255u) << 8 | (((x ^ y) & 4u) ? 230u : 60u + 9u * seed));
}

/* ---- the objects ---- */
#define NOBJ 160u
#define ENTRY(i) (0x20000000u + 16u * (i))
#define JOB(p) (0x30000000u + 0x1000u * (p))
static struct { float world[4][3]; u32 shape, mat, stencil, inst; int here, city; float nr, fr; } s_obj[NOBJ];
static int s_cullface;
static const float k_col[4][4] = { { 1, 1, 1, 1 }, { 1, 0.6f, 0.5f, 1 }, { 0.5f, 1, 0.7f, 1 }, { 0.8f, 0.8f, 1, 1 } };
static u32 s_rnd = 12345u;
static float rr(float a, float b) { s_rnd = s_rnd * 1664525u + 1013904223u; return a + (b - a) * (float)(s_rnd >> 8) / 16777216.0f; }
static void place(u32 i)
{
    const float a = rr(0, 6.28f), k = rr(0.7f, 1.6f), c = cosf(a) * k, s = sinf(a) * k;
    const float m = i % 7u == 3u ? -1.0f : 1.0f;        /* some are mirrored */
    const float w[4][3] = { { c * m, 0, s * m }, { 0, k, 0 }, { -s, 0, c }, { 5000.0f + rr(-420, 420), 100.0f + rr(-60, 60), 7000.0f - rr(60, 900) } };
    memcpy(s_obj[i].world, w, sizeof w);
    s_obj[i].shape = i % 3u; s_obj[i].mat = (i / 3u) % 4u; s_obj[i].stencil = (i % 5u) == 4u ? 0x40u : 0u; s_obj[i].here = 1; s_obj[i].inst = ~0u; s_obj[i].city = 0;
    s_obj[i].nr = i % 11u == 5u ? 300.0f : 0.0f; s_obj[i].fr = i % 11u == 6u ? 500.0f : 3.4e38f;
    if (i % 10u == 9u) {                                /* the one before it once more, a little larger, in another colour, pushed back in the shadow maps only: the
                                                         * picture shows it (sandbags in front of their planks sank behind them, 2026-12-22) */
        memcpy(s_obj[i].world, s_obj[i - 1].world, sizeof w); s_obj[i].shape = s_obj[i - 1].shape; s_obj[i].mat = (s_obj[i - 1].mat + 1u) % 4u;
        for (u32 q = 0; q < 9u; q++) s_obj[i].world[q / 3u][q % 3u] *= 1.02f;
        s_obj[i].stencil = 0x84u; s_obj[i].nr = s_obj[i - 1].nr; s_obj[i].fr = s_obj[i - 1].fr;
    }
}
/* the distance the game measures: to the middle of the shape, in the world */
static int in_range(u32 i, const float eye[3])
{
    float d2 = 0;
    for (int c = 0; c < 3; c++) {
        float p = s_obj[i].world[3][c] - eye[c];
        for (int r = 0; r < 3; r++) p += 0.5f * (s_shape[s_obj[i].shape].lo[r] + s_shape[s_obj[i].shape].hi[r]) * s_obj[i].world[r][c];
        d2 += p * p;
    }
    return d2 >= s_obj[i].nr * s_obj[i].nr && (s_obj[i].fr > 1e18f || d2 < s_obj[i].fr * s_obj[i].fr);
}

/* ---- the two views ---- */
static struct city_cull_view s_view[2];
static void views(void)
{
    for (u32 p = 0; p < 2; p++) {
        struct city_cull_view* v = &s_view[p]; memset(v, 0, sizeof *v);
        v->pass = p; v->cam[0] = v->eye[0] = 5000.0f; v->cam[1] = v->eye[1] = 160.0f; v->cam[2] = v->eye[2] = 7000.0f;
        v->hscale = 1.0f; v->fade_scale = 1.0f; v->offset_factor = 1.0f; v->offset_units = 2000.0f;
        if (!p) {
            const float f = 1.3f, n = 5.0f, F = 4000.0f;
            v->vp[0] = f * (float)H / (float)W; v->vp[5] = f; v->vp[10] = -(F + n) / (F - n); v->vp[11] = -1.0f; v->vp[14] = -2.0f * F * n / (F - n);
            v->flags = CITY_VIEW_OCCLUSION | CITY_VIEW_STENCIL;
        } else {                                        /* from above, straight down */
            v->vp[0] = 1.0f / 500.0f; v->vp[9] = 1.0f / 500.0f; v->vp[13] = 0.95f; v->vp[6] = -1.0f / 400.0f;
            v->vp[15] = 1.0f;
            v->flags = CITY_VIEW_NODEPTHCUT;
        }
    }
}
/* job 204's order of operations: the object relative to the camera, times the pass's matrix. s_zero: rounded toward zero, as the
 * SPU did it and job 204 until v0.7.1 */
static int s_zero;
static void mvp(const struct city_cull_view* v, const float w[4][3], float o[4][4])
{
    const unsigned csr = _mm_getcsr(); if (s_zero) _mm_setcsr(csr | 0x6000u);
    for (int r = 0; r < 4; r++) {
        const float x = w[r][0] - (r == 3 ? v->cam[0] : 0), y = w[r][1] - (r == 3 ? v->cam[1] : 0), z = w[r][2] - (r == 3 ? v->cam[2] : 0);
        for (int c = 0; c < 4; c++) o[r][c] = x * v->vp[c] + y * v->vp[4 + c] + z * v->vp[8 + c] + (r == 3 ? v->vp[12 + c] : 0);
    }
    _mm_setcsr(csr);
}

/* ---- a frame ---- */
static u32 s_ops[1u << 18]; static u32 s_nops, s_ndraw;
static void op(u32 v) { s_ops[s_nops++] = v; }
static void vprogram(u32 p)
{
    M(NV4097_SET_TRANSFORM_PROGRAM_LOAD, 0);
    for (u32 k = 0; k < 4u * s_vprogn[p]; k++) { u32 v; memcpy(&v, s_vprog[p] + 4u * k, 4); M(NV4097_SET_TRANSFORM_PROGRAM + 4u * (k & 31u), v); }
    M(NV4097_SET_TRANSFORM_PROGRAM_START, 0);
}
/* behind a pass's objects: what lies in its depth and stencil becomes visible. The picture: blue where the stencil has 0x40;
 * the shadow map: green where what is there lies behind a plane at a slant */
static void end_pass(u32 p)
{
    static const float I[4][4] = { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 }, { 0, 0, 0, 1 } };
    vprogram(1); M(NV4097_SET_SHADER_PROGRAM, FPS | 2u);
    M(0x1FF0, 1u); M(0x1FF4, 0u); M(0x1740 + 32, 2u); M(0x1740, 2u | 3u << 4 | 12u << 8); M(0x1680, 0x80000000u | QUAD);
    M(0x1EFC, 0); for (u32 k = 0; k < 16; k++) MF(0x1F00 + 4u * k, I[k >> 2][k & 3u]);
    M(0x183C, 0); M(0x0A70, 0); M(0x0A68, 0); M(0x0324, p ? 0x00000100u : 0x00000001u);
    M(0x0A74, p); M(0x0A6C, 0x0201u);
    if (!p) { M(0x0328, 1); M(0x0330, 0x0202u); M(0x0334, 0x40u); M(0x033C, 0x1E00u); M(0x0340, 0x1E00u); M(0x0344, 0x1E00u); }
    M(0x1808, 5u); M(0x1814, 5u << 24); M(0x1808, 0);
}
static void begin_pass(u32 p)
{
    const u32 w = p ? SW : W, h = p ? SW : H;
    M(NV4097_SET_CONTEXT_DMA_COLOR_A, 0xFEED0000u); M(NV4097_SET_CONTEXT_DMA_ZETA, 0xFEED0000u);
    M(NV4097_SET_SURFACE_CLIP_HORIZONTAL, w << 16); M(NV4097_SET_SURFACE_CLIP_VERTICAL, h << 16);
    M(NV4097_SET_SURFACE_FORMAT, 0x148u); M(NV4097_SET_SURFACE_COLOR_TARGET, 1u);
    M(NV4097_SET_SURFACE_PITCH_A, w * 4u); M(NV4097_SET_SURFACE_PITCH_Z, w * 4u);
    M(NV4097_SET_SURFACE_COLOR_AOFFSET, p ? 0x1000000u : 0x400000u); M(NV4097_SET_SURFACE_ZETA_OFFSET, p ? 0x1800000u : 0x800000u);
    M(0x08C0, w << 16); M(0x08C4, h << 16);             /* scissor */
    MF(0x0A20, (float)w * 0.5f); MF(0x0A24, (float)h * 0.5f); MF(0x0A28, 0.5f); MF(0x0A2C, 0);
    MF(0x0A30, (float)w * 0.5f); MF(0x0A34, -(float)h * 0.5f); MF(0x0A38, 0.5f); MF(0x0A3C, 0);
    M(0x0A74, 1); M(0x0A70, 1); M(0x0A6C, 0x0203u);     /* depth: on, written, less or equal */
    M(0x0304, 0); M(0x0310, 0); M(0x0324, p ? 0x00010000u : 0x01010101u);
    M(0x183C, (u32)s_cullface); M(0x1830, 0x0405u); M(0x1834, 0x0901u); M(0x0A68, 0); MF(0x0A78, 1.0f); MF(0x0A7C, 2000.0f);
    M(0x0334, 0);
    M(0x0328, p ? 0u : 1u); M(0x032C, 0xFFu); M(0x0330, 0x0207u); M(0x0334, 0); M(0x0338, 0xFFu); M(0x033C, 0x1E00u); M(0x0340, 0x1E00u); M(0x0344, 0x1E01u);
    M(0x0324, 0x01010101u); M(0x1D90, 0xFF203040u); M(0x1D8C, 0xFFFFFF00u); M(0x1D94, 0xF3u); M(0x0324, p ? 0x00010000u : 0x01010101u);
    vprogram(p);                                        /* the pass's programs and its vertex streams */
    M(NV4097_SET_SHADER_PROGRAM, (p ? FPS : FPM) | 2u); M(NV4097_SET_SHADER_CONTROL, 0x40u);
    M(0x1FF0, p ? 1u : 0x101u); M(0x1FF4, p ? 0u : 1u | 1u << 14);
    M(0x1740, 2u | 3u << 4 | 20u << 8); M(0x1740 + 32, p ? 2u : 2u | 2u << 4 | 20u << 8);
}
static u32 s_smap;                      /* the shadow map's colour target */
static u32 s_left[2], s_all[2];        /* objects left to the old path at the last city frame */
/* the objects first .. first + count - 1 of a pass as one list, those the city has left out; how many are left */
static u32 objects(u32 p, int city, u32 g, u32 first, u32 count)
{
    u32 s_nleft = 0;
    s_nops = 0; s_ndraw = 0;
    for (u32 i = first; i < first + count; i++) {
        if (!s_obj[i].here || (city && pc_city_owns_at(ENTRY(i), p, g))) continue;
        s_nleft++;
        if (!in_range(i, s_view[p].eye)) continue;
        const u32 t = s_obj[i].mat, k = s_obj[i].shape; float m[4][4]; mvp(&s_view[p], s_obj[i].world, m);
        const u32 nr = p ? 3u : 18u, tu = 0x1A00 + 3u * 0x20u, tv = 0x1A00 + 7u * 0x20u;
        op((u32)PCR_OP_REGS << 24 | (1u + 2u * nr)); op(nr);
        op(0x1680); op(0x80000000u | s_shape[k].vea);
        op(0x0334); op(p ? 0u : s_obj[i].stencil & 0xE0u); op(0x0A68); op(p ? s_obj[i].stencil >> 2 & 1u : 0u);         /* (job 204: in the shadow maps only) */
        if (!p) {
            op(0x1680 + 32); op(0x80000000u | (s_shape[k].vea + 12u));
            for (u32 q = 0; q < 2; q++) {
                const u32 b = q ? tv : tu;
                op(b); op(s_tex + 0x1000u * (q ? 4u : t)); op(b + 4); op(2u | 2u << 4 | 0xA5u << 8 | 1u << 16); op(b + 8); op(0x00010101u); op(b + 12); op(0x80000000u);
                op(b + 16); op(0xAAE4u); op(b + 20); op(2u << 16 | 2u << 24); op(b + 24); op(16u << 16 | 16u);
            }
        }
        const u32 nc = p ? 4u : 5u;
        op((u32)PCR_OP_CONST << 24 | (2u + 4u * nc)); op(0); op(nc);
        for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) op(fu(m[r][c]));
        if (!p) for (int c = 0; c < 4; c++) op(fu(k_col[t][c]));
        const u32 want = city && s_obj[i].city ? pc_city_wants(ENTRY(i), p, JOB(p)) : 0u;
        if (want) { op((u32)PCR_OP_CITY << 24 | 2u); op(want - 1u); op(p); }
        op((u32)PCR_OP_DRAW << 24 | 3u); op(s_shape[k].iea); op(0x11u); op(s_shape[k].ni);
        s_ndraw++;
    }
    if (!p) { M(0x1840 + 12, 64u); M(0x1840 + 28, 64u); }   /* the textures' pitch */
    op((u32)PCR_OP_END << 24);
    if (s_ndraw) { const u32 id = rsx_pcr_list_submit(s_ops, s_nops, s_ndraw); if (!id) { printf("[FAIL] a list was refused\n"); s_bad++; } rsx_pcr_exec_list_here(id); }
    return s_nleft;
}
/* city 0: the old path alone, as if there were no city; 1: as the game's frame goes with it */
static void frame(int city)
{
    for (u32 p = 2; p-- > 0;) {
        begin_pass(p);
        u32 g = 0;
        if (city) {
            g = pc_city_cull_take(p);
            if (g) { struct city_cull_view v = s_view[p]; v.generation = g; rsx_draw_engine_city_mark(&v); }
        }
        const u32 s_nleft = objects(p, city, g, 0, NOBJ);
        end_pass(p);
        if (p) { if (s_bt_on) vk_tq_sync(); s_smap = s_eng_bound.rt[0]; }
        if (city) { s_left[p] = s_nleft; s_all[p] = 0; for (u32 i = 0; i < NOBJ; i++) s_all[p] += s_obj[i].here != 0; }
    }
}
/* the picture (and the shadow map's) of a frame just made, before its present */
static u8 s_a[W * H * 4], s_b[W * H * 4];
static u8 s_sa[SW * SW * 4], s_sb[SW * SW * 4];
static void look(u8* pic)
{
    if (s_bt_on) vk_tq_sync();
    vk_eng_readback(NULL, s_eng_bound.rt[0], 0, 0, W, H, pic, W * 4u);
    vk_eng_readback(NULL, s_smap, 0, 0, SW, SW, pic == s_a ? s_sa : s_sb, SW * 4u);
}
static void present(void) { rsx_vulkan_backend_present(); }
struct cmp { u32 diff, worst, drawn; };
static struct cmp compare(const u8* a, const u8* b, u32 n)
{
    struct cmp r = { 0, 0, 0 };
    for (u32 i = 0; i < n; i++) {
        u32 d = 0; for (int c = 0; c < 3; c++) { const int e = abs((int)a[4 * i + (u32)c] - (int)b[4 * i + (u32)c]); if ((u32)e > d) d = (u32)e; }
        r.diff += d > 2u; if (d > r.worst) r.worst = d;
        r.drawn += memcmp(a + 4 * i, a, 3) != 0;
    }
    return r;
}
static void save_as(const char* dir, const char* name, const u8* p, u32 w, u32 h)
{
    char fn[1024]; snprintf(fn, sizeof fn, "%s/%s.ppm", dir, name); FILE* f = fopen(fn, "wb"); if (!f) return;
    fprintf(f, "P6\n%u %u\n255\n", w, h); for (u32 i = 0; i < w * h; i++) fwrite(p + 4 * i, 1, 3, f); fclose(f);
}
static void save(const char* dir, const char* name, const u8* p) { save_as(dir, name, p, W, H); }

/* ---- telling the city ---- */
static u32 s_mesh[3][4], s_matid[4], s_shader[2];
static int put(int index, u64 at, const void* src, u32 bytes)
{
    uint64_t t = 0;
    for (int n = 0; n < 200 && !s_mem.write(s_mem.user, index, at, src, bytes, &t); n++) { frame(1); present(); }
    for (int n = 0; n < 200; n++) { if (s_mem.done(s_mem.user, t)) return 1; frame(1); present(); }
    return 0;
}
extern int rsx_draw_engine_tex_identity(const uint32_t d[11], uint64_t* id, uint64_t* sparse);
extern u64 g_eng_tex_ident[];
static int s_keep;                      /* the materials say what their pictures are (pc_city.h, KEEPING) */
static u32 s_salt; static uint64_t s_mkey[4];
static u32 s_g0, s_i0;                  /* where the next shapes go */
/* the registry's part of a block that comes: its materials by content, wherever the textures lie */
static void city_mats(void)
{
    static uint64_t un[4][16];
    for (u32 t = 0; t < 4; t++) {
        float row[1][4]; memcpy(row, k_col[t], 16);
        struct city_mat_desc d = { 100u + t, { s_shader[0], s_shader[1] }, { 1, 0 }, { (const float (*)[4])row, NULL }, { NULL, NULL }, 0 };
        if (s_keep) {
            for (u32 q = 0; q < 2; q++) {
                const u32 w[11] = { s_tex + 0x1000u * (q ? 4u : t), 2u | 2u << 4 | 0xA5u << 8 | 1u << 16, 0x00010101u, 0x80000000u, 0xAAE4u, 2u << 16 | 2u << 24, 16u << 16 | 16u, 0, 64u, 0, 0 };
                if (!rsx_draw_engine_tex_identity(w, &un[t][q ? 7 : 3], NULL)) { printf("[FAIL] a texture's identity\n"); s_bad++; }
            }
            d.content = 200u + t + s_salt + un[t][3] * 31u + un[t][7]; d.unit[0] = d.unit[1] = un[t]; d.keep = 1; s_mkey[t] = d.content;
        }
        s_matid[t] = city_mat_ref(&d);
    }
}
static int city_shapes(void)
{
    struct city_layout L; memset(&L, 0, sizeof L);
    L.nattr = 2; L.stride = 20; L.a[0].attr = 0; L.a[0].fmt = CITY_F_FLOAT32X3; L.a[1].attr = 8; L.a[1].fmt = CITY_F_FLOAT32X2; L.a[1].offset = 12;
    const u32 lay = city_layout_id(&L);
    for (u32 p = 0; p < 2; p++) {
        struct city_shader s; memset(&s, 0, sizeof s);
        s.class_ea = 0x40000000u + p; s.job_ea = JOB(p); s.pass = p; s.layout = lay; s.flags = 1u;
        for (u32 r = 0; r < 4; r++) { s.slot[s.ncon] = (uint16_t)r; s.con[s.ncon].kind = CITY_C_MVP; s.con[s.ncon++].row = (uint8_t)r; }
        if (!p) { s.slot[s.ncon] = 4; s.con[s.ncon].kind = CITY_C_MATERIAL; s.con[s.ncon++].row = 0; s.nconst_rows = 1; }
        s_shader[p] = city_shader_id(&s);
    }
    city_mats();
    u32 vat = s_g0, iat = s_i0;
    for (u32 k = 0; k < 3; k++) {
        u32 v[24 * 5]; u16 ix[36];
        for (u32 i = 0; i < 24u * 5u; i++) { memcpy(&v[i], vm_base + s_shape[k].vea + 4u * i, 4); v[i] = __builtin_bswap32(v[i]); }
        for (u32 i = 0; i < 36; i++) ix[i] = (u16)(vm_base[s_shape[k].iea + 2 * i] << 8 | vm_base[s_shape[k].iea + 2 * i + 1]);
        if (!put(0, vat, v, sizeof v) || !put(1, iat, ix, sizeof ix)) return 0;
        for (u32 t = 0; t < 4; t++) {
            struct city_mesh m; memset(&m, 0, sizeof m);
            m.first_index = iat / 2u; m.index_count = 36; m.vertex_offset = (int32_t)(vat / 20u); m.material = s_matid[t];
            float r = 0;
            for (int c = 0; c < 3; c++) { m.box_min[c] = s_shape[k].lo[c]; m.box_max[c] = s_shape[k].hi[c]; m.sphere[c] = 0.5f * (m.box_min[c] + m.box_max[c]);
                                          r += (m.box_max[c] - m.sphere[c]) * (m.box_max[c] - m.sphere[c]); }
            m.sphere[3] = sqrtf(r) * 1.001f;
            m.flags = (s_cullface ? 0u : CITY_MESH_TWOSIDED) | 5u << CITY_MESH_STRIDE_SHIFT | (u32)CITY_F_FLOAT32X3 << CITY_MESH_POSFMT_SHIFT | CITY_MESH_RELATIVE;
            s_mesh[k][t] = city_mesh_add(&m);
        }
        vat += sizeof v; iat += sizeof ix;
    }
    return 1;
}
static void city_add(u32 i)
{
    struct city_instance n; memset(&n, 0, sizeof n);
    for (int r = 0; r < 3; r++) for (int c = 0; c < 4; c++) n.world[r][c] = s_obj[i].world[c][r];
    n.mesh = s_mesh[s_obj[i].shape][s_obj[i].mat]; n.fade_near = s_obj[i].nr; n.fade_far = s_obj[i].fr;
    n.flags = 3u << CITY_INST_PASS_SHIFT | (i % 7u == 3u && i % 10u != 9u ? CITY_INST_MIRRORED : 0u) | s_obj[i].stencil << CITY_INST_STENCIL_SHIFT;
    s_obj[i].inst = city_inst_add(&n, ENTRY(i), s_matid[s_obj[i].mat]); s_obj[i].city = 1;
}
/* frames until the city has them all in both passes; how many it took, 0 = never */
static int wait_owned(int most)
{
    for (int n = 1; n <= most; n++) { frame(1); present(); if (!s_left[0] && !s_left[1]) return n; Sleep(2); }
    return 0;
}
static void same(const char* dir, const char* what, const char* tag)
{
    char n[64];
    frame(0); look(s_a); present();
    frame(1); look(s_b); const u32 l0 = s_left[0], l1 = s_left[1]; present();
    const struct cmp r = compare(s_a, s_b, W * H), q = compare(s_sa, s_sb, SW * SW);
    if (dir) {
        snprintf(n, sizeof n, "%s_old", tag); save(dir, n, s_a); snprintf(n, sizeof n, "%s_city", tag); save(dir, n, s_b);
        snprintf(n, sizeof n, "%s_sm_old", tag); save_as(dir, n, s_sa, SW, SW); snprintf(n, sizeof n, "%s_sm_city", tag); save_as(dir, n, s_sb, SW, SW);
    }
    CHECK(!l0 && !l1 && r.drawn > W * H / 5u && r.diff <= W * H / 2000u, "%s: the same picture (%u of %u pixels differ, worst by %u; %u%% covered; left to the old path %u + %u)",
          what, r.diff, (u32)W * H, r.worst, 100u * r.drawn / ((u32)W * H), l0, l1);
    CHECK(q.drawn > SW * SW / 20u && q.diff <= SW * SW / 2000u, "%s: the same shadow map (%u pixels differ, worst by %u; %u%% covered)", what, q.diff, q.worst, 100u * q.drawn / ((u32)SW * SW));
}

/* the picture's objects by the city (or the old path), their colour wiped, then the old path once more where the depth is the
 * very same; the pixels that got a colour */
static u32 depth_pass(int city, int zero)
{
    static u8 pic[W * H * 4];
    for (u32 p = 2; p-- > 0;) {
        begin_pass(p); u32 g = 0;
        if (city && (g = pc_city_cull_take(p)) != 0) { struct city_cull_view v = s_view[p]; v.generation = g; rsx_draw_engine_city_mark(&v); }
        s_left[p] = objects(p, city, g, 0, NOBJ);
        if (p) { end_pass(p); if (s_bt_on) vk_tq_sync(); s_smap = s_eng_bound.rt[0]; }
    }
    M(0x1D90, 0); M(0x1D94, 0xF0u); M(0x0A6C, 0x0202u); M(0x0A70, 0); M(0x0328, 0);
    s_zero = zero; objects(0, 0, 0, 0, NOBJ); s_zero = 0;
    if (s_bt_on) vk_tq_sync();
    vk_eng_readback(NULL, s_eng_bound.rt[0], 0, 0, W, H, pic, W * 4u); present();
    u32 n = 0; for (u32 i = 0; i < W * H; i++) n += (pic[4 * i] | pic[4 * i + 1] | pic[4 * i + 2]) != 0;
    return n;
}
static void depths(void)
{
    u32 all = 0, last = ~0u;
    for (int i = 0; i < 200 && (all < W * H / 5u || all != last); i++) { last = all; all = depth_pass(0, 0); Sleep(2); }     /* (its pipelines are made on the way) */
    const u32 city = depth_pass(1, 0), left = s_left[0], zero = depth_pass(1, 1);
    CHECK(all > W * H / 5u && !left && city <= all && all - city <= all / 1000u, "the same depths, to the last bit: %u of %u pixels are not (left to the old path %u)", all - city, all, left);
    CHECK(zero < all - all / 50u, "and it would show: with the matrices rounded toward zero %u pixels are not", all - zero);
}

/* ---- KEEPING: the block leaves, its memory is something else's, it comes back at another address: the old path draws none of it ---- */
static void kept(const char* dir)
{
    struct pc_city_stats a, b;
    for (int round = 0; round < 3; round++) {
        /* all of it goes: the instances, the shapes' records, the materials' users */
        for (u32 i = 0; i < NOBJ; i++) if (s_obj[i].city) { city_inst_gone(&s_obj[i].inst, 1); city_inst_del(s_obj[i].inst); s_obj[i].city = 0; }
        for (u32 k = 0; k < 3; k++) for (u32 t = 0; t < 4; t++) city_mesh_del(s_mesh[k][t]);
        for (u32 t = 0; t < 4; t++) city_mat_unref(s_matid[t]);
        s_keep = 1; s_g0 += 20u * 800u; s_i0 += 0x1000u;
        if (round) {                                    /* the textures lie elsewhere now, and where they were is another block */
            const u32 was = s_tex; s_tex = was == TEX ? TEX + 0x8000u : TEX;
            memcpy(vm_base + s_tex, vm_base + was, 0x5000u);
            for (u32 i = 0; i < 0x5000u; i += 4) w32be(was + i, (s_rnd = s_rnd * 1664525u + 1013904223u));
            for (u32 i = 0; i < NOBJ; i++) s_obj[i].here = 0;
            for (int n = 0; n < 900; n++) { frame(1); present(); }      /* (the engine's own cache lets go of them) */
        }
        for (u32 i = 0; i < NOBJ; i++) s_obj[i].here = 1;
        pc_city_stats_get(&a);
        CHECK(!round || a.mats_kept == 4u, "a block has left: %u materials kept", a.mats_kept);
        CHECK(city_shapes(), "a block's geometry");
        for (u32 i = 0; i < NOBJ; i++) city_add(i);
        city_urgent();
        const int n = wait_owned(600);
        pc_city_stats_get(&b);
        if (!round) CHECK(n > 0 && b.mats_new - a.mats_new == 8u, "new materials: learned once a pass, %u, after %d frames", b.mats_new - a.mats_new, n);
        else CHECK(n > 0 && n <= 2 && b.mats_new == a.mats_new && b.mats_back - a.mats_back == 4u, "it is back: the city's in frame %d, %u learned, %u found", n, b.mats_new - a.mats_new, b.mats_back - a.mats_back);
        same(dir, round ? "a block that came back" : "materials by content", round ? "9" : "8");
    }
    /* another picture for the same bytes (a texture pack): those that are drawn are learned again */
    pc_city_stats_get(&a); vk_eng_city_stale(NULL, ~0u);
    u32 back = 0; for (int n = 0; n < 30 && !back; n++) { frame(1); present(); back = s_left[0]; }
    const int n = wait_owned(600); pc_city_stats_get(&b);
    CHECK(back == NOBJ && n > 0 && b.mats_new - a.mats_new == 8u, "other pictures for the same bytes: %u objects back, %u learned", back, b.mats_new - a.mats_new);
    same(dir, "after that", "10");
    /* without a user and let go: its textures too */
    for (u32 i = 0; i < NOBJ; i++) { city_inst_gone(&s_obj[i].inst, 1); city_inst_del(s_obj[i].inst); s_obj[i].city = 0; }
    for (u32 t = 0; t < 4; t++) city_mat_unref(s_matid[t]);
    const u32 gone = city_keep_drop(100); for (int k = 0; k < 60; k++) { frame(1); present(); }
    u32 held = 0; for (u32 t = 0; t < VK_ENG_MAX_OBJ; t++) held += s_cv_cnt[t] != 0;
    CHECK(gone == 4u && !held && !s_cv.own_n && !s_cv.own_kb, "let go: %u materials, %u textures still held, %u the city's own", gone, held, s_cv.own_n);
}

/* ---- AHEAD: materials nobody has drawn yet: from their files, with the pipeline of their kind ---- */
static struct pc_city_ahead s_aq[8]; static u32 s_aqh, s_aqt; static int s_allow;
const struct pc_city_ahead* pc_city_ahead_next(void) { return s_aqh != s_aqt && s_allow ? &s_aq[s_aqt] : NULL; }
void pc_city_ahead_done(void) { s_aqt++; }
void pc_city_ahead_allow(int on) { s_allow = on; }
static void ahead(const char* dir)
{
    struct pc_city_stats a, b;
    float row[2][2][4]; u32 pipe[2];
    for (u32 i = 0; i < NOBJ; i++) s_obj[i].here = 1;
    for (u32 k = 0; k < 3; k++) for (u32 t = 0; t < 4; t++) city_mesh_del(s_mesh[k][t]);
    s_g0 += 20u * 800u; s_i0 += 0x1000u;
    CHECK(city_shapes(), "a block's geometry");
    for (u32 i = 0; i < NOBJ; i++) city_add(i);
    city_urgent(); wait_owned(600);
    for (u32 p = 0; p < 2; p++) pipe[p] = city_learned_get(s_matid[0], p)->pipeline;
    struct city_rows R; city_rows_take(&R);
    for (u32 p = 0; p < 2; p++) memcpy(row[p], R.row[city_mat_fs_row(s_matid[0], p)], sizeof row[p]);
    /* all of it goes, for good; the block that comes has the same shapes and textures, and its materials are new */
    for (u32 i = 0; i < NOBJ; i++) { city_inst_gone(&s_obj[i].inst, 1); city_inst_del(s_obj[i].inst); s_obj[i].city = 0; }
    for (u32 t = 0; t < 4; t++) city_mat_unref(s_matid[t]);
    (void)city_keep_drop(100); for (int k = 0; k < 60; k++) { frame(1); present(); }
    for (u32 k = 0; k < 3; k++) for (u32 t = 0; t < 4; t++) city_mesh_del(s_mesh[k][t]);
    s_g0 += 20u * 800u; s_i0 += 0x1000u; s_salt = 1000u;
    CHECK(city_shapes(), "a block's geometry");
    s_aqh = s_aqt = 0;
    for (u32 t = 0; t < 4; t++) for (u32 p = 0; p < 2; p++) {
        struct pc_city_ahead* q = &s_aq[s_aqh++]; memset(q, 0, sizeof *q);
        q->mat = s_matid[t]; q->pass = p; q->pipeline = pipe[p]; q->mask = 1u << 3 | 1u << 7; q->key = s_mkey[t];
        for (u32 k = 0; k < 2; k++) {
            const u32 w[11] = { s_tex + 0x1000u * (k ? 4u : t), 2u | 2u << 4 | 0xA5u << 8 | 1u << 16, 0x00010101u, 0x80000000u, 0xAAE4u, 2u << 16 | 2u << 24, 16u << 16 | 16u, 0, 64u, 0, 0 };
            memcpy(q->d[k ? 7 : 3], w, sizeof w); q->unit[k ? 7 : 3] = city_mat_units(s_matid[t], 0)[k ? 7 : 3];
        }
        q->nrow = 2; memcpy(q->row, row[p], sizeof row[p]);
    }
    for (u32 i = 0; i < NOBJ; i++) s_obj[i].here = 0;    /* nobody looks */
    pc_city_stats_get(&a);
    for (int k = 0; k < 12; k++) { frame(1); present(); }
    pc_city_stats_get(&b);
    CHECK(s_aqt == 8u && b.mats_ahead - a.mats_ahead == 8u && b.mats_new == a.mats_new, "ahead: %u taken, %u learned, %u from draws", s_aqt, b.mats_ahead - a.mats_ahead, b.mats_new - a.mats_new);
    for (u32 i = 0; i < NOBJ; i++) { s_obj[i].here = 1; city_add(i); }
    city_urgent();
    const int n = wait_owned(600);
    pc_city_stats_get(&b);
    CHECK(n > 0 && n <= 2 && b.mats_new == a.mats_new, "in place: the city's in frame %d, %u learned from draws", n, b.mats_new - a.mats_new);
    same(dir, "materials learned ahead", "11");
}

/* ---- a shadow map that is drawn once and read again in the next frames (libs/game/inf2_shadowcache.c, PS3_PC_SHADOW_CACHE) ----
 * how 0: the old path draws it all; 1: the city; both leave the marker "keep the reads of this map". 2: a frame that draws
 * nothing into it and leaves "serve this map from the kept one"; 3: the same, and a stray caster drawn behind that. Then a picture
 * is made of what a reader of the map's depth gets */
extern void rsx_draw_engine_shcache_marker(u32 kind);
static u32 s_marks;
static void map_frame(int how, u8* pic)
{
    begin_pass(1);
    u32 g = 0;
    if (how == 1) { g = pc_city_cull_take(1); if (g) { struct city_cull_view v = s_view[1]; v.generation = g; rsx_draw_engine_city_mark(&v); s_marks++; } }
    if (how <= 1) s_left[1] = objects(1, how, g, 0, NOBJ);
    rsx_draw_engine_shcache_marker(how <= 1 ? 1u : 2u);
    if (how == 3) {                                     /* object 1 twice as large: else it is on the map as it is */
        float was[4][3]; memcpy(was, s_obj[1].world, sizeof was);
        for (int k = 0; k < 9; k++) s_obj[1].world[k / 3][k % 3] *= 2.0f;
        (void)objects(1, 0, 0, 1, 1);
        memcpy(s_obj[1].world, was, sizeof was);
    }
    begin_pass(0);
    static const float I[4][4] = { { 1, 0, 0, 0 }, { 0, 1, 0, 0 }, { 0, 0, 1, 0 }, { 0, 0, 0, 1 } };
    M(0x1740, 2u | 3u << 4 | 12u << 8); M(0x1680, 0x80000000u | QUAD); M(0x1740 + 32, 2u | 3u << 4 | 12u << 8); M(0x1680 + 32, 0x80000000u | QUAD);    /* (z: what the map is compared with) */
    M(0x1EFC, 0); for (u32 k = 0; k < 16; k++) MF(0x1F00 + 4u * k, I[k >> 2][k & 3u]);
    M(0x1EFC, 4); for (u32 k = 0; k < 4; k++) MF(0x1F00 + 4u * k, 1.0f);
    M(0x0A74, 0); M(0x0A70, 0); M(0x0328, 0); M(0x183C, 0);
    const u32 a = 0x1A00 + 3u * 0x20u, b = 0x1A00 + 7u * 0x20u;
    M(a, 0x1800000u); M(a + 4, 1u /* local memory, as the depth buffer */ | 2u << 4 | 0xB0u << 8 /* DEPTH24_D8, linear */ | 1u << 16); M(a + 8, 0x10010101u /* compared: greater */); M(a + 12, 0x80000000u); M(a + 16, 0xAAE4u);
    M(a + 20, 1u << 16 | 1u << 24); M(a + 24, (u32)SW << 16 | (u32)SW); M(0x1840 + 12, SW * 4u);
    M(b, TEX + 0x4000u); M(b + 4, 2u | 2u << 4 | 0xA5u << 8 | 1u << 16); M(b + 8, 0x00010101u); M(b + 12, 0x80000000u); M(b + 16, 0xAAE4u);
    M(b + 20, 2u << 16 | 2u << 24); M(b + 24, 16u << 16 | 16u); M(0x1840 + 28, 64u);
    /* the left half: the map compared with a slanted plane, as the game reads it */
    M(0x08C0, (u32)(W / 2) << 16);
    M(0x1808, 5u); M(0x1814, 5u << 24); M(0x1808, 0);
    /* the right half: the values that are in it, all of them to be seen */
    M(0x08C0, (u32)(W / 2) << 16 | (u32)(W / 2)); M(a + 8, 0x70010101u /* always */);
    M(b, 0x1800000u); M(b + 4, 1u | 2u << 4 | 0xA5u << 8 | 1u << 16); M(b + 24, (u32)SW << 16 | (u32)SW); M(b + 20, 1u << 16 | 1u << 24); M(0x1840 + 28, SW * 4u);
    M(0x1808, 5u); M(0x1814, 5u << 24); M(0x1808, 0);
    if (s_bt_on) vk_tq_sync();
    vk_eng_readback(NULL, s_eng_bound.rt[0], 0, 0, W, H, pic, W * 4u);
    present();
}
static void shadow_cache(const char* dir)
{
    static u8 old[4][W * H * 4], now[4][W * H * 4];
    extern volatile u32 g_shc_restore_hits, g_shc_restore_miss, g_shc_save_miss, g_shc_broken;
    /* the reader's own pipeline may still be made: its draw is left out until then, on the old path as well */
    u32 warm = 0;
    for (struct cmp e = { 0, 0, 0 }; warm < 100 && e.drawn <= W * H / 20u; warm++) { map_frame(0, old[0]); e = compare(old[0], old[0], W * H); }
    CHECK(warm <= 10u, "a kept shadow map: its reader draws from frame %u on", warm);
    map_frame(2, old[0]);
    extern volatile u32 g_shc_composites;
    const u32 comp0 = g_shc_composites;
    const u32 bad0 = g_shc_restore_miss + g_shc_save_miss + g_shc_broken, hits0 = g_shc_restore_hits;
    for (int c = 0; c < 2; c++) {
        u8 (*const o)[W * H * 4] = c ? now : old;
        map_frame(c, o[0]); map_frame(2, o[1]); map_frame(2, o[2]);
        map_frame(c, o[3]); map_frame(3, o[3]);
        if (c) CHECK(!s_left[1], "a kept shadow map: the city drew it alone (%u objects left)", s_left[1]);
    }
    if (dir) { save(dir, "kept_old", old[0]); save(dir, "kept_city", now[0]); save(dir, "kept_city_again", now[2]); save(dir, "kept_city_stray", now[3]); }
    const struct cmp r = compare(old[0], now[0], W * H), q = compare(old[3], now[3], W * H);
    CHECK(r.drawn > W * H / 20u && r.diff <= W * H / 1000u, "a kept shadow map: what is read of the city's is the old path's (%u of %u pixels differ, worst by %u, %u not empty)", r.diff, (u32)W * H, r.worst, r.drawn);
    CHECK(!memcmp(now[0], now[1], sizeof now[0]) && !memcmp(now[0], now[2], sizeof now[0]), "read again in two frames that draw nothing into it: the same to the byte");
    CHECK(q.diff <= W * H / 1000u && q.drawn >= r.drawn / 2u, "a stray caster in such a frame lands on the kept map (%u pixels differ)", q.diff);
    CHECK(g_shc_composites - comp0 == 2u, "the kept map was put back under it, on both paths (%u times)", g_shc_composites - comp0);
    CHECK(memcmp(now[0], now[3], sizeof now[0]) != 0, "and the stray caster is in the picture");
    CHECK(g_shc_restore_hits - hits0 >= 4u && g_shc_restore_miss + g_shc_save_miss + g_shc_broken == bad0, "the marks and the markers get along: %u reads served, %u lost",
          g_shc_restore_hits - hits0, g_shc_restore_miss + g_shc_save_miss + g_shc_broken - bad0);
}

int main(int argc, char** argv)
{
    const char* const dir = argc > 1 ? argv[1] : NULL;
    vm_base = (u8*)VirtualAlloc(NULL, GUEST, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    extern u32 ppu_vm_size; ppu_vm_size = GUEST;
    programs(); views();
    { u32 v = 0, i = 0; const float a0[3] = { -14, 0, -14 }, a1[3] = { 14, 40, 14 }, b0[3] = { -40, -2, -40 }, b1[3] = { 40, 2, 40 }, c0[3] = { -5, 0, -5 }, c1[3] = { 5, 110, 5 };
      box(0, a0, a1, &v, &i); box(1, b0, b1, &v, &i); box(2, c0, c1, &v, &i); }
    for (u32 t = 0; t < 5; t++) texture(t, t);
    { static const float q[6][3] = { { -1, -1, -0.9f }, { 1, -1, 0.3f }, { 1, 1, 0.9f }, { -1, -1, -0.9f }, { 1, 1, 0.9f }, { -1, 1, -0.3f } };
      for (u32 i = 0; i < 18; i++) w32be(QUAD + 4u * i, fu(q[i / 3u][i % 3u])); }
    s_cullface = getenv("TEST_CULLFACE") != NULL;
    for (u32 i = 0; i < NOBJ; i++) place(i);
    const int msaa = getenv("PS3RECOMP_MSAA") != NULL;       /* (only targets of the display's size are drawn multisampled) */
    if (rsx_vulkan_backend_init(msaa ? W : 1280, msaa ? H : 720, "city test") != 0) { printf("no Vulkan device: skipped\n"); return 0; }
    CHECK(s_vk.eng_active, "the draw engine is the path");
    frame(0); look(s_a); present();
    if (dir) save(dir, "first", s_a);
    int n = 0; for (; n < 40 && s_cv.state == 0; n++) { frame(1); present(); }
    CHECK(s_cv.state > 0 && s_mem_have, "the city's buffers are there (state %d after %d frames)", s_cv.state, n);
    if (s_cv.state <= 0) goto out;
    CHECK(city_shapes(), "geometry went up through the ring");
    for (u32 i = 0; i < NOBJ; i++) city_add(i);
    n = wait_owned(600);
    CHECK(n > 0, "the city has all %u objects in both passes after %d frames (left: %u + %u)", NOBJ, n, s_left[0], s_left[1]);
    { u32 pos = 0, k = 0; for (u32 i = 0; i < s_cv.npipe; i++) if (!s_cv.pipe[i].depth_only) { k++; pos += s_cv.pipe[i].info.pos != 0; } CHECK(k && pos == k, "every program's position is the shared one (%u of %u)", pos, k); }
    same(dir, "taken over", "1");
    for (int i = 0; i < 30; i++) { frame(1); present(); }
    same(dir, "30 frames on", "2");
    depths();
    /* the camera moves: what was hidden comes out */
    s_view[0].cam[0] = s_view[0].eye[0] = 5150.0f; s_view[0].cam[2] = s_view[0].eye[2] = 6900.0f;
    same(dir, "another place at once", "3");
    depths();
    /* a texture changes in memory; nobody binds it any more */
    texture(1, 9);
    { u32 back = 0; for (n = 0; n < 400 && !back; n++) { frame(1); present(); back = s_left[0]; Sleep(1); }
      CHECK(back && back < s_all[0], "a changed texture: the old path has %u of %u objects back after %d frames", back, s_all[0], n); }
    n = wait_owned(600); CHECK(n > 0, "learned again after %d frames (left %u + %u)", n, s_left[0], s_left[1]);
    same(dir, "the new texture", "4");
    /* a third leaves, half of those come back elsewhere */
    for (u32 i = 0; i < NOBJ; i += 3) { city_inst_gone(&s_obj[i].inst, 1); city_inst_del(s_obj[i].inst); s_obj[i].here = s_obj[i].city = 0; }
    for (u32 i = 0; i < NOBJ; i += 6) { place(i); city_add(i); }
    n = wait_owned(300); CHECK(n > 0, "objects left and came: all the city's after %d frames", n);
    for (int i = 0; i < 12; i++) { frame(1); present(); }           /* (what left is drawn until no older view is on its way) */
    same(dir, "after the change", "5");
    /* switched off in the game: the old path has every object at the very next frame; and back on */
    { const u32 all = s_all[0];
      pc_city_set_live(0);
      frame(0); look(s_a); present(); frame(1); look(s_b);
      CHECK(s_left[0] == s_all[0] && s_left[1] == s_all[1] && s_all[0] == all, "switched off: the old path draws all %u at once (%u + %u)", all, s_left[0], s_left[1]);
      CHECK(!memcmp(s_a, s_b, sizeof s_a) && !memcmp(s_sa, s_sb, sizeof s_sa), "switched off: the old picture and shadow map, to the byte"); present();
      for (int i = 0; i < 100; i++) { frame(1); present(); }
      CHECK(s_left[0] == s_all[0] && s_left[1] == s_all[1], "and stays so");
      pc_city_set_live(1); n = wait_owned(60); CHECK(n > 0, "switched on again: all the city's after %d frames", n); }
    same(dir, "on again", "6");
    shadow_cache(dir);
    same(dir, "after the kept shadow maps", "7");
    /* what is in the log and the debug tool */
    /* (built with a window of 2 s: after 5 s it holds nothing but these frames) */
    { struct pc_city_counted c; memset(&c, 0, sizeof c);
      for (const u64 t0 = GetTickCount64(); GetTickCount64() - t0 < 5500u;) { frame(1); present(); Sleep(3); }
      const int have = pc_city_cull_counted(&c);
      CHECK(have && c.objects[0] == s_all[0] && c.objects[1] == s_all[1] && c.tris[0] == 12.0 * s_all[0] && c.tris[1] == 12.0 * s_all[1] && !c.missed,
            "the numbers, before culling: %u + %u objects, %.0f + %.0f triangles a frame", c.objects[0], c.objects[1], c.tris[0], c.tris[1]);
      CHECK(have && c.drawn[0] > 0 && c.drawn[0] <= s_all[0] && c.drawn[1] > 0 && c.drawn[1] <= s_all[1] && fabs(c.tris_drawn[0] - 12.0 * c.drawn[0]) < 0.01 && fabs(c.tris_drawn[1] - 12.0 * c.drawn[1]) < 0.01,
            "the numbers, after culling: %.1f + %.1f objects, %.0f + %.0f triangles with %.1f calls in %.2f views", c.drawn[0], c.drawn[1], c.tris_drawn[0], c.tris_drawn[1], c.calls, c.views);
      CHECK(have && c.old[0] <= 2u && c.alone[0] > 100u, "the numbers, the old path: %u draws a frame, %u before the city", c.old[0], c.alone[0]); }
    if (getenv("TEST_AGAIN")) CHECK(!s_cp.translated && !s_cp.built && s_cp.used, "a second session: %u pipelines made ahead, %u of them taken; %u programs translated, %u pipelines new", s_cp.ahead, s_cp.used, s_cp.translated, s_cp.built);
    else CHECK(s_cp.translated + s_cp.built + s_cp.used, "pipelines: %u made ahead, %u of them taken, %u programs translated, %u pipelines new", s_cp.ahead, s_cp.used, s_cp.translated, s_cp.built);
    if (pc_city_keep()) kept(dir);
    if (pc_city_keep() > 1) ahead(dir);
    { struct pc_city_stats q; pc_city_stats_get(&q); printf("bindless %d, backend thread %d; %u pipelines, buckets %u + %u, %u meshes, %u instances\n", s_cv.bindless, s_bt_on, s_cv.npipe,
            pc_city_view_get()->bucket_count[0], pc_city_view_get()->bucket_count[1], q.meshes, q.instances); }
out:
    if (dir) for (u32 i = 0; i < s_cv.npipe; i++) {     /* the programs' texts, for a look */
        char fn[1024]; snprintf(fn, sizeof fn, "%s/pipe%u_mask%X.hlsl", dir, i, s_cv.pipe[i].tex_mask); FILE* f = fopen(fn, "wb"); if (!f) continue;
        fprintf(f, "%s\n//////////\n%s\n", s_cv.pipe[i].vs ? s_cv.pipe[i].vs : "", s_cv.pipe[i].fs ? s_cv.pipe[i].fs : ""); fclose(f);
    }
    rsx_vulkan_backend_shutdown();
    printf("%d passed, %d failed\n", s_ok, s_bad);
    fflush(stdout);
    return s_bad ? 1 : 0;
}
