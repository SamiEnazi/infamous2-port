/*
 * An arc, a streak and a trail record through the draw engine (pc/arcs, rsx_draw_arcs.inc): register PC_ARC_REG = id, a draw of 3 vertices,
 * register = 0 must reach the backend as that record's vertices and triangles, with a backend that makes them itself and
 * with one that does not, between ordinary draws that must not notice. test_rsx_draw_engine.c's guest and stub backend.
 *     python -I test_pc_arcs_win.py
 */
#define main test_rsx_draw_engine_main
#include "test_rsx_draw_engine.c"
#undef main
#include "../pc_arcs.h"

static float bf(u32 u) { float f; memcpy(&f, &u, 4); return f; }
static struct { u32 n, id, nslots; s8 slot[4]; } arcs;
static void stub_draw_arcs(void* u, u32 id, const s8 slot[4], u32 nslots) { (void)u; arcs.n++; arcs.id = id; arcs.nslots = nslots; memcpy(arcs.slot, slot, 4); }

static u32 record(void)                                          /* one whole arc from (1,2,3) to (4,2,3), one branch off its joint 3 */
{
    static float r[PC_ARC_RECROWS(2)][4];
    memset(r, 0, sizeof r);
    r[0][0] = bf(2); r[0][1] = bf(1); r[0][2] = bf(1); r[0][3] = bf(5);
    r[1][0] = 0.1f; r[1][3] = 0.8f; r[2][0] = 1.0f; r[2][1] = 0.5f; r[3][2] = 1.0f; r[3][3] = -5.0f; r[4][0] = 5.0f; r[4][1] = 1.0f; r[5][1] = 1.0f;
    r[6][0] = bf(0xFF8040FFu);
    float (*a)[4] = r + PC_ARC_HEAD;
    a[0][0] = 1; a[0][1] = 2; a[0][2] = 3; a[1][0] = 4; a[1][1] = 2; a[1][2] = 3; a[1][3] = bf(PC_ARC_SEGS | 256u); a[2][0] = a[3][0] = 1; a[2][3] = a[3][3] = 1; a[4][0] = 0.5f;
    a += PC_ARC_ROWS;
    a[0][3] = bf(9); a[1][0] = 2; a[1][1] = 4; a[1][2] = 3; a[1][3] = bf(PC_ARC_BSEGS | 3u << 12); a[2][3] = a[3][3] = 1; a[4][2] = 0.2f;
    return pc_arcs_publish((const float (*)[4])r, PC_ARC_RECROWS(2));
}
#define NOW 9000u
#define STEPS 4u
static u32 pieces(int kind)                                      /* two streaks at (1,2,3), or two trails from (10,0,0) up the z axis */
{
    static float r[PC_TRAIL_HEAD + 8][4];
    const int trail = kind == PC_REC_TRAILS;
    memset(r, 0, sizeof r);
    r[0][0] = bf(2u | (u32)kind << 24); r[0][1] = bf(trail ? STEPS : 0u); r[1][3] = bf(NOW); r[4][0] = 1000.0f; r[4][1] = 1.0f;
    for (u32 i = 0; i < 2; i++) {
        if (trail) {
            float (*t)[4] = r + PC_TRAIL_HEAD + PC_TRAIL_ROWS * i;
            r[0][3] = bf(1u << 8); r[2][0] = 0.2f; r[2][3] = 0.5f; r[8][1] = 1.0f; r[9][1] = bf(0xFF0000FFu);
            t[0][0] = 10; t[0][3] = bf((0u - 360u) & 0xFFFFFFu); t[1][2] = 4; t[1][3] = 0.5f;                   /* a quarter second old */
        } else {
            float (*t)[4] = r + PC_STREAK_HEAD + PC_STREAK_ROWS * i;
            r[2][0] = 2; r[3][0] = 0.5f; r[3][3] = 10; for (u32 k = 0; k < 4; k++) r[8 + k][0] = (float)k;
            t[0][0] = 1; t[0][1] = 2; t[0][2] = 3; t[0][3] = bf(NOW - 360u); t[1][0] = 1; t[1][3] = 1; t[2][1] = 1; t[2][3] = 0.25f;
        }
    }
    return pc_arcs_publish((const float (*)[4])r, trail ? PC_TRAIL_HEAD + 2 * PC_TRAIL_ROWS : PC_STREAK_HEAD + 2 * PC_STREAK_ROWS);
}
static int is4(const float* v, float a, float b, float c, float d) { return fabsf(v[0] - a) < 1e-3f && fabsf(v[1] - b) < 1e-3f && fabsf(v[2] - c) < 1e-3f && fabsf(v[3] - d) < 1e-3f; }
static void draw_record(u32 id)
{
    m(PC_ARC_REG, id);
    m(M_BEGIN_END, RSX_PRIMITIVE_TRIANGLES); m(M_DRAW_ARRAYS, 2u << 24); m(M_BEGIN_END, 0u);
    m(PC_ARC_REG, 0);
}
static int plain_ok(void)                                        /* an ordinary triangle still draws the guest's vertices */
{
    const int n = stub.n_draw;
    draw_triangle();
    return stub.n_draw == n + 1 && stub.draw_vertices == 3 && stub.draw_first_vertex[0] == 1.0f && stub.draw_first_vertex[3] == 1.0f;
}

int main(void)
{
    vm_base = (u8*)calloc(1, GUEST_BYTES);
    ppu_vm_size = GUEST_BYTES;
    for (u32 i = 0; i < 12; i++) put_f32_be(VTX_OFFSET + i * 4, 1.0f);
    printf("a backend without draw_arcs: the engine makes the vertices\n");
    engine_up();
    CHECK(plain_ok(), "an ordinary draw before");
    u32 id = record();
    CHECK(id != 0, "record published");
    int n = stub.n_draw;
    draw_record(id);
    CHECK(stub.n_draw == n + 1 && stub.draw_vertices == PC_ARC_WVERTS + PC_ARC_BVERTS && stub.draw_indices == PC_ARC_WIDX + PC_ARC_BIDX && stub.draw_topology == RSX_TOPOLOGY_TRIANGLES,
          "one draw of the record: %d draws, %u vertices, %u indices", stub.n_draw - n, stub.draw_vertices, stub.draw_indices);
    CHECK(stub_verts[0][0][0] == 1.0f && stub_verts[0][0][1] == 2.0f && fabsf(stub_verts[42][0][0] - 4.0f) < 1e-3f && fabsf(stub_verts[42][0][1] - 2.0f) < 1e-3f,
          "attribute 0 runs from end to end (%g %g .. %g %g)", stub_verts[0][0][0], stub_verts[0][0][1], stub_verts[42][0][0], stub_verts[42][0][1]);
    CHECK(fabsf(stub_verts[0][0][3] - 0.1f) < 1e-6f && stub_verts[0][3][0] == 1.0f && fabsf(stub_verts[0][3][1] - 64.0f / 255.0f) < 1e-5f && stub_verts[0][3][3] == 0.5f &&
          fabsf(stub_verts[0][8][0] - 1.0f) < 1e-3f && stub_verts[0][9][0] == 0.0f && stub_verts[1][9][0] == 1.0f, "half width, colour, direction and corner in their own attributes");
    u32 worst = 0; for (u32 i = 0; i < PC_ARC_WIDX + PC_ARC_BIDX; i++) if (stub_indices[i] > worst) worst = stub_indices[i];
    CHECK(worst == PC_ARC_WVERTS + PC_ARC_BVERTS - 1u && stub_indices[PC_ARC_WIDX] >= PC_ARC_WVERTS, "the indices name every vertex and the branch its own");
    CHECK(plain_ok(), "an ordinary draw after");
    n = stub.n_draw; draw_record(pieces(PC_REC_STREAKS));
    CHECK(stub.n_draw == n + 1 && stub.draw_vertices == 8 && stub.draw_indices == 12 && stub_indices[11] == 7, "two streaks: %u vertices, %u indices", stub.draw_vertices, stub.draw_indices);
    CHECK(is4(stub_verts[0][0], 1, 2, 3, 1) && is4(stub_verts[5][10], 0, 2, 0, 0.25f) && is4(stub_verts[5][9], 2, 0, 0, 0.5f) && stub_verts[2][8][0] == 2.0f && stub_verts[7][8][0] == 3.0f,
          "place, side + turn, other side + strength and corner in the attributes the game's quads had");
    n = stub.n_draw; draw_record(pieces(PC_REC_TRAILS));
    CHECK(stub.n_draw == n + 1 && stub.draw_vertices == 4u * (STEPS + 3u) && stub.draw_indices == 6u * (2u * (STEPS + 3u) - 1u), "two trails: %u vertices, %u indices", stub.draw_vertices, stub.draw_indices);
    CHECK(is4(stub_verts[0][0], 10, 0, 0, 0) && is4(stub_verts[2][0], 10, 0, 0, 0.2f) && is4(stub_verts[2 * STEPS + 2][0], 10, 0, 1, 0.2f) && is4(stub_verts[2 * STEPS + 4][0], 10, 0, 1, 0) &&
          is4(stub_verts[4][3], 1, 0, 0, 1) && is4(stub_verts[4][8], 0, 0, 1, stub_verts[4][8][3]) && stub_verts[4][9][0] == 0.0f && stub_verts[5][9][0] == 1.0f,
          "a trail from where it began to where it is, closed by points of no size");
    CHECK(plain_ok(), "an ordinary draw after");
    n = stub.n_draw; draw_record(id + 1000u);
    CHECK(stub.n_draw == n && plain_ok(), "a record that is not there draws nothing");
    engine_down();

    printf("a backend with draw_arcs\n");
    rsx_draw_backend be = g_stub_backend; be.draw_arcs = stub_draw_arcs;
    memset(&stub, 0, sizeof stub);
    rsx_draw_engine_set_backend(&be);
    if (rsx_draw_engine_init(1280, 720)) { printf("[FAIL] engine init\n"); return 1; }
    m(M_CONTEXT_DMA_COLOR_A, DMA_LOCAL); m(M_SURFACE_CLIP_H, 256u << 16); m(M_SURFACE_CLIP_V, 256u << 16); m(M_COLOR_A_OFFSET, 0x40000u);
    m(M_VTXFMT, 2u | (4u << 4) | (16u << 8)); m(M_VTXBUF_OFFSET, 0x80000000u | VTX_OFFSET);
    int all = 1;
    for (u32 f = 0; f < 6; f++) {
        all &= plain_ok();
        id = record(); n = stub.n_draw; arcs.n = 0;
        draw_record(id); draw_record(id);
        all &= arcs.n == 2 && arcs.id == id && stub.n_draw == n && arcs.nslots == 16 && arcs.slot[0] == 0 && arcs.slot[1] == 3 && arcs.slot[2] == 8 && arcs.slot[3] == 9;
        id = pieces(PC_REC_STREAKS); draw_record(id);
        all &= arcs.n == 3 && arcs.id == id && arcs.slot[0] == 0 && arcs.slot[1] == 10 && arcs.slot[2] == 9 && arcs.slot[3] == 8;
        id = pieces(PC_REC_TRAILS); draw_record(id);
        all &= arcs.n == 4 && arcs.id == id && arcs.slot[0] == 0 && arcs.slot[1] == 3 && arcs.slot[2] == 8 && arcs.slot[3] == 9 && stub.n_draw == n;
        all &= plain_ok() && plain_ok();
        rsx_draw_engine_present();
    }
    CHECK(all, "six frames: every record reaches draw_arcs with its slots, the ordinary draws around it are whole");
    rsx_draw_engine_shutdown();
    printf("%s: %d failed\n", g_failures ? "FAILED" : "PASSED", g_failures);
    return g_failures != 0;
}
