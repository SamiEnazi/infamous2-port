/* The city culling (pc_city_cull.c) without the game. test_pc_city_cull_win.py builds and runs it.
 *
 * host             the draw lists hold every instance once, in its group; the CPU culler gives exactly what one test per
 *                  instance gives; nothing with a point on screen is dropped; NaN and garbage input stays in bounds
 *                  the lists of the generations: main thread, command stream and presents run at random distances, and
 *                  every mark still draws the set its own frame left out -- through failures and a refusal
 * gpu    (a Vulkan device, no window) a made-up city is drawn whole and drawn culled -- two rounds with the depth
 *                  pyramid, along a camera path with a hard cut -- and the two pictures compared pixel by pixel
 * Environment: PS3_PC_CITY_CULL (1 = the CPU culls), TEST_NO_COUNT=1 (no VK_KHR_draw_indirect_count),
 * TEST_NO_MDI=1 (no multi-draw: one call per object), TEST_NO_GPU=1 (the host part). */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "../pc_city_cull.h"
#include "../rsx_shader_spirv.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { if (fails++ < 20) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)
static unsigned long long rs = 88172645463325252ull;
static float rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (float)(rs >> 40) / 16777216.0f; }
static float rr(float a, float b) { return a + (b - a) * rnd(); }

/* ---- a made-up registry ------------------------------------------------------------------------------------------- */
#define NM 240u
#define NI 22000u
#define NMAT 24u
#define NB 9u
static struct city_mesh M[NM];
static struct city_instance I[NI];
static struct city_material Mat[NMAT];
static struct city_bucket B[2][NB];
static uint32_t bo[2][NMAT];
static struct pc_city_view R;
static struct city_life life[NI][2];
static uint32_t gen = 1, drawing[2];
int pc_city_on(void) { return 1; }
int pc_city_live(void) { return 1; }
int pc_city_lists(void) { const char* e = getenv("PS3_PC_CITY_LISTS"); return e ? atoi(e) : 0; }
void pc_city_drew_get(uint32_t out[2]) { out[0] = 1000; out[1] = 300; }
const struct pc_city_view* pc_city_view_get(void) { return &R; }
void pc_city_set_drawing(uint32_t pass, int on) { drawing[pass] = (uint32_t)on; }

/* who may have another place in a list than at the last generation (pc_city.c marks them where it changes something) */
static uint32_t moved[NI], was_key[NI][2];
static void note_moved(void)
{
    R.moved = moved; R.nmoved = 0; R.moved_from = gen - 1u;
    for (uint32_t i = 0; i < R.instance_count; i++) {
        int in = rnd() < 0.002f;                         /* (some that did not) */
        for (uint32_t p = 0; p < 2; p++) {
            uint32_t k = ~0u;
            if (city_life_has(&life[i][p], gen) && I[i].mesh < NM && M[I[i].mesh].material < NMAT) k = bo[p][M[I[i].mesh].material] * 64u + (I[i].flags >> 18 & 63u) * 65536u + (I[i].flags >> 15 & 1u) * 4194304u + (M[I[i].mesh].flags & (CITY_MESH_ALPHATEST | CITY_MESH_TWOSIDED)) * 7u;
            in |= k != was_key[i][p]; was_key[i][p] = k;
        }
        if (in) moved[R.nmoved++] = i;
    }
    for (uint32_t i = R.instance_count; i < NI; i++) was_key[i][0] = was_key[i][1] = ~0u;       /* (not registered) */
    for (uint32_t k = R.nmoved; k > 1u; k--) { const uint32_t a = (uint32_t)(rnd() * (float)k) % k, v = moved[a]; moved[a] = moved[k - 1u]; moved[k - 1u] = v; }
}
/* what pc_city.c does with a change: the next generation, and the lives that begin or end with it */
static void publish(void)
{
    R.generation = ++gen;
    for (uint32_t i = 0; i < R.instance_count; i++) for (uint32_t p = 0; p < 2; p++) {
        const uint32_t f = I[i].flags, mi = I[i].mesh; const struct city_mesh* m = mi < NM ? &M[mi] : NULL;
        const int in = (f & CITY_INST_LIVE) && (f >> (CITY_INST_PASS_SHIFT + p) & 1u) && (!m || ((m->flags & CITY_MESH_LIVE) && !(p && (m->flags & CITY_MESH_NOSHADOW))));
        struct city_life* l = &life[i][p];
        if (in && !city_life_has(l, gen)) *l = (struct city_life){ gen, ~0u };
        else if (!in && city_life_has(l, gen)) l->until = gen;
    }
    note_moved();
}
/* the diagonal of the box round a mesh's box in the world, by its eight corners */
static float diagonal(const struct city_instance* i)
{
    const struct city_mesh* m = &M[i->mesh]; double lo[3] = { 1e30, 1e30, 1e30 }, hi[3] = { -1e30, -1e30, -1e30 }, d = 0;
    for (int e = 0; e < 8; e++) for (int a = 0; a < 3; a++) {
        const double x = (double)i->world[a][0] * (e & 1 ? m->box_max[0] : m->box_min[0]) + (double)i->world[a][1] * (e & 2 ? m->box_max[1] : m->box_min[1]) + (double)i->world[a][2] * (e & 4 ? m->box_max[2] : m->box_min[2]);
        if (x < lo[a]) lo[a] = x;
        if (x > hi[a]) hi[a] = x;
    }
    for (int a = 0; a < 3; a++) d += (hi[a] - lo[a]) * (hi[a] - lo[a]);
    return (float)sqrt(d);
}

static void make_city(uint32_t ni, float size)
{
    memset(life, 0, sizeof life);
    memset(M, 0, sizeof M); memset(I, 0, sizeof I);
    for (uint32_t k = 0; k < NMAT; k++) { bo[0][k] = k % NB; bo[1][k] = k % 5u == 4u ? PC_CITY_NONE : k % 2u; }
    for (uint32_t k = 0; k < NM; k++) {
        const int big = k < 60;
        struct city_mesh* m = &M[k];
        m->first_index = 0; m->index_count = 36; m->material = k % NMAT;
        for (int a = 0; a < 3; a++) {
            const float h = big ? rr(500, a == 2 ? 6000 : 2500) : rr(5, 150), c = rr(-0.2f, 0.2f) * h;
            m->box_min[a] = c - h; m->box_max[a] = c + h; m->sphere[a] = c;
        }
        m->sphere[3] = 1e4f;
        m->flags = CITY_MESH_LIVE | (k % 7 == 0 ? CITY_MESH_ALPHATEST : 0) | (k % 11 == 0 ? CITY_MESH_NOSHADOW : 0);
        if (k % 53 == 52) m->flags = 0;
    }
    for (uint32_t k = 0; k < ni; k++) {
        struct city_instance* i = &I[k];
        const uint32_t big = k % 9u == 0;
        i->mesh = big ? (uint32_t)(rnd() * 59.0f) : 60u + (uint32_t)(rnd() * 179.0f);
        const float a = rr(0, 6.2831f), s = rr(0.7f, 1.4f), ca = cosf(a) * s, sa = sinf(a) * s;
        const float w[3][4] = { { ca, -sa, 0, rr(-size, size) }, { sa, ca, 0, rr(-size, size) }, { 0, 0, s, big ? 0.0f : rr(0, 3000) } };
        memcpy(i->world, w, sizeof w);
        i->flags = CITY_INST_LIVE | 1u << CITY_INST_PASS_SHIFT | (k % 3 ? 2u << CITY_INST_PASS_SHIFT : 0u);
        if (k % 5 == 1) i->flags |= 0x20u << CITY_INST_STENCIL_SHIFT;
        if (k % 13 == 1) i->flags |= CITY_INST_OFFSET;
        if (k % 17 == 2) i->flags |= CITY_INST_BACKING;
        if (k % 97 == 5) i->flags |= CITY_INST_HIDDEN;
        if (k % 101 == 7) i->flags &= ~CITY_INST_LIVE;
        i->fade_near = 0.0f; i->fade_far = 3.4e38f;
        if (!big && k % 4 == 0) i->fade_far = rr(3000, 30000);
        if (!big && k % 4 == 1) i->fade_near = rr(3000, 30000);
        if (k % 2 == 0) i->flags |= pc_city_inst_size_class(diagonal(i) * rr(1.0f, 1.5f)) << CITY_INST_SIZE_SHIFT;    /* its object's box: not smaller */
    }
    memset(&R, 0, sizeof R);
    R.buffers_generation = 1; R.life = life; R.mesh_count = NM; R.instance_count = ni; R.material_count = NMAT;
    R.live_meshes = NM; R.live_instances = ni; R.meshes = M; R.instances = I; R.materials = Mat;
    for (int p = 0; p < 2; p++) { R.bucket_count[p] = p ? 2 : NB; R.buckets[p] = B[p]; R.bucket_of[p] = bo[p]; }
    publish();
}

/* the title's camera (rsx_draw_engine.c eng_camera_send): +X forward, -Y right, +Z up; GL clip space */
static void camera(struct city_cull_view* v, const float pos[3], float yaw, float pitch, float w_over_h)
{
    memset(v, 0, sizeof *v);
    const float cy = cosf(yaw), sy = sinf(yaw), cp = cosf(pitch), sp = sinf(pitch);
    const float X[3] = { cy * cp, sy * cp, sp }, Y[3] = { -sy, cy, 0 }, Z[3] = { -cy * sp, -sy * sp, cp };
    const float n = 10.0f, f = 200000.0f, ty = 0.55f, tx = ty * w_over_h;
    for (int i = 0; i < 3; i++) {
        v->vp[i * 4] = -Y[i] / tx; v->vp[i * 4 + 1] = Z[i] / ty; v->vp[i * 4 + 2] = X[i] * (f + n) / (f - n); v->vp[i * 4 + 3] = X[i];
    }
    v->vp[14] = -2.0f * f * n / (f - n);
    memcpy(v->cam, pos, 12); memcpy(v->eye, pos, 12);
    v->hscale = 1.5f; v->fade_scale = 1.0f; v->pass = CITY_PASS_MAIN; v->flags = CITY_VIEW_OCCLUSION | CITY_VIEW_STENCIL;
    const float xf[8] = { 1, 1, 0.5f, 0, 0, 0, 0.5f, 0 };
    memcpy(v->xf, xf, sizeof xf);
}
static void sun(struct city_cull_view* v, const float at[3], float half)      /* an orthographic shadow map */
{
    memset(v, 0, sizeof *v);
    const float d[3] = { 0.48f, 0.36f, -0.8f }, r[3] = { 0.6f, -0.8f, 0 }, u[3] = { 0.64f, 0.48f, 0.6f };
    for (int i = 0; i < 3; i++) { v->vp[i * 4] = r[i] / half; v->vp[i * 4 + 1] = u[i] / half; v->vp[i * 4 + 2] = d[i] / 30000.0f; }
    v->vp[15] = 1.0f;
    memcpy(v->cam, at, 12); memcpy(v->eye, at, 12);
    v->hscale = 1.0f; v->fade_scale = 1.0f; v->pass = CITY_PASS_SHADOW; v->flags = CITY_VIEW_NODEPTHCUT;
    const float xf[8] = { 1, 1, 0.5f, 0, 0, 0, 0.5f, 0 };
    memcpy(v->xf, xf, sizeof xf);
}

/* ---- the host part --------------------------------------------------------------------------------------------------- */
static void host_tests(void)
{
    struct city_cull_table t[2]; struct city_cull_soa s[2];
    memset(t, 0, sizeof t); memset(s, 0, sizeof s);
    make_city(NI, 60000.0f);
    for (uint32_t p = 0; p < 2; p++) {
        CHECK(city_cull_table_build(&t[p], &R, p) == 1, "first build");
        CHECK(city_cull_table_build(&t[p], &R, p) == 0, "the same registry gives the same list");
        uint32_t want = 0, at = 0, prev = 0;
        static uint8_t in[NI]; memset(in, 0, sizeof in);
        for (uint32_t i = 0; i < NI; i++) {
            const struct city_mesh* m = &M[I[i].mesh];
            want += (I[i].flags & 1u) && (I[i].flags >> (8 + p) & 1u) && (m->flags & 1u) && bo[p][m->material] != PC_CITY_NONE && !(p && (m->flags & CITY_MESH_NOSHADOW));
        }
        CHECK(t[p].nslot == want, "pass %u: %u slots, want %u", p, t[p].nslot, want);
        for (uint32_t g = 0; g < t[p].ngroup; g++) {
            const struct city_cull_group* G = &t[p].group[g];
            CHECK(G->first == at && G->cap, "group %u starts at %u, want %u", g, G->first, at);
            CHECK(!g || G->bucket >= prev, "buckets in order"); prev = G->bucket;
            for (uint32_t k = 0; k < G->cap; k++) {
                const struct city_cull_slot* S = &t[p].slot[at + k];
                CHECK(S->group == g && !in[S->instance], "slot %u", at + k); in[S->instance] = 1;
                CHECK(bo[p][M[I[S->instance].mesh].material] == G->bucket, "slot %u bucket", at + k);
                const uint32_t f = I[S->instance].flags;
                CHECK((p == CITY_PASS_MAIN ? (f & CITY_INST_STATE_MASK & ~CITY_INST_OFFSET) | (f & CITY_INST_BACKING ? CITY_INST_OFFSET : 0u) : f & CITY_INST_STATE_MASK) == (G->state & CITY_INST_STATE_MASK), "slot %u state", at + k);
                CHECK(!k || t[p].slot[at + k - 1].instance < S->instance, "registration order");
            }
            at += G->cap;
        }
        CHECK(at == t[p].nslot, "groups cover the list");
        CHECK(city_cull_soa_build(&s[p], &t[p], &R) == 0, "soa");
    }
    uint32_t* cmd = malloc(NI * 20u); uint32_t* vis = malloc(NI * 4u); uint32_t cnt[1024];
    unsigned long long drawn = 0, tested = 0, onscreen = 0, nsmall = 0;
    CHECK(pc_city_inst_size_class(199.99f) == 16u && pc_city_inst_size_class(200.0f) == 17u && pc_city_size_bound(16) == 200.0f, "200 is a border of the size classes");
    CHECK(pc_city_inst_size_class(0.0f) == 1u && pc_city_inst_size_class(NAN) == 31u && pc_city_inst_size_class(1e9f) == 31u, "size classes at the ends");
    for (int f = 0; f < 600; f++) {
        struct city_cull_view v;
        const float pos[3] = { rr(-60000, 60000), rr(-60000, 60000), rr(100, 9000) };
        if (f % 3 == 2) sun(&v, pos, rr(2000, 20000)); else camera(&v, pos, rr(0, 6.28f), rr(-0.7f, 0.3f), 16.0f / 9.0f);
        if (f % 5 == 1) { v.nplane = 1; v.plane[0][2] = 1.0f; v.plane[0][3] = -500.0f; }
        v.fade_scale = f % 4 == 3 ? 1.7f : 1.0f;
        if (f % 6 == 5) { v.min_size = 200.0f; v.fade_zero = 15000.0f; }        /* a far shadow map */
        const float port[4] = { 0, 0, f % 3 == 2 ? 1024.0f : 1280.0f, f % 3 == 2 ? 1024.0f : 720.0f };
        struct city_cull_params P;
        city_cull_params_make(&P, &v, port, (uint32_t)port[2], (uint32_t)port[3], 1, &R, &t[v.pass], 0, 0);
        const uint32_t n = city_cull_cpu(&P, &t[v.pass], &s[v.pass], &R, cmd, vis, cnt);
        uint32_t want = 0;
        for (uint32_t g = 0; g < t[v.pass].ngroup; g++) {
            const struct city_cull_group* G = &t[v.pass].group[g];
            uint32_t at = G->first, near_n = 0;
            for (int b = 0; b < 4; b++) {
                for (uint32_t k = 0; k < G->cap; k++) {
                    const uint32_t id = t[v.pass].slot[G->first + k].instance;
                    if (city_cull_one(&P, &M[I[id].mesh], &I[id]) != b) continue;
                    CHECK(vis[at] == id && cmd[at * 5 + 4] == at && cmd[at * 5] == 36 && cmd[at * 5 + 1] == 1, "view %d group %u place %u: %u, want %u", f, g, at, vis[at], id);
                    at++;
                }
                if (b == 1) near_n = at - G->first;
            }
            CHECK(cnt[g] == at - G->first && cnt[t[v.pass].ngroup + g] == near_n, "view %d group %u count %u, want %u", f, g, cnt[g], at - G->first);
            want += at - G->first;
        }
        CHECK(n == want, "view %d: %u draws, want %u", f, n, want);
        drawn += n; tested += t[v.pass].nslot;
        /* the limits, against the same view without them */
        if (v.min_size > 0.0f) {
            struct city_cull_view v0 = v; v0.min_size = v0.fade_zero = 0.0f;
            struct city_cull_params P0; city_cull_params_make(&P0, &v0, port, (uint32_t)port[2], (uint32_t)port[3], 1, &R, &t[v.pass], 0, 0);
            for (uint32_t k = 0; k < t[v.pass].nslot; k++) {
                struct city_instance J = I[t[v.pass].slot[k].instance];
                const uint32_t cl = J.flags >> CITY_INST_SIZE_SHIFT & CITY_INST_SIZE_MASK; const float d = diagonal(&J);
                if (!cl && fabsf(d - 200.0f) < 0.01f) continue;
                const int hide = cl ? cl < CITY_INST_SIZE_MASK && pc_city_size_bound(cl) <= 200.0f : d < 200.0f, got = city_cull_one(&P, &M[J.mesh], &J);
                if (J.fade_near < 15000.0f) J.fade_near = 0.0f;
                if (J.fade_far < 15000.0f) J.fade_far = 0.0f;
                CHECK(got == (hide ? -1 : city_cull_one(&P0, &M[J.mesh], &J)), "view %d: the limits, slot %u, %.1f large, class %u", f, k, d, cl);
                nsmall += (unsigned)hide;
            }
        }
        /* what was dropped has no point on screen */
        for (uint32_t k = 0; k < t[v.pass].nslot; k++) {
            const uint32_t id = t[v.pass].slot[k].instance;
            const struct city_mesh* m = &M[I[id].mesh];
            struct city_instance J = I[id];
            J.fade_near = 0; J.fade_far = 3.4e38f; J.flags &= ~CITY_INST_HIDDEN;
            struct city_cull_params Pn = P; Pn.misc[3] = 0; Pn.o[3] = 0;
            if (city_cull_one(&Pn, m, &J) >= 0) continue;
            for (int q = 0; q < 12; q++) {
                float o[3], r[3], c[4];
                for (int a = 0; a < 3; a++) o[a] = q < 8 ? (q >> a & 1 ? m->box_max[a] : m->box_min[a]) : rr(m->box_min[a], m->box_max[a]);
                for (int a = 0; a < 3; a++) r[a] = J.world[a][0] * o[0] + J.world[a][1] * o[1] + J.world[a][2] * o[2] + (J.world[a][3] - v.cam[a]);
                int cut = 0;
                for (uint32_t k2 = 0; k2 < v.nplane; k2++) cut |= v.plane[k2][2] * (r[2] + v.cam[2]) + v.plane[k2][3] < 0.0f;
                for (int a = 0; a < 4; a++) c[a] = P.row[a][0] * r[0] + P.row[a][1] * r[1] + P.row[a][2] * r[2] + P.row[a][3];
                if (cut || c[3] < 1.0f - 1e-6f || fabsf(c[0]) > c[3] * 0.999f || fabsf(c[1]) > c[3] * 0.999f || c[2] < 0.001f * c[3] || c[2] > 0.999f * c[3]) continue;
                /* inside: allowed only for an object between the sample lines, less than a pixel wide or high */
                float lo[2] = { 1e30f, 1e30f }, hi[2] = { -1e30f, -1e30f };
                for (int e = 0; e < 8; e++) {
                    float w[3], h[4];
                    for (int a = 0; a < 3; a++) w[a] = J.world[a][0] * (e & 1 ? m->box_max[0] : m->box_min[0]) + J.world[a][1] * (e & 2 ? m->box_max[1] : m->box_min[1]) +
                                                       J.world[a][2] * (e & 4 ? m->box_max[2] : m->box_min[2]) + (J.world[a][3] - v.cam[a]);
                    for (int a = 0; a < 4; a++) h[a] = P.row[a][0] * w[0] + P.row[a][1] * w[1] + P.row[a][2] * w[2] + P.row[a][3];
                    for (int a = 0; a < 2; a++) { const float x = (h[a] / h[3] * 0.5f + 0.5f) * port[2 + a]; if (x < lo[a]) lo[a] = x; if (x > hi[a]) hi[a] = x; }
                }
                CHECK(floorf(hi[0] - 0.5f) < ceilf(lo[0] - 0.5f) || floorf(hi[1] - 0.5f) < ceilf(lo[1] - 0.5f), "view %d: instance %u dropped but on screen", f, id);
                onscreen++;
                break;
            }
        }
    }
    printf("host: 600 views, %llu objects tested, %llu drawn; %llu dropped ones on screen, all between the sample lines; %llu below a far shadow map's size\n", tested, drawn, onscreen, nsmall);
    CHECK(nsmall > 1000, "the limits were tested");
    /* garbage: nothing may leave the arrays */
    for (uint32_t k = 0; k < NI; k += 3) { union { uint32_t u; float f; } x; x.u = (uint32_t)(rs * k) | 0x7F800000u; I[k].world[k % 3][k % 4] = x.f; I[k].fade_far = k % 2 ? x.f : -1.0f; }
    for (uint32_t k = 0; k < NI; k += 50) I[k].mesh = 0xFFFFFF00u + k;
    for (uint32_t k = 0; k < NM; k += 9) M[k].material = 0xFFFFFFF0u;
    publish();
    for (uint32_t p = 0; p < 2; p++) {
        CHECK(city_cull_table_build(&t[p], &R, p) >= 0 && !city_cull_soa_build(&s[p], &t[p], &R), "garbage build");
        struct city_cull_view v; const float pos[3] = { 0, 0, 500 }, port[4] = { 0, 0, 1280, 720 };
        if (p) sun(&v, pos, 8000); else camera(&v, pos, 1, 0, 1.7f);
        v.vp[5] = p ? 0.0f : INFINITY; v.min_size = p ? NAN : INFINITY; v.fade_zero = p ? INFINITY : NAN;
        struct city_cull_params P;
        city_cull_params_make(&P, &v, port, 1280, 720, 1, &R, &t[p], 0, 0);
        const uint32_t n = city_cull_cpu(&P, &t[p], &s[p], &R, cmd, vis, cnt);
        CHECK(n <= t[p].nslot, "garbage count");
    }
    /* the pyramid's sizes: every level half the one before, rounded up, down to one texel */
    for (uint32_t w = 1; w < 5000; w = w * 3 / 2 + 1) for (uint32_t h = 1; h < 3000; h = h * 5 / 3 + 1) {
        struct city_cull_view v; const float pos[3] = { 0, 0, 0 }, port[4] = { 0, 0, (float)w, (float)h };
        camera(&v, pos, 0, 0, 1);
        struct city_cull_params P;
        city_cull_params_make(&P, &v, port, w, h, 1, &R, &t[0], 0, 0);
        const uint32_t l = P.c[3] - 1u;
        CHECK(P.c[3] && P.c[3] <= CITY_CULL_LEVELS && (P.p[0] + (1u << l) - 1u) >> l == 1u && (P.p[1] + (1u << l) - 1u) >> l == 1u, "pyramid of %ux%u", w, h);
    }
    free(cmd); free(vis);
    for (int p = 0; p < 2; p++) { city_cull_table_free(&t[p]); city_cull_soa_free(&s[p]); }
}

/* ---- the lists made from what moved: word for word the ones made from everything ------------------------------------------ */
static double ms_now(void) { LARGE_INTEGER c, f; QueryPerformanceCounter(&c); QueryPerformanceFrequency(&f); return (double)c.QuadPart * 1000.0 / (double)f.QuadPart; }
static int same_list(const struct city_cull_table* a, const struct city_cull_table* b)
{
    return a->nslot == b->nslot && a->ngroup == b->ngroup && !memcmp(a->slot, b->slot, a->nslot * sizeof *a->slot) && !memcmp(a->group, b->group, a->ngroup * sizeof *a->group);
}
static void moved_tests(void)
{
    static struct city_cull_table whole[2], list[2][2]; static struct city_cull_inc inc[2];
    int at[2] = { 0, 0 };
    uint32_t some = 0, same = 0;
    make_city(NI, 60000.0f);
    R.instance_count = NI / 2u; publish();                 /* (the other half comes later) */
    double tw = 0, ti = 0;
    for (uint32_t round = 0; round < 3000; round++) {
        const uint32_t kind = (uint32_t)(rnd() * 12.0f), n = kind == 0 ? 0u : kind < 8 ? 1u + (uint32_t)(rnd() * 40.0f) : kind < 11 ? (uint32_t)(rnd() * 900.0f) : (uint32_t)(rnd() * 9000.0f);
        for (uint32_t k = 0; k < n; k++) {
            const uint32_t i = (uint32_t)(rnd() * (float)R.instance_count) % R.instance_count, w = (uint32_t)(rnd() * 5.0f);
            if (w < 3) I[i].flags ^= CITY_INST_LIVE;
            else if (w == 3) { const float q = rnd(); I[i].flags ^= q < 0.4f ? CITY_INST_OFFSET : q < 0.6f ? CITY_INST_BACKING : 0x20u << CITY_INST_STENCIL_SHIFT; }
            else I[i].mesh = (uint32_t)(rnd() * (float)NM) % NM;
        }
        if (round % 7u == 3u) { const uint32_t p = round & 1u, m = (uint32_t)(rnd() * (float)NMAT) % NMAT, nb = p ? 2u : NB; bo[p][m] = rnd() < 0.3f ? PC_CITY_NONE : (uint32_t)(rnd() * (float)nb) % nb; }
        if (round % 50u == 9u) M[(uint32_t)(rnd() * (float)NM) % NM].flags ^= rnd() < 0.5f ? CITY_MESH_ALPHATEST : CITY_MESH_TWOSIDED;
        if (round % 400u == 100u) R.bucket_count[0] = NB - 3u; else if (round % 400u == 200u) R.bucket_count[0] = NB;      /* (rows come and go) */
        if (round % 40u == 0 && R.instance_count < NI) R.instance_count += 200u < NI - R.instance_count ? 200u : NI - R.instance_count;
        publish();
        if (round % 400u == 100u || round % 400u == 200u) R.moved = NULL;       /* not known */
        if (round % 97u == 5u) publish();                  /* a generation nobody looked at */
        for (uint32_t p = 0; p < 2; p++) {
            const double a = ms_now();
            const int cw = city_cull_table_build(&whole[p], &R, p);
            const double b = ms_now();
            const int ci = city_cull_inc_keys(&inc[p], &R, p);
            CHECK(ci >= 0 && (ci || !cw), "round %u pass %u: changed %d, from what moved %d", round, p, cw, ci);
            if (ci) { CHECK(!city_cull_inc_make(&inc[p], round ? &list[p][at[p]] : NULL, &list[p][!at[p]]), "made"); at[p] = !at[p]; }
            const double c = ms_now();
            if (!inc[p].all) { tw += b - a; ti += c - b; some++; }
            same += !ci;
            CHECK(same_list(&whole[p], &list[p][at[p]]), "round %u pass %u: the lists differ (%u moved, all %d)", round, p, inc[p].nmv, inc[p].all);
            if (!ci) CHECK(!cw, "the same list");
        }
        if (fails > 20) break;
    }
    CHECK(some > 4000 && same > 100, "%u lists made from what moved, %u stayed", some, same);
    printf("lists from what moved: %u, %.3f ms each; the same from everything %.3f ms (%u instances)\n", some, ti / some, tw / some, NI);
    /* a load that comes in: 60 objects a frame */
    double best_w = 1e9, best_i = 1e9;
    for (int k = 0; k < 50; k++) {
        for (uint32_t j = 0; j < 60; j++) I[(uint32_t)(rnd() * (float)NI) % NI].flags ^= CITY_INST_LIVE;
        publish();
        const double a = ms_now(); city_cull_table_build(&whole[0], &R, 0); city_cull_table_copy(&whole[1], &whole[0]);
        const double b = ms_now(); if (city_cull_inc_keys(&inc[0], &R, 0)) { city_cull_inc_make(&inc[0], &list[0][at[0]], &list[0][!at[0]]); at[0] = !at[0]; }
        const double c = ms_now();
        if (b - a < best_w) best_w = b - a;
        if (c - b < best_i) best_i = c - b;
        CHECK(same_list(&whole[0], &list[0][at[0]]), "60 a frame");
    }
    printf("60 objects a frame: %.3f ms, from everything %.3f ms\n", best_i, best_w);
    for (int p = 0; p < 2; p++) { city_cull_table_free(&whole[p]); city_cull_table_free(&list[p][0]); city_cull_table_free(&list[p][1]); city_cull_inc_free(&inc[p]); }
}

/* ---- generations: the main thread decides, the marks come 0 .. 4 frames later, presents go on (also repeated ones) ---- */
#define SN 300u
#define QN 64u
static struct { uint32_t pass, g, seen; int done; uint8_t set[SN]; } Q[QN];     /* decisions whose frame is not off the GPU; done: presents since the mark */
static int listed(const struct city_cull_table* t, const uint8_t* set)     /* the list is exactly the set */
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < SN; i++) n += set[i];
    if (!t || t->nslot != n) return 0;
    for (uint32_t k = 0; k < n; k++) if (t->slot[k].instance >= SN || !set[t->slot[k].instance]) return 0;
    return 1;
}
static int64_t s_clock = 1000;
static int64_t test_clock(void) { return s_clock; }
static void generation_tests(void)
{
    city_cull_gen_clock = test_clock;
    static uint32_t gone_at[SN][2];         /* the present that published an object's leaving */
    uint32_t frame = 0, head = 0, tail = 0, refused_at = 0, owned = 0, trials = 0, late = 0, off = 0, fails_made = 0, back = 0, wait = 0, next_fail = 1000;
    make_city(SN, 5000.0f);
    CHECK(!pc_city_cull_take(0) && !pc_city_cull_refused(0), "no backend: the game's");
    city_cull_gen_start(1);
    CHECK(pc_city_cull_take(0) == CITY_GENERATION_TRIAL, "the trial comes first");
    int was_on[2] = { 0, 0 };
    for (uint32_t step = 0; step < 60000; step++) {
        /* a present: the registry's changes, then the lists */
        frame++;
        if (rnd() < 0.3f) {
            for (int n = (int)rr(1, 6); n--; ) {
                const uint32_t i = (uint32_t)(rnd() * (SN - 1)), p = rnd() < 0.5f;
                int busy = 0;               /* pc_city.c gives a place away only when nobody can draw the old object any more */
                for (uint32_t p2 = 0; p2 < 2; p2++) busy |= !city_life_has(&life[i][p2], gen) && life[i][p2].until && (int32_t)(pc_city_cull_settled() - gone_at[i][p2]) < 0;
                if (!busy) I[i].flags ^= p ? CITY_INST_LIVE : (rnd() < 0.5f ? 1u : 2u) << CITY_INST_PASS_SHIFT;
            }
            static struct city_life old[SN][2]; memcpy(old, life, sizeof old);
            publish();
            for (uint32_t i = 0; i < SN; i++) for (uint32_t p = 0; p < 2; p++) if (life[i][p].until == gen && old[i][p].until != gen) gone_at[i][p] = frame;
        }
        city_cull_gen_frame(&R, frame);
        for (uint32_t q = tail; q != head; q++) if (Q[q % QN].done) Q[q % QN].done++;
        while (tail != head && Q[tail % QN].done > 3) tail++;
        /* nothing a frame on its way draws may count as settled */
        const uint32_t S = pc_city_cull_settled();
        CHECK((int32_t)(frame - S) >= 0, "settled is not ahead");
        for (uint32_t q = tail; q != head; q++) if (Q[q % QN].g != CITY_GENERATION_TRIAL && Q[q % QN].g)
            for (uint32_t i = 0; i < SN; i++) if (Q[q % QN].set[i] && !city_life_has(&life[i][Q[q % QN].pass], gen))
                CHECK((int32_t)(S - gone_at[i][Q[q % QN].pass]) < 0, "present %u: object %u left at %u and counts as settled at %u, a frame that draws it is on its way", frame, i, gone_at[i][Q[q % QN].pass], S);
        /* the main thread: a frame's decisions, when it is not too far ahead */
        uint32_t waiting = 0; for (uint32_t q = tail; q != head; q++) waiting += !Q[q % QN].done;
        if (waiting < 8 && head - tail < QN - 2 && rnd() < 0.9f) for (uint32_t p = 0; p < 2; p++) {
            const uint32_t g = pc_city_cull_take(p);
            if (!g) { off++; CHECK(pc_city_cull_refused(p), "0 only for a refused pass"); continue; }
            CHECK(!pc_city_cull_refused(p), "refused only when nothing is on its way");
            if (p == 1 && refused_at) CHECK(g == CITY_GENERATION_TRIAL, "a refused pass owns nothing new");
            Q[head % QN].pass = p; Q[head % QN].g = g; Q[head % QN].done = 0; Q[head % QN].seen = 0;
            for (uint32_t i = 0; i < SN; i++) Q[head % QN].set[i] = g != CITY_GENERATION_TRIAL && city_life_has(&life[i][p], g) && bo[p][M[I[i].mesh].material] != PC_CITY_NONE;
            head++;
        }
        if (step == 30000) { pc_city_cull_refuse(1, "test"); refused_at = frame; }
        /* the draw thread: some of the marks, in order; now and then it hangs for a while */
        if (wait) { wait--; continue; }
        if (rnd() < 0.002f) wait = (uint32_t)rr(5, 50);
        for (uint32_t q = tail, n = (uint32_t)rr(0, 6); q != head && n; q++) {
            if (Q[q % QN].done) continue;
            n--;
            const uint32_t p = Q[q % QN].pass, g = Q[q % QN].g;
            const int fail = p == 0 && g != CITY_GENERATION_TRIAL && step >= next_fail;
            if (fail) next_fail = step + 4000;        /* seldom enough for the pass to come back each time */
            for (int c = p ? 3 : 1; c--; ) {        /* three cascades, one decision */
                const struct city_cull_table* t = city_cull_gen_mark(p, g);
                if (g == CITY_GENERATION_TRIAL) { trials++; if (t) { city_cull_gen_result(p, 1, ""); if (!was_on[p]) back++; was_on[p] = 1; } continue; }
                owned++; late += g != gen;
                CHECK(listed(t, Q[q % QN].set), "present %u, pass %u, generation %u (now %u): not the set its frame left out", frame, p, g, gen);
                if (t && t->nslot) city_cull_gen_result(p, !fail, "test");
                if (fail) { fails_made++; was_on[p] = 0; }
            }
            Q[q % QN].done = 1;
        }
    }
    CHECK(pc_city_cull_refused(1) && !pc_city_cull_take(1), "the refused pass ended");
    CHECK(owned > 50000 && late > 1000, "the marks were tested: %u, %u late", owned, late);
    CHECK(fails_made >= 14 && back == fails_made + 2, "%u failures, %u starts", fails_made, back);
    printf("host: generations: 60000 presents, %u marks with their own set (%u of an older generation), %u on trial, %u failures, %u starts, refused at %u, %u frames without the city after it\n",
           owned, late, trials, fails_made, back, refused_at, off);
    /* three failures close together: refused; its last frames are drawn even when no mark comes after them for a while */
    city_cull_gen_stop();
    city_cull_gen_start(0);
    CHECK(pc_city_cull_refused(1), "refused stays refused");
    uint32_t g = 0;
    for (int k = 0; k < 3; k++) {
        city_cull_gen_frame(&R, ++frame);
        CHECK(pc_city_cull_take(0) == CITY_GENERATION_TRIAL, "trial %d", k);
        CHECK(city_cull_gen_mark(0, CITY_GENERATION_TRIAL) != NULL, "trial %d draws", k); city_cull_gen_result(0, 1, "");
        g = pc_city_cull_take(0);
        CHECK(g == gen, "on: the newest generation");
        CHECK(city_cull_gen_mark(0, g) != NULL, "its mark"); city_cull_gen_result(0, 0, "test");
    }
    for (int k = 0; k < 30; k++) city_cull_gen_frame(&R, ++frame);
    CHECK(!pc_city_cull_refused(0) && city_cull_gen_mark(0, g), "the frames that left the city out are still drawn");
    for (int k = 0; k < 70; k++) city_cull_gen_frame(&R, ++frame);
    CHECK(pc_city_cull_refused(0) && !pc_city_cull_take(0), "nothing comes any more: over");
    /* it rests 30 s, then one trial; the first failure from there is the next rest, twice as long, up to 480 s */
    for (int k = 0, rest = 30; k < 7; k++, rest = rest < 480 ? rest * 2 : 480) {
        s_clock += rest - 1; for (int q = 0; q < 5; q++) city_cull_gen_frame(&R, ++frame);
        CHECK(pc_city_cull_refused(0) && !pc_city_cull_take(0), "rest %d: still the old path after %d s", k, rest - 1);
        s_clock++; city_cull_gen_frame(&R, ++frame);
        CHECK(!pc_city_cull_refused(0) && pc_city_cull_take(0) == CITY_GENERATION_TRIAL, "rest %d of %d s is over: a trial", k, rest);
        CHECK(city_cull_gen_mark(0, CITY_GENERATION_TRIAL) != NULL, "the trial draws"); city_cull_gen_result(0, 1, "");
        g = pc_city_cull_take(0);
        CHECK(g == gen && city_cull_gen_mark(0, g) != NULL, "on again");
        if (k == 6) break;
        city_cull_gen_result(0, 0, "test");
        for (int q = 0; q < 62; q++) city_cull_gen_frame(&R, ++frame);
    }
    /* it draws again and stays; the pass that was refused by hand does not come back; a new failure long after starts anew */
    for (int k = 0; k < 4000; k++) { city_cull_gen_frame(&R, ++frame); g = pc_city_cull_take(0); CHECK(g == gen && city_cull_gen_mark(0, g) != NULL, "stays on"); city_cull_gen_result(0, 1, ""); }
    s_clock += 100000; city_cull_gen_frame(&R, ++frame);
    CHECK(pc_city_cull_refused(1) && !pc_city_cull_take(1), "refused by hand: for good");
    city_cull_gen_result(0, 0, "test");
    for (int q = 0; q < 62; q++) city_cull_gen_frame(&R, ++frame);
    CHECK(pc_city_cull_take(0) == CITY_GENERATION_TRIAL, "one failure long after the last: only a new trial");
    city_cull_gen_stop();
}

/* ---- the GPU part ---------------------------------------------------------------------------------------------------- */
#define IFN(X) X(vkCreateInstance) X(vkEnumerateInstanceVersion)
#define VFN(X) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) X(vkGetPhysicalDeviceFeatures) X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkEnumerateDeviceExtensionProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr) X(vkGetDeviceQueue) \
    X(vkCreateBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) X(vkAllocateMemory) X(vkMapMemory) X(vkCreateImage) \
    X(vkGetImageMemoryRequirements) X(vkBindImageMemory) X(vkCreateImageView) X(vkCreateRenderPass) X(vkCreateFramebuffer) X(vkCreateShaderModule) \
    X(vkCreateGraphicsPipelines) X(vkCreatePipelineLayout) X(vkCreateDescriptorSetLayout) X(vkCreateDescriptorPool) X(vkAllocateDescriptorSets) \
    X(vkUpdateDescriptorSets) X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkQueueSubmit) \
    X(vkQueueWaitIdle) X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdBindIndexBuffer) \
    X(vkCmdPushConstants) X(vkCmdDrawIndexed) X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdPipelineBarrier) X(vkCmdCopyImageToBuffer) \
    X(vkCmdClearColorImage) X(vkCmdClearDepthStencilImage) X(vkDeviceWaitIdle) X(vkDestroyDevice) \
    X(vkCreateQueryPool) X(vkCmdResetQueryPool) X(vkCmdBeginQuery) X(vkCmdEndQuery) X(vkGetQueryPoolResults)
#define X(n) static PFN_##n n;
IFN(X) VFN(X)
#undef X
#define VK(e) do { VkResult r_ = (e); if (r_ != VK_SUCCESS) { printf("FAIL %s = %d (line %d)\n", #e, (int)r_, __LINE__); exit(1); } } while (0)
#define W 1283u     /* odd on purpose: the pyramid's edges */
#define H 717u
static VkDevice dev; static VkPhysicalDevice phys; static VkQueue queue; static VkPhysicalDeviceMemoryProperties mp;
static VkCommandBuffer cb; static VkPipeline gp; static VkPipelineLayout gpl; static VkDescriptorSetLayout gdsl; static VkDescriptorPool gdp;
static VkRenderPass rp; static VkFramebuffer fb; static VkImage col, dep; static VkImageView colv, depv;
static struct { VkBuffer b; void* p; } bmesh, binst, bidx, ball, bread;
static unsigned long long nbind, nset;
static VkQueryPool qp;     /* the primitives the GPU was given: what it really drew */

static int has_mt(uint32_t bits, VkMemoryPropertyFlags f) { for (uint32_t i = 0; i < mp.memoryTypeCount; i++) if ((bits >> i & 1) && (mp.memoryTypes[i].propertyFlags & f) == f) return 1; return 0; }
static uint32_t mt(uint32_t bits, VkMemoryPropertyFlags f) { for (uint32_t i = 0; i < mp.memoryTypeCount; i++) if ((bits >> i & 1) && (mp.memoryTypes[i].propertyFlags & f) == f) return i; return 0; }
static void mkbuf(void* out, VkDeviceSize n, VkBufferUsageFlags u)
{
    struct { VkBuffer b; void* p; }* o = out; VkDeviceMemory m;
    VkBufferCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = n, .usage = u };
    VK(vkCreateBuffer(dev, &ci, NULL, &o->b));
    VkMemoryRequirements r; vkGetBufferMemoryRequirements(dev, o->b, &r);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = mt(r.memoryTypeBits, (u & VK_BUFFER_USAGE_TRANSFER_DST_BIT) && has_mt(r.memoryTypeBits, 14) ? 14 : 6) };   /* read back: cached */
    VK(vkAllocateMemory(dev, &ai, NULL, &m)); VK(vkBindBufferMemory(dev, o->b, m, 0)); VK(vkMapMemory(dev, m, 0, VK_WHOLE_SIZE, 0, &o->p));
}
static void mkimg(VkImage* i, VkImageView* v, VkFormat f, VkImageUsageFlags u, VkImageAspectFlags a)
{
    VkDeviceMemory m;
    VkImageCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = f, .extent = { W, H, 1 }, .mipLevels = 1,
                             .arrayLayers = 1, .samples = 1, .usage = u };
    VK(vkCreateImage(dev, &ci, NULL, i));
    VkMemoryRequirements r; vkGetImageMemoryRequirements(dev, *i, &r);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = mt(r.memoryTypeBits, 1) };
    VK(vkAllocateMemory(dev, &ai, NULL, &m)); VK(vkBindImageMemory(dev, *i, m, 0));
    VkImageViewCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = *i, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = f, .subresourceRange = { a, 0, 1, 0, 1 } };
    VK(vkCreateImageView(dev, &vi, NULL, v));
}
static VkShaderModule shader(const char* src, int stage)
{
    static uint32_t w[16384]; char log[2048] = ""; uint32_t n = 0; VkShaderModule m;
    if (rsx_glsl_to_spirv(src, stage, w, 16384, &n, log, sizeof log) || !n) { printf("FAIL shader: %s\n", log); exit(1); }
    VkShaderModuleCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = n * 4u, .pCode = w };
    VK(vkCreateShaderModule(dev, &ci, NULL, &m)); return m;
}
static const char VS[] = "#version 450\n"
"struct Mesh { uint a, b; int c; uint d; vec4 s; vec3 mn; uint e; vec3 mx; uint f; }; struct Inst { vec4 r0, r1, r2; uint mesh, flags; float n, f; };\n"
"layout(std430, binding = 0) readonly buffer A { Mesh mesh[]; }; layout(std430, binding = 1) readonly buffer B { Inst inst[]; }; layout(std430, binding = 2) readonly buffer C { uint vis[]; };\n"
"layout(push_constant) uniform P { vec4 row[4]; vec4 cam; } p; layout(location = 0) flat out uint id;\n"
"void main() { id = vis[gl_InstanceIndex]; Inst I = inst[id]; Mesh M = mesh[I.mesh]; int v = gl_VertexIndex;\n"
" vec3 q = vec3((v & 1) != 0 ? M.mx.x : M.mn.x, (v & 2) != 0 ? M.mx.y : M.mn.y, (v & 4) != 0 ? M.mx.z : M.mn.z);\n"
" vec4 r = vec4(dot(I.r0.xyz, q) + (I.r0.w - p.cam.x), dot(I.r1.xyz, q) + (I.r1.w - p.cam.y), dot(I.r2.xyz, q) + (I.r2.w - p.cam.z), 1.0);\n"
" gl_Position = vec4(dot(p.row[0], r), dot(p.row[1], r), dot(p.row[2], r), dot(p.row[3], r)); }\n";
static const char FS[] = "#version 450\nlayout(location = 0) flat in uint id; layout(location = 0) out uint o; void main() { o = id + 1u; }\n";

static VkDescriptorSet sets[4096]; static uint32_t nsets;
static struct { float row[4][4], cam[4]; } push;
static void bind_common(VkCommandBuffer c, VkBuffer vb, VkDeviceSize off, VkDeviceSize n)
{
    const VkDescriptorSet s = sets[nsets++ % 4096];
    VkDescriptorBufferInfo bi[3] = { { bmesh.b, 0, VK_WHOLE_SIZE }, { binst.b, 0, VK_WHOLE_SIZE }, { vb, off, n } };
    VkWriteDescriptorSet w = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = s, .descriptorCount = 3, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = bi };
    vkUpdateDescriptorSets(dev, 1, &w, 0, NULL);
    vkCmdBindPipeline(c, 0, gp);
    vkCmdBindDescriptorSets(c, 0, gpl, 0, 1, &s, 0, NULL);
    vkCmdBindIndexBuffer(c, bidx.b, 0, VK_INDEX_TYPE_UINT16);
    vkCmdPushConstants(c, gpl, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof push, &push);
    const VkViewport vp = { 0, 0, W, H, 0, 1 }; const VkRect2D sc = { { 0, 0 }, { W, H } };
    vkCmdSetViewport(c, 0, 1, &vp); vkCmdSetScissor(c, 0, 1, &sc);
}
int  pc_city_vk_buffers_get(struct pc_city_vk_buffers* o)
{ memset(o, 0, sizeof *o); o->mesh = bmesh.b; o->mesh_bytes = sizeof M; o->instance = binst.b; o->instance_bytes = sizeof I; return bmesh.b != 0; }
void pc_city_vk_sync(VkCommandBuffer c) { (void)c; nset++; }
int  pc_city_vk_bind_pass(VkCommandBuffer c, uint32_t pass, VkBuffer v, VkDeviceSize o, VkDeviceSize n) { (void)pass; bind_common(c, v, o, n); return 1; }
int  pc_city_vk_bind_bucket(VkCommandBuffer c, uint32_t pass, uint32_t b) { (void)c; (void)pass; (void)b; nbind++; return 1; }

static void full(void)
{
    VkMemoryBarrier m = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &m, 0, NULL, 0, NULL);
}
static void begin(void)
{ VkCommandBufferBeginInfo b = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT }; VK(vkBeginCommandBuffer(cb, &b)); }
static void submit(void)
{ full(); VK(vkEndCommandBuffer(cb)); VkSubmitInfo s = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb }; VK(vkQueueSubmit(queue, 1, &s, 0)); VK(vkQueueWaitIdle(queue)); }
static void clear(void)
{
    const VkClearColorValue c0 = { .uint32 = { 0 } }; const VkClearDepthStencilValue d1 = { 1.0f, 0 };
    const VkImageSubresourceRange cr = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }, dr = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 };
    full(); vkCmdClearColorImage(cb, col, VK_IMAGE_LAYOUT_GENERAL, &c0, 1, &cr); vkCmdClearDepthStencilImage(cb, dep, VK_IMAGE_LAYOUT_GENERAL, &d1, 1, &dr); full();
}
static void pass_begin(void)
{ VkRenderPassBeginInfo r = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = rp, .framebuffer = fb, .renderArea = { { 0, 0 }, { W, H } } }; full(); vkCmdBeginRenderPass(cb, &r, VK_SUBPASS_CONTENTS_INLINE); }
static void read_back(uint32_t* c, float* d)
{
    VkBufferImageCopy k = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { W, H, 1 } };
    full(); vkCmdCopyImageToBuffer(cb, col, VK_IMAGE_LAYOUT_GENERAL, bread.b, 1, &k);
    k.bufferOffset = W * H * 4; k.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT; vkCmdCopyImageToBuffer(cb, dep, VK_IMAGE_LAYOUT_GENERAL, bread.b, 1, &k);
    submit(); memcpy(c, bread.p, W * H * 4); memcpy(d, (char*)bread.p + W * H * 4, W * H * 4);
}

static int gpu_open(struct pc_city_cull_vk_dev* cd)
{
    HMODULE l = LoadLibraryA("vulkan-1.dll");
    PFN_vkGetInstanceProcAddr gipa = l ? (PFN_vkGetInstanceProcAddr)(void*)GetProcAddress(l, "vkGetInstanceProcAddr") : NULL;
    if (!gipa) return 0;
#define X(n) n = (PFN_##n)gipa(NULL, #n);
    IFN(X)
#undef X
    VkInstance in; VkApplicationInfo ai = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_0 };
    VkInstanceCreateInfo ii = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &ai };
    if (vkCreateInstance(&ii, NULL, &in) != VK_SUCCESS) return 0;
#define X(n) n = (PFN_##n)gipa(in, #n);
    VFN(X)
#undef X
    uint32_t n = 8; VkPhysicalDevice pd[8]; vkEnumeratePhysicalDevices(in, &n, pd);
    if (!n) return 0;
    const char* pick = getenv("TEST_GPU"); const uint32_t pi = pick ? (uint32_t)atoi(pick) : 0u;
    phys = pd[pi < n ? pi : 0];
    VkPhysicalDeviceProperties pr; vkGetPhysicalDeviceProperties(phys, &pr);
    VkPhysicalDeviceFeatures have, want; memset(&want, 0, sizeof want); vkGetPhysicalDeviceFeatures(phys, &have); vkGetPhysicalDeviceMemoryProperties(phys, &mp);
    const int mdi = have.multiDrawIndirect && have.drawIndirectFirstInstance && !getenv("TEST_NO_MDI");
    want.multiDrawIndirect = want.drawIndirectFirstInstance = mdi ? VK_TRUE : VK_FALSE;
    want.pipelineStatisticsQuery = have.pipelineStatisticsQuery;
    uint32_t ne = 0; vkEnumerateDeviceExtensionProperties(phys, NULL, &ne, NULL); VkExtensionProperties* ep = calloc(ne, sizeof *ep); vkEnumerateDeviceExtensionProperties(phys, NULL, &ne, ep);
    int dic = 0; for (uint32_t i = 0; i < ne; i++) dic |= !strcmp(ep[i].extensionName, "VK_KHR_draw_indirect_count");
    if (getenv("TEST_NO_COUNT") || !mdi) dic = 0;
    uint32_t nq = 16, qf = 0; VkQueueFamilyProperties q[16]; vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, q);
    while (qf < nq && (q[qf].queueFlags & 3u) != 3u) qf++;
    const float one = 1; const char* ex = "VK_KHR_draw_indirect_count";
    VkDeviceQueueCreateInfo qi = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qf, .queueCount = 1, .pQueuePriorities = &one };
    VkDeviceCreateInfo di = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi, .enabledExtensionCount = (uint32_t)dic, .ppEnabledExtensionNames = &ex, .pEnabledFeatures = &want };
    VK(vkCreateDevice(phys, &di, NULL, &dev)); vkGetDeviceQueue(dev, qf, 0, &queue);
    printf("gpu: %s, multi-draw %d, count %d\n", pr.deviceName, mdi, dic);
    *cd = (struct pc_city_cull_vk_dev){ in, phys, dev, gipa, vkGetDeviceProcAddr, VK_NULL_HANDLE, mdi, dic };

    mkbuf(&bmesh, sizeof M, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT); mkbuf(&binst, sizeof I, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT); mkbuf(&ball, NI * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    mkbuf(&bidx, 72, VK_BUFFER_USAGE_INDEX_BUFFER_BIT); mkbuf(&bread, W * H * 8, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    static const uint16_t ix[36] = { 0,1,2, 1,3,2, 4,6,5, 5,6,7, 0,4,1, 1,4,5, 2,3,6, 3,7,6, 0,2,4, 2,6,4, 1,5,3, 3,5,7 };
    memcpy(bidx.p, ix, 72); for (uint32_t i = 0; i < NI; i++) ((uint32_t*)ball.p)[i] = i;
    mkimg(&col, &colv, VK_FORMAT_R32_UINT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | 3, VK_IMAGE_ASPECT_COLOR_BIT);
    mkimg(&dep, &depv, VK_FORMAT_D32_SFLOAT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | 3, VK_IMAGE_ASPECT_DEPTH_BIT);
    const VkAttachmentDescription at[2] = { { 0, VK_FORMAT_R32_UINT, 1, VK_ATTACHMENT_LOAD_OP_LOAD, 0, 2, 1, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL },
                                            { 0, VK_FORMAT_D32_SFLOAT, 1, VK_ATTACHMENT_LOAD_OP_LOAD, 0, 2, 1, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL } };
    const VkAttachmentReference ca = { 0, VK_IMAGE_LAYOUT_GENERAL }, da = { 1, VK_IMAGE_LAYOUT_GENERAL };
    const VkSubpassDescription sd = { .colorAttachmentCount = 1, .pColorAttachments = &ca, .pDepthStencilAttachment = &da };
    VkRenderPassCreateInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 2, .pAttachments = at, .subpassCount = 1, .pSubpasses = &sd };
    VK(vkCreateRenderPass(dev, &ri, NULL, &rp));
    const VkImageView vw[2] = { colv, depv };
    VkFramebufferCreateInfo fi = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = rp, .attachmentCount = 2, .pAttachments = vw, .width = W, .height = H, .layers = 1 };
    VK(vkCreateFramebuffer(dev, &fi, NULL, &fb));
    VkDescriptorSetLayoutBinding lb[3]; for (uint32_t i = 0; i < 3; i++) lb[i] = (VkDescriptorSetLayoutBinding){ i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 3, .pBindings = lb }; VK(vkCreateDescriptorSetLayout(dev, &li, NULL, &gdsl));
    VkPushConstantRange pc = { VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof push };
    VkPipelineLayoutCreateInfo pi2 = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &gdsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc };
    VK(vkCreatePipelineLayout(dev, &pi2, NULL, &gpl));
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3 * 4096 }; VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 4096, .poolSizeCount = 1, .pPoolSizes = &ps };
    VK(vkCreateDescriptorPool(dev, &dpi, NULL, &gdp));
    for (uint32_t i = 0; i < 4096; i++) { VkDescriptorSetAllocateInfo a = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = gdp, .descriptorSetCount = 1, .pSetLayouts = &gdsl }; VK(vkAllocateDescriptorSets(dev, &a, &sets[i])); }
    const VkPipelineShaderStageCreateInfo st[2] = { { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = shader(VS, RSX_SHADER_STAGE_VERTEX), .pName = "main" },
                                                    { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = shader(FS, RSX_SHADER_STAGE_FRAGMENT), .pName = "main" } };
    const VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    const VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    const VkPipelineViewportStateCreateInfo vs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1 };
    const VkPipelineRasterizationStateCreateInfo rz = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1 };
    const VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = 1 };
    const VkPipelineDepthStencilStateCreateInfo ds = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = 1, .depthWriteEnable = 1, .depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL };
    const VkPipelineColorBlendAttachmentState ba = { .colorWriteMask = 15 };
    const VkPipelineColorBlendStateCreateInfo bs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &ba };
    const VkDynamicState dy[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    const VkPipelineDynamicStateCreateInfo dyi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dy };
    VkGraphicsPipelineCreateInfo gi = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 2, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vs,
        .pRasterizationState = &rz, .pMultisampleState = &ms, .pDepthStencilState = &ds, .pColorBlendState = &bs, .pDynamicState = &dyi, .layout = gpl, .renderPass = rp };
    VK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gi, NULL, &gp));
    VkCommandPool cp; VkCommandPoolCreateInfo cpi = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = qf };
    VK(vkCreateCommandPool(dev, &cpi, NULL, &cp));
    VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp, .commandBufferCount = 1 }; VK(vkAllocateCommandBuffers(dev, &cai, &cb));
    begin();
    VkImageMemoryBarrier ib[2]; memset(ib, 0, sizeof ib);
    for (int i = 0; i < 2; i++) { ib[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER; ib[i].newLayout = VK_IMAGE_LAYOUT_GENERAL; ib[i].srcQueueFamilyIndex = ib[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ib[i].dstAccessMask = VK_ACCESS_MEMORY_WRITE_BIT; ib[i].image = i ? dep : col; ib[i].subresourceRange = (VkImageSubresourceRange){ i ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }; }
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 2, ib);
    submit();
    VkQueryPoolCreateInfo qc = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS, .queryCount = 2,
                                 .pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_PRIMITIVES_BIT };
    if (want.pipelineStatisticsQuery) VK(vkCreateQueryPool(dev, &qc, NULL, &qp));
    return 1;
}

static uint32_t c0[W * H], c1[W * H]; static float d0[W * H], d1[W * H];
static struct city_cull_table t; static struct city_cull_soa soa; static struct pc_city_cull_vk_dev cd;
static uint32_t cmd[NI * 5], vis[NI], cnt[1024], serial = 1, cams;
static unsigned long long inview, refdraw, pixels, camview, camdraw, cam2;
static struct pc_city_cull_rec rec_of(void)
{ return (struct pc_city_cull_rec){ .cmd = cb, .slot = serial & 1u, .serial = serial, .w = W, .h = H, .samples = 1, .port = { 0, 0, W, H }, .depth = depv }; }
/* the reference: every object of the list the game draws at its distance, one call each, in list order. Returns P */
static struct city_cull_params whole(const struct city_cull_view* v, const struct city_cull_table* l)
{
    const struct pc_city_cull_rec r = rec_of();
    struct city_cull_params P;
    memcpy(bmesh.p, M, sizeof M); memcpy(binst.p, I, sizeof I);
    city_cull_params_make(&P, v, r.port, W, H, 1, &R, l, 0, 0);
    memcpy(push.row, P.row, sizeof push.row); memcpy(push.cam, v->cam, 12); push.cam[3] = 0;
    struct city_cull_params N = P; N.b[0] = 0; N.misc[2] = 1e9f;        /* no planes, no size test */
    begin(); clear(); pass_begin(); bind_common(cb, ball.b, 0, VK_WHOLE_SIZE);
    for (int b = 0; b < 4; b++) for (uint32_t k = 0; k < l->nslot; k++) {
        const uint32_t id = l->slot[k].instance;
        if (city_cull_one(&N, &M[I[id].mesh], &I[id]) == b) { vkCmdDrawIndexed(cb, 36, 1, 0, 0, id); refdraw++; }
    }
    vkCmdEndRenderPass(cb); read_back(c0, d0);
    return P;
}
/* a mark, as vk_city.inc draws it: into a cleared pass that holds nothing else. Returns the rounds, -1 = nothing to draw */
static int mark(const struct city_cull_view* v)
{
    const struct pc_city_cull_rec r = rec_of();
    begin(); if (qp) vkCmdResetQueryPool(cb, qp, 0, 2); clear();
    if (!pc_city_cull_begin(v)) { read_back(c1, d1); return -1; }
    const int two = pc_city_cull_vk_two_rounds(&r, v);
    for (uint32_t k = (uint32_t)two; k <= (two ? 2u : 0u); k++) {
        full();
        if (!pc_city_cull_vk_cull(&r, v, k)) continue;
        pass_begin();
        if (qp) vkCmdBeginQuery(cb, qp, k == 2u, 0);
        pc_city_cull_vk_draw(&r, v, k);
        if (qp) vkCmdEndQuery(cb, qp, k == 2u);
        vkCmdEndRenderPass(cb);
    }
    read_back(c1, d1);
    return two;
}
/* one frame of v: the city whole, the city culled, the two compared */
static void frame(int f, struct city_cull_view v, int shadow)
{
    pc_city_cull_frame(serial);
    city_cull_table_build(&t, &R, v.pass); city_cull_soa_build(&soa, &t, &R);
    struct city_cull_params P = whole(&v, &t);
    const uint32_t iv = city_cull_cpu(&P, &t, &soa, &R, cmd, vis, cnt);
    inview += iv;
    v.generation = pc_city_cull_take(v.pass);
    CHECK(v.generation == (drawing[v.pass] ? R.generation : CITY_GENERATION_TRIAL), "frame %d: generation %u", f, v.generation);
    const int two = mark(&v);
    CHECK(two == (!shadow && pc_city_cull_mode() == 2 && cd.multi_draw), "rounds");
    if (qp) {
        uint64_t q[2] = { 0, 0 };
        vkGetQueryPoolResults(dev, qp, 0, two ? 2 : 1, sizeof q, q, 8, VK_QUERY_RESULT_64_BIT);
        const unsigned long long n1 = q[0] / 12u, n2 = two ? q[1] / 12u : 0u;
        if (!two) CHECK(n1 == iv, "frame %d: the GPU drew %llu objects, the CPU culler keeps %u", f, n1, iv);
        else { CHECK(n1 + n2 <= iv, "frame %d: %llu + %llu objects drawn, only %u are in the view", f, n1, n2, iv); cams++; camview += iv; camdraw += n1 + n2; cam2 += n2; }
    }
    uint32_t bad = 0, tie = 0, lit = 0;
    for (uint32_t k = 0; k < W * H; k++) {
        lit += c0[k] != 0;
        if (d0[k] != d1[k]) bad++;
        else if (c0[k] != c1[k]) tie++;     /* both objects have exactly this depth here (each passed the test with it): only the order differs */
    }
    pixels += lit;
    CHECK(!bad && tie < W * H / 2000u, "frame %d (%s): %u of %u pixels differ, %u ties", f, shadow ? "shadow" : "camera", bad, lit, tie);
    CHECK(drawing[v.pass] == 1, "frame %d: the pass is not marked as drawn", f);
    serial++;
}
/* the two pictures: pixels that differ */
static uint32_t differ(uint32_t* lit)
{
    uint32_t n = 0; *lit = 0;
    for (uint32_t k = 0; k < W * H; k++) { *lit += c0[k] != 0; n += d0[k] != d1[k]; }
    return n;
}
/* two generations on their way, then a withdrawal: every mark draws the city its own frame left out */
static void generations(uint32_t pass)
{
    struct city_cull_view v; const float pos[3] = { pass ? 0.0f : -16000.0f, 0, 7000 };       /* outside, above the roofs */
    struct city_cull_table a, b; memset(&a, 0, sizeof a); memset(&b, 0, sizeof b);
    static uint32_t pa[W * H]; static float da[W * H]; uint32_t lit, n;
    make_city(4000, 9000.0f);
    if (pass) sun(&v, pos, 9000.0f); else camera(&v, pos, 0.0f, -0.35f, (float)W / (float)H);
    if (pass) v.flags = 0;
    frame(8000, v, (int)pass); frame(8001, v, (int)pass);
    CHECK(drawing[pass] == 1, "on");
    pc_city_cull_frame(serial);
    struct city_cull_view va = v, vb = v;
    va.generation = pc_city_cull_take(pass);
    city_cull_table_build(&a, &R, pass);
    /* a block streams out, another one in */
    for (uint32_t k = 0; k < 4000; k++) if (k % 5 < 2) I[k].flags ^= CITY_INST_LIVE;
    publish(); serial++; pc_city_cull_frame(serial);
    vb.generation = pc_city_cull_take(pass);
    city_cull_table_build(&b, &R, pass);
    CHECK(va.generation < vb.generation && vb.generation == R.generation, "two generations: %u, %u", va.generation, vb.generation);
    whole(&va, &a); mark(&va); n = differ(&lit);
    CHECK(!n && lit > 10000, "pass %u, the older generation: %u of %u pixels differ", pass, n, lit);
    memcpy(pa, c0, sizeof pa); memcpy(da, d0, sizeof da);
    whole(&vb, &b); n = 0; for (uint32_t k = 0; k < W * H; k++) n += da[k] != d0[k];
    CHECK(n > 1000, "pass %u, the two generations look different (%u pixels)", pass, n);
    mark(&vb); n = differ(&lit);
    CHECK(!n, "pass %u, the newer generation: %u of %u pixels differ", pass, n, lit);
    /* refused with a frame on its way: that one is drawn, then nothing */
    serial++; pc_city_cull_frame(serial);
    vb.generation = pc_city_cull_take(pass);
    pc_city_cull_refuse(pass, "test");
    va.generation = pc_city_cull_take(pass);
    CHECK(va.generation == CITY_GENERATION_TRIAL && !pc_city_cull_refused(pass), "withdrawn: nothing is owned from the next decision on");
    mark(&vb); n = differ(&lit);
    CHECK(!n, "pass %u, on its way when it was refused: %u of %u pixels differ", pass, n, lit);
    CHECK(mark(&va) == -1 && !drawing[pass], "the first frame that owns nothing: the city is not drawn any more");
    CHECK(pc_city_cull_refused(pass) && !pc_city_cull_take(pass) && (pass || !pc_city_cull_refused(1)), "over, for this pass only");
    serial++;
    city_cull_table_free(&a); city_cull_table_free(&b);
}
/* a wall with one small opening and large boxes behind it that appear at once: the pyramid's upper levels decide */
static void wall_scene(int f)
{
    make_city(64, 1.0f);
    const float y0 = rr(-900, 800), z0 = rr(-500, 400), y1 = y0 + rr(4, 160), z1 = z0 + rr(4, 160);
    const float w[4][4] = { { -3000, y0, -3000, 3000 }, { y1, 3000, -3000, 3000 }, { y0, y1, -3000, z0 }, { y0, y1, z1, 3000 } };
    for (uint32_t k = 0; k < 64; k++) {
        struct city_mesh* m = &M[k]; struct city_instance* i = &I[k];
        const int wall = k < 4;
        m->flags = CITY_MESH_LIVE; i->mesh = k; i->flags = CITY_INST_LIVE | 1u << CITY_INST_PASS_SHIFT; i->fade_near = 0; i->fade_far = 3.4e38f;
        const float hx = wall ? 5.0f : rr(50, 300), hy = wall ? 0.5f * (w[k][1] - w[k][0]) : rr(150, 1500), hz = wall ? 0.5f * (w[k][3] - w[k][2]) : rr(150, 1500), x = wall ? 1000.0f : rr(1500, 9000);
        const float W0[3][4] = { { 1, 0, 0, x }, { 0, 1, 0, wall ? 0.5f * (w[k][0] + w[k][1]) : rr(-0.9f, 0.9f) * x }, { 0, 0, 1, wall ? 0.5f * (w[k][2] + w[k][3]) : rr(-0.5f, 0.5f) * x } };
        memcpy(i->world, W0, sizeof W0);
        m->box_min[0] = -hx; m->box_min[1] = -hy; m->box_min[2] = -hz; m->box_max[0] = hx; m->box_max[1] = hy; m->box_max[2] = hz;
        m->sphere[0] = m->sphere[1] = m->sphere[2] = 0;
    }
    struct city_cull_view v; const float pos[3] = { 0, 0, 0 };
    camera(&v, pos, 0, 0, (float)W / (float)H);
    for (int shown = 0; shown < 2; shown++) {
        for (uint32_t k = 4; k < 64; k++) I[k].flags = (I[k].flags & ~CITY_INST_HIDDEN) | (shown ? 0u : CITY_INST_HIDDEN);
        publish();
        frame(f + shown, v, 0);
    }
}
static void gpu_tests(void)
{
    if (!gpu_open(&cd)) { printf("gpu: skipped\n"); return; }
    if (pc_city_cull_vk_init(&cd)) { CHECK(0, "pc_city_cull_vk_init"); return; }
    for (int f = 0; f < 90; f++) {
        if (f == 0) make_city(9000, 40000.0f);
        if (f == 45) make_city(NI, 45000.0f);                   /* streaming: more than twice as much */
        if (f == 60) { for (uint32_t k = 0; k < NI; k += 7) I[k].flags ^= CITY_INST_HIDDEN; publish(); }
        struct city_cull_view v; float pos[3];
        const float a = (float)f * 0.09f + (f >= 30 ? 2.5f : 0.0f);         /* a hard cut at 30 */
        pos[0] = cosf(a) * 15000.0f + (float)f * 200.0f; pos[1] = sinf(a) * 15000.0f; pos[2] = f % 20 < 10 ? 350.0f : 7000.0f;    /* street, roofs */
        const int shadow = f % 6 == 5;
        if (shadow) sun(&v, pos, 9000.0f); else camera(&v, pos, a + 2.0f, pos[2] > 1000.0f ? -0.4f : 0.02f, (float)W / (float)H);
        if (shadow) v.flags = 0;        /* the test's pipeline clips depth */
        if (f % 12 == 11) { v.min_size = 200.0f; v.fade_zero = 15000.0f; }      /* a far shadow map */
        frame(f, v, shadow);
    }
    printf("gpu: 90 frames, %.0f of %u pixels covered on average; per frame %.0f objects drawn whole, %.0f in the view\n",
           (double)pixels / 90.0, W * H, (double)refdraw / 90.0, (double)inview / 90.0);
    if (cams) {
        printf("gpu: main camera: %.0f objects in the view, %.0f drawn (%.0f of them in the second round)\n", (double)camview / cams, (double)camdraw / cams, (double)cam2 / cams);
        CHECK(camdraw * 10u < camview * 9u, "the depth pyramid hides next to nothing");
    }
    cams = 0; camview = camdraw = cam2 = 0;
    for (int f = 0; f < 200; f++) wall_scene(1000 + f * 2);
    if (cams) printf("gpu: 200 walls with an opening: %.1f objects in the view, %.1f drawn\n", (double)camview / cams, (double)camdraw / cams);
    /* a mark the backend could not draw: the pass goes back, and comes again after another trial */
    make_city(64, 3000.0f);
    struct city_cull_view v; const float pos[3] = { 0, 0, 0 };
    camera(&v, pos, 0, 0, (float)W / (float)H);
    frame(9000, v, 0);
    v.generation = pc_city_cull_take(0);
    CHECK(pc_city_cull_begin(&v), "something to draw");
    pc_city_cull_not_drawn(0, "test");
    v.generation = pc_city_cull_take(0);
    CHECK(v.generation == CITY_GENERATION_TRIAL && pc_city_cull_begin(&v) && !pc_city_cull_refused(0), "the next frame is the game's, and a new trial");
    CHECK(!drawing[0], "withdrawn");
    frame(9001, v, 0); frame(9002, v, 0);
    v.generation = 0;
    CHECK(!pc_city_cull_begin(&v), "a mark without a generation draws nothing");
    generations(0); generations(1);
    printf("gpu: two generations on their way and a refusal, in both passes\n");
    vkDeviceWaitIdle(dev);
    pc_city_cull_vk_shutdown();
}

int main(void)
{
    if (getenv("TEST_NO_GPU")) {
        host_tests(); moved_tests(); generation_tests();
        uint64_t bad = 0; const uint64_t n = city_cull_checked(&bad);
        CHECK(!bad, "%llu of %llu lists differ", (unsigned long long)bad, (unsigned long long)n);
        if (n) printf("%llu lists of the generations checked\n", (unsigned long long)n);
    }      /* (a refused pass stays refused: a process of their own) */
    else gpu_tests();
    printf("%s (%d)\n", fails ? "FAILED" : "ok", fails);
    return fails != 0;
}
