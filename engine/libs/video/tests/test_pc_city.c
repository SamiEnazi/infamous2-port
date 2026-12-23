/* test_pc_city.c -- the city registry without a game and without a GPU (run it with test_pc_city_win.py).
 *   1  the range allocator against a byte map
 *   2  records: ids, publishing, ownership, buckets with and without bindless textures, learning, reuse
 *   3  a made-up placed instance in guest memory: which entries go in, where they stand, what they are drawn with, their
 *      distance ranges, the vertices, the guard (hidden, moved, back again), leaving, everything given back
 *   --image <file>: a guest memory image {"CIMG", chunks, instance EA, {EA, bytes, data}...}: the counts, and every vertex
 *      of every registered object decoded from both sides and compared */
#include "../pc_city_core.h"
#include "../pc_city_cull.h"
#include "../rsx_test_programs.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

uint8_t* vm_base; uint8_t g_vm_page_bitmap[65536 / 8]; volatile uint32_t g_wws_draw_learn_scale;
uint32_t cellGcmResolveLocated(int local, uint32_t offset) { (void)local; return offset; }
/* the draw engine's word on a texture: here its 64 bytes; the cheap check sees the first eight */
static uint32_t s_tex_asked;
int rsx_draw_engine_tex_identity(const uint32_t d[11], uint64_t* id, uint64_t* sparse)
{
    if (!d[0]) return 0;
    uint64_t w[8]; memcpy(w, vm_base + d[0], sizeof w);
    if (sparse) *sparse = w[0];
    if (id) { uint64_t h = d[1]; for (int i = 0; i < 8; i++) { h = (h ^ w[i]) * 0x9E3779B97F4A7C15ull; h ^= h >> 31; } *id = h | 1u; s_tex_asked++; }
    return 1;
}

static int s_bad;
#define CHECK(c, ...) do { if (!(c)) { if (++s_bad < 30) { printf("FAIL %s:%d %s  ", __FILE__, __LINE__, #c); printf("" __VA_ARGS__); printf("\n"); } } } while (0)
static uint32_t s_rng = 12345;
static uint32_t rnd(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 17; s_rng ^= s_rng << 5; return s_rng; }

/* ---- guest memory ---- */
static void vm_init(void)
{
    vm_base = (uint8_t*)VirtualAlloc(NULL, 1ull << 32, MEM_RESERVE, PAGE_NOACCESS);
    VirtualAlloc(vm_base + 0x9D0000u, 65536, MEM_COMMIT, PAGE_READWRITE);
    static const uint8_t scale[4] = { 0x3F, 0x80, 0x01, 0xA3 }; memcpy(vm_base + 0x9DA390u, scale, 4);     /* the size the game draws everything with: 1.00005 */
}
static void vm_map(uint32_t ea, uint32_t n)
{
    for (uint32_t p = ea >> 16; p <= (ea + n - 1u) >> 16; p++) { VirtualAlloc(vm_base + ((uint64_t)p << 16), 65536, MEM_COMMIT, PAGE_READWRITE); }     /* (not in the bitmap, as in the game: it is a cache of pages somebody asked about) */
}
static void w8(uint32_t ea, uint32_t v) { vm_base[ea] = (uint8_t)v; }
static void w16(uint32_t ea, uint32_t v) { w8(ea, v >> 8); w8(ea + 1, v); }
static void w32(uint32_t ea, uint32_t v) { w16(ea, v >> 16); w16(ea + 2, v); }
static void wf(uint32_t ea, float f) { uint32_t v; memcpy(&v, &f, 4); w32(ea, v); }
static uint32_t r16(uint32_t ea) { return (uint32_t)vm_base[ea] << 8 | vm_base[ea + 1]; }
static uint32_t r32(uint32_t ea) { return r16(ea) << 16 | r16(ea + 2); }
static float rf(uint32_t ea) { const uint32_t v = r32(ea); float f; memcpy(&f, &v, 4); return f; }

/* ---- the "GPU" ---- */
static uint8_t *s_vb, *s_ib; static uint64_t s_tick, s_done; static int s_busy, s_no_index;
static struct { uint64_t at, n, tick; } s_way[2][256]; static uint32_t s_nway[2];     /* the last copies of each buffer */
static int m_write(void* u, int index, uint64_t off, const void* src, uint32_t n, uint64_t* t)
{
    (void)u;
    if (s_busy && (rnd() & 3u) == 0) return 0;
    if (index && s_no_index && s_no_index--) return 0;
    CHECK((off & 3u) == 0 && (n & 3u) == 0);
    /* two copies on their way to one place: which one is there in the end is the card's to say */
    for (uint32_t i = 0; i < 256u; i++) CHECK(s_way[index][i].tick <= s_done || off >= s_way[index][i].at + s_way[index][i].n || off + n <= s_way[index][i].at, "copy %llu over copy %llu", (unsigned long long)s_tick + 1, (unsigned long long)s_way[index][i].tick);
    s_way[index][s_nway[index] & 255u].at = off; s_way[index][s_nway[index] & 255u].n = n; s_way[index][s_nway[index]++ & 255u].tick = s_tick + 1u;
    memcpy((index ? s_ib : s_vb) + off, src, n); *t = ++s_tick;
    return 1;
}
static int m_done(void* u, uint64_t t) { (void)u; return t <= s_done; }

static uint32_t s_frame = 1;
/* PS3_PC_CITY_LISTS: after every frame the draw lists made from the instances the registry says moved, against whole ones */
static uint32_t s_lists, s_lists_some;
static void lists_check(void)
{
    static struct city_cull_inc inc[CITY_PASS_COUNT]; static struct city_cull_table list[CITY_PASS_COUNT][2], whole[CITY_PASS_COUNT];
    static int at[CITY_PASS_COUNT], have; static uint32_t gen;
    const struct pc_city_view* v = pc_city_view_get();
    if (!v->generation || (have && gen == v->generation)) return;
    for (uint32_t p = 0; p < CITY_PASS_COUNT; p++) {
        const int c = city_cull_inc_keys(&inc[p], v, p);
        CHECK(c >= 0, "keys");
        if (c) { CHECK(!city_cull_inc_make(&inc[p], have ? &list[p][at[p]] : NULL, &list[p][!at[p]]), "make"); at[p] = !at[p]; }
        CHECK(city_cull_table_build(&whole[p], v, p) >= 0, "whole");
        const struct city_cull_table *a = &whole[p], *b = &list[p][at[p]];
        CHECK(a->nslot == b->nslot && a->ngroup == b->ngroup && !memcmp(a->slot, b->slot, a->nslot * sizeof *a->slot) && !memcmp(a->group, b->group, a->ngroup * sizeof *a->group),
              "generation %u pass %u: %u objects, whole %u (%s, %u moved)", v->generation, p, b->nslot, a->nslot, inc[p].all ? "from all" : "from the last", v->nmoved);
        s_lists++; s_lists_some += !inc[p].all;
    }
    gen = v->generation; have = 1;
}
static void frames(int n) { while (n-- > 0) { pc_city_frame(++s_frame); if (pc_city_lists()) lists_check(); } }
static void settle(int rounds) { for (int i = 0; i < rounds; i++) { pc_city_src_step(1000000); s_done = s_tick; frames(5); if (s_busy) Sleep(3); } if (s_busy) Sleep(3); }

/* what another thread does just at a place that matters (CITY_AT), once; and memory that runs out */
static int s_no_memory, s_at_did; static void (*s_at_what[8])(void);
static void at(int where) { if (where < 8 && s_at_what[where]) { void (*w)(void) = s_at_what[where]; s_at_what[where] = NULL; s_at_did |= 1 << where; w(); } }
void (*g_city_test_at)(int where) = at;
void* city_test_realloc(void* p, size_t n) { return s_no_memory ? NULL : realloc(p, n); }

/* ---- 1 ---- */
static void test_alloc(void)
{
    enum { N = 1 << 16 };
    static uint8_t map[N]; struct { uint64_t at; uint32_t n; } o[600]; uint32_t no = 0;
    struct city_alloc a; city_alloc_init(&a, N);
    uint64_t used = 0;
    for (int i = 0; i < 200000; i++) {
        if (no < 600 && (rnd() & 1u)) {
            const uint32_t al[6] = { 4, 12, 20, 24, 28, 1 }, k = al[rnd() % 6], n = 1u + rnd() % 400u;
            const uint64_t at = city_alloc_take(&a, n, k);
            if (at == ~0ull) continue;
            CHECK(at % k == 0 && at + n <= N);
            for (uint32_t b = 0; b < n; b++) { CHECK(!map[at + b]); map[at + b] = 1; }
            o[no].at = at; o[no++].n = n; used += n;
        } else if (no) {
            const uint32_t k = rnd() % no;
            memset(map + o[k].at, 0, o[k].n); city_alloc_free(&a, o[k].at, o[k].n); used -= o[k].n; o[k] = o[--no];
        }
        CHECK(a.used == used);
    }
    while (no) { city_alloc_free(&a, o[no - 1].at, o[no - 1].n); no--; }
    CHECK(a.n == 1 && a.f[0].size == N && !a.used, "ranges %u", a.n);
    city_alloc_done(&a);
}

/* the material wanted from this entry's draw, whichever job of the pass makes it */
static uint32_t wants(uint32_t e, uint32_t pass)
{
    uint32_t m = 0;
    for (uint32_t i = 0; i < CITY_CAP_SHADER && !m; i++) { const struct city_shader* s = pc_city_shader(i); if (s) m = pc_city_wants(e, pass, s->job_ea); }
    if (m) CHECK(!pc_city_wants(e, pass, 0xDEAD0000u), "learned from another job's draw");
    return m;
}

/* ---- 2 ---- */
static int s_pipe_ok = 1;
static int pipe_ready(uint32_t p, uint32_t s) { (void)p; (void)s; return s_pipe_ok; }
static void test_records(void)
{
    struct city_shader sh; memset(&sh, 0, sizeof sh); sh.class_ea = 1; sh.job_ea = 0x100;
    const uint32_t s0 = city_shader_id(&sh); sh.class_ea = 2; sh.pass = 1; sh.job_ea = 0x200; const uint32_t s1 = city_shader_id(&sh);
    CHECK(s0 != s1 && city_shader_id(&sh) == s1);
    float row[2][4] = { { 1, 2, 3, 4 }, { 5, 6, 7, 8 } };
    struct city_mat_desc d = { 11, { s0, s1 }, { 2, 0 }, { (const float (*)[4])row, NULL }, { NULL, NULL }, 0 };
    const uint32_t m0 = city_mat_ref(&d); CHECK(city_mat_ref(&d) == m0); city_mat_unref(m0);
    d.content = 12; const uint32_t m1 = city_mat_ref(&d); CHECK(m1 != m0);
    struct city_mesh m; memset(&m, 0, sizeof m); m.index_count = 3; m.material = m0; const uint32_t a = city_mesh_add(&m); m.material = m1; const uint32_t b = city_mesh_add(&m);
    struct city_instance in; memset(&in, 0, sizeof in); in.flags = 3u << CITY_INST_PASS_SHIFT; in.mesh = a;
    uint32_t id[40];
    for (int i = 0; i < 40; i++) { in.mesh = i & 1 ? b : a; id[i] = city_inst_add(&in, 0x1000u + 16u * (uint32_t)i, i & 1 ? m1 : m0); }
    pc_city_set_drawing(0, 1); pc_city_set_drawing(1, 1); city_set_pipeline_ready(pipe_ready); city_set_bindless(1);
    frames(5);
    const struct pc_city_view* v = pc_city_view_get();
    CHECK(v->live_instances == 40 && v->live_meshes == 2 && v->instance_count == 40);
    CHECK(!pc_city_owns(0x1000, 0) && wants(0x1000, 0) == m0 + 1 && wants(0x1010, 1) == m1 + 1 && !wants(0x9990, 0));
    uint32_t tex[16] = { 7, 8 }; float fs[3][4] = { { 9 } };
    s_pipe_ok = 0;
    pc_city_learned(m0, 0, 50, tex, fs, 3); pc_city_learned(m1, 0, 50, tex, fs, 3);
    frames(20); CHECK(!pc_city_owns(0x1000, 0) && !wants(0x1000, 0) && v->bucket_count[0] == 0, "owned while its pipeline is not ready");
    s_pipe_ok = 1; frames(20);
    CHECK(pc_city_owns(0x1000, 0) && pc_city_owns(0x1010, 0) && !pc_city_owns(0x1000, 1));
    CHECK(v->bucket_count[0] == 1 && v->buckets[0][0].max_draws == 40 && v->draw_capacity[0] == 40 && v->bucket_of[0][m0] == 0 && v->bucket_of[1][m0] == PC_CITY_NONE);
    city_set_bindless(0); frames(8);
    CHECK(v->bucket_count[0] == 3 && v->buckets[0][0].max_draws == 0 && v->buckets[0][0].pipeline == 50 && v->buckets[0][1].max_draws == 20 && v->buckets[0][2].first_draw == 20, "%u buckets", v->bucket_count[0]);
    frames(30); CHECK(v->buckets[0][0].pipeline == PC_CITY_NONE, "an old bucket nobody names any more");
    struct city_rows r; city_rows_take(&r);
    const uint32_t* w = r.row[v->materials[m0].const_first];
    CHECK(r.dirty_hi > r.dirty_lo && w[0] == 3 && r.row[w[2]][1] == 8 && !memcmp(r.row[w[3]], row, 32) && !memcmp(r.row[w[1]], fs, 48));
    city_rows_take(&r); CHECK(r.dirty_hi == r.dirty_lo);
    pc_city_learned(m0, 1, PC_CITY_NONE, tex, NULL, 0); frames(8); CHECK(!pc_city_owns(0x1000, 1) && !wants(0x1000, 1), "never in this pass");
    const uint32_t g0 = pc_city_generation();
    CHECK(!pc_city_owns_at(0x1000, 0, 0) && !pc_city_owns_at(0x1000, 0, CITY_GENERATION_TRIAL) && city_life_has(&v->life[id[0]][0], g0) && !city_life_has(&v->life[id[0]][1], g0));
    city_inst_del(id[0]); CHECK(pc_city_owns(0x1000, 0), "an answer changed inside its generation");
    frames(4); CHECK(!pc_city_owns(0x1000, 0) && pc_city_owns_at(0x1000, 0, g0) && pc_city_generation() > g0 && (v->instances[id[0]].flags & CITY_INST_LIVE) && !city_life_has(&v->life[id[0]][0], v->generation));
    frames(16); CHECK(v->live_instances == 39 && !(v->instances[id[0]].flags & CITY_INST_LIVE) && !pc_city_owns_at(0x1000, 0, g0));
    /* handed in and taken back in one batch; an entry's memory taken away before its record is live */
    in.mesh = a; const uint32_t q = city_inst_add(&in, 0x5000, m0); city_inst_del(q); const uint32_t q2 = city_inst_add(&in, 0x6000, m0); city_inst_gone(&q2, 1);
    frames(16); CHECK(!pc_city_owns(0x5000, 0) && !pc_city_owns(0x6000, 0) && v->live_instances == 40);
    pc_city_unlearn(m1); const uint32_t bk = v->bucket_of[0][m1]; frames(1);
    CHECK(!pc_city_owns(0x1010, 0) && pc_city_owns_at(0x1010, 0, g0) && !wants(0x1010, 0) && v->bucket_of[0][m1] == bk && v->buckets[0][bk].pipeline == 50, "what older marks need went too early");
    frames(40); CHECK(wants(0x1010, 0) == m1 + 1 && v->bucket_of[0][m1] == PC_CITY_NONE && v->draw_capacity[0] == 20);
    /* ids come back, but not before the frames that may read them are done */
    frames(20); const uint32_t n0 = v->instance_count;
    for (int i = 1; i < 40; i++) city_inst_del(id[i]);
    frames(4); for (int i = 0; i < 4; i++) { const uint32_t k = city_inst_add(&in, 0x7000u + 16u * (uint32_t)i, m0); CHECK(k >= n0 || k == id[0] || k == q, "id %u again too early", k); }
    frames(40); { const uint32_t k = city_inst_add(&in, 0x8000, m0); CHECK(k < n0, "id %u: no reuse", k); }
    /* many entries: the table grows, nothing is lost */
    static uint32_t big[90000];
    for (uint32_t i = 0; i < 90000; i++) if ((big[i] = city_inst_add(&in, 0x100000u + 16u * i, m0)) == PC_CITY_NONE) { CHECK(0, "full at %u", i); break; }
    frames(60); uint32_t have = 0; for (uint32_t i = 0; i < 90000; i++) have += (uint32_t)pc_city_owns(0x100000u + 16u * i, 0);
    CHECK(have == 90000, "%u of 90000", have);
    city_inst_gone(big, 90000); have = 0; for (uint32_t i = 0; i < 90000; i++) have += (uint32_t)pc_city_owns(0x100000u + 16u * i, 0); CHECK(!have);
    for (uint32_t i = 0; i < 90000; i++) city_inst_del(big[i]);
    city_inst_del(q2); frames(60); CHECK(v->live_instances == 5, "%u left", v->live_instances);
}

/* ---- 2b: decisions on their way ---- *
 * Things come, go, change and are learned at random while views built for older generations are still to be drawn. Every
 * view must get what it was decided with: the same answers, and the records, meshes, materials and buckets of its list. */
enum { NE = 600, NVIEW = 12, NM = 24 };
struct flight { uint32_t g, frame, n, inst[NE], b[NE]; struct city_instance rec[NE]; struct city_mesh mesh[NE]; struct city_bucket bk[NE]; uint8_t own[NE][2]; int on; uint32_t pass; };
static struct flight s_fl[NVIEW];
static uint32_t s_settled;
static uint32_t settled(void) { return s_settled; }
static uint32_t below(uint32_t n) { return rnd() % n; }
static int s_ready_p[4096];
static int ready_p(uint32_t p, uint32_t s) { (void)s; return s_ready_p[p & 4095]; }
static uint32_t s_forgot;
static void forgotten(uint32_t m, uint32_t passes) { (void)m; (void)passes; s_forgot++; }
static void test_flight(int bindless)
{
    city_set_bindless(bindless); city_set_settled(settled); city_set_pipeline_ready(ready_p); city_set_forgotten(forgotten);
    struct city_shader sh; memset(&sh, 0, sizeof sh); sh.class_ea = 1; const uint32_t s0 = city_shader_id(&sh);
    static uint32_t id[NE], mesh[NE], mat[NE]; static uint8_t in_use[NE], epoch[NE];
    memset(in_use, 0, sizeof in_use); memset(epoch, 0, sizeof epoch);
    const struct pc_city_view* v = pc_city_view_get();
    uint32_t pipe = 100, checked = 0, listed = 0, reopened = 0; static uint8_t was[NE];
    for (uint32_t i = 0; i < 4096; i++) s_ready_p[i] = 0;
    s_settled = s_frame;
    for (int step = 0; step < 6000; step++) {
        for (uint32_t k = below(6); k--; ) {
            const uint32_t e = below(NE), ea = 0x30000000u + 16u * e + (bindless ? 0x100000u : 0u);
            if (!in_use[e]) {
                struct city_mat_desc d = { 5000u + below(NM), { s0, s0 }, { 0, 0 }, { NULL, NULL }, { NULL, NULL }, below(4) != 0 };
                mat[e] = city_mat_ref(&d);
                struct city_mesh m; memset(&m, 0, sizeof m); m.index_count = 3 + step; m.first_index = e; m.material = mat[e];
                mesh[e] = city_mesh_add(&m);
                struct city_instance in; memset(&in, 0, sizeof in); in.flags = (1u + below(3)) << CITY_INST_PASS_SHIFT; in.mesh = mesh[e]; in.fade_far = (float)step;
                id[e] = city_inst_add(&in, ea, mat[e]);
                CHECK(id[e] != PC_CITY_NONE && mesh[e] != PC_CITY_NONE && mat[e] != PC_CITY_NONE);
                in_use[e] = 1;
            } else {
                if (below(3) == 0) {                      /* the object went: its memory is someone else's now */
                    city_inst_gone(&id[e], 1); epoch[e]++;
                    CHECK(!pc_city_owns_at(ea, 0, v->generation) && !pc_city_owns_at(ea, 1, v->generation));
                    for (int f = 0; f < NVIEW; f++) s_fl[f].own[e][0] = s_fl[f].own[e][1] = 0;
                }
                city_inst_del(id[e]); city_mesh_del(mesh[e]); city_mat_unref(mat[e]); in_use[e] = 0;
            }
        }
        if (below(4) == 0) {                              /* learn, make ready, unlearn */
            const uint32_t e = below(NE);
            if (in_use[e]) for (uint32_t p = 0; p < 2; p++) if (wants(0x30000000u + 16u * e + (bindless ? 0x100000u : 0u), p)) {
                uint32_t tex[16] = { 0 }; pc_city_learned(mat[e], p, below(3) ? pipe : 100u + below(pipe - 99u), tex, NULL, 0); pipe += below(2); }
        }
        s_ready_p[(100u + below(pipe - 99u)) & 4095] = 1;
        if (below(40) == 0) { const uint32_t e = below(NE); if (in_use[e]) pc_city_unlearn(mat[e]); }
        /* the oldest views are drawn: as they were decided */
        uint32_t oldest = s_frame + 1u;
        for (int f = 0; f < NVIEW; f++) {
            struct flight* F = &s_fl[f];
            if (!F->on) continue;
            for (uint32_t e = 0; e < NE; e++) {
                const int o = pc_city_owns_at(0x30000000u + 16u * e + (bindless ? 0x100000u : 0u), F->pass, F->g); checked++;
                if (o != F->own[e][F->pass]) { CHECK(0, "step %d: entry %u, generation %u (now %u): %d, was %d", step, e, F->g, v->generation, o, F->own[e][F->pass]); return; }
            }
            for (uint32_t k = 0; k < F->n; k++) {
                const uint32_t i = F->inst[k]; const struct city_instance* I = &v->instances[i]; listed++;
                const struct city_mesh* M = &v->meshes[F->rec[k].mesh]; const struct city_bucket* b = &v->buckets[F->pass][F->b[k]];
                if (memcmp(I, &F->rec[k], sizeof *I) || memcmp(M, &F->mesh[k], sizeof *M) || F->b[k] >= v->bucket_count[F->pass] || b->pipeline != F->bk[k].pipeline ||
                    b->texture_set != F->bk[k].texture_set || !pc_city_material(M->material)) { CHECK(0, "step %d: a record of generation %u changed under it", step, F->g); return; }
            }
            if (below(8) == 0) F->on = 0;
            else if ((int32_t)(F->frame - oldest) < 0) oldest = F->frame;
        }
        s_settled = oldest;
        frames(1);
        if (below(3) == 0 && pc_city_generation()) for (int f = 0; f < NVIEW; f++) if (!s_fl[f].on) {        /* a new view: its generation, its list, its answers */
            struct flight* F = &s_fl[f];
            F->on = 1; F->frame = s_frame; F->g = v->generation; F->pass = below(2); F->n = 0;
            static uint8_t seen[NE]; memset(seen, 0, sizeof seen);
            for (uint32_t i = 0; i < v->instance_count && F->n < NE; i++) if (city_life_has(&v->life[i][F->pass], F->g)) {
                const struct city_instance* I = &v->instances[i]; const struct city_mesh* M = &v->meshes[I->mesh]; const uint32_t b = v->bucket_of[F->pass][M->material];
                if (!(I->flags & CITY_INST_LIVE) || !(I->flags >> (CITY_INST_PASS_SHIFT + F->pass) & 1u) || !(M->flags & CITY_MESH_LIVE) || b >= v->bucket_count[F->pass]) { CHECK(0, "an open life without a draw"); return; }
                F->inst[F->n] = i; F->rec[F->n] = *I; F->mesh[F->n] = *M; F->b[F->n] = b; F->bk[F->n++] = v->buckets[F->pass][b];
                const uint32_t e = city_inst_entry(i); if (e) seen[(e & 0xFFFFFu) >> 4]++;      /* (0: its object is gone) */
            }
            uint32_t cap = 0, used[2] = { 0, 0 };
            for (uint32_t b = 0; b < v->bucket_count[F->pass]; b++) { if (v->buckets[F->pass][b].first_draw != cap) CHECK(0, "a hole between buckets"); cap += v->buckets[F->pass][b].max_draws; }
            if (cap != v->draw_capacity[F->pass] || F->n > cap) CHECK(0, "%u draws in %u", F->n, cap);
            for (uint32_t e = 0; e < NE; e++) for (uint32_t p = 0; p < 2; p++) {
                F->own[e][p] = (uint8_t)pc_city_owns_at(0x30000000u + 16u * e + (bindless ? 0x100000u : 0u), p, F->g); used[p] += F->own[e][p];
                if (p == F->pass && F->own[e][p] != seen[e]) { CHECK(0, "step %d: entry %u: the walk says %d, the list has it %u times", step, e, F->own[e][p], seen[e]); return; }
                if (p == F->pass) { if (F->own[e][p] && was[e] == 2) reopened++; was[e] = F->own[e][p] ? 1 : was[e] ? 2 : 0; }
            }
            break;
        }
    }
    CHECK(checked > 100000 && listed > 100000 && reopened > 50 && s_forgot > 5, "%u answers, %u draws, %u again, %u forgotten", checked, listed, reopened, s_forgot);
    printf("  %s: %u answers and %u draws of older generations held, %u entries registered again, %u materials forgotten\n", bindless ? "bindless" : "a set each", checked, listed, reopened, s_forgot);
    memset(s_fl, 0, sizeof s_fl); s_settled = s_frame;
    for (uint32_t e = 0; e < NE; e++) if (in_use[e]) { city_inst_del(id[e]); city_mesh_del(mesh[e]); city_mat_unref(mat[e]); }
    for (int i = 0; i < 40; i++) { frames(1); s_settled = s_frame; }
    CHECK(v->live_instances == 5 && v->draw_capacity[0] == 5 && v->draw_capacity[1] == 0 && city_mesh_free(city_mesh_dels()), "%u instances, %u buckets left", v->live_instances, v->bucket_count[0]);
    city_set_settled(NULL); city_set_forgotten(NULL);
}

/* ---- 3: the made-up instance ---- */
enum { B = 0x40000000, I0 = B + 0x1000, ENT = B + 0x1100, JM = B + 0x1200, ET = B + 0x2000, MD = B + 0x3000, REC = B + 0x4000, TR = B + 0x5000, SEC = B + 0x6000,
       MOBJ = B + 0x7000, MBLK = B + 0x7400, SH = B + 0x8000, CO0 = B + 0x8400, CO1 = B + 0x8800, IN0 = B + 0x8C00, IN1_ = B + 0x9000, VAR = B + 0x9400, LST = B + 0xA000,
       ST0 = B + 0xC000, ST1 = B + 0xE000, VB0 = B + 0x20000, VB1 = B + 0x30000, IB0 = B + 0x40000, BANDS = B + 0x50000, TX = B + 0x58000, FPH = B + 0x5A000, NENT = 6, NV = 100, NT = 60 };
static uint32_t op5(uint32_t at, int b, int cx, uint32_t ne, uint32_t nz, uint32_t fe, uint32_t fz)
{
    w8(at, 5); w8(at + 1, (uint32_t)b); w16(at + 2, (uint32_t)cx); w16(at + 4, 0); w16(at + 6, 0); w16(at + 8, nz); w32(at + 12, ne); w32(at + 16, fe); w16(at + 20, fz); return at + 24;
}
static uint32_t item(uint32_t at, uint32_t bucket, uint32_t di) { w8(at, 7); w8(at + 1, bucket); w16(at + 2, di); w32(at + 4, 0); return at + 8; }
static void elem(uint32_t at, int off, int type, int n, int size, int attr) { w8(at, off); w8(at + 1, type); w8(at + 2, n); w8(at + 3, 0); w8(at + 4, size); w8(at + 5, attr); }
static void in1(uint32_t at, uint32_t bucket, uint32_t type)
{
    w32(at, bucket); w32(at + 4, type); w8(at + 0x178, 1); w8(at + 0x10F, 0xE4);
    for (int k = 0; k < 52; k++) w16(at + 0x110u + 2u * (uint32_t)k, 0xFFFF);
    for (uint32_t o = 0xA4; o < 0xB2; o += 2) w16(at + o, 0xFFFF);
    w32(at + 0xB4, 1); w32(at + 0xB8, 4); w32(at + 0xBC, 8 + 44 + 16 + 8 + 40); w32(at + 0xC0, 2); w32(at + 0xC4, 5); w32(at + 0xC8, 11);
}
static void scene_build(void)
{
    vm_map(B, 0x60000); vm_map(0x9A0000, 0x10000);
    w32(0x9AA4E0, BANDS); const float bd[8] = { 0, 400, 750, 1500, 3500, 6000, 15000, 3.4028234e38f }; for (uint32_t i = 0; i < 8; i++) wf(BANDS + 4 * i, bd[i]);
    /* instance, entity, joint matrix (moved), transforms (turned and moved), sector matrices */
    w32(I0 + 0x14, TR); w32(I0 + 0x1C, SEC); w32(I0 + 0x30, MD); w32(I0 + 0x50, ENT); w32(I0 + 0x54, ET); w8(I0 + 0x58, 1); w16(I0 + 0x5C, 0xFFFF); w32(ENT + 0xF8, JM);
    for (uint32_t r = 0; r < 4; r++) { wf(JM + 20 * r, 1); wf(SEC + 20 * r, 1); }
    wf(JM + 48, 1000); wf(SEC + 48, 1000);
    for (uint32_t i = 0; i < NENT; i++) { const float a = 0.3f * (float)i; const float t[12] = { cosf(a), -sinf(a), 0, 100.0f * (float)i, sinf(a), cosf(a), 0, -7, 0, 0, 1, 30 }; for (uint32_t k = 0; k < 12; k++) wf(TR + 48 * i + 4 * k, t[k]); }
    /* record 0: 16-bit positions; record 1: floats */
    for (uint32_t r = 0; r < 2; r++) {
        const uint32_t e = REC + 0x100 * r;
        w16(e + 4, NT); w32(e + 8, MOBJ); wf(e + 0x28, 1); wf(e + 0x2C, 2); wf(e + 0x30, 3); wf(e + 0x34, r ? 1.5f : 50.0f);
        w32(e + 0x38, r ? VB0 + 0x8000 : VB0); w32(e + 0x3C, VB1); w32(e + 0x40, 0xFFFFFFFF); w32(e + 0x44, IB0); w32(e + 0x48, NV); w32(e + 0x4C, r ? 0 : 1);
    }
    for (uint32_t i = 0; i < NV; i++) {
        for (uint32_t k = 0; k < 3; k++) { w16(VB0 + 6 * i + 2 * k, rnd() % 65535u + 32769u); wf(VB0 + 0x8000 + 12 * i + 4 * k, (float)(rnd() % 1000u) - 500.0f); }
        w32(VB1 + 14 * i, rnd()); w32(VB1 + 14 * i + 4, rnd()); for (uint32_t k = 0; k < 3; k++) w16(VB1 + 14 * i + 8 + 2 * k, 0x3800u + rnd() % 0x800u);
    }
    for (uint32_t i = 0; i < 3 * NT; i++) w16(IB0 + 2 * i, rnd() % NV);
    /* material: object, block, shader, two classes and their programs' lists */
    w32(MOBJ + 0x14, 0x3da0); w32(MOBJ + 0x18, SH); w32(MOBJ + 0x1C, 0); w32(MOBJ + 32, MBLK);
    w32(MBLK + 4, MOBJ); for (uint32_t i = 0; i < 4; i++) wf(MBLK + 52 + 4 * i, 0.25f * (float)(i + 1)); w32(MBLK + 68, 4); w32(MBLK + 72, 2); for (uint32_t i = 0; i < 9; i++) wf(MBLK + 80 + 4 * i, (float)i);
    /* its fragment program: a texture times the block's first colour (an sRGB one) times the second row of its matrix */
    w32(VAR + 0x24, FPH); w32(FPH, 80); w32(FPH + 0x10, 0x100);
    for (uint32_t i = 0; i < 5; i++) w32(FPH + 0x18 + 4 * i, i == 0 ? 0x40 : i == 3 ? 0x44 : 0x48);
    w16(FPH + 0x40, 1); w16(FPH + 0x42, 2); w16(FPH + 0x44, 1); w16(FPH + 0x46, 4); w16(FPH + 0x48, 0);
    { uint8_t* q = vm_base + FPH + 0x100; const uint32_t all = RSX_TEST_FP_MASK_XYZW, T = RSX_TEST_FP_SWZ_IDENT;
      rsx_test_fp_instr(q, RSX_TEST_FP_OPC(RSX_TEST_FP_OP_TEX) | all | RSX_TEST_FP_INSRC_TC0 | RSX_TEST_FP_TEXU(3), 1u | T);
      rsx_test_fp_instr(q + 16, RSX_TEST_FP_OPC(2) | all, 0u | T); rsx_test_fp_put_word(q + 24, 2u | T);
      rsx_test_fp_instr(q + 48, RSX_TEST_FP_OPC(2) | all | RSX_TEST_FP_END, 0u | T); rsx_test_fp_put_word(q + 56, 2u | T); }
    /* the picture's class binds texture 0 on unit 3; the block names it */
    w32(IN0 + 0x54, 1); w16(IN0 + 0x1C, 3); w16(IN0 + 0x1E, 0); w32(MBLK + 8, TX); w32(MBLK + 12, 0x00018629); w32(MBLK + 8 + 24, 64u << 16 | 64u); w32(TX, 77);
    w32(SH + 76, SH + 0x100); memset(vm_base + SH + 0x100, 255, 21); w8(SH + 0x100, 0); w8(SH + 0x110, 1); w32(SH + 92, SH + 0x140); w32(SH + 0x140, CO0); w32(SH + 0x144, CO1);
    w32(CO0 + 8, VAR); w32(CO0 + 0x38, IN0); w32(CO1 + 8, VAR + 0x100); w32(CO1 + 0x38, IN1_);
    in1(IN0, 9, 0); in1(IN1_, 200, 2);
    w16(IN0 + 0x110 + 2, 262); w16(IN0 + 0x110 + 6, 259); w16(IN0 + 0xA8, 464); w16(IN0 + 0xAE, 256); w32(IN0 + 0x9C, 2); w32(IN0 + 0x58, 467u << 16 | 3u << 10 | 0); w32(IN0 + 0x5C, 0u << 16 | 0x8000u | 8u << 10 | 0); w16(IN0 + 0xB0, 2);
    w16(IN1_ + 0x110 + 2, 256);
    const uint32_t vc[5][2] = { { 24184, 467 }, { 1809, 464 }, { 1603, 256 }, { 1612, 259 }, { 1607, 262 } };
    for (uint32_t i = 0; i < 5; i++) { w32(LST + 12 * i, vc[i][0]); w16(LST + 12 * i + 6, vc[i][1]); }
    w32(LST + 0x80, 1607); w16(LST + 0x86, 256); w32(LST + 0x90, 1745); w32(LST + 0xA0, 1745);
    w32(VAR + 40, LST); w32(VAR + 44, 5); w32(VAR + 56, LST + 0x90); w32(VAR + 60, 1); w32(VAR + 112, LST + 0xA0); w32(VAR + 116, 1); w32(VAR + 0x58, LST + 0xC0); w32(VAR + 0x5C, 2);
    /* the programs: instructions that read c256 .. c259 (and, in the main one, c470: its own number) and c260 */
    w32(VAR + 32, LST + 0x200); w32(VAR + 0x100 + 32, LST + 0x300);
    for (uint32_t s = 0; s < 2; s++) {
        const uint32_t h = LST + 0x200 + 0x100 * s, nl = s ? 0 : 1, at = s ? 32 : 48, n = 4;
        w32(h, n << 16); w32(h + 16, at); w32(h + 20, nl); if (nl) { w32(h + 24, 470); wf(h + 32, 0.5f); wf(h + 44, -2.0f); }
        for (uint32_t i = 0; i < n; i++) { w32(h + at + 16 * i, 0); w32(h + at + 16 * i + 4, (nl && i == 3 ? 470u : 256u + i) << 12); w32(h + at + 16 * i + 8, 3u << 6); w32(h + at + 16 * i + 12, i == n - 1); }
    }
    w32(VAR + 0x100 + 40, LST + 0x80); w32(VAR + 0x100 + 44, 1); w32(VAR + 0x100 + 0x58, LST + 0xC0); w32(VAR + 0x100 + 0x5C, 1);
    w32(LST + 0xC0, LST + 0x100); w32(LST + 0xC4, LST + 0x120); w8(LST + 0x100, 1); w8(LST + 0x101, 12); elem(LST + 0x108, 0, 2, 3, 12, 0);
    w8(LST + 0x120, 3); w8(LST + 0x121, 14); elem(LST + 0x128, 0, 6, 1, 4, 2); elem(LST + 0x130, 4, 6, 1, 4, 10); elem(LST + 0x138, 8, 3, 3, 6, 8);
    const uint32_t L0[4][3] = { { 0, 0, 0 }, { 2, 1, 0 }, { 10, 1, 4 }, { 8, 1, 8 } };
    w8(IN0 + 0xD8, 4); w8(IN1_ + 0xD8, 1); for (uint32_t i = 0; i < 4; i++) { w8(IN0 + 0xD9 + i, L0[i][0]); w8(IN0 + 0xE9 + i, L0[i][1]); w8(IN0 + 0xF9 + i, L0[i][2]); }
    /* entries: 0..4 ordinary (4 on the float record), 5 hidden */
    for (uint32_t i = 0; i < NENT; i++) { const uint32_t e = ET + 16 * i; w8(e, i == 5 ? 8 : i == 1 ? 0x44 : 0); w8(e + 1, 7 * i); w8(e + 2, 64); w32(e + 4, REC + (i == 4 ? 0x100 : 0) + 3); w16(e + 8, i); w16(e + 10, 0); w32(e + 12, MBLK); }
    w32(MD + 4, NENT); w32(MD + 0x28, ST0); w32(MD + 0x38, ST1);
    /* the picture's list: 0 always; 1 near / 2 far of one switch (band 1); 3 under two switches round centres far apart; 4 below a run-time bit's switch; 5 hidden */
    uint32_t a = ST0; a = item(a, 9, 0); a = item(a, 9, 5);
    a = op5(a, 1, 25, ST0 + 0x400, 8, ST0 + 0x420, 8); item(ST0 + 0x400, 9, 1); item(ST0 + 0x420, 9, 2);
    a = op5(a, 2, 25, ST0 + 0x440, 24, 0, 0); op5(ST0 + 0x440, 1, 400, 0, 0, ST0 + 0x460, 8); item(ST0 + 0x460, 9, 3);
    const uint32_t s6 = a; a = op5(a, 1, 25, ST0 + 0x480, 8, 0, 0); w8(s6, 6); item(ST0 + 0x480, 9, 4);
    w32(MD + 0x2C, a - ST0);
    /* shadows: 0, 1 with the picture's ranges, 2 always, 4 always */
    a = ST1; a = item(a, 200, 0); a = op5(a, 1, 25, ST1 + 0x400, 8, 0, 0); item(ST1 + 0x400, 200, 1); a = item(a, 200, 2); a = item(a, 200, 4);
    w32(MD + 0x3C, a - ST1);
}
/* a registered object's vertices from the PC buffers, against the guest's record; its place against job 204's formula */
static void verify_entry(uint32_t inst_ea, uint32_t di, const struct city_instance* in)
{
    const struct pc_city_view* v = pc_city_view_get(); const struct city_mesh* m = &v->meshes[in->mesh];
    const uint32_t E = r32(inst_ea + 0x54) + 16 * di, rec = r32(E + 4) & ~15u, T = r32(inst_ea + 0x14) + 48 * r16(E + 8), S = r32(inst_ea + 0x1C) + 64 * r16(E + 10);
    double w[3][4];
    for (uint32_t k = 0; k < 3; k++) {
        double A[4]; for (uint32_t q = 0; q < 4; q++) { A[q] = 0; for (uint32_t s = 0; s < 3; s++) A[q] += (double)rf(S + 16 * s + 4 * k) * rf(T + 16 * s + 4 * q); }
        A[3] += rf(S + 48 + 4 * k);
        for (uint32_t q = 0; q < 3; q++) w[k][q] = A[q] * (rf(rec + 0x34) * rf(0x009DA390u));
        w[k][3] = A[3] + A[0] * rf(rec + 0x28) + A[1] * rf(rec + 0x2C) + A[2] * rf(rec + 0x30);
        for (uint32_t q = 0; q < 4; q++) CHECK(fabs(w[k][q] - in->world[k][q]) <= 1e-3 + 1e-5 * fabs(w[k][q]), "entry %u world[%u][%u] %g %g", di, k, q, w[k][q], in->world[k][q]);
    }
    const struct city_material* mt = pc_city_material(m->material); CHECK(mt != NULL); if (!mt) return;
    uint32_t sid = mt->shader; const struct city_shader* sh = pc_city_shader(sid);
    if (!sh) return;                                    /* (only in the shadow pass) */
    const struct city_layout* L = pc_city_layout(sh->layout);
    CHECK(m->index_count == 3 * r16(rec + 4));
    const uint32_t nv = r32(rec + 0x48), ix = r32(rec + 0x44) & 0x7FFFFFFF;
    for (uint32_t i = 0; i < m->index_count; i++) { uint16_t a; memcpy(&a, s_ib + 2ull * (m->first_index + i), 2); CHECK(a == r16(ix + 2 * i) && a < nv); }
    for (uint32_t i = 0; i < nv; i++) {
        const uint8_t* p = s_vb + ((uint64_t)(uint32_t)m->vertex_offset + i) * L->stride; float d[3], g[3]; const uint32_t pf = r32(rec + 0x4C), ps = r32(rec + 0x38) & 0x7FFFFFFF;
        CHECK(L->a[0].attr == 0);
        for (uint32_t k = 0; k < 3; k++) {
            if (L->a[0].fmt == CITY_F_SNORM16X4) { int16_t s; memcpy(&s, p + L->a[0].offset + 2 * k, 2); d[k] = (float)s / 32767.0f; } else memcpy(&d[k], p + L->a[0].offset + 4 * k, 4);
            g[k] = pf & 1u ? (float)(int16_t)r16(ps + 6 * i + 2 * k) / 32767.0f : rf(ps + 12 * i + 4 * k);
            CHECK(d[k] == g[k] && d[k] >= m->box_min[k] && d[k] <= m->box_max[k], "entry %u vertex %u.%u %g %g", di, i, k, d[k], g[k]);
        }
        const double x = d[0] - m->sphere[0], y = d[1] - m->sphere[1], z = d[2] - m->sphere[2]; CHECK(sqrt(x * x + y * y + z * z) <= m->sphere[3] * 1.0001 + 1e-6);
    }
}

/* what stays without a user is no leak: the counts without it (KEEPING) */
static void stats_used(struct pc_city_stats* s)
{
    pc_city_stats_get(s);
    if (!pc_city_keep()) return;
    CHECK(s->geoms_kept || !s->vertex_bytes); s->vertex_bytes = s->index_bytes = 0;
}
/* a mod puts another model in the place of a loaded one: same records, same first vertices, other bytes behind them */
static uint32_t verify_all(void)
{
    const struct pc_city_view* v = pc_city_view_get(); uint32_t n = 0;
    for (uint32_t i = 0; i < v->instance_count; i++) {
        const uint32_t e = city_inst_entry(i);
        if ((v->instances[i].flags & CITY_INST_LIVE) && e >= ET && e < ET + 16u * NENT) { verify_entry(I0, (e - ET) / 16u, &v->instances[i]); n++; }
    }
    return n;
}
static uint64_t geometry_of(uint32_t di)                /* where the entry's vertices are, on the card */
{
    const struct pc_city_view* v = pc_city_view_get();
    for (uint32_t i = 0; i < v->instance_count; i++) if ((v->instances[i].flags & CITY_INST_LIVE) && city_inst_entry(i) == ET + 16u * di) return (uint64_t)(uint32_t)v->meshes[v->instances[i].mesh].vertex_offset << 32 | v->meshes[v->instances[i].mesh].first_index;
    return ~0ull;
}
static void test_new_bytes(void)
{
    static uint8_t keep[0x9000], kept_i[0x200]; memcpy(keep, vm_base + VB0, sizeof keep); memcpy(kept_i, vm_base + IB0, sizeof kept_i);
    w8(ET + 1, 0); w8(ET + 32, 0);
    pc_city_src_attach(I0); settle(12);
    CHECK(verify_all() == 5);
    uint32_t tex[16] = { 0 }; s_pipe_ok = 1; pc_city_learned(wants(ET, 0) - 1u, 0, 60, tex, NULL, 0); frames(20); CHECK(pc_city_owns(ET, 0));
    const uint64_t g0 = geometry_of(0), g4 = geometry_of(4);
    /* moved vertices behind the first one, in record 0's positions; nobody says anything: the guard cannot see it */
    for (int round = 0; round < 12; round++) {
        for (uint32_t i = 4; i < NV; i++) w16(VB0 + 6 * i, 32769u + rnd() % 65535u);
        const uint64_t at = geometry_of(0);
        if (!round) { for (int i = 0; i < 60; i++) settle(1); CHECK(geometry_of(0) == at, "(the guard sees only the first bytes)"); }
        pc_city_src_bytes(VB0 + 24, 6 * NV - 24); pc_city_src_step(100000); frames(1); CHECK(geometry_of(0) == at || geometry_of(0) == ~0ull, "named, but not all of it yet");
        pc_city_src_bytes(0, 0); pc_city_src_step(100000); frames(1);
        CHECK(!pc_city_owns(ET, 0), "round %d: the game draws it until the new one is up", round);
        settle(12);
        CHECK(geometry_of(0) != at && verify_all() == 5, "round %d", round);       /* every vertex against the game's bytes: also past the 8 times a moving thing gets */
        CHECK(geometry_of(4) == g4, "another record's vertices stay where they are");
        const uint32_t m = wants(ET, 0); CHECK(!m == !!pc_city_keep(), "the material is the same: known, when it is kept"); if (m) pc_city_learned(m - 1u, 0, 60, tex, NULL, 0);
        frames(20); CHECK(pc_city_owns(ET, 0) && pc_city_owns(ET + 16, 0));
    }
    /* the indices; many ranges, out of order, some touching, most elsewhere */
    for (uint32_t i = 8; i < 3 * NT; i++) w16(IB0 + 2 * i, rnd() % NV);
    for (uint32_t i = 700; i--; ) pc_city_src_bytes(B + 0x55000 + 32 * i, i & 1u ? 32 : 8);
    for (uint32_t i = 3 * NT; i-- > 8; ) pc_city_src_bytes(IB0 + 2 * i, 2);
    pc_city_src_bytes(0, 0); settle(12); CHECK(verify_all() == 5, "indices");
    /* a mesh the card cannot take (an index past the vertices) stays with the game, and comes back with the good one */
    w16(IB0 + 40, NV + 7); pc_city_src_bytes(IB0 + 40, 2); pc_city_src_bytes(0, 0); settle(12);
    CHECK(!wants(ET, 0) && !pc_city_owns(ET, 0));
    memcpy(vm_base + IB0, kept_i, sizeof kept_i); memcpy(vm_base + VB0, keep, sizeof keep);
    pc_city_src_bytes(IB0, sizeof kept_i); pc_city_src_bytes(VB0, 6 * NV); pc_city_src_bytes(0, 0); settle(12);
    CHECK(verify_all() == 5, "the game's own again"); (void)g0;
    pc_city_src_bytes(0, 0); pc_city_src_detach(I0);
    pc_city_src_bytes(VB0, 64); pc_city_src_bytes(0, 0);                             /* (told while it leaves) */
    settle(12);
}

/* ---- KEEPING: a block that comes back is the city's as soon as it is read, wherever it lies; other bytes are something else ---- */
static int owned_all(uint32_t et) { return pc_city_owns(et, 0) && pc_city_owns(et + 16, 0) && pc_city_owns(et + 32, 0); }
static void teach(uint32_t et) { uint32_t tex[16] = { 0 }; for (uint32_t i = 0; i < NENT; i++) for (uint32_t p = 0; p < 2; p++) { const uint32_t m = wants(et + 16 * i, p); if (m) { pc_city_learned(m - 1u, p, 60 + p, tex, NULL, 0); frames(5); } } frames(10); }
static void test_keep(void)
{
    enum { D = 0x10000000 };
    struct pc_city_stats a, b;
    const struct pc_city_view* v = pc_city_view_get();
    for (uint32_t i = 0; i < 64; i += 4) w32(TX + i, rnd());
    w8(ET + 1, 0); w8(ET + 32, 0); wf(TR + 12, 0.0f);
    s_pipe_ok = 1;
    pc_city_src_attach(I0); settle(12);
    const uint32_t m0 = wants(ET, 0); CHECK(m0); if (!m0) return;
    CHECK(!city_mat_units(m0 - 1u, 0) == 0 && city_mat_units(m0 - 1u, 0)[3] && !city_mat_units(m0 - 1u, 0)[0], "which picture is on which unit");
    teach(ET); CHECK(owned_all(ET) && pc_city_owns(ET, 1));
    pc_city_src_detach(I0); settle(30); pc_city_stats_get(&a);
    CHECK(a.mats_kept >= 1 && a.geoms_kept >= 2 && !pc_city_owns(ET, 0), "%u materials, %u shapes kept", a.mats_kept, a.geoms_kept);
    /* the same block at another address, its textures and vertices too, while the old memory is something else's */
    vm_map(B + D, 0x60000); memcpy(vm_base + B + D, vm_base + B, 0x60000);
    static uint8_t was[0x60000]; memcpy(was, vm_base + B, sizeof was);
    static const uint32_t ptr[] = { I0 + 0x14, I0 + 0x1C, I0 + 0x30, I0 + 0x50, I0 + 0x54, ENT + 0xF8, REC + 0x38, REC + 0x3C, REC + 0x44, REC + 0x138, REC + 0x13C, REC + 0x144, REC + 8, REC + 0x108, MBLK + 4, MBLK + 8, MD + 0x28, MD + 0x38 };
    for (uint32_t i = 0; i < sizeof ptr / 4; i++) w32(ptr[i] + D, r32(ptr[i]) + D);
    for (uint32_t i = 0; i < NENT; i++) { w32(ET + D + 16 * i + 4, r32(ET + 16 * i + 4) + D); w32(ET + D + 16 * i + 12, r32(ET + 16 * i + 12) + D); }
    for (uint32_t i = 0; i < 0x480; i += 4) for (uint32_t q = 0; q < 2; q++) { const uint32_t at = (q ? ST1 : ST0) + D + i, x = r32(at); if (x >= ST0 && x < ST1 + 0x1000) w32(at, x + D); }
    for (uint32_t i = 0; i < 0x20000; i += 4) w32(VB0 + i, rnd());
    for (uint32_t i = 0; i < 64; i += 4) w32(TX + i, rnd());
    pc_city_src_attach(I0 + D); settle(3);              /* (two frames for its maker, one to go live) */
    CHECK(owned_all(ET + D) && pc_city_owns(ET + D, 1), "it is back: nothing is learned again");
    pc_city_stats_get(&b);
    CHECK(b.mats_new == a.mats_new && b.geoms_new == a.geoms_new && b.mats_back > a.mats_back && b.geoms_back > a.geoms_back, "new: %u materials, %u shapes", b.mats_new - a.mats_new, b.geoms_new - a.geoms_new);
    memcpy(vm_base + B, was, sizeof was);
    /* the texture's memory shows another picture: another material; the entry is not the city's until that one is learned. Then
     * the first picture again: known, and it takes over with no generation in between that nobody draws */
    for (int round = 0; round < 2; round++) {
        const uint32_t old = r32(TX + D);
        w32(TX + D, old + 1); pc_city_src_textures(0); settle(14); settle(12);
        const uint32_t m1 = wants(ET + D, 0);
        if (!round) { CHECK(m1 && m1 != m0 && !pc_city_owns(ET + D, 0), "another picture"); teach(ET + D); } else CHECK(!m1);
        CHECK(owned_all(ET + D));
        w32(TX + D, old); pc_city_src_textures(0);
        for (int i = 0; i < 40; i++) { settle(1); CHECK(owned_all(ET + D), "a gap at %d", i); if (!owned_all(ET + D)) break; }
        uint32_t n = 0; for (uint32_t i = 0; i < v->instance_count; i++) if ((v->instances[i].flags & CITY_INST_LIVE) && city_inst_entry(i) == ET + D) { n++; CHECK(v->meshes[v->instances[i].mesh].material == m0 - 1u); }
        CHECK(n == 1, "%u", n);
        if (round == 1) w32(TX + D + 60, r32(TX + D + 60) + 1);     /* bytes the cheap check does not see: all of it is read when a draw showed another picture */
        if (round == 1) { for (int i = 0; i < 80; i++) settle(1); CHECK(owned_all(ET + D)); pc_city_src_textures(1); settle(80); CHECK(wants(ET + D, 0)); teach(ET + D); CHECK(owned_all(ET + D)); w32(TX + D + 60, r32(TX + D + 60) - 1); pc_city_src_textures(1); settle(80); CHECK(owned_all(ET + D)); }
    }
    /* the game fades a texture in: its lowest mip level from 1.0 to 0, the block written in each frame. The same material, and
     * nothing is made again; a block that comes back in the middle of it is the one that is known, too */
    {
        const uint32_t w3 = r32(MBLK + D + 20); uint32_t gen = pc_city_generation();
        pc_city_stats_get(&a);
        for (uint32_t lod = 257; lod-- > 0; lod -= lod % 5u) {
            w32(MBLK + D + 20, (w3 & 0x8007FFFFu) | lod << 19); pc_city_src_material(MBLK + D); settle(1);
            CHECK(owned_all(ET + D), "a gap at %u", lod); if (!owned_all(ET + D)) break;
            if (lod == 100u) { pc_city_src_detach(I0 + D); settle(20); pc_city_src_attach(I0 + D); settle(3); CHECK(owned_all(ET + D), "back in the middle of a fade"); gen = pc_city_generation(); pc_city_stats_get(&a); }
        }
        pc_city_stats_get(&b);
        CHECK(gen == pc_city_generation() && b.mats_moved == a.mats_moved && b.mats_new == a.mats_new && b.thrown_out == a.thrown_out, "%u moved on, %u new", b.mats_moved - a.mats_moved, b.mats_new - a.mats_new);
        w32(MBLK + D + 20, (w3 & 0x8007FFFFu) | 512u << 19); pc_city_src_material(MBLK + D); settle(14); CHECK(wants(ET + D, 0), "two levels are no fade");
        w32(MBLK + D + 20, w3); pc_city_src_material(MBLK + D); settle(14); CHECK(owned_all(ET + D));
    }
    /* the game writes another texture into the block (a streamed one came in): seen at once */
    for (uint32_t i = 0; i < 64; i += 4) w32(TX + D + 0x100 + i, rnd());
    w32(MBLK + D + 8, TX + D + 0x100); pc_city_src_material(MBLK + D); settle(2); frames(1);
    CHECK(wants(ET + D, 0) && !pc_city_owns(ET + D, 0), "the block names another picture");
    w32(MBLK + D + 8, TX + D); pc_city_src_material(MBLK + D); settle(14); CHECK(owned_all(ET + D));
    /* one picture that changes all the time is known by its address, and its material is not kept */
    for (int i = 0; i < 12; i++) { w32(TX + D, rnd()); pc_city_src_textures(0); settle(14); }
    const uint32_t mx = wants(ET + D, 0); CHECK(mx && !city_mat_units(mx - 1u, 0)[3], "a screen");
    teach(ET + D); pc_city_stats_get(&a); CHECK(owned_all(ET + D));
    pc_city_src_detach(I0 + D); settle(40); pc_city_stats_get(&b); CHECK(!pc_city_material(mx - 1u) && b.mats_kept > a.mats_kept, "%u then %u", a.mats_kept, b.mats_kept);
    /* the picture for the same bytes changes (a texture pack): a kept material of it goes, all of them on demand */
    pc_city_unlearn(m0 - 1u); frames(60); CHECK(!pc_city_material(m0 - 1u) || !city_learned_get(m0 - 1u, 0)->state);
    pc_city_stats_get(&a); const uint32_t gone = city_keep_drop(1000); CHECK(gone == a.mats_kept); settle(40); pc_city_stats_get(&b); CHECK(!b.mats_kept);
    settle(12);
    printf("  kept: came back %u materials, %u shapes; %u pictures read\n", b.mats_back, b.geoms_back, s_tex_asked);
}

/* ---- AHEAD: one draw of a kind, then its other materials from their files ---- */
static float s_lin(float c) { return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f); }
static void ahead_rows(float r[3][4], float c0)
{
    const float a[4] = { s_lin(c0), s_lin(0.5f), s_lin(0.75f), s_lin(0.75f) }, b[4] = { 3, 4, 5, 0 }, t[4] = { 0.5f, 1, 0, 9 };
    memcpy(r[0], a, 16); memcpy(r[1], b, 16); memcpy(r[2], t, 16);
}
static void test_ahead(void)
{
    struct pc_city_stats a, b;
    uint32_t tex[16] = { 0 }; float r[3][4];
    pc_city_ahead_allow(1);
    pc_city_src_attach(I0); settle(12);
    const uint32_t m0 = wants(ET, 0), s0 = wants(ET, 1); CHECK(m0 && s0); if (!m0 || !s0) return;
    CHECK(!pc_city_ahead_next(), "nothing is known of the kind");
    ahead_rows(r, 0.25f); pc_city_learned(m0 - 1u, 0, 60, tex, r, 3);
    const float sh[2][4] = { { 0 }, { 1, 1, 0, 0 } }; pc_city_learned(s0 - 1u, 1, 61, tex, sh, 2);
    settle(12); teach(ET); CHECK(pc_city_owns(ET, 0) && pc_city_owns(ET, 1));
    pc_city_stats_get(&a); CHECK(a.kinds >= 2, "%u kinds, %u not", a.kinds, a.kinds_off);
    while (pc_city_ahead_next()) pc_city_ahead_done();
    /* another colour in the same block, so another material of that kind: in the queue as it is loaded, whole */
    wf(MBLK + 52, 0.125f); pc_city_src_material(MBLK); settle(3);
    const struct pc_city_ahead* q; uint32_t n = 0;
    while ((q = pc_city_ahead_next()) != NULL) {
        n++;
        if (q->pass == 0) {
            ahead_rows(r, 0.125f);
            CHECK(q->pipeline == 60 && q->mask == 1u << 3 && q->nrow == 3 && q->d[3][0] == TX && q->d[3][1] == 0x00018629 && q->unit[3] && q->unit[3] == city_mat_units(q->mat, 0)[3], "%u %X %u", q->pipeline, q->mask, q->nrow);
            for (uint32_t y = 0; y < 3; y++) for (uint32_t x = 0; x < 4; x++) CHECK(fabsf(q->row[y][x] - r[y][x]) < 1e-5f, "row %u.%u %g, not %g", y, x, q->row[y][x], r[y][x]);
            pc_city_learned_ahead(q->mat, 0, q->key + 1u, q->pipeline, tex, q->row, q->nrow); CHECK(!city_learned_get(q->mat, 0)->state, "that number is another material now");
        } else CHECK(q->pipeline == 61 && !q->mask && q->nrow == 2 && q->row[1][0] == 1.0f);
        pc_city_learned_ahead(q->mat, q->pass, q->key, q->pipeline, tex, q->row, q->nrow);
        pc_city_ahead_done();
    }
    settle(12); pc_city_stats_get(&b);
    CHECK(n == 2 && b.mats_ahead - a.mats_ahead == 2 && b.mats_new == a.mats_new && pc_city_owns(ET, 0) && pc_city_owns(ET, 1), "%u in the queue, %u learned, %u from draws", n, b.mats_ahead - a.mats_ahead, b.mats_new - a.mats_new);
    /* a draw that shows other constants than the file gives: that kind is never learned ahead again */
    wf(MBLK + 52, 0.75f); w32(MBLK + 16, 0x00010101); pc_city_src_material(MBLK); settle(3); CHECK(!pc_city_ahead_next() || pc_city_ahead_next()->pass == 1);
    const uint32_t m1 = wants(ET, 0); CHECK(m1);
    if (m1) { ahead_rows(r, 0.7f); pc_city_learned(m1 - 1u, 0, 60, tex, r, 3); }
    settle(6); pc_city_stats_get(&b); CHECK(b.kinds_off == a.kinds_off + 1, "%u", b.kinds_off);
    while (pc_city_ahead_next()) pc_city_ahead_done();
    wf(MBLK + 52, 0.0625f); pc_city_src_material(MBLK); settle(3); CHECK(!pc_city_ahead_next() || pc_city_ahead_next()->pass == 1); CHECK(wants(ET, 0));
    pc_city_ahead_allow(0);
    wf(MBLK + 52, 0.25f); w32(MBLK + 16, 0);
    pc_city_src_detach(I0); settle(40); (void)city_keep_drop(1000); settle(40);
    printf("  ahead: %u materials, %u kinds, %u not\n", b.mats_ahead, b.kinds, b.kinds_off);
}

static void test_scene(void)
{
    scene_build();
    struct pc_city_stats z, s; stats_used(&z);
    pc_city_set_drawing(0, 1); pc_city_set_drawing(1, 1);
    pc_city_src_attach(I0); s_busy = 1; settle(12); s_busy = 0; settle(4);
    pc_city_stats_get(&s);
    const struct pc_city_view* v = pc_city_view_get();
    /* 0: one record for both passes; 1: the same; 2: a range in the picture, always in shadows = two; 3: refused (two
     * centres); 4: refused in the picture (run-time switch), in the shadows = one */
    CHECK(v->live_instances - z.instances == 5, "%u instances", v->live_instances - z.instances);
    CHECK(s.refused_distance == z.refused_distance + 1 && s.refused_dynamic == z.refused_dynamic + 1, "distance %u dynamic %u format %u material %u memory %u", s.refused_distance - z.refused_distance, s.refused_dynamic - z.refused_dynamic, s.refused_format, s.refused_material, s.refused_memory);
    const uint32_t m = wants(ET, 0) - 1u; CHECK(m + 1u && wants(ET + 16, 0) == m + 1 && !wants(ET + 48, 0) && !wants(ET + 64, 0) && wants(ET + 64, 1) && !wants(ET + 80, 0));
    const struct city_shader* sh = pc_city_shader(pc_city_material(m)->shader); CHECK(sh->ncon == 3 + 3 + 4 + 2 + 1 && sh->nconst_rows == 6 && sh->flags == 1);
    struct city_rows rows; city_rows_take(&rows);
    const uint32_t* r0 = rows.row[pc_city_material(m)->const_first]; const float* cr = (const float*)rows.row[r0[3]];
    for (uint32_t i = 0; i < sh->ncon; i++) {
        const struct city_const c = sh->con[i]; const uint32_t q = sh->slot[i];
        if (q == 467) CHECK(c.kind == CITY_C_MATERIAL && cr[4 * c.row] == 0.25f && cr[4 * c.row + 3] == 1.0f);
        else if (q == 470) CHECK(c.kind == CITY_C_MATERIAL && cr[4 * c.row] == 0.5f && cr[4 * c.row + 3] == -2.0f);
        else if (q == 464) CHECK(c.kind == CITY_C_CELL && cr[4 * c.row] == 4 && cr[4 * c.row + 1] == 2);
        else if (q < 259) CHECK(c.kind == CITY_C_MATERIAL && cr[4 * c.row + 1] == (float)(3 * (q - 256) + 1), "%u row %u", q, c.row);
        else if (q < 262) CHECK(c.kind == CITY_C_NORMAL && c.row == q - 259); else CHECK(c.kind == CITY_C_MVP && c.row == q - 262);
    }
    uint32_t n = 0;
    for (uint32_t i = 0; i < v->instance_count; i++) {
        const struct city_instance* in = &v->instances[i];
        if (!(in->flags & CITY_INST_LIVE) || in->world[2][3] != 30.0f + 3.0f * 1.0f) continue;
        for (uint32_t di = 0; di < NENT; di++) if (in->flags >> CITY_INST_VARIANT_SHIFT == 7 * di) {
            n++; verify_entry(I0, di, in);
            const uint32_t pass = in->flags >> CITY_INST_PASS_SHIFT & 3u; const struct city_mesh* q = &v->meshes[in->mesh];
            const float k = in->world[0][0], *S = q->sphere; (void)k;
            float c[3]; for (int r = 0; r < 3; r++) c[r] = in->world[r][0] * S[0] + in->world[r][1] * S[1] + in->world[r][2] * S[2] + in->world[r][3];
            const int lod = di == 1 || (di == 2 && pass == 1);
            if (lod) CHECK(fabsf(c[0] - 1100.0f) < 0.05f && fabsf(c[1]) < 0.05f && fabsf(c[2]) < 0.05f, "centre %g %g %g", c[0], c[1], c[2]);
            CHECK(in->fade_near == (di == 2 && pass == 1 ? 750.0f : 0.0f) && in->fade_far == (di == 1 ? 750.0f : 3.4e38f), "entry %u pass %u %g..%g", di, pass, in->fade_near, in->fade_far);
            CHECK(pass == (di <= 1 ? 3u : di == 4 ? 2u : 0u) || (di == 2 && (pass == 1 || pass == 2)), "entry %u pass %u", di, pass);
            CHECK((in->flags >> CITY_INST_STENCIL_SHIFT & 0xFFu) == (di == 1 ? 0x44u : 0u));
        }
    }
    CHECK(n >= 5, "%u found", n);
    /* learned: owned; the game hides one: gone at the next look, back when it shows again */
    uint32_t tex[16] = { 0 }; s_pipe_ok = 1; pc_city_learned(m, 0, 60, tex, NULL, 0); frames(20); CHECK(pc_city_owns(ET, 0) && pc_city_owns(ET + 32, 0) && !pc_city_owns(ET + 48, 0) && !pc_city_owns(ET, 1));
    w8(ET + 32, 8); pc_city_src_touch(I0); pc_city_src_step(100000); frames(1); CHECK(!pc_city_owns(ET + 32, 0) && pc_city_owns(ET, 0)); settle(5); CHECK(v->live_instances - z.instances == 3);
    w8(ET + 32, 0); for (int i = 0; i < 30; i++) settle(1); CHECK(pc_city_owns(ET + 32, 0), "the guard found it by itself"); CHECK(v->live_instances - z.instances == 5);
    wf(TR + 12, 5.0f); for (int i = 0; i < 30; i++) settle(1); { int ok = 0; for (uint32_t i = 0; i < v->instance_count; i++) if ((v->instances[i].flags & CITY_INST_LIVE) && v->instances[i].world[0][3] == 1000.0f + 5.0f + 1.0f) ok = 1; CHECK(ok, "moved"); }
    for (int i = 0; i < 12; i++) { w8(ET + 1, (uint32_t)i); pc_city_src_touch(I0); settle(2); } CHECK(!pc_city_owns(ET, 0), "what keeps changing stays out");
    pc_city_src_detach(I0); for (uint32_t i = 0; i < NENT; i++) CHECK(!pc_city_owns(ET + 16 * i, 0));
    test_new_bytes();
    if (pc_city_keep()) { test_keep(); if (pc_city_keep() > 1) test_ahead(); }
    settle(12); stats_used(&s);
    CHECK(v->live_instances == z.instances && s.meshes == z.meshes && s.vertex_bytes == z.vertex_bytes && s.index_bytes == z.index_bytes && s.sources == z.sources && s.materials == z.materials,
          "left behind: %u instances %u meshes %u materials %llu + %llu bytes", v->live_instances - z.instances, s.meshes - z.meshes, s.materials - z.materials, (unsigned long long)s.vertex_bytes, (unsigned long long)s.index_bytes);
}

/* ---- 3b: an object comes or goes at the worst moment ---- */
static void come(void) { pc_city_src_attach(I0); }
static void go(void) { pc_city_src_detach(I0); }
static void test_moments(void)
{
    struct pc_city_stats z, s;
    scene_build();
    /* the very first ones: named while the worker looks whether there is anything new */
    pc_city_src_attach(I0 + 0x400u);                    /* (nothing readable there: it only has a slot) */
    for (int i = 0; i < 6; i++) { pc_city_src_step(100000); frames(1); }
    pc_city_stats_get(&z);
    pc_city_src_touch(I0 + 0x400u); s_at_what[4] = come; pc_city_src_step(100000); CHECK(s_at_did & 16);
    settle(12); pc_city_stats_get(&s); CHECK(s.entries == z.entries + NENT, "an object nobody looks at: %u entries", s.entries - z.entries);
    go(); settle(12); pc_city_stats_get(&s); CHECK(s.entries == z.entries);
    /* it leaves when the worker has just taken it up, and is back before the worker has read it: its maker gets its two frames */
    for (int late = 0; late < 2; late++) {
        come(); frames(3); s_at_did = 0;
        s_at_what[1] = go; s_at_what[late ? 3 : 2] = come;
        pc_city_src_step(100000); pc_city_stats_get(&s);
        CHECK((s_at_did & 2) && s.entries == z.entries, "read at once: %u entries", s.entries - z.entries);
        if (s_at_what[3]) { s_at_what[3] = NULL; come(); }                  /* (it was not read at all: right) */
        settle(12); pc_city_stats_get(&s); CHECK(s.entries == z.entries + NENT && s.instances == z.instances + 5u, "round %d: %u entries, %u instances", late, s.entries - z.entries, s.instances - z.instances);
        go(); settle(12); pc_city_stats_get(&s); CHECK(s.entries == z.entries && s.instances == z.instances);
    }
    pc_city_src_detach(I0 + 0x400u); settle(4);
    /* the upload takes a shape's vertices and has no room for its indices, and nothing is copied meanwhile (m_write looks) */
    settle(12); stats_used(&z);
    for (uint32_t i = 0; i < NV; i++) for (uint32_t k = 0; k < 3; k++) w16(VB0 + 6 * i + 2 * k, rnd() % 65535u + 32769u);     /* (another shape: a kept one is not uploaded) */
    s_done = s_tick; s_no_index = 3; come(); frames(3);
    for (int i = 0; i < 8; i++) { pc_city_src_step(100000); Sleep(3); frames(1); }
    CHECK(!s_no_index); settle(12); CHECK(verify_all() == 5);
    go(); settle(12); stats_used(&s); CHECK(s.vertex_bytes == z.vertex_bytes && s.index_bytes == z.index_bytes, "left behind: %llu + %llu bytes", (unsigned long long)(s.vertex_bytes - z.vertex_bytes), (unsigned long long)(s.index_bytes - z.index_bytes));
}

/* ---- 4: leaving while the worker reads ---- *
 * The worker runs on its own thread; the object leaves at any moment, its memory is something else's at once, and it comes
 * back. Nothing of it is the city's from the call on, nobody waits for the worker, and what is made in the end is right. */
static volatile LONG s_stop;
static DWORD WINAPI step_thread(LPVOID a) { (void)a; city_thread_is_low(); while (!s_stop) pc_city_src_step(300); return 0; }
static double secs(void);
static void test_leaving(void)
{
    struct pc_city_stats z, s; stats_used(&z);
    static uint8_t keep[0x50000]; memcpy(keep, vm_base + B, sizeof keep);
    static const uint32_t part[4][2] = { { ET, 0x1000 }, { REC, 0x1000 }, { VB0, 0x10000 }, { IB0, 0x8000 } };
    uint32_t tex[16] = { 0 }, owned = 0, early = 0; double worst = 0;
    s_pipe_ok = 1; s_stop = 0;
    const HANDLE h = CreateThread(NULL, 0, step_thread, NULL, 0, NULL);
    for (int round = 0; round < 3000; round++) {
        pc_city_src_attach(I0);
        for (uint32_t k = rnd() % 24u; k--; ) {
            s_done = s_tick; frames(1);
            const uint32_t m = wants(ET, 0); if (m) pc_city_learned(m - 1u, 0, 60, tex, NULL, 0);
            for (uint32_t q = rnd() % 4000u; q--; ) YieldProcessor();
        }
        int o = 0; for (uint32_t i = 0; i < NENT; i++) o |= pc_city_owns_at(ET + 16 * i, 0, pc_city_view_get()->generation);
        owned += (uint32_t)o; early += !o;
        double t = secs(); pc_city_src_detach(I0); t = secs() - t; if (t > worst) worst = t;
        for (uint32_t p = 0; p < 4; p++) for (uint32_t i = 0; i < part[p][1]; i += 4) { const uint32_t r = rnd(); memcpy(vm_base + part[p][0] + i, &r, 4); }
        for (uint32_t k = 0; k < 8u; k++) {
            for (uint32_t i = 0; i < NENT; i++) for (uint32_t p = 0; p < 2; p++) if (pc_city_owns_at(ET + 16 * i, p, pc_city_view_get()->generation)) { CHECK(0, "round %d: entry %u, pass %u after it left", round, i, p); k = 8; break; }
            frames(1); if (k & 1u) for (uint32_t q = rnd() % 2000u; q--; ) YieldProcessor();
        }
        memcpy(vm_base + B, keep, sizeof keep);
    }
    s_stop = 1; WaitForSingleObject(h, 10000); CloseHandle(h);
    CHECK(owned > 100 && early > 100, "%u rounds with it the city's, %u without", owned, early);
    settle(12); stats_used(&s);
    CHECK(s.instances == z.instances && s.meshes == z.meshes && s.vertex_bytes == z.vertex_bytes && s.index_bytes == z.index_bytes && s.sources == z.sources && s.materials == z.materials && s.entries == z.entries,
          "left behind: %u instances %u meshes %u materials", s.instances - z.instances, s.meshes - z.meshes, s.materials - z.materials);
    pc_city_src_attach(I0); settle(12);
    const struct pc_city_view* v = pc_city_view_get(); uint32_t n = 0;
    for (uint32_t i = 0; i < v->instance_count; i++) if ((v->instances[i].flags & CITY_INST_LIVE) && city_inst_entry(i) >= ET && city_inst_entry(i) < ET + 16u * NENT) { verify_entry(I0, (city_inst_entry(i) - ET) / 16u, &v->instances[i]); n++; }
    CHECK(n == 5, "%u instances", n);
    pc_city_src_detach(I0); settle(12);
    printf("  3000 rounds of leaving while it is read: %u with it the city's, the longest call %.0f us; %u frames put changes off\n", owned, worst * 1e6, s.frames_late);
}

/* ---- 5: no memory just when an object leaves (a run of its own: something of it stays for good) ---- *
 * Nothing of it is drawn any more, and nothing it was drawn with is another's. */
static void test_no_memory(void)
{
    scene_build(); pc_city_set_drawing(0, 1); pc_city_set_drawing(1, 1); s_pipe_ok = 1;
    const struct pc_city_view* v = pc_city_view_get();
    come(); settle(12); CHECK(verify_all() == 5);
    { uint32_t tex[16] = { 0 }; const uint32_t m = wants(ET, 0); CHECK(m); pc_city_learned(m - 1u, 0, 60, tex, NULL, 0); }
    frames(20); CHECK(pc_city_owns(ET, 0)); const uint32_t inst0 = v->live_instances, mesh0 = v->live_meshes;
    { static uint32_t fill[70000]; uint32_t n = 0; struct city_mesh fm; memset(&fm, 0, sizeof fm);
      s_no_memory = 1; while (n < 70000u && (fill[n] = city_mesh_add(&fm)) != PC_CITY_NONE) n++;
      CHECK(n && n < 70000u);
      go(); pc_city_src_step(100000); frames(1); s_no_memory = 0;
      settle(12); while (n) city_mesh_del(fill[--n]); }
    settle(12); { uint32_t open = 0, bad = 0;
      for (uint32_t i = 0; i < v->instance_count; i++) if (v->instances[i].flags & CITY_INST_LIVE) { open += v->life[i][0].until == ~0u || v->life[i][1].until == ~0u; bad += !(v->meshes[v->instances[i].mesh].flags & CITY_MESH_LIVE); }
      CHECK(!open && !bad, "%u still drawn, %u with a mesh that is gone", open, bad); }
    CHECK(v->live_instances == inst0 && v->live_meshes == mesh0, "lost: %u instances, %u meshes", v->live_instances, v->live_meshes);
    /* and the next object at that address is made of what stands there now */
    for (uint32_t i = 0; i < NV; i++) for (uint32_t k = 0; k < 3; k++) w16(VB0 + 6 * i + 2 * k, rnd() % 65535u + 32769u);
    come(); settle(12); CHECK(verify_all() == 5, "%u right", verify_all()); go(); settle(12);
}

/* a card with room for about two of these blocks: what is kept makes place for what comes, and all of it gets in */
static void test_small(void)
{
    scene_build(); pc_city_set_drawing(0, 1); pc_city_set_drawing(1, 1);
    struct pc_city_stats s; uint32_t late = 0;
    for (int round = 0; round < 60; round++) {
        for (uint32_t i = 0; i < NV; i++) for (uint32_t k = 0; k < 3; k++) w16(VB0 + 6 * i + 2 * k, rnd() % 65535u + 32769u);
        pc_city_src_attach(I0);
        int n = 0, t = 0;
        for (; t < 40 && n != 5; t++) { settle(1); Sleep(25); n = (int)verify_all(); }
        CHECK(n == 5, "round %d: %d instances", round, n); late += (uint32_t)(t > 4);
        pc_city_src_detach(I0); settle(6);
    }
    pc_city_stats_get(&s); CHECK(s.geoms_dropped > 40 && s.geoms_kept, "%u let go, %u kept", s.geoms_dropped, s.geoms_kept);
    printf("  60 blocks through room for two: %u let go, %u kept, %u waited\n", s.geoms_dropped, s.geoms_kept, late);
}

static double secs(void) { LARGE_INTEGER t, f; QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f); return (double)t.QuadPart / (double)f.QuadPart; }
static void test_image(const char* fn)
{
    FILE* f = fopen(fn, "rb"); uint32_t h[3];
    if (!f || fread(h, 4, 3, f) != 3) { CHECK(0, "%s", fn); return; }
    for (uint32_t i = 0; i < h[1]; i++) { uint32_t c[2]; if (fread(c, 4, 2, f) != 2) break; vm_map(c[0], c[1] + 65536u); if (fread(vm_base + c[0], 1, c[1], f) != c[1]) CHECK(0, "short"); }
    fclose(f);
    struct pc_city_stats z, s; pc_city_stats_get(&z);
    pc_city_src_attach(h[2]); frames(5);
    double t = secs(); int steps = 0; uint32_t last = 0;
    for (; steps < 200; steps++) { pc_city_src_step(2000); s_done = s_tick; frames(1); pc_city_stats_get(&s); if (steps > 8 && last && last == s.instances) break; last = s.instances != z.instances ? s.instances : 0; }
    t = secs() - t; settle(3); pc_city_stats_get(&s);
    const struct pc_city_view* v = pc_city_view_get();
    const uint32_t nd = r32(r32(h[2] + 0x30) + 4), et = r32(h[2] + 0x54);
    uint32_t mainp = 0, shad = 0; for (uint32_t i = 0; i < nd; i++) { mainp += wants(et + 16 * i, 0) != 0; shad += wants(et + 16 * i, 1) != 0; }
    uint64_t bytes = 0; for (uint32_t i = 0; i < v->mesh_count; i++) bytes += (v->meshes[i].flags & 1u) ? 64 : 0; for (uint32_t i = 0; i < v->instance_count; i++) bytes += (v->instances[i].flags & 1u) ? 64 : 0;
    printf("%s: %u entries, in the city: picture %u, shadows %u; %u instances, %u meshes, %u materials; geometry %.2f MB + %.2f MB indices, records %.2f MB; stay out: class %u, distance %u, format %u, material %u, memory %u; %d steps, %.1f ms\n",
           fn, nd, mainp, shad, s.instances - z.instances, s.meshes - z.meshes, s.materials - z.materials, (double)s.vertex_bytes / 1048576.0, (double)s.index_bytes / 1048576.0, (double)bytes / 1048576.0,
           s.refused_dynamic - z.refused_dynamic, s.refused_distance - z.refused_distance, s.refused_format - z.refused_format, s.refused_material - z.refused_material, s.refused_memory - z.refused_memory, steps, t * 1e3);
    /* every instance against its entry: found by its place and index range */
    uint32_t checked = 0;
    for (uint32_t i = 0; i < v->instance_count; i++) {
        const struct city_instance* in = &v->instances[i]; if (!(in->flags & 1u)) continue;
        const uint32_t e = city_inst_entry(i); if (e < et || e >= et + 16 * nd) continue;
        verify_entry(h[2], (e - et) / 16u, in); checked++;
    }
    printf("  %u instances checked vertex by vertex\n", checked); CHECK(checked == s.instances - z.instances);
    pc_city_src_detach(h[2]); settle(12); pc_city_stats_get(&s);
    CHECK(s.instances == z.instances && s.meshes == z.meshes && s.vertex_bytes == z.vertex_bytes && s.materials == z.materials, "left behind %u %u %u", s.instances, s.meshes, s.materials);
}

/* what a backend keeps per material id: a place that is another material's now was given back in every pass before, also when
 * the one before it was never learned (its attempts were counted there) */
static uint8_t s_back[64];
static void given_back(uint32_t m, uint32_t passes) { if (m < 64u) s_back[m] |= (uint8_t)passes; }
static void test_place(void)
{
    city_set_forgotten(given_back); city_set_settled(NULL);
    struct city_shader sh; memset(&sh, 0, sizeof sh); sh.class_ea = 7; const uint32_t s0 = city_shader_id(&sh);
    uint32_t again = 0, first = ~0u;
    for (uint32_t i = 0; i < 8; i++) {
        struct city_mat_desc d = { 9000u + i, { s0, s0 }, { 0, 0 }, { NULL, NULL }, { NULL, NULL }, 0 };
        const uint32_t m = city_mat_ref(&d);
        CHECK(m != PC_CITY_NONE && m < 64u);
        if (m >= 64u) break;
        if (i && m == first) { again++; CHECK(s_back[m] == 3u, "material place %u has a new owner, reported were the passes %X", m, s_back[m]); }
        first = m; s_back[m] = 0;
        if (i & 1u) { uint32_t tex[16] = { 0 }; pc_city_learned(m, 1, 5, tex, NULL, 0); }     /* every other one was learned in one pass */
        city_mat_unref(m);
        frames(700);
    }
    CHECK(again >= 6u, "%u times the same place", again);
    city_set_forgotten(NULL);
}

int main(int argc, char** argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    vm_init();
    s_vb = (uint8_t*)malloc(64u << 20); s_ib = (uint8_t*)malloc(16u << 20);
    const int tiny = argc > 1 && !strcmp(argv[1], "--small");
    const struct pc_city_memory mem = { tiny ? 14000u : 64u << 20, tiny ? 2400u : 16u << 20, m_write, m_done, NULL }; pc_city_set_memory(&mem);
    frames(1);
    if (argc > 2 && !strcmp(argv[1], "--image")) { for (int i = 2; i < argc; i++) test_image(argv[i]); }
    else if (tiny) test_small();
    else if (argc > 1 && !strcmp(argv[1], "--no-memory")) test_no_memory();
    else { test_alloc(); test_moments(); test_scene(); test_leaving(); test_records(); test_place(); test_flight(1); test_flight(0); }
    if (pc_city_lists()) printf("%u draw lists compared, %u of them made from what moved\n", s_lists, s_lists_some);
    printf("%s (%d)\n", s_bad ? "FAILED" : "ok", s_bad);
    return s_bad != 0;
}
